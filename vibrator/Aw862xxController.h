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
#include <vector>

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

enum class Aw862xxPrimitive {
    Noop,
    Click,
    Thud,
    Spin,
    QuickRise,
    SlowRise,
    QuickFall,
    LightTick,
    LowTick,
};

struct Aw862xxCompositeStep {
    Aw862xxPrimitive primitive = Aw862xxPrimitive::Noop;
    float scale = 0.0f;
    int32_t delayMs = 0;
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

    static constexpr int32_t kMaxCompositionDelayMs = 1000;
    static constexpr int32_t kMaxCompositionSize = 64;

    static std::optional<uint8_t> amplitudeToGain(float amplitude);
    static std::optional<int32_t> primitiveDurationMs(Aw862xxPrimitive primitive);

    bool isAvailable() const;
    Aw862xxStatus setAmplitude(float amplitude);
    Aw862xxStatus on(int32_t timeoutMs, std::function<void()> onComplete);
    Aw862xxStatus off();
    Aw862xxStatus perform(Aw862xxEffect effect,
                          Aw862xxStrength strength,
                          std::function<void()> onComplete,
                          int32_t* outDurationMs);
    Aw862xxStatus compose(const std::vector<Aw862xxCompositeStep>& steps,
                          std::function<void()> onComplete);

private:
    struct ScheduledStep {
        int32_t delayMs = 0;
        bool play = false;
        uint8_t gain = 0x80;
        int32_t driverDurationMs = 0;
        int32_t durationMs = 0;
    };

    struct PendingTask {
        uint64_t generation = 0;
        std::vector<ScheduledStep> steps;
        std::function<void()> onComplete;
    };

    struct PrimitiveSpec {
        int32_t driverDurationMs;
        int32_t reportDurationMs;
        uint8_t maxGain;
        bool isNoop;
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
    static std::optional<PrimitiveSpec> lookupPrimitive(Aw862xxPrimitive primitive);
    static std::optional<uint8_t> scaleToGain(float scale, uint8_t maxGain);
    static std::optional<uint8_t> selectStrengthGain(const EffectSpec& spec,
                                                     Aw862xxStrength strength);
    bool writeSysfsString(const std::string& filename, const std::string& value) const;
    bool writeSysfsFd(int& fd, bool& isRegular, const char* filename,
                      const std::string& value) const;
    void closeSysfsFds() const;
    bool probeSysfsWritable() const;
    bool ensureAvailableLocked() const;
    bool triggerWaveform(uint8_t gain, int32_t driverDurationMs) const;
    void workerLoop();

    std::string mSysfsDir;
    int32_t mDoubleClickGapMs;
    int32_t mDoubleClickTailMs;
    mutable bool mAvailable = false;
    mutable int mGainFd = -1;
    mutable int mDurationFd = -1;
    mutable int mActivateFd = -1;
    mutable bool mGainIsReg = false;
    mutable bool mDurationIsReg = false;
    mutable bool mActivateIsReg = false;

    mutable std::mutex mMutex;
    std::condition_variable mCv;
    uint8_t mUserGain = 0x80;
    uint64_t mGeneration = 0;
    bool mStopping = false;
    std::optional<PendingTask> mPending;
    std::thread mWorker;
};

}
