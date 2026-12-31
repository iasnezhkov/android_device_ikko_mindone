/*
 * SPDX-FileCopyrightText: 2026 The LineageOS Project
 * SPDX-License-Identifier: Apache-2.0
 */

#include "mindone/cam/Imx766Profile.h"
#include "mindone/cam/IspPipeline.h"
#include "mindone/cam/JpegEncoder.h"
#include "mindone/cam/LookPreset.h"
#include "mindone/cam/MrawContainer.h"
#include "mindone/cam/RawUnpacker.h"
#include "mindone/cam/ThreeAEngine.h"
#include "mindone/cam/UltraHdrGainmap.h"
#include "mindone/cam/VideoEisPipeline.h"
#include "mindone/cam/WronskiMfsr.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <limits>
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

        std::vector<uint8_t> mtk_p;
        CHECK(mindone::cam::packMtkRaw10(ts.data(), tw, kTh, &mtk_p).ok());
        std::vector<uint16_t> mtk_u;
        CHECK(mindone::cam::unpackMtkRaw10(mtk_p.data(), mtk_p.size(), tw, kTh, 0, &mtk_u).ok());
        CHECK(mtk_u == ts);
    }
    const uint8_t mtk_sample[5] = {0x44U, 0x10U, 0x41U, 0x04U, 0x11U};
    std::vector<uint16_t> mtk_px;
    CHECK(mindone::cam::unpackMtkRaw10(mtk_sample, sizeof(mtk_sample), 4U, 1U, 5U, &mtk_px).ok());
    CHECK(mtk_px.size() == 4U && mtk_px[0] == 68U && mtk_px[1] == 68U && mtk_px[2] == 68U &&
          mtk_px[3] == 68U);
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

void testQuadBayerRowFpn8StripingRemoval() {
    auto profile = mindone::cam::createImx766MindOneProfile();
    auto buildStripedRaw = [&](float step_dn, uint32_t crop_y) {
        mindone::cam::RawImage raw;
        raw.width = 256;
        raw.height = 256;
        raw.sensor_full_width = 8192;
        raw.sensor_full_height = 6144;
        raw.sensor_crop_y = crop_y;
        raw.bit_depth = 10;
        raw.cfa = mindone::cam::CfaPattern::Rggb;
        raw.is_quad_bayer = true;
        raw.black_level = {64.0f, 64.0f, 64.0f, 64.0f};
        raw.white_level = 1023.0f;
        raw.pixels.resize(static_cast<size_t>(raw.width) * raw.height);
        uint32_t rng = 0x13579BDFU;
        for (uint32_t y = 0; y < raw.height; ++y) {
            const uint32_t phase = (crop_y + y) & 7U;
            const float ped = (phase < 4U) ? step_dn : 0.0f;
            for (uint32_t x = 0; x < raw.width; ++x) {
                rng = rng * 1664525U + 1013904223U;
                float u0 = static_cast<float>((rng >> 8) & 0xFFFFU) / 65536.0f;
                rng = rng * 1664525U + 1013904223U;
                float u1 = static_cast<float>((rng >> 8) & 0xFFFFU) / 65536.0f;
                float tri_noise = (u0 + u1 - 1.0f) * 2.5f;
                float val = 69.0f + ped + tri_noise;
                raw.pixels[static_cast<size_t>(y) * raw.width + x] =
                    static_cast<uint16_t>(std::clamp(std::round(val), 0.0f, 1023.0f));
            }
        }
        return raw;
    };

    auto rowMod8P2p = [](const mindone::cam::RgbImageU8& img) {
        double sum[8] = {};
        uint64_t cnt[8] = {};
        for (uint32_t y = 16; y + 16 < img.height; ++y) {
            uint32_t ph = y & 7U;
            for (uint32_t x = 16; x + 16 < img.width; ++x) {
                size_t idx = (static_cast<size_t>(y) * img.width + x) * 3U;
                double luma = 0.2126 * img.rgb[idx] + 0.7152 * img.rgb[idx + 1U] +
                              0.0722 * img.rgb[idx + 2U];
                sum[ph] += luma;
                cnt[ph] += 1ULL;
            }
        }
        double lo = 1e9;
        double hi = -1e9;
        for (int p = 0; p < 8; ++p) {
            double m = sum[p] / static_cast<double>(cnt[p]);
            lo = std::min(lo, m);
            hi = std::max(hi, m);
        }
        return hi - lo;
    };

    mindone::cam::LinearIspPipeline pipe;
    mindone::cam::LinearIspConfig cfg_on;
    cfg_on.analog_gain = 6.0f;
    cfg_on.enable_lsc = false;
    cfg_on.enable_dpc = false;
    cfg_on.enable_auto_exposure = false;
    cfg_on.enable_quad_row_fpn = true;

    mindone::cam::RawImage raw048 = buildStripedRaw(0.48f, 0U);
    auto est048 = mindone::cam::estimateQuadRowFpn8(raw048, profile.noise_model, cfg_on);
    for (int p = 0; p < 4; ++p) {
        CHECK(std::abs((est048[p] - est048[p + 4]) - 0.48f) < 0.08f);
        CHECK(std::abs(est048[p] + est048[p + 4]) < 1e-5f);
    }

    mindone::cam::RawImage raw10 = buildStripedRaw(1.0f, 0U);
    auto est10 = mindone::cam::estimateQuadRowFpn8(raw10, profile.noise_model, cfg_on);
    for (int p = 0; p < 4; ++p) {
        CHECK(std::abs((est10[p] - est10[p + 4]) - 1.0f) < 0.08f);
    }

    mindone::cam::LinearIspConfig cfg_off = cfg_on;
    cfg_off.enable_quad_row_fpn = false;
    mindone::cam::RgbImageU8 srgb_off;
    mindone::cam::RgbImageU8 srgb_on;
    CHECK(pipe.process(raw10, profile, cfg_off, nullptr, &srgb_off).ok());
    CHECK(pipe.process(raw10, profile, cfg_on, nullptr, &srgb_on).ok());
    const double p2p_off = rowMod8P2p(srgb_off);
    const double p2p_on = rowMod8P2p(srgb_on);
    CHECK(p2p_off > 3.0);
    CHECK(p2p_on < 0.45);
    CHECK(p2p_off / std::max(p2p_on, 1e-3) > 8.0);

    mindone::cam::RawImage raw_chart = buildStripedRaw(200.0f, 0U);
    auto est_chart = mindone::cam::estimateQuadRowFpn8(raw_chart, profile.noise_model, cfg_on);
    for (float v : est_chart) {
        CHECK(std::abs(v) < 1e-4f);
    }
}

void testQuadBayerDarkMazeAndDaylightSharpness() {
    auto profile = mindone::cam::createImx766MindOneProfile();
    mindone::cam::LinearIspPipeline pipe;

    {
        mindone::cam::RawImage dark;
        dark.width = 160;
        dark.height = 160;
        dark.bit_depth = 10;
        dark.cfa = mindone::cam::CfaPattern::Rggb;
        dark.is_quad_bayer = true;
        dark.black_level = {64.0f, 64.0f, 64.0f, 64.0f};
        dark.white_level = 1023.0f;
        dark.pixels.resize(static_cast<size_t>(dark.width) * dark.height);
        uint32_t rng = 0xCAFEBABEU;
        for (uint32_t y = 0; y < dark.height; ++y) {
            for (uint32_t x = 0; x < dark.width; ++x) {
                rng = rng * 1664525U + 1013904223U;
                int32_t n = static_cast<int32_t>((rng >> 20) & 0x1FU) - 16;
                int32_t v = std::clamp(88 + n, 0, 1023);
                dark.pixels[static_cast<size_t>(y) * dark.width + x] = static_cast<uint16_t>(v);
            }
        }
        mindone::cam::LinearIspConfig cfg;
        cfg.analog_gain = 5.0f;
        cfg.enable_lsc = false;
        cfg.enable_dpc = false;
        mindone::cam::RgbImageU8 srgb;
        CHECK(pipe.process(dark, profile, cfg, nullptr, &srgb).ok());
        auto metrics = mindone::cam::evaluateIqMetrics(srgb);
        CHECK(metrics.hf_mf_shadow_ratio < 0.65f);
    }

    {
        mindone::cam::RawImage bright;
        bright.width = 160;
        bright.height = 160;
        bright.bit_depth = 10;
        bright.cfa = mindone::cam::CfaPattern::Rggb;
        bright.is_quad_bayer = true;
        bright.black_level = {64.0f, 64.0f, 64.0f, 64.0f};
        bright.white_level = 1023.0f;
        bright.pixels.resize(static_cast<size_t>(bright.width) * bright.height);
        for (uint32_t y = 0; y < bright.height; ++y) {
            for (uint32_t x = 0; x < bright.width; ++x) {
                float edge_x = 80.0f + 0.125f * static_cast<float>(y);
                uint16_t val = (static_cast<float>(x) < edge_x) ? 260U : 720U;
                bright.pixels[static_cast<size_t>(y) * bright.width + x] = val;
            }
        }
        mindone::cam::LinearIspConfig cfg;
        cfg.analog_gain = 1.0f;
        cfg.enable_lsc = false;
        cfg.enable_dpc = false;
        cfg.enable_sharpen = false;
        mindone::cam::RgbImageF32 lin;
        CHECK(pipe.process(bright, profile, cfg, &lin, nullptr).ok());
        double max_grad = 0.0;
        for (uint32_t y = 32; y < 128; ++y) {
            for (uint32_t x = 70; x < 110; ++x) {
                size_t i0 = (static_cast<size_t>(y) * bright.width + x) * 3U;
                size_t i1 = (static_cast<size_t>(y) * bright.width + x + 1U) * 3U;
                double l0 = 0.2126 * lin.rgb[i0] + 0.7152 * lin.rgb[i0 + 1U] + 0.0722 * lin.rgb[i0 + 2U];
                double l1 = 0.2126 * lin.rgb[i1] + 0.7152 * lin.rgb[i1 + 1U] + 0.0722 * lin.rgb[i1 + 2U];
                max_grad = std::max(max_grad, std::abs(l1 - l0));
            }
        }
        CHECK(max_grad > 0.12);
    }
}

void testQuadBayerStripPhaseAlignment() {
    auto profile = mindone::cam::createImx766MindOneProfile();
    mindone::cam::RawImage full;
    full.width = 128;
    full.height = 136;
    full.sensor_full_width = 8192;
    full.sensor_full_height = 6144;
    full.sensor_crop_y = 0;
    full.bit_depth = 10;
    full.cfa = mindone::cam::CfaPattern::Rggb;
    full.is_quad_bayer = true;
    full.black_level = {64.0f, 64.0f, 64.0f, 64.0f};
    full.white_level = 1023.0f;
    full.pixels.resize(static_cast<size_t>(full.width) * full.height);
    for (uint32_t y = 0; y < full.height; ++y) {
        const uint16_t val = ((y & 7U) < 4U) ? 83U : 81U;
        for (uint32_t x = 0; x < full.width; ++x) {
            full.pixels[static_cast<size_t>(y) * full.width + x] = val;
        }
    }

    mindone::cam::RawImage strip = full;
    strip.height = 128;
    strip.sensor_crop_y = 4;
    strip.pixels.assign(full.pixels.begin() + static_cast<ptrdiff_t>(4U * full.width),
                        full.pixels.begin() + static_cast<ptrdiff_t>(132U * full.width));

    mindone::cam::LinearIspConfig cfg;
    cfg.analog_gain = 4.0f;
    cfg.enable_lsc = false;
    cfg.enable_dpc = false;
    cfg.enable_quad_row_fpn = true;

    auto est_full = mindone::cam::estimateQuadRowFpn8(full, profile.noise_model, cfg);
    auto est_strip = mindone::cam::estimateQuadRowFpn8(strip, profile.noise_model, cfg);
    for (int p = 0; p < 8; ++p) {
        CHECK(std::abs(est_full[p] - est_strip[p]) < 1e-4f);
    }

    mindone::cam::LinearIspPipeline pipe;
    mindone::cam::RgbImageF32 lin_full;
    mindone::cam::RgbImageF32 lin_strip;
    CHECK(pipe.process(full, profile, cfg, &lin_full, nullptr).ok());
    CHECK(pipe.process(strip, profile, cfg, &lin_strip, nullptr).ok());

    double max_diff = 0.0;
    for (uint32_t y = 16; y < 112; ++y) {
        for (uint32_t x = 16; x < 112; ++x) {
            size_t ifull = (static_cast<size_t>(y + 4U) * full.width + x) * 3U;
            size_t istrip = (static_cast<size_t>(y) * strip.width + x) * 3U;
            for (int c = 0; c < 3; ++c) {
                max_diff = std::max(max_diff,
                                    static_cast<double>(std::abs(lin_full.rgb[ifull + c] -
                                                                 lin_strip.rgb[istrip + c])));
            }
        }
    }
    CHECK(max_diff < 2e-3);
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

void testUnpackMtkRaw10NeonVsScalarBitExact() {
    for (uint32_t w : {4U, 8U, 12U, 16U, 20U, 32U, 36U, 64U, 68U, 128U, 260U}) {
        constexpr uint32_t kH = 9U;
        std::vector<uint16_t> src(static_cast<size_t>(w) * kH);
        for (size_t i = 0; i < src.size(); ++i) {
            src[i] = static_cast<uint16_t>((i * 251U + 17U) & 0x03FFU);
        }
        std::vector<uint8_t> packed;
        CHECK(mindone::cam::packMtkRaw10(src.data(), w, kH, &packed).ok());
        const uint32_t packed_row = (w / 4U) * 5U;
        const uint32_t stride = packed_row + 7U;
        std::vector<uint8_t> padded(static_cast<size_t>(stride) * kH, 0x5AU);
        for (uint32_t y = 0; y < kH; ++y) {
            std::memcpy(padded.data() + static_cast<size_t>(y) * stride,
                        packed.data() + static_cast<size_t>(y) * packed_row, packed_row);
        }
        std::vector<uint16_t> unpacked;
        CHECK(mindone::cam::unpackMtkRaw10(padded.data(), padded.size(), w, kH, stride, &unpacked)
                  .ok());
        CHECK(unpacked.size() == src.size());

        std::vector<uint16_t> scalar_ref(static_cast<size_t>(w) * kH, 0U);
        for (uint32_t y = 0; y < kH; ++y) {
            const uint8_t* row = padded.data() + static_cast<size_t>(y) * stride;
            uint16_t* dst = scalar_ref.data() + static_cast<size_t>(y) * w;
            for (uint32_t x = 0; x < w; x += 4U) {
                const uint8_t* b = row + (x / 4U) * 5U;
                const uint64_t v = static_cast<uint64_t>(b[0]) |
                                   (static_cast<uint64_t>(b[1]) << 8U) |
                                   (static_cast<uint64_t>(b[2]) << 16U) |
                                   (static_cast<uint64_t>(b[3]) << 24U) |
                                   (static_cast<uint64_t>(b[4]) << 32U);
                dst[x + 0U] = static_cast<uint16_t>(v & 0x3FFU);
                dst[x + 1U] = static_cast<uint16_t>((v >> 10U) & 0x3FFU);
                dst[x + 2U] = static_cast<uint16_t>((v >> 20U) & 0x3FFU);
                dst[x + 3U] = static_cast<uint16_t>((v >> 30U) & 0x3FFU);
            }
        }
        CHECK(unpacked == src);
        CHECK(unpacked == scalar_ref);
    }
    std::vector<uint16_t> bad_out;
    uint8_t tiny[4] = {0, 0, 0, 0};
    CHECK(!mindone::cam::unpackMtkRaw10(tiny, sizeof(tiny), 4U, 1U, 5U, &bad_out).ok());
}

struct MiniHuffDec {
    std::array<int32_t, 17> min_code{};
    std::array<int32_t, 17> max_code{};
    std::array<int32_t, 17> val_ptr{};
    std::vector<uint8_t> vals;

    void build(const uint8_t bits[16], const uint8_t* hvals, size_t nvals) {
        vals.assign(hvals, hvals + nvals);
        int32_t code = 0;
        int32_t idx = 0;
        for (int len = 1; len <= 16; ++len) {
            if (bits[len - 1] == 0U) {
                max_code[len] = -1;
                min_code[len] = 0;
                val_ptr[len] = 0;
            } else {
                val_ptr[len] = idx;
                min_code[len] = code;
                code += bits[len - 1];
                max_code[len] = code - 1;
                idx += bits[len - 1];
            }
            code <<= 1;
        }
    }
};

struct MiniBitReader {
    const uint8_t* data = nullptr;
    size_t len = 0;
    size_t pos = 0;
    uint32_t buf = 0;
    int cnt = 0;
    bool ok = true;

    int nextBit() {
        if (cnt == 0) {
            if (pos >= len) {
                ok = false;
                return 0;
            }
            uint8_t b = data[pos++];
            if (b == 0xFFU) {
                if (pos >= len || data[pos] != 0x00U) {
                    ok = false;
                    return 0;
                }
                ++pos;
            }
            buf = b;
            cnt = 8;
        }
        --cnt;
        return static_cast<int>((buf >> cnt) & 1U);
    }

    int readBits(int n) {
        int v = 0;
        for (int i = 0; i < n; ++i) {
            v = (v << 1) | nextBit();
        }
        return v;
    }

    int decodeHuff(const MiniHuffDec& tbl) {
        int32_t code = 0;
        for (int len = 1; len <= 16; ++len) {
            code = (code << 1) | nextBit();
            if (!ok) {
                return -1;
            }
            if (tbl.max_code[len] >= 0 && code <= tbl.max_code[len]) {
                int idx = tbl.val_ptr[len] + (code - tbl.min_code[len]);
                if (idx < 0 || static_cast<size_t>(idx) >= tbl.vals.size()) {
                    ok = false;
                    return -1;
                }
                return tbl.vals[static_cast<size_t>(idx)];
            }
        }
        ok = false;
        return -1;
    }

    bool consumeRestartMarker(uint32_t expected_rst) {
        cnt = 0;
        buf = 0;
        while (pos < len && data[pos] == 0xFFU && (pos + 1U < len && data[pos + 1U] == 0xFFU)) {
            ++pos;
        }
        if (pos + 1U >= len || data[pos] != 0xFFU ||
            data[pos + 1U] != static_cast<uint8_t>(0xD0U + (expected_rst & 7U))) {
            ok = false;
            return false;
        }
        pos += 2U;
        return true;
    }
};

bool decodeBaselineJpegMinimal(const std::vector<uint8_t>& jpeg, mindone::cam::RgbImageU8* out,
                               bool* out_saw_dri, uint32_t* out_rst_count) {
    static constexpr uint8_t kZz[64] = {
        0,  1,  8,  16, 9,  2,  3,  10, 17, 24, 32, 25, 18, 11, 4,  5,  12, 19, 26, 33, 40, 48,
        41, 34, 27, 20, 13, 6,  7,  14, 21, 28, 35, 42, 49, 56, 57, 50, 43, 36, 29, 22, 15, 23,
        30, 37, 44, 51, 58, 59, 52, 45, 38, 31, 39, 46, 53, 60, 61, 54, 47, 55, 62, 63,
    };
    if (jpeg.size() < 4U || jpeg[0] != 0xFFU || jpeg[1] != 0xD8U) {
        return false;
    }
    uint8_t qtbl[2][64] = {};
    MiniHuffDec dc_tbl[2];
    MiniHuffDec ac_tbl[2];
    uint32_t w = 0;
    uint32_t h = 0;
    bool sub420 = false;
    uint16_t dri = 0;
    if (out_saw_dri) *out_saw_dri = false;
    if (out_rst_count) *out_rst_count = 0U;

    size_t pos = 2U;
    size_t scan_start = 0U;
    while (pos + 3U < jpeg.size()) {
        if (jpeg[pos] != 0xFFU) {
            return false;
        }
        while (pos < jpeg.size() && jpeg[pos] == 0xFFU) ++pos;
        if (pos >= jpeg.size()) return false;
        uint8_t marker = jpeg[pos++];
        if (marker == 0xD9U) break;
        if (pos + 2U > jpeg.size()) return false;
        uint16_t seg_len = static_cast<uint16_t>((static_cast<uint16_t>(jpeg[pos]) << 8U) |
                                                 jpeg[pos + 1U]);
        if (seg_len < 2U || pos + seg_len > jpeg.size()) return false;
        const uint8_t* seg = jpeg.data() + pos + 2U;
        size_t plen = seg_len - 2U;
        if (marker == 0xDBU) {
            size_t o = 0;
            while (o + 65U <= plen) {
                uint8_t id = seg[o] & 0x0FU;
                if (id < 2U) {
                    std::memcpy(qtbl[id], seg + o + 1U, 64U);
                }
                o += 65U;
            }
        } else if (marker == 0xC0U && plen >= 15U) {
            h = (static_cast<uint32_t>(seg[1]) << 8U) | seg[2];
            w = (static_cast<uint32_t>(seg[3]) << 8U) | seg[4];
            sub420 = (seg[7] == 0x22U);
        } else if (marker == 0xC4U) {
            size_t o = 0;
            while (o + 17U <= plen) {
                uint8_t tc = (seg[o] >> 4U) & 1U;
                uint8_t th = seg[o] & 1U;
                size_t cnt = 0;
                for (int i = 0; i < 16; ++i) cnt += seg[o + 1U + i];
                if (o + 17U + cnt > plen) return false;
                if (tc == 0U) {
                    dc_tbl[th].build(seg + o + 1U, seg + o + 17U, cnt);
                } else {
                    ac_tbl[th].build(seg + o + 1U, seg + o + 17U, cnt);
                }
                o += 17U + cnt;
            }
        } else if (marker == 0xDDU && plen == 2U) {
            dri = static_cast<uint16_t>((static_cast<uint16_t>(seg[0]) << 8U) | seg[1]);
            if (out_saw_dri) *out_saw_dri = true;
        } else if (marker == 0xDAU) {
            scan_start = pos + seg_len;
            break;
        }
        pos += seg_len;
    }
    if (scan_start == 0U || w == 0U || h == 0U) {
        return false;
    }

    static const auto kCos = [] {
        std::array<std::array<float, 8>, 8> c{};
        constexpr double kPi = 3.14159265358979323846;
        for (size_t u = 0; u < 8; ++u) {
            double a = (u == 0) ? std::sqrt(1.0 / 8.0) : 0.5;
            for (size_t x = 0; x < 8; ++x) {
                c[u][x] = static_cast<float>(a * std::cos((2.0 * x + 1.0) * u * kPi / 16.0));
            }
        }
        return c;
    }();

    MiniBitReader br{jpeg.data(), jpeg.size(), scan_start, 0U, 0, true};
    auto decodeBlock = [&](int comp_tbl, int32_t* prev_dc, float pixels[64]) -> bool {
        float coeff[64] = {};
        int s = br.decodeHuff(dc_tbl[comp_tbl]);
        if (!br.ok || s < 0 || s > 11) return false;
        int diff = 0;
        if (s > 0) {
            int raw_b = br.readBits(s);
            diff = (raw_b < (1 << (s - 1))) ? (raw_b - ((1 << s) - 1)) : raw_b;
        }
        *prev_dc += diff;
        coeff[0] = static_cast<float>(*prev_dc) * static_cast<float>(qtbl[comp_tbl][0]);
        for (int k = 1; k < 64; ) {
            int rs = br.decodeHuff(ac_tbl[comp_tbl]);
            if (!br.ok || rs < 0) return false;
            if (rs == 0) break;
            int run = (rs >> 4) & 0x0F;
            int sz = rs & 0x0F;
            if (rs == 0xF0) {
                k += 16;
                continue;
            }
            k += run;
            if (k >= 64) return false;
            int v = 0;
            if (sz > 0) {
                int raw_b = br.readBits(sz);
                v = (raw_b < (1 << (sz - 1))) ? (raw_b - ((1 << sz) - 1)) : raw_b;
            }
            coeff[kZz[k]] = static_cast<float>(v) * static_cast<float>(qtbl[comp_tbl][k]);
            ++k;
        }
        float tmp[64];
        for (size_t r = 0; r < 8; ++r) {
            for (size_t x = 0; x < 8; ++x) {
                float sum = 0.0f;
                for (size_t u = 0; u < 8; ++u) sum += coeff[r * 8 + u] * kCos[u][x];
                tmp[r * 8 + x] = sum;
            }
        }
        for (size_t x = 0; x < 8; ++x) {
            for (size_t y = 0; y < 8; ++y) {
                float sum = 0.0f;
                for (size_t v = 0; v < 8; ++v) sum += tmp[v * 8 + x] * kCos[v][y];
                pixels[y * 8 + x] = std::clamp(sum + 128.0f, 0.0f, 255.0f);
            }
        }
        return br.ok;
    };

    out->width = w;
    out->height = h;
    out->rgb.assign(static_cast<size_t>(w) * h * 3U, 0U);
    const uint32_t mcu_step = sub420 ? 16U : 8U;
    const uint32_t mcu_cols = (w + mcu_step - 1U) / mcu_step;
    const uint32_t mcu_rows = (h + mcu_step - 1U) / mcu_step;
    const uint32_t total_mcus = mcu_cols * mcu_rows;
    int32_t dc_y = 0;
    int32_t dc_cb = 0;
    int32_t dc_cr = 0;
    uint32_t mcu_idx = 0U;
    uint32_t rst_idx = 0U;

    for (uint32_t my = 0; my < mcu_rows; ++my) {
        for (uint32_t mx = 0; mx < mcu_cols; ++mx) {
            float y_blk[4][64];
            float cb_blk[64];
            float cr_blk[64];
            if (sub420) {
                for (int q = 0; q < 4; ++q) {
                    if (!decodeBlock(0, &dc_y, y_blk[q])) return false;
                }
                if (!decodeBlock(1, &dc_cb, cb_blk)) return false;
                if (!decodeBlock(1, &dc_cr, cr_blk)) return false;
                for (uint32_t ly = 0; ly < 16U; ++ly) {
                    uint32_t py = my * 16U + ly;
                    if (py >= h) continue;
                    for (uint32_t lx = 0; lx < 16U; ++lx) {
                        uint32_t px = mx * 16U + lx;
                        if (px >= w) continue;
                        uint32_t q = ((ly >= 8U) ? 2U : 0U) + ((lx >= 8U) ? 1U : 0U);
                        float yv = y_blk[q][(ly & 7U) * 8U + (lx & 7U)];
                        float cb = cb_blk[(ly >> 1U) * 8U + (lx >> 1U)] - 128.0f;
                        float cr = cr_blk[(ly >> 1U) * 8U + (lx >> 1U)] - 128.0f;
                        size_t o = (static_cast<size_t>(py) * w + px) * 3U;
                        out->rgb[o + 0U] =
                            static_cast<uint8_t>(std::clamp(std::lround(yv + 1.402f * cr), 0L, 255L));
                        out->rgb[o + 1U] = static_cast<uint8_t>(std::clamp(
                            std::lround(yv - 0.344136f * cb - 0.714136f * cr), 0L, 255L));
                        out->rgb[o + 2U] =
                            static_cast<uint8_t>(std::clamp(std::lround(yv + 1.772f * cb), 0L, 255L));
                    }
                }
            } else {
                if (!decodeBlock(0, &dc_y, y_blk[0])) return false;
                if (!decodeBlock(1, &dc_cb, cb_blk)) return false;
                if (!decodeBlock(1, &dc_cr, cr_blk)) return false;
                for (uint32_t ly = 0; ly < 8U; ++ly) {
                    uint32_t py = my * 8U + ly;
                    if (py >= h) continue;
                    for (uint32_t lx = 0; lx < 8U; ++lx) {
                        uint32_t px = mx * 8U + lx;
                        if (px >= w) continue;
                        float yv = y_blk[0][ly * 8U + lx];
                        float cb = cb_blk[ly * 8U + lx] - 128.0f;
                        float cr = cr_blk[ly * 8U + lx] - 128.0f;
                        size_t o = (static_cast<size_t>(py) * w + px) * 3U;
                        out->rgb[o + 0U] =
                            static_cast<uint8_t>(std::clamp(std::lround(yv + 1.402f * cr), 0L, 255L));
                        out->rgb[o + 1U] = static_cast<uint8_t>(std::clamp(
                            std::lround(yv - 0.344136f * cb - 0.714136f * cr), 0L, 255L));
                        out->rgb[o + 2U] =
                            static_cast<uint8_t>(std::clamp(std::lround(yv + 1.772f * cb), 0L, 255L));
                    }
                }
            }
            ++mcu_idx;
            if (dri > 0U && (mcu_idx % dri) == 0U && mcu_idx < total_mcus) {
                if (!br.consumeRestartMarker(rst_idx)) {
                    return false;
                }
                ++rst_idx;
                dc_y = 0;
                dc_cb = 0;
                dc_cr = 0;
            }
        }
    }
    if (out_rst_count) *out_rst_count = rst_idx;
    return br.ok;
}

void testJpegAanDriDecodeAndPsnr() {
    auto makeScene = [](uint32_t w, uint32_t h) {
        mindone::cam::RgbImageU8 img;
        img.width = w;
        img.height = h;
        img.rgb.resize(static_cast<size_t>(w) * h * 3U);
        for (uint32_t y = 0; y < h; ++y) {
            for (uint32_t x = 0; x < w; ++x) {
                float fx = static_cast<float>(x) / static_cast<float>(w);
                float fy = static_cast<float>(y) / static_cast<float>(h);
                size_t o = (static_cast<size_t>(y) * w + x) * 3U;
                img.rgb[o + 0U] = static_cast<uint8_t>(std::clamp(
                    std::lround(128.0f + 70.0f * std::sin(fx * 19.0f) + 35.0f * std::cos(fy * 11.0f)),
                    0L, 255L));
                img.rgb[o + 1U] = static_cast<uint8_t>(std::clamp(
                    std::lround(120.0f + 60.0f * std::cos(fx * 13.0f + fy * 17.0f)), 0L, 255L));
                img.rgb[o + 2U] = static_cast<uint8_t>(std::clamp(
                    std::lround(115.0f + 80.0f * std::sin(fy * 23.0f - fx * 7.0f)), 0L, 255L));
            }
        }
        return img;
    };

    for (bool sub420 : {true, false}) {
        mindone::cam::RgbImageU8 img = makeScene(640U, 480U);
        mindone::cam::JpegEncodeOptions opts;
        opts.quality = 92;
        opts.subsample_420 = sub420;
        std::vector<uint8_t> jpeg;
        CHECK(mindone::cam::encodeBaselineJpeg(img, opts, &jpeg).ok());
        mindone::cam::ParsedJpegInfo info;
        CHECK(mindone::cam::inspectJpegContainer(jpeg, &info).ok());
        CHECK(info.valid && info.width == 640U && info.height == 480U);

        mindone::cam::RgbImageU8 decoded;
        bool saw_dri = false;
        uint32_t rst_cnt = 0U;
        CHECK(decodeBaselineJpegMinimal(jpeg, &decoded, &saw_dri, &rst_cnt));
        CHECK(saw_dri);
        CHECK(rst_cnt == (sub420 ? 29U : 59U));
        double mse = 0.0;
        for (size_t i = 0; i < img.rgb.size(); ++i) {
            double d = static_cast<double>(img.rgb[i]) - static_cast<double>(decoded.rgb[i]);
            mse += d * d;
        }
        mse /= static_cast<double>(img.rgb.size());
        double psnr = (mse < 1e-6) ? 99.0 : 10.0 * std::log10(255.0 * 255.0 / mse);
        CHECK(psnr > 38.0);
    }
}

void testJpegMpfWraparoundAndOversizedSegment() {
    mindone::cam::RgbImageU8 small;
    small.width = 32;
    small.height = 32;
    small.rgb.assign(32U * 32U * 3U, 128U);

    mindone::cam::JpegEncodeOptions huge_exif;
    huge_exif.quality = 85;
    huge_exif.include_exif = true;
    huge_exif.exif.software.assign(70000U, 'X');
    std::vector<uint8_t> jpeg;
    CHECK(mindone::cam::encodeBaselineJpeg(small, huge_exif, &jpeg).ok());
    mindone::cam::ParsedJpegInfo info;
    CHECK(mindone::cam::inspectJpegContainer(jpeg, &info).ok());
    CHECK(info.valid && !info.has_exif_app1);

    mindone::cam::JpegEncodeOptions clean_opts;
    clean_opts.include_exif = false;
    std::vector<uint8_t> base_jpeg;
    CHECK(mindone::cam::encodeBaselineJpeg(small, clean_opts, &base_jpeg).ok());

    auto injectMpfAndInspect = [&](const std::vector<uint8_t>& mpf_payload) {
        std::vector<uint8_t> crafted;
        crafted.push_back(0xFFU);
        crafted.push_back(0xD8U);
        crafted.push_back(0xFFU);
        crafted.push_back(0xE2U);
        uint16_t slen = static_cast<uint16_t>(mpf_payload.size() + 2U);
        crafted.push_back(static_cast<uint8_t>((slen >> 8U) & 0xFFU));
        crafted.push_back(static_cast<uint8_t>(slen & 0xFFU));
        crafted.insert(crafted.end(), mpf_payload.begin(), mpf_payload.end());
        crafted.insert(crafted.end(), base_jpeg.begin() + 2, base_jpeg.end());
        mindone::cam::ParsedJpegInfo pinfo;
        CHECK(mindone::cam::inspectJpegContainer(crafted, &pinfo).ok());
        CHECK(pinfo.has_mpf_app2);
        CHECK(!pinfo.gainmap_valid);
    };

    {
        std::vector<uint8_t> p = {'M', 'P', 'F', 0, 'M', 'M', 0x00, 0x2A, 0xFF, 0xFF, 0xFF, 0xFE};
        injectMpfAndInspect(p);
    }
    {
        std::vector<uint8_t> p = {
            'M', 'P', 'F', 0, 'M', 'M', 0x00, 0x2A, 0x00, 0x00, 0x00, 0x08,
            0x00, 0x02,
            0xB0, 0x01, 0x00, 0x04, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x02,
            0xB0, 0x02, 0x00, 0x07, 0x00, 0x00, 0x00, 0x20, 0xFF, 0xFF, 0xFF, 0xE0,
            0x00, 0x00, 0x00, 0x00,
        };
        injectMpfAndInspect(p);
    }
    {
        std::vector<uint8_t> p = {
            'M', 'P', 'F', 0, 'M', 'M', 0x00, 0x2A, 0x00, 0x00, 0x00, 0x08,
            0x00, 0x02,
            0xB0, 0x01, 0x00, 0x04, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x02,
            0xB0, 0x02, 0x00, 0x07, 0x00, 0x00, 0x00, 0x20, 0x00, 0x00, 0x00, 0x26,
            0x00, 0x00, 0x00, 0x00,
            0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x10, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
            0x00, 0x00, 0x00, 0x00, 0xFF, 0xFF, 0xFF, 0xF0, 0xFF, 0xFF, 0xFF, 0xF0, 0x00, 0x00, 0x00, 0x00,
        };
        injectMpfAndInspect(p);
    }
}

void testDngMrawLookPresetLut3dSecurityRejects() {
    std::error_code tec;
    fs::path tmp_dir = fs::temp_directory_path(tec) / "mindone_sec_test_dir";
    fs::remove_all(tmp_dir, tec);
    fs::create_directories(tmp_dir, tec);

    {
        fs::path bad_dng = tmp_dir / "huge_dims.dng";
        std::vector<uint8_t> dng;
        auto push16 = [&](uint16_t v) {
            dng.push_back(static_cast<uint8_t>(v & 0xFFU));
            dng.push_back(static_cast<uint8_t>((v >> 8U) & 0xFFU));
        };
        auto push32 = [&](uint32_t v) {
            dng.push_back(static_cast<uint8_t>(v & 0xFFU));
            dng.push_back(static_cast<uint8_t>((v >> 8U) & 0xFFU));
            dng.push_back(static_cast<uint8_t>((v >> 16U) & 0xFFU));
            dng.push_back(static_cast<uint8_t>((v >> 24U) & 0xFFU));
        };
        dng.push_back('I');
        dng.push_back('I');
        push16(42U);
        push32(8U);
        push16(4U);
        push16(256U); push16(4U); push32(1U); push32(65536U);
        push16(257U); push16(4U); push32(1U); push32(65536U);
        push16(258U); push16(3U); push32(1U); push32(16U);
        push16(273U); push16(4U); push32(1U); push32(64U);
        push32(0U);
        dng.resize(128U, 0U);
        std::ofstream f(bad_dng, std::ios::binary | std::ios::trunc);
        f.write(reinterpret_cast<const char*>(dng.data()), static_cast<std::streamsize>(dng.size()));
        f.close();
        mindone::cam::RawImage raw;
        mindone::cam::DngMetadata meta;
        CHECK(!mindone::cam::readDngFile(bad_dng.string(), &raw, &meta).ok());
    }

    {
        fs::path bad_mraw = tmp_dir / "huge_dims.mraw";
        std::ofstream f(bad_mraw, std::ios::binary | std::ios::trunc);
        const char magic[4] = {'M', 'R', 'A', 'W'};
        uint32_t ver = 1U;
        uint32_t nframes = 1U;
        uint32_t flags = 0U;
        uint32_t sid_len = 4U;
        f.write(magic, 4);
        f.write(reinterpret_cast<const char*>(&ver), 4);
        f.write(reinterpret_cast<const char*>(&nframes), 4);
        f.write(reinterpret_cast<const char*>(&flags), 4);
        f.write(reinterpret_cast<const char*>(&sid_len), 4);
        f.write("test", 4);
        uint64_t z64 = 0ULL;
        uint32_t z32 = 0U;
        uint16_t z16 = 0U;
        float one = 1.0f;
        mindone::cam::Vec3f zv{};
        uint32_t huge_dim = 32768U;
        uint8_t z8 = 0U;
        std::array<float, 4> bl = {64.0f, 64.0f, 64.0f, 64.0f};
        float wl = 1023.0f;
        f.write(reinterpret_cast<const char*>(&z64), 8);
        f.write(reinterpret_cast<const char*>(&z64), 8);
        f.write(reinterpret_cast<const char*>(&z32), 4);
        f.write(reinterpret_cast<const char*>(&z16), 2);
        f.write(reinterpret_cast<const char*>(&z64), 8);
        f.write(reinterpret_cast<const char*>(&one), 4);
        f.write(reinterpret_cast<const char*>(&one), 4);
        f.write(reinterpret_cast<const char*>(&zv), sizeof(zv));
        f.write(reinterpret_cast<const char*>(&zv), sizeof(zv));
        f.write(reinterpret_cast<const char*>(&one), 4);
        f.write(reinterpret_cast<const char*>(&one), 4);
        f.write(reinterpret_cast<const char*>(&huge_dim), 4);
        f.write(reinterpret_cast<const char*>(&huge_dim), 4);
        f.write(reinterpret_cast<const char*>(&huge_dim), 4);
        f.write(reinterpret_cast<const char*>(&huge_dim), 4);
        f.write(reinterpret_cast<const char*>(&z32), 4);
        f.write(reinterpret_cast<const char*>(&z32), 4);
        f.write(reinterpret_cast<const char*>(&z16), 2);
        f.write(reinterpret_cast<const char*>(&z8), 1);
        f.write(reinterpret_cast<const char*>(&z8), 1);
        f.write(reinterpret_cast<const char*>(&bl), sizeof(bl));
        f.write(reinterpret_cast<const char*>(&wl), 4);
        f.write(reinterpret_cast<const char*>(&z8), 1);
        f.write(reinterpret_cast<const char*>(&z64), 8);
        f.close();
        mindone::cam::MrawBurstContainer out_burst;
        CHECK(!mindone::cam::readMrawFile(bad_mraw.string(), &out_burst).ok());
    }

    {
        fs::path outside_lut = tmp_dir / "outside.cube";
        CHECK(mindone::cam::saveCubeLutFile(outside_lut.string(), "out",
                                            mindone::cam::Lut3D::createIdentity(4))
                  .ok());
        fs::path sub_dir = tmp_dir / "looks";
        fs::create_directories(sub_dir, tec);
        fs::path trav_json = sub_dir / "traversal.json";
        {
            std::ofstream ofs(trav_json);
            ofs << "{\"name\": \"bad\", \"lut_file\": \"../outside.cube\"}\n";
        }
        mindone::cam::LookPreset lp;
        CHECK(!mindone::cam::loadLookPresetJsonFile(trav_json.string(), &lp).ok());

        fs::path link_cube = sub_dir / "link.cube";
        fs::create_symlink(outside_lut, link_cube, tec);
        if (!tec) {
            fs::path link_json = sub_dir / "symlink.json";
            {
                std::ofstream ofs(link_json);
                ofs << "{\"name\": \"sym\", \"lut_file\": \"link.cube\"}\n";
            }
            CHECK(!mindone::cam::loadLookPresetJsonFile(link_json.string(), &lp).ok());
        }
    }

    {
        mindone::cam::Lut3D bad_lut;
        bad_lut.size = 66U;
        CHECK(!bad_lut.valid());
        bad_lut.size = 1U;
        bad_lut.table.assign(3U, 0.5f);
        CHECK(!bad_lut.valid());

        mindone::cam::Lut3D clamped_id = mindone::cam::Lut3D::createIdentity(200U);
        CHECK(clamped_id.valid() && clamped_id.size == 65U);

        fs::path bad_cube = tmp_dir / "huge.cube";
        {
            std::ofstream ofs(bad_cube);
            ofs << "LUT_3D_SIZE 1000\n0.0 0.0 0.0\n";
        }
        mindone::cam::Lut3D parsed;
        CHECK(!mindone::cam::Lut3D::loadCubeFile(bad_cube.string(), &parsed).ok());

        const float qnan = std::numeric_limits<float>::quiet_NaN();
        const float inf = std::numeric_limits<float>::infinity();
        auto id17 = mindone::cam::Lut3D::createIdentity(17U);
        auto res = id17.sampleTetrahedral({qnan, inf, -inf});
        CHECK(std::isfinite(res.x) && std::isfinite(res.y) && std::isfinite(res.z));
        CHECK(res.x >= 0.0f && res.x <= 1.0f);
        CHECK(res.y >= 0.0f && res.y <= 1.0f);
        CHECK(res.z >= 0.0f && res.z <= 1.0f);
    }

    fs::remove_all(tmp_dir, tec);
}

void testCasDetailNeonVsScalarParity() {
    auto profile = mindone::cam::createImx766MindOneProfile();
    mindone::cam::RawImage raw;
    raw.width = 256;
    raw.height = 192;
    raw.bit_depth = 10;
    raw.cfa = mindone::cam::CfaPattern::Rggb;
    raw.black_level = profile.black_level;
    raw.white_level = profile.white_level;
    raw.pixels.resize(static_cast<size_t>(raw.width) * raw.height);
    for (uint32_t y = 0; y < raw.height; ++y) {
        for (uint32_t x = 0; x < raw.width; ++x) {
            float fx = static_cast<float>(x) / static_cast<float>(raw.width);
            float fy = static_cast<float>(y) / static_cast<float>(raw.height);
            float v = 300.0f + 160.0f * std::sin(fx * 37.0f) * std::cos(fy * 29.0f);
            if (((x / 24U) + (y / 24U)) & 1U) v += 180.0f;
            raw.pixels[static_cast<size_t>(y) * raw.width + x] =
                static_cast<uint16_t>(std::clamp(std::lround(v), 64L, 1000L));
        }
    }

    mindone::cam::LinearIspPipeline pipe;
    mindone::cam::LinearIspConfig ref_cfg;
    ref_cfg.num_threads = 1;
    ref_cfg.force_scalar = true;
    ref_cfg.enable_sharpen = true;
    ref_cfg.cas_strength = 0.65f;
    ref_cfg.detail_boost = 0.25f;
    ref_cfg.analog_gain = 1.5f;

    mindone::cam::LinearIspConfig fast_cfg = ref_cfg;
    fast_cfg.num_threads = 0;
    fast_cfg.force_scalar = false;

    mindone::cam::RgbImageU8 ref_srgb;
    mindone::cam::RgbImageU8 fast_srgb;
    CHECK(pipe.process(raw, profile, ref_cfg, nullptr, &ref_srgb).ok());
    CHECK(pipe.process(raw, profile, fast_cfg, nullptr, &fast_srgb).ok());
    CHECK(ref_srgb.rgb.size() == fast_srgb.rgb.size());

    int max_abs = 0;
    double sum_abs = 0.0;
    for (size_t i = 0; i < ref_srgb.rgb.size(); ++i) {
        int d = std::abs(static_cast<int>(fast_srgb.rgb[i]) - static_cast<int>(ref_srgb.rgb[i]));
        if (d > max_abs) max_abs = d;
        sum_abs += static_cast<double>(d);
    }
    double mean_abs = sum_abs / static_cast<double>(ref_srgb.rgb.size());
    CHECK(max_abs <= 1);
    CHECK(mean_abs < 0.05);
}

void testNanResilienceCore() {
    const float qnan = std::numeric_limits<float>::quiet_NaN();
    const float inf = std::numeric_limits<float>::infinity();
    auto profile = mindone::cam::createImx766MindOneProfile();

    mindone::cam::RawImage raw;
    raw.width = 64;
    raw.height = 48;
    raw.bit_depth = 10;
    raw.cfa = mindone::cam::CfaPattern::Rggb;
    raw.black_level = profile.black_level;
    raw.white_level = profile.white_level;
    raw.pixels.assign(64U * 48U, 340U);

    {
        mindone::cam::LinearIspPipeline pipe;
        mindone::cam::LinearIspConfig cfg;
        cfg.cct_kelvin = qnan;
        cfg.wb_gains = {qnan, inf, -1.0f};
        cfg.analog_gain = qnan;
        cfg.exposure_ev_offset = qnan;
        cfg.cas_strength = qnan;
        cfg.detail_boost = inf;
        cfg.saturation = qnan;
        cfg.local_contrast_fine = qnan;
        cfg.local_contrast_mid = inf;
        cfg.chroma_nr_strength = qnan;
        cfg.luma_nr_strength = inf;
        mindone::cam::RgbImageF32 lin;
        mindone::cam::RgbImageU8 srgb;
        CHECK(pipe.process(raw, profile, cfg, &lin, &srgb).ok());
        CHECK(lin.valid() && srgb.valid());
        for (float v : lin.rgb) CHECK(std::isfinite(v));
    }

    {
        mindone::cam::OpenThreeAEngine three_a(profile);
        mindone::cam::ThreeAInput in;
        in.frame_number = 1;
        in.sof_boottime_ns = 1000000000ULL;
        in.current_exposure_ns = 10000000ULL;
        in.current_analog_gain = qnan;
        in.accel_mps2 = {qnan, inf, 0.0f};
        in.gyro_rps = {qnan, -inf, qnan};
        in.stats = mindone::cam::extractStatsGridFromRaw(raw, 8, 6);
        auto out = three_a.process(in);
        CHECK(std::isfinite(out.target_analog_gain) && out.target_analog_gain >= 1.0f);
        CHECK(std::isfinite(out.estimated_cct) && out.estimated_cct > 1000.0f);
        for (float g : out.wb_gains) CHECK(std::isfinite(g) && g > 0.0f);
    }

    {
        mindone::cam::VideoEisConfig ecfg;
        ecfg.frame_width = 64;
        ecfg.frame_height = 48;
        ecfg.focal_length_px = 64.0f;
        mindone::cam::VideoEisPipeline eis(ecfg);
        eis.pushGyroSample({1000000000ULL, {qnan, inf, -inf}});
        eis.pushGyroSample({1010000000ULL, {0.01f, -0.01f, 0.0f}});
        eis.pushOisSample({1005000000ULL, qnan, inf});
        mindone::cam::RollingShutterMesh mesh;
        CHECK(eis.computeFrameMesh(1010000000ULL, 10000000ULL, &mesh).ok());
        for (const auto& hmat : mesh.homographies) {
            for (float v : hmat.m) CHECK(std::isfinite(v));
        }
    }

    {
        mindone::cam::RgbImageF32 hdr;
        hdr.width = 32;
        hdr.height = 32;
        hdr.rgb.assign(32U * 32U * 3U, 0.5f);
        hdr.rgb[0] = qnan;
        hdr.rgb[1] = inf;
        hdr.rgb[2] = -inf;
        mindone::cam::RgbImageU8 sdr;
        sdr.width = 32;
        sdr.height = 32;
        sdr.rgb.assign(32U * 32U * 3U, 180U);
        mindone::cam::UltraHdrGainmapImage gm;
        CHECK(mindone::cam::generateUltraHdrGainmap(hdr, sdr, 2U, &gm).ok());
        CHECK(gm.valid());
        for (float v : gm.metadata.gain_map_min) CHECK(std::isfinite(v));
        for (float v : gm.metadata.gain_map_max) CHECK(std::isfinite(v));
    }

    {
        std::vector<mindone::cam::RawImage> burst(2, raw);
        mindone::cam::LinearIspConfig icfg;
        mindone::cam::WronskiMfsrConfig mcfg;
        mcfg.scale = 1.5f;
        mcfg.k_detail = qnan;
        mcfg.use_provided_shifts = true;
        mcfg.provided_shifts_px = {{0.0f, 0.0f}, {qnan, inf}};
        mindone::cam::WronskiMfsrResult mres;
        auto mst = mindone::cam::runWronskiMfsr(burst, profile, icfg, mcfg, &mres);
        if (mst.ok()) {
            for (float v : mres.linear_camera_rgb.rgb) CHECK(std::isfinite(v));
        }
    }
}

void testHighIsoWideCnrAndNoiseGatedYnr() {
    auto profile = mindone::cam::createImx766MindOneProfile();
    mindone::cam::RawImage raw;
    raw.width = 160;
    raw.height = 160;
    raw.sensor_full_width = 4096;
    raw.sensor_full_height = 3072;
    raw.bit_depth = 10;
    raw.cfa = mindone::cam::CfaPattern::Rggb;
    raw.black_level = {64.0f, 64.0f, 64.0f, 64.0f};
    raw.white_level = 1023.0f;
    raw.pixels.resize(static_cast<size_t>(raw.width) * raw.height);

    uint32_t rng = 0x51A7F00DU;
    for (uint32_t y = 0; y < raw.height; ++y) {
        for (uint32_t x = 0; x < raw.width; ++x) {
            const bool right_half = (x >= 112U);
            const float base = right_half ? 420.0f : 165.0f;
            const bool is_b = ((y & 1U) == 1U) && ((x & 1U) == 1U);
            const bool is_r = ((y & 1U) == 0U) && ((x & 1U) == 0U);
            const float blotch_b =
                (!right_half && is_b)
                    ? (14.0f * std::sin(static_cast<float>(x) * 0.45f) *
                       std::cos(static_cast<float>(y) * 0.45f))
                    : 0.0f;
            rng = rng * 1664525U + 1013904223U;
            const float u0 = static_cast<float>((rng >> 8) & 0xFFFFU) / 65536.0f;
            rng = rng * 1664525U + 1013904223U;
            const float u1 = static_cast<float>((rng >> 8) & 0xFFFFU) / 65536.0f;
            const float amp = is_b ? 14.0f : (is_r ? 10.0f : 9.0f);
            const float val = base + blotch_b + (u0 + u1 - 1.0f) * amp;
            raw.pixels[static_cast<size_t>(y) * raw.width + x] =
                static_cast<uint16_t>(std::clamp(std::round(val), 0.0f, 1023.0f));
        }
    }

    mindone::cam::LinearIspPipeline pipe;
    mindone::cam::LinearIspConfig cfg_nr;
    cfg_nr.analog_gain = 7.5f;
    cfg_nr.wb_gains = {1.65f, 1.0f, 3.80f};
    cfg_nr.cct_kelvin = 2900.0f;
    cfg_nr.enable_lsc = false;
    cfg_nr.enable_dpc = false;
    cfg_nr.enable_chroma_nr = true;
    cfg_nr.enable_luma_nr = true;

    mindone::cam::LinearIspConfig cfg_off = cfg_nr;
    cfg_off.enable_chroma_nr = false;
    cfg_off.enable_luma_nr = false;

    mindone::cam::RgbImageU8 img_nr;
    mindone::cam::RgbImageU8 img_off;
    CHECK(pipe.process(raw, profile, cfg_nr, nullptr, &img_nr).ok());
    CHECK(pipe.process(raw, profile, cfg_off, nullptr, &img_off).ok());

    auto measureStats = [](const mindone::cam::RgbImageU8& img, double* out_y_std,
                           double* out_cb_std, double* out_edge_grad) {
        double sum_y = 0.0;
        double sum_y2 = 0.0;
        double sum_cb = 0.0;
        double sum_cb2 = 0.0;
        uint64_t cnt = 0;
        for (uint32_t y = 24; y < 136; ++y) {
            for (uint32_t x = 24; x < 96; ++x) {
                const size_t i = (static_cast<size_t>(y) * img.width + x) * 3U;
                const double r = img.rgb[i + 0U];
                const double g = img.rgb[i + 1U];
                const double b = img.rgb[i + 2U];
                const double yv = 0.299 * r + 0.587 * g + 0.114 * b;
                const double cb = (b - yv) * 0.564;
                sum_y += yv;
                sum_y2 += yv * yv;
                sum_cb += cb;
                sum_cb2 += cb * cb;
                cnt++;
            }
        }
        const double inv = 1.0 / static_cast<double>(cnt);
        *out_y_std = std::sqrt(std::max(0.0, sum_y2 * inv - (sum_y * inv) * (sum_y * inv)));
        *out_cb_std = std::sqrt(std::max(0.0, sum_cb2 * inv - (sum_cb * inv) * (sum_cb * inv)));

        double edge_sum = 0.0;
        uint64_t ecnt = 0;
        for (uint32_t y = 24; y < 136; ++y) {
            double row_max = 0.0;
            for (uint32_t x = 108; x < 118; ++x) {
                const size_t i0 = (static_cast<size_t>(y) * img.width + x) * 3U;
                const size_t i1 = (static_cast<size_t>(y) * img.width + x + 1U) * 3U;
                const double y0 =
                    0.299 * img.rgb[i0] + 0.587 * img.rgb[i0 + 1U] + 0.114 * img.rgb[i0 + 2U];
                const double y1 =
                    0.299 * img.rgb[i1] + 0.587 * img.rgb[i1 + 1U] + 0.114 * img.rgb[i1 + 2U];
                row_max = std::max(row_max, std::abs(y1 - y0));
            }
            edge_sum += row_max;
            ecnt++;
        }
        *out_edge_grad = edge_sum / static_cast<double>(ecnt);
    };

    double y_std_nr = 0.0;
    double cb_std_nr = 0.0;
    double edge_nr = 0.0;
    double y_std_off = 0.0;
    double cb_std_off = 0.0;
    double edge_off = 0.0;
    measureStats(img_nr, &y_std_nr, &cb_std_nr, &edge_nr);
    measureStats(img_off, &y_std_off, &cb_std_off, &edge_off);
    CHECK(cb_std_nr < cb_std_off * 0.45);
    CHECK(y_std_nr < y_std_off * 0.78);
    CHECK(edge_nr > edge_off * 0.85);

    mindone::cam::LinearIspConfig cfg_day_on;
    cfg_day_on.analog_gain = 1.0f;
    cfg_day_on.enable_lsc = false;
    cfg_day_on.enable_chroma_nr = false;
    cfg_day_on.enable_luma_nr = true;
    mindone::cam::LinearIspConfig cfg_day_off = cfg_day_on;
    cfg_day_off.enable_luma_nr = false;
    mindone::cam::RgbImageU8 day_on;
    mindone::cam::RgbImageU8 day_off;
    CHECK(pipe.process(raw, profile, cfg_day_on, nullptr, &day_on).ok());
    CHECK(pipe.process(raw, profile, cfg_day_off, nullptr, &day_off).ok());
    CHECK(day_on.rgb == day_off.rgb);

    mindone::cam::LinearIspConfig cfg_lsc = cfg_nr;
    cfg_lsc.enable_lsc = true;
    mindone::cam::RgbImageU8 img_lsc;
    CHECK(pipe.process(raw, profile, cfg_lsc, nullptr, &img_lsc).ok());
    CHECK(img_lsc.valid());
}

void testSingleChannelHighlightHueAndSatLoGuard() {
    auto profile = mindone::cam::createImx766MindOneProfile();
    mindone::cam::LinearIspPipeline pipe;

    auto runPatch = [&](float r, float g, float b, bool force_scalar) -> std::array<uint8_t, 3> {
        constexpr uint32_t kW = 32U;
        constexpr uint32_t kH = 32U;
        mindone::cam::RgbImageF32 lin;
        lin.width = kW;
        lin.height = kH;
        lin.rgb.resize(static_cast<size_t>(kW) * kH * 3U);
        for (size_t i = 0; i < static_cast<size_t>(kW) * kH; ++i) {
            lin.rgb[i * 3U + 0U] = r;
            lin.rgb[i * 3U + 1U] = g;
            lin.rgb[i * 3U + 2U] = b;
        }
        std::vector<float> sat_mask(static_cast<size_t>(kW) * kH, 0.0f);
        mindone::cam::LinearIspConfig cfg;
        cfg.use_custom_ccm = true;
        cfg.custom_ccm = mindone::cam::Matrix3x3{};
        cfg.enable_auto_exposure = false;
        cfg.enable_local_contrast = false;
        cfg.enable_chroma_nr = false;
        cfg.enable_luma_nr = false;
        cfg.enable_rl_deconv = false;
        cfg.enable_sharpen = false;
        cfg.enable_ltm = true;
        cfg.saturation = 1.0f;
        cfg.shadow_lift = 0.0f;
        cfg.force_scalar = force_scalar;
        mindone::cam::RgbImageU8 out;
        CHECK(pipe.finishLinearRgb(lin, sat_mask, profile, cfg, nullptr, &out).ok());
        const size_t mid = (static_cast<size_t>(kH / 2U) * kW + (kW / 2U)) * 3U;
        return {out.rgb[mid + 0U], out.rgb[mid + 1U], out.rgb[mid + 2U]};
    };

    for (bool force_scalar : {true, false}) {
        const auto orange = runPatch(1.8f, 0.9f, 0.3f, force_scalar);
        CHECK(orange[0] > orange[1] + 15U);
        CHECK(orange[1] > orange[2] + 40U);
        CHECK(orange[0] - orange[2] > 80U);

        const auto green = runPatch(0.0f, 1.4f, 0.0f, force_scalar);
        CHECK(green[1] > green[0] + 150U);
        CHECK(green[1] > green[2] + 150U);

        const auto white = runPatch(1.5f, 1.5f, 1.5f, force_scalar);
        CHECK(white[0] >= 240U && white[1] >= 240U && white[2] >= 240U);
        CHECK(std::abs(static_cast<int>(white[0]) - static_cast<int>(white[1])) <= 2);
        CHECK(std::abs(static_cast<int>(white[1]) - static_cast<int>(white[2])) <= 2);
    }

    mindone::cam::RawImage raw;
    raw.width = 32U;
    raw.height = 32U;
    raw.sensor_full_width = 32U;
    raw.sensor_full_height = 32U;
    raw.bit_depth = 10U;
    raw.cfa = mindone::cam::CfaPattern::Rggb;
    raw.black_level = {64.0f, 64.0f, 64.0f, 64.0f};
    raw.white_level = 1023.0f;
    raw.pixels.assign(32U * 32U, 60U);
    mindone::cam::LinearIspConfig cfg_edge;
    cfg_edge.highlight_sat_threshold = 0.94f;
    cfg_edge.enable_lsc = false;
    cfg_edge.enable_dpc = false;
    mindone::cam::RgbImageU8 out_edge;
    CHECK(pipe.process(raw, profile, cfg_edge, nullptr, &out_edge).ok());
    CHECK(out_edge.valid());
}

}

int main() {
    testRaw10RoundTrip();
    testUnpackMtkRaw10NeonVsScalarBitExact();
    testNeonMultiThreadParity();
    testCasDetailNeonVsScalarParity();
    testImx766ProfileAndCcmInterpolation();
    testLut3DIdentity();
    testSyntheticIspAndDngRoundTrip();
    testQuadBayerSnrShadowNoMaze();
    testQuadBayerRowFpn8StripingRemoval();
    testQuadBayerDarkMazeAndDaylightSharpness();
    testQuadBayerStripPhaseAlignment();
    testHighlightSaturationNeutralAndP3();
    testJpegAanDriDecodeAndPsnr();
    testJpegMpfWraparoundAndOversizedSegment();
    testDngMrawLookPresetLut3dSecurityRejects();
    testNanResilienceCore();
    testHighIsoWideCnrAndNoiseGatedYnr();
    testSingleChannelHighlightHueAndSatLoGuard();
    testRealMindOneGoldenDngs();
    std::cout << "test_isp_core: ALL PASSED\n";
    return 0;
}
