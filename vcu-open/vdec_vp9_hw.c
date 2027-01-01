/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (C) 2026 iKKO MindOne Open VCU Project */

#include "vdec_vp9_hw.h"

#include <errno.h>
#include <stdlib.h>
#include <string.h>

#include "vcu_ipc.h"
#include "vdec_hw_common.h"
#include "vdec_vp9_parse.h"

#define VP9_POOL_SIZE 16U
#define VP9_TILE_INFO_BUF_SIZE 4096U
#define VP9_BS_STAGE_INIT_SIZE (512U * 1024U)
#define VP9_BS_TAIL_PAD 0x200U

#define VP9_REG_VLD_TILE_CFG (VDEC_VLD_OFF + 0x140U)
#define VP9_REG_BS2_BSA (VDEC_VP8VLD2_OFF + 0x0B4U)
#define VP9_REG_BS2_BEA (VDEC_VP8VLD2_OFF + 0x0B8U)
#define VP9_REG_BS2_MISC_CTL (VDEC_VP8VLD2_OFF + 0x0ECU)
#define VP9_REG_BS2_TILE_CFG (VDEC_VP8VLD2_OFF + 0x140U)

#define VP9_REG_VLDTOP_TILE_ADDR (VDEC_VLDTOP_OFF + 0x0B8U)
#define VP9_REG_VLDTOP_SEG_RD_ADDR (VDEC_VLDTOP_OFF + 0x118U)
#define VP9_REG_VLDTOP_SEG_WR_ADDR (VDEC_VLDTOP_OFF + 0x11CU)
#define VP9_REG_VLDTOP_SEG_PREFETCH (VDEC_VLDTOP_OFF + 0x124U)
#define VP9_REG_VLDTOP_WDMA_CTL (VDEC_VLDTOP_OFF + 0x188U)

#define VP9_REG_MISC_BRK_CTL (VDEC_MISC_OFF + 0x100U)
#define VP9_REG_MISC_BRK_STAT (VDEC_MISC_OFF + 0x104U)
#define VP9_REG_MISC_ULTRA_1F0 (VDEC_MISC_OFF + 0x1F0U)

#define VP9_REG_MV_WR_ADDR (VDEC_AVCMV_OFF + 0x20CU)
#define VP9_REG_MV_RD_ADDR (VDEC_AVCMV_OFF + 0x3C0U)
#define VP9_REG_MV_MVP_EN (VDEC_AVCMV_OFF + 0x3C4U)

#define VP9_REG_MC_PIC_W (VDEC_MC_OFF + 0x208U)
#define VP9_REG_MC_PIC_H (VDEC_MC_OFF + 0x20CU)
#define VP9_REG_MC_PP_EN (VDEC_MC_OFF + 0x220U)
#define VP9_REG_MC_OUT_Y (VDEC_MC_OFF + 0x224U)
#define VP9_REG_MC_OUT_C (VDEC_MC_OFF + 0x228U)
#define VP9_REG_MC_OUT_PITCH (VDEC_MC_OFF + 0x22CU)
#define VP9_REG_MC_PP_CFG0 (VDEC_MC_OFF + 0x238U)
#define VP9_REG_MC_PP_CFG1 (VDEC_MC_OFF + 0x250U)
#define VP9_REG_MC_MB_X_MAX (VDEC_MC_OFF + 0x260U)
#define VP9_REG_MC_MB_Y_MAX (VDEC_MC_OFF + 0x264U)
#define VP9_REG_MC_UFO_EN (VDEC_MC_OFF + 0xA60U)
#define VP9_REG_MC_REF0_Y (VDEC_MC_OFF + 0xD28U)
#define VP9_REG_MC_REF0_C (VDEC_MC_OFF + 0xD34U)
#define VP9_REG_MC_REF0_STEP (VDEC_MC_OFF + 0xD40U)
#define VP9_REG_MC_REF0_UMV (VDEC_MC_OFF + 0xD4CU)
#define VP9_REG_MC_REF0_SFX (VDEC_MC_OFF + 0xD58U)
#define VP9_REG_MC_REF0_PITCH (VDEC_MC_OFF + 0xD70U)
#define VP9_REG_MC_MAX_RRF (VDEC_MC_OFF + 0xD7CU)
#define VP9_REG_MC_SCALE_EN (VDEC_MC_OFF + 0xD80U)
#define VP9_REG_MC_MI_DIMS (VDEC_MC_OFF + 0xD88U)

#define VP9_REG_PP_LF_CFG (VDEC_PP_OFF + 0x0D8U)
#define VP9_REG_PP_LF_REF_DELTA (VDEC_PP_OFF + 0x0DCU)
#define VP9_REG_PP_LF_MODE_DELTA (VDEC_PP_OFF + 0x0E0U)
#define VP9_REG_PP_SEG_LF_EN (VDEC_PP_OFF + 0x0E4U)
#define VP9_REG_PP_SEG_LF_LO (VDEC_PP_OFF + 0x0E8U)
#define VP9_REG_PP_SEG_LF_HI (VDEC_PP_OFF + 0x0ECU)
#define VP9_REG_PP_PIC_WH (VDEC_PP_OFF + 0x0F0U)
#define VP9_REG_PP_SQT_EN (VDEC_PP_OFF + 0x504U)
#define VP9_REG_PP_LOSSLESS (VDEC_PP_OFF + 0x9C0U)

#define VP9_REG_VLD_BS_PEEK (VDEC_VP9VLD_OFF + 0x000U)
#define VP9_REG_VLD_BS_SHIFT8 (VDEC_VP9VLD_OFF + 0x020U)
#define VP9_REG_VLD_BOOL_BIT (VDEC_VP9VLD_OFF + 0x084U)
#define VP9_REG_VLD_BOOL_LIT2 (VDEC_VP9VLD_OFF + 0x088U)
#define VP9_REG_VLD_EN (VDEC_VP9VLD_OFF + 0x0A4U)
#define VP9_REG_VLD_HDR0 (VDEC_VP9VLD_OFF + 0x0A8U)
#define VP9_REG_VLD_HDR1 (VDEC_VP9VLD_OFF + 0x0ACU)
#define VP9_REG_VLD_PIC_INFO (VDEC_VP9VLD_OFF + 0x0B0U)
#define VP9_REG_VLD_TX_MODE (VDEC_VP9VLD_OFF + 0x0B4U)
#define VP9_REG_VLD_TRIG (VDEC_VP9VLD_OFF + 0x0B8U)
#define VP9_REG_VLD_TILE_MODE (VDEC_VP9VLD_OFF + 0x0BCU)
#define VP9_REG_VLD_TILE_DIMS (VDEC_VP9VLD_OFF + 0x0C4U)
#define VP9_REG_VLD_PROB_UPD_TRIG (VDEC_VP9VLD_OFF + 0x0C8U)
#define VP9_REG_VLD_PROB_UPD_DONE (VDEC_VP9VLD_OFF + 0x0CCU)
#define VP9_REG_VLD_TILE_IDX (VDEC_VP9VLD_OFF + 0x100U)
#define VP9_REG_VLD_TILE_DATA (VDEC_VP9VLD_OFF + 0x104U)
#define VP9_REG_VLD_INIT_BOOL (VDEC_VP9VLD_OFF + 0x110U)
#define VP9_REG_VLD_BITS_CNT (VDEC_VP9VLD_OFF + 0x138U)
#define VP9_REG_VLD_BITS_RST (VDEC_VP9VLD_OFF + 0x144U)
#define VP9_REG_VLD_ERR_STAT (VDEC_VP9VLD_OFF + 0x15CU)
#define VP9_REG_VLD_PROB0_ADDR (VDEC_VP9VLD_OFF + 0x198U)
#define VP9_REG_VLD_PROB0_DATA (VDEC_VP9VLD_OFF + 0x19CU)
#define VP9_REG_VLD_PROB1_ADDR (VDEC_VP9VLD_OFF + 0x1A0U)
#define VP9_REG_VLD_PROB1_DATA (VDEC_VP9VLD_OFF + 0x1A4U)
#define VP9_REG_VLD_CNT_CLR (VDEC_VP9VLD_OFF + 0x1A8U)
#define VP9_REG_VLD_WDMA_MODE (VDEC_VP9VLD_OFF + 0x1DCU)
#define VP9_REG_VLD_WDMA_ADDR (VDEC_VP9VLD_OFF + 0x1E0U)
#define VP9_REG_VLD_WDMA_TRIG (VDEC_VP9VLD_OFF + 0x1E8U)
#define VP9_REG_VLD_WDMA_DONE (VDEC_VP9VLD_OFF + 0x1ECU)
#define VP9_REG_VLD_SEG_TREE0 (VDEC_VP9VLD_OFF + 0x1F0U)
#define VP9_REG_VLD_SEG_TREE1 (VDEC_VP9VLD_OFF + 0x1F4U)
#define VP9_REG_VLD_SEG_PRED (VDEC_VP9VLD_OFF + 0x1F8U)

struct vp9_fb_slot {
    bool in_use;
    bool is_internal;
    bool displayed;
    uint32_t ref_cnt;
    uint64_t fb_va;
    uint64_t y_dma;
    uint64_t c_dma;
    uint32_t pic_w;
    uint32_t pic_h;
    uint32_t buf_w;
    uint32_t buf_h;
    uint32_t num_planes;
    uint64_t timestamp;
    struct vdec_mva_buf internal_mva;
};

struct vdec_vp9_ctx {
    struct vdec_hw_ops hw;
    uint64_t ap_inst_addr;
    uint32_t ctx_id;

    bool header_parsed;
    bool wait_key_frame;
    bool got_key_frame;
    uint32_t decode_mode;
    uint32_t capture_fourcc;
    uint32_t capture_num_planes;

    uint32_t cfg_pic_w;
    uint32_t cfg_pic_h;
    uint32_t cfg_buf_w;
    uint32_t cfg_buf_h;

    uint32_t prev_w;
    uint32_t prev_h;
    bool prev_show_frame;
    bool prev_frame_key;

    struct vdec_vp9_lf_state lf;
    struct vdec_vp9_seg_state seg;
    struct vdec_vp9_frame_ctx frame_contexts[VDEC_VP9_FRAME_CONTEXTS];

    struct vp9_fb_slot pool[VP9_POOL_SIZE];
    int32_t ref_frame_map[VDEC_VP9_NUM_REF_FRAMES];

    bool bufs_allocated;
    uint32_t mv_buf_size;
    uint32_t seg_id_buf_size;
    struct vdec_mva_buf mv_buf;
    struct vdec_mva_buf tile_info_buf;
    struct vdec_mva_buf seg_id_buf;
    struct vdec_mva_buf count_tbl_buf;
    struct vdec_mva_buf bs_stage;
    uint8_t *bs_scratch;
    uint32_t bs_scratch_cap;
    uint8_t count_tbl_cache[VDEC_VP9_COUNT_TBL_SIZE];
};

static uint32_t vp9_align_up(uint32_t v, uint32_t a) {
    return (v + a - 1U) & ~(a - 1U);
}

static uint32_t vp9_calc_mv_size(uint32_t buf_w, uint32_t buf_h) {
    uint32_t sb_w = (buf_w + 63U) >> 6;
    uint32_t sb_h = (buf_h + 63U) >> 6;

    return vp9_align_up(sb_w * sb_h * 0x480U + 0x900U, 4096U);
}

static uint32_t vp9_calc_seg_size(uint32_t buf_w, uint32_t buf_h) {
    uint32_t sb_w = (buf_w + 63U) >> 6;
    uint32_t sb_h = (buf_h + 63U) >> 6;

    return vp9_align_up(sb_w * sb_h * 32U + 256U, 4096U);
}

static int vp9_alloc_uncached_mva(struct vdec_vp9_ctx *h, uint32_t size,
                                  bool keep_mapped, struct vdec_mva_buf *out) {
    int rc;

    if (!h->hw.alloc_mva) {
        return -EINVAL;
    }
    rc = h->hw.alloc_mva(h->hw.ctx, size, true, false, out);
    if (rc != 0) {
        return rc;
    }
    if (out->cpu_va) {
        memset(out->cpu_va, 0, out->size);
        vdec_hw_wc_barrier();
        if (!keep_mapped && h->hw.unmap_iova) {
            h->hw.unmap_iova(h->hw.ctx, out->cpu_va, out->size);
            out->cpu_va = NULL;
        }
    }
    return 0;
}

static void vp9_free_mva(struct vdec_vp9_ctx *h, struct vdec_mva_buf *buf) {
    if (h->hw.free_mva && buf->iova != 0ULL) {
        h->hw.free_mva(h->hw.ctx, buf);
    }
}

static void vp9_free_working_buffers(struct vdec_vp9_ctx *h) {
    vp9_free_mva(h, &h->mv_buf);
    vp9_free_mva(h, &h->tile_info_buf);
    vp9_free_mva(h, &h->seg_id_buf);
    vp9_free_mva(h, &h->count_tbl_buf);
    h->bufs_allocated = false;
    h->mv_buf_size = 0U;
    h->seg_id_buf_size = 0U;
}

static void vp9_free_internal_pool_mvas(struct vdec_vp9_ctx *h) {
    for (uint32_t i = 0U; i < VP9_POOL_SIZE; i++) {
        if (h->pool[i].internal_mva.iova != 0ULL) {
            vp9_free_mva(h, &h->pool[i].internal_mva);
        }
        h->pool[i].in_use = false;
        h->pool[i].is_internal = false;
        h->pool[i].ref_cnt = 0U;
        h->pool[i].fb_va = 0ULL;
    }
}

static int vp9_ensure_working_buffers(struct vdec_vp9_ctx *h, uint32_t buf_w, uint32_t buf_h) {
    uint32_t want_mv = vp9_calc_mv_size(buf_w, buf_h);
    uint32_t want_seg = vp9_calc_seg_size(buf_w, buf_h);
    int rc;

    if (h->bufs_allocated && h->mv_buf_size >= want_mv && h->seg_id_buf_size >= want_seg) {
        return 0;
    }

    vp9_free_working_buffers(h);

    rc = vp9_alloc_uncached_mva(h, want_mv, false, &h->mv_buf);
    if (rc != 0) {
        goto fail;
    }
    rc = vp9_alloc_uncached_mva(h, VP9_TILE_INFO_BUF_SIZE, true, &h->tile_info_buf);
    if (rc != 0) {
        goto fail;
    }
    rc = vp9_alloc_uncached_mva(h, want_seg, false, &h->seg_id_buf);
    if (rc != 0) {
        goto fail;
    }
    rc = vp9_alloc_uncached_mva(h, VDEC_VP9_COUNT_TBL_SIZE, true, &h->count_tbl_buf);
    if (rc != 0) {
        goto fail;
    }

    h->mv_buf_size = want_mv;
    h->seg_id_buf_size = want_seg;
    h->bufs_allocated = true;
    return 0;

fail:
    vp9_free_working_buffers(h);
    return rc;
}

static int vp9_ensure_bs_scratch(struct vdec_vp9_ctx *h, uint32_t min_bytes) {
    uint32_t need;
    uint8_t *nbuf;

    if (min_bytes == 0U) {
        return 0;
    }
    if (min_bytes > UINT32_MAX - 4095U) {
        return -ENOMEM;
    }
    if (h->bs_scratch && h->bs_scratch_cap >= min_bytes) {
        return 0;
    }
    need = vp9_align_up(min_bytes, 4096U);
    if (need < min_bytes) {
        return -ENOMEM;
    }
    nbuf = (uint8_t *)realloc(h->bs_scratch, need);
    if (!nbuf) {
        return -ENOMEM;
    }
    h->bs_scratch = nbuf;
    h->bs_scratch_cap = need;
    return 0;
}

static int vp9_ensure_bs_stage(struct vdec_vp9_ctx *h, uint32_t min_bytes) {
    uint32_t need;

    if (min_bytes == 0U || min_bytes > UINT32_MAX - 4095U) {
        return -ENOMEM;
    }
    need = vp9_align_up(min_bytes, 4096U);
    if (need < VP9_BS_STAGE_INIT_SIZE) {
        need = VP9_BS_STAGE_INIT_SIZE;
    }
    if (h->bs_stage.iova != 0ULL && h->bs_stage.size >= need && h->bs_stage.cpu_va) {
        return 0;
    }
    if (!h->hw.alloc_mva) {
        return -EINVAL;
    }
    vp9_free_mva(h, &h->bs_stage);
    return h->hw.alloc_mva(h->hw.ctx, need, true, false, &h->bs_stage);
}

static void vp9_reset_codec_state(struct vdec_vp9_ctx *h) {
    vdec_vp9_reset_lf_state(&h->lf);
    vdec_vp9_reset_seg_state(&h->seg);
    for (uint32_t i = 0U; i < VDEC_VP9_FRAME_CONTEXTS; i++) {
        vdec_vp9_default_frame_ctx(&h->frame_contexts[i]);
    }
    h->prev_w = 0U;
    h->prev_h = 0U;
    h->prev_show_frame = false;
    h->prev_frame_key = true;
}

static void vp9_release_dpb(struct vdec_vp9_ctx *h, struct vdec_vsi *vsi, bool free_internal_mvas) {
    for (uint32_t i = 0U; i < VDEC_VP9_NUM_REF_FRAMES; i++) {
        h->ref_frame_map[i] = -1;
    }
    for (uint32_t i = 0U; i < VP9_POOL_SIZE; i++) {
        struct vp9_fb_slot *s = &h->pool[i];
        if (!s->in_use) {
            if (free_internal_mvas && s->internal_mva.iova != 0ULL) {
                vp9_free_mva(h, &s->internal_mva);
            }
            continue;
        }
        if (!s->is_internal && s->fb_va != 0ULL && vsi) {
            (void)vdec_ring_push_fb(&vsi->list_free, s->fb_va, 0ULL, 0U, 0U, 0U);
        }
        if (free_internal_mvas && s->internal_mva.iova != 0ULL) {
            vp9_free_mva(h, &s->internal_mva);
        }
        s->in_use = false;
        s->is_internal = false;
        s->displayed = false;
        s->ref_cnt = 0U;
        s->fb_va = 0ULL;
        s->y_dma = 0ULL;
        s->c_dma = 0ULL;
    }
}

static int32_t vp9_alloc_v4l2_slot(struct vdec_vp9_ctx *h) {
    for (uint32_t i = 0U; i < VP9_POOL_SIZE; i++) {
        if (!h->pool[i].in_use && h->pool[i].internal_mva.iova == 0ULL) {
            return (int32_t)i;
        }
    }
    for (uint32_t i = 0U; i < VP9_POOL_SIZE; i++) {
        if (!h->pool[i].in_use) {
            vp9_free_mva(h, &h->pool[i].internal_mva);
            return (int32_t)i;
        }
    }
    return -1;
}

static int32_t vp9_alloc_internal_slot(struct vdec_vp9_ctx *h, uint32_t buf_w, uint32_t buf_h) {
    uint32_t need = vp9_align_up((buf_w * buf_h * 3U) / 2U, 4096U);

    for (uint32_t i = 0U; i < VP9_POOL_SIZE; i++) {
        struct vp9_fb_slot *s = &h->pool[i];
        if (!s->in_use && s->internal_mva.iova != 0ULL &&
            s->internal_mva.size >= need && s->internal_mva.cpu_va) {
            return (int32_t)i;
        }
    }
    for (uint32_t i = 0U; i < VP9_POOL_SIZE; i++) {
        struct vp9_fb_slot *s = &h->pool[i];
        if (!s->in_use) {
            vp9_free_mva(h, &s->internal_mva);
            if (vp9_alloc_uncached_mva(h, need, true, &s->internal_mva) != 0) {
                return -1;
            }
            return (int32_t)i;
        }
    }
    return -1;
}

static void vp9_collect_ref_dims(const struct vdec_vp9_ctx *h,
                                 uint32_t ref_w[VDEC_VP9_NUM_REF_FRAMES],
                                 uint32_t ref_h[VDEC_VP9_NUM_REF_FRAMES]) {
    for (uint32_t i = 0U; i < VDEC_VP9_NUM_REF_FRAMES; i++) {
        int32_t slot_idx = h->ref_frame_map[i];
        if (slot_idx >= 0 && slot_idx < (int32_t)VP9_POOL_SIZE && h->pool[slot_idx].in_use) {
            ref_w[i] = h->pool[slot_idx].pic_w;
            ref_h[i] = h->pool[slot_idx].pic_h;
        } else {
            ref_w[i] = h->cfg_pic_w;
            ref_h[i] = h->cfg_pic_h;
        }
    }
}

static void vp9_update_ref_map(struct vdec_vp9_ctx *h, struct vdec_vsi *vsi,
                               int32_t new_slot_idx, uint8_t refresh_mask) {
    struct vp9_fb_slot *cur = &h->pool[new_slot_idx];

    for (uint32_t r = 0U; r < VDEC_VP9_NUM_REF_FRAMES; r++) {
        if ((refresh_mask & (1U << r)) == 0U) {
            continue;
        }
        int32_t old_idx = h->ref_frame_map[r];
        if (old_idx == new_slot_idx) {
            continue;
        }
        if (old_idx >= 0 && old_idx < (int32_t)VP9_POOL_SIZE && h->pool[old_idx].in_use) {
            struct vp9_fb_slot *old = &h->pool[old_idx];
            if (old->ref_cnt > 0U) {
                old->ref_cnt--;
            }
            if (old->ref_cnt == 0U) {
                if (!old->is_internal && old->fb_va != 0ULL && vsi) {
                    (void)vdec_ring_push_fb(&vsi->list_free, old->fb_va, 0ULL, 0U, 0U, 0U);
                }
                old->in_use = false;
                old->displayed = false;
                old->fb_va = 0ULL;
            }
        }
        h->ref_frame_map[r] = new_slot_idx;
        cur->ref_cnt++;
    }

    if (cur->ref_cnt == 0U) {
        if (!cur->is_internal && cur->fb_va != 0ULL && vsi) {
            (void)vdec_ring_push_fb(&vsi->list_free, cur->fb_va, 0ULL, 0U, 0U, 0U);
        }
        cur->in_use = false;
        cur->displayed = false;
        cur->fb_va = 0ULL;
    }
}

static void vp9_populate_vsi(struct vdec_vp9_ctx *h, struct vdec_vsi *vsi,
                             uint32_t pic_w, uint32_t pic_h,
                             uint8_t color_space, uint8_t color_range) {
    uint32_t buf_w = vp9_align_up(pic_w, 64U);
    uint32_t buf_h = vp9_align_up(pic_h, 64U);
    uint32_t y_size = buf_w * buf_h;
    uint32_t num_planes = h->capture_num_planes ? h->capture_num_planes :
                          (vsi->dec.fb_num_planes ? vsi->dec.fb_num_planes : 1U);

    memset(&vsi->pic, 0, sizeof(vsi->pic));
    vsi->pic.pic_w = pic_w;
    vsi->pic.pic_h = pic_h;
    vsi->pic.buf_w = buf_w;
    vsi->pic.buf_h = buf_h;
    if (num_planes >= 2U) {
        vsi->pic.fb_sz[0] = y_size;
        vsi->pic.fb_sz[1] = y_size >> 1;
    } else {
        vsi->pic.fb_sz[0] = y_size + (y_size >> 1);
    }
    vsi->pic.bitdepth = 8U;
    vsi->pic.layout_mode = 0U;
    vsi->pic.fourcc = h->capture_fourcc;
    vsi->pic.field = 0U;

    vsi->crop.left = 0;
    vsi->crop.top = 0;
    vsi->crop.width = pic_w;
    vsi->crop.height = pic_h;

    memset(&vsi->color_desc, 0, sizeof(vsi->color_desc));
    vsi->color_desc.full_range = color_range;
    switch (color_space) {
    case 1U:
        vsi->color_desc.color_primaries = 6U;
        vsi->color_desc.transform_character = 6U;
        vsi->color_desc.matrix_coeffs = 6U;
        break;
    case 2U:
        vsi->color_desc.color_primaries = 1U;
        vsi->color_desc.transform_character = 1U;
        vsi->color_desc.matrix_coeffs = 1U;
        break;
    case 3U:
        vsi->color_desc.color_primaries = 6U;
        vsi->color_desc.transform_character = 6U;
        vsi->color_desc.matrix_coeffs = 6U;
        break;
    case 4U:
        vsi->color_desc.color_primaries = 7U;
        vsi->color_desc.transform_character = 7U;
        vsi->color_desc.matrix_coeffs = 7U;
        break;
    case 5U:
        vsi->color_desc.color_primaries = 9U;
        vsi->color_desc.transform_character = 14U;
        vsi->color_desc.matrix_coeffs = 9U;
        break;
    default:
        vsi->color_desc.color_primaries = 2U;
        vsi->color_desc.transform_character = 2U;
        vsi->color_desc.matrix_coeffs = 2U;
        break;
    }

    vsi->dec.dpb_sz = 8U;
    vsi->dec.fb_num_planes = num_planes;
    vsi->input_driven = 0U;
    vsi->output_async = 0U;
    vsi->interlacing = 0U;
    vsi->codec_fmt = VCU_PIX_FMT_VP9;

    h->cfg_pic_w = pic_w;
    h->cfg_pic_h = pic_h;
    h->cfg_buf_w = buf_w;
    h->cfg_buf_h = buf_h;
}

static bool vp9_hw_sw_reset(const struct vdec_hw_ops *ops) {
    vdec_hw_reg_write(ops, VDEC_REG_SYS_GCON_EN, 1U);
    vdec_hw_reg_write(ops, VDEC_REG_MISC_STATUS_CTL, 0U);
    vdec_hw_reg_write(ops, VDEC_REG_MISC_WP_CTL, 1U);
    vdec_hw_reg_write(ops, VDEC_REG_SYS_RESET, 1U);
    vdec_hw_reg_write(ops, VDEC_REG_VLD_RESET, 0x101U);
    vdec_hw_reg_write(ops, VDEC_REG_MISC_CLK_CFG0, 0x0000FDFFU);
    vdec_hw_reg_write(ops, VDEC_REG_MISC_CLK_CFG1, 0x71E31182U);
    vdec_hw_reg_write(ops, VDEC_REG_MISC_CLK_CFG2, 0xFFFFF041U);
    vdec_hw_reg_write(ops, VDEC_REG_MISC_SAFE_BRK, 2U);
    vdec_hw_reg_write(ops, VDEC_REG_VLD_RESET, 0U);
    vdec_hw_reg_write(ops, VDEC_REG_MISC_MODE, 3U);
    vdec_hw_reg_write(ops, VP9_REG_VLD_EN, 1U);
    vdec_hw_reg_write(ops, VP9_REG_VLD_CNT_CLR, 1U);

    for (uint32_t i = 0U; i < 50000U; i++) {
        if ((vdec_hw_reg_read(ops, VP9_REG_VLD_CNT_CLR) & 1U) == 0U) {
            return true;
        }
    }
    return false;
}

static int vp9_hw_init_vfifo(const struct vdec_hw_ops *ops,
                             uint64_t stage_iova,
                             uint32_t frame_len) {
    uint32_t fifo_sa = (uint32_t)stage_iova;
    uint32_t frame_ea = fifo_sa + frame_len;
    uint32_t fifo_ea = frame_ea + VP9_BS_TAIL_PAD;
    uint32_t wptr = (frame_ea & ~0x3FU) + VP9_BS_TAIL_PAD;
    uint32_t vld_ctl;
    uint32_t bs2_ctl;

    vdec_hw_reg_write(ops, VDEC_REG_VLD_BSA, fifo_sa >> 6);
    vdec_hw_reg_write(ops, VDEC_REG_VLD_BEA, fifo_ea >> 6);
    vdec_hw_reg_write(ops, VP9_REG_BS2_BSA, fifo_sa >> 6);
    vdec_hw_reg_write(ops, VP9_REG_BS2_BEA, fifo_ea >> 6);

    vld_ctl = vdec_hw_reg_read(ops, VDEC_REG_VLD_MISC_CTL);
    vdec_hw_reg_write(ops, VDEC_REG_VLD_MISC_CTL, vld_ctl | 0x10000000U);
    bs2_ctl = vdec_hw_reg_read(ops, VP9_REG_BS2_MISC_CTL);
    vdec_hw_reg_write(ops, VP9_REG_BS2_MISC_CTL, bs2_ctl | 0x10000000U);

    if (!vdec_hw_wait_vld_sram(ops, 50000U)) {
        return -ETIMEDOUT;
    }

    vdec_hw_reg_write(ops, VDEC_REG_VLD_RPTR, fifo_sa);
    vdec_hw_reg_write(ops, VDEC_REG_VLD_WPTR, wptr);
    for (uint32_t i = 0U; i < 5U; i++) {
        vdec_hw_reg_write(ops, VDEC_REG_VLD_RESET, 0x100U);
    }
    vdec_hw_reg_write(ops, VDEC_REG_VLD_RESET, 0U);
    vdec_hw_reg_write(ops, VDEC_REG_VLD_SHIFT_CTL, 0x00100000U);

    for (uint32_t i = 0U; i < 50000U; i++) {
        if ((vdec_hw_reg_read(ops, VDEC_REG_VLD_FETCH_RDY) & 1U) != 0U) {
            vdec_hw_reg_write(ops, VDEC_REG_VLD_SHIFT_CTL, 0x00800000U);
            vdec_hw_reg_write(ops, VP9_REG_VLD_BITS_RST, 1U);
            vdec_hw_reg_write(ops, VP9_REG_VLD_BITS_RST, 0U);
            (void)vdec_hw_reg_read(ops, VP9_REG_VLD_BITS_CNT);
            return 0;
        }
    }
    return -ETIMEDOUT;
}

static void vp9_hw_skip_bytes(const struct vdec_hw_ops *ops, uint32_t nbytes) {
    for (uint32_t i = 0U; i < nbytes; i++) {
        (void)vdec_hw_reg_read(ops, VP9_REG_VLD_BS_PEEK);
        (void)vdec_hw_reg_read(ops, VP9_REG_VLD_BS_SHIFT8);
    }
}

static void vp9_hw_upload_probs(const struct vdec_hw_ops *ops,
                                const struct vdec_vp9_frame_ctx *fc) {
    uint32_t s0_coef[VDEC_VP9_PROB_SRAM0_COEF_WORDS];
    uint32_t s1_coef[VDEC_VP9_PROB_SRAM1_COEF_WORDS];
    uint32_t s0_mode[VDEC_VP9_PROB_SRAM0_MODE_WORDS];
    uint32_t s1_mode[VDEC_VP9_PROB_SRAM1_MODE_WORDS];

    vdec_vp9_pack_prob_sram(fc, s0_coef, s1_coef, s0_mode, s1_mode);

    vdec_hw_reg_write(ops, VP9_REG_VLD_PROB0_ADDR, 0x00010000U);
    vdec_hw_reg_write(ops, VP9_REG_VLD_PROB1_ADDR, 0x00010000U);
    for (uint32_t b = 0U; b < VDEC_VP9_PROB_SRAM1_COEF_WORDS; b++) {
        vdec_hw_reg_write(ops, VP9_REG_VLD_PROB0_DATA, s0_coef[b * 4U + 0U]);
        vdec_hw_reg_write(ops, VP9_REG_VLD_PROB0_DATA, s0_coef[b * 4U + 1U]);
        vdec_hw_reg_write(ops, VP9_REG_VLD_PROB0_DATA, s0_coef[b * 4U + 2U]);
        vdec_hw_reg_write(ops, VP9_REG_VLD_PROB0_DATA, s0_coef[b * 4U + 3U]);
        vdec_hw_reg_write(ops, VP9_REG_VLD_PROB1_DATA, s1_coef[b]);
    }

    vdec_hw_reg_write(ops, VP9_REG_VLD_PROB0_ADDR, 0x000101D0U);
    for (uint32_t i = 80U; i < 120U; i++) {
        vdec_hw_reg_write(ops, VP9_REG_VLD_PROB0_DATA, s0_mode[i]);
    }
    vdec_hw_reg_write(ops, VP9_REG_VLD_PROB0_ADDR, 0x00010180U);
    for (uint32_t i = 0U; i < 16U; i++) {
        vdec_hw_reg_write(ops, VP9_REG_VLD_PROB0_DATA, s0_mode[i]);
    }
    vdec_hw_reg_write(ops, VP9_REG_VLD_PROB0_ADDR, 0x00010190U);
    for (uint32_t i = 16U; i < 32U; i++) {
        vdec_hw_reg_write(ops, VP9_REG_VLD_PROB0_DATA, s0_mode[i]);
    }
    vdec_hw_reg_write(ops, VP9_REG_VLD_PROB1_ADDR, 0x00010060U);
    for (uint32_t i = 0U; i < 16U; i++) {
        vdec_hw_reg_write(ops, VP9_REG_VLD_PROB1_DATA, s1_mode[i]);
    }

    vdec_hw_reg_write(ops, VP9_REG_VLD_PROB1_ADDR, 0x0001007EU);
    vdec_hw_reg_write(ops, VP9_REG_VLD_PROB1_DATA, s1_mode[30]);

    vdec_hw_reg_write(ops, VP9_REG_VLD_PROB0_ADDR, 0x000101A8U);
    for (uint32_t i = 40U; i < 42U; i++) {
        vdec_hw_reg_write(ops, VP9_REG_VLD_PROB0_DATA, s0_mode[i]);
    }
    vdec_hw_reg_write(ops, VP9_REG_VLD_PROB0_ADDR, 0x000101ACU);
    for (uint32_t i = 44U; i < 46U; i++) {
        vdec_hw_reg_write(ops, VP9_REG_VLD_PROB0_DATA, s0_mode[i]);
    }
    vdec_hw_reg_write(ops, VP9_REG_VLD_PROB0_ADDR, 0x000101B0U);
    for (uint32_t i = 48U; i < 51U; i++) {
        vdec_hw_reg_write(ops, VP9_REG_VLD_PROB0_DATA, s0_mode[i]);
    }

    vdec_hw_reg_write(ops, VP9_REG_VLD_PROB1_ADDR, 0x00010078U);
    for (uint32_t i = 24U; i < 30U; i++) {
        vdec_hw_reg_write(ops, VP9_REG_VLD_PROB1_DATA, s1_mode[i]);
    }
    vdec_hw_reg_write(ops, VP9_REG_VLD_PROB1_ADDR, 0x00010077U);
    vdec_hw_reg_write(ops, VP9_REG_VLD_PROB1_DATA, s1_mode[23]);
    vdec_hw_reg_write(ops, VP9_REG_VLD_PROB1_ADDR, 0x00010070U);
    for (uint32_t i = 16U; i < 23U; i++) {
        vdec_hw_reg_write(ops, VP9_REG_VLD_PROB1_DATA, s1_mode[i]);
    }

    vdec_hw_reg_write(ops, VP9_REG_VLD_PROB0_ADDR, 0x000101B4U);
    vdec_hw_reg_write(ops, VP9_REG_VLD_PROB0_DATA, s0_mode[52]);
    vdec_hw_reg_write(ops, VP9_REG_VLD_PROB0_ADDR, 0x000101B8U);
    for (uint32_t i = 56U; i < 80U; i++) {
        vdec_hw_reg_write(ops, VP9_REG_VLD_PROB0_DATA, s0_mode[i]);
    }
}

static bool vp9_hw_update_prob_mask(const struct vdec_hw_ops *ops, uint32_t mask) {
    vdec_hw_reg_write(ops, VP9_REG_VLD_PROB_UPD_TRIG, mask);
    vdec_hw_reg_write(ops, VP9_REG_VLD_PROB_UPD_TRIG, 0U);
    for (uint32_t i = 0U; i < 50000U; i++) {
        if ((vdec_hw_reg_read(ops, VP9_REG_VLD_PROB_UPD_DONE) & mask) != 0U) {
            return true;
        }
    }
    return false;
}

static int vp9_hw_parse_compressed_header(struct vdec_vp9_ctx *h,
                                          const struct vdec_vp9_frame_hdr *hdr) {
    const struct vdec_hw_ops *ops = &h->hw;
    bool bool_ready = false;

    vdec_hw_reg_write(ops, VP9_REG_VLD_BITS_RST, 1U);
    vdec_hw_reg_write(ops, VP9_REG_VLD_BITS_RST, 0U);
    (void)vdec_hw_reg_read(ops, VP9_REG_VLD_BITS_CNT);

    if (hdr->compressed_hdr_size == 0U) {
        vdec_hw_reg_write(ops, VP9_REG_VLD_TX_MODE, hdr->tx_mode & 7U);
        return 0;
    }

    vdec_hw_reg_write(ops, VP9_REG_VLD_INIT_BOOL, 1U);
    for (uint32_t i = 0U; i < 50000U; i++) {
        if ((vdec_hw_reg_read(ops, VP9_REG_VLD_INIT_BOOL) & (1U << 16)) != 0U) {
            bool_ready = true;
            break;
        }
    }
    if (!bool_ready) {
        return -ETIMEDOUT;
    }

    if (!hdr->lossless) {
        uint32_t hw_tx = vdec_hw_reg_read(ops, VP9_REG_VLD_BOOL_LIT2) & 3U;
        if (hw_tx == 3U) {
            hw_tx += vdec_hw_reg_read(ops, VP9_REG_VLD_BOOL_BIT) & 1U;
        }
        if (hw_tx != hdr->tx_mode) {
            vcu_log_msg(1, ops->log_level, "vp9 chdr tx mismatch hw=%u sw=%u ctx=%u",
                        hw_tx, (uint32_t)hdr->tx_mode, h->ctx_id);
        }
    }
    vdec_hw_reg_write(ops, VP9_REG_VLD_TX_MODE, hdr->tx_mode & 7U);

    if (hdr->tx_mode == VDEC_VP9_TX_MODE_SELECT) {
        if (!vp9_hw_update_prob_mask(ops, 0x0001U)) {
            return -ETIMEDOUT;
        }
    }
    if (!vp9_hw_update_prob_mask(ops, 0x0002U) ||
        !vp9_hw_update_prob_mask(ops, 0x0004U)) {
        return -ETIMEDOUT;
    }

    if (hdr->frame_type != VDEC_VP9_KEY_FRAME && !hdr->intra_only) {
        if (!vp9_hw_update_prob_mask(ops, 0x0008U)) {
            return -ETIMEDOUT;
        }
        if (hdr->interp_filter == VDEC_VP9_INTERP_SWITCHABLE) {
            if (!vp9_hw_update_prob_mask(ops, 0x0010U)) {
                return -ETIMEDOUT;
            }
        }
        if (!vp9_hw_update_prob_mask(ops, 0x0020U)) {
            return -ETIMEDOUT;
        }

        if (hdr->ref_frame_sign_bias[1] != hdr->ref_frame_sign_bias[2] ||
            hdr->ref_frame_sign_bias[1] != hdr->ref_frame_sign_bias[3]) {
            if ((vdec_hw_reg_read(ops, VP9_REG_VLD_BOOL_BIT) & 1U) != 0U) {
                (void)vdec_hw_reg_read(ops, VP9_REG_VLD_BOOL_BIT);
            }
        }

        if (hdr->comp_pred_mode == VDEC_VP9_HYBRID_PRED) {
            if (!vp9_hw_update_prob_mask(ops, 0x0040U)) {
                return -ETIMEDOUT;
            }
        }
        if (hdr->comp_pred_mode != VDEC_VP9_COMPOUND_PRED_ONLY) {
            if (!vp9_hw_update_prob_mask(ops, 0x0080U)) {
                return -ETIMEDOUT;
            }
        }
        if (hdr->comp_pred_mode != VDEC_VP9_SINGLE_PRED_ONLY) {
            if (!vp9_hw_update_prob_mask(ops, 0x0100U)) {
                return -ETIMEDOUT;
            }
        }

        if (!vp9_hw_update_prob_mask(ops, 0x0200U) ||
            !vp9_hw_update_prob_mask(ops, 0x0400U) ||
            !vp9_hw_update_prob_mask(ops, 0x0800U) ||
            !vp9_hw_update_prob_mask(ops, 0x1000U)) {
            return -ETIMEDOUT;
        }
        if (hdr->allow_high_precision_mv) {
            if (!vp9_hw_update_prob_mask(ops, 0x2000U)) {
                return -ETIMEDOUT;
            }
        }
    }

    (void)vdec_hw_reg_read(ops, VP9_REG_VLD_BITS_CNT);
    return 0;
}

static void vp9_hw_set_uncompressed_and_seg(struct vdec_vp9_ctx *h,
                                            const struct vdec_vp9_frame_hdr *hdr) {
    const struct vdec_hw_ops *ops = &h->hw;
    const struct vdec_vp9_lf_state *lf = &h->lf;
    const struct vdec_vp9_seg_state *seg = &h->seg;
    uint32_t sb_w = (hdr->width + 63U) >> 6;
    uint32_t sb_h = (hdr->height + 63U) >> 6;
    uint32_t frame_type_hw = (hdr->frame_type != 0U && hdr->intra_only != 0U) ? 0U : hdr->frame_type;
    uint32_t reg_a8;
    uint32_t reg_ac = 0U;
    uint32_t reg_pp_d8;

    vdec_hw_reg_write(ops, VDEC_REG_VLDTOP_PIC_WH,
                      (hdr->width & 0xFFFFU) | ((hdr->height & 0xFFFFU) << 16));
    vdec_hw_reg_write(ops, VDEC_REG_VLDTOP_PIC_MB,
                      ((sb_w - 1U) & 0xFFFFU) | (((sb_h - 1U) & 0xFFFFU) << 16));
    vdec_hw_reg_write(ops, VP9_REG_VLD_EN, 1U);

    reg_a8 = (frame_type_hw & 1U) |
             (((uint32_t)hdr->intra_only & 1U) << 1) |
             (((uint32_t)hdr->lossless & 1U) << 2) |
             (((uint32_t)hdr->frame_parallel_decoding_mode & 1U) << 3) |
             (((uint32_t)hdr->error_resilient_mode & 1U) << 4) |
             (((uint32_t)seg->enabled & 1U) << 8) |
             (((uint32_t)seg->update_map & 1U) << 9) |
             (((uint32_t)seg->temporal_update & 1U) << 10) |
             (((uint32_t)hdr->interp_filter & 7U) << 24) |
             (((uint32_t)hdr->allow_high_precision_mv & 1U) << 31);
    vdec_hw_reg_write(ops, VP9_REG_VLD_HDR0, reg_a8);

    if (seg->enabled) {
        for (uint32_t s = 0U; s < VDEC_VP9_MAX_SEGMENTS; s++) {
            if ((seg->feature_mask[s] & (1U << VDEC_VP9_SEG_LVL_SKIP)) != 0U) {
                reg_ac |= (1U << s);
            }
            if ((seg->feature_mask[s] & (1U << VDEC_VP9_SEG_LVL_REF_FRAME)) != 0U) {
                uint32_t rval = (uint32_t)seg->feature_data[s][VDEC_VP9_SEG_LVL_REF_FRAME] & 3U;
                reg_ac |= (rval << (8U + s * 2U));
                reg_ac |= (1U << (24U + s));
            }
        }
    }
    vdec_hw_reg_write(ops, VP9_REG_VLD_HDR1, reg_ac);

    reg_pp_d8 = ((uint32_t)lf->mode_ref_delta_enabled & 1U) |
                (((uint32_t)lf->sharpness_level & 0xFFU) << 8) |
                (((uint32_t)lf->filter_level & 0xFFU) << 16);
    vdec_hw_reg_write(ops, VP9_REG_PP_LF_CFG, reg_pp_d8);

    if (lf->mode_ref_delta_enabled) {
        uint32_t ref_d = ((uint32_t)(uint8_t)lf->ref_deltas[0]) |
                         ((uint32_t)(uint8_t)lf->ref_deltas[1] << 8) |
                         ((uint32_t)(uint8_t)lf->ref_deltas[2] << 16) |
                         ((uint32_t)(uint8_t)lf->ref_deltas[3] << 24);
        uint32_t mode_d = ((uint32_t)(uint8_t)lf->mode_deltas[0]) |
                          ((uint32_t)(uint8_t)lf->mode_deltas[1] << 8);
        vdec_hw_reg_write(ops, VP9_REG_PP_LF_REF_DELTA, ref_d);
        vdec_hw_reg_write(ops, VP9_REG_PP_LF_MODE_DELTA, mode_d);
    }

    if (seg->enabled) {
        uint32_t alt_lf_mask = 0U;
        uint32_t lf_lo = 0U;
        uint32_t lf_hi = 0U;

        for (uint32_t s = 0U; s < VDEC_VP9_MAX_SEGMENTS; s++) {
            uint8_t lv = (uint8_t)(int8_t)seg->feature_data[s][VDEC_VP9_SEG_LVL_ALT_LF];
            if ((seg->feature_mask[s] & (1U << VDEC_VP9_SEG_LVL_ALT_LF)) != 0U) {
                alt_lf_mask |= (1U << s);
            }
            if (s < 4U) {
                lf_lo |= ((uint32_t)lv << (s * 8U));
            } else {
                lf_hi |= ((uint32_t)lv << ((s - 4U) * 8U));
            }
        }
        vdec_hw_reg_write(ops, VP9_REG_PP_SEG_LF_EN,
                          alt_lf_mask ? (alt_lf_mask | (((uint32_t)seg->abs_delta & 1U) << 8)) : 0U);
        vdec_hw_reg_write(ops, VP9_REG_PP_SEG_LF_LO, lf_lo);
        vdec_hw_reg_write(ops, VP9_REG_PP_SEG_LF_HI, lf_hi);
    }

    if (hdr->lossless) {
        vdec_hw_reg_write(ops, VP9_REG_PP_LOSSLESS, 0x00000E00U);
    }

    if (seg->enabled) {
        uint32_t t0 = (uint32_t)seg->tree_probs[0] |
                      ((uint32_t)seg->tree_probs[1] << 8) |
                      ((uint32_t)seg->tree_probs[2] << 16) |
                      ((uint32_t)seg->tree_probs[3] << 24);
        uint32_t t1 = (uint32_t)seg->tree_probs[4] |
                      ((uint32_t)seg->tree_probs[5] << 8) |
                      ((uint32_t)seg->tree_probs[6] << 16);
        uint32_t pr = (uint32_t)seg->pred_probs[0] |
                      ((uint32_t)seg->pred_probs[1] << 8) |
                      ((uint32_t)seg->pred_probs[2] << 16);
        vdec_hw_reg_write(ops, VP9_REG_VLD_SEG_TREE0, t0);
        vdec_hw_reg_write(ops, VP9_REG_VLD_SEG_TREE1, t1);
        vdec_hw_reg_write(ops, VP9_REG_VLD_SEG_PRED, pr);
        vdec_hw_reg_write(ops, VP9_REG_VLDTOP_SEG_RD_ADDR, (uint32_t)h->seg_id_buf.iova);
        vdec_hw_reg_write(ops, VP9_REG_VLDTOP_SEG_WR_ADDR, (uint32_t)h->seg_id_buf.iova);
    }
}

static void vp9_hw_set_pic_info(struct vdec_vp9_ctx *h,
                                const struct vdec_vp9_frame_hdr *hdr,
                                uint64_t cur_y_dma,
                                uint64_t cur_c_dma) {
    const struct vdec_hw_ops *ops = &h->hw;
    uint32_t w = hdr->width;
    uint32_t h_px = hdr->height;
    uint32_t w64 = vp9_align_up(w, 64U);
    uint32_t h64 = vp9_align_up(h_px, 64U);
    uint32_t mi_cols = (w + 7U) >> 3;
    uint32_t mi_rows = (h_px + 7U) >> 3;
    uint32_t reg_b0;
    uint32_t mvp_en;
    uint32_t mvp_reg;
    uint64_t ref_y[3];
    uint64_t ref_c[3];
    uint32_t ref_w[3];
    uint32_t ref_h[3];

    reg_b0 = ((uint32_t)hdr->comp_pred_mode & 3U) |
             (((uint32_t)hdr->comp_fixed_ref & 3U) << 8) |
             (((uint32_t)hdr->ref_frame_sign_bias[0] & 1U) << 16) |
             (((uint32_t)hdr->ref_frame_sign_bias[1] & 1U) << 17) |
             (((uint32_t)hdr->ref_frame_sign_bias[2] & 1U) << 18) |
             (((uint32_t)hdr->ref_frame_sign_bias[3] & 1U) << 19) |
             (((uint32_t)hdr->comp_var_ref[0] & 3U) << 24) |
             (((uint32_t)hdr->comp_var_ref[1] & 3U) << 26);
    vdec_hw_reg_write(ops, VP9_REG_VLD_PIC_INFO, reg_b0);

    mvp_en = (hdr->frame_type != VDEC_VP9_KEY_FRAME &&
              !hdr->intra_only &&
              !hdr->error_resilient_mode &&
              !h->prev_frame_key &&
              h->prev_show_frame &&
              h->prev_w == w &&
              h->prev_h == h_px) ? 1U : 0U;
    mvp_reg = vdec_hw_reg_read(ops, VP9_REG_MV_MVP_EN);
    vdec_hw_reg_write(ops, VP9_REG_MV_MVP_EN, (mvp_reg & ~1U) | mvp_en);
    vdec_hw_reg_write(ops, VP9_REG_MV_RD_ADDR, (uint32_t)h->mv_buf.iova >> 4);
    vdec_hw_reg_write(ops, VP9_REG_MV_WR_ADDR, (uint32_t)h->mv_buf.iova >> 4);

    for (uint32_t i = 0U; i < 3U; i++) {
        uint8_t map_idx = hdr->ref_frame_idx[i] & 7U;
        int32_t slot_idx = h->ref_frame_map[map_idx];
        if (hdr->frame_type != VDEC_VP9_KEY_FRAME && !hdr->intra_only &&
            slot_idx >= 0 && slot_idx < (int32_t)VP9_POOL_SIZE && h->pool[slot_idx].in_use) {
            ref_y[i] = h->pool[slot_idx].y_dma;
            ref_c[i] = h->pool[slot_idx].c_dma;
            ref_w[i] = h->pool[slot_idx].pic_w;
            ref_h[i] = h->pool[slot_idx].pic_h;
        } else {
            ref_y[i] = cur_y_dma;
            ref_c[i] = cur_c_dma;
            ref_w[i] = w;
            ref_h[i] = h_px;
        }
        vdec_hw_reg_write(ops, VP9_REG_MC_REF0_Y + i * 4U, (uint32_t)ref_y[i]);
        vdec_hw_reg_write(ops, VP9_REG_MC_REF0_C + i * 4U, (uint32_t)ref_c[i]);
    }

    if (hdr->frame_type != VDEC_VP9_KEY_FRAME && !hdr->intra_only) {
        uint32_t sf_x[3];
        uint32_t sf_y[3];
        uint32_t is_scaled[3];
        uint32_t rrf_x[3];
        uint32_t rrf_y[3];
        uint32_t scale_en;
        uint32_t rrf_reg;

        for (uint32_t i = 0U; i < 3U; i++) {
            sf_x[i] = (uint32_t)(((uint64_t)ref_w[i] << 14) / w);
            sf_y[i] = (uint32_t)(((uint64_t)ref_h[i] << 14) / h_px);
            is_scaled[i] = (sf_x[i] != 0x4000U || sf_y[i] != 0x4000U) ? 1U : 0U;
        }
        scale_en = (is_scaled[0] << 8) | (is_scaled[1] << 4) | is_scaled[2];
        vdec_hw_reg_write(ops, VP9_REG_MC_SCALE_EN, scale_en);

        for (uint32_t i = 0U; i < 3U; i++) {
            vdec_hw_reg_write(ops, VP9_REG_MC_REF0_UMV + i * 4U,
                              (ref_w[i] << 16) | (ref_h[i] & 0xFFFFU));
            if (is_scaled[i]) {
                uint32_t step_x = sf_x[i] >> 10;
                uint32_t step_y = sf_y[i] >> 10;
                vdec_hw_reg_write(ops, VP9_REG_MC_REF0_STEP + i * 4U,
                                  (step_x << 16) | (step_y & 0xFFFFU));
                vdec_hw_reg_write(ops, VP9_REG_MC_REF0_SFX + i * 8U, sf_x[i]);
                vdec_hw_reg_write(ops, VP9_REG_MC_REF0_SFX + i * 8U + 4U, sf_y[i]);
                rrf_x[i] = (sf_x[i] < 16401U) ? 4U : 3U;
                rrf_y[i] = (sf_y[i] < 16401U) ? 4U : 3U;
            } else {
                rrf_x[i] = 7U;
                rrf_y[i] = 7U;
            }
            vdec_hw_reg_write(ops, VP9_REG_MC_REF0_PITCH + i * 4U,
                              vp9_align_up(ref_w[i], 64U) >> 4);
        }
        rrf_reg = (rrf_x[0] << 24) | (rrf_x[1] << 20) | (rrf_x[2] << 16) |
                  (rrf_y[0] << 8) | (rrf_y[1] << 4) | rrf_y[2];
        vdec_hw_reg_write(ops, VP9_REG_MC_MAX_RRF, rrf_reg);
    }

    vdec_hw_reg_write(ops, VP9_REG_MC_MI_DIMS, (mi_cols << 16) | (mi_rows & 0xFFFFU));
    vdec_hw_reg_write(ops, VP9_REG_MC_PP_EN, 1U);
    vdec_hw_reg_write(ops, VP9_REG_MC_OUT_Y, (uint32_t)cur_y_dma >> 9);
    vdec_hw_reg_write(ops, VP9_REG_MC_OUT_C, (uint32_t)cur_c_dma >> 8);
    vdec_hw_reg_write(ops, VP9_REG_MC_OUT_PITCH, w64 >> 4);
    vdec_hw_reg_write(ops, VP9_REG_MC_PP_CFG0, 3U);
    vdec_hw_reg_write(ops, VP9_REG_MC_PP_CFG1, 1U);
    vdec_hw_reg_write(ops, VP9_REG_MC_MB_X_MAX, (w64 >> 4) - 1U);
    vdec_hw_reg_write(ops, VP9_REG_MC_MB_Y_MAX, (h64 >> 4) - 1U);
    vdec_hw_reg_write(ops, VP9_REG_PP_PIC_WH, (w & 0xFFFFU) | ((h_px & 0xFFFFU) << 16));

    vdec_hw_reg_write(ops, VP9_REG_PP_SQT_EN, 1U);
    for (uint32_t s = 0U; s < VDEC_VP9_MAX_SEGMENTS; s++) {
        vdec_hw_reg_write(ops, VDEC_REG_VLD_SCALE_ADDR, s * 2U);
        vdec_hw_reg_write(ops, VDEC_REG_VLD_SCALE_DATA,
                          (uint32_t)hdr->dequant_y_dc[s] |
                          ((uint32_t)hdr->dequant_y_ac[s] << 16));
        vdec_hw_reg_write(ops, VDEC_REG_VLD_SCALE_ADDR, s * 2U + 1U);
        vdec_hw_reg_write(ops, VDEC_REG_VLD_SCALE_DATA,
                          (uint32_t)hdr->dequant_uv_dc[s] |
                          ((uint32_t)hdr->dequant_uv_ac[s] << 16));
    }
    vdec_hw_reg_write(ops, VP9_REG_PP_SQT_EN, 0U);
    vdec_hw_reg_write(ops, VP9_REG_MC_UFO_EN, 0U);
    vdec_hw_reg_write(ops, VP9_REG_MC_PIC_W, w);
    vdec_hw_reg_write(ops, VP9_REG_MC_PIC_H, h_px);
}

static void vp9_hw_set_tile_info(struct vdec_vp9_ctx *h,
                                 const struct vdec_vp9_frame_hdr *hdr,
                                 const struct vdec_vp9_tile_desc *tiles,
                                 uint32_t active_rows,
                                 uint32_t total_tiles) {
    const struct vdec_hw_ops *ops = &h->hw;
    uint32_t tile_cols = 1U << hdr->tile_cols_log2;

    vdec_hw_reg_write(ops, VP9_REG_VLD_TILE_DIMS,
                      ((tile_cols - 1U) & 0xFFFFU) | (((active_rows - 1U) & 0xFFFFU) << 16));
    vdec_hw_reg_write(ops, VP9_REG_VLD_TILE_IDX, 0U);

    if (total_tiles <= 8U) {
        for (uint32_t t = 0U; t < total_tiles; t++) {
            uint32_t tile_pa = (uint32_t)(h->bs_stage.iova + tiles[t].offset);
            uint32_t align_rem = tile_pa & 0xFU;
            uint32_t w0 = (tiles[t].size + align_rem) << 3;
            uint32_t w1 = tile_pa & ~0xFU;
            uint32_t w2 = align_rem << 3;
            uint32_t w3 = (((tiles[t].sb_h - 1U) & 0x1FFU) << 6) | ((tiles[t].sb_w - 1U) & 0x3FU);

            vdec_hw_reg_write(ops, VP9_REG_VLD_TILE_DATA, w0);
            vdec_hw_reg_write(ops, VP9_REG_VLD_TILE_DATA, w1);
            vdec_hw_reg_write(ops, VP9_REG_VLD_TILE_DATA, w2);
            vdec_hw_reg_write(ops, VP9_REG_VLD_TILE_DATA, w3);
        }
        vdec_hw_reg_write(ops, VP9_REG_VLD_TILE_CFG, 0x00100014U);
        vdec_hw_reg_write(ops, VP9_REG_BS2_TILE_CFG, 0x00100014U);
        vdec_hw_reg_write(ops, VP9_REG_VLD_TILE_MODE, 0x00010111U);
    } else {
        uint32_t *dst = (uint32_t *)h->tile_info_buf.cpu_va;

        for (uint32_t t = 0U; t < total_tiles; t++) {
            uint32_t tile_pa = (uint32_t)(h->bs_stage.iova + tiles[t].offset);
            uint32_t align_rem = tile_pa & 0xFU;
            dst[t * 4U + 0U] = (tiles[t].size + align_rem) << 3;
            dst[t * 4U + 1U] = tile_pa & ~0xFU;
            dst[t * 4U + 2U] = align_rem << 3;
            dst[t * 4U + 3U] = (((tiles[t].sb_h - 1U) & 0x1FFU) << 6) |
                               ((tiles[t].sb_w - 1U) & 0x3FU);
        }
        vdec_hw_wc_barrier();
        vdec_hw_reg_write(ops, VP9_REG_VLD_TILE_CFG, 0x00100014U);
        vdec_hw_reg_write(ops, VP9_REG_BS2_TILE_CFG, 0x00100014U);
        vdec_hw_reg_write(ops, VP9_REG_VLDTOP_TILE_ADDR, (uint32_t)h->tile_info_buf.iova);
        vdec_hw_reg_write(ops, VP9_REG_VLD_TILE_MODE, 0x00000111U);
    }
}

static bool vp9_hw_read_count_table(struct vdec_vp9_ctx *h) {
    const struct vdec_hw_ops *ops = &h->hw;

    vdec_hw_reg_write(ops, VP9_REG_VLDTOP_WDMA_CTL, 0U);
    vdec_hw_reg_write(ops, VP9_REG_VLD_WDMA_MODE, 1U);
    vdec_hw_reg_write(ops, VP9_REG_VLD_WDMA_ADDR, (uint32_t)h->count_tbl_buf.iova);
    vdec_hw_reg_write(ops, VP9_REG_VLD_WDMA_TRIG, 1U);

    for (uint32_t i = 0U; i < 50000U; i++) {
        if ((vdec_hw_reg_read(ops, VP9_REG_VLD_WDMA_DONE) & 1U) != 0U) {
            return true;
        }
    }
    return false;
}

static int vp9_hw_decode_one(struct vdec_vp9_ctx *h,
                             const uint8_t *sf_data,
                             uint32_t sf_size,
                             const struct vdec_vp9_frame_hdr *hdr,
                             const struct vdec_vp9_frame_ctx *fc,
                             const struct vdec_vp9_tile_desc *tiles,
                             uint32_t active_rows,
                             uint32_t total_tiles,
                             uint64_t cur_y_dma,
                             uint64_t cur_c_dma,
                             bool read_counts,
                             uint32_t *out_hw_err) {
    const struct vdec_hw_ops *ops = &h->hw;
    uint32_t prefetch_reg;
    int32_t isr_status = 0;
    int rc;

    if (!ops->lock_core || !ops->unlock_core || !ops->wait_isr) {
        return -EINVAL;
    }
    if (sf_size > UINT32_MAX - VP9_BS_TAIL_PAD) {
        return -EINVAL;
    }

    rc = vp9_ensure_bs_stage(h, sf_size + VP9_BS_TAIL_PAD);
    if (rc != 0) {
        return rc;
    }

    {
        uint8_t *dst = (uint8_t *)h->bs_stage.cpu_va;
        memcpy(dst, sf_data, sf_size);
        memset(dst + sf_size, 0, VP9_BS_TAIL_PAD);
        vdec_hw_wc_barrier();
    }

    rc = ops->lock_core(ops->ctx, h->ap_inst_addr, h->ctx_id);
    if (rc != 0) {
        return rc;
    }

    if (!vp9_hw_sw_reset(ops)) {
        rc = -ETIMEDOUT;
        goto unlock_out;
    }

    rc = vp9_hw_init_vfifo(ops, h->bs_stage.iova, sf_size);
    if (rc != 0) {
        goto unlock_out;
    }

    vp9_hw_skip_bytes(ops, hdr->uncompressed_hdr_size);
    vp9_hw_set_uncompressed_and_seg(h, hdr);
    vp9_hw_upload_probs(ops, fc);
    rc = vp9_hw_parse_compressed_header(h, hdr);
    if (rc != 0) {
        goto unlock_out;
    }
    vp9_hw_set_pic_info(h, hdr, cur_y_dma, cur_c_dma);
    vp9_hw_set_tile_info(h, hdr, tiles, active_rows, total_tiles);

    vdec_hw_reg_write(ops, VP9_REG_VLD_CNT_CLR, 1U);
    for (uint32_t i = 0U; i < 50000U; i++) {
        if ((vdec_hw_reg_read(ops, VP9_REG_VLD_CNT_CLR) & 1U) == 0U) {
            break;
        }
    }

    prefetch_reg = vdec_hw_reg_read(ops, VP9_REG_VLDTOP_SEG_PREFETCH);
    vdec_hw_reg_write(ops, VP9_REG_VLDTOP_SEG_PREFETCH, (prefetch_reg & 0xFFFF0000U) | 0x0010U);

    if ((uint64_t)hdr->width * (uint64_t)hdr->height > 0x1FE000ULL) {
        vdec_hw_reg_write(ops, VDEC_REG_MISC_ULTRA_CFG, 0x0030FF10U);
        vdec_hw_reg_write(ops, VP9_REG_MISC_ULTRA_1F0, 0x01D00FFFU);
    }

    vdec_hw_reg_write(ops, VP9_REG_VLD_TRIG, 1U);

    rc = ops->wait_isr(ops->ctx, h->ap_inst_addr, h->ctx_id, MTK_VDEC_CORE, &isr_status);
    if (rc != 0 || isr_status != 0) {
        if (isr_status == -1 && (vdec_hw_reg_read(ops, VDEC_REG_SYS_GCON_EN) & 0x10U) != 0U) {
            uint32_t brk = vdec_hw_reg_read(ops, VP9_REG_MISC_BRK_CTL);
            vdec_hw_reg_write(ops, VP9_REG_MISC_BRK_CTL, brk | 1U);
            for (uint32_t i = 0U; i < 50000U; i++) {
                if ((vdec_hw_reg_read(ops, VP9_REG_MISC_BRK_STAT) & 0x11U) == 0x11U) {
                    break;
                }
            }
        }
        rc = (isr_status == -1) ? -ETIMEDOUT : -EIO;
        goto unlock_out;
    }

    if (out_hw_err) {
        *out_hw_err = vdec_hw_reg_read(ops, VP9_REG_VLD_ERR_STAT);
    }

    if (read_counts) {
        if (!vp9_hw_read_count_table(h)) {
            rc = -ETIMEDOUT;
            goto unlock_out;
        }
    }

    rc = 0;

unlock_out:
    (void)ops->unlock_core(ops->ctx, h->ap_inst_addr, h->ctx_id);
    return rc;
}

static int vp9_copy_slot_to_v4l2_fb(struct vdec_vp9_ctx *h,
                                    const struct vp9_fb_slot *src,
                                    uint64_t dst_y_dma,
                                    uint64_t dst_c_dma,
                                    uint32_t dst_num_planes) {
    uint32_t y_size = h->cfg_buf_w * h->cfg_buf_h;
    uint32_t c_size = y_size >> 1;
    uint32_t total_size = y_size + c_size;
    const uint8_t *src_y = NULL;
    const uint8_t *src_c = NULL;
    bool unmap_src_y = false;
    bool unmap_src_c = false;
    uint8_t *dst_y = NULL;
    uint8_t *dst_c = NULL;

    if (!h->hw.map_iova || !h->hw.unmap_iova) {
        return -EINVAL;
    }

    if (src->is_internal && src->internal_mva.cpu_va) {
        src_y = (const uint8_t *)src->internal_mva.cpu_va;
        src_c = src_y + y_size;
    } else if (src->num_planes >= 2U) {
        src_y = (const uint8_t *)h->hw.map_iova(h->hw.ctx, src->y_dma, y_size, false);
        if (!src_y) {
            return -EIO;
        }
        unmap_src_y = true;
        src_c = (const uint8_t *)h->hw.map_iova(h->hw.ctx, src->c_dma, c_size, false);
        if (!src_c) {
            h->hw.unmap_iova(h->hw.ctx, (void *)(uintptr_t)src_y, y_size);
            return -EIO;
        }
        unmap_src_c = true;
    } else {
        src_y = (const uint8_t *)h->hw.map_iova(h->hw.ctx, src->y_dma, total_size, false);
        if (!src_y) {
            return -EIO;
        }
        unmap_src_y = true;
        src_c = src_y + y_size;
    }

    if (dst_num_planes >= 2U) {
        dst_y = (uint8_t *)h->hw.map_iova(h->hw.ctx, dst_y_dma, y_size, false);
        if (dst_y) {
            dst_c = (uint8_t *)h->hw.map_iova(h->hw.ctx, dst_c_dma, c_size, false);
        }
        if (dst_y && dst_c) {
            memcpy(dst_y, src_y, y_size);
            memcpy(dst_c, src_c, c_size);
            vdec_hw_wc_barrier();
        }
        if (dst_c) {
            h->hw.unmap_iova(h->hw.ctx, dst_c, c_size);
        }
        if (dst_y) {
            h->hw.unmap_iova(h->hw.ctx, dst_y, y_size);
        }
    } else {
        dst_y = (uint8_t *)h->hw.map_iova(h->hw.ctx, dst_y_dma, total_size, false);
        if (dst_y) {
            memcpy(dst_y, src_y, y_size);
            memcpy(dst_y + y_size, src_c, c_size);
            vdec_hw_wc_barrier();
            h->hw.unmap_iova(h->hw.ctx, dst_y, total_size);
        }
    }

    if (unmap_src_c) {
        h->hw.unmap_iova(h->hw.ctx, (void *)(uintptr_t)src_c, c_size);
    }
    if (unmap_src_y) {
        h->hw.unmap_iova(h->hw.ctx, (void *)(uintptr_t)src_y,
                         (src->num_planes >= 2U) ? y_size : total_size);
    }

    return (dst_y != NULL && (dst_num_planes < 2U || dst_c != NULL)) ? 0 : -EIO;
}

static int vp9_init(void **out_priv, const struct vdec_hw_ops *hw_ops,
                    uint64_t ap_inst_addr, uint32_t ctx_id) {
    struct vdec_vp9_ctx *h;

    if (!out_priv || !hw_ops) {
        return -EINVAL;
    }
    h = (struct vdec_vp9_ctx *)calloc(1U, sizeof(*h));
    if (!h) {
        return -ENOMEM;
    }
    h->hw = *hw_ops;
    h->ap_inst_addr = ap_inst_addr;
    h->ctx_id = ctx_id;
    h->capture_fourcc = VCU_PIX_FMT_NV12;
    h->capture_num_planes = 1U;
    for (uint32_t i = 0U; i < VDEC_VP9_NUM_REF_FRAMES; i++) {
        h->ref_frame_map[i] = -1;
    }
    vp9_reset_codec_state(h);

    *out_priv = h;
    return 0;
}

static int vp9_set_param(void *priv, struct vdec_vsi *vsi, uint32_t id,
                         const uint32_t data[10]) {
    struct vdec_vp9_ctx *h = (struct vdec_vp9_ctx *)priv;

    if (!h || !vsi) {
        return -EINVAL;
    }
    switch (id) {
    case SET_PARAM_DEC_PARAMS:
        h->decode_mode = vsi->dec_params.decode_mode;
        h->wait_key_frame = (vsi->dec_params.wait_key_frame != 0U);
        return 0;
    case SET_PARAM_FB_NUM_PLANES:
        if (data[0] >= 1U && data[0] <= 2U) {
            h->capture_num_planes = data[0];
        }
        return 0;
    default:
        return 0;
    }
}

static int vp9_reset(void *priv, struct vdec_vsi *vsi, uint32_t drain_type) {
    struct vdec_vp9_ctx *h = (struct vdec_vp9_ctx *)priv;

    (void)drain_type;
    if (!h || !vsi) {
        return -EINVAL;
    }
    vp9_release_dpb(h, vsi, false);
    vp9_reset_codec_state(h);
    h->got_key_frame = false;
    return 0;
}

static void vp9_deinit(void *priv) {
    struct vdec_vp9_ctx *h = (struct vdec_vp9_ctx *)priv;

    if (!h) {
        return;
    }
    vp9_free_internal_pool_mvas(h);
    vp9_free_working_buffers(h);
    vp9_free_mva(h, &h->bs_stage);
    free(h->bs_scratch);
    free(h);
}

static void vp9_return_unused_bufs(struct vdec_vsi *vsi, uint64_t bs_va, uint64_t fb_va) {
    if (bs_va != 0ULL) {
        (void)vdec_ring_push_bs(&vsi->list_free_bs, bs_va);
    }
    if (fb_va != 0ULL) {
        (void)vdec_ring_push_fb(&vsi->list_free, fb_va, 0ULL, 0U, 0U, 0U);
    }
}

static int vp9_start(void *priv, struct vdec_vsi *vsi, const uint32_t data[6]) {
    struct vdec_vp9_ctx *h = (struct vdec_vp9_ctx *)priv;
    uint32_t bs_size;
    uint64_t bs_dma;
    uint64_t bs_va;
    uint64_t fb_va;
    const uint8_t *bs_cpu = NULL;
    struct vdec_vp9_superframe sf;
    uint32_t ref_w[VDEC_VP9_NUM_REF_FRAMES];
    uint32_t ref_h[VDEC_VP9_NUM_REF_FRAMES];
    int rc = 0;

    if (!h || !vsi) {
        return -EINVAL;
    }

    vsi->dec.vdec_changed_info = VDEC_NO_CHANGE;
    vsi->dec.error_map = 0U;
    memset(vsi->dec.error_code, 0, sizeof(vsi->dec.error_code));

    bs_size = data[0];
    bs_dma = vsi->dec.bs_dma;
    bs_va = vsi->dec.vdec_bs_va;
    fb_va = vsi->dec.vdec_fb_va;

    if (bs_dma == 0ULL || bs_size == 0U) {
        vp9_release_dpb(h, vsi, false);
        if (fb_va != 0ULL) {
            (void)vdec_ring_push_fb(&vsi->list_free, fb_va, 0ULL, 0U, 0U, 0U);
        }
        if (bs_va != 0ULL) {
            (void)vdec_ring_push_bs(&vsi->list_free_bs, bs_va);
        }
        return 0;
    }

    if (!h->hw.map_iova || !h->hw.unmap_iova) {
        vp9_return_unused_bufs(vsi, bs_va, fb_va);
        return -EINVAL;
    }
    if (bs_size > UINT32_MAX - 4096U) {
        vp9_return_unused_bufs(vsi, bs_va, fb_va);
        return -EINVAL;
    }

    const uint8_t *bs_buf = NULL;
    struct vdec_vp9_lf_state probe_lf;
    struct vdec_vp9_seg_state probe_seg;
    struct vdec_vp9_frame_hdr cached_sf0_hdr;
    bool have_sf0_hdr = false;

    bs_cpu = (const uint8_t *)h->hw.map_iova(h->hw.ctx, bs_dma, bs_size, false);
    if (!bs_cpu) {
        vp9_return_unused_bufs(vsi, bs_va, fb_va);
        return -EIO;
    }

    rc = vp9_ensure_bs_scratch(h, bs_size);
    if (rc != 0) {
        h->hw.unmap_iova(h->hw.ctx, (void *)(uintptr_t)bs_cpu, bs_size);
        vp9_return_unused_bufs(vsi, bs_va, fb_va);
        return rc;
    }
    memcpy(h->bs_scratch, bs_cpu, bs_size);
    h->hw.unmap_iova(h->hw.ctx, (void *)(uintptr_t)bs_cpu, bs_size);
    bs_cpu = NULL;
    bs_buf = h->bs_scratch;

    rc = vdec_vp9_split_superframe(bs_buf, bs_size, &sf);
    if (rc != 0 || sf.count == 0U) {
        vsi->dec.vdec_changed_info = VDEC_OUTPUT_NOT_GENERATED;
        if (bs_va != 0ULL) {
            (void)vdec_ring_push_bs(&vsi->list_free_bs, bs_va);
        }
        if (fb_va != 0ULL) {
            (void)vdec_ring_push_fb(&vsi->list_free, fb_va, 0ULL, 0U, 0U, 0U);
        }
        return 0;
    }

    vp9_collect_ref_dims(h, ref_w, ref_h);

    if (!h->header_parsed || fb_va == 0ULL) {
        struct vdec_vp9_lf_state tmp_lf = h->lf;
        struct vdec_vp9_seg_state tmp_seg = h->seg;
        struct vdec_vp9_frame_hdr probe_hdr;
        int prc = vdec_vp9_parse_uncompressed(bs_buf + sf.frames[0].offset, sf.frames[0].size,
                                              ref_w, ref_h, &tmp_lf, &tmp_seg, &probe_hdr);

        if (prc == -ENOTSUP) {
            vsi->dec.vdec_changed_info = VDEC_HW_NOT_SUPPORT;
            if (bs_va != 0ULL) {
                (void)vdec_ring_push_bs(&vsi->list_free_bs, bs_va);
            }
            return 0;
        }
        if (prc != 0 || probe_hdr.show_existing_frame ||
            probe_hdr.width == 0U || probe_hdr.height == 0U) {
            vsi->dec.vdec_changed_info = VDEC_NEED_SEQ_HEADER;
            if (bs_va != 0ULL) {
                (void)vdec_ring_push_bs(&vsi->list_free_bs, bs_va);
            }
            return 0;
        }
        if (probe_hdr.width < 64U || probe_hdr.height < 64U ||
            probe_hdr.width > 2560U || probe_hdr.height > 1440U) {
            vsi->dec.vdec_changed_info = VDEC_HW_NOT_SUPPORT;
            if (bs_va != 0ULL) {
                (void)vdec_ring_push_bs(&vsi->list_free_bs, bs_va);
            }
            return 0;
        }

        vp9_populate_vsi(h, vsi, probe_hdr.width, probe_hdr.height,
                         probe_hdr.color_space, probe_hdr.color_range);
        h->header_parsed = true;
        vsi->dec.vdec_changed_info = VDEC_RES_CHANGE;
        return 0;
    }

    {
        int prc;

        probe_lf = h->lf;
        probe_seg = h->seg;
        prc = vdec_vp9_parse_uncompressed(bs_buf + sf.frames[0].offset, sf.frames[0].size,
                                          ref_w, ref_h, &probe_lf, &probe_seg, &cached_sf0_hdr);

        if (prc == -ENOTSUP) {
            vsi->dec.vdec_changed_info = VDEC_HW_NOT_SUPPORT;
            if (bs_va != 0ULL) {
                (void)vdec_ring_push_bs(&vsi->list_free_bs, bs_va);
            }
            (void)vdec_ring_push_fb(&vsi->list_free, fb_va, 0ULL, 0U, 0U, 0U);
            return 0;
        }
        if (prc == 0 && !cached_sf0_hdr.show_existing_frame &&
            (cached_sf0_hdr.width != h->cfg_pic_w || cached_sf0_hdr.height != h->cfg_pic_h)) {
            if (cached_sf0_hdr.width < 64U || cached_sf0_hdr.height < 64U ||
                cached_sf0_hdr.width > 2560U || cached_sf0_hdr.height > 1440U) {
                vsi->dec.vdec_changed_info = VDEC_HW_NOT_SUPPORT;
                if (bs_va != 0ULL) {
                    (void)vdec_ring_push_bs(&vsi->list_free_bs, bs_va);
                }
                (void)vdec_ring_push_fb(&vsi->list_free, fb_va, 0ULL, 0U, 0U, 0U);
                return 0;
            }
            vp9_release_dpb(h, vsi, true);
            vp9_reset_codec_state(h);
            vp9_populate_vsi(h, vsi, cached_sf0_hdr.width, cached_sf0_hdr.height,
                             cached_sf0_hdr.color_space, cached_sf0_hdr.color_range);
            vsi->dec.vdec_changed_info = VDEC_RES_CHANGE;
            (void)vdec_ring_push_fb(&vsi->list_free, fb_va, 0ULL, 0U, 0U, 0U);
            return 0;
        }
        if (prc == 0 && h->wait_key_frame && !h->got_key_frame &&
            !cached_sf0_hdr.show_existing_frame &&
            cached_sf0_hdr.frame_type != VDEC_VP9_KEY_FRAME && !cached_sf0_hdr.intra_only) {
            if (bs_va != 0ULL) {
                (void)vdec_ring_push_bs(&vsi->list_free_bs, bs_va);
            }
            (void)vdec_ring_push_fb(&vsi->list_free, fb_va, 0ULL, 0U, 0U, 0U);
            vsi->dec.vdec_changed_info = VDEC_OUTPUT_NOT_GENERATED;
            return 0;
        }
        if (prc == 0) {
            have_sf0_hdr = true;
        }
    }

    uint64_t v4l2_y_dma = vsi->dec.fb_dma[0];
    uint64_t v4l2_c_dma;
    uint32_t fb_num_planes = vsi->dec.fb_num_planes ? vsi->dec.fb_num_planes : h->capture_num_planes;

    if (v4l2_y_dma == 0ULL) {
        vp9_return_unused_bufs(vsi, bs_va, fb_va);
        return -EINVAL;
    }
    if (fb_num_planes >= 2U && vsi->dec.fb_dma[1] != 0ULL) {
        v4l2_c_dma = vsi->dec.fb_dma[1];
    } else {
        v4l2_c_dma = v4l2_y_dma + (uint64_t)h->cfg_buf_w * (uint64_t)h->cfg_buf_h;
    }

    rc = vp9_ensure_working_buffers(h, h->cfg_buf_w, h->cfg_buf_h);
    if (rc != 0) {
        vp9_return_unused_bufs(vsi, bs_va, fb_va);
        return rc;
    }

    bool fb_consumed = false;
    bool emitted_disp = false;

    for (uint32_t sf_idx = 0U; sf_idx < sf.count; sf_idx++) {
        const uint8_t *sf_ptr = bs_buf + sf.frames[sf_idx].offset;
        uint32_t sf_len = sf.frames[sf_idx].size;
        struct vdec_vp9_frame_hdr hdr;
        struct vdec_vp9_frame_ctx pre_fc;
        struct vdec_vp9_frame_ctx work_fc;
        struct vdec_vp9_tile_desc tiles[VDEC_VP9_MAX_TILES];
        uint32_t active_rows = 0U;
        uint32_t total_tiles = 0U;
        uint32_t hw_err = 0U;
        int32_t slot_idx;
        bool use_internal;
        uint64_t cur_y;
        uint64_t cur_c;
        bool do_adapt;

        if (sf_idx == 0U && have_sf0_hdr) {
            h->lf = probe_lf;
            h->seg = probe_seg;
            hdr = cached_sf0_hdr;
            rc = 0;
        } else {
            vp9_collect_ref_dims(h, ref_w, ref_h);
            rc = vdec_vp9_parse_uncompressed(sf_ptr, sf_len, ref_w, ref_h, &h->lf, &h->seg, &hdr);
        }
        if (rc != 0) {
            if (rc == -ENOTSUP) {
                vsi->dec.vdec_changed_info = VDEC_HW_NOT_SUPPORT;
                rc = 0;
            }
            break;
        }

        if (hdr.show_existing_frame) {
            int32_t show_slot = h->ref_frame_map[hdr.frame_to_show_map_idx & 7U];
            if (show_slot >= 0 && show_slot < (int32_t)VP9_POOL_SIZE && h->pool[show_slot].in_use) {
                struct vp9_fb_slot *s = &h->pool[show_slot];
                if (!s->is_internal && !s->displayed) {
                    (void)vdec_ring_push_fb(&vsi->list_disp, s->fb_va, vsi->dec.timestamp,
                                            0U, MTK_FRAME_P, VDEC_FB_NO_FLAGS);
                    s->displayed = true;
                    emitted_disp = true;
                    if (!fb_consumed) {
                        (void)vdec_ring_push_fb(&vsi->list_free, fb_va, 0ULL, 0U, 0U, 0U);
                        fb_consumed = true;
                    }
                } else if (!fb_consumed) {
                    rc = vp9_copy_slot_to_v4l2_fb(h, s, v4l2_y_dma, v4l2_c_dma, fb_num_planes);
                    if (rc != 0) {
                        break;
                    }
                    (void)vdec_ring_push_fb(&vsi->list_disp, fb_va, vsi->dec.timestamp,
                                            0U, MTK_FRAME_P, VDEC_FB_NO_FLAGS);
                    (void)vdec_ring_push_fb(&vsi->list_free, fb_va, 0ULL, 0U, 0U, 0U);
                    fb_consumed = true;
                    emitted_disp = true;
                }
            }
            continue;
        }

        if (hdr.width < 64U || hdr.height < 64U ||
            hdr.width > 2560U || hdr.height > 1440U ||
            hdr.width != h->cfg_pic_w || hdr.height != h->cfg_pic_h ||
            vp9_align_up(hdr.width, 64U) > h->cfg_buf_w ||
            vp9_align_up(hdr.height, 64U) > h->cfg_buf_h) {
            vsi->dec.vdec_changed_info = VDEC_HW_NOT_SUPPORT;
            rc = 0;
            break;
        }

        if (hdr.frame_type == VDEC_VP9_KEY_FRAME || hdr.intra_only) {
            h->got_key_frame = true;
        }

        if (hdr.frame_type == VDEC_VP9_KEY_FRAME || hdr.intra_only || hdr.error_resilient_mode) {
            if (hdr.frame_type == VDEC_VP9_KEY_FRAME || hdr.error_resilient_mode ||
                hdr.reset_frame_context == 3U) {
                for (uint32_t c = 0U; c < VDEC_VP9_FRAME_CONTEXTS; c++) {
                    vdec_vp9_default_frame_ctx(&h->frame_contexts[c]);
                }
            } else if (hdr.reset_frame_context == 2U) {
                vdec_vp9_default_frame_ctx(&h->frame_contexts[hdr.frame_context_idx & 3U]);
            }
            hdr.frame_context_idx = 0U;
            vdec_vp9_default_frame_ctx(&pre_fc);
        } else {
            pre_fc = h->frame_contexts[hdr.frame_context_idx & 3U];
        }
        work_fc = pre_fc;

        rc = vdec_vp9_parse_compressed(sf_ptr + hdr.uncompressed_hdr_size,
                                       hdr.compressed_hdr_size, &hdr, &work_fc);
        if (rc != 0) {
            break;
        }

        rc = vdec_vp9_parse_tiles(sf_ptr, sf_len, &hdr, tiles, VDEC_VP9_MAX_TILES,
                                  &active_rows, &total_tiles);
        if (rc != 0) {
            break;
        }

        if ((hdr.show_frame != 0U || sf.count == 1U) && !fb_consumed) {
            use_internal = false;
            slot_idx = vp9_alloc_v4l2_slot(h);
        } else {
            use_internal = true;
            slot_idx = vp9_alloc_internal_slot(h, h->cfg_buf_w, h->cfg_buf_h);
        }
        if (slot_idx < 0) {
            rc = -ENOSPC;
            break;
        }

        if (use_internal) {
            cur_y = h->pool[slot_idx].internal_mva.iova;
            cur_c = cur_y + (uint64_t)h->cfg_buf_w * (uint64_t)h->cfg_buf_h;
        } else {
            cur_y = v4l2_y_dma;
            cur_c = v4l2_c_dma;
            fb_consumed = true;
        }

        do_adapt = (!hdr.error_resilient_mode && !hdr.frame_parallel_decoding_mode &&
                    hdr.refresh_frame_context != 0U);

        rc = vp9_hw_decode_one(h, sf_ptr, sf_len, &hdr, &pre_fc, tiles,
                               active_rows, total_tiles, cur_y, cur_c, do_adapt, &hw_err);
        if (rc != 0) {
            vsi->dec.error_code[MTK_VDEC_CORE] = (uint32_t)(-rc);
            if (!use_internal) {
                (void)vdec_ring_push_fb(&vsi->list_free, fb_va, 0ULL, 0U, 0U, 0U);
            }
            break;
        }

        vsi->hw_proc_cnt[MTK_VDEC_CORE]++;
        if (hw_err != 0U) {
            vsi->dec.error_map |= hw_err;
            vcu_log_msg(1, h->hw.log_level, "vp9 hw err=0x%x ctx=%u", hw_err, h->ctx_id);
        }

        if (do_adapt && h->count_tbl_buf.cpu_va) {
            memcpy(h->count_tbl_cache, h->count_tbl_buf.cpu_va, VDEC_VP9_COUNT_TBL_SIZE);
            vdec_vp9_adapt_probs_from_count_table(&pre_fc, &work_fc,
                                                  h->count_tbl_cache,
                                                  &hdr, h->prev_frame_key);
        }
        if (hdr.refresh_frame_context) {
            h->frame_contexts[hdr.frame_context_idx & 3U] = work_fc;
        }

        h->prev_w = hdr.width;
        h->prev_h = hdr.height;
        h->prev_show_frame = (hdr.show_frame != 0U);
        h->prev_frame_key = (hdr.frame_type == VDEC_VP9_KEY_FRAME);

        {
            struct vp9_fb_slot *slot = &h->pool[slot_idx];
            slot->in_use = true;
            slot->is_internal = use_internal;
            slot->displayed = false;
            slot->ref_cnt = 0U;
            slot->fb_va = use_internal ? 0ULL : fb_va;
            slot->y_dma = cur_y;
            slot->c_dma = cur_c;
            slot->pic_w = hdr.width;
            slot->pic_h = hdr.height;
            slot->buf_w = h->cfg_buf_w;
            slot->buf_h = h->cfg_buf_h;
            slot->num_planes = use_internal ? 1U : fb_num_planes;
            slot->timestamp = vsi->dec.timestamp;

            if (!use_internal && hdr.show_frame != 0U) {
                uint16_t ft = (hdr.frame_type == VDEC_VP9_KEY_FRAME || hdr.intra_only) ?
                              MTK_FRAME_I : MTK_FRAME_P;
                (void)vdec_ring_push_fb(&vsi->list_disp, fb_va, vsi->dec.timestamp,
                                        0U, ft, VDEC_FB_NO_FLAGS);
                slot->displayed = true;
                emitted_disp = true;
            }
            vp9_update_ref_map(h, vsi, slot_idx, hdr.refresh_frame_flags);
        }
    }

    if (bs_va != 0ULL) {
        (void)vdec_ring_push_bs(&vsi->list_free_bs, bs_va);
    }
    if (!fb_consumed) {
        (void)vdec_ring_push_fb(&vsi->list_free, fb_va, 0ULL, 0U, 0U, 0U);
    }
    if (rc == 0 && !emitted_disp && vsi->dec.vdec_changed_info == VDEC_NO_CHANGE) {
        vsi->dec.vdec_changed_info = VDEC_OUTPUT_NOT_GENERATED;
    }

    return rc;
}

const struct vdec_codec_ops vdec_vp9_codec_ops = {
    .name = "vp9",
    .codec_id = VDEC_CODEC_VP9,
    .codec_bit = VDEC_OPEN_CODEC_VP9,
    .fourcc = VCU_PIX_FMT_VP9,
    .profile_mask = (1U << 0),
    .max_level = 0U,
    .min_w = 64U,
    .max_w = 2560U,
    .step_w = 64U,
    .min_h = 64U,
    .max_h = 1440U,
    .step_h = 64U,
    .init = vp9_init,
    .start = vp9_start,
    .set_param = vp9_set_param,
    .reset = vp9_reset,
    .deinit = vp9_deinit
};
