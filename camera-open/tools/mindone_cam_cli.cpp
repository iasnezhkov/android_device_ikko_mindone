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
#include "mindone/cam/WronskiMfsr.h"
#include "mindone/cam/gpu/VulkanIspPipeline.h"
#include "mindone/cam/hal/MtkIsp6sLegacyBackend.h"
#include "mindone/cam/hal/V4l2CaptureBackend.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <string>
#include <vector>

namespace fs = std::filesystem;

namespace {

using namespace mindone::cam;
using namespace mindone::cam::gpu;
using namespace mindone::cam::hal;

void printUsage() {
    std::cerr
        << "usage: mindone-cam-cli <command> [options]\n"
        << "commands:\n"
        << "  probe [--json] [--shader-dir <dir>]\n"
        << "  grab-burst --frames <N> --out <file.mraw|dir> [--mode 12mp|video|60fps|50mp] [--synthetic]\n"
        << "  af-sweep [--vcm-min <A>] [--vcm-max <B>] [--step <S>] [--out <csv>] [--synthetic]\n"
        << "  develop --in <file.dng|file.mraw> --out <out.png|out.ppm|out.dng> [--mode single|hdrplus|mfsr]\n"
        << "          [--look natural|iphone_like|vivid|monochrome] [--crop x,y,w,h] [--sat 1.10]\n"
        << "          [--cct 5200] [--gain 1.0] [--rl-iter 3] [--ultrahdr <gainmap.pgm>] [--shader-dir <dir>]\n"
        << "  gen-luts --out-dir <dir> [--dim 17]\n"
        << "  bench --dir <raw_dir> [--crop w,h] [--full] [--sat 1.10] [--json]\n";
}

bool parseCrop4(const std::string& arg, Rect* out) {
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

bool parseSize2(const std::string& arg, uint32_t* w, uint32_t* h) {
    size_t comma = arg.find(',');
    if (comma == std::string::npos) return false;
    *w = static_cast<uint32_t>(std::stoul(arg.substr(0, comma)));
    *h = static_cast<uint32_t>(std::stoul(arg.substr(comma + 1)));
    return *w >= 16U && *h >= 16U;
}

bool endsWith(const std::string& s, const std::string& suffix) {
    return s.size() >= suffix.size() &&
           s.compare(s.size() - suffix.size(), suffix.size(), suffix) == 0;
}

uint32_t modeIdFromName(const std::string& name) {
    if (name == "video" || name == "1440p") return 1U;
    if (name == "60fps" || name == "1080p60") return 2U;
    if (name == "120fps" || name == "720p120") return 3U;
    if (name == "50mp" || name == "full") return 4U;
    return 0U;
}

int cmdProbe(int argc, char** argv) {
    bool as_json = false;
    std::string shader_dir;
    for (int i = 2; i < argc; ++i) {
        std::string a = argv[i];
        if (a == "--json") {
            as_json = true;
        } else if (a == "--shader-dir" && i + 1 < argc) {
            shader_dir = argv[++i];
        }
    }

    auto rep = MtkIsp6sLegacyBackend::probeHardware();
    auto reg = SensorRegistry::createDefault();
    VulkanIspConfig vk_cfg;
    if (!shader_dir.empty()) {
        vk_cfg.shader_search_dirs.insert(vk_cfg.shader_search_dirs.begin(), shader_dir);
    }
    VulkanIspPipeline vk_pipe(vk_cfg);
    vk_pipe.initialize();
    const auto& vki = vk_pipe.deviceInfo();

    if (as_json) {
        std::cout << "{\"recommended_backend\":\"" << rep.recommended_backend << "\""
                  << ",\"v4l2_media\":" << (rep.v4l2_media_present ? "true" : "false")
                  << ",\"v4l2_raw\":" << (rep.v4l2_raw_present ? "true" : "false")
                  << ",\"legacy_isp\":" << (rep.legacy_isp_present ? "true" : "false")
                  << ",\"legacy_sensor\":" << (rep.legacy_sensor_present ? "true" : "false")
                  << ",\"legacy_af\":" << (rep.legacy_af_present ? "true" : "false")
                  << ",\"ois_sysfs\":" << (rep.ois_sysfs_present ? "true" : "false")
                  << ",\"hall_position\":" << rep.hall_position
                  << ",\"sensors\":" << reg.count()
                  << ",\"vulkan_ready\":" << (vki.device_ready ? "true" : "false")
                  << ",\"vulkan_shaders_loaded\":" << vki.loaded_shader_count
                  << "}\n";
    } else {
        std::cout << "MindOne Open Camera Hardware Probe\n"
                  << "  recommended_backend : " << rep.recommended_backend << "\n"
                  << "  v4l2 (/dev/media0)  : " << (rep.v4l2_media_present ? "present" : "absent")
                  << "  raw=" << (rep.v4l2_raw_present ? "yes" : "no")
                  << " pdaf=" << (rep.v4l2_pdaf_present ? "yes" : "no") << "\n"
                  << "  legacy (/dev/camera-isp): "
                  << (rep.legacy_isp_present ? "present" : "absent")
                  << " sensor=" << (rep.legacy_sensor_present ? "yes" : "no")
                  << " af=" << (rep.legacy_af_present ? "yes" : "no") << "\n"
                  << "  ois_sysfs           : " << (rep.ois_sysfs_present ? "present" : "absent")
                  << " hall_position=" << rep.hall_position << "\n"
                  << "  registered_sensors  : " << reg.count() << " (sony_imx766_mindone)\n"
                  << "  vulkan_compute      : "
                  << (vki.device_ready ? vki.device_name : "cpu_neon_fallback")
                  << " shaders_loaded=" << vki.loaded_shader_count << "\n";
    }
    return EXIT_SUCCESS;
}

int cmdGrabBurst(int argc, char** argv) {
    uint32_t frames = 4;
    std::string out_path;
    std::string mode_name = "12mp";
    bool synthetic = false;
    for (int i = 2; i < argc; ++i) {
        std::string a = argv[i];
        if (a == "--frames" && i + 1 < argc) {
            frames = std::clamp(static_cast<uint32_t>(std::stoul(argv[++i])), 1U, 16U);
        } else if (a == "--out" && i + 1 < argc) {
            out_path = argv[++i];
        } else if (a == "--mode" && i + 1 < argc) {
            mode_name = argv[++i];
        } else if (a == "--synthetic") {
            synthetic = true;
        }
    }
    if (out_path.empty()) {
        std::cerr << "grab-burst requires --out <file.mraw|dir>\n";
        return EXIT_FAILURE;
    }

    auto profile = createImx766MindOneProfile();
    uint32_t mode_id = modeIdFromName(mode_name);
    const SensorMode* mode = profile.findMode(mode_id);
    if (!mode) {
        mode = &profile.modes[0];
    }

    std::shared_ptr<ILegacyMtkTransport> transport;
    if (synthetic) {
        transport = MtkIsp6sLegacyBackend::createSyntheticTransport(160, 120, 380);
    }
    MtkIsp6sLegacyBackend backend(LegacyMtkDevicePaths{}, transport);
    Status st = backend.open(profile);
    if (!st.ok()) {
        std::cerr << "backend open failed: " << st.message << "\n";
        return EXIT_FAILURE;
    }
    st = backend.configureMode(*mode);
    if (!st.ok()) {
        std::cerr << "configureMode failed: " << st.message << "\n";
        return EXIT_FAILURE;
    }
    st = backend.startStreaming();
    if (!st.ok()) {
        std::cerr << "startStreaming failed: " << st.message << "\n";
        return EXIT_FAILURE;
    }

    MrawBurstContainer burst;
    burst.sensor_id = profile.sensor_id;
    burst.packed_raw10 = true;
    burst.frames.reserve(frames);
    for (uint32_t i = 0; i < frames; ++i) {
        CapturedFrame cf;
        st = backend.dequeueFrame(&cf);
        if (!st.ok()) {
            std::cerr << "dequeueFrame failed at " << i << ": " << st.message << "\n";
            return EXIT_FAILURE;
        }
        MrawFrameRecord rec;
        rec.sequence = cf.sequence;
        rec.sof_boottime_ns = cf.sof_boottime_ns;
        rec.mode_id = cf.mode_id;
        rec.vcm_code = cf.vcm_code;
        rec.exposure_ns = cf.exposure_ns;
        rec.analog_gain = cf.analog_gain;
        rec.accel_mps2 = cf.accel_mps2;
        rec.gyro_rps = cf.gyro_rps;
        rec.raw = std::move(cf.raw);
        rec.pdaf = std::move(cf.pdaf);
        burst.frames.push_back(std::move(rec));
    }
    backend.close();

    fs::path target(out_path);
    if (!endsWith(out_path, ".mraw")) {
        fs::create_directories(target);
        target /= "burst.mraw";
    }
    st = writeMrawFile(target.string(), burst);
    if (!st.ok()) {
        std::cerr << "writeMrawFile failed: " << st.message << "\n";
        return EXIT_FAILURE;
    }

    std::cout << "{\"out\":\"" << target.string() << "\",\"frames\":" << burst.frames.size()
              << ",\"width\":" << burst.frames[0].raw.width
              << ",\"height\":" << burst.frames[0].raw.height
              << ",\"mode\":\"" << mode->name << "\"}\n";
    return EXIT_SUCCESS;
}

int cmdAfSweep(int argc, char** argv) {
    uint16_t vcm_min = 200;
    uint16_t vcm_max = 600;
    uint16_t step = 20;
    std::string out_csv;
    bool synthetic = false;
    for (int i = 2; i < argc; ++i) {
        std::string a = argv[i];
        if (a == "--vcm-min" && i + 1 < argc) {
            vcm_min = static_cast<uint16_t>(std::stoul(argv[++i]));
        } else if (a == "--vcm-max" && i + 1 < argc) {
            vcm_max = static_cast<uint16_t>(std::stoul(argv[++i]));
        } else if (a == "--step" && i + 1 < argc) {
            step = std::max<uint16_t>(1U, static_cast<uint16_t>(std::stoul(argv[++i])));
        } else if (a == "--out" && i + 1 < argc) {
            out_csv = argv[++i];
        } else if (a == "--synthetic") {
            synthetic = true;
        }
    }

    auto profile = createImx766MindOneProfile();
    std::shared_ptr<ILegacyMtkTransport> transport;
    if (synthetic) {
        transport = MtkIsp6sLegacyBackend::createSyntheticTransport(128, 96, 380);
    }
    MtkIsp6sLegacyBackend backend(LegacyMtkDevicePaths{}, transport);
    Status st = backend.open(profile);
    if (!st.ok()) {
        std::cerr << "af-sweep open failed: " << st.message << "\n";
        return EXIT_FAILURE;
    }
    st = backend.configureMode(profile.modes[0]);
    if (!st.ok() || !backend.startStreaming().ok()) {
        std::cerr << "af-sweep streaming start failed\n";
        return EXIT_FAILURE;
    }

    std::ofstream fout;
    std::ostream* os = &std::cout;
    if (!out_csv.empty()) {
        fout.open(out_csv, std::ios::trunc);
        if (!fout.is_open()) {
            std::cerr << "failed opening CSV output: " << out_csv << "\n";
            return EXIT_FAILURE;
        }
        os = &fout;
    }

    *os << "vcm_code,sharpness,pdaf_phase_px,pdaf_conf,delta_vcm\n";
    uint16_t best_code = vcm_min;
    double best_sharp = -1.0;

    for (uint32_t code = vcm_min; code <= vcm_max; code += step) {
        st = backend.moveTo(static_cast<uint16_t>(code));
        if (!st.ok()) {
            std::cerr << "moveTo failed: " << st.message << "\n";
            return EXIT_FAILURE;
        }
        CapturedFrame cf;
        st = backend.dequeueFrame(&cf);
        if (!st.ok()) {
            std::cerr << "dequeueFrame failed: " << st.message << "\n";
            return EXIT_FAILURE;
        }
        double grad = 0.0;
        uint64_t cnt = 0;
        for (uint32_t y = 2; y + 2 < cf.raw.height; y += 2) {
            size_t row = static_cast<size_t>(y) * cf.raw.width;
            for (uint32_t x = 2; x + 2 < cf.raw.width; x += 2) {
                float gx = static_cast<float>(cf.raw.pixels[row + x + 2]) -
                           static_cast<float>(cf.raw.pixels[row + x]);
                float gy = static_cast<float>(cf.raw.pixels[row + 2 * cf.raw.width + x]) -
                           static_cast<float>(cf.raw.pixels[row + x]);
                grad += std::sqrt(static_cast<double>(gx * gx + gy * gy));
                cnt++;
            }
        }
        double sharp = cnt > 0 ? grad / static_cast<double>(cnt) : 0.0;
        PdafResult pr = OpenThreeAEngine::solvePdafPhase(cf.pdaf, 12);
        if (sharp > best_sharp) {
            best_sharp = sharp;
            best_code = static_cast<uint16_t>(code);
        }
        *os << code << "," << std::fixed << std::setprecision(4) << sharp << ","
            << pr.phase_shift_px << "," << pr.confidence << "," << pr.delta_vcm_code << "\n";
    }

    backend.close();
    if (!out_csv.empty()) {
        std::cout << "{\"csv\":\"" << out_csv << "\",\"peak_vcm_code\":" << best_code
                  << ",\"peak_sharpness\":" << std::fixed << std::setprecision(4) << best_sharp
                  << "}\n";
    }
    return EXIT_SUCCESS;
}

int cmdDevelop(int argc, char** argv) {
    std::string in_path;
    std::string out_path;
    std::string mode = "single";
    std::string look_name;
    std::string ultrahdr_path;
    std::string shader_dir;
    bool use_crop = false;
    bool sat_override = false;
    bool gain_override = false;
    bool mode_explicit = false;
    Rect crop{};
    LinearIspConfig cfg;

    for (int i = 2; i < argc; ++i) {
        std::string a = argv[i];
        if (a == "--in" && i + 1 < argc) {
            in_path = argv[++i];
        } else if (a == "--out" && i + 1 < argc) {
            out_path = argv[++i];
        } else if (a == "--mode" && i + 1 < argc) {
            mode = argv[++i];
            mode_explicit = true;
        } else if (a == "--look" && i + 1 < argc) {
            look_name = argv[++i];
        } else if (a == "--crop" && i + 1 < argc) {
            if (!parseCrop4(argv[++i], &crop)) return EXIT_FAILURE;
            use_crop = true;
        } else if (a == "--sat" && i + 1 < argc) {
            cfg.saturation = std::stof(argv[++i]);
            sat_override = true;
        } else if (a == "--cct" && i + 1 < argc) {
            cfg.cct_kelvin = std::stof(argv[++i]);
        } else if (a == "--gain" && i + 1 < argc) {
            cfg.analog_gain = std::stof(argv[++i]);
            gain_override = true;
        } else if (a == "--rl-iter" && i + 1 < argc) {
            cfg.rl_iterations = static_cast<uint32_t>(std::stoul(argv[++i]));
        } else if (a == "--ultrahdr" && i + 1 < argc) {
            ultrahdr_path = argv[++i];
        } else if (a == "--shader-dir" && i + 1 < argc) {
            shader_dir = argv[++i];
        }
    }
    if (in_path.empty()) {
        std::cerr << "develop requires --in <file.dng|file.mraw>\n";
        return EXIT_FAILURE;
    }
    if (!look_name.empty()) {
        float saved_sat = cfg.saturation;
        LookPreset preset;
        Status lst = endsWith(look_name, ".json")
                         ? loadLookPresetJsonFile(look_name, &preset)
                         : createBuiltinLookPreset(look_name, &preset);
        if (!lst.ok()) {
            std::cerr << "look preset failed: " << lst.message << "\n";
            return EXIT_FAILURE;
        }
        applyLookPresetToConfig(preset, &cfg);
        if (sat_override) {
            cfg.saturation = saved_sat;
        }
    }

    auto t0 = std::chrono::steady_clock::now();
    auto profile = createImx766MindOneProfile();
    VulkanIspConfig vk_cfg;
    if (!shader_dir.empty()) {
        vk_cfg.shader_search_dirs.insert(vk_cfg.shader_search_dirs.begin(), shader_dir);
    }
    VulkanIspPipeline pipe(vk_cfg);
    pipe.initialize();

    RgbImageF32 hdr_lin;
    RgbImageU8 srgb;
    RawImage out_raw;
    DngMetadata dng_meta;
    float snr_gain_db = 0.0f;

    if (endsWith(in_path, ".mraw")) {
        MrawBurstContainer burst;
        Status st = readMrawFile(in_path, &burst);
        if (!st.ok()) {
            std::cerr << "readMrawFile failed: " << st.message << "\n";
            return EXIT_FAILURE;
        }
        std::vector<RawImage> raws;
        raws.reserve(burst.frames.size());
        for (const auto& f : burst.frames) {
            raws.push_back(f.raw);
        }
        if (!gain_override) {
            cfg.analog_gain = burst.frames[0].analog_gain;
        }

        if (mode == "mfsr") {
            WronskiMfsrConfig mcfg;
            st = pipe.processMfsrBurst(raws, profile, mcfg, cfg, &hdr_lin, &srgb);
            if (!st.ok()) {
                std::cerr << "MFSR failed: " << st.message << "\n";
                return EXIT_FAILURE;
            }
            out_raw = raws[0];
        } else if (mode == "hdrplus" || (!mode_explicit && raws.size() > 1U)) {
            BurstAlignConfig bcfg;
            bcfg.analog_gain = cfg.analog_gain;
            BurstMergeResult mres;
            st = pipe.processHdrPlusBurst(raws, profile, bcfg, cfg, &hdr_lin, &srgb, &mres);
            if (!st.ok()) {
                std::cerr << "HDR+ failed: " << st.message << "\n";
                return EXIT_FAILURE;
            }
            snr_gain_db = mres.estimated_snr_gain_db;
            out_raw = std::move(mres.merged_raw);
        } else {
            st = pipe.process(raws[0], profile, cfg, &hdr_lin, &srgb);
            if (!st.ok()) {
                std::cerr << "ISP failed: " << st.message << "\n";
                return EXIT_FAILURE;
            }
            out_raw = raws[0];
        }
    } else {
        Status st = use_crop ? readDngCrop(in_path, crop, &out_raw, &dng_meta)
                             : readDngFile(in_path, &out_raw, &dng_meta);
        if (!st.ok()) {
            std::cerr << "readDng failed: " << st.message << "\n";
            return EXIT_FAILURE;
        }
        if (dng_meta.has_gain_map) {
            cfg.custom_lsc.grid_w = dng_meta.gain_map_width;
            cfg.custom_lsc.grid_h = dng_meta.gain_map_height;
            cfg.custom_lsc.max_gain_clamp = 4.5f;
            cfg.custom_lsc.gains = dng_meta.gain_map_gains;
        }
        if (dng_meta.has_as_shot_neutral && dng_meta.as_shot_neutral[0] > 0.05f &&
            dng_meta.as_shot_neutral[2] > 0.05f) {
            float rg = dng_meta.as_shot_neutral[1] / dng_meta.as_shot_neutral[0];
            float bg = dng_meta.as_shot_neutral[1] / dng_meta.as_shot_neutral[2];
            float ratio = rg / std::max(bg, 0.1f);
            float cool_t = 1.0f - std::clamp((ratio - 1.15f) / 0.20f, 0.0f, 1.0f);
            rg *= (1.0f + 0.035f * cool_t);
            bg *= (1.0f - 0.075f * cool_t);
            cfg.wb_gains = {rg, 1.0f, bg};
        }
        st = pipe.process(out_raw, profile, cfg, &hdr_lin, &srgb);
        if (!st.ok()) {
            std::cerr << "ISP failed: " << st.message << "\n";
            return EXIT_FAILURE;
        }
    }

    if (!out_path.empty()) {
        Status wst;
        if (endsWith(out_path, ".dng")) {
            dng_meta.color_matrix1 = profile.dng_color_matrix1;
            dng_meta.color_matrix2 = profile.dng_color_matrix2;
            dng_meta.forward_matrix1 = profile.dng_forward_matrix1;
            dng_meta.forward_matrix2 = profile.dng_forward_matrix2;
            wst = writeDngFile(out_path, out_raw, dng_meta);
        } else if (endsWith(out_path, ".png")) {
            wst = writePngFile(out_path, srgb);
        } else {
            wst = writePpmFile(out_path, srgb);
        }
        if (!wst.ok()) {
            std::cerr << "output write failed: " << wst.message << "\n";
            return EXIT_FAILURE;
        }
    }

    float hdr_headroom = 0.0f;
    if (!ultrahdr_path.empty()) {
        UltraHdrGainmapImage gmap;
        Status gst = generateUltraHdrGainmap(hdr_lin, srgb, 4, &gmap);
        if (!gst.ok() || !writePgmGainmapFile(ultrahdr_path, gmap).ok()) {
            std::cerr << "UltraHDR gainmap write failed\n";
            return EXIT_FAILURE;
        }
        hdr_headroom = gmap.metadata.alternate_hdr_headroom;
    }

    auto metrics = evaluateIqMetrics(srgb);
    auto t1 = std::chrono::steady_clock::now();
    double ms = std::chrono::duration<double, std::milli>(t1 - t0).count();

    std::cout << std::fixed << std::setprecision(3)
              << "{\"in\":\"" << in_path << "\""
              << ",\"mode\":\"" << mode << "\""
              << ",\"width\":" << srgb.width
              << ",\"height\":" << srgb.height
              << ",\"elapsed_ms\":" << ms
              << ",\"snr_gain_db\":" << snr_gain_db
              << ",\"hdr_headroom_stops\":" << hdr_headroom
              << ",\"l_p5\":" << metrics.l_p5
              << ",\"l_p50\":" << metrics.l_p50
              << ",\"l_p95\":" << metrics.l_p95
              << ",\"shadow_crush_pct\":" << metrics.shadow_crush_pct
              << ",\"highlight_clip_pct\":" << metrics.highlight_clip_pct
              << ",\"highlight_chroma_err\":" << metrics.highlight_chroma_err
              << ",\"ee_overshoot_pct\":" << metrics.ee_overshoot_pct
              << ",\"hf_mf_shadow_ratio\":" << metrics.hf_mf_shadow_ratio
              << ",\"mtf50_proxy\":" << metrics.mtf50_proxy
              << ",\"snr_db\":" << metrics.snr_db
              << "}\n";
    return EXIT_SUCCESS;
}

int cmdGenLuts(int argc, char** argv) {
    std::string out_dir;
    uint32_t dim = 17;
    for (int i = 2; i < argc; ++i) {
        std::string a = argv[i];
        if (a == "--out-dir" && i + 1 < argc) {
            out_dir = argv[++i];
        } else if (a == "--dim" && i + 1 < argc) {
            dim = static_cast<uint32_t>(std::stoul(argv[++i]));
        }
    }
    if (out_dir.empty()) {
        std::cerr << "gen-luts requires --out-dir <dir>\n";
        return EXIT_FAILURE;
    }
    fs::create_directories(out_dir);
    for (const char* name : {"natural", "iphone_like", "vivid", "monochrome"}) {
        LookPreset p;
        Status st = createBuiltinLookPreset(name, &p, dim);
        if (!st.ok()) {
            std::cerr << "createBuiltinLookPreset failed: " << st.message << "\n";
            return EXIT_FAILURE;
        }
        fs::path dst = fs::path(out_dir) / (std::string(name) + ".cube");
        st = saveCubeLutFile(dst.string(), std::string("mindone_") + name, p.lut);
        if (!st.ok()) {
            std::cerr << "saveCubeLutFile failed: " << st.message << "\n";
            return EXIT_FAILURE;
        }
        std::cout << "OK " << dst.string() << " (" << p.lut.size << "^3)\n";
    }
    return EXIT_SUCCESS;
}

int cmdBench(int argc, char** argv) {
    std::string dir_path;
    uint32_t crop_w = 512;
    uint32_t crop_h = 512;
    bool full_frame = false;
    bool as_json = false;
    float sat = 1.10f;

    for (int i = 2; i < argc; ++i) {
        std::string a = argv[i];
        if (a == "--dir" && i + 1 < argc) {
            dir_path = argv[++i];
        } else if (a == "--crop" && i + 1 < argc) {
            if (!parseSize2(argv[++i], &crop_w, &crop_h)) return EXIT_FAILURE;
        } else if (a == "--full") {
            full_frame = true;
        } else if (a == "--sat" && i + 1 < argc) {
            sat = std::stof(argv[++i]);
        } else if (a == "--json") {
            as_json = true;
        }
    }
    if (dir_path.empty() || !fs::exists(dir_path)) {
        std::cerr << "bench requires existing --dir <raw_dir>\n";
        return EXIT_FAILURE;
    }

    std::vector<fs::path> dngs;
    for (const auto& entry : fs::directory_iterator(dir_path)) {
        if (entry.is_regular_file() && endsWith(entry.path().filename().string(), ".dng")) {
            dngs.push_back(entry.path());
        }
    }
    std::sort(dngs.begin(), dngs.end());
    if (dngs.empty()) {
        std::cerr << "no .dng files found in " << dir_path << "\n";
        return EXIT_FAILURE;
    }

    auto profile = createImx766MindOneProfile();
    LinearIspPipeline pipe;
    uint32_t passed = 0;
    double total_ms = 0.0;
    float max_overshoot = 0.0f;
    float max_hi_chroma = 0.0f;
    double snr_sum = 0.0;
    double mtf_sum = 0.0;

    if (as_json) {
        std::cout << "{\"files\":[\n";
    }
    for (size_t idx = 0; idx < dngs.size(); ++idx) {
        const auto& p = dngs[idx];
        auto t0 = std::chrono::steady_clock::now();
        RawImage raw;
        DngMetadata meta;
        Status st;
        if (full_frame) {
            st = readDngFile(p.string(), &raw, &meta);
        } else {
            RawImage probe;
            DngMetadata probe_meta;
            st = readDngCrop(p.string(), {0, 0, 16, 16}, &probe, &probe_meta);
            if (st.ok()) {
                uint32_t cw = std::min(crop_w, probe_meta.width);
                uint32_t ch = std::min(crop_h, probe_meta.height);
                uint32_t cx = ((probe_meta.width - cw) / 2U) & ~3U;
                uint32_t cy = ((probe_meta.height - ch) / 2U) & ~3U;
                st = readDngCrop(p.string(), {cx, cy, cw, ch}, &raw, &meta);
            }
        }
        if (!st.ok()) {
            std::cerr << "FAIL " << p.filename().string() << ": " << st.message << "\n";
            return EXIT_FAILURE;
        }

        LinearIspConfig cfg;
        cfg.saturation = sat;
        if (meta.has_gain_map) {
            cfg.custom_lsc.grid_w = meta.gain_map_width;
            cfg.custom_lsc.grid_h = meta.gain_map_height;
            cfg.custom_lsc.max_gain_clamp = 4.5f;
            cfg.custom_lsc.gains = meta.gain_map_gains;
        }
        if (meta.has_as_shot_neutral && meta.as_shot_neutral[0] > 0.05f &&
            meta.as_shot_neutral[2] > 0.05f) {
            cfg.wb_gains = {
                (meta.as_shot_neutral[1] / meta.as_shot_neutral[0]) * 1.05f,
                1.0f,
                (meta.as_shot_neutral[1] / meta.as_shot_neutral[2]) * 0.90f,
            };
        }

        RgbImageU8 srgb;
        st = pipe.process(raw, profile, cfg, nullptr, &srgb);
        if (!st.ok()) {
            std::cerr << "ISP FAIL " << p.filename().string() << ": " << st.message << "\n";
            return EXIT_FAILURE;
        }

        auto m = evaluateIqMetrics(srgb);
        auto t1 = std::chrono::steady_clock::now();
        double ms = std::chrono::duration<double, std::milli>(t1 - t0).count();
        total_ms += ms;
        max_overshoot = std::max(max_overshoot, m.ee_overshoot_pct);
        max_hi_chroma = std::max(max_hi_chroma, m.highlight_chroma_err);
        snr_sum += static_cast<double>(m.snr_db);
        mtf_sum += static_cast<double>(m.mtf50_proxy);
        passed++;

        if (as_json) {
            std::cout << std::fixed << std::setprecision(3)
                      << "  {\"name\":\"" << p.filename().string() << "\""
                      << ",\"full_w\":" << meta.width << ",\"full_h\":" << meta.height
                      << ",\"ms\":" << ms
                      << ",\"l_p5\":" << m.l_p5 << ",\"l_p50\":" << m.l_p50
                      << ",\"l_p95\":" << m.l_p95
                      << ",\"crush_pct\":" << m.shadow_crush_pct
                      << ",\"clip_pct\":" << m.highlight_clip_pct
                      << ",\"hi_chroma\":" << m.highlight_chroma_err
                      << ",\"overshoot_pct\":" << m.ee_overshoot_pct
                      << ",\"hf_mf\":" << m.hf_mf_shadow_ratio
                      << ",\"mtf50\":" << m.mtf50_proxy
                      << ",\"snr_db\":" << m.snr_db << "}"
                      << (idx + 1 < dngs.size() ? "," : "") << "\n";
        } else {
            std::cout << std::fixed << std::setprecision(2)
                      << p.filename().string() << " " << meta.width << "x" << meta.height
                      << " ms=" << ms
                      << " Lp5=" << m.l_p5 << " Lp50=" << m.l_p50 << " Lp95=" << m.l_p95
                      << " clip=" << m.highlight_clip_pct << "%"
                      << " hiChroma=" << m.highlight_chroma_err
                      << " over=" << m.ee_overshoot_pct << "%"
                      << " mtf=" << m.mtf50_proxy
                      << " snr=" << m.snr_db << "dB\n";
        }
    }

    double mean_snr = passed > 0 ? snr_sum / static_cast<double>(passed) : 0.0;
    double mean_mtf = passed > 0 ? mtf_sum / static_cast<double>(passed) : 0.0;
    if (as_json) {
        std::cout << "],\"summary\":{\"total\":" << dngs.size() << ",\"passed\":" << passed
                  << ",\"total_ms\":" << std::fixed << std::setprecision(2) << total_ms
                  << ",\"mean_ms\":" << (total_ms / static_cast<double>(passed))
                  << ",\"max_overshoot_pct\":" << max_overshoot
                  << ",\"max_highlight_chroma_err\":" << max_hi_chroma
                  << ",\"mean_snr_db\":" << mean_snr
                  << ",\"mean_mtf50_proxy\":" << mean_mtf << "}}\n";
    } else {
        std::cout << "SUMMARY: " << passed << "/" << dngs.size()
                  << " PASS, total_ms=" << std::fixed << std::setprecision(1) << total_ms
                  << ", mean_ms=" << (total_ms / static_cast<double>(passed))
                  << ", max_overshoot=" << std::setprecision(3) << max_overshoot << "%"
                  << ", max_hi_chroma=" << max_hi_chroma
                  << ", mean_snr=" << std::setprecision(2) << mean_snr << "dB"
                  << ", mean_mtf50=" << std::setprecision(3) << mean_mtf << "\n";
    }
    return EXIT_SUCCESS;
}

}

int main(int argc, char** argv) {
    if (argc < 2) {
        printUsage();
        return EXIT_FAILURE;
    }
    std::string cmd = argv[1];
    if (cmd == "probe") return cmdProbe(argc, argv);
    if (cmd == "grab-burst") return cmdGrabBurst(argc, argv);
    if (cmd == "af-sweep") return cmdAfSweep(argc, argv);
    if (cmd == "develop") return cmdDevelop(argc, argv);
    if (cmd == "gen-luts") return cmdGenLuts(argc, argv);
    if (cmd == "bench") return cmdBench(argc, argv);
    printUsage();
    return EXIT_FAILURE;
}
