/*
 * SPDX-FileCopyrightText: 2026 The LineageOS Project
 * SPDX-License-Identifier: Apache-2.0
 */
#include "KeyMintWire.h"

#include <algorithm>
#include <cstring>
#include <limits>

namespace mindone::keymint {

namespace {

constexpr size_t kWireParamRecordSize = 24u;
constexpr uint32_t kMaxWireParamCount = 4096u;
constexpr uint32_t kMaxCertCount = 32u;
constexpr size_t kMaxWireBlobSize = 16u * 1024u * 1024u;
constexpr uint32_t kMaxRkpKeysCount = 256u;

void appendU8(std::vector<uint8_t>& out, uint8_t v) {
    out.push_back(v);
}

void appendU32Le(std::vector<uint8_t>& out, uint32_t v) {
    out.push_back(static_cast<uint8_t>(v & 0xFFu));
    out.push_back(static_cast<uint8_t>((v >> 8) & 0xFFu));
    out.push_back(static_cast<uint8_t>((v >> 16) & 0xFFu));
    out.push_back(static_cast<uint8_t>((v >> 24) & 0xFFu));
}

void appendU64Le(std::vector<uint8_t>& out, uint64_t v) {
    for (int i = 0; i < 8; ++i) {
        out.push_back(static_cast<uint8_t>((v >> (i * 8)) & 0xFFu));
    }
}

void appendU32Be(std::vector<uint8_t>& out, uint32_t v) {
    out.push_back(static_cast<uint8_t>((v >> 24) & 0xFFu));
    out.push_back(static_cast<uint8_t>((v >> 16) & 0xFFu));
    out.push_back(static_cast<uint8_t>((v >> 8) & 0xFFu));
    out.push_back(static_cast<uint8_t>(v & 0xFFu));
}

void appendU64Be(std::vector<uint8_t>& out, uint64_t v) {
    for (int i = 7; i >= 0; --i) {
        out.push_back(static_cast<uint8_t>((v >> (i * 8)) & 0xFFu));
    }
}

void appendBytes(std::vector<uint8_t>& out, const uint8_t* ptr, size_t n) {
    if (n > 0 && ptr != nullptr) {
        out.insert(out.end(), ptr, ptr + n);
    }
}

void appendLenPrefixed(std::vector<uint8_t>& out, const std::vector<uint8_t>& data) {
    const size_t n = std::min<size_t>(data.size(), kMaxWireBlobSize);
    appendU32Le(out, static_cast<uint32_t>(n));
    appendBytes(out, data.data(), n);
}

void appendAttestationBlock(
    std::vector<uint8_t>& out,
    const std::optional<KmAttestationKey>& attestation_key) {
    if (!attestation_key.has_value()) {
        appendU32Le(out, 0u);
        return;
    }
    const std::vector<uint8_t> att_params = encodeParamSet(attestation_key->attest_key_params);
    const size_t params_len = std::min<size_t>(att_params.size(), kMaxWireBlobSize);
    const size_t blob_len = std::min<size_t>(attestation_key->key_blob.size(), kMaxWireBlobSize);
    const size_t subj_len =
        std::min<size_t>(attestation_key->issuer_subject_name.size(), kMaxWireBlobSize);
    const uint64_t total =
        12ull + static_cast<uint64_t>(params_len) + static_cast<uint64_t>(blob_len) +
        static_cast<uint64_t>(subj_len);
    if (total > std::numeric_limits<uint32_t>::max()) {
        appendU32Le(out, 0u);
        return;
    }
    appendU32Le(out, static_cast<uint32_t>(total));
    appendU32Le(out, static_cast<uint32_t>(params_len));
    appendBytes(out, att_params.data(), params_len);
    appendU32Le(out, static_cast<uint32_t>(blob_len));
    appendBytes(out, attestation_key->key_blob.data(), blob_len);
    appendU32Le(out, static_cast<uint32_t>(subj_len));
    appendBytes(out, attestation_key->issuer_subject_name.data(), subj_len);
}

class Reader {
  public:
    Reader(const uint8_t* data, size_t len) : data_(data), len_(len) {}

    size_t remaining() const {
        return len_ - pos_;
    }

    size_t position() const {
        return pos_;
    }

    bool readU32Le(uint32_t* out) {
        if (remaining() < 4u) return false;
        const uint8_t* p = data_ + pos_;
        *out = static_cast<uint32_t>(p[0]) | (static_cast<uint32_t>(p[1]) << 8) |
               (static_cast<uint32_t>(p[2]) << 16) | (static_cast<uint32_t>(p[3]) << 24);
        pos_ += 4u;
        return true;
    }

    bool readU64Le(uint64_t* out) {
        if (remaining() < 8u) return false;
        uint64_t v = 0;
        const uint8_t* p = data_ + pos_;
        for (int i = 0; i < 8; ++i) {
            v |= static_cast<uint64_t>(p[i]) << (i * 8);
        }
        *out = v;
        pos_ += 8u;
        return true;
    }

    bool readBytes(size_t n, std::vector<uint8_t>* out) {
        if (remaining() < n) return false;
        out->assign(data_ + pos_, data_ + pos_ + n);
        pos_ += n;
        return true;
    }

    bool readRaw(size_t n, uint8_t* dst) {
        if (remaining() < n) return false;
        if (n > 0) {
            memcpy(dst, data_ + pos_, n);
        }
        pos_ += n;
        return true;
    }

    bool readLenPrefixed(std::vector<uint8_t>* out) {
        uint32_t n = 0;
        if (!readU32Le(&n) || n > kMaxWireBlobSize) return false;
        return readBytes(n, out);
    }

    bool skip(size_t n) {
        if (remaining() < n) return false;
        pos_ += n;
        return true;
    }

  private:
    const uint8_t* data_;
    size_t len_;
    size_t pos_ = 0;
};

bool isBlobTag(uint32_t tag) {
    const uint32_t t = tag & kTagTypeMask;
    return t == kTagTypeBignum || t == kTagTypeBytes;
}

bool decodeCertChain(Reader& r, std::vector<std::vector<uint8_t>>* cert_chain) {
    uint32_t count = 0;
    if (!r.readU32Le(&count) || count > kMaxCertCount || r.remaining() / 4u < count) {
        return false;
    }
    cert_chain->clear();
    cert_chain->reserve(count);
    for (uint32_t i = 0; i < count; ++i) {
        std::vector<uint8_t> cert;
        if (!r.readLenPrefixed(&cert)) {
            return false;
        }
        cert_chain->push_back(std::move(cert));
    }
    return true;
}

size_t encodedParamSetSize(const std::vector<KmParam>& params) {
    size_t total = 4u;
    for (const auto& p : params) {
        total += kWireParamRecordSize;
        const uint32_t type = p.tag & kTagTypeMask;
        if (type == kTagTypeBignum || type == kTagTypeBytes) {
            total += p.blob_value.size();
        }
    }
    return total;
}

size_t encodedAttestationBlockSize(const std::optional<KmAttestationKey>& attestation_key) {
    if (!attestation_key.has_value()) {
        return 4u;
    }
    return 16u + encodedParamSetSize(attestation_key->attest_key_params) +
           attestation_key->key_blob.size() + attestation_key->issuer_subject_name.size();
}

}

bool validateWireBlob(const std::vector<uint8_t>& blob) {
    return blob.size() <= kMaxWireBlobSize;
}

bool validateParamSet(const std::vector<KmParam>& params) {
    if (params.size() > kMaxWireParamCount) {
        return false;
    }
    size_t total = 4u;
    for (const auto& p : params) {
        if (total > kMaxWireBlobSize - kWireParamRecordSize) {
            return false;
        }
        total += kWireParamRecordSize;
        const uint32_t type = p.tag & kTagTypeMask;
        if (type == kTagTypeBignum || type == kTagTypeBytes) {
            if (p.blob_value.size() > kMaxWireBlobSize ||
                p.blob_value.size() > kMaxWireBlobSize - total) {
                return false;
            }
            total += p.blob_value.size();
        }
    }
    return true;
}

bool validateAttestationKey(const std::optional<KmAttestationKey>& attestation_key) {
    if (!attestation_key.has_value()) {
        return true;
    }
    if (!validateParamSet(attestation_key->attest_key_params) ||
        !validateWireBlob(attestation_key->key_blob) ||
        !validateWireBlob(attestation_key->issuer_subject_name)) {
        return false;
    }
    const uint64_t total =
        12ull + static_cast<uint64_t>(encodedParamSetSize(attestation_key->attest_key_params)) +
        static_cast<uint64_t>(attestation_key->key_blob.size()) +
        static_cast<uint64_t>(attestation_key->issuer_subject_name.size());
    return total <= std::numeric_limits<uint32_t>::max();
}

bool validateHmacSharingParams(const std::vector<KmHmacSharingParams>& params) {
    if (params.size() > kMaxWireParamCount) {
        return false;
    }
    for (const auto& p : params) {
        if (p.seed.size() > kMaxWireBlobSize || p.nonce.size() > kMaxWireBlobSize ||
            p.seed.size() > kMaxWireBlobSize - p.nonce.size()) {
            return false;
        }
    }
    return true;
}

bool validateRkpCsrInputs(
    const std::vector<std::vector<uint8_t>>& keys_to_sign,
    const std::vector<uint8_t>& eek_chain,
    const std::vector<uint8_t>& challenge) {
    if (keys_to_sign.size() > kMaxRkpKeysCount || !validateWireBlob(eek_chain) ||
        !validateWireBlob(challenge)) {
        return false;
    }
    for (const auto& k : keys_to_sign) {
        if (!validateWireBlob(k)) {
            return false;
        }
    }
    return true;
}

std::vector<uint8_t> encodeParamSet(const std::vector<KmParam>& params) {
    std::vector<uint8_t> out;
    const size_t count = std::min<size_t>(params.size(), kMaxWireParamCount);
    size_t reserve_bytes = 4u + count * kWireParamRecordSize;
    for (size_t i = 0; i < count; ++i) {
        const uint32_t type = params[i].tag & kTagTypeMask;
        if (type == kTagTypeBignum || type == kTagTypeBytes) {
            reserve_bytes += std::min<size_t>(params[i].blob_value.size(), kMaxWireBlobSize);
        }
    }
    out.reserve(reserve_bytes);
    appendU32Le(out, static_cast<uint32_t>(count));
    for (size_t i = 0; i < count; ++i) {
        const auto& p = params[i];
        uint8_t rec[kWireParamRecordSize] = {};
        memcpy(rec + 0, &p.tag, 4);
        const uint32_t type = p.tag & kTagTypeMask;
        if (type == kTagTypeEnum || type == kTagTypeEnumRep || type == kTagTypeUint ||
            type == kTagTypeUintRep) {
            const uint32_t v = static_cast<uint32_t>(p.integer_value);
            memcpy(rec + 8, &v, 4);
            appendBytes(out, rec, sizeof(rec));
        } else if (type == kTagTypeUlong || type == kTagTypeDate || type == kTagTypeUlongRep) {
            memcpy(rec + 8, &p.integer_value, 8);
            appendBytes(out, rec, sizeof(rec));
        } else if (type == kTagTypeBool) {
            rec[8] = p.integer_value != 0 ? 1u : 0u;
            appendBytes(out, rec, sizeof(rec));
        } else if (type == kTagTypeBignum || type == kTagTypeBytes) {
            const size_t blob_n = std::min<size_t>(p.blob_value.size(), kMaxWireBlobSize);
            const uint64_t blob_len = static_cast<uint64_t>(blob_n);
            memcpy(rec + 16, &blob_len, 8);
            appendBytes(out, rec, sizeof(rec));
            appendBytes(out, p.blob_value.data(), blob_n);
        } else {
            appendBytes(out, rec, sizeof(rec));
        }
    }
    return out;
}

bool decodeParamSet(const uint8_t* data, size_t len, size_t* consumed, std::vector<KmParam>* out) {
    if (data == nullptr || out == nullptr) {
        return false;
    }
    Reader r(data, len);
    uint32_t count = 0;
    if (!r.readU32Le(&count) || count > kMaxWireParamCount ||
        r.remaining() / kWireParamRecordSize < count) {
        return false;
    }
    out->clear();
    out->reserve(count);
    for (uint32_t i = 0; i < count; ++i) {
        uint8_t rec[kWireParamRecordSize];
        if (!r.readRaw(sizeof(rec), rec)) {
            return false;
        }
        KmParam p;
        uint32_t tag = 0;
        memcpy(&tag, rec + 0, 4);
        p.tag = tag;
        const uint32_t type = tag & kTagTypeMask;
        if (type == kTagTypeEnum || type == kTagTypeEnumRep || type == kTagTypeUint ||
            type == kTagTypeUintRep) {
            uint32_t v = 0;
            memcpy(&v, rec + 8, 4);
            p.integer_value = v;
        } else if (type == kTagTypeUlong || type == kTagTypeDate || type == kTagTypeUlongRep) {
            uint64_t v = 0;
            memcpy(&v, rec + 8, 8);
            p.integer_value = v;
        } else if (type == kTagTypeBool) {
            p.integer_value = rec[8] != 0 ? 1u : 0u;
        } else if (isBlobTag(tag)) {
            uint64_t blob_len = 0;
            memcpy(&blob_len, rec + 16, 8);
            if (blob_len > kMaxWireBlobSize || blob_len > r.remaining()) {
                return false;
            }
            if (!r.readBytes(static_cast<size_t>(blob_len), &p.blob_value)) {
                return false;
            }
        }
        out->push_back(std::move(p));
    }
    if (consumed != nullptr) {
        *consumed = r.position();
    }
    return true;
}

bool decodeCharacteristics(const uint8_t* data, size_t len, KmCharacteristics* out) {
    if (data == nullptr || out == nullptr) {
        return false;
    }
    out->hw_enforced.clear();
    out->sw_enforced.clear();
    size_t consumed_hw = 0;
    if (!decodeParamSet(data, len, &consumed_hw, &out->hw_enforced)) {
        return false;
    }
    if (consumed_hw < len) {
        size_t consumed_sw = 0;
        if (!decodeParamSet(data + consumed_hw, len - consumed_hw, &consumed_sw, &out->sw_enforced)) {
            return false;
        }
    }
    return true;
}

std::vector<uint8_t> encodeHwAuthToken(const std::optional<KmHwAuthToken>& token) {
    if (!token.has_value() || token->mac.size() != kVerificationTokenMacBytes) {
        return {};
    }
    std::vector<uint8_t> out;
    out.reserve(kHwAuthTokenBytes);
    appendU8(out, 0u);
    appendU64Le(out, static_cast<uint64_t>(token->challenge));
    appendU64Le(out, static_cast<uint64_t>(token->user_id));
    appendU64Le(out, static_cast<uint64_t>(token->authenticator_id));
    appendU32Be(out, token->authenticator_type);
    appendU64Be(out, static_cast<uint64_t>(token->timestamp_ms));
    appendBytes(out, token->mac.data(), kVerificationTokenMacBytes);
    return out;
}

std::vector<uint8_t> encodeGenerateKeyReq(
    const std::vector<KmParam>& key_params,
    const std::optional<KmAttestationKey>& attestation_key) {
    std::vector<uint8_t> out;
    appendLenPrefixed(out, encodeParamSet(key_params));
    appendAttestationBlock(out, attestation_key);
    return out;
}

bool decodeGenerateKeyResp(
    const uint8_t* data,
    size_t len,
    std::vector<uint8_t>* key_blob,
    std::vector<std::vector<uint8_t>>* cert_chain) {
    if (data == nullptr || key_blob == nullptr || cert_chain == nullptr) {
        return false;
    }
    Reader r(data, len);
    if (!r.readLenPrefixed(key_blob)) {
        return false;
    }
    if (r.remaining() == 0u) {
        cert_chain->clear();
        return true;
    }
    return decodeCertChain(r, cert_chain);
}

std::vector<uint8_t> encodeGetKeyCharacteristicsReq(
    const std::vector<uint8_t>& key_blob,
    const std::vector<uint8_t>& client_id,
    const std::vector<uint8_t>& app_data) {
    std::vector<uint8_t> out;
    appendLenPrefixed(out, key_blob);
    appendLenPrefixed(out, client_id);
    appendLenPrefixed(out, app_data);
    return out;
}

std::vector<uint8_t> encodeBeginReq(
    const std::vector<uint8_t>& key_blob,
    const std::vector<KmParam>& in_params,
    const std::vector<uint8_t>& auth_token) {
    const std::vector<uint8_t> param_wire = encodeParamSet(in_params);
    std::vector<uint8_t> out;
    out.reserve(12u + key_blob.size() + param_wire.size() + auth_token.size());
    appendLenPrefixed(out, key_blob);
    appendLenPrefixed(out, param_wire);
    appendLenPrefixed(out, auth_token);
    return out;
}

bool decodeBeginResp(const uint8_t* data, size_t len, std::vector<KmParam>* out_params) {
    if (out_params == nullptr) {
        return false;
    }
    out_params->clear();
    if (data == nullptr || len == 0u) {
        return true;
    }
    return decodeParamSet(data, len, nullptr, out_params);
}

std::vector<uint8_t> encodeUpdateReq(
    const std::vector<uint8_t>& input,
    const std::vector<KmParam>& in_params,
    const std::vector<uint8_t>& auth_token) {
    const std::vector<uint8_t> param_wire = encodeParamSet(in_params);
    std::vector<uint8_t> out;
    out.reserve(12u + input.size() + param_wire.size() + auth_token.size());
    appendLenPrefixed(out, input);
    appendLenPrefixed(out, param_wire);
    appendLenPrefixed(out, auth_token);
    return out;
}

std::vector<uint8_t> encodeFinishReq(
    const std::vector<uint8_t>& signature,
    const std::vector<KmParam>& in_params,
    const std::vector<uint8_t>& auth_token) {
    const std::vector<uint8_t> param_wire = encodeParamSet(in_params);
    std::vector<uint8_t> out;
    out.reserve(12u + signature.size() + param_wire.size() + auth_token.size());
    appendLenPrefixed(out, signature);
    appendLenPrefixed(out, param_wire);
    appendLenPrefixed(out, auth_token);
    return out;
}

bool decodeFinishResp(const uint8_t* data, size_t len, KmFinishResult* out) {
    if (data == nullptr || out == nullptr) {
        return false;
    }
    Reader r(data, len);
    if (!r.readLenPrefixed(&out->output)) {
        return false;
    }
    out->out_params.clear();
    if (r.remaining() == 0u) {
        return true;
    }
    std::vector<uint8_t> params_blob;
    if (!r.readLenPrefixed(&params_blob)) {
        return false;
    }
    if (params_blob.empty()) {
        return true;
    }
    return decodeParamSet(params_blob.data(), params_blob.size(), nullptr, &out->out_params);
}

std::vector<uint8_t> encodeImportRawKeyReq(
    const std::vector<KmParam>& key_params,
    const std::vector<uint8_t>& raw_key) {
    const std::vector<uint8_t> param_wire = encodeParamSet(key_params);
    std::vector<uint8_t> out;
    out.reserve(8u + param_wire.size() + raw_key.size());
    appendLenPrefixed(out, param_wire);
    appendU32Le(out, 0u);
    appendBytes(out, raw_key.data(), raw_key.size());
    return out;
}

std::vector<uint8_t> encodeImportRsaKeyReq(
    const std::vector<KmParam>& key_params,
    const std::optional<KmAttestationKey>& attestation_key,
    const RsaKeyComponents& rsa) {
    const std::vector<uint8_t> param_wire = encodeParamSet(key_params);
    std::vector<uint8_t> out;
    out.reserve(
        4u + param_wire.size() + encodedAttestationBlockSize(attestation_key) + 32u +
        rsa.n.size() + rsa.e.size() + rsa.d.size() + rsa.p.size() + rsa.q.size() +
        rsa.dmp1.size() + rsa.dmq1.size() + rsa.iqmp.size());
    appendLenPrefixed(out, param_wire);
    appendAttestationBlock(out, attestation_key);
    appendLenPrefixed(out, rsa.n);
    appendLenPrefixed(out, rsa.e);
    appendLenPrefixed(out, rsa.d);
    appendLenPrefixed(out, rsa.p);
    appendLenPrefixed(out, rsa.q);
    appendLenPrefixed(out, rsa.dmp1);
    appendLenPrefixed(out, rsa.dmq1);
    appendLenPrefixed(out, rsa.iqmp);
    return out;
}

std::vector<uint8_t> encodeImportEcKeyReq(
    const std::vector<KmParam>& key_params,
    const std::optional<KmAttestationKey>& attestation_key,
    const EcKeyComponents& ec) {
    const std::vector<uint8_t> param_wire = encodeParamSet(key_params);
    std::vector<uint8_t> out;
    out.reserve(
        4u + param_wire.size() + encodedAttestationBlockSize(attestation_key) + 16u +
        ec.x.size() + ec.y.size() + ec.d.size());
    appendLenPrefixed(out, param_wire);
    appendAttestationBlock(out, attestation_key);
    appendU32Le(out, ec.key_bits);
    appendLenPrefixed(out, ec.x);
    appendLenPrefixed(out, ec.y);
    appendLenPrefixed(out, ec.d);
    return out;
}

bool decodeImportKeyResp(
    const uint8_t* data,
    size_t len,
    bool expect_cert_chain,
    KmKeyCreationResult* out) {
    if (data == nullptr || out == nullptr) {
        return false;
    }
    Reader r(data, len);
    if (!r.readLenPrefixed(&out->key_blob)) {
        return false;
    }
    std::vector<uint8_t> chars_blob;
    if (!r.readLenPrefixed(&chars_blob)) {
        return false;
    }
    if (!decodeCharacteristics(chars_blob.data(), chars_blob.size(), &out->characteristics)) {
        return false;
    }
    out->cert_chain.clear();
    if (expect_cert_chain) {
        if (!decodeCertChain(r, &out->cert_chain)) {
            return false;
        }
    }
    return true;
}

std::vector<uint8_t> encodeUpgradeKeyReq(
    const std::vector<KmParam>& upgrade_params,
    const std::vector<uint8_t>& key_blob) {
    std::vector<uint8_t> out;
    appendLenPrefixed(out, encodeParamSet(upgrade_params));
    appendLenPrefixed(out, key_blob);
    return out;
}

bool decodeHmacSharingParamsResp(const uint8_t* data, size_t len, KmHmacSharingParams* out) {
    if (data == nullptr || out == nullptr) {
        return false;
    }
    Reader r(data, len);
    if (!r.readLenPrefixed(&out->seed)) {
        return false;
    }
    if (!r.readLenPrefixed(&out->nonce)) {
        return false;
    }
    return out->nonce.size() == kHmacNonceBytes;
}

std::vector<uint8_t> encodeComputeSharedHmacReq(const std::vector<KmHmacSharingParams>& params) {
    std::vector<std::vector<uint8_t>> entries;
    entries.reserve(params.size());
    for (const auto& p : params) {
        const size_t seed_n = std::min<size_t>(p.seed.size(), kMaxWireBlobSize);
        const size_t nonce_n = std::min<size_t>(p.nonce.size(), kMaxWireBlobSize);
        std::vector<uint8_t> item;
        item.reserve(seed_n + nonce_n);
        appendBytes(item, p.seed.data(), seed_n);
        appendBytes(item, p.nonce.data(), nonce_n);
        entries.push_back(std::move(item));
    }
    std::sort(entries.begin(), entries.end());
    std::vector<uint8_t> out;
    for (const auto& item : entries) {
        appendLenPrefixed(out, item);
    }
    return out;
}

std::vector<uint8_t> encodeVerifyAuthorizationReq(
    uint64_t challenge,
    const std::vector<KmParam>& params,
    const std::vector<uint8_t>& auth_token) {
    std::vector<uint8_t> out;
    appendU64Le(out, challenge);
    appendLenPrefixed(out, encodeParamSet(params));
    std::vector<uint8_t> tok(kHwAuthTokenBytes, 0u);
    if (auth_token.size() == kHwAuthTokenBytes) {
        memcpy(tok.data(), auth_token.data(), kHwAuthTokenBytes);
    }
    appendLenPrefixed(out, tok);
    return out;
}

bool decodeVerifyAuthorizationResp(const uint8_t* data, size_t len, KmVerificationToken* out) {
    if (data == nullptr || out == nullptr || len < 52u) {
        return false;
    }
    Reader r(data, len);
    return r.readU64Le(&out->challenge) && r.readU64Le(&out->timestamp) &&
           r.readU32Le(&out->security_level) && r.readRaw(kVerificationTokenMacBytes, out->mac);
}

std::vector<uint8_t> encodeImportWrappedKeyReq(
    const std::vector<uint8_t>& wrapped_key,
    const std::vector<uint8_t>& wrapping_key,
    const std::vector<uint8_t>& masking_key,
    const std::vector<KmParam>& unwrapping_params,
    uint64_t password_sid,
    uint64_t biometric_sid) {
    const std::vector<uint8_t> param_wire = encodeParamSet(unwrapping_params);
    std::vector<uint8_t> out;
    out.reserve(
        32u + param_wire.size() + wrapped_key.size() + wrapping_key.size() + masking_key.size());
    appendLenPrefixed(out, param_wire);
    appendLenPrefixed(out, wrapped_key);
    appendLenPrefixed(out, wrapping_key);
    appendLenPrefixed(out, masking_key);
    appendU64Le(out, password_sid);
    appendU64Le(out, biometric_sid);
    return out;
}

bool decodeImportWrappedKeyResp(const uint8_t* data, size_t len, KmKeyCreationResult* out) {
    return decodeImportKeyResp(data, len, false, out);
}

std::vector<uint8_t> encodeDeviceLockedReq(bool password_only, const KmVerificationToken& token) {
    std::vector<uint8_t> out;
    out.reserve(57u);
    appendU8(out, password_only ? 1u : 0u);
    appendU32Le(out, 52u);
    appendU64Le(out, token.challenge);
    appendU64Le(out, token.timestamp);
    appendU32Le(out, token.security_level);
    appendBytes(out, token.mac, kVerificationTokenMacBytes);
    return out;
}

bool decodeRkpKeyPairResp(const uint8_t* data, size_t len, KmRkpKeyPairResult* out) {
    if (data == nullptr || out == nullptr) {
        return false;
    }
    Reader r(data, len);
    return r.readLenPrefixed(&out->maced_public_key) && r.readLenPrefixed(&out->private_key_handle);
}

std::vector<uint8_t> encodeRkpCsrReq(
    const std::vector<std::vector<uint8_t>>& keys_to_sign,
    const std::vector<uint8_t>& eek_chain,
    const std::vector<uint8_t>& challenge) {
    std::vector<uint8_t> out;
    const size_t count = std::min<size_t>(keys_to_sign.size(), kMaxRkpKeysCount);
    appendU32Le(out, static_cast<uint32_t>(count));
    for (size_t i = 0; i < count; ++i) {
        appendLenPrefixed(out, keys_to_sign[i]);
    }
    appendLenPrefixed(out, eek_chain);
    appendLenPrefixed(out, challenge);
    return out;
}

bool decodeRkpCsrResp(const uint8_t* data, size_t len, KmRkpCsrResult* out) {
    if (data == nullptr || out == nullptr) {
        return false;
    }
    Reader r(data, len);
    return r.readLenPrefixed(&out->device_info) && r.readLenPrefixed(&out->protected_data) &&
           r.readLenPrefixed(&out->keys_to_sign_mac);
}

}
