/*
 * SPDX-FileCopyrightText: 2026 The LineageOS Project
 * SPDX-License-Identifier: Apache-2.0
 */

#pragma once

#include "Interfaces.h"
#include "mindone/cam/VideoEisPipeline.h"

#include <array>
#include <atomic>
#include <cstdint>
#include <mutex>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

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

struct OisPollStats {
    uint64_t total_reads = 0;
    uint64_t online_samples = 0;
    uint64_t error_reads = 0;
    uint64_t dropped_samples = 0;
    double effective_hz = 0.0;
};

class OisController : public IOisDriver {
  public:
    static constexpr const char* kDefaultSysfsRoot =
        "/sys/devices/platform/soc/11eb1000.i2c/i2c-4/4-0069";
    static constexpr size_t kRingCapacity = 256U;

    explicit OisController(std::string sysfs_root = kDefaultSysfsRoot,
                           float rad_per_lsb = 1.5e-6f);
    ~OisController() override;

    OisController(const OisController&) = delete;
    OisController& operator=(const OisController&) = delete;

    bool isAvailable() const;
    const std::string& sysfsRoot() const { return sysfs_root_; }

    Status setMode(OisRequestMode mode) override;
    OisRequestMode currentMode() const override;
    void invalidateModeCache();

    Status setModeString(const std::string& mode_str);
    Status readModeString(std::string* out_mode) const;
    Status setAndroidOisMode(uint8_t android_ois_mode, bool video_active = false);
    Status readStatus(OisStatusSnapshot* out_status) const;
    Status readTelemetry(OisRawTelemetry* out_telemetry, uint64_t timestamp_ns = 0) const;

    Status pollAndFeedEis(VideoEisPipeline* eis, uint64_t timestamp_ns = 0,
                          OisRawTelemetry* out_telemetry = nullptr) const;

    Status startPolling(uint32_t target_hz = 200U);
    void stopPolling();
    bool isPolling() const;
    size_t drainTelemetry(std::vector<OisRawTelemetry>* out_samples);
    size_t feedEisFromRing(VideoEisPipeline* eis);
    OisPollStats pollStats() const;

    static const char* modeToSysfsString(OisRequestMode mode);
    static uint8_t toAndroidOisMode(OisRequestMode mode);
    static Status parseStatusText(const std::string& text, OisStatusSnapshot* out_status);
    static Status parseTelemetryText(std::string_view text, uint64_t timestamp_ns,
                                     OisRawTelemetry* out_telemetry);
    static OisTelemetrySample toEisSample(const OisRawTelemetry& raw,
                                          float rad_per_lsb = 1.5e-6f);

  private:
    void pollLoop(uint32_t target_hz);
    void pushRingSample(const OisRawTelemetry& sample);

    std::string sysfs_root_;
    float rad_per_lsb_ = 1.5e-6f;
    mutable std::mutex mu_;
    mutable std::mutex drain_mu_;
    OisRequestMode current_mode_ = OisRequestMode::Off;
    std::string last_mode_str_;
    std::array<OisRawTelemetry, kRingCapacity> ring_{};
    std::atomic<size_t> ring_head_{0U};
    std::atomic<size_t> ring_tail_{0U};
    std::atomic<bool> poll_running_{false};
    std::atomic<uint64_t> total_reads_{0ULL};
    std::atomic<uint64_t> online_samples_{0ULL};
    std::atomic<uint64_t> error_reads_{0ULL};
    std::atomic<uint64_t> dropped_samples_{0ULL};
    std::atomic<uint64_t> poll_start_ns_{0ULL};
    std::thread poll_thread_;
};

}
