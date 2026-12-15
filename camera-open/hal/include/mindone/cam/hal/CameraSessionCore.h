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
#include "mindone/cam/VideoEisPipeline.h"
#include "mindone/cam/gpu/VulkanIspPipeline.h"

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#include <set>
#include <string>
#include <unordered_map>
#include <vector>

namespace mindone::cam::hal {

class HallFlipMonitor;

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
    void forceRelease(const std::string& camera_id);
    void setAbsentCameras(const std::set<std::string>& absent);
    bool isCameraPresent(const std::string& camera_id) const;
    std::string activeOwner() const;

  private:
    mutable std::mutex mu_;
    std::string owner_;
    std::set<std::string> absent_;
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
    void requestFlushAbort();
    void close();

    void setOisDriver(std::shared_ptr<IOisDriver> ois);
    void pushGyroSample(const ImuGyroSample& sample);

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
    std::shared_ptr<gpu::VulkanIspPipeline> vulkanPipeline() const { return vk_isp_; }

  private:
    const SensorMode* selectModeForStreams(const std::vector<StreamConfig>& streams,
                                           bool max_res) const;

    SensorProfile profile_;
    LogicalCameraInfo logical_;
    StaticCameraCharacteristics characteristics_;
    std::shared_ptr<ICaptureBackend> backend_;
    std::shared_ptr<IIspPipeline> isp_;
    std::shared_ptr<gpu::VulkanIspPipeline> vk_isp_;
    std::shared_ptr<IVideoEncoderBridge> video_bridge_;
    std::shared_ptr<IOisDriver> ois_;
    OpenThreeAEngine three_a_;
    VideoEisPipeline eis_;
    ZslRingBuffer zsl_;
    SessionState state_ = SessionState::Closed;
    SensorMode active_mode_;
    std::unordered_map<int32_t, StreamConfig> streams_;
    bool has_video_stream_ = false;
    bool flipped_front_ = false;
    bool torch_active_ = false;
    std::atomic<bool> flush_requested_{false};
    mutable std::mutex mu_;
};

enum class TorchModeState : uint8_t {
    NotAvailable = 0,
    AvailableOff = 1,
    AvailableOn = 2,
};

class CameraProviderCore {
  public:
    using PresenceCallback = std::function<void(const std::string& camera_id, bool present)>;
    using TorchCallback = std::function<void(const std::string& camera_id, TorchModeState state)>;

    explicit CameraProviderCore(SensorRegistry registry = SensorRegistry::createDefault(),
                                std::shared_ptr<ICaptureBackend> backend = nullptr);
    ~CameraProviderCore();

    std::vector<std::string> getCameraIdList() const;
    Status getCharacteristics(const std::string& camera_id,
                              StaticCameraCharacteristics* out_chars) const;
    Status openSession(const std::string& camera_id,
                       std::shared_ptr<CameraSessionCore>* out_session);
    void closeSession(const std::string& camera_id);

    void setOisDriver(std::shared_ptr<IOisDriver> ois);
    std::shared_ptr<IOisDriver> oisDriver() const;
    void setIspPipeline(std::shared_ptr<IIspPipeline> isp);
    std::shared_ptr<IIspPipeline> ispPipeline() const;
    void setPresenceCallback(PresenceCallback cb);
    void setTorchCallback(TorchCallback cb);
    bool attachHallFlipMonitor(const std::string& hall_sysfs_path,
                               const std::string& input_dir);
    bool attachHallFlipMonitorWithFd(int input_fd, const std::string& hall_sysfs_path);
    void detachHallFlipMonitor();
    bool isCameraPresent(const std::string& camera_id) const;
    std::string activeHallCameraId() const;
    Status setTorchMode(const std::string& camera_id, bool enable);
    bool isTorchOn(const std::string& camera_id) const;
    int32_t getTorchStrengthLevel(const std::string& camera_id) const;
    bool isStreamCombinationSupported(const std::string& camera_id,
                                      const std::vector<StreamConfig>& streams) const;

    const SensorRegistry& registry() const { return registry_; }
    FlipSensorArbiter& arbiter() { return arbiter_; }
    const FlipSensorArbiter& arbiter() const { return arbiter_; }

  private:
    void handleCameraLeaving(const std::string& leaving_id);
    void handlePresenceChanged(const std::string& camera_id, bool present);
    void notifyTorchStatus(const std::string& camera_id, TorchModeState state);

    SensorRegistry registry_;
    std::shared_ptr<ICaptureBackend> backend_;
    std::shared_ptr<IOisDriver> ois_;
    std::shared_ptr<IIspPipeline> isp_;
    std::unordered_map<std::string, LogicalCameraInfo> cameras_;
    FlipSensorArbiter arbiter_;
    mutable std::mutex sessions_mu_;
    std::unordered_map<std::string, std::weak_ptr<CameraSessionCore>> active_sessions_;
    PresenceCallback presence_cb_;
    TorchCallback torch_cb_;
    bool torch_enabled_ = false;
    std::string torch_camera_id_;
    std::unique_ptr<HallFlipMonitor> hall_monitor_;
};

}
