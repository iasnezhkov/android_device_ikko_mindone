/*
 * SPDX-FileCopyrightText: 2026 The LineageOS Project
 * SPDX-License-Identifier: Apache-2.0
 */

#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace mindone::camera {

constexpr char kMtkZslSection[] = "com.mediatek.control.capture";
constexpr char kMtkZslName[] = "zsl.mode";
constexpr uint32_t kMtkZslExpectedTag = 0x800b000a;
constexpr uint8_t kMtkZslTagTypeByte = 0;
constexpr int32_t kZslMaxWidth = 4096;
constexpr int32_t kZslMaxHeight = 3072;
constexpr int64_t kUsageVideoEncoder = 0x10000;

struct ZslVendorTag {
    std::string section;
    std::string name;
    uint32_t tagId = 0;
    uint8_t tagType = 0;
};

struct ZslStreamSummary {
    bool isOutput = true;
    int32_t format = 0;
    int32_t width = 0;
    int32_t height = 0;
    int64_t usage = 0;
};

enum class ZslRequestAction : uint8_t {
    Keep = 0,
    Disable = 1,
};

inline uint32_t resolveMtkZslModeTag(const std::vector<ZslVendorTag>& tags) {
    for (const auto& tag : tags) {
        if (tag.section == kMtkZslSection && tag.name == kMtkZslName &&
            tag.tagType == kMtkZslTagTypeByte && tag.tagId != 0) {
            return tag.tagId;
        }
    }
    return 0;
}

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
                                    uint8_t afTrigger, uint8_t lastAeState = 0,
                                    uint8_t sensorPixelMode = 0, bool hasInputBuffer = false,
                                    uint8_t lastAfState = 0, uint8_t lastLensState = 0) {
    constexpr uint8_t kIntentStillCapture = 2;
    constexpr uint8_t kControlModeAuto = 1;
    constexpr uint8_t kAeModeOn = 1;
    constexpr uint8_t kAeModeOnAutoFlash = 2;
    constexpr uint8_t kAeStateFlashRequired = 4;
    constexpr uint8_t kAeStatePrecapture = 5;
    constexpr uint8_t kAfStatePassiveScan = 1;
    constexpr uint8_t kAfStateActiveScan = 3;
    constexpr uint8_t kAfStateNotFocusedLocked = 5;
    constexpr uint8_t kAfStatePassiveUnfocused = 6;
    constexpr uint8_t kLensStateMoving = 1;
    constexpr uint8_t kFlashOff = 0;
    constexpr uint8_t kTriggerIdle = 0;
    constexpr uint8_t kPixelModeMaxRes = 1;
    if (hasInputBuffer) return false;
    if (captureIntent != kIntentStillCapture) return false;
    if (controlMode != kControlModeAuto) return false;
    if (aeMode != kAeModeOn && aeMode != kAeModeOnAutoFlash) return false;
    if (aeMode == kAeModeOnAutoFlash &&
        (lastAeState == kAeStateFlashRequired || lastAeState == kAeStatePrecapture)) {
        return false;
    }
    if (lastLensState == kLensStateMoving) return false;
    if (lastAfState == kAfStatePassiveScan || lastAfState == kAfStateActiveScan ||
        lastAfState == kAfStateNotFocusedLocked || lastAfState == kAfStatePassiveUnfocused) {
        return false;
    }
    if (flashMode != kFlashOff) return false;
    if (aePrecaptureTrigger != kTriggerIdle || afTrigger != kTriggerIdle) return false;
    if (sensorPixelMode == kPixelModeMaxRes) return false;
    return true;
}

inline ZslRequestAction zslRequestAction(bool zslSession, bool hasEnableZsl,
                                         uint8_t currentEnableZsl, bool eligible) {
    if (!hasEnableZsl || currentEnableZsl == 0) {
        return ZslRequestAction::Keep;
    }
    if (!zslSession || !eligible) {
        return ZslRequestAction::Disable;
    }
    return ZslRequestAction::Keep;
}

}
