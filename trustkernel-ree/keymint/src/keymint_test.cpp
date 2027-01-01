/*
 * SPDX-FileCopyrightText: 2026 The LineageOS Project
 * SPDX-License-Identifier: Apache-2.0
 */
#include <openssl/bn.h>
#include <openssl/ec.h>
#include <openssl/evp.h>
#include <openssl/obj_mac.h>
#include <openssl/rsa.h>
#include <openssl/x509.h>

#include <cassert>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <memory>
#include <utility>
#include <vector>

#include "KeyMintOperationState.h"
#include "KeyMintPkcs8.h"
#include "KeyMintTaClient.h"
#include "KeyMintTypes.h"
#include "KeyMintWire.h"
#include "tee_client_api.h"

namespace {

struct FakeTeecState {
    int init_calls = 0;
    int open_calls = 0;
    int invoke_calls = 0;
    int close_calls = 0;
    int fin_calls = 0;
    TEEC_UUID last_uuid{};
    uint32_t last_cmd = 0;
    uint32_t last_param_types = 0;
    uint32_t last_val_a = 0;
    uint32_t last_val_b = 0;
    std::vector<uint8_t> last_in;
    std::vector<uint8_t> reply_out;
    uint32_t reply_a = 0;
    uint32_t reply_b = 0;
    TEEC_Result reply_rc = TEEC_SUCCESS;
    uint32_t reply_origin = TEEC_ORIGIN_TRUSTED_APP;
};

FakeTeecState g_teec;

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

void appendLenPrefixed(std::vector<uint8_t>& out, const std::vector<uint8_t>& b) {
    appendU32Le(out, static_cast<uint32_t>(b.size()));
    out.insert(out.end(), b.begin(), b.end());
}

uint32_t readU32Le(const uint8_t* p) {
    return static_cast<uint32_t>(p[0]) | (static_cast<uint32_t>(p[1]) << 8) |
           (static_cast<uint32_t>(p[2]) << 16) | (static_cast<uint32_t>(p[3]) << 24);
}

std::vector<uint8_t> makePkcs8Der(EVP_PKEY* pkey) {
    assert(pkey != nullptr);
    PKCS8_PRIV_KEY_INFO* p8 = EVP_PKEY2PKCS8(pkey);
    assert(p8 != nullptr);
    int len = i2d_PKCS8_PRIV_KEY_INFO(p8, nullptr);
    assert(len > 0);
    std::vector<uint8_t> der(static_cast<size_t>(len));
    unsigned char* dst = der.data();
    int written = i2d_PKCS8_PRIV_KEY_INFO(p8, &dst);
    PKCS8_PRIV_KEY_INFO_free(p8);
    assert(written == len);
    return der;
}

std::vector<uint8_t> generateRsaPkcs8Der() {
    BIGNUM* e = BN_new();
    assert(e != nullptr);
    assert(BN_set_word(e, RSA_F4) == 1);
    RSA* rsa = RSA_new();
    assert(rsa != nullptr);
    assert(RSA_generate_key_ex(rsa, 2048, e, nullptr) == 1);
    BN_free(e);
    EVP_PKEY* pkey = EVP_PKEY_new();
    assert(pkey != nullptr);
    assert(EVP_PKEY_assign_RSA(pkey, rsa) == 1);
    std::vector<uint8_t> der = makePkcs8Der(pkey);
    EVP_PKEY_free(pkey);
    return der;
}

std::vector<uint8_t> generateEcPkcs8Der(int nid) {
    EC_KEY* ec = EC_KEY_new_by_curve_name(nid);
    assert(ec != nullptr);
    assert(EC_KEY_generate_key(ec) == 1);
    EVP_PKEY* pkey = EVP_PKEY_new();
    assert(pkey != nullptr);
    assert(EVP_PKEY_assign_EC_KEY(pkey, ec) == 1);
    std::vector<uint8_t> der = makePkcs8Der(pkey);
    EVP_PKEY_free(pkey);
    return der;
}

}

extern "C" {

TEEC_Result TEEC_InitializeContext(const char* name, TEEC_Context* context) {
    (void)name;
    ++g_teec.init_calls;
    if (context != nullptr) {
        context->fd = 11;
    }
    return TEEC_SUCCESS;
}

void TEEC_FinalizeContext(TEEC_Context* context) {
    ++g_teec.fin_calls;
    if (context != nullptr) {
        context->fd = -1;
    }
}

TEEC_Result TEEC_OpenSession(
    TEEC_Context* context,
    TEEC_Session* session,
    const TEEC_UUID* destination,
    uint32_t connectionMethod,
    const void* connectionData,
    TEEC_Operation* operation,
    uint32_t* returnOrigin) {
    (void)context;
    (void)connectionMethod;
    (void)connectionData;
    (void)operation;
    ++g_teec.open_calls;
    if (destination != nullptr) {
        g_teec.last_uuid = *destination;
    }
    if (session != nullptr) {
        session->fd = 22;
    }
    if (returnOrigin != nullptr) {
        *returnOrigin = TEEC_ORIGIN_TRUSTED_APP;
    }
    return TEEC_SUCCESS;
}

void TEEC_CloseSession(TEEC_Session* session) {
    ++g_teec.close_calls;
    if (session != nullptr) {
        session->fd = -1;
    }
}

TEEC_Result TEEC_InvokeCommand(
    TEEC_Session* session,
    uint32_t commandID,
    TEEC_Operation* operation,
    uint32_t* returnOrigin) {
    (void)session;
    ++g_teec.invoke_calls;
    g_teec.last_cmd = commandID;
    g_teec.last_in.clear();
    if (operation != nullptr) {
        g_teec.last_param_types = operation->paramTypes;
        g_teec.last_val_a = operation->params[0].value.a;
        g_teec.last_val_b = operation->params[0].value.b;
        const uint32_t p1 = (operation->paramTypes >> 4) & 0xFu;
        const uint32_t p2 = (operation->paramTypes >> 8) & 0xFu;
        if (p1 == TEEC_MEMREF_TEMP_INPUT && operation->params[1].tmpref.buffer != nullptr) {
            const auto* ptr = static_cast<const uint8_t*>(operation->params[1].tmpref.buffer);
            g_teec.last_in.assign(ptr, ptr + operation->params[1].tmpref.size);
        }
        operation->params[0].value.a = g_teec.reply_a;
        operation->params[0].value.b = g_teec.reply_b;
        if (p2 == TEEC_MEMREF_TEMP_OUTPUT && operation->params[2].tmpref.buffer != nullptr) {
            const size_t n = std::min(operation->params[2].tmpref.size, g_teec.reply_out.size());
            if (n > 0) {
                memcpy(operation->params[2].tmpref.buffer, g_teec.reply_out.data(), n);
            }
            operation->params[2].tmpref.size = n;
        }
    }
    if (returnOrigin != nullptr) {
        *returnOrigin = g_teec.reply_origin;
    }
    return g_teec.reply_rc;
}

}

namespace {

using namespace mindone::keymint;

struct RecordedCall {
    uint32_t cmd = 0;
    uint32_t val_a = 0;
    uint32_t val_b = 0;
    std::vector<uint8_t> in;
    size_t out_cap = 0;
};

class MockTransport final : public KeyMintTransport {
  public:
    bool open() override {
        ++open_count;
        opened = true;
        return true;
    }

    void close() override {
        ++close_count;
        opened = false;
    }

    bool isOpen() const override {
        return opened;
    }

    TaInvokeOutcome invoke(
        uint32_t cmd,
        uint32_t val_a,
        uint32_t val_b,
        const uint8_t* in_buf,
        size_t in_len,
        uint8_t* out_buf,
        size_t out_cap) override {
        RecordedCall rec;
        rec.cmd = cmd;
        rec.val_a = val_a;
        rec.val_b = val_b;
        if (in_buf != nullptr && in_len > 0) {
            rec.in.assign(in_buf, in_buf + in_len);
        }
        rec.out_cap = out_cap;
        calls.push_back(std::move(rec));

        if (fail_next_non_ta) {
            fail_next_non_ta = false;
            TaInvokeOutcome o{};
            o.transport_ok = false;
            o.teec_result = TEEC_ERROR_COMMUNICATION;
            o.origin = TEEC_ORIGIN_COMMS;
            return o;
        }
        if (fail_next_ta_origin) {
            fail_next_ta_origin = false;
            TaInvokeOutcome o{};
            o.transport_ok = false;
            o.teec_result = TEEC_ERROR_GENERIC;
            o.origin = TEEC_ORIGIN_TRUSTED_APP;
            return o;
        }
        if (fail_next_target_dead_ta_origin) {
            fail_next_target_dead_ta_origin = false;
            TaInvokeOutcome o{};
            o.transport_ok = false;
            o.teec_result = TEEC_ERROR_TARGET_DEAD;
            o.origin = TEEC_ORIGIN_TRUSTED_APP;
            return o;
        }
        if (return_oversized_out_len) {
            return_oversized_out_len = false;
            TaInvokeOutcome o{};
            o.transport_ok = true;
            o.origin = TEEC_ORIGIN_TRUSTED_APP;
            o.out_len = out_cap + 64u;
            return o;
        }

        TaInvokeOutcome o{};
        o.transport_ok = true;
        o.teec_result = TEEC_SUCCESS;
        o.origin = TEEC_ORIGIN_TRUSTED_APP;
        o.ret_a = next_ret_a;
        o.ret_b = next_ret_b;
        if (handler) {
            return handler(cmd, val_a, val_b, in_buf, in_len, out_buf, out_cap);
        }
        if (out_buf != nullptr && !next_out.empty()) {
            assert(next_out.size() <= out_cap);
            memcpy(out_buf, next_out.data(), next_out.size());
            o.out_len = next_out.size();
        }
        return o;
    }

    bool opened = false;
    int open_count = 0;
    int close_count = 0;
    bool fail_next_non_ta = false;
    bool fail_next_ta_origin = false;
    bool fail_next_target_dead_ta_origin = false;
    bool return_oversized_out_len = false;
    uint32_t next_ret_a = 0;
    uint32_t next_ret_b = 0;
    std::vector<uint8_t> next_out;
    std::vector<RecordedCall> calls;
    std::function<TaInvokeOutcome(
        uint32_t,
        uint32_t,
        uint32_t,
        const uint8_t*,
        size_t,
        uint8_t*,
        size_t)>
        handler;
};

void testTeecTransport() {
    g_teec = FakeTeecState{};
    TeecKeyMintTransport tr;
    assert(!tr.isOpen());
    assert(tr.open());
    assert(tr.isOpen());
    assert(g_teec.init_calls == 1);
    assert(g_teec.open_calls == 1);
    assert(g_teec.last_uuid.timeLow == 0x9EF77781u);
    assert(g_teec.last_uuid.timeMid == 0x7BD5u);
    assert(g_teec.last_uuid.timeHiAndVersion == 0x4E39u);
    const uint8_t expected_node[8] = {0x96u, 0x5Fu, 0x20u, 0xF6u, 0xF2u, 0x11u, 0xF4u, 0x00u};
    assert(memcmp(g_teec.last_uuid.clockSeqAndNode, expected_node, 8) == 0);

    const uint8_t req[4] = {1, 2, 3, 4};
    uint8_t resp[16] = {};
    g_teec.reply_a = 0;
    g_teec.reply_b = 0x42u;
    g_teec.reply_out = {0xAAu, 0xBBu, 0xCCu};
    TaInvokeOutcome o = tr.invoke(kCmdBegin, 7u, 0u, req, sizeof(req), resp, sizeof(resp));
    assert(o.transport_ok);
    assert(g_teec.last_param_types == 0x653u);
    assert(o.ret_b == 0x42u);
    assert(o.out_len == 3u);
    assert(resp[0] == 0xAAu && resp[2] == 0xCCu);

    o = tr.invoke(kCmdEarlyBootEnded, 0u, 0u, nullptr, 0u, nullptr, 0u);
    assert(o.transport_ok);
    assert(g_teec.last_param_types == 0x003u);

    tr.close();
    assert(!tr.isOpen());
    assert(g_teec.close_calls == 1);
    assert(g_teec.fin_calls == 1);
}

void testWireParamSetAndAuthToken() {
    std::vector<KmParam> in = {
        KmParam::makeEnum(kTagAlgorithm, kAlgEc),
        KmParam::makeUint(kTagOsVersion, 170000u),
        KmParam::makeUlong(kTagTypeUlong | 1u, 0x1122334455667788ull),
        KmParam::makeUlong(kTagTypeDate | 2u, 1730000000000ull),
        KmParam::makeBool(kTagTypeBool | 3u, true),
        KmParam::makeBytes(kTagApplicationId, {0xDEu, 0xADu, 0xBEu, 0xEFu}),
        KmParam::makeBytes(kTagTypeBignum | 4u, {0x01u, 0x00u, 0x01u}),
    };
    const std::vector<uint8_t> wire = encodeParamSet(in);
    assert(wire.size() == 4u + 7u * 24u + 4u + 3u);

    std::vector<KmParam> out;
    size_t consumed = 0;
    assert(decodeParamSet(wire.data(), wire.size(), &consumed, &out));
    assert(consumed == wire.size());
    assert(out.size() == in.size());
    assert(out[0].tag == kTagAlgorithm && out[0].integer_value == kAlgEc);
    assert(out[2].integer_value == 0x1122334455667788ull);
    assert(out[4].integer_value == 1u);
    assert(out[5].blob_value == std::vector<uint8_t>({0xDEu, 0xADu, 0xBEu, 0xEFu}));
    assert(out[6].blob_value == std::vector<uint8_t>({0x01u, 0x00u, 0x01u}));

    std::vector<uint8_t> bad_count(4, 0xFFu);
    assert(!decodeParamSet(bad_count.data(), bad_count.size(), nullptr, &out));

    std::vector<uint8_t> inflated_count;
    appendU32Le(inflated_count, 4096u);
    appendU32Le(inflated_count, 0u);
    assert(!decodeParamSet(inflated_count.data(), inflated_count.size(), nullptr, &out));

    std::vector<uint8_t> huge_blob;
    appendU32Le(huge_blob, 1u);
    uint8_t bad_rec[24] = {};
    const uint32_t bytes_tag = kTagApplicationId;
    const uint64_t huge_len = UINT64_MAX;
    memcpy(bad_rec + 0, &bytes_tag, 4);
    memcpy(bad_rec + 16, &huge_len, 8);
    huge_blob.insert(huge_blob.end(), bad_rec, bad_rec + sizeof(bad_rec));
    assert(!decodeParamSet(huge_blob.data(), huge_blob.size(), nullptr, &out));

    std::vector<uint8_t> truncated_certs;
    appendLenPrefixed(truncated_certs, {0x01u});
    appendU32Le(truncated_certs, 32u);
    std::vector<uint8_t> kb;
    std::vector<std::vector<uint8_t>> cc;
    assert(!decodeGenerateKeyResp(truncated_certs.data(), truncated_certs.size(), &kb, &cc));

    std::vector<uint8_t> truncated(wire.begin(), wire.end() - 2);
    assert(!decodeParamSet(truncated.data(), truncated.size(), nullptr, &out));

    KmHwAuthToken tok{};
    tok.challenge = 0x0102030405060708ll;
    tok.user_id = 0x1112131415161718ll;
    tok.authenticator_id = 0x2122232425262728ll;
    tok.authenticator_type = 0x00000002u;
    tok.timestamp_ms = 0x3132333435363738ll;
    tok.mac.assign(31u, 0x5Au);
    assert(encodeHwAuthToken(tok).empty());
    tok.mac.assign(33u, 0x5Au);
    assert(encodeHwAuthToken(tok).empty());
    tok.mac.assign(32u, 0x5Au);
    const std::vector<uint8_t> encoded = encodeHwAuthToken(tok);
    assert(encoded.size() == 69u);
    assert(encoded[0] == 0u);
    assert(encoded[1] == 0x08u && encoded[8] == 0x01u);
    assert(encoded[25] == 0x00u && encoded[26] == 0x00u && encoded[27] == 0x00u &&
           encoded[28] == 0x02u);
    assert(encoded[29] == 0x31u && encoded[36] == 0x38u);
    assert(encoded[37] == 0x5Au && encoded[68] == 0x5Au);
}

void testPkcs8Parsing() {
    const std::vector<uint8_t> rsa_der = generateRsaPkcs8Der();
    RsaKeyComponents rsa{};
    assert(parsePkcs8RsaKey(rsa_der, &rsa) == kKmErrorOk);
    assert(rsa.n.size() == 256u);
    assert(rsa.e == std::vector<uint8_t>({0x01u, 0x00u, 0x01u}));
    assert(!rsa.d.empty() && !rsa.p.empty() && !rsa.q.empty());
    assert(!rsa.dmp1.empty() && !rsa.dmq1.empty() && !rsa.iqmp.empty());

    std::vector<uint8_t> rsa_trailing = rsa_der;
    rsa_trailing.push_back(0x00u);
    RsaKeyComponents rsa_bad_trail{};
    assert(parsePkcs8RsaKey(rsa_trailing, &rsa_bad_trail) == kKmErrorInvalidArgument);

    const int nids[3] = {NID_X9_62_prime256v1, NID_secp384r1, NID_secp521r1};
    const uint32_t expected_bits[3] = {256u, 384u, 521u};
    for (int i = 0; i < 3; ++i) {
        const std::vector<uint8_t> ec_der = generateEcPkcs8Der(nids[i]);
        EcKeyComponents ec{};
        assert(parsePkcs8EcKey(ec_der, &ec) == kKmErrorOk);
        assert(ec.key_bits == expected_bits[i]);
        assert(!ec.x.empty() && !ec.y.empty() && !ec.d.empty());

        std::vector<uint8_t> ec_trailing = ec_der;
        ec_trailing.push_back(0xFFu);
        EcKeyComponents ec_bad_trail{};
        assert(parsePkcs8EcKey(ec_trailing, &ec_bad_trail) == kKmErrorInvalidArgument);
    }

    std::vector<uint8_t> scratch = {0xAAu, 0xBBu, 0xCCu};
    {
        ScopedVectorCleanse guard(scratch);
    }
    assert(scratch.empty());

    const std::vector<uint8_t> junk = {0x30u, 0x01u, 0xFFu};
    RsaKeyComponents bad_rsa{};
    EcKeyComponents bad_ec{};
    assert(parsePkcs8RsaKey(junk, &bad_rsa) != kKmErrorOk);
    assert(parsePkcs8EcKey(junk, &bad_ec) != kKmErrorOk);
}

void testAll21TaCommandsAndReplay() {
    auto mock_owner = std::make_unique<MockTransport>();
    MockTransport* mock = mock_owner.get();

    Pkcs8Parser parser;
    parser.parse_rsa = parsePkcs8RsaKey;
    parser.parse_ec = parsePkcs8EcKey;
    KeyMintTaClient client(std::move(mock_owner), std::move(parser));
    assert(mock->open_count == 1);

    assert(client.configure({KmParam::makeUint(kTagOsVersion, 170000u)}) == kKmErrorOk);
    assert(mock->calls.back().cmd == kCmdConfigure);

    assert(client.addRngEntropy(std::vector<uint8_t>(2048u, 0x42u)) == kKmErrorOk);
    assert(client.addRngEntropy(std::vector<uint8_t>(2049u, 0x42u)) == kKmErrorInvalidInputLength);

    mock->handler = [](uint32_t cmd,
                       uint32_t val_a,
                       uint32_t val_b,
                       const uint8_t* in_buf,
                       size_t in_len,
                       uint8_t* out_buf,
                       size_t out_cap) -> TaInvokeOutcome {
        (void)val_a;
        (void)val_b;
        (void)in_buf;
        (void)in_len;
        TaInvokeOutcome o{};
        o.transport_ok = true;
        o.origin = TEEC_ORIGIN_TRUSTED_APP;
        if (cmd == kCmdGenerateKey) {
            std::vector<uint8_t> resp;
            appendLenPrefixed(resp, {0xB1u, 0xB2u, 0xB3u});
            appendU32Le(resp, 1u);
            appendLenPrefixed(resp, {0xC1u, 0xC2u});
            assert(resp.size() <= out_cap);
            memcpy(out_buf, resp.data(), resp.size());
            o.out_len = resp.size();
        } else if (cmd == kCmdGetKeyCharacteristics) {
            std::vector<uint8_t> hw = encodeParamSet({KmParam::makeEnum(kTagAlgorithm, kAlgEc)});
            std::vector<uint8_t> sw = encodeParamSet({KmParam::makeUint(kTagOsVersion, 170000u)});
            std::vector<uint8_t> resp = hw;
            resp.insert(resp.end(), sw.begin(), sw.end());
            assert(resp.size() <= out_cap);
            memcpy(out_buf, resp.data(), resp.size());
            o.out_len = resp.size();
        }
        return o;
    };

    KmKeyCreationResult gen_out{};
    const std::vector<KmParam> gen_params = {
        KmParam::makeEnum(kTagAlgorithm, kAlgEc),
        KmParam::makeBytes(kTagApplicationId, {'a', 'p', 'p'}),
        KmParam::makeBytes(kTagApplicationData, {'d', 'a', 't'}),
    };
    assert(client.generateKey(gen_params, std::nullopt, &gen_out) == kKmErrorOk);
    assert(gen_out.key_blob == std::vector<uint8_t>({0xB1u, 0xB2u, 0xB3u}));
    assert(gen_out.cert_chain.size() == 1u);
    assert(gen_out.characteristics.hw_enforced.size() == 1u);
    assert(gen_out.characteristics.sw_enforced.size() == 1u);
    assert(mock->calls[mock->calls.size() - 2].cmd == kCmdGenerateKey);
    assert(mock->calls.back().cmd == kCmdGetKeyCharacteristics);
    mock->handler = nullptr;

    std::vector<uint8_t> chars_wire = encodeParamSet({KmParam::makeEnum(kTagAlgorithm, kAlgAes)});
    {
        std::vector<uint8_t> sw = encodeParamSet({});
        chars_wire.insert(chars_wire.end(), sw.begin(), sw.end());
    }
    mock->next_out.clear();
    appendLenPrefixed(mock->next_out, {0x10u, 0x20u});
    appendLenPrefixed(mock->next_out, chars_wire);
    const std::vector<uint8_t> raw_aes(32u, 0x77u);
    KmKeyCreationResult raw_res{};
    const std::vector<KmParam> aes_params = {KmParam::makeEnum(kTagAlgorithm, kAlgAes)};
    assert(client.importKey(aes_params, kKeyFormatRaw, raw_aes, std::nullopt, &raw_res) ==
           kKmErrorOk);
    assert(mock->calls.back().cmd == kCmdImportKey);
    const std::vector<uint8_t>& raw_wire = mock->calls.back().in;
    const uint32_t params_len = readU32Le(raw_wire.data());
    assert(readU32Le(raw_wire.data() + 4u + params_len) == 0u);
    assert(raw_wire.size() == 4u + params_len + 4u + 32u);
    assert(std::equal(raw_aes.begin(), raw_aes.end(), raw_wire.begin() + 4u + params_len + 4u));
    assert(raw_res.cert_chain.empty());

    mock->next_out.clear();
    appendLenPrefixed(mock->next_out, {0x30u, 0x40u});
    appendLenPrefixed(mock->next_out, chars_wire);
    appendU32Le(mock->next_out, 1u);
    appendLenPrefixed(mock->next_out, {0x55u, 0x66u});
    KmAttestationKey att{};
    att.key_blob = {0x99u};
    att.attest_key_params = {KmParam::makeUint(kTagOsVersion, 1u)};
    att.issuer_subject_name = {0x30u, 0x00u};
    KmKeyCreationResult rsa_res{};
    assert(client.importKey(
               {KmParam::makeEnum(kTagAlgorithm, kAlgRsa)},
               kKeyFormatPkcs8,
               generateRsaPkcs8Der(),
               att,
               &rsa_res) == kKmErrorOk);
    assert(rsa_res.cert_chain.size() == 1u);

    KmKeyCreationResult ec_res{};
    assert(client.importKey(
               {KmParam::makeEnum(kTagAlgorithm, kAlgEc)},
               kKeyFormatPkcs8,
               generateEcPkcs8Der(NID_X9_62_prime256v1),
               std::nullopt,
               &ec_res) == kKmErrorOk);
    assert(ec_res.cert_chain.size() == 1u);

    mock->next_out.clear();
    appendLenPrefixed(mock->next_out, {0x70u, 0x80u});
    appendLenPrefixed(mock->next_out, chars_wire);
    KmKeyCreationResult wrap_res{};
    assert(client.importWrappedKey(
               {1, 2}, {3, 4}, {5, 6}, {KmParam::makeEnum(kTagAlgorithm, kAlgAes)}, 10u, 20u,
               &wrap_res) == kKmErrorOk);
    assert(mock->calls.back().cmd == kCmdImportWrappedKey);
    assert(wrap_res.key_blob == std::vector<uint8_t>({0x70u, 0x80u}));

    mock->next_out = {0x91u, 0x92u, 0x93u};
    std::vector<uint8_t> upgraded;
    assert(client.upgradeKey({0x01u}, {KmParam::makeUint(kTagOsVersion, 170000u)}, &upgraded) ==
           kKmErrorOk);
    assert(mock->calls.back().cmd == kCmdUpgradeKey);
    assert(upgraded == std::vector<uint8_t>({0x91u, 0x92u, 0x93u}));

    mock->next_out.clear();
    assert(client.deleteKey({0x01u}) == kKmErrorOk);
    assert(mock->calls.back().cmd == kCmdDeleteKey);
    assert(client.deleteAllKeys() == kKmErrorOk);
    assert(mock->calls.back().cmd == kCmdDeleteAllKeys);

    mock->next_ret_a = 0;
    mock->next_ret_b = 0x12345678u;
    mock->next_out = encodeParamSet({KmParam::makeBytes(kTagAssociatedData, {0x0Au, 0x0Bu})});
    KmBeginResult begin_res{};
    assert(client.begin(2u, {0x01u}, {}, std::nullopt, &begin_res) == kKmErrorOk);
    assert(mock->calls.back().cmd == kCmdBegin);
    assert(mock->calls.back().val_a == 2u);
    assert(begin_res.operation_handle == 0x12345678u);
    assert(begin_res.out_params.size() == 1u);

    mock->next_ret_b = 4u;
    mock->next_out = {'A', 'B'};
    KmUpdateResult upd_res{};
    assert(client.update(begin_res.operation_handle, {}, {'1', '2', '3', '4'}, std::nullopt,
                         &upd_res) == kKmErrorOk);
    assert(mock->calls.back().cmd == kCmdUpdate);
    assert(upd_res.input_consumed == 4u);
    assert(upd_res.output == std::vector<uint8_t>({'A', 'B'}));

    mock->handler = [](uint32_t cmd,
                       uint32_t,
                       uint32_t,
                       const uint8_t*,
                       size_t,
                       uint8_t* out_buf,
                       size_t out_cap) -> TaInvokeOutcome {
        TaInvokeOutcome o{};
        o.transport_ok = true;
        o.origin = TEEC_ORIGIN_TRUSTED_APP;
        if (cmd == kCmdUpdate) {
            o.ret_b = 3u;
            out_buf[0] = 'X';
            o.out_len = 1u;
        } else if (cmd == kCmdFinish) {
            std::vector<uint8_t> resp;
            appendLenPrefixed(resp, {'Y', 'Z'});
            assert(resp.size() <= out_cap);
            memcpy(out_buf, resp.data(), resp.size());
            o.out_len = resp.size();
        }
        return o;
    };
    KmFinishResult fin_res{};
    const std::vector<KmParam> fin_params = {
        KmParam::makeBytes(0x900003EDu, {0xAAu, 0xBBu}),
    };
    assert(client.finish(begin_res.operation_handle, fin_params, {'a', 'b', 'c'}, {}, std::nullopt,
                         &fin_res) == kKmErrorOk);
    const auto& upd_call = mock->calls[mock->calls.size() - 2];
    const auto& fin_call = mock->calls.back();
    assert(upd_call.cmd == kCmdUpdate);
    assert(fin_call.cmd == kCmdFinish);
    assert(fin_res.output == std::vector<uint8_t>({'X', 'Y', 'Z'}));
    const uint32_t upd_in_len = readU32Le(upd_call.in.data());
    const uint32_t upd_params_blob_len = readU32Le(upd_call.in.data() + 4u + upd_in_len);
    assert(upd_params_blob_len == 4u);
    assert(readU32Le(upd_call.in.data() + 4u + upd_in_len + 4u) == 0u);
    const uint32_t fin_sig_len = readU32Le(fin_call.in.data());
    const uint32_t fin_params_blob_len = readU32Le(fin_call.in.data() + 4u + fin_sig_len);
    assert(fin_params_blob_len > 4u);

    mock->handler = [](uint32_t cmd,
                       uint32_t,
                       uint32_t,
                       const uint8_t*,
                       size_t,
                       uint8_t* out_buf,
                       size_t) -> TaInvokeOutcome {
        TaInvokeOutcome o{};
        o.transport_ok = true;
        o.origin = TEEC_ORIGIN_TRUSTED_APP;
        if (cmd == kCmdUpdate) {
            o.ret_b = 1u;
            out_buf[0] = 'P';
            o.out_len = 1u;
        }
        return o;
    };
    const size_t before_partial = mock->calls.size();
    KmFinishResult fin_partial{};
    assert(client.finish(begin_res.operation_handle, {}, {'a', 'b', 'c'}, {}, std::nullopt,
                         &fin_partial) == kKmErrorInvalidInputLength);
    assert(mock->calls.size() == before_partial + 2u);
    assert(mock->calls[before_partial + 0].cmd == kCmdUpdate);
    assert(mock->calls[before_partial + 1].cmd == kCmdAbort);
    assert(mock->calls[before_partial + 1].val_a == static_cast<uint32_t>(begin_res.operation_handle));

    mock->handler = [](uint32_t cmd,
                       uint32_t,
                       uint32_t,
                       const uint8_t*,
                       size_t,
                       uint8_t* out_buf,
                       size_t out_cap) -> TaInvokeOutcome {
        TaInvokeOutcome o{};
        o.transport_ok = true;
        o.origin = TEEC_ORIGIN_TRUSTED_APP;
        if (cmd == kCmdFinish) {
            std::vector<uint8_t> resp;
            appendLenPrefixed(resp, {'Y', 'Z'});
            assert(resp.size() <= out_cap);
            memcpy(out_buf, resp.data(), resp.size());
            o.out_len = resp.size();
        }
        return o;
    };
    const size_t before_empty_finish = mock->calls.size();
    KmFinishResult fin_empty{};
    assert(client.finish(begin_res.operation_handle, {}, {}, {0xEEu}, std::nullopt, &fin_empty) ==
           kKmErrorOk);
    assert(mock->calls.size() == before_empty_finish + 1u);
    assert(mock->calls.back().cmd == kCmdFinish);
    assert(fin_empty.output == std::vector<uint8_t>({'Y', 'Z'}));
    mock->handler = nullptr;

    mock->next_ret_b = 0;
    mock->next_out.clear();
    assert(client.abort(begin_res.operation_handle) == kKmErrorOk);
    assert(mock->calls.back().cmd == kCmdAbort);

    mock->next_out.clear();
    appendLenPrefixed(mock->next_out, {0x01u, 0x02u});
    appendLenPrefixed(mock->next_out, std::vector<uint8_t>(32u, 0xCCu));
    KmHmacSharingParams hmac_p{};
    assert(client.getHmacSharingParameters(&hmac_p) == kKmErrorOk);
    assert(mock->calls.back().cmd == kCmdGetHmacSharingParameters);
    assert(hmac_p.nonce.size() == 32u);

    mock->next_out.assign(16u, 0xDDu);
    std::vector<uint8_t> bad_check;
    KmHmacSharingParams p_hi{{0xFFu}, std::vector<uint8_t>(32u, 0x02u)};
    KmHmacSharingParams p_lo{{0x01u}, std::vector<uint8_t>(32u, 0x01u)};
    assert(client.computeSharedHmac({p_hi, p_lo}, &bad_check) == kKmErrorUnknownError);
    assert(!client.isSharedSecretReady());

    mock->next_out.assign(32u, 0xDDu);
    std::vector<uint8_t> check;
    assert(client.computeSharedHmac({p_hi, p_lo}, &check) == kKmErrorOk);
    assert(mock->calls.back().cmd == kCmdComputeSharedHmac);
    assert(client.isSharedSecretReady());
    assert(check.size() == 32u);
    assert(mock->calls.back().in[4] == 0x01u);

    mock->next_out.clear();
    appendU64Le(mock->next_out, 0x1122334455667788ull);
    appendU64Le(mock->next_out, 999999ull);
    appendU32Le(mock->next_out, 1u);
    for (size_t i = 0; i < 32u; ++i) {
        mock->next_out.push_back(static_cast<uint8_t>(i));
    }
    KmVerificationToken vtok{};
    assert(client.verifyAuthorization(0x1122334455667788ull, {}, std::nullopt, &vtok) ==
           kKmErrorOk);
    assert(mock->calls.back().cmd == kCmdVerifyAuthorization);
    assert(vtok.challenge == 0x1122334455667788ull);
    assert(vtok.timestamp == 999999ull);
    assert(vtok.security_level == 1u);
    assert(vtok.mac[31] == 31u);

    mock->next_out.clear();
    assert(client.deviceLocked(true, vtok) == kKmErrorOk);
    assert(mock->calls.back().cmd == kCmdDeviceLocked);
    assert(mock->calls.back().in.size() == 57u);
    assert(mock->calls.back().in[0] == 1u);
    assert(readU32Le(mock->calls.back().in.data() + 1u) == 52u);

    assert(client.earlyBootEnded() == kKmErrorOk);
    assert(mock->calls.back().cmd == kCmdEarlyBootEnded);

    mock->next_out = {0xE1u, 0xE2u, 0xE3u, 0xE4u};
    std::vector<uint8_t> eph;
    assert(client.convertStorageKeyToEphemeral({0xA1u, 0xA2u, 0xA3u, 0xA4u}, &eph) == kKmErrorOk);
    assert(mock->calls.back().cmd == kCmdConvertStorageKeyToEphemeral);
    assert(eph == std::vector<uint8_t>({0xE1u, 0xE2u, 0xE3u, 0xE4u}));

    mock->next_ret_a = 1u;
    mock->next_ret_b = 2u;
    mock->next_out.clear();
    KmRkpHardwareInfo rkp_info{};
    assert(client.rkpGetHardwareInfo(&rkp_info) == kKmErrorOk);
    assert(mock->calls.back().cmd == kCmdRkpGetHardwareInfo);
    assert(rkp_info.version_number == 1 && rkp_info.supported_eek_curve == 2);

    mock->next_ret_a = 0u;
    mock->next_ret_b = 0u;
    mock->next_out.clear();
    appendLenPrefixed(mock->next_out, {0x01u, 0x02u});
    appendLenPrefixed(mock->next_out, {0x03u, 0x04u, 0x05u});
    KmRkpKeyPairResult rkp_kp{};
    assert(client.rkpGenerateEcdsaP256KeyPair(true, &rkp_kp) == kKmErrorOk);
    assert(mock->calls.back().cmd == kCmdRkpGenerateKeyPair);
    assert(mock->calls.back().val_a == 1u);
    assert(rkp_kp.maced_public_key.size() == 2u && rkp_kp.private_key_handle.size() == 3u);

    mock->next_out.clear();
    appendLenPrefixed(mock->next_out, {0xD1u});
    appendLenPrefixed(mock->next_out, {0xD2u, 0xD3u});
    appendLenPrefixed(mock->next_out, {0xD4u, 0xD5u, 0xD6u});
    KmRkpCsrResult csr{};
    assert(client.rkpGenerateCertificateRequest(false, {{0x11u}}, {0x22u}, {0x33u}, &csr) ==
           kKmErrorOk);
    assert(mock->calls.back().cmd == kCmdRkpGenerateCertificateRequest);
    assert(csr.device_info.size() == 1u && csr.protected_data.size() == 2u &&
           csr.keys_to_sign_mac.size() == 3u);

    const int opens_before_ta_err = mock->open_count;
    mock->fail_next_ta_origin = true;
    assert(client.deleteAllKeys() == kKmErrorSecureHwCommunicationFailed);
    assert(mock->open_count == opens_before_ta_err);

    mock->handler = [](uint32_t cmd,
                       uint32_t,
                       uint32_t,
                       const uint8_t*,
                       size_t,
                       uint8_t* out_buf,
                       size_t out_cap) -> TaInvokeOutcome {
        TaInvokeOutcome o{};
        o.transport_ok = true;
        o.origin = TEEC_ORIGIN_TRUSTED_APP;
        if (cmd == kCmdComputeSharedHmac) {
            assert(out_cap >= 32u);
            memset(out_buf, 0xEE, 32u);
            o.out_len = 32u;
        }
        return o;
    };
    const size_t calls_before_dead = mock->calls.size();
    mock->fail_next_target_dead_ta_origin = true;
    assert(client.deleteAllKeys() == kKmErrorOk);
    assert(mock->open_count == opens_before_ta_err + 1);
    assert(mock->close_count == 1);
    assert(mock->calls.size() == calls_before_dead + 5u);
    assert(mock->calls[calls_before_dead + 0].cmd == kCmdDeleteAllKeys);
    assert(mock->calls[calls_before_dead + 1].cmd == kCmdConfigure);
    assert(mock->calls[calls_before_dead + 2].cmd == kCmdComputeSharedHmac);
    assert(mock->calls[calls_before_dead + 3].cmd == kCmdEarlyBootEnded);
    assert(mock->calls[calls_before_dead + 4].cmd == kCmdDeleteAllKeys);

    bool fail_hmac_replay_once = true;
    mock->handler = [&fail_hmac_replay_once](uint32_t cmd,
                                             uint32_t,
                                             uint32_t,
                                             const uint8_t*,
                                             size_t,
                                             uint8_t* out_buf,
                                             size_t out_cap) -> TaInvokeOutcome {
        TaInvokeOutcome o{};
        o.transport_ok = true;
        o.origin = TEEC_ORIGIN_TRUSTED_APP;
        if (cmd == kCmdComputeSharedHmac) {
            if (fail_hmac_replay_once) {
                fail_hmac_replay_once = false;
                o.ret_a = static_cast<uint32_t>(kKmErrorUnknownError);
                return o;
            }
            assert(out_cap >= 32u);
            memset(out_buf, 0xEF, 32u);
            o.out_len = 32u;
        }
        return o;
    };
    const size_t calls_before_partial_replay = mock->calls.size();
    mock->fail_next_non_ta = true;
    assert(client.deleteAllKeys() == kKmErrorSecureHwCommunicationFailed);
    assert(mock->calls.size() == calls_before_partial_replay + 3u);
    assert(mock->calls[calls_before_partial_replay + 0].cmd == kCmdDeleteAllKeys);
    assert(mock->calls[calls_before_partial_replay + 1].cmd == kCmdConfigure);
    assert(mock->calls[calls_before_partial_replay + 2].cmd == kCmdComputeSharedHmac);

    const size_t calls_before_resume = mock->calls.size();
    assert(client.deleteAllKeys() == kKmErrorOk);
    assert(mock->calls.size() == calls_before_resume + 3u);
    assert(mock->calls[calls_before_resume + 0].cmd == kCmdComputeSharedHmac);
    assert(mock->calls[calls_before_resume + 1].cmd == kCmdEarlyBootEnded);
    assert(mock->calls[calls_before_resume + 2].cmd == kCmdDeleteAllKeys);
    mock->handler = nullptr;

    mock->return_oversized_out_len = true;
    std::vector<uint8_t> bad_eph;
    assert(client.convertStorageKeyToEphemeral({1, 2, 3, 4}, &bad_eph) ==
           kKmErrorSecureHwCommunicationFailed);
}

void testRejectedConfigureIsNotLatched() {
    auto mock_owner = std::make_unique<MockTransport>();
    MockTransport* mock = mock_owner.get();
    Pkcs8Parser parser;
    KeyMintTaClient client(std::move(mock_owner), std::move(parser));

    mock->next_ret_a = static_cast<uint32_t>(kKmErrorUnknownError);
    assert(client.configure({KmParam::makeUint(kTagOsVersion, 170000u)}) == kKmErrorUnknownError);
    assert(mock->calls.size() == 1u);
    assert(mock->calls[0].cmd == kCmdConfigure);

    mock->next_ret_a = 0u;
    assert(client.deleteAllKeys() == kKmErrorOk);
    assert(mock->calls.size() == 2u);
    assert(mock->calls[1].cmd == kCmdDeleteAllKeys);

    assert(client.deleteAllKeys() == kKmErrorOk);
    assert(mock->calls.size() == 3u);
    assert(mock->calls[2].cmd == kCmdDeleteAllKeys);
}

void testTransportRejectedConfigureIsNotLatched() {
    auto mock_owner = std::make_unique<MockTransport>();
    MockTransport* mock = mock_owner.get();
    Pkcs8Parser parser;
    KeyMintTaClient client(std::move(mock_owner), std::move(parser));

    mock->fail_next_ta_origin = true;
    assert(client.configure({KmParam::makeUint(kTagOsVersion, 170000u)}) ==
           kKmErrorSecureHwCommunicationFailed);
    assert(mock->calls.size() == 1u);
    assert(mock->calls[0].cmd == kCmdConfigure);

    mock->next_ret_a = 0u;
    assert(client.deleteAllKeys() == kKmErrorOk);
    assert(mock->calls.size() == 2u);
    assert(mock->calls[1].cmd == kCmdDeleteAllKeys);
}

void testAcceptedConfigureIsReplayedAfterSessionDeath() {
    auto mock_owner = std::make_unique<MockTransport>();
    MockTransport* mock = mock_owner.get();
    Pkcs8Parser parser;
    KeyMintTaClient client(std::move(mock_owner), std::move(parser));

    mock->next_ret_a = 0u;
    assert(client.configure({KmParam::makeUint(kTagOsVersion, 170000u)}) == kKmErrorOk);
    assert(mock->calls.size() == 1u);
    assert(mock->calls[0].cmd == kCmdConfigure);

    mock->fail_next_target_dead_ta_origin = true;
    assert(client.deleteAllKeys() == kKmErrorOk);
    assert(mock->calls.size() == 4u);
    assert(mock->calls[1].cmd == kCmdDeleteAllKeys);
    assert(mock->calls[2].cmd == kCmdConfigure);
    assert(mock->calls[3].cmd == kCmdDeleteAllKeys);
    assert(mock->calls[2].in == mock->calls[0].in);
}

void testRejectedReconfigureKeepsAcceptedConfig() {
    auto mock_owner = std::make_unique<MockTransport>();
    MockTransport* mock = mock_owner.get();
    Pkcs8Parser parser;
    KeyMintTaClient client(std::move(mock_owner), std::move(parser));

    mock->next_ret_a = 0u;
    assert(client.configure({KmParam::makeUint(kTagOsVersion, 170000u)}) == kKmErrorOk);
    const std::vector<uint8_t> accepted = mock->calls[0].in;

    mock->next_ret_a = static_cast<uint32_t>(kKmErrorUnknownError);
    assert(client.configure({KmParam::makeUint(kTagOsVersion, 180000u)}) == kKmErrorUnknownError);
    assert(mock->calls.size() == 2u);
    assert(mock->calls[1].in != accepted);

    mock->next_ret_a = 0u;
    mock->fail_next_target_dead_ta_origin = true;
    assert(client.deleteAllKeys() == kKmErrorOk);
    assert(mock->calls.size() == 5u);
    assert(mock->calls[3].cmd == kCmdConfigure);
    assert(mock->calls[3].in == accepted);
    assert(mock->calls[4].cmd == kCmdDeleteAllKeys);
}

void testOperationAbortOnError() {
    constexpr uint64_t kHandle = 0x00c0ffee0badf00dull;

    {
        KeyMintOperationState state(kHandle);
        assert(state.active() && state.handle() == kHandle);
        const auto ok = state.onUpdate(kKmErrorOk, 32u, 32u);
        assert(ok.error == kKmErrorOk && ok.abort_handle == 0u);
        assert(state.active() && state.handle() == kHandle);
    }
    {
        KeyMintOperationState state(kHandle);
        const auto ok = state.onUpdate(kKmErrorOk, 0u, 0u);
        assert(ok.error == kKmErrorOk && ok.abort_handle == 0u);
        assert(state.active());
    }
    for (int32_t err : {kKmErrorUnknownError, kKmErrorSecureHwCommunicationFailed,
                        kKmErrorMemoryAllocationFailed, kKmErrorInvalidOperationHandle}) {
        KeyMintOperationState state(kHandle);
        const auto failed = state.onUpdate(err, 0u, 16u);
        assert(failed.error == err && failed.abort_handle == kHandle);
        assert(!state.active() && state.handle() == 0u);

        const auto again = state.onUpdate(err, 0u, 16u);
        assert(again.error == err && again.abort_handle == 0u);
        assert(!state.active());
    }
    for (int32_t err : {kKmErrorUnknownError, kKmErrorSecureHwCommunicationFailed}) {
        KeyMintOperationState state(kHandle);
        const auto failed = state.onUpdateAad(err);
        assert(failed.error == err && failed.abort_handle == kHandle);
        assert(!state.active() && state.handle() == 0u);

        const auto again = state.onUpdateAad(err);
        assert(again.error == err && again.abort_handle == 0u);
    }
    {
        KeyMintOperationState state(kHandle);
        const auto ok = state.onUpdateAad(kKmErrorOk);
        assert(ok.error == kKmErrorOk && ok.abort_handle == 0u);
        assert(state.active() && state.handle() == kHandle);
    }
    for (const auto& [consumed, size] : {std::pair<size_t, size_t>{7u, 8u},
                                         std::pair<size_t, size_t>{0u, 1u},
                                         std::pair<size_t, size_t>{9u, 8u},
                                         std::pair<size_t, size_t>{1u, 0u}}) {
        KeyMintOperationState state(kHandle);
        const auto partial = state.onUpdate(kKmErrorOk, consumed, size);
        assert(partial.error == kKmErrorInvalidInputLength && partial.abort_handle == kHandle);
        assert(!state.active() && state.handle() == 0u);
    }
    {
        KeyMintOperationState state;
        assert(!state.active() && state.handle() == 0u);
        const auto failed = state.onUpdate(kKmErrorUnknownError, 0u, 4u);
        assert(failed.error == kKmErrorUnknownError && failed.abort_handle == 0u);
        const auto partial = state.onUpdate(kKmErrorOk, 1u, 4u);
        assert(partial.error == kKmErrorInvalidInputLength && partial.abort_handle == 0u);
        assert(state.release() == 0u);
    }
    {
        KeyMintOperationState state(kHandle);
        assert(state.release() == kHandle);
        assert(!state.active() && state.release() == 0u);
    }
}

void testFailClosedWireBounds() {
    std::vector<KmParam> too_many(4097u, KmParam::makeUint(kTagOsVersion, 1u));
    assert(!validateParamSet(too_many));

    std::vector<std::vector<uint8_t>> too_many_rkp(257u, {0x01u});
    assert(!validateRkpCsrInputs(too_many_rkp, {0x02u}, {0x03u}));

    auto mock_owner = std::make_unique<MockTransport>();
    MockTransport* mock = mock_owner.get();
    Pkcs8Parser parser;
    KeyMintTaClient client(std::move(mock_owner), std::move(parser));

    KmKeyCreationResult gen_out{};
    assert(client.generateKey(too_many, std::nullopt, &gen_out) == kKmErrorInvalidArgument);
    KmRkpCsrResult csr_out{};
    assert(client.rkpGenerateCertificateRequest(false, too_many_rkp, {0x01u}, {0x02u}, &csr_out) ==
           kKmErrorInvalidArgument);
    assert(mock->calls.empty());
}

}

int main() {
    testTeecTransport();
    testWireParamSetAndAuthToken();
    testPkcs8Parsing();
    testAll21TaCommandsAndReplay();
    testRejectedConfigureIsNotLatched();
    testTransportRejectedConfigureIsNotLatched();
    testAcceptedConfigureIsReplayedAfterSessionDeath();
    testRejectedReconfigureKeepsAcceptedConfig();
    testFailClosedWireBounds();
    testOperationAbortOnError();
    std::puts("keymint_test: PASS");
    return 0;
}
