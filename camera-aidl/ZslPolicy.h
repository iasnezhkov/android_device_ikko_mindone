/*
 * SPDX-FileCopyrightText: 2026 The LineageOS Project
 * SPDX-License-Identifier: Apache-2.0
 */

#pragma once

#include <cmath>
#include <cstdint>
#include <string>
#include <utility>
#include <vector>

namespace mindone::camera {

constexpr char kMtkZslSection[] = "com.mediatek.control.capture";
constexpr char kMtkZslName[] = "zsl.mode";
constexpr uint32_t kMtkZslExpectedTag = 0x800b000a;
constexpr uint8_t kMtkZslTagTypeByte = 0;
constexpr int32_t kZslMaxWidth = 4096;
constexpr int32_t kZslMaxHeight = 3072;
constexpr int64_t kUsageVideoEncoder = 0x10000;
constexpr int64_t kZslDefaultLookbackMs = 260;
constexpr int64_t kZslSettleMarginMs = 60;
constexpr int64_t kZslDefaultMinSettleMs = kZslDefaultLookbackMs + kZslSettleMarginMs;
constexpr float kZslFocusDistanceDelta = 0.05f;

constexpr uint8_t kZslAfModeOff = 0;
constexpr uint8_t kZslAfModeAuto = 1;
constexpr uint8_t kZslAfModeContinuousPicture = 4;
constexpr uint8_t kZslAfTriggerIdle = 0;
constexpr uint8_t kZslAfStateInactive = 0;
constexpr uint8_t kZslAfStatePassiveScan = 1;
constexpr uint8_t kZslAfStatePassiveFocused = 2;
constexpr uint8_t kZslAfStateActiveScan = 3;
constexpr uint8_t kZslAfStateFocusedLocked = 4;
constexpr uint8_t kZslAfStateNotFocusedLocked = 5;
constexpr uint8_t kZslAfStatePassiveUnfocused = 6;
constexpr uint8_t kZslAeStateInactive = 0;
constexpr uint8_t kZslAeStateSearching = 1;
constexpr uint8_t kZslAeStateConverged = 2;
constexpr uint8_t kZslAeStateLocked = 3;
constexpr uint8_t kZslAeStateFlashRequired = 4;
constexpr uint8_t kZslAeStatePrecapture = 5;
constexpr uint8_t kZslAePrecaptureIdle = 0;
constexpr uint8_t kZslAePrecaptureStart = 1;
constexpr uint8_t kZslLensStateStationary = 0;
constexpr uint8_t kZslLensStateMoving = 1;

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

struct ZslFocusSnapshot {
    uint8_t aeState = kZslAeStateInactive;
    uint8_t afState = kZslAfStateInactive;
    uint8_t lensState = kZslLensStateStationary;
    uint8_t afMode = kZslAfModeContinuousPicture;
    int64_t settledMs = 0;
};

struct ZslFocusState {
    uint8_t lastAeState = kZslAeStateInactive;
    uint8_t lastAfState = kZslAfStateInactive;
    uint8_t lastLensState = kZslLensStateStationary;
    bool hasLastFocusDistance = false;
    float lastFocusDistance = 0.0f;
    bool hasStableFocusDistance = false;
    float stableFocusDistance = 0.0f;
    bool hasLastAfMode = false;
    uint8_t lastAfMode = kZslAfModeContinuousPicture;
    bool hasLastAfRegions = false;
    std::vector<int32_t> lastAfRegions;
    bool stable = false;
    int64_t stableSinceNs = 0;
    int64_t lastEventNs = 0;
    bool initialized = false;

    static bool isStateUnstable(uint8_t aeState, uint8_t afState, uint8_t lensState) {
        if (lensState == kZslLensStateMoving) return true;
        if (afState != kZslAfStatePassiveFocused && afState != kZslAfStateFocusedLocked) {
            return true;
        }
        if (aeState == kZslAeStateSearching || aeState == kZslAeStatePrecapture) return true;
        return false;
    }

    static std::vector<int32_t> normalizeAfRegions(const std::vector<int32_t>& raw) {
        if (raw.empty() || (raw.size() % 5) != 0) return raw;
        bool anyWeighted = false;
        for (size_t i = 0; i < raw.size(); i += 5) {
            if (raw[i + 4] > 0) {
                anyWeighted = true;
                break;
            }
        }
        return anyWeighted ? raw : std::vector<int32_t>{};
    }

    int64_t advanceClock(int64_t nowNs) {
        if (!initialized) {
            lastEventNs = nowNs;
            initialized = true;
            return nowNs;
        }
        if (nowNs < lastEventNs) {
            return lastEventNs;
        }
        lastEventNs = nowNs;
        return nowNs;
    }

    void reset(int64_t nowNs) {
        lastAeState = kZslAeStateInactive;
        lastAfState = kZslAfStateInactive;
        lastLensState = kZslLensStateStationary;
        hasLastFocusDistance = false;
        lastFocusDistance = 0.0f;
        hasStableFocusDistance = false;
        stableFocusDistance = 0.0f;
        hasLastAfMode = false;
        lastAfMode = kZslAfModeContinuousPicture;
        hasLastAfRegions = false;
        lastAfRegions.clear();
        stable = false;
        stableSinceNs = 0;
        lastEventNs = nowNs;
        initialized = true;
    }

    void markUnstable(int64_t nowNs) {
        advanceClock(nowNs);
        stable = false;
        stableSinceNs = 0;
        hasStableFocusDistance = false;
    }

    void onResult(int64_t nowNs, bool hasAe, uint8_t aeState, bool hasAf, uint8_t afState,
                  bool hasLens, uint8_t lensState, bool hasFocusDistance, float focusDistance) {
        const int64_t t = advanceClock(nowNs);
        if (hasAe) lastAeState = aeState;
        if (hasAf) lastAfState = afState;
        if (hasLens) lastLensState = lensState;
        const bool validFocus = hasFocusDistance && std::isfinite(focusDistance);
        bool unstable = isStateUnstable(lastAeState, lastAfState, lastLensState);
        if (validFocus && stable && hasStableFocusDistance &&
            std::fabs(focusDistance - stableFocusDistance) > kZslFocusDistanceDelta) {
            unstable = true;
        }
        if (validFocus) {
            lastFocusDistance = focusDistance;
            hasLastFocusDistance = true;
        }
        if (unstable) {
            stable = false;
            stableSinceNs = 0;
            hasStableFocusDistance = false;
            return;
        }
        if (!stable) {
            stable = true;
            stableSinceNs = t;
            if (validFocus) {
                stableFocusDistance = focusDistance;
                hasStableFocusDistance = true;
            } else if (hasLastFocusDistance) {
                stableFocusDistance = lastFocusDistance;
                hasStableFocusDistance = true;
            } else {
                hasStableFocusDistance = false;
            }
        } else if (!hasStableFocusDistance && validFocus) {
            stableFocusDistance = focusDistance;
            hasStableFocusDistance = true;
        }
    }

    void onRequest(int64_t nowNs, bool hasAfTrigger, uint8_t afTrigger, bool hasAePrecapture,
                   uint8_t aePrecapture, bool hasAfMode, uint8_t afMode, bool hasAfRegions,
                   const std::vector<int32_t>& afRegions) {
        const int64_t t = advanceClock(nowNs);
        bool unstable = false;
        if (hasAfTrigger && afTrigger != kZslAfTriggerIdle) {
            unstable = true;
        }
        if (hasAePrecapture && aePrecapture == kZslAePrecaptureStart) {
            unstable = true;
        }
        if (hasAfMode) {
            if (afMode == kZslAfModeOff || (hasLastAfMode && afMode != lastAfMode)) {
                unstable = true;
            }
            lastAfMode = afMode;
            hasLastAfMode = true;
        }
        if (hasAfRegions) {
            auto normalized = normalizeAfRegions(afRegions);
            if (hasLastAfRegions && normalized != lastAfRegions) {
                unstable = true;
            }
            lastAfRegions = std::move(normalized);
            hasLastAfRegions = true;
        }
        if (unstable) {
            markUnstable(t);
        }
    }

    ZslFocusSnapshot snapshot(int64_t nowNs, bool hasRequestAfMode, uint8_t requestAfMode) const {
        int64_t elapsedMs = 0;
        if (initialized && stable && nowNs > stableSinceNs) {
            elapsedMs = (nowNs - stableSinceNs) / 1000000;
        }
        return ZslFocusSnapshot{
                .aeState = lastAeState,
                .afState = lastAfState,
                .lensState = lastLensState,
                .afMode = hasRequestAfMode ? requestAfMode
                                           : (hasLastAfMode ? lastAfMode
                                                            : kZslAfModeContinuousPicture),
                .settledMs = elapsedMs,
        };
    }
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
                                    uint8_t afTrigger, uint8_t lastAeState = kZslAeStateConverged,
                                    uint8_t sensorPixelMode = 0, bool hasInputBuffer = false,
                                    uint8_t lastAfState = kZslAfStatePassiveFocused,
                                    uint8_t lastLensState = kZslLensStateStationary,
                                    uint8_t afMode = kZslAfModeContinuousPicture,
                                    int64_t settledMs = kZslDefaultMinSettleMs,
                                    int64_t minSettleMs = kZslDefaultMinSettleMs) {
    constexpr uint8_t kIntentStillCapture = 2;
    constexpr uint8_t kControlModeAuto = 1;
    constexpr uint8_t kAeModeOn = 1;
    constexpr uint8_t kAeModeOnAutoFlash = 2;
    constexpr uint8_t kFlashOff = 0;
    constexpr uint8_t kPixelModeMaxRes = 1;
    if (hasInputBuffer) return false;
    if (captureIntent != kIntentStillCapture) return false;
    if (controlMode != kControlModeAuto) return false;
    if (afMode == kZslAfModeOff) return false;
    if (aeMode != kAeModeOn && aeMode != kAeModeOnAutoFlash) return false;
    if (lastAeState == kZslAeStateSearching || lastAeState == kZslAeStatePrecapture) {
        return false;
    }
    if (aeMode == kAeModeOnAutoFlash && lastAeState == kZslAeStateFlashRequired) {
        return false;
    }
    if (lastLensState == kZslLensStateMoving) return false;
    if (lastAfState != kZslAfStatePassiveFocused && lastAfState != kZslAfStateFocusedLocked) {
        return false;
    }
    if (settledMs < minSettleMs) return false;
    if (flashMode != kFlashOff) return false;
    if (aePrecaptureTrigger != kZslAePrecaptureIdle || afTrigger != kZslAfTriggerIdle) {
        return false;
    }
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
