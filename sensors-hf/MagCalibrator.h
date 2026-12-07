/*
 * SPDX-FileCopyrightText: 2026 The LineageOS Project
 * SPDX-License-Identifier: Apache-2.0
 */

#ifndef MINDONE_MAG_CALIBRATOR_H_
#define MINDONE_MAG_CALIBRATOR_H_

#include <array>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <mutex>
#include <string>
#include <thread>

namespace mindone {
namespace hf {

class MagCalibrator {
  public:
    struct Sample {
        float calX;
        float calY;
        float calZ;
        float biasX;
        float biasY;
        float biasZ;
        uint8_t status;
    };

    explicit MagCalibrator(std::string persistPath = "/mnt/vendor/nvcfg/sensor/mag_bias_ap.json");
    ~MagCalibrator();

    MagCalibrator(const MagCalibrator&) = delete;
    MagCalibrator& operator=(const MagCalibrator&) = delete;

    void load();
    void onGyro(int64_t timestampNs, float wx, float wy, float wz);
    Sample onRawMag(int64_t timestampNs, float rawX, float rawY, float rawZ);

    std::array<float, 3> bias() const { return bias_; }
    float radius() const { return radius_; }
    uint8_t status() const { return status_; }

  private:
    struct Point {
        int64_t tsNs;
        float x;
        float y;
        float z;
    };

    struct KinPair {
        int64_t tsNs;
        float dtSec;
        std::array<float, 3> bMid;
        std::array<float, 3> dbDt;
        std::array<float, 3> omega;
    };

    static constexpr size_t kMaxSamples = 64;
    static constexpr size_t kMinSamples = 20;
    static constexpr size_t kMaxKinPairs = 96;
    static constexpr size_t kMinKinPairs = 16;
    static constexpr int64_t kWindowNs = 60LL * 1000 * 1000 * 1000;
    static constexpr int64_t kMinPersistIntervalMs = 30000;

    void resetBuffers();
    void trySolve(int64_t nowTsNs);
    void schedulePersist(const std::array<float, 3>& bias, float radius);
    void persistLoop();

    const std::string persistPath_;
    std::array<float, 3> bias_{0.0f, 0.0f, 0.0f};
    float radius_ = 45.0f;
    bool hasBias_ = false;
    uint8_t status_ = 0;
    double bestFitRms_ = 4.0;
    double bestFitSpread2_ = 10.0;

    std::deque<Point> points_;
    std::deque<KinPair> kinPairs_;
    bool havePrevRaw_ = false;
    int64_t prevRawTsNs_ = 0;
    std::array<float, 3> prevRaw_{0.0f, 0.0f, 0.0f};
    bool haveKinPrevRaw_ = false;
    int64_t kinPrevRawTsNs_ = 0;
    std::array<float, 3> kinPrevRaw_{0.0f, 0.0f, 0.0f};
    bool haveGyro_ = false;
    int64_t lastGyroTsNs_ = 0;
    std::array<float, 3> lastGyro_{0.0f, 0.0f, 0.0f};
    int anomalyCount_ = 0;

    std::mutex persistMutex_;
    std::condition_variable persistCv_;
    bool persistStopping_ = false;
    bool persistPending_ = false;
    bool havePersisted_ = false;
    std::array<float, 3> pendingBias_{0.0f, 0.0f, 0.0f};
    float pendingRadius_ = 45.0f;
    std::array<float, 3> persistedBias_{0.0f, 0.0f, 0.0f};
    int64_t lastPersistMs_ = -kMinPersistIntervalMs;
    std::thread persistThread_;
};

}
}

#endif
