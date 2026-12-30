/*
 * SPDX-FileCopyrightText: 2026 The LineageOS Project
 * SPDX-License-Identifier: Apache-2.0
 */

#include "mindone/cam/ThreeAEngine.h"

#include <algorithm>
#include <cmath>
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

uint64_t quantizeAntiflicker(uint64_t exp_ns, uint32_t hz, uint64_t prev_exp_ns = 0ULL) {
    if (hz != 50 && hz != 60) {
        return exp_ns;
    }
    uint64_t half_period_ns = hz == 50 ? 10000000ULL : 8333333ULL;
    if (exp_ns < half_period_ns) {
        return exp_ns;
    }
    if (prev_exp_ns >= half_period_ns && (prev_exp_ns % half_period_ns) == 0ULL) {
        const double prev_n = static_cast<double>(prev_exp_ns / half_period_ns);
        const double cur_n = static_cast<double>(exp_ns) / static_cast<double>(half_period_ns);
        if (std::fabs(cur_n - prev_n) <= 0.65) {
            return prev_exp_ns;
        }
    }
    uint64_t n = std::max<uint64_t>(1ULL, (exp_ns + half_period_ns / 2ULL) / half_period_ns);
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
    float best_dist = std::numeric_limits<float>::max();
    float best_cct = 5200.0f;
    for (size_t i = 0; i < profile.illuminants.size(); ++i) {
        const auto& a = profile.illuminants[i];
        float da = std::hypot(rg - a.wb_rg, bg - a.wb_bg);
        if (da < best_dist) {
            best_dist = da;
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
                float d = std::hypot(rg - px, bg - py);
                if (d < best_dist && a.cct > 0.0f && b.cct > 0.0f) {
                    best_dist = d;
                    float inv_cct = (1.0f / a.cct) * (1.0f - t) + (1.0f / b.cct) * t;
                    best_cct = 1.0f / std::max(inv_cct, 1e-6f);
                }
            }
        }
    }
    return std::clamp(best_cct, 2300.0f, 9000.0f);
}

float distanceToPlanckian(const SensorProfile& profile, float rg, float bg) {
    if (profile.illuminants.empty()) {
        return 0.0f;
    }
    float best = std::numeric_limits<float>::max();
    for (size_t i = 0; i < profile.illuminants.size(); ++i) {
        const auto& a = profile.illuminants[i];
        best = std::min(best, std::hypot(rg - a.wb_rg, bg - a.wb_bg));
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
                best = std::min(best, std::hypot(rg - px, bg - py));
            }
        }
    }
    return best;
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
    const uint8_t* packed_base = use_packed_mtk ? raw.packedData() : nullptr;
    const size_t min_packed_stride = static_cast<size_t>(raw.width / 4U) * 5U;
    const size_t packed_stride = raw.packed_stride_bytes > 0U
                                     ? static_cast<size_t>(raw.packed_stride_bytes)
                                     : min_packed_stride;
    const uint16_t* raw_pixels = raw.pixels.empty() ? nullptr : raw.pixels.data();
    const uint32_t raw_w = raw.width;
    auto sampleFast = [use_packed_mtk, packed_base, packed_stride, raw_pixels, raw_w](
                          uint32_t px, uint32_t py) -> uint16_t {
        if (raw_pixels) {
            return raw_pixels[static_cast<size_t>(py) * raw_w + px];
        }
        if (use_packed_mtk) {
            const uint8_t* row = packed_base + static_cast<size_t>(py) * packed_stride;
            const size_t boff = static_cast<size_t>(px >> 2U) * 5U;
            const uint32_t sub = px & 3U;
            const uint64_t w = static_cast<uint64_t>(row[boff + 0U]) |
                               (static_cast<uint64_t>(row[boff + 1U]) << 8U) |
                               (static_cast<uint64_t>(row[boff + 2U]) << 16U) |
                               (static_cast<uint64_t>(row[boff + 3U]) << 24U) |
                               (static_cast<uint64_t>(row[boff + 4U]) << 32U);
            return static_cast<uint16_t>((w >> (sub * 10U)) & 0x03FFU);
        }
        return 0U;
    };
    const uint32_t full_w =
        raw.sensor_full_width >= raw.width ? raw.sensor_full_width : raw.width;
    const uint32_t full_h =
        raw.sensor_full_height >= raw.height ? raw.sensor_full_height : raw.height;
    const float full_w_inv = 1.0f / static_cast<float>(std::max<uint32_t>(full_w - 1U, 1U));
    const float full_h_inv = 1.0f / static_cast<float>(std::max<uint32_t>(full_h - 1U, 1U));
    const uint32_t sub_n = (step_x >= cell * 2U && step_y >= cell * 2U) ? 2U : 1U;
    const uint32_t sub_sx = std::max(cell, (step_x / sub_n) & align_mask);
    const uint32_t sub_sy = std::max(cell, (step_y / sub_n) & align_mask);

    for (uint32_t cy = 0; cy < g.rows; ++cy) {
        uint32_t y = std::min(cy * step_y, raw.height - cell) & align_mask;
        for (uint32_t cx = 0; cx < g.cols; ++cx) {
            uint32_t x = std::min(cx * step_x, raw.width - cell) & align_mask;
            double ch_sum[4] = {0.0, 0.0, 0.0, 0.0};
            uint32_t qcnt = 0U;
            for (uint32_t sy_i = 0U; sy_i < sub_n; ++sy_i) {
                uint32_t qy = std::min(y + sy_i * sub_sy, raw.height - cell) & align_mask;
                for (uint32_t sx_i = 0U; sx_i < sub_n; ++sx_i) {
                    uint32_t qx = std::min(x + sx_i * sub_sx, raw.width - cell) & align_mask;
                    for (uint32_t dy = 0; dy < 2U; ++dy) {
                        for (uint32_t dx = 0; dx < 2U; ++dx) {
                            uint32_t px = qx + dx * half;
                            uint32_t py = qy + dy * half;
                            uint8_t ch = cfaChannelAt(raw.cfa, dx, dy);
                            float bl = raw.black_level[ch];
                            float denom = std::max(raw.white_level - bl, 1.0f);
                            ch_sum[ch] += static_cast<double>(
                                              static_cast<float>(sampleFast(px, py)) - bl) /
                                          static_cast<double>(denom);
                        }
                    }
                    ++qcnt;
                }
            }
            const float inv_q = 1.0f / static_cast<float>(std::max(qcnt, 1U));
            float r = std::max(0.0f, static_cast<float>(ch_sum[0]) * inv_q);
            float g1 = std::max(0.0f, static_cast<float>(ch_sum[1]) * inv_q);
            float g2 = std::max(0.0f, static_cast<float>(ch_sum[2]) * inv_q);
            float b = std::max(0.0f, static_cast<float>(ch_sum[3]) * inv_q);
            const bool raw_clipped = (r >= 0.98f || g1 >= 0.98f || g2 >= 0.98f || b >= 0.98f);
            if (use_lsc) {
                const float nx = std::clamp(
                    static_cast<float>(raw.sensor_crop_x + x + step_x / 2U) * full_w_inv, 0.0f,
                    1.0f);
                const float ny = std::clamp(
                    static_cast<float>(raw.sensor_crop_y + y + step_y / 2U) * full_h_inv, 0.0f,
                    1.0f);
                r = std::min(r * lsc->sample(nx, ny, 0U), 1.0f);
                g1 = std::min(g1 * lsc->sample(nx, ny, 1U), 1.0f);
                g2 = std::min(g2 * lsc->sample(nx, ny, 2U), 1.0f);
                b = std::min(b * lsc->sample(nx, ny, 3U), 1.0f);
            }
            float gr = 0.5f * (g1 + g2);
            size_t idx = static_cast<size_t>(cy) * g.cols + cx;
            g.linear_rgb[idx] = {r, gr, b};
            float grad_acc = 0.0f;
            float luma_acc = 0.0f;
            uint32_t gcnt = 0U;
            const uint32_t p_step = cell;
            if (compute_sharpness && x >= p_step && x + cell + p_step <= raw.width && y >= p_step &&
                y + cell + p_step <= raw.height) {
                const uint32_t g_off_x = (cfaChannelAt(raw.cfa, 0U, 0U) == 1U ||
                                          cfaChannelAt(raw.cfa, 0U, 0U) == 2U)
                                             ? 0U
                                             : half;
                const uint32_t g_off_y = 0U;
                const uint32_t rad = (step_x >= p_step * 4U && step_y >= p_step * 4U) ? 2U : 1U;
                const float bl_g = 0.5f * (raw.black_level[1] + raw.black_level[2]);
                const float inv_g = 1.0f / std::max(raw.white_level - bl_g, 1.0f);
                for (int32_t oy = -static_cast<int32_t>(rad); oy <= static_cast<int32_t>(rad);
                     ++oy) {
                    const int32_t sy = static_cast<int32_t>(y + g_off_y) + oy * static_cast<int32_t>(p_step);
                    if (sy < static_cast<int32_t>(p_step) ||
                        sy + static_cast<int32_t>(p_step) >= static_cast<int32_t>(raw.height)) {
                        continue;
                    }
                    const uint32_t sy_u = static_cast<uint32_t>(sy);
                    const uint32_t sy_up = sy_u - p_step;
                    const uint32_t sy_dn = sy_u + p_step;
                    for (int32_t ox = -static_cast<int32_t>(rad); ox <= static_cast<int32_t>(rad);
                         ++ox) {
                        const int32_t sx =
                            static_cast<int32_t>(x + g_off_x) + ox * static_cast<int32_t>(p_step);
                        if (sx < static_cast<int32_t>(p_step) ||
                            sx + static_cast<int32_t>(p_step) >= static_cast<int32_t>(raw.width)) {
                            continue;
                        }
                        const uint32_t sx_u = static_cast<uint32_t>(sx);
                        const float gc =
                            std::max(static_cast<float>(sampleFast(sx_u, sy_u)) - bl_g, 0.0f) *
                            inv_g;
                        const float gl =
                            std::max(static_cast<float>(sampleFast(sx_u - p_step, sy_u)) - bl_g,
                                     0.0f) *
                            inv_g;
                        const float grn =
                            std::max(static_cast<float>(sampleFast(sx_u + p_step, sy_u)) - bl_g,
                                     0.0f) *
                            inv_g;
                        const float gu =
                            std::max(static_cast<float>(sampleFast(sx_u, sy_up)) - bl_g,
                                     0.0f) *
                            inv_g;
                        const float gd =
                            std::max(static_cast<float>(sampleFast(sx_u, sy_dn)) - bl_g,
                                     0.0f) *
                            inv_g;
                        const float gx_d = grn - gl;
                        const float gy_d = gd - gu;
                        grad_acc += gx_d * gx_d + gy_d * gy_d;
                        luma_acc += gc;
                        ++gcnt;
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
    af_stable_frames_ = 0;
    auto init_wb = profile_.interpolateWbGains(5200.0f);
    smooth_log_rg_ = std::log(init_wb[0]);
    smooth_log_bg_ = std::log(init_wb[2]);
    awb_initialized_ = false;
    last_sof_ns_ = 0;
    smooth_ev_ = 0.0f;
    smooth_ettr_ev_ = 0.0f;
    ettr_initialized_ = false;
    ae_initialized_ = false;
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

PdafResult OpenThreeAEngine::solvePdafPhase(const PdafRoiSamples& samples, int32_t max_lag) {
    PdafResult out;
    if (!samples.valid() || max_lag < 2) {
        return out;
    }
    int32_t lag_lim = std::min<int32_t>(max_lag, static_cast<int32_t>(samples.width) / 4);
    if (lag_lim < 2) {
        return out;
    }

    int32_t num_lags = 2 * lag_lim + 1;
    std::vector<float> costs(static_cast<size_t>(num_lags), 0.0f);
    double texture_energy = 0.0;
    uint64_t texture_cnt = 0;

    for (uint32_t y = 0; y < samples.height; ++y) {
        const float* lrow = samples.left.data() + static_cast<size_t>(y) * samples.width;
        for (int32_t x = lag_lim; x < static_cast<int32_t>(samples.width) - lag_lim - 1; ++x) {
            float d = lrow[x + 1] - lrow[x];
            texture_energy += static_cast<double>(d * d);
            texture_cnt++;
        }
    }

    for (int32_t lag = -lag_lim; lag <= lag_lim; ++lag) {
        double sad = 0.0;
        uint64_t cnt = 0;
        for (uint32_t y = 0; y < samples.height; ++y) {
            const float* lrow = samples.left.data() + static_cast<size_t>(y) * samples.width;
            const float* rrow = samples.right.data() + static_cast<size_t>(y) * samples.width;
            for (int32_t x = lag_lim; x < static_cast<int32_t>(samples.width) - lag_lim; ++x) {
                sad += std::abs(lrow[x] - rrow[x + lag]);
                cnt++;
            }
        }
        costs[static_cast<size_t>(lag + lag_lim)] =
            cnt > 0 ? static_cast<float>(sad / static_cast<double>(cnt)) : 1e9f;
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
    float omega = gyroNorm(input.gyro_rps);
    double frame_dt_s = 1.0 / 30.0;
    if (input.sof_boottime_ns > last_sof_ns_ && last_sof_ns_ > 0ULL) {
        frame_dt_s = std::clamp(
            static_cast<double>(input.sof_boottime_ns - last_sof_ns_) * 1e-9, 1e-3, 0.25);
    }
    if (input.sof_boottime_ns > 0ULL) {
        last_sof_ns_ = input.sof_boottime_ns;
    }

    if (input.af_mode == AfMode::Off) {
        af_state_ = AfState::Inactive;
        horiz_vcm_code_ = input.current_vcm_code;
        vcm_settle_skip_ = 0;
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

        if (vcm_settle_skip_ > 0U) {
            --vcm_settle_skip_;
            out.ois_mode = OisRequestMode::Center;
        } else if (pdaf.valid && pdaf.confidence >= 0.35f) {
            const float deadband = video_mode ? 0.35f : 0.20f;
            if (std::abs(pdaf.phase_shift_px) <= deadband) {
                af_stable_frames_++;
                if (af_state_ == AfState::ActiveScan) {
                    af_state_ = AfState::FocusedLocked;
                } else if (af_stable_frames_ >= 2U) {
                    af_state_ = AfState::PassiveFocused;
                }
                out.ois_mode = video_mode ? OisRequestMode::StabilizeVideo
                                          : OisRequestMode::StabilizeStill;
            } else {
                af_stable_frames_ = 0;
                const float step = std::clamp(pdaf.delta_vcm_code * 0.85f, -max_step, max_step);
                const int32_t next_code = static_cast<int32_t>(std::lround(
                    static_cast<float>(horiz_vcm_code_) + step));
                const uint16_t clamped_code = static_cast<uint16_t>(std::clamp(
                    next_code, static_cast<int32_t>(profile_.vcm_gravity.min_code),
                    static_cast<int32_t>(profile_.vcm_gravity.max_code)));
                if (std::abs(static_cast<int32_t>(clamped_code) -
                             static_cast<int32_t>(horiz_vcm_code_)) > 2) {
                    vcm_settle_skip_ = input.vcm_pipeline_lag_frames;
                }
                horiz_vcm_code_ = clamped_code;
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
                     std::max(0.04f, cdaf_locked_luma_ * 0.22f));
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
    if (omega > 0.35f) {
        max_shutter_ns = 4000000ULL;
    } else if (omega > 0.15f) {
        max_shutter_ns = 8333333ULL;
    } else if (!input.video_mode) {
        if (input.night_scene) {
            if (omega < 0.02f) {
                max_shutter_ns = 1000000000ULL;
            } else if (out.ois_mode == OisRequestMode::StabilizeStill && omega < 0.08f) {
                max_shutter_ns = 500000000ULL;
            } else {
                max_shutter_ns = 250000000ULL;
            }
        } else if (out.ois_mode == OisRequestMode::StabilizeStill && omega < 0.08f) {
            max_shutter_ns = 100000000ULL;
        } else if (out.ois_mode == OisRequestMode::StabilizeStill ||
                   out.ois_mode == OisRequestMode::Center) {
            max_shutter_ns = 50000000ULL;
        }
    }
    if (input.max_shutter_ns > 0ULL) {
        max_shutter_ns = std::min(max_shutter_ns, input.max_shutter_ns);
    }
    const uint64_t min_shutter_ns = 50000ULL;
    if (max_shutter_ns < min_shutter_ns) {
        max_shutter_ns = min_shutter_ns;
    }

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
            desired_exp = quantizeAntiflicker(desired_exp, input.antiflicker_hz);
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
        std::vector<float> y_vals;
        y_vals.reserve(input.stats.linear_rgb.size());
        std::vector<float> roi_y_vals;
        const bool use_ae_roi =
            input.has_ae_roi && input.stats.cols >= 2U && input.stats.rows >= 2U;
        if (use_ae_roi) {
            roi_y_vals.reserve(input.stats.linear_rgb.size() / 4U + 4U);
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
                y_vals.push_back(safe_y);
                if (use_ae_roi) {
                    const float nx =
                        (static_cast<float>(c_idx) + 0.5f) / static_cast<float>(input.stats.cols);
                    if (nx >= rx0 && nx <= rx1 && ny >= ry0 && ny <= ry1) {
                        roi_y_vals.push_back(safe_y);
                    }
                }
            }
        }
        std::sort(y_vals.begin(), y_vals.end());
        float median_y = y_vals[y_vals.size() / 2];
        if (!roi_y_vals.empty()) {
            std::sort(roi_y_vals.begin(), roi_y_vals.end());
            const float roi_median_y = roi_y_vals[roi_y_vals.size() / 2];
            median_y = std::exp(0.75f * std::log(std::max(roi_median_y, 1e-5f)) +
                                0.25f * std::log(std::max(median_y, 1e-5f)));
        }

        float target_y = 0.18f;
        const float clipped = std::isfinite(input.stats.highlight_clipped_fraction)
                                  ? std::clamp(input.stats.highlight_clipped_fraction, 0.0f, 1.0f)
                                  : 0.0f;
        const float ettr_u = std::clamp((clipped - 0.008f) / (0.070f - 0.008f), 0.0f, 1.0f);
        const float raw_ettr_ev = -(ettr_u * ettr_u * (3.0f - 2.0f * ettr_u)) * 1.8f;
        if (!ettr_initialized_) {
            smooth_ettr_ev_ = raw_ettr_ev;
            ettr_initialized_ = true;
        } else {
            const float ettr_alpha = scaleAlphaForDt(0.25f, frame_dt_s);
            smooth_ettr_ev_ = (1.0f - ettr_alpha) * smooth_ettr_ev_ + ettr_alpha * raw_ettr_ev;
        }
        const float total_shift_ev = std::clamp(smooth_ettr_ev_ + user_ev, -4.5f, 4.0f);
        target_y *= std::pow(2.0f, total_shift_ev);
        out.exposure_ev_compensation = total_shift_ev;

        float err_ev = std::clamp(std::log2(target_y / std::max(median_y, 1e-5f)), -4.0f, 4.0f);
        const bool user_ev_changed = std::fabs(user_ev - prev_user_ev) > 1e-4f;
        const bool can_hold_deadband =
            ae_initialized_ && ae_converged_ && !was_locked && !user_ev_changed &&
            input.antiflicker_hz == ae_last_antiflicker_hz_ &&
            std::abs(err_ev) < 0.08f &&
            ae_last_exp_ns_ >= min_shutter_ns && ae_last_exp_ns_ <= max_shutter_ns;
        if (can_hold_deadband) {
            out.target_exposure_ns = ae_last_exp_ns_;
            out.target_analog_gain = ae_last_gain_;
            if (ae_precapture_active_) {
                ae_precapture_active_ = false;
                ae_precapture_frames_ = 0;
            }
            out.ae_state = AeState::Converged;
        } else {
            const uint64_t prev_exp_ns = ae_initialized_ ? ae_last_exp_ns_ : 0ULL;
            float step_gain = (!ae_initialized_ || std::abs(err_ev) > 1.5f) ? 0.85f : 0.45f;
            float step_ev = std::clamp(err_ev * step_gain, -3.5f, 3.5f);
            ae_initialized_ = true;
            smooth_ev_ = step_ev;

            float safe_gain =
                std::isfinite(input.current_analog_gain) ? std::max(input.current_analog_gain, 1.0f) : 1.0f;
            double cur_total = static_cast<double>(std::max<uint64_t>(input.current_exposure_ns, 50000ULL)) *
                               static_cast<double>(safe_gain);
            double target_total = cur_total * std::pow(2.0, static_cast<double>(step_ev));
            if (!std::isfinite(target_total)) {
                target_total = cur_total;
            }

            uint64_t desired_exp = static_cast<uint64_t>(
                std::clamp(target_total, static_cast<double>(min_shutter_ns),
                           static_cast<double>(max_shutter_ns)));
            desired_exp = quantizeAntiflicker(desired_exp, input.antiflicker_hz, prev_exp_ns);
            desired_exp = std::clamp(desired_exp, min_shutter_ns, max_shutter_ns);

            float desired_gain = static_cast<float>(target_total / static_cast<double>(desired_exp));
            desired_gain = std::clamp(desired_gain, profile_.min_analog_gain,
                                      profile_.max_analog_gain_binned);

            ae_last_exp_ns_ = desired_exp;
            ae_last_gain_ = desired_gain;
            ae_last_antiflicker_hz_ = input.antiflicker_hz;
            if (ae_converged_) {
                ae_converged_ = std::abs(err_ev) <= 0.16f;
            } else {
                ae_converged_ = std::abs(err_ev) < 0.15f;
            }
            out.target_exposure_ns = desired_exp;
            out.target_analog_gain = desired_gain;
            if (ae_precapture_active_) {
                ++ae_precapture_frames_;
                if (ae_converged_ || ae_precapture_frames_ >= 6U) {
                    ae_precapture_active_ = false;
                    ae_precapture_frames_ = 0;
                    out.ae_state = AeState::Converged;
                } else {
                    out.ae_state = AeState::Precapture;
                }
            } else {
                out.ae_state = ae_converged_ ? AeState::Converged : AeState::Searching;
            }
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
            float dist_planck = distanceToPlanckian(profile_, rg, bg);
            float w = std::exp(-(dist_planck * dist_planck) / (2.0f * 0.15f * 0.15f)) * luma_w;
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
