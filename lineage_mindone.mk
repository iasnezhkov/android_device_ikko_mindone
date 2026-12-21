#
# SPDX-FileCopyrightText: The LineageOS Project
# SPDX-License-Identifier: Apache-2.0
#

TARGET_SUPPORTS_OMX_SERVICE := false
TARGET_REQUIRES_HIDL_CAS_HAL := false
ifeq ($(if $(wildcard vendor/lineage/config/crdroid.mk),true,false),true)
TARGET_SUPPORTS_QUICK_TAP := false
TARGET_FACE_UNLOCK_SUPPORTED := false
TARGET_HAS_UDFPS := false
TARGET_DISABLE_MATLOG := true
ifneq ($(MINDONE_OPEN_GPU),panfrost)
$(call soong_config_set_bool,libgui,support_mtk_ged_kpi,true)
endif
endif
ifeq ($(MINDONE_OPEN_GPU),panfrost)
$(call soong_config_set_bool,libgui,support_mtk_ged_kpi,false)
endif
$(call inherit-product, $(SRC_TARGET_DIR)/product/core_64_bit_only.mk)
$(call inherit-product, $(SRC_TARGET_DIR)/product/full_base_telephony.mk)

$(call inherit-product, device/ikko/mindone/device.mk)

$(call inherit-product, vendor/lineage/config/common_full_phone.mk)

PRODUCT_NAME := lineage_mindone
PRODUCT_DEVICE := mindone
PRODUCT_MANUFACTURER := iKKO
PRODUCT_BRAND := iKKO
PRODUCT_MODEL := MindOne


PRODUCT_BUILD_PROP_OVERRIDES += \
    BuildDesc="MindOne-user 15 AP3A.240905.015.A2 1788600000 release-keys" \
    BuildFingerprint=iKKO/MindOne/MindOne:15/AP3A.240905.015.A2/1788600000:user/release-keys \
    DeviceProduct=mindone
