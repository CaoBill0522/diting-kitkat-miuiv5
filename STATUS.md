# 当前状态和待办（2026-12-06 暂停时）

## 手机上现在是什么样

- 原厂 HyperOS 仍在（boot / vendor_boot **没刷**），开机默认进原厂系统。
- KitKat + MIUI V5 用 `fastboot boot out/boot/kk-boot.img` 临时启动：
  - `/system`：super 尾部空闲区（扇区 15049952 起，768 MiB，ext4 `kksystem`），里面是**MIUI V5**。
  - `/data`：opcust 分区（ext4 `kkdata`，400 MiB，快满了）。
  - EFS（modemst1/2、fsg、fsc）和 persist 用的是**真实分区**（读写），原件备份在本地 `backup/`（不公开）。
- 不少东西是**手工装到手机上**的，还没进 MIUI 系统镜像（见下面"打包"）。

## 最新一次改动还没验证

1. **新的 boot 镜像没启动过**：`out/boot/kk-boot.img`（Release v0.1-20261206 里也有一份），包含
   - 新 `kkagmd`（通话 voice 图、听筒/免提切换、静音、通话音量）
   - 新 `kkaudio.sh`（CS35L41 功放 DSP 保护：固件放进 ramdisk `/lib/firmware`，
     开机读 persist 的 `audio/crus_calr.txt` 校准值，再切 DSP 模式）
   - 功放固件和调音文件
2. **来电**：`libkkril` 现在每次连上 modem 都把 NAS voice domain 设成 CS only
   （原来是 PS preferred，VoLTE 优先，但我们没有 IMS，所以来电不来）。改完后 modem
   仍注册 LTE CS+PS，但**还没打进来测过**。
3. **破音**：通话破音和媒体偶尔破音。两个修复：VCPM 通话音量（以前没设，可能在最大档）
   + 功放 DSP 保护（以前直通 PCM，大声处会过载）。**需要实际听一下**。
4. 通话中距离传感器灭屏没测。

### 下次接着做的第一步

```bash
fastboot boot out/boot/kk-boot.img      # 启动新镜像
adb shell dmesg | grep -i -E 'cirrus|cs35l41|kkaudio'   # 确认功放 DSP 起来了（amp_dsp）
```
然后：放一首歌听破音 → 让别人打进来测来电 → 通话中听筒音质、免提切换、静音、音量键。
测试声音要**小声**。

## 未完成清单

### 通信
- [ ] 短信（QMI WMS：收发、存储、送达报告）
- [ ] 彩信、IPv6 数据、热点/USB 共享
- [ ] USSD、呼叫转移/等待、SIM PIN、手动选网
- [ ] modem 重启（SSR）后 kkril 恢复，没充分测
- [ ] VoLTE（需要 IMS，难度大，暂不考虑；靠 CSFB）

### 音频
- [ ] 蓝牙通话（HFP/SCO）
- [ ] 有线 / Type-C 耳机（插拔检测、路由）
- [ ] 第二个麦克风用于录音（通话已经用了双麦 endfire）

### 电源 / 系统
- [ ] `rootdir/init.diting.rc` 的 `write /sys/power/wake_lock kk_bringup`：**手机永远不深睡**，
      耗电。去掉之前要确认电源键、USB adb 在休眠后还能工作
- [ ] 蓝牙每次打开都会 on→off→on 一次
- [ ] MIUI PackageManagerService 的 wtf 日志
- [ ] Mac 上 adb 偶尔掉线（`ADB_LIBUSB=1`，见 `tools/adbx`）

### 硬件没做
- [ ] 相机、真实 GPS（现在是 stub）、指纹、NFC、红外

### 打包（最终目标：完整线刷包，MIUI V5 作为唯一系统）
- [ ] 重新跑 `tools/mkmiui.sh`：把手工装的 libkkril、apns-conf.xml、audio HAL、
      audio_policy.conf、蓝牙等全部做进 MIUI 系统镜像
- [ ] 做完整 fastboot 线刷包（boot、system、data 的分区方案；`/data` 只有约 400 MB，
      需要换到 userdata 之类的大分区）
- [ ] 原厂 vendor/system/odm/vendor_dlkm 目前运行时还要用，不能删

## 工作流备忘（细节在 PLAN.md）

- 编译在远程 Linux 机器 `kkbuild`（不要用别的服务器）：
  `rsync -a device/ kkbuild:/srv/kk/w/device/` 后在 `kk-build` 容器里 `make`；
  boot 镜像 `KK_REMOTE=1 tools/mkboot.sh`。
- NDK 工具：`tools/build-native.sh`（kkagmd 链接 `out/stocklibs` 里的原厂库）。
- 往运行中的手机装 .so：先 cp 成临时名再 mv（直接覆盖会让 rild 崩）。
- KitKat 日志在 dmesg；原厂守护进程的 E/F 日志由 kklogd 转发成 `stock:`。
- 长时间命令用 `/sbin/kkchroot -d LOG / cmd` 脱离 adb shell。
- 同一时间只能有一个 AGM 进程（kkagmd 有 flock），否则 ADSP 坏掉要重启。
- QMI 调试：`/data/local/tmp/kkqmi call SVC MSG T=HEX ...`，NAS 用 `KKQMI_BIND=0`。
- 手机黑屏且 USB 不出现：按住电源 + 音量下约 30 秒。

## 安全规则（自己定的）

- 只用 `fastboot boot` 测试；刷 boot/vendor_boot、删原厂分区、清 userdata 之前先想清楚并备份。
- 写真实分区前确认 `backup/` 里有原件。
- `backup/` 永远不上传。
