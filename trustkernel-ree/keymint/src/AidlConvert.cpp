/*
 * SPDX-FileCopyrightText: 2026 The LineageOS Project
 * SPDX-License-Identifier: Apache-2.0
 */
#include "AidlConvert.h"

#include <android-base/properties.h>

#include <algorithm>
#include <cstdio>
#include <cstring>

namespace mindone::keymint {

using ::aidl::android::hardware::security::keymint::Algorithm;
using ::aidl::android::hardware::security::keymint::AttestationKey;
using ::aidl::android::hardware::security::keymint::BlockMode;
using ::aidl::android::hardware::security::keymint::Certificate;
using ::aidl::android::hardware::security::keymint::Digest;
using ::aidl::android::hardware::security::keymint::EcCurve;
using ::aidl::android::hardware::security::keymint::HardwareAuthenticatorType;
using ::aidl::android::hardware::security::keymint::HardwareAuthToken;
using ::aidl::android::hardware::security::keymint::KeyCharacteristics;
using ::aidl::android::hardware::security::keymint::KeyOrigin;
using ::aidl::android::hardware::security::keymint::KeyParameter;
using ::aidl::android::hardware::security::keymint::KeyParameterValue;
using ::aidl::android::hardware::security::keymint::KeyPurpose;
using ::aidl::android::hardware::security::keymint::PaddingMode;
using ::aidl::android::hardware::security::keymint::SecurityLevel;
using ::aidl::android::hardware::security::keymint::Tag;
using ::aidl::android::hardware::security::secureclock::TimeStampToken;
using ::aidl::android::hardware::security::sharedsecret::SharedSecretParameters;

namespace {

uint32_t parseOsVersion(const std::string& release) {
    unsigned major = 0;
    unsigned minor = 0;
    unsigned sub = 0;
    if (sscanf(release.c_str(), "%u.%u.%u", &major, &minor, &sub) < 1) {
        return 0u;
    }
    return ((major % 100u) * 100u + (minor % 100u)) * 100u + (sub % 100u);
}

uint32_t parsePatchLevelYm(const std::string& patch) {
    unsigned year = 0;
    unsigned month = 0;
    if (sscanf(patch.c_str(), "%u-%u", &year, &month) != 2) {
        return 0u;
    }
    return year * 100u + month;
}

uint32_t parsePatchLevelYmd(const std::string& patch) {
    unsigned year = 0;
    unsigned month = 0;
    unsigned day = 0;
    if (sscanf(patch.c_str(), "%u-%u-%u", &year, &month, &day) != 3) {
        return parsePatchLevelYm(patch) * 100u;
    }
    return (year * 100u + month) * 100u + day;
}

std::vector<uint8_t> strToBytes(const std::string& s) {
    return std::vector<uint8_t>(s.begin(), s.end());
}

KmParam aidlParamToKm(const KeyParameter& p) {
    KmParam out;
    out.tag = static_cast<uint32_t>(p.tag);
    switch (p.value.getTag()) {
        case KeyParameterValue::algorithm:
            out.integer_value = static_cast<uint32_t>(p.value.get<KeyParameterValue::algorithm>());
            break;
        case KeyParameterValue::blockMode:
            out.integer_value = static_cast<uint32_t>(p.value.get<KeyParameterValue::blockMode>());
            break;
        case KeyParameterValue::paddingMode:
            out.integer_value =
                static_cast<uint32_t>(p.value.get<KeyParameterValue::paddingMode>());
            break;
        case KeyParameterValue::digest:
            out.integer_value = static_cast<uint32_t>(p.value.get<KeyParameterValue::digest>());
            break;
        case KeyParameterValue::ecCurve:
            out.integer_value = static_cast<uint32_t>(p.value.get<KeyParameterValue::ecCurve>());
            break;
        case KeyParameterValue::origin:
            out.integer_value = static_cast<uint32_t>(p.value.get<KeyParameterValue::origin>());
            break;
        case KeyParameterValue::keyPurpose:
            out.integer_value = static_cast<uint32_t>(p.value.get<KeyParameterValue::keyPurpose>());
            break;
        case KeyParameterValue::hardwareAuthenticatorType:
            out.integer_value = static_cast<uint32_t>(
                p.value.get<KeyParameterValue::hardwareAuthenticatorType>());
            break;
        case KeyParameterValue::securityLevel:
            out.integer_value =
                static_cast<uint32_t>(p.value.get<KeyParameterValue::securityLevel>());
            break;
        case KeyParameterValue::boolValue:
            out.integer_value = p.value.get<KeyParameterValue::boolValue>() ? 1u : 0u;
            break;
        case KeyParameterValue::integer:
            out.integer_value = static_cast<uint32_t>(p.value.get<KeyParameterValue::integer>());
            break;
        case KeyParameterValue::longInteger:
            out.integer_value =
                static_cast<uint64_t>(p.value.get<KeyParameterValue::longInteger>());
            break;
        case KeyParameterValue::dateTime:
            out.integer_value = static_cast<uint64_t>(p.value.get<KeyParameterValue::dateTime>());
            break;
        case KeyParameterValue::blob:
            out.blob_value = p.value.get<KeyParameterValue::blob>();
            break;
        default:
            break;
    }
    return out;
}

KeyParameter kmParamToAidl(const KmParam& p) {
    KeyParameter out;
    out.tag = static_cast<Tag>(p.tag);
    switch (out.tag) {
        case Tag::ALGORITHM:
            out.value = KeyParameterValue::make<KeyParameterValue::algorithm>(
                static_cast<Algorithm>(p.integer_value));
            return out;
        case Tag::BLOCK_MODE:
            out.value = KeyParameterValue::make<KeyParameterValue::blockMode>(
                static_cast<BlockMode>(p.integer_value));
            return out;
        case Tag::PADDING:
            out.value = KeyParameterValue::make<KeyParameterValue::paddingMode>(
                static_cast<PaddingMode>(p.integer_value));
            return out;
        case Tag::DIGEST:
        case Tag::RSA_OAEP_MGF_DIGEST:
            out.value = KeyParameterValue::make<KeyParameterValue::digest>(
                static_cast<Digest>(p.integer_value));
            return out;
        case Tag::EC_CURVE:
            out.value = KeyParameterValue::make<KeyParameterValue::ecCurve>(
                static_cast<EcCurve>(p.integer_value));
            return out;
        case Tag::ORIGIN:
            out.value = KeyParameterValue::make<KeyParameterValue::origin>(
                static_cast<KeyOrigin>(p.integer_value));
            return out;
        case Tag::PURPOSE:
            out.value = KeyParameterValue::make<KeyParameterValue::keyPurpose>(
                static_cast<KeyPurpose>(p.integer_value));
            return out;
        case Tag::USER_AUTH_TYPE:
            out.value = KeyParameterValue::make<KeyParameterValue::hardwareAuthenticatorType>(
                static_cast<HardwareAuthenticatorType>(p.integer_value));
            return out;
        case Tag::HARDWARE_TYPE:
            out.value = KeyParameterValue::make<KeyParameterValue::securityLevel>(
                static_cast<SecurityLevel>(p.integer_value));
            return out;
        default:
            break;
    }

    const uint32_t type = p.tag & kTagTypeMask;
    if (type == kTagTypeBool) {
        out.value = KeyParameterValue::make<KeyParameterValue::boolValue>(p.integer_value != 0u);
    } else if (type == kTagTypeUint || type == kTagTypeUintRep || type == kTagTypeEnum ||
               type == kTagTypeEnumRep) {
        out.value = KeyParameterValue::make<KeyParameterValue::integer>(
            static_cast<int32_t>(p.integer_value));
    } else if (type == kTagTypeUlong || type == kTagTypeUlongRep) {
        out.value = KeyParameterValue::make<KeyParameterValue::longInteger>(
            static_cast<int64_t>(p.integer_value));
    } else if (type == kTagTypeDate) {
        out.value = KeyParameterValue::make<KeyParameterValue::dateTime>(
            static_cast<int64_t>(p.integer_value));
    } else if (type == kTagTypeBytes || type == kTagTypeBignum) {
        out.value = KeyParameterValue::make<KeyParameterValue::blob>(p.blob_value);
    }
    return out;
}

}

::ndk::ScopedAStatus kmErrorToStatus(int32_t err) {
    if (err == kKmErrorOk) {
        return ::ndk::ScopedAStatus::ok();
    }
    return ::ndk::ScopedAStatus(AStatus_fromServiceSpecificError(err));
}

std::vector<KmParam> aidlParamsToKm(const std::vector<KeyParameter>& params) {
    std::vector<KmParam> out;
    out.reserve(params.size());
    for (const auto& p : params) {
        out.push_back(aidlParamToKm(p));
    }
    return out;
}

std::vector<KeyParameter> kmParamsToAidl(const std::vector<KmParam>& params) {
    std::vector<KeyParameter> out;
    out.reserve(params.size());
    for (const auto& p : params) {
        if (p.tag == kTagInvalid) {
            continue;
        }
        out.push_back(kmParamToAidl(p));
    }
    return out;
}

std::vector<KeyCharacteristics> kmCharacteristicsToAidl(
    SecurityLevel level,
    const KmCharacteristics& chars,
    bool include_keystore_enforced) {
    std::vector<KeyCharacteristics> out;
    auto hw = kmParamsToAidl(chars.hw_enforced);
    if (!hw.empty()) {
        out.push_back(KeyCharacteristics{level, std::move(hw)});
    }
    if (include_keystore_enforced) {
        auto sw = kmParamsToAidl(chars.sw_enforced);
        if (!sw.empty()) {
            out.push_back(KeyCharacteristics{SecurityLevel::KEYSTORE, std::move(sw)});
        }
    }
    return out;
}

std::optional<KmAttestationKey> aidlAttestationKeyToKm(const std::optional<AttestationKey>& att) {
    if (!att.has_value()) {
        return std::nullopt;
    }
    KmAttestationKey out;
    out.key_blob = att->keyBlob;
    out.attest_key_params = aidlParamsToKm(att->attestKeyParams);
    out.issuer_subject_name = att->issuerSubjectName;
    return out;
}

std::optional<KmHwAuthToken> aidlAuthTokenToKm(const std::optional<HardwareAuthToken>& tok) {
    if (!tok.has_value() || tok->mac.size() != kVerificationTokenMacBytes) {
        return std::nullopt;
    }
    KmHwAuthToken out;
    out.challenge = tok->challenge;
    out.user_id = tok->userId;
    out.authenticator_id = tok->authenticatorId;
    out.authenticator_type = static_cast<uint32_t>(tok->authenticatorType);
    out.timestamp_ms = tok->timestamp.milliSeconds;
    out.mac = tok->mac;
    return out;
}

std::vector<Certificate> kmCertChainToAidl(const std::vector<std::vector<uint8_t>>& chain) {
    std::vector<Certificate> out;
    out.reserve(chain.size());
    for (const auto& c : chain) {
        out.push_back(Certificate{c});
    }
    return out;
}

KmVerificationToken aidlTimeStampTokenToKm(const std::optional<TimeStampToken>& tok) {
    KmVerificationToken out{};
    if (!tok.has_value() || tok->mac.size() != kVerificationTokenMacBytes) {
        return out;
    }
    out.challenge = static_cast<uint64_t>(tok->challenge);
    out.timestamp = static_cast<uint64_t>(tok->timestamp.milliSeconds);
    out.security_level = 0u;
    memcpy(out.mac, tok->mac.data(), kVerificationTokenMacBytes);
    return out;
}

TimeStampToken kmVerificationTokenToAidl(const KmVerificationToken& tok) {
    TimeStampToken out{};
    out.challenge = static_cast<int64_t>(tok.challenge);
    out.timestamp.milliSeconds = static_cast<int64_t>(tok.timestamp);
    out.mac.assign(tok.mac, tok.mac + kVerificationTokenMacBytes);
    return out;
}

KmHmacSharingParams aidlSharedSecretParamsToKm(const SharedSecretParameters& p) {
    KmHmacSharingParams out;
    out.seed = p.seed;
    out.nonce = p.nonce;
    return out;
}

SharedSecretParameters kmSharedSecretParamsToAidl(const KmHmacSharingParams& p) {
    SharedSecretParameters out;
    out.seed = p.seed;
    out.nonce = p.nonce;
    return out;
}

std::vector<KmParam> buildBootConfigureParams() {
    const std::string release = ::android::base::GetProperty("ro.build.version.release", "");
    const std::string os_patch = ::android::base::GetProperty("ro.build.version.security_patch", "");
    const std::string vendor_patch =
        ::android::base::GetProperty("ro.vendor.build.security_patch", "");
    const std::string dev_state = ::android::base::GetProperty("ro.boot.vbmeta.device_state", "");
    const std::string boot_state = ::android::base::GetProperty("ro.boot.verifiedbootstate", "");
    const std::string vbmeta_digest = ::android::base::GetProperty("ro.boot.vbmeta.digest", "");

    const uint32_t device_locked = (dev_state != "unlocked") ? 1u : 0u;
    uint32_t verified_boot = 3u;
    if (boot_state == "green") {
        verified_boot = 0u;
    } else if (boot_state == "yellow") {
        verified_boot = 1u;
    } else if (boot_state == "orange") {
        verified_boot = 2u;
    }

    std::vector<KmParam> params;
    params.push_back(KmParam::makeUint(kTagOsVersion, parseOsVersion(release)));
    params.push_back(KmParam::makeUint(kTagOsPatchLevel, parsePatchLevelYm(os_patch)));
    params.push_back(KmParam::makeUint(kTagVendorPatchLevel, parsePatchLevelYmd(vendor_patch)));
    params.push_back(KmParam::makeUint(kTagTkDeviceLocked, device_locked));
    params.push_back(KmParam::makeEnum(kTagTkVerifiedBootState, verified_boot));

    if (!vbmeta_digest.empty()) {
        params.push_back(KmParam::makeBytes(kTagTkVbmetaDigest, strToBytes(vbmeta_digest)));
        params.push_back(KmParam::makeBytes(
            kTagTkBrand, strToBytes(::android::base::GetProperty("ro.product.brand", ""))));
        params.push_back(KmParam::makeBytes(
            kTagTkDevice, strToBytes(::android::base::GetProperty("ro.product.device", ""))));
        params.push_back(KmParam::makeBytes(
            kTagTkProduct, strToBytes(::android::base::GetProperty("ro.product.name", ""))));
        params.push_back(KmParam::makeBytes(
            kTagTkManufacturer,
            strToBytes(::android::base::GetProperty("ro.product.manufacturer", ""))));
        params.push_back(KmParam::makeBytes(
            kTagTkModel, strToBytes(::android::base::GetProperty("ro.product.model", ""))));
        params.push_back(KmParam::makeBytes(
            kTagTkBoard, strToBytes(::android::base::GetProperty("ro.product.board", ""))));
    }
    return params;
}

}
