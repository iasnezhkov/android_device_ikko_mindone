/*
 * SPDX-License-Identifier: Apache-2.0
 * SPDX-FileCopyrightText: 2026 The LineageOS Project
 */

#pragma once
#include "Callbacks.h"
#include "mindone_radio.h"
#include <aidl/android/hardware/radio/modem/RadioState.h>
#include <aidl/android/hardware/radio/network/SignalStrength.h>
#include <array>
#include <functional>
#include <mutex>
#include <optional>
namespace mindone::radio {
class Indications {
public:
    using ExternalSink = std::function<void(const mr_indication&)>;
    void setExternalSink(ExternalSink sink);
    void deliver(const mr_indication& indication, const std::function<Snapshot(Service)>& current);
    void initial(Service service, const Snapshot& snapshot);
private:
    void connected(Service service, const Snapshot& snapshot);
    std::mutex deliveryMutex_;
    std::mutex mutex_;
    bool connected_ = false;
    std::array<std::optional<uint64_t>, static_cast<size_t>(Service::Count)> connectedGenerations_{};
    std::optional<uint64_t> resetGeneration_;
    ::aidl::android::hardware::radio::modem::RadioState radio_ = ::aidl::android::hardware::radio::modem::RadioState::UNAVAILABLE;
    std::optional<::aidl::android::hardware::radio::network::SignalStrength> signal_;
    ExternalSink externalSink_;
};
}
