/*
 * SPDX-FileCopyrightText: 2026 The LineageOS Project
 * SPDX-License-Identifier: Apache-2.0
 */
#define LOG_TAG "mindone-direct-fingerprint"

#include "DirectFingerprintService.h"
#include "HatCodec.h"
#include "HatValidation.h"

#include <aidl/android/hardware/biometrics/common/ComponentInfo.h>
#include <android-base/chrono_utils.h>
#include <android-base/logging.h>
#include <android-base/properties.h>
#include <android-base/stringprintf.h>

#include <chrono>
#include <optional>

namespace mindone {

namespace {
constexpr int32_t kSensorId = 0;
constexpr int32_t kMaxEnrollments = 5;
constexpr uint32_t kEnrollTimeoutSec = 60;

fp::FingerprintSensorType sensorTypeFromProp() {
    const std::string t = ::android::base::GetProperty("ro.vendor.mindone.fp.type", "rear");
    if (t == "side") return fp::FingerprintSensorType::POWER_BUTTON;
    if (t == "home") return fp::FingerprintSensorType::HOME_BUTTON;
    if (t == "udfps") return fp::FingerprintSensorType::UNDER_DISPLAY_OPTICAL;
    return fp::FingerprintSensorType::REAR;
}

fp::AcquiredInfo mapHalAcquired(int32_t info) {
    if (info < 0 || info > 6) return fp::AcquiredInfo::UNKNOWN;
    return static_cast<fp::AcquiredInfo>(info + 1);
}

fp::Error mapHalError(int32_t err) {
    switch (err) {
        case kHalErrorHwUnavailable:
            return fp::Error::HW_UNAVAILABLE;
        case kHalErrorUnableToProcess:
            return fp::Error::UNABLE_TO_PROCESS;
        case kHalErrorTimeout:
            return fp::Error::TIMEOUT;
        case kHalErrorNoSpace:
            return fp::Error::NO_SPACE;
        case kHalErrorCanceled:
            return fp::Error::CANCELED;
        case kHalErrorUnableToRemove:
            return fp::Error::UNABLE_TO_REMOVE;
        default:
            return fp::Error::UNKNOWN;
    }
}
}

ndk::ScopedAStatus DirectCancellationSignal::cancel() {
    if (backend_) {
        backend_->cancel();
    }
    return ndk::ScopedAStatus::ok();
}

DirectSession::DirectSession(std::shared_ptr<SileadBackend> backend, int32_t userId,
                             std::shared_ptr<fp::ISessionCallback> cb,
                             std::shared_ptr<LockoutTracker> lockout)
    : backend_(std::move(backend)),
      userId_(userId),
      cb_(std::move(cb)),
      lockout_(std::move(lockout)) {
    lockout_->attach(cb_);
    if (!backend_ || !backend_->isInitialized()) {
        LOG(ERROR) << "direct session user " << userId_ << ": backend not initialized";
        active_.store(false, std::memory_order_release);
        dead_.store(true, std::memory_order_release);
        lockout_->detach(cb_);
        return;
    }

    const std::string storePath =
            ::android::base::StringPrintf("/data/vendor_de/%d/fpdata", userId_);
    if (backend_->setActiveGroup(static_cast<uint32_t>(userId_), storePath) < 0) {
        LOG(ERROR) << "direct session user " << userId_ << ": setActiveGroup failed for "
                   << storePath;
        active_.store(false, std::memory_order_release);
        dead_.store(true, std::memory_order_release);
        lockout_->detach(cb_);
        removal_.cancel();
        return;
    }

    LOG(INFO) << "direct session user " << userId_ << " (" << storePath
              << ", store_normal=" << backend_->isStoreNormal() << ")";
}

void DirectSession::attach() {
    if (dead_.load(std::memory_order_acquire) || !active_.load(std::memory_order_acquire) ||
        !backend_) {
        return;
    }
    std::weak_ptr<DirectSession> weakSelf = ref<DirectSession>();
    BackendCallbacks cbs;
    cbs.onAcquired = [weakSelf](int32_t info, int32_t vendor) {
        if (auto self = weakSelf.lock()) self->onBackendAcquired(info, vendor);
    };
    cbs.onEnrollProgress = [weakSelf](uint32_t fid, uint32_t rem) {
        if (auto self = weakSelf.lock()) self->onBackendEnrollProgress(fid, rem);
    };
    cbs.onAuthenticated = [weakSelf](uint32_t fid, const std::array<uint8_t, kSileadHatSize>& hat) {
        if (auto self = weakSelf.lock()) self->onBackendAuthenticated(fid, hat);
    };
    cbs.onError = [weakSelf](int32_t err, int32_t vendor) {
        if (auto self = weakSelf.lock()) self->onBackendError(err, vendor);
    };
    cbs.onEnumerated = [weakSelf](const std::vector<uint32_t>& ids) {
        if (auto self = weakSelf.lock()) self->onBackendEnumerated(ids);
    };
    cbs.onRemoved = [weakSelf](const std::vector<uint32_t>& ids) {
        if (auto self = weakSelf.lock()) self->onBackendRemoved(ids);
    };
    backend_->setCallbacks(std::move(cbs));
}

DirectSession::~DirectSession() {
    deactivate();
}

void DirectSession::deactivate() {
    const bool wasActive = active_.exchange(false, std::memory_order_acq_rel);
    if (wasActive && backend_) {
        backend_->detachCallbacks();
    }
    if (lockout_) {
        lockout_->detach(cb_);
    }
    removal_.cancel();
}

void DirectSession::onBackendAcquired(int32_t acquiredInfo, int32_t vendorCode) {
    std::lock_guard<std::mutex> guard(authLock_);
    if (!active_.load(std::memory_order_acquire)) return;
    if (lockedOut_) return;
    cb_->onAcquired(mapHalAcquired(acquiredInfo), vendorCode);
}

void DirectSession::onBackendEnrollProgress(uint32_t fingerId, uint32_t remaining) {
    if (!active_.load(std::memory_order_acquire)) return;
    cb_->onEnrollmentProgress(static_cast<int32_t>(fingerId), static_cast<int32_t>(remaining));
}

void DirectSession::onBackendAuthenticated(uint32_t fingerId,
                                           const std::array<uint8_t, kSileadHatSize>& hatBytes) {
    bool shouldCancelForLockout = false;
    {
        std::lock_guard<std::mutex> guard(authLock_);
        if (!active_.load(std::memory_order_acquire)) return;
        if (!authenticating_ || lockedOut_) return;
        if (fingerId == 0u) {
            lockedOut_ = lockout_->addFailedAttempt();
            cb_->onAuthenticationFailed();
            if (lockedOut_) {
                authenticating_ = false;
                shouldCancelForLockout = true;
            }
        } else {
            authenticating_ = false;
            km::HardwareAuthToken hat{};
            if (!bytesToHat(hatBytes.data(), hatBytes.size(), &hat)) {
                LOG(ERROR) << "onBackendAuthenticated: invalid HAT length";
                cb_->onError(fp::Error::UNABLE_TO_PROCESS, 0);
                return;
            }
            lockout_->reset();
            cb_->onAuthenticationSucceeded(static_cast<int32_t>(fingerId), hat);
            return;
        }
    }
    if (shouldCancelForLockout) {
        if (backend_) {
            backend_->cancel();
        }
        lockout_->notifyLockout(cb_);
    }
}

void DirectSession::onBackendError(int32_t errorCode, int32_t vendorCode) {
    std::lock_guard<std::mutex> guard(authLock_);
    if (!active_.load(std::memory_order_acquire)) return;
    if (errorCode == kHalErrorUnableToRemove && removal_.fail()) return;
    authenticating_ = false;
    if (!lockedOut_) {
        cb_->onError(mapHalError(errorCode), vendorCode);
    }
}

void DirectSession::onBackendEnumerated(const std::vector<uint32_t>& fingerIds) {
    if (!active_.load(std::memory_order_acquire)) return;
    std::vector<int32_t> out;
    out.reserve(fingerIds.size());
    for (uint32_t fid : fingerIds) {
        if (fid != 0u) out.push_back(static_cast<int32_t>(fid));
    }
    cb_->onEnrollmentsEnumerated(out);
}

void DirectSession::releaseSecureUserIdIfUnenrolled() {
    if (!backend_ || !lockout_) return;
    const std::optional<size_t> remaining = backend_->enrolledTemplateCount();
    if (remaining.has_value() && remaining.value() == 0u) {
        lockout_->clearSecureUserIdBinding();
    }
}

void DirectSession::onBackendRemoved(const std::vector<uint32_t>& fingerIds) {
    if (!active_.load(std::memory_order_acquire)) return;
    if (fingerIds.empty()) {
        removal_.result(0, 0u);
        return;
    }
    for (size_t i = 0; i < fingerIds.size(); ++i) {
        const uint32_t rem = static_cast<uint32_t>(fingerIds.size() - 1 - i);
        removal_.result(static_cast<int32_t>(fingerIds[i]), rem);
    }
}

ndk::ScopedAStatus DirectSession::generateChallenge() {
    uint64_t ch = 0u;
    if (!dead_.load(std::memory_order_acquire) && backend_) {
        ch = backend_->preEnroll();
    }
    cb_->onChallengeGenerated(static_cast<int64_t>(ch));
    return ndk::ScopedAStatus::ok();
}

ndk::ScopedAStatus DirectSession::revokeChallenge(int64_t challenge) {
    if (!dead_.load(std::memory_order_acquire) && backend_) {
        backend_->postEnroll();
    }
    cb_->onChallengeRevoked(challenge);
    return ndk::ScopedAStatus::ok();
}

ndk::ScopedAStatus DirectSession::enroll(const km::HardwareAuthToken& hat,
                                         std::shared_ptr<bcommon::ICancellationSignal>* out) {
    if (dead_.load(std::memory_order_acquire) || !backend_) {
        cb_->onError(fp::Error::HW_UNAVAILABLE, 0);
        *out = ndk::SharedRefBase::make<DirectCancellationSignal>(nullptr);
        return ndk::ScopedAStatus::ok();
    }
    {
        std::lock_guard<std::mutex> guard(authLock_);
        authenticating_ = false;
        lockedOut_ = false;
    }
    if (hat.userId != 0) {
        lockout_->bindSecureUserId(static_cast<uint64_t>(hat.userId));
    }
    const auto bytes = hatToBytes(hat);
    backend_->enroll(bytes, static_cast<uint32_t>(userId_), kEnrollTimeoutSec);
    *out = ndk::SharedRefBase::make<DirectCancellationSignal>(backend_);
    return ndk::ScopedAStatus::ok();
}

ndk::ScopedAStatus DirectSession::authenticate(
        int64_t operationId, std::shared_ptr<bcommon::ICancellationSignal>* out) {
    {
        std::lock_guard<std::mutex> guard(authLock_);
        lockedOut_ = lockout_->notifyLockout(cb_);
        authenticating_ = !lockedOut_;
        if (!authenticating_) {
            *out = ndk::SharedRefBase::make<DirectCancellationSignal>(nullptr);
            return ndk::ScopedAStatus::ok();
        }
    }
    if (dead_.load(std::memory_order_acquire) || !backend_) {
        cb_->onError(fp::Error::HW_UNAVAILABLE, 0);
        *out = ndk::SharedRefBase::make<DirectCancellationSignal>(nullptr);
        return ndk::ScopedAStatus::ok();
    }
    backend_->authenticate(static_cast<uint64_t>(operationId), static_cast<uint32_t>(userId_));
    *out = ndk::SharedRefBase::make<DirectCancellationSignal>(backend_);
    return ndk::ScopedAStatus::ok();
}

ndk::ScopedAStatus DirectSession::detectInteraction(
        std::shared_ptr<bcommon::ICancellationSignal>* out) {
    cb_->onError(fp::Error::UNABLE_TO_PROCESS, 0);
    *out = ndk::SharedRefBase::make<DirectCancellationSignal>(nullptr);
    return ndk::ScopedAStatus::ok();
}

ndk::ScopedAStatus DirectSession::enumerateEnrollments() {
    if (dead_.load(std::memory_order_acquire) || !backend_) {
        cb_->onEnrollmentsEnumerated({});
        return ndk::ScopedAStatus::ok();
    }
    backend_->enumerate();
    return ndk::ScopedAStatus::ok();
}

ndk::ScopedAStatus DirectSession::removeEnrollments(const std::vector<int32_t>& ids) {
    if (dead_.load(std::memory_order_acquire) || !backend_) {
        cb_->onEnrollmentsRemoved({});
        return ndk::ScopedAStatus::ok();
    }
    std::weak_ptr<DirectSession> weakSelf = ref<DirectSession>();
    const bool started = removal_.start(
            ids,
            [backend = backend_](int32_t id) {
                return backend->remove(static_cast<uint32_t>(id)) >= 0;
            },
            [weakSelf](const std::vector<int32_t>& removed) {
                if (auto self = weakSelf.lock();
                    self && self->active_.load(std::memory_order_acquire)) {
                    self->releaseSecureUserIdIfUnenrolled();
                    self->cb_->onEnrollmentsRemoved(removed);
                }
            });
    if (!started) {
        return ndk::ScopedAStatus::fromExceptionCode(EX_ILLEGAL_STATE);
    }
    return ndk::ScopedAStatus::ok();
}

ndk::ScopedAStatus DirectSession::getAuthenticatorId() {
    uint64_t id = 0u;
    if (!dead_.load(std::memory_order_acquire) && backend_) {
        id = backend_->getAuthenticatorId();
    }
    cb_->onAuthenticatorIdRetrieved(static_cast<int64_t>(id));
    return ndk::ScopedAStatus::ok();
}

ndk::ScopedAStatus DirectSession::invalidateAuthenticatorId() {
    uint64_t id = 0u;
    if (!dead_.load(std::memory_order_acquire) && backend_) {
        id = backend_->invalidateAuthenticatorId();
    }
    cb_->onAuthenticatorIdInvalidated(static_cast<int64_t>(id));
    return ndk::ScopedAStatus::ok();
}

ndk::ScopedAStatus DirectSession::resetLockout(const km::HardwareAuthToken& hat) {
    const bool active = active_.load(std::memory_order_acquire);
    const int64_t nowMs = std::chrono::duration_cast<std::chrono::milliseconds>(
                                  ::android::base::boot_clock::now().time_since_epoch())
                                  .count();
    const bool requireTeeVerify =
            ::android::base::GetBoolProperty("ro.vendor.mindone.fp.tee_hat_verify", true);
    int32_t kmErr = 0;
    HatValidationResult validation = HatValidationResult::kInvalidStructure;
    bool secIdOk = false;
    bool accepted = false;
    if (active) {
        const bool storeOk = !backend_ || backend_->isStoreNormal();
        uint64_t expectedSecId = backend_ ? backend_->getEnrolledUserSecureId() : 0u;
        if (expectedSecId == 0u) {
            expectedSecId = lockout_->boundSecureUserId();
        }
        validation = validateResetLockoutHat(
                hat, nowMs, requireTeeVerify,
                [this, &kmErr, expectedSecId](const std::array<uint8_t, kHwAuthTokenSize>& hatBytes) {
                    std::lock_guard<std::mutex> guard(hatVerifierLock_);
                    if (!hatVerifier_) {
                        hatVerifier_ = std::make_unique<TkKeyMintHatVerifier>();
                    }
                    return hatVerifier_->verify(hatBytes, &kmErr, 0u, expectedSecId);
                });
        secIdOk = storeOk &&
                  (expectedSecId == 0u || static_cast<uint64_t>(hat.userId) == expectedSecId);
        accepted = validation == HatValidationResult::kOk && secIdOk &&
                   lockout_->acceptResetHatTimestamp(hat.timestamp.milliSeconds);
    }
    if (!accepted) {
        LOG(ERROR) << "resetLockout: rejecting HAT (active=" << active
                   << ", reason=" << static_cast<int>(validation)
                   << ", kmErr=" << kmErr << ", secIdOk=" << secIdOk
                   << ", timestamp=" << hat.timestamp.milliSeconds
                   << " ms, limit=" << kMaxResetLockoutHatAgeMs << " ms, userId=" << hat.userId
                   << ", authType=" << static_cast<uint32_t>(hat.authenticatorType)
                   << ", macLen=" << hat.mac.size() << ")";
        cb_->onError(fp::Error::UNABLE_TO_PROCESS, 0);
        return ndk::ScopedAStatus::ok();
    }
    {
        std::lock_guard<std::mutex> guard(authLock_);
        lockedOut_ = false;
    }
    lockout_->reset(cb_);
    return ndk::ScopedAStatus::ok();
}

ndk::ScopedAStatus DirectSession::close() {
    deactivate();
    cb_->onSessionClosed();
    return ndk::ScopedAStatus::ok();
}

ndk::ScopedAStatus DirectSession::onPointerDown(int32_t, int32_t, int32_t, float, float) {
    return ndk::ScopedAStatus::ok();
}
ndk::ScopedAStatus DirectSession::onPointerUp(int32_t) { return ndk::ScopedAStatus::ok(); }
ndk::ScopedAStatus DirectSession::onUiReady() { return ndk::ScopedAStatus::ok(); }
ndk::ScopedAStatus DirectSession::authenticateWithContext(
        int64_t operationId, const bcommon::OperationContext&,
        std::shared_ptr<bcommon::ICancellationSignal>* out) {
    return authenticate(operationId, out);
}
ndk::ScopedAStatus DirectSession::enrollWithContext(
        const km::HardwareAuthToken& hat, const bcommon::OperationContext&,
        std::shared_ptr<bcommon::ICancellationSignal>* out) {
    return enroll(hat, out);
}
ndk::ScopedAStatus DirectSession::detectInteractionWithContext(
        const bcommon::OperationContext&, std::shared_ptr<bcommon::ICancellationSignal>* out) {
    return detectInteraction(out);
}
ndk::ScopedAStatus DirectSession::onPointerDownWithContext(const fp::PointerContext&) {
    return ndk::ScopedAStatus::ok();
}
ndk::ScopedAStatus DirectSession::onPointerUpWithContext(const fp::PointerContext&) {
    return ndk::ScopedAStatus::ok();
}
ndk::ScopedAStatus DirectSession::onContextChanged(const bcommon::OperationContext&) {
    return ndk::ScopedAStatus::ok();
}
ndk::ScopedAStatus DirectSession::onPointerCancelWithContext(const fp::PointerContext&) {
    return ndk::ScopedAStatus::ok();
}
ndk::ScopedAStatus DirectSession::setIgnoreDisplayTouches(bool) {
    return ndk::ScopedAStatus::ok();
}

DirectFingerprintService::DirectFingerprintService(std::shared_ptr<SileadBackend> backend)
    : backend_(std::move(backend)) {}

ndk::ScopedAStatus DirectFingerprintService::getSensorProps(std::vector<fp::SensorProps>* out) {
    fp::SensorProps p;
    p.commonProps.sensorId = kSensorId;
    p.commonProps.sensorStrength = bcommon::SensorStrength::STRONG;
    p.commonProps.maxEnrollmentsPerUser = kMaxEnrollments;
    bcommon::ComponentInfo comp;
    comp.componentId = "fingerprintSensor";
    comp.hardwareVersion = "silead/direct";
    comp.firmwareVersion = backend_ ? backend_->firmwareVersionString() : "direct-ta";
    comp.serialNumber = "";
    comp.softwareVersion = "2.0";
    p.commonProps.componentInfo = {std::move(comp)};
    p.sensorType = sensorTypeFromProp();
    if (p.sensorType == fp::FingerprintSensorType::POWER_BUTTON) {
        fp::SensorLocation defaultLoc;
        defaultLoc.display = "";
        defaultLoc.sensorLocationX = 1080;
        defaultLoc.sensorLocationY = 732;
        defaultLoc.sensorRadius = 122;
        fp::SensorLocation localLoc = defaultLoc;
        localLoc.display = "local:0";
        p.sensorLocations = {std::move(defaultLoc), std::move(localLoc)};
    } else {
        fp::SensorLocation loc;
        p.sensorLocations = {loc};
    }
    p.supportsNavigationGestures = false;
    p.supportsDetectInteraction = false;
    p.halHandlesDisplayTouches = false;
    p.halControlsIllumination = false;
    *out = {p};
    return ndk::ScopedAStatus::ok();
}

ndk::ScopedAStatus DirectFingerprintService::createSession(
        int32_t sensorId, int32_t userId, const std::shared_ptr<fp::ISessionCallback>& cb,
        std::shared_ptr<fp::ISession>* out) {
    LOG(INFO) << "createSession (direct) sensor=" << sensorId << " user=" << userId;
    if (sensorId != kSensorId || userId < 0 || cb == nullptr) {
        LOG(ERROR) << "createSession: rejected sensor=" << sensorId << " user=" << userId
                   << " callback=" << (cb != nullptr);
        return ndk::ScopedAStatus::fromExceptionCode(EX_ILLEGAL_ARGUMENT);
    }

    std::shared_ptr<DirectSession> session;
    {
        std::lock_guard<std::mutex> guard(lock_);
        if (auto prev = activeSession_.lock()) {
            prev->deactivate();
        }
        auto& lockout = lockouts_[userId];
        if (!lockout) {
            lockout = std::make_shared<LockoutTracker>(userId);
        }
        session = ndk::SharedRefBase::make<DirectSession>(backend_, userId, cb, lockout);
        session->attach();
        activeSession_ = session;
    }
    *out = session;
    return ndk::ScopedAStatus::ok();
}

}
