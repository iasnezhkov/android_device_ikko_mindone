/*
 * SPDX-FileCopyrightText: 2026 The LineageOS Project
 * SPDX-License-Identifier: Apache-2.0
 */

#include "DirectMnlBackend.h"
#include "MnlCodec.h"
#include "MnlTransport.h"

#include <atomic>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <unistd.h>
#include <vector>

namespace {

using namespace mindone::gnss;
using namespace mindone::gnss::mnl;

void check(bool condition, const char* expr, int line) {
    if (!condition) {
        std::fprintf(stderr, "FAIL at line %d: %s\n", line, expr);
        std::abort();
    }
}

#define CHECK(expr) check((expr), #expr, __LINE__)

bool approx(double a, double b, double eps = 1e-6) { return std::abs(a - b) <= eps; }

int32_t readHeaderOpcode(std::span<const uint8_t> pkt) {
    MnlReader r(pkt);
    auto ver = r.getInt();
    auto op = r.getInt();
    CHECK(ver.has_value() && *ver == kMnlProtocolVersion);
    CHECK(op.has_value());
    return *op;
}

class MockTransport final : public IMnlTransport {
  public:
    bool start(PacketCallback onPacket) override {
        PacketCallback immediate;
        std::vector<uint8_t> initialPkt;
        {
            std::lock_guard lock(mutex_);
            ++startCalls_;
            if (failStart_) {
                return false;
            }
            onPacket_ = std::move(onPacket);
            running_ = true;
            if (!injectOnStart_.empty()) {
                immediate = onPacket_;
                initialPkt = injectOnStart_;
            }
        }
        if (immediate) {
            immediate(initialPkt);
        }
        return true;
    }

    void stop() override {
        std::lock_guard lock(mutex_);
        running_ = false;
        onPacket_ = nullptr;
    }

    bool send(std::span<const uint8_t> datagram) override {
        std::function<void(int32_t)> hook;
        int32_t op = -1;
        if (datagram.size() >= 8) {
            op = readHeaderOpcode(datagram);
        }
        {
            std::lock_guard lock(mutex_);
            if (!running_ || failSends_) {
                return false;
            }
            hook = onSendHook_;
        }
        if (hook) {
            hook(op);
        }
        std::lock_guard lock(mutex_);
        if (!running_ || failSends_) {
            return false;
        }
        sent_.emplace_back(datagram.begin(), datagram.end());
        cv_.notify_all();
        return true;
    }

    void setFailStart(bool fail) {
        std::lock_guard lock(mutex_);
        failStart_ = fail;
    }

    void setFailSends(bool fail) {
        std::lock_guard lock(mutex_);
        failSends_ = fail;
    }

    void setInjectOnStart(const Mnl2HalMessage& msg) {
        auto encoded = encodeMnl2HalPacket(msg);
        CHECK(encoded.has_value());
        std::lock_guard lock(mutex_);
        injectOnStart_ = *encoded;
    }

    void setOnSendHook(std::function<void(int32_t)> hook) {
        std::lock_guard lock(mutex_);
        onSendHook_ = std::move(hook);
    }

    int startCallCount() const {
        std::lock_guard lock(mutex_);
        return startCalls_;
    }

    bool isRunning() const override {
        std::lock_guard lock(mutex_);
        return running_;
    }

    void inject(std::span<const uint8_t> datagram) {
        PacketCallback cb;
        {
            std::lock_guard lock(mutex_);
            cb = onPacket_;
        }
        if (cb) {
            cb(datagram);
        }
    }

    void injectMessage(const Mnl2HalMessage& msg) {
        auto encoded = encodeMnl2HalPacket(msg);
        CHECK(encoded.has_value());
        inject(*encoded);
    }

    std::vector<std::vector<uint8_t>> takeSent() {
        std::lock_guard lock(mutex_);
        auto out = std::move(sent_);
        sent_.clear();
        return out;
    }

    std::vector<int32_t> takeSentOpcodes() {
        auto packets = takeSent();
        std::vector<int32_t> ops;
        ops.reserve(packets.size());
        for (const auto& p : packets) {
            ops.push_back(readHeaderOpcode(p));
        }
        return ops;
    }

    bool waitForSentCount(size_t expected, std::chrono::milliseconds timeout) {
        std::unique_lock lock(mutex_);
        return cv_.wait_for(lock, timeout, [this, expected] { return sent_.size() >= expected; });
    }

  private:
    mutable std::mutex mutex_;
    std::condition_variable cv_;
    PacketCallback onPacket_;
    bool running_ = false;
    bool failSends_ = false;
    bool failStart_ = false;
    int startCalls_ = 0;
    std::vector<uint8_t> injectOnStart_;
    std::function<void(int32_t)> onSendHook_;
    std::vector<std::vector<uint8_t>> sent_;
};

void testWriterReaderPrimitives() {
    std::vector<uint8_t> buf(256, 0);
    MnlWriter w(buf);
    CHECK(w.putByte(0xab));
    CHECK(w.putShort(-12345));
    CHECK(w.putInt(0x12345678));
    CHECK(w.putLong(-987654321012345LL));
    CHECK(w.putFloat(1.4f));
    CHECK(w.putDouble(35.6895));
    CHECK(w.putString(std::nullopt));
    CHECK(w.putString(std::string_view("")));
    CHECK(w.putString(std::string_view("mindone")));
    const uint8_t rawBin[4] = {0xde, 0xad, 0xbe, 0xef};
    CHECK(w.putBinary(rawBin));

    auto wire = w.written();
    MnlReader r(wire);
    CHECK(r.getByte() == 0xab);
    CHECK(r.getShort() == -12345);
    CHECK(r.getInt() == 0x12345678);
    CHECK(r.getLong() == -987654321012345LL);
    auto f = r.getFloat();
    CHECK(f.has_value() && *f == 1.4f);
    auto d = r.getDouble();
    CHECK(d.has_value() && approx(*d, 35.6895));
    auto sNull = r.getString();
    CHECK(sNull.has_value() && !sNull->has_value());
    auto sEmpty = r.getString();
    CHECK(sEmpty.has_value() && sEmpty->has_value() && sEmpty->value().empty());
    auto sVal = r.getString();
    CHECK(sVal.has_value() && sVal->has_value() && sVal->value() == "mindone");
    auto bin = r.getBinaryExact(4);
    CHECK(bin.has_value() && std::memcmp(bin->data(), rawBin, 4) == 0);
    CHECK(r.remaining() == 0);

    std::vector<uint8_t> small(3, 0);
    MnlWriter wSmall(small);
    CHECK(!wSmall.putInt(1));
}

void testAllHal2MnlGoldenBytes() {
    {
        auto p = encodeHalReboot();
        CHECK(p.has_value() && p->size() == 8);
        const uint8_t golden[8] = {0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00};
        CHECK(std::memcmp(p->data(), golden, 8) == 0);
    }
    {
        auto p = encodeGpsInit();
        CHECK(p.has_value() && p->size() == 8 &&
              readHeaderOpcode(*p) == static_cast<int32_t>(Hal2MnlOpcode::GpsInit));
    }
    {
        auto p = encodeGpsStart();
        CHECK(p.has_value() && p->size() == 12);
        const uint8_t golden[12] = {0x01, 0x00, 0x00, 0x00, 0x66, 0x00,
                                    0x00, 0x00, 0x33, 0x33, 0xb3, 0x3f};
        CHECK(std::memcmp(p->data(), golden, 12) == 0);
    }
    {
        auto p = encodeGpsStop();
        CHECK(p.has_value() && p->size() == 8 &&
              readHeaderOpcode(*p) == static_cast<int32_t>(Hal2MnlOpcode::GpsStop));
    }
    {
        auto p = encodeGpsCleanup();
        CHECK(p.has_value() && p->size() == 8 &&
              readHeaderOpcode(*p) == static_cast<int32_t>(Hal2MnlOpcode::GpsCleanup));
    }
    {
        auto p = encodeInjectTime(1700000000000LL, 123456789LL, 50);
        CHECK(p.has_value() && p->size() == 28);
        MnlReader r(*p);
        CHECK(r.getInt() == 1 && r.getInt() == 0x069);
        CHECK(r.getLong() == 1700000000000LL);
        CHECK(r.getLong() == 123456789LL);
        CHECK(r.getInt() == 50);
        CHECK(r.remaining() == 0);
    }
    {
        auto p = encodeInjectLocation(35.6895, 139.6917, 12.5f);
        CHECK(p.has_value() && p->size() == 28);
        MnlReader r(*p);
        CHECK(r.getInt() == 1 && r.getInt() == 0x06a);
        CHECK(approx(*r.getDouble(), 35.6895));
        CHECK(approx(*r.getDouble(), 139.6917));
        CHECK(*r.getFloat() == 12.5f);
        CHECK(r.remaining() == 0);
    }
    {
        auto p = encodeDeleteAidingData(0xffff);
        CHECK(p.has_value() && p->size() == 12);
        MnlReader r(*p);
        CHECK(r.getInt() == 1 && r.getInt() == 0x06b && r.getInt() == 0xffff);
    }
    {
        auto p = encodeSetPositionMode(1, 0, 1000, 10, 500, true);
        CHECK(p.has_value() && p->size() == 29);
        MnlReader r(*p);
        CHECK(r.getInt() == 1 && r.getInt() == 0x06c);
        CHECK(r.getInt() == 1 && r.getInt() == 0 && r.getInt() == 1000);
        CHECK(r.getInt() == 10 && r.getInt() == 500 && r.getByte() == 1);
        CHECK(r.remaining() == 0);
    }
    {
        auto p = encodeDataConnOpen("internet");
        CHECK(p.has_value());
        MnlReader r(*p);
        CHECK(r.getInt() == 1 && r.getInt() == 0x0c9);
        CHECK(r.getString()->value() == "internet");
    }
    {
        auto p = encodeDataConnOpenWithApnIpType(4294967297LL, "ims", 3);
        CHECK(p.has_value());
        MnlReader r(*p);
        CHECK(r.getInt() == 1 && r.getInt() == 0x0ca);
        CHECK(r.getLong() == 4294967297LL);
        CHECK(r.getString()->value() == "ims");
        CHECK(r.getInt() == 3);
    }
    {
        CHECK(readHeaderOpcode(*encodeDataConnClosed()) == 0x0cb);
        CHECK(readHeaderOpcode(*encodeDataConnFailed()) == 0x0cc);
    }
    {
        auto p = encodeSetServer(1, "supl.google.com", 7275);
        CHECK(p.has_value());
        MnlReader r(*p);
        CHECK(r.getInt() == 1 && r.getInt() == 0x12d);
        CHECK(r.getInt() == 1);
        CHECK(r.getString()->value() == "supl.google.com");
        CHECK(r.getInt() == 7275);
    }
    {
        auto p = encodeSetRefLocation(1, 440, 10, 1234, 56789);
        CHECK(p.has_value() && p->size() == 28);
        MnlReader r(*p);
        CHECK(r.getInt() == 1 && r.getInt() == 0x12e);
        CHECK(r.getInt() == 1 && r.getInt() == 440 && r.getInt() == 10 && r.getInt() == 1234 &&
              r.getInt() == 56789);
    }
    {
        auto p = encodeSetId(1, "440101234567890");
        CHECK(p.has_value());
        MnlReader r(*p);
        CHECK(r.getInt() == 1 && r.getInt() == 0x12f);
        CHECK(r.getInt() == 1 && r.getString()->value() == "440101234567890");
    }
    {
        const uint8_t ni[5] = {1, 2, 3, 4, 5};
        auto p = encodeNiMessage(ni);
        CHECK(p.has_value());
        MnlReader r(*p);
        CHECK(r.getInt() == 1 && r.getInt() == 0x191);
        auto bin = r.getBinaryExact(5);
        CHECK(bin.has_value() && std::memcmp(bin->data(), ni, 5) == 0);
        std::vector<uint8_t> tooLarge(kMaxNiMsgLen + 1, 0);
        CHECK(!encodeNiMessage(tooLarge).has_value());
    }
    {
        auto p = encodeNiRespond(7, 1);
        CHECK(p.has_value() && p->size() == 16);
        MnlReader r(*p);
        CHECK(r.getInt() == 1 && r.getInt() == 0x192 && r.getInt() == 7 && r.getInt() == 1);
    }
    {
        auto p = encodeUpdateNetworkState(999LL, true, 3, "supl");
        CHECK(p.has_value());
        MnlReader r(*p);
        CHECK(r.getInt() == 1 && r.getInt() == 0x1f5);
        CHECK(r.getLong() == 999LL && r.getByte() == 1 && r.getShort() == 3);
        CHECK(r.getString()->value() == "supl");
    }
    {
        auto p = encodeUpdateNetworkAvailability(1, "default");
        CHECK(p.has_value());
        MnlReader r(*p);
        CHECK(r.getInt() == 1 && r.getInt() == 0x1f6 && r.getInt() == 1 &&
              r.getString()->value() == "default");
    }
    {
        auto p = encodeSetGpsMeasurement(true, true, false);
        CHECK(p.has_value() && p->size() == 20);
        MnlReader r(*p);
        CHECK(r.getInt() == 1 && r.getInt() == 0x259);
        CHECK(r.getInt() == 1 && r.getInt() == 1 && r.getInt() == 0);
    }
    {
        auto p = encodeSetGpsNavigation(true);
        CHECK(p.has_value() && p->size() == 12);
        MnlReader r(*p);
        CHECK(r.getInt() == 1 && r.getInt() == 0x25a && r.getInt() == 1);
    }
    {
        auto p = encodeSetVzwDebug(false);
        CHECK(p.has_value() && p->size() == 12);
        MnlReader r(*p);
        CHECK(r.getInt() == 1 && r.getInt() == 0x25b && r.getInt() == 0);
    }
    {
        auto p = encodeUpdateGnssConfig("SUPL_VER=131072\n");
        CHECK(p.has_value());
        MnlReader r(*p);
        CHECK(r.getInt() == 1 && r.getInt() == 0x25c);
        CHECK(r.getInt() == 16 && r.getString()->value() == "SUPL_VER=131072\n");
    }
    {
        std::vector<std::pair<uint8_t, int16_t>> sources = {
                {1, 1}, {1, 32}, {4, 193}, {4, 200}, {6, 0},
        };
        auto masks = buildBlacklistMasks(sources);
        CHECK(masks[1] == ((uint64_t{1} << 0) | (uint64_t{1} << 31)));
        CHECK(masks[4] == ((uint64_t{1} << 0) | (uint64_t{1} << 7)));
        CHECK(masks[6] == UINT64_MAX);
        auto p = encodeSetBlacklist(masks);
        CHECK(p.has_value() && p->size() == 80);
        MnlReader r(*p);
        CHECK(r.getInt() == 1 && r.getInt() == 0x25d && r.getInt() == 8);
        auto bin = r.getBinaryExact(64);
        CHECK(bin.has_value());
    }
    {
        MnlMeasurementCorrections mc;
        mc.latitudeDegrees = 35.68;
        mc.longitudeDegrees = 139.76;
        mc.altitudeMeters = 40.5;
        mc.horizontalPositionUncertaintyMeters = 3.2;
        mc.verticalPositionUncertaintyMeters = 5.1;
        mc.toaGpsNanosecondsOfWeek = 123456789012ULL;
        mc.hasEnvironmentBearing = true;
        mc.environmentBearingDegrees = 180.0f;
        mc.environmentBearingUncertaintyDegrees = 15.0f;
        MnlSingleSatCorrection sat;
        sat.flags = 0x0f;
        sat.constellation = 1;
        sat.svid = 12;
        sat.carrierFrequencyHz = 1575420000.0f;
        sat.probSatIsLos = 0.85f;
        sat.excessPathLengthMeters = 11.2f;
        sat.excessPathLengthUncertaintyMeters = 2.4f;
        sat.planeLatitudeDegrees = 35.681;
        sat.planeLongitudeDegrees = 139.761;
        sat.planeAltitudeMeters = 55.0;
        sat.planeAzimuthDegrees = 210.5;
        mc.satCorrections.push_back(sat);

        auto p = encodeSetCorrection(mc);
        CHECK(p.has_value() && p->size() == 8 + 4 + kWireMeasurementCorrectionsSize);
        MnlReader r(*p);
        CHECK(r.getInt() == 1 && r.getInt() == 0x25e);
        auto bin = r.getBinaryExact(kWireMeasurementCorrectionsSize);
        CHECK(bin.has_value());
        auto back = deserializeMnlMeasurementCorrections(*bin);
        CHECK(back.has_value());
        CHECK(approx(back->latitudeDegrees, 35.68));
        CHECK(back->satCorrections.size() == 1);
        CHECK(back->satCorrections[0].svid == 12);
        CHECK(approx(back->satCorrections[0].planeAzimuthDegrees, 210.5));
        CHECK(back->hasEnvironmentBearing && back->environmentBearingDegrees == 180.0f);
    }
    {
        std::vector<std::string> apps = {"com.example.a", "com.example.b"};
        auto joined = joinNfwProxyApps(apps);
        CHECK(joined == "com.example.a com.example.b");
        auto p = encodeSetNfwAccess(joined);
        CHECK(p.has_value());
        MnlReader r(*p);
        CHECK(r.getInt() == 1 && r.getInt() == 0x25f);
        CHECK(r.getInt() == static_cast<int32_t>(joined.size()));
        CHECK(r.getString()->value() == joined);
    }
    {
        CHECK(readHeaderOpcode(*encodeRequestPowerStats()) == 0x2bd);
        CHECK(readHeaderOpcode(*encodeRequestPowerCapability()) == 0x2be);
        CHECK(readHeaderOpcode(*encodeRequestAidlCapability()) == 0x2bf);
    }
}

void testAllMnl2HalRoundtrips() {
    auto roundtrip = [](const Mnl2HalMessage& in) -> Mnl2HalMessage {
        auto wire = encodeMnl2HalPacket(in);
        CHECK(wire.has_value());
        auto out = decodeMnl2HalPacket(*wire);
        CHECK(out.has_value());
        CHECK(out->opcode == in.opcode);
        return *out;
    };

    for (auto op : {Mnl2HalOpcode::MnldReboot, Mnl2HalOpcode::RequestWakelock,
                    Mnl2HalOpcode::ReleaseWakelock, Mnl2HalOpcode::RequestUtcTime}) {
        auto out = roundtrip(Mnl2HalMessage{op, MnlEmptyPayload{}});
        CHECK(std::holds_alternative<MnlEmptyPayload>(out.payload));
    }

    {
        MnlLocation loc;
        loc.flags = 0xff;
        loc.latitudeDegrees = 35.6895;
        loc.longitudeDegrees = 139.6917;
        loc.altitudeMeters = 42.25;
        loc.speedMetersPerSec = 3.5f;
        loc.bearingDegrees = 90.0f;
        loc.horizontalAccuracyMeters = 4.2f;
        loc.verticalAccuracyMeters = 6.3f;
        loc.speedAccuracyMetersPerSecond = 0.4f;
        loc.bearingAccuracyDegrees = 2.5f;
        loc.timestampMs = 1765800000000LL;
        loc.elapsedRealtimeFlags = 3;
        loc.elapsedRealtimeTimestampNs = 98765432100ULL;
        loc.elapsedRealtimeTimeUncertaintyNs = 500000ULL;
        auto out = roundtrip(Mnl2HalMessage{Mnl2HalOpcode::Location, loc});
        const auto& got = std::get<MnlLocation>(out.payload);
        CHECK(got.flags == 0xff && approx(got.latitudeDegrees, 35.6895));
        CHECK(approx(got.longitudeDegrees, 139.6917) && approx(got.altitudeMeters, 42.25));
        CHECK(got.speedMetersPerSec == 3.5f && got.bearingDegrees == 90.0f);
        CHECK(got.horizontalAccuracyMeters == 4.2f && got.verticalAccuracyMeters == 6.3f);
        CHECK(got.speedAccuracyMetersPerSecond == 0.4f && got.bearingAccuracyDegrees == 2.5f);
        CHECK(got.timestampMs == 1765800000000LL);
        CHECK(got.elapsedRealtimeFlags == 3 && got.elapsedRealtimeTimestampNs == 98765432100ULL);
        CHECK(got.elapsedRealtimeTimeUncertaintyNs == 500000ULL);
    }

    {
        auto out = roundtrip(Mnl2HalMessage{Mnl2HalOpcode::GpsStatus, uint32_t{3}});
        CHECK(std::get<uint32_t>(out.payload) == 3u);
        auto outCap = roundtrip(Mnl2HalMessage{Mnl2HalOpcode::GpsCapabilities, uint32_t{0x5df}});
        CHECK(std::get<uint32_t>(outCap.payload) == 0x5dfu);
    }

    {
        MnlSvStatus svs;
        svs.svs.push_back(MnlSvInfo{14, 1, 38.5f, 45.0f, 120.0f, 0x0f, 1575420000.0f, 34.2});
        svs.svs.push_back(MnlSvInfo{195, 4, 31.0f, 62.0f, 200.0f, 0x07, 1176450000.0f, 27.8});
        auto out = roundtrip(Mnl2HalMessage{Mnl2HalOpcode::GpsSv, svs});
        const auto& got = std::get<MnlSvStatus>(out.payload);
        CHECK(got.svs.size() == 2);
        CHECK(got.svs[0].svid == 14 && got.svs[0].constellation == 1);
        CHECK(got.svs[0].cN0Dbhz == 38.5f && approx(got.svs[0].basebandCN0DbHz, 34.2));
        CHECK(got.svs[1].svid == 195 && got.svs[1].constellation == 4);
    }

    {
        MnlNmea nmea{1765800001000LL, "$GPGGA,123519,4807.038,N,01131.000,E,1,08,0.9,545.4,M*47\r\n",
                     58};
        auto out = roundtrip(Mnl2HalMessage{Mnl2HalOpcode::Nmea, nmea});
        const auto& got = std::get<MnlNmea>(out.payload);
        CHECK(got.timestampMs == nmea.timestampMs && got.sentence == nmea.sentence &&
              got.declaredLength == 58);
    }

    {
        MnlRawBinaryPayload legacyMeas{std::vector<uint8_t>(kWireLegacyMeasurementsSize, 0x5a)};
        auto out = roundtrip(Mnl2HalMessage{Mnl2HalOpcode::GpsMeasurements, legacyMeas});
        CHECK(std::get<MnlRawBinaryPayload>(out.payload).bytes.size() ==
              kWireLegacyMeasurementsSize);
    }

    {
        MnlNavigationMessage nav{12, 0x0101, 1, 2, 3, {0xaa, 0xbb, 0xcc, 0xdd}};
        auto out2 = roundtrip(Mnl2HalMessage{Mnl2HalOpcode::GnssNavigation, nav});
        const auto& got2 = std::get<MnlNavigationMessage>(out2.payload);
        CHECK(got2.svid == 12 && got2.type == 0x0101 && got2.status == 1 && got2.messageId == 2 &&
              got2.submessageId == 3 && got2.data == nav.data);

        MnlNavigationMessage leg{12, 1, 1, 2, 3, {0x11, 0x22}};
        auto out1 = roundtrip(Mnl2HalMessage{Mnl2HalOpcode::GpsNavigation, leg});
        const auto& got1 = std::get<MnlNavigationMessage>(out1.payload);
        CHECK(got1.svid == 12 && got1.type == 1 && got1.data == leg.data);
    }

    {
        MnlGnssData data;
        MnlMeasurement m;
        m.flags = 0x10201;
        m.svid = 21;
        m.constellation = 1;
        m.timeOffsetNs = 12.5;
        m.state = 0x0008;
        m.receivedSvTimeInNs = 112233445566LL;
        m.receivedSvTimeUncertaintyInNs = 42;
        m.cN0DbHz = 41.2;
        m.pseudorangeRateMps = -250.5;
        m.pseudorangeRateUncertaintyMps = 0.05;
        m.accumulatedDeltaRangeState = 1;
        m.accumulatedDeltaRangeM = 1234.5;
        m.accumulatedDeltaRangeUncertaintyM = 0.01;
        m.carrierFrequencyHz = 1575420000.0f;
        m.carrierCycles = 50000;
        m.carrierPhase = 0.25;
        m.carrierPhaseUncertainty = 0.002;
        m.multipathIndicator = 2;
        m.snrDb = 39.0;
        m.basebandCN0DbHz = 36.7;
        m.fullInterSignalBiasNs = 1.25;
        m.fullInterSignalBiasUncertaintyNs = 0.15;
        m.satelliteInterSignalBiasNs = 0.5;
        m.satelliteInterSignalBiasUncertaintyNs = 0.05;
        m.agcLevelDb = -12.3;
        m.codeType = "C";
        data.measurements.push_back(m);
        data.clock.flags = 0x3f;
        data.clock.leapSecond = 18;
        data.clock.timeNs = 900000000000LL;
        data.clock.timeUncertaintyNs = 125.0;
        data.clock.fullBiasNs = -1300000000000000000LL;
        data.clock.biasNs = 0.5;
        data.clock.biasUncertaintyNs = 15.0;
        data.clock.driftNsps = 2.3;
        data.clock.driftUncertaintyNsps = 12.5;
        data.clock.hwClockDiscontinuityCount = 4;
        data.clock.refConstellation = 1;
        data.clock.refCarrierFrequencyHz = 1575420000.0;
        data.clock.refCodeType = "C";
        data.syncTimestamp = 777777ULL;

        auto out = roundtrip(Mnl2HalMessage{Mnl2HalOpcode::GnssMeasurements, data});
        const auto& got = std::get<MnlGnssData>(out.payload);
        CHECK(got.measurements.size() == 1);
        CHECK(got.measurements[0].svid == 21 && got.measurements[0].codeType == "C");
        CHECK(approx(got.measurements[0].basebandCN0DbHz, 36.7));
        CHECK(approx(got.measurements[0].agcLevelDb, -12.3));
        CHECK(approx(got.measurements[0].snrDb, 39.0));
        CHECK(got.clock.leapSecond == 18 && got.clock.refCodeType == "C");
        CHECK(got.syncTimestamp == 777777ULL);
    }

    {
        MnlDataConnRequest req;
        req.addr[0] = 2;
        req.agpsType = 1;
        auto out = roundtrip(Mnl2HalMessage{Mnl2HalOpcode::RequestDataConn, req});
        const auto& got = std::get<MnlDataConnRequest>(out.payload);
        CHECK(got.addr[0] == 2 && got.agpsType == 1);
    }

    for (auto op : {Mnl2HalOpcode::ReleaseDataConn, Mnl2HalOpcode::RequestSetId,
                    Mnl2HalOpcode::RequestRefLoc, Mnl2HalOpcode::UpdateGnssPowerCapability,
                    Mnl2HalOpcode::UpdateGnssAidlCapability}) {
        auto out = roundtrip(Mnl2HalMessage{op, int32_t{0x3200}});
        CHECK(std::get<int32_t>(out.payload) == 0x3200);
    }

    {
        MnlNiNotification ni{42, 2, 1, "req-1", "client-A", 1, 2};
        auto out = roundtrip(Mnl2HalMessage{Mnl2HalOpcode::RequestNiNotify, ni});
        const auto& got = std::get<MnlNiNotification>(out.payload);
        CHECK(got.sessionId == 42 && got.niType == 2 && got.notifyType == 1 &&
              got.requestorId == "req-1" && got.clientName == "client-A" &&
              got.requestorIdEncoding == 1 && got.clientNameEncoding == 2);
    }

    {
        auto out = roundtrip(Mnl2HalMessage{Mnl2HalOpcode::OutputVzwDebug, std::string("vzw")});
        CHECK(std::get<std::string>(out.payload) == "vzw");
    }

    {
        MnlGnssName name{14, "MTK_MNL_6789_v"};
        auto out = roundtrip(Mnl2HalMessage{Mnl2HalOpcode::UpdateGnssName, name});
        const auto& got = std::get<MnlGnssName>(out.payload);
        CHECK(got.declaredLength == 14 && got.name == "MTK_MNL_6789_v");
    }

    {
        auto out = roundtrip(Mnl2HalMessage{Mnl2HalOpcode::RequestNlp, MnlNlpRequest{true, true}});
        const auto& got = std::get<MnlNlpRequest>(out.payload);
        CHECK(got.independentFromGnss && got.isUserEmergency);
    }

    {
        MnlNfwNotification nfw{"com.carrier.nfw", 10, "custom", 20, "supl-server", 2, true, false};
        auto out = roundtrip(Mnl2HalMessage{Mnl2HalOpcode::NfwAccessNotify, nfw});
        const auto& got = std::get<MnlNfwNotification>(out.payload);
        CHECK(got.proxyAppPackageName == "com.carrier.nfw" && got.protocolStack == 10 &&
              got.otherProtocolStackName == "custom" && got.requestor == 20 &&
              got.requestorId == "supl-server" && got.responseType == 2 && got.inEmergencyMode &&
              !got.isCachedLocation);
    }

    {
        MnlRawBinaryPayload agpsLoc{std::vector<uint8_t>(kWireAgpsLocationSize, 0x33)};
        auto out = roundtrip(Mnl2HalMessage{Mnl2HalOpcode::AgpsLocation, agpsLoc});
        CHECK(std::get<MnlRawBinaryPayload>(out.payload).bytes.size() == kWireAgpsLocationSize);
    }

    {
        MnlPowerStats ps;
        ps.elapsedRealtimeFlags = 3;
        ps.elapsedRealtimeTimestampNs = 123456789000LL;
        ps.elapsedRealtimeTimeUncertaintyNs = 100000LL;
        ps.totalEnergyMilliJoule = 512.75;
        ps.singlebandTrackingModeEnergyMilliJoule = 210.5;
        ps.multibandTrackingModeEnergyMilliJoule = 120.25;
        ps.singlebandAcquisitionModeEnergyMilliJoule = 100.0;
        ps.multibandAcquisitionModeEnergyMilliJoule = 50.0;
        ps.otherModesEnergyMilliJoule = {12.5, 19.5};
        auto out = roundtrip(Mnl2HalMessage{Mnl2HalOpcode::UpdateGnssPowerStats, ps});
        const auto& got = std::get<MnlPowerStats>(out.payload);
        CHECK(got.elapsedRealtimeFlags == 3 && got.elapsedRealtimeTimestampNs == 123456789000LL);
        CHECK(approx(got.totalEnergyMilliJoule, 512.75));
        CHECK(approx(got.multibandAcquisitionModeEnergyMilliJoule, 50.0));
        CHECK(got.otherModesEnergyMilliJoule.size() == 2 &&
              approx(got.otherModesEnergyMilliJoule[0], 12.5) &&
              approx(got.otherModesEnergyMilliJoule[1], 19.5));
    }

    {
        MnlPvtCorrelation pvt;
        MnlPvtEntry e;
        e.satPvtFlags = 7;
        e.posXMeters = 15600000.0;
        e.posYMeters = -11200000.0;
        e.posZMeters = 18500000.0;
        e.posUreMeters = 2.5;
        e.velXMps = 1200.0;
        e.velYMps = -800.0;
        e.velZMps = 2300.0;
        e.velUreRateMps = 0.02;
        e.satHardwareCodeBiasMeters = 1.1;
        e.satTimeCorrectionMeters = -42.5;
        e.satClkDriftMps = 0.001;
        e.ionoDelayMeters = 8.4;
        e.tropoDelayMeters = 2.3;
        e.frequencyOffsetMps = 10.0;
        e.samplingWidthM = 15.0;
        e.samplingStartM = -75.0;
        e.magnitudes = {1000, 16000, 32767, 16000, 1000};
        e.extraFlags = 3;
        pvt.entries.push_back(e);
        pvt.syncTimestamp = 777777ULL;
        auto out = roundtrip(Mnl2HalMessage{Mnl2HalOpcode::UpdateGnssPvtCorrelation, pvt});
        const auto& got = std::get<MnlPvtCorrelation>(out.payload);
        CHECK(got.entries.size() == 1 && got.syncTimestamp == 777777ULL);
        CHECK(got.entries[0].satPvtFlags == 7 && approx(got.entries[0].posXMeters, 15600000.0));
        CHECK(got.entries[0].magnitudes == e.magnitudes && got.entries[0].extraFlags == 3);
    }
}

void testMalformedPacketsRejected() {
    CHECK(!decodeMnl2HalPacket({}).has_value());
    const uint8_t shortHdr[4] = {1, 0, 0, 0};
    CHECK(!decodeMnl2HalPacket(shortHdr).has_value());

    const uint8_t badVer[8] = {2, 0, 0, 0, 1, 0, 0, 0};
    CHECK(!decodeMnl2HalPacket(badVer).has_value());

    const uint8_t badOp[8] = {1, 0, 0, 0, 0x99, 0x09, 0, 0};
    CHECK(!decodeMnl2HalPacket(badOp).has_value());

    std::vector<uint8_t> truncLoc(8 + 4 + 87, 0);
    MnlWriter wLoc(truncLoc);
    CHECK(wLoc.putHeader(Mnl2HalOpcode::Location));
    CHECK(wLoc.putInt(88));
    CHECK(!decodeMnl2HalPacket(truncLoc).has_value());

    std::vector<uint8_t> negLen(12, 0);
    MnlWriter wNeg(negLen);
    CHECK(wNeg.putHeader(Mnl2HalOpcode::Location));
    CHECK(wNeg.putInt(-1));
    CHECK(!decodeMnl2HalPacket(negLen).has_value());

    std::vector<uint8_t> badStrNoNul(17, 0);
    MnlWriter wStr(badStrNoNul);
    CHECK(wStr.putHeader(Mnl2HalOpcode::OutputVzwDebug));
    CHECK(wStr.putByte(1));
    CHECK(wStr.putInt(4));
    const uint8_t nonTerm[4] = {'a', 'b', 'c', 'd'};
    CHECK(wStr.putRawBytes(nonTerm));
    CHECK(!decodeMnl2HalPacket(badStrNoNul).has_value());

    std::vector<uint8_t> badPresence(12, 0);
    MnlWriter wPres(badPresence);
    CHECK(wPres.putHeader(Mnl2HalOpcode::OutputVzwDebug));
    CHECK(wPres.putByte(2));
    CHECK(!decodeMnl2HalPacket(badPresence).has_value());

    std::vector<uint8_t> oversized(kMaxRxDatagramSize + 1, 0);
    oversized[0] = 1;
    oversized[4] = 1;
    CHECK(!decodeMnl2HalPacket(oversized).has_value());
}

void testUnixDgramTransportLoopback() {
    std::string pid = std::to_string(static_cast<long>(getpid()));
    std::string epA = "/tmp/mindone_gnss_a_" + pid;
    std::string epB = "/tmp/mindone_gnss_b_" + pid;

    TransportConfig cfgA;
    cfgA.rxEndpoint = epA;
    cfgA.txEndpoint = epB;
    cfgA.useAbstractNamespace = false;
    cfgA.sendMaxRetries = 5;
    cfgA.sendRetryDelayUs = 1000;

    TransportConfig cfgB;
    cfgB.rxEndpoint = epB;
    cfgB.txEndpoint = epA;
    cfgB.useAbstractNamespace = false;
    cfgB.sendMaxRetries = 5;
    cfgB.sendRetryDelayUs = 1000;

    UnixDgramMnlTransport peerA(cfgA);
    UnixDgramMnlTransport peerB(cfgB);

    std::mutex mu;
    std::condition_variable cv;
    std::vector<std::vector<uint8_t>> rxA;
    std::vector<std::vector<uint8_t>> rxB;

    CHECK(peerA.start([&](std::span<const uint8_t> pkt) {
        std::lock_guard lock(mu);
        rxA.emplace_back(pkt.begin(), pkt.end());
        cv.notify_all();
    }));
    CHECK(peerB.start([&](std::span<const uint8_t> pkt) {
        std::lock_guard lock(mu);
        rxB.emplace_back(pkt.begin(), pkt.end());
        cv.notify_all();
    }));

    auto halStart = encodeGpsStart();
    CHECK(halStart.has_value());
    CHECK(peerA.send(*halStart));

    MnlPowerStats ps;
    ps.totalEnergyMilliJoule = 123.45;
    ps.otherModesEnergyMilliJoule = {7.5};
    auto mnlPower = encodeMnl2HalPacket(Mnl2HalMessage{Mnl2HalOpcode::UpdateGnssPowerStats, ps});
    CHECK(mnlPower.has_value());
    CHECK(peerB.send(*mnlPower));

    {
        std::unique_lock lock(mu);
        CHECK(cv.wait_for(lock, std::chrono::seconds(2),
                          [&] { return rxA.size() == 1 && rxB.size() == 1; }));
    }
    CHECK(rxB[0] == *halStart);
    auto decodedPower = decodeMnl2HalPacket(rxA[0]);
    CHECK(decodedPower.has_value() &&
          decodedPower->opcode == Mnl2HalOpcode::UpdateGnssPowerStats);
    CHECK(approx(std::get<MnlPowerStats>(decodedPower->payload).totalEnergyMilliJoule, 123.45));

    peerA.stop();
    peerA.stop();
    peerB.stop();

    TransportConfig smallCfg;
    smallCfg.rxEndpoint = epA;
    smallCfg.txEndpoint = epB;
    smallCfg.useAbstractNamespace = false;
    smallCfg.maxRxDatagramSize = 64;
    smallCfg.sendMaxRetries = 5;
    smallCfg.sendRetryDelayUs = 1000;
    smallCfg.rxReopenDelayMs = 20;

    TransportConfig senderCfg;
    senderCfg.rxEndpoint = epB;
    senderCfg.txEndpoint = epA;
    senderCfg.useAbstractNamespace = false;
    senderCfg.sendMaxRetries = 5;
    senderCfg.sendRetryDelayUs = 1000;
    senderCfg.rxReopenDelayMs = 20;

    UnixDgramMnlTransport smallRx(smallCfg);
    UnixDgramMnlTransport sender(senderCfg);
    std::atomic<int> receivedSmall{0};
    CHECK(smallRx.start([&](std::span<const uint8_t>) { receivedSmall.fetch_add(1); }));
    CHECK(sender.start([&](std::span<const uint8_t>) {}));

    std::vector<uint8_t> tooBig(128, 0x42);
    CHECK(sender.send(tooBig));
    auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
    while (smallRx.droppedOversizedCount() == 0 && std::chrono::steady_clock::now() < deadline) {
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    CHECK(smallRx.droppedOversizedCount() == 1);
    CHECK(receivedSmall.load() == 0);

    sender.stop();
    smallRx.stop();
}

void testStandbyPowerGatingInvariant() {
    auto transport = std::make_shared<MockTransport>();
    DirectMnlBackend backend(transport);
    CHECK(backend.start());

    auto bootOps = transport->takeSentOpcodes();
    CHECK(bootOps.size() == 1 && bootOps[0] == static_cast<int32_t>(Hal2MnlOpcode::HalReboot));

    std::atomic<int> locCount{0};
    std::atomic<int> svCount{0};
    std::atomic<int> nmeaCount{0};
    std::atomic<int> sysInfoCount{0};
    auto listener = std::make_shared<GnssEventListener>();
    listener->onLocation = [&](const MnlLocation&) { locCount.fetch_add(1); };
    listener->onSvStatus = [&](const MnlSvStatus&) { svCount.fetch_add(1); };
    listener->onNmea = [&](int64_t, std::string_view) { nmeaCount.fetch_add(1); };
    listener->onSystemInfo = [&](int32_t year, std::string_view name) {
        CHECK(year == 2022 && !name.empty());
        sysInfoCount.fetch_add(1);
    };

    CHECK(backend.openSession(listener));
    CHECK(sysInfoCount.load() == 1);
    auto openOps = transport->takeSentOpcodes();
    CHECK(openOps.size() == 2 && openOps[0] == static_cast<int32_t>(Hal2MnlOpcode::GpsInit) &&
          openOps[1] == static_cast<int32_t>(Hal2MnlOpcode::RequestAidlCapability));

    CHECK(backend.setSvStatusEnabled(true));
    CHECK(backend.setNmeaEnabled(true));
    CHECK(transport->takeSentOpcodes().empty());

    MnlSvStatus svs;
    svs.svs.push_back(MnlSvInfo{5, 1, 35.0f, 40.0f, 100.0f, 1, 1575420000.0f, 30.0});
    transport->injectMessage(Mnl2HalMessage{Mnl2HalOpcode::GpsSv, svs});
    CHECK(svCount.load() == 1);

    transport->injectMessage(Mnl2HalMessage{
            Mnl2HalOpcode::Nmea, MnlNmea{1000, "$GPRMC,123519,A,4807.038,N*12\r\n", 31}});
    CHECK(nmeaCount.load() == 1);

    transport->injectMessage(
            Mnl2HalMessage{Mnl2HalOpcode::Nmea, MnlNmea{1001, "INVALID_NO_DOLLAR\r\n", 19}});
    CHECK(nmeaCount.load() == 1);

    MnlLocation loc;
    loc.flags = 1;
    loc.latitudeDegrees = 35.0;
    loc.longitudeDegrees = 139.0;
    transport->injectMessage(Mnl2HalMessage{Mnl2HalOpcode::Location, loc});
    CHECK(locCount.load() == 0);

    transport->injectMessage(Mnl2HalMessage{Mnl2HalOpcode::MnldReboot, MnlEmptyPayload{}});
    auto rebootOps = transport->takeSentOpcodes();
    for (int32_t op : rebootOps) {
        CHECK(op != static_cast<int32_t>(Hal2MnlOpcode::GpsStart));
    }

    CHECK(backend.setSvStatusEnabled(false));
    CHECK(backend.setNmeaEnabled(false));
    CHECK(transport->takeSentOpcodes().empty());

    transport->injectMessage(Mnl2HalMessage{Mnl2HalOpcode::GpsSv, svs});
    CHECK(svCount.load() == 1);

    CHECK(backend.closeSession());
    backend.stop();
}

void testSchedulingTimerAndDecimation() {
    auto transport = std::make_shared<MockTransport>();
    DirectBackendOptions opts;
    opts.scheduleTimerScale = 0.004;
    DirectMnlBackend backend(transport, opts);
    CHECK(backend.start());
    transport->takeSent();

    std::atomic<int> fixes{0};
    auto listener = std::make_shared<GnssEventListener>();
    listener->onLocation = [&](const MnlLocation&) { fixes.fetch_add(1); };
    CHECK(backend.openSession(listener));
    transport->takeSent();

    CHECK(backend.setPositionMode(0, 0, 3000, 0, 0, false));
    CHECK(backend.startLocation());
    transport->takeSent();

    MnlLocation loc;
    loc.flags = 1;
    loc.latitudeDegrees = 35.68;
    loc.longitudeDegrees = 139.76;
    transport->injectMessage(Mnl2HalMessage{Mnl2HalOpcode::Location, loc});
    transport->injectMessage(Mnl2HalMessage{Mnl2HalOpcode::Location, loc});
    transport->injectMessage(Mnl2HalMessage{Mnl2HalOpcode::Location, loc});
    transport->injectMessage(Mnl2HalMessage{Mnl2HalOpcode::Location, loc});
    CHECK(fixes.load() == 2);

    CHECK(backend.setPositionMode(0, 0, 10000, 0, 0, false));
    transport->takeSent();

    transport->injectMessage(Mnl2HalMessage{Mnl2HalOpcode::Location, loc});
    CHECK(fixes.load() == 3);
    auto opsAfterFix = transport->takeSentOpcodes();
    CHECK(opsAfterFix.size() == 1 &&
          opsAfterFix[0] == static_cast<int32_t>(Hal2MnlOpcode::GpsStop));

    CHECK(transport->waitForSentCount(1, std::chrono::milliseconds(500)));
    auto wakeOps = transport->takeSentOpcodes();
    CHECK(wakeOps.size() == 1 && wakeOps[0] == static_cast<int32_t>(Hal2MnlOpcode::GpsStart));

    transport->injectMessage(Mnl2HalMessage{Mnl2HalOpcode::Location, loc});
    CHECK(transport->takeSentOpcodes().size() == 1);
    CHECK(backend.setPositionMode(0, 0, 1000, 0, 0, false));
    auto resumeOps = transport->takeSentOpcodes();
    CHECK(resumeOps.size() == 2 &&
          resumeOps[0] == static_cast<int32_t>(Hal2MnlOpcode::GpsSetPositionMode) &&
          resumeOps[1] == static_cast<int32_t>(Hal2MnlOpcode::GpsStart));

    CHECK(backend.setPositionMode(0, 0, 10000, 0, 0, false));
    transport->takeSent();
    transport->injectMessage(Mnl2HalMessage{Mnl2HalOpcode::Location, loc});
    transport->takeSent();
    CHECK(backend.stopLocation());
    transport->takeSent();
    std::this_thread::sleep_for(std::chrono::milliseconds(80));
    CHECK(transport->takeSentOpcodes().empty());

    backend.stop();
}

void testMnldRebootResyncMeasurementsPowerAndDebug() {
    auto transport = std::make_shared<MockTransport>();
    DirectMnlBackend backend(transport);
    CHECK(backend.start());
    transport->takeSent();

    std::vector<std::string> nfwApps = {"com.nfw.proxy"};
    CHECK(backend.enableNfwLocationAccess(nfwApps));
    std::vector<std::pair<uint8_t, int16_t>> bl = {{1, 5}};
    CHECK(backend.setBlocklist(bl));
    CHECK(backend.setSuplVersion(0x20000));
    CHECK(backend.setServer(1, "supl.google.com", 7275));

    auto gnssListener = std::make_shared<GnssEventListener>();
    CHECK(backend.openSession(gnssListener));
    CHECK(backend.setPositionMode(1, 0, 1000, 0, 0, true));
    CHECK(backend.startLocation());

    std::atomic<int> measCount{0};
    std::atomic<int> pvtMatched{0};
    std::atomic<uint32_t> lastState{0};
    auto measListener = std::make_shared<MeasurementEventListener>();
    measListener->onMeasurement = [&](const MnlGnssData& data, const MnlPvtCorrelation* pvt) {
        measCount.fetch_add(1);
        if (pvt != nullptr) {
            pvtMatched.fetch_add(1);
        }
        if (!data.measurements.empty()) {
            lastState.store(data.measurements[0].state);
        }
    };
    CHECK(backend.setMeasurementListener(measListener, true, true, 1000));

    std::atomic<int> navCount{0};
    auto navListener = std::make_shared<NavigationEventListener>();
    navListener->onNavigationMessage = [&](const MnlNavigationMessage&) { navCount.fetch_add(1); };
    CHECK(backend.setNavigationListener(navListener));

    std::atomic<int32_t> powerCaps{-1};
    std::atomic<int> powerStatsCount{0};
    double totalMj = 0.0;
    auto powerListener = std::make_shared<PowerEventListener>();
    powerListener->onPowerCapabilities = [&](int32_t caps) { powerCaps.store(caps); };
    powerListener->onPowerStats = [&](const MnlPowerStats& stats) {
        totalMj = stats.totalEnergyMilliJoule;
        powerStatsCount.fetch_add(1);
    };
    CHECK(backend.setPowerListener(powerListener));
    transport->takeSent();

    transport->injectMessage(Mnl2HalMessage{Mnl2HalOpcode::MnldReboot, MnlEmptyPayload{}});
    CHECK(backend.mnldRebootCount() == 1);
    auto ops = transport->takeSentOpcodes();
    auto hasOp = [&](Hal2MnlOpcode op) {
        for (int32_t x : ops) {
            if (x == static_cast<int32_t>(op)) {
                return true;
            }
        }
        return false;
    };
    CHECK(hasOp(Hal2MnlOpcode::SetNfwAccess));
    CHECK(hasOp(Hal2MnlOpcode::SetBlacklist));
    CHECK(hasOp(Hal2MnlOpcode::UpdateGnssConfig));
    CHECK(hasOp(Hal2MnlOpcode::SetServer));
    CHECK(hasOp(Hal2MnlOpcode::GpsInit));
    CHECK(hasOp(Hal2MnlOpcode::RequestAidlCapability));
    CHECK(hasOp(Hal2MnlOpcode::GpsSetPositionMode));
    CHECK(hasOp(Hal2MnlOpcode::GpsStart));
    CHECK(hasOp(Hal2MnlOpcode::SetGpsMeasurement));
    CHECK(hasOp(Hal2MnlOpcode::SetGpsNavigation));
    CHECK(hasOp(Hal2MnlOpcode::RequestPowerCapability));

    MnlPvtCorrelation pvt;
    MnlPvtEntry pe;
    pe.satPvtFlags = 1;
    pe.posXMeters = 20000000.0;
    pe.magnitudes = {500, 32767, 500};
    pvt.entries.push_back(pe);
    pvt.syncTimestamp = 123456ULL;
    transport->injectMessage(Mnl2HalMessage{Mnl2HalOpcode::UpdateGnssPvtCorrelation, pvt});

    MnlGnssData gd;
    MnlMeasurement m;
    m.svid = 7;
    m.constellation = 1;
    m.state = 0x0088;
    gd.measurements.push_back(m);
    gd.clock.timeUncertaintyNs = 350.0;
    gd.clock.driftUncertaintyNsps = 18.0;
    gd.syncTimestamp = 123456ULL;
    transport->injectMessage(Mnl2HalMessage{Mnl2HalOpcode::GnssMeasurements, gd});
    CHECK(measCount.load() == 1 && pvtMatched.load() == 1);
    CHECK((lastState.load() & 0xc000u) == 0xc000u);

    gd.syncTimestamp = 999999ULL;
    transport->injectMessage(Mnl2HalMessage{Mnl2HalOpcode::GnssMeasurements, gd});
    CHECK(measCount.load() == 2 && pvtMatched.load() == 1);

    transport->injectMessage(Mnl2HalMessage{
            Mnl2HalOpcode::GnssNavigation, MnlNavigationMessage{7, 0x0101, 1, 1, 1, {0x01, 0x02}}});
    CHECK(navCount.load() == 1);

    transport->injectMessage(
            Mnl2HalMessage{Mnl2HalOpcode::UpdateGnssPowerCapability, int32_t{0xff}});
    CHECK(powerCaps.load() == 0x3f);

    CHECK(backend.requestPowerStats());
    auto psOps = transport->takeSentOpcodes();
    CHECK(psOps.size() == 1 && psOps[0] == static_cast<int32_t>(Hal2MnlOpcode::RequestPowerStats));

    MnlPowerStats ps;
    ps.elapsedRealtimeFlags = 1;
    ps.elapsedRealtimeTimestampNs = 555555555LL;
    ps.totalEnergyMilliJoule = 888.25;
    ps.otherModesEnergyMilliJoule = {1.5, 2.5, 3.5};
    transport->injectMessage(Mnl2HalMessage{Mnl2HalOpcode::UpdateGnssPowerStats, ps});
    CHECK(powerStatsCount.load() == 1 && approx(totalMj, 888.25));

    MnlLocation loc;
    loc.flags = 1;
    loc.latitudeDegrees = 35.6895;
    loc.longitudeDegrees = 139.6917;
    transport->injectMessage(Mnl2HalMessage{Mnl2HalOpcode::Location, loc});
    MnlSvStatus svs;
    svs.svs.push_back(MnlSvInfo{7, 1, 40.0f, 50.0f, 180.0f, 1, 1575420000.0f, 36.0});
    transport->injectMessage(Mnl2HalMessage{Mnl2HalOpcode::GpsSv, svs});
    auto dbg = backend.getDebugSnapshot();
    CHECK(dbg.position.valid && approx(dbg.position.latitudeDegrees, 35.6895));
    CHECK(approx(dbg.time.timeUncertaintyNs, 350.0));
    CHECK(approx(dbg.time.frequencyUncertaintyNsPerSec, 18.0));
    CHECK(dbg.satellites.size() == 1 && dbg.satellites[0].svid == 7 &&
          dbg.satellites[0].hasEphemeris);

    const uint8_t garbage[10] = {9, 9, 9, 9, 9, 9, 9, 9, 9, 9};
    transport->inject(garbage);
    CHECK(backend.malformedPacketCount() == 1);

    backend.stop();
}

void testAllExtensionsAndCallbacks() {
    auto transport = std::make_shared<MockTransport>();
    DirectMnlBackend backend(transport);
    CHECK(backend.start());
    transport->takeSent();

    std::atomic<int> statusVal{0};
    std::atomic<uint32_t> gpsCapsVal{0};
    std::atomic<int32_t> aidlCapsVal{0};
    std::atomic<int> wakeAcq{0};
    std::atomic<int> wakeRel{0};
    std::atomic<int> reqTime{0};
    std::atomic<int> reqLoc{0};
    std::string updatedName;
    auto gnss = std::make_shared<GnssEventListener>();
    gnss->onStatus = [&](uint32_t s) { statusVal.store(static_cast<int>(s)); };
    gnss->onCapabilities = [&](uint32_t g, int32_t a) {
        gpsCapsVal.store(g);
        aidlCapsVal.store(a);
    };
    gnss->onAcquireWakelock = [&]() { wakeAcq.fetch_add(1); };
    gnss->onReleaseWakelock = [&]() { wakeRel.fetch_add(1); };
    gnss->onRequestTime = [&]() { reqTime.fetch_add(1); };
    gnss->onRequestLocation = [&](bool ind, bool emg) {
        if (ind && emg) {
            reqLoc.fetch_add(1);
        }
    };
    gnss->onSystemInfo = [&](int32_t, std::string_view name) { updatedName = std::string(name); };
    CHECK(backend.openSession(gnss));
    transport->takeSent();

    transport->injectMessage(Mnl2HalMessage{Mnl2HalOpcode::GpsStatus, uint32_t{3}});
    transport->injectMessage(Mnl2HalMessage{Mnl2HalOpcode::GpsCapabilities, uint32_t{0x5df}});
    transport->injectMessage(
            Mnl2HalMessage{Mnl2HalOpcode::UpdateGnssAidlCapability, int32_t{0x3200}});
    transport->injectMessage(Mnl2HalMessage{Mnl2HalOpcode::RequestWakelock, MnlEmptyPayload{}});
    transport->injectMessage(Mnl2HalMessage{Mnl2HalOpcode::ReleaseWakelock, MnlEmptyPayload{}});
    transport->injectMessage(Mnl2HalMessage{Mnl2HalOpcode::RequestUtcTime, MnlEmptyPayload{}});
    transport->injectMessage(
            Mnl2HalMessage{Mnl2HalOpcode::RequestNlp, MnlNlpRequest{true, true}});
    transport->injectMessage(
            Mnl2HalMessage{Mnl2HalOpcode::UpdateGnssName, MnlGnssName{11, "MindOne_MNL"}});
    CHECK(statusVal.load() == 3);
    CHECK(gpsCapsVal.load() == 0x5dfu && aidlCapsVal.load() == 0x3200);
    CHECK(wakeAcq.load() == 1 && wakeRel.load() == 1 && reqTime.load() == 1 && reqLoc.load() == 1);
    CHECK(updatedName == "MindOne_MNL");

    CHECK(backend.injectTime(1700000000000LL, 50000LL, 20));
    CHECK(backend.injectLocation(35.68, 139.76, 8.0f));
    CHECK(backend.deleteAidingData(0x0001));
    CHECK(backend.setSuplMode(1));
    CHECK(backend.setLppProfile(3));
    CHECK(backend.setGlonassPositioningProtocol(5));
    CHECK(backend.setEmergencySuplPdn(true));
    CHECK(backend.setEsExtensionSec(120));
    MnlMeasurementCorrections mc;
    mc.latitudeDegrees = 35.68;
    mc.longitudeDegrees = 139.76;
    CHECK(backend.setMeasurementCorrections(mc));
    auto ops = transport->takeSentOpcodes();
    CHECK(ops.size() == 9);

    std::atomic<int> agnssReq{0};
    std::atomic<int> agnssRel{0};
    auto agnss = std::make_shared<AGnssEventListener>();
    agnss->onDataConnRequest = [&](int32_t t) { agnssReq.store(t); };
    agnss->onDataConnRelease = [&](int32_t t) { agnssRel.store(t); };
    backend.setAGnssListener(agnss);
    MnlDataConnRequest dcr;
    dcr.agpsType = 1;
    transport->injectMessage(Mnl2HalMessage{Mnl2HalOpcode::RequestDataConn, dcr});
    transport->injectMessage(Mnl2HalMessage{Mnl2HalOpcode::ReleaseDataConn, int32_t{1}});
    CHECK(agnssReq.load() == 1 && agnssRel.load() == 1);
    CHECK(backend.dataConnOpen(100, "supl", 3));
    CHECK(backend.dataConnClosed());
    CHECK(backend.dataConnFailed());

    std::atomic<uint32_t> setIdFlags{0};
    std::atomic<int> refLocCount{0};
    auto ril = std::make_shared<AGnssRilEventListener>();
    ril->onRequestSetId = [&](uint32_t f) { setIdFlags.store(f); };
    ril->onRequestRefLoc = [&]() { refLocCount.fetch_add(1); };
    backend.setAGnssRilListener(ril);
    transport->injectMessage(Mnl2HalMessage{Mnl2HalOpcode::RequestSetId, int32_t{3}});
    transport->injectMessage(Mnl2HalMessage{Mnl2HalOpcode::RequestRefLoc, int32_t{1}});
    CHECK(setIdFlags.load() == 3u && refLocCount.load() == 1);
    CHECK(backend.setRefLocation(1, 440, 10, 100, 200));
    CHECK(backend.setSetId(1, "440100000000001"));
    CHECK(backend.updateNetworkState(100, true, 3, "supl"));
    CHECK(backend.updateNetworkAvailability(1, "supl"));

    std::atomic<int> niSession{0};
    auto ni = std::make_shared<NiEventListener>();
    ni->onNiNotify = [&](const MnlNiNotification& n) { niSession.store(n.sessionId); };
    backend.setNiListener(ni);
    transport->injectMessage(Mnl2HalMessage{
            Mnl2HalOpcode::RequestNiNotify, MnlNiNotification{99, 1, 2, "id", "cli", 0, 0}});
    CHECK(niSession.load() == 99);
    const uint8_t niBytes[3] = {1, 2, 3};
    CHECK(backend.injectNiMessage(niBytes));
    CHECK(backend.respondNi(99, 1));

    std::string nfwPkg;
    auto vis = std::make_shared<VisibilityEventListener>();
    vis->onNfwNotify = [&](const MnlNfwNotification& n) { nfwPkg = n.proxyAppPackageName; };
    backend.setVisibilityListener(vis);
    transport->injectMessage(Mnl2HalMessage{
            Mnl2HalOpcode::NfwAccessNotify,
            MnlNfwNotification{"com.test.nfw", 1, "", 0, "req", 2, false, false}});
    CHECK(nfwPkg == "com.test.nfw");

    CHECK(backend.closeSession());
    backend.stop();
}

void testGpsStartStopConcurrencyInvariant() {
    auto transport = std::make_shared<MockTransport>();
    DirectBackendOptions opts;
    opts.scheduleTimerScale = 0.0004;
    DirectMnlBackend backend(transport, opts);
    CHECK(backend.start());
    transport->takeSent();

    auto listener = std::make_shared<GnssEventListener>();
    CHECK(backend.openSession(listener));
    transport->takeSent();

    transport->setOnSendHook([](int32_t op) {
        if (op == static_cast<int32_t>(Hal2MnlOpcode::GpsStart) ||
            op == static_cast<int32_t>(Hal2MnlOpcode::GpsStop)) {
            std::this_thread::sleep_for(std::chrono::microseconds(250));
        }
    });

    MnlLocation loc;
    loc.flags = 1;
    loc.latitudeDegrees = 35.68;
    loc.longitudeDegrees = 139.76;

    for (int iter = 0; iter < 20; ++iter) {
        CHECK(backend.setPositionMode(0, 0, 10000, 0, 0, false));
        CHECK(backend.startLocation());
        transport->takeSent();

        std::thread rxThread([&] {
            transport->injectMessage(Mnl2HalMessage{Mnl2HalOpcode::Location, loc});
        });
        std::this_thread::sleep_for(std::chrono::milliseconds(2 + (iter % 3)));
        std::thread stopThread([&] { CHECK(backend.stopLocation()); });
        rxThread.join();
        stopThread.join();

        std::this_thread::sleep_for(std::chrono::milliseconds(8));
        auto ops = transport->takeSentOpcodes();
        int32_t lastStartOrStop = -1;
        for (int32_t op : ops) {
            if (op == static_cast<int32_t>(Hal2MnlOpcode::GpsStart) ||
                op == static_cast<int32_t>(Hal2MnlOpcode::GpsStop)) {
                lastStartOrStop = op;
            }
        }
        CHECK(lastStartOrStop == static_cast<int32_t>(Hal2MnlOpcode::GpsStop));
    }

    transport->setOnSendHook(nullptr);
    CHECK(backend.closeSession());
    backend.stop();
}

void testStartLifecycleRollbackAndInitialDispatch() {
    TransportConfig defaults;
    CHECK(defaults.sendMaxRetries * defaults.sendRetryDelayUs >= 1000000);
    CHECK(defaults.rxReopenDelayMs == 500);

    auto transport = std::make_shared<MockTransport>();
    transport->setFailStart(true);
    DirectMnlBackend backend(transport);
    CHECK(!backend.start());
    CHECK(!backend.isRunning());

    transport->setFailStart(false);
    transport->setInjectOnStart(Mnl2HalMessage{Mnl2HalOpcode::MnldReboot, MnlEmptyPayload{}});
    std::atomic<int> startedOk{0};
    std::vector<std::thread> racers;
    for (int i = 0; i < 4; ++i) {
        racers.emplace_back([&] {
            if (backend.start()) {
                startedOk.fetch_add(1);
            }
        });
    }
    for (auto& t : racers) {
        t.join();
    }
    CHECK(startedOk.load() == 4);
    CHECK(backend.isRunning());
    CHECK(transport->startCallCount() == 2);
    CHECK(backend.mnldRebootCount() == 1);

    std::atomic<int> sysInfoCount{0};
    auto listener = std::make_shared<GnssEventListener>();
    listener->onSystemInfo = [&](int32_t, std::string_view) { sysInfoCount.fetch_add(1); };
    DirectMnlBackend::InitialSessionInfo initInfo{};
    CHECK(backend.openSessionNoCallbacks(listener, &initInfo));
    CHECK(sysInfoCount.load() == 0);
    backend.dispatchInitialSessionInfo(listener, initInfo);
    CHECK(sysInfoCount.load() == 1);

    CHECK(backend.closeSession());
    backend.stop();
}

void testEarlyBootDeferredGpsInitReplayOnMnldReboot() {
    auto transport = std::make_shared<MockTransport>();
    DirectMnlBackend backend(transport);
    CHECK(backend.start());
    (void)transport->takeSentOpcodes();

    transport->setFailSends(true);
    auto listener = std::make_shared<GnssEventListener>();
    DirectMnlBackend::InitialSessionInfo initInfo{};
    CHECK(backend.openSessionNoCallbacks(listener, &initInfo));
    CHECK(transport->takeSentOpcodes().empty());

    transport->setFailSends(false);
    transport->injectMessage(Mnl2HalMessage{Mnl2HalOpcode::MnldReboot, MnlEmptyPayload{}});
    auto ops = transport->takeSentOpcodes();
    CHECK(ops.size() >= 2);
    CHECK(ops[0] == static_cast<int32_t>(Hal2MnlOpcode::GpsInit));
    CHECK(ops[1] == static_cast<int32_t>(Hal2MnlOpcode::RequestAidlCapability));

    CHECK(backend.closeSession());
    backend.stop();
}

void testFullTrackingSuppressesDutyCycleAndCachesPowerCaps() {
    auto transport = std::make_shared<MockTransport>();
    DirectBackendOptions opts;
    opts.scheduleTimerScale = 0.001;
    DirectMnlBackend backend(transport, opts);
    CHECK(backend.start());
    (void)transport->takeSentOpcodes();

    auto listener = std::make_shared<GnssEventListener>();
    CHECK(backend.openSession(listener));
    (void)transport->takeSentOpcodes();

    transport->injectMessage(Mnl2HalMessage{Mnl2HalOpcode::UpdateGnssPowerCapability, int32_t{0x3f}});

    std::optional<int32_t> cachedCaps;
    auto powerListener = std::make_shared<PowerEventListener>();
    CHECK(backend.setPowerListener(powerListener, &cachedCaps));
    CHECK(cachedCaps.has_value() && *cachedCaps == 0x3f);

    CHECK(backend.setPositionMode(0, 0, 15000, 0, 0, false));
    CHECK(backend.startLocation());
    (void)transport->takeSentOpcodes();

    MnlLocation loc;
    loc.flags = 1;
    loc.latitudeDegrees = 35.68;
    loc.longitudeDegrees = 139.76;
    transport->injectMessage(Mnl2HalMessage{Mnl2HalOpcode::Location, loc});
    auto pauseOps = transport->takeSentOpcodes();
    bool sawPauseStop = false;
    for (int32_t op : pauseOps) {
        if (op == static_cast<int32_t>(Hal2MnlOpcode::GpsStop)) {
            sawPauseStop = true;
        }
    }
    CHECK(sawPauseStop);

    auto measListener = std::make_shared<MeasurementEventListener>();
    CHECK(backend.setMeasurementListener(measListener, true, false, 1000));
    auto wakeOps = transport->takeSentOpcodes();
    bool sawWakeStart = false;
    for (int32_t op : wakeOps) {
        if (op == static_cast<int32_t>(Hal2MnlOpcode::GpsStart)) {
            sawWakeStart = true;
        }
    }
    CHECK(sawWakeStart);

    transport->injectMessage(Mnl2HalMessage{Mnl2HalOpcode::Location, loc});
    auto ops = transport->takeSentOpcodes();
    bool sawGpsStop = false;
    for (int32_t op : ops) {
        if (op == static_cast<int32_t>(Hal2MnlOpcode::GpsStop)) {
            sawGpsStop = true;
        }
    }
    CHECK(!sawGpsStop);

    CHECK(backend.closeMeasurement());
    CHECK(backend.stopLocation());
    CHECK(backend.closeSession());
    backend.stop();
}

}

int main() {
    testWriterReaderPrimitives();
    testAllHal2MnlGoldenBytes();
    testAllMnl2HalRoundtrips();
    testMalformedPacketsRejected();
    testUnixDgramTransportLoopback();
    testStandbyPowerGatingInvariant();
    testSchedulingTimerAndDecimation();
    testMnldRebootResyncMeasurementsPowerAndDebug();
    testAllExtensionsAndCallbacks();
    testGpsStartStopConcurrencyInvariant();
    testStartLifecycleRollbackAndInitialDispatch();
    testEarlyBootDeferredGpsInitReplayOnMnldReboot();
    testFullTrackingSuppressesDutyCycleAndCachesPowerCaps();
    std::printf("ALL mnl_direct_test CHECKS PASSED\n");
    return 0;
}
