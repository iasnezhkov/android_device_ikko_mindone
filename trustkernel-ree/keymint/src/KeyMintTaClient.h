/*
 * SPDX-FileCopyrightText: 2026 The LineageOS Project
 * SPDX-License-Identifier: Apache-2.0
 */
#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <vector>

#include "KeyMintTypes.h"
#include "tee_client_api.h"

namespace mindone::keymint {

struct TaInvokeOutcome {
    bool transport_ok = false;
    TEEC_Result teec_result = TEEC_SUCCESS;
    uint32_t origin = TEEC_ORIGIN_COMMS;
    uint32_t ret_a = 0;
    uint32_t ret_b = 0;
    size_t out_len = 0;
};

class KeyMintTransport {
  public:
    virtual ~KeyMintTransport() = default;
    virtual bool open() = 0;
    virtual void close() = 0;
    virtual bool isOpen() const = 0;
    virtual TaInvokeOutcome invoke(
        uint32_t cmd,
        uint32_t val_a,
        uint32_t val_b,
        const uint8_t* in_buf,
        size_t in_len,
        uint8_t* out_buf,
        size_t out_cap) = 0;
};

class TeecKeyMintTransport final : public KeyMintTransport {
  public:
    TeecKeyMintTransport() = default;
    ~TeecKeyMintTransport() override;

    bool open() override;
    void close() override;
    bool isOpen() const override;
    TaInvokeOutcome invoke(
        uint32_t cmd,
        uint32_t val_a,
        uint32_t val_b,
        const uint8_t* in_buf,
        size_t in_len,
        uint8_t* out_buf,
        size_t out_cap) override;

  private:
    TEEC_Context ctx_{};
    TEEC_Session sess_{};
    bool open_ = false;
};

struct Pkcs8Parser {
    std::function<int32_t(const std::vector<uint8_t>&, RsaKeyComponents*)> parse_rsa;
    std::function<int32_t(const std::vector<uint8_t>&, EcKeyComponents*)> parse_ec;
};

class KeyMintTaClient {
  public:
    KeyMintTaClient(std::unique_ptr<KeyMintTransport> transport, Pkcs8Parser parser);

    int32_t configure(const std::vector<KmParam>& params);
    int32_t addRngEntropy(const std::vector<uint8_t>& data);

    int32_t generateKey(
        const std::vector<KmParam>& key_params,
        const std::optional<KmAttestationKey>& attestation_key,
        KmKeyCreationResult* out);

    int32_t getKeyCharacteristics(
        const std::vector<uint8_t>& key_blob,
        const std::vector<uint8_t>& client_id,
        const std::vector<uint8_t>& app_data,
        KmCharacteristics* out);

    int32_t importKey(
        const std::vector<KmParam>& key_params,
        uint32_t key_format,
        const std::vector<uint8_t>& key_data,
        const std::optional<KmAttestationKey>& attestation_key,
        KmKeyCreationResult* out);

    int32_t importWrappedKey(
        const std::vector<uint8_t>& wrapped_key,
        const std::vector<uint8_t>& wrapping_key,
        const std::vector<uint8_t>& masking_key,
        const std::vector<KmParam>& unwrapping_params,
        uint64_t password_sid,
        uint64_t biometric_sid,
        KmKeyCreationResult* out);

    int32_t upgradeKey(
        const std::vector<uint8_t>& key_blob,
        const std::vector<KmParam>& upgrade_params,
        std::vector<uint8_t>* upgraded_blob);

    int32_t deleteKey(const std::vector<uint8_t>& key_blob);
    int32_t deleteAllKeys();

    int32_t begin(
        uint32_t purpose,
        const std::vector<uint8_t>& key_blob,
        const std::vector<KmParam>& in_params,
        const std::optional<KmHwAuthToken>& auth_token,
        KmBeginResult* out);

    int32_t update(
        uint64_t op_handle,
        const std::vector<KmParam>& in_params,
        const std::vector<uint8_t>& input,
        const std::optional<KmHwAuthToken>& auth_token,
        KmUpdateResult* out);

    int32_t finish(
        uint64_t op_handle,
        const std::vector<KmParam>& in_params,
        const std::vector<uint8_t>& input,
        const std::vector<uint8_t>& signature,
        const std::optional<KmHwAuthToken>& auth_token,
        KmFinishResult* out);

    int32_t abort(uint64_t op_handle);

    int32_t getHmacSharingParameters(KmHmacSharingParams* out);
    int32_t computeSharedHmac(
        const std::vector<KmHmacSharingParams>& params,
        std::vector<uint8_t>* sharing_check);

    int32_t verifyAuthorization(
        uint64_t challenge,
        const std::vector<KmParam>& params,
        const std::optional<KmHwAuthToken>& auth_token,
        KmVerificationToken* out);

    int32_t deviceLocked(bool password_only, const KmVerificationToken& token);
    int32_t earlyBootEnded();

    int32_t convertStorageKeyToEphemeral(
        const std::vector<uint8_t>& storage_key_blob,
        std::vector<uint8_t>* ephemeral_key);

    int32_t rkpGetHardwareInfo(KmRkpHardwareInfo* out);
    int32_t rkpGenerateEcdsaP256KeyPair(bool test_mode, KmRkpKeyPairResult* out);
    int32_t rkpGenerateCertificateRequest(
        bool test_mode,
        const std::vector<std::vector<uint8_t>>& keys_to_sign,
        const std::vector<uint8_t>& eek_chain,
        const std::vector<uint8_t>& challenge,
        KmRkpCsrResult* out);

    bool isSharedSecretReady() const;

  private:
    TaInvokeOutcome invokeRawLocked(
        uint32_t cmd,
        uint32_t val_a,
        uint32_t val_b,
        const uint8_t* in_buf,
        size_t in_len,
        uint8_t* out_buf,
        size_t out_cap);

    TaInvokeOutcome invokeLocked(
        uint32_t cmd,
        uint32_t val_a,
        uint32_t val_b,
        const uint8_t* in_buf,
        size_t in_len,
        uint8_t* out_buf,
        size_t out_cap);

    bool replayStateLocked(uint32_t current_cmd);
    int32_t abortLocked(uint64_t op_handle);
    int32_t getKeyCharacteristicsLocked(
        const std::vector<uint8_t>& key_blob,
        const std::vector<uint8_t>& client_id,
        const std::vector<uint8_t>& app_data,
        KmCharacteristics* out);
    int32_t updateLocked(
        uint64_t op_handle,
        const std::vector<KmParam>& in_params,
        const std::vector<uint8_t>& input,
        const std::vector<uint8_t>& encoded_auth_token,
        KmUpdateResult* out);

    mutable std::mutex mutex_;
    std::unique_ptr<KeyMintTransport> transport_;
    Pkcs8Parser pkcs8_parser_;
    bool configured_ = false;
    bool has_saved_config_ = false;
    std::vector<uint8_t> saved_config_wire_;
    bool has_saved_shared_hmac_ = false;
    bool shared_hmac_synced_ = false;
    std::vector<uint8_t> saved_shared_hmac_wire_;
    bool early_boot_ended_ = false;
    bool early_boot_ended_synced_ = false;
};

}
