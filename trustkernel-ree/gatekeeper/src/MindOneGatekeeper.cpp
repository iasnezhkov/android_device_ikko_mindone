/*
 * SPDX-FileCopyrightText: 2026 The LineageOS Project
 * SPDX-License-Identifier: Apache-2.0
 */
#define LOG_TAG "mindone-gatekeeper-open"

#include "MindOneGatekeeper.h"

#include <android-base/logging.h>

#include <atomic>

namespace mindone {

using ::aidl::android::hardware::gatekeeper::GatekeeperEnrollResponse;
using ::aidl::android::hardware::gatekeeper::GatekeeperVerifyResponse;
using ::aidl::android::hardware::gatekeeper::IGatekeeper;
using ::aidl::android::hardware::security::keymint::HardwareAuthenticatorType;
using ::aidl::android::hardware::security::keymint::HardwareAuthToken;

namespace {

const uint8_t* bytesOrNull(const std::vector<uint8_t>& v) {
    return v.empty() ? nullptr : v.data();
}

::ndk::ScopedAStatus serviceFailure(int32_t code) {
    return ::ndk::ScopedAStatus(AStatus_fromServiceSpecificError(code));
}

void secureZero(void* ptr, size_t len) {
    volatile uint8_t* p = static_cast<volatile uint8_t*>(ptr);
    while (len-- > 0) {
        *p++ = 0;
    }
    std::atomic_signal_fence(std::memory_order_seq_cst);
}

template <typename T>
struct ScopedZeroize {
    T& ref;
    ~ScopedZeroize() {
        secureZero(&ref, sizeof(ref));
    }
};

}

std::shared_ptr<MindOneGatekeeper> MindOneGatekeeper::open() {
    MindOneGkHandle* h = mindone_gk_open();
    if (h == nullptr) {
        LOG(ERROR) << "failed to open TrustKernel Gatekeeper TA session";
        return nullptr;
    }
    return ::ndk::SharedRefBase::make<MindOneGatekeeper>(h);
}

MindOneGatekeeper::MindOneGatekeeper(MindOneGkHandle* handle) : handle_(handle) {}

MindOneGatekeeper::~MindOneGatekeeper() {
    if (handle_ != nullptr) {
        mindone_gk_close(handle_);
        handle_ = nullptr;
    }
}

::ndk::ScopedAStatus MindOneGatekeeper::enroll(
    int32_t uid,
    const std::vector<uint8_t>& currentPasswordHandle,
    const std::vector<uint8_t>& currentPassword,
    const std::vector<uint8_t>& desiredPassword,
    GatekeeperEnrollResponse* out) {
    if (out == nullptr || handle_ == nullptr) {
        return serviceFailure(IGatekeeper::ERROR_GENERAL_FAILURE);
    }

    MindOneGkEnrollResult res{};
    ScopedZeroize<MindOneGkEnrollResult> res_guard{res};
    mindone_gk_enroll(
        handle_,
        static_cast<uint32_t>(uid),
        bytesOrNull(currentPasswordHandle),
        currentPasswordHandle.size(),
        bytesOrNull(currentPassword),
        currentPassword.size(),
        bytesOrNull(desiredPassword),
        desiredPassword.size(),
        &res);

    if (res.status == MINDONE_GK_ERROR_RETRY_TIMEOUT) {
        *out = {IGatekeeper::ERROR_RETRY_TIMEOUT, res.timeout_ms, 0, {}};
        return ::ndk::ScopedAStatus::ok();
    }
    if (res.status != MINDONE_GK_STATUS_OK) {
        return serviceFailure(IGatekeeper::ERROR_GENERAL_FAILURE);
    }

    *out = {
        IGatekeeper::STATUS_OK,
        0,
        res.secure_user_id,
        std::vector<uint8_t>(res.handle, res.handle + MINDONE_GK_HANDLE_SIZE),
    };
    return ::ndk::ScopedAStatus::ok();
}

::ndk::ScopedAStatus MindOneGatekeeper::verify(
    int32_t uid,
    int64_t challenge,
    const std::vector<uint8_t>& enrolledPasswordHandle,
    const std::vector<uint8_t>& providedPassword,
    GatekeeperVerifyResponse* out) {
    if (out == nullptr || handle_ == nullptr) {
        return serviceFailure(IGatekeeper::ERROR_GENERAL_FAILURE);
    }

    MindOneGkVerifyResult res{};
    ScopedZeroize<MindOneGkVerifyResult> res_guard{res};
    mindone_gk_verify(
        handle_,
        static_cast<uint32_t>(uid),
        static_cast<uint64_t>(challenge),
        bytesOrNull(enrolledPasswordHandle),
        enrolledPasswordHandle.size(),
        bytesOrNull(providedPassword),
        providedPassword.size(),
        &res);

    if (res.status == MINDONE_GK_ERROR_RETRY_TIMEOUT) {
        *out = {IGatekeeper::ERROR_RETRY_TIMEOUT, res.timeout_ms, {}};
        return ::ndk::ScopedAStatus::ok();
    }
    if (res.status != MINDONE_GK_STATUS_OK && res.status != MINDONE_GK_STATUS_REENROLL) {
        return serviceFailure(IGatekeeper::ERROR_GENERAL_FAILURE);
    }

    HardwareAuthToken tok{};
    tok.challenge = res.token.challenge;
    tok.userId = res.token.user_id;
    tok.authenticatorId = res.token.authenticator_id;
    tok.authenticatorType = static_cast<HardwareAuthenticatorType>(res.token.authenticator_type);
    tok.timestamp.milliSeconds = res.token.timestamp_ms;
    tok.mac.assign(res.token.mac, res.token.mac + MINDONE_GK_MAC_SIZE);

    const int32_t statusCode =
        res.request_reenroll != 0 ? IGatekeeper::STATUS_REENROLL : IGatekeeper::STATUS_OK;
    *out = {statusCode, 0, std::move(tok)};
    return ::ndk::ScopedAStatus::ok();
}

::ndk::ScopedAStatus MindOneGatekeeper::deleteUser(int32_t) {
    return serviceFailure(IGatekeeper::ERROR_NOT_IMPLEMENTED);
}

::ndk::ScopedAStatus MindOneGatekeeper::deleteAllUsers() {
    return serviceFailure(IGatekeeper::ERROR_NOT_IMPLEMENTED);
}

}
