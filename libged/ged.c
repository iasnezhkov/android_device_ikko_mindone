/* SPDX-FileCopyrightText: 2026 The LineageOS Project */
/* SPDX-License-Identifier: Apache-2.0 */

#include "ged_abi.h"

#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>

#ifdef GED_HOST_TEST
#include "ged_host_syscalls.h"
#else
#include <fcntl.h>
#include <sys/ioctl.h>
#include <unistd.h>
#define GED_SYS_OPEN(path, flags) open((path), (flags))
#define GED_SYS_IOCTL(fd, request, arg) ioctl((fd), (request), (arg))
#define GED_SYS_CLOSE(fd) close((fd))
#endif

static atomic_int g_ged_bridge_fd = -1;

static int ged_bridge_fd(void) {
    int fd = atomic_load_explicit(&g_ged_bridge_fd, memory_order_acquire);
    if (fd >= 0) return fd;

    int opened = GED_SYS_OPEN(GED_DEVICE_PATH, O_RDONLY | O_CLOEXEC);
    if (opened < 0) return -1;

    int expected = -1;
    if (atomic_compare_exchange_strong_explicit(&g_ged_bridge_fd, &expected,
                                                opened, memory_order_acq_rel,
                                                memory_order_acquire)) {
        return opened;
    }

    GED_SYS_CLOSE(opened);
    return expected;
}

static int ged_bridge_call(unsigned int cmd, void *in, int32_t in_size,
                           void *out, int32_t out_size) {
    int fd = ged_bridge_fd();
    if (fd < 0) return -1;

    struct GED_BRIDGE_PACKAGE package;
    memset(&package, 0, sizeof(package));
    package.ui32FunctionID = cmd;
    package.i32Size = (int32_t)sizeof(struct GED_BRIDGE_PACKAGE);
    package.pvParamIn = in;
    package.i32InBufferSize = in_size;
    package.pvParamOut = out;
    package.i32OutBufferSize = out_size;

    return GED_SYS_IOCTL(fd, cmd, &package);
}

static int ged_payload_size(size_t header, int count, int32_t *size) {
    if (count < 0) return -1;
    if ((size_t)count > (size_t)(GED_MAX_BRIDGE_BUFFER - header) / sizeof(uint32_t))
        return -1;

    *size = (int32_t)(header + (size_t)count * sizeof(uint32_t));
    return 0;
}

static void ged_copy_name(char *dst, size_t dst_size, const char *src) {
    size_t i = 0;

    while (i + 1 < dst_size && src[i] != '\0') {
        dst[i] = src[i];
        ++i;
    }
    while (i < dst_size) {
        dst[i] = '\0';
        ++i;
    }
}

int ged_ge_alloc(int region_num, uint32_t *region_sizes) {
    int32_t in_size = 0;

    if (region_sizes == NULL) return -1;
    if (ged_payload_size(sizeof(struct GED_BRIDGE_IN_GE_ALLOC), region_num,
                         &in_size) != 0)
        return -1;

    struct GED_BRIDGE_IN_GE_ALLOC *in = malloc((size_t)in_size);
    if (in == NULL) return -1;

    in->region_num = region_num;
    if (region_num > 0)
        memcpy(in->region_sizes, region_sizes,
               (size_t)region_num * sizeof(uint32_t));

    struct GED_BRIDGE_OUT_GE_ALLOC out = {.ge_fd = -1, .eError = GED_ERROR_FAIL};
    int ret = ged_bridge_call(GED_BRIDGE_IO_GE_ALLOC, in, in_size, &out,
                              (int32_t)sizeof(out));
    free(in);

    if (ret != 0 || out.eError != GED_OK) return -1;
    return out.ge_fd;
}

int ged_ge_get(int ge_fd, int region_id, int uint32_offset, int uint32_size,
               uint32_t *output_data) {
    int32_t out_size = 0;

    if (output_data == NULL) return -1;
    if (ged_payload_size(sizeof(struct GED_BRIDGE_OUT_GE_GET), uint32_size,
                         &out_size) != 0)
        return -1;

    struct GED_BRIDGE_OUT_GE_GET *out = calloc(1, (size_t)out_size);
    if (out == NULL) return -1;

    out->eError = GED_ERROR_FAIL;

    struct GED_BRIDGE_IN_GE_GET in = {
        .ge_fd = ge_fd,
        .region_id = region_id,
        .uint32_offset = uint32_offset,
        .uint32_size = uint32_size,
    };

    int ret = ged_bridge_call(GED_BRIDGE_IO_GE_GET, &in, (int32_t)sizeof(in),
                              out, out_size);
    if (uint32_size > 0)
        memcpy(output_data, out->data, (size_t)uint32_size * sizeof(uint32_t));

    int error = out->eError;
    free(out);

    return ret != 0 ? -1 : error;
}

int ged_ge_set(int ge_fd, int region_id, int uint32_offset, int uint32_size,
               uint32_t *input_data) {
    int32_t in_size = 0;

    if (input_data == NULL) return -1;
    if (ged_payload_size(sizeof(struct GED_BRIDGE_IN_GE_SET), uint32_size,
                         &in_size) != 0)
        return -1;

    struct GED_BRIDGE_IN_GE_SET *in = malloc((size_t)in_size);
    if (in == NULL) return -1;

    in->ge_fd = ge_fd;
    in->region_id = region_id;
    in->uint32_offset = uint32_offset;
    in->uint32_size = uint32_size;
    if (uint32_size > 0)
        memcpy(in->data, input_data, (size_t)uint32_size * sizeof(uint32_t));

    struct GED_BRIDGE_OUT_GE_SET out = {.eError = GED_ERROR_FAIL};
    int ret = ged_bridge_call(GED_BRIDGE_IO_GE_SET, in, in_size, &out,
                              (int32_t)sizeof(out));
    free(in);

    return ret != 0 ? -1 : out.eError;
}

int ged_ge_query(int ge_fd, int query_type, void *out) {
    if (query_type != GED_GE_QUERY_UNIQUE_ID) return -1;
    if (out == NULL) return -1;

    struct GED_BRIDGE_IN_GE_INFO in = {.ge_fd = ge_fd};
    struct GED_BRIDGE_OUT_GE_INFO info = {
        .unique_id = 0, .eError = GED_ERROR_FAIL, .reserved = 0};

    int ret = ged_bridge_call(GED_BRIDGE_IO_GE_INFO, &in, (int32_t)sizeof(in),
                              &info, (int32_t)sizeof(info));
    if (ret == 0 && info.eError == GED_OK) {
        memcpy(out, &info.unique_id, sizeof(info.unique_id));
        return GED_OK;
    }

    return ret != 0 ? -1 : info.eError;
}

int ged_dmabuf_set_name(int32_t share_fd, const char *name) {
    if (share_fd < 0 || name == NULL) return -1;

    struct GED_BRIDGE_IN_DMABUF_SET_NAME in;
    memset(&in, 0, sizeof(in));
    in.share_fd = share_fd;
    ged_copy_name(in.name, sizeof(in.name), name);

    struct GED_BRIDGE_OUT_DMABUF_SET_NAME out = {.eError = GED_ERROR_FAIL};
    int ret = ged_bridge_call(GED_BRIDGE_IO_DMABUF_SET_NAME, &in,
                              (int32_t)sizeof(in), &out, (int32_t)sizeof(out));

    return ret != 0 ? -1 : out.eError;
}

void ged_log_disconnect(void *handle) {
    if (handle == NULL) return;

    int fd;
    memcpy(&fd, handle, sizeof(fd));
    if (fd < 0) return;

    GED_SYS_CLOSE(fd);
    free(handle);
}

void ged_fr_swd_mark_frame(int from, int pid, void *queue, void *frame) {
    (void)from;
    (void)pid;
    (void)queue;
    (void)frame;
}

void ged_fr_swd_frame_destroy(void) {
}

#ifdef GED_HOST_TEST
void ged_host_reset_bridge_fd(void) {
    atomic_store_explicit(&g_ged_bridge_fd, -1, memory_order_release);
}
#endif
