LOCAL_PATH := $(call my-dir)

# libkkril: vendor RIL over QMI/QRTR (rild.libpath). kkqmi.c is a test tool
# built with the NDK (tools/build-native.sh), not here.
include $(CLEAR_VARS)
LOCAL_MODULE := libkkril
LOCAL_MODULE_TAGS := optional
LOCAL_SRC_FILES := kkril.c qmi.c
LOCAL_SHARED_LIBRARIES := liblog libcutils libril
LOCAL_CFLAGS := -Wall -std=gnu99 -DRIL_SHLIB
include $(BUILD_SHARED_LIBRARY)
