/*
 * SPDX-FileCopyrightText: 2026 The LineageOS Project
 * SPDX-License-Identifier: Apache-2.0
 */

#pragma once

#include "Types.h"

#include <cstdint>
#include <deque>
#include <vector>

namespace mindone::cam {

struct Quaternion {
    float w = 1.0f;
    float x = 0.0f;
    float y = 0.0f;
    float z = 0.0f;

    Quaternion normalized() const;
    Quaternion conjugate() const { return {w, -x, -y, -z}; }
    Quaternion mul(const Quaternion& rhs) const;
    Matrix3x3 toRotationMatrix() const;

    static Quaternion fromAngularDelta(const Vec3f& rot_vec_rad);
    static Quaternion slerp(const Quaternion& a, const Quaternion& b, float t);
    static float angleBetweenRad(const Quaternion& a, const Quaternion& b);
};

struct ImuGyroSample {
    uint64_t timestamp_ns = 0;
    Vec3f angular_vel_rps{};
};

struct OisTelemetrySample {
    uint64_t timestamp_ns = 0;
    float pos_x_rad = 0.0f;
    float pos_y_rad = 0.0f;
};

struct VideoEisConfig {
    uint32_t frame_width = 1920;
    uint32_t frame_height = 1080;
    float focal_length_px = 1310.0f;
    uint32_t row_slices = 16;
    uint64_t readout_time_ns = 11500000ULL;
    float smooth_alpha = 0.12f;
    float crop_margin = 0.12f;
    bool flipped_front = false;
    bool enable_ois_fusion = true;
};

struct RollingShutterMesh {
    uint64_t frame_sof_ns = 0;
    uint32_t width = 0;
    uint32_t height = 0;
    uint32_t num_slices = 16;
    std::vector<Matrix3x3> homographies;
    Quaternion raw_mid_orientation;
    Quaternion smoothed_orientation;
    float residual_angle_deg = 0.0f;
    float clamped_angle_deg = 0.0f;
};

class VideoEisPipeline {
  public:
    explicit VideoEisPipeline(VideoEisConfig cfg = {});

    void reset(VideoEisConfig cfg);
    void pushGyroSample(const ImuGyroSample& sample);
    void pushOisSample(const OisTelemetrySample& sample);

    Status computeFrameMesh(uint64_t sof_boottime_ns, uint64_t exposure_ns,
                            RollingShutterMesh* out_mesh);

    static Status warpFrameRgb(const RgbImageU8& src, const RollingShutterMesh& mesh,
                               RgbImageU8* dst);

    const VideoEisConfig& config() const { return cfg_; }

  private:
    Quaternion sampleBodyOrientation(uint64_t t_ns) const;
    Quaternion sampleOisOrientation(uint64_t t_ns) const;
    Matrix3x3 buildHomography(const Matrix3x3& rot) const;

    struct OrientationSample {
        uint64_t timestamp_ns = 0;
        Quaternion q;
    };

    VideoEisConfig cfg_;
    std::deque<OrientationSample> body_history_;
    std::deque<OisTelemetrySample> ois_history_;
    Quaternion smooth_q_;
    bool smooth_initialized_ = false;
    uint64_t last_sof_ns_ = 0;
    uint64_t last_gyro_ts_ = 0;
    float pan_rate_rad_s_ = 0.0f;
    Quaternion integrated_q_;
};

}
