/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (C) 2026 iKKO MindOne Open VCU Project */

#include "venc_mt6789_hw.h"

#include <errno.h>
#include <stdlib.h>
#include <string.h>

#define VENC_MAX_WIDTH 2560U
#define VENC_MAX_HEIGHT 1440U
#define VENC_MIN_WIDTH 128U
#define VENC_MIN_HEIGHT 128U
#define VENC_PAGE_SIZE 4096U

struct venc_argb_desc {
    uint32_t bpp;
    uint32_t reg_1ec;
    bool is_10bit;
};

static uint32_t align_up_u32(uint32_t v, uint32_t align) {
    uint32_t mask = align - 1U;
    if (v > UINT32_MAX - mask) {
        return UINT32_MAX & ~mask;
    }
    return (v + mask) & ~mask;
}

static inline void venc_wc_barrier(void) {
#if defined(__aarch64__)
    __asm__ volatile("dsb sy" ::: "memory");
#elif defined(__arm__)
    __asm__ volatile("dsb" ::: "memory");
#else
    __asm__ volatile("" ::: "memory");
#endif
}

static int ensure_prepend_scratch(struct venc_mt6789_enc *enc, uint32_t min_bytes) {
    uint32_t need;
    uint8_t *nbuf;

    if (min_bytes == 0U) {
        return 0;
    }
    if (enc->prepend_scratch && enc->prepend_scratch_cap >= min_bytes) {
        return 0;
    }
    need = align_up_u32(min_bytes, VENC_PAGE_SIZE);
    if (need < min_bytes) {
        return -ENOMEM;
    }
    nbuf = (uint8_t *)realloc(enc->prepend_scratch, need);
    if (!nbuf) {
        return -ENOMEM;
    }
    enc->prepend_scratch = nbuf;
    enc->prepend_scratch_cap = need;
    return 0;
}

static bool is_rgb_format(uint32_t yuv_fmt) {
    return yuv_fmt >= VENC_YUV_FORMAT_24bitRGB888 &&
           yuv_fmt <= VENC_YUV_FORMAT_32bitABGR8888;
}

static bool get_argb_desc(uint32_t yuv_fmt, struct venc_argb_desc *out) {
    static const struct venc_argb_desc tbl[6] = {
        { 3U, 0x80000000U, false },
        { 3U, 0x80000001U, false },
        { 4U, 0x80000100U, false },
        { 4U, 0x80000101U, false },
        { 4U, 0x80000110U, false },
        { 4U, 0x80000111U, false }
    };
    if (!is_rgb_format(yuv_fmt)) {
        return false;
    }
    *out = tbl[yuv_fmt - VENC_YUV_FORMAT_24bitRGB888];
    return true;
}

uint32_t venc_mt6789_source_scan_type(uint32_t yuv_fmt) {
    switch (yuv_fmt) {
    case VENC_YUV_FORMAT_I420:
    case VENC_YUV_FORMAT_YV12:
        return 3U;
    case VENC_YUV_FORMAT_NV12:
        return 0U;
    case VENC_YUV_FORMAT_NV21:
        return 4U;
    case VENC_YUV_FORMAT_24bitRGB888:
    case VENC_YUV_FORMAT_24bitBGR888:
    case VENC_YUV_FORMAT_32bitRGBA8888:
    case VENC_YUV_FORMAT_32bitBGRA8888:
    case VENC_YUV_FORMAT_32bitARGB8888:
    case VENC_YUV_FORMAT_32bitABGR8888:
        return 0U;
    default:
        return 5U;
    }
}

static uint32_t calc_chroma_uv_pitch(uint32_t yuv_fmt, uint32_t buf_w, uint32_t y_pitch) {
    (void)yuv_fmt;
    (void)buf_w;
    return y_pitch;
}

static uint8_t v4l2_h264_level_to_idc(uint32_t v4l2_level, uint32_t w, uint32_t h, uint32_t fps) {
    static const uint8_t map[20] = {
        10U, 9U, 11U, 12U, 13U,
        20U, 21U, 22U,
        30U, 31U, 32U,
        40U, 41U, 42U,
        50U, 51U, 52U,
        60U, 61U, 62U
    };
    uint8_t min_idc = venc_h264_compute_level_idc(w, h, fps);
    if (v4l2_level < 20U) {
        uint8_t req = map[v4l2_level];
        return req >= min_idc ? req : min_idc;
    }
    return min_idc;
}

static uint8_t hevc_level_code_to_idc(uint32_t code, uint32_t w, uint32_t h, uint32_t fps,
                                      uint8_t *out_tier) {
    uint8_t idc = 0U;
    uint8_t tier = 0U;
    uint8_t min_idc = venc_hevc_compute_level_idc(w, h, fps);

    switch (code) {
    case VCU_MTK_HEVC_LEVEL_1_MAIN:   idc = 30U; tier = 0U; break;
    case VCU_MTK_HEVC_LEVEL_1_HIGH:   idc = 30U; tier = 1U; break;
    case VCU_MTK_HEVC_LEVEL_2_MAIN:   idc = 60U; tier = 0U; break;
    case VCU_MTK_HEVC_LEVEL_2_HIGH:   idc = 60U; tier = 1U; break;
    case VCU_MTK_HEVC_LEVEL_2_1_MAIN: idc = 63U; tier = 0U; break;
    case VCU_MTK_HEVC_LEVEL_2_1_HIGH: idc = 63U; tier = 1U; break;
    case VCU_MTK_HEVC_LEVEL_3_MAIN:   idc = 90U; tier = 0U; break;
    case VCU_MTK_HEVC_LEVEL_3_HIGH:   idc = 90U; tier = 1U; break;
    case VCU_MTK_HEVC_LEVEL_3_1_MAIN: idc = 93U; tier = 0U; break;
    case VCU_MTK_HEVC_LEVEL_3_1_HIGH: idc = 93U; tier = 1U; break;
    case VCU_MTK_HEVC_LEVEL_4_MAIN:   idc = 120U; tier = 0U; break;
    case VCU_MTK_HEVC_LEVEL_4_HIGH:   idc = 120U; tier = 1U; break;
    case VCU_MTK_HEVC_LEVEL_4_1_MAIN: idc = 123U; tier = 0U; break;
    case VCU_MTK_HEVC_LEVEL_4_1_HIGH: idc = 123U; tier = 1U; break;
    case VCU_MTK_HEVC_LEVEL_5_MAIN:   idc = 150U; tier = 0U; break;
    case VCU_MTK_HEVC_LEVEL_5_HIGH:   idc = 150U; tier = 1U; break;
    case VCU_MTK_HEVC_LEVEL_5_1_MAIN: idc = 153U; tier = 0U; break;
    case VCU_MTK_HEVC_LEVEL_5_1_HIGH: idc = 153U; tier = 1U; break;
    case VCU_MTK_HEVC_LEVEL_5_2_MAIN: idc = 156U; tier = 0U; break;
    case VCU_MTK_HEVC_LEVEL_5_2_HIGH: idc = 156U; tier = 1U; break;
    case VCU_MTK_HEVC_LEVEL_6_MAIN:   idc = 180U; tier = 0U; break;
    case VCU_MTK_HEVC_LEVEL_6_HIGH:   idc = 180U; tier = 1U; break;
    case VCU_MTK_HEVC_LEVEL_6_1_MAIN: idc = 183U; tier = 0U; break;
    case VCU_MTK_HEVC_LEVEL_6_1_HIGH: idc = 183U; tier = 1U; break;
    case VCU_MTK_HEVC_LEVEL_6_2_MAIN: idc = 186U; tier = 0U; break;
    case VCU_MTK_HEVC_LEVEL_6_2_HIGH: idc = 186U; tier = 1U; break;
    default:                          idc = min_idc; tier = 0U; break;
    }

    if (idc < min_idc) {
        idc = min_idc;
    }
    if (out_tier) {
        *out_tier = tier;
    }
    return idc;
}

static void fill_vui_params(const struct venc_mt6789_enc *enc, struct venc_bs_vui_params *vui) {
    memset(vui, 0, sizeof(*vui));
    vui->present = true;
    if (enc->has_color_desc) {
        vui->color_present = true;
        vui->color_primaries = (uint8_t)(enc->color_desc.color_primaries & 0xFFU);
        vui->transfer_characteristics = (uint8_t)(enc->color_desc.transform_character & 0xFFU);
        vui->matrix_coeffs = (uint8_t)(enc->color_desc.matrix_coeffs & 0xFFU);
        vui->full_range = (enc->color_desc.full_range != 0U);
    }
    if (enc->framerate > 0U) {
        vui->timing_present = true;
        vui->fps_num = enc->framerate;
        vui->fps_den = 1U;
    }
}

static void free_work_buffers(struct venc_mt6789_enc *enc) {
    if (!enc || !enc->ops) {
        return;
    }
    for (int i = 0; i < 2; i++) {
        if (enc->rec_luma[i].iova && enc->ops->free_mva) {
            enc->ops->free_mva(enc->ops->ctx, &enc->rec_luma[i]);
        }
        if (enc->rec_chroma[i].iova && enc->ops->free_mva) {
            enc->ops->free_mva(enc->ops->ctx, &enc->rec_chroma[i]);
        }
        if (enc->mv_buf[i].iova && enc->ops->free_mva) {
            enc->ops->free_mva(enc->ops->ctx, &enc->mv_buf[i]);
        }
    }
    if (enc->gce_bs_cnt_page.pa && enc->ops->free_pa_page) {
        enc->ops->free_pa_page(enc->ops->ctx, &enc->gce_bs_cnt_page);
    }
    if (enc->gce_cmds) {
        free(enc->gce_cmds);
        enc->gce_cmds = NULL;
    }
    enc->work_bufs_ready = false;
}

static int alloc_work_buffers(struct venc_mt6789_enc *enc) {
    uint32_t max_w = enc->buf_w > enc->pic_w ? enc->buf_w : enc->pic_w;
    uint32_t max_h = enc->buf_h > enc->pic_h ? enc->buf_h : enc->pic_h;
    uint32_t w_al32 = align_up_u32(max_w, 32U);
    uint32_t h_al32 = align_up_u32(max_h, 32U);
    uint64_t luma_sz64 = (uint64_t)w_al32 * (uint64_t)h_al32;
    uint64_t chroma_sz64 = luma_sz64 / 2ULL;
    uint64_t mb_cnt64 = (uint64_t)(w_al32 >> 4) * (uint64_t)(h_al32 >> 4);
    uint64_t mv_sz64 = mb_cnt64 * 128ULL + 128ULL;
    uint32_t luma_sz;
    uint32_t chroma_sz;
    uint32_t mv_sz;
    int rc;

    if (!enc->ops || !enc->ops->alloc_mva) {
        return -EINVAL;
    }
    if (luma_sz64 == 0ULL || luma_sz64 > (32ULL * 1024ULL * 1024ULL)) {
        return -EINVAL;
    }

    luma_sz = align_up_u32((uint32_t)luma_sz64, VENC_PAGE_SIZE);
    chroma_sz = align_up_u32((uint32_t)chroma_sz64, VENC_PAGE_SIZE);
    mv_sz = align_up_u32((uint32_t)mv_sz64, VENC_PAGE_SIZE);

    free_work_buffers(enc);

    for (int i = 0; i < 2; i++) {
        rc = enc->ops->alloc_mva(enc->ops->ctx, luma_sz, false, &enc->rec_luma[i]);
        if (rc != 0) {
            goto fail;
        }
        rc = enc->ops->alloc_mva(enc->ops->ctx, chroma_sz, false, &enc->rec_chroma[i]);
        if (rc != 0) {
            goto fail;
        }
        rc = enc->ops->alloc_mva(enc->ops->ctx, mv_sz, false, &enc->mv_buf[i]);
        if (rc != 0) {
            goto fail;
        }
    }

    if (enc->ops->backend == VENC_HW_BACKEND_GCE) {
        if (enc->ops->alloc_pa_page) {
            rc = enc->ops->alloc_pa_page(enc->ops->ctx, &enc->gce_bs_cnt_page);
            if (rc != 0) {
                goto fail;
            }
        }
        enc->gce_cmds = (struct gce_cmds *)calloc(1U, sizeof(*enc->gce_cmds));
        if (!enc->gce_cmds) {
            rc = -ENOMEM;
            goto fail;
        }
    }

    enc->work_bufs_ready = true;
    return 0;

fail:
    free_work_buffers(enc);
    return rc;
}

struct hw_cmd_stream {
    const struct venc_hw_ops *ops;
    struct gce_cmds *gce;
    bool use_gce;
    bool overflow;
};

static void hw_emit_write(struct hw_cmd_stream *s, uint32_t offset, uint32_t value) {
    if (s->use_gce) {
        uint32_t idx;
        if (!s->gce || s->gce->cmd_cnt >= VCODEC_CMDQ_CMD_MAX) {
            s->overflow = true;
            return;
        }
        idx = s->gce->cmd_cnt++;
        s->gce->cmd[idx] = (uint8_t)GCE_CMD_WRITE;
        s->gce->addr[idx] = (uint64_t)(MTK_VENC_HW_BASE_PHYS + offset);
        s->gce->data[idx] = (uint64_t)value;
        s->gce->mask[idx] = 0xFFFFFFFFU;
        s->gce->dma_offset[idx] = 0U;
        s->gce->dma_size[idx] = 0U;
    } else if (s->ops && s->ops->reg_write) {
        s->ops->reg_write(s->ops->ctx, offset, value);
    }
}

static void hw_emit_read_discard(struct hw_cmd_stream *s, uint32_t offset) {
    if (s->use_gce) {
        uint32_t idx;
        if (!s->gce || s->gce->cmd_cnt >= VCODEC_CMDQ_CMD_MAX) {
            s->overflow = true;
            return;
        }
        idx = s->gce->cmd_cnt++;
        s->gce->cmd[idx] = (uint8_t)GCE_CMD_READ;
        s->gce->addr[idx] = (uint64_t)(MTK_VENC_HW_BASE_PHYS + offset);
        s->gce->data[idx] = 0ULL;
        s->gce->mask[idx] = 0xFFFFFFFFU;
        s->gce->dma_offset[idx] = 0U;
        s->gce->dma_size[idx] = 0U;
    } else if (s->ops && s->ops->reg_read) {
        (void)s->ops->reg_read(s->ops->ctx, offset);
    }
}

static void hw_emit_gce_wait_eof(struct hw_cmd_stream *s) {
    uint32_t idx;
    if (!s->use_gce) {
        return;
    }
    if (!s->gce || s->gce->cmd_cnt >= VCODEC_CMDQ_CMD_MAX) {
        s->overflow = true;
        return;
    }
    idx = s->gce->cmd_cnt++;
    s->gce->cmd[idx] = (uint8_t)GCE_CMD_WAIT_EVENT;
    s->gce->addr[idx] = 0ULL;
    s->gce->data[idx] = (uint64_t)GCE_EVENT_VENC_EOF;
    s->gce->mask[idx] = 0U;
    s->gce->dma_offset[idx] = 0U;
    s->gce->dma_size[idx] = 0U;
}

static void hw_emit_gce_mem_mv(struct hw_cmd_stream *s, uint32_t reg_offset, uint64_t dst_pa) {
    uint32_t idx;
    if (!s->use_gce) {
        return;
    }
    if (!s->gce || s->gce->cmd_cnt >= VCODEC_CMDQ_CMD_MAX) {
        s->overflow = true;
        return;
    }
    idx = s->gce->cmd_cnt++;
    s->gce->cmd[idx] = (uint8_t)GCE_CMD_MEM_MV;
    s->gce->addr[idx] = (uint64_t)(MTK_VENC_HW_BASE_PHYS + reg_offset);
    s->gce->data[idx] = dst_pa;
    s->gce->mask[idx] = 0xFFFFFFFFU;
    s->gce->dma_offset[idx] = 0U;
    s->gce->dma_size[idx] = 0U;
}

static void hw_emit_reset(struct hw_cmd_stream *s) {
    hw_emit_write(s, VENC_REG_SW_RESET, 0U);
    hw_emit_read_discard(s, VENC_REG_SW_RESET);
    hw_emit_write(s, VENC_REG_SW_RESET, 1U);
    hw_emit_read_discard(s, VENC_REG_SW_RESET);
}

static void hw_emit_argb_csc(struct hw_cmd_stream *s, const struct venc_mt6789_enc *enc) {
    struct venc_argb_desc desc;
    uint32_t csc;
    bool bt709;
    bool full_range;

    if (!get_argb_desc(enc->yuv_fmt, &desc)) {
        hw_emit_write(s, VENC_REG_ARGB_FMT, 0U);
        hw_emit_write(s, VENC_REG_ARGB_PITCH, 0U);
        hw_emit_write(s, VENC_REG_ARGB_CSC, 0U);
        return;
    }
    hw_emit_write(s, VENC_REG_ARGB_FMT, desc.reg_1ec);
    hw_emit_write(s, VENC_REG_ARGB_PITCH, enc->buf_w * desc.bpp);

    bt709 = enc->has_color_desc && (enc->color_desc.color_primaries == 1U);
    full_range = enc->has_color_desc && (enc->color_desc.full_range != 0U);

    if (bt709 && full_range) {
        csc = 0x08U;
    } else if (bt709 && !full_range) {
        csc = 0x18U;
    } else if (!bt709 && full_range) {
        csc = 0x00U;
    } else {
        csc = 0x10U;
    }
    if (desc.is_10bit) {
        csc |= 0x80U;
    }
    hw_emit_write(s, VENC_REG_ARGB_CSC, csc);
}

static void hw_emit_src_planes(struct hw_cmd_stream *s,
                               const struct venc_mt6789_enc *enc,
                               const struct venc_frame_io *io) {
    uint64_t y_dma = io->src_dma[0] + io->src_offset[0];
    uint64_t u_dma = 0ULL;
    uint64_t v_dma = 0ULL;
    uint32_t y_plane_bytes = enc->buf_w * enc->buf_h;
    uint32_t uv_plane_bytes = (enc->buf_w / 2U) * (enc->buf_h / 2U);

    if (enc->yuv_fmt == VENC_YUV_FORMAT_I420) {
        if (io->num_planes >= 3U && io->src_dma[1] && io->src_dma[2]) {
            u_dma = io->src_dma[1] + io->src_offset[1];
            v_dma = io->src_dma[2] + io->src_offset[2];
        } else {
            u_dma = y_dma + y_plane_bytes;
            v_dma = u_dma + uv_plane_bytes;
        }
    } else if (enc->yuv_fmt == VENC_YUV_FORMAT_YV12) {
        uint64_t plane_v;
        uint64_t plane_u;
        if (io->num_planes >= 3U && io->src_dma[1] && io->src_dma[2]) {
            plane_v = io->src_dma[1] + io->src_offset[1];
            plane_u = io->src_dma[2] + io->src_offset[2];
        } else {
            plane_v = y_dma + y_plane_bytes;
            plane_u = plane_v + uv_plane_bytes;
        }
        u_dma = plane_u;
        v_dma = plane_v;
    } else if (enc->yuv_fmt == VENC_YUV_FORMAT_NV12 || enc->yuv_fmt == VENC_YUV_FORMAT_NV21) {
        if (io->num_planes >= 2U && io->src_dma[1]) {
            u_dma = io->src_dma[1] + io->src_offset[1];
        } else {
            u_dma = y_dma + y_plane_bytes;
        }
        v_dma = 0ULL;
    }

    hw_emit_write(s, VENC_REG_SRC_Y_ADDR, (uint32_t)(y_dma >> 4));
    hw_emit_write(s, VENC_REG_SRC_U_ADDR, (uint32_t)(u_dma >> 4));
    hw_emit_write(s, VENC_REG_SRC_V_ADDR, (uint32_t)(v_dma >> 4));
}

static void hw_emit_ref_recon_mv(struct hw_cmd_stream *s, const struct venc_mt6789_enc *enc) {
    uint32_t rec_idx = enc->ref_parity & 1U;
    uint32_t ref_idx = rec_idx ^ 1U;

    hw_emit_write(s, VENC_REG_REF_LUMA_ADDR, (uint32_t)(enc->rec_luma[ref_idx].iova >> 4));
    hw_emit_write(s, VENC_REG_REF_CHROMA_ADDR, (uint32_t)(enc->rec_chroma[ref_idx].iova >> 4));
    hw_emit_write(s, VENC_REG_REC_LUMA_ADDR, (uint32_t)(enc->rec_luma[rec_idx].iova >> 4));
    hw_emit_write(s, VENC_REG_REC_CHROMA_ADDR, (uint32_t)(enc->rec_chroma[rec_idx].iova >> 4));
    hw_emit_write(s, VENC_REG_MV1_ADDR, (uint32_t)(enc->mv_buf[rec_idx].iova >> 4));
    hw_emit_write(s, VENC_REG_MV2_ADDR, (uint32_t)(enc->mv_buf[ref_idx].iova >> 4));
}

static void hw_program_h264_frame(struct hw_cmd_stream *s,
                                  const struct venc_mt6789_enc *enc,
                                  const struct venc_frame_io *io,
                                  uint64_t bs_dma,
                                  uint32_t bs_cap,
                                  uint32_t qp,
                                  bool is_idr) {
    uint32_t mb_w = (enc->pic_w + 15U) >> 4;
    uint32_t mb_h = (enc->pic_h + 15U) >> 4;
    uint32_t diff_w = enc->buf_w - enc->pic_w;
    uint32_t w_pad;
    uint32_t h_pad = (mb_h * 16U - enc->pic_h) & 0x1FU;
    uint32_t y_pitch = ((enc->buf_w + 15U) >> 4) & 0x1FFU;
    uint32_t uv_pitch = calc_chroma_uv_pitch(enc->yuv_fmt, enc->buf_w, y_pitch) & 0x1FFU;
    uint32_t scan_type = venc_mt6789_source_scan_type(enc->yuv_fmt) & 0x7U;
    uint32_t idr_per = (enc->gop_size > 0U && enc->gop_size < 0x400U) ? enc->gop_size : 0U;
    uint32_t intra_per = (enc->intra_period > 0U && enc->intra_period < 0x1FU) ? enc->intra_period : 0U;
    uint32_t qp_clamped = qp & 0x3FU;
    uint32_t enc_info_0;
    uint32_t enc_info_2;
    uint32_t enc_info_3;
    uint32_t prof_code;
    uint32_t reg_profile;
    uint32_t reg_qp_range;
    uint32_t frm_type;
    uint32_t mode_sel;

    if (diff_w == 16U || diff_w > 32U) {
        w_pad = 0U;
    } else if (diff_w > 16U) {
        w_pad = (diff_w - 16U) & 0x3FU;
    } else {
        w_pad = diff_w & 0x3FU;
    }

    enc_info_0 = (qp_clamped << 26) | (intra_per << 14) | idr_per;
    enc_info_2 = (24U << 26) | (2U << 24) | (3U << 21) | 0x000e0000U |
                 (qp_clamped << 10) | (3U << 8) | 0x00a0U | 0x000eU;
    enc_info_3 = enc->h264_transform_8x8 ? 0x924f8000U : 0x0c4f8000U;

    if (enc->h264_profile_idc == VENC_H264_PROFILE_BASELINE) {
        prof_code = 0U;
    } else if (enc->h264_profile_idc == VENC_H264_PROFILE_MAIN) {
        prof_code = 1U;
    } else {
        prof_code = 2U;
    }

    reg_profile = ((enc->h264_cabac ? 1U : 0U) << 31) |
                  (prof_code << 29) |
                  (((uint32_t)enc->h264_level_idc & 0x3FU) << 22) |
                  ((enc->h264_transform_8x8 ? 1U : 0U) << 21);

    reg_qp_range = ((enc->rc.cfg.max_qp & 0xFFU) << 24) |
                   ((enc->rc.cfg.min_qp & 0xFFU) << 16) |
                   ((enc->rc.cfg.max_qp & 0xFFU) << 8) |
                   (enc->rc.cfg.min_qp & 0xFFU);

    hw_emit_reset(s);

    hw_emit_write(s, VENC_REG_HEVC_SLICE_CFG, 0U);
    hw_emit_write(s, VENC_REG_RC_RESET, 0U);
    hw_emit_write(s, VENC_REG_CROP_EN, 0U);
    hw_emit_write(s, VENC_REG_CROP_DIM, 0U);
    hw_emit_write(s, VENC_REG_HEVC_CLK_0, 0U);
    hw_emit_write(s, VENC_REG_HEVC_CLK_1, 0U);
    hw_emit_write(s, VENC_REG_HEVC_FPS, 0U);
    hw_emit_write(s, VENC_REG_HEVC_CLK_2, 0U);
    hw_emit_write(s, VENC_REG_HEVC_DIM_114C, 0U);
    hw_emit_write(s, VENC_REG_HEVC_CROP_1150, 0U);
    hw_emit_write(s, VENC_REG_HEVC_PIC_1154, 0U);
    hw_emit_write(s, VENC_REG_HEVC_DIM_115C, 0U);
    hw_emit_write(s, VENC_REG_HEVC_SAO, 0U);
    hw_emit_write(s, VENC_REG_HEVC_FIXED_QP, 0U);
    hw_emit_write(s, VENC_REG_HEVC_PREULTRA, 0U);

    hw_emit_write(s, VENC_REG_ENC_INFO, enc_info_0);
    hw_emit_write(s, VENC_REG_ENC_INFO_2, enc_info_2);
    hw_emit_write(s, VENC_REG_ENC_INFO_3, enc_info_3);
    hw_emit_write(s, VENC_REG_PIC_SIZE, (mb_h << 16) | mb_w);
    hw_emit_write(s, VENC_REG_SRC_FMT,
                  (scan_type << 29) | (uv_pitch << 20) | (y_pitch << 11) |
                  (w_pad << 5) | h_pad);
    hw_emit_write(s, VENC_REG_MB_CTU_CNT, mb_w * mb_h);
    hw_emit_write(s, VENC_REG_PROFILE_LEVEL, reg_profile);
    hw_emit_write(s, VENC_REG_RC_CTRL, 0U);
    hw_emit_write(s, VENC_REG_RC_PARAM, 0U);
    hw_emit_write(s, VENC_REG_QP_RANGE, reg_qp_range);
    hw_emit_write(s, VENC_REG_AQ_EXT, 0x00000006U);
    hw_emit_write(s, VENC_REG_AQ_CFG, 0x00000808U);

    hw_emit_argb_csc(s, enc);

    hw_emit_write(s, VENC_REG_SMI_ULTRA, 0x00000200U);
    hw_emit_write(s, VENC_REG_SMI_BURST_0, 0x00000021U);
    hw_emit_write(s, VENC_REG_SMI_BURST_1, 0x00000021U);
    hw_emit_write(s, VENC_REG_CORE_DIST, 0x0000015aU);
    hw_emit_write(s, VENC_REG_CORE_CFG, 0U);
    hw_emit_write(s, VENC_REG_EXT_204, 0U);
    hw_emit_write(s, VENC_REG_CORE_ID, 0U);
    hw_emit_write(s, VENC_REG_AFBC_MODE, 0U);

    frm_type = 0x03320400U;
    if (is_idr) {
        frm_type |= 0x0000b006U | ((enc->idr_id & 1U) << 3);
    } else {
        frm_type |= 0x00008000U;
        if ((enc->poc & 0xFFFFU) != ((enc->idr_frame_num + 1U) & 0xFFFFU)) {
            frm_type |= 0x00000100U;
        }
    }

    hw_emit_write(s, VENC_REG_FRM_TYPE, frm_type);
    hw_emit_write(s, VENC_REG_GOP_IDX, 0U);
    hw_emit_write(s, VENC_REG_FRM_NUM, is_idr ? 0U : (enc->frame_num & 0xFFFFU));
    hw_emit_write(s, VENC_REG_POC, is_idr ? 0U : (enc->poc & 0xFFFFU));
    hw_emit_write(s, VENC_REG_CORE_FRM_DELTA, 0U);
    hw_emit_write(s, VENC_REG_IDR_FRM_NUM, enc->idr_frame_num & 0xFFFFU);
    hw_emit_write(s, VENC_REG_REF_DIST, 0x000000ffU);
    hw_emit_write(s, VENC_REG_NONREF_CNT, 0U);
    hw_emit_write(s, VENC_REG_SLICE_CTRL, 0U);

    hw_emit_write(s, VENC_REG_BS_SIZE, bs_cap >> 7);
    hw_emit_write(s, VENC_REG_BS_ADDR, (uint32_t)(bs_dma >> 4));
    hw_emit_src_planes(s, enc, io);
    hw_emit_ref_recon_mv(s, enc);

    if (s->use_gce) {
        hw_emit_write(s, VENC_REG_GCE_CTRL, 0U);
        hw_emit_write(s, VENC_REG_GCE_IRQ_CFG, 0x0000000fU);
        hw_emit_write(s, VENC_REG_IRQ_EN, 0U);
    } else {
        hw_emit_write(s, VENC_REG_GCE_CTRL, 0U);
        hw_emit_write(s, VENC_REG_GCE_IRQ_CFG, 0U);
        hw_emit_write(s, VENC_REG_IRQ_EN, VENC_IRQ_EN_H264_MMIO);
    }

    mode_sel = VENC_MODE_SEL_H264_CQP_BASE;
    mode_sel &= ~(VENC_MODE_SEL_RC_ENABLE_BIT | VENC_MODE_SEL_RCPU_BITS_MASK);
    hw_emit_write(s, VENC_REG_HW_MODE_SEL, mode_sel);

    hw_emit_write(s, VENC_REG_START, 1U);
    hw_emit_write(s, VENC_REG_CMD_TRIGGER, VENC_CMD_ENCODE_FRAME);
}

static void hw_program_hevc_frame(struct hw_cmd_stream *s,
                                  const struct venc_mt6789_enc *enc,
                                  const struct venc_frame_io *io,
                                  uint64_t bs_dma,
                                  uint32_t bs_cap,
                                  uint32_t qp,
                                  bool is_idr) {
    uint32_t buf_w_al16 = align_up_u32(enc->buf_w, 16U);
    uint32_t buf_h_al16 = align_up_u32(enc->buf_h, 16U);
    uint32_t w_mb = buf_w_al16 >> 4;
    uint32_t h_mb = buf_h_al16 >> 4;
    uint32_t ctu_cnt = ((enc->buf_w + 31U) >> 5) * ((enc->buf_h + 31U) >> 5);
    uint32_t w_crop_pad = (align_up_u32(enc->pic_w, 16U) - enc->pic_w) & 0xFU;
    uint32_t h_crop_pad = (align_up_u32(enc->pic_h, 16U) - enc->pic_h) & 0xFU;
    uint32_t reg_ctu_cnt = (1U << 31) |
                           (w_crop_pad << 26) |
                           ((h_crop_pad >> 1) << 22) |
                           (h_crop_pad << 17) |
                           (ctu_cnt & 0x1FFFFU);
    uint32_t w_pad = (enc->buf_w - enc->pic_w) & 0x3FU;
    uint32_t h_pad = (buf_h_al16 - enc->pic_h) & 0x1FU;
    uint32_t y_pitch = (buf_w_al16 >> 4) & 0x1FFU;
    uint32_t uv_pitch = calc_chroma_uv_pitch(enc->yuv_fmt, enc->buf_w, y_pitch) & 0x1FFU;
    uint32_t scan_type = venc_mt6789_source_scan_type(enc->yuv_fmt) & 0x7U;
    uint32_t idr_per = (enc->gop_size > 0x3FFU) ? 0x3FFU : enc->gop_size;
    uint32_t intra_per = (enc->intra_period > 0x3FFU) ? 0x3FFU : enc->intra_period;
    uint32_t qp_clamped = qp & 0x3FU;
    uint32_t enc_info_0;
    uint32_t enc_info_2;
    uint32_t reg_profile;
    uint32_t reg_qp_range;
    uint32_t reg_rc_param;
    uint32_t frm_type;
    uint32_t mode_sel;
    uint32_t fps_clamped = enc->framerate ? enc->framerate : 30U;

    enc_info_0 = (qp_clamped << 26) | (intra_per << 14) | idr_per;
    enc_info_2 = (qp_clamped << 10) | 0x000003a0U;

    reg_profile = (((uint32_t)enc->hevc_profile_code & 0x7U) << 29) |
                  (((uint32_t)enc->hevc_level_code & 0x3FU) << 22);

    reg_qp_range = ((enc->rc.cfg.max_qp & 0xFFU) << 24) |
                   ((enc->rc.cfg.min_qp & 0xFFU) << 16) |
                   ((enc->rc.cfg.max_qp & 0xFFU) << 8) |
                   (enc->rc.cfg.min_qp & 0xFFU);

    reg_rc_param = (1U << 28) | ((fps_clamped & 0xFFFU) << 16) | 0x0500U;

    hw_emit_reset(s);

    hw_emit_write(s, VENC_REG_NONREF_CNT, 0U);
    hw_emit_write(s, VENC_REG_GOP_IDX, 0U);
    hw_emit_write(s, VENC_REG_CROP_DIM, 0U);
    hw_emit_write(s, VENC_REG_EXT_204, 0U);
    hw_emit_write(s, VENC_REG_AFBC_MODE, 0U);

    hw_emit_write(s, VENC_REG_CORE_DIST, 0x00000158U);
    hw_emit_write(s, VENC_REG_CORE_CFG, 0U);
    hw_emit_write(s, VENC_REG_CORE_ID, 0U);

    hw_emit_write(s, VENC_REG_ENC_INFO, enc_info_0);
    hw_emit_write(s, VENC_REG_ENC_INFO_2, enc_info_2);
    hw_emit_write(s, VENC_REG_ENC_INFO_3, 0U);
    hw_emit_write(s, VENC_REG_REF_DIST, 0x200100ffU);
    hw_emit_write(s, VENC_REG_PIC_SIZE, (h_mb << 16) | w_mb);
    hw_emit_write(s, VENC_REG_SRC_FMT,
                  (scan_type << 29) | (uv_pitch << 20) | (y_pitch << 11) |
                  (w_pad << 5) | h_pad);
    hw_emit_write(s, VENC_REG_HEVC_PIC_1154, (uv_pitch << 16) | y_pitch);
    hw_emit_write(s, VENC_REG_MB_CTU_CNT, reg_ctu_cnt);
    hw_emit_write(s, VENC_REG_HEVC_DIM_114C, (buf_h_al16 << 16) | enc->buf_w);
    hw_emit_write(s, VENC_REG_HEVC_CROP_1150, 0U);
    hw_emit_write(s, VENC_REG_HEVC_DIM_115C, (h_mb << 12) | w_mb);

    hw_emit_argb_csc(s, enc);

    hw_emit_write(s, VENC_REG_PROFILE_LEVEL, reg_profile);
    hw_emit_write(s, VENC_REG_HEVC_SLICE_CFG, 0x0000213bU);
    hw_emit_write(s, VENC_REG_SLICE_CTRL, 0U);
    hw_emit_write(s, VENC_REG_RC_CTRL, 0x00060000U);
    hw_emit_write(s, VENC_REG_RC_PARAM, reg_rc_param);
    hw_emit_write(s, VENC_REG_QP_RANGE, reg_qp_range);
    hw_emit_write(s, VENC_REG_AQ_CFG, 0x00000808U);
    hw_emit_write(s, VENC_REG_CROP_EN, 0x00000010U);
    hw_emit_write(s, VENC_REG_HEVC_PREULTRA, 0x000001ffU);
    hw_emit_write(s, VENC_REG_SMI_ULTRA, 0x00000600U);
    hw_emit_write(s, VENC_REG_SMI_BURST_0, 0x00000021U);
    hw_emit_write(s, VENC_REG_SMI_BURST_1, 0x00000021U);
    hw_emit_write(s, VENC_REG_HEVC_CLK_0, 0x80000040U);
    hw_emit_write(s, VENC_REG_HEVC_CLK_1, 1U);
    hw_emit_write(s, VENC_REG_HEVC_FPS, fps_clamped);
    hw_emit_write(s, VENC_REG_HEVC_CLK_2, 1U);
    hw_emit_write(s, VENC_REG_HEVC_FIXED_QP, 1U);

    hw_emit_write(s, VENC_REG_CORE_FRM_DELTA, 0U);
    hw_emit_write(s, VENC_REG_ENC_INFO_2, enc_info_2);
    hw_emit_write(s, VENC_REG_ENC_INFO_3, 0U);

    if (is_idr) {
        frm_type = (1U << 15) | ((enc->idr_id & 1U) << 3) | (1U << 2) | 2U;
    } else {
        frm_type = (1U << 15);
        if (enc->frame_num > 1U) {
            frm_type |= (1U << 8);
        }
    }

    hw_emit_write(s, VENC_REG_FRM_TYPE, frm_type);
    hw_emit_write(s, VENC_REG_FRM_NUM, is_idr ? 0U : (enc->frame_num & 0xFFFFU));
    hw_emit_write(s, VENC_REG_POC, is_idr ? 0U : (enc->poc & 0xFFU));
    hw_emit_write(s, VENC_REG_IDR_FRM_NUM, enc->idr_frame_num & 0xFFFFU);
    hw_emit_write(s, VENC_REG_REF_DIST, 0x200100ffU);
    hw_emit_write(s, VENC_REG_HEVC_SAO, 0U);
    hw_emit_write(s, VENC_REG_HEVC_SLICE_CFG, 0x000021bbU);
    hw_emit_write(s, VENC_REG_RC_CTRL, 0x00040000U);
    hw_emit_write(s, VENC_REG_RC_PARAM, reg_rc_param);
    hw_emit_write(s, VENC_REG_QP_RANGE, reg_qp_range);
    hw_emit_write(s, VENC_REG_AQ_CFG, 0x00000808U);
    hw_emit_write(s, VENC_REG_RC_RESET, 0U);
    hw_emit_write(s, VENC_REG_AQ_EXT, 0U);

    hw_emit_write(s, VENC_REG_BS_SIZE, bs_cap >> 7);
    hw_emit_write(s, VENC_REG_BS_ADDR, (uint32_t)(bs_dma >> 4));
    hw_emit_src_planes(s, enc, io);
    hw_emit_ref_recon_mv(s, enc);

    mode_sel = VENC_MODE_SEL_HEVC_CQP_BASE;
    if (enc->encoded_frames == 0ULL) {
        mode_sel |= VENC_MODE_SEL_FIRST_FRAME_BIT;
    }
    mode_sel &= ~(VENC_MODE_SEL_RC_ENABLE_BIT | VENC_MODE_SEL_RCPU_BITS_MASK);
    hw_emit_write(s, VENC_REG_HW_MODE_SEL, mode_sel);

    if (s->use_gce) {
        hw_emit_write(s, VENC_REG_IRQ_EN, 0U);
        hw_emit_write(s, VENC_REG_GCE_IRQ_CFG, 0x0000000fU);
        hw_emit_write(s, VENC_REG_GCE_CTRL, 0U);
    } else {
        hw_emit_write(s, VENC_REG_GCE_IRQ_CFG, 0U);
        hw_emit_write(s, VENC_REG_IRQ_EN, VENC_IRQ_EN_HEVC_MMIO);
        hw_emit_write(s, VENC_REG_GCE_CTRL, 0U);
    }

    hw_emit_write(s, VENC_REG_START, 1U);
    hw_emit_write(s, VENC_REG_CMD_TRIGGER, VENC_CMD_ENCODE_FRAME);
}

int venc_mt6789_init(struct venc_mt6789_enc *enc,
                     const struct venc_hw_ops *ops,
                     enum venc_hw_codec codec,
                     uint64_t ap_inst_addr,
                     uint32_t ctx_id) {
    if (!enc || !ops || (codec != VENC_HW_CODEC_H264 && codec != VENC_HW_CODEC_HEVC)) {
        return -EINVAL;
    }

    memset(enc, 0, sizeof(*enc));
    enc->ops = ops;
    enc->codec = codec;
    enc->ap_inst_addr = ap_inst_addr;
    enc->ctx_id = ctx_id;
    enc->gce_handle = (uint64_t)(uintptr_t)enc;
    enc->gce_flush_order = 0U;
    enc->framerate = 30U;
    enc->gop_size = 30U;
    enc->h264_profile_idc = (uint8_t)VENC_H264_PROFILE_HIGH;
    enc->h264_level_idc = 41U;
    enc->h264_cabac = true;
    enc->h264_transform_8x8 = true;
    enc->hevc_profile_code = 0U;
    enc->hevc_level_code = 51U;
    enc->hevc_level_idc = 153U;
    return 0;
}

int venc_mt6789_configure(struct venc_mt6789_enc *enc,
                          const struct venc_vcu_config *cfg,
                          uint32_t out_sizeimage[VENC_VIDEO_MAX_PLANES]) {
    struct venc_rc_config rc_cfg;
    struct venc_argb_desc argb_desc;
    bool is_argb32 = false;
    uint32_t pic_w;
    uint32_t pic_h;
    uint32_t buf_w;
    uint32_t buf_h;
    uint32_t bs_est;
    int rc;

    if (!enc || !cfg) {
        return -EINVAL;
    }
    if (cfg->svp_mode != 0U) {
        return -EOPNOTSUPP;
    }

    pic_w = cfg->pic_w;
    pic_h = cfg->pic_h;
    if (pic_w < VENC_MIN_WIDTH || pic_w > VENC_MAX_WIDTH ||
        pic_h < VENC_MIN_HEIGHT || pic_h > VENC_MAX_HEIGHT ||
        (pic_w & 1U) != 0U || (pic_h & 1U) != 0U) {
        return -EINVAL;
    }

    if (venc_mt6789_source_scan_type(cfg->input_fourcc) >= 5U) {
        return -EINVAL;
    }

    if (get_argb_desc(cfg->input_fourcc, &argb_desc) && argb_desc.bpp == 4U) {
        is_argb32 = true;
    }

    buf_w = cfg->buf_w >= pic_w ? cfg->buf_w : align_up_u32(pic_w, is_argb32 ? 4U : 16U);
    buf_h = cfg->buf_h >= pic_h ? cfg->buf_h : align_up_u32(pic_h, 16U);
    if ((is_argb32 ? ((buf_w & 3U) != 0U) : ((buf_w & 15U) != 0U)) ||
        (buf_h & 1U) != 0U || buf_w > 4096U || buf_h > 4096U) {
        return -EINVAL;
    }

    enc->pic_w = pic_w;
    enc->pic_h = pic_h;
    enc->buf_w = buf_w;
    enc->buf_h = buf_h;
    enc->yuv_fmt = cfg->input_fourcc;
    enc->framerate = (cfg->framerate > 0U && cfg->framerate <= 240U) ? cfg->framerate : 30U;
    enc->gop_size = cfg->gop_size;
    enc->intra_period = cfg->intra_period;
    enc->prepend_header = (cfg->prependheader != 0U);

    if (cfg->color_desc.color_primaries != 0U ||
        cfg->color_desc.transform_character != 0U ||
        cfg->color_desc.matrix_coeffs != 0U ||
        cfg->color_desc.full_range != 0U) {
        enc->color_desc = cfg->color_desc;
        enc->has_color_desc = true;
    } else {
        enc->has_color_desc = false;
    }

    if (enc->codec == VENC_HW_CODEC_H264) {
        switch (cfg->profile) {
        case VCU_V4L2_H264_PROFILE_BASELINE:
            enc->h264_profile_idc = (uint8_t)VENC_H264_PROFILE_BASELINE;
            enc->h264_constrained_baseline = false;
            enc->h264_constrained_high = false;
            enc->h264_cabac = false;
            enc->h264_transform_8x8 = false;
            break;
        case VCU_V4L2_H264_PROFILE_CONSTRAINED_BASELINE:
            enc->h264_profile_idc = (uint8_t)VENC_H264_PROFILE_BASELINE;
            enc->h264_constrained_baseline = true;
            enc->h264_constrained_high = false;
            enc->h264_cabac = false;
            enc->h264_transform_8x8 = false;
            break;
        case VCU_V4L2_H264_PROFILE_MAIN:
            enc->h264_profile_idc = (uint8_t)VENC_H264_PROFILE_MAIN;
            enc->h264_constrained_baseline = false;
            enc->h264_constrained_high = false;
            enc->h264_cabac = true;
            enc->h264_transform_8x8 = false;
            break;
        case VCU_V4L2_H264_PROFILE_CONSTRAINED_HIGH:
            enc->h264_profile_idc = (uint8_t)VENC_H264_PROFILE_HIGH;
            enc->h264_constrained_baseline = false;
            enc->h264_constrained_high = true;
            enc->h264_cabac = true;
            enc->h264_transform_8x8 = true;
            break;
        case VCU_V4L2_H264_PROFILE_HIGH:
        default:
            enc->h264_profile_idc = (uint8_t)VENC_H264_PROFILE_HIGH;
            enc->h264_constrained_baseline = false;
            enc->h264_constrained_high = false;
            enc->h264_cabac = true;
            enc->h264_transform_8x8 = true;
            break;
        }
        enc->h264_level_idc = v4l2_h264_level_to_idc(cfg->level, pic_w, pic_h, enc->framerate);
    } else {
        if (cfg->profile == VCU_MTK_HEVC_PROFILE_MAIN_10) {
            return -EOPNOTSUPP;
        }
        enc->hevc_profile_code = (cfg->profile == VCU_MTK_HEVC_PROFILE_MAIN_STILL) ? 1U : 0U;
        enc->hevc_level_idc = hevc_level_code_to_idc(cfg->level, pic_w, pic_h,
                                                     enc->framerate, &enc->hevc_tier_flag);
        enc->hevc_level_code = (uint8_t)(enc->hevc_level_idc / 3U);
    }

    memset(&rc_cfg, 0, sizeof(rc_cfg));
    if (cfg->bitratemode == VCU_V4L2_BITRATE_MODE_CBR) {
        rc_cfg.mode = VENC_RC_MODE_CBR;
    } else if (cfg->bitratemode >= VCU_V4L2_BITRATE_MODE_CQ) {
        rc_cfg.mode = VENC_RC_MODE_CQ;
    } else {
        rc_cfg.mode = VENC_RC_MODE_VBR;
    }
    rc_cfg.width = pic_w;
    rc_cfg.height = pic_h;
    rc_cfg.bitrate_bps = cfg->bitrate ? cfg->bitrate : 4000000U;
    rc_cfg.fps = enc->framerate;
    rc_cfg.gop_size = enc->gop_size;
    rc_cfg.min_qp = cfg->min_qp;
    rc_cfg.max_qp = cfg->max_qp;
    rc_cfg.ip_qp_delta = ((int32_t)cfg->i_p_qp_delta < 0 || cfg->i_p_qp_delta > 12U) ?
                         2 : (int32_t)cfg->i_p_qp_delta;
    rc_cfg.fixed_qp_i = cfg->i_qp;
    rc_cfg.fixed_qp_p = cfg->p_qp;
    rc_cfg.is_hevc = (enc->codec == VENC_HW_CODEC_HEVC);

    rc = venc_rc_init(&enc->rc, &rc_cfg);
    if (rc != 0) {
        return rc;
    }

    rc = alloc_work_buffers(enc);
    if (rc != 0) {
        return rc;
    }

    enc->ref_parity = 0U;
    enc->frame_num = 0U;
    enc->poc = 0U;
    enc->idr_frame_num = 0U;
    enc->idr_id = 0U;
    enc->encoded_frames = 0ULL;
    enc->hdr_valid = false;
    enc->cached_hdr_len = 0U;
    enc->configured = true;

    if (out_sizeimage) {
        memset(out_sizeimage, 0, sizeof(uint32_t) * VENC_VIDEO_MAX_PLANES);
        bs_est = align_up_u32(buf_w * buf_h, VENC_PAGE_SIZE);
        if (bs_est < (512U * 1024U)) {
            bs_est = 512U * 1024U;
        }
        out_sizeimage[0] = bs_est;
    }

    return 0;
}

int venc_mt6789_set_param(struct venc_mt6789_enc *enc,
                          uint32_t param_id,
                          const uint32_t *data,
                          uint32_t data_item,
                          const struct venc_vcu_config *cfg) {
    if (!enc) {
        return -EINVAL;
    }

    switch (param_id) {
    case VENC_SET_PARAM_FORCE_INTRA:
        venc_rc_force_idr(&enc->rc);
        return 0;
    case VENC_SET_PARAM_ADJUST_BITRATE:
        if (data_item >= 1U && data) {
            venc_rc_set_bitrate(&enc->rc, data[0]);
        }
        return 0;
    case VENC_SET_PARAM_ADJUST_FRAMERATE:
        if (data_item >= 1U && data && data[0] > 0U && data[0] <= 240U) {
            if (enc->framerate != data[0]) {
                enc->framerate = data[0];
                enc->hdr_valid = false;
            }
            venc_rc_set_framerate(&enc->rc, data[0]);
        }
        return 0;
    case VENC_SET_PARAM_GOP_SIZE:
        if (data_item >= 1U && data) {
            enc->gop_size = data[0];
            venc_rc_set_gop(&enc->rc, data[0]);
        }
        return 0;
    case VENC_SET_PARAM_INTRA_PERIOD:
        if (data_item >= 1U && data) {
            enc->intra_period = data[0];
        }
        return 0;
    case VENC_SET_PARAM_PREPEND_HEADER:
        enc->prepend_header = true;
        return 0;
    case VENC_SET_PARAM_PREPEND_SPSPPS_TO_IDR:
        if (data_item >= 1U && data) {
            enc->prepend_header = (data[0] != 0U);
        }
        return 0;
    case VENC_SET_PARAM_BITRATE_MODE:
        if (data_item >= 1U && data) {
            if (data[0] == VCU_V4L2_BITRATE_MODE_CBR) {
                venc_rc_set_mode(&enc->rc, VENC_RC_MODE_CBR);
            } else if (data[0] >= VCU_V4L2_BITRATE_MODE_CQ) {
                venc_rc_set_mode(&enc->rc, VENC_RC_MODE_CQ);
            } else {
                venc_rc_set_mode(&enc->rc, VENC_RC_MODE_VBR);
            }
        }
        return 0;
    case VENC_SET_PARAM_COLOR_DESC:
        if (cfg) {
            enc->color_desc = cfg->color_desc;
            enc->has_color_desc = true;
            enc->hdr_valid = false;
        }
        return 0;
    case VENC_SET_PARAM_ADJUST_MAX_QP:
        if (data_item >= 1U && data && (int32_t)data[0] > 0 && data[0] <= 51U) {
            venc_rc_set_qp_bounds(&enc->rc, enc->rc.cfg.min_qp, data[0]);
        }
        return 0;
    case VENC_SET_PARAM_ADJUST_MIN_QP:
        if (data_item >= 1U && data && (int32_t)data[0] >= 0 && data[0] <= 51U) {
            venc_rc_set_qp_bounds(&enc->rc, data[0], enc->rc.cfg.max_qp);
        }
        return 0;
    case VENC_SET_PARAM_ADJUST_I_P_QP_DELTA:
        if (data_item >= 1U && data && (int32_t)data[0] >= 0 && data[0] <= 12U) {
            venc_rc_set_ip_qp_delta(&enc->rc, (int32_t)data[0]);
        }
        return 0;
    case VENC_SET_PARAM_ADJUST_FRAME_LEVEL_QP:
        if (data_item >= 1U && data && (int32_t)data[0] > 0 && data[0] <= 51U) {
            venc_rc_set_frame_qp_override(&enc->rc, data[0]);
        }
        return 0;
    case VENC_SET_PARAM_SKIP_FRAME:
    case VENC_SET_PARAM_SCENARIO:
    case VENC_SET_PARAM_NONREFP:
    case VENC_SET_PARAM_NONREFPFREQ:
    case VENC_SET_PARAM_DETECTED_FRAMERATE:
    case VENC_SET_PARAM_RFS_ON:
    case VENC_SET_PARAM_OPERATION_RATE:
    case VENC_SET_PARAM_ROI_ON:
    case VENC_SET_PARAM_HEIF_GRID_SIZE:
    case VENC_SET_PARAM_TSVC:
    case VENC_SET_PARAM_ENABLE_HIGHQUALITY:
    case VENC_SET_PARAM_ENABLE_DUMMY_NAL:
    case VENC_SET_PARAM_ADJUST_QP_CONTROL_MODE:
        return 0;
    case VENC_SET_PARAM_SEC_MODE:
        if (data_item >= 1U && data && data[0] != 0U) {
            return -EOPNOTSUPP;
        }
        return 0;
    default:
        return 0;
    }
}

static int build_sequence_headers(const struct venc_mt6789_enc *enc,
                                  uint8_t *buf, size_t cap, size_t *out_len) {
    if (enc->codec == VENC_HW_CODEC_H264) {
        struct venc_h264_hdr_params hp;
        memset(&hp, 0, sizeof(hp));
        hp.width = enc->pic_w;
        hp.height = enc->pic_h;
        hp.profile_idc = enc->h264_profile_idc;
        hp.level_idc = enc->h264_level_idc;
        hp.constrained_baseline = enc->h264_constrained_baseline;
        hp.constrained_high = enc->h264_constrained_high;
        hp.cabac = enc->h264_cabac;
        hp.transform_8x8 = enc->h264_transform_8x8;
        hp.max_num_ref_frames = 1U;
        hp.log2_max_frame_num_minus4 = 12U;
        hp.log2_max_pic_order_cnt_lsb_minus4 = 12U;
        hp.init_qp_minus26 = 0;
        hp.chroma_qp_index_offset = 0;
        hp.deblocking_filter_control_present = true;
        fill_vui_params(enc, &hp.vui);
        return venc_bs_write_h264_headers(&hp, buf, cap, out_len);
    } else {
        struct venc_hevc_hdr_params hp;
        memset(&hp, 0, sizeof(hp));
        hp.width = enc->pic_w;
        hp.height = enc->pic_h;
        hp.profile_idc = (enc->hevc_profile_code == 1U) ? 3U : 1U;
        hp.tier_flag = enc->hevc_tier_flag;
        hp.level_idc = enc->hevc_level_idc;
        hp.max_num_reorder_pics = 0U;
        hp.max_dec_pic_buffering_minus1 = 1U;
        hp.log2_min_luma_coding_block_size_minus3 = 1U;
        hp.log2_diff_max_min_luma_coding_block_size = 1U;
        hp.log2_min_transform_block_size_minus2 = 1U;
        hp.log2_diff_max_min_transform_block_size = 1U;
        hp.max_transform_hierarchy_depth_inter = 1U;
        hp.max_transform_hierarchy_depth_intra = 0U;
        hp.amp_enabled = false;
        hp.sao_enabled = true;
        hp.pcm_enabled = false;
        hp.temporal_mvp_enabled = true;
        hp.strong_intra_smoothing_enabled = true;
        hp.init_qp_minus26 = 0;
        hp.cb_qp_offset = 0;
        hp.cr_qp_offset = 0;
        hp.cu_qp_delta_enabled = false;
        fill_vui_params(enc, &hp.vui);
        return venc_bs_write_hevc_headers(&hp, buf, cap, out_len);
    }
}

static int validate_src_planes(const struct venc_mt6789_enc *enc,
                               const struct venc_frame_io *io) {
    struct venc_argb_desc desc;
    uint64_t y_bytes = (uint64_t)enc->buf_w * (uint64_t)enc->buf_h;
    uint64_t nv_uv_bytes = (uint64_t)enc->buf_w * (uint64_t)(enc->buf_h / 2U);
    uint64_t tri_uv_bytes = (uint64_t)(enc->buf_w / 2U) * (uint64_t)(enc->buf_h / 2U);

    if (io->num_planes == 0U || io->num_planes > 3U) {
        return -EINVAL;
    }

    for (uint32_t i = 0U; i < io->num_planes; i++) {
        if (io->src_dma[i] == 0ULL) {
            return -EINVAL;
        }
        if (((io->src_dma[i] | (uint64_t)io->src_offset[i]) & 15ULL) != 0ULL) {
            return -EINVAL;
        }
        if (io->src_size[i] < io->src_offset[i]) {
            return -EINVAL;
        }
    }

    if (get_argb_desc(enc->yuv_fmt, &desc)) {
        uint64_t req = (uint64_t)enc->buf_w * (uint64_t)enc->buf_h * (uint64_t)desc.bpp;
        if (io->num_planes != 1U) {
            return -EINVAL;
        }
        if ((uint64_t)(io->src_size[0] - io->src_offset[0]) < req) {
            return -EINVAL;
        }
        return 0;
    }

    if (enc->yuv_fmt == VENC_YUV_FORMAT_NV12 || enc->yuv_fmt == VENC_YUV_FORMAT_NV21) {
        if (io->num_planes == 1U) {
            if ((uint64_t)(io->src_size[0] - io->src_offset[0]) < y_bytes + nv_uv_bytes) {
                return -EINVAL;
            }
            return 0;
        }
        if (io->num_planes == 2U) {
            if ((uint64_t)(io->src_size[0] - io->src_offset[0]) < y_bytes ||
                (uint64_t)(io->src_size[1] - io->src_offset[1]) < nv_uv_bytes) {
                return -EINVAL;
            }
            return 0;
        }
        return -EINVAL;
    }

    if (enc->yuv_fmt == VENC_YUV_FORMAT_I420 || enc->yuv_fmt == VENC_YUV_FORMAT_YV12) {
        if (io->num_planes == 1U) {
            if ((uint64_t)(io->src_size[0] - io->src_offset[0]) < y_bytes + 2ULL * tri_uv_bytes) {
                return -EINVAL;
            }
            return 0;
        }
        if (io->num_planes == 3U) {
            if ((uint64_t)(io->src_size[0] - io->src_offset[0]) < y_bytes ||
                (uint64_t)(io->src_size[1] - io->src_offset[1]) < tri_uv_bytes ||
                (uint64_t)(io->src_size[2] - io->src_offset[2]) < tri_uv_bytes) {
                return -EINVAL;
            }
            return 0;
        }
        return -EINVAL;
    }

    return -EINVAL;
}

static int get_sequence_headers(struct venc_mt6789_enc *enc,
                                const uint8_t **out_hdr,
                                size_t *out_len) {
    if (!enc->hdr_valid) {
        size_t len = 0U;
        int rc = build_sequence_headers(enc, enc->cached_hdr, sizeof(enc->cached_hdr), &len);
        if (rc != 0) {
            return rc;
        }
        enc->cached_hdr_len = len;
        enc->hdr_valid = true;
    }
    *out_hdr = enc->cached_hdr;
    *out_len = enc->cached_hdr_len;
    return 0;
}

int venc_mt6789_encode_header(struct venc_mt6789_enc *enc,
                              uint64_t bs_dma,
                              uint32_t bs_capacity,
                              uint32_t *out_bytes) {
    const uint8_t *hdr = NULL;
    size_t hdr_len = 0U;
    void *bs_va;
    int rc;

    if (!enc || !enc->configured || !enc->ops || !enc->ops->map_io_iova || !out_bytes ||
        bs_dma == 0ULL || (bs_dma & 15ULL) != 0ULL || bs_capacity < 64U) {
        return -EINVAL;
    }

    rc = get_sequence_headers(enc, &hdr, &hdr_len);
    if (rc != 0) {
        return rc;
    }
    if (hdr_len > bs_capacity) {
        return -ENOSPC;
    }

    bs_va = enc->ops->map_io_iova(enc->ops->ctx, bs_dma, (uint32_t)hdr_len, false);
    if (!bs_va) {
        return -EIO;
    }
    memcpy(bs_va, hdr, hdr_len);
    venc_wc_barrier();
    if (enc->ops->unmap_io_iova) {
        enc->ops->unmap_io_iova(enc->ops->ctx, bs_va, (uint32_t)hdr_len);
    }

    *out_bytes = (uint32_t)hdr_len;
    return 0;
}

int venc_mt6789_encode_frame(struct venc_mt6789_enc *enc,
                             const struct venc_frame_io *io,
                             struct venc_frame_result *res) {
    bool is_idr = false;
    uint32_t qp;
    const uint8_t *hdr = NULL;
    size_t hdr_len = 0U;
    uint64_t hw_bs_dma;
    uint32_t hw_bs_cap;
    uint32_t hw_bytes = 0U;
    uint32_t irq_status = 0U;
    uint32_t isr_timeout = 0U;
    bool use_gce;
    struct gce_cmds *gce_buf = NULL;
    struct hw_cmd_stream stream;
    int rc = 0;

    if (!res) {
        return -EINVAL;
    }
    memset(res, 0, sizeof(*res));

    if (!enc || !enc->configured || !enc->work_bufs_ready || !enc->ops || !io) {
        return -EINVAL;
    }
    if (io->bs_dma == 0ULL || (io->bs_dma & 15ULL) != 0ULL || io->bs_capacity < 256U) {
        return -EINVAL;
    }
    if (validate_src_planes(enc, io) != 0) {
        return -EINVAL;
    }

    qp = venc_rc_select_qp(&enc->rc, &is_idr);
    res->is_key_frame = is_idr;
    res->used_qp = qp;

    hw_bs_dma = io->bs_dma;
    hw_bs_cap = io->bs_capacity;

    if (is_idr && enc->prepend_header) {
        if (!enc->ops->map_io_iova) {
            return -EINVAL;
        }
        rc = get_sequence_headers(enc, &hdr, &hdr_len);
        if (rc != 0) {
            return rc;
        }
        if ((uint32_t)hdr_len + 256U > io->bs_capacity) {
            return -ENOSPC;
        }
        hw_bs_dma = io->bs_dma;
        hw_bs_cap = (io->bs_capacity - (uint32_t)hdr_len) & ~127U;
        if (hw_bs_cap < 256U) {
            return -ENOSPC;
        }
    }

    use_gce = (enc->ops->backend == VENC_HW_BACKEND_GCE);
    if (use_gce) {
        if (!enc->ops->gce_flush_and_wait || !enc->gce_cmds ||
            !enc->gce_bs_cnt_page.pa || !enc->gce_bs_cnt_page.cpu_va ||
            enc->gce_bs_cnt_page.size < 8U) {
            return -EINVAL;
        }
        gce_buf = enc->gce_cmds;
        gce_buf->cmd_cnt = 0U;
    } else {
        if (!enc->ops->reg_write || !enc->ops->reg_read || !enc->ops->wait_isr) {
            return -EINVAL;
        }
        if (enc->ops->power_on) {
            rc = enc->ops->power_on(enc->ops->ctx, enc->ap_inst_addr, enc->ctx_id, 0U);
            if (rc != 0) {
                return rc;
            }
        }
    }

    stream.ops = enc->ops;
    stream.gce = gce_buf;
    stream.use_gce = use_gce;
    stream.overflow = false;

    if (enc->codec == VENC_HW_CODEC_H264) {
        hw_program_h264_frame(&stream, enc, io, hw_bs_dma, hw_bs_cap, qp, is_idr);
    } else {
        hw_program_hevc_frame(&stream, enc, io, hw_bs_dma, hw_bs_cap, qp, is_idr);
    }

    if (use_gce) {
        volatile uint32_t *gce_words = (volatile uint32_t *)enc->gce_bs_cnt_page.cpu_va;
        uint32_t order;

        hw_emit_gce_wait_eof(&stream);
        hw_emit_gce_mem_mv(&stream, VENC_REG_BS_BYTE_CNT, enc->gce_bs_cnt_page.pa);
        hw_emit_gce_mem_mv(&stream, VENC_REG_IRQ_STATUS, enc->gce_bs_cnt_page.pa + 4ULL);
        hw_emit_write(&stream, VENC_REG_IRQ_ACK, VENC_IRQ_STATUS_FRM | VENC_IRQ_STATUS_DRAM);
        if (enc->codec == VENC_HW_CODEC_HEVC) {
            hw_emit_write(&stream, VENC_REG_HEVC_SLICE_CFG, 0U);
        }
        hw_emit_write(&stream, VENC_REG_START, 0U);

        if (stream.overflow) {
            return -ENOSPC;
        }

        gce_words[0] = 0U;
        gce_words[1] = 0U;
        order = enc->gce_flush_order++;
        rc = enc->ops->gce_flush_and_wait(enc->ops->ctx, enc->gce_handle, order, gce_buf, 0U);
        if (rc != 0) {
            res->timed_out = true;
            return rc;
        }
        hw_bytes = gce_words[0];
        irq_status = gce_words[1];
    } else {
        rc = enc->ops->wait_isr(enc->ops->ctx, enc->ap_inst_addr, enc->ctx_id, 0U,
                                &irq_status, &isr_timeout);
        if (rc != 0 || isr_timeout != 0U) {
            res->timed_out = true;
            hw_emit_write(&stream, VENC_REG_IRQ_ACK, irq_status ? irq_status : VENC_IRQ_STATUS_FRM);
            if (enc->codec == VENC_HW_CODEC_HEVC) {
                hw_emit_write(&stream, VENC_REG_HEVC_SLICE_CFG, 0U);
            }
            hw_emit_write(&stream, VENC_REG_START, 0U);
            if (enc->ops->power_off) {
                (void)enc->ops->power_off(enc->ops->ctx, enc->ap_inst_addr, enc->ctx_id, 0U);
            }
            return rc != 0 ? rc : -ETIMEDOUT;
        }

        hw_bytes = enc->ops->reg_read(enc->ops->ctx, VENC_REG_BS_BYTE_CNT);
        hw_emit_write(&stream, VENC_REG_IRQ_ACK, irq_status ? irq_status : VENC_IRQ_STATUS_FRM);
        if (enc->codec == VENC_HW_CODEC_HEVC) {
            hw_emit_write(&stream, VENC_REG_HEVC_SLICE_CFG, 0U);
        }
        hw_emit_write(&stream, VENC_REG_START, 0U);

        if (enc->ops->power_off) {
            (void)enc->ops->power_off(enc->ops->ctx, enc->ap_inst_addr, enc->ctx_id, 0U);
        }
    }

    if ((irq_status & (VENC_IRQ_STATUS_FRM | VENC_IRQ_STATUS_DRAM)) == 0U) {
        return -EIO;
    }

    if ((irq_status & VENC_IRQ_STATUS_DRAM) != 0U || hw_bytes >= hw_bs_cap) {
        res->is_bs_full = true;
        if (hw_bytes > hw_bs_cap) {
            hw_bytes = hw_bs_cap;
        }
    }

    if (is_idr && enc->prepend_header && hdr_len > 0U) {
        uint32_t total_bytes = (uint32_t)hdr_len + hw_bytes;
        void *bs_va;

        if (hw_bytes > 0U) {
            rc = ensure_prepend_scratch(enc, hw_bytes);
            if (rc != 0) {
                return rc;
            }
        }
        bs_va = enc->ops->map_io_iova(enc->ops->ctx, io->bs_dma, total_bytes, false);
        if (!bs_va) {
            return -EIO;
        }
        if (hw_bytes > 0U) {
            memcpy(enc->prepend_scratch, bs_va, hw_bytes);
            memcpy(bs_va, hdr, hdr_len);
            memcpy((uint8_t *)bs_va + hdr_len, enc->prepend_scratch, hw_bytes);
        } else {
            memcpy(bs_va, hdr, hdr_len);
        }
        venc_wc_barrier();
        if (enc->ops->unmap_io_iova) {
            enc->ops->unmap_io_iova(enc->ops->ctx, bs_va, total_bytes);
        }
        res->bs_bytes = total_bytes;
    } else {
        res->bs_bytes = hw_bytes;
    }

    venc_rc_post_encode(&enc->rc, res->bs_bytes, qp, is_idr);

    if (is_idr) {
        enc->idr_frame_num = 0U;
        enc->idr_id ^= 1U;
        enc->frame_num = 1U;
        enc->poc = 1U;
    } else {
        enc->frame_num = (enc->frame_num + 1U) & 0xFFFFU;
        if (enc->codec == VENC_HW_CODEC_H264) {
            enc->poc = (enc->poc + 1U) & 0xFFFFU;
        } else {
            enc->poc = (enc->poc + 1U) & 0xFFU;
        }
    }
    enc->ref_parity ^= 1U;
    enc->encoded_frames++;

    return 0;
}

void venc_mt6789_deinit(struct venc_mt6789_enc *enc) {
    if (!enc) {
        return;
    }
    free_work_buffers(enc);
    free(enc->prepend_scratch);
    enc->prepend_scratch = NULL;
    enc->prepend_scratch_cap = 0U;
    enc->hdr_valid = false;
    enc->cached_hdr_len = 0U;
    enc->configured = false;
}
