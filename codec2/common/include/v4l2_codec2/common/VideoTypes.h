// Copyright 2020 The Chromium Authors. All rights reserved.
// SPDX-License-Identifier: BSD-3-Clause

#ifndef ANDROID_V4L2_CODEC2_COMPONENTS_VIDEO_TYPES_H
#define ANDROID_V4L2_CODEC2_COMPONENTS_VIDEO_TYPES_H

#include <cstdint>
#include <initializer_list>
#include <optional>
#include <string>

#include <C2Config.h>

namespace android {

enum class VideoCodec {
    H264,
    VP8,
    VP9,
    HEVC,
    AV1,
    MPEG4,
    H263,
};

constexpr std::initializer_list<VideoCodec> kAllCodecs = {
        VideoCodec::H264, VideoCodec::VP8,  VideoCodec::VP9,   VideoCodec::HEVC,
        VideoCodec::AV1,  VideoCodec::MPEG4, VideoCodec::H263};

const char* VideoCodecToString(VideoCodec codec);
const char* profileToString(C2Config::profile_t profile);

enum class HalPixelFormat : int32_t {
    UNKNOWN = 0x0,
    IMPLEMENTATION_DEFINED = 0x22,
    YCBCR_420_888 = 0x23,
    YCBCR_P010 = 0x36,
    YV12 = 0x32315659,
    NV12 = 0x3231564e,
};

enum class HalBufferUsage : uint64_t {
    VIDEO_ENCODER = 1ULL << 16,
    VIDEO_DECODER = 1ULL << 22,
};

const char* HalPixelFormatToString(HalPixelFormat format);

}

#endif
