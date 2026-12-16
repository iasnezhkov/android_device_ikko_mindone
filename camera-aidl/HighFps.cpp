/*
 * SPDX-FileCopyrightText: 2026 The LineageOS Project
 * SPDX-License-Identifier: Apache-2.0
 */

#define LOG_TAG "mindone.camera.aidl"

#include "HighFps.h"
#include "MetadataEdit.h"

#include <android-base/properties.h>
#include <log/log.h>
#include <system/graphics.h>

namespace mindone::camera {
namespace {

namespace ad = ::aidl::android::hardware::camera::device;

constexpr char kSwitch[] = "persist.vendor.camera.hfps60";
constexpr int64_t kMaxWidth = 2048;
constexpr int64_t kMaxHeight = 1152;
constexpr uint32_t kHfpsModeTag = 0x80080002;

}

bool highFpsEnabled() {
    static const bool enabled = ::android::base::GetBoolProperty(kSwitch, false);
    return enabled;
}

bool highFpsOutput(int64_t format, int64_t width, int64_t height) {
    return (format == HAL_PIXEL_FORMAT_IMPLEMENTATION_DEFINED ||
            format == HAL_PIXEL_FORMAT_YCBCR_420_888) &&
           width > 0 && height > 0 && width <= kMaxWidth && height <= kMaxHeight;
}

bool highFpsStreams(const ad::StreamConfiguration& config) {
    if (config.operationMode != ad::StreamConfigurationMode::NORMAL_MODE ||
        config.streams.empty()) {
        return false;
    }
    bool hasVideoOutput = false;
    for (const auto& stream : config.streams) {
        if (stream.streamType != ad::StreamType::OUTPUT) return false;
        const auto format = static_cast<int64_t>(stream.format);
        if (format == HAL_PIXEL_FORMAT_BLOB) continue;
        if (!highFpsOutput(format, stream.width, stream.height)) return false;
        hasVideoOutput = true;
    }
    return hasVideoOutput;
}

bool highFpsRequested(const std::vector<uint8_t>& sessionParams) {
    const auto fps = peek<int32_t>(sessionParams, ANDROID_CONTROL_AE_TARGET_FPS_RANGE);
    return fps.size() == 2 && fps[1] > kNormalMaxFps;
}

bool highFpsModeActive(const std::vector<uint8_t>& sessionParams) {
    const auto mode = peek<int32_t>(sessionParams, kHfpsModeTag);
    return !mode.empty() && mode[0] == kHfpsMode60;
}

bool requestHighFps(std::vector<uint8_t>* sessionParams) {
    if (!sessionParams->empty() && !peek<int32_t>(*sessionParams, kHfpsModeTag).empty()) {
        ALOGI("hfpsMode is set by the client, kept");
        return false;
    }
    if (!editMetadata(sessionParams, 1, 8, [&](camera_metadata_t* edit) {
            return store(edit, kHfpsModeTag, &kHfpsMode60, 1);
        })) {
        ALOGE("Cannot add hfpsMode to the session parameters, the session stays at 30 fps");
        return false;
    }
    ALOGI("Session asks for more than %d fps on outputs within %lldx%lld: hfpsMode=%d",
          kNormalMaxFps, static_cast<long long>(kMaxWidth), static_cast<long long>(kMaxHeight),
          kHfpsMode60);
    return true;
}

bool clampHighFpsRange(std::vector<uint8_t>* metadata, bool hfpsActive) {
    if (hfpsActive || metadata == nullptr || metadata->empty()) {
        return false;
    }
    const auto fps = peek<int32_t>(*metadata, ANDROID_CONTROL_AE_TARGET_FPS_RANGE);
    if (fps.size() != 2) {
        return false;
    }
    FpsRange clamped{};
    if (!clampAeTargetFpsRange(false, fps[0], fps[1], &clamped)) {
        return false;
    }
    const int32_t range[2] = {clamped.low, clamped.high};
    if (!editMetadata(metadata, 0, 0, [&](camera_metadata_t* edit) {
            return store(edit, ANDROID_CONTROL_AE_TARGET_FPS_RANGE, range, 2);
        })) {
        ALOGW("Cannot clamp AE target FPS range [%d, %d] outside HFPS session", fps[0], fps[1]);
        return false;
    }
    return true;
}

}
