/*
 * SPDX-FileCopyrightText: 2026 The LineageOS Project
 * SPDX-License-Identifier: Apache-2.0
 */

#include "mindone/cam/BurstAlignMerge.h"
#include "mindone/cam/Imx766Profile.h"
#include "mindone/cam/IspPipeline.h"
#include "mindone/cam/LookPreset.h"
#include "mindone/cam/MrawContainer.h"
#include "mindone/cam/RawUnpacker.h"
#include "mindone/cam/ThreeAEngine.h"
#include "mindone/cam/UltraHdrGainmap.h"
#include "mindone/cam/VideoEisPipeline.h"
#include "mindone/cam/WronskiMfsr.h"
#include "mindone/cam/YuvEncoder.h"
#include "mindone/cam/gpu/VulkanIspPipeline.h"
#include "mindone/cam/hal/CameraSessionCore.h"
#include "mindone/cam/hal/MtkIsp6sLegacyBackend.h"
#include "mindone/cam/hal/StaticMetadataBuilder.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <random>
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

using namespace mindone::cam;
using namespace mindone::cam::gpu;
using namespace mindone::cam::hal;

void testHasinoffHdrPlusSnrAndZeroGhosting() {
    auto profile = createImx766MindOneProfile();
    constexpr uint32_t kW = 128;
    constexpr uint32_t kH = 96;
    constexpr float kNoiseSigma = 18.0f;

    auto cleanScene = [](float x, float y) -> float {
        if (x >= 16.0f && x < 56.0f && y >= 16.0f && y < 56.0f) {
            return 420.0f;
        }
        float wave = 120.0f * std::sin(x * 0.14f) * std::cos(y * 0.11f);
        float edge = (x > 88.0f) ? 140.0f : 0.0f;
        return 360.0f + wave + edge;
    };

    std::array<std::array<int32_t, 2>, 4> shifts = {{{0, 0}, {4, -2}, {-2, 4}, {2, 2}}};
    std::mt19937 rng(42);
    std::normal_distribution<float> ndist(0.0f, kNoiseSigma);

    std::vector<RawImage> burst(4);
    for (size_t i = 0; i < 4; ++i) {
        RawImage& r = burst[i];
        r.width = kW;
        r.height = kH;
        r.bit_depth = 10;
        r.cfa = CfaPattern::Rggb;
        r.black_level = profile.black_level;
        r.white_level = profile.white_level;
        r.pixels.resize(static_cast<size_t>(kW) * kH);

        for (uint32_t y = 0; y < kH; ++y) {
            for (uint32_t x = 0; x < kW; ++x) {
                float sx = static_cast<float>(static_cast<int32_t>(x) - shifts[i][0]);
                float sy = static_cast<float>(static_cast<int32_t>(y) - shifts[i][1]);
                float val = cleanScene(sx, sy);
                if (i == 1 && x >= 76 && x < 92 && y >= 56 && y < 72) {
                    val = 940.0f;
                }
                if (i == 2 && x >= 78 && x < 94 && y >= 58 && y < 74) {
                    val = 940.0f;
                }
                val += ndist(rng);
                r.pixels[static_cast<size_t>(y) * kW + x] = static_cast<uint16_t>(
                    std::clamp(std::lround(val), 0L, static_cast<long>(r.white_level)));
            }
        }
    }

    BurstAlignConfig cfg;
    cfg.ref_frame_index = 0;
    cfg.analog_gain = 4.0f;
    cfg.wiener_c = 10.0f;
    cfg.pyramid_levels = 4;
    cfg.search_radius = 4;

    BurstMergeResult res;
    CHECK(mergeHdrPlusBurst(burst, profile, cfg, &res).ok());
    CHECK(res.merged_raw.valid());
    CHECK(res.reference_index == 0);
    CHECK(res.estimated_snr_gain_db >= 3.5f);

    auto measureFlatRms = [&](const RawImage& img) -> double {
        double sq = 0.0;
        uint64_t cnt = 0;
        for (uint32_t y = 22; y < 50; ++y) {
            for (uint32_t x = 22; x < 50; ++x) {
                double diff = static_cast<double>(img.pixels[static_cast<size_t>(y) * kW + x]) -
                              420.0;
                sq += diff * diff;
                cnt++;
            }
        }
        return std::sqrt(sq / static_cast<double>(cnt));
    };

    double ref_rms = measureFlatRms(burst[0]);
    double merged_rms = measureFlatRms(res.merged_raw);
    double measured_snr_gain_db = 20.0 * std::log10(ref_rms / std::max(merged_rms, 1e-3));

    double ghost_err = 0.0;
    uint64_t ghost_cnt = 0;
    for (uint32_t y = 60; y < 70; ++y) {
        for (uint32_t x = 78; x < 90; ++x) {
            double expected = cleanScene(static_cast<float>(x), static_cast<float>(y));
            double actual = static_cast<double>(res.merged_raw.pixels[static_cast<size_t>(y) * kW + x]);
            ghost_err += std::abs(actual - expected);
            ghost_cnt++;
        }
    }
    double mean_ghost_err = ghost_err / static_cast<double>(ghost_cnt);

    std::cout << "HDR+ 4-frame burst: ref_rms=" << ref_rms << " merged_rms=" << merged_rms
              << " measured_snr_gain=" << measured_snr_gain_db << " dB"
              << " est_snr_gain=" << res.estimated_snr_gain_db << " dB"
              << " moving_patch_err=" << mean_ghost_err << " DN\n";

    CHECK(measured_snr_gain_db >= 4.0);
    CHECK(mean_ghost_err < 25.0);
}

void testRealMindOneDngBurstHdrPlus() {
    const char* raw_dir_env = std::getenv("MINDONE_GOLDEN_RAW_DIR");
    if (!raw_dir_env || raw_dir_env[0] == '\0') {
        std::cout << "Skipping real DNG burst test (MINDONE_GOLDEN_RAW_DIR unset)\n";
        return;
    }
    const fs::path raw_dir(raw_dir_env);
    const std::array<std::string, 3> paths = {
        (raw_dir / "2026-12-15-08-38-05-508.dng").string(),
        (raw_dir / "2026-12-15-08-38-07-344.dng").string(),
        (raw_dir / "2026-12-15-08-38-10-023.dng").string(),
    };
    for (const auto& p : paths) {
        std::error_code ec;
        if (!fs::exists(p, ec) || ec) {
            std::cout << "Skipping real DNG burst test (files absent)\n";
            return;
        }
    }

    auto profile = createImx766MindOneProfile();
    std::vector<RawImage> burst(3);
    DngMetadata meta0;
    for (size_t i = 0; i < 3; ++i) {
        DngMetadata m;
        CHECK(readDngCrop(paths[i], {1536, 1024, 256, 256}, &burst[i], &m).ok());
        if (i == 0) meta0 = m;
    }

    BurstAlignConfig bcfg;
    bcfg.analog_gain = 2.0f;
    BurstMergeResult mres;
    CHECK(mergeHdrPlusBurst(burst, profile, bcfg, &mres).ok());
    CHECK(mres.merged_raw.valid());
    CHECK(mres.estimated_snr_gain_db >= 0.0f);

    LinearIspConfig icfg;
    if (meta0.has_gain_map) {
        icfg.custom_lsc.grid_w = meta0.gain_map_width;
        icfg.custom_lsc.grid_h = meta0.gain_map_height;
        icfg.custom_lsc.max_gain_clamp = 4.5f;
        icfg.custom_lsc.gains = meta0.gain_map_gains;
    }
    LinearIspPipeline pipe;
    RgbImageU8 single_srgb;
    RgbImageU8 merged_srgb;
    CHECK(pipe.process(burst[mres.reference_index], profile, icfg, nullptr, &single_srgb).ok());
    CHECK(pipe.process(mres.merged_raw, profile, icfg, nullptr, &merged_srgb).ok());
    auto sm = evaluateIqMetrics(single_srgb);
    auto mm = evaluateIqMetrics(merged_srgb);
    std::cout << "Real 3-DNG (2.5s apart) ghost-safe HDR+ crop: single_snr=" << sm.snr_db
              << "dB merged_snr=" << mm.snr_db << "dB est_gain=" << mres.estimated_snr_gain_db
              << "dB shift=" << mres.mean_abs_shift_px
              << "px ghost_rej=" << mres.ghost_rejection_fraction << "\n";
    CHECK(mm.ee_overshoot_pct < 6.0f);

    std::vector<RawImage> zsl_burst(4, burst[0]);
    std::mt19937 rng(1234);
    std::normal_distribution<float> nd(0.0f, 10.0f);
    for (size_t i = 1; i < 4; ++i) {
        int32_t sx = (i == 1) ? 2 : ((i == 2) ? -2 : 2);
        int32_t sy = (i == 1) ? 0 : ((i == 2) ? 2 : -2);
        auto& dst = zsl_burst[i];
        uint32_t w = dst.width;
        uint32_t h = dst.height;
        for (uint32_t y = 0; y < h; ++y) {
            int32_t ry = std::clamp(static_cast<int32_t>(y) - sy, 0, static_cast<int32_t>(h) - 1);
            for (uint32_t x = 0; x < w; ++x) {
                int32_t rx =
                    std::clamp(static_cast<int32_t>(x) - sx, 0, static_cast<int32_t>(w) - 1);
                float v = static_cast<float>(burst[0].pixels[static_cast<size_t>(ry) * w + rx]) +
                          nd(rng);
                dst.pixels[static_cast<size_t>(y) * w + x] = static_cast<uint16_t>(
                    std::clamp(std::lround(v), 0L, static_cast<long>(dst.white_level)));
            }
        }
    }
    BurstMergeResult zsl_res;
    bcfg.analog_gain = 4.0f;
    bcfg.ref_frame_index = 0;
    CHECK(mergeHdrPlusBurst(zsl_burst, profile, bcfg, &zsl_res).ok());
    std::cout << "Real-DNG-seeded 4-frame ZSL HDR+: est_snr_gain=" << zsl_res.estimated_snr_gain_db
              << "dB mean_shift=" << zsl_res.mean_abs_shift_px << "px\n";
    CHECK(zsl_res.estimated_snr_gain_db >= 4.0f);
}

void testWronski2xMfsrDetailRecovery() {
    auto profile = createImx766MindOneProfile();
    constexpr uint32_t kW = 64;
    constexpr uint32_t kH = 64;
    constexpr uint32_t kOutW = kW * 2;
    constexpr uint32_t kOutH = kH * 2;

    auto groundTruth = [](float x_in, float y_in) -> float {
        float dx = x_in - 32.0f;
        float dy = y_in - 32.0f;
        float r2 = dx * dx + dy * dy;
        float zone = 0.30f * std::cos(0.028f * r2);
        float slant = 0.16f * std::tanh((dx * 0.85f + dy * 0.52f) * 1.6f);
        return std::clamp(0.50f + zone + slant, 0.08f, 0.92f);
    };

    const std::array<std::array<float, 2>, 8> true_shifts = {{
        {0.00f, 0.00f},
        {0.50f, 0.00f},
        {0.00f, 0.50f},
        {0.50f, 0.50f},
        {0.25f, 0.75f},
        {0.75f, 0.25f},
        {-0.25f, 0.25f},
        {0.25f, -0.25f},
    }};

    std::vector<RawImage> burst(true_shifts.size());
    for (size_t i = 0; i < true_shifts.size(); ++i) {
        RawImage& r = burst[i];
        r.width = kW;
        r.height = kH;
        r.bit_depth = 10;
        r.cfa = CfaPattern::Rggb;
        r.black_level = profile.black_level;
        r.white_level = profile.white_level;
        r.pixels.resize(static_cast<size_t>(kW) * kH);
        float sx = true_shifts[i][0];
        float sy = true_shifts[i][1];
        for (uint32_t y = 0; y < kH; ++y) {
            for (uint32_t x = 0; x < kW; ++x) {
                float v = groundTruth(static_cast<float>(x) - sx, static_cast<float>(y) - sy);
                float dn = r.black_level[0] + v * (r.white_level - r.black_level[0]);
                r.pixels[static_cast<size_t>(y) * kW + x] = static_cast<uint16_t>(
                    std::clamp(std::lround(dn), 0L, static_cast<long>(r.white_level)));
            }
        }
    }

    LinearIspConfig icfg;
    icfg.enable_lsc = false;
    icfg.wb_gains = {1.0f, 1.0f, 1.0f};
    WronskiMfsrConfig mcfg;
    mcfg.scale = 2.0f;
    mcfg.ref_frame_index = 0;
    mcfg.lk_iterations = 8;

    WronskiMfsrResult mres;
    CHECK(runWronskiMfsr(burst, profile, icfg, mcfg, &mres).ok());
    CHECK(mres.linear_camera_rgb.width == kOutW && mres.linear_camera_rgb.height == kOutH);

    float max_shift_err = 0.0f;
    for (size_t i = 0; i < true_shifts.size(); ++i) {
        float ex = std::abs(mres.estimated_shifts_px[i][0] - true_shifts[i][0]);
        float ey = std::abs(mres.estimated_shifts_px[i][1] - true_shifts[i][1]);
        max_shift_err = std::max({max_shift_err, ex, ey});
    }

    LinearIspPipeline pipe;
    LinearIspConfig single_cfg = icfg;
    single_cfg.enable_dpc = false;
    single_cfg.enable_ltm = false;
    single_cfg.enable_local_contrast = false;
    single_cfg.enable_chroma_nr = false;
    single_cfg.enable_rl_deconv = false;
    single_cfg.enable_sharpen = false;
    single_cfg.saturation = 1.0f;
    RgbImageF32 single_lin;
    CHECK(pipe.process(burst[0], profile, single_cfg, &single_lin, nullptr).ok());

    double mfsr_sq = 0.0;
    double single_sq = 0.0;
    uint64_t cnt = 0;
    for (uint32_t oy = 12; oy < kOutH - 12; ++oy) {
        float fy = static_cast<float>(oy) * 0.5f;
        uint32_t y0 = static_cast<uint32_t>(fy);
        uint32_t y1 = std::min(y0 + 1U, kH - 1U);
        float ty = fy - static_cast<float>(y0);
        for (uint32_t ox = 12; ox < kOutW - 12; ++ox) {
            float fx = static_cast<float>(ox) * 0.5f;
            uint32_t x0 = static_cast<uint32_t>(fx);
            uint32_t x1 = std::min(x0 + 1U, kW - 1U);
            float tx = fx - static_cast<float>(x0);
            float gt = groundTruth(fx, fy);

            size_t oidx = (static_cast<size_t>(oy) * kOutW + ox) * 3U;
            float m_g = mres.linear_camera_rgb.rgb[oidx + 1];
            mfsr_sq += static_cast<double>((m_g - gt) * (m_g - gt));

            auto sg = [&](uint32_t ix, uint32_t iy) {
                return single_lin.rgb[(static_cast<size_t>(iy) * kW + ix) * 3U + 1];
            };
            float s_interp = (sg(x0, y0) * (1.0f - tx) + sg(x1, y0) * tx) * (1.0f - ty) +
                             (sg(x0, y1) * (1.0f - tx) + sg(x1, y1) * tx) * ty;
            single_sq += static_cast<double>((s_interp - gt) * (s_interp - gt));
            cnt++;
        }
    }
    double mfsr_rmse = std::sqrt(mfsr_sq / static_cast<double>(cnt));
    double single_rmse = std::sqrt(single_sq / static_cast<double>(cnt));

    RgbImageU8 developed;
    CHECK(developWronskiMfsrBurst(burst, profile, icfg, mcfg, nullptr, &developed).ok());
    CHECK(developed.width == kOutW && developed.height == kOutH);

    std::cout << "Wronski 2x MFSR: max_lk_err=" << max_shift_err << "px mfsr_rmse=" << mfsr_rmse
              << " single_1x_rmse=" << single_rmse << " mean_rob=" << mres.mean_robustness << "\n";
    CHECK(max_shift_err < 0.12f);
    CHECK(mfsr_rmse < single_rmse * 0.85);
}

void testRlDeconvSaturationAndHighlightNeutrality() {
    auto profile = createImx766MindOneProfile();
    RawImage raw;
    raw.width = 96;
    raw.height = 96;
    raw.sensor_full_width = 4096;
    raw.sensor_full_height = 3072;
    raw.sensor_crop_x = 0;
    raw.sensor_crop_y = 0;
    raw.bit_depth = 10;
    raw.cfa = CfaPattern::Rggb;
    raw.black_level = profile.black_level;
    raw.white_level = 1023.0f;
    raw.pixels.resize(96U * 96U);

    for (uint32_t y = 0; y < 96; ++y) {
        for (uint32_t x = 0; x < 96; ++x) {
            uint16_t v = 240U;
            if (y < 32) {
                v = 960U;
            } else {
                float ramp = std::clamp((static_cast<float>(x) - 46.0f) / 3.0f, 0.0f, 1.0f);
                v = static_cast<uint16_t>(180.0f + ramp * 340.0f);
            }
            raw.pixels[static_cast<size_t>(y) * 96U + x] = v;
        }
    }

    LinearIspPipeline pipe;
    LinearIspConfig base_cfg;
    base_cfg.enable_rl_deconv = false;
    base_cfg.enable_local_contrast = false;
    base_cfg.enable_sharpen = false;
    RgbImageU8 base_out;
    CHECK(pipe.process(raw, profile, base_cfg, nullptr, &base_out).ok());

    LinearIspConfig full_cfg;
    CHECK(std::abs(full_cfg.saturation - 1.10f) < 1e-4f);
    RgbImageU8 full_out;
    CHECK(pipe.process(raw, profile, full_cfg, nullptr, &full_out).ok());

    auto bm = evaluateIqMetrics(base_out);
    auto fm = evaluateIqMetrics(full_out);
    std::cout << "RL+DeepFusion polish: base_sharp=" << bm.edge_sharpness
              << " full_sharp=" << fm.edge_sharpness << " overshoot=" << fm.ee_overshoot_pct
              << "% hi_chroma_err=" << fm.highlight_chroma_err << "\n";
    CHECK(fm.edge_sharpness > bm.edge_sharpness);
    CHECK(fm.ee_overshoot_pct < 6.0f);
    CHECK(fm.highlight_chroma_err < 3.0f);

    RgbImageF32 magenta_wall;
    magenta_wall.width = 16;
    magenta_wall.height = 16;
    magenta_wall.rgb.resize(16U * 16U * 3U);
    for (size_t i = 0; i < 16U * 16U; ++i) {
        magenta_wall.rgb[i * 3 + 0] = 0.80f;
        magenta_wall.rgb[i * 3 + 1] = 0.68f;
        magenta_wall.rgb[i * 3 + 2] = 0.79f;
    }
    LinearIspConfig no_despill;
    no_despill.enable_ltm = false;
    no_despill.enable_local_contrast = false;
    no_despill.enable_rl_deconv = false;
    no_despill.enable_sharpen = false;
    no_despill.enable_highlight_magenta_despill = false;
    LinearIspConfig with_despill = no_despill;
    with_despill.enable_highlight_magenta_despill = true;

    RgbImageU8 raw_mag_srgb;
    RgbImageU8 clean_mag_srgb;
    CHECK(pipe.finishLinearRgb(magenta_wall, {}, profile, no_despill, nullptr, &raw_mag_srgb).ok());
    CHECK(
        pipe.finishLinearRgb(magenta_wall, {}, profile, with_despill, nullptr, &clean_mag_srgb).ok());
    size_t mid = (8U * 16U + 8U) * 3U;
    int mag_before = std::min(raw_mag_srgb.rgb[mid], raw_mag_srgb.rgb[mid + 2]) -
                     raw_mag_srgb.rgb[mid + 1];
    int mag_after = std::min(clean_mag_srgb.rgb[mid], clean_mag_srgb.rgb[mid + 2]) -
                    clean_mag_srgb.rgb[mid + 1];
    std::cout << "Bright-highlight L>190 magenta despill: before=" << mag_before
              << " after=" << mag_after << "\n";
    CHECK(mag_before > 10);
    CHECK(mag_after < mag_before / 2);
}

void testUltraHdrGainmapAndIso21496() {
    constexpr uint32_t kW = 64;
    constexpr uint32_t kH = 48;
    RgbImageF32 hdr;
    hdr.width = kW;
    hdr.height = kH;
    hdr.rgb.resize(static_cast<size_t>(kW) * kH * 3U);

    RgbImageU8 sdr;
    sdr.width = kW;
    sdr.height = kH;
    sdr.rgb.resize(static_cast<size_t>(kW) * kH * 3U);

    for (uint32_t y = 0; y < kH; ++y) {
        for (uint32_t x = 0; x < kW; ++x) {
            bool sun = (x >= 20 && x < 44 && y >= 12 && y < 36);
            float lin = sun ? 3.2f : 0.25f;
            float sdr_lin = std::min(lin, 1.0f);
            float enc = (sdr_lin <= 0.0031308f) ? (12.92f * sdr_lin)
                                                : (1.055f * std::pow(sdr_lin, 1.0f / 2.4f) - 0.055f);
            uint8_t u8 = static_cast<uint8_t>(std::lround(std::clamp(enc, 0.0f, 1.0f) * 255.0f));
            size_t idx = (static_cast<size_t>(y) * kW + x) * 3U;
            hdr.rgb[idx + 0] = lin;
            hdr.rgb[idx + 1] = lin;
            hdr.rgb[idx + 2] = lin;
            sdr.rgb[idx + 0] = u8;
            sdr.rgb[idx + 1] = u8;
            sdr.rgb[idx + 2] = u8;
        }
    }

    UltraHdrGainmapImage gmap;
    CHECK(generateUltraHdrGainmap(hdr, sdr, 4, &gmap).ok());
    CHECK(gmap.valid());
    CHECK(gmap.width == 16 && gmap.height == 12);
    CHECK(gmap.metadata.alternate_hdr_headroom > 1.5f);

    std::string xmp = serializeUltraHdrXmp(gmap.metadata);
    CHECK(xmp.find("hdrgm:GainMapMax") != std::string::npos);
    CHECK(xmp.find("hdrgm:HDRCapacityMax") != std::string::npos);

    auto bin = serializeIso21496Binary(gmap.metadata);
    UltraHdrMetadata parsed;
    CHECK(parseIso21496Binary(bin, &parsed).ok());
    CHECK(std::abs(parsed.gain_map_max[0] - gmap.metadata.gain_map_max[0]) < 1e-4f);
    CHECK(std::abs(parsed.alternate_hdr_headroom - gmap.metadata.alternate_hdr_headroom) < 1e-4f);

    RgbImageF32 recon;
    CHECK(reconstructHdrFromUltraHdr(sdr, gmap, gmap.metadata.alternate_hdr_headroom, &recon).ok());
    size_t sun_idx = (24U * kW + 32U) * 3U;
    size_t bg_idx = (4U * kW + 4U) * 3U;
    CHECK(recon.rgb[sun_idx] > 2.8f && recon.rgb[sun_idx] < 3.6f);
    CHECK(std::abs(recon.rgb[bg_idx] - 0.25f) < 0.04f);
}

void testVideoEisGyroOisRollingShutter() {
    VideoEisConfig cfg;
    cfg.frame_width = 1920;
    cfg.frame_height = 1080;
    cfg.focal_length_px = 1310.0f;
    cfg.row_slices = 16;
    cfg.readout_time_ns = 11500000ULL;
    cfg.smooth_alpha = 0.08f;
    cfg.crop_margin = 0.14f;

    VideoEisPipeline eis(cfg);
    constexpr uint64_t kGyroDtNs = 2500000ULL;
    constexpr uint64_t kFrameDtNs = 16666667ULL;

    double raw_jitter_sq = 0.0;
    double smooth_jitter_sq = 0.0;
    uint32_t sample_cnt = 0;

    uint64_t sim_end_ns = 2000000000ULL;
    for (uint64_t t = 0; t <= sim_end_ns; t += kGyroDtNs) {
        double ts = static_cast<double>(t) * 1e-9;
        float shake_w = static_cast<float>(0.35 * std::cos(2.0 * 3.14159265 * 3.5 * ts));
        eis.pushGyroSample({t, {shake_w, 0.05f, 0.0f}});
        float ois_comp = static_cast<float>(-0.006 * std::sin(2.0 * 3.14159265 * 3.5 * ts));
        eis.pushOisSample({t, 0.0f, ois_comp});
    }

    Quaternion prev_raw;
    Quaternion prev_smooth;
    bool has_prev = false;
    RollingShutterMesh last_mesh;

    for (uint64_t f = 2; f < 100; ++f) {
        uint64_t sof = f * kFrameDtNs;
        RollingShutterMesh mesh;
        CHECK(eis.computeFrameMesh(sof, 4000000ULL, &mesh).ok());
        CHECK(mesh.homographies.size() == 16);
        if (has_prev) {
            float dr = Quaternion::angleBetweenRad(prev_raw, mesh.raw_mid_orientation);
            float ds = Quaternion::angleBetweenRad(prev_smooth, mesh.smoothed_orientation);
            raw_jitter_sq += static_cast<double>(dr * dr);
            smooth_jitter_sq += static_cast<double>(ds * ds);
            sample_cnt++;
        }
        prev_raw = mesh.raw_mid_orientation;
        prev_smooth = mesh.smoothed_orientation;
        has_prev = true;
        last_mesh = mesh;
    }

    double raw_rms = std::sqrt(raw_jitter_sq / static_cast<double>(sample_cnt));
    double smooth_rms = std::sqrt(smooth_jitter_sq / static_cast<double>(sample_cnt));
    double reduction_pct = 100.0 * (1.0 - smooth_rms / std::max(raw_rms, 1e-6));
    std::cout << "Video EIS 1080p60: raw_step_rms=" << raw_rms << "rad smooth_step_rms="
              << smooth_rms << "rad jitter_reduction=" << reduction_pct << "%\n";
    CHECK(reduction_pct > 70.0);

    float h_diff = std::abs(last_mesh.homographies.front().m[5] -
                            last_mesh.homographies.back().m[5]);
    CHECK(h_diff > 1e-3f);

    RgbImageU8 src;
    src.width = 64;
    src.height = 48;
    src.rgb.assign(64U * 48U * 3U, 128U);
    RgbImageU8 warped;
    CHECK(VideoEisPipeline::warpFrameRgb(src, last_mesh, &warped).ok());
    CHECK(warped.valid());
}

void testVulkanRuntimeAndSpirvAssets() {
    VulkanIspConfig vk_cfg;
    std::string expected_shader_dir;
#if defined(MINDONE_SHADER_BUILD_DIR)
    vk_cfg.shader_search_dirs.insert(vk_cfg.shader_search_dirs.begin(), MINDONE_SHADER_BUILD_DIR);
    expected_shader_dir = MINDONE_SHADER_BUILD_DIR;
#endif
    if (const char* env_dir = std::getenv("MINDONE_SHADER_DIR"); env_dir && env_dir[0] != '\0') {
        vk_cfg.shader_search_dirs.insert(vk_cfg.shader_search_dirs.begin(), env_dir);
        expected_shader_dir = env_dir;
    }
    VulkanIspPipeline vk_pipe(vk_cfg);
    CHECK(vk_pipe.initialize().ok());
    std::cout << "Vulkan runtime probe: loader=" << (vk_pipe.deviceInfo().loader_found ? "yes" : "no")
              << " gpu_ready=" << (vk_pipe.deviceInfo().device_ready ? "yes" : "no")
              << " shaders_loaded=" << vk_pipe.loadedShaders().size() << "\n";
    if (!expected_shader_dir.empty()) {
        std::error_code ec;
        if (fs::exists(fs::path(expected_shader_dir) / "black_lsc.spv", ec) && !ec) {
            CHECK(vk_pipe.loadedShaders().size() == 8);
            for (const auto& s : vk_pipe.loadedShaders()) {
                CHECK(s.valid());
            }
        }
    }
    CHECK(vk_pipe.reloadShaders().ok());

    auto profile = createImx766MindOneProfile();
    RawImage raw;
    raw.width = 64;
    raw.height = 48;
    raw.black_level = profile.black_level;
    raw.white_level = profile.white_level;
    raw.pixels.assign(64U * 48U, 360U);

    LinearIspConfig icfg;
    RgbImageF32 lin;
    RgbImageU8 srgb;
    CHECK(vk_pipe.process(raw, profile, icfg, &lin, &srgb).ok());
    CHECK(lin.valid() && srgb.valid());
    const VulkanPassTimings& vt = vk_pipe.lastTimings();
    CHECK(vt.total_ms >= 0.0);
    CHECK(vt.verified_shaders == vk_pipe.deviceInfo().loaded_shader_count);
    CHECK(vt.used_gpu_device == !vk_pipe.deviceInfo().using_cpu_fallback);

    vk_pipe.shutdown();
    CHECK(vk_pipe.initialize().ok());
    RgbImageU8 srgb2;
    CHECK(vk_pipe.process(raw, profile, icfg, nullptr, &srgb2).ok());
    CHECK(srgb2.valid() && srgb2.rgb == srgb.rgb);

    VulkanIspConfig cpu_only_cfg = vk_cfg;
    cpu_only_cfg.force_cpu_fallback = true;
    VulkanIspPipeline cpu_vk(cpu_only_cfg);
    CHECK(cpu_vk.initialize().ok());
    CHECK(cpu_vk.deviceInfo().using_cpu_fallback);
    RgbImageU8 srgb_cpu_vk;
    CHECK(cpu_vk.process(raw, profile, icfg, nullptr, &srgb_cpu_vk).ok());
    CHECK(!cpu_vk.lastTimings().used_gpu_device);
    CHECK(srgb_cpu_vk.valid());

    RawImage tex_raw = raw;
    for (uint32_t y = 0; y < tex_raw.height; ++y) {
        for (uint32_t x = 0; x < tex_raw.width; ++x) {
            float u = static_cast<float>(x) / static_cast<float>(tex_raw.width);
            float v = static_cast<float>(y) / static_cast<float>(tex_raw.height);
            float wave = 0.5f + 0.35f * std::sin(u * 12.0f) * std::cos(v * 9.0f);
            uint16_t dn = static_cast<uint16_t>(120.0f + wave * 600.0f);
            tex_raw.pixels[static_cast<size_t>(y) * tex_raw.width + x] = dn;
        }
    }

    VideoEisConfig ecfg;
    ecfg.frame_width = 64;
    ecfg.frame_height = 48;
    ecfg.focal_length_px = 48.0f;
    ecfg.row_slices = 8;
    ecfg.readout_time_ns = 11500000ULL;
    VideoEisPipeline eis(ecfg);
    for (uint64_t t = 0; t <= 100000000ULL; t += 2500000ULL) {
        eis.pushGyroSample({t, {0.15f, -0.05f, 0.0f}});
        eis.pushOisSample({t, 0.001f, -0.002f});
    }
    RollingShutterMesh mesh;
    CHECK(eis.computeFrameMesh(50000000ULL, 4000000ULL, &mesh).ok());

    Nv12Image nv12_vk;
    Nv12Image nv12_cpu;
    VideoGpuTimings vid_vk_t{};
    VideoGpuTimings vid_cpu_t{};
    CHECK(vk_pipe.processVideoFrame(tex_raw, profile, icfg, mesh, 64U, 48U, &nv12_vk, &vid_vk_t)
              .ok());
    CHECK(cpu_vk.processVideoFrame(tex_raw, profile, icfg, mesh, 64U, 48U, &nv12_cpu, &vid_cpu_t)
              .ok());
    CHECK(nv12_vk.valid() && nv12_cpu.valid());
    CHECK(vid_vk_t.total_ms >= 0.0);
    CHECK(!vid_cpu_t.used_gpu_device);
    CHECK(!vk_pipe.processVideoFrame(tex_raw, profile, icfg, mesh, 63U, 48U, &nv12_vk, &vid_vk_t)
               .ok());
    RgbImageU8 vid_rgb_vk;
    RgbImageU8 vid_rgb_cpu;
    CHECK(decodeNv12ToRgb(nv12_vk, &vid_rgb_vk).ok());
    CHECK(decodeNv12ToRgb(nv12_cpu, &vid_rgb_cpu).ok());
    double vid_psnr = computeRgbPsnrDb(vid_rgb_vk, vid_rgb_cpu);
    CHECK(vid_psnr > 38.0);

    Nv12Image dual_pri_vk;
    Nv12Image dual_sec_vk;
    Nv12Image dual_pri_cpu;
    Nv12Image dual_sec_cpu;
    DualVideoOutputSpec dual_spec_vk{};
    dual_spec_vk.out_w = 48U;
    dual_spec_vk.out_h = 36U;
    dual_spec_vk.standard = YuvColorStandard::Bt601;
    dual_spec_vk.range = YuvRange::Full;
    dual_spec_vk.src_x0 = 8.0f;
    dual_spec_vk.src_y0 = 0.0f;
    dual_spec_vk.src_w = 48.0f;
    dual_spec_vk.src_h = 36.0f;
    dual_spec_vk.out_nv12 = &dual_sec_vk;
    DualVideoOutputSpec dual_spec_cpu = dual_spec_vk;
    dual_spec_cpu.out_nv12 = &dual_sec_cpu;
    CHECK(vk_pipe.processVideoFrame(tex_raw, profile, icfg, mesh, 64U, 36U, &dual_pri_vk, nullptr,
                                    YuvColorStandard::Bt709, YuvRange::Limited, 0ULL, nullptr,
                                    false, nullptr, &dual_spec_vk)
              .ok());
    CHECK(cpu_vk.processVideoFrame(tex_raw, profile, icfg, mesh, 64U, 36U, &dual_pri_cpu, nullptr,
                                   YuvColorStandard::Bt709, YuvRange::Limited, 0ULL, nullptr, false,
                                   nullptr, &dual_spec_cpu)
              .ok());
    CHECK(dual_pri_vk.valid() && dual_sec_vk.valid());
    CHECK(dual_pri_cpu.valid() && dual_sec_cpu.valid());
    CHECK(dual_pri_vk.standard == YuvColorStandard::Bt709 && dual_pri_vk.range == YuvRange::Limited);
    CHECK(dual_sec_vk.standard == YuvColorStandard::Bt601 && dual_sec_vk.range == YuvRange::Full);
    RgbImageU8 dual_sec_rgb_vk;
    RgbImageU8 dual_sec_rgb_cpu;
    CHECK(decodeNv12ToRgb(dual_sec_vk, &dual_sec_rgb_vk).ok());
    CHECK(decodeNv12ToRgb(dual_sec_cpu, &dual_sec_rgb_cpu).ok());
    CHECK(computeRgbPsnrDb(dual_sec_rgb_vk, dual_sec_rgb_cpu) > 34.0);

    RawImage lamp_raw = tex_raw;
    lamp_raw.width = 64U;
    lamp_raw.height = 48U;
    lamp_raw.pixels.assign(64U * 48U, 64U);
    const std::array<float, 3> lamp_wb = {2.05f, 1.0f, 2.35f};
    const uint8_t lamp_cfa = static_cast<uint8_t>(lamp_raw.cfa);
    for (uint32_t y = 0U; y < 48U; ++y) {
        for (uint32_t x = 0U; x < 64U; ++x) {
            const uint8_t q = static_cast<uint8_t>(((y & 1U) << 1U) | (x & 1U));
            const uint8_t ch = static_cast<uint8_t>(q ^ lamp_cfa);
            const float wb = (ch == 0U) ? lamp_wb[0] : ((ch == 3U) ? lamp_wb[2] : lamp_wb[1]);
            const float bl = lamp_raw.black_level[ch];
            const float span = static_cast<float>(lamp_raw.white_level) - bl;
            lamp_raw.pixels[static_cast<size_t>(y) * 64U + x] =
                static_cast<uint16_t>(std::lround(bl + 0.14f * span / wb));
        }
    }
    for (uint32_t y = 14U; y < 34U; ++y) {
        for (uint32_t x = 18U; x < 46U; ++x) {
            lamp_raw.pixels[static_cast<size_t>(y) * 64U + x] = 1023U;
        }
    }
    LinearIspConfig lamp_cfg = icfg;
    lamp_cfg.wb_gains = lamp_wb;
    lamp_cfg.cct_kelvin = 3400.0f;
    lamp_cfg.exposure_ev_offset = -0.35f;
    lamp_cfg.enable_highlight_magenta_despill = true;
    RollingShutterMesh id_mesh;
    id_mesh.width = 64U;
    id_mesh.height = 48U;
    id_mesh.num_slices = 1U;
    Matrix3x3 subpx_h{};
    subpx_h.m[2] = 0.5f;
    subpx_h.m[5] = 0.5f;
    id_mesh.homographies = {subpx_h};
    for (bool mhc_mode : {false, true}) {
        const uint32_t ow = mhc_mode ? 64U : 32U;
        const uint32_t oh = mhc_mode ? 48U : 24U;
        id_mesh.width = ow;
        id_mesh.height = oh;
        Nv12Image l_vk;
        Nv12Image l_cpu;
        CHECK(vk_pipe.processVideoFrame(lamp_raw, profile, lamp_cfg, id_mesh, ow, oh, &l_vk,
                                        nullptr, YuvColorStandard::Bt709, YuvRange::Full, 0ULL,
                                        nullptr, mhc_mode)
                  .ok());
        CHECK(cpu_vk.processVideoFrame(lamp_raw, profile, lamp_cfg, id_mesh, ow, oh, &l_cpu,
                                       nullptr, YuvColorStandard::Bt709, YuvRange::Full, 0ULL,
                                       nullptr, mhc_mode)
                  .ok());
        RgbImageU8 l_rgb_vk;
        RgbImageU8 l_rgb_cpu;
        CHECK(decodeNv12ToRgb(l_vk, &l_rgb_vk).ok());
        CHECK(decodeNv12ToRgb(l_cpu, &l_rgb_cpu).ok());
        CHECK(computeRgbPsnrDb(l_rgb_vk, l_rgb_cpu) > 38.0);
        const size_t c_idx = (static_cast<size_t>(oh / 2U) * ow + (ow / 2U)) * 3U;
        for (const RgbImageU8* img : {&l_rgb_vk, &l_rgb_cpu}) {
            const int r = img->rgb[c_idx + 0U];
            const int g = img->rgb[c_idx + 1U];
            const int b = img->rgb[c_idx + 2U];
            CHECK(std::min({r, g, b}) >= 210);
            CHECK(std::min(r, b) - g <= 4);
            for (uint32_t y = 0; y < oh; ++y) {
                for (uint32_t x = 0; x < ow; ++x) {
                    const size_t p = (static_cast<size_t>(y) * ow + x) * 3U;
                    const int pr = img->rgb[p + 0U];
                    const int pg = img->rgb[p + 1U];
                    const int pb = img->rgb[p + 2U];
                    CHECK(std::min(pr, pb) - pg <= 14);
                }
            }
        }
    }

    std::vector<RawImage> hdr_burst;
    std::mt19937 rng(20261215U);
    std::normal_distribution<float> noise(0.0f, 8.0f);
    const std::array<std::pair<int32_t, int32_t>, 4> shifts = {{{0, 0}, {2, 0}, {0, 2}, {2, 2}}};
    for (size_t f = 0; f < 4U; ++f) {
        RawImage fr = tex_raw;
        int32_t dx = shifts[f].first;
        int32_t dy = shifts[f].second;
        for (uint32_t y = 0; y < fr.height; ++y) {
            uint32_t sy = static_cast<uint32_t>(
                std::clamp(static_cast<int32_t>(y) + dy, 0, static_cast<int32_t>(fr.height - 1U)));
            for (uint32_t x = 0; x < fr.width; ++x) {
                uint32_t sx = static_cast<uint32_t>(std::clamp(
                    static_cast<int32_t>(x) + dx, 0, static_cast<int32_t>(fr.width - 1U)));
                float v = static_cast<float>(tex_raw.pixels[static_cast<size_t>(sy) * fr.width + sx]) +
                          noise(rng);
                fr.pixels[static_cast<size_t>(y) * fr.width + x] =
                    static_cast<uint16_t>(std::clamp(std::lround(v), 0L, 1023L));
            }
        }
        hdr_burst.push_back(std::move(fr));
    }
    BurstAlignConfig bcfg;
    bcfg.analog_gain = 4.0f;
    bcfg.ref_frame_index = 0;
    RgbImageU8 hdr_srgb_vk;
    RgbImageU8 hdr_srgb_cpu;
    BurstMergeResult hdr_merge_vk;
    BurstMergeResult hdr_merge_cpu;
    CHECK(vk_pipe.processHdrPlusBurst(hdr_burst, profile, bcfg, icfg, nullptr, &hdr_srgb_vk,
                                      &hdr_merge_vk)
              .ok());
    CHECK(cpu_vk.processHdrPlusBurst(hdr_burst, profile, bcfg, icfg, nullptr, &hdr_srgb_cpu,
                                     &hdr_merge_cpu)
              .ok());
    CHECK(hdr_merge_vk.merged_raw.valid() && hdr_srgb_vk.valid());
    CHECK(hdr_merge_vk.estimated_snr_gain_db > 1.5f);
    CHECK(vk_pipe.lastTimings().hdr_merge_ms >= 0.0);
    double hdr_psnr = computeRgbPsnrDb(hdr_srgb_vk, hdr_srgb_cpu);
    CHECK(hdr_psnr > 32.0);
}

void testZeroCopyAhbImportContract() {
    VideoGpuTimings default_timings{};
    CHECK(!default_timings.zero_copy_ahb);
    CHECK(!default_timings.used_gpu_device);

    VulkanDeviceInfo default_info{};
    CHECK(!default_info.ahb_import_supported);

    auto profile = createImx766MindOneProfile();
    LinearIspConfig icfg;
    RollingShutterMesh mesh;
    Nv12Image nv12;
    VideoGpuTimings vt{};

    VulkanIspConfig vk_cfg;
    vk_cfg.shader_search_dirs.insert(vk_cfg.shader_search_dirs.begin(), MINDONE_SHADER_BUILD_DIR);
    VulkanIspPipeline vk_pipe(vk_cfg);
    CHECK(vk_pipe.initialize().ok());
    CHECK(vk_pipe.importedBufferCount() == 0U);

    Status null_st = vk_pipe.processVideoFrameAhb(nullptr, 64U, 48U, CfaPattern::Rggb, 1023U,
                                                  profile, icfg, mesh, 64U, 48U, &nv12, &vt);
    CHECK(null_st.code == ErrorCode::InvalidArgument);
    CHECK(!vt.zero_copy_ahb);

    AHardwareBuffer* fake_ahb = reinterpret_cast<AHardwareBuffer*>(0x1);
    CHECK(vk_pipe.processVideoFrameAhb(fake_ahb, 64U, 48U, CfaPattern::Rggb, 1023U, profile, icfg,
                                       mesh, 64U, 48U, nullptr, &vt)
              .code == ErrorCode::InvalidArgument);
    CHECK(vk_pipe.processVideoFrameAhb(fake_ahb, 63U, 48U, CfaPattern::Rggb, 1023U, profile, icfg,
                                       mesh, 64U, 48U, &nv12, &vt)
              .code == ErrorCode::InvalidArgument);
    CHECK(vk_pipe.processVideoFrameAhb(fake_ahb, 64U, 48U, CfaPattern::Rggb, 1023U, profile, icfg,
                                       mesh, 64U, 47U, &nv12, &vt)
              .code == ErrorCode::InvalidArgument);
    CHECK(vk_pipe.processVideoFrameAhb(fake_ahb, 64U, 48U, CfaPattern::Rggb, 0U, profile, icfg,
                                       mesh, 64U, 48U, &nv12, &vt)
              .code == ErrorCode::InvalidArgument);
    CHECK(vk_pipe.processVideoFrameAhb(fake_ahb, 2U, 48U, CfaPattern::Rggb, 1023U, profile, icfg,
                                       mesh, 64U, 48U, &nv12, &vt)
              .code == ErrorCode::InvalidArgument);
    CHECK(vk_pipe.processVideoFrameAhb(fake_ahb, 64U, 2U, CfaPattern::Rggb, 1023U, profile, icfg,
                                       mesh, 64U, 48U, &nv12, &vt)
              .code == ErrorCode::InvalidArgument);
    CHECK(vk_pipe.processVideoFrameAhb(fake_ahb, 64U, 48U, static_cast<CfaPattern>(4), 1023U,
                                       profile, icfg, mesh, 64U, 48U, &nv12, &vt)
              .code == ErrorCode::InvalidArgument);
    CHECK(vk_pipe.processVideoFrameAhb(fake_ahb, 64U, 48U, static_cast<CfaPattern>(255), 1023U,
                                       profile, icfg, mesh, 64U, 48U, &nv12, &vt)
              .code == ErrorCode::InvalidArgument);

    Status overflow_dims_st =
        vk_pipe.processVideoFrameAhb(fake_ahb, 0xB5052250U, 0xB504C418U, CfaPattern::Rggb, 1023U,
                                     profile, icfg, mesh, 64U, 48U, &nv12, &vt);
    CHECK(overflow_dims_st.code == ErrorCode::InvalidArgument);
    CHECK(!vt.zero_copy_ahb);
    CHECK(!vt.used_gpu_device);
    CHECK(vt.total_ms == 0.0);
    CHECK(!nv12.valid());
    CHECK(vk_pipe.importedBufferCount() == 0U);

    Status overflow_out_st =
        vk_pipe.processVideoFrameAhb(fake_ahb, 64U, 48U, CfaPattern::Rggb, 1023U, profile, icfg,
                                     mesh, 0xFFFFFFFEU, 48U, &nv12, &vt);
    CHECK(overflow_out_st.code == ErrorCode::InvalidArgument);
    CHECK(!vt.zero_copy_ahb);
    CHECK(!vt.used_gpu_device);
    CHECK(vt.total_ms == 0.0);
    CHECK(!nv12.valid());
    CHECK(vk_pipe.importedBufferCount() == 0U);

    CHECK(vk_pipe.processVideoFrameAhb(fake_ahb, 0xFFFFFFFEU, 4U, CfaPattern::Rggb, 1023U, profile,
                                       icfg, mesh, 64U, 48U, &nv12, &vt)
              .code == ErrorCode::InvalidArgument);
    Status huge_out_st =
        vk_pipe.processVideoFrameAhb(fake_ahb, 64U, 48U, CfaPattern::Rggb, 1023U, profile, icfg,
                                     mesh, 0xFFFFFFFCU, 0xFFFFFFFEU, &nv12, &vt);
    CHECK(!huge_out_st.ok());
    CHECK(!vt.used_gpu_device);
    CHECK(!nv12.valid());
    CHECK(vk_pipe.importedBufferCount() == 0U);

#if !defined(__ANDROID__)
    CHECK(!vk_pipe.deviceInfo().ahb_import_supported);
    Status host_st = vk_pipe.processVideoFrameAhb(fake_ahb, 64U, 48U, CfaPattern::Rggb, 1023U,
                                                  profile, icfg, mesh, 64U, 48U, &nv12, &vt);
    CHECK(host_st.code == ErrorCode::UnsupportedFormat);
    CHECK(!vt.zero_copy_ahb);
    CHECK(!vt.used_gpu_device);
    CHECK(vt.total_ms == 0.0);
    CHECK(!nv12.valid());
    CHECK(vk_pipe.importedBufferCount() == 0U);
#endif

    vk_pipe.invalidateImportedBuffer(nullptr);
    vk_pipe.invalidateImportedBuffer(fake_ahb);
    vk_pipe.clearImportedBuffers();
    CHECK(vk_pipe.importedBufferCount() == 0U);

    RawImage raw;
    raw.width = 64;
    raw.height = 48;
    raw.bit_depth = 10;
    raw.cfa = CfaPattern::Rggb;
    raw.black_level = profile.black_level;
    raw.white_level = 1023.0f;
    raw.pixels.assign(64U * 48U, 360U);
    Nv12Image upload_nv12;
    VideoGpuTimings upload_vt{};
    CHECK(vk_pipe.processVideoFrame(raw, profile, icfg, mesh, 64U, 48U, &upload_nv12, &upload_vt)
              .ok());
    CHECK(upload_nv12.valid());
    CHECK(!upload_vt.zero_copy_ahb);

    vk_pipe.shutdown();
    CHECK(vk_pipe.importedBufferCount() == 0U);
    CHECK(!vk_pipe.deviceInfo().ahb_import_supported);

    VulkanIspConfig cpu_cfg = vk_cfg;
    cpu_cfg.force_cpu_fallback = true;
    VulkanIspPipeline cpu_pipe(cpu_cfg);
    CHECK(cpu_pipe.initialize().ok());
    CHECK(!cpu_pipe.deviceInfo().ahb_import_supported);
    CHECK(cpu_pipe.processVideoFrameAhb(fake_ahb, 64U, 48U, CfaPattern::Rggb, 1023U, profile, icfg,
                                        mesh, 64U, 48U, &nv12, &vt)
              .code == ErrorCode::UnsupportedFormat);
    CHECK(cpu_pipe.importedBufferCount() == 0U);

    std::cout << "Zero-copy AHardwareBuffer import contract: PASS\n";
}

void testLegacyMtkBackendAndMrawContainer() {
    auto profile = createImx766MindOneProfile();
    auto r12 = MtkIsp6sLegacyBackend::computeRouteForMode(profile.modes[0]);
    CHECK(!r12.uses_cam_a_pure_raw && r12.raw_hw_base == 0x1A092000U && r12.pdaf_routed);
    auto r50 = MtkIsp6sLegacyBackend::computeRouteForMode(profile.modes[4]);
    CHECK(!r50.uses_cam_a_pure_raw && r50.raw_hw_base == 0x1A092000U && !r50.pdaf_routed);

    auto probe = MtkIsp6sLegacyBackend::probeHardware();
    CHECK(!probe.recommended_backend.empty());

    auto transport = MtkIsp6sLegacyBackend::createSyntheticTransport(96, 64, 380);
    MtkIsp6sLegacyBackend backend(LegacyMtkDevicePaths{}, transport);
    CHECK(backend.open(profile).ok());
    CHECK(backend.configureMode(profile.modes[0]).ok());
    CHECK(backend.startStreaming().ok());

    std::vector<uint8_t> eeprom;
    CHECK(backend.readEeprom(0x109B, 64, &eeprom).ok());
    CHECK(eeprom.size() == 64);

    uint16_t best_vcm = 0;
    double best_sharp = -1.0;
    MrawBurstContainer burst;
    burst.sensor_id = profile.sensor_id;

    for (uint16_t code = 260; code <= 500; code += 40) {
        CHECK(backend.moveTo(code).ok());
        CHECK(backend.currentCode() == code);
        CapturedFrame cf;
        CHECK(backend.dequeueFrame(&cf).ok());
        CHECK(cf.raw.valid() && cf.pdaf.valid());

        double grad = 0.0;
        for (uint32_t y = 2; y + 2 < cf.raw.height; y += 2) {
            for (uint32_t x = 2; x + 2 < cf.raw.width; x += 2) {
                float d = static_cast<float>(cf.raw.pixels[y * cf.raw.width + x + 2]) -
                          static_cast<float>(cf.raw.pixels[y * cf.raw.width + x]);
                grad += std::abs(d);
            }
        }
        if (grad > best_sharp) {
            best_sharp = grad;
            best_vcm = code;
        }
        if (burst.frames.size() < 4) {
            MrawFrameRecord rec;
            rec.sequence = cf.sequence;
            rec.sof_boottime_ns = cf.sof_boottime_ns;
            rec.mode_id = cf.mode_id;
            rec.vcm_code = cf.vcm_code;
            rec.exposure_ns = cf.exposure_ns;
            rec.analog_gain = cf.analog_gain;
            rec.raw = std::move(cf.raw);
            rec.pdaf = std::move(cf.pdaf);
            burst.frames.push_back(std::move(rec));
        }
    }
    backend.close();
    CHECK(best_vcm == 380);

    fs::path tmp_base = "/tmp";
    if (const char* td = std::getenv("TMPDIR"); td && td[0] != '\0') {
        tmp_base = td;
    } else {
        std::error_code tec;
        if (!fs::exists(tmp_base, tec) || tec) {
            tmp_base = "/data/local/tmp";
        }
    }
    std::string mraw_path = (tmp_base / "mindone_test_burst.mraw").string();
    CHECK(writeMrawFile(mraw_path, burst).ok());
    MrawBurstContainer reread;
    CHECK(readMrawFile(mraw_path, &reread).ok());
    CHECK(reread.frames.size() == burst.frames.size());
    CHECK(reread.frames[0].raw.pixels == burst.frames[0].raw.pixels);
    CHECK(reread.frames[0].pdaf.left == burst.frames[0].pdaf.left);
    std::remove(mraw_path.c_str());
}

void testMultiSensorJsonAndLookPresetsAndPng() {
    fs::path pdir;
    if (const char* env_pdir = std::getenv("MINDONE_PROFILES_DIR"); env_pdir && env_pdir[0] != '\0') {
        pdir = env_pdir;
    } else {
        std::error_code ec;
        if (fs::exists(fs::path("profiles") / "sony_imx766_mindone.json", ec) && !ec) {
            pdir = "profiles";
        }
#if defined(MINDONE_PROFILES_DIR)
        else if (fs::exists(fs::path(MINDONE_PROFILES_DIR) / "sony_imx766_mindone.json", ec) && !ec) {
            pdir = MINDONE_PROFILES_DIR;
        }
#endif
    }
    if (pdir.empty()) {
        std::cout << "Skipping multi-sensor JSON test (profiles dir not present)\n";
        return;
    }
    SensorProfile imx766_json;
    CHECK(SensorRegistry::loadProfileFromJsonFile((pdir / "sony_imx766_mindone.json").string(),
                                                  &imx766_json)
              .ok());
    CHECK(imx766_json.sensor_id == "sony_imx766_mindone");
    CHECK(imx766_json.chip_id == 0x0766);
    CHECK(imx766_json.modes.size() == 5);
    CHECK(imx766_json.flip_hinge.has_flip_hinge);
    CHECK(std::abs(imx766_json.interpolateCcm(6500.0f).at(0, 0) - 1.595f) < 1e-3f);

    SensorRegistry reg;
    reg.registerProfile(imx766_json);
    CHECK(reg.registerFromJsonFile((pdir / "sony_imx890_reference.json").string()).ok());
    CHECK(reg.count() == 2);
    const SensorProfile* imx890 = reg.find("sony_imx890_reference");
    CHECK(imx890 != nullptr);
    CHECK(imx890->chip_id == 0x0890);
    CHECK(!imx890->flip_hinge.has_flip_hinge);
    CHECK(imx890->modes.size() == 4);

    auto synth = MtkIsp6sLegacyBackend::createSyntheticTransport(64, 48, 360);
    auto backend = std::make_shared<MtkIsp6sLegacyBackend>(LegacyMtkDevicePaths{}, synth);
    CameraProviderCore provider(reg, backend);
    auto cam_ids = provider.getCameraIdList();
    CHECK(cam_ids.size() == 3);

    StaticCameraCharacteristics c_imx890;
    CHECK(provider.getCharacteristics("2", &c_imx890).ok());
    std::string reason;
    CHECK(StaticMetadataBuilder::validate(c_imx890, &reason));
    CHECK(c_imx890.sensor_id == "sony_imx890_reference");
    CHECK(std::abs(c_imx890.focal_length_mm - 5.80f) < 1e-3f);

    std::shared_ptr<CameraSessionCore> sess;
    CHECK(provider.openSession("2", &sess).ok());
    CHECK(sess->configureStreams({{1, 1440, 1080, StreamFormat::Ycbcr420888, StreamUseCase::Preview,
                                   false, false}})
              .ok());
    CaptureRequest req;
    req.frame_number = 1;
    req.output_stream_ids = {1};
    CaptureResult cres;
    CHECK(sess->processCaptureRequest(req, &cres).ok());
    CHECK(cres.outputs.size() == 1 && cres.outputs[0].preview_or_still.valid());
    sess->close();
    provider.closeSession("2");

    for (const char* look_name : {"natural", "iphone_like", "vivid", "monochrome"}) {
        LookPreset look;
        fs::path jpath = pdir / "looks" / (std::string(look_name) + ".json");
        CHECK(loadLookPresetJsonFile(jpath.string(), &look).ok());
        CHECK(look.name == look_name);
        CHECK(look.lut.valid());
    }

    LookPreset mono_look;
    CHECK(createBuiltinLookPreset("monochrome", &mono_look).ok());
    Vec3f mono_out = mono_look.lut.sampleTetrahedral({0.8f, 0.4f, 0.2f});
    CHECK(std::abs(mono_out.x - mono_out.y) < 1e-4f && std::abs(mono_out.x - mono_out.z) < 1e-4f);

    fs::path tmp_base = "/tmp";
    if (const char* td = std::getenv("TMPDIR"); td && td[0] != '\0') {
        tmp_base = td;
    } else {
        std::error_code tec;
        if (!fs::exists(tmp_base, tec) || tec) {
            tmp_base = "/data/local/tmp";
        }
    }
    std::string png_path = (tmp_base / "mindone_test_out.png").string();
    CHECK(writePngFile(png_path, cres.outputs[0].preview_or_still).ok());
    std::ifstream pf(png_path, std::ios::binary);
    CHECK(pf.is_open());
    uint8_t sig[8] = {};
    pf.read(reinterpret_cast<char*>(sig), 8);
    CHECK(sig[0] == 0x89U && sig[1] == 'P' && sig[2] == 'N' && sig[3] == 'G');
    pf.close();
    std::remove(png_path.c_str());

    std::cout << "Multi-sensor JSON (IMX766 + IMX890), 4 Looks, and native PNG: PASS\n";
}

void testAdversarialSecurityAndContractRegressions() {
    VideoEisConfig ecfg;
    ecfg.frame_width = 160;
    ecfg.frame_height = 120;
    ecfg.focal_length_px = 160.0f;
    ecfg.crop_margin = 0.25f;
    ecfg.smooth_alpha = 0.02f;
    ecfg.readout_time_ns = 0;
    ecfg.row_slices = 8;
    VideoEisPipeline eis(ecfg);

    eis.pushGyroSample({1000000000ULL, {0.0f, 0.0f, 0.0f}});
    eis.pushGyroSample({900000000ULL, {5.0f, 5.0f, 5.0f}});
    eis.pushOisSample({1000000000ULL, 0.0f, 0.0f});
    eis.pushOisSample({900000000ULL, 0.05f, 0.05f});

    RollingShutterMesh m0;
    CHECK(eis.computeFrameMesh(1000000000ULL, 0, &m0).ok());

    eis.pushGyroSample({1100000000ULL, {0.0f, 0.6f, 0.0f}});
    RollingShutterMesh m1;
    CHECK(eis.computeFrameMesh(1100000000ULL, 0, &m1).ok());

    RgbImageU8 raw_frame;
    raw_frame.width = 160;
    raw_frame.height = 120;
    raw_frame.rgb.assign(160U * 120U * 3U, 0U);
    constexpr int kExpectedShiftedX = 70;
    for (uint32_t y = 20; y < 100; ++y) {
        for (int dx = -2; dx <= 2; ++dx) {
            size_t idx = (static_cast<size_t>(y) * 160U + static_cast<size_t>(kExpectedShiftedX + dx)) * 3U;
            raw_frame.rgb[idx + 0] = 240U;
            raw_frame.rgb[idx + 1] = 240U;
            raw_frame.rgb[idx + 2] = 240U;
        }
    }
    RgbImageU8 warped;
    CHECK(eis.warpFrameRgb(raw_frame, m1, &warped).ok());
    double sum_x = 0.0;
    double sum_w = 0.0;
    for (uint32_t x = 0; x < 160; ++x) {
        double v = static_cast<double>(warped.rgb[(60U * 160U + x) * 3U]);
        sum_x += static_cast<double>(x) * v;
        sum_w += v;
    }
    double centroid_x = sum_w > 0.0 ? sum_x / sum_w : 0.0;
    CHECK(centroid_x > 76.0 && centroid_x < 84.0);

    auto profile = createImx766MindOneProfile();
    OpenThreeAEngine ta(profile);
    ThreeAInput mf_in;
    mf_in.af_mode = AfMode::Off;
    mf_in.current_vcm_code = 420;
    mf_in.accel_mps2 = {0.0f, 0.0f, 9.81f};
    auto mf_out = ta.process(mf_in);
    CHECK(mf_out.target_vcm_code == 420);

    FlipSensorArbiter arb;
    CHECK(arb.acquire("0"));
    CHECK(!arb.acquire("0"));
    CHECK(!arb.acquire("1"));
    arb.release("0");
    CHECK(arb.acquire("0"));
    arb.release("0");

    UltraHdrMetadata bad_ver;
    bad_ver.min_version = 1;
    auto bad_bin = serializeIso21496Binary(bad_ver);
    UltraHdrMetadata parsed_bad;
    CHECK(!parseIso21496Binary(bad_bin, &parsed_bad).ok());

    UltraHdrGainmapImage gm;
    gm.width = 4;
    gm.height = 4;
    gm.channels = 1;
    gm.pixels.assign(16, 128U);
    gm.metadata.gain_map_min = {0.0f, 0.0f, 0.0f};
    gm.metadata.gain_map_max = {2.0f, 2.0f, 2.0f};
    gm.metadata.gamma = {2.0f, 2.0f, 2.0f};
    gm.metadata.base_offset = {0.0f, 0.0f, 0.0f};
    gm.metadata.alternate_offset = {0.0f, 0.0f, 0.0f};
    gm.metadata.base_hdr_headroom = 0.0f;
    gm.metadata.alternate_hdr_headroom = 2.0f;
    RgbImageU8 sdr_patch;
    sdr_patch.width = 4;
    sdr_patch.height = 4;
    sdr_patch.rgb.assign(4U * 4U * 3U, 188U);
    RgbImageF32 hdr_out;
    CHECK(reconstructHdrFromUltraHdr(sdr_patch, gm, 2.0f, &hdr_out).ok());
    float expected_log_g = 2.0f * std::pow(128.0f / 255.0f, 0.5f);
    float expected_hdr = 0.502886f * std::exp2(expected_log_g);
    CHECK(std::abs(hdr_out.rgb[0] - expected_hdr) < 0.05f);

    RawImage qb_raw;
    qb_raw.width = 16;
    qb_raw.height = 16;
    qb_raw.bit_depth = 10;
    qb_raw.cfa = CfaPattern::Rggb;
    qb_raw.is_quad_bayer = true;
    qb_raw.black_level = profile.black_level;
    qb_raw.white_level = 1023.0f;
    qb_raw.pixels.assign(256, 300U);
    std::error_code tec;
    fs::path qb_tmp_dir = fs::temp_directory_path(tec);
    if (tec || qb_tmp_dir.empty()) {
        qb_tmp_dir = fs::current_path(tec);
    }
    std::string qb_dng = (qb_tmp_dir / "mindone_test_qb_roundtrip.dng").string();
    DngMetadata qmeta;
    qmeta.width = 16;
    qmeta.height = 16;
    qmeta.black_level = qb_raw.black_level;
    qmeta.white_level = 1023.0f;
    CHECK(writeDngFile(qb_dng, qb_raw, qmeta).ok());
    RawImage qb_read;
    CHECK(readDngFile(qb_dng, &qb_read, nullptr).ok());
    CHECK(qb_read.is_quad_bayer);
    std::remove(qb_dng.c_str());

    std::cout << "Adversarial security, EIS sign, ISO-21496 gamma, AF-Off, and QB DNG regressions: PASS\n";
}

void testDarkPedestalZeroMagentaBias() {
    auto profile = createImx766MindOneProfile();
    constexpr uint32_t kW = 128;
    constexpr uint32_t kH = 96;
    constexpr float kBlack = 64.0f;
    constexpr float kReadSigma = 12.0f;

    std::mt19937 rng(777);
    std::normal_distribution<float> ndist(0.0f, kReadSigma);
    std::vector<RawImage> burst(8);
    for (size_t i = 0; i < burst.size(); ++i) {
        RawImage& r = burst[i];
        r.width = kW;
        r.height = kH;
        r.bit_depth = 10;
        r.cfa = CfaPattern::Rggb;
        r.black_level = {kBlack, kBlack, kBlack, kBlack};
        r.white_level = 1023.0f;
        r.pixels.resize(static_cast<size_t>(kW) * kH);
        for (size_t p = 0; p < r.pixels.size(); ++p) {
            float v = kBlack + ndist(rng);
            r.pixels[p] = static_cast<uint16_t>(std::clamp(std::lround(v), 0L, 1023L));
        }
    }

    BurstAlignConfig bcfg;
    bcfg.ref_frame_index = 0;
    bcfg.analog_gain = 16.0f;
    bcfg.wiener_c = 10.0f;
    bcfg.pyramid_levels = 3;
    bcfg.search_radius = 4;

    BurstMergeResult mres;
    CHECK(mergeHdrPlusBurst(burst, profile, bcfg, &mres).ok());
    CHECK(mres.merged_raw.valid());

    double dn_sum = 0.0;
    uint64_t dn_cnt = 0;
    for (uint32_t y = 16; y < kH - 16; ++y) {
        for (uint32_t x = 16; x < kW - 16; ++x) {
            dn_sum += static_cast<double>(mres.merged_raw.pixels[static_cast<size_t>(y) * kW + x]);
            dn_cnt++;
        }
    }
    double merged_mean_dn = dn_sum / static_cast<double>(dn_cnt);
    CHECK(std::abs(merged_mean_dn - kBlack) < 2.0);

    LinearIspConfig icfg;
    icfg.wb_gains = {2.2f, 1.0f, 1.85f};
    icfg.analog_gain = 16.0f;
    icfg.enable_ltm = false;
    icfg.enable_local_contrast = false;
    icfg.enable_lut = false;
    icfg.enable_rl_deconv = false;
    icfg.enable_sharpen = false;
    icfg.enable_lsc = false;
    icfg.enable_dpc = false;

    LinearIspPipeline pipe;
    RgbImageU8 dark_srgb;
    CHECK(pipe.process(mres.merged_raw, profile, icfg, nullptr, &dark_srgb).ok());
    auto m = evaluateIqMetrics(dark_srgb);
    std::cout << "Dark-pedestal 8-frame burst: merged_dn=" << merged_mean_dn
              << " srgb_rgb=(" << m.mean_r << "," << m.mean_g << "," << m.mean_b << ")\n";
    CHECK(m.mean_r < 8.0f && m.mean_g < 8.0f && m.mean_b < 8.0f);
    CHECK(std::abs(m.mean_r - m.mean_g) < 3.0f);
    CHECK(std::abs(m.mean_b - m.mean_g) < 3.0f);
}

void testWaveG3ZeroCopyZslAndEvNormalizedBurst() {
    auto profile = createImx766MindOneProfile();
    ZslRingBuffer zsl(4);
    auto f1 = std::make_shared<CapturedFrame>();
    f1->sequence = 1;
    f1->exposure_ns = 10000000ULL;
    f1->analog_gain = 2.0f;
    f1->raw.width = 64;
    f1->raw.height = 64;
    f1->raw.bit_depth = 10;
    f1->raw.cfa = CfaPattern::Rggb;
    f1->raw.black_level = profile.black_level;
    f1->raw.white_level = 1023.0f;
    f1->raw.pixels.assign(64U * 64U, 400U);
    const uint16_t* orig_ptr = f1->raw.pixels.data();
    zsl.push(f1);
    auto snap = zsl.snapshotBurstShared(4);
    CHECK(snap.size() == 1U);
    CHECK(snap[0].get() == f1.get());
    CHECK(snap[0]->raw.pixels.data() == orig_ptr);

    RawImage ref_raw = f1->raw;
    RawImage dark_raw = f1->raw;
    for (uint32_t y = 0; y < 64U; ++y) {
        for (uint32_t x = 0; x < 64U; ++x) {
            const float sig = (x >= 32U) ? 0.50f : 0.20f;
            ref_raw.pixels[y * 64U + x] = static_cast<uint16_t>(64.0f + sig * 959.0f);
            dark_raw.pixels[y * 64U + x] = static_cast<uint16_t>(64.0f + (sig * 0.5f) * 959.0f);
        }
    }
    std::vector<const RawImage*> ptrs = {&ref_raw, &dark_raw};
    BurstAlignConfig bcfg;
    bcfg.ref_frame_index = 0;
    bcfg.frame_ev_scales = {1.0f, 2.0f};
    BurstMergeResult mres;
    CHECK(mergeHdrPlusBurst(ptrs, profile, bcfg, &mres).ok());
    CHECK(mres.merged_raw.valid());
    const float left_val =
        (static_cast<float>(mres.merged_raw.pixels[32U * 64U + 16U]) - 64.0f) / 959.0f;
    const float right_val =
        (static_cast<float>(mres.merged_raw.pixels[32U * 64U + 48U]) - 64.0f) / 959.0f;
    CHECK(std::abs(left_val - 0.20f) < 0.03f);
    CHECK(std::abs(right_val - 0.50f) < 0.03f);

    RawImage bright_blurry = f1->raw;
    RawImage normal_sharp = f1->raw;
    for (uint32_t y = 0; y < 64U; ++y) {
        for (uint32_t x = 0; x < 64U; ++x) {
            const float sharp_sig = ((x & 2U) == 0U) ? 0.22f : 0.14f;
            const float blurry_sig = 0.72f + 0.05f * std::sin(static_cast<float>(x) * 0.2f);
            normal_sharp.pixels[y * 64U + x] = static_cast<uint16_t>(64.0f + sharp_sig * 959.0f);
            bright_blurry.pixels[y * 64U + x] =
                static_cast<uint16_t>(std::clamp(64.0f + blurry_sig * 959.0f, 0.0f, 1023.0f));
        }
    }
    std::vector<const RawImage*> ev_ptrs = {&bright_blurry, &normal_sharp};
    const uint32_t chosen_ref = selectSharpestReferenceFrame(ev_ptrs, {0.25f, 1.0f});
    CHECK(chosen_ref == 1U);

    std::cout << "Wave G3 zero-copy ZSL and EV-normalized burst merge: PASS\n";
}

}

int main() {
    testHasinoffHdrPlusSnrAndZeroGhosting();
    testDarkPedestalZeroMagentaBias();
    testRealMindOneDngBurstHdrPlus();
    testWronski2xMfsrDetailRecovery();
    testRlDeconvSaturationAndHighlightNeutrality();
    testUltraHdrGainmapAndIso21496();
    testVideoEisGyroOisRollingShutter();
    testVulkanRuntimeAndSpirvAssets();
    testZeroCopyAhbImportContract();
    testLegacyMtkBackendAndMrawContainer();
    testMultiSensorJsonAndLookPresetsAndPng();
    testAdversarialSecurityAndContractRegressions();
    testWaveG3ZeroCopyZslAndEvNormalizedBurst();
    std::cout << "test_comp_photo: ALL PASSED\n";
    return 0;
}
