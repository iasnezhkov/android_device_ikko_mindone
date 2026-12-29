/*
 * SPDX-FileCopyrightText: 2026 The LineageOS Project
 * SPDX-License-Identifier: Apache-2.0
 */

#pragma once

#include "SensorProfile.h"
#include "Types.h"

#include <cstdint>
#include <vector>

namespace mindone::cam {

struct TileShift {
    float dx = 0.0f;
    float dy = 0.0f;
    float cost = 0.0f;
};

struct TileMotionField {
    uint32_t grid_w = 0;
    uint32_t grid_h = 0;
    uint32_t tile_size = 16;
    uint32_t stride = 8;
    std::vector<TileShift> shifts;

    TileShift sampleBilinear(float qx, float qy) const;
};

struct BurstAlignConfig {
    uint32_t tile_size = 16;
    uint32_t pyramid_levels = 4;
    int32_t search_radius = 4;
    float wiener_c = 8.0f;
    float analog_gain = 1.0f;
    float sensor_temp_c = 35.0f;
    int32_t ref_frame_index = -1;
    bool subpixel_refine = true;
    bool enable_spatial_wiener = true;
    std::vector<float> frame_ev_scales;
};

struct BurstMergeResult {
    RawImage merged_raw;
    uint32_t reference_index = 0;
    std::vector<TileMotionField> motion_fields;
    float mean_abs_shift_px = 0.0f;
    float ghost_rejection_fraction = 0.0f;
    float estimated_snr_gain_db = 0.0f;
};

uint32_t selectSharpestReferenceFrame(const std::vector<const RawImage*>& burst,
                                      const std::vector<float>& frame_ev_scales = {});
uint32_t selectSharpestReferenceFrame(const std::vector<RawImage>& burst);

Status alignFramePyramid(const std::vector<float>& ref_luma, const std::vector<float>& alt_luma,
                         uint32_t qw, uint32_t qh, const BurstAlignConfig& cfg,
                         TileMotionField* out_field);

Status mergeHdrPlusBurst(const std::vector<const RawImage*>& burst, const SensorProfile& profile,
                         const BurstAlignConfig& cfg, BurstMergeResult* out_result);

Status mergeHdrPlusBurst(const std::vector<RawImage>& burst, const SensorProfile& profile,
                         const BurstAlignConfig& cfg, BurstMergeResult* out_result);

}
