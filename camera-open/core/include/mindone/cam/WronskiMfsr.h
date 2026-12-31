/*
 * SPDX-FileCopyrightText: 2026 The LineageOS Project
 * SPDX-License-Identifier: Apache-2.0
 */

#pragma once

#include "IspPipeline.h"
#include "SensorProfile.h"
#include "Types.h"

#include <array>
#include <atomic>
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
    std::vector<float> frame_ev_scales;
};

struct WronskiMfsrResult {
    RgbImageF32 linear_camera_rgb;
    std::vector<float> sat_mask;
    uint32_t reference_index = 0;
    std::vector<std::array<float, 2>> estimated_shifts_px;
    float mean_robustness = 1.0f;
};

struct BayerRoiCropResult {
    Rect roi{};
    std::array<float, 4> remapped_norm_crop = {0.0f, 0.0f, 1.0f, 1.0f};
};

Status computeEvenBayerRoi(uint32_t src_w, uint32_t src_h, const std::array<float, 4>& norm_crop,
                           uint32_t border_margin_px, BayerRoiCropResult* out_crop);

Status cropBayerRawRoi(const RawImage& src, const Rect& roi, RawImage* out_cropped);

Status runWronskiMfsr(const std::vector<RawImage>& burst, const SensorProfile& profile,
                      const LinearIspConfig& isp_cfg, const WronskiMfsrConfig& mfsr_cfg,
                      WronskiMfsrResult* out_result,
                      const std::atomic<bool>* abort_flag = nullptr);

Status developWronskiMfsrBurst(const std::vector<RawImage>& burst, const SensorProfile& profile,
                               const LinearIspConfig& isp_cfg, const WronskiMfsrConfig& mfsr_cfg,
                               RgbImageF32* out_linear, RgbImageU8* out_srgb,
                               WronskiMfsrResult* out_meta = nullptr,
                               const std::atomic<bool>* abort_flag = nullptr);

}
