/*
 * SPDX-FileCopyrightText: 2026 The LineageOS Project
 * SPDX-License-Identifier: Apache-2.0
 */

#include "mindone/cam/VideoEisPipeline.h"

#include <algorithm>
#include <cmath>

namespace mindone::cam {

namespace {

constexpr float kRadToDeg = 57.29577951308232f;
constexpr size_t kMaxHistorySamples = 2048U;

float smoothstepf(float edge0, float edge1, float x) {
    if (!std::isfinite(x) || edge1 <= edge0) {
        return 0.0f;
    }
    const float t = std::clamp((x - edge0) / (edge1 - edge0), 0.0f, 1.0f);
    return t * t * (3.0f - 2.0f * t);
}

Matrix3x3 matMul3x3(const Matrix3x3& a, const Matrix3x3& b) {
    Matrix3x3 out;
    for (size_t r = 0; r < 3; ++r) {
        for (size_t c = 0; c < 3; ++c) {
            out.at(r, c) = a.at(r, 0) * b.at(0, c) + a.at(r, 1) * b.at(1, c) +
                           a.at(r, 2) * b.at(2, c);
        }
    }
    return out;
}

}

Quaternion Quaternion::normalized() const {
    if (!std::isfinite(w) || !std::isfinite(x) || !std::isfinite(y) || !std::isfinite(z)) {
        return {1.0f, 0.0f, 0.0f, 0.0f};
    }
    float n = std::sqrt(w * w + x * x + y * y + z * z);
    if (!std::isfinite(n) || n < 1e-8f) {
        return {1.0f, 0.0f, 0.0f, 0.0f};
    }
    float inv = 1.0f / n;
    return {w * inv, x * inv, y * inv, z * inv};
}

Quaternion Quaternion::mul(const Quaternion& r) const {
    return {
        w * r.w - x * r.x - y * r.y - z * r.z,
        w * r.x + x * r.w + y * r.z - z * r.y,
        w * r.y - x * r.z + y * r.w + z * r.x,
        w * r.z + x * r.y - y * r.x + z * r.w,
    };
}

Matrix3x3 Quaternion::toRotationMatrix() const {
    Quaternion q = normalized();
    float xx = q.x * q.x;
    float yy = q.y * q.y;
    float zz = q.z * q.z;
    float xy = q.x * q.y;
    float xz = q.x * q.z;
    float yz = q.y * q.z;
    float wx = q.w * q.x;
    float wy = q.w * q.y;
    float wz = q.w * q.z;
    Matrix3x3 m;
    m.m = {
        1.0f - 2.0f * (yy + zz), 2.0f * (xy - wz),        2.0f * (xz + wy),
        2.0f * (xy + wz),        1.0f - 2.0f * (xx + zz), 2.0f * (yz - wx),
        2.0f * (xz - wy),        2.0f * (yz + wx),        1.0f - 2.0f * (xx + yy),
    };
    return m;
}

Quaternion Quaternion::fromAngularDelta(const Vec3f& rot_vec_rad) {
    if (!std::isfinite(rot_vec_rad.x) || !std::isfinite(rot_vec_rad.y) ||
        !std::isfinite(rot_vec_rad.z)) {
        return {1.0f, 0.0f, 0.0f, 0.0f};
    }
    float angle = std::sqrt(rot_vec_rad.x * rot_vec_rad.x + rot_vec_rad.y * rot_vec_rad.y +
                            rot_vec_rad.z * rot_vec_rad.z);
    if (!std::isfinite(angle) || angle < 1e-7f) {
        return Quaternion{1.0f, 0.5f * rot_vec_rad.x, 0.5f * rot_vec_rad.y, 0.5f * rot_vec_rad.z}
            .normalized();
    }
    float half = 0.5f * angle;
    float s = std::sin(half) / angle;
    return {std::cos(half), rot_vec_rad.x * s, rot_vec_rad.y * s, rot_vec_rad.z * s};
}

Quaternion Quaternion::slerp(const Quaternion& a, const Quaternion& b, float t) {
    float tc = std::clamp(t, 0.0f, 1.0f);
    Quaternion qa = a.normalized();
    Quaternion qb = b.normalized();
    float dot = qa.w * qb.w + qa.x * qb.x + qa.y * qb.y + qa.z * qb.z;
    if (dot < 0.0f) {
        dot = -dot;
        qb = {-qb.w, -qb.x, -qb.y, -qb.z};
    }
    if (dot > 0.9995f) {
        return Quaternion{
            qa.w + tc * (qb.w - qa.w),
            qa.x + tc * (qb.x - qa.x),
            qa.y + tc * (qb.y - qa.y),
            qa.z + tc * (qb.z - qa.z),
        }
            .normalized();
    }
    float theta0 = std::acos(std::clamp(dot, -1.0f, 1.0f));
    float sin_t0 = std::sin(theta0);
    float w0 = std::sin((1.0f - tc) * theta0) / sin_t0;
    float w1 = std::sin(tc * theta0) / sin_t0;
    return Quaternion{
        w0 * qa.w + w1 * qb.w,
        w0 * qa.x + w1 * qb.x,
        w0 * qa.y + w1 * qb.y,
        w0 * qa.z + w1 * qb.z,
    }
        .normalized();
}

float Quaternion::angleBetweenRad(const Quaternion& a, const Quaternion& b) {
    Quaternion qa = a.normalized();
    Quaternion qb = b.normalized();
    float dot = std::abs(qa.w * qb.w + qa.x * qb.x + qa.y * qb.y + qa.z * qb.z);
    return 2.0f * std::acos(std::clamp(dot, 0.0f, 1.0f));
}

VideoEisPipeline::VideoEisPipeline(VideoEisConfig cfg) {
    reset(cfg);
}

void VideoEisPipeline::reset(VideoEisConfig cfg) {
    cfg_ = cfg;
    cfg_.row_slices = std::clamp(cfg_.row_slices, 1U, 64U);
    cfg_.crop_margin = std::clamp(cfg_.crop_margin, 0.02f, 0.25f);
    cfg_.smooth_alpha = std::clamp(cfg_.smooth_alpha, 0.01f, 0.95f);
    body_history_.clear();
    ois_history_.clear();
    smooth_q_ = {};
    smooth_initialized_ = false;
    last_sof_ns_ = 0;
    last_gyro_ts_ = 0;
    pan_rate_rad_s_ = 0.0f;
    integrated_q_ = {};
}

void VideoEisPipeline::pushGyroSample(const ImuGyroSample& sample) {
    Vec3f cam_omega = sample.angular_vel_rps;
    if (!std::isfinite(cam_omega.x) || !std::isfinite(cam_omega.y) || !std::isfinite(cam_omega.z)) {
        return;
    }
    if (cfg_.flipped_front) {
        cam_omega.x = -cam_omega.x;
        cam_omega.z = -cam_omega.z;
    }

    if (body_history_.empty()) {
        last_gyro_ts_ = sample.timestamp_ns;
        body_history_.push_back({sample.timestamp_ns, integrated_q_});
    } else if (sample.timestamp_ns <= last_gyro_ts_) {
        return;
    } else {
        double dt = static_cast<double>(sample.timestamp_ns - last_gyro_ts_) * 1e-9;
        dt = std::clamp(dt, 0.0, 0.1);
        Vec3f delta = {
            static_cast<float>(cam_omega.x * dt),
            static_cast<float>(cam_omega.y * dt),
            static_cast<float>(cam_omega.z * dt),
        };
        integrated_q_ = integrated_q_.mul(Quaternion::fromAngularDelta(delta)).normalized();
        last_gyro_ts_ = sample.timestamp_ns;
        body_history_.push_back({sample.timestamp_ns, integrated_q_});
    }

    while (body_history_.size() > kMaxHistorySamples) {
        body_history_.pop_front();
    }
}

void VideoEisPipeline::pushOisSample(const OisTelemetrySample& sample) {
    if (!std::isfinite(sample.pos_x_rad) || !std::isfinite(sample.pos_y_rad)) {
        return;
    }
    if (!ois_history_.empty() && sample.timestamp_ns <= ois_history_.back().timestamp_ns) {
        return;
    }
    ois_history_.push_back(sample);
    while (ois_history_.size() > kMaxHistorySamples) {
        ois_history_.pop_front();
    }
}

Quaternion VideoEisPipeline::sampleBodyOrientation(uint64_t t_ns) const {
    if (body_history_.empty()) {
        return {};
    }
    if (t_ns <= body_history_.front().timestamp_ns) {
        return body_history_.front().q;
    }
    if (t_ns >= body_history_.back().timestamp_ns) {
        return body_history_.back().q;
    }
    auto it = std::lower_bound(body_history_.begin(), body_history_.end(), t_ns,
                               [](const OrientationSample& s, uint64_t ts) {
                                   return s.timestamp_ns < ts;
                               });
    if (it == body_history_.begin()) {
        return it->q;
    }
    if (it == body_history_.end()) {
        return body_history_.back().q;
    }
    auto prev = it - 1;
    uint64_t span = it->timestamp_ns - prev->timestamp_ns;
    float alpha =
        span > 0 ? static_cast<float>(static_cast<double>(t_ns - prev->timestamp_ns) /
                                      static_cast<double>(span))
                 : 0.0f;
    return Quaternion::slerp(prev->q, it->q, alpha);
}

Quaternion VideoEisPipeline::sampleOisOrientation(uint64_t t_ns) const {
    if (!cfg_.enable_ois_fusion || ois_history_.empty()) {
        return {};
    }
    float px = 0.0f;
    float py = 0.0f;
    if (t_ns <= ois_history_.front().timestamp_ns) {
        px = ois_history_.front().pos_x_rad;
        py = ois_history_.front().pos_y_rad;
    } else if (t_ns >= ois_history_.back().timestamp_ns) {
        px = ois_history_.back().pos_x_rad;
        py = ois_history_.back().pos_y_rad;
    } else {
        auto it = std::lower_bound(ois_history_.begin(), ois_history_.end(), t_ns,
                                   [](const OisTelemetrySample& s, uint64_t ts) {
                                       return s.timestamp_ns < ts;
                                   });
        if (it == ois_history_.begin()) {
            px = it->pos_x_rad;
            py = it->pos_y_rad;
        } else if (it == ois_history_.end()) {
            px = ois_history_.back().pos_x_rad;
            py = ois_history_.back().pos_y_rad;
        } else {
            auto prev = it - 1;
            uint64_t span = it->timestamp_ns - prev->timestamp_ns;
            float alpha =
                span > 0 ? static_cast<float>(static_cast<double>(t_ns - prev->timestamp_ns) /
                                              static_cast<double>(span))
                         : 0.0f;
            px = prev->pos_x_rad * (1.0f - alpha) + it->pos_x_rad * alpha;
            py = prev->pos_y_rad * (1.0f - alpha) + it->pos_y_rad * alpha;
        }
    }
    if (cfg_.flipped_front) {
        px = -px;
    }
    return Quaternion::fromAngularDelta({py, px, 0.0f});
}

Matrix3x3 VideoEisPipeline::buildHomography(const Matrix3x3& rot) const {
    float f = std::max(cfg_.focal_length_px, 100.0f);
    float cx = 0.5f * static_cast<float>(cfg_.frame_width);
    float cy = 0.5f * static_cast<float>(cfg_.frame_height);
    float zoom = 1.0f - cfg_.crop_margin;
    float f_out = f / zoom;

    Matrix3x3 k_in;
    k_in.m = {
        f,    0.0f, cx,
        0.0f, f,    cy,
        0.0f, 0.0f, 1.0f,
    };
    Matrix3x3 k_out_inv;
    k_out_inv.m = {
        1.0f / f_out, 0.0f,         -cx / f_out,
        0.0f,         1.0f / f_out, -cy / f_out,
        0.0f,         0.0f,         1.0f,
    };
    return matMul3x3(k_in, matMul3x3(rot, k_out_inv));
}

Status VideoEisPipeline::computeFrameMesh(uint64_t sof_boottime_ns, uint64_t exposure_ns,
                                          RollingShutterMesh* out_mesh) {
    if (!out_mesh || cfg_.frame_width < 4U || cfg_.frame_height < 4U) {
        return Status::Error(ErrorCode::InvalidArgument, "invalid EIS mesh parameters");
    }

    uint64_t t_mid = sof_boottime_ns + exposure_ns / 2ULL + cfg_.readout_time_ns / 2ULL;
    Quaternion q_mid = sampleBodyOrientation(t_mid).mul(sampleOisOrientation(t_mid)).normalized();

    if (!smooth_initialized_) {
        smooth_q_ = q_mid;
        smooth_initialized_ = true;
        pan_rate_rad_s_ = 0.0f;
    } else {
        float alpha_eff = cfg_.smooth_alpha;
        double dt_s = 0.0;
        if (sof_boottime_ns > last_sof_ns_ && last_sof_ns_ > 0ULL) {
            dt_s = std::clamp(static_cast<double>(sof_boottime_ns - last_sof_ns_) * 1e-9, 1e-3,
                              0.25);
            const double base_alpha = std::clamp(static_cast<double>(cfg_.smooth_alpha), 1e-3, 0.999);
            const double tau = -(1.0 / 30.0) / std::log(1.0 - base_alpha);
            const double pan_t =
                static_cast<double>(smoothstepf(0.17f, 0.70f, pan_rate_rad_s_));
            const double tau_eff = std::max(tau * (1.0 - 0.72 * pan_t), 1e-4);
            alpha_eff = static_cast<float>(std::clamp(1.0 - std::exp(-dt_s / tau_eff), 1e-3, 0.999));
        }
        const Quaternion prev_smooth = smooth_q_;
        smooth_q_ = Quaternion::slerp(smooth_q_, q_mid, alpha_eff);
        if (dt_s > 0.0) {
            const float step_rate = Quaternion::angleBetweenRad(prev_smooth, smooth_q_) /
                                    static_cast<float>(dt_s);
            const float safe_rate = std::isfinite(step_rate) ? std::max(step_rate, 0.0f) : 0.0f;
            pan_rate_rad_s_ = 0.80f * pan_rate_rad_s_ + 0.20f * safe_rate;
        }
    }
    last_sof_ns_ = sof_boottime_ns;

    float max_angle_rad =
        std::atan2(0.45f * cfg_.crop_margin * static_cast<float>(std::min(cfg_.frame_width, cfg_.frame_height)),
                   std::max(cfg_.focal_length_px, 100.0f));
    const float knee_rad = 0.70f * max_angle_rad;
    const float knee_span = std::max(max_angle_rad - knee_rad, 1e-6f);
    float diff_rad = Quaternion::angleBetweenRad(smooth_q_, q_mid);
    float clamped_rad = diff_rad;
    if (diff_rad > knee_rad && diff_rad > 1e-6f) {
        const float over = diff_rad - knee_rad;
        const float allowed =
            (over < 2.0f * knee_span)
                ? (knee_rad + over - (over * over) / (4.0f * knee_span))
                : max_angle_rad;
        float pull = 1.0f - (allowed / diff_rad);
        smooth_q_ = Quaternion::slerp(smooth_q_, q_mid, pull);
        clamped_rad = allowed;
    }

    out_mesh->frame_sof_ns = sof_boottime_ns;
    out_mesh->width = cfg_.frame_width;
    out_mesh->height = cfg_.frame_height;
    out_mesh->num_slices = cfg_.row_slices;
    out_mesh->raw_mid_orientation = q_mid;
    out_mesh->smoothed_orientation = smooth_q_;
    out_mesh->residual_angle_deg = diff_rad * kRadToDeg;
    out_mesh->clamped_angle_deg = clamped_rad * kRadToDeg;
    out_mesh->homographies.resize(cfg_.row_slices);

    for (uint32_t k = 0; k < cfg_.row_slices; ++k) {
        double frac = (static_cast<double>(k) + 0.5) / static_cast<double>(cfg_.row_slices);
        uint64_t t_k = sof_boottime_ns + exposure_ns / 2ULL +
                       static_cast<uint64_t>(frac * static_cast<double>(cfg_.readout_time_ns));
        Quaternion q_opt = sampleBodyOrientation(t_k).mul(sampleOisOrientation(t_k)).normalized();
        Quaternion q_corr = q_opt.conjugate().mul(smooth_q_).normalized();
        out_mesh->homographies[k] = buildHomography(q_corr.toRotationMatrix());
    }

    return Status::Ok();
}

Status VideoEisPipeline::warpFrameRgb(const RgbImageU8& src, const RollingShutterMesh& mesh,
                                      RgbImageU8* dst) {
    if (!src.valid() || !dst || mesh.homographies.empty()) {
        return Status::Error(ErrorCode::InvalidArgument, "invalid EIS warp arguments");
    }
    uint32_t w = src.width;
    uint32_t h = src.height;
    dst->width = w;
    dst->height = h;
    dst->rgb.resize(static_cast<size_t>(w) * h * 3U);

    uint32_t nslices = static_cast<uint32_t>(mesh.homographies.size());
    const bool rescale =
        (mesh.width > 0U && mesh.height > 0U && (mesh.width != w || mesh.height != h));
    const float sx_in = rescale ? (static_cast<float>(mesh.width) / static_cast<float>(w)) : 1.0f;
    const float sy_in = rescale ? (static_cast<float>(mesh.height) / static_cast<float>(h)) : 1.0f;
    const float sx_out = rescale ? (static_cast<float>(w) / static_cast<float>(mesh.width)) : 1.0f;
    const float sy_out = rescale ? (static_cast<float>(h) / static_cast<float>(mesh.height)) : 1.0f;

    for (uint32_t y = 0; y < h; ++y) {
        uint32_t slice = std::min((y * nslices) / h, nslices - 1U);
        const Matrix3x3& hm = mesh.homographies[slice];
        float fy = static_cast<float>(y) * sy_in;
        for (uint32_t x = 0; x < w; ++x) {
            float fx = static_cast<float>(x) * sx_in;
            float den = hm.m[6] * fx + hm.m[7] * fy + hm.m[8];
            float inv_den = (std::isfinite(den) && std::abs(den) > 1e-6f) ? (1.0f / den) : 1.0f;
            float rx = (hm.m[0] * fx + hm.m[1] * fy + hm.m[2]) * inv_den * sx_out;
            float ry = (hm.m[3] * fx + hm.m[4] * fy + hm.m[5]) * inv_den * sy_out;
            float sx = std::isfinite(rx) ? std::clamp(rx, 0.0f, static_cast<float>(w - 1U))
                                         : static_cast<float>(x);
            float sy = std::isfinite(ry) ? std::clamp(ry, 0.0f, static_cast<float>(h - 1U))
                                         : static_cast<float>(y);
            uint32_t x0 = static_cast<uint32_t>(sx);
            uint32_t y0 = static_cast<uint32_t>(sy);
            uint32_t x1 = std::min(x0 + 1U, w - 1U);
            uint32_t y1 = std::min(y0 + 1U, h - 1U);
            float tx = sx - static_cast<float>(x0);
            float ty = sy - static_cast<float>(y0);

            size_t d_idx = (static_cast<size_t>(y) * w + x) * 3U;
            size_t i00 = (static_cast<size_t>(y0) * w + x0) * 3U;
            size_t i10 = (static_cast<size_t>(y0) * w + x1) * 3U;
            size_t i01 = (static_cast<size_t>(y1) * w + x0) * 3U;
            size_t i11 = (static_cast<size_t>(y1) * w + x1) * 3U;
            for (uint32_t c = 0; c < 3U; ++c) {
                float top = static_cast<float>(src.rgb[i00 + c]) * (1.0f - tx) +
                            static_cast<float>(src.rgb[i10 + c]) * tx;
                float bot = static_cast<float>(src.rgb[i01 + c]) * (1.0f - tx) +
                            static_cast<float>(src.rgb[i11 + c]) * tx;
                float val = top * (1.0f - ty) + bot * ty;
                dst->rgb[d_idx + c] =
                    static_cast<uint8_t>(std::clamp(std::lround(val), 0L, 255L));
            }
        }
    }
    return Status::Ok();
}

}
