/*
 * SPDX-FileCopyrightText: 2026 The LineageOS Project
 * SPDX-License-Identifier: Apache-2.0
 */
#pragma once

#include "SileadDevice.h"
#include "SileadTaProtocol.h"
#include "TkTeecClient.h"

#include <array>
#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <vector>

namespace mindone {

inline constexpr int32_t kHalAcquiredGood = 0;
inline constexpr int32_t kHalAcquiredPartial = 1;
inline constexpr int32_t kHalAcquiredInsufficient = 2;
inline constexpr int32_t kHalAcquiredImagerDirty = 3;
inline constexpr int32_t kHalAcquiredTooSlow = 4;
inline constexpr int32_t kHalAcquiredTooFast = 5;
inline constexpr int32_t kHalAcquiredVendor = 6;

inline constexpr int32_t kHalVendorFingerDown = 1002;
inline constexpr int32_t kHalVendorFingerUp = 1003;
inline constexpr int32_t kHalVendorEnrollDuplicate = 1005;
inline constexpr int32_t kHalVendorSameArea = 1006;
inline constexpr int32_t kHalVendorFakeFinger = 1025;

inline constexpr int32_t kHalErrorHwUnavailable = 1;
inline constexpr int32_t kHalErrorUnableToProcess = 2;
inline constexpr int32_t kHalErrorTimeout = 3;
inline constexpr int32_t kHalErrorNoSpace = 4;
inline constexpr int32_t kHalErrorCanceled = 5;
inline constexpr int32_t kHalErrorUnableToRemove = 6;

struct BackendCallbacks {
    std::function<void(int32_t acquiredInfo, int32_t vendorCode)> onAcquired;
    std::function<void(uint32_t fingerId, uint32_t remaining)> onEnrollProgress;
    std::function<void(uint32_t fingerId, const std::array<uint8_t, kSileadHatSize>& hatBytes)> onAuthenticated;
    std::function<void(int32_t errorCode, int32_t vendorCode)> onError;
    std::function<void(const std::vector<uint32_t>& fingerIds)> onEnumerated;
    std::function<void(const std::vector<uint32_t>& fingerIds)> onRemoved;
};

class SileadBackend {
  public:
    SileadBackend(std::unique_ptr<ITkTeecTransport> transport,
                  std::unique_ptr<ISileadDevice> device,
                  std::string calDir = "/data/vendor/silead");
    ~SileadBackend();

    SileadBackend(const SileadBackend&) = delete;
    SileadBackend& operator=(const SileadBackend&) = delete;

    bool initialize();
    void shutdown();
    bool isInitialized() const { return initialized_.load(std::memory_order_acquire); }

    void setCallbacks(BackendCallbacks callbacks);
    void detachCallbacks();
    uint64_t getEnrolledUserSecureId();
    std::optional<size_t> enrolledTemplateCount();
    int32_t setActiveGroup(uint32_t gid, const std::string& storePath);

    uint64_t preEnroll();
    int32_t postEnroll();
    int32_t enroll(const std::array<uint8_t, kSileadHatSize>& hatBytes, uint32_t gid,
                   uint32_t timeoutSec);
    int32_t authenticate(uint64_t operationId, uint32_t gid);
    int32_t cancel();
    int32_t enumerate();
    int32_t remove(uint32_t fid);
    int32_t removeBatch(const std::vector<uint32_t>& fids);
    uint64_t getAuthenticatorId();
    uint64_t invalidateAuthenticatorId();

    const TaInitInfo& initInfo() const { return initInfo_; }
    const TaInit2Info& init2Info() const { return init2Info_; }
    const TaVersions& versions() const { return versions_; }
    const std::string& driverVersion() const { return devVersion_; }
    bool isStoreNormal() const {
        return (featureFlags_.load(std::memory_order_acquire) & kSileadFeatStoreNormal) != 0;
    }
    bool isScreenOn() const { return screenOn_.load(std::memory_order_acquire); }
    std::string firmwareVersionString() const;
    void setRetryDelayMs(int delayMs) {
        retryDelayMs_.store(delayMs > 0 ? delayMs : 0, std::memory_order_release);
    }
    int retryDelayMs() const { return retryDelayMs_.load(std::memory_order_acquire); }

  private:
    enum class WorkerState {
        kIdle,
        kEnroll,
        kAuth,
        kExit,
    };

    void workerLoop();
    void runEnrollLocked(uint64_t generation, uint64_t secId, uint32_t timeoutSec);
    void runAuthLocked(uint64_t generation, uint64_t opId);
    int32_t waitFingerDown(uint64_t generation, int timeoutMs, bool* outTimedOut = nullptr);
    int32_t waitFingerUp(uint64_t generation, int timeoutMs);
    int32_t waitFingerStatusIrq(uint64_t generation, uint8_t mode, int timeoutMs,
                                bool* outTimedOut = nullptr);
    int32_t waitFingerStatusPoll(uint64_t generation, bool expectDown, int timeoutMs,
                                 bool* outTimedOut = nullptr);
    void enterIdleState();
    void runNormalCalibration(std::unique_lock<std::mutex>& taGuard);
    void updateCalibrationFlagsLocked(uint32_t flags, bool overwrite);
    void saveCalibrationConfig();
    bool sleepInterruptible(uint64_t generation, int delayMs);
    void syncTaTemplatesToRee();
    void migrateReeTemplatesToTa(const std::string& storePath);
    uint64_t refreshAuthIdLocked();
    void cancelAndWaitIdle();
    bool isOpCanceled(uint64_t generation) const;
    BackendCallbacks copyCallbacks() const;

    void emitAcquired(int32_t info, int32_t vendorCode);
    void emitEnrollProgress(uint32_t fid, uint32_t remaining);
    void emitAuthenticated(uint32_t fid, const std::array<uint8_t, kSileadHatSize>& hatBytes);
    void emitError(int32_t errorCode, int32_t vendorCode);
    void emitEnumerated(const std::vector<uint32_t>& ids);
    void emitRemoved(const std::vector<uint32_t>& ids);

    static void mapEnrollErrorToAcquired(int32_t rc, int32_t& outInfo, int32_t& outVendor);
    static void mapAuthErrorToAcquired(int32_t rc, int32_t& outInfo, int32_t& outVendor);
    static uint64_t readHostU64(const uint8_t* p);
    static void writeHostU64(uint8_t* p, uint64_t v);
    static void writeBe32(uint8_t* p, uint32_t v);
    static void writeBe64(uint8_t* p, uint64_t v);

    std::unique_ptr<ITkTeecTransport> transport_;
    std::unique_ptr<ISileadDevice> device_;
    SileadTaProtocol ta_;
    SileadTplStore tplStore_;
    std::string calDir_;
    std::string storePath_;
    std::string devVersion_;
    std::array<uint8_t, 48> devConfig_{};
    TaInitInfo initInfo_{};
    TaInit2Info init2Info_{};
    TaVersions versions_{};

    mutable std::mutex stateLock_;
    std::condition_variable stateCv_;
    std::mutex taLock_;
    std::thread worker_;

    WorkerState state_ = WorkerState::kIdle;
    bool workerBusy_ = false;
    uint64_t opGeneration_ = 0;
    uint64_t activeOpId_ = 0;
    uint32_t loadedGid_ = 0;
    std::string loadedStorePath_;
    bool activeGroupLoaded_ = false;
    uint64_t enrollSecId_ = 0;
    uint32_t activeGid_ = 0;
    uint32_t enrollTimeoutSec_ = 60;
    uint64_t cachedAuthId_ = 0;
    bool tplSynced_ = false;
    uint32_t calUpdateFlags_ = 0;

    std::atomic<bool> initialized_{false};
    std::atomic<bool> screenOn_{true};
    std::atomic<uint32_t> featureFlags_{0u};
    std::atomic<int> retryDelayMs_{300};
    BackendCallbacks callbacks_;
};

}
