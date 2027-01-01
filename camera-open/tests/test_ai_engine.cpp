/*
 * SPDX-FileCopyrightText: 2026 The LineageOS Project
 * SPDX-License-Identifier: Apache-2.0
 */

#include "mindone/cam/AiPhotoEngine.h"
#include "mindone/cam/BurstAlignMerge.h"
#include "mindone/cam/Imx766Profile.h"
#include "mindone/cam/IspPipeline.h"
#include "mindone/cam/gpu/VulkanIspPipeline.h"
#include "mindone/cam/hal/CameraSessionCore.h"
#include "mindone/cam/hal/HallFlipMonitor.h"
#include "mindone/cam/hal/OisController.h"
#include "mindone/cam/hal/V4l2CaptureBackend.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <memory>
#include <numeric>
#include <random>
#include <string>
#include <thread>
#include <unistd.h>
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

class DarkTestTransport : public IV4l2Transport {
  public:
    uint16_t fill_dn = 105U;
    float gain = 10.0f;

    Status openDevices(const V4l2DevicePaths&) override { return Status::Ok(); }

    Status negotiateFormat(const SensorMode& mode, V4l2NegotiatedFormat* out_fmt) override {
        *out_fmt = V4l2CaptureBackend::computeFormatForMode(mode);
        return Status::Ok();
    }

    Status setStreaming(bool) override { return Status::Ok(); }

    Status pullFrame(const SensorProfile& profile, const SensorMode& mode,
                     uint64_t seq, CapturedFrame* out_frame) override {
        out_frame->sequence = seq;
        out_frame->sof_boottime_ns = 2000000000ULL + seq * 33333333ULL;
        out_frame->mode_id = mode.id;
        out_frame->vcm_code = 300;
        out_frame->exposure_ns = 25000000ULL;
        out_frame->analog_gain = gain;
        out_frame->raw.width = 64;
        out_frame->raw.height = 48;
        out_frame->raw.bit_depth = 10;
        out_frame->raw.cfa = profile.cfa;
        out_frame->raw.is_quad_bayer = mode.is_quad_bayer;
        out_frame->raw.black_level = profile.black_level;
        out_frame->raw.white_level = profile.white_level;
        out_frame->raw.pixels.resize(64U * 48U);
        for (uint32_t y = 0; y < 48U; ++y) {
            for (uint32_t x = 0; x < 64U; ++x) {
                uint16_t bump = ((x / 8U + y / 8U) & 1U) ? 24U : 0U;
                out_frame->raw.pixels[static_cast<size_t>(y) * 64U + x] =
                    static_cast<uint16_t>(fill_dn + bump);
            }
        }
        return Status::Ok();
    }

    void closeDevices() override {}
};

void testAiConfigJsonOverride() {
    AiPhotoConfig cfg;
    CHECK(!AiPhotoConfig::loadJsonOverride("/nonexistent/path/ai_override.json", &cfg).ok());

    const fs::path tmp = fs::temp_directory_path() / "mindone_test_ai_override.json";
    {
        std::ofstream ofs(tmp);
        CHECK(ofs.good());
        ofs << "{\n"
            << "  \"model_dir\": \"/tmp/custom_models\",\n"
            << "  \"cache_dir\": \"/tmp/custom_cache\",\n"
            << "  \"enable_pmrid\": false,\n"
            << "  \"enable_ia3dlut\": true,\n"
            << "  \"pmrid_use_opencl\": true,\n"
            << "  \"pmrid_min_gain\": 6.5,\n"
            << "  \"pmrid_min_gain_50mp\": 3.0,\n"
            << "  \"pmrid_strength\": 0.72,\n"
            << "  \"ia3dlut_blend\": 0.45,\n"
            << "  \"sci_max_strength\": 0.55,\n"
            << "  \"sci_min_illum\": 0.25\n"
            << "}\n";
    }
    CHECK(AiPhotoConfig::loadJsonOverride(tmp.string(), &cfg).ok());
    std::error_code ec;
    fs::remove(tmp, ec);

    CHECK(cfg.model_dir == "/tmp/custom_models");
    CHECK(cfg.cache_dir == "/tmp/custom_cache");
    CHECK(!cfg.enable_pmrid);
    CHECK(cfg.enable_ia3dlut);
    CHECK(cfg.pmrid_use_opencl);
    CHECK(std::fabs(cfg.pmrid_min_gain - 6.5f) < 1e-3f);
    CHECK(std::fabs(cfg.pmrid_min_gain_50mp - 3.0f) < 1e-3f);
    CHECK(std::fabs(cfg.pmrid_strength - 0.72f) < 1e-3f);
    CHECK(std::fabs(cfg.ia3dlut_blend - 0.45f) < 1e-3f);
    CHECK(std::fabs(cfg.sci_max_strength - 0.55f) < 1e-3f);
    CHECK(std::fabs(cfg.sci_min_illum - 0.25f) < 1e-3f);
}

void testC5LogUvHistogram() {
    RawImage raw;
    raw.width = 64;
    raw.height = 64;
    raw.bit_depth = 10;
    raw.cfa = CfaPattern::Rggb;
    raw.black_level = {64.0f, 64.0f, 64.0f, 64.0f};
    raw.white_level = 1023.0f;
    raw.pixels.resize(static_cast<size_t>(raw.width) * raw.height);

    for (uint32_t y = 0; y < raw.height; ++y) {
        for (uint32_t x = 0; x < raw.width; ++x) {
            uint16_t val = 300U;
            if ((y & 1U) == 0U && (x & 1U) == 0U) {
                val = static_cast<uint16_t>(260U + (x % 32U) * 4U);
            } else if ((y & 1U) == 1U && (x & 1U) == 1U) {
                val = static_cast<uint16_t>(220U + (y % 32U) * 3U);
            } else {
                val = static_cast<uint16_t>(380U + ((x + y) % 16U) * 6U);
            }
            if (x < 8U && y < 8U) {
                val = 1020U;
            }
            raw.pixels[static_cast<size_t>(y) * raw.width + x] = val;
        }
    }

    std::vector<float> hist;
    AiPhotoEngine::buildC5LogUvHistogram(raw, &hist);
    CHECK(hist.size() == 2U * 64U * 64U);

    double s0 = 0.0;
    double s1 = 0.0;
    for (size_t i = 0; i < 64U * 64U; ++i) {
        CHECK(hist[i] >= 0.0f);
        CHECK(hist[64U * 64U + i] >= 0.0f);
        s0 += hist[i];
        s1 += hist[64U * 64U + i];
    }
    CHECK(std::fabs(s0 - 1.0) < 1e-3);
    CHECK(std::fabs(s1 - 1.0) < 1e-3);

    std::fill(raw.pixels.begin(), raw.pixels.end(), 1023U);
    AiPhotoEngine::buildC5LogUvHistogram(raw, &hist);
    double sat_sum = std::accumulate(hist.begin(), hist.end(), 0.0);
    CHECK(sat_sum < 1e-6);
}

void testBlendBasisLuts() {
    constexpr uint32_t kDim = 5U;
    constexpr size_t kStride = static_cast<size_t>(kDim) * kDim * kDim * 3U;
    std::vector<float> basis(2U * kStride, 0.0f);
    const float inv_d = 1.0f / static_cast<float>(kDim - 1U);

    for (uint32_t b = 0; b < kDim; ++b) {
        for (uint32_t g = 0; g < kDim; ++g) {
            for (uint32_t r = 0; r < kDim; ++r) {
                const size_t idx = ((static_cast<size_t>(b) * kDim + g) * kDim + r) * 3U;
                const float rf = static_cast<float>(r) * inv_d;
                const float gf = static_cast<float>(g) * inv_d;
                const float bf = static_cast<float>(b) * inv_d;
                basis[idx + 0U] = rf;
                basis[idx + 1U] = gf;
                basis[idx + 2U] = bf;
                basis[kStride + idx + 0U] = std::min(1.0f, rf * 1.2f);
                basis[kStride + idx + 1U] = gf;
                basis[kStride + idx + 2U] = bf * 0.8f;
            }
        }
    }

    float weights[2] = {0.0f, 1.0f};
    Lut3D out;
    AiPhotoEngine::blendBasisLuts(basis.data(), 2U, kDim, weights, nullptr, 0.5f, &out);
    CHECK(out.valid());
    CHECK(out.size == kDim);

    Vec3f mid = out.sampleTetrahedral({0.5f, 0.5f, 0.5f});
    CHECK(std::fabs(mid.x - 0.55f) < 1e-3f);
    CHECK(std::fabs(mid.y - 0.50f) < 1e-3f);
    CHECK(std::fabs(mid.z - 0.45f) < 1e-3f);

    Lut3D base;
    base.size = kDim;
    base.table.assign(kStride, 0.25f);
    AiPhotoEngine::blendBasisLuts(basis.data(), 2U, kDim, weights, &base, 0.5f, &out);
    Vec3f mid2 = out.sampleTetrahedral({0.5f, 0.5f, 0.5f});
    CHECK(std::fabs(mid2.x - 0.425f) < 1e-3f);
    CHECK(std::fabs(mid2.y - 0.375f) < 1e-3f);
    CHECK(std::fabs(mid2.z - 0.325f) < 1e-3f);
}

void testSciAnalyticalLowLightLift() {
    RgbImageU8 img;
    img.width = 128;
    img.height = 96;
    img.rgb.resize(static_cast<size_t>(img.width) * img.height * 3U);
    for (uint32_t y = 0; y < img.height; ++y) {
        for (uint32_t x = 0; x < img.width; ++x) {
            size_t o = (static_cast<size_t>(y) * img.width + x) * 3U;
            if (x >= 96U && y < 24U) {
                img.rgb[o + 0U] = 242U;
                img.rgb[o + 1U] = 244U;
                img.rgb[o + 2U] = 240U;
            } else {
                img.rgb[o + 0U] = 26U;
                img.rgb[o + 1U] = 30U;
                img.rgb[o + 2U] = 24U;
            }
        }
    }

    AiPhotoEngine ai;
    AiPhotoConfig cfg;
    cfg.model_dir = "/nonexistent/empty_models";
    CHECK(ai.initialize(cfg).ok());

    RgbImageU8 noop = img;
    CHECK(ai.enhanceLowLightSci(&noop, 0.0f).ok());
    CHECK(noop.rgb == img.rgb);

    RgbImageU8 lifted = img;
    CHECK(ai.enhanceLowLightSci(&lifted, 0.65f).ok());

    double dark_before = 0.0;
    double dark_after = 0.0;
    size_t dark_cnt = 0;
    double hi_before = 0.0;
    double hi_after = 0.0;
    size_t hi_cnt = 0;
    for (uint32_t y = 0; y < img.height; ++y) {
        for (uint32_t x = 0; x < img.width; ++x) {
            size_t o = (static_cast<size_t>(y) * img.width + x) * 3U;
            if (x >= 100U && x < 124U && y >= 4U && y < 20U) {
                hi_before += img.rgb[o + 1U];
                hi_after += lifted.rgb[o + 1U];
                hi_cnt++;
            } else if (x >= 16U && x < 64U && y >= 32U && y < 80U) {
                dark_before += img.rgb[o + 1U];
                dark_after += lifted.rgb[o + 1U];
                dark_cnt++;
            }
        }
    }
    dark_before /= static_cast<double>(dark_cnt);
    dark_after /= static_cast<double>(dark_cnt);
    hi_before /= static_cast<double>(hi_cnt);
    hi_after /= static_cast<double>(hi_cnt);

    CHECK(dark_after > dark_before + 18.0);
    CHECK(dark_after < 160.0);
    CHECK(std::fabs(hi_after - hi_before) < 6.0);
}

void testCasDetailAndVulkanParity() {
    auto profile = createImx766MindOneProfile();
    RawImage raw;
    raw.width = 128;
    raw.height = 96;
    raw.bit_depth = 10;
    raw.cfa = CfaPattern::Rggb;
    raw.black_level = profile.black_level;
    raw.white_level = profile.white_level;
    raw.pixels.resize(static_cast<size_t>(raw.width) * raw.height);
    for (uint32_t y = 0; y < raw.height; ++y) {
        for (uint32_t x = 0; x < raw.width; ++x) {
            float base = 360.0f + 90.0f * std::sin(static_cast<float>(x) * 0.35f) *
                                      std::cos(static_cast<float>(y) * 0.28f);
            if (x > 64U) base += 180.0f;
            raw.pixels[static_cast<size_t>(y) * raw.width + x] = static_cast<uint16_t>(
                std::clamp(std::lround(base), 64L, 960L));
        }
    }

    LinearIspPipeline cpu;
    LinearIspConfig cfg_off;
    cfg_off.analog_gain = 1.5f;
    cfg_off.cas_strength = 0.0f;
    cfg_off.detail_boost = 0.0f;
    cfg_off.enable_sharpen = false;
    RgbImageU8 out_off;
    CHECK(cpu.process(raw, profile, cfg_off, nullptr, &out_off).ok());

    LinearIspConfig cfg_cas;
    cfg_cas.analog_gain = 1.5f;
    cfg_cas.cas_strength = 0.65f;
    cfg_cas.detail_boost = 0.22f;
    cfg_cas.enable_sharpen = true;
    RgbImageU8 out_cas;
    CHECK(cpu.process(raw, profile, cfg_cas, nullptr, &out_cas).ok());

    double diff_sum = 0.0;
    for (size_t i = 0; i < out_off.rgb.size(); ++i) {
        diff_sum += std::fabs(static_cast<double>(out_cas.rgb[i]) -
                              static_cast<double>(out_off.rgb[i]));
    }
    CHECK(diff_sum / static_cast<double>(out_off.rgb.size()) > 0.25);

    VulkanIspPipeline vk;
    (void)vk.initialize();
    RgbImageU8 out_vk;
    CHECK(vk.process(raw, profile, cfg_cas, nullptr, &out_vk).ok());
    CHECK(out_vk.width == out_cas.width && out_vk.height == out_cas.height);
    double mse = 0.0;
    for (size_t i = 0; i < out_cas.rgb.size(); ++i) {
        double d = static_cast<double>(out_cas.rgb[i]) - static_cast<double>(out_vk.rgb[i]);
        mse += d * d;
    }
    mse /= static_cast<double>(out_cas.rgb.size());
    double psnr = (mse < 1e-6) ? 99.0 : (10.0 * std::log10(255.0 * 255.0 / mse));
    CHECK(psnr > 45.0);
}

void testCameraSessionAiAndBurstFlags() {
    auto profile = createImx766MindOneProfile();
    auto transport = std::make_shared<DarkTestTransport>();
    auto backend = std::make_shared<V4l2CaptureBackend>(V4l2DevicePaths{}, transport);
    auto isp = std::make_shared<LinearIspPipeline>();

    LogicalCameraInfo rear;
    rear.camera_id = "0";
    rear.facing_front = false;
    rear.orientation_deg = 90;

    CameraSessionCore sess(profile, rear, backend, isp);
    auto ai = std::make_shared<AiPhotoEngine>();
    AiPhotoConfig aicfg;
    aicfg.model_dir = "/nonexistent/empty_models";
    CHECK(ai->initialize(aicfg).ok());
    sess.setAiEngine(ai);

    CHECK(sess.open().ok());
    StreamConfig sc;
    sc.stream_id = 0;
    sc.width = 64;
    sc.height = 48;
    sc.format = StreamFormat::Blob;
    CHECK(sess.configureStreams({sc}).ok());

    CaptureRequest req_off;
    req_off.frame_number = 1;
    req_off.is_still_capture = true;
    req_off.output_stream_ids = {0};
    req_off.android_edge_mode = 0;
    req_off.android_noise_reduction_mode = 0;
    CaptureResult res_off;
    CHECK(sess.processCaptureRequest(req_off, &res_off).ok());
    CHECK(res_off.applied_edge_mode == 0U);
    CHECK(res_off.applied_noise_reduction_mode == 0U);
    CHECK(!res_off.used_ai_sci);

    CaptureRequest req_night;
    req_night.frame_number = 2;
    req_night.is_still_capture = true;
    req_night.output_stream_ids = {0};
    req_night.android_scene_mode = 5U;
    req_night.android_edge_mode = 2;
    req_night.android_noise_reduction_mode = 2;
    CaptureResult res_night;
    CHECK(sess.processCaptureRequest(req_night, &res_night).ok());
    CHECK(res_night.applied_edge_mode == 2U);
    CHECK(res_night.applied_noise_reduction_mode == 2U);
    CHECK(res_night.used_hdr_plus_burst);
    CHECK(res_night.hdr_frames_merged == 8U);
    CHECK(res_night.used_ai_sci);
    sess.close();

    LogicalCameraInfo front;
    front.camera_id = "1";
    front.facing_front = true;
    front.orientation_deg = 270;
    CameraSessionCore front_sess(profile, front, backend, isp);
    front_sess.setAiEngine(ai);
    CHECK(front_sess.open().ok());
    CHECK(front_sess.configureStreams({sc}).ok());
    CaptureRequest req_selfie;
    req_selfie.frame_number = 3;
    req_selfie.is_still_capture = true;
    req_selfie.output_stream_ids = {0};
    req_selfie.android_edge_mode = 1;
    req_selfie.android_noise_reduction_mode = 1;
    CaptureResult res_selfie;
    CHECK(front_sess.processCaptureRequest(req_selfie, &res_selfie).ok());
    CHECK(res_selfie.applied_edge_mode == 1U);
    CHECK(res_selfie.applied_noise_reduction_mode == 1U);
    front_sess.close();

    std::vector<RawImage> burst(4);
    for (size_t i = 0; i < 4U; ++i) {
        burst[i].width = 64;
        burst[i].height = 48;
        burst[i].bit_depth = 10;
        burst[i].cfa = CfaPattern::Rggb;
        burst[i].black_level = profile.black_level;
        burst[i].white_level = profile.white_level;
        burst[i].pixels.assign(64U * 48U, 300U);
    }
    BurstAlignConfig bcfg;
    bcfg.analog_gain = 8.0f;
    bcfg.enable_spatial_wiener = false;
    BurstMergeResult mres;
    CHECK(mergeHdrPlusBurst(burst, profile, bcfg, &mres).ok());
    CHECK(mres.merged_raw.valid());
}

void testOisControllerStartStopStress() {
    std::error_code ec;
    fs::path mock_dir = fs::temp_directory_path(ec) / "mindone_test_ois_stress";
    fs::remove_all(mock_dir, ec);
    fs::create_directories(mock_dir, ec);
    {
        std::ofstream(mock_dir / "mode") << "ois\n";
        std::ofstream(mock_dir / "status")
            << "powered=1 ready=1 sensor_idx=0 chip_id=0x0041 target_mode=ois active_mode=ois "
               "reg0a=0x0001 reg26=0x0000 boot_ms=12 last_err=0\n";
        std::ofstream(mock_dir / "telemetry")
            << "online=1 chip_id=0x0041 px=12 py=-8 gx=3 gy=-2 fx=100 fy=101 tick=42\n";
    }

    OisController ois(mock_dir.string());
    CHECK(ois.isAvailable());
    std::atomic<bool> done{false};
    std::thread reader([&]() {
        std::vector<OisRawTelemetry> out;
        while (!done.load(std::memory_order_acquire)) {
            (void)ois.drainTelemetry(&out);
            auto st = ois.pollStats();
            CHECK(st.effective_hz >= 0.0);
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
    });
    std::thread toggle([&]() {
        for (int i = 0; i < 20; ++i) {
            (void)ois.startPolling(250U);
            (void)ois.setMode((i & 1) ? OisRequestMode::StabilizeVideo : OisRequestMode::Center);
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
            ois.stopPolling();
        }
    });
    for (int i = 0; i < 20; ++i) {
        (void)ois.startPolling(200U);
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
        ois.stopPolling();
    }
    toggle.join();
    done.store(true, std::memory_order_release);
    reader.join();
    ois.stopPolling();
    CHECK(!ois.isPolling());
    fs::remove_all(mock_dir, ec);
}

void testHallFlipMonitorPartialReadAndConcurrentStop() {
    std::error_code ec;
    fs::path hall_file = fs::temp_directory_path(ec) / "mindone_test_hall_partial";
    {
        std::ofstream(hall_file) << "1\n";
    }
    int fds[2] = {-1, -1};
    CHECK(::pipe(fds) == 0);

    FlipSensorArbiter arbiter;
    std::atomic<int> presence_events{0};
    HallFlipMonitor::Hooks hooks;
    hooks.on_presence_changed = [&](const std::string&, bool) {
        presence_events.fetch_add(1, std::memory_order_relaxed);
    };
    auto mon = HallFlipMonitor::createWithFd(fds[0], hall_file.string(), &arbiter, std::move(hooks));
    CHECK(mon != nullptr);
    CHECK(mon->activeCameraId() == "0");

    auto writeFragmentedState = [&](char state_char) {
        CHECK(::write(fds[1], &state_char, 1) == 1);
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
        const char nl = '\n';
        CHECK(::write(fds[1], &nl, 1) == 1);
    };

    {
        std::ofstream(hall_file, std::ios::trunc) << "0\n";
    }
    writeFragmentedState('0');
    for (int i = 0; i < 100 && mon->activeCameraId() != "1"; ++i) {
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    CHECK(mon->activeCameraId() == "1");

    {
        std::ofstream(hall_file, std::ios::trunc) << "1\n";
    }
    writeFragmentedState('1');
    for (int i = 0; i < 100 && mon->activeCameraId() != "0"; ++i) {
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    CHECK(mon->activeCameraId() == "0");
    CHECK(presence_events.load(std::memory_order_relaxed) >= 2);

    std::vector<std::thread> stoppers;
    for (int i = 0; i < 4; ++i) {
        stoppers.emplace_back([&]() { mon->stop(); });
    }
    for (auto& t : stoppers) {
        t.join();
    }
    CHECK(!mon->isRunning());
    ::close(fds[1]);
    fs::remove(hall_file, ec);
}

void testAnchorPredictedLutThumbnailLscAndSci() {
    constexpr uint32_t kDim = 5U;
    constexpr size_t kStride = static_cast<size_t>(kDim) * kDim * kDim * 3U;
    std::vector<float> basis(kStride, 0.0f);
    const float inv_d = 1.0f / static_cast<float>(kDim - 1U);
    Lut3D base_lut;
    base_lut.size = kDim;
    base_lut.table.resize(kStride, 0.0f);

    for (uint32_t b = 0; b < kDim; ++b) {
        for (uint32_t g = 0; g < kDim; ++g) {
            for (uint32_t r = 0; r < kDim; ++r) {
                const size_t idx = ((static_cast<size_t>(b) * kDim + g) * kDim + r) * 3U;
                const float rf = static_cast<float>(r) * inv_d;
                const float gf = static_cast<float>(g) * inv_d;
                const float bf = static_cast<float>(b) * inv_d;
                base_lut.table[idx + 0U] = rf;
                base_lut.table[idx + 1U] = gf;
                base_lut.table[idx + 2U] = bf;
                basis[idx + 0U] = std::max(0.0f, rf * 0.82f - 0.12f);
                basis[idx + 1U] = std::max(0.0f, gf * 0.90f - 0.14f);
                basis[idx + 2U] = std::max(0.0f, bf * 0.80f - 0.12f);
            }
        }
    }

    const float w_one = 1.0f;
    Lut3D anchored;
    AiPhotoEngine::anchorAndBlendPredictedLut(basis.data(), 1U, kDim, &w_one, &base_lut, 0.70f,
                                              &anchored);
    CHECK(anchored.valid());
    const size_t w_idx = ((static_cast<size_t>(kDim - 1U) * kDim + (kDim - 1U)) * kDim +
                          (kDim - 1U)) * 3U;
    CHECK(anchored.table[w_idx + 0U] > 0.94f && anchored.table[w_idx + 1U] > 0.94f &&
          anchored.table[w_idx + 2U] > 0.94f);
    const size_t sh_idx = ((1U * kDim + 1U) * kDim + 1U) * 3U;
    const float sh_luma = 0.2126f * anchored.table[sh_idx + 0U] +
                          0.7152f * anchored.table[sh_idx + 1U] +
                          0.0722f * anchored.table[sh_idx + 2U];
    CHECK(sh_luma > 0.14f);
    const size_t sat_idx = ((0U * kDim + 0U) * kDim + (kDim - 1U)) * 3U;
    CHECK(anchored.table[sat_idx + 0U] > 0.70f);
    CHECK(anchored.table[sat_idx + 1U] < 0.05f && anchored.table[sat_idx + 2U] < 0.05f);

    const float w_nan = std::numeric_limits<float>::quiet_NaN();
    Lut3D safe_lut;
    AiPhotoEngine::anchorAndBlendPredictedLut(basis.data(), 1U, kDim, &w_nan, &base_lut, 0.65f,
                                              &safe_lut);
    CHECK(safe_lut.valid());
    for (float v : safe_lut.table) {
        CHECK(std::isfinite(v) && v >= 0.0f && v <= 1.0f);
    }

    auto profile = createImx766MindOneProfile();
    profile.default_lsc.grid_w = 5U;
    profile.default_lsc.grid_h = 5U;
    profile.default_lsc.gains.assign(25U * 4U, 1.0f);
    for (int ch = 0; ch < 4; ++ch) {
        profile.default_lsc.gains[static_cast<size_t>(ch)] = 2.2f;
    }
    RawImage raw;
    raw.width = 64;
    raw.height = 64;
    raw.bit_depth = 10;
    raw.cfa = CfaPattern::Rggb;
    raw.black_level = {64.0f, 64.0f, 64.0f, 64.0f};
    raw.white_level = 1023.0f;
    raw.pixels.assign(64U * 64U, 220U);
    LinearIspConfig cfg;
    cfg.enable_lsc = true;
    RgbImageU8 thumb;
    AiPhotoEngine::buildFastThumbnail256FromRaw(raw, profile, cfg, &thumb);
    CHECK(thumb.valid() && thumb.width == 256U && thumb.height == 256U);
    const uint8_t corner_g = thumb.rgb[1U];
    const uint8_t center_g = thumb.rgb[(128U * 256U + 128U) * 3U + 1U];
    CHECK(corner_g > center_g + 12U);

    RgbImageU8 sci_img;
    sci_img.width = 32;
    sci_img.height = 32;
    sci_img.rgb.resize(32U * 32U * 3U, 0U);
    for (uint32_t y = 0; y < 32U; ++y) {
        for (uint32_t x = 0; x < 32U; ++x) {
            uint8_t v = (y < 8U) ? 2U : ((y < 24U) ? 48U : 250U);
            const size_t idx = (static_cast<size_t>(y) * 32U + x) * 3U;
            sci_img.rgb[idx + 0U] = v;
            sci_img.rgb[idx + 1U] = v;
            sci_img.rgb[idx + 2U] = v;
        }
    }
    std::vector<float> flat_illum(3U * 16U * 16U, 0.35f);
    AiPhotoEngine::applyIlluminationMapSrgb(&sci_img, flat_illum.data(), 16U, 16U, 0.65f, 0.30f);
    CHECK(sci_img.rgb[0U] <= 5U);
    CHECK(sci_img.rgb[(16U * 32U + 16U) * 3U] > 62U);
    CHECK(sci_img.rgb[(28U * 32U + 16U) * 3U] >= 248U);
}

void testOddYuvRejectionAndProviderLifecycle() {
    auto transport = std::make_shared<DarkTestTransport>();
    auto backend = std::make_shared<V4l2CaptureBackend>(V4l2DevicePaths{}, transport);
    CameraProviderCore provider(SensorRegistry::createDefault(), backend);

    StreamConfig odd_yuv;
    odd_yuv.stream_id = 1;
    odd_yuv.width = 63;
    odd_yuv.height = 48;
    odd_yuv.format = StreamFormat::Ycbcr420888;
    CHECK(!provider.isStreamCombinationSupported("0", {odd_yuv}));

    std::shared_ptr<CameraSessionCore> sess;
    CHECK(provider.openSession("0", &sess).ok());
    CHECK(!sess->configureStreams({odd_yuv}).ok());
    provider.closeSession("0");
}

void testMnnBridgeRuntimeLoadingAndInference() {
#if !defined(MINDONE_ENABLE_MNN) && defined(MINDONE_TEST_MNN_BRIDGE_PATH)
    std::error_code ec;
    const fs::path work = fs::temp_directory_path(ec) / "mindone_test_mnn_bridge_models";
    fs::remove_all(work, ec);
    fs::create_directories(work, ec);

    auto writeBytes = [&](const std::string& name, const void* data, size_t n) {
        std::ofstream f(work / name, std::ios::binary);
        CHECK(f.good());
        f.write(reinterpret_cast<const char*>(data), static_cast<std::streamsize>(n));
    };

    writeBytes("pmrid_256_fp16.mnn", "PMRD", 4U);
    writeBytes("ia3dlut_256_fp16.mnn", "3DLT", 4U);
    writeBytes("c5_awb_fp16.mnn", "C5WB", 4U);
    writeBytes("sci_256_fp16.mnn", "SCIN", 4U);
    writeBytes("selfie_segmenter_fp16.mnn", "SELF", 4U);

    constexpr uint32_t kDim = 5U;
    constexpr size_t kLutFloats = 2U * kDim * kDim * kDim * 3U;
    std::vector<uint8_t> mlut(12U + kLutFloats * sizeof(float), 0U);
    std::memcpy(mlut.data(), "MLUT", 4U);
    const uint32_t num_luts = 2U;
    std::memcpy(mlut.data() + 4U, &num_luts, 4U);
    std::memcpy(mlut.data() + 8U, &kDim, 4U);
    float* lptr = reinterpret_cast<float*>(mlut.data() + 12U);
    const float inv_d = 1.0f / static_cast<float>(kDim - 1U);
    constexpr size_t kStride = kDim * kDim * kDim * 3U;
    for (uint32_t b = 0; b < kDim; ++b) {
        for (uint32_t g = 0; g < kDim; ++g) {
            for (uint32_t r = 0; r < kDim; ++r) {
                const size_t idx = ((static_cast<size_t>(b) * kDim + g) * kDim + r) * 3U;
                const float rf = static_cast<float>(r) * inv_d;
                const float gf = static_cast<float>(g) * inv_d;
                const float bf = static_cast<float>(b) * inv_d;
                lptr[idx + 0U] = rf;
                lptr[idx + 1U] = gf;
                lptr[idx + 2U] = bf;
                lptr[kStride + idx + 0U] = std::min(1.0f, rf * 1.15f);
                lptr[kStride + idx + 1U] = gf;
                lptr[kStride + idx + 2U] = bf * 0.90f;
            }
        }
    }
    writeBytes("ia3dlut_basis.bin", mlut.data(), mlut.size());

    constexpr uint32_t kC5Count = 1U;
    constexpr uint32_t kC5Dim = 64U;
    std::vector<uint8_t> c5hs(12U + 2U * 64U * 64U * sizeof(float), 0U);
    std::memcpy(c5hs.data(), "C5HS", 4U);
    std::memcpy(c5hs.data() + 4U, &kC5Count, 4U);
    std::memcpy(c5hs.data() + 8U, &kC5Dim, 4U);
    writeBytes("c5_imx766_hists.bin", c5hs.data(), c5hs.size());

    ::setenv("MINDONE_MNN_BRIDGE_PATH", "/nonexistent/libbad_bridge.so", 1);
    {
        AiPhotoEngine bad_ai;
        AiPhotoConfig cfg;
        cfg.model_dir = work.string();
        CHECK(bad_ai.initialize(cfg).ok());
        CHECK(!bad_ai.stats().mnn_bridge_loaded);
        CHECK(!bad_ai.stats().pmrid_loaded);
    }

    ::setenv("MINDONE_MNN_BRIDGE_PATH", MINDONE_TEST_MNN_BRIDGE_PATH, 1);
    {
        AiPhotoEngine cpu_ai;
        AiPhotoConfig cpu_cfg;
        CHECK(!cpu_cfg.pmrid_use_opencl);
        cpu_cfg.model_dir = work.string();
        cpu_cfg.cache_dir = (work / "cache").string();
        CHECK(cpu_ai.initialize(cpu_cfg).ok());
        CHECK(cpu_ai.stats().mnn_bridge_loaded);
        CHECK(cpu_ai.stats().pmrid_loaded);
        CHECK(!cpu_ai.stats().pmrid_using_opencl);
    }

    {
        AiPhotoEngine ai;
        AiPhotoConfig cfg;
        cfg.model_dir = work.string();
        cfg.cache_dir = (work / "cache").string();
        cfg.pmrid_use_opencl = true;
        CHECK(ai.initialize(cfg).ok());
        const auto st = ai.stats();
        CHECK(!st.mnn_compiled);
        CHECK(st.mnn_bridge_loaded);
        CHECK(st.pmrid_loaded);
        CHECK(st.pmrid_using_opencl);
        CHECK(st.ia3dlut_loaded);
        CHECK(st.c5_awb_loaded);
        CHECK(st.sci_loaded);
        CHECK(st.selfie_loaded);

        auto profile = createImx766MindOneProfile();
        RawImage raw;
        raw.width = 1120U;
        raw.height = 1120U;
        raw.bit_depth = 10U;
        raw.cfa = CfaPattern::Rggb;
        raw.black_level = {64.0f, 64.0f, 64.0f, 64.0f};
        raw.white_level = 1023.0f;
        raw.pixels.resize(static_cast<size_t>(raw.width) * raw.height);
        for (uint32_t y = 0; y < raw.height; ++y) {
            for (uint32_t x = 0; x < raw.width; ++x) {
                raw.pixels[static_cast<size_t>(y) * raw.width + x] =
                    static_cast<uint16_t>(((x + y) & 1U) ? 460U : 340U);
            }
        }
        CHECK(ai.denoiseBayerPmrid(&raw, profile, 1600.0f, 0.85f).ok());
        CHECK(ai.stats().last_pmrid_ms >= 0.0);

        std::array<float, 3> wb{};
        float cct = 0.0f;
        CHECK(ai.estimateNeuralAwb(raw, profile, &wb, &cct).ok());
        CHECK(wb[0] > 2.15f && wb[0] < 2.40f);
        CHECK(wb[2] > 2.00f && wb[2] < 2.25f);
        CHECK(cct >= 2400.0f && cct <= 8000.0f);

        RgbImageU8 preview;
        preview.width = 64U;
        preview.height = 64U;
        preview.rgb.assign(64U * 64U * 3U, 36U);
        Lut3D adaptive;
        CHECK(ai.predictAdaptiveLut(preview, nullptr, 0.65f, &adaptive).ok());
        CHECK(adaptive.valid() && adaptive.size == kDim);

        RgbImageU8 dark_img = preview;
        CHECK(ai.enhanceLowLightSci(&dark_img, 0.65f).ok());
        CHECK(dark_img.rgb[0] > preview.rgb[0] + 10U);

        std::vector<float> mask;
        CHECK(ai.segmentSelfieMask(preview, &mask).ok());
        CHECK(mask.size() == 256U * 256U);
        CHECK(std::fabs(mask[0] - 0.85f) < 1e-3f);

        ai.shutdown();
        CHECK(!ai.stats().mnn_bridge_loaded);
    }

    writeBytes("pmrid_256_fp16.mnn", "PMRDF", 5U);
    {
        AiPhotoEngine ai_fb;
        AiPhotoConfig cfg;
        cfg.model_dir = work.string();
        cfg.enable_ia3dlut = false;
        cfg.enable_c5_awb = false;
        cfg.enable_sci_night = false;
        cfg.enable_selfie_mask = false;
        CHECK(ai_fb.initialize(cfg).ok());
        auto profile = createImx766MindOneProfile();
        RawImage raw;
        raw.width = 1120U;
        raw.height = 1120U;
        raw.bit_depth = 10U;
        raw.cfa = CfaPattern::Rggb;
        raw.black_level = {64.0f, 64.0f, 64.0f, 64.0f};
        raw.white_level = 1023.0f;
        raw.pixels.assign(static_cast<size_t>(raw.width) * raw.height, 360U);
        CHECK(ai_fb.denoiseBayerPmrid(&raw, profile, 1600.0f, 0.85f).ok());
        ai_fb.shutdown();
    }

    writeBytes("pmrid_256_fp16.mnn", "PMRDC", 5U);
    {
        AiPhotoEngine ai_ocl_fail;
        AiPhotoConfig cfg;
        cfg.model_dir = work.string();
        cfg.pmrid_use_opencl = true;
        cfg.enable_ia3dlut = false;
        cfg.enable_c5_awb = false;
        cfg.enable_sci_night = false;
        cfg.enable_selfie_mask = false;
        CHECK(ai_ocl_fail.initialize(cfg).ok());
        CHECK(ai_ocl_fail.stats().pmrid_loaded);
        CHECK(!ai_ocl_fail.stats().pmrid_using_opencl);
        CHECK(!ai_ocl_fail.shouldRunPmrid(4096U, 3072U, 8.0f, false));
        CHECK(!ai_ocl_fail.shouldRunPmrid(4096U, 3072U, 16.0f, false));
        CHECK(ai_ocl_fail.shouldRunPmrid(4096U, 3072U, 24.0f, false));
        CHECK(ai_ocl_fail.shouldRunPmrid(4096U, 3072U, 1.0f, true));
        ai_ocl_fail.shutdown();
    }

    ::unsetenv("MINDONE_MNN_BRIDGE_PATH");
    fs::remove_all(work, ec);
#endif
}

void testPlanckianCorridorAndCpuPmridGate() {
    const auto profile = createImx766MindOneProfile();
    AiPhotoConfig def_cfg;
    CHECK(def_cfg.pmrid_min_gain >= 16.0f);
    CHECK(def_cfg.c5_awb_blend <= 0.45f);

    const std::array<float, 3> on_locus_orig = {2.27f, 1.0f, 2.14f};
    const auto on_locus = AiPhotoEngine::clampWbToPlanckianCorridor(profile, on_locus_orig, 0.14f);
    CHECK(std::fabs(on_locus[0] - on_locus_orig[0]) < 1e-4f);
    CHECK(std::fabs(on_locus[2] - on_locus_orig[2]) < 1e-4f);

    const auto purple_led =
        AiPhotoEngine::clampWbToPlanckianCorridor(profile, {2.95f, 1.0f, 3.10f}, 0.14f);
    CHECK(purple_led[0] < 2.85f || purple_led[2] < 2.95f);
    CHECK(std::isfinite(purple_led[0]) && std::isfinite(purple_led[2]));

    const auto green_cast =
        AiPhotoEngine::clampWbToPlanckianCorridor(profile, {1.82f, 1.0f, 1.54f}, 0.14f);
    CHECK(green_cast[0] > 1.85f || green_cast[2] > 1.75f);

#if !defined(MINDONE_ENABLE_MNN) && defined(MINDONE_TEST_MNN_BRIDGE_PATH)
    namespace fs = std::filesystem;
    std::error_code ec;
    const fs::path work =
        fs::temp_directory_path(ec) /
        ("mindone_pmrid_gate_" + std::to_string(static_cast<long>(::getpid())));
    fs::remove_all(work, ec);
    fs::create_directories(work, ec);
    {
        std::ofstream f(work / "pmrid_256_fp16.mnn", std::ios::binary);
        CHECK(f.good());
        f.write("PMRD", 4);
    }
    ::setenv("MINDONE_MNN_BRIDGE_PATH", MINDONE_TEST_MNN_BRIDGE_PATH, 1);
    AiPhotoEngine cpu_ai;
    AiPhotoConfig cfg;
    cfg.model_dir = work.string();
    cfg.pmrid_use_opencl = false;
    cfg.enable_ia3dlut = false;
    cfg.enable_c5_awb = false;
    cfg.enable_sci_night = false;
    cfg.enable_selfie_mask = false;
    CHECK(cpu_ai.initialize(cfg).ok());
    CHECK(!cpu_ai.shouldRunPmrid(8192U, 6144U, 8.0f, false));
    CHECK(!cpu_ai.shouldRunPmrid(4096U, 3072U, 12.0f, false));
    CHECK(cpu_ai.shouldRunPmrid(8192U, 6144U, 16.0f, false));
    CHECK(cpu_ai.shouldRunPmrid(4096U, 3072U, 1.0f, true));
    cpu_ai.shutdown();
    ::unsetenv("MINDONE_MNN_BRIDGE_PATH");
    fs::remove_all(work, ec);
#endif
}

}

int main() {
    testAiConfigJsonOverride();
    testC5LogUvHistogram();
    testBlendBasisLuts();
    testSciAnalyticalLowLightLift();
    testCasDetailAndVulkanParity();
    testCameraSessionAiAndBurstFlags();
    testOisControllerStartStopStress();
    testHallFlipMonitorPartialReadAndConcurrentStop();
    testAnchorPredictedLutThumbnailLscAndSci();
    testOddYuvRejectionAndProviderLifecycle();
    testMnnBridgeRuntimeLoadingAndInference();
    testPlanckianCorridorAndCpuPmridGate();
    std::cout << "test_ai_engine: all tests passed\n";
    return 0;
}
