/*
 * SPDX-FileCopyrightText: 2026 The LineageOS Project
 * SPDX-License-Identifier: Apache-2.0
 */
#pragma once

#include <aidl/android/hardware/gatekeeper/BnGatekeeper.h>

#include <memory>
#include <vector>

#include "GatekeeperWire.h"

namespace mindone {

class MindOneGatekeeper : public ::aidl::android::hardware::gatekeeper::BnGatekeeper {
  public:
    static std::shared_ptr<MindOneGatekeeper> open();
    explicit MindOneGatekeeper(MindOneGkHandle* handle);
    ~MindOneGatekeeper() override;

    ::ndk::ScopedAStatus enroll(
        int32_t uid,
        const std::vector<uint8_t>& currentPasswordHandle,
        const std::vector<uint8_t>& currentPassword,
        const std::vector<uint8_t>& desiredPassword,
        ::aidl::android::hardware::gatekeeper::GatekeeperEnrollResponse* out) override;

    ::ndk::ScopedAStatus verify(
        int32_t uid,
        int64_t challenge,
        const std::vector<uint8_t>& enrolledPasswordHandle,
        const std::vector<uint8_t>& providedPassword,
        ::aidl::android::hardware::gatekeeper::GatekeeperVerifyResponse* out) override;

    ::ndk::ScopedAStatus deleteUser(int32_t uid) override;
    ::ndk::ScopedAStatus deleteAllUsers() override;

  private:
    MindOneGkHandle* handle_;
};

}
