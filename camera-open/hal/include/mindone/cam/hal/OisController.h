/*
 * SPDX-FileCopyrightText: 2026 The LineageOS Project
 * SPDX-License-Identifier: Apache-2.0
 */

#pragma once

#include "Interfaces.h"
#include "mindone/cam/VideoEisPipeline.h"

#include <cstdint>
#include <mutex>
#include <string>

namespace mindone::cam::hal {

struct OisStatusSnapshot {
    bool powered = false;
    bool ready = false;
    int32_t sensor_idx = -1;
    uint16_t chip_id = 0;
    std::string target_mode;
    std::string active_mode;
    uint16_t reg0a = 0;
    uint16_t reg26 = 0;
    int64_t boot_ms = 0;
    int32_t last_err = 0;
};

struct OisRawTelemetry {
    bool online = false;
    uint16_t chip_id = 0;
    int16_t px = 0;
    int16_t py = 0;
    int16_t gx = 0;
    int16_t gy = 0;
    uint32_t fx = 0;
    uint32_t fy = 0;
    uint32_t tick = 0;
    uint64_t timestamp_ns = 0;
};

class OisController : public IOisDriver {
  public:
    static constexpr const char* kDefaultSysfsRoot =
        "/sys/devices/platform/soc/11eb1000.i2c/i2c-4/4-0069";

    explicit OisController(std::string sysfs_root = kDefaultSysfsRoot,
                           float rad_per_lsb = 1.5e-6f);

    bool isAvailable() const;
    const std::string& sysfsRoot() const { return sysfs_root_; }

    Status setMode(OisRequestMode mode) override;
    OisRequestMode currentMode() const override;

    Status setModeString(const std::string& mode_str);
    Status readModeString(std::string* out_mode) const;
    Status setAndroidOisMode(uint8_t android_ois_mode, bool video_active = false);
    Status readStatus(OisStatusSnapshot* out_status) const;
    Status readTelemetry(OisRawTelemetry* out_telemetry, uint64_t timestamp_ns = 0) const;

    Status pollAndFeedEis(VideoEisPipeline* eis, uint64_t timestamp_ns = 0,
                          OisRawTelemetry* out_telemetry = nullptr) const;

    static const char* modeToSysfsString(OisRequestMode mode);
    static uint8_t toAndroidOisMode(OisRequestMode mode);
    static Status parseStatusText(const std::string& text, OisStatusSnapshot* out_status);
    static Status parseTelemetryText(const std::string& text, uint64_t timestamp_ns,
                                     OisRawTelemetry* out_telemetry);
    static OisTelemetrySample toEisSample(const OisRawTelemetry& raw,
                                          float rad_per_lsb = 1.5e-6f);

  private:
    std::string sysfs_root_;
    float rad_per_lsb_ = 1.5e-6f;
    mutable std::mutex mu_;
    OisRequestMode current_mode_ = OisRequestMode::Off;
};

}
