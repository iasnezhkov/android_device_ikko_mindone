// SPDX-FileCopyrightText: 2026 The LineageOS Project
// SPDX-License-Identifier: Apache-2.0

#include "CallbackSlot.h"

#include <atomic>
#include <cassert>
#include <chrono>
#include <memory>
#include <thread>

using mindone::gnss::CallbackSlot;
using mindone::gnss::callbacksInFlight;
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

    return 0;
}
