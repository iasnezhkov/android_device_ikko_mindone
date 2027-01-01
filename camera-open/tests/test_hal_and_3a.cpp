/*
 * SPDX-FileCopyrightText: 2026 The LineageOS Project
 * SPDX-License-Identifier: Apache-2.0
 */

#include "mindone/cam/BurstAlignMerge.h"
#include "mindone/cam/Imx766Eeprom.h"
#include "mindone/cam/Imx766Profile.h"
#include "mindone/cam/RawUnpacker.h"
#include "mindone/cam/ThreeAEngine.h"
#include "mindone/cam/gpu/VulkanIspPipeline.h"
#include "mindone/cam/hal/CameraProviderAidl.h"
#include "mindone/cam/hal/CameraSessionCore.h"
#include "mindone/cam/hal/MtkIsp6sLegacyBackend.h"
#include "mindone/cam/hal/OisController.h"
#include "mindone/cam/hal/StaticMetadataBuilder.h"
#include "mindone/cam/hal/V4l2CaptureBackend.h"

#include <chrono>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <memory>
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

namespace {

using namespace mindone::cam;
using namespace mindone::cam::hal;

class FakeV4l2Transport : public IV4l2Transport {
  public:
    Status openDevices(const V4l2DevicePaths&) override {
        opened = true;
        return Status::Ok();
    }

    Status negotiateFormat(const SensorMode& mode, V4l2NegotiatedFormat* out_fmt) override {
        last_mode_id = mode.id;
        *out_fmt = V4l2CaptureBackend::computeFormatForMode(mode);
        return Status::Ok();
    }

    Status setStreaming(bool enable) override {
        streaming = enable;
        return Status::Ok();
    }

    Status pullFrame(const SensorProfile& profile, const SensorMode& mode,
                     uint64_t seq, CapturedFrame* out_frame) override {
        out_frame->sequence = seq;
        out_frame->sof_boottime_ns = 1000000000ULL + seq * 33333333ULL;
        out_frame->mode_id = mode.id;
        out_frame->vcm_code = 260;
        out_frame->exposure_ns = 10000000ULL;
        out_frame->analog_gain = 1.5f;
        out_frame->raw.width = 64;
        out_frame->raw.height = 48;
        out_frame->raw.bit_depth = 10;
        out_frame->raw.cfa = profile.cfa;
        out_frame->raw.is_quad_bayer = mode.is_quad_bayer;
        out_frame->raw.black_level = profile.black_level;
        out_frame->raw.white_level = profile.white_level;
        out_frame->raw.pixels.assign(64U * 48U, 320U);
        return Status::Ok();
    }

    void closeDevices() override {
        streaming = false;
        opened = false;
    }

    bool opened = false;
    bool streaming = false;
    uint32_t last_mode_id = 999;
};

class FakeVideoBridge : public IVideoEncoderBridge {
  public:
    Status configure(uint32_t w, uint32_t h, uint32_t fps, bool hlg10) override {
        width = w;
        height = h;
        configured_fps = fps;
        is_hlg10 = hlg10;
        return Status::Ok();
    }

    Status submitFrame(const RgbImageU8& frame, uint64_t timestamp_ns) override {
        CHECK(frame.valid());
        CHECK(timestamp_ns > last_ts);
        last_ts = timestamp_ns;
        count++;
        return Status::Ok();
    }

    uint64_t submittedCount() const override { return count; }

    uint32_t width = 0;
    uint32_t height = 0;
    uint32_t configured_fps = 0;
    bool is_hlg10 = false;
    uint64_t last_ts = 0;
    uint64_t count = 0;
};

void testSensorRegistryAndMetadata() {
    auto reg = SensorRegistry::createDefault();
    CHECK(reg.count() >= 1);
    const SensorProfile* imx766 = reg.find("sony_imx766_mindone");
    CHECK(imx766 != nullptr);

    CameraProviderCore provider(reg);
    auto ids = provider.getCameraIdList();
    CHECK(ids.size() == 2);
    CHECK(ids[0] == "0" && ids[1] == "1");

    StaticCameraCharacteristics c0;
    StaticCameraCharacteristics c1;
    CHECK(provider.getCharacteristics("0", &c0).ok());
    CHECK(provider.getCharacteristics("1", &c1).ok());

    std::string reason;
    CHECK(StaticMetadataBuilder::validate(c0, &reason));
    CHECK(StaticMetadataBuilder::validate(c1, &reason));
    CHECK(!c0.facing_front && c0.sensor_orientation == 90);
    CHECK(c1.facing_front && c1.sensor_orientation == 270);
    CHECK(c0.hardware_level == 0);
    bool has_120_fps = false;
    bool has_60_fps = false;
    for (const auto& r : c0.available_ae_fps_ranges) {
        if (r[1] >= 120) {
            has_120_fps = true;
        }
        if (r[0] == 30 && r[1] == 60) {
            has_60_fps = true;
        }
    }
    CHECK(!has_120_fps && has_60_fps);
    for (const auto& s : c0.default_streams) {
        if ((s.width == 640 && s.height == 480) || (s.width == 1080 && s.height == 1080) ||
            (s.width == 1440 && s.height == 1080)) {
            CHECK(s.min_frame_duration_ns == 35971223ULL);
        }
        if ((s.format == StreamFormat::ImplementationDefined ||
             s.format == StreamFormat::Ycbcr420888) &&
            (s.width == 1280 && s.height == 720)) {
            CHECK(s.min_frame_duration_ns == 16666667ULL);
        }
    }
    CHECK(c0.supports_ultra_high_res && c0.supports_ultra_hdr && !c0.supports_hlg10);
    CHECK(c0.active_array_width == 4096 && c0.active_array_height == 3072);
    CHECK(c0.default_pixel_array_width == 4096 && c0.default_pixel_array_height == 3072);
    CHECK(c0.max_res_active_array_width == 8192 && c0.max_res_active_array_height == 6144);
    CHECK(c0.max_res_pixel_array_width == 8192 && c0.max_res_pixel_array_height == 6144);
    CHECK(c0.binning_factor[0] == 2 && c0.binning_factor[1] == 2);
    CHECK(!c0.max_res_streams.empty());
    CHECK(!c0.jpegr_streams.empty());
    CHECK(!c0.max_res_jpegr_streams.empty());
}

void testThreeAPdafGravityAeAwb() {
    auto profile = createImx766MindOneProfile();
    OpenThreeAEngine engine(profile);

    PdafRoiSamples pdaf;
    pdaf.width = 64;
    pdaf.height = 16;
    pdaf.dcc_coeff = 20.0f;
    pdaf.left.resize(static_cast<size_t>(pdaf.width) * pdaf.height);
    pdaf.right.resize(static_cast<size_t>(pdaf.width) * pdaf.height);
    constexpr float kTrueShift = 3.25f;
    for (uint32_t y = 0; y < pdaf.height; ++y) {
        for (uint32_t x = 0; x < pdaf.width; ++x) {
            float fx = static_cast<float>(x);
            auto sig = [](float t) {
                return 0.5f + 0.35f * std::sin(t * 0.25f) + 0.15f * std::cos(t * 0.61f);
            };
            pdaf.left[static_cast<size_t>(y) * pdaf.width + x] = sig(fx);
            pdaf.right[static_cast<size_t>(y) * pdaf.width + x] = sig(fx - kTrueShift);
        }
    }

    PdafResult pr = OpenThreeAEngine::solvePdafPhase(pdaf, 12);
    CHECK(pr.valid);
    CHECK(pr.confidence > 0.5f);
    CHECK(std::abs(pr.phase_shift_px - kTrueShift) < 0.25f);
    CHECK(std::abs(pr.delta_vcm_code - kTrueShift * 20.0f) < 6.0f);

    ThreeAInput in;
    in.af_mode = AfMode::Auto;
    in.af_trigger_start = true;
    in.current_vcm_code = 240;
    in.pdaf = pdaf;
    in.accel_mps2 = {0.0f, 0.0f, 9.81f};
    in.flipped_front = false;
    in.gyro_rps = {0.5f, 0.0f, 0.0f};
    in.antiflicker_hz = 50;
    in.stats.cols = 16;
    in.stats.rows = 12;
    in.stats.linear_rgb.assign(192, {0.16f, 0.30f, 0.19f});
    in.stats.sharpness.assign(192, 0.1f);
    in.stats.highlight_clipped_fraction = 0.05f;

    auto out_rear_down = engine.process(in);
    CHECK(out_rear_down.target_vcm_code > out_rear_down.uncompensated_vcm_code + 35);
    CHECK(out_rear_down.exposure_ev_compensation <= -0.5f);
    CHECK(out_rear_down.target_exposure_ns <= 4000000ULL);
    CHECK(out_rear_down.wb_gains[0] > 1.3f && out_rear_down.wb_gains[2] > 1.2f);
    CHECK(out_rear_down.ois_mode == OisRequestMode::StabilizeStill);

    in.af_trigger_start = false;
    in.flipped_front = true;
    auto out_front_down = engine.process(in);
    CHECK(out_front_down.target_vcm_code < out_front_down.uncompensated_vcm_code - 35);
}

void testV4l2BackendAndSessionLifecycle() {
    auto profile = createImx766MindOneProfile();
    auto transport = std::make_shared<FakeV4l2Transport>();
    auto backend = std::make_shared<V4l2CaptureBackend>(V4l2DevicePaths{}, transport);
    auto video_bridge = std::make_shared<FakeVideoBridge>();

    auto f12 = V4l2CaptureBackend::computeFormatForMode(profile.modes[0]);
    CHECK(f12.width == 4096 && f12.height == 3072);
    CHECK(f12.bytes_per_line == 5120);
    CHECK(!f12.uses_cam_a_bypass && f12.pdaf_enabled);

    auto f50 = V4l2CaptureBackend::computeFormatForMode(profile.modes[4]);
    CHECK(f50.width == 8192 && f50.height == 6144);
    CHECK(f50.bytes_per_line == 10240);
    CHECK(f50.uses_cam_a_bypass && !f50.pdaf_enabled);

    LogicalCameraInfo rear{"0", profile.sensor_id, false, 90, true};
    CameraSessionCore session(profile, rear, backend, nullptr, video_bridge, 4);
    CHECK(session.state() == SessionState::Closed);
    CHECK(session.open().ok());
    CHECK(session.state() == SessionState::Opened);

    std::vector<StreamConfig> streams_hlg10 = {
        {1, 1440, 1080, StreamFormat::ImplementationDefined, StreamUseCase::Preview, false, false},
        {2, 1920, 1080, StreamFormat::Ycbcr420888, StreamUseCase::VideoRecord, false, true, 30},
    };
    auto hlg_st = session.configureStreams(streams_hlg10);
    CHECK(!hlg_st.ok() && hlg_st.code == ErrorCode::UnsupportedFormat);

    std::vector<StreamConfig> streams_1080p30 = {
        {1, 1440, 1080, StreamFormat::ImplementationDefined, StreamUseCase::Preview, false, false},
        {2, 1920, 1080, StreamFormat::Ycbcr420888, StreamUseCase::VideoRecord, false, false, 30},
    };
    CHECK(session.configureStreams(streams_1080p30).ok());
    CHECK(transport->last_mode_id == 1);

    session.setPreferNv12Preview(true);
    {
        std::shared_ptr<CameraSessionCore> nv12_sess =
            std::make_shared<CameraSessionCore>(profile, rear, backend, nullptr, nullptr, 4);
        nv12_sess->setPreferNv12Preview(true);
        session.flush();
        session.close();
        CHECK(nv12_sess->open().ok());
        CHECK(nv12_sess->configureStreams(streams_1080p30).ok());
        CHECK(transport->last_mode_id == 1);
        CaptureRequest dreq;
        dreq.frame_number = 1;
        dreq.output_stream_ids = {1, 2};
        CaptureResult dres;
        CHECK(nv12_sess->processCaptureRequest(dreq, &dres).ok());
        CHECK(dres.outputs.size() == 2);
        CHECK(dres.outputs[0].stream_id == 1 && dres.outputs[0].nv12.valid());
        CHECK(dres.outputs[0].nv12.width == 1440 && dres.outputs[0].nv12.height == 1080);
        CHECK(dres.outputs[0].nv12.standard == YuvColorStandard::Bt601 &&
              dres.outputs[0].nv12.range == YuvRange::Full);
        CHECK(dres.outputs[1].stream_id == 2 && dres.outputs[1].nv12.valid());
        CHECK(dres.outputs[1].nv12.width == 1920 && dres.outputs[1].nv12.height == 1080);
        CHECK(dres.outputs[1].nv12.standard == YuvColorStandard::Bt709 &&
              dres.outputs[1].nv12.range == YuvRange::Limited);
        nv12_sess->closeWarm();
        CHECK(session.open().ok());
    }
    session.setPreferNv12Preview(false);

    std::vector<StreamConfig> streams_qhd30 = {
        {1, 1440, 1080, StreamFormat::ImplementationDefined, StreamUseCase::Preview, false, false},
        {2, 2560, 1440, StreamFormat::Ycbcr420888, StreamUseCase::VideoRecord, false, false, 30},
    };
    CHECK(session.configureStreams(streams_qhd30).ok());
    CHECK(transport->last_mode_id == 1);

    std::vector<StreamConfig> streams_720p120 = {
        {1, 1280, 720, StreamFormat::ImplementationDefined, StreamUseCase::VideoRecord, false, false, 120},
    };
    CHECK(session.configureStreams(streams_720p120).ok());
    CHECK(transport->last_mode_id == 3);
    CHECK(video_bridge->configured_fps == 120);

    std::vector<StreamConfig> streams = {
        {1, 1440, 1080, StreamFormat::ImplementationDefined, StreamUseCase::Preview, false, false},
        {2, 1920, 1080, StreamFormat::Ycbcr420888, StreamUseCase::VideoRecord, false, false, 60},
        {3, 4096, 3072, StreamFormat::Raw16, StreamUseCase::StillCapture, false, false},
    };
    CHECK(session.configureStreams(streams).ok());
    CHECK(session.state() == SessionState::Configured);
    CHECK(transport->last_mode_id == 2);
    CHECK(video_bridge->width == 1920 && video_bridge->height == 1080 && !video_bridge->is_hlg10);

    for (uint32_t f = 1; f <= 6; ++f) {
        CaptureRequest req;
        req.frame_number = f;
        req.output_stream_ids = {1, 2, 3};
        CaptureResult res;
        CHECK(session.processCaptureRequest(req, &res).ok());
        CHECK(res.frame_number == f);
        CHECK(res.outputs.size() == 3);
        CHECK(res.outputs[0].preview_or_still.valid());
        CHECK(res.outputs[2].raw_copy.valid());
    }
    CHECK(session.state() == SessionState::Streaming);
    CHECK(session.zslBufferedFrames() == 0);
    CHECK(video_bridge->submittedCount() == 6);

    CHECK(session.flush().ok());
    CHECK(session.state() == SessionState::Configured);

    std::vector<StreamConfig> photo_streams = {
        {1, 1440, 1080, StreamFormat::ImplementationDefined, StreamUseCase::Preview, false, false},
        {3, 4096, 3072, StreamFormat::Raw16, StreamUseCase::StillCapture, false, false},
    };
    CHECK(session.configureStreams(photo_streams).ok());
    for (uint32_t f = 7; f <= 12; ++f) {
        CaptureRequest req;
        req.frame_number = f;
        req.output_stream_ids = {1, 3};
        CaptureResult res;
        CHECK(session.processCaptureRequest(req, &res).ok());
    }
    CHECK(session.zslBufferedFrames() == 4);

    CHECK(session.flush().ok());
    CHECK(session.state() == SessionState::Configured);

    std::vector<StreamConfig> mixed_50mp = {
        {1, 1440, 1080, StreamFormat::ImplementationDefined, StreamUseCase::Preview, false, false},
        {10, 8192, 6144, StreamFormat::Blob, StreamUseCase::StillCapture, true, false},
    };
    CHECK(session.configureStreams(mixed_50mp).ok());
    CHECK(transport->last_mode_id == 0);
    {
        CaptureRequest preq;
        preq.frame_number = 20;
        preq.output_stream_ids = {1};
        CaptureResult pres;
        CHECK(session.processCaptureRequest(preq, &pres).ok());
        CHECK(session.activeMode().id == 0);
    }
    {
        CaptureRequest mreq;
        mreq.frame_number = 21;
        mreq.request_max_resolution = true;
        mreq.output_stream_ids = {10};
        CaptureResult mres;
        CHECK(session.processCaptureRequest(mreq, &mres).ok());
        CHECK(mres.used_max_resolution);
        CHECK(session.activeMode().id == 0);
        CHECK(transport->last_mode_id == 0);
    }

    std::vector<StreamConfig> max_res = {
        {10, 8192, 6144, StreamFormat::Blob, StreamUseCase::StillCapture, true, false},
    };
    CHECK(session.configureStreams(max_res).ok());
    CHECK(transport->last_mode_id == 4);
    CHECK(backend->negotiatedFormat().uses_cam_a_bypass);

    OpenThreeAEngine night_3a(profile);
    ThreeAInput nin;
    nin.frame_number = 1;
    nin.night_scene = true;
    nin.video_mode = false;
    nin.af_mode = AfMode::ContinuousPicture;
    nin.gyro_rps = {0.0f, 0.0f, 0.0f};
    nin.current_exposure_ns = 33000000ULL;
    nin.current_analog_gain = 16.0f;
    nin.stats.cols = 4;
    nin.stats.rows = 4;
    nin.stats.linear_rgb.assign(16, {0.002f, 0.002f, 0.002f});
    nin.stats.sharpness.assign(16, 1.0f);
    auto nout_tripod = night_3a.process(nin);
    CHECK(nout_tripod.target_exposure_ns > 100000000ULL);
    nin.gyro_rps = {0.05f, 0.0f, 0.0f};
    nin.current_exposure_ns = 33000000ULL;
    nin.current_analog_gain = 16.0f;
    auto nout_handheld = night_3a.process(nin);
    CHECK(nout_handheld.target_exposure_ns <= 500000000ULL);
    CHECK(nout_handheld.target_exposure_ns > 100000000ULL);

    session.close();
    CHECK(session.state() == SessionState::Closed);

    CameraProviderCore provider(SensorRegistry::createDefault(), backend);
    std::shared_ptr<CameraSessionCore> s0;
    std::shared_ptr<CameraSessionCore> s1;
    CHECK(provider.openSession("0", &s0).ok());
    auto busy = provider.openSession("1", &s1);
    CHECK(!busy.ok() && busy.code == ErrorCode::Busy);
    s0->close();
    provider.closeSession("0");
    CHECK(provider.openSession("1", &s1).ok());
    s1->close();
    provider.closeSession("1");
}

void testLegacyTransportAndOisRing() {
    auto profile = createImx766MindOneProfile();
    auto synth = MtkIsp6sLegacyBackend::createSyntheticTransport(64, 48, 360);
    MtkIsp6sLegacyBackend backend(LegacyMtkDevicePaths{}, synth);
    CHECK(backend.open(profile).ok());
    CHECK(backend.setTestPattern(true).ok());
    CHECK(backend.configureMode(profile.modes[0]).ok());
    CHECK(backend.applyExposure(12000000ULL, 2.5f).ok());
    CHECK(backend.startStreaming().ok());

    CapturedFrame cf;
    CHECK(backend.dequeueFrame(&cf).ok());
    CHECK(cf.raw.width == 64U && cf.raw.height == 48U);
    CHECK(cf.exposure_ns == 12000000ULL);
    CHECK(std::fabs(cf.analog_gain - 2.5f) < 1e-3f);

    LegacySensorDiag diag;
    CHECK(backend.queryDiagnostics(&diag).ok());
    CHECK(diag.sensor_id == 0x0766U);
    CHECK(diag.test_pattern_enabled);

    std::vector<uint8_t> ee;
    CHECK(backend.readEeprom(0U, 32U, &ee).ok());
    CHECK(ee.size() == 32U);
    backend.close();

    namespace fs = std::filesystem;
    fs::path tmp_ois = fs::temp_directory_path() / "mindone_test_ois_ring";
    std::error_code ec;
    fs::remove_all(tmp_ois, ec);
    fs::create_directories(tmp_ois, ec);
    {
        std::ofstream(tmp_ois / "mode") << "ois\n";
        std::ofstream(tmp_ois / "status")
            << "powered=1 ready=1 sensor_idx=0 chip_id=0x0407 target=ois active=ois\n";
        std::ofstream(tmp_ois / "telemetry")
            << "id=0x0407 x=12 y=-8 gx=3 gy=-2 fx=100 fy=200 tick=42\n";
    }

    OisController ois(tmp_ois.string());
    CHECK(ois.startPolling(100U).ok());
    CHECK(ois.isPolling());
    std::this_thread::sleep_for(std::chrono::milliseconds(60));
    ois.stopPolling();
    CHECK(!ois.isPolling());

    VideoEisPipeline eis;
    size_t fed = ois.feedEisFromRing(&eis);
    CHECK(fed >= 2U);
    auto stats = ois.pollStats();
    CHECK(stats.total_reads >= fed && stats.online_samples >= fed);
    fs::remove_all(tmp_ois, ec);
}

void testEepromAndWarmAwbAndSensorDriver() {
    auto profile = createImx766MindOneProfile();
    auto wb_warm = profile.interpolateWbGains(2856.0f);
    auto wb_day = profile.interpolateWbGains(6500.0f);
    CHECK(wb_warm[2] > wb_day[2] + 0.3f);
    CHECK(wb_day[0] > wb_warm[0] + 0.2f);

    std::vector<uint8_t> blob(8192U, 0xFFU);
    auto calcChk = [&](size_t start, size_t end_incl) -> uint8_t {
        uint32_t sum = 0U;
        for (size_t i = start; i <= end_incl; ++i) {
            sum += blob[i];
        }
        return static_cast<uint8_t>((sum % 255U) + 1U);
    };
    blob[0x0000] = 0x01U;
    blob[0x0001] = 25U;
    blob[0x0002] = 12U;
    blob[0x0003] = 30U;
    blob[0x0004] = 0x01U;
    blob[0x0005] = 0x0BU;
    blob[0x0006] = 0x00U;
    blob[0x0007] = 0xFFU;
    for (size_t i = 0x0008; i <= 0x0011; ++i) {
        blob[i] = 0x00U;
    }
    blob[0x001F] = calcChk(0x0001, 0x0011);

    blob[0x0020] = 0x01U;
    blob[0x0021] = 0x00U;
    blob[0x0022] = 0x01U;
    blob[0x0023] = 0x69U;
    blob[0x0024] = 0x03U;
    blob[0x0025] = 0x4CU;
    blob[0x002F] = calcChk(0x0021, 0x0025);

    blob[0x0030] = 0x01U;
    blob[0x0031] = 86U;
    blob[0x0032] = 195U;
    blob[0x0033] = 195U;
    blob[0x0034] = 91U;
    blob[0x0035] = 87U;
    blob[0x0036] = 195U;
    blob[0x0037] = 195U;
    blob[0x0038] = 93U;
    blob[0x003F] = calcChk(0x0031, 0x0038);

    blob[0x0040] = 0x01U;
    blob[0x0041] = 0x07U;
    blob[0x0042] = 0x4CU;
    for (size_t i = 0x0043; i < 0x0087; ++i) {
        blob[i] = 0x00U;
    }
    for (size_t idx = 0; idx < 15U * 15U * 4U; ++idx) {
        uint16_t v = 8192U;
        blob[0x0087 + idx * 2U] = static_cast<uint8_t>(v & 0xFFU);
        blob[0x0087 + idx * 2U + 1U] = static_cast<uint8_t>((v >> 8U) & 0xFFU);
    }
    blob[0x08FF] = calcChk(0x0041, 0x078E);

    blob[0x109A] = 0x01U;
    for (size_t i = 0; i < 3072U; ++i) {
        blob[0x109B + i] = static_cast<uint8_t>(i & 0xFFU);
    }
    blob[0x1C9B] = calcChk(0x109B, 0x1C9A);

    Imx766EepromData ee;
    CHECK(parseImx766Eeprom(blob, &ee).ok());
    CHECK(ee.module_info_valid && ee.year == 2025U && ee.month == 12U && ee.day == 30U);
    CHECK(ee.af_valid && ee.af_infinity == 361U && ee.af_macro == 844U);
    CHECK(ee.awb_valid && std::fabs(ee.awb_unit_rg - (86.0f / 195.0f)) < 1e-4f);
    CHECK(ee.lsc_valid && ee.lsc.grid_w == 15U && ee.lsc.grid_h == 15U);
    CHECK(ee.qsc_valid && ee.qsc_bytes.size() == 3072U);

    SensorProfile cal_prof = profile;
    applyImx766EepromToProfile(ee, &cal_prof, true);
    CHECK(cal_prof.vcm_gravity.infinity_code_horiz == 361U);
    CHECK(cal_prof.vcm_gravity.macro_code_horiz == 844U);
    CHECK(cal_prof.default_lsc.grid_w == 15U && cal_prof.default_lsc.grid_h == 15U);

    OpenThreeAEngine warm_eng(profile);
    ThreeAInput warm_in;
    warm_in.af_mode = AfMode::Off;
    warm_in.ae_lock = true;
    warm_in.stats.cols = 16U;
    warm_in.stats.rows = 12U;
    warm_in.stats.linear_rgb.assign(192U, {0.060f, 0.055f, 0.014f});
    warm_in.stats.sharpness.assign(192U, 0.01f);
    ThreeAOutput warm_out = warm_eng.process(warm_in);
    CHECK(warm_out.wb_gains[2] > 3.2f && warm_out.wb_gains[0] < 1.3f);
    CHECK(warm_out.estimated_cct < 3400.0f);

    auto synth = MtkIsp6sLegacyBackend::createSyntheticTransport(64, 48, 360);
    std::shared_ptr<ICaptureBackend> base =
        std::make_shared<MtkIsp6sLegacyBackend>(LegacyMtkDevicePaths{}, synth);
    auto sensor = std::dynamic_pointer_cast<ISensorDriver>(base);
    CHECK(sensor != nullptr);
    CHECK(base->open(profile).ok());
    CHECK(sensor->setMode(0U, false).ok());
    CHECK(sensor->applyExposure(8000000ULL, 2.0f, 33333333ULL).ok());
    float temp_c = -100.0f;
    CHECK(sensor->readTemperatureC(&temp_c).ok());
    base->close();
}

void testRound2ThreeAAndSessionRegressions() {
    auto profile = createImx766MindOneProfile();

    RawImage flat_raw;
    flat_raw.width = 64;
    flat_raw.height = 48;
    flat_raw.bit_depth = 10;
    flat_raw.cfa = CfaPattern::Rggb;
    flat_raw.black_level = profile.black_level;
    flat_raw.white_level = profile.white_level;
    flat_raw.pixels.assign(64U * 48U, 300U);

    RawImage edge_raw = flat_raw;
    for (uint32_t y = 0; y < edge_raw.height; ++y) {
        for (uint32_t x = 0; x < edge_raw.width; ++x) {
            edge_raw.pixels[static_cast<size_t>(y) * edge_raw.width + x] =
                ((x / 4U) & 1U) ? 720U : 180U;
        }
    }
    StatsGrid s_flat = extractStatsGridFromRaw(flat_raw, 8U, 6U);
    StatsGrid s_edge = extractStatsGridFromRaw(edge_raw, 8U, 6U);
    double sum_flat = 0.0;
    double sum_edge = 0.0;
    for (size_t i = 0; i < s_flat.sharpness.size(); ++i) {
        sum_flat += s_flat.sharpness[i];
        sum_edge += s_edge.sharpness[i];
    }
    CHECK(sum_edge > sum_flat * 10.0 + 1e-4);

    OpenThreeAEngine cdaf(profile);
    const int32_t peak_vcm = 420;
    uint16_t cur_vcm = 680;
    bool locked = false;
    for (uint64_t f = 0; f < 90U; ++f) {
        ThreeAInput in;
        in.frame_number = f;
        in.af_mode = AfMode::Auto;
        in.af_trigger_start = (f == 0U);
        in.vcm_pipeline_lag_frames = 2U;
        in.current_vcm_code = cur_vcm;
        in.stats.cols = 8U;
        in.stats.rows = 6U;
        in.stats.linear_rgb.assign(48U, {0.18f, 0.18f, 0.18f});
        const float dist = static_cast<float>(static_cast<int32_t>(cur_vcm) - peak_vcm);
        const float sharp = 0.05f + 0.95f * std::exp(-(dist * dist) / (75.0f * 75.0f));
        in.stats.sharpness.assign(48U, sharp);
        ThreeAOutput out = cdaf.process(in);
        cur_vcm = out.target_vcm_code;
        if (out.af_state == AfState::FocusedLocked) {
            locked = true;
            break;
        }
    }
    CHECK(locked);
    CHECK(std::abs(static_cast<int32_t>(cur_vcm) - peak_vcm) <= 32);

    const uint16_t vcm_before_cancel = cur_vcm;
    ThreeAInput cancel_in;
    cancel_in.af_mode = AfMode::Auto;
    cancel_in.af_trigger_cancel = true;
    cancel_in.current_vcm_code = vcm_before_cancel;
    cancel_in.stats.cols = 8U;
    cancel_in.stats.rows = 6U;
    cancel_in.stats.linear_rgb.assign(48U, {0.18f, 0.18f, 0.18f});
    cancel_in.stats.sharpness.assign(48U, 0.5f);
    ThreeAOutput cancel_out = cdaf.process(cancel_in);
    CHECK(cancel_out.af_state == AfState::Inactive);
    CHECK(cancel_out.target_vcm_code == vcm_before_cancel);
    CHECK(cancel_out.ois_mode == OisRequestMode::StabilizeStill);

    cancel_in.af_trigger_cancel = false;
    ThreeAOutput post_cancel_out = cdaf.process(cancel_in);
    CHECK(post_cancel_out.af_state == AfState::Inactive);
    CHECK(post_cancel_out.target_vcm_code == vcm_before_cancel);

    auto synth50 = MtkIsp6sLegacyBackend::createSyntheticTransport(64, 48, 360);
    MtkIsp6sLegacyBackend backend50(LegacyMtkDevicePaths{}, synth50);
    CHECK(backend50.open(profile).ok());
    CHECK(backend50.configureMode(profile.modes[4]).ok());
    CHECK(backend50.startStreaming().ok());
    CapturedFrame cf50;
    CHECK(backend50.dequeueFrame(&cf50).ok());
    CHECK(!cf50.raw.is_quad_bayer);
    backend50.close();

    auto vk_isp = std::make_shared<mindone::cam::gpu::VulkanIspPipeline>();
    (void)vk_isp->initialize();
    auto fake_t = std::make_shared<FakeV4l2Transport>();
    auto fake_b = std::make_shared<V4l2CaptureBackend>(V4l2DevicePaths{}, fake_t);
    LogicalCameraInfo rear{"0", profile.sensor_id, false, 90, true};
    CameraSessionCore nv12_sess(profile, rear, fake_b, vk_isp);
    nv12_sess.setPreferNv12Preview(true);
    CHECK(nv12_sess.open().ok());
    StreamConfig psc{1, 64, 48, StreamFormat::Ycbcr420888, StreamUseCase::Preview, false, false};
    CHECK(nv12_sess.configureStreams({psc}).ok());
    CaptureRequest preq;
    preq.frame_number = 1;
    preq.output_stream_ids = {1};
    CaptureResult pres;
    CHECK(nv12_sess.processCaptureRequest(preq, &pres).ok());
    CHECK(pres.outputs.size() == 1U);
    CHECK(pres.outputs[0].nv12.valid());
    CHECK(!pres.outputs[0].preview_or_still.valid());
    nv12_sess.close();

    const std::array<int, 4> shift_x = {0, 2, 4, -2};
    const std::array<int, 4> shift_y = {0, -2, 2, 4};
    std::vector<RawImage> burst(4);
    for (size_t i = 0; i < 4U; ++i) {
        burst[i].width = 128;
        burst[i].height = 96;
        burst[i].bit_depth = 10;
        burst[i].cfa = CfaPattern::Rggb;
        burst[i].black_level = profile.black_level;
        burst[i].white_level = profile.white_level;
        burst[i].pixels.resize(128U * 96U);
        const int sx = shift_x[i];
        const int sy = shift_y[i];
        auto sampleScene = [](int x, int y) -> float {
            const int cx = std::clamp(x, 0, 127);
            const int cy = std::clamp(y, 0, 95);
            uint32_t h = static_cast<uint32_t>(cx / 4) * 73856093U ^
                         static_cast<uint32_t>(cy / 4) * 19349663U;
            h = (h ^ (h >> 13U)) * 1274126177U;
            const float block = static_cast<float>((h ^ (h >> 16U)) & 255U) * (1.0f / 255.0f);
            return 220.0f + 520.0f * block;
        };
        for (uint32_t y = 0; y < 96U; ++y) {
            for (uint32_t x = 0; x < 128U; ++x) {
                const float sig =
                    sampleScene(static_cast<int>(x) - sx, static_cast<int>(y) - sy);
                burst[i].pixels[static_cast<size_t>(y) * 128U + x] =
                    static_cast<uint16_t>(std::clamp(sig, 80.0f, 950.0f));
            }
        }
    }
    BurstAlignConfig bcfg;
    bcfg.analog_gain = 2.0f;
    bcfg.ref_frame_index = 0;
    BurstMergeResult bres;
    CHECK(mergeHdrPlusBurst(burst, profile, bcfg, &bres).ok());
    CHECK(bres.merged_raw.valid() && bres.motion_fields.size() == 4U);
    for (size_t i = 1; i < 4U; ++i) {
        const auto& mf = bres.motion_fields[i];
        const size_t mid = (mf.grid_h / 2U) * mf.grid_w + (mf.grid_w / 2U);
        CHECK(std::fabs(mf.shifts[mid].dx - static_cast<float>(shift_x[i]) * 0.5f) < 0.25f);
        CHECK(std::fabs(mf.shifts[mid].dy - static_cast<float>(shift_y[i]) * 0.5f) < 0.25f);
    }
    CHECK(bres.mean_abs_shift_px > 2.0f && bres.mean_abs_shift_px < 6.5f);
}

void testAfRegionAndAeCompensation() {
    auto profile = createImx766MindOneProfile();
    LogicalCameraInfo rear{"0", profile.sensor_id, false, 90, true};
    StaticCameraCharacteristics c0 = StaticMetadataBuilder::build(profile, rear);
    CHECK(c0.max_regions_ae == 1);
    CHECK(c0.max_regions_awb == 0);
    CHECK(c0.max_regions_af == 1);

    std::array<float, 4> roi{};
    std::array<int32_t, 5> clamped{};
    CHECK(OpenCameraProviderService::normalizeAfRegion(
        {1024, 768, 2048, 1536, 1000}, false, c0.active_array_width, c0.active_array_height,
        c0.max_res_active_array_width, c0.max_res_active_array_height, &roi, &clamped));
    CHECK(std::fabs(roi[0] - 0.25f) < 1e-4f && std::fabs(roi[1] - 0.25f) < 1e-4f);
    CHECK(std::fabs(roi[2] - 0.50f) < 1e-4f && std::fabs(roi[3] - 0.50f) < 1e-4f);
    CHECK(clamped == (std::array<int32_t, 5>{1024, 768, 2048, 1536, 1000}));

    CHECK(OpenCameraProviderService::normalizeAfRegion(
        {6144, 4608, 7168, 5376, 1000}, true, c0.active_array_width, c0.active_array_height,
        c0.max_res_active_array_width, c0.max_res_active_array_height, &roi, &clamped));
    CHECK(std::fabs(roi[0] - 0.75f) < 1e-4f && std::fabs(roi[1] - 0.75f) < 1e-4f);
    CHECK(std::fabs(roi[2] - 0.875f) < 1e-4f && std::fabs(roi[3] - 0.875f) < 1e-4f);
    CHECK(clamped == (std::array<int32_t, 5>{6144, 4608, 7168, 5376, 1000}));

    CHECK(!OpenCameraProviderService::normalizeAfRegion(
        {6144, 4608, 7168, 5376, 0}, true, c0.active_array_width, c0.active_array_height,
        c0.max_res_active_array_width, c0.max_res_active_array_height, &roi, &clamped));
    CHECK(clamped == (std::array<int32_t, 5>{0, 0, 0, 0, 0}));

    CHECK(OpenCameraProviderService::clampAeCompensation(25) == 12);
    CHECK(OpenCameraProviderService::clampAeCompensation(-25) == -12);
    CHECK(std::fabs(OpenCameraProviderService::aeCompensationStepsToEv(6) - 2.0f) < 1e-4f);
    CHECK(std::fabs(OpenCameraProviderService::aeCompensationStepsToEv(-6) + 2.0f) < 1e-4f);

    auto runAe = [&](float user_ev, bool lock) {
        OpenThreeAEngine eng(profile);
        ThreeAInput in;
        in.af_mode = AfMode::Off;
        in.ae_lock = lock;
        in.user_ev_compensation = user_ev;
        in.current_exposure_ns = 10000000ULL;
        in.current_analog_gain = 2.0f;
        in.stats.cols = 16U;
        in.stats.rows = 12U;
        in.stats.linear_rgb.assign(192U, {0.18f, 0.18f, 0.18f});
        in.stats.sharpness.assign(192U, 0.05f);
        return eng.process(in);
    };
    const ThreeAOutput out0 = runAe(0.0f, false);
    const ThreeAOutput out_plus = runAe(2.0f, false);
    const ThreeAOutput out_minus = runAe(-2.0f, false);
    const double tot0 = static_cast<double>(out0.target_exposure_ns) * out0.target_analog_gain;
    const double tot_p =
        static_cast<double>(out_plus.target_exposure_ns) * out_plus.target_analog_gain;
    const double tot_m =
        static_cast<double>(out_minus.target_exposure_ns) * out_minus.target_analog_gain;
    CHECK(tot_p > tot0 * 2.5);
    CHECK(tot_m < tot0 * 0.4);
    CHECK(std::fabs(out_plus.exposure_ev_compensation - 2.0f) < 1e-4f);
    CHECK(std::fabs(out_minus.exposure_ev_compensation + 2.0f) < 1e-4f);

    OpenThreeAEngine lock_eng(profile);
    ThreeAInput lock_in;
    lock_in.af_mode = AfMode::Off;
    lock_in.ae_lock = true;
    lock_in.user_ev_compensation = 0.0f;
    lock_in.current_exposure_ns = 10000000ULL;
    lock_in.current_analog_gain = 2.0f;
    lock_in.stats.cols = 16U;
    lock_in.stats.rows = 12U;
    lock_in.stats.linear_rgb.assign(192U, {0.18f, 0.18f, 0.18f});
    lock_in.stats.sharpness.assign(192U, 0.05f);
    const ThreeAOutput lk0 = lock_eng.process(lock_in);
    CHECK(lk0.ae_state == AeState::Locked);
    CHECK(lk0.target_exposure_ns == 10000000ULL);
    CHECK(std::fabs(lk0.target_analog_gain - 2.0f) < 1e-4f);

    lock_in.stats.linear_rgb.assign(192U, {0.60f, 0.60f, 0.60f});
    const ThreeAOutput lk_bright = lock_eng.process(lock_in);
    CHECK(lk_bright.ae_state == AeState::Locked);
    CHECK(lk_bright.target_exposure_ns == 10000000ULL);
    CHECK(std::fabs(lk_bright.target_analog_gain - 2.0f) < 1e-4f);

    lock_in.user_ev_compensation = 2.0f;
    const ThreeAOutput lk_plus2 = lock_eng.process(lock_in);
    const double lk_base = 10000000.0 * 2.0;
    const double lk_p2_tot =
        static_cast<double>(lk_plus2.target_exposure_ns) * lk_plus2.target_analog_gain;
    CHECK(lk_plus2.ae_state == AeState::Locked);
    CHECK(std::fabs(lk_p2_tot / lk_base - 4.0) < 0.05);

    lock_in.user_ev_compensation = -1.0f;
    const ThreeAOutput lk_minus1 = lock_eng.process(lock_in);
    const double lk_m1_tot =
        static_cast<double>(lk_minus1.target_exposure_ns) * lk_minus1.target_analog_gain;
    CHECK(lk_minus1.ae_state == AeState::Locked);
    CHECK(std::fabs(lk_m1_tot / lk_base - 0.5) < 0.05);

    lock_in.user_ev_compensation = 0.0f;
    const ThreeAOutput lk_back0 = lock_eng.process(lock_in);
    const double lk_b0_tot =
        static_cast<double>(lk_back0.target_exposure_ns) * lk_back0.target_analog_gain;
    CHECK(std::fabs(lk_b0_tot / lk_base - 1.0) < 0.05);

    const ThreeAOutput lk_simultaneous = runAe(1.0f, true);
    const double lk_sim_tot =
        static_cast<double>(lk_simultaneous.target_exposure_ns) * lk_simultaneous.target_analog_gain;
    CHECK(lk_simultaneous.ae_state == AeState::Locked);
    CHECK(std::fabs(lk_sim_tot / lk_base - 2.0) < 0.05);

    auto fake_t = std::make_shared<FakeV4l2Transport>();
    auto fake_b = std::make_shared<V4l2CaptureBackend>(V4l2DevicePaths{}, fake_t);
    CameraSessionCore sess(profile, rear, fake_b, nullptr);
    CHECK(sess.open().ok());
    StreamConfig psc{1, 64, 48, StreamFormat::Ycbcr420888, StreamUseCase::Preview, false, false};
    CHECK(sess.configureStreams({psc}).ok());
    CaptureRequest req;
    req.frame_number = 1;
    req.ae_exposure_compensation = 6;
    req.has_af_roi = true;
    req.af_roi_norm = {0.75f, 0.75f, 0.875f, 0.875f};
    req.android_af_region = {6144, 4608, 7168, 5376, 1000};
    req.output_stream_ids = {1};
    CaptureResult res;
    CHECK(sess.processCaptureRequest(req, &res).ok());
    CHECK(res.applied_ae_exposure_compensation == 6);
    CHECK(res.applied_af_region == (std::array<int32_t, 5>{6144, 4608, 7168, 5376, 1000}));
    sess.close();
}

void testWaveD1VideoRangeExifAndThreeACaps() {
    auto profile = createImx766MindOneProfile();
    LogicalCameraInfo rear{"0", profile.sensor_id, false, 90, true};

    OpenThreeAEngine video_3a(profile);
    ThreeAInput vin;
    vin.frame_number = 1;
    vin.sof_boottime_ns = 100000000ULL;
    vin.af_mode = AfMode::ContinuousVideo;
    vin.video_mode = true;
    vin.antiflicker_hz = 60;
    vin.max_shutter_ns = 15800000ULL;
    vin.current_exposure_ns = 10000000ULL;
    vin.current_analog_gain = 1.0f;
    vin.stats.cols = 4;
    vin.stats.rows = 4;
    vin.stats.linear_rgb.assign(16, {0.01f, 0.01f, 0.01f});
    vin.stats.sharpness.assign(16, 10.0f);
    ThreeAOutput vout = video_3a.process(vin);
    CHECK(vout.target_exposure_ns <= 15800000ULL);

    OpenThreeAEngine still_3a(profile);
    ThreeAInput sin = vin;
    sin.af_mode = AfMode::Off;
    sin.video_mode = false;
    sin.antiflicker_hz = 50;
    sin.max_shutter_ns = 0ULL;
    sin.gyro_rps = {0.01f, 0.01f, 0.01f};
    ThreeAOutput sout = still_3a.process(sin);
    CHECK(sout.ois_mode == OisRequestMode::StabilizeStill);
    CHECK(sout.target_exposure_ns == 30000000ULL);
    for (uint32_t df = 2; df <= 20; ++df) {
        sin.frame_number = df;
        sin.sof_boottime_ns = 100000000ULL + static_cast<uint64_t>(df) * 33333333ULL;
        sin.current_exposure_ns = sout.target_exposure_ns;
        sin.current_analog_gain = std::max(sout.target_analog_gain, 9.0f);
        sout = still_3a.process(sin);
    }
    CHECK(sout.target_exposure_ns == 50000000ULL);

    OpenThreeAEngine roi_3a(profile);
    ThreeAInput rin;
    rin.frame_number = 1;
    rin.sof_boottime_ns = 100000000ULL;
    rin.af_mode = AfMode::Off;
    rin.current_exposure_ns = 10000000ULL;
    rin.current_analog_gain = 1.0f;
    rin.stats.cols = 8;
    rin.stats.rows = 8;
    rin.stats.linear_rgb.assign(64, {0.50f, 0.50f, 0.50f});
    rin.stats.sharpness.assign(64, 10.0f);
    for (uint32_t y = 2; y < 6; ++y) {
        for (uint32_t x = 2; x < 6; ++x) {
            rin.stats.linear_rgb[y * 8 + x] = {0.03f, 0.03f, 0.03f};
        }
    }
    const ThreeAOutput r_global = roi_3a.process(rin);
    roi_3a.reset(profile);
    rin.has_ae_roi = true;
    rin.ae_roi_norm = {0.25f, 0.25f, 0.75f, 0.75f};
    const ThreeAOutput r_roi = roi_3a.process(rin);
    const double glob_tot =
        static_cast<double>(r_global.target_exposure_ns) * r_global.target_analog_gain;
    const double roi_tot = static_cast<double>(r_roi.target_exposure_ns) * r_roi.target_analog_gain;
    CHECK(roi_tot > glob_tot * 2.0);

    auto fake_t = std::make_shared<FakeV4l2Transport>();
    auto fake_b = std::make_shared<V4l2CaptureBackend>(V4l2DevicePaths{}, fake_t);
    CameraSessionCore sess(profile, rear, fake_b, nullptr);
    CHECK(sess.open().ok());
    std::vector<StreamConfig> streams = {
        {1, 64, 48, StreamFormat::Ycbcr420888, StreamUseCase::VideoRecord, false, false, 30},
        {2, 64, 48, StreamFormat::Blob, StreamUseCase::StillCapture, false, false, 0},
    };
    CHECK(sess.configureStreams(streams).ok());
    CaptureRequest req;
    req.frame_number = 1;
    req.antiflicker_hz = 60;
    req.android_antibanding_mode = 2;
    req.jpeg_orientation = 90;
    req.jpeg_quality = 95;
    req.zoom_ratio = 2.0f;
    req.request_lsc_map = true;
    req.output_stream_ids = {1, 2};
    CaptureResult res;
    CHECK(sess.processCaptureRequest(req, &res).ok());
    CHECK(res.applied_antibanding_mode == 2U);
    CHECK(res.applied_jpeg_orientation == 90);
    CHECK(res.applied_jpeg_quality == 95U);
    CHECK(std::fabs(res.applied_zoom_ratio - 2.0f) < 1e-4f);
    CHECK(res.sensor_noise_profile[0] > 0.0 && res.sensor_noise_profile[1] > 0.0);
    CHECK(res.lens_shading_map.size() ==
          static_cast<size_t>(sess.characteristics().lsc_map_width) *
              sess.characteristics().lsc_map_height * 4U);
    for (float g : res.lens_shading_map) {
        CHECK(g >= 1.0f && g <= 6.0f);
    }
    CHECK(res.outputs.size() == 2U);
    CHECK(res.outputs[0].nv12.valid());
    CHECK(res.outputs[0].nv12.range == YuvRange::Limited);
    for (uint8_t yv : res.outputs[0].nv12.y_plane) {
        CHECK(yv >= 16U && yv <= 235U);
    }
    CHECK(!res.outputs[1].jpeg_bytes.empty());
    std::string jpeg_str(reinterpret_cast<const char*>(res.outputs[1].jpeg_bytes.data()),
                         res.outputs[1].jpeg_bytes.size());
    CHECK(jpeg_str.find("2026:12:15 12:00:00") == std::string::npos);
    sess.close();
}

void testWaveG3ThreeAStabilityPdafRoiAndFpsInvariantEis() {
    auto profile = createImx766MindOneProfile();

    {
        OpenThreeAEngine ta(profile);
        ThreeAInput in;
        in.af_mode = AfMode::Off;
        in.antiflicker_hz = 50;
        in.current_exposure_ns = 10000000ULL;
        in.current_analog_gain = 1.0f;
        in.stats.cols = 16;
        in.stats.rows = 12;
        in.stats.linear_rgb.assign(192, {0.18f, 0.18f, 0.18f});
        in.stats.sharpness.assign(192, 0.1f);
        float prev_ev = 0.0f;
        for (int i = 0; i < 18; ++i) {
            in.sof_boottime_ns = 1000000000ULL + static_cast<uint64_t>(i) * 33333333ULL;
            in.stats.highlight_clipped_fraction = 0.008f + static_cast<float>(i) * 0.001f;
            auto out = ta.process(in);
            if (i > 0) {
                CHECK(std::fabs(out.exposure_ev_compensation - prev_ev) < 0.12f);
            }
            prev_ev = out.exposure_ev_compensation;
        }
        CHECK(prev_ev < -0.05f);
    }

    {
        OpenThreeAEngine ta(profile);
        ThreeAInput in;
        in.af_mode = AfMode::Off;
        in.antiflicker_hz = 50;
        in.current_exposure_ns = 10000000ULL;
        in.current_analog_gain = 1.5f;
        in.stats.cols = 16;
        in.stats.rows = 12;
        in.stats.linear_rgb.assign(192, {0.18f, 0.18f, 0.18f});
        in.stats.sharpness.assign(192, 0.1f);
        in.sof_boottime_ns = 1000000000ULL;
        auto out0 = ta.process(in);
        CHECK(out0.ae_state == AeState::Converged);
        const uint64_t settled_exp = out0.target_exposure_ns;
        const float settled_gain = out0.target_analog_gain;
        in.current_exposure_ns = settled_exp;
        in.current_analog_gain = settled_gain;
        for (int i = 1; i <= 10; ++i) {
            in.sof_boottime_ns = 1000000000ULL + static_cast<uint64_t>(i) * 33333333ULL;
            const float jitter = (i % 2 == 0) ? 0.184f : 0.176f;
            in.stats.linear_rgb.assign(192, {jitter, jitter, jitter});
            auto out = ta.process(in);
            CHECK(out.ae_state == AeState::Converged);
            CHECK(out.target_exposure_ns == settled_exp);
            CHECK(std::fabs(out.target_analog_gain - settled_gain) < 1e-5f);
        }
        in.antiflicker_hz = 60;
        in.sof_boottime_ns += 33333333ULL;
        in.stats.linear_rgb.assign(192, {0.18f, 0.18f, 0.18f});
        auto out_60 = ta.process(in);
        CHECK(out_60.target_exposure_ns == 16666666ULL);

        in.ae_lock = true;
        in.user_ev_compensation = 1.0f;
        in.sof_boottime_ns += 33333333ULL;
        auto out_locked = ta.process(in);
        CHECK(out_locked.ae_state == AeState::Locked);
        const uint64_t locked_exp = out_locked.target_exposure_ns;
        const float locked_gain = out_locked.target_analog_gain;
        in.ae_lock = false;
        in.current_exposure_ns = locked_exp;
        in.current_analog_gain = locked_gain;
        in.stats.linear_rgb.assign(192, {0.36f, 0.36f, 0.36f});
        in.sof_boottime_ns += 33333333ULL;
        auto out_unlocked = ta.process(in);
        CHECK(std::fabs(static_cast<double>(out_unlocked.target_exposure_ns) *
                            static_cast<double>(out_unlocked.target_analog_gain) -
                        static_cast<double>(locked_exp) * static_cast<double>(locked_gain)) <
              static_cast<double>(locked_exp) * static_cast<double>(locked_gain) * 0.05);
    }

    {
        OpenThreeAEngine ta(profile);
        ThreeAInput in;
        in.af_mode = AfMode::ContinuousPicture;
        in.stats.cols = 16;
        in.stats.rows = 12;
        in.stats.linear_rgb.assign(192, {0.18f, 0.18f, 0.18f});
        uint16_t cur_code = profile.vcm_gravity.infinity_code_horiz;
        bool locked = false;
        for (int f = 0; f < 40; ++f) {
            in.sof_boottime_ns = 1000000000ULL + static_cast<uint64_t>(f) * 33333333ULL;
            in.current_vcm_code = cur_code;
            const float dist = static_cast<float>(static_cast<int32_t>(cur_code) - 420);
            const float sharp = 1.0f / (1.0f + (dist * dist) / 2500.0f);
            in.stats.sharpness.assign(192, sharp);
            auto out = ta.process(in);
            cur_code = out.uncompensated_vcm_code;
            if (out.af_state == AfState::PassiveFocused) {
                locked = true;
                break;
            }
        }
        CHECK(locked);
        const uint16_t locked_code = cur_code;
        for (int f = 0; f < 2; ++f) {
            in.sof_boottime_ns += 33333333ULL;
            in.current_vcm_code = cur_code;
            in.stats.sharpness.assign(192, 0.2f);
            auto out = ta.process(in);
            CHECK(out.af_state == AfState::PassiveFocused);
            CHECK(out.uncompensated_vcm_code == locked_code);
        }
        in.sof_boottime_ns += 33333333ULL;
        in.stats.sharpness.assign(192, 0.2f);
        auto out_retrig = ta.process(in);
        CHECK(out_retrig.af_state == AfState::PassiveScan);
        CHECK(std::abs(static_cast<int32_t>(out_retrig.uncompensated_vcm_code) -
                       static_cast<int32_t>(locked_code)) <= 64);

        cur_code = out_retrig.uncompensated_vcm_code;
        bool relocked_far = false;
        for (int f = 0; f < 60; ++f) {
            in.sof_boottime_ns += 33333333ULL;
            in.current_vcm_code = cur_code;
            const float dist = static_cast<float>(static_cast<int32_t>(cur_code) - 700);
            const float sharp = 2.0f / (1.0f + (dist * dist) / 2500.0f);
            in.stats.sharpness.assign(192, sharp);
            auto out = ta.process(in);
            cur_code = out.uncompensated_vcm_code;
            if (out.af_state == AfState::PassiveFocused) {
                relocked_far = true;
                break;
            }
        }
        CHECK(relocked_far);
        CHECK(std::abs(static_cast<int32_t>(cur_code) - 700) <= 32);
    }

    {
        constexpr uint32_t kPairsPerRow = 128U;
        constexpr uint32_t kRawPxPerRow = kPairsPerRow * 2U;
        constexpr uint32_t kWidthBytes = (kRawPxPerRow / 4U) * 5U;
        constexpr uint32_t kRows = 64U;
        std::vector<uint8_t> pdaf_buf(static_cast<size_t>(kWidthBytes) * kRows, 0U);
        auto packRaw10 = [&](uint32_t y, uint32_t px, uint16_t val) {
            const uint32_t g = px >> 2U;
            const uint32_t sub = px & 3U;
            uint8_t* row = pdaf_buf.data() + static_cast<size_t>(y) * kWidthBytes;
            row[g * 5U + sub] = static_cast<uint8_t>((val >> 2U) & 0xFFU);
            row[g * 5U + 4U] &= static_cast<uint8_t>(~(3U << (sub * 2U)));
            row[g * 5U + 4U] |= static_cast<uint8_t>((val & 3U) << (sub * 2U));
        };
        for (uint32_t y = 0; y < kRows; ++y) {
            for (uint32_t p = 0; p < kPairsPerRow; ++p) {
                const bool right_half = (p >= 64U);
                const float x = static_cast<float>(p);
                const float shift = right_half ? 3.0f : -2.0f;
                const uint16_t lv = static_cast<uint16_t>(
                    std::clamp(512.0f + 300.0f * std::sin(x * 0.45f), 0.0f, 1023.0f));
                const uint16_t rv = static_cast<uint16_t>(
                    std::clamp(512.0f + 300.0f * std::sin((x - shift) * 0.45f), 0.0f, 1023.0f));
                packRaw10(y, p * 2U, lv);
                packRaw10(y, p * 2U + 1U, rv);
            }
        }
        PdafRoiSamples pdaf_left{};
        PdafRoiSamples pdaf_right{};
        V4l2CaptureBackend::decodePdafMetaBuffer(pdaf_buf.data(), pdaf_buf.size(), kWidthBytes,
                                                 kRows, {0.05f, 0.25f, 0.35f, 0.55f}, &pdaf_left);
        V4l2CaptureBackend::decodePdafMetaBuffer(pdaf_buf.data(), pdaf_buf.size(), kWidthBytes,
                                                 kRows, {0.70f, 0.25f, 0.95f, 0.55f}, &pdaf_right);
        const auto res_l = OpenThreeAEngine::solvePdafPhase(pdaf_left);
        const auto res_r = OpenThreeAEngine::solvePdafPhase(pdaf_right);
        CHECK(res_l.valid && res_r.valid);
        CHECK(res_l.phase_shift_px < -1.0f);
        CHECK(res_r.phase_shift_px > 1.5f);
    }

    {
        auto runStepAtFps = [](uint32_t fps) -> float {
            VideoEisConfig cfg;
            cfg.smooth_alpha = 0.15f;
            cfg.crop_margin = 0.25f;
            cfg.enable_ois_fusion = false;
            VideoEisPipeline eis(cfg);
            const uint64_t step_ns = 1000000000ULL / fps;
            const uint64_t t0 = 1000000000ULL;
            eis.pushGyroSample({t0, {0.0f, 0.0f, 0.0f}});
            for (uint64_t t = t0 + 2500000ULL; t <= t0 + 600000000ULL; t += 2500000ULL) {
                const float omega = (t < t0 + 50000000ULL) ? 1.5f : 0.0f;
                eis.pushGyroSample({t, {0.0f, omega, 0.0f}});
            }
            RollingShutterMesh mesh;
            for (uint64_t t = t0; t <= t0 + 400000000ULL; t += step_ns) {
                CHECK(eis.computeFrameMesh(t, 5000000ULL, &mesh).ok());
            }
            return mesh.residual_angle_deg;
        };
        const float deg30 = runStepAtFps(30U);
        const float deg60 = runStepAtFps(60U);
        const float deg120 = runStepAtFps(120U);
        CHECK(std::fabs(deg60 - deg30) < 0.8f);
        CHECK(std::fabs(deg120 - deg30) < 0.8f);
    }

    std::cout << "Wave G3 3A stability, off-center PDAF ROI, and FPS-invariant EIS: PASS\n";
}

class NightLagFakeBackend : public ICaptureBackend, public ISensorDriver {
  public:
    Status open(const SensorProfile& profile) override {
        profile_ = profile;
        opened_ = true;
        return Status::Ok();
    }

    Status configureMode(const SensorMode& mode) override {
        mode_ = mode;
        return Status::Ok();
    }

    Status startStreaming() override {
        streaming_ = true;
        return Status::Ok();
    }

    Status stopStreaming() override {
        streaming_ = false;
        return Status::Ok();
    }

    bool isStreaming() const override { return streaming_; }

    const SensorProfile& profile() const override { return profile_; }

    Status setMode(uint32_t mode_id, bool) override {
        for (const auto& m : profile_.modes) {
            if (m.id == mode_id) {
                mode_ = m;
                return Status::Ok();
            }
        }
        return Status::Error(ErrorCode::NotFound, "mode not found");
    }

    Status readTemperatureC(float* out_temp_c) override {
        if (out_temp_c) {
            *out_temp_c = 35.0f;
        }
        return Status::Ok();
    }

    Status applyExposure(uint64_t exposure_ns, float analog_gain,
                         uint64_t frame_duration_ns = 0ULL) override {
        applied_log.push_back({exposure_ns, analog_gain, frame_duration_ns});
        pending_exp_ns_ = exposure_ns;
        pending_gain_ = analog_gain;
        pending_lag_frames_ = lag_frames_config_;
        if (on_long_exposure_cb && exposure_ns > 100000000ULL) {
            auto cb = std::move(on_long_exposure_cb);
            on_long_exposure_cb = nullptr;
            cb();
        }
        return Status::Ok();
    }

    Status dequeueFrame(CapturedFrame* out_frame) override {
        if (!streaming_) {
            return Status::Error(ErrorCode::InvalidState, "not streaming");
        }
        if (pending_lag_frames_ > 0U) {
            --pending_lag_frames_;
        } else if (pending_exp_ns_ > 0ULL) {
            active_exp_ns_ = pending_exp_ns_;
            active_gain_ = pending_gain_;
        }
        ++seq_;
        out_frame->sequence = seq_;
        out_frame->sof_boottime_ns = 1000000000ULL + seq_ * 33333333ULL;
        out_frame->mode_id = mode_.id;
        out_frame->vcm_code = 260U;
        out_frame->exposure_ns = active_exp_ns_;
        out_frame->analog_gain = active_gain_;
        out_frame->gyro_rps = {0.0f, 0.0f, 0.0f};
        out_frame->raw.width = 64U;
        out_frame->raw.height = 48U;
        out_frame->raw.bit_depth = 10U;
        out_frame->raw.cfa = profile_.cfa;
        out_frame->raw.is_quad_bayer = mode_.is_quad_bayer;
        out_frame->raw.black_level = profile_.black_level;
        out_frame->raw.white_level = profile_.white_level;
        const uint16_t dark_val =
            static_cast<uint16_t>(profile_.black_level[0] + (active_exp_ns_ >= 100000000ULL ? 45U : 4U));
        out_frame->raw.pixels.assign(64U * 48U, dark_val);
        return Status::Ok();
    }

    void close() override {
        streaming_ = false;
        opened_ = false;
    }

    struct AppliedExp {
        uint64_t exp_ns = 0ULL;
        float gain = 1.0f;
        uint64_t frame_dur_ns = 0ULL;
    };

    SensorProfile profile_{};
    SensorMode mode_{};
    bool opened_ = false;
    bool streaming_ = false;
    uint64_t seq_ = 0ULL;
    uint64_t active_exp_ns_ = 16000000ULL;
    float active_gain_ = 16.0f;
    uint64_t pending_exp_ns_ = 0ULL;
    float pending_gain_ = 16.0f;
    uint32_t pending_lag_frames_ = 0U;
    uint32_t lag_frames_config_ = 2U;
    std::function<void()> on_long_exposure_cb;
    std::vector<AppliedExp> applied_log;
};

void testNightModeEndToEndBurstAndExposureRestore() {
    auto profile = createImx766MindOneProfile();
    auto backend = std::make_shared<NightLagFakeBackend>();
    LogicalCameraInfo rear{"0", profile.sensor_id, false, 90, true};
    CameraSessionCore session(profile, rear, backend, nullptr, nullptr, 4);
    CHECK(session.open().ok());

    std::vector<StreamConfig> streams = {
        {1, 64, 48, StreamFormat::Ycbcr420888, StreamUseCase::Preview, false, false},
        {2, 64, 48, StreamFormat::Blob, StreamUseCase::StillCapture, false, false},
    };
    CHECK(session.configureStreams(streams).ok());

    for (uint32_t fn = 1; fn <= 2; ++fn) {
        CaptureRequest preq;
        preq.frame_number = fn;
        preq.target_fps_min = 15U;
        preq.target_fps_max = 30U;
        preq.output_stream_ids = {1};
        CaptureResult pres;
        CHECK(session.processCaptureRequest(preq, &pres).ok());
    }
    backend->active_exp_ns_ = 16000000ULL;
    backend->active_gain_ = 16.0f;
    backend->pending_exp_ns_ = 0ULL;
    backend->pending_lag_frames_ = 0U;
    backend->applied_log.clear();

    CaptureRequest nreq;
    nreq.frame_number = 3;
    nreq.is_still_capture = true;
    nreq.enable_hdr_plus = true;
    nreq.hdr_burst_frames = 8;
    nreq.android_scene_mode = 5;
    nreq.target_fps_min = 15U;
    nreq.target_fps_max = 30U;
    nreq.output_stream_ids = {2};
    CaptureResult nres;
    CHECK(session.processCaptureRequest(nreq, &nres).ok());
    CHECK(backend->applied_log.size() >= 2U);
    CHECK(backend->applied_log.front().exp_ns > 100000000ULL);
    CHECK(backend->applied_log.back().exp_ns == 16000000ULL);
    CHECK(nres.used_hdr_plus_burst);
    CHECK(nres.hdr_frames_merged == 8U);
    CHECK(nres.applied_exposure_ns > 100000000ULL);
    CHECK(nres.outputs.size() == 1U && nres.outputs[0].jpeg_bytes.size() > 100U);

    backend->active_exp_ns_ = 16000000ULL;
    backend->active_gain_ = 16.0f;
    backend->pending_exp_ns_ = 0ULL;
    backend->pending_lag_frames_ = 0U;
    backend->applied_log.clear();
    backend->on_long_exposure_cb = [&session]() { session.requestFlushAbort(); };
    CaptureRequest nreq_abort = nreq;
    nreq_abort.frame_number = 4;
    CaptureResult nres_abort;
    CHECK(!session.processCaptureRequest(nreq_abort, &nres_abort).ok());
    CHECK(backend->applied_log.size() >= 2U);
    CHECK(backend->applied_log.front().exp_ns > 100000000ULL);
    CHECK(backend->applied_log.back().exp_ns == 16000000ULL);

    session.close();
    std::cout << "Night Mode end-to-end long shutter burst & exposure restore: PASS\n";
}

void testDelayedAeStabilityAndPdafDivergenceFallback() {
    auto profile = createImx766MindOneProfile();

    for (uint32_t hw_lag : {2U, 3U}) {
        OpenThreeAEngine ta(profile);
        std::deque<double> sensor_pipe(hw_lag, 10000000.0);
        const double scene_lux_scale = 0.18 / 80000000.0;
        double prev_y = 0.0;
        uint32_t big_reversals = 0U;
        double prev_dy = 0.0;
        bool converged = false;
        for (int f = 0; f < 45; ++f) {
            const double active_total = sensor_pipe.front();
            sensor_pipe.pop_front();
            const float y = static_cast<float>(std::clamp(active_total * scene_lux_scale, 0.002, 1.0));
            if (f > 0) {
                const double dy = static_cast<double>(y) - prev_y;
                if (f > 1 && dy * prev_dy < -0.002) {
                    ++big_reversals;
                }
                prev_dy = dy;
            }
            prev_y = static_cast<double>(y);

            ThreeAInput in;
            in.frame_number = static_cast<uint64_t>(f + 1);
            in.sof_boottime_ns = 1000000000ULL + static_cast<uint64_t>(f) * 33333333ULL;
            in.af_mode = AfMode::Off;
            in.video_mode = true;
            in.antiflicker_hz = 50;
            in.max_shutter_ns = 33333333ULL;
            in.ae_pipeline_lag_frames = 3U;
            in.current_exposure_ns = 10000000ULL;
            in.current_analog_gain = 1.0f;
            in.stats.cols = 16;
            in.stats.rows = 12;
            in.stats.linear_rgb.assign(192, {y, y, y});
            in.stats.sharpness.assign(192, 0.1f);
            const auto out = ta.process(in);
            const double cmd_total =
                static_cast<double>(out.target_exposure_ns) * static_cast<double>(out.target_analog_gain);
            sensor_pipe.push_back(cmd_total);
            if (out.ae_state == AeState::Converged && std::fabs(y - 0.18f) < 0.03f) {
                converged = true;
            }
        }
        CHECK(converged);
        CHECK(big_reversals == 0U);
        CHECK(std::fabs(prev_y - 0.18) < 0.03);
    }

    {
        OpenThreeAEngine ta(profile);
        uint16_t cur_code = profile.vcm_gravity.infinity_code_horiz;
        bool locked = false;
        for (int f = 0; f < 50; ++f) {
            ThreeAInput in;
            in.frame_number = static_cast<uint64_t>(f + 1);
            in.sof_boottime_ns = 1000000000ULL + static_cast<uint64_t>(f) * 33333333ULL;
            in.af_mode = AfMode::ContinuousPicture;
            in.current_vcm_code = cur_code;
            in.has_pdaf_result = true;
            in.pdaf_result.valid = true;
            in.pdaf_result.confidence = 0.85f;
            const float err_codes = static_cast<float>(500 - static_cast<int32_t>(cur_code));
            in.pdaf_result.phase_shift_px = -err_codes / 18.0f;
            in.pdaf_result.delta_vcm_code = -err_codes;
            in.stats.cols = 16;
            in.stats.rows = 12;
            in.stats.linear_rgb.assign(192, {0.18f, 0.18f, 0.18f});
            const float dist = static_cast<float>(static_cast<int32_t>(cur_code) - 500);
            const float sharp = 1.0f / (1.0f + (dist * dist) / 2500.0f);
            in.stats.sharpness.assign(192, sharp);
            const auto out = ta.process(in);
            cur_code = out.uncompensated_vcm_code;
            if (out.af_state == AfState::PassiveFocused) {
                locked = true;
                break;
            }
        }
        CHECK(locked);
        CHECK(std::abs(static_cast<int32_t>(cur_code) - 500) <= 32);
    }

    {
        OpenThreeAEngine ta(profile);
        uint16_t cur_code = profile.vcm_gravity.infinity_code_horiz;
        uint16_t prev_code = cur_code;
        bool locked = false;
        bool snapped_back = false;
        for (int f = 0; f < 160; ++f) {
            ThreeAInput in;
            in.frame_number = static_cast<uint64_t>(f + 1);
            in.sof_boottime_ns = 1000000000ULL + static_cast<uint64_t>(f) * 33333333ULL;
            in.af_mode = AfMode::ContinuousVideo;
            in.vcm_pipeline_lag_frames = 2U;
            in.current_vcm_code = cur_code;
            in.has_pdaf_result = true;
            in.pdaf_result.valid = true;
            in.pdaf_result.confidence = 0.85f;
            const float err_codes = static_cast<float>(600 - static_cast<int32_t>(cur_code));
            in.pdaf_result.phase_shift_px = err_codes / 18.0f;
            in.pdaf_result.delta_vcm_code = err_codes;
            in.stats.cols = 16;
            in.stats.rows = 12;
            in.stats.linear_rgb.assign(192, {0.18f, 0.18f, 0.18f});
            const float dist = static_cast<float>(static_cast<int32_t>(cur_code) - 600);
            in.stats.sharpness.assign(192, 1.0f / (1.0f + (dist * dist) / 2500.0f));
            const auto out = ta.process(in);
            if (out.uncompensated_vcm_code < prev_code) {
                snapped_back = true;
            }
            prev_code = out.uncompensated_vcm_code;
            cur_code = out.uncompensated_vcm_code;
            if (out.af_state == AfState::PassiveFocused) {
                locked = true;
                break;
            }
        }
        CHECK(locked);
        CHECK(!snapped_back);
        CHECK(std::abs(static_cast<int32_t>(cur_code) - 600) <= 12);
    }

    {
        OpenThreeAEngine ta(profile);
        uint16_t cur_code = profile.vcm_gravity.infinity_code_horiz;
        bool cdaf_locked = false;
        for (int f = 0; f < 60; ++f) {
            ThreeAInput in;
            in.frame_number = static_cast<uint64_t>(f + 1);
            in.sof_boottime_ns = 1000000000ULL + static_cast<uint64_t>(f) * 33333333ULL;
            in.af_mode = AfMode::ContinuousPicture;
            in.current_vcm_code = cur_code;
            in.has_pdaf_result = true;
            in.pdaf_result.valid = true;
            in.pdaf_result.confidence = 0.85f;
            const float err_codes = static_cast<float>(500 - static_cast<int32_t>(cur_code));
            in.pdaf_result.phase_shift_px = -err_codes / 18.0f;
            in.pdaf_result.delta_vcm_code = -err_codes;
            in.stats.cols = 16;
            in.stats.rows = 12;
            in.stats.linear_rgb.assign(192, {0.18f, 0.18f, 0.18f});
            const float dist = static_cast<float>(static_cast<int32_t>(cur_code) - 500);
            in.stats.sharpness.assign(192, 1.0f / (1.0f + (dist * dist) / 2500.0f));
            const auto out = ta.process(in);
            cur_code = out.uncompensated_vcm_code;
            if (out.af_state == AfState::PassiveFocused) {
                cdaf_locked = true;
                break;
            }
        }
        CHECK(cdaf_locked);
        bool pdaf_rearmed = false;
        for (int f = 60; f < 75; ++f) {
            ThreeAInput in;
            in.frame_number = static_cast<uint64_t>(f + 1);
            in.sof_boottime_ns = 1000000000ULL + static_cast<uint64_t>(f) * 33333333ULL;
            in.af_mode = AfMode::ContinuousPicture;
            in.current_vcm_code = cur_code;
            in.has_pdaf_result = true;
            in.pdaf_result.valid = true;
            in.pdaf_result.confidence = 0.85f;
            const float err_codes = static_cast<float>(300 - static_cast<int32_t>(cur_code));
            in.pdaf_result.phase_shift_px = err_codes / 18.0f;
            in.pdaf_result.delta_vcm_code = err_codes;
            in.stats.cols = 16;
            in.stats.rows = 12;
            in.stats.linear_rgb.assign(192, {0.18f, 0.18f, 0.18f});
            const float dist = static_cast<float>(static_cast<int32_t>(cur_code) - 300);
            in.stats.sharpness.assign(192, 1.0f / (1.0f + (dist * dist) / 2500.0f));
            const auto out = ta.process(in);
            cur_code = out.uncompensated_vcm_code;
            if (out.af_state == AfState::PassiveFocused &&
                std::abs(static_cast<int32_t>(cur_code) - 300) <= 12) {
                pdaf_rearmed = true;
                break;
            }
        }
        CHECK(pdaf_rearmed);
    }
    std::cout << "Delayed AE stability & diverging PDAF fallback: PASS\n";
}

void testVideoAntiflickerAndGyroShutterStability() {
    auto profile = createImx766MindOneProfile();
    OpenThreeAEngine ta(profile);
    uint64_t exp_ns = 30000000ULL;
    float gain = 1.5f;
    for (int f = 0; f < 20; ++f) {
        ThreeAInput in;
        in.frame_number = static_cast<uint64_t>(f + 1);
        in.sof_boottime_ns = 1000000000ULL + static_cast<uint64_t>(f) * 33333333ULL;
        in.video_mode = true;
        in.af_mode = AfMode::ContinuousVideo;
        in.antiflicker_hz = 50U;
        in.max_shutter_ns = 32533333ULL;
        in.ae_pipeline_lag_frames = 4U;
        in.current_exposure_ns = exp_ns;
        in.current_analog_gain = gain;
        in.gyro_rps = {(f & 1) ? 0.28f : 0.05f, 0.12f, 0.0f};
        in.stats.cols = 16;
        in.stats.rows = 12;
        in.stats.linear_rgb.assign(192, {0.07f, 0.07f, 0.07f});
        in.stats.sharpness.assign(192, 0.2f);
        const auto out = ta.process(in);
        CHECK(out.target_exposure_ns == 30000000ULL);
        CHECK(out.target_exposure_ns % 10000000ULL == 0ULL);
        exp_ns = out.target_exposure_ns;
        gain = out.target_analog_gain;
    }

    OpenThreeAEngine still_ta(profile);
    ThreeAInput sin;
    sin.frame_number = 1;
    sin.sof_boottime_ns = 2000000000ULL;
    sin.video_mode = false;
    sin.af_mode = AfMode::ContinuousPicture;
    sin.antiflicker_hz = 50U;
    sin.current_exposure_ns = 20000000ULL;
    sin.current_analog_gain = 1.0f;
    sin.gyro_rps = {0.22f, 0.0f, 0.0f};
    sin.stats.cols = 16;
    sin.stats.rows = 12;
    sin.stats.linear_rgb.assign(192, {0.08f, 0.08f, 0.08f});
    sin.stats.sharpness.assign(192, 0.2f);
    const auto sout = still_ta.process(sin);
    CHECK(sout.target_exposure_ns >= 20000000ULL);
    CHECK(sout.target_exposure_ns <= 20000000ULL);
    CHECK(sout.target_exposure_ns % 10000000ULL == 0ULL);

    ThreeAOutput wout;
    for (int f = 20; f < 32; ++f) {
        ThreeAInput whip;
        whip.frame_number = static_cast<uint64_t>(f + 1);
        whip.sof_boottime_ns = 1000000000ULL + static_cast<uint64_t>(f) * 33333333ULL;
        whip.video_mode = true;
        whip.af_mode = AfMode::ContinuousVideo;
        whip.antiflicker_hz = 50U;
        whip.max_shutter_ns = 32533333ULL;
        whip.ae_pipeline_lag_frames = 4U;
        whip.current_exposure_ns = exp_ns;
        whip.current_analog_gain = gain;
        whip.gyro_rps = {0.95f, 0.0f, 0.0f};
        whip.stats.cols = 16;
        whip.stats.rows = 12;
        whip.stats.linear_rgb.assign(192, {0.07f, 0.07f, 0.07f});
        whip.stats.sharpness.assign(192, 0.2f);
        wout = ta.process(whip);
        exp_ns = wout.target_exposure_ns;
        gain = wout.target_analog_gain;
    }
    CHECK(wout.target_exposure_ns == 10000000ULL);
    std::cout << "Video 50Hz antibanding clamp & handheld gyro stability: PASS\n";
}

void testFlashModesNightPreviewCapEepromDccAndAdaptiveVideoCaf() {
    auto profile = createImx766MindOneProfile();

    {
        OpenThreeAEngine ta(profile);
        ThreeAInput in;
        in.af_mode = AfMode::Off;
        in.ae_mode = 2U;
        in.current_exposure_ns = 30000000ULL;
        in.current_analog_gain = 6.0f;
        in.stats.cols = 8;
        in.stats.rows = 6;
        in.stats.linear_rgb.assign(48, {0.03f, 0.03f, 0.03f});
        in.stats.sharpness.assign(48, 0.1f);
        auto out_dark0 = ta.process(in);
        CHECK(out_dark0.ae_state == AeState::Searching);

        in.current_exposure_ns = out_dark0.target_exposure_ns;
        in.current_analog_gain = out_dark0.target_analog_gain;
        in.stats.linear_rgb.assign(48, {0.18f, 0.18f, 0.18f});
        auto out_dark_conv = ta.process(in);
        CHECK(out_dark_conv.ae_state == AeState::FlashRequired);

        ta.reset(profile);
        in.ae_mode = 4U;
        in.current_exposure_ns = 30000000ULL;
        in.current_analog_gain = 6.0f;
        in.stats.linear_rgb.assign(48, {0.03f, 0.03f, 0.03f});
        auto out_redeye0 = ta.process(in);
        CHECK(out_redeye0.ae_state == AeState::Searching);
        in.current_exposure_ns = out_redeye0.target_exposure_ns;
        in.current_analog_gain = out_redeye0.target_analog_gain;
        in.stats.linear_rgb.assign(48, {0.18f, 0.18f, 0.18f});
        CHECK(ta.process(in).ae_state == AeState::FlashRequired);

        ta.reset(profile);
        in.ae_mode = 2U;
        in.user_ev_compensation = 2.0f;
        in.current_exposure_ns = 10000000ULL;
        in.current_analog_gain = 1.0f;
        in.stats.linear_rgb.assign(48, {0.18f, 0.18f, 0.18f});
        const double room_lux_per_ns = 0.18 / 10000000.0;
        bool saw_spurious_flash = false;
        AeState ev_final = AeState::Inactive;
        for (int f = 0; f < 12; ++f) {
            auto out_ev = ta.process(in);
            ev_final = out_ev.ae_state;
            if (out_ev.ae_state == AeState::FlashRequired) {
                saw_spurious_flash = true;
            }
            in.current_exposure_ns = out_ev.target_exposure_ns;
            in.current_analog_gain = out_ev.target_analog_gain;
            const float y = static_cast<float>(std::clamp(
                static_cast<double>(in.current_exposure_ns) *
                    static_cast<double>(in.current_analog_gain) * room_lux_per_ns,
                0.001, 1.0));
            in.stats.linear_rgb.assign(48, {y, y, y});
        }
        CHECK(!saw_spurious_flash);
        CHECK(ev_final == AeState::Converged);
        in.user_ev_compensation = 0.0f;

        ta.reset(profile);
        in.current_exposure_ns = 10000000ULL;
        in.current_analog_gain = 1.0f;
        in.stats.linear_rgb.assign(48, {0.18f, 0.18f, 0.18f});
        auto out_bright = ta.process(in);
        CHECK(out_bright.ae_state == AeState::Converged);

        ta.reset(profile);
        in.ae_precapture_start = true;
        in.current_exposure_ns = 30000000ULL;
        in.current_analog_gain = 6.0f;
        in.stats.linear_rgb.assign(48, {0.03f, 0.03f, 0.03f});
        auto out_pre0 = ta.process(in);
        CHECK(out_pre0.ae_state == AeState::Precapture);
        in.ae_precapture_start = false;
        AeState last_st = out_pre0.ae_state;
        for (int i = 0; i < 6; ++i) {
            last_st = ta.process(in).ae_state;
            if (last_st == AeState::FlashRequired) {
                break;
            }
        }
        CHECK(last_st == AeState::FlashRequired);

        for (const std::pair<uint32_t, uint64_t>& cfg :
             std::array<std::pair<uint32_t, uint64_t>, 2>{
                 {{50U, 33333333ULL}, {60U, 100000000ULL}}}) {
            ta.reset(profile);
            ThreeAInput dark_in;
            dark_in.ae_mode = 2U;
            dark_in.antiflicker_hz = cfg.first;
            dark_in.max_shutter_ns = cfg.second;
            dark_in.current_exposure_ns = 10000000ULL;
            dark_in.current_analog_gain = 4.0f;
            dark_in.stats.cols = 8;
            dark_in.stats.rows = 6;
            dark_in.stats.linear_rgb.assign(48, {0.005f, 0.005f, 0.005f});
            auto st0 = ta.process(dark_in);
            CHECK(st0.ae_state == AeState::Searching);
            AeState settled = st0.ae_state;
            for (int f = 0; f < 6; ++f) {
                dark_in.current_exposure_ns = st0.target_exposure_ns;
                dark_in.current_analog_gain = st0.target_analog_gain;
                st0 = ta.process(dark_in);
                settled = st0.ae_state;
                if (settled == AeState::FlashRequired) {
                    break;
                }
            }
            CHECK(settled == AeState::FlashRequired);
        }
    }

    {
        class FlashTrackTransport : public FakeV4l2Transport {
          public:
            Status armStrobe(uint32_t duration_ms) override {
                ++strobe_count;
                last_duration_ms = duration_ms;
                return Status::Ok();
            }
            Status pullFrame(const SensorProfile& prof, const SensorMode& mode, uint64_t seq,
                             CapturedFrame* out_frame) override {
                Status st = FakeV4l2Transport::pullFrame(prof, mode, seq, out_frame);
                out_frame->exposure_ns = dark ? 30000000ULL : 10000000ULL;
                out_frame->analog_gain = dark ? 8.0f : 1.0f;
                const uint16_t dn = dark ? 72U : 260U;
                out_frame->raw.pixels.assign(64U * 48U, dn);
                return st;
            }
            bool dark = false;
            uint32_t strobe_count = 0U;
            uint32_t last_duration_ms = 0U;
        };

        auto ft = std::make_shared<FlashTrackTransport>();
        auto fb = std::make_shared<V4l2CaptureBackend>(V4l2DevicePaths{}, ft);
        LogicalCameraInfo rear{"0", profile.sensor_id, false, 90, true};
        CameraSessionCore sess(profile, rear, fb, nullptr);
        CHECK(sess.open().ok());
        std::vector<StreamConfig> streams = {
            {1, 64, 48, StreamFormat::Ycbcr420888, StreamUseCase::Preview, false, false},
            {2, 64, 48, StreamFormat::Blob, StreamUseCase::StillCapture, false, false},
        };
        CHECK(sess.configureStreams(streams).ok());

        CaptureRequest preq;
        preq.frame_number = 1;
        preq.android_ae_mode = 3;
        preq.output_stream_ids = {1};
        CaptureResult pres;
        CHECK(sess.processCaptureRequest(preq, &pres).ok());
        CHECK(!pres.flash_fired && ft->strobe_count == 0U);

        CaptureRequest always_still;
        always_still.frame_number = 2;
        always_still.is_still_capture = true;
        always_still.android_ae_mode = 3;
        always_still.output_stream_ids = {2};
        CaptureResult always_res;
        CHECK(sess.processCaptureRequest(always_still, &always_res).ok());
        CHECK(always_res.flash_fired && ft->strobe_count == 1U && ft->last_duration_ms == 300U);

        CaptureRequest auto_bright;
        auto_bright.frame_number = 3;
        auto_bright.is_still_capture = true;
        auto_bright.android_ae_mode = 2;
        auto_bright.output_stream_ids = {2};
        CaptureResult auto_bright_res;
        CHECK(sess.processCaptureRequest(auto_bright, &auto_bright_res).ok());
        CHECK(!auto_bright_res.flash_fired && ft->strobe_count == 1U);

        ft->dark = true;
        CaptureRequest auto_dark_prev;
        auto_dark_prev.frame_number = 4;
        auto_dark_prev.android_ae_mode = 2;
        auto_dark_prev.output_stream_ids = {1};
        CaptureResult auto_dark_prev_res;
        CHECK(sess.processCaptureRequest(auto_dark_prev, &auto_dark_prev_res).ok());
        CHECK(auto_dark_prev_res.three_a.ae_state == AeState::Searching);
        CHECK(!auto_dark_prev_res.flash_fired && ft->strobe_count == 1U);

        CaptureResult auto_dark_prev_settled;
        for (uint32_t fn = 5; fn <= 10; ++fn) {
            auto_dark_prev.frame_number = fn;
            CHECK(sess.processCaptureRequest(auto_dark_prev, &auto_dark_prev_settled).ok());
            if (auto_dark_prev_settled.three_a.ae_state == AeState::FlashRequired) {
                break;
            }
        }
        CHECK(auto_dark_prev_settled.three_a.ae_state == AeState::FlashRequired);
        CHECK(!auto_dark_prev_settled.flash_fired && ft->strobe_count == 1U);

        CaptureRequest auto_dark_still;
        auto_dark_still.frame_number = 11;
        auto_dark_still.is_still_capture = true;
        auto_dark_still.android_ae_mode = 2;
        auto_dark_still.output_stream_ids = {2};
        CaptureResult auto_dark_still_res;
        CHECK(sess.processCaptureRequest(auto_dark_still, &auto_dark_still_res).ok());
        CHECK(auto_dark_still_res.flash_fired && ft->strobe_count == 2U);
        sess.close();
    }

    {
        auto backend = std::make_shared<NightLagFakeBackend>();
        LogicalCameraInfo rear{"0", profile.sensor_id, false, 90, true};
        CameraSessionCore sess(profile, rear, backend, nullptr, nullptr, 4);
        CHECK(sess.open().ok());
        std::vector<StreamConfig> streams = {
            {1, 64, 48, StreamFormat::Ycbcr420888, StreamUseCase::Preview, false, false},
            {2, 64, 48, StreamFormat::Blob, StreamUseCase::StillCapture, false, false},
        };
        CHECK(sess.configureStreams(streams).ok());
        backend->active_exp_ns_ = 20000000ULL;
        backend->active_gain_ = 16.0f;
        backend->applied_log.clear();

        for (uint32_t fn = 1; fn <= 4; ++fn) {
            CaptureRequest np_req;
            np_req.frame_number = fn;
            np_req.is_still_capture = false;
            np_req.android_scene_mode = 5;
            np_req.antiflicker_hz = 50;
            np_req.output_stream_ids = {1};
            CaptureResult np_res;
            CHECK(sess.processCaptureRequest(np_req, &np_res).ok());
            CHECK(!np_res.used_hdr_plus_burst);
            CHECK(np_res.three_a.target_exposure_ns <= 80000000ULL);
            CHECK(np_res.three_a.target_exposure_ns % 10000000ULL == 0ULL);
        }
        for (const auto& entry : backend->applied_log) {
            CHECK(entry.exp_ns <= 80000000ULL);
        }
        sess.close();
    }

    {
        auto calcChk = [](const std::vector<uint8_t>& blob, size_t start, size_t end_incl) {
            uint64_t sum = 0ULL;
            for (size_t i = start; i <= end_incl; ++i) {
                sum += blob[i];
            }
            return static_cast<uint8_t>((sum % 255ULL) + 1ULL);
        };

        std::vector<uint8_t> d602_blob(0x2000U, 0xFFU);
        d602_blob[0x0AF8U] = 0x01U;
        d602_blob[0x0AF9U] = 0x03U;
        d602_blob[0x0AFAU] = 0xECU;
        d602_blob[0x0AFBU] = 'D';
        d602_blob[0x0AFCU] = '6';
        d602_blob[0x0AFDU] = '0';
        d602_blob[0x0AFEU] = '2';
        d602_blob[0x0B07U] = 8U;
        d602_blob[0x0B08U] = 8U;
        d602_blob[0x0B09U] = 10U;
        d602_blob[0x0B0AU] = 0U;
        for (size_t i = 0; i < 64U; ++i) {
            const uint16_t raw = static_cast<uint16_t>(30720U);
            d602_blob[0x0B0BU + i * 2U] = static_cast<uint8_t>(raw & 0xFFU);
            d602_blob[0x0B0BU + i * 2U + 1U] = static_cast<uint8_t>((raw >> 8U) & 0xFFU);
        }
        d602_blob[0x0EE7U] = calcChk(d602_blob, 0x0AF9U, 0x0EE6U);

        Imx766EepromData ee_d602{};
        CHECK(parseImx766Eeprom(d602_blob, &ee_d602).ok());
        CHECK(ee_d602.pdaf_dcc_valid && ee_d602.pdaf_dcc_grid_w == 8U &&
              ee_d602.pdaf_dcc_grid_h == 8U);
        CHECK(std::fabs(ee_d602.pdaf_dcc_coeff - 30.0f) < 0.05f);

        SensorProfile prof_dcc = profile;
        applyImx766EepromToProfile(ee_d602, &prof_dcc, false);
        CHECK(std::fabs(prof_dcc.samplePdafDcc(0.5f, 0.5f) - 30.0f) < 0.05f);

        static constexpr uint16_t kGoldenMindOneD602Grid[64] = {
            0xE7FAU, 0x8B7EU, 0x7C29U, 0x9425U, 0x7E4DU, 0x7CD8U, 0x9DF5U, 0x73D4U,
            0xFE00U, 0x953DU, 0x70AAU, 0x724BU, 0x72FEU, 0x711FU, 0x7D3CU, 0x7D61U,
            0xC1C7U, 0x8CAFU, 0x6A58U, 0x7697U, 0x7867U, 0x7415U, 0x7229U, 0x8B7BU,
            0x777DU, 0x7D2BU, 0x68D4U, 0x74FAU, 0x835FU, 0x82BDU, 0x6EF8U, 0x7C9FU,
            0x9F83U, 0x766AU, 0x7584U, 0x74F7U, 0x854BU, 0x6B37U, 0x6F65U, 0x54C6U,
            0x7CF8U, 0x88E8U, 0x68D1U, 0x6FB9U, 0x98F3U, 0x7DE0U, 0x63D3U, 0x60D3U,
            0x6F69U, 0x7AF0U, 0x697DU, 0x783CU, 0x9207U, 0x851DU, 0x6C53U, 0x7D99U,
            0x6F77U, 0x69EFU, 0x869FU, 0x8021U, 0x65FEU, 0x78C2U, 0x8134U, 0x9104U,
        };
        std::vector<uint8_t> golden_blob(0x2000U, 0x00U);
        golden_blob[0x0AF8U] = 0x01U;
        golden_blob[0x0AF9U] = 0x03U;
        golden_blob[0x0AFAU] = 0xECU;
        golden_blob[0x0AFBU] = 'D';
        golden_blob[0x0AFCU] = '6';
        golden_blob[0x0AFDU] = '0';
        golden_blob[0x0AFEU] = '2';
        golden_blob[0x0B07U] = 8U;
        golden_blob[0x0B08U] = 8U;
        golden_blob[0x0B09U] = 10U;
        golden_blob[0x0B0AU] = 0U;
        for (size_t i = 0; i < 64U; ++i) {
            const uint16_t raw = kGoldenMindOneD602Grid[i];
            golden_blob[0x0B0BU + i * 2U] = static_cast<uint8_t>(raw & 0xFFU);
            golden_blob[0x0B0BU + i * 2U + 1U] = static_cast<uint8_t>((raw >> 8U) & 0xFFU);
        }
        golden_blob[0x0EE7U] = calcChk(golden_blob, 0x0AF9U, 0x0EE6U);

        Imx766EepromData ee_golden{};
        CHECK(parseImx766Eeprom(golden_blob, &ee_golden).ok());
        CHECK(ee_golden.pdaf_dcc_valid && ee_golden.pdaf_dcc_grid_w == 8U &&
              ee_golden.pdaf_dcc_grid_h == 8U);
        CHECK(std::fabs(ee_golden.pdaf_dcc_coeff - 29.9326f) < 0.05f);
        SensorProfile prof_golden = profile;
        applyImx766EepromToProfile(ee_golden, &prof_golden, false);
        CHECK(std::fabs(prof_golden.samplePdafDcc(0.5f, 0.5f) - 30.0f) < 1.5f);
        CHECK(prof_golden.samplePdafDcc(0.0f, 1.0f / 7.0f) <= 60.0f &&
              prof_golden.samplePdafDcc(0.0f, 1.0f / 7.0f) >= 55.0f);

        std::vector<uint8_t> oos_d602 = d602_blob;
        oos_d602[0x0B0BU] = 0x00U;
        oos_d602[0x0B0CU] = 0x08U;
        oos_d602[0x0EE7U] = calcChk(oos_d602, 0x0AF9U, 0x0EE6U);
        Imx766EepromData ee_oos{};
        CHECK(!parseImx766Eeprom(oos_d602, &ee_oos).ok());
        CHECK(!ee_oos.pdaf_dcc_valid);

        std::vector<uint8_t> oversized_d602 = d602_blob;
        oversized_d602[0x0B07U] = 10U;
        oversized_d602[0x0B08U] = 8U;
        oversized_d602[0x0EE7U] = calcChk(oversized_d602, 0x0AF9U, 0x0EE6U);
        Imx766EepromData ee_over{};
        CHECK(!parseImx766Eeprom(oversized_d602, &ee_over).ok());
        CHECK(!ee_over.pdaf_dcc_valid);

        std::vector<uint8_t> sony_blob(0x1000U, 0xFFU);
        sony_blob[0x0B05U] = 0x01U;
        for (size_t i = 0; i < 48U; ++i) {
            const uint16_t raw = static_cast<uint16_t>(24U * 16U);
            sony_blob[0x0B06U + i * 2U] = static_cast<uint8_t>((raw >> 8U) & 0xFFU);
            sony_blob[0x0B06U + i * 2U + 1U] = static_cast<uint8_t>(raw & 0xFFU);
        }
        sony_blob[0x0B06U + 96U] = calcChk(sony_blob, 0x0B06U, 0x0B06U + 95U);
        Imx766EepromData ee_sony{};
        CHECK(!parseImx766Eeprom(sony_blob, &ee_sony).ok());
        CHECK(!ee_sony.pdaf_dcc_valid);
        SensorProfile prof_fallback = profile;
        applyImx766EepromToProfile(ee_sony, &prof_fallback, false);
        CHECK(std::fabs(prof_fallback.samplePdafDcc(0.5f, 0.5f) - 18.0f) < 1e-4f);

        std::vector<uint8_t> bad_blob(0x1000U, 0xFFU);
        bad_blob[0x0B05U] = 0x01U;
        for (size_t i = 0; i < 48U; ++i) {
            bad_blob[0x0B06U + i * 2U] = 0x00U;
            bad_blob[0x0B06U + i * 2U + 1U] = 0x08U;
        }
        bad_blob[0x0B06U + 96U] = calcChk(bad_blob, 0x0B06U, 0x0B06U + 95U);
        Imx766EepromData ee_bad{};
        CHECK(!parseImx766Eeprom(bad_blob, &ee_bad).ok());
        CHECK(!ee_bad.pdaf_dcc_valid);

        std::vector<uint8_t> pdaf_buf(160U * 16U, 0x40U);
        PdafRoiSamples p_valid{};
        PdafRoiSamples p_oob{};
        V4l2CaptureBackend::decodePdafMetaBuffer(pdaf_buf.data(), pdaf_buf.size(), 160U, 16U,
                                                 {0.3f, 0.3f, 0.7f, 0.7f}, &p_valid, 29.5f);
        V4l2CaptureBackend::decodePdafMetaBuffer(pdaf_buf.data(), pdaf_buf.size(), 160U, 16U,
                                                 {0.3f, 0.3f, 0.7f, 0.7f}, &p_oob, 120.0f);
        CHECK(std::fabs(p_valid.dcc_coeff - 29.5f) < 1e-4f);
        CHECK(std::fabs(p_oob.dcc_coeff - 18.0f) < 1e-4f);
    }

    {
        OpenThreeAEngine ta(profile);
        ThreeAInput fine_in;
        fine_in.af_mode = AfMode::ContinuousVideo;
        fine_in.current_vcm_code = 240U;
        fine_in.has_pdaf_result = true;
        fine_in.pdaf_result.valid = true;
        fine_in.pdaf_result.confidence = 0.90f;
        fine_in.pdaf_result.phase_shift_px = 1.0f;
        fine_in.pdaf_result.delta_vcm_code = 20.0f;
        fine_in.stats.cols = 4;
        fine_in.stats.rows = 4;
        fine_in.stats.linear_rgb.assign(16, {0.18f, 0.18f, 0.18f});
        fine_in.stats.sharpness.assign(16, 0.2f);
        auto out_fine = ta.process(fine_in);
        const int32_t fine_step =
            static_cast<int32_t>(out_fine.uncompensated_vcm_code) - 240;
        CHECK(fine_step > 0 && fine_step <= 12);

        ta.reset(profile);
        ThreeAInput big_in = fine_in;
        big_in.pdaf_result.phase_shift_px = 10.0f;
        big_in.pdaf_result.delta_vcm_code = 240.0f;
        auto out_big = ta.process(big_in);
        const int32_t big_step =
            static_cast<int32_t>(out_big.uncompensated_vcm_code) - 240;
        CHECK(big_step >= 35 && big_step <= 40);

        ta.reset(profile);
        ThreeAInput lowc_in = big_in;
        lowc_in.pdaf_result.confidence = 0.45f;
        auto out_lowc = ta.process(lowc_in);
        const int32_t lowc_step =
            static_cast<int32_t>(out_lowc.uncompensated_vcm_code) - 240;
        CHECK(lowc_step > 0 && lowc_step <= 12);
    }

    {
        OpenThreeAEngine night_gyro_ta(profile);
        ThreeAInput ng_in;
        ng_in.frame_number = 1;
        ng_in.sof_boottime_ns = 1000000000ULL;
        ng_in.af_mode = AfMode::ContinuousPicture;
        ng_in.video_mode = false;
        ng_in.night_scene = true;
        ng_in.antiflicker_hz = 50U;
        ng_in.gyro_rps = {0.30f, 0.0f, 0.0f};
        ng_in.current_exposure_ns = 20000000ULL;
        ng_in.current_analog_gain = 4.0f;
        ng_in.stats.cols = 8;
        ng_in.stats.rows = 6;
        ng_in.stats.linear_rgb.assign(48, {0.01f, 0.01f, 0.01f});
        ng_in.stats.sharpness.assign(48, 0.2f);
        const auto ng_out = night_gyro_ta.process(ng_in);
        CHECK(ng_out.target_exposure_ns <= 20000000ULL);

        OpenThreeAEngine day_fast_ta(profile);
        ThreeAInput df_in = ng_in;
        df_in.night_scene = false;
        df_in.antiflicker_hz = 0U;
        df_in.gyro_rps = {0.40f, 0.0f, 0.0f};
        const auto df_out = day_fast_ta.process(df_in);
        CHECK(df_out.target_exposure_ns <= 8333333ULL);
    }

    {
        for (uint8_t lag : {uint8_t{0}, uint8_t{3}}) {
            OpenThreeAEngine warm_ta(profile);
            WarmThreeASeed seed;
            seed.valid = true;
            seed.exposure_ns = 30000000ULL;
            seed.analog_gain = 4.0f;
            seed.wb_gains = {2.1f, 1.0f, 1.7f};
            seed.estimated_cct = 4800.0f;
            warm_ta.seedWarmState(seed);

            ThreeAInput win;
            win.frame_number = 1;
            win.sof_boottime_ns = 1000000000ULL;
            win.af_mode = AfMode::Off;
            win.video_mode = true;
            win.antiflicker_hz = 50U;
            win.ae_pipeline_lag_frames = lag;
            win.current_exposure_ns = 10000000ULL;
            win.current_analog_gain = 1.0f;
            win.stats.cols = 8;
            win.stats.rows = 6;
            win.stats.linear_rgb.assign(48, {0.18f, 0.18f, 0.18f});
            win.stats.sharpness.assign(48, 0.2f);
            const auto wout = warm_ta.process(win);
            CHECK(wout.target_exposure_ns == 30000000ULL);
            CHECK(std::fabs(wout.target_analog_gain - 4.0f) < 0.05f);

            OpenThreeAEngine warm_still(profile);
            warm_still.seedWarmState(seed);
            ThreeAInput swin = win;
            swin.video_mode = false;
            const auto swout = warm_still.process(swin);
            const double still_total =
                static_cast<double>(swout.target_exposure_ns) *
                static_cast<double>(swout.target_analog_gain);
            CHECK(std::fabs(still_total - 120000000.0) < 1500000.0);
        }

        OpenThreeAEngine warm_ramp_ta(profile);
        WarmThreeASeed seed;
        seed.valid = true;
        seed.exposure_ns = 30000000ULL;
        seed.analog_gain = 4.0f;
        warm_ramp_ta.seedWarmState(seed);
        ThreeAInput rin;
        rin.frame_number = 1;
        rin.sof_boottime_ns = 1000000000ULL;
        rin.af_mode = AfMode::Off;
        rin.antiflicker_hz = 50U;
        rin.ae_pipeline_lag_frames = 3U;
        rin.current_exposure_ns = 10000000ULL;
        rin.current_analog_gain = 1.0f;
        rin.stats.cols = 8;
        rin.stats.rows = 6;
        rin.stats.linear_rgb.assign(48, {0.09f, 0.09f, 0.09f});
        rin.stats.sharpness.assign(48, 0.2f);
        const auto rout = warm_ramp_ta.process(rin);
        const double total_out =
            static_cast<double>(rout.target_exposure_ns) * static_cast<double>(rout.target_analog_gain);
        CHECK(total_out > 135000000.0 && total_out < 190000000.0);
    }

    {
        SensorProfile inv_prof = profile;
        inv_prof.vcm_gravity.min_code = 700U;
        inv_prof.vcm_gravity.max_code = 900U;
        inv_prof.vcm_gravity.infinity_code_horiz = 700U;
        inv_prof.vcm_gravity.macro_code_horiz = 500U;
        OpenThreeAEngine inv_ta(inv_prof);
        ThreeAInput iin;
        iin.af_mode = AfMode::ContinuousPicture;
        iin.current_vcm_code = 750U;
        iin.has_pdaf_result = true;
        iin.pdaf_result.valid = true;
        iin.pdaf_result.confidence = 0.85f;
        iin.pdaf_result.phase_shift_px = 2.0f;
        iin.pdaf_result.delta_vcm_code = 36.0f;
        iin.stats.cols = 4;
        iin.stats.rows = 4;
        iin.stats.linear_rgb.assign(16, {0.18f, 0.18f, 0.18f});
        iin.stats.sharpness.assign(16, 0.2f);
        const auto iout = inv_ta.process(iin);
        CHECK(iout.uncompensated_vcm_code >= 700U && iout.uncompensated_vcm_code <= 900U);

        OpenThreeAEngine rec_ta(profile);
        uint16_t cur_code = profile.vcm_gravity.infinity_code_horiz;
        for (int f = 0; f < 6; ++f) {
            ThreeAInput pin;
            pin.frame_number = static_cast<uint64_t>(f + 1);
            pin.sof_boottime_ns = 1000000000ULL + static_cast<uint64_t>(f) * 33333333ULL;
            pin.af_mode = AfMode::ContinuousPicture;
            pin.current_vcm_code = cur_code;
            pin.has_pdaf_result = true;
            pin.pdaf_result.valid = true;
            pin.pdaf_result.confidence = 0.85f;
            pin.pdaf_result.phase_shift_px = -5.0f;
            pin.pdaf_result.delta_vcm_code = -90.0f;
            pin.stats.cols = 4;
            pin.stats.rows = 4;
            pin.stats.linear_rgb.assign(16, {0.18f, 0.18f, 0.18f});
            pin.stats.sharpness.assign(16, 0.01f);
            cur_code = rec_ta.process(pin).uncompensated_vcm_code;
        }
        bool recovered = false;
        for (int f = 6; f < 24; ++f) {
            ThreeAInput pin;
            pin.frame_number = static_cast<uint64_t>(f + 1);
            pin.sof_boottime_ns = 1000000000ULL + static_cast<uint64_t>(f) * 33333333ULL;
            pin.af_mode = AfMode::ContinuousPicture;
            pin.current_vcm_code = cur_code;
            pin.has_pdaf_result = true;
            pin.pdaf_result.valid = true;
            pin.pdaf_result.confidence = 0.85f;
            const float err = static_cast<float>(520 - static_cast<int32_t>(cur_code));
            pin.pdaf_result.phase_shift_px = err / 18.0f;
            pin.pdaf_result.delta_vcm_code = err;
            pin.stats.cols = 4;
            pin.stats.rows = 4;
            pin.stats.linear_rgb.assign(16, {0.18f, 0.18f, 0.18f});
            pin.stats.sharpness.assign(16, 0.01f);
            const auto pout = rec_ta.process(pin);
            cur_code = pout.uncompensated_vcm_code;
            if (pout.af_state == AfState::PassiveFocused &&
                std::abs(static_cast<int32_t>(cur_code) - 520) <= 12) {
                recovered = true;
                break;
            }
        }
        CHECK(recovered);
    }

    std::cout << "Flash ON/AUTO, Night preview cap, EEPROM DCC & adaptive video CAF: PASS\n";
}

void testPortraitModeAndSuperResZoomSessionIntegration() {
    auto profile = createImx766MindOneProfile();

    {
        class PortraitSceneTransport : public IV4l2Transport {
          public:
            Status openDevices(const V4l2DevicePaths&) override { return Status::Ok(); }
            Status negotiateFormat(const SensorMode& mode, V4l2NegotiatedFormat* out_fmt) override {
                *out_fmt = V4l2CaptureBackend::computeFormatForMode(mode);
                return Status::Ok();
            }
            Status setStreaming(bool) override { return Status::Ok(); }
            Status pullFrame(const SensorProfile& prof, const SensorMode& mode, uint64_t seq,
                             CapturedFrame* out_frame) override {
                out_frame->sequence = seq;
                out_frame->sof_boottime_ns = 3000000000ULL + seq * 33333333ULL;
                out_frame->mode_id = mode.id;
                out_frame->vcm_code = 300U;
                out_frame->exposure_ns = 10000000ULL;
                out_frame->analog_gain = 1.0f;
                out_frame->raw.width = 192U;
                out_frame->raw.height = 144U;
                out_frame->raw.sensor_full_width = 192U;
                out_frame->raw.sensor_full_height = 144U;
                out_frame->raw.bit_depth = 10U;
                out_frame->raw.cfa = prof.cfa;
                out_frame->raw.is_quad_bayer = false;
                out_frame->raw.black_level = prof.black_level;
                out_frame->raw.white_level = prof.white_level;
                out_frame->raw.pixels.resize(192U * 144U);
                for (uint32_t y = 0; y < 144U; ++y) {
                    const float dy = (static_cast<float>(y) - 72.0f) / 48.0f;
                    for (uint32_t x = 0; x < 192U; ++x) {
                        const float dx = (static_cast<float>(x) - 96.0f) / 51.0f;
                        const bool in_subj = (dx * dx + dy * dy) <= 1.0f;
                        const float lin = in_subj ? (((x / 4U + y / 4U) & 1U) ? 0.50f : 0.25f)
                                                  : (((x / 2U + y / 2U) & 1U) ? 0.72f : 0.08f);
                        const uint8_t ch = cfaChannelAt(prof.cfa, x, y);
                        const float bl = prof.black_level[ch];
                        out_frame->raw.pixels[static_cast<size_t>(y) * 192U + x] =
                            static_cast<uint16_t>(std::clamp(
                                std::lround(bl + lin * (prof.white_level - bl)), 0L, 1023L));
                    }
                }
                return Status::Ok();
            }
            void closeDevices() override {}
        };

#if !defined(MINDONE_ENABLE_MNN) && defined(MINDONE_TEST_MNN_BRIDGE_PATH)
        std::error_code ec;
        const std::filesystem::path work =
            std::filesystem::temp_directory_path(ec) /
            ("mindone_test_portrait_models_" + std::to_string(static_cast<long>(::getpid())));
        std::filesystem::remove_all(work, ec);
        std::filesystem::create_directories(work, ec);
        {
            std::ofstream f(work / "selfie_segmenter_fp16.mnn", std::ios::binary);
            CHECK(f.good());
            f.write("SELFP", 5);
        }
        ::setenv("MINDONE_MNN_BRIDGE_PATH", MINDONE_TEST_MNN_BRIDGE_PATH, 1);

        auto ai = std::make_shared<AiPhotoEngine>();
        AiPhotoConfig aicfg;
        aicfg.model_dir = work.string();
        aicfg.enable_pmrid = false;
        aicfg.enable_ia3dlut = false;
        aicfg.enable_c5_awb = false;
        aicfg.enable_sci_night = false;
        aicfg.enable_selfie_mask = true;
        CHECK(ai->initialize(aicfg).ok());
        CHECK(ai->stats().selfie_loaded);

        auto regionVar = [](const RgbImageU8& img, uint32_t x0, uint32_t y0, uint32_t x1,
                            uint32_t y1) -> double {
            double s = 0.0;
            double s2 = 0.0;
            uint64_t n = 0;
            for (uint32_t y = y0; y < y1; ++y) {
                for (uint32_t x = x0; x < x1; ++x) {
                    const size_t o = (static_cast<size_t>(y) * img.width + x) * 3U;
                    const double l = 0.2126 * img.rgb[o] + 0.7152 * img.rgb[o + 1U] +
                                     0.0722 * img.rgb[o + 2U];
                    s += l;
                    s2 += l * l;
                    ++n;
                }
            }
            const double m = s / static_cast<double>(std::max<uint64_t>(n, 1ULL));
            return std::max(0.0, s2 / static_cast<double>(std::max<uint64_t>(n, 1ULL)) - m * m);
        };

        for (bool front : {false, true}) {
            auto tr = std::make_shared<PortraitSceneTransport>();
            auto bk = std::make_shared<V4l2CaptureBackend>(V4l2DevicePaths{}, tr);
            auto isp = std::make_shared<LinearIspPipeline>();
            LogicalCameraInfo cam{front ? "1" : "0", profile.sensor_id, front, front ? 270 : 90,
                                  true};
            CameraSessionCore sess(profile, cam, bk, isp);
            sess.setAiEngine(ai);
            CHECK(sess.open().ok());
            CHECK(sess.configureStreams(
                          {{1, 192, 144, StreamFormat::Blob, StreamUseCase::StillCapture, false,
                            false}})
                      .ok());

            CaptureRequest normal_req;
            normal_req.frame_number = 1;
            normal_req.is_still_capture = true;
            normal_req.android_scene_mode = 0;
            normal_req.output_stream_ids = {1};
            CaptureResult normal_res;
            CHECK(sess.processCaptureRequest(normal_req, &normal_res).ok());
            CHECK(normal_res.applied_scene_mode == 0U);
            CHECK(!normal_res.used_ai_bokeh);
            CHECK(!normal_res.outputs.empty() && normal_res.outputs[0].preview_or_still.valid());

            CaptureRequest port_req;
            port_req.frame_number = 2;
            port_req.is_still_capture = true;
            port_req.android_scene_mode = 3;
            port_req.output_stream_ids = {1};
            CaptureResult port_res;
            CHECK(sess.processCaptureRequest(port_req, &port_res).ok());
            CHECK(port_res.applied_scene_mode == 3U);
            CHECK(port_res.applied_control_mode == 2U);
            CHECK(port_res.used_ai_bokeh);
            CHECK(!port_res.outputs.empty() && port_res.outputs[0].preview_or_still.valid());

            const double bg_norm =
                regionVar(normal_res.outputs[0].preview_or_still, 8U, 8U, 44U, 44U);
            const double bg_port =
                regionVar(port_res.outputs[0].preview_or_still, 8U, 8U, 44U, 44U);
            const double fg_norm =
                regionVar(normal_res.outputs[0].preview_or_still, 76U, 54U, 116U, 90U);
            const double fg_port =
                regionVar(port_res.outputs[0].preview_or_still, 76U, 54U, 116U, 90U);
            CHECK(bg_port < bg_norm * 0.40);
            CHECK(std::fabs(fg_port - fg_norm) < fg_norm * 0.05 + 1.0);

            CaptureRequest custom_ccm_req = port_req;
            custom_ccm_req.frame_number = 3;
            custom_ccm_req.android_color_correction_mode = 0;
            custom_ccm_req.has_custom_color_transform = true;
            custom_ccm_req.custom_color_transform = Matrix3x3{};
            CaptureResult custom_ccm_res;
            CHECK(sess.processCaptureRequest(custom_ccm_req, &custom_ccm_res).ok());
            CHECK(!custom_ccm_res.used_ai_bokeh);

            std::unique_ptr<DeferredStillTask> deferred;
            CaptureResult imm_res;
            port_req.frame_number = 4;
            CHECK(sess.processCaptureRequestSplit(port_req, &imm_res, &deferred).ok());
            CHECK(deferred != nullptr && deferred->portrait_scene);
            std::vector<OutputFrame> def_frames;
            CHECK(CameraSessionCore::executeDeferredStillTask(*deferred, &def_frames).ok());
            CHECK(def_frames.size() == 1U && def_frames[0].jpeg_bytes.size() > 100U);

            sess.close();
        }

        {
            std::ofstream f(work / "selfie_segmenter_fp16.mnn", std::ios::binary | std::ios::trunc);
            CHECK(f.good());
            f.write("SELF", 4);
        }
        auto ai_full = std::make_shared<AiPhotoEngine>();
        CHECK(ai_full->initialize(aicfg).ok());
        auto tr_full = std::make_shared<PortraitSceneTransport>();
        auto bk_full = std::make_shared<V4l2CaptureBackend>(V4l2DevicePaths{}, tr_full);
        auto isp_full = std::make_shared<LinearIspPipeline>();
        LogicalCameraInfo rear{"0", profile.sensor_id, false, 90, true};
        CameraSessionCore sess_full(profile, rear, bk_full, isp_full);
        sess_full.setAiEngine(ai_full);
        CHECK(sess_full.open().ok());
        CHECK(sess_full
                  .configureStreams({{1, 192, 144, StreamFormat::Blob, StreamUseCase::StillCapture,
                                      false, false}})
                  .ok());
        CaptureRequest req_noop;
        req_noop.frame_number = 1;
        req_noop.is_still_capture = true;
        req_noop.android_scene_mode = 3;
        req_noop.output_stream_ids = {1};
        CaptureResult res_noop;
        CHECK(sess_full.processCaptureRequest(req_noop, &res_noop).ok());
        CHECK(!res_noop.used_ai_bokeh);
        sess_full.close();

        ::unsetenv("MINDONE_MNN_BRIDGE_PATH");
        std::filesystem::remove_all(work, ec);
#endif
    }

    {
        class ZoomBurstTransport : public IV4l2Transport {
          public:
            Status openDevices(const V4l2DevicePaths&) override { return Status::Ok(); }
            Status negotiateFormat(const SensorMode& mode, V4l2NegotiatedFormat* out_fmt) override {
                *out_fmt = V4l2CaptureBackend::computeFormatForMode(mode);
                return Status::Ok();
            }
            Status setStreaming(bool) override { return Status::Ok(); }
            Status pullFrame(const SensorProfile& prof, const SensorMode& mode, uint64_t seq,
                             CapturedFrame* out_frame) override {
                static constexpr float kShifts[4][2] = {
                    {0.0f, 0.0f}, {0.5f, 0.0f}, {0.0f, 0.5f}, {0.5f, 0.5f}};
                const float sx = kShifts[seq & 3U][0];
                const float sy = kShifts[seq & 3U][1];
                out_frame->sequence = seq;
                out_frame->sof_boottime_ns = 4000000000ULL + seq * 33333333ULL;
                out_frame->mode_id = mode.id;
                out_frame->vcm_code = 280U;
                out_frame->exposure_ns = 10000000ULL;
                out_frame->analog_gain = 1.0f;
                out_frame->raw.width = 256U;
                out_frame->raw.height = 192U;
                out_frame->raw.sensor_full_width = 256U;
                out_frame->raw.sensor_full_height = 192U;
                out_frame->raw.bit_depth = 10U;
                out_frame->raw.cfa = prof.cfa;
                out_frame->raw.is_quad_bayer = false;
                out_frame->raw.black_level = prof.black_level;
                out_frame->raw.white_level = prof.white_level;
                out_frame->raw.pixels.resize(256U * 192U);
                for (uint32_t y = 0; y < 192U; ++y) {
                    const float fy = static_cast<float>(y) - sy;
                    for (uint32_t x = 0; x < 256U; ++x) {
                        const float fx = static_cast<float>(x) - sx;
                        const bool inner_box =
                            (fx >= 96.0f && fx < 160.0f && fy >= 72.0f && fy < 120.0f);
                        const float wave = 0.08f * std::sin(fx * 0.45f) * std::cos(fy * 0.35f);
                        const float lin = std::clamp((inner_box ? 0.65f : 0.14f) + wave, 0.03f, 0.92f);
                        const uint8_t ch = cfaChannelAt(prof.cfa, x, y);
                        const float bl = prof.black_level[ch];
                        out_frame->raw.pixels[static_cast<size_t>(y) * 256U + x] =
                            static_cast<uint16_t>(std::clamp(
                                std::lround(bl + lin * (prof.white_level - bl)), 0L, 1023L));
                    }
                }
                return Status::Ok();
            }
            void closeDevices() override {}
        };

        auto tr = std::make_shared<ZoomBurstTransport>();
        auto bk = std::make_shared<V4l2CaptureBackend>(V4l2DevicePaths{}, tr);
        auto isp = std::make_shared<LinearIspPipeline>();
        LogicalCameraInfo rear{"0", profile.sensor_id, false, 90, true};
        CameraSessionCore sess(profile, rear, bk, isp);
        CHECK(sess.open().ok());
        CHECK(sess.configureStreams(
                      {{1, 256, 192, StreamFormat::Blob, StreamUseCase::StillCapture, false,
                        false}})
                  .ok());

        CaptureRequest req_2x;
        req_2x.frame_number = 1;
        req_2x.is_still_capture = true;
        req_2x.has_zoom_ratio = true;
        req_2x.zoom_ratio = 2.0f;
        req_2x.output_stream_ids = {1};
        CaptureResult res_2x;
        CHECK(sess.processCaptureRequest(req_2x, &res_2x).ok());
        CHECK(res_2x.used_wronski_mfsr);
        CHECK(res_2x.used_hdr_plus_burst);
        CHECK(res_2x.hdr_frames_merged >= 3U);
        CHECK(std::fabs(res_2x.applied_zoom_ratio - 2.0f) < 1e-4f);
        CHECK(res_2x.outputs.size() == 1U && res_2x.outputs[0].preview_or_still.valid() &&
              res_2x.outputs[0].jpeg_bytes.size() > 100U);

        const RgbImageU8& zimg = res_2x.outputs[0].preview_or_still;
        auto sampleLuma = [&](uint32_t x, uint32_t y) -> float {
            const size_t o = (static_cast<size_t>(y) * zimg.width + x) * 3U;
            return 0.2126f * zimg.rgb[o] + 0.7152f * zimg.rgb[o + 1U] + 0.0722f * zimg.rgb[o + 2U];
        };
        CHECK(sampleLuma(128U, 96U) > sampleLuma(16U, 16U) + 40.0f);
        CHECK(sampleLuma(20U, 20U) < sampleLuma(128U, 96U) - 40.0f);

        CaptureRequest req_15x = req_2x;
        req_15x.frame_number = 2;
        req_15x.zoom_ratio = 1.5f;
        CaptureResult res_15x;
        CHECK(sess.processCaptureRequest(req_15x, &res_15x).ok());
        CHECK(!res_15x.used_wronski_mfsr);

        CaptureRequest req_night_2x = req_2x;
        req_night_2x.frame_number = 3;
        req_night_2x.android_scene_mode = 5;
        CaptureResult res_night_2x;
        CHECK(sess.processCaptureRequest(req_night_2x, &res_night_2x).ok());
        CHECK(!res_night_2x.used_wronski_mfsr);

        CaptureRequest req_ccm_2x = req_2x;
        req_ccm_2x.frame_number = 4;
        req_ccm_2x.android_color_correction_mode = 0;
        req_ccm_2x.has_custom_color_transform = true;
        req_ccm_2x.custom_color_transform = Matrix3x3{};
        CaptureResult res_ccm_2x;
        CHECK(sess.processCaptureRequest(req_ccm_2x, &res_ccm_2x).ok());
        CHECK(!res_ccm_2x.used_wronski_mfsr);

        std::unique_ptr<DeferredStillTask> zdef;
        CaptureResult zimm;
        req_2x.frame_number = 5;
        CHECK(sess.processCaptureRequestSplit(req_2x, &zimm, &zdef).ok());
        CHECK(zdef != nullptr && zdef->burst_holders.size() >= 3U);
        std::vector<OutputFrame> zframes;
        CHECK(CameraSessionCore::executeDeferredStillTask(*zdef, &zframes).ok());
        CHECK(zframes.size() == 1U && zframes[0].jpeg_bytes.size() > 100U);

        sess.close();
    }

    std::cout << "Portrait Mode & 2x Super-Res Zoom session integration: PASS\n";
}

void testCdafEarlyPeakStopAndFallbackSweep() {
    auto profile = createImx766MindOneProfile();
    const uint16_t inf_code = profile.vcm_gravity.infinity_code_horiz;
    const uint16_t macro_code = profile.vcm_gravity.macro_code_horiz;
    const uint16_t peak_code = static_cast<uint16_t>(inf_code + 96U);
    CHECK(macro_code > peak_code + 200U);

    {
        OpenThreeAEngine ta(profile);
        uint16_t cur_code = inf_code;
        uint16_t max_visited = cur_code;
        bool locked = false;
        uint32_t lock_frame = 0U;
        for (uint32_t f = 1; f <= 40U; ++f) {
            ThreeAInput in;
            in.frame_number = f;
            in.sof_boottime_ns = 1000000000ULL + static_cast<uint64_t>(f) * 33333333ULL;
            in.af_mode = AfMode::Auto;
            in.af_trigger_start = (f == 1U);
            in.vcm_pipeline_lag_frames = 1U;
            in.current_vcm_code = cur_code;
            in.has_pdaf_result = false;
            in.stats.cols = 4;
            in.stats.rows = 4;
            in.stats.linear_rgb.assign(16, {0.18f, 0.18f, 0.18f});
            const float d = static_cast<float>(static_cast<int32_t>(cur_code) -
                                               static_cast<int32_t>(peak_code));
            const float sharp = 0.05f + 0.95f * std::exp(-(d * d) / (2.0f * 42.0f * 42.0f));
            in.stats.sharpness.assign(16, sharp);
            const auto out = ta.process(in);
            cur_code = out.uncompensated_vcm_code;
            max_visited = std::max(max_visited, cur_code);
            if (out.af_state == AfState::FocusedLocked) {
                locked = true;
                lock_frame = f;
                break;
            }
        }
        CHECK(locked);
        CHECK(lock_frame <= 26U);
        CHECK(max_visited < static_cast<uint16_t>(macro_code - 100U));
        CHECK(std::abs(static_cast<int32_t>(cur_code) - static_cast<int32_t>(peak_code)) <= 24);
    }

    {
        OpenThreeAEngine ta(profile);
        uint16_t cur_code = inf_code;
        uint16_t max_visited = cur_code;
        bool locked = false;
        for (uint32_t f = 1; f <= 80U; ++f) {
            ThreeAInput in;
            in.frame_number = f;
            in.sof_boottime_ns = 1000000000ULL + static_cast<uint64_t>(f) * 33333333ULL;
            in.af_mode = AfMode::Auto;
            in.af_trigger_start = (f == 1U);
            in.vcm_pipeline_lag_frames = 0U;
            in.current_vcm_code = cur_code;
            in.has_pdaf_result = false;
            in.stats.cols = 4;
            in.stats.rows = 4;
            in.stats.linear_rgb.assign(16, {0.18f, 0.18f, 0.18f});
            in.stats.sharpness.assign(16, 0.25f);
            const auto out = ta.process(in);
            cur_code = out.uncompensated_vcm_code;
            max_visited = std::max(max_visited, cur_code);
            if (out.af_state == AfState::FocusedLocked ||
                out.af_state == AfState::NotFocusedLocked) {
                locked = true;
                break;
            }
        }
        CHECK(locked);
        CHECK(max_visited >= static_cast<uint16_t>(macro_code - 48U));
    }

    {
        OpenThreeAEngine ta(profile);
        uint16_t cur_code = inf_code;
        uint16_t max_visited = cur_code;
        bool locked = false;
        static constexpr float kNoisyFlat[6] = {0.032f, 0.041f, 0.018f, 0.014f, 0.038f, 0.020f};
        for (uint32_t f = 1; f <= 80U; ++f) {
            ThreeAInput in;
            in.frame_number = f;
            in.sof_boottime_ns = 1000000000ULL + static_cast<uint64_t>(f) * 33333333ULL;
            in.af_mode = AfMode::Auto;
            in.af_trigger_start = (f == 1U);
            in.vcm_pipeline_lag_frames = 0U;
            in.current_vcm_code = cur_code;
            in.has_pdaf_result = false;
            in.stats.cols = 4;
            in.stats.rows = 4;
            in.stats.linear_rgb.assign(16, {0.18f, 0.18f, 0.18f});
            in.stats.sharpness.assign(16, kNoisyFlat[f % 6U]);
            const auto out = ta.process(in);
            cur_code = out.uncompensated_vcm_code;
            max_visited = std::max(max_visited, cur_code);
            if (out.af_state == AfState::FocusedLocked ||
                out.af_state == AfState::NotFocusedLocked) {
                locked = true;
                break;
            }
        }
        CHECK(locked);
        CHECK(max_visited >= static_cast<uint16_t>(macro_code - 48U));
    }

    {
        OpenThreeAEngine ta(profile);
        uint16_t cur_code = inf_code;
        uint16_t max_visited = cur_code;
        bool locked = false;
        const uint16_t fg_peak = static_cast<uint16_t>(macro_code - 48U);
        for (uint32_t f = 1; f <= 80U; ++f) {
            ThreeAInput in;
            in.frame_number = f;
            in.sof_boottime_ns = 1000000000ULL + static_cast<uint64_t>(f) * 33333333ULL;
            in.af_mode = AfMode::Auto;
            in.af_trigger_start = (f == 1U);
            in.vcm_pipeline_lag_frames = 0U;
            in.current_vcm_code = cur_code;
            in.has_pdaf_result = false;
            in.stats.cols = 4;
            in.stats.rows = 4;
            in.stats.linear_rgb.assign(16, {0.18f, 0.18f, 0.18f});
            const float d_bg = static_cast<float>(static_cast<int32_t>(cur_code) -
                                                  static_cast<int32_t>(inf_code));
            const float d_fg = static_cast<float>(static_cast<int32_t>(cur_code) -
                                                  static_cast<int32_t>(fg_peak));
            const float sharp = 0.05f + 0.75f * std::exp(-(d_bg * d_bg) / (2.0f * 35.0f * 35.0f)) +
                                0.92f * std::exp(-(d_fg * d_fg) / (2.0f * 35.0f * 35.0f));
            in.stats.sharpness.assign(16, sharp);
            const auto out = ta.process(in);
            cur_code = out.uncompensated_vcm_code;
            max_visited = std::max(max_visited, cur_code);
            if (out.af_state == AfState::FocusedLocked) {
                locked = true;
                break;
            }
        }
        CHECK(locked);
        CHECK(max_visited >= fg_peak);
        CHECK(std::abs(static_cast<int32_t>(cur_code) - static_cast<int32_t>(fg_peak)) <= 24);
    }

    {
        OpenThreeAEngine ta(profile);
        uint16_t cur_code = inf_code;
        uint16_t max_visited = cur_code;
        bool locked = false;
        const uint16_t true_peak = static_cast<uint16_t>(macro_code - 48U);
        for (uint32_t f = 1; f <= 80U; ++f) {
            ThreeAInput in;
            in.frame_number = f;
            in.sof_boottime_ns = 1000000000ULL + static_cast<uint64_t>(f) * 33333333ULL;
            in.af_mode = AfMode::Auto;
            in.af_trigger_start = (f == 1U);
            in.vcm_pipeline_lag_frames = 0U;
            in.current_vcm_code = cur_code;
            in.has_pdaf_result = false;
            in.stats.cols = 4;
            in.stats.rows = 4;
            in.stats.linear_rgb.assign(16, {0.18f, 0.18f, 0.18f});
            float sharp = 0.10f;
            if (cur_code == inf_code) {
                sharp = 0.10f;
            } else if (cur_code <= inf_code + 52U) {
                sharp = 0.22f;
            } else if (cur_code <= inf_code + 100U) {
                sharp = 0.12f;
            } else if (cur_code <= inf_code + 150U) {
                sharp = 0.14f;
            } else {
                const float d_pk = static_cast<float>(static_cast<int32_t>(cur_code) -
                                                      static_cast<int32_t>(true_peak));
                sharp = 0.14f + 0.78f * std::exp(-(d_pk * d_pk) / (2.0f * 36.0f * 36.0f));
            }
            in.stats.sharpness.assign(16, sharp);
            const auto out = ta.process(in);
            cur_code = out.uncompensated_vcm_code;
            max_visited = std::max(max_visited, cur_code);
            if (out.af_state == AfState::FocusedLocked) {
                locked = true;
                break;
            }
        }
        CHECK(locked);
        CHECK(max_visited >= true_peak);
        CHECK(std::abs(static_cast<int32_t>(cur_code) - static_cast<int32_t>(true_peak)) <= 24);
    }

    std::cout << "CDAF early peak stop & flat-curve fallback sweep: PASS\n";
}

void testDailyUsabilityFlickerAfAndHighSpeed() {
    auto profile = createImx766MindOneProfile();

    {
        gpu::VulkanIspPipeline vk_isp;
        CHECK(vk_isp.initialize().ok());
        RawImage dark_raw;
        dark_raw.width = 128U;
        dark_raw.height = 96U;
        dark_raw.bit_depth = 10U;
        dark_raw.cfa = CfaPattern::Rggb;
        dark_raw.black_level = {64.0f, 64.0f, 64.0f, 64.0f};
        dark_raw.white_level = 1023.0f;
        dark_raw.pixels.assign(128U * 96U, 112U);

        LinearIspConfig cfg_no_ae;
        cfg_no_ae.wb_gains = {1.0f, 1.0f, 1.0f};
        cfg_no_ae.enable_lsc = false;
        cfg_no_ae.enable_video_digital_ae = false;
        cfg_no_ae.video_backlit_k = 0.0f;

        LinearIspConfig cfg_with_ae = cfg_no_ae;
        cfg_with_ae.enable_video_digital_ae = true;

        LinearIspConfig cfg_backlit = cfg_no_ae;
        cfg_backlit.video_backlit_k = 0.25f;

        RollingShutterMesh id_eis{};
        Nv12Image out_no_ae;
        Nv12Image out_with_ae;
        Nv12Image out_backlit;
        CHECK(vk_isp.processVideoFrame(dark_raw, profile, cfg_no_ae, id_eis, 64U, 48U, &out_no_ae)
                  .ok());
        CHECK(
            vk_isp.processVideoFrame(dark_raw, profile, cfg_with_ae, id_eis, 64U, 48U, &out_with_ae)
                .ok());
        CHECK(
            vk_isp.processVideoFrame(dark_raw, profile, cfg_backlit, id_eis, 64U, 48U, &out_backlit)
                .ok());

        auto meanY = [](const Nv12Image& yuv) -> double {
            double s = 0.0;
            for (uint8_t v : yuv.y_plane) {
                s += static_cast<double>(v);
            }
            return yuv.y_plane.empty() ? 0.0 : (s / static_cast<double>(yuv.y_plane.size()));
        };
        const double y_no_ae = meanY(out_no_ae);
        const double y_with_ae = meanY(out_with_ae);
        const double y_backlit = meanY(out_backlit);
        CHECK(y_with_ae > y_no_ae + 10.0);
        CHECK(y_backlit > y_no_ae + 1.0);
        CHECK(y_backlit < y_with_ae);
    }

    {
        OpenThreeAEngine ta(profile);
        ThreeAInput in;
        in.af_mode = AfMode::Off;
        in.antiflicker_hz = 0U;
        in.ae_pipeline_lag_frames = 3U;
        in.line_time_ns = 11348ULL;
        in.current_exposure_ns = 10000000ULL;
        in.current_analog_gain = 1.0f;
        in.stats.cols = 8;
        in.stats.rows = 6;
        in.stats.linear_rgb.assign(48, {0.18f, 0.18f, 0.18f});
        in.stats.sharpness.assign(48, 0.2f);
        auto out0 = ta.process(in);
        CHECK(out0.ae_state == AeState::Converged);

        in.frame_number = 2;
        in.sof_boottime_ns = 1000000000ULL;
        in.current_exposure_ns = out0.target_exposure_ns;
        in.current_analog_gain = out0.target_analog_gain;
        in.stats.linear_rgb.assign(48, {0.165f, 0.165f, 0.165f});
        auto out_deadband = ta.process(in);
        CHECK(out_deadband.target_exposure_ns == out0.target_exposure_ns);
        CHECK(std::fabs(out_deadband.target_analog_gain - out0.target_analog_gain) < 1e-5f);

        in.frame_number = 3;
        in.sof_boottime_ns = 1033333333ULL;
        in.stats.linear_rgb.assign(48, {0.095f, 0.095f, 0.095f});
        auto out1 = ta.process(in);
        const uint64_t step1_exp = out1.target_exposure_ns;
        const float step1_gain = out1.target_analog_gain;
        CHECK(step1_exp != out0.target_exposure_ns ||
              std::fabs(step1_gain - out0.target_analog_gain) > 1e-4f);

        in.frame_number = 4;
        in.sof_boottime_ns = 1066666666ULL;
        auto out2 = ta.process(in);
        CHECK(out2.target_exposure_ns == step1_exp);
        CHECK(std::fabs(out2.target_analog_gain - step1_gain) < 1e-5f);
    }

    {
        auto makeBandingRaw = [&](double mains_hz, bool packed) -> RawImage {
            RawImage r;
            r.width = 128U;
            r.height = 128U;
            r.bit_depth = 10U;
            r.cfa = CfaPattern::Rggb;
            r.black_level = {64.0f, 64.0f, 64.0f, 64.0f};
            r.white_level = 1023.0f;
            r.pixels.resize(128U * 128U);
            constexpr double kReadoutS = 0.032;
            constexpr double kTwoPi = 6.28318530717958647692;
            for (uint32_t y = 0; y < 128U; ++y) {
                const double t = (static_cast<double>(y) / 127.0) * kReadoutS;
                const double mod =
                    (mains_hz > 0.0) ? (1.0 + 0.16 * std::sin(kTwoPi * (2.0 * mains_hz) * t)) : 1.0;
                const uint16_t dn = static_cast<uint16_t>(
                    std::clamp(std::lround(64.0 + 0.30 * mod * (1023.0 - 64.0)), 64L, 1023L));
                for (uint32_t x = 0; x < 128U; ++x) {
                    r.pixels[static_cast<size_t>(y) * 128U + x] = dn;
                }
            }
            if (packed) {
                r.packed_stride_bytes = (r.width / 4U) * 5U;
                r.packed_is_mtk_raw10 = true;
                r.packed_raw10.resize(static_cast<size_t>(r.packed_stride_bytes) * r.height, 0U);
                for (uint32_t y = 0; y < r.height; ++y) {
                    uint8_t* dst =
                        r.packed_raw10.data() + static_cast<size_t>(y) * r.packed_stride_bytes;
                    for (uint32_t x = 0; x < r.width; x += 4U) {
                        const uint64_t p0 = r.pixels[static_cast<size_t>(y) * r.width + x] & 0x3FFU;
                        const uint64_t p1 =
                            r.pixels[static_cast<size_t>(y) * r.width + x + 1U] & 0x3FFU;
                        const uint64_t p2 =
                            r.pixels[static_cast<size_t>(y) * r.width + x + 2U] & 0x3FFU;
                        const uint64_t p3 =
                            r.pixels[static_cast<size_t>(y) * r.width + x + 3U] & 0x3FFU;
                        const uint64_t w = p0 | (p1 << 10U) | (p2 << 20U) | (p3 << 30U);
                        const size_t off = static_cast<size_t>(x / 4U) * 5U;
                        dst[off + 0U] = static_cast<uint8_t>(w & 0xFFU);
                        dst[off + 1U] = static_cast<uint8_t>((w >> 8U) & 0xFFU);
                        dst[off + 2U] = static_cast<uint8_t>((w >> 16U) & 0xFFU);
                        dst[off + 3U] = static_cast<uint8_t>((w >> 24U) & 0xFFU);
                        dst[off + 4U] = static_cast<uint8_t>((w >> 32U) & 0xFFU);
                    }
                }
                r.pixels.clear();
            }
            return r;
        };

        float conf50 = 0.0f;
        float conf60 = 0.0f;
        float conf0 = 0.0f;
        CHECK(OpenThreeAEngine::detectFlickerHzFromRaw(makeBandingRaw(50.0, false), 32000000ULL,
                                                       4000000ULL, &conf50) == 50U);
        CHECK(conf50 >= 0.5f);
        CHECK(OpenThreeAEngine::detectFlickerHzFromRaw(makeBandingRaw(60.0, true), 32000000ULL,
                                                       4000000ULL, &conf60) == 60U);
        CHECK(conf60 >= 0.5f);
        CHECK(OpenThreeAEngine::detectFlickerHzFromRaw(makeBandingRaw(0.0, false), 32000000ULL,
                                                       4000000ULL, &conf0) == 0U);

        OpenThreeAEngine af_ta(profile);
        ThreeAInput fin;
        fin.af_mode = AfMode::Off;
        fin.antiflicker_auto = true;
        fin.antiflicker_hz = 50U;
        fin.current_exposure_ns = 10000000ULL;
        fin.current_analog_gain = 1.0f;
        fin.stats.cols = 4;
        fin.stats.rows = 4;
        fin.stats.linear_rgb.assign(16, {0.18f, 0.18f, 0.18f});
        fin.stats.sharpness.assign(16, 0.2f);
        for (uint32_t f = 1; f <= 3; ++f) {
            fin.frame_number = f;
            fin.detected_flicker_hz = 60U;
            CHECK(af_ta.process(fin).active_antiflicker_hz == 50U);
        }
        fin.frame_number = 4;
        fin.detected_flicker_hz = 60U;
        CHECK(af_ta.process(fin).active_antiflicker_hz == 60U);
    }

    {
        PdafRoiSamples pd;
        pd.width = 256U;
        pd.height = 32U;
        pd.dcc_coeff = 29.0f;
        pd.left.resize(static_cast<size_t>(pd.width) * pd.height);
        pd.right.resize(static_cast<size_t>(pd.width) * pd.height);
        constexpr float kTruePhase = 2.75f;
        auto tex = [](float x, float y) -> float {
            return 0.25f + 0.18f * std::sin(x * 0.23f + y * 0.05f) +
                   0.12f * std::cos(x * 0.51f - y * 0.07f);
        };
        for (uint32_t y = 0; y < pd.height; ++y) {
            for (uint32_t x = 0; x < pd.width; ++x) {
                const float ramp = 0.20f * (static_cast<float>(x) / static_cast<float>(pd.width));
                const size_t i = static_cast<size_t>(y) * pd.width + x;
                pd.left[i] = 0.15f + ramp + tex(static_cast<float>(x), static_cast<float>(y));
                pd.right[i] =
                    0.04f + 1.35f * tex(static_cast<float>(x) - kTruePhase, static_cast<float>(y)) -
                    0.12f * ramp;
            }
        }
        const PdafResult pr = OpenThreeAEngine::solvePdafPhase(pd, 12);
        CHECK(pr.valid);
        CHECK(pr.confidence >= 0.45f);
        CHECK(std::fabs(pr.phase_shift_px - kTruePhase) < 0.25f);

        PdafRoiSamples flat = pd;
        flat.left.assign(flat.left.size(), 0.25f);
        flat.right.assign(flat.right.size(), 0.30f);
        const PdafResult pr_flat = OpenThreeAEngine::solvePdafPhase(flat, 12);
        CHECK(!pr_flat.valid || pr_flat.confidence < 0.15f);
    }

    {
        OpenThreeAEngine ta(profile);
        uint16_t cur_code = profile.vcm_gravity.infinity_code_horiz;
        const uint16_t peak_code = 420U;
        bool locked = false;
        for (uint32_t f = 1; f <= 80U; ++f) {
            ThreeAInput in;
            in.frame_number = f;
            in.sof_boottime_ns = 1000000000ULL + static_cast<uint64_t>(f) * 33333333ULL;
            in.af_mode = AfMode::ContinuousPicture;
            in.current_vcm_code = cur_code;
            in.has_pdaf_result = true;
            in.pdaf_result.valid = true;
            in.pdaf_result.confidence = 0.85f;
            const float err = static_cast<float>(static_cast<int32_t>(peak_code) -
                                                 static_cast<int32_t>(cur_code));
            in.pdaf_result.phase_shift_px = -err / 18.0f;
            in.pdaf_result.delta_vcm_code = -err;
            in.stats.cols = 8;
            in.stats.rows = 6;
            in.stats.linear_rgb.assign(48, {0.18f, 0.18f, 0.18f});
            const float d = static_cast<float>(static_cast<int32_t>(cur_code) -
                                               static_cast<int32_t>(peak_code));
            in.stats.sharpness.assign(48, 0.05f + 0.95f * std::exp(-(d * d) / (2.0f * 36.0f * 36.0f)));
            const auto out = ta.process(in);
            CHECK(out.ois_mode != OisRequestMode::Center);
            cur_code = out.uncompensated_vcm_code;
            if (out.af_state == AfState::PassiveFocused) {
                locked = true;
                break;
            }
        }
        CHECK(locked);
        CHECK(std::abs(static_cast<int32_t>(cur_code) - static_cast<int32_t>(peak_code)) <= 6);
        const uint16_t locked_code = cur_code;
        for (uint32_t f = 81; f <= 105U; ++f) {
            ThreeAInput in;
            in.frame_number = f;
            in.sof_boottime_ns = 1000000000ULL + static_cast<uint64_t>(f) * 33333333ULL;
            in.af_mode = AfMode::ContinuousPicture;
            in.current_vcm_code = cur_code;
            in.has_pdaf_result = true;
            in.pdaf_result.valid = true;
            in.pdaf_result.confidence = 0.90f;
            in.pdaf_result.phase_shift_px = -4.5f;
            in.pdaf_result.delta_vcm_code = -81.0f;
            in.stats.cols = 8;
            in.stats.rows = 6;
            in.stats.linear_rgb.assign(48, {0.18f, 0.18f, 0.18f});
            const float d = static_cast<float>(static_cast<int32_t>(cur_code) -
                                               static_cast<int32_t>(peak_code));
            in.stats.sharpness.assign(48, 0.05f + 0.95f * std::exp(-(d * d) / (2.0f * 36.0f * 36.0f)));
            const auto out = ta.process(in);
            CHECK(out.af_state == AfState::PassiveFocused);
            CHECK(out.uncompensated_vcm_code == locked_code);
        }
    }

    {
        OpenThreeAEngine sym_ta(profile);
        uint16_t cur_code = profile.vcm_gravity.infinity_code_horiz;
        const uint16_t peak_below = 388U;
        bool locked = false;
        for (uint32_t f = 1; f <= 60U; ++f) {
            ThreeAInput in;
            in.frame_number = f;
            in.sof_boottime_ns = 1000000000ULL + static_cast<uint64_t>(f) * 33333333ULL;
            in.af_mode = AfMode::Auto;
            in.af_trigger_start = (f == 1U);
            in.vcm_pipeline_lag_frames = 0U;
            in.current_vcm_code = cur_code;
            in.stats.cols = 8;
            in.stats.rows = 6;
            in.stats.linear_rgb.assign(48, {0.18f, 0.18f, 0.18f});
            const float d = static_cast<float>(static_cast<int32_t>(cur_code) -
                                               static_cast<int32_t>(peak_below));
            in.stats.sharpness.assign(48, 0.05f + 0.95f * std::exp(-(d * d) / (2.0f * 32.0f * 32.0f)));
            const auto out = sym_ta.process(in);
            cur_code = out.uncompensated_vcm_code;
            if (out.af_state == AfState::FocusedLocked) {
                locked = true;
                break;
            }
        }
        CHECK(locked);
        CHECK(std::abs(static_cast<int32_t>(cur_code) - static_cast<int32_t>(peak_below)) <= 4);

        uint16_t min_visited = cur_code;
        uint32_t tap_frames = 0U;
        const uint16_t nearby_peak = 402U;
        locked = false;
        for (uint32_t f = 61; f <= 80U; ++f) {
            ThreeAInput in;
            in.frame_number = f;
            in.sof_boottime_ns = 1000000000ULL + static_cast<uint64_t>(f) * 33333333ULL;
            in.af_mode = AfMode::Auto;
            in.af_trigger_start = (f == 61U);
            in.vcm_pipeline_lag_frames = 0U;
            in.current_vcm_code = cur_code;
            in.stats.cols = 8;
            in.stats.rows = 6;
            in.stats.linear_rgb.assign(48, {0.18f, 0.18f, 0.18f});
            const float d = static_cast<float>(static_cast<int32_t>(cur_code) -
                                               static_cast<int32_t>(nearby_peak));
            in.stats.sharpness.assign(48, 0.05f + 0.95f * std::exp(-(d * d) / (2.0f * 32.0f * 32.0f)));
            const auto out = sym_ta.process(in);
            cur_code = out.uncompensated_vcm_code;
            min_visited = std::min(min_visited, cur_code);
            ++tap_frames;
            if (out.af_state == AfState::FocusedLocked) {
                locked = true;
                break;
            }
        }
        CHECK(locked);
        CHECK(tap_frames <= 10U);
        CHECK(min_visited > 350U);
        CHECK(std::abs(static_cast<int32_t>(cur_code) - static_cast<int32_t>(nearby_peak)) <= 4);

        OpenThreeAEngine roi_ta(profile);
        cur_code = profile.vcm_gravity.infinity_code_horiz;
        locked = false;
        for (uint32_t f = 1; f <= 60U; ++f) {
            ThreeAInput in;
            in.frame_number = f;
            in.sof_boottime_ns = 1000000000ULL + static_cast<uint64_t>(f) * 33333333ULL;
            in.af_mode = AfMode::Auto;
            in.af_trigger_start = (f == 1U);
            in.vcm_pipeline_lag_frames = 0U;
            in.current_vcm_code = cur_code;
            in.has_af_roi = true;
            in.af_roi_norm = {0.75f, 0.75f, 0.95f, 0.95f};
            in.stats.cols = 8;
            in.stats.rows = 8;
            in.stats.linear_rgb.assign(64, {0.18f, 0.18f, 0.18f});
            const float d_bg = static_cast<float>(static_cast<int32_t>(cur_code) - 320);
            const float d_tap = static_cast<float>(static_cast<int32_t>(cur_code) - 520);
            const float s_bg = 0.05f + 0.95f * std::exp(-(d_bg * d_bg) / (2.0f * 28.0f * 28.0f));
            const float s_tap = 0.05f + 0.95f * std::exp(-(d_tap * d_tap) / (2.0f * 28.0f * 28.0f));
            in.stats.sharpness.assign(64, s_bg);
            for (uint32_t r = 6; r < 8; ++r) {
                for (uint32_t c = 6; c < 8; ++c) {
                    in.stats.sharpness[r * 8U + c] = s_tap;
                }
            }
            const auto out = roi_ta.process(in);
            cur_code = out.uncompensated_vcm_code;
            if (out.af_state == AfState::FocusedLocked) {
                locked = true;
                break;
            }
        }
        CHECK(locked);
        CHECK(std::abs(static_cast<int32_t>(cur_code) - 520) <= 8);

        OpenThreeAEngine gate_ta(profile);
        cur_code = profile.vcm_gravity.infinity_code_horiz;
        locked = false;
        for (uint32_t f = 1; f <= 60U; ++f) {
            ThreeAInput in;
            in.frame_number = f;
            in.sof_boottime_ns = 1000000000ULL + static_cast<uint64_t>(f) * 33333333ULL;
            in.af_mode = AfMode::ContinuousPicture;
            in.vcm_pipeline_lag_frames = 0U;
            in.current_vcm_code = cur_code;
            in.current_exposure_ns = 10000000ULL;
            in.current_analog_gain = 1.0f;
            in.stats.cols = 4;
            in.stats.rows = 4;
            in.stats.linear_rgb.assign(16, {0.18f, 0.18f, 0.18f});
            const float d = static_cast<float>(static_cast<int32_t>(cur_code) - 400);
            in.stats.sharpness.assign(16, 0.05f + 0.95f * std::exp(-(d * d) / (2.0f * 32.0f * 32.0f)));
            const auto out = gate_ta.process(in);
            cur_code = out.uncompensated_vcm_code;
            if (out.af_state == AfState::PassiveFocused) {
                locked = true;
                break;
            }
        }
        CHECK(locked);
        for (uint32_t f = 61; f <= 66U; ++f) {
            ThreeAInput in;
            in.frame_number = f;
            in.sof_boottime_ns = 1000000000ULL + static_cast<uint64_t>(f) * 33333333ULL;
            in.af_mode = AfMode::ContinuousPicture;
            in.vcm_pipeline_lag_frames = 0U;
            in.current_vcm_code = cur_code;
            in.current_exposure_ns = 10000000ULL;
            in.current_analog_gain = 1.0f;
            in.stats.cols = 4;
            in.stats.rows = 4;
            in.stats.linear_rgb.assign(16, {0.06f, 0.06f, 0.06f});
            in.stats.sharpness.assign(16, 0.25f);
            const auto out = gate_ta.process(in);
            CHECK(out.ae_state == AeState::Searching);
            CHECK(out.af_state == AfState::PassiveFocused);
        }
    }

    {
        LogicalCameraInfo rear{"0", profile.sensor_id, false, 90, true};
        const auto meta = StaticMetadataBuilder::build(profile, rear);
        std::string reason;
        CHECK(StaticMetadataBuilder::validate(meta, &reason));
        bool has_30_60 = false;
        bool has_60_60 = false;
        for (const auto& r : meta.available_ae_fps_ranges) {
            if (r[0] == 30 && r[1] == 60) {
                has_30_60 = true;
            }
            if (r[0] == 60 && r[1] == 60) {
                has_60_60 = true;
            }
        }
        CHECK(has_30_60 && has_60_60);
        bool has_1080p60_priv = false;
        bool has_1080p60_yuv = false;
        bool has_720p60_priv = false;
        bool has_720p60_yuv = false;
        for (const auto& s : meta.default_streams) {
            if (s.width == 1920U && s.height == 1080U && s.min_frame_duration_ns <= 16666667ULL) {
                if (s.format == StreamFormat::ImplementationDefined) {
                    has_1080p60_priv = true;
                }
                if (s.format == StreamFormat::Ycbcr420888) {
                    has_1080p60_yuv = true;
                }
            }
            if (s.width == 1280U && s.height == 720U && s.min_frame_duration_ns <= 16666667ULL) {
                if (s.format == StreamFormat::ImplementationDefined) {
                    has_720p60_priv = true;
                }
                if (s.format == StreamFormat::Ycbcr420888) {
                    has_720p60_yuv = true;
                }
            }
        }
        CHECK(has_1080p60_priv && has_1080p60_yuv && has_720p60_priv && has_720p60_yuv);
        for (uint8_t cap : meta.available_capabilities) {
            CHECK(cap != 9U);
        }
    }

#if !defined(MINDONE_ENABLE_MNN) && defined(MINDONE_TEST_MNN_BRIDGE_PATH)
    {
        class SeqResetC5Transport : public IV4l2Transport {
          public:
            Status openDevices(const V4l2DevicePaths&) override { return Status::Ok(); }
            Status negotiateFormat(const SensorMode& mode, V4l2NegotiatedFormat* out_fmt) override {
                *out_fmt = V4l2CaptureBackend::computeFormatForMode(mode);
                return Status::Ok();
            }
            Status setStreaming(bool) override { return Status::Ok(); }
            Status pullFrame(const SensorProfile& prof, const SensorMode& mode, uint64_t,
                             CapturedFrame* out_frame) override {
                const uint64_t s = next_seq_++;
                out_frame->sequence = s;
                out_frame->sof_boottime_ns = 2000000000ULL + s * 33333333ULL;
                out_frame->mode_id = mode.id;
                out_frame->vcm_code = 260U;
                out_frame->exposure_ns = 10000000ULL;
                out_frame->analog_gain = 1.0f;
                out_frame->raw.width = 64U;
                out_frame->raw.height = 48U;
                out_frame->raw.bit_depth = 10U;
                out_frame->raw.cfa = prof.cfa;
                out_frame->raw.black_level = prof.black_level;
                out_frame->raw.white_level = prof.white_level;
                out_frame->raw.pixels.assign(64U * 48U, 360U);
                return Status::Ok();
            }
            void closeDevices() override {}
            uint64_t next_seq_ = 100ULL;
        };

        std::error_code ec;
        const std::filesystem::path work =
            std::filesystem::temp_directory_path(ec) /
            ("mindone_c5_seq_reset_" + std::to_string(static_cast<long>(::getpid())));
        std::filesystem::remove_all(work, ec);
        std::filesystem::create_directories(work, ec);
        {
            std::ofstream f(work / "c5_awb_fp16.mnn", std::ios::binary);
            CHECK(f.good());
            f.write("C5WB", 4);
        }
        ::setenv("MINDONE_MNN_BRIDGE_PATH", MINDONE_TEST_MNN_BRIDGE_PATH, 1);

        auto makeC5Ai = [&]() {
            auto ai = std::make_shared<AiPhotoEngine>();
            AiPhotoConfig cfg;
            cfg.model_dir = work.string();
            cfg.enable_pmrid = false;
            cfg.enable_ia3dlut = false;
            cfg.enable_c5_awb = true;
            cfg.enable_sci_night = false;
            cfg.enable_selfie_mask = false;
            CHECK(ai->initialize(cfg).ok());
            CHECK(ai->stats().c5_awb_loaded);
            return ai;
        };

        auto tr = std::make_shared<SeqResetC5Transport>();
        auto bk = std::make_shared<V4l2CaptureBackend>(V4l2DevicePaths{}, tr);
        LogicalCameraInfo rear{"0", profile.sensor_id, false, 90, true};
        CameraSessionCore sess(profile, rear, bk, nullptr);
        auto ai1 = makeC5Ai();
        sess.setAiEngine(ai1);
        CHECK(sess.open().ok());
        CHECK(sess.configureStreams(
                      {{1, 64, 48, StreamFormat::Ycbcr420888, StreamUseCase::Preview, false, false}})
                  .ok());

        CaptureRequest req;
        req.frame_number = 1;
        req.output_stream_ids = {1};
        CaptureResult res;
        CHECK(sess.processCaptureRequest(req, &res).ok());
        for (int i = 0; i < 100 && ai1->stats().last_c5_ms <= 0.0; ++i) {
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
        CHECK(ai1->stats().last_c5_ms > 0.0);

        CHECK(sess.flush().ok());
        auto ai2 = makeC5Ai();
        sess.setAiEngine(ai2);
        tr->next_seq_ = 1ULL;
        req.frame_number = 2;
        CHECK(sess.processCaptureRequest(req, &res).ok());
        for (int i = 0; i < 100 && ai2->stats().last_c5_ms <= 0.0; ++i) {
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
        CHECK(ai2->stats().last_c5_ms > 0.0);

        tr->next_seq_ = 50ULL;
        req.frame_number = 3;
        CHECK(sess.processCaptureRequest(req, &res).ok());
        for (int i = 0; i < 50; ++i) {
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
        }
        auto ai3 = makeC5Ai();
        sess.setAiEngine(ai3);
        tr->next_seq_ = 2ULL;
        req.frame_number = 4;
        CHECK(sess.processCaptureRequest(req, &res).ok());
        for (int i = 0; i < 100 && ai3->stats().last_c5_ms <= 0.0; ++i) {
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
        CHECK(ai3->stats().last_c5_ms > 0.0);

        sess.close();
        ai1->shutdown();
        ai2->shutdown();
        ai3->shutdown();
        ::unsetenv("MINDONE_MNN_BRIDGE_PATH");
        std::filesystem::remove_all(work, ec);
    }
#endif

    std::cout << "Daily usability F1/F2/F4/AF1/AF2/AF3/V1 regressions: PASS\n";
}

void testDailyDriverCameraAuditFixes() {
    RawImage qb;
    qb.width = 16U;
    qb.height = 16U;
    qb.sensor_full_width = 16U;
    qb.sensor_full_height = 16U;
    qb.bit_depth = 10U;
    qb.cfa = CfaPattern::Rggb;
    qb.is_quad_bayer = true;
    qb.black_level = {64.0f, 64.0f, 64.0f, 64.0f};
    qb.white_level = 1023.0f;
    qb.pixels.resize(16U * 16U);
    constexpr uint16_t kColor[4] = {800U, 500U, 480U, 260U};
    for (uint32_t y = 0; y < 16U; ++y) {
        for (uint32_t x = 0; x < 16U; ++x) {
            const uint32_t spx = (x >> 1U) & 1U;
            const uint32_t spy = (y >> 1U) & 1U;
            qb.pixels[y * 16U + x] = kColor[spy * 2U + spx];
        }
    }
    CHECK(remosaicQuadBayerRaw16(&qb).ok());
    CHECK(!qb.is_quad_bayer);
    for (uint32_t y = 0; y < 16U; ++y) {
        for (uint32_t x = 0; x < 16U; ++x) {
            const uint32_t expected = kColor[(y & 1U) * 2U + (x & 1U)];
            CHECK(qb.pixels[y * 16U + x] == expected);
        }
    }

    auto profile = createImx766MindOneProfile();
    OpenThreeAEngine threea(profile);
    ThreeAInput in;
    in.af_mode = AfMode::ContinuousPicture;
    in.ae_mode = 1;
    in.current_vcm_code = 400;
    in.has_pdaf_result = true;
    in.pdaf_result.valid = true;
    in.pdaf_result.confidence = 0.9f;
    in.pdaf_result.phase_shift_px = 0.0f;
    in.pdaf_result.delta_vcm_code = 0.0f;
    in.stats.cols = 8U;
    in.stats.rows = 6U;
    in.stats.linear_rgb.assign(48U, Vec3f{0.18f, 0.18f, 0.18f});
    in.stats.sharpness.assign(48U, 120.0f);
    in.accel_mps2 = {0.0f, 9.81f, 0.0f};
    in.sof_boottime_ns = 100000000ULL;
    ThreeAOutput out;
    for (uint64_t i = 0; i < 12; ++i) {
        in.frame_number = i + 1;
        in.sof_boottime_ns += 33000000ULL;
        in.accel_mps2 = {(i & 1) ? 0.08f : -0.08f, 9.81f, (i & 1) ? -0.07f : 0.07f};
        out = threea.process(in);
        in.current_vcm_code = out.target_vcm_code;
        in.current_exposure_ns = out.target_exposure_ns;
        in.current_analog_gain = out.target_analog_gain;
    }
    const uint16_t settled_vcm = out.target_vcm_code;
    for (uint64_t i = 12; i < 22; ++i) {
        in.frame_number = i + 1;
        in.sof_boottime_ns += 33000000ULL;
        in.accel_mps2 = {(i & 1) ? 0.12f : -0.12f, 9.81f, (i & 1) ? -0.11f : 0.11f};
        out = threea.process(in);
        CHECK(std::abs(static_cast<int>(out.target_vcm_code) - static_cast<int>(settled_vcm)) <= 2);
        in.current_vcm_code = out.target_vcm_code;
    }

    in.ae_mode = 3;
    in.ae_precapture_start = true;
    in.frame_number = 23;
    in.sof_boottime_ns += 33000000ULL;
    ThreeAOutput pre1 = threea.process(in);
    CHECK(pre1.ae_state == AeState::Precapture);
    in.ae_precapture_start = false;
    in.frame_number = 24;
    in.sof_boottime_ns += 33000000ULL;
    ThreeAOutput pre2 = threea.process(in);
    CHECK(pre2.ae_state == AeState::Converged || pre2.ae_state == AeState::FlashRequired);

    std::cout << "Daily driver camera audit fixes (H1/H3/H4): PASS\n";
}

void testVideoEisSessionParamsAndOversampledModeSelect() {
    bool has_fps_key = false;
    bool has_stabilization_key = false;
    for (SessionParamKey key : OpenCameraProviderService::availableSessionParamKeys()) {
        if (key == SessionParamKey::AeTargetFpsRange) {
            has_fps_key = true;
        }
        if (key == SessionParamKey::VideoStabilizationMode) {
            has_stabilization_key = true;
        }
    }
    CHECK(has_fps_key);
    CHECK(has_stabilization_key);

    auto profile = createImx766MindOneProfile();
    auto transport = std::make_shared<FakeV4l2Transport>();
    auto backend = std::make_shared<V4l2CaptureBackend>(V4l2DevicePaths{}, transport);
    LogicalCameraInfo rear{"0", profile.sensor_id, false, 90, true};
    CameraSessionCore session(profile, rear, backend, nullptr, nullptr, 4);
    CHECK(session.open().ok());

    std::vector<StreamConfig> eis_1080p30 = {
        {1, 1440, 1080, StreamFormat::ImplementationDefined, StreamUseCase::Preview, false, false,
         30, true},
        {2, 1920, 1080, StreamFormat::Ycbcr420888, StreamUseCase::VideoRecord, false, false, 30,
         true},
    };
    CHECK(session.configureStreams(eis_1080p30).ok());
    CHECK(session.activeMode().id == 1U);
    CHECK(session.activeMode().width == 4096U && session.activeMode().height == 2304U);
    CHECK(session.activeMode().max_fps <= 30.0f);
    CHECK(transport->last_mode_id == 1U);

    std::vector<StreamConfig> eis_1080p60 = eis_1080p30;
    eis_1080p60[0].target_max_fps = 60;
    eis_1080p60[1].target_max_fps = 60;
    CHECK(session.configureStreams(eis_1080p60).ok());
    CHECK(session.activeMode().id == 2U);
    CHECK(session.activeMode().width == 2048U && session.activeMode().height == 1152U);
    CHECK(session.activeMode().max_fps > 30.0f);
    CHECK(transport->last_mode_id == 2U);

    std::vector<StreamConfig> aperture_1080p30 = eis_1080p30;
    aperture_1080p30[0].video_stabilization = false;
    aperture_1080p30[1].video_stabilization = false;
    CHECK(session.configureStreams(aperture_1080p30).ok());
    CHECK(session.activeMode().id == 1U);
    CHECK(session.activeMode().width == 4096U && session.activeMode().height == 2304U);

    std::vector<StreamConfig> unspecified_1080p = aperture_1080p30;
    unspecified_1080p[0].target_max_fps = 0;
    unspecified_1080p[1].target_max_fps = 0;
    CHECK(session.configureStreams(unspecified_1080p).ok());
    CHECK(session.activeMode().id == 2U);
    CHECK(session.activeMode().width == 2048U && session.activeMode().height == 1152U);

    session.flush();
    session.close();

    std::cout << "Video EIS session params and oversampled 1080p30 mode select: PASS\n";
}

}

int main() {
    testSensorRegistryAndMetadata();
    testThreeAPdafGravityAeAwb();
    testV4l2BackendAndSessionLifecycle();
    testLegacyTransportAndOisRing();
    testEepromAndWarmAwbAndSensorDriver();
    testRound2ThreeAAndSessionRegressions();
    testAfRegionAndAeCompensation();
    testWaveD1VideoRangeExifAndThreeACaps();
    testWaveG3ThreeAStabilityPdafRoiAndFpsInvariantEis();
    testNightModeEndToEndBurstAndExposureRestore();
    testDelayedAeStabilityAndPdafDivergenceFallback();
    testVideoAntiflickerAndGyroShutterStability();
    testFlashModesNightPreviewCapEepromDccAndAdaptiveVideoCaf();
    testPortraitModeAndSuperResZoomSessionIntegration();
    testCdafEarlyPeakStopAndFallbackSweep();
    testDailyUsabilityFlickerAfAndHighSpeed();
    testDailyDriverCameraAuditFixes();
    testVideoEisSessionParamsAndOversampledModeSelect();
    std::cout << "test_hal_and_3a: ALL PASSED\n";
    return 0;
}
