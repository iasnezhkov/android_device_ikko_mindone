/*
 * SPDX-FileCopyrightText: 2026 The LineageOS Project
 * SPDX-License-Identifier: Apache-2.0
 */

#pragma once

#include "Types.h"
#include "UltraHdrGainmap.h"

#include <cstdint>
#include <string>
#include <vector>

namespace mindone::cam {

struct ExifMetadata {
    std::string make = "iKKO";
    std::string model = "MindOne";
    std::string software = "MindOne Open Camera";
    std::string date_time = "2026:12:15 12:00:00";
    uint16_t orientation = 1;
    uint32_t iso = 100;
    uint64_t exposure_ns = 10000000ULL;
    float focal_length_mm = 5.59f;
    float aperture_f = 1.88f;
    uint32_t image_width = 0;
    uint32_t image_height = 0;
};

struct JpegEncodeOptions {
    uint32_t quality = 92;
    bool subsample_420 = true;
    bool include_exif = true;
    ExifMetadata exif;
};

struct ParsedJpegInfo {
    bool valid = false;
    uint32_t width = 0;
    uint32_t height = 0;
    uint8_t num_components = 0;
    bool has_dqt = false;
    bool has_sof0 = false;
    bool has_dht = false;
    bool has_sos = false;
    bool has_eoi = false;
    bool has_exif_app1 = false;
    bool has_xmp_app1 = false;
    bool has_mpf_app2 = false;
    bool has_iso21496_app2 = false;
    std::string xmp_xml;
    uint32_t mpf_image_count = 0;
    uint32_t gainmap_jpeg_offset = 0;
    uint32_t gainmap_jpeg_size = 0;
    uint32_t gainmap_width = 0;
    uint32_t gainmap_height = 0;
    bool gainmap_valid = false;
    bool gainmap_has_iso21496 = false;
    UltraHdrMetadata parsed_iso21496;
};

Status encodeBaselineJpeg(const RgbImageU8& img, const JpegEncodeOptions& opts,
                          std::vector<uint8_t>* out_jpeg);

Status encodeGrayscaleJpeg(const uint8_t* gray, uint32_t width, uint32_t height, uint32_t quality,
                           const std::vector<uint8_t>& extra_app_segments,
                           std::vector<uint8_t>* out_jpeg);

Status encodeUltraHdrJpeg(const RgbImageU8& sdr_srgb, const UltraHdrGainmapImage& gainmap,
                          const JpegEncodeOptions& opts, std::vector<uint8_t>* out_jpeg);

Status writeJpegFile(const std::string& path, const std::vector<uint8_t>& jpeg_bytes);

Status inspectJpegContainer(const std::vector<uint8_t>& jpeg, ParsedJpegInfo* out_info);

}
