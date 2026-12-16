/*
 * SPDX-FileCopyrightText: 2026 The LineageOS Project
 * SPDX-License-Identifier: Apache-2.0
 */

#pragma once

#include <aidl/android/hardware/gnss/BnAGnss.h>
#include <aidl/android/hardware/gnss/BnAGnssRil.h>
#include <aidl/android/hardware/gnss/BnGnss.h>
#include <aidl/android/hardware/gnss/BnGnssConfiguration.h>
#include <aidl/android/hardware/gnss/BnGnssDebug.h>
#include <aidl/android/hardware/gnss/BnGnssMeasurementInterface.h>
#include <aidl/android/hardware/gnss/BnGnssNavigationMessageInterface.h>
#include <aidl/android/hardware/gnss/BnGnssPowerIndication.h>
#include <aidl/android/hardware/gnss/CorrelationVector.h>
#include <aidl/android/hardware/gnss/GnssPowerStats.h>
#include <aidl/android/hardware/gnss/IAGnssCallback.h>
#include <aidl/android/hardware/gnss/IAGnssRilCallback.h>
#include <aidl/android/hardware/gnss/IGnssCallback.h>
#include <aidl/android/hardware/gnss/IGnssMeasurementCallback.h>
#include <aidl/android/hardware/gnss/IGnssNavigationMessageCallback.h>
#include <aidl/android/hardware/gnss/IGnssPowerIndicationCallback.h>
#include <aidl/android/hardware/gnss/SatellitePvt.h>
#include <aidl/android/hardware/gnss/measurement_corrections/BnMeasurementCorrectionsInterface.h>
#include <aidl/android/hardware/gnss/measurement_corrections/IMeasurementCorrectionsCallback.h>
#include <aidl/android/hardware/gnss/visibility_control/BnGnssVisibilityControl.h>
#include <aidl/android/hardware/gnss/visibility_control/IGnssVisibilityControlCallback.h>

#include <atomic>
#include <cstdint>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

#include "DirectCallbackSlot.h"
#include "DirectMnlBackend.h"

namespace mindone::gnss {

namespace A = ::aidl::android::hardware::gnss;
namespace MC = A::measurement_corrections;
namespace VC = A::visibility_control;

class DirectGnssConfiguration final : public A::BnGnssConfiguration {
  public:
    explicit DirectGnssConfiguration(std::shared_ptr<DirectMnlBackend> backend);
    ndk::ScopedAStatus setSuplVersion(int32_t version) override;
    ndk::ScopedAStatus setSuplMode(int32_t mode) override;
    ndk::ScopedAStatus setLppProfile(int32_t profile) override;
    ndk::ScopedAStatus setGlonassPositioningProtocol(int32_t protocol) override;
    ndk::ScopedAStatus setEmergencySuplPdn(bool enable) override;
    ndk::ScopedAStatus setEsExtensionSec(int32_t seconds) override;
    ndk::ScopedAStatus setBlocklist(const std::vector<A::BlocklistedSource>& sources) override;

  private:
    std::shared_ptr<DirectMnlBackend> backend_;
};

class DirectGnssDebug final : public A::BnGnssDebug {
  public:
    explicit DirectGnssDebug(std::shared_ptr<DirectMnlBackend> backend);
    ndk::ScopedAStatus getDebugData(DebugData* result) override;

  private:
    std::shared_ptr<DirectMnlBackend> backend_;
};

class DirectGnssMeasurement final : public A::BnGnssMeasurementInterface {
  public:
    explicit DirectGnssMeasurement(std::shared_ptr<DirectMnlBackend> backend);
    ~DirectGnssMeasurement() override;
    ndk::ScopedAStatus setCallback(const std::shared_ptr<A::IGnssMeasurementCallback>& callback,
                                   bool enableFullTracking, bool enableCorrVecOutputs) override;
    ndk::ScopedAStatus setCallbackWithOptions(
            const std::shared_ptr<A::IGnssMeasurementCallback>& callback,
            const Options& options) override;
    ndk::ScopedAStatus close() override;
    void shutdown();
    void onClientDied(const void* cookie);

  private:
    ndk::ScopedAStatus closeLocked();
    std::shared_ptr<DirectMnlBackend> backend_;
    std::mutex mutex_;
    std::shared_ptr<DirectCallbackSlot<A::IGnssMeasurementCallback>> slot_;
    DirectClientDeath<DirectGnssMeasurement> clientDeath_;
};

class DirectGnssNavigationMessage final : public A::BnGnssNavigationMessageInterface {
  public:
    explicit DirectGnssNavigationMessage(std::shared_ptr<DirectMnlBackend> backend);
    ~DirectGnssNavigationMessage() override;
    void open();
    void shutdown();
    void onClientDied(const void* cookie);
    ndk::ScopedAStatus setCallback(
            const std::shared_ptr<A::IGnssNavigationMessageCallback>& callback) override;
    ndk::ScopedAStatus close() override;

  private:
    ndk::ScopedAStatus closeLocked();
    std::shared_ptr<DirectMnlBackend> backend_;
    std::mutex mutex_;
    bool enabled_ = false;
    std::shared_ptr<DirectCallbackSlot<A::IGnssNavigationMessageCallback>> slot_;
    DirectClientDeath<DirectGnssNavigationMessage> clientDeath_;
};

class DirectGnssMeasurementCorrections final : public MC::BnMeasurementCorrectionsInterface {
  public:
    explicit DirectGnssMeasurementCorrections(std::shared_ptr<DirectMnlBackend> backend);
    ~DirectGnssMeasurementCorrections() override;
    void open();
    void shutdown();
    void onClientDied(const void* cookie);
    ndk::ScopedAStatus setCallback(
            const std::shared_ptr<MC::IMeasurementCorrectionsCallback>& callback) override;
    ndk::ScopedAStatus setCorrections(const MC::MeasurementCorrections& corrections) override;

  private:
    void resetLocked();
    std::shared_ptr<DirectMnlBackend> backend_;
    std::mutex mutex_;
    bool enabled_ = false;
    int32_t capabilities_ = 0;
    std::shared_ptr<DirectCallbackSlot<MC::IMeasurementCorrectionsCallback>> slot_;
    DirectClientDeath<DirectGnssMeasurementCorrections> clientDeath_;
};

class DirectGnssVisibilityControl final : public VC::BnGnssVisibilityControl {
  public:
    explicit DirectGnssVisibilityControl(std::shared_ptr<DirectMnlBackend> backend);
    ~DirectGnssVisibilityControl() override;
    void shutdown();
    ndk::ScopedAStatus setCallback(
            const std::shared_ptr<VC::IGnssVisibilityControlCallback>& callback) override;
    ndk::ScopedAStatus enableNfwLocationAccess(const std::vector<std::string>& proxyApps) override;

  private:
    std::shared_ptr<DirectMnlBackend> backend_;
    std::mutex mutex_;
    std::shared_ptr<DirectCallbackSlot<VC::IGnssVisibilityControlCallback>> slot_;
};

class DirectAGnss final : public A::BnAGnss {
  public:
    explicit DirectAGnss(std::shared_ptr<DirectMnlBackend> backend);
    ~DirectAGnss() override;
    void shutdown();
    ndk::ScopedAStatus setCallback(const std::shared_ptr<A::IAGnssCallback>& callback) override;
    ndk::ScopedAStatus dataConnClosed() override;
    ndk::ScopedAStatus dataConnFailed() override;
    ndk::ScopedAStatus setServer(A::IAGnssCallback::AGnssType type, const std::string& hostname,
                                 int32_t port) override;
    ndk::ScopedAStatus dataConnOpen(int64_t networkHandle, const std::string& apn,
                                    ApnIpType apnIpType) override;

  private:
    std::shared_ptr<DirectMnlBackend> backend_;
    std::mutex mutex_;
    std::shared_ptr<DirectCallbackSlot<A::IAGnssCallback>> slot_;
};

class DirectAGnssRil final : public A::BnAGnssRil {
  public:
    explicit DirectAGnssRil(std::shared_ptr<DirectMnlBackend> backend);
    ~DirectAGnssRil() override;
    void shutdown();
    ndk::ScopedAStatus setCallback(const std::shared_ptr<A::IAGnssRilCallback>& callback) override;
    ndk::ScopedAStatus setRefLocation(const AGnssRefLocation& agnssReflocation) override;
    ndk::ScopedAStatus setSetId(SetIdType type, const std::string& setid) override;
    ndk::ScopedAStatus updateNetworkState(const NetworkAttributes& attributes) override;

  private:
    std::shared_ptr<DirectMnlBackend> backend_;
    std::mutex mutex_;
    std::shared_ptr<DirectCallbackSlot<A::IAGnssRilCallback>> slot_;
};

class DirectGnssPowerIndication final : public A::BnGnssPowerIndication {
  public:
    explicit DirectGnssPowerIndication(std::shared_ptr<DirectMnlBackend> backend);
    ~DirectGnssPowerIndication() override;
    void shutdown();
    void onClientDied(const void* cookie);
    ndk::ScopedAStatus setCallback(
            const std::shared_ptr<A::IGnssPowerIndicationCallback>& callback) override;
    ndk::ScopedAStatus requestGnssPowerStats() override;

  private:
    void resetLocked();
    std::shared_ptr<DirectMnlBackend> backend_;
    std::mutex mutex_;
    std::shared_ptr<DirectCallbackSlot<A::IGnssPowerIndicationCallback>> slot_;
    DirectClientDeath<DirectGnssPowerIndication> clientDeath_;
};

class DirectGnss final : public A::BnGnss {
  public:
    explicit DirectGnss(std::shared_ptr<DirectMnlBackend> backend);
    ~DirectGnss() override;
    void onClientDied(const void* cookie);

    ndk::ScopedAStatus setCallback(const std::shared_ptr<A::IGnssCallback>& callback) override;
    ndk::ScopedAStatus close() override;
    ndk::ScopedAStatus start() override;
    ndk::ScopedAStatus stop() override;
    ndk::ScopedAStatus startSvStatus() override;
    ndk::ScopedAStatus stopSvStatus() override;
    ndk::ScopedAStatus startNmea() override;
    ndk::ScopedAStatus stopNmea() override;
    ndk::ScopedAStatus injectTime(int64_t timeMs, int64_t referenceMs,
                                  int32_t uncertaintyMs) override;
    ndk::ScopedAStatus injectLocation(const A::GnssLocation& location) override;
    ndk::ScopedAStatus injectBestLocation(const A::GnssLocation& location) override;
    ndk::ScopedAStatus deleteAidingData(GnssAidingData flags) override;
    ndk::ScopedAStatus setPositionMode(const PositionModeOptions& options) override;

    ndk::ScopedAStatus getExtensionGnssConfiguration(
            std::shared_ptr<A::IGnssConfiguration>* result) override;
    ndk::ScopedAStatus getExtensionGnssBatching(std::shared_ptr<A::IGnssBatching>* result) override;
    ndk::ScopedAStatus getExtensionGnssGeofence(std::shared_ptr<A::IGnssGeofence>* result) override;
    ndk::ScopedAStatus getExtensionGnssDebug(std::shared_ptr<A::IGnssDebug>* result) override;
    ndk::ScopedAStatus getExtensionMeasurementCorrections(
            std::shared_ptr<MC::IMeasurementCorrectionsInterface>* result) override;
    ndk::ScopedAStatus getExtensionPsds(std::shared_ptr<A::IGnssPsds>* result) override;
    ndk::ScopedAStatus getExtensionGnssNavigationMessage(
            std::shared_ptr<A::IGnssNavigationMessageInterface>* result) override;
    ndk::ScopedAStatus getExtensionGnssPowerIndication(
            std::shared_ptr<A::IGnssPowerIndication>* result) override;
    ndk::ScopedAStatus getExtensionAGnss(std::shared_ptr<A::IAGnss>* result) override;
    ndk::ScopedAStatus getExtensionAGnssRil(std::shared_ptr<A::IAGnssRil>* result) override;
    ndk::ScopedAStatus getExtensionGnssMeasurement(
            std::shared_ptr<A::IGnssMeasurementInterface>* result) override;
    ndk::ScopedAStatus getExtensionGnssVisibilityControl(
            std::shared_ptr<VC::IGnssVisibilityControl>* result) override;
    ndk::ScopedAStatus getExtensionGnssAntennaInfo(
            std::shared_ptr<A::IGnssAntennaInfo>* result) override;

  private:
    ndk::ScopedAStatus resetLocked();
    ndk::ScopedAStatus closeSession(bool wait, const void* cookie = nullptr);

    std::shared_ptr<DirectMnlBackend> backend_;
    std::shared_ptr<DirectGnssConfiguration> configuration_;
    std::shared_ptr<DirectGnssDebug> debug_;
    std::shared_ptr<DirectGnssMeasurement> measurement_;
    std::shared_ptr<DirectGnssNavigationMessage> navigation_;
    std::shared_ptr<DirectGnssMeasurementCorrections> corrections_;
    std::shared_ptr<DirectGnssVisibilityControl> visibility_;
    std::shared_ptr<DirectAGnss> agnss_;
    std::shared_ptr<DirectAGnssRil> agnssRil_;
    std::shared_ptr<DirectGnssPowerIndication> powerIndication_;
    std::mutex mutex_;
    std::shared_ptr<DirectCallbackSlot<A::IGnssCallback>> slot_;
    DirectClientDeath<DirectGnss> clientDeath_;
};

}
