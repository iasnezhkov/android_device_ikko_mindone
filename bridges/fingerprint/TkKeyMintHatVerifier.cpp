/*
 * SPDX-FileCopyrightText: 2026 The LineageOS Project
 * SPDX-License-Identifier: Apache-2.0
 */
#include "TkKeyMintHatVerifier.h"

#include <cstring>
#include <utility>

namespace mindone {

namespace {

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

}

std::array<uint8_t, kKeyMintVerifyAuthReqSize> encodeKeyMintVerifyAuthRequest(
        uint64_t challenge, const std::array<uint8_t, kHwAuthTokenSize>& hatBytes) {
    std::array<uint8_t, kKeyMintVerifyAuthReqSize> out{};
    writeU64Le(out.data() + 0u, challenge);
    writeU32Le(out.data() + 8u, 4u);
    writeU32Le(out.data() + 12u, 0u);
    writeU32Le(out.data() + 16u, static_cast<uint32_t>(kHwAuthTokenSize));
    std::memcpy(out.data() + 20u, hatBytes.data(), kHwAuthTokenSize);
    return out;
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

HatValidationResult TkKeyMintHatVerifier::verify(
        const std::array<uint8_t, kHwAuthTokenSize>& hatBytes, int32_t* outKmError,
        uint64_t challenge) {
    std::lock_guard<std::mutex> guard(mutex_);
    if (outKmError != nullptr) {
        *outKmError = 0;
    }
    auto req = encodeKeyMintVerifyAuthRequest(challenge, hatBytes);
    std::array<uint8_t, kKeyMintVerifyAuthReqSize + 100u> resp{};

    for (int attempt = 0; attempt < 2; ++attempt) {
        if (!ensureOpenLocked()) {
            return HatValidationResult::kTeeUnavailable;
        }
        TeecOperation op{};
        op.paramTypes = kKeyMintVerifyParamTypes;
        op.params[0].value.a = 0u;
        op.params[0].value.b = 0u;
        op.params[1].tmpref.buffer = req.data();
        op.params[1].tmpref.size = req.size();
        op.params[2].tmpref.buffer = resp.data();
        op.params[2].tmpref.size = resp.size();

        uint32_t origin = kTeecOriginComms;
        const uint32_t rc = transport_->invokeCommand(kKeyMintCmdVerifyAuthorization, op, &origin);
        if (rc != kTeecSuccess) {
            transport_->closeSession();
            if (attempt == 0 &&
                (origin != kTeecOriginTrustedApp || rc == kTeecErrorCommunication ||
                 rc == 0xffff3024u)) {
                continue;
            }
            return HatValidationResult::kTeeUnavailable;
        }

        const int32_t kmErr = static_cast<int32_t>(op.params[0].value.a);
        if (outKmError != nullptr) {
            *outKmError = kmErr;
        }
        if (kmErr != 0 || op.params[2].tmpref.size < kKeyMintVerifyAuthRespMinSize) {
            return HatValidationResult::kTeeRejected;
        }
        return HatValidationResult::kOk;
    }
    return HatValidationResult::kTeeUnavailable;
}

}
