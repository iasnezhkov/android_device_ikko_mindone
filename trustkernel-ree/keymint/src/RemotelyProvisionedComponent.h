/*
 * SPDX-FileCopyrightText: 2026 The LineageOS Project
 * SPDX-License-Identifier: Apache-2.0
 */
#pragma once

#include <aidl/android/hardware/security/keymint/BnRemotelyProvisionedComponent.h>

#include <memory>
#include <vector>

#include "KeyMintTaClient.h"

namespace mindone::keymint {

class MindOneRemotelyProvisionedComponent
    : public ::aidl::android::hardware::security::keymint::BnRemotelyProvisionedComponent {
  public:
    explicit MindOneRemotelyProvisionedComponent(std::shared_ptr<KeyMintTaClient> client);
    ~MindOneRemotelyProvisionedComponent() override = default;

    ::ndk::ScopedAStatus getHardwareInfo(
        ::aidl::android::hardware::security::keymint::RpcHardwareInfo* info) override;

    ::ndk::ScopedAStatus generateEcdsaP256KeyPair(
        bool testMode,
        ::aidl::android::hardware::security::keymint::MacedPublicKey* macedPublicKey,
        std::vector<uint8_t>* privateKeyHandle) override;

    ::ndk::ScopedAStatus generateCertificateRequest(
        bool testMode,
        const std::vector<::aidl::android::hardware::security::keymint::MacedPublicKey>&
            keysToSign,
        const std::vector<uint8_t>& endpointEncryptionCertChain,
        const std::vector<uint8_t>& challenge,
        ::aidl::android::hardware::security::keymint::DeviceInfo* deviceInfo,
        ::aidl::android::hardware::security::keymint::ProtectedData* protectedData,
        std::vector<uint8_t>* keysToSignMac) override;

  private:
    std::shared_ptr<KeyMintTaClient> client_;
};

}
