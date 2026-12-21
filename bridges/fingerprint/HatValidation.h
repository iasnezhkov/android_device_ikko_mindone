/*
 * SPDX-FileCopyrightText: 2026 The LineageOS Project
 * SPDX-License-Identifier: Apache-2.0
 */
#ifndef MINDONE_HAT_VALIDATION_H_
#define MINDONE_HAT_VALIDATION_H_

#include "HatCodec.h"
#include "HatTypes.h"

#include <aidl/android/hardware/keymaster/HardwareAuthToken.h>
#include <aidl/android/hardware/keymaster/HardwareAuthenticatorType.h>

#include <array>
#include <cstdint>
#include <functional>

namespace mindone {

inline constexpr int64_t kMaxResetLockoutHatAgeMs = 60000;

using TeeHatVerifyFn = std::function<HatValidationResult(const std::array<uint8_t, kHwAuthTokenSize>&)>;

inline bool isResetLockoutHatStructurallyValid(
        const ::aidl::android::hardware::keymaster::HardwareAuthToken& hat, int64_t nowMs) {
    const int64_t timestampMs = hat.timestamp.milliSeconds;
    const uint32_t authType = static_cast<uint32_t>(hat.authenticatorType);
    const bool passwordAuth =
            (authType &
             static_cast<uint32_t>(
                     ::aidl::android::hardware::keymaster::HardwareAuthenticatorType::PASSWORD)) !=
            0;
    bool nonZeroMac = false;
    for (uint8_t byte : hat.mac) {
        if (byte != 0u) {
            nonZeroMac = true;
            break;
        }
    }
    if (timestampMs < 0 || timestampMs > nowMs ||
        nowMs - timestampMs > kMaxResetLockoutHatAgeMs ||
        hat.userId == 0 || !passwordAuth || hat.mac.size() != 32 || !nonZeroMac) {
        return false;
    }
    return true;
}

inline HatValidationResult validateResetLockoutHat(
        const ::aidl::android::hardware::keymaster::HardwareAuthToken& hat, int64_t nowMs,
        bool requireTeeVerify, const TeeHatVerifyFn& teeVerifier = nullptr) {
    if (!isResetLockoutHatStructurallyValid(hat, nowMs)) {
        return HatValidationResult::kInvalidStructure;
    }
    if (!requireTeeVerify) {
        return HatValidationResult::kOk;
    }
    if (!teeVerifier) {
        return HatValidationResult::kTeeUnavailable;
    }
    const auto hatBytes = hatToBytes(hat);
    return teeVerifier(hatBytes);
}

}

#endif
