// Copyright 2020 The Chromium Authors. All rights reserved.
// SPDX-License-Identifier: BSD-3-Clause

#ifndef ANDROID_V4L2_CODEC2_COMPONENTS_VIDEO_DECODER_H
#define ANDROID_V4L2_CODEC2_COMPONENTS_VIDEO_DECODER_H

#include <stdint.h>
#include <memory>

#include <base/callback.h>

#include <v4l2_codec2/common/MtkColorDesc.h>
#include <v4l2_codec2/common/VideoTypes.h>
#include <v4l2_codec2/components/BitstreamBuffer.h>
#include <v4l2_codec2/components/VideoFrame.h>
#include <v4l2_codec2/components/VideoFramePool.h>

namespace android {

class VideoDecoder {
public:
    enum class DecodeStatus {
        kOk = 0,
        kAborted,
        kError,
    };
    static const char* DecodeStatusToString(DecodeStatus status);

    using GetPoolCB = ::base::RepeatingCallback<std::unique_ptr<VideoFramePool>(
            const ui::Size& size, HalPixelFormat pixelFormat, size_t numOutputBuffers)>;
    using DecodeCB = ::base::OnceCallback<void(DecodeStatus)>;
    using OutputCB = ::base::RepeatingCallback<void(std::unique_ptr<VideoFrame>)>;
    using ColorDescCB = ::base::RepeatingCallback<void(const MtkColorDesc&)>;
    using ErrorCB = ::base::RepeatingCallback<void()>;

    virtual ~VideoDecoder();

    virtual void decode(std::unique_ptr<ConstBitstreamBuffer> buffer, DecodeCB decodeCb) = 0;
    virtual void drain(DecodeCB drainCb) = 0;
    virtual void flush() = 0;
    virtual void setOperatingRate(float) {}
    virtual void setRealTimePriority(int32_t) {}
};

}

#endif
