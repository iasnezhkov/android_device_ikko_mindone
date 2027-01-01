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
#include <vector>

namespace mindone {

inline constexpr TeecUuid kKeyMintTaUuid{
        0x9EF77781u,
        0x7BD5u,
        0x4E39u,
        {0x96u, 0x5Fu, 0x20u, 0xF6u, 0xF2u, 0x11u, 0xF4u, 0x00u},
};

inline constexpr uint32_t kKeyMintCmdGenerateKey = 0x0Du;
inline constexpr uint32_t kKeyMintCmdBegin = 0x10u;
inline constexpr uint32_t kKeyMintCmdFinish = 0x12u;
inline constexpr uint32_t kKeyMintCmdAbort = 0x17u;
inline constexpr uint32_t kKeyMintCmdVerifyAuthorization = 0x1Du;

inline constexpr uint32_t kKeyMintIoParamTypes = makeTeecParamTypes(
        kTeecParamValueInout, kTeecParamMemrefTempInput, kTeecParamMemrefTempOutput,
        kTeecParamNone);
inline constexpr uint32_t kKeyMintAbortParamTypes = makeTeecParamTypes(
        kTeecParamValueInout, kTeecParamNone, kTeecParamNone, kTeecParamNone);

inline constexpr uint32_t kKmTagPurpose = 0x20000001u;
inline constexpr uint32_t kKmTagAlgorithm = 0x10000002u;
inline constexpr uint32_t kKmTagKeySize = 0x30000003u;
inline constexpr uint32_t kKmTagDigest = 0x20000005u;
inline constexpr uint32_t kKmTagMinMacLength = 0x30000008u;
inline constexpr uint32_t kKmTagUserSecureId = 0xA00001F6u;
inline constexpr uint32_t kKmTagUserAuthType = 0x100001F8u;
inline constexpr uint32_t kKmTagAuthTimeout = 0x300001F9u;
inline constexpr uint32_t kKmTagMacLength = 0x300003EBu;

inline constexpr uint32_t kKmPurposeSign = 2u;
inline constexpr uint32_t kKmAlgorithmHmac = 128u;
inline constexpr uint32_t kKmDigestSha256 = 4u;
inline constexpr uint32_t kKmHwAuthPassword = 1u;
inline constexpr uint32_t kKmDefaultAuthTimeoutSec = 60u;

inline constexpr int32_t kKmErrOk = 0;
inline constexpr int32_t kKmErrKeyUserNotAuthenticated = -26;
inline constexpr int32_t kKmErrInvalidKeyBlob = -33;
inline constexpr int32_t kKmErrKeyRequiresUpgrade = -62;

inline constexpr size_t kKeyMintGenerateHmacReqSize = 4u + 4u + 8u * 24u + 4u;
inline constexpr size_t kKeyMintFinishHmacReqSize = 4u + 4u + 4u + 4u + kHwAuthTokenSize;
inline constexpr size_t kKeyMintMaxCachedKeys = 4u;

static_assert(kKeyMintIoParamTypes == 0x0653u);
static_assert(kKeyMintAbortParamTypes == 0x0003u);
static_assert(kKeyMintGenerateHmacReqSize == 204u);
static_assert(kKeyMintFinishHmacReqSize == 85u);

std::array<uint8_t, kKeyMintGenerateHmacReqSize> encodeKeyMintGenerateHmacKeyRequest(
        uint64_t userSecureId, uint32_t authTimeoutSec = kKmDefaultAuthTimeoutSec);
std::vector<uint8_t> encodeKeyMintBeginHmacRequest(
        const std::vector<uint8_t>& keyBlob,
        const std::array<uint8_t, kHwAuthTokenSize>& hatBytes);
std::array<uint8_t, kKeyMintFinishHmacReqSize> encodeKeyMintFinishHmacRequest(
        const std::array<uint8_t, kHwAuthTokenSize>& hatBytes);
bool decodeKeyMintGenerateKeyBlob(const uint8_t* data, size_t len,
                                  std::vector<uint8_t>* outKeyBlob);

class TkKeyMintHatVerifier {
  public:
    explicit TkKeyMintHatVerifier(std::string devPath = "/dev/tkcoredrv");
    explicit TkKeyMintHatVerifier(std::unique_ptr<ITkTeecTransport> transport);
    ~TkKeyMintHatVerifier();

    TkKeyMintHatVerifier(const TkKeyMintHatVerifier&) = delete;
    TkKeyMintHatVerifier& operator=(const TkKeyMintHatVerifier&) = delete;

    HatValidationResult verify(const std::array<uint8_t, kHwAuthTokenSize>& hatBytes,
                               int32_t* outKmError = nullptr, uint64_t challenge = 0u,
                               uint64_t expectedUserId = 0u);

  private:
    struct CachedKey {
        uint64_t userId = 0u;
        std::vector<uint8_t> keyBlob;
    };

    bool ensureOpenLocked();
    bool invokeIoLocked(uint32_t cmd, uint32_t valA, uint32_t valB, const uint8_t* inBuf,
                        size_t inLen, uint8_t* outBuf, size_t outCap, int32_t* outKmErr,
                        uint32_t* outValB, size_t* outLen, bool allowRetry);
    void abortOpLocked(uint32_t opHandle);
    bool getOrGenerateKeyLocked(uint64_t userId, bool forceRefresh, std::vector<uint8_t>* outBlob,
                                int32_t* outKmErr);
    void storeCachedKeyLocked(uint64_t userId, std::vector<uint8_t> keyBlob);
    void evictCachedKeyLocked(uint64_t userId);

    std::mutex mutex_;
    std::unique_ptr<ITkTeecTransport> transport_;
    std::vector<CachedKey> keyCache_;
};

}
