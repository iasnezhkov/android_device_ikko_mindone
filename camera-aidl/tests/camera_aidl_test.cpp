// SPDX-FileCopyrightText: 2026 The LineageOS Project
// SPDX-License-Identifier: Apache-2.0

#include "CameraPolicy.h"
#include "ColorCorrectionPolicy.h"
#include "FlushWatchdog.h"
#include "HighFpsPolicy.h"
#include "SensorOwner.h"
#include "ZslPolicy.h"

#include <array>
#include <atomic>
#include <cassert>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <memory>
#include <mutex>
#include <set>
#include <string>
#include <thread>
#include <vector>

using mindone::camera::ColorCorrectionAction;
using mindone::camera::ColorCorrectionTracker;
using mindone::camera::HandoverSteps;
using mindone::camera::SensorOwner;
using mindone::camera::kDefaultStillJpegQuality;
using mindone::camera::kDefaultThumbnailJpegQuality;
using mindone::camera::kDngColorMatrix1;
using mindone::camera::kDngColorMatrix2;
using mindone::camera::kDngForwardMatrix1;
using mindone::camera::kDngForwardMatrix2;
using mindone::camera::colorCorrectionRequestAction;
using mindone::camera::kColorCorrectionModeCct;
using mindone::camera::kColorCorrectionModeFast;
using mindone::camera::kColorCorrectionModeHighQuality;
using mindone::camera::kColorCorrectionModeTransformMatrix;
using mindone::camera::kDngMatrixDenom;
using mindone::camera::retryHandover;
using mindone::camera::validOutputStreamBuffer;
using mindone::camera::validStreamUseCase;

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

    {
        for (int64_t uc = 0; uc <= 5; ++uc) {
            assert(validStreamUseCase(uc));
        }
        assert(!validStreamUseCase(-1));
        assert(!validStreamUseCase(6));
        assert(!validStreamUseCase(0x10000));

        const std::set<int32_t> configured = {0, 2};
        assert(validOutputStreamBuffer(configured, 0, 1, true));
        assert(validOutputStreamBuffer(configured, 2, 0, false));
        assert(!validOutputStreamBuffer(configured, -1, 0, true));
        assert(!validOutputStreamBuffer(configured, 1, 1, false));
        assert(!validOutputStreamBuffer(configured, 0, 0, true));

        assert(kDefaultStillJpegQuality == 96);
        assert(kDefaultThumbnailJpegQuality == 90);

        auto matVec = [](const std::array<int32_t, 9>& m, const std::array<double, 3>& v) {
            std::array<double, 3> out = {0.0, 0.0, 0.0};
            for (size_t r = 0; r < 3; ++r) {
                for (size_t c = 0; c < 3; ++c) {
                    out[r] += (static_cast<double>(m[r * 3 + c]) / kDngMatrixDenom) * v[c];
                }
            }
            return out;
        };
        const std::array<double, 3> ones = {1.0, 1.0, 1.0};
        const std::array<double, 3> d50 = {0.96422, 1.00000, 0.82521};
        const std::array<double, 3> d65 = {0.95047, 1.00000, 1.08883};
        const std::array<double, 3> stda = {1.09850, 1.00000, 0.35585};
        for (const auto& fm : {kDngForwardMatrix1, kDngForwardMatrix2}) {
            const auto mapped = matVec(fm, ones);
            for (size_t i = 0; i < 3; ++i) {
                assert(std::fabs(mapped[i] - d50[i]) < 1e-4);
            }
        }
        const auto n1 = matVec(kDngColorMatrix1, d65);
        assert(n1[0] > 0.2 && n1[1] > 0.9 && n1[2] > 0.2);
        assert(n1[1] / n1[0] > 2.0 && n1[1] / n1[0] < 3.0);
        assert(n1[1] / n1[2] > 1.5 && n1[1] / n1[2] < 2.5);
        const auto n2 = matVec(kDngColorMatrix2, stda);
        assert(n2[0] > 0.2 && n2[1] > 0.9 && n2[2] > 0.15);
        assert(n2[1] / n2[0] > 1.3 && n2[1] / n2[0] < 2.2);
        assert(n2[1] / n2[2] > 2.8 && n2[1] / n2[2] < 4.5);

        assert(SensorOwner::kTiming.settle == std::chrono::milliseconds(15));

        using mindone::camera::ZslStreamSummary;
        using mindone::camera::zslEligibleSession;
        using mindone::camera::zslEligibleStillRequest;
        const std::vector<ZslStreamSummary> photoStreams = {
                {true, 34, 1440, 1080, 0},
                {true, 33, 4096, 3072, 0},
        };
        assert(zslEligibleSession(true, photoStreams, false));
        assert(!zslEligibleSession(false, photoStreams, false));
        assert(!zslEligibleSession(true, photoStreams, true));
        const std::vector<ZslStreamSummary> videoStreams = {
                {true, 34, 1920, 1080, mindone::camera::kUsageVideoEncoder},
                {true, 33, 4096, 3072, 0},
        };
        assert(!zslEligibleSession(true, videoStreams, false));
        const std::vector<ZslStreamSummary> maxResStreams = {
                {true, 34, 1440, 1080, 0},
                {true, 33, 8192, 6144, 0},
        };
        assert(!zslEligibleSession(true, maxResStreams, false));
        using mindone::camera::ZslRequestAction;
        using mindone::camera::ZslVendorTag;
        using mindone::camera::kMtkZslExpectedTag;
        using mindone::camera::kMtkZslName;
        using mindone::camera::kMtkZslSection;
        using mindone::camera::kMtkZslTagTypeByte;
        using mindone::camera::resolveMtkZslModeTag;
        using mindone::camera::zslRequestAction;

        assert(kMtkZslExpectedTag == 0x800b000a);
        assert(resolveMtkZslModeTag({}) == 0);
        assert(resolveMtkZslModeTag({
                       {"com.mediatek.hdrfeature", "zsl.mode", 0x8003000a, kMtkZslTagTypeByte},
                       {kMtkZslSection, kMtkZslName, 0x800b000a, 1},
               }) == 0);
        assert(resolveMtkZslModeTag({
                       {"com.mediatek.hdrfeature", "zsl.mode", 0x8003000a, kMtkZslTagTypeByte},
                       {kMtkZslSection, kMtkZslName, 0x800b000a, kMtkZslTagTypeByte},
               }) == 0x800b000a);

        assert(zslEligibleStillRequest(2, 1, 1, 0, 0, 0, 2, 0, false, 2, 0));
        assert(zslEligibleStillRequest(2, 1, 2, 0, 0, 0, 2, 0, false, 2, 0));
        assert(!zslEligibleStillRequest(2, 1, 2, 0, 0, 0, 4, 0, false, 2, 0));
        assert(zslEligibleStillRequest(2, 1, 1, 0, 0, 0, 4, 0, false, 2, 0));
        assert(!zslEligibleStillRequest(2, 1, 1, 0, 0, 0, 1, 0, false, 2, 0));
        assert(!zslEligibleStillRequest(2, 1, 1, 0, 0, 0, 5, 0, false, 2, 0));
        assert(!zslEligibleStillRequest(2, 1, 2, 0, 0, 0, 5, 0, false, 2, 0));
        assert(!zslEligibleStillRequest(2, 1, 1, 0, 0, 0, 2, 1, false, 2, 0));
        assert(!zslEligibleStillRequest(2, 1, 1, 0, 0, 0, 2, 0, true, 2, 0));
        assert(!zslEligibleStillRequest(1, 1, 1, 0, 0, 0));
        assert(!zslEligibleStillRequest(2, 0, 1, 0, 0, 0));
        assert(!zslEligibleStillRequest(2, 2, 1, 0, 0, 0));
        assert(!zslEligibleStillRequest(2, 1, 0, 0, 0, 0));
        assert(!zslEligibleStillRequest(2, 1, 3, 0, 0, 0));
        assert(!zslEligibleStillRequest(2, 1, 4, 0, 0, 0));
        assert(!zslEligibleStillRequest(2, 1, 5, 0, 0, 0));
        assert(!zslEligibleStillRequest(2, 1, 1, 1, 0, 0));
        assert(!zslEligibleStillRequest(2, 1, 2, 2, 0, 0));
        assert(!zslEligibleStillRequest(2, 1, 1, 0, 1, 0));
        assert(!zslEligibleStillRequest(2, 1, 1, 0, 0, 1));
        assert(zslEligibleStillRequest(2, 1, 1, 0, 0, 0, 2, 0, false, 2, 0));
        assert(zslEligibleStillRequest(2, 1, 1, 0, 0, 0, 2, 0, false, 4, 0));
        assert(!zslEligibleStillRequest(2, 1, 1, 0, 0, 0, 2, 0, false, 0, 0));
        assert(!zslEligibleStillRequest(2, 1, 1, 0, 0, 0, 2, 0, false, 1, 0));
        assert(!zslEligibleStillRequest(2, 1, 1, 0, 0, 0, 2, 0, false, 3, 0));
        assert(!zslEligibleStillRequest(2, 1, 1, 0, 0, 0, 2, 0, false, 5, 0));
        assert(!zslEligibleStillRequest(2, 1, 1, 0, 0, 0, 2, 0, false, 6, 0));
        assert(!zslEligibleStillRequest(2, 1, 1, 0, 0, 0, 2, 0, false, 2, 1));
        assert(!zslEligibleStillRequest(2, 1, 1, 0, 0, 0, 2, 0, false, 4, 1));
        assert(!zslEligibleStillRequest(2, 1, 1, 0, 0, 0, 2, 0, false, 2, 0, 0));
        assert(!zslEligibleStillRequest(2, 1, 1, 0, 0, 0, 2, 0, false, 2, 0, 4, 319, 320));
        assert(zslEligibleStillRequest(2, 1, 1, 0, 0, 0, 2, 0, false, 2, 0, 4, 320, 320));

        {
            using mindone::camera::ZslFocusState;
            constexpr int64_t kMs = 1000000;
            ZslFocusState st;
            st.reset(1000 * kMs);
            auto snap = st.snapshot(1500 * kMs, false, 0);
            assert(snap.settledMs == 0);
            assert(!zslEligibleStillRequest(2, 1, 1, 0, 0, 0, snap.aeState, 0, false, snap.afState,
                                            snap.lensState, snap.afMode, snap.settledMs, 320));

            st.onResult(1400 * kMs, true, 2, true, 2, true, 0, true, 2.0f);
            assert(st.snapshot(1401 * kMs, false, 0).settledMs == 1);
            assert(st.snapshot(1720 * kMs, false, 0).settledMs == 320);

            st.reset(1000 * kMs);
            st.onResult(1100 * kMs, true, 2, true, 3, true, 1, true, 2.0f);
            st.onResult(1250 * kMs, true, 2, true, 4, true, 0, true, 3.5f);
            snap = st.snapshot(1420 * kMs, false, 0);
            assert(snap.settledMs == 170);
            assert(!zslEligibleStillRequest(2, 1, 1, 0, 0, 0, snap.aeState, 0, false, snap.afState,
                                            snap.lensState, snap.afMode, snap.settledMs, 320));
            snap = st.snapshot(1570 * kMs, false, 0);
            assert(snap.settledMs == 320);
            assert(zslEligibleStillRequest(2, 1, 1, 0, 0, 0, snap.aeState, 0, false, snap.afState,
                                           snap.lensState, snap.afMode, snap.settledMs, 320));

            st.onResult(1600 * kMs, false, 0, false, 0, false, 0, true, 3.53f);
            assert(st.snapshot(1600 * kMs, false, 0).settledMs == 350);

            st.onResult(1630 * kMs, false, 0, false, 0, false, 0, true, 3.56f);
            assert(st.snapshot(1650 * kMs, false, 0).settledMs == 0);
            st.onResult(1660 * kMs, false, 0, false, 0, false, 0, true, 3.56f);
            assert(st.snapshot(1980 * kMs, false, 0).settledMs == 320);

            st.onRequest(2000 * kMs, true, 1, false, 0, true, 1, true, {100, 100, 300, 300, 1000});
            assert(st.snapshot(2050 * kMs, false, 0).settledMs == 0);
            st.onResult(2100 * kMs, true, 2, true, 4, true, 0, true, 3.56f);
            assert(st.snapshot(2419 * kMs, false, 0).settledMs == 319);
            assert(st.snapshot(2420 * kMs, false, 0).settledMs == 320);

            st.onRequest(2450 * kMs, true, 0, false, 0, true, 1, true, {100, 100, 300, 300, 1000});
            assert(st.snapshot(2450 * kMs, false, 0).settledMs == 350);

            st.onRequest(2500 * kMs, true, 0, false, 0, true, 1, true, {500, 500, 700, 700, 1000});
            assert(st.snapshot(2550 * kMs, false, 0).settledMs == 0);
            st.onResult(2600 * kMs, true, 2, true, 4, true, 0, true, 3.56f);
            assert(st.snapshot(2920 * kMs, false, 0).settledMs == 320);

            st.onRequest(3000 * kMs, false, 0, false, 0, false, 0, true, {0, 0, 0, 0, 0});
            assert(st.snapshot(3050 * kMs, false, 0).settledMs == 0);
            st.onResult(3100 * kMs, true, 2, true, 2, true, 0, true, 3.56f);
            st.onRequest(3450 * kMs, false, 0, false, 0, false, 0, true, {0, 0, 4096, 3072, 0});
            assert(st.snapshot(3450 * kMs, false, 0).settledMs == 350);

            st.onRequest(3500 * kMs, false, 0, false, 0, true, 0, false, {});
            snap = st.snapshot(4000 * kMs, true, 0);
            assert(snap.settledMs == 0);
            assert(!zslEligibleStillRequest(2, 1, 1, 0, 0, 0, snap.aeState, 0, false, snap.afState,
                                            snap.lensState, snap.afMode, snap.settledMs, 320));

            st.onRequest(4100 * kMs, false, 0, false, 0, true, 4, false, {});
            assert(st.snapshot(4150 * kMs, false, 0).settledMs == 0);
            st.onResult(4200 * kMs, true, 2, true, 2, true, 0, true, 3.56f);
            assert(st.snapshot(4520 * kMs, false, 0).settledMs == 320);

            st.onResult(4600 * kMs, true, 1, false, 0, false, 0, false, 0.0f);
            assert(st.snapshot(4650 * kMs, false, 0).settledMs == 0);
        }

        assert(zslRequestAction(true, true, 1, true) == ZslRequestAction::Keep);
        assert(zslRequestAction(true, true, 1, false) == ZslRequestAction::Disable);
        assert(zslRequestAction(false, true, 1, true) == ZslRequestAction::Disable);
        assert(zslRequestAction(true, true, 0, true) == ZslRequestAction::Keep);
        assert(zslRequestAction(true, false, 0, true) == ZslRequestAction::Keep);
        assert(zslRequestAction(false, false, 0, false) == ZslRequestAction::Keep);
    }

    {
        std::mutex m;
        std::condition_variable cv;
        std::atomic<int> fires{0};
        std::string lastOp;
        int64_t lastElapsed = -1;
        mindone::camera::CallWatchdog wd([&](const char* op, int64_t elapsedMs) {
            {
                std::lock_guard<std::mutex> lock(m);
                lastOp = op;
                lastElapsed = elapsedMs;
            }
            fires.fetch_add(1);
            cv.notify_all();
        });

        {
            auto disabled = wd.arm("disabled", std::chrono::milliseconds(0));
            auto quick = wd.arm("quick", std::chrono::milliseconds(100));
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(120));
        assert(fires.load() == 0);

        {
            auto stalled = wd.arm("flush", std::chrono::milliseconds(30));
            std::unique_lock<std::mutex> lock(m);
            const bool fired = cv.wait_for(lock, std::chrono::milliseconds(500),
                                           [&] { return fires.load() == 1; });
            assert(fired);
            assert(lastOp == "flush");
            assert(lastElapsed >= 25);
        }
    }

    {
        ColorCorrectionTracker tracker;
        ColorCorrectionAction act =
                colorCorrectionRequestAction(&tracker, false, 0, true, true);
        assert(!act.any() && !act.dropTransform && !act.dropGains);
        assert(!tracker.modeKnown && !tracker.sawTransformMatrix);

        act = colorCorrectionRequestAction(&tracker, true, kColorCorrectionModeFast, false, false);
        assert(!act.any());
        assert(tracker.modeKnown && !tracker.sawTransformMatrix);

        act = colorCorrectionRequestAction(&tracker, true, kColorCorrectionModeFast, true, true);
        assert(!act.any());

        act = colorCorrectionRequestAction(&tracker, true, kColorCorrectionModeTransformMatrix,
                                           true, true);
        assert(!act.any());
        assert(tracker.sawTransformMatrix);

        act = colorCorrectionRequestAction(&tracker, true, kColorCorrectionModeTransformMatrix,
                                           true, true);
        assert(!act.any());

        act = colorCorrectionRequestAction(&tracker, true, kColorCorrectionModeFast, true, true);
        assert(act.dropTransform && act.dropGains);

        act = colorCorrectionRequestAction(&tracker, false, 0, true, true);
        assert(act.dropTransform && act.dropGains);
        assert(tracker.mode == kColorCorrectionModeFast);

        act = colorCorrectionRequestAction(&tracker, false, 0, false, false);
        assert(!act.any());

        act = colorCorrectionRequestAction(&tracker, true, kColorCorrectionModeHighQuality, true,
                                           true);
        assert(act.dropTransform && act.dropGains);

        act = colorCorrectionRequestAction(&tracker, true, kColorCorrectionModeCct, true, true);
        assert(act.dropTransform && act.dropGains);

        act = colorCorrectionRequestAction(&tracker, true, kColorCorrectionModeTransformMatrix,
                                           true, true);
        assert(!act.any());
    }

    {
        ColorCorrectionTracker manual;
        ColorCorrectionAction act = colorCorrectionRequestAction(
                &manual, true, kColorCorrectionModeTransformMatrix, true, true);
        assert(!act.any() && manual.sawTransformMatrix);
        act = colorCorrectionRequestAction(&manual, true, kColorCorrectionModeFast, true, true);
        assert(act.dropTransform && act.dropGains);

        ColorCorrectionTracker reopened;
        act = colorCorrectionRequestAction(&reopened, true, kColorCorrectionModeFast, true, true);
        assert(!act.any());
        assert(!reopened.sawTransformMatrix);

        act = colorCorrectionRequestAction(&reopened, false, 0, true, true);
        assert(!act.any());
        act = colorCorrectionRequestAction(&reopened, true, kColorCorrectionModeHighQuality, true,
                                           true);
        assert(!act.any());
        act = colorCorrectionRequestAction(&reopened, true, kColorCorrectionModeCct, true, true);
        assert(!act.any());
    }

    {
        ColorCorrectionTracker session;
        ColorCorrectionAction act = colorCorrectionRequestAction(
                &session, true, kColorCorrectionModeTransformMatrix, true, true);
        assert(!act.any() && session.sawTransformMatrix);
        act = colorCorrectionRequestAction(&session, true, kColorCorrectionModeFast, true, true);
        assert(act.dropTransform && act.dropGains);

        session = {};
        assert(!session.modeKnown && !session.sawTransformMatrix);
        assert(session.mode == kColorCorrectionModeTransformMatrix);
        act = colorCorrectionRequestAction(&session, true, kColorCorrectionModeFast, true, true);
        assert(!act.any());
        act = colorCorrectionRequestAction(&session, false, 0, true, true);
        assert(!act.any());

        act = colorCorrectionRequestAction(&session, true, kColorCorrectionModeTransformMatrix,
                                           true, true);
        assert(!act.any() && session.sawTransformMatrix);
        act = colorCorrectionRequestAction(&session, true, kColorCorrectionModeFast, true, false);
        assert(act.dropTransform && !act.dropGains);
        act = colorCorrectionRequestAction(&session, true, kColorCorrectionModeFast, false, true);
        assert(!act.dropTransform && act.dropGains);
    }

    {
        using mindone::camera::FpsRange;
        using mindone::camera::HighFpsSessionState;
        using mindone::camera::clampAeTargetFpsRange;
        using mindone::camera::highFpsSessionActive;
        using mindone::camera::kHighFps;
        using mindone::camera::kNormalMaxFps;

        FpsRange out{};
        assert(clampAeTargetFpsRange(false, 60, 60, &out));
        assert(out == (FpsRange{kNormalMaxFps, kNormalMaxFps}));

        assert(clampAeTargetFpsRange(false, 30, 60, &out));
        assert(out == (FpsRange{kNormalMaxFps, kNormalMaxFps}));

        assert(clampAeTargetFpsRange(false, 15, 60, &out));
        assert(out == (FpsRange{15, kNormalMaxFps}));

        assert(clampAeTargetFpsRange(false, 5, 120, &out));
        assert(out == (FpsRange{5, kNormalMaxFps}));

        assert(!clampAeTargetFpsRange(false, 15, 30, &out));
        assert(out == (FpsRange{15, 30}));

        assert(!clampAeTargetFpsRange(false, 30, 30, &out));
        assert(out == (FpsRange{30, 30}));

        assert(!clampAeTargetFpsRange(false, 10, 24, &out));
        assert(out == (FpsRange{10, 24}));

        assert(!clampAeTargetFpsRange(true, 60, 60, &out));
        assert(out == (FpsRange{kHighFps, kHighFps}));

        assert(!clampAeTargetFpsRange(true, 30, 60, &out));
        assert(out == (FpsRange{30, kHighFps}));

        assert(!clampAeTargetFpsRange(true, 15, 30, &out));
        assert(out == (FpsRange{15, 30}));

        assert(highFpsSessionActive(true, true, true, false, 0, false));
        assert(!highFpsSessionActive(false, true, false, false, 0, false));
        assert(!highFpsSessionActive(true, false, false, false, 0, false));
        assert(!highFpsSessionActive(true, true, false, false, 0, false));
        assert(highFpsSessionActive(true, true, false, true, 1, false));
        assert(!highFpsSessionActive(true, true, false, true, 0, false));
        assert(highFpsSessionActive(false, false, false, false, 0, true));

        HighFpsSessionState hfps;
        assert(!hfps.active);
        assert(hfps.clampRange(60, 60, &out));
        assert(out == (FpsRange{30, 30}));

        hfps.configure(highFpsSessionActive(true, true, true, false, 0));
        assert(hfps.active);
        assert(!hfps.clampRange(60, 60, &out));
        assert(out == (FpsRange{60, 60}));
        assert(!hfps.clampRange(30, 60, &out));
        assert(out == (FpsRange{30, 60}));

        hfps.configure(highFpsSessionActive(false, true, false, false, 0));
        assert(!hfps.active);
        assert(hfps.clampRange(60, 60, &out));
        assert(out == (FpsRange{30, 30}));
        assert(hfps.clampRange(15, 60, &out));
        assert(out == (FpsRange{15, 30}));
        assert(!hfps.clampRange(15, 30, &out));
        assert(out == (FpsRange{15, 30}));

        hfps.configure(true);
        assert(hfps.active);
        hfps.reset();
        assert(!hfps.active);
        assert(hfps.clampRange(60, 60, &out));
        assert(out == (FpsRange{30, 30}));

        using mindone::camera::HighFpsStreamSummary;
        using mindone::camera::highFpsStreamsEligible;
        using mindone::camera::kHighFpsUsageVideoEncoder;
        using mindone::camera::kHighFpsUseCaseVideoRecord;
        assert(highFpsStreamsEligible(true, {
                {true, 34, 1920, 1080, 0, 1},
                {true, 34, 1920, 1080, kHighFpsUsageVideoEncoder, 3},
        }));
        assert(highFpsStreamsEligible(true, {
                {true, 34, 1920, 1080, 0, 1},
                {true, 34, 1920, 1080, kHighFpsUsageVideoEncoder, 0},
                {true, 33, 4096, 3072, 0, 2},
        }));
        assert(highFpsStreamsEligible(true, {
                {true, 34, 1920, 1080, 0, kHighFpsUseCaseVideoRecord},
                {true, 33, 4096, 3072, 0, 2},
        }));
        assert(highFpsStreamsEligible(true, {
                {true, 34, 1920, 1080, 0, 1},
        }));
        assert(!highFpsStreamsEligible(true, {
                {true, 34, 1440, 1080, 0, 1},
                {true, 33, 4096, 3072, 0, 2},
        }));
        assert(!highFpsStreamsEligible(true, {
                {true, 34, 1920, 1080, 0, 0},
                {true, 33, 1920, 1080, 0, 0},
        }));
        assert(!highFpsStreamsEligible(true, {
                {false, 35, 1920, 1080, 0, 0},
                {true, 34, 1920, 1080, kHighFpsUsageVideoEncoder, 3},
        }));
        assert(!highFpsStreamsEligible(true, {
                {true, 34, 4096, 3072, kHighFpsUsageVideoEncoder, 3},
        }));
    }

    {
        auto owner = std::make_shared<mindone::camera::SensorOwner>();
        assert(!owner->inUse());
        bool absent = false;
        auto hold0 = owner->acquire("device@1.1/internal/0", &absent);
        assert(hold0 && !absent && owner->inUse());
        auto hold0b = owner->acquire("device@1.1/internal/0", &absent);
        assert(hold0b && !absent && owner->inUse());
        assert(!owner->acquire("device@1.1/internal/1", &absent) && !absent);
        hold0.reset();
        assert(owner->inUse());
        hold0b.reset();
        assert(!owner->inUse());
    }

    return 0;
}
