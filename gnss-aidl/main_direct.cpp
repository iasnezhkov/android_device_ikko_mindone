/*
 * SPDX-FileCopyrightText: 2026 The LineageOS Project
 * SPDX-License-Identifier: Apache-2.0
 */

#include <android-base/logging.h>
#include <android/binder_manager.h>
#include <android/binder_process.h>

#include <cstdlib>
#include <memory>

#include "DirectGnssService.h"
#include "DirectMnlBackend.h"
#include "MnlTransport.h"

int main() {
    ABinderProcess_setThreadPoolMaxThreadCount(4);
    ABinderProcess_startThreadPool();
    auto transport = std::make_shared<mindone::gnss::mnl::UnixDgramMnlTransport>();
    auto backend = std::make_shared<mindone::gnss::DirectMnlBackend>(transport);
    CHECK(backend->start());
    auto gnss = ndk::SharedRefBase::make<mindone::gnss::DirectGnss>(backend);
    CHECK_EQ(AServiceManager_addService(gnss->asBinder().get(),
                                        "android.hardware.gnss.IGnss/default"),
             STATUS_OK);
    ABinderProcess_joinThreadPool();
    return EXIT_FAILURE;
}
