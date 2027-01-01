/*
 * SPDX-FileCopyrightText: 2026 The LineageOS Project
 * SPDX-License-Identifier: Apache-2.0
 */

#include "mindone/cam/Imx766Profile.h"
#include "mindone/cam/IspPipeline.h"
#include "mindone/cam/LookPreset.h"
#include "mindone/cam/RawUnpacker.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <iomanip>
#include <iostream>
#include <string>

namespace {

void usage() {
    std::cerr << "usage: mindone_sim <input.dng> [--crop x,y,w,h] [--out-ppm out.ppm] "
                 "[--out-png out.png] [--out-dng out.dng] [--look natural|iphone_like|vivid|monochrome] "
                 "[--cct 5200] [--gain 1.0] [--sat 1.10] [--threads 0] [--scalar]\n";
}

bool parseCrop(const std::string& arg, mindone::cam::Rect* out) {
    uint32_t vals[4] = {0, 0, 0, 0};
    size_t start = 0;
    for (int i = 0; i < 4; ++i) {
        size_t comma = arg.find(',', start);
        if (i < 3 && comma == std::string::npos) return false;
        std::string part = (i < 3) ? arg.substr(start, comma - start) : arg.substr(start);
        vals[i] = static_cast<uint32_t>(std::stoul(part));
        start = comma + 1;
    }
    *out = {vals[0], vals[1], vals[2], vals[3]};
    return true;
}

}

int main(int argc, char** argv) {
    if (argc < 2) {
        usage();
        return EXIT_FAILURE;
    }
    std::string input_path = argv[1];
    bool use_crop = false;
    mindone::cam::Rect crop{};
    std::string out_ppm;
    std::string out_png;
    std::string out_dng;
    std::string look_name;
    float cct = 5200.0f;
    float gain = 1.0f;
    float sat = 1.10f;
    bool sat_override = false;
    uint32_t num_threads = 0;
    bool force_scalar = false;

    for (int i = 2; i < argc; ++i) {
        std::string arg = argv[i];
        if (arg == "--crop" && i + 1 < argc) {
            if (!parseCrop(argv[++i], &crop)) {
                usage();
                return EXIT_FAILURE;
            }
            use_crop = true;
        } else if (arg == "--out-ppm" && i + 1 < argc) {
            out_ppm = argv[++i];
        } else if (arg == "--out-png" && i + 1 < argc) {
            out_png = argv[++i];
        } else if (arg == "--out-dng" && i + 1 < argc) {
            out_dng = argv[++i];
        } else if (arg == "--look" && i + 1 < argc) {
            look_name = argv[++i];
        } else if (arg == "--cct" && i + 1 < argc) {
            cct = std::stof(argv[++i]);
        } else if (arg == "--gain" && i + 1 < argc) {
            gain = std::stof(argv[++i]);
        } else if (arg == "--sat" && i + 1 < argc) {
            sat = std::stof(argv[++i]);
            sat_override = true;
        } else if (arg == "--threads" && i + 1 < argc) {
            num_threads = static_cast<uint32_t>(std::stoul(argv[++i]));
        } else if (arg == "--scalar") {
            force_scalar = true;
        } else {
            usage();
            return EXIT_FAILURE;
        }
    }

    auto t0 = std::chrono::steady_clock::now();
    mindone::cam::RawImage raw;
    mindone::cam::DngMetadata meta;
    mindone::cam::Status st = use_crop ? mindone::cam::readDngCrop(input_path, crop, &raw, &meta)
                                       : mindone::cam::readDngFile(input_path, &raw, &meta);
    if (!st.ok()) {
        std::cerr << "readDng failed: " << st.message << "\n";
        return EXIT_FAILURE;
    }

    auto profile = mindone::cam::createImx766MindOneProfile();
    mindone::cam::LinearIspConfig cfg;
    cfg.cct_kelvin = cct;
    cfg.analog_gain = gain;
    cfg.num_threads = num_threads;
    cfg.force_scalar = force_scalar;
    if (!look_name.empty()) {
        mindone::cam::LookPreset preset;
        mindone::cam::Status lst =
            look_name.find(".json") != std::string::npos
                ? mindone::cam::loadLookPresetJsonFile(look_name, &preset)
                : mindone::cam::createBuiltinLookPreset(look_name, &preset);
        if (!lst.ok()) {
            std::cerr << "look preset failed: " << lst.message << "\n";
            return EXIT_FAILURE;
        }
        mindone::cam::applyLookPresetToConfig(preset, profile, &cfg);
    }
    if (sat_override) {
        cfg.saturation = sat;
    }
    if (meta.has_gain_map) {
        cfg.custom_lsc.grid_w = meta.gain_map_width;
        cfg.custom_lsc.grid_h = meta.gain_map_height;
        cfg.custom_lsc.max_gain_clamp = 4.5f;
        cfg.custom_lsc.gains = meta.gain_map_gains;
    }
    if (meta.has_as_shot_neutral && meta.as_shot_neutral[0] > 0.05f &&
        meta.as_shot_neutral[2] > 0.05f) {
        float rg = meta.as_shot_neutral[1] / meta.as_shot_neutral[0];
        float bg = meta.as_shot_neutral[1] / meta.as_shot_neutral[2];
        float ratio = rg / std::max(bg, 0.1f);
        float cool_t = 1.0f - std::clamp((ratio - 1.15f) / 0.20f, 0.0f, 1.0f);
        rg *= (1.0f + 0.035f * cool_t);
        bg *= (1.0f - 0.075f * cool_t);
        cfg.wb_gains = {rg, 1.0f, bg};
    }

    mindone::cam::LinearIspPipeline pipe;
    mindone::cam::RgbImageU8 srgb;
    st = pipe.process(raw, profile, cfg, nullptr, &srgb);
    if (!st.ok()) {
        std::cerr << "ISP failed: " << st.message << "\n";
        return EXIT_FAILURE;
    }

    auto metrics = mindone::cam::evaluateIqMetrics(srgb);
    auto t1 = std::chrono::steady_clock::now();
    double ms = std::chrono::duration<double, std::milli>(t1 - t0).count();

    if (!out_ppm.empty()) {
        st = mindone::cam::writePpmFile(out_ppm, srgb);
        if (!st.ok()) {
            std::cerr << "writePpm failed: " << st.message << "\n";
            return EXIT_FAILURE;
        }
    }
    if (!out_png.empty()) {
        st = mindone::cam::writePngFile(out_png, srgb);
        if (!st.ok()) {
            std::cerr << "writePng failed: " << st.message << "\n";
            return EXIT_FAILURE;
        }
    }
    if (!out_dng.empty()) {
        meta.color_matrix1 = profile.dng_color_matrix1;
        meta.color_matrix2 = profile.dng_color_matrix2;
        meta.forward_matrix1 = profile.dng_forward_matrix1;
        meta.forward_matrix2 = profile.dng_forward_matrix2;
        st = mindone::cam::writeDngFile(out_dng, raw, meta);
        if (!st.ok()) {
            std::cerr << "writeDng failed: " << st.message << "\n";
            return EXIT_FAILURE;
        }
    }

    std::cout << std::fixed << std::setprecision(3)
              << "{\"file\":\"" << input_path << "\""
              << ",\"width\":" << raw.width
              << ",\"height\":" << raw.height
              << ",\"quad_bayer\":" << (raw.is_quad_bayer ? "true" : "false")
              << ",\"elapsed_ms\":" << ms
              << ",\"l_p5\":" << metrics.l_p5
              << ",\"l_p50\":" << metrics.l_p50
              << ",\"l_p95\":" << metrics.l_p95
              << ",\"shadow_crush_pct\":" << metrics.shadow_crush_pct
              << ",\"highlight_clip_pct\":" << metrics.highlight_clip_pct
              << ",\"highlight_chroma_err\":" << metrics.highlight_chroma_err
              << ",\"ee_overshoot_pct\":" << metrics.ee_overshoot_pct
              << ",\"hf_mf_shadow_ratio\":" << metrics.hf_mf_shadow_ratio
              << ",\"edge_sharpness\":" << metrics.edge_sharpness
              << ",\"mtf50_proxy\":" << metrics.mtf50_proxy
              << ",\"snr_db\":" << metrics.snr_db
              << "}\n";
    return EXIT_SUCCESS;
}
