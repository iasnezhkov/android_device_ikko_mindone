/*
 * SPDX-FileCopyrightText: 2026 The LineageOS Project
 * SPDX-License-Identifier: Apache-2.0
 */
#pragma once

#include <aidl/android/hardware/security/secureclock/BnSecureClock.h>

#include <memory>

#include "KeyMintTaClient.h"

namespace mindone::keymint {

class MindOneSecureClock : public ::aidl::android::hardware::security::secureclock::BnSecureClock {
  public:
    explicit MindOneSecureClock(std::shared_ptr<KeyMintTaClient> client);
    ~MindOneSecureClock() override = default;

    ::ndk::ScopedAStatus generateTimeStamp(
        int64_t challenge,
        ::aidl::android::hardware::security::secureclock::TimeStampToken* token) override;

  private:
    std::shared_ptr<KeyMintTaClient> client_;
};

}
