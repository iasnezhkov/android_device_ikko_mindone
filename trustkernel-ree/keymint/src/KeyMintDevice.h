/*
 * SPDX-FileCopyrightText: 2026 The LineageOS Project
 * SPDX-License-Identifier: Apache-2.0
 */
#pragma once

#include <aidl/android/hardware/security/keymint/BnKeyMintDevice.h>
#include <aidl/android/hardware/security/keymint/BnKeyMintOperation.h>

#include <cstdint>
#include <memory>
#include <mutex>
#include <optional>
#include <vector>

#include "KeyMintOperationState.h"
#include "KeyMintTaClient.h"

namespace mindone::keymint {

class MindOneKeyMintOperation
    : public ::aidl::android::hardware::security::keymint::BnKeyMintOperation {
  public:
    MindOneKeyMintOperation(std::shared_ptr<KeyMintTaClient> client, uint64_t op_handle);
    ~MindOneKeyMintOperation() override;

    ::ndk::ScopedAStatus updateAad(
        const std::vector<uint8_t>& input,
        const std::optional<::aidl::android::hardware::security::keymint::HardwareAuthToken>&
            authToken,
        const std::optional<::aidl::android::hardware::security::secureclock::TimeStampToken>&
            timeStampToken) override;

    ::ndk::ScopedAStatus update(
        const std::vector<uint8_t>& input,
        const std::optional<::aidl::android::hardware::security::keymint::HardwareAuthToken>&
            authToken,
        const std::optional<::aidl::android::hardware::security::secureclock::TimeStampToken>&
            timeStampToken,
        std::vector<uint8_t>* out) override;

    ::ndk::ScopedAStatus finish(
        const std::optional<std::vector<uint8_t>>& input,
        const std::optional<std::vector<uint8_t>>& signature,
        const std::optional<::aidl::android::hardware::security::keymint::HardwareAuthToken>&
            authToken,
        const std::optional<::aidl::android::hardware::security::secureclock::TimeStampToken>&
            timeStampToken,
        const std::optional<std::vector<uint8_t>>& confirmationToken,
        std::vector<uint8_t>* out) override;

    ::ndk::ScopedAStatus abort() override;

  private:
    std::mutex op_mutex_;
    std::shared_ptr<KeyMintTaClient> client_;
    KeyMintOperationState op_;
};

class MindOneKeyMintDevice : public ::aidl::android::hardware::security::keymint::BnKeyMintDevice {
  public:
    MindOneKeyMintDevice(
        std::shared_ptr<KeyMintTaClient> client,
        ::aidl::android::hardware::security::keymint::SecurityLevel security_level);
    ~MindOneKeyMintDevice() override = default;

    std::shared_ptr<KeyMintTaClient> client() const {
        return client_;
    }

    bool ensureConfigured(unsigned int max_attempts, unsigned int retry_delay_ms);

    ::ndk::ScopedAStatus getHardwareInfo(
        ::aidl::android::hardware::security::keymint::KeyMintHardwareInfo* info) override;

    ::ndk::ScopedAStatus addRngEntropy(const std::vector<uint8_t>& data) override;

    ::ndk::ScopedAStatus generateKey(
        const std::vector<::aidl::android::hardware::security::keymint::KeyParameter>& keyParams,
        const std::optional<::aidl::android::hardware::security::keymint::AttestationKey>&
            attestationKey,
        ::aidl::android::hardware::security::keymint::KeyCreationResult* creationResult) override;

    ::ndk::ScopedAStatus importKey(
        const std::vector<::aidl::android::hardware::security::keymint::KeyParameter>& keyParams,
        ::aidl::android::hardware::security::keymint::KeyFormat keyFormat,
        const std::vector<uint8_t>& keyData,
        const std::optional<::aidl::android::hardware::security::keymint::AttestationKey>&
            attestationKey,
        ::aidl::android::hardware::security::keymint::KeyCreationResult* creationResult) override;

    ::ndk::ScopedAStatus importWrappedKey(
        const std::vector<uint8_t>& wrappedKeyData,
        const std::vector<uint8_t>& wrappingKeyBlob,
        const std::vector<uint8_t>& maskingKey,
        const std::vector<::aidl::android::hardware::security::keymint::KeyParameter>&
            unwrappingParams,
        int64_t passwordSid,
        int64_t biometricSid,
        ::aidl::android::hardware::security::keymint::KeyCreationResult* creationResult) override;

    ::ndk::ScopedAStatus upgradeKey(
        const std::vector<uint8_t>& keyBlobToUpgrade,
        const std::vector<::aidl::android::hardware::security::keymint::KeyParameter>&
            upgradeParams,
        std::vector<uint8_t>* keyBlob) override;

    ::ndk::ScopedAStatus deleteKey(const std::vector<uint8_t>& keyBlob) override;
    ::ndk::ScopedAStatus deleteAllKeys() override;
    ::ndk::ScopedAStatus destroyAttestationIds() override;

    ::ndk::ScopedAStatus begin(
        ::aidl::android::hardware::security::keymint::KeyPurpose purpose,
        const std::vector<uint8_t>& keyBlob,
        const std::vector<::aidl::android::hardware::security::keymint::KeyParameter>& params,
        const std::optional<::aidl::android::hardware::security::keymint::HardwareAuthToken>&
            authToken,
        ::aidl::android::hardware::security::keymint::BeginResult* result) override;

    ::ndk::ScopedAStatus deviceLocked(
        bool passwordOnly,
        const std::optional<::aidl::android::hardware::security::secureclock::TimeStampToken>&
            timestampToken) override;

    ::ndk::ScopedAStatus earlyBootEnded() override;

    ::ndk::ScopedAStatus convertStorageKeyToEphemeral(
        const std::vector<uint8_t>& storageKeyBlob,
        std::vector<uint8_t>* ephemeralKeyBlob) override;

    ::ndk::ScopedAStatus getKeyCharacteristics(
        const std::vector<uint8_t>& keyBlob,
        const std::vector<uint8_t>& appId,
        const std::vector<uint8_t>& appData,
        std::vector<::aidl::android::hardware::security::keymint::KeyCharacteristics>*
            characteristics) override;

  private:
    std::shared_ptr<KeyMintTaClient> client_;
    ::aidl::android::hardware::security::keymint::SecurityLevel security_level_;
    bool configured_ok_ = false;
};

}
