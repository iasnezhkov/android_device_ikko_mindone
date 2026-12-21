/*
 * SPDX-FileCopyrightText: 2026 The LineageOS Project
 * SPDX-License-Identifier: Apache-2.0
 */

#pragma once

#include <algorithm>
#include <cstdint>
#include <vector>

namespace mindone::camera {

constexpr int32_t kNormalMaxFps = 30;
constexpr int32_t kHighFps = 60;
constexpr int64_t kHighFpsFrameDuration = 16666666;
constexpr int32_t kHfpsMode60 = 1;
constexpr int64_t kHighFpsMaxWidth = 2048;
constexpr int64_t kHighFpsMaxHeight = 1152;
constexpr int64_t kHighFpsUsageVideoEncoder = 0x10000;
constexpr int64_t kHighFpsUseCaseVideoRecord = 3;

struct HighFpsStreamSummary {
    bool isOutput = true;
    int64_t format = 0;
    int64_t width = 0;
    int64_t height = 0;
    int64_t usage = 0;
    int64_t useCase = 0;
};

inline bool highFpsOutputEligible(int64_t format, int64_t width, int64_t height) {
    return (format == 34 || format == 35) && width > 0 && height > 0 &&
           width <= kHighFpsMaxWidth && height <= kHighFpsMaxHeight;
}

inline bool highFpsStreamsEligible(bool normalMode,
                                   const std::vector<HighFpsStreamSummary>& streams) {
    if (!normalMode || streams.empty()) return false;
    bool hasVideoOutput = false;
    bool hasBlobOutput = false;
    bool hasEncoderOutput = false;
    for (const auto& stream : streams) {
        if (!stream.isOutput) return false;
        if (stream.format == 33) {
            hasBlobOutput = true;
            continue;
        }
        if (!highFpsOutputEligible(stream.format, stream.width, stream.height)) return false;
        hasVideoOutput = true;
        if ((stream.usage & kHighFpsUsageVideoEncoder) != 0 ||
            stream.useCase == kHighFpsUseCaseVideoRecord) {
            hasEncoderOutput = true;
        }
    }
    if (hasBlobOutput && !hasEncoderOutput) return false;
    return hasVideoOutput;
}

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
