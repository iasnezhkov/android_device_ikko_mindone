/*
 * SPDX-FileCopyrightText: 2026 The LineageOS Project
 * SPDX-License-Identifier: Apache-2.0
 */

#pragma once

#include "Interfaces.h"

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace mindone::cam::hal {

struct LegacyMtkDevicePaths {
    std::string sensor_dev = "/dev/kd_camera_hw";
    std::string seninf_dev = "/dev/seninf";
    std::string isp_dev = "/dev/camera-isp";
    std::string mem_dev = "/dev/camera-mem";
    std::string af_dev = "/dev/MAINAF";
    std::string eeprom_dev = "/dev/CAM_CAL_DRV";
    std::string nvmem_eeprom_path = "/sys/bus/nvmem/devices/4-0050/nvmem";
    std::string ois_sysfs_dir = "/sys/bus/i2c/devices/4-0069";
    std::string hall_sysfs_path = "/sys/devices/platform/soc/10010000.kp/hall_position";
    std::string v4l2_media_dev = "/dev/media0";
    std::string v4l2_raw_dev = "/dev/video0";
    std::string v4l2_pdaf_dev = "/dev/video1";
    std::string v4l2_full_dev = "/dev/video2";
};

struct HardwareProbeReport {
    bool v4l2_media_present = false;
    bool v4l2_raw_present = false;
    bool v4l2_pdaf_present = false;
    bool v4l2_full_present = false;
    bool legacy_sensor_present = false;
    bool legacy_seninf_present = false;
    bool legacy_isp_present = false;
    bool legacy_mem_present = false;
    bool legacy_af_present = false;
    bool legacy_eeprom_present = false;
    bool nvmem_eeprom_present = false;
    bool ois_sysfs_present = false;
    bool hall_sysfs_present = false;
    int32_t hall_position = -1;
    std::string recommended_backend = "synthetic";
    std::vector<std::string> discovered_nodes;
};

struct LegacyCaptureRoute {
    bool uses_cam_a_pure_raw = false;
    uint32_t raw_hw_base = 0x1A092000U;
    uint32_t pdaf_hw_base = 0x1A093000U;
    uint32_t csi2_raw_dt = 0x2BU;
    uint32_t csi2_pdaf_dt = 0x30U;
    uint32_t bytes_per_line = 0;
    uint32_t image_size_bytes = 0;
    bool pdaf_routed = false;
};

class ILegacyMtkTransport {
  public:
    virtual ~ILegacyMtkTransport() = default;
    virtual Status openNodes(const LegacyMtkDevicePaths& paths) = 0;
    virtual Status configureRoute(const SensorProfile& profile, const SensorMode& mode,
                                  const LegacyCaptureRoute& route) = 0;
    virtual Status setStreaming(bool enable) = 0;
    virtual Status moveVcm(uint16_t code) = 0;
    virtual Status readEeprom(uint16_t offset, size_t len, std::vector<uint8_t>* out) = 0;
    virtual Status captureFrame(const SensorProfile& profile, const SensorMode& mode, uint64_t seq,
                                uint16_t vcm_code, CapturedFrame* out_frame) = 0;
    virtual void closeNodes() = 0;
};

class MtkIsp6sLegacyBackend : public ICaptureBackend, public IActuatorDriver {
  public:
    explicit MtkIsp6sLegacyBackend(LegacyMtkDevicePaths paths = {},
                                   std::shared_ptr<ILegacyMtkTransport> transport = nullptr);
    ~MtkIsp6sLegacyBackend() override;

    Status open(const SensorProfile& profile) override;
    Status configureMode(const SensorMode& mode) override;
    Status startStreaming() override;
    Status stopStreaming() override;
    Status dequeueFrame(CapturedFrame* out_frame) override;
    void close() override;
    bool isStreaming() const override { return streaming_; }

    Status moveTo(uint16_t code) override;
    uint16_t currentCode() const override { return current_vcm_code_; }
    uint64_t lastMoveBoottimeNs() const override { return last_vcm_move_ns_; }

    Status readEeprom(uint16_t offset, size_t len, std::vector<uint8_t>* out);

    const LegacyCaptureRoute& activeRoute() const { return route_; }
    static LegacyCaptureRoute computeRouteForMode(const SensorMode& mode);
    static HardwareProbeReport probeHardware(const LegacyMtkDevicePaths& paths = {});
    static std::shared_ptr<ILegacyMtkTransport> createSyntheticTransport(
        uint32_t sim_width = 128, uint32_t sim_height = 96, uint16_t true_focus_vcm = 380);

  private:
    LegacyMtkDevicePaths paths_;
    std::shared_ptr<ILegacyMtkTransport> transport_;
    SensorProfile profile_;
    SensorMode active_mode_;
    LegacyCaptureRoute route_;
    bool opened_ = false;
    bool configured_ = false;
    bool streaming_ = false;
    uint64_t seq_ = 0;
    uint16_t current_vcm_code_ = 240;
    uint64_t last_vcm_move_ns_ = 0;
};

}
