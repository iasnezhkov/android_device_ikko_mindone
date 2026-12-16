// SPDX-FileCopyrightText: 2026 The LineageOS Project
// SPDX-License-Identifier: Apache-2.0

#include "NetdagentService.h"

#include <android/log.h>
#include <cstdint>
#include <cstring>
#include <string>
#include <utility>

#if __has_include(<android/binder_stability.h>)
#include <android/binder_stability.h>
#else
extern "C" {
void AIBinder_markVintfStability(AIBinder* binder);
}
#endif

namespace mindone::netdagent {

namespace {

constexpr const char* kLogTag = "netdagent_open";
constexpr transaction_code_t kTransactionDispatchCmd = FIRST_CALL_TRANSACTION + 0;
constexpr transaction_code_t kTransactionGetInterfaceVersion = LAST_CALL_TRANSACTION - 0;
constexpr transaction_code_t kTransactionGetInterfaceHash = LAST_CALL_TRANSACTION - 1;

static_assert(kTransactionDispatchCmd == 0x00000001u);
static_assert(kTransactionGetInterfaceVersion == 0x00ffffffu);
static_assert(kTransactionGetInterfaceHash == 0x00fffffeu);

bool stringAllocator(void* string_data, int32_t length, char** buffer) {
    if (length <= 0) {
        *buffer = nullptr;
        return false;
    }
    auto* target = static_cast<std::string*>(string_data);
    target->resize(static_cast<std::size_t>(length));
    *buffer = target->data();
    return true;
}

AIBinder_Class* getNetdagentBinderClass(AIBinder_Class_onCreate on_create,
                                        AIBinder_Class_onDestroy on_destroy,
                                        AIBinder_Class_onTransact on_transact) {
    static AIBinder_Class* binder_class =
        AIBinder_Class_define(kServiceDescriptor, on_create, on_destroy, on_transact);
    return binder_class;
}

}

NetdagentService::NetdagentService(std::shared_ptr<CommandHandler> handler)
    : handler_(std::move(handler)) {}

void* NetdagentService::onCreate(void* args) {
    return args;
}

void NetdagentService::onDestroy(void* user_data) {
    (void)user_data;
}

bool NetdagentService::dispatch(const std::string& cmd) {
    const bool ok = handler_ ? handler_->dispatchCommand(cmd) : false;
    __android_log_print(ok ? ANDROID_LOG_INFO : ANDROID_LOG_WARN, kLogTag,
                        "dispatchNetdagentCmd result=%d", ok ? 1 : 0);
    return ok;
}

binder_status_t NetdagentService::onTransact(AIBinder* binder, transaction_code_t code,
                                             const AParcel* in, AParcel* out) {
    auto* service = static_cast<NetdagentService*>(AIBinder_getUserData(binder));
    if (service == nullptr) {
        return STATUS_UNEXPECTED_NULL;
    }
    if (code == kTransactionDispatchCmd) {
        std::string cmd;
        binder_status_t status = AParcel_readString(in, &cmd, stringAllocator);
        if (status != STATUS_OK) {
            return status;
        }
        if (!cmd.empty() && cmd.back() == '\0') {
            cmd.pop_back();
        }
        const bool result = service->dispatch(cmd);
        AStatus* ok_status = AStatus_newOk();
        status = AParcel_writeStatusHeader(out, ok_status);
        AStatus_delete(ok_status);
        if (status != STATUS_OK) {
            return status;
        }
        return AParcel_writeBool(out, result);
    }
    if (code == kTransactionGetInterfaceVersion) {
        AStatus* ok_status = AStatus_newOk();
        binder_status_t status = AParcel_writeStatusHeader(out, ok_status);
        AStatus_delete(ok_status);
        if (status != STATUS_OK) {
            return status;
        }
        return AParcel_writeInt32(out, kInterfaceVersion);
    }
    if (code == kTransactionGetInterfaceHash) {
        AStatus* ok_status = AStatus_newOk();
        binder_status_t status = AParcel_writeStatusHeader(out, ok_status);
        AStatus_delete(ok_status);
        if (status != STATUS_OK) {
            return status;
        }
        return AParcel_writeString(out, kInterfaceHash,
                                   static_cast<int32_t>(std::strlen(kInterfaceHash)));
    }
    return STATUS_UNKNOWN_TRANSACTION;
}

AIBinder* NetdagentService::createBinder() {
    AIBinder_Class* clazz = getNetdagentBinderClass(onCreate, onDestroy, onTransact);
    AIBinder* binder = AIBinder_new(clazz, this);
    if (binder != nullptr) {
        AIBinder_markVintfStability(binder);
    }
    return binder;
}

}
