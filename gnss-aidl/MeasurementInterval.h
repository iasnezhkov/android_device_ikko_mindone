/*
 * SPDX-FileCopyrightText: 2026 The LineageOS Project
 * SPDX-License-Identifier: Apache-2.0
 */

#pragma once

#include <algorithm>
#include <cstdint>

namespace mindone::gnss {

constexpr int32_t kMinMeasurementIntervalMs = 1000;
constexpr int64_t kMeasurementJitterToleranceNs = 250000000LL;

inline int32_t clampIntervalMs(int32_t intervalMs) {
    return intervalMs < kMinMeasurementIntervalMs ? kMinMeasurementIntervalMs : intervalMs;
}

inline int32_t effectiveIntervalMs(int32_t measurementIntervalMs, bool locationActive,
                                   int32_t locationIntervalMs) {
    int32_t meas = clampIntervalMs(measurementIntervalMs);
    if (!locationActive)
        return meas;
    return std::min(meas, clampIntervalMs(locationIntervalMs));
}

class MeasurementThrottle {
  public:
    explicit MeasurementThrottle(int32_t measurementIntervalMs)
        : mMeasurementIntervalMs(clampIntervalMs(measurementIntervalMs)) {}

    bool shouldDispatch(int64_t timestampNs, bool locationActive, int32_t locationIntervalMs) {
        int32_t effMs =
                effectiveIntervalMs(mMeasurementIntervalMs, locationActive, locationIntervalMs);
        if (effMs <= kMinMeasurementIntervalMs) {
            mHasLast = true;
            mLastNs = timestampNs;
            return true;
        }
        uint64_t thresholdNs = static_cast<uint64_t>(
                static_cast<int64_t>(effMs) * 1000000LL - kMeasurementJitterToleranceNs);
        if (!mHasLast || timestampNs < mLastNs ||
            (static_cast<uint64_t>(timestampNs) - static_cast<uint64_t>(mLastNs)) >= thresholdNs) {
            mHasLast = true;
            mLastNs = timestampNs;
            return true;
        }
        return false;
    }

  private:
    int32_t mMeasurementIntervalMs;
    bool mHasLast = false;
    int64_t mLastNs = 0;
};

}
