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

#include <memory>
#include <string>

int main() {
    ABinderProcess_setThreadPoolMaxThreadCount(0);

    auto transport = std::make_unique<mindone::TkTeecClient>("/dev/tkcoredrv");
    auto device = std::make_unique<mindone::SileadDevice>("/dev/silead_fp");
    auto backend = std::make_shared<mindone::SileadBackend>(std::move(transport), std::move(device));
    if (!backend->initialize()) {
        LOG(ERROR) << "Cannot initialize direct Silead fingerprint backend";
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
