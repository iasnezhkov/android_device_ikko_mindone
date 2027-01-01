/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (C) 2026 iKKO MindOne Open VCU Project */

#ifndef VCU_OPEN_VDEC_H264_PARSE_H
#define VCU_OPEN_VDEC_H264_PARSE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "vcu_uapi.h"

#ifdef __cplusplus
extern "C" {
#endif

#define VDEC_H264_MAX_SPS 32U
#define VDEC_H264_MAX_PPS 256U
#define VDEC_H264_MAX_NALS 64U
#define VDEC_H264_MAX_MMCO 64U
#define VDEC_H264_MAX_RPLM 32U
#define VDEC_H264_MAX_REF_LIST 32U
#define VDEC_H264_MAX_DPB_SLOTS 20U

enum vdec_h264_nal_type {
    VDEC_H264_NAL_SLICE = 1,
    VDEC_H264_NAL_DPA = 2,
    VDEC_H264_NAL_DPB = 3,
    VDEC_H264_NAL_DPC = 4,
    VDEC_H264_NAL_IDR_SLICE = 5,
    VDEC_H264_NAL_SEI = 6,
    VDEC_H264_NAL_SPS = 7,
    VDEC_H264_NAL_PPS = 8,
    VDEC_H264_NAL_AUD = 9,
    VDEC_H264_NAL_END_SEQ = 10,
    VDEC_H264_NAL_END_STREAM = 11,
    VDEC_H264_NAL_FILLER = 12,
    VDEC_H264_NAL_SPS_EXT = 13
};

struct vdec_h264_nal {
    uint32_t sc_offset;
    uint32_t nal_offset;
    uint32_t nal_size;
    uint8_t nal_ref_idc;
    uint8_t nal_unit_type;
};

struct vdec_h264_br {
    const uint8_t *data;
    size_t size;
    size_t bit_pos;
    bool error;
};

struct vdec_h264_sps {
    bool valid;
    uint8_t profile_idc;
    uint8_t constraint_flags;
    uint8_t level_idc;
    uint8_t sps_id;
    uint8_t chroma_format_idc;
    uint8_t separate_colour_plane_flag;
    uint8_t bit_depth_luma_minus8;
    uint8_t bit_depth_chroma_minus8;
    uint8_t qpprime_y_zero_transform_bypass_flag;
    uint8_t seq_scaling_matrix_present_flag;
    uint8_t seq_scaling_list_present_flag[8];
    uint8_t scaling_list_4x4[6][16];
    uint8_t scaling_list_8x8[2][64];
    uint8_t log2_max_frame_num_minus4;
    uint8_t pic_order_cnt_type;
    uint8_t log2_max_pic_order_cnt_lsb_minus4;
    uint8_t delta_pic_order_always_zero_flag;
    int32_t offset_for_non_ref_pic;
    int32_t offset_for_top_to_bottom_field;
    uint8_t num_ref_frames_in_pic_order_cnt_cycle;
    int32_t offset_for_ref_frame[256];
    uint8_t max_num_ref_frames;
    uint8_t gaps_in_frame_num_value_allowed_flag;
    uint32_t pic_width_in_mbs_minus1;
    uint32_t pic_height_in_map_units_minus1;
    uint8_t frame_mbs_only_flag;
    uint8_t mb_adaptive_frame_field_flag;
    uint8_t direct_8x8_inference_flag;
    uint8_t frame_cropping_flag;
    uint32_t crop_left;
    uint32_t crop_right;
    uint32_t crop_top;
    uint32_t crop_bottom;
    uint8_t vui_present;
    uint8_t video_full_range_flag;
    uint8_t colour_description_present_flag;
    uint8_t colour_primaries;
    uint8_t transfer_characteristics;
    uint8_t matrix_coefficients;
    uint8_t timing_info_present_flag;
    uint32_t num_units_in_tick;
    uint32_t time_scale;
    uint8_t fixed_frame_rate_flag;
    uint8_t bitstream_restriction_flag;
    uint32_t max_num_reorder_frames;
    uint32_t max_dec_frame_buffering;
};

struct vdec_h264_pps {
    bool valid;
    uint8_t pps_id;
    uint8_t sps_id;
    uint8_t entropy_coding_mode_flag;
    uint8_t bottom_field_pic_order_in_frame_present_flag;
    uint8_t num_slice_groups_minus1;
    uint8_t num_ref_idx_l0_default_active_minus1;
    uint8_t num_ref_idx_l1_default_active_minus1;
    uint8_t weighted_pred_flag;
    uint8_t weighted_bipred_idc;
    int8_t pic_init_qp_minus26;
    int8_t pic_init_qs_minus26;
    int8_t chroma_qp_index_offset;
    uint8_t deblocking_filter_control_present_flag;
    uint8_t constrained_intra_pred_flag;
    uint8_t redundant_pic_cnt_present_flag;
    uint8_t transform_8x8_mode_flag;
    uint8_t pic_scaling_matrix_present_flag;
    uint8_t pic_scaling_list_present_flag[8];
    uint8_t scaling_list_4x4[6][16];
    uint8_t scaling_list_8x8[2][64];
    int8_t second_chroma_qp_index_offset;
};

struct vdec_h264_rplm_op {
    uint8_t modification_of_pic_nums_idc;
    uint32_t value;
};

struct vdec_h264_mmco_op {
    uint8_t op;
    uint32_t arg1;
    uint32_t arg2;
};

struct vdec_h264_slice_hdr {
    uint8_t nal_ref_idc;
    uint8_t nal_unit_type;
    bool is_idr;
    uint32_t first_mb_in_slice;
    uint8_t slice_type_raw;
    uint8_t slice_type;
    uint8_t pps_id;
    uint8_t colour_plane_id;
    uint32_t frame_num;
    uint8_t field_pic_flag;
    uint8_t bottom_field_flag;
    uint32_t idr_pic_id;
    uint32_t pic_order_cnt_lsb;
    int32_t delta_pic_order_cnt_bottom;
    int32_t delta_pic_order_cnt[2];
    uint32_t redundant_pic_cnt;
    uint8_t direct_spatial_mv_pred_flag;
    uint8_t num_ref_idx_active_override_flag;
    uint8_t num_ref_idx_l0_active_minus1;
    uint8_t num_ref_idx_l1_active_minus1;
    uint8_t rplm_l0_flag;
    uint32_t rplm_l0_count;
    struct vdec_h264_rplm_op rplm_l0[VDEC_H264_MAX_RPLM];
    uint8_t rplm_l1_flag;
    uint32_t rplm_l1_count;
    struct vdec_h264_rplm_op rplm_l1[VDEC_H264_MAX_RPLM];
    uint8_t no_output_of_prior_pics_flag;
    uint8_t long_term_reference_flag;
    uint8_t adaptive_ref_pic_marking_mode_flag;
    uint32_t mmco_count;
    struct vdec_h264_mmco_op mmco[VDEC_H264_MAX_MMCO];
    uint8_t cabac_init_idc;
    int32_t slice_qp_delta;
    uint8_t sp_for_switch_flag;
    int32_t slice_qs_delta;
    uint8_t disable_deblocking_filter_idc;
    int32_t slice_alpha_c0_offset_div2;
    int32_t slice_beta_offset_div2;
};

struct vdec_h264_dpb_slot {
    bool in_use;
    bool is_short_term;
    bool is_long_term;
    bool needed_for_output;
    bool is_idr;
    uint32_t frame_num;
    int32_t frame_num_wrap;
    int32_t pic_num;
    uint32_t long_term_frame_idx;
    uint32_t long_term_pic_num;
    int32_t top_poc;
    int32_t bot_poc;
    int32_t frame_poc;
    uint32_t mv_idx;
    uint64_t fb_va;
    uint64_t y_dma;
    uint64_t c_dma;
    uint64_t timestamp;
    uint16_t frame_type;
};

struct vdec_h264_ref_entry {
    uint32_t dpb_idx;
    uint32_t mv_idx;
    uint32_t pic_num;
    int32_t top_poc;
    int32_t bot_poc;
    uint64_t y_dma;
    uint64_t c_dma;
    bool is_long_term;
};

struct vdec_h264_ref_lists {
    struct vdec_h264_ref_entry p_l0[VDEC_H264_MAX_REF_LIST];
    uint32_t p_l0_cnt;
    struct vdec_h264_ref_entry b_l0[VDEC_H264_MAX_REF_LIST];
    uint32_t b_l0_cnt;
    struct vdec_h264_ref_entry b_l1[VDEC_H264_MAX_REF_LIST];
    uint32_t b_l1_cnt;
};

struct vdec_h264_dpb_output {
    uint64_t fb_va;
    uint64_t timestamp;
    uint16_t frame_type;
    uint32_t flags;
};

struct vdec_h264_dpb {
    struct vdec_h264_dpb_slot slots[VDEC_H264_MAX_DPB_SLOTS];
    uint32_t max_dpb_frames;
    uint32_t max_num_reorder_frames;
    int32_t max_long_term_frame_idx;
    int32_t prev_poc_msb;
    uint32_t prev_poc_lsb;
    uint32_t prev_frame_num;
    uint32_t prev_frame_num_offset;
    bool prev_has_mmco5;
    bool has_prev;
};

void vdec_h264_br_init(struct vdec_h264_br *br, const uint8_t *data, size_t size);
uint32_t vdec_h264_br_u(struct vdec_h264_br *br, uint32_t n);
uint32_t vdec_h264_br_u1(struct vdec_h264_br *br);
uint32_t vdec_h264_br_ue(struct vdec_h264_br *br);
int32_t vdec_h264_br_se(struct vdec_h264_br *br);
bool vdec_h264_br_more_rbsp_data(const struct vdec_h264_br *br);

uint32_t vdec_h264_scan_nals(const uint8_t *data, size_t size,
                             struct vdec_h264_nal *out, uint32_t max_nals);
size_t vdec_h264_unescape_rbsp(const uint8_t *src, size_t src_len,
                               uint8_t *dst, size_t dst_cap);

int vdec_h264_parse_sps(const uint8_t *nal, size_t nal_size, struct vdec_h264_sps *out);
int vdec_h264_parse_pps(const uint8_t *nal, size_t nal_size,
                        const struct vdec_h264_sps sps_table[VDEC_H264_MAX_SPS],
                        struct vdec_h264_pps *out);
int vdec_h264_parse_slice_header(const uint8_t *nal, size_t nal_size,
                                 const struct vdec_h264_sps sps_table[VDEC_H264_MAX_SPS],
                                 const struct vdec_h264_pps pps_table[VDEC_H264_MAX_PPS],
                                 struct vdec_h264_slice_hdr *out);

void vdec_h264_resolve_scaling_lists(const struct vdec_h264_sps *sps,
                                     const struct vdec_h264_pps *pps,
                                     uint8_t out_4x4[6][16],
                                     uint8_t out_8x8[2][64],
                                     uint8_t out_present[8],
                                     uint8_t *out_matrix_en);

void vdec_h264_compute_stream_info(const struct vdec_h264_sps *sps,
                                   uint32_t capture_fourcc,
                                   uint32_t capture_num_planes,
                                   struct vdec_pic_info *out_pic,
                                   struct vcu_v4l2_rect *out_crop,
                                   uint32_t *out_dpb_sz,
                                   struct vcu_color_desc *out_color,
                                   struct vcu_v4l2_fract *out_tpf);

void vdec_h264_dpb_init(struct vdec_h264_dpb *dpb, uint32_t max_dpb_frames,
                        uint32_t max_reorder_frames);
void vdec_h264_dpb_calc_poc(const struct vdec_h264_dpb *dpb,
                            const struct vdec_h264_sps *sps,
                            const struct vdec_h264_slice_hdr *sh,
                            int32_t *out_top_poc,
                            int32_t *out_bot_poc,
                            int32_t *out_frame_poc,
                            int32_t *out_poc_msb,
                            uint32_t *out_frame_num_offset);
void vdec_h264_dpb_build_ref_lists(struct vdec_h264_dpb *dpb,
                                   const struct vdec_h264_sps *sps,
                                   const struct vdec_h264_slice_hdr *sh,
                                   int32_t curr_poc,
                                   struct vdec_h264_ref_lists *out);
void vdec_h264_dpb_apply_rplm(const struct vdec_h264_dpb *dpb,
                              const struct vdec_h264_sps *sps,
                              const struct vdec_h264_slice_hdr *sh,
                              bool is_list1,
                              struct vdec_h264_ref_entry list[VDEC_H264_MAX_REF_LIST],
                              uint32_t *list_cnt);
int vdec_h264_dpb_alloc_slot(const struct vdec_h264_dpb *dpb);
void vdec_h264_dpb_commit_frame(struct vdec_h264_dpb *dpb,
                                const struct vdec_h264_sps *sps,
                                const struct vdec_h264_slice_hdr *sh,
                                int32_t slot_idx,
                                int32_t top_poc,
                                int32_t bot_poc,
                                int32_t frame_poc,
                                int32_t poc_msb,
                                uint32_t frame_num_offset,
                                uint64_t fb_va,
                                uint64_t y_dma,
                                uint64_t c_dma,
                                uint64_t timestamp,
                                struct vdec_h264_dpb_output *disp_out,
                                uint32_t *disp_cnt,
                                uint32_t disp_cap,
                                struct vdec_h264_dpb_output *free_out,
                                uint32_t *free_cnt,
                                uint32_t free_cap);
void vdec_h264_dpb_drain(struct vdec_h264_dpb *dpb,
                         bool emit_display,
                         struct vdec_h264_dpb_output *disp_out,
                         uint32_t *disp_cnt,
                         uint32_t disp_cap,
                         struct vdec_h264_dpb_output *free_out,
                         uint32_t *free_cnt,
                         uint32_t free_cap);

#ifdef __cplusplus
}
#endif

#endif
