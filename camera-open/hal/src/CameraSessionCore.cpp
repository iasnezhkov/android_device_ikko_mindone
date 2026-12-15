/*
 * SPDX-FileCopyrightText: 2026 The LineageOS Project
 * SPDX-License-Identifier: Apache-2.0
 */

#include "mindone/cam/hal/CameraSessionCore.h"
#include "mindone/cam/hal/V4l2CaptureBackend.h"

#include <algorithm>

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
                dst.rgb[o + c] = static_cast<uint8_t>(std::clamp(top * (1.0f - ty) + bot * ty, 0.0f, 255.0f));
            }
        }
    }
    return dst;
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
    if (!owner_.empty()) {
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
      isp_(isp ? std::move(isp) : std::make_shared<LinearIspPipeline>()),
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
    Status st = backend_->open(profile_);
    if (!st.ok()) {
        return st;
    }
    three_a_.reset(profile_);
    zsl_.clear();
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
        }
        if (!next_streams.emplace(s.stream_id, s).second) {
            return Status::Error(ErrorCode::InvalidArgument, "duplicate stream_id");
        }
    }

    const SensorMode* chosen = selectModeForStreams(streams, needs_max_res);
    if (!chosen) {
        return Status::Error(ErrorCode::HardwareError, "no matching sensor mode available");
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

    has_video_stream_ = next_has_video;
    active_mode_ = *chosen;
    streams_ = std::move(next_streams);
    zsl_.clear();
    state_ = SessionState::Configured;
    return Status::Ok();
}

Status CameraSessionCore::processCaptureRequest(const CaptureRequest& request,
                                                CaptureResult* out_result) {
    std::lock_guard<std::mutex> lock(mu_);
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

    CapturedFrame frame;
    Status dq = backend_->dequeueFrame(&frame);
    if (!dq.ok()) {
        return dq;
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
    if (auto actuator = std::dynamic_pointer_cast<IActuatorDriver>(backend_)) {
        (void)actuator->moveTo(out_3a.target_vcm_code);
    }

    zsl_.push(frame);

    LinearIspConfig isp_cfg;
    isp_cfg.cct_kelvin = out_3a.estimated_cct;
    isp_cfg.wb_gains = out_3a.wb_gains;
    isp_cfg.analog_gain = frame.analog_gain;
    isp_cfg.exposure_ev_offset = out_3a.exposure_ev_compensation;

    bool need_isp = false;
    for (int32_t sid : request.output_stream_ids) {
        if (streams_[sid].format != StreamFormat::Raw16) {
            need_isp = true;
            break;
        }
    }

    RgbImageU8 processed_srgb;
    if (need_isp) {
        Status ist = isp_->process(frame.raw, profile_, isp_cfg, nullptr, &processed_srgb);
        if (!ist.ok()) {
            return ist;
        }
    }

    out_result->frame_number = request.frame_number;
    out_result->sensor_timestamp_ns = frame.sof_boottime_ns;
    out_result->three_a = out_3a;
    out_result->status = Status::Ok();
    out_result->outputs.clear();

    for (int32_t sid : request.output_stream_ids) {
        const StreamConfig& sc = streams_[sid];
        OutputFrame out_f;
        out_f.stream_id = sid;
        out_f.format = sc.format;
        out_f.width = sc.width;
        out_f.height = sc.height;
        if (sc.format == StreamFormat::Raw16) {
            out_f.raw_copy = frame.raw;
        } else {
            out_f.preview_or_still = resizeRgbBilinear(processed_srgb, sc.width, sc.height);
            if (sc.use_case == StreamUseCase::VideoRecord && video_bridge_) {
                Status vst = video_bridge_->submitFrame(out_f.preview_or_still, frame.sof_boottime_ns);
                if (!vst.ok()) {
                    return vst;
                }
            }
        }
        out_result->outputs.push_back(std::move(out_f));
    }

    return Status::Ok();
}

Status CameraSessionCore::flush() {
    std::lock_guard<std::mutex> lock(mu_);
    if (state_ == SessionState::Streaming) {
        state_ = SessionState::Flushing;
        Status st = backend_->stopStreaming();
        state_ = SessionState::Configured;
        return st;
    }
    return Status::Ok();
}

void CameraSessionCore::close() {
    std::lock_guard<std::mutex> lock(mu_);
    if (state_ == SessionState::Closed) {
        return;
    }
    if (backend_) {
        backend_->close();
    }
    zsl_.clear();
    streams_.clear();
    state_ = SessionState::Closed;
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
    if (it->second.exclusive_flip_pair && !arbiter_.acquire(camera_id)) {
        return Status::Error(ErrorCode::Busy, "flip camera physical sensor busy");
    }
    auto backend = backend_ ? backend_ : std::make_shared<V4l2CaptureBackend>();
    auto session = std::make_shared<CameraSessionCore>(*prof, it->second, std::move(backend));
    Status st = session->open();
    if (!st.ok()) {
        if (it->second.exclusive_flip_pair) {
            arbiter_.release(camera_id);
        }
        return st;
    }
    *out_session = std::move(session);
    return Status::Ok();
}

void CameraProviderCore::closeSession(const std::string& camera_id) {
    arbiter_.release(camera_id);
}

}
