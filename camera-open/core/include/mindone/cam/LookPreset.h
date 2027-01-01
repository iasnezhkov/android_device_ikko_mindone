/*
 * SPDX-FileCopyrightText: 2026 The LineageOS Project
 * SPDX-License-Identifier: Apache-2.0
 */

#pragma once

#include "IspPipeline.h"
#include "Types.h"

#include <array>
#include <cstdint>
#include <string>

namespace mindone::cam {

struct LookPreset {
    std::string name = "natural";
    std::string lut_file;
    float saturation = 1.10f;
    float shadow_lift = 0.42f;
    float highlight_rolloff = 0.88f;
    float local_contrast_fine = 0.14f;
    float local_contrast_mid = 0.10f;
    float rl_strength = 0.30f;
    float warmth_shift_k = 0.0f;
    bool monochrome = false;
    std::array<float, 3> mono_filter_rgb = {0.299f, 0.587f, 0.114f};
    Lut3D lut;
};

Status createBuiltinLookPreset(const std::string& name, LookPreset* out_preset,
                               uint32_t lut_dim = 17);

Status loadLookPresetJsonFile(const std::string& json_path, LookPreset* out_preset);

Status saveCubeLutFile(const std::string& path, const std::string& title, const Lut3D& lut);

void applyWarmthShiftToConfig(const LookPreset& look, const SensorProfile& profile,
                              LinearIspConfig* cfg);

void applyLookPresetToConfig(const LookPreset& look, const SensorProfile& profile,
                             LinearIspConfig* cfg);

}
