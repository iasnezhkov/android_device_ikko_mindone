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

class HallFlipMonitor {
  public:
    static constexpr const char* kDefaultHallSysfsPath =
        "/sys/devices/platform/soc/10010000.kp/hall_position";

    struct Hooks {
        std::function<void(const std::string& camera_id, bool present)> on_presence_changed;
        std::function<void(const std::string& leaving_camera_id)> on_camera_leaving;
    };

    static std::unique_ptr<HallFlipMonitor> create(const std::string& hall_sysfs_path,
                                                   FlipSensorArbiter* arbiter, Hooks hooks);

    static std::unique_ptr<HallFlipMonitor> createWithFd(int notify_fd,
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
    HallFlipMonitor(int watch_fd, short poll_events, bool use_pread, int stop_read_fd,
                    int stop_write_fd, std::string hall_sysfs_path, FlipSensorArbiter* arbiter,
                    Hooks hooks);

    int readWatchFd(bool* eof);
    void apply(int active);
    void run();

    int watch_fd_ = -1;
    short poll_events_ = 0;
    bool use_pread_ = true;
    int stop_read_fd_ = -1;
    int stop_write_fd_ = -1;
    std::string hall_sysfs_path_;
    FlipSensorArbiter* arbiter_ = nullptr;
    Hooks hooks_;

    mutable std::mutex state_mu_;
    std::mutex apply_mu_;
    std::mutex stop_mu_;
    int active_ = -1;
    std::atomic<bool> running_{false};
    std::atomic<bool> stop_requested_{false};
    std::thread worker_;
};

}
