/*
 * SPDX-FileCopyrightText: 2026 The LineageOS Project
 * SPDX-License-Identifier: Apache-2.0
 */

#include "DirectGnssService.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <optional>
#include <utility>

#include "GnssSanitize.h"

namespace mindone::gnss {

namespace {

static_assert(sanitize::kLocHasLatLong == A::GnssLocation::HAS_LAT_LONG);
static_assert(sanitize::kLocHasAltitude == A::GnssLocation::HAS_ALTITUDE);
static_assert(sanitize::kLocHasSpeed == A::GnssLocation::HAS_SPEED);
static_assert(sanitize::kLocHasBearing == A::GnssLocation::HAS_BEARING);
static_assert(sanitize::kLocHasHorizontalAccuracy == A::GnssLocation::HAS_HORIZONTAL_ACCURACY);
static_assert(sanitize::kLocHasVerticalAccuracy == A::GnssLocation::HAS_VERTICAL_ACCURACY);
static_assert(sanitize::kLocHasSpeedAccuracy == A::GnssLocation::HAS_SPEED_ACCURACY);
static_assert(sanitize::kLocHasBearingAccuracy == A::GnssLocation::HAS_BEARING_ACCURACY);

static_assert(sanitize::kSvHasEphemeris ==
              static_cast<int32_t>(A::IGnssCallback::GnssSvFlags::HAS_EPHEMERIS_DATA));
static_assert(sanitize::kSvHasAlmanac ==
              static_cast<int32_t>(A::IGnssCallback::GnssSvFlags::HAS_ALMANAC_DATA));
static_assert(sanitize::kSvUsedInFix ==
              static_cast<int32_t>(A::IGnssCallback::GnssSvFlags::USED_IN_FIX));
static_assert(sanitize::kSvHasCarrierFrequency ==
              static_cast<int32_t>(A::IGnssCallback::GnssSvFlags::HAS_CARRIER_FREQUENCY));

static_assert(sanitize::kClockHasLeapSecond == A::GnssClock::HAS_LEAP_SECOND);
static_assert(sanitize::kClockHasTimeUncertainty == A::GnssClock::HAS_TIME_UNCERTAINTY);
static_assert(sanitize::kClockHasFullBias == A::GnssClock::HAS_FULL_BIAS);
static_assert(sanitize::kClockHasBias == A::GnssClock::HAS_BIAS);
static_assert(sanitize::kClockHasBiasUncertainty == A::GnssClock::HAS_BIAS_UNCERTAINTY);
static_assert(sanitize::kClockHasDrift == A::GnssClock::HAS_DRIFT);
static_assert(sanitize::kClockHasDriftUncertainty == A::GnssClock::HAS_DRIFT_UNCERTAINTY);

static_assert(sanitize::kMeasHasSnr == A::GnssMeasurement::HAS_SNR);
static_assert(sanitize::kMeasHasCarrierFrequency == A::GnssMeasurement::HAS_CARRIER_FREQUENCY);
static_assert(sanitize::kMeasHasCarrierCycles == A::GnssMeasurement::HAS_CARRIER_CYCLES);
static_assert(sanitize::kMeasHasCarrierPhase == A::GnssMeasurement::HAS_CARRIER_PHASE);
static_assert(sanitize::kMeasHasCarrierPhaseUncertainty ==
              A::GnssMeasurement::HAS_CARRIER_PHASE_UNCERTAINTY);
static_assert(sanitize::kMeasHasAutomaticGainControl ==
              A::GnssMeasurement::HAS_AUTOMATIC_GAIN_CONTROL);
static_assert(sanitize::kMeasHasFullIsb == A::GnssMeasurement::HAS_FULL_ISB);
static_assert(sanitize::kMeasHasFullIsbUncertainty ==
              A::GnssMeasurement::HAS_FULL_ISB_UNCERTAINTY);
static_assert(sanitize::kMeasHasSatelliteIsb == A::GnssMeasurement::HAS_SATELLITE_ISB);
static_assert(sanitize::kMeasHasSatelliteIsbUncertainty ==
              A::GnssMeasurement::HAS_SATELLITE_ISB_UNCERTAINTY);

bool validLocation(const A::GnssLocation& location) {
    return std::isfinite(location.latitudeDegrees) && std::isfinite(location.longitudeDegrees) &&
           std::abs(location.latitudeDegrees) <= 90.0 &&
           std::abs(location.longitudeDegrees) <= 180.0 &&
           std::isfinite(location.horizontalAccuracyMeters) &&
           location.horizontalAccuracyMeters >= 0.0f;
}

bool inRange(double value, double low, double high) {
    return sanitize::finiteInRange(value, low, high);
}

bool nonNegative(double value) { return sanitize::finiteNonNegative(value); }

bool validPosition(double latitude, double longitude, double altitude) {
    return inRange(latitude, -90.0, 90.0) && inRange(longitude, -180.0, 180.0) &&
           std::isfinite(altitude);
}

bool validSdkSvid(int32_t constellation, int32_t svid) {
    switch (constellation) {
        case 1:
            return svid >= 1 && svid <= 32;
        case 2:
            return (svid >= 120 && svid <= 151) || (svid >= 183 && svid <= 192);
        case 3:
            return (svid >= 1 && svid <= 25) || (svid >= 93 && svid <= 106);
        case 4:
            return svid >= 183 && svid <= 206;
        case 5:
            return svid >= 1 && svid <= 63;
        case 6:
            return svid >= 1 && svid <= 36;
        case 7:
            return svid >= 1 && svid <= 14;
        default:
            return false;
    }
}

std::optional<A::GnssLocation> toAidlLocation(const mnl::MnlLocation& src) {
    const sanitize::Location clean = sanitize::location(src);
    if (!clean.valid) {
        return std::nullopt;
    }
    A::GnssLocation dst;
    dst.gnssLocationFlags = clean.flags;
    dst.latitudeDegrees = clean.latitudeDegrees;
    dst.longitudeDegrees = clean.longitudeDegrees;
    dst.altitudeMeters = clean.altitudeMeters;
    dst.speedMetersPerSec = clean.speedMetersPerSec;
    dst.bearingDegrees = clean.bearingDegrees;
    dst.horizontalAccuracyMeters = clean.horizontalAccuracyMeters;
    dst.verticalAccuracyMeters = clean.verticalAccuracyMeters;
    dst.speedAccuracyMetersPerSecond = clean.speedAccuracyMetersPerSecond;
    dst.bearingAccuracyDegrees = clean.bearingAccuracyDegrees;
    dst.timestampMillis = src.timestampMs;
    if ((src.elapsedRealtimeFlags & A::ElapsedRealtime::HAS_TIMESTAMP_NS) != 0 &&
        src.elapsedRealtimeTimestampNs <=
                static_cast<uint64_t>(std::numeric_limits<int64_t>::max())) {
        dst.elapsedRealtime.flags = src.elapsedRealtimeFlags;
        dst.elapsedRealtime.timestampNs = static_cast<int64_t>(src.elapsedRealtimeTimestampNs);
        dst.elapsedRealtime.timeUncertaintyNs =
                static_cast<double>(src.elapsedRealtimeTimeUncertaintyNs);
    } else {
        int64_t nowNs = DirectMnlBackend::bootTimeNs();
        if (nowNs > 0) {
            dst.elapsedRealtime.flags = A::ElapsedRealtime::HAS_TIMESTAMP_NS;
            dst.elapsedRealtime.timestampNs = nowNs;
            dst.elapsedRealtime.timeUncertaintyNs = 0.0;
        }
    }
    return dst;
}

std::vector<A::IGnssCallback::GnssSvInfo> toAidlSvList(const mnl::MnlSvStatus& status) {
    std::vector<A::IGnssCallback::GnssSvInfo> out;
    out.reserve(status.svs.size());
    for (const auto& sv : status.svs) {
        const sanitize::SvInfo clean = sanitize::svInfo(sv);
        A::IGnssCallback::GnssSvInfo dst;
        dst.svid = sv.svid;
        dst.constellation = static_cast<A::GnssConstellationType>(sv.constellation);
        dst.cN0Dbhz = clean.cN0Dbhz;
        dst.basebandCN0DbHz = clean.basebandCN0DbHz;
        dst.elevationDegrees = clean.elevationDegrees;
        dst.azimuthDegrees = clean.azimuthDegrees;
        dst.svFlag = clean.svFlag;
        dst.carrierFrequencyHz = clean.carrierFrequencyHz;
        out.push_back(dst);
    }
    return out;
}

int32_t mapCapabilities(uint32_t rawGpsCaps, int32_t rawAidlCaps) {
    using AC = A::IGnssCallback;
    constexpr std::pair<uint32_t, int32_t> kGpsCapMap[] = {
            {1u << 0, AC::CAPABILITY_SCHEDULING},
            {1u << 1, AC::CAPABILITY_MSB},
            {1u << 2, AC::CAPABILITY_MSA},
            {1u << 3, AC::CAPABILITY_SINGLE_SHOT},
            {1u << 4, AC::CAPABILITY_ON_DEMAND_TIME},
            {1u << 6, AC::CAPABILITY_MEASUREMENTS},
            {1u << 7, AC::CAPABILITY_NAV_MESSAGES},
            {1u << 8, AC::CAPABILITY_LOW_POWER_MODE},
            {1u << 9, AC::CAPABILITY_SATELLITE_BLOCKLIST},
            {1u << 10, AC::CAPABILITY_MEASUREMENT_CORRECTIONS},
    };
    int32_t out = 0;
    for (const auto& [srcBit, dstBit] : kGpsCapMap) {
        if ((rawGpsCaps & srcBit) != 0) {
            out |= dstBit;
        }
    }
    constexpr int32_t kAllowedAidlCaps = AC::CAPABILITY_SATELLITE_BLOCKLIST |
                                         AC::CAPABILITY_SATELLITE_PVT |
                                         AC::CAPABILITY_CORRELATION_VECTOR;
    out |= (rawAidlCaps & kAllowedAidlCaps);
    out |= AC::CAPABILITY_SATELLITE_BLOCKLIST;
    return out;
}

A::GnssData toAidlGnssData(const mnl::MnlGnssData& data,
                           const mnl::MnlPvtCorrelation* matchedPvt) {
    A::GnssData out;
    const sanitize::Clock cleanClock = sanitize::clock(data.clock);
    out.clock.gnssClockFlags = cleanClock.flags;
    out.clock.leapSecond = data.clock.leapSecond;
    out.clock.timeNs = data.clock.timeNs;
    out.clock.timeUncertaintyNs = cleanClock.timeUncertaintyNs;
    out.clock.fullBiasNs = data.clock.fullBiasNs;
    out.clock.biasNs = cleanClock.biasNs;
    out.clock.biasUncertaintyNs = cleanClock.biasUncertaintyNs;
    out.clock.driftNsps = cleanClock.driftNsps;
    out.clock.driftUncertaintyNsps = cleanClock.driftUncertaintyNsps;
    out.clock.hwClockDiscontinuityCount =
            static_cast<int32_t>(data.clock.hwClockDiscontinuityCount);
    out.clock.referenceSignalTypeForIsb.constellation =
            static_cast<A::GnssConstellationType>(data.clock.refConstellation);
    out.clock.referenceSignalTypeForIsb.carrierFrequencyHz = cleanClock.refCarrierFrequencyHz;
    out.clock.referenceSignalTypeForIsb.codeType = data.clock.refCodeType;

    int64_t nowNs = DirectMnlBackend::bootTimeNs();
    if (nowNs > 0) {
        out.elapsedRealtime.flags = A::ElapsedRealtime::HAS_TIMESTAMP_NS;
        out.elapsedRealtime.timestampNs = nowNs;
        out.elapsedRealtime.timeUncertaintyNs = 0.0;
    }

    using M = A::GnssMeasurement;
    static_assert(sanitize::kMeasFlagMask ==
                  (M::HAS_SNR | M::HAS_CARRIER_FREQUENCY | M::HAS_CARRIER_CYCLES |
                   M::HAS_CARRIER_PHASE | M::HAS_CARRIER_PHASE_UNCERTAINTY |
                   M::HAS_AUTOMATIC_GAIN_CONTROL | M::HAS_FULL_ISB | M::HAS_FULL_ISB_UNCERTAINTY |
                   M::HAS_SATELLITE_ISB | M::HAS_SATELLITE_ISB_UNCERTAINTY));

    const bool pairPvt = matchedPvt != nullptr &&
                         sanitize::pvtEntriesPairable(matchedPvt->entries.size(),
                                                      data.measurements.size());

    out.measurements.reserve(data.measurements.size());
    for (size_t i = 0; i < data.measurements.size(); ++i) {
        const auto& src = data.measurements[i];
        const sanitize::Measurement clean = sanitize::measurement(src);
        if (!clean.keep) {
            continue;
        }
        A::GnssMeasurement dst;
        dst.flags = clean.flags;
        dst.svid = src.svid;
        dst.signalType.constellation = static_cast<A::GnssConstellationType>(src.constellation);
        dst.signalType.carrierFrequencyHz = clean.carrierFrequencyHz;
        dst.signalType.codeType = src.codeType;
        dst.timeOffsetNs = src.timeOffsetNs;
        dst.state = static_cast<int32_t>(src.state);
        dst.receivedSvTimeInNs = src.receivedSvTimeInNs;
        dst.receivedSvTimeUncertaintyInNs = src.receivedSvTimeUncertaintyInNs;
        dst.antennaCN0DbHz = clean.antennaCN0DbHz;
        dst.basebandCN0DbHz = clean.basebandCN0DbHz;
        dst.pseudorangeRateMps = src.pseudorangeRateMps;
        dst.pseudorangeRateUncertaintyMps = src.pseudorangeRateUncertaintyMps;
        dst.accumulatedDeltaRangeState = src.accumulatedDeltaRangeState;
        dst.accumulatedDeltaRangeM = src.accumulatedDeltaRangeM;
        dst.accumulatedDeltaRangeUncertaintyM = src.accumulatedDeltaRangeUncertaintyM;
        dst.carrierCycles = src.carrierCycles;
        dst.carrierPhase = clean.carrierPhase;
        dst.carrierPhaseUncertainty = clean.carrierPhaseUncertainty;
        dst.multipathIndicator = static_cast<A::GnssMultipathIndicator>(src.multipathIndicator);
        dst.snrDb = clean.snrDb;
        dst.agcLevelDb = clean.agcLevelDb;
        dst.fullInterSignalBiasNs = clean.fullInterSignalBiasNs;
        dst.fullInterSignalBiasUncertaintyNs = clean.fullInterSignalBiasUncertaintyNs;
        dst.satelliteInterSignalBiasNs = clean.satelliteInterSignalBiasNs;
        dst.satelliteInterSignalBiasUncertaintyNs = clean.satelliteInterSignalBiasUncertaintyNs;

        if (pairPvt) {
            const auto& pvt = matchedPvt->entries[i];
            int32_t pvtFlags = static_cast<int32_t>(pvt.satPvtFlags & 0x7u);
            if (pvtFlags != 0) {
                dst.flags |= M::HAS_SATELLITE_PVT;
                dst.satellitePvt.flags = pvtFlags;
                dst.satellitePvt.satPosEcef.posXMeters = pvt.posXMeters;
                dst.satellitePvt.satPosEcef.posYMeters = pvt.posYMeters;
                dst.satellitePvt.satPosEcef.posZMeters = pvt.posZMeters;
                dst.satellitePvt.satPosEcef.ureMeters = pvt.posUreMeters;
                dst.satellitePvt.satVelEcef.velXMps = pvt.velXMps;
                dst.satellitePvt.satVelEcef.velYMps = pvt.velYMps;
                dst.satellitePvt.satVelEcef.velZMps = pvt.velZMps;
                dst.satellitePvt.satVelEcef.ureRateMps = pvt.velUreRateMps;
                dst.satellitePvt.satClockInfo.satHardwareCodeBiasMeters =
                        pvt.satHardwareCodeBiasMeters;
                dst.satellitePvt.satClockInfo.satTimeCorrectionMeters = pvt.satTimeCorrectionMeters;
                dst.satellitePvt.satClockInfo.satClkDriftMps = pvt.satClkDriftMps;
                dst.satellitePvt.ionoDelayMeters = pvt.ionoDelayMeters;
                dst.satellitePvt.tropoDelayMeters = pvt.tropoDelayMeters;
                dst.satellitePvt.ephemerisSource =
                        A::SatellitePvt::SatelliteEphemerisSource::OTHER;
            }
            if (!pvt.magnitudes.empty()) {
                dst.flags |= M::HAS_CORRELATION_VECTOR;
                A::CorrelationVector cv;
                cv.frequencyOffsetMps = pvt.frequencyOffsetMps;
                cv.samplingWidthM = pvt.samplingWidthM;
                cv.samplingStartM = pvt.samplingStartM;
                cv.magnitude = pvt.magnitudes;
                dst.correlationVectors.push_back(std::move(cv));
            }
        }
        out.measurements.push_back(std::move(dst));
    }
    return out;
}

A::GnssPowerStats toAidlPowerStats(const mnl::MnlPowerStats& src) {
    A::GnssPowerStats dst;
    if ((src.elapsedRealtimeFlags & A::ElapsedRealtime::HAS_TIMESTAMP_NS) != 0 &&
        src.elapsedRealtimeTimestampNs >= 0) {
        dst.elapsedRealtime.flags = src.elapsedRealtimeFlags;
        dst.elapsedRealtime.timestampNs = src.elapsedRealtimeTimestampNs;
        dst.elapsedRealtime.timeUncertaintyNs =
                static_cast<double>(src.elapsedRealtimeTimeUncertaintyNs);
    } else {
        int64_t nowNs = DirectMnlBackend::bootTimeNs();
        if (nowNs > 0) {
            dst.elapsedRealtime.flags = A::ElapsedRealtime::HAS_TIMESTAMP_NS;
            dst.elapsedRealtime.timestampNs = nowNs;
            dst.elapsedRealtime.timeUncertaintyNs = 0.0;
        }
    }
    dst.totalEnergyMilliJoule = src.totalEnergyMilliJoule;
    dst.singlebandTrackingModeEnergyMilliJoule = src.singlebandTrackingModeEnergyMilliJoule;
    dst.multibandTrackingModeEnergyMilliJoule = src.multibandTrackingModeEnergyMilliJoule;
    dst.singlebandAcquisitionModeEnergyMilliJoule = src.singlebandAcquisitionModeEnergyMilliJoule;
    dst.multibandAcquisitionModeEnergyMilliJoule = src.multibandAcquisitionModeEnergyMilliJoule;
    dst.otherModesEnergyMilliJoule = src.otherModesEnergyMilliJoule;
    return dst;
}

ndk::ScopedAStatus convertSingleSatCorrection(const MC::SingleSatCorrection& source,
                                              int32_t capabilities,
                                              mnl::MnlSingleSatCorrection& result) {
    auto unsupported = [] {
        return ndk::ScopedAStatus::fromExceptionCode(EX_UNSUPPORTED_OPERATION);
    };
    auto invalid = [] { return directError(A::IGnss::ERROR_INVALID_ARGUMENT); };
    const int32_t constellation = static_cast<int32_t>(source.constellation);
    const int32_t flags = source.singleSatCorrectionFlags;
    if (source.svid < 1 || source.svid > std::numeric_limits<uint16_t>::max() ||
        source.carrierFrequencyHz <= 0) {
        return invalid();
    }
    if (constellation < 1 || constellation > 7) {
        return unsupported();
    }
    if (!validSdkSvid(constellation, source.svid)) {
        return invalid();
    }
    if ((flags & ~0x17) != 0) {
        return unsupported();
    }
    if ((flags & 0x10) != 0 && !std::isfinite(source.combinedAttenuationDb)) {
        return invalid();
    }
    const float frequency = static_cast<float>(source.carrierFrequencyHz);
    if (!std::isfinite(frequency) || frequency <= 0.0f) {
        return invalid();
    }
    result.constellation = static_cast<uint8_t>(constellation);
    result.svid = static_cast<uint16_t>(source.svid);
    result.carrierFrequencyHz = frequency;
    result.flags = static_cast<uint16_t>(flags & 7);
    if ((flags & 1) != 0) {
        if (!inRange(source.probSatIsLos, 0.0, 1.0)) {
            return invalid();
        }
        result.probSatIsLos = source.probSatIsLos;
    }
    if ((flags & 2) != 0) {
        if (!nonNegative(source.combinedExcessPathLengthMeters)) {
            return invalid();
        }
        result.excessPathLengthMeters = source.combinedExcessPathLengthMeters;
    }
    if ((flags & 4) != 0) {
        if (!nonNegative(source.combinedExcessPathLengthUncertaintyMeters)) {
            return invalid();
        }
        result.excessPathLengthUncertaintyMeters =
                source.combinedExcessPathLengthUncertaintyMeters;
    }
    for (const auto& path : source.excessPathInfos) {
        const int32_t pathFlags = path.excessPathInfoFlags;
        if ((pathFlags & ~0x0f) != 0) {
            return unsupported();
        }
        if ((pathFlags & 1) != 0) {
            if (!nonNegative(path.excessPathLengthMeters)) {
                return invalid();
            }
            if ((result.flags & 2u) == 0) {
                result.flags |= 2u;
                result.excessPathLengthMeters = path.excessPathLengthMeters;
            }
        }
        if ((pathFlags & 2) != 0) {
            if (!nonNegative(path.excessPathLengthUncertaintyMeters)) {
                return invalid();
            }
            if ((result.flags & 4u) == 0) {
                result.flags |= 4u;
                result.excessPathLengthUncertaintyMeters = path.excessPathLengthUncertaintyMeters;
            }
        }
        if ((pathFlags & 4) != 0) {
            const auto& plane = path.reflectingPlane;
            if (!validPosition(plane.latitudeDegrees, plane.longitudeDegrees,
                               plane.altitudeMeters) ||
                !inRange(plane.reflectingPlaneAzimuthDegrees, 0.0, 360.0)) {
                return invalid();
            }
            if ((capabilities & 4) != 0 && (result.flags & 8u) == 0) {
                result.flags |= 8u;
                result.planeLatitudeDegrees = plane.latitudeDegrees;
                result.planeLongitudeDegrees = plane.longitudeDegrees;
                result.planeAltitudeMeters = plane.altitudeMeters;
                result.planeAzimuthDegrees = plane.reflectingPlaneAzimuthDegrees;
            }
        }
        if ((pathFlags & 8) != 0 && !std::isfinite(path.attenuationDb)) {
            return invalid();
        }
    }
    if (((result.flags & 1u) != 0 && (capabilities & 1) == 0) ||
        ((result.flags & 6u) != 0 && (capabilities & 2) == 0)) {
        return unsupported();
    }
    return ndk::ScopedAStatus::ok();
}

}

DirectGnssConfiguration::DirectGnssConfiguration(std::shared_ptr<DirectMnlBackend> backend)
    : backend_(std::move(backend)) {}

ndk::ScopedAStatus DirectGnssConfiguration::setSuplVersion(int32_t version) {
    if (version < 0 || version > 0xffffff) {
        return directError(A::IGnss::ERROR_INVALID_ARGUMENT);
    }
    return backend_->setSuplVersion(version) ? ndk::ScopedAStatus::ok() : directError();
}

ndk::ScopedAStatus DirectGnssConfiguration::setSuplMode(int32_t mode) {
    if (mode < 0 || (mode & ~(SUPL_MODE_MSB | SUPL_MODE_MSA)) != 0) {
        return directError(A::IGnss::ERROR_INVALID_ARGUMENT);
    }
    return backend_->setSuplMode(mode) ? ndk::ScopedAStatus::ok() : directError();
}

ndk::ScopedAStatus DirectGnssConfiguration::setLppProfile(int32_t profile) {
    if (profile < 0 || (profile & ~(LPP_PROFILE_USER_PLANE | LPP_PROFILE_CONTROL_PLANE)) != 0) {
        return directError(A::IGnss::ERROR_INVALID_ARGUMENT);
    }
    return backend_->setLppProfile(profile) ? ndk::ScopedAStatus::ok() : directError();
}

ndk::ScopedAStatus DirectGnssConfiguration::setGlonassPositioningProtocol(int32_t protocol) {
    constexpr int32_t allowed = GLONASS_POS_PROTOCOL_RRC_CPLANE | GLONASS_POS_PROTOCOL_RRLP_UPLANE |
                                GLONASS_POS_PROTOCOL_LPP_UPLANE;
    if (protocol < 0 || (protocol & ~allowed) != 0) {
        return directError(A::IGnss::ERROR_INVALID_ARGUMENT);
    }
    return backend_->setGlonassPositioningProtocol(protocol) ? ndk::ScopedAStatus::ok()
                                                             : directError();
}

ndk::ScopedAStatus DirectGnssConfiguration::setEmergencySuplPdn(bool enable) {
    return backend_->setEmergencySuplPdn(enable) ? ndk::ScopedAStatus::ok() : directError();
}

ndk::ScopedAStatus DirectGnssConfiguration::setEsExtensionSec(int32_t seconds) {
    if (seconds < 0) {
        return directError(A::IGnss::ERROR_INVALID_ARGUMENT);
    }
    return backend_->setEsExtensionSec(seconds) ? ndk::ScopedAStatus::ok() : directError();
}

ndk::ScopedAStatus DirectGnssConfiguration::setBlocklist(
        const std::vector<A::BlocklistedSource>& sources) {
    std::vector<std::pair<uint8_t, int16_t>> converted;
    converted.reserve(sources.size());
    for (const auto& source : sources) {
        int32_t constellation = static_cast<int32_t>(source.constellation);
        if (constellation < 0 ||
            constellation > static_cast<int32_t>(A::GnssConstellationType::IRNSS) ||
            source.svid < 0 || source.svid > std::numeric_limits<int16_t>::max()) {
            return directError(A::IGnss::ERROR_INVALID_ARGUMENT);
        }
        converted.emplace_back(static_cast<uint8_t>(constellation),
                               static_cast<int16_t>(source.svid));
    }
    return backend_->setBlocklist(converted) ? ndk::ScopedAStatus::ok() : directError();
}

DirectGnssDebug::DirectGnssDebug(std::shared_ptr<DirectMnlBackend> backend)
    : backend_(std::move(backend)) {}

ndk::ScopedAStatus DirectGnssDebug::getDebugData(DebugData* result) {
    if (!result) {
        return directError(A::IGnss::ERROR_INVALID_ARGUMENT);
    }
    DebugDataSnapshot snap = backend_->getDebugSnapshot();
    DebugData out{};
    if (sanitize::debugPositionUsable(snap.position)) {
        out.position.valid = true;
        out.position.latitudeDegrees = snap.position.latitudeDegrees;
        out.position.longitudeDegrees = snap.position.longitudeDegrees;
        out.position.altitudeMeters = snap.position.altitudeMeters;
        out.position.speedMetersPerSec = snap.position.speedMetersPerSec;
        out.position.bearingDegrees = snap.position.bearingDegrees;
        out.position.horizontalAccuracyMeters = snap.position.horizontalAccuracyMeters;
        out.position.verticalAccuracyMeters = snap.position.verticalAccuracyMeters;
        out.position.speedAccuracyMetersPerSecond = snap.position.speedAccuracyMetersPerSecond;
        out.position.bearingAccuracyDegrees = snap.position.bearingAccuracyDegrees;
        out.position.ageSeconds = snap.position.ageSeconds;
    }
    out.time.timeEstimateMs = snap.time.timeEstimateMs;
    out.time.timeUncertaintyNs = snap.time.timeUncertaintyNs;
    out.time.frequencyUncertaintyNsPerSec = snap.time.frequencyUncertaintyNsPerSec;
    out.satelliteDataArray.reserve(snap.satellites.size());
    for (const auto& sat : snap.satellites) {
        SatelliteData entry{};
        entry.svid = sat.svid;
        entry.constellation = static_cast<A::GnssConstellationType>(sat.constellation);
        if (sat.hasEphemeris) {
            entry.ephemerisType = SatelliteEphemerisType::EPHEMERIS;
        } else if (sat.hasAlmanac) {
            entry.ephemerisType = SatelliteEphemerisType::ALMANAC_ONLY;
        } else {
            entry.ephemerisType = SatelliteEphemerisType::NOT_AVAILABLE;
        }
        entry.ephemerisHealth = SatelliteEphemerisHealth::UNKNOWN;
        entry.ephemerisSource = A::SatellitePvt::SatelliteEphemerisSource::OTHER;
        out.satelliteDataArray.push_back(entry);
    }
    *result = std::move(out);
    return ndk::ScopedAStatus::ok();
}

DirectGnssMeasurement::DirectGnssMeasurement(std::shared_ptr<DirectMnlBackend> backend)
    : backend_(std::move(backend)) {}

DirectGnssMeasurement::~DirectGnssMeasurement() { shutdown(); }

void DirectGnssMeasurement::shutdown() {
    std::lock_guard lock(mutex_);
    auto status = closeLocked();
    static_cast<void>(status.isOk());
}

void DirectGnssMeasurement::onClientDied(const void* cookie) {
    std::lock_guard lock(mutex_);
    if (!clientDeath_.matches(cookie)) {
        return;
    }
    auto status = closeLocked();
    static_cast<void>(status.isOk());
}

ndk::ScopedAStatus DirectGnssMeasurement::closeLocked() {
    if (!slot_) {
        return ndk::ScopedAStatus::ok();
    }
    slot_->invalidate();
    slot_.reset();
    clientDeath_.reset();
    return backend_->closeMeasurement() ? ndk::ScopedAStatus::ok()
                                        : directErrorMsg("Direct measurement close failed");
}

ndk::ScopedAStatus DirectGnssMeasurement::close() {
    if (directCallbacksInFlight || DirectMnlBackend::isDispatching()) {
        return directErrorMsg("Reentrant measurement close");
    }
    std::unique_lock lock(mutex_, std::try_to_lock);
    if (!lock) {
        return directErrorMsg("Measurement operation busy");
    }
    return closeLocked();
}

ndk::ScopedAStatus DirectGnssMeasurement::setCallback(
        const std::shared_ptr<A::IGnssMeasurementCallback>& callback, bool enableFullTracking,
        bool enableCorrVecOutputs) {
    Options options{};
    options.enableFullTracking = enableFullTracking;
    options.enableCorrVecOutputs = enableCorrVecOutputs;
    options.intervalMs = kMinMeasurementIntervalMs;
    return setCallbackWithOptions(callback, options);
}

ndk::ScopedAStatus DirectGnssMeasurement::setCallbackWithOptions(
        const std::shared_ptr<A::IGnssMeasurementCallback>& callback, const Options& options) {
    if (!callback || options.intervalMs < 0) {
        return directErrorMsg("Invalid measurement options", A::IGnss::ERROR_INVALID_ARGUMENT);
    }
    if (directCallbacksInFlight || DirectMnlBackend::isDispatching()) {
        return directErrorMsg("Reentrant measurement registration");
    }
    std::unique_lock lock(mutex_, std::try_to_lock);
    if (!lock) {
        return directErrorMsg("Measurement operation busy");
    }
    auto closed = closeLocked();
    if (!closed.isOk()) {
        return closed;
    }
    if (!clientDeath_.attach(callback, ref<DirectGnssMeasurement>())) {
        return directErrorMsg("Cannot monitor measurement callback death");
    }
    auto slot = std::make_shared<DirectCallbackSlot<A::IGnssMeasurementCallback>>(callback);
    auto listener = std::make_shared<MeasurementEventListener>();
    listener->onMeasurement = [slot](const mnl::MnlGnssData& data,
                                     const mnl::MnlPvtCorrelation* matchedPvt) {
        if (auto target = slot->get()) {
            auto sent = target->gnssMeasurementCb(toAidlGnssData(data, matchedPvt));
            static_cast<void>(sent.isOk());
        }
    };
    slot_ = slot;
    if (!backend_->setMeasurementListener(listener, options.enableFullTracking,
                                          options.enableCorrVecOutputs, options.intervalMs)) {
        slot_->invalidate();
        slot_.reset();
        clientDeath_.reset();
        return directErrorMsg("Direct measurement registration failed");
    }
    return ndk::ScopedAStatus::ok();
}

DirectGnssNavigationMessage::DirectGnssNavigationMessage(std::shared_ptr<DirectMnlBackend> backend)
    : backend_(std::move(backend)) {}

DirectGnssNavigationMessage::~DirectGnssNavigationMessage() { shutdown(); }

void DirectGnssNavigationMessage::open() {
    std::lock_guard lock(mutex_);
    enabled_ = true;
}

void DirectGnssNavigationMessage::shutdown() {
    std::lock_guard lock(mutex_);
    enabled_ = false;
    auto status = closeLocked();
    static_cast<void>(status.isOk());
}

void DirectGnssNavigationMessage::onClientDied(const void* cookie) {
    std::lock_guard lock(mutex_);
    if (!clientDeath_.matches(cookie)) {
        return;
    }
    auto status = closeLocked();
    static_cast<void>(status.isOk());
}

ndk::ScopedAStatus DirectGnssNavigationMessage::closeLocked() {
    if (!slot_) {
        return ndk::ScopedAStatus::ok();
    }
    slot_->invalidate();
    slot_.reset();
    clientDeath_.reset();
    return backend_->closeNavigation() ? ndk::ScopedAStatus::ok() : directError();
}

ndk::ScopedAStatus DirectGnssNavigationMessage::close() {
    if (directCallbacksInFlight || DirectMnlBackend::isDispatching()) {
        return directError();
    }
    std::unique_lock lock(mutex_, std::try_to_lock);
    return lock ? closeLocked() : directError();
}

ndk::ScopedAStatus DirectGnssNavigationMessage::setCallback(
        const std::shared_ptr<A::IGnssNavigationMessageCallback>& callback) {
    if (!callback) {
        return directError(A::IGnss::ERROR_INVALID_ARGUMENT);
    }
    if (directCallbacksInFlight || DirectMnlBackend::isDispatching()) {
        return directError();
    }
    std::unique_lock lock(mutex_, std::try_to_lock);
    if (!lock || !enabled_) {
        return directError();
    }
    if (slot_) {
        return directError(A::IGnss::ERROR_ALREADY_INIT);
    }
    if (!clientDeath_.attach(callback, ref<DirectGnssNavigationMessage>())) {
        return directError();
    }
    auto slot = std::make_shared<DirectCallbackSlot<A::IGnssNavigationMessageCallback>>(callback);
    auto listener = std::make_shared<NavigationEventListener>();
    listener->onNavigationMessage = [slot](const mnl::MnlNavigationMessage& src) {
        if (auto target = slot->get()) {
            A::IGnssNavigationMessageCallback::GnssNavigationMessage dst{};
            dst.svid = src.svid;
            dst.type = static_cast<decltype(dst.type)>(src.type);
            dst.status = src.status;
            dst.messageId = src.messageId;
            dst.submessageId = src.submessageId;
            dst.data.assign(src.data.begin(), src.data.end());
            auto sent = target->gnssNavigationMessageCb(dst);
            static_cast<void>(sent.isOk());
        }
    };
    slot_ = slot;
    if (!backend_->setNavigationListener(listener)) {
        slot_->invalidate();
        slot_.reset();
        clientDeath_.reset();
        return directError();
    }
    return ndk::ScopedAStatus::ok();
}

DirectGnssMeasurementCorrections::DirectGnssMeasurementCorrections(
        std::shared_ptr<DirectMnlBackend> backend)
    : backend_(std::move(backend)) {}

DirectGnssMeasurementCorrections::~DirectGnssMeasurementCorrections() { shutdown(); }

void DirectGnssMeasurementCorrections::open() {
    std::lock_guard lock(mutex_);
    enabled_ = true;
}

void DirectGnssMeasurementCorrections::shutdown() {
    std::lock_guard lock(mutex_);
    enabled_ = false;
    resetLocked();
}

void DirectGnssMeasurementCorrections::onClientDied(const void* cookie) {
    std::lock_guard lock(mutex_);
    if (!clientDeath_.matches(cookie)) {
        return;
    }
    resetLocked();
}

void DirectGnssMeasurementCorrections::resetLocked() {
    if (slot_) {
        slot_->invalidate();
    }
    slot_.reset();
    capabilities_ = 0;
    clientDeath_.reset();
}

ndk::ScopedAStatus DirectGnssMeasurementCorrections::setCallback(
        const std::shared_ptr<MC::IMeasurementCorrectionsCallback>& callback) {
    if (!callback) {
        return directError(A::IGnss::ERROR_INVALID_ARGUMENT);
    }
    if (directCallbacksInFlight != 0 || DirectMnlBackend::isDispatching()) {
        return directError();
    }
    constexpr int32_t kCapabilities = 7;
    std::shared_ptr<DirectCallbackSlot<MC::IMeasurementCorrectionsCallback>> slot;
    {
        std::unique_lock lock(mutex_, std::try_to_lock);
        if (!lock || !enabled_) {
            return directError();
        }
        resetLocked();
        if (!clientDeath_.attach(callback, ref<DirectGnssMeasurementCorrections>())) {
            return directError();
        }
        slot = std::make_shared<DirectCallbackSlot<MC::IMeasurementCorrectionsCallback>>(callback);
        slot_ = slot;
        capabilities_ = kCapabilities;
    }
    auto target = slot->get();
    auto sent = target ? target->setCapabilitiesCb(kCapabilities) : directError();
    if (!sent.isOk()) {
        target.reset();
        std::lock_guard lock(mutex_);
        if (slot_ == slot) {
            resetLocked();
        }
        return ndk::ScopedAStatus::fromExceptionCode(EX_UNSUPPORTED_OPERATION);
    }
    return ndk::ScopedAStatus::ok();
}

ndk::ScopedAStatus DirectGnssMeasurementCorrections::setCorrections(
        const MC::MeasurementCorrections& source) {
    std::unique_lock lock(mutex_, std::try_to_lock);
    if (!lock || !enabled_ || !slot_ || capabilities_ <= 0) {
        return directError();
    }
    if (source.satCorrections.size() > mnl::kMaxSvs) {
        return ndk::ScopedAStatus::fromExceptionCode(EX_UNSUPPORTED_OPERATION);
    }
    if (!validPosition(source.latitudeDegrees, source.longitudeDegrees, source.altitudeMeters) ||
        !nonNegative(source.horizontalPositionUncertaintyMeters) ||
        !nonNegative(source.verticalPositionUncertaintyMeters) ||
        source.toaGpsNanosecondsOfWeek < 0 ||
        source.toaGpsNanosecondsOfWeek >= 604800000000000LL) {
        return directError(A::IGnss::ERROR_INVALID_ARGUMENT);
    }
    if (source.hasEnvironmentBearing &&
        (!inRange(source.environmentBearingDegrees, 0.0, 360.0) ||
         !inRange(source.environmentBearingUncertaintyDegrees, 0.0, 180.0))) {
        return directError(A::IGnss::ERROR_INVALID_ARGUMENT);
    }
    mnl::MnlMeasurementCorrections wire{};
    wire.latitudeDegrees = source.latitudeDegrees;
    wire.longitudeDegrees = source.longitudeDegrees;
    wire.altitudeMeters = source.altitudeMeters;
    wire.horizontalPositionUncertaintyMeters = source.horizontalPositionUncertaintyMeters;
    wire.verticalPositionUncertaintyMeters = source.verticalPositionUncertaintyMeters;
    wire.toaGpsNanosecondsOfWeek = static_cast<uint64_t>(source.toaGpsNanosecondsOfWeek);
    wire.hasEnvironmentBearing = source.hasEnvironmentBearing;
    if (source.hasEnvironmentBearing) {
        wire.environmentBearingDegrees = source.environmentBearingDegrees == 0.0f
                                                 ? 360.0f
                                                 : source.environmentBearingDegrees;
        wire.environmentBearingUncertaintyDegrees = source.environmentBearingUncertaintyDegrees;
    }
    wire.satCorrections.resize(source.satCorrections.size());
    for (size_t i = 0; i < source.satCorrections.size(); ++i) {
        auto status = convertSingleSatCorrection(source.satCorrections[i], capabilities_,
                                                 wire.satCorrections[i]);
        if (!status.isOk()) {
            return status;
        }
    }
    return backend_->setMeasurementCorrections(wire) ? ndk::ScopedAStatus::ok() : directError();
}

DirectGnssVisibilityControl::DirectGnssVisibilityControl(std::shared_ptr<DirectMnlBackend> backend)
    : backend_(std::move(backend)) {}

DirectGnssVisibilityControl::~DirectGnssVisibilityControl() { shutdown(); }

void DirectGnssVisibilityControl::shutdown() {
    std::lock_guard lock(mutex_);
    backend_->clearVisibilityListener();
    if (slot_) {
        slot_->invalidate();
    }
    slot_.reset();
}

ndk::ScopedAStatus DirectGnssVisibilityControl::setCallback(
        const std::shared_ptr<VC::IGnssVisibilityControlCallback>& callback) {
    if (!callback) {
        return directError(A::IGnss::ERROR_INVALID_ARGUMENT);
    }
    if (directCallbacksInFlight || DirectMnlBackend::isDispatching()) {
        return directError();
    }
    std::unique_lock lock(mutex_, std::try_to_lock);
    if (!lock) {
        return directError();
    }
    if (slot_) {
        slot_->invalidate();
    }
    auto slot = std::make_shared<DirectCallbackSlot<VC::IGnssVisibilityControlCallback>>(callback);
    auto listener = std::make_shared<VisibilityEventListener>();
    listener->onNfwNotify = [slot](const mnl::MnlNfwNotification& src) {
        if (auto target = slot->get()) {
            using C = VC::IGnssVisibilityControlCallback;
            C::NfwNotification dst{};
            dst.proxyAppPackageName = src.proxyAppPackageName;
            dst.protocolStack = static_cast<C::NfwProtocolStack>(src.protocolStack);
            dst.otherProtocolStackName = src.otherProtocolStackName;
            dst.requestor = static_cast<C::NfwRequestor>(src.requestor);
            dst.requestorId = src.requestorId;
            dst.responseType = static_cast<C::NfwResponseType>(src.responseType);
            dst.inEmergencyMode = src.inEmergencyMode;
            dst.isCachedLocation = src.isCachedLocation;
            auto sent = target->nfwNotifyCb(dst);
            static_cast<void>(sent.isOk());
        }
    };
    listener->isInEmergencySession = [slot]() {
        bool emergency = false;
        if (auto target = slot->get()) {
            if (!target->isInEmergencySession(&emergency).isOk()) {
                emergency = false;
            }
        }
        return emergency;
    };
    slot_ = slot;
    backend_->setVisibilityListener(listener);
    return ndk::ScopedAStatus::ok();
}

ndk::ScopedAStatus DirectGnssVisibilityControl::enableNfwLocationAccess(
        const std::vector<std::string>& proxyApps) {
    std::unique_lock lock(mutex_, std::try_to_lock);
    if (!lock) {
        return directError();
    }
    return backend_->enableNfwLocationAccess(proxyApps) ? ndk::ScopedAStatus::ok() : directError();
}

DirectAGnss::DirectAGnss(std::shared_ptr<DirectMnlBackend> backend)
    : backend_(std::move(backend)) {}

DirectAGnss::~DirectAGnss() { shutdown(); }

void DirectAGnss::shutdown() {
    std::lock_guard lock(mutex_);
    backend_->clearAGnssListener();
    if (slot_) {
        slot_->invalidate();
    }
    slot_.reset();
}

ndk::ScopedAStatus DirectAGnss::setCallback(const std::shared_ptr<A::IAGnssCallback>& callback) {
    if (!callback) {
        return directError(A::IGnss::ERROR_INVALID_ARGUMENT);
    }
    if (directCallbacksInFlight || DirectMnlBackend::isDispatching()) {
        return directError();
    }
    std::unique_lock lock(mutex_, std::try_to_lock);
    if (!lock) {
        return directError();
    }
    if (slot_) {
        slot_->invalidate();
    }
    auto slot = std::make_shared<DirectCallbackSlot<A::IAGnssCallback>>(callback);
    auto listener = std::make_shared<AGnssEventListener>();
    listener->onDataConnRequest = [slot](int32_t agpsType) {
        if (auto target = slot->get()) {
            auto sent = target->agnssStatusCb(
                    static_cast<A::IAGnssCallback::AGnssType>(agpsType),
                    A::IAGnssCallback::AGnssStatusValue::REQUEST_AGNSS_DATA_CONN);
            static_cast<void>(sent.isOk());
        }
    };
    listener->onDataConnRelease = [slot](int32_t agpsType) {
        if (auto target = slot->get()) {
            auto sent = target->agnssStatusCb(
                    static_cast<A::IAGnssCallback::AGnssType>(agpsType),
                    A::IAGnssCallback::AGnssStatusValue::RELEASE_AGNSS_DATA_CONN);
            static_cast<void>(sent.isOk());
        }
    };
    slot_ = slot;
    backend_->setAGnssListener(listener);
    return ndk::ScopedAStatus::ok();
}

ndk::ScopedAStatus DirectAGnss::dataConnClosed() {
    return backend_->dataConnClosed() ? ndk::ScopedAStatus::ok() : directError();
}

ndk::ScopedAStatus DirectAGnss::dataConnFailed() {
    return backend_->dataConnFailed() ? ndk::ScopedAStatus::ok() : directError();
}

ndk::ScopedAStatus DirectAGnss::setServer(A::IAGnssCallback::AGnssType type,
                                          const std::string& hostname, int32_t port) {
    int32_t value = static_cast<int32_t>(type);
    if (value < 1 || value > 4 || hostname.empty() || port < 1 || port > 65535) {
        return directError(A::IGnss::ERROR_INVALID_ARGUMENT);
    }
    return backend_->setServer(value, hostname, port) ? ndk::ScopedAStatus::ok() : directError();
}

ndk::ScopedAStatus DirectAGnss::dataConnOpen(int64_t networkHandle, const std::string& apn,
                                             ApnIpType apnIpType) {
    int32_t ipType = static_cast<int32_t>(apnIpType);
    if (ipType < 0 || ipType > 3) {
        return directError(A::IGnss::ERROR_INVALID_ARGUMENT);
    }
    return backend_->dataConnOpen(networkHandle, apn, ipType) ? ndk::ScopedAStatus::ok()
                                                              : directError();
}

DirectAGnssRil::DirectAGnssRil(std::shared_ptr<DirectMnlBackend> backend)
    : backend_(std::move(backend)) {}

DirectAGnssRil::~DirectAGnssRil() { shutdown(); }

void DirectAGnssRil::shutdown() {
    std::lock_guard lock(mutex_);
    backend_->clearAGnssRilListener();
    if (slot_) {
        slot_->invalidate();
    }
    slot_.reset();
}

ndk::ScopedAStatus DirectAGnssRil::setCallback(
        const std::shared_ptr<A::IAGnssRilCallback>& callback) {
    if (!callback) {
        return directError(A::IGnss::ERROR_INVALID_ARGUMENT);
    }
    if (directCallbacksInFlight || DirectMnlBackend::isDispatching()) {
        return directError();
    }
    std::unique_lock lock(mutex_, std::try_to_lock);
    if (!lock) {
        return directError();
    }
    if (slot_) {
        slot_->invalidate();
    }
    auto slot = std::make_shared<DirectCallbackSlot<A::IAGnssRilCallback>>(callback);
    auto listener = std::make_shared<AGnssRilEventListener>();
    listener->onRequestSetId = [slot](uint32_t flags) {
        if (auto target = slot->get()) {
            auto sent = target->requestSetIdCb(static_cast<int32_t>(flags & 3u));
            static_cast<void>(sent.isOk());
        }
    };
    listener->onRequestRefLoc = [slot]() {
        if (auto target = slot->get()) {
            auto sent = target->requestRefLocCb();
            static_cast<void>(sent.isOk());
        }
    };
    slot_ = slot;
    backend_->setAGnssRilListener(listener);
    return ndk::ScopedAStatus::ok();
}

ndk::ScopedAStatus DirectAGnssRil::setRefLocation(const AGnssRefLocation& location) {
    static_assert(sanitize::kRefLocationGsmCellId ==
                  static_cast<int32_t>(AGnssRefLocationType::GSM_CELLID));
    static_assert(sanitize::kRefLocationUmtsCellId ==
                  static_cast<int32_t>(AGnssRefLocationType::UMTS_CELLID));
    static_assert(sanitize::kRefLocationLteCellId ==
                  static_cast<int32_t>(AGnssRefLocationType::LTE_CELLID));
    static_assert(sanitize::kRefLocationNrCellId ==
                  static_cast<int32_t>(AGnssRefLocationType::NR_CELLID));
    const auto& cell = location.cellID;
    sanitize::RefLocationInput input;
    input.type = static_cast<int32_t>(location.type);
    input.cellType = static_cast<int32_t>(cell.type);
    input.mcc = cell.mcc;
    input.mnc = cell.mnc;
    input.lac = cell.lac;
    input.cid = cell.cid;
    input.tac = cell.tac;
    input.pcid = cell.pcid;
    const sanitize::RefLocationWire wire = sanitize::refLocation(input);
    if (wire.status == sanitize::RefLocationStatus::Unsupported) {
        return ndk::ScopedAStatus::fromExceptionCode(EX_UNSUPPORTED_OPERATION);
    }
    if (wire.status != sanitize::RefLocationStatus::Ok) {
        return directError(A::IGnss::ERROR_INVALID_ARGUMENT);
    }
    return backend_->setRefLocation(wire.type, wire.mcc, wire.mnc, wire.lac, wire.cid)
                   ? ndk::ScopedAStatus::ok()
                   : directError();
}

ndk::ScopedAStatus DirectAGnssRil::setSetId(SetIdType type, const std::string& setid) {
    int32_t rawType = static_cast<int32_t>(type);
    if (rawType < 0 || rawType > 2 || (type == SetIdType::NONE && !setid.empty())) {
        return directError(A::IGnss::ERROR_INVALID_ARGUMENT);
    }
    return backend_->setSetId(rawType, setid) ? ndk::ScopedAStatus::ok() : directError();
}

ndk::ScopedAStatus DirectAGnssRil::updateNetworkState(const NetworkAttributes& attributes) {
    if (attributes.isConnected && (attributes.capabilities & ~3) != 0) {
        return directError(A::IGnss::ERROR_INVALID_ARGUMENT);
    }
    uint16_t caps = attributes.isConnected ? static_cast<uint16_t>(attributes.capabilities) : 0;
    std::string_view apn = attributes.isConnected ? std::string_view(attributes.apn) : "";
    return backend_->updateNetworkState(attributes.networkHandle, attributes.isConnected, caps, apn)
                   ? ndk::ScopedAStatus::ok()
                   : directError();
}

DirectGnssPowerIndication::DirectGnssPowerIndication(std::shared_ptr<DirectMnlBackend> backend)
    : backend_(std::move(backend)) {}

DirectGnssPowerIndication::~DirectGnssPowerIndication() { shutdown(); }

void DirectGnssPowerIndication::shutdown() {
    std::lock_guard lock(mutex_);
    resetLocked();
}

void DirectGnssPowerIndication::onClientDied(const void* cookie) {
    std::lock_guard lock(mutex_);
    if (!clientDeath_.matches(cookie)) {
        return;
    }
    resetLocked();
}

void DirectGnssPowerIndication::resetLocked() {
    backend_->clearPowerListener();
    if (slot_) {
        slot_->invalidate();
    }
    slot_.reset();
    clientDeath_.reset();
}

ndk::ScopedAStatus DirectGnssPowerIndication::setCallback(
        const std::shared_ptr<A::IGnssPowerIndicationCallback>& callback) {
    if (!callback) {
        return directError(A::IGnss::ERROR_INVALID_ARGUMENT);
    }
    if (directCallbacksInFlight || DirectMnlBackend::isDispatching()) {
        return directError();
    }
    std::unique_lock lock(mutex_, std::try_to_lock);
    if (!lock) {
        return directError();
    }
    resetLocked();
    if (!clientDeath_.attach(callback, ref<DirectGnssPowerIndication>())) {
        return directError();
    }
    auto slot = std::make_shared<DirectCallbackSlot<A::IGnssPowerIndicationCallback>>(callback);
    auto listener = std::make_shared<PowerEventListener>();
    listener->onPowerCapabilities = [slot](int32_t capabilities) {
        if (auto target = slot->get()) {
            auto sent = target->setCapabilitiesCb(capabilities);
            static_cast<void>(sent.isOk());
        }
    };
    listener->onPowerStats = [slot](const mnl::MnlPowerStats& stats) {
        if (auto target = slot->get()) {
            auto sent = target->gnssPowerStatsCb(toAidlPowerStats(stats));
            static_cast<void>(sent.isOk());
        }
    };
    slot_ = slot;
    std::optional<int32_t> cachedCaps;
    if (!backend_->setPowerListener(listener, &cachedCaps)) {
        resetLocked();
        return directError();
    }
    lock.unlock();
    if (cachedCaps.has_value()) {
        if (auto target = slot->get()) {
            auto sent = target->setCapabilitiesCb(*cachedCaps);
            static_cast<void>(sent.isOk());
        }
    }
    return ndk::ScopedAStatus::ok();
}

ndk::ScopedAStatus DirectGnssPowerIndication::requestGnssPowerStats() {
    return backend_->requestPowerStats() ? ndk::ScopedAStatus::ok() : directError();
}

DirectGnss::DirectGnss(std::shared_ptr<DirectMnlBackend> backend)
    : backend_(std::move(backend)),
      configuration_(ndk::SharedRefBase::make<DirectGnssConfiguration>(backend_)),
      debug_(ndk::SharedRefBase::make<DirectGnssDebug>(backend_)),
      measurement_(ndk::SharedRefBase::make<DirectGnssMeasurement>(backend_)),
      navigation_(ndk::SharedRefBase::make<DirectGnssNavigationMessage>(backend_)),
      corrections_(ndk::SharedRefBase::make<DirectGnssMeasurementCorrections>(backend_)),
      visibility_(ndk::SharedRefBase::make<DirectGnssVisibilityControl>(backend_)),
      agnss_(ndk::SharedRefBase::make<DirectAGnss>(backend_)),
      agnssRil_(ndk::SharedRefBase::make<DirectAGnssRil>(backend_)),
      powerIndication_(ndk::SharedRefBase::make<DirectGnssPowerIndication>(backend_)) {}

DirectGnss::~DirectGnss() {
    auto status = closeSession(true);
    static_cast<void>(status.isOk());
}

void DirectGnss::onClientDied(const void* cookie) {
    auto status = closeSession(true, cookie);
    static_cast<void>(status.isOk());
}

ndk::ScopedAStatus DirectGnss::setCallback(const std::shared_ptr<A::IGnssCallback>& callback) {
    if (!callback) {
        return directError(ERROR_INVALID_ARGUMENT);
    }
    if (directCallbacksInFlight || DirectMnlBackend::isDispatching()) {
        return directError();
    }
    std::unique_lock lock(mutex_, std::try_to_lock);
    if (!lock) {
        return directError();
    }
    if (slot_) {
        auto closed = resetLocked();
        static_cast<void>(closed.isOk());
    }
    if (!clientDeath_.attach(callback, ref<DirectGnss>())) {
        return directError();
    }
    auto slot = std::make_shared<DirectCallbackSlot<A::IGnssCallback>>(callback);
    auto listener = std::make_shared<GnssEventListener>();
    listener->onLocation = [slot](const mnl::MnlLocation& loc) {
        auto converted = toAidlLocation(loc);
        if (!converted.has_value()) {
            return;
        }
        if (auto target = slot->get()) {
            auto sent = target->gnssLocationCb(*converted);
            static_cast<void>(sent.isOk());
        }
    };
    listener->onStatus = [slot](uint32_t status) {
        if (auto target = slot->get()) {
            auto sent = target->gnssStatusCb(static_cast<A::IGnssCallback::GnssStatusValue>(status));
            static_cast<void>(sent.isOk());
        }
    };
    listener->onSvStatus = [slot](const mnl::MnlSvStatus& status) {
        if (auto target = slot->get()) {
            auto sent = target->gnssSvStatusCb(toAidlSvList(status));
            static_cast<void>(sent.isOk());
        }
    };
    listener->onNmea = [slot](int64_t timestampMs, std::string_view nmea) {
        if (auto target = slot->get()) {
            auto sent = target->gnssNmeaCb(timestampMs, std::string(nmea));
            static_cast<void>(sent.isOk());
        }
    };
    listener->onCapabilities = [slot](uint32_t rawGpsCaps, int32_t rawAidlCaps) {
        if (auto target = slot->get()) {
            auto sent = target->gnssSetCapabilitiesCb(mapCapabilities(rawGpsCaps, rawAidlCaps));
            static_cast<void>(sent.isOk());
        }
    };
    listener->onSystemInfo = [slot](int32_t yearOfHw, std::string_view name) {
        if (auto target = slot->get()) {
            A::IGnssCallback::GnssSystemInfo info{};
            info.yearOfHw = yearOfHw;
            info.name = std::string(name);
            auto sent = target->gnssSetSystemInfoCb(info);
            static_cast<void>(sent.isOk());
        }
    };
    listener->onAcquireWakelock = [slot]() {
        if (auto target = slot->get()) {
            auto sent = target->gnssAcquireWakelockCb();
            static_cast<void>(sent.isOk());
        }
    };
    listener->onReleaseWakelock = [slot]() {
        if (auto target = slot->get()) {
            auto sent = target->gnssReleaseWakelockCb();
            static_cast<void>(sent.isOk());
        }
    };
    listener->onRequestTime = [slot]() {
        if (auto target = slot->get()) {
            auto sent = target->gnssRequestTimeCb();
            static_cast<void>(sent.isOk());
        }
    };
    listener->onRequestLocation = [slot](bool independentFromGnss, bool isUserEmergency) {
        if (auto target = slot->get()) {
            auto sent = target->gnssRequestLocationCb(independentFromGnss, isUserEmergency);
            static_cast<void>(sent.isOk());
        }
    };
    slot_ = slot;
    navigation_->open();
    corrections_->open();
    DirectMnlBackend::InitialSessionInfo initInfo{};
    if (!backend_->openSessionNoCallbacks(listener, &initInfo)) {
        auto cleanup = resetLocked();
        static_cast<void>(cleanup.isOk());
        return directError();
    }
    lock.unlock();
    backend_->dispatchInitialSessionInfo(listener, initInfo);
    return ndk::ScopedAStatus::ok();
}

ndk::ScopedAStatus DirectGnss::resetLocked() {
    measurement_->shutdown();
    navigation_->shutdown();
    corrections_->shutdown();
    visibility_->shutdown();
    agnss_->shutdown();
    agnssRil_->shutdown();
    powerIndication_->shutdown();
    if (!slot_) {
        return ndk::ScopedAStatus::ok();
    }
    const bool closed = backend_->closeSession();
    slot_->invalidate();
    slot_.reset();
    clientDeath_.reset();
    return closed ? ndk::ScopedAStatus::ok() : directError();
}

ndk::ScopedAStatus DirectGnss::closeSession(bool wait, const void* cookie) {
    if (!wait && (directCallbacksInFlight || DirectMnlBackend::isDispatching())) {
        return directError();
    }
    std::unique_lock lock(mutex_, std::defer_lock);
    if (wait) {
        lock.lock();
    } else if (!lock.try_lock()) {
        return directError();
    }
    if (cookie != nullptr && !clientDeath_.matches(cookie)) {
        return ndk::ScopedAStatus::ok();
    }
    return resetLocked();
}

ndk::ScopedAStatus DirectGnss::close() { return closeSession(false); }

ndk::ScopedAStatus DirectGnss::start() {
    std::unique_lock lock(mutex_, std::try_to_lock);
    if (!lock || !slot_) {
        return directError();
    }
    return backend_->startLocation() ? ndk::ScopedAStatus::ok() : directError();
}

ndk::ScopedAStatus DirectGnss::stop() {
    std::unique_lock lock(mutex_, std::try_to_lock);
    if (!lock || !slot_) {
        return directError();
    }
    return backend_->stopLocation() ? ndk::ScopedAStatus::ok() : directError();
}

ndk::ScopedAStatus DirectGnss::startSvStatus() {
    std::unique_lock lock(mutex_, std::try_to_lock);
    if (!lock || !slot_) {
        return directError();
    }
    return backend_->setSvStatusEnabled(true) ? ndk::ScopedAStatus::ok() : directError();
}

ndk::ScopedAStatus DirectGnss::stopSvStatus() {
    std::unique_lock lock(mutex_, std::try_to_lock);
    if (!lock || !slot_) {
        return directError();
    }
    return backend_->setSvStatusEnabled(false) ? ndk::ScopedAStatus::ok() : directError();
}

ndk::ScopedAStatus DirectGnss::startNmea() {
    std::unique_lock lock(mutex_, std::try_to_lock);
    if (!lock || !slot_) {
        return directError();
    }
    return backend_->setNmeaEnabled(true) ? ndk::ScopedAStatus::ok() : directError();
}

ndk::ScopedAStatus DirectGnss::stopNmea() {
    std::unique_lock lock(mutex_, std::try_to_lock);
    if (!lock || !slot_) {
        return directError();
    }
    return backend_->setNmeaEnabled(false) ? ndk::ScopedAStatus::ok() : directError();
}

ndk::ScopedAStatus DirectGnss::injectTime(int64_t timeMs, int64_t referenceMs,
                                          int32_t uncertaintyMs) {
    if (uncertaintyMs < 0) {
        return directError(ERROR_INVALID_ARGUMENT);
    }
    std::unique_lock lock(mutex_, std::try_to_lock);
    if (!lock || !slot_) {
        return directError();
    }
    return backend_->injectTime(timeMs, referenceMs, uncertaintyMs) ? ndk::ScopedAStatus::ok()
                                                                    : directError();
}

ndk::ScopedAStatus DirectGnss::injectLocation(const A::GnssLocation& location) {
    if (!validLocation(location)) {
        return directError(ERROR_INVALID_ARGUMENT);
    }
    std::unique_lock lock(mutex_, std::try_to_lock);
    if (!lock || !slot_) {
        return directError();
    }
    return backend_->injectLocation(location.latitudeDegrees, location.longitudeDegrees,
                                    location.horizontalAccuracyMeters)
                   ? ndk::ScopedAStatus::ok()
                   : directError();
}

ndk::ScopedAStatus DirectGnss::injectBestLocation(const A::GnssLocation& location) {
    if (!validLocation(location) || location.elapsedRealtime.timestampNs < 0 ||
        !std::isfinite(location.elapsedRealtime.timeUncertaintyNs) ||
        location.elapsedRealtime.timeUncertaintyNs < 0.0 ||
        location.elapsedRealtime.timeUncertaintyNs >= 0x1p64) {
        return directError(ERROR_INVALID_ARGUMENT);
    }
    std::unique_lock lock(mutex_, std::try_to_lock);
    if (!lock || !slot_) {
        return directError();
    }
    return backend_->injectLocation(location.latitudeDegrees, location.longitudeDegrees,
                                    location.horizontalAccuracyMeters)
                   ? ndk::ScopedAStatus::ok()
                   : directError();
}

ndk::ScopedAStatus DirectGnss::deleteAidingData(GnssAidingData flags) {
    std::unique_lock lock(mutex_, std::try_to_lock);
    if (!lock || !slot_) {
        return directError();
    }
    return backend_->deleteAidingData(static_cast<uint16_t>(flags)) ? ndk::ScopedAStatus::ok()
                                                                    : directError();
}

ndk::ScopedAStatus DirectGnss::setPositionMode(const PositionModeOptions& options) {
    if (options.minIntervalMs < 0 || options.preferredAccuracyMeters < 0 ||
        options.preferredTimeMs < 0 || static_cast<int32_t>(options.mode) < 0 ||
        static_cast<int32_t>(options.mode) > 2 || static_cast<int32_t>(options.recurrence) < 0 ||
        static_cast<int32_t>(options.recurrence) > 1) {
        return directError(ERROR_INVALID_ARGUMENT);
    }
    std::unique_lock lock(mutex_, std::try_to_lock);
    if (!lock || !slot_) {
        return directError();
    }
    return backend_->setPositionMode(static_cast<int32_t>(options.mode),
                                     static_cast<int32_t>(options.recurrence),
                                     options.minIntervalMs, options.preferredAccuracyMeters,
                                     options.preferredTimeMs, options.lowPowerMode)
                   ? ndk::ScopedAStatus::ok()
                   : directError();
}

ndk::ScopedAStatus DirectGnss::getExtensionGnssConfiguration(
        std::shared_ptr<A::IGnssConfiguration>* result) {
    *result = configuration_;
    return ndk::ScopedAStatus::ok();
}

ndk::ScopedAStatus DirectGnss::getExtensionGnssBatching(std::shared_ptr<A::IGnssBatching>* result) {
    result->reset();
    return ndk::ScopedAStatus::fromExceptionCode(EX_UNSUPPORTED_OPERATION);
}

ndk::ScopedAStatus DirectGnss::getExtensionGnssGeofence(std::shared_ptr<A::IGnssGeofence>* result) {
    result->reset();
    return ndk::ScopedAStatus::fromExceptionCode(EX_UNSUPPORTED_OPERATION);
}

ndk::ScopedAStatus DirectGnss::getExtensionGnssDebug(std::shared_ptr<A::IGnssDebug>* result) {
    *result = debug_;
    return ndk::ScopedAStatus::ok();
}

ndk::ScopedAStatus DirectGnss::getExtensionMeasurementCorrections(
        std::shared_ptr<MC::IMeasurementCorrectionsInterface>* result) {
    *result = corrections_;
    return ndk::ScopedAStatus::ok();
}

ndk::ScopedAStatus DirectGnss::getExtensionPsds(std::shared_ptr<A::IGnssPsds>* result) {
    result->reset();
    return ndk::ScopedAStatus::fromExceptionCode(EX_UNSUPPORTED_OPERATION);
}

ndk::ScopedAStatus DirectGnss::getExtensionGnssNavigationMessage(
        std::shared_ptr<A::IGnssNavigationMessageInterface>* result) {
    *result = navigation_;
    return ndk::ScopedAStatus::ok();
}

ndk::ScopedAStatus DirectGnss::getExtensionGnssPowerIndication(
        std::shared_ptr<A::IGnssPowerIndication>* result) {
    *result = powerIndication_;
    return ndk::ScopedAStatus::ok();
}

ndk::ScopedAStatus DirectGnss::getExtensionAGnss(std::shared_ptr<A::IAGnss>* result) {
    *result = agnss_;
    return ndk::ScopedAStatus::ok();
}

ndk::ScopedAStatus DirectGnss::getExtensionAGnssRil(std::shared_ptr<A::IAGnssRil>* result) {
    *result = agnssRil_;
    return ndk::ScopedAStatus::ok();
}

ndk::ScopedAStatus DirectGnss::getExtensionGnssMeasurement(
        std::shared_ptr<A::IGnssMeasurementInterface>* result) {
    *result = measurement_;
    return ndk::ScopedAStatus::ok();
}

ndk::ScopedAStatus DirectGnss::getExtensionGnssVisibilityControl(
        std::shared_ptr<VC::IGnssVisibilityControl>* result) {
    *result = visibility_;
    return ndk::ScopedAStatus::ok();
}

ndk::ScopedAStatus DirectGnss::getExtensionGnssAntennaInfo(
        std::shared_ptr<A::IGnssAntennaInfo>* result) {
    result->reset();
    return ndk::ScopedAStatus::fromExceptionCode(EX_UNSUPPORTED_OPERATION);
}

}
