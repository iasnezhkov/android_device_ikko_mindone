/*
 * SPDX-FileCopyrightText: 2026 The LineageOS Project
 * SPDX-License-Identifier: Apache-2.0
 */

#include "mindone/cam/hal/MtkIsp6sLegacyBackend.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <filesystem>
#include <fstream>

#if defined(__linux__)
#include <fcntl.h>
#include <sys/ioctl.h>
#include <unistd.h>
#endif

namespace mindone::cam::hal {

namespace {

namespace fs = std::filesystem;

constexpr uint32_t kCamABaseAddr = 0x1A030000U;
constexpr uint32_t kCamsv2BaseAddr = 0x1A092000U;
constexpr uint32_t kCamsv3BaseAddr = 0x1A093000U;
constexpr uint32_t kCsi2DtRaw10 = 0x2BU;
constexpr uint32_t kCsi2DtPdaf = 0x30U;

uint64_t monotonicNs() {
    auto now = std::chrono::steady_clock::now().time_since_epoch();
    return static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(now).count());
}

#if defined(__linux__)
struct AfMotorNameRaw {
    uint8_t uMotorName[32];
};

constexpr unsigned long kAfIocMoveTo = _IOW('A', 1, uint32_t);
constexpr unsigned long kAfIocSetDrvName = _IOW('A', 10, AfMotorNameRaw);
constexpr unsigned long kAfIocSetDrvInit = _IOW('A', 16, uint32_t);

class LinuxLegacyMtkTransport : public ILegacyMtkTransport {
  public:
    ~LinuxLegacyMtkTransport() override { closeNodes(); }

    Status openNodes(const LegacyMtkDevicePaths& paths) override {
        paths_ = paths;
        isp_fd_ = ::open(paths.isp_dev.c_str(), O_RDWR | O_NONBLOCK);
        sensor_fd_ = ::open(paths.sensor_dev.c_str(), O_RDWR | O_NONBLOCK);
        seninf_fd_ = ::open(paths.seninf_dev.c_str(), O_RDWR | O_NONBLOCK);
        af_fd_ = ::open(paths.af_dev.c_str(), O_RDWR | O_NONBLOCK);
        if (isp_fd_ < 0 && sensor_fd_ < 0) {
            closeNodes();
            return Status::Error(ErrorCode::NotFound,
                                 "legacy MTK ISP6s nodes unavailable (" + paths.isp_dev + ")");
        }
        if (af_fd_ >= 0) {
            AfMotorNameRaw name{};
            const char drv[] = "DW9800WAF";
            std::copy_n(drv, sizeof(drv), reinterpret_cast<char*>(name.uMotorName));
            (void)::ioctl(af_fd_, kAfIocSetDrvName, &name);
            uint32_t init_flag = 1U;
            (void)::ioctl(af_fd_, kAfIocSetDrvInit, &init_flag);
        }
        return Status::Ok();
    }

    Status configureRoute(const SensorProfile&, const SensorMode&,
                          const LegacyCaptureRoute& route) override {
        route_ = route;
        return Status::Ok();
    }

    Status setStreaming(bool enable) override {
        streaming_ = enable;
        return Status::Ok();
    }

    Status moveVcm(uint16_t code) override {
        if (af_fd_ < 0) {
            return Status::Error(ErrorCode::NotFound, "MAINAF device not open");
        }
        unsigned long target = static_cast<unsigned long>(std::min<uint16_t>(code, 1023U));
        if (::ioctl(af_fd_, kAfIocMoveTo, target) < 0) {
            return Status::Error(ErrorCode::HardwareError, "AFIOC_T_MOVETO failed");
        }
        return Status::Ok();
    }

    Status readEeprom(uint16_t offset, size_t len, std::vector<uint8_t>* out) override {
        if (!out || len == 0) {
            return Status::Error(ErrorCode::InvalidArgument, "invalid EEPROM read request");
        }
        std::ifstream nvmem(paths_.nvmem_eeprom_path, std::ios::binary);
        if (nvmem.is_open()) {
            nvmem.seekg(static_cast<std::streamoff>(offset), std::ios::beg);
            out->resize(len);
            nvmem.read(reinterpret_cast<char*>(out->data()), static_cast<std::streamsize>(len));
            if (nvmem.gcount() == static_cast<std::streamsize>(len)) {
                return Status::Ok();
            }
        }
        return Status::Error(ErrorCode::NotFound, "EEPROM NVMEM read unavailable");
    }

    Status captureFrame(const SensorProfile&, const SensorMode&, uint64_t, uint16_t,
                        CapturedFrame*) override {
        if (!streaming_) {
            return Status::Error(ErrorCode::InvalidState, "legacy transport not streaming");
        }
        return Status::Error(ErrorCode::UnsupportedFormat,
                             "direct CAMSV DMA capture requires live kernel DMA-BUF mapping");
    }

    void closeNodes() override {
        auto closeFd = [](int& fd) {
            if (fd >= 0) {
                ::close(fd);
                fd = -1;
            }
        };
        closeFd(af_fd_);
        closeFd(seninf_fd_);
        closeFd(sensor_fd_);
        closeFd(isp_fd_);
        streaming_ = false;
    }

  private:
    LegacyMtkDevicePaths paths_;
    LegacyCaptureRoute route_;
    int isp_fd_ = -1;
    int sensor_fd_ = -1;
    int seninf_fd_ = -1;
    int af_fd_ = -1;
    bool streaming_ = false;
};
#endif

class SyntheticLegacyMtkTransport : public ILegacyMtkTransport {
  public:
    SyntheticLegacyMtkTransport(uint32_t sim_w, uint32_t sim_h, uint16_t focus_vcm)
        : sim_w_(std::max(sim_w, 32U) & ~3U),
          sim_h_(std::max(sim_h, 32U) & ~3U),
          true_focus_vcm_(focus_vcm) {}

    Status openNodes(const LegacyMtkDevicePaths&) override {
        opened_ = true;
        return Status::Ok();
    }

    Status configureRoute(const SensorProfile&, const SensorMode& mode,
                          const LegacyCaptureRoute& route) override {
        active_mode_ = mode;
        route_ = route;
        return Status::Ok();
    }

    Status setStreaming(bool enable) override {
        streaming_ = enable;
        return Status::Ok();
    }

    Status moveVcm(uint16_t code) override {
        vcm_code_ = std::min<uint16_t>(code, 1023U);
        return Status::Ok();
    }

    Status readEeprom(uint16_t offset, size_t len, std::vector<uint8_t>* out) override {
        if (!out || len == 0) {
            return Status::Error(ErrorCode::InvalidArgument, "invalid EEPROM read request");
        }
        out->resize(len);
        for (size_t i = 0; i < len; ++i) {
            (*out)[i] = static_cast<uint8_t>((offset + i * 17U) & 0xFFU);
        }
        return Status::Ok();
    }

    Status captureFrame(const SensorProfile& profile, const SensorMode& mode, uint64_t seq,
                        uint16_t vcm_code, CapturedFrame* out_frame) override {
        if (!opened_ || !streaming_ || !out_frame) {
            return Status::Error(ErrorCode::InvalidState, "synthetic transport not streaming");
        }
        vcm_code_ = vcm_code;
        out_frame->sequence = seq;
        out_frame->sof_boottime_ns = 1000000000ULL + seq * 33333333ULL;
        out_frame->mode_id = mode.id;
        out_frame->vcm_code = vcm_code_;
        out_frame->exposure_ns = 10000000ULL;
        out_frame->analog_gain = 1.5f;
        out_frame->accel_mps2 = {0.0f, 9.81f, 0.0f};
        out_frame->gyro_rps = {0.01f * std::sin(static_cast<float>(seq) * 0.7f),
                               0.01f * std::cos(static_cast<float>(seq) * 0.5f), 0.0f};

        RawImage& raw = out_frame->raw;
        raw.width = sim_w_;
        raw.height = sim_h_;
        raw.sensor_full_width = sim_w_;
        raw.sensor_full_height = sim_h_;
        raw.bit_depth = mode.bit_depth;
        raw.cfa = mode.cfa;
        raw.is_quad_bayer = mode.is_quad_bayer;
        raw.black_level = profile.black_level;
        raw.white_level = profile.white_level;
        raw.pixels.resize(static_cast<size_t>(sim_w_) * sim_h_);

        float defocus =
            std::abs(static_cast<float>(vcm_code_) - static_cast<float>(true_focus_vcm_)) / 90.0f;
        float contrast = 1.0f / (1.0f + defocus * defocus);
        float shift_x = 0.25f * std::sin(static_cast<float>(seq) * 1.1f);
        float shift_y = 0.25f * std::cos(static_cast<float>(seq) * 0.9f);

        for (uint32_t y = 0; y < sim_h_; ++y) {
            for (uint32_t x = 0; x < sim_w_; ++x) {
                float fx = static_cast<float>(x) + shift_x;
                float fy = static_cast<float>(y) + shift_y;
                float pattern = 0.5f + 0.35f * contrast * std::sin(fx * 0.45f) * std::cos(fy * 0.35f);
                uint32_t h_state = static_cast<uint32_t>(seq * 747796405U + y * 2891336453U + x * 1664525U);
                h_state ^= (h_state >> 16U);
                float noise = (static_cast<float>(h_state & 0xFFU) / 255.0f - 0.5f) * 18.0f;
                uint8_t color = cfaColorAt(raw.cfa, x, y, raw.is_quad_bayer);
                float ch_scale = (color == 0) ? 0.52f : ((color == 2) ? 0.62f : 1.0f);
                float sig = raw.black_level[0] + pattern * ch_scale * 760.0f + noise;
                raw.pixels[static_cast<size_t>(y) * sim_w_ + x] = static_cast<uint16_t>(
                    std::clamp(std::lround(sig), 0L, static_cast<long>(raw.white_level)));
            }
        }

        PdafRoiSamples& pdaf = out_frame->pdaf;
        pdaf.width = 64;
        pdaf.height = 12;
        pdaf.dcc_coeff = 20.0f;
        pdaf.left.resize(static_cast<size_t>(pdaf.width) * pdaf.height);
        pdaf.right.resize(static_cast<size_t>(pdaf.width) * pdaf.height);
        float phase_px =
            std::clamp((static_cast<float>(true_focus_vcm_) - static_cast<float>(vcm_code_)) / 20.0f,
                       -8.0f, 8.0f);
        for (uint32_t y = 0; y < pdaf.height; ++y) {
            for (uint32_t x = 0; x < pdaf.width; ++x) {
                float fx = static_cast<float>(x);
                auto sig = [](float t) {
                    return 0.5f + 0.35f * std::sin(t * 0.28f) + 0.14f * std::cos(t * 0.63f);
                };
                pdaf.left[static_cast<size_t>(y) * pdaf.width + x] = sig(fx);
                pdaf.right[static_cast<size_t>(y) * pdaf.width + x] = sig(fx - phase_px);
            }
        }
        return Status::Ok();
    }

    void closeNodes() override {
        streaming_ = false;
        opened_ = false;
    }

  private:
    uint32_t sim_w_;
    uint32_t sim_h_;
    uint16_t true_focus_vcm_;
    uint16_t vcm_code_ = 240;
    SensorMode active_mode_;
    LegacyCaptureRoute route_;
    bool opened_ = false;
    bool streaming_ = false;
};

}

MtkIsp6sLegacyBackend::MtkIsp6sLegacyBackend(LegacyMtkDevicePaths paths,
                                             std::shared_ptr<ILegacyMtkTransport> transport)
    : paths_(std::move(paths)), transport_(std::move(transport)) {
#if defined(__linux__)
    if (!transport_) {
        transport_ = std::make_shared<LinuxLegacyMtkTransport>();
    }
#endif
}

MtkIsp6sLegacyBackend::~MtkIsp6sLegacyBackend() {
    close();
}

LegacyCaptureRoute MtkIsp6sLegacyBackend::computeRouteForMode(const SensorMode& mode) {
    LegacyCaptureRoute route;
    route.uses_cam_a_pure_raw = (mode.width > 4096U || mode.is_quad_bayer);
    route.raw_hw_base = route.uses_cam_a_pure_raw ? kCamABaseAddr : kCamsv2BaseAddr;
    route.pdaf_hw_base = kCamsv3BaseAddr;
    route.csi2_raw_dt = kCsi2DtRaw10;
    route.csi2_pdaf_dt = kCsi2DtPdaf;
    uint32_t raw_row = (mode.width / 4U) * 5U;
    route.bytes_per_line = (raw_row + 15U) & ~15U;
    route.image_size_bytes = route.bytes_per_line * mode.height;
    route.pdaf_routed = mode.has_pdaf && mode.pdaf_width_bytes > 0 && mode.pdaf_height_lines > 0;
    return route;
}

HardwareProbeReport MtkIsp6sLegacyBackend::probeHardware(const LegacyMtkDevicePaths& paths) {
    HardwareProbeReport rep;
    auto checkPath = [&](const std::string& p) -> bool {
        if (p.empty()) return false;
        std::error_code ec;
        bool ex = fs::exists(p, ec);
        if (ex) {
            rep.discovered_nodes.push_back(p);
        }
        return ex;
    };

    rep.v4l2_media_present = checkPath(paths.v4l2_media_dev);
    rep.v4l2_raw_present = checkPath(paths.v4l2_raw_dev);
    rep.v4l2_pdaf_present = checkPath(paths.v4l2_pdaf_dev);
    rep.v4l2_full_present = checkPath(paths.v4l2_full_dev);
    rep.legacy_sensor_present = checkPath(paths.sensor_dev);
    rep.legacy_seninf_present = checkPath(paths.seninf_dev);
    rep.legacy_isp_present = checkPath(paths.isp_dev);
    rep.legacy_mem_present = checkPath(paths.mem_dev);
    rep.legacy_af_present = checkPath(paths.af_dev);
    rep.legacy_eeprom_present = checkPath(paths.eeprom_dev);
    rep.nvmem_eeprom_present = checkPath(paths.nvmem_eeprom_path);
    rep.ois_sysfs_present = checkPath(paths.ois_sysfs_dir);
    rep.hall_sysfs_present = checkPath(paths.hall_sysfs_path);

    if (rep.hall_sysfs_present) {
        std::ifstream hf(paths.hall_sysfs_path);
        int32_t pos = -1;
        if (hf >> pos) {
            rep.hall_position = pos;
        }
    }

    if (rep.v4l2_media_present && rep.v4l2_raw_present) {
        rep.recommended_backend = "v4l2";
    } else if (rep.legacy_isp_present && rep.legacy_sensor_present) {
        rep.recommended_backend = "legacy_mtk_isp6s";
    } else {
        rep.recommended_backend = "synthetic";
    }
    return rep;
}

std::shared_ptr<ILegacyMtkTransport> MtkIsp6sLegacyBackend::createSyntheticTransport(
    uint32_t sim_width, uint32_t sim_height, uint16_t true_focus_vcm) {
    return std::make_shared<SyntheticLegacyMtkTransport>(sim_width, sim_height, true_focus_vcm);
}

Status MtkIsp6sLegacyBackend::open(const SensorProfile& profile) {
    if (opened_) {
        return Status::Ok();
    }
    if (!transport_) {
        return Status::Error(ErrorCode::HardwareError,
                             "no legacy MTK transport available on this host");
    }
    Status st = transport_->openNodes(paths_);
    if (!st.ok()) {
        return st;
    }
    profile_ = profile;
    current_vcm_code_ = profile.vcm_gravity.infinity_code_horiz;
    opened_ = true;
    seq_ = 0;
    return Status::Ok();
}

Status MtkIsp6sLegacyBackend::configureMode(const SensorMode& mode) {
    if (!opened_) {
        return Status::Error(ErrorCode::InvalidState, "legacy backend not opened");
    }
    if (streaming_) {
        Status sst = stopStreaming();
        if (!sst.ok()) {
            return sst;
        }
    }
    LegacyCaptureRoute route = computeRouteForMode(mode);
    Status st = transport_->configureRoute(profile_, mode, route);
    if (!st.ok()) {
        return st;
    }
    active_mode_ = mode;
    route_ = route;
    configured_ = true;
    return Status::Ok();
}

Status MtkIsp6sLegacyBackend::startStreaming() {
    if (!opened_ || !configured_) {
        return Status::Error(ErrorCode::InvalidState, "legacy backend not configured");
    }
    if (streaming_) {
        return Status::Ok();
    }
    Status st = transport_->setStreaming(true);
    if (!st.ok()) {
        return st;
    }
    streaming_ = true;
    return Status::Ok();
}

Status MtkIsp6sLegacyBackend::stopStreaming() {
    if (!streaming_) {
        return Status::Ok();
    }
    Status st = transport_->setStreaming(false);
    streaming_ = false;
    return st;
}

Status MtkIsp6sLegacyBackend::dequeueFrame(CapturedFrame* out_frame) {
    if (!streaming_ || !out_frame) {
        return Status::Error(ErrorCode::InvalidState, "legacy backend not streaming");
    }
    return transport_->captureFrame(profile_, active_mode_, ++seq_, current_vcm_code_, out_frame);
}

Status MtkIsp6sLegacyBackend::moveTo(uint16_t code) {
    if (!opened_) {
        return Status::Error(ErrorCode::InvalidState, "legacy backend not opened");
    }
    uint16_t clamped = std::clamp(code, profile_.vcm_gravity.min_code, profile_.vcm_gravity.max_code);
    Status st = transport_->moveVcm(clamped);
    if (!st.ok()) {
        return st;
    }
    current_vcm_code_ = clamped;
    last_vcm_move_ns_ = monotonicNs();
    return Status::Ok();
}

Status MtkIsp6sLegacyBackend::readEeprom(uint16_t offset, size_t len, std::vector<uint8_t>* out) {
    if (!opened_) {
        return Status::Error(ErrorCode::InvalidState, "legacy backend not opened");
    }
    return transport_->readEeprom(offset, len, out);
}

void MtkIsp6sLegacyBackend::close() {
    if (streaming_) {
        stopStreaming();
    }
    if (opened_ && transport_) {
        transport_->closeNodes();
    }
    opened_ = false;
    configured_ = false;
}

}
