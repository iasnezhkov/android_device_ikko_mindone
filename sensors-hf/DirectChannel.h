/*
 * SPDX-FileCopyrightText: 2026 The LineageOS Project
 * SPDX-License-Identifier: Apache-2.0
 */

#ifndef MINDONE_SENSORS_DIRECT_CHANNEL_H_
#define MINDONE_SENSORS_DIRECT_CHANNEL_H_

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <mutex>
#include <unordered_map>
#include <vector>

#include "hf_manager_uapi.h"

namespace mindone {
namespace sensors {

struct DirectSensorEvent {
    int32_t size;
    int32_t reportToken;
    int32_t type;
    uint32_t atomicCounter;
    int64_t timestamp;
    float data[16];
    int32_t reserved[4];
};

static_assert(sizeof(DirectSensorEvent) == 104);
static_assert(offsetof(DirectSensorEvent, size) == 0x0);
static_assert(offsetof(DirectSensorEvent, reportToken) == 0x4);
static_assert(offsetof(DirectSensorEvent, type) == 0x8);
static_assert(offsetof(DirectSensorEvent, atomicCounter) == 0xC);
static_assert(offsetof(DirectSensorEvent, timestamp) == 0x10);
static_assert(offsetof(DirectSensorEvent, data) == 0x18);
static_assert(offsetof(DirectSensorEvent, reserved) == 0x58);

enum class DirectRateLevel : int32_t {
    Stop = 0,
    Normal = 1,
    Fast = 2,
    VeryFast = 3,
};

constexpr size_t kMaxDirectChannels = 16;
constexpr size_t kMaxDirectChannelBytes = 16u * 1024u * 1024u;

int64_t directRatePeriodNs(DirectRateLevel rate);
int64_t directRateDecimationThresholdNs(DirectRateLevel rate);

class DirectChannelManager {
  public:
    enum class RegisterResult {
        Ok,
        InvalidArgument,
        NoMemory,
    };

    struct EffectiveRequest {
        bool active = false;
        int64_t minPeriodNs = 0;
    };

    DirectChannelManager();
    ~DirectChannelManager();

    DirectChannelManager(const DirectChannelManager&) = delete;
    DirectChannelManager& operator=(const DirectChannelManager&) = delete;

    RegisterResult registerAshmemChannel(int fd, size_t size, int32_t* outChannelHandle);
    std::vector<int32_t> unregisterChannel(int32_t channelHandle);
    std::vector<int32_t> clearAllChannels();

    bool configReport(int32_t channelHandle, int32_t sensorHandle, DirectRateLevel rate,
                      DirectRateLevel maxSupportedRate, int32_t* outReportToken,
                      std::vector<int32_t>* outAffectedHandles,
                      DirectRateLevel* outPreviousRate = nullptr);

    EffectiveRequest effectiveRequest(int32_t sensorHandle) const;
    bool hasAnyActive() const { return hasAnyActive_.load(std::memory_order_acquire); }
    bool isSensorDirectActive(int32_t sensorHandle) const;

    void publishEvent(int32_t sensorHandle, int32_t aidlSensorType, int64_t timestampNs,
                      const float data[16]);

  private:
    struct ReportConfig {
        DirectRateLevel rate = DirectRateLevel::Stop;
        int64_t lastSentTsNs = 0;
    };

    struct Channel {
        int fd = -1;
        void* base = nullptr;
        size_t size = 0;
        size_t capacity = 0;
        size_t writeIndex = 0;
        uint32_t nextCounter = 1;
        std::unordered_map<int32_t, ReportConfig> reports;
    };

    static void releaseChannelResources(Channel& ch);
    void recomputeActiveFlagsLocked();
    int32_t allocateHandleLocked();

    mutable std::mutex lock_;
    int32_t nextChannelHandle_ = 1;
    std::unordered_map<int32_t, Channel> channels_;
    std::atomic<bool> hasAnyActive_{false};
    std::array<std::atomic<bool>, ::mindone::hf::SENSOR_TYPE_SENSOR_MAX> sensorActive_{};
};

}
}

#endif
