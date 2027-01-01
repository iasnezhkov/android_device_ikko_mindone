/*
 * SPDX-FileCopyrightText: 2026 The LineageOS Project
 * SPDX-License-Identifier: Apache-2.0
 */
#include "TkKeyMintHatVerifier.h"

#include <algorithm>
#include <cstring>
#include <utility>

namespace mindone {

namespace {

constexpr size_t kWireParamRecordSize = 24u;
constexpr size_t kOutBufBytes = 4096u;
constexpr size_t kMaxKeyBlobBytes = 16384u;

void writeU32Le(uint8_t* dst, uint32_t v) {
    dst[0] = static_cast<uint8_t>(v & 0xFFu);
    dst[1] = static_cast<uint8_t>((v >> 8) & 0xFFu);
    dst[2] = static_cast<uint8_t>((v >> 16) & 0xFFu);
    dst[3] = static_cast<uint8_t>((v >> 24) & 0xFFu);
}

void writeU64Le(uint8_t* dst, uint64_t v) {
    for (int i = 0; i < 8; ++i) {
        dst[i] = static_cast<uint8_t>((v >> (i * 8)) & 0xFFu);
    }
}

uint32_t readU32Le(const uint8_t* src) {
    return static_cast<uint32_t>(src[0]) | (static_cast<uint32_t>(src[1]) << 8) |
           (static_cast<uint32_t>(src[2]) << 16) | (static_cast<uint32_t>(src[3]) << 24);
}

uint64_t readU64Le(const uint8_t* src) {
    uint64_t v = 0u;
    for (int i = 0; i < 8; ++i) {
        v |= static_cast<uint64_t>(src[i]) << (i * 8);
    }
    return v;
}

void writeParamU32(uint8_t* rec, uint32_t tag, uint32_t val) {
    std::memset(rec, 0, kWireParamRecordSize);
    writeU32Le(rec + 0u, tag);
    writeU32Le(rec + 8u, val);
}

void writeParamU64(uint8_t* rec, uint32_t tag, uint64_t val) {
    std::memset(rec, 0, kWireParamRecordSize);
    writeU32Le(rec + 0u, tag);
    writeU64Le(rec + 8u, val);
}

void appendU32Le(std::vector<uint8_t>& out, uint32_t v) {
    out.push_back(static_cast<uint8_t>(v & 0xFFu));
    out.push_back(static_cast<uint8_t>((v >> 8) & 0xFFu));
    out.push_back(static_cast<uint8_t>((v >> 16) & 0xFFu));
    out.push_back(static_cast<uint8_t>((v >> 24) & 0xFFu));
}

bool isRetryableTransportError(uint32_t rc, uint32_t origin) {
    return origin != kTeecOriginTrustedApp || rc == kTeecErrorCommunication || rc == 0xffff3024u;
}

}

std::array<uint8_t, kKeyMintGenerateHmacReqSize> encodeKeyMintGenerateHmacKeyRequest(
        uint64_t userSecureId, uint32_t authTimeoutSec) {
    std::array<uint8_t, kKeyMintGenerateHmacReqSize> out{};
    constexpr uint32_t kParamCount = 8u;
    constexpr uint32_t kParamSetBytes = 4u + kParamCount * kWireParamRecordSize;
    writeU32Le(out.data() + 0u, kParamSetBytes);
    writeU32Le(out.data() + 4u, kParamCount);
    uint8_t* p = out.data() + 8u;
    writeParamU32(p + 0u * kWireParamRecordSize, kKmTagAlgorithm, kKmAlgorithmHmac);
    writeParamU32(p + 1u * kWireParamRecordSize, kKmTagKeySize, 256u);
    writeParamU32(p + 2u * kWireParamRecordSize, kKmTagPurpose, kKmPurposeSign);
    writeParamU32(p + 3u * kWireParamRecordSize, kKmTagDigest, kKmDigestSha256);
    writeParamU32(p + 4u * kWireParamRecordSize, kKmTagMinMacLength, 256u);
    writeParamU64(p + 5u * kWireParamRecordSize, kKmTagUserSecureId, userSecureId);
    writeParamU32(p + 6u * kWireParamRecordSize, kKmTagUserAuthType, kKmHwAuthPassword);
    writeParamU32(p + 7u * kWireParamRecordSize, kKmTagAuthTimeout, authTimeoutSec);
    writeU32Le(out.data() + 4u + kParamSetBytes, 0u);
    return out;
}

std::vector<uint8_t> encodeKeyMintBeginHmacRequest(
        const std::vector<uint8_t>& keyBlob,
        const std::array<uint8_t, kHwAuthTokenSize>& hatBytes) {
    constexpr uint32_t kParamCount = 2u;
    constexpr uint32_t kParamSetBytes = 4u + kParamCount * kWireParamRecordSize;
    std::vector<uint8_t> out;
    out.reserve(4u + keyBlob.size() + 4u + kParamSetBytes + 4u + hatBytes.size());
    appendU32Le(out, static_cast<uint32_t>(keyBlob.size()));
    out.insert(out.end(), keyBlob.begin(), keyBlob.end());
    appendU32Le(out, kParamSetBytes);
    appendU32Le(out, kParamCount);
    std::array<uint8_t, kParamCount * kWireParamRecordSize> recs{};
    writeParamU32(recs.data() + 0u * kWireParamRecordSize, kKmTagDigest, kKmDigestSha256);
    writeParamU32(recs.data() + 1u * kWireParamRecordSize, kKmTagMacLength, 256u);
    out.insert(out.end(), recs.begin(), recs.end());
    appendU32Le(out, static_cast<uint32_t>(hatBytes.size()));
    out.insert(out.end(), hatBytes.begin(), hatBytes.end());
    return out;
}

std::array<uint8_t, kKeyMintFinishHmacReqSize> encodeKeyMintFinishHmacRequest(
        const std::array<uint8_t, kHwAuthTokenSize>& hatBytes) {
    std::array<uint8_t, kKeyMintFinishHmacReqSize> out{};
    writeU32Le(out.data() + 0u, 0u);
    writeU32Le(out.data() + 4u, 4u);
    writeU32Le(out.data() + 8u, 0u);
    writeU32Le(out.data() + 12u, static_cast<uint32_t>(hatBytes.size()));
    std::memcpy(out.data() + 16u, hatBytes.data(), hatBytes.size());
    return out;
}

bool decodeKeyMintGenerateKeyBlob(const uint8_t* data, size_t len,
                                  std::vector<uint8_t>* outKeyBlob) {
    if (data == nullptr || outKeyBlob == nullptr || len < 4u) {
        return false;
    }
    const uint32_t blobLen = readU32Le(data);
    if (blobLen == 0u || blobLen > kMaxKeyBlobBytes || blobLen > len - 4u) {
        return false;
    }
    outKeyBlob->assign(data + 4u, data + 4u + blobLen);
    return true;
}

TkKeyMintHatVerifier::TkKeyMintHatVerifier(std::string devPath)
    : transport_(std::make_unique<TkTeecClient>(std::move(devPath))) {}

TkKeyMintHatVerifier::TkKeyMintHatVerifier(std::unique_ptr<ITkTeecTransport> transport)
    : transport_(std::move(transport)) {}

TkKeyMintHatVerifier::~TkKeyMintHatVerifier() {
    if (transport_) {
        transport_->closeSession();
    }
}

bool TkKeyMintHatVerifier::ensureOpenLocked() {
    if (!transport_) {
        return false;
    }
    if (transport_->isOpen()) {
        return true;
    }
    return transport_->openSession(kKeyMintTaUuid);
}

bool TkKeyMintHatVerifier::invokeIoLocked(uint32_t cmd, uint32_t valA, uint32_t valB,
                                          const uint8_t* inBuf, size_t inLen, uint8_t* outBuf,
                                          size_t outCap, int32_t* outKmErr, uint32_t* outValB,
                                          size_t* outLen, bool allowRetry) {
    const int maxAttempts = allowRetry ? 2 : 1;
    for (int attempt = 0; attempt < maxAttempts; ++attempt) {
        if (!ensureOpenLocked()) {
            return false;
        }
        TeecOperation op{};
        op.paramTypes = kKeyMintIoParamTypes;
        op.params[0].value.a = valA;
        op.params[0].value.b = valB;
        op.params[1].tmpref.buffer = const_cast<uint8_t*>(inBuf);
        op.params[1].tmpref.size = inLen;
        op.params[2].tmpref.buffer = outBuf;
        op.params[2].tmpref.size = outCap;

        uint32_t origin = kTeecOriginComms;
        const uint32_t rc = transport_->invokeCommand(cmd, op, &origin);
        if (rc != kTeecSuccess) {
            if (isRetryableTransportError(rc, origin)) {
                transport_->closeSession();
                if (attempt + 1 < maxAttempts) {
                    continue;
                }
            }
            return false;
        }
        if (op.params[2].tmpref.size > outCap) {
            transport_->closeSession();
            return false;
        }
        if (outKmErr != nullptr) {
            *outKmErr = static_cast<int32_t>(op.params[0].value.a);
        }
        if (outValB != nullptr) {
            *outValB = op.params[0].value.b;
        }
        if (outLen != nullptr) {
            *outLen = op.params[2].tmpref.size;
        }
        return true;
    }
    return false;
}

void TkKeyMintHatVerifier::abortOpLocked(uint32_t opHandle) {
    if (!transport_ || !transport_->isOpen()) {
        return;
    }
    TeecOperation op{};
    op.paramTypes = kKeyMintAbortParamTypes;
    op.params[0].value.a = opHandle;
    op.params[0].value.b = 0u;
    uint32_t origin = kTeecOriginComms;
    const uint32_t rc = transport_->invokeCommand(kKeyMintCmdAbort, op, &origin);
    if (rc != kTeecSuccess) {
        transport_->closeSession();
    }
}

void TkKeyMintHatVerifier::storeCachedKeyLocked(uint64_t userId, std::vector<uint8_t> keyBlob) {
    evictCachedKeyLocked(userId);
    if (keyCache_.size() >= kKeyMintMaxCachedKeys) {
        keyCache_.erase(keyCache_.begin());
    }
    keyCache_.push_back(CachedKey{userId, std::move(keyBlob)});
}

void TkKeyMintHatVerifier::evictCachedKeyLocked(uint64_t userId) {
    auto it = std::remove_if(keyCache_.begin(), keyCache_.end(),
                             [userId](const CachedKey& e) { return e.userId == userId; });
    keyCache_.erase(it, keyCache_.end());
}

bool TkKeyMintHatVerifier::getOrGenerateKeyLocked(uint64_t userId, bool forceRefresh,
                                                  std::vector<uint8_t>* outBlob,
                                                  int32_t* outKmErr) {
    if (!forceRefresh) {
        for (size_t i = 0; i < keyCache_.size(); ++i) {
            if (keyCache_[i].userId == userId) {
                CachedKey hit = std::move(keyCache_[i]);
                keyCache_.erase(keyCache_.begin() + static_cast<ptrdiff_t>(i));
                *outBlob = hit.keyBlob;
                keyCache_.push_back(std::move(hit));
                return true;
            }
        }
    } else {
        evictCachedKeyLocked(userId);
    }

    const auto req = encodeKeyMintGenerateHmacKeyRequest(userId, kKmDefaultAuthTimeoutSec);
    std::vector<uint8_t> resp(kOutBufBytes);
    int32_t kmErr = 0;
    size_t respLen = 0u;
    if (!invokeIoLocked(kKeyMintCmdGenerateKey, 0u, 0u, req.data(), req.size(), resp.data(),
                        resp.size(), &kmErr, nullptr, &respLen, true)) {
        return false;
    }
    if (outKmErr != nullptr) {
        *outKmErr = kmErr;
    }
    if (kmErr != kKmErrOk) {
        return false;
    }
    std::vector<uint8_t> blob;
    if (!decodeKeyMintGenerateKeyBlob(resp.data(), respLen, &blob)) {
        return false;
    }
    *outBlob = blob;
    storeCachedKeyLocked(userId, std::move(blob));
    return true;
}

HatValidationResult TkKeyMintHatVerifier::verify(
        const std::array<uint8_t, kHwAuthTokenSize>& hatBytes, int32_t* outKmError,
        uint64_t challenge, uint64_t expectedUserId) {
    std::lock_guard<std::mutex> guard(mutex_);
    if (outKmError != nullptr) {
        *outKmError = 0;
    }
    const uint64_t hatChallenge = readU64Le(hatBytes.data() + 1u);
    const uint64_t userId = readU64Le(hatBytes.data() + 9u);
    if (hatBytes[0] != 0u || userId == 0u || (challenge != 0u && hatChallenge != challenge) ||
        (expectedUserId != 0u && userId != expectedUserId)) {
        return HatValidationResult::kInvalidStructure;
    }

    std::vector<uint8_t> resp(kOutBufBytes);
    for (int keyAttempt = 0; keyAttempt < 2; ++keyAttempt) {
        std::vector<uint8_t> keyBlob;
        int32_t genErr = 0;
        if (!getOrGenerateKeyLocked(userId, keyAttempt > 0, &keyBlob, &genErr)) {
            if (outKmError != nullptr) {
                *outKmError = genErr;
            }
            return HatValidationResult::kTeeUnavailable;
        }

        const std::vector<uint8_t> beginReq = encodeKeyMintBeginHmacRequest(keyBlob, hatBytes);
        int32_t kmErr = 0;
        uint32_t opHandle = 0u;
        size_t respLen = 0u;
        if (!invokeIoLocked(kKeyMintCmdBegin, kKmPurposeSign, 0u, beginReq.data(), beginReq.size(),
                            resp.data(), resp.size(), &kmErr, &opHandle, &respLen, true)) {
            return HatValidationResult::kTeeUnavailable;
        }
        if (keyAttempt == 0 && (kmErr == kKmErrInvalidKeyBlob || kmErr == kKmErrKeyRequiresUpgrade)) {
            continue;
        }
        if (outKmError != nullptr) {
            *outKmError = kmErr;
        }
        if (kmErr != kKmErrOk) {
            return HatValidationResult::kTeeRejected;
        }

        const auto finReq = encodeKeyMintFinishHmacRequest(hatBytes);
        int32_t finErr = 0;
        size_t finLen = 0u;
        if (!invokeIoLocked(kKeyMintCmdFinish, opHandle, 0u, finReq.data(), finReq.size(),
                            resp.data(), resp.size(), &finErr, nullptr, &finLen, false)) {
            abortOpLocked(opHandle);
            return HatValidationResult::kTeeUnavailable;
        }
        if (outKmError != nullptr) {
            *outKmError = finErr;
        }
        if (finErr != kKmErrOk) {
            return HatValidationResult::kTeeRejected;
        }
        return HatValidationResult::kOk;
    }
    return HatValidationResult::kTeeUnavailable;
}

}
