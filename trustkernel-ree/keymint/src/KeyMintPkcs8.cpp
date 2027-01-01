/*
 * SPDX-FileCopyrightText: 2026 The LineageOS Project
 * SPDX-License-Identifier: Apache-2.0
 */
#include "KeyMintPkcs8.h"

#include <limits>
#include <memory>

#include <openssl/bn.h>
#include <openssl/crypto.h>
#include <openssl/ec.h>
#include <openssl/evp.h>
#include <openssl/obj_mac.h>
#include <openssl/rsa.h>
#include <openssl/x509.h>

namespace mindone::keymint {

namespace {

struct Pkcs8Deleter {
    void operator()(PKCS8_PRIV_KEY_INFO* p) const { PKCS8_PRIV_KEY_INFO_free(p); }
};

struct EvpPkeyDeleter {
    void operator()(EVP_PKEY* p) const { EVP_PKEY_free(p); }
};

struct RsaDeleter {
    void operator()(RSA* p) const { RSA_free(p); }
};

struct EcKeyDeleter {
    void operator()(EC_KEY* p) const { EC_KEY_free(p); }
};

struct BnDeleter {
    void operator()(BIGNUM* p) const { BN_clear_free(p); }
};

std::vector<uint8_t> bnToBytes(const BIGNUM* bn) {
    if (bn == nullptr) return {};
    const int n = BN_num_bytes(bn);
    if (n <= 0) return {};
    std::vector<uint8_t> out(static_cast<size_t>(n));
    BN_bn2bin(bn, out.data());
    return out;
}

int32_t decodePkcs8ToEvp(
    const std::vector<uint8_t>& der,
    int expected_nid,
    std::unique_ptr<EVP_PKEY, EvpPkeyDeleter>* out) {
    if (der.empty() || der.size() > static_cast<size_t>(std::numeric_limits<long>::max())) {
        return kKmErrorInvalidArgument;
    }
    const unsigned char* p = der.data();
    std::unique_ptr<PKCS8_PRIV_KEY_INFO, Pkcs8Deleter> p8(
        d2i_PKCS8_PRIV_KEY_INFO(nullptr, &p, static_cast<long>(der.size())));
    if (!p8 || p != der.data() + der.size()) {
        return kKmErrorInvalidArgument;
    }
    std::unique_ptr<EVP_PKEY, EvpPkeyDeleter> pkey(EVP_PKCS82PKEY(p8.get()));
    if (!pkey) {
        return kKmErrorInvalidArgument;
    }
    if (EVP_PKEY_base_id(pkey.get()) != expected_nid) {
        return kKmErrorInvalidArgument;
    }
    *out = std::move(pkey);
    return kKmErrorOk;
}

}

void cleanseBytes(void* ptr, size_t len) {
    if (ptr != nullptr && len > 0u) {
        OPENSSL_cleanse(ptr, len);
    }
}

void cleanseVector(std::vector<uint8_t>& buf) {
    if (!buf.empty()) {
        OPENSSL_cleanse(buf.data(), buf.size());
        buf.clear();
    }
}

RsaKeyComponents::~RsaKeyComponents() {
    cleanseVector(n);
    cleanseVector(e);
    cleanseVector(d);
    cleanseVector(p);
    cleanseVector(q);
    cleanseVector(dmp1);
    cleanseVector(dmq1);
    cleanseVector(iqmp);
}

EcKeyComponents::~EcKeyComponents() {
    cleanseVector(x);
    cleanseVector(y);
    cleanseVector(d);
}

int32_t parsePkcs8RsaKey(const std::vector<uint8_t>& pkcs8_der, RsaKeyComponents* out) {
    if (out == nullptr) {
        return kKmErrorOutputParameterNull;
    }
    std::unique_ptr<EVP_PKEY, EvpPkeyDeleter> pkey;
    int32_t rc = decodePkcs8ToEvp(pkcs8_der, EVP_PKEY_RSA, &pkey);
    if (rc != kKmErrorOk) {
        return rc;
    }
    std::unique_ptr<RSA, RsaDeleter> rsa(EVP_PKEY_get1_RSA(pkey.get()));
    if (!rsa) {
        return kKmErrorInvalidArgument;
    }
    const BIGNUM* n = nullptr;
    const BIGNUM* e = nullptr;
    const BIGNUM* d = nullptr;
    const BIGNUM* p = nullptr;
    const BIGNUM* q = nullptr;
    const BIGNUM* dmp1 = nullptr;
    const BIGNUM* dmq1 = nullptr;
    const BIGNUM* iqmp = nullptr;
    RSA_get0_key(rsa.get(), &n, &e, &d);
    RSA_get0_factors(rsa.get(), &p, &q);
    RSA_get0_crt_params(rsa.get(), &dmp1, &dmq1, &iqmp);
    if (!n || !e || !d || !p || !q || !dmp1 || !dmq1 || !iqmp) {
        return kKmErrorInvalidArgument;
    }
    if (RSA_check_key(rsa.get()) != 1) {
        return kKmErrorInvalidArgument;
    }
    const BIGNUM* components[] = {n, e, d, p, q, dmp1, dmq1, iqmp};
    for (const BIGNUM* c : components) {
        if (BN_is_zero(c) || BN_is_negative(c)) {
            return kKmErrorInvalidArgument;
        }
    }
    out->n = bnToBytes(n);
    out->e = bnToBytes(e);
    out->d = bnToBytes(d);
    out->p = bnToBytes(p);
    out->q = bnToBytes(q);
    out->dmp1 = bnToBytes(dmp1);
    out->dmq1 = bnToBytes(dmq1);
    out->iqmp = bnToBytes(iqmp);
    if (out->n.empty() || out->e.empty() || out->d.empty() || out->p.empty() || out->q.empty() ||
        out->dmp1.empty() || out->dmq1.empty() || out->iqmp.empty()) {
        return kKmErrorInvalidArgument;
    }
    return kKmErrorOk;
}

int32_t parsePkcs8EcKey(const std::vector<uint8_t>& pkcs8_der, EcKeyComponents* out) {
    if (out == nullptr) {
        return kKmErrorOutputParameterNull;
    }
    std::unique_ptr<EVP_PKEY, EvpPkeyDeleter> pkey;
    int32_t rc = decodePkcs8ToEvp(pkcs8_der, EVP_PKEY_EC, &pkey);
    if (rc != kKmErrorOk) {
        return rc;
    }
    std::unique_ptr<EC_KEY, EcKeyDeleter> ec(EVP_PKEY_get1_EC_KEY(pkey.get()));
    if (!ec) {
        return kKmErrorInvalidArgument;
    }
    const EC_POINT* pub = EC_KEY_get0_public_key(ec.get());
    const BIGNUM* priv = EC_KEY_get0_private_key(ec.get());
    const EC_GROUP* group = EC_KEY_get0_group(ec.get());
    if (!pub || !priv || !group) {
        return kKmErrorInvalidArgument;
    }
    if (EC_KEY_check_key(ec.get()) != 1 || BN_is_zero(priv) || BN_is_negative(priv)) {
        return kKmErrorInvalidArgument;
    }
    const int nid = EC_GROUP_get_curve_name(group);
    uint32_t key_bits = 0;
    switch (nid) {
        case NID_secp224r1:
            key_bits = 224u;
            break;
        case NID_X9_62_prime256v1:
            key_bits = 256u;
            break;
        case NID_secp384r1:
            key_bits = 384u;
            break;
        case NID_secp521r1:
            key_bits = 521u;
            break;
        default:
            return kKmErrorInvalidArgument;
    }

    std::unique_ptr<BIGNUM, BnDeleter> x(BN_new());
    std::unique_ptr<BIGNUM, BnDeleter> y(BN_new());
    if (!x || !y) {
        return kKmErrorMemoryAllocationFailed;
    }
    if (EC_POINT_get_affine_coordinates(group, pub, x.get(), y.get(), nullptr) != 1) {
        return kKmErrorInvalidArgument;
    }

    out->key_bits = key_bits;
    out->x = bnToBytes(x.get());
    out->y = bnToBytes(y.get());
    out->d = bnToBytes(priv);
    if (out->x.empty() || out->y.empty() || out->d.empty()) {
        return kKmErrorInvalidArgument;
    }
    return kKmErrorOk;
}

}
