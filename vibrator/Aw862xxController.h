/*
 * Copyright (C) 2026 The LineageOS Project
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#pragma once

#include <condition_variable>
#include <cstdint>
#include <functional>
#include <mutex>
#include <optional>
#include <string>
#include <thread>

namespace mindone::vibrator {

enum class Aw862xxEffect {
    Click,
    DoubleClick,
    Tick,
    Thud,
    Pop,
    HeavyClick,
    TextureTick,
};

enum class Aw862xxStrength {
    Light,
    Medium,
    Strong,
};

enum class Aw862xxStatus {
    Ok,
    InvalidArgument,
    Unsupported,
    Unavailable,
    IoError,
};

class Aw862xxController {
public:
    explicit Aw862xxController(std::string sysfsDir = "/sys/class/leds/vibrator",
                               int32_t doubleClickGapMs = 60,
                               int32_t doubleClickTailMs = 25);
    ~Aw862xxController();

    Aw862xxController(const Aw862xxController&) = delete;
    Aw862xxController& operator=(const Aw862xxController&) = delete;

    static std::optional<uint8_t> amplitudeToGain(float amplitude);

    bool isAvailable() const;
    Aw862xxStatus setAmplitude(float amplitude);
    Aw862xxStatus on(int32_t timeoutMs, std::function<void()> onComplete);
    Aw862xxStatus off();
    Aw862xxStatus perform(Aw862xxEffect effect,
                          Aw862xxStrength strength,
                          std::function<void()> onComplete,
                          int32_t* outDurationMs);

private:
    struct PendingTask {
        uint64_t generation = 0;
        bool hasSecondPulse = false;
        uint8_t secondPulseGain = 0x80;
        int32_t secondPulseDriverMs = 0;
        int32_t firstWaitMs = 0;
        int32_t secondWaitMs = 0;
        std::function<void()> onComplete;
    };

    struct EffectSpec {
        int32_t driverDurationMs;
        int32_t reportDurationMs;
        uint8_t gainLight;
        uint8_t gainMedium;
        uint8_t gainStrong;
        bool isDouble;
    };

    static std::optional<EffectSpec> lookupEffect(Aw862xxEffect effect);
    static std::optional<uint8_t> selectStrengthGain(const EffectSpec& spec,
                                                     Aw862xxStrength strength);
    bool writeSysfsString(const std::string& filename, const std::string& value) const;
    bool triggerWaveform(uint8_t gain, int32_t driverDurationMs) const;
    void workerLoop();

    std::string mSysfsDir;
    int32_t mDoubleClickGapMs;
    int32_t mDoubleClickTailMs;
    bool mAvailable = false;

    mutable std::mutex mMutex;
    std::condition_variable mCv;
    uint8_t mUserGain = 0x80;
    uint64_t mGeneration = 0;
    bool mStopping = false;
    std::optional<PendingTask> mPending;
    std::thread mWorker;
};

}
