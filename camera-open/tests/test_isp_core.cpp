/*
 * SPDX-FileCopyrightText: 2026 The LineageOS Project
 * SPDX-License-Identifier: Apache-2.0
 */

#include "mindone/cam/Imx766Profile.h"
#include "mindone/cam/IspPipeline.h"
#include "mindone/cam/RawUnpacker.h"

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <iostream>
#include <string>
#include <vector>

#define CHECK(expr)                                                                         \
    do {                                                                                    \
        if (!(expr)) {                                                                      \
            std::cerr << "CHECK failed at " << __FILE__ << ":" << __LINE__ << ": " #expr   \
                      << "\n";                                                              \
            std::abort();                                                                   \
        }                                                                                   \
    } while (0)

namespace fs = std::filesystem;

namespace {

void testRaw10RoundTrip() {
    constexpr uint32_t kW = 64;
    constexpr uint32_t kH = 32;
    std::vector<uint16_t> src(kW * kH);
    for (size_t i = 0; i < src.size(); ++i) {
        src[i] = static_cast<uint16_t>((i * 13 + 7) & 0x03FFU);
    }
    std::vector<uint8_t> packed;
    auto st = mindone::cam::packMipiRaw10(src.data(), kW, kH, &packed);
    CHECK(st.ok());
    CHECK(packed.size() == (kW / 4U) * 5U * kH);

    std::vector<uint16_t> unpacked;
    st = mindone::cam::unpackMipiRaw10(packed.data(), packed.size(), kW, kH, 0, &unpacked);
    CHECK(st.ok());
    CHECK(unpacked == src);

    std::vector<uint16_t> unpacked_scalar;
    st = mindone::cam::unpackMipiRaw10Scalar(packed.data(), packed.size(), kW, kH, 0,
                                             &unpacked_scalar);
    CHECK(st.ok());
    CHECK(unpacked == unpacked_scalar);

    for (uint32_t tw : {4U, 12U, 16U, 20U, 28U, 68U}) {
        constexpr uint32_t kTh = 7U;
        std::vector<uint16_t> ts(tw * kTh);
        for (size_t i = 0; i < ts.size(); ++i) {
            ts[i] = static_cast<uint16_t>((i * 97 + 31) & 0x03FFU);
        }
        std::vector<uint8_t> tp;
        CHECK(mindone::cam::packMipiRaw10(ts.data(), tw, kTh, &tp).ok());
        uint32_t packed_row = (tw / 4U) * 5U;
        uint32_t padded_stride = packed_row + 11U;
        std::vector<uint8_t> padded(static_cast<size_t>(padded_stride) * kTh, 0xA5U);
        for (uint32_t y = 0; y < kTh; ++y) {
            std::copy(tp.begin() + static_cast<ptrdiff_t>(y * packed_row),
                      tp.begin() + static_cast<ptrdiff_t>((y + 1U) * packed_row),
                      padded.begin() + static_cast<ptrdiff_t>(y * padded_stride));
        }
        std::vector<uint16_t> u_fast;
        std::vector<uint16_t> u_ref;
        CHECK(mindone::cam::unpackMipiRaw10(padded.data(), padded.size(), tw, kTh, padded_stride,
                                            &u_fast)
                  .ok());
        CHECK(mindone::cam::unpackMipiRaw10Scalar(padded.data(), padded.size(), tw, kTh,
                                                  padded_stride, &u_ref)
                  .ok());
        CHECK(u_fast == ts);
        CHECK(u_fast == u_ref);
    }
}

void testNeonMultiThreadParity() {
    auto profile = mindone::cam::createImx766MindOneProfile();
    mindone::cam::RawImage raw;
    raw.width = 192;
    raw.height = 144;
    raw.bit_depth = 10;
    raw.cfa = mindone::cam::CfaPattern::Rggb;
    raw.black_level = profile.black_level;
    raw.white_level = profile.white_level;
    raw.pixels.resize(static_cast<size_t>(raw.width) * raw.height);
    for (uint32_t y = 0; y < raw.height; ++y) {
        for (uint32_t x = 0; x < raw.width; ++x) {
            float fx = static_cast<float>(x) / static_cast<float>(raw.width);
            float fy = static_cast<float>(y) / static_cast<float>(raw.height);
            float wave = 0.5f + 0.35f * std::sin(fx * 18.0f) * std::cos(fy * 14.0f);
            if (x > 130 && y < 40) {
                wave = 0.99f;
            }
            uint16_t dn = static_cast<uint16_t>(
                std::clamp(std::lround(64.0f + wave * 950.0f), 0L, 1023L));
            raw.pixels[static_cast<size_t>(y) * raw.width + x] = dn;
        }
    }
    raw.pixels[static_cast<size_t>(60) * raw.width + 64] = 1023U;

    mindone::cam::LinearIspPipeline pipe;
    mindone::cam::LinearIspConfig ref_cfg;
    ref_cfg.num_threads = 1;
    ref_cfg.force_scalar = true;
    ref_cfg.enable_lut = true;
    ref_cfg.lut = mindone::cam::Lut3D::createIdentity(17);

    mindone::cam::LinearIspConfig fast_cfg = ref_cfg;
    fast_cfg.num_threads = 0;
    fast_cfg.force_scalar = false;

    mindone::cam::RgbImageU8 ref_srgb;
    mindone::cam::RgbImageU8 fast_srgb;
    CHECK(pipe.process(raw, profile, ref_cfg, nullptr, &ref_srgb).ok());
    CHECK(pipe.process(raw, profile, fast_cfg, nullptr, &fast_srgb).ok());
    CHECK(ref_srgb.rgb.size() == fast_srgb.rgb.size());

    int max_abs_diff = 0;
    double sum_abs = 0.0;
    for (size_t i = 0; i < ref_srgb.rgb.size(); ++i) {
        int d = std::abs(static_cast<int>(fast_srgb.rgb[i]) - static_cast<int>(ref_srgb.rgb[i]));
        if (d > max_abs_diff) {
            max_abs_diff = d;
        }
        sum_abs += static_cast<double>(d);
    }
    double mean_abs = sum_abs / static_cast<double>(ref_srgb.rgb.size());
    std::cout << "NEON+MT vs Scalar-1T parity: max_abs_diff=" << max_abs_diff
              << " mean_abs=" << mean_abs << "\n";
    CHECK(max_abs_diff <= 1);
    CHECK(mean_abs < 0.05);
}

void testImx766ProfileAndCcmInterpolation() {
    auto profile = mindone::cam::createImx766MindOneProfile();
    CHECK(profile.sensor_id == "sony_imx766_mindone");
    CHECK(profile.chip_id == 0x0766);
    CHECK(profile.i2c_addr_7bit == 0x10);
    CHECK(profile.vcm_gravity.i2c_addr_7bit == 0x0C);
    CHECK(profile.modes.size() == 5);
    CHECK(profile.findModeBySize(4096, 3072) != nullptr);
    CHECK(profile.findModeBySize(8192, 6144) != nullptr);
    CHECK(profile.findModeBySize(4096, 2304) != nullptr);
    CHECK(profile.findModeBySize(2048, 1152) != nullptr);
    CHECK(profile.default_lsc.valid());

    float center_lsc = profile.default_lsc.sample(0.5f, 0.5f, 0);
    float corner_lsc = profile.default_lsc.sample(0.0f, 0.0f, 0);
    CHECK(std::abs(center_lsc - 1.0f) < 0.02f);
    CHECK(corner_lsc > center_lsc && corner_lsc <= profile.default_lsc.max_gain_clamp);

    auto ccm_a = profile.interpolateCcm(2856.0f);
    auto ccm_mid = profile.interpolateCcm(4500.0f);
    auto ccm_d65 = profile.interpolateCcm(6500.0f);
    CHECK(std::abs(ccm_a.at(0, 0) - 1.380f) < 1e-3f);
    CHECK(std::abs(ccm_d65.at(0, 0) - 1.595f) < 1e-3f);
    CHECK(ccm_mid.at(0, 0) > 1.50f && ccm_mid.at(0, 0) < 1.65f);

    for (const auto& mat : {ccm_a, ccm_mid, ccm_d65}) {
        for (size_t r = 0; r < 3; ++r) {
            float row_sum = mat.at(r, 0) + mat.at(r, 1) + mat.at(r, 2);
            CHECK(std::abs(row_sum - 1.0f) < 0.02f);
        }
    }
}

void testLut3DIdentity() {
    auto lut = mindone::cam::Lut3D::createIdentity(17);
    CHECK(lut.valid());
    for (float r : {0.0f, 0.23f, 0.5f, 0.87f, 1.0f}) {
        for (float g : {0.0f, 0.31f, 0.64f, 1.0f}) {
            for (float b : {0.0f, 0.17f, 0.79f, 1.0f}) {
                auto out = lut.sampleTetrahedral({r, g, b});
                CHECK(std::abs(out.x - r) < 1e-4f);
                CHECK(std::abs(out.y - g) < 1e-4f);
                CHECK(std::abs(out.z - b) < 1e-4f);
            }
        }
    }
}

void testSyntheticIspAndDngRoundTrip() {
    auto profile = mindone::cam::createImx766MindOneProfile();
    mindone::cam::RawImage raw;
    raw.width = 128;
    raw.height = 96;
    raw.bit_depth = 10;
    raw.cfa = mindone::cam::CfaPattern::Rggb;
    raw.is_quad_bayer = false;
    raw.black_level = profile.black_level;
    raw.white_level = profile.white_level;
    raw.pixels.resize(static_cast<size_t>(raw.width) * raw.height);

    for (uint32_t y = 0; y < raw.height; ++y) {
        for (uint32_t x = 0; x < raw.width; ++x) {
            bool bright_half = x >= raw.width / 2;
            uint16_t base = bright_half ? 620U : 180U;
            raw.pixels[static_cast<size_t>(y) * raw.width + x] = base;
        }
    }
    raw.pixels[static_cast<size_t>(40) * raw.width + 32] = 1023U;

    std::error_code tec;
    fs::path tmp_dir = fs::temp_directory_path(tec);
    if (tec || tmp_dir.empty()) {
        tmp_dir = fs::current_path(tec);
    }
    std::string tmp_dng = (tmp_dir / "mindone_test_roundtrip.dng").string();
    mindone::cam::DngMetadata write_meta;
    write_meta.width = raw.width;
    write_meta.height = raw.height;
    write_meta.black_level = raw.black_level;
    write_meta.white_level = raw.white_level;
    write_meta.as_shot_neutral = {0.51f, 1.0f, 0.64f};
    write_meta.color_matrix1 = profile.dng_color_matrix1;
    write_meta.color_matrix2 = profile.dng_color_matrix2;
    write_meta.forward_matrix1 = profile.dng_forward_matrix1;
    write_meta.forward_matrix2 = profile.dng_forward_matrix2;

    auto st = mindone::cam::writeDngFile(tmp_dng, raw, write_meta);
    CHECK(st.ok());

    mindone::cam::RawImage reread;
    mindone::cam::DngMetadata read_meta;
    st = mindone::cam::readDngFile(tmp_dng, &reread, &read_meta);
    CHECK(st.ok());
    CHECK(reread.width == raw.width && reread.height == raw.height);
    CHECK(reread.pixels == raw.pixels);
    CHECK(read_meta.has_color_matrix1 && read_meta.has_as_shot_neutral);
    CHECK(std::abs(read_meta.color_matrix1.at(0, 0) - profile.dng_color_matrix1.at(0, 0)) < 1e-3f);
    std::remove(tmp_dng.c_str());

    mindone::cam::LinearIspPipeline pipe;
    mindone::cam::LinearIspConfig cfg;
    cfg.enable_lut = true;
    cfg.lut = mindone::cam::Lut3D::createIdentity(17);
    mindone::cam::RgbImageF32 lin;
    mindone::cam::RgbImageU8 srgb;
    st = pipe.process(raw, profile, cfg, &lin, &srgb);
    CHECK(st.ok());
    CHECK(lin.valid() && srgb.valid());

    auto metrics = mindone::cam::evaluateIqMetrics(srgb);
    CHECK(metrics.ee_overshoot_pct < 8.0f);
    CHECK(metrics.l_p95 > metrics.l_p5);
}

void testQuadBayerSnrShadowNoMaze() {
    auto profile = mindone::cam::createImx766MindOneProfile();
    mindone::cam::RawImage raw;
    raw.width = 128;
    raw.height = 128;
    raw.bit_depth = 10;
    raw.cfa = mindone::cam::CfaPattern::Rggb;
    raw.is_quad_bayer = true;
    raw.black_level = profile.black_level;
    raw.white_level = profile.white_level;
    raw.pixels.resize(static_cast<size_t>(raw.width) * raw.height);

    for (uint32_t y = 0; y < raw.height; ++y) {
        for (uint32_t x = 0; x < raw.width; ++x) {
            int32_t checker = ((x ^ y) & 1U) ? 8 : -8;
            raw.pixels[static_cast<size_t>(y) * raw.width + x] =
                static_cast<uint16_t>(92 + checker);
        }
    }

    mindone::cam::LinearIspPipeline pipe;
    mindone::cam::LinearIspConfig cfg;
    cfg.analog_gain = 4.0f;
    mindone::cam::RgbImageU8 srgb;
    auto st = pipe.process(raw, profile, cfg, nullptr, &srgb);
    CHECK(st.ok());
    auto metrics = mindone::cam::evaluateIqMetrics(srgb);
    CHECK(metrics.hf_mf_shadow_ratio < 0.75f);
}

void testHighlightSaturationNeutralAndP3() {
    auto profile = mindone::cam::createImx766MindOneProfile();
    mindone::cam::RawImage raw;
    raw.width = 64;
    raw.height = 64;
    raw.sensor_full_width = 4096;
    raw.sensor_full_height = 3072;
    raw.sensor_crop_x = 0;
    raw.sensor_crop_y = 0;
    raw.bit_depth = 10;
    raw.cfa = mindone::cam::CfaPattern::Rggb;
    raw.black_level = profile.black_level;
    raw.white_level = 1023.0f;
    raw.pixels.assign(64U * 64U, 1020U);

    mindone::cam::LinearIspPipeline pipe;
    mindone::cam::LinearIspConfig cfg;
    cfg.cct_kelvin = 6500.0f;
    cfg.wb_gains = {2.05f, 1.0f, 1.40f};
    mindone::cam::RgbImageU8 srgb;
    CHECK(pipe.process(raw, profile, cfg, nullptr, &srgb).ok());

    size_t mid = (32U * 64U + 32U) * 3U;
    int r = srgb.rgb[mid + 0];
    int g = srgb.rgb[mid + 1];
    int b = srgb.rgb[mid + 2];
    CHECK(r > 200 && g > 200 && b > 200);
    CHECK(std::abs(r - g) <= 4 && std::abs(r - b) <= 4);

    mindone::cam::RgbImageU8 p3;
    p3.width = 2;
    p3.height = 1;
    p3.rgb = {128, 128, 128, 200, 100, 50};
    mindone::cam::RgbImageU8 converted;
    CHECK(mindone::cam::convertDisplayP3ToSrgb(p3, &converted).ok());
    CHECK(std::abs(static_cast<int>(converted.rgb[0]) - 128) <= 1);
    CHECK(std::abs(static_cast<int>(converted.rgb[1]) - 128) <= 1);
    CHECK(std::abs(static_cast<int>(converted.rgb[2]) - 128) <= 1);
    CHECK(converted.rgb[3] > 200);
}

void testRealMindOneGoldenDngs() {
    const char* raw_dir_env = std::getenv("MINDONE_GOLDEN_RAW_DIR");
    if (!raw_dir_env || raw_dir_env[0] == '\0') {
        std::cout << "Skipping real Golden-DNG test (MINDONE_GOLDEN_RAW_DIR unset)\n";
        return;
    }
    const fs::path raw_dir(raw_dir_env);
    const std::string dng_12mp = (raw_dir / "2026-12-15-08-38-05-508.dng").string();
    const std::string dng_50mp = (raw_dir / "2026-12-15-08-37-57-182.dng").string();

    std::error_code ec1;
    std::error_code ec2;
    if (!fs::exists(dng_12mp, ec1) || ec1 || !fs::exists(dng_50mp, ec2) || ec2) {
        std::cout << "Skipping real Golden-DNG test (files not present on host)\n";
        return;
    }

    auto profile = mindone::cam::createImx766MindOneProfile();
    mindone::cam::LinearIspPipeline pipe;

    {
        mindone::cam::RawImage raw;
        mindone::cam::DngMetadata meta;
        auto st = mindone::cam::readDngCrop(dng_12mp, {1536, 1024, 512, 512}, &raw, &meta);
        CHECK(st.ok());
        CHECK(meta.width == 4096 && meta.height == 3072);
        CHECK(!raw.is_quad_bayer);
        CHECK(raw.width == 512 && raw.height == 512);
        CHECK(std::abs(meta.white_level - 1023.0f) < 1.0f);
        CHECK(meta.has_gain_map && meta.gain_map_width == 17 && meta.gain_map_height == 17);

        mindone::cam::LinearIspConfig cfg;
        cfg.custom_lsc.grid_w = meta.gain_map_width;
        cfg.custom_lsc.grid_h = meta.gain_map_height;
        cfg.custom_lsc.max_gain_clamp = 4.5f;
        cfg.custom_lsc.gains = meta.gain_map_gains;
        CHECK(cfg.custom_lsc.sample(0.0f, 0.0f, 0) > 3.0f);
        if (meta.has_as_shot_neutral && meta.as_shot_neutral[0] > 0.05f &&
            meta.as_shot_neutral[2] > 0.05f) {
            cfg.wb_gains = {(meta.as_shot_neutral[1] / meta.as_shot_neutral[0]) * 1.05f, 1.0f,
                            (meta.as_shot_neutral[1] / meta.as_shot_neutral[2]) * 0.90f};
        }
        mindone::cam::RgbImageU8 srgb;
        st = pipe.process(raw, profile, cfg, nullptr, &srgb);
        CHECK(st.ok());
        auto m = mindone::cam::evaluateIqMetrics(srgb);
        std::cout << "Golden 12.5MP DNG crop metrics: L_p5=" << m.l_p5 << " L_p50=" << m.l_p50
                  << " L_p95=" << m.l_p95 << " overshoot=" << m.ee_overshoot_pct
                  << "% hf_mf=" << m.hf_mf_shadow_ratio << " snr=" << m.snr_db << "dB\n";
        CHECK(m.ee_overshoot_pct < 8.0f);
        CHECK(m.l_p50 > 5.0f && m.l_p95 > m.l_p5);
    }

    {
        mindone::cam::RawImage raw;
        mindone::cam::DngMetadata meta;
        auto st = mindone::cam::readDngCrop(dng_50mp, {3584, 2560, 512, 512}, &raw, &meta);
        CHECK(st.ok());
        CHECK(meta.width == 8192 && meta.height == 6144);
        CHECK(!raw.is_quad_bayer);
        CHECK(raw.width == 512 && raw.height == 512);
        CHECK(meta.has_gain_map && meta.gain_map_width == 17 && meta.gain_map_height == 17);

        mindone::cam::LinearIspConfig cfg;
        cfg.analog_gain = 2.0f;
        cfg.custom_lsc.grid_w = meta.gain_map_width;
        cfg.custom_lsc.grid_h = meta.gain_map_height;
        cfg.custom_lsc.max_gain_clamp = 4.5f;
        cfg.custom_lsc.gains = meta.gain_map_gains;
        if (meta.has_as_shot_neutral && meta.as_shot_neutral[0] > 0.05f &&
            meta.as_shot_neutral[2] > 0.05f) {
            cfg.wb_gains = {(meta.as_shot_neutral[1] / meta.as_shot_neutral[0]) * 1.05f, 1.0f,
                            (meta.as_shot_neutral[1] / meta.as_shot_neutral[2]) * 0.90f};
        }
        mindone::cam::RgbImageU8 srgb;
        st = pipe.process(raw, profile, cfg, nullptr, &srgb);
        CHECK(st.ok());
        auto m = mindone::cam::evaluateIqMetrics(srgb);
        std::cout << "Golden 50MP DNG crop metrics: L_p5=" << m.l_p5 << " L_p50=" << m.l_p50
                  << " L_p95=" << m.l_p95 << " overshoot=" << m.ee_overshoot_pct
                  << "% hf_mf=" << m.hf_mf_shadow_ratio << " snr=" << m.snr_db << "dB\n";
        CHECK(m.ee_overshoot_pct < 8.0f);
        CHECK(m.hf_mf_shadow_ratio < 1.0f);
        CHECK(m.l_p95 > m.l_p5);
    }
}

}

int main() {
    testRaw10RoundTrip();
    testNeonMultiThreadParity();
    testImx766ProfileAndCcmInterpolation();
    testLut3DIdentity();
    testSyntheticIspAndDngRoundTrip();
    testQuadBayerSnrShadowNoMaze();
    testHighlightSaturationNeutralAndP3();
    testRealMindOneGoldenDngs();
    std::cout << "test_isp_core: ALL PASSED\n";
    return 0;
}
