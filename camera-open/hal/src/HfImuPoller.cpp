/*
 * SPDX-FileCopyrightText: 2026 The LineageOS Project
 * SPDX-License-Identifier: Apache-2.0
 */

#include "mindone/cam/hal/HfImuPoller.h"

#include <cerrno>
#include <cmath>
#include <cstring>
#include <fcntl.h>
#include <poll.h>
#include <sys/ioctl.h>
#include <unistd.h>

#include <algorithm>
#include <vector>

#if defined(__linux__)
#include <linux/ioctl.h>
static_assert(mindone::cam::hal::kHfIoctlRequestSensorInfo ==
              static_cast<uint32_t>(_IOC(_IOC_READ | _IOC_WRITE, 'a', 6, 68)));
#endif

namespace mindone::cam::hal {

namespace {

class PosixHfImuIo final : public IHfImuIo {
  public:
    bool existsAndAccessible(const std::string& path) const override {
        return ::access(path.c_str(), R_OK | W_OK) == 0;
    }

    int openDevice(const std::string& path) override {
        int fd = ::open(path.c_str(), O_RDWR | O_CLOEXEC);
        if (fd < 0) {
            return -1;
        }
        int flags = ::fcntl(fd, F_GETFL, 0);
        if (flags >= 0) {
            (void)::fcntl(fd, F_SETFL, flags | O_NONBLOCK);
        }
        return fd;
    }

    void closeDevice(int fd) override {
        if (fd >= 0) {
            ::close(fd);
        }
    }

    bool querySensorInfo(int fd, uint8_t sensor_type, HfSensorInfo* out_info) override {
        if (fd < 0 || !out_info) {
            return false;
        }
        HfIoctlPacket pkt{};
        pkt.sensor_type = sensor_type;
        int rc = 0;
        do {
#if defined(__ANDROID__)
            rc = ::ioctl(fd, static_cast<int>(kHfIoctlRequestSensorInfo), &pkt);
#else
            rc = ::ioctl(fd, static_cast<unsigned long>(kHfIoctlRequestSensorInfo), &pkt);
#endif
        } while (rc < 0 && errno == EINTR);
        if (rc < 0) {
            return false;
        }
        std::memcpy(out_info, pkt.byte, sizeof(HfSensorInfo));
        return true;
    }

    bool writeCmd(int fd, const HfManagerCmd& cmd) override {
        if (fd < 0) {
            return false;
        }
        ssize_t n = 0;
        do {
            n = ::write(fd, &cmd, sizeof(cmd));
        } while (n < 0 && errno == EINTR);
        return HfImuPoller::isWriteCmdSuccess(n);
    }

    int pollReadable(int fd, int wake_fd, int timeout_ms) override {
        struct pollfd fds[2]{};
        fds[0].fd = fd;
        fds[0].events = POLLIN;
        nfds_t nfds = 1U;
        if (wake_fd >= 0) {
            fds[1].fd = wake_fd;
            fds[1].events = POLLIN;
            nfds = 2U;
        }
        int rc = 0;
        do {
            rc = ::poll(fds, nfds, timeout_ms);
        } while (rc < 0 && errno == EINTR);
        if (rc < 0) {
            return -1;
        }
        if (rc == 0) {
            return 0;
        }
        if (nfds == 2U) {
            if (fds[1].revents & (POLLERR | POLLHUP | POLLNVAL)) {
                return -1;
            }
            if (fds[1].revents & POLLIN) {
                uint8_t drain[16];
                while (::read(wake_fd, drain, sizeof(drain)) > 0) {
                }
                return 0;
            }
        }
        if (fds[0].revents & (POLLERR | POLLHUP | POLLNVAL)) {
            return -1;
        }
        return (fds[0].revents & POLLIN) ? 1 : 0;
    }

    ssize_t readEvents(int fd, HfManagerEvent* buf, size_t max_events) override {
        if (fd < 0 || !buf || max_events == 0U) {
            return -1;
        }
        ssize_t n = 0;
        do {
            n = ::read(fd, buf, max_events * sizeof(HfManagerEvent));
        } while (n < 0 && errno == EINTR);
        if (n < 0) {
            if (errno == EAGAIN || errno == EWOULDBLOCK) {
                return 0;
            }
            return -1;
        }
        if (static_cast<size_t>(n) % sizeof(HfManagerEvent) != 0U) {
            return -1;
        }
        return static_cast<ssize_t>(static_cast<size_t>(n) / sizeof(HfManagerEvent));
    }
};

HfManagerCmd makeSensorEnableCmd(uint8_t sensor_type, bool enable, int64_t delay_ns) {
    HfManagerCmd cmd{};
    cmd.sensor_type = sensor_type;
    cmd.action_bits = enable ? kHfActionEnable : kHfActionDisable;
    cmd.length = static_cast<uint8_t>(sizeof(HfManagerBatch));
    HfManagerBatch batch{enable ? delay_ns : 0LL, 0LL};
    std::memcpy(cmd.data, &batch, sizeof(batch));
    return cmd;
}

bool setNonBlockCloexec(int fd) {
    int f = ::fcntl(fd, F_GETFL, 0);
    if (f < 0 || ::fcntl(fd, F_SETFL, f | O_NONBLOCK) < 0) {
        return false;
    }
    int d = ::fcntl(fd, F_GETFD, 0);
    if (d < 0 || ::fcntl(fd, F_SETFD, d | FD_CLOEXEC) < 0) {
        return false;
    }
    return true;
}

}

bool HfImuPoller::isWriteCmdSuccess(ssize_t bytes_written) {
    return bytes_written == 0 || bytes_written == static_cast<ssize_t>(sizeof(HfManagerCmd));
}

Vec3f HfImuPoller::rotateDeviceGyroToCameraFrame(const Vec3f& dev_omega_rps,
                                                 int32_t rear_orientation_deg) {
    int32_t norm = rear_orientation_deg % 360;
    if (norm < 0) {
        norm += 360;
    }
    switch (norm) {
        case 0:
            return {dev_omega_rps.x, -dev_omega_rps.y, -dev_omega_rps.z};
        case 90:
            return {-dev_omega_rps.y, -dev_omega_rps.x, -dev_omega_rps.z};
        case 180:
            return {-dev_omega_rps.x, dev_omega_rps.y, -dev_omega_rps.z};
        case 270:
            return {dev_omega_rps.y, dev_omega_rps.x, -dev_omega_rps.z};
        default:
            return {-dev_omega_rps.y, -dev_omega_rps.x, -dev_omega_rps.z};
    }
}

Vec3f HfImuPoller::rotateDeviceAccelToCameraFrame(const Vec3f& dev_accel_mps2,
                                                  int32_t rear_orientation_deg) {
    return rotateDeviceGyroToCameraFrame(dev_accel_mps2, rear_orientation_deg);
}

HfImuPoller::HfImuPoller(std::string dev_path, std::shared_ptr<IHfImuIo> io)
    : dev_path_(std::move(dev_path)),
      io_(io ? std::move(io) : std::make_shared<PosixHfImuIo>()) {}

HfImuPoller::~HfImuPoller() {
    stopPolling();
}

bool HfImuPoller::isAvailable() const {
    return io_ && io_->existsAndAccessible(dev_path_);
}

bool HfImuPoller::isPolling() const {
    return polling_.load(std::memory_order_acquire);
}

void HfImuPoller::setEnableAccelerometer(bool enable) {
    enable_accel_.store(enable, std::memory_order_release);
}

bool HfImuPoller::latestAccelMps2(Vec3f* out_accel) const {
    if (!out_accel) {
        return false;
    }
    std::lock_guard<std::mutex> lk(sample_mu_);
    if (!has_latest_accel_) {
        return false;
    }
    *out_accel = latest_accel_mps2_;
    return true;
}

bool HfImuPoller::latestGyroRps(Vec3f* out_gyro) const {
    if (!out_gyro) {
        return false;
    }
    std::lock_guard<std::mutex> lk(sample_mu_);
    if (!has_latest_gyro_) {
        return false;
    }
    *out_gyro = latest_gyro_rps_;
    return true;
}

void HfImuPoller::wakePollerLocked() {
    if (wake_wr_fd_ >= 0) {
        const uint8_t byte = 1U;
        ssize_t ignored = ::write(wake_wr_fd_, &byte, sizeof(byte));
        (void)ignored;
    }
}

void HfImuPoller::closeWakePipeLocked() {
    if (wake_rd_fd_ >= 0) {
        ::close(wake_rd_fd_);
        wake_rd_fd_ = -1;
    }
    if (wake_wr_fd_ >= 0) {
        ::close(wake_wr_fd_);
        wake_wr_fd_ = -1;
    }
}

void HfImuPoller::stopPollingLocked() {
    stop_.store(true, std::memory_order_release);
    wakePollerLocked();
    if (poll_thread_.joinable()) {
        poll_thread_.join();
    }
    closeWakePipeLocked();
    polling_.store(false, std::memory_order_release);
}

Status HfImuPoller::startPolling(uint32_t target_hz, SampleCallback cb) {
    if (!cb) {
        return Status::Error(ErrorCode::InvalidArgument, "IMU callback is empty");
    }
    std::lock_guard<std::mutex> lock(lifecycle_mu_);
    stopPollingLocked();

    if (!io_) {
        return Status::Error(ErrorCode::HardwareError, "IMU IO backend missing");
    }
    const int fd = io_->openDevice(dev_path_);
    if (fd < 0) {
        return Status::Error(ErrorCode::NotFound, "unable to open " + dev_path_);
    }

    float gain = kHfDefaultGyroGain;
    HfSensorInfo info{};
    if (io_->querySensorInfo(fd, kHfSensorTypeGyroscope, &info) && info.gain != 0U) {
        gain = static_cast<float>(info.gain);
    }

    const uint32_t clamped_hz = std::clamp(target_hz, 50U, 400U);
    const int64_t delay_ns = 1000000000LL / static_cast<int64_t>(clamped_hz);
    if (!io_->writeCmd(fd, makeSensorEnableCmd(kHfSensorTypeGyroscope, true, delay_ns))) {
        io_->closeDevice(fd);
        return Status::Error(ErrorCode::HardwareError, "failed to enable hf_manager gyroscope");
    }

    bool accel_enabled = false;
    float accel_gain = kHfDefaultAccelGain;
    if (enable_accel_.load(std::memory_order_acquire)) {
        HfSensorInfo ainfo{};
        if (io_->querySensorInfo(fd, kHfSensorTypeAccelerometer, &ainfo) && ainfo.gain != 0U) {
            accel_gain = static_cast<float>(ainfo.gain);
        }
        accel_enabled =
            io_->writeCmd(fd, makeSensorEnableCmd(kHfSensorTypeAccelerometer, true, 20000000LL));
    }

    int pfd[2] = {-1, -1};
    if (::pipe(pfd) == 0) {
        if (setNonBlockCloexec(pfd[0]) && setNonBlockCloexec(pfd[1])) {
            wake_rd_fd_ = pfd[0];
            wake_wr_fd_ = pfd[1];
        } else {
            ::close(pfd[0]);
            ::close(pfd[1]);
        }
    }

    const int wake_rd_copy = wake_rd_fd_;
    stop_.store(false, std::memory_order_release);
    polling_.store(true, std::memory_order_release);
    poll_thread_ = std::thread(&HfImuPoller::pollLoop, this, fd, wake_rd_copy, clamped_hz, gain,
                               accel_enabled, accel_gain, std::move(cb));
    return Status::Ok();
}

void HfImuPoller::stopPolling() {
    std::lock_guard<std::mutex> lock(lifecycle_mu_);
    stopPollingLocked();
}

void HfImuPoller::pollLoop(int fd, int wake_rd_fd, uint32_t target_hz, float gyro_gain,
                           bool accel_enabled, float accel_gain, SampleCallback cb) {
    (void)target_hz;
    constexpr size_t kBatchEvents = 32U;
    std::vector<HfManagerEvent> events(kBatchEvents);
    const float inv_gyro_gain = (std::isfinite(gyro_gain) && gyro_gain > 0.0f)
                                    ? (1.0f / gyro_gain)
                                    : (1.0f / kHfDefaultGyroGain);
    const float inv_accel_gain = (std::isfinite(accel_gain) && accel_gain > 0.0f)
                                     ? (1.0f / accel_gain)
                                     : (1.0f / kHfDefaultAccelGain);

    while (!stop_.load(std::memory_order_acquire)) {
        const int prc = io_->pollReadable(fd, wake_rd_fd, 50);
        if (stop_.load(std::memory_order_acquire)) {
            break;
        }
        if (prc < 0) {
            break;
        }
        if (prc == 0) {
            continue;
        }
        const ssize_t count = io_->readEvents(fd, events.data(), events.size());
        if (count < 0) {
            break;
        }
        for (ssize_t i = 0; i < count; ++i) {
            const HfManagerEvent& ev = events[static_cast<size_t>(i)];
            if (ev.action != kHfEventActionData || ev.timestamp <= 0) {
                continue;
            }
            if (ev.sensor_type == kHfSensorTypeGyroscope) {
                const float gx = static_cast<float>(ev.word[0]) * inv_gyro_gain;
                const float gy = static_cast<float>(ev.word[1]) * inv_gyro_gain;
                const float gz = static_cast<float>(ev.word[2]) * inv_gyro_gain;
                if (!std::isfinite(gx) || !std::isfinite(gy) || !std::isfinite(gz)) {
                    continue;
                }
                {
                    std::lock_guard<std::mutex> lk(sample_mu_);
                    latest_gyro_rps_ = {gx, gy, gz};
                    has_latest_gyro_ = true;
                }
                cb({static_cast<uint64_t>(ev.timestamp), {gx, gy, gz}});
                delivered_samples_.fetch_add(1U, std::memory_order_release);
            } else if (accel_enabled && ev.sensor_type == kHfSensorTypeAccelerometer) {
                const float ax = static_cast<float>(ev.word[0]) * inv_accel_gain;
                const float ay = static_cast<float>(ev.word[1]) * inv_accel_gain;
                const float az = static_cast<float>(ev.word[2]) * inv_accel_gain;
                if (std::isfinite(ax) && std::isfinite(ay) && std::isfinite(az)) {
                    std::lock_guard<std::mutex> lk(sample_mu_);
                    latest_accel_mps2_ = {ax, ay, az};
                    has_latest_accel_ = true;
                }
            }
        }
    }

    if (accel_enabled) {
        (void)io_->writeCmd(fd, makeSensorEnableCmd(kHfSensorTypeAccelerometer, false, 0LL));
    }
    (void)io_->writeCmd(fd, makeSensorEnableCmd(kHfSensorTypeGyroscope, false, 0LL));
    io_->closeDevice(fd);
    polling_.store(false, std::memory_order_release);
}

}
