/*
 * SPDX-FileCopyrightText: 2026 The LineageOS Project
 * SPDX-License-Identifier: Apache-2.0
 */
#pragma once
#include <cstdint>
namespace aidl::android::hardware::keymaster {
enum class HardwareAuthenticatorType : int32_t {
    NONE = 0,
    PASSWORD = 1,
    FINGERPRINT = 2,
};
}
