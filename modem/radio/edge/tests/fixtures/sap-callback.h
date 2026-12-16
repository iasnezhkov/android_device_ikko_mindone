/*
 * SPDX-License-Identifier: Apache-2.0
 * SPDX-FileCopyrightText: 2026 The LineageOS Project
 */

#pragma once
#include "Edge.h"
#include <aidl/android/hardware/radio/sap/SapConnectRsp.h>
#include <aidl/android/hardware/radio/sap/SapResultCode.h>
#include <vector>
namespace aidl::android::hardware::radio::sap {
struct ISapCallback : ::ndk::ICInterface {
    virtual ::ndk::ScopedAStatus connectResponse(int32_t, SapConnectRsp, int32_t) = 0;
    virtual ::ndk::ScopedAStatus disconnectResponse(int32_t) = 0;
    virtual ::ndk::ScopedAStatus apduResponse(int32_t, SapResultCode, const std::vector<uint8_t>&) = 0;
    virtual ::ndk::ScopedAStatus transferAtrResponse(int32_t, SapResultCode, const std::vector<uint8_t>&) = 0;
    virtual ::ndk::ScopedAStatus powerResponse(int32_t, SapResultCode) = 0;
    virtual ::ndk::ScopedAStatus resetSimResponse(int32_t, SapResultCode) = 0;
    virtual ::ndk::ScopedAStatus transferCardReaderStatusResponse(int32_t, SapResultCode, int32_t) = 0;
    virtual ::ndk::ScopedAStatus transferProtocolResponse(int32_t, SapResultCode) = 0;
};
}
