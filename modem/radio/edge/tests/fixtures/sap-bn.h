/*
 * SPDX-License-Identifier: Apache-2.0
 * SPDX-FileCopyrightText: 2026 The LineageOS Project
 */

#pragma once
#include "Edge.h"
#include <aidl/android/hardware/radio/sap/ISapCallback.h>
#include <aidl/android/hardware/radio/sap/SapApduType.h>
#include <aidl/android/hardware/radio/sap/SapTransferProtocol.h>
#include <memory>
#include <vector>
namespace aidl::android::hardware::radio::sap {
struct BnSap : ::ndk::ICInterface {
    virtual ::ndk::ScopedAStatus setCallback(const std::shared_ptr<ISapCallback>&) = 0;
    virtual ::ndk::ScopedAStatus connectReq(int32_t, int32_t) = 0;
    virtual ::ndk::ScopedAStatus disconnectReq(int32_t) = 0;
    virtual ::ndk::ScopedAStatus apduReq(int32_t, SapApduType, const std::vector<uint8_t>&) = 0;
    virtual ::ndk::ScopedAStatus transferAtrReq(int32_t) = 0;
    virtual ::ndk::ScopedAStatus powerReq(int32_t, bool) = 0;
    virtual ::ndk::ScopedAStatus resetSimReq(int32_t) = 0;
    virtual ::ndk::ScopedAStatus transferCardReaderStatusReq(int32_t) = 0;
    virtual ::ndk::ScopedAStatus setTransferProtocolReq(int32_t, SapTransferProtocol) = 0;
};
}
