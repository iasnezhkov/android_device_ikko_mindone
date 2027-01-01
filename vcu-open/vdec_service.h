/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (C) 2026 iKKO MindOne Open VCU Project */

#ifndef VCU_OPEN_VDEC_SERVICE_H
#define VCU_OPEN_VDEC_SERVICE_H

#include <pthread.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "vcu_uapi.h"
#include "vdec_hw_common.h"

#ifdef __cplusplus
extern "C" {
#endif

#define VCU_MAX_VDEC_INSTANCES 16U
#define VDEC_OPEN_CODEC_NONE 0U
#define VDEC_OPEN_CODEC_H264 (1U << 0)
#define VDEC_OPEN_CODEC_HEVC (1U << 1)
#define VDEC_OPEN_CODEC_VP9 (1U << 2)
#define VDEC_OPEN_CODEC_VP8 (1U << 3)
#define VDEC_OPEN_CODEC_MPEG4 (1U << 4)
#define VDEC_OPEN_CODEC_H263 (1U << 5)
#define VDEC_OPEN_CODEC_ALL \
    (VDEC_OPEN_CODEC_H264 | VDEC_OPEN_CODEC_HEVC | VDEC_OPEN_CODEC_VP9 | \
     VDEC_OPEN_CODEC_VP8 | VDEC_OPEN_CODEC_MPEG4 | VDEC_OPEN_CODEC_H263)

struct vdec_codec_ops {
    const char *name;
    int32_t codec_id;
    uint32_t codec_bit;
    uint32_t fourcc;
    uint32_t profile_mask;
    uint32_t max_level;
    uint32_t min_w;
    uint32_t max_w;
    uint32_t step_w;
    uint32_t min_h;
    uint32_t max_h;
    uint32_t step_h;
    int (*init)(void **out_priv, const struct vdec_hw_ops *hw_ops,
                uint64_t ap_inst_addr, uint32_t ctx_id);
    int (*start)(void *priv, struct vdec_vsi *vsi, const uint32_t data[6]);
    int (*set_param)(void *priv, struct vdec_vsi *vsi, uint32_t id, const uint32_t data[10]);
    int (*reset)(void *priv, struct vdec_vsi *vsi, uint32_t drain_type);
    void (*deinit)(void *priv);
};

struct vdec_send_ops {
    void *ctx;
    int (*send_msg)(void *ctx, void *msg, uint32_t len);
};

struct vdec_shmem_region {
    struct vdec_vsi *vsi_slots[VCU_MAX_VDEC_INSTANCES];
    struct vcu_mtk_video_fmt *formats;
    struct vcu_mtk_codec_framesizes *framesizes;
    struct vcu_vdec_frameintervals *frameintervals;
    struct vcu_vdec_max_buf_info *max_buf_info;
    bool has_caps;
};

struct vdec_slot {
    pthread_mutex_t lock;
    bool in_use;
    uint64_t ap_inst_addr;
    uint32_t ctx_id;
    const struct vdec_codec_ops *codec;
    void *codec_priv;
    struct vdec_vsi *vsi;
};

struct vdec_service {
    bool initialized;
    uint32_t enabled_mask;
    struct vdec_send_ops transport;
    struct vdec_hw_ops hw_ops;
    struct vdec_shmem_region shmem;
    pthread_mutex_t table_lock;
    struct vdec_slot slots[VCU_MAX_VDEC_INSTANCES];
    int log_level;
};

int vdec_parse_open_codecs(const char *spec, uint32_t *out_mask);

size_t vdec_service_required_shmem_bytes(void);

int vdec_service_init(struct vdec_service *svc,
                      uint32_t enabled_mask,
                      const struct vdec_send_ops *transport,
                      const struct vdec_hw_ops *hw_ops,
                      const struct vdec_shmem_region *shmem,
                      int log_level);

void vdec_service_shutdown_all(struct vdec_service *svc);
void vdec_service_deinit(struct vdec_service *svc);

bool vdec_service_owns_inst(struct vdec_service *svc, uint64_t vcu_inst_addr);
int vdec_service_probe_open_codec(struct vdec_service *svc,
                                  uint64_t ap_inst_addr,
                                  uint32_t ctx_id,
                                  const struct vdec_codec_ops **out_codec);

int vdec_service_handle_ipi(struct vdec_service *svc, const struct share_obj *obj);
int vdec_service_handle_init_with_codec(struct vdec_service *svc,
                                        const struct vdec_ap_ipi_init *req,
                                        const struct vdec_codec_ops *codec);

void vdec_fill_supported_formats(uint32_t enabled_mask,
                                 struct vcu_mtk_video_fmt out[MTK_MAX_DEC_CODECS_SUPPORT]);
void vdec_fill_supported_framesizes(uint32_t enabled_mask,
                                    struct vcu_mtk_codec_framesizes out[MTK_MAX_DEC_CODECS_SUPPORT]);
void vdec_fill_frameintervals(struct vcu_vdec_frameintervals *out);
void vdec_fill_max_buf_info(struct vcu_vdec_max_buf_info *out);

bool vdec_ring_push_bs(struct vdec_ring_bs_list *list, uint64_t bs_va);
bool vdec_ring_push_fb(struct vdec_ring_fb_list *list, uint64_t fb_va,
                       uint64_t timestamp, uint16_t field,
                       uint16_t frame_type, uint32_t flags);

#ifdef __cplusplus
}
#endif

#endif
