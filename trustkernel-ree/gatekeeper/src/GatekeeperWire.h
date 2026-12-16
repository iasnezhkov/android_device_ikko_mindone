/*
 * SPDX-FileCopyrightText: 2026 The LineageOS Project
 * SPDX-License-Identifier: Apache-2.0
 */
#ifndef MINDONE_TRUSTKERNEL_GATEKEEPER_WIRE_H
#define MINDONE_TRUSTKERNEL_GATEKEEPER_WIRE_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define MINDONE_GK_HANDLE_SIZE 58u
#define MINDONE_GK_HAT_SIZE 69u
#define MINDONE_GK_MAC_SIZE 32u

#define MINDONE_GK_STATUS_OK 0
#define MINDONE_GK_STATUS_REENROLL 1
#define MINDONE_GK_ERROR_RETRY_TIMEOUT 2
#define MINDONE_GK_ERROR_GENERAL_FAILURE -1

typedef struct MindOneGkHandle MindOneGkHandle;

typedef struct MindOneGkParsedHat {
    uint8_t version;
    int64_t challenge;
    int64_t user_id;
    int64_t authenticator_id;
    uint32_t authenticator_type;
    int64_t timestamp_ms;
    uint8_t mac[MINDONE_GK_MAC_SIZE];
} MindOneGkParsedHat;

typedef struct MindOneGkEnrollResult {
    int32_t status;
    int32_t timeout_ms;
    int64_t secure_user_id;
    uint8_t handle[MINDONE_GK_HANDLE_SIZE];
} MindOneGkEnrollResult;

typedef struct MindOneGkVerifyResult {
    int32_t status;
    int32_t timeout_ms;
    uint8_t request_reenroll;
    MindOneGkParsedHat token;
} MindOneGkVerifyResult;

MindOneGkHandle *mindone_gk_open(void);
void mindone_gk_close(MindOneGkHandle *handle);
int32_t mindone_gk_enroll(
    MindOneGkHandle *handle,
    uint32_t uid,
    const uint8_t *cur_handle,
    size_t cur_handle_len,
    const uint8_t *cur_pw,
    size_t cur_pw_len,
    const uint8_t *desired_pw,
    size_t desired_pw_len,
    MindOneGkEnrollResult *out);
int32_t mindone_gk_verify(
    MindOneGkHandle *handle,
    uint32_t uid,
    uint64_t challenge,
    const uint8_t *enrolled_handle,
    size_t enrolled_handle_len,
    const uint8_t *provided_pw,
    size_t provided_pw_len,
    MindOneGkVerifyResult *out);

#ifdef __cplusplus
}
#endif

#endif
