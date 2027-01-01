/*
 * SPDX-FileCopyrightText: 2026 The LineageOS Project
 * SPDX-License-Identifier: Apache-2.0
 */
#define LOG_TAG "mindone-keymint"

#include "KeyMintDevice.h"

#include <android-base/logging.h>
#include <unistd.h>

#include "AidlConvert.h"

namespace mindone::keymint {

using ::aidl::android::hardware::security::keymint::AttestationKey;
using ::aidl::android::hardware::security::keymint::BeginResult;
using ::aidl::android::hardware::security::keymint::HardwareAuthToken;
using ::aidl::android::hardware::security::keymint::KeyCharacteristics;
using ::aidl::android::hardware::security::keymint::KeyCreationResult;
using ::aidl::android::hardware::security::keymint::KeyFormat;
using ::aidl::android::hardware::security::keymint::KeyMintHardwareInfo;
using ::aidl::android::hardware::security::keymint::KeyParameter;
using ::aidl::android::hardware::security::keymint::KeyPurpose;
using ::aidl::android::hardware::security::keymint::SecurityLevel;
using ::aidl::android::hardware::security::secureclock::TimeStampToken;

namespace {

constexpr uint32_t kTagConfirmationToken = 0x900003EDu;

}

MindOneKeyMintOperation::MindOneKeyMintOperation(
    std::shared_ptr<KeyMintTaClient> client,
    uint64_t op_handle)
    : client_(std::move(client)), op_(op_handle) {}

MindOneKeyMintOperation::~MindOneKeyMintOperation() {
    std::lock_guard<std::mutex> lock(op_mutex_);
    if (op_.active() && client_) {
        client_->abort(op_.release());
    }
}

::ndk::ScopedAStatus MindOneKeyMintOperation::updateAad(
    const std::vector<uint8_t>& input,
    const std::optional<HardwareAuthToken>& authToken,
    const std::optional<TimeStampToken>&) {
    std::lock_guard<std::mutex> lock(op_mutex_);
    if (!op_.active() || !client_) {
        return kmErrorToStatus(kKmErrorInvalidOperationHandle);
    }
    std::vector<KmParam> params;
    params.push_back(KmParam::makeBytes(kTagAssociatedData, input));
    KmUpdateResult res{};
    const int32_t err =
        client_->update(op_.handle(), params, {}, aidlAuthTokenToKm(authToken), &res);
    const KeyMintUpdateOutcome outcome = op_.onUpdateAad(err);
    if (outcome.abort_handle != 0u) {
        client_->abort(outcome.abort_handle);
    }
    return kmErrorToStatus(outcome.error);
}

::ndk::ScopedAStatus MindOneKeyMintOperation::update(
    const std::vector<uint8_t>& input,
    const std::optional<HardwareAuthToken>& authToken,
    const std::optional<TimeStampToken>&,
    std::vector<uint8_t>* out) {
    if (out == nullptr) {
        return kmErrorToStatus(kKmErrorOutputParameterNull);
    }
    std::lock_guard<std::mutex> lock(op_mutex_);
    if (!op_.active() || !client_) {
        return kmErrorToStatus(kKmErrorInvalidOperationHandle);
    }
    KmUpdateResult res{};
    const int32_t err =
        client_->update(op_.handle(), {}, input, aidlAuthTokenToKm(authToken), &res);
    const KeyMintUpdateOutcome outcome = op_.onUpdate(err, res.input_consumed, input.size());
    if (outcome.abort_handle != 0u) {
        client_->abort(outcome.abort_handle);
    }
    if (outcome.error != kKmErrorOk) {
        return kmErrorToStatus(outcome.error);
    }
    *out = std::move(res.output);
    return ::ndk::ScopedAStatus::ok();
}

::ndk::ScopedAStatus MindOneKeyMintOperation::finish(
    const std::optional<std::vector<uint8_t>>& input,
    const std::optional<std::vector<uint8_t>>& signature,
    const std::optional<HardwareAuthToken>& authToken,
    const std::optional<TimeStampToken>&,
    const std::optional<std::vector<uint8_t>>& confirmationToken,
    std::vector<uint8_t>* out) {
    if (out == nullptr) {
        return kmErrorToStatus(kKmErrorOutputParameterNull);
    }
    std::lock_guard<std::mutex> lock(op_mutex_);
    if (!op_.active() || !client_) {
        return kmErrorToStatus(kKmErrorInvalidOperationHandle);
    }
    std::vector<KmParam> params;
    if (confirmationToken.has_value() && !confirmationToken->empty()) {
        params.push_back(KmParam::makeBytes(kTagConfirmationToken, *confirmationToken));
    }
    const std::vector<uint8_t> empty;
    const auto& in_bytes = input.has_value() ? *input : empty;
    const auto& sig_bytes = signature.has_value() ? *signature : empty;

    KmFinishResult res{};
    const int32_t err = client_->finish(
        op_.release(),
        params,
        in_bytes,
        sig_bytes,
        aidlAuthTokenToKm(authToken),
        &res);
    if (err != kKmErrorOk) {
        return kmErrorToStatus(err);
    }
    *out = std::move(res.output);
    return ::ndk::ScopedAStatus::ok();
}

::ndk::ScopedAStatus MindOneKeyMintOperation::abort() {
    std::lock_guard<std::mutex> lock(op_mutex_);
    const uint64_t handle = op_.release();
    if (handle == 0u || !client_) {
        return ::ndk::ScopedAStatus::ok();
    }
    return kmErrorToStatus(client_->abort(handle));
}

MindOneKeyMintDevice::MindOneKeyMintDevice(
    std::shared_ptr<KeyMintTaClient> client,
    SecurityLevel security_level)
    : client_(std::move(client)), security_level_(security_level) {
    const std::vector<KmParam> boot_params = buildBootConfigureParams();
    const int32_t err = client_->configure(boot_params);
    configured_ok_ = (err == kKmErrorOk);
    if (!configured_ok_) {
        LOG(WARNING) << "KeyMint TA initial configure returned " << err;
    }
}

bool MindOneKeyMintDevice::ensureConfigured(unsigned int max_attempts, unsigned int retry_delay_ms) {
    if (configured_ok_) {
        return true;
    }
    const std::vector<KmParam> boot_params = buildBootConfigureParams();
    for (unsigned int attempt = 0; attempt < max_attempts; ++attempt) {
        const int32_t err = client_->configure(boot_params);
        if (err == kKmErrorOk) {
            configured_ok_ = true;
            LOG(INFO) << "KeyMint TA configured on retry attempt " << (attempt + 1u);
            return true;
        }
        LOG(WARNING) << "KeyMint TA configure retry " << (attempt + 1u) << "/" << max_attempts
                     << " returned " << err;
        if (attempt + 1u < max_attempts && retry_delay_ms > 0u) {
            ::usleep(retry_delay_ms * 1000u);
        }
    }
    return false;
}

::ndk::ScopedAStatus MindOneKeyMintDevice::getHardwareInfo(KeyMintHardwareInfo* info) {
    if (info == nullptr) {
        return kmErrorToStatus(kKmErrorOutputParameterNull);
    }
    info->versionNumber = 1;
    info->securityLevel = security_level_;
    info->keyMintName = "HardwareKeymintDevice";
    info->keyMintAuthorName = "TrustKernel";
    info->timestampTokenRequired = false;
    return ::ndk::ScopedAStatus::ok();
}

::ndk::ScopedAStatus MindOneKeyMintDevice::addRngEntropy(const std::vector<uint8_t>& data) {
    return kmErrorToStatus(client_->addRngEntropy(data));
}

::ndk::ScopedAStatus MindOneKeyMintDevice::generateKey(
    const std::vector<KeyParameter>& keyParams,
    const std::optional<AttestationKey>& attestationKey,
    KeyCreationResult* creationResult) {
    if (creationResult == nullptr) {
        return kmErrorToStatus(kKmErrorOutputParameterNull);
    }
    std::vector<KmParam> km_params;
    std::optional<KmAttestationKey> km_att;
    if (!aidlParamsToKm(keyParams, &km_params) || !aidlAttestationKeyToKm(attestationKey, &km_att)) {
        return kmErrorToStatus(kKmErrorInvalidArgument);
    }
    KmKeyCreationResult res{};
    const int32_t err = client_->generateKey(km_params, km_att, &res);
    if (err != kKmErrorOk) {
        return kmErrorToStatus(err);
    }
    creationResult->keyBlob = std::move(res.key_blob);
    creationResult->keyCharacteristics =
        kmCharacteristicsToAidl(security_level_, res.characteristics, true);
    creationResult->certificateChain = kmCertChainToAidl(res.cert_chain);
    return ::ndk::ScopedAStatus::ok();
}

::ndk::ScopedAStatus MindOneKeyMintDevice::importKey(
    const std::vector<KeyParameter>& keyParams,
    KeyFormat keyFormat,
    const std::vector<uint8_t>& keyData,
    const std::optional<AttestationKey>& attestationKey,
    KeyCreationResult* creationResult) {
    if (creationResult == nullptr) {
        return kmErrorToStatus(kKmErrorOutputParameterNull);
    }
    std::vector<KmParam> km_params;
    std::optional<KmAttestationKey> km_att;
    if (!aidlParamsToKm(keyParams, &km_params) || !aidlAttestationKeyToKm(attestationKey, &km_att)) {
        return kmErrorToStatus(kKmErrorInvalidArgument);
    }
    KmKeyCreationResult res{};
    const int32_t err = client_->importKey(
        km_params,
        static_cast<uint32_t>(keyFormat),
        keyData,
        km_att,
        &res);
    if (err != kKmErrorOk) {
        return kmErrorToStatus(err);
    }
    creationResult->keyBlob = std::move(res.key_blob);
    creationResult->keyCharacteristics =
        kmCharacteristicsToAidl(security_level_, res.characteristics, true);
    creationResult->certificateChain = kmCertChainToAidl(res.cert_chain);
    return ::ndk::ScopedAStatus::ok();
}

::ndk::ScopedAStatus MindOneKeyMintDevice::importWrappedKey(
    const std::vector<uint8_t>& wrappedKeyData,
    const std::vector<uint8_t>& wrappingKeyBlob,
    const std::vector<uint8_t>& maskingKey,
    const std::vector<KeyParameter>& unwrappingParams,
    int64_t passwordSid,
    int64_t biometricSid,
    KeyCreationResult* creationResult) {
    if (creationResult == nullptr) {
        return kmErrorToStatus(kKmErrorOutputParameterNull);
    }
    std::vector<KmParam> km_params;
    if (!aidlParamsToKm(unwrappingParams, &km_params)) {
        return kmErrorToStatus(kKmErrorInvalidArgument);
    }
    KmKeyCreationResult res{};
    const int32_t err = client_->importWrappedKey(
        wrappedKeyData,
        wrappingKeyBlob,
        maskingKey,
        km_params,
        static_cast<uint64_t>(passwordSid),
        static_cast<uint64_t>(biometricSid),
        &res);
    if (err != kKmErrorOk) {
        return kmErrorToStatus(err);
    }
    creationResult->keyBlob = std::move(res.key_blob);
    creationResult->keyCharacteristics =
        kmCharacteristicsToAidl(security_level_, res.characteristics, true);
    creationResult->certificateChain.clear();
    return ::ndk::ScopedAStatus::ok();
}

::ndk::ScopedAStatus MindOneKeyMintDevice::upgradeKey(
    const std::vector<uint8_t>& keyBlobToUpgrade,
    const std::vector<KeyParameter>& upgradeParams,
    std::vector<uint8_t>* keyBlob) {
    if (keyBlob == nullptr) {
        return kmErrorToStatus(kKmErrorOutputParameterNull);
    }
    std::vector<KmParam> km_params;
    if (!aidlParamsToKm(upgradeParams, &km_params)) {
        return kmErrorToStatus(kKmErrorInvalidArgument);
    }
    return kmErrorToStatus(client_->upgradeKey(keyBlobToUpgrade, km_params, keyBlob));
}

::ndk::ScopedAStatus MindOneKeyMintDevice::deleteKey(const std::vector<uint8_t>& keyBlob) {
    return kmErrorToStatus(client_->deleteKey(keyBlob));
}

::ndk::ScopedAStatus MindOneKeyMintDevice::deleteAllKeys() {
    return kmErrorToStatus(client_->deleteAllKeys());
}

::ndk::ScopedAStatus MindOneKeyMintDevice::destroyAttestationIds() {
    return kmErrorToStatus(kKmErrorUnimplemented);
}

::ndk::ScopedAStatus MindOneKeyMintDevice::begin(
    KeyPurpose purpose,
    const std::vector<uint8_t>& keyBlob,
    const std::vector<KeyParameter>& params,
    const std::optional<HardwareAuthToken>& authToken,
    BeginResult* result) {
    if (result == nullptr) {
        return kmErrorToStatus(kKmErrorOutputParameterNull);
    }
    std::vector<KmParam> km_params;
    if (!aidlParamsToKm(params, &km_params)) {
        return kmErrorToStatus(kKmErrorInvalidArgument);
    }
    KmBeginResult res{};
    const int32_t err = client_->begin(
        static_cast<uint32_t>(purpose),
        keyBlob,
        km_params,
        aidlAuthTokenToKm(authToken),
        &res);
    if (err != kKmErrorOk) {
        return kmErrorToStatus(err);
    }
    result->challenge = static_cast<int64_t>(res.operation_handle);
    result->params = kmParamsToAidl(res.out_params);
    result->operation = ::ndk::SharedRefBase::make<MindOneKeyMintOperation>(
        client_, res.operation_handle);
    return ::ndk::ScopedAStatus::ok();
}

::ndk::ScopedAStatus MindOneKeyMintDevice::deviceLocked(
    bool passwordOnly,
    const std::optional<TimeStampToken>& timestampToken) {
    if (timestampToken.has_value() && !timestampToken->mac.empty() &&
        timestampToken->mac.size() != kVerificationTokenMacBytes) {
        return kmErrorToStatus(kKmErrorInvalidArgument);
    }
    return kmErrorToStatus(
        client_->deviceLocked(passwordOnly, aidlTimeStampTokenToKm(timestampToken)));
}

::ndk::ScopedAStatus MindOneKeyMintDevice::earlyBootEnded() {
    return kmErrorToStatus(client_->earlyBootEnded());
}

::ndk::ScopedAStatus MindOneKeyMintDevice::convertStorageKeyToEphemeral(
    const std::vector<uint8_t>& storageKeyBlob,
    std::vector<uint8_t>* ephemeralKeyBlob) {
    if (ephemeralKeyBlob == nullptr) {
        return kmErrorToStatus(kKmErrorOutputParameterNull);
    }
    return kmErrorToStatus(
        client_->convertStorageKeyToEphemeral(storageKeyBlob, ephemeralKeyBlob));
}

::ndk::ScopedAStatus MindOneKeyMintDevice::getKeyCharacteristics(
    const std::vector<uint8_t>& keyBlob,
    const std::vector<uint8_t>& appId,
    const std::vector<uint8_t>& appData,
    std::vector<KeyCharacteristics>* characteristics) {
    if (characteristics == nullptr) {
        return kmErrorToStatus(kKmErrorOutputParameterNull);
    }
    KmCharacteristics chars{};
    const int32_t err = client_->getKeyCharacteristics(keyBlob, appId, appData, &chars);
    if (err != kKmErrorOk) {
        return kmErrorToStatus(err);
    }
    *characteristics = kmCharacteristicsToAidl(security_level_, chars, false);
    return ::ndk::ScopedAStatus::ok();
}

}
