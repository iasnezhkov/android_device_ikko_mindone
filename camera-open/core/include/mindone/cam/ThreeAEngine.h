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

enum class AfMode : uint8_t {
    Off = 0,
    Auto = 1,
    ContinuousPicture = 2,
    ContinuousVideo = 3,
    Macro = 4,
};

enum class AfState : uint8_t {
    Inactive = 0,
    PassiveScan = 1,
    PassiveFocused = 2,
    ActiveScan = 3,
    FocusedLocked = 4,
    NotFocusedLocked = 5,
    PassiveUnfocused = 6,
};

enum class AeState : uint8_t {
    Inactive = 0,
    Searching = 1,
    Converged = 2,
    Locked = 3,
    FlashRequired = 4,
    Precapture = 5,
};

enum class AwbState : uint8_t {
    Inactive = 0,
    Searching = 1,
    Converged = 2,
    Locked = 3,
};

enum class OisRequestMode : uint8_t {
    Off = 0,
    Center = 1,
    StabilizeStill = 2,
    StabilizeVideo = 3,
};

struct PdafRoiSamples {
    uint32_t width = 0;
    uint32_t height = 0;
    std::vector<float> left;
    std::vector<float> right;
    float dcc_coeff = 18.0f;

    bool valid() const {
        return width >= 16 && height >= 4 &&
               left.size() == static_cast<size_t>(width) * height &&
               right.size() == static_cast<size_t>(width) * height;
    }
};

struct PdafResult {
    bool valid = false;
    float phase_shift_px = 0.0f;
    float confidence = 0.0f;
    float delta_vcm_code = 0.0f;
};

struct StatsGrid {
    uint32_t cols = 0;
    uint32_t rows = 0;
    std::vector<Vec3f> linear_rgb;
    std::vector<float> sharpness;
    float highlight_clipped_fraction = 0.0f;

    bool valid() const {
        return cols > 0 && rows > 0 &&
               linear_rgb.size() == static_cast<size_t>(cols) * rows;
    }
};

StatsGrid extractStatsGridFromRaw(const RawImage& raw, uint32_t cols = 32U, uint32_t rows = 24U,
                                  const LscTable* lsc = nullptr, bool compute_sharpness = true);

struct ThreeAInput {
    uint64_t frame_number = 0;
    uint64_t sof_boottime_ns = 0;
    AfMode af_mode = AfMode::ContinuousPicture;
    bool af_trigger_start = false;
    bool af_trigger_cancel = false;
    bool has_af_roi = false;
    std::array<float, 4> af_roi_norm = {0.30f, 0.30f, 0.70f, 0.70f};
    bool has_ae_roi = false;
    std::array<float, 4> ae_roi_norm = {0.25f, 0.25f, 0.75f, 0.75f};
    uint8_t vcm_pipeline_lag_frames = 0;
    uint8_t ae_pipeline_lag_frames = 0;
    uint8_t ae_mode = 1;
    bool ae_lock = false;
    bool ae_precapture_start = false;
    bool ae_precapture_cancel = false;
    float user_ev_compensation = 0.0f;
    bool awb_lock = false;
    bool flipped_front = false;
    bool video_mode = false;
    bool night_scene = false;
    uint32_t antiflicker_hz = 50;
    bool antiflicker_auto = false;
    uint32_t detected_flicker_hz = 0;
    uint64_t line_time_ns = 0ULL;
    uint64_t max_shutter_ns = 0ULL;
    uint16_t current_vcm_code = 240;
    uint64_t current_exposure_ns = 10000000ULL;
    float current_analog_gain = 1.0f;
    Vec3f accel_mps2 = {0.0f, 9.81f, 0.0f};
    Vec3f gyro_rps = {0.0f, 0.0f, 0.0f};
    StatsGrid stats;
    PdafRoiSamples pdaf;
    bool has_pdaf_result = false;
    PdafResult pdaf_result;
};

struct ThreeAOutput {
    AfState af_state = AfState::Inactive;
    AeState ae_state = AeState::Inactive;
    AwbState awb_state = AwbState::Inactive;
    uint16_t target_vcm_code = 240;
    uint16_t uncompensated_vcm_code = 240;
    float pdaf_phase_px = 0.0f;
    float pdaf_confidence = 0.0f;
    OisRequestMode ois_mode = OisRequestMode::StabilizeStill;
    uint64_t target_exposure_ns = 10000000ULL;
    float target_analog_gain = 1.0f;
    float exposure_ev_compensation = 0.0f;
    std::array<float, 3> wb_gains = {1.96f, 1.0f, 1.56f};
    float estimated_cct = 5200.0f;
    uint32_t active_antiflicker_hz = 50;
};

struct WarmThreeASeed {
    bool valid = false;
    uint64_t exposure_ns = 10000000ULL;
    float analog_gain = 1.0f;
    std::array<float, 3> wb_gains = {1.96f, 1.0f, 1.56f};
    float estimated_cct = 5200.0f;
    uint32_t active_antiflicker_hz = 50;
};

class IThreeAEngine {
  public:
    virtual ~IThreeAEngine() = default;
    virtual void reset(const SensorProfile& profile) = 0;
    virtual ThreeAOutput process(const ThreeAInput& input) = 0;
};

class OpenThreeAEngine : public IThreeAEngine {
  public:
    explicit OpenThreeAEngine(const SensorProfile& profile);

    void reset(const SensorProfile& profile) override;
    void seedWarmState(const WarmThreeASeed& seed);
    ThreeAOutput process(const ThreeAInput& input) override;
    bool isAfScanning() const {
        return af_state_ == AfState::ActiveScan || af_state_ == AfState::PassiveScan;
    }
    bool isPdafFallbackActive() const { return pdaf_fallback_cdaf_; }

    static PdafResult solvePdafPhase(const PdafRoiSamples& samples, int32_t max_lag = 12);
    static uint32_t detectFlickerHzFromRaw(const RawImage& raw, uint64_t readout_time_ns,
                                           uint64_t exposure_ns, float* out_confidence = nullptr);

  private:
    SensorProfile profile_;
    AfState af_state_ = AfState::Inactive;
    uint16_t horiz_vcm_code_ = 240;
    int32_t cdaf_dir_ = 1;
    int32_t cdaf_step_ = 32;
    float cdaf_best_sharpness_ = -1.0f;
    uint16_t cdaf_best_code_ = 240;
    bool cdaf_coarse_sweep_ = false;
    bool cdaf_local_search_ = false;
    uint16_t cdaf_local_anchor_ = 240;
    uint8_t cdaf_fine_stage_ = 0;
    uint16_t cdaf_fine_center_code_ = 240;
    float cdaf_fine_center_sharp_ = 0.0f;
    uint16_t cdaf_fine_minus_code_ = 240;
    float cdaf_fine_minus_sharp_ = 0.0f;
    uint16_t cdaf_fine_plus_code_ = 240;
    float cdaf_fine_plus_sharp_ = 0.0f;
    int32_t cdaf_fine_step_ = 16;
    bool cdaf_fine_recentered_ = false;
    bool cdaf_tap_local_probe_ = false;
    uint32_t cdaf_decline_steps_ = 0;
    float cdaf_start_sharpness_ = -1.0f;
    float cdaf_prev_sharpness_ = -1.0f;
    uint32_t cdaf_defocus_frames_ = 0;
    float cdaf_locked_sharpness_ = 0.0f;
    float cdaf_locked_luma_ = 0.0f;
    double cdaf_locked_ev_total_ = 0.0;
    uint8_t vcm_settle_skip_ = 0;
    uint8_t ae_settle_skip_ = 0;
    uint32_t af_stable_frames_ = 0;
    uint32_t pdaf_moves_ = 0;
    uint32_t pdaf_diverge_count_ = 0;
    uint32_t pdaf_rail_hits_ = 0;
    float pdaf_prev_abs_phase_ = 1e9f;
    float pdaf_prev_phase_px_ = 0.0f;
    uint16_t pdaf_prev_vcm_code_ = 240;
    bool pdaf_has_prev_obs_ = false;
    float pdaf_zero_offset_px_ = 0.0f;
    bool pdaf_verify_cdaf_ = false;
    bool pdaf_fallback_cdaf_ = false;
    uint32_t pdaf_recovery_frames_ = 0;
    float pdaf_recovery_prev_phase_ = 1e9f;
    uint16_t pdaf_recovery_prev_vcm_ = 0;
    bool pdaf_recovery_has_prev_ = false;
    float smooth_log_rg_ = 0.67f;
    float smooth_log_bg_ = 0.44f;
    bool awb_initialized_ = false;
    uint64_t last_sof_ns_ = 0;
    float smooth_ev_ = 0.0f;
    float smooth_ettr_ev_ = 0.0f;
    bool ettr_initialized_ = false;
    float smooth_gyro_omega_ = 0.0f;
    bool gyro_initialized_ = false;
    Vec3f smooth_grav_unit_ = {0.0f, 0.0f, 0.0f};
    bool grav_initialized_ = false;
    uint16_t last_grav_comp_vcm_code_ = 240;
    uint16_t last_grav_comp_horiz_code_ = 240;
    bool last_grav_comp_valid_ = false;
    bool ae_initialized_ = false;
    bool ae_warm_seeded_ = false;
    bool ae_converged_ = false;
    bool ae_precapture_active_ = false;
    uint32_t ae_precapture_frames_ = 0;
    uint32_t ae_last_antiflicker_hz_ = 50;
    uint32_t auto_flicker_hz_ = 50;
    uint32_t auto_flicker_cand_hz_ = 0;
    uint32_t auto_flicker_cand_frames_ = 0;
    uint32_t ae_dark_frames_ = 0;
    bool ae_extended_shutter_ = false;
    uint64_t ae_last_exp_ns_ = 10000000ULL;
    float ae_last_gain_ = 1.0f;
    uint32_t ae_last_hw_shutter_lines_ = 0;
    uint32_t ae_last_hw_gain_64_ = 0;
    float last_user_ev_ = 0.0f;
    bool ae_was_locked_ = false;
    double ae_locked_base_total_ = 0.0;
    float ae_locked_last_user_ev_ = 0.0f;
    uint64_t ae_locked_exp_ns_ = 10000000ULL;
    float ae_locked_gain_ = 1.0f;
    std::vector<float> ae_y_scratch_;
    std::vector<float> ae_roi_y_scratch_;
};

}
