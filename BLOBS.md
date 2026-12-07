# 闭源文件（不在仓库里）

这些文件是从原厂 HyperOS（`diting`，Android 13/15 vendor）里提取的，版权属于
Qualcomm / Xiaomi / Cirrus Logic 等，所以没有放进公开仓库。`.gitignore` 排除了它们。
要重新编译，需要自己从**自己手机的**原厂分区（或官方线刷包）里提取，放到下面的位置。

| 仓库里的位置 | 文件 | 原厂来源 | 用途 / 谁用 |
|---|---|---|---|
| `device/xiaomi/diting/gpu/firmware/` | `a730_sqe.fw`, `gmu_gen70000.bin`, `a730_zap.{mdt,b00,b01,b02,elf,mbn}` | `vendor_a:/firmware/` | Adreno 730 微码；`tools/mkboot.sh` 放进 ramdisk `/lib/firmware` |
| `device/xiaomi/diting/gpu/proprietary/lib/` | `libgsl.so`, `libllvm-glnext.so`, `libllvm-qgl.so`, `libadreno_utils.so`, `libq3dtools_adreno.so`, `libc++.so`, `egl/libEGL_adreno.so`, `egl/libGLESv2_adreno.so`, `egl/libGLESv1_CM_adreno.so`, `egl/eglSubDriverAndroid.so` | `vendor_a:/lib/`（32 位） | KitKat 进程内直接加载的 GLES 驱动；`device.mk` 的 `ADRENO_LIBS` 拷到 `/system/vendor/lib` |
| `device/xiaomi/diting/wlan/firmware/qca6490/` | `amss20.bin`, `m3.bin`, `Data20.msc`, `bd_l12*.elf`, `regdb*.bin` | `vendor_a:/firmware/qca6490/`（或 modem 分区） | QCA6490 Wi-Fi 固件 |
| `device/xiaomi/diting/wlan/firmware/wlan/qca_cld/` | `WCNSS_qcom_cfg.ini`（及 `qca6490/` 下同名） | `vendor_a:/etc/wifi/` | qca_cld3 驱动配置 |
| `device/xiaomi/diting/audio/firmware/` | `cs35l41-dsp1-spk-prot.wmfw`, `{T,B}-cs35l41-dsp1-spk-prot.bin`, `T-handset.txt`, `{T,B}-handfree.txt`, `{T,B}-music.txt` | `vendor_a:/firmware/` | CS35L41 功放 DSP 保护固件和调音；放进 ramdisk `/lib/firmware` |
| `device/xiaomi/diting/modules/*.ko` | `goodix_core.ko`, `xiaomi_touch.ko`, `qca_cld3_qca6490.ko` | `vendor_dlkm_a:/lib/modules/` | 触摸、Wi-Fi；kkshim 加载 |
| `device/xiaomi/diting/modules/audio/*.ko` | 约 45 个音频/ADSP 模块（`q6_dlkm`, `spf_core_dlkm`, `lpass_cdc_*`, `wcd93xx*`, `cs35l41_dlkm`, `pmic_glink`, …） | `vendor_dlkm_a:/lib/modules/` | 按仓库里的 `order.txt` 顺序加载（rproc.sh） |
| `device/xiaomi/diting/modules/ipa/*.ko` | `ipam`, `ipanetm`, `ipa_clientsm`, `rndisipam`, `rmnet_*`, `gsim` | `vendor_dlkm_a:/lib/modules/` | 移动数据（IPA / rmnet）；按 `order.txt` 加载 |
| `device/xiaomi/diting/apps/Bromite/Bromite.apk` | Bromite 81.0.4044.127 `arm_ChromePublic.apk` | <https://github.com/bromite/bromite/releases/tag/81.0.4044.127>（sha256 见同目录 txt） | 浏览器（系统应用） |

## 运行时直接用原厂分区的东西（不需要提取）

KitKat 运行时把原厂 `vendor_a`、`system_a`、`system_ext_a`、`odm_a`、`vendor_dlkm_a`
只读映射成一个"官方树"（`shim/kkdm.c` + `kkchroot.c`），64 位官方守护进程在里面跑：
AGM/PAL 音频栈（kkagmd 链接 `libagmmixer`）、`sscrpcd`、`rmt_storage`、`tftp_server`、
`netmgrd`、`pd-mapper` 的替代品等。所以**原厂这几个分区必须保留**。

64 位运行时（bionic、linker64、VNDK v31 库）由 `tools/kkaudio-provision.sh` /
`tools/kkstock32-provision.sh` 从原厂 APEX 里抽到 `/data/kkapex`。

## 编译产物（也不在仓库里，自己编）

- `device/xiaomi/diting/stock/bin/`：`kkagmd`, `kkchroot`, `kkdm`, `kklogd`, `libagmclient.so`
- `probe/`：`kkshim`, `kkpdmapper`, `libkknetd.so`, `kkqmi` 等

都由 `tools/build-native.sh` 用 NDK 从 `device/xiaomi/diting/shim/`、`ril/` 编出来。
`libagmclient.so` 和 kkagmd 需要链接原厂的 `libagm.so`、`libagmmixer.so`（从 `vendor_a:/lib64/` 拷到 `out/stocklibs/`）。

## 绝不能公开的

`backup/` 目录：EFS（modemst1/2、fsg、fsc，含 IMEI 和射频 NV）、persist（含传感器/
功放校准、密钥）、原厂 boot/vendor_boot/dtbo/vbmeta 镜像。这些是**每台手机独有**的，
丢了无法从别处恢复，也不能给别人。
