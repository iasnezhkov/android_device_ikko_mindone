// SPDX-FileCopyrightText: 2026 The LineageOS Project
// SPDX-License-Identifier: Apache-2.0

#include "CommandHandler.h"
#include "NetdagentService.h"

#include <android/log.h>
#include <csignal>
#include <cstdint>
#include <memory>
#include <string>

#if __has_include(<android/binder_manager.h>)
#include <android/binder_manager.h>
#else
extern "C" {
binder_status_t AServiceManager_addService(AIBinder* binder, const char* instance);
}
#endif

#if __has_include(<android/binder_process.h>)
#include <android/binder_process.h>
#else
extern "C" {
bool ABinderProcess_setThreadPoolMaxThreadCount(uint32_t numThreads);
void ABinderProcess_joinThreadPool(void);
}
#endif

int main() {
    std::signal(SIGPIPE, SIG_IGN);

    auto runner = std::make_shared<mindone::netdagent::PosixCommandRunner>();
    auto handler = std::make_shared<mindone::netdagent::CommandHandler>(runner);
    handler->initOemChains();

    ABinderProcess_setThreadPoolMaxThreadCount(4);

    mindone::netdagent::NetdagentService service(handler);
    AIBinder* binder = service.createBinder();
    if (binder == nullptr) {
        __android_log_print(ANDROID_LOG_ERROR, "netdagent_open", "failed to allocate binder");
        return 1;
    }
    const binder_status_t status =
        AServiceManager_addService(binder, mindone::netdagent::kServiceInstanceName);
    if (status != STATUS_OK) {
        AIBinder_decStrong(binder);
        __android_log_print(ANDROID_LOG_ERROR, "netdagent_open",
                            "AServiceManager_addService(%s) failed: %d",
                            mindone::netdagent::kServiceInstanceName, static_cast<int>(status));
        return 1;
    }

    __android_log_print(ANDROID_LOG_INFO, "netdagent_open", "registered %s",
                        mindone::netdagent::kServiceInstanceName);
    ABinderProcess_joinThreadPool();
    AIBinder_decStrong(binder);
    return 0;
}
