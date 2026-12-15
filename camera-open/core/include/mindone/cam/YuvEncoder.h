/*
 * SPDX-FileCopyrightText: 2026 The LineageOS Project
 * SPDX-License-Identifier: Apache-2.0
 */

#pragma once

#include "Types.h"

#include <cstdint>
#include <vector>

namespace mindone::cam {

enum class YuvColorStandard : uint8_t {
    Bt601 = 0,
    Bt709 = 1,
};

enum class YuvRange : uint8_t {
    Limited = 0,
    Full = 1,
};

struct Nv12Image {
    uint32_t width = 0;
    uint32_t height = 0;
    uint32_t y_stride = 0;
    uint32_t uv_stride = 0;
    YuvColorStandard standard = YuvColorStandard::Bt709;
    YuvRange range = YuvRange::Full;
    std::vector<uint8_t> y_plane;
    std::vector<uint8_t> uv_plane;

    bool valid() const {
        if (width < 2U || height < 2U || (width & 1U) != 0U || (height & 1U) != 0U) {
            return false;
        }
        if (y_stride < width || uv_stride < width) {
            return false;
        }
        return y_plane.size() == static_cast<size_t>(y_stride) * height &&
               uv_plane.size() == static_cast<size_t>(uv_stride) * (height / 2U);
    }

    std::vector<uint8_t> contiguousBytes() const;
};

Status encodeRgbToNv12(const RgbImageU8& rgb, YuvColorStandard standard, YuvRange range,
                       Nv12Image* out_nv12, bool force_scalar = false);

Status decodeNv12ToRgb(const Nv12Image& nv12, RgbImageU8* out_rgb);

double computeRgbPsnrDb(const RgbImageU8& a, const RgbImageU8& b);

}
