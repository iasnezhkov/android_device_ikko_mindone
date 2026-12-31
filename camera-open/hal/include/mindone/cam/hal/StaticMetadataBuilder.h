/*
 * SPDX-FileCopyrightText: 2026 The LineageOS Project
 * SPDX-License-Identifier: Apache-2.0
 */

#pragma once

#include "Interfaces.h"
#include "mindone/cam/SensorProfile.h"

#include <array>
#include <cstdint>
#include <string>
#include <vector>

namespace mindone::cam::hal {

struct StaticStreamEntry {
    StreamFormat format = StreamFormat::Ycbcr420888;
    uint32_t width = 0;
    uint32_t height = 0;
    uint64_t min_frame_duration_ns = 33333333ULL;
    uint64_t stall_duration_ns = 0;
    bool max_resolution = false;
};

struct StaticCameraCharacteristics {
    std::string camera_id;
    std::string sensor_id;
    uint8_t hardware_level = 0;
    bool facing_front = false;
    int32_t sensor_orientation = 90;
    uint32_t active_array_width = 0;
    uint32_t active_array_height = 0;
    Rect pre_correction_active_array{};
    uint32_t default_pixel_array_width = 0;
    uint32_t default_pixel_array_height = 0;
    uint32_t max_res_active_array_width = 0;
    uint32_t max_res_active_array_height = 0;
    Rect max_res_pre_correction_active_array{};
    uint32_t max_res_pixel_array_width = 0;
    uint32_t max_res_pixel_array_height = 0;
    std::array<int32_t, 2> binning_factor = {1, 1};
    CfaPattern color_filter_arrangement = CfaPattern::Rggb;
    float focal_length_mm = 0.0f;
    float aperture_f = 0.0f;
    float physical_width_mm = 0.0f;
    float physical_height_mm = 0.0f;
    std::array<int32_t, 4> black_level_pattern = {64, 64, 64, 64};
    int32_t white_level = 1023;
    int32_t iso_min = 100;
    int32_t iso_max = 6400;
    int32_t max_analog_sensitivity = 6400;
    int64_t exposure_min_ns = 50000;
    int64_t exposure_max_ns = 2000000000LL;
    int64_t max_frame_duration_ns = 2000000000LL;
    int32_t max_regions_ae = 0;
    int32_t max_regions_awb = 0;
    int32_t max_regions_af = 1;
    uint32_t tonemap_max_curve_points = 64;
    uint8_t timestamp_source = 1;
    uint32_t lsc_map_width = 17;
    uint32_t lsc_map_height = 13;
    Matrix3x3 color_matrix1;
    Matrix3x3 color_matrix2;
    Matrix3x3 forward_matrix1;
    Matrix3x3 forward_matrix2;
    Matrix3x3 calibration_transform1;
    Matrix3x3 calibration_transform2;
    Matrix3x3 color_correction_transform;
    std::vector<uint8_t> available_capabilities;
    std::vector<uint8_t> available_scene_modes;
    std::vector<uint8_t> available_ois_modes;
    std::vector<uint8_t> available_video_stabilization_modes;
    std::vector<std::array<int32_t, 2>> available_ae_fps_ranges;
    std::vector<StreamUseCase> available_stream_use_cases;
    float min_focus_distance = 10.0f;
    float hyperfocal_distance = 0.25f;
    float max_digital_zoom = 8.0f;
    bool has_flash_unit = true;
    bool supports_raw = true;
    bool supports_ultra_high_res = false;
    bool supports_ultra_hdr = true;
    bool supports_hlg10 = false;
    bool supports_ois = true;
    std::vector<StaticStreamEntry> default_streams;
    std::vector<StaticStreamEntry> max_res_streams;
    std::vector<StaticStreamEntry> jpegr_streams;
    std::vector<StaticStreamEntry> max_res_jpegr_streams;
};

class StaticMetadataBuilder {
  public:
    static StaticCameraCharacteristics build(const SensorProfile& profile,
                                             const LogicalCameraInfo& logical);

    static bool validate(const StaticCameraCharacteristics& chars, std::string* reason);
};

}
