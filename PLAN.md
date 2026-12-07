# 在 diting（红米 K50 至尊版 / 小米 12T Pro）上启动 AOSP 4.4.4

目标（第一阶段）：用官方内核启动 AOSP 4.4.4 的 32 位用户态，屏幕上出现 KitKat 开机动画，USB adb 可用。
之后再做：完整 framework（zygote / system_server / 桌面）、触摸、GPU、音频等。

> **2026-12-06 暂停。** 仓库：<https://github.com/CaoBill0522/diting-kitkat-miuiv5>（公开，不含 backup/ 和闭源文件，见 BLOBS.md）。
> 当前状态、未验证的改动和待办清单在 [STATUS.md](STATUS.md)，下次从那里开始。

## 已确认的设备事实（2026-12-05 实测）

| 项 | 值 | 对移植的意义 |
|---|---|---|
| 系统 | HyperOS 3 / Android 15，`ditingp_eea`，已 root（KernelSU LKM） | 可以在线做实验，不用刷机 |
| SoC | SM8475 (taro)：4×A510 + 3×A710 + 1×X2 | X2 不能跑 AArch32 |
| 内核 | GKI `5.10.246-android12-9`，boot header v4，没有 init_boot | 沿用官方内核，不自己编 |
| cmdline | 已带 `allow_mismatched_32bit_el0`（在 DT/vendor_boot 里） | 32 位进程自动只调度到 A510/A710 |
| binder | `binder_gki.ko` + binderfs（`binder,hwbinder,vndbinder`），64 位协议 | KitKat libbinder 要改成 64 位 ABI |
| ashmem | `CONFIG_ASHMEM=y`，`/dev/ashmem` 在 | 可直接用 |
| 显示 | `msm_drm` 1.4.0（SDE），**没有 fbdev**；DSI connector 57，crtc 149，1220×2712 命令模式（60/90/120） | gralloc/fb HAL 要自己写，走 DRM dumb buffer |
| 32 位 DRM 实测 | `drmprobe32`：CREATE_DUMB / ADDFB2 / SETCRTC 全部成功；mmap 必须走 `mmap2`（offset 0x100000000） | KitKat 的 gralloc 可以直接驱动屏幕 |
| USB | `CONFIG_USB_CONFIGFS_F_FS=y`，控制器 `a600000.dwc3` | adbd 走 FunctionFS |
| 模块 | vendor_boot ramdisk 里 361 个 .ko；`modules.load.recovery`（357 个）含 `msm_drm.ko`、触摸、USB | 原生启动时按 recovery 的列表加载模块，就能点亮屏幕，暂时不用解析 super |
| 分区 | A/B（当前 `_a`），虚拟 A/B，super 8.5 GiB，boot 192 MiB，vendor_boot 96 MiB | 先只用 `fastboot boot`，不刷写 |

## 路线

### P0 环境（已完成）
- 主机 macOS arm64 + Docker Desktop。源码放在 Docker 卷 `aosp-kk`（大小写敏感的 ext4），不放在 APFS 上。
- `docker/Dockerfile.sync`：arm64 原生，只用来跑 `repo sync`。
- `docker/Dockerfile.build`：amd64 Ubuntu 14.04（Rosetta），OpenJDK 6、make 3.81，用来编译 KitKat。
- 源码 `android-4.4.4_r2`，`--depth=1`。
- 官方分区已备份到 `backup/`（boot、vendor_boot、dtbo、vbmeta、vbmeta_system、recovery，校验和见 `SHA256SUMS`）。

### P1 设备树和必需补丁
- `device/xiaomi/diting`：armv7-a-neon / cortex-a15，`TARGET_NO_KERNEL`，32 位。
- 补丁：
  - `build`：允许 OpenJDK 6。
  - `bionic` 和 `frameworks/native`：binder 改 64 位 UAPI（`binder_uintptr_t`/`binder_size_t` 为 `__u64`，协议版本 8）。Parcel 和 IPCThreadState 照 Lollipop 改；servicemanager 同步改。
  - `system/core`：liblog 回退写 `/dev/kmsg`（5.10 没有 `/dev/log/*`）；adbd 只走 FunctionFS；init 适配 5.10（例如 cgroup、`/dev/__properties__` 大小）。
  - `hardware/libhardware`：新写 `gralloc.diting`（DRM dumb buffer + mmap2，fb HAL 用 SETCRTC/PAGE_FLIP）。全系统只有它一个组件提交画面。
- GL 先用软件 `libagl`（只支持 ES1，开机动画够用）。

### P2 在运行中的 HyperOS 里用 chroot 开发（不重启，迭代快）
1. 在 `/data/local/kk` 放 KitKat system，`chroot` 进去。
2. 通过 `binder-control` 新建一个 binderfs 设备，bind 成 chroot 里的 `/dev/binder`，和宿主隔离。
3. `stop` + `stop vendor.qti.hardware.display.composer` 让出 DRM master，跑 KitKat 的 servicemanager → surfaceflinger → bootanimation。
4. 屏幕出现开机动画，P2 就算完成。随后尝试 zygote / system_server。

### P3 原生启动（第一阶段的目标）
- 新的 boot.img = 官方 kernel + 自己的 ramdisk。vendor_boot 不动，bootloader 会把 vendor ramdisk（`/lib/modules`）拼在前面。
- `/init` 是一个 arm64 静态 shim，负责：
  1. 挂载 proc/sys/dev。
  2. 按 `modules.load.recovery` 加载模块。
  3. 准备 binderfs、configfs。
  4. `exec` KitKat 的 32 位 `/init.kk`。
- 第一次启动只带最小 system，直接放进 ramdisk：init、toolbox、adbd、servicemanager、surfaceflinger、bootanimation 及其库。之后完整 system 放进 super 里新建的逻辑分区 `kk_system`（在 fastbootd 里 `create-logical-partition`，不碰 HyperOS 的分区）。
- **只用 `fastboot boot kk-boot.img` 测试**，不写入任何分区。重启一下就回到 HyperOS。

### P4 以后
触摸（goodix/focaltech + xiaomi_touch，需要固件）、Adreno 730 GL（参考 libhyb：在进程内加载新版 vendor 驱动）、音频、WiFi、完整 framework 和桌面。

## 风险和保底
- 不刷写 boot / vendor_boot / super；只用 `fastboot boot`，失败就长按电源重启。
- 万一要恢复，`backup/` 里有当前固件的原始镜像。
- 实验用到的 `stop` 会让 HyperOS 界面黑屏几秒，脚本最后都会 `start` 恢复。

## 进度日志
- 2026-12-05：确认设备事实，备份分区，搭好 Docker，源码同步完。drmprobe 32/64 位都成功 SETCRTC（画面还没有人眼确认）。解包 boot / vendor_boot，确认 recovery 模块列表能点亮显示。
- 2026-12-05：工具链验证通过（init/adbd/toolbox/servicemanager 首次编译 21 分钟）。写好补丁：
  `0001` OpenJDK 6，`0002` bionic 64 位 binder UAPI，`0003` libbinder（Parcel/IPCThreadState）和 servicemanager 改 64 位协议，
  `0004` liblog 回退写 /dev/kmsg、init 不加载 SELinux 策略，`0005` libselinux 在目标机上报告未启用。
  写好 `gralloc.diting`（DRM dumb buffer、页对齐切片、PAGE_FLIP 失败回退 SETCRTC）。
  P2 容器工具：`container/kkns.c`（新 mount+pid 命名空间、rprivate、chroot、exec /init），`mini-ueventd.c`（不做 coldboot，只按白名单 mknod），容器专用 `init.rc`，`kk-container.sh`，`tools/push-container.sh`。
  P3 的 `shim/kkshim.c`（加载 modules.load + modules.load.recovery，跳过 blocklist，再 exec /init.kk）已写好、能编译，还没上机。
- 2026-12-05：**P2 跑通**。容器里 KitKat 的 init → mini-ueventd → servicemanager → SurfaceFlinger → bootanimation 全部运行，64 位 binder 正常。
  gralloc.diting 拿到 DRM 输出（connector 57 / crtc 149，1220×2712@60），SurfaceFlinger 用 libagl（PixelFlinger，GLES 1.0）初始化成功。
  debugfs 证实 plane-0 正在扫描 SurfaceFlinger 分配的 XB24 缓冲，两次快照之间 fb 从 221 翻到 223，CRTC 刷新率 11.7 fps（全分辨率软件渲染）。还没有人眼看过画面。
  踩到的坑：
  - 内核没有 `CONFIG_PID_NS`，KitKat init 只能作为普通进程跑在私有 mount 命名空间里。
  - KitKat 4.4 的 EGL 加载器在非模拟器上会跳过 `libGLES_android.so`，所以把它链接成 `libGLES_agl.so`。
  - SDE 报的面板尺寸单位是 0.1 mm，gralloc 已换算。
  - 停/启 Android 框架会让 USB 重新枚举，Mac 上的 adb 服务端会崩：用 `tools/adbx` 包装重试；测试改由手机上的 `kk-test.sh` 后台完成，结果存在 `/data/local/kk/last-run/`。
  - 直接 chroot 跑 KitKat 程序会崩在属性查找，因为宿主的 `/dev/__properties__` 是新格式；必须由 KitKat 自己的 init 建属性区。
- 2026-12-05：**P2 人眼确认**。屏幕中央出现 KitKat 的 "ANDROID" 开机动画，带扫光，显示正常。
  - 一开始全程黑屏：HyperOS 停下时把 OLED 背光关掉了（`panel0-backlight` brightness=0、bl_power=4），KitKat 里没有 lights HAL 去打开它。测试脚本手动开背光后就有了画面；gralloc 现在会在第一次 modeset 后自己打开背光。
  - 接着画面严重变形：默认 gralloc 给帧缓冲报的 stride 是 1220 px，DRM 实际 pitch 是 1248 px，每行错开 28 px。改成报 `line_length / bpp` 后正常。
  - 写了 `container/memgrab.c`，直接从进程内存抓 gralloc 缓冲（DRM 缓冲读不了，ashmem 的可以），确认 bootanimation 画出的内容是对的。KitKat 的 logo 图本身只有 240×34 px，在 446 dpi 屏上很小。
- 2026-12-05：**P3 原生启动跑通**。`fastboot boot out/boot/kk-boot.img`（不刷写）后约 10 秒，Mac 上出现 adb 设备 `kk-diting`：
  `ro.build.fingerprint=Xiaomi/full_diting/diting:4.4.4/KTU84Q/...`，内核是原厂 5.10.246。KitKat init（由 kkshim 以子进程方式启动）、ueventd、servicemanager、adbd、SurfaceFlinger、bootanimation 都在运行；
  msm_drm 绑定正确面板 `mdss_dsi_l12_42_02_0a_dsc_cmd`，背光 614，无提交超时。
  一路踩到的坑（按出现顺序）：
  - **ramdisk 必须是 LZ4 legacy**（`lz4 -l`）。bootloader 把它接在 vendor ramdisk（LZ4 legacy）后面，内核的 unlz4 会一直解到缓冲区末尾，接在后面的 gzip 会解包失败 → 没有 /init → panic。
  - 内核**没有 devtmpfs**：/dev 用 tmpfs + 手工 mknod。
  - 在重启相关模块（qcom-dload-mode 等）加载之前调用 `reboot()`，手机会落进黑屏、USB 不枚举的状态，只能长按电源+音量减约 30 秒救回。早期 panic 也一样。
  - `modules.load` 不是依赖序：必须像 modprobe 一样按 `modules.dep` + `modules.softdep` 加载，否则 1/3 模块报 ENOENT（未解析符号），UFS 都起不来。
  - **内核 cmdline 里的 `模块.参数=值` 要自己传给 finit_module**（modprobe 的职责），否则 msm_drm 选错面板（`msm_drm.dsi_display0`），hwid 等 Xiaomi 模块也拿不到参数。
  - 没有 ADSP 固件 → 没有 pmic_glink 的 Type-C 角色通知 → dwc3 不建 UDC；`usbbind.sh` 往 `/sys/devices/platform/soc/a600000.ssusb/mode` 写 `peripheral` 强制设备模式。
  调试手段：
  - `kk.stage=N kk.chain=1`：shim 跑到第 N 段后 exec 原厂 init（`/init.stock`=ksuinit），回到 HyperOS 后直接看 dmesg。
  - shim 作为 PID 1 监护 KitKat init；KitKat init 退出或 90 秒内没有 `/dev/.kk_keep` 时，把内核日志+进程表写进 oops 分区（sda15，核对 PARTNAME），写在最新 mtdoops 记录之后第二个 2 MiB 槽位（下一个槽位会被 HyperOS 开机擦掉），每 10 秒刷新一次。读法：在 HyperOS 里 dd 出 oops 分区，找 `KKLOG1`。
  - HyperOS 对每次内核 panic 都会把日志存到 `/data/vendor/diag/last_kmsg*`（只有开头和结尾）。
  - `/sys/bootinfo/{powerup,poweroff}_reason` 给出上次复位原因（kpanic / reboot / ps_hold）。
  - 不用 ADSP 意味着可能不充电，KitKat 下别久留：`adb -s kk-diting reboot` 回 HyperOS。
- 2026-12-05：**第一阶段目标达成，人眼确认**：原生启动后屏幕显示 KitKat 的 "ANDROID" 开机动画（会一直播放，因为还没有 system_server 发 boot completed），USB adb 可用。
  离开 KitKat：最初的 init.rc 没有 `on property:sys.powerctl=*`，所以 `adb reboot` 无效，KitKat 的 toolbox 也没有 reboot；当时推了 `probe/kkreboot`（静态 arm64，`reboot(RB_AUTOBOOT)`）回到 HyperOS。现已在 native/init.rc 补上 powerctl 触发器（下次启动生效，尚未验证）。不要用 sysrq-b：它跳过重启通知，可能落进黑屏的下载模式状态。

## Phase 2: zygote + system_server + launcher (2026-12-05) — DONE

- Builds on the cloud server `kkbuild` (a 16-core Linux server reached as `ssh kkbuild`): `/srv/kk/kk.sh`
  is kk.sh with bind mounts (/srv/aosp, /srv/ccache, /srv/kk/w); full build ~12 min.
  `KK_REMOTE=1 tools/mkboot.sh` stages the ramdisk there and copies the cpio back.
  `tools/kkboot.sh` = get to fastboot (from stock or KitKat), `fastboot boot`, save dmesg.
- zygote died on an NPE in android.os.Debug's static init:
  Environment.getLegacyExternalStorageDirectory() needs `EXTERNAL_STORAGE`
  (init.diting.rc now exports it). media/netd "restarting" were only zygote's onrestart.
- Boot completes ~22 s after `fastboot boot`; launcher on screen (user confirmed).
  init.diting.rc writes /dev/.kk_keep on sys.boot_completed=1 (disarms kkshim's 90 s switch).
- `setprop sys.powerctl reboot,bootloader` from KitKat works (stock init.rc trigger).
- Touch (user confirmed working on screen): panel is Goodix GT9916 on spi0.0 (`xiaomi,l12-spi`, gpio_119=0 -> goodix).
  vendor_boot's goodix_core lacks that compatible; the vendor_dlkm one (deps
  xiaomi_touch, sched-walt, panel_event_notifier) works. Copied from super
  (LP metadata parsed by hand, vendor_dlkm_a is EROFS) into
  device/xiaomi/diting/modules/; kkshim blocklists vendor_boot's goodix_core and
  loads /kk/modules/{xiaomi_touch,goodix_core}.ko after the recovery list.
- Pitfall: stock modules.blocklist has exactly 64 entries — a fixed 64-slot array
  overflowed and crashed kkshim (init dies -> panic -> instant reboot, no log).
- screencap gives an empty PNG (libagl); no hwcomposer (fb HAL vsync).

## Phase 3: Wi-Fi (2026-12-05) — DONE

- QCA6490 on PCIe (17cb:1103), stock qca_cld3 `qca_cld3_qca6490.ko` (vendor_dlkm,
  name=qca6490) in device/xiaomi/diting/modules/. cnss2/cfg80211 etc. come from vendor_boot.
- Firmware from stock /vendor/firmware_mnt/image/qca6490 (full copy in out/wlanfw/);
  the ramdisk carries only amss20.bin, m3.bin, bd_l12*.elf (board uses bd_l12gl.elf),
  regdb*.bin, Data20.msc + WCNSS_qcom_cfg.ini in /lib/firmware (direct kernel loading).
- /kk/wlan.sh (service wlan, class core): `echo 1 > /sys/kernel/cnss/fs_ready`
  (cnss2 defers the driver until cold-boot calibration, started by fs_ready),
  insmod, `echo ON > /dev/wlan` -> wlan0 + p2p0 (~9 s).
- KitKat side: BOARD_WPA_SUPPLICANT_DRIVER=NL80211 + lib_driver_cmd_qcwcn
  (clean wpa_supplicant intermediates when flags change: stale drivers.o -> wpa_driver_test_ops).
  No WIFI_DRIVER_MODULE_PATH (driver always loaded). `setprop wifi.interface wlan0`
  in init.diting.rc: wifi.c defaults to "sta" (ctrl_interface=sta, @android:wpa_sta).
- Bootloader limits: a 243 MB boot image was refused ("Load Error"); after a refusal,
  or when entered from KitKat, `fastboot reboot bootloader` first. mkboot.sh drops
  tts/VideoEditor/Email/Exchange2 and warns above 236433408 bytes (227 MB now).
- DHCP stuck at "Obtaining IP": KitKat mkbootfs wrote uid/gid 0 for every file
  (only modes from fs_config), so dhcpcd (uid dhcp) could not run
  dhcpcd-run-hooks (0550 dhcp:shell). Patch 0009 writes fs_config owners.
- SystemUI crash loop (no status bar): ImageWallpaper needs GLES 2, libagl is GLES 1.
  Overlay config_avoidGfxAccel=true (isHighEndGfx false -> Canvas wallpaper);
  config_showNavigationBar=true for on-screen back/home/recents.
- User confirmed (2026-12-05): Wi-Fi connects and gets an IP, status bar and
  navigation bar work. Phase 3 DONE.
- Logging gap: Java crash stacks don't reach kmsg; read /data/system/dropbox/*crash*.

## Phase 4: persistent /data (2026-12-05) — DONE

- userdata is unusable (metadata encryption, keys in TEE); cust (sda27) is used by stock.
- opcust (sda36, 400 MiB) was all zeros and is never mounted by stock (fstab's
  /product/opcust is a mi_ext overlay dir). Only /system_ext/bin/miupdater can
  flash an opcust.img from a carrier package — that would only wipe KitKat data.
  User approved formatting it (2026-12-05): `make_ext4fs -L kkdata /dev/block/sda36`.
  To undo: write zeros over sda36 (it was all zeros).
- kkshim mount_data(): finds PARTNAME=opcust, checks ext4 magic + label kkdata,
  mounts it on /data (nosuid,nodev,noatime) before exec'ing KitKat init;
  otherwise tmpfs. /cache stays tmpfs. Verified a file + a setting survive a reboot.
- /system is still in the ramdisk (no room left on opcust: 387 MiB usable).
- Wi-Fi after reboot: WifiService enabled Wi-Fi at ~10 s, before wlan0 exists
  (cold-boot calibration ends ~12.6 s) -> "Failed to start supplicant", Wi-Fi off.
  Patch 0010 (libhardware_legacy): wifi_load_driver() without a module path waits
  up to 60 s for /sys/class/net/wlan0. Verified: saved network reconnects at boot,
  DHCP ok, ping to the internet ok.

## Phase 5: ADSP, battery, sound card, speaker playback (2026-12-06) — DONE (output)

- Remote procs (adsp/cdsp/mss/slpi) register but do not auto-boot. /kk/rproc.sh
  (service kkadsp, started at post-fs-data): mounts the stock modem_<slot>
  partition (vfat) read-only at /firmware, firmware_class.path=/firmware/image,
  `echo start` to the adsp remoteproc.
- ADSP takes over Type-C (pmic_glink/UCSI) and re-creates the dwc3 controller:
  usbbind.sh is now a loop that rebinds the gadget (else adb is lost for good).
- Battery: real data from the ADSP (pmic_glink). healthd is `disabled` in init.rc
  (mkboot.sh) and started by rproc.sh once /sys/class/power_supply/battery exists,
  before system_server's BatteryService registers.
- PDR needs a service locator (QMI 0x40 v1 i1): stock runs /vendor/bin/pd-mapper.
  kkpdmapper (device/xiaomi/diting/shim/kkpdmapper.c, /sbin) serves the table from
  modem_a:/image/<name>.jsn. Without it: "apm is not up", no sound card.
- Audio modules: 44 vendor_dlkm modules (device/xiaomi/diting/modules/audio,
  order.txt = topological order from vendor_dlkm modules.dep, NOT modules.load order).
  Result: card 0 waipio-mtp-snd-card, 42 PCMs, ~5.7 s after boot.
- Files in the ramdisk not listed in fs_config get 0644 root (mkbootfs patch 0009):
  executables go to /sbin (0750) or run via sh.
- Speaker playback (done, verified by ear): AudioReach needs the stock userspace
  AGM/GSL + ACDB; plain ALSA writes produce nothing. Path:
  AudioFlinger -> audio.primary.diting (device/xiaomi/diting/audio, 32-bit) ->
  FIFO /data/kksd/kkaudio/out.fifo (WAV header + 48 kHz s16 stereo) -> stock
  /vendor/bin/agmplay (64-bit) in a read-only "stock tree" -> ADSP ->
  TDM-LPAIF-RX-TERTIARY-VIRT-0 -> two CS35L41 amps ("T"/"B").
- Stock tree (native/kkaudio.sh, service kkaudio, started by rproc.sh):
  kkdm maps system_a/vendor_a/system_ext_a/odm_a out of super read-only
  (dm-linear, DM_READONLY_FLAG, extents for slot _a only), erofs mounted at
  /data/kkstock/root(+/vendor,/system_ext,/odm); /apex = /data/kkapex (bionic,
  linker64 from com.android.runtime + VNDK v31, provisioned once with
  tools/kkaudio-provision.sh); /linkerconfig = /kk/stock (hand-written
  ld.config.txt with vendor/vndk/system namespaces: without them the old VNDK
  libc++ meets the new system liblog); /data = /data/kksd; kkchroot runs it.
- libagmclient (HIDL client of the AGMIPC service) is bind-mounted over by
  shim/agmclient_shim.c: NEEDED libagm.so + agm_init() in a constructor, so the
  tinyalsa AGM plugins call libagm in-process. No hwservicemanager needed.
- Pitfalls fixed:
  - audio_pkt race: audio modules must be loaded BEFORE the ADSP starts (rproc.sh
    does now). Loaded after, audio_pkt resets itself to INIT -> "dev is in reset",
    gpr writes fail ENETRESET. Never unbind/bind gprbus audio-pkt: unbind removes
    the device from GPR's routing idr for good (replies: "service is not
    registered"); only an ADSP restart recovers.
  - GSL shared memory opens /dev/dma_heap/<name>; KitKat ueventd makes /dev/<name>
    -> kkaudio.sh symlinks them.
  - no logd: kklogd binds /dev/socket/logdw, errors to kmsg ("stock: E/...").
  - KitKat chown syntax is USER:GROUP.
- Amp gain: PCM from the TDM port (PCM Source ASP), not through the amps' DSP
  (no speaker-protection firmware loaded: cs35l41-dsp1-spk-prot.wmfw is in stock
  /vendor/firmware, not on the kernel's firmware path) -> AMP PCM Gain 16 instead
  of the stock 19 (KK_AMP_GAIN). SUPERSEDED 2026-12-06: loud parts still
  distorted. Now as stock: the protection firmware, T/B-*-spk-prot.bin and
  the *-music/handset/handfree.txt tunings are in the ramdisk's
  /lib/firmware (audio/firmware/, mkboot.sh; /lib/firmware is on the
  kernel's search path, the rootfs is read-only at run time). kkaudio.sh
  sets "T/B Calibration Resistance" from persist audio/crus_calr.txt (the
  factory Rdc), preloads DSP1 "Protection", then PCM Source DSP, Digital PCM
  Volume 817, AMP PCM Gain 17, music tuning; /data/kksd/kk/amp_dsp tells
  kkagmd the DSP is up. "T DSP Booted" turns On once a stream plays.
- media_codecs.xml (rootdir/, 2026-12-06): without it MediaCodecList is empty
  and OMXCodec finds no decoder, so every ogg failed (SoundPool "Unable to load
  sample", MediaPlayer error (1, ...)): no touch/lock/dial pad/notification
  sounds or ringtones, only ToneGenerator beeps (volume keys). Lists exactly
  the SoftOMXPlugin components.
- Not done yet: microphone (input is still a stub), earpiece/voice call path,
  headset/USB audio, Bluetooth audio, amp DSP protection firmware.
- Mac adb server dies often and kills running shells: long jobs on the phone go
  through `kkchroot -d LOG / cmd` (detached).

## Phase 5b: status bar, rounded corners, display speed (2026-12-06) — DONE
- Screen facts (stock DevicesAndroidOverlay): 1220x2712, 480 dpi, status bar
  117 px (39 dp) with the centered camera hole inside it (cutout
  "M 0,0 H -33 V 117 H 33 V 0 H 0 Z"), rounded corners 90 px (30 dp).
- overlay/frameworks/base/core/res/res/values/dimens.xml: status_bar_height 39dp
  (the hole now sits inside the status bar). overlay/.../SystemUI/res/layout/
  status_bar.xml: 20dp start/end padding so icons and clock stay off the corners.
- gralloc (gralloc/framebuffer.cpp): SurfaceFlinger composes into ordinary cached
  memory; post() copies the frame (~0.9 ms) into the scanout dumb buffer not on
  screen and queues a page flip without waiting (only the next post waits).
  Composing straight into the write-combined dumb buffers was the first big cost.
  Debug: `setprop debug.kk.fps 1` (fps to kmsg every 2 s), `2` (also every late
  frame, 20-300 ms), `setprop debug.kk.dump N` (new value each time: next frame
  raw RGBX, pitch 4992, to /data/system/kkfb.raw; screencap does not work here).
- patches/0011 (libpixelflinger/scanline.cpp): no GPU, so SurfaceFlinger draws
  through pixelflinger; the stock shortcuts are 565-only and every 32 bpp
  pipeline went through CodeFlinger (JIT, slow; bilinear especially). Added
  32 bpp shortcuts for what SF actually asks for (needs logged with
  "pixelflinger: codegen n=.. t0=.." in kmsg, once per new pipeline): SRC_OVER /
  SRC / SRCA at 1:1, clamp (nearest), bilinear (T_LINEAR, same coordinates as
  GGLAssembler), MODULATE (layer alpha), flat color (dim). Notes:
  - libagl's triangle setup leaves a tiny dt (e.g. -128 in 16.16), so spans are
    split into runs of constant v (exact) to keep the contiguous/NEON paths.
  - KitKat's GCC spills every uint8x8x4_t intrinsic to the stack: the hot loops
    (blend, modulate+blend, bilinear lane gather) are inline asm. Checked
    bit-exact against the scalar code with a standalone NDK test on the phone.
- Result (debug.kk.fps): launcher paging and list scrolling 59-60 fps (was ~36);
  app open animation worst frame 93 -> 50 ms, close 60 -> 20-27 ms. Still CPU
  bound there (one core, A710; SF can only use CPUs 4-6, the kernel refuses 7):
  next step would be splitting each layer's rows over 2-3 threads in
  pixelflinger (needs flushes in libagl swap/finish/readPixels).
- Profiling: stock simpleperf through kkchroot, symbols from out/.../symbols
  pushed to /data/kksd/kksym, `--symfs /data/kksym`; `--sort vaddr_in_file` +
  llvm-objdump for hot instructions.

## Phase 6: MIUI V5 via MiCode patchrom (kitkat) (2026-12-06) — in progress
- /system now lives in the unallocated tail of super (sectors 15049952 +
  1572864, ext4 label kksystem, 768 MiB); kkshim maps it as dm `kk_sys`
  read-only. Cmdline `kk.system=ramdisk` (out/boot/kk-boot-ramsys.img) keeps
  the ramdisk /system so the tail can be rewritten (tools/kksys-write.sh).
- Patchrom on kkbuild: /srv/patchrom/{build,tools,android,miui}, project
  /srv/patchrom/diting (local patchrom/diting), my tools patchrom/tools ->
  /srv/patchrom/kktools. Steps: `tools/mkmiui.sh stock|prepare|build|image`,
  then `tools/miui-deploy.sh` (WIPE=1 clears app data + /data/system).
- prepare.sh: apktool workspace; pin_res_ids.py gives our framework-res
  MIUI's resource ids (their 4.4.2 table), remap_ids.py rewrites our smali,
  the patchrom base/android smali are remapped too (gen_r_map.py from the
  base's R classes); 3-way patch; resolve_rejects.py (hand fixes);
  hunk_merge.py redoes MIUI's hunks with our dx register allocation and
  labels, with a liveness check (methods it cannot prove are left ours:
  AMS.broadcastIntentLocked, ContextImpl.create*Context,
  GsmServiceStateTracker.pollStateDone).
- Gotchas: attr enum/flag names are implicit ids (a filler
  `<item type="id">` for one segfaults aapt); names an overlay defines as a
  file are copied into the base res; MIUI's Editor needs TextView changes
  (android/clipboard.patch + onTouchEvent returning Z); sign every apk with
  the platform key (sign_all.sh); `make` must start from an empty out/.
- Booting the ramdisk KitKat writes AOSP databases into /data (contacts db
  version 803 > MIUI's 721): miui-deploy stops its framework at once.
- Bluetooth feature xml added: without BluetoothManagerService MIUI's keyguard
  NPEs in connectBLEDevice and SystemUI crash-loops.

## Phase 7: Adreno 730 GPU (2026-12-06) — DONE on KitKat AOSP (MIUI image not rebuilt yet)
- Proof (done): the stock 32-bit Adreno driver renders on our kernel.
  device/xiaomi/diting/gpu/gltest.c (NDK armv7a, API 31) run in the stock tree
  with the stock 32-bit linker (tools/kkstock32-provision.sh adds
  bin/linker, lib/bionic, VNDK v31 lib/ to /data/kkapex): pbuffer 1220x2712,
  "Adreno (TM) 730", "OpenGL ES 3.2 V@0615.95", pixels correct, ~1900 fps
  clear+triangle. kgsl only needs the firmware on the kernel's path:
  a730_sqe.fw, gmu_gen70000.bin, a730_zap.{mdt,b00-b02,mbn,elf} in
  /lib/firmware (stock /vendor/firmware is not searched; for the test they
  were copied into the rootfs by hand -> put them in the ramdisk).
- Driver needs (32-bit /vendor/lib): libEGL_adreno, libGLESv2_adreno, libgsl,
  libllvm-glnext, libadreno_utils + libc++ (VNDK v31), libcutils, liblog,
  libz, libsync, libdmabufheap. Only eglSubDriverAndroid (window surfaces)
  needs the gralloc mapper HIDL stack (qti mapper 2/3/4, libgralloc.qti).
  No ELF TLS, no direct TLS register reads (LP32 bionic ABI is frozen, so
  the structs match KitKat's). But: DT_ANDROID_REL (APS2 packed), RELR,
  GNU hash only, versioned symbols (LIBC, LIBC_N/O/P/R) -> KitKat's linker
  cannot load them as is; 55 libc symbols missing in KitKat's libc
  (stdout/stderr as variables, fdsan, *_l locale, __*_chk, sem_timedwait_monotonic_np, ...).
- Plan: (1) firmware into the ramdisk; (2) teach KitKat's bionic linker GNU
  hash, APS2 + RELR relocations, version-agnostic lookup, and add the missing
  libc symbols; ship the driver + VNDK libc++ in /vendor/lib; prove gltest
  as a KitKat binary; (3) window system: gralloc allocating dma-heap buffers
  in the qti handle layout and the mapper calls eglSubDriverAndroid makes,
  imported into DRM for scanout; (4) SurfaceFlinger on GLES2 (HW), apps get
  GLES 2/3 (MIUI browser's chromium needs it).
- Step 1+2 done (2026-12-06): a KitKat process renders on the GPU.
  /system/bin/kkgltest (plain KitKat binary, ramdisk system): EGL 1.5,
  "Adreno (TM) 730", GLES 3.2, shader link ok, pixels correct, 300 frames
  1220x2712 offscreen at ~1500 fps. Pieces:
  - patches/0012 (KitKat linker): DT_GNU_HASH + DT_VERSYM (hidden versions
    skipped), DT_ANDROID_REL (APS2) and RELR (both tag spellings).
  - patches/0013 (libc bionic/kk_vndk_compat.c) and 0014 (libcutils
    kk_vndk_compat.c): the symbols newer libs import (stdout as variables,
    __*_chk, *_l locale, wide char, __cxa_thread_atexit_impl, atrace bodies,
    property_get_bool, ...).
  - device/xiaomi/diting/gpu: libdmabufheap (KitKat ueventd puts heaps at
    /dev/<name>), libnativewindow (ANativeWindow_* on KitKat's window),
    libhidlbase (C, asm-label C++ names; getService -> null sp,
    castFrom -> Return<sp<>> all zero = 28 bytes, sp at +24), empty mapper
    and gralloc.qti libs so eglSubDriverAndroid loads (eglGetDisplay needs
    it).
  - libllvm-qgl.so (12 MB) is dlopen'ed by libllvm-glnext at the first shader
    compile; without it glnext's fatal-error path aborts (it longjmps to a
    per-thread slot that only exists inside its own compile calls).
  - Debugging: KitKat debuggerd prints pc relative to the r-x mapping, which
    starts at the page of the second PT_LOAD: add that page (eg +0x3000 for
    eglSubDriverAndroid, +0x33000 for glnext) to get the ELF vaddr.
    Error strings were found in the "memory near" heap dumps in dmesg.
  egl.cfg still selects the software renderer.
- Step 3 done (2026-12-06): the driver renders into KitKat windows.
  /system/bin/kkwintest: a SurfaceComposerClient layer, EGL window surface
  from libEGL_adreno on its ANativeWindow, clear + moving triangle, 60 fps
  (vsync) full screen 1220x2712; software SurfaceFlinger composites it
  (checked with tools/kkshot.sh). Pieces:
  - gralloc.diting: handle = the stock qti layout (gralloc/qti_handle.h:
    magic 'gmsm', 2 fds, 23 ints, 112 bytes, private flags USES_ION 0x8 /
    CACHED 0x200 / FRAMEBUFFER 0x1); buffers are dma-bufs from
    /dev/qcom,system (ashmem fallback), width/height aligned with
    libadreno_utils compute_aligned_width_and_height (as the stock gralloc);
    lock/unlock do DMA_BUF_IOCTL_SYNC (cached heap).
  - libhidlbase (gpu/hidlstub.c) emulates IMapper@4.0/IQtiMapper@4.0 and
    IQtiMapperExtensions@1.1 in-process: C structs laid out like the C++
    objects (vptr + virtual base RefBase built by KitKat's RefBase ctor; the
    driver reaches incStrong through vtable[-3]), vtables in the slot order of
    the stock vendor/lib interface libs (dumped from the BpHw* vtables: slot
    offset = position - 4 because of the 3-word prefix). Callbacks are libc++
    std::function: __f_ at +16, operator() = vtable slot 6, args by address.
    The driver asks the extension for fd/size/offset/width/height/format/
    private flags (getPrivateFlags bit 0x8 = "is ION") and getFormatLayout
    (PlaneLayout = 9 x u32) every frame.
  - patches/0015 (libsync): sync_wait falls back to poll() (5.10 sync_file
    has no SYNC_IOC_WAIT: SurfaceFlinger's doGLFenceWait failed with -25),
    sync_merge tries the new SYNC_IOC_MERGE ('>', 3) first.
  - Known: eglQuerySurface says 0x0 until the first swap in kkwintest because
    it skips KitKat libEGL's native_window_api_connect (libEGL does it);
    sync_fence_info (SYNC_IOC_FENCE_INFO) still fails -> "sync_fence_info
    returned NULL" log spam in SurfaceFlinger (FrameTracker only).
  - Testing notes: the screen times out after 60 s on this build (svc power
    stayon does not help, healthd reports no battery): `settings put system
    screen_off_timeout 1800000`; a screen that is off composes nothing, so
    kkshot then pulls a stale /data/system/kkfb.raw.
- Step 4 done (2026-12-06): SurfaceFlinger and apps on the GPU.
  SurfaceFlinger: "Adreno (TM) 730", "OpenGL ES 3.2 V@0615.95", 60 fps, the
  copy to the scanout buffer ~1.2 ms a frame. hwui on in launcher, systemui,
  system_server (asset atlas); Gallery (GLSurfaceView) and Browser (chromium
  WebView, GPU compositing, CSS transforms) render correctly. Pieces:
  - EGL loader: no egl.cfg handling in 4.4; it takes libGLES_* first, so the
    libGLES_agl -> libGLES_android link (mkboot.sh, push-container.sh) is
    gone and it finds lib{EGL,GLESv1_CM,GLESv2}_adreno in /vendor/lib/egl.
    patches/0016: `setprop persist.kk.egl sw` = software libagl again
    (through the loader's emulator path).
  - gralloc: HW_FB buffers are ordinary dma-bufs too (Adreno alignment);
    fb_post locks (DMA_BUF_SYNC_START READ: cache invalidate), copies row by
    row (stride = hnd->width * 4) into the DRM dumb buffer not on screen and
    queues the flip as before; the 27 MB shadow range is gone. Lock/unlock
    sync only in the usage's direction (kept in hnd->gpuaddr per process).
  - patches/0015: sync_fence_info falls back to SYNC_IOC_FILE_INFO ('>', 4)
    converted to the old sync_fence_info_data/sync_pt_info layout (no more
    "sync_fence_info returned NULL").
  - USE_OPENGL_RENDERER := true (BoardConfig), config_avoidGfxAccel false,
    ro.opengles.version=196608 (GLES 3.0, the highest 4.4 knows).
    ro.zygote.disable_gl_preload=1 stays (no driver in zygote).
  - Pitfall: KitKat make does not rebuild objects when only CFLAGS change.
    After flipping USE_OPENGL_RENDERER, libandroid_runtime kept the old
    android_view_GLES20Canvas.o (nIsAvailable false -> no hwui anywhere);
    deleting obj/SHARED_LIBRARIES/libandroid_runtime_intermediates fixed it.
    Check: `strings libandroid_runtime.so | grep nInitCaches`.
  - tools/kkshot.sh forces repaints (`service call SurfaceFlinger 1004`), so
    an idle screen no longer gives a stale dump.
  - Notes: hidlstub answers getSurfaceMetadata_V1 "unsupported" (no qti
    metadata; the driver copes). `dumpsys gfxinfo <pkg>` shows "N kB of
    display lists" when hwui is on.
  - Verified on freshly built images (2026-12-06, kk-boot-ramsys.img via
    fastboot boot): SurfaceFlinger "Adreno (TM) 730", ro.opengles.version
    196608, hwui display lists in systemui/launcher. Pitfall: build.prop is
    not regenerated when only PRODUCT_PROPERTY_OVERRIDES change: delete
    out/.../system/build.prop before `make`. The plain kk-boot.img still
    shows the old software system: its /system is the super tail image.
  - Seen once at boot (not GPU): BatteryService NPE (healthd's service not
    up yet) -> WindowManager never set -> system_server dies in
    showBootMessage; the framework restarts once and comes up.
- MIUI rebuilt on top (2026-12-06): mkmiui stock/prepare/build/image +
  miui-deploy WIPE=1. MIUI's system carries our build.prop (GLES 3) and
  framework-res (config_avoidGfxAccel false) through, no libGLES_agl.
  Booted from the super tail: SurfaceFlinger on Adreno, hwui in systemui and
  the MIUI setup wizard (provision). The first deploy failed at piece 5 with
  a read-back mismatch: /data had ~137 MB free for a 128 MiB piece and its
  read-back. miui-deploy now wipes before writing; FIRST=4 resumed it.
  Still crashing (not GPU): com.miui.guardprovider (scans its own apk,
  dies without a stack trace -> likely a signature check after re-signing;
  it takes securitycenter down with it).
- MIUI app crash fixes (2026-12-06, deployed without wipe, verified):
  - guardprovider: TMS checks the apk signature ("Invaild signature"), so
    sign_all.sh puts MIUI's original GuardProvider.apk back after signing
    (KEEP_MIUI_SIG). KitKat PMS keeps /data of a system app unless its
    signature changed.
  - gps: gps.diting stub HAL (no GNSS receiver) so LocationManager has a gps
    provider (Compass, Gallery).
  - FileExplorer etc.: emulated storage (storage_list.xml overlay, sdcard
    FUSE daemon on /data/media). The sdcard service is `class main`:
    `class late_start` never starts here (it is triggered by fs_mgr's
    "nonencrypted", but kkshim mounts /data).
  - System update entry: KkUpdater (com.android.updater) only toasts
    "not supported".
  - DeskClock "Can't downgrade database 10 -> 7": the AOSP DeskClock db from
    ramdisk boots; `pm clear com.android.deskclock`.
  - Red flashing border: eng build StrictMode;
    persist.sys.strictmode.disable=1 (device.mk and MIUI customize_zip.sh).
  - Wi-Fi icon clipped on the right: MiuiSystemUI signal_cluster_view.xml has
    a -6dip margin; customize_zip.sh rewrites it to -3dip in the binary xml
    (kktools/axml_set_dim.py).
  - Deploy: kksys-write CHUNK_MB (default 32) so a piece and its read-back
    fit in /data's free space; a piece read back empty once (adb hiccup):
    resume with FIRST=<index>.
  - Not fixed: MIUI-only PMS wtf (UserManagerService.systemReady
    PackageMonitor SecurityException); adb dropped once after "Next" in the
    provision wizard (USB debugging was off in MIUI's settings).

## Phase 8: Bluetooth (2026-12-06) — DONE: scan, pairing, A2DP playback (ringtone, touch sounds)
- Hardware: QCA6490 ("HSP") on /dev/ttyHS0 (msm_geni_serial), power through
  /dev/btpower (btpower.ko, ioctl 0xbfad 1/0), firmware on bluetooth_a (vfat):
  hpbtfw21.tlv + hpnv21.bin for this chip (rom 0x0201, soc 0x400c0210,
  board id 0).
- The kernel's hci_uart QCA protocol cannot do it: attached as a line
  discipline (no serdev node) it runs the ROME flow, and this chip answers
  EDL requests with a command complete {status, rtype, len, payload}
  ("QCA Version size mismatch len 15"). So the bring-up is in userspace:
  device/xiaomi/diting/bluetooth/qca_hsp.c (mainline btqca WCN6855 flow):
  power cycle -> 115200, wake byte 0xfd (the ROM never acks it but needs it)
  -> EDL version -> EDL set baud 17 (3.2M, what the stock NVM uses; host via
  termios2 BOTHER) -> second version read to check -> board id -> rampatch
  (download mode 3: no reply until the last segment) -> NVM (a reply per
  segment; deep sleep tag cleared) -> wake byte -> HCI reset. ~2.7 s.
- The firmware runs UART in-band sleep whatever the NVM says: idle, it sends
  0xfe; before talking again 0xfd and waits for our 0xfc. bluedroid's H4
  parser drops those and the controller stalls ("HCI Cmd tout ... Restarting
  BT process", Bluetooth "turns itself off"). libbt-vendor
  (bt_vendor_diting.c) gives bluedroid a socketpair and relays: H4-framed so
  IBS bytes are only taken between packets, acks wake indications, and like
  hci_qca sends 0xfd and waits for 0xfc before transmitting after 100 ms idle.
- bluedroid preload timeout raised to 8 s (bluetooth/include/
  bdroid_buildcfg.h via BOARD_BLUETOOTH_BDROID_BUILDCFG_INCLUDE_DIR; delete
  the bluedroid intermediates after changing it). BD address: bluedroid's
  own (bt_config.xml), written with EDL 0xfc14 (the real one is in modem NV).
- init: bluetooth_a mounted at /bt_firmware (uid bluetooth); ueventd gives
  ttyHS0/btpower to bluetooth. A2DP: audio.a2dp.default + a2dp module in
  audio_policy.conf. kkbtfw = the bring-up from a shell (Bluetooth off first).
- Pitfalls: never run two bring-ups at once (two processes on the tty left
  the chip deaf until a reboot); long `adb shell` sessions get cut, run tools
  detached; adb itself dropped three times during this work (phone UI fine,
  toggling USB debugging brings it back), cause unknown, not BT-specific.
- Seen: every enable goes on -> off -> on once (BluetoothManagerService),
  costs ~3 s, harmless so far.
- Installed by hand in the super-tail /system for testing; the AOSP out/ and
  kk-boot.img have it, the MIUI image needs `mkmiui` rerun to carry it.

## Phase 9: microphone (2026-12-06) — DONE: recording in the MIUI recorder (main mic); user confirmed recording and game sound by ear
- Route: main (bottom) mic = amic1, WCD938x ADC1 -> SoundWire SWR_MIC4 -> TX
  DEC2 -> CODEC_DMA-LPAIF_RXTX-TX-3 -> AGM PCM 101 (card 100). The tinymix
  settings are in native/kkaudio.sh step 4. ADC1 Volume ($KK_MIC_GAIN) is
  1.5 dB per step, useful 0-20 (24 is quieter again); the stock 8 gave speech
  at only -40 dBFS (the stock gain must be in calibration we do not get),
  20 puts it near -20 dBFS. The device kv (0 or HANDSETMIC 0xA3000004)
  makes no level difference.
  The MTP "speaker mic" DMIC path gives zeros. Capture graph: device kv 0,
  stream kv PCM_RECORD, stream MFC 48 kHz mono 16 bit (as the stock agmcap).
- Two processes each running agm_init (our libagmclient shim) break each
  other: agmplay + agmcap together -> -114 / SIGSEGV, and afterwards every
  graph open fails (-131 "graph_set_config", or "send non-persist cal failed
  10") until a reboot restarts the ADSP. So kkaudio now runs one daemon,
  kkagmd (shim/kkagmd.c, built by tools/build-native.sh against the stock
  libagmmixer.so; staged as /kk/stock/kkagmd, run as /data/kk/kkagmd so the
  vendor linker namespace applies). Play thread: out.fifo (WAV) -> PCM 100,
  replaces the agmplay loop. Capture thread: PCM 101 -> in.fifo (raw 48 kHz
  mono s16) while the HAL holds the read end open.
- The stock libagmmixer is older than the open-source agmmixer.h (checked by
  disassembling stock agmplay/agmcap): configure_mfc has no miid argument,
  set_agm_group_mux_config no channels, set_agm_stream_metadata ends in a
  pointer (NULL). kvh2xml values: LineageOS arpal-lx acdbdata/kvh2xml.h.
- tinyalsa dlcloses the AGM plugins on pcm/mixer close while their threads
  still run -> SIGSEGV after every stream (the stock agmplay crashes like
  that on exit too). kkagmd dlopens them RTLD_NODELETE at start.
- HAL (audio_hw.c): input stream opens in.fifo (poll up to 1.5 s for kkagmd),
  resamples 48 kHz to the requested rate (boxcar 48000/rate taps + linear
  interpolation; stereo duplicates), mic mute supported; standby closes the
  FIFO, which stops the capture graph. audio_policy.conf input: 8-48 kHz,
  mono/stereo.
- Verified: speaker 1 kHz tone recorded at -16 dBFS by the raw capture and in
  the MIUI recorder's MP3 (44.1 kHz), ambient around -58 dBFS; play and
  record at the same time; repeated start/stop without crashes.
- kkagmd takes a flock (/data/kk/kkagmd.lock) before touching AGM and exits
  2 if another instance holds it: a test script that failed to stop the
  kkaudio.sh loop (KitKat `ps` shows only "/system/bin/sh", not the script)
  started a second kkagmd and broke the ADSP again. Capture device kv can be
  tried live via /data/kksd/kk/mic_dkv (hex), read at each capture start.
- Media volume stuck at 0 after recording (games silent): the MIUI recorder
  mutes STREAM_MUSIC and turns on silent mode together; MiuiSystemUI's
  PhoneStatusBar$31 saves getStreamVolume(MUSIC), which KitKat returns as 0
  while muted, sets 0 and later "restores" 0. patchrom/tools/
  sysui_music_vol.sh (called from customize_zip.sh) switches it to
  getLastAudibleStreamVolume; verified: "mute ... vol=11", "unmute ...
  lastVol=11". Installed by hand in /system/priv-app (then stop; start).
  To bring volume back by hand: service call audio 8 i32 3 i32 11 i32 0
  s16 com.android.shell (IAudioService.setStreamVolume = 8 in this build).
- Installed: HAL + audio_policy.conf by hand in the super-tail /system;
  kkagmd and kkaudio.sh are in kk-boot.img (rebuilt). MIUI image: rerun
  mkmiui. Not done: the second (top) mic, earpiece, calls.

## Phase 10: brightness, status bar corners, clock, HTTPS, browser (2026-12-06) — DONE
- Brightness: new lights HAL lights.diting (device/xiaomi/diting/lights/,
  in device.mk), backlight only. Panel L12 /sys/class/backlight/
  panel0-backlight/brightness takes 0..4095, 2047 is normal maximum (above
  is HBM); the slider's 0..255 maps with a square curve to 1..2047 (0 =
  off). Verified: setting 120 -> 454 on the panel. Auto-brightness: Phase 11.
- Status bar: rows padded 16dip, notification icon area keeps 150dip on its
  right so icons end before the camera hole (x 577-643); recorder / in-call
  / drive-mode bars had no padding at all (recorder icon at x 0 under the
  corner): axml_set_attr.py can now insert an attribute (OLD = none), they
  get 16dip each side. Checked by screenshot with a recording running. All
  in customize_zip.sh; installed by hand (kkbuild /srv/patchrom/kktest).
- Clock: the clock stayed in 1970 (no RTC write access, no /dev/alarm), so
  every certificate looked "not yet valid". Patch 0017: SystemClock sets the
  time with settimeofday when /dev/alarm is missing; AlarmManagerService
  gets a TFD_TIMER_CANCEL_ON_SET timerfd so a clock change still sends
  TIME_SET and reschedules RTC alarms. After that NetworkTimeUpdateService
  once "set" the time to the phone's own 1970 value right as
  GpsLocationProvider got correct NTP time from the same pool: most likely a
  Kiss-o'-Death (rate limit) reply to the second simultaneous request, which
  KitKat's SntpClient accepts (offset ~0). patchrom/tools/sntp_check.sh
  makes SntpClient reject stratum 0/>15 and non-server modes (like Android
  7); NetworkTimeUpdateService then retries. After a framework restart from
  1970 the time came from NTP within a minute. (The AOSP-image SntpClient
  source is not patched.) Timezone is unset (GMT) until chosen in Settings.
  Setting the time by hand: service call alarm 2 i32 LOW i32 HIGH (ms).
- HTTPS: /system/etc/security/cacerts replaced by
  device/xiaomi/diting/cacerts (147 roots from the stock conscrypt APEX,
  subject_hash_old names, 2 expired removed); old set kept on the phone as
  cacerts.kk-old. Verified in the MIUI browser: baidu.com and
  letsencrypt.org (ISRG Root X1) load with the lock icon.
- WebView: KitKat's system WebView is Chromium 30 inside framework
  (libwebviewchromium), not an updatable app; it cannot be swapped for a new
  one. Modern sites render badly (letsencrypt.org: giant unstyled SVGs).
  Done instead: Bromite 81.0.4044.127 (Chromium 81, the last Chromium for
  4.4; user chose it over Firefox 68), device/xiaomi/diting/apps/Bromite,
  system app + libs in /system/vendor/lib (README there: the crazy linker
  treats every "/system/..." path as a system library and fails). Not
  re-signed by sign_all.sh. Verified: m.bilibili.com renders properly,
  HTTPS OK; sites using 2022+ CSS (github.com, letsencrypt.org) are partly
  unstyled. /data had 10 MB free: moved my debug leftovers (/data/local/tmp,
  /data/kksd/kksym) to backup/phone-scratch-20261206. strace (AOSP
  xbin/strace) + setprop wrap.<pkg> "/data/local/tmp/strace -f -o ..."
  traces an app from its start.
- MIUI image: rerun mkboot (stock /system with 0017 libs, lights) + mkmiui.

## Phase 11: sensors, automatic brightness (2026-12-06) — DONE (ambient light, accelerometer, proximity)
- The sensors are behind the Qualcomm Sensor Core (SSC) in the SLPI's sensors
  user PD (not the ADSP). Stock: /sys/kernel/boot_slpi + /vendor/bin/sscrpcd
  sensorspd (FastRPC listener: the PD loads libraries from the dsp partition,
  /vendor/dsp/sdsp, and its registry/calibration from persist/sensors) +
  the 64-bit sensors HAL (libssc, protobuf, HIDL multihal).
- Here: native/kksensors.sh (service kksensors, started by rproc.sh after
  kkaudio, which mounts the stock tree): `echo start` to the slpi
  remoteproc, dsp_<slot> mounted ext4 ro,noload in the stock tree, persist
  mounted read-write (the PD writes its registry to persist/sensors; with
  persist read-only its registry calls failed in a loop,
  "open_mod_table_handle_invoke failed ... 0x1e"), then the stock sscrpcd in
  a restart loop. (Until 2026-12-06 persist was ro with a writable copy of
  sensors/ in /data/kksd/persist; since KitKat is the only system now it is
  the real partition rw, stock's options noatime,nosuid,nodev,barrier=1.
  Image of persist from before: backup/persist/persist-20261206.img, the old
  copies: backup/persist/kksd-persist-copies-20261206.tgz.)
- sensors.diting (device/xiaomi/diting/sensors, 32-bit KitKat HAL, API 0.1)
  speaks to the SSC itself: QMI service 400 over QRTR, hand-encoded protobuf
  (ssc.c): SUID lookup of "ambient_light" via the SUID sensor
  (abab...ab, msg 512 -> event 768), on-change config (msg 514), events
  msg 1025 sns_std_sensor_event data[0] = lux (then the raw channels).
  Lazy connect in poll() (SSC is up ~9 s after boot, after SensorService).
  kkssc (same dir, NDK static) is a test tool: kkssc [data_type [s [Hz]]].
  persist/sensors/sensors_list.txt lists the SSC's data types (accel, gyro,
  mag, proximity, ambient_light(_back), cct_*, ...): more sensors are the
  same code with another data type.
- Framework: config_automatic_brightness_available and the lux/backlight
  arrays were false/empty: device overlay config.xml now has them (13 lux
  bands 2..8000 -> 12..255). On the phone by hand: patchrom
  framework-res/res edited with patchrom/tools/fwres_autobright.py, `make
  out/framework-res.apk`, platform-signed (old one in backup/kk-system). The
  patchrom framework-res comes from stockrom, so the next MIUI build needs a
  stockrom from an AOSP build with the new overlay (or run that script after
  prepare). (aapt's --wlan-replace garbles a few translated strings
  differently on every run; harmless.)
- Verified after a fastboot boot: SSC connected at 9 s, mAmbientLux 28 ->
  backlight 138, no FastRPC errors. Not checked: how much the under-display
  sensor sees of the screen's own light (stock compensates in the SSC with
  display info we do not send).
- Accelerometer + proximity added (same HAL, handles 1 accel, 2 light,
  3 proximity). accel: SSC "accel" (LSM6DSO), sample-rate config (msg 513)
  from setDelay, 5-200 Hz, data already in Android axes (flat face up:
  0, 0.4, 9.9). proximity: SSC "proximity" is Xiaomi's own algorithm
  (attribute vendor "XiaoMi(V1.1)"; stock also has ultrasound / touch
  sub-HALs). Events seen: 769 {1: 0, 2: 0, 3: 3} and 1031 {1: 0, 2: 0,
  3: counter}; taken as near_far in field 1 (sns_proximity_event_type: 0 far,
  1 near; stock HAL logs "near_far", drops status 0), reported 0 / 5 cm,
  far until the SSC says otherwise. NEAR not yet seen (needs a hand over
  the sensor). Event timestamps: SSC QTimer ticks (19.2 MHz) + the smallest
  observed boottime offset. sensor feature xmls in device.mk.
- Verified: with the screen on, WindowManager and DisplayPowerController
  keep accel and light active (auto-rotate setting was already on).
- Auto-rotate confirmed by the user. Proximity NEAR confirmed: covering the
  sensor turns field 1 of 769/1031 from 0 to 1 (HAL mapping right; a call
  test is still to do).
- Auto brightness, round 2 (user: "does not follow the light, slider does
  nothing, slider at the top is darker than manual 255"):
  - Slider: MIUI ToggleManager and KK DPC only use screen_auto_brightness_adj
    when persist.power.useautobrightadj is true (default false on 4.4).
    device.mk PRODUCT_PROPERTY_OVERRIDES + customize_zip.sh build.prop line.
  - The "ambient_light" SSC sensor reports once on enable and then only when
    the display state changes (seen: events exactly when the backlight was
    written), not when the room light does - covering it for 45 s gave no
    event. Xiaomi's stock HAL knows many ALS variants (strings in
    sensors.ssc.so); "ambient_light_cal_strm" streams the calibrated lux
    (same scale, + RGBC) at ~4 Hz. sensors.diting now streams it at 5 Hz
    (fixed, setDelay ignored) and falls back to "ambient_light".
    (ambient_light_back_strm also streams: the rear light sensor.)
  - patchrom/tools/dpc_autobright.sh (services.jar, in customize_zip.sh):
    debounce 4 s/8 s -> 2 s/4 s; the adjustment is a linear blend instead of
    KK's gamma 3^-adj (adj 1 -> 255 at any lux, -1 -> minimum).
  - Curve raised (overlay + fwres_autobright.py, which now also replaces
    filled arrays): 0..8000 lux -> 25..255 (lights.diting squares the
    0-255 value: 255 = 2047). At 29 lux: 97 -> backlight 493 (was 169).
  - User confirmed: brightness follows the light, slider at the top is as
    bright as manual maximum. In auto mode the slider is the adjustment,
    so it does not move with the light (KitKat/MIUI V5 behaviour).
- Torch: MiuiSystemUI TorchServiceView writes /sys/class/leds/flashlight or
  spotlight, else opens the camera (none here). The PMIC flash needs
  led:torch_N (current 0..500) + led:switch_0 (fire). torch_leds.sh
  (services.jar): LightsService setFlashlightEnabled writes torch_0/1 = 150
  and switch_0; sysui_torch.sh (MiuiSystemUI): FLASH_DEVICES[0] =
  led:torch_0 and the write goes through IHardwareService. init.diting.rc
  chowns the three nodes to system. User confirmed: torch on/off works.
- Vibration: no timed_output; the motor is the input FF device
  qcom-hv-haptics (FF_CONSTANT + FF_GAIN). Patch 0018: libhardware_legacy
  vibrator.c falls back to an FF_CONSTANT effect (level 0x7fff, length =
  ms) on the first /dev/input/event* with FF_CONSTANT (system_server is in
  group input). User confirmed: vibration works.
- On the phone by hand (backups in backup/kk-system): services.jar
  (dpc + torch), MiuiSystemUI.apk (torch), framework-res.apk (curve),
  libhardware_legacy.so, sensors.diting.so; torch nodes chowned by hand
  until the next boot image. Next MIUI image: rerun mkboot + mkmiui.
- Packaged (2026-12-06): full AOSP make, mkboot (kk-boot.img and
  kk-boot-ramsys.img), mkmiui stock/prepare/build/image (all patch scripts
  ran; image checked: curve 25..255, props, HAL/lib md5 = AOSP, services.jar
  and SystemUI markers), miui-deploy without wipe. Found on that boot: at
  7 s the SSC had not registered its sensors yet, the HAL fell back to
  "ambient_light" for good. Fixed: a missing type is retried for ~10
  connects (~20 s) before the fallback is used, and the fallback only holds
  for that connection. Rebuilt sensors.diting installed into the super-tail
  /system by hand (remount rw), mkboot rerun, so the next mkmiui carries it.
  Verified after a cold fastboot boot: ambient_light_cal_strm at 9.5 s,
  light streaming, torch nodes owned by system, torch and vibrator OK.
  Physical rotation not tested by me.

## Phase 12: modem, SIM (2026-12-06) — SIM read DONE; network registration DONE; mobile data DONE (IPv4); voice calls coded, real-call test pending

- Modem (MPSS, remoteproc2) boots from kkmodem.sh (started by rproc.sh
  after kksensors): stock rmt_storage + tftp_server in the stock tree. EFS
  (modemst1/2, fsg, fsc) and persist rfs/hlos_rfs: the real partitions
  since 2026-12-06 (see below; first loop devices over copies in
  /data/kksd), originals in backup/efs and backup/persist. /firmware is mounted uid/gid 1000,
  dmask 227 / fmask 337 for tftp_server (uid 2903).
- MCFG: the modem reads /readonly/mbnconfig (= /data/vendor/mbnconfig) and
  the stock mbnota fills it from the modem partition. kkmodem.sh now does
  the same (and modem_config), whenever mbn_build_utc.txt changes. Selected
  configs (PDC): hw + the sw config stock picks for the SIM, matching stock.
- RIL: ril/qmi.c (QMI over QRTR, the modem is node 0) + ril/kkril.c
  (libkkril for KitKat rild, RIL v9): SIM status, SIM_IO (2G GET RESPONSE
  from the USIM FCP), IMSI, IMEI/SV, baseband, radio power, operator,
  registration, signal. Re-puts the modem online after a modem restart.
  Test tool probe/kkqmi (ls, call, callw for async replies, uim, listen).
  device.mk: rild + libkkril + gsm feature; ro.radio.noril removed.
- services.jar: nss_bandwidth.sh (in customize_zip) — NetworkStatsService
  advisePersistThreshold returned instead of throwing without xt_qtaguid,
  else system_server crash-loops once a SIM is present.
- Result: gsm.sim.state READY, SIM records read, the status bar shows the
  SIM (no service).
- Open: no registration. NAS says NOT_PROVISIONED for the home network and
  "registration restriction" = LIMITED (stock: unrestricted, LTE band 7 in
  service at the same place, same EFS/MCFG/UIM state/dual-standby). UIM
  config, provisioning session (gw primary active), dual standby pref
  (single standby, primary active) are identical. Replaying the stock
  qcril's init QMI sets (captured with uprobes on stock libc sendto during
  a qcrilNrd restart: DMS 0x54/0x5e/0x64/0x7d, NAS 0x33 TLV 0x2e, UIM 0x76,
  LPM -> online) did not change it; NAS 0x33 TLV 0x1f=0 is accepted but
  ignored. Running stock qcrilNrd in the stock tree is possible (private
  binderfs for the chroot, stock servicemanager/hwservicemanager/
  vndservicemanager, suspend HAL, pm-service, selinuxfs with deny_unknown
  0, hwservicemanager.ready/servicemanager.ready props, kkchroot -u), but
  its Xiaomi OEM thread then did a modem SSR and the phone rebooted (into
  stock). Next: capture the stock sequence at a modem cold boot (not a
  qcril restart), or run qcrilNrd with persist.vendor.ssr.restart_level=
  ALL_ENABLE preset.
- REGISTRATION DONE (2026-12-06, later). Cause: the EFS copy in
  /data/kksd/efs (taken once, then kept and written by the modem under
  KitKat, including during the experiments above) had drifted: network
  selection held a "limited" mode (NAS 0x34 has no TLV 0x16 then, 0x1d = 2)
  and the modem did not register even after that was set back to automatic
  (NAS 0x33 0x16=00.. with 0x17=00; 0x17 is needed or it is ignored). A
  fresh copy of the partitions (stock had just registered on them) fixed it:
  LTE full service ~19 s after boot, GsmSST regState 1, signal in the status
  bar. kkmodem.sh first copied the EFS into RAM on every boot; then the
  user decided KitKat becomes the phone's only system (whole disk, final
  deliverable a full fastboot flash package), so the modem now uses the
  real modemst1/2, fsg, fsc partitions exactly like stock (by-name symlinks
  for rmt_storage; originals in backup/efs). Verified: LTE ~17 s after boot. Old copies:
  backed up to backup/efs/kk-drifted-20261206 (latest/ = as last used,
  old-20261206/ = the copy before the last experiments; md5 in local.md5)
  and removed from the phone.
- Pitfalls found on the way: the modem is DSDS (stock HW MBN); an unbound
  NAS client is not reliably SIM 1's subscription (unbound 0x25 said
  NOT_PROVISIONED while bound-to-0 said OK). kkril now binds NAS to the
  primary subscription (0x45 01=00); kkqmi: KKQMI_BIND=N binds NAS/DMS
  first. NAS 0x33 (Set System Selection Preference) TLV ids differ from
  0x34's: 0x1D = TD-SCDMA bands (u64), 0x1E acq order, 0x1F restriction,
  0x21 usage, 0x23 voice domain (libqmi qmi-service-nas.json). NAS 0x21
  network scan works (RF fine). The Xiaomi QMI service 0xffe4 msg 2/3 op 4/5
  calls in the stock boot trace are reads. IPA (gsim, ipam, ipanetm,
  rmnet_ctl, rmnet_core from vendor_dlkm) loads fine at runtime and brings
  up rmnet_ipa + the AP-side IPA QMI service after a modem restart (needed
  for mobile data later, not for registration). Stock qcrilNrd in the
  chroot: also needs $R/dev/hwbinder and vndbinder symlinks; it cannot get
  persist.vendor.ssr.restart_level (KitKat property names max 31 chars) and
  rewrites the modem's MBN txt paths (no Xiaomi product props) — avoid it.
  remoteproc mss "recovery" is disabled by default under KitKat, so a modem
  crash reboots the phone; echo enabled > .../remoteproc2/recovery for tests.
- Mobile data (2026-12-06): DONE, IPv4. Status bar 4G, DNS + ping over
  rmnet_data0, Wi-Fi takes over again when it connects (KitKat tears mobile
  down, "dataDisabled"), back to mobile when Wi-Fi is off. Pieces:
  - IPA/rmnet modules (modules/ipa, order.txt: stock modules.load order,
    rmnet_perf after rmnet_shs) loaded by rproc.sh before the modem starts.
    ipa_clientsm (+ rndisipam it needs) is REQUIRED: ipam registers its API
    with ipa_fmwk ("IPA driver is now in ready state") only once its clients
    have registered (ipa3_notify_clients_registered); without it rmnet_ipa0
    never appears and every ipa_get_ep_mapping() WARNs ("Embedded datapath
    not supported").
  - Stock netmgrd in the stock tree (native/kkdata.sh, service kkdata,
    started by rproc.sh): DPM open port, WDA data format (QMAPv5, agg),
    rmnet_data0..5 = mux 1..6 + reverse links, a WDS client per mux; it
    brings the link up and sets the address when a call on its mux comes up.
    Its netd client waits forever for Android's netd HIDL HAL, main init then
    never reaches netmgr_sscm3_register and the first call aborts it
    ("netmgr_sscm3.c, 178: assertion (a) failed"): LD_PRELOAD of
    /kk/libkknetd.so (shim/kknetd.c, stubs of the 9 NetmgrNetdClient* C
    calls; copied to $R/data/vendor/kk, a path the vendor linker namespace
    accepts). No service managers needed then. /dev/socket/netmgr must be
    owned by radio (netmgrd drops to 1001) or "netmgr_unix_listener_init
    failed"; recovery_info emptied at start like netmgrd.rc. Stock
    netmgr_config.xml unchanged.
  - libkkril: SETUP/DEACTIVATE_DATA_CALL, DATA_CALL_LIST, LAST_DATA_CALL_
    FAIL_CAUSE: per call a WDS client bound to mux i+1 (0xA2: ep {4 embedded,
    1}, mux), START_NETWORK (APN, auth, IPv4), GET_RUNTIME_SETTINGS for
    address/DNS/gateway, ifname rmnet_data<i>; WDS 0x22 "disconnected"
    indications (polled) -> UNSOL_DATA_CALL_LIST_CHANGED. Up to 4 calls.
    Also: reconnect all QMI clients when a socket fails (modem restart; not
    tested yet) and a fix for the radio tech (was always 0: the TLV length
    variable was reused), so the status bar shows 4G.
  - APNs: KitKat had no /system/etc/apns-conf.xml. rootdir/apns-conf.xml =
    stock's list (same format version 8; TelephonyProvider ignores a file of
    another version), in device.mk. Installed by hand on the phone's
    /system (with libkkril) and telephony.db removed to reload; the next
    system build and mkmiui must carry both.
  - Recipe found by stracing netmgrd's QMI (qrtr sendto decode): kkqmi now
    takes several requests on one client ("call SVC MSG T=.. + MSG T=..").
  - Not yet: IPv6 (IPV4V6 APNs get IPv4 only), MMS over mobile, tethering.
- Voice calls (2026-12-06, code done, dry-run OK; real call not tested yet):
  - On LTE the modem registers CS+PS (NAS sys info srv_domain 3), so calls
    go by CS fallback without IMS. Voice domain pref reads "PS preferred";
    if calls fail, set CS preferred.
  - libkkril, QMI VOICE (svc 9): bind subscription 0x44 TLV 0x01=0 (0x10
    is rejected), indication register 0x03 (0x10 DTMF, 0x12 supps, 0x13
    call events), DIAL 0x20 (0x01 number without length prefix, 0x10 type
    0, 0x11 CLIR), END 0x21, ANSWER 0x22, START/STOP DTMF 0x29/0x2A,
    ALL_CALL_STATUS ind 0x2E (0x01 calls, 7 bytes each: id state type dir
    mode mpty als; 0x10 numbers: id pi len digits; 0x14 end reasons, guessed
    from the Qualcomm IDL), GET_ALL_CALL_INFO 0x2F (0x10, 0x11, 0x15),
    MANAGE_CALLS 0x31 (1 release held/waiting, 2 release active accept, 3
    hold active accept, 5 conference). A thread polls the VOICE socket and
    queues voice_event on libril's event thread, so all QMI stays on one
    thread. RIL indexes 1..7 are slots mapped to QMI call ids.
  - Mute: the MIUI phone app mutes through the RIL (its
    send_mic_mute_to_AudioManager is false, a prebuilt: no overlay). kkril
    writes /data/kksd/kkaudio/ril_mute (rild is in the audio group);
    kkagmd polls it during a call. The overlay for the AOSP TeleService
    (overlay/packages/services/Telephony) sends it through AudioManager.
  - Audio: audio HAL holds /data/kksd/kkaudio/voice.fifo open while the mode
    is IN_CALL, writes "d handset|speaker" (routing) and "m 0|1"; kkagmd's
    voice thread sets the graph up like PAL's SessionAlsaVoice: hostless
    PCMs VOICEMMODE1p (106) / VOICEMMODE1c (108) (AGM controls are named
    after card-defs: "VOICEMMODE1p metadata", not "PCM106"), stream KV
    VOICE_CALL_RX/TX + VSID 0xB3000001 (+ STREAMPP_RX default), device KVs
    HANDSET 0xA2000004 (or SPEAKER) + DEVICEPP_RX_VOICE_DEFAULT, HANDSETMIC
    + DEVICEPP_TX_VOICE_FLUENCE_ENDFIRE (2 mics; SMECNS with 1 mic fails
    graph open), then VCPM params (module instance 4): VSID 0x080011BC
    (0x11C05000) on RX, TX channel info 0x08001310 {vsid, 2}; TDM slot mask
    (TAG 0xC0000040, key 0xE0000000). Constants from the stock libar-pal.so
    (rodata literals of payloadSetVSID etc.) and libagmmixer. Stream-device
    metadata needs the full layout (ckv count + property), or the stock
    AGM reads past the blob and kkagmd segfaults.
  - Mixer: earpiece = top amp (T) in receiver mode ("T Enable RCV Pin
    Control" 1, gain KK_RCV_GAIN 10, B amp off; stock path "handset");
    mics = stock "handset-dmic-endfire" (amic1 DEC1 + amic5 DEC3; the
    codec DMA endpoint must deliver 2 channels). Restored after the call.
  - Playback yields to the call (same amp backend): kkagmd drops the HAL's
    data and keeps its graph closed while voice_active.
  - audio_policy.conf: EARPIECE added to attached and primary devices.
  - Voice volume: VCPM_PARAM_ID_CAL_KEYS 0x0800116B on RX {vsid, 3,
    {0x08001166 level, idx}, {0x080011B6 boost, 0}, {0x08001167 BWE, 0}},
    idx = (100 - pct) * 11 / 100 + 0.5 (0 = loudest; max index 11 from the
    stock SessionAlsaVoice constructor; PAL default 40% = 7). Unset, the
    first test call was distorted (probably index 0). HAL set_voice_volume
    -> "v PCT".
  - First real test (2026-12-06): outgoing call works (CSFB, ended with
    reason 145 normal clearing); incoming did not ring (no VOICE indication
    at all, being captured); the call ended up on the speaker (routing
    earpiece|speaker was taken as speaker: earpiece now wins).
  - Incoming calls: the modem sent no VOICE indication at all (call never
    reached the UE side). Its voice domain preference was PS preferred
    (NAS Get Sys Sel Pref 0x34 TLV 0x20 = 3), so the UE advertises IMS
    voice; with no IMS here MT calls are likely routed to IMS. kkril now
    sets NAS 0x33 TLV 0x23 = 0 (CS only), change duration 0 (this power
    cycle, not NV) at every connect. Retest pending (if still nothing,
    toggle airplane mode to force a re-attach/TAU).
  - Amps in calls: earpiece = T in receiver mode from ASP, gain 13, handset
    tuning; speakerphone = both through the DSP with the handfree tunings (T
    gain 14) as stock "speaker-mono-2"; back to music after.
  - Not yet: TTY, HD voice, call recording, USSD, SMS.

