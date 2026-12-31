/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (C) 2026 iKKO MindOne Open VCU Project */

#include "venc_bitstream.h"

#include <errno.h>
#include <string.h>

struct bs_writer {
    uint8_t *buf;
    size_t cap;
    size_t byte_pos;
    uint8_t cur_byte;
    uint8_t bit_count;
    bool overflow;
};

static void bs_init(struct bs_writer *w, uint8_t *buf, size_t cap) {
    w->buf = buf;
    w->cap = cap;
    w->byte_pos = 0;
    w->cur_byte = 0;
    w->bit_count = 0;
    w->overflow = false;
}

static void bs_put_bit(struct bs_writer *w, uint32_t bit) {
    if (w->overflow) {
        return;
    }
    w->cur_byte = (uint8_t)((w->cur_byte << 1) | (bit & 1U));
    w->bit_count++;
    if (w->bit_count == 8U) {
        if (w->byte_pos >= w->cap) {
            w->overflow = true;
            return;
        }
        w->buf[w->byte_pos++] = w->cur_byte;
        w->cur_byte = 0;
        w->bit_count = 0;
    }
}

static void bs_put_bits(struct bs_writer *w, uint32_t val, uint32_t num_bits) {
    if (num_bits == 0U || num_bits > 32U) {
        return;
    }
    for (uint32_t i = num_bits; i > 0U; i--) {
        bs_put_bit(w, (val >> (i - 1U)) & 1U);
    }
}

static void bs_put_ue(struct bs_writer *w, uint32_t val) {
    uint64_t code_num = (uint64_t)val + 1ULL;
    uint32_t bits = 0U;
    uint64_t tmp = code_num;
    while (tmp > 1ULL) {
        tmp >>= 1;
        bits++;
    }
    for (uint32_t i = 0U; i < bits; i++) {
        bs_put_bit(w, 0U);
    }
    for (uint32_t i = bits + 1U; i > 0U; i--) {
        bs_put_bit(w, (uint32_t)((code_num >> (i - 1U)) & 1ULL));
    }
}

static void bs_put_se(struct bs_writer *w, int32_t val) {
    uint32_t code_num;
    if (val <= 0) {
        code_num = (uint32_t)(-(int64_t)val * 2LL);
    } else {
        code_num = (uint32_t)((int64_t)val * 2LL - 1LL);
    }
    bs_put_ue(w, code_num);
}

static void bs_rbsp_trailing_bits(struct bs_writer *w) {
    bs_put_bit(w, 1U);
    while (w->bit_count != 0U && !w->overflow) {
        bs_put_bit(w, 0U);
    }
}

static int bs_emit_annexb_nal(const uint8_t *nal_hdr, size_t nal_hdr_len,
                              const uint8_t *rbsp, size_t rbsp_len,
                              uint8_t *out, size_t cap, size_t *out_len) {
    size_t pos = 0U;
    uint32_t zero_run = 0U;

    if (!out || !out_len || !nal_hdr || nal_hdr_len == 0U) {
        return -EINVAL;
    }
    if (cap < 4U + nal_hdr_len) {
        return -ENOSPC;
    }

    out[pos++] = 0x00U;
    out[pos++] = 0x00U;
    out[pos++] = 0x00U;
    out[pos++] = 0x01U;

    for (size_t i = 0U; i < nal_hdr_len; i++) {
        out[pos++] = nal_hdr[i];
    }

    for (size_t i = 0U; i < rbsp_len; i++) {
        uint8_t b = rbsp[i];
        if (zero_run == 2U && b <= 0x03U) {
            if (pos >= cap) {
                return -ENOSPC;
            }
            out[pos++] = 0x03U;
            zero_run = 0U;
        }
        if (pos >= cap) {
            return -ENOSPC;
        }
        out[pos++] = b;
        if (b == 0x00U) {
            zero_run++;
        } else {
            zero_run = 0U;
        }
    }

    *out_len = pos;
    return 0;
}

uint8_t venc_h264_compute_level_idc(uint32_t width, uint32_t height, uint32_t fps) {
    uint64_t mb_w = ((uint64_t)width + 15ULL) / 16ULL;
    uint64_t mb_h = ((uint64_t)height + 15ULL) / 16ULL;
    uint64_t fs = mb_w * mb_h;
    uint64_t rate = fs * (fps ? (uint64_t)fps : 30ULL);

    if (fs <= 99ULL && rate <= 1485ULL) return 10U;
    if (fs <= 396ULL && rate <= 3000ULL) return 11U;
    if (fs <= 396ULL && rate <= 6000ULL) return 12U;
    if (fs <= 396ULL && rate <= 11880ULL) return 13U;
    if (fs <= 792ULL && rate <= 19800ULL) return 21U;
    if (fs <= 1620ULL && rate <= 20250ULL) return 22U;
    if (fs <= 1620ULL && rate <= 40500ULL) return 30U;
    if (fs <= 3600ULL && rate <= 108000ULL) return 31U;
    if (fs <= 5120ULL && rate <= 216000ULL) return 32U;
    if (fs <= 8192ULL && rate <= 245760ULL) return 40U;
    if (fs <= 8704ULL && rate <= 522240ULL) return 42U;
    if (fs <= 22080ULL && rate <= 589824ULL) return 50U;
    if (fs <= 36864ULL && rate <= 983040ULL) return 51U;
    return 52U;
}

uint8_t venc_hevc_compute_level_idc(uint32_t width, uint32_t height, uint32_t fps) {
    uint64_t w_al = ((uint64_t)width + 15ULL) & ~15ULL;
    uint64_t h_al = ((uint64_t)height + 15ULL) & ~15ULL;
    uint64_t luma_samples = w_al * h_al;
    uint64_t luma_rate = luma_samples * (fps ? (uint64_t)fps : 30ULL);

    if (luma_samples <= 36864ULL && luma_rate <= 552960ULL) return 30U;
    if (luma_samples <= 122880ULL && luma_rate <= 3686400ULL) return 60U;
    if (luma_samples <= 245760ULL && luma_rate <= 7372800ULL) return 63U;
    if (luma_samples <= 552960ULL && luma_rate <= 16588800ULL) return 90U;
    if (luma_samples <= 983040ULL && luma_rate <= 33177600ULL) return 93U;
    if (luma_samples <= 2228224ULL && luma_rate <= 66846720ULL) return 120U;
    if (luma_samples <= 2228224ULL && luma_rate <= 133693440ULL) return 123U;
    if (luma_samples <= 8912896ULL && luma_rate <= 267386880ULL) return 150U;
    if (luma_samples <= 8912896ULL && luma_rate <= 534773760ULL) return 153U;
    return 156U;
}

int venc_bs_write_h264_sps(const struct venc_h264_hdr_params *p,
                           uint8_t *out, size_t cap, size_t *out_len) {
    uint8_t rbsp[256];
    struct bs_writer w;
    uint8_t nal_hdr = 0x67U;
    uint8_t profile_idc;
    uint8_t constraint_flags = 0U;
    uint8_t level_idc;
    uint32_t mb_w;
    uint32_t mb_h;
    uint32_t crop_right;
    uint32_t crop_bottom;
    uint32_t max_ref;

    if (!p || !out || !out_len || p->width < 16U || p->height < 16U ||
        (p->width & 1U) != 0U || (p->height & 1U) != 0U) {
        return -EINVAL;
    }

    profile_idc = p->profile_idc ? p->profile_idc : (uint8_t)VENC_H264_PROFILE_HIGH;
    if (profile_idc == VENC_H264_PROFILE_BASELINE) {
        constraint_flags = p->constrained_baseline ? 0xC0U : 0x80U;
    } else if (profile_idc == VENC_H264_PROFILE_MAIN) {
        constraint_flags = 0x40U;
    } else if (profile_idc == VENC_H264_PROFILE_HIGH && p->constrained_high) {
        constraint_flags = 0x0CU;
    }

    level_idc = p->level_idc ? p->level_idc : venc_h264_compute_level_idc(p->width, p->height, 30U);
    mb_w = (p->width + 15U) / 16U;
    mb_h = (p->height + 15U) / 16U;
    crop_right = (mb_w * 16U - p->width) / 2U;
    crop_bottom = (mb_h * 16U - p->height) / 2U;
    max_ref = p->max_num_ref_frames ? p->max_num_ref_frames : 1U;

    bs_init(&w, rbsp, sizeof(rbsp));

    bs_put_bits(&w, profile_idc, 8U);
    bs_put_bits(&w, constraint_flags, 8U);
    bs_put_bits(&w, level_idc, 8U);
    bs_put_ue(&w, 0U);

    if (profile_idc == VENC_H264_PROFILE_HIGH) {
        bs_put_ue(&w, 1U);
        bs_put_ue(&w, 0U);
        bs_put_ue(&w, 0U);
        bs_put_bit(&w, 0U);
        bs_put_bit(&w, 0U);
    }

    bs_put_ue(&w, p->log2_max_frame_num_minus4);
    bs_put_ue(&w, 0U);
    bs_put_ue(&w, p->log2_max_pic_order_cnt_lsb_minus4);
    bs_put_ue(&w, max_ref);
    bs_put_bit(&w, 0U);
    bs_put_ue(&w, mb_w - 1U);
    bs_put_ue(&w, mb_h - 1U);
    bs_put_bit(&w, 1U);
    bs_put_bit(&w, 1U);

    if (crop_right != 0U || crop_bottom != 0U) {
        bs_put_bit(&w, 1U);
        bs_put_ue(&w, 0U);
        bs_put_ue(&w, crop_right);
        bs_put_ue(&w, 0U);
        bs_put_ue(&w, crop_bottom);
    } else {
        bs_put_bit(&w, 0U);
    }

    if (p->vui.present) {
        bs_put_bit(&w, 1U);
        bs_put_bit(&w, 0U);
        bs_put_bit(&w, 0U);
        if (p->vui.color_present) {
            bs_put_bit(&w, 1U);
            bs_put_bits(&w, 5U, 3U);
            bs_put_bit(&w, p->vui.full_range ? 1U : 0U);
            bs_put_bit(&w, 1U);
            bs_put_bits(&w, p->vui.color_primaries ? p->vui.color_primaries : 2U, 8U);
            bs_put_bits(&w, p->vui.transfer_characteristics ? p->vui.transfer_characteristics : 2U, 8U);
            bs_put_bits(&w, p->vui.matrix_coeffs ? p->vui.matrix_coeffs : 2U, 8U);
        } else {
            bs_put_bit(&w, 0U);
        }
        bs_put_bit(&w, 0U);
        if (p->vui.timing_present && p->vui.fps_num > 0U && p->vui.fps_den > 0U) {
            bs_put_bit(&w, 1U);
            bs_put_bits(&w, p->vui.fps_den, 32U);
            bs_put_bits(&w, p->vui.fps_num * 2U, 32U);
            bs_put_bit(&w, 0U);
        } else {
            bs_put_bit(&w, 0U);
        }
        bs_put_bit(&w, 0U);
        bs_put_bit(&w, 0U);
        bs_put_bit(&w, 0U);
        bs_put_bit(&w, 0U);
    } else {
        bs_put_bit(&w, 0U);
    }

    bs_rbsp_trailing_bits(&w);
    if (w.overflow) {
        return -ENOSPC;
    }

    return bs_emit_annexb_nal(&nal_hdr, 1U, rbsp, w.byte_pos, out, cap, out_len);
}

int venc_bs_write_h264_pps(const struct venc_h264_hdr_params *p,
                           uint8_t *out, size_t cap, size_t *out_len) {
    uint8_t rbsp[64];
    struct bs_writer w;
    uint8_t nal_hdr = 0x68U;
    uint8_t profile_idc;
    bool cabac;
    bool t8x8;

    if (!p || !out || !out_len) {
        return -EINVAL;
    }

    profile_idc = p->profile_idc ? p->profile_idc : (uint8_t)VENC_H264_PROFILE_HIGH;
    cabac = (profile_idc != VENC_H264_PROFILE_BASELINE) && p->cabac;
    t8x8 = (profile_idc == VENC_H264_PROFILE_HIGH) && p->transform_8x8;

    bs_init(&w, rbsp, sizeof(rbsp));

    bs_put_ue(&w, 0U);
    bs_put_ue(&w, 0U);
    bs_put_bit(&w, cabac ? 1U : 0U);
    bs_put_bit(&w, 0U);
    bs_put_ue(&w, 0U);
    bs_put_ue(&w, 0U);
    bs_put_ue(&w, 0U);
    bs_put_bit(&w, 0U);
    bs_put_bits(&w, 0U, 2U);
    bs_put_se(&w, p->init_qp_minus26);
    bs_put_se(&w, 0);
    bs_put_se(&w, p->chroma_qp_index_offset);
    bs_put_bit(&w, p->deblocking_filter_control_present ? 1U : 0U);
    bs_put_bit(&w, 0U);
    bs_put_bit(&w, 0U);

    if (t8x8) {
        bs_put_bit(&w, 1U);
        bs_put_bit(&w, 0U);
        bs_put_se(&w, p->chroma_qp_index_offset);
    }

    bs_rbsp_trailing_bits(&w);
    if (w.overflow) {
        return -ENOSPC;
    }

    return bs_emit_annexb_nal(&nal_hdr, 1U, rbsp, w.byte_pos, out, cap, out_len);
}

int venc_bs_write_h264_headers(const struct venc_h264_hdr_params *p,
                               uint8_t *out, size_t cap, size_t *out_len) {
    size_t sps_len = 0U;
    size_t pps_len = 0U;
    int rc;

    if (!p || !out || !out_len) {
        return -EINVAL;
    }

    rc = venc_bs_write_h264_sps(p, out, cap, &sps_len);
    if (rc != 0) {
        return rc;
    }

    rc = venc_bs_write_h264_pps(p, out + sps_len, cap - sps_len, &pps_len);
    if (rc != 0) {
        return rc;
    }

    *out_len = sps_len + pps_len;
    return 0;
}

static void hevc_write_profile_tier_level(struct bs_writer *w,
                                          uint8_t profile_idc,
                                          uint8_t tier_flag,
                                          uint8_t level_idc) {
    uint8_t pidc = profile_idc ? profile_idc : 1U;
    uint32_t compat = 1U << (31U - (pidc & 31U));

    bs_put_bits(w, 0U, 2U);
    bs_put_bit(w, tier_flag ? 1U : 0U);
    bs_put_bits(w, pidc, 5U);
    bs_put_bits(w, compat, 32U);
    bs_put_bit(w, 1U);
    bs_put_bit(w, 0U);
    bs_put_bit(w, 1U);
    bs_put_bit(w, 1U);
    bs_put_bits(w, 0U, 32U);
    bs_put_bits(w, 0U, 12U);
    bs_put_bits(w, level_idc, 8U);
}

int venc_bs_write_hevc_vps(const struct venc_hevc_hdr_params *p,
                           uint8_t *out, size_t cap, size_t *out_len) {
    uint8_t rbsp[128];
    struct bs_writer w;
    uint8_t nal_hdr[2] = { 0x40U, 0x01U };
    uint8_t level_idc;

    if (!p || !out || !out_len || p->width < 16U || p->height < 16U) {
        return -EINVAL;
    }

    level_idc = p->level_idc ? p->level_idc : venc_hevc_compute_level_idc(p->width, p->height, 30U);

    bs_init(&w, rbsp, sizeof(rbsp));

    bs_put_bits(&w, 0U, 4U);
    bs_put_bit(&w, 1U);
    bs_put_bit(&w, 1U);
    bs_put_bits(&w, 0U, 6U);
    bs_put_bits(&w, 0U, 3U);
    bs_put_bit(&w, 1U);
    bs_put_bits(&w, 0xFFFFU, 16U);

    hevc_write_profile_tier_level(&w, p->profile_idc, p->tier_flag, level_idc);

    bs_put_bit(&w, 0U);
    bs_put_ue(&w, p->max_dec_pic_buffering_minus1 ? p->max_dec_pic_buffering_minus1 : 1U);
    bs_put_ue(&w, p->max_num_reorder_pics);
    bs_put_ue(&w, 0U);

    bs_put_bits(&w, 0U, 6U);
    bs_put_ue(&w, 0U);
    bs_put_bit(&w, 0U);
    bs_put_bit(&w, 0U);

    bs_rbsp_trailing_bits(&w);
    if (w.overflow) {
        return -ENOSPC;
    }

    return bs_emit_annexb_nal(nal_hdr, sizeof(nal_hdr), rbsp, w.byte_pos, out, cap, out_len);
}

int venc_bs_write_hevc_sps(const struct venc_hevc_hdr_params *p,
                           uint8_t *out, size_t cap, size_t *out_len) {
    uint8_t rbsp[256];
    struct bs_writer w;
    uint8_t nal_hdr[2] = { 0x42U, 0x01U };
    uint8_t level_idc;
    uint32_t min_cb_size;
    uint32_t ctb_size;
    uint32_t pic_w;
    uint32_t pic_h;
    uint32_t crop_right;
    uint32_t crop_bottom;

    if (!p || !out || !out_len || p->width < 16U || p->height < 16U ||
        (p->width & 1U) != 0U || (p->height & 1U) != 0U) {
        return -EINVAL;
    }

    level_idc = p->level_idc ? p->level_idc : venc_hevc_compute_level_idc(p->width, p->height, 30U);
    min_cb_size = 1U << (p->log2_min_luma_coding_block_size_minus3 + 3U);
    if (min_cb_size < 8U || min_cb_size > 64U || p->log2_diff_max_min_luma_coding_block_size > 3U) {
        return -EINVAL;
    }
    ctb_size = min_cb_size << p->log2_diff_max_min_luma_coding_block_size;
    if (ctb_size < 16U || ctb_size > 64U) {
        return -EINVAL;
    }

    pic_w = (p->width + min_cb_size - 1U) & ~(min_cb_size - 1U);
    pic_h = (p->height + min_cb_size - 1U) & ~(min_cb_size - 1U);
    crop_right = (pic_w - p->width) / 2U;
    crop_bottom = (pic_h - p->height) / 2U;

    bs_init(&w, rbsp, sizeof(rbsp));

    bs_put_bits(&w, 0U, 4U);
    bs_put_bits(&w, 0U, 3U);
    bs_put_bit(&w, 1U);

    hevc_write_profile_tier_level(&w, p->profile_idc, p->tier_flag, level_idc);

    bs_put_ue(&w, 0U);
    bs_put_ue(&w, 1U);
    bs_put_ue(&w, pic_w);
    bs_put_ue(&w, pic_h);

    if (crop_right != 0U || crop_bottom != 0U) {
        bs_put_bit(&w, 1U);
        bs_put_ue(&w, 0U);
        bs_put_ue(&w, crop_right);
        bs_put_ue(&w, 0U);
        bs_put_ue(&w, crop_bottom);
    } else {
        bs_put_bit(&w, 0U);
    }

    bs_put_ue(&w, 0U);
    bs_put_ue(&w, 0U);
    bs_put_ue(&w, 4U);

    bs_put_bit(&w, 0U);
    bs_put_ue(&w, p->max_dec_pic_buffering_minus1 ? p->max_dec_pic_buffering_minus1 : 1U);
    bs_put_ue(&w, p->max_num_reorder_pics);
    bs_put_ue(&w, 0U);

    bs_put_ue(&w, p->log2_min_luma_coding_block_size_minus3);
    bs_put_ue(&w, p->log2_diff_max_min_luma_coding_block_size);
    bs_put_ue(&w, p->log2_min_transform_block_size_minus2);
    bs_put_ue(&w, p->log2_diff_max_min_transform_block_size);
    bs_put_ue(&w, p->max_transform_hierarchy_depth_inter);
    bs_put_ue(&w, p->max_transform_hierarchy_depth_intra);

    bs_put_bit(&w, 0U);
    bs_put_bit(&w, p->amp_enabled ? 1U : 0U);
    bs_put_bit(&w, p->sao_enabled ? 1U : 0U);
    bs_put_bit(&w, p->pcm_enabled ? 1U : 0U);
    if (p->pcm_enabled) {
        bs_put_bits(&w, 7U, 4U);
        bs_put_bits(&w, 7U, 4U);
        bs_put_ue(&w, 0U);
        bs_put_ue(&w, 2U);
        bs_put_bit(&w, 0U);
    }

    bs_put_ue(&w, 1U);
    bs_put_ue(&w, 1U);
    bs_put_ue(&w, 0U);
    bs_put_ue(&w, 0U);
    bs_put_bit(&w, 1U);

    bs_put_bit(&w, 0U);
    bs_put_bit(&w, p->temporal_mvp_enabled ? 1U : 0U);
    bs_put_bit(&w, p->strong_intra_smoothing_enabled ? 1U : 0U);

    if (p->vui.present) {
        bs_put_bit(&w, 1U);
        bs_put_bit(&w, 0U);
        bs_put_bit(&w, 0U);
        if (p->vui.color_present) {
            bs_put_bit(&w, 1U);
            bs_put_bits(&w, 5U, 3U);
            bs_put_bit(&w, p->vui.full_range ? 1U : 0U);
            bs_put_bit(&w, 1U);
            bs_put_bits(&w, p->vui.color_primaries ? p->vui.color_primaries : 2U, 8U);
            bs_put_bits(&w, p->vui.transfer_characteristics ? p->vui.transfer_characteristics : 2U, 8U);
            bs_put_bits(&w, p->vui.matrix_coeffs ? p->vui.matrix_coeffs : 2U, 8U);
        } else {
            bs_put_bit(&w, 0U);
        }
        bs_put_bit(&w, 0U);
        bs_put_bit(&w, 0U);
        bs_put_bit(&w, 0U);
        bs_put_bit(&w, 0U);
        bs_put_bit(&w, 0U);
        if (p->vui.timing_present && p->vui.fps_num > 0U && p->vui.fps_den > 0U) {
            bs_put_bit(&w, 1U);
            bs_put_bits(&w, p->vui.fps_den, 32U);
            bs_put_bits(&w, p->vui.fps_num, 32U);
            bs_put_bit(&w, 0U);
            bs_put_bit(&w, 0U);
        } else {
            bs_put_bit(&w, 0U);
        }
        bs_put_bit(&w, 0U);
    } else {
        bs_put_bit(&w, 0U);
    }

    bs_put_bit(&w, 0U);

    bs_rbsp_trailing_bits(&w);
    if (w.overflow) {
        return -ENOSPC;
    }

    return bs_emit_annexb_nal(nal_hdr, sizeof(nal_hdr), rbsp, w.byte_pos, out, cap, out_len);
}

int venc_bs_write_hevc_pps(const struct venc_hevc_hdr_params *p,
                           uint8_t *out, size_t cap, size_t *out_len) {
    uint8_t rbsp[64];
    struct bs_writer w;
    uint8_t nal_hdr[2] = { 0x44U, 0x01U };

    if (!p || !out || !out_len) {
        return -EINVAL;
    }

    bs_init(&w, rbsp, sizeof(rbsp));

    bs_put_ue(&w, 0U);
    bs_put_ue(&w, 0U);
    bs_put_bit(&w, 0U);
    bs_put_bit(&w, 0U);
    bs_put_bits(&w, 0U, 3U);
    bs_put_bit(&w, 1U);
    bs_put_bit(&w, 0U);
    bs_put_ue(&w, 0U);
    bs_put_ue(&w, 0U);
    bs_put_se(&w, p->init_qp_minus26);
    bs_put_bit(&w, 0U);
    bs_put_bit(&w, 0U);
    bs_put_bit(&w, p->cu_qp_delta_enabled ? 1U : 0U);
    if (p->cu_qp_delta_enabled) {
        bs_put_ue(&w, 0U);
    }
    bs_put_se(&w, p->cb_qp_offset);
    bs_put_se(&w, p->cr_qp_offset);
    bs_put_bit(&w, 0U);
    bs_put_bit(&w, 0U);
    bs_put_bit(&w, 0U);
    bs_put_bit(&w, 0U);
    bs_put_bit(&w, 0U);
    bs_put_bit(&w, 0U);
    bs_put_bit(&w, 1U);
    bs_put_bit(&w, 1U);
    bs_put_bit(&w, 1U);
    bs_put_bit(&w, 0U);
    bs_put_se(&w, 0);
    bs_put_se(&w, 0);
    bs_put_bit(&w, 0U);
    bs_put_bit(&w, 0U);
    bs_put_ue(&w, 3U);
    bs_put_bit(&w, 0U);
    bs_put_bit(&w, 0U);

    bs_rbsp_trailing_bits(&w);
    if (w.overflow) {
        return -ENOSPC;
    }

    return bs_emit_annexb_nal(nal_hdr, sizeof(nal_hdr), rbsp, w.byte_pos, out, cap, out_len);
}

int venc_bs_write_hevc_headers(const struct venc_hevc_hdr_params *p,
                               uint8_t *out, size_t cap, size_t *out_len) {
    size_t vps_len = 0U;
    size_t sps_len = 0U;
    size_t pps_len = 0U;
    int rc;

    if (!p || !out || !out_len) {
        return -EINVAL;
    }

    rc = venc_bs_write_hevc_vps(p, out, cap, &vps_len);
    if (rc != 0) {
        return rc;
    }

    rc = venc_bs_write_hevc_sps(p, out + vps_len, cap - vps_len, &sps_len);
    if (rc != 0) {
        return rc;
    }

    rc = venc_bs_write_hevc_pps(p, out + vps_len + sps_len,
                                cap - vps_len - sps_len, &pps_len);
    if (rc != 0) {
        return rc;
    }

    *out_len = vps_len + sps_len + pps_len;
    return 0;
}
