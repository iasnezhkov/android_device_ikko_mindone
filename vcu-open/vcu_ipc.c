/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (C) 2026 iKKO MindOne Open VCU Project */

#define _GNU_SOURCE

#include "vcu_ipc.h"

#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <poll.h>
#include <stdarg.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <time.h>
#include <unistd.h>

#ifdef __linux__
#include <sys/prctl.h>
#endif

#ifdef __ANDROID__
#include <android/log.h>
#endif

#define VCU_LOG_TAG "v3avpud_open"
#define LIBVPUD_SO_PATH "/vendor/lib64/libvpudv3a_vcodec.so"
#define LIBVPUD_VENC_INST_STRIDE 3192U
#define LIBVPUD_VDEC_INST_STRIDE 0x1488U
#define LIBVPUD_VDEC_INST_COUNT 32U
#define LIBVPUD_VDEC_FREE_FLAG_OFF 0x1360U
#define VCU_WAITISR_TIMEOUT_SENTINEL 0x5A5A5A5AU
#define VCU_CAP_COMMON_SIZE 64U

static atomic_int g_vcu_wake_wr_fd = -1;

static size_t vcu_page_size(void) {
    static atomic_size_t cached_pgsz = 0U;
    size_t sz = atomic_load_explicit(&cached_pgsz, memory_order_relaxed);

    if (sz == 0U) {
        long sys_sz = sysconf(_SC_PAGESIZE);
        sz = (sys_sz > 0L) ? (size_t)sys_sz : 4096U;
        atomic_store_explicit(&cached_pgsz, sz, memory_order_relaxed);
    }
    return sz;
}

static void vcu_write_wake_fd(int fd) {
    if (fd >= 0) {
        int saved_errno = errno;
        uint8_t byte = 1U;
        ssize_t wr = write(fd, &byte, sizeof(byte));
        (void)wr;
        errno = saved_errno;
    }
}

void vcu_service_notify_stop(void) {
    int fd = atomic_load_explicit(&g_vcu_wake_wr_fd, memory_order_acquire);
    vcu_write_wake_fd(fd);
}

void vcu_log_msg(int level, int max_level, const char *fmt, ...) {
    va_list ap;

    if (level > max_level) {
        return;
    }

    va_start(ap, fmt);
#ifdef __ANDROID__
    int prio = (level <= 0) ? ANDROID_LOG_ERROR :
               (level == 1) ? ANDROID_LOG_WARN :
               (level == 2) ? ANDROID_LOG_INFO : ANDROID_LOG_DEBUG;
    __android_log_vprint(prio, VCU_LOG_TAG, fmt, ap);
#else
    fprintf(stderr, "[%s] ", VCU_LOG_TAG);
    vfprintf(stderr, fmt, ap);
    fprintf(stderr, "\n");
#endif
    va_end(ap);
}

static int vcu_ioctl_retry(int fd, unsigned long req, void *arg) {
    int rc;
    do {
        rc = ioctl(fd, req, arg);
    } while (rc < 0 && errno == EINTR);
    return rc;
}

static int select_vcu_fd_for_ipi(const struct vcu_service *svc, int32_t ipi_id) {
    if (!svc) {
        return -1;
    }
    if (ipi_id == IPI_VCU_INIT) {
        return svc->vcu_fd_init;
    }
    if (ipi_id == IPI_VENC_COMMON) {
        return svc->vcu_fd_venc;
    }
    if (ipi_id == IPI_VDEC_COMMON || ipi_id == IPI_VDEC_RESOURCE) {
        return svc->vcu_fd_vdec;
    }
    return -1;
}

static int real_transport_send(void *ctx, struct share_obj *obj) {
    struct vcu_service *svc = (struct vcu_service *)ctx;
    int fd;

    if (!svc || !obj) {
        return -EINVAL;
    }
    fd = select_vcu_fd_for_ipi(svc, obj->id);
    if (fd < 0) {
        return -EBADF;
    }
    if (vcu_ioctl_retry(fd, VCU_SET_OBJECT, obj) < 0) {
        return -errno;
    }
    return 0;
}

static int real_transport_get(void *ctx, struct share_obj *obj) {
    struct vcu_service *svc = (struct vcu_service *)ctx;
    int fd;

    if (!svc || !obj) {
        return -EINVAL;
    }
    fd = select_vcu_fd_for_ipi(svc, obj->id);
    if (fd < 0) {
        return -EBADF;
    }
    if (ioctl(fd, VCU_GET_OBJECT, obj) < 0) {
        return -errno;
    }
    return 0;
}

static int send_venc_msg(struct vcu_service *svc, void *msg, uint32_t len) {
    struct share_obj obj;
    int rc;

    if (!svc || !svc->transport.send_obj || !msg || len == 0U || len > SHARE_BUF_SIZE) {
        return -EINVAL;
    }

    memset(&obj, 0, sizeof(obj));
    obj.id = IPI_VENC_COMMON;
    obj.len = len;
    memcpy(obj.share_buf, msg, len);

    rc = svc->transport.send_obj(svc->transport.ctx, &obj);
    if (rc != 0) {
        return rc;
    }
    memcpy(msg, obj.share_buf, len);
    return 0;
}

static int send_vdec_msg(void *ctx, void *msg, uint32_t len) {
    struct vcu_service *svc = (struct vcu_service *)ctx;
    struct share_obj obj;
    int rc;

    if (!svc || !svc->transport.send_obj || !msg || len == 0U || len > SHARE_BUF_SIZE) {
        return -EINVAL;
    }

    memset(&obj, 0, sizeof(obj));
    obj.id = IPI_VDEC_COMMON;
    obj.len = len;
    memcpy(obj.share_buf, msg, len);

    rc = svc->transport.send_obj(svc->transport.ctx, &obj);
    if (rc != 0) {
        return rc;
    }
    memcpy(msg, obj.share_buf, len);
    return 0;
}

static void real_vdec_reg_write(void *ctx, uint32_t offset, uint32_t value) {
    struct vcu_service *svc = (struct vcu_service *)ctx;
    if (!svc || !svc->mmio_vdec_base ||
        offset > (MTK_VDEC_HW_REG_SIZE - 4U) || (offset & 3U) != 0U ||
        offset == VDEC_REG_MISC_IRQ_CLR) {
        return;
    }
    *(volatile uint32_t *)((uint8_t *)svc->mmio_vdec_base + offset) = value;
    vdec_hw_wc_barrier();
}

static uint32_t real_vdec_reg_read(void *ctx, uint32_t offset) {
    struct vcu_service *svc = (struct vcu_service *)ctx;
    if (!svc || !svc->mmio_vdec_base ||
        offset > (MTK_VDEC_HW_REG_SIZE - 4U) || (offset & 3U) != 0U) {
        return 0U;
    }
    return *(volatile uint32_t *)((uint8_t *)svc->mmio_vdec_base + offset);
}

static int real_vdec_lock_core(void *ctx, uint64_t ap_inst_addr, uint32_t ctx_id) {
    struct vdec_vcu_ipi_ack msg;
    int rc;

    memset(&msg, 0, sizeof(msg));
    msg.msg_id = VCU_IPIMSG_DEC_LOCK_CORE;
    msg.ctx_id = ctx_id;
    msg.ap_inst_addr = ap_inst_addr;
    msg.status = 0;
    msg.payload = 0ULL;

    rc = send_vdec_msg(ctx, &msg, (uint32_t)sizeof(msg));
    if (rc != 0) {
        return rc;
    }
    return (msg.status == 0) ? 0 : -EIO;
}

static int real_vdec_unlock_core(void *ctx, uint64_t ap_inst_addr, uint32_t ctx_id) {
    struct vdec_vcu_ipi_ack msg;
    int rc;

    memset(&msg, 0, sizeof(msg));
    msg.msg_id = VCU_IPIMSG_DEC_UNLOCK_CORE;
    msg.ctx_id = ctx_id;
    msg.ap_inst_addr = ap_inst_addr;
    msg.status = 0;
    msg.payload = 0ULL;

    rc = send_vdec_msg(ctx, &msg, (uint32_t)sizeof(msg));
    if (rc != 0) {
        return rc;
    }
    return (msg.status == 0) ? 0 : -EIO;
}

static int real_vdec_wait_isr(void *ctx, uint64_t ap_inst_addr, uint32_t ctx_id,
                              uint32_t hw_id, int32_t *out_status) {
    struct vdec_vcu_ipi_ack msg;
    int rc;

    memset(&msg, 0, sizeof(msg));
    msg.msg_id = VCU_IPIMSG_DEC_WAITISR;
    msg.ctx_id = ctx_id;
    msg.ap_inst_addr = ap_inst_addr;
    msg.status = (int32_t)hw_id;

    vdec_hw_wc_barrier();
    rc = send_vdec_msg(ctx, &msg, (uint32_t)sizeof(msg));
    if (rc != 0) {
        return rc;
    }
    if (out_status) {
        *out_status = msg.status;
    }
    return 0;
}

static int real_vdec_check_codec_id(void *ctx, uint64_t ap_inst_addr, uint32_t ctx_id,
                                    int32_t codec_id, int32_t svp_mode) {
    struct vdec_vcu_ipi_ack msg;
    int rc;

    memset(&msg, 0, sizeof(msg));
    msg.msg_id = VCU_IPIMSG_DEC_CHECK_CODEC_ID;
    msg.ctx_id = ctx_id;
    msg.ap_inst_addr = ap_inst_addr;
    msg.id = codec_id;
    msg.status = svp_mode;

    rc = send_vdec_msg(ctx, &msg, (uint32_t)sizeof(msg));
    if (rc != 0) {
        return rc;
    }
    return (msg.status == 0) ? 0 : -ENOENT;
}

static void *real_vdec_map_iova(void *ctx, uint64_t iova, uint32_t size, bool cacheable) {
    struct vcu_service *svc = (struct vcu_service *)ctx;
    size_t page_sz;
    uint64_t page_mask;
    uint64_t aligned_iova;
    uint64_t page_off;
    size_t map_len;
    void *mapped;

    if (!svc || svc->vcu_fd_vdec < 0 || iova == 0ULL || size == 0U) {
        return NULL;
    }

    page_sz = vcu_page_size();
    page_mask = (uint64_t)page_sz - 1ULL;
    aligned_iova = iova & ~page_mask;
    page_off = iova & page_mask;
    map_len = (size_t)size + (size_t)page_off;

    pthread_mutex_lock(&svc->mmap_lock);
    if (aligned_iova < MAP_SHMEM_MM_BASE) {
        uint64_t base_off = cacheable ? MAP_SHMEM_MM_CACHEABLE_BASE : MAP_SHMEM_MM_BASE;
        mapped = mmap(NULL, map_len, PROT_READ | PROT_WRITE, MAP_SHARED,
                      svc->vcu_fd_vdec, (off_t)(aligned_iova + base_off));
    } else {
        struct map_obj mobj;
        memset(&mobj, 0, sizeof(mobj));
        mobj.map_type = cacheable ? MAP_TYPE_SHMEM_MM_CACHEABLE : MAP_TYPE_SHMEM_MM;
        if (vcu_ioctl_retry(svc->vcu_fd_vdec, VCU_SET_MMAP_TYPE, &mobj) < 0) {
            pthread_mutex_unlock(&svc->mmap_lock);
            return NULL;
        }
        mapped = mmap(NULL, map_len, PROT_READ | PROT_WRITE, MAP_SHARED,
                      svc->vcu_fd_vdec, (off_t)aligned_iova);
        mobj.map_type = MAP_TYPE_SHMEM_NONE;
        (void)vcu_ioctl_retry(svc->vcu_fd_vdec, VCU_SET_MMAP_TYPE, &mobj);
    }
    pthread_mutex_unlock(&svc->mmap_lock);

    if (mapped == MAP_FAILED) {
        return NULL;
    }
    return (uint8_t *)mapped + page_off;
}

static void real_vdec_unmap_iova(void *ctx, void *va, uint32_t size) {
    size_t page_sz;
    uintptr_t addr;
    uintptr_t aligned;
    uintptr_t off;

    (void)ctx;
    if (!va || size == 0U) {
        return;
    }
    page_sz = vcu_page_size();
    addr = (uintptr_t)va;
    aligned = addr & ~((uintptr_t)page_sz - 1U);
    off = addr - aligned;
    (void)munmap((void *)aligned, (size_t)size + (size_t)off);
}

static int real_vdec_alloc_mva(void *ctx, uint32_t size, bool map_cpu, bool cacheable,
                               struct vdec_mva_buf *out) {
    struct vcu_service *svc = (struct vcu_service *)ctx;
    struct mem_obj mem;
    size_t page_sz;
    uint64_t aligned64;
    uint32_t aligned_len;

    if (!svc || svc->vcu_fd_vdec < 0 || !out || size == 0U) {
        return -EINVAL;
    }

    page_sz = vcu_page_size();
    aligned64 = ((uint64_t)size + (uint64_t)page_sz - 1ULL) &
                ~((uint64_t)page_sz - 1ULL);
    if (aligned64 == 0ULL || aligned64 > (uint64_t)UINT32_MAX) {
        return -EINVAL;
    }
    aligned_len = (uint32_t)aligned64;

    memset(&mem, 0, sizeof(mem));
    mem.len = aligned_len;
    if (vcu_ioctl_retry(svc->vcu_fd_vdec, VCU_MVA_ALLOCATION, &mem) < 0) {
        return -errno;
    }

    memset(out, 0, sizeof(*out));
    out->iova = mem.iova;
    out->va_id = mem.va;
    out->size = aligned_len;
    out->cacheable = cacheable;

    if (map_cpu) {
        out->cpu_va = real_vdec_map_iova(ctx, out->iova, aligned_len, cacheable);
        if (!out->cpu_va) {
            (void)vcu_ioctl_retry(svc->vcu_fd_vdec, VCU_MVA_FREE, &mem);
            memset(out, 0, sizeof(*out));
            return -ENOMEM;
        }
    }
    return 0;
}

static void real_vdec_free_mva(void *ctx, struct vdec_mva_buf *buf) {
    struct vcu_service *svc = (struct vcu_service *)ctx;
    struct mem_obj mem;

    if (!svc || svc->vcu_fd_vdec < 0 || !buf || buf->iova == 0ULL) {
        return;
    }
    if (buf->cpu_va) {
        real_vdec_unmap_iova(ctx, buf->cpu_va, buf->size);
    }
    memset(&mem, 0, sizeof(mem));
    mem.iova = buf->iova;
    mem.va = buf->va_id;
    mem.len = buf->size;
    (void)vcu_ioctl_retry(svc->vcu_fd_vdec, VCU_MVA_FREE, &mem);
    memset(buf, 0, sizeof(*buf));
}

static int real_vdec_cache_flush(void *ctx, uint64_t iova, uint32_t size) {
    struct vcu_service *svc = (struct vcu_service *)ctx;
    struct mem_obj mem;

    if (!svc || svc->vcu_fd_vdec < 0 || iova == 0ULL || size == 0U) {
        return -EINVAL;
    }
    memset(&mem, 0, sizeof(mem));
    mem.iova = iova;
    mem.len = size;
    if (vcu_ioctl_retry(svc->vcu_fd_vdec, VCU_CACHE_FLUSH_BUFF, &mem) < 0) {
        return -errno;
    }
    return 0;
}

static int real_vdec_cache_invalidate(void *ctx, uint64_t iova, uint32_t size) {
    struct vcu_service *svc = (struct vcu_service *)ctx;
    struct mem_obj mem;

    if (!svc || svc->vcu_fd_vdec < 0 || iova == 0ULL || size == 0U) {
        return -EINVAL;
    }
    memset(&mem, 0, sizeof(mem));
    mem.iova = iova;
    mem.len = size;
    if (vcu_ioctl_retry(svc->vcu_fd_vdec, VCU_CACHE_INVALIDATE_BUFF, &mem) < 0) {
        return -errno;
    }
    return 0;
}

static int real_hw_power_on(void *ctx, uint64_t ap_inst_addr, uint32_t ctx_id, uint32_t core_id) {
    struct vcu_service *svc = (struct vcu_service *)ctx;
    struct venc_vcu_ipi_msg_common msg;
    int rc;

    if (core_id >= 2U) {
        return -EINVAL;
    }
    memset(&msg, 0, sizeof(msg));
    msg.msg_id = VCU_IPIMSG_ENC_POWER_ON;
    msg.ctx_id = ctx_id;
    msg.ap_inst_addr = ap_inst_addr;
    msg.status = (int32_t)core_id;

    rc = send_venc_msg(svc, &msg, (uint32_t)sizeof(msg));
    if (rc != 0) {
        return rc;
    }
    return (msg.status == VENC_IPI_MSG_STATUS_OK) ? 0 : -EIO;
}

static int real_hw_power_off(void *ctx, uint64_t ap_inst_addr, uint32_t ctx_id, uint32_t core_id) {
    struct vcu_service *svc = (struct vcu_service *)ctx;
    struct venc_vcu_ipi_msg_common msg;
    int rc;

    if (core_id >= 2U) {
        return -EINVAL;
    }
    memset(&msg, 0, sizeof(msg));
    msg.msg_id = VCU_IPIMSG_ENC_POWER_OFF;
    msg.ctx_id = ctx_id;
    msg.ap_inst_addr = ap_inst_addr;
    msg.status = (int32_t)core_id;

    rc = send_venc_msg(svc, &msg, (uint32_t)sizeof(msg));
    if (rc != 0) {
        return rc;
    }
    return (msg.status == VENC_IPI_MSG_STATUS_OK) ? 0 : -EIO;
}

static void real_hw_reg_write(void *ctx, uint32_t offset, uint32_t value) {
    struct vcu_service *svc = (struct vcu_service *)ctx;
    if (!svc || !svc->mmio_venc_base || offset > (MTK_VENC_HW_REG_SIZE - 4U) || (offset & 3U) != 0U) {
        return;
    }
    *(volatile uint32_t *)((uint8_t *)svc->mmio_venc_base + offset) = value;
}

static uint32_t real_hw_reg_read(void *ctx, uint32_t offset) {
    struct vcu_service *svc = (struct vcu_service *)ctx;
    if (!svc || !svc->mmio_venc_base || offset > (MTK_VENC_HW_REG_SIZE - 4U) || (offset & 3U) != 0U) {
        return 0U;
    }
    return *(volatile uint32_t *)((uint8_t *)svc->mmio_venc_base + offset);
}

static int real_hw_wait_isr(void *ctx, uint64_t ap_inst_addr, uint32_t ctx_id,
                            uint32_t core_id, uint32_t *out_irq_status, uint32_t *out_timeout) {
    struct vcu_service *svc = (struct vcu_service *)ctx;
    struct venc_vcu_ipi_msg_waitisr msg;
    int rc;

    if (core_id >= 2U) {
        return -EINVAL;
    }
    memset(&msg, 0, sizeof(msg));
    msg.msg_id = VCU_IPIMSG_ENC_WAIT_ISR;
    msg.ctx_id = ctx_id;
    msg.ap_inst_addr = ap_inst_addr;
    msg.status = (int32_t)core_id;
    msg.timeout = VCU_WAITISR_TIMEOUT_SENTINEL;

    rc = send_venc_msg(svc, &msg, (uint32_t)sizeof(msg));
    if (rc != 0) {
        return rc;
    }
    if (msg.timeout != 0U && msg.timeout != 1U) {
        vcu_log_msg(0, svc ? svc->log_level : 0,
                    "WAIT_ISR sentinel untouched (timeout=0x%x): possible daemon_pid mismatch",
                    msg.timeout);
        return -EPROTO;
    }
    if (out_irq_status) {
        *out_irq_status = msg.irq_status;
    }
    if (out_timeout) {
        *out_timeout = msg.timeout;
    }
    return 0;
}

static int real_hw_gce_flush_and_wait(void *ctx, uint64_t gce_handle, uint32_t flush_order,
                                      const struct gce_cmds *cmds, uint32_t core_id) {
    struct vcu_service *svc = (struct vcu_service *)ctx;
    struct gce_cmdq_obj flush_obj;
    struct gce_obj wait_obj;
    int rc;

    if (!svc || svc->vcu_fd_venc < 0 || !cmds || gce_handle == 0ULL) {
        return -EINVAL;
    }

    pthread_mutex_lock(&svc->gce_lock);

    memset(&flush_obj, 0, sizeof(flush_obj));
    flush_obj.cmds_user_ptr = (uint64_t)(uintptr_t)cmds;
    flush_obj.gce_handle = gce_handle;
    flush_obj.flush_order = flush_order;
    flush_obj.codec_type = VCU_VENC;
    flush_obj.core_id = core_id;
    flush_obj.secure = 0U;

    rc = vcu_ioctl_retry(svc->vcu_fd_venc, VCU_GCE_SET_CMD_FLUSH, &flush_obj);
    if (rc < 0) {
        rc = -errno;
        pthread_mutex_unlock(&svc->gce_lock);
        return rc;
    }

    memset(&wait_obj, 0, sizeof(wait_obj));
    wait_obj.gce_handle = gce_handle;
    wait_obj.flush_order = flush_order;
    wait_obj.codec_type = VCU_VENC;

    rc = vcu_ioctl_retry(svc->vcu_fd_venc, VCU_GCE_WAIT_CALLBACK, &wait_obj);
    if (rc < 0) {
        rc = -errno;
    }
    pthread_mutex_unlock(&svc->gce_lock);
    return rc;
}

static void *real_hw_map_io_iova(void *ctx, uint64_t iova, uint32_t size, bool cacheable) {
    struct vcu_service *svc = (struct vcu_service *)ctx;
    size_t page_sz;
    uint64_t page_mask;
    uint64_t aligned_iova;
    uint64_t page_off;
    size_t map_len;
    void *mapped;

    if (!svc || svc->vcu_fd_venc < 0 || iova == 0ULL || size == 0U) {
        return NULL;
    }

    page_sz = vcu_page_size();
    page_mask = (uint64_t)page_sz - 1ULL;
    aligned_iova = iova & ~page_mask;
    page_off = iova & page_mask;
    map_len = (size_t)size + (size_t)page_off;

    pthread_mutex_lock(&svc->mmap_lock);
    if (aligned_iova < MAP_SHMEM_MM_BASE) {
        uint64_t base_off = cacheable ? MAP_SHMEM_MM_CACHEABLE_BASE : MAP_SHMEM_MM_BASE;
        mapped = mmap(NULL, map_len, PROT_READ | PROT_WRITE, MAP_SHARED,
                      svc->vcu_fd_venc, (off_t)(aligned_iova + base_off));
    } else {
        struct map_obj mobj;
        memset(&mobj, 0, sizeof(mobj));
        mobj.map_type = cacheable ? MAP_TYPE_SHMEM_MM_CACHEABLE : MAP_TYPE_SHMEM_MM;
        if (vcu_ioctl_retry(svc->vcu_fd_venc, VCU_SET_MMAP_TYPE, &mobj) < 0) {
            pthread_mutex_unlock(&svc->mmap_lock);
            return NULL;
        }
        mapped = mmap(NULL, map_len, PROT_READ | PROT_WRITE, MAP_SHARED,
                      svc->vcu_fd_venc, (off_t)aligned_iova);
        mobj.map_type = MAP_TYPE_SHMEM_NONE;
        if (vcu_ioctl_retry(svc->vcu_fd_venc, VCU_SET_MMAP_TYPE, &mobj) < 0) {
            vcu_log_msg(0, svc->log_level, "VCU_SET_MMAP_TYPE(NONE) reset failed errno=%d", errno);
        }
    }
    pthread_mutex_unlock(&svc->mmap_lock);

    if (mapped == MAP_FAILED) {
        return NULL;
    }
    return (uint8_t *)mapped + page_off;
}

static void real_hw_unmap_io_iova(void *ctx, void *va, uint32_t size) {
    size_t page_sz;
    uintptr_t addr;
    uintptr_t aligned;
    uintptr_t off;

    (void)ctx;
    if (!va || size == 0U) {
        return;
    }
    page_sz = vcu_page_size();
    addr = (uintptr_t)va;
    aligned = addr & ~((uintptr_t)page_sz - 1U);
    off = addr - aligned;
    (void)munmap((void *)aligned, (size_t)size + (size_t)off);
}

static int real_hw_alloc_mva(void *ctx, uint32_t size, bool map_cpu, struct venc_mva_buf *out) {
    struct vcu_service *svc = (struct vcu_service *)ctx;
    struct mem_obj mem;
    size_t page_sz;
    uint64_t aligned64;
    uint32_t aligned_len;

    if (!svc || svc->vcu_fd_venc < 0 || !out || size == 0U) {
        return -EINVAL;
    }

    page_sz = vcu_page_size();
    aligned64 = ((uint64_t)size + (uint64_t)page_sz - 1ULL) &
                ~((uint64_t)page_sz - 1ULL);
    if (aligned64 == 0ULL || aligned64 > (uint64_t)UINT32_MAX) {
        return -EINVAL;
    }
    aligned_len = (uint32_t)aligned64;

    memset(&mem, 0, sizeof(mem));
    mem.len = aligned_len;
    if (vcu_ioctl_retry(svc->vcu_fd_venc, VCU_MVA_ALLOCATION, &mem) < 0) {
        return -errno;
    }

    memset(out, 0, sizeof(*out));
    out->iova = mem.iova;
    out->va_id = mem.va;
    out->size = aligned_len;

    if (map_cpu) {
        out->cpu_va = real_hw_map_io_iova(ctx, out->iova, aligned_len, true);
        if (!out->cpu_va) {
            (void)vcu_ioctl_retry(svc->vcu_fd_venc, VCU_MVA_FREE, &mem);
            memset(out, 0, sizeof(*out));
            return -ENOMEM;
        }
    }
    return 0;
}

static void real_hw_free_mva(void *ctx, struct venc_mva_buf *buf) {
    struct vcu_service *svc = (struct vcu_service *)ctx;
    struct mem_obj mem;

    if (!svc || svc->vcu_fd_venc < 0 || !buf || buf->iova == 0ULL) {
        return;
    }
    if (buf->cpu_va) {
        real_hw_unmap_io_iova(ctx, buf->cpu_va, buf->size);
    }
    memset(&mem, 0, sizeof(mem));
    mem.iova = buf->iova;
    mem.va = buf->va_id;
    mem.len = buf->size;
    (void)vcu_ioctl_retry(svc->vcu_fd_venc, VCU_MVA_FREE, &mem);
    memset(buf, 0, sizeof(*buf));
}

static int real_hw_alloc_pa_page(void *ctx, struct venc_pa_buf *out) {
    struct vcu_service *svc = (struct vcu_service *)ctx;
    struct mem_obj mem;
    size_t page_sz;
    void *mapped;

    if (!svc || svc->vcu_fd_venc < 0 || !out) {
        return -EINVAL;
    }

    page_sz = vcu_page_size();

    pthread_mutex_lock(&svc->mmap_lock);
    memset(&mem, 0, sizeof(mem));
    mem.len = (uint32_t)page_sz;
    if (vcu_ioctl_retry(svc->vcu_fd_venc, VCU_PA_ALLOCATION, &mem) < 0) {
        int err = errno;
        pthread_mutex_unlock(&svc->mmap_lock);
        return -err;
    }

    mapped = mmap(NULL, (size_t)page_sz, PROT_READ | PROT_WRITE, MAP_SHARED,
                  svc->vcu_fd_venc, (off_t)mem.pa);
    if (mapped == MAP_FAILED) {
        (void)vcu_ioctl_retry(svc->vcu_fd_venc, VCU_PA_FREE, &mem);
        pthread_mutex_unlock(&svc->mmap_lock);
        return -ENOMEM;
    }
    pthread_mutex_unlock(&svc->mmap_lock);

    out->pa = mem.pa;
    out->va_id = mem.va;
    out->cpu_va = mapped;
    out->size = (uint32_t)page_sz;
    return 0;
}

static void real_hw_free_pa_page(void *ctx, struct venc_pa_buf *buf) {
    struct vcu_service *svc = (struct vcu_service *)ctx;
    struct mem_obj mem;

    if (!svc || svc->vcu_fd_venc < 0 || !buf || buf->pa == 0ULL) {
        return;
    }
    if (buf->cpu_va) {
        (void)munmap(buf->cpu_va, buf->size);
    }
    memset(&mem, 0, sizeof(mem));
    mem.pa = buf->pa;
    mem.va = buf->va_id;
    mem.len = buf->size;
    (void)vcu_ioctl_retry(svc->vcu_fd_venc, VCU_PA_FREE, &mem);
    memset(buf, 0, sizeof(*buf));
}

static int real_hw_cache_flush(void *ctx, uint64_t iova, uint32_t size) {
    struct vcu_service *svc = (struct vcu_service *)ctx;
    struct mem_obj mem;

    if (!svc || svc->vcu_fd_venc < 0 || iova == 0ULL || size == 0U) {
        return -EINVAL;
    }
    memset(&mem, 0, sizeof(mem));
    mem.iova = iova;
    mem.len = size;
    if (vcu_ioctl_retry(svc->vcu_fd_venc, VCU_CACHE_FLUSH_BUFF, &mem) < 0) {
        return -errno;
    }
    return 0;
}

static int real_hw_cache_invalidate(void *ctx, uint64_t iova, uint32_t size) {
    struct vcu_service *svc = (struct vcu_service *)ctx;
    struct mem_obj mem;

    if (!svc || svc->vcu_fd_venc < 0 || iova == 0ULL || size == 0U) {
        return -EINVAL;
    }
    memset(&mem, 0, sizeof(mem));
    mem.iova = iova;
    mem.len = size;
    if (vcu_ioctl_retry(svc->vcu_fd_venc, VCU_CACHE_INVALIDATE_BUFF, &mem) < 0) {
        return -errno;
    }
    return 0;
}

static int real_hw_get_next_bs_buf(void *ctx, uint64_t ap_inst_addr, uint32_t ctx_id,
                                   uint64_t *out_bs_dma, uint32_t *out_bs_size) {
    struct vcu_service *svc = (struct vcu_service *)ctx;
    struct venc_vcu_ipi_msg_get_bs msg;
    int rc;

    memset(&msg, 0, sizeof(msg));
    msg.msg_id = VCU_IPIMSG_ENC_GET_BS_BUFFER;
    msg.ctx_id = ctx_id;
    msg.ap_inst_addr = ap_inst_addr;
    msg.status = INT32_MIN;
    msg.bs_fd = -1;

    rc = send_venc_msg(svc, &msg, (uint32_t)sizeof(msg));
    if (rc != 0) {
        return rc;
    }
    if (msg.status == INT32_MIN) {
        return -EPROTO;
    }
    if (msg.status != VENC_IPI_MSG_STATUS_OK || msg.bs_addr == 0ULL) {
        return -ENOSPC;
    }
    if (out_bs_dma) {
        *out_bs_dma = msg.bs_addr;
    }
    if (out_bs_size) {
        *out_bs_size = msg.bs_size;
    }
    return 0;
}

void vcu_fill_supported_formats(struct vcu_mtk_video_fmt out[MTK_MAX_ENC_CODECS_SUPPORT]) {
    static const struct vcu_mtk_video_fmt specs[] = {
        { VCU_PIX_FMT_NV12M, MTK_FMT_FRAME, 2U, 0U },
        { VCU_PIX_FMT_NV21M, MTK_FMT_FRAME, 2U, 0U },
        { VCU_PIX_FMT_YUV420M, MTK_FMT_FRAME, 3U, 0U },
        { VCU_PIX_FMT_YVU420M, MTK_FMT_FRAME, 3U, 0U },
        { VCU_PIX_FMT_YUV420, MTK_FMT_FRAME, 1U, 0U },
        { VCU_PIX_FMT_YVU420, MTK_FMT_FRAME, 1U, 0U },
        { VCU_PIX_FMT_NV12, MTK_FMT_FRAME, 1U, 0U },
        { VCU_PIX_FMT_NV21, MTK_FMT_FRAME, 1U, 0U },
        { VCU_PIX_FMT_BGR24, MTK_FMT_FRAME, 1U, 0U },
        { VCU_PIX_FMT_RGB24, MTK_FMT_FRAME, 1U, 0U },
        { VCU_PIX_FMT_ABGR32, MTK_FMT_FRAME, 1U, 0U },
        { VCU_PIX_FMT_ARGB32, MTK_FMT_FRAME, 1U, 0U },
        { VCU_PIX_FMT_BGR32, MTK_FMT_FRAME, 1U, 0U },
        { VCU_PIX_FMT_RGB32, MTK_FMT_FRAME, 1U, 0U },
        { VCU_PIX_FMT_H264, MTK_FMT_ENC, 1U, 0U },
        { VCU_PIX_FMT_H265, MTK_FMT_ENC, 1U, 0U },
        { VCU_PIX_FMT_HEIF, MTK_FMT_ENC, 1U, 0U }
    };
    memset(out, 0, sizeof(struct vcu_mtk_video_fmt) * MTK_MAX_ENC_CODECS_SUPPORT);
    memcpy(out, specs, sizeof(specs));
}

void vcu_fill_supported_framesizes(struct vcu_mtk_codec_framesizes out[MTK_MAX_ENC_CODECS_SUPPORT]) {
    uint32_t h264_profiles = (1U << VCU_V4L2_H264_PROFILE_BASELINE) |
                             (1U << VCU_V4L2_H264_PROFILE_CONSTRAINED_BASELINE) |
                             (1U << VCU_V4L2_H264_PROFILE_MAIN) |
                             (1U << VCU_V4L2_H264_PROFILE_HIGH) |
                             (1U << VCU_V4L2_H264_PROFILE_CONSTRAINED_HIGH);
    uint32_t hevc_profiles = (1U << VCU_V4L2_HEVC_PROFILE_MAIN) |
                             (1U << VCU_V4L2_HEVC_PROFILE_MAIN_STILL);

    memset(out, 0, sizeof(struct vcu_mtk_codec_framesizes) * MTK_MAX_ENC_CODECS_SUPPORT);

    out[0].fourcc = VCU_PIX_FMT_H264;
    out[0].profile = h264_profiles;
    out[0].level = VCU_V4L2_H264_LEVEL_5_1;
    out[0].stepwise.min_width = 128U;
    out[0].stepwise.max_width = 2560U;
    out[0].stepwise.step_width = 16U;
    out[0].stepwise.min_height = 128U;
    out[0].stepwise.max_height = 1440U;
    out[0].stepwise.step_height = 8U;

    out[1].fourcc = VCU_PIX_FMT_H265;
    out[1].profile = hevc_profiles;
    out[1].level = VCU_V4L2_HEVC_LEVEL_5_1;
    out[1].stepwise.min_width = 128U;
    out[1].stepwise.max_width = 2560U;
    out[1].stepwise.step_width = 16U;
    out[1].stepwise.min_height = 128U;
    out[1].stepwise.max_height = 1440U;
    out[1].stepwise.step_height = 8U;

    out[2].fourcc = VCU_PIX_FMT_HEIF;
    out[2].profile = hevc_profiles;
    out[2].level = VCU_V4L2_HEVC_LEVEL_5_1;
    out[2].stepwise.min_width = 160U;
    out[2].stepwise.max_width = 2560U;
    out[2].stepwise.step_width = 16U;
    out[2].stepwise.min_height = 128U;
    out[2].stepwise.max_height = 1440U;
    out[2].stepwise.step_height = 16U;
}

struct vcu_open_comm_arg {
    const char *path;
    const char *comm;
    pthread_mutex_t lock;
    pthread_cond_t cond;
    bool done;
    int fd;
    int err;
};

static void *vcu_open_comm_thread(void *arg) {
    struct vcu_open_comm_arg *a = (struct vcu_open_comm_arg *)arg;
    int fd;
    int err = 0;

#ifdef __linux__
    if (a->comm) {
        (void)prctl(PR_SET_NAME, a->comm, 0UL, 0UL, 0UL);
    }
#endif

    fd = open(a->path, O_RDWR | O_CLOEXEC);
    if (fd < 0) {
        err = -errno;
    }

    pthread_mutex_lock(&a->lock);
    a->fd = fd;
    a->err = err;
    a->done = true;
    pthread_cond_signal(&a->cond);
    pthread_mutex_unlock(&a->lock);
    return NULL;
}

static int open_vcu_as_comm(const char *path, const char *comm, int *out_fd) {
    struct vcu_open_comm_arg a;
    pthread_t thr;
    int rc;

    if (!path || !out_fd) {
        return -EINVAL;
    }

    memset(&a, 0, sizeof(a));
    a.path = path;
    a.comm = comm;
    a.fd = -1;
    pthread_mutex_init(&a.lock, NULL);
    pthread_cond_init(&a.cond, NULL);

    rc = pthread_create(&thr, NULL, vcu_open_comm_thread, &a);
    if (rc != 0) {
        pthread_cond_destroy(&a.cond);
        pthread_mutex_destroy(&a.lock);
        return -rc;
    }

    pthread_mutex_lock(&a.lock);
    while (!a.done) {
        pthread_cond_wait(&a.cond, &a.lock);
    }
    pthread_mutex_unlock(&a.lock);

    (void)pthread_join(thr, NULL);
    pthread_cond_destroy(&a.cond);
    pthread_mutex_destroy(&a.lock);

    if (a.fd < 0) {
        return a.err ? a.err : -EIO;
    }
    *out_fd = a.fd;
    return 0;
}

static bool sym_in_range(const void *sym, size_t size, uintptr_t start, uintptr_t end) {
    uintptr_t addr = (uintptr_t)sym;
    if (!sym || addr < start || addr > end) {
        return false;
    }
    return (end - addr) >= size;
}

static bool find_libvpud_rw_segment(uintptr_t *out_start, uintptr_t *out_end) {
    FILE *fp = fopen("/proc/self/maps", "r");
    char line[512];
    uintptr_t cur_start = 0U;
    uintptr_t cur_end = 0U;
    bool found = false;

    if (!fp) {
        return false;
    }
    while (fgets(line, (int)sizeof(line), fp)) {
        unsigned long s = 0UL;
        unsigned long e = 0UL;
        char perms[8];
        unsigned long off = 0UL;
        unsigned int dev_maj = 0U;
        unsigned int dev_min = 0U;
        unsigned long inode = 0UL;
        char path[256];
        int n;

        perms[0] = '\0';
        path[0] = '\0';
        n = sscanf(line, "%lx-%lx %7s %lx %x:%x %lu %255s",
                   &s, &e, perms, &off, &dev_maj, &dev_min, &inode, path);
        if (n < 7 || e <= s) {
            if (found) {
                break;
            }
            continue;
        }

        if (!found) {
            if (n >= 8 && strstr(path, "libvpudv3a_vcodec.so") && strcmp(perms, "rw-p") == 0) {
                cur_start = (uintptr_t)s;
                cur_end = (uintptr_t)e;
                found = true;
            }
        } else {
            bool is_bss = (n == 7) || (strstr(path, "[anon:.bss]") != NULL);
            if ((uintptr_t)s == cur_end && strcmp(perms, "rw-p") == 0 && is_bss) {
                cur_end = (uintptr_t)e;
            } else {
                break;
            }
        }
    }
    fclose(fp);
    if (!found) {
        return false;
    }
    *out_start = cur_start;
    *out_end = cur_end;
    return true;
}

static int setup_hybrid_vdec_shmem(struct vcu_service *svc,
                                   struct vdec_shmem_region *out_vdec_shmem) {
    void *dl = NULL;
    uintptr_t rw_start = 0U;
    uintptr_t rw_end = 0U;
    size_t rw_len;
    void *stage;
    void *committed;
    void *sym_inst;
    void *sym_mem_inst = NULL;
    void *sym_fmts;
    void *sym_fsizes;
    void *sym_ctx_s;
    void (*fn_md32_ipi_init)(void);
    void (*fn_apps_init)(void);
    void (*fn_apps_exit)(void);
    void (*fn_ipi_handler)(struct share_obj *obj);
    volatile int *ctx_pair;

    if (out_vdec_shmem) {
        memset(out_vdec_shmem, 0, sizeof(*out_vdec_shmem));
    }

    if (svc->vcu_fd_init < 0 || svc->vcu_fd_vdec < 0) {
        return -EBADF;
    }

    dl = dlopen(LIBVPUD_SO_PATH, RTLD_NOW | RTLD_LOCAL);
    if (!dl) {
        vcu_log_msg(0, svc->log_level, "hybrid libvpud dlopen failed: %s", dlerror());
        return -ENOENT;
    }

    if (!find_libvpud_rw_segment(&rw_start, &rw_end)) {
        vcu_log_msg(0, svc->log_level, "hybrid libvpud RW VMA not found in /proc/self/maps");
        dlclose(dl);
        return -ENOENT;
    }
    rw_len = (size_t)(rw_end - rw_start);
    if (rw_len == 0U || rw_len > VCU_DMEM0_SIZE) {
        vcu_log_msg(0, svc->log_level, "hybrid libvpud RW size out of range: %zu > %lu",
                    rw_len, (unsigned long)VCU_DMEM0_SIZE);
        dlclose(dl);
        return -ERANGE;
    }

    sym_inst = dlsym(dl, "venc_drv_inst");
    sym_mem_inst = dlsym(dl, "mem_inst");
    sym_fmts = dlsym(dl, "venc_formats");
    sym_fsizes = dlsym(dl, "venc_framesizes");
    sym_ctx_s = dlsym(dl, "g_ctx_s");
    fn_md32_ipi_init = (void (*)(void))dlsym(dl, "md32_ipi_init");
    fn_apps_init = (void (*)(void))dlsym(dl, "apps_init");
    fn_apps_exit = (void (*)(void))dlsym(dl, "apps_exit");
    fn_ipi_handler = (void (*)(struct share_obj *))dlsym(dl, "ipi_handler");

    if (!fn_md32_ipi_init || !fn_apps_init || !fn_apps_exit || !fn_ipi_handler ||
        !sym_in_range(sym_inst, VCU_MAX_VENC_INSTANCES * LIBVPUD_VENC_INST_STRIDE, rw_start, rw_end) ||
        !sym_in_range(sym_fmts, sizeof(struct vcu_mtk_video_fmt) * MTK_MAX_ENC_CODECS_SUPPORT, rw_start, rw_end) ||
        !sym_in_range(sym_fsizes, sizeof(struct vcu_mtk_codec_framesizes) * MTK_MAX_ENC_CODECS_SUPPORT, rw_start, rw_end) ||
        !sym_in_range(sym_ctx_s, 2U * sizeof(int), rw_start, rw_end)) {
        vcu_log_msg(0, svc->log_level,
                    "hybrid libvpud symbol validation failed (rw=0x%lx..0x%lx len=%zu)",
                    (unsigned long)rw_start, (unsigned long)rw_end, rw_len);
        dlclose(dl);
        return -EINVAL;
    }

    if (svc->open_vdec_mask != VDEC_OPEN_CODEC_NONE &&
        !sym_in_range(sym_mem_inst, LIBVPUD_VDEC_INST_COUNT * LIBVPUD_VDEC_INST_STRIDE,
                      rw_start, rw_end)) {
        vcu_log_msg(0, svc->log_level, "hybrid libvpud mem_inst symbol validation failed");
        dlclose(dl);
        return -EINVAL;
    }

    stage = mmap(NULL, rw_len, PROT_READ | PROT_WRITE, MAP_SHARED,
                 svc->vcu_fd_init, (off_t)MAP_SHMEM_ALLOC_BASE);
    if (stage == MAP_FAILED) {
        int err = -errno;
        dlclose(dl);
        return err;
    }
    memcpy(stage, (const void *)rw_start, rw_len);
    (void)munmap(stage, rw_len);

    committed = mmap((void *)rw_start, rw_len, PROT_READ | PROT_WRITE,
                     MAP_SHARED | MAP_FIXED, svc->vcu_fd_init, (off_t)MAP_SHMEM_COMMIT_BASE);
    if (committed == MAP_FAILED) {
        int err = -errno;
        dlclose(dl);
        return err;
    }

    ctx_pair = (volatile int *)sym_ctx_s;
    ctx_pair[0] = svc->vcu_fd_vdec;
    ctx_pair[1] = (int)VCU_SET_OBJECT;
    if (ctx_pair[0] != svc->vcu_fd_vdec || ctx_pair[1] != (int)VCU_SET_OBJECT) {
        vcu_log_msg(0, svc->log_level, "hybrid libvpud g_ctx_s readback mismatch");
        dlclose(dl);
        return -EIO;
    }

    svc->shmem.base = committed;
    svc->shmem.total_size = rw_len;
    svc->shmem.owns_mmap = false;
    for (uint32_t i = 0U; i < VCU_MAX_VENC_INSTANCES; i++) {
        svc->shmem.vsi_slots[i] = (struct venc_vsi *)((uint8_t *)sym_inst +
                                                      (size_t)i * LIBVPUD_VENC_INST_STRIDE);
    }
    svc->shmem.formats = (struct vcu_mtk_video_fmt *)sym_fmts;
    svc->shmem.framesizes = (struct vcu_mtk_codec_framesizes *)sym_fsizes;
    svc->shmem.cap_common = (void *)&svc->shmem.formats[MTK_MAX_ENC_CODECS_SUPPORT - 4U];

    svc->hybrid_vdec.dl_handle = dl;
    svc->hybrid_vdec.md32_ipi_init = fn_md32_ipi_init;
    svc->hybrid_vdec.apps_init = fn_apps_init;
    svc->hybrid_vdec.apps_exit = fn_apps_exit;
    svc->hybrid_vdec.ipi_handler = fn_ipi_handler;
    svc->hybrid_vdec.g_ctx_s_fd_cmd = (int *)sym_ctx_s;

    svc->hybrid_vdec.md32_ipi_init();
    svc->hybrid_vdec.apps_init();
    svc->hybrid_vdec.active = true;

    if (svc->open_vdec_mask != VDEC_OPEN_CODEC_NONE && out_vdec_shmem && sym_mem_inst) {
        for (uint32_t i = 0U; i < VCU_MAX_VDEC_INSTANCES; i++) {
            uint8_t *entry = (uint8_t *)sym_mem_inst +
                             (size_t)(16U + i) * LIBVPUD_VDEC_INST_STRIDE;
            *(uint32_t *)(entry + LIBVPUD_VDEC_FREE_FLAG_OFF) = 0U;
            out_vdec_shmem->vsi_slots[i] = (struct vdec_vsi *)entry;
        }
        out_vdec_shmem->has_caps = false;
    }

    vcu_log_msg(2, svc->log_level,
                "hybrid VDEC passthrough active via %s (rw=0x%lx..0x%lx len=%zu inst=+0x%lx fmts=+0x%lx fsizes=+0x%lx ctx_s=+0x%lx vdec_fd=%d open_vdec=0x%x)",
                LIBVPUD_SO_PATH,
                (unsigned long)rw_start,
                (unsigned long)rw_end,
                rw_len,
                (unsigned long)((uintptr_t)sym_inst - rw_start),
                (unsigned long)((uintptr_t)sym_fmts - rw_start),
                (unsigned long)((uintptr_t)sym_fsizes - rw_start),
                (unsigned long)((uintptr_t)sym_ctx_s - rw_start),
                svc->vcu_fd_vdec,
                svc->open_vdec_mask);
    return 0;
}

static int setup_standalone_shmem(struct vcu_service *svc, void *buf, size_t size,
                                  bool owns_mmap, bool want_vdec,
                                  struct vdec_shmem_region *out_vdec_shmem) {
    size_t offset = 0U;
    size_t fmts_sz = sizeof(struct vcu_mtk_video_fmt) * MTK_MAX_ENC_CODECS_SUPPORT;
    size_t fsizes_sz = sizeof(struct vcu_mtk_codec_framesizes) * MTK_MAX_ENC_CODECS_SUPPORT;
    size_t slot_stride = (sizeof(struct venc_vsi) + 63U) & ~((size_t)63U);
    size_t venc_needed = fmts_sz + fsizes_sz + VCU_CAP_COMMON_SIZE + slot_stride * VCU_MAX_VENC_INSTANCES;
    size_t venc_aligned = (venc_needed + 63U) & ~((size_t)63U);
    size_t vdec_needed = want_vdec ? vdec_service_required_shmem_bytes() : 0U;
    size_t total_needed = want_vdec ? (venc_aligned + vdec_needed) : venc_needed;

    if (out_vdec_shmem) {
        memset(out_vdec_shmem, 0, sizeof(*out_vdec_shmem));
    }
    if (!buf || size < total_needed) {
        return -ENOSPC;
    }

    memset(buf, 0, total_needed);
    svc->shmem.base = buf;
    svc->shmem.total_size = size;
    svc->shmem.owns_mmap = owns_mmap;

    svc->shmem.formats = (struct vcu_mtk_video_fmt *)((uint8_t *)buf + offset);
    offset += fmts_sz;
    svc->shmem.framesizes = (struct vcu_mtk_codec_framesizes *)((uint8_t *)buf + offset);
    offset += fsizes_sz;
    svc->shmem.cap_common = (void *)((uint8_t *)buf + offset);
    offset += VCU_CAP_COMMON_SIZE;

    for (uint32_t i = 0U; i < VCU_MAX_VENC_INSTANCES; i++) {
        svc->shmem.vsi_slots[i] = (struct venc_vsi *)((uint8_t *)buf + offset);
        offset += slot_stride;
    }

    if (want_vdec && out_vdec_shmem) {
        size_t vdec_fmts_sz = sizeof(struct vcu_mtk_video_fmt) * MTK_MAX_DEC_CODECS_SUPPORT;
        size_t vdec_fsizes_sz = sizeof(struct vcu_mtk_codec_framesizes) * MTK_MAX_DEC_CODECS_SUPPORT;
        size_t vdec_ivals_sz = (sizeof(struct vcu_vdec_frameintervals) + 63U) & ~((size_t)63U);
        size_t vdec_maxbuf_sz = (sizeof(struct vcu_vdec_max_buf_info) + 63U) & ~((size_t)63U);

        offset = venc_aligned;
        out_vdec_shmem->formats = (struct vcu_mtk_video_fmt *)((uint8_t *)buf + offset);
        offset += vdec_fmts_sz;
        out_vdec_shmem->framesizes = (struct vcu_mtk_codec_framesizes *)((uint8_t *)buf + offset);
        offset += vdec_fsizes_sz;
        out_vdec_shmem->frameintervals = (struct vcu_vdec_frameintervals *)((uint8_t *)buf + offset);
        offset += vdec_ivals_sz;
        out_vdec_shmem->max_buf_info = (struct vcu_vdec_max_buf_info *)((uint8_t *)buf + offset);
        offset += vdec_maxbuf_sz;
        for (uint32_t i = 0U; i < VCU_MAX_VDEC_INSTANCES; i++) {
            out_vdec_shmem->vsi_slots[i] = (struct vdec_vsi *)((uint8_t *)buf + offset);
            offset += 8192U;
        }
        out_vdec_shmem->has_caps = true;
    }
    return 0;
}

static void close_real_fds(struct vcu_service *svc) {
    if (svc->vcu_fd_vdec >= 0) {
        close(svc->vcu_fd_vdec);
        svc->vcu_fd_vdec = -1;
    }
    if (svc->vcu_fd_venc >= 0) {
        close(svc->vcu_fd_venc);
        svc->vcu_fd_venc = -1;
    }
    if (svc->vcu_fd_init >= 0) {
        close(svc->vcu_fd_init);
        svc->vcu_fd_init = -1;
    }
}

static void init_slots(struct vcu_service *svc) {
    pthread_mutex_init(&svc->table_lock, NULL);
    pthread_mutex_init(&svc->gce_lock, NULL);
    pthread_mutex_init(&svc->mmap_lock, NULL);
    for (uint32_t i = 0U; i < VCU_MAX_VENC_INSTANCES; i++) {
        pthread_mutex_init(&svc->slots[i].lock, NULL);
        svc->slots[i].in_use = false;
        svc->slots[i].vsi = svc->shmem.vsi_slots[i];
    }
    vcu_fill_supported_formats(svc->shmem.formats);
    vcu_fill_supported_framesizes(svc->shmem.framesizes);
    if (svc->shmem.cap_common) {
        memset(svc->shmem.cap_common, 0, VCU_CAP_COMMON_SIZE);
    }
}

int vcu_service_init_real_ex(struct vcu_service *svc,
                             const char *dev_path,
                             enum vcu_daemon_mode mode,
                             enum venc_hw_backend_type hw_backend,
                             uint32_t open_vdec_mask,
                             bool vdec_debug,
                             int log_level) {
    const char *path = dev_path ? dev_path : VCU_DEVICE_PATH_DEFAULT;
    struct vdec_shmem_region vdec_shmem;
    bool need_vdec_fd = (mode == VCU_MODE_HYBRID || open_vdec_mask != VDEC_OPEN_CODEC_NONE);
    int rc;

    if (!svc) {
        return -EINVAL;
    }

    memset(svc, 0, sizeof(*svc));
    memset(&vdec_shmem, 0, sizeof(vdec_shmem));
    svc->vcu_fd_init = -1;
    svc->vcu_fd_venc = -1;
    svc->vcu_fd_vdec = -1;
    svc->mode = mode;
    svc->hw_backend = hw_backend;
    svc->open_vdec_mask = open_vdec_mask;
    svc->vdec_debug = vdec_debug;
    svc->log_level = log_level;

    svc->vcu_fd_init = open(path, O_RDWR | O_CLOEXEC);
    if (svc->vcu_fd_init < 0) {
        rc = -errno;
        if (rc == -EACCES) {
            vcu_log_msg(0, log_level, "another vpud owns /dev/vcu (%s)", path);
        }
        return rc;
    }

    rc = open_vcu_as_comm(path, "venc_srv", &svc->vcu_fd_venc);
    if (rc != 0) {
        if (rc == -EACCES) {
            vcu_log_msg(0, log_level, "another vpud owns /dev/vcu (%s, venc_srv)", path);
        }
        close_real_fds(svc);
        return rc;
    }

    if (need_vdec_fd) {
        rc = open_vcu_as_comm(path, "vdec_srv", &svc->vcu_fd_vdec);
        if (rc != 0) {
            if (rc == -EACCES) {
                vcu_log_msg(0, log_level, "another vpud owns /dev/vcu (%s, vdec_srv)", path);
            }
            close_real_fds(svc);
            return rc;
        }
    }

    if (hw_backend == VENC_HW_BACKEND_MMIO) {
        void *mmio = mmap(NULL, MTK_VENC_HW_REG_SIZE, PROT_READ | PROT_WRITE,
                          MAP_SHARED, svc->vcu_fd_venc, (off_t)MTK_VENC_HW_BASE_PHYS);
        if (mmio == MAP_FAILED) {
            rc = -errno;
            close_real_fds(svc);
            return rc;
        }
        svc->mmio_venc_base = mmio;
    }

    if (open_vdec_mask != VDEC_OPEN_CODEC_NONE) {
        void *vdec_mmio = mmap(NULL, MTK_VDEC_HW_REG_SIZE, PROT_READ | PROT_WRITE,
                               MAP_SHARED, svc->vcu_fd_vdec, (off_t)MTK_VDEC_HW_BASE_PHYS);
        if (vdec_mmio == MAP_FAILED) {
            rc = -errno;
            if (svc->mmio_venc_base) {
                (void)munmap(svc->mmio_venc_base, MTK_VENC_HW_REG_SIZE);
                svc->mmio_venc_base = NULL;
            }
            close_real_fds(svc);
            return rc;
        }
        svc->mmio_vdec_base = vdec_mmio;
    }

    svc->transport.ctx = svc;
    svc->transport.send_obj = real_transport_send;
    svc->transport.get_obj = real_transport_get;

    svc->hw_ops.ctx = svc;
    svc->hw_ops.backend = hw_backend;
    svc->hw_ops.power_on = real_hw_power_on;
    svc->hw_ops.power_off = real_hw_power_off;
    svc->hw_ops.reg_write = real_hw_reg_write;
    svc->hw_ops.reg_read = real_hw_reg_read;
    svc->hw_ops.wait_isr = real_hw_wait_isr;
    svc->hw_ops.gce_flush_and_wait = real_hw_gce_flush_and_wait;
    svc->hw_ops.alloc_mva = real_hw_alloc_mva;
    svc->hw_ops.free_mva = real_hw_free_mva;
    svc->hw_ops.alloc_pa_page = real_hw_alloc_pa_page;
    svc->hw_ops.free_pa_page = real_hw_free_pa_page;
    svc->hw_ops.map_io_iova = real_hw_map_io_iova;
    svc->hw_ops.unmap_io_iova = real_hw_unmap_io_iova;
    svc->hw_ops.cache_flush = real_hw_cache_flush;
    svc->hw_ops.cache_invalidate = real_hw_cache_invalidate;
    svc->hw_ops.get_next_bs_buf = real_hw_get_next_bs_buf;

    svc->vdec_send_ops.ctx = svc;
    svc->vdec_send_ops.send_msg = send_vdec_msg;

    svc->vdec_hw_ops.ctx = svc;
    svc->vdec_hw_ops.reg_write = real_vdec_reg_write;
    svc->vdec_hw_ops.reg_read = real_vdec_reg_read;
    svc->vdec_hw_ops.lock_core = real_vdec_lock_core;
    svc->vdec_hw_ops.unlock_core = real_vdec_unlock_core;
    svc->vdec_hw_ops.wait_isr = real_vdec_wait_isr;
    svc->vdec_hw_ops.check_codec_id = real_vdec_check_codec_id;
    svc->vdec_hw_ops.alloc_mva = real_vdec_alloc_mva;
    svc->vdec_hw_ops.free_mva = real_vdec_free_mva;
    svc->vdec_hw_ops.map_iova = real_vdec_map_iova;
    svc->vdec_hw_ops.unmap_iova = real_vdec_unmap_iova;
    svc->vdec_hw_ops.cache_flush = real_vdec_cache_flush;
    svc->vdec_hw_ops.cache_invalidate = real_vdec_cache_invalidate;
    svc->vdec_hw_ops.debug_trace = vdec_debug;
    svc->vdec_hw_ops.log_level = log_level;

    if (mode == VCU_MODE_HYBRID) {
        rc = setup_hybrid_vdec_shmem(svc, &vdec_shmem);
        if (rc != 0) {
            vcu_log_msg(0, log_level, "hybrid mode requested but VDEC shmem setup failed rc=%d", rc);
            if (svc->mmio_vdec_base) {
                (void)munmap(svc->mmio_vdec_base, MTK_VDEC_HW_REG_SIZE);
                svc->mmio_vdec_base = NULL;
            }
            if (svc->mmio_venc_base) {
                (void)munmap(svc->mmio_venc_base, MTK_VENC_HW_REG_SIZE);
                svc->mmio_venc_base = NULL;
            }
            close_real_fds(svc);
            return rc;
        }
    } else {
        void *dmem = mmap(NULL, VCU_DMEM0_SIZE, PROT_READ | PROT_WRITE,
                          MAP_SHARED, svc->vcu_fd_init, (off_t)MAP_SHMEM_COMMIT_BASE);
        if (dmem == MAP_FAILED) {
            rc = -errno;
            if (svc->mmio_vdec_base) {
                (void)munmap(svc->mmio_vdec_base, MTK_VDEC_HW_REG_SIZE);
                svc->mmio_vdec_base = NULL;
            }
            if (svc->mmio_venc_base) {
                (void)munmap(svc->mmio_venc_base, MTK_VENC_HW_REG_SIZE);
                svc->mmio_venc_base = NULL;
            }
            close_real_fds(svc);
            return rc;
        }
        rc = setup_standalone_shmem(svc, dmem, VCU_DMEM0_SIZE, true,
                                    open_vdec_mask != VDEC_OPEN_CODEC_NONE,
                                    &vdec_shmem);
        if (rc != 0) {
            (void)munmap(dmem, VCU_DMEM0_SIZE);
            if (svc->mmio_vdec_base) {
                (void)munmap(svc->mmio_vdec_base, MTK_VDEC_HW_REG_SIZE);
                svc->mmio_vdec_base = NULL;
            }
            if (svc->mmio_venc_base) {
                (void)munmap(svc->mmio_venc_base, MTK_VENC_HW_REG_SIZE);
                svc->mmio_venc_base = NULL;
            }
            close_real_fds(svc);
            return rc;
        }
    }

    init_slots(svc);

    if (open_vdec_mask != VDEC_OPEN_CODEC_NONE) {
        rc = vdec_service_init(&svc->vdec, open_vdec_mask, &svc->vdec_send_ops,
                               &svc->vdec_hw_ops, &vdec_shmem, log_level);
        if (rc != 0) {
            vcu_service_deinit(svc);
            return rc;
        }
    }

    return 0;
}

int vcu_service_init_real(struct vcu_service *svc,
                          const char *dev_path,
                          enum vcu_daemon_mode mode,
                          enum venc_hw_backend_type hw_backend,
                          int log_level) {
    uint32_t default_mask = (mode == VCU_MODE_OPEN_ONLY) ?
                            VDEC_OPEN_CODEC_ALL : VDEC_OPEN_CODEC_NONE;
    return vcu_service_init_real_ex(svc, dev_path, mode, hw_backend,
                                    default_mask, false, log_level);
}

int vcu_service_init_custom_ex(struct vcu_service *svc,
                               enum vcu_daemon_mode mode,
                               const struct vcu_transport_ops *transport,
                               const struct venc_hw_ops *hw_ops,
                               const struct vdec_hw_ops *vdec_hw_ops,
                               uint32_t open_vdec_mask,
                               void *shmem_buf,
                               size_t shmem_size,
                               int log_level) {
    struct vdec_shmem_region vdec_shmem;
    bool want_vdec = (open_vdec_mask != VDEC_OPEN_CODEC_NONE && vdec_hw_ops != NULL);
    int rc;

    if (!svc || !transport || !hw_ops || !shmem_buf) {
        return -EINVAL;
    }

    memset(svc, 0, sizeof(*svc));
    memset(&vdec_shmem, 0, sizeof(vdec_shmem));
    svc->vcu_fd_init = -1;
    svc->vcu_fd_venc = -1;
    svc->vcu_fd_vdec = -1;
    svc->mode = mode;
    svc->hw_backend = hw_ops->backend;
    svc->open_vdec_mask = want_vdec ? open_vdec_mask : VDEC_OPEN_CODEC_NONE;
    svc->transport = *transport;
    svc->hw_ops = *hw_ops;
    svc->log_level = log_level;

    rc = setup_standalone_shmem(svc, shmem_buf, shmem_size, false, want_vdec, &vdec_shmem);
    if (rc != 0) {
        return rc;
    }

    init_slots(svc);

    if (want_vdec) {
        svc->vdec_send_ops.ctx = svc;
        svc->vdec_send_ops.send_msg = send_vdec_msg;
        svc->vdec_hw_ops = *vdec_hw_ops;
        rc = vdec_service_init(&svc->vdec, open_vdec_mask, &svc->vdec_send_ops,
                               &svc->vdec_hw_ops, &vdec_shmem, log_level);
        if (rc != 0) {
            vcu_service_deinit(svc);
            return rc;
        }
    }
    return 0;
}

int vcu_service_init_custom(struct vcu_service *svc,
                            enum vcu_daemon_mode mode,
                            const struct vcu_transport_ops *transport,
                            const struct venc_hw_ops *hw_ops,
                            void *shmem_buf,
                            size_t shmem_size,
                            int log_level) {
    return vcu_service_init_custom_ex(svc, mode, transport, hw_ops, NULL,
                                      VDEC_OPEN_CODEC_NONE, shmem_buf, shmem_size, log_level);
}

int vcu_service_send_init_handshake(struct vcu_service *svc, bool alive) {
    struct share_obj obj;
    struct vcu_init_ipi_msg msg;

    if (!svc || !svc->transport.send_obj) {
        return -EINVAL;
    }

    memset(&msg, 0, sizeof(msg));
    msg.signaled = alive ? 1U : 0U;
    memcpy(msg.fw_ver, VCU_FW_VERSION_STR, sizeof(VCU_FW_VERSION_STR));
    msg.dec_cap = (svc->hybrid_vdec.active || svc->vdec.initialized) ? 16U : 0U;
    msg.enc_cap = 0U;

    memset(&obj, 0, sizeof(obj));
    obj.id = IPI_VCU_INIT;
    obj.len = (uint32_t)sizeof(msg);
    memcpy(obj.share_buf, &msg, sizeof(msg));

    return svc->transport.send_obj(svc->transport.ctx, &obj);
}

static enum venc_hw_codec probe_codec_id(struct vcu_service *svc,
                                         uint64_t ap_inst_addr,
                                         uint32_t ctx_id) {
    static const int32_t candidates[3] = {
        VENC_CODEC_H264,
        VENC_CODEC_H265,
        VENC_CODEC_HEIF
    };

    for (size_t i = 0U; i < 3U; i++) {
        struct venc_vcu_ipi_msg_common msg;
        memset(&msg, 0, sizeof(msg));
        msg.msg_id = VCU_IPIMSG_ENC_CHECK_CODEC_ID;
        msg.ctx_id = ctx_id;
        msg.ap_inst_addr = ap_inst_addr;
        msg.status = INT32_MIN;
        msg.codec_id = candidates[i];
        if (send_venc_msg(svc, &msg, (uint32_t)sizeof(msg)) != 0) {
            return VENC_HW_CODEC_NONE;
        }
        if (msg.status == INT32_MIN) {
            vcu_log_msg(0, svc->log_level,
                        "CHECK_CODEC_ID sentinel untouched: possible daemon_pid mismatch");
            return VENC_HW_CODEC_NONE;
        }
        if (msg.status == 0 && msg.codec_id == candidates[i]) {
            return (candidates[i] == VENC_CODEC_H264) ?
                   VENC_HW_CODEC_H264 : VENC_HW_CODEC_HEVC;
        }
    }
    return VENC_HW_CODEC_NONE;
}

static struct vcu_venc_slot *find_slot_by_vsi_addr(struct vcu_service *svc, uint64_t vcu_inst_addr) {
    if (vcu_inst_addr == 0ULL) {
        return NULL;
    }
    for (uint32_t i = 0U; i < VCU_MAX_VENC_INSTANCES; i++) {
        if ((uint64_t)(uintptr_t)svc->slots[i].vsi == vcu_inst_addr && svc->slots[i].in_use) {
            return &svc->slots[i];
        }
    }
    return NULL;
}

static bool ring_push_free(struct ring_input_list *list,
                           uint64_t bs_va,
                           uint64_t fb_va,
                           uint32_t bs_size,
                           bool is_key,
                           bool is_last_slice,
                           uint32_t flags) {
    int32_t idx;

    if (!list) {
        return false;
    }
    if (list->read_idx < 0 || list->read_idx >= (int32_t)VENC_MAX_FB_NUM ||
        list->write_idx < 0 || list->write_idx >= (int32_t)VENC_MAX_FB_NUM ||
        list->count < 0 || list->count > (int32_t)VENC_MAX_FB_NUM) {
        list->read_idx = 0;
        list->write_idx = 0;
        list->count = 0;
    }
    if (list->count >= (int32_t)VENC_MAX_FB_NUM) {
        return false;
    }

    idx = list->write_idx;
    list->venc_bs_va_list[idx] = bs_va;
    list->venc_fb_va_list[idx] = fb_va;
    list->bs_size[idx] = bs_size;
    list->is_key_frm[idx] = is_key ? 1U : 0U;
    list->is_last_slice[idx] = is_last_slice ? 1 : 0;
    list->flags[idx] = flags;

    list->write_idx = (idx + 1 == (int32_t)VENC_MAX_FB_NUM) ? 0 : (idx + 1);
    list->count++;
    return true;
}

static int handle_venc_query_cap(struct vcu_service *svc, const struct share_obj *obj) {
    struct venc_ap_ipi_query_cap req;
    struct venc_vcu_ipi_query_cap_ack ack;

    if (obj->len < sizeof(req)) {
        return -EINVAL;
    }
    memcpy(&req, obj->share_buf, sizeof(req));
    memset(&ack, 0, sizeof(ack));

    ack.msg_id = VCU_IPIMSG_ENC_QUERY_CAP_DONE;
    ack.ctx_id = req.ctx_id;
    ack.ap_inst_addr = req.ap_inst_addr;
    ack.ap_data_addr = req.ap_data_addr;
    ack.id = req.id;

    if (req.id == GET_PARAM_VENC_CAP_SUPPORTED_FORMATS) {
        vcu_fill_supported_formats(svc->shmem.formats);
        ack.vcu_data_addr = (uint64_t)(uintptr_t)svc->shmem.formats;
        ack.status = VENC_IPI_MSG_STATUS_OK;
    } else if (req.id == GET_PARAM_VENC_CAP_FRAME_SIZES) {
        vcu_fill_supported_framesizes(svc->shmem.framesizes);
        ack.vcu_data_addr = (uint64_t)(uintptr_t)svc->shmem.framesizes;
        ack.status = VENC_IPI_MSG_STATUS_OK;
    } else if (req.id == GET_PARAM_VENC_CAP_COMMON && svc->shmem.cap_common) {
        memset(svc->shmem.cap_common, 0, VCU_CAP_COMMON_SIZE);
        ack.vcu_data_addr = (uint64_t)(uintptr_t)svc->shmem.cap_common;
        ack.status = VENC_IPI_MSG_STATUS_OK;
    } else {
        ack.status = VENC_IPI_MSG_STATUS_FAIL;
    }

    return send_venc_msg(svc, &ack, (uint32_t)sizeof(ack));
}

static int handle_venc_init(struct vcu_service *svc, const struct share_obj *obj) {
    struct venc_ap_ipi_msg_init req;
    struct venc_vcu_ipi_msg_init ack;
    struct vcu_venc_slot *slot = NULL;
    enum venc_hw_codec codec;
    int rc;

    if (obj->len < sizeof(req)) {
        return -EINVAL;
    }
    memcpy(&req, obj->share_buf, sizeof(req));
    memset(&ack, 0, sizeof(ack));

    ack.msg_id = VCU_IPIMSG_ENC_INIT_DONE;
    ack.ctx_id = req.ctx_id;
    ack.ap_inst_addr = req.ap_inst_addr;
    ack.status = VENC_IPI_MSG_STATUS_FAIL;

    codec = probe_codec_id(svc, req.ap_inst_addr, req.ctx_id);
    if (codec == VENC_HW_CODEC_NONE) {
        return send_venc_msg(svc, &ack, (uint32_t)sizeof(ack));
    }

    pthread_mutex_lock(&svc->table_lock);
    for (uint32_t i = 0U; i < VCU_MAX_VENC_INSTANCES; i++) {
        if (!svc->slots[i].in_use) {
            slot = &svc->slots[i];
            slot->in_use = true;
            slot->ap_inst_addr = req.ap_inst_addr;
            slot->ctx_id = req.ctx_id;
            break;
        }
    }
    pthread_mutex_unlock(&svc->table_lock);

    if (!slot) {
        return send_venc_msg(svc, &ack, (uint32_t)sizeof(ack));
    }

    pthread_mutex_lock(&slot->lock);
    memset(slot->vsi, 0, sizeof(*slot->vsi));
    slot->vsi->sync_mode = 1U;
    rc = venc_mt6789_init(&slot->enc, &svc->hw_ops, codec, req.ap_inst_addr, req.ctx_id);
    if (rc == 0) {
        slot->enc.gce_handle = (uint64_t)(uintptr_t)slot->vsi;
    }
    pthread_mutex_unlock(&slot->lock);

    if (rc != 0) {
        pthread_mutex_lock(&svc->table_lock);
        slot->in_use = false;
        pthread_mutex_unlock(&svc->table_lock);
        return send_venc_msg(svc, &ack, (uint32_t)sizeof(ack));
    }

    ack.status = VENC_IPI_MSG_STATUS_OK;
    ack.vcu_inst_addr = (uint64_t)(uintptr_t)slot->vsi;
    return send_venc_msg(svc, &ack, (uint32_t)sizeof(ack));
}

static int handle_venc_set_param(struct vcu_service *svc, const struct share_obj *obj) {
    struct venc_ap_ipi_msg_set_param req;
    struct venc_vcu_ipi_msg_set_param ack;
    struct vcu_venc_slot *slot;
    int rc;

    if (obj->len < sizeof(req)) {
        return -EINVAL;
    }
    memcpy(&req, obj->share_buf, sizeof(req));
    memset(&ack, 0, sizeof(ack));

    ack.msg_id = VCU_IPIMSG_ENC_SET_PARAM_DONE;
    ack.ctx_id = req.ctx_id;
    ack.param_id = req.param_id;
    ack.status = VENC_IPI_MSG_STATUS_FAIL;

    pthread_mutex_lock(&svc->table_lock);
    slot = find_slot_by_vsi_addr(svc, req.vcu_inst_addr);
    if (!slot) {
        pthread_mutex_unlock(&svc->table_lock);
        ack.ap_inst_addr = req.ctx_id;
        return send_venc_msg(svc, &ack, (uint32_t)sizeof(ack));
    }
    pthread_mutex_lock(&slot->lock);
    pthread_mutex_unlock(&svc->table_lock);

    ack.ap_inst_addr = slot->ap_inst_addr;
    if (req.data_item > 8U) {
        pthread_mutex_unlock(&slot->lock);
        return send_venc_msg(svc, &ack, (uint32_t)sizeof(ack));
    }

    if (req.param_id == VENC_SET_PARAM_ENC) {
        rc = venc_mt6789_configure(&slot->enc, &slot->vsi->config, slot->vsi->sizeimage);
        slot->vsi->sync_mode = 1U;
    } else {
        rc = venc_mt6789_set_param(&slot->enc, req.param_id, req.data, req.data_item,
                                   &slot->vsi->config);
        slot->vsi->sync_mode = 1U;
    }

    pthread_mutex_unlock(&slot->lock);
    ack.status = (rc == 0) ? VENC_IPI_MSG_STATUS_OK : VENC_IPI_MSG_STATUS_FAIL;
    return send_venc_msg(svc, &ack, (uint32_t)sizeof(ack));
}

static int handle_venc_encode(struct vcu_service *svc, const struct share_obj *obj) {
    struct venc_ap_ipi_msg_enc req;
    struct venc_vcu_ipi_msg_enc ack;
    struct vcu_venc_slot *slot;
    int rc = 0;

    if (obj->len < sizeof(req)) {
        return -EINVAL;
    }
    memcpy(&req, obj->share_buf, sizeof(req));
    memset(&ack, 0, sizeof(ack));

    ack.msg_id = VCU_IPIMSG_ENC_ENCODE_DONE;
    ack.ctx_id = req.ctx_id;
    ack.status = VENC_IPI_MSG_STATUS_FAIL;
    ack.state = VEN_IPI_MSG_ENC_STATE_ERROR;

    pthread_mutex_lock(&svc->table_lock);
    slot = find_slot_by_vsi_addr(svc, req.vcu_inst_addr);
    if (!slot) {
        pthread_mutex_unlock(&svc->table_lock);
        ack.ap_inst_addr = req.ctx_id;
        return send_venc_msg(svc, &ack, (uint32_t)sizeof(ack));
    }
    pthread_mutex_lock(&slot->lock);
    pthread_mutex_unlock(&svc->table_lock);

    ack.ap_inst_addr = slot->ap_inst_addr;

    if (req.bs_mode == VENC_BS_MODE_SEQ_HDR ||
        req.bs_mode == VENC_BS_MODE_SPS ||
        req.bs_mode == VENC_BS_MODE_PPS) {
        uint32_t hdr_bytes = 0U;
        uint64_t bs_dma = slot->vsi->venc.bs_dma ? slot->vsi->venc.bs_dma : slot->vsi->venc.bs_addr;

        if (req.bs_size != 0U) {
            rc = venc_mt6789_encode_header(&slot->enc, bs_dma, req.bs_size, &hdr_bytes);
            if (rc == 0) {
                (void)ring_push_free(&slot->vsi->list_free, slot->vsi->venc.venc_bs_va, 0ULL,
                                     hdr_bytes, false, true, 0U);
                ack.status = VENC_IPI_MSG_STATUS_OK;
                ack.state = VEN_IPI_MSG_ENC_STATE_FRAME;
                ack.bs_size = hdr_bytes;
                ack.is_key_frm = 0U;
            }
        }
    } else if (req.bs_mode == VENC_BS_MODE_FRAME) {
        struct venc_frame_io io;
        struct venc_frame_result res;
        uint32_t flags = 0U;

        memset(&io, 0, sizeof(io));
        memset(&res, 0, sizeof(res));
        if (req.fb_num_planes == 0U || req.fb_num_planes > 3U || req.bs_size == 0U) {
            pthread_mutex_unlock(&slot->lock);
            return send_venc_msg(svc, &ack, (uint32_t)sizeof(ack));
        }
        io.num_planes = req.fb_num_planes;
        for (uint32_t i = 0U; i < io.num_planes; i++) {
            uint64_t dma = slot->vsi->venc.fb_dma[i] ?
                           slot->vsi->venc.fb_dma[i] : slot->vsi->venc.input_addr[i];
            io.src_dma[i] = dma;
            io.src_size[i] = req.input_size[i];
            io.src_offset[i] = 0U;
        }
        io.bs_dma = slot->vsi->venc.bs_dma ? slot->vsi->venc.bs_dma : slot->vsi->venc.bs_addr;
        io.bs_capacity = req.bs_size;

        rc = venc_mt6789_encode_frame(&slot->enc, &io, &res);
        if (rc != 0) {
            vcu_log_msg(0, svc->log_level,
                        "venc encode failed ctx=%u rc=%d planes=%u dma0=0x%llx sz0=%u dma1=0x%llx sz1=%u off1=%u bs=0x%llx/%u",
                        req.ctx_id, rc, io.num_planes,
                        (unsigned long long)io.src_dma[0], io.src_size[0],
                        (unsigned long long)io.src_dma[1], io.src_size[1],
                        req.data_offset[1],
                        (unsigned long long)io.bs_dma, io.bs_capacity);
        }
        if (res.timed_out) {
            flags |= VENC_FLAG_ENCODE_TIMEOUT;
        }
        if (rc == 0) {
            (void)ring_push_free(&slot->vsi->list_free,
                                 slot->vsi->venc.venc_bs_va,
                                 slot->vsi->venc.venc_fb_va,
                                 res.bs_bytes,
                                 res.is_key_frame,
                                 true,
                                 flags);
            slot->vsi->hw_proc_cnt[0]++;
            ack.status = VENC_IPI_MSG_STATUS_OK;
            ack.state = res.is_bs_full ? VEN_IPI_MSG_ENC_STATE_PART : VEN_IPI_MSG_ENC_STATE_FRAME;
            ack.bs_size = res.bs_bytes;
            ack.is_key_frm = res.is_key_frame ? 1U : 0U;
        }
    } else if (req.bs_mode == VENC_BS_MODE_FRAME_FINAL) {
        if (slot->vsi->venc.venc_bs_va != 0ULL || slot->vsi->venc.venc_fb_va != 0ULL) {
            (void)ring_push_free(&slot->vsi->list_free,
                                 slot->vsi->venc.venc_bs_va,
                                 slot->vsi->venc.venc_fb_va,
                                 0U,
                                 false,
                                 true,
                                 0U);
        }
        ack.status = VENC_IPI_MSG_STATUS_OK;
        ack.state = VEN_IPI_MSG_ENC_STATE_FRAME;
        ack.bs_size = 0U;
        ack.is_key_frm = 0U;
    } else if (req.bs_mode == VENC_BS_MODE_THREAD_EXIT) {
        ack.status = VENC_IPI_MSG_STATUS_OK;
        ack.state = VEN_IPI_MSG_ENC_STATE_FRAME;
        ack.bs_size = 0U;
        ack.is_key_frm = 0U;
    }

    pthread_mutex_unlock(&slot->lock);
    return send_venc_msg(svc, &ack, (uint32_t)sizeof(ack));
}

static int handle_venc_deinit(struct vcu_service *svc, const struct share_obj *obj) {
    struct venc_ap_ipi_msg_deinit req;
    struct venc_vcu_ipi_msg_deinit ack;
    struct vcu_venc_slot *slot;

    if (obj->len < sizeof(req)) {
        return -EINVAL;
    }
    memcpy(&req, obj->share_buf, sizeof(req));
    memset(&ack, 0, sizeof(ack));

    ack.msg_id = VCU_IPIMSG_ENC_DEINIT_DONE;
    ack.ctx_id = req.ctx_id;
    ack.status = VENC_IPI_MSG_STATUS_OK;

    pthread_mutex_lock(&svc->table_lock);
    slot = find_slot_by_vsi_addr(svc, req.vcu_inst_addr);
    if (!slot) {
        pthread_mutex_unlock(&svc->table_lock);
        ack.ap_inst_addr = req.ctx_id;
        ack.status = VENC_IPI_MSG_STATUS_FAIL;
        return send_venc_msg(svc, &ack, (uint32_t)sizeof(ack));
    }
    pthread_mutex_lock(&slot->lock);
    slot->in_use = false;
    pthread_mutex_unlock(&svc->table_lock);

    ack.ap_inst_addr = slot->ap_inst_addr;
    venc_mt6789_deinit(&slot->enc);
    memset(slot->vsi, 0, sizeof(*slot->vsi));
    slot->ap_inst_addr = 0ULL;
    slot->ctx_id = 0U;
    pthread_mutex_unlock(&slot->lock);

    return send_venc_msg(svc, &ack, (uint32_t)sizeof(ack));
}

static int handle_venc_ipi(struct vcu_service *svc, const struct share_obj *obj) {
    uint32_t msg_id;

    if (obj->len < sizeof(uint32_t) || obj->len > SHARE_BUF_SIZE) {
        return -EINVAL;
    }
    memcpy(&msg_id, obj->share_buf, sizeof(msg_id));

    switch (msg_id) {
    case AP_IPIMSG_ENC_QUERY_CAP:
        return handle_venc_query_cap(svc, obj);
    case AP_IPIMSG_ENC_INIT:
        return handle_venc_init(svc, obj);
    case AP_IPIMSG_ENC_SET_PARAM:
        return handle_venc_set_param(svc, obj);
    case AP_IPIMSG_ENC_ENCODE:
        return handle_venc_encode(svc, obj);
    case AP_IPIMSG_ENC_DEINIT:
        return handle_venc_deinit(svc, obj);
    default:
        vcu_log_msg(1, svc->log_level, "unsupported VENC msg_id=0x%x len=%u", msg_id, obj->len);
        return -EINVAL;
    }
}

int vcu_service_handle_ipi(struct vcu_service *svc, const struct share_obj *obj) {
    if (!svc || !obj) {
        return -EINVAL;
    }
    if (obj->len > SHARE_BUF_SIZE) {
        return -EINVAL;
    }

    if (obj->id == IPI_VENC_COMMON) {
        return handle_venc_ipi(svc, obj);
    }

    if (obj->id == IPI_VDEC_COMMON || obj->id == IPI_VDEC_RESOURCE) {
        if (svc->mode == VCU_MODE_OPEN_ONLY) {
            if (obj->id == IPI_VDEC_COMMON && svc->vdec.initialized) {
                return vdec_service_handle_ipi(&svc->vdec, obj);
            }
            return -EOPNOTSUPP;
        }

        if (svc->mode == VCU_MODE_HYBRID) {
            if (obj->id == IPI_VDEC_COMMON && svc->vdec.initialized &&
                obj->len >= sizeof(uint32_t)) {
                uint32_t msg_id = 0U;
                memcpy(&msg_id, obj->share_buf, sizeof(msg_id));

                if (msg_id == AP_IPIMSG_DEC_INIT &&
                    obj->len >= sizeof(struct vdec_ap_ipi_init)) {
                    struct vdec_ap_ipi_init req;
                    const struct vdec_codec_ops *codec = NULL;
                    memcpy(&req, obj->share_buf, sizeof(req));
                    if (vdec_service_probe_open_codec(&svc->vdec, req.ap_inst_addr,
                                                      req.ctx_id, &codec) == 0 && codec) {
                        return vdec_service_handle_init_with_codec(&svc->vdec, &req, codec);
                    }
                } else if ((msg_id == AP_IPIMSG_DEC_START ||
                            msg_id == AP_IPIMSG_DEC_SET_PARAM ||
                            msg_id == AP_IPIMSG_DEC_RESET ||
                            msg_id == AP_IPIMSG_DEC_DEINIT) &&
                           obj->len >= 16U) {
                    uint64_t vcu_inst_addr = 0ULL;
                    memcpy(&vcu_inst_addr, obj->share_buf + 8U, sizeof(vcu_inst_addr));
                    if (vdec_service_owns_inst(&svc->vdec, vcu_inst_addr)) {
                        return vdec_service_handle_ipi(&svc->vdec, obj);
                    }
                }
            }

            if (svc->hybrid_vdec.active && svc->hybrid_vdec.ipi_handler) {
                struct share_obj copy = *obj;
                svc->hybrid_vdec.ipi_handler(&copy);
                return 0;
            }
        }
        return -EOPNOTSUPP;
    }

    return -EINVAL;
}

struct vcu_rx_worker_arg {
    struct vcu_service *svc;
    int32_t ipi_id;
    const char *thread_name;
    volatile sig_atomic_t *stop_flag;
    atomic_int *fatal_flag;
    int wake_wr_fd;
    atomic_int exited;
};

static void *vcu_rx_worker_main(void *arg) {
    struct vcu_rx_worker_arg *w = (struct vcu_rx_worker_arg *)arg;
    struct share_obj obj;

#ifdef __linux__
    if (w->thread_name) {
        (void)prctl(PR_SET_NAME, w->thread_name, 0UL, 0UL, 0UL);
    }
#endif

    while (!(*w->stop_flag) && atomic_load(w->fatal_flag) == 0) {
        int rc;
        memset(&obj, 0, sizeof(obj));
        obj.id = w->ipi_id;
        rc = w->svc->transport.get_obj(w->svc->transport.ctx, &obj);
        if (rc != 0) {
            if (rc == -EINTR || rc == -EAGAIN) {
                continue;
            }
            if (!(*w->stop_flag)) {
                vcu_log_msg(0, w->svc->log_level, "get_obj(id=%d) stopped rc=%d", w->ipi_id, rc);
                atomic_store(w->fatal_flag, 1);
                vcu_write_wake_fd(w->wake_wr_fd);
            }
            break;
        }
        if (*w->stop_flag) {
            break;
        }
        (void)vcu_service_handle_ipi(w->svc, &obj);
    }
    atomic_store(&w->exited, 1);
    vcu_write_wake_fd(w->wake_wr_fd);
    return NULL;
}

static void vcu_wake_sigusr1(int sig) {
    (void)sig;
}

static int vcu_make_wake_pipe(int fds[2]) {
    if (pipe(fds) != 0) {
        fds[0] = -1;
        fds[1] = -1;
        return -errno;
    }
    for (int i = 0; i < 2; i++) {
        int fl = fcntl(fds[i], F_GETFL, 0);
        if (fl >= 0) {
            (void)fcntl(fds[i], F_SETFL, fl | O_NONBLOCK);
        }
        int fdfl = fcntl(fds[i], F_GETFD, 0);
        if (fdfl >= 0) {
            (void)fcntl(fds[i], F_SETFD, fdfl | FD_CLOEXEC);
        }
    }
    return 0;
}

static void wake_and_join_worker(pthread_t thr, atomic_int *exited, bool send_usr1) {
    if (send_usr1) {
        for (uint32_t attempt = 0U; attempt < 200U && atomic_load(exited) == 0; attempt++) {
            struct timespec ts;
            (void)pthread_kill(thr, SIGUSR1);
            ts.tv_sec = 0;
            ts.tv_nsec = 2000000L;
            (void)nanosleep(&ts, NULL);
        }
    }
    (void)pthread_join(thr, NULL);
}

int vcu_service_run_loop(struct vcu_service *svc, volatile sig_atomic_t *stop_flag) {
    struct vcu_rx_worker_arg venc_arg;
    struct vcu_rx_worker_arg vdec_arg;
    pthread_t venc_thr;
    pthread_t vdec_thr;
    bool vdec_started = false;
    bool init_handshake_ok = false;
    bool usr1_installed = false;
    struct sigaction sa_usr1;
    struct sigaction old_usr1;
    atomic_int fatal_flag;
    int wake_pipe[2] = { -1, -1 };
    int rc;

    if (!svc || !stop_flag || !svc->transport.get_obj || !svc->transport.send_obj) {
        return -EINVAL;
    }

    rc = vcu_make_wake_pipe(wake_pipe);
    if (rc != 0) {
        return rc;
    }
    atomic_store_explicit(&g_vcu_wake_wr_fd, wake_pipe[1], memory_order_release);

    memset(&sa_usr1, 0, sizeof(sa_usr1));
    sa_usr1.sa_handler = vcu_wake_sigusr1;
    sigemptyset(&sa_usr1.sa_mask);
    sa_usr1.sa_flags = 0;
    if (sigaction(SIGUSR1, &sa_usr1, &old_usr1) == 0) {
        usr1_installed = true;
    }

    atomic_init(&fatal_flag, 0);

    venc_arg.svc = svc;
    venc_arg.ipi_id = IPI_VENC_COMMON;
    venc_arg.thread_name = "venc_srv";
    venc_arg.stop_flag = stop_flag;
    venc_arg.fatal_flag = &fatal_flag;
    venc_arg.wake_wr_fd = wake_pipe[1];
    atomic_init(&venc_arg.exited, 0);

    rc = pthread_create(&venc_thr, NULL, vcu_rx_worker_main, &venc_arg);
    if (rc != 0) {
        atomic_store_explicit(&g_vcu_wake_wr_fd, -1, memory_order_release);
        close(wake_pipe[0]);
        close(wake_pipe[1]);
        if (usr1_installed) {
            (void)sigaction(SIGUSR1, &old_usr1, NULL);
        }
        return -rc;
    }

    if ((svc->mode == VCU_MODE_HYBRID && svc->hybrid_vdec.active) ||
        svc->vdec.initialized) {
        vdec_arg.svc = svc;
        vdec_arg.ipi_id = IPI_VDEC_COMMON;
        vdec_arg.thread_name = "vdec_srv";
        vdec_arg.stop_flag = stop_flag;
        vdec_arg.fatal_flag = &fatal_flag;
        vdec_arg.wake_wr_fd = wake_pipe[1];
        atomic_init(&vdec_arg.exited, 0);

        rc = pthread_create(&vdec_thr, NULL, vcu_rx_worker_main, &vdec_arg);
        if (rc == 0) {
            vdec_started = true;
        } else {
            vcu_log_msg(0, svc->log_level, "failed to create vdec_srv thread rc=%d", rc);
            atomic_store(&fatal_flag, 1);
            atomic_store_explicit(&g_vcu_wake_wr_fd, -1, memory_order_release);
            wake_and_join_worker(venc_thr, &venc_arg.exited, true);
            close(wake_pipe[0]);
            close(wake_pipe[1]);
            if (usr1_installed) {
                (void)sigaction(SIGUSR1, &old_usr1, NULL);
            }
            return -rc;
        }
    }

    rc = vcu_service_send_init_handshake(svc, true);
    if (rc != 0) {
        vcu_log_msg(0, svc->log_level, "IPI_VCU_INIT handshake failed rc=%d", rc);
        atomic_store(&fatal_flag, 1);
    } else {
        init_handshake_ok = true;
    }

    while (!(*stop_flag) && atomic_load(&fatal_flag) == 0) {
        struct pollfd pfd;
        int prc;

        pfd.fd = wake_pipe[0];
        pfd.events = POLLIN;
        pfd.revents = 0;
        prc = poll(&pfd, 1, -1);
        if (prc > 0) {
            if ((pfd.revents & POLLIN) != 0) {
                uint8_t drain[32];
                while (read(wake_pipe[0], drain, sizeof(drain)) > 0) {
                }
            }
            if ((pfd.revents & (POLLERR | POLLHUP | POLLNVAL)) != 0) {
                atomic_store(&fatal_flag, 1);
                break;
            }
        } else if (prc < 0 && errno != EINTR) {
            atomic_store(&fatal_flag, 1);
            break;
        }
    }

    atomic_store_explicit(&g_vcu_wake_wr_fd, -1, memory_order_release);

    {
        if (init_handshake_ok) {
            (void)vcu_service_send_init_handshake(svc, false);
        }
        wake_and_join_worker(venc_thr, &venc_arg.exited, true);
        if (vdec_started) {
            wake_and_join_worker(vdec_thr, &vdec_arg.exited, true);
        }
    }

    close(wake_pipe[0]);
    close(wake_pipe[1]);

    if (usr1_installed) {
        (void)sigaction(SIGUSR1, &old_usr1, NULL);
    }

    vcu_service_shutdown_all(svc);
    if (rc != 0) {
        return rc;
    }
    return (atomic_load(&fatal_flag) != 0) ? -EIO : 0;
}

void vcu_service_shutdown_all(struct vcu_service *svc) {
    if (!svc) {
        return;
    }
    vdec_service_shutdown_all(&svc->vdec);
    pthread_mutex_lock(&svc->table_lock);
    for (uint32_t i = 0U; i < VCU_MAX_VENC_INSTANCES; i++) {
        struct vcu_venc_slot *slot = &svc->slots[i];
        pthread_mutex_lock(&slot->lock);
        if (slot->in_use) {
            venc_mt6789_deinit(&slot->enc);
            slot->in_use = false;
            slot->ap_inst_addr = 0ULL;
            slot->ctx_id = 0U;
        }
        pthread_mutex_unlock(&slot->lock);
    }
    pthread_mutex_unlock(&svc->table_lock);
}

void vcu_service_deinit(struct vcu_service *svc) {
    if (!svc) {
        return;
    }

    vcu_service_shutdown_all(svc);
    vdec_service_deinit(&svc->vdec);

    if (svc->hybrid_vdec.active) {
        if (svc->hybrid_vdec.ipi_handler) {
            struct share_obj term_obj;

            memset(&term_obj, 0, sizeof(term_obj));
            term_obj.id = IPI_VDEC_COMMON;
            term_obj.len = SHARE_BUF_SIZE;
            memcpy(term_obj.share_buf, "SIGTERM", 8U);
            svc->hybrid_vdec.ipi_handler(&term_obj);

            memset(&term_obj, 0, sizeof(term_obj));
            term_obj.id = IPI_VENC_COMMON;
            term_obj.len = SHARE_BUF_SIZE;
            memcpy(term_obj.share_buf, "SIGTERM", 8U);
            svc->hybrid_vdec.ipi_handler(&term_obj);
        }
        if (svc->hybrid_vdec.apps_exit) {
            svc->hybrid_vdec.apps_exit();
        }
        svc->hybrid_vdec.active = false;
    }
    if (svc->hybrid_vdec.dl_handle) {
        dlclose(svc->hybrid_vdec.dl_handle);
        memset(&svc->hybrid_vdec, 0, sizeof(svc->hybrid_vdec));
    }

    if (svc->shmem.owns_mmap && svc->shmem.base) {
        (void)munmap(svc->shmem.base, svc->shmem.total_size);
        svc->shmem.base = NULL;
    }

    if (svc->mmio_venc_base) {
        (void)munmap(svc->mmio_venc_base, MTK_VENC_HW_REG_SIZE);
        svc->mmio_venc_base = NULL;
    }
    if (svc->mmio_vdec_base) {
        (void)munmap(svc->mmio_vdec_base, MTK_VDEC_HW_REG_SIZE);
        svc->mmio_vdec_base = NULL;
    }

    for (uint32_t i = 0U; i < VCU_MAX_VENC_INSTANCES; i++) {
        pthread_mutex_destroy(&svc->slots[i].lock);
    }
    pthread_mutex_destroy(&svc->mmap_lock);
    pthread_mutex_destroy(&svc->gce_lock);
    pthread_mutex_destroy(&svc->table_lock);

    close_real_fds(svc);
}
