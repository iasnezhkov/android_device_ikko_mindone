/*
 * Copyright (C) 2026 The LineageOS Project
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include "Aw862xxController.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <fstream>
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
    const std::string activatePath = mSysfsDir + "/activate";
    const std::string durationPath = mSysfsDir + "/duration";
    mAvailable = (::access(activatePath.c_str(), W_OK) == 0) &&
                 (::access(durationPath.c_str(), W_OK) == 0);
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
}

std::optional<uint8_t> Aw862xxController::amplitudeToGain(float amplitude) {
    if (std::isnan(amplitude) || amplitude <= 0.0f || amplitude > 1.0f) {
        return std::nullopt;
    }
    const long scaled = std::lround(static_cast<double>(amplitude) * kMaxGain);
    const long clamped = std::clamp<long>(scaled, kMinGain, kMaxGain);
    return static_cast<uint8_t>(clamped);
}

bool Aw862xxController::isAvailable() const {
    return mAvailable;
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

bool Aw862xxController::writeSysfsString(const std::string& filename,
                                         const std::string& value) const {
    std::ofstream out(mSysfsDir + "/" + filename);
    if (!out.is_open()) {
        return false;
    }
    out << value;
    out.flush();
    return out.good();
}

bool Aw862xxController::triggerWaveform(uint8_t gain, int32_t driverDurationMs) const {
    (void)writeSysfsString("gain", formatHexGain(gain));
    if (!writeSysfsString("duration", std::to_string(driverDurationMs))) {
        return false;
    }
    return writeSysfsString("activate", "1");
}

Aw862xxStatus Aw862xxController::setAmplitude(float amplitude) {
    if (!mAvailable) {
        return Aw862xxStatus::Unavailable;
    }
    const auto gain = amplitudeToGain(amplitude);
    if (!gain.has_value()) {
        return Aw862xxStatus::InvalidArgument;
    }
    std::lock_guard<std::mutex> lock(mMutex);
    mUserGain = *gain;
    if (!writeSysfsString("gain", formatHexGain(mUserGain))) {
        return Aw862xxStatus::IoError;
    }
    return Aw862xxStatus::Ok;
}

Aw862xxStatus Aw862xxController::on(int32_t timeoutMs, std::function<void()> onComplete) {
    if (!mAvailable) {
        return Aw862xxStatus::Unavailable;
    }
    if (timeoutMs <= 0) {
        return Aw862xxStatus::InvalidArgument;
    }
    std::unique_lock<std::mutex> lock(mMutex);
    const uint64_t gen = ++mGeneration;
    mPending.reset();
    if (!triggerWaveform(mUserGain, timeoutMs)) {
        return Aw862xxStatus::IoError;
    }
    if (onComplete) {
        PendingTask task;
        task.generation = gen;
        task.hasSecondPulse = false;
        task.firstWaitMs = timeoutMs;
        task.onComplete = std::move(onComplete);
        mPending = std::move(task);
    }
    lock.unlock();
    mCv.notify_all();
    return Aw862xxStatus::Ok;
}

Aw862xxStatus Aw862xxController::off() {
    if (!mAvailable) {
        return Aw862xxStatus::Unavailable;
    }
    std::unique_lock<std::mutex> lock(mMutex);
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
    if (!mAvailable) {
        return Aw862xxStatus::Unavailable;
    }
    const auto spec = lookupEffect(effect);
    if (!spec.has_value()) {
        return Aw862xxStatus::Unsupported;
    }
    const auto gain = selectStrengthGain(*spec, strength);
    if (!gain.has_value()) {
        return Aw862xxStatus::Unsupported;
    }
    const int32_t reportMs = spec->isDouble ? (mDoubleClickGapMs + mDoubleClickTailMs)
                                            : spec->reportDurationMs;

    std::unique_lock<std::mutex> lock(mMutex);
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
        task.hasSecondPulse = spec->isDouble;
        task.secondPulseGain = *gain;
        task.secondPulseDriverMs = spec->driverDurationMs;
        task.firstWaitMs = spec->isDouble ? mDoubleClickGapMs : reportMs;
        task.secondWaitMs = spec->isDouble ? mDoubleClickTailMs : 0;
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

        const auto firstDeadline = std::chrono::steady_clock::now() +
                                   std::chrono::milliseconds(task.firstWaitMs);
        const bool cancelledFirst = mCv.wait_until(lock, firstDeadline, [this, &task] {
            return mStopping || mGeneration != task.generation;
        });
        if (cancelledFirst) {
            continue;
        }

        if (task.hasSecondPulse) {
            (void)triggerWaveform(task.secondPulseGain, task.secondPulseDriverMs);
            const auto secondDeadline = std::chrono::steady_clock::now() +
                                        std::chrono::milliseconds(task.secondWaitMs);
            const bool cancelledSecond = mCv.wait_until(lock, secondDeadline, [this, &task] {
                return mStopping || mGeneration != task.generation;
            });
            if (cancelledSecond) {
                continue;
            }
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
