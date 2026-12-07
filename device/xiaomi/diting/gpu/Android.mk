# Adreno 730 (stock 32-bit driver) support pieces built in the KitKat tree.
LOCAL_PATH := $(call my-dir)

# libdmabufheap C API for the stock libgsl (see dmabufheap.c)
include $(CLEAR_VARS)
LOCAL_MODULE := libdmabufheap
LOCAL_MODULE_PATH := $(TARGET_OUT_VENDOR_SHARED_LIBRARIES)
LOCAL_MODULE_TAGS := optional
LOCAL_SRC_FILES := dmabufheap.c
LOCAL_SHARED_LIBRARIES := liblog
LOCAL_CFLAGS := -std=gnu99 -Wall
include $(BUILD_SHARED_LIBRARY)

# kkgltest: offscreen GLES2 check on the stock driver, as a KitKat binary
include $(CLEAR_VARS)
LOCAL_MODULE := kkgltest
LOCAL_MODULE_TAGS := optional
LOCAL_SRC_FILES := gltest.c
LOCAL_SHARED_LIBRARIES := libdl
LOCAL_CFLAGS := -std=gnu99 -Wall
include $(BUILD_EXECUTABLE)

# ANativeWindow_* NDK calls for the stock eglSubDriverAndroid
include $(CLEAR_VARS)
LOCAL_MODULE := libnativewindow
LOCAL_MODULE_PATH := $(TARGET_OUT_VENDOR_SHARED_LIBRARIES)
LOCAL_MODULE_TAGS := optional
LOCAL_SRC_FILES := nativewindow.c
LOCAL_CFLAGS := -std=gnu99 -Wall
include $(BUILD_SHARED_LIBRARY)

# HIDL symbols it imports (no mapper service on KitKat), see hidlstub.c
include $(CLEAR_VARS)
LOCAL_MODULE := libhidlbase
LOCAL_MODULE_PATH := $(TARGET_OUT_VENDOR_SHARED_LIBRARIES)
LOCAL_MODULE_TAGS := optional
LOCAL_SRC_FILES := hidlstub.c
LOCAL_C_INCLUDES := $(LOCAL_PATH)/../gralloc
LOCAL_SHARED_LIBRARIES := libutils liblog libdl
LOCAL_CFLAGS := -std=gnu99 -Wall
include $(BUILD_SHARED_LIBRARY)

# kkwintest: the driver renders into a SurfaceFlinger window (wintest.cpp)
include $(CLEAR_VARS)
LOCAL_MODULE := kkwintest
LOCAL_MODULE_TAGS := optional
LOCAL_SRC_FILES := wintest.cpp
LOCAL_SHARED_LIBRARIES := libdl libgui libui libutils libbinder libcutils
include $(BUILD_EXECUTABLE)

# the rest of its DT_NEEDED list: empty libraries, the file name is enough
KK_GPU_EMPTY_LIBS := \
    android.hardware.graphics.mapper@2.0 android.hardware.graphics.mapper@3.0 \
    android.hardware.graphics.mapper@4.0 vendor.qti.hardware.display.mapper@2.0 \
    vendor.qti.hardware.display.mapper@3.0 vendor.qti.hardware.display.mapper@4.0 \
    vendor.qti.hardware.display.mapperextensions@1.1 libgralloc.qti libgralloctypes
$(foreach m,$(KK_GPU_EMPTY_LIBS),$(eval include $(CLEAR_VARS))$(eval LOCAL_MODULE := $(m))\
    $(eval LOCAL_MODULE_PATH := $(TARGET_OUT_VENDOR_SHARED_LIBRARIES))$(eval LOCAL_MODULE_TAGS := optional)\
    $(eval LOCAL_SRC_FILES := empty.c)$(eval include $(BUILD_SHARED_LIBRARY)))
