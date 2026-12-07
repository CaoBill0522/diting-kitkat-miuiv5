TARGET_ARCH := arm
TARGET_ARCH_VARIANT := armv7-a-neon
TARGET_CPU_VARIANT := cortex-a15
TARGET_CPU_ABI := armeabi-v7a
TARGET_CPU_ABI2 := armeabi
TARGET_CPU_SMP := true
ARCH_ARM_HAVE_TLS_REGISTER := true

TARGET_BOARD_PLATFORM := taro
TARGET_BOOTLOADER_BOARD_NAME := diting
TARGET_NO_BOOTLOADER := true
TARGET_NO_RADIOIMAGE := true
# The stock GKI kernel is reused; boot.img is packed outside the AOSP build.
TARGET_NO_KERNEL := true

TARGET_USERIMAGES_USE_EXT4 := true
BOARD_SYSTEMIMAGE_PARTITION_SIZE := 1073741824
BOARD_USERDATAIMAGE_PARTITION_SIZE := 1073741824
BOARD_FLASH_BLOCK_SIZE := 4096

# hwui on the Adreno driver (gpu/, gralloc/).
USE_OPENGL_RENDERER := true
BOARD_EGL_CFG := device/xiaomi/diting/egl.cfg
TARGET_DISABLE_TRIPLE_BUFFERING := false
NUM_FRAMEBUFFER_SURFACE_BUFFERS := 2

BOARD_HAVE_BLUETOOTH := true
BOARD_BLUETOOTH_BDROID_BUILDCFG_INCLUDE_DIR := device/xiaomi/diting/bluetooth/include
# Wi-Fi: QCA6490 on PCIe (stock qca_cld3 driver, cfg80211/nl80211). The
# driver is loaded at boot (init.diting.rc), so no WIFI_DRIVER_MODULE_PATH:
# libhardware_legacy then treats it as always loaded.
BOARD_WLAN_DEVICE := qcwcn
WPA_SUPPLICANT_VERSION := VER_0_8_X
BOARD_WPA_SUPPLICANT_DRIVER := NL80211
BOARD_WPA_SUPPLICANT_PRIVATE_LIB := lib_driver_cmd_qcwcn
BOARD_HOSTAPD_DRIVER := NL80211
BOARD_HOSTAPD_PRIVATE_LIB := lib_driver_cmd_qcwcn
# MIUI patchrom merges smali into framework.jar etc.: the system must be
# deodexed (classes.dex inside every jar and apk).
WITH_DEXPREOPT := false
