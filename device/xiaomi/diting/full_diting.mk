# AOSP 4.4.4 on Xiaomi 12T Pro / Redmi K50 Ultra (diting, SM8475), 32-bit userspace.
$(call inherit-product, $(SRC_TARGET_DIR)/product/full_base.mk)
$(call inherit-product, device/xiaomi/diting/device.mk)

PRODUCT_NAME := full_diting
PRODUCT_DEVICE := diting
PRODUCT_BRAND := Xiaomi
PRODUCT_MANUFACTURER := Xiaomi
PRODUCT_MODEL := 22081212UG
