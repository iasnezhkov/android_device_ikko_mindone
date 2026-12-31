/*
 * SPDX-FileCopyrightText: 2026 The LineageOS Project
 * SPDX-License-Identifier: Apache-2.0
 */

#include "mindone/cam/hal/StaticMetadataBuilder.h"

#include <algorithm>
#include <cmath>

namespace mindone::cam::hal {

StaticCameraCharacteristics StaticMetadataBuilder::build(const SensorProfile& profile,
                                                         const LogicalCameraInfo& logical) {
    StaticCameraCharacteristics c;
    c.camera_id = logical.camera_id;
    c.sensor_id = profile.sensor_id;
    c.hardware_level = 0;
    c.facing_front = logical.facing_front;
    c.sensor_orientation = logical.orientation_deg;

    c.active_array_width = profile.binned_width;
    c.active_array_height = profile.binned_height;
    c.pre_correction_active_array = {0, 0, profile.binned_width, profile.binned_height};
    c.default_pixel_array_width = profile.binned_width;
    c.default_pixel_array_height = profile.binned_height;
    c.max_res_active_array_width = profile.full_width;
    c.max_res_active_array_height = profile.full_height;
    c.max_res_pre_correction_active_array = {0, 0, profile.full_width, profile.full_height};
    c.max_res_pixel_array_width = profile.full_width;
    c.max_res_pixel_array_height = profile.full_height;
    const int32_t bin_x =
        (profile.binned_width > 0U && profile.full_width >= profile.binned_width)
            ? static_cast<int32_t>(profile.full_width / profile.binned_width)
            : 1;
    const int32_t bin_y =
        (profile.binned_height > 0U && profile.full_height >= profile.binned_height)
            ? static_cast<int32_t>(profile.full_height / profile.binned_height)
            : 1;
    c.binning_factor = {std::max(1, bin_x), std::max(1, bin_y)};
    c.color_filter_arrangement = profile.cfa;
    c.focal_length_mm = profile.focal_length_mm;
    c.aperture_f = profile.aperture_f;
    c.physical_width_mm =
        static_cast<float>(profile.full_width) * profile.pixel_pitch_um_full * 1e-3f;
    c.physical_height_mm =
        static_cast<float>(profile.full_height) * profile.pixel_pitch_um_full * 1e-3f;

    for (size_t i = 0; i < 4; ++i) {
        c.black_level_pattern[i] = static_cast<int32_t>(std::lround(profile.black_level[i]));
    }
    c.white_level = static_cast<int32_t>(std::lround(profile.white_level));
    c.iso_min = static_cast<int32_t>(profile.iso_base);
    c.iso_max = static_cast<int32_t>(
        std::lround(static_cast<float>(profile.iso_base) * profile.max_analog_gain_binned));
    c.max_analog_sensitivity = c.iso_max;
    c.exposure_min_ns = 50000LL;
    c.exposure_max_ns = 2000000000LL;
    c.max_frame_duration_ns = c.exposure_max_ns;
    c.max_regions_ae = 1;
    c.max_regions_awb = 0;
    c.max_regions_af = 1;
    c.tonemap_max_curve_points = 64U;
    c.timestamp_source = 1U;
    c.lsc_map_width = profile.default_lsc.grid_w;
    c.lsc_map_height = profile.default_lsc.grid_h;
    c.color_matrix1 = profile.dng_color_matrix1;
    c.color_matrix2 = profile.dng_color_matrix2;
    c.forward_matrix1 = profile.dng_forward_matrix1;
    c.forward_matrix2 = profile.dng_forward_matrix2;
    c.calibration_transform1 = Matrix3x3{};
    c.calibration_transform2 = Matrix3x3{};
    c.color_correction_transform = profile.interpolateCcm(5000.0f);

    c.supports_raw = true;
    c.supports_ultra_high_res =
        profile.quad_bayer && profile.full_width > profile.binned_width;
    c.supports_ultra_hdr = true;
    c.supports_hlg10 = false;
    c.supports_ois = true;
    c.has_flash_unit = true;
    c.min_focus_distance = 10.0f;
    c.hyperfocal_distance = 0.25f;
    c.max_digital_zoom = 8.0f;
    c.available_ois_modes = c.supports_ois ? std::vector<uint8_t>{0, 1} : std::vector<uint8_t>{0};
    c.available_scene_modes = {0, 3, 5, 18};
    c.available_video_stabilization_modes = {0, 1, 2};
    c.available_ae_fps_ranges = {{15, 30}, {30, 30}, {15, 60}, {30, 60}, {60, 60}};
    c.available_stream_use_cases = {
        StreamUseCase::Default,           StreamUseCase::Preview,
        StreamUseCase::StillCapture,      StreamUseCase::VideoRecord,
        StreamUseCase::PreviewVideoStill, StreamUseCase::VideoCall,
    };
    c.available_capabilities = {0, 1, 2, 3, 5, 6, 19};
    if (c.supports_ultra_high_res) {
        c.available_capabilities.push_back(16);
    }

    auto addDefault = [&](StreamFormat fmt, uint32_t w, uint32_t h, uint64_t min_dur,
                          uint64_t stall) {
        c.default_streams.push_back({fmt, w, h, min_dur, stall, false});
    };

    const uint32_t bw = profile.binned_width;
    const uint32_t bh = profile.binned_height;
    auto addIfFits = [&](StreamFormat fmt, uint32_t w, uint32_t h, uint64_t min_dur,
                         uint64_t stall) {
        if (w <= bw && h <= bh &&
            !(w == bw && h == bh &&
              (fmt == StreamFormat::Ycbcr420888 || fmt == StreamFormat::Blob))) {
            addDefault(fmt, w, h, min_dur, stall);
        }
    };
    addIfFits(StreamFormat::ImplementationDefined, 640, 480, 35971223ULL, 0);
    addIfFits(StreamFormat::ImplementationDefined, 1080, 1080, 35971223ULL, 0);
    addIfFits(StreamFormat::ImplementationDefined, 1280, 720, 16666667ULL, 0);
    addIfFits(StreamFormat::ImplementationDefined, 1440, 1080, 35971223ULL, 0);
    addIfFits(StreamFormat::ImplementationDefined, 1920, 1080, 16666667ULL, 0);
    addIfFits(StreamFormat::ImplementationDefined, 2560, 1440, 33333333ULL, 0);
    addIfFits(StreamFormat::ImplementationDefined, 3840, 2160, 33333333ULL, 0);
    addIfFits(StreamFormat::Ycbcr420888, 640, 480, 35971223ULL, 0);
    addIfFits(StreamFormat::Ycbcr420888, 1080, 1080, 35971223ULL, 0);
    addIfFits(StreamFormat::Ycbcr420888, 1280, 720, 16666667ULL, 0);
    addIfFits(StreamFormat::Ycbcr420888, 1440, 1080, 35971223ULL, 0);
    addIfFits(StreamFormat::Ycbcr420888, 1920, 1080, 16666667ULL, 0);
    addIfFits(StreamFormat::Ycbcr420888, 2560, 1440, 33333333ULL, 0);
    addIfFits(StreamFormat::Ycbcr420888, 3840, 2160, 33333333ULL, 0);
    addDefault(StreamFormat::Ycbcr420888, bw, bh, 35971223ULL, 0);
    addIfFits(StreamFormat::Blob, 640, 480, 35971223ULL, 60000000ULL);
    addIfFits(StreamFormat::Blob, 1280, 720, 35971223ULL, 80000000ULL);
    addIfFits(StreamFormat::Blob, 1440, 1080, 35971223ULL, 100000000ULL);
    addIfFits(StreamFormat::Blob, 1920, 1080, 35971223ULL, 120000000ULL);
    addIfFits(StreamFormat::Blob, 2560, 1440, 35971223ULL, 160000000ULL);
    addIfFits(StreamFormat::Blob, 3072, 3072, 35971223ULL, 220000000ULL);
    addIfFits(StreamFormat::Blob, 3840, 2160, 35971223ULL, 220000000ULL);
    addDefault(StreamFormat::Blob, bw, bh, 35971223ULL, 250000000ULL);
    addDefault(StreamFormat::Raw16, bw, bh, 35971223ULL, 0);
    c.jpegr_streams.push_back({StreamFormat::JpegR, bw, bh, 35971223ULL, 290000000ULL, false});

    if (c.supports_ultra_high_res) {
        const uint32_t fw = profile.full_width;
        const uint32_t fh = profile.full_height;
        c.max_res_streams.push_back(
            {StreamFormat::Blob, fw, fh, 100000000ULL, 650000000ULL, true});
        c.max_res_streams.push_back(
            {StreamFormat::Ycbcr420888, fw, fh, 100000000ULL, 400000000ULL, true});
        c.max_res_streams.push_back(
            {StreamFormat::Raw16, fw, fh, 100000000ULL, 0, true});
        c.max_res_jpegr_streams.push_back(
            {StreamFormat::JpegR, fw, fh, 100000000ULL, 750000000ULL, true});
    }

    return c;
}

bool StaticMetadataBuilder::validate(const StaticCameraCharacteristics& chars,
                                     std::string* reason) {
    auto fail = [&](const char* msg) {
        if (reason) *reason = msg;
        return false;
    };
    if (chars.camera_id.empty() || chars.sensor_id.empty()) {
        return fail("camera_id or sensor_id empty");
    }
    if (chars.active_array_width < 640 || chars.active_array_height < 480) {
        return fail("active array dimensions invalid");
    }
    if (chars.active_array_width > chars.default_pixel_array_width ||
        chars.active_array_height > chars.default_pixel_array_height) {
        return fail("active array exceeds default pixel array");
    }
    if (chars.pre_correction_active_array.width < chars.active_array_width ||
        chars.pre_correction_active_array.height < chars.active_array_height ||
        chars.pre_correction_active_array.width > chars.default_pixel_array_width ||
        chars.pre_correction_active_array.height > chars.default_pixel_array_height) {
        return fail("pre_correction_active_array out of pixel_array bounds");
    }
    if (chars.tonemap_max_curve_points < 64U) {
        return fail("tonemap_max_curve_points must be at least 64");
    }
    if (chars.available_capabilities.empty()) {
        return fail("available_capabilities empty");
    }
    if (chars.available_scene_modes.empty() ||
        std::find(chars.available_scene_modes.begin(), chars.available_scene_modes.end(), 0U) ==
            chars.available_scene_modes.end()) {
        return fail("available_scene_modes must include DISABLED");
    }
    for (size_t i = 0; i < chars.available_scene_modes.size(); ++i) {
        const uint8_t sm = chars.available_scene_modes[i];
        if (sm != 0U && sm != 3U && sm != 5U && sm != 18U) {
            return fail("unsupported scene mode value");
        }
        for (size_t j = i + 1U; j < chars.available_scene_modes.size(); ++j) {
            if (sm == chars.available_scene_modes[j]) {
                return fail("duplicate scene mode value");
            }
        }
    }
    if (chars.sensor_orientation != 0 && chars.sensor_orientation != 90 &&
        chars.sensor_orientation != 180 && chars.sensor_orientation != 270) {
        return fail("sensor orientation must be multiple of 90");
    }
    if (chars.white_level <= chars.black_level_pattern[0]) {
        return fail("white_level must exceed black_level");
    }
    if (chars.iso_min <= 0 || chars.iso_max < chars.iso_min) {
        return fail("invalid ISO range");
    }
    if (chars.default_streams.empty()) {
        return fail("no default stream configurations declared");
    }
    for (const auto& s : chars.default_streams) {
        if (s.format == StreamFormat::JpegR) {
            return fail("JPEG_R format must not be declared in SCALER stream configurations");
        }
        if (s.width > chars.active_array_width || s.height > chars.active_array_height) {
            return fail("default stream exceeds active array size");
        }
    }
    if (chars.supports_ultra_hdr && chars.jpegr_streams.empty()) {
        return fail("ultra HDR enabled without jpegr_streams");
    }
    if (chars.supports_ultra_high_res) {
        if (chars.max_res_streams.empty()) {
            return fail("ultra high resolution enabled without max_res_streams");
        }
        if (chars.max_res_active_array_width < chars.active_array_width ||
            chars.max_res_active_array_height < chars.active_array_height ||
            chars.max_res_active_array_width > chars.max_res_pixel_array_width ||
            chars.max_res_active_array_height > chars.max_res_pixel_array_height ||
            chars.binning_factor[0] < 2 || chars.binning_factor[1] < 2) {
            return fail("invalid maximum resolution sensor geometry or binning factor");
        }
        for (const auto& s : chars.max_res_streams) {
            if (s.format == StreamFormat::JpegR) {
                return fail("JPEG_R format must not be declared in max-res SCALER configurations");
            }
            if (s.width > chars.max_res_active_array_width ||
                s.height > chars.max_res_active_array_height) {
                return fail("max-res stream exceeds max-res active array size");
            }
        }
    }
    auto matrixDet = [](const Matrix3x3& m) -> double {
        return static_cast<double>(m.at(0, 0)) *
                   (m.at(1, 1) * m.at(2, 2) - m.at(1, 2) * m.at(2, 1)) -
               static_cast<double>(m.at(0, 1)) *
                   (m.at(1, 0) * m.at(2, 2) - m.at(1, 2) * m.at(2, 0)) +
               static_cast<double>(m.at(0, 2)) *
                   (m.at(1, 0) * m.at(2, 1) - m.at(1, 1) * m.at(2, 0));
    };
    if (std::abs(matrixDet(chars.color_matrix1)) < 1e-4) {
        return fail("color_matrix1 is singular");
    }
    if (std::abs(matrixDet(chars.calibration_transform1)) < 1e-4 ||
        std::abs(matrixDet(chars.calibration_transform2)) < 1e-4) {
        return fail("calibration_transform is singular");
    }
    if (std::abs(matrixDet(chars.color_correction_transform)) < 1e-4) {
        return fail("color_correction_transform is singular");
    }
    return true;
}

}
