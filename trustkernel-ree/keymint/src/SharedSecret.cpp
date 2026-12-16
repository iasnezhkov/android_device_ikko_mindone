/*
 * SPDX-FileCopyrightText: 2026 The LineageOS Project
 * SPDX-License-Identifier: Apache-2.0
 */
#include "SharedSecret.h"

#include "AidlConvert.h"

namespace mindone::keymint {

using ::aidl::android::hardware::security::sharedsecret::SharedSecretParameters;

MindOneSharedSecret::MindOneSharedSecret(std::shared_ptr<KeyMintTaClient> client)
    : client_(std::move(client)) {}

::ndk::ScopedAStatus MindOneSharedSecret::getSharedSecretParameters(
    SharedSecretParameters* params) {
    if (params == nullptr) {
        return kmErrorToStatus(kKmErrorOutputParameterNull);
    }
    KmHmacSharingParams res{};
    const int32_t err = client_->getHmacSharingParameters(&res);
    if (err != kKmErrorOk) {
        return kmErrorToStatus(err);
    }
    *params = kmSharedSecretParamsToAidl(res);
    return ::ndk::ScopedAStatus::ok();
}

::ndk::ScopedAStatus MindOneSharedSecret::computeSharedSecret(
    const std::vector<SharedSecretParameters>& params,
    std::vector<uint8_t>* sharingCheck) {
    if (sharingCheck == nullptr) {
        return kmErrorToStatus(kKmErrorOutputParameterNull);
    }
    std::vector<KmHmacSharingParams> km_params;
    km_params.reserve(params.size());
    for (const auto& p : params) {
        km_params.push_back(aidlSharedSecretParamsToKm(p));
    }
    return kmErrorToStatus(client_->computeSharedHmac(km_params, sharingCheck));
}

}
