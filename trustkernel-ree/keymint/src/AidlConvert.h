/*
 * SPDX-FileCopyrightText: 2026 The LineageOS Project
 * SPDX-License-Identifier: Apache-2.0
 */
#pragma once

#include <aidl/android/hardware/security/keymint/AttestationKey.h>
#include <aidl/android/hardware/security/keymint/Certificate.h>
#include <aidl/android/hardware/security/keymint/HardwareAuthToken.h>
#include <aidl/android/hardware/security/keymint/KeyCharacteristics.h>
#include <aidl/android/hardware/security/keymint/KeyParameter.h>
#include <aidl/android/hardware/security/keymint/SecurityLevel.h>
#include <aidl/android/hardware/security/secureclock/TimeStampToken.h>
#include <aidl/android/hardware/security/sharedsecret/SharedSecretParameters.h>
#include <android/binder_auto_utils.h>

#include <optional>
#include <string>
#include <vector>

#include "KeyMintTypes.h"

namespace mindone::keymint {

::ndk::ScopedAStatus kmErrorToStatus(int32_t err);

bool aidlParamsToKm(
    const std::vector<::aidl::android::hardware::security::keymint::KeyParameter>& params,
    std::vector<KmParam>* out);

std::vector<::aidl::android::hardware::security::keymint::KeyParameter> kmParamsToAidl(
    const std::vector<KmParam>& params);

std::vector<::aidl::android::hardware::security::keymint::KeyCharacteristics>
kmCharacteristicsToAidl(
    ::aidl::android::hardware::security::keymint::SecurityLevel level,
    const KmCharacteristics& chars,
    bool include_keystore_enforced);

bool aidlAttestationKeyToKm(
    const std::optional<::aidl::android::hardware::security::keymint::AttestationKey>& att,
    std::optional<KmAttestationKey>* out);

std::optional<KmHwAuthToken> aidlAuthTokenToKm(
    const std::optional<::aidl::android::hardware::security::keymint::HardwareAuthToken>& tok);

std::vector<::aidl::android::hardware::security::keymint::Certificate> kmCertChainToAidl(
    const std::vector<std::vector<uint8_t>>& chain);

KmVerificationToken aidlTimeStampTokenToKm(
    const std::optional<::aidl::android::hardware::security::secureclock::TimeStampToken>& tok);

::aidl::android::hardware::security::secureclock::TimeStampToken kmVerificationTokenToAidl(
    const KmVerificationToken& tok);

KmHmacSharingParams aidlSharedSecretParamsToKm(
    const ::aidl::android::hardware::security::sharedsecret::SharedSecretParameters& p);

::aidl::android::hardware::security::sharedsecret::SharedSecretParameters
kmSharedSecretParamsToAidl(const KmHmacSharingParams& p);

std::vector<KmParam> buildBootConfigureParams();

}
