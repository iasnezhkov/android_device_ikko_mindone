// SPDX-FileCopyrightText: 2026 The LineageOS Project
// SPDX-License-Identifier: Apache-2.0

#include "SensorOwner.h"

#include <cassert>
#include <chrono>
#include <memory>
#include <vector>

using mindone::camera::HandoverSteps;
using mindone::camera::SensorOwner;
using mindone::camera::retryHandover;

int main() {
    using Clock = SensorOwner::Clock;
    Clock::time_point fakeNow = Clock::time_point(std::chrono::seconds(100));
    auto owner = std::make_shared<SensorOwner>(SensorOwner::kTiming, [&] { return fakeNow; });

    bool absent = true;
    auto h0 = owner->acquire("0", &absent);
    assert(h0 && !absent && !h0->handover() && h0->name() == "0");

    auto h0Nested = owner->acquire("0", &absent);
    assert(h0Nested && !absent && !h0Nested->handover());

    auto conflict = owner->acquire("1", &absent);
    assert(!conflict && !absent);

    owner->setAbsent({"1"});
    assert(owner->absent("1") && !owner->absent("0"));
    auto missing = owner->acquire("1", &absent);
    assert(!missing && absent);
    owner->setAbsent({});

    h0Nested.reset();
    assert(!owner->acquire("1", &absent));

    h0.reset();
    fakeNow += std::chrono::milliseconds(500);

    auto h1 = owner->acquire("1", &absent);
    assert(h1 && !absent && h1->handover());
    assert(h1->previous() == "0");
    assert(h1->settled() == Clock::time_point(std::chrono::seconds(100)) + SensorOwner::kTiming.settle);

    h1.reset();
    fakeNow += SensorOwner::kTiming.window + std::chrono::milliseconds(1);
    auto h0Late = owner->acquire("0", &absent);
    assert(h0Late && !absent && !h0Late->handover());

    h0Late.reset();
    fakeNow += std::chrono::milliseconds(100);
    auto h0Same = owner->acquire("0", &absent);
    assert(h0Same && !absent && !h0Same->handover());
    h0Same.reset();

    {
        Clock::time_point t = Clock::time_point(std::chrono::seconds(10));
        int closes = 0;
        int reopens = 0;
        int configures = 0;
        std::vector<Clock::duration> sleeps;
        HandoverSteps steps{
                .configure = [&] { return (++configures) < 2; },
                .close = [&] { ++closes; },
                .reopen = [&] { return (++reopens) >= 2; },
                .now = [&] { return t; },
                .sleep = [&](Clock::duration d) {
                    sleeps.push_back(d);
                    t += d;
                },
        };
        auto outcome = retryHandover(steps, SensorOwner::kTiming, t + std::chrono::seconds(1));
        assert(outcome.open && outcome.reopens == 2);
        assert(closes == 2 && reopens == 3 && configures == 2);
        assert(sleeps.size() == 3);
        assert(sleeps[0] == std::chrono::milliseconds(40));
        assert(sleeps[1] == std::chrono::milliseconds(80));
        assert(sleeps[2] == std::chrono::milliseconds(160));
    }

    {
        Clock::time_point t = Clock::time_point(std::chrono::seconds(20));
        int closes = 0;
        HandoverSteps steps{
                .configure = [] { return true; },
                .close = [&] { ++closes; },
                .reopen = [] { return false; },
                .now = [&] { return t; },
                .sleep = [&](Clock::duration d) { t += d; },
        };
        auto immediate = retryHandover(steps, SensorOwner::kTiming, t + std::chrono::milliseconds(10));
        assert(immediate.open && immediate.reopens == 0 && closes == 0);

        auto exhausted = retryHandover(steps, SensorOwner::kTiming, t + std::chrono::milliseconds(300));
        assert(!exhausted.open && exhausted.reopens == 0 && closes == 1);
    }

    return 0;
}
