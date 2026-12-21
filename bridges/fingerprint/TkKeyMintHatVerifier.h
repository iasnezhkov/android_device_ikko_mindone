/*
 * SPDX-FileCopyrightText: 2026 The LineageOS Project
 * SPDX-License-Identifier: Apache-2.0
 */
#pragma once

#include "HatTypes.h"
#include "TkTeecClient.h"

#include <array>
#include <cstdint>
#include <memory>
#include <mutex>
#include <string>

namespace mindone {

inline constexpr TeecUuid kKeyMintTaUuid{
        0x9EF77781u,
        0x7BD5u,
        0x4E39u,
        {0x96u, 0x5Fu, 0x20u, 0xF6u, 0xF2u, 0x11u, 0xF4u, 0x00u},
};

inline constexpr uint32_t kKeyMintCmdVerifyAuthorization = 0x1Du;
inline constexpr uint32_t kKeyMintVerifyParamTypes = makeTeecParamTypes(
        kTeecParamValueInout, kTeecParamMemrefTempInput, kTeecParamMemrefTempOutput,
        kTeecParamNone);
inline constexpr size_t kKeyMintVerifyAuthReqSize = 8u + 4u + 4u + 4u + kHwAuthTokenSize;
inline constexpr size_t kKeyMintVerifyAuthRespMinSize = 52u;

static_assert(kKeyMintVerifyParamTypes == 0x0653u);
static_assert(kKeyMintVerifyAuthReqSize == 89u);

std::array<uint8_t, kKeyMintVerifyAuthReqSize> encodeKeyMintVerifyAuthRequest(
        uint64_t challenge, const std::array<uint8_t, kHwAuthTokenSize>& hatBytes);

class TkKeyMintHatVerifier {
  public:
    explicit TkKeyMintHatVerifier(std::string devPath = "/dev/tkcoredrv");
    explicit TkKeyMintHatVerifier(std::unique_ptr<ITkTeecTransport> transport);
    ~TkKeyMintHatVerifier();

    TkKeyMintHatVerifier(const TkKeyMintHatVerifier&) = delete;
    TkKeyMintHatVerifier& operator=(const TkKeyMintHatVerifier&) = delete;

    HatValidationResult verify(const std::array<uint8_t, kHwAuthTokenSize>& hatBytes,
                               int32_t* outKmError = nullptr, uint64_t challenge = 0u);

  private:
    bool ensureOpenLocked();

    std::mutex mutex_;
    std::unique_ptr<ITkTeecTransport> transport_;
};

}
