/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (C) 2026 iKKO MindOne Open VCU Project */

#define _GNU_SOURCE

#include <errno.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../vcu_ipc.h"
#include "../vcu_uapi.h"
#include "../vdec_hevc_hw.h"
#include "../vdec_hevc_parse.h"
#include "../vdec_hw_common.h"
#include "../vdec_service.h"

#define TEST_ASSERT(cond)                                                       \
    do {                                                                        \
        if (!(cond)) {                                                          \
            fprintf(stderr, "ASSERT FAILED at %s:%d: %s\n",                     \
                    __FILE__, __LINE__, #cond);                                 \
            exit(1);                                                            \
        }                                                                       \
    } while (0)

void vcu_log_msg(int level, int max_level, const char *fmt, ...) {
    va_list ap;

    if (level > max_level) {
        return;
    }
    va_start(ap, fmt);
    vfprintf(stderr, fmt, ap);
    fprintf(stderr, "\n");
    va_end(ap);
}

struct bw {
    uint8_t *buf;
    size_t cap;
    size_t bit_pos;
};

static void bw_init(struct bw *b, uint8_t *buf, size_t cap) {
    memset(buf, 0, cap);
    b->buf = buf;
    b->cap = cap;
    b->bit_pos = 0U;
}

static void bw_u1(struct bw *b, uint32_t v) {
    size_t byte_i = b->bit_pos >> 3;
    uint32_t shift = 7U - (uint32_t)(b->bit_pos & 7U);

    TEST_ASSERT(byte_i < b->cap);
    if (v & 1U) {
        b->buf[byte_i] |= (uint8_t)(1U << shift);
    }
    b->bit_pos++;
}

static void bw_u(struct bw *b, uint32_t n, uint32_t v) {
    for (uint32_t i = n; i > 0U; i--) {
        bw_u1(b, (v >> (i - 1U)) & 1U);
    }
}

static void bw_ue(struct bw *b, uint32_t v) {
    uint32_t code = v + 1U;
    uint32_t bits = 0U;
    uint32_t tmp = code;

    while (tmp > 0U) {
        bits++;
        tmp >>= 1;
    }
    for (uint32_t i = 0U; i + 1U < bits; i++) {
        bw_u1(b, 0U);
    }
    bw_u(b, bits, code);
}

static void bw_se(struct bw *b, int32_t v) {
    uint32_t code;

    if (v <= 0) {
        code = (uint32_t)(-2 * v);
    } else {
        code = (uint32_t)(2 * v - 1);
    }
    bw_ue(b, code);
}

static void bw_align_one(struct bw *b) {
    bw_u1(b, 1U);
    while ((b->bit_pos & 7U) != 0U) {
        bw_u1(b, 0U);
    }
}

static size_t bw_emit_annexb_nal(uint8_t *dst, size_t dst_cap,
                                 uint8_t nal_type, uint8_t tid_plus1,
                                 const uint8_t *rbsp, size_t rbsp_len) {
    size_t out = 0U;
    uint32_t zeros = 0U;

    TEST_ASSERT(dst_cap >= 6U);
    dst[out++] = 0x00U;
    dst[out++] = 0x00U;
    dst[out++] = 0x00U;
    dst[out++] = 0x01U;
    dst[out++] = (uint8_t)((nal_type & 0x3FU) << 1);
    dst[out++] = (uint8_t)(tid_plus1 & 0x07U);

    for (size_t i = 0U; i < rbsp_len; i++) {
        uint8_t byte = rbsp[i];
        if (zeros >= 2U && byte <= 0x03U) {
            TEST_ASSERT(out < dst_cap);
            dst[out++] = 0x03U;
            zeros = 0U;
        }
        TEST_ASSERT(out < dst_cap);
        dst[out++] = byte;
        if (byte == 0x00U) {
            zeros++;
        } else {
            zeros = 0U;
        }
    }
    return out;
}

static size_t build_synth_vps(uint8_t *dst, size_t cap, uint8_t profile_idc) {
    uint8_t rbsp[128];
    struct bw b;

    bw_init(&b, rbsp, sizeof(rbsp));
    bw_u(&b, 4U, 0U);
    bw_u(&b, 2U, 3U);
    bw_u(&b, 6U, 0U);
    bw_u(&b, 3U, 0U);
    bw_u1(&b, 1U);
    bw_u(&b, 16U, 0xFFFFU);

    bw_u(&b, 2U, 0U);
    bw_u1(&b, 0U);
    bw_u(&b, 5U, profile_idc);
    bw_u(&b, 32U, 1U << (31U - profile_idc));
    bw_u1(&b, 1U);
    bw_u1(&b, 0U);
    bw_u1(&b, 0U);
    bw_u1(&b, 1U);
    bw_u(&b, 32U, 0U);
    bw_u(&b, 12U, 0U);
    bw_u(&b, 8U, 120U);

    bw_u1(&b, 0U);
    bw_ue(&b, 3U);
    bw_ue(&b, 2U);
    bw_ue(&b, 0U);
    bw_u(&b, 6U, 0U);
    bw_ue(&b, 0U);
    bw_u1(&b, 0U);
    bw_u1(&b, 0U);
    bw_align_one(&b);

    return bw_emit_annexb_nal(dst, cap, VDEC_HEVC_NAL_VPS, 1U, rbsp, b.bit_pos >> 3);
}

struct synth_sps_cfg {
    uint8_t sps_id;
    uint8_t chroma_format_idc;
    uint32_t width;
    uint32_t height;
    uint32_t crop_r;
    uint32_t crop_b;
    uint8_t bitdepth_m8;
    uint8_t log2_max_poc_m4;
    uint32_t max_dpb_m1;
    uint32_t max_reorder;
    uint8_t log2_min_cb_m3;
    uint8_t log2_diff_cb;
    bool scaling_list_en;
    bool custom_scaling_list;
    bool sao_en;
    bool st_rps_in_sps;
    bool lt_ref_en;
    bool temporal_mvp_en;
    bool vui_present;
};

static size_t build_synth_sps(uint8_t *dst, size_t cap, const struct synth_sps_cfg *c) {
    uint8_t rbsp[1024];
    struct bw b;
    uint8_t profile_idc = (c->bitdepth_m8 == 2U) ? 2U : 1U;

    bw_init(&b, rbsp, sizeof(rbsp));
    bw_u(&b, 4U, 0U);
    bw_u(&b, 3U, 0U);
    bw_u1(&b, 1U);

    bw_u(&b, 2U, 0U);
    bw_u1(&b, 0U);
    bw_u(&b, 5U, profile_idc);
    bw_u(&b, 32U, 1U << (31U - profile_idc));
    bw_u1(&b, 1U);
    bw_u1(&b, 0U);
    bw_u1(&b, 0U);
    bw_u1(&b, 1U);
    bw_u(&b, 32U, 0U);
    bw_u(&b, 12U, 0U);
    bw_u(&b, 8U, 120U);

    bw_ue(&b, c->sps_id);
    bw_ue(&b, c->chroma_format_idc);
    if (c->chroma_format_idc == 3U) {
        bw_u1(&b, 0U);
    }
    bw_ue(&b, c->width);
    bw_ue(&b, c->height);
    if (c->crop_r > 0U || c->crop_b > 0U) {
        bw_u1(&b, 1U);
        bw_ue(&b, 0U);
        bw_ue(&b, c->crop_r);
        bw_ue(&b, 0U);
        bw_ue(&b, c->crop_b);
    } else {
        bw_u1(&b, 0U);
    }

    bw_ue(&b, c->bitdepth_m8);
    bw_ue(&b, c->bitdepth_m8);
    bw_ue(&b, c->log2_max_poc_m4);

    bw_u1(&b, 0U);
    bw_ue(&b, c->max_dpb_m1);
    bw_ue(&b, c->max_reorder);
    bw_ue(&b, 0U);

    bw_ue(&b, c->log2_min_cb_m3);
    bw_ue(&b, c->log2_diff_cb);
    bw_ue(&b, 0U);
    bw_ue(&b, 3U);
    bw_ue(&b, 2U);
    bw_ue(&b, 2U);

    bw_u1(&b, c->scaling_list_en ? 1U : 0U);
    if (c->scaling_list_en) {
        bw_u1(&b, c->custom_scaling_list ? 1U : 0U);
        if (c->custom_scaling_list) {
            for (uint32_t size_id = 0U; size_id < 4U; size_id++) {
                uint32_t step = (size_id == 3U) ? 3U : 1U;
                for (uint32_t mid = 0U; mid < 6U; mid += step) {
                    if (size_id == 0U && mid == 0U) {
                        bw_u1(&b, 1U);
                        for (uint32_t k = 0U; k < 16U; k++) {
                            bw_se(&b, (k == 0U) ? 2 : 1);
                        }
                    } else if (size_id == 0U && mid == 1U) {
                        bw_u1(&b, 0U);
                        bw_ue(&b, 1U);
                    } else if (size_id == 2U && mid == 0U) {
                        bw_u1(&b, 1U);
                        bw_se(&b, 24);
                        for (uint32_t k = 0U; k < 64U; k++) {
                            bw_se(&b, (k == 0U) ? 0 : 1);
                        }
                    } else if (size_id == 3U && mid == 0U) {
                        bw_u1(&b, 1U);
                        bw_se(&b, 36);
                        for (uint32_t k = 0U; k < 64U; k++) {
                            bw_se(&b, 0);
                        }
                    } else {
                        bw_u1(&b, 0U);
                        bw_ue(&b, 0U);
                    }
                }
            }
        }
    }

    bw_u1(&b, 1U);
    bw_u1(&b, c->sao_en ? 1U : 0U);
    bw_u1(&b, 0U);

    if (c->st_rps_in_sps) {
        bw_ue(&b, 1U);
        bw_ue(&b, 1U);
        bw_ue(&b, 0U);
        bw_ue(&b, 3U);
        bw_u1(&b, 1U);
    } else {
        bw_ue(&b, 0U);
    }

    bw_u1(&b, c->lt_ref_en ? 1U : 0U);
    if (c->lt_ref_en) {
        bw_ue(&b, 1U);
        bw_u(&b, (uint32_t)c->log2_max_poc_m4 + 4U, 0U);
        bw_u1(&b, 1U);
    }

    bw_u1(&b, c->temporal_mvp_en ? 1U : 0U);
    bw_u1(&b, 1U);
    bw_u1(&b, c->vui_present ? 1U : 0U);
    if (c->vui_present) {
        bw_u1(&b, 0U);
        bw_u1(&b, 0U);
        bw_u1(&b, 1U);
        bw_u(&b, 3U, 5U);
        bw_u1(&b, 0U);
        bw_u1(&b, 1U);
        bw_u(&b, 8U, 9U);
        bw_u(&b, 8U, 16U);
        bw_u(&b, 8U, 9U);
        bw_u1(&b, 0U);
        bw_u1(&b, 0U);
        bw_u1(&b, 1U);
        bw_u1(&b, 1U);
        bw_u1(&b, 0U);
        bw_u1(&b, 1U);
        bw_u(&b, 32U, 1001U);
        bw_u(&b, 32U, 60000U);
        bw_u1(&b, 0U);
        bw_u1(&b, 0U);
        bw_u1(&b, 0U);
    }
    bw_u1(&b, 0U);
    bw_align_one(&b);

    return bw_emit_annexb_nal(dst, cap, VDEC_HEVC_NAL_SPS, 1U, rbsp, b.bit_pos >> 3);
}

struct synth_pps_cfg {
    uint8_t pps_id;
    uint8_t sps_id;
    bool tiles_en;
    uint8_t tile_cols_m1;
    uint8_t tile_rows_m1;
    bool uniform_tiles;
    uint16_t col_w_m1[4];
    uint16_t row_h_m1[4];
    bool wpp_en;
    bool lists_mod_en;
    bool weight_p;
    bool weight_b;
    bool cabac_init_present;
    int8_t init_qp_m26;
};

static size_t build_synth_pps(uint8_t *dst, size_t cap, const struct synth_pps_cfg *c) {
    uint8_t rbsp[256];
    struct bw b;

    bw_init(&b, rbsp, sizeof(rbsp));
    bw_ue(&b, c->pps_id);
    bw_ue(&b, c->sps_id);
    bw_u1(&b, 0U);
    bw_u1(&b, 0U);
    bw_u(&b, 3U, 0U);
    bw_u1(&b, 1U);
    bw_u1(&b, c->cabac_init_present ? 1U : 0U);
    bw_ue(&b, 1U);
    bw_ue(&b, 1U);
    bw_se(&b, c->init_qp_m26);
    bw_u1(&b, 0U);
    bw_u1(&b, 1U);
    bw_u1(&b, 1U);
    bw_ue(&b, 2U);
    bw_se(&b, -2);
    bw_se(&b, 2);
    bw_u1(&b, 0U);
    bw_u1(&b, c->weight_p ? 1U : 0U);
    bw_u1(&b, c->weight_b ? 1U : 0U);
    bw_u1(&b, 0U);
    bw_u1(&b, c->tiles_en ? 1U : 0U);
    bw_u1(&b, c->wpp_en ? 1U : 0U);
    if (c->tiles_en) {
        bw_ue(&b, c->tile_cols_m1);
        bw_ue(&b, c->tile_rows_m1);
        bw_u1(&b, c->uniform_tiles ? 1U : 0U);
        if (!c->uniform_tiles) {
            for (uint32_t i = 0U; i < c->tile_cols_m1; i++) {
                bw_ue(&b, c->col_w_m1[i]);
            }
            for (uint32_t i = 0U; i < c->tile_rows_m1; i++) {
                bw_ue(&b, c->row_h_m1[i]);
            }
        }
        bw_u1(&b, 1U);
    }
    bw_u1(&b, 1U);
    bw_u1(&b, 1U);
    bw_u1(&b, 0U);
    bw_u1(&b, 0U);
    bw_se(&b, -1);
    bw_se(&b, 1);
    bw_u1(&b, 0U);
    bw_u1(&b, c->lists_mod_en ? 1U : 0U);
    bw_ue(&b, 0U);
    bw_u1(&b, 0U);
    bw_u1(&b, 0U);
    bw_align_one(&b);

    return bw_emit_annexb_nal(dst, cap, VDEC_HEVC_NAL_PPS, 1U, rbsp, b.bit_pos >> 3);
}

struct synth_slice_cfg {
    uint8_t nal_type;
    uint8_t pps_id;
    uint8_t slice_type;
    uint32_t poc_lsb;
    bool use_sps_st_rps;
    bool inter_rps_pred;
    uint8_t inter_rps_sign;
    uint32_t inter_abs_delta_m1;
    uint8_t inter_used[2];
    uint8_t inter_use_delta[2];
    uint32_t num_neg;
    uint32_t neg_delta_m1[4];
    uint8_t neg_used[4];
    uint32_t num_pos;
    uint32_t pos_delta_m1[4];
    uint8_t pos_used[4];
    bool use_lt_sps0;
    bool mod_l0;
    uint8_t mod_l0_entries[4];
    uint32_t num_entry_points;
};

static size_t build_synth_slice(uint8_t *dst, size_t cap,
                                const struct synth_sps_cfg *sc,
                                const struct synth_pps_cfg *pc,
                                const struct synth_slice_cfg *c) {
    uint8_t rbsp[256];
    struct bw b;
    bool is_irap = vdec_hevc_nal_is_irap(c->nal_type);
    bool is_idr = vdec_hevc_nal_is_idr(c->nal_type);
    uint32_t num_pic_total_curr = 0U;

    bw_init(&b, rbsp, sizeof(rbsp));
    bw_u1(&b, 1U);
    if (is_irap) {
        bw_u1(&b, 0U);
    }
    bw_ue(&b, c->pps_id);
    bw_ue(&b, c->slice_type);

    if (!is_idr) {
        bw_u(&b, (uint32_t)sc->log2_max_poc_m4 + 4U, c->poc_lsb);
        bw_u1(&b, c->use_sps_st_rps ? 1U : 0U);
        if (!c->use_sps_st_rps) {
            if (sc->st_rps_in_sps) {
                bw_u1(&b, c->inter_rps_pred ? 1U : 0U);
            }
            if (c->inter_rps_pred) {
                bw_ue(&b, 0U);
                bw_u1(&b, c->inter_rps_sign);
                bw_ue(&b, c->inter_abs_delta_m1);
                for (uint32_t j = 0U; j < 2U; j++) {
                    bw_u1(&b, c->inter_used[j]);
                    if (!c->inter_used[j]) {
                        bw_u1(&b, c->inter_use_delta[j]);
                    }
                    if (c->inter_used[j]) {
                        num_pic_total_curr++;
                    }
                }
            } else {
                bw_ue(&b, c->num_neg);
                bw_ue(&b, c->num_pos);
                for (uint32_t i = 0U; i < c->num_neg; i++) {
                    bw_ue(&b, c->neg_delta_m1[i]);
                    bw_u1(&b, c->neg_used[i]);
                    if (c->neg_used[i]) {
                        num_pic_total_curr++;
                    }
                }
                for (uint32_t i = 0U; i < c->num_pos; i++) {
                    bw_ue(&b, c->pos_delta_m1[i]);
                    bw_u1(&b, c->pos_used[i]);
                    if (c->pos_used[i]) {
                        num_pic_total_curr++;
                    }
                }
            }
        } else {
            num_pic_total_curr = 1U;
        }

        if (sc->lt_ref_en) {
            if (c->use_lt_sps0) {
                bw_ue(&b, 1U);
                bw_ue(&b, 0U);
                bw_u1(&b, 0U);
                num_pic_total_curr++;
            } else {
                bw_ue(&b, 0U);
                bw_ue(&b, 0U);
            }
        }
        if (sc->temporal_mvp_en) {
            bw_u1(&b, 1U);
        }
    }

    if (sc->sao_en) {
        bw_u1(&b, 1U);
        bw_u1(&b, 1U);
    }

    if (c->slice_type == VDEC_HEVC_SLICE_P || c->slice_type == VDEC_HEVC_SLICE_B) {
        uint32_t l0_m1 = (num_pic_total_curr > 1U) ? 1U : 0U;
        uint32_t l1_m1 = (c->slice_type == VDEC_HEVC_SLICE_B && num_pic_total_curr > 1U) ? 1U : 0U;

        bw_u1(&b, 1U);
        bw_ue(&b, l0_m1);
        if (c->slice_type == VDEC_HEVC_SLICE_B) {
            bw_ue(&b, l1_m1);
        }

        if (pc->lists_mod_en && num_pic_total_curr > 1U) {
            uint32_t nbits = 0U;
            uint32_t t = num_pic_total_curr - 1U;
            while (t > 0U) {
                nbits++;
                t >>= 1;
            }
            bw_u1(&b, c->mod_l0 ? 1U : 0U);
            if (c->mod_l0) {
                for (uint32_t i = 0U; i <= l0_m1; i++) {
                    bw_u(&b, nbits, c->mod_l0_entries[i]);
                }
            }
            if (c->slice_type == VDEC_HEVC_SLICE_B) {
                bw_u1(&b, 0U);
            }
        }

        if (c->slice_type == VDEC_HEVC_SLICE_B) {
            bw_u1(&b, 0U);
        }
        if (pc->cabac_init_present) {
            bw_u1(&b, 0U);
        }
        if (sc->temporal_mvp_en) {
            if (c->slice_type == VDEC_HEVC_SLICE_B) {
                bw_u1(&b, 1U);
            }
            if (l0_m1 > 0U) {
                bw_ue(&b, 0U);
            }
        }
        if ((pc->weight_p && c->slice_type == VDEC_HEVC_SLICE_P) ||
            (pc->weight_b && c->slice_type == VDEC_HEVC_SLICE_B)) {
            bw_ue(&b, 2U);
            bw_se(&b, 0);
            for (uint32_t i = 0U; i <= l0_m1; i++) {
                bw_u1(&b, 1U);
            }
            for (uint32_t i = 0U; i <= l0_m1; i++) {
                bw_u1(&b, 0U);
            }
            for (uint32_t i = 0U; i <= l0_m1; i++) {
                bw_se(&b, 1);
                bw_se(&b, -1);
            }
            if (c->slice_type == VDEC_HEVC_SLICE_B) {
                for (uint32_t i = 0U; i <= l1_m1; i++) {
                    bw_u1(&b, 0U);
                }
                for (uint32_t i = 0U; i <= l1_m1; i++) {
                    bw_u1(&b, 0U);
                }
            }
        }
        bw_ue(&b, 0U);
    }

    bw_se(&b, -3);
    bw_u1(&b, 1U);

    if (pc->tiles_en || pc->wpp_en) {
        bw_ue(&b, c->num_entry_points);
        if (c->num_entry_points > 0U) {
            bw_ue(&b, 7U);
            for (uint32_t i = 0U; i < c->num_entry_points; i++) {
                bw_u(&b, 8U, 4U + i);
            }
        }
    }

    bw_align_one(&b);
    bw_u(&b, 32U, 0xDEADBEEFU);

    return bw_emit_annexb_nal(dst, cap, c->nal_type, 1U, rbsp, b.bit_pos >> 3);
}

#define MOCK_MAX_WRITES 4096U
#define MOCK_MAX_MVAS 64U
#define MOCK_MAX_SCALE_WORDS 256U

struct mock_write {
    uint32_t offset;
    uint32_t value;
};

struct mock_mva {
    bool active;
    uint64_t iova;
    uint8_t *mem;
    uint32_t size;
};

struct mock_hevc_hw {
    struct mock_write writes[MOCK_MAX_WRITES];
    uint32_t write_cnt;
    bool saw_irq_clr_write;
    bool saw_cacheable_dma;

    uint32_t lock_core_cnt;
    uint32_t unlock_core_cnt;
    uint32_t wait_isr_cnt;
    uint32_t dec_start_cnt;
    uint32_t rplm_trig_cnt;
    uint32_t pwt_trig_cnt;
    int32_t inject_isr_status;
    bool inject_fetch_timeout;
    bool inject_vld_trig_timeout;

    struct mock_mva mvas[MOCK_MAX_MVAS];
    uint32_t active_mva_cnt;
    uint64_t next_iova;

    const uint8_t *ext_bs_ptr;
    uint64_t ext_bs_iova;
    uint32_t ext_bs_size;

    uint32_t vld_bsa;
    uint32_t vld_bea;
    uint32_t vld_rptr;
    uint32_t vld_wptr;
    uint32_t vld_fetch_rdy;
    uint32_t hevcvld_ctl;
    uint32_t hevcvld_sps0;
    uint32_t hevcvld_shdr0;
    uint32_t hevcvld_shdr2;
    uint32_t hevcvld_shdr4;
    uint32_t hevcvld_err_mask;
    uint32_t hevcvld_cfg_2ac;
    uint32_t hevcvld_pic_comp;
    uint32_t hevcvld_lcu_xy;
    uint32_t pp_scale_sram;
    uint32_t pp_ultra;
    uint32_t ufo_jump;
    uint32_t mc_af8;
    uint32_t mc_b5c;
    uint32_t misc_160;
    uint32_t vld_scale_addr;
    uint32_t scale_sram[MOCK_MAX_SCALE_WORDS];
    uint32_t scale_write_cnt;
    bool scale_sram_saw_0x1;
    bool scale_sram_saw_0x10001;
    bool scale_sram_ended_zero;

    const uint8_t *stage_ptr;
    uint32_t stage_size;
    size_t raw_byte_pos;
    uint32_t zeros_run;
    uint32_t epb_removed;
    uint8_t rbsp_buf[65536];
    size_t rbsp_len;
    size_t rbsp_bit_pos;
    size_t slice_rbsp_start_bit;
    bool in_slice_rbsp;
    bool has_expected_landing;
    size_t expected_landing_bits;
    size_t actual_landing_bits;
    bool verified_au_sentinel;

    struct share_obj last_tx;
    bool has_tx;
};

static uint8_t *mock_find_iova(struct mock_hevc_hw *m, uint64_t iova, uint32_t *avail) {
    if (m->ext_bs_ptr && iova >= m->ext_bs_iova &&
        iova < m->ext_bs_iova + m->ext_bs_size) {
        size_t off = (size_t)(iova - m->ext_bs_iova);
        if (avail) {
            *avail = m->ext_bs_size - (uint32_t)off;
        }
        return (uint8_t *)(uintptr_t)(m->ext_bs_ptr + off);
    }
    for (uint32_t i = 0U; i < MOCK_MAX_MVAS; i++) {
        if (m->mvas[i].active && iova >= m->mvas[i].iova &&
            iova < m->mvas[i].iova + m->mvas[i].size) {
            size_t off = (size_t)(iova - m->mvas[i].iova);
            if (avail) {
                *avail = m->mvas[i].size - (uint32_t)off;
            }
            return m->mvas[i].mem + off;
        }
    }
    return NULL;
}

static void mock_bs_load_from_rptr(struct mock_hevc_hw *m) {
    uint64_t base_iova = (uint64_t)m->vld_bsa << 6;
    uint32_t aligned_rptr = m->vld_rptr & ~0xFU;
    uint32_t avail = 0U;
    uint8_t *stage = mock_find_iova(m, base_iova, &avail);

    TEST_ASSERT(stage != NULL);
    m->stage_ptr = stage;
    m->stage_size = avail;
    m->raw_byte_pos = (aligned_rptr >= (uint32_t)base_iova) ?
                      (size_t)(aligned_rptr - (uint32_t)base_iova) : 0U;
    m->zeros_run = 0U;
    m->epb_removed = 0U;
    m->rbsp_len = 0U;
    m->rbsp_bit_pos = 0U;
    m->in_slice_rbsp = false;
    m->slice_rbsp_start_bit = 0U;

    {
        uint32_t end_off = ((uint32_t)m->vld_bea << 6) - (uint32_t)base_iova;
        if (end_off > avail) {
            end_off = avail;
        }
        m->verified_au_sentinel = false;
        for (uint32_t k = 0U; k + 5U <= end_off; k++) {
            if (stage[k] == 0x00U && stage[k + 1U] == 0x00U &&
                stage[k + 2U] == 0x00U && stage[k + 3U] == 0x01U &&
                stage[k + 4U] == 0xFFU) {
                m->verified_au_sentinel = true;
                break;
            }
        }
    }
}

static void mock_bs_ensure_bits(struct mock_hevc_hw *m, size_t need_bits) {
    while ((m->rbsp_len * 8U < m->rbsp_bit_pos + need_bits) &&
           m->raw_byte_pos < m->stage_size &&
           m->rbsp_len < sizeof(m->rbsp_buf)) {
        uint8_t b = m->stage_ptr[m->raw_byte_pos++];
        if (m->zeros_run >= 2U && b == 0x03U &&
            m->raw_byte_pos < m->stage_size &&
            m->stage_ptr[m->raw_byte_pos] <= 0x03U) {
            m->zeros_run = 0U;
            m->epb_removed++;
            continue;
        }
        m->rbsp_buf[m->rbsp_len++] = b;
        if (b == 0x00U) {
            m->zeros_run++;
        } else {
            m->zeros_run = 0U;
        }
    }
}

static uint32_t mock_bs_peek32(struct mock_hevc_hw *m) {
    uint32_t w = 0U;

    mock_bs_ensure_bits(m, 32U);
    for (uint32_t i = 0U; i < 32U; i++) {
        size_t pos = m->rbsp_bit_pos + i;
        uint32_t bit = 0U;
        if ((pos >> 3) < m->rbsp_len) {
            bit = (m->rbsp_buf[pos >> 3] >> (7U - (pos & 7U))) & 1U;
        }
        w = (w << 1) | bit;
    }
    return w;
}

static uint32_t mock_bs_read_bits(struct mock_hevc_hw *m, uint32_t n) {
    uint32_t w = mock_bs_peek32(m);
    uint32_t res = (n == 32U) ? w : (w >> (32U - n));

    m->rbsp_bit_pos += n;
    return res;
}

static uint32_t mock_bs_read_ue(struct mock_hevc_hw *m) {
    uint32_t zeros = 0U;

    while (zeros < 31U && mock_bs_read_bits(m, 1U) == 0U) {
        zeros++;
    }
    if (zeros == 0U) {
        return 0U;
    }
    return ((1U << zeros) - 1U) + mock_bs_read_bits(m, zeros);
}

static int32_t mock_bs_read_se(struct mock_hevc_hw *m) {
    uint32_t code = mock_bs_read_ue(m);
    uint32_t mag;

    if (code == 0U) {
        return 0;
    }
    mag = (code + 1U) >> 1;
    return (code & 1U) ? (int32_t)mag : -(int32_t)mag;
}

static void mock_bs_find_start_code(struct mock_hevc_hw *m) {
    if ((m->rbsp_bit_pos & 7U) != 0U) {
        m->rbsp_bit_pos = (m->rbsp_bit_pos + 7U) & ~7U;
    }
    for (uint32_t guard = 0U; guard < 65536U; guard++) {
        uint32_t w = mock_bs_peek32(m);
        if (w == 0x00000001U || (w & 0xFFFFFF00U) == 0x00000100U) {
            return;
        }
        m->rbsp_bit_pos += 8U;
    }
}

static void mock_bs_hw_rplm(struct mock_hevc_hw *m) {
    uint32_t stype = (m->hevcvld_shdr0 >> 28) & 3U;
    uint32_t l0_m1 = m->hevcvld_shdr2 & 0xFU;
    uint32_t l1_m1 = (m->hevcvld_shdr2 >> 4) & 0xFU;
    uint32_t nbits = (m->hevcvld_shdr4 >> 4) & 7U;

    TEST_ASSERT(((m->hevcvld_sps0 >> 3) & 1U) == 1U);
    TEST_ASSERT(nbits >= 1U);

    if (mock_bs_read_bits(m, 1U) != 0U) {
        for (uint32_t i = 0U; i <= l0_m1; i++) {
            (void)mock_bs_read_bits(m, nbits);
        }
    }
    if (stype == VDEC_HEVC_SLICE_B) {
        if (mock_bs_read_bits(m, 1U) != 0U) {
            for (uint32_t i = 0U; i <= l1_m1; i++) {
                (void)mock_bs_read_bits(m, nbits);
            }
        }
    }
}

static void mock_bs_hw_pwt(struct mock_hevc_hw *m) {
    uint32_t cf = m->hevcvld_sps0 & 3U;
    uint32_t stype = (m->hevcvld_shdr0 >> 28) & 3U;
    uint32_t l0_cnt = (m->hevcvld_shdr2 & 0xFU) + 1U;
    uint32_t l1_cnt = ((m->hevcvld_shdr2 >> 4) & 0xFU) + 1U;
    uint8_t luma_w[16];
    uint8_t chroma_w[16];

    (void)mock_bs_read_ue(m);
    if (cf != 0U) {
        (void)mock_bs_read_se(m);
    }
    for (uint32_t i = 0U; i < l0_cnt; i++) {
        luma_w[i] = (uint8_t)mock_bs_read_bits(m, 1U);
    }
    if (cf != 0U) {
        for (uint32_t i = 0U; i < l0_cnt; i++) {
            chroma_w[i] = (uint8_t)mock_bs_read_bits(m, 1U);
        }
    }
    for (uint32_t i = 0U; i < l0_cnt; i++) {
        if (luma_w[i]) {
            (void)mock_bs_read_se(m);
            (void)mock_bs_read_se(m);
        }
        if (cf != 0U && chroma_w[i]) {
            (void)mock_bs_read_se(m);
            (void)mock_bs_read_se(m);
            (void)mock_bs_read_se(m);
            (void)mock_bs_read_se(m);
        }
    }
    if (stype == VDEC_HEVC_SLICE_B) {
        for (uint32_t i = 0U; i < l1_cnt; i++) {
            luma_w[i] = (uint8_t)mock_bs_read_bits(m, 1U);
        }
        if (cf != 0U) {
            for (uint32_t i = 0U; i < l1_cnt; i++) {
                chroma_w[i] = (uint8_t)mock_bs_read_bits(m, 1U);
            }
        }
        for (uint32_t i = 0U; i < l1_cnt; i++) {
            if (luma_w[i]) {
                (void)mock_bs_read_se(m);
                (void)mock_bs_read_se(m);
            }
            if (cf != 0U && chroma_w[i]) {
                (void)mock_bs_read_se(m);
                (void)mock_bs_read_se(m);
                (void)mock_bs_read_se(m);
                (void)mock_bs_read_se(m);
            }
        }
    }
}

static void mock_hw_reg_write(void *ctx, uint32_t offset, uint32_t value) {
    struct mock_hevc_hw *m = (struct mock_hevc_hw *)ctx;

    if (offset == VDEC_REG_MISC_IRQ_CLR) {
        m->saw_irq_clr_write = true;
    }
    if (m->write_cnt < MOCK_MAX_WRITES) {
        m->writes[m->write_cnt].offset = offset;
        m->writes[m->write_cnt].value = value;
        m->write_cnt++;
    }

    switch (offset) {
    case VDEC_REG_VLD_BSA:
        m->vld_bsa = value;
        break;
    case VDEC_REG_VLD_BEA:
        m->vld_bea = value;
        break;
    case VDEC_REG_VLD_RPTR:
        m->vld_rptr = value;
        break;
    case VDEC_REG_VLD_WPTR:
        m->vld_wptr = value;
        break;
    case VDEC_REG_VLD_SHIFT_CTL:
        if (value == 0x00100000U) {
            m->vld_fetch_rdy = m->inject_fetch_timeout ? 0U : 1U;
        } else if (value == 0x00800000U) {
            mock_bs_load_from_rptr(m);
        }
        break;
    case (VDEC_HEVCVLD_OFF + 0x084U):
        m->hevcvld_ctl = value;
        break;
    case (VDEC_HEVCVLD_OFF + 0x090U):
        if (value == 1U) {
            m->dec_start_cnt++;
            m->hevcvld_pic_comp = (1U << 31);
            if (m->in_slice_rbsp) {
                m->actual_landing_bits = m->rbsp_bit_pos - m->slice_rbsp_start_bit;
                if (m->has_expected_landing) {
                    TEST_ASSERT(m->actual_landing_bits == m->expected_landing_bits);
                }
            }
        }
        break;
    case (VDEC_HEVCVLD_OFF + 0x094U):
        if (!m->inject_vld_trig_timeout) {
            if (value == 0x100U) {
                mock_bs_find_start_code(m);
            } else if (value == 0x10U) {
                m->rplm_trig_cnt++;
                mock_bs_hw_rplm(m);
            } else if (value == 0x01U) {
                m->pwt_trig_cnt++;
                mock_bs_hw_pwt(m);
            }
        }
        break;
    case (VDEC_HEVCVLD_OFF + 0x0A0U):
        m->hevcvld_sps0 = value;
        break;
    case (VDEC_HEVCVLD_OFF + 0x0BCU):
        m->hevcvld_shdr0 = value;
        break;
    case (VDEC_HEVCVLD_OFF + 0x0C4U):
        m->hevcvld_shdr2 = value;
        break;
    case (VDEC_HEVCVLD_OFF + 0x0CCU):
        m->hevcvld_shdr4 = value;
        break;
    case (VDEC_HEVCVLD_OFF + 0x0E0U):
        m->hevcvld_err_mask = value;
        break;
    case (VDEC_HEVCVLD_OFF + 0x2ACU):
        m->hevcvld_cfg_2ac = value;
        break;
    case (VDEC_PP_OFF + 0x504U):
        m->pp_scale_sram = value;
        if (value == 0x1U) {
            m->scale_sram_saw_0x1 = true;
            m->scale_write_cnt = 0U;
        } else if (value == 0x10001U) {
            m->scale_sram_saw_0x10001 = true;
        } else if (value == 0U && m->scale_sram_saw_0x10001) {
            m->scale_sram_ended_zero = true;
        }
        break;
    case VDEC_REG_VLD_SCALE_ADDR:
        m->vld_scale_addr = value;
        break;
    case VDEC_REG_VLD_SCALE_DATA:
        if (m->vld_scale_addr < MOCK_MAX_SCALE_WORDS) {
            m->scale_sram[m->vld_scale_addr] = value;
            m->scale_write_cnt++;
        }
        break;
    case (VDEC_PP_OFF + 0xB80U):
        m->pp_ultra = value;
        break;
    case (VDEC_UFO_OFF + 0x00CU):
        m->ufo_jump = value;
        break;
    case (VDEC_MC_OFF + 0xAF8U):
        m->mc_af8 = value;
        break;
    case (VDEC_MC_OFF + 0xB5CU):
        m->mc_b5c = value;
        break;
    case VDEC_REG_MISC_ULTRA_CFG:
        m->misc_160 = value;
        break;
    default:
        break;
    }
}

static uint32_t mock_hw_reg_read(void *ctx, uint32_t offset) {
    struct mock_hevc_hw *m = (struct mock_hevc_hw *)ctx;

    if (offset == (VDEC_HEVCVLD_OFF + 0x000U)) {
        return mock_bs_peek32(m);
    }
    if (offset >= (VDEC_HEVCVLD_OFF + 0x004U) && offset <= (VDEC_HEVCVLD_OFF + 0x080U)) {
        uint32_t bits = (offset - VDEC_HEVCVLD_OFF) >> 2;
        uint32_t before = mock_bs_peek32(m);
        (void)mock_bs_read_bits(m, bits);
        if (bits == 32U && (before & 0xFFFF0000U) == 0x00010000U) {
            m->in_slice_rbsp = true;
            m->slice_rbsp_start_bit = m->rbsp_bit_pos;
        }
        return mock_bs_peek32(m);
    }
    switch (offset) {
    case (VDEC_HEVCVLD_OFF + 0x084U):
        return (m->hevcvld_ctl & 0x00FFF8FFU) |
               ((uint32_t)(m->rbsp_bit_pos & 7U) << 8) |
               ((m->epb_removed & 0xFFU) << 24);
    case (VDEC_HEVCVLD_OFF + 0x094U):
        return m->inject_vld_trig_timeout ? 0x111U : 0U;
    case (VDEC_HEVCVLD_OFF + 0x098U):
        return mock_bs_read_ue(m);
    case (VDEC_HEVCVLD_OFF + 0x09CU):
        return (uint32_t)mock_bs_read_se(m);
    case (VDEC_HEVCVLD_OFF + 0x0E0U):
        return m->hevcvld_err_mask;
    case (VDEC_HEVCVLD_OFF + 0x0E4U):
    case (VDEC_HEVCVLD_OFF + 0x0E8U):
        return 0U;
    case (VDEC_HEVCVLD_OFF + 0x12CU):
        return m->hevcvld_lcu_xy;
    case (VDEC_HEVCVLD_OFF + 0x278U):
        return m->hevcvld_pic_comp;
    case (VDEC_HEVCVLD_OFF + 0x2ACU):
        return m->hevcvld_cfg_2ac;
    case VDEC_REG_VLD_FETCH_RDY:
        return m->vld_fetch_rdy;
    case VDEC_REG_VLD_SRAM_STAT:
        return 0U;
    case (VDEC_PP_OFF + 0x504U):
        return m->pp_scale_sram;
    case (VDEC_PP_OFF + 0xB80U):
        return m->pp_ultra;
    case (VDEC_UFO_OFF + 0x00CU):
        return m->ufo_jump;
    case (VDEC_MC_OFF + 0xAF8U):
        return m->mc_af8;
    case (VDEC_MC_OFF + 0xB5CU):
        return m->mc_b5c;
    case VDEC_REG_MISC_ULTRA_CFG:
        return m->misc_160;
    default:
        return 0U;
    }
}

static int mock_hw_lock_core(void *ctx, uint64_t ap_inst_addr, uint32_t ctx_id) {
    struct mock_hevc_hw *m = (struct mock_hevc_hw *)ctx;
    (void)ap_inst_addr;
    (void)ctx_id;
    m->lock_core_cnt++;
    return 0;
}

static int mock_hw_unlock_core(void *ctx, uint64_t ap_inst_addr, uint32_t ctx_id) {
    struct mock_hevc_hw *m = (struct mock_hevc_hw *)ctx;
    (void)ap_inst_addr;
    (void)ctx_id;
    m->unlock_core_cnt++;
    return 0;
}

static int mock_hw_wait_isr(void *ctx, uint64_t ap_inst_addr, uint32_t ctx_id,
                            uint32_t hw_id, int32_t *out_status) {
    struct mock_hevc_hw *m = (struct mock_hevc_hw *)ctx;
    (void)ap_inst_addr;
    (void)ctx_id;
    TEST_ASSERT(hw_id == MTK_VDEC_CORE);
    m->wait_isr_cnt++;
    if (out_status) {
        *out_status = m->inject_isr_status;
    }
    return 0;
}

static int mock_hw_check_codec(void *ctx, uint64_t ap_inst_addr, uint32_t ctx_id,
                               int32_t codec_id, int32_t svp_mode) {
    (void)ctx;
    (void)ap_inst_addr;
    (void)ctx_id;
    return (svp_mode == 0 && codec_id == VDEC_CODEC_H265) ? 0 : -ENOENT;
}

static int mock_hw_alloc_mva(void *ctx, uint32_t size, bool map_cpu, bool cacheable,
                             struct vdec_mva_buf *out) {
    struct mock_hevc_hw *m = (struct mock_hevc_hw *)ctx;
    uint32_t aligned = (size + 4095U) & ~4095U;

    if (cacheable) {
        m->saw_cacheable_dma = true;
    }
    for (uint32_t i = 0U; i < MOCK_MAX_MVAS; i++) {
        if (!m->mvas[i].active) {
            uint8_t *mem = (uint8_t *)calloc(1U, aligned);
            TEST_ASSERT(mem != NULL);
            m->mvas[i].active = true;
            m->mvas[i].iova = m->next_iova;
            m->mvas[i].mem = mem;
            m->mvas[i].size = aligned;
            m->next_iova += (uint64_t)aligned + 4096ULL;
            m->active_mva_cnt++;
            memset(out, 0, sizeof(*out));
            out->iova = m->mvas[i].iova;
            out->va_id = (uint64_t)(i + 1U);
            out->cpu_va = map_cpu ? mem : NULL;
            out->size = aligned;
            out->cacheable = cacheable;
            return 0;
        }
    }
    return -ENOMEM;
}

static void mock_hw_free_mva(void *ctx, struct vdec_mva_buf *buf) {
    struct mock_hevc_hw *m = (struct mock_hevc_hw *)ctx;

    for (uint32_t i = 0U; i < MOCK_MAX_MVAS; i++) {
        if (m->mvas[i].active && m->mvas[i].iova == buf->iova) {
            free(m->mvas[i].mem);
            memset(&m->mvas[i], 0, sizeof(m->mvas[i]));
            TEST_ASSERT(m->active_mva_cnt > 0U);
            m->active_mva_cnt--;
            memset(buf, 0, sizeof(*buf));
            return;
        }
    }
    TEST_ASSERT(0);
}

static void *mock_hw_map_iova(void *ctx, uint64_t iova, uint32_t size, bool cacheable) {
    struct mock_hevc_hw *m = (struct mock_hevc_hw *)ctx;
    uint32_t avail = 0U;
    uint8_t *p = mock_find_iova(m, iova, &avail);

    if (cacheable) {
        m->saw_cacheable_dma = true;
    }
    if (!p || avail < size) {
        return NULL;
    }
    return p;
}

static void mock_hw_unmap_iova(void *ctx, void *va, uint32_t size) {
    (void)ctx;
    (void)va;
    (void)size;
}

static int mock_hw_cache_sync(void *ctx, uint64_t iova, uint32_t size) {
    (void)ctx;
    (void)iova;
    (void)size;
    return 0;
}

static int mock_send_msg(void *ctx, void *msg, uint32_t len) {
    struct mock_hevc_hw *m = (struct mock_hevc_hw *)ctx;

    TEST_ASSERT(len <= sizeof(m->last_tx.share_buf));
    memset(&m->last_tx, 0, sizeof(m->last_tx));
    m->last_tx.id = IPI_VDEC_COMMON;
    m->last_tx.len = len;
    memcpy(m->last_tx.share_buf, msg, len);
    m->has_tx = true;
    return 0;
}

static void mock_hw_reset_frame_log(struct mock_hevc_hw *m) {
    m->write_cnt = 0U;
    m->scale_write_cnt = 0U;
    m->scale_sram_saw_0x1 = false;
    m->scale_sram_saw_0x10001 = false;
    m->scale_sram_ended_zero = false;
    m->verified_au_sentinel = false;
    m->pp_ultra = 0U;
}

static bool mock_find_write(const struct mock_hevc_hw *m, uint32_t offset,
                            bool last, uint32_t *out_val) {
    bool found = false;
    uint32_t val = 0U;

    for (uint32_t i = 0U; i < m->write_cnt; i++) {
        if (m->writes[i].offset == offset) {
            val = m->writes[i].value;
            found = true;
            if (!last) {
                break;
            }
        }
    }
    if (found && out_val) {
        *out_val = val;
    }
    return found;
}

static struct vdec_hw_ops make_hevc_hw_ops(struct mock_hevc_hw *m) {
    struct vdec_hw_ops ops;

    memset(&ops, 0, sizeof(ops));
    ops.ctx = m;
    ops.reg_write = mock_hw_reg_write;
    ops.reg_read = mock_hw_reg_read;
    ops.lock_core = mock_hw_lock_core;
    ops.unlock_core = mock_hw_unlock_core;
    ops.wait_isr = mock_hw_wait_isr;
    ops.check_codec_id = mock_hw_check_codec;
    ops.alloc_mva = mock_hw_alloc_mva;
    ops.free_mva = mock_hw_free_mva;
    ops.map_iova = mock_hw_map_iova;
    ops.unmap_iova = mock_hw_unmap_iova;
    ops.cache_flush = mock_hw_cache_sync;
    ops.cache_invalidate = mock_hw_cache_sync;
    ops.log_level = 0;
    return ops;
}

static struct share_obj make_vdec_ipi(const void *msg, uint32_t len) {
    struct share_obj obj;

    memset(&obj, 0, sizeof(obj));
    obj.id = IPI_VDEC_COMMON;
    obj.len = len;
    memcpy(obj.share_buf, msg, len);
    return obj;
}

static uint8_t *read_file_all(const char *path, size_t *out_len) {
    FILE *fp = fopen(path, "rb");
    long sz;
    uint8_t *buf;

    TEST_ASSERT(fp != NULL);
    TEST_ASSERT(fseek(fp, 0, SEEK_END) == 0);
    sz = ftell(fp);
    TEST_ASSERT(sz > 0);
    TEST_ASSERT(fseek(fp, 0, SEEK_SET) == 0);
    buf = (uint8_t *)malloc((size_t)sz);
    TEST_ASSERT(buf != NULL);
    TEST_ASSERT(fread(buf, 1U, (size_t)sz, fp) == (size_t)sz);
    fclose(fp);
    *out_len = (size_t)sz;
    return buf;
}

struct au_span {
    uint32_t offset;
    uint32_t size;
};

static uint32_t split_hevc_aus(const uint8_t *data, size_t size,
                               struct au_span *aus, uint32_t max_aus) {
    struct vdec_hevc_nal *nals = (struct vdec_hevc_nal *)calloc(4096U, sizeof(*nals));
    uint32_t ncnt;
    uint32_t au_cnt = 0U;
    uint32_t cur_start = 0U;
    bool has_vcl = false;

    TEST_ASSERT(nals != NULL);
    ncnt = vdec_hevc_scan_nals(data, size, nals, 4096U);
    TEST_ASSERT(ncnt > 0U);

    for (uint32_t i = 0U; i < ncnt; i++) {
        uint8_t nt = nals[i].nal_unit_type;
        bool is_vcl = vdec_hevc_nal_is_vcl(nt);
        bool first_slice = is_vcl && nals[i].nal_size >= 3U &&
                           ((data[nals[i].nal_offset + 2U] & 0x80U) != 0U);
        bool starts_new = false;

        if (has_vcl) {
            if (nt == VDEC_HEVC_NAL_AUD || nt == VDEC_HEVC_NAL_VPS ||
                nt == VDEC_HEVC_NAL_SPS || nt == VDEC_HEVC_NAL_PPS ||
                nt == VDEC_HEVC_NAL_SEI_PREFIX || first_slice) {
                starts_new = true;
            }
        }
        if (starts_new) {
            TEST_ASSERT(au_cnt < max_aus);
            aus[au_cnt].offset = cur_start;
            aus[au_cnt].size = nals[i].sc_offset - cur_start;
            au_cnt++;
            cur_start = nals[i].sc_offset;
            has_vcl = false;
        }
        if (is_vcl) {
            has_vcl = true;
        }
    }
    if (has_vcl) {
        TEST_ASSERT(au_cnt < max_aus);
        aus[au_cnt].offset = cur_start;
        aus[au_cnt].size = (uint32_t)size - cur_start;
        au_cnt++;
    }
    free(nals);
    return au_cnt;
}

static size_t parse_au_first_slice_bits(const uint8_t *au, size_t au_len,
                                        struct vdec_hevc_sps sps_tbl[VDEC_HEVC_MAX_SPS],
                                        struct vdec_hevc_pps pps_tbl[VDEC_HEVC_MAX_PPS],
                                        struct vdec_hevc_slice_hdr *out_sh) {
    struct vdec_hevc_nal nals[VDEC_HEVC_MAX_NALS];
    uint32_t ncnt = vdec_hevc_scan_nals(au, au_len, nals, VDEC_HEVC_MAX_NALS);
    bool got_slice = false;

    for (uint32_t i = 0U; i < ncnt; i++) {
        uint8_t nt = nals[i].nal_unit_type;
        const uint8_t *p = au + nals[i].nal_offset;
        size_t sz = nals[i].nal_size;
        if (nt == VDEC_HEVC_NAL_SPS) {
            struct vdec_hevc_sps s;
            TEST_ASSERT(vdec_hevc_parse_sps(p, sz, &s) == 0);
            sps_tbl[s.sps_id] = s;
        } else if (nt == VDEC_HEVC_NAL_PPS) {
            struct vdec_hevc_pps pp;
            TEST_ASSERT(vdec_hevc_parse_pps(p, sz, sps_tbl, &pp) == 0);
            pps_tbl[pp.pps_id] = pp;
        } else if (vdec_hevc_nal_is_vcl(nt) && !got_slice) {
            TEST_ASSERT(vdec_hevc_parse_slice_header(p, sz, sps_tbl, pps_tbl, out_sh) == 0);
            got_slice = true;
        }
    }
    TEST_ASSERT(got_slice);
    return out_sh->rbsp_data_byte_offset * 8U;
}

static void init_vdec_svc_hevc(struct vdec_service *svc,
                               struct mock_hevc_hw *m,
                               struct vdec_vsi *vsi_mem,
                               uint64_t *out_inst_addr) {
    static struct vdec_vsi extra_vsis[VCU_MAX_VDEC_INSTANCES];
    struct vdec_send_ops sops;
    struct vdec_hw_ops hw_ops;
    struct vdec_shmem_region shmem;
    struct vdec_ap_ipi_init ireq;
    struct vdec_vcu_ipi_init_ack iack;

    memset(svc, 0, sizeof(*svc));
    memset(m, 0, sizeof(*m));
    memset(vsi_mem, 0, sizeof(*vsi_mem));
    memset(extra_vsis, 0, sizeof(extra_vsis));
    m->next_iova = 0x50000000ULL;

    sops.ctx = m;
    sops.send_msg = mock_send_msg;
    hw_ops = make_hevc_hw_ops(m);

    memset(&shmem, 0, sizeof(shmem));
    shmem.vsi_slots[0] = vsi_mem;
    for (uint32_t i = 1U; i < VCU_MAX_VDEC_INSTANCES; i++) {
        shmem.vsi_slots[i] = &extra_vsis[i];
    }

    TEST_ASSERT(vdec_service_init(svc, VDEC_HEVC_CODEC_BIT, &sops, &hw_ops, &shmem, 0) == 0);
    memset(&ireq, 0, sizeof(ireq));
    ireq.msg_id = AP_IPIMSG_DEC_INIT;
    ireq.ctx_id = 7U;
    ireq.ap_inst_addr = 0x7777ULL;
    TEST_ASSERT(vdec_service_handle_init_with_codec(svc, &ireq, &vdec_hevc_codec_ops) == 0);
    TEST_ASSERT(m->has_tx);
    memcpy(&iack, m->last_tx.share_buf, sizeof(iack));
    TEST_ASSERT(iack.msg_id == VCU_IPIMSG_DEC_INIT_DONE && iack.status == 0);
    TEST_ASSERT(iack.vcu_inst_addr == (uint64_t)(uintptr_t)vsi_mem);
    *out_inst_addr = iack.vcu_inst_addr;
}

static void consume_disp_ring(struct vdec_vsi *vsi, int32_t *disp_pocs, uint32_t *disp_cnt,
                              uint32_t max_disp) {
    while (vsi->list_disp.read_idx != vsi->list_disp.write_idx) {
        uint32_t ri = vsi->list_disp.read_idx;
        int32_t poc_ts = (int32_t)vsi->list_disp.fb_list[ri].timestamp;
        TEST_ASSERT(*disp_cnt < max_disp);
        disp_pocs[(*disp_cnt)++] = poc_ts;
        vsi->list_disp.read_idx = (ri + 1U) % DEC_MAX_FB_NUM;
        if (vsi->list_disp.count > 0U) {
            vsi->list_disp.count--;
        }
    }
}

static void drain_free_rings(struct vdec_vsi *vsi, uint32_t *free_fb_cnt, uint32_t *free_bs_cnt) {
    while (vsi->list_free.read_idx != vsi->list_free.write_idx) {
        vsi->list_free.read_idx = (vsi->list_free.read_idx + 1U) % DEC_MAX_FB_NUM;
        if (vsi->list_free.count > 0U) {
            vsi->list_free.count--;
        }
        if (free_fb_cnt) {
            (*free_fb_cnt)++;
        }
    }
    while (vsi->list_free_bs.read_idx != vsi->list_free_bs.write_idx) {
        vsi->list_free_bs.read_idx = (vsi->list_free_bs.read_idx + 1U) % DEC_MAX_BS_NUM;
        if (vsi->list_free_bs.count > 0U) {
            vsi->list_free_bs.count--;
        }
        if (free_bs_cnt) {
            (*free_bs_cnt)++;
        }
    }
}

static void test_hevc_real_stream(const char *path, bool expect_10bit,
                                  uint32_t expect_pic_w, uint32_t expect_pic_h,
                                  uint32_t expect_buf_w, uint32_t expect_buf_h,
                                  bool expect_scaling_list) {
    size_t file_len = 0U;
    uint8_t *file_buf = read_file_all(path, &file_len);
    struct au_span aus[128];
    uint32_t au_cnt = split_hevc_aus(file_buf, file_len, aus, 128U);
    struct vdec_service svc;
    struct mock_hevc_hw m;
    struct vdec_vsi vsi_mem;
    uint64_t inst_addr = 0ULL;
    struct vdec_ap_ipi_dec_start sreq;
    struct vdec_ap_ipi_cmd creq;
    struct vdec_vcu_ipi_ack ack;
    struct share_obj obj;
    struct vdec_hevc_sps ref_sps[VDEC_HEVC_MAX_SPS];
    struct vdec_hevc_pps ref_pps[VDEC_HEVC_MAX_PPS];
    struct vdec_hevc_dpb ref_dpb;
    int32_t disp_pocs[128];
    uint32_t disp_cnt = 0U;
    uint32_t free_fb_cnt = 0U;
    uint32_t free_bs_cnt = 0U;
    uint32_t val = 0U;
    uint32_t seen_b_slices = 0U;
    uint32_t seen_p_slices = 0U;
    uint32_t seen_i_slices = 0U;
    int32_t gop_base = 0;

    TEST_ASSERT(au_cnt >= 10U);
    memset(ref_sps, 0, sizeof(ref_sps));
    memset(ref_pps, 0, sizeof(ref_pps));
    vdec_hevc_dpb_init(&ref_dpb, 8U, 4U);

    TEST_ASSERT(vdec_hevc_codec_ops.codec_id == VDEC_CODEC_H265);
    TEST_ASSERT(vdec_hevc_codec_ops.codec_bit == VDEC_OPEN_CODEC_HEVC);
    TEST_ASSERT(vdec_hevc_codec_ops.fourcc == VCU_PIX_FMT_HEVC);
    TEST_ASSERT(vdec_hevc_codec_ops.min_w == 64U && vdec_hevc_codec_ops.max_w == 2560U);
    TEST_ASSERT(vdec_hevc_codec_ops.min_h == 64U && vdec_hevc_codec_ops.max_h == 1440U);
    TEST_ASSERT(vdec_hevc_codec_ops.step_w == 64U && vdec_hevc_codec_ops.step_h == 64U);
    TEST_ASSERT((vdec_hevc_codec_ops.profile_mask & (1U << VCU_V4L2_HEVC_PROFILE_MAIN)) != 0U);
    TEST_ASSERT((vdec_hevc_codec_ops.profile_mask & (1U << VCU_V4L2_HEVC_PROFILE_MAIN_10)) != 0U);
    TEST_ASSERT(vdec_hevc_codec_ops.max_level == VCU_V4L2_HEVC_LEVEL_5_1);

    init_vdec_svc_hevc(&svc, &m, &vsi_mem, &inst_addr);

    m.ext_bs_ptr = file_buf + aus[0].offset;
    m.ext_bs_iova = 0x80000000ULL;
    m.ext_bs_size = aus[0].size;
    vsi_mem.dec.bs_dma = m.ext_bs_iova;
    vsi_mem.dec.vdec_bs_va = 1000ULL;
    vsi_mem.dec.vdec_fb_va = 0ULL;
    vsi_mem.dec.fb_num_planes = 0U;

    memset(&sreq, 0, sizeof(sreq));
    sreq.msg_id = AP_IPIMSG_DEC_START;
    sreq.ctx_id = 7U;
    sreq.vcu_inst_addr = inst_addr;
    sreq.data[0] = aus[0].size;
    sreq.data[1] = aus[0].size + 4096U;
    obj = make_vdec_ipi(&sreq, (uint32_t)sizeof(sreq));
    TEST_ASSERT(vdec_service_handle_ipi(&svc, &obj) == 0);
    memcpy(&ack, m.last_tx.share_buf, sizeof(ack));
    TEST_ASSERT(ack.msg_id == VCU_IPIMSG_DEC_START_DONE && ack.status == 0);
    TEST_ASSERT(vsi_mem.dec.vdec_changed_info == VDEC_RES_CHANGE);
    TEST_ASSERT(vsi_mem.pic.pic_w == expect_pic_w && vsi_mem.pic.pic_h == expect_pic_h);
    TEST_ASSERT(vsi_mem.pic.buf_w == expect_buf_w && vsi_mem.pic.buf_h == expect_buf_h);
    TEST_ASSERT(vsi_mem.dec.fb_num_planes == 1U);
    TEST_ASSERT(vsi_mem.codec_fmt == VCU_PIX_FMT_HEVC);

    if (expect_10bit) {
        uint32_t y_10b = ((expect_buf_w * expect_buf_h * 5U) >> 2);
        y_10b = (y_10b + 511U) & ~511U;
        TEST_ASSERT(vsi_mem.pic.fourcc == VCU_PIX_FMT_MTST);
        TEST_ASSERT(vsi_mem.pic.bitdepth == 10U);
        TEST_ASSERT(vsi_mem.pic.fb_sz[0] == y_10b + (y_10b >> 1));
        TEST_ASSERT(vsi_mem.pic.fb_sz[1] == 0U);
    } else {
        TEST_ASSERT(vsi_mem.pic.fourcc == VCU_PIX_FMT_NV12);
        TEST_ASSERT(vsi_mem.pic.bitdepth == 8U);
        TEST_ASSERT(vsi_mem.pic.fb_sz[0] == expect_buf_w * expect_buf_h * 3U / 2U);
        TEST_ASSERT(vsi_mem.pic.fb_sz[1] == 0U);
    }

    for (uint32_t i = 0U; i < au_cnt; i++) {
        struct vdec_hevc_slice_hdr sh;
        size_t expected_bits = parse_au_first_slice_bits(file_buf + aus[i].offset, aus[i].size,
                                                         ref_sps, ref_pps, &sh);
        const struct vdec_hevc_sps *asps = &ref_sps[ref_pps[sh.pps_id].sps_id];
        int32_t poc_msb = 0;
        int32_t poc = vdec_hevc_dpb_calc_poc(&ref_dpb, asps, &sh, &poc_msb);
        uint64_t fb_dma = 0x90000000ULL + (uint64_t)i * 0x100000ULL;

        if (i > 0U && sh.is_idr) {
            gop_base += 1000;
        }
        ref_dpb.first_pic_seen = true;
        if (sh.nuh_temporal_id_plus1 == 1U && !sh.is_rasl && !sh.is_radl &&
            sh.nal_unit_type != VDEC_HEVC_NAL_TRAIL_N) {
            ref_dpb.prev_tid0_poc_msb = poc_msb;
            ref_dpb.prev_tid0_poc_lsb = sh.is_idr ? 0U : sh.slice_pic_order_cnt_lsb;
            ref_dpb.has_prev_tid0 = true;
        }
        if (sh.slice_type == VDEC_HEVC_SLICE_I) {
            seen_i_slices++;
        } else if (sh.slice_type == VDEC_HEVC_SLICE_P) {
            seen_p_slices++;
        } else {
            seen_b_slices++;
        }

        mock_hw_reset_frame_log(&m);
        m.has_expected_landing = true;
        m.expected_landing_bits = expected_bits;
        m.ext_bs_ptr = file_buf + aus[i].offset;
        m.ext_bs_iova = 0x80000000ULL;
        m.ext_bs_size = aus[i].size;

        vsi_mem.dec.bs_dma = m.ext_bs_iova;
        vsi_mem.dec.vdec_bs_va = 1000ULL + i;
        vsi_mem.dec.vdec_fb_va = 2000ULL + i;
        vsi_mem.dec.fb_num_planes = 1U;
        vsi_mem.dec.fb_dma[0] = fb_dma;
        vsi_mem.dec.fb_dma[1] = 0ULL;
        vsi_mem.dec.timestamp = (uint64_t)(uint32_t)(gop_base + poc);

        sreq.data[0] = aus[i].size;
        obj = make_vdec_ipi(&sreq, (uint32_t)sizeof(sreq));
        TEST_ASSERT(vdec_service_handle_ipi(&svc, &obj) == 0);
        memcpy(&ack, m.last_tx.share_buf, sizeof(ack));
        TEST_ASSERT(ack.status == 0);
        TEST_ASSERT(vsi_mem.dec.vdec_changed_info == VDEC_NO_CHANGE);
        TEST_ASSERT(m.verified_au_sentinel);
        TEST_ASSERT(m.dec_start_cnt == i + 1U);
        TEST_ASSERT(m.lock_core_cnt == i + 1U && m.unlock_core_cnt == i + 1U);
        TEST_ASSERT(m.actual_landing_bits == expected_bits);

        TEST_ASSERT(mock_find_write(&m, VDEC_REG_MISC_CLK_CFG0, true, &val) && val == 0xFEFFU);
        TEST_ASSERT(mock_find_write(&m, VDEC_REG_MISC_CLK_CFG1, true, &val) && val == 0x77E30180U);
        TEST_ASSERT(mock_find_write(&m, VDEC_REG_MISC_CLK_CFG2, true, &val) && val == 0xFFFDFA60U);
        TEST_ASSERT(mock_find_write(&m, VDEC_REG_MISC_MODE, true, &val) && val == 0x100U);
        TEST_ASSERT(mock_find_write(&m, VDEC_MC_OFF + 0x208U, true, &val) &&
                    val == asps->pic_width_in_luma_samples);
        TEST_ASSERT(mock_find_write(&m, VDEC_MC_OFF + 0x20CU, true, &val) &&
                    val == asps->pic_height_in_luma_samples);
        TEST_ASSERT(mock_find_write(&m, VDEC_MC_OFF + 0x224U, true, &val) &&
                    val == ((uint32_t)fb_dma >> 9));
        TEST_ASSERT(mock_find_write(&m, VDEC_MC_OFF + 0x238U, true, &val) && val == 3U);
        TEST_ASSERT(mock_find_write(&m, VDEC_HEVCVLD_OFF + 0x2A8U, true, &val) && val == 0x1800U);

        if (expect_10bit) {
            uint64_t y_10b = (((uint64_t)expect_buf_w * (uint64_t)expect_buf_h * 5ULL) >> 2);
            y_10b = (y_10b + 511ULL) & ~511ULL;
            TEST_ASSERT(mock_find_write(&m, VDEC_REG_VLDTOP_BITDEPTH, true, &val) && val == 0x22U);
            TEST_ASSERT(mock_find_write(&m, VDEC_MC_OFF + 0x228U, true, &val) &&
                        val == ((uint32_t)(fb_dma + y_10b) >> 8));
            TEST_ASSERT(mock_find_write(&m, VDEC_MC_OFF + 0xCECU, true, &val) && val == 1U);
            TEST_ASSERT(mock_find_write(&m, VDEC_PP_OFF + 0xB8CU, true, &val) && val == 1U);
            TEST_ASSERT(mock_find_write(&m, VDEC_PP_OFF + 0xB90U, true, &val) && val == 1U);
            TEST_ASSERT(mock_find_write(&m, VDEC_MC_OFF + 0x800U, true, &val) &&
                        val == 0x80200002U);
            TEST_ASSERT(!mock_find_write(&m, VDEC_MC_OFF + 0x818U, true, NULL));
        } else {
            uint64_t y_8b = (uint64_t)expect_buf_w * (uint64_t)expect_buf_h;
            TEST_ASSERT(mock_find_write(&m, VDEC_REG_VLDTOP_BITDEPTH, true, &val) && val == 0x00U);
            TEST_ASSERT(mock_find_write(&m, VDEC_MC_OFF + 0x228U, true, &val) &&
                        val == ((uint32_t)(fb_dma + y_8b) >> 8));
            TEST_ASSERT(mock_find_write(&m, VDEC_MC_OFF + 0x818U, true, &val) &&
                        val == 0x20080002U);
            TEST_ASSERT(!mock_find_write(&m, VDEC_MC_OFF + 0x800U, true, NULL));
            TEST_ASSERT(!mock_find_write(&m, VDEC_MC_OFF + 0xCECU, true, NULL));
            TEST_ASSERT(!mock_find_write(&m, VDEC_PP_OFF + 0xB8CU, true, NULL));
            TEST_ASSERT(!mock_find_write(&m, VDEC_PP_OFF + 0xB90U, true, NULL));
        }

        if (expect_scaling_list) {
            TEST_ASSERT(mock_find_write(&m, VDEC_PP_OFF + 0x630U, true, &val) && val == 1U);
            TEST_ASSERT(m.scale_sram_saw_0x1 && m.scale_sram_saw_0x10001 &&
                        m.scale_sram_ended_zero);
            TEST_ASSERT(m.scale_write_cnt == 248U);
        }

        consume_disp_ring(&vsi_mem, disp_pocs, &disp_cnt, 128U);
        drain_free_rings(&vsi_mem, &free_fb_cnt, &free_bs_cnt);
    }

    memset(&creq, 0, sizeof(creq));
    creq.msg_id = AP_IPIMSG_DEC_RESET;
    creq.ctx_id = 7U;
    creq.vcu_inst_addr = inst_addr;
    creq.drain_type = VDEC_DRAIN_EOS;
    obj = make_vdec_ipi(&creq, (uint32_t)sizeof(creq));
    TEST_ASSERT(vdec_service_handle_ipi(&svc, &obj) == 0);
    consume_disp_ring(&vsi_mem, disp_pocs, &disp_cnt, 128U);
    drain_free_rings(&vsi_mem, &free_fb_cnt, &free_bs_cnt);

    TEST_ASSERT(disp_cnt == au_cnt);
    TEST_ASSERT(free_fb_cnt == au_cnt);
    TEST_ASSERT(free_bs_cnt == au_cnt);
    for (uint32_t i = 1U; i < disp_cnt; i++) {
        TEST_ASSERT(disp_pocs[i] > disp_pocs[i - 1U]);
    }
    TEST_ASSERT(seen_i_slices >= 1U && seen_p_slices >= 1U && seen_b_slices >= 1U);

    creq.msg_id = AP_IPIMSG_DEC_DEINIT;
    obj = make_vdec_ipi(&creq, (uint32_t)sizeof(creq));
    TEST_ASSERT(vdec_service_handle_ipi(&svc, &obj) == 0);
    TEST_ASSERT(m.active_mva_cnt == 0U);
    TEST_ASSERT(!m.saw_irq_clr_write);
    TEST_ASSERT(!m.saw_cacheable_dma);
    TEST_ASSERT(m.lock_core_cnt == m.unlock_core_cnt);

    vdec_service_deinit(&svc);
    free(file_buf);
    printf("[PASS] test_hevc_real_stream (%s: %u AUs, I=%u P=%u B=%u, PWT=%u, %ubit)\n",
           path, au_cnt, seen_i_slices, seen_p_slices, seen_b_slices, m.pwt_trig_cnt,
           expect_10bit ? 10U : 8U);
}

static void test_hevc_synthetic_features(void) {
    struct vdec_service svc;
    struct mock_hevc_hw m;
    struct vdec_vsi vsi_mem;
    uint64_t inst_addr = 0ULL;
    struct vdec_ap_ipi_dec_start sreq;
    struct vdec_ap_ipi_cmd creq;
    struct vdec_ap_ipi_set_param preq;
    struct vdec_vcu_ipi_ack ack;
    struct share_obj obj;
    uint8_t au[4096];
    size_t au_len;
    struct synth_sps_cfg sc;
    struct synth_pps_cfg pc;
    struct synth_slice_cfg slc;
    struct vdec_hevc_sps ref_sps[VDEC_HEVC_MAX_SPS];
    struct vdec_hevc_pps ref_pps[VDEC_HEVC_MAX_PPS];
    struct vdec_hevc_slice_hdr ref_sh;
    uint32_t val = 0U;

    memset(ref_sps, 0, sizeof(ref_sps));
    memset(ref_pps, 0, sizeof(ref_pps));
    init_vdec_svc_hevc(&svc, &m, &vsi_mem, &inst_addr);

    memset(&sc, 0, sizeof(sc));
    sc.sps_id = 0U;
    sc.chroma_format_idc = 1U;
    sc.width = 512U;
    sc.height = 320U;
    sc.bitdepth_m8 = 0U;
    sc.log2_max_poc_m4 = 4U;
    sc.max_dpb_m1 = 4U;
    sc.max_reorder = 2U;
    sc.log2_min_cb_m3 = 0U;
    sc.log2_diff_cb = 3U;
    sc.scaling_list_en = true;
    sc.custom_scaling_list = true;
    sc.sao_en = true;
    sc.st_rps_in_sps = true;
    sc.lt_ref_en = true;
    sc.temporal_mvp_en = true;
    sc.vui_present = true;

    memset(&pc, 0, sizeof(pc));
    pc.pps_id = 0U;
    pc.sps_id = 0U;
    pc.tiles_en = true;
    pc.tile_cols_m1 = 2U;
    pc.tile_rows_m1 = 1U;
    pc.uniform_tiles = false;
    pc.col_w_m1[0] = 1U;
    pc.col_w_m1[1] = 2U;
    pc.row_h_m1[0] = 1U;
    pc.wpp_en = false;
    pc.lists_mod_en = true;
    pc.weight_p = true;
    pc.weight_b = false;
    pc.cabac_init_present = true;
    pc.init_qp_m26 = 0;

    memset(&slc, 0, sizeof(slc));
    slc.nal_type = VDEC_HEVC_NAL_IDR_W_RADL;
    slc.pps_id = 0U;
    slc.slice_type = VDEC_HEVC_SLICE_I;
    slc.num_entry_points = 5U;

    au_len = 0U;
    au_len += build_synth_vps(au + au_len, sizeof(au) - au_len, 1U);
    au_len += build_synth_sps(au + au_len, sizeof(au) - au_len, &sc);
    au_len += build_synth_pps(au + au_len, sizeof(au) - au_len, &pc);
    au_len += build_synth_slice(au + au_len, sizeof(au) - au_len, &sc, &pc, &slc);

    memset(&preq, 0, sizeof(preq));
    preq.msg_id = AP_IPIMSG_DEC_SET_PARAM;
    preq.ctx_id = 7U;
    preq.vcu_inst_addr = inst_addr;
    preq.id = SET_PARAM_FB_NUM_PLANES;
    preq.data[0] = 2U;
    obj = make_vdec_ipi(&preq, (uint32_t)sizeof(preq));
    TEST_ASSERT(vdec_service_handle_ipi(&svc, &obj) == 0);

    m.ext_bs_ptr = au;
    m.ext_bs_iova = 0x80000000ULL;
    m.ext_bs_size = (uint32_t)au_len;
    vsi_mem.dec.bs_dma = m.ext_bs_iova;
    vsi_mem.dec.vdec_bs_va = 10ULL;
    vsi_mem.dec.vdec_fb_va = 0ULL;
    memset(&sreq, 0, sizeof(sreq));
    sreq.msg_id = AP_IPIMSG_DEC_START;
    sreq.ctx_id = 7U;
    sreq.vcu_inst_addr = inst_addr;
    sreq.data[0] = (uint32_t)au_len;
    obj = make_vdec_ipi(&sreq, (uint32_t)sizeof(sreq));
    TEST_ASSERT(vdec_service_handle_ipi(&svc, &obj) == 0);
    TEST_ASSERT(vsi_mem.dec.vdec_changed_info == VDEC_RES_CHANGE);
    TEST_ASSERT(vsi_mem.dec.fb_num_planes == 2U);
    TEST_ASSERT(vsi_mem.pic.fb_sz[0] == 512U * 320U);
    TEST_ASSERT(vsi_mem.pic.fb_sz[1] == 512U * 320U / 2U);
    TEST_ASSERT(vsi_mem.color_desc.color_primaries == 9U &&
                vsi_mem.color_desc.transform_character == 16U &&
                vsi_mem.color_desc.hdr_type == 1U);
    TEST_ASSERT(vsi_mem.time_per_frame.numerator == 1001U &&
                vsi_mem.time_per_frame.denominator == 60000U);

    mock_hw_reset_frame_log(&m);
    m.has_expected_landing = true;
    m.expected_landing_bits = parse_au_first_slice_bits(au, au_len, ref_sps, ref_pps, &ref_sh);
    vsi_mem.dec.vdec_bs_va = 10ULL;
    vsi_mem.dec.vdec_fb_va = 100ULL;
    vsi_mem.dec.fb_num_planes = 2U;
    vsi_mem.dec.fb_dma[0] = 0x190000000ULL;
    vsi_mem.dec.fb_dma[1] = 0x190100000ULL;
    vsi_mem.dec.timestamp = 0ULL;
    TEST_ASSERT(vdec_service_handle_ipi(&svc, &obj) == 0);

    TEST_ASSERT(mock_find_write(&m, VDEC_MC_OFF + 0x224U, true, &val) &&
                val == (0x90000000U >> 9));
    TEST_ASSERT(mock_find_write(&m, VDEC_MC_OFF + 0x228U, true, &val) &&
                val == (0x90100000U >> 8));
    TEST_ASSERT(mock_find_write(&m, VDEC_HEVCVLD_OFF + 0x0A0U, true, &val) &&
                ((val >> 3) & 1U) == 1U);
    TEST_ASSERT(mock_find_write(&m, VDEC_HEVCVLD_OFF + 0x0B4U, true, &val) &&
                (val & 1U) == 1U && ((val >> 8) & 0x1FU) == 2U && ((val >> 16) & 0x1FU) == 1U);
    TEST_ASSERT(mock_find_write(&m, VDEC_HEVCVLD_OFF + 0x0D0U, true, &val) && val == 7U);
    TEST_ASSERT(mock_find_write(&m, VDEC_HEVCVLD_OFF + 0x140U, true, &val) &&
                val == ((1U << 1) | (1U << 4) | (1U << 7)));
    TEST_ASSERT(mock_find_write(&m, VDEC_HEVCVLD_OFF + 0x180U, true, &val) &&
                val == ((1U << 1) | (1U << 4)));
    TEST_ASSERT((m.pp_ultra & 0x1000U) == 0U);
    TEST_ASSERT(mock_find_write(&m, VDEC_PP_OFF + 0x634U, true, &val) &&
                (val & 0xFFU) == 32U && ((val >> 8) & 0xFFU) == 16U);
    TEST_ASSERT(mock_find_write(&m, VDEC_PP_OFF + 0x638U, true, &val) &&
                ((val >> 16) & 0xFFU) == 44U && ((val >> 24) & 0xFFU) == 16U);
    TEST_ASSERT(m.scale_write_cnt == 248U);
    {
        struct vdec_hevc_scaling_list sl;
        vdec_hevc_resolve_scaling_list(&ref_sps[0], &ref_pps[0], &sl);
        uint32_t col0 = (uint32_t)sl.sl_4x4[0][0] |
                        ((uint32_t)sl.sl_4x4[0][4] << 8) |
                        ((uint32_t)sl.sl_4x4[0][8] << 16) |
                        ((uint32_t)sl.sl_4x4[0][12] << 24);
        TEST_ASSERT(m.scale_sram[0] == col0);
        TEST_ASSERT(m.scale_sram[4] == col0);
    }

    memset(&slc, 0, sizeof(slc));
    slc.nal_type = VDEC_HEVC_NAL_TRAIL_R;
    slc.pps_id = 0U;
    slc.slice_type = VDEC_HEVC_SLICE_P;
    slc.poc_lsb = 4U;
    slc.use_sps_st_rps = true;
    slc.num_entry_points = 5U;
    au_len = build_synth_slice(au, sizeof(au), &sc, &pc, &slc);
    m.ext_bs_size = (uint32_t)au_len;
    mock_hw_reset_frame_log(&m);
    m.expected_landing_bits = parse_au_first_slice_bits(au, au_len, ref_sps, ref_pps, &ref_sh);
    vsi_mem.dec.vdec_bs_va = 11ULL;
    vsi_mem.dec.vdec_fb_va = 101ULL;
    vsi_mem.dec.fb_dma[0] = 0x191000000ULL;
    vsi_mem.dec.fb_dma[1] = 0x191100000ULL;
    vsi_mem.dec.timestamp = 4ULL;
    sreq.data[0] = (uint32_t)au_len;
    obj = make_vdec_ipi(&sreq, (uint32_t)sizeof(sreq));
    TEST_ASSERT(vdec_service_handle_ipi(&svc, &obj) == 0);
    TEST_ASSERT(m.pwt_trig_cnt == 1U);
    TEST_ASSERT(mock_find_write(&m, VDEC_AVCMV_OFF + 0x320U, true, &val) && val == 1U);
    TEST_ASSERT(mock_find_write(&m, VDEC_MC_OFF + 0x45CU, true, &val) && val == 0x90000000U);

    memset(&slc, 0, sizeof(slc));
    slc.nal_type = VDEC_HEVC_NAL_TRAIL_R;
    slc.pps_id = 0U;
    slc.slice_type = VDEC_HEVC_SLICE_B;
    slc.poc_lsb = 2U;
    slc.use_sps_st_rps = false;
    slc.inter_rps_pred = true;
    slc.inter_rps_sign = 0U;
    slc.inter_abs_delta_m1 = 1U;
    slc.inter_used[0] = 0U;
    slc.inter_use_delta[0] = 0U;
    slc.inter_used[1] = 1U;
    slc.use_lt_sps0 = true;
    slc.mod_l0 = true;
    slc.mod_l0_entries[0] = 1U;
    slc.mod_l0_entries[1] = 0U;
    slc.num_entry_points = 5U;
    au_len = build_synth_slice(au, sizeof(au), &sc, &pc, &slc);
    m.ext_bs_size = (uint32_t)au_len;
    mock_hw_reset_frame_log(&m);
    m.expected_landing_bits = parse_au_first_slice_bits(au, au_len, ref_sps, ref_pps, &ref_sh);
    vsi_mem.dec.vdec_bs_va = 12ULL;
    vsi_mem.dec.vdec_fb_va = 102ULL;
    vsi_mem.dec.fb_dma[0] = 0x192000000ULL;
    vsi_mem.dec.fb_dma[1] = 0x192100000ULL;
    vsi_mem.dec.timestamp = 2ULL;
    sreq.data[0] = (uint32_t)au_len;
    obj = make_vdec_ipi(&sreq, (uint32_t)sizeof(sreq));
    TEST_ASSERT(vdec_service_handle_ipi(&svc, &obj) == 0);
    TEST_ASSERT(m.rplm_trig_cnt == 1U);
    TEST_ASSERT(mock_find_write(&m, VDEC_AVCMV_OFF + 0x320U, true, &val) && val == 0U);
    TEST_ASSERT(mock_find_write(&m, VDEC_AVCMV_OFF + 0x324U, true, &val) &&
                (val & 0xFFFFU) == 0xAAAAU && (val >> 16) == 0xAAAAU);
    TEST_ASSERT(mock_find_write(&m, VDEC_MC_OFF + 0x45CU, true, &val) && val == 0x91000000U);
    TEST_ASSERT(mock_find_write(&m, VDEC_MC_OFF + 0x460U, true, &val) && val == 0x90000000U);

    memset(&sc, 0, sizeof(sc));
    sc.sps_id = 1U;
    sc.chroma_format_idc = 1U;
    sc.width = 352U;
    sc.height = 200U;
    sc.bitdepth_m8 = 2U;
    sc.log2_max_poc_m4 = 4U;
    sc.max_dpb_m1 = 3U;
    sc.max_reorder = 0U;
    sc.log2_min_cb_m3 = 0U;
    sc.log2_diff_cb = 3U;
    memset(&pc, 0, sizeof(pc));
    pc.pps_id = 1U;
    pc.sps_id = 1U;
    memset(&slc, 0, sizeof(slc));
    slc.nal_type = VDEC_HEVC_NAL_CRA_NUT;
    slc.pps_id = 1U;
    slc.slice_type = VDEC_HEVC_SLICE_I;

    au_len = 0U;
    au_len += build_synth_sps(au + au_len, sizeof(au) - au_len, &sc);
    au_len += build_synth_pps(au + au_len, sizeof(au) - au_len, &pc);
    au_len += build_synth_slice(au + au_len, sizeof(au) - au_len, &sc, &pc, &slc);
    m.ext_bs_size = (uint32_t)au_len;
    vsi_mem.dec.vdec_bs_va = 13ULL;
    vsi_mem.dec.vdec_fb_va = 103ULL;
    vsi_mem.dec.fb_dma[0] = 0x193000000ULL;
    vsi_mem.dec.fb_dma[1] = 0ULL;
    sreq.data[0] = (uint32_t)au_len;
    obj = make_vdec_ipi(&sreq, (uint32_t)sizeof(sreq));
    TEST_ASSERT(vdec_service_handle_ipi(&svc, &obj) == 0);
    TEST_ASSERT(vsi_mem.dec.vdec_changed_info == VDEC_RES_CHANGE);
    TEST_ASSERT(vsi_mem.pic.fourcc == VCU_PIX_FMT_MTST);
    TEST_ASSERT(vsi_mem.pic.bitdepth == 10U);
    TEST_ASSERT(vsi_mem.dec.fb_num_planes == 1U);
    TEST_ASSERT(vsi_mem.pic.buf_w == 384U && vsi_mem.pic.buf_h == 256U);
    drain_free_rings(&vsi_mem, NULL, NULL);

    mock_hw_reset_frame_log(&m);
    m.expected_landing_bits = parse_au_first_slice_bits(au, au_len, ref_sps, ref_pps, &ref_sh);
    vsi_mem.dec.fb_num_planes = 1U;
    TEST_ASSERT(vdec_service_handle_ipi(&svc, &obj) == 0);
    TEST_ASSERT(vsi_mem.dec.vdec_changed_info == VDEC_NO_CHANGE);
    TEST_ASSERT(mock_find_write(&m, VDEC_MC_OFF + 0xCECU, true, &val) && val == 1U);
    TEST_ASSERT(mock_find_write(&m, VDEC_MC_OFF + 0x800U, true, &val) && val == 0x80200002U);

    memset(&slc, 0, sizeof(slc));
    slc.nal_type = VDEC_HEVC_NAL_RASL_R;
    slc.pps_id = 1U;
    slc.slice_type = VDEC_HEVC_SLICE_B;
    slc.poc_lsb = 255U;
    au_len = build_synth_slice(au, sizeof(au), &sc, &pc, &slc);
    m.ext_bs_size = (uint32_t)au_len;
    vsi_mem.dec.vdec_bs_va = 14ULL;
    vsi_mem.dec.vdec_fb_va = 104ULL;
    sreq.data[0] = (uint32_t)au_len;
    obj = make_vdec_ipi(&sreq, (uint32_t)sizeof(sreq));
    uint32_t dec_before_rasl = m.dec_start_cnt;
    TEST_ASSERT(vdec_service_handle_ipi(&svc, &obj) == 0);
    TEST_ASSERT(vsi_mem.dec.vdec_changed_info == VDEC_OUTPUT_NOT_GENERATED);
    TEST_ASSERT(m.dec_start_cnt == dec_before_rasl);

    memset(&sc, 0, sizeof(sc));
    sc.sps_id = 2U;
    sc.chroma_format_idc = 3U;
    sc.width = 320U;
    sc.height = 192U;
    sc.log2_min_cb_m3 = 0U;
    sc.log2_diff_cb = 3U;
    au_len = build_synth_sps(au, sizeof(au), &sc);
    m.ext_bs_size = (uint32_t)au_len;
    vsi_mem.dec.vdec_bs_va = 15ULL;
    vsi_mem.dec.vdec_fb_va = 105ULL;
    sreq.data[0] = (uint32_t)au_len;
    obj = make_vdec_ipi(&sreq, (uint32_t)sizeof(sreq));
    TEST_ASSERT(vdec_service_handle_ipi(&svc, &obj) == 0);
    TEST_ASSERT(vsi_mem.dec.vdec_changed_info == VDEC_HW_NOT_SUPPORT);

    memset(&preq, 0, sizeof(preq));
    preq.msg_id = AP_IPIMSG_DEC_SET_PARAM;
    preq.ctx_id = 7U;
    preq.vcu_inst_addr = inst_addr;
    preq.id = SET_PARAM_DEC_PARAMS;
    vsi_mem.dec_params.decode_mode = 0U;
    vsi_mem.dec_params.wait_key_frame = 1U;
    obj = make_vdec_ipi(&preq, (uint32_t)sizeof(preq));
    TEST_ASSERT(vdec_service_handle_ipi(&svc, &obj) == 0);

    memset(&creq, 0, sizeof(creq));
    creq.msg_id = AP_IPIMSG_DEC_RESET;
    creq.ctx_id = 7U;
    creq.vcu_inst_addr = inst_addr;
    creq.drain_type = VDEC_FLUSH;
    obj = make_vdec_ipi(&creq, (uint32_t)sizeof(creq));
    TEST_ASSERT(vdec_service_handle_ipi(&svc, &obj) == 0);

    memset(&sc, 0, sizeof(sc));
    sc.sps_id = 1U;
    sc.chroma_format_idc = 1U;
    sc.width = 352U;
    sc.height = 200U;
    sc.bitdepth_m8 = 2U;
    sc.log2_max_poc_m4 = 4U;
    sc.max_dpb_m1 = 3U;
    sc.log2_min_cb_m3 = 0U;
    sc.log2_diff_cb = 3U;
    memset(&slc, 0, sizeof(slc));
    slc.nal_type = VDEC_HEVC_NAL_TRAIL_R;
    slc.pps_id = 1U;
    slc.slice_type = VDEC_HEVC_SLICE_P;
    slc.poc_lsb = 2U;
    slc.num_neg = 1U;
    slc.neg_delta_m1[0] = 1U;
    slc.neg_used[0] = 1U;
    au_len = build_synth_slice(au, sizeof(au), &sc, &pc, &slc);
    m.ext_bs_size = (uint32_t)au_len;
    m.has_expected_landing = false;
    vsi_mem.dec.vdec_bs_va = 150ULL;
    vsi_mem.dec.vdec_fb_va = 151ULL;
    vsi_mem.dec.fb_dma[0] = 0x94000000ULL;
    sreq.data[0] = (uint32_t)au_len;
    obj = make_vdec_ipi(&sreq, (uint32_t)sizeof(sreq));
    {
        uint32_t dec_before_wkf = m.dec_start_cnt;
        TEST_ASSERT(vdec_service_handle_ipi(&svc, &obj) == 0);
        TEST_ASSERT(vsi_mem.dec.vdec_changed_info == VDEC_OUTPUT_NOT_GENERATED);
        TEST_ASSERT(m.dec_start_cnt == dec_before_wkf);
    }

    memset(&slc, 0, sizeof(slc));
    slc.nal_type = VDEC_HEVC_NAL_IDR_N_LP;
    slc.pps_id = 1U;
    slc.slice_type = VDEC_HEVC_SLICE_I;
    au_len = build_synth_slice(au, sizeof(au), &sc, &pc, &slc);
    m.ext_bs_size = (uint32_t)au_len;
    sreq.data[0] = (uint32_t)au_len;
    obj = make_vdec_ipi(&sreq, (uint32_t)sizeof(sreq));

    m.inject_isr_status = -1;
    vsi_mem.dec.vdec_bs_va = 16ULL;
    vsi_mem.dec.vdec_fb_va = 106ULL;
    vsi_mem.dec.fb_dma[0] = 0x94000000ULL;
    TEST_ASSERT(vdec_service_handle_ipi(&svc, &obj) == 0);
    memcpy(&ack, m.last_tx.share_buf, sizeof(ack));
    TEST_ASSERT(ack.status == VDEC_IPI_MSG_STATUS_FAIL);
    TEST_ASSERT(m.lock_core_cnt == m.unlock_core_cnt);
    TEST_ASSERT(vsi_mem.dec.error_code[MTK_VDEC_CORE] != 0U);
    m.inject_isr_status = 0;

    m.inject_fetch_timeout = true;
    vsi_mem.dec.vdec_bs_va = 17ULL;
    vsi_mem.dec.vdec_fb_va = 107ULL;
    TEST_ASSERT(vdec_service_handle_ipi(&svc, &obj) == 0);
    memcpy(&ack, m.last_tx.share_buf, sizeof(ack));
    TEST_ASSERT(ack.status == VDEC_IPI_MSG_STATUS_FAIL);
    TEST_ASSERT(m.lock_core_cnt == m.unlock_core_cnt);
    m.inject_fetch_timeout = false;

    vsi_mem.dec.fb_dma[0] = 0ULL;
    TEST_ASSERT(vdec_service_handle_ipi(&svc, &obj) == 0);
    memcpy(&ack, m.last_tx.share_buf, sizeof(ack));
    TEST_ASSERT(ack.status == VDEC_IPI_MSG_STATUS_FAIL);
    TEST_ASSERT(m.lock_core_cnt == m.unlock_core_cnt);

    {
        struct synth_pps_cfg pc_wp = pc;
        pc_wp.pps_id = 2U;
        pc_wp.weight_p = true;
        au_len = build_synth_pps(au, sizeof(au), &pc_wp);
        memset(&slc, 0, sizeof(slc));
        slc.nal_type = VDEC_HEVC_NAL_TRAIL_R;
        slc.pps_id = 2U;
        slc.slice_type = VDEC_HEVC_SLICE_P;
        slc.poc_lsb = 4U;
        slc.num_neg = 1U;
        slc.neg_delta_m1[0] = 3U;
        slc.neg_used[0] = 1U;
        au_len += build_synth_slice(au + au_len, sizeof(au) - au_len, &sc, &pc_wp, &slc);
        m.ext_bs_size = (uint32_t)au_len;
        m.inject_vld_trig_timeout = true;
        vsi_mem.dec.vdec_bs_va = 18ULL;
        vsi_mem.dec.vdec_fb_va = 108ULL;
        vsi_mem.dec.fb_dma[0] = 0x95000000ULL;
        sreq.data[0] = (uint32_t)au_len;
        obj = make_vdec_ipi(&sreq, (uint32_t)sizeof(sreq));
        TEST_ASSERT(vdec_service_handle_ipi(&svc, &obj) == 0);
        memcpy(&ack, m.last_tx.share_buf, sizeof(ack));
        TEST_ASSERT(ack.status == VDEC_IPI_MSG_STATUS_FAIL);
        TEST_ASSERT(m.lock_core_cnt == m.unlock_core_cnt);
        m.inject_vld_trig_timeout = false;
    }

    memset(&creq, 0, sizeof(creq));
    creq.msg_id = AP_IPIMSG_DEC_DEINIT;
    creq.ctx_id = 7U;
    creq.vcu_inst_addr = inst_addr;
    obj = make_vdec_ipi(&creq, (uint32_t)sizeof(creq));
    TEST_ASSERT(vdec_service_handle_ipi(&svc, &obj) == 0);
    TEST_ASSERT(m.active_mva_cnt == 0U);
    TEST_ASSERT(!m.saw_irq_clr_write);
    TEST_ASSERT(!m.saw_cacheable_dma);
    TEST_ASSERT(m.lock_core_cnt == m.unlock_core_cnt);

    vdec_service_deinit(&svc);
    printf("[PASS] test_hevc_synthetic_features (tiles, scaling-list, inter-RPS, LT-RPS, RPLM, DRC 8b->10b, RASL, errors)\n");
}

int main(int argc, char **argv) {
    const char *path_8bit = "/tmp/test_hevc_8bit.h265";
    const char *path_10bit = "/tmp/test_hevc_10bit.h265";
    const char *path_opengop = "/tmp/test_hevc_opengop.h265";

    if (argc >= 3) {
        path_8bit = argv[1];
        path_10bit = argv[2];
    }
    if (argc >= 4) {
        path_opengop = argv[3];
    }

    test_hevc_real_stream(path_8bit, false, 320U, 180U, 320U, 192U, true);
    test_hevc_real_stream(path_10bit, true, 352U, 200U, 384U, 256U, false);
    {
        FILE *fp = fopen(path_opengop, "rb");
        if (fp) {
            fclose(fp);
            test_hevc_real_stream(path_opengop, false, 384U, 240U, 384U, 256U, false);
        }
    }
    test_hevc_synthetic_features();

    printf("ALL HEVC VDEC HOST TESTS PASSED\n");
    return 0;
}
