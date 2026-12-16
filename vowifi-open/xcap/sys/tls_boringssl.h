// SPDX-FileCopyrightText: 2026 The LineageOS Project
// SPDX-License-Identifier: Apache-2.0

#ifndef MINDONE_XCAP_TLS_BORINGSSL_H
#define MINDONE_XCAP_TLS_BORINGSSL_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define MINDONE_TLS_OK 0
#define MINDONE_TLS_ERR_RESOLVE 6
#define MINDONE_TLS_ERR_CONNECT 7
#define MINDONE_TLS_ERR_WRITE_OVERFLOW 23
#define MINDONE_TLS_ERR_TIMEOUT 28
#define MINDONE_TLS_ERR_HANDSHAKE 35
#define MINDONE_TLS_ERR_SEND 55
#define MINDONE_TLS_ERR_RECV 56
#define MINDONE_TLS_ERR_PEER_VERIFY 60
#define MINDONE_TLS_ERR_INTERNAL 42

#define MINDONE_TLS_IP_ANY 0
#define MINDONE_TLS_IP_V4 1
#define MINDONE_TLS_IP_V6 2

struct mindone_tls_request {
    const char *host;
    uint16_t port;
    uint32_t netid;
    uint32_t timeout_ms;
    uint8_t ip_select;
    uint8_t always_trust;
    uint8_t is_gba;
    const uint8_t *request_buf;
    size_t request_len;
};

struct mindone_tls_response {
    uint8_t *response_buf;
    size_t response_cap;
    size_t response_len;
    uint32_t error_code;
    uint32_t tls_cipher_id;
    uint32_t master_key_len;
    uint8_t master_key[48];
    uint32_t session_id_len;
    uint8_t session_id[32];
    uint32_t client_random_len;
    uint8_t client_random[32];
};

int mindone_xcap_tls_exchange(
    const struct mindone_tls_request *req,
    struct mindone_tls_response *resp);

#ifdef __cplusplus
}
#endif

#endif
