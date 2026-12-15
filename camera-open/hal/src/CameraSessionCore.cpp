/*
 * SPDX-FileCopyrightText: 2026 The LineageOS Project
 * SPDX-License-Identifier: Apache-2.0
 */

#include "mindone/cam/hal/CameraSessionCore.h"
#include "mindone/cam/BurstAlignMerge.h"
#include "mindone/cam/JpegEncoder.h"
#include "mindone/cam/UltraHdrGainmap.h"
#include "mindone/cam/YuvEncoder.h"
#include "mindone/cam/hal/HallFlipMonitor.h"
#include "mindone/cam/hal/OisController.h"
#include "mindone/cam/hal/V4l2CaptureBackend.h"

#include <algorithm>
#include <cmath>

namespace mindone::cam::hal {

namespace {

StatsGrid extractStatsGrid(const RawImage& raw, uint32_t cols, uint32_t rows) {
    StatsGrid g;
    uint32_t cell = raw.is_quad_bayer ? 4U : 2U;
    if (!raw.valid() || cols == 0 || rows == 0 || raw.width < cell || raw.height < cell) {
        return g;
    }
    g.cols = std::min(cols, raw.width / cell);
    g.rows = std::min(rows, raw.height / cell);
    if (g.cols == 0 || g.rows == 0) {
        return g;
    }
    size_t ncells = static_cast<size_t>(g.cols) * g.rows;
    g.linear_rgb.assign(ncells, {});
    g.sharpness.assign(ncells, 0.0f);

    uint32_t step_x = std::max(cell, raw.width / g.cols);
    uint32_t step_y = std::max(cell, raw.height / g.rows);
    uint64_t clipped = 0;
    uint64_t sampled = 0;
    uint32_t half = cell / 2U;
    uint32_t align_mask = ~(cell - 1U);

    for (uint32_t cy = 0; cy < g.rows; ++cy) {
        uint32_t y = std::min(cy * step_y, raw.height - cell) & align_mask;
        for (uint32_t cx = 0; cx < g.cols; ++cx) {
            uint32_t x = std::min(cx * step_x, raw.width - cell) & align_mask;
            float ch_val[4] = {0.0f, 0.0f, 0.0f, 0.0f};
            for (uint32_t dy = 0; dy < 2U; ++dy) {
                for (uint32_t dx = 0; dx < 2U; ++dx) {
                    uint32_t px = x + dx * half;
                    uint32_t py = y + dy * half;
                    uint8_t ch = cfaChannelAt(raw.cfa, dx, dy);
                    float bl = raw.black_level[ch];
                    float denom = std::max(raw.white_level - bl, 1.0f);
                    ch_val[ch] = std::max(
                                     static_cast<float>(
                                         raw.pixels[static_cast<size_t>(py) * raw.width + px]) -
                                         bl,
                                     0.0f) /
                                 denom;
                }
            }
            float r = ch_val[0];
            float g1 = ch_val[1];
            float g2 = ch_val[2];
            float b = ch_val[3];
            float gr = 0.5f * (g1 + g2);
            size_t idx = static_cast<size_t>(cy) * g.cols + cx;
            g.linear_rgb[idx] = {r, gr, b};
            g.sharpness[idx] = std::abs(g1 - g2);
            if (r >= 0.98f || gr >= 0.98f || b >= 0.98f) {
                clipped++;
            }
            sampled++;
        }
    }
    g.highlight_clipped_fraction =
        sampled > 0 ? static_cast<float>(clipped) / static_cast<float>(sampled) : 0.0f;
    return g;
}

RgbImageU8 resizeRgbBilinear(const RgbImageU8& src, uint32_t dst_w, uint32_t dst_h) {
    if (!src.valid() || dst_w == 0 || dst_h == 0 || (src.width == dst_w && src.height == dst_h)) {
        return src;
    }
    RgbImageU8 dst;
    dst.width = dst_w;
    dst.height = dst_h;
    dst.rgb.resize(static_cast<size_t>(dst_w) * dst_h * 3U);
    float sx = dst_w > 1 ? static_cast<float>(src.width - 1U) / static_cast<float>(dst_w - 1U) : 0.0f;
    float sy = dst_h > 1 ? static_cast<float>(src.height - 1U) / static_cast<float>(dst_h - 1U) : 0.0f;
    for (uint32_t y = 0; y < dst_h; ++y) {
        float fy = static_cast<float>(y) * sy;
        uint32_t y0 = static_cast<uint32_t>(fy);
        uint32_t y1 = std::min(y0 + 1U, src.height - 1U);
        float ty = fy - static_cast<float>(y0);
        for (uint32_t x = 0; x < dst_w; ++x) {
            float fx = static_cast<float>(x) * sx;
            uint32_t x0 = static_cast<uint32_t>(fx);
            uint32_t x1 = std::min(x0 + 1U, src.width - 1U);
            float tx = fx - static_cast<float>(x0);
            size_t o = (static_cast<size_t>(y) * dst_w + x) * 3U;
            size_t i00 = (static_cast<size_t>(y0) * src.width + x0) * 3U;
            size_t i10 = (static_cast<size_t>(y0) * src.width + x1) * 3U;
            size_t i01 = (static_cast<size_t>(y1) * src.width + x0) * 3U;
            size_t i11 = (static_cast<size_t>(y1) * src.width + x1) * 3U;
            for (int c = 0; c < 3; ++c) {
                float top = src.rgb[i00 + c] * (1.0f - tx) + src.rgb[i10 + c] * tx;
                float bot = src.rgb[i01 + c] * (1.0f - tx) + src.rgb[i11 + c] * tx;
                dst.rgb[o + c] =
                    static_cast<uint8_t>(std::clamp(top * (1.0f - ty) + bot * ty, 0.0f, 255.0f));
            }
        }
    }
    return dst;
}

RgbImageF32 resizeLinearBilinear(const RgbImageF32& src, uint32_t dst_w, uint32_t dst_h) {
    if (!src.valid() || dst_w == 0 || dst_h == 0 || (src.width == dst_w && src.height == dst_h)) {
        return src;
    }
    RgbImageF32 dst;
    dst.width = dst_w;
    dst.height = dst_h;
    dst.rgb.resize(static_cast<size_t>(dst_w) * dst_h * 3U);
    float sx = dst_w > 1 ? static_cast<float>(src.width - 1U) / static_cast<float>(dst_w - 1U) : 0.0f;
    float sy = dst_h > 1 ? static_cast<float>(src.height - 1U) / static_cast<float>(dst_h - 1U) : 0.0f;
    for (uint32_t y = 0; y < dst_h; ++y) {
        float fy = static_cast<float>(y) * sy;
        uint32_t y0 = static_cast<uint32_t>(fy);
        uint32_t y1 = std::min(y0 + 1U, src.height - 1U);
        float ty = fy - static_cast<float>(y0);
        for (uint32_t x = 0; x < dst_w; ++x) {
            float fx = static_cast<float>(x) * sx;
            uint32_t x0 = static_cast<uint32_t>(fx);
            uint32_t x1 = std::min(x0 + 1U, src.width - 1U);
            float tx = fx - static_cast<float>(x0);
            size_t o = (static_cast<size_t>(y) * dst_w + x) * 3U;
            size_t i00 = (static_cast<size_t>(y0) * src.width + x0) * 3U;
            size_t i10 = (static_cast<size_t>(y0) * src.width + x1) * 3U;
            size_t i01 = (static_cast<size_t>(y1) * src.width + x0) * 3U;
            size_t i11 = (static_cast<size_t>(y1) * src.width + x1) * 3U;
            for (int c = 0; c < 3; ++c) {
                float top = src.rgb[i00 + c] * (1.0f - tx) + src.rgb[i10 + c] * tx;
                float bot = src.rgb[i01 + c] * (1.0f - tx) + src.rgb[i11 + c] * tx;
                dst.rgb[o + c] = std::max(0.0f, top * (1.0f - ty) + bot * ty);
            }
        }
    }
    return dst;
}

RollingShutterMesh makeIdentityMesh(uint64_t sof_ns, uint32_t w, uint32_t h) {
    RollingShutterMesh mesh;
    mesh.frame_sof_ns = sof_ns;
    mesh.width = w;
    mesh.height = h;
    mesh.num_slices = 1;
    mesh.homographies = {Matrix3x3{}};
    return mesh;
}

}

ZslRingBuffer::ZslRingBuffer(size_t capacity) : capacity_(std::max<size_t>(capacity, 1)) {}

void ZslRingBuffer::push(CapturedFrame frame) {
    if (ring_.size() >= capacity_) {
        ring_.pop_front();
    }
    ring_.push_back(std::move(frame));
}

const CapturedFrame* ZslRingBuffer::latest() const {
    return ring_.empty() ? nullptr : &ring_.back();
}

std::vector<CapturedFrame> ZslRingBuffer::snapshotBurst(size_t max_frames) const {
    std::vector<CapturedFrame> out;
    if (ring_.empty() || max_frames == 0) {
        return out;
    }
    size_t count = std::min(max_frames, ring_.size());
    out.reserve(count);
    for (size_t i = ring_.size() - count; i < ring_.size(); ++i) {
        out.push_back(ring_[i]);
    }
    return out;
}

void ZslRingBuffer::clear() {
    ring_.clear();
}

bool FlipSensorArbiter::acquire(const std::string& camera_id) {
    std::lock_guard<std::mutex> lock(mu_);
    if (absent_.count(camera_id) != 0U || !owner_.empty()) {
        return false;
    }
    owner_ = camera_id;
    return true;
}

void FlipSensorArbiter::release(const std::string& camera_id) {
    std::lock_guard<std::mutex> lock(mu_);
    if (owner_ == camera_id) {
        owner_.clear();
    }
}

void FlipSensorArbiter::forceRelease(const std::string& camera_id) {
    std::lock_guard<std::mutex> lock(mu_);
    if (owner_ == camera_id) {
        owner_.clear();
    }
}

void FlipSensorArbiter::setAbsentCameras(const std::set<std::string>& absent) {
    std::lock_guard<std::mutex> lock(mu_);
    absent_ = absent;
}

bool FlipSensorArbiter::isCameraPresent(const std::string& camera_id) const {
    std::lock_guard<std::mutex> lock(mu_);
    return absent_.count(camera_id) == 0U;
}

std::string FlipSensorArbiter::activeOwner() const {
    std::lock_guard<std::mutex> lock(mu_);
    return owner_;
}

CameraSessionCore::CameraSessionCore(SensorProfile profile, LogicalCameraInfo logical,
                                     std::shared_ptr<ICaptureBackend> backend,
                                     std::shared_ptr<IIspPipeline> isp,
                                     std::shared_ptr<IVideoEncoderBridge> video_bridge,
                                     size_t zsl_capacity)
    : profile_(std::move(profile)),
      logical_(std::move(logical)),
      characteristics_(StaticMetadataBuilder::build(profile_, logical_)),
      backend_(std::move(backend)),
      isp_(isp ? std::move(isp) : std::make_shared<gpu::VulkanIspPipeline>()),
      vk_isp_(std::dynamic_pointer_cast<gpu::VulkanIspPipeline>(isp_)),
      video_bridge_(std::move(video_bridge)),
      three_a_(profile_),
      zsl_(zsl_capacity),
      flipped_front_(logical_.facing_front) {}

CameraSessionCore::~CameraSessionCore() {
    close();
}

Status CameraSessionCore::open() {
    std::lock_guard<std::mutex> lock(mu_);
    if (state_ != SessionState::Closed) {
        return Status::Error(ErrorCode::InvalidState, "session already open");
    }
    if (!backend_) {
        return Status::Error(ErrorCode::HardwareError, "capture backend is null");
    }
    if (vk_isp_) {
        (void)vk_isp_->initialize();
    }
    Status st = backend_->open(profile_);
    if (!st.ok()) {
        return st;
    }
    if (auto v4l2 = std::dynamic_pointer_cast<V4l2CaptureBackend>(backend_)) {
        const bool hw_flip_180 =
            flipped_front_ && (logical_.orientation_deg == profile_.flip_hinge.rear_orientation);
        (void)v4l2->setFlipOrientation(hw_flip_180, hw_flip_180);
    }
    three_a_.reset(profile_);
    zsl_.clear();
    torch_active_ = false;
    flush_requested_.store(false, std::memory_order_release);
    state_ = SessionState::Opened;
    return Status::Ok();
}

const SensorMode* CameraSessionCore::selectModeForStreams(const std::vector<StreamConfig>& streams,
                                                          bool max_res) const {
    if (max_res) {
        for (const auto& m : profile_.modes) {
            if (m.is_quad_bayer && m.width == profile_.full_width) {
                return &m;
            }
        }
    }
    bool video_16_9 = false;
    bool high_fps = false;
    for (const auto& s : streams) {
        if (s.use_case == StreamUseCase::VideoRecord) {
            if (s.width <= 1920 && s.height <= 1080) {
                high_fps = true;
            } else {
                video_16_9 = true;
            }
        }
    }
    if (high_fps) {
        if (const SensorMode* m = profile_.findMode(2)) return m;
    }
    if (video_16_9) {
        if (const SensorMode* m = profile_.findMode(1)) return m;
    }
    return profile_.modes.empty() ? nullptr : &profile_.modes[0];
}

Status CameraSessionCore::configureStreams(const std::vector<StreamConfig>& streams) {
    std::lock_guard<std::mutex> lock(mu_);
    if (state_ == SessionState::Closed) {
        return Status::Error(ErrorCode::InvalidState, "session is closed");
    }
    if (streams.empty()) {
        return Status::Error(ErrorCode::InvalidArgument, "stream list is empty");
    }

    bool needs_max_res = false;
    bool next_has_video = false;
    uint32_t video_w = 0;
    uint32_t video_h = 0;
    bool video_hlg10 = false;
    uint32_t eis_w = 1920;
    uint32_t eis_h = 1080;

    std::unordered_map<int32_t, StreamConfig> next_streams;
    for (const auto& s : streams) {
        if (s.stream_id < 0 || s.width == 0 || s.height == 0) {
            return Status::Error(ErrorCode::InvalidArgument, "invalid stream dimensions or id");
        }
        if (s.max_resolution && !characteristics_.supports_ultra_high_res) {
            return Status::Error(ErrorCode::UnsupportedFormat, "max_resolution unsupported");
        }
        if (s.max_resolution) {
            needs_max_res = true;
        }
        if (s.use_case == StreamUseCase::VideoRecord) {
            next_has_video = true;
            video_w = s.width;
            video_h = s.height;
            video_hlg10 = s.dynamic_range_hlg10;
            eis_w = s.width;
            eis_h = s.height;
        } else if (!next_has_video && (s.format == StreamFormat::Ycbcr420888 ||
                                       s.format == StreamFormat::ImplementationDefined)) {
            eis_w = s.width;
            eis_h = s.height;
        }
        if (!next_streams.emplace(s.stream_id, s).second) {
            return Status::Error(ErrorCode::InvalidArgument, "duplicate stream_id");
        }
    }

    const SensorMode* chosen = selectModeForStreams(streams, needs_max_res);
    if (!chosen) {
        return Status::Error(ErrorCode::HardwareError, "no matching sensor mode available");
    }

    if (auto v4l2 = std::dynamic_pointer_cast<V4l2CaptureBackend>(backend_)) {
        const bool hw_flip_180 =
            flipped_front_ && (logical_.orientation_deg == profile_.flip_hinge.rear_orientation);
        (void)v4l2->setFlipOrientation(hw_flip_180, hw_flip_180);
    }

    Status st = backend_->configureMode(*chosen);
    if (!st.ok()) {
        return st;
    }

    if (next_has_video && video_bridge_) {
        uint32_t fps = static_cast<uint32_t>(std::min(chosen->max_fps, 60.0f));
        Status vst = video_bridge_->configure(video_w, video_h, fps, video_hlg10);
        if (!vst.ok()) {
            return vst;
        }
    }

    VideoEisConfig ecfg;
    ecfg.frame_width = eis_w;
    ecfg.frame_height = eis_h;
    ecfg.focal_length_px =
        static_cast<float>(eis_w) * (profile_.focal_length_mm /
                                     std::max(characteristics_.physical_width_mm, 1.0f));
    ecfg.readout_time_ns = chosen->readout_time_ns > 0ULL ? chosen->readout_time_ns : 11500000ULL;
    ecfg.flipped_front = flipped_front_;
    ecfg.enable_ois_fusion = (ois_ != nullptr);
    eis_.reset(ecfg);

    has_video_stream_ = next_has_video;
    active_mode_ = *chosen;
    streams_ = std::move(next_streams);
    zsl_.clear();
    flush_requested_.store(false, std::memory_order_release);
    state_ = SessionState::Configured;
    return Status::Ok();
}

void CameraSessionCore::pushGyroSample(const ImuGyroSample& sample) {
    std::lock_guard<std::mutex> lock(mu_);
    eis_.pushGyroSample(sample);
}

Status CameraSessionCore::processCaptureRequest(const CaptureRequest& request,
                                                CaptureResult* out_result) {
    if (flush_requested_.load(std::memory_order_acquire)) {
        return Status::Error(ErrorCode::InvalidState, "capture request aborted by flush");
    }
    std::lock_guard<std::mutex> lock(mu_);
    if (flush_requested_.load(std::memory_order_acquire)) {
        return Status::Error(ErrorCode::InvalidState, "capture request aborted by flush");
    }
    if (!out_result) {
        return Status::Error(ErrorCode::InvalidArgument, "out_result is null");
    }
    if (state_ != SessionState::Configured && state_ != SessionState::Streaming) {
        return Status::Error(ErrorCode::InvalidState, "session not configured");
    }
    if (request.output_stream_ids.empty()) {
        return Status::Error(ErrorCode::InvalidArgument, "request has no output streams");
    }
    for (int32_t sid : request.output_stream_ids) {
        if (streams_.find(sid) == streams_.end()) {
            return Status::Error(ErrorCode::InvalidArgument, "unknown output stream_id");
        }
    }

    if (state_ == SessionState::Configured) {
        Status st = backend_->startStreaming();
        if (!st.ok()) {
            return st;
        }
        state_ = SessionState::Streaming;
    }

    if (auto flash = std::dynamic_pointer_cast<IFlashDriver>(backend_)) {
        if (request.android_flash_mode == 2U) {
            if (!torch_active_) {
                (void)flash->setTorch(true);
                torch_active_ = true;
            }
        } else {
            if (torch_active_) {
                (void)flash->setTorch(false);
                torch_active_ = false;
            }
            if (request.android_flash_mode == 1U) {
                (void)flash->armStrobe(300U);
            }
        }
    }

    CapturedFrame frame;
    Status dq = backend_->dequeueFrame(&frame);
    if (!dq.ok()) {
        return dq;
    }
    if (flush_requested_.load(std::memory_order_acquire)) {
        return Status::Error(ErrorCode::InvalidState, "capture request aborted by flush");
    }

    ThreeAInput in_3a;
    in_3a.frame_number = request.frame_number;
    in_3a.sof_boottime_ns = frame.sof_boottime_ns;
    in_3a.af_mode = request.af_mode;
    in_3a.af_trigger_start = request.af_trigger;
    in_3a.ae_lock = request.ae_lock;
    in_3a.awb_lock = request.awb_lock;
    in_3a.flipped_front = flipped_front_;
    in_3a.current_vcm_code = frame.vcm_code;
    in_3a.current_exposure_ns = frame.exposure_ns;
    in_3a.current_analog_gain = frame.analog_gain;
    in_3a.accel_mps2 = frame.accel_mps2;
    in_3a.gyro_rps = frame.gyro_rps;
    in_3a.pdaf = frame.pdaf;
    in_3a.stats = extractStatsGrid(frame.raw, 32, 24);

    ThreeAOutput out_3a = three_a_.process(in_3a);

    uint64_t eff_exp_ns =
        (request.ae_off && request.manual_exposure_ns > 0ULL)
            ? request.manual_exposure_ns
            : out_3a.target_exposure_ns;
    float eff_gain =
        (request.ae_off && request.manual_analog_gain > 0.0f)
            ? request.manual_analog_gain
            : out_3a.target_analog_gain;
    uint64_t min_frame_dur_ns =
        active_mode_.max_fps > 0.0f
            ? static_cast<uint64_t>(1e9 / static_cast<double>(active_mode_.max_fps))
            : 33333333ULL;

    uint64_t applied_frame_dur_ns = std::max(min_frame_dur_ns, eff_exp_ns);
    if (auto sensor = std::dynamic_pointer_cast<ISensorDriver>(backend_)) {
        (void)sensor->applyExposure(eff_exp_ns, eff_gain, applied_frame_dur_ns);
    }
    if (auto actuator = std::dynamic_pointer_cast<IActuatorDriver>(backend_)) {
        (void)actuator->moveTo(out_3a.target_vcm_code);
    }

    OisRequestMode eff_ois_mode = out_3a.ois_mode;
    if (request.android_ois_mode == 0) {
        eff_ois_mode = OisRequestMode::Center;
    } else if (request.android_ois_mode == 1) {
        eff_ois_mode =
            has_video_stream_ ? OisRequestMode::StabilizeVideo : OisRequestMode::StabilizeStill;
    }

    if (ois_) {
        (void)ois_->setMode(eff_ois_mode);
        if (auto ois_ctrl = std::dynamic_pointer_cast<OisController>(ois_)) {
            (void)ois_ctrl->pollAndFeedEis(&eis_, frame.sof_boottime_ns);
        }
    } else if (auto ois = std::dynamic_pointer_cast<IOisDriver>(backend_)) {
        (void)ois->setMode(eff_ois_mode);
    }

    eis_.pushGyroSample({frame.sof_boottime_ns, frame.gyro_rps});
    zsl_.push(frame);

    LinearIspConfig isp_cfg;
    isp_cfg.cct_kelvin = out_3a.estimated_cct;
    isp_cfg.wb_gains = out_3a.wb_gains;
    isp_cfg.analog_gain = frame.analog_gain;
    isp_cfg.exposure_ev_offset = out_3a.exposure_ev_compensation;

    bool has_still_blob = false;
    bool need_linear = false;
    bool need_still_isp = false;
    for (int32_t sid : request.output_stream_ids) {
        const StreamConfig& sc = streams_[sid];
        if (sc.format == StreamFormat::Blob || sc.format == StreamFormat::JpegR) {
            has_still_blob = true;
            need_still_isp = true;
        } else if (sc.format == StreamFormat::Ycbcr420888 ||
                   sc.format == StreamFormat::ImplementationDefined) {
            bool can_use_video_pipe =
                (vk_isp_ != nullptr) && (sc.width >= 2U) && (sc.height >= 2U) &&
                ((sc.width & 1U) == 0U) && ((sc.height & 1U) == 0U) &&
                (request.enable_video_eis || sc.use_case == StreamUseCase::VideoRecord);
            if (!can_use_video_pipe) {
                need_still_isp = true;
            }
        }
        if (sc.format == StreamFormat::JpegR) {
            need_linear = true;
        }
    }

    *out_result = {};
    out_result->frame_number = request.frame_number;
    out_result->sensor_timestamp_ns = frame.sof_boottime_ns;
    out_result->three_a = out_3a;
    out_result->reported_ois_mode = OisController::toAndroidOisMode(eff_ois_mode);
    out_result->applied_exposure_ns = eff_exp_ns;
    out_result->applied_frame_duration_ns = applied_frame_dur_ns;
    const uint64_t readout_ns =
        active_mode_.readout_time_ns > 0ULL ? active_mode_.readout_time_ns : 11500000ULL;
    out_result->rolling_shutter_skew_ns = std::min(readout_ns, applied_frame_dur_ns);
    out_result->applied_analog_gain = eff_gain;
    out_result->applied_vcm_code = out_3a.target_vcm_code;
    out_result->lens_moving =
        (out_3a.af_state == AfState::PassiveScan || out_3a.af_state == AfState::ActiveScan ||
         out_3a.target_vcm_code != frame.vcm_code);
    out_result->applied_flash_mode = request.android_flash_mode;
    out_result->applied_control_mode =
        request.android_control_mode >= 0
            ? static_cast<uint8_t>(request.android_control_mode)
            : (request.ae_off ? 0U : (request.enable_hdr_plus ? 2U : 1U));
    out_result->applied_ae_mode = request.android_ae_mode >= 0
                                      ? static_cast<uint8_t>(request.android_ae_mode)
                                      : (request.ae_off ? 0U : 1U);
    out_result->applied_af_mode = request.af_mode;
    out_result->applied_awb_mode = request.android_awb_mode >= 0
                                       ? static_cast<uint8_t>(request.android_awb_mode)
                                       : (request.ae_off ? 0U : 1U);
    out_result->used_max_resolution =
        active_mode_.is_quad_bayer && active_mode_.width == profile_.full_width;
    out_result->color_correction_transform = profile_.interpolateCcm(out_3a.estimated_cct);
    out_result->color_correction_gains = {out_3a.wb_gains[0], out_3a.wb_gains[1],
                                          out_3a.wb_gains[1], out_3a.wb_gains[2]};
    out_result->status = Status::Ok();
    out_result->outputs.clear();

    RgbImageF32 processed_linear;
    RgbImageU8 processed_srgb;
    if (need_still_isp) {
        bool want_hdr_burst = request.enable_hdr_plus &&
                              (request.is_still_capture || has_still_blob) &&
                              !frame.raw.is_quad_bayer && frame.raw.width >= 32U &&
                              frame.raw.height >= 32U;
        if (want_hdr_burst) {
            uint32_t target_n = std::clamp<uint32_t>(request.hdr_burst_frames, 2U, 8U);
            std::vector<RawImage> burst;
            auto snap = zsl_.snapshotBurst(target_n);
            for (const auto& cf : snap) {
                if (cf.raw.valid() && cf.raw.width == frame.raw.width &&
                    cf.raw.height == frame.raw.height && !cf.raw.is_quad_bayer) {
                    burst.push_back(cf.raw);
                }
            }
            while (burst.size() < target_n) {
                if (flush_requested_.load(std::memory_order_acquire)) {
                    return Status::Error(ErrorCode::InvalidState, "capture request aborted by flush");
                }
                CapturedFrame extra;
                if (!backend_->dequeueFrame(&extra).ok()) {
                    break;
                }
                zsl_.push(extra);
                if (extra.raw.valid() && extra.raw.width == frame.raw.width &&
                    extra.raw.height == frame.raw.height && !extra.raw.is_quad_bayer) {
                    burst.push_back(extra.raw);
                }
            }
            if (flush_requested_.load(std::memory_order_acquire)) {
                return Status::Error(ErrorCode::InvalidState, "capture request aborted by flush");
            }
            if (burst.size() >= 2U) {
                BurstAlignConfig bcfg;
                bcfg.analog_gain = frame.analog_gain;
                BurstMergeResult mres;
                Status hst;
                if (vk_isp_) {
                    hst = vk_isp_->processHdrPlusBurst(
                        burst, profile_, bcfg, isp_cfg,
                        need_linear ? &processed_linear : nullptr, &processed_srgb, &mres);
                    out_result->used_vulkan_gpu =
                        out_result->used_vulkan_gpu || vk_isp_->lastTimings().used_gpu_device;
                } else {
                    hst = mergeHdrPlusBurst(burst, profile_, bcfg, &mres);
                    if (hst.ok()) {
                        hst = isp_->process(mres.merged_raw, profile_, isp_cfg,
                                            need_linear ? &processed_linear : nullptr,
                                            &processed_srgb);
                    }
                }
                if (!hst.ok()) {
                    return hst;
                }
                out_result->used_hdr_plus_burst = true;
                out_result->hdr_frames_merged = static_cast<uint32_t>(burst.size());
            } else {
                Status ist = isp_->process(frame.raw, profile_, isp_cfg,
                                           need_linear ? &processed_linear : nullptr,
                                           &processed_srgb);
                if (!ist.ok()) {
                    return ist;
                }
                if (vk_isp_) {
                    out_result->used_vulkan_gpu =
                        out_result->used_vulkan_gpu || vk_isp_->lastTimings().used_gpu_device;
                }
            }
        } else {
            Status ist = isp_->process(frame.raw, profile_, isp_cfg,
                                       need_linear ? &processed_linear : nullptr, &processed_srgb);
            if (!ist.ok()) {
                return ist;
            }
            if (vk_isp_) {
                out_result->used_vulkan_gpu =
                    out_result->used_vulkan_gpu || vk_isp_->lastTimings().used_gpu_device;
            }
        }
    }

    for (int32_t sid : request.output_stream_ids) {
        const StreamConfig& sc = streams_[sid];
        OutputFrame out_f;
        out_f.stream_id = sid;
        out_f.format = sc.format;
        out_f.width = sc.width;
        out_f.height = sc.height;
        out_f.timestamp_ns = frame.sof_boottime_ns;
        if (sc.format == StreamFormat::Raw16) {
            out_f.raw_copy = frame.raw;
        } else if ((sc.format == StreamFormat::Ycbcr420888 ||
                    sc.format == StreamFormat::ImplementationDefined) &&
                   vk_isp_ && sc.width >= 2U && sc.height >= 2U && (sc.width & 1U) == 0U &&
                   (sc.height & 1U) == 0U &&
                   (request.enable_video_eis || sc.use_case == StreamUseCase::VideoRecord ||
                    !need_still_isp)) {
            RollingShutterMesh mesh;
            if (request.enable_video_eis) {
                Status mst = eis_.computeFrameMesh(frame.sof_boottime_ns, frame.exposure_ns, &mesh);
                if (!mst.ok()) {
                    mesh = makeIdentityMesh(frame.sof_boottime_ns, sc.width, sc.height);
                }
                out_result->used_video_eis = true;
            } else {
                mesh = makeIdentityMesh(frame.sof_boottime_ns, sc.width, sc.height);
            }
            gpu::VideoGpuTimings vtimings{};
            Status vst = vk_isp_->processVideoFrame(
                frame.raw, profile_, isp_cfg, mesh, sc.width, sc.height, &out_f.nv12, &vtimings,
                YuvColorStandard::Bt709, YuvRange::Full);
            if (!vst.ok()) {
                return vst;
            }
            out_result->used_vulkan_gpu = out_result->used_vulkan_gpu || vtimings.used_gpu_device;
            if (processed_srgb.valid() && !request.enable_video_eis) {
                out_f.preview_or_still = resizeRgbBilinear(processed_srgb, sc.width, sc.height);
            } else {
                Status dst = decodeNv12ToRgb(out_f.nv12, &out_f.preview_or_still);
                if (!dst.ok()) {
                    return dst;
                }
            }
            if (sc.use_case == StreamUseCase::VideoRecord && video_bridge_) {
                Status bst =
                    video_bridge_->submitFrame(out_f.preview_or_still, frame.sof_boottime_ns);
                if (!bst.ok()) {
                    return bst;
                }
            }
        } else {
            out_f.preview_or_still = resizeRgbBilinear(processed_srgb, sc.width, sc.height);
            if (sc.format == StreamFormat::Ycbcr420888 ||
                sc.format == StreamFormat::ImplementationDefined) {
                if (request.enable_video_eis) {
                    RollingShutterMesh mesh;
                    if (eis_.computeFrameMesh(frame.sof_boottime_ns, frame.exposure_ns, &mesh)
                            .ok()) {
                        RgbImageU8 warped;
                        if (VideoEisPipeline::warpFrameRgb(out_f.preview_or_still, mesh, &warped)
                                .ok()) {
                            out_f.preview_or_still = std::move(warped);
                            out_result->used_video_eis = true;
                        }
                    }
                }
                if ((sc.width & 1U) == 0U && (sc.height & 1U) == 0U && sc.width >= 2U &&
                    sc.height >= 2U) {
                    Status yst = encodeRgbToNv12(out_f.preview_or_still, YuvColorStandard::Bt709,
                                                 YuvRange::Full, &out_f.nv12);
                    if (!yst.ok()) {
                        return yst;
                    }
                }
            } else if (sc.format == StreamFormat::Blob || sc.format == StreamFormat::JpegR) {
                JpegEncodeOptions jopts;
                jopts.quality = 92;
                jopts.subsample_420 = true;
                jopts.include_exif = true;
                jopts.exif.make = "iKKO";
                jopts.exif.model = "MindOne";
                jopts.exif.software = "MindOne Open Camera";
                jopts.exif.iso = static_cast<uint32_t>(std::max(
                    1L, std::lround(static_cast<double>(profile_.iso_base) * frame.analog_gain)));
                jopts.exif.exposure_ns = frame.exposure_ns;
                jopts.exif.focal_length_mm = profile_.focal_length_mm;
                jopts.exif.aperture_f = profile_.aperture_f;
                jopts.exif.image_width = out_f.preview_or_still.width;
                jopts.exif.image_height = out_f.preview_or_still.height;
                if (sc.format == StreamFormat::Blob) {
                    Status jst =
                        encodeBaselineJpeg(out_f.preview_or_still, jopts, &out_f.jpeg_bytes);
                    if (!jst.ok()) {
                        return jst;
                    }
                } else {
                    RgbImageF32 hdr_resized =
                        resizeLinearBilinear(processed_linear, sc.width, sc.height);
                    UltraHdrGainmapImage gainmap;
                    Status gst = generateUltraHdrGainmap(hdr_resized, out_f.preview_or_still, 4U,
                                                         &gainmap);
                    if (!gst.ok()) {
                        return gst;
                    }
                    Status jst = encodeUltraHdrJpeg(out_f.preview_or_still, gainmap, jopts,
                                                    &out_f.jpeg_bytes);
                    if (!jst.ok()) {
                        return jst;
                    }
                }
            }
            if (sc.use_case == StreamUseCase::VideoRecord && video_bridge_) {
                Status vst =
                    video_bridge_->submitFrame(out_f.preview_or_still, frame.sof_boottime_ns);
                if (!vst.ok()) {
                    return vst;
                }
            }
        }
        out_result->outputs.push_back(std::move(out_f));
    }

    return Status::Ok();
}

void CameraSessionCore::requestFlushAbort() {
    flush_requested_.store(true, std::memory_order_release);
}

Status CameraSessionCore::flush() {
    flush_requested_.store(true, std::memory_order_release);
    std::lock_guard<std::mutex> lock(mu_);
    Status st = Status::Ok();
    if (state_ == SessionState::Streaming) {
        state_ = SessionState::Flushing;
        st = backend_->stopStreaming();
        state_ = SessionState::Configured;
    }
    flush_requested_.store(false, std::memory_order_release);
    return st;
}

void CameraSessionCore::close() {
    flush_requested_.store(true, std::memory_order_release);
    std::lock_guard<std::mutex> lock(mu_);
    if (state_ == SessionState::Closed) {
        return;
    }
    if (torch_active_) {
        if (auto flash = std::dynamic_pointer_cast<IFlashDriver>(backend_)) {
            (void)flash->setTorch(false);
        }
        torch_active_ = false;
    }
    if (ois_) {
        (void)ois_->setMode(OisRequestMode::Center);
    }
    if (backend_) {
        backend_->close();
    }
    zsl_.clear();
    streams_.clear();
    state_ = SessionState::Closed;
}

void CameraSessionCore::setOisDriver(std::shared_ptr<IOisDriver> ois) {
    std::lock_guard<std::mutex> lock(mu_);
    ois_ = std::move(ois);
}

CameraProviderCore::CameraProviderCore(SensorRegistry registry,
                                       std::shared_ptr<ICaptureBackend> backend)
    : registry_(std::move(registry)), backend_(std::move(backend)) {
    const auto ids = registry_.listIds();
    uint32_t next_id = 0;
    for (const auto& sid : ids) {
        const SensorProfile* prof = registry_.find(sid);
        if (!prof) continue;
        LogicalCameraInfo rear;
        rear.camera_id = std::to_string(next_id++);
        rear.sensor_id = sid;
        rear.facing_front = false;
        rear.orientation_deg = prof->flip_hinge.rear_orientation;
        rear.exclusive_flip_pair = prof->flip_hinge.has_flip_hinge;
        cameras_.emplace(rear.camera_id, rear);

        if (prof->flip_hinge.has_flip_hinge) {
            LogicalCameraInfo front;
            front.camera_id = std::to_string(next_id++);
            front.sensor_id = sid;
            front.facing_front = true;
            front.orientation_deg = prof->flip_hinge.front_orientation;
            front.exclusive_flip_pair = true;
            cameras_.emplace(front.camera_id, front);
        }
    }
}

CameraProviderCore::~CameraProviderCore() {
    detachHallFlipMonitor();
}

std::vector<std::string> CameraProviderCore::getCameraIdList() const {
    std::vector<std::string> ids;
    ids.reserve(cameras_.size());
    for (const auto& kv : cameras_) {
        ids.push_back(kv.first);
    }
    std::sort(ids.begin(), ids.end());
    return ids;
}

Status CameraProviderCore::getCharacteristics(const std::string& camera_id,
                                              StaticCameraCharacteristics* out_chars) const {
    if (!out_chars) {
        return Status::Error(ErrorCode::InvalidArgument, "out_chars is null");
    }
    auto it = cameras_.find(camera_id);
    if (it == cameras_.end()) {
        return Status::Error(ErrorCode::NotFound, "unknown camera id: " + camera_id);
    }
    const SensorProfile* prof = registry_.find(it->second.sensor_id);
    if (!prof) {
        return Status::Error(ErrorCode::NotFound, "sensor profile missing");
    }
    *out_chars = StaticMetadataBuilder::build(*prof, it->second);
    return Status::Ok();
}

void CameraProviderCore::setOisDriver(std::shared_ptr<IOisDriver> ois) {
    std::lock_guard<std::mutex> lock(sessions_mu_);
    ois_ = std::move(ois);
}

std::shared_ptr<IOisDriver> CameraProviderCore::oisDriver() const {
    std::lock_guard<std::mutex> lock(sessions_mu_);
    return ois_;
}

void CameraProviderCore::setIspPipeline(std::shared_ptr<IIspPipeline> isp) {
    std::lock_guard<std::mutex> lock(sessions_mu_);
    isp_ = std::move(isp);
}

std::shared_ptr<IIspPipeline> CameraProviderCore::ispPipeline() const {
    std::lock_guard<std::mutex> lock(sessions_mu_);
    return isp_;
}

void CameraProviderCore::setPresenceCallback(PresenceCallback cb) {
    const bool has_cb = static_cast<bool>(cb);
    {
        std::lock_guard<std::mutex> lock(sessions_mu_);
        presence_cb_ = std::move(cb);
    }
    if (has_cb && hall_monitor_) {
        hall_monitor_->attach();
    }
}

void CameraProviderCore::setTorchCallback(TorchCallback cb) {
    std::lock_guard<std::mutex> lock(sessions_mu_);
    torch_cb_ = std::move(cb);
}

void CameraProviderCore::notifyTorchStatus(const std::string& camera_id, TorchModeState state) {
    TorchCallback cb;
    {
        std::lock_guard<std::mutex> lock(sessions_mu_);
        cb = torch_cb_;
    }
    if (cb) {
        cb(camera_id, state);
    }
}

bool CameraProviderCore::attachHallFlipMonitor(const std::string& hall_sysfs_path,
                                               const std::string& input_dir) {
    detachHallFlipMonitor();
    HallFlipMonitor::Hooks hooks;
    hooks.on_camera_leaving = [this](const std::string& leaving_id) {
        handleCameraLeaving(leaving_id);
    };
    hooks.on_presence_changed = [this](const std::string& cam_id, bool present) {
        handlePresenceChanged(cam_id, present);
    };
    hall_monitor_ =
        HallFlipMonitor::create(hall_sysfs_path, input_dir, &arbiter_, std::move(hooks));
    return hall_monitor_ != nullptr;
}

bool CameraProviderCore::attachHallFlipMonitorWithFd(int input_fd,
                                                     const std::string& hall_sysfs_path) {
    detachHallFlipMonitor();
    HallFlipMonitor::Hooks hooks;
    hooks.on_camera_leaving = [this](const std::string& leaving_id) {
        handleCameraLeaving(leaving_id);
    };
    hooks.on_presence_changed = [this](const std::string& cam_id, bool present) {
        handlePresenceChanged(cam_id, present);
    };
    hall_monitor_ =
        HallFlipMonitor::createWithFd(input_fd, hall_sysfs_path, &arbiter_, std::move(hooks));
    return hall_monitor_ != nullptr;
}

void CameraProviderCore::detachHallFlipMonitor() {
    if (hall_monitor_) {
        hall_monitor_->stop();
        hall_monitor_.reset();
    }
}

bool CameraProviderCore::isCameraPresent(const std::string& camera_id) const {
    if (cameras_.find(camera_id) == cameras_.end()) {
        return false;
    }
    return arbiter_.isCameraPresent(camera_id);
}

std::string CameraProviderCore::activeHallCameraId() const {
    return hall_monitor_ ? hall_monitor_->activeCameraId() : std::string{};
}

Status CameraProviderCore::setTorchMode(const std::string& camera_id, bool enable) {
    auto it = cameras_.find(camera_id);
    if (it == cameras_.end()) {
        return Status::Error(ErrorCode::NotFound, "unknown camera id: " + camera_id);
    }
    if (!arbiter_.isCameraPresent(camera_id)) {
        return Status::Error(ErrorCode::Disconnected, "camera faces away");
    }
    std::shared_ptr<ICaptureBackend> backend_copy;
    {
        std::lock_guard<std::mutex> lock(sessions_mu_);
        if (!active_sessions_.empty() || !arbiter_.activeOwner().empty()) {
            return Status::Error(ErrorCode::Busy, "camera in use");
        }
        if (!backend_) {
            backend_ = std::make_shared<V4l2CaptureBackend>();
        }
        backend_copy = backend_;
    }
    auto flash = std::dynamic_pointer_cast<IFlashDriver>(backend_copy);
    if (!flash) {
        return Status::Error(ErrorCode::UnsupportedFormat, "flash driver unavailable");
    }
    Status st = flash->setTorch(enable);
    if (!st.ok()) {
        return st;
    }
    {
        std::lock_guard<std::mutex> lock(sessions_mu_);
        torch_enabled_ = enable;
        torch_camera_id_ = enable ? camera_id : std::string{};
    }
    notifyTorchStatus(camera_id,
                      enable ? TorchModeState::AvailableOn : TorchModeState::AvailableOff);
    return Status::Ok();
}

bool CameraProviderCore::isTorchOn(const std::string& camera_id) const {
    std::lock_guard<std::mutex> lock(sessions_mu_);
    if (!torch_enabled_) {
        return false;
    }
    return torch_camera_id_.empty() || torch_camera_id_ == camera_id;
}

int32_t CameraProviderCore::getTorchStrengthLevel(const std::string& camera_id) const {
    return isTorchOn(camera_id) ? 1 : 0;
}

bool CameraProviderCore::isStreamCombinationSupported(
    const std::string& camera_id, const std::vector<StreamConfig>& streams) const {
    if (streams.empty() || streams.size() > 5U) {
        return false;
    }
    StaticCameraCharacteristics chars;
    if (!getCharacteristics(camera_id, &chars).ok()) {
        return false;
    }
    uint32_t raw_count = 0;
    uint32_t blob_count = 0;
    uint32_t jpegr_count = 0;
    uint32_t yuv_count = 0;
    for (const auto& s : streams) {
        if (s.max_resolution && !chars.supports_ultra_high_res) {
            return false;
        }
        const uint32_t max_w =
            s.max_resolution ? chars.max_res_active_array_width : chars.active_array_width;
        const uint32_t max_h =
            s.max_resolution ? chars.max_res_active_array_height : chars.active_array_height;
        if (s.width == 0U || s.height == 0U || s.width > max_w || s.height > max_h) {
            return false;
        }
        if (s.format == StreamFormat::Raw16) {
            raw_count++;
        } else if (s.format == StreamFormat::Blob) {
            blob_count++;
        } else if (s.format == StreamFormat::JpegR) {
            jpegr_count++;
        } else if (s.format == StreamFormat::Ycbcr420888 ||
                   s.format == StreamFormat::ImplementationDefined) {
            yuv_count++;
        } else {
            return false;
        }
    }
    return raw_count <= 1U && blob_count <= 1U && jpegr_count <= 1U && yuv_count <= 3U;
}

void CameraProviderCore::handleCameraLeaving(const std::string& leaving_id) {
    std::shared_ptr<CameraSessionCore> session_to_close;
    std::shared_ptr<IOisDriver> ois_copy;
    std::shared_ptr<ICaptureBackend> backend_copy;
    {
        std::lock_guard<std::mutex> lock(sessions_mu_);
        auto it = active_sessions_.find(leaving_id);
        if (it != active_sessions_.end()) {
            session_to_close = it->second.lock();
            active_sessions_.erase(it);
        }
        ois_copy = ois_;
        backend_copy = backend_;
        torch_enabled_ = false;
        torch_camera_id_.clear();
    }
    if (session_to_close) {
        session_to_close->close();
    }
    if (ois_copy) {
        (void)ois_copy->setMode(OisRequestMode::Off);
    }
    if (auto flash = std::dynamic_pointer_cast<IFlashDriver>(backend_copy)) {
        (void)flash->setTorch(false);
    }
    notifyTorchStatus(leaving_id, TorchModeState::NotAvailable);
}

void CameraProviderCore::handlePresenceChanged(const std::string& camera_id, bool present) {
    PresenceCallback cb;
    bool busy = false;
    {
        std::lock_guard<std::mutex> lock(sessions_mu_);
        cb = presence_cb_;
        busy = !active_sessions_.empty();
    }
    if (cb) {
        cb(camera_id, present);
    }
    if (!present) {
        notifyTorchStatus(camera_id, TorchModeState::NotAvailable);
    } else if (!busy) {
        notifyTorchStatus(camera_id, TorchModeState::AvailableOff);
    }
}

Status CameraProviderCore::openSession(const std::string& camera_id,
                                       std::shared_ptr<CameraSessionCore>* out_session) {
    if (!out_session) {
        return Status::Error(ErrorCode::InvalidArgument, "out_session is null");
    }
    auto it = cameras_.find(camera_id);
    if (it == cameras_.end()) {
        return Status::Error(ErrorCode::NotFound, "unknown camera id: " + camera_id);
    }
    const SensorProfile* prof = registry_.find(it->second.sensor_id);
    if (!prof) {
        return Status::Error(ErrorCode::NotFound, "sensor profile missing");
    }
    if (it->second.exclusive_flip_pair) {
        if (!arbiter_.isCameraPresent(camera_id)) {
            return Status::Error(ErrorCode::Disconnected, "flip camera faces away");
        }
        if (!arbiter_.acquire(camera_id)) {
            return Status::Error(ErrorCode::Busy, "flip camera physical sensor busy");
        }
    }

    std::shared_ptr<IOisDriver> ois_copy;
    std::shared_ptr<IIspPipeline> isp_copy;
    std::shared_ptr<ICaptureBackend> backend_copy;
    bool was_torch_on = false;
    {
        std::lock_guard<std::mutex> lock(sessions_mu_);
        ois_copy = ois_;
        if (!isp_) {
            auto vk = std::make_shared<gpu::VulkanIspPipeline>();
            (void)vk->initialize();
            isp_ = vk;
        }
        isp_copy = isp_;
        backend_copy = backend_;
        was_torch_on = torch_enabled_;
        torch_enabled_ = false;
        torch_camera_id_.clear();
    }

    if (was_torch_on) {
        if (auto flash = std::dynamic_pointer_cast<IFlashDriver>(backend_copy)) {
            (void)flash->setTorch(false);
        }
    }

    auto backend = backend_copy ? backend_copy : std::make_shared<V4l2CaptureBackend>();
    auto session =
        std::make_shared<CameraSessionCore>(*prof, it->second, std::move(backend), isp_copy);
    if (ois_copy) {
        session->setOisDriver(ois_copy);
    }
    Status st = session->open();
    if (!st.ok()) {
        if (it->second.exclusive_flip_pair) {
            arbiter_.release(camera_id);
        }
        return st;
    }
    {
        std::lock_guard<std::mutex> lock(sessions_mu_);
        active_sessions_[camera_id] = session;
    }
    notifyTorchStatus(camera_id, TorchModeState::NotAvailable);
    *out_session = std::move(session);
    return Status::Ok();
}

void CameraProviderCore::closeSession(const std::string& camera_id) {
    std::shared_ptr<CameraSessionCore> session_to_close;
    std::shared_ptr<IOisDriver> ois_copy;
    bool no_remaining = false;
    {
        std::lock_guard<std::mutex> lock(sessions_mu_);
        auto it = active_sessions_.find(camera_id);
        if (it != active_sessions_.end()) {
            session_to_close = it->second.lock();
            active_sessions_.erase(it);
        }
        ois_copy = ois_;
        no_remaining = active_sessions_.empty();
        if (no_remaining) {
            torch_enabled_ = false;
            torch_camera_id_.clear();
        }
    }
    if (session_to_close) {
        session_to_close->close();
    }
    if (no_remaining && ois_copy) {
        (void)ois_copy->setMode(OisRequestMode::Off);
    }
    arbiter_.release(camera_id);
    if (no_remaining && arbiter_.isCameraPresent(camera_id)) {
        notifyTorchStatus(camera_id, TorchModeState::AvailableOff);
    }
}

}
