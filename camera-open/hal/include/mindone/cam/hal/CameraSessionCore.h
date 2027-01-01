/*
 * SPDX-FileCopyrightText: 2026 The LineageOS Project
 * SPDX-License-Identifier: Apache-2.0
 */

#pragma once

#include "Interfaces.h"
#include "StaticMetadataBuilder.h"
#include "mindone/cam/AiPhotoEngine.h"
#include "mindone/cam/IspPipeline.h"
#include "mindone/cam/LookPreset.h"
#include "mindone/cam/SensorProfile.h"
#include "mindone/cam/ThreeAEngine.h"
#include "mindone/cam/TileWorkerPool.h"
#include "mindone/cam/VideoEisPipeline.h"
#include "mindone/cam/gpu/VulkanIspPipeline.h"

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#include <set>
#include <string>
#include <thread>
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
    explicit ZslRingBuffer(size_t capacity = 3);

    void push(CapturedFrame frame);
    void push(std::shared_ptr<const CapturedFrame> frame);
    const CapturedFrame* latest() const;
    std::shared_ptr<const CapturedFrame> latestShared() const;
    std::vector<CapturedFrame> snapshotBurst(size_t max_frames) const;
    std::vector<std::shared_ptr<const CapturedFrame>> snapshotBurstShared(size_t max_frames) const;
    std::vector<uint64_t> borrowedDmabufKeys(bool exclude_oldest_if_full = false) const;
    void clear();
    size_t size() const { return ring_.size(); }
    size_t capacity() const { return capacity_; }

  private:
    size_t capacity_;
    std::deque<std::shared_ptr<const CapturedFrame>> ring_;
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

struct DeferredStillTask {
    uint32_t frame_number = 0;
    uint64_t sensor_timestamp_ns = 0;
    SensorProfile profile;
    std::shared_ptr<void> borrowed_budget_token;
    std::shared_ptr<const CapturedFrame> trigger_frame;
    std::vector<std::shared_ptr<const CapturedFrame>> burst_holders;
    std::vector<float> burst_scales;
    int32_t ref_frame_index = -1;
    bool want_hdr_burst = false;
    bool want_pmrid = false;
    bool night_scene = false;
    bool portrait_scene = false;
    bool is_still_photo = false;
    bool need_linear = false;
    uint8_t eff_nr_mode = 2;
    float eff_zoom = 1.0f;
    std::array<float, 4> norm_crop = {0.0f, 0.0f, 1.0f, 1.0f};
    int32_t jpeg_orientation = 0;
    uint8_t jpeg_quality = 92;
    LinearIspConfig isp_cfg;
    std::vector<StreamConfig> still_streams;
    std::shared_ptr<IIspPipeline> isp;
    std::shared_ptr<gpu::VulkanIspPipeline> vk_isp;
    std::shared_ptr<AiPhotoEngine> ai_engine;
    std::shared_ptr<std::atomic<bool>> flush_flag;
};

class CameraSessionCore {
  public:
    CameraSessionCore(SensorProfile profile, LogicalCameraInfo logical,
                      std::shared_ptr<ICaptureBackend> backend,
                      std::shared_ptr<IIspPipeline> isp = nullptr,
                      std::shared_ptr<IVideoEncoderBridge> video_bridge = nullptr,
                      size_t zsl_capacity = 3);
    ~CameraSessionCore();

    Status open();
    Status configureStreams(const std::vector<StreamConfig>& streams);
    void setAsyncStillDrainSafe(bool safe);
    bool requestNeedsMaxResModeSwitch(const CaptureRequest& request) const;
    Status processCaptureRequest(const CaptureRequest& request, CaptureResult* out_result);
    Status processCaptureRequestSplit(const CaptureRequest& request,
                                      CaptureResult* out_immediate_result,
                                      std::unique_ptr<DeferredStillTask>* out_deferred_still);
    static Status executeDeferredStillTask(const DeferredStillTask& task,
                                           std::vector<OutputFrame>* out_frames);
    Status flush();
    void requestFlushAbort();
    void close();
    void closeWarm();

    void setOisDriver(std::shared_ptr<IOisDriver> ois);
    void setImuGyroDriver(std::shared_ptr<IImuGyroDriver> imu);
    void pushGyroSample(const ImuGyroSample& sample);
    void setAiEngine(std::shared_ptr<AiPhotoEngine> ai);
    void setAiEngineIfUnset(std::shared_ptr<AiPhotoEngine> ai);
    void setWarmThreeASeed(const WarmThreeASeed& seed);
    WarmThreeASeed warmThreeASeed() const;
    void setDefaultLookPreset(const LookPreset& look);
    void clearDefaultLookPreset();
    Status loadDefaultLookPresetFromDir(const std::string& looks_dir,
                                        const std::string& look_name = "");
    bool hasDefaultLookPreset() const {
        std::lock_guard<std::mutex> lock(mu_);
        return has_default_look_;
    }
    void setEepromLoaded(bool loaded) {
        std::lock_guard<std::mutex> lock(mu_);
        eeprom_loaded_ = loaded;
    }
    void setAdvertisedLscMapSize(uint32_t width, uint32_t height) {
        std::lock_guard<std::mutex> lock(mu_);
        if (width >= 2U && height >= 2U) {
            characteristics_.lsc_map_width = width;
            characteristics_.lsc_map_height = height;
        }
    }
    bool eepromLoaded() const {
        std::lock_guard<std::mutex> lock(mu_);
        return eeprom_loaded_;
    }
    SensorProfile profileSnapshot() const {
        std::lock_guard<std::mutex> lock(mu_);
        return profile_;
    }
    void setPreferNv12Preview(bool enable) {
        std::lock_guard<std::mutex> lock(mu_);
        prefer_nv12_preview_ = enable;
    }
    std::shared_ptr<AiPhotoEngine> aiEngine() const {
        std::lock_guard<std::mutex> lock(mu_);
        return ai_engine_;
    }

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
    void invalidateImportedDmabuf(uint64_t key) {
        if (vk_isp_) {
            vk_isp_->invalidateImportedDmabuf(key);
        }
    }
    void clearImportedDmabufs() {
        if (vk_isp_) {
            vk_isp_->clearImportedDmabufs();
        }
    }

  private:
    const SensorMode* selectModeForStreams(const std::vector<StreamConfig>& streams,
                                           bool max_res) const;
    Status processCaptureRequestInternal(const CaptureRequest& request, CaptureResult* out_result,
                                         std::unique_ptr<DeferredStillTask>* out_deferred_still);
    void startImuPollingLocked(uint32_t target_hz = 200U);
    void stopImuPollingLocked();
    void startOisPollingLocked();
    void stopOisPollingLocked();
    void resetEisStateLocked();
    void ensureAiEngineLocked();
    void updateAeSeedFromVideoLocked();
    void waitForDeferredBorrowedRelease();
    void stopC5Worker();
    void c5WorkerLoop();

    std::shared_ptr<CapturedFrame> acquireFrame();

    struct FramePoolState {
        std::mutex mu;
        std::vector<std::unique_ptr<CapturedFrame>> free_list;
        size_t max_pooled = 6;
        void clear() {
            std::lock_guard<std::mutex> lock(mu);
            free_list.clear();
        }
    };

    struct DeferredBorrowedState {
        std::mutex mu;
        std::condition_variable empty_cv;
        std::unordered_map<uint64_t, uint32_t> counts;
    };

    SensorProfile profile_;
    LogicalCameraInfo logical_;
    StaticCameraCharacteristics characteristics_;
    std::shared_ptr<ICaptureBackend> backend_;
    std::shared_ptr<IIspPipeline> isp_;
    std::shared_ptr<gpu::VulkanIspPipeline> vk_isp_;
    std::shared_ptr<IVideoEncoderBridge> video_bridge_;
    std::shared_ptr<IOisDriver> ois_;
    std::shared_ptr<IImuGyroDriver> imu_;
    std::shared_ptr<AiPhotoEngine> ai_engine_;
    float smooth_ae_gain_ = 0.0f;
    OpenThreeAEngine three_a_;
    VideoEisPipeline eis_;
    ZslRingBuffer zsl_;
    SessionState state_ = SessionState::Closed;
    SensorMode active_mode_;
    SensorMode default_mode_;
    uint64_t last_applied_exp_ns_ = 10000000ULL;
    float last_applied_gain_ = 1.0f;
    uint16_t last_applied_vcm_code_ = 240U;
    std::unordered_map<int32_t, StreamConfig> streams_;
    bool has_video_stream_ = false;
    bool imu_polling_owned_ = false;
    uint32_t imu_polling_hz_ = 0U;
    bool ois_polling_owned_ = false;
    bool eis_active_ = false;
    bool flipped_front_ = false;
    bool torch_active_ = false;
    bool prefer_nv12_preview_ = false;
    bool eeprom_loaded_ = false;
    uint64_t upload_token_counter_ = 0ULL;
    StatsGrid cached_video_stats_;
    StatsGrid gpu_prev_stats_;
    uint64_t gpu_prev_exp_ns_ = 10000000ULL;
    float gpu_prev_gain_ = 1.0f;
    bool gpu_prev_stats_valid_ = false;
    bool gpu_prev_stats_has_sharpness_ = false;
    bool last_3a_converged_ = false;
    AeState last_ae_state_ = AeState::Inactive;
    AfState last_af_state_ = AfState::Inactive;
    uint32_t pdaf_skip_ctr_ = 0U;
    PdafResult last_pdaf_res_{};
    uint32_t gpu_3a_dispatch_ctr_ = 0U;
    uint32_t flicker_frame_ctr_ = 0U;
    float smooth_video_backlit_k_ = 0.0f;
    std::vector<float> backlit_luma_scratch_;
    bool has_3a_state_ = false;
    std::array<float, 3> last_wb_gains_ = {1.96f, 1.0f, 1.56f};
    float last_estimated_cct_ = 5200.0f;
    uint32_t last_active_antiflicker_hz_ = 50U;
    WarmThreeASeed warm_seed_;
    bool pending_warm_exposure_apply_ = false;
    bool default_look_loaded_ = false;
    bool has_default_look_ = false;
    LookPreset default_look_;
    uint32_t video_stats_skip_ctr_ = 0U;
    uint64_t c5_last_seq_ = 0;
    uint64_t c5_last_dispatch_seq_ = 0;
    bool c5_has_cached_ = false;
    bool c5_dispatched_once_ = false;
    std::array<float, 3> c5_cached_wb_ = {1.96f, 1.0f, 1.56f};
    float c5_cached_cct_ = 5200.0f;
    bool c5_smooth_init_ = false;
    float c5_smooth_log_rg_ = 0.67f;
    float c5_smooth_log_bg_ = 0.44f;
    float c5_smooth_cct_ = 5200.0f;
    std::mutex c5_worker_mu_;
    std::condition_variable c5_worker_cv_;
    std::thread c5_worker_thread_;
    bool c5_worker_stop_ = false;
    bool c5_worker_pending_ = false;
    bool c5_worker_busy_ = false;
    RawImage c5_job_raw_;
    SensorProfile c5_job_profile_;
    std::shared_ptr<AiPhotoEngine> c5_job_ai_;
    uint64_t c5_job_seq_ = 0ULL;
    bool c5_result_ready_ = false;
    std::array<float, 3> c5_result_wb_ = {1.96f, 1.0f, 1.56f};
    float c5_result_cct_ = 5200.0f;
    uint64_t c5_result_seq_ = 0ULL;
    std::shared_ptr<std::atomic<bool>> flush_flag_ = std::make_shared<std::atomic<bool>>(false);
    std::shared_ptr<FramePoolState> frame_pool_ = std::make_shared<FramePoolState>();
    std::shared_ptr<DeferredBorrowedState> deferred_borrowed_ =
        std::make_shared<DeferredBorrowedState>();
    bool async_still_drain_safe_ = false;
    std::atomic<bool> has_external_imu_{false};
    mutable std::mutex eis_mu_;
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
    uint64_t characteristicsVersion() const {
        return chars_version_.load(std::memory_order_acquire);
    }
    Status openSession(const std::string& camera_id,
                       std::shared_ptr<CameraSessionCore>* out_session);
    void closeSession(const std::string& camera_id);

    void setOisDriver(std::shared_ptr<IOisDriver> ois);
    std::shared_ptr<IOisDriver> oisDriver() const;
    void setImuGyroDriver(std::shared_ptr<IImuGyroDriver> imu);
    std::shared_ptr<IImuGyroDriver> imuGyroDriver() const;
    void setIspPipeline(std::shared_ptr<IIspPipeline> isp);
    void setAiEngine(std::shared_ptr<AiPhotoEngine> ai);
    std::shared_ptr<AiPhotoEngine> aiEngine() const;
    void prewarmAiEngine();
    void setDefaultLookPreset(const LookPreset& look);
    void clearDefaultLookPreset();
    Status loadDefaultLookPresetFromDir(const std::string& looks_dir,
                                        const std::string& look_name = "");
    std::shared_ptr<IIspPipeline> ispPipeline() const;
    void setPresenceCallback(PresenceCallback cb);
    void setTorchCallback(TorchCallback cb);
    bool attachHallFlipMonitor(const std::string& hall_sysfs_path);
    bool attachHallFlipMonitorWithFd(int notify_fd, const std::string& hall_sysfs_path);
    void detachHallFlipMonitor();
    void setWarmStandbyMs(uint32_t ms);
    void flushWarmStandby();
    bool isWarmStandby() const;
    void prewarmEeprom();
    void prewarmDefaultLook();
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
    void armWarmStandbyLocked();
    void cancelWarmStandby();
    void flushWarmStandbyLocked();
    void standbyLoop();

    SensorRegistry registry_;
    std::shared_ptr<ICaptureBackend> backend_;
    std::shared_ptr<IOisDriver> ois_;
    std::shared_ptr<IImuGyroDriver> imu_;
    std::shared_ptr<IIspPipeline> isp_;
    std::shared_ptr<AiPhotoEngine> ai_engine_;
    std::atomic<bool> ai_prewarm_started_{false};
    std::atomic<bool> look_prewarm_started_{false};
    std::thread look_prewarm_thread_;
    std::atomic<uint64_t> chars_version_{1ULL};
    bool default_look_loaded_ = false;
    bool default_look_explicit_ = false;
    bool has_default_look_ = false;
    std::string default_look_name_;
    LookPreset default_look_;
    WarmThreeASeed warm_3a_seed_;
    std::chrono::steady_clock::time_point warm_3a_seed_time_{};
    std::unordered_map<std::string, SensorProfile> cached_eeprom_profiles_;
    std::unordered_map<std::string, LogicalCameraInfo> cameras_;
    FlipSensorArbiter arbiter_;
    mutable std::mutex lifecycle_mu_;
    mutable std::mutex sessions_mu_;
    std::unordered_map<std::string, std::weak_ptr<CameraSessionCore>> active_sessions_;
    PresenceCallback presence_cb_;
    TorchCallback torch_cb_;
    bool torch_enabled_ = false;
    std::string torch_camera_id_;
    std::shared_ptr<HallFlipMonitor> hall_monitor_;
    mutable std::mutex standby_mu_;
    std::condition_variable standby_cv_;
    uint32_t warm_standby_ms_ = 5000U;
    bool standby_active_ = false;
    bool standby_stop_ = false;
    std::chrono::steady_clock::time_point standby_deadline_{};
    std::thread standby_worker_;
};

}
