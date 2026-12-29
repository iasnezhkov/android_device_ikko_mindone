/*
 * SPDX-FileCopyrightText: 2026 The LineageOS Project
 * SPDX-License-Identifier: Apache-2.0
 */
#include "SileadDevice.h"

#include <cerrno>
#include <cstring>
#include <fcntl.h>
#include <poll.h>
#include <sys/ioctl.h>
#include <unistd.h>
#include <utility>

#ifdef __linux__
#include <sys/eventfd.h>
#endif

namespace mindone {

namespace {
int defaultIoctl(int fd, unsigned long req, void* arg) {
    int rc;
    do {
        rc = ::ioctl(fd, req, arg);
    } while (rc < 0 && errno == EINTR);
    return rc;
}
}

SileadDevice::SileadDevice(std::string devPath, std::string batteryStatusPath)
    : devPath_(std::move(devPath)),
      batteryStatusPath_(std::move(batteryStatusPath)),
      ioctlFn_(defaultIoctl) {}

SileadDevice::SileadDevice(int preopenedFd, IoctlFn ioctlFn, std::string batteryStatusPath)
    : batteryStatusPath_(std::move(batteryStatusPath)),
      ioctlFn_(ioctlFn ? std::move(ioctlFn) : defaultIoctl),
      devFd_(preopenedFd),
      ownsDevFd_(false) {
    openWakeChannel();
}

SileadDevice::~SileadDevice() {
    close();
}

bool SileadDevice::openWakeChannel() {
    if (wakeReadFd_ >= 0) return true;
#ifdef __linux__
    const int efd = ::eventfd(0, EFD_NONBLOCK | EFD_CLOEXEC);
    if (efd < 0) return false;
    wakeReadFd_ = efd;
    wakeWriteFd_ = efd;
    return true;
#else
    int fds[2] = {-1, -1};
    if (::pipe(fds) != 0) return false;
    for (int fd : fds) {
        const int fl = ::fcntl(fd, F_GETFL, 0);
        if (fl >= 0) ::fcntl(fd, F_SETFL, fl | O_NONBLOCK);
        ::fcntl(fd, F_SETFD, FD_CLOEXEC);
    }
    wakeReadFd_ = fds[0];
    wakeWriteFd_ = fds[1];
    return true;
#endif
}

void SileadDevice::closeWakeChannel() {
    if (wakeReadFd_ >= 0) {
        ::close(wakeReadFd_);
    }
    if (wakeWriteFd_ >= 0 && wakeWriteFd_ != wakeReadFd_) {
        ::close(wakeWriteFd_);
    }
    wakeReadFd_ = -1;
    wakeWriteFd_ = -1;
}

void SileadDevice::drainWakeChannel() {
    if (wakeReadFd_ < 0) return;
    uint64_t val = 0;
    while (::read(wakeReadFd_, &val, sizeof(val)) > 0) {
    }
}

void SileadDevice::drainDeviceEvents() {
    if (devFd_ < 0) return;
    struct pollfd pfd{};
    pfd.fd = devFd_;
    pfd.events = POLLIN;
    while (::poll(&pfd, 1, 0) > 0 && (pfd.revents & POLLIN) != 0) {
        uint8_t byte = 0;
        if (::read(devFd_, &byte, 1) <= 0) break;
    }
}

int SileadDevice::callIoctl(unsigned long req, void* arg) {
    if (devFd_ < 0) return -1;
    return ioctlFn_(devFd_, req, arg);
}

bool SileadDevice::open() {
    if (devFd_ >= 0) {
        return openWakeChannel();
    }
    if (!openWakeChannel()) {
        return false;
    }
    const int fd = ::open(devPath_.c_str(), O_RDWR | O_NONBLOCK | O_CLOEXEC);
    if (fd < 0) {
        closeWakeChannel();
        return false;
    }
    devFd_ = fd;
    ownsDevFd_ = true;
    canceled_.store(false, std::memory_order_release);
    wakeHeld_.store(false, std::memory_order_release);
    return true;
}

void SileadDevice::close() {
    if (devFd_ >= 0) {
        if (wakeHeld_.load(std::memory_order_acquire)) {
            setWakeHold(false);
        }
        disableIrq();
        if (ownsDevFd_) {
            ::close(devFd_);
        }
        devFd_ = -1;
    }
    closeWakeChannel();
}

bool SileadDevice::reset() {
    return callIoctl(kSilfpIocReset, nullptr) == 0;
}

bool SileadDevice::hwReset(uint8_t ms) {
    char arg = static_cast<char>(ms);
    return callIoctl(kSilfpIocHwReset, &arg) == 0;
}

bool SileadDevice::enableIrq() {
    return callIoctl(kSilfpIocEnableIrqHal, nullptr) == 0;
}

bool SileadDevice::disableIrq() {
    return callIoctl(kSilfpIocDisableIrqHal, nullptr) == 0;
}

void SileadDevice::clearIrq() {
    if (devFd_ < 0) return;
    enableIrq();
    struct pollfd pfd{};
    pfd.fd = devFd_;
    pfd.events = POLLIN;
    (void)::poll(&pfd, 1, 4);
    disableIrq();
    drainDeviceEvents();
}

bool SileadDevice::getConfig(std::array<uint8_t, 48>& out) {
    out.fill(0);
    return callIoctl(kSilfpIocGetConfig, out.data()) == 0;
}

bool SileadDevice::getVersion(std::string& out) {
    char buf[16]{};
    if (callIoctl(kSilfpIocGetVersion, buf) != 0) {
        out.clear();
        return false;
    }
    buf[10] = '\0';
    out.assign(buf);
    return true;
}

bool SileadDevice::getScreenStatus(bool& screenOn) {
    char status = 0;
    if (callIoctl(kSilfpIocGetScreenStatus, &status) != 0) {
        return false;
    }
    screenOn = (status != 0);
    return true;
}

bool SileadDevice::setMode(uint8_t mode) {
    char arg = static_cast<char>(mode);
    return callIoctl(kSilfpIocSetMode, &arg) == 0;
}

bool SileadDevice::setWakeHold(bool hold) {
    char arg = hold ? 1 : 0;
    if (callIoctl(kSilfpIocWakeHold, &arg) != 0) {
        if (!hold) {
            wakeHeld_.store(false, std::memory_order_release);
        }
        return false;
    }
    wakeHeld_.store(hold, std::memory_order_release);
    return true;
}

DeviceWaitResult SileadDevice::waitEvent(int timeoutMs, uint8_t& outEvent) {
    outEvent = 0;
    if (devFd_ < 0 || wakeReadFd_ < 0) {
        return DeviceWaitResult::kError;
    }
    if (canceled_.load(std::memory_order_acquire)) {
        drainWakeChannel();
        return DeviceWaitResult::kCanceled;
    }

    struct pollfd pfds[2]{};
    pfds[0].fd = wakeReadFd_;
    pfds[0].events = POLLIN;
    pfds[1].fd = devFd_;
    pfds[1].events = POLLIN;

    while (true) {
        const int rc = ::poll(pfds, 2, timeoutMs);
        if (rc < 0) {
            if (errno == EINTR) continue;
            return DeviceWaitResult::kError;
        }
        if (rc == 0) {
            return DeviceWaitResult::kTimeout;
        }
        if ((pfds[0].revents & POLLIN) != 0 || canceled_.load(std::memory_order_acquire)) {
            drainWakeChannel();
            return DeviceWaitResult::kCanceled;
        }
        if ((pfds[1].revents & (POLLERR | POLLHUP | POLLNVAL)) != 0) {
            return DeviceWaitResult::kError;
        }
        if ((pfds[1].revents & POLLIN) != 0) {
            uint8_t byte = 0;
            const ssize_t n = ::read(devFd_, &byte, 1);
            if (n == 1) {
                outEvent = byte;
                return DeviceWaitResult::kEvent;
            }
            if (n < 0 && (errno == EINTR || errno == EAGAIN || errno == EWOULDBLOCK)) {
                continue;
            }
            return DeviceWaitResult::kError;
        }
    }
}

void SileadDevice::signalCancel() {
    canceled_.store(true, std::memory_order_release);
    if (wakeWriteFd_ >= 0) {
        const uint64_t one = 1;
        const ssize_t written = ::write(wakeWriteFd_, &one, sizeof(one));
        (void)written;
    }
}

void SileadDevice::resetCancel() {
    canceled_.store(false, std::memory_order_release);
    drainWakeChannel();
}

bool SileadDevice::isCharging() {
    const int fd = ::open(batteryStatusPath_.c_str(), O_RDONLY | O_CLOEXEC);
    if (fd < 0) return false;
    char buf[9]{};
    const ssize_t n = ::read(fd, buf, 8);
    ::close(fd);
    if (n < 8) return false;
    return std::memcmp(buf, "Charging", 8) == 0;
}

}
