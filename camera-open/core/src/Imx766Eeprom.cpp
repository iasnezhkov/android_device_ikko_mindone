/*
 * SPDX-FileCopyrightText: 2026 The LineageOS Project
 * SPDX-License-Identifier: Apache-2.0
 */

#include "mindone/cam/Imx766Eeprom.h"

#include <algorithm>
#include <cmath>

namespace mindone::cam {

namespace {

uint8_t mtkChecksum(const std::vector<uint8_t>& data, size_t start, size_t end_inclusive) {
    uint64_t sum = 0ULL;
    for (size_t i = start; i <= end_inclusive; ++i) {
        sum += data[i];
    }
    return static_cast<uint8_t>((sum % 255ULL) + 1ULL);
}

uint16_t readBe16(const std::vector<uint8_t>& d, size_t off) {
    return static_cast<uint16_t>((static_cast<uint16_t>(d[off]) << 8U) | d[off + 1U]);
}

uint16_t readLe16(const std::vector<uint8_t>& d, size_t off) {
    return static_cast<uint16_t>(d[off] | (static_cast<uint16_t>(d[off + 1U]) << 8U));
}

}

Status parseImx766Eeprom(const std::vector<uint8_t>& blob, Imx766EepromData* out) {
    if (!out) {
        return Status::Error(ErrorCode::InvalidArgument, "out eeprom data is null");
    }
    *out = {};
    if (blob.size() < 0x0040U) {
        return Status::Error(ErrorCode::InvalidArgument, "EEPROM dump too small");
    }

    if (blob[0x0000U] == 0x01U && mtkChecksum(blob, 0x0001U, 0x0011U) == blob[0x001FU]) {
        out->module_info_valid = true;
        out->year = static_cast<uint16_t>(2000U + blob[0x0001U]);
        out->month = blob[0x0002U];
        out->day = blob[0x0003U];
        out->module_id = (static_cast<uint32_t>(blob[0x000EU]) << 24U) |
                         (static_cast<uint32_t>(blob[0x000FU]) << 16U) |
                         (static_cast<uint32_t>(blob[0x0010U]) << 8U) |
                         static_cast<uint32_t>(blob[0x0011U]);
    }

    if (blob[0x0020U] == 0x01U && mtkChecksum(blob, 0x0021U, 0x0025U) == blob[0x002FU]) {
        uint16_t inf_v = readBe16(blob, 0x0022U);
        uint16_t mac_v = readBe16(blob, 0x0024U);
        if (inf_v > 0U && inf_v < 1024U && mac_v > inf_v && mac_v < 1024U) {
            out->af_valid = true;
            out->af_infinity = inf_v;
            out->af_macro = mac_v;
        }
    }

    if (blob[0x0030U] == 0x01U && mtkChecksum(blob, 0x0031U, 0x0038U) == blob[0x003FU]) {
        const uint8_t ur = blob[0x0031U];
        const uint8_t ugr = blob[0x0032U];
        const uint8_t ugb = blob[0x0033U];
        const uint8_t ub = blob[0x0034U];
        const uint8_t gr = blob[0x0035U];
        const uint8_t ggr = blob[0x0036U];
        const uint8_t ggb = blob[0x0037U];
        const uint8_t gb = blob[0x0038U];
        const float ug = 0.5f * (static_cast<float>(ugr) + static_cast<float>(ugb));
        const float gg = 0.5f * (static_cast<float>(ggr) + static_cast<float>(ggb));
        if (ug > 10.0f && gg > 10.0f && ur > 10U && ub > 10U && gr > 10U && gb > 10U) {
            out->awb_valid = true;
            out->awb_unit_rgbg = {ur, ugr, ugb, ub};
            out->awb_golden_rgbg = {gr, ggr, ggb, gb};
            out->awb_unit_rg = static_cast<float>(ur) / ug;
            out->awb_unit_bg = static_cast<float>(ub) / ug;
            out->awb_golden_rg = static_cast<float>(gr) / gg;
            out->awb_golden_bg = static_cast<float>(gb) / gg;
            out->awb_r_ratio = out->awb_golden_rg / std::max(out->awb_unit_rg, 1e-4f);
            out->awb_b_ratio = out->awb_golden_bg / std::max(out->awb_unit_bg, 1e-4f);
        }
    }

    if (blob.size() >= 0x0900U && blob[0x0040U] == 0x01U) {
        const uint16_t lsc_len = readBe16(blob, 0x0041U);
        if (lsc_len == 1868U && mtkChecksum(blob, 0x0041U, 0x078EU) == blob[0x08FFU]) {
            constexpr uint32_t kGrid = 15U;
            constexpr size_t kTableOff = 0x0087U;
            constexpr size_t kNeedBytes = static_cast<size_t>(kGrid) * kGrid * 4U * 2U;
            if (kTableOff + kNeedBytes <= 0x078FU) {
                LscTable tbl;
                tbl.grid_w = kGrid;
                tbl.grid_h = kGrid;
                tbl.max_gain_clamp = 4.5f;
                tbl.gains.resize(static_cast<size_t>(kGrid) * kGrid * 4U);
                bool ok_vals = true;
                for (size_t i = 0; i < tbl.gains.size(); ++i) {
                    const uint16_t raw = readLe16(blob, kTableOff + i * 2U);
                    const float g = static_cast<float>(raw) / 8192.0f;
                    if (!std::isfinite(g) || g < 0.8f || g > 6.0f) {
                        ok_vals = false;
                        break;
                    }
                    tbl.gains[i] = g;
                }
                if (ok_vals) {
                    tbl.bumpGeneration();
                    out->lsc_valid = true;
                    out->lsc_payload_bytes = lsc_len;
                    out->lsc = std::move(tbl);
                }
            }
        }
    }

    if (blob.size() >= 0x1C9CU && blob[0x109AU] == 0x01U) {
        constexpr size_t kQscOff = 0x109BU;
        constexpr size_t kQscLen = 3072U;
        if (mtkChecksum(blob, kQscOff, kQscOff + kQscLen - 1U) == blob[0x1C9BU]) {
            out->qsc_valid = true;
            out->qsc_bytes.assign(blob.begin() + static_cast<std::ptrdiff_t>(kQscOff),
                                  blob.begin() + static_cast<std::ptrdiff_t>(kQscOff + kQscLen));
        }
    }

    auto computeCenterMean = [](const std::vector<float>& grid, uint8_t gw, uint8_t gh) -> float {
        const uint32_t c0 = gw / 4U;
        const uint32_t c1 = gw - c0;
        const uint32_t r0 = gh / 4U;
        const uint32_t r1 = gh - r0;
        double sum = 0.0;
        uint32_t cnt = 0U;
        for (uint32_t r = r0; r < r1; ++r) {
            for (uint32_t c = c0; c < c1; ++c) {
                sum += static_cast<double>(grid[static_cast<size_t>(r) * gw + c]);
                ++cnt;
            }
        }
        return cnt > 0U ? static_cast<float>(sum / static_cast<double>(cnt)) : 0.0f;
    };

    constexpr size_t kD602GridOff = 0x0B0BU;
    constexpr size_t kD602ChkOff = 0x0EE7U;
    constexpr float kDccMin = 4.0f;
    constexpr float kDccMax = 64.0f;
    if (blob.size() >= kD602ChkOff + 1U && blob[0x0AF8U] == 0x01U &&
        readBe16(blob, 0x0AF9U) == 1004U && blob[0x0AFBU] == 'D' && blob[0x0AFCU] == '6' &&
        blob[0x0AFDU] == '0' && blob[0x0AFEU] == '2' &&
        mtkChecksum(blob, 0x0AF9U, kD602ChkOff - 1U) == blob[kD602ChkOff]) {
        const uint8_t gw = blob[0x0B07U];
        const uint8_t gh = blob[0x0B08U];
        const size_t cells = static_cast<size_t>(gw) * gh;
        const size_t grid_bytes = cells * 2U;
        if (gw >= 4U && gw <= 8U && gh >= 4U && gh <= 8U && grid_bytes <= 128U &&
            kD602GridOff + grid_bytes <= kD602ChkOff && blob.size() >= kD602GridOff + grid_bytes) {
            std::vector<float> grid(cells, 0.0f);
            bool ok_vals = true;
            for (size_t i = 0; i < cells; ++i) {
                const uint16_t raw = readLe16(blob, kD602GridOff + i * 2U);
                const float v = static_cast<float>(raw) / 1024.0f;
                if (!std::isfinite(v) || v < kDccMin || v > kDccMax) {
                    ok_vals = false;
                    break;
                }
                grid[i] = v;
            }
            if (ok_vals) {
                const float center_mean = computeCenterMean(grid, gw, gh);
                if (std::isfinite(center_mean) && center_mean >= kDccMin &&
                    center_mean <= kDccMax) {
                    out->pdaf_dcc_valid = true;
                    out->pdaf_dcc_grid_w = gw;
                    out->pdaf_dcc_grid_h = gh;
                    out->pdaf_dcc_coeff = center_mean;
                    out->pdaf_dcc_grid = std::move(grid);
                }
            }
        }
    }

    if (!out->module_info_valid && !out->af_valid && !out->awb_valid && !out->lsc_valid &&
        !out->qsc_valid && !out->pdaf_dcc_valid) {
        return Status::Error(ErrorCode::UnsupportedFormat,
                             "no valid IMX766 calibration blocks found in EEPROM");
    }
    return Status::Ok();
}

void applyImx766EepromToProfile(const Imx766EepromData& eeprom, SensorProfile* profile,
                                 bool apply_lsc) {
    if (!profile) {
        return;
    }
    if (eeprom.af_valid) {
        profile->vcm_gravity.infinity_code_horiz = eeprom.af_infinity;
        profile->vcm_gravity.macro_code_horiz = eeprom.af_macro;
    }
    if (eeprom.awb_valid && !profile->illuminants.empty() &&
        std::isfinite(eeprom.awb_unit_rg) && std::isfinite(eeprom.awb_unit_bg)) {
        float sr = 1.0f;
        float sb = 1.0f;
        if (std::isfinite(eeprom.awb_golden_rg) && std::isfinite(eeprom.awb_golden_bg) &&
            eeprom.awb_golden_rg > 0.1f && eeprom.awb_golden_bg > 0.1f) {
            sr = std::clamp(eeprom.awb_unit_rg / eeprom.awb_golden_rg, 0.70f, 1.40f);
            sb = std::clamp(eeprom.awb_unit_bg / eeprom.awb_golden_bg, 0.70f, 1.40f);
        } else {
            float d50_rg = 0.0f;
            float d50_bg = 0.0f;
            for (const auto& ill : profile->illuminants) {
                if (std::abs(ill.cct - 5000.0f) < 600.0f) {
                    d50_rg = ill.wb_rg;
                    d50_bg = ill.wb_bg;
                    break;
                }
            }
            if (d50_rg > 0.1f && d50_bg > 0.1f) {
                sr = std::clamp(eeprom.awb_unit_rg / d50_rg, 0.55f, 1.50f);
                sb = std::clamp(eeprom.awb_unit_bg / d50_bg, 0.55f, 1.50f);
            }
        }
        for (auto& ill : profile->illuminants) {
            ill.wb_rg *= sr;
            ill.wb_bg *= sb;
        }
    }
    if (apply_lsc && eeprom.lsc_valid && eeprom.lsc.valid()) {
        profile->default_lsc = eeprom.lsc;
    }
    if (eeprom.pdaf_dcc_valid && std::isfinite(eeprom.pdaf_dcc_coeff) &&
        eeprom.pdaf_dcc_coeff >= 4.0f && eeprom.pdaf_dcc_coeff <= 64.0f) {
        profile->pdaf_dcc_coeff = eeprom.pdaf_dcc_coeff;
        profile->pdaf_dcc_grid_w = eeprom.pdaf_dcc_grid_w;
        profile->pdaf_dcc_grid_h = eeprom.pdaf_dcc_grid_h;
        profile->pdaf_dcc_grid = eeprom.pdaf_dcc_grid;
    }
}

}
