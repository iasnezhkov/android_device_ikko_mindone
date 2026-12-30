/*
 * SPDX-FileCopyrightText: 2026 The LineageOS Project
 * SPDX-License-Identifier: Apache-2.0
 */

#include "mindone/cam/BurstAlignMerge.h"
#include "mindone/cam/Imx766Eeprom.h"
#include "mindone/cam/Imx766Profile.h"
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
#include <filesystem>
#include <fstream>
#include <iostream>
#include <memory>
#include <thread>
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
    CHECK(c0.hardware_level == 3);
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
    CHECK(out_rear_down.ois_mode == OisRequestMode::Center);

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
    CHECK(transport->last_mode_id == 2);

    session.setPreferNv12Preview(true);
    {
        std::shared_ptr<CameraSessionCore> nv12_sess =
            std::make_shared<CameraSessionCore>(profile, rear, backend, nullptr, nullptr, 4);
        nv12_sess->setPreferNv12Preview(true);
        session.flush();
        session.close();
        CHECK(nv12_sess->open().ok());
        CHECK(nv12_sess->configureStreams(streams_1080p30).ok());
        CHECK(transport->last_mode_id == 2);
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
    CHECK(sout.target_exposure_ns > 50000000ULL && sout.target_exposure_ns <= 100000000ULL);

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
    std::cout << "test_hal_and_3a: ALL PASSED\n";
    return 0;
}
