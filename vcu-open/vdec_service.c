/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (C) 2026 iKKO MindOne Open VCU Project */

#include "vdec_service.h"

#include <errno.h>
#include <string.h>

#include "vcu_ipc.h"
#include "vdec_h264_hw.h"
#include "vdec_hevc_hw.h"
#include "vdec_mpeg4_hw.h"
#include "vdec_vp8_hw.h"
#include "vdec_vp9_hw.h"

static const struct vdec_codec_ops *const k_vdec_codecs[] = {
    &vdec_h264_codec_ops,
    &vdec_hevc_codec_ops,
    &vdec_vp9_codec_ops,
    &vdec_vp8_codec_ops,
    &vdec_mpeg4_codec_ops,
    &vdec_h263_codec_ops
};

#define VDEC_CODEC_COUNT (sizeof(k_vdec_codecs) / sizeof(k_vdec_codecs[0]))

int vdec_parse_open_codecs(const char *spec, uint32_t *out_mask) {
    uint32_t mask = VDEC_OPEN_CODEC_NONE;
    const char *p;

    if (!spec || !out_mask) {
        return -EINVAL;
    }
    if (strcmp(spec, "none") == 0 || spec[0] == '\0') {
        *out_mask = VDEC_OPEN_CODEC_NONE;
        return 0;
    }
    if (strcmp(spec, "all") == 0) {
        *out_mask = VDEC_OPEN_CODEC_ALL;
        return 0;
    }

    p = spec;
    while (*p != '\0') {
        const char *comma = strchr(p, ',');
        size_t len = comma ? (size_t)(comma - p) : strlen(p);
        bool matched = false;

        if (len == 0U) {
            return -EINVAL;
        }
        for (size_t i = 0U; i < VDEC_CODEC_COUNT; i++) {
            if (strlen(k_vdec_codecs[i]->name) == len &&
                memcmp(p, k_vdec_codecs[i]->name, len) == 0) {
                mask |= k_vdec_codecs[i]->codec_bit;
                matched = true;
                break;
            }
        }
        if (!matched) {
            return -EINVAL;
        }
        if (!comma) {
            break;
        }
        p = comma + 1;
    }

    *out_mask = mask;
    return 0;
}

size_t vdec_service_required_shmem_bytes(void) {
    size_t fmts_sz = sizeof(struct vcu_mtk_video_fmt) * MTK_MAX_DEC_CODECS_SUPPORT;
    size_t fsizes_sz = sizeof(struct vcu_mtk_codec_framesizes) * MTK_MAX_DEC_CODECS_SUPPORT;
    size_t ivals_sz = (sizeof(struct vcu_vdec_frameintervals) + 63U) & ~((size_t)63U);
    size_t maxbuf_sz = (sizeof(struct vcu_vdec_max_buf_info) + 63U) & ~((size_t)63U);
    size_t slot_stride = 8192U;
    return fmts_sz + fsizes_sz + ivals_sz + maxbuf_sz + slot_stride * VCU_MAX_VDEC_INSTANCES;
}

bool vdec_ring_push_bs(struct vdec_ring_bs_list *list, uint64_t bs_va) {
    uint32_t idx;

    if (!list || bs_va == 0ULL) {
        return false;
    }
    if (list->read_idx >= DEC_MAX_BS_NUM ||
        list->write_idx >= DEC_MAX_BS_NUM ||
        list->count > DEC_MAX_BS_NUM) {
        list->read_idx = 0U;
        list->write_idx = 0U;
        list->count = 0U;
    }
    if (list->count >= DEC_MAX_BS_NUM) {
        return false;
    }
    idx = list->write_idx;
    list->vdec_bs_va_list[idx] = bs_va;
    list->write_idx = (idx + 1U == DEC_MAX_BS_NUM) ? 0U : (idx + 1U);
    list->count++;
    return true;
}

bool vdec_ring_push_fb(struct vdec_ring_fb_list *list, uint64_t fb_va,
                       uint64_t timestamp, uint16_t field,
                       uint16_t frame_type, uint32_t flags) {
    uint32_t idx;

    if (!list || fb_va == 0ULL) {
        return false;
    }
    if (list->read_idx >= DEC_MAX_FB_NUM ||
        list->write_idx >= DEC_MAX_FB_NUM ||
        list->count > DEC_MAX_FB_NUM) {
        list->read_idx = 0U;
        list->write_idx = 0U;
        list->count = 0U;
    }
    if (list->count >= DEC_MAX_FB_NUM) {
        return false;
    }
    idx = list->write_idx;
    list->fb_list[idx].vdec_fb_va = fb_va;
    list->fb_list[idx].timestamp = timestamp;
    list->fb_list[idx].field = field;
    list->fb_list[idx].frame_type = frame_type;
    list->fb_list[idx].flags = flags;
    list->write_idx = (idx + 1U == DEC_MAX_FB_NUM) ? 0U : (idx + 1U);
    list->count++;
    return true;
}

void vdec_fill_supported_formats(uint32_t enabled_mask,
                                 struct vcu_mtk_video_fmt out[MTK_MAX_DEC_CODECS_SUPPORT]) {
    uint32_t idx = 0U;
    static const struct vcu_mtk_video_fmt frame_fmts[] = {
        { VCU_PIX_FMT_NV12, MTK_FMT_FRAME, 1U, 0U },
        { VCU_PIX_FMT_YVU420, MTK_FMT_FRAME, 1U, 0U },
        { VCU_PIX_FMT_MM21, MTK_FMT_FRAME, 2U, 0U },
        { VCU_PIX_FMT_MTST, MTK_FMT_FRAME, 1U, 0U },
        { VCU_PIX_FMT_MTSR, MTK_FMT_FRAME, 1U, 0U }
    };

    memset(out, 0, sizeof(struct vcu_mtk_video_fmt) * MTK_MAX_DEC_CODECS_SUPPORT);

    for (size_t i = 0U; i < VDEC_CODEC_COUNT && idx < MTK_MAX_DEC_CODECS_SUPPORT; i++) {
        if ((enabled_mask & k_vdec_codecs[i]->codec_bit) != 0U) {
            out[idx].fourcc = k_vdec_codecs[i]->fourcc;
            out[idx].type = MTK_FMT_DEC;
            out[idx].num_planes = 1U;
            out[idx].reserved = 0U;
            idx++;
        }
    }

    for (size_t i = 0U; i < sizeof(frame_fmts) / sizeof(frame_fmts[0]) &&
         idx < MTK_MAX_DEC_CODECS_SUPPORT; i++) {
        out[idx++] = frame_fmts[i];
    }

    if (idx < MTK_MAX_DEC_CODECS_SUPPORT) {
        out[idx].fourcc = 0U;
        out[idx].type = 0U;
        out[idx].num_planes = 1U;
        out[idx].reserved = 0U;
    }
}

void vdec_fill_supported_framesizes(uint32_t enabled_mask,
                                    struct vcu_mtk_codec_framesizes out[MTK_MAX_DEC_CODECS_SUPPORT]) {
    uint32_t idx = 0U;

    memset(out, 0, sizeof(struct vcu_mtk_codec_framesizes) * MTK_MAX_DEC_CODECS_SUPPORT);

    for (size_t i = 0U; i < VDEC_CODEC_COUNT && idx < MTK_MAX_DEC_CODECS_SUPPORT; i++) {
        if ((enabled_mask & k_vdec_codecs[i]->codec_bit) != 0U) {
            out[idx].fourcc = k_vdec_codecs[i]->fourcc;
            out[idx].profile = k_vdec_codecs[i]->profile_mask;
            out[idx].level = k_vdec_codecs[i]->max_level;
            out[idx].reserved = 0U;
            out[idx].stepwise.min_width = k_vdec_codecs[i]->min_w;
            out[idx].stepwise.max_width = k_vdec_codecs[i]->max_w;
            out[idx].stepwise.step_width = k_vdec_codecs[i]->step_w;
            out[idx].stepwise.min_height = k_vdec_codecs[i]->min_h;
            out[idx].stepwise.max_height = k_vdec_codecs[i]->max_h;
            out[idx].stepwise.step_height = k_vdec_codecs[i]->step_h;
            idx++;
        }
    }
}

void vdec_fill_frameintervals(struct vcu_vdec_frameintervals *out) {
    if (!out) {
        return;
    }
    memset(out, 0, sizeof(*out));
    out->fourcc = VCU_PIX_FMT_H264;
    out->width = 2560U;
    out->height = 1440U;
    out->stepwise.min.numerator = 1U;
    out->stepwise.min.denominator = 120U;
    out->stepwise.max.numerator = 1U;
    out->stepwise.max.denominator = 1U;
    out->stepwise.step.numerator = 1U;
    out->stepwise.step.denominator = 120U;
}

void vdec_fill_max_buf_info(struct vcu_vdec_max_buf_info *out) {
    if (!out) {
        return;
    }
    memset(out, 0, sizeof(*out));
    out->pixelformat = VCU_PIX_FMT_NV12;
    out->max_width = 2560U;
    out->max_height = 1440U;
    out->max_internal_buf_size = 2560U * 1440U * 3U / 2U;
    out->max_dpb_count = 16U;
    out->max_frame_buf_size = 2560U * 1440U * 3U / 2U;
}

int vdec_service_init(struct vdec_service *svc,
                      uint32_t enabled_mask,
                      const struct vdec_send_ops *transport,
                      const struct vdec_hw_ops *hw_ops,
                      const struct vdec_shmem_region *shmem,
                      int log_level) {
    if (!svc || !transport || !transport->send_msg || !hw_ops || !shmem) {
        return -EINVAL;
    }
    for (uint32_t i = 0U; i < VCU_MAX_VDEC_INSTANCES; i++) {
        if (!shmem->vsi_slots[i]) {
            return -EINVAL;
        }
    }

    memset(svc, 0, sizeof(*svc));
    svc->enabled_mask = enabled_mask;
    svc->transport = *transport;
    svc->hw_ops = *hw_ops;
    svc->shmem = *shmem;
    svc->log_level = log_level;

    pthread_mutex_init(&svc->table_lock, NULL);
    for (uint32_t i = 0U; i < VCU_MAX_VDEC_INSTANCES; i++) {
        pthread_mutex_init(&svc->slots[i].lock, NULL);
        svc->slots[i].in_use = false;
        svc->slots[i].vsi = shmem->vsi_slots[i];
    }

    if (shmem->has_caps) {
        if (shmem->formats) {
            vdec_fill_supported_formats(enabled_mask, shmem->formats);
        }
        if (shmem->framesizes) {
            vdec_fill_supported_framesizes(enabled_mask, shmem->framesizes);
        }
        if (shmem->frameintervals) {
            vdec_fill_frameintervals(shmem->frameintervals);
        }
        if (shmem->max_buf_info) {
            vdec_fill_max_buf_info(shmem->max_buf_info);
        }
    }

    svc->initialized = true;
    return 0;
}

void vdec_service_shutdown_all(struct vdec_service *svc) {
    if (!svc || !svc->initialized) {
        return;
    }
    pthread_mutex_lock(&svc->table_lock);
    for (uint32_t i = 0U; i < VCU_MAX_VDEC_INSTANCES; i++) {
        struct vdec_slot *slot = &svc->slots[i];
        pthread_mutex_lock(&slot->lock);
        if (slot->in_use) {
            if (slot->codec && slot->codec->deinit && slot->codec_priv) {
                slot->codec->deinit(slot->codec_priv);
            }
            slot->codec = NULL;
            slot->codec_priv = NULL;
            slot->in_use = false;
            slot->ap_inst_addr = 0ULL;
            slot->ctx_id = 0U;
        }
        pthread_mutex_unlock(&slot->lock);
    }
    pthread_mutex_unlock(&svc->table_lock);
}

void vdec_service_deinit(struct vdec_service *svc) {
    if (!svc || !svc->initialized) {
        return;
    }
    vdec_service_shutdown_all(svc);
    for (uint32_t i = 0U; i < VCU_MAX_VDEC_INSTANCES; i++) {
        pthread_mutex_destroy(&svc->slots[i].lock);
    }
    pthread_mutex_destroy(&svc->table_lock);
    svc->initialized = false;
}

static struct vdec_slot *find_slot_locked(struct vdec_service *svc, uint64_t vcu_inst_addr) {
    if (vcu_inst_addr == 0ULL) {
        return NULL;
    }
    for (uint32_t i = 0U; i < VCU_MAX_VDEC_INSTANCES; i++) {
        if (svc->slots[i].in_use &&
            (uint64_t)(uintptr_t)svc->slots[i].vsi == vcu_inst_addr) {
            return &svc->slots[i];
        }
    }
    return NULL;
}

bool vdec_service_owns_inst(struct vdec_service *svc, uint64_t vcu_inst_addr) {
    bool owned = false;

    if (!svc || !svc->initialized || vcu_inst_addr == 0ULL) {
        return false;
    }
    pthread_mutex_lock(&svc->table_lock);
    owned = (find_slot_locked(svc, vcu_inst_addr) != NULL);
    pthread_mutex_unlock(&svc->table_lock);
    return owned;
}

int vdec_service_probe_open_codec(struct vdec_service *svc,
                                  uint64_t ap_inst_addr,
                                  uint32_t ctx_id,
                                  const struct vdec_codec_ops **out_codec) {
    if (!svc || !svc->initialized || !out_codec || !svc->hw_ops.check_codec_id) {
        return -EINVAL;
    }
    *out_codec = NULL;

    for (size_t i = 0U; i < VDEC_CODEC_COUNT; i++) {
        const struct vdec_codec_ops *c = k_vdec_codecs[i];
        if ((svc->enabled_mask & c->codec_bit) == 0U) {
            continue;
        }
        int rc = svc->hw_ops.check_codec_id(svc->hw_ops.ctx, ap_inst_addr, ctx_id,
                                            c->codec_id, 0);
        if (rc == 0) {
            *out_codec = c;
            return 0;
        }
    }
    return -ENOENT;
}

static int handle_query_cap(struct vdec_service *svc, const struct share_obj *obj) {
    struct vdec_ap_ipi_query_cap req;
    struct vdec_vcu_ipi_query_cap_ack ack;

    if (obj->len < sizeof(req)) {
        return -EINVAL;
    }
    memcpy(&req, obj->share_buf, sizeof(req));
    memset(&ack, 0, sizeof(ack));

    ack.msg_id = VCU_IPIMSG_DEC_QUERY_CAP_DONE;
    ack.ctx_id = req.ctx_id;
    ack.ap_inst_addr = req.ap_inst_addr;
    ack.ap_data_addr = req.ap_data_addr;
    ack.id = req.id;
    ack.status = VDEC_IPI_MSG_STATUS_FAIL;

    if (svc->shmem.has_caps) {
        if (req.id == GET_PARAM_VDEC_CAP_SUPPORTED_FORMATS && svc->shmem.formats) {
            vdec_fill_supported_formats(svc->enabled_mask, svc->shmem.formats);
            ack.vcu_data_addr = (uint64_t)(uintptr_t)svc->shmem.formats;
            ack.status = VDEC_IPI_MSG_STATUS_OK;
        } else if (req.id == GET_PARAM_VDEC_CAP_FRAME_SIZES && svc->shmem.framesizes) {
            vdec_fill_supported_framesizes(svc->enabled_mask, svc->shmem.framesizes);
            ack.vcu_data_addr = (uint64_t)(uintptr_t)svc->shmem.framesizes;
            ack.status = VDEC_IPI_MSG_STATUS_OK;
        } else if (req.id == GET_PARAM_VDEC_CAP_FRAMEINTERVALS && svc->shmem.frameintervals) {
            vdec_fill_frameintervals(svc->shmem.frameintervals);
            ack.vcu_data_addr = (uint64_t)(uintptr_t)svc->shmem.frameintervals;
            ack.status = VDEC_IPI_MSG_STATUS_OK;
        } else if (req.id == GET_PARAM_VDEC_CAP_MAX_BUF_INFO && svc->shmem.max_buf_info) {
            vdec_fill_max_buf_info(svc->shmem.max_buf_info);
            ack.vcu_data_addr = (uint64_t)(uintptr_t)svc->shmem.max_buf_info;
            ack.status = VDEC_IPI_MSG_STATUS_OK;
        }
    }

    return svc->transport.send_msg(svc->transport.ctx, &ack, (uint32_t)sizeof(ack));
}

int vdec_service_handle_init_with_codec(struct vdec_service *svc,
                                        const struct vdec_ap_ipi_init *req,
                                        const struct vdec_codec_ops *codec) {
    struct vdec_vcu_ipi_init_ack ack;
    struct vdec_slot *slot = NULL;
    int rc;

    memset(&ack, 0, sizeof(ack));
    ack.msg_id = VCU_IPIMSG_DEC_INIT_DONE;
    ack.ctx_id = req->ctx_id;
    ack.ap_inst_addr = req->ap_inst_addr;
    ack.status = VDEC_IPI_MSG_STATUS_FAIL;

    if (!codec || !codec->init) {
        ack.status = VDEC_IPI_MSG_STATUS_INVALID_ID;
        return svc->transport.send_msg(svc->transport.ctx, &ack, (uint32_t)sizeof(ack));
    }

    pthread_mutex_lock(&svc->table_lock);
    for (uint32_t i = 0U; i < VCU_MAX_VDEC_INSTANCES; i++) {
        if (!svc->slots[i].in_use) {
            slot = &svc->slots[i];
            slot->in_use = true;
            slot->ap_inst_addr = req->ap_inst_addr;
            slot->ctx_id = req->ctx_id;
            break;
        }
    }
    pthread_mutex_unlock(&svc->table_lock);

    if (!slot) {
        ack.status = VDEC_IPI_MSG_STATUS_MAX_INST;
        return svc->transport.send_msg(svc->transport.ctx, &ack, (uint32_t)sizeof(ack));
    }

    pthread_mutex_lock(&slot->lock);
    memset(slot->vsi, 0, sizeof(*slot->vsi));
    slot->vsi->ctx_id = req->ctx_id;
    slot->vsi->codec_fmt = codec->fourcc;
    slot->vsi->input_driven = 0U;
    slot->vsi->output_async = 0U;

    rc = codec->init(&slot->codec_priv, &svc->hw_ops, req->ap_inst_addr, req->ctx_id);
    if (rc == 0) {
        slot->codec = codec;
    }
    pthread_mutex_unlock(&slot->lock);

    if (rc != 0) {
        pthread_mutex_lock(&svc->table_lock);
        slot->in_use = false;
        slot->ap_inst_addr = 0ULL;
        slot->ctx_id = 0U;
        pthread_mutex_unlock(&svc->table_lock);
        return svc->transport.send_msg(svc->transport.ctx, &ack, (uint32_t)sizeof(ack));
    }

    ack.status = VDEC_IPI_MSG_STATUS_OK;
    ack.vcu_inst_addr = (uint64_t)(uintptr_t)slot->vsi;
    vcu_log_msg(2, svc->log_level, "open vdec init ctx=%u codec=%s vsi=0x%llx",
                req->ctx_id, codec->name, (unsigned long long)ack.vcu_inst_addr);
    return svc->transport.send_msg(svc->transport.ctx, &ack, (uint32_t)sizeof(ack));
}

static int handle_init(struct vdec_service *svc, const struct share_obj *obj) {
    struct vdec_ap_ipi_init req;
    const struct vdec_codec_ops *codec = NULL;

    if (obj->len < sizeof(req)) {
        return -EINVAL;
    }
    memcpy(&req, obj->share_buf, sizeof(req));
    (void)vdec_service_probe_open_codec(svc, req.ap_inst_addr, req.ctx_id, &codec);
    return vdec_service_handle_init_with_codec(svc, &req, codec);
}

static int handle_start(struct vdec_service *svc, const struct share_obj *obj) {
    struct vdec_ap_ipi_dec_start req;
    struct vdec_vcu_ipi_ack ack;
    struct vdec_slot *slot;
    int rc;

    if (obj->len < sizeof(req)) {
        return -EINVAL;
    }
    memcpy(&req, obj->share_buf, sizeof(req));
    memset(&ack, 0, sizeof(ack));

    ack.msg_id = VCU_IPIMSG_DEC_START_DONE;
    ack.ctx_id = req.ctx_id;
    ack.status = VDEC_IPI_MSG_STATUS_FAIL;

    pthread_mutex_lock(&svc->table_lock);
    slot = find_slot_locked(svc, req.vcu_inst_addr);
    if (!slot) {
        pthread_mutex_unlock(&svc->table_lock);
        ack.ap_inst_addr = req.ctx_id;
        return svc->transport.send_msg(svc->transport.ctx, &ack, (uint32_t)sizeof(ack));
    }
    pthread_mutex_lock(&slot->lock);
    pthread_mutex_unlock(&svc->table_lock);

    ack.ap_inst_addr = slot->ap_inst_addr;
    if (slot->codec && slot->codec->start) {
        rc = slot->codec->start(slot->codec_priv, slot->vsi, req.data);
        if (rc != 0) {
            vcu_log_msg(0, svc->log_level, "open vdec start failed ctx=%u rc=%d bs_dma=0x%llx fb_va=0x%llx fb_dma0=0x%llx d0=%u",
                        req.ctx_id, rc, (unsigned long long)slot->vsi->dec.bs_dma,
                        (unsigned long long)slot->vsi->dec.vdec_fb_va,
                        (unsigned long long)slot->vsi->dec.fb_dma[0], req.data[0]);
        }
        ack.status = (rc == 0) ? VDEC_IPI_MSG_STATUS_OK : VDEC_IPI_MSG_STATUS_FAIL;
    }
    pthread_mutex_unlock(&slot->lock);

    return svc->transport.send_msg(svc->transport.ctx, &ack, (uint32_t)sizeof(ack));
}

static int handle_set_param(struct vdec_service *svc, const struct share_obj *obj) {
    struct vdec_ap_ipi_set_param req;
    struct vdec_vcu_ipi_ack ack;
    struct vdec_slot *slot;
    int rc = 0;

    if (obj->len < sizeof(req)) {
        return -EINVAL;
    }
    memcpy(&req, obj->share_buf, sizeof(req));
    memset(&ack, 0, sizeof(ack));

    ack.msg_id = VCU_IPIMSG_DEC_SET_PARAM_DONE;
    ack.ctx_id = req.ctx_id;
    ack.status = VDEC_IPI_MSG_STATUS_FAIL;

    pthread_mutex_lock(&svc->table_lock);
    slot = find_slot_locked(svc, req.vcu_inst_addr);
    if (!slot) {
        pthread_mutex_unlock(&svc->table_lock);
        ack.ap_inst_addr = req.ctx_id;
        return svc->transport.send_msg(svc->transport.ctx, &ack, (uint32_t)sizeof(ack));
    }
    pthread_mutex_lock(&slot->lock);
    pthread_mutex_unlock(&svc->table_lock);

    ack.ap_inst_addr = slot->ap_inst_addr;
    if (slot->codec && slot->codec->set_param) {
        rc = slot->codec->set_param(slot->codec_priv, slot->vsi, req.id, req.data);
    }
    pthread_mutex_unlock(&slot->lock);

    ack.status = (rc == 0) ? VDEC_IPI_MSG_STATUS_OK : VDEC_IPI_MSG_STATUS_FAIL;
    return svc->transport.send_msg(svc->transport.ctx, &ack, (uint32_t)sizeof(ack));
}

static int handle_reset(struct vdec_service *svc, const struct share_obj *obj) {
    struct vdec_ap_ipi_cmd req;
    struct vdec_vcu_ipi_ack ack;
    struct vdec_slot *slot;
    int rc = 0;

    if (obj->len < sizeof(req)) {
        return -EINVAL;
    }
    memcpy(&req, obj->share_buf, sizeof(req));
    memset(&ack, 0, sizeof(ack));

    ack.msg_id = VCU_IPIMSG_DEC_RESET_DONE;
    ack.ctx_id = req.ctx_id;
    ack.status = VDEC_IPI_MSG_STATUS_FAIL;

    pthread_mutex_lock(&svc->table_lock);
    slot = find_slot_locked(svc, req.vcu_inst_addr);
    if (!slot) {
        pthread_mutex_unlock(&svc->table_lock);
        ack.ap_inst_addr = req.ctx_id;
        return svc->transport.send_msg(svc->transport.ctx, &ack, (uint32_t)sizeof(ack));
    }
    pthread_mutex_lock(&slot->lock);
    pthread_mutex_unlock(&svc->table_lock);

    ack.ap_inst_addr = slot->ap_inst_addr;
    if (slot->codec && slot->codec->reset) {
        rc = slot->codec->reset(slot->codec_priv, slot->vsi, req.drain_type);
    }
    pthread_mutex_unlock(&slot->lock);

    ack.status = (rc == 0) ? VDEC_IPI_MSG_STATUS_OK : VDEC_IPI_MSG_STATUS_FAIL;
    return svc->transport.send_msg(svc->transport.ctx, &ack, (uint32_t)sizeof(ack));
}

static int handle_deinit(struct vdec_service *svc, const struct share_obj *obj) {
    struct vdec_ap_ipi_cmd req;
    struct vdec_vcu_ipi_ack ack;
    struct vdec_slot *slot;

    if (obj->len < sizeof(req)) {
        return -EINVAL;
    }
    memcpy(&req, obj->share_buf, sizeof(req));
    memset(&ack, 0, sizeof(ack));

    ack.msg_id = VCU_IPIMSG_DEC_DEINIT_DONE;
    ack.ctx_id = req.ctx_id;
    ack.status = VDEC_IPI_MSG_STATUS_OK;

    pthread_mutex_lock(&svc->table_lock);
    slot = find_slot_locked(svc, req.vcu_inst_addr);
    if (!slot) {
        pthread_mutex_unlock(&svc->table_lock);
        ack.ap_inst_addr = req.ctx_id;
        ack.status = VDEC_IPI_MSG_STATUS_FAIL;
        return svc->transport.send_msg(svc->transport.ctx, &ack, (uint32_t)sizeof(ack));
    }
    pthread_mutex_lock(&slot->lock);
    slot->in_use = false;
    pthread_mutex_unlock(&svc->table_lock);

    ack.ap_inst_addr = slot->ap_inst_addr;
    if (slot->codec && slot->codec->deinit && slot->codec_priv) {
        slot->codec->deinit(slot->codec_priv);
    }
    slot->codec = NULL;
    slot->codec_priv = NULL;
    memset(slot->vsi, 0, sizeof(*slot->vsi));
    slot->ap_inst_addr = 0ULL;
    slot->ctx_id = 0U;
    pthread_mutex_unlock(&slot->lock);

    return svc->transport.send_msg(svc->transport.ctx, &ack, (uint32_t)sizeof(ack));
}

int vdec_service_handle_ipi(struct vdec_service *svc, const struct share_obj *obj) {
    uint32_t msg_id;

    if (!svc || !svc->initialized || !obj) {
        return -EINVAL;
    }
    if (obj->len < sizeof(uint32_t) || obj->len > SHARE_BUF_SIZE) {
        return -EINVAL;
    }
    memcpy(&msg_id, obj->share_buf, sizeof(msg_id));

    switch (msg_id) {
    case AP_IPIMSG_DEC_QUERY_CAP:
        return handle_query_cap(svc, obj);
    case AP_IPIMSG_DEC_INIT:
        return handle_init(svc, obj);
    case AP_IPIMSG_DEC_START:
        return handle_start(svc, obj);
    case AP_IPIMSG_DEC_SET_PARAM:
        return handle_set_param(svc, obj);
    case AP_IPIMSG_DEC_RESET:
        return handle_reset(svc, obj);
    case AP_IPIMSG_DEC_DEINIT:
        return handle_deinit(svc, obj);
    default:
        vcu_log_msg(1, svc->log_level, "unsupported VDEC msg_id=0x%x len=%u",
                    msg_id, obj->len);
        return -EINVAL;
    }
}
