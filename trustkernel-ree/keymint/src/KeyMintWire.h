/*
 * SPDX-FileCopyrightText: 2026 The LineageOS Project
 * SPDX-License-Identifier: Apache-2.0
 */
#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <vector>

#include "KeyMintTypes.h"

namespace mindone::keymint {

bool validateParamSet(const std::vector<KmParam>& params);
bool validateWireBlob(const std::vector<uint8_t>& blob);
bool validateAttestationKey(const std::optional<KmAttestationKey>& attestation_key);
bool validateHmacSharingParams(const std::vector<KmHmacSharingParams>& params);
bool validateRkpCsrInputs(
    const std::vector<std::vector<uint8_t>>& keys_to_sign,
    const std::vector<uint8_t>& eek_chain,
    const std::vector<uint8_t>& challenge);

std::vector<uint8_t> encodeParamSet(const std::vector<KmParam>& params);
bool decodeParamSet(const uint8_t* data, size_t len, size_t* consumed, std::vector<KmParam>* out);
bool decodeCharacteristics(const uint8_t* data, size_t len, KmCharacteristics* out);

std::vector<uint8_t> encodeHwAuthToken(const std::optional<KmHwAuthToken>& token);

std::vector<uint8_t> encodeGenerateKeyReq(
    const std::vector<KmParam>& key_params,
    const std::optional<KmAttestationKey>& attestation_key);
bool decodeGenerateKeyResp(
    const uint8_t* data,
    size_t len,
    std::vector<uint8_t>* key_blob,
    std::vector<std::vector<uint8_t>>* cert_chain);

std::vector<uint8_t> encodeGetKeyCharacteristicsReq(
    const std::vector<uint8_t>& key_blob,
    const std::vector<uint8_t>& client_id,
    const std::vector<uint8_t>& app_data);

std::vector<uint8_t> encodeBeginReq(
    const std::vector<uint8_t>& key_blob,
    const std::vector<KmParam>& in_params,
    const std::vector<uint8_t>& auth_token);
bool decodeBeginResp(const uint8_t* data, size_t len, std::vector<KmParam>* out_params);

std::vector<uint8_t> encodeUpdateReq(
    const std::vector<uint8_t>& input,
    const std::vector<KmParam>& in_params,
    const std::vector<uint8_t>& auth_token);

std::vector<uint8_t> encodeFinishReq(
    const std::vector<uint8_t>& signature,
    const std::vector<KmParam>& in_params,
    const std::vector<uint8_t>& auth_token);
bool decodeFinishResp(const uint8_t* data, size_t len, KmFinishResult* out);

std::vector<uint8_t> encodeImportRawKeyReq(
    const std::vector<KmParam>& key_params,
    const std::vector<uint8_t>& raw_key);
std::vector<uint8_t> encodeImportRsaKeyReq(
    const std::vector<KmParam>& key_params,
    const std::optional<KmAttestationKey>& attestation_key,
    const RsaKeyComponents& rsa);
std::vector<uint8_t> encodeImportEcKeyReq(
    const std::vector<KmParam>& key_params,
    const std::optional<KmAttestationKey>& attestation_key,
    const EcKeyComponents& ec);
bool decodeImportKeyResp(
    const uint8_t* data,
    size_t len,
    bool expect_cert_chain,
    KmKeyCreationResult* out);

std::vector<uint8_t> encodeUpgradeKeyReq(
    const std::vector<KmParam>& upgrade_params,
    const std::vector<uint8_t>& key_blob);

bool decodeHmacSharingParamsResp(const uint8_t* data, size_t len, KmHmacSharingParams* out);
std::vector<uint8_t> encodeComputeSharedHmacReq(const std::vector<KmHmacSharingParams>& params);

std::vector<uint8_t> encodeVerifyAuthorizationReq(
    uint64_t challenge,
    const std::vector<KmParam>& params,
    const std::vector<uint8_t>& auth_token);
bool decodeVerifyAuthorizationResp(const uint8_t* data, size_t len, KmVerificationToken* out);

std::vector<uint8_t> encodeImportWrappedKeyReq(
    const std::vector<uint8_t>& wrapped_key,
    const std::vector<uint8_t>& wrapping_key,
    const std::vector<uint8_t>& masking_key,
    const std::vector<KmParam>& unwrapping_params,
    uint64_t password_sid,
    uint64_t biometric_sid);
bool decodeImportWrappedKeyResp(const uint8_t* data, size_t len, KmKeyCreationResult* out);

std::vector<uint8_t> encodeDeviceLockedReq(bool password_only, const KmVerificationToken& token);

bool decodeRkpKeyPairResp(const uint8_t* data, size_t len, KmRkpKeyPairResult* out);
std::vector<uint8_t> encodeRkpCsrReq(
    const std::vector<std::vector<uint8_t>>& keys_to_sign,
    const std::vector<uint8_t>& eek_chain,
    const std::vector<uint8_t>& challenge);
bool decodeRkpCsrResp(const uint8_t* data, size_t len, KmRkpCsrResult* out);

}
