/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (C) 2026 iKKO MindOne Open VCU Project */

#ifndef VCU_OPEN_VCU_IPC_H
#define VCU_OPEN_VCU_IPC_H

#include <pthread.h>
#include <signal.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "vcu_uapi.h"
#include "vdec_service.h"
#include "venc_mt6789_hw.h"

#ifdef __cplusplus
extern "C" {
#endif

#define VCU_MAX_VENC_INSTANCES 10U

enum vcu_daemon_mode {
    VCU_MODE_HYBRID = 0,
    VCU_MODE_OPEN_ONLY = 1
};

struct vcu_transport_ops {
    void *ctx;
    int (*send_obj)(void *ctx, struct share_obj *obj);
    int (*get_obj)(void *ctx, struct share_obj *obj);
};

struct vcu_venc_slot {
    pthread_mutex_t lock;
    bool in_use;
    uint64_t ap_inst_addr;
    uint32_t ctx_id;
    struct venc_vsi *vsi;
    struct venc_mt6789_enc enc;
};

struct vcu_shmem_layout {
    void *base;
    size_t total_size;
    bool owns_mmap;
    struct venc_vsi *vsi_slots[VCU_MAX_VENC_INSTANCES];
    struct vcu_mtk_video_fmt *formats;
    struct vcu_mtk_codec_framesizes *framesizes;
    void *cap_common;
};

struct vcu_hybrid_vdec {
    void *dl_handle;
    void (*md32_ipi_init)(void);
    void (*apps_init)(void);
    void (*apps_exit)(void);
    void (*ipi_handler)(struct share_obj *obj);
    int *g_ctx_s_fd_cmd;
    bool active;
};

struct vcu_service {
    enum vcu_daemon_mode mode;
    enum venc_hw_backend_type hw_backend;
    int vcu_fd_init;
    int vcu_fd_venc;
    int vcu_fd_vdec;
    void *mmio_venc_base;
    void *mmio_vdec_base;
    struct vcu_transport_ops transport;
    struct venc_hw_ops hw_ops;
    struct vdec_hw_ops vdec_hw_ops;
    struct vdec_send_ops vdec_send_ops;
    struct vcu_shmem_layout shmem;
    struct vcu_hybrid_vdec hybrid_vdec;
    struct vdec_service vdec;
    uint32_t open_vdec_mask;
    bool vdec_debug;

    pthread_mutex_t table_lock;
    pthread_mutex_t gce_lock;
    pthread_mutex_t mmap_lock;
    struct vcu_venc_slot slots[VCU_MAX_VENC_INSTANCES];
    int log_level;
};

void vcu_log_msg(int level, int max_level, const char *fmt, ...);

int vcu_service_init_real(struct vcu_service *svc,
                          const char *dev_path,
                          enum vcu_daemon_mode mode,
                          enum venc_hw_backend_type hw_backend,
                          int log_level);

int vcu_service_init_real_ex(struct vcu_service *svc,
                             const char *dev_path,
                             enum vcu_daemon_mode mode,
                             enum venc_hw_backend_type hw_backend,
                             uint32_t open_vdec_mask,
                             bool vdec_debug,
                             int log_level);

int vcu_service_init_custom(struct vcu_service *svc,
                            enum vcu_daemon_mode mode,
                            const struct vcu_transport_ops *transport,
                            const struct venc_hw_ops *hw_ops,
                            void *shmem_buf,
                            size_t shmem_size,
                            int log_level);

int vcu_service_init_custom_ex(struct vcu_service *svc,
                               enum vcu_daemon_mode mode,
                               const struct vcu_transport_ops *transport,
                               const struct venc_hw_ops *hw_ops,
                               const struct vdec_hw_ops *vdec_hw_ops,
                               uint32_t open_vdec_mask,
                               void *shmem_buf,
                               size_t shmem_size,
                               int log_level);

int vcu_service_send_init_handshake(struct vcu_service *svc, bool alive);

int vcu_service_handle_ipi(struct vcu_service *svc, const struct share_obj *obj);
int vcu_service_run_loop(struct vcu_service *svc, volatile sig_atomic_t *stop_flag);
void vcu_service_notify_stop(void);

void vcu_service_shutdown_all(struct vcu_service *svc);
void vcu_service_deinit(struct vcu_service *svc);

void vcu_fill_supported_formats(struct vcu_mtk_video_fmt out[MTK_MAX_ENC_CODECS_SUPPORT]);
void vcu_fill_supported_framesizes(struct vcu_mtk_codec_framesizes out[MTK_MAX_ENC_CODECS_SUPPORT]);

#ifdef __cplusplus
}
#endif

#endif
