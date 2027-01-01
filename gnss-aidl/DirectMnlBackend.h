/*
 * SPDX-FileCopyrightText: 2026 The LineageOS Project
 * SPDX-License-Identifier: Apache-2.0
 */

#pragma once

#include <array>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

#include "MeasurementInterval.h"
#include "MnlCodec.h"
#include "MnlTransport.h"

namespace mindone::gnss {

struct DirectBackendOptions {
    double scheduleTimerScale = 1.0;
    int32_t yearOfHw = 2022;
    std::string defaultGnssName = "MTK_MNLD_default,MNL_VER_default";
    bool sendHalRebootOnStart = true;
};

struct DebugPositionSnapshot {
    bool valid = false;
    double latitudeDegrees = 0.0;
    double longitudeDegrees = 0.0;
    double altitudeMeters = 0.0;
    float speedMetersPerSec = 0.0f;
    float bearingDegrees = 0.0f;
    double horizontalAccuracyMeters = 0.0;
    double verticalAccuracyMeters = 0.0;
    double speedAccuracyMetersPerSecond = 0.0;
    double bearingAccuracyDegrees = 0.0;
    float ageSeconds = 0.0f;
};

struct DebugTimeSnapshot {
    int64_t timeEstimateMs = 0;
    float timeUncertaintyNs = 1000000.0f;
    float frequencyUncertaintyNsPerSec = 50000.0f;
};

struct DebugSatelliteSnapshot {
    int16_t svid = 0;
    uint8_t constellation = 0;
    bool hasEphemeris = false;
    bool hasAlmanac = false;
};

struct DebugDataSnapshot {
    DebugPositionSnapshot position;
    DebugTimeSnapshot time;
    std::vector<DebugSatelliteSnapshot> satellites;
};

struct GnssEventListener {
    std::function<void(const mnl::MnlLocation&)> onLocation;
    std::function<void(uint32_t)> onStatus;
    std::function<void(const mnl::MnlSvStatus&)> onSvStatus;
    std::function<void(int64_t, std::string_view)> onNmea;
    std::function<void(uint32_t, int32_t)> onCapabilities;
    std::function<void(int32_t, std::string_view)> onSystemInfo;
    std::function<void()> onAcquireWakelock;
    std::function<void()> onReleaseWakelock;
    std::function<void()> onRequestTime;
    std::function<void(bool, bool)> onRequestLocation;
};

struct AGnssEventListener {
    std::function<void(int32_t)> onDataConnRequest;
    std::function<void(int32_t)> onDataConnRelease;
};

struct AGnssRilEventListener {
    std::function<void(uint32_t)> onRequestSetId;
    std::function<void()> onRequestRefLoc;
};

struct MeasurementEventListener {
    std::function<void(const mnl::MnlGnssData&, const mnl::MnlPvtCorrelation*)> onMeasurement;
};

struct NavigationEventListener {
    std::function<void(const mnl::MnlNavigationMessage&)> onNavigationMessage;
};

struct VisibilityEventListener {
    std::function<void(const mnl::MnlNfwNotification&)> onNfwNotify;
    std::function<bool()> isInEmergencySession;
};

struct PowerEventListener {
    std::function<void(int32_t)> onPowerCapabilities;
    std::function<void(const mnl::MnlPowerStats&)> onPowerStats;
};

struct NiEventListener {
    std::function<void(const mnl::MnlNiNotification&)> onNiNotify;
};

class DirectMnlBackend {
  public:
    explicit DirectMnlBackend(std::shared_ptr<mnl::IMnlTransport> transport,
                              DirectBackendOptions options = {});
    ~DirectMnlBackend();

    DirectMnlBackend(const DirectMnlBackend&) = delete;
    DirectMnlBackend& operator=(const DirectMnlBackend&) = delete;

    bool start();
    void stop();
    bool isRunning() const;

    static bool isDispatching();
    static bool isValidNmeaSentence(std::string_view nmea);
    static int64_t bootTimeNs();

    struct InitialSessionInfo {
        int32_t yearOfHw = 0;
        std::string gnssName;
        bool hasGpsCaps = false;
        uint32_t gpsCaps = 0;
        int32_t aidlCaps = 0;
    };

    bool openSession(std::shared_ptr<GnssEventListener> listener);
    bool openSessionNoCallbacks(std::shared_ptr<GnssEventListener> listener,
                                InitialSessionInfo* outInfo);
    void dispatchInitialSessionInfo(const std::shared_ptr<GnssEventListener>& listener,
                                    const InitialSessionInfo& info);
    bool closeSession();

    bool startLocation();
    bool stopLocation();
    bool setSvStatusEnabled(bool enabled);
    bool setNmeaEnabled(bool enabled);

    bool injectTime(int64_t timeMs, int64_t referenceMs, int32_t uncertaintyMs);
    bool injectLocation(double latitudeDegrees, double longitudeDegrees, float accuracyMeters);
    bool deleteAidingData(uint16_t flags);
    bool setPositionMode(int32_t mode, int32_t recurrence, int32_t minIntervalMs,
                         int32_t preferredAccuracyMeters, int32_t preferredTimeMs,
                         bool lowPowerMode);

    void setAGnssListener(std::shared_ptr<AGnssEventListener> listener);
    void clearAGnssListener();
    bool dataConnOpen(int64_t networkHandle, std::string_view apn, int32_t apnIpType);
    bool dataConnClosed();
    bool dataConnFailed();
    bool setServer(int32_t type, std::string_view hostname, int32_t port);

    void setAGnssRilListener(std::shared_ptr<AGnssRilEventListener> listener);
    void clearAGnssRilListener();
    bool setRefLocation(int32_t type, int32_t mcc, int32_t mnc, int32_t lac, int32_t cid);
    bool setSetId(int32_t type, std::string_view id);
    bool updateNetworkState(int64_t networkHandle, bool isConnected, uint16_t capabilities,
                            std::string_view apn);
    bool updateNetworkAvailability(int32_t available, std::string_view apn);

    void setNiListener(std::shared_ptr<NiEventListener> listener);
    void clearNiListener();
    bool injectNiMessage(std::span<const uint8_t> message);
    bool respondNi(int32_t notifId, int32_t userResponse);

    bool setMeasurementListener(std::shared_ptr<MeasurementEventListener> listener,
                                bool enableFullTracking, bool enableCorrVecOutputs,
                                int32_t intervalMs);
    bool closeMeasurement();

    bool setNavigationListener(std::shared_ptr<NavigationEventListener> listener);
    bool closeNavigation();

    bool setSuplVersion(int32_t version);
    bool setSuplMode(int32_t mode);
    bool setLppProfile(int32_t profile);
    bool setGlonassPositioningProtocol(int32_t protocol);
    bool setEmergencySuplPdn(bool enable);
    bool setEsExtensionSec(int32_t seconds);
    bool setBlocklist(std::span<const std::pair<uint8_t, int16_t>> sources);

    bool setMeasurementCorrections(const mnl::MnlMeasurementCorrections& corrections);

    void setVisibilityListener(std::shared_ptr<VisibilityEventListener> listener);
    void clearVisibilityListener();
    bool enableNfwLocationAccess(std::span<const std::string> proxyApps);

    bool setPowerListener(std::shared_ptr<PowerEventListener> listener,
                          std::optional<int32_t>* outCachedCaps = nullptr);
    void clearPowerListener();
    bool requestPowerStats();

    DebugDataSnapshot getDebugSnapshot() const;

    uint64_t malformedPacketCount() const {
        return malformedPackets_.load(std::memory_order_relaxed);
    }
    uint64_t mnldRebootCount() const { return mnldReboots_.load(std::memory_order_relaxed); }

  private:
    struct PositionModeState {
        int32_t mode = 0;
        int32_t recurrence = 0;
        int32_t minIntervalMs = 1000;
        int32_t preferredAccuracyMeters = 0;
        int32_t preferredTimeMs = 0;
        bool lowPowerMode = false;
    };

    struct ServerState {
        int32_t type = 0;
        std::string hostname;
        int32_t port = 0;
    };

    void handlePacket(std::span<const uint8_t> datagram);
    void handleMnldReboot();
    void handleLocation(const mnl::MnlLocation& location);
    void handleStatus(uint32_t status);
    void handleSvStatus(const mnl::MnlSvStatus& status);
    void handleNmea(const mnl::MnlNmea& nmea);
    void handleCapabilities(uint32_t rawCaps);
    void handleAidlCapabilities(int32_t aidlCaps);
    void handleGnssName(const mnl::MnlGnssName& name);
    void handleMeasurements(mnl::MnlGnssData data);
    void handlePvtCorrelation(mnl::MnlPvtCorrelation pvt);
    void handleNavigation(const mnl::MnlNavigationMessage& nav);
    void handlePowerCapability(int32_t capabilities);
    void handlePowerStats(const mnl::MnlPowerStats& stats);

    bool sendEncoded(const std::optional<std::vector<uint8_t>>& packet);
    bool sendConfigUpdate(const std::string& key, const std::string& formattedLine);
    void releaseWakelockIfHeld();

    void startTimerThread();
    void stopTimerThread();
    void armScheduleTimerLocked(std::chrono::milliseconds delay, uint64_t sessionGen);
    void cancelScheduleTimerLocked();
    void timerLoop();

    template <typename Listener, typename Fn>
    void dispatch(const std::shared_ptr<Listener>& listener, Fn&& fn);
    void waitForCallbacksDrainedLocked(std::unique_lock<std::mutex>& lock);

    std::shared_ptr<mnl::IMnlTransport> transport_;
    DirectBackendOptions options_;

    std::mutex lifecycleMutex_;
    std::mutex cmdMutex_;
    mutable std::mutex stateMutex_;
    std::condition_variable callbacksDrained_;
    size_t callbacksInFlight_ = 0;
    static thread_local size_t sDispatchDepth_;

    bool started_ = false;
    bool sessionOpen_ = false;
    bool locationActive_ = false;
    bool svStatusEnabled_ = false;
    bool nmeaEnabled_ = false;
    bool dutyCyclePaused_ = false;
    bool wakelockHeld_ = false;
    uint64_t sessionGen_ = 0;

    float reportIntervalSec_ = 1.0f;
    int32_t positionIntervalMs_ = 1000;
    int32_t fixDecimationCounter_ = 0;
    int32_t fixDecimationModulus_ = 1;
    std::optional<PositionModeState> cachedPositionMode_;

    bool measActive_ = false;
    bool measFullTracking_ = false;
    bool measCorrVec_ = false;
    MeasurementThrottle measurementThrottle_{kMinMeasurementIntervalMs};
    std::optional<mnl::MnlPvtCorrelation> cachedPvt_;

    bool navActive_ = false;

    uint32_t rawGpsCaps_ = 0;
    int32_t rawAidlCaps_ = 0;
    bool hasGpsCaps_ = false;
    std::string gnssName_;

    std::optional<ServerState> cachedServer_;
    std::map<std::string, std::string> cachedConfigs_;
    std::optional<std::array<uint64_t, mnl::kMaxBlacklistConstellations>> cachedBlacklist_;
    std::optional<std::string> cachedNfwApps_;
    std::optional<int32_t> cachedPowerCapabilities_;

    std::shared_ptr<GnssEventListener> gnssListener_;
    std::shared_ptr<AGnssEventListener> agnssListener_;
    std::shared_ptr<AGnssRilEventListener> agnssRilListener_;
    std::shared_ptr<MeasurementEventListener> measurementListener_;
    std::shared_ptr<NavigationEventListener> navigationListener_;
    std::shared_ptr<VisibilityEventListener> visibilityListener_;
    std::shared_ptr<PowerEventListener> powerListener_;
    std::shared_ptr<NiEventListener> niListener_;

    mutable std::mutex debugMutex_;
    DebugPositionSnapshot debugPos_;
    std::optional<std::chrono::steady_clock::time_point> debugPosUpdatedAt_;
    float debugTimeUncNs_ = 0.0f;
    float debugFreqUncNsps_ = 0.0f;
    std::vector<DebugSatelliteSnapshot> debugSats_;

    std::mutex timerMutex_;
    std::condition_variable timerCv_;
    std::thread timerThread_;
    bool timerStop_ = false;
    bool timerArmed_ = false;
    uint64_t timerGeneration_ = 0;
    uint64_t timerSessionGen_ = 0;
    std::chrono::steady_clock::time_point timerDeadline_{};
#if defined(__linux__)
    int timerFd_ = -1;
    int timerWakeFd_ = -1;
#endif

    std::atomic<uint64_t> malformedPackets_{0};
    std::atomic<uint64_t> mnldReboots_{0};
};

}
