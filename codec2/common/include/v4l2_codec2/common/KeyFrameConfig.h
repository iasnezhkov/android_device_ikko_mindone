// SPDX-FileCopyrightText: 2026 The LineageOS Project
// SPDX-License-Identifier: BSD-3-Clause

#ifndef ANDROID_V4L2_CODEC2_COMMON_KEY_FRAME_CONFIG_H
#define ANDROID_V4L2_CODEC2_COMMON_KEY_FRAME_CONFIG_H

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <limits>

namespace android {

inline constexpr uint32_t kMaxV4L2GopSize = 65535u;

inline uint32_t computeKeyFramePeriod(int64_t periodUs, float frameRate) {
    if (periodUs < 0 || periodUs == std::numeric_limits<int64_t>::max()) {
        return 0;
    }
    if (!std::isfinite(frameRate) || frameRate <= 0.0f) {
        return 1;
    }
    const double period = static_cast<double>(periodUs) / 1e6 * static_cast<double>(frameRate);
    if (!std::isfinite(period) ||
        period >= static_cast<double>(std::numeric_limits<uint32_t>::max())) {
        return std::numeric_limits<uint32_t>::max();
    }
    return static_cast<uint32_t>(std::max(std::round(period), 1.0));
}

inline int32_t clampV4L2GopSize(uint32_t keyFramePeriod) {
    if (keyFramePeriod == 0) {
        return 0;
    }
    return static_cast<int32_t>(std::min(keyFramePeriod, kMaxV4L2GopSize));
}

inline uint32_t nextKeyFrameCounter(uint32_t counter, uint32_t keyFramePeriod) {
    if (keyFramePeriod == 0) {
        return 1;
    }
    if (counter >= keyFramePeriod - 1) {
        return 0;
    }
    return counter + 1;
}

}

#endif
