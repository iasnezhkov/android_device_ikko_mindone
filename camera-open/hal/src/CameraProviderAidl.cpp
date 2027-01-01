/*
 * SPDX-FileCopyrightText: 2026 The LineageOS Project
 * SPDX-License-Identifier: Apache-2.0
 */

#include "mindone/cam/hal/CameraProviderAidl.h"
#include "mindone/cam/hal/CrosGrallocNv12Probe.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <limits>

#if defined(__ANDROID__)
#include <sys/system_properties.h>
#endif

#if defined(MINDONE_ANDROID_SOONG_BUILD)
#include <aidl/android/hardware/camera/common/CameraDeviceStatus.h>
#include <aidl/android/hardware/camera/common/CameraResourceCost.h>
#include <aidl/android/hardware/camera/common/Status.h>
#include <aidl/android/hardware/camera/common/TorchModeStatus.h>
#include <aidl/android/hardware/camera/device/BnCameraDevice.h>
#include <aidl/android/hardware/camera/device/BnCameraDeviceSession.h>
#include <aidl/android/hardware/camera/device/ConfigureStreamsRet.h>
#include <aidl/android/hardware/camera/device/ICameraDeviceCallback.h>
#include <aidl/android/hardware/camera/provider/BnCameraProvider.h>
#include <aidl/android/hardware/graphics/common/BufferUsage.h>
#include <aidl/android/hardware/graphics/common/Dataspace.h>
#include <aidl/android/hardware/graphics/common/PixelFormat.h>
#include <aidlcommonsupport/NativeHandle.h>
#include <android/hardware_buffer.h>
#include <cutils/native_handle.h>
#include <fmq/AidlMessageQueue.h>
#include <log/log.h>
#include <sync/sync.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <system/camera_metadata.h>
#include <unistd.h>
#include <vndk/hardware_buffer.h>

#include <atomic>
#include <condition_variable>
#include <deque>
#include <mutex>
#include <thread>
#include <unordered_map>
#include <vector>
#if defined(__aarch64__)
#include <arm_neon.h>
#endif
#endif

namespace mindone::cam::hal {

AsyncCaptureSession::AsyncCaptureSession(std::shared_ptr<CameraSessionCore> session,
                                         NotifyFn on_notify, ResultFn on_result,
                                         FenceWaitFn fence_wait)
    : session_(std::move(session)),
      on_notify_(std::move(on_notify)),
      on_result_(std::move(on_result)),
      fence_wait_(std::move(fence_wait)) {
    if (session_) {
        session_->setAsyncStillDrainSafe(true);
    }
    still_worker_ = std::thread(&AsyncCaptureSession::stillWorkerLoop, this);
    worker_ = std::thread(&AsyncCaptureSession::workerLoop, this);
}

AsyncCaptureSession::~AsyncCaptureSession() {
    close();
}

Status AsyncCaptureSession::submitRequest(AsyncCaptureJob job) {
    if (closed_.load(std::memory_order_acquire)) {
        return Status::Error(ErrorCode::Disconnected, "session closed");
    }
    if (!session_) {
        return Status::Error(ErrorCode::InvalidState, "session is null");
    }
    {
        std::lock_guard<std::mutex> lock(queue_mu_);
        if (stop_worker_) {
            return Status::Error(ErrorCode::Disconnected, "session stopping");
        }
        pending_.push_back(std::move(job));
    }
    queue_cv_.notify_one();
    return Status::Ok();
}

Status AsyncCaptureSession::flush() {
    if (closed_.load(std::memory_order_acquire)) {
        return Status::Ok();
    }
    {
        std::lock_guard<std::mutex> slock(still_mu_);
        flushing_.store(true, std::memory_order_release);
    }
    if (session_) {
        session_->requestFlushAbort();
    }
    still_idle_cv_.notify_all();
    for (;;) {
        std::deque<AsyncCaptureJob> drained;
        {
            std::unique_lock<std::mutex> lock(queue_mu_);
            drained.swap(pending_);
            idle_cv_.wait(lock, [this]() { return !worker_busy_; });
            while (!pending_.empty()) {
                drained.push_back(std::move(pending_.front()));
                pending_.pop_front();
            }
        }
        waitForStillDrain();
        for (auto& job : drained) {
            deliverRequestError(job);
        }

        bool done = false;
        {
            std::lock_guard<std::mutex> qlock(queue_mu_);
            std::lock_guard<std::mutex> slock(still_mu_);
            done = pending_.empty() && !worker_busy_ && pending_still_.empty() && !still_busy_;
        }
        if (done) {
            break;
        }
    }
    Status st = session_ ? session_->flush() : Status::Ok();
    flushing_.store(false, std::memory_order_release);
    return st;
}

void AsyncCaptureSession::close() {
    if (closed_.exchange(true, std::memory_order_acq_rel)) {
        return;
    }
    {
        std::lock_guard<std::mutex> slock(still_mu_);
        flushing_.store(true, std::memory_order_release);
    }
    if (session_) {
        session_->requestFlushAbort();
    }
    std::deque<AsyncCaptureJob> drained;
    {
        std::lock_guard<std::mutex> lock(queue_mu_);
        stop_worker_ = true;
        drained.swap(pending_);
    }
    queue_cv_.notify_all();
    idle_cv_.notify_all();
    still_idle_cv_.notify_all();
    if (worker_.joinable()) {
        if (worker_.get_id() == std::this_thread::get_id()) {
            worker_.detach();
        } else {
            worker_.join();
        }
    }
    {
        std::lock_guard<std::mutex> slock(still_mu_);
        stop_still_worker_ = true;
    }
    still_cv_.notify_all();
    still_idle_cv_.notify_all();
    if (still_worker_.joinable()) {
        if (still_worker_.get_id() == std::this_thread::get_id()) {
            still_worker_.detach();
        } else {
            still_worker_.join();
        }
    }
    for (auto& job : drained) {
        deliverRequestError(job);
    }
    if (session_) {
        session_->close();
    }
}

size_t AsyncCaptureSession::pendingCount() const {
    std::lock_guard<std::mutex> lock(queue_mu_);
    std::lock_guard<std::mutex> slock(still_mu_);
    return pending_.size() + pending_still_.size();
}

void AsyncCaptureSession::deliverRequestError(AsyncCaptureJob& job) {
    std::lock_guard<std::mutex> cblock(cb_mu_);
    if (on_notify_) {
        AsyncNotifyEvent ev;
        ev.kind = AsyncNotifyKind::ErrorRequest;
        ev.frame_number = job.request.frame_number;
        ev.error_stream_id = -1;
        on_notify_(ev);
    }
    if (on_result_) {
        AsyncCaptureResultEvent res;
        res.frame_number = job.request.frame_number;
        res.input_stream_id = -1;
        res.input_buffer_id = 0;
        res.partial_result = 0;
        res.buffers.reserve(job.buffers.size());
        for (auto& b : job.buffers) {
            AsyncBufferResult br;
            br.stream_id = b.stream_id;
            br.buffer_id = b.buffer_id;
            br.ok = false;
            br.release_fence_fd = b.acquire_fence_fd;
            b.acquire_fence_fd = -1;
            res.buffers.push_back(br);
        }
        on_result_(std::move(res));
    }
}

void AsyncCaptureSession::deliverStillBufferErrors(QueuedStillJob& job) {
    std::lock_guard<std::mutex> cblock(cb_mu_);
    if (on_notify_) {
        for (const auto& b : job.buffers) {
            AsyncNotifyEvent berr;
            berr.kind = AsyncNotifyKind::ErrorBuffer;
            berr.frame_number = job.frame_number;
            berr.error_stream_id = b.stream_id;
            on_notify_(berr);
        }
    }
    if (on_result_) {
        AsyncCaptureResultEvent res;
        res.frame_number = job.frame_number;
        res.input_stream_id = -1;
        res.input_buffer_id = 0;
        res.partial_result = 0;
        res.buffers.reserve(job.buffers.size());
        for (auto& b : job.buffers) {
            AsyncBufferResult br;
            br.stream_id = b.stream_id;
            br.buffer_id = b.buffer_id;
            br.ok = false;
            br.release_fence_fd = b.acquire_fence_fd;
            b.acquire_fence_fd = -1;
            res.buffers.push_back(br);
        }
        on_result_(std::move(res));
    }
}

void AsyncCaptureSession::stillWorkerLoop() {
    for (;;) {
        QueuedStillJob job;
        {
            std::unique_lock<std::mutex> slock(still_mu_);
            still_cv_.wait(slock, [this]() { return stop_still_worker_ || !pending_still_.empty(); });
            if (stop_still_worker_ && pending_still_.empty()) {
                return;
            }
            job = std::move(pending_still_.front());
            pending_still_.pop_front();
            still_busy_ = true;
        }
        still_idle_cv_.notify_all();

        if (flushing_.load(std::memory_order_acquire) || closed_.load(std::memory_order_acquire) ||
            !job.task) {
            job.task.reset();
            deliverStillBufferErrors(job);
        } else {
            const uint64_t task_ts_ns = job.task->sensor_timestamp_ns;
            std::vector<OutputFrame> still_outputs;
            Status st = CameraSessionCore::executeDeferredStillTask(*job.task, &still_outputs);
            job.task.reset();
            if (!st.ok() || flushing_.load(std::memory_order_acquire) ||
                closed_.load(std::memory_order_acquire)) {
                deliverStillBufferErrors(job);
            } else {
                AsyncCaptureResultEvent res;
                res.frame_number = job.frame_number;
                res.input_stream_id = -1;
                res.input_buffer_id = 0;
                res.partial_result = 0;
                res.core_result.frame_number = job.frame_number;
                res.core_result.sensor_timestamp_ns = task_ts_ns;
                res.core_result.status = Status::Ok();
                res.core_result.outputs = std::move(still_outputs);
                res.buffers.reserve(job.buffers.size());
                for (auto& b : job.buffers) {
                    AsyncBufferResult br;
                    br.stream_id = b.stream_id;
                    br.buffer_id = b.buffer_id;
                    br.ok = true;
                    br.release_fence_fd = -1;
                    if (b.acquire_fence_fd >= 0 && fence_wait_) {
                        if (fence_wait_(b.acquire_fence_fd, 3000) != 0) {
                            br.ok = false;
                            br.release_fence_fd = b.acquire_fence_fd;
                            b.acquire_fence_fd = -1;
                            if (on_notify_) {
                                AsyncNotifyEvent berr;
                                berr.kind = AsyncNotifyKind::ErrorBuffer;
                                berr.frame_number = job.frame_number;
                                berr.error_stream_id = b.stream_id;
                                std::lock_guard<std::mutex> cblock(cb_mu_);
                                on_notify_(berr);
                            }
                            res.buffers.push_back(br);
                            continue;
                        }
                        b.acquire_fence_fd = -1;
                    }
                    bool found_stream = false;
                    for (const auto& of : res.core_result.outputs) {
                        if (of.stream_id == b.stream_id) {
                            found_stream = true;
                            break;
                        }
                    }
                    if (!found_stream) {
                        br.ok = false;
                    }
                    res.buffers.push_back(br);
                }
                if (on_result_) {
                    std::lock_guard<std::mutex> cblock(cb_mu_);
                    on_result_(std::move(res));
                }
            }
        }

        {
            std::lock_guard<std::mutex> slock(still_mu_);
            still_busy_ = false;
        }
        still_idle_cv_.notify_all();
    }
}

void AsyncCaptureSession::waitForStillDrain() {
    std::unique_lock<std::mutex> slock(still_mu_);
    still_idle_cv_.wait(slock, [this]() { return pending_still_.empty() && !still_busy_; });
}

void AsyncCaptureSession::workerLoop() {
    for (;;) {
        AsyncCaptureJob job;
        {
            std::unique_lock<std::mutex> lock(queue_mu_);
            queue_cv_.wait(lock, [this]() { return stop_worker_ || !pending_.empty(); });
            if (stop_worker_ && pending_.empty()) {
                return;
            }
            job = std::move(pending_.front());
            pending_.pop_front();
            worker_busy_ = true;
        }

        if (flushing_.load(std::memory_order_acquire) || closed_.load(std::memory_order_acquire)) {
            waitForStillDrain();
            deliverRequestError(job);
        } else {
            {
                std::unique_lock<std::mutex> slock(still_mu_);
                still_idle_cv_.wait(slock, [this]() {
                    return pending_still_.size() < kMaxPendingStillJobs ||
                           flushing_.load(std::memory_order_acquire) ||
                           closed_.load(std::memory_order_acquire);
                });
            }
            if (session_ && session_->requestNeedsMaxResModeSwitch(job.request)) {
                waitForStillDrain();
            }
            if (flushing_.load(std::memory_order_acquire) ||
                closed_.load(std::memory_order_acquire)) {
                waitForStillDrain();
                deliverRequestError(job);
            } else {
                CaptureResult core_res;
                std::unique_ptr<DeferredStillTask> deferred_still;
                Status st =
                    session_ ? session_->processCaptureRequestSplit(job.request, &core_res,
                                                                    &deferred_still)
                             : Status::Error(ErrorCode::InvalidState, "session null");
                if (!st.ok() || flushing_.load(std::memory_order_acquire) ||
                    closed_.load(std::memory_order_acquire)) {
                    deferred_still.reset();
                    waitForStillDrain();
                    deliverRequestError(job);
                } else {
                    bool aborted_during_wait = false;
                    if (!deferred_still) {
                        bool has_sync_still = false;
                        for (const auto& of : core_res.outputs) {
                            if (of.format == StreamFormat::Blob ||
                                of.format == StreamFormat::JpegR) {
                                has_sync_still = true;
                                break;
                            }
                        }
                        if (has_sync_still) {
                            waitForStillDrain();
                            if (flushing_.load(std::memory_order_acquire) ||
                                closed_.load(std::memory_order_acquire)) {
                                deliverRequestError(job);
                                aborted_during_wait = true;
                            }
                        }
                    }

                    if (!aborted_during_wait) {
                    std::vector<AsyncBufferInput> immediate_bufs;
                    std::vector<AsyncBufferInput> deferred_bufs;
                    if (deferred_still) {
                        for (auto& b : job.buffers) {
                            bool is_still = false;
                            for (const auto& sc : deferred_still->still_streams) {
                                if (sc.stream_id == b.stream_id) {
                                    is_still = true;
                                    break;
                                }
                            }
                            if (is_still) {
                                deferred_bufs.push_back(b);
                            } else {
                                immediate_bufs.push_back(b);
                            }
                        }
                    } else {
                        immediate_bufs = std::move(job.buffers);
                    }

                    if (on_notify_) {
                        AsyncNotifyEvent shutter;
                        shutter.kind = AsyncNotifyKind::Shutter;
                        shutter.frame_number = job.request.frame_number;
                        shutter.timestamp_ns = core_res.sensor_timestamp_ns;
                        shutter.error_stream_id = -1;
                        std::lock_guard<std::mutex> cblock(cb_mu_);
                        on_notify_(shutter);
                    }
                    AsyncCaptureResultEvent res;
                    res.frame_number = job.request.frame_number;
                    res.input_stream_id = -1;
                    res.input_buffer_id = 0;
                    res.partial_result = 1;
                    res.core_result = std::move(core_res);
                    res.buffers.reserve(immediate_bufs.size());
                    for (auto& b : immediate_bufs) {
                        AsyncBufferResult br;
                        br.stream_id = b.stream_id;
                        br.buffer_id = b.buffer_id;
                        br.ok = true;
                        br.release_fence_fd = -1;
                        if (b.acquire_fence_fd >= 0 && fence_wait_) {
                            if (fence_wait_(b.acquire_fence_fd, 3000) != 0) {
                                br.ok = false;
                                br.release_fence_fd = b.acquire_fence_fd;
                                b.acquire_fence_fd = -1;
                                if (on_notify_) {
                                    AsyncNotifyEvent berr;
                                    berr.kind = AsyncNotifyKind::ErrorBuffer;
                                    berr.frame_number = job.request.frame_number;
                                    berr.error_stream_id = b.stream_id;
                                    std::lock_guard<std::mutex> cblock(cb_mu_);
                                    on_notify_(berr);
                                }
                                res.buffers.push_back(br);
                                continue;
                            }
                            b.acquire_fence_fd = -1;
                        }
                        bool found_stream = false;
                        for (const auto& of : res.core_result.outputs) {
                            if (of.stream_id == b.stream_id) {
                                found_stream = true;
                                break;
                            }
                        }
                        if (!found_stream) {
                            br.ok = false;
                        }
                        res.buffers.push_back(br);
                    }
                    if (on_result_) {
                        std::lock_guard<std::mutex> cblock(cb_mu_);
                        on_result_(std::move(res));
                    }
                    if (deferred_still) {
                        QueuedStillJob sjob;
                        sjob.frame_number = job.request.frame_number;
                        sjob.task = std::move(deferred_still);
                        sjob.buffers = std::move(deferred_bufs);
                        {
                            std::lock_guard<std::mutex> slock(still_mu_);
                            pending_still_.push_back(std::move(sjob));
                        }
                        still_cv_.notify_one();
                    }
                    }
                }
            }
        }

        {
            std::lock_guard<std::mutex> lock(queue_mu_);
            worker_busy_ = false;
        }
        idle_cv_.notify_all();
    }
}

OpenCameraProviderService::OpenCameraProviderService(std::shared_ptr<CameraProviderCore> core)
    : core_(core ? std::move(core) : std::make_shared<CameraProviderCore>()),
      cb_state_(std::make_shared<AsyncCallbackState>()) {}

OpenCameraProviderService::~OpenCameraProviderService() {
    stopCallbackWorker();
}

void OpenCameraProviderService::ensureCallbackWorkerLocked() {
    if (cb_state_->worker.joinable() || cb_state_->stopping) {
        return;
    }
    std::shared_ptr<AsyncCallbackState> st = cb_state_;
    cb_state_->worker = std::thread([st]() {
        for (;;) {
            std::function<void()> job;
            {
                std::unique_lock<std::mutex> lock(st->mu);
                st->cv.wait(lock, [&st]() { return st->stopping || !st->jobs.empty(); });
                if (st->stopping && st->jobs.empty()) {
                    return;
                }
                job = std::move(st->jobs.front());
                st->jobs.pop_front();
            }
            if (job) {
                job();
            }
        }
    });
}

void OpenCameraProviderService::stopCallbackWorker() {
    if (core_) {
        core_->setPresenceCallback(nullptr);
        core_->setTorchCallback(nullptr);
    }
    if (!cb_state_) {
        return;
    }
    std::thread to_join;
    {
        std::lock_guard<std::mutex> lock(cb_state_->mu);
        cb_state_->stopping = true;
        cb_state_->status_cb = nullptr;
        cb_state_->torch_cb = nullptr;
        cb_state_->jobs.clear();
        to_join = std::move(cb_state_->worker);
    }
    cb_state_->cv.notify_all();
    if (to_join.joinable()) {
        if (to_join.get_id() == std::this_thread::get_id()) {
            to_join.detach();
        } else {
            to_join.join();
        }
    }
}

std::string OpenCameraProviderService::toAidlDeviceName(const std::string& camera_id) {
    if (camera_id.find('/') != std::string::npos) {
        return camera_id;
    }
    return "device@1.1/internal/" + camera_id;
}

std::string OpenCameraProviderService::fromAidlDeviceName(const std::string& aidl_name) {
    size_t pos = aidl_name.rfind('/');
    if (pos == std::string::npos) {
        return aidl_name;
    }
    return aidl_name.substr(pos + 1U);
}

StreamFormat OpenCameraProviderService::classifyStreamFormat(uint32_t hal_pixel_format,
                                                             int32_t dataspace) {
    if (hal_pixel_format == static_cast<uint32_t>(StreamFormat::Blob)) {
        return (dataspace == kAidlDataspaceJpegR) ? StreamFormat::JpegR : StreamFormat::Blob;
    }
    if (hal_pixel_format == static_cast<uint32_t>(StreamFormat::Raw16)) {
        return StreamFormat::Raw16;
    }
    if (hal_pixel_format == static_cast<uint32_t>(StreamFormat::ImplementationDefined)) {
        return StreamFormat::ImplementationDefined;
    }
    if (hal_pixel_format == static_cast<uint32_t>(StreamFormat::Ycbcr420888)) {
        return StreamFormat::Ycbcr420888;
    }
    return static_cast<StreamFormat>(hal_pixel_format);
}

bool OpenCameraProviderService::isMaxResolutionStream(
    uint32_t width, uint32_t height, uint32_t default_pixel_array_width,
    uint32_t default_pixel_array_height, const std::vector<uint8_t>& sensor_pixel_modes_used) {
    for (uint8_t mode : sensor_pixel_modes_used) {
        if (mode == kSensorPixelModeMaxResolution) {
            return true;
        }
    }
    return width > default_pixel_array_width || height > default_pixel_array_height;
}

bool OpenCameraProviderService::computeBlobTrailerLayout(size_t jpeg_size,
                                                         size_t stream_buffer_size,
                                                         size_t jpeg_max_size,
                                                         size_t mapped_capacity_bytes,
                                                         size_t* out_trailer_offset) {
    if (!out_trailer_offset || jpeg_size == 0U) {
        return false;
    }
    size_t logical_size = stream_buffer_size > 0U ? stream_buffer_size : jpeg_max_size;
    if (logical_size < kCameraJpegBlobTrailerSize) {
        return false;
    }
    if (mapped_capacity_bytes > 0U) {
        if (stream_buffer_size > 0U && stream_buffer_size > mapped_capacity_bytes) {
            return false;
        }
        if (logical_size > mapped_capacity_bytes) {
            logical_size = mapped_capacity_bytes;
        }
    }
    if (logical_size < kCameraJpegBlobTrailerSize ||
        jpeg_size > logical_size - kCameraJpegBlobTrailerSize) {
        return false;
    }
    *out_trailer_offset = logical_size - kCameraJpegBlobTrailerSize;
    return true;
}

int32_t OpenCameraProviderService::clampAeCompensation(int32_t steps) {
    return std::clamp(steps, kAeCompensationMin, kAeCompensationMax);
}

float OpenCameraProviderService::aeCompensationStepsToEv(int32_t steps) {
    return static_cast<float>(clampAeCompensation(steps)) *
           (static_cast<float>(kAeCompensationStepNum) /
            static_cast<float>(kAeCompensationStepDen));
}

bool OpenCameraProviderService::normalizeAfRegion(const std::array<int32_t, 5>& region,
                                                  bool request_max_resolution, uint32_t active_w,
                                                  uint32_t active_h, uint32_t max_res_active_w,
                                                  uint32_t max_res_active_h,
                                                  std::array<float, 4>* out_roi_norm,
                                                  std::array<int32_t, 5>* out_clamped_region) {
    if (out_clamped_region) {
        *out_clamped_region = {0, 0, 0, 0, 0};
    }
    if (!out_roi_norm || region[4] <= 0) {
        return false;
    }
    const bool use_max_res =
        request_max_resolution && max_res_active_w > 0U && max_res_active_h > 0U;
    const uint32_t coord_w = std::clamp<uint32_t>(
        use_max_res ? max_res_active_w : active_w, 1U,
        static_cast<uint32_t>(std::numeric_limits<int32_t>::max()));
    const uint32_t coord_h = std::clamp<uint32_t>(
        use_max_res ? max_res_active_h : active_h, 1U,
        static_cast<uint32_t>(std::numeric_limits<int32_t>::max()));
    const int32_t max_x = static_cast<int32_t>(coord_w);
    const int32_t max_y = static_cast<int32_t>(coord_h);
    const int32_t cx0 = std::clamp(region[0], 0, max_x);
    const int32_t cy0 = std::clamp(region[1], 0, max_y);
    const int32_t cx1 = std::clamp(region[2], cx0, max_x);
    const int32_t cy1 = std::clamp(region[3], cy0, max_y);
    const float aw = static_cast<float>(coord_w);
    const float ah = static_cast<float>(coord_h);
    const float x0 = static_cast<float>(cx0) / aw;
    const float y0 = static_cast<float>(cy0) / ah;
    const float x1 = static_cast<float>(cx1) / aw;
    const float y1 = static_cast<float>(cy1) / ah;
    if (x1 <= x0 + 0.01f || y1 <= y0 + 0.01f) {
        return false;
    }
    *out_roi_norm = {x0, y0, x1, y1};
    if (out_clamped_region) {
        *out_clamped_region = {cx0, cy0, cx1, cy1, std::clamp(region[4], 1, 1000)};
    }
    return true;
}

std::vector<std::string> OpenCameraProviderService::getCameraIdList() const {
    std::vector<std::string> out;
    auto ids = core_->getCameraIdList();
    out.reserve(ids.size());
    for (const auto& id : ids) {
        out.push_back(toAidlDeviceName(id));
    }
    return out;
}

void OpenCameraProviderService::setStatusCallback(StatusCallback cb) {
    if (!cb) {
        {
            std::lock_guard<std::mutex> lock(cb_state_->mu);
            cb_state_->status_cb = nullptr;
        }
        core_->setPresenceCallback(nullptr);
        return;
    }
    {
        std::lock_guard<std::mutex> lock(cb_state_->mu);
        cb_state_->status_cb = std::move(cb);
        ensureCallbackWorkerLocked();
    }
    std::weak_ptr<AsyncCallbackState> weak_state = cb_state_;
    core_->setPresenceCallback([weak_state](const std::string& camera_id, bool present) {
        auto st = weak_state.lock();
        if (!st) {
            return;
        }
        std::string aidl_name = toAidlDeviceName(camera_id);
        {
            std::lock_guard<std::mutex> lock(st->mu);
            if (st->stopping || !st->status_cb) {
                return;
            }
            st->jobs.push_back([weak_state, aidl_name = std::move(aidl_name), present]() {
                auto inner = weak_state.lock();
                if (!inner) {
                    return;
                }
                StatusCallback target;
                {
                    std::lock_guard<std::mutex> ilock(inner->mu);
                    if (inner->stopping) {
                        return;
                    }
                    target = inner->status_cb;
                }
                if (target) {
                    target(aidl_name, present);
                }
            });
        }
        st->cv.notify_one();
    });
}

void OpenCameraProviderService::setTorchStatusCallback(TorchStatusCallback cb) {
    if (!cb) {
        {
            std::lock_guard<std::mutex> lock(cb_state_->mu);
            cb_state_->torch_cb = nullptr;
        }
        core_->setTorchCallback(nullptr);
        return;
    }
    {
        std::lock_guard<std::mutex> lock(cb_state_->mu);
        cb_state_->torch_cb = std::move(cb);
        ensureCallbackWorkerLocked();
    }
    std::weak_ptr<AsyncCallbackState> weak_state = cb_state_;
    core_->setTorchCallback([weak_state](const std::string& camera_id, TorchModeState state) {
        auto st = weak_state.lock();
        if (!st) {
            return;
        }
        std::string aidl_name = toAidlDeviceName(camera_id);
        {
            std::lock_guard<std::mutex> lock(st->mu);
            if (st->stopping || !st->torch_cb) {
                return;
            }
            st->jobs.push_back([weak_state, aidl_name = std::move(aidl_name), state]() {
                auto inner = weak_state.lock();
                if (!inner) {
                    return;
                }
                TorchStatusCallback target;
                {
                    std::lock_guard<std::mutex> ilock(inner->mu);
                    if (inner->stopping) {
                        return;
                    }
                    target = inner->torch_cb;
                }
                if (target) {
                    target(aidl_name, state);
                }
            });
        }
        st->cv.notify_one();
    });
}

Status OpenCameraProviderService::getCharacteristics(const std::string& aidl_name,
                                                     StaticCameraCharacteristics* out_chars) const {
    if (!out_chars) {
        return Status::Error(ErrorCode::InvalidArgument, "out_chars is null");
    }
    const std::string id = fromAidlDeviceName(aidl_name);
    const uint64_t cur_ver = core_->characteristicsVersion();
    {
        std::lock_guard<std::mutex> lk(chars_cache_mu_);
        if (chars_cache_version_ != cur_ver) {
            chars_cache_.clear();
            chars_cache_version_ = cur_ver;
        }
        auto it = chars_cache_.find(id);
        if (it != chars_cache_.end()) {
            *out_chars = it->second;
            return Status::Ok();
        }
    }
    StaticCameraCharacteristics built;
    Status st = core_->getCharacteristics(id, &built);
    if (!st.ok()) {
        return st;
    }
    {
        std::lock_guard<std::mutex> lk(chars_cache_mu_);
        if (core_->characteristicsVersion() == cur_ver) {
            if (chars_cache_version_ != cur_ver) {
                chars_cache_.clear();
                chars_cache_version_ = cur_ver;
            }
            chars_cache_[id] = built;
        }
    }
    *out_chars = std::move(built);
    return Status::Ok();
}

Status OpenCameraProviderService::getResourceCost(const std::string& aidl_name,
                                                  ProviderDeviceCost* out_cost) const {
    if (!out_cost) {
        return Status::Error(ErrorCode::InvalidArgument, "out_cost is null");
    }
    std::string id = fromAidlDeviceName(aidl_name);
    StaticCameraCharacteristics chars;
    Status st = getCharacteristics(aidl_name, &chars);
    if (!st.ok()) {
        return st;
    }
    out_cost->resource_cost = 100;
    out_cost->conflicting_devices.clear();
    for (const auto& peer_id : core_->getCameraIdList()) {
        if (peer_id != id) {
            out_cost->conflicting_devices.push_back(toAidlDeviceName(peer_id));
        }
    }
    return Status::Ok();
}

bool OpenCameraProviderService::isStreamCombinationSupported(
    const std::string& aidl_name, const std::vector<StreamConfig>& streams) const {
    return core_->isStreamCombinationSupported(fromAidlDeviceName(aidl_name), streams);
}

CaptureRequest OpenCameraProviderService::buildDefaultRequest(RequestTemplateKind tmpl) const {
    CaptureRequest req;
    req.android_ois_mode = 1;
    switch (tmpl) {
        case RequestTemplateKind::Preview:
            req.af_mode = AfMode::ContinuousPicture;
            req.is_still_capture = false;
            req.enable_hdr_plus = false;
            req.enable_video_eis = false;
            break;
        case RequestTemplateKind::StillCapture:
            req.af_mode = AfMode::ContinuousPicture;
            req.is_still_capture = true;
            req.enable_hdr_plus = false;
            req.hdr_burst_frames = 4;
            req.enable_video_eis = false;
            break;
        case RequestTemplateKind::VideoRecord:
            req.af_mode = AfMode::ContinuousVideo;
            req.is_still_capture = false;
            req.enable_hdr_plus = false;
            req.enable_video_eis = true;
            break;
        case RequestTemplateKind::VideoSnapshot:
            req.af_mode = AfMode::ContinuousVideo;
            req.is_still_capture = true;
            req.enable_hdr_plus = false;
            req.enable_video_eis = true;
            break;
        case RequestTemplateKind::ZeroShutterLag:
            req.af_mode = AfMode::ContinuousPicture;
            req.is_still_capture = false;
            req.enable_hdr_plus = false;
            req.enable_video_eis = false;
            break;
        case RequestTemplateKind::Manual:
            req.af_mode = AfMode::Off;
            req.ae_off = true;
            req.android_ois_mode = 0;
            req.is_still_capture = false;
            req.enable_hdr_plus = false;
            req.enable_video_eis = false;
            break;
    }
    return req;
}

Status OpenCameraProviderService::openSession(const std::string& aidl_name,
                                              std::shared_ptr<CameraSessionCore>* out_session) {
    return core_->openSession(fromAidlDeviceName(aidl_name), out_session);
}

void OpenCameraProviderService::closeSession(const std::string& aidl_name) {
    core_->closeSession(fromAidlDeviceName(aidl_name));
}

Status OpenCameraProviderService::setTorchMode(const std::string& aidl_name, bool enable) {
    return core_->setTorchMode(fromAidlDeviceName(aidl_name), enable);
}

Status OpenCameraProviderService::turnOnTorchWithStrengthLevel(const std::string& aidl_name,
                                                               int32_t level) {
    if (level <= 0 || level > 1) {
        return Status::Error(ErrorCode::InvalidArgument, "invalid torch strength level");
    }
    return setTorchMode(aidl_name, true);
}

int32_t OpenCameraProviderService::getTorchStrengthLevel(const std::string& aidl_name) const {
    return core_->getTorchStrengthLevel(fromAidlDeviceName(aidl_name));
}

bool OpenCameraProviderService::isCameraPresent(const std::string& aidl_name) const {
    return core_->isCameraPresent(fromAidlDeviceName(aidl_name));
}

std::vector<SessionParamKey> OpenCameraProviderService::availableSessionParamKeys() {
    return {SessionParamKey::AeTargetFpsRange, SessionParamKey::VideoStabilizationMode};
}

#if defined(MINDONE_ANDROID_SOONG_BUILD)

namespace ap = ::aidl::android::hardware::camera::provider;
namespace ac = ::aidl::android::hardware::camera::common;
namespace ad = ::aidl::android::hardware::camera::device;
namespace agc = ::aidl::android::hardware::graphics::common;
using ::aidl::android::hardware::common::fmq::SynchronizedReadWrite;
using MetadataQueue = ::android::AidlMessageQueue<int8_t, SynchronizedReadWrite>;
using MetadataQueueDesc =
    ::aidl::android::hardware::common::fmq::MQDescriptor<int8_t, SynchronizedReadWrite>;
using ndk::ScopedAStatus;

namespace {

constexpr uint16_t kCameraJpegBlobId = 0x00FFU;
constexpr int32_t kAcquireFenceTimeoutMs = 3000;
constexpr int32_t kHalPixelFormatBlob = 0x21;

struct CameraJpegBlobTrailer {
    uint16_t jpeg_blob_id = kCameraJpegBlobId;
    uint16_t reserved = 0;
    uint32_t jpeg_size = 0;
};
static_assert(sizeof(CameraJpegBlobTrailer) == OpenCameraProviderService::kCameraJpegBlobTrailerSize);
static_assert(OpenCameraProviderService::kAidlDataspaceJpegR ==
              static_cast<int32_t>(agc::Dataspace::JPEG_R));
static_assert(OpenCameraProviderService::kSensorPixelModeMaxResolution ==
              static_cast<uint8_t>(ANDROID_SENSOR_PIXEL_MODE_MAXIMUM_RESOLUTION));

ScopedAStatus aidlStatus(ac::Status s) {
    if (s == ac::Status::OK) {
        return ScopedAStatus::ok();
    }
    return ScopedAStatus::fromServiceSpecificError(static_cast<int32_t>(s));
}

ScopedAStatus toAidlStatus(const Status& st) {
    switch (st.code) {
        case ErrorCode::Ok:
            return aidlStatus(ac::Status::OK);
        case ErrorCode::InvalidArgument:
            return aidlStatus(ac::Status::ILLEGAL_ARGUMENT);
        case ErrorCode::Busy:
            return aidlStatus(ac::Status::CAMERA_IN_USE);
        case ErrorCode::Disconnected:
            return aidlStatus(ac::Status::CAMERA_DISCONNECTED);
        case ErrorCode::UnsupportedFormat:
            return aidlStatus(ac::Status::OPERATION_NOT_SUPPORTED);
        default:
            return aidlStatus(ac::Status::INTERNAL_ERROR);
    }
}

::aidl::android::hardware::common::NativeHandle dupFdToAidl(int fd) {
    ::aidl::android::hardware::common::NativeHandle out;
    if (fd < 0) {
        return out;
    }
    native_handle_t* nh = native_handle_create(1, 0);
    if (nh) {
        nh->data[0] = fd;
        out = ::android::dupToAidl(nh);
        native_handle_delete(nh);
    }
    return out;
}

ad::CaptureResult makeEmptyCaptureResult(int32_t frame_number) {
    ad::CaptureResult res;
    res.frameNumber = frame_number;
    res.inputBuffer.streamId = -1;
    res.inputBuffer.bufferId = 0;
    res.partialResult = 0;
    return res;
}

RequestTemplateKind fromAidlTemplate(ad::RequestTemplate tmpl) {
    switch (tmpl) {
        case ad::RequestTemplate::STILL_CAPTURE:
            return RequestTemplateKind::StillCapture;
        case ad::RequestTemplate::VIDEO_RECORD:
            return RequestTemplateKind::VideoRecord;
        case ad::RequestTemplate::VIDEO_SNAPSHOT:
            return RequestTemplateKind::VideoSnapshot;
        case ad::RequestTemplate::ZERO_SHUTTER_LAG:
            return RequestTemplateKind::ZeroShutterLag;
        case ad::RequestTemplate::MANUAL:
            return RequestTemplateKind::Manual;
        default:
            return RequestTemplateKind::Preview;
    }
}

void toRationalMatrix3x3(const Matrix3x3& m, camera_metadata_rational_t out[9]) {
    for (size_t i = 0; i < 9; ++i) {
        out[i].numerator = static_cast<int32_t>(std::lround(m.m[i] * 10000.0f));
        out[i].denominator = 10000;
    }
}

uint8_t mapCfaToAndroid(CfaPattern cfa) {
    switch (cfa) {
        case CfaPattern::Grbg:
            return ANDROID_SENSOR_INFO_COLOR_FILTER_ARRANGEMENT_GRBG;
        case CfaPattern::Gbrg:
            return ANDROID_SENSOR_INFO_COLOR_FILTER_ARRANGEMENT_GBRG;
        case CfaPattern::Bggr:
            return ANDROID_SENSOR_INFO_COLOR_FILTER_ARRANGEMENT_BGGR;
        case CfaPattern::Rggb:
        default:
            return ANDROID_SENSOR_INFO_COLOR_FILTER_ARRANGEMENT_RGGB;
    }
}

uint8_t mapAeStateToAndroid(AeState s) {
    switch (s) {
        case AeState::Searching:
            return ANDROID_CONTROL_AE_STATE_SEARCHING;
        case AeState::Converged:
            return ANDROID_CONTROL_AE_STATE_CONVERGED;
        case AeState::Locked:
            return ANDROID_CONTROL_AE_STATE_LOCKED;
        case AeState::FlashRequired:
            return ANDROID_CONTROL_AE_STATE_FLASH_REQUIRED;
        case AeState::Precapture:
            return ANDROID_CONTROL_AE_STATE_PRECAPTURE;
        default:
            return ANDROID_CONTROL_AE_STATE_INACTIVE;
    }
}

uint8_t mapAfStateToAndroid(AfState s) {
    switch (s) {
        case AfState::PassiveScan:
            return ANDROID_CONTROL_AF_STATE_PASSIVE_SCAN;
        case AfState::PassiveFocused:
            return ANDROID_CONTROL_AF_STATE_PASSIVE_FOCUSED;
        case AfState::ActiveScan:
            return ANDROID_CONTROL_AF_STATE_ACTIVE_SCAN;
        case AfState::FocusedLocked:
            return ANDROID_CONTROL_AF_STATE_FOCUSED_LOCKED;
        case AfState::NotFocusedLocked:
            return ANDROID_CONTROL_AF_STATE_NOT_FOCUSED_LOCKED;
        case AfState::PassiveUnfocused:
            return ANDROID_CONTROL_AF_STATE_PASSIVE_UNFOCUSED;
        default:
            return ANDROID_CONTROL_AF_STATE_INACTIVE;
    }
}

uint8_t mapAwbStateToAndroid(AwbState s) {
    switch (s) {
        case AwbState::Searching:
            return ANDROID_CONTROL_AWB_STATE_SEARCHING;
        case AwbState::Converged:
            return ANDROID_CONTROL_AWB_STATE_CONVERGED;
        case AwbState::Locked:
            return ANDROID_CONTROL_AWB_STATE_LOCKED;
        default:
            return ANDROID_CONTROL_AWB_STATE_INACTIVE;
    }
}

AfMode mapAndroidAfMode(uint8_t mode) {
    switch (mode) {
        case ANDROID_CONTROL_AF_MODE_OFF:
            return AfMode::Off;
        case ANDROID_CONTROL_AF_MODE_AUTO:
            return AfMode::Auto;
        case ANDROID_CONTROL_AF_MODE_MACRO:
            return AfMode::Macro;
        case ANDROID_CONTROL_AF_MODE_CONTINUOUS_VIDEO:
            return AfMode::ContinuousVideo;
        default:
            return AfMode::ContinuousPicture;
    }
}

uint8_t mapAfModeToAndroid(AfMode mode) {
    switch (mode) {
        case AfMode::Off:
            return ANDROID_CONTROL_AF_MODE_OFF;
        case AfMode::Auto:
            return ANDROID_CONTROL_AF_MODE_AUTO;
        case AfMode::Macro:
            return ANDROID_CONTROL_AF_MODE_MACRO;
        case AfMode::ContinuousVideo:
            return ANDROID_CONTROL_AF_MODE_CONTINUOUS_VIDEO;
        default:
            return ANDROID_CONTROL_AF_MODE_CONTINUOUS_PICTURE;
    }
}

StreamFormat mapAidlStreamFormat(const ad::Stream& s) {
    if (s.format == agc::PixelFormat::BLOB && s.dataSpace == agc::Dataspace::JPEG_R) {
        return StreamFormat::JpegR;
    }
    return OpenCameraProviderService::classifyStreamFormat(static_cast<uint32_t>(s.format),
                                                           static_cast<int32_t>(s.dataSpace));
}

bool isAidlStreamMaxResolution(const ad::Stream& s, const StaticCameraCharacteristics& chars) {
    std::vector<uint8_t> pixel_modes;
    pixel_modes.reserve(s.sensorPixelModesUsed.size());
    for (auto pm : s.sensorPixelModesUsed) {
        pixel_modes.push_back(static_cast<uint8_t>(pm));
    }
    return OpenCameraProviderService::isMaxResolutionStream(
        static_cast<uint32_t>(s.width), static_cast<uint32_t>(s.height),
        chars.default_pixel_array_width, chars.default_pixel_array_height, pixel_modes);
}

StreamUseCase mapAidlUseCase(const ad::Stream& s) {
    uint32_t raw_uc = static_cast<uint32_t>(s.useCase);
    switch (raw_uc) {
        case 1U:
            return StreamUseCase::Preview;
        case 2U:
            return StreamUseCase::StillCapture;
        case 3U:
            return StreamUseCase::VideoRecord;
        case 4U:
            return StreamUseCase::PreviewVideoStill;
        case 5U:
            return StreamUseCase::VideoCall;
        default:
            break;
    }
    if ((static_cast<uint64_t>(s.usage) & static_cast<uint64_t>(agc::BufferUsage::VIDEO_ENCODER)) !=
        0ULL) {
        return StreamUseCase::VideoRecord;
    }
    if (s.format == agc::PixelFormat::BLOB || s.format == agc::PixelFormat::RAW16) {
        return StreamUseCase::StillCapture;
    }
    return StreamUseCase::Preview;
}

uint32_t ahwbFormatForStream(StreamFormat fmt) {
    switch (fmt) {
        case StreamFormat::Blob:
        case StreamFormat::JpegR:
            return AHARDWAREBUFFER_FORMAT_BLOB;
        case StreamFormat::Raw16:
            return static_cast<uint32_t>(agc::PixelFormat::RAW16);
        case StreamFormat::Ycbcr420888:
        case StreamFormat::ImplementationDefined:
            return AHARDWAREBUFFER_FORMAT_Y8Cb8Cr8_420;
    }
    return AHARDWAREBUFFER_FORMAT_Y8Cb8Cr8_420;
}

uint32_t defaultJpegMaxSizeBytes(const StaticCameraCharacteristics& chars) {
    return chars.supports_ultra_high_res ? (32U * 1024U * 1024U) : (16U * 1024U * 1024U);
}

void serializeDefaultTemplate(const CaptureRequest& defaults, ad::RequestTemplate tmpl,
                              ad::CameraMetadata* out) {
    camera_metadata_t* meta = allocate_camera_metadata(48, 2048);
    if (!meta) {
        return;
    }
    uint8_t ctrl_mode = defaults.ae_off ? ANDROID_CONTROL_MODE_OFF : ANDROID_CONTROL_MODE_AUTO;
    uint8_t ae_mode = defaults.ae_off ? ANDROID_CONTROL_AE_MODE_OFF : ANDROID_CONTROL_AE_MODE_ON;
    uint8_t af_mode = mapAfModeToAndroid(defaults.af_mode);
    uint8_t awb_mode = defaults.ae_off ? ANDROID_CONTROL_AWB_MODE_OFF : ANDROID_CONTROL_AWB_MODE_AUTO;
    uint8_t ois_mode = defaults.android_ois_mode == 1 ? ANDROID_LENS_OPTICAL_STABILIZATION_MODE_ON
                                                      : ANDROID_LENS_OPTICAL_STABILIZATION_MODE_OFF;
    uint8_t eis_mode = defaults.enable_video_eis ? ANDROID_CONTROL_VIDEO_STABILIZATION_MODE_ON
                                                 : ANDROID_CONTROL_VIDEO_STABILIZATION_MODE_OFF;
    uint8_t flash_mode = ANDROID_FLASH_MODE_OFF;
    uint8_t scene_mode =
        defaults.enable_hdr_plus ? ANDROID_CONTROL_SCENE_MODE_HDR : ANDROID_CONTROL_SCENE_MODE_DISABLED;
    uint8_t antibanding = ANDROID_CONTROL_AE_ANTIBANDING_MODE_AUTO;
    int32_t ae_comp = 0;
    uint8_t ae_lock = ANDROID_CONTROL_AE_LOCK_OFF;
    uint8_t awb_lock = ANDROID_CONTROL_AWB_LOCK_OFF;
    uint8_t fd_mode = ANDROID_STATISTICS_FACE_DETECT_MODE_OFF;
    uint8_t tm_mode = ANDROID_TONEMAP_MODE_HIGH_QUALITY;
    uint8_t cc_mode = ANDROID_COLOR_CORRECTION_MODE_HIGH_QUALITY;
    uint8_t ae_precapture = ANDROID_CONTROL_AE_PRECAPTURE_TRIGGER_IDLE;
    float focus_dist = 0.0f;
    float zoom_ratio = 1.0f;
    int32_t fps_range[2] = {15, 30};
    uint8_t intent = ANDROID_CONTROL_CAPTURE_INTENT_PREVIEW;
    switch (tmpl) {
        case ad::RequestTemplate::STILL_CAPTURE:
            intent = ANDROID_CONTROL_CAPTURE_INTENT_STILL_CAPTURE;
            break;
        case ad::RequestTemplate::VIDEO_RECORD:
            intent = ANDROID_CONTROL_CAPTURE_INTENT_VIDEO_RECORD;
            fps_range[0] = 30;
            fps_range[1] = 30;
            break;
        case ad::RequestTemplate::VIDEO_SNAPSHOT:
            intent = ANDROID_CONTROL_CAPTURE_INTENT_VIDEO_SNAPSHOT;
            fps_range[0] = 30;
            fps_range[1] = 30;
            break;
        case ad::RequestTemplate::ZERO_SHUTTER_LAG:
            intent = ANDROID_CONTROL_CAPTURE_INTENT_ZERO_SHUTTER_LAG;
            break;
        case ad::RequestTemplate::MANUAL:
            intent = ANDROID_CONTROL_CAPTURE_INTENT_MANUAL;
            break;
        default:
            intent = ANDROID_CONTROL_CAPTURE_INTENT_PREVIEW;
            break;
    }
    add_camera_metadata_entry(meta, ANDROID_CONTROL_MODE, &ctrl_mode, 1);
    add_camera_metadata_entry(meta, ANDROID_CONTROL_CAPTURE_INTENT, &intent, 1);
    add_camera_metadata_entry(meta, ANDROID_CONTROL_AE_MODE, &ae_mode, 1);
    add_camera_metadata_entry(meta, ANDROID_CONTROL_AE_ANTIBANDING_MODE, &antibanding, 1);
    add_camera_metadata_entry(meta, ANDROID_CONTROL_AE_EXPOSURE_COMPENSATION, &ae_comp, 1);
    add_camera_metadata_entry(meta, ANDROID_CONTROL_AE_LOCK, &ae_lock, 1);
    add_camera_metadata_entry(meta, ANDROID_CONTROL_AE_PRECAPTURE_TRIGGER, &ae_precapture, 1);
    add_camera_metadata_entry(meta, ANDROID_CONTROL_AE_TARGET_FPS_RANGE, fps_range, 2);
    int32_t af_region[5] = {0, 0, 0, 0, 0};
    add_camera_metadata_entry(meta, ANDROID_CONTROL_AE_REGIONS, af_region, 5);
    add_camera_metadata_entry(meta, ANDROID_CONTROL_AF_MODE, &af_mode, 1);
    add_camera_metadata_entry(meta, ANDROID_CONTROL_AF_REGIONS, af_region, 5);
    add_camera_metadata_entry(meta, ANDROID_CONTROL_AWB_MODE, &awb_mode, 1);
    add_camera_metadata_entry(meta, ANDROID_CONTROL_AWB_LOCK, &awb_lock, 1);
    add_camera_metadata_entry(meta, ANDROID_CONTROL_ZOOM_RATIO, &zoom_ratio, 1);
    add_camera_metadata_entry(meta, ANDROID_LENS_OPTICAL_STABILIZATION_MODE, &ois_mode, 1);
    add_camera_metadata_entry(meta, ANDROID_CONTROL_VIDEO_STABILIZATION_MODE, &eis_mode, 1);
    add_camera_metadata_entry(meta, ANDROID_FLASH_MODE, &flash_mode, 1);
    add_camera_metadata_entry(meta, ANDROID_CONTROL_SCENE_MODE, &scene_mode, 1);
    uint8_t nr_mode = ANDROID_NOISE_REDUCTION_MODE_FAST;
    uint8_t edge_mode = ANDROID_EDGE_MODE_FAST;
    if (tmpl == ad::RequestTemplate::STILL_CAPTURE) {
        nr_mode = ANDROID_NOISE_REDUCTION_MODE_HIGH_QUALITY;
        edge_mode = ANDROID_EDGE_MODE_HIGH_QUALITY;
    } else if (tmpl == ad::RequestTemplate::MANUAL) {
        nr_mode = ANDROID_NOISE_REDUCTION_MODE_OFF;
        edge_mode = ANDROID_EDGE_MODE_OFF;
    }
    add_camera_metadata_entry(meta, ANDROID_STATISTICS_FACE_DETECT_MODE, &fd_mode, 1);
    add_camera_metadata_entry(meta, ANDROID_TONEMAP_MODE, &tm_mode, 1);
    add_camera_metadata_entry(meta, ANDROID_COLOR_CORRECTION_MODE, &cc_mode, 1);
    add_camera_metadata_entry(meta, ANDROID_LENS_FOCUS_DISTANCE, &focus_dist, 1);
    if (tmpl == ad::RequestTemplate::MANUAL) {
        int64_t def_exp_ns = 10000000LL;
        int64_t def_dur_ns = 33333333LL;
        int32_t def_iso = 100;
        add_camera_metadata_entry(meta, ANDROID_SENSOR_EXPOSURE_TIME, &def_exp_ns, 1);
        add_camera_metadata_entry(meta, ANDROID_SENSOR_FRAME_DURATION, &def_dur_ns, 1);
        add_camera_metadata_entry(meta, ANDROID_SENSOR_SENSITIVITY, &def_iso, 1);
    }
    add_camera_metadata_entry(meta, ANDROID_NOISE_REDUCTION_MODE, &nr_mode, 1);
    add_camera_metadata_entry(meta, ANDROID_EDGE_MODE, &edge_mode, 1);
    sort_camera_metadata(meta);
    size_t bytes = get_camera_metadata_size(meta);
    out->metadata.resize(bytes);
    std::memcpy(out->metadata.data(), meta, bytes);
    free_camera_metadata(meta);
}

void serializeCharacteristics(const StaticCameraCharacteristics& chars, ad::CameraMetadata* out) {
    camera_metadata_t* meta = allocate_camera_metadata(320, 65536);
    if (!meta) {
        return;
    }

    std::vector<int32_t> char_keys;
    char_keys.reserve(128);
    auto putEntry = [&](uint32_t tag, const void* data, size_t count) {
        if (add_camera_metadata_entry(meta, tag, data, count) == 0) {
            char_keys.push_back(static_cast<int32_t>(tag));
        }
    };

    uint8_t hw_level = chars.hardware_level;
    putEntry(ANDROID_INFO_SUPPORTED_HARDWARE_LEVEL, &hw_level, 1);

    uint8_t facing = chars.facing_front ? ANDROID_LENS_FACING_FRONT : ANDROID_LENS_FACING_BACK;
    putEntry(ANDROID_LENS_FACING, &facing, 1);

    int32_t orient = chars.sensor_orientation;
    putEntry(ANDROID_SENSOR_ORIENTATION, &orient, 1);

    int32_t active_rect[4] = {0, 0, static_cast<int32_t>(chars.active_array_width),
                              static_cast<int32_t>(chars.active_array_height)};
    putEntry(ANDROID_SENSOR_INFO_ACTIVE_ARRAY_SIZE, active_rect, 4);

    int32_t pre_corr_rect[4] = {static_cast<int32_t>(chars.pre_correction_active_array.x),
                                static_cast<int32_t>(chars.pre_correction_active_array.y),
                                static_cast<int32_t>(chars.pre_correction_active_array.width),
                                static_cast<int32_t>(chars.pre_correction_active_array.height)};
    putEntry(ANDROID_SENSOR_INFO_PRE_CORRECTION_ACTIVE_ARRAY_SIZE, pre_corr_rect, 4);

    int32_t pixel_array[2] = {static_cast<int32_t>(chars.default_pixel_array_width),
                              static_cast<int32_t>(chars.default_pixel_array_height)};
    putEntry(ANDROID_SENSOR_INFO_PIXEL_ARRAY_SIZE, pixel_array, 2);

    if (chars.supports_ultra_high_res) {
        int32_t mr_active_rect[4] = {0, 0, static_cast<int32_t>(chars.max_res_active_array_width),
                                     static_cast<int32_t>(chars.max_res_active_array_height)};
        putEntry(ANDROID_SENSOR_INFO_ACTIVE_ARRAY_SIZE_MAXIMUM_RESOLUTION, mr_active_rect, 4);

        int32_t mr_pre_corr[4] = {
            static_cast<int32_t>(chars.max_res_pre_correction_active_array.x),
            static_cast<int32_t>(chars.max_res_pre_correction_active_array.y),
            static_cast<int32_t>(chars.max_res_pre_correction_active_array.width),
            static_cast<int32_t>(chars.max_res_pre_correction_active_array.height)};
        putEntry(ANDROID_SENSOR_INFO_PRE_CORRECTION_ACTIVE_ARRAY_SIZE_MAXIMUM_RESOLUTION,
                 mr_pre_corr, 4);

        int32_t mr_pixel_array[2] = {static_cast<int32_t>(chars.max_res_pixel_array_width),
                                     static_cast<int32_t>(chars.max_res_pixel_array_height)};
        putEntry(ANDROID_SENSOR_INFO_PIXEL_ARRAY_SIZE_MAXIMUM_RESOLUTION, mr_pixel_array, 2);

        int32_t binning[2] = {chars.binning_factor[0], chars.binning_factor[1]};
        putEntry(ANDROID_SENSOR_INFO_BINNING_FACTOR, binning, 2);
    }

    uint8_t cfa = mapCfaToAndroid(chars.color_filter_arrangement);
    putEntry(ANDROID_SENSOR_INFO_COLOR_FILTER_ARRANGEMENT, &cfa, 1);

    float phys_size[2] = {chars.physical_width_mm, chars.physical_height_mm};
    putEntry(ANDROID_SENSOR_INFO_PHYSICAL_SIZE, phys_size, 2);

    putEntry(ANDROID_LENS_INFO_AVAILABLE_FOCAL_LENGTHS, &chars.focal_length_mm, 1);
    putEntry(ANDROID_LENS_INFO_AVAILABLE_APERTURES, &chars.aperture_f, 1);
    putEntry(ANDROID_LENS_INFO_MINIMUM_FOCUS_DISTANCE, &chars.min_focus_distance, 1);
    putEntry(ANDROID_LENS_INFO_HYPERFOCAL_DISTANCE, &chars.hyperfocal_distance, 1);
    uint8_t focus_cal = ANDROID_LENS_INFO_FOCUS_DISTANCE_CALIBRATION_APPROXIMATE;
    putEntry(ANDROID_LENS_INFO_FOCUS_DISTANCE_CALIBRATION, &focus_cal, 1);
    if (!chars.available_ois_modes.empty()) {
        putEntry(ANDROID_LENS_INFO_AVAILABLE_OPTICAL_STABILIZATION,
                 chars.available_ois_modes.data(), chars.available_ois_modes.size());
    }
    uint8_t flash_avail = chars.has_flash_unit ? ANDROID_FLASH_INFO_AVAILABLE_TRUE
                                               : ANDROID_FLASH_INFO_AVAILABLE_FALSE;
    putEntry(ANDROID_FLASH_INFO_AVAILABLE, &flash_avail, 1);
    if (chars.has_flash_unit) {
        int32_t torch_max = 1;
        int32_t torch_def = 1;
        putEntry(ANDROID_FLASH_INFO_STRENGTH_MAXIMUM_LEVEL, &torch_max, 1);
        putEntry(ANDROID_FLASH_INFO_STRENGTH_DEFAULT_LEVEL, &torch_def, 1);
    }

    putEntry(ANDROID_SENSOR_BLACK_LEVEL_PATTERN, chars.black_level_pattern.data(), 4);
    putEntry(ANDROID_SENSOR_INFO_WHITE_LEVEL, &chars.white_level, 1);

    uint8_t ts_src = ANDROID_SENSOR_INFO_TIMESTAMP_SOURCE_REALTIME;
    putEntry(ANDROID_SENSOR_INFO_TIMESTAMP_SOURCE, &ts_src, 1);
    uint8_t readout_ts = ANDROID_SENSOR_READOUT_TIMESTAMP_NOT_SUPPORTED;
    putEntry(ANDROID_SENSOR_READOUT_TIMESTAMP, &readout_ts, 1);

    int32_t iso_range[2] = {chars.iso_min, chars.iso_max};
    putEntry(ANDROID_SENSOR_INFO_SENSITIVITY_RANGE, iso_range, 2);
    int32_t max_analog_iso = chars.max_analog_sensitivity;
    putEntry(ANDROID_SENSOR_MAX_ANALOG_SENSITIVITY, &max_analog_iso, 1);

    int64_t exp_range[2] = {chars.exposure_min_ns, chars.exposure_max_ns};
    putEntry(ANDROID_SENSOR_INFO_EXPOSURE_TIME_RANGE, exp_range, 2);
    int64_t max_frame_dur = chars.max_frame_duration_ns;
    putEntry(ANDROID_SENSOR_INFO_MAX_FRAME_DURATION, &max_frame_dur, 1);

    putEntry(ANDROID_REQUEST_AVAILABLE_CAPABILITIES, chars.available_capabilities.data(),
             chars.available_capabilities.size());
    int32_t max_out_streams[3] = {1, 3, 1};
    putEntry(ANDROID_REQUEST_MAX_NUM_OUTPUT_STREAMS, max_out_streams, 3);

    uint8_t ctrl_modes[] = {ANDROID_CONTROL_MODE_OFF, ANDROID_CONTROL_MODE_AUTO,
                            ANDROID_CONTROL_MODE_USE_SCENE_MODE};
    putEntry(ANDROID_CONTROL_AVAILABLE_MODES, ctrl_modes, 3);
    if (!chars.available_scene_modes.empty()) {
        putEntry(ANDROID_CONTROL_AVAILABLE_SCENE_MODES, chars.available_scene_modes.data(),
                 chars.available_scene_modes.size());
    } else {
        uint8_t fallback_scene = ANDROID_CONTROL_SCENE_MODE_DISABLED;
        putEntry(ANDROID_CONTROL_AVAILABLE_SCENE_MODES, &fallback_scene, 1);
    }
    uint8_t nr_modes[] = {ANDROID_NOISE_REDUCTION_MODE_OFF, ANDROID_NOISE_REDUCTION_MODE_FAST,
                          ANDROID_NOISE_REDUCTION_MODE_HIGH_QUALITY};
    putEntry(ANDROID_NOISE_REDUCTION_AVAILABLE_NOISE_REDUCTION_MODES, nr_modes, 3);
    uint8_t edge_modes[] = {ANDROID_EDGE_MODE_OFF, ANDROID_EDGE_MODE_FAST,
                            ANDROID_EDGE_MODE_HIGH_QUALITY};
    putEntry(ANDROID_EDGE_AVAILABLE_EDGE_MODES, edge_modes, 3);

    std::vector<uint8_t> ae_modes = {ANDROID_CONTROL_AE_MODE_OFF, ANDROID_CONTROL_AE_MODE_ON};
    if (chars.has_flash_unit) {
        ae_modes.push_back(ANDROID_CONTROL_AE_MODE_ON_AUTO_FLASH);
        ae_modes.push_back(ANDROID_CONTROL_AE_MODE_ON_ALWAYS_FLASH);
    }
    putEntry(ANDROID_CONTROL_AE_AVAILABLE_MODES, ae_modes.data(), ae_modes.size());

    uint8_t antibanding_modes[] = {
        ANDROID_CONTROL_AE_ANTIBANDING_MODE_OFF,
        ANDROID_CONTROL_AE_ANTIBANDING_MODE_50HZ,
        ANDROID_CONTROL_AE_ANTIBANDING_MODE_60HZ,
        ANDROID_CONTROL_AE_ANTIBANDING_MODE_AUTO,
    };
    putEntry(ANDROID_CONTROL_AE_AVAILABLE_ANTIBANDING_MODES, antibanding_modes, 4);

    int32_t ae_comp_range[2] = {OpenCameraProviderService::kAeCompensationMin,
                                OpenCameraProviderService::kAeCompensationMax};
    putEntry(ANDROID_CONTROL_AE_COMPENSATION_RANGE, ae_comp_range, 2);
    camera_metadata_rational_t ae_comp_step = {OpenCameraProviderService::kAeCompensationStepNum,
                                               OpenCameraProviderService::kAeCompensationStepDen};
    putEntry(ANDROID_CONTROL_AE_COMPENSATION_STEP, &ae_comp_step, 1);

    int32_t max_regions[3] = {chars.max_regions_ae, chars.max_regions_awb, chars.max_regions_af};
    putEntry(ANDROID_CONTROL_MAX_REGIONS, max_regions, 3);

    uint8_t ae_lock_avail = ANDROID_CONTROL_AE_LOCK_AVAILABLE_TRUE;
    uint8_t awb_lock_avail = ANDROID_CONTROL_AWB_LOCK_AVAILABLE_TRUE;
    putEntry(ANDROID_CONTROL_AE_LOCK_AVAILABLE, &ae_lock_avail, 1);
    putEntry(ANDROID_CONTROL_AWB_LOCK_AVAILABLE, &awb_lock_avail, 1);

    std::vector<int32_t> fps_flat;
    fps_flat.reserve(chars.available_ae_fps_ranges.size() * 2U);
    for (const auto& r : chars.available_ae_fps_ranges) {
        fps_flat.push_back(r[0]);
        fps_flat.push_back(r[1]);
    }
    if (!fps_flat.empty()) {
        putEntry(ANDROID_CONTROL_AE_AVAILABLE_TARGET_FPS_RANGES, fps_flat.data(), fps_flat.size());
    }
    uint8_t af_modes[] = {
        ANDROID_CONTROL_AF_MODE_OFF,
        ANDROID_CONTROL_AF_MODE_AUTO,
        ANDROID_CONTROL_AF_MODE_MACRO,
        ANDROID_CONTROL_AF_MODE_CONTINUOUS_VIDEO,
        ANDROID_CONTROL_AF_MODE_CONTINUOUS_PICTURE,
    };
    putEntry(ANDROID_CONTROL_AF_AVAILABLE_MODES, af_modes, 5);
    uint8_t awb_modes[] = {ANDROID_CONTROL_AWB_MODE_OFF, ANDROID_CONTROL_AWB_MODE_AUTO};
    putEntry(ANDROID_CONTROL_AWB_AVAILABLE_MODES, awb_modes, 2);
    if (!chars.available_video_stabilization_modes.empty()) {
        putEntry(ANDROID_CONTROL_AVAILABLE_VIDEO_STABILIZATION_MODES,
                 chars.available_video_stabilization_modes.data(),
                 chars.available_video_stabilization_modes.size());
    }

    uint8_t pipe_depth = 4;
    putEntry(ANDROID_REQUEST_PIPELINE_MAX_DEPTH, &pipe_depth, 1);
    int32_t partial_cnt = 1;
    putEntry(ANDROID_REQUEST_PARTIAL_RESULT_COUNT, &partial_cnt, 1);
    int32_t sync_lat = 2;
    putEntry(ANDROID_SYNC_MAX_LATENCY, &sync_lat, 1);
    putEntry(ANDROID_SCALER_AVAILABLE_MAX_DIGITAL_ZOOM, &chars.max_digital_zoom, 1);
    float zoom_ratio_range[2] = {1.0f, std::max(1.0f, chars.max_digital_zoom)};
    putEntry(ANDROID_CONTROL_ZOOM_RATIO_RANGE, zoom_ratio_range, 2);
    uint8_t crop_type = ANDROID_SCALER_CROPPING_TYPE_FREEFORM;
    putEntry(ANDROID_SCALER_CROPPING_TYPE, &crop_type, 1);

    int32_t max_faces = 0;
    putEntry(ANDROID_STATISTICS_INFO_MAX_FACE_COUNT, &max_faces, 1);
    uint8_t face_modes[] = {ANDROID_STATISTICS_FACE_DETECT_MODE_OFF};
    putEntry(ANDROID_STATISTICS_INFO_AVAILABLE_FACE_DETECT_MODES, face_modes, 1);
    int32_t lsc_size[2] = {static_cast<int32_t>(chars.lsc_map_width),
                           static_cast<int32_t>(chars.lsc_map_height)};
    putEntry(ANDROID_LENS_INFO_SHADING_MAP_SIZE, lsc_size, 2);
    uint8_t lsc_map_modes[] = {ANDROID_STATISTICS_LENS_SHADING_MAP_MODE_OFF,
                               ANDROID_STATISTICS_LENS_SHADING_MAP_MODE_ON};
    putEntry(ANDROID_STATISTICS_INFO_AVAILABLE_LENS_SHADING_MAP_MODES, lsc_map_modes, 2);

    int32_t max_tonemap_pts = static_cast<int32_t>(chars.tonemap_max_curve_points);
    putEntry(ANDROID_TONEMAP_MAX_CURVE_POINTS, &max_tonemap_pts, 1);
    uint8_t tonemap_modes[] = {ANDROID_TONEMAP_MODE_CONTRAST_CURVE, ANDROID_TONEMAP_MODE_FAST,
                               ANDROID_TONEMAP_MODE_HIGH_QUALITY};
    putEntry(ANDROID_TONEMAP_AVAILABLE_TONE_MAP_MODES, tonemap_modes, 3);

    uint8_t ref_illum1 = ANDROID_SENSOR_REFERENCE_ILLUMINANT1_STANDARD_A;
    uint8_t ref_illum2 = ANDROID_SENSOR_REFERENCE_ILLUMINANT1_D65;
    putEntry(ANDROID_SENSOR_REFERENCE_ILLUMINANT1, &ref_illum1, 1);
    putEntry(ANDROID_SENSOR_REFERENCE_ILLUMINANT2, &ref_illum2, 1);

    camera_metadata_rational_t rat_mat[9];
    toRationalMatrix3x3(chars.color_matrix1, rat_mat);
    putEntry(ANDROID_SENSOR_COLOR_TRANSFORM1, rat_mat, 9);
    toRationalMatrix3x3(chars.color_matrix2, rat_mat);
    putEntry(ANDROID_SENSOR_COLOR_TRANSFORM2, rat_mat, 9);
    toRationalMatrix3x3(chars.calibration_transform1, rat_mat);
    putEntry(ANDROID_SENSOR_CALIBRATION_TRANSFORM1, rat_mat, 9);
    toRationalMatrix3x3(chars.calibration_transform2, rat_mat);
    putEntry(ANDROID_SENSOR_CALIBRATION_TRANSFORM2, rat_mat, 9);
    toRationalMatrix3x3(chars.forward_matrix1, rat_mat);
    putEntry(ANDROID_SENSOR_FORWARD_MATRIX1, rat_mat, 9);
    toRationalMatrix3x3(chars.forward_matrix2, rat_mat);
    putEntry(ANDROID_SENSOR_FORWARD_MATRIX2, rat_mat, 9);

    auto appendScalerStreams = [&](const std::vector<StaticStreamEntry>& list, uint32_t cfg_tag,
                                   uint32_t min_tag, uint32_t stall_tag, int32_t out_dir) {
        std::vector<int32_t> cfgs;
        std::vector<int64_t> mins;
        std::vector<int64_t> stalls;
        for (const auto& s : list) {
            if (s.format == StreamFormat::JpegR) {
                continue;
            }
            int32_t fmt = static_cast<int32_t>(s.format);
            cfgs.push_back(fmt);
            cfgs.push_back(static_cast<int32_t>(s.width));
            cfgs.push_back(static_cast<int32_t>(s.height));
            cfgs.push_back(out_dir);

            mins.push_back(fmt);
            mins.push_back(static_cast<int64_t>(s.width));
            mins.push_back(static_cast<int64_t>(s.height));
            mins.push_back(static_cast<int64_t>(s.min_frame_duration_ns));

            stalls.push_back(fmt);
            stalls.push_back(static_cast<int64_t>(s.width));
            stalls.push_back(static_cast<int64_t>(s.height));
            stalls.push_back(static_cast<int64_t>(s.stall_duration_ns));
        }
        if (!cfgs.empty()) {
            putEntry(cfg_tag, cfgs.data(), cfgs.size());
            putEntry(min_tag, mins.data(), mins.size());
            putEntry(stall_tag, stalls.data(), stalls.size());
        }
    };

    auto appendJpegRStreams = [&](const std::vector<StaticStreamEntry>& list, uint32_t cfg_tag,
                                  uint32_t min_tag, uint32_t stall_tag, int32_t out_dir) {
        std::vector<int32_t> cfgs;
        std::vector<int64_t> mins;
        std::vector<int64_t> stalls;
        for (const auto& s : list) {
            cfgs.push_back(kHalPixelFormatBlob);
            cfgs.push_back(static_cast<int32_t>(s.width));
            cfgs.push_back(static_cast<int32_t>(s.height));
            cfgs.push_back(out_dir);

            mins.push_back(kHalPixelFormatBlob);
            mins.push_back(static_cast<int64_t>(s.width));
            mins.push_back(static_cast<int64_t>(s.height));
            mins.push_back(static_cast<int64_t>(s.min_frame_duration_ns));

            stalls.push_back(kHalPixelFormatBlob);
            stalls.push_back(static_cast<int64_t>(s.width));
            stalls.push_back(static_cast<int64_t>(s.height));
            stalls.push_back(static_cast<int64_t>(s.stall_duration_ns));
        }
        if (!cfgs.empty()) {
            putEntry(cfg_tag, cfgs.data(), cfgs.size());
            putEntry(min_tag, mins.data(), mins.size());
            putEntry(stall_tag, stalls.data(), stalls.size());
        }
    };

    appendScalerStreams(chars.default_streams, ANDROID_SCALER_AVAILABLE_STREAM_CONFIGURATIONS,
                        ANDROID_SCALER_AVAILABLE_MIN_FRAME_DURATIONS,
                        ANDROID_SCALER_AVAILABLE_STALL_DURATIONS,
                        ANDROID_SCALER_AVAILABLE_STREAM_CONFIGURATIONS_OUTPUT);
    if (chars.supports_ultra_hdr && !chars.jpegr_streams.empty()) {
        appendJpegRStreams(chars.jpegr_streams, ANDROID_JPEGR_AVAILABLE_JPEG_R_STREAM_CONFIGURATIONS,
                           ANDROID_JPEGR_AVAILABLE_JPEG_R_MIN_FRAME_DURATIONS,
                           ANDROID_JPEGR_AVAILABLE_JPEG_R_STALL_DURATIONS,
                           ANDROID_JPEGR_AVAILABLE_JPEG_R_STREAM_CONFIGURATIONS_OUTPUT);
    }
    if (chars.supports_ultra_high_res && !chars.max_res_streams.empty()) {
        appendScalerStreams(
            chars.max_res_streams, ANDROID_SCALER_AVAILABLE_STREAM_CONFIGURATIONS_MAXIMUM_RESOLUTION,
            ANDROID_SCALER_AVAILABLE_MIN_FRAME_DURATIONS_MAXIMUM_RESOLUTION,
            ANDROID_SCALER_AVAILABLE_STALL_DURATIONS_MAXIMUM_RESOLUTION,
            ANDROID_SCALER_AVAILABLE_STREAM_CONFIGURATIONS_MAXIMUM_RESOLUTION_OUTPUT);
        if (chars.supports_ultra_hdr && !chars.max_res_jpegr_streams.empty()) {
            appendJpegRStreams(
                chars.max_res_jpegr_streams,
                ANDROID_JPEGR_AVAILABLE_JPEG_R_STREAM_CONFIGURATIONS_MAXIMUM_RESOLUTION,
                ANDROID_JPEGR_AVAILABLE_JPEG_R_MIN_FRAME_DURATIONS_MAXIMUM_RESOLUTION,
                ANDROID_JPEGR_AVAILABLE_JPEG_R_STALL_DURATIONS_MAXIMUM_RESOLUTION,
                ANDROID_JPEGR_AVAILABLE_JPEG_R_STREAM_CONFIGURATIONS_MAXIMUM_RESOLUTION_OUTPUT);
        }
    }

    if (!chars.available_stream_use_cases.empty()) {
        std::vector<int64_t> use_cases;
        use_cases.reserve(chars.available_stream_use_cases.size());
        for (StreamUseCase uc : chars.available_stream_use_cases) {
            use_cases.push_back(static_cast<int64_t>(uc));
        }
        putEntry(ANDROID_SCALER_AVAILABLE_STREAM_USE_CASES, use_cases.data(), use_cases.size());
    }

    int32_t jpeg_max_size = static_cast<int32_t>(defaultJpegMaxSizeBytes(chars));
    putEntry(ANDROID_JPEG_MAX_SIZE, &jpeg_max_size, 1);
    int32_t thumb_sizes[4] = {0, 0, 320, 240};
    putEntry(ANDROID_JPEG_AVAILABLE_THUMBNAIL_SIZES, thumb_sizes, 4);

    std::vector<int32_t> req_keys = {
        ANDROID_CONTROL_MODE,
        ANDROID_CONTROL_CAPTURE_INTENT,
        ANDROID_CONTROL_SCENE_MODE,
        ANDROID_CONTROL_AE_MODE,
        ANDROID_CONTROL_AE_ANTIBANDING_MODE,
        ANDROID_CONTROL_AE_EXPOSURE_COMPENSATION,
        ANDROID_CONTROL_AE_LOCK,
        ANDROID_CONTROL_AE_PRECAPTURE_TRIGGER,
        ANDROID_CONTROL_AE_REGIONS,
        ANDROID_CONTROL_AE_TARGET_FPS_RANGE,
        ANDROID_CONTROL_AF_MODE,
        ANDROID_CONTROL_AF_REGIONS,
        ANDROID_CONTROL_AF_TRIGGER,
        ANDROID_CONTROL_AWB_MODE,
        ANDROID_CONTROL_AWB_LOCK,
        ANDROID_CONTROL_VIDEO_STABILIZATION_MODE,
        ANDROID_CONTROL_ZOOM_RATIO,
        ANDROID_SCALER_CROP_REGION,
        ANDROID_FLASH_MODE,
        ANDROID_LENS_OPTICAL_STABILIZATION_MODE,
        ANDROID_LENS_FOCUS_DISTANCE,
        ANDROID_SENSOR_EXPOSURE_TIME,
        ANDROID_SENSOR_FRAME_DURATION,
        ANDROID_SENSOR_SENSITIVITY,
        ANDROID_STATISTICS_FACE_DETECT_MODE,
        ANDROID_STATISTICS_LENS_SHADING_MAP_MODE,
        ANDROID_TONEMAP_MODE,
        ANDROID_TONEMAP_CURVE_RED,
        ANDROID_TONEMAP_CURVE_GREEN,
        ANDROID_TONEMAP_CURVE_BLUE,
        ANDROID_COLOR_CORRECTION_MODE,
        ANDROID_COLOR_CORRECTION_TRANSFORM,
        ANDROID_COLOR_CORRECTION_GAINS,
        ANDROID_NOISE_REDUCTION_MODE,
        ANDROID_EDGE_MODE,
        ANDROID_JPEG_ORIENTATION,
        ANDROID_JPEG_QUALITY,
    };
    std::vector<int32_t> res_keys = {
        ANDROID_SENSOR_TIMESTAMP,
        ANDROID_SENSOR_EXPOSURE_TIME,
        ANDROID_SENSOR_FRAME_DURATION,
        ANDROID_SENSOR_ROLLING_SHUTTER_SKEW,
        ANDROID_SENSOR_SENSITIVITY,
        ANDROID_SENSOR_NEUTRAL_COLOR_POINT,
        ANDROID_SENSOR_NOISE_PROFILE,
        ANDROID_SENSOR_DYNAMIC_BLACK_LEVEL,
        ANDROID_CONTROL_MODE,
        ANDROID_CONTROL_CAPTURE_INTENT,
        ANDROID_CONTROL_SCENE_MODE,
        ANDROID_CONTROL_AE_MODE,
        ANDROID_CONTROL_AE_ANTIBANDING_MODE,
        ANDROID_CONTROL_AE_EXPOSURE_COMPENSATION,
        ANDROID_CONTROL_AE_LOCK,
        ANDROID_CONTROL_AE_PRECAPTURE_TRIGGER,
        ANDROID_CONTROL_AE_REGIONS,
        ANDROID_CONTROL_AE_TARGET_FPS_RANGE,
        ANDROID_CONTROL_AE_STATE,
        ANDROID_CONTROL_AF_MODE,
        ANDROID_CONTROL_AF_REGIONS,
        ANDROID_CONTROL_AF_STATE,
        ANDROID_CONTROL_AWB_MODE,
        ANDROID_CONTROL_AWB_LOCK,
        ANDROID_CONTROL_AWB_STATE,
        ANDROID_CONTROL_VIDEO_STABILIZATION_MODE,
        ANDROID_CONTROL_ZOOM_RATIO,
        ANDROID_SCALER_CROP_REGION,
        ANDROID_LENS_OPTICAL_STABILIZATION_MODE,
        ANDROID_LENS_FOCUS_DISTANCE,
        ANDROID_LENS_STATE,
        ANDROID_FLASH_MODE,
        ANDROID_FLASH_STATE,
        ANDROID_STATISTICS_LENS_SHADING_MAP_MODE,
        ANDROID_STATISTICS_LENS_SHADING_MAP,
        ANDROID_TONEMAP_MODE,
        ANDROID_TONEMAP_CURVE_RED,
        ANDROID_TONEMAP_CURVE_GREEN,
        ANDROID_TONEMAP_CURVE_BLUE,
        ANDROID_COLOR_CORRECTION_MODE,
        ANDROID_COLOR_CORRECTION_TRANSFORM,
        ANDROID_COLOR_CORRECTION_GAINS,
        ANDROID_NOISE_REDUCTION_MODE,
        ANDROID_EDGE_MODE,
        ANDROID_JPEG_ORIENTATION,
        ANDROID_JPEG_QUALITY,
    };
    if (chars.supports_ultra_high_res) {
        req_keys.push_back(ANDROID_SENSOR_PIXEL_MODE);
        res_keys.push_back(ANDROID_SENSOR_PIXEL_MODE);
    }

    putEntry(ANDROID_REQUEST_AVAILABLE_REQUEST_KEYS, req_keys.data(), req_keys.size());
    putEntry(ANDROID_REQUEST_AVAILABLE_RESULT_KEYS, res_keys.data(), res_keys.size());
    std::vector<int32_t> session_keys;
    for (SessionParamKey key : OpenCameraProviderService::availableSessionParamKeys()) {
        switch (key) {
            case SessionParamKey::AeTargetFpsRange:
                session_keys.push_back(ANDROID_CONTROL_AE_TARGET_FPS_RANGE);
                break;
            case SessionParamKey::VideoStabilizationMode:
                session_keys.push_back(ANDROID_CONTROL_VIDEO_STABILIZATION_MODE);
                break;
        }
    }
    putEntry(ANDROID_REQUEST_AVAILABLE_SESSION_KEYS, session_keys.data(), session_keys.size());
    char_keys.push_back(static_cast<int32_t>(ANDROID_REQUEST_AVAILABLE_CHARACTERISTICS_KEYS));
    add_camera_metadata_entry(meta, ANDROID_REQUEST_AVAILABLE_CHARACTERISTICS_KEYS, char_keys.data(),
                              char_keys.size());

    sort_camera_metadata(meta);
    size_t bytes = get_camera_metadata_size(meta);
    out->metadata.resize(bytes);
    std::memcpy(out->metadata.data(), meta, bytes);
    free_camera_metadata(meta);
}

void applyRequestMetadata(const std::vector<uint8_t>& raw_bytes, int32_t iso_base,
                          uint32_t active_w, uint32_t active_h, uint32_t max_res_active_w,
                          uint32_t max_res_active_h, CaptureRequest* req) {
    if (!req || raw_bytes.size() < 16U) {
        return;
    }
    const camera_metadata_t* meta = reinterpret_cast<const camera_metadata_t*>(raw_bytes.data());
    size_t expected_size = raw_bytes.size();
    if (validate_camera_metadata_structure(meta, &expected_size) != 0) {
        return;
    }
    camera_metadata_ro_entry_t entry{};
    if (find_camera_metadata_ro_entry(meta, ANDROID_SENSOR_PIXEL_MODE, &entry) == 0 &&
        entry.type == TYPE_BYTE && entry.count >= 1) {
        req->request_max_resolution =
            (entry.data.u8[0] == ANDROID_SENSOR_PIXEL_MODE_MAXIMUM_RESOLUTION);
    }
    if (find_camera_metadata_ro_entry(meta, ANDROID_CONTROL_MODE, &entry) == 0 &&
        entry.type == TYPE_BYTE && entry.count >= 1 && entry.data.u8[0] < 128U) {
        req->android_control_mode = static_cast<int8_t>(entry.data.u8[0]);
    }
    if (find_camera_metadata_ro_entry(meta, ANDROID_CONTROL_CAPTURE_INTENT, &entry) == 0 &&
        entry.type == TYPE_BYTE && entry.count >= 1) {
        uint8_t intent = entry.data.u8[0];
        req->android_capture_intent = intent;
        req->is_still_capture = (intent == ANDROID_CONTROL_CAPTURE_INTENT_STILL_CAPTURE ||
                                 intent == ANDROID_CONTROL_CAPTURE_INTENT_VIDEO_SNAPSHOT);
    }
    if (find_camera_metadata_ro_entry(meta, ANDROID_CONTROL_SCENE_MODE, &entry) == 0 &&
        entry.type == TYPE_BYTE && entry.count >= 1) {
        req->android_scene_mode = entry.data.u8[0];
    }
    const bool scene_active =
        (req->android_control_mode == static_cast<int8_t>(ANDROID_CONTROL_MODE_USE_SCENE_MODE)) ||
        (req->android_control_mode < 0 &&
         req->android_scene_mode != ANDROID_CONTROL_SCENE_MODE_DISABLED);
    if (scene_active && req->android_scene_mode == ANDROID_CONTROL_SCENE_MODE_HDR) {
        req->enable_hdr_plus = true;
        req->hdr_burst_frames = 4U;
    } else if (scene_active && req->android_scene_mode == ANDROID_CONTROL_SCENE_MODE_NIGHT) {
        req->enable_hdr_plus = true;
        req->hdr_burst_frames = 8U;
    } else {
        req->enable_hdr_plus = false;
    }
    if (find_camera_metadata_ro_entry(meta, ANDROID_NOISE_REDUCTION_MODE, &entry) == 0 &&
        entry.type == TYPE_BYTE && entry.count >= 1 && entry.data.u8[0] < 128U) {
        req->android_noise_reduction_mode = static_cast<int8_t>(entry.data.u8[0]);
    }
    if (find_camera_metadata_ro_entry(meta, ANDROID_EDGE_MODE, &entry) == 0 &&
        entry.type == TYPE_BYTE && entry.count >= 1 && entry.data.u8[0] < 128U) {
        req->android_edge_mode = static_cast<int8_t>(entry.data.u8[0]);
    }
    if (find_camera_metadata_ro_entry(meta, ANDROID_CONTROL_AF_MODE, &entry) == 0 &&
        entry.type == TYPE_BYTE && entry.count >= 1) {
        req->af_mode = mapAndroidAfMode(entry.data.u8[0]);
    }
    if (find_camera_metadata_ro_entry(meta, ANDROID_CONTROL_AF_TRIGGER, &entry) == 0 &&
        entry.type == TYPE_BYTE && entry.count >= 1) {
        req->af_trigger = (entry.data.u8[0] == ANDROID_CONTROL_AF_TRIGGER_START);
        req->af_trigger_cancel = (entry.data.u8[0] == ANDROID_CONTROL_AF_TRIGGER_CANCEL);
    }
    if (find_camera_metadata_ro_entry(meta, ANDROID_CONTROL_AF_REGIONS, &entry) == 0 &&
        entry.type == TYPE_INT32 && entry.count >= 5) {
        const std::array<int32_t, 5> region = {
            entry.data.i32[0], entry.data.i32[1], entry.data.i32[2],
            entry.data.i32[3], entry.data.i32[4],
        };
        std::array<float, 4> roi_norm{};
        std::array<int32_t, 5> clamped_region{};
        if (OpenCameraProviderService::normalizeAfRegion(
                region, req->request_max_resolution, active_w, active_h, max_res_active_w,
                max_res_active_h, &roi_norm, &clamped_region)) {
            req->has_af_roi = true;
            req->af_roi_norm = roi_norm;
            req->android_af_region = clamped_region;
        } else {
            req->has_af_roi = false;
            req->android_af_region = {0, 0, 0, 0, 0};
        }
    }
    if (find_camera_metadata_ro_entry(meta, ANDROID_CONTROL_AE_MODE, &entry) == 0 &&
        entry.type == TYPE_BYTE && entry.count >= 1 && entry.data.u8[0] < 128U) {
        req->android_ae_mode = static_cast<int8_t>(entry.data.u8[0]);
        req->ae_off = (entry.data.u8[0] == ANDROID_CONTROL_AE_MODE_OFF);
    }
    if (find_camera_metadata_ro_entry(meta, ANDROID_CONTROL_AE_ANTIBANDING_MODE, &entry) == 0 &&
        entry.type == TYPE_BYTE && entry.count >= 1 && entry.data.u8[0] < 128U) {
        req->android_antibanding_mode = static_cast<int8_t>(entry.data.u8[0]);
        if (entry.data.u8[0] == ANDROID_CONTROL_AE_ANTIBANDING_MODE_OFF) {
            req->antiflicker_hz = 0U;
        } else if (entry.data.u8[0] == ANDROID_CONTROL_AE_ANTIBANDING_MODE_60HZ) {
            req->antiflicker_hz = 60U;
        } else if (entry.data.u8[0] == ANDROID_CONTROL_AE_ANTIBANDING_MODE_50HZ) {
            req->antiflicker_hz = 50U;
        } else {
            uint32_t auto_hz = 50U;
#if defined(__ANDROID__)
            char ab_prop[PROP_VALUE_MAX] = {};
            if (__system_property_get("persist.vendor.camera.antibanding_hz", ab_prop) > 0 &&
                std::strcmp(ab_prop, "60") == 0) {
                auto_hz = 60U;
            }
#endif
            req->antiflicker_hz = auto_hz;
        }
    }
    if (find_camera_metadata_ro_entry(meta, ANDROID_CONTROL_AE_TARGET_FPS_RANGE, &entry) == 0 &&
        entry.type == TYPE_INT32 && entry.count >= 2 && entry.data.i32[0] > 0 &&
        entry.data.i32[1] >= entry.data.i32[0]) {
        req->target_fps_min = static_cast<uint32_t>(std::min(entry.data.i32[0], 240));
        req->target_fps_max = static_cast<uint32_t>(std::min(entry.data.i32[1], 240));
    }
    if (find_camera_metadata_ro_entry(meta, ANDROID_CONTROL_AE_EXPOSURE_COMPENSATION, &entry) == 0 &&
        entry.type == TYPE_INT32 && entry.count >= 1) {
        req->ae_exposure_compensation =
            OpenCameraProviderService::clampAeCompensation(entry.data.i32[0]);
    }
    if (find_camera_metadata_ro_entry(meta, ANDROID_CONTROL_AE_REGIONS, &entry) == 0 &&
        entry.type == TYPE_INT32 && entry.count >= 5) {
        const std::array<int32_t, 5> region = {
            entry.data.i32[0], entry.data.i32[1], entry.data.i32[2],
            entry.data.i32[3], entry.data.i32[4],
        };
        std::array<float, 4> roi_norm{};
        std::array<int32_t, 5> clamped_region{};
        if (OpenCameraProviderService::normalizeAfRegion(
                region, req->request_max_resolution, active_w, active_h, max_res_active_w,
                max_res_active_h, &roi_norm, &clamped_region)) {
            req->has_ae_roi = true;
            req->ae_roi_norm = roi_norm;
            req->android_ae_region = clamped_region;
        } else {
            req->has_ae_roi = false;
            req->android_ae_region = {0, 0, 0, 0, 0};
        }
    }
    if (find_camera_metadata_ro_entry(meta, ANDROID_CONTROL_AWB_MODE, &entry) == 0 &&
        entry.type == TYPE_BYTE && entry.count >= 1 && entry.data.u8[0] < 128U) {
        req->android_awb_mode = static_cast<int8_t>(entry.data.u8[0]);
    }
    if (find_camera_metadata_ro_entry(meta, ANDROID_CONTROL_AE_LOCK, &entry) == 0 &&
        entry.type == TYPE_BYTE && entry.count >= 1) {
        req->ae_lock = (entry.data.u8[0] == ANDROID_CONTROL_AE_LOCK_ON);
    }
    if (find_camera_metadata_ro_entry(meta, ANDROID_CONTROL_AE_PRECAPTURE_TRIGGER, &entry) == 0 &&
        entry.type == TYPE_BYTE && entry.count >= 1) {
        req->android_ae_precapture_trigger = entry.data.u8[0];
        req->ae_precapture_start = (entry.data.u8[0] == ANDROID_CONTROL_AE_PRECAPTURE_TRIGGER_START);
        req->ae_precapture_cancel =
            (entry.data.u8[0] == ANDROID_CONTROL_AE_PRECAPTURE_TRIGGER_CANCEL);
    }
    if (find_camera_metadata_ro_entry(meta, ANDROID_CONTROL_AWB_LOCK, &entry) == 0 &&
        entry.type == TYPE_BYTE && entry.count >= 1) {
        req->awb_lock = (entry.data.u8[0] == ANDROID_CONTROL_AWB_LOCK_ON);
    }
    if (find_camera_metadata_ro_entry(meta, ANDROID_LENS_OPTICAL_STABILIZATION_MODE, &entry) == 0 &&
        entry.type == TYPE_BYTE && entry.count >= 1) {
        req->android_ois_mode =
            (entry.data.u8[0] == ANDROID_LENS_OPTICAL_STABILIZATION_MODE_ON) ? 1 : 0;
    }
    if (find_camera_metadata_ro_entry(meta, ANDROID_CONTROL_VIDEO_STABILIZATION_MODE, &entry) ==
            0 &&
        entry.type == TYPE_BYTE && entry.count >= 1) {
        const uint8_t stab_mode = (entry.data.u8[0] <= 2U) ? entry.data.u8[0] : 0U;
        req->android_video_stabilization_mode = static_cast<int8_t>(stab_mode);
        req->enable_video_eis = (stab_mode != ANDROID_CONTROL_VIDEO_STABILIZATION_MODE_OFF);
    }
    if (find_camera_metadata_ro_entry(meta, ANDROID_FLASH_MODE, &entry) == 0 &&
        entry.type == TYPE_BYTE && entry.count >= 1) {
        req->android_flash_mode = entry.data.u8[0];
    }
    if (find_camera_metadata_ro_entry(meta, ANDROID_SENSOR_EXPOSURE_TIME, &entry) == 0 &&
        entry.type == TYPE_INT64 && entry.count >= 1 && entry.data.i64[0] > 0) {
        req->manual_exposure_ns =
            std::min<uint64_t>(static_cast<uint64_t>(entry.data.i64[0]), 60000000000ULL);
    }
    if (find_camera_metadata_ro_entry(meta, ANDROID_SENSOR_FRAME_DURATION, &entry) == 0 &&
        entry.type == TYPE_INT64 && entry.count >= 1 && entry.data.i64[0] > 0) {
        req->manual_frame_duration_ns =
            std::min<uint64_t>(static_cast<uint64_t>(entry.data.i64[0]), 60000000000ULL);
    }
    if (find_camera_metadata_ro_entry(meta, ANDROID_JPEG_ORIENTATION, &entry) == 0 &&
        entry.type == TYPE_INT32 && entry.count >= 1) {
        req->jpeg_orientation = entry.data.i32[0];
    }
    if (find_camera_metadata_ro_entry(meta, ANDROID_JPEG_QUALITY, &entry) == 0 &&
        entry.type == TYPE_BYTE && entry.count >= 1 && entry.data.u8[0] >= 1U) {
        req->jpeg_quality = std::min<uint8_t>(entry.data.u8[0], 100U);
    }
    if (find_camera_metadata_ro_entry(meta, ANDROID_SENSOR_SENSITIVITY, &entry) == 0 &&
        entry.type == TYPE_INT32 && entry.count >= 1 && entry.data.i32[0] > 0) {
        const int32_t clamped_iso = std::min<int32_t>(entry.data.i32[0], 1000000);
        const float gain =
            static_cast<float>(clamped_iso) / static_cast<float>(std::max(iso_base, 1));
        if (std::isfinite(gain) && gain > 0.0f) {
            req->manual_analog_gain = std::clamp(gain, 1.0f, 256.0f);
        }
    }
    if (find_camera_metadata_ro_entry(meta, ANDROID_CONTROL_ZOOM_RATIO, &entry) == 0 &&
        entry.type == TYPE_FLOAT && entry.count >= 1 && std::isfinite(entry.data.f[0]) &&
        entry.data.f[0] >= 1.0f) {
        req->has_zoom_ratio = true;
        req->zoom_ratio = std::clamp(entry.data.f[0], 1.0f, 16.0f);
    }
    if (find_camera_metadata_ro_entry(meta, ANDROID_SCALER_CROP_REGION, &entry) == 0 &&
        entry.type == TYPE_INT32 && entry.count >= 4 && entry.data.i32[2] > 0 &&
        entry.data.i32[3] > 0) {
        req->has_scaler_crop_region = true;
        req->scaler_crop_region = {entry.data.i32[0], entry.data.i32[1], entry.data.i32[2],
                                   entry.data.i32[3]};
    }
    if (find_camera_metadata_ro_entry(meta, ANDROID_LENS_FOCUS_DISTANCE, &entry) == 0 &&
        entry.type == TYPE_FLOAT && entry.count >= 1 && std::isfinite(entry.data.f[0]) &&
        entry.data.f[0] >= 0.0f) {
        req->has_manual_focus_distance = true;
        req->manual_focus_distance = entry.data.f[0];
    }
    if (find_camera_metadata_ro_entry(meta, ANDROID_TONEMAP_MODE, &entry) == 0 &&
        entry.type == TYPE_BYTE && entry.count >= 1 && entry.data.u8[0] < 128U) {
        req->android_tonemap_mode = static_cast<int8_t>(entry.data.u8[0]);
    }
    auto readTonemapCurve = [&](uint32_t tag, std::vector<float>* dst) {
        camera_metadata_ro_entry_t ce{};
        if (find_camera_metadata_ro_entry(meta, tag, &ce) == 0 && ce.type == TYPE_FLOAT &&
            ce.count >= 4U && (ce.count & 1U) == 0U && ce.count <= 256U) {
            dst->assign(ce.data.f, ce.data.f + ce.count);
        }
    };
    readTonemapCurve(ANDROID_TONEMAP_CURVE_RED, &req->tonemap_curve_r);
    readTonemapCurve(ANDROID_TONEMAP_CURVE_GREEN, &req->tonemap_curve_g);
    readTonemapCurve(ANDROID_TONEMAP_CURVE_BLUE, &req->tonemap_curve_b);
    if (find_camera_metadata_ro_entry(meta, ANDROID_COLOR_CORRECTION_MODE, &entry) == 0 &&
        entry.type == TYPE_BYTE && entry.count >= 1 && entry.data.u8[0] < 128U) {
        req->android_color_correction_mode = static_cast<int8_t>(entry.data.u8[0]);
    }
    if (find_camera_metadata_ro_entry(meta, ANDROID_COLOR_CORRECTION_TRANSFORM, &entry) == 0 &&
        entry.type == TYPE_RATIONAL && entry.count >= 9U) {
        Matrix3x3 m{};
        bool valid_mat = true;
        for (size_t i = 0; i < 9U; ++i) {
            if (entry.data.r[i].denominator == 0) {
                valid_mat = false;
                break;
            }
            const float val = static_cast<float>(entry.data.r[i].numerator) /
                              static_cast<float>(entry.data.r[i].denominator);
            if (!std::isfinite(val)) {
                valid_mat = false;
                break;
            }
            m.m[i] = val;
        }
        if (valid_mat) {
            req->has_custom_color_transform = true;
            req->custom_color_transform = m;
        }
    }
    if (find_camera_metadata_ro_entry(meta, ANDROID_COLOR_CORRECTION_GAINS, &entry) == 0 &&
        entry.type == TYPE_FLOAT && entry.count >= 4U) {
        bool valid_g = true;
        std::array<float, 4> gains{};
        for (size_t i = 0; i < 4U; ++i) {
            if (!std::isfinite(entry.data.f[i]) || entry.data.f[i] <= 0.0f) {
                valid_g = false;
                break;
            }
            gains[i] = std::clamp(entry.data.f[i], 0.1f, 16.0f);
        }
        if (valid_g) {
            req->has_custom_color_gains = true;
            req->custom_color_gains = gains;
        }
    }
    if (find_camera_metadata_ro_entry(meta, ANDROID_STATISTICS_LENS_SHADING_MAP_MODE, &entry) ==
            0 &&
        entry.type == TYPE_BYTE && entry.count >= 1) {
        req->request_lsc_map =
            (entry.data.u8[0] == ANDROID_STATISTICS_LENS_SHADING_MAP_MODE_ON);
    }
}

template <typename RetT>
void assignConfigureStreamsRet(RetT* ret, std::vector<ad::HalStream>&& streams) {
    if constexpr (requires { ret->halStreams; }) {
        ret->halStreams = std::move(streams);
    } else if constexpr (requires { ret->results; }) {
        ret->results = std::move(streams);
    }
    if constexpr (requires { ret->useHalBufManager; }) {
        ret->useHalBufManager = false;
    }
}

class OpenCameraDeviceSessionAidl : public ad::BnCameraDeviceSession {
  public:
    OpenCameraDeviceSessionAidl(std::shared_ptr<OpenCameraProviderService> service,
                                std::string aidl_name,
                                std::shared_ptr<CameraSessionCore> session,
                                std::shared_ptr<ad::ICameraDeviceCallback> callback)
        : service_(std::move(service)),
          aidl_name_(std::move(aidl_name)),
          session_(std::move(session)),
          callback_(std::move(callback)),
          req_queue_(1024 * 1024, false),
          res_queue_(1024 * 1024, false),
          chars_(session_ ? session_->characteristics() : StaticCameraCharacteristics{}) {
        if (session_) {
            session_->setAsyncStillDrainSafe(true);
        }
        still_worker_ = std::thread(&OpenCameraDeviceSessionAidl::stillWorkerLoop, this);
        worker_ = std::thread(&OpenCameraDeviceSessionAidl::workerLoop, this);
    }

    ~OpenCameraDeviceSessionAidl() override { close(); }

    ScopedAStatus close() override {
        if (closed_.exchange(true, std::memory_order_acq_rel)) {
            return ScopedAStatus::ok();
        }
        {
            std::lock_guard<std::mutex> slock(still_mu_);
            flushing_.store(true, std::memory_order_release);
        }
        std::shared_ptr<CameraSessionCore> sess_copy;
        {
            std::lock_guard<std::mutex> lock(state_mu_);
            sess_copy = session_;
        }
        if (sess_copy) {
            sess_copy->requestFlushAbort();
        }
        std::deque<QueuedJob> drained;
        {
            std::lock_guard<std::mutex> qlock(queue_mu_);
            stop_worker_ = true;
            drained.swap(pending_jobs_);
        }
        queue_cv_.notify_all();
        idle_cv_.notify_all();
        still_idle_cv_.notify_all();
        if (worker_.joinable()) {
            if (worker_.get_id() == std::this_thread::get_id()) {
                worker_.detach();
            } else {
                worker_.join();
            }
        }
        {
            std::lock_guard<std::mutex> slock(still_mu_);
            stop_still_worker_ = true;
        }
        still_cv_.notify_all();
        still_idle_cv_.notify_all();
        if (still_worker_.joinable()) {
            if (still_worker_.get_id() == std::this_thread::get_id()) {
                still_worker_.detach();
            } else {
                still_worker_.join();
            }
        }
        for (auto& job : drained) {
            deliverRequestError(job);
        }
        {
            std::unique_lock<std::mutex> qlock(queue_mu_);
            flush_cv_.wait(qlock, [this]() { return in_flight_flush_ == 0U; });
        }
        std::shared_ptr<OpenCameraProviderService> svc_copy;
        {
            std::lock_guard<std::mutex> lock(state_mu_);
            clearBufferCacheLocked();
            sess_copy = std::move(session_);
            svc_copy = std::move(service_);
        }
        if (svc_copy) {
            svc_copy->closeSession(aidl_name_);
            if (sess_copy && sess_copy->state() != SessionState::Closed) {
                sess_copy->close();
            }
        } else if (sess_copy) {
            sess_copy->close();
        }
        return ScopedAStatus::ok();
    }

    ScopedAStatus configureStreams(const ad::StreamConfiguration& config,
                                   std::vector<ad::HalStream>* hal_streams) override {
        if (!hal_streams || config.streams.empty() || config.streams.size() > kMaxStreams) {
            return aidlStatus(ac::Status::ILLEGAL_ARGUMENT);
        }
        if (closed_.load(std::memory_order_acquire)) {
            return aidlStatus(ac::Status::CAMERA_DISCONNECTED);
        }
        {
            std::unique_lock<std::mutex> qlock(queue_mu_);
            if (stop_worker_) {
                return aidlStatus(ac::Status::CAMERA_DISCONNECTED);
            }
            if (configuring_) {
                return aidlStatus(ac::Status::INTERNAL_ERROR);
            }
            configuring_ = true;
            idle_cv_.wait(qlock, [this]() {
                return stop_worker_ || (pending_jobs_.empty() && !worker_busy_);
            });
        }
        {
            std::unique_lock<std::mutex> slock(still_mu_);
            still_idle_cv_.wait(slock, [this]() {
                return stop_still_worker_ || (pending_still_jobs_.empty() && !still_busy_);
            });
        }
        struct ConfiguringGuard {
            OpenCameraDeviceSessionAidl* self;
            ~ConfiguringGuard() {
                {
                    std::lock_guard<std::mutex> qlock(self->queue_mu_);
                    self->configuring_ = false;
                }
                self->idle_cv_.notify_all();
            }
        } cfg_guard{this};

        if (closed_.load(std::memory_order_acquire)) {
            return aidlStatus(ac::Status::CAMERA_DISCONNECTED);
        }

        {
            std::lock_guard<std::mutex> lock(state_mu_);
            if (!session_) {
                return aidlStatus(ac::Status::CAMERA_DISCONNECTED);
            }
            uint32_t session_max_fps = 0U;
            if (config.operationMode == ad::StreamConfigurationMode::CONSTRAINED_HIGH_SPEED_MODE) {
                bool all_720p_or_smaller = !config.streams.empty();
                for (const auto& s : config.streams) {
                    if (s.width > 1280 || s.height > 720) {
                        all_720p_or_smaller = false;
                        break;
                    }
                }
                session_max_fps = all_720p_or_smaller ? 120U : 60U;
            }
            bool session_video_eis = false;
            if (config.sessionParams.metadata.size() >= 16U) {
                const camera_metadata_t* sp = reinterpret_cast<const camera_metadata_t*>(
                    config.sessionParams.metadata.data());
                size_t expected_size = config.sessionParams.metadata.size();
                if (validate_camera_metadata_structure(sp, &expected_size) == 0) {
                    camera_metadata_ro_entry_t fps_e{};
                    if (find_camera_metadata_ro_entry(sp, ANDROID_CONTROL_AE_TARGET_FPS_RANGE,
                                                      &fps_e) == 0 &&
                        fps_e.type == TYPE_INT32 && fps_e.count >= 2 && fps_e.data.i32[1] > 0) {
                        session_max_fps =
                            static_cast<uint32_t>(std::min(fps_e.data.i32[1], 240));
                    }
                    camera_metadata_ro_entry_t stab_e{};
                    if (find_camera_metadata_ro_entry(
                            sp, ANDROID_CONTROL_VIDEO_STABILIZATION_MODE, &stab_e) == 0 &&
                        stab_e.type == TYPE_BYTE && stab_e.count >= 1 && stab_e.data.u8[0] != 0U) {
                        session_video_eis = true;
                    }
                }
            }
            const uint32_t jpeg_max_size = defaultJpegMaxSizeBytes(chars_);
            std::vector<StreamConfig> internal;
            internal.reserve(config.streams.size());
            std::vector<ad::HalStream> next_hal_streams;
            next_hal_streams.reserve(config.streams.size());
            std::unordered_map<int32_t, StreamMeta> next_stream_configs;
            for (const auto& s : config.streams) {
                if (s.id < 0 || s.width <= 0 || s.height <= 0) {
                    return aidlStatus(ac::Status::ILLEGAL_ARGUMENT);
                }
                StreamConfig sc;
                sc.stream_id = s.id;
                sc.width = static_cast<uint32_t>(s.width);
                sc.height = static_cast<uint32_t>(s.height);
                sc.format = mapAidlStreamFormat(s);
                sc.use_case = mapAidlUseCase(s);
                sc.max_resolution = isAidlStreamMaxResolution(s, chars_);
                sc.dynamic_range_hlg10 = (static_cast<uint64_t>(s.dynamicRangeProfile) > 1ULL);
                sc.target_max_fps = session_max_fps;
                sc.video_stabilization = session_video_eis;
                internal.push_back(sc);

                ad::HalStream hs;
                hs.id = s.id;
                hs.overrideFormat = (s.format == agc::PixelFormat::IMPLEMENTATION_DEFINED)
                                        ? agc::PixelFormat::YCBCR_420_888
                                        : s.format;
                hs.producerUsage = static_cast<agc::BufferUsage>(
                    static_cast<uint64_t>(agc::BufferUsage::CAMERA_OUTPUT) |
                    static_cast<uint64_t>(agc::BufferUsage::CPU_WRITE_OFTEN));
                hs.consumerUsage = static_cast<agc::BufferUsage>(0);
                if (sc.format == StreamFormat::Blob || sc.format == StreamFormat::JpegR) {
                    hs.maxBuffers = 2;
                } else if (sc.format == StreamFormat::Raw16) {
                    hs.maxBuffers = 3;
                } else if (sc.use_case == StreamUseCase::VideoRecord) {
                    hs.maxBuffers = 5;
                } else {
                    hs.maxBuffers = 4;
                }
                if (static_cast<int32_t>(s.dataSpace) == 0 &&
                    (sc.format == StreamFormat::Ycbcr420888 ||
                     sc.format == StreamFormat::ImplementationDefined)) {
                    hs.overrideDataSpace = static_cast<agc::Dataspace>(
                        sc.use_case == StreamUseCase::VideoRecord ? 0x10c10000 : 0x08c20000);
                } else {
                    hs.overrideDataSpace = s.dataSpace;
                }
                hs.physicalCameraId = "";
                hs.supportOffline = false;
                next_hal_streams.push_back(hs);

                StreamMeta meta;
                meta.config = sc;
                meta.ahwb_format =
                    (sc.format == StreamFormat::Blob || sc.format == StreamFormat::JpegR)
                        ? ahwbFormatForStream(sc.format)
                        : static_cast<uint32_t>(hs.overrideFormat);
                meta.explicit_blob_size = s.bufferSize > 0 ? static_cast<size_t>(s.bufferSize) : 0U;
                meta.blob_buffer_size =
                    s.bufferSize > 0 ? static_cast<uint32_t>(s.bufferSize) : jpeg_max_size;
                meta.jpeg_max_size = jpeg_max_size;
                meta.usage = static_cast<uint64_t>(s.usage) | static_cast<uint64_t>(hs.producerUsage);
                if (!next_stream_configs.emplace(s.id, meta).second) {
                    return aidlStatus(ac::Status::ILLEGAL_ARGUMENT);
                }
            }
            Status cfg_st = session_->configureStreams(internal);
            if (!cfg_st.ok()) {
                return toAidlStatus(cfg_st);
            }
            clearBufferCacheLocked(false);
            stream_configs_ = std::move(next_stream_configs);
            last_settings_.clear();
            has_cached_req_ = false;
            *hal_streams = std::move(next_hal_streams);
        }
        return ScopedAStatus::ok();
    }

    ScopedAStatus configureStreamsV2(const ad::StreamConfiguration& config,
                                     ad::ConfigureStreamsRet* ret) override {
        if (!ret) {
            return aidlStatus(ac::Status::ILLEGAL_ARGUMENT);
        }
        std::vector<ad::HalStream> streams;
        ScopedAStatus st = configureStreams(config, &streams);
        if (!st.isOk()) {
            return st;
        }
        assignConfigureStreamsRet(ret, std::move(streams));
        return ScopedAStatus::ok();
    }

    ScopedAStatus constructDefaultRequestSettings(ad::RequestTemplate tmpl,
                                                  ad::CameraMetadata* metadata) override {
        std::shared_ptr<OpenCameraProviderService> svc_copy;
        {
            std::lock_guard<std::mutex> lock(state_mu_);
            svc_copy = service_;
        }
        if (!metadata || !svc_copy) {
            return aidlStatus(ac::Status::ILLEGAL_ARGUMENT);
        }
        CaptureRequest defaults = svc_copy->buildDefaultRequest(fromAidlTemplate(tmpl));
        serializeDefaultTemplate(defaults, tmpl, metadata);
        return ScopedAStatus::ok();
    }

    ScopedAStatus flush() override {
        {
            std::lock_guard<std::mutex> qlock(queue_mu_);
            if (closed_.load(std::memory_order_acquire) || stop_worker_) {
                return aidlStatus(ac::Status::CAMERA_DISCONNECTED);
            }
            ++in_flight_flush_;
        }
        struct FlushGuard {
            OpenCameraDeviceSessionAidl* self;
            ~FlushGuard() {
                {
                    std::lock_guard<std::mutex> qlock(self->queue_mu_);
                    if (self->in_flight_flush_ > 0U) {
                        --self->in_flight_flush_;
                    }
                    if (self->in_flight_flush_ == 0U &&
                        !self->closed_.load(std::memory_order_acquire)) {
                        self->flushing_.store(false, std::memory_order_release);
                    }
                }
                self->flush_cv_.notify_all();
            }
        } flush_guard{this};

    {
        std::lock_guard<std::mutex> slock(still_mu_);
        flushing_.store(true, std::memory_order_release);
    }
    std::shared_ptr<CameraSessionCore> sess_copy;
    {
        std::lock_guard<std::mutex> lock(state_mu_);
        sess_copy = session_;
    }
    if (!sess_copy) {
        return aidlStatus(ac::Status::CAMERA_DISCONNECTED);
    }
    sess_copy->requestFlushAbort();
    still_idle_cv_.notify_all();

        for (;;) {
            std::deque<QueuedJob> drained;
            {
                std::unique_lock<std::mutex> qlock(queue_mu_);
                drained.swap(pending_jobs_);
                idle_cv_.wait(qlock, [this]() { return !worker_busy_; });
                while (!pending_jobs_.empty()) {
                    drained.push_back(std::move(pending_jobs_.front()));
                    pending_jobs_.pop_front();
                }
            }
            waitForStillDrain();
            for (auto& job : drained) {
                deliverRequestError(job);
            }

            bool done = false;
            {
                std::lock_guard<std::mutex> qlock(queue_mu_);
                std::lock_guard<std::mutex> slock(still_mu_);
                done = pending_jobs_.empty() && !worker_busy_ && pending_still_jobs_.empty() &&
                       !still_busy_;
            }
            if (done) {
                break;
            }
        }
        Status st = sess_copy->flush();
        return toAidlStatus(st);
    }

    ScopedAStatus getCaptureRequestMetadataQueue(MetadataQueueDesc* queue) override {
        if (!queue) {
            return aidlStatus(ac::Status::ILLEGAL_ARGUMENT);
        }
        *queue = req_queue_.dupeDesc();
        return ScopedAStatus::ok();
    }

    ScopedAStatus getCaptureResultMetadataQueue(MetadataQueueDesc* queue) override {
        if (!queue) {
            return aidlStatus(ac::Status::ILLEGAL_ARGUMENT);
        }
        *queue = res_queue_.dupeDesc();
        return ScopedAStatus::ok();
    }

    ScopedAStatus isReconfigurationRequired(const ad::CameraMetadata& old_params,
                                            const ad::CameraMetadata& new_params,
                                            bool* required) override {
        if (!required) {
            return aidlStatus(ac::Status::ILLEGAL_ARGUMENT);
        }
        auto extractFpsTier = [](const ad::CameraMetadata& md) -> int32_t {
            if (md.metadata.size() < 16U) {
                return 0;
            }
            const camera_metadata_t* raw =
                reinterpret_cast<const camera_metadata_t*>(md.metadata.data());
            size_t sz = md.metadata.size();
            if (validate_camera_metadata_structure(raw, &sz) != 0) {
                return 0;
            }
            camera_metadata_ro_entry_t e{};
            if (find_camera_metadata_ro_entry(raw, ANDROID_CONTROL_AE_TARGET_FPS_RANGE, &e) == 0 &&
                e.type == TYPE_INT32 && e.count >= 2 && e.data.i32[1] > 0) {
                const int32_t max_fps = e.data.i32[1];
                if (max_fps > 60) {
                    return 2;
                }
                if (max_fps > 30) {
                    return 1;
                }
            }
            return 0;
        };
        *required = (extractFpsTier(old_params) != extractFpsTier(new_params));
        return ScopedAStatus::ok();
    }

    ScopedAStatus processCaptureRequest(const std::vector<ad::CaptureRequest>& requests,
                                        const std::vector<ad::BufferCache>& caches_to_remove,
                                        int32_t* processed) override {
        if (!processed) {
            return aidlStatus(ac::Status::ILLEGAL_ARGUMENT);
        }
        *processed = 0;
        if (closed_.load(std::memory_order_acquire)) {
            return aidlStatus(ac::Status::CAMERA_DISCONNECTED);
        }
        if (requests.size() > kMaxPendingJobs) {
            return aidlStatus(ac::Status::ILLEGAL_ARGUMENT);
        }
        {
            std::lock_guard<std::mutex> qlock(queue_mu_);
            if (stop_worker_) {
                return aidlStatus(ac::Status::CAMERA_DISCONNECTED);
            }
            if (configuring_) {
                return aidlStatus(ac::Status::INTERNAL_ERROR);
            }
            if (pending_jobs_.size() + requests.size() > kMaxPendingJobs) {
                return aidlStatus(ac::Status::INTERNAL_ERROR);
            }
        }

        std::vector<QueuedJob> to_enqueue;
        to_enqueue.reserve(requests.size());
        auto cleanupJobs = [&]() {
            for (auto& j : to_enqueue) {
                releaseJobResources(j);
            }
            to_enqueue.clear();
            *processed = 0;
        };
        std::vector<uint64_t> evicted_vk_keys;
        std::vector<AHardwareBuffer*> evicted_ahwbs;
        std::shared_ptr<CameraSessionCore> sess_for_evict;
        struct EvictGuard {
            std::shared_ptr<CameraSessionCore>* sess = nullptr;
            std::vector<uint64_t>* keys = nullptr;
            std::vector<AHardwareBuffer*>* ahwbs = nullptr;
            ~EvictGuard() {
                if (sess && *sess && keys) {
                    for (uint64_t k : *keys) {
                        if (k != 0ULL) {
                            (*sess)->invalidateImportedDmabuf(k);
                        }
                    }
                }
                if (ahwbs) {
                    for (AHardwareBuffer* b : *ahwbs) {
                        if (b) {
                            AHardwareBuffer_release(b);
                        }
                    }
                }
            }
        } evict_guard{&sess_for_evict, &evicted_vk_keys, &evicted_ahwbs};
        {
            std::lock_guard<std::mutex> lock(state_mu_);
            if (!session_) {
                return aidlStatus(ac::Status::CAMERA_DISCONNECTED);
            }
            sess_for_evict = session_;
            for (const auto& c : caches_to_remove) {
                if (c.bufferId == 0) {
                    continue;
                }
                BufferKey key{c.streamId, c.bufferId};
                auto it = buffer_cache_.find(key);
                if (it != buffer_cache_.end()) {
                    if (it->second.vk_dmabuf_key != 0ULL) {
                        evicted_vk_keys.push_back(it->second.vk_dmabuf_key);
                    }
                    if (it->second.ahwb) {
                        evicted_ahwbs.push_back(it->second.ahwb);
                    }
                    buffer_cache_.erase(it);
                }
            }

            const int32_t iso_base = chars_.iso_min;
            for (const auto& req : requests) {
                if (req.fmqSettingsSize < 0 || req.outputBuffers.empty() ||
                    req.outputBuffers.size() > kMaxStreams) {
                    cleanupJobs();
                    return aidlStatus(ac::Status::ILLEGAL_ARGUMENT);
                }
                std::vector<uint8_t> settings_bytes;
                if (req.fmqSettingsSize > 0) {
                    const size_t fmq_sz = static_cast<size_t>(req.fmqSettingsSize);
                    if (!req_queue_.isValid() || fmq_sz > kMaxFmqSettingsBytes ||
                        fmq_sz > req_queue_.availableToRead()) {
                        cleanupJobs();
                        return aidlStatus(ac::Status::ILLEGAL_ARGUMENT);
                    }
                    settings_bytes.resize(fmq_sz);
                    if (!req_queue_.read(reinterpret_cast<int8_t*>(settings_bytes.data()),
                                         fmq_sz)) {
                        cleanupJobs();
                        return aidlStatus(ac::Status::INTERNAL_ERROR);
                    }
                } else if (!req.settings.metadata.empty()) {
                    if (req.settings.metadata.size() > kMaxFmqSettingsBytes) {
                        cleanupJobs();
                        return aidlStatus(ac::Status::ILLEGAL_ARGUMENT);
                    }
                    settings_bytes = req.settings.metadata;
                }
                if (!settings_bytes.empty()) {
                    last_settings_ = settings_bytes;
                    has_cached_req_ = false;
                }

                QueuedJob job;
                job.frame_number = req.frameNumber;
                job.iso_base = iso_base;
                bool has_max_res_stream = false;
                for (const auto& ob : req.outputBuffers) {
                    auto sit = stream_configs_.find(ob.streamId);
                    if (sit != stream_configs_.end() && sit->second.config.max_resolution) {
                        has_max_res_stream = true;
                        break;
                    }
                }
                if (!last_settings_.empty()) {
                    if (!has_cached_req_ || cached_req_iso_base_ != iso_base) {
                        cached_req_ = CaptureRequest{};
                        applyRequestMetadata(last_settings_, iso_base, chars_.active_array_width,
                                             chars_.active_array_height,
                                             chars_.max_res_active_array_width,
                                             chars_.max_res_active_array_height, &cached_req_);
                        cached_req_iso_base_ = iso_base;
                        has_cached_req_ = true;
                    }
                    job.internal = cached_req_;
                }
                job.internal.frame_number = static_cast<uint32_t>(req.frameNumber);
                if (has_max_res_stream) {
                    job.internal.request_max_resolution = true;
                }
                job.output_buffers.reserve(req.outputBuffers.size());
                for (const auto& ob : req.outputBuffers) {
                    auto sit = stream_configs_.find(ob.streamId);
                    if (sit == stream_configs_.end()) {
                        releaseJobResources(job);
                        cleanupJobs();
                        return aidlStatus(ac::Status::ILLEGAL_ARGUMENT);
                    }
                    job.internal.output_stream_ids.push_back(ob.streamId);
                    QueuedOutputBuffer qob;
                    qob.stream_id = ob.streamId;
                    qob.buffer_id = ob.bufferId;
                    qob.has_meta = true;
                    qob.meta = sit->second;
                    if (!ob.acquireFence.fds.empty()) {
                        native_handle_t* fnh = ::android::makeFromAidl(ob.acquireFence);
                        if (fnh) {
                            if (fnh->numFds > 0 && fnh->data[0] >= 0) {
                                qob.acquire_fence_fd = ::dup(fnh->data[0]);
                            }
                            native_handle_delete(fnh);
                        }
                    }
                    (void)acquireOutputBufferLocked(ob, sit->second, &qob.ahwb, &qob.dmabuf_bytes,
                                                    &qob.vk_dmabuf_key, &evicted_vk_keys,
                                                    &evicted_ahwbs);
                    job.output_buffers.push_back(std::move(qob));
                }
                to_enqueue.push_back(std::move(job));
            }
        }

        {
            std::lock_guard<std::mutex> qlock(queue_mu_);
            if (stop_worker_) {
                cleanupJobs();
                return aidlStatus(ac::Status::CAMERA_DISCONNECTED);
            }
            if (configuring_ || pending_jobs_.size() + to_enqueue.size() > kMaxPendingJobs) {
                cleanupJobs();
                return aidlStatus(ac::Status::INTERNAL_ERROR);
            }
            *processed = static_cast<int32_t>(to_enqueue.size());
            for (auto& job : to_enqueue) {
                pending_jobs_.push_back(std::move(job));
            }
        }
        queue_cv_.notify_one();
        return ScopedAStatus::ok();
    }

    ScopedAStatus signalStreamFlush(const std::vector<int32_t>&, int32_t) override {
        return ScopedAStatus::ok();
    }

    ScopedAStatus switchToOffline(const std::vector<int32_t>&, ad::CameraOfflineSessionInfo*,
                                  std::shared_ptr<ad::ICameraOfflineSession>*) override {
        return aidlStatus(ac::Status::OPERATION_NOT_SUPPORTED);
    }

    ScopedAStatus repeatingRequestEnd(int32_t, const std::vector<int32_t>&) override {
        return ScopedAStatus::ok();
    }

  private:
    struct StreamMeta {
        StreamConfig config;
        uint32_t ahwb_format = AHARDWAREBUFFER_FORMAT_Y8Cb8Cr8_420;
        uint32_t blob_buffer_size = 0;
        size_t explicit_blob_size = 0;
        size_t jpeg_max_size = 32U * 1024U * 1024U;
        uint64_t usage = AHARDWAREBUFFER_USAGE_CPU_WRITE_OFTEN;
    };

    struct CachedBuffer {
        AHardwareBuffer* ahwb = nullptr;
        uint32_t width = 0;
        uint32_t height = 0;
        uint32_t format = 0;
        size_t dmabuf_bytes = 0;
        uint64_t vk_dmabuf_key = 0ULL;
        bool nv12_probed = false;
        bool nv12_direct_ok = false;
        uint32_t nv12_y_offset = 0U;
        uint32_t nv12_y_stride = 0U;
        uint32_t nv12_uv_offset = 0U;
        uint32_t nv12_uv_stride = 0U;
    };

    struct QueuedOutputBuffer {
        int32_t stream_id = -1;
        int64_t buffer_id = 0;
        int acquire_fence_fd = -1;
        int32_t direct_release_fence_fd = -1;
        bool direct_written = false;
        bool direct_gpu_attempted = false;
        bool direct_fence_failed = false;
        AHardwareBuffer* ahwb = nullptr;
        size_t dmabuf_bytes = 0;
        uint64_t vk_dmabuf_key = 0ULL;
        bool has_meta = false;
        StreamMeta meta;
    };

    struct QueuedJob {
        int32_t frame_number = 0;
        int32_t iso_base = 100;
        CaptureRequest internal;
        std::vector<QueuedOutputBuffer> output_buffers;
    };

    struct QueuedStillJob {
        int32_t frame_number = 0;
        std::unique_ptr<DeferredStillTask> task;
        std::vector<QueuedOutputBuffer> output_buffers;
    };

    static constexpr size_t kMaxStreams = 8U;
    static constexpr size_t kMaxPendingJobs = 64U;
    static constexpr size_t kMaxPendingStillJobs = 4U;
    static constexpr size_t kMaxBufferCacheEntries = 128U;
    static constexpr size_t kMaxFmqSettingsBytes = 1024U * 1024U;

    struct StreamNv12Layout {
        uint32_t width = 0U;
        uint32_t height = 0U;
        uint32_t format = 0U;
        uint32_t stride = 0U;
        uint64_t usage = 0ULL;
        uint64_t buf_size = 0ULL;
        bool direct_ok = false;
        uint32_t y_offset = 0U;
        uint32_t y_stride = 0U;
        uint32_t uv_offset = 0U;
        uint32_t uv_stride = 0U;
    };

    struct BufferKey {
        int32_t stream_id = -1;
        int64_t buffer_id = 0;
        bool operator==(const BufferKey& o) const {
            return stream_id == o.stream_id && buffer_id == o.buffer_id;
        }
    };

    struct BufferKeyHash {
        size_t operator()(const BufferKey& k) const noexcept {
            uint64_t h1 = static_cast<uint64_t>(static_cast<uint32_t>(k.stream_id));
            uint64_t h2 = static_cast<uint64_t>(k.buffer_id);
            uint64_t x = (h1 * 0x9e3779b97f4a7c15ULL) ^
                         (h2 + 0x9e3779b97f4a7c15ULL + (h1 << 6U) + (h1 >> 2U));
            x ^= x >> 30U;
            x *= 0xbf58476d1ce4e5b9ULL;
            x ^= x >> 27U;
            x *= 0x94d049bb133111ebULL;
            x ^= x >> 31U;
            return static_cast<size_t>(x);
        }
    };

    static void releaseOutputBuffers(std::vector<QueuedOutputBuffer>& buffers) {
        for (auto& qob : buffers) {
            if (qob.acquire_fence_fd >= 0) {
                ::close(qob.acquire_fence_fd);
                qob.acquire_fence_fd = -1;
            }
            if (qob.direct_release_fence_fd >= 0) {
                ::close(qob.direct_release_fence_fd);
                qob.direct_release_fence_fd = -1;
            }
            if (qob.ahwb) {
                AHardwareBuffer_release(qob.ahwb);
                qob.ahwb = nullptr;
            }
        }
    }

    static void releaseJobResources(QueuedJob& job) {
        releaseOutputBuffers(job.output_buffers);
    }

    void sendSingleResultLocked(ad::CaptureResult&& aidl_res) {
        std::vector<ad::CaptureResult> batch;
        batch.reserve(1U);
        batch.push_back(std::move(aidl_res));
        (void)callback_->processCaptureResult(batch);
    }

    void deliverStillBufferErrors(QueuedStillJob& job) {
        if (callback_) {
            std::vector<ad::NotifyMsg> errs;
            errs.reserve(job.output_buffers.size());
            ad::CaptureResult aidl_res = makeEmptyCaptureResult(job.frame_number);
            aidl_res.outputBuffers.reserve(job.output_buffers.size());
            for (auto& qob : job.output_buffers) {
                ad::ErrorMsg berr;
                berr.frameNumber = job.frame_number;
                berr.errorStreamId = qob.stream_id;
                berr.errorCode = ad::ErrorCode::ERROR_BUFFER;
                errs.push_back(ad::NotifyMsg::make<ad::NotifyMsg::Tag::error>(berr));

                ad::StreamBuffer sb;
                sb.streamId = qob.stream_id;
                sb.bufferId = qob.buffer_id;
                sb.status = ad::BufferStatus::ERROR;
                if (qob.acquire_fence_fd >= 0) {
                    sb.releaseFence = dupFdToAidl(qob.acquire_fence_fd);
                    ::close(qob.acquire_fence_fd);
                    qob.acquire_fence_fd = -1;
                }
                aidl_res.outputBuffers.push_back(std::move(sb));
            }
            std::lock_guard<std::mutex> cblock(cb_mu_);
            if (!errs.empty()) {
                (void)callback_->notify(errs);
            }
            sendSingleResultLocked(std::move(aidl_res));
        }
        releaseOutputBuffers(job.output_buffers);
    }

    void fillAidlOutputBuffers(int32_t frame_number, std::vector<QueuedOutputBuffer>& qobs,
                               const std::vector<OutputFrame>& outputs,
                               std::vector<ad::StreamBuffer>* out_sbs) {
        out_sbs->reserve(qobs.size());
        for (auto& qob : qobs) {
            ad::StreamBuffer sb;
            sb.streamId = qob.stream_id;
            sb.bufferId = qob.buffer_id;
            sb.status = ad::BufferStatus::OK;

            if (qob.direct_written) {
                if (qob.direct_release_fence_fd >= 0) {
                    sb.releaseFence = dupFdToAidl(qob.direct_release_fence_fd);
                    ::close(qob.direct_release_fence_fd);
                    qob.direct_release_fence_fd = -1;
                }
                out_sbs->push_back(std::move(sb));
                continue;
            }

            if (qob.direct_fence_failed ||
                (qob.acquire_fence_fd >= 0 &&
                 sync_wait(qob.acquire_fence_fd, kAcquireFenceTimeoutMs) != 0)) {
                sb.status = ad::BufferStatus::ERROR;
                if (qob.acquire_fence_fd >= 0) {
                    sb.releaseFence = dupFdToAidl(qob.acquire_fence_fd);
                    ::close(qob.acquire_fence_fd);
                    qob.acquire_fence_fd = -1;
                }
                ad::ErrorMsg berr;
                berr.frameNumber = frame_number;
                berr.errorStreamId = qob.stream_id;
                berr.errorCode = ad::ErrorCode::ERROR_BUFFER;
                ad::NotifyMsg bmsg = ad::NotifyMsg::make<ad::NotifyMsg::Tag::error>(berr);
                {
                    std::lock_guard<std::mutex> cblock(cb_mu_);
                    (void)callback_->notify({bmsg});
                }
                out_sbs->push_back(std::move(sb));
                continue;
            }
            if (qob.acquire_fence_fd >= 0) {
                ::close(qob.acquire_fence_fd);
                qob.acquire_fence_fd = -1;
            }

            const OutputFrame* matched = nullptr;
            for (const auto& of : outputs) {
                if (of.stream_id == qob.stream_id) {
                    matched = &of;
                    break;
                }
            }

            int32_t release_fence_fd = -1;
            if (!writeOutputToHardwareBuffer(qob, matched, &release_fence_fd)) {
                sb.status = ad::BufferStatus::ERROR;
                ad::ErrorMsg berr;
                berr.frameNumber = frame_number;
                berr.errorStreamId = qob.stream_id;
                berr.errorCode = ad::ErrorCode::ERROR_BUFFER;
                ad::NotifyMsg bmsg = ad::NotifyMsg::make<ad::NotifyMsg::Tag::error>(berr);
                {
                    std::lock_guard<std::mutex> cblock(cb_mu_);
                    (void)callback_->notify({bmsg});
                }
            }
            if (release_fence_fd >= 0) {
                sb.releaseFence = dupFdToAidl(release_fence_fd);
                ::close(release_fence_fd);
            }
            out_sbs->push_back(std::move(sb));
        }
    }

    void stillWorkerLoop() {
        for (;;) {
            QueuedStillJob job;
            {
                std::unique_lock<std::mutex> slock(still_mu_);
                still_cv_.wait(slock, [this]() {
                    return stop_still_worker_ || !pending_still_jobs_.empty();
                });
                if (stop_still_worker_ && pending_still_jobs_.empty()) {
                    return;
                }
                job = std::move(pending_still_jobs_.front());
                pending_still_jobs_.pop_front();
                still_busy_ = true;
            }
            still_idle_cv_.notify_all();

            if (flushing_.load(std::memory_order_acquire) ||
                closed_.load(std::memory_order_acquire) || !job.task) {
                job.task.reset();
                deliverStillBufferErrors(job);
            } else {
                std::vector<OutputFrame> still_outputs;
                Status st = CameraSessionCore::executeDeferredStillTask(*job.task, &still_outputs);
                job.task.reset();
                if (!st.ok() || flushing_.load(std::memory_order_acquire) ||
                    closed_.load(std::memory_order_acquire)) {
                    deliverStillBufferErrors(job);
                } else if (callback_) {
                    ad::CaptureResult aidl_res = makeEmptyCaptureResult(job.frame_number);
                    aidl_res.partialResult = 0;
                    fillAidlOutputBuffers(job.frame_number, job.output_buffers, still_outputs,
                                          &aidl_res.outputBuffers);
                    {
                        std::lock_guard<std::mutex> cblock(cb_mu_);
                        sendSingleResultLocked(std::move(aidl_res));
                    }
                    releaseOutputBuffers(job.output_buffers);
                } else {
                    releaseOutputBuffers(job.output_buffers);
                }
            }

            {
                std::lock_guard<std::mutex> slock(still_mu_);
                still_busy_ = false;
            }
            still_idle_cv_.notify_all();
        }
    }

    void clearBufferCacheLocked(bool clear_vk_dmabufs = true) {
        if (clear_vk_dmabufs && session_) {
            session_->clearImportedDmabufs();
        }
        for (auto& kv : buffer_cache_) {
            if (kv.second.ahwb) {
                AHardwareBuffer_release(kv.second.ahwb);
            }
        }
        buffer_cache_.clear();
        stream_nv12_layout_cache_.clear();
    }

    void deliverRequestError(QueuedJob& job) {
        if (callback_) {
            ad::ErrorMsg err;
            err.frameNumber = job.frame_number;
            err.errorStreamId = -1;
            err.errorCode = ad::ErrorCode::ERROR_REQUEST;
            ad::NotifyMsg msg = ad::NotifyMsg::make<ad::NotifyMsg::Tag::error>(err);

            ad::CaptureResult aidl_res = makeEmptyCaptureResult(job.frame_number);
            aidl_res.outputBuffers.reserve(job.output_buffers.size());
            for (auto& qob : job.output_buffers) {
                ad::StreamBuffer sb;
                sb.streamId = qob.stream_id;
                sb.bufferId = qob.buffer_id;
                sb.status = ad::BufferStatus::ERROR;
                if (qob.acquire_fence_fd >= 0) {
                    sb.releaseFence = dupFdToAidl(qob.acquire_fence_fd);
                    ::close(qob.acquire_fence_fd);
                    qob.acquire_fence_fd = -1;
                }
                aidl_res.outputBuffers.push_back(std::move(sb));
            }
            std::lock_guard<std::mutex> cblock(cb_mu_);
            (void)callback_->notify({msg});
            sendSingleResultLocked(std::move(aidl_res));
        }
        releaseJobResources(job);
    }

    void waitForStillDrain() {
        std::unique_lock<std::mutex> slock(still_mu_);
        still_idle_cv_.wait(slock, [this]() {
            return pending_still_jobs_.empty() && !still_busy_;
        });
    }

    void workerLoop() {
#if defined(MINDONE_ANDROID_SOONG_BUILD)
        (void)::setpriority(PRIO_PROCESS, 0, -8);
#endif
        for (;;) {
            QueuedJob job;
            {
                std::unique_lock<std::mutex> qlock(queue_mu_);
                queue_cv_.wait(qlock, [this]() {
                    return stop_worker_ || !pending_jobs_.empty();
                });
                if (stop_worker_ && pending_jobs_.empty()) {
                    return;
                }
                job = std::move(pending_jobs_.front());
                pending_jobs_.pop_front();
                worker_busy_ = true;
            }

            if (flushing_.load(std::memory_order_acquire) ||
                closed_.load(std::memory_order_acquire)) {
                waitForStillDrain();
                deliverRequestError(job);
            } else {
                {
                    std::unique_lock<std::mutex> slock(still_mu_);
                    still_idle_cv_.wait(slock, [this]() {
                        return pending_still_jobs_.size() < kMaxPendingStillJobs ||
                               flushing_.load(std::memory_order_acquire) ||
                               closed_.load(std::memory_order_acquire);
                    });
                }
                std::shared_ptr<CameraSessionCore> sess_copy;
                {
                    std::lock_guard<std::mutex> lock(state_mu_);
                    sess_copy = session_;
                }
                if (sess_copy && sess_copy->requestNeedsMaxResModeSwitch(job.internal)) {
                    waitForStillDrain();
                }
                if (flushing_.load(std::memory_order_acquire) ||
                    closed_.load(std::memory_order_acquire)) {
                    waitForStillDrain();
                    deliverRequestError(job);
                } else {
                    CaptureResult res;
                    std::unique_ptr<DeferredStillTask> deferred_still;
                    job.internal.acquire_direct_nv12_target =
                        [this, &job](int32_t stream_id, uint32_t width, uint32_t height,
                                     CaptureRequest::DirectNv12OutputTarget* out_target,
                                     bool* out_fence_failed) -> bool {
                        if (!out_target) {
                            return false;
                        }
                        if (out_fence_failed) {
                            *out_fence_failed = false;
                        }
                        for (auto& qob : job.output_buffers) {
                            if (qob.stream_id != stream_id || !qob.has_meta || !qob.ahwb) {
                                continue;
                            }
                            if (qob.direct_fence_failed) {
                                if (out_fence_failed) {
                                    *out_fence_failed = true;
                                }
                                return false;
                            }
                            if (qob.acquire_fence_fd >= 0) {
                                if (sync_wait(qob.acquire_fence_fd, kAcquireFenceTimeoutMs) != 0) {
                                    qob.direct_fence_failed = true;
                                    if (out_fence_failed) {
                                        *out_fence_failed = true;
                                    }
                                    return false;
                                }
                                ::close(qob.acquire_fence_fd);
                                qob.acquire_fence_fd = -1;
                            }
                            if ((qob.meta.usage & AHARDWAREBUFFER_USAGE_CPU_READ_MASK) != 0ULL ||
                                (width & 3U) != 0U || (height & 1U) != 0U || width < 4U ||
                                height < 2U || qob.vk_dmabuf_key == 0ULL) {
                                return false;
                            }
                            const native_handle_t* nh = AHardwareBuffer_getNativeHandle(qob.ahwb);
                            if (!nh || nh->numFds < 1 || nh->data[0] < 0) {
                                return false;
                            }
                            bool in_cache = false;
                            bool probed = false;
                            bool direct_ok = false;
                            uint32_t y_off = 0U;
                            uint32_t y_stride = 0U;
                            uint32_t uv_off = 0U;
                            uint32_t uv_stride = 0U;
                            uint64_t buf_sz = qob.dmabuf_bytes;
                            const BufferKey bkey{qob.stream_id, qob.buffer_id};
                            {
                                std::lock_guard<std::mutex> lock(state_mu_);
                                auto it = buffer_cache_.find(bkey);
                                if (it != buffer_cache_.end() &&
                                    it->second.vk_dmabuf_key == qob.vk_dmabuf_key) {
                                    in_cache = true;
                                    if (it->second.nv12_probed) {
                                        probed = true;
                                        direct_ok = it->second.nv12_direct_ok;
                                        y_off = it->second.nv12_y_offset;
                                        y_stride = it->second.nv12_y_stride;
                                        uv_off = it->second.nv12_uv_offset;
                                        uv_stride = it->second.nv12_uv_stride;
                                        buf_sz = it->second.dmabuf_bytes;
                                    }
                                }
                            }
                            if (!in_cache) {
                                return false;
                            }
                            if (!probed) {
                                uint64_t fast_buf_sz = 0ULL;
                                AHardwareBuffer_Desc fast_desc{};
                                bool layout_hit = false;
                                if (validateAhbFdAndDesc(qob.ahwb, nh, width, height, &fast_buf_sz,
                                                         &fast_desc)) {
                                    std::lock_guard<std::mutex> lock(state_mu_);
                                    auto lit = stream_nv12_layout_cache_.find(qob.stream_id);
                                    if (lit != stream_nv12_layout_cache_.end() &&
                                        lit->second.width == fast_desc.width &&
                                        lit->second.height == fast_desc.height &&
                                        lit->second.format == fast_desc.format &&
                                        lit->second.stride == fast_desc.stride &&
                                        lit->second.usage == fast_desc.usage &&
                                        lit->second.buf_size == fast_buf_sz) {
                                        direct_ok = lit->second.direct_ok;
                                        y_off = lit->second.y_offset;
                                        y_stride = lit->second.y_stride;
                                        uv_off = lit->second.uv_offset;
                                        uv_stride = lit->second.uv_stride;
                                        buf_sz = fast_buf_sz;
                                        layout_hit = true;
                                    }
                                }
                                if (!layout_hit) {
                                    direct_ok = probeAhbNv12Layout(qob.ahwb, nh, width, height,
                                                                   &buf_sz, &y_off, &y_stride,
                                                                   &uv_off, &uv_stride);
                                }
                                std::lock_guard<std::mutex> lock(state_mu_);
                                if (!layout_hit && fast_buf_sz > 0ULL &&
                                    fast_desc.width == width && fast_desc.height == height) {
                                    StreamNv12Layout lay{};
                                    lay.width = fast_desc.width;
                                    lay.height = fast_desc.height;
                                    lay.format = fast_desc.format;
                                    lay.stride = fast_desc.stride;
                                    lay.usage = fast_desc.usage;
                                    lay.buf_size = buf_sz > 0ULL ? buf_sz : fast_buf_sz;
                                    lay.direct_ok = direct_ok;
                                    lay.y_offset = y_off;
                                    lay.y_stride = y_stride;
                                    lay.uv_offset = uv_off;
                                    lay.uv_stride = uv_stride;
                                    stream_nv12_layout_cache_[qob.stream_id] = lay;
                                }
                                auto it = buffer_cache_.find(bkey);
                                if (it != buffer_cache_.end() &&
                                    it->second.vk_dmabuf_key == qob.vk_dmabuf_key) {
                                    it->second.nv12_probed = true;
                                    it->second.nv12_direct_ok = direct_ok;
                                    it->second.nv12_y_offset = y_off;
                                    it->second.nv12_y_stride = y_stride;
                                    it->second.nv12_uv_offset = uv_off;
                                    it->second.nv12_uv_stride = uv_stride;
                                    if (buf_sz > 0ULL) {
                                        it->second.dmabuf_bytes = static_cast<size_t>(buf_sz);
                                    }
                                } else {
                                    return false;
                                }
                            }
                            if (!direct_ok || buf_sz == 0ULL) {
                                return false;
                            }
                            out_target->key = qob.vk_dmabuf_key;
                            out_target->dmabuf_fd = nh->data[0];
                            out_target->buf_size = buf_sz;
                            out_target->y_offset = y_off;
                            out_target->y_stride = y_stride;
                            out_target->uv_offset = uv_off;
                            out_target->uv_stride = uv_stride;
                            qob.direct_gpu_attempted = true;
                            return true;
                        }
                        return false;
                    };
                    job.internal.mark_direct_nv12_written = [&job](int32_t stream_id) {
                        for (auto& qob : job.output_buffers) {
                            if (qob.stream_id == stream_id && qob.has_meta && qob.ahwb) {
                                qob.direct_written = true;
                                return;
                            }
                        }
                    };
                    job.internal.direct_yuv_sink =
                        [&job](int32_t stream_id, const uint8_t* src_y, const uint8_t* src_uv,
                               uint32_t src_pitch, uint32_t width, uint32_t height) -> bool {
                        for (auto& qob : job.output_buffers) {
                            if (qob.stream_id != stream_id || !qob.has_meta || !qob.ahwb) {
                                continue;
                            }
                            if (qob.direct_fence_failed) {
                                return true;
                            }
                            if (qob.acquire_fence_fd >= 0) {
                                if (sync_wait(qob.acquire_fence_fd, kAcquireFenceTimeoutMs) != 0) {
                                    qob.direct_fence_failed = true;
                                    return true;
                                }
                                ::close(qob.acquire_fence_fd);
                                qob.acquire_fence_fd = -1;
                            }
                            int32_t rel_fence = -1;
                            if (!copyNv12RowsToAhb(qob.ahwb, src_y, src_pitch, src_uv, src_pitch,
                                                   width, height, &rel_fence)) {
                                return false;
                            }
                            qob.direct_written = true;
                            qob.direct_release_fence_fd = rel_fence;
                            return true;
                        }
                        return false;
                    };
                    Status st =
                        sess_copy
                            ? sess_copy->processCaptureRequestSplit(job.internal, &res,
                                                                    &deferred_still)
                            : Status::Error(ErrorCode::Disconnected, "session closed");
                    job.internal.acquire_direct_nv12_target = nullptr;
                    job.internal.mark_direct_nv12_written = nullptr;
                    job.internal.direct_yuv_sink = nullptr;
                    if (sess_copy) {
                        std::vector<uint64_t> stale_vk_keys;
                        {
                            std::lock_guard<std::mutex> lock(state_mu_);
                            for (const auto& qob : job.output_buffers) {
                                if (!qob.direct_gpu_attempted || qob.vk_dmabuf_key == 0ULL) {
                                    continue;
                                }
                                auto it = buffer_cache_.find(BufferKey{qob.stream_id, qob.buffer_id});
                                if (it == buffer_cache_.end() ||
                                    it->second.vk_dmabuf_key != qob.vk_dmabuf_key) {
                                    stale_vk_keys.push_back(qob.vk_dmabuf_key);
                                }
                            }
                        }
                        for (uint64_t k : stale_vk_keys) {
                            sess_copy->invalidateImportedDmabuf(k);
                        }
                    }
                    if (!st.ok() || flushing_.load(std::memory_order_acquire) ||
                        closed_.load(std::memory_order_acquire)) {
                        deferred_still.reset();
                        waitForStillDrain();
                        deliverRequestError(job);
                    } else {
                        bool aborted_during_wait = false;
                        if (!deferred_still) {
                            bool has_sync_still = false;
                            for (const auto& of : res.outputs) {
                                if (of.format == StreamFormat::Blob ||
                                    of.format == StreamFormat::JpegR) {
                                    has_sync_still = true;
                                    break;
                                }
                            }
                            if (has_sync_still) {
                                waitForStillDrain();
                                if (flushing_.load(std::memory_order_acquire) ||
                                    closed_.load(std::memory_order_acquire)) {
                                    deliverRequestError(job);
                                    aborted_during_wait = true;
                                }
                            }
                        }

                        if (!aborted_during_wait) {
                        std::vector<QueuedOutputBuffer> immediate_qobs;
                        std::vector<QueuedOutputBuffer> deferred_qobs;
                        if (deferred_still) {
                            for (auto& qob : job.output_buffers) {
                                bool is_still = false;
                                for (const auto& sc : deferred_still->still_streams) {
                                    if (sc.stream_id == qob.stream_id) {
                                        is_still = true;
                                        break;
                                    }
                                }
                                if (is_still) {
                                    deferred_qobs.push_back(std::move(qob));
                                } else {
                                    immediate_qobs.push_back(std::move(qob));
                                }
                            }
                            job.output_buffers.clear();
                        } else {
                            immediate_qobs = std::move(job.output_buffers);
                        }

                        if (callback_) {
                            ad::ShutterMsg shutter;
                            shutter.frameNumber = job.frame_number;
                            shutter.timestamp = static_cast<int64_t>(res.sensor_timestamp_ns);
                            shutter.readoutTimestamp = 0;
                            ad::NotifyMsg shutter_msg =
                                ad::NotifyMsg::make<ad::NotifyMsg::Tag::shutter>(shutter);
                            {
                                std::lock_guard<std::mutex> cblock(cb_mu_);
                                (void)callback_->notify({shutter_msg});
                            }

                            ad::CaptureResult aidl_res = makeEmptyCaptureResult(job.frame_number);
                            aidl_res.partialResult = 1;
                            serializeResultMetadata(res, job.iso_base, &aidl_res);
                            fillAidlOutputBuffers(job.frame_number, immediate_qobs, res.outputs,
                                                  &aidl_res.outputBuffers);
                            {
                                std::lock_guard<std::mutex> cblock(cb_mu_);
                                sendSingleResultLocked(std::move(aidl_res));
                            }
                        }
                        releaseOutputBuffers(immediate_qobs);
                        if (deferred_still) {
                            QueuedStillJob sjob;
                            sjob.frame_number = job.frame_number;
                            sjob.task = std::move(deferred_still);
                            sjob.output_buffers = std::move(deferred_qobs);
                            {
                                std::lock_guard<std::mutex> slock(still_mu_);
                                pending_still_jobs_.push_back(std::move(sjob));
                            }
                            still_cv_.notify_one();
                        }
                        }
                    }
                }
            }

            {
                std::lock_guard<std::mutex> qlock(queue_mu_);
                worker_busy_ = false;
            }
            idle_cv_.notify_all();
        }
    }

    void serializeResultMetadata(const CaptureResult& res, int32_t iso_base,
                                 ad::CaptureResult* aidl_res) {
        const size_t curve_bytes =
            (res.applied_tonemap_curve_r.size() + res.applied_tonemap_curve_g.size() +
             res.applied_tonemap_curve_b.size()) *
            sizeof(float);
        const size_t data_cap = 2048U + res.lens_shading_map.size() * sizeof(float) + curve_bytes;
        const size_t meta_bytes = calculate_camera_metadata_size(96, data_cap);
        const size_t meta_words = (meta_bytes + sizeof(uint64_t) - 1U) / sizeof(uint64_t);
        thread_local std::vector<uint64_t> tls_meta_buf;
        if (tls_meta_buf.size() < meta_words) {
            tls_meta_buf.resize(meta_words);
        }
        camera_metadata_t* rmeta = place_camera_metadata(
            tls_meta_buf.data(), tls_meta_buf.size() * sizeof(uint64_t), 96, data_cap);
        if (!rmeta) {
            return;
        }
        int64_t ts = static_cast<int64_t>(res.sensor_timestamp_ns);
        int64_t exp = static_cast<int64_t>(res.applied_exposure_ns);
        int64_t frame_dur = static_cast<int64_t>(res.applied_frame_duration_ns);
        int64_t rs_skew = static_cast<int64_t>(res.rolling_shutter_skew_ns);
        int32_t iso = static_cast<int32_t>(
            std::max<long>(iso_base, std::lround(static_cast<double>(iso_base) *
                                                 static_cast<double>(res.applied_analog_gain))));
        uint8_t ctrl_mode = res.applied_control_mode;
        uint8_t ae_mode = res.applied_ae_mode;
        uint8_t af_mode = mapAfModeToAndroid(res.applied_af_mode);
        uint8_t awb_mode = res.applied_awb_mode;
        uint8_t ae_st = mapAeStateToAndroid(res.three_a.ae_state);
        uint8_t af_st = mapAfStateToAndroid(res.three_a.af_state);
        uint8_t awb_st = mapAwbStateToAndroid(res.three_a.awb_state);
        uint8_t ois_m = res.reported_ois_mode;
        uint8_t lens_state =
            res.lens_moving ? ANDROID_LENS_STATE_MOVING : ANDROID_LENS_STATE_STATIONARY;
        uint8_t flash_mode = res.applied_flash_mode;
        uint8_t flash_state = ANDROID_FLASH_STATE_UNAVAILABLE;
        if (chars_.has_flash_unit) {
            flash_state = res.flash_fired
                              ? ANDROID_FLASH_STATE_FIRED
                              : ANDROID_FLASH_STATE_READY;
        }
        float focus_diopters = res.applied_focus_distance;
        uint8_t ae_lock_val =
            res.applied_ae_lock ? ANDROID_CONTROL_AE_LOCK_ON : ANDROID_CONTROL_AE_LOCK_OFF;
        uint8_t awb_lock_val =
            res.applied_awb_lock ? ANDROID_CONTROL_AWB_LOCK_ON : ANDROID_CONTROL_AWB_LOCK_OFF;

        const float g_gain = std::max(res.three_a.wb_gains[1], 1e-4f);
        const float r_neutral = g_gain / std::max(res.three_a.wb_gains[0], 1e-4f);
        const float b_neutral = g_gain / std::max(res.three_a.wb_gains[2], 1e-4f);
        camera_metadata_rational_t neutral_pt[3] = {
            {static_cast<int32_t>(std::lround(r_neutral * 10000.0f)), 10000},
            {10000, 10000},
            {static_cast<int32_t>(std::lround(b_neutral * 10000.0f)), 10000},
        };

        add_camera_metadata_entry(rmeta, ANDROID_SENSOR_TIMESTAMP, &ts, 1);
        add_camera_metadata_entry(rmeta, ANDROID_SENSOR_EXPOSURE_TIME, &exp, 1);
        add_camera_metadata_entry(rmeta, ANDROID_SENSOR_FRAME_DURATION, &frame_dur, 1);
        add_camera_metadata_entry(rmeta, ANDROID_SENSOR_ROLLING_SHUTTER_SKEW, &rs_skew, 1);
        add_camera_metadata_entry(rmeta, ANDROID_SENSOR_SENSITIVITY, &iso, 1);
        add_camera_metadata_entry(rmeta, ANDROID_SENSOR_NEUTRAL_COLOR_POINT, neutral_pt, 3);
        add_camera_metadata_entry(rmeta, ANDROID_SENSOR_NOISE_PROFILE,
                                  res.sensor_noise_profile.data(), 8);
        add_camera_metadata_entry(rmeta, ANDROID_SENSOR_DYNAMIC_BLACK_LEVEL,
                                  res.dynamic_black_level.data(), 4);
        add_camera_metadata_entry(rmeta, ANDROID_CONTROL_MODE, &ctrl_mode, 1);
        add_camera_metadata_entry(rmeta, ANDROID_CONTROL_CAPTURE_INTENT,
                                  &res.applied_capture_intent, 1);
        add_camera_metadata_entry(rmeta, ANDROID_CONTROL_SCENE_MODE,
                                  &res.applied_scene_mode, 1);
        add_camera_metadata_entry(rmeta, ANDROID_CONTROL_AE_MODE, &ae_mode, 1);
        add_camera_metadata_entry(rmeta, ANDROID_CONTROL_AE_ANTIBANDING_MODE,
                                  &res.applied_antibanding_mode, 1);
        add_camera_metadata_entry(rmeta, ANDROID_CONTROL_AE_EXPOSURE_COMPENSATION,
                                  &res.applied_ae_exposure_compensation, 1);
        add_camera_metadata_entry(rmeta, ANDROID_CONTROL_AE_LOCK, &ae_lock_val, 1);
        add_camera_metadata_entry(rmeta, ANDROID_CONTROL_AE_PRECAPTURE_TRIGGER,
                                  &res.applied_ae_precapture_trigger, 1);
        add_camera_metadata_entry(rmeta, ANDROID_CONTROL_AE_REGIONS,
                                  res.applied_ae_region.data(), 5);
        add_camera_metadata_entry(rmeta, ANDROID_CONTROL_AE_TARGET_FPS_RANGE,
                                  res.applied_ae_target_fps_range.data(), 2);
        add_camera_metadata_entry(rmeta, ANDROID_CONTROL_AE_STATE, &ae_st, 1);
        add_camera_metadata_entry(rmeta, ANDROID_CONTROL_AF_MODE, &af_mode, 1);
        add_camera_metadata_entry(rmeta, ANDROID_CONTROL_AF_REGIONS,
                                  res.applied_af_region.data(), 5);
        add_camera_metadata_entry(rmeta, ANDROID_CONTROL_AF_STATE, &af_st, 1);
        add_camera_metadata_entry(rmeta, ANDROID_CONTROL_AWB_MODE, &awb_mode, 1);
        add_camera_metadata_entry(rmeta, ANDROID_CONTROL_AWB_LOCK, &awb_lock_val, 1);
        add_camera_metadata_entry(rmeta, ANDROID_CONTROL_AWB_STATE, &awb_st, 1);
        add_camera_metadata_entry(rmeta, ANDROID_CONTROL_VIDEO_STABILIZATION_MODE,
                                  &res.applied_video_stabilization_mode, 1);
        add_camera_metadata_entry(rmeta, ANDROID_CONTROL_ZOOM_RATIO, &res.applied_zoom_ratio, 1);
        add_camera_metadata_entry(rmeta, ANDROID_SCALER_CROP_REGION,
                                  res.applied_scaler_crop_region.data(), 4);
        add_camera_metadata_entry(rmeta, ANDROID_LENS_OPTICAL_STABILIZATION_MODE, &ois_m, 1);
        add_camera_metadata_entry(rmeta, ANDROID_LENS_FOCUS_DISTANCE, &focus_diopters, 1);
        add_camera_metadata_entry(rmeta, ANDROID_LENS_STATE, &lens_state, 1);
        add_camera_metadata_entry(rmeta, ANDROID_FLASH_MODE, &flash_mode, 1);
        add_camera_metadata_entry(rmeta, ANDROID_FLASH_STATE, &flash_state, 1);
        uint8_t lsc_map_mode = res.lens_shading_map.empty()
                                   ? ANDROID_STATISTICS_LENS_SHADING_MAP_MODE_OFF
                                   : ANDROID_STATISTICS_LENS_SHADING_MAP_MODE_ON;
        add_camera_metadata_entry(rmeta, ANDROID_STATISTICS_LENS_SHADING_MAP_MODE, &lsc_map_mode,
                                  1);
        if (!res.lens_shading_map.empty()) {
            add_camera_metadata_entry(rmeta, ANDROID_STATISTICS_LENS_SHADING_MAP,
                                      res.lens_shading_map.data(), res.lens_shading_map.size());
        }
        add_camera_metadata_entry(rmeta, ANDROID_NOISE_REDUCTION_MODE,
                                  &res.applied_noise_reduction_mode, 1);
        add_camera_metadata_entry(rmeta, ANDROID_EDGE_MODE, &res.applied_edge_mode, 1);
        add_camera_metadata_entry(rmeta, ANDROID_JPEG_ORIENTATION, &res.applied_jpeg_orientation, 1);
        add_camera_metadata_entry(rmeta, ANDROID_JPEG_QUALITY, &res.applied_jpeg_quality, 1);
        if (chars_.supports_ultra_high_res) {
            uint8_t pmode = res.used_max_resolution ? ANDROID_SENSOR_PIXEL_MODE_MAXIMUM_RESOLUTION
                                                    : ANDROID_SENSOR_PIXEL_MODE_DEFAULT;
            add_camera_metadata_entry(rmeta, ANDROID_SENSOR_PIXEL_MODE, &pmode, 1);
        }

        add_camera_metadata_entry(rmeta, ANDROID_TONEMAP_MODE, &res.applied_tonemap_mode, 1);
        if (!res.applied_tonemap_curve_r.empty()) {
            add_camera_metadata_entry(rmeta, ANDROID_TONEMAP_CURVE_RED,
                                      res.applied_tonemap_curve_r.data(),
                                      res.applied_tonemap_curve_r.size());
        }
        if (!res.applied_tonemap_curve_g.empty()) {
            add_camera_metadata_entry(rmeta, ANDROID_TONEMAP_CURVE_GREEN,
                                      res.applied_tonemap_curve_g.data(),
                                      res.applied_tonemap_curve_g.size());
        }
        if (!res.applied_tonemap_curve_b.empty()) {
            add_camera_metadata_entry(rmeta, ANDROID_TONEMAP_CURVE_BLUE,
                                      res.applied_tonemap_curve_b.data(),
                                      res.applied_tonemap_curve_b.size());
        }
        add_camera_metadata_entry(rmeta, ANDROID_COLOR_CORRECTION_MODE,
                                  &res.applied_color_correction_mode, 1);
        camera_metadata_rational_t ccm_rat[9];
        toRationalMatrix3x3(res.color_correction_transform, ccm_rat);
        add_camera_metadata_entry(rmeta, ANDROID_COLOR_CORRECTION_TRANSFORM, ccm_rat, 9);
        add_camera_metadata_entry(rmeta, ANDROID_COLOR_CORRECTION_GAINS,
                                  res.color_correction_gains.data(), 4);
        sort_camera_metadata(rmeta);

        size_t rbytes = get_camera_metadata_size(rmeta);
        bool wrote_fmq = false;
        {
            std::lock_guard<std::mutex> flock(res_fmq_mu_);
            wrote_fmq = res_queue_.write(reinterpret_cast<const int8_t*>(rmeta), rbytes);
        }
        if (wrote_fmq) {
            aidl_res->fmqResultSize = static_cast<int64_t>(rbytes);
        } else {
            aidl_res->result.metadata.resize(rbytes);
            std::memcpy(aidl_res->result.metadata.data(), rmeta, rbytes);
        }
    }

    bool acquireOutputBufferLocked(const ad::StreamBuffer& ob, const StreamMeta& sm,
                                   AHardwareBuffer** out_ahwb, size_t* out_dmabuf_bytes,
                                   uint64_t* out_vk_dmabuf_key,
                                   std::vector<uint64_t>* evicted_vk_keys,
                                   std::vector<AHardwareBuffer*>* evicted_ahwbs) {
        if (!out_ahwb || !out_dmabuf_bytes) {
            return false;
        }
        *out_ahwb = nullptr;
        *out_dmabuf_bytes = 0U;
        if (out_vk_dmabuf_key) {
            *out_vk_dmabuf_key = 0ULL;
        }

        const bool cacheable = (ob.bufferId != 0);
        BufferKey key{ob.streamId, ob.bufferId};
        if (cacheable) {
            auto it = buffer_cache_.find(key);
            if (it != buffer_cache_.end() && it->second.ahwb) {
                AHardwareBuffer_acquire(it->second.ahwb);
                *out_ahwb = it->second.ahwb;
                *out_dmabuf_bytes = it->second.dmabuf_bytes;
                if (out_vk_dmabuf_key) {
                    *out_vk_dmabuf_key = it->second.vk_dmabuf_key;
                }
                return true;
            }
        }
        if (ob.buffer.fds.empty() && ob.buffer.ints.empty()) {
            return false;
        }
        native_handle_t* nh = ::android::makeFromAidl(ob.buffer);
        if (!nh) {
            return false;
        }
        size_t dmabuf_bytes = 0;
        if (nh->numFds > 0 && nh->data[0] >= 0) {
            struct stat st{};
            if (::fstat(nh->data[0], &st) == 0 && st.st_size > 0) {
                dmabuf_bytes = static_cast<size_t>(st.st_size);
            }
        }
        const bool is_blob = (sm.config.format == StreamFormat::Blob ||
                              sm.config.format == StreamFormat::JpegR);
        uint32_t blob_w = sm.blob_buffer_size;
        if (is_blob && dmabuf_bytes > 0U && blob_w > dmabuf_bytes) {
            blob_w = static_cast<uint32_t>(dmabuf_bytes);
        }
        AHardwareBuffer_Desc desc{};
        desc.width = is_blob ? blob_w : sm.config.width;
        desc.height = is_blob ? 1U : sm.config.height;
        desc.layers = 1;
        desc.format = sm.ahwb_format;
        desc.usage = sm.usage;
        AHardwareBuffer* ahwb = nullptr;
        int rc = -1;
        const uint32_t aligned64 = (desc.width + 63U) & ~63U;
        const uint32_t aligned32 = (desc.width + 31U) & ~31U;
        const uint32_t stride_candidates[] = {desc.width, aligned64, aligned32, 0U};
        for (size_t ci = 0; ci < sizeof(stride_candidates) / sizeof(stride_candidates[0]); ++ci) {
            const uint32_t cand = stride_candidates[ci];
            bool dup = false;
            for (size_t pi = 0; pi < ci; ++pi) {
                if (stride_candidates[pi] == cand) {
                    dup = true;
                    break;
                }
            }
            if (dup) {
                continue;
            }
            desc.stride = cand;
            rc = AHardwareBuffer_createFromHandle(
                &desc, nh, AHARDWAREBUFFER_CREATE_FROM_HANDLE_METHOD_CLONE, &ahwb);
            if (rc == 0 && ahwb) {
                break;
            }
            if (ahwb) {
                AHardwareBuffer_release(ahwb);
            }
            ahwb = nullptr;
        }
        native_handle_delete(nh);
        if (rc != 0 || !ahwb) {
            return false;
        }
        uint64_t vk_key = 0ULL;
        if (cacheable) {
            auto existing = buffer_cache_.find(key);
            if (existing != buffer_cache_.end()) {
                if (existing->second.vk_dmabuf_key != 0ULL && evicted_vk_keys) {
                    evicted_vk_keys->push_back(existing->second.vk_dmabuf_key);
                }
                if (existing->second.ahwb) {
                    if (evicted_ahwbs) {
                        evicted_ahwbs->push_back(existing->second.ahwb);
                    } else {
                        AHardwareBuffer_release(existing->second.ahwb);
                    }
                }
                vk_key = next_out_dmabuf_key_++;
                existing->second = CachedBuffer{ahwb, desc.width, desc.height, desc.format,
                                                dmabuf_bytes, vk_key};
                AHardwareBuffer_acquire(ahwb);
            } else if (buffer_cache_.size() < kMaxBufferCacheEntries) {
                vk_key = next_out_dmabuf_key_++;
                buffer_cache_.emplace(
                    key, CachedBuffer{ahwb, desc.width, desc.height, desc.format, dmabuf_bytes,
                                      vk_key});
                AHardwareBuffer_acquire(ahwb);
            }
        }
        *out_ahwb = ahwb;
        *out_dmabuf_bytes = dmabuf_bytes;
        if (out_vk_dmabuf_key) {
            *out_vk_dmabuf_key = vk_key;
        }
        return true;
    }

    static bool validateAhbFdAndDesc(AHardwareBuffer* ahwb, const native_handle_t* nh,
                                     uint32_t width, uint32_t height, uint64_t* out_buf_size,
                                     AHardwareBuffer_Desc* out_desc) {
        if (!ahwb || !nh || nh->numFds < 1 || nh->data[0] < 0 || !out_buf_size || !out_desc) {
            return false;
        }
        struct stat st0{};
        if (::fstat(nh->data[0], &st0) != 0 || st0.st_size <= 0) {
            return false;
        }
        const int plane_fds = effectiveNv12PlaneFdCount(nh->data, nh->numFds, nh->numInts);
        for (int fi = 1; fi < plane_fds; ++fi) {
            if (nh->data[fi] < 0) {
                return false;
            }
            struct stat sti{};
            if (::fstat(nh->data[fi], &sti) != 0 || sti.st_dev != st0.st_dev ||
                sti.st_ino != st0.st_ino) {
                return false;
            }
        }
        AHardwareBuffer_Desc desc{};
        AHardwareBuffer_describe(ahwb, &desc);
        if (desc.width != width || desc.height != height) {
            return false;
        }
        *out_buf_size = static_cast<uint64_t>(st0.st_size);
        *out_desc = desc;
        return true;
    }

    static bool probeAhbNv12Layout(AHardwareBuffer* ahwb, const native_handle_t* nh, uint32_t width,
                                   uint32_t height, uint64_t* out_buf_size, uint32_t* out_y_offset,
                                   uint32_t* out_y_stride, uint32_t* out_uv_offset,
                                   uint32_t* out_uv_stride) {
        if (!ahwb || !nh || nh->numFds < 1 || nh->data[0] < 0 || !out_buf_size || !out_y_offset ||
            !out_y_stride || !out_uv_offset || !out_uv_stride) {
            return false;
        }
        struct stat st0{};
        if (::fstat(nh->data[0], &st0) != 0 || st0.st_size <= 0) {
            return false;
        }
        const int plane_fds = effectiveNv12PlaneFdCount(nh->data, nh->numFds, nh->numInts);
        for (int fi = 1; fi < plane_fds; ++fi) {
            if (nh->data[fi] < 0) {
                return false;
            }
            struct stat sti{};
            if (::fstat(nh->data[fi], &sti) != 0 || sti.st_dev != st0.st_dev ||
                sti.st_ino != st0.st_ino) {
                return false;
            }
        }
        const uint64_t buf_size = static_cast<uint64_t>(st0.st_size);
        AHardwareBuffer_Desc desc{};
        AHardwareBuffer_describe(ahwb, &desc);
        if (desc.width != width || desc.height != height) {
            return false;
        }
        uint32_t cros_y_off = 0U;
        uint32_t cros_y_stride = 0U;
        uint32_t cros_uv_off = 0U;
        uint32_t cros_uv_stride = 0U;
        if (tryParseCrosGrallocNv12Layout(nh->data, nh->numFds, nh->numInts, width, height,
                                          buf_size, &cros_y_off, &cros_y_stride, &cros_uv_off,
                                          &cros_uv_stride)) {
            *out_buf_size = buf_size;
            *out_y_offset = cros_y_off;
            *out_y_stride = cros_y_stride;
            *out_uv_offset = cros_uv_off;
            *out_uv_stride = cros_uv_stride;
            return true;
        }
        AHardwareBuffer_Planes planes{};
        if (AHardwareBuffer_lockPlanes(ahwb, AHARDWAREBUFFER_USAGE_CPU_WRITE_OFTEN, -1, nullptr,
                                       &planes) != 0) {
            return false;
        }
        bool ok = false;
        uint32_t y_stride = 0U;
        uint32_t uv_offset = 0U;
        if (planes.planeCount >= 3U && planes.planes[0].data && planes.planes[1].data &&
            planes.planes[2].data) {
            const uint32_t u_pstride = planes.planes[1].pixelStride;
            const uint32_t v_pstride = planes.planes[2].pixelStride;
            const uintptr_t y_addr = reinterpret_cast<uintptr_t>(planes.planes[0].data);
            const uintptr_t u_addr = reinterpret_cast<uintptr_t>(planes.planes[1].data);
            const uintptr_t v_addr = reinterpret_cast<uintptr_t>(planes.planes[2].data);
            const bool is_nv12 = (planes.planes[0].pixelStride == 1U && (y_addr & 4095U) == 0U &&
                                  u_pstride == 2U && v_pstride == 2U && v_addr == u_addr + 1U &&
                                  planes.planes[0].rowStride == planes.planes[1].rowStride &&
                                  planes.planes[1].rowStride == planes.planes[2].rowStride);
            y_stride = planes.planes[0].rowStride;
            if (is_nv12 && y_stride >= width && (y_stride & 3U) == 0U && u_addr > y_addr) {
                const uint64_t y_bytes = static_cast<uint64_t>(y_stride) * height;
                const uint64_t uv_bytes = static_cast<uint64_t>(y_stride) * (height / 2U);
                const uintptr_t uv_diff = u_addr - y_addr;
                if (uv_diff >= y_bytes && uv_diff <= UINT32_MAX && (uv_diff & 3U) == 0U &&
                    static_cast<uint64_t>(uv_diff) + uv_bytes <= buf_size) {
                    uv_offset = static_cast<uint32_t>(uv_diff);
                    ok = true;
                }
            }
        }
        int32_t probe_fence = -1;
        const int urc = AHardwareBuffer_unlock(ahwb, &probe_fence);
        if (probe_fence >= 0) {
            (void)sync_wait(probe_fence, kAcquireFenceTimeoutMs);
            ::close(probe_fence);
        }
        if (!ok || urc != 0) {
            return false;
        }
        *out_buf_size = buf_size;
        *out_y_offset = 0U;
        *out_y_stride = y_stride;
        *out_uv_offset = uv_offset;
        *out_uv_stride = y_stride;
        return true;
    }

    static bool copyNv12RowsToAhb(AHardwareBuffer* ahwb, const uint8_t* src_y, size_t src_y_stride,
                                  const uint8_t* src_uv, size_t src_uv_stride, uint32_t src_w,
                                  uint32_t src_h, int32_t* out_release_fence) {
        if (!ahwb || !src_y || !src_uv || src_w < 2U || src_h < 2U || src_y_stride < src_w ||
            src_uv_stride < src_w) {
            return false;
        }
        AHardwareBuffer_Desc desc{};
        AHardwareBuffer_describe(ahwb, &desc);
        AHardwareBuffer_Planes planes{};
        if (AHardwareBuffer_lockPlanes(ahwb, AHARDWAREBUFFER_USAGE_CPU_WRITE_OFTEN, -1, nullptr,
                                       &planes) != 0) {
            return false;
        }
        bool ok = false;
        const uint32_t copy_w = std::min(src_w, desc.width);
        const uint32_t copy_h = std::min(src_h, desc.height);
        const uint32_t ch = copy_h / 2U;
        const uint32_t cw = copy_w / 2U;
        if (planes.planeCount >= 3U && planes.planes[0].data && planes.planes[1].data &&
            planes.planes[2].data && planes.planes[0].rowStride >= copy_w) {
            const uint32_t u_pstride = std::max<uint32_t>(1U, planes.planes[1].pixelStride);
            const uint32_t v_pstride = std::max<uint32_t>(1U, planes.planes[2].pixelStride);
            if (cw == 0U || (planes.planes[1].rowStride >= (cw - 1U) * u_pstride + 1U &&
                             planes.planes[2].rowStride >= (cw - 1U) * v_pstride + 1U)) {
                uint8_t* dst_y = static_cast<uint8_t*>(planes.planes[0].data);
                for (uint32_t y = 0; y < copy_h; ++y) {
                    std::memcpy(dst_y + static_cast<size_t>(y) * planes.planes[0].rowStride,
                                src_y + static_cast<size_t>(y) * src_y_stride, copy_w);
                }
                uint8_t* dst_u = static_cast<uint8_t*>(planes.planes[1].data);
                uint8_t* dst_v = static_cast<uint8_t*>(planes.planes[2].data);
                const bool is_nv12 = (u_pstride == 2U && v_pstride == 2U && dst_v == dst_u + 1 &&
                                      planes.planes[1].rowStride == planes.planes[2].rowStride);
                const bool is_nv21 = (u_pstride == 2U && v_pstride == 2U && dst_u == dst_v + 1 &&
                                      planes.planes[1].rowStride == planes.planes[2].rowStride);
                const bool is_planar = (u_pstride == 1U && v_pstride == 1U);
                for (uint32_t y = 0; y < ch; ++y) {
                    const uint8_t* row_src_uv = src_uv + static_cast<size_t>(y) * src_uv_stride;
                    uint8_t* row_u = dst_u + static_cast<size_t>(y) * planes.planes[1].rowStride;
                    uint8_t* row_v = dst_v + static_cast<size_t>(y) * planes.planes[2].rowStride;
                    if (is_nv12) {
                        std::memcpy(row_u, row_src_uv, static_cast<size_t>(cw) * 2U);
                    } else if (is_nv21) {
                        uint32_t x = 0;
#if defined(__aarch64__)
                        for (; x + 8U <= cw; x += 8U) {
                            uint8x16_t v = vld1q_u8(row_src_uv + static_cast<size_t>(x) * 2U);
                            vst1q_u8(row_v + static_cast<size_t>(x) * 2U, vrev16q_u8(v));
                        }
#endif
                        for (; x < cw; ++x) {
                            row_v[static_cast<size_t>(x) * 2U] =
                                row_src_uv[static_cast<size_t>(x) * 2U + 1U];
                            row_v[static_cast<size_t>(x) * 2U + 1U] =
                                row_src_uv[static_cast<size_t>(x) * 2U];
                        }
                    } else if (is_planar) {
                        uint32_t x = 0;
#if defined(__aarch64__)
                        for (; x + 16U <= cw; x += 16U) {
                            uint8x16x2_t uv = vld2q_u8(row_src_uv + static_cast<size_t>(x) * 2U);
                            vst1q_u8(row_u + x, uv.val[0]);
                            vst1q_u8(row_v + x, uv.val[1]);
                        }
#endif
                        for (; x < cw; ++x) {
                            row_u[x] = row_src_uv[static_cast<size_t>(x) * 2U];
                            row_v[x] = row_src_uv[static_cast<size_t>(x) * 2U + 1U];
                        }
                    } else {
                        for (uint32_t x = 0; x < cw; ++x) {
                            row_u[static_cast<size_t>(x) * u_pstride] = row_src_uv[x * 2U];
                            row_v[static_cast<size_t>(x) * v_pstride] = row_src_uv[x * 2U + 1U];
                        }
                    }
                }
                ok = true;
            }
        }
        int urc = AHardwareBuffer_unlock(ahwb, out_release_fence);
        return ok && (urc == 0);
    }

    static bool writeOutputToHardwareBuffer(const QueuedOutputBuffer& qob, const OutputFrame* frame,
                                            int32_t* out_release_fence) {
        if (!frame || !qob.has_meta || !qob.ahwb) {
            return false;
        }
        AHardwareBuffer* ahwb = qob.ahwb;
        AHardwareBuffer_Desc desc{};
        AHardwareBuffer_describe(ahwb, &desc);

        if (frame->format == StreamFormat::Ycbcr420888 ||
            frame->format == StreamFormat::ImplementationDefined) {
            if (!frame->nv12.valid()) {
                return false;
            }
            const uint32_t copy_w = std::min(frame->nv12.width, desc.width);
            const uint32_t copy_h = std::min(frame->nv12.height, desc.height);
            const uint32_t ch = copy_h / 2U;
            const uint32_t cw = copy_w / 2U;
            const size_t src_y_stride =
                frame->nv12.y_stride >= frame->nv12.width ? frame->nv12.y_stride : frame->nv12.width;
            const size_t src_uv_stride =
                frame->nv12.uv_stride >= frame->nv12.width ? frame->nv12.uv_stride : frame->nv12.width;
            const bool src_bounds_ok =
                (copy_h == 0U ||
                 static_cast<size_t>(copy_h - 1U) * src_y_stride + copy_w <=
                     frame->nv12.y_plane.size()) &&
                (ch == 0U ||
                 static_cast<size_t>(ch - 1U) * src_uv_stride + static_cast<size_t>(cw) * 2U <=
                     frame->nv12.uv_plane.size());
            if (!src_bounds_ok) {
                return false;
            }
            return copyNv12RowsToAhb(ahwb, frame->nv12.y_plane.data(), src_y_stride,
                                     frame->nv12.uv_plane.data(), src_uv_stride, frame->nv12.width,
                                     frame->nv12.height, out_release_fence);
        }

        if (frame->format == StreamFormat::Raw16) {
            if (!frame->raw_copy.valid()) {
                return false;
            }
            const uint32_t copy_w = std::min(frame->raw_copy.width, desc.width);
            const uint32_t copy_h = std::min(frame->raw_copy.height, desc.height);
            const size_t row_bytes = static_cast<size_t>(copy_w) * sizeof(uint16_t);
            uint8_t* dst = nullptr;
            size_t stride_bytes = 0;
            bool locked = false;

            AHardwareBuffer_Planes planes{};
            if (AHardwareBuffer_lockPlanes(ahwb, AHARDWAREBUFFER_USAGE_CPU_WRITE_OFTEN, -1,
                                           nullptr, &planes) == 0) {
                locked = true;
                if (planes.planeCount >= 1U && planes.planes[0].data &&
                    planes.planes[0].rowStride >= row_bytes) {
                    dst = static_cast<uint8_t*>(planes.planes[0].data);
                    stride_bytes = planes.planes[0].rowStride;
                }
            } else {
                void* vaddr = nullptr;
                int32_t bpp = 0;
                int32_t bps = 0;
                if (AHardwareBuffer_lockAndGetInfo(ahwb, AHARDWAREBUFFER_USAGE_CPU_WRITE_OFTEN, -1,
                                                   nullptr, &vaddr, &bpp, &bps) == 0) {
                    locked = true;
                    if (vaddr && bps > 0 && static_cast<size_t>(bps) >= row_bytes) {
                        dst = static_cast<uint8_t*>(vaddr);
                        stride_bytes = static_cast<size_t>(bps);
                    }
                }
            }
            if (!locked) {
                return false;
            }
            bool copied = false;
            if (dst && stride_bytes >= row_bytes && copy_h > 0U) {
                const size_t required_bytes =
                    static_cast<size_t>(copy_h - 1U) * stride_bytes + row_bytes;
                if (qob.dmabuf_bytes == 0U || required_bytes <= qob.dmabuf_bytes) {
                    for (uint32_t y = 0; y < copy_h; ++y) {
                        std::memcpy(dst + static_cast<size_t>(y) * stride_bytes,
                                    frame->raw_copy.pixels.data() +
                                        static_cast<size_t>(y) * frame->raw_copy.width,
                                    row_bytes);
                    }
                    copied = true;
                }
            }
            int urc = AHardwareBuffer_unlock(ahwb, out_release_fence);
            return copied && (urc == 0);
        }

        if (frame->format == StreamFormat::Blob || frame->format == StreamFormat::JpegR) {
            void* vaddr = nullptr;
            int32_t bpp = 0;
            int32_t bps = 0;
            size_t mapped_cap = qob.dmabuf_bytes;
            int lock_rc = AHardwareBuffer_lockAndGetInfo(
                ahwb, AHARDWAREBUFFER_USAGE_CPU_WRITE_OFTEN, -1, nullptr, &vaddr, &bpp, &bps);
            if (lock_rc == 0) {
                if (!vaddr) {
                    (void)AHardwareBuffer_unlock(ahwb, out_release_fence);
                    return false;
                }
                if (bps > 0) {
                    const size_t mapper_cap = static_cast<size_t>(bps);
                    mapped_cap = (mapped_cap > 0U) ? std::min(mapped_cap, mapper_cap) : mapper_cap;
                }
            } else {
                if (AHardwareBuffer_lock(ahwb, AHARDWAREBUFFER_USAGE_CPU_WRITE_OFTEN, -1, nullptr,
                                         &vaddr) != 0) {
                    return false;
                }
                if (!vaddr) {
                    (void)AHardwareBuffer_unlock(ahwb, out_release_fence);
                    return false;
                }
            }

            size_t trailer_offset = 0;
            bool copied = false;
            if (mapped_cap > 0U &&
                OpenCameraProviderService::computeBlobTrailerLayout(
                    frame->jpeg_bytes.size(), qob.meta.explicit_blob_size, qob.meta.jpeg_max_size,
                    mapped_cap, &trailer_offset)) {
                std::memcpy(vaddr, frame->jpeg_bytes.data(), frame->jpeg_bytes.size());
                CameraJpegBlobTrailer trailer{};
                trailer.jpeg_blob_id = kCameraJpegBlobId;
                trailer.reserved = 0;
                trailer.jpeg_size = static_cast<uint32_t>(frame->jpeg_bytes.size());
                std::memcpy(static_cast<uint8_t*>(vaddr) + trailer_offset, &trailer,
                            sizeof(trailer));
                copied = true;
            }
            int urc = AHardwareBuffer_unlock(ahwb, out_release_fence);
            return copied && (urc == 0);
        }

        return false;
    }

    std::mutex state_mu_;
    std::mutex queue_mu_;
    std::mutex cb_mu_;
    std::mutex res_fmq_mu_;
    std::condition_variable queue_cv_;
    std::condition_variable idle_cv_;
    std::condition_variable flush_cv_;
    std::shared_ptr<OpenCameraProviderService> service_;
    std::string aidl_name_;
    std::shared_ptr<CameraSessionCore> session_;
    std::shared_ptr<ad::ICameraDeviceCallback> callback_;
    MetadataQueue req_queue_;
    MetadataQueue res_queue_;
    StaticCameraCharacteristics chars_;
    std::unordered_map<int32_t, StreamMeta> stream_configs_;
    std::unordered_map<BufferKey, CachedBuffer, BufferKeyHash> buffer_cache_;
    std::unordered_map<int32_t, StreamNv12Layout> stream_nv12_layout_cache_;
    uint64_t next_out_dmabuf_key_ = (1ULL << 63U) | 1ULL;
    std::vector<uint8_t> last_settings_;
    CaptureRequest cached_req_;
    int32_t cached_req_iso_base_ = 100;
    bool has_cached_req_ = false;
    std::deque<QueuedJob> pending_jobs_;
    bool worker_busy_ = false;
    bool stop_worker_ = false;
    std::mutex still_mu_;
    std::condition_variable still_cv_;
    std::condition_variable still_idle_cv_;
    std::deque<QueuedStillJob> pending_still_jobs_;
    bool still_busy_ = false;
    bool stop_still_worker_ = false;
    bool configuring_ = false;
    uint32_t in_flight_flush_ = 0U;
    std::atomic<bool> flushing_{false};
    std::atomic<bool> closed_{false};
    std::thread worker_;
    std::thread still_worker_;
};

struct SharedSerializedCharsCache {
    std::mutex mu;
    uint64_t version = 0ULL;
    std::unordered_map<std::string, ad::CameraMetadata> by_name;
};

class OpenCameraDeviceAidl : public ad::BnCameraDevice {
  public:
    OpenCameraDeviceAidl(std::shared_ptr<OpenCameraProviderService> service, std::string aidl_name,
                         std::shared_ptr<SharedSerializedCharsCache> chars_cache)
        : service_(std::move(service)),
          aidl_name_(std::move(aidl_name)),
          shared_chars_cache_(std::move(chars_cache)) {}

    ScopedAStatus getCameraCharacteristics(ad::CameraMetadata* metadata) override {
        if (!metadata) {
            return aidlStatus(ac::Status::ILLEGAL_ARGUMENT);
        }
        const uint64_t cur_ver =
            (service_ && service_->core()) ? service_->core()->characteristicsVersion() : 0ULL;
        if (shared_chars_cache_) {
            std::lock_guard<std::mutex> lk(shared_chars_cache_->mu);
            if (shared_chars_cache_->version != cur_ver) {
                shared_chars_cache_->by_name.clear();
                shared_chars_cache_->version = cur_ver;
            }
            auto it = shared_chars_cache_->by_name.find(aidl_name_);
            if (it != shared_chars_cache_->by_name.end()) {
                *metadata = it->second;
                return ScopedAStatus::ok();
            }
        }
        StaticCameraCharacteristics chars;
        Status st = service_->getCharacteristics(aidl_name_, &chars);
        if (!st.ok()) {
            return toAidlStatus(st);
        }
        ad::CameraMetadata serialized;
        serializeCharacteristics(chars, &serialized);
        if (shared_chars_cache_) {
            const uint64_t post_ver =
                (service_ && service_->core()) ? service_->core()->characteristicsVersion() : 0ULL;
            if (post_ver == cur_ver) {
                std::lock_guard<std::mutex> lk(shared_chars_cache_->mu);
                if (shared_chars_cache_->version != cur_ver) {
                    shared_chars_cache_->by_name.clear();
                    shared_chars_cache_->version = cur_ver;
                }
                shared_chars_cache_->by_name[aidl_name_] = serialized;
            }
        }
        *metadata = std::move(serialized);
        return ScopedAStatus::ok();
    }

    ScopedAStatus getPhysicalCameraCharacteristics(const std::string&,
                                                   ad::CameraMetadata*) override {
        return aidlStatus(ac::Status::OPERATION_NOT_SUPPORTED);
    }

    ScopedAStatus getResourceCost(ac::CameraResourceCost* cost) override {
        if (!cost) {
            return aidlStatus(ac::Status::ILLEGAL_ARGUMENT);
        }
        ProviderDeviceCost dev_cost;
        Status st = service_->getResourceCost(aidl_name_, &dev_cost);
        if (!st.ok()) {
            return toAidlStatus(st);
        }
        cost->resourceCost = dev_cost.resource_cost;
        cost->conflictingDevices = std::move(dev_cost.conflicting_devices);
        return ScopedAStatus::ok();
    }

    ScopedAStatus isStreamCombinationSupported(const ad::StreamConfiguration& streams,
                                               bool* supported) override {
        if (!supported) {
            return aidlStatus(ac::Status::ILLEGAL_ARGUMENT);
        }
        if (streams.streams.empty() || streams.streams.size() > 8U) {
            *supported = false;
            return ScopedAStatus::ok();
        }
        StaticCameraCharacteristics chars;
        if (!service_->getCharacteristics(aidl_name_, &chars).ok()) {
            *supported = false;
            return ScopedAStatus::ok();
        }
        std::vector<StreamConfig> cfgs;
        cfgs.reserve(streams.streams.size());
        for (const auto& s : streams.streams) {
            if (s.width <= 0 || s.height <= 0) {
                *supported = false;
                return ScopedAStatus::ok();
            }
            StreamConfig sc;
            sc.stream_id = s.id;
            sc.width = static_cast<uint32_t>(s.width);
            sc.height = static_cast<uint32_t>(s.height);
            sc.format = mapAidlStreamFormat(s);
            sc.use_case = mapAidlUseCase(s);
            sc.max_resolution = isAidlStreamMaxResolution(s, chars);
            cfgs.push_back(sc);
        }
        *supported = service_->isStreamCombinationSupported(aidl_name_, cfgs);
        return ScopedAStatus::ok();
    }

    ScopedAStatus isStreamCombinationWithSettingsSupported(const ad::StreamConfiguration& streams,
                                                           bool* supported) override {
        return isStreamCombinationSupported(streams, supported);
    }

    ScopedAStatus getSessionCharacteristics(const ad::StreamConfiguration& streams,
                                            ad::CameraMetadata* metadata) override {
        bool supported = false;
        ScopedAStatus st = isStreamCombinationSupported(streams, &supported);
        if (!st.isOk()) {
            return st;
        }
        if (!supported) {
            return aidlStatus(ac::Status::ILLEGAL_ARGUMENT);
        }
        return getCameraCharacteristics(metadata);
    }

    ScopedAStatus constructDefaultRequestSettings(ad::RequestTemplate tmpl,
                                                  ad::CameraMetadata* metadata) override {
        if (!metadata) {
            return aidlStatus(ac::Status::ILLEGAL_ARGUMENT);
        }
        CaptureRequest defaults = service_->buildDefaultRequest(fromAidlTemplate(tmpl));
        serializeDefaultTemplate(defaults, tmpl, metadata);
        return ScopedAStatus::ok();
    }

    ScopedAStatus open(const std::shared_ptr<ad::ICameraDeviceCallback>& callback,
                       std::shared_ptr<ad::ICameraDeviceSession>* session) override {
        if (!callback || !session) {
            return aidlStatus(ac::Status::ILLEGAL_ARGUMENT);
        }
        std::shared_ptr<CameraSessionCore> core_session;
        Status st = service_->openSession(aidl_name_, &core_session);
        if (!st.ok()) {
            return toAidlStatus(st);
        }
        core_session->setPreferNv12Preview(true);
        *session = ndk::SharedRefBase::make<OpenCameraDeviceSessionAidl>(
            service_, aidl_name_, std::move(core_session), callback);
        return ScopedAStatus::ok();
    }

    ScopedAStatus openInjectionSession(const std::shared_ptr<ad::ICameraDeviceCallback>&,
                                       std::shared_ptr<ad::ICameraInjectionSession>*) override {
        return aidlStatus(ac::Status::OPERATION_NOT_SUPPORTED);
    }

    ScopedAStatus setTorchMode(bool on) override {
        return toAidlStatus(service_->setTorchMode(aidl_name_, on));
    }

    ScopedAStatus turnOnTorchWithStrengthLevel(int32_t level) override {
        return toAidlStatus(service_->turnOnTorchWithStrengthLevel(aidl_name_, level));
    }

    ScopedAStatus getTorchStrengthLevel(int32_t* level) override {
        if (!level) {
            return aidlStatus(ac::Status::ILLEGAL_ARGUMENT);
        }
        *level = service_->getTorchStrengthLevel(aidl_name_);
        return ScopedAStatus::ok();
    }

  private:
    std::shared_ptr<OpenCameraProviderService> service_;
    std::string aidl_name_;
    std::shared_ptr<SharedSerializedCharsCache> shared_chars_cache_;
};

class OpenCameraProviderAidl : public ap::BnCameraProvider {
  public:
    explicit OpenCameraProviderAidl(std::shared_ptr<CameraProviderCore> core)
        : service_(std::make_shared<OpenCameraProviderService>(std::move(core))),
          cb_state_(std::make_shared<AidlCallbackState>()),
          chars_cache_(std::make_shared<SharedSerializedCharsCache>()) {}

    ~OpenCameraProviderAidl() override {
        {
            std::lock_guard<std::mutex> lock(cb_state_->mu);
            cb_state_->callback.reset();
        }
        service_->setStatusCallback(nullptr);
        service_->setTorchStatusCallback(nullptr);
    }

    ScopedAStatus setCallback(const std::shared_ptr<ap::ICameraProviderCallback>& cb) override {
        {
            std::lock_guard<std::mutex> lock(cb_state_->mu);
            cb_state_->callback = cb;
        }
        if (cb) {
            std::weak_ptr<AidlCallbackState> weak_cb = cb_state_;
            service_->setStatusCallback(
                [weak_cb](const std::string& aidl_name, bool present) {
                    auto st = weak_cb.lock();
                    if (!st) {
                        return;
                    }
                    std::shared_ptr<ap::ICameraProviderCallback> target;
                    {
                        std::lock_guard<std::mutex> lock(st->mu);
                        target = st->callback;
                    }
                    if (target) {
                        ac::CameraDeviceStatus status = present
                                                            ? ac::CameraDeviceStatus::PRESENT
                                                            : ac::CameraDeviceStatus::NOT_PRESENT;
                        (void)target->cameraDeviceStatusChange(aidl_name, status);
                    }
                });
            service_->setTorchStatusCallback(
                [weak_cb](const std::string& aidl_name, TorchModeState tstate) {
                    auto st = weak_cb.lock();
                    if (!st) {
                        return;
                    }
                    std::shared_ptr<ap::ICameraProviderCallback> target;
                    {
                        std::lock_guard<std::mutex> lock(st->mu);
                        target = st->callback;
                    }
                    if (target) {
                        ac::TorchModeStatus status = ac::TorchModeStatus::NOT_AVAILABLE;
                        if (tstate == TorchModeState::AvailableOff) {
                            status = ac::TorchModeStatus::AVAILABLE_OFF;
                        } else if (tstate == TorchModeState::AvailableOn) {
                            status = ac::TorchModeStatus::AVAILABLE_ON;
                        }
                        (void)target->torchModeStatusChange(aidl_name, status);
                    }
                });
        } else {
            service_->setStatusCallback(nullptr);
            service_->setTorchStatusCallback(nullptr);
        }
        return ScopedAStatus::ok();
    }

    ScopedAStatus getVendorTags(std::vector<ac::VendorTagSection>* tags) override {
        if (tags) {
            tags->clear();
        }
        return ScopedAStatus::ok();
    }

    ScopedAStatus getCameraIdList(std::vector<std::string>* names) override {
        if (!names) {
            return aidlStatus(ac::Status::ILLEGAL_ARGUMENT);
        }
        *names = service_->getCameraIdList();
        return ScopedAStatus::ok();
    }

    ScopedAStatus getCameraDeviceInterface(const std::string& name,
                                           std::shared_ptr<ad::ICameraDevice>* device) override {
        if (!device) {
            return aidlStatus(ac::Status::ILLEGAL_ARGUMENT);
        }
        StaticCameraCharacteristics chars;
        Status st = service_->getCharacteristics(name, &chars);
        if (!st.ok()) {
            return toAidlStatus(st);
        }
        *device = ndk::SharedRefBase::make<OpenCameraDeviceAidl>(
            service_, OpenCameraProviderService::toAidlDeviceName(chars.camera_id), chars_cache_);
        return ScopedAStatus::ok();
    }

    ScopedAStatus notifyDeviceStateChange(int64_t) override { return ScopedAStatus::ok(); }

    ScopedAStatus getConcurrentCameraIds(
        std::vector<ap::ConcurrentCameraIdCombination>* combinations) override {
        if (combinations) {
            combinations->clear();
        }
        return ScopedAStatus::ok();
    }

    ScopedAStatus isConcurrentStreamCombinationSupported(
        const std::vector<ap::CameraIdAndStreamCombination>&, bool* supported) override {
        if (supported) {
            *supported = false;
        }
        return ScopedAStatus::ok();
    }

  private:
    struct AidlCallbackState {
        std::mutex mu;
        std::shared_ptr<ap::ICameraProviderCallback> callback;
    };

    std::shared_ptr<OpenCameraProviderService> service_;
    std::shared_ptr<AidlCallbackState> cb_state_;
    std::shared_ptr<SharedSerializedCharsCache> chars_cache_;
};

}

std::shared_ptr<ap::ICameraProvider> createOpenCameraProviderAidl(
    std::shared_ptr<CameraProviderCore> core) {
    return ndk::SharedRefBase::make<OpenCameraProviderAidl>(std::move(core));
}

#endif

}
