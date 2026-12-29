/*
 * Copyright (C) 2026 The LineageOS Project
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include "Aw862xxController.h"

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <fcntl.h>
#include <sys/stat.h>
#if defined(__linux__)
#include <sys/vfs.h>
#endif
#include <unistd.h>

namespace mindone::vibrator {

namespace {

constexpr uint8_t kMinGain = 0x01;
constexpr uint8_t kMaxGain = 0x80;
constexpr int32_t kWave1DriverMs = 35;
constexpr int32_t kWave2DriverMs = 25;
constexpr int32_t kWave3DriverMs = 10;

std::string formatHexGain(uint8_t gain) {
    char buf[16];
    std::snprintf(buf, sizeof(buf), "0x%02x", gain);
    return std::string(buf);
}

}

Aw862xxController::Aw862xxController(std::string sysfsDir,
                                     int32_t doubleClickGapMs,
                                     int32_t doubleClickTailMs)
    : mSysfsDir(std::move(sysfsDir)),
      mDoubleClickGapMs(std::max<int32_t>(1, doubleClickGapMs)),
      mDoubleClickTailMs(std::max<int32_t>(1, doubleClickTailMs)) {
    mAvailable = probeSysfsWritable();
    mWorker = std::thread(&Aw862xxController::workerLoop, this);
}

Aw862xxController::~Aw862xxController() {
    {
        std::lock_guard<std::mutex> lock(mMutex);
        mStopping = true;
        ++mGeneration;
        mPending.reset();
    }
    mCv.notify_all();
    if (mWorker.joinable()) {
        mWorker.join();
    }
    closeSysfsFds();
}

std::optional<uint8_t> Aw862xxController::amplitudeToGain(float amplitude) {
    if (std::isnan(amplitude) || amplitude <= 0.0f || amplitude > 1.0f) {
        return std::nullopt;
    }
    const long scaled = std::lround(static_cast<double>(amplitude) * kMaxGain);
    const long clamped = std::clamp<long>(scaled, kMinGain, kMaxGain);
    return static_cast<uint8_t>(clamped);
}

std::optional<Aw862xxController::PrimitiveSpec> Aw862xxController::lookupPrimitive(
        Aw862xxPrimitive primitive) {
    switch (primitive) {
        case Aw862xxPrimitive::Noop:
            return PrimitiveSpec{0, 0, 0, true};
        case Aw862xxPrimitive::Click:
            return PrimitiveSpec{kWave1DriverMs, 15, 0x80, false};
        case Aw862xxPrimitive::Thud:
            return PrimitiveSpec{kWave2DriverMs, 20, 0x80, false};
        case Aw862xxPrimitive::Spin:
            return PrimitiveSpec{kWave2DriverMs, 25, 0x78, false};
        case Aw862xxPrimitive::QuickRise:
            return PrimitiveSpec{kWave1DriverMs, 25, 0x78, false};
        case Aw862xxPrimitive::SlowRise:
            return PrimitiveSpec{kWave1DriverMs, 50, 0x60, false};
        case Aw862xxPrimitive::QuickFall:
            return PrimitiveSpec{kWave3DriverMs, 15, 0x68, false};
        case Aw862xxPrimitive::LightTick:
            return PrimitiveSpec{kWave3DriverMs, 10, 0x70, false};
        case Aw862xxPrimitive::LowTick:
            return PrimitiveSpec{kWave3DriverMs, 10, 0x48, false};
    }
    return std::nullopt;
}

std::optional<int32_t> Aw862xxController::primitiveDurationMs(Aw862xxPrimitive primitive) {
    const auto spec = lookupPrimitive(primitive);
    if (!spec.has_value()) {
        return std::nullopt;
    }
    return spec->reportDurationMs;
}

std::optional<uint8_t> Aw862xxController::scaleToGain(float scale, uint8_t maxGain) {
    if (std::isnan(scale) || scale < 0.0f || scale > 1.0f) {
        return std::nullopt;
    }
    if (scale == 0.0f) {
        return static_cast<uint8_t>(0);
    }
    const long scaled = std::lround(static_cast<double>(scale) * maxGain);
    const long clamped = std::clamp<long>(scaled, kMinGain, static_cast<long>(maxGain));
    return static_cast<uint8_t>(clamped);
}

bool Aw862xxController::probeSysfsWritable() const {
    const std::string activatePath = mSysfsDir + "/activate";
    const std::string durationPath = mSysfsDir + "/duration";
    return (::access(activatePath.c_str(), W_OK) == 0) &&
           (::access(durationPath.c_str(), W_OK) == 0);
}

bool Aw862xxController::ensureAvailableLocked() const {
    if (!mAvailable && probeSysfsWritable()) {
        mAvailable = true;
    }
    return mAvailable;
}

bool Aw862xxController::isAvailable() const {
    std::lock_guard<std::mutex> lock(mMutex);
    return ensureAvailableLocked();
}

std::optional<Aw862xxController::EffectSpec> Aw862xxController::lookupEffect(
        Aw862xxEffect effect) {
    switch (effect) {
        case Aw862xxEffect::TextureTick:
            return EffectSpec{kWave3DriverMs, 10, 0x30, 0x48, 0x60, false};
        case Aw862xxEffect::Tick:
            return EffectSpec{kWave3DriverMs, 10, 0x40, 0x60, 0x80, false};
        case Aw862xxEffect::Click:
            return EffectSpec{kWave1DriverMs, 15, 0x48, 0x68, 0x80, false};
        case Aw862xxEffect::Pop:
            return EffectSpec{kWave1DriverMs, 15, 0x40, 0x60, 0x78, false};
        case Aw862xxEffect::Thud:
            return EffectSpec{kWave2DriverMs, 20, 0x50, 0x6C, 0x80, false};
        case Aw862xxEffect::HeavyClick:
            return EffectSpec{kWave2DriverMs, 20, 0x58, 0x70, 0x80, false};
        case Aw862xxEffect::DoubleClick:
            return EffectSpec{kWave1DriverMs, 85, 0x48, 0x68, 0x80, true};
    }
    return std::nullopt;
}

std::optional<uint8_t> Aw862xxController::selectStrengthGain(const EffectSpec& spec,
                                                             Aw862xxStrength strength) {
    switch (strength) {
        case Aw862xxStrength::Light:
            return spec.gainLight;
        case Aw862xxStrength::Medium:
            return spec.gainMedium;
        case Aw862xxStrength::Strong:
            return spec.gainStrong;
    }
    return std::nullopt;
}

void Aw862xxController::closeSysfsFds() const {
    if (mGainFd >= 0) {
        ::close(mGainFd);
        mGainFd = -1;
    }
    if (mDurationFd >= 0) {
        ::close(mDurationFd);
        mDurationFd = -1;
    }
    if (mActivateFd >= 0) {
        ::close(mActivateFd);
        mActivateFd = -1;
    }
}

bool Aw862xxController::writeSysfsFd(int& fd, bool& isRegular, const char* filename,
                                     const std::string& value) const {
    for (int attempt = 0; attempt < 2; ++attempt) {
        if (fd < 0) {
            const std::string path = mSysfsDir + "/" + filename;
            fd = ::open(path.c_str(), O_WRONLY | O_CLOEXEC);
            if (fd < 0) {
                return false;
            }
            struct stat st{};
            isRegular = (::fstat(fd, &st) == 0 && S_ISREG(st.st_mode));
#if defined(__linux__)
            if (isRegular) {
                struct statfs sfs{};
                if (::fstatfs(fd, &sfs) == 0 &&
                    static_cast<unsigned long>(sfs.f_type) == 0x62656572UL) {
                    isRegular = false;
                }
            }
#endif
        }
        if (isRegular) {
            (void)::ftruncate(fd, 0);
        }
        ssize_t written = -1;
        do {
            written = ::pwrite(fd, value.data(), value.size(), 0);
        } while (written < 0 && errno == EINTR);
        if (written == static_cast<ssize_t>(value.size())) {
            return true;
        }
        ::close(fd);
        fd = -1;
    }
    return false;
}

bool Aw862xxController::writeSysfsString(const std::string& filename,
                                         const std::string& value) const {
    if (filename == "gain") {
        return writeSysfsFd(mGainFd, mGainIsReg, "gain", value);
    }
    if (filename == "duration") {
        return writeSysfsFd(mDurationFd, mDurationIsReg, "duration", value);
    }
    if (filename == "activate") {
        return writeSysfsFd(mActivateFd, mActivateIsReg, "activate", value);
    }
    int fd = -1;
    bool isReg = false;
    const bool ok = writeSysfsFd(fd, isReg, filename.c_str(), value);
    if (fd >= 0) {
        ::close(fd);
    }
    return ok;
}

bool Aw862xxController::triggerWaveform(uint8_t gain, int32_t driverDurationMs) const {
    (void)writeSysfsString("gain", formatHexGain(gain));
    if (!writeSysfsString("duration", std::to_string(driverDurationMs))) {
        return false;
    }
    return writeSysfsString("activate", "1");
}

Aw862xxStatus Aw862xxController::setAmplitude(float amplitude) {
    const auto gain = amplitudeToGain(amplitude);
    if (!gain.has_value()) {
        std::lock_guard<std::mutex> lock(mMutex);
        return ensureAvailableLocked() ? Aw862xxStatus::InvalidArgument
                                       : Aw862xxStatus::Unavailable;
    }
    std::lock_guard<std::mutex> lock(mMutex);
    if (!ensureAvailableLocked()) {
        return Aw862xxStatus::Unavailable;
    }
    mUserGain = *gain;
    if (!writeSysfsString("gain", formatHexGain(mUserGain))) {
        return Aw862xxStatus::IoError;
    }
    return Aw862xxStatus::Ok;
}

Aw862xxStatus Aw862xxController::on(int32_t timeoutMs, std::function<void()> onComplete) {
    std::unique_lock<std::mutex> lock(mMutex);
    if (!ensureAvailableLocked()) {
        return Aw862xxStatus::Unavailable;
    }
    if (timeoutMs <= 0) {
        return Aw862xxStatus::InvalidArgument;
    }
    const uint64_t gen = ++mGeneration;
    mPending.reset();
    if (!triggerWaveform(mUserGain, timeoutMs)) {
        return Aw862xxStatus::IoError;
    }
    if (onComplete) {
        PendingTask task;
        task.generation = gen;
        task.steps.push_back(ScheduledStep{timeoutMs, false, 0, 0, 0});
        task.onComplete = std::move(onComplete);
        mPending = std::move(task);
    }
    lock.unlock();
    mCv.notify_all();
    return Aw862xxStatus::Ok;
}

Aw862xxStatus Aw862xxController::off() {
    std::unique_lock<std::mutex> lock(mMutex);
    if (!ensureAvailableLocked()) {
        return Aw862xxStatus::Unavailable;
    }
    ++mGeneration;
    mPending.reset();
    const bool ok = writeSysfsString("activate", "0");
    lock.unlock();
    mCv.notify_all();
    return ok ? Aw862xxStatus::Ok : Aw862xxStatus::IoError;
}

Aw862xxStatus Aw862xxController::perform(Aw862xxEffect effect,
                                         Aw862xxStrength strength,
                                         std::function<void()> onComplete,
                                         int32_t* outDurationMs) {
    const auto spec = lookupEffect(effect);
    const auto gain = spec.has_value() ? selectStrengthGain(*spec, strength) : std::nullopt;

    std::unique_lock<std::mutex> lock(mMutex);
    if (!ensureAvailableLocked()) {
        return Aw862xxStatus::Unavailable;
    }
    if (!spec.has_value() || !gain.has_value()) {
        return Aw862xxStatus::Unsupported;
    }
    const int32_t reportMs = spec->isDouble ? (mDoubleClickGapMs + mDoubleClickTailMs)
                                            : spec->reportDurationMs;

    const uint64_t gen = ++mGeneration;
    mPending.reset();
    if (!triggerWaveform(*gain, spec->driverDurationMs)) {
        return Aw862xxStatus::IoError;
    }
    if (outDurationMs != nullptr) {
        *outDurationMs = reportMs;
    }
    if (spec->isDouble || onComplete) {
        PendingTask task;
        task.generation = gen;
        if (spec->isDouble) {
            task.steps.push_back(ScheduledStep{
                    mDoubleClickGapMs, true, *gain, spec->driverDurationMs, mDoubleClickTailMs});
        } else {
            task.steps.push_back(ScheduledStep{reportMs, false, 0, 0, 0});
        }
        task.onComplete = std::move(onComplete);
        mPending = std::move(task);
    }
    lock.unlock();
    mCv.notify_all();
    return Aw862xxStatus::Ok;
}

Aw862xxStatus Aw862xxController::compose(const std::vector<Aw862xxCompositeStep>& steps,
                                         std::function<void()> onComplete) {
    if (steps.empty() || steps.size() > static_cast<size_t>(kMaxCompositionSize)) {
        std::lock_guard<std::mutex> lock(mMutex);
        return ensureAvailableLocked() ? Aw862xxStatus::InvalidArgument
                                       : Aw862xxStatus::Unavailable;
    }
    std::vector<ScheduledStep> scheduled;
    scheduled.reserve(steps.size());
    for (const auto& step : steps) {
        if (step.delayMs < 0 || step.delayMs > kMaxCompositionDelayMs) {
            std::lock_guard<std::mutex> lock(mMutex);
            return ensureAvailableLocked() ? Aw862xxStatus::InvalidArgument
                                           : Aw862xxStatus::Unavailable;
        }
        const auto spec = lookupPrimitive(step.primitive);
        if (!spec.has_value()) {
            std::lock_guard<std::mutex> lock(mMutex);
            return ensureAvailableLocked() ? Aw862xxStatus::Unsupported
                                           : Aw862xxStatus::Unavailable;
        }
        const auto gain = scaleToGain(step.scale, spec->maxGain);
        if (!gain.has_value()) {
            std::lock_guard<std::mutex> lock(mMutex);
            return ensureAvailableLocked() ? Aw862xxStatus::InvalidArgument
                                           : Aw862xxStatus::Unavailable;
        }
        const bool play = !spec->isNoop && (*gain > 0);
        scheduled.push_back(ScheduledStep{
                step.delayMs, play, *gain, spec->driverDurationMs, spec->reportDurationMs});
    }

    std::unique_lock<std::mutex> lock(mMutex);
    if (!ensureAvailableLocked()) {
        return Aw862xxStatus::Unavailable;
    }
    const uint64_t gen = ++mGeneration;
    mPending.reset();

    size_t startIndex = 0;
    if (scheduled[0].delayMs == 0 && scheduled[0].play) {
        if (!triggerWaveform(scheduled[0].gain, scheduled[0].driverDurationMs)) {
            return Aw862xxStatus::IoError;
        }
        scheduled[0].play = false;
        scheduled[0].delayMs = scheduled[0].durationMs;
        scheduled[0].durationMs = 0;
        if (scheduled.size() == 1 && !onComplete) {
            startIndex = 1;
        }
    } else {
        if (!writeSysfsString("activate", "0")) {
            return Aw862xxStatus::IoError;
        }
    }

    if (startIndex < scheduled.size() || onComplete) {
        PendingTask task;
        task.generation = gen;
        for (size_t i = startIndex; i < scheduled.size(); ++i) {
            task.steps.push_back(scheduled[i]);
        }
        task.onComplete = std::move(onComplete);
        mPending = std::move(task);
    }
    lock.unlock();
    mCv.notify_all();
    return Aw862xxStatus::Ok;
}

void Aw862xxController::workerLoop() {
    std::unique_lock<std::mutex> lock(mMutex);
    while (!mStopping) {
        mCv.wait(lock, [this] { return mStopping || mPending.has_value(); });
        if (mStopping) {
            break;
        }
        PendingTask task = std::move(*mPending);
        mPending.reset();

        bool cancelled = false;
        for (const auto& step : task.steps) {
            if (step.delayMs > 0) {
                const auto deadline = std::chrono::steady_clock::now() +
                                      std::chrono::milliseconds(step.delayMs);
                cancelled = mCv.wait_until(lock, deadline, [this, &task] {
                    return mStopping || mGeneration != task.generation;
                });
                if (cancelled) {
                    break;
                }
            } else if (mStopping || mGeneration != task.generation) {
                cancelled = true;
                break;
            }

            if (step.play) {
                (void)triggerWaveform(step.gain, step.driverDurationMs);
            }

            if (step.durationMs > 0) {
                const auto deadline = std::chrono::steady_clock::now() +
                                      std::chrono::milliseconds(step.durationMs);
                cancelled = mCv.wait_until(lock, deadline, [this, &task] {
                    return mStopping || mGeneration != task.generation;
                });
                if (cancelled) {
                    break;
                }
            }
        }
        if (cancelled) {
            continue;
        }

        auto cb = std::move(task.onComplete);
        if (cb) {
            lock.unlock();
            cb();
            lock.lock();
        }
    }
}

}
