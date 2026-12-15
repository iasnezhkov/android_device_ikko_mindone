/*
 * SPDX-FileCopyrightText: 2026 The LineageOS Project
 * SPDX-License-Identifier: Apache-2.0
 */

#pragma once

#include "Interfaces.h"

#include <cstdint>
#include <memory>
#include <string>

namespace mindone::cam::hal {

struct V4l2DevicePaths {
    std::string media_dev = "/dev/media0";
    std::string raw_video_dev = "/dev/video0";
    std::string pdaf_meta_dev = "/dev/video1";
    std::string raw_full_dev = "/dev/video2";
    std::string sensor_subdev = "/dev/v4l-subdev0";
    std::string vcm_subdev = "/dev/v4l-subdev1";
};

struct V4l2NegotiatedFormat {
    uint32_t width = 0;
    uint32_t height = 0;
    uint32_t bytes_per_line = 0;
    uint32_t image_size = 0;
    uint32_t fourcc = 0;
    bool uses_cam_a_bypass = false;
    bool pdaf_enabled = false;
};

class IV4l2Transport {
  public:
    virtual ~IV4l2Transport() = default;
    virtual Status openDevices(const V4l2DevicePaths& paths) = 0;
    virtual Status negotiateFormat(const SensorMode& mode, V4l2NegotiatedFormat* out_fmt) = 0;
    virtual Status setStreaming(bool enable) = 0;
    virtual Status pullFrame(const SensorProfile& profile, const SensorMode& mode,
                             uint64_t seq, CapturedFrame* out_frame) = 0;
    virtual void closeDevices() = 0;
};

class V4l2CaptureBackend : public ICaptureBackend {
  public:
    explicit V4l2CaptureBackend(V4l2DevicePaths paths = {},
                                std::shared_ptr<IV4l2Transport> transport = nullptr);
    ~V4l2CaptureBackend() override;

    Status open(const SensorProfile& profile) override;
    Status configureMode(const SensorMode& mode) override;
    Status startStreaming() override;
    Status stopStreaming() override;
    Status dequeueFrame(CapturedFrame* out_frame) override;
    void close() override;
    bool isStreaming() const override { return streaming_; }

    const V4l2NegotiatedFormat& negotiatedFormat() const { return negotiated_; }
    static V4l2NegotiatedFormat computeFormatForMode(const SensorMode& mode);

  private:
    V4l2DevicePaths paths_;
    std::shared_ptr<IV4l2Transport> transport_;
    SensorProfile profile_;
    SensorMode active_mode_;
    V4l2NegotiatedFormat negotiated_;
    bool opened_ = false;
    bool configured_ = false;
    bool streaming_ = false;
    uint64_t seq_ = 0;
};

}
