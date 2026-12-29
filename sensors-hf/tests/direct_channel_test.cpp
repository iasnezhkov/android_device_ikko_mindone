/*
 * SPDX-FileCopyrightText: 2026 The LineageOS Project
 * SPDX-License-Identifier: Apache-2.0
 */

#include "DirectChannel.h"
#include "SensorTypeMap.h"

#include <fcntl.h>
#include <sys/mman.h>
#include <unistd.h>

#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <thread>
#include <vector>

namespace {

using mindone::sensors::DirectChannelManager;
using mindone::sensors::DirectRateLevel;
using mindone::sensors::DirectSensorEvent;

void expect(bool cond, const char* msg) {
    if (!cond) {
        std::fprintf(stderr, "FAIL: %s\n", msg);
        std::exit(1);
    }
}

int makeTempBackedFd(size_t byteSize, uint8_t fillByte = 0xff) {
    char path[] = "/tmp/mindone-direct-XXXXXX";
    const int fd = ::mkstemp(path);
    expect(fd >= 0, "mkstemp succeeded");
    ::unlink(path);
    if (byteSize > 0) {
        std::vector<uint8_t> buf(byteSize, fillByte);
        const ssize_t n = ::write(fd, buf.data(), buf.size());
        expect(n == static_cast<ssize_t>(byteSize), "write temp backing file");
    }
    return fd;
}

void testRegisterValidationAndZeroing() {
    DirectChannelManager mgr;
    int32_t handle = 0;

    expect(mgr.registerAshmemChannel(-1, 104, &handle) ==
                   DirectChannelManager::RegisterResult::InvalidArgument,
           "negative fd rejected");
    expect(handle == -1, "handle reset to -1 on failure");

    const int smallFd = makeTempBackedFd(103);
    expect(mgr.registerAshmemChannel(smallFd, 104, &handle) ==
                   DirectChannelManager::RegisterResult::InvalidArgument,
           "truncated fd smaller than size rejected (SIGBUS guard)");
    ::close(smallFd);

    const int okFd = makeTempBackedFd(104);
    expect(mgr.registerAshmemChannel(okFd, 103, &handle) ==
                   DirectChannelManager::RegisterResult::InvalidArgument,
           "size < 104 rejected");
    expect(mgr.registerAshmemChannel(okFd, mindone::sensors::kMaxDirectChannelBytes + 104,
                                     &handle) ==
                   DirectChannelManager::RegisterResult::InvalidArgument,
           "size > max rejected");

    int pipeFds[2]{-1, -1};
    expect(::pipe(pipeFds) == 0, "pipe created");
    expect(mgr.registerAshmemChannel(pipeFds[0], 104, &handle) ==
                   DirectChannelManager::RegisterResult::InvalidArgument,
           "non-regular/non-char pipe fd rejected");
    ::close(pipeFds[0]);
    ::close(pipeFds[1]);

    void* checkView = ::mmap(nullptr, 104, PROT_READ, MAP_SHARED, okFd, 0);
    expect(checkView != MAP_FAILED, "reader mmap succeeded");
    expect(static_cast<const uint8_t*>(checkView)[0] == 0xff, "buffer starts non-zero");

    expect(mgr.registerAshmemChannel(okFd, 104, &handle) ==
                   DirectChannelManager::RegisterResult::Ok,
           "valid 104-byte 1-slot channel registers");
    expect(handle > 0, "positive channel handle");
    for (size_t i = 0; i < 104; ++i) {
        expect(static_cast<const uint8_t*>(checkView)[i] == 0x00,
               "registered memory zeroed across full size");
    }
    ::munmap(checkView, 104);
    ::close(okFd);

    std::vector<int32_t> handles{handle};
    for (size_t i = 1; i < mindone::sensors::kMaxDirectChannels; ++i) {
        const int fd = makeTempBackedFd(208);
        int32_t h = -1;
        expect(mgr.registerAshmemChannel(fd, 208, &h) == DirectChannelManager::RegisterResult::Ok,
               "channel up to kMaxDirectChannels registers");
        ::close(fd);
        handles.push_back(h);
    }
    const int extraFd = makeTempBackedFd(208);
    void* extraView = ::mmap(nullptr, 208, PROT_READ, MAP_SHARED, extraFd, 0);
    expect(extraView != MAP_FAILED, "extra mmap succeeded");
    int32_t extraH = 0;
    expect(mgr.registerAshmemChannel(extraFd, 208, &extraH) ==
                   DirectChannelManager::RegisterResult::NoMemory,
           "channel above kMaxDirectChannels returns NoMemory");
    expect(static_cast<const uint8_t*>(extraView)[0] == 0xff,
           "rejected channel memory not zeroed");
    ::munmap(extraView, 208);
    ::close(extraFd);

    for (int32_t h : handles) {
        mgr.unregisterChannel(h);
    }
    expect(mgr.unregisterChannel(99999).empty(), "unknown unregister is safe no-op");
}

void testConfigArbitrationDecimationAndRingWrap() {
    DirectChannelManager mgr;
    constexpr size_t kSlots = 4;
    constexpr size_t kSize = kSlots * sizeof(DirectSensorEvent);
    const int fdFast = makeTempBackedFd(kSize);
    const int fdNorm = makeTempBackedFd(kSize);
    void* viewFast = ::mmap(nullptr, kSize, PROT_READ, MAP_SHARED, fdFast, 0);
    void* viewNorm = ::mmap(nullptr, kSize, PROT_READ, MAP_SHARED, fdNorm, 0);
    expect(viewFast != MAP_FAILED && viewNorm != MAP_FAILED, "views mapped");

    int32_t chFast = -1;
    int32_t chNorm = -1;
    expect(mgr.registerAshmemChannel(fdFast, kSize, &chFast) ==
                   DirectChannelManager::RegisterResult::Ok,
           "register chFast");
    expect(mgr.registerAshmemChannel(fdNorm, kSize, &chNorm) ==
                   DirectChannelManager::RegisterResult::Ok,
           "register chNorm");
    ::close(fdFast);
    ::close(fdNorm);

    constexpr int32_t kGyro = mindone::hf::SENSOR_TYPE_GYROSCOPE;
    int32_t token = -1;
    std::vector<int32_t> affected;
    DirectRateLevel prev = DirectRateLevel::VeryFast;

    expect(!mgr.configReport(chFast, -1, DirectRateLevel::Normal, DirectRateLevel::Fast, &token,
                             &affected),
           "sensorHandle -1 with non-STOP rejected");
    expect(!mgr.configReport(chFast, kGyro, DirectRateLevel::VeryFast, DirectRateLevel::Fast,
                             &token, &affected),
           "rate exceeding sensor max rejected");
    expect(!mgr.configReport(chFast, 5, DirectRateLevel::Normal, DirectRateLevel::Stop, &token,
                             &affected),
           "sensor with maxRate Stop rejected");
    expect(!mgr.configReport(999, kGyro, DirectRateLevel::Fast, DirectRateLevel::Fast, &token,
                             &affected),
           "unknown channel rejected");

    expect(mgr.configReport(chFast, kGyro, DirectRateLevel::Fast, DirectRateLevel::Fast, &token,
                            &affected, &prev),
           "configure chFast at Fast");
    expect(token == kGyro && token > 0, "positive report token");
    expect(prev == DirectRateLevel::Stop, "previous rate was Stop");
    expect(mgr.isSensorDirectActive(kGyro), "gyro direct active");

    expect(mgr.configReport(chNorm, kGyro, DirectRateLevel::Normal, DirectRateLevel::Fast, &token,
                            &affected, &prev),
           "configure chNorm at Normal");
    const auto req = mgr.effectiveRequest(kGyro);
    expect(req.active && req.minPeriodNs == 5000000LL, "arbitration picks fastest period (5ms)");

    size_t fastDelivered = 0;
    size_t normDelivered = 0;
    uint32_t lastFastCounter = 0;
    uint32_t lastNormCounter = 0;
    const auto* slotsFast = static_cast<const DirectSensorEvent*>(viewFast);
    const auto* slotsNorm = static_cast<const DirectSensorEvent*>(viewNorm);

    for (int i = 0; i < 400; ++i) {
        const int64_t ts = 1000000000LL + static_cast<int64_t>(i) * 2500000LL;
        float data[16]{};
        data[0] = static_cast<float>(i) * 0.01f;
        data[1] = -0.5f;
        data[2] = 0.25f;
        mgr.publishEvent(kGyro, 4, ts, data);

        for (size_t s = 0; s < kSlots; ++s) {
            const uint32_t c = __atomic_load_n(&slotsFast[s].atomicCounter, __ATOMIC_ACQUIRE);
            if (c > lastFastCounter) {
                expect(c == lastFastCounter + 1, "fast counter monotonic +1");
                expect(slotsFast[s].size == 104, "event size == 104");
                expect(slotsFast[s].reportToken == kGyro, "event report token");
                expect(slotsFast[s].type == 4, "event type");
                expect(slotsFast[s].timestamp == ts, "event timestamp matches");
                expect(std::fabs(slotsFast[s].data[0] - data[0]) < 1e-6f, "event payload matches");
                lastFastCounter = c;
                ++fastDelivered;
            }
        }
        for (size_t s = 0; s < kSlots; ++s) {
            const uint32_t c = __atomic_load_n(&slotsNorm[s].atomicCounter, __ATOMIC_ACQUIRE);
            if (c > lastNormCounter) {
                expect(c == lastNormCounter + 1, "norm counter monotonic +1");
                lastNormCounter = c;
                ++normDelivered;
            }
        }
    }

    expect(fastDelivered >= 111 && fastDelivered <= 440,
           "400Hz feed decimated into RATE_FAST (110..440 Hz]");
    expect(normDelivered >= 28 && normDelivered <= 110,
           "400Hz feed decimated into RATE_NORMAL (27.5..110 Hz]");
    expect(fastDelivered == 200, "400Hz feed delivers exact 200Hz to RATE_FAST");
    expect(normDelivered >= 50 && normDelivered <= 60,
           "400Hz feed delivers ~57Hz to RATE_NORMAL");

    expect(mgr.configReport(chFast, -1, DirectRateLevel::Stop, DirectRateLevel::Stop, &token,
                            &affected),
           "sensorHandle -1 STOP stops chFast");
    expect(token == 0, "STOP token == 0");
    expect(affected.size() == 1 && affected[0] == kGyro, "affected lists gyro");
    const auto reqAfter = mgr.effectiveRequest(kGyro);
    expect(reqAfter.active && reqAfter.minPeriodNs == 20000000LL,
           "after chFast STOP, arbitration relaxes to Normal 20ms");

    const auto cleared = mgr.clearAllChannels();
    expect(cleared.size() == 1 && cleared[0] == kGyro, "clearAllChannels reports remaining gyro");
    expect(!mgr.hasAnyActive() && !mgr.isSensorDirectActive(kGyro), "all direct flags cleared");

    ::munmap(viewFast, kSize);
    ::munmap(viewNorm, kSize);
}

void testConcurrentSeqlockReaderWriter() {
    DirectChannelManager mgr;
    constexpr size_t kSize = 2 * sizeof(DirectSensorEvent);
    const int fd = makeTempBackedFd(kSize);
    void* view = ::mmap(nullptr, kSize, PROT_READ, MAP_SHARED, fd, 0);
    expect(view != MAP_FAILED, "concurrent mmap");
    int32_t ch = -1;
    expect(mgr.registerAshmemChannel(fd, kSize, &ch) == DirectChannelManager::RegisterResult::Ok,
           "register concurrent channel");
    ::close(fd);

    constexpr int32_t kAccel = mindone::hf::SENSOR_TYPE_ACCELEROMETER;
    int32_t token = 0;
    expect(mgr.configReport(ch, kAccel, DirectRateLevel::Fast, DirectRateLevel::Fast, &token,
                            nullptr),
           "config accel Fast");

    std::atomic<bool> readerStarted{false};
    std::atomic<bool> done{false};
    std::atomic<uint64_t> consistentReads{0};
    const auto* slots = static_cast<const DirectSensorEvent*>(view);

    std::thread reader([&] {
        readerStarted.store(true, std::memory_order_release);
        auto scanSlots = [&] {
            for (size_t i = 0; i < 2; ++i) {
                const uint32_t c1 = __atomic_load_n(&slots[i].atomicCounter, __ATOMIC_ACQUIRE);
                if (c1 == 0) continue;
                const int64_t ts = slots[i].timestamp;
                const float x = slots[i].data[0];
                const float y = slots[i].data[1];
                std::atomic_thread_fence(std::memory_order_acquire);
                const uint32_t c2 = __atomic_load_n(&slots[i].atomicCounter, __ATOMIC_ACQUIRE);
                if (c1 == c2) {
                    expect(ts > 0, "consistent read timestamp > 0");
                    expect(std::fabs(y - (x * 2.0f)) < 1e-3f,
                           "no torn payload between data[0] and data[1]");
                    consistentReads.fetch_add(1, std::memory_order_relaxed);
                }
            }
        };
        while (!done.load(std::memory_order_acquire)) {
            scanSlots();
        }
        scanSlots();
    });

    while (!readerStarted.load(std::memory_order_acquire)) {
        std::this_thread::yield();
    }
    for (int i = 1; i <= 5000; ++i) {
        float data[16]{};
        data[0] = static_cast<float>(i);
        data[1] = static_cast<float>(i) * 2.0f;
        mgr.publishEvent(kAccel, 1, static_cast<int64_t>(i) * 5000000LL, data);
        if ((i & 255) == 0) {
            std::this_thread::yield();
        }
    }
    done.store(true, std::memory_order_release);
    reader.join();
    expect(consistentReads.load() > 0, "reader observed consistent lock-free events");
    mgr.unregisterChannel(ch);
    ::munmap(view, kSize);
}

void testSensorTypeMapDirectFlags() {
    auto checkDirect = [](uint8_t type, int32_t expectedRateShift) {
        auto info = mindone::hf::lookupSensorTypeInfo(type);
        expect(info.has_value(), "sensor exists in type map");
        expect((info->flags & mindone::hf::kReportingModeMask) ==
                       mindone::hf::kReportingModeContinuous,
               "direct sensor must be continuous");
        expect((info->flags & mindone::hf::kFlagWakeUp) == 0,
               "direct sensor must not be wake-up");
        expect((info->flags & mindone::hf::kFlagDirectChannelAshmem) != 0,
               "direct sensor advertises ASHMEM");
        const int32_t rate = (info->flags & 0x380) >> 7;
        expect(rate == expectedRateShift, "direct sensor max rate matches ODR cap");
        expect(rate <= 2, "never advertise RATE_VERY_FAST (800Hz) on 400Hz IMU");
    };
    checkDirect(mindone::hf::SENSOR_TYPE_ACCELEROMETER, 2);
    checkDirect(mindone::hf::SENSOR_TYPE_ACCELEROMETER_UNCALIBRATED, 2);
    checkDirect(mindone::hf::SENSOR_TYPE_GYROSCOPE, 2);
    checkDirect(mindone::hf::SENSOR_TYPE_GYROSCOPE_UNCALIBRATED, 2);
    checkDirect(mindone::hf::SENSOR_TYPE_GRAVITY, 2);
    checkDirect(mindone::hf::SENSOR_TYPE_LINEAR_ACCELERATION, 2);
    checkDirect(mindone::hf::SENSOR_TYPE_GAME_ROTATION_VECTOR, 2);
    checkDirect(mindone::hf::SENSOR_TYPE_MAGNETIC_FIELD, 1);
    checkDirect(mindone::hf::SENSOR_TYPE_MAGNETIC_FIELD_UNCALIBRATED, 1);

    for (uint8_t type : {mindone::hf::SENSOR_TYPE_LIGHT,
                         mindone::hf::SENSOR_TYPE_PROXIMITY,
                         mindone::hf::SENSOR_TYPE_SIGNIFICANT_MOTION,
                         mindone::hf::SENSOR_TYPE_STEP_COUNTER,
                         mindone::hf::SENSOR_TYPE_DEVICE_ORIENTATION,
                         mindone::hf::SENSOR_TYPE_WAKE_GESTURE}) {
        auto info = mindone::hf::lookupSensorTypeInfo(type);
        expect(info.has_value(), "non-direct sensor exists");
        expect((info->flags & (0x400 | 0x800 | 0x380)) == 0,
               "non-continuous/wake-up sensor advertises zero direct flags");
    }
}

void testJitteryFeedAndConcurrentLifecycle() {
    DirectChannelManager mgr;
    constexpr size_t kSlots = 8;
    constexpr size_t kSize = kSlots * sizeof(DirectSensorEvent);
    const int fdMag = makeTempBackedFd(kSize);
    const int fdGrav = makeTempBackedFd(kSize);
    void* viewMag = ::mmap(nullptr, kSize, PROT_READ, MAP_SHARED, fdMag, 0);
    void* viewGrav = ::mmap(nullptr, kSize, PROT_READ, MAP_SHARED, fdGrav, 0);
    expect(viewMag != MAP_FAILED && viewGrav != MAP_FAILED, "jitter views mapped");

    int32_t chMag = -1;
    int32_t chGrav = -1;
    expect(mgr.registerAshmemChannel(fdMag, kSize, &chMag) ==
                   DirectChannelManager::RegisterResult::Ok,
           "register mag channel");
    expect(mgr.registerAshmemChannel(fdGrav, kSize, &chGrav) ==
                   DirectChannelManager::RegisterResult::Ok,
           "register grav channel");
    ::close(fdMag);
    ::close(fdGrav);

    constexpr int32_t kMag = mindone::hf::SENSOR_TYPE_MAGNETIC_FIELD;
    constexpr int32_t kGrav = mindone::hf::SENSOR_TYPE_GRAVITY;
    int32_t token = 0;
    expect(mgr.configReport(chMag, kMag, DirectRateLevel::Normal, DirectRateLevel::Normal, &token,
                            nullptr),
           "config mag Normal");
    expect(mgr.configReport(chGrav, kGrav, DirectRateLevel::Fast, DirectRateLevel::Fast, &token,
                            nullptr),
           "config grav Fast");

    const auto* slotsMag = static_cast<const DirectSensorEvent*>(viewMag);
    const auto* slotsGrav = static_cast<const DirectSensorEvent*>(viewGrav);
    uint32_t lastMagC = 0;
    uint32_t lastGravC = 0;
    size_t magDelivered = 0;
    size_t gravDelivered = 0;

    int64_t tsMag = 1000000000LL;
    for (int i = 0; i < 50; ++i) {
        float data[16]{};
        data[0] = static_cast<float>(i);
        mgr.publishEvent(kMag, 2, tsMag, data);
        for (size_t s = 0; s < kSlots; ++s) {
            const uint32_t c = __atomic_load_n(&slotsMag[s].atomicCounter, __ATOMIC_ACQUIRE);
            if (c > lastMagC) {
                lastMagC = c;
                ++magDelivered;
            }
        }
        tsMag += (i % 2 == 0) ? 16500000LL : 23500000LL;
    }
    expect(magDelivered == 50, "jittery 50Hz mag (16.5/23.5ms) never drops to half-rate");

    int64_t tsGrav = 1000000000LL;
    for (int i = 0; i < 200; ++i) {
        float data[16]{};
        data[0] = static_cast<float>(i);
        mgr.publishEvent(kGrav, 9, tsGrav, data);
        for (size_t s = 0; s < kSlots; ++s) {
            const uint32_t c = __atomic_load_n(&slotsGrav[s].atomicCounter, __ATOMIC_ACQUIRE);
            if (c > lastGravC) {
                lastGravC = c;
                ++gravDelivered;
            }
        }
        tsGrav += (i % 2 == 0) ? 4100000LL : 5900000LL;
    }
    expect(gravDelivered == 200, "jittery 200Hz gravity (4.1/5.9ms) never drops to half-rate");

    mgr.unregisterChannel(chMag);
    mgr.unregisterChannel(chGrav);
    ::munmap(viewMag, kSize);
    ::munmap(viewGrav, kSize);

    std::atomic<bool> stopPub{false};
    std::thread publisher([&] {
        int64_t ts = 1000000000LL;
        float data[16]{};
        while (!stopPub.load(std::memory_order_acquire)) {
            data[0] += 1.0f;
            mgr.publishEvent(mindone::hf::SENSOR_TYPE_GYROSCOPE, 4, ts, data);
            ts += 5000000LL;
        }
    });
    for (int iter = 0; iter < 60; ++iter) {
        const int fd = makeTempBackedFd(kSize);
        int32_t h = -1;
        expect(mgr.registerAshmemChannel(fd, kSize, &h) ==
                       DirectChannelManager::RegisterResult::Ok,
               "stress register");
        ::close(fd);
        int32_t tok = 0;
        expect(mgr.configReport(h, mindone::hf::SENSOR_TYPE_GYROSCOPE, DirectRateLevel::Fast,
                                DirectRateLevel::Fast, &tok, nullptr),
               "stress config");
        std::this_thread::yield();
        mgr.unregisterChannel(h);
    }
    stopPub.store(true, std::memory_order_release);
    publisher.join();
}

}

int main() {
    testRegisterValidationAndZeroing();
    testConfigArbitrationDecimationAndRingWrap();
    testConcurrentSeqlockReaderWriter();
    testSensorTypeMapDirectFlags();
    testJitteryFeedAndConcurrentLifecycle();
    std::printf("PASS sensors direct channel tests (ABI, SIGBUS guard, decimation, seqlock, flags, wait-free)\n");
    return 0;
}
