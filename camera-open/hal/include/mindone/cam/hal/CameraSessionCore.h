/*
 * SPDX-FileCopyrightText: 2026 The LineageOS Project
 * SPDX-License-Identifier: Apache-2.0
 */

#pragma once

#include "Interfaces.h"
#include "StaticMetadataBuilder.h"
#include "mindone/cam/IspPipeline.h"
#include "mindone/cam/SensorProfile.h"
#include "mindone/cam/ThreeAEngine.h"

#include <cstddef>
#include <cstdint>
#include <deque>
#include <memory>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

namespace mindone::cam::hal {

enum class SessionState : uint8_t {
    Closed = 0,
    Opened = 1,
    Configured = 2,
    Streaming = 3,
    Flushing = 4,
};

class ZslRingBuffer {
  public:
    explicit ZslRingBuffer(size_t capacity = 8);

    void push(CapturedFrame frame);
    const CapturedFrame* latest() const;
    std::vector<CapturedFrame> snapshotBurst(size_t max_frames) const;
    void clear();
    size_t size() const { return ring_.size(); }
    size_t capacity() const { return capacity_; }

  private:
    size_t capacity_;
    std::deque<CapturedFrame> ring_;
};

class FlipSensorArbiter {
  public:
    bool acquire(const std::string& camera_id);
    void release(const std::string& camera_id);
    std::string activeOwner() const;

  private:
    mutable std::mutex mu_;
    std::string owner_;
};

class CameraSessionCore {
  public:
    CameraSessionCore(SensorProfile profile, LogicalCameraInfo logical,
                      std::shared_ptr<ICaptureBackend> backend,
                      std::shared_ptr<IIspPipeline> isp = nullptr,
                      std::shared_ptr<IVideoEncoderBridge> video_bridge = nullptr,
                      size_t zsl_capacity = 8);
    ~CameraSessionCore();

    Status open();
    Status configureStreams(const std::vector<StreamConfig>& streams);
    Status processCaptureRequest(const CaptureRequest& request, CaptureResult* out_result);
    Status flush();
    void close();

    SessionState state() const {
        std::lock_guard<std::mutex> lock(mu_);
        return state_;
    }
    size_t zslBufferedFrames() const {
        std::lock_guard<std::mutex> lock(mu_);
        return zsl_.size();
    }
    const StaticCameraCharacteristics& characteristics() const { return characteristics_; }
    SensorMode activeMode() const {
        std::lock_guard<std::mutex> lock(mu_);
        return active_mode_;
    }

  private:
    const SensorMode* selectModeForStreams(const std::vector<StreamConfig>& streams,
                                           bool max_res) const;

    SensorProfile profile_;
    LogicalCameraInfo logical_;
    StaticCameraCharacteristics characteristics_;
    std::shared_ptr<ICaptureBackend> backend_;
    std::shared_ptr<IIspPipeline> isp_;
    std::shared_ptr<IVideoEncoderBridge> video_bridge_;
    OpenThreeAEngine three_a_;
    ZslRingBuffer zsl_;
    SessionState state_ = SessionState::Closed;
    SensorMode active_mode_;
    std::unordered_map<int32_t, StreamConfig> streams_;
    bool has_video_stream_ = false;
    bool flipped_front_ = false;
    mutable std::mutex mu_;
};

class CameraProviderCore {
  public:
    explicit CameraProviderCore(SensorRegistry registry = SensorRegistry::createDefault(),
                                std::shared_ptr<ICaptureBackend> backend = nullptr);

    std::vector<std::string> getCameraIdList() const;
    Status getCharacteristics(const std::string& camera_id,
                              StaticCameraCharacteristics* out_chars) const;
    Status openSession(const std::string& camera_id, std::shared_ptr<CameraSessionCore>* out_session);
    void closeSession(const std::string& camera_id);

    const SensorRegistry& registry() const { return registry_; }

  private:
    SensorRegistry registry_;
    std::shared_ptr<ICaptureBackend> backend_;
    std::unordered_map<std::string, LogicalCameraInfo> cameras_;
    FlipSensorArbiter arbiter_;
};

}
