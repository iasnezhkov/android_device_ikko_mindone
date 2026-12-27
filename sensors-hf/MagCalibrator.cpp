/*
 * SPDX-FileCopyrightText: 2026 The LineageOS Project
 * SPDX-License-Identifier: Apache-2.0
 */
#define LOG_TAG "mindone.sensors.mag"

#include "MagCalibrator.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <ctime>
#include <vector>

#include <log/log.h>

#include "NvcfgJson.h"

namespace mindone {
namespace hf {

namespace {

constexpr const char* kPersistKey = "mag_bias_ap";
constexpr float kPersistScale = 1000.0f;
constexpr float kMinRadiusUt = 25.0f;
constexpr float kMaxRadiusUt = 65.0f;
constexpr float kNoGyroMinRadiusUt = 28.0f;
constexpr float kNoGyroMaxRadiusUt = 62.0f;
constexpr float kMaxBiasUt = 2000.0f;
constexpr float kMinSpacingSq = 36.0f;
constexpr float kMaxClusterSpanSq = 130.0f * 130.0f;
constexpr float kStepJumpUt = 35.0f;
constexpr float kNormToleranceUt = 15.0f;
constexpr float kNormMinUt = 15.0f;
constexpr float kNormMaxUt = 85.0f;
constexpr int kAnomalyLimit = 15;
constexpr float kMinSpread0 = 14.0f;
constexpr float kMinSpread1 = 12.0f;
constexpr float kFull3dSpread0 = 18.0f;
constexpr float kFull3dSpread1 = 14.0f;
constexpr float kFull3dSpread2 = 10.0f;
constexpr size_t kFull3dMinSamples = 24;
constexpr size_t kNoGyroMinSamples = 36;
constexpr float kNoGyroSpread2 = 14.0f;
constexpr float kNoGyroMaxRmsUt = 2.5f;
constexpr float kMaxRmsUt = 4.0f;
constexpr float kMaxRelRms = 0.09f;
constexpr double kMaxKinStepRmsUt = 8.0;
constexpr double kKinMinDtSec = 0.04;
constexpr double kKinMaxDtSec = 0.15;
constexpr double kGyroFreshSec = 0.08;
constexpr double kGyroRecentSec = 1.0;
constexpr float kKinMinOmega = 0.25f;
constexpr float kKinMaxOmega = 12.0f;
constexpr float kMinPersistDeltaSq = 16.0f;

int64_t nowMs() {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return static_cast<int64_t>(ts.tv_sec) * 1000 + ts.tv_nsec / 1000000;
}

bool solve4x4(double m[4][4], double rhs[4], double out[4]) {
    double a[4][5];
    for (int i = 0; i < 4; ++i) {
        for (int j = 0; j < 4; ++j) a[i][j] = m[i][j];
        a[i][4] = rhs[i];
    }
    for (int i = 0; i < 4; ++i) {
        int piv = i;
        double best = std::abs(a[i][i]);
        for (int r = i + 1; r < 4; ++r) {
            const double v = std::abs(a[r][i]);
            if (v > best) {
                best = v;
                piv = r;
            }
        }
        if (best < 1e-12) return false;
        if (piv != i) {
            for (int c = i; c < 5; ++c) std::swap(a[i][c], a[piv][c]);
        }
        const double diag = a[i][i];
        for (int r = 0; r < 4; ++r) {
            if (r == i) continue;
            const double f = a[r][i] / diag;
            for (int c = i; c < 5; ++c) a[r][c] -= f * a[i][c];
        }
    }
    for (int i = 0; i < 4; ++i) out[i] = a[i][4] / a[i][i];
    return true;
}

void eigSym3(const double cov[3][3], double evals[3], double evecs[3][3]) {
    double a[3][3];
    double v[3][3] = {{1.0, 0.0, 0.0}, {0.0, 1.0, 0.0}, {0.0, 0.0, 1.0}};
    for (int i = 0; i < 3; ++i) {
        for (int j = 0; j < 3; ++j) a[i][j] = cov[i][j];
    }
    for (int iter = 0; iter < 15; ++iter) {
        int p = 0;
        int q = 1;
        double mx = std::abs(a[0][1]);
        if (std::abs(a[0][2]) > mx) {
            p = 0;
            q = 2;
            mx = std::abs(a[0][2]);
        }
        if (std::abs(a[1][2]) > mx) {
            p = 1;
            q = 2;
            mx = std::abs(a[1][2]);
        }
        if (mx < 1e-10) break;
        const double tau = (a[q][q] - a[p][p]) / (2.0 * a[p][q]);
        const double t = (tau >= 0.0 ? 1.0 : -1.0) / (std::abs(tau) + std::sqrt(1.0 + tau * tau));
        const double c = 1.0 / std::sqrt(1.0 + t * t);
        const double s = t * c;
        const double app = a[p][p];
        const double aqq = a[q][q];
        const double apq = a[p][q];
        a[p][p] = app - t * apq;
        a[q][q] = aqq + t * apq;
        a[p][q] = 0.0;
        a[q][p] = 0.0;
        for (int r = 0; r < 3; ++r) {
            if (r == p || r == q) continue;
            const double arp = a[r][p];
            const double arq = a[r][q];
            a[r][p] = a[p][r] = c * arp - s * arq;
            a[r][q] = a[q][r] = s * arp + c * arq;
        }
        for (int r = 0; r < 3; ++r) {
            const double vrp = v[r][p];
            const double vrq = v[r][q];
            v[r][p] = c * vrp - s * vrq;
            v[r][q] = s * vrp + c * vrq;
        }
    }
    int order[3] = {0, 1, 2};
    if (a[order[0]][order[0]] < a[order[1]][order[1]]) std::swap(order[0], order[1]);
    if (a[order[1]][order[1]] < a[order[2]][order[2]]) std::swap(order[1], order[2]);
    if (a[order[0]][order[0]] < a[order[1]][order[1]]) std::swap(order[0], order[1]);
    for (int k = 0; k < 3; ++k) {
        const int idx = order[k];
        evals[k] = a[idx][idx];
        for (int r = 0; r < 3; ++r) evecs[k][r] = v[r][idx];
    }
}

}

MagCalibrator::MagCalibrator(std::string persistPath)
    : persistPath_(std::move(persistPath)), persistThread_(&MagCalibrator::persistLoop, this) {}

MagCalibrator::~MagCalibrator() {
    {
        std::lock_guard<std::mutex> lock(persistMutex_);
        persistStopping_ = true;
        persistCv_.notify_one();
    }
    persistThread_.join();
}

void MagCalibrator::load() {
    if (persistPath_.empty()) return;
    auto values = nvcfg_json::readIntArray(persistPath_, kPersistKey);
    if (!values || values->size() < 4) return;
    const float bx = static_cast<float>((*values)[0]) / kPersistScale;
    const float by = static_cast<float>((*values)[1]) / kPersistScale;
    const float bz = static_cast<float>((*values)[2]) / kPersistScale;
    const float r = static_cast<float>((*values)[3]) / kPersistScale;
    if (!std::isfinite(bx) || !std::isfinite(by) || !std::isfinite(bz) || !std::isfinite(r) ||
        r < kMinRadiusUt || r > kMaxRadiusUt ||
        std::abs(bx) > kMaxBiasUt || std::abs(by) > kMaxBiasUt || std::abs(bz) > kMaxBiasUt) {
        return;
    }
    bias_ = {bx, by, bz};
    radius_ = r;
    hasBias_ = true;
    status_ = 3;
    std::lock_guard<std::mutex> lock(persistMutex_);
    persistedBias_ = bias_;
    havePersisted_ = true;
    ALOGI("loaded AP mag bias (%.2f, %.2f, %.2f) R=%.2f uT", bx, by, bz, r);
}

void MagCalibrator::onGyro(int64_t timestampNs, float wx, float wy, float wz) {
    if (!std::isfinite(wx) || !std::isfinite(wy) || !std::isfinite(wz)) return;
    lastGyro_ = {wx, wy, wz};
    lastGyroTsNs_ = timestampNs;
    haveGyro_ = true;
}

void MagCalibrator::resetBuffers() {
    points_.clear();
    kinPairs_.clear();
    haveKinPrevRaw_ = false;
    anomalyCount_ = 0;
}

MagCalibrator::Sample MagCalibrator::onRawMag(int64_t timestampNs, float rawX, float rawY,
                                              float rawZ) {
    if (!std::isfinite(rawX) || !std::isfinite(rawY) || !std::isfinite(rawZ)) {
        return {0.0f, 0.0f, 0.0f, bias_[0], bias_[1], bias_[2], 0};
    }

    while (!points_.empty() && timestampNs - points_.front().tsNs > kWindowNs) {
        points_.pop_front();
    }
    while (!kinPairs_.empty() && timestampNs - kinPairs_.front().tsNs > kWindowNs) {
        kinPairs_.pop_front();
    }

    if (havePrevRaw_) {
        const double dtSec = static_cast<double>(timestampNs - prevRawTsNs_) * 1e-9;
        const float jx = rawX - prevRaw_[0];
        const float jy = rawY - prevRaw_[1];
        const float jz = rawZ - prevRaw_[2];
        const float jump = std::sqrt(jx * jx + jy * jy + jz * jz);
        bool spanExceeded = false;
        for (const auto& q : points_) {
            const float dx = rawX - q.x;
            const float dy = rawY - q.y;
            const float dz = rawZ - q.z;
            if (dx * dx + dy * dy + dz * dz > kMaxClusterSpanSq) {
                spanExceeded = true;
                break;
            }
        }
        const float stepLimit = std::max(kStepJumpUt, static_cast<float>(dtSec) * 350.0f);
        if ((dtSec > 0.0 && dtSec < 0.5 && jump > stepLimit) || spanExceeded) {
            status_ = 0;
            hasBias_ = false;
            resetBuffers();
        }
    }

    if (status_ >= 2) {
        const float dx = rawX - bias_[0];
        const float dy = rawY - bias_[1];
        const float dz = rawZ - bias_[2];
        const float norm = std::sqrt(dx * dx + dy * dy + dz * dz);
        if (std::abs(norm - radius_) > kNormToleranceUt || norm < kNormMinUt || norm > kNormMaxUt) {
            if (++anomalyCount_ >= kAnomalyLimit) {
                status_ = 0;
                resetBuffers();
            }
        } else {
            anomalyCount_ = 0;
        }
    }

    if (haveGyro_) {
        if (!haveKinPrevRaw_) {
            kinPrevRaw_ = {rawX, rawY, rawZ};
            kinPrevRawTsNs_ = timestampNs;
            haveKinPrevRaw_ = true;
        } else {
            const double dtKin = static_cast<double>(timestampNs - kinPrevRawTsNs_) * 1e-9;
            if (dtKin < 0.0 || dtKin > kKinMaxDtSec) {
                kinPrevRaw_ = {rawX, rawY, rawZ};
                kinPrevRawTsNs_ = timestampNs;
            } else if (dtKin >= kKinMinDtSec) {
                const double gyroGapSec =
                        std::abs(static_cast<double>(timestampNs - lastGyroTsNs_)) * 1e-9;
                if (gyroGapSec <= kGyroFreshSec) {
                    const float wx = lastGyro_[0];
                    const float wy = lastGyro_[1];
                    const float wz = lastGyro_[2];
                    const float wn = std::sqrt(wx * wx + wy * wy + wz * wz);
                    if (wn >= kKinMinOmega && wn <= kKinMaxOmega) {
                        const float invDt = static_cast<float>(1.0 / dtKin);
                        KinPair pair{};
                        pair.tsNs = timestampNs;
                        pair.dtSec = static_cast<float>(dtKin);
                        pair.bMid = {0.5f * (rawX + kinPrevRaw_[0]),
                                     0.5f * (rawY + kinPrevRaw_[1]),
                                     0.5f * (rawZ + kinPrevRaw_[2])};
                        pair.dbDt = {(rawX - kinPrevRaw_[0]) * invDt,
                                     (rawY - kinPrevRaw_[1]) * invDt,
                                     (rawZ - kinPrevRaw_[2]) * invDt};
                        pair.omega = lastGyro_;
                        kinPairs_.push_back(pair);
                        if (kinPairs_.size() > kMaxKinPairs) kinPairs_.pop_front();
                    }
                }
                kinPrevRaw_ = {rawX, rawY, rawZ};
                kinPrevRawTsNs_ = timestampNs;
            }
        }
    }

    prevRaw_ = {rawX, rawY, rawZ};
    prevRawTsNs_ = timestampNs;
    havePrevRaw_ = true;

    bool diverse = true;
    for (const auto& q : points_) {
        const float dx = rawX - q.x;
        const float dy = rawY - q.y;
        const float dz = rawZ - q.z;
        if (dx * dx + dy * dy + dz * dz < kMinSpacingSq) {
            diverse = false;
            break;
        }
    }
    if (diverse) {
        points_.push_back({timestampNs, rawX, rawY, rawZ});
        if (points_.size() > kMaxSamples) points_.pop_front();
        if (points_.size() >= kMinSamples) trySolve(timestampNs);
    }

    return {rawX - bias_[0], rawY - bias_[1], rawZ - bias_[2], bias_[0], bias_[1], bias_[2],
            status_};
}

void MagCalibrator::trySolve(int64_t nowTsNs) {
    const size_t n = points_.size();
    const double invN = 1.0 / static_cast<double>(n);
    double mx = 0.0;
    double my = 0.0;
    double mz = 0.0;
    for (const auto& p : points_) {
        mx += p.x;
        my += p.y;
        mz += p.z;
    }
    mx *= invN;
    my *= invN;
    mz *= invN;

    double cov[3][3] = {};
    for (const auto& p : points_) {
        const double u[3] = {p.x - mx, p.y - my, p.z - mz};
        for (int i = 0; i < 3; ++i) {
            for (int j = 0; j < 3; ++j) cov[i][j] += u[i] * u[j] * invN;
        }
    }

    double evals[3] = {};
    double evecs[3][3] = {};
    eigSym3(cov, evals, evecs);
    const double s0 = std::sqrt(std::max(0.0, evals[0]));
    const double s1 = std::sqrt(std::max(0.0, evals[1]));
    const double s2 = std::sqrt(std::max(0.0, evals[2]));
    if (s0 < kMinSpread0 || s1 < kMinSpread1) return;

    const bool full3d = (n >= kFull3dMinSamples && s0 >= kFull3dSpread0 &&
                         s1 >= kFull3dSpread1 && s2 >= kFull3dSpread2);
    if (!full3d && status_ == 3) return;

    double m[4][4] = {};
    double rhs[4] = {};
    constexpr double kInvS = 1.0 / 90.0;
    for (const auto& p : points_) {
        const double ux = p.x - mx;
        const double uy = p.y - my;
        const double uz = p.z - mz;
        const double row[4] = {2.0 * ux * kInvS, 2.0 * uy * kInvS, 2.0 * uz * kInvS, kInvS};
        const double val = (ux * ux + uy * uy + uz * uz) * kInvS;
        for (int i = 0; i < 4; ++i) {
            rhs[i] += row[i] * val;
            for (int j = 0; j < 4; ++j) m[i][j] += row[i] * row[j];
        }
    }

    const bool usedGyro = kinPairs_.size() >= kMinKinPairs;
    const bool gyroActiveRecently =
            haveGyro_ &&
            std::abs(static_cast<double>(nowTsNs - lastGyroTsNs_)) * 1e-9 <= kGyroRecentSec;
    if (gyroActiveRecently && !usedGyro) {
        return;
    }

    if (usedGyro) {
        const double wScale = 0.5 * static_cast<double>(n) / static_cast<double>(kinPairs_.size());
        const double sqrtW = std::sqrt(wScale);
        for (const auto& kp : kinPairs_) {
            const double wx = kp.omega[0];
            const double wy = kp.omega[1];
            const double wz = kp.omega[2];
            const double wn = std::sqrt(wx * wx + wy * wy + wz * wz);
            const double sc = sqrtW / (wn + 0.5);
            const double um[3] = {kp.bMid[0] - mx, kp.bMid[1] - my, kp.bMid[2] - mz};
            const double oxu[3] = {wy * um[2] - wz * um[1], wz * um[0] - wx * um[2],
                                   wx * um[1] - wy * um[0]};
            const double yvec[3] = {(kp.dbDt[0] + oxu[0]) * sc, (kp.dbDt[1] + oxu[1]) * sc,
                                    (kp.dbDt[2] + oxu[2]) * sc};
            const double w[3][3] = {
                    {0.0, -wz * sc, wy * sc},
                    {wz * sc, 0.0, -wx * sc},
                    {-wy * sc, wx * sc, 0.0},
            };
            for (int r = 0; r < 3; ++r) {
                for (int i = 0; i < 3; ++i) {
                    rhs[i] += w[r][i] * yvec[r];
                    for (int j = 0; j < 3; ++j) m[i][j] += w[r][i] * w[r][j];
                }
            }
        }
    }

    if (!full3d) {
        const double* v2 = evecs[2];
        double target = 0.0;
        if (hasBias_) {
            const double proj =
                    (bias_[0] - mx) * v2[0] + (bias_[1] - my) * v2[1] + (bias_[2] - mz) * v2[2];
            if (std::abs(proj) <= 45.0) target = proj;
        }
        const double reg = usedGyro ? 0.5 : 2.0;
        for (int i = 0; i < 3; ++i) {
            rhs[i] += reg * v2[i] * target;
            for (int j = 0; j < 3; ++j) m[i][j] += reg * v2[i] * v2[j];
        }
    }

    double sol[4] = {};
    if (!solve4x4(m, rhs, sol)) return;
    const double radSq = sol[3] + sol[0] * sol[0] + sol[1] * sol[1] + sol[2] * sol[2];
    if (radSq <= 0.0) return;
    const double r = std::sqrt(radSq);
    if (r < kMinRadiusUt || r > kMaxRadiusUt) return;

    const double cx = mx + sol[0];
    const double cy = my + sol[1];
    const double cz = mz + sol[2];
    if (std::abs(cx) > kMaxBiasUt || std::abs(cy) > kMaxBiasUt || std::abs(cz) > kMaxBiasUt) {
        return;
    }

    double errSqSum = 0.0;
    for (const auto& p : points_) {
        const double dx = p.x - cx;
        const double dy = p.y - cy;
        const double dz = p.z - cz;
        const double e = std::sqrt(dx * dx + dy * dy + dz * dz) - r;
        errSqSum += e * e;
    }
    const double rms = std::sqrt(errSqSum * invN);
    if (rms > kMaxRmsUt || rms / r > kMaxRelRms) {
        if (points_.size() >= kMaxSamples && status_ < 3) {
            for (size_t i = 0; i < 16 && !points_.empty(); ++i) points_.pop_front();
        }
        return;
    }

    if (usedGyro) {
        double kinErrSqSum = 0.0;
        for (const auto& kp : kinPairs_) {
            const double wx = kp.omega[0];
            const double wy = kp.omega[1];
            const double wz = kp.omega[2];
            const double bx = kp.bMid[0] - cx;
            const double by = kp.bMid[1] - cy;
            const double bz = kp.bMid[2] - cz;
            const double dt = kp.dtSec;
            const double ex = (kp.dbDt[0] + (wy * bz - wz * by)) * dt;
            const double ey = (kp.dbDt[1] + (wz * bx - wx * bz)) * dt;
            const double ez = (kp.dbDt[2] + (wx * by - wy * bx)) * dt;
            kinErrSqSum += ex * ex + ey * ey + ez * ez;
        }
        const double kinRms = std::sqrt(kinErrSqSum / static_cast<double>(kinPairs_.size()));
        if (kinRms > kMaxKinStepRmsUt) {
            return;
        }
    } else if (full3d) {
        if (n < kNoGyroMinSamples || s2 < kNoGyroSpread2 || rms > kNoGyroMaxRmsUt ||
            r < kNoGyroMinRadiusUt || r > kNoGyroMaxRadiusUt) {
            return;
        }
    }

    if (status_ == 3) {
        double oldErrSqSum = 0.0;
        for (const auto& p : points_) {
            const double dx = p.x - bias_[0];
            const double dy = p.y - bias_[1];
            const double dz = p.z - bias_[2];
            const double e = std::sqrt(dx * dx + dy * dy + dz * dz) - radius_;
            oldErrSqSum += e * e;
        }
        const double oldRms = std::sqrt(oldErrSqSum * invN);
        if (oldRms <= kMaxRmsUt && !(rms < oldRms * 0.85 && s2 >= bestFitSpread2_ * 0.9)) {
            return;
        }
    }

    bias_ = {static_cast<float>(cx), static_cast<float>(cy), static_cast<float>(cz)};
    radius_ = static_cast<float>(r);
    hasBias_ = true;
    status_ = full3d ? 3 : 2;
    if (full3d) {
        bestFitRms_ = rms;
        bestFitSpread2_ = s2;
    }
    anomalyCount_ = 0;
    if (full3d) schedulePersist(bias_, radius_);
}

void MagCalibrator::schedulePersist(const std::array<float, 3>& bias, float radius) {
    if (persistPath_.empty()) return;
    std::lock_guard<std::mutex> lock(persistMutex_);
    if (havePersisted_) {
        const float dx = bias[0] - persistedBias_[0];
        const float dy = bias[1] - persistedBias_[1];
        const float dz = bias[2] - persistedBias_[2];
        if (dx * dx + dy * dy + dz * dz < kMinPersistDeltaSq) return;
    }
    pendingBias_ = bias;
    pendingRadius_ = radius;
    persistPending_ = true;
    persistCv_.notify_one();
}

void MagCalibrator::persistLoop() {
    std::unique_lock<std::mutex> lock(persistMutex_);
    for (;;) {
        if (!persistPending_) {
            if (persistStopping_) return;
            persistCv_.wait(lock);
            continue;
        }
        const int64_t due = lastPersistMs_ + kMinPersistIntervalMs;
        if (!persistStopping_ && nowMs() < due) {
            persistCv_.wait_for(lock, std::chrono::milliseconds(std::max<int64_t>(0, due - nowMs())));
            continue;
        }
        const auto bias = pendingBias_;
        const float radius = pendingRadius_;
        persistPending_ = false;
        lastPersistMs_ = nowMs();
        lock.unlock();

        const std::vector<int32_t> values = {
                static_cast<int32_t>(std::lround(bias[0] * kPersistScale)),
                static_cast<int32_t>(std::lround(bias[1] * kPersistScale)),
                static_cast<int32_t>(std::lround(bias[2] * kPersistScale)),
                static_cast<int32_t>(std::lround(radius * kPersistScale)),
        };
        const bool ok = nvcfg_json::writeIntArray(persistPath_, kPersistKey, values);
        lock.lock();
        if (ok) {
            persistedBias_ = bias;
            havePersisted_ = true;
            ALOGI("persisted AP mag bias (%.2f, %.2f, %.2f) R=%.2f uT -> %s", bias[0], bias[1],
                  bias[2], radius, persistPath_.c_str());
        } else {
            ALOGE("failed to persist AP mag bias to %s", persistPath_.c_str());
        }
        if (persistStopping_ && !persistPending_) return;
    }
}

}
}
