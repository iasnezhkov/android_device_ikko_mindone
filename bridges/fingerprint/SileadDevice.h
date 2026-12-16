/*
 * SPDX-FileCopyrightText: 2026 The LineageOS Project
 * SPDX-License-Identifier: Apache-2.0
 */
#pragma once

#include <array>
#include <atomic>
#include <cstdint>
#include <functional>
#include <string>

#ifdef __linux__
#include <linux/ioctl.h>
#endif

namespace mindone {

inline constexpr unsigned long kSilfpIocReset = 0x00007302ul;
inline constexpr unsigned long kSilfpIocHwReset = 0x4001730aul;
inline constexpr unsigned long kSilfpIocEnableIrqHal = 0x0000730bul;
inline constexpr unsigned long kSilfpIocDisableIrqHal = 0x0000730cul;
inline constexpr unsigned long kSilfpIocGetConfig = 0x80307310ul;
inline constexpr unsigned long kSilfpIocGetScreenStatus = 0x80017314ul;
inline constexpr unsigned long kSilfpIocGetVersion = 0x800a7315ul;
inline constexpr unsigned long kSilfpIocSetMode = 0xc001731aul;
inline constexpr unsigned long kSilfpIocWakeHold = 0x4001731bul;

#ifdef __linux__
static_assert(kSilfpIocReset == _IO('s', 2));
static_assert(kSilfpIocHwReset == _IOW('s', 10, char));
static_assert(kSilfpIocEnableIrqHal == _IO('s', 11));
static_assert(kSilfpIocDisableIrqHal == _IO('s', 12));
static_assert(kSilfpIocGetConfig == _IOR('s', 16, char[48]));
static_assert(kSilfpIocGetScreenStatus == _IOR('s', 20, char));
static_assert(kSilfpIocGetVersion == _IOR('s', 21, char[10]));
static_assert(kSilfpIocSetMode == _IOWR('s', 26, char));
static_assert(kSilfpIocWakeHold == _IOW('s', 27, char));
#endif

inline constexpr uint8_t kSilfpEventIrq = 1u;
inline constexpr uint8_t kSilfpEventScreenOff = 2u;
inline constexpr uint8_t kSilfpEventScreenOn = 3u;
inline constexpr uint8_t kSilfpEventTouchDown = 6u;
inline constexpr uint8_t kSilfpEventTouchUp = 7u;

enum class DeviceWaitResult {
    kEvent,
    kCanceled,
    kTimeout,
    kError,
};

class ISileadDevice {
  public:
    virtual ~ISileadDevice() = default;
    virtual bool open() = 0;
    virtual void close() = 0;
    virtual bool isOpen() const = 0;
    virtual bool reset() = 0;
    virtual bool hwReset(uint8_t ms) = 0;
    virtual bool enableIrq() = 0;
    virtual bool disableIrq() = 0;
    virtual void clearIrq() = 0;
    virtual bool getConfig(std::array<uint8_t, 48>& out) = 0;
    virtual bool getVersion(std::string& out) = 0;
    virtual bool getScreenStatus(bool& screenOn) = 0;
    virtual bool setMode(uint8_t mode) = 0;
    virtual bool setWakeHold(bool hold) = 0;
    virtual DeviceWaitResult waitEvent(int timeoutMs, uint8_t& outEvent) = 0;
    virtual void signalCancel() = 0;
    virtual void resetCancel() = 0;
    virtual bool isCharging() = 0;
};

class ScopedWakeHold {
  public:
    explicit ScopedWakeHold(ISileadDevice& dev) : dev_(dev) {
        held_ = dev_.setWakeHold(true);
    }
    ~ScopedWakeHold() { release(); }

    ScopedWakeHold(const ScopedWakeHold&) = delete;
    ScopedWakeHold& operator=(const ScopedWakeHold&) = delete;

    void release() {
        if (held_) {
            dev_.setWakeHold(false);
            held_ = false;
        }
    }

  private:
    ISileadDevice& dev_;
    bool held_ = false;
};

class SileadDevice : public ISileadDevice {
  public:
    using IoctlFn = std::function<int(int, unsigned long, void*)>;

    explicit SileadDevice(
            std::string devPath = "/dev/silead_fp",
            std::string batteryStatusPath = "/sys/class/power_supply/battery/status");
    SileadDevice(int preopenedFd, IoctlFn ioctlFn,
                 std::string batteryStatusPath = "/sys/class/power_supply/battery/status");
    ~SileadDevice() override;

    SileadDevice(const SileadDevice&) = delete;
    SileadDevice& operator=(const SileadDevice&) = delete;

    bool open() override;
    void close() override;
    bool isOpen() const override { return devFd_ >= 0; }
    bool reset() override;
    bool hwReset(uint8_t ms) override;
    bool enableIrq() override;
    bool disableIrq() override;
    void clearIrq() override;
    bool getConfig(std::array<uint8_t, 48>& out) override;
    bool getVersion(std::string& out) override;
    bool getScreenStatus(bool& screenOn) override;
    bool setMode(uint8_t mode) override;
    bool setWakeHold(bool hold) override;
    DeviceWaitResult waitEvent(int timeoutMs, uint8_t& outEvent) override;
    void signalCancel() override;
    void resetCancel() override;
    bool isCharging() override;

    bool wakeHeld() const { return wakeHeld_.load(std::memory_order_acquire); }

  private:
    bool openWakeChannel();
    void closeWakeChannel();
    void drainWakeChannel();
    void drainDeviceEvents();
    int callIoctl(unsigned long req, void* arg);

    std::string devPath_;
    std::string batteryStatusPath_;
    IoctlFn ioctlFn_;
    int devFd_ = -1;
    bool ownsDevFd_ = true;
    int wakeReadFd_ = -1;
    int wakeWriteFd_ = -1;
    std::atomic<bool> canceled_{false};
    std::atomic<bool> wakeHeld_{false};
};

}
