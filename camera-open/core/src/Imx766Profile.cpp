/*
 * SPDX-FileCopyrightText: 2026 The LineageOS Project
 * SPDX-License-Identifier: Apache-2.0
 */

#include "mindone/cam/Imx766Profile.h"

#include <algorithm>
#include <cmath>

namespace mindone::cam {

namespace {

LscTable buildDefaultImx766Lsc() {
    LscTable tbl;
    tbl.grid_w = 17;
    tbl.grid_h = 17;
    tbl.max_gain_clamp = 4.5f;
    tbl.gains.resize(static_cast<size_t>(tbl.grid_w) * tbl.grid_h * 4);

    static constexpr float kCenter[4] = {1.019f, 1.019f, 1.019f, 1.018f};
    static constexpr float kCorner[4] = {3.900f, 3.580f, 3.580f, 3.380f};
    for (uint32_t y = 0; y < tbl.grid_h; ++y) {
        float ny = (static_cast<float>(y) / static_cast<float>(tbl.grid_h - 1)) * 2.0f - 1.0f;
        float ry = ny * 0.75f;
        for (uint32_t x = 0; x < tbl.grid_w; ++x) {
            float nx = (static_cast<float>(x) / static_cast<float>(tbl.grid_w - 1)) * 2.0f - 1.0f;
            float r2 = std::min((nx * nx + ry * ry) / 1.5625f, 1.0f);
            float radial = 1.25f * r2 - 0.25f * r2 * r2;
            size_t idx = (static_cast<size_t>(y) * tbl.grid_w + x) * 4;
            for (uint32_t c = 0; c < 4; ++c) {
                float gain = kCenter[c] + (kCorner[c] - kCenter[c]) * radial;
                tbl.gains[idx + c] = std::clamp(gain, 1.0f, tbl.max_gain_clamp);
            }
        }
    }
    tbl.bumpGeneration();
    return tbl;
}

Matrix3x3 fromFixed65536(const std::array<int32_t, 9>& vals) {
    Matrix3x3 m;
    for (size_t i = 0; i < 9; ++i) {
        m.m[i] = static_cast<float>(vals[i]) / 65536.0f;
    }
    return m;
}

uint64_t computeLineTimeNs(uint64_t pclk_hz, uint32_t line_length) {
    if (pclk_hz == 0) {
        return 0;
    }
    return static_cast<uint64_t>((static_cast<double>(line_length) * 1e9) /
                                 static_cast<double>(pclk_hz));
}

}

SensorProfile createImx766MindOneProfile() {
    SensorProfile p;
    p.sensor_id = "sony_imx766_mindone";
    p.vendor = "Sony";
    p.model = "IMX766";
    p.i2c_bus = 4;
    p.i2c_addr_7bit = 0x10;
    p.chip_id = 0x0766;
    p.cfa = CfaPattern::Rggb;
    p.quad_bayer = true;
    p.bit_depth = 10;
    p.full_width = 8192;
    p.full_height = 6144;
    p.binned_width = 4096;
    p.binned_height = 3072;
    p.focal_length_mm = 5.59f;
    p.aperture_f = 1.88f;
    p.pixel_pitch_um_full = 1.0f;
    p.pixel_pitch_um_binned = 2.0f;
    p.black_level = {64.0f, 64.0f, 64.0f, 64.0f};
    p.white_level = 1023.0f;
    p.iso_base = 100;
    p.min_analog_gain = 1.0f;
    p.max_analog_gain_binned = 64.0f;
    p.max_analog_gain_full = 16.0f;

    p.noise_model.read_noise_var_base = 1.85e-7f;
    p.noise_model.shot_noise_slope = 2.12e-4f;
    p.noise_model.temp_dark_current_k = 0.04f;

    p.default_lsc = buildDefaultImx766Lsc();

    p.vcm_gravity.actuator_name = "dw9800waf";
    p.vcm_gravity.i2c_addr_7bit = 0x0C;
    p.vcm_gravity.min_code = 0;
    p.vcm_gravity.max_code = 1023;
    p.vcm_gravity.settle_ms = 14;
    p.vcm_gravity.infinity_code_horiz = 240;
    p.vcm_gravity.macro_code_horiz = 680;
    p.vcm_gravity.gravity_sag_codes_per_g = 42.0f;
    p.vcm_gravity.hinge_sign_rear = 1.0f;
    p.vcm_gravity.hinge_sign_front = -1.0f;

    p.eeprom.i2c_addr_7bit = 0x50;
    p.eeprom.qsc_offset = 0x109B;
    p.eeprom.qsc_size = 3072;
    p.eeprom.qsc_checksum_offset = 0x1C9B;
    p.eeprom.qsc_sensor_reg_base = 0xC800;
    p.eeprom.pdaf_lrc_mtk_offset = 0x14FE;
    p.eeprom.pdaf_lrc_op_offset = 0x0700;
    p.eeprom.pdaf_lrc_size = 140;
    p.eeprom.pdaf_dcc_mtk_offset = 0x0763;
    p.eeprom.pdaf_dcc_op_offset = 0x0B06;
    p.eeprom.pdaf_dcc_size = 96;
    p.eeprom.dcc_grid_w = 8;
    p.eeprom.dcc_grid_h = 6;

    p.flip_hinge.has_flip_hinge = true;
    p.flip_hinge.hall_sysfs_path = "/sys/devices/platform/soc/10010000.kp/hall_position";
    p.flip_hinge.rear_orientation = 90;
    p.flip_hinge.front_orientation = 270;

    auto makeMode = [](uint32_t id, const char* name, uint32_t w, uint32_t h, Rect crop,
                       bool quad, uint64_t pclk, uint32_t ll, uint32_t fl, uint64_t mipi_rate,
                       float fps, bool pdaf, uint32_t pdaf_w, uint32_t pdaf_h,
                       bool fmt, float max_gain) {
        SensorMode m;
        m.id = id;
        m.name = name;
        m.width = w;
        m.height = h;
        m.crop = crop;
        m.bit_depth = 10;
        m.cfa = CfaPattern::Rggb;
        m.is_quad_bayer = quad;
        m.pclk_hz = pclk;
        m.line_length = ll;
        m.frame_length = fl;
        m.mipi_pixel_rate = mipi_rate;
        m.max_fps = fps;
        m.line_time_ns = computeLineTimeNs(pclk, ll);
        m.readout_time_ns = m.line_time_ns * h;
        m.has_pdaf = pdaf;
        m.pdaf_width_bytes = pdaf_w;
        m.pdaf_height_lines = pdaf_h;
        m.supports_fast_switch = fmt;
        m.supports_dol_hdr = !quad;
        m.max_analog_gain = max_gain;
        return m;
    };

    p.modes = {
        makeMode(0, "binned_12mp", 4096, 3072, {0, 0, 8192, 6144}, false,
                 2064000000ULL, 23424, 3164, 512000000ULL, 27.8f, true, 2560, 768, true, 64.0f),
        makeMode(1, "video_4k_width", 4096, 2304, {0, 768, 8192, 4608}, false,
                 2064000000ULL, 23424, 2937, 512000000ULL, 30.0f, true, 2560, 576, true, 64.0f),
        makeMode(2, "video_60fps", 2048, 1152, {0, 768, 8192, 4608}, false,
                 2064000000ULL, 14336, 2400, 512000000ULL, 60.0f, true, 1280, 288, true, 64.0f),
        makeMode(3, "video_120fps", 2048, 1152, {0, 768, 8192, 4608}, false,
                 2064000000ULL, 14336, 1200, 512000000ULL, 120.0f, true, 1280, 288, true, 64.0f),
        makeMode(4, "full_50mp", 8192, 6144, {0, 0, 8192, 6144}, true,
                 1785600000ULL, 27648, 6458, 742400000ULL, 10.0f, false, 0, 0, true, 16.0f),
    };

    p.illuminants = {
        {
            "StdA",
            2856.0f,
            0.5620f,
            0.2739f,
            {{1.380f, -0.340f, -0.040f, -0.480f, 1.490f, -0.010f, 0.020f, -0.920f, 1.900f}},
        },
        {
            "TL84",
            4000.0f,
            0.4650f,
            0.3509f,
            {{1.540f, -0.490f, -0.050f, -0.510f, 1.560f, -0.050f, 0.060f, -0.720f, 1.660f}},
        },
        {
            "D50",
            5000.0f,
            0.4406f,
            0.4672f,
            {{1.600f, -0.575f, -0.025f, -0.470f, 1.540f, -0.070f, 0.055f, -0.635f, 1.580f}},
        },
        {
            "D65",
            6500.0f,
            0.3920f,
            0.5209f,
            {{1.595f, -0.595f, 0.000f, -0.435f, 1.500f, -0.065f, 0.060f, -0.555f, 1.495f}},
        },
        {
            "D75",
            7500.0f,
            0.3704f,
            0.5448f,
            {{1.593f, -0.604f, 0.011f, -0.419f, 1.482f, -0.063f, 0.062f, -0.519f, 1.457f}},
        },
    };

    p.dng_color_matrix1 = fromFixed65536(
        {50851, -13789, -8121, -3673, 71423, -2201, -3076, 10718, 24190});
    p.dng_color_matrix2 = fromFixed65536(
        {77219, -43475, -12735, -2842, 71107, -6881, 732, 6118, 31006});
    p.dng_forward_matrix1 = fromFixed65536(
        {35691, 15487, 12013, 2799, 60213, 2524, 2360, -18030, 69751});
    p.dng_forward_matrix2 = fromFixed65536(
        {27513, 19258, 16421, -2348, 61390, 6495, -859, -33888, 88828});

    return p;
}

}
