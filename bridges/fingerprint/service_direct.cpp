/*
 * SPDX-FileCopyrightText: 2026 The LineageOS Project
 * SPDX-License-Identifier: Apache-2.0
 */
#define LOG_TAG "mindone-direct-fingerprint"

#include "DirectFingerprintService.h"
#include "SileadBackend.h"
#include "SileadDevice.h"
#include "TkTeecClient.h"

#include <android-base/logging.h>
#include <android/binder_manager.h>
#include <android/binder_process.h>

#include <chrono>
#include <memory>
#include <string>
#include <thread>

int main() {
    ABinderProcess_setThreadPoolMaxThreadCount(0);

    auto transport = std::make_unique<mindone::TkTeecClient>("/dev/tkcoredrv");
    auto device = std::make_unique<mindone::SileadDevice>("/dev/silead_fp");
    auto backend = std::make_shared<mindone::SileadBackend>(std::move(transport), std::move(device));
    bool ready = false;
    for (int attempt = 1; attempt <= 30; ++attempt) {
        if (backend->initialize()) {
            ready = true;
            break;
        }
        if (attempt < 30) {
            LOG(WARNING) << "Direct Silead fingerprint init attempt " << attempt
                         << "/30 failed; retrying";
            std::this_thread::sleep_for(std::chrono::milliseconds(500));
        }
    }
    if (!ready) {
        LOG(ERROR) << "Cannot initialize direct Silead fingerprint backend after 30 attempts";
        return 1;
    }

    auto service = ndk::SharedRefBase::make<mindone::DirectFingerprintService>(backend);
    const std::string instance =
            std::string(mindone::DirectFingerprintService::descriptor) + "/default";
    binder_status_t st = AServiceManager_addService(service->asBinder().get(), instance.c_str());
    if (st != STATUS_OK) {
        LOG(ERROR) << "addService(" << instance << ") failed: " << st;
        backend->shutdown();
        return 1;
    }
    LOG(INFO) << "registered " << instance << " with direct Silead TA backend";
    ABinderProcess_joinThreadPool();
    backend->shutdown();
    return 1;
}
