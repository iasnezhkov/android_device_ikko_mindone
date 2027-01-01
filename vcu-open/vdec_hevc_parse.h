/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (C) 2026 iKKO MindOne Open VCU Project */

#ifndef VCU_OPEN_VDEC_HEVC_PARSE_H
#define VCU_OPEN_VDEC_HEVC_PARSE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "vcu_uapi.h"

#ifdef __cplusplus
extern "C" {
#endif

#define VDEC_HEVC_MAX_VPS 16U
#define VDEC_HEVC_MAX_SPS 16U
#define VDEC_HEVC_MAX_PPS 64U
#define VDEC_HEVC_MAX_NALS 128U
#define VDEC_HEVC_MAX_ST_RPS 64U
#define VDEC_HEVC_MAX_LT_SPS 32U
#define VDEC_HEVC_MAX_REFS 16U
#define VDEC_HEVC_MAX_DPB_SLOTS 20U
#define VDEC_HEVC_MAX_TILE_COLS 20U
#define VDEC_HEVC_MAX_TILE_ROWS 22U
#define VDEC_HEVC_MAX_SUB_LAYERS 7U
#define VDEC_HEVC_MAX_ENTRY_POINTS 256U

enum vdec_hevc_nal_type {
    VDEC_HEVC_NAL_TRAIL_N = 0,
    VDEC_HEVC_NAL_TRAIL_R = 1,
    VDEC_HEVC_NAL_TSA_N = 2,
    VDEC_HEVC_NAL_TSA_R = 3,
    VDEC_HEVC_NAL_STSA_N = 4,
    VDEC_HEVC_NAL_STSA_R = 5,
    VDEC_HEVC_NAL_RADL_N = 6,
    VDEC_HEVC_NAL_RADL_R = 7,
    VDEC_HEVC_NAL_RASL_N = 8,
    VDEC_HEVC_NAL_RASL_R = 9,
    VDEC_HEVC_NAL_BLA_W_LP = 16,
    VDEC_HEVC_NAL_BLA_W_RADL = 17,
    VDEC_HEVC_NAL_BLA_N_LP = 18,
    VDEC_HEVC_NAL_IDR_W_RADL = 19,
    VDEC_HEVC_NAL_IDR_N_LP = 20,
    VDEC_HEVC_NAL_CRA_NUT = 21,
    VDEC_HEVC_NAL_VPS = 32,
    VDEC_HEVC_NAL_SPS = 33,
    VDEC_HEVC_NAL_PPS = 34,
    VDEC_HEVC_NAL_AUD = 35,
    VDEC_HEVC_NAL_EOS = 36,
    VDEC_HEVC_NAL_EOB = 37,
    VDEC_HEVC_NAL_FD = 38,
    VDEC_HEVC_NAL_SEI_PREFIX = 39,
    VDEC_HEVC_NAL_SEI_SUFFIX = 40
};

enum vdec_hevc_slice_type {
    VDEC_HEVC_SLICE_B = 0,
    VDEC_HEVC_SLICE_P = 1,
    VDEC_HEVC_SLICE_I = 2
};

struct vdec_hevc_nal {
    uint32_t sc_offset;
    uint32_t nal_offset;
    uint32_t nal_size;
    uint8_t nal_unit_type;
    uint8_t nuh_layer_id;
    uint8_t nuh_temporal_id_plus1;
};

struct vdec_hevc_br {
    const uint8_t *data;
    size_t size;
    size_t bit_pos;
    bool error;
};

struct vdec_hevc_ptl {
    uint8_t general_profile_space;
    uint8_t general_tier_flag;
    uint8_t general_profile_idc;
    uint32_t general_profile_compatibility_flags;
    uint8_t general_progressive_source_flag;
    uint8_t general_interlaced_source_flag;
    uint8_t general_non_packed_constraint_flag;
    uint8_t general_frame_only_constraint_flag;
    uint8_t general_level_idc;
};

struct vdec_hevc_scaling_list {
    uint8_t sl_4x4[6][16];
    uint8_t sl_8x8[6][64];
    uint8_t sl_16x16[6][64];
    uint8_t sl_32x32[2][64];
    uint8_t dc_16x16[6];
    uint8_t dc_32x32[2];
};

struct vdec_hevc_st_rps {
    uint8_t num_negative_pics;
    uint8_t num_positive_pics;
    uint8_t num_delta_pocs;
    uint8_t num_delta_pocs_ref_rps;
    uint8_t inter_ref_pic_set_prediction_flag;
    uint32_t delta_idx_minus1;
    uint8_t delta_rps_sign;
    uint32_t abs_delta_rps_minus1;
    uint8_t raw_used_by_curr[VDEC_HEVC_MAX_REFS + 1U];
    uint8_t raw_use_delta[VDEC_HEVC_MAX_REFS + 1U];
    int32_t delta_poc_s0[VDEC_HEVC_MAX_REFS];
    uint8_t used_by_curr_pic_s0[VDEC_HEVC_MAX_REFS];
    int32_t delta_poc_s1[VDEC_HEVC_MAX_REFS];
    uint8_t used_by_curr_pic_s1[VDEC_HEVC_MAX_REFS];
};

struct vdec_hevc_vps {
    bool valid;
    uint8_t vps_id;
    uint8_t vps_max_layers_minus1;
    uint8_t vps_max_sub_layers_minus1;
    uint8_t vps_temporal_id_nesting_flag;
    struct vdec_hevc_ptl ptl;
    uint8_t vps_sub_layer_ordering_info_present_flag;
    uint32_t vps_max_dec_pic_buffering_minus1[VDEC_HEVC_MAX_SUB_LAYERS];
    uint32_t vps_max_num_reorder_pics[VDEC_HEVC_MAX_SUB_LAYERS];
    uint32_t vps_max_latency_increase_plus1[VDEC_HEVC_MAX_SUB_LAYERS];
    uint8_t vps_timing_info_present_flag;
    uint32_t vps_num_units_in_tick;
    uint32_t vps_time_scale;
};

struct vdec_hevc_sps {
    bool valid;
    uint8_t vps_id;
    uint8_t sps_id;
    uint8_t sps_max_sub_layers_minus1;
    uint8_t sps_temporal_id_nesting_flag;
    struct vdec_hevc_ptl ptl;
    uint8_t chroma_format_idc;
    uint8_t separate_colour_plane_flag;
    uint32_t pic_width_in_luma_samples;
    uint32_t pic_height_in_luma_samples;
    uint8_t conformance_window_flag;
    uint32_t conf_win_left_offset;
    uint32_t conf_win_right_offset;
    uint32_t conf_win_top_offset;
    uint32_t conf_win_bottom_offset;
    uint8_t bit_depth_luma_minus8;
    uint8_t bit_depth_chroma_minus8;
    uint8_t log2_max_pic_order_cnt_lsb_minus4;
    uint8_t sps_sub_layer_ordering_info_present_flag;
    uint32_t sps_max_dec_pic_buffering_minus1[VDEC_HEVC_MAX_SUB_LAYERS];
    uint32_t sps_max_num_reorder_pics[VDEC_HEVC_MAX_SUB_LAYERS];
    uint32_t sps_max_latency_increase_plus1[VDEC_HEVC_MAX_SUB_LAYERS];
    uint8_t log2_min_luma_coding_block_size_minus3;
    uint8_t log2_diff_max_min_luma_coding_block_size;
    uint8_t log2_min_luma_transform_block_size_minus2;
    uint8_t log2_diff_max_min_luma_transform_block_size;
    uint8_t max_transform_hierarchy_depth_inter;
    uint8_t max_transform_hierarchy_depth_intra;
    uint8_t scaling_list_enabled_flag;
    uint8_t sps_scaling_list_data_present_flag;
    struct vdec_hevc_scaling_list scaling_list;
    uint8_t amp_enabled_flag;
    uint8_t sample_adaptive_offset_enabled_flag;
    uint8_t pcm_enabled_flag;
    uint8_t pcm_sample_bit_depth_luma_minus1;
    uint8_t pcm_sample_bit_depth_chroma_minus1;
    uint8_t log2_min_pcm_luma_coding_block_size_minus3;
    uint8_t log2_diff_max_min_pcm_luma_coding_block_size;
    uint8_t log2_min_pcm_cb;
    uint8_t log2_max_pcm_cb;
    uint8_t pcm_loop_filter_disabled_flag;
    uint8_t num_short_term_ref_pic_sets;
    struct vdec_hevc_st_rps st_rps[VDEC_HEVC_MAX_ST_RPS];
    uint8_t long_term_ref_pics_present_flag;
    uint8_t num_long_term_ref_pics_sps;
    uint32_t lt_ref_pic_poc_lsb_sps[VDEC_HEVC_MAX_LT_SPS];
    uint8_t used_by_curr_pic_lt_sps_flag[VDEC_HEVC_MAX_LT_SPS];
    uint8_t sps_temporal_mvp_enabled_flag;
    uint8_t strong_intra_smoothing_enabled_flag;
    uint8_t vui_parameters_present_flag;
    uint8_t video_full_range_flag;
    uint8_t colour_description_present_flag;
    uint8_t colour_primaries;
    uint8_t transfer_characteristics;
    uint8_t matrix_coeffs;
    uint8_t vui_timing_info_present_flag;
    uint32_t vui_num_units_in_tick;
    uint32_t vui_time_scale;
    uint32_t ctb_log2_size_y;
    uint32_t ctb_size_y;
    uint32_t pic_width_in_ctbs_y;
    uint32_t pic_height_in_ctbs_y;
};

struct vdec_hevc_pps {
    bool valid;
    uint8_t pps_id;
    uint8_t sps_id;
    uint8_t dependent_slice_segments_enabled_flag;
    uint8_t output_flag_present_flag;
    uint8_t num_extra_slice_header_bits;
    uint8_t sign_data_hiding_enabled_flag;
    uint8_t cabac_init_present_flag;
    uint8_t num_ref_idx_l0_default_active_minus1;
    uint8_t num_ref_idx_l1_default_active_minus1;
    int8_t init_qp_minus26;
    uint8_t constrained_intra_pred_flag;
    uint8_t transform_skip_enabled_flag;
    uint8_t cu_qp_delta_enabled_flag;
    uint8_t diff_cu_qp_delta_depth;
    int8_t pps_cb_qp_offset;
    int8_t pps_cr_qp_offset;
    uint8_t pps_slice_chroma_qp_offsets_present_flag;
    uint8_t weighted_pred_flag;
    uint8_t weighted_bipred_flag;
    uint8_t transquant_bypass_enabled_flag;
    uint8_t tiles_enabled_flag;
    uint8_t entropy_coding_sync_enabled_flag;
    uint8_t num_tile_columns_minus1;
    uint8_t num_tile_rows_minus1;
    uint8_t uniform_spacing_flag;
    uint16_t column_width_minus1[VDEC_HEVC_MAX_TILE_COLS];
    uint16_t row_height_minus1[VDEC_HEVC_MAX_TILE_ROWS];
    uint8_t loop_filter_across_tiles_enabled_flag;
    uint8_t pps_loop_filter_across_slices_enabled_flag;
    uint8_t deblocking_filter_control_present_flag;
    uint8_t deblocking_filter_override_enabled_flag;
    uint8_t pps_deblocking_filter_disabled_flag;
    int8_t pps_beta_offset_div2;
    int8_t pps_tc_offset_div2;
    uint8_t pps_scaling_list_data_present_flag;
    struct vdec_hevc_scaling_list scaling_list;
    uint8_t lists_modification_present_flag;
    uint8_t log2_parallel_merge_level_minus2;
    uint8_t slice_segment_header_extension_present_flag;
};

struct vdec_hevc_lt_entry {
    uint8_t from_sps;
    uint8_t lt_idx_sps;
    uint32_t poc_lsb_lt;
    uint8_t used_by_curr_pic_lt;
    uint8_t delta_poc_msb_present_flag;
    uint32_t delta_poc_msb_cycle_lt;
};

struct vdec_hevc_slice_hdr {
    uint8_t nal_unit_type;
    uint8_t nuh_temporal_id_plus1;
    bool is_irap;
    bool is_idr;
    bool is_bla;
    bool is_cra;
    bool is_rasl;
    bool is_radl;
    uint8_t first_slice_segment_in_pic_flag;
    uint8_t no_output_of_prior_pics_flag;
    uint8_t pps_id;
    uint8_t dependent_slice_segment_flag;
    uint32_t slice_segment_address;
    uint8_t slice_type;
    uint8_t pic_output_flag;
    uint8_t colour_plane_id;
    uint32_t slice_pic_order_cnt_lsb;
    uint8_t short_term_ref_pic_set_sps_flag;
    uint8_t short_term_ref_pic_set_idx;
    struct vdec_hevc_st_rps st_rps;
    uint8_t num_long_term_sps;
    uint8_t num_long_term_pics;
    struct vdec_hevc_lt_entry lt_entries[VDEC_HEVC_MAX_REFS];
    uint8_t slice_temporal_mvp_enabled_flag;
    uint8_t slice_sao_luma_flag;
    uint8_t slice_sao_chroma_flag;
    uint8_t num_ref_idx_active_override_flag;
    uint8_t num_ref_idx_l0_active_minus1;
    uint8_t num_ref_idx_l1_active_minus1;
    uint8_t ref_pic_list_modification_flag_l0;
    uint8_t list_entry_l0[VDEC_HEVC_MAX_REFS];
    uint8_t ref_pic_list_modification_flag_l1;
    uint8_t list_entry_l1[VDEC_HEVC_MAX_REFS];
    uint8_t mvd_l1_zero_flag;
    uint8_t cabac_init_flag;
    uint8_t collocated_from_l0_flag;
    uint8_t collocated_ref_idx;
    bool has_pred_weight_table;
    uint8_t five_minus_max_num_merge_cand;
    int32_t slice_qp_delta;
    int32_t slice_cb_qp_offset;
    int32_t slice_cr_qp_offset;
    uint8_t deblocking_filter_override_flag;
    uint8_t slice_deblocking_filter_disabled_flag;
    int8_t slice_beta_offset_div2;
    int8_t slice_tc_offset_div2;
    uint8_t slice_loop_filter_across_slices_enabled_flag;
    uint32_t num_entry_point_offsets;
    uint8_t offset_len_minus1;
    uint32_t slice_segment_header_extension_length;
    uint32_t num_pic_total_curr;
    size_t rbsp_header_bits;
    size_t rbsp_data_byte_offset;
};

struct vdec_hevc_dpb_slot {
    bool in_use;
    bool is_short_term;
    bool is_long_term;
    bool needed_for_output;
    int32_t poc;
    uint32_t poc_lsb;
    uint32_t mv_idx;
    uint64_t fb_va;
    uint64_t y_dma;
    uint64_t c_dma;
    uint64_t timestamp;
    uint16_t frame_type;
};

struct vdec_hevc_ref_entry {
    uint32_t dpb_idx;
    uint32_t mv_idx;
    int32_t poc;
    uint64_t y_dma;
    uint64_t c_dma;
    bool is_long_term;
};

struct vdec_hevc_ref_lists {
    struct vdec_hevc_ref_entry temp_l0[VDEC_HEVC_MAX_REFS];
    uint32_t temp_l0_cnt;
    struct vdec_hevc_ref_entry temp_l1[VDEC_HEVC_MAX_REFS];
    uint32_t temp_l1_cnt;
    struct vdec_hevc_ref_entry l0[VDEC_HEVC_MAX_REFS];
    uint32_t l0_cnt;
    struct vdec_hevc_ref_entry l1[VDEC_HEVC_MAX_REFS];
    uint32_t l1_cnt;
    uint32_t active_dpb_ids[VDEC_HEVC_MAX_REFS];
    uint32_t active_dpb_cnt;
    uint32_t num_pic_total_curr;
    bool no_backward_pred_flag;
    uint32_t closest_l0_idx;
};

struct vdec_hevc_dpb_output {
    uint64_t fb_va;
    uint64_t timestamp;
    uint16_t frame_type;
    uint32_t flags;
};

struct vdec_hevc_dpb {
    struct vdec_hevc_dpb_slot slots[VDEC_HEVC_MAX_DPB_SLOTS];
    uint32_t max_dpb_frames;
    uint32_t max_num_reorder_pics;
    int32_t prev_tid0_poc_msb;
    uint32_t prev_tid0_poc_lsb;
    bool has_prev_tid0;
    bool no_rasl_output_flag;
    bool first_pic_seen;
};

bool vdec_hevc_nal_is_vcl(uint8_t nal_type);
bool vdec_hevc_nal_is_irap(uint8_t nal_type);
bool vdec_hevc_nal_is_idr(uint8_t nal_type);
bool vdec_hevc_nal_is_bla(uint8_t nal_type);
bool vdec_hevc_nal_is_cra(uint8_t nal_type);
bool vdec_hevc_nal_is_rasl(uint8_t nal_type);
bool vdec_hevc_nal_is_radl(uint8_t nal_type);

void vdec_hevc_br_init(struct vdec_hevc_br *br, const uint8_t *data, size_t size);
uint32_t vdec_hevc_br_u1(struct vdec_hevc_br *br);
uint32_t vdec_hevc_br_u(struct vdec_hevc_br *br, uint32_t n);
uint32_t vdec_hevc_br_ue(struct vdec_hevc_br *br);
int32_t vdec_hevc_br_se(struct vdec_hevc_br *br);
bool vdec_hevc_br_more_rbsp_data(const struct vdec_hevc_br *br);

uint32_t vdec_hevc_scan_nals(const uint8_t *data, size_t size,
                             struct vdec_hevc_nal *out, uint32_t max_nals);
size_t vdec_hevc_unescape_rbsp(const uint8_t *src, size_t src_len,
                               uint8_t *dst, size_t dst_cap);

void vdec_hevc_init_default_scaling_list(struct vdec_hevc_scaling_list *sl);
void vdec_hevc_resolve_scaling_list(const struct vdec_hevc_sps *sps,
                                    const struct vdec_hevc_pps *pps,
                                    struct vdec_hevc_scaling_list *out);

int vdec_hevc_parse_vps(const uint8_t *nal, size_t nal_size, struct vdec_hevc_vps *out);
int vdec_hevc_parse_sps(const uint8_t *nal, size_t nal_size, struct vdec_hevc_sps *out);
int vdec_hevc_parse_pps(const uint8_t *nal, size_t nal_size,
                        const struct vdec_hevc_sps sps_table[VDEC_HEVC_MAX_SPS],
                        struct vdec_hevc_pps *out);
int vdec_hevc_parse_slice_header(const uint8_t *nal, size_t nal_size,
                                 const struct vdec_hevc_sps sps_table[VDEC_HEVC_MAX_SPS],
                                 const struct vdec_hevc_pps pps_table[VDEC_HEVC_MAX_PPS],
                                 struct vdec_hevc_slice_hdr *out);

void vdec_hevc_compute_stream_info(const struct vdec_hevc_sps *sps,
                                   uint32_t capture_fourcc,
                                   uint32_t capture_num_planes,
                                   struct vdec_pic_info *out_pic,
                                   struct vcu_v4l2_rect *out_crop,
                                   uint32_t *out_dpb_sz,
                                   struct vcu_color_desc *out_color,
                                   struct vcu_v4l2_fract *out_tpf);

void vdec_hevc_compute_tile_edges(const struct vdec_hevc_sps *sps,
                                  const struct vdec_hevc_pps *pps,
                                  uint32_t col_mask[17],
                                  uint32_t row_mask[17]);

void vdec_hevc_dpb_init(struct vdec_hevc_dpb *dpb, uint32_t max_dpb_frames,
                        uint32_t max_reorder_pics);
int32_t vdec_hevc_dpb_calc_poc(const struct vdec_hevc_dpb *dpb,
                               const struct vdec_hevc_sps *sps,
                               const struct vdec_hevc_slice_hdr *sh,
                               int32_t *out_poc_msb);
void vdec_hevc_dpb_apply_rps_and_build_refs(struct vdec_hevc_dpb *dpb,
                                            const struct vdec_hevc_sps *sps,
                                            const struct vdec_hevc_slice_hdr *sh,
                                            int32_t curr_poc,
                                            struct vdec_hevc_ref_lists *out_refs,
                                            struct vdec_hevc_dpb_output *disp_out,
                                            uint32_t *disp_cnt,
                                            uint32_t disp_cap,
                                            struct vdec_hevc_dpb_output *free_out,
                                            uint32_t *free_cnt,
                                            uint32_t free_cap);
int vdec_hevc_dpb_alloc_slot(const struct vdec_hevc_dpb *dpb);
void vdec_hevc_dpb_commit_frame(struct vdec_hevc_dpb *dpb,
                                const struct vdec_hevc_sps *sps,
                                const struct vdec_hevc_slice_hdr *sh,
                                int32_t slot_idx,
                                int32_t curr_poc,
                                int32_t poc_msb,
                                uint64_t fb_va,
                                uint64_t y_dma,
                                uint64_t c_dma,
                                uint64_t timestamp,
                                struct vdec_hevc_dpb_output *disp_out,
                                uint32_t *disp_cnt,
                                uint32_t disp_cap,
                                struct vdec_hevc_dpb_output *free_out,
                                uint32_t *free_cnt,
                                uint32_t free_cap);
void vdec_hevc_dpb_drain(struct vdec_hevc_dpb *dpb,
                         bool emit_display,
                         struct vdec_hevc_dpb_output *disp_out,
                         uint32_t *disp_cnt,
                         uint32_t disp_cap,
                         struct vdec_hevc_dpb_output *free_out,
                         uint32_t *free_cnt,
                         uint32_t free_cap);

#ifdef __cplusplus
}
#endif

#endif
