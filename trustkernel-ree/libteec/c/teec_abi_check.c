/*
 * SPDX-FileCopyrightText: 2026 The LineageOS Project
 * SPDX-License-Identifier: Apache-2.0
 */
#include <stddef.h>
#include <stdint.h>

#include "tee_ioc_abi.h"

#if defined(__aarch64__) || defined(__LP64__)
_Static_assert(sizeof(TEEC_UUID) == 16, "TEEC_UUID size mismatch");
_Static_assert(sizeof(TEEC_Context) == 264, "TEEC_Context size mismatch");
_Static_assert(offsetof(TEEC_Context, fd) == 256, "TEEC_Context.fd offset mismatch");
_Static_assert(sizeof(TEEC_Session) == 4, "TEEC_Session size mismatch");
_Static_assert(sizeof(TEEC_SharedMemory) == 40, "TEEC_SharedMemory size mismatch");
_Static_assert(offsetof(TEEC_SharedMemory, flags) == 16, "TEEC_SharedMemory.flags offset mismatch");
_Static_assert(offsetof(TEEC_SharedMemory, d) == 24, "TEEC_SharedMemory.d offset mismatch");
_Static_assert(
    offsetof(TEEC_SharedMemory, registered) == 32,
    "TEEC_SharedMemory.registered offset mismatch");
_Static_assert(sizeof(TEEC_Parameter) == 24, "TEEC_Parameter size mismatch");
_Static_assert(sizeof(TEEC_Operation) == 280, "TEEC_Operation size mismatch");
_Static_assert(offsetof(TEEC_Operation, session) == 104, "TEEC_Operation.session offset mismatch");
_Static_assert(offsetof(TEEC_Operation, memRefs) == 112, "TEEC_Operation.memRefs offset mismatch");
_Static_assert(offsetof(TEEC_Operation, flags) == 272, "TEEC_Operation.flags offset mismatch");

_Static_assert(sizeof(struct tee_cmd_io) == 48, "tee_cmd_io size mismatch");
_Static_assert(offsetof(struct tee_cmd_io, fd_sess) == 12, "tee_cmd_io.fd_sess offset mismatch");
_Static_assert(offsetof(struct tee_cmd_io, uuid) == 16, "tee_cmd_io.uuid offset mismatch");
_Static_assert(offsetof(struct tee_cmd_io, data) == 24, "tee_cmd_io.data offset mismatch");
_Static_assert(offsetof(struct tee_cmd_io, op) == 32, "tee_cmd_io.op offset mismatch");
_Static_assert(
    offsetof(struct tee_cmd_io, data_size) == 40,
    "tee_cmd_io.data_size offset mismatch");

_Static_assert(sizeof(struct tee_shm_io) == 24, "tee_shm_io size mismatch");
_Static_assert(offsetof(struct tee_shm_io, size) == 8, "tee_shm_io.size offset mismatch");
_Static_assert(offsetof(struct tee_shm_io, flags) == 12, "tee_shm_io.flags offset mismatch");
_Static_assert(offsetof(struct tee_shm_io, fd_shm) == 16, "tee_shm_io.fd_shm offset mismatch");
_Static_assert(
    offsetof(struct tee_shm_io, registered) == 20,
    "tee_shm_io.registered offset mismatch");

_Static_assert(sizeof(struct tee_spta_inst_desc) == 24, "tee_spta_inst_desc size mismatch");
_Static_assert(
    offsetof(struct tee_spta_inst_desc, ta_size) == 8,
    "tee_spta_inst_desc.ta_size offset mismatch");
_Static_assert(
    offsetof(struct tee_spta_inst_desc, response_len) == 16,
    "tee_spta_inst_desc.response_len offset mismatch");

_Static_assert(sizeof(struct tee_rpc_cmd) == 24, "tee_rpc_cmd size mismatch");
_Static_assert(sizeof(struct tee_rpc_invoke) == 136, "tee_rpc_invoke size mismatch");
_Static_assert(
    offsetof(struct tee_rpc_invoke, cmds) == 16,
    "tee_rpc_invoke.cmds offset mismatch");

#ifdef __linux__
_Static_assert((uint32_t)TEE_OPEN_SESSION_IOC == 0xC03074A1u, "TEE_OPEN_SESSION_IOC mismatch");
_Static_assert((uint32_t)TEE_INVOKE_COMMAND_IOC == 0xC03074A3u, "TEE_INVOKE_COMMAND_IOC mismatch");
_Static_assert(
    (uint32_t)TEE_REQUEST_CANCELLATION_IOC == 0xC03074A4u,
    "TEE_REQUEST_CANCELLATION_IOC mismatch");
_Static_assert((uint32_t)TEE_ALLOC_SHM_IOC == 0xC01874A5u, "TEE_ALLOC_SHM_IOC mismatch");
_Static_assert((uint32_t)TEE_ALLOC_SHM_PERM_IOC == 0xC01874A6u, "TEE_ALLOC_SHM_PERM_IOC mismatch");
_Static_assert(
    (uint32_t)TEE_GET_FD_FOR_RPC_SHM_IOC == 0xC01874A7u,
    "TEE_GET_FD_FOR_RPC_SHM_IOC mismatch");
_Static_assert(
    (uint32_t)TEE_TUI_OPEN_SESSION_IOC == 0xC03074A8u,
    "TEE_TUI_OPEN_SESSION_IOC mismatch");
_Static_assert(
    (uint32_t)TEE_TUI_CLOSE_SESSION_IOC == 0xC03074A9u,
    "TEE_TUI_CLOSE_SESSION_IOC mismatch");
_Static_assert((uint32_t)TEE_INSTALL_TA_IOC == 0xC01874AEu, "TEE_INSTALL_TA_IOC mismatch");
_Static_assert((uint32_t)TEE_INSTALL_TA_RESP_IOC == 0x000074AFu, "TEE_INSTALL_TA_RESP_IOC mismatch");
_Static_assert((uint32_t)TEE_DELETE_TA_IOC == 0xC01074B0u, "TEE_DELETE_TA_IOC mismatch");
_Static_assert(
    (uint32_t)TEE_QUERY_DRV_FEATURE_IOC == 0x800474B7u,
    "TEE_QUERY_DRV_FEATURE_IOC mismatch");
#endif
#endif

int mindone_teec_abi_checked(void) {
    TEEC_Result (*reg_ns)(TEEC_Session *, TEEC_NSCallback) = TEEC_RegisterNSCallback;
    TEEC_Result (*unreg_ns)(TEEC_Session *) = TEEC_UnregisterNSCallback;
    TEEC_Result (*tui_init)(TEEC_Session *, TEEC_SharedMemory *) = TEEC_TUIInitialize;
    TEEC_Result (*tui_fin)(TEEC_Session *) = TEEC_TUIFinalize;
    int (*dprintf_fn)(const char *, int, int, int, const char *, const char *, ...) = _dprintf;
    (void)reg_ns;
    (void)unreg_ns;
    (void)tui_init;
    (void)tui_fin;
    (void)dprintf_fn;
    return 1;
}
