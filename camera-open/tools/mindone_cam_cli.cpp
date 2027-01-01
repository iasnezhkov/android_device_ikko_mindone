/*
 * SPDX-FileCopyrightText: 2026 The LineageOS Project
 * SPDX-License-Identifier: Apache-2.0
 */

#include "mindone/cam/AiPhotoEngine.h"
#include "mindone/cam/BurstAlignMerge.h"
#include "mindone/cam/Imx766Eeprom.h"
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
#include "mindone/cam/hal/CameraProviderAidl.h"
#include "mindone/cam/hal/CameraSessionCore.h"
#include "mindone/cam/hal/MtkIsp6sLegacyBackend.h"
#include "mindone/cam/hal/OisController.h"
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
#include <thread>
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
        << "  sensor-diag [--mode 12mp|video|60fps|50mp] [--synthetic]\n"
        << "  eeprom-dump --out <file.bin> [--offset <N>] [--len <N>] [--parse] [--synthetic]\n"
        << "  ois-bench [--ms <N>] [--hz <N>] [--mode ois|center|off] [--power-sensor]\n"
        << "  grab-burst --frames <N> --out <file.mraw|dir> [--mode 12mp|video|60fps|50mp]\n"
        << "             [--test-pattern] [--exposure-ms <F>] [--gain <F>] [--vcm <N>]\n"
        << "             [--auto-ae] [--ae-iters <N>] [--antiflicker 50|60] [--auto-af] [--eeprom <file.bin>] [--synthetic]\n"
        << "  af-sweep [--vcm-min <A>] [--vcm-max <B>] [--step <S>] [--out <csv>] [--vcm-only] [--synthetic]\n"
        << "  develop --in <file.dng|file.mraw> --out <out.png|out.ppm|out.dng> [--mode single|hdrplus|mfsr]\n"
        << "          [--look natural|iphone_like|vivid|monochrome] [--crop x,y,w,h] [--sat 1.10]\n"
        << "          [--cct 5200] [--awb auto|daylight|r,g,b] [--eeprom <file.bin>] [--eeprom-lsc]\n"
        << "          [--cas 0.65] [--cas-coring 0.005] [--detail 0.22] [--sci 0.65]\n"
        << "          [--ai-models <dir>] [--ai-denoise] [--pmrid-iso <F>] [--pmrid-strength <F>]\n"
        << "          [--ai-lut] [--ai-lut-blend <F>] [--ai-awb] [--ai-no-opencl]\n"
        << "          [--gain 1.0] [--rl-iter 3] [--ultrahdr <gainmap.pgm>] [--shader-dir <dir>] [--cpu]\n"
        << "  provider-smoke [--camera 0|1] [--frames <N>] [--hdrplus] [--out-jpg <file.jpg>]\n"
        << "                 [--shader-dir <dir>] [--eeprom <file.bin>] [--synthetic]\n"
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

bool parseWbGains3(const std::string& arg, std::array<float, 3>* out) {
    float vals[3] = {1.0f, 1.0f, 1.0f};
    size_t start = 0;
    for (int i = 0; i < 3; ++i) {
        size_t comma = arg.find(',', start);
        if (i < 2 && comma == std::string::npos) return false;
        std::string part = (i < 2) ? arg.substr(start, comma - start) : arg.substr(start);
        vals[i] = std::stof(part);
        if (!std::isfinite(vals[i]) || vals[i] <= 0.05f || vals[i] > 16.0f) return false;
        start = comma + 1;
    }
    *out = {vals[0], vals[1], vals[2]};
    return true;
}

bool loadEepromFile(const std::string& path, Imx766EepromData* out) {
    std::ifstream fin(path, std::ios::binary);
    if (!fin.is_open()) {
        return false;
    }
    std::vector<uint8_t> blob((std::istreambuf_iterator<char>(fin)),
                              std::istreambuf_iterator<char>());
    return parseImx766Eeprom(blob, out).ok();
}

void normalizeLegacyBinnedGeometry(RawImage* raw, const SensorProfile& profile) {
    if (!raw || raw->is_quad_bayer) {
        return;
    }
    if (raw->sensor_full_width == profile.full_width &&
        raw->sensor_full_height == profile.full_height && raw->width > 0U && raw->height > 0U &&
        raw->width < profile.full_width && raw->height < profile.full_height) {
        const SensorMode* m = profile.findModeBySize(raw->width, raw->height);
        if (m) {
            const uint32_t bin_x = std::max(1U, m->crop.width / m->width);
            const uint32_t bin_y = std::max(1U, m->crop.height / m->height);
            raw->sensor_full_width = std::max(raw->width, profile.full_width / bin_x);
            raw->sensor_full_height = std::max(raw->height, profile.full_height / bin_y);
            raw->sensor_crop_x = m->crop.x / bin_x;
            raw->sensor_crop_y = m->crop.y / bin_y;
        } else {
            raw->sensor_full_width = raw->width;
            raw->sensor_full_height = raw->height;
            raw->sensor_crop_x = 0U;
            raw->sensor_crop_y = 0U;
        }
    }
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
    std::string eeprom_path;
    bool synthetic = false;
    bool test_pattern = false;
    bool set_exposure = false;
    bool auto_ae = false;
    bool auto_af = false;
    bool set_vcm = false;
    uint16_t manual_vcm = 361U;
    uint32_t ae_iters = 6U;
    uint32_t antiflicker_hz = 50U;
    double exposure_ms = 10.0;
    float analog_gain = 1.0f;
    for (int i = 2; i < argc; ++i) {
        std::string a = argv[i];
        if (a == "--frames" && i + 1 < argc) {
            frames = std::clamp(static_cast<uint32_t>(std::stoul(argv[++i])), 1U, 16U);
        } else if (a == "--out" && i + 1 < argc) {
            out_path = argv[++i];
        } else if (a == "--mode" && i + 1 < argc) {
            mode_name = argv[++i];
        } else if (a == "--eeprom" && i + 1 < argc) {
            eeprom_path = argv[++i];
        } else if (a == "--test-pattern") {
            test_pattern = true;
        } else if (a == "--exposure-ms" && i + 1 < argc) {
            exposure_ms = std::stod(argv[++i]);
            set_exposure = true;
        } else if (a == "--gain" && i + 1 < argc) {
            analog_gain = std::stof(argv[++i]);
            set_exposure = true;
        } else if (a == "--vcm" && i + 1 < argc) {
            manual_vcm = static_cast<uint16_t>(std::clamp(std::stoul(argv[++i]), 0UL, 1023UL));
            set_vcm = true;
        } else if (a == "--auto-ae") {
            auto_ae = true;
        } else if (a == "--auto-af") {
            auto_af = true;
        } else if (a == "--ae-iters" && i + 1 < argc) {
            ae_iters = std::clamp(static_cast<uint32_t>(std::stoul(argv[++i])), 1U, 12U);
        } else if (a == "--antiflicker" && i + 1 < argc) {
            antiflicker_hz = static_cast<uint32_t>(std::stoul(argv[++i]));
        } else if (a == "--synthetic") {
            synthetic = true;
        }
    }
    if (out_path.empty()) {
        std::cerr << "grab-burst requires --out <file.mraw|dir>\n";
        return EXIT_FAILURE;
    }

    auto profile = createImx766MindOneProfile();
    if (!eeprom_path.empty()) {
        Imx766EepromData ee;
        if (loadEepromFile(eeprom_path, &ee)) {
            applyImx766EepromToProfile(ee, &profile, false);
        }
    }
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
    if (test_pattern) {
        st = backend.setTestPattern(true);
        if (!st.ok()) {
            std::cerr << "setTestPattern failed: " << st.message << "\n";
            backend.close();
            return EXIT_FAILURE;
        }
    }
    st = backend.configureMode(*mode);
    if (!st.ok()) {
        std::cerr << "configureMode failed: " << st.message << "\n";
        backend.close();
        return EXIT_FAILURE;
    }
    if (set_exposure) {
        uint64_t exp_ns = static_cast<uint64_t>(std::max(exposure_ms, 0.1) * 1e6);
        st = backend.applyExposure(exp_ns, std::clamp(analog_gain, 1.0f, 64.0f));
        if (!st.ok()) {
            std::cerr << "applyExposure failed: " << st.message << "\n";
            backend.close();
            return EXIT_FAILURE;
        }
    }
    st = backend.startStreaming();
    if (!st.ok()) {
        std::cerr << "startStreaming failed: " << st.message << "\n";
        backend.close();
        return EXIT_FAILURE;
    }

    uint64_t final_exp_ns =
        set_exposure ? static_cast<uint64_t>(std::max(exposure_ms, 0.1) * 1e6) : 10000000ULL;
    float final_gain = set_exposure ? std::clamp(analog_gain, 1.0f, mode->max_analog_gain) : 1.0f;
    if (auto_ae && !test_pattern) {
        OpenThreeAEngine ae_engine(profile);
        uint64_t cur_exp_ns = final_exp_ns;
        float cur_gain = final_gain;
        if (!set_exposure) {
            cur_exp_ns = 10000000ULL;
            cur_gain = 2.0f;
            (void)backend.applyExposure(cur_exp_ns, cur_gain);
        }
        for (uint32_t it = 0; it < ae_iters; ++it) {
            CapturedFrame probe_f;
            for (uint32_t skip = 0; skip < 2U; ++skip) {
                if (!backend.dequeueFrame(&probe_f).ok()) {
                    break;
                }
            }
            if (!probe_f.raw.valid()) {
                break;
            }
            ThreeAInput in_3a;
            in_3a.frame_number = it;
            in_3a.af_mode = AfMode::Off;
            in_3a.antiflicker_hz = antiflicker_hz;
            in_3a.current_exposure_ns = cur_exp_ns;
            in_3a.current_analog_gain = cur_gain;
            in_3a.stats = extractStatsGridFromRaw(probe_f.raw, 32U, 24U);
            ThreeAOutput out_3a = ae_engine.process(in_3a);
            cur_exp_ns = out_3a.target_exposure_ns;
            cur_gain = std::clamp(out_3a.target_analog_gain, profile.min_analog_gain,
                                  mode->max_analog_gain);
            (void)backend.applyExposure(cur_exp_ns, cur_gain);
            if (out_3a.ae_state == AeState::Converged && it >= 1U) {
                break;
            }
        }
        for (uint32_t skip = 0; skip < 2U; ++skip) {
            CapturedFrame settle_f;
            if (!backend.dequeueFrame(&settle_f).ok()) {
                break;
            }
        }
        final_exp_ns = cur_exp_ns;
        final_gain = cur_gain;
    }

    uint16_t final_vcm = set_vcm ? manual_vcm : profile.vcm_gravity.infinity_code_horiz;
    double af_peak_sharp = 0.0;
    if (set_vcm) {
        (void)backend.moveTo(final_vcm);
        std::this_thread::sleep_for(std::chrono::milliseconds(30));
        CapturedFrame settle_f;
        (void)backend.dequeueFrame(&settle_f);
    } else if (auto_af && !test_pattern) {
        auto centerSharpness = [](const RawImage& r) -> double {
            if (!r.valid() || r.width < 64U || r.height < 64U) {
                return 0.0;
            }
            const uint32_t x0 = ((r.width * 2U) / 10U) & ~1U;
            const uint32_t x1 = ((r.width * 8U) / 10U) & ~1U;
            const uint32_t y0 = ((r.height * 2U) / 10U) & ~1U;
            const uint32_t y1 = ((r.height * 8U) / 10U) & ~1U;
            constexpr uint32_t kGrid = 12U;
            const uint32_t bw = std::max<uint32_t>(16U, ((x1 - x0) / kGrid) & ~1U);
            const uint32_t bh = std::max<uint32_t>(16U, ((y1 - y0) / kGrid) & ~1U);
            const uint32_t step = (r.width >= 6000U) ? 8U : 4U;
            auto box2 = [&](uint32_t x, uint32_t y) -> double {
                const size_t r0 = static_cast<size_t>(y) * r.width;
                const size_t r2 = static_cast<size_t>(y + 2U) * r.width;
                return 0.25 * (static_cast<double>(r.pixels[r0 + x]) +
                               static_cast<double>(r.pixels[r0 + x + 2U]) +
                               static_cast<double>(r.pixels[r2 + x]) +
                               static_cast<double>(r.pixels[r2 + x + 2U]));
            };
            std::vector<double> blocks;
            blocks.reserve(kGrid * kGrid);
            for (uint32_t by = 0; by < kGrid; ++by) {
                const uint32_t sy0 = y0 + by * bh;
                const uint32_t sy1 = std::min(y1, sy0 + bh);
                for (uint32_t bx = 0; bx < kGrid; ++bx) {
                    const uint32_t sx0 = x0 + bx * bw;
                    const uint32_t sx1 = std::min(x1, sx0 + bw);
                    double grad = 0.0;
                    uint64_t cnt = 0;
                    for (uint32_t y = sy0; y + 8U < sy1; y += step) {
                        for (uint32_t x = sx0; x + 8U < sx1; x += step) {
                            const double c = box2(x, y);
                            const double gx = box2(x + 4U, y) - c;
                            const double gy = box2(x, y + 4U) - c;
                            grad += gx * gx + gy * gy;
                            cnt++;
                        }
                    }
                    if (cnt > 0) {
                        blocks.push_back(std::sqrt(grad / static_cast<double>(cnt)));
                    }
                }
            }
            if (blocks.empty()) {
                return 0.0;
            }
            std::sort(blocks.begin(), blocks.end(), std::greater<double>());
            const size_t top_n = std::max<size_t>(1U, blocks.size() / 5U);
            double sum = 0.0;
            for (size_t i = 0; i < top_n; ++i) {
                sum += blocks[i];
            }
            return sum / static_cast<double>(top_n);
        };
        auto measureAtVcm = [&](uint16_t code, uint32_t avg_frames, double* out_s) -> bool {
            (void)backend.moveTo(code);
            std::this_thread::sleep_for(std::chrono::milliseconds(20));
            CapturedFrame af_f;
            for (uint32_t fl = 0; fl < 3U; ++fl) {
                if (!backend.dequeueFrame(&af_f).ok()) {
                    return false;
                }
            }
            double sum = 0.0;
            for (uint32_t k = 0; k < avg_frames; ++k) {
                if (!backend.dequeueFrame(&af_f).ok()) {
                    return false;
                }
                sum += centerSharpness(af_f.raw);
            }
            *out_s = sum / static_cast<double>(avg_frames);
            return true;
        };
        const uint16_t inf_c = profile.vcm_gravity.infinity_code_horiz;
        const uint16_t mac_c = profile.vcm_gravity.macro_code_horiz;
        const uint16_t v_lo = static_cast<uint16_t>(std::max<int32_t>(180, static_cast<int32_t>(inf_c) - 60));
        const uint16_t v_hi = static_cast<uint16_t>(std::min<int32_t>(700, static_cast<int32_t>(mac_c)));
        constexpr uint16_t c_step = 36U;
        uint16_t best_c = inf_c;
        double best_s = -1.0;
        for (uint32_t code = v_lo; code <= v_hi; code += c_step) {
            double s = 0.0;
            if (!measureAtVcm(static_cast<uint16_t>(code), 1U, &s)) {
                break;
            }
            if (s > best_s) {
                best_s = s;
                best_c = static_cast<uint16_t>(code);
            }
        }
        const uint16_t f_lo = static_cast<uint16_t>(std::max<int32_t>(v_lo, static_cast<int32_t>(best_c) - c_step));
        const uint16_t f_hi = static_cast<uint16_t>(std::min<int32_t>(v_hi, static_cast<int32_t>(best_c) + c_step));
        std::vector<std::pair<uint16_t, double>> fine_pts;
        for (uint32_t code = f_lo; code <= f_hi; code += 8U) {
            double s = 0.0;
            if (!measureAtVcm(static_cast<uint16_t>(code), 2U, &s)) {
                break;
            }
            fine_pts.push_back({static_cast<uint16_t>(code), s});
        }
        if (!fine_pts.empty()) {
            size_t bi = 0;
            for (size_t i = 1; i < fine_pts.size(); ++i) {
                if (fine_pts[i].second > fine_pts[bi].second) {
                    bi = i;
                }
            }
            best_c = fine_pts[bi].first;
            best_s = fine_pts[bi].second;
            if (bi > 0 && bi + 1 < fine_pts.size()) {
                const double y0 = fine_pts[bi - 1].second;
                const double y1 = fine_pts[bi].second;
                const double y2 = fine_pts[bi + 1].second;
                const double denom = (y0 - 2.0 * y1 + y2);
                if (denom < -1e-9) {
                    const double delta = std::clamp(0.5 * (y0 - y2) / denom, -0.5, 0.5);
                    best_c = static_cast<uint16_t>(std::clamp(
                        std::lround(static_cast<double>(best_c) + delta * 8.0),
                        static_cast<long>(v_lo), static_cast<long>(v_hi)));
                }
            }
        }
        final_vcm = best_c;
        af_peak_sharp = best_s;
        (void)backend.moveTo(final_vcm);
        std::this_thread::sleep_for(std::chrono::milliseconds(30));
        for (uint32_t skip = 0; skip < 3U; ++skip) {
            CapturedFrame settle_f;
            (void)backend.dequeueFrame(&settle_f);
        }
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
            backend.close();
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
    LegacySensorDiag diag;
    (void)backend.queryDiagnostics(&diag);
    backend.close();

    uint16_t raw_min = 65535U;
    uint16_t raw_max = 0U;
    double raw_sum = 0.0;
    const auto& pix = burst.frames[0].raw.pixels;
    for (uint16_t v : pix) {
        raw_min = std::min(raw_min, v);
        raw_max = std::max(raw_max, v);
        raw_sum += static_cast<double>(v);
    }
    double raw_mean = pix.empty() ? 0.0 : (raw_sum / static_cast<double>(pix.size()));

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

    std::cout << "{\"out\":\"" << jsonEscape(target.string()) << "\",\"frames\":"
              << burst.frames.size() << ",\"width\":" << burst.frames[0].raw.width
              << ",\"height\":" << burst.frames[0].raw.height << ",\"mode\":\"" << mode->name
              << "\",\"test_pattern\":" << (test_pattern ? "true" : "false")
              << ",\"sensor_id\":" << diag.sensor_id << ",\"crc_ecc_err\":" << diag.seninf_crc_ecc_err
              << ",\"pkt_cnt\":" << diag.seninf_pkt_cnt << ",\"mux_size\":" << diag.seninf_mux_size
              << ",\"cam_mux_chk\":" << diag.cam_mux_chk_res
              << ",\"pdaf_streaming\":" << (diag.pdaf_streaming ? "true" : "false")
              << ",\"mux1_size\":" << diag.seninf_mux1_size
              << ",\"cam_mux6_chk\":" << diag.cam_mux6_chk_res
              << ",\"mapped_iova\":" << diag.mapped_iova
              << ",\"exposure_ms\":" << std::fixed << std::setprecision(2)
              << (static_cast<double>(final_exp_ns) * 1e-6)
              << ",\"analog_gain\":" << final_gain
              << ",\"vcm_code\":" << final_vcm
              << ",\"af_sharpness\":" << af_peak_sharp
              << ",\"raw_min\":" << raw_min
              << ",\"raw_mean\":" << raw_mean
              << ",\"raw_max\":" << raw_max << "}\n";
    return EXIT_SUCCESS;
}

int cmdAfSweep(int argc, char** argv) {
    uint16_t vcm_min = 200;
    uint16_t vcm_max = 600;
    uint16_t step = 20;
    std::string out_csv;
    bool synthetic = false;
    bool vcm_only = false;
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
        } else if (a == "--vcm-only") {
            vcm_only = true;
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

    if (vcm_only) {
        uint32_t steps_ok = 0U;
        for (uint32_t code = vcm_min; code <= vcm_max; code += step) {
            st = backend.moveTo(static_cast<uint16_t>(code));
            if (!st.ok()) {
                std::cerr << "moveTo failed at " << code << ": " << st.message << "\n";
                backend.close();
                return EXIT_FAILURE;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(15));
            steps_ok++;
        }
        backend.close();
        std::cout << "{\"vcm_only\":true,\"vcm_min\":" << vcm_min << ",\"vcm_max\":" << vcm_max
                  << ",\"step\":" << step << ",\"steps_ok\":" << steps_ok << "}\n";
        return EXIT_SUCCESS;
    }

    st = backend.configureMode(profile.modes[0]);
    if (!st.ok() || !backend.startStreaming().ok()) {
        std::cerr << "af-sweep streaming start failed\n";
        backend.close();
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
    std::string eeprom_path;
    std::string awb_mode;
    std::string ai_models_dir;
    std::string ai_cache_dir = "/data/vendor/camera/mindone";
    bool use_crop = false;
    bool sat_override = false;
    bool gain_override = false;
    bool cct_override = false;
    bool eeprom_lsc = false;
    bool mode_explicit = false;
    bool force_cpu = false;
    bool ai_denoise = false;
    bool ai_lut = false;
    bool ai_awb = false;
    bool ai_opencl = true;
    float pmrid_iso_override = 0.0f;
    float pmrid_strength = 0.85f;
    float ai_lut_blend = 0.65f;
    float sci_strength = 0.0f;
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
            cct_override = true;
        } else if (a == "--awb" && i + 1 < argc) {
            awb_mode = argv[++i];
        } else if (a == "--eeprom" && i + 1 < argc) {
            eeprom_path = argv[++i];
        } else if (a == "--eeprom-lsc") {
            eeprom_lsc = true;
        } else if (a == "--gain" && i + 1 < argc) {
            cfg.analog_gain = std::stof(argv[++i]);
            gain_override = true;
        } else if (a == "--rl-iter" && i + 1 < argc) {
            cfg.rl_iterations = static_cast<uint32_t>(std::stoul(argv[++i]));
        } else if (a == "--cas" && i + 1 < argc) {
            cfg.cas_strength = std::stof(argv[++i]);
        } else if (a == "--cas-coring" && i + 1 < argc) {
            cfg.cas_coring = std::stof(argv[++i]);
        } else if (a == "--detail" && i + 1 < argc) {
            cfg.detail_boost = std::stof(argv[++i]);
        } else if (a == "--sci" && i + 1 < argc) {
            sci_strength = std::stof(argv[++i]);
        } else if (a == "--ai-models" && i + 1 < argc) {
            ai_models_dir = argv[++i];
        } else if (a == "--ai-cache" && i + 1 < argc) {
            ai_cache_dir = argv[++i];
        } else if (a == "--ai-denoise") {
            ai_denoise = true;
        } else if (a == "--pmrid-iso" && i + 1 < argc) {
            pmrid_iso_override = std::stof(argv[++i]);
        } else if (a == "--pmrid-strength" && i + 1 < argc) {
            pmrid_strength = std::stof(argv[++i]);
        } else if (a == "--ai-lut") {
            ai_lut = true;
        } else if (a == "--ai-lut-blend" && i + 1 < argc) {
            ai_lut_blend = std::stof(argv[++i]);
        } else if (a == "--ai-awb") {
            ai_awb = true;
        } else if (a == "--ai-no-opencl") {
            ai_opencl = false;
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

    auto t0 = std::chrono::steady_clock::now();
    auto profile = createImx766MindOneProfile();
    if (!eeprom_path.empty()) {
        Imx766EepromData ee;
        if (!loadEepromFile(eeprom_path, &ee)) {
            std::cerr << "failed parsing EEPROM file: " << eeprom_path << "\n";
            return EXIT_FAILURE;
        }
        applyImx766EepromToProfile(ee, &profile, eeprom_lsc);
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
        applyLookPresetToConfig(preset, profile, &cfg);
        if (sat_override) {
            cfg.saturation = saved_sat;
        }
    }
    VulkanIspConfig vk_cfg;
    vk_cfg.force_cpu_fallback = force_cpu;
    if (!shader_dir.empty()) {
        vk_cfg.shader_search_dirs.insert(vk_cfg.shader_search_dirs.begin(), shader_dir);
    }
    VulkanIspPipeline pipe(vk_cfg);
    pipe.initialize();

    AiPhotoEngine ai;
    const bool want_any_ai = ai_denoise || ai_lut || ai_awb || (sci_strength > 0.0f);
    if (want_any_ai) {
        AiPhotoConfig aicfg;
        if (!ai_models_dir.empty()) {
            aicfg.model_dir = ai_models_dir;
        }
        aicfg.cache_dir = ai_cache_dir;
        aicfg.enable_pmrid = ai_denoise;
        aicfg.enable_ia3dlut = ai_lut;
        aicfg.enable_c5_awb = ai_awb;
        aicfg.enable_sci_night = (sci_strength > 0.0f);
        aicfg.enable_selfie_mask = false;
        aicfg.pmrid_use_opencl = ai_opencl;
        aicfg.pmrid_strength = pmrid_strength;
        aicfg.ia3dlut_blend = ai_lut_blend;
        aicfg.sci_max_strength = sci_strength;
        (void)ai.initialize(aicfg);
    }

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
            RawImage r = f.raw;
            normalizeLegacyBinnedGeometry(&r, profile);
            raws.push_back(std::move(r));
        }
        if (!gain_override) {
            cfg.analog_gain = burst.frames[0].analog_gain;
        }

        std::string eff_awb = awb_mode;
        if (eff_awb.empty()) {
            eff_awb = cct_override ? "cct" : "auto";
        }
        if (eff_awb == "auto") {
            OpenThreeAEngine awb_eng(profile);
            ThreeAInput in_3a;
            in_3a.af_mode = AfMode::Off;
            in_3a.ae_lock = true;
            in_3a.stats = extractStatsGridFromRaw(raws[0], 32U, 24U);
            ThreeAOutput out_3a = awb_eng.process(in_3a);
            cfg.wb_gains = out_3a.wb_gains;
            if (!cct_override) {
                cfg.cct_kelvin = out_3a.estimated_cct;
            }
        } else if (eff_awb == "daylight") {
            cfg.cct_kelvin = cct_override ? cfg.cct_kelvin : 5200.0f;
            cfg.wb_gains = profile.interpolateWbGains(cfg.cct_kelvin);
        } else if (eff_awb == "cct") {
            cfg.wb_gains = profile.interpolateWbGains(cfg.cct_kelvin);
        } else {
            std::array<float, 3> manual_wb{};
            if (!parseWbGains3(eff_awb, &manual_wb)) {
                std::cerr << "invalid --awb (expected auto|daylight|r,g,b)\n";
                return EXIT_FAILURE;
            }
            cfg.wb_gains = manual_wb;
        }

        auto applyAiLutToCfg = [&](const RawImage& src_raw, LinearIspConfig* target_cfg) {
            if (ai_lut && ai.stats().ia3dlut_loaded) {
                RgbImageU8 thumb_256;
                AiPhotoEngine::buildFastThumbnail256FromRaw(src_raw, profile, *target_cfg,
                                                            &thumb_256);
                Lut3D adaptive_lut;
                const Lut3D* base_lut_ptr =
                    (target_cfg->enable_lut && target_cfg->lut.valid()) ? &target_cfg->lut : nullptr;
                if (ai.predictAdaptiveLut(thumb_256, base_lut_ptr, ai_lut_blend, &adaptive_lut)
                        .ok() &&
                    adaptive_lut.valid()) {
                    target_cfg->lut = std::move(adaptive_lut);
                    target_cfg->enable_lut = true;
                }
            }
        };
        if (mode == "mfsr") {
            applyAiLutToCfg(raws[0], &cfg);
            WronskiMfsrConfig mcfg;
            st = pipe.processMfsrBurst(raws, profile, mcfg, cfg, hdr_lin_ptr, &srgb);
            if (!st.ok()) {
                std::cerr << "MFSR failed: " << st.message << "\n";
                return EXIT_FAILURE;
            }
            out_raw = raws[0];
        } else if (mode == "hdrplus" || (!mode_explicit && raws.size() > 1U)) {
            mode = "hdrplus";
            applyAiLutToCfg(raws[0], &cfg);
            BurstAlignConfig bcfg;
            bcfg.analog_gain = cfg.analog_gain;
            bcfg.enable_spatial_wiener = !(ai_denoise && ai.stats().pmrid_loaded);
            BurstMergeResult mres;
            if (ai_denoise && ai.stats().pmrid_loaded) {
                st = mergeHdrPlusBurst(raws, profile, bcfg, &mres);
                if (!st.ok()) {
                    std::cerr << "HDR+ merge failed: " << st.message << "\n";
                    return EXIT_FAILURE;
                }
                const float eff_iso = (pmrid_iso_override > 0.0f)
                                          ? pmrid_iso_override
                                          : std::max(50.0f, (cfg.analog_gain * 100.0f) /
                                                                std::sqrt(static_cast<float>(raws.size())));
                (void)ai.denoiseBayerPmrid(&mres.merged_raw, profile, eff_iso, pmrid_strength);
                LinearIspConfig post_cfg = cfg;
                post_cfg.analog_gain =
                    std::max(1.0f, cfg.analog_gain / (std::sqrt(static_cast<float>(raws.size())) * 2.0f));
                st = pipe.process(mres.merged_raw, profile, post_cfg, hdr_lin_ptr, &srgb);
            } else {
                st = pipe.processHdrPlusBurst(raws, profile, bcfg, cfg, hdr_lin_ptr, &srgb, &mres);
            }
            if (!st.ok()) {
                std::cerr << "HDR+ failed: " << st.message << "\n";
                return EXIT_FAILURE;
            }
            snr_gain_db = mres.estimated_snr_gain_db;
            out_raw = std::move(mres.merged_raw);
        } else {
            RawImage single_raw = raws[0];
            LinearIspConfig single_cfg = cfg;
            applyAiLutToCfg(single_raw, &single_cfg);
            if (ai_denoise && ai.stats().pmrid_loaded) {
                const float eff_iso =
                    (pmrid_iso_override > 0.0f) ? pmrid_iso_override : (cfg.analog_gain * 100.0f);
                (void)ai.denoiseBayerPmrid(&single_raw, profile, eff_iso, pmrid_strength);
                single_cfg.analog_gain = std::max(1.0f, cfg.analog_gain * 0.45f);
            }
            st = pipe.process(single_raw, profile, single_cfg, hdr_lin_ptr, &srgb);
            if (!st.ok()) {
                std::cerr << "ISP failed: " << st.message << "\n";
                return EXIT_FAILURE;
            }
            out_raw = std::move(single_raw);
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
        if (ai_awb && ai.stats().c5_awb_loaded) {
            std::array<float, 3> ai_wb{};
            float ai_cct = cfg.cct_kelvin;
            if (ai.estimateNeuralAwb(out_raw, profile, &ai_wb, &ai_cct).ok()) {
                cfg.wb_gains = ai_wb;
                cfg.cct_kelvin = ai_cct;
            }
        }
        LinearIspConfig dng_cfg = cfg;
        if (ai_lut && ai.stats().ia3dlut_loaded) {
            RgbImageU8 thumb_256;
            AiPhotoEngine::buildFastThumbnail256FromRaw(out_raw, profile, dng_cfg, &thumb_256);
            Lut3D adaptive_lut;
            const Lut3D* base_lut_ptr =
                (dng_cfg.enable_lut && dng_cfg.lut.valid()) ? &dng_cfg.lut : nullptr;
            if (ai.predictAdaptiveLut(thumb_256, base_lut_ptr, ai_lut_blend, &adaptive_lut).ok() &&
                adaptive_lut.valid()) {
                dng_cfg.lut = std::move(adaptive_lut);
                dng_cfg.enable_lut = true;
            }
        }
        if (ai_denoise && ai.stats().pmrid_loaded) {
            const float eff_iso = (pmrid_iso_override > 0.0f)
                                      ? pmrid_iso_override
                                      : std::max(400.0f, cfg.analog_gain * 100.0f);
            (void)ai.denoiseBayerPmrid(&out_raw, profile, eff_iso, pmrid_strength);
            dng_cfg.analog_gain = std::max(1.0f, cfg.analog_gain * 0.45f);
        }
        st = pipe.process(out_raw, profile, dng_cfg, hdr_lin_ptr, &srgb);
        if (!st.ok()) {
            std::cerr << "ISP failed: " << st.message << "\n";
            return EXIT_FAILURE;
        }
    }

    if (sci_strength > 0.0f && srgb.valid()) {
        (void)ai.enhanceLowLightSci(&srgb, sci_strength);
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

    const auto aist = ai.stats();
    std::cout << std::fixed << std::setprecision(3)
              << "{\"in\":\"" << jsonEscape(in_path) << "\""
              << ",\"mode\":\"" << mode << "\""
              << ",\"width\":" << srgb.width
              << ",\"height\":" << srgb.height
              << ",\"elapsed_ms\":" << ms
              << ",\"used_gpu_device\":" << (vkt.used_gpu_device ? "true" : "false")
              << ",\"gpu_name\":\"" << jsonEscape(gpu_label) << "\""
              << ",\"hdr_merge_ms\":" << vkt.hdr_merge_ms
              << ",\"ai_pmrid_ms\":" << aist.last_pmrid_ms
              << ",\"ai_lut_ms\":" << aist.last_ia3dlut_ms
              << ",\"ai_c5_ms\":" << aist.last_c5_ms
              << ",\"ai_sci_ms\":" << aist.last_sci_ms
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
              << ",\"wb_gains\":[" << cfg.wb_gains[0] << "," << cfg.wb_gains[1] << ","
              << cfg.wb_gains[2] << "]"
              << ",\"cct_kelvin\":" << cfg.cct_kelvin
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
        applyLookPresetToConfig(preset, profile, &cfg);
        if (sat_override) {
            cfg.saturation = saved_sat;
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
        vt.collect_gpu_timestamps = true;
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
    if (no_ae) {
        cfg.enable_auto_exposure = false;
    }

    auto profile = createImx766MindOneProfile();
    if (!look_name.empty()) {
        LookPreset preset;
        Status lst = endsWith(look_name, ".json")
                         ? loadLookPresetJsonFile(look_name, &preset)
                         : createBuiltinLookPreset(look_name, &preset);
        if (!lst.ok()) {
            std::cerr << "look preset failed: " << lst.message << "\n";
            return EXIT_FAILURE;
        }
        applyLookPresetToConfig(preset, profile, &cfg);
    }
    RawImage raw;
    DngMetadata meta;
    Status st;
    if (endsWith(in_path, ".mraw")) {
        MrawBurstContainer burst;
        st = readMrawFile(in_path, &burst);
        if (!st.ok() || burst.frames.empty()) {
            std::cerr << "readMrawFile failed: " << st.message << "\n";
            return EXIT_FAILURE;
        }
        raw = std::move(burst.frames[0].raw);
        normalizeLegacyBinnedGeometry(&raw, profile);
        OpenThreeAEngine awb_eng(profile);
        ThreeAInput in_3a;
        in_3a.af_mode = AfMode::Off;
        in_3a.ae_lock = true;
        in_3a.stats = extractStatsGridFromRaw(raw, 32U, 24U);
        ThreeAOutput out_3a = awb_eng.process(in_3a);
        cfg.wb_gains = out_3a.wb_gains;
        cfg.cct_kelvin = out_3a.estimated_cct;
        cfg.analog_gain = burst.frames[0].analog_gain;
    } else {
        st = use_crop ? readDngCrop(in_path, crop, &raw, &meta)
                      : readDngFile(in_path, &raw, &meta);
        if (!st.ok()) {
            std::cerr << "readDng failed: " << st.message << "\n";
            return EXIT_FAILURE;
        }
        applyDngMetaToConfig(meta, &cfg);
    }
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

    auto profile = createImx766MindOneProfile();
    if (!look_name.empty()) {
        LookPreset preset;
        Status lst = endsWith(look_name, ".json")
                         ? loadLookPresetJsonFile(look_name, &preset)
                         : createBuiltinLookPreset(look_name, &preset);
        if (!lst.ok()) {
            std::cerr << "look preset failed: " << lst.message << "\n";
            return EXIT_FAILURE;
        }
        applyLookPresetToConfig(preset, profile, &cfg);
    }

    std::vector<RawImage> burst;
    DngMetadata first_meta{};
    bool used_synthetic_frames = false;

    if (!in_path.empty()) {
        if (endsWith(in_path, ".mraw")) {
            MrawBurstContainer mraw_burst;
            Status st = readMrawFile(in_path, &mraw_burst);
            if (!st.ok() || mraw_burst.frames.empty() || mraw_burst.frames[0].raw.is_quad_bayer) {
                std::cerr << "hdr-bench --in .mraw failed or quad-bayer not supported\n";
                return EXIT_FAILURE;
            }
            for (size_t i = 0; i < mraw_burst.frames.size() && burst.size() < frames; ++i) {
                RawImage r = mraw_burst.frames[i].raw;
                normalizeLegacyBinnedGeometry(&r, profile);
                burst.push_back(std::move(r));
            }
            cfg.analog_gain = mraw_burst.frames[0].analog_gain;
            OpenThreeAEngine awb_eng(profile);
            ThreeAInput in_3a;
            in_3a.af_mode = AfMode::Off;
            in_3a.ae_lock = true;
            in_3a.stats = extractStatsGridFromRaw(burst[0], 32U, 24U);
            ThreeAOutput out_3a = awb_eng.process(in_3a);
            cfg.wb_gains = out_3a.wb_gains;
            cfg.cct_kelvin = out_3a.estimated_cct;
            if (burst.size() == 1U) {
                used_synthetic_frames = true;
                const RawImage base = burst[0];
                const std::array<std::pair<int32_t, int32_t>, 7> shifts = {{
                    {2, 0}, {0, 2}, {-2, 2}, {2, -2}, {-2, 0}, {0, -2}, {4, 2},
                }};
                for (uint32_t f = 1U; f < frames; ++f) {
                    auto sh = shifts[(f - 1U) % shifts.size()];
                    burst.push_back(makeSyntheticShiftedFrame(base, sh.first, sh.second, f + 11U));
                }
            }
        } else {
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

int cmdSensorDiag(int argc, char** argv) {
    std::string mode_name = "12mp";
    bool synthetic = false;
    for (int i = 2; i < argc; ++i) {
        std::string a = argv[i];
        if (a == "--mode" && i + 1 < argc) {
            mode_name = argv[++i];
        } else if (a == "--synthetic") {
            synthetic = true;
        }
    }

    auto profile = createImx766MindOneProfile();
    const SensorMode* mode = profile.findMode(modeIdFromName(mode_name));
    if (!mode) {
        mode = &profile.modes[0];
    }

    std::shared_ptr<ILegacyMtkTransport> transport;
    if (synthetic) {
        transport = MtkIsp6sLegacyBackend::createSyntheticTransport(128, 96, 380);
    }
    MtkIsp6sLegacyBackend backend(LegacyMtkDevicePaths{}, transport);
    Status st = backend.open(profile);
    if (!st.ok()) {
        std::cerr << "sensor-diag open failed: " << st.message << "\n";
        return EXIT_FAILURE;
    }

    Status cfg_st = backend.configureMode(*mode);
    LegacySensorDiag diag;
    (void)backend.queryDiagnostics(&diag);

    std::vector<uint8_t> eeprom_head;
    Status ee_st = backend.readEeprom(0U, 16U, &eeprom_head);

    bool vcm_ok = backend.moveTo(240U).ok() && backend.moveTo(420U).ok() && backend.moveTo(240U).ok();

    OisController ois;
    OisStatusSnapshot ois_st{};
    bool ois_ok = ois.readStatus(&ois_st).ok();

    backend.close();

    std::cout << "{\"sensor_id\":" << diag.sensor_id
              << ",\"driver\":\"" << jsonEscape(diag.driver_name) << "\""
              << ",\"temperature_c\":" << std::fixed << std::setprecision(1) << diag.temperature_c
              << ",\"configure_ok\":" << (cfg_st.ok() ? "true" : "false")
              << ",\"mapped_iova\":" << diag.mapped_iova
              << ",\"mapped_size\":" << diag.mapped_size
              << ",\"eeprom_ok\":" << (ee_st.ok() ? "true" : "false")
              << ",\"eeprom_b0\":" << (eeprom_head.empty() ? 0 : static_cast<int>(eeprom_head[0]))
              << ",\"vcm_ok\":" << (vcm_ok ? "true" : "false")
              << ",\"ois_ok\":" << (ois_ok ? "true" : "false")
              << ",\"ois_powered\":" << (ois_st.powered ? "true" : "false")
              << ",\"ois_ready\":" << (ois_st.ready ? "true" : "false")
              << ",\"ois_chip_id\":" << ois_st.chip_id << "}\n";
    return cfg_st.ok() ? EXIT_SUCCESS : EXIT_FAILURE;
}

int cmdEepromDump(int argc, char** argv) {
    std::string out_path;
    uint16_t offset = 0U;
    size_t len = 8192U;
    bool synthetic = false;
    bool parse_blocks = false;
    for (int i = 2; i < argc; ++i) {
        std::string a = argv[i];
        if (a == "--out" && i + 1 < argc) {
            out_path = argv[++i];
        } else if (a == "--offset" && i + 1 < argc) {
            offset = static_cast<uint16_t>(std::stoul(argv[++i], nullptr, 0));
        } else if (a == "--len" && i + 1 < argc) {
            len = std::clamp<size_t>(std::stoul(argv[++i], nullptr, 0), 1U, 16384U);
        } else if (a == "--parse") {
            parse_blocks = true;
        } else if (a == "--synthetic") {
            synthetic = true;
        }
    }
    if (out_path.empty()) {
        std::cerr << "eeprom-dump requires --out <file.bin>\n";
        return EXIT_FAILURE;
    }

    auto profile = createImx766MindOneProfile();
    std::shared_ptr<ILegacyMtkTransport> transport;
    if (synthetic) {
        transport = MtkIsp6sLegacyBackend::createSyntheticTransport(64, 64, 300);
    }
    MtkIsp6sLegacyBackend backend(LegacyMtkDevicePaths{}, transport);
    Status st = backend.open(profile);
    if (!st.ok()) {
        std::cerr << "eeprom-dump open failed: " << st.message << "\n";
        return EXIT_FAILURE;
    }
    std::vector<uint8_t> data;
    st = backend.readEeprom(offset, len, &data);
    backend.close();
    if (!st.ok()) {
        std::cerr << "eeprom-dump read failed: " << st.message << "\n";
        return EXIT_FAILURE;
    }

    std::ofstream fout(out_path, std::ios::binary | std::ios::trunc);
    if (!fout.is_open()) {
        std::cerr << "failed opening output: " << out_path << "\n";
        return EXIT_FAILURE;
    }
    fout.write(reinterpret_cast<const char*>(data.data()), static_cast<std::streamsize>(data.size()));
    fout.flush();

    size_t non_zero = 0U;
    size_t non_ff = 0U;
    for (uint8_t b : data) {
        if (b != 0U) non_zero++;
        if (b != 0xFFU) non_ff++;
    }
    std::cout << "{\"out\":\"" << jsonEscape(out_path) << "\",\"offset\":" << offset
              << ",\"bytes\":" << data.size() << ",\"non_zero\":" << non_zero
              << ",\"non_ff\":" << non_ff;
    if (parse_blocks && offset == 0U) {
        Imx766EepromData ee;
        Status pst = parseImx766Eeprom(data, &ee);
        std::cout << ",\"parsed\":" << (pst.ok() ? "true" : "false")
                  << ",\"module_info_valid\":" << (ee.module_info_valid ? "true" : "false")
                  << ",\"date\":\"" << ee.year << "-" << static_cast<int>(ee.month) << "-"
                  << static_cast<int>(ee.day) << "\""
                  << ",\"module_id\":" << ee.module_id
                  << ",\"af_valid\":" << (ee.af_valid ? "true" : "false")
                  << ",\"af_infinity\":" << ee.af_infinity
                  << ",\"af_macro\":" << ee.af_macro
                  << ",\"awb_valid\":" << (ee.awb_valid ? "true" : "false")
                  << ",\"awb_unit_rg\":" << std::fixed << std::setprecision(4) << ee.awb_unit_rg
                  << ",\"awb_unit_bg\":" << ee.awb_unit_bg
                  << ",\"awb_r_ratio\":" << ee.awb_r_ratio
                  << ",\"awb_b_ratio\":" << ee.awb_b_ratio
                  << ",\"lsc_valid\":" << (ee.lsc_valid ? "true" : "false")
                  << ",\"lsc_grid\":[" << ee.lsc.grid_w << "," << ee.lsc.grid_h << "]"
                  << ",\"qsc_valid\":" << (ee.qsc_valid ? "true" : "false")
                  << ",\"qsc_bytes\":" << ee.qsc_bytes.size();
    }
    std::cout << "}\n";
    return EXIT_SUCCESS;
}

int cmdProviderSmoke(int argc, char** argv) {
    std::string camera_id = "0";
    std::string out_jpg;
    std::string shader_dir;
    std::string eeprom_path;
    uint32_t frames = 6U;
    bool hdrplus = false;
    bool synthetic = false;
    for (int i = 2; i < argc; ++i) {
        std::string a = argv[i];
        if (a == "--camera" && i + 1 < argc) {
            camera_id = argv[++i];
        } else if (a == "--frames" && i + 1 < argc) {
            frames = std::clamp(static_cast<uint32_t>(std::stoul(argv[++i])), 1U, 16U);
        } else if (a == "--hdrplus") {
            hdrplus = true;
        } else if (a == "--out-jpg" && i + 1 < argc) {
            out_jpg = argv[++i];
        } else if (a == "--shader-dir" && i + 1 < argc) {
            shader_dir = argv[++i];
        } else if (a == "--eeprom" && i + 1 < argc) {
            eeprom_path = argv[++i];
        } else if (a == "--synthetic") {
            synthetic = true;
        }
    }

    auto reg = SensorRegistry::createDefault();
    if (!eeprom_path.empty()) {
        if (const SensorProfile* existing = reg.find("sony_imx766_mindone")) {
            SensorProfile updated = *existing;
            Imx766EepromData ee;
            if (!loadEepromFile(eeprom_path, &ee)) {
                std::cerr << "provider-smoke failed parsing EEPROM: " << eeprom_path << "\n";
                return EXIT_FAILURE;
            }
            applyImx766EepromToProfile(ee, &updated, false);
            reg.registerProfile(std::move(updated));
        }
    }

    std::shared_ptr<ICaptureBackend> backend;
    if (synthetic) {
        auto tr = MtkIsp6sLegacyBackend::createSyntheticTransport(160, 120, 380);
        backend = std::make_shared<MtkIsp6sLegacyBackend>(LegacyMtkDevicePaths{}, tr);
    }

    auto core = std::make_shared<CameraProviderCore>(reg, backend);
    VulkanIspConfig vk_cfg;
    if (!shader_dir.empty()) {
        vk_cfg.shader_search_dirs.insert(vk_cfg.shader_search_dirs.begin(), shader_dir);
    }
    auto vk_isp = std::make_shared<VulkanIspPipeline>(vk_cfg);
    (void)vk_isp->initialize();
    core->setIspPipeline(vk_isp);

    auto ois = std::make_shared<OisController>();
    if (!synthetic && ois->isAvailable()) {
        core->setOisDriver(ois);
    }

    OpenCameraProviderService service(core);
    auto ids = service.getCameraIdList();
    std::shared_ptr<CameraSessionCore> session;
    Status st = core->openSession(camera_id, &session);
    if (!st.ok()) {
        std::cerr << "provider-smoke openSession failed: " << st.message << "\n";
        return EXIT_FAILURE;
    }

    std::vector<StreamConfig> streams = {
        {1, 1440, 1080, StreamFormat::Ycbcr420888, StreamUseCase::Preview, false, false},
        {2, 4096, 3072, StreamFormat::Blob, StreamUseCase::StillCapture, false, false},
    };
    if (synthetic) {
        streams[0].width = 160;
        streams[0].height = 120;
        streams[1].width = 160;
        streams[1].height = 120;
    }
    st = session->configureStreams(streams);
    if (!st.ok()) {
        std::cerr << "provider-smoke configureStreams failed: " << st.message << "\n";
        core->closeSession(camera_id);
        return EXIT_FAILURE;
    }

    auto t0 = std::chrono::steady_clock::now();
    CaptureResult last_res;
    for (uint32_t f = 1U; f <= frames; ++f) {
        CaptureRequest req;
        req.frame_number = f;
        req.af_mode = AfMode::ContinuousPicture;
        req.is_still_capture = (f == frames);
        req.enable_hdr_plus = hdrplus && (f == frames);
        req.hdr_burst_frames = 4U;
        if (f == frames) {
            req.output_stream_ids = {1, 2};
        } else {
            req.output_stream_ids = {1};
        }
        st = session->processCaptureRequest(req, &last_res);
        if (!st.ok()) {
            std::cerr << "provider-smoke frame " << f << " failed: " << st.message << "\n";
            core->closeSession(camera_id);
            return EXIT_FAILURE;
        }
    }
    auto t1 = std::chrono::steady_clock::now();
    double elapsed_ms = std::chrono::duration<double, std::milli>(t1 - t0).count();

    size_t jpeg_bytes = 0U;
    uint32_t jpeg_w = 0U;
    uint32_t jpeg_h = 0U;
    for (const auto& out_f : last_res.outputs) {
        if (out_f.format == StreamFormat::Blob && !out_f.jpeg_bytes.empty()) {
            jpeg_bytes = out_f.jpeg_bytes.size();
            jpeg_w = out_f.width;
            jpeg_h = out_f.height;
            if (!out_jpg.empty()) {
                std::ofstream fout(out_jpg, std::ios::binary | std::ios::trunc);
                fout.write(reinterpret_cast<const char*>(out_f.jpeg_bytes.data()),
                           static_cast<std::streamsize>(out_f.jpeg_bytes.size()));
            }
        }
    }

    core->closeSession(camera_id);
    std::cout << std::fixed << std::setprecision(2)
              << "{\"cameras\":" << ids.size()
              << ",\"camera_id\":\"" << jsonEscape(camera_id) << "\""
              << ",\"frames\":" << frames
              << ",\"elapsed_ms\":" << elapsed_ms
              << ",\"used_vulkan_gpu\":" << (last_res.used_vulkan_gpu ? "true" : "false")
              << ",\"used_hdr_plus\":" << (last_res.used_hdr_plus_burst ? "true" : "false")
              << ",\"hdr_frames_merged\":" << last_res.hdr_frames_merged
              << ",\"applied_exposure_ms\":" << (static_cast<double>(last_res.applied_exposure_ns) * 1e-6)
              << ",\"applied_gain\":" << last_res.applied_analog_gain
              << ",\"applied_vcm\":" << last_res.applied_vcm_code
              << ",\"wb_gains\":[" << last_res.three_a.wb_gains[0] << ","
              << last_res.three_a.wb_gains[1] << "," << last_res.three_a.wb_gains[2] << "]"
              << ",\"cct_kelvin\":" << last_res.three_a.estimated_cct
              << ",\"jpeg_width\":" << jpeg_w
              << ",\"jpeg_height\":" << jpeg_h
              << ",\"jpeg_bytes\":" << jpeg_bytes
              << "}\n";
    return jpeg_bytes > 0U ? EXIT_SUCCESS : EXIT_FAILURE;
}

int cmdOisBench(int argc, char** argv) {
    uint32_t duration_ms = 500U;
    uint32_t target_hz = 200U;
    std::string mode_str = "ois";
    bool power_sensor = false;
    for (int i = 2; i < argc; ++i) {
        std::string a = argv[i];
        if (a == "--ms" && i + 1 < argc) {
            duration_ms = std::clamp<uint32_t>(static_cast<uint32_t>(std::stoul(argv[++i])), 50U, 10000U);
        } else if (a == "--hz" && i + 1 < argc) {
            target_hz = std::clamp<uint32_t>(static_cast<uint32_t>(std::stoul(argv[++i])), 10U, 500U);
        } else if (a == "--mode" && i + 1 < argc) {
            mode_str = argv[++i];
        } else if (a == "--power-sensor") {
            power_sensor = true;
        }
    }

    auto profile = createImx766MindOneProfile();
    MtkIsp6sLegacyBackend backend;
    bool sensor_opened = false;
    if (power_sensor) {
        if (backend.open(profile).ok()) {
            sensor_opened = true;
            std::this_thread::sleep_for(std::chrono::milliseconds(150));
        }
    }

    OisController ois;
    (void)ois.setModeString(mode_str);
    OisStatusSnapshot snap{};
    bool status_ok = ois.readStatus(&snap).ok();
    if (sensor_opened) {
        for (int wait_i = 0; wait_i < 30 && (!status_ok || !snap.ready); ++wait_i) {
            std::this_thread::sleep_for(std::chrono::milliseconds(25));
            status_ok = ois.readStatus(&snap).ok();
        }
    }

    (void)ois.startPolling(target_hz);
    std::this_thread::sleep_for(std::chrono::milliseconds(duration_ms));
    ois.stopPolling();

    OisStatusSnapshot final_snap{};
    if (ois.readStatus(&final_snap).ok()) {
        snap = final_snap;
        status_ok = true;
    }

    std::vector<OisRawTelemetry> samples;
    (void)ois.drainTelemetry(&samples);
    OisPollStats stats = ois.pollStats();

    if (sensor_opened) {
        backend.close();
    }

    int16_t min_px = 0;
    int16_t max_px = 0;
    int16_t min_py = 0;
    int16_t max_py = 0;
    uint32_t tick_delta = 0U;
    if (!samples.empty()) {
        min_px = max_px = samples.front().px;
        min_py = max_py = samples.front().py;
        for (size_t i = 0; i < samples.size(); ++i) {
            const auto& s = samples[i];
            min_px = std::min(min_px, s.px);
            max_px = std::max(max_px, s.px);
            min_py = std::min(min_py, s.py);
            max_py = std::max(max_py, s.py);
            if (i > 0U) {
                tick_delta += (s.tick - samples[i - 1U].tick) & 0xFFFFU;
            }
        }
    }

    std::cout << "{\"status_ok\":" << (status_ok ? "true" : "false")
              << ",\"powered\":" << (snap.powered ? "true" : "false")
              << ",\"ready\":" << (snap.ready ? "true" : "false")
              << ",\"chip_id\":" << snap.chip_id
              << ",\"active_mode\":\"" << jsonEscape(snap.active_mode) << "\""
              << ",\"total_reads\":" << stats.total_reads
              << ",\"online_samples\":" << stats.online_samples
              << ",\"error_reads\":" << stats.error_reads
              << ",\"dropped\":" << stats.dropped_samples
              << ",\"effective_hz\":" << std::fixed << std::setprecision(1) << stats.effective_hz
              << ",\"tick_delta\":" << tick_delta
              << ",\"px_range\":[" << min_px << "," << max_px << "]"
              << ",\"py_range\":[" << min_py << "," << max_py << "]}\n";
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
    if (cmd == "sensor-diag") return cmdSensorDiag(argc, argv);
    if (cmd == "eeprom-dump") return cmdEepromDump(argc, argv);
    if (cmd == "ois-bench") return cmdOisBench(argc, argv);
    if (cmd == "grab-burst") return cmdGrabBurst(argc, argv);
    if (cmd == "af-sweep") return cmdAfSweep(argc, argv);
    if (cmd == "develop") return cmdDevelop(argc, argv);
    if (cmd == "provider-smoke") return cmdProviderSmoke(argc, argv);
    if (cmd == "gpu-bench") return cmdGpuBench(argc, argv);
    if (cmd == "video-bench") return cmdVideoBench(argc, argv);
    if (cmd == "hdr-bench") return cmdHdrBench(argc, argv);
    if (cmd == "gen-luts") return cmdGenLuts(argc, argv);
    if (cmd == "bench") return cmdBench(argc, argv);
    printUsage();
    return EXIT_FAILURE;
}
