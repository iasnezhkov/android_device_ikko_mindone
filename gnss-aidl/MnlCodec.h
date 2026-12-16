/*
 * SPDX-FileCopyrightText: 2026 The LineageOS Project
 * SPDX-License-Identifier: Apache-2.0
 */

#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

namespace mindone::gnss::mnl {

constexpr int32_t kMnlProtocolVersion = 1;
constexpr float kMnlGpsStartVersion = 1.4f;
constexpr size_t kMaxTxDatagramSize = 32768;
constexpr size_t kMaxRxDatagramSize = 65536;

constexpr size_t kMaxSvs = 195;
constexpr size_t kMaxMeasurements = 100;
constexpr size_t kMaxCorrelationMagnitudes = 56;
constexpr size_t kMaxPowerOtherModes = 10;
constexpr size_t kMaxBlacklistConstellations = 8;
constexpr size_t kMaxNfwAppsStringLen = 639;
constexpr size_t kMaxNavDataLen = 40;
constexpr size_t kMaxNiMsgLen = 1024;
constexpr size_t kCodeTypeMaxLen = 7;

constexpr size_t kWireLocationSize = 88;
constexpr size_t kWireStatusSize = 4;
constexpr size_t kWireCapabilitiesSize = 4;
constexpr size_t kWireSvStatusSize = 6248;
constexpr size_t kWireLegacyMeasurementsSize = 7752;
constexpr size_t kWireLegacyNavMsgSize = 56;
constexpr size_t kWireMeasurementsSize = 19312;
constexpr size_t kWireNavMsgSize = 72;
constexpr size_t kWireSockaddrStorageSize = 128;
constexpr size_t kWireNfwNotificationSize = 773;
constexpr size_t kWireAgpsLocationSize = 80;
constexpr size_t kWirePowerStatsSize = 152;
constexpr size_t kWirePvtCorrelationSize = 37616;
constexpr size_t kWireMeasurementCorrectionsSize = 10992;

enum class Hal2MnlOpcode : int32_t {
    HalReboot = 0x000,
    GpsInit = 0x065,
    GpsStart = 0x066,
    GpsStop = 0x067,
    GpsCleanup = 0x068,
    GpsInjectTime = 0x069,
    GpsInjectLocation = 0x06a,
    GpsDeleteAidingData = 0x06b,
    GpsSetPositionMode = 0x06c,
    DataConnOpen = 0x0c9,
    DataConnOpenWithApnIpType = 0x0ca,
    DataConnClosed = 0x0cb,
    DataConnFailed = 0x0cc,
    SetServer = 0x12d,
    SetRefLocation = 0x12e,
    SetId = 0x12f,
    NiMessage = 0x191,
    NiRespond = 0x192,
    UpdateNetworkState = 0x1f5,
    UpdateNetworkAvailability = 0x1f6,
    SetGpsMeasurement = 0x259,
    SetGpsNavigation = 0x25a,
    SetVzwDebug = 0x25b,
    UpdateGnssConfig = 0x25c,
    SetBlacklist = 0x25d,
    SetCorrection = 0x25e,
    SetNfwAccess = 0x25f,
    RequestPowerStats = 0x2bd,
    RequestPowerCapability = 0x2be,
    RequestAidlCapability = 0x2bf,
};

enum class Mnl2HalOpcode : int32_t {
    MnldReboot = 0x001,
    Location = 0x065,
    GpsStatus = 0x066,
    GpsSv = 0x067,
    Nmea = 0x068,
    GpsCapabilities = 0x069,
    GpsMeasurements = 0x06a,
    GpsNavigation = 0x06b,
    GnssMeasurements = 0x06c,
    GnssNavigation = 0x06d,
    RequestWakelock = 0x0c9,
    ReleaseWakelock = 0x0ca,
    RequestUtcTime = 0x12d,
    RequestDataConn = 0x12e,
    ReleaseDataConn = 0x12f,
    RequestNiNotify = 0x130,
    RequestSetId = 0x131,
    RequestRefLoc = 0x132,
    OutputVzwDebug = 0x133,
    UpdateGnssName = 0x134,
    RequestNlp = 0x135,
    NfwAccessNotify = 0x136,
    AgpsLocation = 0x13a,
    UpdateGnssPowerStats = 0x191,
    UpdateGnssPowerCapability = 0x192,
    UpdateGnssAidlCapability = 0x193,
    UpdateGnssPvtCorrelation = 0x194,
};

struct MnlLocation {
    uint32_t flags = 0;
    double latitudeDegrees = 0.0;
    double longitudeDegrees = 0.0;
    double altitudeMeters = 0.0;
    float speedMetersPerSec = 0.0f;
    float bearingDegrees = 0.0f;
    float horizontalAccuracyMeters = 0.0f;
    float verticalAccuracyMeters = 0.0f;
    float speedAccuracyMetersPerSecond = 0.0f;
    float bearingAccuracyDegrees = 0.0f;
    int64_t timestampMs = 0;
    uint16_t elapsedRealtimeFlags = 0;
    uint64_t elapsedRealtimeTimestampNs = 0;
    uint64_t elapsedRealtimeTimeUncertaintyNs = 0;
};

struct MnlSvInfo {
    int16_t svid = 0;
    uint8_t constellation = 0;
    float cN0Dbhz = 0.0f;
    float elevationDegrees = 0.0f;
    float azimuthDegrees = 0.0f;
    uint8_t flags = 0;
    float carrierFrequencyHz = 0.0f;
    double basebandCN0DbHz = 0.0;
};

struct MnlSvStatus {
    std::vector<MnlSvInfo> svs;
};

struct MnlNmea {
    int64_t timestampMs = 0;
    std::string sentence;
    int32_t declaredLength = 0;
};

struct MnlMeasurement {
    uint32_t flags = 0;
    int16_t svid = 0;
    uint8_t constellation = 0;
    double timeOffsetNs = 0.0;
    uint32_t state = 0;
    int64_t receivedSvTimeInNs = 0;
    int64_t receivedSvTimeUncertaintyInNs = 0;
    double cN0DbHz = 0.0;
    double pseudorangeRateMps = 0.0;
    double pseudorangeRateUncertaintyMps = 0.0;
    uint16_t accumulatedDeltaRangeState = 0;
    double accumulatedDeltaRangeM = 0.0;
    double accumulatedDeltaRangeUncertaintyM = 0.0;
    float carrierFrequencyHz = 0.0f;
    int64_t carrierCycles = 0;
    double carrierPhase = 0.0;
    double carrierPhaseUncertainty = 0.0;
    uint8_t multipathIndicator = 0;
    double snrDb = 0.0;
    double basebandCN0DbHz = 0.0;
    double fullInterSignalBiasNs = 0.0;
    double fullInterSignalBiasUncertaintyNs = 0.0;
    double satelliteInterSignalBiasNs = 0.0;
    double satelliteInterSignalBiasUncertaintyNs = 0.0;
    double agcLevelDb = 0.0;
    std::string codeType;
};

struct MnlClock {
    uint16_t flags = 0;
    int16_t leapSecond = 0;
    int64_t timeNs = 0;
    double timeUncertaintyNs = 0.0;
    int64_t fullBiasNs = 0;
    double biasNs = 0.0;
    double biasUncertaintyNs = 0.0;
    double driftNsps = 0.0;
    double driftUncertaintyNsps = 0.0;
    uint32_t hwClockDiscontinuityCount = 0;
    uint8_t refConstellation = 0;
    double refCarrierFrequencyHz = 0.0;
    std::string refCodeType;
};

struct MnlGnssData {
    std::vector<MnlMeasurement> measurements;
    MnlClock clock;
    uint64_t syncTimestamp = 0;
};

struct MnlPvtEntry {
    uint32_t satPvtFlags = 0;
    double posXMeters = 0.0;
    double posYMeters = 0.0;
    double posZMeters = 0.0;
    double posUreMeters = 0.0;
    double velXMps = 0.0;
    double velYMps = 0.0;
    double velZMps = 0.0;
    double velUreRateMps = 0.0;
    double satHardwareCodeBiasMeters = 0.0;
    double satTimeCorrectionMeters = 0.0;
    double satClkDriftMps = 0.0;
    double ionoDelayMeters = 0.0;
    double tropoDelayMeters = 0.0;
    double frequencyOffsetMps = 0.0;
    double samplingWidthM = 0.0;
    double samplingStartM = 0.0;
    std::vector<int32_t> magnitudes;
    uint32_t extraFlags = 0;
};

struct MnlPvtCorrelation {
    std::vector<MnlPvtEntry> entries;
    uint64_t syncTimestamp = 0;
};

struct MnlNavigationMessage {
    int16_t svid = 0;
    int16_t type = 0;
    int16_t status = 0;
    int16_t messageId = 0;
    int16_t submessageId = 0;
    std::vector<uint8_t> data;
};

struct MnlDataConnRequest {
    std::array<uint8_t, kWireSockaddrStorageSize> addr{};
    int32_t agpsType = 0;
};

struct MnlNiNotification {
    int32_t sessionId = 0;
    int32_t niType = 0;
    int32_t notifyType = 0;
    std::string requestorId;
    std::string clientName;
    int32_t requestorIdEncoding = 0;
    int32_t clientNameEncoding = 0;
};

struct MnlNlpRequest {
    bool independentFromGnss = false;
    bool isUserEmergency = false;
};

struct MnlNfwNotification {
    std::string proxyAppPackageName;
    uint8_t protocolStack = 0;
    std::string otherProtocolStackName;
    uint8_t requestor = 0;
    std::string requestorId;
    uint8_t responseType = 0;
    bool inEmergencyMode = false;
    bool isCachedLocation = false;
};

struct MnlPowerStats {
    uint16_t elapsedRealtimeFlags = 0;
    int64_t elapsedRealtimeTimestampNs = 0;
    int64_t elapsedRealtimeTimeUncertaintyNs = 0;
    double totalEnergyMilliJoule = 0.0;
    double singlebandTrackingModeEnergyMilliJoule = 0.0;
    double multibandTrackingModeEnergyMilliJoule = 0.0;
    double singlebandAcquisitionModeEnergyMilliJoule = 0.0;
    double multibandAcquisitionModeEnergyMilliJoule = 0.0;
    std::vector<double> otherModesEnergyMilliJoule;
};

struct MnlSingleSatCorrection {
    uint16_t flags = 0;
    uint8_t constellation = 0;
    uint16_t svid = 0;
    float carrierFrequencyHz = 0.0f;
    float probSatIsLos = 0.0f;
    float excessPathLengthMeters = 0.0f;
    float excessPathLengthUncertaintyMeters = 0.0f;
    double planeLatitudeDegrees = 0.0;
    double planeLongitudeDegrees = 0.0;
    double planeAltitudeMeters = 0.0;
    double planeAzimuthDegrees = 0.0;
};

struct MnlMeasurementCorrections {
    double latitudeDegrees = 0.0;
    double longitudeDegrees = 0.0;
    double altitudeMeters = 0.0;
    double horizontalPositionUncertaintyMeters = 0.0;
    double verticalPositionUncertaintyMeters = 0.0;
    uint64_t toaGpsNanosecondsOfWeek = 0;
    std::vector<MnlSingleSatCorrection> satCorrections;
    bool hasEnvironmentBearing = false;
    float environmentBearingDegrees = 0.0f;
    float environmentBearingUncertaintyDegrees = 0.0f;
};

struct MnlEmptyPayload {};

struct MnlRawBinaryPayload {
    std::vector<uint8_t> bytes;
};

struct MnlGnssName {
    int32_t declaredLength = 0;
    std::string name;
};

struct Mnl2HalMessage {
    Mnl2HalOpcode opcode = Mnl2HalOpcode::MnldReboot;
    std::variant<MnlEmptyPayload, MnlLocation, uint32_t, MnlSvStatus, MnlNmea, MnlGnssData,
                 MnlNavigationMessage, MnlDataConnRequest, int32_t, MnlNiNotification, std::string,
                 MnlGnssName, MnlNlpRequest, MnlNfwNotification, MnlPowerStats, MnlPvtCorrelation,
                 MnlRawBinaryPayload>
            payload;
};

class MnlWriter {
  public:
    explicit MnlWriter(std::span<uint8_t> buffer);
    bool putByte(uint8_t value);
    bool putShort(int16_t value);
    bool putInt(int32_t value);
    bool putLong(int64_t value);
    bool putFloat(float value);
    bool putDouble(double value);
    bool putString(std::optional<std::string_view> value);
    bool putBinary(std::span<const uint8_t> data);
    bool putRawBytes(std::span<const uint8_t> data);
    bool putHeader(Hal2MnlOpcode opcode);
    bool putHeader(Mnl2HalOpcode opcode);
    size_t size() const { return offset_; }
    size_t remaining() const { return buffer_.size() - offset_; }
    std::span<const uint8_t> written() const { return buffer_.subspan(0, offset_); }

  private:
    std::span<uint8_t> buffer_;
    size_t offset_ = 0;
};

class MnlReader {
  public:
    explicit MnlReader(std::span<const uint8_t> buffer);
    std::optional<uint8_t> getByte();
    std::optional<int16_t> getShort();
    std::optional<int32_t> getInt();
    std::optional<int64_t> getLong();
    std::optional<float> getFloat();
    std::optional<double> getDouble();
    std::optional<std::optional<std::string>> getString();
    std::optional<std::span<const uint8_t>> getBinary(size_t maxLen);
    std::optional<std::span<const uint8_t>> getBinaryExact(size_t exactLen);
    size_t offset() const { return offset_; }
    size_t remaining() const { return buffer_.size() - offset_; }

  private:
    std::span<const uint8_t> buffer_;
    size_t offset_ = 0;
};

std::array<uint64_t, kMaxBlacklistConstellations> buildBlacklistMasks(
        std::span<const std::pair<uint8_t, int16_t>> sources);
std::string joinNfwProxyApps(std::span<const std::string> proxyApps);

std::vector<uint8_t> serializeMnlLocation(const MnlLocation& location);
std::optional<MnlLocation> deserializeMnlLocation(std::span<const uint8_t> bytes);

std::vector<uint8_t> serializeMnlSvStatus(const MnlSvStatus& status);
std::optional<MnlSvStatus> deserializeMnlSvStatus(std::span<const uint8_t> bytes);

std::vector<uint8_t> serializeMnlGnssData(const MnlGnssData& data);
std::optional<MnlGnssData> deserializeMnlGnssData(std::span<const uint8_t> bytes);

std::vector<uint8_t> serializeMnlPvtCorrelation(const MnlPvtCorrelation& pvt);
std::optional<MnlPvtCorrelation> deserializeMnlPvtCorrelation(std::span<const uint8_t> bytes);

std::vector<uint8_t> serializeMnlNavMsg(const MnlNavigationMessage& msg);
std::optional<MnlNavigationMessage> deserializeMnlNavMsg(std::span<const uint8_t> bytes);

std::vector<uint8_t> serializeMnlLegacyNavMsg(const MnlNavigationMessage& msg);
std::optional<MnlNavigationMessage> deserializeMnlLegacyNavMsg(std::span<const uint8_t> bytes);

std::vector<uint8_t> serializeMnlNfwNotification(const MnlNfwNotification& nfw);
std::optional<MnlNfwNotification> deserializeMnlNfwNotification(std::span<const uint8_t> bytes);

std::vector<uint8_t> serializeMnlPowerStats(const MnlPowerStats& stats);
std::optional<MnlPowerStats> deserializeMnlPowerStats(std::span<const uint8_t> bytes);

std::optional<std::vector<uint8_t>> serializeMnlMeasurementCorrections(
        const MnlMeasurementCorrections& corrections);
std::optional<MnlMeasurementCorrections> deserializeMnlMeasurementCorrections(
        std::span<const uint8_t> bytes);

std::optional<std::vector<uint8_t>> encodeHalReboot();
std::optional<std::vector<uint8_t>> encodeGpsInit();
std::optional<std::vector<uint8_t>> encodeGpsStart(float version = kMnlGpsStartVersion);
std::optional<std::vector<uint8_t>> encodeGpsStop();
std::optional<std::vector<uint8_t>> encodeGpsCleanup();
std::optional<std::vector<uint8_t>> encodeInjectTime(int64_t timeMs, int64_t timeReferenceMs,
                                                     int32_t uncertaintyMs);
std::optional<std::vector<uint8_t>> encodeInjectLocation(double latitudeDegrees,
                                                         double longitudeDegrees,
                                                         float accuracyMeters);
std::optional<std::vector<uint8_t>> encodeDeleteAidingData(uint16_t flags);
std::optional<std::vector<uint8_t>> encodeSetPositionMode(int32_t mode, int32_t recurrence,
                                                          int32_t minIntervalMs,
                                                          int32_t preferredAccuracyMeters,
                                                          int32_t preferredTimeMs,
                                                          bool lowPowerMode);
std::optional<std::vector<uint8_t>> encodeDataConnOpen(std::string_view apn);
std::optional<std::vector<uint8_t>> encodeDataConnOpenWithApnIpType(int64_t networkHandle,
                                                                    std::string_view apn,
                                                                    int32_t apnIpType);
std::optional<std::vector<uint8_t>> encodeDataConnClosed();
std::optional<std::vector<uint8_t>> encodeDataConnFailed();
std::optional<std::vector<uint8_t>> encodeSetServer(int32_t type, std::string_view hostname,
                                                    int32_t port);
std::optional<std::vector<uint8_t>> encodeSetRefLocation(int32_t type, int32_t mcc, int32_t mnc,
                                                         int32_t lac, int32_t cid);
std::optional<std::vector<uint8_t>> encodeSetId(int32_t type, std::string_view id);
std::optional<std::vector<uint8_t>> encodeNiMessage(std::span<const uint8_t> message);
std::optional<std::vector<uint8_t>> encodeNiRespond(int32_t notifId, int32_t userResponse);
std::optional<std::vector<uint8_t>> encodeUpdateNetworkState(int64_t networkHandle,
                                                             bool isConnected,
                                                             uint16_t capabilities,
                                                             std::string_view apn);
std::optional<std::vector<uint8_t>> encodeUpdateNetworkAvailability(int32_t available,
                                                                    std::string_view apn);
std::optional<std::vector<uint8_t>> encodeSetGpsMeasurement(bool enabled, bool enableFullTracking,
                                                            bool enableCorrVecOutputs);
std::optional<std::vector<uint8_t>> encodeSetGpsNavigation(bool enabled);
std::optional<std::vector<uint8_t>> encodeSetVzwDebug(bool enabled);
std::optional<std::vector<uint8_t>> encodeUpdateGnssConfig(std::string_view config);
std::optional<std::vector<uint8_t>> encodeSetBlacklist(
        std::span<const uint64_t, kMaxBlacklistConstellations> masks);
std::optional<std::vector<uint8_t>> encodeSetCorrection(
        const MnlMeasurementCorrections& corrections);
std::optional<std::vector<uint8_t>> encodeSetNfwAccess(std::string_view proxyApps);
std::optional<std::vector<uint8_t>> encodeRequestPowerStats();
std::optional<std::vector<uint8_t>> encodeRequestPowerCapability();
std::optional<std::vector<uint8_t>> encodeRequestAidlCapability();

std::optional<Mnl2HalMessage> decodeMnl2HalPacket(std::span<const uint8_t> datagram);
std::optional<std::vector<uint8_t>> encodeMnl2HalPacket(const Mnl2HalMessage& message);

}
