/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (C) 2026 iKKO MindOne Open VCU Project */

#ifndef VCU_OPEN_VDEC_VP9_PARSE_H
#define VCU_OPEN_VDEC_VP9_PARSE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define VDEC_VP9_MAX_SUPERFRAME_FRAMES 8U
#define VDEC_VP9_NUM_REF_FRAMES 8U
#define VDEC_VP9_REFS_PER_FRAME 3U
#define VDEC_VP9_FRAME_CONTEXTS 4U
#define VDEC_VP9_MAX_SEGMENTS 8U
#define VDEC_VP9_MAX_TILES 256U

#define VDEC_VP9_SEG_LVL_ALT_Q 0U
#define VDEC_VP9_SEG_LVL_ALT_LF 1U
#define VDEC_VP9_SEG_LVL_REF_FRAME 2U
#define VDEC_VP9_SEG_LVL_SKIP 3U
#define VDEC_VP9_SEG_LVL_MAX 4U

#define VDEC_VP9_KEY_FRAME 0U
#define VDEC_VP9_INTER_FRAME 1U

#define VDEC_VP9_TX_4X4 0U
#define VDEC_VP9_TX_8X8 1U
#define VDEC_VP9_TX_16X16 2U
#define VDEC_VP9_TX_32X32 3U
#define VDEC_VP9_TX_MODE_SELECT 4U

#define VDEC_VP9_SINGLE_PRED_ONLY 0U
#define VDEC_VP9_COMPOUND_PRED_ONLY 1U
#define VDEC_VP9_HYBRID_PRED 2U

#define VDEC_VP9_INTERP_EIGHTTAP 0U
#define VDEC_VP9_INTERP_EIGHTTAP_SMOOTH 1U
#define VDEC_VP9_INTERP_EIGHTTAP_SHARP 2U
#define VDEC_VP9_INTERP_BILINEAR 3U
#define VDEC_VP9_INTERP_SWITCHABLE 4U

#define VDEC_VP9_PROB_SRAM0_COEF_WORDS 384U
#define VDEC_VP9_PROB_SRAM1_COEF_WORDS 96U
#define VDEC_VP9_PROB_SRAM0_MODE_WORDS 120U
#define VDEC_VP9_PROB_SRAM1_MODE_WORDS 31U
#define VDEC_VP9_PROB_TBL_SIZE 2560U
#define VDEC_VP9_COUNT_TBL_SIZE 16384U

struct vdec_vp9_subframe {
    uint32_t offset;
    uint32_t size;
};

struct vdec_vp9_superframe {
    bool is_superframe;
    uint32_t count;
    struct vdec_vp9_subframe frames[VDEC_VP9_MAX_SUPERFRAME_FRAMES];
};

struct vdec_vp9_lf_state {
    uint8_t filter_level;
    uint8_t sharpness_level;
    uint8_t mode_ref_delta_enabled;
    uint8_t mode_ref_delta_update;
    int8_t ref_deltas[4];
    int8_t mode_deltas[2];
};

struct vdec_vp9_seg_state {
    uint8_t enabled;
    uint8_t update_map;
    uint8_t temporal_update;
    uint8_t update_data;
    uint8_t abs_delta;
    uint8_t tree_probs[7];
    uint8_t pred_probs[3];
    uint8_t feature_mask[VDEC_VP9_MAX_SEGMENTS];
    int16_t feature_data[VDEC_VP9_MAX_SEGMENTS][VDEC_VP9_SEG_LVL_MAX];
};

struct vdec_vp9_mv_probs {
    uint8_t joint[3];
    uint8_t sign[2];
    uint8_t classes[2][10];
    uint8_t class0_bit[2];
    uint8_t bits[2][10];
    uint8_t class0_fr[2][2][3];
    uint8_t fr[2][3];
    uint8_t class0_hp[2];
    uint8_t hp[2];
};

struct vdec_vp9_frame_ctx {
    uint8_t tx8[2][1];
    uint8_t tx16[2][2];
    uint8_t tx32[2][3];
    uint8_t coef[4][2][2][6][6][3];
    uint8_t skip[3];
    uint8_t inter_mode[7][3];
    uint8_t interp_filter[4][2];
    uint8_t is_inter[4];
    uint8_t comp_mode[5];
    uint8_t single_ref[5][2];
    uint8_t comp_ref[5];
    uint8_t y_mode[4][9];
    uint8_t uv_mode[10][9];
    uint8_t partition[16][3];
    struct vdec_vp9_mv_probs mv;
};

struct vdec_vp9_frame_hdr {
    uint8_t profile;
    uint8_t show_existing_frame;
    uint8_t frame_to_show_map_idx;
    uint8_t frame_type;
    uint8_t show_frame;
    uint8_t error_resilient_mode;
    uint8_t intra_only;
    uint8_t reset_frame_context;
    uint8_t color_space;
    uint8_t color_range;
    uint8_t refresh_frame_flags;
    uint8_t ref_frame_idx[VDEC_VP9_REFS_PER_FRAME];
    uint8_t ref_frame_sign_bias[4];
    uint8_t allow_high_precision_mv;
    uint8_t interp_filter;
    uint8_t refresh_frame_context;
    uint8_t frame_parallel_decoding_mode;
    uint8_t frame_context_idx;
    uint8_t base_q_idx;
    int8_t delta_q_y_dc;
    int8_t delta_q_uv_dc;
    int8_t delta_q_uv_ac;
    uint8_t lossless;
    uint8_t tile_cols_log2;
    uint8_t tile_rows_log2;
    uint8_t tx_mode;
    uint8_t comp_pred_mode;
    uint8_t comp_fixed_ref;
    uint8_t comp_var_ref[2];
    uint32_t width;
    uint32_t height;
    uint32_t render_width;
    uint32_t render_height;
    uint32_t uncompressed_hdr_size;
    uint32_t compressed_hdr_size;
    uint16_t dequant_y_dc[VDEC_VP9_MAX_SEGMENTS];
    uint16_t dequant_y_ac[VDEC_VP9_MAX_SEGMENTS];
    uint16_t dequant_uv_dc[VDEC_VP9_MAX_SEGMENTS];
    uint16_t dequant_uv_ac[VDEC_VP9_MAX_SEGMENTS];
};

struct vdec_vp9_tile_desc {
    uint32_t offset;
    uint32_t size;
    uint32_t sb_w;
    uint32_t sb_h;
    uint32_t mi_row_start;
    uint32_t mi_row_end;
    uint32_t mi_col_start;
    uint32_t mi_col_end;
};

int vdec_vp9_split_superframe(const uint8_t *data, size_t len,
                              struct vdec_vp9_superframe *out);

void vdec_vp9_default_frame_ctx(struct vdec_vp9_frame_ctx *fc);
void vdec_vp9_reset_lf_state(struct vdec_vp9_lf_state *lf);
void vdec_vp9_reset_seg_state(struct vdec_vp9_seg_state *seg);

int vdec_vp9_parse_uncompressed(const uint8_t *data, size_t len,
                                const uint32_t ref_w[VDEC_VP9_NUM_REF_FRAMES],
                                const uint32_t ref_h[VDEC_VP9_NUM_REF_FRAMES],
                                struct vdec_vp9_lf_state *lf,
                                struct vdec_vp9_seg_state *seg,
                                struct vdec_vp9_frame_hdr *hdr);

int vdec_vp9_parse_compressed(const uint8_t *data, size_t len,
                              struct vdec_vp9_frame_hdr *hdr,
                              struct vdec_vp9_frame_ctx *fc);

int vdec_vp9_parse_tiles(const uint8_t *frame_data, size_t frame_len,
                         const struct vdec_vp9_frame_hdr *hdr,
                         struct vdec_vp9_tile_desc *out_tiles,
                         uint32_t max_tiles,
                         uint32_t *out_active_rows,
                         uint32_t *out_total_active_tiles);

void vdec_vp9_pack_prob_sram(const struct vdec_vp9_frame_ctx *fc,
                             uint32_t sram0_coef[VDEC_VP9_PROB_SRAM0_COEF_WORDS],
                             uint32_t sram1_coef[VDEC_VP9_PROB_SRAM1_COEF_WORDS],
                             uint32_t sram0_mode[VDEC_VP9_PROB_SRAM0_MODE_WORDS],
                             uint32_t sram1_mode[VDEC_VP9_PROB_SRAM1_MODE_WORDS]);

void vdec_vp9_adapt_probs_from_count_table(const struct vdec_vp9_frame_ctx *pre_fc,
                                           struct vdec_vp9_frame_ctx *dst_fc,
                                           const uint8_t count_tbl[VDEC_VP9_COUNT_TBL_SIZE],
                                           const struct vdec_vp9_frame_hdr *hdr,
                                           bool prev_frame_key);

#ifdef __cplusplus
}
#endif

#endif
