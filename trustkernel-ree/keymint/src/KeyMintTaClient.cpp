/*
 * SPDX-FileCopyrightText: 2026 The LineageOS Project
 * SPDX-License-Identifier: Apache-2.0
 */
#include "KeyMintTaClient.h"

#include <algorithm>
#include <cstring>
#include <limits>

#include "KeyMintPkcs8.h"
#include "KeyMintWire.h"

namespace mindone::keymint {

namespace {

constexpr TEEC_UUID kKeyMintTaUuid = {
    0x9EF77781u,
    0x7BD5u,
    0x4E39u,
    {0x96u, 0x5Fu, 0x20u, 0xF6u, 0xF2u, 0x11u, 0xF4u, 0x00u},
};

constexpr size_t kOutBufSmall = 128u;
constexpr size_t kOutBufMedium = 4096u;
constexpr size_t kOutBufLarge = 8192u;
constexpr size_t kMaxRngEntropyBytes = 2048u;
constexpr size_t kMaxUpdateInputBytes = 16u * 1024u * 1024u;

bool isDeadSession(const TaInvokeOutcome& out) {
    return !out.transport_ok &&
           (out.origin != TEEC_ORIGIN_TRUSTED_APP || out.teec_result == TEEC_ERROR_TARGET_DEAD);
}

bool isOperationScopedCmd(uint32_t cmd) {
    return cmd == kCmdUpdate || cmd == kCmdFinish || cmd == kCmdAbort;
}

bool extractUniqueAlgorithm(const std::vector<KmParam>& params, uint32_t* out_alg) {
    bool found = false;
    uint32_t alg = 0;
    for (const auto& p : params) {
        if (p.tag == kTagAlgorithm) {
            if (found) {
                return false;
            }
            found = true;
            alg = static_cast<uint32_t>(p.integer_value);
        }
    }
    if (!found) {
        return false;
    }
    *out_alg = alg;
    return true;
}

std::vector<uint8_t> findBlobParam(const std::vector<KmParam>& params, uint32_t tag) {
    for (const auto& p : params) {
        if (p.tag == tag) {
            return p.blob_value;
        }
    }
    return {};
}

}

TeecKeyMintTransport::~TeecKeyMintTransport() {
    close();
}

bool TeecKeyMintTransport::open() {
    close();
    memset(&ctx_, 0, sizeof(ctx_));
    ctx_.fd = -1;
    sess_.fd = -1;
    if (TEEC_InitializeContext(nullptr, &ctx_) != TEEC_SUCCESS) {
        return false;
    }
    uint32_t origin = 0;
    if (TEEC_OpenSession(
            &ctx_,
            &sess_,
            &kKeyMintTaUuid,
            TEEC_LOGIN_PUBLIC,
            nullptr,
            nullptr,
            &origin) != TEEC_SUCCESS) {
        TEEC_FinalizeContext(&ctx_);
        ctx_.fd = -1;
        return false;
    }
    open_ = true;
    return true;
}

void TeecKeyMintTransport::close() {
    if (open_) {
        TEEC_CloseSession(&sess_);
        TEEC_FinalizeContext(&ctx_);
        sess_.fd = -1;
        ctx_.fd = -1;
        open_ = false;
    }
}

bool TeecKeyMintTransport::isOpen() const {
    return open_;
}

TaInvokeOutcome TeecKeyMintTransport::invoke(
    uint32_t cmd,
    uint32_t val_a,
    uint32_t val_b,
    const uint8_t* in_buf,
    size_t in_len,
    uint8_t* out_buf,
    size_t out_cap) {
    TaInvokeOutcome outcome{};
    if (!open_) {
        return outcome;
    }
    TEEC_Operation op{};
    const uint32_t p1 = (in_buf != nullptr && in_len > 0u) ? TEEC_MEMREF_TEMP_INPUT : TEEC_NONE;
    const uint32_t p2 = (out_buf != nullptr && out_cap > 0u) ? TEEC_MEMREF_TEMP_OUTPUT : TEEC_NONE;
    op.paramTypes = TEEC_PARAM_TYPES(TEEC_VALUE_INOUT, p1, p2, TEEC_NONE);
    op.params[0].value.a = val_a;
    op.params[0].value.b = val_b;
    if (p1 != TEEC_NONE) {
        op.params[1].tmpref.buffer = const_cast<uint8_t*>(in_buf);
        op.params[1].tmpref.size = in_len;
    }
    if (p2 != TEEC_NONE) {
        op.params[2].tmpref.buffer = out_buf;
        op.params[2].tmpref.size = out_cap;
    }

    uint32_t origin = TEEC_ORIGIN_COMMS;
    const TEEC_Result rc = TEEC_InvokeCommand(&sess_, cmd, &op, &origin);
    outcome.teec_result = rc;
    outcome.origin = origin;
    outcome.ret_a = op.params[0].value.a;
    outcome.ret_b = op.params[0].value.b;
    outcome.out_len = (p2 != TEEC_NONE) ? op.params[2].tmpref.size : 0u;
    outcome.transport_ok = (rc == TEEC_SUCCESS);
    return outcome;
}

KeyMintTaClient::KeyMintTaClient(std::unique_ptr<KeyMintTransport> transport, Pkcs8Parser parser)
    : transport_(std::move(transport)), pkcs8_parser_(std::move(parser)) {
    if (transport_) {
        transport_->open();
    }
}

TaInvokeOutcome KeyMintTaClient::invokeRawLocked(
    uint32_t cmd,
    uint32_t val_a,
    uint32_t val_b,
    const uint8_t* in_buf,
    size_t in_len,
    uint8_t* out_buf,
    size_t out_cap) {
    TaInvokeOutcome out{};
    if (!transport_) {
        return out;
    }
    if (!transport_->isOpen() && !transport_->open()) {
        return out;
    }
    out = transport_->invoke(cmd, val_a, val_b, in_buf, in_len, out_buf, out_cap);
    if (out.transport_ok && out.out_len > out_cap) {
        out.transport_ok = false;
        out.out_len = 0u;
    }
    if (isDeadSession(out)) {
        transport_->close();
        configured_ = false;
        shared_hmac_synced_ = false;
        early_boot_ended_synced_ = false;
        transport_->open();
    }
    return out;
}

bool KeyMintTaClient::replayStateLocked(uint32_t current_cmd) {
    if (current_cmd != kCmdConfigure && has_saved_config_ && !configured_) {
        TaInvokeOutcome res = invokeRawLocked(
            kCmdConfigure,
            0u,
            0u,
            saved_config_wire_.data(),
            saved_config_wire_.size(),
            nullptr,
            0u);
        if (!res.transport_ok || static_cast<int32_t>(res.ret_a) != kKmErrorOk) {
            return false;
        }
        configured_ = true;
    }
    if (current_cmd != kCmdConfigure && current_cmd != kCmdComputeSharedHmac &&
        has_saved_shared_hmac_ && !shared_hmac_synced_) {
        uint8_t check[kSharedHmacCheckBytes] = {};
        TaInvokeOutcome res = invokeRawLocked(
            kCmdComputeSharedHmac,
            0u,
            0u,
            saved_shared_hmac_wire_.data(),
            saved_shared_hmac_wire_.size(),
            check,
            sizeof(check));
        if (!res.transport_ok || static_cast<int32_t>(res.ret_a) != kKmErrorOk ||
            res.out_len != kSharedHmacCheckBytes) {
            return false;
        }
        shared_hmac_synced_ = true;
    }
    if (current_cmd != kCmdConfigure && current_cmd != kCmdComputeSharedHmac &&
        current_cmd != kCmdEarlyBootEnded && early_boot_ended_ && !early_boot_ended_synced_) {
        TaInvokeOutcome res = invokeRawLocked(
            kCmdEarlyBootEnded,
            0u,
            0u,
            nullptr,
            0u,
            nullptr,
            0u);
        if (!res.transport_ok || static_cast<int32_t>(res.ret_a) != kKmErrorOk) {
            return false;
        }
        early_boot_ended_synced_ = true;
    }
    return true;
}

TaInvokeOutcome KeyMintTaClient::invokeLocked(
    uint32_t cmd,
    uint32_t val_a,
    uint32_t val_b,
    const uint8_t* in_buf,
    size_t in_len,
    uint8_t* out_buf,
    size_t out_cap) {
    if (!replayStateLocked(cmd)) {
        return TaInvokeOutcome{};
    }
    TaInvokeOutcome out = invokeRawLocked(cmd, val_a, val_b, in_buf, in_len, out_buf, out_cap);
    if (!isDeadSession(out) || isOperationScopedCmd(cmd)) {
        return out;
    }
    if (!transport_ || !transport_->isOpen()) {
        return out;
    }
    if (!replayStateLocked(cmd)) {
        return out;
    }
    return invokeRawLocked(cmd, val_a, val_b, in_buf, in_len, out_buf, out_cap);
}

int32_t KeyMintTaClient::configure(const std::vector<KmParam>& params) {
    if (!validateParamSet(params)) {
        return kKmErrorInvalidArgument;
    }
    std::lock_guard<std::mutex> lock(mutex_);
    std::vector<uint8_t> wire = encodeParamSet(params);
    TaInvokeOutcome res = invokeLocked(
        kCmdConfigure,
        0u,
        0u,
        wire.data(),
        wire.size(),
        nullptr,
        0u);
    if (!res.transport_ok) {
        configured_ = false;
        return kKmErrorSecureHwCommunicationFailed;
    }
    const int32_t err = static_cast<int32_t>(res.ret_a);
    if (err == kKmErrorOk) {
        saved_config_wire_ = std::move(wire);
        has_saved_config_ = true;
        configured_ = true;
    }
    return err;
}

int32_t KeyMintTaClient::addRngEntropy(const std::vector<uint8_t>& data) {
    if (data.size() > kMaxRngEntropyBytes) {
        return kKmErrorInvalidInputLength;
    }
    return kKmErrorOk;
}

int32_t KeyMintTaClient::getKeyCharacteristicsLocked(
    const std::vector<uint8_t>& key_blob,
    const std::vector<uint8_t>& client_id,
    const std::vector<uint8_t>& app_data,
    KmCharacteristics* out) {
    if (out == nullptr) {
        return kKmErrorOutputParameterNull;
    }
    if (key_blob.empty() || !validateWireBlob(key_blob) || !validateWireBlob(client_id) ||
        !validateWireBlob(app_data)) {
        return kKmErrorInvalidArgument;
    }
    const std::vector<uint8_t> req = encodeGetKeyCharacteristicsReq(key_blob, client_id, app_data);
    std::vector<uint8_t> resp(kOutBufMedium);
    TaInvokeOutcome res = invokeLocked(
        kCmdGetKeyCharacteristics,
        0u,
        0u,
        req.data(),
        req.size(),
        resp.data(),
        resp.size());
    if (!res.transport_ok) {
        return kKmErrorSecureHwCommunicationFailed;
    }
    const int32_t err = static_cast<int32_t>(res.ret_a);
    if (err != kKmErrorOk) {
        return err;
    }
    if (!decodeCharacteristics(resp.data(), res.out_len, out)) {
        return kKmErrorUnknownError;
    }
    return kKmErrorOk;
}

int32_t KeyMintTaClient::getKeyCharacteristics(
    const std::vector<uint8_t>& key_blob,
    const std::vector<uint8_t>& client_id,
    const std::vector<uint8_t>& app_data,
    KmCharacteristics* out) {
    std::lock_guard<std::mutex> lock(mutex_);
    return getKeyCharacteristicsLocked(key_blob, client_id, app_data, out);
}

int32_t KeyMintTaClient::generateKey(
    const std::vector<KmParam>& key_params,
    const std::optional<KmAttestationKey>& attestation_key,
    KmKeyCreationResult* out) {
    if (out == nullptr) {
        return kKmErrorOutputParameterNull;
    }
    if (!validateParamSet(key_params) || !validateAttestationKey(attestation_key)) {
        return kKmErrorInvalidArgument;
    }
    std::lock_guard<std::mutex> lock(mutex_);
    const std::vector<uint8_t> req = encodeGenerateKeyReq(key_params, attestation_key);
    std::vector<uint8_t> resp(kOutBufLarge);
    TaInvokeOutcome res = invokeLocked(
        kCmdGenerateKey,
        0u,
        0u,
        req.data(),
        req.size(),
        resp.data(),
        resp.size());
    if (!res.transport_ok) {
        return kKmErrorSecureHwCommunicationFailed;
    }
    const int32_t err = static_cast<int32_t>(res.ret_a);
    if (err != kKmErrorOk) {
        return err;
    }
    if (!decodeGenerateKeyResp(resp.data(), res.out_len, &out->key_blob, &out->cert_chain)) {
        return kKmErrorUnknownError;
    }
    const std::vector<uint8_t> client_id = findBlobParam(key_params, kTagApplicationId);
    const std::vector<uint8_t> app_data = findBlobParam(key_params, kTagApplicationData);
    return getKeyCharacteristicsLocked(out->key_blob, client_id, app_data, &out->characteristics);
}

int32_t KeyMintTaClient::importKey(
    const std::vector<KmParam>& key_params,
    uint32_t key_format,
    const std::vector<uint8_t>& key_data,
    const std::optional<KmAttestationKey>& attestation_key,
    KmKeyCreationResult* out) {
    if (out == nullptr) {
        return kKmErrorOutputParameterNull;
    }
    if (key_params.empty() || key_data.empty() || !validateParamSet(key_params) ||
        !validateWireBlob(key_data) || !validateAttestationKey(attestation_key)) {
        return kKmErrorInvalidArgument;
    }
    uint32_t alg = 0;
    if (!extractUniqueAlgorithm(key_params, &alg)) {
        return kKmErrorInvalidArgument;
    }

    std::vector<uint8_t> req;
    ScopedVectorCleanse req_guard(req);
    bool asymmetric = false;
    if (alg == kAlgAes || alg == kAlgTripleDes || alg == kAlgHmac) {
        if (key_format != kKeyFormatRaw) {
            return kKmErrorUnsupportedKeyFormat;
        }
        req = encodeImportRawKeyReq(key_params, key_data);
    } else if (alg == kAlgRsa) {
        if (key_format != kKeyFormatPkcs8) {
            return kKmErrorUnsupportedKeyFormat;
        }
        if (!pkcs8_parser_.parse_rsa) {
            return kKmErrorUnimplemented;
        }
        RsaKeyComponents rsa{};
        int32_t parse_err = pkcs8_parser_.parse_rsa(key_data, &rsa);
        if (parse_err != kKmErrorOk) {
            return parse_err;
        }
        req = encodeImportRsaKeyReq(key_params, attestation_key, rsa);
        asymmetric = true;
    } else if (alg == kAlgEc) {
        if (key_format != kKeyFormatPkcs8) {
            return kKmErrorUnsupportedKeyFormat;
        }
        if (!pkcs8_parser_.parse_ec) {
            return kKmErrorUnimplemented;
        }
        EcKeyComponents ec{};
        int32_t parse_err = pkcs8_parser_.parse_ec(key_data, &ec);
        if (parse_err != kKmErrorOk) {
            return parse_err;
        }
        req = encodeImportEcKeyReq(key_params, attestation_key, ec);
        asymmetric = true;
    } else {
        return kKmErrorUnsupportedAlgorithm;
    }

    std::lock_guard<std::mutex> lock(mutex_);
    std::vector<uint8_t> resp(kOutBufLarge);
    ScopedVectorCleanse resp_guard(resp);
    TaInvokeOutcome res = invokeLocked(
        kCmdImportKey,
        0u,
        0u,
        req.data(),
        req.size(),
        resp.data(),
        resp.size());
    if (!res.transport_ok) {
        return kKmErrorSecureHwCommunicationFailed;
    }
    const int32_t err = static_cast<int32_t>(res.ret_a);
    if (err != kKmErrorOk) {
        return err;
    }
    if (!decodeImportKeyResp(resp.data(), res.out_len, asymmetric, out)) {
        return kKmErrorUnknownError;
    }
    return kKmErrorOk;
}

int32_t KeyMintTaClient::importWrappedKey(
    const std::vector<uint8_t>& wrapped_key,
    const std::vector<uint8_t>& wrapping_key,
    const std::vector<uint8_t>& masking_key,
    const std::vector<KmParam>& unwrapping_params,
    uint64_t password_sid,
    uint64_t biometric_sid,
    KmKeyCreationResult* out) {
    if (out == nullptr) {
        return kKmErrorOutputParameterNull;
    }
    if (wrapped_key.empty() || wrapping_key.empty() || masking_key.empty() ||
        !validateWireBlob(wrapped_key) || !validateWireBlob(wrapping_key) ||
        !validateWireBlob(masking_key) || !validateParamSet(unwrapping_params)) {
        return kKmErrorInvalidArgument;
    }
    std::lock_guard<std::mutex> lock(mutex_);
    std::vector<uint8_t> req = encodeImportWrappedKeyReq(
        wrapped_key,
        wrapping_key,
        masking_key,
        unwrapping_params,
        password_sid,
        biometric_sid);
    ScopedVectorCleanse req_guard(req);
    std::vector<uint8_t> resp(kOutBufLarge);
    ScopedVectorCleanse resp_guard(resp);
    TaInvokeOutcome res = invokeLocked(
        kCmdImportWrappedKey,
        0u,
        0u,
        req.data(),
        req.size(),
        resp.data(),
        resp.size());
    if (!res.transport_ok) {
        return kKmErrorSecureHwCommunicationFailed;
    }
    const int32_t err = static_cast<int32_t>(res.ret_a);
    if (err != kKmErrorOk) {
        return err;
    }
    if (!decodeImportWrappedKeyResp(resp.data(), res.out_len, out)) {
        return kKmErrorUnknownError;
    }
    return kKmErrorOk;
}

int32_t KeyMintTaClient::upgradeKey(
    const std::vector<uint8_t>& key_blob,
    const std::vector<KmParam>& upgrade_params,
    std::vector<uint8_t>* upgraded_blob) {
    if (upgraded_blob == nullptr) {
        return kKmErrorOutputParameterNull;
    }
    if (key_blob.empty() || !validateWireBlob(key_blob) || !validateParamSet(upgrade_params)) {
        return kKmErrorInvalidArgument;
    }
    std::lock_guard<std::mutex> lock(mutex_);
    const std::vector<uint8_t> req = encodeUpgradeKeyReq(upgrade_params, key_blob);
    std::vector<uint8_t> resp(kOutBufMedium);
    TaInvokeOutcome res = invokeLocked(
        kCmdUpgradeKey,
        0u,
        0u,
        req.data(),
        req.size(),
        resp.data(),
        resp.size());
    if (!res.transport_ok) {
        return kKmErrorSecureHwCommunicationFailed;
    }
    const int32_t err = static_cast<int32_t>(res.ret_a);
    if (err != kKmErrorOk) {
        return err;
    }
    upgraded_blob->assign(resp.data(), resp.data() + res.out_len);
    return kKmErrorOk;
}

int32_t KeyMintTaClient::deleteKey(const std::vector<uint8_t>& key_blob) {
    if (key_blob.empty()) {
        return kKmErrorInvalidArgument;
    }
    std::lock_guard<std::mutex> lock(mutex_);
    TaInvokeOutcome res = invokeLocked(
        kCmdDeleteKey,
        0u,
        0u,
        key_blob.data(),
        key_blob.size(),
        nullptr,
        0u);
    if (!res.transport_ok) {
        return kKmErrorSecureHwCommunicationFailed;
    }
    return static_cast<int32_t>(res.ret_a);
}

int32_t KeyMintTaClient::deleteAllKeys() {
    std::lock_guard<std::mutex> lock(mutex_);
    TaInvokeOutcome res = invokeLocked(kCmdDeleteAllKeys, 0u, 0u, nullptr, 0u, nullptr, 0u);
    if (!res.transport_ok) {
        return kKmErrorSecureHwCommunicationFailed;
    }
    return static_cast<int32_t>(res.ret_a);
}

int32_t KeyMintTaClient::begin(
    uint32_t purpose,
    const std::vector<uint8_t>& key_blob,
    const std::vector<KmParam>& in_params,
    const std::optional<KmHwAuthToken>& auth_token,
    KmBeginResult* out) {
    if (out == nullptr) {
        return kKmErrorOutputParameterNull;
    }
    if (!validateWireBlob(key_blob) || !validateParamSet(in_params)) {
        return kKmErrorInvalidArgument;
    }
    std::lock_guard<std::mutex> lock(mutex_);
    std::vector<uint8_t> tok = encodeHwAuthToken(auth_token);
    ScopedVectorCleanse tok_guard(tok);
    std::vector<uint8_t> req = encodeBeginReq(key_blob, in_params, tok);
    ScopedVectorCleanse req_guard(req);
    std::vector<uint8_t> resp(kOutBufMedium);
    ScopedVectorCleanse resp_guard(resp);
    TaInvokeOutcome res = invokeLocked(
        kCmdBegin,
        purpose,
        0u,
        req.data(),
        req.size(),
        resp.data(),
        resp.size());
    if (!res.transport_ok) {
        return kKmErrorSecureHwCommunicationFailed;
    }
    const int32_t err = static_cast<int32_t>(res.ret_a);
    if (err != kKmErrorOk) {
        return err;
    }
    out->operation_handle = static_cast<uint64_t>(res.ret_b);
    if (!decodeBeginResp(resp.data(), res.out_len, &out->out_params)) {
        return kKmErrorUnknownError;
    }
    return kKmErrorOk;
}

int32_t KeyMintTaClient::updateLocked(
    uint64_t op_handle,
    const std::vector<KmParam>& in_params,
    const std::vector<uint8_t>& input,
    const std::vector<uint8_t>& encoded_auth_token,
    KmUpdateResult* out) {
    if (out == nullptr) {
        return kKmErrorOutputParameterNull;
    }
    if (input.size() > kMaxUpdateInputBytes) {
        return kKmErrorInvalidInputLength;
    }
    if (!validateParamSet(in_params) || !validateWireBlob(encoded_auth_token)) {
        return kKmErrorInvalidArgument;
    }
    std::vector<uint8_t> req = encodeUpdateReq(input, in_params, encoded_auth_token);
    ScopedVectorCleanse req_guard(req);
    const size_t out_cap = std::max<size_t>(kOutBufMedium, input.size() + 16u);
    std::vector<uint8_t> resp(out_cap);
    ScopedVectorCleanse resp_guard(resp);
    TaInvokeOutcome res = invokeLocked(
        kCmdUpdate,
        static_cast<uint32_t>(op_handle),
        0u,
        req.data(),
        req.size(),
        resp.data(),
        resp.size());
    if (!res.transport_ok) {
        return kKmErrorSecureHwCommunicationFailed;
    }
    const int32_t err = static_cast<int32_t>(res.ret_a);
    if (err != kKmErrorOk) {
        return err;
    }
    out->input_consumed = res.ret_b;
    out->output.assign(resp.data(), resp.data() + res.out_len);
    return kKmErrorOk;
}

int32_t KeyMintTaClient::update(
    uint64_t op_handle,
    const std::vector<KmParam>& in_params,
    const std::vector<uint8_t>& input,
    const std::optional<KmHwAuthToken>& auth_token,
    KmUpdateResult* out) {
    std::lock_guard<std::mutex> lock(mutex_);
    std::vector<uint8_t> tok = encodeHwAuthToken(auth_token);
    ScopedVectorCleanse tok_guard(tok);
    return updateLocked(op_handle, in_params, input, tok, out);
}

int32_t KeyMintTaClient::finish(
    uint64_t op_handle,
    const std::vector<KmParam>& in_params,
    const std::vector<uint8_t>& input,
    const std::vector<uint8_t>& signature,
    const std::optional<KmHwAuthToken>& auth_token,
    KmFinishResult* out) {
    if (out == nullptr) {
        return kKmErrorOutputParameterNull;
    }
    if (!validateParamSet(in_params) || !validateWireBlob(signature)) {
        return kKmErrorInvalidArgument;
    }
    std::lock_guard<std::mutex> lock(mutex_);
    std::vector<uint8_t> tok = encodeHwAuthToken(auth_token);
    ScopedVectorCleanse tok_guard(tok);
    std::vector<uint8_t> update_out;
    ScopedVectorCleanse update_guard(update_out);
    if (!input.empty()) {
        KmUpdateResult upd{};
        const int32_t upd_err = updateLocked(op_handle, {}, input, tok, &upd);
        if (upd_err != kKmErrorOk) {
            return upd_err;
        }
        if (upd.input_consumed != input.size()) {
            abortLocked(op_handle);
            return kKmErrorInvalidInputLength;
        }
        update_out = std::move(upd.output);
    }

    std::vector<uint8_t> req = encodeFinishReq(signature, in_params, tok);
    ScopedVectorCleanse req_guard(req);
    std::vector<uint8_t> resp(kOutBufMedium);
    ScopedVectorCleanse resp_guard(resp);
    TaInvokeOutcome res = invokeLocked(
        kCmdFinish,
        static_cast<uint32_t>(op_handle),
        0u,
        req.data(),
        req.size(),
        resp.data(),
        resp.size());
    if (!res.transport_ok) {
        return kKmErrorSecureHwCommunicationFailed;
    }
    const int32_t err = static_cast<int32_t>(res.ret_a);
    if (err != kKmErrorOk) {
        return err;
    }
    KmFinishResult fin{};
    if (!decodeFinishResp(resp.data(), res.out_len, &fin)) {
        return kKmErrorUnknownError;
    }
    ScopedVectorCleanse fin_guard(fin.output);
    out->output = std::move(update_out);
    out->output.insert(out->output.end(), fin.output.begin(), fin.output.end());
    out->out_params = std::move(fin.out_params);
    return kKmErrorOk;
}

int32_t KeyMintTaClient::abortLocked(uint64_t op_handle) {
    TaInvokeOutcome res = invokeLocked(
        kCmdAbort,
        static_cast<uint32_t>(op_handle),
        0u,
        nullptr,
        0u,
        nullptr,
        0u);
    if (!res.transport_ok) {
        return kKmErrorSecureHwCommunicationFailed;
    }
    return static_cast<int32_t>(res.ret_a);
}

int32_t KeyMintTaClient::abort(uint64_t op_handle) {
    std::lock_guard<std::mutex> lock(mutex_);
    return abortLocked(op_handle);
}

int32_t KeyMintTaClient::getHmacSharingParameters(KmHmacSharingParams* out) {
    if (out == nullptr) {
        return kKmErrorOutputParameterNull;
    }
    std::lock_guard<std::mutex> lock(mutex_);
    std::vector<uint8_t> resp(kOutBufSmall);
    TaInvokeOutcome res = invokeLocked(
        kCmdGetHmacSharingParameters,
        0u,
        0u,
        nullptr,
        0u,
        resp.data(),
        resp.size());
    if (!res.transport_ok) {
        return kKmErrorSecureHwCommunicationFailed;
    }
    const int32_t err = static_cast<int32_t>(res.ret_a);
    if (err != kKmErrorOk) {
        return err;
    }
    if (!decodeHmacSharingParamsResp(resp.data(), res.out_len, out)) {
        return kKmErrorUnknownError;
    }
    return kKmErrorOk;
}

int32_t KeyMintTaClient::computeSharedHmac(
    const std::vector<KmHmacSharingParams>& params,
    std::vector<uint8_t>* sharing_check) {
    if (sharing_check == nullptr) {
        return kKmErrorOutputParameterNull;
    }
    if (!validateHmacSharingParams(params)) {
        return kKmErrorInvalidArgument;
    }
    std::lock_guard<std::mutex> lock(mutex_);
    const std::vector<uint8_t> req = encodeComputeSharedHmacReq(params);
    uint8_t resp[kSharedHmacCheckBytes] = {};
    TaInvokeOutcome res = invokeLocked(
        kCmdComputeSharedHmac,
        0u,
        0u,
        req.data(),
        req.size(),
        resp,
        sizeof(resp));
    if (!res.transport_ok) {
        return kKmErrorSecureHwCommunicationFailed;
    }
    const int32_t err = static_cast<int32_t>(res.ret_a);
    if (err != kKmErrorOk) {
        return err;
    }
    if (res.out_len != kSharedHmacCheckBytes) {
        return kKmErrorUnknownError;
    }
    saved_shared_hmac_wire_ = req;
    has_saved_shared_hmac_ = true;
    shared_hmac_synced_ = true;
    sharing_check->assign(resp, resp + kSharedHmacCheckBytes);
    return kKmErrorOk;
}

int32_t KeyMintTaClient::verifyAuthorization(
    uint64_t challenge,
    const std::vector<KmParam>& params,
    const std::optional<KmHwAuthToken>& auth_token,
    KmVerificationToken* out) {
    if (out == nullptr) {
        return kKmErrorOutputParameterNull;
    }
    if (!validateParamSet(params)) {
        return kKmErrorInvalidArgument;
    }
    std::lock_guard<std::mutex> lock(mutex_);
    std::vector<uint8_t> tok = encodeHwAuthToken(auth_token);
    ScopedVectorCleanse tok_guard(tok);
    std::vector<uint8_t> req = encodeVerifyAuthorizationReq(challenge, params, tok);
    ScopedVectorCleanse req_guard(req);
    if (req.size() > std::numeric_limits<size_t>::max() - 100u) {
        return kKmErrorInvalidInputLength;
    }
    std::vector<uint8_t> resp(req.size() + 100u);
    TaInvokeOutcome res = invokeLocked(
        kCmdVerifyAuthorization,
        0u,
        0u,
        req.data(),
        req.size(),
        resp.data(),
        resp.size());
    if (!res.transport_ok) {
        return kKmErrorSecureHwCommunicationFailed;
    }
    const int32_t err = static_cast<int32_t>(res.ret_a);
    if (err != kKmErrorOk) {
        return err;
    }
    if (!decodeVerifyAuthorizationResp(resp.data(), res.out_len, out)) {
        return kKmErrorUnknownError;
    }
    return kKmErrorOk;
}

int32_t KeyMintTaClient::deviceLocked(bool password_only, const KmVerificationToken& token) {
    std::lock_guard<std::mutex> lock(mutex_);
    const std::vector<uint8_t> req = encodeDeviceLockedReq(password_only, token);
    TaInvokeOutcome res = invokeLocked(
        kCmdDeviceLocked,
        0u,
        0u,
        req.data(),
        req.size(),
        nullptr,
        0u);
    if (!res.transport_ok) {
        return kKmErrorSecureHwCommunicationFailed;
    }
    return static_cast<int32_t>(res.ret_a);
}

int32_t KeyMintTaClient::earlyBootEnded() {
    std::lock_guard<std::mutex> lock(mutex_);
    TaInvokeOutcome res = invokeLocked(kCmdEarlyBootEnded, 0u, 0u, nullptr, 0u, nullptr, 0u);
    if (!res.transport_ok) {
        return kKmErrorSecureHwCommunicationFailed;
    }
    const int32_t err = static_cast<int32_t>(res.ret_a);
    if (err == kKmErrorOk) {
        early_boot_ended_ = true;
        early_boot_ended_synced_ = true;
    }
    return err;
}

int32_t KeyMintTaClient::convertStorageKeyToEphemeral(
    const std::vector<uint8_t>& storage_key_blob,
    std::vector<uint8_t>* ephemeral_key) {
    if (ephemeral_key == nullptr) {
        return kKmErrorOutputParameterNull;
    }
    if (storage_key_blob.empty()) {
        return kKmErrorInvalidArgument;
    }
    std::lock_guard<std::mutex> lock(mutex_);
    std::vector<uint8_t> resp(storage_key_blob.size());
    ScopedVectorCleanse resp_guard(resp);
    TaInvokeOutcome res = invokeLocked(
        kCmdConvertStorageKeyToEphemeral,
        0u,
        0u,
        storage_key_blob.data(),
        storage_key_blob.size(),
        resp.data(),
        resp.size());
    if (!res.transport_ok) {
        return kKmErrorSecureHwCommunicationFailed;
    }
    const int32_t err = static_cast<int32_t>(res.ret_a);
    if (err != kKmErrorOk) {
        return err;
    }
    ephemeral_key->assign(resp.data(), resp.data() + res.out_len);
    return kKmErrorOk;
}

int32_t KeyMintTaClient::rkpGetHardwareInfo(KmRkpHardwareInfo* out) {
    if (out == nullptr) {
        return kKmErrorOutputParameterNull;
    }
    std::lock_guard<std::mutex> lock(mutex_);
    TaInvokeOutcome res = invokeLocked(kCmdRkpGetHardwareInfo, 0u, 0u, nullptr, 0u, nullptr, 0u);
    if (!res.transport_ok) {
        return kKmErrorSecureHwCommunicationFailed;
    }
    out->version_number = static_cast<int32_t>(res.ret_a);
    out->supported_eek_curve = static_cast<int32_t>(res.ret_b);
    return kKmErrorOk;
}

int32_t KeyMintTaClient::rkpGenerateEcdsaP256KeyPair(bool test_mode, KmRkpKeyPairResult* out) {
    if (out == nullptr) {
        return kKmErrorOutputParameterNull;
    }
    std::lock_guard<std::mutex> lock(mutex_);
    std::vector<uint8_t> resp(kOutBufMedium);
    TaInvokeOutcome res = invokeLocked(
        kCmdRkpGenerateKeyPair,
        test_mode ? 1u : 0u,
        0u,
        nullptr,
        0u,
        resp.data(),
        resp.size());
    if (!res.transport_ok) {
        return kKmErrorSecureHwCommunicationFailed;
    }
    const int32_t err = static_cast<int32_t>(res.ret_a);
    if (err != kKmErrorOk) {
        return err;
    }
    if (!decodeRkpKeyPairResp(resp.data(), res.out_len, out)) {
        return kKmErrorUnknownError;
    }
    return kKmErrorOk;
}

int32_t KeyMintTaClient::rkpGenerateCertificateRequest(
    bool test_mode,
    const std::vector<std::vector<uint8_t>>& keys_to_sign,
    const std::vector<uint8_t>& eek_chain,
    const std::vector<uint8_t>& challenge,
    KmRkpCsrResult* out) {
    if (out == nullptr) {
        return kKmErrorOutputParameterNull;
    }
    if (!validateRkpCsrInputs(keys_to_sign, eek_chain, challenge)) {
        return kKmErrorInvalidArgument;
    }
    std::lock_guard<std::mutex> lock(mutex_);
    const std::vector<uint8_t> req = encodeRkpCsrReq(keys_to_sign, eek_chain, challenge);
    std::vector<uint8_t> resp(kOutBufLarge);
    TaInvokeOutcome res = invokeLocked(
        kCmdRkpGenerateCertificateRequest,
        test_mode ? 1u : 0u,
        0u,
        req.data(),
        req.size(),
        resp.data(),
        resp.size());
    if (!res.transport_ok) {
        return kKmErrorSecureHwCommunicationFailed;
    }
    const int32_t err = static_cast<int32_t>(res.ret_a);
    if (err != kKmErrorOk) {
        return err;
    }
    if (!decodeRkpCsrResp(resp.data(), res.out_len, out)) {
        return kKmErrorUnknownError;
    }
    return kKmErrorOk;
}

bool KeyMintTaClient::isSharedSecretReady() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return has_saved_shared_hmac_;
}

}
