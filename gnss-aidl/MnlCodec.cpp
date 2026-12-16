/*
 * SPDX-FileCopyrightText: 2026 The LineageOS Project
 * SPDX-License-Identifier: Apache-2.0
 */

#include "MnlCodec.h"

#include <algorithm>
#include <cstring>
#include <limits>

namespace mindone::gnss::mnl {

namespace {

template <typename T>
void writeLe(std::span<uint8_t> dst, size_t off, T value) {
    uint8_t raw[sizeof(T)];
    if constexpr (std::is_floating_point_v<T>) {
        if constexpr (sizeof(T) == 4) {
            uint32_t bits = 0;
            std::memcpy(&bits, &value, 4);
            for (size_t i = 0; i < 4; ++i) {
                raw[i] = static_cast<uint8_t>((bits >> (i * 8)) & 0xffu);
            }
        } else {
            uint64_t bits = 0;
            std::memcpy(&bits, &value, 8);
            for (size_t i = 0; i < 8; ++i) {
                raw[i] = static_cast<uint8_t>((bits >> (i * 8)) & 0xffu);
            }
        }
    } else {
        using U = std::make_unsigned_t<T>;
        U bits = static_cast<U>(value);
        for (size_t i = 0; i < sizeof(T); ++i) {
            raw[i] = static_cast<uint8_t>((bits >> (i * 8)) & 0xffu);
        }
    }
    std::memcpy(dst.data() + off, raw, sizeof(T));
}

template <typename T>
T readLe(std::span<const uint8_t> src, size_t off) {
    if constexpr (std::is_floating_point_v<T>) {
        if constexpr (sizeof(T) == 4) {
            uint32_t bits = 0;
            for (size_t i = 0; i < 4; ++i) {
                bits |= static_cast<uint32_t>(src[off + i]) << (i * 8);
            }
            T value{};
            std::memcpy(&value, &bits, 4);
            return value;
        } else {
            uint64_t bits = 0;
            for (size_t i = 0; i < 8; ++i) {
                bits |= static_cast<uint64_t>(src[off + i]) << (i * 8);
            }
            T value{};
            std::memcpy(&value, &bits, 8);
            return value;
        }
    } else {
        using U = std::make_unsigned_t<T>;
        U bits = 0;
        for (size_t i = 0; i < sizeof(T); ++i) {
            bits |= static_cast<U>(src[off + i]) << (i * 8);
        }
        return static_cast<T>(bits);
    }
}

std::string readFixedCString(std::span<const uint8_t> src, size_t off, size_t maxBytes) {
    size_t len = 0;
    while (len < maxBytes && src[off + len] != 0) {
        ++len;
    }
    return std::string(reinterpret_cast<const char*>(src.data() + off), len);
}

void writeFixedCString(std::span<uint8_t> dst, size_t off, size_t maxBytes,
                       std::string_view value) {
    if (maxBytes == 0) {
        return;
    }
    size_t copyLen = std::min(value.size(), maxBytes - 1);
    if (copyLen > 0) {
        std::memcpy(dst.data() + off, value.data(), copyLen);
    }
    dst[off + copyLen] = 0;
}

std::optional<std::vector<uint8_t>> encodeSimple(Hal2MnlOpcode opcode) {
    std::vector<uint8_t> buf(8);
    MnlWriter w(buf);
    if (!w.putHeader(opcode)) {
        return std::nullopt;
    }
    buf.resize(w.size());
    return buf;
}

}

MnlWriter::MnlWriter(std::span<uint8_t> buffer) : buffer_(buffer) {}

bool MnlWriter::putByte(uint8_t value) {
    if (remaining() < 1) {
        return false;
    }
    buffer_[offset_++] = value;
    return true;
}

bool MnlWriter::putShort(int16_t value) {
    if (remaining() < 2) {
        return false;
    }
    writeLe<int16_t>(buffer_, offset_, value);
    offset_ += 2;
    return true;
}

bool MnlWriter::putInt(int32_t value) {
    if (remaining() < 4) {
        return false;
    }
    writeLe<int32_t>(buffer_, offset_, value);
    offset_ += 4;
    return true;
}

bool MnlWriter::putLong(int64_t value) {
    if (remaining() < 8) {
        return false;
    }
    writeLe<int64_t>(buffer_, offset_, value);
    offset_ += 8;
    return true;
}

bool MnlWriter::putFloat(float value) {
    if (remaining() < 4) {
        return false;
    }
    writeLe<float>(buffer_, offset_, value);
    offset_ += 4;
    return true;
}

bool MnlWriter::putDouble(double value) {
    if (remaining() < 8) {
        return false;
    }
    writeLe<double>(buffer_, offset_, value);
    offset_ += 8;
    return true;
}

bool MnlWriter::putString(std::optional<std::string_view> value) {
    if (!value.has_value()) {
        return putByte(0);
    }
    if (value->size() >= static_cast<size_t>(std::numeric_limits<int32_t>::max())) {
        return false;
    }
    size_t wireLen = value->size() + 1;
    if (remaining() < 1 + 4 + wireLen) {
        return false;
    }
    buffer_[offset_++] = 1;
    writeLe<int32_t>(buffer_, offset_, static_cast<int32_t>(wireLen));
    offset_ += 4;
    if (!value->empty()) {
        std::memcpy(buffer_.data() + offset_, value->data(), value->size());
        offset_ += value->size();
    }
    buffer_[offset_++] = 0;
    return true;
}

bool MnlWriter::putBinary(std::span<const uint8_t> data) {
    if (data.size() > static_cast<size_t>(std::numeric_limits<int32_t>::max())) {
        return false;
    }
    if (remaining() < 4 + data.size()) {
        return false;
    }
    writeLe<int32_t>(buffer_, offset_, static_cast<int32_t>(data.size()));
    offset_ += 4;
    if (!data.empty()) {
        std::memcpy(buffer_.data() + offset_, data.data(), data.size());
        offset_ += data.size();
    }
    return true;
}

bool MnlWriter::putRawBytes(std::span<const uint8_t> data) {
    if (remaining() < data.size()) {
        return false;
    }
    if (!data.empty()) {
        std::memcpy(buffer_.data() + offset_, data.data(), data.size());
        offset_ += data.size();
    }
    return true;
}

bool MnlWriter::putHeader(Hal2MnlOpcode opcode) {
    return putInt(kMnlProtocolVersion) && putInt(static_cast<int32_t>(opcode));
}

bool MnlWriter::putHeader(Mnl2HalOpcode opcode) {
    return putInt(kMnlProtocolVersion) && putInt(static_cast<int32_t>(opcode));
}

MnlReader::MnlReader(std::span<const uint8_t> buffer) : buffer_(buffer) {}

std::optional<uint8_t> MnlReader::getByte() {
    if (remaining() < 1) {
        return std::nullopt;
    }
    return buffer_[offset_++];
}

std::optional<int16_t> MnlReader::getShort() {
    if (remaining() < 2) {
        return std::nullopt;
    }
    int16_t v = readLe<int16_t>(buffer_, offset_);
    offset_ += 2;
    return v;
}

std::optional<int32_t> MnlReader::getInt() {
    if (remaining() < 4) {
        return std::nullopt;
    }
    int32_t v = readLe<int32_t>(buffer_, offset_);
    offset_ += 4;
    return v;
}

std::optional<int64_t> MnlReader::getLong() {
    if (remaining() < 8) {
        return std::nullopt;
    }
    int64_t v = readLe<int64_t>(buffer_, offset_);
    offset_ += 8;
    return v;
}

std::optional<float> MnlReader::getFloat() {
    if (remaining() < 4) {
        return std::nullopt;
    }
    float v = readLe<float>(buffer_, offset_);
    offset_ += 4;
    return v;
}

std::optional<double> MnlReader::getDouble() {
    if (remaining() < 8) {
        return std::nullopt;
    }
    double v = readLe<double>(buffer_, offset_);
    offset_ += 8;
    return v;
}

std::optional<std::optional<std::string>> MnlReader::getString() {
    auto present = getByte();
    if (!present.has_value()) {
        return std::nullopt;
    }
    if (*present == 0) {
        return std::optional<std::string>(std::nullopt);
    }
    if (*present != 1) {
        return std::nullopt;
    }
    auto rawLen = getInt();
    if (!rawLen.has_value() || *rawLen <= 0) {
        return std::nullopt;
    }
    size_t len = static_cast<size_t>(*rawLen);
    if (remaining() < len) {
        return std::nullopt;
    }
    if (buffer_[offset_ + len - 1] != 0) {
        return std::nullopt;
    }
    size_t actualLen = 0;
    while (actualLen < len - 1 && buffer_[offset_ + actualLen] != 0) {
        ++actualLen;
    }
    std::string out(reinterpret_cast<const char*>(buffer_.data() + offset_), actualLen);
    offset_ += len;
    return std::optional<std::string>(std::move(out));
}

std::optional<std::span<const uint8_t>> MnlReader::getBinary(size_t maxLen) {
    auto rawLen = getInt();
    if (!rawLen.has_value() || *rawLen < 0) {
        return std::nullopt;
    }
    size_t len = static_cast<size_t>(*rawLen);
    if (len > maxLen || remaining() < len) {
        return std::nullopt;
    }
    auto slice = buffer_.subspan(offset_, len);
    offset_ += len;
    return slice;
}

std::optional<std::span<const uint8_t>> MnlReader::getBinaryExact(size_t exactLen) {
    auto slice = getBinary(exactLen);
    if (!slice.has_value() || slice->size() != exactLen) {
        return std::nullopt;
    }
    return slice;
}

std::array<uint64_t, kMaxBlacklistConstellations> buildBlacklistMasks(
        std::span<const std::pair<uint8_t, int16_t>> sources) {
    std::array<uint64_t, kMaxBlacklistConstellations> masks{};
    for (const auto& [constellation, svid] : sources) {
        if (constellation >= kMaxBlacklistConstellations || svid < 0) {
            continue;
        }
        if (svid == 0) {
            masks[constellation] = std::numeric_limits<uint64_t>::max();
            continue;
        }
        int32_t bitIndex = constellation == 4 ? static_cast<int32_t>(svid) - 193
                                              : static_cast<int32_t>(svid) - 1;
        if (bitIndex >= 0 && bitIndex < 64) {
            masks[constellation] |= (uint64_t{1} << bitIndex);
        }
    }
    return masks;
}

std::string joinNfwProxyApps(std::span<const std::string> proxyApps) {
    std::string joined;
    for (const auto& app : proxyApps) {
        if (app.empty()) {
            continue;
        }
        size_t need = joined.empty() ? app.size() : 1 + app.size();
        if (joined.size() + need > kMaxNfwAppsStringLen) {
            if (joined.size() < kMaxNfwAppsStringLen) {
                if (!joined.empty() && joined.size() + 1 <= kMaxNfwAppsStringLen) {
                    joined.push_back(' ');
                }
                size_t avail = kMaxNfwAppsStringLen - joined.size();
                joined.append(app.data(), std::min(avail, app.size()));
            }
            break;
        }
        if (!joined.empty()) {
            joined.push_back(' ');
        }
        joined.append(app);
    }
    return joined;
}

std::vector<uint8_t> serializeMnlLocation(const MnlLocation& location) {
    std::vector<uint8_t> out(kWireLocationSize, 0);
    std::span<uint8_t> dst(out);
    writeLe<uint32_t>(dst, 0x00, location.flags);
    writeLe<double>(dst, 0x08, location.latitudeDegrees);
    writeLe<double>(dst, 0x10, location.longitudeDegrees);
    writeLe<double>(dst, 0x18, location.altitudeMeters);
    writeLe<float>(dst, 0x20, location.speedMetersPerSec);
    writeLe<float>(dst, 0x24, location.bearingDegrees);
    writeLe<float>(dst, 0x28, location.horizontalAccuracyMeters);
    writeLe<float>(dst, 0x2c, location.verticalAccuracyMeters);
    writeLe<float>(dst, 0x30, location.speedAccuracyMetersPerSecond);
    writeLe<float>(dst, 0x34, location.bearingAccuracyDegrees);
    writeLe<int64_t>(dst, 0x38, location.timestampMs);
    writeLe<uint16_t>(dst, 0x40, location.elapsedRealtimeFlags);
    writeLe<uint64_t>(dst, 0x48, location.elapsedRealtimeTimestampNs);
    writeLe<uint64_t>(dst, 0x50, location.elapsedRealtimeTimeUncertaintyNs);
    return out;
}

std::optional<MnlLocation> deserializeMnlLocation(std::span<const uint8_t> bytes) {
    if (bytes.size() != kWireLocationSize) {
        return std::nullopt;
    }
    MnlLocation loc;
    loc.flags = readLe<uint32_t>(bytes, 0x00);
    loc.latitudeDegrees = readLe<double>(bytes, 0x08);
    loc.longitudeDegrees = readLe<double>(bytes, 0x10);
    loc.altitudeMeters = readLe<double>(bytes, 0x18);
    loc.speedMetersPerSec = readLe<float>(bytes, 0x20);
    loc.bearingDegrees = readLe<float>(bytes, 0x24);
    loc.horizontalAccuracyMeters = readLe<float>(bytes, 0x28);
    loc.verticalAccuracyMeters = readLe<float>(bytes, 0x2c);
    loc.speedAccuracyMetersPerSecond = readLe<float>(bytes, 0x30);
    loc.bearingAccuracyDegrees = readLe<float>(bytes, 0x34);
    loc.timestampMs = readLe<int64_t>(bytes, 0x38);
    loc.elapsedRealtimeFlags = readLe<uint16_t>(bytes, 0x40);
    loc.elapsedRealtimeTimestampNs = readLe<uint64_t>(bytes, 0x48);
    loc.elapsedRealtimeTimeUncertaintyNs = readLe<uint64_t>(bytes, 0x50);
    return loc;
}

std::vector<uint8_t> serializeMnlSvStatus(const MnlSvStatus& status) {
    std::vector<uint8_t> out(kWireSvStatusSize, 0);
    std::span<uint8_t> dst(out);
    size_t count = std::min(status.svs.size(), kMaxSvs);
    writeLe<int32_t>(dst, 0x00, static_cast<int32_t>(count));
    for (size_t i = 0; i < count; ++i) {
        const auto& sv = status.svs[i];
        size_t base = 0x08 + i * 0x20;
        writeLe<int16_t>(dst, base + 0x00, sv.svid);
        dst[base + 0x02] = sv.constellation;
        writeLe<float>(dst, base + 0x04, sv.cN0Dbhz);
        writeLe<float>(dst, base + 0x08, sv.elevationDegrees);
        writeLe<float>(dst, base + 0x0c, sv.azimuthDegrees);
        dst[base + 0x10] = sv.flags;
        writeLe<float>(dst, base + 0x14, sv.carrierFrequencyHz);
        writeLe<double>(dst, base + 0x18, sv.basebandCN0DbHz);
    }
    return out;
}

std::optional<MnlSvStatus> deserializeMnlSvStatus(std::span<const uint8_t> bytes) {
    if (bytes.size() != kWireSvStatusSize) {
        return std::nullopt;
    }
    int32_t rawCount = readLe<int32_t>(bytes, 0x00);
    if (rawCount < 0) {
        return std::nullopt;
    }
    size_t count = std::min(static_cast<size_t>(rawCount), kMaxSvs);
    MnlSvStatus out;
    out.svs.reserve(count);
    for (size_t i = 0; i < count; ++i) {
        size_t base = 0x08 + i * 0x20;
        MnlSvInfo sv;
        sv.svid = readLe<int16_t>(bytes, base + 0x00);
        sv.constellation = bytes[base + 0x02];
        sv.cN0Dbhz = readLe<float>(bytes, base + 0x04);
        sv.elevationDegrees = readLe<float>(bytes, base + 0x08);
        sv.azimuthDegrees = readLe<float>(bytes, base + 0x0c);
        sv.flags = bytes[base + 0x10];
        sv.carrierFrequencyHz = readLe<float>(bytes, base + 0x14);
        sv.basebandCN0DbHz = readLe<double>(bytes, base + 0x18);
        out.svs.push_back(sv);
    }
    return out;
}

std::vector<uint8_t> serializeMnlGnssData(const MnlGnssData& data) {
    std::vector<uint8_t> out(kWireMeasurementsSize, 0);
    std::span<uint8_t> dst(out);
    size_t count = std::min(data.measurements.size(), kMaxMeasurements);
    writeLe<uint64_t>(dst, 0x00, static_cast<uint64_t>(count));
    for (size_t i = 0; i < count; ++i) {
        const auto& m = data.measurements[i];
        size_t base = 0x08 + i * 0xc0;
        writeLe<uint32_t>(dst, base + 0x00, m.flags);
        writeLe<int16_t>(dst, base + 0x04, m.svid);
        dst[base + 0x06] = m.constellation;
        writeLe<double>(dst, base + 0x08, m.timeOffsetNs);
        writeLe<uint32_t>(dst, base + 0x10, m.state);
        writeLe<int64_t>(dst, base + 0x18, m.receivedSvTimeInNs);
        writeLe<int64_t>(dst, base + 0x20, m.receivedSvTimeUncertaintyInNs);
        writeLe<double>(dst, base + 0x28, m.cN0DbHz);
        writeLe<double>(dst, base + 0x30, m.pseudorangeRateMps);
        writeLe<double>(dst, base + 0x38, m.pseudorangeRateUncertaintyMps);
        writeLe<uint16_t>(dst, base + 0x40, m.accumulatedDeltaRangeState);
        writeLe<double>(dst, base + 0x48, m.accumulatedDeltaRangeM);
        writeLe<double>(dst, base + 0x50, m.accumulatedDeltaRangeUncertaintyM);
        writeLe<float>(dst, base + 0x58, m.carrierFrequencyHz);
        writeLe<int64_t>(dst, base + 0x60, m.carrierCycles);
        writeLe<double>(dst, base + 0x68, m.carrierPhase);
        writeLe<double>(dst, base + 0x70, m.carrierPhaseUncertainty);
        dst[base + 0x78] = m.multipathIndicator;
        writeLe<double>(dst, base + 0x80, m.snrDb);
        writeLe<double>(dst, base + 0x88, m.basebandCN0DbHz);
        writeLe<double>(dst, base + 0x90, m.fullInterSignalBiasNs);
        writeLe<double>(dst, base + 0x98, m.fullInterSignalBiasUncertaintyNs);
        writeLe<double>(dst, base + 0xa0, m.satelliteInterSignalBiasNs);
        writeLe<double>(dst, base + 0xa8, m.satelliteInterSignalBiasUncertaintyNs);
        writeLe<double>(dst, base + 0xb0, m.agcLevelDb);
        writeFixedCString(dst, base + 0xb8, 8, m.codeType);
    }
    constexpr size_t kClockOff = 0x4b08;
    writeLe<uint16_t>(dst, kClockOff + 0x00, data.clock.flags);
    writeLe<int16_t>(dst, kClockOff + 0x02, data.clock.leapSecond);
    writeLe<int64_t>(dst, kClockOff + 0x08, data.clock.timeNs);
    writeLe<double>(dst, kClockOff + 0x10, data.clock.timeUncertaintyNs);
    writeLe<int64_t>(dst, kClockOff + 0x18, data.clock.fullBiasNs);
    writeLe<double>(dst, kClockOff + 0x20, data.clock.biasNs);
    writeLe<double>(dst, kClockOff + 0x28, data.clock.biasUncertaintyNs);
    writeLe<double>(dst, kClockOff + 0x30, data.clock.driftNsps);
    writeLe<double>(dst, kClockOff + 0x38, data.clock.driftUncertaintyNsps);
    writeLe<uint32_t>(dst, kClockOff + 0x40, data.clock.hwClockDiscontinuityCount);
    dst[kClockOff + 0x48] = data.clock.refConstellation;
    writeLe<double>(dst, kClockOff + 0x50, data.clock.refCarrierFrequencyHz);
    writeFixedCString(dst, kClockOff + 0x58, 8, data.clock.refCodeType);
    writeLe<uint64_t>(dst, 0x4b68, data.syncTimestamp);
    return out;
}

std::optional<MnlGnssData> deserializeMnlGnssData(std::span<const uint8_t> bytes) {
    if (bytes.size() != kWireMeasurementsSize) {
        return std::nullopt;
    }
    uint64_t rawCount = readLe<uint64_t>(bytes, 0x00);
    size_t count = static_cast<size_t>(std::min<uint64_t>(rawCount, kMaxMeasurements));
    MnlGnssData out;
    out.measurements.reserve(count);
    for (size_t i = 0; i < count; ++i) {
        size_t base = 0x08 + i * 0xc0;
        MnlMeasurement m;
        m.flags = readLe<uint32_t>(bytes, base + 0x00);
        m.svid = readLe<int16_t>(bytes, base + 0x04);
        m.constellation = bytes[base + 0x06];
        m.timeOffsetNs = readLe<double>(bytes, base + 0x08);
        m.state = readLe<uint32_t>(bytes, base + 0x10);
        m.receivedSvTimeInNs = readLe<int64_t>(bytes, base + 0x18);
        m.receivedSvTimeUncertaintyInNs = readLe<int64_t>(bytes, base + 0x20);
        m.cN0DbHz = readLe<double>(bytes, base + 0x28);
        m.pseudorangeRateMps = readLe<double>(bytes, base + 0x30);
        m.pseudorangeRateUncertaintyMps = readLe<double>(bytes, base + 0x38);
        m.accumulatedDeltaRangeState = readLe<uint16_t>(bytes, base + 0x40);
        m.accumulatedDeltaRangeM = readLe<double>(bytes, base + 0x48);
        m.accumulatedDeltaRangeUncertaintyM = readLe<double>(bytes, base + 0x50);
        m.carrierFrequencyHz = readLe<float>(bytes, base + 0x58);
        m.carrierCycles = readLe<int64_t>(bytes, base + 0x60);
        m.carrierPhase = readLe<double>(bytes, base + 0x68);
        m.carrierPhaseUncertainty = readLe<double>(bytes, base + 0x70);
        m.multipathIndicator = bytes[base + 0x78];
        m.snrDb = readLe<double>(bytes, base + 0x80);
        m.basebandCN0DbHz = readLe<double>(bytes, base + 0x88);
        m.fullInterSignalBiasNs = readLe<double>(bytes, base + 0x90);
        m.fullInterSignalBiasUncertaintyNs = readLe<double>(bytes, base + 0x98);
        m.satelliteInterSignalBiasNs = readLe<double>(bytes, base + 0xa0);
        m.satelliteInterSignalBiasUncertaintyNs = readLe<double>(bytes, base + 0xa8);
        m.agcLevelDb = readLe<double>(bytes, base + 0xb0);
        m.codeType = readFixedCString(bytes, base + 0xb8, 8);
        out.measurements.push_back(std::move(m));
    }
    constexpr size_t kClockOff = 0x4b08;
    out.clock.flags = readLe<uint16_t>(bytes, kClockOff + 0x00);
    out.clock.leapSecond = readLe<int16_t>(bytes, kClockOff + 0x02);
    out.clock.timeNs = readLe<int64_t>(bytes, kClockOff + 0x08);
    out.clock.timeUncertaintyNs = readLe<double>(bytes, kClockOff + 0x10);
    out.clock.fullBiasNs = readLe<int64_t>(bytes, kClockOff + 0x18);
    out.clock.biasNs = readLe<double>(bytes, kClockOff + 0x20);
    out.clock.biasUncertaintyNs = readLe<double>(bytes, kClockOff + 0x28);
    out.clock.driftNsps = readLe<double>(bytes, kClockOff + 0x30);
    out.clock.driftUncertaintyNsps = readLe<double>(bytes, kClockOff + 0x38);
    out.clock.hwClockDiscontinuityCount = readLe<uint32_t>(bytes, kClockOff + 0x40);
    out.clock.refConstellation = bytes[kClockOff + 0x48];
    out.clock.refCarrierFrequencyHz = readLe<double>(bytes, kClockOff + 0x50);
    out.clock.refCodeType = readFixedCString(bytes, kClockOff + 0x58, 8);
    out.syncTimestamp = readLe<uint64_t>(bytes, 0x4b68);
    return out;
}

std::vector<uint8_t> serializeMnlPvtCorrelation(const MnlPvtCorrelation& pvt) {
    std::vector<uint8_t> out(kWirePvtCorrelationSize, 0);
    std::span<uint8_t> dst(out);
    size_t count = std::min(pvt.entries.size(), kMaxMeasurements);
    writeLe<uint64_t>(dst, 0x00, static_cast<uint64_t>(count));
    for (size_t i = 0; i < count; ++i) {
        const auto& e = pvt.entries[i];
        size_t base = 0x08 + i * 0x178;
        writeLe<uint32_t>(dst, base + 0x00, e.satPvtFlags);
        writeLe<double>(dst, base + 0x08, e.posXMeters);
        writeLe<double>(dst, base + 0x10, e.posYMeters);
        writeLe<double>(dst, base + 0x18, e.posZMeters);
        writeLe<double>(dst, base + 0x20, e.posUreMeters);
        writeLe<double>(dst, base + 0x28, e.velXMps);
        writeLe<double>(dst, base + 0x30, e.velYMps);
        writeLe<double>(dst, base + 0x38, e.velZMps);
        writeLe<double>(dst, base + 0x40, e.velUreRateMps);
        writeLe<double>(dst, base + 0x48, e.satHardwareCodeBiasMeters);
        writeLe<double>(dst, base + 0x50, e.satTimeCorrectionMeters);
        writeLe<double>(dst, base + 0x58, e.satClkDriftMps);
        writeLe<double>(dst, base + 0x60, e.ionoDelayMeters);
        writeLe<double>(dst, base + 0x68, e.tropoDelayMeters);
        writeLe<double>(dst, base + 0x70, e.frequencyOffsetMps);
        writeLe<double>(dst, base + 0x78, e.samplingWidthM);
        writeLe<double>(dst, base + 0x80, e.samplingStartM);
        size_t magCount = std::min(e.magnitudes.size(), kMaxCorrelationMagnitudes);
        for (size_t j = 0; j < magCount; ++j) {
            writeLe<int32_t>(dst, base + 0x88 + j * 4, e.magnitudes[j]);
        }
        writeLe<int32_t>(dst, base + 0x168, static_cast<int32_t>(magCount));
        writeLe<uint32_t>(dst, base + 0x170, e.extraFlags);
    }
    writeLe<uint64_t>(dst, 0x92e8, pvt.syncTimestamp);
    return out;
}

std::optional<MnlPvtCorrelation> deserializeMnlPvtCorrelation(std::span<const uint8_t> bytes) {
    if (bytes.size() != kWirePvtCorrelationSize) {
        return std::nullopt;
    }
    uint64_t rawCount = readLe<uint64_t>(bytes, 0x00);
    size_t count = static_cast<size_t>(std::min<uint64_t>(rawCount, kMaxMeasurements));
    MnlPvtCorrelation out;
    out.entries.reserve(count);
    for (size_t i = 0; i < count; ++i) {
        size_t base = 0x08 + i * 0x178;
        MnlPvtEntry e;
        e.satPvtFlags = readLe<uint32_t>(bytes, base + 0x00);
        e.posXMeters = readLe<double>(bytes, base + 0x08);
        e.posYMeters = readLe<double>(bytes, base + 0x10);
        e.posZMeters = readLe<double>(bytes, base + 0x18);
        e.posUreMeters = readLe<double>(bytes, base + 0x20);
        e.velXMps = readLe<double>(bytes, base + 0x28);
        e.velYMps = readLe<double>(bytes, base + 0x30);
        e.velZMps = readLe<double>(bytes, base + 0x38);
        e.velUreRateMps = readLe<double>(bytes, base + 0x40);
        e.satHardwareCodeBiasMeters = readLe<double>(bytes, base + 0x48);
        e.satTimeCorrectionMeters = readLe<double>(bytes, base + 0x50);
        e.satClkDriftMps = readLe<double>(bytes, base + 0x58);
        e.ionoDelayMeters = readLe<double>(bytes, base + 0x60);
        e.tropoDelayMeters = readLe<double>(bytes, base + 0x68);
        e.frequencyOffsetMps = readLe<double>(bytes, base + 0x70);
        e.samplingWidthM = readLe<double>(bytes, base + 0x78);
        e.samplingStartM = readLe<double>(bytes, base + 0x80);
        int32_t rawMagCount = readLe<int32_t>(bytes, base + 0x168);
        if (rawMagCount > 0) {
            size_t magCount =
                    std::min(static_cast<size_t>(rawMagCount), kMaxCorrelationMagnitudes);
            e.magnitudes.reserve(magCount);
            for (size_t j = 0; j < magCount; ++j) {
                e.magnitudes.push_back(readLe<int32_t>(bytes, base + 0x88 + j * 4));
            }
        }
        e.extraFlags = readLe<uint32_t>(bytes, base + 0x170);
        out.entries.push_back(std::move(e));
    }
    out.syncTimestamp = readLe<uint64_t>(bytes, 0x92e8);
    return out;
}

std::vector<uint8_t> serializeMnlNavMsg(const MnlNavigationMessage& msg) {
    std::vector<uint8_t> out(kWireNavMsgSize, 0);
    std::span<uint8_t> dst(out);
    writeLe<uint64_t>(dst, 0x00, kWireNavMsgSize);
    writeLe<int16_t>(dst, 0x08, msg.svid);
    writeLe<int16_t>(dst, 0x0a, msg.type);
    writeLe<int16_t>(dst, 0x0c, msg.status);
    writeLe<int16_t>(dst, 0x0e, msg.messageId);
    writeLe<int16_t>(dst, 0x10, msg.submessageId);
    size_t len = std::min(msg.data.size(), kMaxNavDataLen);
    writeLe<uint64_t>(dst, 0x18, static_cast<uint64_t>(len));
    if (len > 0) {
        std::memcpy(dst.data() + 0x20, msg.data.data(), len);
    }
    return out;
}

std::optional<MnlNavigationMessage> deserializeMnlNavMsg(std::span<const uint8_t> bytes) {
    if (bytes.size() != kWireNavMsgSize) {
        return std::nullopt;
    }
    MnlNavigationMessage msg;
    msg.svid = readLe<int16_t>(bytes, 0x08);
    msg.type = readLe<int16_t>(bytes, 0x0a);
    msg.status = readLe<int16_t>(bytes, 0x0c);
    msg.messageId = readLe<int16_t>(bytes, 0x0e);
    msg.submessageId = readLe<int16_t>(bytes, 0x10);
    uint64_t rawLen = readLe<uint64_t>(bytes, 0x18);
    size_t len = static_cast<size_t>(std::min<uint64_t>(rawLen, kMaxNavDataLen));
    msg.data.assign(bytes.begin() + 0x20, bytes.begin() + 0x20 + static_cast<ptrdiff_t>(len));
    return msg;
}

std::vector<uint8_t> serializeMnlLegacyNavMsg(const MnlNavigationMessage& msg) {
    std::vector<uint8_t> out(kWireLegacyNavMsgSize, 0);
    std::span<uint8_t> dst(out);
    dst[0x00] = static_cast<uint8_t>(msg.svid & 0xff);
    dst[0x01] = static_cast<uint8_t>(msg.type & 0xff);
    writeLe<int16_t>(dst, 0x02, msg.status);
    writeLe<int16_t>(dst, 0x04, msg.messageId);
    writeLe<int16_t>(dst, 0x06, msg.submessageId);
    size_t len = std::min(msg.data.size(), kMaxNavDataLen);
    writeLe<uint64_t>(dst, 0x08, static_cast<uint64_t>(len));
    if (len > 0) {
        std::memcpy(dst.data() + 0x10, msg.data.data(), len);
    }
    return out;
}

std::optional<MnlNavigationMessage> deserializeMnlLegacyNavMsg(std::span<const uint8_t> bytes) {
    if (bytes.size() != kWireLegacyNavMsgSize) {
        return std::nullopt;
    }
    MnlNavigationMessage msg;
    msg.svid = static_cast<int8_t>(bytes[0x00]);
    msg.type = static_cast<int8_t>(bytes[0x01]);
    msg.status = readLe<int16_t>(bytes, 0x02);
    msg.messageId = readLe<int16_t>(bytes, 0x04);
    msg.submessageId = readLe<int16_t>(bytes, 0x06);
    uint64_t rawLen = readLe<uint64_t>(bytes, 0x08);
    size_t len = static_cast<size_t>(std::min<uint64_t>(rawLen, kMaxNavDataLen));
    msg.data.assign(bytes.begin() + 0x10, bytes.begin() + 0x10 + static_cast<ptrdiff_t>(len));
    return msg;
}

std::vector<uint8_t> serializeMnlNfwNotification(const MnlNfwNotification& nfw) {
    std::vector<uint8_t> out(kWireNfwNotificationSize, 0);
    std::span<uint8_t> dst(out);
    writeFixedCString(dst, 0x000, 256, nfw.proxyAppPackageName);
    dst[0x100] = nfw.protocolStack;
    writeFixedCString(dst, 0x101, 256, nfw.otherProtocolStackName);
    dst[0x201] = nfw.requestor;
    writeFixedCString(dst, 0x202, 256, nfw.requestorId);
    dst[0x302] = nfw.responseType;
    dst[0x303] = nfw.inEmergencyMode ? 1 : 0;
    dst[0x304] = nfw.isCachedLocation ? 1 : 0;
    return out;
}

std::optional<MnlNfwNotification> deserializeMnlNfwNotification(std::span<const uint8_t> bytes) {
    if (bytes.size() != kWireNfwNotificationSize) {
        return std::nullopt;
    }
    MnlNfwNotification nfw;
    nfw.proxyAppPackageName = readFixedCString(bytes, 0x000, 256);
    nfw.protocolStack = bytes[0x100];
    nfw.otherProtocolStackName = readFixedCString(bytes, 0x101, 256);
    nfw.requestor = bytes[0x201];
    nfw.requestorId = readFixedCString(bytes, 0x202, 256);
    nfw.responseType = bytes[0x302];
    nfw.inEmergencyMode = bytes[0x303] != 0;
    nfw.isCachedLocation = bytes[0x304] != 0;
    return nfw;
}

std::vector<uint8_t> serializeMnlPowerStats(const MnlPowerStats& stats) {
    std::vector<uint8_t> out(kWirePowerStatsSize, 0);
    std::span<uint8_t> dst(out);
    writeLe<uint16_t>(dst, 0x00, stats.elapsedRealtimeFlags);
    writeLe<int64_t>(dst, 0x08, stats.elapsedRealtimeTimestampNs);
    writeLe<int64_t>(dst, 0x10, stats.elapsedRealtimeTimeUncertaintyNs);
    writeLe<double>(dst, 0x18, stats.totalEnergyMilliJoule);
    writeLe<double>(dst, 0x20, stats.singlebandTrackingModeEnergyMilliJoule);
    writeLe<double>(dst, 0x28, stats.multibandTrackingModeEnergyMilliJoule);
    writeLe<double>(dst, 0x30, stats.singlebandAcquisitionModeEnergyMilliJoule);
    writeLe<double>(dst, 0x38, stats.multibandAcquisitionModeEnergyMilliJoule);
    size_t count = std::min(stats.otherModesEnergyMilliJoule.size(), kMaxPowerOtherModes);
    for (size_t i = 0; i < count; ++i) {
        writeLe<double>(dst, 0x40 + i * 8, stats.otherModesEnergyMilliJoule[i]);
    }
    writeLe<int32_t>(dst, 0x90, static_cast<int32_t>(count));
    return out;
}

std::optional<MnlPowerStats> deserializeMnlPowerStats(std::span<const uint8_t> bytes) {
    if (bytes.size() != kWirePowerStatsSize) {
        return std::nullopt;
    }
    MnlPowerStats stats;
    stats.elapsedRealtimeFlags = readLe<uint16_t>(bytes, 0x00);
    stats.elapsedRealtimeTimestampNs = readLe<int64_t>(bytes, 0x08);
    stats.elapsedRealtimeTimeUncertaintyNs = readLe<int64_t>(bytes, 0x10);
    stats.totalEnergyMilliJoule = readLe<double>(bytes, 0x18);
    stats.singlebandTrackingModeEnergyMilliJoule = readLe<double>(bytes, 0x20);
    stats.multibandTrackingModeEnergyMilliJoule = readLe<double>(bytes, 0x28);
    stats.singlebandAcquisitionModeEnergyMilliJoule = readLe<double>(bytes, 0x30);
    stats.multibandAcquisitionModeEnergyMilliJoule = readLe<double>(bytes, 0x38);
    int32_t rawCount = readLe<int32_t>(bytes, 0x90);
    if (rawCount > 0) {
        size_t count = std::min(static_cast<size_t>(rawCount), kMaxPowerOtherModes);
        stats.otherModesEnergyMilliJoule.reserve(count);
        for (size_t i = 0; i < count; ++i) {
            stats.otherModesEnergyMilliJoule.push_back(readLe<double>(bytes, 0x40 + i * 8));
        }
    }
    return stats;
}

std::optional<std::vector<uint8_t>> serializeMnlMeasurementCorrections(
        const MnlMeasurementCorrections& corrections) {
    if (corrections.satCorrections.size() > kMaxSvs) {
        return std::nullopt;
    }
    std::vector<uint8_t> out(kWireMeasurementCorrectionsSize, 0);
    std::span<uint8_t> dst(out);
    writeLe<double>(dst, 0x00, corrections.latitudeDegrees);
    writeLe<double>(dst, 0x08, corrections.longitudeDegrees);
    writeLe<double>(dst, 0x10, corrections.altitudeMeters);
    writeLe<double>(dst, 0x18, corrections.horizontalPositionUncertaintyMeters);
    writeLe<double>(dst, 0x20, corrections.verticalPositionUncertaintyMeters);
    writeLe<uint64_t>(dst, 0x28, corrections.toaGpsNanosecondsOfWeek);
    writeLe<uint64_t>(dst, 0x30, static_cast<uint64_t>(corrections.satCorrections.size()));
    for (size_t i = 0; i < corrections.satCorrections.size(); ++i) {
        const auto& s = corrections.satCorrections[i];
        size_t base = 0x38 + i * 0x38;
        writeLe<uint16_t>(dst, base + 0x00, s.flags);
        dst[base + 0x02] = s.constellation;
        writeLe<uint16_t>(dst, base + 0x04, s.svid);
        writeLe<float>(dst, base + 0x08, s.carrierFrequencyHz);
        writeLe<float>(dst, base + 0x0c, s.probSatIsLos);
        writeLe<float>(dst, base + 0x10, s.excessPathLengthMeters);
        writeLe<float>(dst, base + 0x14, s.excessPathLengthUncertaintyMeters);
        writeLe<double>(dst, base + 0x18, s.planeLatitudeDegrees);
        writeLe<double>(dst, base + 0x20, s.planeLongitudeDegrees);
        writeLe<double>(dst, base + 0x28, s.planeAltitudeMeters);
        writeLe<double>(dst, base + 0x30, s.planeAzimuthDegrees);
    }
    dst[0x2ae0] = corrections.hasEnvironmentBearing ? 1 : 0;
    writeLe<float>(dst, 0x2ae4, corrections.environmentBearingDegrees);
    writeLe<float>(dst, 0x2ae8, corrections.environmentBearingUncertaintyDegrees);
    return out;
}

std::optional<MnlMeasurementCorrections> deserializeMnlMeasurementCorrections(
        std::span<const uint8_t> bytes) {
    if (bytes.size() != kWireMeasurementCorrectionsSize) {
        return std::nullopt;
    }
    uint64_t rawCount = readLe<uint64_t>(bytes, 0x30);
    if (rawCount > kMaxSvs) {
        return std::nullopt;
    }
    MnlMeasurementCorrections out;
    out.latitudeDegrees = readLe<double>(bytes, 0x00);
    out.longitudeDegrees = readLe<double>(bytes, 0x08);
    out.altitudeMeters = readLe<double>(bytes, 0x10);
    out.horizontalPositionUncertaintyMeters = readLe<double>(bytes, 0x18);
    out.verticalPositionUncertaintyMeters = readLe<double>(bytes, 0x20);
    out.toaGpsNanosecondsOfWeek = readLe<uint64_t>(bytes, 0x28);
    out.satCorrections.reserve(static_cast<size_t>(rawCount));
    for (size_t i = 0; i < static_cast<size_t>(rawCount); ++i) {
        size_t base = 0x38 + i * 0x38;
        MnlSingleSatCorrection s;
        s.flags = readLe<uint16_t>(bytes, base + 0x00);
        s.constellation = bytes[base + 0x02];
        s.svid = readLe<uint16_t>(bytes, base + 0x04);
        s.carrierFrequencyHz = readLe<float>(bytes, base + 0x08);
        s.probSatIsLos = readLe<float>(bytes, base + 0x0c);
        s.excessPathLengthMeters = readLe<float>(bytes, base + 0x10);
        s.excessPathLengthUncertaintyMeters = readLe<float>(bytes, base + 0x14);
        s.planeLatitudeDegrees = readLe<double>(bytes, base + 0x18);
        s.planeLongitudeDegrees = readLe<double>(bytes, base + 0x20);
        s.planeAltitudeMeters = readLe<double>(bytes, base + 0x28);
        s.planeAzimuthDegrees = readLe<double>(bytes, base + 0x30);
        out.satCorrections.push_back(s);
    }
    out.hasEnvironmentBearing = bytes[0x2ae0] != 0;
    out.environmentBearingDegrees = readLe<float>(bytes, 0x2ae4);
    out.environmentBearingUncertaintyDegrees = readLe<float>(bytes, 0x2ae8);
    return out;
}

std::optional<std::vector<uint8_t>> encodeHalReboot() {
    return encodeSimple(Hal2MnlOpcode::HalReboot);
}

std::optional<std::vector<uint8_t>> encodeGpsInit() {
    return encodeSimple(Hal2MnlOpcode::GpsInit);
}

std::optional<std::vector<uint8_t>> encodeGpsStart(float version) {
    std::vector<uint8_t> buf(12);
    MnlWriter w(buf);
    if (!w.putHeader(Hal2MnlOpcode::GpsStart) || !w.putFloat(version)) {
        return std::nullopt;
    }
    buf.resize(w.size());
    return buf;
}

std::optional<std::vector<uint8_t>> encodeGpsStop() {
    return encodeSimple(Hal2MnlOpcode::GpsStop);
}

std::optional<std::vector<uint8_t>> encodeGpsCleanup() {
    return encodeSimple(Hal2MnlOpcode::GpsCleanup);
}

std::optional<std::vector<uint8_t>> encodeInjectTime(int64_t timeMs, int64_t timeReferenceMs,
                                                     int32_t uncertaintyMs) {
    std::vector<uint8_t> buf(28);
    MnlWriter w(buf);
    if (!w.putHeader(Hal2MnlOpcode::GpsInjectTime) || !w.putLong(timeMs) ||
        !w.putLong(timeReferenceMs) || !w.putInt(uncertaintyMs)) {
        return std::nullopt;
    }
    buf.resize(w.size());
    return buf;
}

std::optional<std::vector<uint8_t>> encodeInjectLocation(double latitudeDegrees,
                                                         double longitudeDegrees,
                                                         float accuracyMeters) {
    std::vector<uint8_t> buf(28);
    MnlWriter w(buf);
    if (!w.putHeader(Hal2MnlOpcode::GpsInjectLocation) || !w.putDouble(latitudeDegrees) ||
        !w.putDouble(longitudeDegrees) || !w.putFloat(accuracyMeters)) {
        return std::nullopt;
    }
    buf.resize(w.size());
    return buf;
}

std::optional<std::vector<uint8_t>> encodeDeleteAidingData(uint16_t flags) {
    std::vector<uint8_t> buf(12);
    MnlWriter w(buf);
    if (!w.putHeader(Hal2MnlOpcode::GpsDeleteAidingData) ||
        !w.putInt(static_cast<int32_t>(flags))) {
        return std::nullopt;
    }
    buf.resize(w.size());
    return buf;
}

std::optional<std::vector<uint8_t>> encodeSetPositionMode(int32_t mode, int32_t recurrence,
                                                          int32_t minIntervalMs,
                                                          int32_t preferredAccuracyMeters,
                                                          int32_t preferredTimeMs,
                                                          bool lowPowerMode) {
    std::vector<uint8_t> buf(29);
    MnlWriter w(buf);
    if (!w.putHeader(Hal2MnlOpcode::GpsSetPositionMode) || !w.putInt(mode) ||
        !w.putInt(recurrence) || !w.putInt(minIntervalMs) ||
        !w.putInt(preferredAccuracyMeters) || !w.putInt(preferredTimeMs) ||
        !w.putByte(lowPowerMode ? 1 : 0)) {
        return std::nullopt;
    }
    buf.resize(w.size());
    return buf;
}

std::optional<std::vector<uint8_t>> encodeDataConnOpen(std::string_view apn) {
    size_t cap = 8 + 1 + 4 + apn.size() + 1;
    if (cap > kMaxTxDatagramSize) {
        return std::nullopt;
    }
    std::vector<uint8_t> buf(cap);
    MnlWriter w(buf);
    if (!w.putHeader(Hal2MnlOpcode::DataConnOpen) || !w.putString(apn)) {
        return std::nullopt;
    }
    buf.resize(w.size());
    return buf;
}

std::optional<std::vector<uint8_t>> encodeDataConnOpenWithApnIpType(int64_t networkHandle,
                                                                    std::string_view apn,
                                                                    int32_t apnIpType) {
    size_t cap = 8 + 8 + 1 + 4 + apn.size() + 1 + 4;
    if (cap > kMaxTxDatagramSize) {
        return std::nullopt;
    }
    std::vector<uint8_t> buf(cap);
    MnlWriter w(buf);
    if (!w.putHeader(Hal2MnlOpcode::DataConnOpenWithApnIpType) || !w.putLong(networkHandle) ||
        !w.putString(apn) || !w.putInt(apnIpType)) {
        return std::nullopt;
    }
    buf.resize(w.size());
    return buf;
}

std::optional<std::vector<uint8_t>> encodeDataConnClosed() {
    return encodeSimple(Hal2MnlOpcode::DataConnClosed);
}

std::optional<std::vector<uint8_t>> encodeDataConnFailed() {
    return encodeSimple(Hal2MnlOpcode::DataConnFailed);
}

std::optional<std::vector<uint8_t>> encodeSetServer(int32_t type, std::string_view hostname,
                                                    int32_t port) {
    size_t cap = 8 + 4 + 1 + 4 + hostname.size() + 1 + 4;
    if (cap > kMaxTxDatagramSize) {
        return std::nullopt;
    }
    std::vector<uint8_t> buf(cap);
    MnlWriter w(buf);
    if (!w.putHeader(Hal2MnlOpcode::SetServer) || !w.putInt(type) || !w.putString(hostname) ||
        !w.putInt(port)) {
        return std::nullopt;
    }
    buf.resize(w.size());
    return buf;
}

std::optional<std::vector<uint8_t>> encodeSetRefLocation(int32_t type, int32_t mcc, int32_t mnc,
                                                         int32_t lac, int32_t cid) {
    std::vector<uint8_t> buf(28);
    MnlWriter w(buf);
    if (!w.putHeader(Hal2MnlOpcode::SetRefLocation) || !w.putInt(type) || !w.putInt(mcc) ||
        !w.putInt(mnc) || !w.putInt(lac) || !w.putInt(cid)) {
        return std::nullopt;
    }
    buf.resize(w.size());
    return buf;
}

std::optional<std::vector<uint8_t>> encodeSetId(int32_t type, std::string_view id) {
    size_t cap = 8 + 4 + 1 + 4 + id.size() + 1;
    if (cap > kMaxTxDatagramSize) {
        return std::nullopt;
    }
    std::vector<uint8_t> buf(cap);
    MnlWriter w(buf);
    if (!w.putHeader(Hal2MnlOpcode::SetId) || !w.putInt(type) || !w.putString(id)) {
        return std::nullopt;
    }
    buf.resize(w.size());
    return buf;
}

std::optional<std::vector<uint8_t>> encodeNiMessage(std::span<const uint8_t> message) {
    if (message.size() > kMaxNiMsgLen) {
        return std::nullopt;
    }
    std::vector<uint8_t> buf(8 + 4 + message.size());
    MnlWriter w(buf);
    if (!w.putHeader(Hal2MnlOpcode::NiMessage) || !w.putBinary(message)) {
        return std::nullopt;
    }
    buf.resize(w.size());
    return buf;
}

std::optional<std::vector<uint8_t>> encodeNiRespond(int32_t notifId, int32_t userResponse) {
    std::vector<uint8_t> buf(16);
    MnlWriter w(buf);
    if (!w.putHeader(Hal2MnlOpcode::NiRespond) || !w.putInt(notifId) || !w.putInt(userResponse)) {
        return std::nullopt;
    }
    buf.resize(w.size());
    return buf;
}

std::optional<std::vector<uint8_t>> encodeUpdateNetworkState(int64_t networkHandle,
                                                             bool isConnected,
                                                             uint16_t capabilities,
                                                             std::string_view apn) {
    size_t cap = 8 + 8 + 1 + 2 + 1 + 4 + apn.size() + 1;
    if (cap > kMaxTxDatagramSize) {
        return std::nullopt;
    }
    std::vector<uint8_t> buf(cap);
    MnlWriter w(buf);
    if (!w.putHeader(Hal2MnlOpcode::UpdateNetworkState) || !w.putLong(networkHandle) ||
        !w.putByte(isConnected ? 1 : 0) || !w.putShort(static_cast<int16_t>(capabilities)) ||
        !w.putString(apn)) {
        return std::nullopt;
    }
    buf.resize(w.size());
    return buf;
}

std::optional<std::vector<uint8_t>> encodeUpdateNetworkAvailability(int32_t available,
                                                                    std::string_view apn) {
    size_t cap = 8 + 4 + 1 + 4 + apn.size() + 1;
    if (cap > kMaxTxDatagramSize) {
        return std::nullopt;
    }
    std::vector<uint8_t> buf(cap);
    MnlWriter w(buf);
    if (!w.putHeader(Hal2MnlOpcode::UpdateNetworkAvailability) || !w.putInt(available) ||
        !w.putString(apn)) {
        return std::nullopt;
    }
    buf.resize(w.size());
    return buf;
}

std::optional<std::vector<uint8_t>> encodeSetGpsMeasurement(bool enabled, bool enableFullTracking,
                                                            bool enableCorrVecOutputs) {
    std::vector<uint8_t> buf(20);
    MnlWriter w(buf);
    if (!w.putHeader(Hal2MnlOpcode::SetGpsMeasurement) || !w.putInt(enabled ? 1 : 0) ||
        !w.putInt(enableFullTracking ? 1 : 0) || !w.putInt(enableCorrVecOutputs ? 1 : 0)) {
        return std::nullopt;
    }
    buf.resize(w.size());
    return buf;
}

std::optional<std::vector<uint8_t>> encodeSetGpsNavigation(bool enabled) {
    std::vector<uint8_t> buf(12);
    MnlWriter w(buf);
    if (!w.putHeader(Hal2MnlOpcode::SetGpsNavigation) || !w.putInt(enabled ? 1 : 0)) {
        return std::nullopt;
    }
    buf.resize(w.size());
    return buf;
}

std::optional<std::vector<uint8_t>> encodeSetVzwDebug(bool enabled) {
    std::vector<uint8_t> buf(12);
    MnlWriter w(buf);
    if (!w.putHeader(Hal2MnlOpcode::SetVzwDebug) || !w.putInt(enabled ? 1 : 0)) {
        return std::nullopt;
    }
    buf.resize(w.size());
    return buf;
}

std::optional<std::vector<uint8_t>> encodeUpdateGnssConfig(std::string_view config) {
    size_t cap = 8 + 4 + 1 + 4 + config.size() + 1;
    if (cap > kMaxTxDatagramSize) {
        return std::nullopt;
    }
    std::vector<uint8_t> buf(cap);
    MnlWriter w(buf);
    if (!w.putHeader(Hal2MnlOpcode::UpdateGnssConfig) ||
        !w.putInt(static_cast<int32_t>(config.size())) || !w.putString(config)) {
        return std::nullopt;
    }
    buf.resize(w.size());
    return buf;
}

std::optional<std::vector<uint8_t>> encodeSetBlacklist(
        std::span<const uint64_t, kMaxBlacklistConstellations> masks) {
    std::array<uint8_t, kMaxBlacklistConstellations * 8> raw{};
    for (size_t i = 0; i < kMaxBlacklistConstellations; ++i) {
        writeLe<uint64_t>(raw, i * 8, masks[i]);
    }
    std::vector<uint8_t> buf(8 + 4 + 4 + raw.size());
    MnlWriter w(buf);
    if (!w.putHeader(Hal2MnlOpcode::SetBlacklist) ||
        !w.putInt(static_cast<int32_t>(kMaxBlacklistConstellations)) || !w.putBinary(raw)) {
        return std::nullopt;
    }
    buf.resize(w.size());
    return buf;
}

std::optional<std::vector<uint8_t>> encodeSetCorrection(
        const MnlMeasurementCorrections& corrections) {
    auto wire = serializeMnlMeasurementCorrections(corrections);
    if (!wire.has_value()) {
        return std::nullopt;
    }
    std::vector<uint8_t> buf(8 + 4 + wire->size());
    MnlWriter w(buf);
    if (!w.putHeader(Hal2MnlOpcode::SetCorrection) || !w.putBinary(*wire)) {
        return std::nullopt;
    }
    buf.resize(w.size());
    return buf;
}

std::optional<std::vector<uint8_t>> encodeSetNfwAccess(std::string_view proxyApps) {
    if (proxyApps.size() > kMaxNfwAppsStringLen) {
        proxyApps = proxyApps.substr(0, kMaxNfwAppsStringLen);
    }
    size_t cap = 8 + 4 + 1 + 4 + proxyApps.size() + 1;
    std::vector<uint8_t> buf(cap);
    MnlWriter w(buf);
    if (!w.putHeader(Hal2MnlOpcode::SetNfwAccess) ||
        !w.putInt(static_cast<int32_t>(proxyApps.size())) || !w.putString(proxyApps)) {
        return std::nullopt;
    }
    buf.resize(w.size());
    return buf;
}

std::optional<std::vector<uint8_t>> encodeRequestPowerStats() {
    return encodeSimple(Hal2MnlOpcode::RequestPowerStats);
}

std::optional<std::vector<uint8_t>> encodeRequestPowerCapability() {
    return encodeSimple(Hal2MnlOpcode::RequestPowerCapability);
}

std::optional<std::vector<uint8_t>> encodeRequestAidlCapability() {
    return encodeSimple(Hal2MnlOpcode::RequestAidlCapability);
}

std::optional<Mnl2HalMessage> decodeMnl2HalPacket(std::span<const uint8_t> datagram) {
    if (datagram.size() < 8 || datagram.size() > kMaxRxDatagramSize) {
        return std::nullopt;
    }
    MnlReader r(datagram);
    auto version = r.getInt();
    auto rawOpcode = r.getInt();
    if (!version.has_value() || !rawOpcode.has_value() || *version != kMnlProtocolVersion) {
        return std::nullopt;
    }
    Mnl2HalMessage msg;
    msg.opcode = static_cast<Mnl2HalOpcode>(*rawOpcode);
    switch (msg.opcode) {
        case Mnl2HalOpcode::MnldReboot:
        case Mnl2HalOpcode::RequestWakelock:
        case Mnl2HalOpcode::ReleaseWakelock:
        case Mnl2HalOpcode::RequestUtcTime:
            msg.payload = MnlEmptyPayload{};
            return msg;
        case Mnl2HalOpcode::Location: {
            auto bin = r.getBinaryExact(kWireLocationSize);
            if (!bin.has_value()) {
                return std::nullopt;
            }
            auto loc = deserializeMnlLocation(*bin);
            if (!loc.has_value()) {
                return std::nullopt;
            }
            msg.payload = *loc;
            return msg;
        }
        case Mnl2HalOpcode::GpsStatus: {
            auto bin = r.getBinaryExact(kWireStatusSize);
            if (!bin.has_value()) {
                return std::nullopt;
            }
            msg.payload = readLe<uint32_t>(*bin, 0);
            return msg;
        }
        case Mnl2HalOpcode::GpsSv: {
            auto bin = r.getBinaryExact(kWireSvStatusSize);
            if (!bin.has_value()) {
                return std::nullopt;
            }
            auto sv = deserializeMnlSvStatus(*bin);
            if (!sv.has_value()) {
                return std::nullopt;
            }
            msg.payload = std::move(*sv);
            return msg;
        }
        case Mnl2HalOpcode::Nmea: {
            auto ts = r.getLong();
            auto sentence = r.getString();
            auto len = r.getInt();
            if (!ts.has_value() || !sentence.has_value() || !len.has_value() || *len < 0) {
                return std::nullopt;
            }
            MnlNmea nmea;
            nmea.timestampMs = *ts;
            nmea.sentence = sentence->value_or(std::string{});
            nmea.declaredLength = *len;
            msg.payload = std::move(nmea);
            return msg;
        }
        case Mnl2HalOpcode::GpsCapabilities: {
            auto bin = r.getBinaryExact(kWireCapabilitiesSize);
            if (!bin.has_value()) {
                return std::nullopt;
            }
            msg.payload = readLe<uint32_t>(*bin, 0);
            return msg;
        }
        case Mnl2HalOpcode::GpsMeasurements: {
            auto bin = r.getBinaryExact(kWireLegacyMeasurementsSize);
            if (!bin.has_value()) {
                return std::nullopt;
            }
            msg.payload = MnlRawBinaryPayload{std::vector<uint8_t>(bin->begin(), bin->end())};
            return msg;
        }
        case Mnl2HalOpcode::GpsNavigation: {
            auto bin = r.getBinaryExact(kWireLegacyNavMsgSize);
            if (!bin.has_value()) {
                return std::nullopt;
            }
            auto nav = deserializeMnlLegacyNavMsg(*bin);
            if (!nav.has_value()) {
                return std::nullopt;
            }
            msg.payload = std::move(*nav);
            return msg;
        }
        case Mnl2HalOpcode::GnssMeasurements: {
            auto bin = r.getBinaryExact(kWireMeasurementsSize);
            if (!bin.has_value()) {
                return std::nullopt;
            }
            auto data = deserializeMnlGnssData(*bin);
            if (!data.has_value()) {
                return std::nullopt;
            }
            msg.payload = std::move(*data);
            return msg;
        }
        case Mnl2HalOpcode::GnssNavigation: {
            auto bin = r.getBinaryExact(kWireNavMsgSize);
            if (!bin.has_value()) {
                return std::nullopt;
            }
            auto nav = deserializeMnlNavMsg(*bin);
            if (!nav.has_value()) {
                return std::nullopt;
            }
            msg.payload = std::move(*nav);
            return msg;
        }
        case Mnl2HalOpcode::RequestDataConn: {
            auto bin = r.getBinaryExact(kWireSockaddrStorageSize);
            auto agpsType = r.getInt();
            if (!bin.has_value() || !agpsType.has_value()) {
                return std::nullopt;
            }
            MnlDataConnRequest req;
            std::memcpy(req.addr.data(), bin->data(), kWireSockaddrStorageSize);
            req.agpsType = *agpsType;
            msg.payload = req;
            return msg;
        }
        case Mnl2HalOpcode::ReleaseDataConn:
        case Mnl2HalOpcode::RequestSetId:
        case Mnl2HalOpcode::RequestRefLoc:
        case Mnl2HalOpcode::UpdateGnssPowerCapability:
        case Mnl2HalOpcode::UpdateGnssAidlCapability: {
            auto val = r.getInt();
            if (!val.has_value()) {
                return std::nullopt;
            }
            msg.payload = *val;
            return msg;
        }
        case Mnl2HalOpcode::RequestNiNotify: {
            auto sessionId = r.getInt();
            auto notifyType = r.getInt();
            auto reqId = r.getString();
            auto clientName = r.getString();
            auto reqIdEnc = r.getInt();
            auto clientNameEnc = r.getInt();
            auto niType = r.getInt();
            if (!sessionId.has_value() || !notifyType.has_value() || !reqId.has_value() ||
                !clientName.has_value() || !reqIdEnc.has_value() || !clientNameEnc.has_value() ||
                !niType.has_value()) {
                return std::nullopt;
            }
            MnlNiNotification ni;
            ni.sessionId = *sessionId;
            ni.niType = *niType;
            ni.notifyType = *notifyType;
            ni.requestorId = reqId->value_or(std::string{});
            ni.clientName = clientName->value_or(std::string{});
            ni.requestorIdEncoding = *reqIdEnc;
            ni.clientNameEncoding = *clientNameEnc;
            msg.payload = std::move(ni);
            return msg;
        }
        case Mnl2HalOpcode::OutputVzwDebug: {
            auto text = r.getString();
            if (!text.has_value()) {
                return std::nullopt;
            }
            msg.payload = text->value_or(std::string{});
            return msg;
        }
        case Mnl2HalOpcode::UpdateGnssName: {
            auto len = r.getInt();
            auto name = r.getString();
            if (!len.has_value() || !name.has_value() || *len < 0) {
                return std::nullopt;
            }
            MnlGnssName gnssName;
            gnssName.declaredLength = *len;
            gnssName.name = name->value_or(std::string{});
            msg.payload = std::move(gnssName);
            return msg;
        }
        case Mnl2HalOpcode::RequestNlp: {
            auto independent = r.getByte();
            auto emergency = r.getByte();
            if (!independent.has_value() || !emergency.has_value()) {
                return std::nullopt;
            }
            msg.payload = MnlNlpRequest{*independent != 0, *emergency != 0};
            return msg;
        }
        case Mnl2HalOpcode::NfwAccessNotify: {
            auto bin = r.getBinaryExact(kWireNfwNotificationSize);
            if (!bin.has_value()) {
                return std::nullopt;
            }
            auto nfw = deserializeMnlNfwNotification(*bin);
            if (!nfw.has_value()) {
                return std::nullopt;
            }
            msg.payload = std::move(*nfw);
            return msg;
        }
        case Mnl2HalOpcode::AgpsLocation: {
            auto bin = r.getBinaryExact(kWireAgpsLocationSize);
            if (!bin.has_value()) {
                return std::nullopt;
            }
            msg.payload = MnlRawBinaryPayload{std::vector<uint8_t>(bin->begin(), bin->end())};
            return msg;
        }
        case Mnl2HalOpcode::UpdateGnssPowerStats: {
            auto bin = r.getBinaryExact(kWirePowerStatsSize);
            if (!bin.has_value()) {
                return std::nullopt;
            }
            auto stats = deserializeMnlPowerStats(*bin);
            if (!stats.has_value()) {
                return std::nullopt;
            }
            msg.payload = std::move(*stats);
            return msg;
        }
        case Mnl2HalOpcode::UpdateGnssPvtCorrelation: {
            auto bin = r.getBinaryExact(kWirePvtCorrelationSize);
            if (!bin.has_value()) {
                return std::nullopt;
            }
            auto pvt = deserializeMnlPvtCorrelation(*bin);
            if (!pvt.has_value()) {
                return std::nullopt;
            }
            msg.payload = std::move(*pvt);
            return msg;
        }
        default:
            return std::nullopt;
    }
}

std::optional<std::vector<uint8_t>> encodeMnl2HalPacket(const Mnl2HalMessage& message) {
    std::vector<uint8_t> buf(kMaxRxDatagramSize, 0);
    MnlWriter w(buf);
    if (!w.putHeader(message.opcode)) {
        return std::nullopt;
    }
    bool ok = false;
    switch (message.opcode) {
        case Mnl2HalOpcode::MnldReboot:
        case Mnl2HalOpcode::RequestWakelock:
        case Mnl2HalOpcode::ReleaseWakelock:
        case Mnl2HalOpcode::RequestUtcTime:
            ok = std::holds_alternative<MnlEmptyPayload>(message.payload);
            break;
        case Mnl2HalOpcode::Location:
            if (const auto* loc = std::get_if<MnlLocation>(&message.payload)) {
                auto wire = serializeMnlLocation(*loc);
                ok = w.putBinary(wire);
            }
            break;
        case Mnl2HalOpcode::GpsStatus:
        case Mnl2HalOpcode::GpsCapabilities:
            if (const auto* val = std::get_if<uint32_t>(&message.payload)) {
                std::array<uint8_t, 4> wire{};
                writeLe<uint32_t>(wire, 0, *val);
                ok = w.putBinary(wire);
            }
            break;
        case Mnl2HalOpcode::GpsSv:
            if (const auto* sv = std::get_if<MnlSvStatus>(&message.payload)) {
                auto wire = serializeMnlSvStatus(*sv);
                ok = w.putBinary(wire);
            }
            break;
        case Mnl2HalOpcode::Nmea:
            if (const auto* nmea = std::get_if<MnlNmea>(&message.payload)) {
                ok = w.putLong(nmea->timestampMs) && w.putString(nmea->sentence) &&
                     w.putInt(nmea->declaredLength);
            }
            break;
        case Mnl2HalOpcode::GpsMeasurements:
            if (const auto* raw = std::get_if<MnlRawBinaryPayload>(&message.payload)) {
                ok = raw->bytes.size() == kWireLegacyMeasurementsSize && w.putBinary(raw->bytes);
            }
            break;
        case Mnl2HalOpcode::GpsNavigation:
            if (const auto* nav = std::get_if<MnlNavigationMessage>(&message.payload)) {
                auto wire = serializeMnlLegacyNavMsg(*nav);
                ok = w.putBinary(wire);
            }
            break;
        case Mnl2HalOpcode::GnssMeasurements:
            if (const auto* data = std::get_if<MnlGnssData>(&message.payload)) {
                auto wire = serializeMnlGnssData(*data);
                ok = w.putBinary(wire);
            }
            break;
        case Mnl2HalOpcode::GnssNavigation:
            if (const auto* nav = std::get_if<MnlNavigationMessage>(&message.payload)) {
                auto wire = serializeMnlNavMsg(*nav);
                ok = w.putBinary(wire);
            }
            break;
        case Mnl2HalOpcode::RequestDataConn:
            if (const auto* req = std::get_if<MnlDataConnRequest>(&message.payload)) {
                ok = w.putBinary(req->addr) && w.putInt(req->agpsType);
            }
            break;
        case Mnl2HalOpcode::ReleaseDataConn:
        case Mnl2HalOpcode::RequestSetId:
        case Mnl2HalOpcode::RequestRefLoc:
        case Mnl2HalOpcode::UpdateGnssPowerCapability:
        case Mnl2HalOpcode::UpdateGnssAidlCapability:
            if (const auto* val = std::get_if<int32_t>(&message.payload)) {
                ok = w.putInt(*val);
            }
            break;
        case Mnl2HalOpcode::RequestNiNotify:
            if (const auto* ni = std::get_if<MnlNiNotification>(&message.payload)) {
                ok = w.putInt(ni->sessionId) && w.putInt(ni->notifyType) &&
                     w.putString(ni->requestorId) && w.putString(ni->clientName) &&
                     w.putInt(ni->requestorIdEncoding) && w.putInt(ni->clientNameEncoding) &&
                     w.putInt(ni->niType);
            }
            break;
        case Mnl2HalOpcode::OutputVzwDebug:
            if (const auto* text = std::get_if<std::string>(&message.payload)) {
                ok = w.putString(*text);
            }
            break;
        case Mnl2HalOpcode::UpdateGnssName:
            if (const auto* name = std::get_if<MnlGnssName>(&message.payload)) {
                ok = w.putInt(name->declaredLength) && w.putString(name->name);
            }
            break;
        case Mnl2HalOpcode::RequestNlp:
            if (const auto* nlp = std::get_if<MnlNlpRequest>(&message.payload)) {
                ok = w.putByte(nlp->independentFromGnss ? 1 : 0) &&
                     w.putByte(nlp->isUserEmergency ? 1 : 0);
            }
            break;
        case Mnl2HalOpcode::NfwAccessNotify:
            if (const auto* nfw = std::get_if<MnlNfwNotification>(&message.payload)) {
                auto wire = serializeMnlNfwNotification(*nfw);
                ok = w.putBinary(wire);
            }
            break;
        case Mnl2HalOpcode::AgpsLocation:
            if (const auto* raw = std::get_if<MnlRawBinaryPayload>(&message.payload)) {
                ok = raw->bytes.size() == kWireAgpsLocationSize && w.putBinary(raw->bytes);
            }
            break;
        case Mnl2HalOpcode::UpdateGnssPowerStats:
            if (const auto* stats = std::get_if<MnlPowerStats>(&message.payload)) {
                auto wire = serializeMnlPowerStats(*stats);
                ok = w.putBinary(wire);
            }
            break;
        case Mnl2HalOpcode::UpdateGnssPvtCorrelation:
            if (const auto* pvt = std::get_if<MnlPvtCorrelation>(&message.payload)) {
                auto wire = serializeMnlPvtCorrelation(*pvt);
                ok = w.putBinary(wire);
            }
            break;
        default:
            return std::nullopt;
    }
    if (!ok) {
        return std::nullopt;
    }
    buf.resize(w.size());
    return buf;
}

}
