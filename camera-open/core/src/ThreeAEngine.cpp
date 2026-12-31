/*
 * SPDX-FileCopyrightText: 2026 The LineageOS Project
 * SPDX-License-Identifier: Apache-2.0
 */

#include "mindone/cam/ThreeAEngine.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <limits>

namespace mindone::cam {

namespace {

Vec3f normalizeGravity(const Vec3f& accel) {
    if (!std::isfinite(accel.x) || !std::isfinite(accel.y) || !std::isfinite(accel.z)) {
        return {0.0f, 1.0f, 0.0f};
    }
    float mag = std::sqrt(accel.x * accel.x + accel.y * accel.y + accel.z * accel.z);
    if (!std::isfinite(mag) || mag < 1e-3f) {
        return {0.0f, 1.0f, 0.0f};
    }
    return {accel.x / mag, accel.y / mag, accel.z / mag};
}

float gyroNorm(const Vec3f& g) {
    if (!std::isfinite(g.x) || !std::isfinite(g.y) || !std::isfinite(g.z)) {
        return 0.0f;
    }
    float m = std::sqrt(g.x * g.x + g.y * g.y + g.z * g.z);
    return std::isfinite(m) ? m : 0.0f;
}

uint64_t quantizeAntiflicker(uint64_t exp_ns, uint32_t hz, uint64_t max_shutter_ns = 0ULL,
                             uint64_t prev_exp_ns = 0ULL) {
    const uint64_t capped_exp =
        (max_shutter_ns > 0ULL) ? std::min(exp_ns, max_shutter_ns) : exp_ns;
    if (hz != 50 && hz != 60) {
        return capped_exp;
    }
    const uint64_t half_period_ns = hz == 50 ? 10000000ULL : 8333333ULL;
    const uint64_t max_n =
        (max_shutter_ns > 0ULL) ? (max_shutter_ns / half_period_ns) : 1000000ULL;
    if (capped_exp < half_period_ns || max_n == 0ULL) {
        return capped_exp;
    }
    const uint64_t max_quant_ns = max_n * half_period_ns;
    if (prev_exp_ns >= half_period_ns && prev_exp_ns <= max_quant_ns &&
        (prev_exp_ns % half_period_ns) == 0ULL) {
        const double prev_n = static_cast<double>(prev_exp_ns / half_period_ns);
        const double cur_n = static_cast<double>(capped_exp) / static_cast<double>(half_period_ns);
        if (std::fabs(cur_n - prev_n) <= 0.65) {
            return prev_exp_ns;
        }
    }
    const uint64_t n = std::clamp<uint64_t>(
        (capped_exp + half_period_ns / 2ULL) / half_period_ns, 1ULL, max_n);
    return n * half_period_ns;
}

float scaleAlphaForDt(float base_alpha_30fps, double dt_s) {
    const double a = std::clamp(static_cast<double>(base_alpha_30fps), 1e-3, 0.999);
    const double tau = -(1.0 / 30.0) / std::log(1.0 - a);
    return static_cast<float>(std::clamp(1.0 - std::exp(-dt_s / tau), 1e-3, 0.999));
}

float estimateCctFromWb(const SensorProfile& profile, float rg, float bg) {
    if (profile.illuminants.empty()) {
        return 5200.0f;
    }
    float best_dist2 = std::numeric_limits<float>::max();
    float best_cct = 5200.0f;
    for (size_t i = 0; i < profile.illuminants.size(); ++i) {
        const auto& a = profile.illuminants[i];
        float dr = rg - a.wb_rg;
        float db = bg - a.wb_bg;
        float da2 = dr * dr + db * db;
        if (da2 < best_dist2) {
            best_dist2 = da2;
            best_cct = a.cct;
        }
        if (i + 1 < profile.illuminants.size()) {
            const auto& b = profile.illuminants[i + 1];
            float vx = b.wb_rg - a.wb_rg;
            float vy = b.wb_bg - a.wb_bg;
            float len2 = vx * vx + vy * vy;
            if (len2 > 1e-6f) {
                float t = std::clamp(((rg - a.wb_rg) * vx + (bg - a.wb_bg) * vy) / len2, 0.0f, 1.0f);
                float px = a.wb_rg + t * vx;
                float py = a.wb_bg + t * vy;
                float er = rg - px;
                float eb = bg - py;
                float d2 = er * er + eb * eb;
                if (d2 < best_dist2 && a.cct > 0.0f && b.cct > 0.0f) {
                    best_dist2 = d2;
                    float inv_cct = (1.0f / a.cct) * (1.0f - t) + (1.0f / b.cct) * t;
                    best_cct = 1.0f / std::max(inv_cct, 1e-6f);
                }
            }
        }
    }
    return std::clamp(best_cct, 2300.0f, 9000.0f);
}

float distanceToPlanckianSq(const SensorProfile& profile, float rg, float bg) {
    if (profile.illuminants.empty()) {
        return 0.0f;
    }
    float best2 = std::numeric_limits<float>::max();
    for (size_t i = 0; i < profile.illuminants.size(); ++i) {
        const auto& a = profile.illuminants[i];
        float dr = rg - a.wb_rg;
        float db = bg - a.wb_bg;
        best2 = std::min(best2, dr * dr + db * db);
        if (i + 1U < profile.illuminants.size()) {
            const auto& b = profile.illuminants[i + 1U];
            float vx = b.wb_rg - a.wb_rg;
            float vy = b.wb_bg - a.wb_bg;
            float len2 = vx * vx + vy * vy;
            if (len2 > 1e-6f) {
                float t =
                    std::clamp(((rg - a.wb_rg) * vx + (bg - a.wb_bg) * vy) / len2, 0.0f, 1.0f);
                float px = a.wb_rg + t * vx;
                float py = a.wb_bg + t * vy;
                float er = rg - px;
                float eb = bg - py;
                best2 = std::min(best2, er * er + eb * eb);
            }
        }
    }
    return best2;
}

}

StatsGrid extractStatsGridFromRaw(const RawImage& raw, uint32_t cols, uint32_t rows,
                                  const LscTable* lsc, bool compute_sharpness) {
    StatsGrid g;
    uint32_t cell = raw.is_quad_bayer ? 4U : 2U;
    if (!raw.valid() || cols == 0U || rows == 0U || raw.width < cell || raw.height < cell) {
        return g;
    }
    g.cols = std::min(cols, raw.width / cell);
    g.rows = std::min(rows, raw.height / cell);
    if (g.cols == 0U || g.rows == 0U) {
        return g;
    }
    size_t ncells = static_cast<size_t>(g.cols) * g.rows;
    g.linear_rgb.assign(ncells, {});
    g.sharpness.assign(ncells, 0.0f);

    uint32_t step_x = std::max(cell, raw.width / g.cols);
    uint32_t step_y = std::max(cell, raw.height / g.rows);
    uint64_t clipped = 0;
    uint64_t sampled = 0;
    uint32_t half = cell / 2U;
    uint32_t align_mask = ~(cell - 1U);
    const bool use_lsc = (lsc != nullptr && lsc->valid());
    const bool use_packed_mtk = raw.pixels.empty() && raw.hasPackedMtkRaw10();
    RawImage::ScopedCpuReadSync cpu_sync(use_packed_mtk ? &raw : nullptr);
    const uint8_t* packed_base = use_packed_mtk ? raw.packedData() : nullptr;
    const size_t min_packed_stride = static_cast<size_t>(raw.width / 4U) * 5U;
    const size_t packed_stride = raw.packed_stride_bytes > 0U
                                     ? static_cast<size_t>(raw.packed_stride_bytes)
                                     : min_packed_stride;
    const uint16_t* raw_pixels = raw.pixels.empty() ? nullptr : raw.pixels.data();
    const uint32_t raw_w = raw.width;

    auto loadMtkGroup = [packed_base, packed_stride](uint32_t px, uint32_t py) -> uint64_t {
        const uint8_t* grp =
            packed_base + static_cast<size_t>(py) * packed_stride + static_cast<size_t>(px >> 2U) * 5U;
        uint32_t lo = 0U;
        std::memcpy(&lo, grp, sizeof(lo));
        return static_cast<uint64_t>(lo) | (static_cast<uint64_t>(grp[4]) << 32U);
    };

    auto sampleFast = [use_packed_mtk, raw_pixels, raw_w, &loadMtkGroup](
                          uint32_t px, uint32_t py) -> uint16_t {
        if (raw_pixels) {
            return raw_pixels[static_cast<size_t>(py) * raw_w + px];
        }
        if (use_packed_mtk) {
            const uint64_t w = loadMtkGroup(px, py);
            return static_cast<uint16_t>((w >> ((px & 3U) * 10U)) & 0x03FFU);
        }
        return 0U;
    };

    float bl_ch[4];
    float inv_denom[4];
    for (uint32_t c = 0U; c < 4U; ++c) {
        bl_ch[c] = raw.black_level[c];
        inv_denom[c] = 1.0f / std::max(raw.white_level - bl_ch[c], 1.0f);
    }
    const uint8_t ch00 = cfaChannelAt(raw.cfa, 0U, 0U);
    const uint8_t ch10 = cfaChannelAt(raw.cfa, 1U, 0U);
    const uint8_t ch01 = cfaChannelAt(raw.cfa, 0U, 1U);
    const uint8_t ch11 = cfaChannelAt(raw.cfa, 1U, 1U);

    const uint32_t full_w =
        raw.sensor_full_width >= raw.width ? raw.sensor_full_width : raw.width;
    const uint32_t full_h =
        raw.sensor_full_height >= raw.height ? raw.sensor_full_height : raw.height;
    const float full_w_inv = 1.0f / static_cast<float>(std::max<uint32_t>(full_w - 1U, 1U));
    const float full_h_inv = 1.0f / static_cast<float>(std::max<uint32_t>(full_h - 1U, 1U));
    const uint32_t sub_n = (step_x >= cell * 2U && step_y >= cell * 2U) ? 2U : 1U;
    const uint32_t sub_sx = std::max(cell, (step_x / sub_n) & align_mask);
    const uint32_t sub_sy = std::max(cell, (step_y / sub_n) & align_mask);

    struct CachedLscGrid {
        uint64_t gen = 0ULL;
        uint32_t grid_w = 0U;
        uint32_t grid_h = 0U;
        float max_clamp = 0.0f;
        uint32_t raw_w = 0U;
        uint32_t raw_h = 0U;
        uint32_t crop_x = 0U;
        uint32_t crop_y = 0U;
        uint32_t full_w = 0U;
        uint32_t full_h = 0U;
        uint32_t cols = 0U;
        uint32_t rows = 0U;
        std::vector<float> table;
    };
    thread_local CachedLscGrid tls_lsc_cache;
    const float* cached_lsc_ptr = nullptr;
    if (use_lsc && lsc->generation != 0ULL) {
        if (tls_lsc_cache.gen != lsc->generation || tls_lsc_cache.grid_w != lsc->grid_w ||
            tls_lsc_cache.grid_h != lsc->grid_h ||
            tls_lsc_cache.max_clamp != lsc->max_gain_clamp || tls_lsc_cache.raw_w != raw.width ||
            tls_lsc_cache.raw_h != raw.height || tls_lsc_cache.crop_x != raw.sensor_crop_x ||
            tls_lsc_cache.crop_y != raw.sensor_crop_y || tls_lsc_cache.full_w != full_w ||
            tls_lsc_cache.full_h != full_h || tls_lsc_cache.cols != g.cols ||
            tls_lsc_cache.rows != g.rows) {
            tls_lsc_cache.table.resize(ncells * 4U);
            for (uint32_t cy = 0; cy < g.rows; ++cy) {
                const uint32_t y = std::min(cy * step_y, raw.height - cell) & align_mask;
                const float ny = std::clamp(
                    static_cast<float>(raw.sensor_crop_y + y + step_y / 2U) * full_h_inv, 0.0f,
                    1.0f);
                for (uint32_t cx = 0; cx < g.cols; ++cx) {
                    const uint32_t x = std::min(cx * step_x, raw.width - cell) & align_mask;
                    const float nx = std::clamp(
                        static_cast<float>(raw.sensor_crop_x + x + step_x / 2U) * full_w_inv,
                        0.0f, 1.0f);
                    lsc->sampleQuad(
                        nx, ny,
                        tls_lsc_cache.table.data() + (static_cast<size_t>(cy) * g.cols + cx) * 4U);
                }
            }
            tls_lsc_cache.gen = lsc->generation;
            tls_lsc_cache.grid_w = lsc->grid_w;
            tls_lsc_cache.grid_h = lsc->grid_h;
            tls_lsc_cache.max_clamp = lsc->max_gain_clamp;
            tls_lsc_cache.raw_w = raw.width;
            tls_lsc_cache.raw_h = raw.height;
            tls_lsc_cache.crop_x = raw.sensor_crop_x;
            tls_lsc_cache.crop_y = raw.sensor_crop_y;
            tls_lsc_cache.full_w = full_w;
            tls_lsc_cache.full_h = full_h;
            tls_lsc_cache.cols = g.cols;
            tls_lsc_cache.rows = g.rows;
        }
        cached_lsc_ptr = tls_lsc_cache.table.data();
    }

    const uint32_t g_off_x = (ch00 == 1U || ch00 == 2U) ? 0U : half;
    const float bl_g = 0.5f * (raw.black_level[1] + raw.black_level[2]);
    const float inv_g = 1.0f / std::max(raw.white_level - bl_g, 1.0f);
    const uint32_t p_step = cell;

    for (uint32_t cy = 0; cy < g.rows; ++cy) {
        const uint32_t y = std::min(cy * step_y, raw.height - cell) & align_mask;
        for (uint32_t cx = 0; cx < g.cols; ++cx) {
            const uint32_t x = std::min(cx * step_x, raw.width - cell) & align_mask;
            float ch_sum[4] = {0.0f, 0.0f, 0.0f, 0.0f};
            uint32_t qcnt = 0U;
            for (uint32_t sy_i = 0U; sy_i < sub_n; ++sy_i) {
                const uint32_t qy = std::min(y + sy_i * sub_sy, raw.height - cell) & align_mask;
                for (uint32_t sx_i = 0U; sx_i < sub_n; ++sx_i) {
                    const uint32_t qx = std::min(x + sx_i * sub_sx, raw.width - cell) & align_mask;
                    uint16_t p00;
                    uint16_t p10;
                    uint16_t p01;
                    uint16_t p11;
                    if (use_packed_mtk && half == 1U) {
                        const uint32_t sh = (qx & 3U) * 10U;
                        const uint64_t w0 = loadMtkGroup(qx, qy);
                        const uint64_t w1 = loadMtkGroup(qx, qy + 1U);
                        p00 = static_cast<uint16_t>((w0 >> sh) & 0x03FFU);
                        p10 = static_cast<uint16_t>((w0 >> (sh + 10U)) & 0x03FFU);
                        p01 = static_cast<uint16_t>((w1 >> sh) & 0x03FFU);
                        p11 = static_cast<uint16_t>((w1 >> (sh + 10U)) & 0x03FFU);
                    } else if (raw_pixels && half == 1U) {
                        const uint16_t* row0 = raw_pixels + static_cast<size_t>(qy) * raw_w + qx;
                        const uint16_t* row1 = row0 + raw_w;
                        p00 = row0[0];
                        p10 = row0[1];
                        p01 = row1[0];
                        p11 = row1[1];
                    } else {
                        p00 = sampleFast(qx, qy);
                        p10 = sampleFast(qx + half, qy);
                        p01 = sampleFast(qx, qy + half);
                        p11 = sampleFast(qx + half, qy + half);
                    }
                    ch_sum[ch00] += (static_cast<float>(p00) - bl_ch[ch00]) * inv_denom[ch00];
                    ch_sum[ch10] += (static_cast<float>(p10) - bl_ch[ch10]) * inv_denom[ch10];
                    ch_sum[ch01] += (static_cast<float>(p01) - bl_ch[ch01]) * inv_denom[ch01];
                    ch_sum[ch11] += (static_cast<float>(p11) - bl_ch[ch11]) * inv_denom[ch11];
                    ++qcnt;
                }
            }
            const float inv_q = 1.0f / static_cast<float>(std::max(qcnt, 1U));
            float r = std::max(0.0f, ch_sum[0] * inv_q);
            float g1 = std::max(0.0f, ch_sum[1] * inv_q);
            float g2 = std::max(0.0f, ch_sum[2] * inv_q);
            float b = std::max(0.0f, ch_sum[3] * inv_q);
            const bool raw_clipped = (r >= 0.98f || g1 >= 0.98f || g2 >= 0.98f || b >= 0.98f);
            const size_t idx = static_cast<size_t>(cy) * g.cols + cx;
            if (use_lsc) {
                float lg[4];
                const float* lgp = lg;
                if (cached_lsc_ptr) {
                    lgp = cached_lsc_ptr + idx * 4U;
                } else {
                    const float nx = std::clamp(
                        static_cast<float>(raw.sensor_crop_x + x + step_x / 2U) * full_w_inv,
                        0.0f, 1.0f);
                    const float ny = std::clamp(
                        static_cast<float>(raw.sensor_crop_y + y + step_y / 2U) * full_h_inv,
                        0.0f, 1.0f);
                    lsc->sampleQuad(nx, ny, lg);
                }
                r = std::min(r * lgp[0], 1.0f);
                g1 = std::min(g1 * lgp[1], 1.0f);
                g2 = std::min(g2 * lgp[2], 1.0f);
                b = std::min(b * lgp[3], 1.0f);
            }
            const float gr = 0.5f * (g1 + g2);
            g.linear_rgb[idx] = {r, gr, b};
            float grad_acc = 0.0f;
            float luma_acc = 0.0f;
            uint32_t gcnt = 0U;
            if (compute_sharpness && x >= p_step && x + cell + p_step <= raw.width && y >= p_step &&
                y + cell + p_step <= raw.height) {
                const int32_t ps = static_cast<int32_t>(p_step);
                const int32_t bx = static_cast<int32_t>(x + g_off_x);
                const int32_t by = static_cast<int32_t>(y);
                int32_t oy_min = 2;
                int32_t oy_max = -2;
                for (int32_t oy = -1; oy <= 1; ++oy) {
                    const int32_t sy = by + oy * ps;
                    if (sy >= ps && sy + ps < static_cast<int32_t>(raw.height)) {
                        oy_min = std::min(oy_min, oy);
                        oy_max = std::max(oy_max, oy);
                    }
                }
                int32_t ox_min = 2;
                int32_t ox_max = -2;
                for (int32_t ox = -1; ox <= 1; ++ox) {
                    const int32_t sx = bx + ox * ps;
                    if (sx >= ps && sx + ps < static_cast<int32_t>(raw.width)) {
                        ox_min = std::min(ox_min, ox);
                        ox_max = std::max(ox_max, ox);
                    }
                }
                if (oy_min <= oy_max && ox_min <= ox_max) {
                    float patch[5][5];
                    for (int32_t py_i = oy_min + 1; py_i <= oy_max + 3; ++py_i) {
                        const uint32_t sy_u = static_cast<uint32_t>(by + (py_i - 2) * ps);
                        for (int32_t px_i = ox_min + 1; px_i <= ox_max + 3; ++px_i) {
                            const uint32_t sx_u = static_cast<uint32_t>(bx + (px_i - 2) * ps);
                            patch[py_i][px_i] =
                                std::max(static_cast<float>(sampleFast(sx_u, sy_u)) - bl_g, 0.0f) *
                                inv_g;
                        }
                    }
                    for (int32_t oy = oy_min; oy <= oy_max; ++oy) {
                        const int32_t ry = oy + 2;
                        for (int32_t ox = ox_min; ox <= ox_max; ++ox) {
                            const int32_t rx = ox + 2;
                            const float gx_d = patch[ry][rx + 1] - patch[ry][rx - 1];
                            const float gy_d = patch[ry + 1][rx] - patch[ry - 1][rx];
                            grad_acc += gx_d * gx_d + gy_d * gy_d;
                            luma_acc += patch[ry][rx];
                            ++gcnt;
                        }
                    }
                }
            }
            if (gcnt > 0U) {
                const float mean_g = std::max(luma_acc / static_cast<float>(gcnt), 0.02f);
                g.sharpness[idx] = std::sqrt(grad_acc / static_cast<float>(gcnt)) / mean_g;
            } else {
                g.sharpness[idx] = std::abs(g1 - g2);
            }
            if (raw_clipped) {
                clipped++;
            }
            sampled++;
        }
    }
    g.highlight_clipped_fraction =
        sampled > 0 ? static_cast<float>(clipped) / static_cast<float>(sampled) : 0.0f;
    return g;
}

OpenThreeAEngine::OpenThreeAEngine(const SensorProfile& profile) {
    reset(profile);
}

void OpenThreeAEngine::reset(const SensorProfile& profile) {
    profile_ = profile;
    af_state_ = AfState::Inactive;
    horiz_vcm_code_ = profile_.vcm_gravity.infinity_code_horiz;
    cdaf_dir_ = 1;
    cdaf_step_ = 48;
    cdaf_best_sharpness_ = -1.0f;
    cdaf_best_code_ = horiz_vcm_code_;
    cdaf_coarse_sweep_ = true;
    cdaf_local_search_ = false;
    cdaf_local_anchor_ = horiz_vcm_code_;
    cdaf_defocus_frames_ = 0;
    cdaf_locked_sharpness_ = 0.0f;
    cdaf_locked_luma_ = 0.0f;
    vcm_settle_skip_ = 0;
    ae_settle_skip_ = 0;
    af_stable_frames_ = 0;
    pdaf_moves_ = 0;
    pdaf_diverge_count_ = 0;
    pdaf_rail_hits_ = 0;
    pdaf_prev_abs_phase_ = 1e9f;
    pdaf_fallback_cdaf_ = false;
    pdaf_recovery_frames_ = 0;
    pdaf_recovery_prev_phase_ = 1e9f;
    pdaf_recovery_prev_vcm_ = 0;
    pdaf_recovery_has_prev_ = false;
    auto init_wb = profile_.interpolateWbGains(5200.0f);
    smooth_log_rg_ = std::log(init_wb[0]);
    smooth_log_bg_ = std::log(init_wb[2]);
    awb_initialized_ = false;
    last_sof_ns_ = 0;
    smooth_ev_ = 0.0f;
    smooth_ettr_ev_ = 0.0f;
    ettr_initialized_ = false;
    smooth_gyro_omega_ = 0.0f;
    gyro_initialized_ = false;
    ae_initialized_ = false;
    ae_warm_seeded_ = false;
    ae_converged_ = false;
    ae_precapture_active_ = false;
    ae_precapture_frames_ = 0;
    ae_last_antiflicker_hz_ = 50;
    ae_last_exp_ns_ = 10000000ULL;
    ae_last_gain_ = profile_.min_analog_gain;
    last_user_ev_ = 0.0f;
    ae_was_locked_ = false;
    ae_locked_base_total_ = 0.0;
    ae_locked_last_user_ev_ = 0.0f;
    ae_locked_exp_ns_ = 10000000ULL;
    ae_locked_gain_ = profile_.min_analog_gain;
}

void OpenThreeAEngine::seedWarmState(const WarmThreeASeed& seed) {
    if (!seed.valid) {
        return;
    }
    const uint64_t exp_ns = std::clamp<uint64_t>(seed.exposure_ns, 50000ULL, 2000000000ULL);
    const float gain = std::isfinite(seed.analog_gain)
                           ? std::clamp(seed.analog_gain, profile_.min_analog_gain,
                                        profile_.max_analog_gain_binned)
                           : profile_.min_analog_gain;
    ae_last_exp_ns_ = exp_ns;
    ae_last_gain_ = gain;
    ae_locked_exp_ns_ = exp_ns;
    ae_locked_gain_ = gain;
    ae_last_antiflicker_hz_ = 0U;
    ae_settle_skip_ = 0U;
    ae_was_locked_ = false;
    ae_converged_ = false;
    ae_initialized_ = true;
    ae_warm_seeded_ = true;
    if (std::isfinite(seed.wb_gains[0]) && std::isfinite(seed.wb_gains[2]) &&
        seed.wb_gains[0] > 0.1f && seed.wb_gains[2] > 0.1f) {
        const float rg = std::clamp(seed.wb_gains[0], 0.85f, 4.8f);
        const float bg = std::clamp(seed.wb_gains[2], 0.85f, 4.8f);
        smooth_log_rg_ = std::log(rg);
        smooth_log_bg_ = std::log(bg);
        awb_initialized_ = true;
    }
}

PdafResult OpenThreeAEngine::solvePdafPhase(const PdafRoiSamples& samples, int32_t max_lag) {
    PdafResult out;
    if (!samples.valid() || max_lag < 2) {
        return out;
    }
    int32_t lag_lim = std::min<int32_t>(max_lag, static_cast<int32_t>(samples.width) / 4);
    if (lag_lim < 2) {
        return out;
    }

    const int32_t num_lags = 2 * lag_lim + 1;
    float stack_costs[65];
    std::vector<float> heap_costs;
    float* costs = stack_costs;
    if (num_lags > 65) {
        heap_costs.assign(static_cast<size_t>(num_lags), 0.0f);
        costs = heap_costs.data();
    }
    const int32_t x_end = static_cast<int32_t>(samples.width) - lag_lim;
    const int32_t x_span = x_end - lag_lim;
    double texture_energy = 0.0;
    const uint64_t texture_cnt =
        (x_span > 1) ? static_cast<uint64_t>(samples.height) * static_cast<uint64_t>(x_span - 1)
                     : 0ULL;

    for (uint32_t y = 0; y < samples.height; ++y) {
        const float* lrow = samples.left.data() + static_cast<size_t>(y) * samples.width;
        float row_e = 0.0f;
        for (int32_t x = lag_lim; x < x_end - 1; ++x) {
            const float d = lrow[x + 1] - lrow[x];
            row_e += d * d;
        }
        texture_energy += static_cast<double>(row_e);
    }

    const uint64_t total_cnt =
        (x_span > 0) ? static_cast<uint64_t>(samples.height) * static_cast<uint64_t>(x_span) : 0ULL;
    const float inv_cnt = total_cnt > 0ULL ? (1.0f / static_cast<float>(total_cnt)) : 0.0f;

    for (int32_t lag = -lag_lim; lag <= lag_lim; ++lag) {
        float sad = 0.0f;
        const size_t r_off = static_cast<size_t>(lag_lim + lag);
        const size_t l_off = static_cast<size_t>(lag_lim);
        for (uint32_t y = 0; y < samples.height; ++y) {
            const size_t row_off = static_cast<size_t>(y) * samples.width;
            const float* lptr = samples.left.data() + row_off + l_off;
            const float* rptr = samples.right.data() + row_off + r_off;
            float row_sad = 0.0f;
            for (int32_t i = 0; i < x_span; ++i) {
                row_sad += std::fabs(lptr[i] - rptr[i]);
            }
            sad += row_sad;
        }
        costs[static_cast<size_t>(lag + lag_lim)] = total_cnt > 0ULL ? (sad * inv_cnt) : 1e9f;
    }

    int32_t best_idx = 0;
    float min_cost = costs[0];
    float mean_cost = 0.0f;
    for (int32_t i = 0; i < num_lags; ++i) {
        mean_cost += costs[static_cast<size_t>(i)];
        if (costs[static_cast<size_t>(i)] < min_cost) {
            min_cost = costs[static_cast<size_t>(i)];
            best_idx = i;
        }
    }
    mean_cost /= static_cast<float>(num_lags);

    float subpixel = 0.0f;
    if (best_idx > 0 && best_idx + 1 < num_lags) {
        float c_prev = costs[static_cast<size_t>(best_idx - 1)];
        float c_curr = costs[static_cast<size_t>(best_idx)];
        float c_next = costs[static_cast<size_t>(best_idx + 1)];
        float denom = 2.0f * (c_prev - 2.0f * c_curr + c_next);
        if (std::abs(denom) > 1e-6f) {
            subpixel = std::clamp((c_prev - c_next) / denom, -0.5f, 0.5f);
        }
    }

    float phase = static_cast<float>(best_idx - lag_lim) + subpixel;
    float depth_score = mean_cost > 1e-6f ? std::clamp((mean_cost - min_cost) / mean_cost, 0.0f, 1.0f) : 0.0f;
    float tex_rms = texture_cnt > 0 ? static_cast<float>(std::sqrt(texture_energy / static_cast<double>(texture_cnt))) : 0.0f;
    float tex_score = std::clamp(tex_rms / 0.04f, 0.0f, 1.0f);

    out.valid = true;
    out.phase_shift_px = phase;
    out.confidence = std::clamp(depth_score * tex_score * 1.4f, 0.0f, 1.0f);
    out.delta_vcm_code = phase * samples.dcc_coeff;
    return out;
}

ThreeAOutput OpenThreeAEngine::process(const ThreeAInput& input) {
    ThreeAOutput out;
    Vec3f grav_unit = normalizeGravity(input.accel_mps2);
    float raw_omega = gyroNorm(input.gyro_rps);
    double frame_dt_s = 1.0 / 30.0;
    if (input.sof_boottime_ns > last_sof_ns_ && last_sof_ns_ > 0ULL) {
        frame_dt_s = std::clamp(
            static_cast<double>(input.sof_boottime_ns - last_sof_ns_) * 1e-9, 1e-3, 0.25);
    }
    if (input.sof_boottime_ns > 0ULL) {
        last_sof_ns_ = input.sof_boottime_ns;
    }
    if (!gyro_initialized_) {
        smooth_gyro_omega_ = raw_omega;
        gyro_initialized_ = true;
    } else {
        const float gyro_alpha = scaleAlphaForDt(0.18f, frame_dt_s);
        smooth_gyro_omega_ = (1.0f - gyro_alpha) * smooth_gyro_omega_ + gyro_alpha * raw_omega;
    }
    const float omega = smooth_gyro_omega_;
    const float peak_omega = std::max(raw_omega, smooth_gyro_omega_);

    if (input.af_mode == AfMode::Off) {
        af_state_ = AfState::Inactive;
        horiz_vcm_code_ = input.current_vcm_code;
        vcm_settle_skip_ = 0;
        pdaf_moves_ = 0;
        pdaf_diverge_count_ = 0;
        pdaf_rail_hits_ = 0;
        pdaf_prev_abs_phase_ = 1e9f;
        pdaf_fallback_cdaf_ = false;
        pdaf_recovery_frames_ = 0;
        pdaf_recovery_has_prev_ = false;
        out.ois_mode = OisRequestMode::StabilizeStill;
    } else {
        const uint16_t inf_code = std::clamp(profile_.vcm_gravity.infinity_code_horiz,
                                             profile_.vcm_gravity.min_code,
                                             profile_.vcm_gravity.max_code);
        const uint16_t macro_code = std::clamp(profile_.vcm_gravity.macro_code_horiz,
                                               inf_code, profile_.vcm_gravity.max_code);
        const bool video_mode = (input.af_mode == AfMode::ContinuousVideo);
        const bool continuous_mode =
            (input.af_mode == AfMode::ContinuousPicture || input.af_mode == AfMode::ContinuousVideo);
        const float max_step = video_mode ? 12.0f : 180.0f;

        PdafResult pdaf = input.has_pdaf_result ? input.pdaf_result : solvePdafPhase(input.pdaf);
        out.pdaf_phase_px = pdaf.phase_shift_px;
        out.pdaf_confidence = pdaf.confidence;

        bool skip_af_step = false;
        if (input.af_trigger_cancel) {
            af_state_ = continuous_mode ? AfState::PassiveScan : AfState::Inactive;
            cdaf_coarse_sweep_ = false;
            cdaf_local_search_ = false;
            cdaf_defocus_frames_ = 0;
            cdaf_step_ = 24;
            cdaf_best_sharpness_ = -1.0f;
            vcm_settle_skip_ = 0;
            af_stable_frames_ = 0;
            pdaf_moves_ = 0;
            pdaf_diverge_count_ = 0;
            pdaf_rail_hits_ = 0;
            pdaf_prev_abs_phase_ = 1e9f;
            pdaf_fallback_cdaf_ = false;
            pdaf_recovery_frames_ = 0;
            pdaf_recovery_has_prev_ = false;
            skip_af_step = true;
        } else if (input.af_trigger_start) {
            af_state_ = AfState::ActiveScan;
            cdaf_coarse_sweep_ = true;
            cdaf_local_search_ = false;
            cdaf_defocus_frames_ = 0;
            cdaf_dir_ = 1;
            cdaf_step_ = 48;
            cdaf_best_sharpness_ = -1.0f;
            cdaf_best_code_ = (input.af_mode == AfMode::Macro) ? macro_code : horiz_vcm_code_;
            vcm_settle_skip_ = 0;
            af_stable_frames_ = 0;
            pdaf_moves_ = 0;
            pdaf_diverge_count_ = 0;
            pdaf_rail_hits_ = 0;
            pdaf_prev_abs_phase_ = 1e9f;
            pdaf_fallback_cdaf_ = false;
            pdaf_recovery_frames_ = 0;
            pdaf_recovery_has_prev_ = false;
            if (!(pdaf.valid && pdaf.confidence >= 0.35f) && horiz_vcm_code_ != inf_code) {
                horiz_vcm_code_ = inf_code;
                vcm_settle_skip_ = input.vcm_pipeline_lag_frames;
                skip_af_step = true;
            }
        } else if (af_state_ == AfState::Inactive && continuous_mode) {
            af_state_ = AfState::PassiveScan;
            cdaf_coarse_sweep_ = true;
            cdaf_local_search_ = false;
            cdaf_defocus_frames_ = 0;
            cdaf_dir_ = 1;
            cdaf_step_ = 48;
            cdaf_best_sharpness_ = -1.0f;
            cdaf_best_code_ = horiz_vcm_code_;
        }

        if (skip_af_step || af_state_ == AfState::Inactive) {
            out.ois_mode = (skip_af_step && af_state_ == AfState::ActiveScan)
                               ? OisRequestMode::Center
                               : (video_mode ? OisRequestMode::StabilizeVideo
                                             : OisRequestMode::StabilizeStill);
        } else {

        auto computeWeightedSharpnessAndLuma = [&](float* out_luma) -> float {
            const uint32_t cols = input.stats.cols;
            const uint32_t rows = input.stats.rows;
            const float x0 = input.has_af_roi ? std::clamp(input.af_roi_norm[0], 0.0f, 1.0f) : 0.30f;
            const float y0 = input.has_af_roi ? std::clamp(input.af_roi_norm[1], 0.0f, 1.0f) : 0.30f;
            const float x1 = input.has_af_roi ? std::clamp(input.af_roi_norm[2], x0, 1.0f) : 0.70f;
            const float y1 = input.has_af_roi ? std::clamp(input.af_roi_norm[3], y0, 1.0f) : 0.70f;
            double sw = 0.0;
            double ss = 0.0;
            double sl = 0.0;
            const bool has_rgb = input.stats.linear_rgb.size() == input.stats.sharpness.size();
            if (cols > 0U && rows > 0U &&
                input.stats.sharpness.size() == static_cast<size_t>(cols) * rows) {
                for (uint32_t r = 0; r < rows; ++r) {
                    const float ny = (static_cast<float>(r) + 0.5f) / static_cast<float>(rows);
                    for (uint32_t c = 0; c < cols; ++c) {
                        const float nx = (static_cast<float>(c) + 0.5f) / static_cast<float>(cols);
                        const bool in_roi = (nx >= x0 && nx <= x1 && ny >= y0 && ny <= y1);
                        const double w = in_roi ? 4.0 : (input.has_af_roi ? 0.25 : 1.0);
                        const size_t idx = static_cast<size_t>(r) * cols + c;
                        ss += w * static_cast<double>(input.stats.sharpness[idx]);
                        if (has_rgb) {
                            const auto& rgb = input.stats.linear_rgb[idx];
                            sl += w * (0.2126 * rgb.x + 0.7152 * rgb.y + 0.0722 * rgb.z);
                        }
                        sw += w;
                    }
                }
            } else {
                for (size_t i = 0; i < input.stats.sharpness.size(); ++i) {
                    ss += static_cast<double>(input.stats.sharpness[i]);
                    if (has_rgb) {
                        const auto& rgb = input.stats.linear_rgb[i];
                        sl += 0.2126 * rgb.x + 0.7152 * rgb.y + 0.0722 * rgb.z;
                    }
                    sw += 1.0;
                }
            }
            if (out_luma) {
                *out_luma = (sw > 0.0) ? static_cast<float>(sl / sw) : 0.0f;
            }
            return (sw > 0.0) ? static_cast<float>(ss / sw) : 0.0f;
        };

        if (pdaf_fallback_cdaf_ && vcm_settle_skip_ == 0U) {
            if (pdaf.valid && pdaf.confidence >= 0.65f &&
                std::isfinite(pdaf.phase_shift_px) &&
                std::abs(pdaf.phase_shift_px) <= 8.0f) {
                if (pdaf_recovery_has_prev_) {
                    const int32_t d_vcm = static_cast<int32_t>(horiz_vcm_code_) -
                                          static_cast<int32_t>(pdaf_recovery_prev_vcm_);
                    const float d_phase = pdaf.phase_shift_px - pdaf_recovery_prev_phase_;
                    const bool consistent_motion =
                        (d_vcm != 0) && (static_cast<float>(d_vcm) * d_phase < -0.15f);
                    const bool stable_still = (d_vcm == 0) && (std::abs(d_phase) <= 0.35f);
                    if (consistent_motion || stable_still) {
                        ++pdaf_recovery_frames_;
                    } else {
                        pdaf_recovery_frames_ = 0U;
                    }
                } else {
                    pdaf_recovery_frames_ = 1U;
                }
                pdaf_recovery_prev_phase_ = pdaf.phase_shift_px;
                pdaf_recovery_prev_vcm_ = horiz_vcm_code_;
                pdaf_recovery_has_prev_ = true;
                if (pdaf_recovery_frames_ >= 4U) {
                    pdaf_fallback_cdaf_ = false;
                    pdaf_moves_ = 0U;
                    pdaf_diverge_count_ = 0U;
                    pdaf_rail_hits_ = 0U;
                    pdaf_prev_abs_phase_ = 1e9f;
                    pdaf_recovery_frames_ = 0U;
                    pdaf_recovery_has_prev_ = false;
                }
            } else {
                pdaf_recovery_frames_ = 0U;
                pdaf_recovery_has_prev_ = false;
            }
        }

        if (vcm_settle_skip_ > 0U) {
            --vcm_settle_skip_;
            out.ois_mode = OisRequestMode::Center;
        } else if (!pdaf_fallback_cdaf_ && pdaf.valid && pdaf.confidence >= 0.35f) {
            const float deadband = video_mode ? 0.35f : 0.20f;
            const float abs_phase = std::abs(pdaf.phase_shift_px);
            if (abs_phase <= deadband) {
                af_stable_frames_++;
                pdaf_moves_ = 0U;
                pdaf_diverge_count_ = 0U;
                pdaf_rail_hits_ = 0U;
                pdaf_prev_abs_phase_ = 1e9f;
                if (af_state_ == AfState::ActiveScan) {
                    af_state_ = AfState::FocusedLocked;
                } else if (af_stable_frames_ >= 2U) {
                    af_state_ = AfState::PassiveFocused;
                }
                out.ois_mode = video_mode ? OisRequestMode::StabilizeVideo
                                          : OisRequestMode::StabilizeStill;
            } else {
                af_stable_frames_ = 0;
                const int32_t pdaf_lo = std::max(static_cast<int32_t>(profile_.vcm_gravity.min_code),
                                                 static_cast<int32_t>(inf_code) - 32);
                const int32_t pdaf_hi = std::max(
                    pdaf_lo,
                    std::min(static_cast<int32_t>(profile_.vcm_gravity.max_code),
                             static_cast<int32_t>(macro_code) + 48));
                const float raw_step = pdaf.delta_vcm_code * 0.85f;
                float eff_max_step = max_step;
                if (video_mode) {
                    const float abs_delta = std::abs(pdaf.delta_vcm_code);
                    if (abs_delta > 24.0f && pdaf.confidence >= 0.50f) {
                        const float t_err = std::clamp((abs_delta - 24.0f) / 136.0f, 0.0f, 1.0f);
                        const float smooth_err = t_err * t_err * (3.0f - 2.0f * t_err);
                        const float t_conf =
                            std::clamp((pdaf.confidence - 0.50f) / 0.30f, 0.0f, 1.0f);
                        eff_max_step = 12.0f + 28.0f * smooth_err * t_conf;
                    }
                }
                const bool step_clamped = std::abs(raw_step) > eff_max_step;
                const float step = std::clamp(raw_step, -eff_max_step, eff_max_step);
                const int32_t next_code = static_cast<int32_t>(std::lround(
                    static_cast<float>(horiz_vcm_code_) + step));
                const uint16_t clamped_code = static_cast<uint16_t>(
                    std::clamp(next_code, pdaf_lo, pdaf_hi));
                if (pdaf_moves_ > 0U && !step_clamped &&
                    abs_phase >= pdaf_prev_abs_phase_ * 0.95f) {
                    ++pdaf_diverge_count_;
                } else {
                    pdaf_diverge_count_ = 0U;
                }
                if ((static_cast<int32_t>(clamped_code) == pdaf_lo && step < 0.0f) ||
                    (static_cast<int32_t>(clamped_code) == pdaf_hi && step > 0.0f)) {
                    ++pdaf_rail_hits_;
                } else {
                    pdaf_rail_hits_ = 0U;
                }
                pdaf_prev_abs_phase_ = abs_phase;
                ++pdaf_moves_;
                const uint32_t max_pdaf_moves =
                    static_cast<uint32_t>(
                        std::max<int32_t>(0, pdaf_hi - pdaf_lo) / std::max(1.0f, max_step)) +
                    4U;
                if (!input.stats.sharpness.empty() &&
                    (pdaf_diverge_count_ >= 3U || pdaf_rail_hits_ >= 2U ||
                     pdaf_moves_ >= max_pdaf_moves)) {
                    pdaf_fallback_cdaf_ = true;
                    pdaf_recovery_frames_ = 0U;
                    pdaf_recovery_has_prev_ = false;
                    cdaf_coarse_sweep_ = true;
                    cdaf_local_search_ = false;
                    cdaf_defocus_frames_ = 0U;
                    cdaf_dir_ = 1;
                    cdaf_step_ = 48;
                    cdaf_best_sharpness_ = -1.0f;
                    cdaf_best_code_ = inf_code;
                    horiz_vcm_code_ = inf_code;
                    vcm_settle_skip_ = input.vcm_pipeline_lag_frames;
                } else {
                    if (std::abs(static_cast<int32_t>(clamped_code) -
                                 static_cast<int32_t>(horiz_vcm_code_)) > 2) {
                        vcm_settle_skip_ = input.vcm_pipeline_lag_frames;
                    }
                    horiz_vcm_code_ = clamped_code;
                }
                if (af_state_ != AfState::ActiveScan) {
                    af_state_ = AfState::PassiveScan;
                }
                out.ois_mode = OisRequestMode::Center;
            }
        } else if (!input.stats.sharpness.empty()) {
            float cur_luma = 0.0f;
            const float cur_sharp = computeWeightedSharpnessAndLuma(&cur_luma);
            if (af_state_ == AfState::PassiveFocused && continuous_mode) {
                const bool sharp_dropped =
                    (cdaf_locked_sharpness_ > 1e-4f) &&
                    (cur_sharp < cdaf_locked_sharpness_ * 0.76f);
                const bool luma_shifted =
                    (cdaf_locked_luma_ > 1e-4f) &&
                    (std::abs(cur_luma - cdaf_locked_luma_) >
                     std::max(0.07f, cdaf_locked_luma_ * 0.38f));
                if ((sharp_dropped || luma_shifted) && omega < 0.25f) {
                    ++cdaf_defocus_frames_;
                } else if (!sharp_dropped && !luma_shifted) {
                    cdaf_defocus_frames_ = 0;
                }
                if (cdaf_defocus_frames_ >= 3U) {
                    cdaf_defocus_frames_ = 0;
                    af_state_ = AfState::PassiveScan;
                    cdaf_coarse_sweep_ = false;
                    cdaf_local_search_ = true;
                    cdaf_local_anchor_ = horiz_vcm_code_;
                    cdaf_dir_ = 1;
                    cdaf_step_ = 16;
                    cdaf_best_sharpness_ = cur_sharp;
                    cdaf_best_code_ = horiz_vcm_code_;
                    const int32_t probe_code = static_cast<int32_t>(horiz_vcm_code_) + cdaf_step_;
                    horiz_vcm_code_ = static_cast<uint16_t>(std::clamp(
                        probe_code, static_cast<int32_t>(inf_code),
                        static_cast<int32_t>(macro_code)));
                    vcm_settle_skip_ = input.vcm_pipeline_lag_frames;
                    out.ois_mode = OisRequestMode::Center;
                } else {
                    out.ois_mode = video_mode ? OisRequestMode::StabilizeVideo
                                              : OisRequestMode::StabilizeStill;
                }
            } else if (af_state_ == AfState::FocusedLocked ||
                       af_state_ == AfState::NotFocusedLocked) {
                out.ois_mode = video_mode ? OisRequestMode::StabilizeVideo
                                          : OisRequestMode::StabilizeStill;
            } else if (cdaf_coarse_sweep_) {
                if (cur_sharp > cdaf_best_sharpness_) {
                    cdaf_best_sharpness_ = cur_sharp;
                    cdaf_best_code_ = horiz_vcm_code_;
                }
                const int32_t next_code = static_cast<int32_t>(horiz_vcm_code_) + cdaf_step_;
                if (next_code > static_cast<int32_t>(macro_code) ||
                    horiz_vcm_code_ >= macro_code) {
                    cdaf_coarse_sweep_ = false;
                    cdaf_step_ = 16;
                    cdaf_dir_ = 1;
                    const int32_t probe_code = static_cast<int32_t>(cdaf_best_code_) + cdaf_step_;
                    horiz_vcm_code_ = static_cast<uint16_t>(std::clamp(
                        probe_code, static_cast<int32_t>(inf_code),
                        static_cast<int32_t>(macro_code)));
                    vcm_settle_skip_ = input.vcm_pipeline_lag_frames;
                } else {
                    horiz_vcm_code_ = static_cast<uint16_t>(std::clamp(
                        next_code, static_cast<int32_t>(inf_code),
                        static_cast<int32_t>(macro_code)));
                    vcm_settle_skip_ = input.vcm_pipeline_lag_frames;
                }
                out.ois_mode = OisRequestMode::Center;
            } else {
                if (cur_sharp > cdaf_best_sharpness_) {
                    cdaf_best_sharpness_ = cur_sharp;
                    cdaf_best_code_ = horiz_vcm_code_;
                } else {
                    cdaf_dir_ = -cdaf_dir_;
                    cdaf_step_ = std::max(4, cdaf_step_ / 2);
                }
                if (cdaf_step_ <= 4) {
                    const float peak_sharp = std::max(cdaf_best_sharpness_, cur_sharp);
                    const int32_t local_lo =
                        std::max(static_cast<int32_t>(profile_.vcm_gravity.min_code),
                                 static_cast<int32_t>(cdaf_local_anchor_) - 64);
                    const int32_t local_hi =
                        std::min(static_cast<int32_t>(profile_.vcm_gravity.max_code),
                                 static_cast<int32_t>(cdaf_local_anchor_) + 64);
                    const bool hit_artificial_bound =
                        cdaf_local_search_ &&
                        ((local_lo > static_cast<int32_t>(inf_code) &&
                          static_cast<int32_t>(cdaf_best_code_) <= local_lo + 2) ||
                         (local_hi < static_cast<int32_t>(macro_code) &&
                          static_cast<int32_t>(cdaf_best_code_) >= local_hi - 2));
                    if (cdaf_local_search_ &&
                        (hit_artificial_bound ||
                         (cdaf_locked_sharpness_ > 1e-4f &&
                          peak_sharp < cdaf_locked_sharpness_ * 0.85f))) {
                        cdaf_local_search_ = false;
                        cdaf_coarse_sweep_ = true;
                        cdaf_dir_ = 1;
                        cdaf_step_ = 48;
                        cdaf_best_sharpness_ = -1.0f;
                        cdaf_best_code_ = inf_code;
                        horiz_vcm_code_ = inf_code;
                        vcm_settle_skip_ = input.vcm_pipeline_lag_frames;
                        out.ois_mode = OisRequestMode::Center;
                    } else {
                        cdaf_local_search_ = false;
                        horiz_vcm_code_ = cdaf_best_code_;
                        cdaf_locked_sharpness_ = peak_sharp;
                        cdaf_locked_luma_ = cur_luma;
                        pdaf_fallback_cdaf_ = false;
                        pdaf_recovery_frames_ = 0U;
                        pdaf_recovery_has_prev_ = false;
                        pdaf_moves_ = 0U;
                        pdaf_diverge_count_ = 0U;
                        pdaf_rail_hits_ = 0U;
                        pdaf_prev_abs_phase_ = 1e9f;
                        af_state_ = (af_state_ == AfState::ActiveScan) ? AfState::FocusedLocked
                                                                       : AfState::PassiveFocused;
                        out.ois_mode = video_mode ? OisRequestMode::StabilizeVideo
                                                  : OisRequestMode::StabilizeStill;
                    }
                } else {
                    int32_t lo_bound = static_cast<int32_t>(profile_.vcm_gravity.min_code);
                    int32_t hi_bound = static_cast<int32_t>(profile_.vcm_gravity.max_code);
                    if (cdaf_local_search_) {
                        lo_bound = std::max(lo_bound, static_cast<int32_t>(cdaf_local_anchor_) - 64);
                        hi_bound = std::min(hi_bound, static_cast<int32_t>(cdaf_local_anchor_) + 64);
                    }
                    const int32_t next_code =
                        static_cast<int32_t>(horiz_vcm_code_) + cdaf_dir_ * cdaf_step_;
                    horiz_vcm_code_ = static_cast<uint16_t>(std::clamp(next_code, lo_bound, hi_bound));
                    vcm_settle_skip_ = input.vcm_pipeline_lag_frames;
                    out.ois_mode = OisRequestMode::Center;
                }
            }
        } else {
            out.ois_mode = video_mode ? OisRequestMode::StabilizeVideo
                                      : OisRequestMode::StabilizeStill;
        }
        }
    }

    out.af_state = af_state_;
    out.uncompensated_vcm_code = horiz_vcm_code_;
    out.target_vcm_code =
        (input.af_mode == AfMode::Off)
            ? horiz_vcm_code_
            : profile_.vcm_gravity.compensateCode(horiz_vcm_code_, grav_unit, input.flipped_front);

    const float user_ev = std::isfinite(input.user_ev_compensation)
                              ? std::clamp(input.user_ev_compensation, -4.0f, 4.0f)
                              : 0.0f;
    uint64_t max_shutter_ns = 33333333ULL;
    if (!input.video_mode) {
        if (omega > 0.45f) {
            max_shutter_ns = 4000000ULL;
        } else if (input.night_scene) {
            if (peak_omega > 0.15f) {
                max_shutter_ns = 20000000ULL;
            } else if (peak_omega < 0.02f) {
                max_shutter_ns = 1000000000ULL;
            } else if (out.ois_mode == OisRequestMode::StabilizeStill && peak_omega < 0.08f) {
                max_shutter_ns = 500000000ULL;
            } else {
                max_shutter_ns = 250000000ULL;
            }
        } else if (peak_omega > 0.35f) {
            max_shutter_ns = 8333333ULL;
        } else if (peak_omega > 0.15f) {
            max_shutter_ns = 20000000ULL;
        } else if (out.ois_mode == OisRequestMode::StabilizeStill && peak_omega < 0.08f) {
            max_shutter_ns = 100000000ULL;
        } else if (out.ois_mode == OisRequestMode::StabilizeStill ||
                   out.ois_mode == OisRequestMode::Center) {
            max_shutter_ns = 50000000ULL;
        }
    } else if (omega > 0.55f) {
        max_shutter_ns = 10000000ULL;
    }
    if (input.max_shutter_ns > 0ULL) {
        max_shutter_ns = std::min(max_shutter_ns, input.max_shutter_ns);
    }
    const uint64_t min_shutter_ns = 50000ULL;
    if (max_shutter_ns < min_shutter_ns) {
        max_shutter_ns = min_shutter_ns;
    }
    const uint64_t effective_max_shutter_ns = std::clamp(
        quantizeAntiflicker(max_shutter_ns, input.antiflicker_hz, max_shutter_ns),
        min_shutter_ns, max_shutter_ns);

    if (input.ae_precapture_cancel) {
        ae_precapture_active_ = false;
        ae_precapture_frames_ = 0;
    } else if (input.ae_precapture_start) {
        ae_precapture_active_ = true;
        ae_precapture_frames_ = 0;
    }

    if (input.ae_lock) {
        const uint64_t safe_cur_exp = std::max<uint64_t>(input.current_exposure_ns, min_shutter_ns);
        const float safe_cur_gain =
            std::isfinite(input.current_analog_gain)
                ? std::clamp(input.current_analog_gain, profile_.min_analog_gain,
                             profile_.max_analog_gain_binned)
                : profile_.min_analog_gain;
        if (!ae_was_locked_) {
            ae_was_locked_ = true;
            ae_locked_exp_ns_ = safe_cur_exp;
            ae_locked_gain_ = safe_cur_gain;
            ae_locked_last_user_ev_ = last_user_ev_;
            ae_locked_base_total_ =
                (static_cast<double>(safe_cur_exp) * static_cast<double>(safe_cur_gain)) /
                std::pow(2.0, static_cast<double>(last_user_ev_));
        }
        if (std::fabs(user_ev - ae_locked_last_user_ev_) > 1e-4f) {
            double target_total =
                ae_locked_base_total_ * std::pow(2.0, static_cast<double>(user_ev));
            if (!std::isfinite(target_total) || target_total <= 0.0) {
                target_total =
                    static_cast<double>(ae_locked_exp_ns_) * static_cast<double>(ae_locked_gain_);
            }
            const uint64_t locked_max_shutter_ns = std::max(max_shutter_ns, ae_locked_exp_ns_);
            uint64_t desired_exp = static_cast<uint64_t>(
                std::clamp(target_total, static_cast<double>(min_shutter_ns),
                           static_cast<double>(locked_max_shutter_ns)));
            desired_exp = quantizeAntiflicker(desired_exp, input.antiflicker_hz,
                                              locked_max_shutter_ns);
            desired_exp = std::clamp(desired_exp, min_shutter_ns, locked_max_shutter_ns);
            float desired_gain =
                static_cast<float>(target_total / static_cast<double>(desired_exp));
            desired_gain = std::clamp(desired_gain, profile_.min_analog_gain,
                                      profile_.max_analog_gain_binned);
            ae_locked_exp_ns_ = desired_exp;
            ae_locked_gain_ = desired_gain;
            ae_locked_last_user_ev_ = user_ev;
        }
        ae_converged_ = false;
        ae_warm_seeded_ = false;
        ae_settle_skip_ = 0U;
        ae_precapture_active_ = false;
        ae_precapture_frames_ = 0;
        ae_last_exp_ns_ = ae_locked_exp_ns_;
        ae_last_gain_ = ae_locked_gain_;
        ae_last_antiflicker_hz_ = input.antiflicker_hz;
        out.ae_state = AeState::Locked;
        out.exposure_ev_compensation = user_ev;
        out.target_exposure_ns = ae_locked_exp_ns_;
        out.target_analog_gain = ae_locked_gain_;
    } else if (input.stats.valid()) {
        const bool was_locked = ae_was_locked_;
        const float prev_user_ev = last_user_ev_;
        ae_was_locked_ = false;
        last_user_ev_ = user_ev;
        ae_y_scratch_.clear();
        ae_y_scratch_.reserve(input.stats.linear_rgb.size());
        ae_roi_y_scratch_.clear();
        const bool use_ae_roi =
            input.has_ae_roi && input.stats.cols >= 2U && input.stats.rows >= 2U;
        if (use_ae_roi) {
            ae_roi_y_scratch_.reserve(input.stats.linear_rgb.size() / 4U + 4U);
        }
        const float rx0 = std::clamp(input.ae_roi_norm[0], 0.0f, 1.0f);
        const float ry0 = std::clamp(input.ae_roi_norm[1], 0.0f, 1.0f);
        const float rx1 = std::clamp(input.ae_roi_norm[2], rx0, 1.0f);
        const float ry1 = std::clamp(input.ae_roi_norm[3], ry0, 1.0f);
        for (uint32_t r = 0; r < input.stats.rows; ++r) {
            const float ny = (static_cast<float>(r) + 0.5f) / static_cast<float>(input.stats.rows);
            for (uint32_t c_idx = 0; c_idx < input.stats.cols; ++c_idx) {
                const auto& c = input.stats.linear_rgb[static_cast<size_t>(r) * input.stats.cols + c_idx];
                float raw_y = 0.2126f * c.x + 0.7152f * c.y + 0.0722f * c.z;
                float safe_y = std::isfinite(raw_y) ? std::max(1e-5f, raw_y) : 1e-5f;
                ae_y_scratch_.push_back(safe_y);
                if (use_ae_roi) {
                    const float nx =
                        (static_cast<float>(c_idx) + 0.5f) / static_cast<float>(input.stats.cols);
                    if (nx >= rx0 && nx <= rx1 && ny >= ry0 && ny <= ry1) {
                        ae_roi_y_scratch_.push_back(safe_y);
                    }
                }
            }
        }
        const size_t mid_y = ae_y_scratch_.size() / 2U;
        std::nth_element(ae_y_scratch_.begin(),
                         ae_y_scratch_.begin() + static_cast<std::ptrdiff_t>(mid_y),
                         ae_y_scratch_.end());
        float median_y = ae_y_scratch_[mid_y];
        if (!ae_roi_y_scratch_.empty()) {
            const size_t mid_roi = ae_roi_y_scratch_.size() / 2U;
            std::nth_element(ae_roi_y_scratch_.begin(),
                             ae_roi_y_scratch_.begin() + static_cast<std::ptrdiff_t>(mid_roi),
                             ae_roi_y_scratch_.end());
            const float roi_median_y = ae_roi_y_scratch_[mid_roi];
            median_y = std::exp(0.75f * std::log(std::max(roi_median_y, 1e-5f)) +
                                0.25f * std::log(std::max(median_y, 1e-5f)));
        }

        const bool user_ev_changed = std::fabs(user_ev - prev_user_ev) > 1e-4f;
        const bool antiflicker_changed = (input.antiflicker_hz != ae_last_antiflicker_hz_);
        if (was_locked || user_ev_changed || antiflicker_changed || input.ae_precapture_start) {
            ae_settle_skip_ = 0U;
        }
        const bool can_hold_settle =
            ae_initialized_ && ae_settle_skip_ > 0U && !was_locked && !user_ev_changed &&
            !antiflicker_changed && !input.ae_precapture_start &&
            ae_last_exp_ns_ >= min_shutter_ns && ae_last_exp_ns_ <= max_shutter_ns;

        float target_y = 0.18f;
        const float clipped = std::isfinite(input.stats.highlight_clipped_fraction)
                                  ? std::clamp(input.stats.highlight_clipped_fraction, 0.0f, 1.0f)
                                  : 0.0f;
        const float ettr_u = std::clamp((clipped - 0.008f) / (0.070f - 0.008f), 0.0f, 1.0f);
        const float max_ettr_ev = input.video_mode ? 0.9f : 1.2f;
        const float raw_ettr_ev = -(ettr_u * ettr_u * (3.0f - 2.0f * ettr_u)) * max_ettr_ev;
        if (!ettr_initialized_) {
            smooth_ettr_ev_ = raw_ettr_ev;
            ettr_initialized_ = true;
        } else if (!can_hold_settle) {
            const float ettr_alpha = scaleAlphaForDt(0.10f, frame_dt_s);
            smooth_ettr_ev_ = (1.0f - ettr_alpha) * smooth_ettr_ev_ + ettr_alpha * raw_ettr_ev;
        }
        const float total_shift_ev = std::clamp(smooth_ettr_ev_ + user_ev, -4.5f, 4.0f);
        target_y *= std::pow(2.0f, total_shift_ev);
        out.exposure_ev_compensation = total_shift_ev;

        const bool auto_flash_mode = (input.ae_mode == 2U || input.ae_mode == 4U);
        const float flash_ref_y = 0.18f * std::pow(2.0f, std::clamp(user_ev, -4.0f, 4.0f));
        auto resolveAeState = [&](bool converged, uint64_t exp_ns, float gain) -> AeState {
            const bool railed_dark =
                (exp_ns >= effective_max_shutter_ns && gain >= profile_.max_analog_gain_binned - 0.5f &&
                 median_y < flash_ref_y * 0.4f);
            const bool flash_needed =
                auto_flash_mode && (gain >= 4.0f || median_y < flash_ref_y * 0.4f);
            if (ae_precapture_active_) {
                ++ae_precapture_frames_;
                if (converged || railed_dark || ae_precapture_frames_ >= 6U) {
                    ae_precapture_active_ = false;
                    ae_precapture_frames_ = 0;
                    return flash_needed ? AeState::FlashRequired : AeState::Converged;
                }
                return AeState::Precapture;
            }
            if (flash_needed && converged) {
                return AeState::FlashRequired;
            }
            return converged ? AeState::Converged : AeState::Searching;
        };

        float err_ev = std::clamp(std::log2(target_y / std::max(median_y, 1e-5f)), -4.0f, 4.0f);
        const float hold_deadband_ev = input.video_mode ? 0.15f : 0.10f;
        const bool can_hold_deadband =
            ae_initialized_ && ae_converged_ && !was_locked && !user_ev_changed &&
            !antiflicker_changed && std::abs(err_ev) < hold_deadband_ev &&
            ae_last_exp_ns_ >= min_shutter_ns && ae_last_exp_ns_ <= max_shutter_ns;
        if (can_hold_settle) {
            --ae_settle_skip_;
            out.target_exposure_ns = ae_last_exp_ns_;
            out.target_analog_gain = ae_last_gain_;
            out.ae_state = resolveAeState(ae_converged_, ae_last_exp_ns_, ae_last_gain_);
        } else if (can_hold_deadband) {
            out.target_exposure_ns = ae_last_exp_ns_;
            out.target_analog_gain = ae_last_gain_;
            if (ae_precapture_active_) {
                ae_precapture_active_ = false;
                ae_precapture_frames_ = 0;
            }
            const bool flash_needed =
                auto_flash_mode && (ae_last_gain_ >= 4.0f || median_y < flash_ref_y * 0.4f);
            out.ae_state = flash_needed ? AeState::FlashRequired : AeState::Converged;
        } else {
            const uint64_t prev_exp_ns = ae_initialized_ ? ae_last_exp_ns_ : 0ULL;
            const bool was_initialized = ae_initialized_;
            const bool was_warm_seeded = ae_warm_seeded_;
            const bool prev_railed_dark =
                was_initialized && !was_warm_seeded && ae_last_exp_ns_ >= effective_max_shutter_ns &&
                ae_last_gain_ >= profile_.max_analog_gain_binned - 0.5f;
            float step_gain;
            if (!was_initialized) {
                step_gain = 0.85f;
            } else if (input.ae_pipeline_lag_frames > 0U) {
                step_gain = input.video_mode ? 0.35f : (ae_precapture_active_ ? 0.55f : 0.45f);
            } else {
                step_gain = (std::abs(err_ev) > 1.5f)
                                ? 0.55f
                                : (input.video_mode ? 0.24f : 0.40f);
            }
            const float max_step_ev =
                (!was_initialized || input.ae_pipeline_lag_frames == 0U)
                    ? 3.5f
                    : (input.video_mode ? 0.85f : 1.25f);
            float step_ev = std::clamp(err_ev * step_gain, -max_step_ev, max_step_ev);
            ae_initialized_ = true;
            ae_warm_seeded_ = false;
            smooth_ev_ = step_ev;

            float safe_gain =
                std::isfinite(input.current_analog_gain) ? std::max(input.current_analog_gain, 1.0f) : 1.0f;
            const bool use_settled_base =
                was_initialized && (input.ae_pipeline_lag_frames > 0U || was_warm_seeded) &&
                !was_locked;
            const double base_exp =
                use_settled_base
                    ? static_cast<double>(std::max<uint64_t>(ae_last_exp_ns_, 50000ULL))
                    : static_cast<double>(std::max<uint64_t>(input.current_exposure_ns, 50000ULL));
            const double base_gain =
                use_settled_base
                    ? static_cast<double>(std::max(ae_last_gain_, profile_.min_analog_gain))
                    : static_cast<double>(safe_gain);
            double cur_total = base_exp * base_gain;
            double target_total = cur_total * std::pow(2.0, static_cast<double>(step_ev));
            if (!std::isfinite(target_total)) {
                target_total = cur_total;
            }

            uint64_t desired_exp = static_cast<uint64_t>(
                std::clamp(target_total, static_cast<double>(min_shutter_ns),
                           static_cast<double>(max_shutter_ns)));
            desired_exp = quantizeAntiflicker(desired_exp, input.antiflicker_hz, max_shutter_ns,
                                              prev_exp_ns);
            desired_exp = std::clamp(desired_exp, min_shutter_ns, max_shutter_ns);

            float desired_gain = static_cast<float>(target_total / static_cast<double>(desired_exp));
            desired_gain = std::clamp(desired_gain, profile_.min_analog_gain,
                                      profile_.max_analog_gain_binned);

            const double new_total =
                static_cast<double>(desired_exp) * static_cast<double>(desired_gain);
            if (input.ae_pipeline_lag_frames > 0U && cur_total > 0.0 && new_total > 0.0 &&
                std::fabs(std::log2(new_total / cur_total)) > 0.03) {
                ae_settle_skip_ = input.ae_pipeline_lag_frames;
            }
            ae_last_exp_ns_ = desired_exp;
            ae_last_gain_ = desired_gain;
            ae_last_antiflicker_hz_ = input.antiflicker_hz;
            const bool now_railed_dark =
                desired_exp >= effective_max_shutter_ns &&
                desired_gain >= profile_.max_analog_gain_binned - 0.5f &&
                median_y < flash_ref_y * 0.4f;
            if (ae_converged_) {
                ae_converged_ = (std::abs(err_ev) <= 0.18f) || (prev_railed_dark && now_railed_dark);
            } else {
                ae_converged_ = (std::abs(err_ev) < 0.14f) || (prev_railed_dark && now_railed_dark);
            }
            out.target_exposure_ns = desired_exp;
            out.target_analog_gain = desired_gain;
            out.ae_state = resolveAeState(ae_converged_, desired_exp, desired_gain);
        }
    } else {
        ae_was_locked_ = false;
        last_user_ev_ = user_ev;
        if (ae_precapture_active_) {
            ++ae_precapture_frames_;
            if (ae_precapture_frames_ >= 6U) {
                ae_precapture_active_ = false;
                ae_precapture_frames_ = 0;
                out.ae_state = AeState::Converged;
            } else {
                out.ae_state = AeState::Precapture;
            }
        } else {
            out.ae_state = AeState::Searching;
        }
        out.target_exposure_ns = input.current_exposure_ns;
        out.target_analog_gain = std::isfinite(input.current_analog_gain)
                                     ? std::clamp(input.current_analog_gain, profile_.min_analog_gain,
                                                  profile_.max_analog_gain_binned)
                                     : profile_.min_analog_gain;
    }

    if (input.awb_lock) {
        out.awb_state = AwbState::Locked;
        out.wb_gains = {std::exp(smooth_log_rg_), 1.0f, std::exp(smooth_log_bg_)};
        out.estimated_cct = estimateCctFromWb(profile_, 1.0f / out.wb_gains[0], 1.0f / out.wb_gains[2]);
    } else if (input.stats.valid()) {
        double sum_r = 0.0;
        double sum_g = 0.0;
        double sum_b = 0.0;
        double gw_r = 0.0;
        double gw_g = 0.0;
        double gw_b = 0.0;
        double luma_acc_awb = 0.0;
        size_t luma_cnt_awb = 0U;
        for (const auto& c : input.stats.linear_rgb) {
            if (!std::isfinite(c.x) || !std::isfinite(c.y) || !std::isfinite(c.z)) {
                continue;
            }
            luma_acc_awb += static_cast<double>(std::max(c.y, 0.0f));
            ++luma_cnt_awb;
            float mx = std::max({c.x, c.y, c.z});
            if (mx > 0.92f || c.y < 0.012f) {
                continue;
            }
            float rx = std::max(c.x, 1e-4f);
            float bz = std::max(c.z, 1e-4f);
            float rg = rx / c.y;
            float bg = bz / c.y;
            if (rg < 0.18f || rg > 1.60f || bg < 0.12f || bg > 1.60f) {
                continue;
            }
            float luma_w = std::clamp(c.y * 4.0f, 0.1f, 1.0f);
            gw_r += static_cast<double>(rx) * luma_w;
            gw_g += static_cast<double>(c.y) * luma_w;
            gw_b += static_cast<double>(bz) * luma_w;
            float dist2_planck = distanceToPlanckianSq(profile_, rg, bg);
            float w = std::exp(-dist2_planck / (2.0f * 0.15f * 0.15f)) * luma_w;
            sum_r += static_cast<double>(rx) * w;
            sum_g += static_cast<double>(c.y) * w;
            sum_b += static_cast<double>(bz) * w;
        }
        bool have_est = false;
        float avg_rg = 0.4406f;
        float avg_bg = 0.4672f;
        if (sum_g > 1e-5) {
            avg_rg = static_cast<float>(sum_r / sum_g);
            avg_bg = static_cast<float>(sum_b / sum_g);
            have_est = true;
        } else if (gw_g > 1e-5) {
            avg_rg = static_cast<float>(gw_r / gw_g);
            avg_bg = static_cast<float>(gw_b / gw_g);
            have_est = true;
        }
        const float mean_y_awb =
            luma_cnt_awb > 0U ? static_cast<float>(luma_acc_awb / static_cast<double>(luma_cnt_awb))
                              : 0.0f;
        if (have_est) {
            float log_gain_r = std::log(std::clamp(1.0f / std::max(avg_rg, 0.15f), 0.85f, 4.8f));
            float log_gain_b = std::log(std::clamp(1.0f / std::max(avg_bg, 0.12f), 0.85f, 4.8f));
            if (!awb_initialized_) {
                smooth_log_rg_ = log_gain_r;
                smooth_log_bg_ = log_gain_b;
                awb_initialized_ = (mean_y_awb >= 0.02f);
            } else {
                const float base_alpha = (mean_y_awb < 0.02f) ? 0.65f : 0.25f;
                const float alpha = scaleAlphaForDt(base_alpha, frame_dt_s);
                smooth_log_rg_ = (1.0f - alpha) * smooth_log_rg_ + alpha * log_gain_r;
                smooth_log_bg_ = (1.0f - alpha) * smooth_log_bg_ + alpha * log_gain_b;
            }
            float delta = std::hypot(log_gain_r - smooth_log_rg_, log_gain_b - smooth_log_bg_);
            out.awb_state = delta < 0.05f ? AwbState::Converged : AwbState::Searching;
        } else {
            out.awb_state = AwbState::Searching;
        }
        out.wb_gains = {std::exp(smooth_log_rg_), 1.0f, std::exp(smooth_log_bg_)};
        out.estimated_cct = estimateCctFromWb(profile_, 1.0f / out.wb_gains[0], 1.0f / out.wb_gains[2]);
    } else {
        out.awb_state = AwbState::Searching;
        out.wb_gains = {std::exp(smooth_log_rg_), 1.0f, std::exp(smooth_log_bg_)};
        out.estimated_cct = 5200.0f;
    }

    return out;
}

}
