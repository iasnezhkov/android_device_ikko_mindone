/*
 * SPDX-FileCopyrightText: 2026 The LineageOS Project
 * SPDX-License-Identifier: Apache-2.0
 */

#define LOG_TAG "mindone.camera.aidl"

#include "StreamConvert.h"
#include "CameraPolicy.h"
#include <aidl/android/hardware/camera/common/Status.h>
#include <log/log.h>
#include <algorithm>
namespace mindone::camera {
ndk::ScopedAStatus convertStreams(const ad::StreamConfiguration& source,
                                 hd::V3_7::StreamConfiguration* target) {
    *target = {};
    target->operationMode = static_cast<hd::V3_2::StreamConfigurationMode>(source.operationMode);
    target->sessionParams = source.sessionParams.metadata;
    target->streamConfigCounter = static_cast<uint32_t>(source.streamConfigCounter);
    target->multiResolutionInputImage = source.multiResolutionInputImage;
    target->streams.resize(source.streams.size());
    for (size_t i = 0; i < source.streams.size(); ++i) {
        const auto& s = source.streams[i];
        const int64_t dynamicRange = static_cast<int64_t>(s.dynamicRangeProfile);
        const int64_t useCase = static_cast<int64_t>(s.useCase);
        if (s.width <= 0 || s.height <= 0 || s.bufferSize < 0 || s.groupId < -1 ||
            dynamicRange != 1 || !validStreamUseCase(useCase)) {
            ALOGW("Rejecting stream %d (%dx%d fmt %d buf %d grp %d dr %lld useCase %lld)",
                  s.id, s.width, s.height, static_cast<int32_t>(s.format), s.bufferSize,
                  s.groupId, static_cast<long long>(dynamicRange), static_cast<long long>(useCase));
            return ndk::ScopedAStatus::fromServiceSpecificError(static_cast<int32_t>(
                    ::aidl::android::hardware::camera::common::Status::ILLEGAL_ARGUMENT));
        }
        auto& t = target->streams[i];
        t.v3_4 = {{s.id, static_cast<hd::V3_2::StreamType>(s.streamType),
                   static_cast<uint32_t>(s.width), static_cast<uint32_t>(s.height),
                   static_cast<::android::hardware::graphics::common::V1_0::PixelFormat>(s.format),
                   static_cast<uint32_t>(static_cast<uint64_t>(s.usage) & 0xffffffffu),
                   static_cast<int32_t>(s.dataSpace),
                   static_cast<hd::V3_2::StreamRotation>(s.rotation)},
                  s.physicalCameraId, static_cast<uint32_t>(s.bufferSize)};
        t.groupId = s.groupId;
        t.sensorPixelModesUsed.resize(s.sensorPixelModesUsed.size());
        for (size_t j = 0; j < s.sensorPixelModesUsed.size(); ++j) {
            t.sensorPixelModesUsed[j] = static_cast<::android::hardware::camera::metadata::V3_6::
                    CameraMetadataEnumAndroidSensorPixelMode>(
                    s.sensorPixelModesUsed[j]);
        }
    }
    return ndk::ScopedAStatus::ok();
}
ndk::ScopedAStatus convertStreams(const ad::StreamConfiguration& source,
                                 hd::V3_4::StreamConfiguration* target,
                                 bool maximumResolution) {
    hd::V3_7::StreamConfiguration full;
    auto result = convertStreams(source, &full);
    if (!result.isOk()) return result;
    if (full.multiResolutionInputImage) {
        ALOGW("Rejecting multi-resolution input configuration on HIDL 3.4 backend");
        return ndk::ScopedAStatus::fromServiceSpecificError(static_cast<int32_t>(
                ::aidl::android::hardware::camera::common::Status::ILLEGAL_ARGUMENT));
    }
    target->operationMode = full.operationMode;
    target->sessionParams = full.sessionParams;
    target->streams.resize(full.streams.size());
    for (size_t i = 0; i < full.streams.size(); ++i) {
        const auto& s = full.streams[i];
        using PixelMode = ::android::hardware::camera::metadata::V3_6::
                CameraMetadataEnumAndroidSensorPixelMode;
        const bool knownModes = std::all_of(s.sensorPixelModesUsed.begin(),
                s.sensorPixelModesUsed.end(), [&](auto mode) {
                    return mode == PixelMode::ANDROID_SENSOR_PIXEL_MODE_DEFAULT ||
                            (maximumResolution &&
                             mode == PixelMode::ANDROID_SENSOR_PIXEL_MODE_MAXIMUM_RESOLUTION);
                });
        if (s.groupId > 0 || !knownModes) {
            ALOGW("Rejecting stream %d (%ux%u grp %d knownModes %d maxRes %d)",
                  s.v3_4.v3_2.id, s.v3_4.v3_2.width, s.v3_4.v3_2.height, s.groupId,
                  knownModes ? 1 : 0, maximumResolution ? 1 : 0);
            return ndk::ScopedAStatus::fromServiceSpecificError(static_cast<int32_t>(
                    ::aidl::android::hardware::camera::common::Status::ILLEGAL_ARGUMENT));
        }
        target->streams[i] = s.v3_4;
    }
    return result;
}
}
