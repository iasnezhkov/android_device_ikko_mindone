/*
 * SPDX-FileCopyrightText: 2026 The LineageOS Project
 * SPDX-License-Identifier: Apache-2.0
 */
#include "RemotelyProvisionedComponent.h"

#include "AidlConvert.h"

namespace mindone::keymint {

using ::aidl::android::hardware::security::keymint::DeviceInfo;
using ::aidl::android::hardware::security::keymint::MacedPublicKey;
using ::aidl::android::hardware::security::keymint::ProtectedData;
using ::aidl::android::hardware::security::keymint::RpcHardwareInfo;

MindOneRemotelyProvisionedComponent::MindOneRemotelyProvisionedComponent(
    std::shared_ptr<KeyMintTaClient> client)
    : client_(std::move(client)) {}

::ndk::ScopedAStatus MindOneRemotelyProvisionedComponent::getHardwareInfo(RpcHardwareInfo* info) {
    if (info == nullptr) {
        return kmErrorToStatus(kKmErrorOutputParameterNull);
    }
    KmRkpHardwareInfo res{};
    const int32_t err = client_->rkpGetHardwareInfo(&res);
    if (err != kKmErrorOk) {
        return kmErrorToStatus(err);
    }
    info->versionNumber = res.version_number;
    info->rpcAuthorName = "TrustKernel";
    info->supportedEekCurve = res.supported_eek_curve;
    return ::ndk::ScopedAStatus::ok();
}

::ndk::ScopedAStatus MindOneRemotelyProvisionedComponent::generateEcdsaP256KeyPair(
    bool testMode,
    MacedPublicKey* macedPublicKey,
    std::vector<uint8_t>* privateKeyHandle) {
    if (macedPublicKey == nullptr || privateKeyHandle == nullptr) {
        return kmErrorToStatus(kKmErrorOutputParameterNull);
    }
    KmRkpKeyPairResult res{};
    const int32_t err = client_->rkpGenerateEcdsaP256KeyPair(testMode, &res);
    if (err != kKmErrorOk) {
        return kmErrorToStatus(err);
    }
    macedPublicKey->macedKey = std::move(res.maced_public_key);
    *privateKeyHandle = std::move(res.private_key_handle);
    return ::ndk::ScopedAStatus::ok();
}

::ndk::ScopedAStatus MindOneRemotelyProvisionedComponent::generateCertificateRequest(
    bool testMode,
    const std::vector<MacedPublicKey>& keysToSign,
    const std::vector<uint8_t>& endpointEncryptionCertChain,
    const std::vector<uint8_t>& challenge,
    DeviceInfo* deviceInfo,
    ProtectedData* protectedData,
    std::vector<uint8_t>* keysToSignMac) {
    if (deviceInfo == nullptr || protectedData == nullptr || keysToSignMac == nullptr) {
        return kmErrorToStatus(kKmErrorOutputParameterNull);
    }
    std::vector<std::vector<uint8_t>> raw_keys;
    raw_keys.reserve(keysToSign.size());
    for (const auto& k : keysToSign) {
        raw_keys.push_back(k.macedKey);
    }
    KmRkpCsrResult res{};
    const int32_t err = client_->rkpGenerateCertificateRequest(
        testMode,
        raw_keys,
        endpointEncryptionCertChain,
        challenge,
        &res);
    if (err != kKmErrorOk) {
        return kmErrorToStatus(err);
    }
    deviceInfo->deviceInfo = std::move(res.device_info);
    protectedData->protectedData = std::move(res.protected_data);
    *keysToSignMac = std::move(res.keys_to_sign_mac);
    return ::ndk::ScopedAStatus::ok();
}

}
