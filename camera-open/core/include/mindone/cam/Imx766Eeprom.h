/*
 * SPDX-FileCopyrightText: 2026 The LineageOS Project
 * SPDX-License-Identifier: Apache-2.0
 */

#pragma once

#include "SensorProfile.h"
#include "Types.h"

#include <array>
#include <cstdint>
#include <vector>

namespace mindone::cam {

struct Imx766EepromData {
    bool module_info_valid = false;
    uint16_t year = 0;
    uint8_t month = 0;
    uint8_t day = 0;
    uint32_t module_id = 0;

    bool af_valid = false;
    uint16_t af_infinity = 0;
    uint16_t af_macro = 0;

    bool awb_valid = false;
    std::array<uint8_t, 4> awb_unit_rgbg = {0, 0, 0, 0};
    std::array<uint8_t, 4> awb_golden_rgbg = {0, 0, 0, 0};
    float awb_unit_rg = 0.0f;
    float awb_unit_bg = 0.0f;
    float awb_golden_rg = 0.0f;
    float awb_golden_bg = 0.0f;
    float awb_r_ratio = 1.0f;
    float awb_b_ratio = 1.0f;

    bool lsc_valid = false;
    uint16_t lsc_payload_bytes = 0;
    LscTable lsc;

    bool qsc_valid = false;
    std::vector<uint8_t> qsc_bytes;

    bool pdaf_dcc_valid = false;
    uint8_t pdaf_dcc_grid_w = 0;
    uint8_t pdaf_dcc_grid_h = 0;
    float pdaf_dcc_coeff = 18.0f;
    std::vector<float> pdaf_dcc_grid;
};

Status parseImx766Eeprom(const std::vector<uint8_t>& blob, Imx766EepromData* out);

void applyImx766EepromToProfile(const Imx766EepromData& eeprom, SensorProfile* profile,
                                 bool apply_lsc = false);

}
