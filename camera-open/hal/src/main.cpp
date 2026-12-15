/*
 * SPDX-FileCopyrightText: 2026 The LineageOS Project
 * SPDX-License-Identifier: Apache-2.0
 */

#include "mindone/cam/hal/CameraProviderAidl.h"
#include "mindone/cam/hal/CameraSessionCore.h"

#include <atomic>
#include <csignal>
#include <cstdlib>
#include <iostream>
#include <memory>

#if defined(__ANDROID__) && defined(MINDONE_AOSP_AIDL_BUILD)
#define LOG_TAG "mindone.camera.open"
#include <android/binder_manager.h>
#include <android/binder_process.h>
#include <log/log.h>
#endif

namespace {

volatile std::sig_atomic_t g_reload_requested = 0;

void handleReloadSignal(int) {
    g_reload_requested = 1;
}

}

int main() {
    std::signal(SIGPIPE, SIG_IGN);
    struct sigaction sa{};
    sa.sa_handler = handleReloadSignal;
    sigemptyset(&sa.sa_mask);
    sa.sa_flags = SA_RESTART;
    (void)sigaction(SIGUSR1, &sa, nullptr);
    auto core = std::make_shared<mindone::cam::hal::CameraProviderCore>();

#if defined(__ANDROID__) && defined(MINDONE_AOSP_AIDL_BUILD)
    ABinderProcess_setThreadPoolMaxThreadCount(16);
    ABinderProcess_startThreadPool();
    auto provider = mindone::cam::hal::createOpenCameraProviderAidl(core);
    binder_status_t status = AServiceManager_addService(
        provider->asBinder().get(), "android.hardware.camera.provider.ICameraProvider/internal/0");
    LOG_ALWAYS_FATAL_IF(status != STATUS_OK, "Open AIDL provider registration failed: %d", status);
    ALOGI("MindOne Open Camera Provider registered (%zu logical cameras)",
          core->getCameraIdList().size());
    ABinderProcess_joinThreadPool();
    return EXIT_FAILURE;
#else
    auto ids = core->getCameraIdList();
    std::cout << "mindone-open-camera-hal host self-check: " << ids.size()
              << " logical camera(s)\n";
    for (const auto& id : ids) {
        mindone::cam::hal::StaticCameraCharacteristics chars;
        auto st = core->getCharacteristics(id, &chars);
        std::string reason;
        if (!st.ok() || !mindone::cam::hal::StaticMetadataBuilder::validate(chars, &reason)) {
            std::cerr << "Camera " << id << " validation failed: " << reason << "\n";
            return EXIT_FAILURE;
        }
        std::cout << "  camera[" << id << "] sensor=" << chars.sensor_id
                  << " facing=" << (chars.facing_front ? "front" : "rear")
                  << " orient=" << chars.sensor_orientation
                  << " active=" << chars.active_array_width << "x" << chars.active_array_height
                  << " default=" << chars.default_pixel_array_width << "x"
                  << chars.default_pixel_array_height << "\n";
    }
    return EXIT_SUCCESS;
#endif
}
