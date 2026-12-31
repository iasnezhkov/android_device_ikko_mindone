/*
 * SPDX-FileCopyrightText: 2026 The LineageOS Project
 * SPDX-License-Identifier: Apache-2.0
 */

#include "mindone/cam/Imx766Profile.h"
#include "mindone/cam/IspPipeline.h"
#include "mindone/cam/JpegEncoder.h"
#include "mindone/cam/RawUnpacker.h"
#include "mindone/cam/SensorProfile.h"
#include "mindone/cam/ThreeAEngine.h"
#include "mindone/cam/TileWorkerPool.h"
#include "mindone/cam/UltraHdrGainmap.h"
#include "mindone/cam/VideoEisPipeline.h"
#include "mindone/cam/YuvEncoder.h"
#include "mindone/cam/gpu/VulkanIspPipeline.h"
#include "mindone/cam/hal/CameraProviderAidl.h"
#include "mindone/cam/hal/CameraSessionCore.h"
#include "mindone/cam/hal/HallFlipMonitor.h"
#include "mindone/cam/hal/MtkIsp6sLegacyBackend.h"
#include "mindone/cam/hal/OisController.h"
#include "mindone/cam/hal/StaticMetadataBuilder.h"
#include "mindone/cam/hal/V4l2CaptureBackend.h"

#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <memory>
#include <mutex>
#include <set>
#include <string>
#include <thread>
#include <vector>

namespace {

using namespace mindone::cam;
using namespace mindone::cam::hal;

int g_checks_passed = 0;

void failCheck(const char* name, const char* expr, int line) {
    std::cerr << "CTS/ITS CHECK FAILED [" << name << "] at line " << line << ": " << expr << "\n";
    std::abort();
}

#define CTS_REQUIRE(name, expr)                        \
    do {                                               \
        if (!(expr)) {                                 \
            failCheck((name), #expr, __LINE__);        \
        }                                              \
    } while (0)

#define CTS_PASS(name)                                 \
    do {                                               \
        ++g_checks_passed;                             \
    } while (0)

struct TempDirGuard {
    std::filesystem::path dir;
    explicit TempDirGuard(const std::string& tag) {
        std::error_code ec;
        auto base = std::filesystem::temp_directory_path(ec);
        if (ec || base.empty()) {
            base = std::filesystem::current_path(ec);
        }
        dir = base / ("mindone_cts_" + tag + "_" + std::to_string(static_cast<long>(::getpid())));
        std::filesystem::remove_all(dir, ec);
        std::filesystem::create_directories(dir, ec);
    }
    ~TempDirGuard() {
        std::error_code ec;
        std::filesystem::remove_all(dir, ec);
    }
};

void writeTextFile(const std::filesystem::path& p, const std::string& content) {
    std::ofstream f(p, std::ios::binary | std::ios::trunc);
    f << content;
    f.flush();
}

double matrixDet3(const Matrix3x3& m) {
    return static_cast<double>(m.at(0, 0)) *
               (m.at(1, 1) * m.at(2, 2) - m.at(1, 2) * m.at(2, 1)) -
           static_cast<double>(m.at(0, 1)) *
               (m.at(1, 0) * m.at(2, 2) - m.at(1, 2) * m.at(2, 0)) +
           static_cast<double>(m.at(0, 2)) *
               (m.at(1, 0) * m.at(2, 1) - m.at(1, 1) * m.at(2, 0));
}

bool matrixFinite(const Matrix3x3& m) {
    for (float v : m.m) {
        if (!std::isfinite(v)) return false;
    }
    return true;
}

RawImage makeUniformBayer(uint32_t w, uint32_t h, const SensorProfile& profile, float linear_val) {
    RawImage raw;
    raw.width = w;
    raw.height = h;
    raw.bit_depth = profile.bit_depth;
    raw.cfa = profile.cfa;
    raw.is_quad_bayer = false;
    raw.black_level = profile.black_level;
    raw.white_level = profile.white_level;
    raw.pixels.resize(static_cast<size_t>(w) * h);
    for (uint32_t y = 0; y < h; ++y) {
        for (uint32_t x = 0; x < w; ++x) {
            uint8_t ch = cfaChannelAt(raw.cfa, x, y);
            float bl = raw.black_level[ch];
            float code = bl + linear_val * (raw.white_level - bl);
            raw.pixels[static_cast<size_t>(y) * w + x] =
                static_cast<uint16_t>(std::clamp(std::lround(code), 0L, 1023L));
        }
    }
    return raw;
}

RawImage makeTexturedBayer(uint32_t w, uint32_t h, const SensorProfile& profile) {
    RawImage raw;
    raw.width = w;
    raw.height = h;
    raw.bit_depth = profile.bit_depth;
    raw.cfa = profile.cfa;
    raw.is_quad_bayer = false;
    raw.black_level = profile.black_level;
    raw.white_level = profile.white_level;
    raw.pixels.resize(static_cast<size_t>(w) * h);
    for (uint32_t y = 0; y < h; ++y) {
        float fy = static_cast<float>(y) / static_cast<float>(std::max(h, 1U));
        for (uint32_t x = 0; x < w; ++x) {
            float fx = static_cast<float>(x) / static_cast<float>(std::max(w, 1U));
            float wave = 0.08f * std::sin(fx * 28.0f) * std::cos(fy * 22.0f);
            float patch = ((x / 24U + y / 24U) % 2U == 0U) ? 0.14f : 0.34f;
            float r = std::clamp(0.18f + 0.55f * fx + wave + patch * 0.4f, 0.01f, 0.96f);
            float g = std::clamp(0.16f + 0.45f * fy - wave + patch * 0.5f, 0.01f, 0.96f);
            float b = std::clamp(0.12f + 0.50f * (1.0f - fx) + wave * 0.5f + patch * 0.3f,
                                 0.01f, 0.96f);
            uint8_t ch = cfaChannelAt(raw.cfa, x, y);
            float val = (ch == 0) ? r : (ch == 3 ? b : g);
            float bl = raw.black_level[ch];
            float code = bl + val * (raw.white_level - bl);
            raw.pixels[static_cast<size_t>(y) * w + x] =
                static_cast<uint16_t>(std::clamp(std::lround(code), 0L, 1023L));
        }
    }
    return raw;
}

RgbImageU8 makeColorChartRgb(uint32_t w, uint32_t h) {
    RgbImageU8 img;
    img.width = w;
    img.height = h;
    img.rgb.resize(static_cast<size_t>(w) * h * 3U);
    for (uint32_t y = 0; y < h; ++y) {
        float fy = static_cast<float>(y) / static_cast<float>(std::max(h - 1U, 1U));
        for (uint32_t x = 0; x < w; ++x) {
            float fx = static_cast<float>(x) / static_cast<float>(std::max(w - 1U, 1U));
            float r = 24.0f + 205.0f * (0.55f * fx + 0.45f * (0.5f + 0.5f * std::sin(fx * 9.0f)));
            float g = 24.0f + 205.0f * (0.55f * fy + 0.45f * (0.5f + 0.5f * std::cos(fy * 7.0f)));
            float b = 24.0f + 205.0f * (0.55f * (1.0f - fx * 0.7f) +
                                        0.45f * (0.5f + 0.5f * std::sin((fx + fy) * 5.0f)));
            size_t o = (static_cast<size_t>(y) * w + x) * 3U;
            img.rgb[o + 0U] = static_cast<uint8_t>(std::clamp(std::lround(r), 0L, 255L));
            img.rgb[o + 1U] = static_cast<uint8_t>(std::clamp(std::lround(g), 0L, 255L));
            img.rgb[o + 2U] = static_cast<uint8_t>(std::clamp(std::lround(b), 0L, 255L));
        }
    }
    return img;
}

void srgbToLab(uint8_t r8, uint8_t g8, uint8_t b8, double* L, double* a, double* b) {
    auto invSrgb = [](double c) {
        return c <= 0.04045 ? c / 12.92 : std::pow((c + 0.055) / 1.055, 2.4);
    };
    double rl = invSrgb(r8 / 255.0);
    double gl = invSrgb(g8 / 255.0);
    double bl = invSrgb(b8 / 255.0);
    double x = (0.4124564 * rl + 0.3575761 * gl + 0.1804375 * bl) / 0.95047;
    double y = (0.2126729 * rl + 0.7151522 * gl + 0.0721750 * bl) / 1.00000;
    double z = (0.0193339 * rl + 0.1191920 * gl + 0.9503041 * bl) / 1.08883;
    auto f = [](double t) {
        return t > 0.008856 ? std::cbrt(t) : (7.787 * t + 16.0 / 116.0);
    };
    double fx = f(x);
    double fy = f(y);
    double fz = f(z);
    *L = 116.0 * fy - 16.0;
    *a = 500.0 * (fx - fy);
    *b = 200.0 * (fy - fz);
}

class SyncClockV4l2Transport : public IV4l2Transport {
  public:
    Status openDevices(const V4l2DevicePaths&) override { return Status::Ok(); }
    Status negotiateFormat(const SensorMode& mode, V4l2NegotiatedFormat* out_fmt) override {
        *out_fmt = V4l2CaptureBackend::computeFormatForMode(mode);
        return Status::Ok();
    }
    Status setStreaming(bool) override { return Status::Ok(); }
    Status pullFrame(const SensorProfile& profile, const SensorMode& mode, uint64_t seq,
                     CapturedFrame* out_frame) override {
        out_frame->sequence = seq;
        out_frame->sof_boottime_ns = 5000000000ULL + seq * 33333333ULL;
        out_frame->mode_id = mode.id;
        out_frame->vcm_code = 250;
        out_frame->exposure_ns = 12500000ULL;
        out_frame->analog_gain = 2.0f;
        out_frame->raw = makeTexturedBayer(160, 120, profile);
        return Status::Ok();
    }
    void closeDevices() override {}
};

void runGroupAStaticMetadata() {
    auto reg = SensorRegistry::createDefault();
    CameraProviderCore provider(reg);
    StaticCameraCharacteristics c0;
    StaticCameraCharacteristics c1;
    CTS_REQUIRE("CTS_A01_ACTIVE_ARRAY_SIZE", provider.getCharacteristics("0", &c0).ok());
    CTS_REQUIRE("CTS_A01_ACTIVE_ARRAY_SIZE", provider.getCharacteristics("1", &c1).ok());
    CTS_REQUIRE("CTS_A01_ACTIVE_ARRAY_SIZE",
                c0.active_array_width == 4096 && c0.active_array_height == 3072 &&
                    c0.default_pixel_array_width == 4096 && c0.default_pixel_array_height == 3072 &&
                    c0.active_array_width <= c0.default_pixel_array_width &&
                    c0.active_array_height <= c0.default_pixel_array_height &&
                    c0.max_res_active_array_width == 8192 &&
                    c0.max_res_active_array_height == 6144 &&
                    c0.max_res_pixel_array_width == 8192 &&
                    c0.max_res_pixel_array_height == 6144 &&
                    c0.binning_factor[0] == 2 && c0.binning_factor[1] == 2 &&
                    c1.active_array_width == 4096 && c1.active_array_height == 3072);
    CTS_PASS("CTS_A01_ACTIVE_ARRAY_SIZE");

    CTS_REQUIRE("CTS_A02_PRE_CORRECTION_ACTIVE_ARRAY_SIZE",
                c0.pre_correction_active_array.x == 0 &&
                    c0.pre_correction_active_array.y == 0 &&
                    c0.pre_correction_active_array.width == 4096 &&
                    c0.pre_correction_active_array.height == 3072 &&
                    c0.pre_correction_active_array.width >= c0.active_array_width &&
                    c0.pre_correction_active_array.height >= c0.active_array_height &&
                    c0.pre_correction_active_array.width <= c0.default_pixel_array_width &&
                    c0.pre_correction_active_array.height <= c0.default_pixel_array_height &&
                    c0.max_res_pre_correction_active_array.width == 8192 &&
                    c0.max_res_pre_correction_active_array.height == 6144);
    CTS_PASS("CTS_A02_PRE_CORRECTION_ACTIVE_ARRAY_SIZE");

    CTS_REQUIRE("CTS_A03_PHYSICAL_SIZE",
                c0.physical_width_mm > 7.5f && c0.physical_width_mm < 9.0f &&
                    c0.physical_height_mm > 5.5f && c0.physical_height_mm < 7.0f);
    CTS_PASS("CTS_A03_PHYSICAL_SIZE");

    CTS_REQUIRE("CTS_A04_FOCAL_LENGTH_AND_APERTURE",
                c0.focal_length_mm > 4.0f && c0.focal_length_mm < 8.0f &&
                    c0.aperture_f > 1.0f && c0.aperture_f < 4.0f);
    CTS_PASS("CTS_A04_FOCAL_LENGTH_AND_APERTURE");

    std::set<uint8_t> caps(c0.available_capabilities.begin(), c0.available_capabilities.end());
    CTS_REQUIRE("CTS_A05_CAPABILITIES_MANDATORY",
                caps.count(0) == 1 && caps.count(1) == 1 && caps.count(2) == 1 &&
                    caps.count(3) == 1 && caps.count(5) == 1 && caps.count(16) == 1);
    CTS_PASS("CTS_A05_CAPABILITIES_MANDATORY");

    bool has_impl = false;
    bool has_yuv = false;
    bool has_blob = false;
    bool has_jpegr_in_scaler = false;
    bool has_raw = false;
    for (const auto& s : c0.default_streams) {
        CTS_REQUIRE("CTS_A06_STREAM_CONFIGS_DEFAULT",
                    s.width > 0 && s.height > 0 && s.width <= c0.active_array_width &&
                        s.height <= c0.active_array_height && s.min_frame_duration_ns > 0);
        if (s.format == StreamFormat::ImplementationDefined) has_impl = true;
        if (s.format == StreamFormat::Ycbcr420888) has_yuv = true;
        if (s.format == StreamFormat::Blob) {
            has_blob = true;
            CTS_REQUIRE("CTS_A06_STREAM_CONFIGS_DEFAULT", s.stall_duration_ns > 0);
        }
        if (s.format == StreamFormat::JpegR) {
            has_jpegr_in_scaler = true;
        }
        if (s.format == StreamFormat::Raw16) {
            has_raw = true;
            CTS_REQUIRE("CTS_A06_STREAM_CONFIGS_DEFAULT", s.stall_duration_ns == 0);
        }
    }
    bool has_jpegr = false;
    for (const auto& s : c0.jpegr_streams) {
        CTS_REQUIRE("CTS_A06_STREAM_CONFIGS_DEFAULT",
                    s.format == StreamFormat::JpegR && s.width == 4096 && s.height == 3072 &&
                        s.stall_duration_ns > 0 && !s.max_resolution);
        has_jpegr = true;
    }
    CTS_REQUIRE("CTS_A06_STREAM_CONFIGS_DEFAULT",
                has_impl && has_yuv && has_blob && !has_jpegr_in_scaler && has_jpegr && has_raw);
    CTS_PASS("CTS_A06_STREAM_CONFIGS_DEFAULT");

    bool mr_blob = false;
    bool mr_jpegr_in_scaler = false;
    bool mr_yuv = false;
    bool mr_raw = false;
    for (const auto& s : c0.max_res_streams) {
        CTS_REQUIRE("CTS_A07_STREAM_CONFIGS_MAX_RES",
                    s.max_resolution && s.width == 8192 && s.height == 6144 &&
                        s.min_frame_duration_ns > 0);
        if (s.format == StreamFormat::Blob) mr_blob = true;
        if (s.format == StreamFormat::JpegR) mr_jpegr_in_scaler = true;
        if (s.format == StreamFormat::Ycbcr420888) mr_yuv = true;
        if (s.format == StreamFormat::Raw16) mr_raw = true;
    }
    bool mr_jpegr = false;
    for (const auto& s : c0.max_res_jpegr_streams) {
        CTS_REQUIRE("CTS_A07_STREAM_CONFIGS_MAX_RES",
                    s.max_resolution && s.format == StreamFormat::JpegR && s.width == 8192 &&
                        s.height == 6144 && s.stall_duration_ns > 0);
        mr_jpegr = true;
    }
    CTS_REQUIRE("CTS_A07_STREAM_CONFIGS_MAX_RES",
                mr_blob && !mr_jpegr_in_scaler && mr_jpegr && mr_yuv && mr_raw);
    CTS_PASS("CTS_A07_STREAM_CONFIGS_MAX_RES");

    CTS_REQUIRE("CTS_A08_TONEMAP_MAX_CURVE_POINTS", c0.tonemap_max_curve_points >= 64U);
    CTS_PASS("CTS_A08_TONEMAP_MAX_CURVE_POINTS");

    CTS_REQUIRE("CTS_A09_COLOR_CORRECTION_TRANSFORM",
                matrixFinite(c0.color_correction_transform) &&
                    std::abs(matrixDet3(c0.color_correction_transform)) > 0.1);
    for (int r = 0; r < 3; ++r) {
        float row_sum = c0.color_correction_transform.at(r, 0) +
                        c0.color_correction_transform.at(r, 1) +
                        c0.color_correction_transform.at(r, 2);
        CTS_REQUIRE("CTS_A09_COLOR_CORRECTION_TRANSFORM", std::abs(row_sum - 1.0f) < 0.08f);
    }
    CTS_PASS("CTS_A09_COLOR_CORRECTION_TRANSFORM");

    CTS_REQUIRE("CTS_A10_CALIBRATION_TRANSFORMS_1_2",
                matrixFinite(c0.calibration_transform1) &&
                    matrixFinite(c0.calibration_transform2) &&
                    std::abs(matrixDet3(c0.calibration_transform1)) > 0.5 &&
                    std::abs(matrixDet3(c0.calibration_transform2)) > 0.5);
    CTS_PASS("CTS_A10_CALIBRATION_TRANSFORMS_1_2");

    CTS_REQUIRE("CTS_A11_DNG_COLOR_AND_FORWARD_MATRICES",
                matrixFinite(c0.color_matrix1) && matrixFinite(c0.color_matrix2) &&
                    matrixFinite(c0.forward_matrix1) && matrixFinite(c0.forward_matrix2) &&
                    std::abs(matrixDet3(c0.color_matrix1)) > 0.05 &&
                    std::abs(matrixDet3(c0.color_matrix2)) > 0.05 &&
                    std::abs(matrixDet3(c0.forward_matrix1)) > 0.05 &&
                    std::abs(matrixDet3(c0.forward_matrix2)) > 0.05);
    CTS_PASS("CTS_A11_DNG_COLOR_AND_FORWARD_MATRICES");

    std::string reason;
    CTS_REQUIRE("CTS_A12_BLACK_WHITE_ISO_EXPOSURE_TIMESTAMP",
                c0.black_level_pattern[0] > 0 && c0.white_level > c0.black_level_pattern[0] &&
                    c0.iso_min > 0 && c0.iso_max > c0.iso_min &&
                    c0.exposure_min_ns > 0 && c0.exposure_max_ns > c0.exposure_min_ns &&
                    c0.timestamp_source == 1U && StaticMetadataBuilder::validate(c0, &reason));
    StaticCameraCharacteristics broken = c0;
    broken.tonemap_max_curve_points = 16U;
    CTS_REQUIRE("CTS_A12_BLACK_WHITE_ISO_EXPOSURE_TIMESTAMP",
                !StaticMetadataBuilder::validate(broken, &reason));
    StaticCameraCharacteristics broken_geom = c0;
    broken_geom.active_array_width = 8192;
    CTS_REQUIRE("CTS_A12_BLACK_WHITE_ISO_EXPOSURE_TIMESTAMP",
                !StaticMetadataBuilder::validate(broken_geom, &reason));
    StaticCameraCharacteristics broken_jpegr = c0;
    broken_jpegr.default_streams.push_back(
        {StreamFormat::JpegR, 4096, 3072, 35971223ULL, 290000000ULL, false});
    CTS_REQUIRE("CTS_A12_BLACK_WHITE_ISO_EXPOSURE_TIMESTAMP",
                !StaticMetadataBuilder::validate(broken_jpegr, &reason));
    CTS_PASS("CTS_A12_BLACK_WHITE_ISO_EXPOSURE_TIMESTAMP");

    CTS_REQUIRE("CTS_A13_JPEGR_DATASPACE_AND_MAX_RES_CLASSIFICATION",
                OpenCameraProviderService::classifyStreamFormat(
                    0x21U, OpenCameraProviderService::kAidlDataspaceJpegR) == StreamFormat::JpegR &&
                    OpenCameraProviderService::classifyStreamFormat(0x21U, 0x08C20000) ==
                        StreamFormat::Blob &&
                    OpenCameraProviderService::classifyStreamFormat(0x20U, 0) ==
                        StreamFormat::Raw16 &&
                    OpenCameraProviderService::isMaxResolutionStream(4096, 3073, 4096, 3072, {}) &&
                    OpenCameraProviderService::isMaxResolutionStream(
                        1920, 1080, 4096, 3072,
                        {OpenCameraProviderService::kSensorPixelModeMaxResolution}) &&
                    !OpenCameraProviderService::isMaxResolutionStream(
                        4096, 3072, 4096, 3072,
                        {OpenCameraProviderService::kSensorPixelModeDefault}));
    size_t trailer_off = 0;
    CTS_REQUIRE("CTS_A13_JPEGR_DATASPACE_AND_MAX_RES_CLASSIFICATION",
                OpenCameraProviderService::computeBlobTrailerLayout(
                    2U * 1024U * 1024U, 0U, 32U * 1024U * 1024U, 32U * 1024U * 1024U,
                    &trailer_off) &&
                    trailer_off == 32U * 1024U * 1024U - 8U);
    CTS_REQUIRE("CTS_A13_JPEGR_DATASPACE_AND_MAX_RES_CLASSIFICATION",
                OpenCameraProviderService::computeBlobTrailerLayout(
                    2U * 1024U * 1024U, 0U, 32U * 1024U * 1024U, 8U * 1024U * 1024U,
                    &trailer_off) &&
                    trailer_off == 8U * 1024U * 1024U - 8U);
    CTS_REQUIRE("CTS_A13_JPEGR_DATASPACE_AND_MAX_RES_CLASSIFICATION",
                !OpenCameraProviderService::computeBlobTrailerLayout(
                    2U * 1024U * 1024U, 16U * 1024U * 1024U, 32U * 1024U * 1024U,
                    8U * 1024U * 1024U, &trailer_off));
    CTS_REQUIRE("CTS_A13_JPEGR_DATASPACE_AND_MAX_RES_CLASSIFICATION",
                !OpenCameraProviderService::computeBlobTrailerLayout(
                    8U * 1024U * 1024U, 0U, 32U * 1024U * 1024U, 8U * 1024U * 1024U,
                    &trailer_off));
    CTS_REQUIRE(
        "CTS_A13_JPEGR_DATASPACE_AND_MAX_RES_CLASSIFICATION",
        provider.isStreamCombinationSupported(
            "0", {{1, 8192, 6144, StreamFormat::Blob, StreamUseCase::StillCapture, true, false}}) &&
            !provider.isStreamCombinationSupported(
                "0",
                {{1, 8192, 6144, StreamFormat::Blob, StreamUseCase::StillCapture, false, false}}));
    CTS_PASS("CTS_A13_JPEGR_DATASPACE_AND_MAX_RES_CLASSIFICATION");

    std::set<uint8_t> sm0(c0.available_scene_modes.begin(), c0.available_scene_modes.end());
    std::set<uint8_t> sm1(c1.available_scene_modes.begin(), c1.available_scene_modes.end());
    CTS_REQUIRE("CTS_A14_AVAILABLE_SCENE_MODES_PORTRAIT",
                sm0.size() == c0.available_scene_modes.size() &&
                    sm1.size() == c1.available_scene_modes.size() && sm0.count(0U) == 1U &&
                    sm0.count(3U) == 1U && sm0.count(5U) == 1U && sm0.count(18U) == 1U &&
                    sm1.count(0U) == 1U && sm1.count(3U) == 1U && sm1.count(5U) == 1U &&
                    sm1.count(18U) == 1U);
    StaticCameraCharacteristics bad_sm_empty = c0;
    bad_sm_empty.available_scene_modes.clear();
    CTS_REQUIRE("CTS_A14_AVAILABLE_SCENE_MODES_PORTRAIT",
                !StaticMetadataBuilder::validate(bad_sm_empty, &reason));
    StaticCameraCharacteristics bad_sm_nodis = c0;
    bad_sm_nodis.available_scene_modes = {3U, 5U, 18U};
    CTS_REQUIRE("CTS_A14_AVAILABLE_SCENE_MODES_PORTRAIT",
                !StaticMetadataBuilder::validate(bad_sm_nodis, &reason));
    StaticCameraCharacteristics bad_sm_dup = c0;
    bad_sm_dup.available_scene_modes = {0U, 3U, 3U};
    CTS_REQUIRE("CTS_A14_AVAILABLE_SCENE_MODES_PORTRAIT",
                !StaticMetadataBuilder::validate(bad_sm_dup, &reason));
    StaticCameraCharacteristics bad_sm_oor = c0;
    bad_sm_oor.available_scene_modes = {0U, 99U};
    CTS_REQUIRE("CTS_A14_AVAILABLE_SCENE_MODES_PORTRAIT",
                !StaticMetadataBuilder::validate(bad_sm_oor, &reason));
    CTS_PASS("CTS_A14_AVAILABLE_SCENE_MODES_PORTRAIT");
}

void runGroupBSensorLinearityAndNoise() {
    SensorProfile profile = createImx766MindOneProfile();
    LinearIspPipeline isp;

    LinearIspConfig cfg;
    cfg.enable_lsc = false;
    cfg.enable_dpc = false;
    cfg.enable_rl_deconv = false;
    cfg.enable_ltm = false;
    cfg.enable_auto_exposure = false;
    cfg.enable_local_contrast = false;
    cfg.enable_chroma_nr = false;
    cfg.enable_lut = false;
    cfg.enable_sharpen = false;
    cfg.wb_gains = {1.0f, 1.0f, 1.0f};
    cfg.enable_highlight_magenta_despill = false;
    cfg.saturation = 1.0f;

    RawImage black_raw = makeUniformBayer(64, 48, profile, 0.0f);
    RgbImageF32 black_lin;
    RgbImageU8 black_srgb;
    CTS_REQUIRE("ITS_B01_BLACK_LEVEL_ZERO_STABILITY",
                isp.process(black_raw, profile, cfg, &black_lin, &black_srgb).ok());
    float max_lin = 0.0f;
    for (float v : black_lin.rgb) {
        max_lin = std::max(max_lin, std::abs(v));
    }
    CTS_REQUIRE("ITS_B01_BLACK_LEVEL_ZERO_STABILITY", max_lin <= 1e-4f);
    CTS_PASS("ITS_B01_BLACK_LEVEL_ZERO_STABILITY");

    const std::vector<float> levels = {0.05f, 0.12f, 0.20f, 0.30f, 0.42f, 0.54f, 0.64f, 0.74f};
    std::vector<double> xs;
    std::vector<double> ys;
    for (float lv : levels) {
        RawImage raw = makeUniformBayer(64, 48, profile, lv);
        RgbImageF32 lin;
        RgbImageU8 srgb;
        CTS_REQUIRE("ITS_B02_LINEARITY_MONOTONIC_R2",
                    isp.process(raw, profile, cfg, &lin, &srgb).ok());
        double sum_y = 0.0;
        size_t cnt = 0;
        for (uint32_t y = 8; y < 40; ++y) {
            for (uint32_t x = 8; x < 56; ++x) {
                size_t o = (static_cast<size_t>(y) * 64U + x) * 3U;
                sum_y += 0.2126 * lin.rgb[o + 0] + 0.7152 * lin.rgb[o + 1] + 0.0722 * lin.rgb[o + 2];
                ++cnt;
            }
        }
        double mean_y = sum_y / static_cast<double>(cnt);
        if (!ys.empty()) {
            CTS_REQUIRE("ITS_B02_LINEARITY_MONOTONIC_R2", mean_y > ys.back());
        }
        xs.push_back(lv);
        ys.push_back(mean_y);
    }
    double mx = 0.0;
    double my = 0.0;
    for (size_t i = 0; i < xs.size(); ++i) {
        mx += xs[i];
        my += ys[i];
    }
    mx /= static_cast<double>(xs.size());
    my /= static_cast<double>(ys.size());
    double sxy = 0.0;
    double sxx = 0.0;
    double syy = 0.0;
    for (size_t i = 0; i < xs.size(); ++i) {
        double dx = xs[i] - mx;
        double dy = ys[i] - my;
        sxy += dx * dy;
        sxx += dx * dx;
        syy += dy * dy;
    }
    double r2 = (sxy * sxy) / std::max(sxx * syy, 1e-18);
    CTS_REQUIRE("ITS_B02_LINEARITY_MONOTONIC_R2", r2 > 0.999);
    CTS_PASS("ITS_B02_LINEARITY_MONOTONIC_R2");

    const std::vector<float> gains = {1.0f, 2.0f, 4.0f, 8.0f, 16.0f, 32.0f};
    float prev_o = -1.0f;
    for (float g : gains) {
        float o = profile.noise_model.variance(0.0f, g, 35.0f);
        CTS_REQUIRE("ITS_B03_NOISE_MODEL_O_MONOTONIC", std::isfinite(o) && o > prev_o);
        prev_o = o;
    }
    CTS_PASS("ITS_B03_NOISE_MODEL_O_MONOTONIC");

    float prev_s = -1.0f;
    for (float g : gains) {
        float v0 = profile.noise_model.variance(0.0f, g, 35.0f);
        float v1 = profile.noise_model.variance(0.5f, g, 35.0f);
        float s = v1 - v0;
        CTS_REQUIRE("ITS_B04_NOISE_MODEL_S_MONOTONIC", std::isfinite(s) && s > prev_s);
        prev_s = s;
    }
    CTS_PASS("ITS_B04_NOISE_MODEL_S_MONOTONIC");

    float prev_t = -1.0f;
    for (float temp : {20.0f, 35.0f, 50.0f, 65.0f}) {
        float vt = profile.noise_model.variance(0.0f, 4.0f, temp);
        CTS_REQUIRE("ITS_B05_NOISE_MODEL_THERMAL_MONOTONIC", vt > prev_t);
        prev_t = vt;
    }
    CTS_PASS("ITS_B05_NOISE_MODEL_THERMAL_MONOTONIC");

    CTS_REQUIRE("ITS_B06_LSC_GAIN_MAP_INVARIANTS", profile.default_lsc.valid());
    for (uint8_t ch = 0; ch < 4; ++ch) {
        float center = profile.default_lsc.sample(0.5f, 0.5f, ch);
        float corner = profile.default_lsc.sample(0.0f, 0.0f, ch);
        CTS_REQUIRE("ITS_B06_LSC_GAIN_MAP_INVARIANTS",
                    center >= 0.99f && center <= 1.10f && corner >= center &&
                        corner <= profile.default_lsc.max_gain_clamp + 1e-4f);
    }
    CTS_PASS("ITS_B06_LSC_GAIN_MAP_INVARIANTS");
}

void runGroupCThreeAAndBracketing() {
    SensorProfile profile = createImx766MindOneProfile();

    {
        OpenThreeAEngine ae(profile);
        uint64_t exp_ns = 10000000ULL;
        float gain = 1.0f;
        const double scene_radiance = 0.035;
        bool converged = false;
        for (uint32_t f = 0; f < 24; ++f) {
            double total_rel = (static_cast<double>(exp_ns) / 10000000.0) * static_cast<double>(gain);
            float meas_y = static_cast<float>(std::clamp(scene_radiance * total_rel, 1e-4, 0.99));
            ThreeAInput in;
            in.frame_number = f;
            in.af_mode = AfMode::Off;
            in.current_exposure_ns = exp_ns;
            in.current_analog_gain = gain;
            in.antiflicker_hz = 0;
            in.stats.cols = 8;
            in.stats.rows = 6;
            in.stats.linear_rgb.assign(48, {meas_y, meas_y, meas_y});
            ThreeAOutput out = ae.process(in);
            exp_ns = out.target_exposure_ns;
            gain = out.target_analog_gain;
            if (out.ae_state == AeState::Converged) {
                converged = true;
                break;
            }
        }
        CTS_REQUIRE("ITS_C01_AE_CONVERGENCE_DARK", converged);
        CTS_PASS("ITS_C01_AE_CONVERGENCE_DARK");
    }

    {
        OpenThreeAEngine ae(profile);
        uint64_t exp_ns = 20000000ULL;
        float gain = 2.0f;
        const double bright_radiance = 0.45;
        bool saw_negative_ettr = false;
        bool converged = false;
        for (uint32_t f = 0; f < 24; ++f) {
            double total_rel = (static_cast<double>(exp_ns) / 10000000.0) * static_cast<double>(gain);
            float meas_y = static_cast<float>(std::clamp(bright_radiance * total_rel, 1e-4, 0.99));
            ThreeAInput in;
            in.frame_number = f;
            in.af_mode = AfMode::Off;
            in.current_exposure_ns = exp_ns;
            in.current_analog_gain = gain;
            in.antiflicker_hz = 0;
            in.stats.cols = 8;
            in.stats.rows = 6;
            in.stats.linear_rgb.assign(48, {meas_y, meas_y, meas_y});
            in.stats.highlight_clipped_fraction = meas_y > 0.70f ? 0.08f : 0.0f;
            ThreeAOutput out = ae.process(in);
            if (out.exposure_ev_compensation < -0.4f) {
                saw_negative_ettr = true;
            }
            exp_ns = out.target_exposure_ns;
            gain = out.target_analog_gain;
            if (out.ae_state == AeState::Converged) {
                converged = true;
                break;
            }
        }
        CTS_REQUIRE("ITS_C02_AE_CONVERGENCE_BRIGHT_ETTR", saw_negative_ettr && converged);
        CTS_PASS("ITS_C02_AE_CONVERGENCE_BRIGHT_ETTR");
    }

    {
        OpenThreeAEngine ae(profile);
        ThreeAInput in;
        in.af_mode = AfMode::Off;
        in.ae_lock = true;
        in.current_exposure_ns = 12345678ULL;
        in.current_analog_gain = 3.25f;
        in.stats.cols = 8;
        in.stats.rows = 6;
        in.stats.linear_rgb.assign(48, {0.85f, 0.85f, 0.85f});
        ThreeAOutput out = ae.process(in);
        CTS_REQUIRE("ITS_C03_AE_LOCK_INVARIANCE",
                    out.ae_state == AeState::Locked && out.target_exposure_ns == 12345678ULL &&
                        std::abs(out.target_analog_gain - 3.25f) < 1e-5f);
        CTS_PASS("ITS_C03_AE_LOCK_INVARIANCE");
    }

    {
        LinearIspPipeline isp;
        RawImage raw = makeUniformBayer(64, 48, profile, 0.22f);
        double prev_luma = -1.0;
        for (float ev : {-2.0f, -1.0f, 0.0f, 1.0f, 2.0f}) {
            LinearIspConfig cfg;
            cfg.exposure_ev_offset = ev;
            cfg.enable_auto_exposure = false;
            cfg.enable_lsc = false;
            cfg.enable_rl_deconv = false;
            cfg.enable_sharpen = false;
            RgbImageU8 srgb;
            CTS_REQUIRE("ITS_C04_EV_BRACKETING_MONOTONICITY",
                        isp.process(raw, profile, cfg, nullptr, &srgb).ok());
            double sum = 0.0;
            for (size_t i = 0; i < srgb.rgb.size(); i += 3U) {
                sum += 0.2126 * srgb.rgb[i] + 0.7152 * srgb.rgb[i + 1] + 0.0722 * srgb.rgb[i + 2];
            }
            double mean = sum / static_cast<double>(srgb.width * srgb.height);
            CTS_REQUIRE("ITS_C04_EV_BRACKETING_MONOTONICITY", mean > prev_luma + 5.0);
            prev_luma = mean;
        }
        CTS_PASS("ITS_C04_EV_BRACKETING_MONOTONICITY");
    }

    {
        OpenThreeAEngine af(profile);
        uint16_t cur_vcm = profile.vcm_gravity.infinity_code_horiz;
        const float true_focus = 330.0f;
        const float dcc = 20.0f;
        bool locked = false;
        for (uint32_t f = 0; f < 10; ++f) {
            float err_codes = true_focus - static_cast<float>(cur_vcm);
            float phase = std::clamp(err_codes / dcc, -6.0f, 6.0f);
            PdafRoiSamples pdaf;
            pdaf.width = 64;
            pdaf.height = 16;
            pdaf.dcc_coeff = dcc;
            pdaf.left.resize(64U * 16U);
            pdaf.right.resize(64U * 16U);
            for (uint32_t y = 0; y < pdaf.height; ++y) {
                for (uint32_t x = 0; x < pdaf.width; ++x) {
                    auto sig = [](float t) {
                        return 0.5f + 0.35f * std::sin(t * 0.27f) + 0.14f * std::cos(t * 0.59f);
                    };
                    pdaf.left[static_cast<size_t>(y) * pdaf.width + x] = sig(static_cast<float>(x));
                    pdaf.right[static_cast<size_t>(y) * pdaf.width + x] =
                        sig(static_cast<float>(x) - phase);
                }
            }
            ThreeAInput in;
            in.frame_number = f;
            in.af_mode = AfMode::Auto;
            in.af_trigger_start = (f == 0);
            in.current_vcm_code = cur_vcm;
            in.accel_mps2 = {0.0f, 9.81f, 0.0f};
            in.pdaf = pdaf;
            ThreeAOutput out = af.process(in);
            cur_vcm = out.uncompensated_vcm_code;
            if (out.af_state == AfState::FocusedLocked) {
                locked = true;
                break;
            }
        }
        CTS_REQUIRE("ITS_C05_AF_PDAF_CONVERGENCE",
                    locked && std::abs(static_cast<float>(cur_vcm) - true_focus) < 8.0f);
        CTS_PASS("ITS_C05_AF_PDAF_CONVERGENCE");
    }

    {
        uint16_t rear_code =
            profile.vcm_gravity.compensateCode(300, {0.0f, 0.0f, 1.0f}, false);
        uint16_t front_code =
            profile.vcm_gravity.compensateCode(300, {0.0f, 0.0f, 1.0f}, true);
        CTS_REQUIRE("ITS_C06_AF_FLIP_GRAVITY_SIGN", rear_code > 330 && front_code < 270);
        CTS_PASS("ITS_C06_AF_FLIP_GRAVITY_SIGN");
    }

    {
        auto runAwb = [&](float rg, float bg) -> ThreeAOutput {
            OpenThreeAEngine awb(profile);
            ThreeAOutput out;
            for (uint32_t f = 0; f < 16; ++f) {
                ThreeAInput in;
                in.frame_number = f;
                in.af_mode = AfMode::Off;
                in.stats.cols = 8;
                in.stats.rows = 6;
                in.stats.linear_rgb.assign(48, {0.35f * rg, 0.35f, 0.35f * bg});
                out = awb.process(in);
            }
            return out;
        };
        const auto& stda = profile.illuminants.front();
        const auto& d65 = profile.illuminants.back();
        ThreeAOutput out_stda = runAwb(stda.wb_rg, stda.wb_bg);
        ThreeAOutput out_d65 = runAwb(d65.wb_rg, d65.wb_bg);
        CTS_REQUIRE("ITS_C07_AWB_CONVERGENCE_CCT_ORDERING",
                    out_stda.awb_state == AwbState::Converged &&
                        out_d65.awb_state == AwbState::Converged &&
                        out_d65.estimated_cct > out_stda.estimated_cct + 1500.0f);
        CTS_PASS("ITS_C07_AWB_CONVERGENCE_CCT_ORDERING");
    }

    {
        OpenThreeAEngine awb(profile);
        ThreeAInput in;
        in.af_mode = AfMode::Off;
        in.stats.cols = 8;
        in.stats.rows = 6;
        in.stats.linear_rgb.assign(48, {0.35f * 0.54f, 0.35f, 0.35f * 0.59f});
        ThreeAOutput init = awb.process(in);
        in.awb_lock = true;
        in.stats.linear_rgb.assign(48, {0.35f * 0.90f, 0.35f, 0.35f * 0.32f});
        ThreeAOutput locked = awb.process(in);
        CTS_REQUIRE("ITS_C08_AWB_LOCK_INVARIANCE",
                    locked.awb_state == AwbState::Locked &&
                        std::abs(locked.wb_gains[0] - init.wb_gains[0]) < 1e-4f &&
                        std::abs(locked.wb_gains[2] - init.wb_gains[2]) < 1e-4f);
        CTS_PASS("ITS_C08_AWB_LOCK_INVARIANCE");
    }
}

void runGroupDMultiStreamCapture() {
    SensorProfile profile = createImx766MindOneProfile();
    auto transport = std::make_shared<SyncClockV4l2Transport>();
    auto backend = std::make_shared<V4l2CaptureBackend>(V4l2DevicePaths{}, transport);
    LogicalCameraInfo rear{"0", profile.sensor_id, false, 90, true};
    CameraSessionCore session(profile, rear, backend, nullptr, nullptr, 4);

    TempDirGuard ois_dir("session_ois");
    writeTextFile(ois_dir.dir / "mode", "off\n");
    writeTextFile(ois_dir.dir / "status",
                  "powered=1 ready=1 sensor_idx=0 chip_id=0x0766 target=off active=off reg0a=0x0000 reg26=0x0000 boot_ms=10 err=0\n");
    auto ois = std::make_shared<OisController>(ois_dir.dir.string());
    session.setOisDriver(ois);

    CTS_REQUIRE("CTS_D01_MULTISTREAM_YUV_JPEG_RAW_SINGLE_REQ", session.open().ok());
    std::vector<StreamConfig> streams = {
        {1, 160, 120, StreamFormat::Ycbcr420888, StreamUseCase::Preview, false, false},
        {2, 160, 120, StreamFormat::Blob, StreamUseCase::StillCapture, false, false},
        {3, 160, 120, StreamFormat::Raw16, StreamUseCase::StillCapture, false, false},
        {4, 160, 120, StreamFormat::JpegR, StreamUseCase::StillCapture, false, false},
    };
    CTS_REQUIRE("CTS_D01_MULTISTREAM_YUV_JPEG_RAW_SINGLE_REQ",
                session.configureStreams(streams).ok());

    CaptureRequest req;
    req.frame_number = 1;
    req.af_mode = AfMode::Off;
    req.output_stream_ids = {1, 2, 3};
    CaptureResult res;
    CTS_REQUIRE("CTS_D01_MULTISTREAM_YUV_JPEG_RAW_SINGLE_REQ",
                session.processCaptureRequest(req, &res).ok());
    CTS_REQUIRE("CTS_D01_MULTISTREAM_YUV_JPEG_RAW_SINGLE_REQ",
                res.outputs.size() == 3 && res.outputs[0].nv12.valid() &&
                    !res.outputs[1].jpeg_bytes.empty() && res.outputs[2].raw_copy.valid());
    CTS_PASS("CTS_D01_MULTISTREAM_YUV_JPEG_RAW_SINGLE_REQ");

    CTS_REQUIRE("CTS_D02_MULTISTREAM_SYNC_BOOTTIME_TS",
                res.sensor_timestamp_ns > 0 &&
                    res.outputs[0].timestamp_ns == res.sensor_timestamp_ns &&
                    res.outputs[1].timestamp_ns == res.sensor_timestamp_ns &&
                    res.outputs[2].timestamp_ns == res.sensor_timestamp_ns);
    CTS_PASS("CTS_D02_MULTISTREAM_SYNC_BOOTTIME_TS");

    uint64_t prev_ts = res.sensor_timestamp_ns;
    for (uint32_t f = 2; f <= 6; ++f) {
        req.frame_number = f;
        CaptureResult next_res;
        CTS_REQUIRE("CTS_D03_MULTISTREAM_MONOTONIC_TIMESTAMPS",
                    session.processCaptureRequest(req, &next_res).ok());
        CTS_REQUIRE("CTS_D03_MULTISTREAM_MONOTONIC_TIMESTAMPS",
                    next_res.sensor_timestamp_ns > prev_ts &&
                        next_res.outputs[0].timestamp_ns == next_res.sensor_timestamp_ns &&
                        next_res.outputs[1].timestamp_ns == next_res.sensor_timestamp_ns &&
                        next_res.outputs[2].timestamp_ns == next_res.sensor_timestamp_ns);
        prev_ts = next_res.sensor_timestamp_ns;
    }
    CTS_PASS("CTS_D03_MULTISTREAM_MONOTONIC_TIMESTAMPS");

    CaptureRequest uhdr_req;
    uhdr_req.frame_number = 7;
    uhdr_req.af_mode = AfMode::Off;
    uhdr_req.output_stream_ids = {1, 4, 3};
    CaptureResult uhdr_res;
    CTS_REQUIRE("CTS_D04_MULTISTREAM_ULTRAHDR_SYNC",
                session.processCaptureRequest(uhdr_req, &uhdr_res).ok());
    ParsedJpegInfo uhdr_info;
    CTS_REQUIRE("CTS_D04_MULTISTREAM_ULTRAHDR_SYNC",
                uhdr_res.outputs.size() == 3 && uhdr_res.outputs[0].nv12.valid() &&
                    inspectJpegContainer(uhdr_res.outputs[1].jpeg_bytes, &uhdr_info).ok() &&
                    uhdr_info.valid && uhdr_info.has_mpf_app2 && uhdr_info.gainmap_valid &&
                    uhdr_res.outputs[2].raw_copy.valid() &&
                    uhdr_res.outputs[0].timestamp_ns == uhdr_res.sensor_timestamp_ns &&
                    uhdr_res.outputs[1].timestamp_ns == uhdr_res.sensor_timestamp_ns &&
                    uhdr_res.outputs[2].timestamp_ns == uhdr_res.sensor_timestamp_ns);
    CTS_PASS("CTS_D04_MULTISTREAM_ULTRAHDR_SYNC");

    std::string mode_str;
    CTS_REQUIRE("CTS_D05_SESSION_OIS_DRIVER_WIRING",
                ois->readModeString(&mode_str).ok() && mode_str == "ois");
    CTS_PASS("CTS_D05_SESSION_OIS_DRIVER_WIRING");

    CTS_REQUIRE("CTS_D06_RESULT_METADATA_CONTRACT",
                uhdr_res.applied_exposure_ns > 0ULL &&
                    uhdr_res.applied_frame_duration_ns >= uhdr_res.applied_exposure_ns &&
                    uhdr_res.rolling_shutter_skew_ns > 0ULL &&
                    uhdr_res.rolling_shutter_skew_ns <= uhdr_res.applied_frame_duration_ns &&
                    uhdr_res.applied_af_mode == AfMode::Off &&
                    uhdr_res.applied_control_mode <= 2U && uhdr_res.applied_ae_mode <= 3U &&
                    uhdr_res.applied_awb_mode <= 1U &&
                    uhdr_res.color_correction_gains[0] > 0.1f &&
                    uhdr_res.color_correction_gains[3] > 0.1f);
    CTS_PASS("CTS_D06_RESULT_METADATA_CONTRACT");

    session.close();
}

void runGroupEJpegAndUltraHdr() {
    RgbImageU8 img = makeColorChartRgb(160, 120);
    JpegEncodeOptions opts;
    opts.quality = 90;
    opts.include_exif = true;
    opts.exif.iso = 200;
    opts.exif.exposure_ns = 10000000ULL;

    std::vector<uint8_t> jpeg;
    CTS_REQUIRE("CTS_E01_JPEG_MARKERS_COMPLETE", encodeBaselineJpeg(img, opts, &jpeg).ok());
    ParsedJpegInfo info;
    CTS_REQUIRE("CTS_E01_JPEG_MARKERS_COMPLETE", inspectJpegContainer(jpeg, &info).ok());
    CTS_REQUIRE("CTS_E01_JPEG_MARKERS_COMPLETE",
                info.valid && info.has_dqt && info.has_sof0 && info.has_dht && info.has_sos &&
                    info.has_eoi && info.width == 160 && info.height == 120 &&
                    info.num_components == 3);
    CTS_PASS("CTS_E01_JPEG_MARKERS_COMPLETE");

    CTS_REQUIRE("CTS_E02_JPEG_EXIF_APP1_PRESENT", info.has_exif_app1);
    CTS_PASS("CTS_E02_JPEG_EXIF_APP1_PRESENT");

    std::vector<uint8_t> jpeg_hi;
    std::vector<uint8_t> jpeg_mid;
    std::vector<uint8_t> jpeg_lo;
    opts.quality = 95;
    CTS_REQUIRE("CTS_E03_JPEG_QUALITY_MONOTONIC", encodeBaselineJpeg(img, opts, &jpeg_hi).ok());
    opts.quality = 75;
    CTS_REQUIRE("CTS_E03_JPEG_QUALITY_MONOTONIC", encodeBaselineJpeg(img, opts, &jpeg_mid).ok());
    opts.quality = 45;
    CTS_REQUIRE("CTS_E03_JPEG_QUALITY_MONOTONIC", encodeBaselineJpeg(img, opts, &jpeg_lo).ok());
    CTS_REQUIRE("CTS_E03_JPEG_QUALITY_MONOTONIC",
                jpeg_hi.size() > jpeg_mid.size() && jpeg_mid.size() > jpeg_lo.size());
    CTS_PASS("CTS_E03_JPEG_QUALITY_MONOTONIC");

    RgbImageF32 hdr_lin;
    hdr_lin.width = img.width;
    hdr_lin.height = img.height;
    hdr_lin.rgb.resize(img.rgb.size());
    for (uint32_t y = 0; y < img.height; ++y) {
        for (uint32_t x = 0; x < img.width; ++x) {
            bool bright_zone = (x >= 96 && y < 48);
            size_t o = (static_cast<size_t>(y) * img.width + x) * 3U;
            for (int c = 0; c < 3; ++c) {
                float s = static_cast<float>(img.rgb[o + c]) / 255.0f;
                float lin = std::pow(s, 2.2f);
                hdr_lin.rgb[o + c] = bright_zone ? std::max(lin, 0.7f) * 4.5f : lin;
            }
        }
    }
    UltraHdrGainmapImage gainmap;
    CTS_REQUIRE("CTS_E04_ULTRAHDR_XMP_GCONTAINER",
                generateUltraHdrGainmap(hdr_lin, img, 4U, &gainmap).ok());

    opts.quality = 90;
    std::vector<uint8_t> uhdr_jpeg;
    CTS_REQUIRE("CTS_E04_ULTRAHDR_XMP_GCONTAINER",
                encodeUltraHdrJpeg(img, gainmap, opts, &uhdr_jpeg).ok());
    ParsedJpegInfo uinfo;
    CTS_REQUIRE("CTS_E04_ULTRAHDR_XMP_GCONTAINER",
                inspectJpegContainer(uhdr_jpeg, &uinfo).ok());
    CTS_REQUIRE("CTS_E04_ULTRAHDR_XMP_GCONTAINER",
                uinfo.valid && uinfo.has_exif_app1 && uinfo.has_xmp_app1 &&
                    uinfo.xmp_xml.find("hdrgm:Version") != std::string::npos &&
                    uinfo.xmp_xml.find("Container:Directory") != std::string::npos &&
                    uinfo.xmp_xml.find("GainMap") != std::string::npos);
    CTS_PASS("CTS_E04_ULTRAHDR_XMP_GCONTAINER");

    CTS_REQUIRE("CTS_E05_ULTRAHDR_MPF_APP2_OFFSET",
                uinfo.has_mpf_app2 && uinfo.mpf_image_count == 2U &&
                    uinfo.gainmap_jpeg_offset > 0U &&
                    uinfo.gainmap_jpeg_offset + uinfo.gainmap_jpeg_size <= uhdr_jpeg.size() &&
                    uhdr_jpeg[uinfo.gainmap_jpeg_offset] == 0xFFU &&
                    uhdr_jpeg[uinfo.gainmap_jpeg_offset + 1U] == 0xD8U);
    CTS_PASS("CTS_E05_ULTRAHDR_MPF_APP2_OFFSET");

    CTS_REQUIRE("CTS_E06_ULTRAHDR_GAINMAP_ISO21496_ROUNDTRIP",
                uinfo.gainmap_valid && uinfo.gainmap_width == gainmap.width &&
                    uinfo.gainmap_height == gainmap.height && uinfo.gainmap_has_iso21496 &&
                    std::abs(uinfo.parsed_iso21496.gain_map_max[0] -
                             gainmap.metadata.gain_map_max[0]) < 1e-3f &&
                    std::abs(uinfo.parsed_iso21496.alternate_hdr_headroom -
                             gainmap.metadata.alternate_hdr_headroom) < 1e-3f);
    CTS_PASS("CTS_E06_ULTRAHDR_GAINMAP_ISO21496_ROUNDTRIP");

    RgbImageF32 recon;
    CTS_REQUIRE("CTS_E07_ULTRAHDR_HDR_RECONSTRUCTION_HEADROOM",
                reconstructHdrFromUltraHdr(img, gainmap, 2.5f, &recon).ok());
    float peak_hdr = 0.0f;
    for (float v : recon.rgb) {
        peak_hdr = std::max(peak_hdr, v);
    }
    CTS_REQUIRE("CTS_E07_ULTRAHDR_HDR_RECONSTRUCTION_HEADROOM", peak_hdr > 2.5f);
    CTS_PASS("CTS_E07_ULTRAHDR_HDR_RECONSTRUCTION_HEADROOM");
}

void runGroupFNv12Colorimetry() {
    RgbImageU8 img = makeColorChartRgb(322, 182);

    {
        Nv12Image nv12;
        RgbImageU8 dec;
        CTS_REQUIRE("CTS_F01_NV12_BT709_FULL_PSNR",
                    encodeRgbToNv12(img, YuvColorStandard::Bt709, YuvRange::Full, &nv12).ok() &&
                        nv12.valid() && decodeNv12ToRgb(nv12, &dec).ok());
        double psnr = computeRgbPsnrDb(img, dec);
        CTS_REQUIRE("CTS_F01_NV12_BT709_FULL_PSNR", psnr > 38.0);
        CTS_PASS("CTS_F01_NV12_BT709_FULL_PSNR");
    }

    {
        Nv12Image nv12;
        RgbImageU8 dec;
        CTS_REQUIRE("CTS_F02_NV12_BT709_LIMITED_PSNR_AND_RANGE",
                    encodeRgbToNv12(img, YuvColorStandard::Bt709, YuvRange::Limited, &nv12).ok() &&
                        decodeNv12ToRgb(nv12, &dec).ok());
        for (uint8_t y : nv12.y_plane) {
            CTS_REQUIRE("CTS_F02_NV12_BT709_LIMITED_PSNR_AND_RANGE", y >= 16U && y <= 235U);
        }
        for (uint8_t uv : nv12.uv_plane) {
            CTS_REQUIRE("CTS_F02_NV12_BT709_LIMITED_PSNR_AND_RANGE", uv >= 16U && uv <= 240U);
        }
        CTS_REQUIRE("CTS_F02_NV12_BT709_LIMITED_PSNR_AND_RANGE", computeRgbPsnrDb(img, dec) > 38.0);
        CTS_PASS("CTS_F02_NV12_BT709_LIMITED_PSNR_AND_RANGE");
    }

    {
        Nv12Image nv12;
        RgbImageU8 dec;
        CTS_REQUIRE("CTS_F03_NV12_BT601_FULL_PSNR",
                    encodeRgbToNv12(img, YuvColorStandard::Bt601, YuvRange::Full, &nv12).ok() &&
                        decodeNv12ToRgb(nv12, &dec).ok());
        CTS_REQUIRE("CTS_F03_NV12_BT601_FULL_PSNR", computeRgbPsnrDb(img, dec) > 38.0);
        CTS_PASS("CTS_F03_NV12_BT601_FULL_PSNR");
    }

    {
        Nv12Image nv12;
        RgbImageU8 dec;
        CTS_REQUIRE("CTS_F04_NV12_BT601_LIMITED_PSNR_AND_RANGE",
                    encodeRgbToNv12(img, YuvColorStandard::Bt601, YuvRange::Limited, &nv12).ok() &&
                        decodeNv12ToRgb(nv12, &dec).ok());
        for (uint8_t y : nv12.y_plane) {
            CTS_REQUIRE("CTS_F04_NV12_BT601_LIMITED_PSNR_AND_RANGE", y >= 16U && y <= 235U);
        }
        for (uint8_t uv : nv12.uv_plane) {
            CTS_REQUIRE("CTS_F04_NV12_BT601_LIMITED_PSNR_AND_RANGE", uv >= 16U && uv <= 240U);
        }
        CTS_REQUIRE("CTS_F04_NV12_BT601_LIMITED_PSNR_AND_RANGE", computeRgbPsnrDb(img, dec) > 38.0);
        CTS_PASS("CTS_F04_NV12_BT601_LIMITED_PSNR_AND_RANGE");
    }

    {
        Nv12Image simd;
        Nv12Image scalar;
        CTS_REQUIRE("CTS_F05_NV12_NEON_SCALAR_PARITY",
                    encodeRgbToNv12(img, YuvColorStandard::Bt709, YuvRange::Full, &simd, false)
                            .ok() &&
                        encodeRgbToNv12(img, YuvColorStandard::Bt709, YuvRange::Full, &scalar, true)
                            .ok());
        int max_diff = 0;
        for (size_t i = 0; i < simd.y_plane.size(); ++i) {
            max_diff = std::max(max_diff, std::abs(int(simd.y_plane[i]) - int(scalar.y_plane[i])));
        }
        for (size_t i = 0; i < simd.uv_plane.size(); ++i) {
            max_diff =
                std::max(max_diff, std::abs(int(simd.uv_plane[i]) - int(scalar.uv_plane[i])));
        }
        CTS_REQUIRE("CTS_F05_NV12_NEON_SCALAR_PARITY", max_diff <= 1);
        CTS_PASS("CTS_F05_NV12_NEON_SCALAR_PARITY");
    }
}

void runGroupGOisControllerAndEis() {
    TempDirGuard tmp("ois_sysfs");
    writeTextFile(tmp.dir / "mode", "off\n");
    writeTextFile(
        tmp.dir / "status",
        "powered=1 ready=1 sensor_idx=0 chip_id=0x0766 target=ois active=ois reg0a=0x0011 reg26=0x0002 boot_ms=42 err=0\n");
    writeTextFile(tmp.dir / "telemetry", "offline\n");

    OisController ctrl(tmp.dir.string(), 2.0e-5f);
    CTS_REQUIRE("CTS_G01_OIS_MODE_TRANSITIONS", ctrl.isAvailable());

    std::string rd;
    CTS_REQUIRE("CTS_G01_OIS_MODE_TRANSITIONS",
                ctrl.setMode(OisRequestMode::Off).ok() && ctrl.readModeString(&rd).ok() &&
                    rd == "off");
    CTS_REQUIRE("CTS_G01_OIS_MODE_TRANSITIONS",
                ctrl.setMode(OisRequestMode::Center).ok() && ctrl.readModeString(&rd).ok() &&
                    rd == "center");
    CTS_REQUIRE("CTS_G01_OIS_MODE_TRANSITIONS",
                ctrl.setMode(OisRequestMode::StabilizeStill).ok() &&
                    ctrl.readModeString(&rd).ok() && rd == "ois");
    CTS_REQUIRE("CTS_G01_OIS_MODE_TRANSITIONS",
                ctrl.setMode(OisRequestMode::StabilizeVideo).ok() &&
                    ctrl.readModeString(&rd).ok() && rd == "ois" &&
                    ctrl.currentMode() == OisRequestMode::StabilizeVideo);
    CTS_PASS("CTS_G01_OIS_MODE_TRANSITIONS");

    OisStatusSnapshot snap;
    CTS_REQUIRE("CTS_G02_OIS_STATUS_PARSING", ctrl.readStatus(&snap).ok());
    CTS_REQUIRE("CTS_G02_OIS_STATUS_PARSING",
                snap.powered && snap.ready && snap.sensor_idx == 0 && snap.chip_id == 0x0766U &&
                    snap.target_mode == "ois" && snap.active_mode == "ois" &&
                    snap.reg0a == 0x0011U && snap.reg26 == 0x0002U && snap.boot_ms == 42 &&
                    snap.last_err == 0);
    CTS_PASS("CTS_G02_OIS_STATUS_PARSING");

    OisRawTelemetry tel_off;
    CTS_REQUIRE("CTS_G03_OIS_TELEMETRY_OFFLINE_AND_LIVE",
                ctrl.readTelemetry(&tel_off, 1000000ULL).ok() && !tel_off.online);

    writeTextFile(
        tmp.dir / "telemetry",
        "id=0x0766 r00=0x0001 r01=0x0002 r0a=0x0011 r26=0x0002 x=320 y=-180 gx=14 gy=-9 fx=0x00010002 fy=0x00030004 tick=98765\n");
    OisRawTelemetry tel_live;
    CTS_REQUIRE("CTS_G03_OIS_TELEMETRY_OFFLINE_AND_LIVE",
                ctrl.readTelemetry(&tel_live, 2000000ULL).ok() && tel_live.online &&
                    tel_live.chip_id == 0x0766U && tel_live.px == 320 && tel_live.py == -180 &&
                    tel_live.gx == 14 && tel_live.gy == -9 && tel_live.tick == 98765U);

    OisRawTelemetry tel_alias;
    CTS_REQUIRE("CTS_G03_OIS_TELEMETRY_OFFLINE_AND_LIVE",
                OisController::parseTelemetryText("px=-410 py=255 gx=-7 gy=11 tick=4444\n",
                                                  3000000ULL, &tel_alias)
                        .ok() &&
                    tel_alias.online && tel_alias.px == -410 && tel_alias.py == 255 &&
                    tel_alias.gx == -7 && tel_alias.gy == 11 && tel_alias.tick == 4444U);
    CTS_PASS("CTS_G03_OIS_TELEMETRY_OFFLINE_AND_LIVE");

    VideoEisConfig ecfg;
    ecfg.enable_ois_fusion = true;
    VideoEisPipeline eis_with_ois(ecfg);
    VideoEisPipeline eis_no_ois(ecfg);

    for (uint64_t i = 0; i < 6; ++i) {
        uint64_t ts = 1000000000ULL + i * 10000000ULL;
        ImuGyroSample g{ts, {0.02f, -0.015f, 0.005f}};
        eis_with_ois.pushGyroSample(g);
        eis_no_ois.pushGyroSample(g);
        writeTextFile(tmp.dir / "telemetry",
                      "id=0x0766 x=" + std::to_string(200 + static_cast<int>(i) * 180) +
                          " y=" + std::to_string(-150 - static_cast<int>(i) * 140) +
                          " gx=5 gy=-5 tick=" + std::to_string(100 + i) + "\n");
        CTS_REQUIRE("CTS_G04_OIS_POLL_AND_FEED_EIS",
                    ctrl.pollAndFeedEis(&eis_with_ois, ts).ok());
    }

    RollingShutterMesh mesh_ois;
    RollingShutterMesh mesh_raw;
    CTS_REQUIRE("CTS_G04_OIS_POLL_AND_FEED_EIS",
                eis_with_ois.computeFrameMesh(1010000000ULL, 10000000ULL, &mesh_ois).ok() &&
                    eis_no_ois.computeFrameMesh(1010000000ULL, 10000000ULL, &mesh_raw).ok());
    CTS_REQUIRE("CTS_G04_OIS_POLL_AND_FEED_EIS",
                eis_with_ois.computeFrameMesh(1035000000ULL, 10000000ULL, &mesh_ois).ok() &&
                    eis_no_ois.computeFrameMesh(1035000000ULL, 10000000ULL, &mesh_raw).ok());
    float max_h_diff = 0.0f;
    for (size_t s = 0; s < mesh_ois.homographies.size(); ++s) {
        for (size_t k = 0; k < 9; ++k) {
            max_h_diff = std::max(
                max_h_diff, std::abs(mesh_ois.homographies[s].m[k] - mesh_raw.homographies[s].m[k]));
        }
    }
    CTS_REQUIRE("CTS_G04_OIS_POLL_AND_FEED_EIS", max_h_diff > 1e-4f);
    CTS_PASS("CTS_G04_OIS_POLL_AND_FEED_EIS");
}

void runGroupHHallFlipAndNeonParity() {
    TempDirGuard tmp("hall_flip");
    auto hall_path = tmp.dir / "hall_position";

    {
        writeTextFile(hall_path, "1\n");
        int fds_r[2] = {-1, -1};
        CTS_REQUIRE("CTS_H01_HALL_INITIAL_STATE_REAR_AND_FRONT", ::pipe(fds_r) == 0);
        FlipSensorArbiter arb_r;
        auto mon_r = HallFlipMonitor::createWithFd(fds_r[0], hall_path.string(), &arb_r, {});
        CTS_REQUIRE("CTS_H01_HALL_INITIAL_STATE_REAR_AND_FRONT",
                    mon_r != nullptr && mon_r->activeCameraId() == "0" &&
                        arb_r.isCameraPresent("0") && !arb_r.isCameraPresent("1"));
        mon_r->stop();
        ::close(fds_r[1]);

        writeTextFile(hall_path, "0\n");
        int fds_f[2] = {-1, -1};
        CTS_REQUIRE("CTS_H01_HALL_INITIAL_STATE_REAR_AND_FRONT", ::pipe(fds_f) == 0);
        FlipSensorArbiter arb_f;
        auto mon_f = HallFlipMonitor::createWithFd(fds_f[0], hall_path.string(), &arb_f, {});
        CTS_REQUIRE("CTS_H01_HALL_INITIAL_STATE_REAR_AND_FRONT",
                    mon_f != nullptr && mon_f->activeCameraId() == "1" &&
                        !arb_f.isCameraPresent("0") && arb_f.isCameraPresent("1"));
        mon_f->stop();
        ::close(fds_f[1]);
        CTS_PASS("CTS_H01_HALL_INITIAL_STATE_REAR_AND_FRONT");
    }

    {
        writeTextFile(hall_path, "1\n");
        int fds[2] = {-1, -1};
        CTS_REQUIRE("CTS_H02_HALL_RAPID_FLIP_STRESS", ::pipe(fds) == 0);

        FlipSensorArbiter arbiter;
        std::mutex cb_mu;
        std::condition_variable cb_cv;
        struct EventLog {
            std::string cam;
            bool present;
        };
        std::vector<EventLog> presence_events;
        std::vector<std::string> leaving_events;
        size_t completed_flips = 0;

        HallFlipMonitor::Hooks hooks;
        hooks.on_camera_leaving = [&](const std::string& cam) {
            std::lock_guard<std::mutex> lock(cb_mu);
            leaving_events.push_back(cam);
        };
        hooks.on_presence_changed = [&](const std::string& cam, bool present) {
            std::lock_guard<std::mutex> lock(cb_mu);
            presence_events.push_back({cam, present});
            if (present) {
                ++completed_flips;
                cb_cv.notify_all();
            }
        };

        auto monitor = HallFlipMonitor::createWithFd(fds[0], hall_path.string(), &arbiter, hooks);
        CTS_REQUIRE("CTS_H02_HALL_RAPID_FLIP_STRESS",
                    monitor != nullptr && monitor->activeCameraId() == "0");

        std::atomic<bool> stress_stop{false};
        std::thread contender([&]() {
            while (!stress_stop.load(std::memory_order_acquire)) {
                if (arbiter.acquire("0")) {
                    arbiter.release("0");
                }
                if (arbiter.acquire("1")) {
                    arbiter.release("1");
                }
            }
        });

        constexpr size_t kFlips = 40;
        for (size_t i = 0; i < kFlips; ++i) {
            bool to_front = (i % 2U == 0U);
            const char* val = to_front ? "0\n" : "1\n";
            writeTextFile(hall_path, val);
            ssize_t wr = ::write(fds[1], val, 2);
            CTS_REQUIRE("CTS_H02_HALL_RAPID_FLIP_STRESS", wr == 2);

            std::unique_lock<std::mutex> lock(cb_mu);
            bool ok = cb_cv.wait_for(lock, std::chrono::seconds(2),
                                     [&]() { return completed_flips >= i + 1; });
            CTS_REQUIRE("CTS_H02_HALL_RAPID_FLIP_STRESS", ok);
        }

        stress_stop.store(true, std::memory_order_release);
        contender.join();
        monitor->stop();
        ::close(fds[1]);

        CTS_REQUIRE("CTS_H02_HALL_RAPID_FLIP_STRESS",
                    leaving_events.size() == kFlips && presence_events.size() == 1U + kFlips * 2U);
        CTS_REQUIRE("CTS_H02_HALL_RAPID_FLIP_STRESS",
                    presence_events[0].cam == "1" && !presence_events[0].present);
        for (size_t i = 0; i < kFlips; ++i) {
            std::string expected_going = (i % 2U == 0U) ? "0" : "1";
            std::string expected_coming = (i % 2U == 0U) ? "1" : "0";
            const auto& e_go = presence_events[1U + i * 2U];
            const auto& e_come = presence_events[2U + i * 2U];
            CTS_REQUIRE("CTS_H02_HALL_RAPID_FLIP_STRESS",
                        leaving_events[i] == expected_going && e_go.cam == expected_going &&
                            !e_go.present && e_come.cam == expected_coming && e_come.present);
        }
        CTS_PASS("CTS_H02_HALL_RAPID_FLIP_STRESS");
    }

    {
        FlipSensorArbiter arb;
        arb.setAbsentCameras({"1"});
        CTS_REQUIRE("CTS_H03_FLIP_ARBITER_EXCLUSION_AND_EVICTION",
                    !arb.acquire("1") && arb.acquire("0") && !arb.acquire("0"));
        arb.forceRelease("0");
        arb.setAbsentCameras({"0"});
        CTS_REQUIRE("CTS_H03_FLIP_ARBITER_EXCLUSION_AND_EVICTION",
                    arb.activeOwner().empty() && !arb.acquire("0") && arb.acquire("1"));
        arb.release("1");
        CTS_PASS("CTS_H03_FLIP_ARBITER_EXCLUSION_AND_EVICTION");
    }

    {
        constexpr uint32_t kW = 144;
        constexpr uint32_t kH = 32;
        constexpr uint32_t kRowPacked = (kW / 4U) * 5U;
        constexpr uint32_t kStride = kRowPacked + 24U;
        std::vector<uint8_t> packed(static_cast<size_t>(kStride) * kH, 0xA5U);
        for (uint32_t y = 0; y < kH; ++y) {
            for (uint32_t i = 0; i < kRowPacked; ++i) {
                packed[static_cast<size_t>(y) * kStride + i] =
                    static_cast<uint8_t>((y * 37U + i * 13U + 7U) & 0xFFU);
            }
        }
        std::vector<uint16_t> simd_px;
        std::vector<uint16_t> scalar_px;
        CTS_REQUIRE("CTS_H04_RAW10_NEON_SCALAR_EXACT",
                    unpackMipiRaw10(packed.data(), packed.size(), kW, kH, kStride, &simd_px).ok() &&
                        unpackMipiRaw10Scalar(packed.data(), packed.size(), kW, kH, kStride,
                                              &scalar_px)
                            .ok() &&
                        simd_px == scalar_px);
        CTS_PASS("CTS_H04_RAW10_NEON_SCALAR_EXACT");
    }

    {
        SensorProfile profile = createImx766MindOneProfile();
        RawImage raw = makeTexturedBayer(256, 192, profile);
        LinearIspPipeline isp;

        LinearIspConfig cfg_ref;
        cfg_ref.num_threads = 1;
        cfg_ref.force_scalar = true;
        cfg_ref.enable_lut = true;
        cfg_ref.lut = Lut3D::createIdentity(17);

        LinearIspConfig cfg_fast = cfg_ref;
        cfg_fast.num_threads = 4;
        cfg_fast.force_scalar = false;

        RgbImageU8 ref_srgb;
        RgbImageU8 fast_srgb;
        CTS_REQUIRE("CTS_H05_ISP_NEON_MT_PARITY_DELTA_E",
                    isp.process(raw, profile, cfg_ref, nullptr, &ref_srgb).ok() &&
                        isp.process(raw, profile, cfg_fast, nullptr, &fast_srgb).ok());

        int max_abs_diff = 0;
        double sum_de = 0.0;
        size_t npix = static_cast<size_t>(ref_srgb.width) * ref_srgb.height;
        for (size_t i = 0; i < npix; ++i) {
            size_t o = i * 3U;
            for (int c = 0; c < 3; ++c) {
                max_abs_diff = std::max(
                    max_abs_diff, std::abs(int(ref_srgb.rgb[o + c]) - int(fast_srgb.rgb[o + c])));
            }
            double l1 = 0.0, a1 = 0.0, b1 = 0.0;
            double l2 = 0.0, a2 = 0.0, b2 = 0.0;
            srgbToLab(ref_srgb.rgb[o + 0], ref_srgb.rgb[o + 1], ref_srgb.rgb[o + 2], &l1, &a1, &b1);
            srgbToLab(fast_srgb.rgb[o + 0], fast_srgb.rgb[o + 1], fast_srgb.rgb[o + 2], &l2, &a2,
                      &b2);
            sum_de += std::sqrt((l1 - l2) * (l1 - l2) + (a1 - a2) * (a1 - a2) +
                                (b1 - b2) * (b1 - b2));
        }
        double mean_de = sum_de / static_cast<double>(npix);
        CTS_REQUIRE("CTS_H05_ISP_NEON_MT_PARITY_DELTA_E", max_abs_diff <= 1 && mean_de < 0.05);
        CTS_PASS("CTS_H05_ISP_NEON_MT_PARITY_DELTA_E");
    }

    {
        SensorProfile profile = createImx766MindOneProfile();
        RawImage odd_raw = makeTexturedBayer(65, 49, profile);
        gpu::VulkanIspPipeline vk_pipe;
        LinearIspConfig cfg;
        cfg.num_threads = 2;
        RollingShutterMesh mesh;
        mesh.width = 64;
        mesh.height = 48;
        mesh.num_slices = 1;
        mesh.homographies = {Matrix3x3{}};
        Nv12Image odd_nv12;
        gpu::VideoGpuTimings vt{};
        CTS_REQUIRE("CTS_H06_ODD_DIM_VIDEO_AND_CONCURRENT_VK_INIT",
                    vk_pipe.processVideoFrame(odd_raw, profile, cfg, mesh, 64, 48, &odd_nv12, &vt)
                            .ok() &&
                        odd_nv12.valid() && !vt.used_gpu_device);

        gpu::VulkanIspPipeline shared_vk;
        RawImage even_raw = makeTexturedBayer(64, 48, profile);
        std::atomic<int> failures{0};
        std::vector<std::thread> workers;
        for (int t = 0; t < 4; ++t) {
            workers.emplace_back([&, t]() {
                for (int iter = 0; iter < 3; ++iter) {
                    if ((t + iter) % 2 == 0) {
                        RgbImageU8 out_srgb;
                        if (!shared_vk.process(even_raw, profile, cfg, nullptr, &out_srgb).ok() ||
                            !out_srgb.valid()) {
                            failures.fetch_add(1);
                        }
                        auto tim = shared_vk.lastTimings();
                        if (tim.total_ms < 0.0) {
                            failures.fetch_add(1);
                        }
                    } else {
                        Nv12Image nv;
                        if (!shared_vk
                                 .processVideoFrame(even_raw, profile, cfg, mesh, 64, 48, &nv)
                                 .ok() ||
                            !nv.valid()) {
                            failures.fetch_add(1);
                        }
                        auto di = shared_vk.deviceInfo();
                        (void)di.loaded_shader_count;
                    }
                }
            });
        }
        for (auto& th : workers) {
            th.join();
        }
        CTS_REQUIRE("CTS_H06_ODD_DIM_VIDEO_AND_CONCURRENT_VK_INIT", failures.load() == 0);
        CTS_PASS("CTS_H06_ODD_DIM_VIDEO_AND_CONCURRENT_VK_INIT");
    }
}

void runGroupIWaveG3Level3Compliance() {
    auto profile = createImx766MindOneProfile();
    auto synth = MtkIsp6sLegacyBackend::createSyntheticTransport(160, 120, 360);
    auto backend = std::make_shared<MtkIsp6sLegacyBackend>(LegacyMtkDevicePaths{}, synth);
    LogicalCameraInfo rear{"0", profile.sensor_id, false, 90, true};
    auto sess = std::make_shared<CameraSessionCore>(profile, rear, backend);
    CTS_REQUIRE("CTS_I01_MANUAL_FOCUS_AND_HONEST_EXPOSURE", sess->open().ok());
    std::vector<StreamConfig> streams = {
        {1, 160, 120, StreamFormat::Ycbcr420888, StreamUseCase::Preview, false, false},
        {2, 160, 120, StreamFormat::Blob, StreamUseCase::StillCapture, false, false},
    };
    CTS_REQUIRE("CTS_I01_MANUAL_FOCUS_AND_HONEST_EXPOSURE", sess->configureStreams(streams).ok());

    CaptureRequest mreq;
    mreq.frame_number = 1;
    mreq.af_mode = AfMode::Off;
    mreq.has_manual_focus_distance = true;
    mreq.manual_focus_distance = 5.0f;
    mreq.ae_off = true;
    mreq.manual_exposure_ns = 15000000ULL;
    mreq.manual_analog_gain = 3.0f;
    mreq.output_stream_ids = {1};
    CaptureResult mres;
    CTS_REQUIRE("CTS_I01_MANUAL_FOCUS_AND_HONEST_EXPOSURE",
                sess->processCaptureRequest(mreq, &mres).ok());
    CTS_REQUIRE("CTS_I01_MANUAL_FOCUS_AND_HONEST_EXPOSURE",
                std::fabs(mres.applied_focus_distance - 5.0f) < 0.05f &&
                    mres.applied_vcm_code > profile.vcm_gravity.infinity_code_horiz &&
                    mres.applied_exposure_ns == 15000000ULL &&
                    std::fabs(mres.applied_analog_gain - 3.0f) < 0.05f);
    CTS_PASS("CTS_I01_MANUAL_FOCUS_AND_HONEST_EXPOSURE");

    CaptureRequest cc_req;
    cc_req.frame_number = 2;
    cc_req.android_color_correction_mode = 0;
    cc_req.has_custom_color_transform = true;
    cc_req.custom_color_transform.m = {0.0f, 0.0f, 1.0f, 0.0f, 1.0f, 0.0f, 1.0f, 0.0f, 0.0f};
    cc_req.has_custom_color_gains = true;
    cc_req.custom_color_gains = {1.0f, 1.0f, 1.0f, 1.0f};
    cc_req.android_tonemap_mode = 0;
    cc_req.tonemap_curve_r = {0.0f, 1.0f, 1.0f, 0.0f};
    cc_req.tonemap_curve_g = {0.0f, 0.0f, 1.0f, 1.0f};
    cc_req.tonemap_curve_b = {0.0f, 0.0f, 1.0f, 0.5f};
    cc_req.android_noise_reduction_mode = 0;
    cc_req.android_edge_mode = 0;
    cc_req.output_stream_ids = {1};
    CaptureResult cc_res;
    CTS_REQUIRE("CTS_I02_MANUAL_TONEMAP_AND_COLOR_CORRECTION",
                sess->processCaptureRequest(cc_req, &cc_res).ok());
    CTS_REQUIRE("CTS_I02_MANUAL_TONEMAP_AND_COLOR_CORRECTION",
                cc_res.applied_tonemap_mode == 0U && cc_res.applied_color_correction_mode == 0U &&
                    std::fabs(cc_res.color_correction_transform.m[2] - 1.0f) < 1e-4f &&
                    std::fabs(cc_res.color_correction_gains[0] - 1.0f) < 1e-4f &&
                    !cc_res.outputs.empty() && cc_res.outputs[0].preview_or_still.valid());
    auto inv_m = evaluateIqMetrics(cc_res.outputs[0].preview_or_still);
    CTS_REQUIRE("CTS_I02_MANUAL_TONEMAP_AND_COLOR_CORRECTION",
                inv_m.mean_r > 120.0f && inv_m.mean_b < 140.0f &&
                    cc_res.applied_tonemap_curve_r == cc_req.tonemap_curve_r &&
                    cc_res.applied_tonemap_curve_g == cc_req.tonemap_curve_g &&
                    cc_res.applied_tonemap_curve_b == cc_req.tonemap_curve_b &&
                    mres.applied_tonemap_curve_r.size() == 34U);
    CTS_PASS("CTS_I02_MANUAL_TONEMAP_AND_COLOR_CORRECTION");

    {
        OpenThreeAEngine ta(profile);
        ThreeAInput pin;
        pin.af_mode = AfMode::Off;
        pin.current_exposure_ns = 1000000ULL;
        pin.current_analog_gain = 1.0f;
        pin.ae_precapture_start = true;
        pin.stats.cols = 16;
        pin.stats.rows = 12;
        pin.stats.linear_rgb.assign(192, {0.02f, 0.02f, 0.02f});
        pin.stats.sharpness.assign(192, 0.1f);
        pin.sof_boottime_ns = 1000000000ULL;
        auto pout0 = ta.process(pin);
        CTS_REQUIRE("CTS_I03_AE_PRECAPTURE_STATE_MACHINE",
                    pout0.ae_state == AeState::Precapture);
        pin.ae_precapture_start = false;
        AeState last_st = pout0.ae_state;
        for (int i = 1; i <= 6; ++i) {
            pin.sof_boottime_ns += 33333333ULL;
            last_st = ta.process(pin).ae_state;
            if (last_st == AeState::Converged) {
                break;
            }
        }
        CTS_REQUIRE("CTS_I03_AE_PRECAPTURE_STATE_MACHINE", last_st == AeState::Converged);

        pin.ae_precapture_start = true;
        pin.sof_boottime_ns += 33333333ULL;
        CTS_REQUIRE("CTS_I03_AE_PRECAPTURE_STATE_MACHINE",
                    ta.process(pin).ae_state == AeState::Precapture);
        pin.ae_precapture_start = false;
        pin.ae_precapture_cancel = true;
        pin.sof_boottime_ns += 33333333ULL;
        CTS_REQUIRE("CTS_I03_AE_PRECAPTURE_STATE_MACHINE",
                    ta.process(pin).ae_state != AeState::Precapture);
        CTS_PASS("CTS_I03_AE_PRECAPTURE_STATE_MACHINE");
    }

    CaptureRequest crop_req;
    crop_req.frame_number = 3;
    crop_req.android_capture_intent = 2;
    crop_req.ae_lock = true;
    crop_req.awb_lock = true;
    crop_req.target_fps_min = 30;
    crop_req.target_fps_max = 30;
    crop_req.has_zoom_ratio = true;
    crop_req.zoom_ratio = 1.0f;
    crop_req.has_scaler_crop_region = true;
    crop_req.scaler_crop_region = {1024, 768, 2048, 1536};
    crop_req.output_stream_ids = {1};
    CaptureResult crop_res;
    CTS_REQUIRE("CTS_I04_SCALER_CROP_AND_RESULT_ECHOES",
                sess->processCaptureRequest(crop_req, &crop_res).ok());
    const std::array<int32_t, 4> expected_crop = {1024, 768, 2048, 1536};
    const std::array<int32_t, 2> expected_fps = {30, 30};
    CTS_REQUIRE("CTS_I04_SCALER_CROP_AND_RESULT_ECHOES",
                std::fabs(crop_res.applied_zoom_ratio - 2.0f) < 0.05f &&
                    crop_res.applied_scaler_crop_region == expected_crop &&
                    crop_res.applied_capture_intent == 2U && crop_res.applied_ae_lock &&
                    crop_res.applied_awb_lock &&
                    crop_res.applied_ae_target_fps_range == expected_fps);
    CTS_PASS("CTS_I04_SCALER_CROP_AND_RESULT_ECHOES");
    sess->close();
}

void runGroupJWave1OpenStackQuality() {
    auto reg = SensorRegistry::createDefault();
    CameraProviderCore provider(reg);
    StaticCameraCharacteristics c0;
    CTS_REQUIRE("OPEN_J01_STREAM_LADDER_4K_AND_SQUARE",
                provider.getCharacteristics("0", &c0).ok());
    bool has_4k_impl = false;
    bool has_4k_yuv = false;
    bool has_4k_blob = false;
    bool has_sq_blob = false;
    std::set<std::tuple<uint32_t, uint32_t, uint32_t>> seen_streams;
    for (const auto& s : c0.default_streams) {
        auto key = std::make_tuple(static_cast<uint32_t>(s.format), s.width, s.height);
        CTS_REQUIRE("OPEN_J01_STREAM_LADDER_4K_AND_SQUARE", seen_streams.insert(key).second);
        if (s.width == 3840 && s.height == 2160) {
            if (s.format == StreamFormat::ImplementationDefined) has_4k_impl = true;
            if (s.format == StreamFormat::Ycbcr420888) has_4k_yuv = true;
            if (s.format == StreamFormat::Blob) has_4k_blob = true;
        }
        if (s.format == StreamFormat::Blob && s.width == 3072 && s.height == 3072) {
            has_sq_blob = true;
        }
    }
    CTS_REQUIRE("OPEN_J01_STREAM_LADDER_4K_AND_SQUARE",
                has_4k_impl && has_4k_yuv && has_4k_blob && has_sq_blob);
    CTS_PASS("OPEN_J01_STREAM_LADDER_4K_AND_SQUARE");

    {
        TileWorkerPool& p1 = TileWorkerPool::shared();
        TileWorkerPool& p2 = TileWorkerPool::shared();
        TileWorkerPool& bg = TileWorkerPool::sharedBackground();
        CTS_REQUIRE("OPEN_J02_SHARED_TILE_POOL", &p1 == &p2 && &p1 != &bg);
        std::atomic<uint64_t> sum{0};
        p1.parallelFor(0U, 64U, 8U, [&](uint32_t a, uint32_t b, uint32_t) {
            p1.parallelFor(a, b, 2U, [&](uint32_t x0, uint32_t x1, uint32_t) {
                for (uint32_t i = x0; i < x1; ++i) {
                    sum.fetch_add(i + 1U, std::memory_order_relaxed);
                }
            });
        });
        CTS_REQUIRE("OPEN_J02_SHARED_TILE_POOL", sum.load() == 64ULL * 65ULL / 2ULL);
        CTS_PASS("OPEN_J02_SHARED_TILE_POOL");
    }

    {
        SensorProfile profile = createImx766MindOneProfile();
        class CustomRawTransport : public IV4l2Transport {
          public:
            explicit CustomRawTransport(RawImage r) : raw_(std::move(r)) {}
            Status openDevices(const V4l2DevicePaths&) override { return Status::Ok(); }
            Status negotiateFormat(const SensorMode& mode, V4l2NegotiatedFormat* out) override {
                *out = V4l2CaptureBackend::computeFormatForMode(mode);
                return Status::Ok();
            }
            Status setStreaming(bool) override { return Status::Ok(); }
            Status pullFrame(const SensorProfile&, const SensorMode& mode, uint64_t seq,
                             CapturedFrame* out_frame) override {
                out_frame->sequence = seq;
                out_frame->sof_boottime_ns = 9000000000ULL + seq * 33333333ULL;
                out_frame->mode_id = mode.id;
                out_frame->vcm_code = 250;
                out_frame->exposure_ns = 10000000ULL;
                out_frame->analog_gain = 1.0f;
                out_frame->raw = raw_;
                return Status::Ok();
            }
            void closeDevices() override {}

          private:
            RawImage raw_;
        };

        RawImage circle_raw = makeUniformBayer(160, 120, profile, 0.05f);
        for (uint32_t y = 0; y < 120; ++y) {
            for (uint32_t x = 0; x < 160; ++x) {
                float dx = static_cast<float>(x) - 80.0f;
                float dy = static_cast<float>(y) - 60.0f;
                if (dx * dx + dy * dy <= 24.0f * 24.0f) {
                    uint8_t ch = cfaChannelAt(circle_raw.cfa, x, y);
                    float bl = circle_raw.black_level[ch];
                    circle_raw.pixels[static_cast<size_t>(y) * 160U + x] =
                        static_cast<uint16_t>(std::lround(bl + 0.70f * (circle_raw.white_level - bl)));
                }
            }
        }
        auto backend = std::make_shared<V4l2CaptureBackend>(
            V4l2DevicePaths{}, std::make_shared<CustomRawTransport>(circle_raw));
        LogicalCameraInfo rear{"0", profile.sensor_id, false, 90, true};
        auto vk = std::make_shared<gpu::VulkanIspPipeline>();
        auto sess = std::make_shared<CameraSessionCore>(profile, rear, backend, vk);
        CTS_REQUIRE("OPEN_J03_ASPECT_RATIO_CIRCLE_PRESERVATION", sess->open().ok());
        std::vector<StreamConfig> streams = {
            {1, 160, 90, StreamFormat::Ycbcr420888, StreamUseCase::Preview, false, false},
            {2, 120, 120, StreamFormat::Ycbcr420888, StreamUseCase::Preview, false, false},
        };
        CTS_REQUIRE("OPEN_J03_ASPECT_RATIO_CIRCLE_PRESERVATION",
                    sess->configureStreams(streams).ok());
        CaptureRequest req;
        req.frame_number = 1;
        req.ae_off = true;
        req.output_stream_ids = {1, 2};
        CaptureResult res;
        CTS_REQUIRE("OPEN_J03_ASPECT_RATIO_CIRCLE_PRESERVATION",
                    sess->processCaptureRequest(req, &res).ok() && res.outputs.size() == 2U);
        for (const auto& out : res.outputs) {
            CTS_REQUIRE("OPEN_J03_ASPECT_RATIO_CIRCLE_PRESERVATION", out.nv12.valid());
            uint32_t min_x = out.nv12.width;
            uint32_t max_x = 0;
            uint32_t min_y = out.nv12.height;
            uint32_t max_y = 0;
            for (uint32_t y = 0; y < out.nv12.height; ++y) {
                for (uint32_t x = 0; x < out.nv12.width; ++x) {
                    if (out.nv12.y_plane[static_cast<size_t>(y) * out.nv12.y_stride + x] > 140U) {
                        min_x = std::min(min_x, x);
                        max_x = std::max(max_x, x);
                        min_y = std::min(min_y, y);
                        max_y = std::max(max_y, y);
                    }
                }
            }
            CTS_REQUIRE("OPEN_J03_ASPECT_RATIO_CIRCLE_PRESERVATION",
                        max_x > min_x + 10U && max_y > min_y + 10U);
            float ratio = static_cast<float>(max_x - min_x) / static_cast<float>(max_y - min_y);
            CTS_REQUIRE("OPEN_J03_ASPECT_RATIO_CIRCLE_PRESERVATION",
                        ratio > 0.92f && ratio < 1.08f);
        }
        sess->close();
        CTS_PASS("OPEN_J03_ASPECT_RATIO_CIRCLE_PRESERVATION");

        RawImage quad_raw = makeUniformBayer(160, 120, profile, 0.01f);
        for (uint32_t y = 0; y < 60; ++y) {
            for (uint32_t x = 0; x < 80; ++x) {
                uint8_t ch = cfaChannelAt(quad_raw.cfa, x, y);
                float bl = quad_raw.black_level[ch];
                quad_raw.pixels[static_cast<size_t>(y) * 160U + x] =
                    static_cast<uint16_t>(std::lround(bl + 0.65f * (quad_raw.white_level - bl)));
            }
        }
        auto qbackend = std::make_shared<V4l2CaptureBackend>(
            V4l2DevicePaths{}, std::make_shared<CustomRawTransport>(quad_raw));
        auto qsess = std::make_shared<CameraSessionCore>(profile, rear, qbackend, vk);
        CTS_REQUIRE("OPEN_J04_OFF_CENTER_SCALER_CROP_REGION", qsess->open().ok());
        CTS_REQUIRE(
            "OPEN_J04_OFF_CENTER_SCALER_CROP_REGION",
            qsess->configureStreams(
                     {{1, 160, 120, StreamFormat::Ycbcr420888, StreamUseCase::Preview, false, false}})
                .ok());
        auto meanLumaForCrop = [&](std::array<int32_t, 4> crop, uint32_t fn) -> double {
            CaptureRequest cr;
            cr.frame_number = fn;
            cr.ae_off = true;
            cr.has_scaler_crop_region = true;
            cr.scaler_crop_region = crop;
            cr.output_stream_ids = {1};
            CaptureResult cres;
            CTS_REQUIRE("OPEN_J04_OFF_CENTER_SCALER_CROP_REGION",
                        qsess->processCaptureRequest(cr, &cres).ok() && !cres.outputs.empty());
            double s = 0.0;
            for (uint8_t v : cres.outputs[0].nv12.y_plane) s += v;
            return s / static_cast<double>(cres.outputs[0].nv12.y_plane.size());
        };
        double tl_mean = meanLumaForCrop({0, 0, 2048, 1536}, 1);
        double br_mean = meanLumaForCrop({2048, 1536, 2048, 1536}, 2);
        CTS_REQUIRE("OPEN_J04_OFF_CENTER_SCALER_CROP_REGION", tl_mean > 140.0 && br_mean < 65.0);
        qsess->close();
        CTS_PASS("OPEN_J04_OFF_CENTER_SCALER_CROP_REGION");

        RawImage stripe_raw = makeUniformBayer(128, 96, profile, 0.06f);
        for (uint32_t y = 0; y < 96; ++y) {
            for (uint32_t x = 0; x < 128; ++x) {
                float lv = (((x / 2U) & 1U) == 0U) ? 0.65f : 0.06f;
                uint8_t ch = cfaChannelAt(stripe_raw.cfa, x, y);
                float bl = stripe_raw.black_level[ch];
                stripe_raw.pixels[static_cast<size_t>(y) * 128U + x] =
                    static_cast<uint16_t>(std::lround(bl + lv * (stripe_raw.white_level - bl)));
            }
        }
        LinearIspConfig mhc_cfg;
        mhc_cfg.enable_auto_exposure = false;
        mhc_cfg.enable_lsc = false;
        mhc_cfg.wb_gains = {1.0f, 1.0f, 1.0f};
        RollingShutterMesh id_mesh;
        id_mesh.width = 128;
        id_mesh.height = 96;
        id_mesh.num_slices = 1;
        id_mesh.homographies = {Matrix3x3{}};
        Nv12Image mhc_nv12;
        CTS_REQUIRE(
            "OPEN_J05_VIDEO_MHC_FULL_RES_MODULATION",
            vk->processVideoFrame(stripe_raw, profile, mhc_cfg, id_mesh, 128, 96, &mhc_nv12).ok());
        uint8_t y_min = 255U;
        uint8_t y_max = 0U;
        for (uint32_t x = 16; x < 112; ++x) {
            uint8_t v = mhc_nv12.y_plane[48U * mhc_nv12.y_stride + x];
            y_min = std::min(y_min, v);
            y_max = std::max(y_max, v);
        }
        CTS_REQUIRE("OPEN_J05_VIDEO_MHC_FULL_RES_MODULATION", (y_max - y_min) > 120U);
        CTS_PASS("OPEN_J05_VIDEO_MHC_FULL_RES_MODULATION");

        auto evalAeOffY = [&](float lv) -> double {
            RawImage u = makeUniformBayer(128, 96, profile, lv);
            auto b = std::make_shared<V4l2CaptureBackend>(
                V4l2DevicePaths{}, std::make_shared<CustomRawTransport>(u));
            auto s = std::make_shared<CameraSessionCore>(profile, rear, b, vk);
            CTS_REQUIRE("OPEN_J06_AE_OFF_LINEARITY", s->open().ok());
            CTS_REQUIRE(
                "OPEN_J06_AE_OFF_LINEARITY",
                s->configureStreams(
                     {{1, 128, 96, StreamFormat::Ycbcr420888, StreamUseCase::Preview, false, false}})
                    .ok());
            CaptureRequest r;
            r.frame_number = 1;
            r.ae_off = true;
            r.android_ae_mode = 0;
            r.android_tonemap_mode = 1;
            r.output_stream_ids = {1};
            CaptureResult cr;
            CTS_REQUIRE("OPEN_J06_AE_OFF_LINEARITY",
                        s->processCaptureRequest(r, &cr).ok() && !cr.outputs.empty());
            s->close();
            return static_cast<double>(
                cr.outputs[0].nv12.y_plane[48U * cr.outputs[0].nv12.y_stride + 64U]);
        };
        double y_lo = evalAeOffY(0.10f);
        double y_hi = evalAeOffY(0.35f);
        CTS_REQUIRE("OPEN_J06_AE_OFF_LINEARITY", y_hi > y_lo + 45.0);
        CTS_PASS("OPEN_J06_AE_OFF_LINEARITY");

        {
            RawImage dual_raw = makeUniformBayer(160, 120, profile, 0.30f);
            auto dbackend = std::make_shared<V4l2CaptureBackend>(
                V4l2DevicePaths{}, std::make_shared<CustomRawTransport>(dual_raw));
            auto dsess = std::make_shared<CameraSessionCore>(profile, rear, dbackend, vk);
            dsess->setPreferNv12Preview(true);
            CTS_REQUIRE("OPEN_J07_DIRECT_YUV_SINK_AND_DUAL_STREAM_COLORIMETRY",
                        dsess->open().ok());
            std::vector<StreamConfig> dstreams = {
                {1, 160, 120, StreamFormat::Ycbcr420888, StreamUseCase::Preview, false, false},
                {2, 160, 90, StreamFormat::Ycbcr420888, StreamUseCase::VideoRecord, false, false},
            };
            CTS_REQUIRE("OPEN_J07_DIRECT_YUV_SINK_AND_DUAL_STREAM_COLORIMETRY",
                        dsess->configureStreams(dstreams).ok());
            uint32_t sink_calls = 0U;
            bool saw_preview = false;
            bool saw_video = false;
            CaptureRequest dreq;
            dreq.frame_number = 1;
            dreq.ae_off = true;
            dreq.output_stream_ids = {1, 2};
            dreq.direct_yuv_sink = [&](int32_t sid, const uint8_t* sy, const uint8_t* suv,
                                       uint32_t pitch, uint32_t w, uint32_t h) -> bool {
                if (!sy || !suv || pitch < w) {
                    return false;
                }
                ++sink_calls;
                if (sid == 1 && w == 160U && h == 120U && sy[60U * pitch + 80U] > 40U) {
                    saw_preview = true;
                }
                if (sid == 2 && w == 160U && h == 90U && sy[45U * pitch + 80U] > 40U) {
                    saw_video = true;
                }
                return true;
            };
            CaptureResult dres;
            CTS_REQUIRE("OPEN_J07_DIRECT_YUV_SINK_AND_DUAL_STREAM_COLORIMETRY",
                        dsess->processCaptureRequest(dreq, &dres).ok() && dres.outputs.size() == 2U);
            CTS_REQUIRE("OPEN_J07_DIRECT_YUV_SINK_AND_DUAL_STREAM_COLORIMETRY",
                        sink_calls == 2U && saw_preview && saw_video);
            for (const auto& out : dres.outputs) {
                CTS_REQUIRE("OPEN_J07_DIRECT_YUV_SINK_AND_DUAL_STREAM_COLORIMETRY",
                            out.written_direct && out.nv12.y_plane.empty() &&
                                out.nv12.uv_plane.empty());
                if (out.stream_id == 1) {
                    CTS_REQUIRE("OPEN_J07_DIRECT_YUV_SINK_AND_DUAL_STREAM_COLORIMETRY",
                                out.nv12.standard == YuvColorStandard::Bt601 &&
                                    out.nv12.range == YuvRange::Full);
                } else {
                    CTS_REQUIRE("OPEN_J07_DIRECT_YUV_SINK_AND_DUAL_STREAM_COLORIMETRY",
                                out.nv12.standard == YuvColorStandard::Bt709 &&
                                    out.nv12.range == YuvRange::Limited);
                }
            }
            dsess->close();
            CTS_PASS("OPEN_J07_DIRECT_YUV_SINK_AND_DUAL_STREAM_COLORIMETRY");
        }
    }
}

}

int main() {
    runGroupAStaticMetadata();
    runGroupBSensorLinearityAndNoise();
    runGroupCThreeAAndBracketing();
    runGroupDMultiStreamCapture();
    runGroupEJpegAndUltraHdr();
    runGroupFNv12Colorimetry();
    runGroupGOisControllerAndEis();
    runGroupHHallFlipAndNeonParity();
    runGroupIWaveG3Level3Compliance();
    runGroupJWave1OpenStackQuality();
    std::cout << "test_its_cts_contract: ALL PASSED (" << g_checks_passed << " checks)\n";
    return 0;
}
