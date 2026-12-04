/*
 * SPDX-FileCopyrightText: 2026 The LineageOS Project
 * SPDX-License-Identifier: Apache-2.0
 */

#pragma once

#include <cstdint>
#include <vector>

namespace mindone::camera {

constexpr uint32_t kMtkZslModeTag = 0x8003000a;
constexpr int32_t kZslMaxWidth = 4096;
constexpr int32_t kZslMaxHeight = 3072;
constexpr int64_t kUsageVideoEncoder = 0x10000;

struct ZslStreamSummary {
    bool isOutput = true;
    int32_t format = 0;
    int32_t width = 0;
    int32_t height = 0;
    int64_t usage = 0;
};

inline bool zslEligibleSession(bool normalMode, const std::vector<ZslStreamSummary>& streams,
                               bool highFpsRequested) {
    if (!normalMode || streams.empty() || highFpsRequested) return false;
    bool hasPreview = false;
    bool hasStill = false;
    for (const auto& s : streams) {
        if (!s.isOutput) return false;
        if (s.width <= 0 || s.height <= 0 || s.width > kZslMaxWidth || s.height > kZslMaxHeight) {
            return false;
        }
        if ((s.usage & kUsageVideoEncoder) != 0) return false;
        if (s.format == 33) {
            hasStill = true;
        } else if (s.format == 34 || s.format == 35) {
            hasPreview = true;
        }
    }
    return hasPreview && hasStill;
}

inline bool zslEligibleStillRequest(uint8_t captureIntent, uint8_t controlMode, uint8_t aeMode,
                                    uint8_t flashMode, uint8_t aePrecaptureTrigger,
                                    uint8_t afTrigger) {
    constexpr uint8_t kIntentStillCapture = 2;
    constexpr uint8_t kControlModeOff = 0;
    constexpr uint8_t kAeModeOn = 1;
    constexpr uint8_t kFlashOff = 0;
    constexpr uint8_t kTriggerIdle = 0;
    if (captureIntent != kIntentStillCapture) return false;
    if (controlMode == kControlModeOff) return false;
    if (aeMode != kAeModeOn) return false;
    if (flashMode != kFlashOff) return false;
    if (aePrecaptureTrigger != kTriggerIdle || afTrigger != kTriggerIdle) return false;
    return true;
}

}
