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
#include "mindone/cam/TileWorkerPool.h"
#include "mindone/cam/UltraHdrGainmap.h"
#include "mindone/cam/VideoEisPipeline.h"
#include "mindone/cam/WronskiMfsr.h"
#include "mindone/cam/YuvEncoder.h"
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
#include <cstring>
#include <string>
#include <vector>

#if defined(__ANDROID__) && (!defined(__ANDROID_API__) || __ANDROID_API__ >= 26)
#include <android/hardware_buffer.h>
#endif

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
        << "          [--cct 5200] [--gain 1.0] [--rl-iter 3] [--ultrahdr <gainmap.pgm>] [--shader-dir <dir>] [--cpu]\n"
        << "  gpu-bench --in <file.dng> --shader-dir <dir> [--out-gpu <ppm|png>] [--out-cpu <ppm|png>]\n"
        << "            [--look natural|iphone_like|vivid|monochrome] [--crop x,y,w,h] [--sat 1.10]\n"
        << "            [--cct 5200] [--gain 1.0] [--rl-iter 3] [--json]\n"
        << "  video-bench --in <file.dng> --shader-dir <dir> [--size 1920x1080] [--frames 30]\n"
        << "              [--look natural|iphone_like|vivid|monochrome] [--crop x,y,w,h] [--json]\n"
        << "              [--ahb] zero-copy AHardwareBuffer -> Vulkan VkBuffer input (Android only);\n"
        << "              the frame header is normalised to black_level/bit_depth from the sensor\n"
        << "              profile, full frame = raw size, crop = 0,0 and is_quad_bayer = false,\n"
        << "              then checked byte-for-byte against the CPU-upload GPU path on frame 0\n"
        << "              [--no-ae] drop the host AE scan: --ahb --no-ae never maps or reads the\n"
        << "              imported buffer from the CPU, so the frame stays fully zero-touch\n"
        << "  hdr-bench [--dir <raw_dir> | --in <file.dng>] --shader-dir <dir> [--frames 4]\n"
        << "            [--out-gpu <png|ppm>] [--out-cpu <png|ppm>] [--look iphone_like]\n"
        << "            [--crop x,y,w,h] [--synthetic] [--json]\n"
        << "  gen-luts --out-dir <dir> [--dim 17]\n"
        << "  bench --dir <raw_dir> [--crop w,h] [--full] [--sat 1.10] [--json]\n";
}

std::string jsonEscape(const std::string& s) {
    std::string out;
    out.reserve(s.size());
    for (char c : s) {
        if (c == '"' || c == '\\') {
            out.push_back('\\');
        }
        if (static_cast<unsigned char>(c) >= 0x20U) {
            out.push_back(c);
        }
    }
    return out;
}

struct ParityMetrics {
    double mean_abs_diff = 0.0;
    uint32_t max_abs_diff = 0;
    double psnr_db = 99.99;
    double mean_delta_e = 0.0;
};

ParityMetrics computeParityMetrics(const RgbImageU8& a, const RgbImageU8& b) {
    ParityMetrics pm;
    if (!a.valid() || !b.valid() || a.width != b.width || a.height != b.height) {
        return pm;
    }
    std::array<double, 256> srgb_lut{};
    for (int i = 0; i < 256; ++i) {
        double c = static_cast<double>(i) / 255.0;
        srgb_lut[static_cast<size_t>(i)] =
            (c <= 0.04045) ? (c / 12.92) : std::pow((c + 0.055) / 1.055, 2.4);
    }
    auto labF = [](double t) -> double {
        return t > 0.008856 ? std::cbrt(t) : (7.787 * t + 16.0 / 116.0);
    };
    auto toLab = [&](uint8_t r8, uint8_t g8, uint8_t b8, double* L, double* ca, double* cb) {
        double rl = srgb_lut[r8];
        double gl = srgb_lut[g8];
        double bl = srgb_lut[b8];
        double x = (0.4124564 * rl + 0.3575761 * gl + 0.1804375 * bl) / 0.95047;
        double y = (0.2126729 * rl + 0.7151522 * gl + 0.0721750 * bl);
        double z = (0.0193339 * rl + 0.1191920 * gl + 0.9503041 * bl) / 1.08883;
        double fx = labF(x);
        double fy = labF(y);
        double fz = labF(z);
        *L = 116.0 * fy - 16.0;
        *ca = 500.0 * (fx - fy);
        *cb = 200.0 * (fy - fz);
    };

    const uint32_t w = a.width;
    const uint32_t h = a.height;
    const size_t npix = static_cast<size_t>(w) * h;
    TileWorkerPool pool(0);
    struct Acc {
        double abs_sum = 0.0;
        double sq_sum = 0.0;
        double de_sum = 0.0;
        uint32_t max_diff = 0;
    };
    std::vector<Acc> accs(pool.threadCount());
    const uint8_t* pa = a.rgb.data();
    const uint8_t* pb = b.rgb.data();

    pool.parallelFor(0U, h, 32U, [&](uint32_t y0, uint32_t y1, uint32_t wid) {
        auto& acc = accs[wid];
        size_t begin = static_cast<size_t>(y0) * w;
        size_t end = static_cast<size_t>(y1) * w;
        for (size_t i = begin; i < end; ++i) {
            size_t o = i * 3U;
            uint32_t dr = static_cast<uint32_t>(std::abs(static_cast<int>(pa[o + 0U]) -
                                                         static_cast<int>(pb[o + 0U])));
            uint32_t dg = static_cast<uint32_t>(std::abs(static_cast<int>(pa[o + 1U]) -
                                                         static_cast<int>(pb[o + 1U])));
            uint32_t db = static_cast<uint32_t>(std::abs(static_cast<int>(pa[o + 2U]) -
                                                         static_cast<int>(pb[o + 2U])));
            acc.abs_sum += static_cast<double>(dr + dg + db);
            acc.sq_sum += static_cast<double>(dr * dr + dg * dg + db * db);
            acc.max_diff = std::max({acc.max_diff, dr, dg, db});
            if (dr != 0U || dg != 0U || db != 0U) {
                double l1 = 0.0;
                double a1 = 0.0;
                double b1 = 0.0;
                double l2 = 0.0;
                double a2 = 0.0;
                double b2 = 0.0;
                toLab(pa[o + 0U], pa[o + 1U], pa[o + 2U], &l1, &a1, &b1);
                toLab(pb[o + 0U], pb[o + 1U], pb[o + 2U], &l2, &a2, &b2);
                double dl = l1 - l2;
                double da = a1 - a2;
                double dbv = b1 - b2;
                acc.de_sum += std::sqrt(dl * dl + da * da + dbv * dbv);
            }
        }
    });

    double abs_sum = 0.0;
    double sq_sum = 0.0;
    double de_sum = 0.0;
    uint32_t max_diff = 0;
    for (const auto& acc : accs) {
        abs_sum += acc.abs_sum;
        sq_sum += acc.sq_sum;
        de_sum += acc.de_sum;
        max_diff = std::max(max_diff, acc.max_diff);
    }
    const double nch = static_cast<double>(npix) * 3.0;
    pm.mean_abs_diff = abs_sum / nch;
    pm.max_abs_diff = max_diff;
    double mse = sq_sum / nch;
    pm.psnr_db = (mse > 1e-12) ? (10.0 * std::log10((255.0 * 255.0) / mse)) : 99.99;
    pm.mean_delta_e = de_sum / static_cast<double>(npix);
    return pm;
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
                  << ",\"vulkan_compute_active\":" << (!vki.using_cpu_fallback ? "true" : "false")
                  << ",\"gpu_name\":\"" << jsonEscape(vki.device_ready ? vki.device_name : "cpu_neon_fallback") << "\""
                  << ",\"vulkan_shaders_loaded\":" << vki.loaded_shader_count
                  << ",\"ahb_import_supported\":" << (vki.ahb_import_supported ? "true" : "false")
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
                  << " shaders_loaded=" << vki.loaded_shader_count
                  << " ahb_import=" << (vki.ahb_import_supported ? "yes" : "no") << "\n";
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
    bool force_cpu = false;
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
        } else if (a == "--cpu" || a == "--force-cpu") {
            force_cpu = true;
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
    vk_cfg.force_cpu_fallback = force_cpu;
    if (!shader_dir.empty()) {
        vk_cfg.shader_search_dirs.insert(vk_cfg.shader_search_dirs.begin(), shader_dir);
    }
    VulkanIspPipeline pipe(vk_cfg);
    pipe.initialize();

    RgbImageF32 hdr_lin;
    RgbImageF32* hdr_lin_ptr = ultrahdr_path.empty() ? nullptr : &hdr_lin;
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
            st = pipe.processMfsrBurst(raws, profile, mcfg, cfg, hdr_lin_ptr, &srgb);
            if (!st.ok()) {
                std::cerr << "MFSR failed: " << st.message << "\n";
                return EXIT_FAILURE;
            }
            out_raw = raws[0];
        } else if (mode == "hdrplus" || (!mode_explicit && raws.size() > 1U)) {
            BurstAlignConfig bcfg;
            bcfg.analog_gain = cfg.analog_gain;
            BurstMergeResult mres;
            st = pipe.processHdrPlusBurst(raws, profile, bcfg, cfg, hdr_lin_ptr, &srgb, &mres);
            if (!st.ok()) {
                std::cerr << "HDR+ failed: " << st.message << "\n";
                return EXIT_FAILURE;
            }
            snr_gain_db = mres.estimated_snr_gain_db;
            out_raw = std::move(mres.merged_raw);
        } else {
            st = pipe.process(raws[0], profile, cfg, hdr_lin_ptr, &srgb);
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
        st = pipe.process(out_raw, profile, cfg, hdr_lin_ptr, &srgb);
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
    const auto& vki = pipe.deviceInfo();
    const auto& vkt = pipe.lastTimings();
    std::string gpu_label = vki.device_ready ? vki.device_name : "cpu_neon_fallback";

    std::cout << std::fixed << std::setprecision(3)
              << "{\"in\":\"" << jsonEscape(in_path) << "\""
              << ",\"mode\":\"" << mode << "\""
              << ",\"width\":" << srgb.width
              << ",\"height\":" << srgb.height
              << ",\"elapsed_ms\":" << ms
              << ",\"used_gpu_device\":" << (vkt.used_gpu_device ? "true" : "false")
              << ",\"gpu_name\":\"" << jsonEscape(gpu_label) << "\""
              << ",\"hdr_merge_ms\":" << vkt.hdr_merge_ms
              << ",\"black_lsc_ms\":" << vkt.black_lsc_ms
              << ",\"demosaic_ms\":" << vkt.demosaic_ms
              << ",\"ltm_prep_ms\":" << vkt.ltm_prep_ms
              << ",\"ccm_tonemap_ms\":" << vkt.ccm_tonemap_ms
              << ",\"rl_deconv_ms\":" << vkt.rl_deconv_ms
              << ",\"readback_ms\":" << vkt.readback_ms
              << ",\"total_ms\":" << vkt.total_ms
              << ",\"strips\":" << vkt.strips_dispatched
              << ",\"verified_shaders\":" << vkt.verified_shaders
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

int cmdGpuBench(int argc, char** argv) {
    std::string in_path;
    std::string shader_dir;
    std::string out_gpu_path;
    std::string out_cpu_path;
    std::string look_name;
    bool use_crop = false;
    bool sat_override = false;
    bool as_json = false;
    Rect crop{};
    LinearIspConfig cfg;

    for (int i = 2; i < argc; ++i) {
        std::string a = argv[i];
        if (a == "--in" && i + 1 < argc) {
            in_path = argv[++i];
        } else if (a == "--shader-dir" && i + 1 < argc) {
            shader_dir = argv[++i];
        } else if (a == "--out-gpu" && i + 1 < argc) {
            out_gpu_path = argv[++i];
        } else if (a == "--out-cpu" && i + 1 < argc) {
            out_cpu_path = argv[++i];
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
        } else if (a == "--rl-iter" && i + 1 < argc) {
            cfg.rl_iterations = static_cast<uint32_t>(std::stoul(argv[++i]));
        } else if (a == "--json") {
            as_json = true;
        }
    }
    if (in_path.empty()) {
        std::cerr << "gpu-bench requires --in <file.dng>\n";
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

    RawImage raw;
    DngMetadata meta;
    Status st = use_crop ? readDngCrop(in_path, crop, &raw, &meta)
                         : readDngFile(in_path, &raw, &meta);
    if (!st.ok()) {
        std::cerr << "readDng failed: " << st.message << "\n";
        return EXIT_FAILURE;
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

    auto profile = createImx766MindOneProfile();
    VulkanIspConfig vk_cfg;
    if (!shader_dir.empty()) {
        vk_cfg.shader_search_dirs.insert(vk_cfg.shader_search_dirs.begin(), shader_dir);
    }
    VulkanIspPipeline vk_pipe(vk_cfg);
    st = vk_pipe.initialize();
    if (!st.ok()) {
        std::cerr << "Vulkan initialize failed: " << st.message << "\n";
        return EXIT_FAILURE;
    }

    RgbImageU8 gpu_srgb;
    auto tg0 = std::chrono::steady_clock::now();
    st = vk_pipe.process(raw, profile, cfg, nullptr, &gpu_srgb);
    auto tg1 = std::chrono::steady_clock::now();
    if (!st.ok()) {
        std::cerr << "Vulkan ISP failed: " << st.message << "\n";
        return EXIT_FAILURE;
    }
    double gpu_ms = std::chrono::duration<double, std::milli>(tg1 - tg0).count();
    const auto vki = vk_pipe.deviceInfo();
    const auto vkt = vk_pipe.lastTimings();

    LinearIspPipeline cpu_pipe;
    RgbImageU8 cpu_srgb;
    auto tc0 = std::chrono::steady_clock::now();
    st = cpu_pipe.process(raw, profile, cfg, nullptr, &cpu_srgb);
    auto tc1 = std::chrono::steady_clock::now();
    if (!st.ok()) {
        std::cerr << "CPU ISP failed: " << st.message << "\n";
        return EXIT_FAILURE;
    }
    double cpu_ms = std::chrono::duration<double, std::milli>(tc1 - tc0).count();

    auto writeImg = [](const std::string& p, const RgbImageU8& img) -> Status {
        return endsWith(p, ".png") ? writePngFile(p, img) : writePpmFile(p, img);
    };
    if (!out_gpu_path.empty()) {
        st = writeImg(out_gpu_path, gpu_srgb);
        if (!st.ok()) {
            std::cerr << "out-gpu write failed: " << st.message << "\n";
            return EXIT_FAILURE;
        }
    }
    if (!out_cpu_path.empty()) {
        st = writeImg(out_cpu_path, cpu_srgb);
        if (!st.ok()) {
            std::cerr << "out-cpu write failed: " << st.message << "\n";
            return EXIT_FAILURE;
        }
    }

    auto parity = computeParityMetrics(gpu_srgb, cpu_srgb);
    auto gpu_iq = evaluateIqMetrics(gpu_srgb);
    auto cpu_iq = evaluateIqMetrics(cpu_srgb);
    double speedup = cpu_ms / std::max(gpu_ms, 1e-3);
    std::string gpu_label = vki.device_ready ? vki.device_name : "cpu_neon_fallback";

    if (as_json) {
        std::cout << std::fixed << std::setprecision(3)
                  << "{\"in\":\"" << jsonEscape(in_path) << "\""
                  << ",\"width\":" << raw.width
                  << ",\"height\":" << raw.height
                  << ",\"look\":\"" << jsonEscape(look_name.empty() ? "default" : look_name) << "\""
                  << ",\"used_gpu_device\":" << (vkt.used_gpu_device ? "true" : "false")
                  << ",\"gpu_name\":\"" << jsonEscape(gpu_label) << "\""
                  << ",\"verified_shaders\":" << vkt.verified_shaders
                  << ",\"strips\":" << vkt.strips_dispatched
                  << ",\"gpu_ms\":" << gpu_ms
                  << ",\"cpu_ms\":" << cpu_ms
                  << ",\"speedup_ratio\":" << speedup
                  << ",\"black_lsc_ms\":" << vkt.black_lsc_ms
                  << ",\"demosaic_ms\":" << vkt.demosaic_ms
                  << ",\"ltm_prep_ms\":" << vkt.ltm_prep_ms
                  << ",\"ccm_tonemap_ms\":" << vkt.ccm_tonemap_ms
                  << ",\"rl_deconv_ms\":" << vkt.rl_deconv_ms
                  << ",\"readback_ms\":" << vkt.readback_ms
                  << ",\"total_ms\":" << vkt.total_ms
                  << ",\"mean_abs_diff\":" << parity.mean_abs_diff
                  << ",\"max_abs_diff\":" << parity.max_abs_diff
                  << ",\"psnr_db\":" << parity.psnr_db
                  << ",\"mean_delta_e\":" << parity.mean_delta_e
                  << ",\"gpu_snr_db\":" << gpu_iq.snr_db
                  << ",\"cpu_snr_db\":" << cpu_iq.snr_db
                  << ",\"gpu_mtf50\":" << gpu_iq.mtf50_proxy
                  << ",\"cpu_mtf50\":" << cpu_iq.mtf50_proxy
                  << "}\n";
    } else {
        std::cout << std::fixed << std::setprecision(2)
                  << "MindOne GPU vs CPU ISP Benchmark\n"
                  << "  input           : " << in_path << " (" << raw.width << "x" << raw.height
                  << ", look=" << (look_name.empty() ? "default" : look_name) << ")\n"
                  << "  gpu_device      : " << gpu_label
                  << " (used_gpu_device=" << (vkt.used_gpu_device ? "true" : "false")
                  << ", shaders=" << vkt.verified_shaders
                  << ", strips=" << vkt.strips_dispatched << ")\n"
                  << "  gpu_total_ms    : " << gpu_ms << " ms\n"
                  << "    black_lsc_ms  : " << vkt.black_lsc_ms << " ms\n"
                  << "    demosaic_ms   : " << vkt.demosaic_ms << " ms\n"
                  << "    ltm_prep_ms   : " << vkt.ltm_prep_ms << " ms\n"
                  << "    ccm_tonemap_ms: " << vkt.ccm_tonemap_ms << " ms\n"
                  << "    rl_deconv_ms  : " << vkt.rl_deconv_ms << " ms\n"
                  << "    readback_ms   : " << vkt.readback_ms << " ms\n"
                  << "  cpu_total_ms    : " << cpu_ms << " ms\n"
                  << "  speedup_ratio   : " << speedup << "x\n"
                  << "  parity          : mean_abs_diff=" << std::setprecision(3)
                  << parity.mean_abs_diff << " max_abs_diff=" << parity.max_abs_diff
                  << " PSNR=" << std::setprecision(2) << parity.psnr_db << " dB"
                  << " mean_delta_e=" << std::setprecision(3) << parity.mean_delta_e << "\n"
                  << "  iq_gpu          : snr=" << std::setprecision(2) << gpu_iq.snr_db
                  << " dB mtf50=" << std::setprecision(3) << gpu_iq.mtf50_proxy
                  << " over=" << gpu_iq.ee_overshoot_pct << "% hiChroma="
                  << gpu_iq.highlight_chroma_err << "\n"
                  << "  iq_cpu          : snr=" << std::setprecision(2) << cpu_iq.snr_db
                  << " dB mtf50=" << std::setprecision(3) << cpu_iq.mtf50_proxy
                  << " over=" << cpu_iq.ee_overshoot_pct << "% hiChroma="
                  << cpu_iq.highlight_chroma_err << "\n";
    }
    return EXIT_SUCCESS;
}

bool parseDimWxH(const std::string& s, uint32_t* w, uint32_t* h) {
    size_t pos = s.find('x');
    if (pos == std::string::npos) {
        pos = s.find('X');
    }
    if (pos == std::string::npos) {
        pos = s.find(',');
    }
    if (pos == std::string::npos) {
        return false;
    }
    *w = static_cast<uint32_t>(std::stoul(s.substr(0, pos)));
    *h = static_cast<uint32_t>(std::stoul(s.substr(pos + 1)));
    return *w >= 2U && *h >= 2U && (*w & 1U) == 0U && (*h & 1U) == 0U;
}

void applyDngMetaToConfig(const DngMetadata& meta, LinearIspConfig* cfg) {
    if (meta.has_gain_map) {
        cfg->custom_lsc.grid_w = meta.gain_map_width;
        cfg->custom_lsc.grid_h = meta.gain_map_height;
        cfg->custom_lsc.max_gain_clamp = 4.5f;
        cfg->custom_lsc.gains = meta.gain_map_gains;
    }
    if (meta.has_as_shot_neutral && meta.as_shot_neutral[0] > 0.05f &&
        meta.as_shot_neutral[2] > 0.05f) {
        float rg = meta.as_shot_neutral[1] / meta.as_shot_neutral[0];
        float bg = meta.as_shot_neutral[1] / meta.as_shot_neutral[2];
        float ratio = rg / std::max(bg, 0.1f);
        float cool_t = 1.0f - std::clamp((ratio - 1.15f) / 0.20f, 0.0f, 1.0f);
        rg *= (1.0f + 0.035f * cool_t);
        bg *= (1.0f - 0.075f * cool_t);
        cfg->wb_gains = {rg, 1.0f, bg};
    }
}

RawImage makeSyntheticShiftedFrame(const RawImage& base, int32_t dx_even, int32_t dy_even,
                                   uint32_t seed) {
    RawImage out = base;
    const uint32_t w = base.width;
    const uint32_t h = base.height;
    const int32_t sx = (dx_even / 2) * 2;
    const int32_t sy = (dy_even / 2) * 2;
    const long max_dn = std::clamp(static_cast<long>(std::lround(base.white_level)), 1L, 65535L);
    out.pixels.resize(static_cast<size_t>(w) * h);
    uint32_t state = seed * 747796405U + 2891336453U;
    for (uint32_t y = 0; y < h; ++y) {
        int32_t src_y = std::clamp(static_cast<int32_t>(y) + sy, 0, static_cast<int32_t>(h - 1U));
        if ((src_y & 1) != static_cast<int32_t>(y & 1U)) {
            src_y = std::clamp(src_y + ((y & 1U) ? 1 : -1), 0, static_cast<int32_t>(h - 1U));
        }
        const uint16_t* srow = base.pixels.data() + static_cast<size_t>(src_y) * w;
        uint16_t* drow = out.pixels.data() + static_cast<size_t>(y) * w;
        for (uint32_t x = 0; x < w; ++x) {
            int32_t src_x =
                std::clamp(static_cast<int32_t>(x) + sx, 0, static_cast<int32_t>(w - 1U));
            if ((src_x & 1) != static_cast<int32_t>(x & 1U)) {
                src_x = std::clamp(src_x + ((x & 1U) ? 1 : -1), 0, static_cast<int32_t>(w - 1U));
            }
            state = state * 1664525U + 1013904223U;
            int32_t n0 = static_cast<int32_t>((state >> 24U) & 7U) - 3;
            state = state * 1664525U + 1013904223U;
            int32_t n1 = static_cast<int32_t>((state >> 24U) & 7U) - 3;
            long v = static_cast<long>(srow[src_x]) + static_cast<long>(n0 + n1);
            drow[x] = static_cast<uint16_t>(std::clamp(v, 0L, max_dn));
        }
    }
    return out;
}

#if defined(__ANDROID__) && (!defined(__ANDROID_API__) || __ANDROID_API__ >= 26)
uint16_t ahbWhiteLevel(const RawImage& raw) {
    const float wl = std::isfinite(raw.white_level) ? raw.white_level : 1023.0f;
    return static_cast<uint16_t>(std::clamp(wl, 1.0f, 65535.0f));
}

RawImage normalizeRawForAhb(const RawImage& raw, const SensorProfile& profile) {
    RawImage out = raw;
    out.sensor_full_width = raw.width;
    out.sensor_full_height = raw.height;
    out.sensor_crop_x = 0U;
    out.sensor_crop_y = 0U;
    out.bit_depth = profile.bit_depth;
    out.is_quad_bayer = false;
    out.black_level = profile.black_level;
    out.white_level = static_cast<float>(ahbWhiteLevel(raw));
    return out;
}

uint32_t nv12MaxAbsDiff(const Nv12Image& a, const Nv12Image& b) {
    if (a.width != b.width || a.height != b.height || a.y_plane.size() != b.y_plane.size() ||
        a.uv_plane.size() != b.uv_plane.size()) {
        return 255U;
    }
    uint32_t worst = 0U;
    for (size_t i = 0; i < a.y_plane.size(); ++i) {
        const int32_t d = static_cast<int32_t>(a.y_plane[i]) - static_cast<int32_t>(b.y_plane[i]);
        worst = std::max(worst, static_cast<uint32_t>(d < 0 ? -d : d));
    }
    for (size_t i = 0; i < a.uv_plane.size(); ++i) {
        const int32_t d = static_cast<int32_t>(a.uv_plane[i]) - static_cast<int32_t>(b.uv_plane[i]);
        worst = std::max(worst, static_cast<uint32_t>(d < 0 ? -d : d));
    }
    return worst;
}

int runAhbVideoBench(const std::string& in_path, const RawImage& raw, const SensorProfile& profile,
                     const LinearIspConfig& cfg, const std::vector<RollingShutterMesh>& meshes,
                     uint32_t out_w, uint32_t out_h, uint32_t frames, bool as_json,
                     VulkanIspPipeline* vk_pipe) {
    const RawImage ahb_raw = normalizeRawForAhb(raw, profile);
    const uint16_t white_level = ahbWhiteLevel(raw);
    const uint64_t raw_npix = static_cast<uint64_t>(raw.width) * raw.height;
    const uint64_t blob_bytes = ((raw_npix + 1ULL) / 2ULL) * 4ULL;
    if (blob_bytes == 0ULL || blob_bytes > 0xFFFFFFFFULL) {
        std::cerr << "RAW frame does not fit an AHARDWAREBUFFER_FORMAT_BLOB allocation\n";
        return EXIT_FAILURE;
    }
    if (static_cast<uint64_t>(raw.pixels.size()) != raw_npix) {
        std::cerr << "RAW16 plane size " << raw.pixels.size() << " does not match " << raw.width
                  << "x" << raw.height << "\n";
        return EXIT_FAILURE;
    }
    if (!vk_pipe->deviceInfo().ahb_import_supported) {
        std::cerr << "zero-copy AHardwareBuffer import is unsupported on this Vulkan device\n";
        return EXIT_FAILURE;
    }

    const bool host_ae_reads = cfg.enable_ltm && cfg.enable_auto_exposure;

    AHardwareBuffer_Desc desc{};
    desc.width = static_cast<uint32_t>(blob_bytes);
    desc.height = 1U;
    desc.layers = 1U;
    desc.format = AHARDWAREBUFFER_FORMAT_BLOB;
    desc.usage = AHARDWAREBUFFER_USAGE_GPU_DATA_BUFFER | AHARDWAREBUFFER_USAGE_CPU_WRITE_OFTEN;
    if (host_ae_reads) {
        desc.usage |= AHARDWAREBUFFER_USAGE_CPU_READ_OFTEN;
    }
    AHardwareBuffer* ahb = nullptr;
    if (AHardwareBuffer_allocate(&desc, &ahb) != 0 || ahb == nullptr) {
        std::cerr << "AHardwareBuffer_allocate failed for " << blob_bytes << " bytes\n";
        return EXIT_FAILURE;
    }

    void* mapped = nullptr;
    if (AHardwareBuffer_lock(ahb, AHARDWAREBUFFER_USAGE_CPU_WRITE_OFTEN, -1, nullptr, &mapped) !=
            0 ||
        mapped == nullptr) {
        std::cerr << "AHardwareBuffer_lock failed\n";
        AHardwareBuffer_release(ahb);
        return EXIT_FAILURE;
    }
    const size_t payload_bytes = raw.pixels.size() * sizeof(uint16_t);
    std::memcpy(mapped, raw.pixels.data(), payload_bytes);
    if (static_cast<size_t>(blob_bytes) > payload_bytes) {
        std::memset(static_cast<uint8_t*>(mapped) + payload_bytes, 0,
                    static_cast<size_t>(blob_bytes) - payload_bytes);
    }
    if (AHardwareBuffer_unlock(ahb, nullptr) != 0) {
        std::cerr << "AHardwareBuffer_unlock failed\n";
        AHardwareBuffer_release(ahb);
        return EXIT_FAILURE;
    }

    auto release_all = [&]() {
        vk_pipe->clearImportedBuffers();
        AHardwareBuffer_release(ahb);
    };

    auto runAhbFrame = [&](const RollingShutterMesh& mesh, Nv12Image* out_nv12,
                           VideoGpuTimings* out_vt) -> Status {
        return vk_pipe->processVideoFrameAhb(ahb, raw.width, raw.height, ahb_raw.cfa, white_level,
                                             profile, cfg, mesh, out_w, out_h, out_nv12, out_vt);
    };

    Nv12Image ahb_nv12;
    VideoGpuTimings warmup_vt{};
    Status st = runAhbFrame(meshes[0], &ahb_nv12, &warmup_vt);
    if (!st.ok() || !ahb_nv12.valid()) {
        std::cerr << "AHB video warmup failed: " << st.message << "\n";
        release_all();
        return EXIT_FAILURE;
    }

    Nv12Image ref_nv12;
    VideoGpuTimings ref_vt{};
    st = vk_pipe->processVideoFrame(ahb_raw, profile, cfg, meshes[0], out_w, out_h, &ref_nv12,
                                    &ref_vt);
    if (!st.ok() || !ref_nv12.valid()) {
        std::cerr << "CPU-upload GPU reference failed: " << st.message << "\n";
        release_all();
        return EXIT_FAILURE;
    }
    if (!ref_vt.used_gpu_device) {
        std::cerr << "CPU-upload reference fell back to the CPU ISP; parity is not comparable\n";
        release_all();
        return EXIT_FAILURE;
    }
    const uint32_t parity_max_diff = nv12MaxAbsDiff(ahb_nv12, ref_nv12);

    std::vector<double> frame_ms;
    frame_ms.reserve(frames);
    double sum_total = 0.0;
    double sum_upload = 0.0;
    double sum_kernel = 0.0;
    double sum_readback = 0.0;
    bool zero_copy_all = true;
    bool used_gpu = false;
    for (uint32_t f = 0; f < frames; ++f) {
        VideoGpuTimings vt{};
        st = runAhbFrame(meshes[f], &ahb_nv12, &vt);
        if (!st.ok() || !ahb_nv12.valid()) {
            std::cerr << "AHB video frame " << f << " failed: " << st.message << "\n";
            release_all();
            return EXIT_FAILURE;
        }
        frame_ms.push_back(vt.total_ms);
        sum_total += vt.total_ms;
        sum_upload += vt.upload_ms;
        sum_kernel += vt.gpu_kernel_ms;
        sum_readback += vt.readback_ms;
        zero_copy_all = zero_copy_all && vt.zero_copy_ahb;
        used_gpu = used_gpu || vt.used_gpu_device;
    }

    std::vector<double> sorted_ms = frame_ms;
    std::sort(sorted_ms.begin(), sorted_ms.end());
    const size_t p95_idx = std::min(
        sorted_ms.size() - 1U,
        static_cast<size_t>(std::ceil(0.95 * static_cast<double>(sorted_ms.size())) - 1.0));
    const double fcount = static_cast<double>(frames);
    const double avg_ms = sum_total / fcount;
    const double p95_ms = sorted_ms[p95_idx];
    const double avg_upload = sum_upload / fcount;
    const double avg_kernel = sum_kernel / fcount;
    const double avg_readback = sum_readback / fcount;
    const double sustained_fps = 1000.0 / std::max(avg_ms, 1e-3);
    const double no_readback_fps = 1000.0 / std::max(avg_ms - avg_readback, 1e-3);
    const double gpu_only_fps = avg_kernel > 1e-4 ? (1000.0 / avg_kernel) : sustained_fps;
    const size_t imported_slots = vk_pipe->importedBufferCount();
    const auto& vki = vk_pipe->deviceInfo();
    const std::string gpu_label = vki.device_ready ? vki.device_name : "cpu_neon_fallback";

    if (as_json) {
        std::cout << std::fixed << std::setprecision(3)
                  << "{\"in\":\"" << jsonEscape(in_path) << "\""
                  << ",\"mode\":\"ahb_zero_copy\""
                  << ",\"raw_width\":" << raw.width
                  << ",\"raw_height\":" << raw.height
                  << ",\"out_width\":" << out_w
                  << ",\"out_height\":" << out_h
                  << ",\"frames\":" << frames
                  << ",\"ahb_blob_bytes\":" << blob_bytes
                  << ",\"ahb_supported\":" << (vki.ahb_import_supported ? "true" : "false")
                  << ",\"zero_copy_ahb\":" << (zero_copy_all ? "true" : "false")
                  << ",\"host_ae_reads\":" << (host_ae_reads ? "true" : "false")
                  << ",\"used_gpu_device\":" << (used_gpu ? "true" : "false")
                  << ",\"gpu_name\":\"" << jsonEscape(gpu_label) << "\""
                  << ",\"imported_slots\":" << imported_slots
                  << ",\"avg_ms\":" << avg_ms
                  << ",\"p95_ms\":" << p95_ms
                  << ",\"avg_upload_ms\":" << avg_upload
                  << ",\"avg_gpu_kernel_ms\":" << avg_kernel
                  << ",\"avg_readback_ms\":" << avg_readback
                  << ",\"sustained_fps\":" << sustained_fps
                  << ",\"no_readback_fps\":" << no_readback_fps
                  << ",\"gpu_only_fps\":" << gpu_only_fps
                  << ",\"cpu_upload_ref_ms\":" << ref_vt.total_ms
                  << ",\"cpu_upload_ref_upload_ms\":" << ref_vt.upload_ms
                  << ",\"parity_max_diff\":" << parity_max_diff
                  << "}\n";
    } else {
        std::cout << std::fixed << std::setprecision(2)
                  << "MindOne Video ISP + EIS NV12 Benchmark (zero-copy AHardwareBuffer input)\n"
                  << "  input            : " << in_path << " (" << raw.width << "x" << raw.height
                  << " RAW16 -> " << out_w << "x" << out_h << " NV12, " << frames << " frames)\n"
                  << "  ahb_blob         : " << blob_bytes << " bytes, imported_slots="
                  << imported_slots << "\n"
                  << "  gpu_device       : " << gpu_label
                  << " (ahb_supported=" << (vki.ahb_import_supported ? "true" : "false")
                  << ", zero_copy_ahb=" << (zero_copy_all ? "true" : "false")
                  << ", used_gpu_device=" << (used_gpu ? "true" : "false")
                  << ", host_ae_reads=" << (host_ae_reads ? "true" : "false") << ")\n"
                  << "  avg_frame_ms     : " << avg_ms << " ms (p95=" << p95_ms
                  << " ms, sustained=" << sustained_fps << " fps)\n"
                  << "    upload_ms      : " << avg_upload << " ms\n"
                  << "    gpu_kernel_ms  : " << avg_kernel << " ms (gpu_only=" << gpu_only_fps
                  << " fps)\n"
                  << "    readback_ms    : " << avg_readback << " ms (no_readback="
                  << no_readback_fps << " fps)\n"
                  << "  cpu_upload_ref   : " << ref_vt.total_ms << " ms (upload_ms="
                  << ref_vt.upload_ms << " ms, speedup="
                  << (ref_vt.total_ms / std::max(avg_ms, 1e-3)) << "x)\n"
                  << "  nv12_parity      : parity_max_diff=" << parity_max_diff
                  << " (0 = bit-identical shader input)\n";
    }

    release_all();
    return parity_max_diff == 0U ? EXIT_SUCCESS : EXIT_FAILURE;
}
#endif

int cmdVideoBench(int argc, char** argv) {
    std::string in_path;
    std::string shader_dir;
    std::string look_name;
    uint32_t out_w = 1920U;
    uint32_t out_h = 1080U;
    uint32_t frames = 30U;
    bool use_crop = false;
    bool as_json = false;
    bool ahb_mode = false;
    bool no_ae = false;
    Rect crop{};
    LinearIspConfig cfg;

    for (int i = 2; i < argc; ++i) {
        std::string a = argv[i];
        if (a == "--in" && i + 1 < argc) {
            in_path = argv[++i];
        } else if (a == "--shader-dir" && i + 1 < argc) {
            shader_dir = argv[++i];
        } else if (a == "--size" && i + 1 < argc) {
            if (!parseDimWxH(argv[++i], &out_w, &out_h)) {
                std::cerr << "invalid --size (expected even WxH, e.g. 1920x1080)\n";
                return EXIT_FAILURE;
            }
        } else if (a == "--frames" && i + 1 < argc) {
            frames = std::max(1U, static_cast<uint32_t>(std::stoul(argv[++i])));
        } else if (a == "--look" && i + 1 < argc) {
            look_name = argv[++i];
        } else if (a == "--crop" && i + 1 < argc) {
            if (!parseCrop4(argv[++i], &crop)) return EXIT_FAILURE;
            use_crop = true;
        } else if (a == "--json") {
            as_json = true;
        } else if (a == "--ahb") {
            ahb_mode = true;
        } else if (a == "--no-ae") {
            no_ae = true;
        }
    }
    if (in_path.empty()) {
        std::cerr << "video-bench requires --in <file.dng>\n";
        return EXIT_FAILURE;
    }
    if (!look_name.empty()) {
        LookPreset preset;
        Status lst = endsWith(look_name, ".json")
                         ? loadLookPresetJsonFile(look_name, &preset)
                         : createBuiltinLookPreset(look_name, &preset);
        if (!lst.ok()) {
            std::cerr << "look preset failed: " << lst.message << "\n";
            return EXIT_FAILURE;
        }
        applyLookPresetToConfig(preset, &cfg);
    }
    if (no_ae) {
        cfg.enable_auto_exposure = false;
    }

    RawImage raw;
    DngMetadata meta;
    Status st = use_crop ? readDngCrop(in_path, crop, &raw, &meta)
                         : readDngFile(in_path, &raw, &meta);
    if (!st.ok()) {
        std::cerr << "readDng failed: " << st.message << "\n";
        return EXIT_FAILURE;
    }
    applyDngMetaToConfig(meta, &cfg);

    auto profile = createImx766MindOneProfile();
    VideoEisConfig eis_cfg;
    eis_cfg.frame_width = out_w;
    eis_cfg.frame_height = out_h;
    eis_cfg.focal_length_px = static_cast<float>(out_w) * 0.682f;
    eis_cfg.row_slices = 16U;
    eis_cfg.readout_time_ns = 11500000ULL;
    eis_cfg.smooth_alpha = 0.10f;
    eis_cfg.crop_margin = 0.12f;
    VideoEisPipeline eis(eis_cfg);

    constexpr uint64_t kGyroDtNs = 2500000ULL;
    constexpr uint64_t kFrameDtNs = 16666667ULL;
    const uint64_t sim_end_ns = (static_cast<uint64_t>(frames) + 8ULL) * kFrameDtNs;
    for (uint64_t t = 0; t <= sim_end_ns; t += kGyroDtNs) {
        double ts = static_cast<double>(t) * 1e-9;
        float shake_w = static_cast<float>(0.30 * std::cos(2.0 * 3.14159265 * 3.5 * ts));
        eis.pushGyroSample({t, {shake_w, 0.04f, 0.0f}});
        float ois_comp = static_cast<float>(-0.005 * std::sin(2.0 * 3.14159265 * 3.5 * ts));
        eis.pushOisSample({t, 0.0f, ois_comp});
    }

    std::vector<RollingShutterMesh> meshes(frames);
    for (uint32_t f = 0; f < frames; ++f) {
        uint64_t sof = (static_cast<uint64_t>(f) + 2ULL) * kFrameDtNs;
        st = eis.computeFrameMesh(sof, 4000000ULL, &meshes[f]);
        if (!st.ok()) {
            std::cerr << "EIS mesh failed: " << st.message << "\n";
            return EXIT_FAILURE;
        }
    }

    VulkanIspConfig vk_cfg;
    if (!shader_dir.empty()) {
        vk_cfg.shader_search_dirs.insert(vk_cfg.shader_search_dirs.begin(), shader_dir);
    }
    VulkanIspPipeline vk_pipe(vk_cfg);
    st = vk_pipe.initialize();
    if (!st.ok()) {
        std::cerr << "Vulkan initialize failed: " << st.message << "\n";
        return EXIT_FAILURE;
    }

    if (ahb_mode) {
#if defined(__ANDROID__) && (!defined(__ANDROID_API__) || __ANDROID_API__ >= 26)
        return runAhbVideoBench(in_path, raw, profile, cfg, meshes, out_w, out_h, frames, as_json,
                                &vk_pipe);
#else
        std::cerr << "video-bench --ahb needs Android: AHardwareBuffer is unavailable on this "
                     "host\n";
        return EXIT_FAILURE;
#endif
    }

    Nv12Image gpu_nv12;
    VideoGpuTimings warmup_vt{};
    st = vk_pipe.processVideoFrame(raw, profile, cfg, meshes[0], out_w, out_h, &gpu_nv12,
                                   &warmup_vt);
    if (!st.ok() || !gpu_nv12.valid()) {
        std::cerr << "video warmup failed: " << st.message << "\n";
        return EXIT_FAILURE;
    }

    std::vector<double> frame_ms;
    frame_ms.reserve(frames);
    double sum_total = 0.0;
    double sum_upload = 0.0;
    double sum_kernel = 0.0;
    double sum_readback = 0.0;
    bool used_gpu = false;
    for (uint32_t f = 0; f < frames; ++f) {
        VideoGpuTimings vt{};
        st = vk_pipe.processVideoFrame(raw, profile, cfg, meshes[f], out_w, out_h, &gpu_nv12, &vt);
        if (!st.ok() || !gpu_nv12.valid()) {
            std::cerr << "video frame " << f << " failed: " << st.message << "\n";
            return EXIT_FAILURE;
        }
        frame_ms.push_back(vt.total_ms);
        sum_total += vt.total_ms;
        sum_upload += vt.upload_ms;
        sum_kernel += vt.gpu_kernel_ms;
        sum_readback += vt.readback_ms;
        used_gpu = used_gpu || vt.used_gpu_device;
    }

    std::vector<double> sorted_ms = frame_ms;
    std::sort(sorted_ms.begin(), sorted_ms.end());
    size_t p95_idx = std::min(sorted_ms.size() - 1U,
                              static_cast<size_t>(std::ceil(0.95 * static_cast<double>(sorted_ms.size())) - 1.0));
    const double avg_ms = sum_total / static_cast<double>(frames);
    const double p95_ms = sorted_ms[p95_idx];
    const double avg_upload = sum_upload / static_cast<double>(frames);
    const double avg_kernel = sum_kernel / static_cast<double>(frames);
    const double avg_readback = sum_readback / static_cast<double>(frames);
    const double sustained_fps = 1000.0 / std::max(avg_ms, 1e-3);
    const double gpu_only_fps = avg_kernel > 1e-4 ? (1000.0 / avg_kernel) : sustained_fps;

    VulkanIspConfig cpu_cfg = vk_cfg;
    cpu_cfg.force_cpu_fallback = true;
    VulkanIspPipeline cpu_pipe(cpu_cfg);
    cpu_pipe.initialize();
    Nv12Image cpu_nv12;
    VideoGpuTimings cpu_vt{};
    st = cpu_pipe.processVideoFrame(raw, profile, cfg, meshes.back(), out_w, out_h, &cpu_nv12,
                                    &cpu_vt);
    if (!st.ok() || !cpu_nv12.valid()) {
        std::cerr << "CPU video reference failed: " << st.message << "\n";
        return EXIT_FAILURE;
    }

    RgbImageU8 gpu_rgb;
    RgbImageU8 cpu_rgb;
    if (!decodeNv12ToRgb(gpu_nv12, &gpu_rgb).ok() || !decodeNv12ToRgb(cpu_nv12, &cpu_rgb).ok()) {
        std::cerr << "NV12 decode failed\n";
        return EXIT_FAILURE;
    }
    double nv12_psnr = computeRgbPsnrDb(gpu_rgb, cpu_rgb);
    auto parity = computeParityMetrics(gpu_rgb, cpu_rgb);
    const auto& vki = vk_pipe.deviceInfo();
    std::string gpu_label = vki.device_ready ? vki.device_name : "cpu_neon_fallback";

    if (as_json) {
        std::cout << std::fixed << std::setprecision(3)
                  << "{\"in\":\"" << jsonEscape(in_path) << "\""
                  << ",\"raw_width\":" << raw.width
                  << ",\"raw_height\":" << raw.height
                  << ",\"out_width\":" << out_w
                  << ",\"out_height\":" << out_h
                  << ",\"frames\":" << frames
                  << ",\"used_gpu_device\":" << (used_gpu ? "true" : "false")
                  << ",\"gpu_name\":\"" << jsonEscape(gpu_label) << "\""
                  << ",\"nv12_valid\":" << (gpu_nv12.valid() ? "true" : "false")
                  << ",\"avg_ms\":" << avg_ms
                  << ",\"p95_ms\":" << p95_ms
                  << ",\"avg_upload_ms\":" << avg_upload
                  << ",\"avg_gpu_kernel_ms\":" << avg_kernel
                  << ",\"avg_readback_ms\":" << avg_readback
                  << ",\"sustained_fps\":" << sustained_fps
                  << ",\"gpu_only_fps\":" << gpu_only_fps
                  << ",\"cpu_ref_ms\":" << cpu_vt.total_ms
                  << ",\"psnr_db\":" << nv12_psnr
                  << ",\"mean_abs_diff\":" << parity.mean_abs_diff
                  << ",\"max_abs_diff\":" << parity.max_abs_diff
                  << ",\"mean_delta_e\":" << parity.mean_delta_e
                  << "}\n";
    } else {
        std::cout << std::fixed << std::setprecision(2)
                  << "MindOne Video ISP + Rolling-Shutter EIS NV12 Benchmark\n"
                  << "  input            : " << in_path << " (" << raw.width << "x" << raw.height
                  << " -> " << out_w << "x" << out_h << " NV12, " << frames << " frames)\n"
                  << "  gpu_device       : " << gpu_label
                  << " (used_gpu_device=" << (used_gpu ? "true" : "false")
                  << ", nv12_valid=" << (gpu_nv12.valid() ? "true" : "false") << ")\n"
                  << "  avg_frame_ms     : " << avg_ms << " ms (p95=" << p95_ms
                  << " ms, sustained=" << sustained_fps << " fps)\n"
                  << "    upload_ms      : " << avg_upload << " ms\n"
                  << "    gpu_kernel_ms  : " << avg_kernel << " ms (gpu_only=" << gpu_only_fps
                  << " fps)\n"
                  << "    readback_ms    : " << avg_readback << " ms\n"
                  << "  cpu_ref_ms       : " << cpu_vt.total_ms << " ms (speedup="
                  << (cpu_vt.total_ms / std::max(avg_ms, 1e-3)) << "x)\n"
                  << "  nv12_parity      : PSNR=" << nv12_psnr << " dB mean_abs_diff="
                  << std::setprecision(3) << parity.mean_abs_diff
                  << " max_abs_diff=" << parity.max_abs_diff
                  << " mean_delta_e=" << parity.mean_delta_e << "\n";
    }
    return EXIT_SUCCESS;
}

int cmdHdrBench(int argc, char** argv) {
    std::string dir_path;
    std::string in_path;
    std::string shader_dir;
    std::string out_gpu_path;
    std::string out_cpu_path;
    std::string look_name = "iphone_like";
    uint32_t frames = 4U;
    bool use_crop = false;
    bool force_synthetic = false;
    bool as_json = false;
    Rect crop{};
    LinearIspConfig cfg;

    for (int i = 2; i < argc; ++i) {
        std::string a = argv[i];
        if (a == "--dir" && i + 1 < argc) {
            dir_path = argv[++i];
        } else if (a == "--in" && i + 1 < argc) {
            in_path = argv[++i];
        } else if (a == "--shader-dir" && i + 1 < argc) {
            shader_dir = argv[++i];
        } else if (a == "--frames" && i + 1 < argc) {
            frames = std::max(2U, static_cast<uint32_t>(std::stoul(argv[++i])));
        } else if (a == "--out-gpu" && i + 1 < argc) {
            out_gpu_path = argv[++i];
        } else if (a == "--out-cpu" && i + 1 < argc) {
            out_cpu_path = argv[++i];
        } else if (a == "--look" && i + 1 < argc) {
            look_name = argv[++i];
        } else if (a == "--crop" && i + 1 < argc) {
            if (!parseCrop4(argv[++i], &crop)) return EXIT_FAILURE;
            use_crop = true;
        } else if (a == "--synthetic") {
            force_synthetic = true;
        } else if (a == "--json") {
            as_json = true;
        }
    }

    if (!look_name.empty()) {
        LookPreset preset;
        Status lst = endsWith(look_name, ".json")
                         ? loadLookPresetJsonFile(look_name, &preset)
                         : createBuiltinLookPreset(look_name, &preset);
        if (!lst.ok()) {
            std::cerr << "look preset failed: " << lst.message << "\n";
            return EXIT_FAILURE;
        }
        applyLookPresetToConfig(preset, &cfg);
    }

    auto profile = createImx766MindOneProfile();
    std::vector<RawImage> burst;
    DngMetadata first_meta{};
    bool used_synthetic_frames = false;

    if (!in_path.empty()) {
        RawImage base;
        Status st = use_crop ? readDngCrop(in_path, crop, &base, &first_meta)
                             : readDngFile(in_path, &base, &first_meta);
        if (!st.ok() || base.is_quad_bayer) {
            std::cerr << "hdr-bench --in failed or quad-bayer not supported for HDR+\n";
            return EXIT_FAILURE;
        }
        applyDngMetaToConfig(first_meta, &cfg);
        burst.push_back(base);
        used_synthetic_frames = true;
        const std::array<std::pair<int32_t, int32_t>, 7> shifts = {{
            {2, 0}, {0, 2}, {-2, 2}, {2, -2}, {-2, 0}, {0, -2}, {4, 2},
        }};
        for (uint32_t f = 1U; f < frames; ++f) {
            auto sh = shifts[(f - 1U) % shifts.size()];
            burst.push_back(makeSyntheticShiftedFrame(base, sh.first, sh.second, f + 11U));
        }
    } else if (!force_synthetic && !dir_path.empty()) {
        std::error_code dir_ec;
        if (!fs::exists(dir_path, dir_ec) || dir_ec) {
            std::cerr << "hdr-bench --dir does not exist: " << dir_path << "\n";
            return EXIT_FAILURE;
        }
        std::vector<fs::path> dngs;
        for (const auto& entry : fs::directory_iterator(dir_path)) {
            if (entry.is_regular_file() && endsWith(entry.path().filename().string(), ".dng")) {
                dngs.push_back(entry.path());
            }
        }
        std::sort(dngs.begin(), dngs.end());
        uint32_t target_w = 0U;
        uint32_t target_h = 0U;
        for (const auto& p : dngs) {
            if (burst.size() >= frames) {
                break;
            }
            RawImage probe;
            DngMetadata pm;
            if (!readDngCrop(p.string(), {0, 0, 16, 16}, &probe, &pm).ok()) {
                continue;
            }
            if (probe.is_quad_bayer) {
                continue;
            }
            if (target_w == 0U) {
                target_w = pm.width;
                target_h = pm.height;
            } else if (pm.width != target_w || pm.height != target_h) {
                continue;
            }
            RawImage raw;
            DngMetadata meta;
            Status st = use_crop ? readDngCrop(p.string(), crop, &raw, &meta)
                                 : readDngFile(p.string(), &raw, &meta);
            if (!st.ok()) {
                continue;
            }
            if (burst.empty()) {
                first_meta = meta;
                applyDngMetaToConfig(meta, &cfg);
            }
            burst.push_back(std::move(raw));
        }
        if (burst.size() == 1U) {
            used_synthetic_frames = true;
            const RawImage base = burst[0];
            for (uint32_t f = 1U; f < frames; ++f) {
                burst.push_back(makeSyntheticShiftedFrame(
                    base, static_cast<int32_t>((f & 1U) ? 2 : -2),
                    static_cast<int32_t>((f & 2U) ? 2 : 0), f + 23U));
            }
        }
    }

    if (burst.empty()) {
        used_synthetic_frames = true;
        uint32_t sw = use_crop ? crop.width : 1024U;
        uint32_t sh = use_crop ? crop.height : 768U;
        sw &= ~1U;
        sh &= ~1U;
        RawImage base;
        base.width = sw;
        base.height = sh;
        base.sensor_full_width = sw;
        base.sensor_full_height = sh;
        base.cfa = CfaPattern::Rggb;
        base.black_level = profile.black_level;
        base.white_level = profile.white_level;
        base.pixels.resize(static_cast<size_t>(sw) * sh);
        for (uint32_t y = 0; y < sh; ++y) {
            for (uint32_t x = 0; x < sw; ++x) {
                float u = static_cast<float>(x) / static_cast<float>(sw);
                float v = static_cast<float>(y) / static_cast<float>(sh);
                float sig = 0.20f + 0.35f * std::sin(u * 12.0f) * std::sin(v * 10.0f) +
                            (((x / 32U + y / 32U) & 1U) ? 0.12f : 0.0f);
                sig = std::clamp(sig, 0.05f, 0.85f);
                uint16_t dn = static_cast<uint16_t>(64.0f + sig * 900.0f);
                base.pixels[static_cast<size_t>(y) * sw + x] = dn;
            }
        }
        for (uint32_t f = 0; f < frames; ++f) {
            int32_t dx = (f == 0U) ? 0 : static_cast<int32_t>((f & 1U) ? 2 : -2);
            int32_t dy = (f == 0U) ? 0 : static_cast<int32_t>((f & 2U) ? 2 : 0);
            burst.push_back(makeSyntheticShiftedFrame(base, dx, dy, f + 41U));
        }
    }

    BurstAlignConfig bcfg;
    bcfg.analog_gain = cfg.analog_gain;
    bcfg.ref_frame_index = 0;

    VulkanIspConfig vk_cfg;
    if (!shader_dir.empty()) {
        vk_cfg.shader_search_dirs.insert(vk_cfg.shader_search_dirs.begin(), shader_dir);
    }
    VulkanIspPipeline vk_pipe(vk_cfg);
    Status st = vk_pipe.initialize();
    if (!st.ok()) {
        std::cerr << "Vulkan initialize failed: " << st.message << "\n";
        return EXIT_FAILURE;
    }

    RgbImageU8 gpu_srgb;
    BurstMergeResult gpu_merge;
    auto tg0 = std::chrono::steady_clock::now();
    st = vk_pipe.processHdrPlusBurst(burst, profile, bcfg, cfg, nullptr, &gpu_srgb, &gpu_merge);
    auto tg1 = std::chrono::steady_clock::now();
    if (!st.ok()) {
        std::cerr << "GPU HDR+ failed: " << st.message << "\n";
        return EXIT_FAILURE;
    }
    double gpu_total_ms = std::chrono::duration<double, std::milli>(tg1 - tg0).count();
    const auto vki = vk_pipe.deviceInfo();
    const auto vkt = vk_pipe.lastTimings();
    double gpu_merge_ms = vkt.hdr_merge_ms;
    double gpu_isp_ms = std::max(0.0, gpu_total_ms - gpu_merge_ms);

    BurstMergeResult cpu_merge;
    auto tc0 = std::chrono::steady_clock::now();
    st = mergeHdrPlusBurst(burst, profile, bcfg, &cpu_merge);
    auto tc1 = std::chrono::steady_clock::now();
    if (!st.ok()) {
        std::cerr << "CPU HDR+ merge failed: " << st.message << "\n";
        return EXIT_FAILURE;
    }
    LinearIspPipeline cpu_pipe;
    RgbImageU8 cpu_srgb;
    st = cpu_pipe.process(cpu_merge.merged_raw, profile, cfg, nullptr, &cpu_srgb);
    auto tc2 = std::chrono::steady_clock::now();
    if (!st.ok()) {
        std::cerr << "CPU HDR+ ISP failed: " << st.message << "\n";
        return EXIT_FAILURE;
    }
    double cpu_merge_ms = std::chrono::duration<double, std::milli>(tc1 - tc0).count();
    double cpu_isp_ms = std::chrono::duration<double, std::milli>(tc2 - tc1).count();
    double cpu_total_ms = cpu_merge_ms + cpu_isp_ms;

    auto writeImg = [](const std::string& p, const RgbImageU8& img) -> Status {
        return endsWith(p, ".png") ? writePngFile(p, img) : writePpmFile(p, img);
    };
    if (!out_gpu_path.empty()) {
        st = writeImg(out_gpu_path, gpu_srgb);
        if (!st.ok()) {
            std::cerr << "out-gpu write failed: " << st.message << "\n";
            return EXIT_FAILURE;
        }
    }
    if (!out_cpu_path.empty()) {
        st = writeImg(out_cpu_path, cpu_srgb);
        if (!st.ok()) {
            std::cerr << "out-cpu write failed: " << st.message << "\n";
            return EXIT_FAILURE;
        }
    }

    auto parity = computeParityMetrics(gpu_srgb, cpu_srgb);
    auto gpu_iq = evaluateIqMetrics(gpu_srgb);
    auto cpu_iq = evaluateIqMetrics(cpu_srgb);
    double speedup = cpu_total_ms / std::max(gpu_total_ms, 1e-3);
    double merge_speedup = cpu_merge_ms / std::max(gpu_merge_ms, 1e-3);
    std::string gpu_label = vki.device_ready ? vki.device_name : "cpu_neon_fallback";

    if (as_json) {
        std::cout << std::fixed << std::setprecision(3)
                  << "{\"width\":" << burst[0].width
                  << ",\"height\":" << burst[0].height
                  << ",\"frames\":" << burst.size()
                  << ",\"synthetic_burst\":" << (used_synthetic_frames ? "true" : "false")
                  << ",\"used_gpu_device\":" << (vkt.used_gpu_device ? "true" : "false")
                  << ",\"gpu_name\":\"" << jsonEscape(gpu_label) << "\""
                  << ",\"gpu_hdr_merge_ms\":" << gpu_merge_ms
                  << ",\"gpu_isp_ms\":" << gpu_isp_ms
                  << ",\"gpu_total_ms\":" << gpu_total_ms
                  << ",\"cpu_hdr_merge_ms\":" << cpu_merge_ms
                  << ",\"cpu_isp_ms\":" << cpu_isp_ms
                  << ",\"cpu_total_ms\":" << cpu_total_ms
                  << ",\"merge_speedup_ratio\":" << merge_speedup
                  << ",\"speedup_ratio\":" << speedup
                  << ",\"gpu_snr_gain_db\":" << gpu_merge.estimated_snr_gain_db
                  << ",\"cpu_snr_gain_db\":" << cpu_merge.estimated_snr_gain_db
                  << ",\"gpu_mean_shift_px\":" << gpu_merge.mean_abs_shift_px
                  << ",\"cpu_mean_shift_px\":" << cpu_merge.mean_abs_shift_px
                  << ",\"mean_abs_diff\":" << parity.mean_abs_diff
                  << ",\"max_abs_diff\":" << parity.max_abs_diff
                  << ",\"psnr_db\":" << parity.psnr_db
                  << ",\"mean_delta_e\":" << parity.mean_delta_e
                  << ",\"gpu_snr_db\":" << gpu_iq.snr_db
                  << ",\"cpu_snr_db\":" << cpu_iq.snr_db
                  << "}\n";
    } else {
        std::cout << std::fixed << std::setprecision(2)
                  << "MindOne GPU vs CPU HDR+ Burst Benchmark\n"
                  << "  burst            : " << burst.size() << "x " << burst[0].width << "x"
                  << burst[0].height
                  << (used_synthetic_frames ? " (synthetic/shifted)" : " (real DNG burst)")
                  << ", look=" << look_name << "\n"
                  << "  gpu_device       : " << gpu_label
                  << " (used_gpu_device=" << (vkt.used_gpu_device ? "true" : "false") << ")\n"
                  << "  gpu_total_ms     : " << gpu_total_ms << " ms (hdr_merge=" << gpu_merge_ms
                  << " ms, isp=" << gpu_isp_ms << " ms)\n"
                  << "  cpu_total_ms     : " << cpu_total_ms << " ms (hdr_merge=" << cpu_merge_ms
                  << " ms, isp=" << cpu_isp_ms << " ms)\n"
                  << "  speedup          : total=" << speedup << "x, merge=" << merge_speedup
                  << "x\n"
                  << "  snr_gain_db      : gpu=" << gpu_merge.estimated_snr_gain_db
                  << " dB, cpu=" << cpu_merge.estimated_snr_gain_db
                  << " dB (shift gpu=" << gpu_merge.mean_abs_shift_px
                  << " px, cpu=" << cpu_merge.mean_abs_shift_px << " px)\n"
                  << "  parity           : mean_abs_diff=" << std::setprecision(3)
                  << parity.mean_abs_diff << " max_abs_diff=" << parity.max_abs_diff
                  << " PSNR=" << std::setprecision(2) << parity.psnr_db << " dB"
                  << " mean_delta_e=" << std::setprecision(3) << parity.mean_delta_e << "\n"
                  << "  iq_snr_db        : gpu=" << std::setprecision(2) << gpu_iq.snr_db
                  << " dB, cpu=" << cpu_iq.snr_db << " dB\n";
    }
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
    std::error_code dir_ec;
    if (dir_path.empty() || !fs::exists(dir_path, dir_ec) || dir_ec) {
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
    if (cmd == "gpu-bench") return cmdGpuBench(argc, argv);
    if (cmd == "video-bench") return cmdVideoBench(argc, argv);
    if (cmd == "hdr-bench") return cmdHdrBench(argc, argv);
    if (cmd == "gen-luts") return cmdGenLuts(argc, argv);
    if (cmd == "bench") return cmdBench(argc, argv);
    printUsage();
    return EXIT_FAILURE;
}
