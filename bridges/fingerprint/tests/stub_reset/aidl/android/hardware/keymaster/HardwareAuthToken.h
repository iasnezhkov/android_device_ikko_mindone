/*
 * SPDX-FileCopyrightText: 2026 The LineageOS Project
 * SPDX-License-Identifier: Apache-2.0
 */
#pragma once
#include "HardwareAuthenticatorType.h"
#include <cstdint>
#include <vector>
namespace aidl::android::hardware::keymaster {
struct Timestamp {
    int64_t milliSeconds = 0;
};
struct HardwareAuthToken {
    int64_t challenge = 0;
    int64_t userId = 1;
    int64_t authenticatorId = 0;
    HardwareAuthenticatorType authenticatorType = HardwareAuthenticatorType::PASSWORD;
    Timestamp timestamp{};
    std::vector<uint8_t> mac = std::vector<uint8_t>(32, 0x5a);
};
}
