/*
 * SPDX-FileCopyrightText: 2026 The LineageOS Project
 * SPDX-License-Identifier: Apache-2.0
 */
#include "SecureClock.h"

#include "AidlConvert.h"

namespace mindone::keymint {

using ::aidl::android::hardware::security::secureclock::TimeStampToken;

MindOneSecureClock::MindOneSecureClock(std::shared_ptr<KeyMintTaClient> client)
    : client_(std::move(client)) {}

::ndk::ScopedAStatus MindOneSecureClock::generateTimeStamp(
    int64_t challenge,
    TimeStampToken* token) {
    if (token == nullptr) {
        return kmErrorToStatus(kKmErrorOutputParameterNull);
    }
    KmVerificationToken out{};
    const int32_t err =
        client_->verifyAuthorization(static_cast<uint64_t>(challenge), {}, std::nullopt, &out);
    if (err != kKmErrorOk) {
        return kmErrorToStatus(err);
    }
    *token = kmVerificationTokenToAidl(out);
    return ::ndk::ScopedAStatus::ok();
}

}
