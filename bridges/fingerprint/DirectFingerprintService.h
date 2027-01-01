/*
 * SPDX-FileCopyrightText: 2026 The LineageOS Project
 * SPDX-License-Identifier: Apache-2.0
 */
#pragma once

#include "LockoutTracker.h"
#include "RemovalBatch.h"
#include "SileadBackend.h"
#include "TkKeyMintHatVerifier.h"

#include <aidl/android/hardware/biometrics/common/BnCancellationSignal.h>
#include <aidl/android/hardware/biometrics/fingerprint/BnFingerprint.h>
#include <aidl/android/hardware/biometrics/fingerprint/BnSession.h>
#include <aidl/android/hardware/biometrics/fingerprint/ISessionCallback.h>

#include <array>
#include <atomic>
#include <map>
#include <memory>
#include <mutex>
#include <vector>

namespace mindone {

namespace fp = ::aidl::android::hardware::biometrics::fingerprint;
namespace bcommon = ::aidl::android::hardware::biometrics::common;
namespace km = ::aidl::android::hardware::keymaster;

class DirectCancellationSignal : public bcommon::BnCancellationSignal {
  public:
    explicit DirectCancellationSignal(std::shared_ptr<SileadBackend> backend)
        : backend_(std::move(backend)) {}
    ndk::ScopedAStatus cancel() override;

  private:
    std::shared_ptr<SileadBackend> backend_;
};

class DirectSession : public fp::BnSession {
  public:
    DirectSession(std::shared_ptr<SileadBackend> backend, int32_t userId,
                  std::shared_ptr<fp::ISessionCallback> cb,
                  std::shared_ptr<LockoutTracker> lockout);
    ~DirectSession() override;

    void attach();
    void deactivate();

    ndk::ScopedAStatus generateChallenge() override;
    ndk::ScopedAStatus revokeChallenge(int64_t challenge) override;
    ndk::ScopedAStatus enroll(const km::HardwareAuthToken& hat,
                              std::shared_ptr<bcommon::ICancellationSignal>* out) override;
    ndk::ScopedAStatus authenticate(int64_t operationId,
                                    std::shared_ptr<bcommon::ICancellationSignal>* out) override;
    ndk::ScopedAStatus detectInteraction(
            std::shared_ptr<bcommon::ICancellationSignal>* out) override;
    ndk::ScopedAStatus enumerateEnrollments() override;
    ndk::ScopedAStatus removeEnrollments(const std::vector<int32_t>& enrollmentIds) override;
    ndk::ScopedAStatus getAuthenticatorId() override;
    ndk::ScopedAStatus invalidateAuthenticatorId() override;
    ndk::ScopedAStatus resetLockout(const km::HardwareAuthToken& hat) override;
    ndk::ScopedAStatus close() override;
    ndk::ScopedAStatus onPointerDown(int32_t pointerId, int32_t x, int32_t y, float minor,
                                     float major) override;
    ndk::ScopedAStatus onPointerUp(int32_t pointerId) override;
    ndk::ScopedAStatus onUiReady() override;
    ndk::ScopedAStatus authenticateWithContext(
            int64_t operationId, const bcommon::OperationContext& context,
            std::shared_ptr<bcommon::ICancellationSignal>* out) override;
    ndk::ScopedAStatus enrollWithContext(
            const km::HardwareAuthToken& hat, const bcommon::OperationContext& context,
            std::shared_ptr<bcommon::ICancellationSignal>* out) override;
    ndk::ScopedAStatus detectInteractionWithContext(
            const bcommon::OperationContext& context,
            std::shared_ptr<bcommon::ICancellationSignal>* out) override;
    ndk::ScopedAStatus onPointerDownWithContext(const fp::PointerContext& context) override;
    ndk::ScopedAStatus onPointerUpWithContext(const fp::PointerContext& context) override;
    ndk::ScopedAStatus onContextChanged(const bcommon::OperationContext& context) override;
    ndk::ScopedAStatus onPointerCancelWithContext(const fp::PointerContext& context) override;
    ndk::ScopedAStatus setIgnoreDisplayTouches(bool shouldIgnore) override;

  private:
    void onBackendAcquired(int32_t acquiredInfo, int32_t vendorCode);
    void onBackendEnrollProgress(uint32_t fingerId, uint32_t remaining);
    void onBackendAuthenticated(uint32_t fingerId,
                                const std::array<uint8_t, kSileadHatSize>& hatBytes);
    void onBackendError(int32_t errorCode, int32_t vendorCode);
    void onBackendEnumerated(const std::vector<uint32_t>& fingerIds);
    void onBackendRemoved(const std::vector<uint32_t>& fingerIds);
    void releaseSecureUserIdIfUnenrolled();

    std::shared_ptr<SileadBackend> backend_;
    int32_t userId_;
    std::shared_ptr<fp::ISessionCallback> cb_;
    std::shared_ptr<LockoutTracker> lockout_;
    std::unique_ptr<TkKeyMintHatVerifier> hatVerifier_;
    std::mutex hatVerifierLock_;
    std::mutex authLock_;
    bool authenticating_ = false;
    bool lockedOut_ = false;
    std::atomic<bool> active_{true};
    std::atomic<bool> dead_{false};
    RemovalBatch removal_;
};

class DirectFingerprintService : public fp::BnFingerprint {
  public:
    explicit DirectFingerprintService(std::shared_ptr<SileadBackend> backend);

    ndk::ScopedAStatus getSensorProps(std::vector<fp::SensorProps>* out) override;
    ndk::ScopedAStatus createSession(int32_t sensorId, int32_t userId,
                                     const std::shared_ptr<fp::ISessionCallback>& cb,
                                     std::shared_ptr<fp::ISession>* out) override;

  private:
    std::shared_ptr<SileadBackend> backend_;
    std::mutex lock_;
    std::map<int32_t, std::shared_ptr<LockoutTracker>> lockouts_;
    std::weak_ptr<DirectSession> activeSession_;
};

}
