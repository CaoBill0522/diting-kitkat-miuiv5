# gralloc.diting: default ashmem gralloc + a DRM/KMS framebuffer device for
# the msm_drm (SDE) driver of the GKI 5.10 kernel. 32-bit only.
LOCAL_PATH := $(call my-dir)

include $(CLEAR_VARS)
LOCAL_MODULE_PATH := $(TARGET_OUT_SHARED_LIBRARIES)/hw
LOCAL_SHARED_LIBRARIES := liblog libcutils libdl
LOCAL_C_INCLUDES := $(LOCAL_PATH)/uapi
LOCAL_SRC_FILES := gralloc.cpp framebuffer.cpp mapper.cpp
LOCAL_MODULE := gralloc.diting
LOCAL_MODULE_TAGS := optional
LOCAL_CFLAGS := -DLOG_TAG=\"gralloc.diting\"
include $(BUILD_SHARED_LIBRARY)
