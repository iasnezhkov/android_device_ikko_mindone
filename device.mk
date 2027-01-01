#
# SPDX-FileCopyrightText: The LineageOS Project
# SPDX-License-Identifier: Apache-2.0
#

PRODUCT_VENDOR_PROPERTIES += \
    dalvik.vm.heapstartsize=16m \
    dalvik.vm.heapgrowthlimit=384m \
    dalvik.vm.heapsize=512m \
    dalvik.vm.heaptargetutilization=0.65 \
    dalvik.vm.heapminfree=16m \
    dalvik.vm.heapmaxfree=64m

$(call inherit-product, frameworks/native/build/phone-xhdpi-6144-dalvik-heap.mk)

$(call inherit-product, $(SRC_TARGET_DIR)/product/emulated_storage.mk)

$(call inherit-product, $(SRC_TARGET_DIR)/product/generic_ramdisk.mk)

$(call inherit-product, $(SRC_TARGET_DIR)/product/virtual_ab_ota/launch_with_vendor_ramdisk.mk)

PRODUCT_PACKAGES += \
    com.android.hardware.boot \
    android.hardware.boot-service.default_recovery

PRODUCT_PACKAGES += \
    update_engine \
    update_engine_sideload \
    update_verifier

PRODUCT_PACKAGES_DEBUG += \
    tinycap \
    tinymix \
    tinypcminfo \
    tinyplay \
    update_engine_client

AB_OTA_POSTINSTALL_CONFIG += \
    RUN_POSTINSTALL_system=true \
    POSTINSTALL_PATH_system=system/bin/otapreopt_script \
    FILESYSTEM_TYPE_system=ext4 \
    POSTINSTALL_OPTIONAL_system=true

AB_OTA_POSTINSTALL_CONFIG += \
    RUN_POSTINSTALL_vendor=true \
    POSTINSTALL_PATH_vendor=bin/checkpoint_gc \
    FILESYSTEM_TYPE_vendor=erofs \
    POSTINSTALL_OPTIONAL_vendor=true

PRODUCT_PACKAGES += \
    checkpoint_gc \
    otapreopt_script

PRODUCT_AAPT_CONFIG := normal
PRODUCT_AAPT_PREF_CONFIG := xxhdpi

PRODUCT_PACKAGES += \
    android.hardware.audio.service.mindone \
    libbundleaidl \
    libreverbaidl \
    libvisualizeraidl \
    libdownmixaidl \
    libloudnessenhanceraidl \
    libdynamicsprocessingaidl \
    libpreprocessingaidl

PRODUCT_PACKAGES += \
    android.hardware.bluetooth.audio-impl

PRODUCT_PACKAGES += \
    libnbaio_mono

PRODUCT_COPY_FILES += \
    $(LOCAL_PATH)/configs/audio/audio_effects_config.xml:$(TARGET_COPY_OUT_VENDOR)/etc/audio_effects_config.xml \
    $(LOCAL_PATH)/configs/audio/audio_policy_configuration.xml:$(TARGET_COPY_OUT_VENDOR)/etc/audio_policy_configuration.xml \
    $(LOCAL_PATH)/configs/audio/audio_policy_volumes.xml:$(TARGET_COPY_OUT_VENDOR)/etc/audio_policy_volumes.xml \
    $(LOCAL_PATH)/configs/audio/default_volume_tables.xml:$(TARGET_COPY_OUT_VENDOR)/etc/default_volume_tables.xml \
    $(LOCAL_PATH)/configs/audio/r_submix_audio_policy_configuration.xml:$(TARGET_COPY_OUT_VENDOR)/etc/r_submix_audio_policy_configuration.xml \
    $(LOCAL_PATH)/configs/audio/usb_audio_policy_configuration.xml:$(TARGET_COPY_OUT_VENDOR)/etc/usb_audio_policy_configuration.xml

MINDONE_OPEN_GPU ?= mali_ddk
MINDONE_OPEN_GPU_VULKAN ?= none
MINDONE_OPEN_GRALLOC ?= vendor
ifeq ($(filter $(MINDONE_OPEN_GPU_VULKAN),none panvk),)
$(error MINDONE_OPEN_GPU_VULKAN must be none or panvk, got $(MINDONE_OPEN_GPU_VULKAN))
endif
ifeq ($(MINDONE_OPEN_GPU_VULKAN),panvk)
ifneq ($(MINDONE_OPEN_GPU),panfrost)
$(error MINDONE_OPEN_GPU_VULKAN=panvk requires MINDONE_OPEN_GPU=panfrost)
endif
endif
ifeq ($(MINDONE_OPEN_GPU),panfrost)
ifeq ($(MINDONE_OPEN_GPU_VULKAN),panvk)
ifneq ($(wildcard vendor/ikko/mindone/open-cl/open-cl.mk),)
PRODUCT_COPY_FILES += \
    $(LOCAL_PATH)/configs/public.libraries-open-gpu-vulkan.txt:$(TARGET_COPY_OUT_VENDOR)/etc/public.libraries.txt
$(call inherit-product, vendor/ikko/mindone/open-cl/open-cl.mk)
else
PRODUCT_COPY_FILES += \
    $(LOCAL_PATH)/configs/public.libraries-open-gpu.txt:$(TARGET_COPY_OUT_VENDOR)/etc/public.libraries.txt
endif
else
PRODUCT_COPY_FILES += \
    $(LOCAL_PATH)/configs/public.libraries-open-gpu.txt:$(TARGET_COPY_OUT_VENDOR)/etc/public.libraries.txt
endif
else
PRODUCT_COPY_FILES += \
    $(LOCAL_PATH)/configs/public.libraries.txt:$(TARGET_COPY_OUT_VENDOR)/etc/public.libraries.txt
endif

PRODUCT_COPY_FILES += \
    frameworks/av/services/audiopolicy/config/bluetooth_audio_policy_configuration_7_0.xml:$(TARGET_COPY_OUT_VENDOR)/etc/bluetooth_audio_policy_configuration.xml

PRODUCT_PACKAGES += \
    android.hardware.bluetooth-service.mediatek

MINDONE_OPEN_BT_VENDOR ?= false
ifeq ($(MINDONE_OPEN_BT_VENDOR),true)
PRODUCT_SOONG_NAMESPACES += $(LOCAL_PATH)/bluetooth-open
PRODUCT_PACKAGES += \
    libbt_vendor_open
endif

PRODUCT_USE_DYNAMIC_PARTITIONS := true
PRODUCT_BUILD_SUPER_PARTITION := true

PRODUCT_PACKAGES += \
    fastbootd

PRODUCT_PACKAGES += \
    android.hardware.drm-service-lazy.clearkey \
    android.hardware.dumpstate-service.mindone \
    android.hardware.secure_element-service.mindone.radio \
    volte_md_status \
    mindone_wfca

MINDONE_OPEN_TEE_REE ?= false
ifeq ($(MINDONE_OPEN_TEE_REE),true)
PRODUCT_SOONG_NAMESPACES += $(LOCAL_PATH)/trustkernel-ree
PRODUCT_PACKAGES += \
    libteec_open \
    teed_open \
    android.hardware.gatekeeper-service.mindone.open \
    android.hardware.security.keymint-service.mindone
else
PRODUCT_PACKAGES += \
    android.hardware.gatekeeper-service.mindone
endif

MINDONE_OPEN_FINGERPRINT ?= false
ifeq ($(MINDONE_OPEN_FINGERPRINT),true)
PRODUCT_PACKAGES += \
    android.hardware.biometrics.fingerprint-service.mindone.direct
else
PRODUCT_PACKAGES += \
    android.hardware.biometrics.fingerprint-service.mindone
endif

PRODUCT_PACKAGES_DEBUG += \
    mindone-silead-ta-probe \
    kms-atomic-probe \
    mindone-cam-cli

MINDONE_OPEN_CAMERA ?= vendor
ifeq ($(MINDONE_OPEN_CAMERA),open)
PRODUCT_PACKAGES += \
    android.hardware.camera.provider-service.mindone.open \
    mindone_camera_profile_imx766 \
    mindone_camera_profile_imx890_ref \
    mindone_camera_look_natural_json \
    mindone_camera_look_natural_cube \
    mindone_camera_look_iphone_json \
    mindone_camera_look_iphone_cube \
    mindone_camera_look_vivid_json \
    mindone_camera_look_vivid_cube \
    mindone_camera_look_mono_json \
    mindone_camera_look_mono_cube \
    mindone_camera_extensions_impl \
    mindone_camera_extensions_impl_xml

PRODUCT_VENDOR_PROPERTIES += \
    persist.vendor.camera.stack=open

$(call inherit-product-if-exists, vendor/ikko/mindone/camera-ai/camera-ai.mk)
else
PRODUCT_PACKAGES += \
    android.hardware.camera.provider-service.mindone \
    vendor.mediatek.hardware.pq@2.0 \
    vendor.mediatek.hardware.power@2.0 \
    libcameracustom.camera.isp

PRODUCT_PACKAGES_DEBUG += \
    mindone_camera_profile_imx766 \
    mindone_camera_profile_imx890_ref \
    mindone_camera_look_natural_json \
    mindone_camera_look_natural_cube \
    mindone_camera_look_iphone_json \
    mindone_camera_look_iphone_cube \
    mindone_camera_look_vivid_json \
    mindone_camera_look_vivid_cube \
    mindone_camera_look_mono_json \
    mindone_camera_look_mono_cube \
    mindone_isp_shader_black_lsc \
    mindone_isp_shader_demosaic_ahd \
    mindone_isp_shader_ltm_blur \
    mindone_isp_shader_ccm_tonemap \
    mindone_isp_shader_rl_deconv \
    mindone_isp_shader_hdr_align_merge \
    mindone_isp_shader_video_isp_eis \
    mindone_isp_shader_nv12_scale_convert \
    mindone_isp_shader_portrait_bokeh

PRODUCT_COPY_FILES += \
    $(LOCAL_PATH)/camcolor/color.conf:$(TARGET_COPY_OUT_VENDOR)/etc/camera/color.conf
endif

MINDONE_OPEN_GNSS_DIRECT ?= false
ifeq ($(MINDONE_OPEN_GNSS_DIRECT),true)
PRODUCT_PACKAGES += \
    android.hardware.gnss-service.mindone.direct
else
PRODUCT_PACKAGES += \
    android.hardware.gnss-service.mindone
endif

PRODUCT_PACKAGES += \
    android.hardware.health-service.mediatek \
    android.hardware.health-service.mediatek-recovery

PRODUCT_PACKAGES += \
    vendor.lineage.health-service.default

$(call soong_config_set,lineage_health,charging_control_charging_path,/sys/class/cmd_charge_disable/cmd_charge_disable)
$(call soong_config_set,lineage_health,charging_control_charging_enabled,0)
$(call soong_config_set,lineage_health,charging_control_charging_disabled,1)
$(call soong_config_set_bool,lineage_health,charging_control_supports_toggle,true)
$(call soong_config_set_bool,lineage_health,charging_control_supports_bypass,true)

$(call inherit-product, hardware/lineage/compat/frameworks/compat.mk)
$(call inherit-product, hardware/mediatek/frameworks/mediatek-frameworks.mk)

PRODUCT_BOOT_JARS += \
    mediatek-ims-base



PRODUCT_PACKAGES += \
    android.hardware.light-service.lineage

PRODUCT_COPY_FILES += \
    $(LOCAL_PATH)/configs/media/media_profiles_V1_0.xml:$(TARGET_COPY_OUT_VENDOR)/etc/media_profiles_V1_0.xml

PRODUCT_PACKAGES += \
    mediacodec.policy \
    mediaextractor.policy \
    mediaswcodec.policy

ifeq ($(MINDONE_OPEN_GRALLOC),minigbm)
MINDONE_OPEN_MDP_DIRECT := true
else
MINDONE_OPEN_MDP_DIRECT ?= false
endif
ifeq ($(MINDONE_OPEN_MDP_DIRECT),true)
PRODUCT_PACKAGES += \
    android.hardware.media.c2-service-v4l2.direct \
    android.hardware.media.c2-v4l2-extended-seccomp_policy
else
PRODUCT_PACKAGES += \
    android.hardware.media.c2-service.mindone \
    android.hardware.media.c2-v4l2-extended-seccomp_policy
endif

PRODUCT_COPY_FILES += \
    $(LOCAL_PATH)/configs/media/media_codecs_mindone_c2.xml:$(TARGET_COPY_OUT_VENDOR)/etc/media_codecs.xml \
    $(LOCAL_PATH)/configs/media/media_codecs_performance.xml:$(TARGET_COPY_OUT_VENDOR)/etc/media_codecs_performance.xml \
    $(LOCAL_PATH)/configs/media/media_codecs_performance_mindone_c2.xml:$(TARGET_COPY_OUT_VENDOR)/etc/media_codecs_performance_c2.xml

PRODUCT_VENDOR_PROPERTIES += \
    ro.vendor.v4l2_codec2.decoder.supported.h264=true \
    ro.vendor.v4l2_codec2.decoder.supported.hevc=true \
    ro.vendor.v4l2_codec2.decoder.supported.vp8=true \
    ro.vendor.v4l2_codec2.decoder.supported.vp9=true \
    ro.vendor.v4l2_codec2.decoder.supported.mpeg4=true \
    ro.vendor.v4l2_codec2.decoder.supported.h263=true \
    ro.vendor.v4l2_codec2.encoder.supported.h264=true \
    ro.vendor.v4l2_codec2.encoder.supported.hevc=true \
    ro.vendor.v4l2_codec2.decode_concurrent_instances=16 \
    ro.vendor.v4l2_codec2.encode_concurrent_instances=4

PRODUCT_VENDOR_PROPERTIES += \
    media.c2.hal.selection=aidl

PRODUCT_PACKAGES += \
    android.hardware.memtrack-service.mediatek

PRODUCT_PACKAGES += \
    android.hardware.nfc-service.nxp \
    init.nfc.rc

PRODUCT_COPY_FILES += \
    $(LOCAL_PATH)/configs/nfc/libnfc-nci.conf:$(TARGET_COPY_OUT_VENDOR)/etc/libnfc-nci.conf \
    $(LOCAL_PATH)/configs/nfc/libnfc-nxp.conf:$(TARGET_COPY_OUT_VENDOR)/etc/libnfc-nxp.conf \
    $(LOCAL_PATH)/configs/nfc/libnfc-nxp_RF.conf:$(TARGET_COPY_OUT_VENDOR)/etc/libnfc-nxp_RF.conf

$(call inherit-product, hardware/mediatek/overlay/mssi.mk)


MINDONE_IS_CRDROID := $(if $(wildcard vendor/lineage/config/crdroid.mk),true,false)

PRODUCT_ENFORCE_RRO_TARGETS := *
ifeq ($(MINDONE_IS_CRDROID),true)
PRODUCT_ENFORCE_RRO_EXCLUDED_OVERLAYS += $(LOCAL_PATH)/overlay-crdroid/packages/apps/Launcher3
else
PRODUCT_ENFORCE_RRO_EXCLUDED_OVERLAYS += $(LOCAL_PATH)/overlay-lineage/packages/apps/Launcher3
endif

PRODUCT_PACKAGES += \
    android.hardware.hardware_keystore_V1.xml

PRODUCT_COPY_FILES += \
    frameworks/native/data/etc/android.hardware.audio.low_latency.xml:$(TARGET_COPY_OUT_VENDOR)/etc/permissions/android.hardware.audio.low_latency.xml \
    frameworks/native/data/etc/android.hardware.bluetooth_le.xml:$(TARGET_COPY_OUT_VENDOR)/etc/permissions/android.hardware.bluetooth_le.xml \
    frameworks/native/data/etc/android.hardware.bluetooth.xml:$(TARGET_COPY_OUT_VENDOR)/etc/permissions/android.hardware.bluetooth.xml \
    frameworks/native/data/etc/android.hardware.camera.flash-autofocus.xml:$(TARGET_COPY_OUT_VENDOR)/etc/permissions/android.hardware.camera.flash-autofocus.xml \
    frameworks/native/data/etc/android.hardware.camera.front.xml:$(TARGET_COPY_OUT_VENDOR)/etc/permissions/android.hardware.camera.front.xml \
    frameworks/native/data/etc/android.hardware.camera.full.xml:$(TARGET_COPY_OUT_VENDOR)/etc/permissions/android.hardware.camera.full.xml \
    frameworks/native/data/etc/android.hardware.camera.manual_postprocessing.xml:$(TARGET_COPY_OUT_VENDOR)/etc/permissions/android.hardware.camera.manual_postprocessing.xml \
    frameworks/native/data/etc/android.hardware.camera.manual_sensor.xml:$(TARGET_COPY_OUT_VENDOR)/etc/permissions/android.hardware.camera.manual_sensor.xml \
    frameworks/native/data/etc/android.hardware.camera.raw.xml:$(TARGET_COPY_OUT_VENDOR)/etc/permissions/android.hardware.camera.raw.xml \
    frameworks/native/data/etc/android.hardware.faketouch.xml:$(TARGET_COPY_OUT_VENDOR)/etc/permissions/android.hardware.faketouch.xml \
    frameworks/native/data/etc/android.hardware.keystore.app_attest_key.xml:$(TARGET_COPY_OUT_VENDOR)/etc/permissions/android.hardware.keystore.app_attest_key.xml \
    frameworks/native/data/etc/android.hardware.location.gps.xml:$(TARGET_COPY_OUT_VENDOR)/etc/permissions/android.hardware.location.gps.xml \
    frameworks/native/data/etc/android.hardware.nfc.hcef.xml:$(TARGET_COPY_OUT_VENDOR)/etc/permissions/android.hardware.nfc.hcef.xml \
    frameworks/native/data/etc/android.hardware.nfc.hce.xml:$(TARGET_COPY_OUT_VENDOR)/etc/permissions/android.hardware.nfc.hce.xml \
    frameworks/native/data/etc/android.hardware.nfc.uicc.xml:$(TARGET_COPY_OUT_VENDOR)/etc/permissions/android.hardware.nfc.uicc.xml \
    frameworks/native/data/etc/android.hardware.nfc.xml:$(TARGET_COPY_OUT_VENDOR)/etc/permissions/android.hardware.nfc.xml \
    frameworks/native/data/etc/android.hardware.sensor.accelerometer.xml:$(TARGET_COPY_OUT_VENDOR)/etc/permissions/android.hardware.sensor.accelerometer.xml \
    frameworks/native/data/etc/android.hardware.sensor.compass.xml:$(TARGET_COPY_OUT_VENDOR)/etc/permissions/android.hardware.sensor.compass.xml \
    frameworks/native/data/etc/android.hardware.sensor.gyroscope.xml:$(TARGET_COPY_OUT_VENDOR)/etc/permissions/android.hardware.sensor.gyroscope.xml \
    frameworks/native/data/etc/android.hardware.sensor.light.xml:$(TARGET_COPY_OUT_VENDOR)/etc/permissions/android.hardware.sensor.light.xml \
    frameworks/native/data/etc/android.hardware.sensor.proximity.xml:$(TARGET_COPY_OUT_VENDOR)/etc/permissions/android.hardware.sensor.proximity.xml \
    frameworks/native/data/etc/android.hardware.sensor.stepcounter.xml:$(TARGET_COPY_OUT_VENDOR)/etc/permissions/android.hardware.sensor.stepcounter.xml \
    frameworks/native/data/etc/android.hardware.sensor.stepdetector.xml:$(TARGET_COPY_OUT_VENDOR)/etc/permissions/android.hardware.sensor.stepdetector.xml \
    frameworks/native/data/etc/android.hardware.se.omapi.uicc.xml:$(TARGET_COPY_OUT_VENDOR)/etc/permissions/android.hardware.se.omapi.uicc.xml \
    frameworks/native/data/etc/android.hardware.telephony.gsm.xml:$(TARGET_COPY_OUT_VENDOR)/etc/permissions/android.hardware.telephony.gsm.xml \
    frameworks/native/data/etc/android.hardware.telephony.ims.xml:$(TARGET_COPY_OUT_VENDOR)/etc/permissions/android.hardware.telephony.ims.xml \
    frameworks/native/data/etc/android.hardware.touchscreen.multitouch.distinct.xml:$(TARGET_COPY_OUT_VENDOR)/etc/permissions/android.hardware.touchscreen.multitouch.distinct.xml \
    frameworks/native/data/etc/android.hardware.touchscreen.multitouch.jazzhand.xml:$(TARGET_COPY_OUT_VENDOR)/etc/permissions/android.hardware.touchscreen.multitouch.jazzhand.xml \
    frameworks/native/data/etc/android.hardware.touchscreen.multitouch.xml:$(TARGET_COPY_OUT_VENDOR)/etc/permissions/android.hardware.touchscreen.multitouch.xml \
    frameworks/native/data/etc/android.hardware.touchscreen.xml:$(TARGET_COPY_OUT_VENDOR)/etc/permissions/android.hardware.touchscreen.xml \
    frameworks/native/data/etc/android.hardware.usb.accessory.xml:$(TARGET_COPY_OUT_VENDOR)/etc/permissions/android.hardware.usb.accessory.xml \
    frameworks/native/data/etc/android.hardware.usb.host.xml:$(TARGET_COPY_OUT_VENDOR)/etc/permissions/android.hardware.usb.host.xml \
    frameworks/native/data/etc/android.hardware.wifi.direct.xml:$(TARGET_COPY_OUT_VENDOR)/etc/permissions/android.hardware.wifi.direct.xml \
    frameworks/native/data/etc/android.hardware.wifi.passpoint.xml:$(TARGET_COPY_OUT_VENDOR)/etc/permissions/android.hardware.wifi.passpoint.xml \
    frameworks/native/data/etc/android.hardware.wifi.xml:$(TARGET_COPY_OUT_VENDOR)/etc/permissions/android.hardware.wifi.xml \
    frameworks/native/data/etc/android.software.ipsec_tunnels.xml:$(TARGET_COPY_OUT_VENDOR)/etc/permissions/android.software.ipsec_tunnels.xml \
    frameworks/native/data/etc/android.software.ipsec_tunnel_migration.xml:$(TARGET_COPY_OUT_VENDOR)/etc/permissions/android.software.ipsec_tunnel_migration.xml \
    frameworks/native/data/etc/android.software.midi.xml:$(TARGET_COPY_OUT_VENDOR)/etc/permissions/android.software.midi.xml \
    frameworks/native/data/etc/android.software.verified_boot.xml:$(TARGET_COPY_OUT_VENDOR)/etc/permissions/android.software.verified_boot.xml \
    frameworks/native/data/etc/handheld_core_hardware.xml:$(TARGET_COPY_OUT_VENDOR)/etc/permissions/handheld_core_hardware.xml

ifneq ($(MINDONE_OPEN_GPU),panfrost)
PRODUCT_COPY_FILES += \
    frameworks/native/data/etc/android.hardware.opengles.aep.xml:$(TARGET_COPY_OUT_VENDOR)/etc/permissions/android.hardware.opengles.aep.xml \
    frameworks/native/data/etc/android.hardware.vulkan.compute-0.xml:$(TARGET_COPY_OUT_VENDOR)/etc/permissions/android.hardware.vulkan.compute.xml \
    frameworks/native/data/etc/android.hardware.vulkan.level-1.xml:$(TARGET_COPY_OUT_VENDOR)/etc/permissions/android.hardware.vulkan.level.xml \
    frameworks/native/data/etc/android.hardware.vulkan.version-1_3.xml:$(TARGET_COPY_OUT_VENDOR)/etc/permissions/android.hardware.vulkan.version.xml \
    frameworks/native/data/etc/android.software.opengles.deqp.level-2025-03-01.xml:$(TARGET_COPY_OUT_VENDOR)/etc/permissions/android.software.opengles.deqp.level.xml \
    frameworks/native/data/etc/android.software.vulkan.deqp.level-2025-03-01.xml:$(TARGET_COPY_OUT_VENDOR)/etc/permissions/android.software.vulkan.deqp.level.xml
else ifeq ($(MINDONE_OPEN_GPU_VULKAN),panvk)
PRODUCT_COPY_FILES += \
    frameworks/native/data/etc/android.hardware.vulkan.compute-0.xml:$(TARGET_COPY_OUT_VENDOR)/etc/permissions/android.hardware.vulkan.compute.xml \
    frameworks/native/data/etc/android.hardware.vulkan.level-0.xml:$(TARGET_COPY_OUT_VENDOR)/etc/permissions/android.hardware.vulkan.level.xml \
    frameworks/native/data/etc/android.hardware.vulkan.version-1_4.xml:$(TARGET_COPY_OUT_VENDOR)/etc/permissions/android.hardware.vulkan.version.xml
endif

TARGET_BOARD_PLATFORM := mt6789

ifeq ($(MINDONE_OPEN_GPU),panfrost)
PRODUCT_COPY_FILES += \
    $(LOCAL_PATH)/configs/perf/powerhint-open-gpu.json:$(TARGET_COPY_OUT_VENDOR)/etc/powerhint.json \
    $(LOCAL_PATH)/configs/perf/task_profiles.json:$(TARGET_COPY_OUT_VENDOR)/etc/task_profiles.json
else
PRODUCT_COPY_FILES += \
    $(LOCAL_PATH)/configs/perf/powerhint.json:$(TARGET_COPY_OUT_VENDOR)/etc/powerhint.json \
    $(LOCAL_PATH)/configs/perf/task_profiles.json:$(TARGET_COPY_OUT_VENDOR)/etc/task_profiles.json
endif

PRODUCT_PACKAGES += \
    android.hardware.power-service.lineage-libperfmgr \
    libmtkperf_client_vendor \
    libmtkperf_client

MINDONE_OPEN_HWC ?= false
ifneq ($(MINDONE_OPEN_CAMERA)-$(MINDONE_OPEN_HWC),open-true)
PRODUCT_PACKAGES += \
    vendor.mediatek.hardware.mtkpower@1.2-service.mindone
endif

ENABLE_VENDOR_RIL_SERVICE := true

MINDONE_OPEN_RADIO ?= false
ifeq ($(MINDONE_OPEN_RADIO),true)
PRODUCT_PACKAGES += android.hardware.radio-service.mindone vsim-adaptor mindone_ipsec_cacerts_symlink
else
PRODUCT_PACKAGES += rild-mindone vsim-adaptor mindone_ipsec_cacerts_symlink
endif

PRODUCT_PACKAGES += \
    chipinfo \
    fstab.mt8781 \
    fstab.mt8781.vendor_ramdisk \
    init.cgroup.rc \
    init.connectivity.rc \
    init.connectivity.common.rc \
    init_connectivity.rc \
    init.modem.rc \
    init.mt8781.rc \
    init.mtkgki.rc \
    init.project.rc \
    init.sensor_2_0.rc \
    ueventd.mt6789.rc \
    init.connsys_drv.rc \
    init.mindone-system_ext.rc \
    mindone-fast-insmod.sh

MINDONE_OPEN_MODEM_PLUMBING ?= false
ifneq ($(MINDONE_OPEN_MODEM_PLUMBING),true)
PRODUCT_PACKAGES += \
    init.bip_ap.rc \
    vendor.mediatek.hardware.netdagent.xml
endif

PRODUCT_PACKAGES += \
    init.recovery.mt8781.rc

MINDONE_OPEN_SENSORS_RUST ?= false
ifeq ($(MINDONE_OPEN_SENSORS_RUST),true)
PRODUCT_PACKAGES += \
    android.hardware.sensors-service.mindone.rust
else
PRODUCT_PACKAGES += \
    android.hardware.sensors-service.mindone
endif

PRODUCT_COPY_FILES += \
    device/ikko/mindone/audio-hf/mixer_paths.xml:$(TARGET_COPY_OUT_VENDOR)/etc/mixer_paths.xml


PRODUCT_PACKAGES += \
    mindone_mux_rs

PRODUCT_PACKAGES += \
    android.hardware.thermal-service.mediatek

PRODUCT_COPY_FILES += \
    device/ikko/mindone/configs/thermal/thermal_info_config.json:$(TARGET_COPY_OUT_VENDOR)/etc/thermal_info_config.json

PRODUCT_COPY_FILES += \
    device/ikko/mindone/configs/displayconfig/display_port_0.xml:$(TARGET_COPY_OUT_VENDOR)/etc/displayconfig/display_port_0.xml

PRODUCT_PACKAGES += \
    MindOneKeyHandler

PRODUCT_COPY_FILES += \
    device/ikko/mindone/keylayout/mtk-kpd.kl:$(TARGET_COPY_OUT_VENDOR)/usr/keylayout/mtk-kpd.kl \
    device/ikko/mindone/keylayout/mtk-pmic-keys.kl:$(TARGET_COPY_OUT_VENDOR)/usr/keylayout/mtk-pmic-keys.kl

BOARD_SHIPPING_API_LEVEL := 33
PRODUCT_SHIPPING_API_LEVEL := 35
PRODUCT_MAX_PAGE_SIZE_SUPPORTED := 16384
PRODUCT_OTA_ENFORCE_VINTF_KERNEL_REQUIREMENTS := true

PRODUCT_SYSTEM_PROPERTIES += ro.telephony.sim.count=1

PRODUCT_SYSTEM_PROPERTIES += dalvik.vm.background-dex2oat-cpu-set=0,1,2,3,4,5
PRODUCT_SYSTEM_PROPERTIES += dalvik.vm.background-dex2oat-threads=3
PRODUCT_SYSTEM_PROPERTIES += \
    dalvik.vm.usap_pool_enabled=true \
    dalvik.vm.usap_pool_size_max=4 \
    dalvik.vm.usap_pool_size_min=1 \
    dalvik.vm.usap_refill_threshold=1

PRODUCT_HIDL_ENABLED := true
PRODUCT_PACKAGES += \
    hwservicemanager \
    vndservicemanager \
    vndservice

PRODUCT_SOONG_NAMESPACES += \
    $(LOCAL_PATH) \
    $(LOCAL_PATH)/codec2 \
    hardware/google/interfaces \
    hardware/google/pixel \
    hardware/google/pixel/pixelstats \
    hardware/google/pixel/power-libperfmgr \
    hardware/lineage/interfaces/power-libperfmgr \
    hardware/mediatek \
    hardware/mediatek/libmtkperf_client

PRODUCT_PACKAGES += \
    android.hardware.usb-service.mediatek \
    android.hardware.usb.gadget-service.mediatek \
    init.mt6789.usb.rc

$(call soong_config_set_bool,mediatek_gadget,use_custom_usb_gadget_rc,true)

PRODUCT_PACKAGES += \
    android.hardware.vibrator-service.mindone \
    mindone_aw862xx_haptic_bin \
    mindone_aw87xxx_acf_bin

PRODUCT_SOONG_NAMESPACES += \
    hardware/mediatek/wlan/wifi_hal

PRODUCT_PACKAGES += \
    android.hardware.wifi-service \
    hostapd \
    wlan_assistant \
    wpa_supplicant \
    wpa_supplicant.conf

PRODUCT_COPY_FILES += \
    $(LOCAL_PATH)/configs/connsys/WMT_SOC.cfg:$(TARGET_COPY_OUT_VENDOR)/firmware/WMT_SOC.cfg \
    $(LOCAL_PATH)/configs/wifi/p2p_supplicant_overlay.conf:$(TARGET_COPY_OUT_VENDOR)/etc/wifi/p2p_supplicant_overlay.conf \
    $(LOCAL_PATH)/configs/wifi/wpa_supplicant_overlay.conf:$(TARGET_COPY_OUT_VENDOR)/etc/wifi/wpa_supplicant_overlay.conf \
    $(LOCAL_PATH)/configs/wifi/regulatory.db:$(TARGET_COPY_OUT_VENDOR)/firmware/regulatory.db \
    $(LOCAL_PATH)/configs/wifi/regulatory.db.p7s:$(TARGET_COPY_OUT_VENDOR)/firmware/regulatory.db.p7s

$(call inherit-product, vendor/ikko/mindone/mindone-vendor.mk)

PRODUCT_VENDOR_PROPERTIES += \
    ro.vendor.rc=/vendor/etc/init/hw/ \
    ro.vendor.init.sensor.rc=init.sensor_2_0.rc

PRODUCT_VENDOR_PROPERTIES += \
    persist.vendor.enable.thermal.genl=true

PRODUCT_COPY_FILES += \
    $(LOCAL_PATH)/configs/permissions/privapp-permissions-mediatek-ims.xml:$(TARGET_COPY_OUT_SYSTEM_EXT)/etc/permissions/privapp-permissions-mediatek-ims.xml \
    $(LOCAL_PATH)/configs/sysconfig/com.mediatek.ims.config.xml:$(TARGET_COPY_OUT_SYSTEM_EXT)/etc/sysconfig/com.mediatek.ims.config.xml \
    $(LOCAL_PATH)/configs/ipsec/carrier_cacerts.conf:$(TARGET_COPY_OUT_VENDOR)/etc/ipsec/carrier_cacerts.conf \
    $(LOCAL_PATH)/configs/appcompat/compat_framework_overrides.xml:$(TARGET_COPY_OUT_PRODUCT)/etc/appcompat/compat_framework_overrides.xml


DEVICE_PACKAGE_OVERLAYS += $(LOCAL_PATH)/overlay
ifeq ($(MINDONE_IS_CRDROID),true)
DEVICE_PACKAGE_OVERLAYS += $(LOCAL_PATH)/overlay-crdroid
else
DEVICE_PACKAGE_OVERLAYS += $(LOCAL_PATH)/overlay-lineage
endif

TARGET_SCREEN_WIDTH := 1080
TARGET_SCREEN_HEIGHT := 1240

PRODUCT_COPY_FILES += \
    frameworks/native/data/etc/android.hardware.fingerprint.xml:$(TARGET_COPY_OUT_VENDOR)/etc/permissions/android.hardware.fingerprint.xml

ifneq ($(MINDONE_OPEN_HWC),true)
PRODUCT_PACKAGES += vendor.lineage.livedisplay-service.mindone
endif

MINDONE_OPEN_CONNSYS_WMT ?= false
MINDONE_OPEN_MODEM_BOOT ?= false
MINDONE_OPEN_VOWIFI ?= false

ifneq ($(MINDONE_OPEN_GPU),panfrost)
PRODUCT_PACKAGES += libged
else ifneq ($(MINDONE_OPEN_GRALLOC),minigbm)
PRODUCT_PACKAGES += libged
else ifneq ($(MINDONE_OPEN_HWC),true)
PRODUCT_PACKAGES += libged
else ifneq ($(MINDONE_OPEN_CAMERA),open)
PRODUCT_PACKAGES += libged
endif

PRODUCT_PACKAGES += android.hardware.tetheroffload-service.mindone

PRODUCT_PACKAGES += \
    CarrierConfigOverlayMindone \
    MssiWifiCountryOverlay \
    SettingsOverlayMindone \
    TetheringConfigOverlayMindone \
    TetheringConfigOverlayGoogleMindone

ifeq ($(MINDONE_IS_CRDROID),true)
PRODUCT_PACKAGES += UpdaterOverlayMindoneCrDroid
else
PRODUCT_PACKAGES += UpdaterOverlayMindone
endif

PRODUCT_PACKAGES += mindone_gauged

MINDONE_OPEN_FUELGAUGE ?= false
ifneq ($(MINDONE_OPEN_FUELGAUGE),true)
PRODUCT_PACKAGES += init.fuelgauged_charger.rc
else
PRODUCT_PACKAGES += init.mindone-open-fuelgauge.rc
endif

MINDONE_OPEN_VIDEO_SHIMS ?= false
ifeq ($(MINDONE_OPEN_VIDEO_SHIMS),true)
PRODUCT_SOONG_NAMESPACES += $(LOCAL_PATH)/ion-open
PRODUCT_PACKAGES += libion_mtk_open
endif

MINDONE_OPEN_VCU ?= false
ifeq ($(MINDONE_OPEN_VCU),true)
PRODUCT_SOONG_NAMESPACES += $(LOCAL_PATH)/vcu-open
PRODUCT_PACKAGES += v3avpud_open
endif

MINDONE_OPEN_SPEECH_PARSER ?= false

ifeq ($(MINDONE_OPEN_GPU),panfrost)
PRODUCT_PACKAGES += \
    mesa3d \
    init.mindone-open-gpu.rc \
    init.mindone-open-gpu-system-ext.rc
endif

ifeq ($(MINDONE_OPEN_GRALLOC),vendor)
PRODUCT_PACKAGES += mapper.mediatek.shim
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
$(call soong_config_set,minigbm_upstream,platform,mt6789)
$(call soong_config_set_bool,minigbm_upstream,enable_gbm_mesa_driver,false)
PRODUCT_PACKAGES += \
    android.hardware.graphics.allocator-service.minigbm_upstream \
    mapper.minigbm_upstream
endif

ifeq ($(MINDONE_OPEN_HWC),true)
PRODUCT_PACKAGES += android.hardware.composer.hwc3-service.drm
ifneq ($(MINDONE_OPEN_GRALLOC),minigbm)
PRODUCT_COPY_FILES += \
    $(LOCAL_PATH)/configs/gralloc/dpu_open_hwc.xml:$(TARGET_COPY_OUT_VENDOR)/etc/gralloc/dpu.xml
endif
endif

ifeq ($(MINDONE_OPEN_CONNSYS_WMT),true)
PRODUCT_SOONG_NAMESPACES += $(LOCAL_PATH)/connsys-wmt
PRODUCT_PACKAGES += \
    wmt_loader_open \
    wmt_launcher_open \
    libconnfem_open
endif

ifeq ($(MINDONE_OPEN_MODEM_PLUMBING),true)
PRODUCT_SOONG_NAMESPACES += $(LOCAL_PATH)/modem-plumbing
PRODUCT_PACKAGES += \
    muxreport_open \
    netdagent_open \
    ccci_rpcd_open \
    bip_ap_open
endif

ifeq ($(MINDONE_OPEN_MODEM_BOOT),true)
PRODUCT_SOONG_NAMESPACES += $(LOCAL_PATH)/modem-boot
PRODUCT_PACKAGES += \
    ccci_mdinit_open \
    nvram_daemon_open
endif

ifeq ($(MINDONE_OPEN_VOWIFI),true)
PRODUCT_SOONG_NAMESPACES += \
    $(LOCAL_PATH)/vowifi-open \
    external/strongswan
PRODUCT_PACKAGES += \
    xcap_open \
    epdg_wod_open \
    charon_open \
    mindone_strongswan_open_conf \
    mindone_swanctl_open_conf
endif
