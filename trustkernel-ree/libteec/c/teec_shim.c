/*
 * SPDX-FileCopyrightText: 2026 The LineageOS Project
 * SPDX-License-Identifier: Apache-2.0
 */
#include <errno.h>
#include <fcntl.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <unistd.h>

#ifdef __ANDROID__
#include <android/log.h>
#endif

#include "tee_client_api.h"

#define TEEC_EXPORT __attribute__((visibility("default")))

extern TEEC_Result mindone_teec_initialize_context(const char *name, TEEC_Context *context);
extern void mindone_teec_finalize_context(TEEC_Context *context);
extern TEEC_Result mindone_teec_open_session(
    TEEC_Context *context,
    TEEC_Session *session,
    const TEEC_UUID *destination,
    uint32_t connectionMethod,
    const void *connectionData,
    TEEC_Operation *operation,
    uint32_t *returnOrigin);
extern void mindone_teec_close_session(TEEC_Session *session);
extern TEEC_Result mindone_teec_invoke_command(
    TEEC_Session *session,
    uint32_t commandID,
    TEEC_Operation *operation,
    uint32_t *returnOrigin);
extern TEEC_Result mindone_teec_register_shared_memory(
    TEEC_Context *context,
    TEEC_SharedMemory *sharedMem);
extern TEEC_Result mindone_teec_allocate_shared_memory(
    TEEC_Context *context,
    TEEC_SharedMemory *sharedMem);
extern void mindone_teec_release_shared_memory(TEEC_SharedMemory *sharedMemory);
extern void mindone_teec_request_cancellation(TEEC_Operation *operation);
extern TEEC_Result mindone_teec_install_ta(
    TEEC_Context *context,
    void *ta_binary,
    uint32_t ta_size,
    uint32_t *response_len);
extern TEEC_Result mindone_teec_delete_ta(TEEC_Context *context, const TEEC_UUID *uuid);
extern TEEC_Result mindone_teec_install_system_ta(
    TEEC_Context *context,
    const TEEC_UUID *uuid,
    const void *ta_binary,
    size_t ta_size);
extern TEEC_Result mindone_teec_register_ns_callback(TEEC_Session *session, TEEC_NSCallback cb);
extern TEEC_Result mindone_teec_unregister_ns_callback(TEEC_Session *session);
extern TEEC_Result mindone_teec_tui_initialize(TEEC_Session *session, TEEC_SharedMemory *shm);
extern TEEC_Result mindone_teec_tui_finalize(TEEC_Session *session);

int mindone_teec_sys_open(const char *path) {
    return open(path, O_RDONLY | O_CLOEXEC);
}

int mindone_teec_sys_close(int fd) {
    return close(fd);
}

int mindone_teec_sys_ioctl(int fd, uint32_t req, void *arg) {
    return ioctl(fd, (unsigned long)req, arg);
}

void *mindone_teec_sys_mmap(int fd, size_t len) {
    return mmap(NULL, len, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
}

int mindone_teec_sys_munmap(void *ptr, size_t len) {
    return munmap(ptr, len);
}

int mindone_teec_sys_errno(void) {
    return errno;
}

TEEC_EXPORT TEEC_Result TEEC_InitializeContext(const char *name, TEEC_Context *context) {
    return mindone_teec_initialize_context(name, context);
}

TEEC_EXPORT void TEEC_FinalizeContext(TEEC_Context *context) {
    mindone_teec_finalize_context(context);
}

TEEC_EXPORT TEEC_Result TEEC_OpenSession(
    TEEC_Context *context,
    TEEC_Session *session,
    const TEEC_UUID *destination,
    uint32_t connectionMethod,
    const void *connectionData,
    TEEC_Operation *operation,
    uint32_t *returnOrigin) {
    return mindone_teec_open_session(
        context,
        session,
        destination,
        connectionMethod,
        connectionData,
        operation,
        returnOrigin);
}

TEEC_EXPORT void TEEC_CloseSession(TEEC_Session *session) {
    mindone_teec_close_session(session);
}

TEEC_EXPORT TEEC_Result TEEC_InvokeCommand(
    TEEC_Session *session,
    uint32_t commandID,
    TEEC_Operation *operation,
    uint32_t *returnOrigin) {
    return mindone_teec_invoke_command(session, commandID, operation, returnOrigin);
}

TEEC_EXPORT TEEC_Result TEEC_RegisterSharedMemory(
    TEEC_Context *context,
    TEEC_SharedMemory *sharedMem) {
    return mindone_teec_register_shared_memory(context, sharedMem);
}

TEEC_EXPORT TEEC_Result TEEC_AllocateSharedMemory(
    TEEC_Context *context,
    TEEC_SharedMemory *sharedMem) {
    return mindone_teec_allocate_shared_memory(context, sharedMem);
}

TEEC_EXPORT void TEEC_ReleaseSharedMemory(TEEC_SharedMemory *sharedMemory) {
    mindone_teec_release_shared_memory(sharedMemory);
}

TEEC_EXPORT void TEEC_RequestCancellation(TEEC_Operation *operation) {
    mindone_teec_request_cancellation(operation);
}

TEEC_EXPORT TEEC_Result TEEC_InstallTA(
    TEEC_Context *context,
    void *ta_binary,
    uint32_t ta_size,
    uint32_t *response_len) {
    return mindone_teec_install_ta(context, ta_binary, ta_size, response_len);
}

TEEC_EXPORT TEEC_Result TEEC_DeleteTA(TEEC_Context *context, const TEEC_UUID *uuid) {
    return mindone_teec_delete_ta(context, uuid);
}

TEEC_EXPORT TEEC_Result TEEC_InstallSystemTrustedApplication(
    TEEC_Context *context,
    const TEEC_UUID *uuid,
    const void *ta_binary,
    size_t ta_size) {
    return mindone_teec_install_system_ta(context, uuid, ta_binary, ta_size);
}

TEEC_EXPORT TEEC_Result TEEC_RegisterNSCallback(TEEC_Session *session, TEEC_NSCallback cb) {
    return mindone_teec_register_ns_callback(session, cb);
}

TEEC_EXPORT TEEC_Result TEEC_UnregisterNSCallback(TEEC_Session *session) {
    return mindone_teec_unregister_ns_callback(session);
}

TEEC_EXPORT TEEC_Result TEEC_TUIInitialize(TEEC_Session *session, TEEC_SharedMemory *shm) {
    return mindone_teec_tui_initialize(session, shm);
}

TEEC_EXPORT TEEC_Result TEEC_TUIFinalize(TEEC_Session *session) {
    return mindone_teec_tui_finalize(session);
}

TEEC_EXPORT int _dprintf(
    const char *function,
    int flen,
    int line,
    int level,
    const char *prefix,
    const char *fmt,
    ...) {
    char msg[512];
    char full[640];
    va_list ap;

    if (fmt == NULL) {
        return 0;
    }

    va_start(ap, fmt);
    int ret = vsnprintf(msg, sizeof(msg), fmt, ap);
    va_end(ap);

    snprintf(
        full,
        sizeof(full),
        "[%s] %.*s:%d: %s",
        prefix != NULL ? prefix : "TEEC",
        flen > 0 ? flen : 0,
        function != NULL ? function : "",
        line,
        msg);

#ifdef __ANDROID__
    int prio = ANDROID_LOG_DEBUG;
    if (level <= 1) {
        prio = ANDROID_LOG_ERROR;
    } else if (level == 2) {
        prio = ANDROID_LOG_INFO;
    }
    __android_log_write(prio, "tkcore-teec", full);
#else
    (void)level;
    (void)full;
#endif
    return ret;
}

TEEC_EXPORT void dump_buffer(const char *tag, const void *buf, size_t len) {
    (void)tag;
    (void)buf;
    (void)len;
}
