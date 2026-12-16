/*
 * SPDX-FileCopyrightText: 2026 The LineageOS Project
 * SPDX-License-Identifier: Apache-2.0
 */
#pragma once

#include <cstdint>
#include <optional>
#include <vector>

namespace mindone::keymint {

constexpr uint32_t kTagTypeMask = 0xF0000000u;
constexpr uint32_t kTagInvalid = 0x00000000u;
constexpr uint32_t kTagTypeEnum = 1u << 28;
constexpr uint32_t kTagTypeEnumRep = 2u << 28;
constexpr uint32_t kTagTypeUint = 3u << 28;
constexpr uint32_t kTagTypeUintRep = 4u << 28;
constexpr uint32_t kTagTypeUlong = 5u << 28;
constexpr uint32_t kTagTypeDate = 6u << 28;
constexpr uint32_t kTagTypeBool = 7u << 28;
constexpr uint32_t kTagTypeBignum = 8u << 28;
constexpr uint32_t kTagTypeBytes = 9u << 28;
constexpr uint32_t kTagTypeUlongRep = 10u << 28;

constexpr uint32_t kTagAlgorithm = 0x10000002u;
constexpr uint32_t kTagApplicationId = 0x90000259u;
constexpr uint32_t kTagApplicationData = 0x900002BCu;
constexpr uint32_t kTagOsVersion = 0x300002C1u;
constexpr uint32_t kTagOsPatchLevel = 0x300002C2u;
constexpr uint32_t kTagVendorPatchLevel = 0x300002CEu;
constexpr uint32_t kTagAssociatedData = 0x900003E8u;

constexpr uint32_t kTagTkVbmetaDigest = 0x90004E20u;
constexpr uint32_t kTagTkDeviceLocked = 0x30004E21u;
constexpr uint32_t kTagTkVerifiedBootState = 0x10004E22u;
constexpr uint32_t kTagTkBrand = 0x90004E23u;
constexpr uint32_t kTagTkDevice = 0x90004E24u;
constexpr uint32_t kTagTkProduct = 0x90004E25u;
constexpr uint32_t kTagTkManufacturer = 0x90004E26u;
constexpr uint32_t kTagTkModel = 0x90004E27u;
constexpr uint32_t kTagTkBoard = 0x90004E2Bu;

constexpr uint32_t kAlgRsa = 1u;
constexpr uint32_t kAlgEc = 3u;
constexpr uint32_t kAlgAes = 32u;
constexpr uint32_t kAlgTripleDes = 33u;
constexpr uint32_t kAlgHmac = 128u;

constexpr uint32_t kKeyFormatX509 = 0u;
constexpr uint32_t kKeyFormatPkcs8 = 1u;
constexpr uint32_t kKeyFormatRaw = 3u;

constexpr int32_t kKmErrorOk = 0;
constexpr int32_t kKmErrorUnsupportedAlgorithm = -4;
constexpr int32_t kKmErrorUnsupportedKeyFormat = -18;
constexpr int32_t kKmErrorInvalidInputLength = -21;
constexpr int32_t kKmErrorOutputParameterNull = -27;
constexpr int32_t kKmErrorInvalidOperationHandle = -28;
constexpr int32_t kKmErrorInvalidArgument = -38;
constexpr int32_t kKmErrorMemoryAllocationFailed = -41;
constexpr int32_t kKmErrorSecureHwCommunicationFailed = -49;
constexpr int32_t kKmErrorUnimplemented = -100;
constexpr int32_t kKmErrorUnknownError = -1000;

constexpr uint32_t kCmdGenerateKey = 0x0Du;
constexpr uint32_t kCmdGetKeyCharacteristics = 0x0Fu;
constexpr uint32_t kCmdBegin = 0x10u;
constexpr uint32_t kCmdUpdate = 0x11u;
constexpr uint32_t kCmdFinish = 0x12u;
constexpr uint32_t kCmdImportKey = 0x13u;
constexpr uint32_t kCmdDeleteKey = 0x15u;
constexpr uint32_t kCmdDeleteAllKeys = 0x16u;
constexpr uint32_t kCmdAbort = 0x17u;
constexpr uint32_t kCmdConfigure = 0x19u;
constexpr uint32_t kCmdUpgradeKey = 0x1Au;
constexpr uint32_t kCmdGetHmacSharingParameters = 0x1Bu;
constexpr uint32_t kCmdComputeSharedHmac = 0x1Cu;
constexpr uint32_t kCmdVerifyAuthorization = 0x1Du;
constexpr uint32_t kCmdImportWrappedKey = 0x1Eu;
constexpr uint32_t kCmdDeviceLocked = 0x1Fu;
constexpr uint32_t kCmdEarlyBootEnded = 0x20u;
constexpr uint32_t kCmdConvertStorageKeyToEphemeral = 0x21u;
constexpr uint32_t kCmdRkpGetHardwareInfo = 0x22u;
constexpr uint32_t kCmdRkpGenerateKeyPair = 0x23u;
constexpr uint32_t kCmdRkpGenerateCertificateRequest = 0x24u;

constexpr size_t kHwAuthTokenBytes = 69u;
constexpr size_t kVerificationTokenMacBytes = 32u;
constexpr size_t kHmacNonceBytes = 32u;
constexpr size_t kSharedHmacCheckBytes = 32u;

struct KmParam {
    uint32_t tag = 0;
    uint64_t integer_value = 0;
    std::vector<uint8_t> blob_value;

    static KmParam makeEnum(uint32_t t, uint32_t v) {
        KmParam p;
        p.tag = t;
        p.integer_value = v;
        return p;
    }

    static KmParam makeUint(uint32_t t, uint32_t v) {
        KmParam p;
        p.tag = t;
        p.integer_value = v;
        return p;
    }

    static KmParam makeUlong(uint32_t t, uint64_t v) {
        KmParam p;
        p.tag = t;
        p.integer_value = v;
        return p;
    }

    static KmParam makeBool(uint32_t t, bool v) {
        KmParam p;
        p.tag = t;
        p.integer_value = v ? 1u : 0u;
        return p;
    }

    static KmParam makeBytes(uint32_t t, std::vector<uint8_t> b) {
        KmParam p;
        p.tag = t;
        p.blob_value = std::move(b);
        return p;
    }
};

struct KmCharacteristics {
    std::vector<KmParam> hw_enforced;
    std::vector<KmParam> sw_enforced;
};

struct KmAttestationKey {
    std::vector<uint8_t> key_blob;
    std::vector<KmParam> attest_key_params;
    std::vector<uint8_t> issuer_subject_name;
};

struct KmHwAuthToken {
    int64_t challenge = 0;
    int64_t user_id = 0;
    int64_t authenticator_id = 0;
    uint32_t authenticator_type = 0;
    int64_t timestamp_ms = 0;
    std::vector<uint8_t> mac;
};

struct KmVerificationToken {
    uint64_t challenge = 0;
    uint64_t timestamp = 0;
    uint32_t security_level = 0;
    uint8_t mac[kVerificationTokenMacBytes] = {};
};

struct KmHmacSharingParams {
    std::vector<uint8_t> seed;
    std::vector<uint8_t> nonce;
};

struct KmKeyCreationResult {
    std::vector<uint8_t> key_blob;
    KmCharacteristics characteristics;
    std::vector<std::vector<uint8_t>> cert_chain;
};

struct KmBeginResult {
    uint64_t operation_handle = 0;
    std::vector<KmParam> out_params;
};

struct KmUpdateResult {
    uint32_t input_consumed = 0;
    std::vector<uint8_t> output;
};

struct KmFinishResult {
    std::vector<uint8_t> output;
    std::vector<KmParam> out_params;
};

struct KmRkpHardwareInfo {
    int32_t version_number = 0;
    int32_t supported_eek_curve = 0;
};

struct KmRkpKeyPairResult {
    std::vector<uint8_t> maced_public_key;
    std::vector<uint8_t> private_key_handle;
};

struct KmRkpCsrResult {
    std::vector<uint8_t> device_info;
    std::vector<uint8_t> protected_data;
    std::vector<uint8_t> keys_to_sign_mac;
};

struct RsaKeyComponents {
    std::vector<uint8_t> n;
    std::vector<uint8_t> e;
    std::vector<uint8_t> d;
    std::vector<uint8_t> p;
    std::vector<uint8_t> q;
    std::vector<uint8_t> dmp1;
    std::vector<uint8_t> dmq1;
    std::vector<uint8_t> iqmp;

    RsaKeyComponents() = default;
    RsaKeyComponents(const RsaKeyComponents&) = default;
    RsaKeyComponents& operator=(const RsaKeyComponents&) = default;
    RsaKeyComponents(RsaKeyComponents&&) noexcept = default;
    RsaKeyComponents& operator=(RsaKeyComponents&&) noexcept = default;
    ~RsaKeyComponents();
};

struct EcKeyComponents {
    uint32_t key_bits = 0;
    std::vector<uint8_t> x;
    std::vector<uint8_t> y;
    std::vector<uint8_t> d;

    EcKeyComponents() = default;
    EcKeyComponents(const EcKeyComponents&) = default;
    EcKeyComponents& operator=(const EcKeyComponents&) = default;
    EcKeyComponents(EcKeyComponents&&) noexcept = default;
    EcKeyComponents& operator=(EcKeyComponents&&) noexcept = default;
    ~EcKeyComponents();
};

}
