/*
 * SPDX-FileCopyrightText: 2026 The LineageOS Project
 * SPDX-License-Identifier: Apache-2.0
 */

#pragma once

#include "Types.h"

#include <array>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace mindone::cam {

struct SensorMode {
    uint32_t id = 0;
    std::string name;
    uint32_t width = 0;
    uint32_t height = 0;
    Rect crop{};
    uint32_t bit_depth = 10;
    CfaPattern cfa = CfaPattern::Rggb;
    bool is_quad_bayer = false;
    uint64_t pclk_hz = 0;
    uint32_t line_length = 0;
    uint32_t frame_length = 0;
    uint64_t mipi_pixel_rate = 0;
    float max_fps = 30.0f;
    uint64_t line_time_ns = 0;
    uint64_t readout_time_ns = 0;
    bool has_pdaf = false;
    uint32_t pdaf_width_bytes = 0;
    uint32_t pdaf_height_lines = 0;
    bool supports_fast_switch = false;
    bool supports_dol_hdr = false;
    float max_analog_gain = 16.0f;
};

struct NoiseModel {
    float read_noise_var_base = 1.85e-7f;
    float shot_noise_slope = 2.12e-4f;
    float temp_dark_current_k = 0.04f;

    float variance(float linear_signal, float analog_gain, float temp_c = 35.0f) const;
};

struct LscTable {
    uint32_t grid_w = 17;
    uint32_t grid_h = 13;
    float max_gain_clamp = 4.5f;
    uint64_t generation = 0ULL;
    std::vector<float> gains;

    bool valid() const {
        return grid_w >= 2 && grid_h >= 2 &&
               gains.size() == static_cast<size_t>(grid_w) * grid_h * 4;
    }

    void bumpGeneration();
    float sample(float norm_x, float norm_y, uint8_t channel) const;
    void sampleQuad(float norm_x, float norm_y, float out_gains[4]) const;
};

struct IlluminantCalibration {
    std::string name;
    float cct = 5000.0f;
    float wb_rg = 0.4406f;
    float wb_bg = 0.4672f;
    Matrix3x3 ccm_srgb;
};

struct VcmGravityModel {
    std::string actuator_name;
    uint8_t i2c_addr_7bit = 0x0C;
    uint16_t min_code = 0;
    uint16_t max_code = 1023;
    uint32_t settle_ms = 14;
    uint16_t infinity_code_horiz = 240;
    uint16_t macro_code_horiz = 680;
    float gravity_sag_codes_per_g = 42.0f;
    float hinge_sign_rear = 1.0f;
    float hinge_sign_front = -1.0f;

    uint16_t compensateCode(uint16_t horiz_code, const Vec3f& gravity_unit, bool flipped_front) const;
};

struct EepromLayout {
    uint8_t i2c_addr_7bit = 0x50;
    uint16_t qsc_offset = 0x109B;
    uint16_t qsc_size = 3072;
    uint16_t qsc_checksum_offset = 0x1C9B;
    uint16_t qsc_sensor_reg_base = 0xC800;
    uint16_t pdaf_lrc_mtk_offset = 0x14FE;
    uint16_t pdaf_lrc_op_offset = 0x0700;
    uint16_t pdaf_lrc_size = 140;
    uint16_t pdaf_dcc_mtk_offset = 0x0763;
    uint16_t pdaf_dcc_op_offset = 0x0B06;
    uint16_t pdaf_dcc_size = 96;
    uint8_t dcc_grid_w = 8;
    uint8_t dcc_grid_h = 6;
};

struct FlipHingeGeometry {
    bool has_flip_hinge = false;
    std::string hall_sysfs_path;
    int32_t rear_orientation = 90;
    int32_t front_orientation = 270;
};

struct SensorProfile {
    std::string sensor_id;
    std::string vendor;
    std::string model;
    uint8_t i2c_bus = 4;
    uint8_t i2c_addr_7bit = 0x10;
    uint16_t chip_id = 0x0766;
    CfaPattern cfa = CfaPattern::Rggb;
    bool quad_bayer = true;
    uint32_t bit_depth = 10;
    uint32_t full_width = 8192;
    uint32_t full_height = 6144;
    uint32_t binned_width = 4096;
    uint32_t binned_height = 3072;
    float focal_length_mm = 5.59f;
    float aperture_f = 1.88f;
    float pixel_pitch_um_full = 1.0f;
    float pixel_pitch_um_binned = 2.0f;
    std::array<float, 4> black_level = {64.0f, 64.0f, 64.0f, 64.0f};
    float white_level = 1023.0f;
    uint32_t iso_base = 100;
    float min_analog_gain = 1.0f;
    float max_analog_gain_binned = 64.0f;
    float max_analog_gain_full = 16.0f;
    NoiseModel noise_model;
    LscTable default_lsc;
    VcmGravityModel vcm_gravity;
    EepromLayout eeprom;
    FlipHingeGeometry flip_hinge;
    float pdaf_dcc_coeff = 18.0f;
    uint8_t pdaf_dcc_grid_w = 0;
    uint8_t pdaf_dcc_grid_h = 0;
    std::vector<float> pdaf_dcc_grid;
    std::vector<SensorMode> modes;
    std::vector<IlluminantCalibration> illuminants;
    Matrix3x3 dng_color_matrix1;
    Matrix3x3 dng_color_matrix2;
    Matrix3x3 dng_forward_matrix1;
    Matrix3x3 dng_forward_matrix2;

    const SensorMode* findMode(uint32_t id) const;
    const SensorMode* findModeBySize(uint32_t width, uint32_t height) const;
    Matrix3x3 interpolateCcm(float cct) const;
    std::array<float, 3> interpolateWbGains(float cct) const;
    float samplePdafDcc(float norm_x = 0.5f, float norm_y = 0.5f) const;
};

class SensorRegistry {
  public:
    void registerProfile(SensorProfile profile);
    Status registerFromJsonFile(const std::string& path);
    const SensorProfile* find(const std::string& sensor_id) const;
    std::vector<std::string> listIds() const;
    size_t count() const { return profiles_.size(); }

    static Status loadProfileFromJson(const std::string& json_text, SensorProfile* out_profile);
    static Status loadProfileFromJsonFile(const std::string& path, SensorProfile* out_profile);
    static SensorRegistry createDefault();

  private:
    std::vector<SensorProfile> profiles_;
};

}
