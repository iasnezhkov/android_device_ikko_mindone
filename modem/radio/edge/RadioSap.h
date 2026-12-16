/*
 * SPDX-License-Identifier: Apache-2.0
 * SPDX-FileCopyrightText: 2026 The LineageOS Project
 */

#pragma once
#include "Edge.h"
#include <aidl/android/hardware/radio/sap/BnSap.h>
#include <aidl/android/hardware/radio/sap/ISapCallback.h>
#include <aidl/android/hardware/radio/sap/SapApduType.h>
#include <aidl/android/hardware/radio/sap/SapConnectRsp.h>
#include <aidl/android/hardware/radio/sap/SapResultCode.h>
#include <aidl/android/hardware/radio/sap/SapTransferProtocol.h>
#include <memory>
#include <vector>

namespace mindone::radio {
class RadioSap final : public ::aidl::android::hardware::radio::sap::BnSap {
public:
    explicit RadioSap(std::shared_ptr<Edge> edge) : edge_(std::move(edge)) {}
    ::ndk::ScopedAStatus setCallback(const std::shared_ptr<::aidl::android::hardware::radio::sap::ISapCallback>& in_sapCallback) override;
    ::ndk::ScopedAStatus connectReq(int32_t in_token, int32_t in_maxMsgSize) override;
    ::ndk::ScopedAStatus disconnectReq(int32_t in_token) override;
    ::ndk::ScopedAStatus apduReq(int32_t in_token, ::aidl::android::hardware::radio::sap::SapApduType in_type, const std::vector<uint8_t>& in_command) override;
    ::ndk::ScopedAStatus transferAtrReq(int32_t in_token) override;
    ::ndk::ScopedAStatus powerReq(int32_t in_token, bool in_state) override;
    ::ndk::ScopedAStatus resetSimReq(int32_t in_token) override;
    ::ndk::ScopedAStatus transferCardReaderStatusReq(int32_t in_token) override;
    ::ndk::ScopedAStatus setTransferProtocolReq(int32_t in_token, ::aidl::android::hardware::radio::sap::SapTransferProtocol in_transferProtocol) override;
private:
    std::shared_ptr<Edge> edge_;
};
}
