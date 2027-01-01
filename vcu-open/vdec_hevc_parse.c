/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (C) 2026 iKKO MindOne Open VCU Project */

#include "vdec_hevc_parse.h"

#include <errno.h>
#include <limits.h>
#include <stdlib.h>
#include <string.h>

static const uint8_t k_diag_scan4[16] = {
     0,  4,  1,  8,
     5,  2, 12,  9,
     6,  3, 13, 10,
     7, 14, 11, 15
};

static const uint8_t k_diag_scan8[64] = {
     0,  8,  1, 16,  9,  2, 24, 17,
    10,  3, 32, 25, 18, 11,  4, 40,
    33, 26, 19, 12,  5, 48, 41, 34,
    27, 20, 13,  6, 56, 49, 42, 35,
    28, 21, 14,  7, 57, 50, 43, 36,
    29, 22, 15, 58, 51, 44, 37, 30,
    23, 59, 52, 45, 38, 31, 60, 53,
    46, 39, 61, 54, 47, 62, 55, 63
};

static const uint8_t k_default_4x4[16] = {
    16, 16, 16, 16,
    16, 16, 16, 16,
    16, 16, 16, 16,
    16, 16, 16, 16
};

static const uint8_t k_default_8x8_intra[64] = {
    16, 16, 16, 16, 17, 18, 21, 24,
    16, 16, 16, 16, 17, 19, 22, 25,
    16, 16, 17, 18, 20, 22, 25, 29,
    16, 16, 18, 21, 24, 27, 31, 36,
    17, 17, 20, 24, 30, 35, 41, 47,
    18, 19, 22, 27, 35, 44, 54, 65,
    21, 22, 25, 31, 41, 54, 70, 88,
    24, 25, 29, 36, 47, 65, 88, 115
};

static const uint8_t k_default_8x8_inter[64] = {
    16, 16, 16, 16, 17, 18, 20, 24,
    16, 16, 16, 17, 18, 20, 24, 25,
    16, 16, 17, 18, 20, 24, 25, 28,
    16, 17, 18, 20, 24, 25, 28, 33,
    17, 18, 20, 24, 25, 28, 33, 41,
    18, 20, 24, 25, 28, 33, 41, 54,
    20, 24, 25, 28, 33, 41, 54, 71,
    24, 25, 28, 33, 41, 54, 71, 91
};

static uint32_t hevc_ceil_log2(uint32_t v) {
    uint32_t bits = 0U;

    if (v <= 1U) {
        return 0U;
    }
    v--;
    while (v > 0U) {
        bits++;
        v >>= 1;
    }
    return bits;
}

bool vdec_hevc_nal_is_vcl(uint8_t nal_type) {
    return nal_type <= 31U;
}

bool vdec_hevc_nal_is_irap(uint8_t nal_type) {
    return nal_type >= 16U && nal_type <= 23U;
}

bool vdec_hevc_nal_is_idr(uint8_t nal_type) {
    return nal_type == VDEC_HEVC_NAL_IDR_W_RADL ||
           nal_type == VDEC_HEVC_NAL_IDR_N_LP;
}

bool vdec_hevc_nal_is_bla(uint8_t nal_type) {
    return nal_type == VDEC_HEVC_NAL_BLA_W_LP ||
           nal_type == VDEC_HEVC_NAL_BLA_W_RADL ||
           nal_type == VDEC_HEVC_NAL_BLA_N_LP;
}

bool vdec_hevc_nal_is_cra(uint8_t nal_type) {
    return nal_type == VDEC_HEVC_NAL_CRA_NUT;
}

bool vdec_hevc_nal_is_rasl(uint8_t nal_type) {
    return nal_type == VDEC_HEVC_NAL_RASL_N ||
           nal_type == VDEC_HEVC_NAL_RASL_R;
}

bool vdec_hevc_nal_is_radl(uint8_t nal_type) {
    return nal_type == VDEC_HEVC_NAL_RADL_N ||
           nal_type == VDEC_HEVC_NAL_RADL_R;
}

static bool hevc_nal_is_sublayer_nonref(uint8_t nal_type) {
    switch (nal_type) {
    case VDEC_HEVC_NAL_TRAIL_N:
    case VDEC_HEVC_NAL_TSA_N:
    case VDEC_HEVC_NAL_STSA_N:
    case VDEC_HEVC_NAL_RADL_N:
    case VDEC_HEVC_NAL_RASL_N:
    case 10U:
    case 12U:
    case 14U:
        return true;
    default:
        return false;
    }
}

void vdec_hevc_br_init(struct vdec_hevc_br *br, const uint8_t *data, size_t size) {
    if (!br) {
        return;
    }
    br->data = data;
    br->size = size;
    br->bit_pos = 0U;
    br->error = (data == NULL && size > 0U);
}

uint32_t vdec_hevc_br_u1(struct vdec_hevc_br *br) {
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

uint32_t vdec_hevc_br_u(struct vdec_hevc_br *br, uint32_t n) {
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
        val = (val << 1) | vdec_hevc_br_u1(br);
    }
    return val;
}

uint32_t vdec_hevc_br_ue(struct vdec_hevc_br *br) {
    uint32_t zeros = 0U;
    uint32_t suffix;

    while (!br->error && zeros < 32U) {
        if (vdec_hevc_br_u1(br) != 0U) {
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
    suffix = vdec_hevc_br_u(br, zeros);
    if (zeros == 31U && suffix > 0U) {
        br->error = true;
        return 0U;
    }
    return ((1U << zeros) - 1U) + suffix;
}

int32_t vdec_hevc_br_se(struct vdec_hevc_br *br) {
    uint32_t code = vdec_hevc_br_ue(br);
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

bool vdec_hevc_br_more_rbsp_data(const struct vdec_hevc_br *br) {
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

static void br_skip_bits(struct vdec_hevc_br *br, size_t n) {
    if (!br || br->error) {
        return;
    }
    if (n > br->size * 8U - br->bit_pos) {
        br->error = true;
        return;
    }
    br->bit_pos += n;
}

static bool find_hevc_annexb_sc(const uint8_t *data, size_t size, size_t from,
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

uint32_t vdec_hevc_scan_nals(const uint8_t *data, size_t size,
                             struct vdec_hevc_nal *out, uint32_t max_nals) {
    uint32_t count = 0U;
    size_t sc_off = 0U;
    size_t nal_off = 0U;
    bool have_sc;

    if (!data || !out || max_nals == 0U || size < 5U) {
        return 0U;
    }

    have_sc = find_hevc_annexb_sc(data, size, 0U, &sc_off, &nal_off);
    while (have_sc && nal_off + 2U <= size && count < max_nals) {
        size_t next_sc = size;
        size_t next_nal = size;
        bool have_next = find_hevc_annexb_sc(data, size, nal_off, &next_sc, &next_nal);
        size_t end = have_next ? next_sc : size;

        while (end > nal_off + 2U && data[end - 1U] == 0x00U) {
            end--;
        }

        if (end >= nal_off + 2U) {
            uint8_t b0 = data[nal_off];
            uint8_t b1 = data[nal_off + 1U];
            out[count].sc_offset = (uint32_t)sc_off;
            out[count].nal_offset = (uint32_t)nal_off;
            out[count].nal_size = (uint32_t)(end - nal_off);
            out[count].nal_unit_type = (uint8_t)((b0 >> 1) & 0x3FU);
            out[count].nuh_layer_id = (uint8_t)(((b0 & 1U) << 5) | ((b1 >> 3) & 0x1FU));
            out[count].nuh_temporal_id_plus1 = (uint8_t)(b1 & 0x07U);
            count++;
        }

        have_sc = have_next;
        sc_off = next_sc;
        nal_off = next_nal;
    }

    return count;
}

size_t vdec_hevc_unescape_rbsp(const uint8_t *src, size_t src_len,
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

void vdec_hevc_init_default_scaling_list(struct vdec_hevc_scaling_list *sl) {
    if (!sl) {
        return;
    }
    for (uint32_t i = 0U; i < 6U; i++) {
        memcpy(sl->sl_4x4[i], k_default_4x4, 16U);
        memcpy(sl->sl_8x8[i], (i < 3U) ? k_default_8x8_intra : k_default_8x8_inter, 64U);
        memcpy(sl->sl_16x16[i], (i < 3U) ? k_default_8x8_intra : k_default_8x8_inter, 64U);
        sl->dc_16x16[i] = 16U;
    }
    memcpy(sl->sl_32x32[0], k_default_8x8_intra, 64U);
    memcpy(sl->sl_32x32[1], k_default_8x8_inter, 64U);
    sl->dc_32x32[0] = 16U;
    sl->dc_32x32[1] = 16U;
}

void vdec_hevc_resolve_scaling_list(const struct vdec_hevc_sps *sps,
                                    const struct vdec_hevc_pps *pps,
                                    struct vdec_hevc_scaling_list *out) {
    if (!out) {
        return;
    }
    if (pps && pps->pps_scaling_list_data_present_flag) {
        *out = pps->scaling_list;
        return;
    }
    if (sps && sps->sps_scaling_list_data_present_flag) {
        *out = sps->scaling_list;
        return;
    }
    vdec_hevc_init_default_scaling_list(out);
}

static void copy_default_matrix(uint32_t size_id, uint32_t matrix_id,
                                struct vdec_hevc_scaling_list *sl) {
    if (size_id == 0U) {
        memcpy(sl->sl_4x4[matrix_id], k_default_4x4, 16U);
    } else if (size_id == 1U) {
        memcpy(sl->sl_8x8[matrix_id],
               (matrix_id < 3U) ? k_default_8x8_intra : k_default_8x8_inter, 64U);
    } else if (size_id == 2U) {
        memcpy(sl->sl_16x16[matrix_id],
               (matrix_id < 3U) ? k_default_8x8_intra : k_default_8x8_inter, 64U);
        sl->dc_16x16[matrix_id] = 16U;
    } else {
        uint32_t slot = (matrix_id == 0U) ? 0U : 1U;
        memcpy(sl->sl_32x32[slot],
               (slot == 0U) ? k_default_8x8_intra : k_default_8x8_inter, 64U);
        sl->dc_32x32[slot] = 16U;
    }
}

static void parse_scaling_list_data(struct vdec_hevc_br *br,
                                    struct vdec_hevc_scaling_list *sl) {
    vdec_hevc_init_default_scaling_list(sl);

    for (uint32_t size_id = 0U; size_id < 4U && !br->error; size_id++) {
        uint32_t step = (size_id == 3U) ? 3U : 1U;
        for (uint32_t matrix_id = 0U; matrix_id < 6U && !br->error; matrix_id += step) {
            uint32_t pred_mode = vdec_hevc_br_u1(br);
            if (!pred_mode) {
                uint32_t delta = vdec_hevc_br_ue(br);
                if (br->error) {
                    return;
                }
                if (delta == 0U) {
                    copy_default_matrix(size_id, matrix_id, sl);
                } else {
                    uint32_t delta_scaled = delta * step;
                    if (delta_scaled > matrix_id) {
                        br->error = true;
                        return;
                    }
                    uint32_t ref_id = matrix_id - delta_scaled;
                    if (size_id == 0U) {
                        memcpy(sl->sl_4x4[matrix_id], sl->sl_4x4[ref_id], 16U);
                    } else if (size_id == 1U) {
                        memcpy(sl->sl_8x8[matrix_id], sl->sl_8x8[ref_id], 64U);
                    } else if (size_id == 2U) {
                        memcpy(sl->sl_16x16[matrix_id], sl->sl_16x16[ref_id], 64U);
                        sl->dc_16x16[matrix_id] = sl->dc_16x16[ref_id];
                    } else {
                        uint32_t dst_slot = (matrix_id == 0U) ? 0U : 1U;
                        uint32_t src_slot = (ref_id == 0U) ? 0U : 1U;
                        memcpy(sl->sl_32x32[dst_slot], sl->sl_32x32[src_slot], 64U);
                        sl->dc_32x32[dst_slot] = sl->dc_32x32[src_slot];
                    }
                }
            } else {
                int32_t next_coef = 8;
                uint32_t coef_num = (size_id == 0U) ? 16U : 64U;
                const uint8_t *scan = (size_id == 0U) ? k_diag_scan4 : k_diag_scan8;
                uint8_t *dst;

                if (size_id > 1U) {
                    int32_t dc_m8 = vdec_hevc_br_se(br);
                    if (br->error || dc_m8 < -7 || dc_m8 > 247) {
                        br->error = true;
                        return;
                    }
                    next_coef = dc_m8 + 8;
                    if (size_id == 2U) {
                        sl->dc_16x16[matrix_id] = (uint8_t)next_coef;
                    } else {
                        sl->dc_32x32[(matrix_id == 0U) ? 0U : 1U] = (uint8_t)next_coef;
                    }
                }

                if (size_id == 0U) {
                    dst = sl->sl_4x4[matrix_id];
                } else if (size_id == 1U) {
                    dst = sl->sl_8x8[matrix_id];
                } else if (size_id == 2U) {
                    dst = sl->sl_16x16[matrix_id];
                } else {
                    dst = sl->sl_32x32[(matrix_id == 0U) ? 0U : 1U];
                }

                for (uint32_t i = 0U; i < coef_num && !br->error; i++) {
                    int32_t delta_coef = vdec_hevc_br_se(br);
                    if (br->error || delta_coef < -128 || delta_coef > 127) {
                        br->error = true;
                        return;
                    }
                    next_coef = (next_coef + delta_coef + 256) & 0xFF;
                    if (next_coef == 0) {
                        next_coef = 1;
                    }
                    dst[scan[i]] = (uint8_t)next_coef;
                }
            }
        }
    }
}

static void parse_profile_tier_level(struct vdec_hevc_br *br,
                                     bool profile_present,
                                     uint8_t max_sub_layers_minus1,
                                     struct vdec_hevc_ptl *ptl) {
    uint8_t sub_profile_present[8];
    uint8_t sub_level_present[8];

    memset(sub_profile_present, 0, sizeof(sub_profile_present));
    memset(sub_level_present, 0, sizeof(sub_level_present));

    if (profile_present) {
        ptl->general_profile_space = (uint8_t)vdec_hevc_br_u(br, 2U);
        ptl->general_tier_flag = (uint8_t)vdec_hevc_br_u1(br);
        ptl->general_profile_idc = (uint8_t)vdec_hevc_br_u(br, 5U);
        ptl->general_profile_compatibility_flags = vdec_hevc_br_u(br, 32U);
        ptl->general_progressive_source_flag = (uint8_t)vdec_hevc_br_u1(br);
        ptl->general_interlaced_source_flag = (uint8_t)vdec_hevc_br_u1(br);
        ptl->general_non_packed_constraint_flag = (uint8_t)vdec_hevc_br_u1(br);
        ptl->general_frame_only_constraint_flag = (uint8_t)vdec_hevc_br_u1(br);
        br_skip_bits(br, 44U);
    }
    ptl->general_level_idc = (uint8_t)vdec_hevc_br_u(br, 8U);

    for (uint32_t i = 0U; i < max_sub_layers_minus1 && i < 8U && !br->error; i++) {
        sub_profile_present[i] = (uint8_t)vdec_hevc_br_u1(br);
        sub_level_present[i] = (uint8_t)vdec_hevc_br_u1(br);
    }
    if (max_sub_layers_minus1 > 0U) {
        for (uint32_t i = max_sub_layers_minus1; i < 8U && !br->error; i++) {
            br_skip_bits(br, 2U);
        }
    }
    for (uint32_t i = 0U; i < max_sub_layers_minus1 && i < 8U && !br->error; i++) {
        if (sub_profile_present[i]) {
            br_skip_bits(br, 88U);
        }
        if (sub_level_present[i]) {
            br_skip_bits(br, 8U);
        }
    }
}

static int parse_st_rps(struct vdec_hevc_br *br,
                        uint32_t st_rps_idx,
                        uint32_t num_st_rps,
                        const struct vdec_hevc_st_rps *rps_list,
                        struct vdec_hevc_st_rps *out) {
    memset(out, 0, sizeof(*out));

    if (st_rps_idx != 0U) {
        out->inter_ref_pic_set_prediction_flag = (uint8_t)vdec_hevc_br_u1(br);
    }

    if (out->inter_ref_pic_set_prediction_flag) {
        uint32_t delta_idx_m1 = 0U;
        uint32_t ref_idx;
        int32_t delta_rps;
        const struct vdec_hevc_st_rps *ref;
        uint32_t num_ref_pocs;
        uint32_t n_neg = 0U;
        uint32_t n_pos = 0U;

        if (st_rps_idx == num_st_rps) {
            delta_idx_m1 = vdec_hevc_br_ue(br);
        }
        out->delta_idx_minus1 = delta_idx_m1;
        out->delta_rps_sign = (uint8_t)vdec_hevc_br_u1(br);
        out->abs_delta_rps_minus1 = vdec_hevc_br_ue(br);
        if (br->error || delta_idx_m1 + 1U > st_rps_idx) {
            return -EINVAL;
        }
        ref_idx = st_rps_idx - (delta_idx_m1 + 1U);
        if (!rps_list || ref_idx >= num_st_rps) {
            return -EINVAL;
        }
        ref = &rps_list[ref_idx];
        num_ref_pocs = ref->num_delta_pocs;
        if (num_ref_pocs > VDEC_HEVC_MAX_REFS) {
            return -EINVAL;
        }
        out->num_delta_pocs_ref_rps = (uint8_t)num_ref_pocs;
        delta_rps = (1 - 2 * (int32_t)out->delta_rps_sign) *
                    ((int32_t)out->abs_delta_rps_minus1 + 1);

        for (uint32_t j = 0U; j <= num_ref_pocs && !br->error; j++) {
            uint8_t used = (uint8_t)vdec_hevc_br_u1(br);
            uint8_t use_delta = used ? 1U : (uint8_t)vdec_hevc_br_u1(br);
            out->raw_used_by_curr[j] = used;
            out->raw_use_delta[j] = use_delta;
        }
        if (br->error) {
            return -EINVAL;
        }

        for (int32_t j = (int32_t)ref->num_positive_pics - 1; j >= 0; j--) {
            uint32_t idx = (uint32_t)ref->num_negative_pics + (uint32_t)j;
            int32_t dpoc = ref->delta_poc_s1[j] + delta_rps;
            if (dpoc < 0 && out->raw_use_delta[idx]) {
                if (n_neg >= VDEC_HEVC_MAX_REFS) {
                    return -EINVAL;
                }
                out->delta_poc_s0[n_neg] = dpoc;
                out->used_by_curr_pic_s0[n_neg] = out->raw_used_by_curr[idx];
                n_neg++;
            }
        }
        if (delta_rps < 0 && out->raw_use_delta[num_ref_pocs]) {
            if (n_neg >= VDEC_HEVC_MAX_REFS) {
                return -EINVAL;
            }
            out->delta_poc_s0[n_neg] = delta_rps;
            out->used_by_curr_pic_s0[n_neg] = out->raw_used_by_curr[num_ref_pocs];
            n_neg++;
        }
        for (uint32_t j = 0U; j < ref->num_negative_pics; j++) {
            int32_t dpoc = ref->delta_poc_s0[j] + delta_rps;
            if (dpoc < 0 && out->raw_use_delta[j]) {
                if (n_neg >= VDEC_HEVC_MAX_REFS) {
                    return -EINVAL;
                }
                out->delta_poc_s0[n_neg] = dpoc;
                out->used_by_curr_pic_s0[n_neg] = out->raw_used_by_curr[j];
                n_neg++;
            }
        }

        for (int32_t j = (int32_t)ref->num_negative_pics - 1; j >= 0; j--) {
            int32_t dpoc = ref->delta_poc_s0[j] + delta_rps;
            if (dpoc > 0 && out->raw_use_delta[j]) {
                if (n_pos >= VDEC_HEVC_MAX_REFS) {
                    return -EINVAL;
                }
                out->delta_poc_s1[n_pos] = dpoc;
                out->used_by_curr_pic_s1[n_pos] = out->raw_used_by_curr[j];
                n_pos++;
            }
        }
        if (delta_rps > 0 && out->raw_use_delta[num_ref_pocs]) {
            if (n_pos >= VDEC_HEVC_MAX_REFS) {
                return -EINVAL;
            }
            out->delta_poc_s1[n_pos] = delta_rps;
            out->used_by_curr_pic_s1[n_pos] = out->raw_used_by_curr[num_ref_pocs];
            n_pos++;
        }
        for (uint32_t j = 0U; j < ref->num_positive_pics; j++) {
            uint32_t idx = (uint32_t)ref->num_negative_pics + j;
            int32_t dpoc = ref->delta_poc_s1[j] + delta_rps;
            if (dpoc > 0 && out->raw_use_delta[idx]) {
                if (n_pos >= VDEC_HEVC_MAX_REFS) {
                    return -EINVAL;
                }
                out->delta_poc_s1[n_pos] = dpoc;
                out->used_by_curr_pic_s1[n_pos] = out->raw_used_by_curr[idx];
                n_pos++;
            }
        }

        if (n_neg + n_pos > VDEC_HEVC_MAX_REFS) {
            return -EINVAL;
        }
        out->num_negative_pics = (uint8_t)n_neg;
        out->num_positive_pics = (uint8_t)n_pos;
        out->num_delta_pocs = (uint8_t)(n_neg + n_pos);
    } else {
        uint32_t n_neg = vdec_hevc_br_ue(br);
        uint32_t n_pos = vdec_hevc_br_ue(br);
        int32_t prev = 0;

        if (br->error || n_neg > VDEC_HEVC_MAX_REFS || n_pos > VDEC_HEVC_MAX_REFS ||
            n_neg + n_pos > VDEC_HEVC_MAX_REFS) {
            return -EINVAL;
        }
        out->num_negative_pics = (uint8_t)n_neg;
        out->num_positive_pics = (uint8_t)n_pos;
        out->num_delta_pocs = (uint8_t)(n_neg + n_pos);

        for (uint32_t i = 0U; i < n_neg && !br->error; i++) {
            uint32_t d = vdec_hevc_br_ue(br);
            uint8_t u = (uint8_t)vdec_hevc_br_u1(br);
            prev -= (int32_t)(d + 1U);
            out->delta_poc_s0[i] = prev;
            out->used_by_curr_pic_s0[i] = u;
        }
        prev = 0;
        for (uint32_t i = 0U; i < n_pos && !br->error; i++) {
            uint32_t d = vdec_hevc_br_ue(br);
            uint8_t u = (uint8_t)vdec_hevc_br_u1(br);
            prev += (int32_t)(d + 1U);
            out->delta_poc_s1[i] = prev;
            out->used_by_curr_pic_s1[i] = u;
        }
        if (br->error) {
            return -EINVAL;
        }
    }

    return 0;
}

static void parse_vui_params(struct vdec_hevc_br *br, struct vdec_hevc_sps *sps) {
    uint32_t aspect_present = vdec_hevc_br_u1(br);

    if (aspect_present) {
        uint32_t idc = vdec_hevc_br_u(br, 8U);
        if (idc == 255U) {
            br_skip_bits(br, 32U);
        }
    }
    if (vdec_hevc_br_u1(br)) {
        (void)vdec_hevc_br_u1(br);
    }
    if (vdec_hevc_br_u1(br)) {
        (void)vdec_hevc_br_u(br, 3U);
        sps->video_full_range_flag = (uint8_t)vdec_hevc_br_u1(br);
        sps->colour_description_present_flag = (uint8_t)vdec_hevc_br_u1(br);
        if (sps->colour_description_present_flag) {
            sps->colour_primaries = (uint8_t)vdec_hevc_br_u(br, 8U);
            sps->transfer_characteristics = (uint8_t)vdec_hevc_br_u(br, 8U);
            sps->matrix_coeffs = (uint8_t)vdec_hevc_br_u(br, 8U);
        }
    }
    if (vdec_hevc_br_u1(br)) {
        (void)vdec_hevc_br_ue(br);
        (void)vdec_hevc_br_ue(br);
    }
    (void)vdec_hevc_br_u1(br);
    (void)vdec_hevc_br_u1(br);
    (void)vdec_hevc_br_u1(br);
    if (vdec_hevc_br_u1(br)) {
        (void)vdec_hevc_br_ue(br);
        (void)vdec_hevc_br_ue(br);
        (void)vdec_hevc_br_ue(br);
        (void)vdec_hevc_br_ue(br);
    }
    sps->vui_timing_info_present_flag = (uint8_t)vdec_hevc_br_u1(br);
    if (sps->vui_timing_info_present_flag) {
        sps->vui_num_units_in_tick = vdec_hevc_br_u(br, 32U);
        sps->vui_time_scale = vdec_hevc_br_u(br, 32U);
    }
}

int vdec_hevc_parse_vps(const uint8_t *nal, size_t nal_size, struct vdec_hevc_vps *out) {
    uint8_t rbsp[1024];
    size_t rbsp_len;
    struct vdec_hevc_br br;
    struct vdec_hevc_vps vps;
    uint8_t nal_type;
    uint32_t max_sub;
    uint32_t start_i;
    uint32_t num_layer_sets_m1;
    uint32_t max_layer_id;

    if (!nal || !out || nal_size < 4U) {
        return -EINVAL;
    }
    nal_type = (uint8_t)((nal[0] >> 1) & 0x3FU);
    if (nal_type != VDEC_HEVC_NAL_VPS) {
        return -EINVAL;
    }

    rbsp_len = vdec_hevc_unescape_rbsp(nal + 2U, nal_size - 2U, rbsp, sizeof(rbsp));
    if (rbsp_len < 4U) {
        return -EINVAL;
    }

    memset(&vps, 0, sizeof(vps));
    vdec_hevc_br_init(&br, rbsp, rbsp_len);

    vps.vps_id = (uint8_t)vdec_hevc_br_u(&br, 4U);
    (void)vdec_hevc_br_u(&br, 2U);
    vps.vps_max_layers_minus1 = (uint8_t)vdec_hevc_br_u(&br, 6U);
    max_sub = vdec_hevc_br_u(&br, 3U);
    if (br.error || max_sub >= VDEC_HEVC_MAX_SUB_LAYERS) {
        return -EINVAL;
    }
    vps.vps_max_sub_layers_minus1 = (uint8_t)max_sub;
    vps.vps_temporal_id_nesting_flag = (uint8_t)vdec_hevc_br_u1(&br);
    br_skip_bits(&br, 16U);

    parse_profile_tier_level(&br, true, vps.vps_max_sub_layers_minus1, &vps.ptl);
    vps.vps_sub_layer_ordering_info_present_flag = (uint8_t)vdec_hevc_br_u1(&br);
    start_i = vps.vps_sub_layer_ordering_info_present_flag ? 0U : max_sub;
    for (uint32_t i = start_i; i <= max_sub && !br.error; i++) {
        vps.vps_max_dec_pic_buffering_minus1[i] = vdec_hevc_br_ue(&br);
        vps.vps_max_num_reorder_pics[i] = vdec_hevc_br_ue(&br);
        vps.vps_max_latency_increase_plus1[i] = vdec_hevc_br_ue(&br);
    }
    max_layer_id = vdec_hevc_br_u(&br, 6U);
    num_layer_sets_m1 = vdec_hevc_br_ue(&br);
    for (uint32_t i = 1U; i <= num_layer_sets_m1 && i < 1024U && !br.error; i++) {
        br_skip_bits(&br, max_layer_id + 1U);
    }
    if (!br.error) {
        vps.vps_timing_info_present_flag = (uint8_t)vdec_hevc_br_u1(&br);
        if (vps.vps_timing_info_present_flag) {
            vps.vps_num_units_in_tick = vdec_hevc_br_u(&br, 32U);
            vps.vps_time_scale = vdec_hevc_br_u(&br, 32U);
        }
    }

    if (br.error) {
        return -EINVAL;
    }
    vps.valid = true;
    *out = vps;
    return 0;
}

int vdec_hevc_parse_sps(const uint8_t *nal, size_t nal_size, struct vdec_hevc_sps *out) {
    uint8_t rbsp[4096];
    size_t rbsp_len;
    struct vdec_hevc_br br;
    struct vdec_hevc_sps sps;
    uint8_t nal_type;
    uint32_t max_sub;
    uint32_t sps_id;
    uint32_t cf;
    uint32_t bd_y;
    uint32_t bd_c;
    uint32_t poc_lsb_m4;
    uint32_t start_i;
    uint32_t min_cb_m3;
    uint32_t diff_cb;
    uint32_t min_tb_m2;
    uint32_t diff_tb;
    uint32_t depth_inter;
    uint32_t depth_intra;
    uint32_t num_st_rps;
    uint32_t ctb_log2;

    if (!nal || !out || nal_size < 4U) {
        return -EINVAL;
    }
    nal_type = (uint8_t)((nal[0] >> 1) & 0x3FU);
    if (nal_type != VDEC_HEVC_NAL_SPS) {
        return -EINVAL;
    }

    rbsp_len = vdec_hevc_unescape_rbsp(nal + 2U, nal_size - 2U, rbsp, sizeof(rbsp));
    if (rbsp_len < 4U) {
        return -EINVAL;
    }

    memset(&sps, 0, sizeof(sps));
    sps.colour_primaries = 2U;
    sps.transfer_characteristics = 2U;
    sps.matrix_coeffs = 2U;
    sps.pcm_sample_bit_depth_luma_minus1 = 7U;
    sps.pcm_sample_bit_depth_chroma_minus1 = 7U;
    sps.log2_min_pcm_cb = 4U;
    sps.log2_max_pcm_cb = 5U;
    vdec_hevc_init_default_scaling_list(&sps.scaling_list);

    vdec_hevc_br_init(&br, rbsp, rbsp_len);

    sps.vps_id = (uint8_t)vdec_hevc_br_u(&br, 4U);
    max_sub = vdec_hevc_br_u(&br, 3U);
    if (br.error || max_sub >= VDEC_HEVC_MAX_SUB_LAYERS) {
        return -EINVAL;
    }
    sps.sps_max_sub_layers_minus1 = (uint8_t)max_sub;
    sps.sps_temporal_id_nesting_flag = (uint8_t)vdec_hevc_br_u1(&br);

    parse_profile_tier_level(&br, true, sps.sps_max_sub_layers_minus1, &sps.ptl);

    sps_id = vdec_hevc_br_ue(&br);
    if (br.error || sps_id >= VDEC_HEVC_MAX_SPS) {
        return -EINVAL;
    }
    sps.sps_id = (uint8_t)sps_id;

    cf = vdec_hevc_br_ue(&br);
    if (br.error || cf > 3U) {
        return -EINVAL;
    }
    sps.chroma_format_idc = (uint8_t)cf;
    if (cf == 3U) {
        sps.separate_colour_plane_flag = (uint8_t)vdec_hevc_br_u1(&br);
    }

    sps.pic_width_in_luma_samples = vdec_hevc_br_ue(&br);
    sps.pic_height_in_luma_samples = vdec_hevc_br_ue(&br);
    sps.conformance_window_flag = (uint8_t)vdec_hevc_br_u1(&br);
    if (sps.conformance_window_flag) {
        sps.conf_win_left_offset = vdec_hevc_br_ue(&br);
        sps.conf_win_right_offset = vdec_hevc_br_ue(&br);
        sps.conf_win_top_offset = vdec_hevc_br_ue(&br);
        sps.conf_win_bottom_offset = vdec_hevc_br_ue(&br);
    }

    bd_y = vdec_hevc_br_ue(&br);
    bd_c = vdec_hevc_br_ue(&br);
    poc_lsb_m4 = vdec_hevc_br_ue(&br);
    if (br.error || bd_y > 8U || bd_c > 8U || poc_lsb_m4 > 12U) {
        return -EINVAL;
    }
    sps.bit_depth_luma_minus8 = (uint8_t)bd_y;
    sps.bit_depth_chroma_minus8 = (uint8_t)bd_c;
    sps.log2_max_pic_order_cnt_lsb_minus4 = (uint8_t)poc_lsb_m4;

    sps.sps_sub_layer_ordering_info_present_flag = (uint8_t)vdec_hevc_br_u1(&br);
    start_i = sps.sps_sub_layer_ordering_info_present_flag ? 0U : max_sub;
    for (uint32_t i = start_i; i <= max_sub && !br.error; i++) {
        sps.sps_max_dec_pic_buffering_minus1[i] = vdec_hevc_br_ue(&br);
        sps.sps_max_num_reorder_pics[i] = vdec_hevc_br_ue(&br);
        sps.sps_max_latency_increase_plus1[i] = vdec_hevc_br_ue(&br);
    }

    min_cb_m3 = vdec_hevc_br_ue(&br);
    diff_cb = vdec_hevc_br_ue(&br);
    min_tb_m2 = vdec_hevc_br_ue(&br);
    diff_tb = vdec_hevc_br_ue(&br);
    depth_inter = vdec_hevc_br_ue(&br);
    depth_intra = vdec_hevc_br_ue(&br);
    if (br.error || min_cb_m3 > 3U || diff_cb > 3U ||
        min_cb_m3 + diff_cb + 3U < 4U || min_cb_m3 + diff_cb + 3U > 6U ||
        min_tb_m2 > 3U || diff_tb > 3U || min_tb_m2 + diff_tb + 2U > 5U ||
        depth_inter > 4U || depth_intra > 4U) {
        return -EINVAL;
    }
    sps.log2_min_luma_coding_block_size_minus3 = (uint8_t)min_cb_m3;
    sps.log2_diff_max_min_luma_coding_block_size = (uint8_t)diff_cb;
    sps.log2_min_luma_transform_block_size_minus2 = (uint8_t)min_tb_m2;
    sps.log2_diff_max_min_luma_transform_block_size = (uint8_t)diff_tb;
    sps.max_transform_hierarchy_depth_inter = (uint8_t)depth_inter;
    sps.max_transform_hierarchy_depth_intra = (uint8_t)depth_intra;

    sps.scaling_list_enabled_flag = (uint8_t)vdec_hevc_br_u1(&br);
    if (sps.scaling_list_enabled_flag) {
        sps.sps_scaling_list_data_present_flag = (uint8_t)vdec_hevc_br_u1(&br);
        if (sps.sps_scaling_list_data_present_flag) {
            parse_scaling_list_data(&br, &sps.scaling_list);
        }
    }

    sps.amp_enabled_flag = (uint8_t)vdec_hevc_br_u1(&br);
    sps.sample_adaptive_offset_enabled_flag = (uint8_t)vdec_hevc_br_u1(&br);
    sps.pcm_enabled_flag = (uint8_t)vdec_hevc_br_u1(&br);
    if (sps.pcm_enabled_flag) {
        uint32_t min_pcm_m3;
        uint32_t diff_pcm;
        sps.pcm_sample_bit_depth_luma_minus1 = (uint8_t)vdec_hevc_br_u(&br, 4U);
        sps.pcm_sample_bit_depth_chroma_minus1 = (uint8_t)vdec_hevc_br_u(&br, 4U);
        min_pcm_m3 = vdec_hevc_br_ue(&br);
        diff_pcm = vdec_hevc_br_ue(&br);
        sps.pcm_loop_filter_disabled_flag = (uint8_t)vdec_hevc_br_u1(&br);
        if (br.error || min_pcm_m3 > 2U || min_pcm_m3 + diff_pcm > 2U) {
            return -EINVAL;
        }
        sps.log2_min_pcm_luma_coding_block_size_minus3 = (uint8_t)min_pcm_m3;
        sps.log2_diff_max_min_pcm_luma_coding_block_size = (uint8_t)diff_pcm;
        sps.log2_min_pcm_cb = (uint8_t)(min_pcm_m3 + 3U);
        sps.log2_max_pcm_cb = (uint8_t)(min_pcm_m3 + diff_pcm + 3U);
    }

    num_st_rps = vdec_hevc_br_ue(&br);
    if (br.error || num_st_rps > VDEC_HEVC_MAX_ST_RPS) {
        return -EINVAL;
    }
    sps.num_short_term_ref_pic_sets = (uint8_t)num_st_rps;
    for (uint32_t i = 0U; i < num_st_rps; i++) {
        if (parse_st_rps(&br, i, num_st_rps, sps.st_rps, &sps.st_rps[i]) != 0) {
            return -EINVAL;
        }
    }

    sps.long_term_ref_pics_present_flag = (uint8_t)vdec_hevc_br_u1(&br);
    if (sps.long_term_ref_pics_present_flag) {
        uint32_t num_lt = vdec_hevc_br_ue(&br);
        uint32_t poc_bits = sps.log2_max_pic_order_cnt_lsb_minus4 + 4U;
        if (br.error || num_lt > VDEC_HEVC_MAX_LT_SPS) {
            return -EINVAL;
        }
        sps.num_long_term_ref_pics_sps = (uint8_t)num_lt;
        for (uint32_t i = 0U; i < num_lt && !br.error; i++) {
            sps.lt_ref_pic_poc_lsb_sps[i] = vdec_hevc_br_u(&br, poc_bits);
            sps.used_by_curr_pic_lt_sps_flag[i] = (uint8_t)vdec_hevc_br_u1(&br);
        }
    }

    sps.sps_temporal_mvp_enabled_flag = (uint8_t)vdec_hevc_br_u1(&br);
    sps.strong_intra_smoothing_enabled_flag = (uint8_t)vdec_hevc_br_u1(&br);
    sps.vui_parameters_present_flag = (uint8_t)vdec_hevc_br_u1(&br);
    if (sps.vui_parameters_present_flag && !br.error) {
        parse_vui_params(&br, &sps);
    }

    if (br.error) {
        return -EINVAL;
    }

    if (sps.pic_width_in_luma_samples < 16U || sps.pic_height_in_luma_samples < 16U) {
        return -EINVAL;
    }
    if (sps.chroma_format_idc != 1U || sps.separate_colour_plane_flag != 0U) {
        return -ENOTSUP;
    }
    if (!((sps.bit_depth_luma_minus8 == 0U && sps.bit_depth_chroma_minus8 == 0U) ||
          (sps.bit_depth_luma_minus8 == 2U && sps.bit_depth_chroma_minus8 == 2U))) {
        return -ENOTSUP;
    }
    if (sps.pic_width_in_luma_samples > 4096U ||
        sps.pic_height_in_luma_samples > 2176U ||
        (uint64_t)sps.pic_width_in_luma_samples * (uint64_t)sps.pic_height_in_luma_samples >
        4096ULL * 2176ULL) {
        return -ENOTSUP;
    }

    ctb_log2 = (uint32_t)sps.log2_min_luma_coding_block_size_minus3 +
               (uint32_t)sps.log2_diff_max_min_luma_coding_block_size + 3U;
    sps.ctb_log2_size_y = ctb_log2;
    sps.ctb_size_y = 1U << ctb_log2;
    sps.pic_width_in_ctbs_y = (sps.pic_width_in_luma_samples + sps.ctb_size_y - 1U) >> ctb_log2;
    sps.pic_height_in_ctbs_y = (sps.pic_height_in_luma_samples + sps.ctb_size_y - 1U) >> ctb_log2;
    sps.valid = true;
    *out = sps;
    return 0;
}

int vdec_hevc_parse_pps(const uint8_t *nal, size_t nal_size,
                        const struct vdec_hevc_sps sps_table[VDEC_HEVC_MAX_SPS],
                        struct vdec_hevc_pps *out) {
    uint8_t rbsp[2048];
    size_t rbsp_len;
    struct vdec_hevc_br br;
    struct vdec_hevc_pps pps;
    uint8_t nal_type;
    uint32_t pps_id;
    uint32_t sps_id;
    uint32_t l0_m1;
    uint32_t l1_m1;
    int32_t init_qp_m26;
    int32_t cb_off;
    int32_t cr_off;
    uint32_t par_m2;

    if (!nal || !out || nal_size < 3U) {
        return -EINVAL;
    }
    nal_type = (uint8_t)((nal[0] >> 1) & 0x3FU);
    if (nal_type != VDEC_HEVC_NAL_PPS) {
        return -EINVAL;
    }

    rbsp_len = vdec_hevc_unescape_rbsp(nal + 2U, nal_size - 2U, rbsp, sizeof(rbsp));
    if (rbsp_len == 0U) {
        return -EINVAL;
    }

    memset(&pps, 0, sizeof(pps));
    pps.uniform_spacing_flag = 1U;
    pps.loop_filter_across_tiles_enabled_flag = 1U;
    vdec_hevc_init_default_scaling_list(&pps.scaling_list);

    vdec_hevc_br_init(&br, rbsp, rbsp_len);

    pps_id = vdec_hevc_br_ue(&br);
    sps_id = vdec_hevc_br_ue(&br);
    if (br.error || pps_id >= VDEC_HEVC_MAX_PPS || sps_id >= VDEC_HEVC_MAX_SPS) {
        return -EINVAL;
    }
    pps.pps_id = (uint8_t)pps_id;
    pps.sps_id = (uint8_t)sps_id;

    pps.dependent_slice_segments_enabled_flag = (uint8_t)vdec_hevc_br_u1(&br);
    pps.output_flag_present_flag = (uint8_t)vdec_hevc_br_u1(&br);
    pps.num_extra_slice_header_bits = (uint8_t)vdec_hevc_br_u(&br, 3U);
    pps.sign_data_hiding_enabled_flag = (uint8_t)vdec_hevc_br_u1(&br);
    pps.cabac_init_present_flag = (uint8_t)vdec_hevc_br_u1(&br);

    l0_m1 = vdec_hevc_br_ue(&br);
    l1_m1 = vdec_hevc_br_ue(&br);
    init_qp_m26 = vdec_hevc_br_se(&br);
    if (br.error || l0_m1 >= 15U || l1_m1 >= 15U || init_qp_m26 < -38 || init_qp_m26 > 25) {
        return -EINVAL;
    }
    pps.num_ref_idx_l0_default_active_minus1 = (uint8_t)l0_m1;
    pps.num_ref_idx_l1_default_active_minus1 = (uint8_t)l1_m1;
    pps.init_qp_minus26 = (int8_t)init_qp_m26;

    pps.constrained_intra_pred_flag = (uint8_t)vdec_hevc_br_u1(&br);
    pps.transform_skip_enabled_flag = (uint8_t)vdec_hevc_br_u1(&br);
    pps.cu_qp_delta_enabled_flag = (uint8_t)vdec_hevc_br_u1(&br);
    if (pps.cu_qp_delta_enabled_flag) {
        uint32_t d = vdec_hevc_br_ue(&br);
        if (br.error || d > 6U) {
            return -EINVAL;
        }
        pps.diff_cu_qp_delta_depth = (uint8_t)d;
    }

    cb_off = vdec_hevc_br_se(&br);
    cr_off = vdec_hevc_br_se(&br);
    if (br.error || cb_off < -12 || cb_off > 12 || cr_off < -12 || cr_off > 12) {
        return -EINVAL;
    }
    pps.pps_cb_qp_offset = (int8_t)cb_off;
    pps.pps_cr_qp_offset = (int8_t)cr_off;
    pps.pps_slice_chroma_qp_offsets_present_flag = (uint8_t)vdec_hevc_br_u1(&br);
    pps.weighted_pred_flag = (uint8_t)vdec_hevc_br_u1(&br);
    pps.weighted_bipred_flag = (uint8_t)vdec_hevc_br_u1(&br);
    pps.transquant_bypass_enabled_flag = (uint8_t)vdec_hevc_br_u1(&br);
    pps.tiles_enabled_flag = (uint8_t)vdec_hevc_br_u1(&br);
    pps.entropy_coding_sync_enabled_flag = (uint8_t)vdec_hevc_br_u1(&br);

    if (pps.tiles_enabled_flag) {
        uint32_t cols_m1 = vdec_hevc_br_ue(&br);
        uint32_t rows_m1 = vdec_hevc_br_ue(&br);
        if (br.error || cols_m1 >= VDEC_HEVC_MAX_TILE_COLS || rows_m1 >= VDEC_HEVC_MAX_TILE_ROWS) {
            return -EINVAL;
        }
        pps.num_tile_columns_minus1 = (uint8_t)cols_m1;
        pps.num_tile_rows_minus1 = (uint8_t)rows_m1;
        pps.uniform_spacing_flag = (uint8_t)vdec_hevc_br_u1(&br);
        if (!pps.uniform_spacing_flag) {
            for (uint32_t i = 0U; i < cols_m1 && !br.error; i++) {
                uint32_t cw = vdec_hevc_br_ue(&br);
                if (cw > 1024U) {
                    return -EINVAL;
                }
                pps.column_width_minus1[i] = (uint16_t)cw;
            }
            for (uint32_t i = 0U; i < rows_m1 && !br.error; i++) {
                uint32_t rh = vdec_hevc_br_ue(&br);
                if (rh > 1024U) {
                    return -EINVAL;
                }
                pps.row_height_minus1[i] = (uint16_t)rh;
            }
        }
        pps.loop_filter_across_tiles_enabled_flag = (uint8_t)vdec_hevc_br_u1(&br);
    }

    pps.pps_loop_filter_across_slices_enabled_flag = (uint8_t)vdec_hevc_br_u1(&br);
    pps.deblocking_filter_control_present_flag = (uint8_t)vdec_hevc_br_u1(&br);
    if (pps.deblocking_filter_control_present_flag) {
        pps.deblocking_filter_override_enabled_flag = (uint8_t)vdec_hevc_br_u1(&br);
        pps.pps_deblocking_filter_disabled_flag = (uint8_t)vdec_hevc_br_u1(&br);
        if (!pps.pps_deblocking_filter_disabled_flag) {
            int32_t beta = vdec_hevc_br_se(&br);
            int32_t tc = vdec_hevc_br_se(&br);
            if (br.error || beta < -6 || beta > 6 || tc < -6 || tc > 6) {
                return -EINVAL;
            }
            pps.pps_beta_offset_div2 = (int8_t)beta;
            pps.pps_tc_offset_div2 = (int8_t)tc;
        }
    }

    pps.pps_scaling_list_data_present_flag = (uint8_t)vdec_hevc_br_u1(&br);
    if (pps.pps_scaling_list_data_present_flag) {
        parse_scaling_list_data(&br, &pps.scaling_list);
    }

    pps.lists_modification_present_flag = (uint8_t)vdec_hevc_br_u1(&br);
    par_m2 = vdec_hevc_br_ue(&br);
    if (br.error || par_m2 > 4U) {
        return -EINVAL;
    }
    pps.log2_parallel_merge_level_minus2 = (uint8_t)par_m2;
    pps.slice_segment_header_extension_present_flag = (uint8_t)vdec_hevc_br_u1(&br);

    if (br.error) {
        return -EINVAL;
    }
    (void)sps_table;
    pps.valid = true;
    *out = pps;
    return 0;
}

static void skip_pred_weight_table(struct vdec_hevc_br *br,
                                   const struct vdec_hevc_sps *sps,
                                   const struct vdec_hevc_slice_hdr *sh) {
    uint8_t luma_w_l0[VDEC_HEVC_MAX_REFS];
    uint8_t chroma_w_l0[VDEC_HEVC_MAX_REFS];
    uint8_t luma_w_l1[VDEC_HEVC_MAX_REFS];
    uint8_t chroma_w_l1[VDEC_HEVC_MAX_REFS];
    uint32_t l0_cnt = (uint32_t)sh->num_ref_idx_l0_active_minus1 + 1U;
    uint32_t l1_cnt = (uint32_t)sh->num_ref_idx_l1_active_minus1 + 1U;
    bool has_chroma = (sps->chroma_format_idc != 0U);

    memset(luma_w_l0, 0, sizeof(luma_w_l0));
    memset(chroma_w_l0, 0, sizeof(chroma_w_l0));
    memset(luma_w_l1, 0, sizeof(luma_w_l1));
    memset(chroma_w_l1, 0, sizeof(chroma_w_l1));

    (void)vdec_hevc_br_ue(br);
    if (has_chroma) {
        (void)vdec_hevc_br_se(br);
    }

    for (uint32_t i = 0U; i < l0_cnt && i < VDEC_HEVC_MAX_REFS && !br->error; i++) {
        luma_w_l0[i] = (uint8_t)vdec_hevc_br_u1(br);
    }
    if (has_chroma) {
        for (uint32_t i = 0U; i < l0_cnt && i < VDEC_HEVC_MAX_REFS && !br->error; i++) {
            chroma_w_l0[i] = (uint8_t)vdec_hevc_br_u1(br);
        }
    }
    for (uint32_t i = 0U; i < l0_cnt && i < VDEC_HEVC_MAX_REFS && !br->error; i++) {
        if (luma_w_l0[i]) {
            (void)vdec_hevc_br_se(br);
            (void)vdec_hevc_br_se(br);
        }
        if (chroma_w_l0[i]) {
            (void)vdec_hevc_br_se(br);
            (void)vdec_hevc_br_se(br);
            (void)vdec_hevc_br_se(br);
            (void)vdec_hevc_br_se(br);
        }
    }

    if (sh->slice_type == VDEC_HEVC_SLICE_B) {
        for (uint32_t i = 0U; i < l1_cnt && i < VDEC_HEVC_MAX_REFS && !br->error; i++) {
            luma_w_l1[i] = (uint8_t)vdec_hevc_br_u1(br);
        }
        if (has_chroma) {
            for (uint32_t i = 0U; i < l1_cnt && i < VDEC_HEVC_MAX_REFS && !br->error; i++) {
                chroma_w_l1[i] = (uint8_t)vdec_hevc_br_u1(br);
            }
        }
        for (uint32_t i = 0U; i < l1_cnt && i < VDEC_HEVC_MAX_REFS && !br->error; i++) {
            if (luma_w_l1[i]) {
                (void)vdec_hevc_br_se(br);
                (void)vdec_hevc_br_se(br);
            }
            if (chroma_w_l1[i]) {
                (void)vdec_hevc_br_se(br);
                (void)vdec_hevc_br_se(br);
                (void)vdec_hevc_br_se(br);
                (void)vdec_hevc_br_se(br);
            }
        }
    }
}

int vdec_hevc_parse_slice_header(const uint8_t *nal, size_t nal_size,
                                 const struct vdec_hevc_sps sps_table[VDEC_HEVC_MAX_SPS],
                                 const struct vdec_hevc_pps pps_table[VDEC_HEVC_MAX_PPS],
                                 struct vdec_hevc_slice_hdr *out) {
    uint8_t rbsp[2048];
    size_t copy_len;
    size_t rbsp_len;
    struct vdec_hevc_br br;
    struct vdec_hevc_slice_hdr sh;
    uint32_t pps_id;
    const struct vdec_hevc_pps *pps;
    const struct vdec_hevc_sps *sps;

    if (!nal || !sps_table || !pps_table || !out || nal_size < 3U) {
        return -EINVAL;
    }

    memset(&sh, 0, sizeof(sh));
    sh.nal_unit_type = (uint8_t)((nal[0] >> 1) & 0x3FU);
    sh.nuh_temporal_id_plus1 = (uint8_t)(nal[1] & 0x07U);
    if (!vdec_hevc_nal_is_vcl(sh.nal_unit_type)) {
        return -EINVAL;
    }
    sh.is_irap = vdec_hevc_nal_is_irap(sh.nal_unit_type);
    sh.is_idr = vdec_hevc_nal_is_idr(sh.nal_unit_type);
    sh.is_bla = vdec_hevc_nal_is_bla(sh.nal_unit_type);
    sh.is_cra = vdec_hevc_nal_is_cra(sh.nal_unit_type);
    sh.is_rasl = vdec_hevc_nal_is_rasl(sh.nal_unit_type);
    sh.is_radl = vdec_hevc_nal_is_radl(sh.nal_unit_type);

    copy_len = nal_size - 2U;
    if (copy_len > sizeof(rbsp)) {
        copy_len = sizeof(rbsp);
    }
    rbsp_len = vdec_hevc_unescape_rbsp(nal + 2U, copy_len, rbsp, sizeof(rbsp));
    if (rbsp_len == 0U) {
        return -EINVAL;
    }

    vdec_hevc_br_init(&br, rbsp, rbsp_len);

    sh.first_slice_segment_in_pic_flag = (uint8_t)vdec_hevc_br_u1(&br);
    if (sh.is_irap) {
        sh.no_output_of_prior_pics_flag = (uint8_t)vdec_hevc_br_u1(&br);
    }
    pps_id = vdec_hevc_br_ue(&br);
    if (br.error || pps_id >= VDEC_HEVC_MAX_PPS || !pps_table[pps_id].valid) {
        return -EINVAL;
    }
    sh.pps_id = (uint8_t)pps_id;
    pps = &pps_table[pps_id];
    if (pps->sps_id >= VDEC_HEVC_MAX_SPS || !sps_table[pps->sps_id].valid) {
        return -EINVAL;
    }
    sps = &sps_table[pps->sps_id];

    if (!sh.first_slice_segment_in_pic_flag) {
        uint32_t pic_ctbs = sps->pic_width_in_ctbs_y * sps->pic_height_in_ctbs_y;
        uint32_t addr_bits = hevc_ceil_log2(pic_ctbs);
        if (pps->dependent_slice_segments_enabled_flag) {
            sh.dependent_slice_segment_flag = (uint8_t)vdec_hevc_br_u1(&br);
        }
        if (addr_bits > 0U) {
            sh.slice_segment_address = vdec_hevc_br_u(&br, addr_bits);
        }
    }

    sh.pic_output_flag = 1U;
    sh.collocated_from_l0_flag = 1U;
    sh.num_ref_idx_l0_active_minus1 = pps->num_ref_idx_l0_default_active_minus1;
    sh.num_ref_idx_l1_active_minus1 = pps->num_ref_idx_l1_default_active_minus1;
    sh.slice_deblocking_filter_disabled_flag = pps->pps_deblocking_filter_disabled_flag;
    sh.slice_beta_offset_div2 = pps->pps_beta_offset_div2;
    sh.slice_tc_offset_div2 = pps->pps_tc_offset_div2;
    sh.slice_loop_filter_across_slices_enabled_flag =
        pps->pps_loop_filter_across_slices_enabled_flag;

    if (!sh.dependent_slice_segment_flag) {
        uint32_t stype;

        for (uint32_t i = 0U; i < pps->num_extra_slice_header_bits && !br.error; i++) {
            (void)vdec_hevc_br_u1(&br);
        }
        stype = vdec_hevc_br_ue(&br);
        if (br.error || stype > VDEC_HEVC_SLICE_I) {
            return -EINVAL;
        }
        sh.slice_type = (uint8_t)stype;

        if (pps->output_flag_present_flag) {
            sh.pic_output_flag = (uint8_t)vdec_hevc_br_u1(&br);
        }
        if (sps->separate_colour_plane_flag) {
            sh.colour_plane_id = (uint8_t)vdec_hevc_br_u(&br, 2U);
        }

        if (!sh.is_idr) {
            uint32_t poc_bits = (uint32_t)sps->log2_max_pic_order_cnt_lsb_minus4 + 4U;

            sh.slice_pic_order_cnt_lsb = vdec_hevc_br_u(&br, poc_bits);
            sh.short_term_ref_pic_set_sps_flag = (uint8_t)vdec_hevc_br_u1(&br);
            if (!sh.short_term_ref_pic_set_sps_flag) {
                if (parse_st_rps(&br, sps->num_short_term_ref_pic_sets,
                                 sps->num_short_term_ref_pic_sets,
                                 sps->st_rps, &sh.st_rps) != 0) {
                    return -EINVAL;
                }
            } else {
                uint32_t idx = 0U;
                if (sps->num_short_term_ref_pic_sets > 1U) {
                    idx = vdec_hevc_br_u(&br, hevc_ceil_log2(sps->num_short_term_ref_pic_sets));
                }
                if (br.error || idx >= sps->num_short_term_ref_pic_sets) {
                    return -EINVAL;
                }
                sh.short_term_ref_pic_set_idx = (uint8_t)idx;
                sh.st_rps = sps->st_rps[idx];
            }

            if (sps->long_term_ref_pics_present_flag) {
                uint32_t num_lt_sps = 0U;
                uint32_t num_lt_pics;
                uint32_t total_lt;

                if (sps->num_long_term_ref_pics_sps > 0U) {
                    num_lt_sps = vdec_hevc_br_ue(&br);
                }
                num_lt_pics = vdec_hevc_br_ue(&br);
                total_lt = num_lt_sps + num_lt_pics;
                if (br.error || num_lt_sps > sps->num_long_term_ref_pics_sps ||
                    total_lt > VDEC_HEVC_MAX_REFS) {
                    return -EINVAL;
                }
                sh.num_long_term_sps = (uint8_t)num_lt_sps;
                sh.num_long_term_pics = (uint8_t)num_lt_pics;

                for (uint32_t i = 0U; i < total_lt && !br.error; i++) {
                    struct vdec_hevc_lt_entry *e = &sh.lt_entries[i];
                    if (i < num_lt_sps) {
                        uint32_t lt_idx = 0U;
                        if (sps->num_long_term_ref_pics_sps > 1U) {
                            lt_idx = vdec_hevc_br_u(
                                &br, hevc_ceil_log2(sps->num_long_term_ref_pics_sps));
                        }
                        if (lt_idx >= sps->num_long_term_ref_pics_sps) {
                            return -EINVAL;
                        }
                        e->from_sps = 1U;
                        e->lt_idx_sps = (uint8_t)lt_idx;
                        e->poc_lsb_lt = sps->lt_ref_pic_poc_lsb_sps[lt_idx];
                        e->used_by_curr_pic_lt = sps->used_by_curr_pic_lt_sps_flag[lt_idx];
                    } else {
                        e->from_sps = 0U;
                        e->poc_lsb_lt = vdec_hevc_br_u(&br, poc_bits);
                        e->used_by_curr_pic_lt = (uint8_t)vdec_hevc_br_u1(&br);
                    }
                    e->delta_poc_msb_present_flag = (uint8_t)vdec_hevc_br_u1(&br);
                    if (e->delta_poc_msb_present_flag) {
                        e->delta_poc_msb_cycle_lt = vdec_hevc_br_ue(&br);
                    }
                }
            }

            if (sps->sps_temporal_mvp_enabled_flag) {
                sh.slice_temporal_mvp_enabled_flag = (uint8_t)vdec_hevc_br_u1(&br);
            }
        }

        {
            uint32_t curr_cnt = 0U;
            for (uint32_t i = 0U; i < sh.st_rps.num_negative_pics; i++) {
                if (sh.st_rps.used_by_curr_pic_s0[i]) {
                    curr_cnt++;
                }
            }
            for (uint32_t i = 0U; i < sh.st_rps.num_positive_pics; i++) {
                if (sh.st_rps.used_by_curr_pic_s1[i]) {
                    curr_cnt++;
                }
            }
            for (uint32_t i = 0U; i < (uint32_t)sh.num_long_term_sps + sh.num_long_term_pics; i++) {
                if (sh.lt_entries[i].used_by_curr_pic_lt) {
                    curr_cnt++;
                }
            }
            sh.num_pic_total_curr = curr_cnt;
        }

        if (sps->sample_adaptive_offset_enabled_flag) {
            sh.slice_sao_luma_flag = (uint8_t)vdec_hevc_br_u1(&br);
            if (sps->chroma_format_idc != 0U) {
                sh.slice_sao_chroma_flag = (uint8_t)vdec_hevc_br_u1(&br);
            }
        }

        if (sh.slice_type == VDEC_HEVC_SLICE_P || sh.slice_type == VDEC_HEVC_SLICE_B) {
            sh.num_ref_idx_active_override_flag = (uint8_t)vdec_hevc_br_u1(&br);
            if (sh.num_ref_idx_active_override_flag) {
                uint32_t l0 = vdec_hevc_br_ue(&br);
                if (br.error || l0 >= 15U) {
                    return -EINVAL;
                }
                sh.num_ref_idx_l0_active_minus1 = (uint8_t)l0;
                if (sh.slice_type == VDEC_HEVC_SLICE_B) {
                    uint32_t l1 = vdec_hevc_br_ue(&br);
                    if (br.error || l1 >= 15U) {
                        return -EINVAL;
                    }
                    sh.num_ref_idx_l1_active_minus1 = (uint8_t)l1;
                }
            }

            if (pps->lists_modification_present_flag && sh.num_pic_total_curr > 1U) {
                uint32_t nbits = hevc_ceil_log2(sh.num_pic_total_curr);
                sh.ref_pic_list_modification_flag_l0 = (uint8_t)vdec_hevc_br_u1(&br);
                if (sh.ref_pic_list_modification_flag_l0) {
                    for (uint32_t i = 0U; i <= sh.num_ref_idx_l0_active_minus1 && !br.error; i++) {
                        sh.list_entry_l0[i] = (uint8_t)vdec_hevc_br_u(&br, nbits);
                    }
                }
                if (sh.slice_type == VDEC_HEVC_SLICE_B) {
                    sh.ref_pic_list_modification_flag_l1 = (uint8_t)vdec_hevc_br_u1(&br);
                    if (sh.ref_pic_list_modification_flag_l1) {
                        for (uint32_t i = 0U; i <= sh.num_ref_idx_l1_active_minus1 && !br.error; i++) {
                            sh.list_entry_l1[i] = (uint8_t)vdec_hevc_br_u(&br, nbits);
                        }
                    }
                }
            }

            if (sh.slice_type == VDEC_HEVC_SLICE_B) {
                sh.mvd_l1_zero_flag = (uint8_t)vdec_hevc_br_u1(&br);
            }
            if (pps->cabac_init_present_flag) {
                sh.cabac_init_flag = (uint8_t)vdec_hevc_br_u1(&br);
            }
            if (sh.slice_temporal_mvp_enabled_flag) {
                if (sh.slice_type == VDEC_HEVC_SLICE_B) {
                    sh.collocated_from_l0_flag = (uint8_t)vdec_hevc_br_u1(&br);
                } else {
                    sh.collocated_from_l0_flag = 1U;
                }
                if ((sh.collocated_from_l0_flag && sh.num_ref_idx_l0_active_minus1 > 0U) ||
                    (!sh.collocated_from_l0_flag && sh.num_ref_idx_l1_active_minus1 > 0U)) {
                    uint32_t cref = vdec_hevc_br_ue(&br);
                    if (br.error || cref >= 15U) {
                        return -EINVAL;
                    }
                    sh.collocated_ref_idx = (uint8_t)cref;
                }
            }

            if ((pps->weighted_pred_flag && sh.slice_type == VDEC_HEVC_SLICE_P) ||
                (pps->weighted_bipred_flag && sh.slice_type == VDEC_HEVC_SLICE_B)) {
                sh.has_pred_weight_table = true;
                skip_pred_weight_table(&br, sps, &sh);
            }

            {
                uint32_t fm = vdec_hevc_br_ue(&br);
                if (br.error || fm > 4U) {
                    return -EINVAL;
                }
                sh.five_minus_max_num_merge_cand = (uint8_t)fm;
            }
        }

        sh.slice_qp_delta = vdec_hevc_br_se(&br);
        if (pps->pps_slice_chroma_qp_offsets_present_flag) {
            sh.slice_cb_qp_offset = vdec_hevc_br_se(&br);
            sh.slice_cr_qp_offset = vdec_hevc_br_se(&br);
        }

        if (pps->deblocking_filter_override_enabled_flag) {
            sh.deblocking_filter_override_flag = (uint8_t)vdec_hevc_br_u1(&br);
        }
        if (sh.deblocking_filter_override_flag) {
            sh.slice_deblocking_filter_disabled_flag = (uint8_t)vdec_hevc_br_u1(&br);
            if (!sh.slice_deblocking_filter_disabled_flag) {
                int32_t beta = vdec_hevc_br_se(&br);
                int32_t tc = vdec_hevc_br_se(&br);
                if (br.error || beta < -6 || beta > 6 || tc < -6 || tc > 6) {
                    return -EINVAL;
                }
                sh.slice_beta_offset_div2 = (int8_t)beta;
                sh.slice_tc_offset_div2 = (int8_t)tc;
            }
        }

        if (pps->pps_loop_filter_across_slices_enabled_flag &&
            (sh.slice_sao_luma_flag || sh.slice_sao_chroma_flag ||
             !sh.slice_deblocking_filter_disabled_flag)) {
            sh.slice_loop_filter_across_slices_enabled_flag = (uint8_t)vdec_hevc_br_u1(&br);
        }
    }

    if (pps->tiles_enabled_flag || pps->entropy_coding_sync_enabled_flag) {
        sh.num_entry_point_offsets = vdec_hevc_br_ue(&br);
        if (sh.num_entry_point_offsets > 0U) {
            uint32_t len_m1 = vdec_hevc_br_ue(&br);
            if (br.error || len_m1 > 31U || sh.num_entry_point_offsets > 4096U) {
                return -EINVAL;
            }
            sh.offset_len_minus1 = (uint8_t)len_m1;
            for (uint32_t i = 0U; i < sh.num_entry_point_offsets && !br.error; i++) {
                (void)vdec_hevc_br_u(&br, len_m1 + 1U);
            }
        }
    }

    if (pps->slice_segment_header_extension_present_flag) {
        sh.slice_segment_header_extension_length = vdec_hevc_br_ue(&br);
        if (br.error || sh.slice_segment_header_extension_length > 1024U) {
            return -EINVAL;
        }
        br_skip_bits(&br, (size_t)sh.slice_segment_header_extension_length * 8U);
    }

    if (!br.error) {
        (void)vdec_hevc_br_u1(&br);
        while ((br.bit_pos & 7U) != 0U && !br.error) {
            (void)vdec_hevc_br_u1(&br);
        }
    }

    if (br.error) {
        return -EINVAL;
    }

    sh.rbsp_header_bits = br.bit_pos;
    sh.rbsp_data_byte_offset = br.bit_pos >> 3;
    *out = sh;
    return 0;
}

void vdec_hevc_compute_stream_info(const struct vdec_hevc_sps *sps,
                                   uint32_t capture_fourcc,
                                   uint32_t capture_num_planes,
                                   struct vdec_pic_info *out_pic,
                                   struct vcu_v4l2_rect *out_crop,
                                   uint32_t *out_dpb_sz,
                                   struct vcu_color_desc *out_color,
                                   struct vcu_v4l2_fract *out_tpf) {
    uint32_t coded_w;
    uint32_t coded_h;
    uint32_t buf_w;
    uint32_t buf_h;
    uint32_t sub_w;
    uint32_t sub_h;
    uint64_t crop_l = 0ULL;
    uint64_t crop_r = 0ULL;
    uint64_t crop_t = 0ULL;
    uint64_t crop_b = 0ULL;
    uint32_t vis_w;
    uint32_t vis_h;
    uint32_t max_sub;
    uint32_t dpb_sz;
    bool is_10bit;
    uint32_t y_size;
    uint32_t c_size;

    if (!sps) {
        return;
    }

    coded_w = sps->pic_width_in_luma_samples;
    coded_h = sps->pic_height_in_luma_samples;
    buf_w = (coded_w + 63U) & ~63U;
    buf_h = (coded_h + 63U) & ~63U;

    sub_w = (sps->chroma_format_idc == 1U || sps->chroma_format_idc == 2U) ? 2U : 1U;
    sub_h = (sps->chroma_format_idc == 1U) ? 2U : 1U;

    if (sps->conformance_window_flag) {
        crop_l = (uint64_t)sps->conf_win_left_offset * (uint64_t)sub_w;
        crop_r = (uint64_t)sps->conf_win_right_offset * (uint64_t)sub_w;
        crop_t = (uint64_t)sps->conf_win_top_offset * (uint64_t)sub_h;
        crop_b = (uint64_t)sps->conf_win_bottom_offset * (uint64_t)sub_h;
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

    max_sub = sps->sps_max_sub_layers_minus1;
    if (max_sub >= VDEC_HEVC_MAX_SUB_LAYERS) {
        max_sub = 0U;
    }
    dpb_sz = sps->sps_max_dec_pic_buffering_minus1[max_sub] + 1U;
    if (dpb_sz < 1U) {
        dpb_sz = 1U;
    }
    if (dpb_sz > 16U) {
        dpb_sz = 16U;
    }

    is_10bit = (sps->bit_depth_luma_minus8 != 0U || sps->bit_depth_chroma_minus8 != 0U);
    if (is_10bit) {
        uint64_t raw_y = ((uint64_t)buf_w * (uint64_t)buf_h * 5ULL) >> 2;
        y_size = (uint32_t)((raw_y + 511ULL) & ~511ULL);
        c_size = y_size >> 1;
    } else {
        y_size = buf_w * buf_h;
        c_size = y_size >> 1;
    }

    if (out_pic) {
        memset(out_pic, 0, sizeof(*out_pic));
        out_pic->pic_w = vis_w;
        out_pic->pic_h = vis_h;
        out_pic->buf_w = buf_w;
        out_pic->buf_h = buf_h;
        out_pic->bitdepth = is_10bit ? 10U : 8U;
        out_pic->layout_mode = 0U;
        out_pic->field = 0U;
        if (is_10bit) {
            out_pic->fourcc = VCU_PIX_FMT_MTST;
            if (capture_num_planes == 2U) {
                out_pic->fb_sz[0] = y_size;
                out_pic->fb_sz[1] = c_size;
            } else {
                out_pic->fb_sz[0] = y_size + c_size;
                out_pic->fb_sz[1] = 0U;
            }
        } else {
            out_pic->fourcc = capture_fourcc ? capture_fourcc : VCU_PIX_FMT_NV12;
            if (capture_num_planes == 2U) {
                out_pic->fb_sz[0] = y_size;
                out_pic->fb_sz[1] = c_size;
            } else {
                out_pic->fb_sz[0] = y_size + c_size;
                out_pic->fb_sz[1] = 0U;
            }
        }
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
        out_color->matrix_coeffs = sps->matrix_coeffs;
        out_color->full_range = sps->video_full_range_flag;
        out_color->hdr_type = (sps->transfer_characteristics == 16U ||
                               sps->transfer_characteristics == 18U) ? 1U : 0U;
    }

    if (out_tpf) {
        if (sps->vui_timing_info_present_flag &&
            sps->vui_num_units_in_tick > 0U && sps->vui_time_scale > 0U) {
            out_tpf->numerator = sps->vui_num_units_in_tick;
            out_tpf->denominator = sps->vui_time_scale;
        } else {
            out_tpf->numerator = 1U;
            out_tpf->denominator = 30U;
        }
    }
}

static void set_tile_bit(uint32_t mask[17], uint32_t idx) {
    if (idx < 544U) {
        mask[idx >> 5] |= (1U << (idx & 31U));
    }
}

void vdec_hevc_compute_tile_edges(const struct vdec_hevc_sps *sps,
                                  const struct vdec_hevc_pps *pps,
                                  uint32_t col_mask[17],
                                  uint32_t row_mask[17]) {
    uint32_t ctb_w;
    uint32_t ctb_h;

    memset(col_mask, 0, sizeof(uint32_t) * 17U);
    memset(row_mask, 0, sizeof(uint32_t) * 17U);
    if (!sps || !pps || sps->pic_width_in_ctbs_y == 0U || sps->pic_height_in_ctbs_y == 0U) {
        return;
    }

    ctb_w = sps->pic_width_in_ctbs_y;
    ctb_h = sps->pic_height_in_ctbs_y;

    if (!pps->tiles_enabled_flag) {
        set_tile_bit(col_mask, ctb_w - 1U);
        set_tile_bit(row_mask, ctb_h - 1U);
        return;
    }

    {
        uint32_t ncols = (uint32_t)pps->num_tile_columns_minus1 + 1U;
        uint32_t nrows = (uint32_t)pps->num_tile_rows_minus1 + 1U;
        uint32_t acc = 0U;

        if (pps->uniform_spacing_flag) {
            for (uint32_t c = 0U; c < ncols; c++) {
                uint32_t w = ((c + 1U) * ctb_w) / ncols - (c * ctb_w) / ncols;
                acc += w;
                if (acc > 0U && acc <= ctb_w) {
                    set_tile_bit(col_mask, acc - 1U);
                }
            }
            acc = 0U;
            for (uint32_t r = 0U; r < nrows; r++) {
                uint32_t h = ((r + 1U) * ctb_h) / nrows - (r * ctb_h) / nrows;
                acc += h;
                if (acc > 0U && acc <= ctb_h) {
                    set_tile_bit(row_mask, acc - 1U);
                }
            }
        } else {
            for (uint32_t c = 0U; c + 1U < ncols; c++) {
                acc += (uint32_t)pps->column_width_minus1[c] + 1U;
                if (acc > 0U && acc <= ctb_w) {
                    set_tile_bit(col_mask, acc - 1U);
                }
            }
            set_tile_bit(col_mask, ctb_w - 1U);

            acc = 0U;
            for (uint32_t r = 0U; r + 1U < nrows; r++) {
                acc += (uint32_t)pps->row_height_minus1[r] + 1U;
                if (acc > 0U && acc <= ctb_h) {
                    set_tile_bit(row_mask, acc - 1U);
                }
            }
            set_tile_bit(row_mask, ctb_h - 1U);
        }
    }
}

void vdec_hevc_dpb_init(struct vdec_hevc_dpb *dpb, uint32_t max_dpb_frames,
                        uint32_t max_reorder_pics) {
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
    if (max_reorder_pics > max_dpb_frames) {
        max_reorder_pics = max_dpb_frames;
    }
    dpb->max_dpb_frames = max_dpb_frames;
    dpb->max_num_reorder_pics = max_reorder_pics;
}

int32_t vdec_hevc_dpb_calc_poc(const struct vdec_hevc_dpb *dpb,
                               const struct vdec_hevc_sps *sps,
                               const struct vdec_hevc_slice_hdr *sh,
                               int32_t *out_poc_msb) {
    int32_t max_poc_lsb;
    int32_t prev_msb;
    int32_t prev_lsb;
    int32_t cur_lsb;
    int32_t poc_msb = 0;

    if (!dpb || !sps || !sh) {
        if (out_poc_msb) {
            *out_poc_msb = 0;
        }
        return 0;
    }

    if (sh->is_idr) {
        if (out_poc_msb) {
            *out_poc_msb = 0;
        }
        return 0;
    }

    if (sh->is_bla || (sh->is_cra && !dpb->first_pic_seen)) {
        if (out_poc_msb) {
            *out_poc_msb = 0;
        }
        return (int32_t)sh->slice_pic_order_cnt_lsb;
    }

    max_poc_lsb = 1 << (sps->log2_max_pic_order_cnt_lsb_minus4 + 4U);
    prev_msb = dpb->has_prev_tid0 ? dpb->prev_tid0_poc_msb : 0;
    prev_lsb = dpb->has_prev_tid0 ? (int32_t)dpb->prev_tid0_poc_lsb : 0;
    cur_lsb = (int32_t)sh->slice_pic_order_cnt_lsb;

    if ((cur_lsb < prev_lsb) && ((prev_lsb - cur_lsb) >= (max_poc_lsb / 2))) {
        poc_msb = prev_msb + max_poc_lsb;
    } else if ((cur_lsb > prev_lsb) && ((cur_lsb - prev_lsb) > (max_poc_lsb / 2))) {
        poc_msb = prev_msb - max_poc_lsb;
    } else {
        poc_msb = prev_msb;
    }

    if (out_poc_msb) {
        *out_poc_msb = poc_msb;
    }
    return poc_msb + cur_lsb;
}

static void push_dpb_output(struct vdec_hevc_dpb_output *arr, uint32_t *cnt, uint32_t cap,
                            uint64_t fb_va, uint64_t timestamp,
                            uint16_t frame_type, uint32_t flags) {
    if (!arr || !cnt || *cnt >= cap || fb_va == 0ULL) {
        return;
    }
    arr[*cnt].fb_va = fb_va;
    arr[*cnt].timestamp = timestamp;
    arr[*cnt].frame_type = frame_type;
    arr[*cnt].flags = flags;
    (*cnt)++;
}

static void reclaim_unused_dpb_slots(struct vdec_hevc_dpb *dpb,
                                     struct vdec_hevc_dpb_output *free_out,
                                     uint32_t *free_cnt,
                                     uint32_t free_cap) {
    for (uint32_t i = 0U; i < VDEC_HEVC_MAX_DPB_SLOTS; i++) {
        struct vdec_hevc_dpb_slot *s = &dpb->slots[i];
        if (s->in_use && !s->is_short_term && !s->is_long_term && !s->needed_for_output) {
            push_dpb_output(free_out, free_cnt, free_cap,
                            s->fb_va, s->timestamp, s->frame_type, 0U);
            memset(s, 0, sizeof(*s));
        }
    }
}

static bool bump_lowest_poc(struct vdec_hevc_dpb *dpb,
                            struct vdec_hevc_dpb_output *disp_out,
                            uint32_t *disp_cnt,
                            uint32_t disp_cap,
                            struct vdec_hevc_dpb_output *free_out,
                            uint32_t *free_cnt,
                            uint32_t free_cap) {
    int32_t best_idx = -1;
    int32_t best_poc = INT32_MAX;

    for (uint32_t i = 0U; i < VDEC_HEVC_MAX_DPB_SLOTS; i++) {
        const struct vdec_hevc_dpb_slot *s = &dpb->slots[i];
        if (s->in_use && s->needed_for_output) {
            if (best_idx < 0 || s->poc < best_poc) {
                best_idx = (int32_t)i;
                best_poc = s->poc;
            }
        }
    }
    if (best_idx < 0) {
        return false;
    }

    struct vdec_hevc_dpb_slot *s = &dpb->slots[best_idx];
    push_dpb_output(disp_out, disp_cnt, disp_cap, s->fb_va, s->timestamp, s->frame_type, 0U);
    s->needed_for_output = false;
    reclaim_unused_dpb_slots(dpb, free_out, free_cnt, free_cap);
    return true;
}

static int32_t find_dpb_slot_by_poc(const struct vdec_hevc_dpb *dpb, int32_t poc) {
    for (uint32_t i = 0U; i < VDEC_HEVC_MAX_DPB_SLOTS; i++) {
        if (dpb->slots[i].in_use &&
            (dpb->slots[i].is_short_term || dpb->slots[i].is_long_term) &&
            dpb->slots[i].poc == poc) {
            return (int32_t)i;
        }
    }
    return -1;
}

static int32_t find_dpb_slot_by_poc_lsb(const struct vdec_hevc_dpb *dpb, uint32_t poc_lsb) {
    for (uint32_t i = 0U; i < VDEC_HEVC_MAX_DPB_SLOTS; i++) {
        if (dpb->slots[i].in_use &&
            (dpb->slots[i].is_short_term || dpb->slots[i].is_long_term) &&
            dpb->slots[i].poc_lsb == poc_lsb) {
            return (int32_t)i;
        }
    }
    return -1;
}

static void fill_ref_entry(struct vdec_hevc_ref_entry *dst, uint32_t dpb_idx,
                           const struct vdec_hevc_dpb_slot *slot, bool is_lt) {
    dst->dpb_idx = dpb_idx;
    dst->mv_idx = slot->mv_idx;
    dst->poc = slot->poc;
    dst->y_dma = slot->y_dma;
    dst->c_dma = slot->c_dma;
    dst->is_long_term = is_lt;
}

static void append_unique_id(uint32_t ids[VDEC_HEVC_MAX_REFS], uint32_t *cnt, uint32_t id) {
    for (uint32_t i = 0U; i < *cnt; i++) {
        if (ids[i] == id) {
            return;
        }
    }
    if (*cnt < VDEC_HEVC_MAX_REFS) {
        ids[(*cnt)++] = id;
    }
}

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
                                            uint32_t free_cap) {
    int32_t st_curr_before[VDEC_HEVC_MAX_REFS];
    uint32_t st_before_cnt = 0U;
    int32_t st_curr_after[VDEC_HEVC_MAX_REFS];
    uint32_t st_after_cnt = 0U;
    int32_t lt_curr[VDEC_HEVC_MAX_REFS];
    uint32_t lt_curr_cnt = 0U;
    bool keep_st[VDEC_HEVC_MAX_DPB_SLOTS];
    bool keep_lt[VDEC_HEVC_MAX_DPB_SLOTS];
    bool no_rasl_irap;

    if (!dpb || !sps || !sh || !out_refs) {
        return;
    }
    memset(out_refs, 0, sizeof(*out_refs));
    memset(keep_st, 0, sizeof(keep_st));
    memset(keep_lt, 0, sizeof(keep_lt));

    no_rasl_irap = sh->is_idr || sh->is_bla || (sh->is_cra && !dpb->first_pic_seen);
    if (no_rasl_irap) {
        if (!sh->no_output_of_prior_pics_flag) {
            while (bump_lowest_poc(dpb, disp_out, disp_cnt, disp_cap,
                                   free_out, free_cnt, free_cap)) {
            }
        }
        for (uint32_t i = 0U; i < VDEC_HEVC_MAX_DPB_SLOTS; i++) {
            if (dpb->slots[i].in_use) {
                dpb->slots[i].is_short_term = false;
                dpb->slots[i].is_long_term = false;
                if (sh->no_output_of_prior_pics_flag) {
                    dpb->slots[i].needed_for_output = false;
                }
            }
        }
        reclaim_unused_dpb_slots(dpb, free_out, free_cnt, free_cap);
        dpb->no_rasl_output_flag = true;
        out_refs->no_backward_pred_flag = true;
        return;
    }

    if (!sh->is_irap && !sh->is_rasl && !sh->is_radl) {
        dpb->no_rasl_output_flag = false;
    }

    for (uint32_t i = 0U; i < sh->st_rps.num_negative_pics; i++) {
        int32_t target_poc = curr_poc + sh->st_rps.delta_poc_s0[i];
        int32_t slot = find_dpb_slot_by_poc(dpb, target_poc);
        if (slot >= 0) {
            keep_st[slot] = true;
            append_unique_id(out_refs->active_dpb_ids, &out_refs->active_dpb_cnt, (uint32_t)slot);
            if (sh->st_rps.used_by_curr_pic_s0[i] && st_before_cnt < VDEC_HEVC_MAX_REFS) {
                st_curr_before[st_before_cnt++] = slot;
            }
        }
    }

    for (uint32_t i = 0U; i < sh->st_rps.num_positive_pics; i++) {
        int32_t target_poc = curr_poc + sh->st_rps.delta_poc_s1[i];
        int32_t slot = find_dpb_slot_by_poc(dpb, target_poc);
        if (slot >= 0) {
            keep_st[slot] = true;
            append_unique_id(out_refs->active_dpb_ids, &out_refs->active_dpb_cnt, (uint32_t)slot);
            if (sh->st_rps.used_by_curr_pic_s1[i] && st_after_cnt < VDEC_HEVC_MAX_REFS) {
                st_curr_after[st_after_cnt++] = slot;
            }
        }
    }

    {
        uint32_t total_lt = (uint32_t)sh->num_long_term_sps + (uint32_t)sh->num_long_term_pics;
        int32_t max_poc_lsb = 1 << (sps->log2_max_pic_order_cnt_lsb_minus4 + 4U);
        uint32_t prev_msb_cycle = 0U;

        for (uint32_t i = 0U; i < total_lt && i < VDEC_HEVC_MAX_REFS; i++) {
            const struct vdec_hevc_lt_entry *e = &sh->lt_entries[i];
            uint32_t msb_cycle = e->delta_poc_msb_cycle_lt;
            int32_t slot;

            if (i != 0U && i != sh->num_long_term_sps) {
                msb_cycle += prev_msb_cycle;
            }
            prev_msb_cycle = msb_cycle;

            if (e->delta_poc_msb_present_flag) {
                int32_t target_poc = (curr_poc - (int32_t)sh->slice_pic_order_cnt_lsb) -
                                     (int32_t)msb_cycle * max_poc_lsb +
                                     (int32_t)e->poc_lsb_lt;
                slot = find_dpb_slot_by_poc(dpb, target_poc);
            } else {
                slot = find_dpb_slot_by_poc_lsb(dpb, e->poc_lsb_lt);
            }

            if (slot >= 0) {
                keep_lt[slot] = true;
                append_unique_id(out_refs->active_dpb_ids, &out_refs->active_dpb_cnt,
                                 (uint32_t)slot);
                if (e->used_by_curr_pic_lt && lt_curr_cnt < VDEC_HEVC_MAX_REFS) {
                    lt_curr[lt_curr_cnt++] = slot;
                }
            }
        }
    }

    for (uint32_t i = 0U; i < VDEC_HEVC_MAX_DPB_SLOTS; i++) {
        if (dpb->slots[i].in_use) {
            dpb->slots[i].is_short_term = keep_st[i] && !keep_lt[i];
            dpb->slots[i].is_long_term = keep_lt[i];
        }
    }
    reclaim_unused_dpb_slots(dpb, free_out, free_cnt, free_cap);

    for (uint32_t i = 0U; i < st_before_cnt && out_refs->temp_l0_cnt < VDEC_HEVC_MAX_REFS; i++) {
        uint32_t idx = (uint32_t)st_curr_before[i];
        fill_ref_entry(&out_refs->temp_l0[out_refs->temp_l0_cnt++], idx, &dpb->slots[idx], false);
    }
    for (uint32_t i = 0U; i < st_after_cnt && out_refs->temp_l0_cnt < VDEC_HEVC_MAX_REFS; i++) {
        uint32_t idx = (uint32_t)st_curr_after[i];
        fill_ref_entry(&out_refs->temp_l0[out_refs->temp_l0_cnt++], idx, &dpb->slots[idx], false);
    }
    for (uint32_t i = 0U; i < lt_curr_cnt && out_refs->temp_l0_cnt < VDEC_HEVC_MAX_REFS; i++) {
        uint32_t idx = (uint32_t)lt_curr[i];
        fill_ref_entry(&out_refs->temp_l0[out_refs->temp_l0_cnt++], idx, &dpb->slots[idx], true);
    }

    for (uint32_t i = 0U; i < st_after_cnt && out_refs->temp_l1_cnt < VDEC_HEVC_MAX_REFS; i++) {
        uint32_t idx = (uint32_t)st_curr_after[i];
        fill_ref_entry(&out_refs->temp_l1[out_refs->temp_l1_cnt++], idx, &dpb->slots[idx], false);
    }
    for (uint32_t i = 0U; i < st_before_cnt && out_refs->temp_l1_cnt < VDEC_HEVC_MAX_REFS; i++) {
        uint32_t idx = (uint32_t)st_curr_before[i];
        fill_ref_entry(&out_refs->temp_l1[out_refs->temp_l1_cnt++], idx, &dpb->slots[idx], false);
    }
    for (uint32_t i = 0U; i < lt_curr_cnt && out_refs->temp_l1_cnt < VDEC_HEVC_MAX_REFS; i++) {
        uint32_t idx = (uint32_t)lt_curr[i];
        fill_ref_entry(&out_refs->temp_l1[out_refs->temp_l1_cnt++], idx, &dpb->slots[idx], true);
    }

    out_refs->num_pic_total_curr = out_refs->temp_l0_cnt;

    if (out_refs->num_pic_total_curr > 0U && sh->slice_type != VDEC_HEVC_SLICE_I) {
        uint32_t n_l0 = (uint32_t)sh->num_ref_idx_l0_active_minus1 + 1U;
        if (n_l0 > VDEC_HEVC_MAX_REFS) {
            n_l0 = VDEC_HEVC_MAX_REFS;
        }
        out_refs->l0_cnt = n_l0;
        for (uint32_t i = 0U; i < n_l0; i++) {
            uint32_t src_idx = sh->ref_pic_list_modification_flag_l0 ?
                               ((uint32_t)sh->list_entry_l0[i] % out_refs->temp_l0_cnt) :
                               (i % out_refs->temp_l0_cnt);
            out_refs->l0[i] = out_refs->temp_l0[src_idx];
        }

        if (sh->slice_type == VDEC_HEVC_SLICE_B) {
            uint32_t n_l1 = (uint32_t)sh->num_ref_idx_l1_active_minus1 + 1U;
            if (n_l1 > VDEC_HEVC_MAX_REFS) {
                n_l1 = VDEC_HEVC_MAX_REFS;
            }
            out_refs->l1_cnt = n_l1;
            for (uint32_t i = 0U; i < n_l1; i++) {
                uint32_t src_idx = sh->ref_pic_list_modification_flag_l1 ?
                                   ((uint32_t)sh->list_entry_l1[i] % out_refs->temp_l1_cnt) :
                                   (i % out_refs->temp_l1_cnt);
                out_refs->l1[i] = out_refs->temp_l1[src_idx];
            }
        }
    }

    out_refs->no_backward_pred_flag = true;
    for (uint32_t i = 0U; i < out_refs->l0_cnt; i++) {
        if (out_refs->l0[i].poc > curr_poc) {
            out_refs->no_backward_pred_flag = false;
            break;
        }
    }
    if (out_refs->no_backward_pred_flag) {
        for (uint32_t i = 0U; i < out_refs->l1_cnt; i++) {
            if (out_refs->l1[i].poc > curr_poc) {
                out_refs->no_backward_pred_flag = false;
                break;
            }
        }
    }

    out_refs->closest_l0_idx = 0U;
    if (out_refs->l0_cnt > 0U) {
        uint32_t best_dist = UINT32_MAX;
        for (uint32_t i = 0U; i < out_refs->l0_cnt; i++) {
            int64_t diff = (int64_t)curr_poc - (int64_t)out_refs->l0[i].poc;
            uint32_t dist = (diff < 0) ? (uint32_t)(-diff) : (uint32_t)diff;
            if (dist < best_dist) {
                best_dist = dist;
                out_refs->closest_l0_idx = i;
            }
        }
    }
}

static uint32_t count_in_use(const struct vdec_hevc_dpb *dpb) {
    uint32_t n = 0U;
    for (uint32_t i = 0U; i < VDEC_HEVC_MAX_DPB_SLOTS; i++) {
        if (dpb->slots[i].in_use) {
            n++;
        }
    }
    return n;
}

static uint32_t count_needed_for_output(const struct vdec_hevc_dpb *dpb) {
    uint32_t n = 0U;
    for (uint32_t i = 0U; i < VDEC_HEVC_MAX_DPB_SLOTS; i++) {
        if (dpb->slots[i].in_use && dpb->slots[i].needed_for_output) {
            n++;
        }
    }
    return n;
}

int vdec_hevc_dpb_alloc_slot(const struct vdec_hevc_dpb *dpb) {
    if (!dpb) {
        return -EINVAL;
    }
    for (uint32_t i = 0U; i < VDEC_HEVC_MAX_DPB_SLOTS; i++) {
        if (!dpb->slots[i].in_use) {
            return (int)i;
        }
    }
    return -ENOSPC;
}

static uint16_t hevc_slice_type_to_frame_type(uint8_t slice_type) {
    if (slice_type == VDEC_HEVC_SLICE_I) {
        return MTK_FRAME_I;
    }
    if (slice_type == VDEC_HEVC_SLICE_B) {
        return MTK_FRAME_B;
    }
    return MTK_FRAME_P;
}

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
                                uint32_t free_cap) {
    struct vdec_hevc_dpb_slot *cur;

    if (!dpb || !sps || !sh || slot_idx < 0 || slot_idx >= (int32_t)VDEC_HEVC_MAX_DPB_SLOTS) {
        return;
    }

    cur = &dpb->slots[slot_idx];
    memset(cur, 0, sizeof(*cur));
    cur->in_use = true;
    cur->is_short_term = true;
    cur->is_long_term = false;
    cur->needed_for_output = (sh->pic_output_flag != 0U);
    cur->poc = curr_poc;
    cur->poc_lsb = sh->is_idr ? 0U : sh->slice_pic_order_cnt_lsb;
    cur->mv_idx = (uint32_t)slot_idx;
    cur->fb_va = fb_va;
    cur->y_dma = y_dma;
    cur->c_dma = c_dma;
    cur->timestamp = timestamp;
    cur->frame_type = hevc_slice_type_to_frame_type(sh->slice_type);

    dpb->first_pic_seen = true;
    if (sh->nuh_temporal_id_plus1 == 1U &&
        !sh->is_rasl && !sh->is_radl &&
        !hevc_nal_is_sublayer_nonref(sh->nal_unit_type)) {
        dpb->prev_tid0_poc_msb = poc_msb;
        dpb->prev_tid0_poc_lsb = cur->poc_lsb;
        dpb->has_prev_tid0 = true;
    }

    while (count_needed_for_output(dpb) > dpb->max_num_reorder_pics ||
           count_in_use(dpb) > dpb->max_dpb_frames) {
        if (!bump_lowest_poc(dpb, disp_out, disp_cnt, disp_cap,
                             free_out, free_cnt, free_cap)) {
            break;
        }
    }
}

void vdec_hevc_dpb_drain(struct vdec_hevc_dpb *dpb,
                         bool emit_display,
                         struct vdec_hevc_dpb_output *disp_out,
                         uint32_t *disp_cnt,
                         uint32_t disp_cap,
                         struct vdec_hevc_dpb_output *free_out,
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
    for (uint32_t i = 0U; i < VDEC_HEVC_MAX_DPB_SLOTS; i++) {
        if (dpb->slots[i].in_use) {
            dpb->slots[i].is_short_term = false;
            dpb->slots[i].is_long_term = false;
            dpb->slots[i].needed_for_output = false;
        }
    }
    reclaim_unused_dpb_slots(dpb, free_out, free_cnt, free_cap);
    dpb->prev_tid0_poc_msb = 0;
    dpb->prev_tid0_poc_lsb = 0U;
    dpb->has_prev_tid0 = false;
    dpb->no_rasl_output_flag = false;
    dpb->first_pic_seen = false;
}
