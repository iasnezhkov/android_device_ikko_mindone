/*
 * SPDX-FileCopyrightText: 2026 The LineageOS Project
 * SPDX-License-Identifier: Apache-2.0
 */

#pragma once

#include "IspPipeline.h"
#include "SensorProfile.h"
#include "Types.h"

#include <array>
#include <cstdint>
#include <vector>

namespace mindone::cam {

struct WronskiMfsrConfig {
    float scale = 2.0f;
    float k_detail = 0.28f;
    float k_stretch = 0.80f;
    float k_denoise = 0.52f;
    float robustness_s = 1.6f;
    float robustness_t = 6.0f;
    int32_t ref_frame_index = -1;
    uint32_t lk_iterations = 6;
    bool use_provided_shifts = false;
    std::vector<std::array<float, 2>> provided_shifts_px;
};

struct WronskiMfsrResult {
    RgbImageF32 linear_camera_rgb;
    std::vector<float> sat_mask;
    uint32_t reference_index = 0;
    std::vector<std::array<float, 2>> estimated_shifts_px;
    float mean_robustness = 1.0f;
};

Status runWronskiMfsr(const std::vector<RawImage>& burst, const SensorProfile& profile,
                      const LinearIspConfig& isp_cfg, const WronskiMfsrConfig& mfsr_cfg,
                      WronskiMfsrResult* out_result);

Status developWronskiMfsrBurst(const std::vector<RawImage>& burst, const SensorProfile& profile,
                               const LinearIspConfig& isp_cfg, const WronskiMfsrConfig& mfsr_cfg,
                               RgbImageF32* out_linear, RgbImageU8* out_srgb,
                               WronskiMfsrResult* out_meta = nullptr);

}
