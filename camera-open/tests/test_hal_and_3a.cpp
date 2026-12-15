/*
 * SPDX-FileCopyrightText: 2026 The LineageOS Project
 * SPDX-License-Identifier: Apache-2.0
 */

#include "mindone/cam/Imx766Profile.h"
#include "mindone/cam/ThreeAEngine.h"
#include "mindone/cam/hal/CameraSessionCore.h"
#include "mindone/cam/hal/StaticMetadataBuilder.h"
#include "mindone/cam/hal/V4l2CaptureBackend.h"

#include <cmath>
#include <cstdlib>
#include <iostream>
#include <memory>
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
    CHECK(c0.supports_ultra_high_res && c0.supports_ultra_hdr);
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

    std::vector<StreamConfig> streams = {
        {1, 1440, 1080, StreamFormat::ImplementationDefined, StreamUseCase::Preview, false, false},
        {2, 1920, 1080, StreamFormat::Ycbcr420888, StreamUseCase::VideoRecord, false, true},
        {3, 4096, 3072, StreamFormat::Raw16, StreamUseCase::StillCapture, false, false},
    };
    CHECK(session.configureStreams(streams).ok());
    CHECK(session.state() == SessionState::Configured);
    CHECK(transport->last_mode_id == 2);
    CHECK(video_bridge->width == 1920 && video_bridge->height == 1080 && video_bridge->is_hlg10);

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
    CHECK(session.zslBufferedFrames() == 4);
    CHECK(video_bridge->submittedCount() == 6);

    CHECK(session.flush().ok());
    CHECK(session.state() == SessionState::Configured);

    std::vector<StreamConfig> max_res = {
        {10, 8192, 6144, StreamFormat::Blob, StreamUseCase::StillCapture, true, false},
    };
    CHECK(session.configureStreams(max_res).ok());
    CHECK(transport->last_mode_id == 4);
    CHECK(backend->negotiatedFormat().uses_cam_a_bypass);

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

}

int main() {
    testSensorRegistryAndMetadata();
    testThreeAPdafGravityAeAwb();
    testV4l2BackendAndSessionLifecycle();
    std::cout << "test_hal_and_3a: ALL PASSED\n";
    return 0;
}
