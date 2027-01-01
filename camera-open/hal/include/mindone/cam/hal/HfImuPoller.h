/*
 * SPDX-FileCopyrightText: 2026 The LineageOS Project
 * SPDX-License-Identifier: Apache-2.0
 */

#pragma once

#include "Interfaces.h"

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#if __BYTE_ORDER__ != __ORDER_LITTLE_ENDIAN__
#error "HfImuPoller requires a little-endian target"
#endif

namespace mindone::cam::hal {

constexpr uint8_t kHfSensorTypeAccelerometer = 1U;
constexpr uint8_t kHfSensorTypeGyroscope = 4U;
constexpr uint8_t kHfActionDisable = 0U;
constexpr uint8_t kHfActionEnable = 1U;
constexpr uint8_t kHfEventActionData = 0U;
constexpr uint32_t kHfIoctlRequestSensorInfo = 0xC0446106U;
constexpr float kHfDefaultGyroGain = 1000000.0f;
constexpr float kHfDefaultAccelGain = 1000.0f;

struct __attribute__((packed, aligned(4))) HfManagerBatch {
    int64_t delay;
    int64_t latency;
};

struct alignas(4) HfManagerCmd {
    uint8_t sensor_type;
    uint8_t action_bits;
    uint8_t length;
    uint8_t reserved;
    int8_t data[48];
};

struct __attribute__((packed, aligned(4))) HfManagerEvent {
    int64_t timestamp;
    uint8_t sensor_type;
    uint8_t accuracy;
    uint8_t action;
    uint8_t padding;
    int32_t word[16];
};

struct alignas(4) HfSensorInfo {
    uint8_t sensor_type;
    uint8_t padding[3];
    uint32_t gain;
    char name[16];
    char vendor[16];
};

struct alignas(4) HfIoctlPacket {
    uint8_t sensor_type;
    uint8_t reserved[3];
    union {
        uint8_t status;
        int8_t byte[64];
    };
};

static_assert(sizeof(HfManagerBatch) == 16 && alignof(HfManagerBatch) == 4);
static_assert(sizeof(HfManagerCmd) == 52 && offsetof(HfManagerCmd, data) == 4);
static_assert(sizeof(HfManagerEvent) == 76 && alignof(HfManagerEvent) == 4);
static_assert(offsetof(HfManagerEvent, word) == 12);
static_assert(sizeof(HfSensorInfo) == 40);
static_assert(sizeof(HfIoctlPacket) == 68);

class IHfImuIo {
  public:
    virtual ~IHfImuIo() = default;
    virtual bool existsAndAccessible(const std::string& path) const = 0;
    virtual int openDevice(const std::string& path) = 0;
    virtual void closeDevice(int fd) = 0;
    virtual bool querySensorInfo(int fd, uint8_t sensor_type, HfSensorInfo* out_info) = 0;
    virtual bool writeCmd(int fd, const HfManagerCmd& cmd) = 0;
    virtual int pollReadable(int fd, int wake_fd, int timeout_ms) = 0;
    virtual ssize_t readEvents(int fd, HfManagerEvent* buf, size_t max_events) = 0;
};

class HfImuPoller : public IImuGyroDriver {
  public:
    static constexpr const char* kDefaultDevicePath = "/dev/hf_manager";

    explicit HfImuPoller(std::string dev_path = kDefaultDevicePath,
                         std::shared_ptr<IHfImuIo> io = nullptr);
    ~HfImuPoller() override;

    HfImuPoller(const HfImuPoller&) = delete;
    HfImuPoller& operator=(const HfImuPoller&) = delete;

    bool isAvailable() const override;
    Status startPolling(uint32_t target_hz, SampleCallback cb) override;
    void stopPolling() override;
    bool isPolling() const override;
    void setEnableAccelerometer(bool enable) override;
    bool isAccelerometerEnabled() const override {
        return enable_accel_.load(std::memory_order_acquire);
    }
    bool latestAccelMps2(Vec3f* out_accel) const override;
    bool latestGyroRps(Vec3f* out_gyro) const override;

    uint64_t deliveredSamples() const {
        return delivered_samples_.load(std::memory_order_acquire);
    }

    static bool isWriteCmdSuccess(ssize_t bytes_written);
    static Vec3f rotateDeviceGyroToCameraFrame(const Vec3f& dev_omega_rps,
                                               int32_t rear_orientation_deg);
    static Vec3f rotateDeviceAccelToCameraFrame(const Vec3f& dev_accel_mps2,
                                                int32_t rear_orientation_deg);

  private:
    void stopPollingLocked();
    void pollLoop(int fd, int wake_rd_fd, uint32_t target_hz, float gyro_gain,
                  bool accel_enabled, float accel_gain, SampleCallback cb);
    void wakePollerLocked();
    void closeWakePipeLocked();

    std::string dev_path_;
    std::shared_ptr<IHfImuIo> io_;
    mutable std::mutex lifecycle_mu_;
    mutable std::mutex sample_mu_;
    std::atomic<bool> polling_{false};
    std::atomic<bool> stop_{false};
    std::atomic<bool> enable_accel_{false};
    std::atomic<uint64_t> delivered_samples_{0};
    bool has_latest_accel_ = false;
    Vec3f latest_accel_mps2_ = {0.0f, 9.81f, 0.0f};
    bool has_latest_gyro_ = false;
    Vec3f latest_gyro_rps_ = {0.0f, 0.0f, 0.0f};
    int wake_rd_fd_ = -1;
    int wake_wr_fd_ = -1;
    std::thread poll_thread_;
};

}
