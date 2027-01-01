/*
 * SPDX-FileCopyrightText: 2026 The LineageOS Project
 * SPDX-License-Identifier: Apache-2.0
 */

#pragma once

#include "mindone/cam/IspPipeline.h"
#include "mindone/cam/JpegEncoder.h"
#include "mindone/cam/SensorProfile.h"
#include "mindone/cam/ThreeAEngine.h"
#include "mindone/cam/Types.h"
#include "mindone/cam/VideoEisPipeline.h"
#include "mindone/cam/YuvEncoder.h"

#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace mindone::cam::hal {

enum class StreamFormat : uint32_t {
    ImplementationDefined = 0x22,
    Ycbcr420888 = 0x23,
    Raw16 = 0x20,
    Blob = 0x21,
    JpegR = 0x1005,
};

enum class StreamUseCase : uint32_t {
    Default = 0,
    Preview = 1,
    StillCapture = 2,
    VideoRecord = 3,
    PreviewVideoStill = 4,
    VideoCall = 5,
};

struct StreamConfig {
    int32_t stream_id = -1;
    uint32_t width = 0;
    uint32_t height = 0;
    StreamFormat format = StreamFormat::Ycbcr420888;
    StreamUseCase use_case = StreamUseCase::Default;
    bool max_resolution = false;
    bool dynamic_range_hlg10 = false;
    uint32_t target_max_fps = 0;
    bool video_stabilization = false;
};

struct CapturedFrame {
    uint64_t sequence = 0;
    uint64_t sof_boottime_ns = 0;
    uint32_t mode_id = 0;
    uint16_t vcm_code = 240;
    uint64_t exposure_ns = 10000000ULL;
    float analog_gain = 1.0f;
    RawImage raw;
    PdafRoiSamples pdaf;
    Vec3f accel_mps2 = {0.0f, 9.81f, 0.0f};
    Vec3f gyro_rps = {0.0f, 0.0f, 0.0f};
};

struct CaptureRequest {
    uint32_t frame_number = 0;
    bool is_still_capture = false;
    bool request_max_resolution = false;
    bool af_trigger = false;
    bool af_trigger_cancel = false;
    bool has_af_roi = false;
    std::array<float, 4> af_roi_norm = {0.30f, 0.30f, 0.70f, 0.70f};
    std::array<int32_t, 5> android_af_region = {0, 0, 0, 0, 0};
    bool has_ae_roi = false;
    std::array<float, 4> ae_roi_norm = {0.25f, 0.25f, 0.75f, 0.75f};
    std::array<int32_t, 5> android_ae_region = {0, 0, 0, 0, 0};
    bool ae_lock = false;
    bool ae_precapture_start = false;
    bool ae_precapture_cancel = false;
    uint8_t android_ae_precapture_trigger = 0;
    int32_t ae_exposure_compensation = 0;
    bool awb_lock = false;
    AfMode af_mode = AfMode::ContinuousPicture;
    bool has_manual_focus_distance = false;
    float manual_focus_distance = 0.0f;
    uint8_t android_capture_intent = 1;
    int8_t android_tonemap_mode = -1;
    std::vector<float> tonemap_curve_r;
    std::vector<float> tonemap_curve_g;
    std::vector<float> tonemap_curve_b;
    int8_t android_color_correction_mode = -1;
    bool has_custom_color_transform = false;
    Matrix3x3 custom_color_transform;
    bool has_custom_color_gains = false;
    std::array<float, 4> custom_color_gains = {1.0f, 1.0f, 1.0f, 1.0f};
    bool has_scaler_crop_region = false;
    std::array<int32_t, 4> scaler_crop_region = {0, 0, 0, 0};
    bool has_zoom_ratio = false;
    bool enable_hdr_plus = false;
    uint32_t hdr_burst_frames = 4;
    bool enable_video_eis = false;
    int8_t android_video_stabilization_mode = -1;
    int8_t android_ois_mode = -1;
    uint8_t android_flash_mode = 0;
    int8_t android_control_mode = -1;
    int8_t android_ae_mode = -1;
    int8_t android_awb_mode = -1;
    int8_t android_noise_reduction_mode = -1;
    int8_t android_edge_mode = -1;
    uint8_t android_scene_mode = 0;
    bool ae_off = false;
    uint64_t manual_exposure_ns = 0;
    uint64_t manual_frame_duration_ns = 0;
    float manual_analog_gain = 0.0f;
    uint32_t antiflicker_hz = 50;
    int8_t android_antibanding_mode = -1;
    uint32_t target_fps_min = 0;
    uint32_t target_fps_max = 0;
    int32_t jpeg_orientation = 0;
    uint8_t jpeg_quality = 92;
    bool request_lsc_map = false;
    float zoom_ratio = 1.0f;
    std::vector<int32_t> output_stream_ids;
    struct DirectNv12OutputTarget {
        uint64_t key = 0ULL;
        int dmabuf_fd = -1;
        uint64_t buf_size = 0ULL;
        uint32_t y_offset = 0U;
        uint32_t y_stride = 0U;
        uint32_t uv_offset = 0U;
        uint32_t uv_stride = 0U;
    };
    std::function<bool(int32_t stream_id, uint32_t width, uint32_t height,
                       DirectNv12OutputTarget* out_target, bool* out_fence_failed)>
        acquire_direct_nv12_target;
    std::function<void(int32_t stream_id)> mark_direct_nv12_written;
    std::function<bool(int32_t stream_id, const uint8_t* src_y, const uint8_t* src_uv,
                       uint32_t src_pitch, uint32_t width, uint32_t height)>
        direct_yuv_sink;
};

struct OutputFrame {
    int32_t stream_id = -1;
    StreamFormat format = StreamFormat::Ycbcr420888;
    uint32_t width = 0;
    uint32_t height = 0;
    uint64_t timestamp_ns = 0;
    bool written_direct = false;
    RgbImageU8 preview_or_still;
    Nv12Image nv12;
    std::vector<uint8_t> jpeg_bytes;
    RawImage raw_copy;
};

struct CaptureResult {
    uint32_t frame_number = 0;
    uint64_t sensor_timestamp_ns = 0;
    Status status;
    ThreeAOutput three_a;
    uint8_t reported_ois_mode = 0;
    bool used_vulkan_gpu = false;
    bool used_hdr_plus_burst = false;
    uint32_t hdr_frames_merged = 0;
    bool used_video_eis = false;
    uint8_t applied_video_stabilization_mode = 0;
    uint64_t applied_exposure_ns = 0;
    uint64_t applied_frame_duration_ns = 33333333ULL;
    uint64_t rolling_shutter_skew_ns = 11500000ULL;
    float applied_analog_gain = 1.0f;
    uint16_t applied_vcm_code = 240;
    float applied_focus_distance = 0.0f;
    bool lens_moving = false;
    uint8_t applied_flash_mode = 0;
    bool flash_fired = false;
    uint8_t applied_capture_intent = 1;
    uint8_t applied_control_mode = 1;
    uint8_t applied_scene_mode = 0;
    uint8_t applied_ae_mode = 1;
    bool applied_ae_lock = false;
    bool applied_awb_lock = false;
    uint8_t applied_ae_precapture_trigger = 0;
    std::array<int32_t, 2> applied_ae_target_fps_range = {15, 30};
    int32_t applied_ae_exposure_compensation = 0;
    AfMode applied_af_mode = AfMode::ContinuousPicture;
    std::array<int32_t, 5> applied_af_region = {0, 0, 0, 0, 0};
    std::array<int32_t, 5> applied_ae_region = {0, 0, 0, 0, 0};
    uint8_t applied_awb_mode = 1;
    uint8_t applied_tonemap_mode = 2;
    std::vector<float> applied_tonemap_curve_r;
    std::vector<float> applied_tonemap_curve_g;
    std::vector<float> applied_tonemap_curve_b;
    uint8_t applied_color_correction_mode = 2;
    uint8_t applied_noise_reduction_mode = 2;
    uint8_t applied_edge_mode = 2;
    uint8_t applied_antibanding_mode = 3;
    int32_t applied_jpeg_orientation = 0;
    uint8_t applied_jpeg_quality = 92;
    float applied_zoom_ratio = 1.0f;
    std::array<int32_t, 4> applied_scaler_crop_region = {0, 0, 0, 0};
    std::array<double, 8> sensor_noise_profile = {};
    std::array<float, 4> dynamic_black_level = {64.0f, 64.0f, 64.0f, 64.0f};
    std::vector<float> lens_shading_map;
    bool used_ai_pmrid = false;
    bool used_ai_lut = false;
    bool used_ai_sci = false;
    bool used_ai_bokeh = false;
    bool used_wronski_mfsr = false;
    bool used_max_resolution = false;
    Matrix3x3 color_correction_transform;
    std::array<float, 4> color_correction_gains = {1.96f, 1.0f, 1.0f, 1.56f};
    std::vector<OutputFrame> outputs;
};

struct LogicalCameraInfo {
    std::string camera_id;
    std::string sensor_id;
    bool facing_front = false;
    int32_t orientation_deg = 90;
    bool exclusive_flip_pair = false;
};

class ISensorDriver {
  public:
    virtual ~ISensorDriver() = default;
    virtual const SensorProfile& profile() const = 0;
    virtual Status setMode(uint32_t mode_id, bool fast_switch) = 0;
    virtual Status applyExposure(uint64_t exposure_ns, float analog_gain,
                                 uint64_t frame_duration_ns) = 0;
    virtual Status readTemperatureC(float* out_temp_c) = 0;
};

class IActuatorDriver {
  public:
    virtual ~IActuatorDriver() = default;
    virtual Status moveTo(uint16_t code) = 0;
    virtual uint16_t currentCode() const = 0;
    virtual uint64_t lastMoveBoottimeNs() const = 0;
};

class IOisDriver {
  public:
    virtual ~IOisDriver() = default;
    virtual Status setMode(OisRequestMode mode) = 0;
    virtual OisRequestMode currentMode() const = 0;
};

class IImuGyroDriver {
  public:
    using SampleCallback = std::function<void(const ImuGyroSample&)>;
    virtual ~IImuGyroDriver() = default;
    virtual bool isAvailable() const = 0;
    virtual Status startPolling(uint32_t target_hz, SampleCallback cb) = 0;
    virtual void stopPolling() = 0;
    virtual bool isPolling() const = 0;
    virtual void setEnableAccelerometer(bool) {}
    virtual bool isAccelerometerEnabled() const { return false; }
    virtual bool latestAccelMps2(Vec3f*) const { return false; }
    virtual bool latestGyroRps(Vec3f*) const { return false; }
};

class IFlashDriver {
  public:
    virtual ~IFlashDriver() = default;
    virtual Status setTorch(bool enable) = 0;
    virtual Status armStrobe(uint32_t duration_ms) = 0;
};

class ICaptureBackend {
  public:
    virtual ~ICaptureBackend() = default;
    virtual Status open(const SensorProfile& profile) = 0;
    virtual Status configureMode(const SensorMode& mode) = 0;
    virtual Status startStreaming() = 0;
    virtual Status stopStreaming() = 0;
    virtual Status dequeueFrame(CapturedFrame* out_frame) = 0;
    virtual void close() = 0;
    virtual bool isStreaming() const = 0;
};

class IVideoEncoderBridge {
  public:
    virtual ~IVideoEncoderBridge() = default;
    virtual Status configure(uint32_t width, uint32_t height, uint32_t fps, bool hlg10) = 0;
    virtual Status submitFrame(const RgbImageU8& frame, uint64_t timestamp_ns) = 0;
    virtual uint64_t submittedCount() const = 0;
};

}
