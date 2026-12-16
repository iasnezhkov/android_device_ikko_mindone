/*
 * SPDX-FileCopyrightText: 2026 The LineageOS Project
 * SPDX-License-Identifier: Apache-2.0
 */

#pragma once

#include <algorithm>
#include <cstdint>

namespace mindone::camera {

constexpr int32_t kNormalMaxFps = 30;
constexpr int32_t kHighFps = 60;
constexpr int64_t kHighFpsFrameDuration = 16666666;
constexpr int32_t kHfpsMode60 = 1;

struct FpsRange {
    int32_t low = 0;
    int32_t high = 0;

    bool operator==(const FpsRange& other) const = default;
};

inline bool clampAeTargetFpsRange(bool hfpsActive, int32_t low, int32_t high, FpsRange* out) {
    if (out != nullptr) {
        out->low = low;
        out->high = high;
    }
    if (hfpsActive || high <= kNormalMaxFps) {
        return false;
    }
    if (out != nullptr) {
        out->low = std::min(low, kNormalMaxFps);
        out->high = kNormalMaxFps;
    }
    return true;
}

inline bool highFpsSessionActive(bool streamsEligible, bool highFpsReq, bool injectedHfps,
                                 bool hasClientHfps, int32_t clientHfps,
                                 bool constrainedHighSpeed = false) {
    if (constrainedHighSpeed) {
        return true;
    }
    if (hasClientHfps) {
        return clientHfps == kHfpsMode60;
    }
    return streamsEligible && highFpsReq && injectedHfps;
}

struct HighFpsSessionState {
    bool active = false;

    void reset() { active = false; }

    void configure(bool isActive) { active = isActive; }

    bool clampRange(int32_t low, int32_t high, FpsRange* out) const {
        return clampAeTargetFpsRange(active, low, high, out);
    }
};

}
