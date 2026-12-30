/*
 * SPDX-FileCopyrightText: 2026 The LineageOS Project
 * SPDX-License-Identifier: Apache-2.0
 */

#include "mindone/cam/AiPhotoEngine.h"
#include "mindone/cam/gpu/VulkanIspPipeline.h"
#include "mindone/cam/hal/CameraProviderAidl.h"
#include "mindone/cam/hal/CameraSessionCore.h"
#include "mindone/cam/hal/HallFlipMonitor.h"
#include "mindone/cam/hal/HfImuPoller.h"
#include "mindone/cam/hal/MtkIsp6sLegacyBackend.h"
#include "mindone/cam/hal/OisController.h"
#include "mindone/cam/hal/V4l2CaptureBackend.h"

#include <csignal>
#include <cstdlib>
#include <iostream>
#include <memory>
#include <thread>

#if defined(MINDONE_ANDROID_SOONG_BUILD)
#define LOG_TAG "mindone.camera.open"
#include <android-base/properties.h>
#include <android/binder_manager.h>
#include <android/binder_process.h>
#include <log/log.h>
#include <pthread.h>
#include <signal.h>
#endif

int main() {
    std::signal(SIGPIPE, SIG_IGN);
#if defined(MINDONE_ANDROID_SOONG_BUILD)
    sigset_t reload_set;
    sigemptyset(&reload_set);
    sigaddset(&reload_set, SIGUSR1);
    pthread_sigmask(SIG_BLOCK, &reload_set, nullptr);
#endif

    auto probe = mindone::cam::hal::MtkIsp6sLegacyBackend::probeHardware();
    std::shared_ptr<mindone::cam::hal::ICaptureBackend> backend;
    if (probe.recommended_backend == "legacy_mtk_isp6s") {
        backend = std::make_shared<mindone::cam::hal::MtkIsp6sLegacyBackend>();
    } else {
        mindone::cam::hal::V4l2DevicePaths v4l2_paths;
        v4l2_paths.defer_raw10_unpack = true;
        v4l2_paths.exposure_pipeline_lag_frames = 2U;
        backend = std::make_shared<mindone::cam::hal::V4l2CaptureBackend>(v4l2_paths);
    }
    auto core = std::make_shared<mindone::cam::hal::CameraProviderCore>(
        mindone::cam::SensorRegistry::createDefault(), backend);

    auto vk_isp = std::make_shared<mindone::cam::gpu::VulkanIspPipeline>();
    (void)vk_isp->initialize();
    core->setIspPipeline(vk_isp);

#if defined(MINDONE_ANDROID_SOONG_BUILD)
    std::thread([core]() {
        core->prewarmEeprom();
        auto ai = std::make_shared<mindone::cam::AiPhotoEngine>();
        mindone::cam::AiPhotoConfig aicfg;
        const std::string btype = ::android::base::GetProperty("ro.build.type", "");
        if (::android::base::GetBoolProperty("ro.debuggable", false) ||
            btype == "userdebug" || btype == "eng") {
            (void)mindone::cam::AiPhotoConfig::loadJsonOverride(
                "/data/vendor/camera/mindone/ai_override.json", &aicfg);
        }
        (void)ai->initialize(aicfg);
        core->setAiEngine(std::move(ai));
    }).detach();
#endif

#if defined(MINDONE_ANDROID_SOONG_BUILD)
    std::thread([vk_isp, reload_set]() {
        sigset_t wait_set = reload_set;
        for (;;) {
            int sig = 0;
            if (sigwait(&wait_set, &sig) == 0 && sig == SIGUSR1) {
                auto rst = vk_isp->reloadShaders();
                ALOGI("SIGUSR1 shader reload: %s (%s)", rst.ok() ? "ok" : "failed",
                      rst.message.c_str());
            }
        }
    }).detach();
#endif

    auto ois = std::make_shared<mindone::cam::hal::OisController>();
    core->setOisDriver(ois);

    auto imu = std::make_shared<mindone::cam::hal::HfImuPoller>();
    core->setImuGyroDriver(imu);

#if defined(MINDONE_ANDROID_SOONG_BUILD)
    const bool flip_exclusive =
        ::android::base::GetBoolProperty("persist.vendor.camera.flip_exclusive", false);
    const bool hall_attached =
        flip_exclusive &&
        core->attachHallFlipMonitor(mindone::cam::hal::HallFlipMonitor::kDefaultHallSysfsPath);
    const char* hall_state = flip_exclusive ? (hall_attached ? "active" : "absent") : "disabled";
    ALOGI("MindOne Open Camera Provider: hall_flip=%s ois=%s imu=%s vulkan=%s", hall_state,
          ois->isAvailable() ? "ready" : "absent", imu->isAvailable() ? "hf_manager" : "absent",
          vk_isp->deviceInfo().using_cpu_fallback ? "cpu_fallback" : "gpu");

    ABinderProcess_setThreadPoolMaxThreadCount(16);
    ABinderProcess_startThreadPool();
    auto provider = mindone::cam::hal::createOpenCameraProviderAidl(core);
    binder_status_t status = AServiceManager_addService(
        provider->asBinder().get(), "android.hardware.camera.provider.ICameraProvider/internal/0");
    LOG_ALWAYS_FATAL_IF(status != STATUS_OK, "Open AIDL provider registration failed: %d", status);
    ALOGI("MindOne Open Camera Provider AIDL V3 registered (%zu logical cameras)",
          core->getCameraIdList().size());
    ABinderProcess_joinThreadPool();
    return EXIT_FAILURE;
#else
    mindone::cam::hal::OpenCameraProviderService service(core);
    auto ids = service.getCameraIdList();
    std::cout << "mindone-open-camera-hal host self-check: " << ids.size()
              << " logical camera(s)\n";
    for (const auto& name : ids) {
        mindone::cam::hal::StaticCameraCharacteristics chars;
        auto st = service.getCharacteristics(name, &chars);
        std::string reason;
        if (!st.ok() || !mindone::cam::hal::StaticMetadataBuilder::validate(chars, &reason)) {
            std::cerr << "Camera " << name << " validation failed: " << reason << "\n";
            return EXIT_FAILURE;
        }
        mindone::cam::hal::ProviderDeviceCost cost;
        if (!service.getResourceCost(name, &cost).ok()) {
            std::cerr << "Camera " << name << " resource cost failed\n";
            return EXIT_FAILURE;
        }
        std::cout << "  camera[" << name << "] sensor=" << chars.sensor_id
                  << " facing=" << (chars.facing_front ? "front" : "rear")
                  << " orient=" << chars.sensor_orientation
                  << " active=" << chars.active_array_width << "x" << chars.active_array_height
                  << " default=" << chars.default_pixel_array_width << "x"
                  << chars.default_pixel_array_height
                  << " conflicts=" << cost.conflicting_devices.size() << "\n";
    }
    return EXIT_SUCCESS;
#endif
}
