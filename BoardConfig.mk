#
# SPDX-FileCopyrightText: The LineageOS Project
# SPDX-License-Identifier: Apache-2.0
#

DEVICE_PATH := device/ikko/mindone

TARGET_ARCH := arm64
TARGET_ARCH_VARIANT := armv8-2a-dotprod
TARGET_CPU_ABI := arm64-v8a
TARGET_CPU_ABI2 :=
TARGET_CPU_VARIANT := cortex-a55
TARGET_CPU_VARIANT_RUNTIME := cortex-a76


AB_OTA_UPDATER := true

MINDONE_ROM_AB_PARTITIONS := \
    boot \
    vendor_boot \
    dtbo \
    system \
    system_dlkm \
    system_ext \
    product \
    vendor \
    vendor_dlkm \
    odm_dlkm \
    vbmeta \
    vbmeta_system \
    vbmeta_vendor
AB_OTA_PARTITIONS += $(MINDONE_ROM_AB_PARTITIONS)

TARGET_BOOTLOADER_BOARD_NAME := G251
TARGET_BOARD_FASTBOOT_INFO_FILE := $(DEVICE_PATH)/fastboot-info.txt

BOARD_KERNEL_BASE := 0x3fff8000
BOARD_KERNEL_OFFSET := 0x00008000
BOARD_KERNEL_PAGESIZE := 4096
BOARD_KERNEL_TAGS_OFFSET := 0x07c88000
BOARD_RAMDISK_OFFSET := 0x26f08000
BOARD_DTB_OFFSET := 0x07c88000

BOARD_BOOT_HEADER_VERSION := 4
BOARD_INCLUDE_DTB_IN_BOOTIMG := true
BOARD_USES_GENERIC_KERNEL_IMAGE := true

BOARD_KERNEL_CMDLINE := bootopt=64S3,32N2,64N2
BOARD_KERNEL_CMDLINE += printk.devkmsg=ratelimit
BOARD_KERNEL_CMDLINE += ramoops.mem_address=0x9f670000 ramoops.mem_size=0xe0000 ramoops.console_size=0x90000 ramoops.record_size=0x2000 ramoops.pmsg_size=0x40000 ramoops.ftrace_size=0x2000
BOARD_KERNEL_CMDLINE += loglevel=5
BOARD_KERNEL_CMDLINE += cpuidle.governor=teo
BOARD_KERNEL_CMDLINE += workqueue.power_efficient=1
BOARD_KERNEL_CMDLINE += rcutree.enable_rcu_lazy=1
BOARD_KERNEL_CMDLINE += rcu_nocbs=0-7
BOARD_KERNEL_CMDLINE += sysctl.kernel.hung_task_timeout_secs=45
ifeq ($(MINDONE_PANIC_DIAG),true)
BOARD_KERNEL_CMDLINE += log_buf_len=8M
BOARD_KERNEL_CMDLINE += softlockup_panic=1 nmi_watchdog=panic
BOARD_KERNEL_CMDLINE += panic_sys_info=all_bt,blocked_tasks
else
BOARD_KERNEL_CMDLINE += log_buf_len=2M
endif
BOARD_KERNEL_CMDLINE += randomize_kstack_offset=on
BOARD_KERNEL_CMDLINE += pm.dpm_watchdog_enabled=1 pm.dpm_watchdog_all_cpu_backtrace=1

MINDONE_OPEN_FUELGAUGE ?= false
ifeq ($(MINDONE_OPEN_FUELGAUGE),true)
BOARD_KERNEL_CMDLINE += mt6358_battery.kernel_algo=1
endif

BOARD_MKBOOTIMG_ARGS := --ramdisk_offset $(BOARD_RAMDISK_OFFSET)
BOARD_MKBOOTIMG_ARGS += --tags_offset $(BOARD_KERNEL_TAGS_OFFSET)
BOARD_MKBOOTIMG_ARGS += --dtb_offset $(BOARD_DTB_OFFSET)
BOARD_MKBOOTIMG_ARGS += --header_version $(BOARD_BOOT_HEADER_VERSION)
BOARD_MKBOOTIMG_ARGS += --board ""

TARGET_SCREEN_DENSITY := 380

BOARD_KERNEL_SEPARATED_DTBO := true

DEVICE_MANIFEST_FILE += $(DEVICE_PATH)/manifest.xml

MINDONE_OPEN_HWC ?= false
MINDONE_OPEN_GRALLOC ?= vendor
MINDONE_OPEN_GPU ?= mali_ddk
MINDONE_OPEN_GPU_VULKAN ?= none
MINDONE_OPEN_CAMERA ?= vendor
MINDONE_OPEN_RADIO ?= false

ifneq ($(MINDONE_OPEN_CAMERA)-$(MINDONE_OPEN_HWC),open-true)
DEVICE_MANIFEST_FILE += $(DEVICE_PATH)/configs/vintf/manifest_mtkpower_hidl.xml
endif

ifeq ($(filter $(MINDONE_OPEN_GPU_VULKAN),none panvk),)
$(error MINDONE_OPEN_GPU_VULKAN must be none or panvk, got $(MINDONE_OPEN_GPU_VULKAN))
endif
ifeq ($(MINDONE_OPEN_GPU_VULKAN),panvk)
ifneq ($(MINDONE_OPEN_GPU),panfrost)
$(error MINDONE_OPEN_GPU_VULKAN=panvk requires MINDONE_OPEN_GPU=panfrost)
endif
endif

ifeq ($(MINDONE_OPEN_GRALLOC),minigbm)
ifneq ($(MINDONE_OPEN_GPU),panfrost)
$(error MINDONE_OPEN_GRALLOC=minigbm requires MINDONE_OPEN_GPU=panfrost. minigbm hands out \
plain gbm/dma-buf handles, while libGLES_mali.so and every libmtkcam* consumer read the \
MediaTek private_handle_t through libgralloc_extra and ged_ge_get, so mixing them corrupts \
every buffer the GPU or the stock camera touches. Switch the GPU to panfrost in the same \
build, or keep MINDONE_OPEN_GRALLOC=vendor)
endif
ifneq ($(MINDONE_OPEN_CAMERA),open)
$(error MINDONE_OPEN_GRALLOC=minigbm requires MINDONE_OPEN_CAMERA=open. The nineteen libmtkcam* \
consumers rewritten by extract-files.py read the MediaTek private_handle_t through \
libgralloc_extra and ged_ge_get, so the stock camera stack cannot read a plain gbm/dma-buf \
handle. Switch the camera to the open stack in the same build, or keep \
MINDONE_OPEN_GRALLOC=vendor)
endif
ifneq ($(MINDONE_OPEN_HWC),true)
$(error MINDONE_OPEN_GRALLOC=minigbm requires MINDONE_OPEN_HWC=true. Stock hwcomposer.mtk_common.so \
reads MediaTek private_handle_t via libgralloc_extra, which is retired under minigbm. Switch HWC \
to MINDONE_OPEN_HWC=true in the same build, or keep MINDONE_OPEN_GRALLOC=vendor)
endif
endif

ifneq ($(MINDONE_OPEN_HWC),true)
DEVICE_MANIFEST_FILE += $(DEVICE_PATH)/configs/vintf/manifest_donor_graphics_aux.xml
endif

ifeq ($(MINDONE_OPEN_GPU),panfrost)
ifeq ($(MINDONE_OPEN_GPU_VULKAN),panvk)
TARGET_USES_VULKAN := true
BOARD_MESA3D_VULKAN_DRIVERS := panfrost
else
TARGET_USES_VULKAN := false
BOARD_MESA3D_VULKAN_DRIVERS :=
endif
BOARD_MESA3D_USES_MESON_BUILD := true
BOARD_MESA3D_GALLIUM_DRIVERS := panfrost
BOARD_MESA3D_MESON_ARGS := -Dmesa-clc=system -Dprecomp-compiler=system -Dglx=disabled -Dshader-cache=enabled -Dzstd=enabled -Db_ndebug=true
BOARD_VENDOR_SEPOLICY_DIRS += $(DEVICE_PATH)/sepolicy/open-gpu
SYSTEM_EXT_PRIVATE_SEPOLICY_DIRS += $(DEVICE_PATH)/sepolicy/open-gpu-system-ext/private
else
TARGET_USES_VULKAN := true
endif

ifeq ($(MINDONE_OPEN_HWC),true)
BOARD_VENDOR_SEPOLICY_DIRS += $(DEVICE_PATH)/sepolicy/open-hwc
endif
ifeq ($(MINDONE_OPEN_CAMERA),open)
BOARD_VENDOR_SEPOLICY_DIRS += $(DEVICE_PATH)/camera-open/hal/sepolicy
endif
ifeq ($(MINDONE_OPEN_RADIO),true)
BOARD_VENDOR_SEPOLICY_DIRS += $(DEVICE_PATH)/modem/radio/edge/sepolicy
endif
DEVICE_FRAMEWORK_COMPATIBILITY_MATRIX_FILE := hardware/mediatek/vintf/mediatek_framework_compatibility_matrix.xml

ifneq ($(wildcard $(DEVICE_PATH)-kernels/6.18/vendor_boot.modules.load),)
TARGET_KERNEL_PLATFORM_SOURCE := ikko/mindone
TARGET_KERNEL_DEVICE := mindone
TARGET_KERNEL_DIR := $(DEVICE_PATH)-kernels/6.18
TARGET_PROVIDES_STATIC_MODULE_LISTS := true
MINDONE_KERNEL_MODULES_DIR := $(TARGET_KERNEL_DIR)
MINDONE_GKI_SYSTEM_MODULES_DIR := $(TARGET_KERNEL_DIR)
MINDONE_RAMDISK_MODULES_LOAD_FILE := $(TARGET_KERNEL_DIR)/vendor_boot.modules.load
MINDONE_RECOVERY_MODULES_LOAD_FILE := $(TARGET_KERNEL_DIR)/vendor_boot.modules.load.recovery
MINDONE_VENDOR_MODULES_LOAD_FILE := $(TARGET_KERNEL_DIR)/vendor_dlkm.modules.load
MINDONE_SYSTEM_MODULES_LOAD_FILE := $(TARGET_KERNEL_DIR)/system_dlkm.modules.load
BOARD_PREBUILT_DTBIMAGE_DIR := $(TARGET_KERNEL_DIR)
else
TARGET_KERNEL_DIR := $(DEVICE_PATH)/kernel
MINDONE_KERNEL_MODULES_DIR := $(TARGET_KERNEL_DIR)/modules
MINDONE_GKI_SYSTEM_MODULES_DIR := $(TARGET_KERNEL_DIR)/system_dlkm/flatten/lib/modules
MINDONE_RAMDISK_MODULES_LOAD_FILE := $(TARGET_KERNEL_DIR)/modules.load.ramdisk
MINDONE_RECOVERY_MODULES_LOAD_FILE := $(TARGET_KERNEL_DIR)/modules.load.recovery
MINDONE_VENDOR_MODULES_LOAD_FILE := $(TARGET_KERNEL_DIR)/modules.load
MINDONE_SYSTEM_MODULES_LOAD_FILE := $(TARGET_KERNEL_DIR)/modules.load.system
BOARD_PREBUILT_DTBIMAGE_DIR := $(TARGET_KERNEL_DIR)/dtb
endif

TARGET_PREBUILT_KERNEL := $(TARGET_KERNEL_DIR)/Image.gz
TARGET_KERNEL_ARCH := arm64

BOARD_VENDOR_RAMDISK_KERNEL_MODULES_LOAD := $(strip $(shell cat $(MINDONE_RAMDISK_MODULES_LOAD_FILE)))
BOARD_VENDOR_RAMDISK_RECOVERY_KERNEL_MODULES_LOAD := $(strip $(shell cat $(MINDONE_RECOVERY_MODULES_LOAD_FILE)))
BOARD_VENDOR_KERNEL_MODULES_LOAD := $(strip $(shell cat $(MINDONE_VENDOR_MODULES_LOAD_FILE)))
BOOT_KERNEL_MODULES := $(BOARD_VENDOR_RAMDISK_RECOVERY_KERNEL_MODULES_LOAD) $(BOARD_VENDOR_RAMDISK_KERNEL_MODULES_LOAD)
BOARD_VENDOR_RAMDISK_KERNEL_MODULES := $(foreach m,$(sort $(BOARD_VENDOR_RAMDISK_KERNEL_MODULES_LOAD) $(BOARD_VENDOR_RAMDISK_RECOVERY_KERNEL_MODULES_LOAD)),$(MINDONE_KERNEL_MODULES_DIR)/$(m))
BOARD_VENDOR_RAMDISK_RECOVERY_KERNEL_MODULES := $(foreach m,$(BOARD_VENDOR_RAMDISK_RECOVERY_KERNEL_MODULES_LOAD),$(MINDONE_KERNEL_MODULES_DIR)/$(m))
BOARD_VENDOR_KERNEL_MODULES := $(foreach m,$(BOARD_VENDOR_KERNEL_MODULES_LOAD),$(MINDONE_KERNEL_MODULES_DIR)/$(m))
BOARD_DO_NOT_STRIP_VENDOR_RAMDISK_MODULES := true
BOARD_DO_NOT_STRIP_VENDOR_MODULES := true
BOARD_DO_NOT_STRIP_RECOVERY_MODULES := true
BOARD_SYSTEM_KERNEL_MODULES_LOAD := $(strip $(shell cat $(MINDONE_SYSTEM_MODULES_LOAD_FILE)))
BOARD_SYSTEM_KERNEL_MODULES := $(addprefix $(MINDONE_GKI_SYSTEM_MODULES_DIR)/,$(BOARD_SYSTEM_KERNEL_MODULES_LOAD))
BOARD_SYSTEM_DLKM_SRC :=
BOARD_USES_SYSTEM_DLKMIMAGE := true

mindone_dtbs := $(wildcard $(BOARD_PREBUILT_DTBIMAGE_DIR)/*.dtb)
ifneq ($(words $(mindone_dtbs)),1)
ifneq ($(words $(mindone_dtbs)),0)
$(error $(BOARD_PREBUILT_DTBIMAGE_DIR) holds $(words $(mindone_dtbs)) .dtb files ($(notdir $(mindone_dtbs))); \
        every one of them is concatenated into vendor_boot. Keep exactly one and rebuild)
endif
endif
BOARD_PREBUILT_DTBOIMAGE := $(TARGET_KERNEL_DIR)/dtbo.img

BOARD_FLASH_BLOCK_SIZE := 131072
BOARD_BOOTIMAGE_PARTITION_SIZE := 67108864
BOARD_VENDOR_BOOTIMAGE_PARTITION_SIZE := $(BOARD_BOOTIMAGE_PARTITION_SIZE)
BOARD_DTBOIMG_PARTITION_SIZE := 8388608
BOARD_SUPER_PARTITION_SIZE := 9663676416
BOARD_SUPER_IMAGE_IN_UPDATE_PACKAGE := true
BOARD_USES_METADATA_PARTITION := true

BOARD_SUPER_PARTITION_GROUPS := mediatek_dynamic_partitions
BOARD_MEDIATEK_DYNAMIC_PARTITIONS_PARTITION_LIST := odm_dlkm product system system_dlkm system_ext vendor vendor_dlkm
BOARD_MEDIATEK_DYNAMIC_PARTITIONS_SIZE := 9661579264

BOARD_PRODUCTIMAGE_FILE_SYSTEM_TYPE := ext4
BOARD_SYSTEMIMAGE_FILE_SYSTEM_TYPE := ext4
BOARD_SYSTEM_DLKMIMAGE_FILE_SYSTEM_TYPE := erofs
BOARD_SYSTEM_EXTIMAGE_FILE_SYSTEM_TYPE := ext4
BOARD_VENDORIMAGE_FILE_SYSTEM_TYPE := erofs
BOARD_VENDOR_DLKMIMAGE_FILE_SYSTEM_TYPE := ext4
BOARD_VENDOR_DLKMIMAGE_PARTITION_RESERVED_SIZE := 16777216
BOARD_VENDOR_DLKMIMAGE_EXTFS_INODE_COUNT := 512
BOARD_ODM_DLKMIMAGE_FILE_SYSTEM_TYPE := erofs
BOARD_EROFS_COMPRESSOR := lz4hc

include vendor/lineage/config/BoardConfigReservedSize.mk

TARGET_COPY_OUT_PRODUCT := product
TARGET_COPY_OUT_SYSTEM_EXT := system_ext
TARGET_COPY_OUT_SYSTEM_DLKM := system_dlkm
TARGET_COPY_OUT_VENDOR := vendor
TARGET_COPY_OUT_VENDOR_DLKM := vendor_dlkm
TARGET_COPY_OUT_ODM_DLKM := odm_dlkm

TARGET_PRODUCT_PROP += $(DEVICE_PATH)/product.prop
TARGET_SYSTEM_EXT_PROP += $(DEVICE_PATH)/system_ext.prop
TARGET_VENDOR_PROP += $(DEVICE_PATH)/vendor.prop
ifeq ($(MINDONE_OPEN_HWC),true)
TARGET_VENDOR_PROP += $(DEVICE_PATH)/vendor-open-hwc.prop
else
TARGET_VENDOR_PROP += $(DEVICE_PATH)/vendor-mtk-hwc.prop
endif
ifeq ($(MINDONE_OPEN_GPU),panfrost)
TARGET_VENDOR_PROP += $(DEVICE_PATH)/vendor-open-gpu.prop
ifeq ($(MINDONE_OPEN_GPU_VULKAN),panvk)
TARGET_VENDOR_PROP += $(DEVICE_PATH)/vendor-open-gpu-vulkan.prop
else
TARGET_VENDOR_PROP += $(DEVICE_PATH)/vendor-open-gpu-gles.prop
endif
else
TARGET_VENDOR_PROP += $(DEVICE_PATH)/vendor-mali-ddk.prop
endif

BOARD_MOVE_RECOVERY_RESOURCES_TO_VENDOR_BOOT := true
TARGET_RECOVERY_FSTAB := $(DEVICE_PATH)/rootdir/etc/fstab.mt8781
TARGET_RECOVERY_PIXEL_FORMAT := RGBX_8888
TARGET_USERIMAGES_USE_F2FS := true

include device/mediatek/sepolicy_vndr/SEPolicy.mk
BOARD_VENDOR_SEPOLICY_DIRS += $(DEVICE_PATH)/sepolicy/vendor
SYSTEM_EXT_PUBLIC_SEPOLICY_DIRS += $(DEVICE_PATH)/sepolicy/system_ext/public
SYSTEM_EXT_PRIVATE_SEPOLICY_DIRS += $(DEVICE_PATH)/sepolicy/system_ext/private

BOOT_SECURITY_PATCH := 2026-12-05
VENDOR_SECURITY_PATCH := 2026-03-05

BOARD_AVB_ENABLE := true

ifneq (,$(AVB_CUSTOM_KEY_PATH))
BOARD_AVB_ALGORITHM := $(AVB_CUSTOM_ALGORITHM)
BOARD_AVB_KEY_PATH := $(AVB_CUSTOM_KEY_PATH)
else
ifeq ($(MINDONE_COMMUNITY_BUILD),true)
ifeq ($(WITH_AVB),true)
$(error MINDONE_COMMUNITY_BUILD=true with WITH_AVB=true requires AVB_CUSTOM_KEY_PATH; refusing testkey fallback)
endif
endif
AVB_CUSTOM_ALGORITHM := SHA256_RSA2048
AVB_CUSTOM_KEY_PATH := external/avb/test/data/testkey_rsa2048.pem
BOARD_AVB_ALGORITHM := $(AVB_CUSTOM_ALGORITHM)
BOARD_AVB_KEY_PATH := $(AVB_CUSTOM_KEY_PATH)
endif

ifneq ($(WITH_AVB),true)
BOARD_AVB_MAKE_VBMETA_IMAGE_ARGS += --flags 3
endif

BOARD_AVB_BOOT_ALGORITHM := $(AVB_CUSTOM_ALGORITHM)
BOARD_AVB_BOOT_KEY_PATH := $(AVB_CUSTOM_KEY_PATH)
BOARD_AVB_BOOT_ROLLBACK_INDEX := 1
BOARD_AVB_BOOT_ROLLBACK_INDEX_LOCATION := 1

BOARD_AVB_VBMETA_SYSTEM := product system system_dlkm system_ext
BOARD_AVB_VBMETA_SYSTEM_ALGORITHM := $(AVB_CUSTOM_ALGORITHM)
BOARD_AVB_VBMETA_SYSTEM_KEY_PATH := $(AVB_CUSTOM_KEY_PATH)
BOARD_AVB_VBMETA_SYSTEM_ROLLBACK_INDEX := 1
BOARD_AVB_VBMETA_SYSTEM_ROLLBACK_INDEX_LOCATION := 2

BOARD_AVB_VBMETA_VENDOR := vendor
BOARD_AVB_VBMETA_VENDOR_ALGORITHM := $(AVB_CUSTOM_ALGORITHM)
BOARD_AVB_VBMETA_VENDOR_KEY_PATH := $(AVB_CUSTOM_KEY_PATH)
BOARD_AVB_VBMETA_VENDOR_ROLLBACK_INDEX := 1
BOARD_AVB_VBMETA_VENDOR_ROLLBACK_INDEX_LOCATION := 3

BOARD_AVB_ODM_DLKM_ADD_HASHTREE_FOOTER_ARGS += --hash_algorithm sha256
BOARD_AVB_VENDOR_DLKM_ADD_HASHTREE_FOOTER_ARGS += --hash_algorithm sha256

WPA_SUPPLICANT_VERSION := VER_0_8_X
BOARD_WLAN_DEVICE := MediaTek
BOARD_WPA_SUPPLICANT_DRIVER := NL80211
BOARD_HOSTAPD_DRIVER := NL80211
WIFI_DRIVER_FW_PATH_STA := "STA"
WIFI_DRIVER_FW_PATH_AP := "AP"
WIFI_DRIVER_FW_PATH_P2P := "P2P"
WIFI_HIDL_FEATURE_DUAL_INTERFACE := true
WIFI_HIDL_UNIFIED_SUPPLICANT_SERVICE_RC_ENTRY := true
WIFI_DRIVER_FW_PATH_PARAM := "/dev/wmtWifi"
WIFI_DRIVER_STATE_CTRL_PARAM := "/dev/wmtWifi"
WIFI_DRIVER_STATE_ON := "1"
BOARD_WPA_SUPPLICANT_PRIVATE_LIB := lib_driver_cmd_mt66xx
WIFI_DRIVER_STATE_OFF := "0"

include vendor/ikko/mindone/BoardConfigVendor.mk

$(call soong_config_set,android_hardware_audio,run_64bit,true)
