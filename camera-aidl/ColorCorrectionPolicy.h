/*
 * SPDX-FileCopyrightText: 2026 The LineageOS Project
 * SPDX-License-Identifier: Apache-2.0
 */

#pragma once

#include <cstdint>

namespace mindone::camera {

constexpr uint8_t kColorCorrectionModeTransformMatrix = 0;
constexpr uint8_t kColorCorrectionModeFast = 1;
constexpr uint8_t kColorCorrectionModeHighQuality = 2;
constexpr uint8_t kColorCorrectionModeCct = 3;

struct ColorCorrectionTracker {
    bool modeKnown = false;
    uint8_t mode = kColorCorrectionModeTransformMatrix;
    bool sawTransformMatrix = false;
};

struct ColorCorrectionAction {
    bool dropTransform = false;
    bool dropGains = false;

    bool any() const { return dropTransform || dropGains; }
};

inline bool colorCorrectionModeUsesRequestTransform(uint8_t mode) {
    return mode == kColorCorrectionModeTransformMatrix;
}

inline ColorCorrectionAction colorCorrectionRequestAction(ColorCorrectionTracker* tracker,
                                                          bool hasMode, uint8_t requestedMode,
                                                          bool hasTransform, bool hasGains) {
    if (hasMode) {
        tracker->modeKnown = true;
        tracker->mode = requestedMode;
        if (colorCorrectionModeUsesRequestTransform(requestedMode)) {
            tracker->sawTransformMatrix = true;
        }
    }
    ColorCorrectionAction action;
    if (!tracker->modeKnown || colorCorrectionModeUsesRequestTransform(tracker->mode)) {
        return action;
    }
    action.dropTransform = hasTransform && tracker->sawTransformMatrix;
    action.dropGains = hasGains && tracker->sawTransformMatrix;
    return action;
}

}
