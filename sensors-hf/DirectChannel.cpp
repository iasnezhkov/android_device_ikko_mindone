/*
 * SPDX-FileCopyrightText: 2026 The LineageOS Project
 * SPDX-License-Identifier: Apache-2.0
 */

#include "DirectChannel.h"

#include <fcntl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <cstring>
#include <limits>

namespace mindone {
namespace sensors {

int64_t directRatePeriodNs(DirectRateLevel rate) {
    switch (rate) {
        case DirectRateLevel::Normal:
            return 20000000LL;
        case DirectRateLevel::Fast:
            return 5000000LL;
        case DirectRateLevel::VeryFast:
            return 1250000LL;
        case DirectRateLevel::Stop:
        default:
            return 0;
    }
}

int64_t directRateDecimationThresholdNs(DirectRateLevel rate) {
    switch (rate) {
        case DirectRateLevel::Normal:
            return 17000000LL;
        case DirectRateLevel::Fast:
            return 4250000LL;
        case DirectRateLevel::VeryFast:
            return 1000000LL;
        case DirectRateLevel::Stop:
        default:
            return 0;
    }
}

DirectChannelManager::DirectChannelManager() {
    for (auto& flag : sensorActive_) {
        flag.store(false, std::memory_order_relaxed);
    }
}

DirectChannelManager::~DirectChannelManager() {
    clearAllChannels();
}

void DirectChannelManager::releaseChannelResources(Channel& ch) {
    if (ch.base != nullptr && ch.size > 0) {
        ::munmap(ch.base, ch.size);
        ch.base = nullptr;
    }
    if (ch.fd >= 0) {
        ::close(ch.fd);
        ch.fd = -1;
    }
    ch.size = 0;
    ch.capacity = 0;
}

int32_t DirectChannelManager::allocateHandleLocked() {
    for (size_t attempts = 0; attempts <= channels_.size(); ++attempts) {
        if (nextChannelHandle_ <= 0) {
            nextChannelHandle_ = 1;
        }
        const int32_t candidate = nextChannelHandle_;
        nextChannelHandle_ = (nextChannelHandle_ == std::numeric_limits<int32_t>::max())
                                     ? 1
                                     : (nextChannelHandle_ + 1);
        if (channels_.find(candidate) == channels_.end()) {
            return candidate;
        }
    }
    return -1;
}

void DirectChannelManager::recomputeActiveFlagsLocked() {
    std::array<bool, ::mindone::hf::SENSOR_TYPE_SENSOR_MAX> active{};
    bool any = false;
    for (const auto& chEntry : channels_) {
        for (const auto& rep : chEntry.second.reports) {
            const int32_t h = rep.first;
            if (h > 0 && h < static_cast<int32_t>(active.size())) {
                active[static_cast<size_t>(h)] = true;
                any = true;
            }
        }
    }
    for (size_t i = 0; i < active.size(); ++i) {
        sensorActive_[i].store(active[i], std::memory_order_release);
    }
    hasAnyActive_.store(any, std::memory_order_release);
}

DirectChannelManager::RegisterResult DirectChannelManager::registerAshmemChannel(
        int fd, size_t size, int32_t* outChannelHandle) {
    if (outChannelHandle == nullptr) {
        return RegisterResult::InvalidArgument;
    }
    *outChannelHandle = -1;
    if (fd < 0 || size < sizeof(DirectSensorEvent) || size > kMaxDirectChannelBytes) {
        return RegisterResult::InvalidArgument;
    }
    struct stat st{};
    if (::fstat(fd, &st) != 0) {
        return RegisterResult::InvalidArgument;
    }
    if (!S_ISREG(st.st_mode) && !S_ISCHR(st.st_mode)) {
        return RegisterResult::InvalidArgument;
    }
    if (S_ISREG(st.st_mode) &&
        (st.st_size < 0 || static_cast<uint64_t>(st.st_size) < static_cast<uint64_t>(size))) {
        return RegisterResult::InvalidArgument;
    }

    int dupFd = ::fcntl(fd, F_DUPFD_CLOEXEC, 0);
    if (dupFd < 0) {
        return RegisterResult::NoMemory;
    }

    void* base = ::mmap(nullptr, size, PROT_READ | PROT_WRITE, MAP_SHARED, dupFd, 0);
    if (base == MAP_FAILED) {
        ::close(dupFd);
        return RegisterResult::NoMemory;
    }
    std::memset(base, 0, size);

    Channel ch{};
    ch.fd = dupFd;
    ch.base = base;
    ch.size = size;
    ch.capacity = size / sizeof(DirectSensorEvent);
    ch.writeIndex = 0;
    ch.nextCounter = 1;

    bool inserted = false;
    {
        std::lock_guard<std::mutex> guard(lock_);
        if (channels_.size() < kMaxDirectChannels) {
            const int32_t handle = allocateHandleLocked();
            if (handle > 0) {
                channels_.emplace(handle, std::move(ch));
                *outChannelHandle = handle;
                inserted = true;
            }
        }
    }
    if (!inserted) {
        releaseChannelResources(ch);
        return RegisterResult::NoMemory;
    }
    return RegisterResult::Ok;
}

std::vector<int32_t> DirectChannelManager::unregisterChannel(int32_t channelHandle) {
    std::vector<int32_t> affected;
    Channel removed{};
    bool found = false;
    {
        std::lock_guard<std::mutex> guard(lock_);
        auto it = channels_.find(channelHandle);
        if (it == channels_.end()) {
            return affected;
        }
        affected.reserve(it->second.reports.size());
        for (const auto& rep : it->second.reports) {
            affected.push_back(rep.first);
        }
        removed = std::move(it->second);
        channels_.erase(it);
        recomputeActiveFlagsLocked();
        found = true;
    }
    if (found) {
        releaseChannelResources(removed);
    }
    return affected;
}

std::vector<int32_t> DirectChannelManager::clearAllChannels() {
    std::vector<int32_t> affected;
    std::vector<Channel> removed;
    {
        std::lock_guard<std::mutex> guard(lock_);
        removed.reserve(channels_.size());
        for (auto& entry : channels_) {
            for (const auto& rep : entry.second.reports) {
                if (std::find(affected.begin(), affected.end(), rep.first) == affected.end()) {
                    affected.push_back(rep.first);
                }
            }
            removed.push_back(std::move(entry.second));
        }
        channels_.clear();
        recomputeActiveFlagsLocked();
    }
    for (auto& ch : removed) {
        releaseChannelResources(ch);
    }
    return affected;
}

bool DirectChannelManager::configReport(int32_t channelHandle, int32_t sensorHandle,
                                        DirectRateLevel rate, DirectRateLevel maxSupportedRate,
                                        int32_t* outReportToken,
                                        std::vector<int32_t>* outAffectedHandles,
                                        DirectRateLevel* outPreviousRate) {
    if (outReportToken == nullptr) {
        return false;
    }
    *outReportToken = 0;
    if (outPreviousRate != nullptr) {
        *outPreviousRate = DirectRateLevel::Stop;
    }
    if (outAffectedHandles != nullptr) {
        outAffectedHandles->clear();
    }

    std::lock_guard<std::mutex> guard(lock_);
    auto it = channels_.find(channelHandle);
    if (it == channels_.end()) {
        return false;
    }
    Channel& ch = it->second;

    if (sensorHandle == -1) {
        if (rate != DirectRateLevel::Stop) {
            return false;
        }
        if (outAffectedHandles != nullptr) {
            outAffectedHandles->reserve(ch.reports.size());
            for (const auto& rep : ch.reports) {
                outAffectedHandles->push_back(rep.first);
            }
        }
        ch.reports.clear();
        recomputeActiveFlagsLocked();
        *outReportToken = 0;
        return true;
    }

    if (sensorHandle <= 0 || sensorHandle >= static_cast<int32_t>(sensorActive_.size())) {
        return false;
    }
    if (maxSupportedRate == DirectRateLevel::Stop) {
        return false;
    }

    auto repIt = ch.reports.find(sensorHandle);
    if (outPreviousRate != nullptr && repIt != ch.reports.end()) {
        *outPreviousRate = repIt->second.rate;
    }

    if (rate == DirectRateLevel::Stop) {
        if (repIt != ch.reports.end()) {
            ch.reports.erase(repIt);
            recomputeActiveFlagsLocked();
            if (outAffectedHandles != nullptr) {
                outAffectedHandles->push_back(sensorHandle);
            }
        }
        *outReportToken = 0;
        return true;
    }

    const int32_t rateVal = static_cast<int32_t>(rate);
    const int32_t maxVal = static_cast<int32_t>(maxSupportedRate);
    if (rateVal < static_cast<int32_t>(DirectRateLevel::Normal) || rateVal > maxVal) {
        return false;
    }

    ch.reports[sensorHandle] = ReportConfig{rate, 0};
    recomputeActiveFlagsLocked();
    if (outAffectedHandles != nullptr) {
        outAffectedHandles->push_back(sensorHandle);
    }
    *outReportToken = sensorHandle;
    return true;
}

DirectChannelManager::EffectiveRequest DirectChannelManager::effectiveRequest(
        int32_t sensorHandle) const {
    EffectiveRequest req{};
    if (sensorHandle <= 0 || sensorHandle >= static_cast<int32_t>(sensorActive_.size())) {
        return req;
    }
    std::lock_guard<std::mutex> guard(lock_);
    for (const auto& entry : channels_) {
        auto it = entry.second.reports.find(sensorHandle);
        if (it == entry.second.reports.end()) {
            continue;
        }
        const int64_t period = directRatePeriodNs(it->second.rate);
        if (period <= 0) {
            continue;
        }
        if (!req.active || period < req.minPeriodNs) {
            req.active = true;
            req.minPeriodNs = period;
        }
    }
    return req;
}

bool DirectChannelManager::isSensorDirectActive(int32_t sensorHandle) const {
    if (sensorHandle <= 0 || sensorHandle >= static_cast<int32_t>(sensorActive_.size())) {
        return false;
    }
    return sensorActive_[static_cast<size_t>(sensorHandle)].load(std::memory_order_acquire);
}

void DirectChannelManager::publishEvent(int32_t sensorHandle, int32_t aidlSensorType,
                                        int64_t timestampNs, const float data[16]) {
    if (!isSensorDirectActive(sensorHandle) || data == nullptr) {
        return;
    }
    std::lock_guard<std::mutex> guard(lock_);
    for (auto& entry : channels_) {
        Channel& ch = entry.second;
        if (ch.base == nullptr || ch.capacity == 0) {
            continue;
        }
        auto repIt = ch.reports.find(sensorHandle);
        if (repIt == ch.reports.end()) {
            continue;
        }
        ReportConfig& cfg = repIt->second;
        const int64_t minInterval = directRateDecimationThresholdNs(cfg.rate);
        if (cfg.lastSentTsNs != 0 && timestampNs > cfg.lastSentTsNs &&
            (timestampNs - cfg.lastSentTsNs) < minInterval) {
            continue;
        }
        cfg.lastSentTsNs = timestampNs;

        auto* slots = static_cast<DirectSensorEvent*>(ch.base);
        DirectSensorEvent* slot = &slots[ch.writeIndex];
        __atomic_store_n(&slot->atomicCounter, 0u, __ATOMIC_RELAXED);
        std::atomic_thread_fence(std::memory_order_seq_cst);
        slot->size = static_cast<int32_t>(sizeof(DirectSensorEvent));
        slot->reportToken = sensorHandle;
        slot->type = aidlSensorType;
        slot->timestamp = timestampNs;
        std::memcpy(slot->data, data, sizeof(slot->data));
        std::memset(slot->reserved, 0, sizeof(slot->reserved));
        const uint32_t counter = ch.nextCounter;
        __atomic_store_n(&slot->atomicCounter, counter, __ATOMIC_RELEASE);
        ch.nextCounter = (counter == std::numeric_limits<uint32_t>::max()) ? 1u : (counter + 1u);
        ch.writeIndex = (ch.writeIndex + 1u) % ch.capacity;
    }
}

}
}
