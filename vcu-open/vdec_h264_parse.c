/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (C) 2026 iKKO MindOne Open VCU Project */

#include "vdec_h264_parse.h"

#include <errno.h>
#include <limits.h>
#include <stdlib.h>
#include <string.h>

static const uint8_t k_zz_scan4[16] = {
    0,  1,  4,  8,
    5,  2,  3,  6,
    9, 12, 13, 10,
    7, 11, 14, 15
};

static const uint8_t k_zz_scan8[64] = {
     0,  1,  8, 16,  9,  2,  3, 10,
    17, 24, 32, 25, 18, 11,  4,  5,
    12, 19, 26, 33, 40, 48, 41, 34,
    27, 20, 13,  6,  7, 14, 21, 28,
    35, 42, 49, 56, 57, 50, 43, 36,
    29, 22, 15, 23, 30, 37, 44, 51,
    58, 59, 52, 45, 38, 31, 39, 46,
    53, 60, 61, 54, 47, 55, 62, 63
};

static const uint8_t k_default_4x4_intra[16] = {
     6, 13, 20, 28,
    13, 20, 28, 32,
    20, 28, 32, 37,
    28, 32, 37, 42
};

static const uint8_t k_default_4x4_inter[16] = {
    10, 14, 20, 24,
    14, 20, 24, 27,
    20, 24, 27, 30,
    24, 27, 30, 34
};

static const uint8_t k_default_8x8_intra[64] = {
     6, 10, 13, 16, 18, 23, 25, 27,
    10, 11, 16, 18, 23, 25, 27, 29,
    13, 16, 18, 23, 25, 27, 29, 31,
    16, 18, 23, 25, 27, 29, 31, 33,
    18, 23, 25, 27, 29, 31, 33, 36,
    23, 25, 27, 29, 31, 33, 36, 38,
    25, 27, 29, 31, 33, 36, 38, 40,
    27, 29, 31, 33, 36, 38, 40, 42
};

static const uint8_t k_default_8x8_inter[64] = {
     9, 13, 15, 17, 19, 21, 22, 24,
    13, 13, 17, 19, 21, 22, 24, 25,
    15, 17, 19, 21, 22, 24, 25, 27,
    17, 19, 21, 22, 24, 25, 27, 28,
    19, 21, 22, 24, 25, 27, 28, 30,
    21, 22, 24, 25, 27, 28, 30, 32,
    22, 24, 25, 27, 28, 30, 32, 33,
    24, 25, 27, 28, 30, 32, 33, 35
};

static const uint8_t k_flat_4x4[16] = {
    16, 16, 16, 16, 16, 16, 16, 16,
    16, 16, 16, 16, 16, 16, 16, 16
};

static const uint8_t k_flat_8x8[64] = {
    16, 16, 16, 16, 16, 16, 16, 16,
    16, 16, 16, 16, 16, 16, 16, 16,
    16, 16, 16, 16, 16, 16, 16, 16,
    16, 16, 16, 16, 16, 16, 16, 16,
    16, 16, 16, 16, 16, 16, 16, 16,
    16, 16, 16, 16, 16, 16, 16, 16,
    16, 16, 16, 16, 16, 16, 16, 16,
    16, 16, 16, 16, 16, 16, 16, 16
};

void vdec_h264_br_init(struct vdec_h264_br *br, const uint8_t *data, size_t size) {
    if (!br) {
        return;
    }
    br->data = data;
    br->size = size;
    br->bit_pos = 0U;
    br->error = (data == NULL && size > 0U);
}

uint32_t vdec_h264_br_u1(struct vdec_h264_br *br) {
    size_t byte_idx;
    uint32_t shift;
    uint32_t bit;

    if (!br || br->error || br->bit_pos >= br->size * 8U) {
        if (br) {
            br->error = true;
        }
        return 0U;
    }
    byte_idx = br->bit_pos >> 3;
    shift = 7U - (uint32_t)(br->bit_pos & 7U);
    bit = ((uint32_t)br->data[byte_idx] >> shift) & 1U;
    br->bit_pos++;
    return bit;
}

uint32_t vdec_h264_br_u(struct vdec_h264_br *br, uint32_t n) {
    uint32_t val = 0U;

    if (n == 0U) {
        return 0U;
    }
    if (n > 32U) {
        if (br) {
            br->error = true;
        }
        return 0U;
    }
    for (uint32_t i = 0U; i < n; i++) {
        val = (val << 1) | vdec_h264_br_u1(br);
    }
    return val;
}

uint32_t vdec_h264_br_ue(struct vdec_h264_br *br) {
    uint32_t zeros = 0U;
    uint32_t suffix;

    while (!br->error && zeros < 32U) {
        if (vdec_h264_br_u1(br) != 0U) {
            break;
        }
        zeros++;
    }
    if (br->error || zeros >= 32U) {
        br->error = true;
        return 0U;
    }
    if (zeros == 0U) {
        return 0U;
    }
    suffix = vdec_h264_br_u(br, zeros);
    if (zeros == 31U && suffix > 0U) {
        br->error = true;
        return 0U;
    }
    return ((1U << zeros) - 1U) + suffix;
}

int32_t vdec_h264_br_se(struct vdec_h264_br *br) {
    uint32_t code = vdec_h264_br_ue(br);
    uint32_t mag;

    if (br->error || code == 0U) {
        return 0;
    }
    mag = (code + 1U) >> 1;
    if ((code & 1U) != 0U) {
        return (int32_t)mag;
    }
    return -(int32_t)mag;
}

bool vdec_h264_br_more_rbsp_data(const struct vdec_h264_br *br) {
    size_t total_bits;
    size_t last_one_bit;

    if (!br || br->error || br->size == 0U) {
        return false;
    }
    total_bits = br->size * 8U;
    if (br->bit_pos >= total_bits) {
        return false;
    }
    last_one_bit = total_bits;
    for (size_t i = total_bits; i > br->bit_pos; i--) {
        size_t pos = i - 1U;
        uint8_t b = br->data[pos >> 3];
        if (((b >> (7U - (pos & 7U))) & 1U) != 0U) {
            last_one_bit = pos;
            break;
        }
    }
    if (last_one_bit == total_bits) {
        return false;
    }
    return br->bit_pos < last_one_bit;
}

static bool find_annexb_sc(const uint8_t *data, size_t size, size_t from,
                           size_t *out_sc_off, size_t *out_nal_off) {
    size_t p = from + 2U;

    while (p < size) {
        const uint8_t *hit = (const uint8_t *)memchr(data + p, 0x01, size - p);
        size_t idx;

        if (!hit) {
            return false;
        }
        idx = (size_t)(hit - data);
        if (data[idx - 1U] == 0x00U && data[idx - 2U] == 0x00U) {
            if (idx >= from + 3U && data[idx - 3U] == 0x00U) {
                *out_sc_off = idx - 3U;
            } else {
                *out_sc_off = idx - 2U;
            }
            *out_nal_off = idx + 1U;
            return true;
        }
        p = idx + 3U;
    }
    return false;
}

uint32_t vdec_h264_scan_nals(const uint8_t *data, size_t size,
                             struct vdec_h264_nal *out, uint32_t max_nals) {
    uint32_t count = 0U;
    size_t sc_off = 0U;
    size_t nal_off = 0U;
    bool have_sc;

    if (!data || !out || max_nals == 0U || size < 4U) {
        return 0U;
    }

    have_sc = find_annexb_sc(data, size, 0U, &sc_off, &nal_off);
    while (have_sc && nal_off < size && count < max_nals) {
        size_t next_sc = size;
        size_t next_nal = size;
        bool have_next = find_annexb_sc(data, size, nal_off, &next_sc, &next_nal);
        size_t end = have_next ? next_sc : size;

        while (end > nal_off && data[end - 1U] == 0x00U) {
            end--;
        }

        if (end > nal_off) {
            uint8_t hdr = data[nal_off];
            out[count].sc_offset = (uint32_t)sc_off;
            out[count].nal_offset = (uint32_t)nal_off;
            out[count].nal_size = (uint32_t)(end - nal_off);
            out[count].nal_ref_idc = (uint8_t)((hdr >> 5) & 3U);
            out[count].nal_unit_type = (uint8_t)(hdr & 0x1FU);
            count++;
        }

        have_sc = have_next;
        sc_off = next_sc;
        nal_off = next_nal;
    }

    return count;
}

size_t vdec_h264_unescape_rbsp(const uint8_t *src, size_t src_len,
                               uint8_t *dst, size_t dst_cap) {
    size_t out = 0U;
    uint32_t zeros = 0U;

    if (!src || !dst || dst_cap == 0U) {
        return 0U;
    }

    for (size_t i = 0U; i < src_len && out < dst_cap; i++) {
        uint8_t b = src[i];
        if (zeros >= 2U && b == 0x03U && i + 1U < src_len && src[i + 1U] <= 0x03U) {
            zeros = 0U;
            continue;
        }
        dst[out++] = b;
        if (b == 0x00U) {
            zeros++;
        } else {
            zeros = 0U;
        }
    }
    return out;
}

static void parse_scaling_list(struct vdec_h264_br *br, uint8_t *dst_raster,
                               uint32_t size, const uint8_t *scan,
                               bool *use_default) {
    int32_t last_scale = 8;
    int32_t next_scale = 8;

    *use_default = false;
    for (uint32_t j = 0U; j < size; j++) {
        if (next_scale != 0) {
            int32_t delta = vdec_h264_br_se(br);
            if (br->error) {
                return;
            }
            next_scale = (last_scale + delta + 256) & 0xFF;
            if (j == 0U && next_scale == 0) {
                *use_default = true;
            }
        }
        last_scale = (next_scale == 0) ? last_scale : next_scale;
        dst_raster[scan[j]] = (uint8_t)last_scale;
    }
}

static bool is_high_profile(uint8_t profile_idc) {
    switch (profile_idc) {
    case 100:
    case 110:
    case 122:
    case 244:
    case 44:
    case 83:
    case 86:
    case 118:
    case 128:
    case 138:
    case 139:
    case 134:
    case 135:
        return true;
    default:
        return false;
    }
}

static void skip_hrd_params(struct vdec_h264_br *br) {
    uint32_t cpb_cnt_minus1 = vdec_h264_br_ue(br);
    if (br->error || cpb_cnt_minus1 >= 32U) {
        br->error = true;
        return;
    }
    (void)vdec_h264_br_u(br, 4U);
    (void)vdec_h264_br_u(br, 4U);
    for (uint32_t i = 0U; i <= cpb_cnt_minus1 && !br->error; i++) {
        (void)vdec_h264_br_ue(br);
        (void)vdec_h264_br_ue(br);
        (void)vdec_h264_br_u1(br);
    }
    (void)vdec_h264_br_u(br, 5U);
    (void)vdec_h264_br_u(br, 5U);
    (void)vdec_h264_br_u(br, 5U);
    (void)vdec_h264_br_u(br, 5U);
}

static void parse_vui(struct vdec_h264_br *br, struct vdec_h264_sps *sps) {
    uint32_t aspect_present;
    uint32_t overscan_present;
    uint32_t video_signal_present;
    uint32_t chroma_loc_present;
    uint32_t nal_hrd_present;
    uint32_t vcl_hrd_present;

    aspect_present = vdec_h264_br_u1(br);
    if (aspect_present) {
        uint32_t aspect_idc = vdec_h264_br_u(br, 8U);
        if (aspect_idc == 255U) {
            (void)vdec_h264_br_u(br, 16U);
            (void)vdec_h264_br_u(br, 16U);
        }
    }

    overscan_present = vdec_h264_br_u1(br);
    if (overscan_present) {
        (void)vdec_h264_br_u1(br);
    }

    video_signal_present = vdec_h264_br_u1(br);
    if (video_signal_present) {
        (void)vdec_h264_br_u(br, 3U);
        sps->video_full_range_flag = (uint8_t)vdec_h264_br_u1(br);
        sps->colour_description_present_flag = (uint8_t)vdec_h264_br_u1(br);
        if (sps->colour_description_present_flag) {
            sps->colour_primaries = (uint8_t)vdec_h264_br_u(br, 8U);
            sps->transfer_characteristics = (uint8_t)vdec_h264_br_u(br, 8U);
            sps->matrix_coefficients = (uint8_t)vdec_h264_br_u(br, 8U);
        }
    }

    chroma_loc_present = vdec_h264_br_u1(br);
    if (chroma_loc_present) {
        (void)vdec_h264_br_ue(br);
        (void)vdec_h264_br_ue(br);
    }

    sps->timing_info_present_flag = (uint8_t)vdec_h264_br_u1(br);
    if (sps->timing_info_present_flag) {
        sps->num_units_in_tick = vdec_h264_br_u(br, 32U);
        sps->time_scale = vdec_h264_br_u(br, 32U);
        sps->fixed_frame_rate_flag = (uint8_t)vdec_h264_br_u1(br);
    }

    nal_hrd_present = vdec_h264_br_u1(br);
    if (nal_hrd_present) {
        skip_hrd_params(br);
    }
    vcl_hrd_present = vdec_h264_br_u1(br);
    if (vcl_hrd_present) {
        skip_hrd_params(br);
    }
    if (nal_hrd_present || vcl_hrd_present) {
        (void)vdec_h264_br_u1(br);
    }
    (void)vdec_h264_br_u1(br);

    sps->bitstream_restriction_flag = (uint8_t)vdec_h264_br_u1(br);
    if (sps->bitstream_restriction_flag && !br->error) {
        (void)vdec_h264_br_u1(br);
        (void)vdec_h264_br_ue(br);
        (void)vdec_h264_br_ue(br);
        (void)vdec_h264_br_ue(br);
        (void)vdec_h264_br_ue(br);
        sps->max_num_reorder_frames = vdec_h264_br_ue(br);
        sps->max_dec_frame_buffering = vdec_h264_br_ue(br);
    }
}

int vdec_h264_parse_sps(const uint8_t *nal, size_t nal_size, struct vdec_h264_sps *out) {
    uint8_t rbsp[2048];
    size_t rbsp_len;
    struct vdec_h264_br br;
    struct vdec_h264_sps sps;
    uint32_t sps_id;

    if (!nal || !out || nal_size < 4U) {
        return -EINVAL;
    }
    if ((nal[0] & 0x1FU) != VDEC_H264_NAL_SPS) {
        return -EINVAL;
    }

    rbsp_len = vdec_h264_unescape_rbsp(nal + 1U, nal_size - 1U, rbsp, sizeof(rbsp));
    if (rbsp_len < 3U) {
        return -EINVAL;
    }

    memset(&sps, 0, sizeof(sps));
    sps.chroma_format_idc = 1U;
    sps.colour_primaries = 2U;
    sps.transfer_characteristics = 2U;
    sps.matrix_coefficients = 2U;
    for (uint32_t i = 0U; i < 6U; i++) {
        memcpy(sps.scaling_list_4x4[i], k_flat_4x4, 16U);
    }
    for (uint32_t i = 0U; i < 2U; i++) {
        memcpy(sps.scaling_list_8x8[i], k_flat_8x8, 64U);
    }

    vdec_h264_br_init(&br, rbsp, rbsp_len);
    sps.profile_idc = (uint8_t)vdec_h264_br_u(&br, 8U);
    sps.constraint_flags = (uint8_t)vdec_h264_br_u(&br, 8U);
    sps.level_idc = (uint8_t)vdec_h264_br_u(&br, 8U);

    sps_id = vdec_h264_br_ue(&br);
    if (br.error || sps_id >= VDEC_H264_MAX_SPS) {
        return -EINVAL;
    }
    sps.sps_id = (uint8_t)sps_id;

    if (is_high_profile(sps.profile_idc)) {
        uint32_t cf = vdec_h264_br_ue(&br);
        if (cf > 3U) {
            return -EINVAL;
        }
        sps.chroma_format_idc = (uint8_t)cf;
        if (sps.chroma_format_idc == 3U) {
            sps.separate_colour_plane_flag = (uint8_t)vdec_h264_br_u1(&br);
        }
        uint32_t bd_y = vdec_h264_br_ue(&br);
        uint32_t bd_c = vdec_h264_br_ue(&br);
        if (br.error || bd_y > 6U || bd_c > 6U) {
            return -EINVAL;
        }
        sps.bit_depth_luma_minus8 = (uint8_t)bd_y;
        sps.bit_depth_chroma_minus8 = (uint8_t)bd_c;
        sps.qpprime_y_zero_transform_bypass_flag = (uint8_t)vdec_h264_br_u1(&br);
        sps.seq_scaling_matrix_present_flag = (uint8_t)vdec_h264_br_u1(&br);
        if (sps.seq_scaling_matrix_present_flag) {
            uint32_t n_lists = (sps.chroma_format_idc != 3U) ? 8U : 12U;
            for (uint32_t i = 0U; i < n_lists && !br.error; i++) {
                uint8_t present = (uint8_t)vdec_h264_br_u1(&br);
                if (i < 8U) {
                    sps.seq_scaling_list_present_flag[i] = present;
                }
                if (present) {
                    bool use_default = false;
                    if (i < 6U) {
                        parse_scaling_list(&br, sps.scaling_list_4x4[i], 16U, k_zz_scan4, &use_default);
                        if (use_default) {
                            memcpy(sps.scaling_list_4x4[i],
                                   (i < 3U) ? k_default_4x4_intra : k_default_4x4_inter, 16U);
                        }
                    } else if (i < 8U) {
                        parse_scaling_list(&br, sps.scaling_list_8x8[i - 6U], 64U, k_zz_scan8, &use_default);
                        if (use_default) {
                            memcpy(sps.scaling_list_8x8[i - 6U],
                                   (i == 6U) ? k_default_8x8_intra : k_default_8x8_inter, 64U);
                        }
                    } else {
                        uint8_t dummy[64];
                        parse_scaling_list(&br, dummy, 64U, k_zz_scan8, &use_default);
                    }
                } else if (i < 8U) {
                    if (i == 0U) {
                        memcpy(sps.scaling_list_4x4[0], k_default_4x4_intra, 16U);
                    } else if (i == 3U) {
                        memcpy(sps.scaling_list_4x4[3], k_default_4x4_inter, 16U);
                    } else if (i < 6U) {
                        memcpy(sps.scaling_list_4x4[i], sps.scaling_list_4x4[i - 1U], 16U);
                    } else if (i == 6U) {
                        memcpy(sps.scaling_list_8x8[0], k_default_8x8_intra, 64U);
                    } else {
                        memcpy(sps.scaling_list_8x8[1], k_default_8x8_inter, 64U);
                    }
                }
            }
        }
    }

    {
        uint32_t v = vdec_h264_br_ue(&br);
        if (v > 12U) {
            return -EINVAL;
        }
        sps.log2_max_frame_num_minus4 = (uint8_t)v;
    }

    {
        uint32_t poc_type = vdec_h264_br_ue(&br);
        if (poc_type > 2U) {
            return -EINVAL;
        }
        sps.pic_order_cnt_type = (uint8_t)poc_type;
    }

    if (sps.pic_order_cnt_type == 0U) {
        uint32_t v = vdec_h264_br_ue(&br);
        if (v > 12U) {
            return -EINVAL;
        }
        sps.log2_max_pic_order_cnt_lsb_minus4 = (uint8_t)v;
    } else if (sps.pic_order_cnt_type == 1U) {
        uint32_t n_cycle;
        sps.delta_pic_order_always_zero_flag = (uint8_t)vdec_h264_br_u1(&br);
        sps.offset_for_non_ref_pic = vdec_h264_br_se(&br);
        sps.offset_for_top_to_bottom_field = vdec_h264_br_se(&br);
        n_cycle = vdec_h264_br_ue(&br);
        if (n_cycle > 255U) {
            return -EINVAL;
        }
        sps.num_ref_frames_in_pic_order_cnt_cycle = (uint8_t)n_cycle;
        for (uint32_t i = 0U; i < n_cycle && !br.error; i++) {
            sps.offset_for_ref_frame[i] = vdec_h264_br_se(&br);
        }
    }

    {
        uint32_t max_ref = vdec_h264_br_ue(&br);
        if (max_ref > 16U) {
            return -EINVAL;
        }
        sps.max_num_ref_frames = (uint8_t)max_ref;
    }
    sps.gaps_in_frame_num_value_allowed_flag = (uint8_t)vdec_h264_br_u1(&br);
    sps.pic_width_in_mbs_minus1 = vdec_h264_br_ue(&br);
    sps.pic_height_in_map_units_minus1 = vdec_h264_br_ue(&br);
    sps.frame_mbs_only_flag = (uint8_t)vdec_h264_br_u1(&br);
    if (!sps.frame_mbs_only_flag) {
        sps.mb_adaptive_frame_field_flag = (uint8_t)vdec_h264_br_u1(&br);
    }
    sps.direct_8x8_inference_flag = (uint8_t)vdec_h264_br_u1(&br);
    sps.frame_cropping_flag = (uint8_t)vdec_h264_br_u1(&br);
    if (sps.frame_cropping_flag) {
        sps.crop_left = vdec_h264_br_ue(&br);
        sps.crop_right = vdec_h264_br_ue(&br);
        sps.crop_top = vdec_h264_br_ue(&br);
        sps.crop_bottom = vdec_h264_br_ue(&br);
    }
    sps.vui_present = (uint8_t)vdec_h264_br_u1(&br);
    if (sps.vui_present && !br.error) {
        parse_vui(&br, &sps);
    }

    if (br.error) {
        return -EINVAL;
    }
    if (sps.pic_width_in_mbs_minus1 > 511U || sps.pic_height_in_map_units_minus1 > 511U) {
        return -EINVAL;
    }
    if (sps.chroma_format_idc != 1U || sps.separate_colour_plane_flag != 0U) {
        return -ENOTSUP;
    }
    if (sps.bit_depth_luma_minus8 != 0U || sps.bit_depth_chroma_minus8 != 0U) {
        return -ENOTSUP;
    }
    {
        uint32_t coded_w = (sps.pic_width_in_mbs_minus1 + 1U) * 16U;
        uint32_t coded_h = (sps.pic_height_in_map_units_minus1 + 1U) *
                           (2U - sps.frame_mbs_only_flag) * 16U;
        if (coded_w > 2560U || coded_h > 1440U) {
            return -ENOTSUP;
        }
    }

    sps.valid = true;
    *out = sps;
    return 0;
}

int vdec_h264_parse_pps(const uint8_t *nal, size_t nal_size,
                        const struct vdec_h264_sps sps_table[VDEC_H264_MAX_SPS],
                        struct vdec_h264_pps *out) {
    uint8_t rbsp[1024];
    size_t rbsp_len;
    struct vdec_h264_br br;
    struct vdec_h264_pps pps;
    uint32_t pps_id;
    uint32_t sps_id;
    const struct vdec_h264_sps *sps = NULL;

    if (!nal || !out || nal_size < 2U) {
        return -EINVAL;
    }
    if ((nal[0] & 0x1FU) != VDEC_H264_NAL_PPS) {
        return -EINVAL;
    }

    rbsp_len = vdec_h264_unescape_rbsp(nal + 1U, nal_size - 1U, rbsp, sizeof(rbsp));
    if (rbsp_len == 0U) {
        return -EINVAL;
    }

    memset(&pps, 0, sizeof(pps));
    vdec_h264_br_init(&br, rbsp, rbsp_len);

    pps_id = vdec_h264_br_ue(&br);
    sps_id = vdec_h264_br_ue(&br);
    if (br.error || pps_id >= VDEC_H264_MAX_PPS || sps_id >= VDEC_H264_MAX_SPS) {
        return -EINVAL;
    }
    pps.pps_id = (uint8_t)pps_id;
    pps.sps_id = (uint8_t)sps_id;
    if (sps_table && sps_table[sps_id].valid) {
        sps = &sps_table[sps_id];
    }

    pps.entropy_coding_mode_flag = (uint8_t)vdec_h264_br_u1(&br);
    pps.bottom_field_pic_order_in_frame_present_flag = (uint8_t)vdec_h264_br_u1(&br);
    {
        uint32_t nsg = vdec_h264_br_ue(&br);
        if (nsg > 7U) {
            return -EINVAL;
        }
        pps.num_slice_groups_minus1 = (uint8_t)nsg;
        if (nsg > 0U) {
            uint32_t map_type = vdec_h264_br_ue(&br);
            if (map_type == 0U) {
                for (uint32_t g = 0U; g <= nsg && !br.error; g++) {
                    (void)vdec_h264_br_ue(&br);
                }
            } else if (map_type == 2U) {
                for (uint32_t g = 0U; g < nsg && !br.error; g++) {
                    (void)vdec_h264_br_ue(&br);
                    (void)vdec_h264_br_ue(&br);
                }
            } else if (map_type == 3U || map_type == 4U || map_type == 5U) {
                (void)vdec_h264_br_u1(&br);
                (void)vdec_h264_br_ue(&br);
            } else if (map_type == 6U) {
                uint32_t pic_size_mbs_m1 = vdec_h264_br_ue(&br);
                uint32_t bits = 1U;
                while ((1U << bits) <= nsg) {
                    bits++;
                }
                for (uint32_t m = 0U; m <= pic_size_mbs_m1 && !br.error; m++) {
                    (void)vdec_h264_br_u(&br, bits);
                }
            }
        }
    }

    {
        uint32_t l0 = vdec_h264_br_ue(&br);
        uint32_t l1 = vdec_h264_br_ue(&br);
        if (l0 >= 32U || l1 >= 32U) {
            return -EINVAL;
        }
        pps.num_ref_idx_l0_default_active_minus1 = (uint8_t)l0;
        pps.num_ref_idx_l1_default_active_minus1 = (uint8_t)l1;
    }

    pps.weighted_pred_flag = (uint8_t)vdec_h264_br_u1(&br);
    pps.weighted_bipred_idc = (uint8_t)vdec_h264_br_u(&br, 2U);
    pps.pic_init_qp_minus26 = (int8_t)vdec_h264_br_se(&br);
    pps.pic_init_qs_minus26 = (int8_t)vdec_h264_br_se(&br);
    pps.chroma_qp_index_offset = (int8_t)vdec_h264_br_se(&br);
    pps.second_chroma_qp_index_offset = pps.chroma_qp_index_offset;
    pps.deblocking_filter_control_present_flag = (uint8_t)vdec_h264_br_u1(&br);
    pps.constrained_intra_pred_flag = (uint8_t)vdec_h264_br_u1(&br);
    pps.redundant_pic_cnt_present_flag = (uint8_t)vdec_h264_br_u1(&br);

    if (!br.error && vdec_h264_br_more_rbsp_data(&br)) {
        pps.transform_8x8_mode_flag = (uint8_t)vdec_h264_br_u1(&br);
        pps.pic_scaling_matrix_present_flag = (uint8_t)vdec_h264_br_u1(&br);
        if (pps.pic_scaling_matrix_present_flag) {
            uint32_t chroma_fmt = sps ? sps->chroma_format_idc : 1U;
            uint32_t n_lists = 6U + ((chroma_fmt != 3U) ? 2U : 6U) * pps.transform_8x8_mode_flag;
            for (uint32_t i = 0U; i < n_lists && !br.error; i++) {
                uint8_t present = (uint8_t)vdec_h264_br_u1(&br);
                if (i < 8U) {
                    pps.pic_scaling_list_present_flag[i] = present;
                }
                if (present) {
                    bool use_default = false;
                    if (i < 6U) {
                        parse_scaling_list(&br, pps.scaling_list_4x4[i], 16U, k_zz_scan4, &use_default);
                        if (use_default) {
                            memcpy(pps.scaling_list_4x4[i],
                                   (i < 3U) ? k_default_4x4_intra : k_default_4x4_inter, 16U);
                        }
                    } else if (i < 8U) {
                        parse_scaling_list(&br, pps.scaling_list_8x8[i - 6U], 64U, k_zz_scan8, &use_default);
                        if (use_default) {
                            memcpy(pps.scaling_list_8x8[i - 6U],
                                   (i == 6U) ? k_default_8x8_intra : k_default_8x8_inter, 64U);
                        }
                    } else {
                        uint8_t dummy[64];
                        parse_scaling_list(&br, dummy, 64U, k_zz_scan8, &use_default);
                    }
                } else if (i < 8U) {
                    if (i == 0U) {
                        memcpy(pps.scaling_list_4x4[0],
                               (sps && sps->seq_scaling_matrix_present_flag) ?
                               sps->scaling_list_4x4[0] : k_default_4x4_intra, 16U);
                    } else if (i == 3U) {
                        memcpy(pps.scaling_list_4x4[3],
                               (sps && sps->seq_scaling_matrix_present_flag) ?
                               sps->scaling_list_4x4[3] : k_default_4x4_inter, 16U);
                    } else if (i < 6U) {
                        memcpy(pps.scaling_list_4x4[i], pps.scaling_list_4x4[i - 1U], 16U);
                    } else if (i == 6U) {
                        memcpy(pps.scaling_list_8x8[0],
                               (sps && sps->seq_scaling_matrix_present_flag) ?
                               sps->scaling_list_8x8[0] : k_default_8x8_intra, 64U);
                    } else {
                        memcpy(pps.scaling_list_8x8[1],
                               (sps && sps->seq_scaling_matrix_present_flag) ?
                               sps->scaling_list_8x8[1] : k_default_8x8_inter, 64U);
                    }
                }
            }
        }
        pps.second_chroma_qp_index_offset = (int8_t)vdec_h264_br_se(&br);
    }

    if (br.error) {
        return -EINVAL;
    }

    pps.valid = true;
    *out = pps;
    return 0;
}

static void parse_rplm(struct vdec_h264_br *br, uint8_t *flag,
                       struct vdec_h264_rplm_op *ops, uint32_t *count) {
    *flag = (uint8_t)vdec_h264_br_u1(br);
    *count = 0U;
    if (!(*flag)) {
        return;
    }
    while (!br->error) {
        uint32_t idc = vdec_h264_br_ue(br);
        if (idc == 3U) {
            break;
        }
        if (idc > 3U) {
            br->error = true;
            return;
        }
        uint32_t val = vdec_h264_br_ue(br);
        if (*count < VDEC_H264_MAX_RPLM) {
            ops[*count].modification_of_pic_nums_idc = (uint8_t)idc;
            ops[*count].value = val;
            (*count)++;
        }
    }
}

static void skip_pred_weight_table(struct vdec_h264_br *br,
                                   uint8_t chroma_array_type,
                                   uint8_t slice_type,
                                   uint8_t l0_active_m1,
                                   uint8_t l1_active_m1) {
    (void)vdec_h264_br_ue(br);
    if (chroma_array_type != 0U) {
        (void)vdec_h264_br_ue(br);
    }
    for (uint32_t i = 0U; i <= l0_active_m1 && !br->error; i++) {
        if (vdec_h264_br_u1(br)) {
            (void)vdec_h264_br_se(br);
            (void)vdec_h264_br_se(br);
        }
        if (chroma_array_type != 0U && vdec_h264_br_u1(br)) {
            for (uint32_t j = 0U; j < 2U; j++) {
                (void)vdec_h264_br_se(br);
                (void)vdec_h264_br_se(br);
            }
        }
    }
    if (slice_type == 1U) {
        for (uint32_t i = 0U; i <= l1_active_m1 && !br->error; i++) {
            if (vdec_h264_br_u1(br)) {
                (void)vdec_h264_br_se(br);
                (void)vdec_h264_br_se(br);
            }
            if (chroma_array_type != 0U && vdec_h264_br_u1(br)) {
                for (uint32_t j = 0U; j < 2U; j++) {
                    (void)vdec_h264_br_se(br);
                    (void)vdec_h264_br_se(br);
                }
            }
        }
    }
}

int vdec_h264_parse_slice_header(const uint8_t *nal, size_t nal_size,
                                 const struct vdec_h264_sps sps_table[VDEC_H264_MAX_SPS],
                                 const struct vdec_h264_pps pps_table[VDEC_H264_MAX_PPS],
                                 struct vdec_h264_slice_hdr *out) {
    uint8_t rbsp[1024];
    size_t max_in;
    size_t rbsp_len;
    struct vdec_h264_br br;
    struct vdec_h264_slice_hdr sh;
    const struct vdec_h264_pps *pps;
    const struct vdec_h264_sps *sps;
    uint32_t st;
    uint32_t pps_id;
    uint8_t chroma_array_type;

    if (!nal || !out || !sps_table || !pps_table || nal_size < 2U) {
        return -EINVAL;
    }

    memset(&sh, 0, sizeof(sh));
    sh.nal_ref_idc = (uint8_t)((nal[0] >> 5) & 3U);
    sh.nal_unit_type = (uint8_t)(nal[0] & 0x1FU);
    if (sh.nal_unit_type != VDEC_H264_NAL_SLICE &&
        sh.nal_unit_type != VDEC_H264_NAL_IDR_SLICE) {
        return -EINVAL;
    }
    sh.is_idr = (sh.nal_unit_type == VDEC_H264_NAL_IDR_SLICE);

    max_in = (nal_size - 1U > sizeof(rbsp)) ? sizeof(rbsp) : (nal_size - 1U);
    rbsp_len = vdec_h264_unescape_rbsp(nal + 1U, max_in, rbsp, sizeof(rbsp));
    if (rbsp_len == 0U) {
        return -EINVAL;
    }

    vdec_h264_br_init(&br, rbsp, rbsp_len);
    sh.first_mb_in_slice = vdec_h264_br_ue(&br);
    st = vdec_h264_br_ue(&br);
    if (br.error || st > 9U) {
        return -EINVAL;
    }
    sh.slice_type_raw = (uint8_t)st;
    sh.slice_type = (uint8_t)(st % 5U);

    pps_id = vdec_h264_br_ue(&br);
    if (br.error || pps_id >= VDEC_H264_MAX_PPS || !pps_table[pps_id].valid) {
        return -ENOENT;
    }
    sh.pps_id = (uint8_t)pps_id;
    pps = &pps_table[pps_id];
    if (pps->sps_id >= VDEC_H264_MAX_SPS || !sps_table[pps->sps_id].valid) {
        return -ENOENT;
    }
    sps = &sps_table[pps->sps_id];

    if (sps->separate_colour_plane_flag) {
        sh.colour_plane_id = (uint8_t)vdec_h264_br_u(&br, 2U);
    }

    sh.frame_num = vdec_h264_br_u(&br, (uint32_t)sps->log2_max_frame_num_minus4 + 4U);
    if (!sps->frame_mbs_only_flag) {
        sh.field_pic_flag = (uint8_t)vdec_h264_br_u1(&br);
        if (sh.field_pic_flag) {
            sh.bottom_field_flag = (uint8_t)vdec_h264_br_u1(&br);
        }
    }

    if (sh.is_idr) {
        sh.idr_pic_id = vdec_h264_br_ue(&br);
    }

    if (sps->pic_order_cnt_type == 0U) {
        sh.pic_order_cnt_lsb = vdec_h264_br_u(&br, (uint32_t)sps->log2_max_pic_order_cnt_lsb_minus4 + 4U);
        if (pps->bottom_field_pic_order_in_frame_present_flag && !sh.field_pic_flag) {
            sh.delta_pic_order_cnt_bottom = vdec_h264_br_se(&br);
        }
    } else if (sps->pic_order_cnt_type == 1U && !sps->delta_pic_order_always_zero_flag) {
        sh.delta_pic_order_cnt[0] = vdec_h264_br_se(&br);
        if (pps->bottom_field_pic_order_in_frame_present_flag && !sh.field_pic_flag) {
            sh.delta_pic_order_cnt[1] = vdec_h264_br_se(&br);
        }
    }

    if (pps->redundant_pic_cnt_present_flag) {
        sh.redundant_pic_cnt = vdec_h264_br_ue(&br);
    }

    if (sh.slice_type == 1U) {
        sh.direct_spatial_mv_pred_flag = (uint8_t)vdec_h264_br_u1(&br);
    }

    sh.num_ref_idx_l0_active_minus1 = pps->num_ref_idx_l0_default_active_minus1;
    sh.num_ref_idx_l1_active_minus1 = pps->num_ref_idx_l1_default_active_minus1;
    if (sh.slice_type == 0U || sh.slice_type == 3U || sh.slice_type == 1U) {
        sh.num_ref_idx_active_override_flag = (uint8_t)vdec_h264_br_u1(&br);
        if (sh.num_ref_idx_active_override_flag) {
            uint32_t l0 = vdec_h264_br_ue(&br);
            if (l0 >= 32U) {
                return -EINVAL;
            }
            sh.num_ref_idx_l0_active_minus1 = (uint8_t)l0;
            if (sh.slice_type == 1U) {
                uint32_t l1 = vdec_h264_br_ue(&br);
                if (l1 >= 32U) {
                    return -EINVAL;
                }
                sh.num_ref_idx_l1_active_minus1 = (uint8_t)l1;
            }
        }
    }

    if (sh.slice_type != 2U && sh.slice_type != 4U) {
        parse_rplm(&br, &sh.rplm_l0_flag, sh.rplm_l0, &sh.rplm_l0_count);
    }
    if (sh.slice_type == 1U) {
        parse_rplm(&br, &sh.rplm_l1_flag, sh.rplm_l1, &sh.rplm_l1_count);
    }

    chroma_array_type = sps->separate_colour_plane_flag ? 0U : sps->chroma_format_idc;
    if ((pps->weighted_pred_flag && (sh.slice_type == 0U || sh.slice_type == 3U)) ||
        (pps->weighted_bipred_idc == 1U && sh.slice_type == 1U)) {
        skip_pred_weight_table(&br, chroma_array_type, sh.slice_type,
                               sh.num_ref_idx_l0_active_minus1,
                               sh.num_ref_idx_l1_active_minus1);
    }

    if (sh.nal_ref_idc != 0U) {
        if (sh.is_idr) {
            sh.no_output_of_prior_pics_flag = (uint8_t)vdec_h264_br_u1(&br);
            sh.long_term_reference_flag = (uint8_t)vdec_h264_br_u1(&br);
        } else {
            sh.adaptive_ref_pic_marking_mode_flag = (uint8_t)vdec_h264_br_u1(&br);
            if (sh.adaptive_ref_pic_marking_mode_flag) {
                while (!br.error) {
                    uint32_t op = vdec_h264_br_ue(&br);
                    uint32_t arg1 = 0U;
                    uint32_t arg2 = 0U;
                    if (op == 0U) {
                        break;
                    }
                    if (op > 6U) {
                        return -EINVAL;
                    }
                    if (op == 1U || op == 3U) {
                        arg1 = vdec_h264_br_ue(&br);
                    }
                    if (op == 2U) {
                        arg1 = vdec_h264_br_ue(&br);
                    }
                    if (op == 3U) {
                        arg2 = vdec_h264_br_ue(&br);
                    }
                    if (op == 4U || op == 6U) {
                        arg1 = vdec_h264_br_ue(&br);
                    }
                    if (sh.mmco_count < VDEC_H264_MAX_MMCO) {
                        sh.mmco[sh.mmco_count].op = (uint8_t)op;
                        sh.mmco[sh.mmco_count].arg1 = arg1;
                        sh.mmco[sh.mmco_count].arg2 = arg2;
                        sh.mmco_count++;
                    }
                }
            }
        }
    }

    if (pps->entropy_coding_mode_flag && sh.slice_type != 2U && sh.slice_type != 4U) {
        uint32_t cidc = vdec_h264_br_ue(&br);
        if (cidc > 2U) {
            return -EINVAL;
        }
        sh.cabac_init_idc = (uint8_t)cidc;
    }

    sh.slice_qp_delta = vdec_h264_br_se(&br);

    if (sh.slice_type == 3U || sh.slice_type == 4U) {
        if (sh.slice_type == 3U) {
            sh.sp_for_switch_flag = (uint8_t)vdec_h264_br_u1(&br);
        }
        sh.slice_qs_delta = vdec_h264_br_se(&br);
    }

    if (pps->deblocking_filter_control_present_flag) {
        uint32_t idc = vdec_h264_br_ue(&br);
        if (idc > 2U) {
            return -EINVAL;
        }
        sh.disable_deblocking_filter_idc = (uint8_t)idc;
        if (sh.disable_deblocking_filter_idc != 1U) {
            sh.slice_alpha_c0_offset_div2 = vdec_h264_br_se(&br);
            sh.slice_beta_offset_div2 = vdec_h264_br_se(&br);
        }
    }

    if (br.error) {
        return -EINVAL;
    }

    *out = sh;
    return 0;
}

void vdec_h264_resolve_scaling_lists(const struct vdec_h264_sps *sps,
                                     const struct vdec_h264_pps *pps,
                                     uint8_t out_4x4[6][16],
                                     uint8_t out_8x8[2][64],
                                     uint8_t out_present[8],
                                     uint8_t *out_matrix_en) {
    bool any_matrix = (sps && sps->seq_scaling_matrix_present_flag) ||
                      (pps && pps->pic_scaling_matrix_present_flag);

    if (out_matrix_en) {
        *out_matrix_en = any_matrix ? 1U : 0U;
    }
    for (uint32_t i = 0U; i < 6U; i++) {
        if (pps && pps->pic_scaling_matrix_present_flag) {
            memcpy(out_4x4[i], pps->scaling_list_4x4[i], 16U);
            out_present[i] = 1U;
        } else if (sps && sps->seq_scaling_matrix_present_flag) {
            memcpy(out_4x4[i], sps->scaling_list_4x4[i], 16U);
            out_present[i] = 1U;
        } else {
            memcpy(out_4x4[i], k_flat_4x4, 16U);
            out_present[i] = 0U;
        }
    }
    for (uint32_t i = 0U; i < 2U; i++) {
        if (pps && pps->pic_scaling_matrix_present_flag && pps->transform_8x8_mode_flag) {
            memcpy(out_8x8[i], pps->scaling_list_8x8[i], 64U);
            out_present[6U + i] = 1U;
        } else if (sps && sps->seq_scaling_matrix_present_flag) {
            memcpy(out_8x8[i], sps->scaling_list_8x8[i], 64U);
            out_present[6U + i] = 1U;
        } else {
            memcpy(out_8x8[i], k_flat_8x8, 64U);
            out_present[6U + i] = 0U;
        }
    }
}

static uint32_t h264_level_max_dpb_mbs(uint8_t level_idc) {
    switch (level_idc) {
    case 10: return 396U;
    case 11: return 900U;
    case 12: return 2376U;
    case 13: return 2376U;
    case 20: return 2376U;
    case 21: return 4752U;
    case 22: return 8100U;
    case 30: return 8100U;
    case 31: return 18000U;
    case 32: return 20480U;
    case 40: return 32768U;
    case 41: return 32768U;
    case 42: return 34816U;
    case 50: return 110400U;
    case 51: return 184320U;
    case 52: return 184320U;
    default: return 184320U;
    }
}

void vdec_h264_compute_stream_info(const struct vdec_h264_sps *sps,
                                   uint32_t capture_fourcc,
                                   uint32_t capture_num_planes,
                                   struct vdec_pic_info *out_pic,
                                   struct vcu_v4l2_rect *out_crop,
                                   uint32_t *out_dpb_sz,
                                   struct vcu_color_desc *out_color,
                                   struct vcu_v4l2_fract *out_tpf) {
    uint32_t mb_w;
    uint32_t mb_h;
    uint32_t coded_w;
    uint32_t coded_h;
    uint32_t buf_w;
    uint32_t buf_h;
    uint64_t crop_unit_x = 1ULL;
    uint64_t crop_unit_y = 1ULL;
    uint64_t crop_l = 0ULL;
    uint64_t crop_r = 0ULL;
    uint64_t crop_t = 0ULL;
    uint64_t crop_b = 0ULL;
    uint32_t vis_w;
    uint32_t vis_h;
    uint32_t pic_mbs;
    uint32_t dpb_sz;
    uint32_t y_size;

    if (!sps) {
        return;
    }

    mb_w = sps->pic_width_in_mbs_minus1 + 1U;
    mb_h = (sps->pic_height_in_map_units_minus1 + 1U) * (sps->frame_mbs_only_flag ? 1U : 2U);
    coded_w = mb_w * 16U;
    coded_h = mb_h * 16U;
    buf_w = (coded_w + 15U) & ~15U;
    buf_h = (coded_h + 31U) & ~31U;

    if (sps->frame_cropping_flag) {
        uint8_t chroma_array = sps->separate_colour_plane_flag ? 0U : sps->chroma_format_idc;
        if (chroma_array == 0U) {
            crop_unit_x = 1ULL;
            crop_unit_y = 2ULL - sps->frame_mbs_only_flag;
        } else {
            uint64_t sub_w = (chroma_array == 1U || chroma_array == 2U) ? 2ULL : 1ULL;
            uint64_t sub_h = (chroma_array == 1U) ? 2ULL : 1ULL;
            crop_unit_x = sub_w;
            crop_unit_y = sub_h * (2ULL - sps->frame_mbs_only_flag);
        }
        crop_l = (uint64_t)sps->crop_left * crop_unit_x;
        crop_r = (uint64_t)sps->crop_right * crop_unit_x;
        crop_t = (uint64_t)sps->crop_top * crop_unit_y;
        crop_b = (uint64_t)sps->crop_bottom * crop_unit_y;
    }

    if (crop_l <= (uint64_t)coded_w && crop_r < (uint64_t)coded_w - crop_l) {
        vis_w = coded_w - (uint32_t)crop_l - (uint32_t)crop_r;
    } else {
        crop_l = 0ULL;
        vis_w = coded_w;
    }
    if (crop_t <= (uint64_t)coded_h && crop_b < (uint64_t)coded_h - crop_t) {
        vis_h = coded_h - (uint32_t)crop_t - (uint32_t)crop_b;
    } else {
        crop_t = 0ULL;
        vis_h = coded_h;
    }

    pic_mbs = mb_w * mb_h;
    if (sps->bitstream_restriction_flag && sps->max_dec_frame_buffering > 0U) {
        dpb_sz = sps->max_dec_frame_buffering;
    } else {
        uint32_t level_dpb = pic_mbs ? (h264_level_max_dpb_mbs(sps->level_idc) / pic_mbs) : 16U;
        if (level_dpb > 16U) {
            level_dpb = 16U;
        }
        dpb_sz = sps->max_num_ref_frames;
        if (dpb_sz == 0U) {
            dpb_sz = 1U;
        }
        if (sps->profile_idc != 66U && (sps->constraint_flags & 0x40U) == 0U) {
            if (dpb_sz < 4U && level_dpb >= 4U) {
                dpb_sz = 4U;
            }
        }
        if (dpb_sz > level_dpb && level_dpb >= 1U) {
            dpb_sz = level_dpb;
        }
    }
    if (dpb_sz < sps->max_num_ref_frames) {
        dpb_sz = sps->max_num_ref_frames;
    }
    if (dpb_sz < 1U) {
        dpb_sz = 1U;
    }
    if (dpb_sz > 16U) {
        dpb_sz = 16U;
    }

    y_size = buf_w * buf_h;
    if (out_pic) {
        memset(out_pic, 0, sizeof(*out_pic));
        out_pic->pic_w = vis_w;
        out_pic->pic_h = vis_h;
        out_pic->buf_w = buf_w;
        out_pic->buf_h = buf_h;
        if (capture_num_planes == 2U) {
            out_pic->fb_sz[0] = y_size;
            out_pic->fb_sz[1] = y_size / 2U;
        } else {
            out_pic->fb_sz[0] = y_size + (y_size / 2U);
            out_pic->fb_sz[1] = 0U;
        }
        out_pic->bitdepth = 8U;
        out_pic->layout_mode = 0U;
        out_pic->fourcc = capture_fourcc ? capture_fourcc : VCU_PIX_FMT_NV12;
        out_pic->field = 0U;
    }

    if (out_crop) {
        out_crop->left = (int32_t)crop_l;
        out_crop->top = (int32_t)crop_t;
        out_crop->width = vis_w;
        out_crop->height = vis_h;
    }

    if (out_dpb_sz) {
        *out_dpb_sz = dpb_sz;
    }

    if (out_color) {
        memset(out_color, 0, sizeof(*out_color));
        out_color->color_primaries = sps->colour_primaries;
        out_color->transform_character = sps->transfer_characteristics;
        out_color->matrix_coeffs = sps->matrix_coefficients;
        out_color->full_range = sps->video_full_range_flag;
        out_color->hdr_type = 0U;
    }

    if (out_tpf) {
        if (sps->timing_info_present_flag && sps->num_units_in_tick > 0U && sps->time_scale > 0U) {
            out_tpf->numerator = sps->num_units_in_tick * 2U;
            out_tpf->denominator = sps->time_scale;
        } else {
            out_tpf->numerator = 1U;
            out_tpf->denominator = 30U;
        }
    }
}

void vdec_h264_dpb_init(struct vdec_h264_dpb *dpb, uint32_t max_dpb_frames,
                        uint32_t max_reorder_frames) {
    if (!dpb) {
        return;
    }
    memset(dpb, 0, sizeof(*dpb));
    if (max_dpb_frames < 1U) {
        max_dpb_frames = 1U;
    }
    if (max_dpb_frames > 16U) {
        max_dpb_frames = 16U;
    }
    if (max_reorder_frames > max_dpb_frames) {
        max_reorder_frames = max_dpb_frames;
    }
    dpb->max_dpb_frames = max_dpb_frames;
    dpb->max_num_reorder_frames = max_reorder_frames;
    dpb->max_long_term_frame_idx = -1;
}

void vdec_h264_dpb_calc_poc(const struct vdec_h264_dpb *dpb,
                            const struct vdec_h264_sps *sps,
                            const struct vdec_h264_slice_hdr *sh,
                            int32_t *out_top_poc,
                            int32_t *out_bot_poc,
                            int32_t *out_frame_poc,
                            int32_t *out_poc_msb,
                            uint32_t *out_frame_num_offset) {
    int32_t top_poc = 0;
    int32_t bot_poc = 0;
    int32_t poc_msb = 0;
    uint32_t fn_offset = 0U;

    if (sps->pic_order_cnt_type == 0U) {
        int32_t max_poc_lsb = 1 << (sps->log2_max_pic_order_cnt_lsb_minus4 + 4U);
        int32_t prev_msb = (sh->is_idr || !dpb->has_prev || dpb->prev_has_mmco5) ? 0 : dpb->prev_poc_msb;
        int32_t prev_lsb = (sh->is_idr || !dpb->has_prev || dpb->prev_has_mmco5) ? 0 : (int32_t)dpb->prev_poc_lsb;
        int32_t cur_lsb = (int32_t)sh->pic_order_cnt_lsb;

        if ((cur_lsb < prev_lsb) && ((prev_lsb - cur_lsb) >= (max_poc_lsb / 2))) {
            poc_msb = prev_msb + max_poc_lsb;
        } else if ((cur_lsb > prev_lsb) && ((cur_lsb - prev_lsb) > (max_poc_lsb / 2))) {
            poc_msb = prev_msb - max_poc_lsb;
        } else {
            poc_msb = prev_msb;
        }
        top_poc = poc_msb + cur_lsb;
        bot_poc = top_poc + sh->delta_pic_order_cnt_bottom;
    } else if (sps->pic_order_cnt_type == 1U) {
        uint32_t max_fn = 1U << (sps->log2_max_frame_num_minus4 + 4U);
        uint32_t prev_fn = (!dpb->has_prev || dpb->prev_has_mmco5) ? 0U : dpb->prev_frame_num;
        uint32_t prev_off = (!dpb->has_prev || dpb->prev_has_mmco5) ? 0U : dpb->prev_frame_num_offset;
        uint32_t abs_fn = 0U;
        int32_t expected_poc = 0;

        if (sh->is_idr) {
            fn_offset = 0U;
        } else if (prev_fn > sh->frame_num) {
            fn_offset = prev_off + max_fn;
        } else {
            fn_offset = prev_off;
        }

        if (sps->num_ref_frames_in_pic_order_cnt_cycle != 0U) {
            abs_fn = fn_offset + sh->frame_num;
        }
        if (sh->nal_ref_idc == 0U && abs_fn > 0U) {
            abs_fn--;
        }
        if (abs_fn > 0U && sps->num_ref_frames_in_pic_order_cnt_cycle != 0U) {
            uint32_t cycle = sps->num_ref_frames_in_pic_order_cnt_cycle;
            uint32_t cycles = (abs_fn - 1U) / cycle;
            uint32_t rem = (abs_fn - 1U) % cycle;
            int32_t cycle_sum = 0;
            for (uint32_t i = 0U; i < cycle; i++) {
                cycle_sum += sps->offset_for_ref_frame[i];
            }
            expected_poc = (int32_t)cycles * cycle_sum;
            for (uint32_t i = 0U; i <= rem; i++) {
                expected_poc += sps->offset_for_ref_frame[i];
            }
        }
        if (sh->nal_ref_idc == 0U) {
            expected_poc += sps->offset_for_non_ref_pic;
        }
        top_poc = expected_poc + sh->delta_pic_order_cnt[0];
        bot_poc = top_poc + sps->offset_for_top_to_bottom_field + sh->delta_pic_order_cnt[1];
    } else {
        uint32_t max_fn = 1U << (sps->log2_max_frame_num_minus4 + 4U);
        uint32_t prev_fn = (!dpb->has_prev || dpb->prev_has_mmco5) ? 0U : dpb->prev_frame_num;
        uint32_t prev_off = (!dpb->has_prev || dpb->prev_has_mmco5) ? 0U : dpb->prev_frame_num_offset;
        int32_t temp_poc;

        if (sh->is_idr) {
            fn_offset = 0U;
            temp_poc = 0;
        } else {
            if (prev_fn > sh->frame_num) {
                fn_offset = prev_off + max_fn;
            } else {
                fn_offset = prev_off;
            }
            if (sh->nal_ref_idc == 0U) {
                temp_poc = 2 * (int32_t)(fn_offset + sh->frame_num) - 1;
            } else {
                temp_poc = 2 * (int32_t)(fn_offset + sh->frame_num);
            }
        }
        top_poc = temp_poc;
        bot_poc = temp_poc;
    }

    if (out_top_poc) {
        *out_top_poc = top_poc;
    }
    if (out_bot_poc) {
        *out_bot_poc = bot_poc;
    }
    if (out_frame_poc) {
        *out_frame_poc = (top_poc < bot_poc) ? top_poc : bot_poc;
    }
    if (out_poc_msb) {
        *out_poc_msb = poc_msb;
    }
    if (out_frame_num_offset) {
        *out_frame_num_offset = fn_offset;
    }
}

static void update_pic_nums(struct vdec_h264_dpb *dpb,
                            const struct vdec_h264_sps *sps,
                            uint32_t curr_frame_num) {
    int32_t max_fn = 1 << (sps->log2_max_frame_num_minus4 + 4U);

    for (uint32_t i = 0U; i < VDEC_H264_MAX_DPB_SLOTS; i++) {
        struct vdec_h264_dpb_slot *s = &dpb->slots[i];
        if (!s->in_use) {
            continue;
        }
        if (s->is_short_term) {
            if (s->frame_num > curr_frame_num) {
                s->frame_num_wrap = (int32_t)s->frame_num - max_fn;
            } else {
                s->frame_num_wrap = (int32_t)s->frame_num;
            }
            s->pic_num = s->frame_num_wrap;
        }
        if (s->is_long_term) {
            s->long_term_pic_num = s->long_term_frame_idx;
        }
    }
}

static void fill_ref_entry(struct vdec_h264_ref_entry *dst,
                           uint32_t dpb_idx,
                           const struct vdec_h264_dpb_slot *s) {
    dst->dpb_idx = dpb_idx;
    dst->mv_idx = s->mv_idx;
    dst->pic_num = s->is_long_term ? s->long_term_pic_num : (uint32_t)s->pic_num;
    dst->top_poc = s->top_poc;
    dst->bot_poc = s->bot_poc;
    dst->y_dma = s->y_dma;
    dst->c_dma = s->c_dma;
    dst->is_long_term = s->is_long_term;
}

static void sort_indices_desc_pic_num(const struct vdec_h264_dpb *dpb,
                                      uint32_t *idx, uint32_t n) {
    for (uint32_t i = 1U; i < n; i++) {
        uint32_t key = idx[i];
        int32_t kp = dpb->slots[key].pic_num;
        uint32_t j = i;
        while (j > 0U && dpb->slots[idx[j - 1U]].pic_num < kp) {
            idx[j] = idx[j - 1U];
            j--;
        }
        idx[j] = key;
    }
}

static void sort_indices_asc_lt(const struct vdec_h264_dpb *dpb,
                                uint32_t *idx, uint32_t n) {
    for (uint32_t i = 1U; i < n; i++) {
        uint32_t key = idx[i];
        uint32_t kl = dpb->slots[key].long_term_pic_num;
        uint32_t j = i;
        while (j > 0U && dpb->slots[idx[j - 1U]].long_term_pic_num > kl) {
            idx[j] = idx[j - 1U];
            j--;
        }
        idx[j] = key;
    }
}

static void sort_indices_poc(const struct vdec_h264_dpb *dpb,
                             uint32_t *idx, uint32_t n, bool descending) {
    for (uint32_t i = 1U; i < n; i++) {
        uint32_t key = idx[i];
        int32_t kp = dpb->slots[key].frame_poc;
        uint32_t j = i;
        while (j > 0U) {
            int32_t pp = dpb->slots[idx[j - 1U]].frame_poc;
            if (descending ? (pp < kp) : (pp > kp)) {
                idx[j] = idx[j - 1U];
                j--;
            } else {
                break;
            }
        }
        idx[j] = key;
    }
}

void vdec_h264_dpb_build_ref_lists(struct vdec_h264_dpb *dpb,
                                   const struct vdec_h264_sps *sps,
                                   const struct vdec_h264_slice_hdr *sh,
                                   int32_t curr_poc,
                                   struct vdec_h264_ref_lists *out) {
    uint32_t st_all[VDEC_H264_MAX_DPB_SLOTS];
    uint32_t lt_all[VDEC_H264_MAX_DPB_SLOTS];
    uint32_t st_before[VDEC_H264_MAX_DPB_SLOTS];
    uint32_t st_after[VDEC_H264_MAX_DPB_SLOTS];
    uint32_t st_cnt = 0U;
    uint32_t lt_cnt = 0U;
    uint32_t before_cnt = 0U;
    uint32_t after_cnt = 0U;

    memset(out, 0, sizeof(*out));
    if (!dpb || !sps || !sh) {
        return;
    }

    update_pic_nums(dpb, sps, sh->frame_num);

    for (uint32_t i = 0U; i < VDEC_H264_MAX_DPB_SLOTS; i++) {
        const struct vdec_h264_dpb_slot *s = &dpb->slots[i];
        if (!s->in_use) {
            continue;
        }
        if (s->is_short_term) {
            st_all[st_cnt++] = i;
            if (s->frame_poc <= curr_poc) {
                st_before[before_cnt++] = i;
            } else {
                st_after[after_cnt++] = i;
            }
        } else if (s->is_long_term) {
            lt_all[lt_cnt++] = i;
        }
    }

    sort_indices_desc_pic_num(dpb, st_all, st_cnt);
    sort_indices_asc_lt(dpb, lt_all, lt_cnt);

    for (uint32_t i = 0U; i < st_cnt && out->p_l0_cnt < VDEC_H264_MAX_REF_LIST; i++) {
        fill_ref_entry(&out->p_l0[out->p_l0_cnt++], st_all[i], &dpb->slots[st_all[i]]);
    }
    for (uint32_t i = 0U; i < lt_cnt && out->p_l0_cnt < VDEC_H264_MAX_REF_LIST; i++) {
        fill_ref_entry(&out->p_l0[out->p_l0_cnt++], lt_all[i], &dpb->slots[lt_all[i]]);
    }

    sort_indices_poc(dpb, st_before, before_cnt, true);
    sort_indices_poc(dpb, st_after, after_cnt, false);

    for (uint32_t i = 0U; i < before_cnt && out->b_l0_cnt < VDEC_H264_MAX_REF_LIST; i++) {
        fill_ref_entry(&out->b_l0[out->b_l0_cnt++], st_before[i], &dpb->slots[st_before[i]]);
    }
    for (uint32_t i = 0U; i < after_cnt && out->b_l0_cnt < VDEC_H264_MAX_REF_LIST; i++) {
        fill_ref_entry(&out->b_l0[out->b_l0_cnt++], st_after[i], &dpb->slots[st_after[i]]);
    }
    for (uint32_t i = 0U; i < lt_cnt && out->b_l0_cnt < VDEC_H264_MAX_REF_LIST; i++) {
        fill_ref_entry(&out->b_l0[out->b_l0_cnt++], lt_all[i], &dpb->slots[lt_all[i]]);
    }

    for (uint32_t i = 0U; i < after_cnt && out->b_l1_cnt < VDEC_H264_MAX_REF_LIST; i++) {
        fill_ref_entry(&out->b_l1[out->b_l1_cnt++], st_after[i], &dpb->slots[st_after[i]]);
    }
    for (uint32_t i = 0U; i < before_cnt && out->b_l1_cnt < VDEC_H264_MAX_REF_LIST; i++) {
        fill_ref_entry(&out->b_l1[out->b_l1_cnt++], st_before[i], &dpb->slots[st_before[i]]);
    }
    for (uint32_t i = 0U; i < lt_cnt && out->b_l1_cnt < VDEC_H264_MAX_REF_LIST; i++) {
        fill_ref_entry(&out->b_l1[out->b_l1_cnt++], lt_all[i], &dpb->slots[lt_all[i]]);
    }

    if (out->b_l1_cnt > 1U && out->b_l1_cnt == out->b_l0_cnt) {
        bool identical = true;
        for (uint32_t i = 0U; i < out->b_l1_cnt; i++) {
            if (out->b_l1[i].dpb_idx != out->b_l0[i].dpb_idx) {
                identical = false;
                break;
            }
        }
        if (identical) {
            struct vdec_h264_ref_entry tmp = out->b_l1[0];
            out->b_l1[0] = out->b_l1[1];
            out->b_l1[1] = tmp;
        }
    }
}

void vdec_h264_dpb_apply_rplm(const struct vdec_h264_dpb *dpb,
                              const struct vdec_h264_sps *sps,
                              const struct vdec_h264_slice_hdr *sh,
                              bool is_list1,
                              struct vdec_h264_ref_entry list[VDEC_H264_MAX_REF_LIST],
                              uint32_t *list_cnt) {
    const struct vdec_h264_rplm_op *ops;
    uint32_t op_cnt;
    uint32_t max_active;
    int32_t max_pic_num;
    int32_t pic_num_pred;
    uint32_t ref_idx = 0U;

    if (!dpb || !sps || !sh || !list || !list_cnt) {
        return;
    }
    if (is_list1) {
        if (!sh->rplm_l1_flag) {
            return;
        }
        ops = sh->rplm_l1;
        op_cnt = sh->rplm_l1_count;
        max_active = (uint32_t)sh->num_ref_idx_l1_active_minus1 + 1U;
    } else {
        if (!sh->rplm_l0_flag) {
            return;
        }
        ops = sh->rplm_l0;
        op_cnt = sh->rplm_l0_count;
        max_active = (uint32_t)sh->num_ref_idx_l0_active_minus1 + 1U;
    }
    if (max_active > VDEC_H264_MAX_REF_LIST) {
        max_active = VDEC_H264_MAX_REF_LIST;
    }

    max_pic_num = 1 << (sps->log2_max_frame_num_minus4 + 4U);
    pic_num_pred = (int32_t)sh->frame_num;

    for (uint32_t k = 0U; k < op_cnt && ref_idx < max_active; k++) {
        uint8_t idc = ops[k].modification_of_pic_nums_idc;
        uint32_t val = ops[k].value;
        int32_t target_dpb = -1;

        if (idc == 0U || idc == 1U) {
            int32_t diff = (int32_t)val + 1;
            int32_t pic_num_no_wrap;
            int32_t target_pic_num;

            if (idc == 0U) {
                pic_num_no_wrap = pic_num_pred - diff;
                if (pic_num_no_wrap < 0) {
                    pic_num_no_wrap += max_pic_num;
                }
            } else {
                pic_num_no_wrap = pic_num_pred + diff;
                if (pic_num_no_wrap >= max_pic_num) {
                    pic_num_no_wrap -= max_pic_num;
                }
            }
            pic_num_pred = pic_num_no_wrap;
            target_pic_num = (pic_num_no_wrap > (int32_t)sh->frame_num) ?
                             (pic_num_no_wrap - max_pic_num) : pic_num_no_wrap;

            for (uint32_t s = 0U; s < VDEC_H264_MAX_DPB_SLOTS; s++) {
                if (dpb->slots[s].in_use && dpb->slots[s].is_short_term &&
                    dpb->slots[s].pic_num == target_pic_num) {
                    target_dpb = (int32_t)s;
                    break;
                }
            }
        } else if (idc == 2U) {
            for (uint32_t s = 0U; s < VDEC_H264_MAX_DPB_SLOTS; s++) {
                if (dpb->slots[s].in_use && dpb->slots[s].is_long_term &&
                    dpb->slots[s].long_term_pic_num == val) {
                    target_dpb = (int32_t)s;
                    break;
                }
            }
        }

        if (target_dpb < 0) {
            continue;
        }

        uint32_t cur_cnt = *list_cnt;
        uint32_t shift_end = (cur_cnt < max_active) ? cur_cnt : (max_active - 1U);
        for (uint32_t c = shift_end; c > ref_idx; c--) {
            list[c] = list[c - 1U];
        }
        fill_ref_entry(&list[ref_idx], (uint32_t)target_dpb, &dpb->slots[target_dpb]);
        if (cur_cnt < max_active) {
            cur_cnt++;
        }

        uint32_t dst_i = ref_idx + 1U;
        for (uint32_t src_i = ref_idx + 1U; src_i < cur_cnt; src_i++) {
            if (list[src_i].dpb_idx != (uint32_t)target_dpb) {
                list[dst_i++] = list[src_i];
            }
        }
        *list_cnt = dst_i;
        ref_idx++;
    }
}

static void push_output(struct vdec_h264_dpb_output *arr, uint32_t *cnt, uint32_t cap,
                        uint64_t fb_va, uint64_t timestamp, uint16_t frame_type, uint32_t flags) {
    if (!arr || !cnt || *cnt >= cap || fb_va == 0ULL) {
        return;
    }
    arr[*cnt].fb_va = fb_va;
    arr[*cnt].timestamp = timestamp;
    arr[*cnt].frame_type = frame_type;
    arr[*cnt].flags = flags;
    (*cnt)++;
}

static void reclaim_unused_slots(struct vdec_h264_dpb *dpb,
                                 struct vdec_h264_dpb_output *free_out,
                                 uint32_t *free_cnt,
                                 uint32_t free_cap) {
    for (uint32_t i = 0U; i < VDEC_H264_MAX_DPB_SLOTS; i++) {
        struct vdec_h264_dpb_slot *s = &dpb->slots[i];
        if (s->in_use && !s->is_short_term && !s->is_long_term && !s->needed_for_output) {
            push_output(free_out, free_cnt, free_cap, s->fb_va, s->timestamp, s->frame_type, 0U);
            memset(s, 0, sizeof(*s));
        }
    }
}

static bool bump_lowest_poc(struct vdec_h264_dpb *dpb,
                            struct vdec_h264_dpb_output *disp_out,
                            uint32_t *disp_cnt,
                            uint32_t disp_cap,
                            struct vdec_h264_dpb_output *free_out,
                            uint32_t *free_cnt,
                            uint32_t free_cap) {
    int32_t best_idx = -1;
    int32_t best_poc = INT32_MAX;

    for (uint32_t i = 0U; i < VDEC_H264_MAX_DPB_SLOTS; i++) {
        const struct vdec_h264_dpb_slot *s = &dpb->slots[i];
        if (s->in_use && s->needed_for_output) {
            if (best_idx < 0 || s->frame_poc < best_poc) {
                best_idx = (int32_t)i;
                best_poc = s->frame_poc;
            }
        }
    }
    if (best_idx < 0) {
        return false;
    }

    struct vdec_h264_dpb_slot *s = &dpb->slots[best_idx];
    push_output(disp_out, disp_cnt, disp_cap, s->fb_va, s->timestamp, s->frame_type, 0U);
    s->needed_for_output = false;
    reclaim_unused_slots(dpb, free_out, free_cnt, free_cap);
    return true;
}

static uint32_t count_in_use(const struct vdec_h264_dpb *dpb) {
    uint32_t n = 0U;
    for (uint32_t i = 0U; i < VDEC_H264_MAX_DPB_SLOTS; i++) {
        if (dpb->slots[i].in_use) {
            n++;
        }
    }
    return n;
}

static uint32_t count_needed_for_output(const struct vdec_h264_dpb *dpb) {
    uint32_t n = 0U;
    for (uint32_t i = 0U; i < VDEC_H264_MAX_DPB_SLOTS; i++) {
        if (dpb->slots[i].in_use && dpb->slots[i].needed_for_output) {
            n++;
        }
    }
    return n;
}

static uint32_t count_refs(const struct vdec_h264_dpb *dpb) {
    uint32_t n = 0U;
    for (uint32_t i = 0U; i < VDEC_H264_MAX_DPB_SLOTS; i++) {
        if (dpb->slots[i].in_use &&
            (dpb->slots[i].is_short_term || dpb->slots[i].is_long_term)) {
            n++;
        }
    }
    return n;
}

int vdec_h264_dpb_alloc_slot(const struct vdec_h264_dpb *dpb) {
    if (!dpb) {
        return -EINVAL;
    }
    for (uint32_t i = 0U; i < VDEC_H264_MAX_DPB_SLOTS; i++) {
        if (!dpb->slots[i].in_use) {
            return (int)i;
        }
    }
    return -ENOSPC;
}

static uint16_t slice_type_to_frame_type(uint8_t slice_type) {
    if (slice_type == 2U || slice_type == 4U) {
        return MTK_FRAME_I;
    }
    if (slice_type == 1U) {
        return MTK_FRAME_B;
    }
    return MTK_FRAME_P;
}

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
                                uint32_t free_cap) {
    bool cur_is_lt = false;
    uint32_t cur_lt_idx = 0U;
    bool has_mmco5 = false;

    if (!dpb || !sps || !sh || slot_idx < 0 || slot_idx >= (int32_t)VDEC_H264_MAX_DPB_SLOTS) {
        return;
    }

    if (sh->is_idr) {
        if (!sh->no_output_of_prior_pics_flag) {
            while (bump_lowest_poc(dpb, disp_out, disp_cnt, disp_cap,
                                   free_out, free_cnt, free_cap)) {
            }
        }
        for (uint32_t i = 0U; i < VDEC_H264_MAX_DPB_SLOTS; i++) {
            if (dpb->slots[i].in_use) {
                dpb->slots[i].is_short_term = false;
                dpb->slots[i].is_long_term = false;
                dpb->slots[i].needed_for_output = false;
            }
        }
        reclaim_unused_slots(dpb, free_out, free_cnt, free_cap);
        if (sh->long_term_reference_flag) {
            dpb->max_long_term_frame_idx = 0;
            cur_is_lt = true;
            cur_lt_idx = 0U;
        } else {
            dpb->max_long_term_frame_idx = -1;
        }
    } else if (sh->nal_ref_idc != 0U) {
        update_pic_nums(dpb, sps, sh->frame_num);

        if (sh->adaptive_ref_pic_marking_mode_flag) {
            for (uint32_t k = 0U; k < sh->mmco_count; k++) {
                uint8_t op = sh->mmco[k].op;
                uint32_t arg1 = sh->mmco[k].arg1;
                uint32_t arg2 = sh->mmco[k].arg2;

                if (op == 1U) {
                    int32_t target = (int32_t)sh->frame_num - ((int32_t)arg1 + 1);
                    for (uint32_t i = 0U; i < VDEC_H264_MAX_DPB_SLOTS; i++) {
                        if (dpb->slots[i].in_use && dpb->slots[i].is_short_term &&
                            dpb->slots[i].pic_num == target) {
                            dpb->slots[i].is_short_term = false;
                            break;
                        }
                    }
                } else if (op == 2U) {
                    for (uint32_t i = 0U; i < VDEC_H264_MAX_DPB_SLOTS; i++) {
                        if (dpb->slots[i].in_use && dpb->slots[i].is_long_term &&
                            dpb->slots[i].long_term_pic_num == arg1) {
                            dpb->slots[i].is_long_term = false;
                            break;
                        }
                    }
                } else if (op == 3U) {
                    int32_t target = (int32_t)sh->frame_num - ((int32_t)arg1 + 1);
                    for (uint32_t i = 0U; i < VDEC_H264_MAX_DPB_SLOTS; i++) {
                        if (dpb->slots[i].in_use && dpb->slots[i].is_long_term &&
                            dpb->slots[i].long_term_frame_idx == arg2) {
                            dpb->slots[i].is_long_term = false;
                        }
                    }
                    for (uint32_t i = 0U; i < VDEC_H264_MAX_DPB_SLOTS; i++) {
                        if (dpb->slots[i].in_use && dpb->slots[i].is_short_term &&
                            dpb->slots[i].pic_num == target) {
                            dpb->slots[i].is_short_term = false;
                            dpb->slots[i].is_long_term = true;
                            dpb->slots[i].long_term_frame_idx = arg2;
                            dpb->slots[i].long_term_pic_num = arg2;
                            break;
                        }
                    }
                } else if (op == 4U) {
                    dpb->max_long_term_frame_idx = (int32_t)arg1 - 1;
                    for (uint32_t i = 0U; i < VDEC_H264_MAX_DPB_SLOTS; i++) {
                        if (dpb->slots[i].in_use && dpb->slots[i].is_long_term &&
                            (int32_t)dpb->slots[i].long_term_frame_idx > dpb->max_long_term_frame_idx) {
                            dpb->slots[i].is_long_term = false;
                        }
                    }
                } else if (op == 5U) {
                    has_mmco5 = true;
                    dpb->max_long_term_frame_idx = -1;
                    for (uint32_t i = 0U; i < VDEC_H264_MAX_DPB_SLOTS; i++) {
                        if (dpb->slots[i].in_use) {
                            dpb->slots[i].is_short_term = false;
                            dpb->slots[i].is_long_term = false;
                        }
                    }
                } else if (op == 6U) {
                    for (uint32_t i = 0U; i < VDEC_H264_MAX_DPB_SLOTS; i++) {
                        if (dpb->slots[i].in_use && dpb->slots[i].is_long_term &&
                            dpb->slots[i].long_term_frame_idx == arg1) {
                            dpb->slots[i].is_long_term = false;
                        }
                    }
                    cur_is_lt = true;
                    cur_lt_idx = arg1;
                }
            }
        } else {
            uint32_t max_refs = sps->max_num_ref_frames;
            if (max_refs == 0U) {
                max_refs = 1U;
            }
            while (count_refs(dpb) >= max_refs) {
                int32_t oldest_idx = -1;
                int32_t oldest_wrap = INT32_MAX;
                for (uint32_t i = 0U; i < VDEC_H264_MAX_DPB_SLOTS; i++) {
                    if (dpb->slots[i].in_use && dpb->slots[i].is_short_term) {
                        if (oldest_idx < 0 || dpb->slots[i].frame_num_wrap < oldest_wrap) {
                            oldest_idx = (int32_t)i;
                            oldest_wrap = dpb->slots[i].frame_num_wrap;
                        }
                    }
                }
                if (oldest_idx < 0) {
                    break;
                }
                dpb->slots[oldest_idx].is_short_term = false;
            }
        }
        reclaim_unused_slots(dpb, free_out, free_cnt, free_cap);
    }

    if (has_mmco5) {
        while (bump_lowest_poc(dpb, disp_out, disp_cnt, disp_cap,
                               free_out, free_cnt, free_cap)) {
        }
    }

    {
        struct vdec_h264_dpb_slot *cur = &dpb->slots[slot_idx];
        memset(cur, 0, sizeof(*cur));
        cur->in_use = true;
        cur->is_idr = sh->is_idr;
        cur->needed_for_output = true;
        if (sh->nal_ref_idc != 0U) {
            cur->is_short_term = !cur_is_lt;
            cur->is_long_term = cur_is_lt;
            cur->long_term_frame_idx = cur_lt_idx;
            cur->long_term_pic_num = cur_lt_idx;
        }
        cur->frame_num = has_mmco5 ? 0U : sh->frame_num;
        cur->top_poc = has_mmco5 ? (top_poc - frame_poc) : top_poc;
        cur->bot_poc = has_mmco5 ? (bot_poc - frame_poc) : bot_poc;
        cur->frame_poc = has_mmco5 ? 0 : frame_poc;
        cur->mv_idx = (uint32_t)slot_idx;
        cur->fb_va = fb_va;
        cur->y_dma = y_dma;
        cur->c_dma = c_dma;
        cur->timestamp = timestamp;
        cur->frame_type = slice_type_to_frame_type(sh->slice_type);
    }

    dpb->has_prev = true;
    dpb->prev_has_mmco5 = has_mmco5;
    if (sh->nal_ref_idc != 0U) {
        dpb->prev_poc_msb = has_mmco5 ? 0 : poc_msb;
        dpb->prev_poc_lsb = has_mmco5 ? 0U : sh->pic_order_cnt_lsb;
    }
    dpb->prev_frame_num = has_mmco5 ? 0U : sh->frame_num;
    dpb->prev_frame_num_offset = has_mmco5 ? 0U : frame_num_offset;

    while (count_needed_for_output(dpb) > dpb->max_num_reorder_frames ||
           count_in_use(dpb) > dpb->max_dpb_frames) {
        if (!bump_lowest_poc(dpb, disp_out, disp_cnt, disp_cap,
                             free_out, free_cnt, free_cap)) {
            break;
        }
    }
}

void vdec_h264_dpb_drain(struct vdec_h264_dpb *dpb,
                         bool emit_display,
                         struct vdec_h264_dpb_output *disp_out,
                         uint32_t *disp_cnt,
                         uint32_t disp_cap,
                         struct vdec_h264_dpb_output *free_out,
                         uint32_t *free_cnt,
                         uint32_t free_cap) {
    if (!dpb) {
        return;
    }
    if (emit_display) {
        while (bump_lowest_poc(dpb, disp_out, disp_cnt, disp_cap,
                               free_out, free_cnt, free_cap)) {
        }
    }
    for (uint32_t i = 0U; i < VDEC_H264_MAX_DPB_SLOTS; i++) {
        if (dpb->slots[i].in_use) {
            dpb->slots[i].is_short_term = false;
            dpb->slots[i].is_long_term = false;
            dpb->slots[i].needed_for_output = false;
        }
    }
    reclaim_unused_slots(dpb, free_out, free_cnt, free_cap);
    dpb->has_prev = false;
    dpb->prev_has_mmco5 = false;
    dpb->prev_poc_msb = 0;
    dpb->prev_poc_lsb = 0U;
    dpb->prev_frame_num = 0U;
    dpb->prev_frame_num_offset = 0U;
    dpb->max_long_term_frame_idx = -1;
}
