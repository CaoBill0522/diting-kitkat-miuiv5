# MIUI V5 / AOSP 4.4.4 KitKat on Xiaomi 12T Pro (diting)

> **English summary.** A from-scratch port of 32-bit AOSP 4.4.4 (KitKat) and,
> on top of it, MIUI V5 (MiCode patchrom, `kitkat` branch) to the Xiaomi 12T
> Pro / Redmi K50 Ultra (`diting`, Snapdragon 8+ Gen 1 / SM8475), running on
> the **stock GKI 5.10 kernel** with the stock vendor blobs reused through
> small shims. Display (Adreno 730 GLES), touch, Wi-Fi, Bluetooth (A2DP),
> speaker and mic, sensors with auto-brightness, torch, vibration, SIM,
> LTE registration, mobile data and outgoing calls work. Work in progress,
> paused 2026-12-06. Proprietary files the build needs are included (see
> [BLOBS.md](BLOBS.md)); prebuilt images are in the
> [v0.1-20261206 release](https://github.com/CaoBill0522/diting-kitkat-miuiv5/releases/tag/v0.1-20261206).
> Device backups are never published. Status and to-do: [STATUS.md](STATUS.md).
> Full engineering log: [PLAN.md](PLAN.md).

在小米 12T Pro / 红米 K50 至尊版（代号 `diting`，骁龙 8+ Gen 1，SM8475）上，
用**官方 GKI 5.10 内核**从零移植 32 位 AOSP 4.4.4（KitKat），再在它上面跑
MIUI V5（MiCode patchrom 的 `kitkat` 分支）。官方 vendor 里的闭源驱动和守护进程
尽量原样复用，用一些小 shim 把 2014 年的 KitKat 和 2022 年的 Android 12/13
vendor 接起来。

**状态：暂停中（2026-12-06）**。能用的和还没做的，见 [STATUS.md](STATUS.md)。
每一步的实测、踩坑和原因都记在 [PLAN.md](PLAN.md)（按 Phase 分节，中英混写）。

> ⚠️ 这是个人实验项目。会碰到真实分区（EFS、persist、super 尾部空闲区、opcust）。
> 没有完整理解 PLAN.md 之前不要在自己的手机上运行这里的脚本，很可能变砖或者丢失
> IMEI / 校准数据。动手前务必完整备份所有分区。

---

## 现在能用什么

| 功能 | 状态 | 做法（细节见 PLAN.md 对应 Phase） |
|---|---|---|
| 原生启动 | ✅ | `fastboot boot` 官方内核 + 自制 ramdisk；`/init` 是 arm64 静态 shim（`shim/kkshim.c`），加载模块后 exec KitKat 32 位 init |
| 显示 / GPU | ✅ | 自写 `gralloc.diting`（DRM + dma-heap）；官方 32 位 Adreno 730 GLES 驱动直接跑在 KitKat 里（linker/libc 补丁 + HIDL stub） |
| 触摸 | ✅ | 官方 vendor_dlkm 的 goodix_core + xiaomi_touch |
| Wi-Fi | ✅ | 官方 qca_cld3 驱动 + 固件，KitKat wpa_supplicant |
| 蓝牙 | ✅ 扫描/配对/A2DP | 用户态 QCA6490 初始化（`bluetooth/qca_hsp.c`）+ libbt-vendor 里的 IBS 中继 |
| 扬声器 / 麦克风 | ✅ | KitKat HAL → FIFO → `kkagmd`（64 位，跑在只读的官方 vendor 树里，调用官方 AGM/PAL 栈） |
| 传感器 | ✅ 光感、加速度、距离 | 官方 sscrpcd + 自写 HAL 直接讲 SSC QMI/protobuf；自动亮度可用 |
| 手电 / 振动 / 亮度 | ✅ | lights HAL、input FF 振动补丁 |
| SIM / 注册 / 数据 | ✅ LTE、IPv4 数据 | 自写 RIL `libkkril`（QMI over QRTR），官方 rmt_storage / tftp_server / netmgrd |
| 打电话 | ⚠️ 能打出 | QMI VOICE + AGM voice 图；**来电和通话音质待复测** |
| MIUI V5 | ✅ 能进桌面 | patchrom 流水线（`patchrom/` + `tools/mkmiui.sh`），系统镜像放在 super 尾部空闲区 |
| 相机 / GPS / 指纹 / NFC / 红外 | ❌ | 未开始 |

## 架构一览

```
                 ┌───────────────── KitKat 4.4.4 (32-bit, MIUI V5) ─────────────────┐
 boot.img:       │ system_server, SurfaceFlinger, apps                                │
 stock GKI 5.10  │ HALs: gralloc.diting  audio.primary.diting  sensors.diting        │
 + our ramdisk   │       lights.diting   bluetooth (libbt-vendor)  libkkril (rild)   │
   /init=kkshim  └──────┬───────────────┬───────────────┬────────────────┬──────────┘
                        │ DRM/dma-heap  │ FIFO          │ QMI/QRTR       │ binder (64-bit ABI patch)
                        ▼               ▼               ▼                ▼
             Adreno 32-bit GLES   kkagmd (64-bit)   modem / SLPI     servicemanager
             (stock, in KitKat)   in read-only      ADSP via stock   
                                  stock vendor tree rmt_storage, sscrpcd, netmgrd
```

- **分区用法**：`/system` = super 末尾未分配区里的 768 MiB ext4（dm 只读映射）；
  `/data` = opcust 分区（400 MiB，ext4，标签 `kkdata`）；官方 vendor/system/odm/
  vendor_dlkm 只读映射成"官方树"，给 64 位守护进程用（`shim/kkdm.c`、`kkchroot.c`）。
- **boot**：目前一直用 `fastboot boot out/boot/kk-boot.img` 启动，**没有刷写** boot /
  vendor_boot；不 fastboot boot 就会回到原厂系统。
- **日志**：KitKat 的 liblog 写 `/dev/kmsg`，用 `dmesg` 看（没有 logcat 设备）。

## 目录

| 路径 | 内容 |
|---|---|
| `PLAN.md` | 工程日志：每个 Phase 的做法、实测结果、坑 |
| `STATUS.md` | 当前状态、未完成清单、下次怎么接着做 |
| `BLOBS.md` | 没放进仓库的闭源文件清单和提取来源 |
| `device/xiaomi/diting/` | 设备树：`BoardConfig.mk`、`device.mk`、overlay、rootdir（init rc） |
| `  audio/` | `audio.primary.diting` HAL（FIFO 到 kkagmd，通话路由） |
| `  bluetooth/` | libbt-vendor + QCA6490 HSP 初始化 |
| `  gralloc/`, `gpu/` | DRM gralloc；Adreno 需要的 HIDL/nativewindow stub |
| `  ril/` | `libkkril`（RIL v9）、`qmi.c`（QMI over QRTR）、调试工具 `kkqmi` |
| `  sensors/`, `lights/`, `gps/` | HAL |
| `  shim/` | arm64 静态工具：`kkshim`（/init）、`kkagmd`（音频）、`kkdm`、`kkchroot`、`kkpdmapper`、`kklogd`、`kknetd` |
| `  native/` | 启动时跑的脚本：rproc（ADSP）、kkaudio、kksensors、kkmodem、kkdata、wlan、usbbind |
| `  container/` | P2 阶段在原厂系统里 chroot 跑 KitKat 用的工具 |
| `patches/` | 对 AOSP 4.4.4 源码的补丁（首行 `# project: <路径>`）：binder 64 位、linker GNU hash/RELR、kmsg 日志等 |
| `patchrom/diting/` | MIUI V5 patchrom 设备工程（makefile、prepare、customize_zip、签名） |
| `patchrom/tools/` | patchrom 辅助脚本：资源 id 固定、smali 重映射、寄存器感知合并、各种 smali 补丁 |
| `tools/` | 打包/部署：`mkboot.sh`、`mksystem.sh`、`mkmiui.sh`、`kksys-write.sh`、`miui-deploy.sh`、`kkboot.sh`、`build-native.sh` |
| `tools/mkbootimg` | AOSP mkbootimg（git submodule） |
| `docker/` | 编译容器：Ubuntu 14.04 + OpenJDK 6（编 KitKat）、repo sync 容器 |
| `probe/` | 早期探测程序的源码，以及预编译的 arm64 辅助程序 |

## 怎么编译（简要）

需要：x86_64 Linux（或 Docker + Rosetta）、`android-4.4.4_r2` 源码、Android NDK（r23+，
编 arm64 shim）、原厂 ROM 里提取的闭源文件（见 BLOBS.md）。

```bash
git clone --recursive https://github.com/CaoBill0522/diting-kitkat-miuiv5
docker build -t kk-build -f docker/Dockerfile.build docker/
# 源码放在大小写敏感的卷里：repo init -u https://android.googlesource.com/platform/manifest -b android-4.4.4_r2 --depth=1
./kk.sh 'make -j12'                 # 同步设备树、打 patches/、lunch full_diting-eng、编译
tools/build-native.sh               # NDK 编 shim/ 下的 arm64 工具 -> probe/、device/.../stock/bin/
tools/mkboot.sh                     # 打包 out/boot/kk-boot.img（KK_REMOTE=1 时在远程编译机上做）
tools/mkmiui.sh stock|prepare|build|image   # MIUI V5 系统镜像（需要 MiCode patchrom 源码）
```

作者实际是在一台远程 Linux 服务器（ssh 别名 `kkbuild`）上编译，脚本里的
`ssh kkbuild …`、`/srv/aosp`、`/srv/patchrom` 都是那台机器上的路径，换环境要改。

启动（只是临时启动，不刷写）：

```bash
fastboot boot out/boot/kk-boot.img
```

## 没有包含的东西

- `backup/`：原厂分区备份（EFS/modem NV 含 IMEI、persist 含校准和密钥）——**绝不公开**。
- `out/logs/`：调试日志，含个人设备和网络信息，不公开。

## 预编译文件和闭源文件

- 编译需要的闭源固件、内核模块、Adreno 库和 Bromite apk 已经在仓库里，来源见 [BLOBS.md](BLOBS.md)。
  它们的版权属于各自的厂商。
- 编译产物（boot 镜像、MIUI 系统镜像、`out/` 的其余部分）和原厂解包（`stock/`）在
  Release [v0.1-20261206](https://github.com/CaoBill0522/diting-kitkat-miuiv5/releases/tag/v0.1-20261206)。
  恢复方法见 BLOBS.md。

## 致谢 / 上游

- AOSP（Apache 2.0）、MiCode patchrom（`kitkat` 分支）、Bromite 81。
- 原厂 Xiaomi HyperOS 固件里的 vendor 驱动和守护进程（不随仓库分发）。

本仓库自己写的代码（设备树、shim、HAL、RIL、脚本、补丁）以 Apache License 2.0 发布，
与 AOSP 一致；patches/ 里的补丁遵循各自上游项目的许可证。
