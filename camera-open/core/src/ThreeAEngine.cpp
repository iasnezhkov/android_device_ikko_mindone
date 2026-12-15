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
    float mag = std::sqrt(accel.x * accel.x + accel.y * accel.y + accel.z * accel.z);
    if (mag < 1e-3f) {
        return {0.0f, 1.0f, 0.0f};
    }
    return {accel.x / mag, accel.y / mag, accel.z / mag};
}

float gyroNorm(const Vec3f& g) {
    return std::sqrt(g.x * g.x + g.y * g.y + g.z * g.z);
}

uint64_t quantizeAntiflicker(uint64_t exp_ns, uint32_t hz) {
    if (hz != 50 && hz != 60) {
        return exp_ns;
    }
    uint64_t half_period_ns = hz == 50 ? 10000000ULL : 8333333ULL;
    if (exp_ns < half_period_ns) {
        return exp_ns;
    }
    uint64_t n = std::max<uint64_t>(1ULL, (exp_ns + half_period_ns / 2ULL) / half_period_ns);
    return n * half_period_ns;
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
                if (d < best_dist) {
                    best_dist = d;
                    float inv_cct = (1.0f / a.cct) * (1.0f - t) + (1.0f / b.cct) * t;
                    best_cct = 1.0f / std::max(inv_cct, 1e-6f);
                }
            }
        }
    }
    return std::clamp(best_cct, 2300.0f, 9000.0f);
}

}

OpenThreeAEngine::OpenThreeAEngine(const SensorProfile& profile) {
    reset(profile);
}

void OpenThreeAEngine::reset(const SensorProfile& profile) {
    profile_ = profile;
    af_state_ = AfState::Inactive;
    horiz_vcm_code_ = profile_.vcm_gravity.infinity_code_horiz;
    cdaf_dir_ = 1;
    cdaf_step_ = 24;
    cdaf_best_sharpness_ = -1.0f;
    cdaf_best_code_ = horiz_vcm_code_;
    af_stable_frames_ = 0;
    smooth_log_rg_ = std::log(1.96f);
    smooth_log_bg_ = std::log(1.56f);
    awb_initialized_ = false;
    smooth_ev_ = 0.0f;
    ae_initialized_ = false;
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

    if (input.af_mode == AfMode::Off) {
        af_state_ = AfState::Inactive;
        horiz_vcm_code_ = input.current_vcm_code;
        out.ois_mode = OisRequestMode::StabilizeStill;
    } else {
        if (input.af_trigger_start) {
            af_state_ = AfState::ActiveScan;
            cdaf_step_ = 24;
            cdaf_best_sharpness_ = -1.0f;
            af_stable_frames_ = 0;
        } else if (af_state_ == AfState::Inactive) {
            af_state_ = AfState::PassiveScan;
        }

        PdafResult pdaf = solvePdafPhase(input.pdaf);
        out.pdaf_phase_px = pdaf.phase_shift_px;
        out.pdaf_confidence = pdaf.confidence;

        bool video_mode = (input.af_mode == AfMode::ContinuousVideo);
        float max_step = video_mode ? 12.0f : 180.0f;

        if (pdaf.valid && pdaf.confidence >= 0.35f) {
            float deadband = video_mode ? 0.35f : 0.20f;
            if (std::abs(pdaf.phase_shift_px) <= deadband) {
                af_stable_frames_++;
                if (af_state_ == AfState::ActiveScan) {
                    af_state_ = AfState::FocusedLocked;
                } else if (af_stable_frames_ >= 2) {
                    af_state_ = AfState::PassiveFocused;
                }
                out.ois_mode = video_mode ? OisRequestMode::StabilizeVideo
                                          : OisRequestMode::StabilizeStill;
            } else {
                af_stable_frames_ = 0;
                float step = std::clamp(pdaf.delta_vcm_code * 0.85f, -max_step, max_step);
                int32_t next_code = static_cast<int32_t>(std::lround(
                    static_cast<float>(horiz_vcm_code_) + step));
                horiz_vcm_code_ = static_cast<uint16_t>(std::clamp(
                    next_code, static_cast<int32_t>(profile_.vcm_gravity.min_code),
                    static_cast<int32_t>(profile_.vcm_gravity.max_code)));
                if (af_state_ != AfState::ActiveScan) {
                    af_state_ = AfState::PassiveScan;
                }
                out.ois_mode = OisRequestMode::Center;
            }
        } else if (!input.stats.sharpness.empty()) {
            double sharp_sum = 0.0;
            for (float s : input.stats.sharpness) {
                sharp_sum += s;
            }
            float cur_sharp = static_cast<float>(sharp_sum / static_cast<double>(input.stats.sharpness.size()));
            if (cur_sharp > cdaf_best_sharpness_) {
                cdaf_best_sharpness_ = cur_sharp;
                cdaf_best_code_ = horiz_vcm_code_;
            } else {
                cdaf_dir_ = -cdaf_dir_;
                cdaf_step_ = std::max(4, cdaf_step_ / 2);
            }
            if (cdaf_step_ <= 4) {
                horiz_vcm_code_ = cdaf_best_code_;
                af_state_ = (af_state_ == AfState::ActiveScan) ? AfState::FocusedLocked
                                                               : AfState::PassiveFocused;
                out.ois_mode = video_mode ? OisRequestMode::StabilizeVideo
                                          : OisRequestMode::StabilizeStill;
            } else {
                int32_t next_code = static_cast<int32_t>(horiz_vcm_code_) + cdaf_dir_ * cdaf_step_;
                horiz_vcm_code_ = static_cast<uint16_t>(std::clamp(
                    next_code, static_cast<int32_t>(profile_.vcm_gravity.min_code),
                    static_cast<int32_t>(profile_.vcm_gravity.max_code)));
                out.ois_mode = OisRequestMode::Center;
            }
        } else {
            out.ois_mode = video_mode ? OisRequestMode::StabilizeVideo
                                      : OisRequestMode::StabilizeStill;
        }
    }

    out.af_state = af_state_;
    out.uncompensated_vcm_code = horiz_vcm_code_;
    out.target_vcm_code =
        (input.af_mode == AfMode::Off)
            ? horiz_vcm_code_
            : profile_.vcm_gravity.compensateCode(horiz_vcm_code_, grav_unit, input.flipped_front);

    if (input.ae_lock) {
        out.ae_state = AeState::Locked;
        out.target_exposure_ns = input.current_exposure_ns;
        out.target_analog_gain = input.current_analog_gain;
    } else if (input.stats.valid()) {
        std::vector<float> y_vals;
        y_vals.reserve(input.stats.linear_rgb.size());
        for (const auto& c : input.stats.linear_rgb) {
            float raw_y = 0.2126f * c.x + 0.7152f * c.y + 0.0722f * c.z;
            y_vals.push_back(std::isfinite(raw_y) ? std::max(1e-5f, raw_y) : 1e-5f);
        }
        std::sort(y_vals.begin(), y_vals.end());
        float median_y = y_vals[y_vals.size() / 2];

        float target_y = 0.18f;
        float ettr_shift_ev = 0.0f;
        if (input.stats.highlight_clipped_fraction > 0.012f) {
            float excess = (input.stats.highlight_clipped_fraction - 0.012f) / 0.06f;
            ettr_shift_ev = -std::clamp(0.5f + excess * 1.3f, 0.5f, 1.8f);
            target_y *= std::pow(2.0f, ettr_shift_ev);
        }
        out.exposure_ev_compensation = ettr_shift_ev;

        float err_ev = std::clamp(std::log2(target_y / std::max(median_y, 1e-5f)), -3.0f, 3.0f);
        if (!ae_initialized_) {
            smooth_ev_ = err_ev;
            ae_initialized_ = true;
        } else {
            smooth_ev_ = 0.65f * smooth_ev_ + 0.35f * err_ev;
        }

        double cur_total = static_cast<double>(std::max<uint64_t>(input.current_exposure_ns, 50000ULL)) *
                           static_cast<double>(std::max(input.current_analog_gain, 1.0f));
        double target_total = cur_total * std::pow(2.0, static_cast<double>(smooth_ev_));

        uint64_t max_shutter_ns = 33333333ULL;
        if (omega > 0.35f) {
            max_shutter_ns = 4000000ULL;
        } else if (omega > 0.15f) {
            max_shutter_ns = 8333333ULL;
        } else if (out.ois_mode == OisRequestMode::StabilizeStill) {
            max_shutter_ns = 50000000ULL;
        }

        uint64_t min_shutter_ns = 50000ULL;
        uint64_t desired_exp = static_cast<uint64_t>(
            std::clamp(target_total, static_cast<double>(min_shutter_ns),
                       static_cast<double>(max_shutter_ns)));
        desired_exp = quantizeAntiflicker(desired_exp, input.antiflicker_hz);
        desired_exp = std::clamp(desired_exp, min_shutter_ns, max_shutter_ns);

        float desired_gain = static_cast<float>(target_total / static_cast<double>(desired_exp));
        desired_gain = std::clamp(desired_gain, profile_.min_analog_gain,
                                  profile_.max_analog_gain_binned);

        out.target_exposure_ns = desired_exp;
        out.target_analog_gain = desired_gain;
        out.ae_state = std::abs(err_ev) < 0.15f ? AeState::Converged : AeState::Searching;
    } else {
        out.ae_state = AeState::Searching;
        out.target_exposure_ns = input.current_exposure_ns;
        out.target_analog_gain = input.current_analog_gain;
    }

    if (input.awb_lock) {
        out.awb_state = AwbState::Locked;
        out.wb_gains = {std::exp(smooth_log_rg_), 1.0f, std::exp(smooth_log_bg_)};
        out.estimated_cct = estimateCctFromWb(profile_, 1.0f / out.wb_gains[0], 1.0f / out.wb_gains[2]);
    } else if (input.stats.valid()) {
        double sum_rg = 0.0;
        double sum_bg = 0.0;
        double w_sum = 0.0;
        for (const auto& c : input.stats.linear_rgb) {
            float mx = std::max({c.x, c.y, c.z});
            float mn = std::min({c.x, c.y, c.z});
            if (mx > 0.92f || mn < 0.02f || c.y < 0.02f) {
                continue;
            }
            float rg = c.x / c.y;
            float bg = c.z / c.y;
            if (rg < 0.25f || rg > 1.25f || bg < 0.25f || bg > 1.25f) {
                continue;
            }
            float dist_planck = 1.0f;
            for (const auto& ill : profile_.illuminants) {
                dist_planck = std::min(dist_planck, std::hypot(rg - ill.wb_rg, bg - ill.wb_bg));
            }
            float w = std::exp(-(dist_planck * dist_planck) / (2.0f * 0.12f * 0.12f));
            sum_rg += static_cast<double>(rg) * w;
            sum_bg += static_cast<double>(bg) * w;
            w_sum += w;
        }
        if (w_sum > 1e-4) {
            float avg_rg = static_cast<float>(sum_rg / w_sum);
            float avg_bg = static_cast<float>(sum_bg / w_sum);
            float log_gain_r = std::log(std::clamp(1.0f / std::max(avg_rg, 0.2f), 0.9f, 3.8f));
            float log_gain_b = std::log(std::clamp(1.0f / std::max(avg_bg, 0.2f), 0.9f, 3.8f));
            if (!awb_initialized_) {
                smooth_log_rg_ = log_gain_r;
                smooth_log_bg_ = log_gain_b;
                awb_initialized_ = true;
            } else {
                smooth_log_rg_ = 0.80f * smooth_log_rg_ + 0.20f * log_gain_r;
                smooth_log_bg_ = 0.80f * smooth_log_bg_ + 0.20f * log_gain_b;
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
