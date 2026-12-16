// SPDX-FileCopyrightText: 2026 The LineageOS Project
// SPDX-License-Identifier: Apache-2.0

#pragma once

#include "CommandHandler.h"

#include <android/binder_ibinder.h>
#include <android/binder_parcel.h>
#include <android/binder_status.h>
#include <memory>
#include <string>

namespace mindone::netdagent {

inline constexpr const char* kServiceDescriptor =
    "vendor.mediatek.hardware.netdagent.INetdagents";
inline constexpr const char* kServiceInstanceName =
    "vendor.mediatek.hardware.netdagent.INetdagents/default";
inline constexpr int32_t kInterfaceVersion = 1;
inline constexpr const char* kInterfaceHash = "1687dfd3e48650ddeb8552358710390d1cc525d6";

class NetdagentService final {
  public:
    explicit NetdagentService(std::shared_ptr<CommandHandler> handler);

    AIBinder* createBinder();
    bool dispatch(const std::string& cmd);

  private:
    static void* onCreate(void* args);
    static void onDestroy(void* user_data);
    static binder_status_t onTransact(AIBinder* binder, transaction_code_t code,
                                      const AParcel* in, AParcel* out);

    std::shared_ptr<CommandHandler> handler_;
};

}
