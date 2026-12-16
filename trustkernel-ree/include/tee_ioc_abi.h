/*
 * SPDX-FileCopyrightText: 2026 The LineageOS Project
 * SPDX-License-Identifier: Apache-2.0
 */
#ifndef MINDONE_TRUSTKERNEL_TEE_IOC_ABI_H
#define MINDONE_TRUSTKERNEL_TEE_IOC_ABI_H

#include <stdint.h>
#include <sys/ioctl.h>

#include "tee_client_api.h"

#ifdef __cplusplus
extern "C" {
#endif

struct tee_cmd_io {
    TEEC_Result err;
    uint32_t origin;
    uint32_t cmd;
    int32_t fd_sess;
    union {
        TEEC_UUID *uuid;
        uint64_t uuid_u64;
    };
    union {
        void *data;
        uint64_t data_u64;
    };
    union {
        TEEC_Operation *op;
        uint64_t op_u64;
    };
    uint32_t data_size;
    int32_t reserved;
};

struct tee_shm_io {
    union {
        void *buffer;
        void *paddr;
        uint64_t buffer_u64;
    };
    uint32_t size;
    uint32_t flags;
    int32_t fd_shm;
    uint32_t registered;
};

struct tee_spta_inst_desc {
    union {
        void *ta_binary;
        uint64_t ta_binary_u64;
    };
    uint32_t ta_size;
    uint32_t pad;
    union {
        uint32_t *response_len;
        uint64_t response_len_u64;
    };
};

struct tee_rpc_cmd {
    union {
        void *buffer;
        uint64_t buffer_u64;
    };
    uint32_t size;
    uint32_t type;
    int32_t fd;
    int32_t reserved;
};

struct tee_rpc_invoke {
    uint32_t cmd;
    uint32_t res;
    uint32_t nbr_bf;
    uint32_t reserved;
    struct tee_rpc_cmd cmds[5];
};

#define TEE_IOC_MAGIC 't'

#define TEE_OPEN_SESSION_IOC          _IOWR(TEE_IOC_MAGIC, 161, struct tee_cmd_io)
#define TEE_INVOKE_COMMAND_IOC        _IOWR(TEE_IOC_MAGIC, 163, struct tee_cmd_io)
#define TEE_REQUEST_CANCELLATION_IOC  _IOWR(TEE_IOC_MAGIC, 164, struct tee_cmd_io)
#define TEE_ALLOC_SHM_IOC             _IOWR(TEE_IOC_MAGIC, 165, struct tee_shm_io)
#define TEE_ALLOC_SHM_PERM_IOC        _IOWR(TEE_IOC_MAGIC, 166, struct tee_shm_io)
#define TEE_GET_FD_FOR_RPC_SHM_IOC    _IOWR(TEE_IOC_MAGIC, 167, struct tee_shm_io)
#define TEE_TUI_OPEN_SESSION_IOC      _IOWR(TEE_IOC_MAGIC, 168, struct tee_cmd_io)
#define TEE_TUI_CLOSE_SESSION_IOC     _IOWR(TEE_IOC_MAGIC, 169, struct tee_cmd_io)
#define TEE_INSTALL_TA_IOC            _IOWR(TEE_IOC_MAGIC, 174, struct tee_spta_inst_desc)
#define TEE_INSTALL_TA_RESP_IOC       _IO(TEE_IOC_MAGIC, 175)
#define TEE_DELETE_TA_IOC             _IOWR(TEE_IOC_MAGIC, 176, TEEC_UUID)
#define TEE_QUERY_DRV_FEATURE_IOC     _IOR(TEE_IOC_MAGIC, 183, uint32_t)

#ifdef __cplusplus
}
#endif

#endif
