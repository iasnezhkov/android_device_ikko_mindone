/*
 * SPDX-FileCopyrightText: 2026 The LineageOS Project
 * SPDX-License-Identifier: Apache-2.0
 */

#include "DirectChannel.h"

#include <fcntl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

#ifdef __ANDROID__
#include <cutils/ashmem.h>
#endif

#include <algorithm>
#include <chrono>
#include <cstring>
#include <limits>
#include <thread>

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

DirectChannelManager::DirectChannelManager() {
    for (auto& flag : sensorActive_) {
        flag.store(false, std::memory_order_relaxed);
    }
    for (auto& slot : slots_) {
        slot.active.store(false, std::memory_order_relaxed);
        slot.readers.store(0, std::memory_order_relaxed);
        for (size_t i = 0; i < kSensorSlots; ++i) {
            slot.rateBySensor[i].store(0, std::memory_order_relaxed);
            slot.genBySensor[i].store(0, std::memory_order_relaxed);
            slot.nextDueNs[i] = 0;
            slot.seenGen[i] = 0;
        }
    }
}

DirectChannelManager::~DirectChannelManager() {
    clearAllChannels();
}

void DirectChannelManager::releaseDetached(DetachedResource& res) {
    if (res.base != nullptr && res.size > 0) {
        ::munmap(res.base, res.size);
        res.base = nullptr;
    }
    if (res.fd >= 0) {
        ::close(res.fd);
        res.fd = -1;
    }
    res.size = 0;
}

void DirectChannelManager::waitReadersDrain(ChannelSlot& slot) {
    uint32_t spins = 0;
    while (slot.readers.load(std::memory_order_seq_cst) != 0u) {
        if (spins < 64u) {
            ++spins;
            std::this_thread::yield();
        } else {
            std::this_thread::sleep_for(std::chrono::microseconds(50));
        }
    }
}

int DirectChannelManager::findSlotByHandleLocked(int32_t channelHandle) const {
    if (channelHandle <= 0) {
        return -1;
    }
    for (size_t i = 0; i < kMaxDirectChannels; ++i) {
        if (slots_[i].handle == channelHandle &&
            slots_[i].active.load(std::memory_order_relaxed)) {
            return static_cast<int>(i);
        }
    }
    return -1;
}

int32_t DirectChannelManager::allocateHandleLocked() {
    for (size_t attempts = 0; attempts <= kMaxDirectChannels; ++attempts) {
        if (nextChannelHandle_ <= 0) {
            nextChannelHandle_ = 1;
        }
        const int32_t candidate = nextChannelHandle_;
        nextChannelHandle_ = (nextChannelHandle_ == std::numeric_limits<int32_t>::max())
                                     ? 1
                                     : (nextChannelHandle_ + 1);
        if (findSlotByHandleLocked(candidate) < 0) {
            return candidate;
        }
    }
    return -1;
}

void DirectChannelManager::recomputeActiveFlagsLocked() {
    std::array<bool, kSensorSlots> active{};
    bool any = false;
    for (const auto& slot : slots_) {
        if (!slot.active.load(std::memory_order_relaxed)) {
            continue;
        }
        for (size_t h = 1; h < kSensorSlots; ++h) {
            if (slot.rateBySensor[h].load(std::memory_order_relaxed) != 0u) {
                active[h] = true;
                any = true;
            }
        }
    }
    for (size_t i = 0; i < kSensorSlots; ++i) {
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
#ifdef __ANDROID__
    bool validAshmem = ashmem_valid(fd) > 0;
    if (validAshmem) {
        const int regionSize = ashmem_get_size_region(fd);
        if (regionSize < 0 || static_cast<size_t>(regionSize) < size) {
            return RegisterResult::InvalidArgument;
        }
    } else if (S_ISREG(st.st_mode)) {
        const int seals = ::fcntl(fd, F_GET_SEALS);
        if (seals < 0 || (seals & F_SEAL_SHRINK) == 0) {
            return RegisterResult::InvalidArgument;
        }
        struct stat postSealSt{};
        if (::fstat(fd, &postSealSt) != 0 || !S_ISREG(postSealSt.st_mode) ||
            postSealSt.st_size < 0 ||
            static_cast<uint64_t>(postSealSt.st_size) < static_cast<uint64_t>(size)) {
            return RegisterResult::InvalidArgument;
        }
    } else {
        return RegisterResult::InvalidArgument;
    }
#else
    if (!S_ISREG(st.st_mode)) {
        return RegisterResult::InvalidArgument;
    }
    if (st.st_size < 0 || static_cast<uint64_t>(st.st_size) < static_cast<uint64_t>(size)) {
        return RegisterResult::InvalidArgument;
    }
#endif

    {
        std::lock_guard<std::mutex> guard(controlLock_);
        bool hasFreeSlot = false;
        for (const auto& slot : slots_) {
            if (!slot.active.load(std::memory_order_relaxed)) {
                hasFreeSlot = true;
                break;
            }
        }
        if (!hasFreeSlot) {
            return RegisterResult::NoMemory;
        }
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

    bool inserted = false;
    {
        std::lock_guard<std::mutex> guard(controlLock_);
        for (auto& slot : slots_) {
            if (!slot.active.load(std::memory_order_relaxed)) {
                waitReadersDrain(slot);
                const int32_t handle = allocateHandleLocked();
                if (handle <= 0) {
                    break;
                }
                slot.handle = handle;
                slot.fd = dupFd;
                slot.base = base;
                slot.size = size;
                slot.capacity = size / sizeof(DirectSensorEvent);
                slot.writeIndex = 0;
                slot.nextCounter = 1;
                for (size_t i = 0; i < kSensorSlots; ++i) {
                    slot.rateBySensor[i].store(0, std::memory_order_relaxed);
                    slot.genBySensor[i].store(0, std::memory_order_relaxed);
                    slot.nextDueNs[i] = 0;
                    slot.seenGen[i] = 0;
                }
                slot.active.store(true, std::memory_order_release);
                *outChannelHandle = handle;
                inserted = true;
                break;
            }
        }
    }
    if (!inserted) {
        DetachedResource res{dupFd, base, size};
        releaseDetached(res);
        return RegisterResult::NoMemory;
    }
    return RegisterResult::Ok;
}

std::vector<int32_t> DirectChannelManager::unregisterChannel(int32_t channelHandle) {
    std::vector<int32_t> affected;
    DetachedResource detached{};
    {
        std::lock_guard<std::mutex> guard(controlLock_);
        const int idx = findSlotByHandleLocked(channelHandle);
        if (idx < 0) {
            return affected;
        }
        ChannelSlot& slot = slots_[static_cast<size_t>(idx)];
        slot.active.store(false, std::memory_order_seq_cst);
        for (size_t h = 1; h < kSensorSlots; ++h) {
            if (slot.rateBySensor[h].exchange(0, std::memory_order_acq_rel) != 0u) {
                affected.push_back(static_cast<int32_t>(h));
            }
        }
        recomputeActiveFlagsLocked();
        waitReadersDrain(slot);
        detached.fd = slot.fd;
        detached.base = slot.base;
        detached.size = slot.size;
        slot.handle = -1;
        slot.fd = -1;
        slot.base = nullptr;
        slot.size = 0;
        slot.capacity = 0;
        slot.writeIndex = 0;
        slot.nextCounter = 1;
    }
    releaseDetached(detached);
    return affected;
}

std::vector<int32_t> DirectChannelManager::clearAllChannels() {
    std::vector<int32_t> affected;
    std::vector<DetachedResource> detachedList;
    {
        std::lock_guard<std::mutex> guard(controlLock_);
        for (auto& slot : slots_) {
            if (!slot.active.load(std::memory_order_relaxed)) {
                continue;
            }
            slot.active.store(false, std::memory_order_seq_cst);
            for (size_t h = 1; h < kSensorSlots; ++h) {
                if (slot.rateBySensor[h].exchange(0, std::memory_order_acq_rel) != 0u) {
                    const int32_t sh = static_cast<int32_t>(h);
                    if (std::find(affected.begin(), affected.end(), sh) == affected.end()) {
                        affected.push_back(sh);
                    }
                }
            }
        }
        recomputeActiveFlagsLocked();
        for (auto& slot : slots_) {
            waitReadersDrain(slot);
            if (slot.base != nullptr || slot.fd >= 0) {
                detachedList.push_back(DetachedResource{slot.fd, slot.base, slot.size});
                slot.handle = -1;
                slot.fd = -1;
                slot.base = nullptr;
                slot.size = 0;
                slot.capacity = 0;
                slot.writeIndex = 0;
                slot.nextCounter = 1;
            }
        }
    }
    for (auto& res : detachedList) {
        releaseDetached(res);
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

    std::lock_guard<std::mutex> guard(controlLock_);
    const int idx = findSlotByHandleLocked(channelHandle);
    if (idx < 0) {
        return false;
    }
    ChannelSlot& slot = slots_[static_cast<size_t>(idx)];

    if (sensorHandle == -1) {
        if (rate != DirectRateLevel::Stop) {
            return false;
        }
        for (size_t h = 1; h < kSensorSlots; ++h) {
            if (slot.rateBySensor[h].exchange(0, std::memory_order_acq_rel) != 0u) {
                slot.genBySensor[h].fetch_add(1u, std::memory_order_release);
                if (outAffectedHandles != nullptr) {
                    outAffectedHandles->push_back(static_cast<int32_t>(h));
                }
            }
        }
        recomputeActiveFlagsLocked();
        *outReportToken = 0;
        return true;
    }

    if (sensorHandle <= 0 || sensorHandle >= static_cast<int32_t>(kSensorSlots)) {
        return false;
    }
    if (maxSupportedRate == DirectRateLevel::Stop) {
        return false;
    }

    const size_t sh = static_cast<size_t>(sensorHandle);
    const uint8_t prevRaw = slot.rateBySensor[sh].load(std::memory_order_relaxed);
    if (outPreviousRate != nullptr) {
        *outPreviousRate = static_cast<DirectRateLevel>(prevRaw);
    }

    if (rate == DirectRateLevel::Stop) {
        if (prevRaw != 0u) {
            slot.rateBySensor[sh].store(0u, std::memory_order_release);
            slot.genBySensor[sh].fetch_add(1u, std::memory_order_release);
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

    slot.genBySensor[sh].fetch_add(1u, std::memory_order_release);
    slot.rateBySensor[sh].store(static_cast<uint8_t>(rateVal), std::memory_order_release);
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
    if (sensorHandle <= 0 || sensorHandle >= static_cast<int32_t>(kSensorSlots)) {
        return req;
    }
    const size_t sh = static_cast<size_t>(sensorHandle);
    std::lock_guard<std::mutex> guard(controlLock_);
    for (const auto& slot : slots_) {
        if (!slot.active.load(std::memory_order_relaxed)) {
            continue;
        }
        const uint8_t rawRate = slot.rateBySensor[sh].load(std::memory_order_relaxed);
        if (rawRate == 0u) {
            continue;
        }
        const int64_t period = directRatePeriodNs(static_cast<DirectRateLevel>(rawRate));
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
    if (sensorHandle <= 0 || sensorHandle >= static_cast<int32_t>(kSensorSlots)) {
        return false;
    }
    return sensorActive_[static_cast<size_t>(sensorHandle)].load(std::memory_order_acquire);
}

void DirectChannelManager::publishEvent(int32_t sensorHandle, int32_t aidlSensorType,
                                        int64_t timestampNs, const float data[16]) {
    if (!isSensorDirectActive(sensorHandle) || data == nullptr) {
        return;
    }
    const size_t sh = static_cast<size_t>(sensorHandle);
    for (auto& slot : slots_) {
        if (!slot.active.load(std::memory_order_acquire)) {
            continue;
        }
        slot.readers.fetch_add(1u, std::memory_order_seq_cst);
        if (!slot.active.load(std::memory_order_seq_cst)) {
            slot.readers.fetch_sub(1u, std::memory_order_release);
            continue;
        }
        const uint8_t rawRate = slot.rateBySensor[sh].load(std::memory_order_acquire);
        if (rawRate != 0u && slot.base != nullptr && slot.capacity > 0u) {
            const uint32_t gen = slot.genBySensor[sh].load(std::memory_order_acquire);
            if (gen != slot.seenGen[sh]) {
                slot.nextDueNs[sh] = 0;
                slot.seenGen[sh] = gen;
            }
            const auto rate = static_cast<DirectRateLevel>(rawRate);
            const int64_t periodNs = directRatePeriodNs(rate);
            const int64_t jitterSlackNs = periodNs / 5;
            bool shouldEmit = false;
            if (slot.nextDueNs[sh] == 0 || timestampNs + periodNs * 2 < slot.nextDueNs[sh]) {
                shouldEmit = true;
                slot.nextDueNs[sh] = timestampNs + periodNs;
            } else if (timestampNs + jitterSlackNs >= slot.nextDueNs[sh]) {
                shouldEmit = true;
                const int64_t stepped = slot.nextDueNs[sh] + periodNs;
                slot.nextDueNs[sh] =
                        (timestampNs > stepped) ? (timestampNs + periodNs) : stepped;
            }
            if (shouldEmit) {
                auto* ring = static_cast<DirectSensorEvent*>(slot.base);
                DirectSensorEvent* dst = &ring[slot.writeIndex];
                __atomic_store_n(&dst->atomicCounter, 0u, __ATOMIC_RELAXED);
                std::atomic_thread_fence(std::memory_order_seq_cst);
                dst->size = static_cast<int32_t>(sizeof(DirectSensorEvent));
                dst->reportToken = sensorHandle;
                dst->type = aidlSensorType;
                dst->timestamp = timestampNs;
                std::memcpy(dst->data, data, sizeof(dst->data));
                std::memset(dst->reserved, 0, sizeof(dst->reserved));
                const uint32_t counter = slot.nextCounter;
                __atomic_store_n(&dst->atomicCounter, counter, __ATOMIC_RELEASE);
                slot.nextCounter = (counter == std::numeric_limits<uint32_t>::max())
                                           ? 1u
                                           : (counter + 1u);
                slot.writeIndex = (slot.writeIndex + 1u) % slot.capacity;
            }
        }
        slot.readers.fetch_sub(1u, std::memory_order_release);
    }
}

}
}
