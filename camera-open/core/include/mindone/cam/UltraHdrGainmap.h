/*
 * SPDX-FileCopyrightText: 2026 The LineageOS Project
 * SPDX-License-Identifier: Apache-2.0
 */

#pragma once

#include "Types.h"

#include <array>
#include <cstdint>
#include <string>
#include <vector>

namespace mindone::cam {

struct UltraHdrMetadata {
    uint16_t min_version = 0;
    uint16_t writer_version = 0;
    bool is_multichannel = false;
    bool use_base_color_space = true;
    std::array<float, 3> gain_map_min = {0.0f, 0.0f, 0.0f};
    std::array<float, 3> gain_map_max = {2.0f, 2.0f, 2.0f};
    std::array<float, 3> gamma = {1.0f, 1.0f, 1.0f};
    std::array<float, 3> base_offset = {0.015625f, 0.015625f, 0.015625f};
    std::array<float, 3> alternate_offset = {0.015625f, 0.015625f, 0.015625f};
    float base_hdr_headroom = 0.0f;
    float alternate_hdr_headroom = 2.0f;
};

struct UltraHdrGainmapImage {
    uint32_t width = 0;
    uint32_t height = 0;
    uint32_t channels = 1;
    std::vector<uint8_t> pixels;
    UltraHdrMetadata metadata;

    bool valid() const {
        return width > 0 && height > 0 && (channels == 1 || channels == 3) &&
               pixels.size() == static_cast<size_t>(width) * height * channels;
    }
};

Status generateUltraHdrGainmap(const RgbImageF32& hdr_linear, const RgbImageU8& sdr_srgb,
                               uint32_t downsample_factor, UltraHdrGainmapImage* out_gainmap);

Status reconstructHdrFromUltraHdr(const RgbImageU8& sdr_srgb, const UltraHdrGainmapImage& gainmap,
                                  float display_boost_stops, RgbImageF32* out_hdr_linear);

std::string serializeUltraHdrXmp(const UltraHdrMetadata& meta);

std::vector<uint8_t> serializeIso21496Binary(const UltraHdrMetadata& meta);

Status parseIso21496Binary(const std::vector<uint8_t>& payload, UltraHdrMetadata* out_meta);

Status writePgmGainmapFile(const std::string& path, const UltraHdrGainmapImage& gainmap);

}
