/*
 * SPDX-FileCopyrightText: 2026 The LineageOS Project
 * SPDX-License-Identifier: Apache-2.0
 */

#pragma once

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>

#include "MnlCodec.h"

namespace mindone::gnss::sanitize {

constexpr int32_t kLocHasLatLong = 0x0001;
constexpr int32_t kLocHasAltitude = 0x0002;
constexpr int32_t kLocHasSpeed = 0x0004;
constexpr int32_t kLocHasBearing = 0x0008;
constexpr int32_t kLocHasHorizontalAccuracy = 0x0010;
constexpr int32_t kLocHasVerticalAccuracy = 0x0020;
constexpr int32_t kLocHasSpeedAccuracy = 0x0040;
constexpr int32_t kLocHasBearingAccuracy = 0x0080;
constexpr int32_t kLocFlagMask = 0x00ff;

constexpr int32_t kSvHasEphemeris = 1 << 0;
constexpr int32_t kSvHasAlmanac = 1 << 1;
constexpr int32_t kSvUsedInFix = 1 << 2;
constexpr int32_t kSvHasCarrierFrequency = 1 << 3;
constexpr int32_t kSvFlagMask = 0x000f;

constexpr int32_t kClockHasLeapSecond = 1 << 0;
constexpr int32_t kClockHasTimeUncertainty = 1 << 1;
constexpr int32_t kClockHasFullBias = 1 << 2;
constexpr int32_t kClockHasBias = 1 << 3;
constexpr int32_t kClockHasBiasUncertainty = 1 << 4;
constexpr int32_t kClockHasDrift = 1 << 5;
constexpr int32_t kClockHasDriftUncertainty = 1 << 6;
constexpr int32_t kClockFlagMask = 0x007f;

constexpr int32_t kMeasHasSnr = 1 << 0;
constexpr int32_t kMeasHasCarrierFrequency = 1 << 9;
constexpr int32_t kMeasHasCarrierCycles = 1 << 10;
constexpr int32_t kMeasHasCarrierPhase = 1 << 11;
constexpr int32_t kMeasHasCarrierPhaseUncertainty = 1 << 12;
constexpr int32_t kMeasHasAutomaticGainControl = 1 << 13;
constexpr int32_t kMeasHasFullIsb = 1 << 16;
constexpr int32_t kMeasHasFullIsbUncertainty = 1 << 17;
constexpr int32_t kMeasHasSatelliteIsb = 1 << 18;
constexpr int32_t kMeasHasSatelliteIsbUncertainty = 1 << 19;
constexpr int32_t kMeasFlagMask = kMeasHasSnr | kMeasHasCarrierFrequency | kMeasHasCarrierCycles |
                                  kMeasHasCarrierPhase | kMeasHasCarrierPhaseUncertainty |
                                  kMeasHasAutomaticGainControl | kMeasHasFullIsb |
                                  kMeasHasFullIsbUncertainty | kMeasHasSatelliteIsb |
                                  kMeasHasSatelliteIsbUncertainty;

constexpr double kMaxLatitudeDegrees = 90.0;
constexpr double kMaxLongitudeDegrees = 180.0;
constexpr double kMaxElevationDegrees = 90.0;
constexpr double kMaxCn0DbHz = 63.0;
constexpr double kMaxBearingDegrees = 360.0;
constexpr double kMinDebugAltitudeMeters = -1000.0;
constexpr double kMaxDebugAltitudeMeters = 20000.0;

constexpr int32_t kRefLocationGsmCellId = 1;
constexpr int32_t kRefLocationUmtsCellId = 2;
constexpr int32_t kRefLocationLteCellId = 4;
constexpr int32_t kRefLocationNrCellId = 8;

inline bool finiteInRange(double value, double low, double high) {
    return std::isfinite(value) && value >= low && value <= high;
}

inline bool finiteNonNegative(double value) { return std::isfinite(value) && value >= 0.0; }

inline double finiteOrZero(double value) { return std::isfinite(value) ? value : 0.0; }

template <typename T>
inline T wrapDegrees(T value) {
    const T full = static_cast<T>(360);
    T wrapped = std::fmod(value, full);
    if (wrapped < static_cast<T>(0)) {
        wrapped += full;
    }
    if (wrapped >= full) {
        wrapped = static_cast<T>(0);
    }
    return wrapped;
}

inline float clampCn0(float value) {
    if (!std::isfinite(value)) {
        return 0.0f;
    }
    return std::clamp(value, 0.0f, static_cast<float>(kMaxCn0DbHz));
}

inline double clampCn0(double value) {
    if (!std::isfinite(value)) {
        return 0.0;
    }
    return std::clamp(value, 0.0, kMaxCn0DbHz);
}

struct Location {
    bool valid = false;
    int32_t flags = 0;
    double latitudeDegrees = 0.0;
    double longitudeDegrees = 0.0;
    double altitudeMeters = 0.0;
    float speedMetersPerSec = 0.0f;
    float bearingDegrees = 0.0f;
    float horizontalAccuracyMeters = 0.0f;
    float verticalAccuracyMeters = 0.0f;
    float speedAccuracyMetersPerSecond = 0.0f;
    float bearingAccuracyDegrees = 0.0f;
};

inline Location location(const mnl::MnlLocation& src) {
    Location out;
    if (!finiteInRange(src.latitudeDegrees, -kMaxLatitudeDegrees, kMaxLatitudeDegrees) ||
        !finiteInRange(src.longitudeDegrees, -kMaxLongitudeDegrees, kMaxLongitudeDegrees)) {
        return out;
    }
    out.valid = true;
    out.flags = static_cast<int32_t>(src.flags) & kLocFlagMask;
    out.latitudeDegrees = src.latitudeDegrees;
    out.longitudeDegrees = src.longitudeDegrees;
    if (std::isfinite(src.altitudeMeters)) {
        out.altitudeMeters = src.altitudeMeters;
    } else {
        out.flags &= ~kLocHasAltitude;
    }
    if (finiteNonNegative(src.speedMetersPerSec)) {
        out.speedMetersPerSec = src.speedMetersPerSec;
    } else {
        out.flags &= ~kLocHasSpeed;
    }
    if (std::isfinite(src.bearingDegrees)) {
        out.bearingDegrees = wrapDegrees(src.bearingDegrees);
    } else {
        out.flags &= ~kLocHasBearing;
    }
    if (finiteNonNegative(src.horizontalAccuracyMeters)) {
        out.horizontalAccuracyMeters = src.horizontalAccuracyMeters;
    } else {
        out.flags &= ~kLocHasHorizontalAccuracy;
    }
    if (finiteNonNegative(src.verticalAccuracyMeters)) {
        out.verticalAccuracyMeters = src.verticalAccuracyMeters;
    } else {
        out.flags &= ~kLocHasVerticalAccuracy;
    }
    if (finiteNonNegative(src.speedAccuracyMetersPerSecond)) {
        out.speedAccuracyMetersPerSecond = src.speedAccuracyMetersPerSecond;
    } else {
        out.flags &= ~kLocHasSpeedAccuracy;
    }
    if (finiteNonNegative(src.bearingAccuracyDegrees)) {
        out.bearingAccuracyDegrees = src.bearingAccuracyDegrees;
    } else {
        out.flags &= ~kLocHasBearingAccuracy;
    }
    return out;
}

template <typename PositionSnapshot>
inline bool debugPositionUsable(const PositionSnapshot& src) {
    return src.valid &&
           finiteInRange(static_cast<double>(src.latitudeDegrees), -kMaxLatitudeDegrees,
                         kMaxLatitudeDegrees) &&
           finiteInRange(static_cast<double>(src.longitudeDegrees), -kMaxLongitudeDegrees,
                         kMaxLongitudeDegrees) &&
           finiteInRange(static_cast<double>(src.altitudeMeters), kMinDebugAltitudeMeters,
                         kMaxDebugAltitudeMeters) &&
           finiteNonNegative(static_cast<double>(src.speedMetersPerSec)) &&
           finiteInRange(static_cast<double>(src.bearingDegrees), 0.0, kMaxBearingDegrees) &&
           finiteNonNegative(static_cast<double>(src.horizontalAccuracyMeters)) &&
           finiteNonNegative(static_cast<double>(src.verticalAccuracyMeters)) &&
           finiteNonNegative(static_cast<double>(src.speedAccuracyMetersPerSecond)) &&
           finiteNonNegative(static_cast<double>(src.bearingAccuracyDegrees)) &&
           finiteNonNegative(static_cast<double>(src.ageSeconds));
}

struct SvInfo {
    int32_t svFlag = 0;
    float cN0Dbhz = 0.0f;
    float basebandCN0DbHz = 0.0f;
    float elevationDegrees = 0.0f;
    float azimuthDegrees = 0.0f;
    int64_t carrierFrequencyHz = 0;
};

inline SvInfo svInfo(const mnl::MnlSvInfo& src) {
    SvInfo out;
    out.svFlag = static_cast<int32_t>(src.flags) & kSvFlagMask;
    out.cN0Dbhz = clampCn0(src.cN0Dbhz);
    out.basebandCN0DbHz = static_cast<float>(clampCn0(src.basebandCN0DbHz));
    if (std::isfinite(src.elevationDegrees)) {
        out.elevationDegrees = static_cast<float>(
                std::clamp(static_cast<double>(src.elevationDegrees), -kMaxElevationDegrees,
                           kMaxElevationDegrees));
    }
    if (std::isfinite(src.azimuthDegrees)) {
        out.azimuthDegrees = wrapDegrees(src.azimuthDegrees);
    }
    const double freq = static_cast<double>(src.carrierFrequencyHz);
    if (std::isfinite(freq) && freq > 0.0 &&
        freq < static_cast<double>(std::numeric_limits<int64_t>::max())) {
        out.carrierFrequencyHz = static_cast<int64_t>(freq);
    } else {
        out.svFlag &= ~kSvHasCarrierFrequency;
    }
    return out;
}

struct Clock {
    int32_t flags = 0;
    double timeUncertaintyNs = 0.0;
    double biasNs = 0.0;
    double biasUncertaintyNs = 0.0;
    double driftNsps = 0.0;
    double driftUncertaintyNsps = 0.0;
    double refCarrierFrequencyHz = 0.0;
};

inline Clock clock(const mnl::MnlClock& src) {
    Clock out;
    out.flags = static_cast<int32_t>(src.flags) & kClockFlagMask;
    if (finiteNonNegative(src.timeUncertaintyNs)) {
        out.timeUncertaintyNs = src.timeUncertaintyNs;
    } else {
        out.flags &= ~kClockHasTimeUncertainty;
    }
    if (std::isfinite(src.biasNs)) {
        out.biasNs = src.biasNs;
    } else {
        out.flags &= ~kClockHasBias;
    }
    if (finiteNonNegative(src.biasUncertaintyNs)) {
        out.biasUncertaintyNs = src.biasUncertaintyNs;
    } else {
        out.flags &= ~kClockHasBiasUncertainty;
    }
    if (std::isfinite(src.driftNsps)) {
        out.driftNsps = src.driftNsps;
    } else {
        out.flags &= ~kClockHasDrift;
    }
    if (finiteNonNegative(src.driftUncertaintyNsps)) {
        out.driftUncertaintyNsps = src.driftUncertaintyNsps;
    } else {
        out.flags &= ~kClockHasDriftUncertainty;
    }
    out.refCarrierFrequencyHz = finiteOrZero(src.refCarrierFrequencyHz);
    return out;
}

struct Measurement {
    bool keep = false;
    int32_t flags = 0;
    double antennaCN0DbHz = 0.0;
    double basebandCN0DbHz = 0.0;
    double snrDb = 0.0;
    double agcLevelDb = 0.0;
    double carrierFrequencyHz = 0.0;
    double carrierPhase = 0.0;
    double carrierPhaseUncertainty = 0.0;
    double fullInterSignalBiasNs = 0.0;
    double fullInterSignalBiasUncertaintyNs = 0.0;
    double satelliteInterSignalBiasNs = 0.0;
    double satelliteInterSignalBiasUncertaintyNs = 0.0;
};

inline Measurement measurement(const mnl::MnlMeasurement& src) {
    Measurement out;
    if (src.receivedSvTimeUncertaintyInNs < 0) {
        return out;
    }
    out.keep = true;
    out.flags = static_cast<int32_t>(src.flags) & kMeasFlagMask;
    out.antennaCN0DbHz = clampCn0(src.cN0DbHz);
    out.basebandCN0DbHz = clampCn0(src.basebandCN0DbHz);
    if (std::isfinite(src.snrDb)) {
        out.snrDb = src.snrDb;
    } else {
        out.flags &= ~kMeasHasSnr;
    }
    if (std::isfinite(src.agcLevelDb)) {
        out.agcLevelDb = src.agcLevelDb;
    } else {
        out.flags &= ~kMeasHasAutomaticGainControl;
    }
    const double freq = static_cast<double>(src.carrierFrequencyHz);
    if (std::isfinite(freq) && freq > 0.0) {
        out.carrierFrequencyHz = freq;
    } else {
        out.flags &= ~kMeasHasCarrierFrequency;
    }
    if (std::isfinite(src.carrierPhase)) {
        out.carrierPhase = src.carrierPhase;
    } else {
        out.flags &= ~kMeasHasCarrierPhase;
    }
    if (finiteNonNegative(src.carrierPhaseUncertainty)) {
        out.carrierPhaseUncertainty = src.carrierPhaseUncertainty;
    } else {
        out.flags &= ~kMeasHasCarrierPhaseUncertainty;
    }
    if (std::isfinite(src.fullInterSignalBiasNs)) {
        out.fullInterSignalBiasNs = src.fullInterSignalBiasNs;
    } else {
        out.flags &= ~kMeasHasFullIsb;
    }
    if (finiteNonNegative(src.fullInterSignalBiasUncertaintyNs)) {
        out.fullInterSignalBiasUncertaintyNs = src.fullInterSignalBiasUncertaintyNs;
    } else {
        out.flags &= ~kMeasHasFullIsbUncertainty;
    }
    if (std::isfinite(src.satelliteInterSignalBiasNs)) {
        out.satelliteInterSignalBiasNs = src.satelliteInterSignalBiasNs;
    } else {
        out.flags &= ~kMeasHasSatelliteIsb;
    }
    if (finiteNonNegative(src.satelliteInterSignalBiasUncertaintyNs)) {
        out.satelliteInterSignalBiasUncertaintyNs = src.satelliteInterSignalBiasUncertaintyNs;
    } else {
        out.flags &= ~kMeasHasSatelliteIsbUncertainty;
    }
    return out;
}

inline bool pvtEntriesPairable(size_t pvtEntryCount, size_t measurementCount) {
    return measurementCount > 0 && pvtEntryCount == measurementCount;
}

enum class RefLocationStatus : int32_t {
    Ok = 0,
    InvalidArgument = 1,
    Unsupported = 2,
};

struct RefLocationInput {
    int32_t type = 0;
    int32_t cellType = 0;
    int32_t mcc = 0;
    int32_t mnc = 0;
    int32_t lac = 0;
    int64_t cid = 0;
    int32_t tac = 0;
    int32_t pcid = 0;
};

struct RefLocationWire {
    RefLocationStatus status = RefLocationStatus::InvalidArgument;
    int32_t type = 0;
    int32_t mcc = 0;
    int32_t mnc = 0;
    int32_t lac = 0;
    int32_t cid = 0;
};

inline RefLocationWire refLocation(const RefLocationInput& in) {
    RefLocationWire out;
    if (in.type == kRefLocationNrCellId) {
        out.status = RefLocationStatus::Unsupported;
        return out;
    }
    auto fits16 = [](int32_t value) { return value >= 0 && value <= 65535; };
    if ((in.type != kRefLocationGsmCellId && in.type != kRefLocationUmtsCellId &&
         in.type != kRefLocationLteCellId) ||
        in.cellType != in.type || !fits16(in.mcc) || !fits16(in.mnc) || !fits16(in.lac) ||
        !fits16(in.tac) || !fits16(in.pcid) || in.cid < 0 ||
        in.cid > static_cast<int64_t>(std::numeric_limits<uint32_t>::max())) {
        return out;
    }
    out.status = RefLocationStatus::Ok;
    out.type = in.type;
    out.mcc = in.mcc;
    out.mnc = in.mnc;
    out.lac = in.type == kRefLocationLteCellId ? in.tac : in.lac;
    out.cid = static_cast<int32_t>(static_cast<uint32_t>(in.cid));
    return out;
}

}
