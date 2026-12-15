/*
 * SPDX-FileCopyrightText: 2026 The LineageOS Project
 * SPDX-License-Identifier: Apache-2.0
 */

#pragma once

#include "CameraSessionCore.h"

#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <thread>

namespace mindone::cam::hal {

struct EvdevEvent64 {
    int64_t tv_sec = 0;
    int64_t tv_usec = 0;
    uint16_t type = 0;
    uint16_t code = 0;
    int32_t value = 0;
};

static_assert(sizeof(EvdevEvent64) == 24, "EvdevEvent64 must match 64-bit Linux input_event size");

class HallFlipMonitor {
  public:
    static constexpr const char* kDefaultHallSysfsPath =
        "/sys/devices/platform/soc/10010000.kp/hall_position";
    static constexpr const char* kDefaultInputDir = "/dev/input";
    static constexpr const char* kKeypadName = "mtk-kpd";
    static constexpr uint16_t kEvKey = 0x01;
    static constexpr uint16_t kKeyF2 = 60;
    static constexpr uint16_t kKeyF3 = 61;

    struct Hooks {
        std::function<void(const std::string& camera_id, bool present)> on_presence_changed;
        std::function<void(const std::string& leaving_camera_id)> on_camera_leaving;
    };

    static std::unique_ptr<HallFlipMonitor> create(const std::string& hall_sysfs_path,
                                                   const std::string& input_dir,
                                                   FlipSensorArbiter* arbiter, Hooks hooks);

    static std::unique_ptr<HallFlipMonitor> createWithFd(int input_fd,
                                                         const std::string& hall_sysfs_path,
                                                         FlipSensorArbiter* arbiter, Hooks hooks);

    ~HallFlipMonitor();

    HallFlipMonitor(const HallFlipMonitor&) = delete;
    HallFlipMonitor& operator=(const HallFlipMonitor&) = delete;

    void attach();
    void stop();
    int activeCameraIndex() const;
    std::string activeCameraId() const;
    bool isRunning() const { return running_.load(std::memory_order_acquire); }

    static int readHallActiveIndex(const std::string& hall_sysfs_path);

  private:
    HallFlipMonitor(int input_fd, int stop_read_fd, int stop_write_fd, std::string hall_sysfs_path,
                    FlipSensorArbiter* arbiter, Hooks hooks);

    void apply(int active);
    void run();

    int input_fd_ = -1;
    int stop_read_fd_ = -1;
    int stop_write_fd_ = -1;
    std::string hall_sysfs_path_;
    FlipSensorArbiter* arbiter_ = nullptr;
    Hooks hooks_;

    mutable std::mutex state_mu_;
    std::mutex apply_mu_;
    int active_ = -1;
    std::atomic<bool> running_{false};
    std::atomic<bool> stop_requested_{false};
    std::thread worker_;
};

}
