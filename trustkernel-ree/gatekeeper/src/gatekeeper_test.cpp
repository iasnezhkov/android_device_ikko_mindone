/*
 * SPDX-FileCopyrightText: 2026 The LineageOS Project
 * SPDX-License-Identifier: Apache-2.0
 */
#include <cassert>
#include <cstdint>
#include <cstring>
#include <vector>

#include "GatekeeperWire.h"
#include "tee_client_api.h"

static_assert(sizeof(MindOneGkParsedHat) >= MINDONE_GK_MAC_SIZE + 33, "HAT struct size");
static_assert(MINDONE_GK_HANDLE_SIZE == 58, "handle size must be 58");
static_assert(MINDONE_GK_HAT_SIZE == 69, "HAT size must be 69");

namespace {

struct MockTaState {
    uint32_t last_cmd = 0xFFFFFFFFu;
    uint32_t last_param_types = 0;
    uint32_t last_uid = 0;
    uint32_t last_has_cur = 0;
    uint64_t last_challenge = 0;
    int32_t ta_ret = 0;
    uint32_t reenroll = 0;
    uint32_t teec_rc = TEEC_SUCCESS;
    uint32_t teec_origin = TEEC_ORIGIN_TRUSTED_APP;
    int open_count = 0;
    int close_count = 0;
    int fail_open_remaining = 0;
};

MockTaState g_mock;

}

extern "C" {

TEEC_Result TEEC_InitializeContext(const char*, TEEC_Context* ctx) {
    if (ctx == nullptr) return TEEC_ERROR_BAD_PARAMETERS;
    ctx->fd = 10;
    return TEEC_SUCCESS;
}

void TEEC_FinalizeContext(TEEC_Context* ctx) {
    if (ctx != nullptr) ctx->fd = -1;
}

TEEC_Result TEEC_OpenSession(
    TEEC_Context*,
    TEEC_Session* sess,
    const TEEC_UUID* uuid,
    uint32_t method,
    const void*,
    TEEC_Operation*,
    uint32_t* origin) {
    assert(uuid != nullptr);
    assert(uuid->timeLow == 0x02662E8Eu);
    assert(uuid->timeMid == 0xE126u);
    assert(uuid->timeHiAndVersion == 0x11E5u);
    assert(method == TEEC_LOGIN_PUBLIC);
    g_mock.open_count++;
    if (g_mock.fail_open_remaining > 0) {
        g_mock.fail_open_remaining--;
        if (origin != nullptr) *origin = TEEC_ORIGIN_COMMS;
        return TEEC_ERROR_ITEM_NOT_FOUND;
    }
    sess->fd = 20;
    if (origin != nullptr) *origin = TEEC_ORIGIN_TRUSTED_APP;
    return TEEC_SUCCESS;
}

void TEEC_CloseSession(TEEC_Session* sess) {
    if (sess != nullptr && sess->fd >= 0) {
        g_mock.close_count++;
        sess->fd = -1;
    }
}

TEEC_Result TEEC_InvokeCommand(
    TEEC_Session*,
    uint32_t cmd,
    TEEC_Operation* op,
    uint32_t* origin) {
    g_mock.last_cmd = cmd;
    g_mock.last_param_types = op->paramTypes;
    if (origin != nullptr) *origin = g_mock.teec_origin;
    if (g_mock.teec_rc != TEEC_SUCCESS) {
        return g_mock.teec_rc;
    }
    if (cmd == 0) {
        assert(op->paramTypes == 0x5573u);
        assert(op->params[1].tmpref.size == 58);
        g_mock.last_uid = op->params[0].value.a;
        g_mock.last_has_cur = op->params[0].value.b;
        op->params[0].value.a = static_cast<uint32_t>(g_mock.ta_ret);
        if (g_mock.ta_ret == 0) {
            auto* h = static_cast<uint8_t*>(op->params[1].tmpref.buffer);
            memset(h, 0, 58);
            const uint64_t sid = 0x0123456789ABCDEFULL;
            memcpy(h + 1, &sid, 8);
            h[57] = 0xEE;
        }
    } else if (cmd == 1) {
        assert(op->paramTypes == 0x5733u);
        assert(op->params[2].tmpref.size == 127);
        g_mock.last_uid = op->params[0].value.a;
        g_mock.last_challenge =
            static_cast<uint64_t>(op->params[1].value.a) |
            (static_cast<uint64_t>(op->params[1].value.b) << 32);
        op->params[0].value.a = static_cast<uint32_t>(g_mock.ta_ret);
        op->params[0].value.b = g_mock.reenroll;
        if (g_mock.ta_ret == 0) {
            auto* b = static_cast<uint8_t*>(op->params[2].tmpref.buffer);
            uint8_t* hat = b + 58;
            hat[0] = 0;
            memcpy(hat + 1, &g_mock.last_challenge, 8);
            const uint64_t uid64 = 0x0123456789ABCDEFULL;
            const uint64_t aid64 = 0x1020304050607080ULL;
            memcpy(hat + 9, &uid64, 8);
            memcpy(hat + 17, &aid64, 8);
            hat[25] = 0x00;
            hat[26] = 0x00;
            hat[27] = 0x00;
            hat[28] = 0x01;
            hat[29] = 0x00;
            hat[30] = 0x00;
            hat[31] = 0x00;
            hat[32] = 0x00;
            hat[33] = 0x00;
            hat[34] = 0x01;
            hat[35] = 0xE2;
            hat[36] = 0x40;
            memset(hat + 37, 0x3C, 32);
        }
    }
    return TEEC_SUCCESS;
}

}

int main() {
    MindOneGkHandle* h = mindone_gk_open();
    assert(h != nullptr);
    assert(g_mock.open_count == 1);

    const uint8_t pw[] = {'p', 'i', 'n', '1'};
    MindOneGkEnrollResult eres{};
    int32_t rc = mindone_gk_enroll(h, 7, nullptr, 0, nullptr, 0, pw, sizeof(pw), &eres);
    assert(rc == MINDONE_GK_STATUS_OK);
    assert(eres.status == MINDONE_GK_STATUS_OK);
    assert(eres.secure_user_id == static_cast<int64_t>(0x0123456789ABCDEFULL));
    assert(eres.handle[57] == 0xEE);
    assert(g_mock.last_uid == 7);
    assert(g_mock.last_has_cur == 0);

    g_mock.reenroll = 1;
    MindOneGkVerifyResult vres{};
    rc = mindone_gk_verify(
        h,
        7,
        0xCAFEBABE11223344ULL,
        eres.handle,
        MINDONE_GK_HANDLE_SIZE,
        pw,
        sizeof(pw),
        &vres);
    assert(rc == MINDONE_GK_STATUS_OK);
    assert(vres.status == MINDONE_GK_STATUS_REENROLL);
    assert(vres.request_reenroll == 1);
    assert(vres.token.challenge == static_cast<int64_t>(0xCAFEBABE11223344ULL));
    assert(vres.token.user_id == static_cast<int64_t>(0x0123456789ABCDEFULL));
    assert(vres.token.authenticator_id == static_cast<int64_t>(0x1020304050607080ULL));
    assert(vres.token.authenticator_type == 1u);
    assert(vres.token.timestamp_ms == 123456);
    for (size_t i = 0; i < MINDONE_GK_MAC_SIZE; ++i) {
        assert(vres.token.mac[i] == 0x3C);
    }

    g_mock.teec_rc = TEEC_ERROR_TARGET_DEAD;
    g_mock.teec_origin = TEEC_ORIGIN_TRUSTED_APP;
    rc = mindone_gk_verify(
        h,
        7,
        1,
        eres.handle,
        MINDONE_GK_HANDLE_SIZE,
        pw,
        sizeof(pw),
        &vres);
    assert(rc == MINDONE_GK_ERROR_GENERAL_FAILURE);
    assert(g_mock.close_count == 1);
    assert(g_mock.open_count == 2);

    g_mock.teec_rc = TEEC_SUCCESS;
    rc = mindone_gk_enroll(h, 7, nullptr, 0, nullptr, 0, pw, 65537u, &eres);
    assert(rc == MINDONE_GK_ERROR_GENERAL_FAILURE);

    mindone_gk_close(h);
    assert(g_mock.close_count == 2);

    g_mock.fail_open_remaining = 1;
    MindOneGkHandle* lazy_h = mindone_gk_open();
    assert(lazy_h != nullptr);
    assert(g_mock.open_count == 3);
    rc = mindone_gk_enroll(lazy_h, 9, nullptr, 0, nullptr, 0, pw, sizeof(pw), &eres);
    assert(rc == MINDONE_GK_STATUS_OK);
    assert(g_mock.open_count == 4);
    mindone_gk_close(lazy_h);
    return 0;
}
