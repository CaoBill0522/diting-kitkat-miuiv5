LOCAL_PATH := $(call my-dir)

# libbt-vendor: QCA6490 bring-up for bluedroid (see bt_vendor_diting.c)
include $(CLEAR_VARS)
LOCAL_MODULE := libbt-vendor
LOCAL_MODULE_TAGS := optional
LOCAL_SRC_FILES := bt_vendor_diting.c qca_hsp.c
LOCAL_C_INCLUDES := external/bluetooth/bluedroid/hci/include
LOCAL_CFLAGS := -DQCA_USE_ALOG -std=gnu99
LOCAL_SHARED_LIBRARIES := liblog libcutils
include $(BUILD_SHARED_LIBRARY)

# kkbtfw: the same bring-up from a shell, for debugging (bluetooth off first)
include $(CLEAR_VARS)
LOCAL_MODULE := kkbtfw
LOCAL_MODULE_TAGS := optional
LOCAL_SRC_FILES := qca_hsp.c
LOCAL_CFLAGS := -DQCA_HSP_MAIN -std=gnu99
include $(BUILD_EXECUTABLE)
