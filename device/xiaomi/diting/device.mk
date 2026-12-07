LOCAL_PATH := device/xiaomi/diting

DEVICE_PACKAGE_OVERLAYS += $(LOCAL_PATH)/overlay

PRODUCT_AAPT_CONFIG := normal xhdpi xxhdpi
PRODUCT_AAPT_PREF_CONFIG := xxhdpi

PRODUCT_PROPERTY_OVERRIDES += \
    ro.sf.lcd_density=480 \
    ro.opengles.version=196608 \
    debug.sf.no_hw_vsync=1 \
    ro.zygote.disable_gl_preload=1 \
    persist.sys.usb.config=adb \
    ro.secure=0 \
    ro.adb.secure=0 \
    ro.debuggable=1 \
    persist.sys.strictmode.disable=1 \
    persist.power.useautobrightadj=true

PRODUCT_COPY_FILES += \
    $(LOCAL_PATH)/rootdir/init.diting.rc:root/init.diting.rc \
    $(LOCAL_PATH)/rootdir/ueventd.diting.rc:root/ueventd.diting.rc \
    $(LOCAL_PATH)/rootdir/audio_policy.conf:system/etc/audio_policy.conf \
    $(LOCAL_PATH)/rootdir/media_codecs.xml:system/etc/media_codecs.xml \
    $(LOCAL_PATH)/egl.cfg:system/lib/egl/egl.cfg \
    $(LOCAL_PATH)/rootdir/wpa_supplicant.conf:system/etc/wifi/wpa_supplicant.conf \
    frameworks/native/data/etc/android.hardware.wifi.xml:system/etc/permissions/android.hardware.wifi.xml \
    frameworks/native/data/etc/android.hardware.bluetooth.xml:system/etc/permissions/android.hardware.bluetooth.xml \
    frameworks/native/data/etc/android.hardware.bluetooth_le.xml:system/etc/permissions/android.hardware.bluetooth_le.xml \
    frameworks/native/data/etc/android.hardware.sensor.accelerometer.xml:system/etc/permissions/android.hardware.sensor.accelerometer.xml \
    frameworks/native/data/etc/android.hardware.sensor.light.xml:system/etc/permissions/android.hardware.sensor.light.xml \
    frameworks/native/data/etc/android.hardware.sensor.proximity.xml:system/etc/permissions/android.hardware.sensor.proximity.xml

PRODUCT_PACKAGES += \
    gralloc.diting \
    libGLES_android \
    audio.primary.default \
    audio.primary.diting \
    audio_policy.default \
    audio.a2dp.default \
    local_time.default \
    power.default \
    wpa_supplicant \
    hostapd \
    dhcpcd.conf \
    libdmabufheap \
    libnativewindow \
    libhidlbase \
    android.hardware.graphics.mapper@2.0 android.hardware.graphics.mapper@3.0 \
    android.hardware.graphics.mapper@4.0 vendor.qti.hardware.display.mapper@2.0 \
    vendor.qti.hardware.display.mapper@3.0 vendor.qti.hardware.display.mapper@4.0 \
    vendor.qti.hardware.display.mapperextensions@1.1 libgralloc.qti libgralloctypes \
    kkgltest kkwintest \
    gps.diting KkUpdater \
    libbt-vendor kkbtfw \
    lights.diting sensors.diting

# Adreno 730: the stock 32-bit GLES driver (from vendor_a), with the VNDK v31
# libc++ it was built against, in /system/vendor/lib. KitKat's bionic loads
# them with patches 0012-0014. The KitKat EGL loader finds them by name
# (lib*_adreno.so); setprop persist.kk.egl sw switches to libagl (patch 0016).
ADRENO_LIBS := libgsl.so libllvm-glnext.so libllvm-qgl.so libadreno_utils.so libq3dtools_adreno.so libc++.so \
    egl/libEGL_adreno.so egl/libGLESv2_adreno.so egl/libGLESv1_CM_adreno.so egl/eglSubDriverAndroid.so
PRODUCT_COPY_FILES += $(foreach f,$(ADRENO_LIBS),$(LOCAL_PATH)/gpu/proprietary/lib/$(f):system/vendor/lib/$(f))

# APNs: rootdir/apns-conf.xml is the stock (Android 13) list, apns version 8
# like KitKat's (TelephonyProvider ignores the file on a version mismatch).
# Telephony: rild with libkkril (device/xiaomi/diting/ril, QMI over QRTR);
# the modem is booted by kkmodem.sh.
PRODUCT_PACKAGES += rild libkkril
PRODUCT_COPY_FILES += \
    frameworks/native/data/etc/android.hardware.telephony.gsm.xml:system/etc/permissions/android.hardware.telephony.gsm.xml \
    $(LOCAL_PATH)/rootdir/apns-conf.xml:system/etc/apns-conf.xml
PRODUCT_PROPERTY_OVERRIDES += \
    rild.libpath=/system/lib/libkkril.so \
    ro.telephony.default_network=9 \
    ro.lockscreen.disable.default=true \
    dalvik.vm.heapsize=256m \
    dalvik.vm.heapgrowthlimit=128m \
    dalvik.vm.heapstartsize=8m
