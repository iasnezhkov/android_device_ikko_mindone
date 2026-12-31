/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (C) 2026 iKKO MindOne Open VCU Project */

#ifndef VCU_OPEN_VENC_BITSTREAM_H
#define VCU_OPEN_VENC_BITSTREAM_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

enum venc_bs_h264_profile {
    VENC_H264_PROFILE_BASELINE = 66,
    VENC_H264_PROFILE_MAIN = 77,
    VENC_H264_PROFILE_HIGH = 100
};

struct venc_bs_vui_params {
    bool present;
    bool color_present;
    uint8_t color_primaries;
    uint8_t transfer_characteristics;
    uint8_t matrix_coeffs;
    bool full_range;
    bool timing_present;
    uint32_t fps_num;
    uint32_t fps_den;
};

struct venc_h264_hdr_params {
    uint32_t width;
    uint32_t height;
    uint8_t profile_idc;
    uint8_t level_idc;
    bool constrained_baseline;
    bool constrained_high;
    bool cabac;
    bool transform_8x8;
    uint8_t max_num_ref_frames;
    uint8_t log2_max_frame_num_minus4;
    uint8_t log2_max_pic_order_cnt_lsb_minus4;
    int8_t init_qp_minus26;
    int8_t chroma_qp_index_offset;
    bool deblocking_filter_control_present;
    struct venc_bs_vui_params vui;
};

struct venc_hevc_hdr_params {
    uint32_t width;
    uint32_t height;
    uint8_t profile_idc;
    uint8_t tier_flag;
    uint8_t level_idc;
    uint8_t max_num_reorder_pics;
    uint8_t max_dec_pic_buffering_minus1;
    uint8_t log2_min_luma_coding_block_size_minus3;
    uint8_t log2_diff_max_min_luma_coding_block_size;
    uint8_t log2_min_transform_block_size_minus2;
    uint8_t log2_diff_max_min_transform_block_size;
    uint8_t max_transform_hierarchy_depth_inter;
    uint8_t max_transform_hierarchy_depth_intra;
    bool amp_enabled;
    bool sao_enabled;
    bool pcm_enabled;
    bool temporal_mvp_enabled;
    bool strong_intra_smoothing_enabled;
    int8_t init_qp_minus26;
    int8_t cb_qp_offset;
    int8_t cr_qp_offset;
    bool cu_qp_delta_enabled;
    struct venc_bs_vui_params vui;
};

uint8_t venc_h264_compute_level_idc(uint32_t width, uint32_t height, uint32_t fps);
uint8_t venc_hevc_compute_level_idc(uint32_t width, uint32_t height, uint32_t fps);

int venc_bs_write_h264_sps(const struct venc_h264_hdr_params *p,
                           uint8_t *out, size_t cap, size_t *out_len);
int venc_bs_write_h264_pps(const struct venc_h264_hdr_params *p,
                           uint8_t *out, size_t cap, size_t *out_len);
int venc_bs_write_h264_headers(const struct venc_h264_hdr_params *p,
                               uint8_t *out, size_t cap, size_t *out_len);

int venc_bs_write_hevc_vps(const struct venc_hevc_hdr_params *p,
                           uint8_t *out, size_t cap, size_t *out_len);
int venc_bs_write_hevc_sps(const struct venc_hevc_hdr_params *p,
                           uint8_t *out, size_t cap, size_t *out_len);
int venc_bs_write_hevc_pps(const struct venc_hevc_hdr_params *p,
                           uint8_t *out, size_t cap, size_t *out_len);
int venc_bs_write_hevc_headers(const struct venc_hevc_hdr_params *p,
                               uint8_t *out, size_t cap, size_t *out_len);

#ifdef __cplusplus
}
#endif

#endif
