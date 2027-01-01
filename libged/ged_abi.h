/* SPDX-FileCopyrightText: 2026 The LineageOS Project */
/* SPDX-License-Identifier: Apache-2.0 */

#ifndef MINDONE_GED_ABI_H
#define MINDONE_GED_ABI_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define GED_DEVICE_PATH "/proc/ged"

#define GED_IOC_DIR_READ 2u
#define GED_IOC_DIR_WRITE 1u
#define GED_IOC_NRBITS 8u
#define GED_IOC_TYPEBITS 8u
#define GED_IOC_SIZEBITS 14u
#define GED_IOC_NRSHIFT 0u
#define GED_IOC_TYPESHIFT (GED_IOC_NRSHIFT + GED_IOC_NRBITS)
#define GED_IOC_SIZESHIFT (GED_IOC_TYPESHIFT + GED_IOC_TYPEBITS)
#define GED_IOC_DIRSHIFT (GED_IOC_SIZESHIFT + GED_IOC_SIZEBITS)
#define GED_IOC_MAGIC 'g'

#define GED_IOC(dir, type, nr, size)                                           \
    ((unsigned int)(((unsigned int)(dir) << GED_IOC_DIRSHIFT) |                \
                    ((unsigned int)(type) << GED_IOC_TYPESHIFT) |              \
                    ((unsigned int)(nr) << GED_IOC_NRSHIFT) |                  \
                    ((unsigned int)(size) << GED_IOC_SIZESHIFT)))

#define GED_IOWR(nr)                                                           \
    GED_IOC(GED_IOC_DIR_READ | GED_IOC_DIR_WRITE, GED_IOC_MAGIC, (nr),         \
            sizeof(struct GED_BRIDGE_PACKAGE))

#define GED_BRIDGE_COMMAND_GE_ALLOC 100
#define GED_BRIDGE_COMMAND_GE_GET 101
#define GED_BRIDGE_COMMAND_GE_SET 102
#define GED_BRIDGE_COMMAND_GE_INFO 105
#define GED_BRIDGE_COMMAND_DMABUF_SET_NAME 107

#define GED_OK 0
#define GED_ERROR_FAIL 1

#define GED_MAX_BRIDGE_BUFFER 16384
#define GED_DMABUF_NAME_LEN 48
#define GED_GE_QUERY_UNIQUE_ID 0
#define GE_ALLOC_STRUCT_NUM 22

struct GED_BRIDGE_PACKAGE {
    uint32_t ui32FunctionID;
    int32_t i32Size;
    void *pvParamIn;
    int32_t i32InBufferSize;
    void *pvParamOut;
    int32_t i32OutBufferSize;
};

struct GED_BRIDGE_IN_GE_ALLOC {
    int32_t region_num;
    uint32_t region_sizes[];
};

struct GED_BRIDGE_OUT_GE_ALLOC {
    int32_t ge_fd;
    int32_t eError;
};

struct GED_BRIDGE_IN_GE_GET {
    int32_t ge_fd;
    int32_t region_id;
    int32_t uint32_offset;
    int32_t uint32_size;
};

struct GED_BRIDGE_OUT_GE_GET {
    int32_t eError;
    uint32_t data[];
};

struct GED_BRIDGE_IN_GE_SET {
    int32_t ge_fd;
    int32_t region_id;
    int32_t uint32_offset;
    int32_t uint32_size;
    uint32_t data[];
};

struct GED_BRIDGE_OUT_GE_SET {
    int32_t eError;
};

struct GED_BRIDGE_IN_GE_INFO {
    int32_t ge_fd;
};

struct GED_BRIDGE_OUT_GE_INFO {
    uint64_t unique_id;
    int32_t eError;
    int32_t reserved;
};

struct GED_BRIDGE_IN_DMABUF_SET_NAME {
    int32_t share_fd;
    char name[GED_DMABUF_NAME_LEN];
};

struct GED_BRIDGE_OUT_DMABUF_SET_NAME {
    int32_t eError;
};

#define GED_BRIDGE_IO_GE_ALLOC GED_IOWR(GED_BRIDGE_COMMAND_GE_ALLOC)
#define GED_BRIDGE_IO_GE_GET GED_IOWR(GED_BRIDGE_COMMAND_GE_GET)
#define GED_BRIDGE_IO_GE_SET GED_IOWR(GED_BRIDGE_COMMAND_GE_SET)
#define GED_BRIDGE_IO_GE_INFO GED_IOWR(GED_BRIDGE_COMMAND_GE_INFO)
#define GED_BRIDGE_IO_DMABUF_SET_NAME                                          \
    GED_IOWR(GED_BRIDGE_COMMAND_DMABUF_SET_NAME)

_Static_assert(sizeof(struct GED_BRIDGE_PACKAGE) == 40,
               "GED_BRIDGE_PACKAGE must be 40 bytes on LP64");
_Static_assert(sizeof(struct GED_BRIDGE_IN_DMABUF_SET_NAME) == 52,
               "GED_BRIDGE_IN_DMABUF_SET_NAME must be 52 bytes");
_Static_assert(sizeof(struct GED_BRIDGE_OUT_GE_INFO) == 16,
               "GED_BRIDGE_OUT_GE_INFO must be 16 bytes");
_Static_assert(sizeof(struct GED_BRIDGE_IN_GE_ALLOC) == 4,
               "GED_BRIDGE_IN_GE_ALLOC header must be 4 bytes");
_Static_assert(sizeof(struct GED_BRIDGE_OUT_GE_ALLOC) == 8,
               "GED_BRIDGE_OUT_GE_ALLOC must be 8 bytes");
_Static_assert(sizeof(struct GED_BRIDGE_IN_GE_GET) == 16,
               "GED_BRIDGE_IN_GE_GET must be 16 bytes");
_Static_assert(sizeof(struct GED_BRIDGE_OUT_GE_GET) == 4,
               "GED_BRIDGE_OUT_GE_GET header must be 4 bytes");
_Static_assert(sizeof(struct GED_BRIDGE_IN_GE_SET) == 16,
               "GED_BRIDGE_IN_GE_SET header must be 16 bytes");
_Static_assert(sizeof(struct GED_BRIDGE_OUT_GE_SET) == 4,
               "GED_BRIDGE_OUT_GE_SET must be 4 bytes");
_Static_assert(sizeof(struct GED_BRIDGE_IN_GE_INFO) == 4,
               "GED_BRIDGE_IN_GE_INFO must be 4 bytes");
_Static_assert(GED_BRIDGE_IO_GE_ALLOC == 0xc0286764u,
               "GED_BRIDGE_IO_GE_ALLOC must be 0xc0286764");
_Static_assert(GED_BRIDGE_IO_GE_GET == 0xc0286765u,
               "GED_BRIDGE_IO_GE_GET must be 0xc0286765");
_Static_assert(GED_BRIDGE_IO_GE_SET == 0xc0286766u,
               "GED_BRIDGE_IO_GE_SET must be 0xc0286766");
_Static_assert(GED_BRIDGE_IO_GE_INFO == 0xc0286769u,
               "GED_BRIDGE_IO_GE_INFO must be 0xc0286769");
_Static_assert(GED_BRIDGE_IO_DMABUF_SET_NAME == 0xc028676bu,
               "GED_BRIDGE_IO_DMABUF_SET_NAME must be 0xc028676b");

#define GED_EXPORT __attribute__((visibility("default")))

GED_EXPORT int ged_ge_alloc(int region_num, uint32_t *region_sizes);
GED_EXPORT int ged_ge_get(int ge_fd, int region_id, int uint32_offset,
                          int uint32_size, uint32_t *output_data);
GED_EXPORT int ged_ge_set(int ge_fd, int region_id, int uint32_offset,
                          int uint32_size, uint32_t *input_data);
GED_EXPORT int ged_ge_query(int ge_fd, int query_type, void *out);
GED_EXPORT int ged_dmabuf_set_name(int32_t share_fd, const char *name);
GED_EXPORT void ged_log_disconnect(void *hLogBuf);
GED_EXPORT void ged_fr_swd_mark_frame(int from, int pid, void *queue,
                                      void *frame);
GED_EXPORT void ged_fr_swd_frame_destroy(void);

#ifdef __cplusplus
}
#endif

#endif
