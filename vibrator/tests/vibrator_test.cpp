/*
 * Copyright (C) 2026 The LineageOS Project
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include "Aw862xxController.h"

#include <atomic>
#include <cassert>
#include <chrono>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <limits>
#include <string>
#include <thread>

namespace fs = std::filesystem;

namespace {

using ::mindone::vibrator::Aw862xxCompositeStep;
using ::mindone::vibrator::Aw862xxController;
using ::mindone::vibrator::Aw862xxEffect;
using ::mindone::vibrator::Aw862xxPrimitive;
using ::mindone::vibrator::Aw862xxStatus;
using ::mindone::vibrator::Aw862xxStrength;

std::string readFile(const fs::path& p) {
    std::ifstream in(p);
    std::string content;
    std::getline(in, content);
    return content;
}

void writeSeedFile(const fs::path& p, const std::string& content) {
    std::ofstream out(p);
    out << content;
}

struct TempSysfs {
    fs::path dir;
    TempSysfs() {
        auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
        dir = fs::temp_directory_path() / ("mindone_vib_test_" + std::to_string(stamp));
        fs::create_directories(dir);
        writeSeedFile(dir / "activate", "0");
        writeSeedFile(dir / "duration", "0");
        writeSeedFile(dir / "gain", "0x80");
    }
    ~TempSysfs() {
        std::error_code ec;
        fs::remove_all(dir, ec);
    }
};

void testAmplitudeMapping() {
    assert(!Aw862xxController::amplitudeToGain(0.0f).has_value());
    assert(!Aw862xxController::amplitudeToGain(-0.1f).has_value());
    assert(!Aw862xxController::amplitudeToGain(1.01f).has_value());
    assert(!Aw862xxController::amplitudeToGain(std::numeric_limits<float>::quiet_NaN()).has_value());
    assert(Aw862xxController::amplitudeToGain(0.001f) == 0x01);
    assert(Aw862xxController::amplitudeToGain(0.5f) == 0x40);
    assert(Aw862xxController::amplitudeToGain(1.0f) == 0x80);
}

void testUnavailableSysfs() {
    Aw862xxController ctrl("/nonexistent/mindone/vibrator/path");
    assert(!ctrl.isAvailable());
    assert(ctrl.off() == Aw862xxStatus::Unavailable);
    assert(ctrl.on(50, nullptr) == Aw862xxStatus::Unavailable);
    assert(ctrl.setAmplitude(0.5f) == Aw862xxStatus::Unavailable);
    int32_t ms = 0;
    assert(ctrl.perform(Aw862xxEffect::Click, Aw862xxStrength::Medium, nullptr, &ms) ==
           Aw862xxStatus::Unavailable);
}

void testOnOffAndAmplitude() {
    TempSysfs sysfs;
    Aw862xxController ctrl(sysfs.dir.string(), 15, 10);
    assert(ctrl.isAvailable());

    assert(ctrl.setAmplitude(0.0f) == Aw862xxStatus::InvalidArgument);
    assert(ctrl.setAmplitude(1.5f) == Aw862xxStatus::InvalidArgument);
    assert(ctrl.setAmplitude(0.5f) == Aw862xxStatus::Ok);
    assert(readFile(sysfs.dir / "gain") == "0x40");

    assert(ctrl.on(0, nullptr) == Aw862xxStatus::InvalidArgument);
    assert(ctrl.on(-5, nullptr) == Aw862xxStatus::InvalidArgument);

    std::atomic<int> completed{0};
    assert(ctrl.on(25, [&] { ++completed; }) == Aw862xxStatus::Ok);
    assert(readFile(sysfs.dir / "gain") == "0x40");
    assert(readFile(sysfs.dir / "duration") == "25");
    assert(readFile(sysfs.dir / "activate") == "1");

    std::this_thread::sleep_for(std::chrono::milliseconds(60));
    assert(completed.load() == 1);

    std::atomic<int> cancelled{0};
    assert(ctrl.on(200, [&] { ++cancelled; }) == Aw862xxStatus::Ok);
    assert(ctrl.off() == Aw862xxStatus::Ok);
    assert(readFile(sysfs.dir / "activate") == "0");
    std::this_thread::sleep_for(std::chrono::milliseconds(40));
    assert(cancelled.load() == 0);
}

void testEffectsAndDoubleClick() {
    TempSysfs sysfs;
    Aw862xxController ctrl(sysfs.dir.string(), 20, 10);

    int32_t dur = 0;
    assert(ctrl.perform(Aw862xxEffect::TextureTick, Aw862xxStrength::Light, nullptr, &dur) ==
           Aw862xxStatus::Ok);
    assert(dur == 10);
    assert(readFile(sysfs.dir / "duration") == "10");
    assert(readFile(sysfs.dir / "gain") == "0x30");
    assert(readFile(sysfs.dir / "activate") == "1");

    assert(ctrl.perform(Aw862xxEffect::Tick, Aw862xxStrength::Strong, nullptr, &dur) ==
           Aw862xxStatus::Ok);
    assert(dur == 10);
    assert(readFile(sysfs.dir / "duration") == "10");
    assert(readFile(sysfs.dir / "gain") == "0x80");

    assert(ctrl.perform(Aw862xxEffect::Click, Aw862xxStrength::Medium, nullptr, &dur) ==
           Aw862xxStatus::Ok);
    assert(dur == 15);
    assert(readFile(sysfs.dir / "duration") == "35");
    assert(readFile(sysfs.dir / "gain") == "0x68");

    assert(ctrl.perform(Aw862xxEffect::HeavyClick, Aw862xxStrength::Strong, nullptr, &dur) ==
           Aw862xxStatus::Ok);
    assert(dur == 20);
    assert(readFile(sysfs.dir / "duration") == "25");
    assert(readFile(sysfs.dir / "gain") == "0x80");

    assert(ctrl.perform(Aw862xxEffect::Thud, Aw862xxStrength::Light, nullptr, &dur) ==
           Aw862xxStatus::Ok);
    assert(dur == 20);
    assert(readFile(sysfs.dir / "duration") == "25");
    assert(readFile(sysfs.dir / "gain") == "0x50");

    assert(ctrl.perform(Aw862xxEffect::Pop, Aw862xxStrength::Medium, nullptr, &dur) ==
           Aw862xxStatus::Ok);
    assert(dur == 15);
    assert(readFile(sysfs.dir / "duration") == "35");
    assert(readFile(sysfs.dir / "gain") == "0x60");

    std::atomic<int> dblDone{0};
    assert(ctrl.perform(Aw862xxEffect::DoubleClick, Aw862xxStrength::Medium,
                        [&] { ++dblDone; }, &dur) == Aw862xxStatus::Ok);
    assert(dur == 30);
    writeSeedFile(sysfs.dir / "activate", "0");
    std::this_thread::sleep_for(std::chrono::milliseconds(60));
    assert(readFile(sysfs.dir / "activate") == "1");
    assert(readFile(sysfs.dir / "duration") == "35");
    assert(dblDone.load() == 1);

    std::atomic<int> dblCancelled{0};
    assert(ctrl.perform(Aw862xxEffect::DoubleClick, Aw862xxStrength::Strong,
                        [&] { ++dblCancelled; }, &dur) == Aw862xxStatus::Ok);
    assert(ctrl.off() == Aw862xxStatus::Ok);
    std::this_thread::sleep_for(std::chrono::milliseconds(45));
    assert(readFile(sysfs.dir / "activate") == "0");
    assert(dblCancelled.load() == 0);

    assert(ctrl.setAmplitude(0.75f) == Aw862xxStatus::Ok);
    assert(ctrl.perform(Aw862xxEffect::Tick, Aw862xxStrength::Light, nullptr, &dur) ==
           Aw862xxStatus::Ok);
    assert(readFile(sysfs.dir / "gain") == "0x40");
    assert(ctrl.on(60, nullptr) == Aw862xxStatus::Ok);
    assert(readFile(sysfs.dir / "gain") == "0x60");
    assert(readFile(sysfs.dir / "duration") == "60");
}

void testComposePrimitives() {
    assert(Aw862xxController::primitiveDurationMs(Aw862xxPrimitive::Noop) == 0);
    assert(Aw862xxController::primitiveDurationMs(Aw862xxPrimitive::Click) == 15);
    assert(Aw862xxController::primitiveDurationMs(Aw862xxPrimitive::Thud) == 20);
    assert(Aw862xxController::primitiveDurationMs(Aw862xxPrimitive::Spin) == 25);
    assert(Aw862xxController::primitiveDurationMs(Aw862xxPrimitive::QuickRise) == 25);
    assert(Aw862xxController::primitiveDurationMs(Aw862xxPrimitive::SlowRise) == 50);
    assert(Aw862xxController::primitiveDurationMs(Aw862xxPrimitive::QuickFall) == 15);
    assert(Aw862xxController::primitiveDurationMs(Aw862xxPrimitive::LightTick) == 10);
    assert(Aw862xxController::primitiveDurationMs(Aw862xxPrimitive::LowTick) == 10);

    Aw862xxController missing("/nonexistent/mindone/vibrator/path");
    assert(missing.compose({Aw862xxCompositeStep{Aw862xxPrimitive::Click, 1.0f, 0}}, nullptr) ==
           Aw862xxStatus::Unavailable);

    TempSysfs sysfs;
    Aw862xxController ctrl(sysfs.dir.string(), 20, 10);

    assert(ctrl.compose({}, nullptr) == Aw862xxStatus::InvalidArgument);
    std::vector<Aw862xxCompositeStep> tooMany(Aw862xxController::kMaxCompositionSize + 1,
                                              Aw862xxCompositeStep{Aw862xxPrimitive::LightTick, 0.5f, 0});
    assert(ctrl.compose(tooMany, nullptr) == Aw862xxStatus::InvalidArgument);
    assert(ctrl.compose({Aw862xxCompositeStep{Aw862xxPrimitive::Click, -0.1f, 0}}, nullptr) ==
           Aw862xxStatus::InvalidArgument);
    assert(ctrl.compose({Aw862xxCompositeStep{Aw862xxPrimitive::Click, 1.1f, 0}}, nullptr) ==
           Aw862xxStatus::InvalidArgument);
    assert(ctrl.compose({Aw862xxCompositeStep{
                                Aw862xxPrimitive::Click,
                                std::numeric_limits<float>::quiet_NaN(), 0}},
                        nullptr) == Aw862xxStatus::InvalidArgument);
    assert(ctrl.compose({Aw862xxCompositeStep{Aw862xxPrimitive::Click, 0.5f, -1}}, nullptr) ==
           Aw862xxStatus::InvalidArgument);
    assert(ctrl.compose({Aw862xxCompositeStep{Aw862xxPrimitive::Click, 0.5f,
                                              Aw862xxController::kMaxCompositionDelayMs + 1}},
                        nullptr) == Aw862xxStatus::InvalidArgument);

    assert(ctrl.on(200, nullptr) == Aw862xxStatus::Ok);
    assert(readFile(sysfs.dir / "activate") == "1");
    std::atomic<int> noopDone{0};
    assert(ctrl.compose({Aw862xxCompositeStep{Aw862xxPrimitive::Noop, 0.0f, 15},
                         Aw862xxCompositeStep{Aw862xxPrimitive::Click, 0.0f, 5}},
                        [&] { ++noopDone; }) == Aw862xxStatus::Ok);
    assert(readFile(sysfs.dir / "activate") == "0");
    std::this_thread::sleep_for(std::chrono::milliseconds(60));
    assert(noopDone.load() == 1);
    assert(readFile(sysfs.dir / "activate") == "0");

    std::atomic<int> seqDone{0};
    assert(ctrl.compose({Aw862xxCompositeStep{Aw862xxPrimitive::Click, 0.5f, 0},
                         Aw862xxCompositeStep{Aw862xxPrimitive::LowTick, 1.0f, 15}},
                        [&] { ++seqDone; }) == Aw862xxStatus::Ok);
    assert(readFile(sysfs.dir / "activate") == "1");
    assert(readFile(sysfs.dir / "duration") == "35");
    assert(readFile(sysfs.dir / "gain") == "0x40");

    std::this_thread::sleep_for(std::chrono::milliseconds(80));
    assert(seqDone.load() == 1);
    assert(readFile(sysfs.dir / "duration") == "10");
    assert(readFile(sysfs.dir / "gain") == "0x48");

    std::atomic<int> cancelled{0};
    assert(ctrl.compose({Aw862xxCompositeStep{Aw862xxPrimitive::Noop, 0.0f, 120},
                         Aw862xxCompositeStep{Aw862xxPrimitive::Thud, 1.0f, 0}},
                        [&] { ++cancelled; }) == Aw862xxStatus::Ok);
    assert(ctrl.off() == Aw862xxStatus::Ok);
    std::this_thread::sleep_for(std::chrono::milliseconds(40));
    assert(cancelled.load() == 0);
    assert(readFile(sysfs.dir / "activate") == "0");
}

void testLateSysfsAvailability() {
    auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
    fs::path dir = fs::temp_directory_path() / ("mindone_vib_late_" + std::to_string(stamp));
    std::error_code ec;
    fs::remove_all(dir, ec);

    Aw862xxController ctrl(dir.string(), 15, 10);
    assert(!ctrl.isAvailable());
    assert(ctrl.on(25, nullptr) == Aw862xxStatus::Unavailable);

    fs::create_directories(dir);
    writeSeedFile(dir / "activate", "0");
    writeSeedFile(dir / "duration", "0");
    writeSeedFile(dir / "gain", "0x80");

    assert(ctrl.isAvailable());
    assert(ctrl.on(25, nullptr) == Aw862xxStatus::Ok);
    assert(readFile(dir / "duration") == "25");
    assert(readFile(dir / "activate") == "1");
    assert(ctrl.off() == Aw862xxStatus::Ok);
    assert(readFile(dir / "activate") == "0");

    fs::remove_all(dir, ec);
}

}

int main() {
    testAmplitudeMapping();
    testUnavailableSysfs();
    testLateSysfsAvailability();
    testOnOffAndAmplitude();
    testEffectsAndDoubleClick();
    testComposePrimitives();
    std::cout << "PASS: AW862xx vibrator controller unit tests\n";
    return 0;
}
