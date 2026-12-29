/*
 * SPDX-FileCopyrightText: 2026 The LineageOS Project
 * SPDX-License-Identifier: Apache-2.0
 */
#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cinttypes>
#include <condition_variable>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <memory>
#include <mutex>
#include <thread>
#include <unordered_map>
#include <utility>
#include <vector>

#define ALOGW(...) do {} while (0)
#define ALOGE(...) do {} while (0)
#define ALOGD(...) do {} while (0)
#define ALOGI(...) do {} while (0)

namespace mindone::hf {
constexpr int32_t SENSOR_TYPE_MAGNETIC_FIELD = 2;
constexpr int32_t SENSOR_TYPE_MAGNETIC_FIELD_UNCALIBRATED = 14;
constexpr int32_t SENSOR_TYPE_PROXIMITY = 8;
constexpr uint8_t SENSOR_TYPE_SENSOR_MAX = 78;
}

namespace android {
inline int64_t uptimeMillis() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(
                   std::chrono::steady_clock::now().time_since_epoch())
            .count();
}
namespace hardware {
struct EventFlag {
    std::mutex mu;
    std::condition_variable cv;
    uint32_t bits = 0;
    std::atomic<int> wakeCount{0};
    void wake(uint32_t mask) {
        {
            std::lock_guard<std::mutex> lock(mu);
            bits |= mask;
        }
        wakeCount.fetch_add(1, std::memory_order_acq_rel);
        cv.notify_all();
    }
    int wait(uint32_t mask, uint32_t* efState, int64_t timeoutNs, bool) {
        std::unique_lock<std::mutex> lock(mu);
        const bool ok = cv.wait_for(lock, std::chrono::nanoseconds(timeoutNs),
                                    [&] { return (bits & mask) != 0; });
        if (efState) *efState = ok ? (bits & mask) : 0;
        if (ok) bits &= ~mask;
        return ok ? 0 : -110;
    }
    static void deleteEventFlag(EventFlag** ptr) {
        delete *ptr;
        *ptr = nullptr;
    }
};
}
}

using ::android::hardware::EventFlag;

struct FakeWakeLockQueue {
    size_t availableToRead() const { return 0; }
    bool read(int32_t* out, size_t) {
        *out = 0;
        return false;
    }
};

struct ISensors {
    static constexpr uint32_t WAKE_LOCK_QUEUE_FLAG_BITS_DATA_WRITTEN = 1u << 0;
    static constexpr int32_t WAKE_LOCK_TIMEOUT_SECONDS = 1;
};

struct ISensorsCallback {};

static std::atomic<int> gWakeLockReleased{0};
inline int release_wake_lock(const char*) {
    gWakeLockReleased.fetch_add(1, std::memory_order_acq_rel);
    return 0;
}

inline void usleep(unsigned int) {}

struct FakeTouchProx {
    std::vector<bool> calls;
    bool setEnabled(bool en) {
        calls.push_back(en);
        return true;
    }
};

struct FakeHf {
    bool openFlag = true;
    struct Call {
        uint8_t handle;
        bool enabled;
        int64_t period;
        int64_t latency;
    };
    std::vector<Call> calls;
    bool isOpen() const { return openFlag; }
    bool setEnable(uint8_t h, bool en, int64_t p, int64_t l) {
        calls.push_back({h, en, p, l});
        return true;
    }
};

struct FakeDirectChannels {
    struct EffectiveRequest {
        bool active = false;
        int64_t minPeriodNs = 0;
    };
    std::unordered_map<int32_t, int64_t> activeDirect;
    int clearCalls = 0;
    EffectiveRequest effectiveRequest(int32_t h) const {
        auto it = activeDirect.find(h);
        if (it == activeDirect.end()) return {};
        return {true, it->second};
    }
    std::vector<int32_t> clearAllChannels() {
        ++clearCalls;
        std::vector<int32_t> handles;
        for (const auto& entry : activeDirect) handles.push_back(entry.first);
        activeDirect.clear();
        return handles;
    }
};

namespace mindone::sensors {

class Sensors {
  public:
    PRODUCTION_STATE

    struct DeathGuard {
        std::mutex mu;
        Sensors* self = nullptr;
        std::atomic<uint64_t> generation{0};
    };

    struct LinkCookie {
        std::shared_ptr<DeathGuard> guard;
        uint64_t generation = 0;
    };

    std::shared_ptr<DeathGuard> deathGuard_ = std::make_shared<DeathGuard>();
    void* linkedDeathCookie_ = nullptr;
    std::mutex mutex_;
    std::mutex writeLock_;
    std::mutex wakeLockLock_;
    std::unordered_map<int32_t, SensorState> state_;
    std::atomic<bool> stopReader_{false};
    std::atomic<bool> magActive_{false};
    std::atomic<bool> uncalMagActive_{false};
    std::array<std::atomic<bool>, ::mindone::hf::SENSOR_TYPE_SENSOR_MAX> normalActive_{};
    FakeDirectChannels directChannels_;
    std::atomic<bool> readWakeLockQueueRun_{false};
    std::thread wakeLockThread_;
    EventFlag* wakeLockQueueFlag_ = nullptr;
    std::unique_ptr<FakeWakeLockQueue> wakeLockQueue_;
    std::unique_ptr<int> eventQueue_;
    std::shared_ptr<ISensorsCallback> callback_;
    FakeHf hf_;
    FakeTouchProx touchProx_;
    bool hasTouchProximity_ = true;
    bool hasWakeLock_ = false;
    int32_t outstandingWakeUpEvents_ = 0;
    int stopReaderCalls = 0;
    static constexpr const char* kWakeLockName = "SensorsHAL_WAKEUP";

    Sensors() { deathGuard_->self = this; }
    ~Sensors() {
        {
            std::lock_guard<std::mutex> guard(deathGuard_->mu);
            deathGuard_->self = nullptr;
        }
        std::lock_guard<std::mutex> lock(mutex_);
        stopWakeLockThreadLocked();
        deactivateAllSensorsLocked();
    }

    bool isTouchProximityHandle(int32_t h) const {
        return hasTouchProximity_ && h == ::mindone::hf::SENSOR_TYPE_PROXIMITY;
    }
    void stopReaderLocked() {
        ++stopReaderCalls;
        stopWakeLockThreadLocked();
    }
    void updateWakeLock(int32_t, int32_t) {}

    bool enableSensorLocked(int32_t handle, bool nextActive, int64_t nextPeriodNs,
                            int64_t nextLatencyNs);
    void deactivateAllSensorsLocked();
    void onOneShotTriggered(int32_t handle);
    void stopWakeLockThreadLocked();
    void readWakeLockFMQ();
    void onClientDied(uint64_t generation);
    static void onCallbackBinderDied(void* cookie);
    static void onCallbackBinderUnlinked(void* cookie);
};

PRODUCTION_METHODS

}

static void expect(bool cond, const char* msg) {
    if (!cond) {
        std::fprintf(stderr, "FAIL: %s\n", msg);
        std::exit(1);
    }
}

int main() {
    using mindone::sensors::Sensors;

    {
        Sensors s;
        s.state_[1] = {true, 10000000, 0};
        s.state_[::mindone::hf::SENSOR_TYPE_MAGNETIC_FIELD] = {true, 20000000, 0};
        s.state_[::mindone::hf::SENSOR_TYPE_MAGNETIC_FIELD_UNCALIBRATED] = {true, 20000000, 0};
        s.state_[::mindone::hf::SENSOR_TYPE_PROXIMITY] = {true, 200000000, 0};
        s.directChannels_.activeDirect[4] = 5000000;
        s.magActive_.store(true);
        s.uncalMagActive_.store(true);
        s.normalActive_[1].store(true);

        {
            std::lock_guard<std::mutex> lock(s.mutex_);
            s.deactivateAllSensorsLocked();
        }
        expect(s.state_.empty(), "state cleared after deactivateAllSensorsLocked");
        expect(s.directChannels_.clearCalls >= 1 && s.directChannels_.activeDirect.empty(),
               "direct channels cleared after deactivateAllSensorsLocked");
        expect(!s.normalActive_[1].load(), "normalActive cleared");
        expect(!s.magActive_.load() && !s.uncalMagActive_.load(), "mag flags cleared");
        expect(s.touchProx_.calls.size() == 1 && !s.touchProx_.calls[0], "proximity disabled");

        bool accelDisabled = false;
        bool gyroDirectDisabled = false;
        bool magDisabled = false;
        bool uncalDisabled = false;
        for (const auto& c : s.hf_.calls) {
            if (c.handle == 1 && !c.enabled) accelDisabled = true;
            if (c.handle == 4 && !c.enabled) gyroDirectDisabled = true;
            if (c.handle == ::mindone::hf::SENSOR_TYPE_MAGNETIC_FIELD && !c.enabled) {
                magDisabled = true;
            }
            if (c.handle == ::mindone::hf::SENSOR_TYPE_MAGNETIC_FIELD_UNCALIBRATED && !c.enabled) {
                uncalDisabled = true;
            }
        }
        expect(accelDisabled, "accel disabled");
        expect(gyroDirectDisabled, "direct-only gyro disabled on teardown");
        expect(uncalDisabled, "uncal mag disabled");
        expect(magDisabled, "raw mag disabled even when both mag and uncal mag were active");
    }

    {
        Sensors s;
        s.wakeLockQueue_ = std::make_unique<FakeWakeLockQueue>();
        s.wakeLockQueueFlag_ = new EventFlag();
        s.hasWakeLock_ = true;
        s.outstandingWakeUpEvents_ = 3;
        s.readWakeLockQueueRun_.store(true);
        s.wakeLockThread_ = std::thread(&Sensors::readWakeLockFMQ, &s);
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
        const auto t0 = std::chrono::steady_clock::now();
        {
            std::lock_guard<std::mutex> lock(s.mutex_);
            s.stopWakeLockThreadLocked();
        }
        const auto elapsedMs = std::chrono::duration_cast<std::chrono::milliseconds>(
                                       std::chrono::steady_clock::now() - t0)
                                       .count();
        expect(elapsedMs < 500, "stopWakeLockThreadLocked wakes immediately without 5s stall");
        expect(s.wakeLockQueueFlag_ == nullptr, "wakeLockQueueFlag deleted");
        expect(!s.hasWakeLock_ && s.outstandingWakeUpEvents_ == 0, "wake lock released on stop");
    }

    {
        Sensors s;
        s.deathGuard_->generation.store(2, std::memory_order_release);
        s.state_[1] = {true, 10000000, 0};
        s.callback_ = std::make_shared<ISensorsCallback>();
        s.eventQueue_ = std::make_unique<int>(1);
        s.wakeLockQueue_ = std::make_unique<FakeWakeLockQueue>();

        auto* stale = new Sensors::LinkCookie{s.deathGuard_, 1};
        Sensors::onCallbackBinderDied(stale);
        Sensors::onCallbackBinderUnlinked(stale);
        expect(!s.state_.empty() && s.callback_ != nullptr && s.stopReaderCalls == 0,
               "stale binder death generation is ignored");

        auto* current = new Sensors::LinkCookie{s.deathGuard_, 2};
        Sensors::onCallbackBinderDied(current);
        Sensors::onCallbackBinderUnlinked(current);
        expect(s.state_.empty() && s.callback_ == nullptr && s.eventQueue_ == nullptr &&
                       s.wakeLockQueue_ == nullptr && s.stopReaderCalls == 1,
               "current binder death cleans up active sensors and queues");
    }

    {
        std::shared_ptr<Sensors::DeathGuard> guard;
        {
            Sensors s;
            guard = s.deathGuard_;
            guard->generation.store(5, std::memory_order_release);
        }
        auto* afterDestroy = new Sensors::LinkCookie{guard, 5};
        Sensors::onCallbackBinderDied(afterDestroy);
        Sensors::onCallbackBinderUnlinked(afterDestroy);
    }

    {
        Sensors s;
        s.state_[17] = {true, 200000000, 0};
        s.normalActive_[17].store(true, std::memory_order_release);
        s.onOneShotTriggered(17);
        expect(!s.state_[17].active, "one-shot auto-deactivates state on trigger");
        expect(!s.normalActive_[17].load(), "one-shot clears normalActive on trigger");
        expect(s.hf_.calls.size() == 1 && s.hf_.calls[0].handle == 17 && !s.hf_.calls[0].enabled,
               "one-shot disarms hf_manager on trigger");

        s.state_[17] = {true, 200000000, 0};
        s.normalActive_[17].store(true, std::memory_order_release);
        std::unique_lock<std::mutex> hold(s.mutex_);
        std::thread reader([&] { s.onOneShotTriggered(17); });
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
        s.stopReader_.store(true, std::memory_order_release);
        reader.join();
        hold.unlock();
        expect(s.state_[17].active, "onOneShotTriggered exits cleanly without deadlock on stopReader");
    }

    std::printf("PASS sensors lifecycle checks (re-init deactivation, instant wakeLock stop, binder death, one-shot)\n");
    return 0;
}
