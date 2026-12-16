/*
 * SPDX-FileCopyrightText: 2026 The LineageOS Project
 * SPDX-License-Identifier: Apache-2.0
 */
#pragma once

#include <aidl/android/hardware/security/sharedsecret/BnSharedSecret.h>

#include <memory>
#include <vector>

#include "KeyMintTaClient.h"

namespace mindone::keymint {

class MindOneSharedSecret
    : public ::aidl::android::hardware::security::sharedsecret::BnSharedSecret {
  public:
    explicit MindOneSharedSecret(std::shared_ptr<KeyMintTaClient> client);
    ~MindOneSharedSecret() override = default;

    ::ndk::ScopedAStatus getSharedSecretParameters(
        ::aidl::android::hardware::security::sharedsecret::SharedSecretParameters* params) override;

    ::ndk::ScopedAStatus computeSharedSecret(
        const std::vector<
            ::aidl::android::hardware::security::sharedsecret::SharedSecretParameters>& params,
        std::vector<uint8_t>* sharingCheck) override;

  private:
    std::shared_ptr<KeyMintTaClient> client_;
};

}
