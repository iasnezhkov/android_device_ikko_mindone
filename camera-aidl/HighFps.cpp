/*
 * SPDX-FileCopyrightText: 2026 The LineageOS Project
 * SPDX-License-Identifier: Apache-2.0
 */

#define LOG_TAG "mindone.camera.aidl"

#include "HighFps.h"
#include "MetadataEdit.h"

#include <android-base/properties.h>
#include <log/log.h>

namespace mindone::camera {
namespace {

namespace ad = ::aidl::android::hardware::camera::device;

constexpr char kSwitch[] = "persist.vendor.camera.hfps60";
constexpr uint32_t kHfpsModeTag = 0x80080002;

}

bool highFpsEnabled() {
    static const bool enabled = ::android::base::GetBoolProperty(kSwitch, false);
    return enabled;
}

bool highFpsOutput(int64_t format, int64_t width, int64_t height) {
    return highFpsOutputEligible(format, width, height);
}

bool highFpsStreams(const ad::StreamConfiguration& config) {
    std::vector<HighFpsStreamSummary> summary;
    summary.reserve(config.streams.size());
    for (const auto& stream : config.streams) {
        summary.push_back(HighFpsStreamSummary{
                .isOutput = stream.streamType == ad::StreamType::OUTPUT,
                .format = static_cast<int64_t>(stream.format),
                .width = stream.width,
                .height = stream.height,
                .usage = static_cast<int64_t>(stream.usage),
                .useCase = static_cast<int64_t>(stream.useCase),
        });
    }
    return highFpsStreamsEligible(
            config.operationMode == ad::StreamConfigurationMode::NORMAL_MODE, summary);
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
          kNormalMaxFps, static_cast<long long>(kHighFpsMaxWidth),
          static_cast<long long>(kHighFpsMaxHeight), kHfpsMode60);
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
