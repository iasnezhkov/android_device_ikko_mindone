/*
 * SPDX-FileCopyrightText: 2026 The LineageOS Project
 * SPDX-License-Identifier: Apache-2.0
 */

#pragma once

#include "CameraSessionCore.h"

#include <array>
#include <atomic>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

#if defined(MINDONE_ANDROID_SOONG_BUILD)
#include <aidl/android/hardware/camera/provider/BnCameraProvider.h>
#endif

namespace mindone::cam::hal {

enum class RequestTemplateKind : uint8_t {
    Preview = 1,
    StillCapture = 2,
    VideoRecord = 3,
    VideoSnapshot = 4,
    ZeroShutterLag = 5,
    Manual = 6,
};

enum class SessionParamKey : uint8_t {
    AeTargetFpsRange = 0,
    VideoStabilizationMode = 1,
};

struct ProviderDeviceCost {
    int32_t resource_cost = 100;
    std::vector<std::string> conflicting_devices;
};

enum class AsyncNotifyKind : uint8_t {
    Shutter = 0,
    ErrorRequest = 1,
    ErrorBuffer = 2,
};

struct AsyncBufferInput {
    int32_t stream_id = -1;
    int64_t buffer_id = 0;
    int acquire_fence_fd = -1;
};

struct AsyncBufferResult {
    int32_t stream_id = -1;
    int64_t buffer_id = 0;
    bool ok = false;
    int release_fence_fd = -1;
};

struct AsyncCaptureJob {
    CaptureRequest request;
    std::vector<AsyncBufferInput> buffers;
};

struct AsyncNotifyEvent {
    AsyncNotifyKind kind = AsyncNotifyKind::Shutter;
    uint32_t frame_number = 0;
    uint64_t timestamp_ns = 0;
    int32_t error_stream_id = -1;
};

struct AsyncCaptureResultEvent {
    uint32_t frame_number = 0;
    int32_t input_stream_id = -1;
    int64_t input_buffer_id = 0;
    uint32_t partial_result = 0;
    CaptureResult core_result;
    std::vector<AsyncBufferResult> buffers;
};

class AsyncCaptureSession {
  public:
    using FenceWaitFn = std::function<int(int fd, int timeout_ms)>;
    using NotifyFn = std::function<void(const AsyncNotifyEvent&)>;
    using ResultFn = std::function<void(AsyncCaptureResultEvent)>;

    AsyncCaptureSession(std::shared_ptr<CameraSessionCore> session, NotifyFn on_notify,
                        ResultFn on_result, FenceWaitFn fence_wait = nullptr);
    ~AsyncCaptureSession();

    AsyncCaptureSession(const AsyncCaptureSession&) = delete;
    AsyncCaptureSession& operator=(const AsyncCaptureSession&) = delete;

    Status submitRequest(AsyncCaptureJob job);
    Status flush();
    void close();
    size_t pendingCount() const;
    bool isClosed() const { return closed_.load(std::memory_order_acquire); }

  private:
    struct QueuedStillJob {
        uint32_t frame_number = 0;
        std::unique_ptr<DeferredStillTask> task;
        std::vector<AsyncBufferInput> buffers;
    };

    static constexpr size_t kMaxPendingStillJobs = 4U;

    void workerLoop();
    void stillWorkerLoop();
    void waitForStillDrain();
    void deliverRequestError(AsyncCaptureJob& job);
    void deliverStillBufferErrors(QueuedStillJob& job);

    std::shared_ptr<CameraSessionCore> session_;
    NotifyFn on_notify_;
    ResultFn on_result_;
    FenceWaitFn fence_wait_;
    mutable std::mutex cb_mu_;
    mutable std::mutex queue_mu_;
    std::condition_variable queue_cv_;
    std::condition_variable idle_cv_;
    std::deque<AsyncCaptureJob> pending_;
    bool worker_busy_ = false;
    bool stop_worker_ = false;
    mutable std::mutex still_mu_;
    std::condition_variable still_cv_;
    std::condition_variable still_idle_cv_;
    std::deque<QueuedStillJob> pending_still_;
    bool still_busy_ = false;
    bool stop_still_worker_ = false;
    std::atomic<bool> flushing_{false};
    std::atomic<bool> closed_{false};
    std::thread worker_;
    std::thread still_worker_;
};

class OpenCameraProviderService {
  public:
    static constexpr int32_t kAidlDataspaceJpegR = 0x1005;
    static constexpr uint8_t kSensorPixelModeDefault = 0;
    static constexpr uint8_t kSensorPixelModeMaxResolution = 1;
    static constexpr size_t kCameraJpegBlobTrailerSize = 8U;
    static constexpr int32_t kAeCompensationMin = -12;
    static constexpr int32_t kAeCompensationMax = 12;
    static constexpr int32_t kAeCompensationStepNum = 1;
    static constexpr int32_t kAeCompensationStepDen = 3;

    using StatusCallback = std::function<void(const std::string& aidl_name, bool present)>;
    using TorchStatusCallback =
        std::function<void(const std::string& aidl_name, TorchModeState state)>;

    explicit OpenCameraProviderService(std::shared_ptr<CameraProviderCore> core);
    ~OpenCameraProviderService();

    OpenCameraProviderService(const OpenCameraProviderService&) = delete;
    OpenCameraProviderService& operator=(const OpenCameraProviderService&) = delete;

    static std::vector<SessionParamKey> availableSessionParamKeys();
    static std::string toAidlDeviceName(const std::string& camera_id);
    static std::string fromAidlDeviceName(const std::string& aidl_name);
    static StreamFormat classifyStreamFormat(uint32_t hal_pixel_format, int32_t dataspace);
    static bool isMaxResolutionStream(uint32_t width, uint32_t height,
                                      uint32_t default_pixel_array_width,
                                      uint32_t default_pixel_array_height,
                                      const std::vector<uint8_t>& sensor_pixel_modes_used);
    static bool computeBlobTrailerLayout(size_t jpeg_size, size_t stream_buffer_size,
                                         size_t jpeg_max_size, size_t mapped_capacity_bytes,
                                         size_t* out_trailer_offset);
    static int32_t clampAeCompensation(int32_t steps);
    static float aeCompensationStepsToEv(int32_t steps);
    static bool normalizeAfRegion(const std::array<int32_t, 5>& region,
                                  bool request_max_resolution, uint32_t active_w, uint32_t active_h,
                                  uint32_t max_res_active_w, uint32_t max_res_active_h,
                                  std::array<float, 4>* out_roi_norm,
                                  std::array<int32_t, 5>* out_clamped_region = nullptr);

    std::vector<std::string> getCameraIdList() const;
    void setStatusCallback(StatusCallback cb);
    void setTorchStatusCallback(TorchStatusCallback cb);
    Status getCharacteristics(const std::string& aidl_name,
                              StaticCameraCharacteristics* out_chars) const;
    Status getResourceCost(const std::string& aidl_name, ProviderDeviceCost* out_cost) const;
    bool isStreamCombinationSupported(const std::string& aidl_name,
                                      const std::vector<StreamConfig>& streams) const;
    CaptureRequest buildDefaultRequest(RequestTemplateKind tmpl) const;
    Status openSession(const std::string& aidl_name,
                       std::shared_ptr<CameraSessionCore>* out_session);
    void closeSession(const std::string& aidl_name);
    Status setTorchMode(const std::string& aidl_name, bool enable);
    Status turnOnTorchWithStrengthLevel(const std::string& aidl_name, int32_t level);
    int32_t getTorchStrengthLevel(const std::string& aidl_name) const;
    bool isCameraPresent(const std::string& aidl_name) const;
    std::shared_ptr<CameraProviderCore> core() const { return core_; }

  private:
    struct AsyncCallbackState {
        std::mutex mu;
        std::condition_variable cv;
        std::deque<std::function<void()>> jobs;
        StatusCallback status_cb;
        TorchStatusCallback torch_cb;
        bool stopping = false;
        std::thread worker;
    };

    void ensureCallbackWorkerLocked();
    void stopCallbackWorker();

    std::shared_ptr<CameraProviderCore> core_;
    std::shared_ptr<AsyncCallbackState> cb_state_;
    mutable std::mutex chars_cache_mu_;
    mutable uint64_t chars_cache_version_ = 0ULL;
    mutable std::unordered_map<std::string, StaticCameraCharacteristics> chars_cache_;
};

#if defined(MINDONE_ANDROID_SOONG_BUILD)
std::shared_ptr<::aidl::android::hardware::camera::provider::ICameraProvider>
createOpenCameraProviderAidl(std::shared_ptr<CameraProviderCore> core);
#endif

}
