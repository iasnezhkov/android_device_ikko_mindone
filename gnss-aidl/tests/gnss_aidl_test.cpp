// SPDX-FileCopyrightText: 2026 The LineageOS Project
// SPDX-License-Identifier: Apache-2.0

#include "CallbackSlot.h"
#include "MeasurementInterval.h"

#include <atomic>
#include <cassert>
#include <chrono>
#include <cstdlib>
#include <limits>
#include <memory>
#include <thread>

static void check(bool condition) {
    if (!condition)
        std::abort();
}

using mindone::gnss::CallbackSlot;
using mindone::gnss::MeasurementThrottle;
using mindone::gnss::callbacksInFlight;
using mindone::gnss::clampIntervalMs;
using mindone::gnss::effectiveIntervalMs;
using mindone::gnss::extensionError;
using mindone::gnss::extensionStatus;

struct DummyCallback {
    std::atomic<int> calls{0};
    void invoke() { calls.fetch_add(1); }
};

int main() {
    assert(extensionError().isOk() == false);
    assert(extensionError().getServiceSpecificError() ==
           aidl::android::hardware::gnss::IGnss::ERROR_GENERIC);
    assert(extensionError(42).getServiceSpecificError() == 42);

    assert(extensionStatus(android::hardware::Return<void>(true)).isOk());
    assert(!extensionStatus(android::hardware::Return<void>::transportError()).isOk());
    assert(extensionStatus(android::hardware::Return<bool>(true, true)).isOk());
    assert(!extensionStatus(android::hardware::Return<bool>(false, true)).isOk());
    assert(!extensionStatus(android::hardware::Return<bool>::transportError()).isOk());

    auto target = std::make_shared<DummyCallback>();
    auto slot = std::make_shared<CallbackSlot<DummyCallback>>(target);

    assert(callbacksInFlight.load() == 0);
    auto h1 = slot->get();
    auto h2 = slot->get();
    assert(h1 && h2);
    assert(callbacksInFlight.load() == 2);
    h1->invoke();
    h2->invoke();
    assert(target->calls.load() == 2);

    std::atomic<bool> invalidated{false};
    std::thread invalidator([&] {
        slot->invalidate();
        invalidated.store(true, std::memory_order_release);
    });

    std::this_thread::sleep_for(std::chrono::milliseconds(30));
    assert(!invalidated.load(std::memory_order_acquire));
    assert(slot->get() == nullptr);

    h1.reset();
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
    assert(!invalidated.load(std::memory_order_acquire));
    assert(callbacksInFlight.load() == 1);

    h2.reset();
    invalidator.join();
    assert(invalidated.load(std::memory_order_acquire));
    assert(callbacksInFlight.load() == 0);
    assert(slot->get() == nullptr);

    check(clampIntervalMs(0) == 1000);
    check(clampIntervalMs(500) == 1000);
    check(clampIntervalMs(1000) == 1000);
    check(clampIntervalMs(2000) == 2000);
    check(effectiveIntervalMs(4000, false, 1000) == 4000);
    check(effectiveIntervalMs(4000, true, 1000) == 1000);
    check(effectiveIntervalMs(4000, true, 2000) == 2000);
    check(effectiveIntervalMs(2000, true, 5000) == 2000);
    check(effectiveIntervalMs(2000, true, 0) == 1000);

    {
        MeasurementThrottle t2000(2000);
        constexpr int64_t kSec = 1000000000LL;
        bool ok = t2000.shouldDispatch(0, false, 1000);
        check(ok);
        ok = t2000.shouldDispatch(1 * kSec, false, 1000);
        check(!ok);
        ok = t2000.shouldDispatch(1995000000LL, false, 1000);
        check(ok);
        ok = t2000.shouldDispatch(2995000000LL, false, 1000);
        check(!ok);
        ok = t2000.shouldDispatch(3994000000LL, false, 1000);
        check(ok);
        ok = t2000.shouldDispatch(4994000000LL, true, 1000);
        check(ok);
        ok = t2000.shouldDispatch(5994000000LL, true, 1000);
        check(ok);
        ok = t2000.shouldDispatch(6994000000LL, false, 1000);
        check(!ok);
        ok = t2000.shouldDispatch(7994000000LL, false, 1000);
        check(ok);
        ok = t2000.shouldDispatch(1000000000LL, false, 1000);
        check(ok);
    }

    {
        MeasurementThrottle t4000(4000);
        bool ok = t4000.shouldDispatch(1000000000LL, false, 1000);
        check(ok);
        ok = t4000.shouldDispatch(1998000000LL, false, 1000);
        check(!ok);
        ok = t4000.shouldDispatch(2995000000LL, false, 1000);
        check(!ok);
        ok = t4000.shouldDispatch(3997000000LL, false, 1000);
        check(!ok);
        ok = t4000.shouldDispatch(4992000000LL, false, 1000);
        check(ok);
    }

    {
        MeasurementThrottle t1000(500);
        bool ok = t1000.shouldDispatch(0, false, 1000);
        check(ok);
        ok = t1000.shouldDispatch(100000000LL, false, 1000);
        check(ok);
        ok = t1000.shouldDispatch(std::numeric_limits<int64_t>::max(), false, 1000);
        check(ok);
    }

    return 0;
}
