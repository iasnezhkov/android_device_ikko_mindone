/*
 * SPDX-FileCopyrightText: 2026 The LineageOS Project
 * SPDX-License-Identifier: Apache-2.0
 */

#pragma once

#include "Types.h"

#include <atomic>
#include <vector>

namespace mindone::cam {

struct PortraitBokehConfig {
    float min_fg_ratio = 0.04f;
    float max_fg_ratio = 0.92f;
    float edge_lo = 0.25f;
    float edge_hi = 0.75f;
    float blur_radius_fraction = 0.014f;
};

bool applyPortraitBokeh(RgbImageU8* srgb, const std::vector<float>& mask_256,
                        float strength = 1.0f, const PortraitBokehConfig* cfg = nullptr,
                        const std::atomic<bool>* abort_flag = nullptr);

}
