/*
 * SPDX-FileCopyrightText: 2026 The LineageOS Project
 * SPDX-License-Identifier: Apache-2.0
 */

#include "mindone/cam/hal/CameraProviderAidl.h"

#if defined(__ANDROID__) && defined(MINDONE_AOSP_AIDL_BUILD)

#include <aidl/android/hardware/camera/common/CameraResourceCost.h>
#include <aidl/android/hardware/camera/common/Status.h>
#include <aidl/android/hardware/camera/device/BnCameraDevice.h>
#include <aidl/android/hardware/camera/device/BnCameraDeviceSession.h>
#include <aidl/android/hardware/camera/device/ICameraDeviceCallback.h>
#include <aidl/android/hardware/camera/provider/BnCameraProvider.h>
#include <aidl/android/hardware/graphics/common/BufferUsage.h>
#include <aidl/android/hardware/graphics/common/PixelFormat.h>
#include <fmq/AidlMessageQueue.h>
#include <system/camera_metadata.h>

#include <algorithm>
#include <cstring>
#include <mutex>
#include <vector>

namespace mindone::cam::hal {

namespace ap = ::aidl::android::hardware::camera::provider;
namespace ac = ::aidl::android::hardware::camera::common;
namespace ad = ::aidl::android::hardware::camera::device;
using ::aidl::android::hardware::common::fmq::SynchronizedReadWrite;
using MetadataQueue = ::android::AidlMessageQueue<int8_t, SynchronizedReadWrite>;
using MetadataQueueDesc =
    ::aidl::android::hardware::common::fmq::MQDescriptor<int8_t, SynchronizedReadWrite>;
using ndk::ScopedAStatus;

namespace {

ScopedAStatus aidlStatus(ac::Status s) {
    if (s == ac::Status::OK) {
        return ScopedAStatus::ok();
    }
    return ScopedAStatus::fromServiceSpecificError(static_cast<int32_t>(s));
}

ScopedAStatus toAidlStatus(const Status& st) {
    switch (st.code) {
        case ErrorCode::Ok: return aidlStatus(ac::Status::OK);
        case ErrorCode::InvalidArgument: return aidlStatus(ac::Status::ILLEGAL_ARGUMENT);
        case ErrorCode::Busy: return aidlStatus(ac::Status::CAMERA_IN_USE);
        case ErrorCode::UnsupportedFormat: return aidlStatus(ac::Status::OPERATION_NOT_SUPPORTED);
        default: return aidlStatus(ac::Status::INTERNAL_ERROR);
    }
}

void serializeCharacteristics(const StaticCameraCharacteristics& chars, ad::CameraMetadata* out) {
    camera_metadata_t* meta = allocate_camera_metadata(128, 16384);
    if (!meta) {
        return;
    }
    uint8_t hw_level = chars.hardware_level;
    add_camera_metadata_entry(meta, ANDROID_INFO_SUPPORTED_HARDWARE_LEVEL, &hw_level, 1);

    uint8_t facing = chars.facing_front ? ANDROID_LENS_FACING_FRONT : ANDROID_LENS_FACING_BACK;
    add_camera_metadata_entry(meta, ANDROID_LENS_FACING, &facing, 1);

    int32_t orient = chars.sensor_orientation;
    add_camera_metadata_entry(meta, ANDROID_SENSOR_ORIENTATION, &orient, 1);

    int32_t active_rect[4] = {0, 0, static_cast<int32_t>(chars.active_array_width),
                              static_cast<int32_t>(chars.active_array_height)};
    add_camera_metadata_entry(meta, ANDROID_SENSOR_INFO_ACTIVE_ARRAY_SIZE, active_rect, 4);

    int32_t pixel_array[2] = {static_cast<int32_t>(chars.default_pixel_array_width),
                              static_cast<int32_t>(chars.default_pixel_array_height)};
    add_camera_metadata_entry(meta, ANDROID_SENSOR_INFO_PIXEL_ARRAY_SIZE, pixel_array, 2);

    float phys_size[2] = {chars.physical_width_mm, chars.physical_height_mm};
    add_camera_metadata_entry(meta, ANDROID_SENSOR_INFO_PHYSICAL_SIZE, phys_size, 2);

    add_camera_metadata_entry(meta, ANDROID_LENS_INFO_AVAILABLE_FOCAL_LENGTHS, &chars.focal_length_mm, 1);
    add_camera_metadata_entry(meta, ANDROID_LENS_INFO_AVAILABLE_APERTURES, &chars.aperture_f, 1);
    add_camera_metadata_entry(meta, ANDROID_SENSOR_BLACK_LEVEL_PATTERN,
                              chars.black_level_pattern.data(), 4);
    add_camera_metadata_entry(meta, ANDROID_SENSOR_INFO_WHITE_LEVEL, &chars.white_level, 1);

    uint8_t ts_src = ANDROID_SENSOR_INFO_TIMESTAMP_SOURCE_REALTIME;
    add_camera_metadata_entry(meta, ANDROID_SENSOR_INFO_TIMESTAMP_SOURCE, &ts_src, 1);

    int32_t iso_range[2] = {chars.iso_min, chars.iso_max};
    add_camera_metadata_entry(meta, ANDROID_SENSOR_INFO_SENSITIVITY_RANGE, iso_range, 2);

    int64_t exp_range[2] = {chars.exposure_min_ns, chars.exposure_max_ns};
    add_camera_metadata_entry(meta, ANDROID_SENSOR_INFO_EXPOSURE_TIME_RANGE, exp_range, 2);

    std::vector<uint8_t> caps = {
        ANDROID_REQUEST_AVAILABLE_CAPABILITIES_BACKWARD_COMPATIBLE,
        ANDROID_REQUEST_AVAILABLE_CAPABILITIES_MANUAL_SENSOR,
        ANDROID_REQUEST_AVAILABLE_CAPABILITIES_MANUAL_POST_PROCESSING,
        ANDROID_REQUEST_AVAILABLE_CAPABILITIES_RAW,
        ANDROID_REQUEST_AVAILABLE_CAPABILITIES_READ_SENSOR_SETTINGS,
    };
    if (chars.supports_ultra_high_res) {
        caps.push_back(ANDROID_REQUEST_AVAILABLE_CAPABILITIES_ULTRA_HIGH_RESOLUTION_SENSOR);
    }
    add_camera_metadata_entry(meta, ANDROID_REQUEST_AVAILABLE_CAPABILITIES, caps.data(), caps.size());

    uint8_t ae_modes[] = {ANDROID_CONTROL_AE_MODE_OFF, ANDROID_CONTROL_AE_MODE_ON};
    add_camera_metadata_entry(meta, ANDROID_CONTROL_AE_AVAILABLE_MODES, ae_modes, 2);
    uint8_t af_modes[] = {
        ANDROID_CONTROL_AF_MODE_OFF,
        ANDROID_CONTROL_AF_MODE_AUTO,
        ANDROID_CONTROL_AF_MODE_CONTINUOUS_VIDEO,
        ANDROID_CONTROL_AF_MODE_CONTINUOUS_PICTURE,
    };
    add_camera_metadata_entry(meta, ANDROID_CONTROL_AF_AVAILABLE_MODES, af_modes, 4);
    uint8_t awb_modes[] = {ANDROID_CONTROL_AWB_MODE_OFF, ANDROID_CONTROL_AWB_MODE_AUTO};
    add_camera_metadata_entry(meta, ANDROID_CONTROL_AWB_AVAILABLE_MODES, awb_modes, 2);
    uint8_t pipe_depth = 4;
    add_camera_metadata_entry(meta, ANDROID_REQUEST_PIPELINE_MAX_DEPTH, &pipe_depth, 1);
    int32_t sync_lat = ANDROID_SYNC_MAX_LATENCY_PER_FRAME_CONTROL;
    add_camera_metadata_entry(meta, ANDROID_SYNC_MAX_LATENCY, &sync_lat, 1);

    std::vector<int32_t> stream_cfgs;
    std::vector<int64_t> min_durs;
    std::vector<int64_t> stall_durs;
    for (const auto& s : chars.default_streams) {
        int32_t fmt = static_cast<int32_t>(s.format);
        stream_cfgs.push_back(fmt);
        stream_cfgs.push_back(static_cast<int32_t>(s.width));
        stream_cfgs.push_back(static_cast<int32_t>(s.height));
        stream_cfgs.push_back(ANDROID_SCALER_AVAILABLE_STREAM_CONFIGURATIONS_OUTPUT);

        min_durs.push_back(fmt);
        min_durs.push_back(static_cast<int64_t>(s.width));
        min_durs.push_back(static_cast<int64_t>(s.height));
        min_durs.push_back(s.min_frame_duration_ns);

        stall_durs.push_back(fmt);
        stall_durs.push_back(static_cast<int64_t>(s.width));
        stall_durs.push_back(static_cast<int64_t>(s.height));
        stall_durs.push_back(s.stall_duration_ns);
    }
    if (!stream_cfgs.empty()) {
        add_camera_metadata_entry(meta, ANDROID_SCALER_AVAILABLE_STREAM_CONFIGURATIONS,
                                  stream_cfgs.data(), stream_cfgs.size());
        add_camera_metadata_entry(meta, ANDROID_SCALER_AVAILABLE_MIN_FRAME_DURATIONS,
                                  min_durs.data(), min_durs.size());
        add_camera_metadata_entry(meta, ANDROID_SCALER_AVAILABLE_STALL_DURATIONS,
                                  stall_durs.data(), stall_durs.size());
    }

    sort_camera_metadata(meta);
    size_t bytes = get_camera_metadata_size(meta);
    out->metadata.resize(bytes);
    std::memcpy(out->metadata.data(), meta, bytes);
    free_camera_metadata(meta);
}

class OpenCameraDeviceSessionAidl : public ad::BnCameraDeviceSession {
  public:
    OpenCameraDeviceSessionAidl(std::shared_ptr<CameraProviderCore> provider,
                                std::string camera_id,
                                std::shared_ptr<CameraSessionCore> session,
                                std::shared_ptr<ad::ICameraDeviceCallback> callback)
        : provider_(std::move(provider)),
          camera_id_(std::move(camera_id)),
          session_(std::move(session)),
          callback_(std::move(callback)),
          req_queue_(1024 * 1024, false),
          res_queue_(1024 * 1024, false) {}

    ~OpenCameraDeviceSessionAidl() override {
        close();
    }

    ScopedAStatus close() override {
        std::lock_guard<std::mutex> lock(mu_);
        if (session_) {
            session_->close();
            session_.reset();
        }
        if (provider_) {
            provider_->closeSession(camera_id_);
            provider_.reset();
        }
        return ScopedAStatus::ok();
    }

    ScopedAStatus configureStreams(const ad::StreamConfiguration& config,
                                   std::vector<ad::HalStream>* hal_streams) override {
        std::lock_guard<std::mutex> lock(mu_);
        if (!session_ || !hal_streams) {
            return aidlStatus(ac::Status::INTERNAL_ERROR);
        }
        namespace agc = ::aidl::android::hardware::graphics::common;
        std::vector<StreamConfig> internal;
        internal.reserve(config.streams.size());
        hal_streams->clear();
        for (const auto& s : config.streams) {
            if (s.id < 0 || s.width <= 0 || s.height <= 0) {
                return aidlStatus(ac::Status::ILLEGAL_ARGUMENT);
            }
            StreamConfig sc;
            sc.stream_id = s.id;
            sc.width = static_cast<uint32_t>(s.width);
            sc.height = static_cast<uint32_t>(s.height);
            sc.format = static_cast<StreamFormat>(s.format);
            sc.max_resolution =
                sc.width > session_->characteristics().default_pixel_array_width;
            internal.push_back(sc);

            ad::HalStream hs;
            hs.id = s.id;
            hs.overrideFormat =
                (s.format == agc::PixelFormat::IMPLEMENTATION_DEFINED)
                    ? agc::PixelFormat::YCBCR_420_888
                    : s.format;
            hs.producerUsage = agc::BufferUsage::CAMERA_OUTPUT;
            hs.consumerUsage = static_cast<decltype(hs.consumerUsage)>(0);
            hs.maxBuffers = 8;
            hs.overrideDataSpace = s.dataSpace;
            hs.physicalCameraId = "";
            hs.supportOffline = false;
            hal_streams->push_back(hs);
        }
        return toAidlStatus(session_->configureStreams(internal));
    }

    ScopedAStatus constructDefaultRequestSettings(ad::RequestTemplate,
                                                  ad::CameraMetadata* metadata) override {
        if (!metadata) {
            return aidlStatus(ac::Status::ILLEGAL_ARGUMENT);
        }
        camera_metadata_t* meta = allocate_camera_metadata(16, 512);
        if (!meta) {
            return aidlStatus(ac::Status::INTERNAL_ERROR);
        }
        uint8_t af_mode = ANDROID_CONTROL_AF_MODE_CONTINUOUS_PICTURE;
        uint8_t ae_mode = ANDROID_CONTROL_AE_MODE_ON;
        uint8_t awb_mode = ANDROID_CONTROL_AWB_MODE_AUTO;
        add_camera_metadata_entry(meta, ANDROID_CONTROL_AF_MODE, &af_mode, 1);
        add_camera_metadata_entry(meta, ANDROID_CONTROL_AE_MODE, &ae_mode, 1);
        add_camera_metadata_entry(meta, ANDROID_CONTROL_AWB_MODE, &awb_mode, 1);
        size_t bytes = get_camera_metadata_size(meta);
        metadata->metadata.resize(bytes);
        std::memcpy(metadata->metadata.data(), meta, bytes);
        free_camera_metadata(meta);
        return ScopedAStatus::ok();
    }

    ScopedAStatus flush() override {
        std::lock_guard<std::mutex> lock(mu_);
        if (!session_) {
            return aidlStatus(ac::Status::INTERNAL_ERROR);
        }
        return toAidlStatus(session_->flush());
    }

    ScopedAStatus getCaptureRequestMetadataQueue(MetadataQueueDesc* queue) override {
        *queue = req_queue_.dupeDesc();
        return ScopedAStatus::ok();
    }

    ScopedAStatus getCaptureResultMetadataQueue(MetadataQueueDesc* queue) override {
        *queue = res_queue_.dupeDesc();
        return ScopedAStatus::ok();
    }

    ScopedAStatus isReconfigurationRequired(const ad::CameraMetadata&,
                                            const ad::CameraMetadata&,
                                            bool* required) override {
        *required = false;
        return ScopedAStatus::ok();
    }

    ScopedAStatus processCaptureRequest(const std::vector<ad::CaptureRequest>& requests,
                                        const std::vector<ad::BufferCache>&,
                                        int32_t* processed) override {
        std::lock_guard<std::mutex> lock(mu_);
        if (!session_ || !processed) {
            return aidlStatus(ac::Status::INTERNAL_ERROR);
        }
        *processed = 0;
        for (const auto& req : requests) {
            if (req.fmqSettingsSize > 0) {
                std::vector<int8_t> settings_raw(static_cast<size_t>(req.fmqSettingsSize));
                (void)req_queue_.read(settings_raw.data(), settings_raw.size());
            }
            CaptureRequest internal;
            internal.frame_number = static_cast<uint32_t>(req.frameNumber);
            for (const auto& ob : req.outputBuffers) {
                internal.output_stream_ids.push_back(ob.streamId);
            }
            CaptureResult res;
            Status st = session_->processCaptureRequest(internal, &res);
            if (!st.ok()) {
                return toAidlStatus(st);
            }
            if (callback_) {
                ad::NotifyMsg shutter_msg;
                ad::ShutterMsg shutter;
                shutter.frameNumber = req.frameNumber;
                shutter.timestamp = static_cast<int64_t>(res.sensor_timestamp_ns);
                shutter_msg.set<ad::NotifyMsg::Tag::shutter>(shutter);
                callback_->notify({shutter_msg});

                ad::CaptureResult aidl_res;
                aidl_res.frameNumber = req.frameNumber;
                aidl_res.partialResult = 1;
                camera_metadata_t* rmeta = allocate_camera_metadata(8, 256);
                if (rmeta) {
                    int64_t ts = static_cast<int64_t>(res.sensor_timestamp_ns);
                    add_camera_metadata_entry(rmeta, ANDROID_SENSOR_TIMESTAMP, &ts, 1);
                    sort_camera_metadata(rmeta);
                    size_t rbytes = get_camera_metadata_size(rmeta);
                    if (res_queue_.write(reinterpret_cast<const int8_t*>(rmeta), rbytes)) {
                        aidl_res.fmqResultSize = static_cast<int64_t>(rbytes);
                    } else {
                        aidl_res.result.metadata.resize(rbytes);
                        std::memcpy(aidl_res.result.metadata.data(), rmeta, rbytes);
                    }
                    free_camera_metadata(rmeta);
                }
                for (const auto& ob : req.outputBuffers) {
                    ad::StreamBuffer sb;
                    sb.streamId = ob.streamId;
                    sb.bufferId = ob.bufferId;
                    sb.status = ad::BufferStatus::OK;
                    aidl_res.outputBuffers.push_back(std::move(sb));
                }
                callback_->processCaptureResult({std::move(aidl_res)});
            }
            (*processed)++;
        }
        return ScopedAStatus::ok();
    }

    ScopedAStatus signalStreamFlush(const std::vector<int32_t>&, int32_t) override {
        return ScopedAStatus::ok();
    }

    ScopedAStatus switchToOffline(const std::vector<int32_t>&, ad::CameraOfflineSessionInfo*,
                                  std::shared_ptr<ad::ICameraOfflineSession>*) override {
        return aidlStatus(ac::Status::OPERATION_NOT_SUPPORTED);
    }

    ScopedAStatus repeatingRequestEnd(int32_t, const std::vector<int32_t>&) override {
        return ScopedAStatus::ok();
    }

  private:
    std::mutex mu_;
    std::shared_ptr<CameraProviderCore> provider_;
    std::string camera_id_;
    std::shared_ptr<CameraSessionCore> session_;
    std::shared_ptr<ad::ICameraDeviceCallback> callback_;
    MetadataQueue req_queue_;
    MetadataQueue res_queue_;
};

class OpenCameraDeviceAidl : public ad::BnCameraDevice {
  public:
    OpenCameraDeviceAidl(std::shared_ptr<CameraProviderCore> provider, std::string camera_id)
        : provider_(std::move(provider)), camera_id_(std::move(camera_id)) {}

    ScopedAStatus getCameraCharacteristics(ad::CameraMetadata* metadata) override {
        if (!metadata) {
            return aidlStatus(ac::Status::ILLEGAL_ARGUMENT);
        }
        StaticCameraCharacteristics chars;
        Status st = provider_->getCharacteristics(camera_id_, &chars);
        if (!st.ok()) {
            return toAidlStatus(st);
        }
        serializeCharacteristics(chars, metadata);
        return ScopedAStatus::ok();
    }

    ScopedAStatus getPhysicalCameraCharacteristics(const std::string&,
                                                   ad::CameraMetadata*) override {
        return aidlStatus(ac::Status::OPERATION_NOT_SUPPORTED);
    }

    ScopedAStatus getResourceCost(ac::CameraResourceCost* cost) override {
        if (!cost) {
            return aidlStatus(ac::Status::ILLEGAL_ARGUMENT);
        }
        cost->resourceCost = 100;
        cost->conflictingDevices.clear();
        for (const auto& id : provider_->getCameraIdList()) {
            if (id != camera_id_) {
                cost->conflictingDevices.push_back("device@1.1/internal/" + id);
            }
        }
        return ScopedAStatus::ok();
    }

    ScopedAStatus isStreamCombinationSupported(const ad::StreamConfiguration& streams,
                                               bool* supported) override {
        *supported = !streams.streams.empty();
        return ScopedAStatus::ok();
    }

    ScopedAStatus open(const std::shared_ptr<ad::ICameraDeviceCallback>& callback,
                       std::shared_ptr<ad::ICameraDeviceSession>* session) override {
        if (!callback || !session) {
            return aidlStatus(ac::Status::ILLEGAL_ARGUMENT);
        }
        std::shared_ptr<CameraSessionCore> core_session;
        Status st = provider_->openSession(camera_id_, &core_session);
        if (!st.ok()) {
            return toAidlStatus(st);
        }
        *session = ndk::SharedRefBase::make<OpenCameraDeviceSessionAidl>(
            provider_, camera_id_, std::move(core_session), callback);
        return ScopedAStatus::ok();
    }

    ScopedAStatus openInjectionSession(const std::shared_ptr<ad::ICameraDeviceCallback>&,
                                       std::shared_ptr<ad::ICameraInjectionSession>*) override {
        return aidlStatus(ac::Status::OPERATION_NOT_SUPPORTED);
    }

    ScopedAStatus setTorchMode(bool) override {
        return aidlStatus(ac::Status::OPERATION_NOT_SUPPORTED);
    }

    ScopedAStatus turnOnTorchWithStrengthLevel(int32_t) override {
        return aidlStatus(ac::Status::OPERATION_NOT_SUPPORTED);
    }

    ScopedAStatus getTorchStrengthLevel(int32_t*) override {
        return aidlStatus(ac::Status::OPERATION_NOT_SUPPORTED);
    }

  private:
    std::mutex mu_;
    std::shared_ptr<CameraProviderCore> provider_;
    std::string camera_id_;
};

class OpenCameraProviderAidl : public ap::BnCameraProvider {
  public:
    explicit OpenCameraProviderAidl(std::shared_ptr<CameraProviderCore> core)
        : core_(std::move(core)) {}

    ScopedAStatus setCallback(const std::shared_ptr<ap::ICameraProviderCallback>& cb) override {
        std::lock_guard<std::mutex> lock(mu_);
        callback_ = cb;
        return ScopedAStatus::ok();
    }

    ScopedAStatus getVendorTags(std::vector<ac::VendorTagSection>* tags) override {
        if (tags) {
            tags->clear();
        }
        return ScopedAStatus::ok();
    }

    ScopedAStatus getCameraIdList(std::vector<std::string>* names) override {
        if (!names) {
            return aidlStatus(ac::Status::ILLEGAL_ARGUMENT);
        }
        names->clear();
        for (const auto& id : core_->getCameraIdList()) {
            names->push_back("device@1.1/internal/" + id);
        }
        return ScopedAStatus::ok();
    }

    ScopedAStatus getCameraDeviceInterface(const std::string& name,
                                           std::shared_ptr<ad::ICameraDevice>* device) override {
        if (!device) {
            return aidlStatus(ac::Status::ILLEGAL_ARGUMENT);
        }
        std::string id = name;
        size_t pos = name.rfind('/');
        if (pos != std::string::npos) {
            id = name.substr(pos + 1);
        }
        StaticCameraCharacteristics chars;
        Status st = core_->getCharacteristics(id, &chars);
        if (!st.ok()) {
            return toAidlStatus(st);
        }
        *device = ndk::SharedRefBase::make<OpenCameraDeviceAidl>(core_, id);
        return ScopedAStatus::ok();
    }

    ScopedAStatus notifyDeviceStateChange(int64_t) override {
        return ScopedAStatus::ok();
    }

    ScopedAStatus getConcurrentCameraIds(
        std::vector<ap::ConcurrentCameraIdCombination>* combinations) override {
        if (combinations) {
            combinations->clear();
        }
        return ScopedAStatus::ok();
    }

    ScopedAStatus isConcurrentStreamCombinationSupported(
        const std::vector<ap::CameraIdAndStreamCombination>&, bool* supported) override {
        if (supported) {
            *supported = false;
        }
        return ScopedAStatus::ok();
    }

  private:
    std::shared_ptr<CameraProviderCore> core_;
    std::mutex mu_;
    std::shared_ptr<ap::ICameraProviderCallback> callback_;
};

}

std::shared_ptr<ap::ICameraProvider> createOpenCameraProviderAidl(
    std::shared_ptr<CameraProviderCore> core) {
    return ndk::SharedRefBase::make<OpenCameraProviderAidl>(std::move(core));
}

}

#endif
