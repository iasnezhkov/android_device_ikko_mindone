/*
 * SPDX-FileCopyrightText: 2026 The LineageOS Project
 * SPDX-License-Identifier: Apache-2.0
 */
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <iostream>
#include <sstream>
#include <string>
#include <vector>

#include "MagCalibrator.h"
#include "SensorTypeMap.h"

namespace {

size_t checks = 0;

void require(bool condition, const char* label) {
    ++checks;
    if (!condition) {
        std::cerr << "FAIL: " << label << '\n';
        std::exit(1);
    }
}

float detNoise(uint32_t seed) {
    seed ^= seed << 13;
    seed ^= seed >> 17;
    seed ^= seed << 5;
    return (static_cast<float>(seed & 0xffffu) / 32768.0f - 1.0f);
}

void testSensorTypeMap() {
    require(!mindone::hf::lookupSensorTypeInfo(mindone::hf::SENSOR_TYPE_ORIENTATION).has_value(),
            "SCP orientation hidden");
    require(!mindone::hf::lookupSensorTypeInfo(mindone::hf::SENSOR_TYPE_ROTATION_VECTOR).has_value(),
            "SCP rotation vector hidden");
    require(!mindone::hf::lookupSensorTypeInfo(mindone::hf::SENSOR_TYPE_GEOMAGNETIC_ROTATION_VECTOR).has_value(),
            "SCP geomag rotation vector hidden");
    for (uint8_t kept : {
                 static_cast<uint8_t>(mindone::hf::SENSOR_TYPE_ACCELEROMETER),
                 static_cast<uint8_t>(mindone::hf::SENSOR_TYPE_MAGNETIC_FIELD),
                 static_cast<uint8_t>(mindone::hf::SENSOR_TYPE_GYROSCOPE),
                 static_cast<uint8_t>(mindone::hf::SENSOR_TYPE_GRAVITY),
                 static_cast<uint8_t>(mindone::hf::SENSOR_TYPE_LINEAR_ACCELERATION),
                 static_cast<uint8_t>(mindone::hf::SENSOR_TYPE_MAGNETIC_FIELD_UNCALIBRATED),
                 static_cast<uint8_t>(mindone::hf::SENSOR_TYPE_GAME_ROTATION_VECTOR),
                 static_cast<uint8_t>(mindone::hf::SENSOR_TYPE_GYROSCOPE_UNCALIBRATED),
                 static_cast<uint8_t>(mindone::hf::SENSOR_TYPE_DEVICE_ORIENTATION),
                 static_cast<uint8_t>(mindone::hf::SENSOR_TYPE_ACCELEROMETER_UNCALIBRATED),
         }) {
        require(mindone::hf::lookupSensorTypeInfo(kept).has_value(), "kept sensor remains mapped");
    }
}

void testFigure8AndPersistence(const std::string& persistPath) {
    const std::array<float, 3> trueBias{-27.0f, 33.0f, -270.0f};
    constexpr float trueRadius = 44.0f;
    {
        mindone::hf::MagCalibrator cal(persistPath);
        int64_t ts = 1000000000LL;
        for (int i = 0; i < 360; ++i) {
            const float t = static_cast<float>(i) * 0.05f;
            const float theta = t * 1.3f;
            const float phi = std::sin(t * 0.7f) * 1.15f;
            const float bx = trueRadius * std::cos(phi) * std::cos(theta);
            const float by = trueRadius * std::cos(phi) * std::sin(theta);
            const float bz = trueRadius * std::sin(phi);
            const float nx = 1.2f * detNoise(static_cast<uint32_t>(i * 3 + 1));
            const float ny = 1.2f * detNoise(static_cast<uint32_t>(i * 3 + 2));
            const float nz = 1.2f * detNoise(static_cast<uint32_t>(i * 3 + 3));
            const auto s = cal.onRawMag(ts, trueBias[0] + bx + nx, trueBias[1] + by + ny,
                                        trueBias[2] + bz + nz);
            require(std::abs((trueBias[0] + bx + nx) - s.biasX - s.calX) < 1e-4f,
                    "calX equals rawX minus biasX");
            ts += 20000000LL;
        }
        require(cal.status() == 3, "figure-8 reaches ACCURACY_HIGH");
        const auto b = cal.bias();
        const float err = std::sqrt((b[0] - trueBias[0]) * (b[0] - trueBias[0]) +
                                    (b[1] - trueBias[1]) * (b[1] - trueBias[1]) +
                                    (b[2] - trueBias[2]) * (b[2] - trueBias[2]));
        require(err < 2.0f, "figure-8 3D bias error < 2 uT");
        require(std::abs(cal.radius() - trueRadius) < 1.5f, "figure-8 radius within 1.5 uT");
    }

    mindone::hf::MagCalibrator reloaded(persistPath);
    reloaded.load();
    require(reloaded.status() == 3, "persisted calibration reloads as ACCURACY_HIGH");
    const auto rb = reloaded.bias();
    const float rerr = std::sqrt((rb[0] - trueBias[0]) * (rb[0] - trueBias[0]) +
                                 (rb[1] - trueBias[1]) * (rb[1] - trueBias[1]) +
                                 (rb[2] - trueBias[2]) * (rb[2] - trueBias[2]));
    require(rerr < 2.0f, "reloaded bias matches persisted 3D bias");

    int64_t ts = 20000000000LL;
    for (int i = 0; i < 160; ++i) {
        const float a = static_cast<float>(i) * 0.04f;
        reloaded.onGyro(ts, 0.0f, 0.0f, -1.25f);
        const float bx = 34.0f * std::cos(a);
        const float by = 34.0f * std::sin(a);
        const float bz = -28.0f;
        reloaded.onRawMag(ts, trueBias[0] + bx, trueBias[1] + by, trueBias[2] + bz);
        ts += 20000000LL;
    }
    require(reloaded.status() == 3, "flat spin does not downgrade existing ACCURACY_HIGH");

    for (int i = 0; i < 16; ++i) {
        const float a = static_cast<float>(i) * 0.9f;
        const float bx = 44.0f * std::cos(a);
        const float by = 44.0f * std::sin(a);
        const auto s = reloaded.onRawMag(ts, trueBias[0] + bx, trueBias[1] + by, trueBias[2]);
        require(s.status == 3, "5 Hz brisk rotation does not false-reset ACCURACY_HIGH");
        ts += 200000000LL;
    }
}

void testFlatSpinAndStepRecovery() {
    mindone::hf::MagCalibrator cal("");
    const std::array<float, 3> bias1{-25.0f, 30.0f, -260.0f};
    constexpr float bh = 35.0f;
    constexpr float bv = -26.0f;
    int64_t ts = 1000000000LL;
    for (int i = 0; i < 200; ++i) {
        const float dt = 0.02f;
        const float wz = -1.25f;
        const float a = static_cast<float>(i) * dt * (-wz);
        cal.onGyro(ts, 0.0f, 0.0f, wz);
        const float nx = 0.8f * detNoise(static_cast<uint32_t>(1000 + i * 3 + 1));
        const float ny = 0.8f * detNoise(static_cast<uint32_t>(1000 + i * 3 + 2));
        const float nz = 0.8f * detNoise(static_cast<uint32_t>(1000 + i * 3 + 3));
        cal.onRawMag(ts, bias1[0] + bh * std::cos(a) + nx, bias1[1] + bh * std::sin(a) + ny,
                     bias1[2] + bv + nz);
        ts += 20000000LL;
    }
    require(cal.status() == 2, "flat spin with gyro reaches ACCURACY_MEDIUM");
    const auto b1 = cal.bias();
    const float xyErr1 = std::hypot(b1[0] - bias1[0], b1[1] - bias1[1]);
    require(xyErr1 < 2.0f, "flat spin XY bias error < 2 uT");

    const std::array<float, 3> bias2{75.0f, -50.0f, -190.0f};
    const auto step = cal.onRawMag(ts, bias2[0] + bh, bias2[1], bias2[2] + bv);
    require(step.status == 0, "magnetic case step jump resets accuracy to 0");
    ts += 20000000LL;
    for (int i = 1; i < 200; ++i) {
        const float dt = 0.02f;
        const float wz = -1.25f;
        const float a = static_cast<float>(i) * dt * (-wz);
        cal.onGyro(ts, 0.0f, 0.0f, wz);
        cal.onRawMag(ts, bias2[0] + bh * std::cos(a), bias2[1] + bh * std::sin(a), bias2[2] + bv);
        ts += 20000000LL;
    }
    require(cal.status() == 2, "post-disturbance flat spin re-converges");
    const auto b2 = cal.bias();
    const float xyErr2 = std::hypot(b2[0] - bias2[0], b2[1] - bias2[1]);
    require(xyErr2 < 2.0f, "post-disturbance XY bias error < 2 uT");
}

void testSpinLog(const std::string& path) {
    std::ifstream in(path);
    require(in.good(), "open spin log");
    mindone::hf::MagCalibrator cal("");
    std::string line;
    std::vector<std::array<float, 3>> firstRaw;
    while (std::getline(in, line)) {
        if (line.empty()) continue;
        std::istringstream ss(line);
        double tsSec = 0.0;
        std::string wall;
        std::string sensor;
        if (!(ss >> tsSec >> wall >> sensor)) continue;
        const int64_t ts = static_cast<int64_t>(std::llround(tsSec * 1e9));
        if (sensor == "uncali_gyro" || sensor == "icm4n607_gyro") {
            float x = 0, y = 0, z = 0, bx = 0, by = 0, bz = 0;
            if (ss >> x >> y >> z) {
                if (sensor == "uncali_gyro" && (ss >> bx >> by >> bz)) {
                    cal.onGyro(ts, x - bx, y - by, z - bz);
                } else {
                    cal.onGyro(ts, x, y, z);
                }
            }
        } else if (sensor == "uncali_mag") {
            float x = 0, y = 0, z = 0;
            if (ss >> x >> y >> z) {
                const float rx = x;
                const float ry = -y;
                const float rz = -z;
                if (firstRaw.size() < 20) firstRaw.push_back({rx, ry, rz});
                cal.onRawMag(ts, rx, ry, rz);
            }
        }
    }
    require(cal.status() >= 2, "live spin log reaches status >= 2");
    require(cal.radius() >= 30.0f && cal.radius() <= 45.0f, "live spin radius in [30, 45] uT");
    require(!firstRaw.empty(), "live spin log contains uncali_mag samples");
    const auto b = cal.bias();
    double sx = 0.0, sy = 0.0;
    for (const auto& p : firstRaw) {
        sx += p[0] - b[0];
        sy += p[1] - b[1];
    }
    double az = std::atan2(-sx, sy) * 180.0 / 3.14159265358979323846;
    if (az < -180.0) az += 360.0;
    if (az > 180.0) az -= 360.0;
    require(std::abs(az) < 20.0, "live spin start heading within 20 deg of North");
}

void testSubwayDriftAnd100HzKinematics(const std::string& persistPath) {
    const std::array<float, 3> trueBias{-66.0f, 93.0f, -247.0f};
    constexpr float trueRadius = 45.0f;
    {
        mindone::hf::MagCalibrator cal(persistPath);
        int64_t ts = 1000000000LL;
        for (int i = 0; i < 400; ++i) {
            const float t = static_cast<float>(i) * 0.05f;
            const float theta = t * 1.3f;
            const float phi = std::sin(t * 0.7f) * 1.15f;
            const float bx = trueRadius * std::cos(phi) * std::cos(theta);
            const float by = trueRadius * std::cos(phi) * std::sin(theta);
            const float bz = trueRadius * std::sin(phi);
            cal.onRawMag(ts, trueBias[0] + bx, trueBias[1] + by, trueBias[2] + bz);
            ts += 20000000LL;
        }
        require(cal.status() == 3, "clean 3D baseline calibrates to ACCURACY_HIGH");

        for (int i = 0; i < 300; ++i) {
            const float t = static_cast<float>(i) * 0.04f;
            cal.onGyro(ts, 0.02f, -0.01f, 0.01f);
            const float dx = -120.0f + 42.0f * std::cos(t * 1.4f) * std::cos(std::sin(t * 0.8f));
            const float dy = 35.0f + 42.0f * std::cos(std::sin(t * 0.8f)) * std::sin(t * 1.4f);
            const float dz = -310.0f + 42.0f * std::sin(std::sin(t * 0.8f));
            cal.onRawMag(ts, dx, dy, dz);
            ts += 20000000LL;
        }
        require(cal.status() == 0, "stationary subway 3D magnetic drift drops to ACCURACY_UNRELIABLE");
        const auto b = cal.bias();
        const float shift = std::sqrt((b[0] - trueBias[0]) * (b[0] - trueBias[0]) +
                                      (b[1] - trueBias[1]) * (b[1] - trueBias[1]) +
                                      (b[2] - trueBias[2]) * (b[2] - trueBias[2]));
        require(shift < 2.0f, "stationary subway drift does not corrupt good bias");
    }

    mindone::hf::MagCalibrator reloaded(persistPath);
    reloaded.load();
    require(reloaded.status() == 3, "persisted outdoor bias survives subway drift");
    const auto rb = reloaded.bias();
    const float rerr = std::sqrt((rb[0] - trueBias[0]) * (rb[0] - trueBias[0]) +
                                 (rb[1] - trueBias[1]) * (rb[1] - trueBias[1]) +
                                 (rb[2] - trueBias[2]) * (rb[2] - trueBias[2]));
    require(rerr < 2.0f, "persisted file retains true outdoor bias after subway drift");

    mindone::hf::MagCalibrator cal100("");
    const std::array<float, 3> bias100{-70.0f, 90.0f, -250.0f};
    constexpr float bh = 32.0f;
    constexpr float bv = -33.0f;
    int64_t ts = 1000000000LL;
    for (int i = 0; i < 400; ++i) {
        const float dt = 0.01f;
        const float wz = -1.5f;
        const float a = static_cast<float>(i) * dt * (-wz);
        cal100.onGyro(ts, 0.0f, 0.0f, wz);
        cal100.onRawMag(ts, bias100[0] + bh * std::cos(a), bias100[1] + bh * std::sin(a),
                        bias100[2] + bv);
        ts += 10000000LL;
    }
    require(cal100.status() == 2, "100 Hz mag with gyro converges to ACCURACY_MEDIUM");
    const auto b100 = cal100.bias();
    const float xyErr = std::hypot(b100[0] - bias100[0], b100[1] - bias100[1]);
    require(xyErr < 2.0f, "100 Hz mag XY bias error < 2 uT");
}

}

int main(int argc, char** argv) {
    if (argc < 2) {
        std::cerr << "usage: mag_test <persist-path> [spin-log]\n";
        return 2;
    }
    testSensorTypeMap();
    testFigure8AndPersistence(argv[1]);
    testFlatSpinAndStepRecovery();
    testSubwayDriftAnd100HzKinematics(std::string(argv[1]) + ".subway");
    if (argc >= 3 && argv[2][0] != '\0') {
        testSpinLog(argv[2]);
    }
    std::cout << "mag_test passed (" << checks << " checks)\n";
    return 0;
}
