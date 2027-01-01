/*
 * SPDX-FileCopyrightText: 2026 The LineageOS Project
 * SPDX-License-Identifier: Apache-2.0
 */

#pragma once

#include "SensorProfile.h"
#include "Types.h"

#include <array>
#include <cstdint>
#include <string>
#include <vector>

namespace mindone::cam {

struct Lut3D {
    uint32_t size = 0;
    std::vector<float> table;

    bool valid() const {
        return size >= 2U && size <= 65U &&
               table.size() == static_cast<size_t>(size) * size * size * 3U;
    }

    Vec3f sampleTetrahedral(const Vec3f& rgb) const;

    static Lut3D createIdentity(uint32_t dim = 17);
    static Status loadCubeFile(const std::string& path, Lut3D* out_lut);
};

struct LinearIspConfig {
    bool enable_dpc = true;
    bool enable_lsc = true;
    bool enable_ltm = true;
    bool enable_auto_exposure = true;
    bool enable_video_digital_ae = true;
    float video_backlit_k = 0.0f;
    bool enable_local_contrast = true;
    bool enable_chroma_nr = true;
    bool enable_luma_nr = true;
    bool enable_rl_deconv = true;
    bool enable_sharpen = true;
    bool enable_highlight_magenta_despill = true;
    bool enable_lut = false;
    float cct_kelvin = 5200.0f;
    std::array<float, 3> wb_gains = {1.96f, 1.0f, 1.56f};
    float analog_gain = 1.0f;
    float sensor_temp_c = 35.0f;
    float exposure_ev_offset = 0.0f;
    float shadow_lift = 0.42f;
    float highlight_rolloff = 0.88f;
    float saturation = 1.10f;
    float highlight_despill_luma = 222.0f / 255.0f;
    float ae_gain_seed = 0.0f;
    bool awb_manual = false;
    float local_contrast_fine = 0.14f;
    float local_contrast_mid = 0.10f;
    uint32_t rl_iterations = 1;
    float rl_psf_sigma = 0.65f;
    float rl_damping = 0.04f;
    float rl_strength = 0.30f;
    float sharpen_amount = 0.16f;
    float sharpen_overshoot_limit = 0.052f;
    float cas_strength = 0.65f;
    float cas_coring = 0.005f;
    float detail_boost = 0.22f;
    float chroma_nr_strength = 0.45f;
    float luma_nr_strength = 0.80f;
    float highlight_sat_threshold = 0.84f;
    float quad_snr_low = 6.0f;
    float quad_snr_high = 18.0f;
    bool enable_quad_row_fpn = true;
    float quad_row_fpn_max_dn = 4.0f;
    float quad_gain_damp_low = 3.0f;
    float quad_gain_damp_high = 6.0f;
    uint32_t num_threads = 0;
    bool force_scalar = false;
    bool use_custom_ccm = false;
    Matrix3x3 custom_ccm;
    bool use_custom_tonemap_curve = false;
    std::vector<float> tonemap_curve_r;
    std::vector<float> tonemap_curve_g;
    std::vector<float> tonemap_curve_b;
    LscTable custom_lsc;
    Lut3D lut;
};

class IIspPipeline {
  public:
    virtual ~IIspPipeline() = default;
    virtual Status process(const RawImage& raw, const SensorProfile& profile,
                           const LinearIspConfig& cfg, RgbImageF32* out_linear,
                           RgbImageU8* out_srgb) = 0;
};

class LinearIspPipeline : public IIspPipeline {
  public:
    Status process(const RawImage& raw, const SensorProfile& profile,
                   const LinearIspConfig& cfg, RgbImageF32* out_linear,
                   RgbImageU8* out_srgb) override;

    Status finishLinearRgb(const RgbImageF32& camera_rgb, const std::vector<float>& sat_mask,
                           const SensorProfile& profile, const LinearIspConfig& cfg,
                           RgbImageF32* out_linear, RgbImageU8* out_srgb) const;
};

IqMetrics evaluateIqMetrics(const RgbImageU8& srgb);

std::array<float, 8> estimateQuadRowFpn8(const RawImage& raw, const NoiseModel& noise,
                                         const LinearIspConfig& cfg);

Status convertDisplayP3ToSrgb(const RgbImageU8& p3_img, RgbImageU8* out_srgb);

}
