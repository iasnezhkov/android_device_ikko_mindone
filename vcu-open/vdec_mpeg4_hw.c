/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (C) 2026 iKKO MindOne Open VCU Project */

#include "vdec_mpeg4_hw.h"

#include <errno.h>
#include <stdlib.h>
#include <string.h>

#include "vcu_ipc.h"
#include "vdec_hw_common.h"

#define MP4_DCAC_MV_BUF_SIZE 0x20000U
#define MP4_DATA_PART_EXTRA_SIZE 0x4000U
#define MP4_BS_STAGE_INIT_SIZE (256U * 1024U)
#define MP4_BS_TAIL_SC_LEN 12U
#define MP4_BS_TAIL_PAD 0x300U
#define MP4_NOT_CODED_SRAM_BASE 0x600U
#define MP4_NOT_CODED_DIVISOR 1U
#define MP4_NOT_CODED_SRAM_WRITE_BIT 0x10000U
#define MP4_POLL_MAX_ITERS 10000U
#define MP4_DEFAULT_DPB_SZ 4U
#define MP4_MAX_W 2048U
#define MP4_MAX_H 1088U
#define H263_MIN_W 128U
#define H263_MIN_H 96U
#define H263_MAX_W 1408U
#define H263_MAX_H 1152U

#define MP4_VOP_I 0U
#define MP4_VOP_P 1U
#define MP4_VOP_B 2U
#define MP4_VOP_S 3U

#define MP4_REG_VLD_SHIFT24 (VDEC_VLD_OFF + 0x060U)
#define MP4_REG_VLD_CFG_84 (VDEC_VLD_OFF + 0x084U)
#define MP4_REG_VLD_VOP_HDR (VDEC_VLD_OFF + 0x088U)
#define MP4_REG_VLD_PRED_LIM0 (VDEC_VLD_OFF + 0x090U)
#define MP4_REG_VLD_PRED_LIM1 (VDEC_VLD_OFF + 0x094U)
#define MP4_REG_VLD_DC_CFG (VDEC_VLD_OFF + 0x0DCU)
#define MP4_REG_VLD_BS_PEEK (VDEC_VLD_OFF + 0x0F0U)
#define MP4_REG_VLD_QM_COMMIT (VDEC_VLD_OFF + 0x104U)
#define MP4_REG_VLD_VOL_CFG (VDEC_VLD_OFF + 0x1C4U)
#define MP4_REG_VLD_MPEG4_EN (VDEC_VLD_OFF + 0x1C8U)
#define MP4_REG_VLD_DEC_RST0 (VDEC_VLD_OFF + 0x1CCU)
#define MP4_REG_VLD_DEC_RST1 (VDEC_VLD_OFF + 0x1D0U)
#define MP4_REG_VLD_QUANT (VDEC_VLD_OFF + 0x1D4U)
#define MP4_REG_VLD_SHV_FMT (VDEC_VLD_OFF + 0x1D8U)
#define MP4_REG_VLD_DEC_TRIG (VDEC_VLD_OFF + 0x1E4U)
#define MP4_REG_VLD_BREF_CFG (VDEC_VLD_OFF + 0x1E8U)
#define MP4_REG_VLD_MODE_CFG (VDEC_VLD_OFF + 0x1FCU)
#define MP4_REG_VLD_NOT_CODED (VDEC_VLD_OFF + 0x2D4U)
#define MP4_REG_VLD_DATA_PART (VDEC_VLD_OFF + 0x2D8U)
#define MP4_REG_VLD_BUF_CFG (VDEC_VLD_OFF + 0x2DCU)
#define MP4_REG_VLD_ERR_CFG0 (VDEC_VLD_OFF + 0x2E0U)
#define MP4_REG_VLD_ERR_CFG1 (VDEC_VLD_OFF + 0x2E8U)
#define MP4_REG_VLD_CONCEAL0 (VDEC_VLD_OFF + 0x2ECU)
#define MP4_REG_VLD_CONCEAL1 (VDEC_VLD_OFF + 0x2F0U)
#define MP4_REG_VLD_ERR_CFG2 (VDEC_VLD_OFF + 0x2F4U)
#define MP4_REG_VLD_ERR_CFG3 (VDEC_VLD_OFF + 0x2F8U)
#define MP4_REG_VLD_MB_CFG0 (VDEC_VLD_OFF + 0x304U)
#define MP4_REG_VLD_MB_CFG1 (VDEC_VLD_OFF + 0x308U)
#define MP4_REG_VLD_MB_CFG2 (VDEC_VLD_OFF + 0x30CU)
#define MP4_REG_VLD_STATUS_314 (VDEC_VLD_OFF + 0x314U)
#define MP4_REG_VLD_ERR_STAT (VDEC_VLD_OFF + 0x3CCU)
#define MP4_REG_VLD_DEC_STAT (VDEC_VLD_OFF + 0x3D0U)

#define MP4_REG_VLDTOP_CRC_EN (VDEC_VLDTOP_OFF + 0x044U)
#define MP4_REG_VLDTOP_VP_TRIG (VDEC_VLDTOP_OFF + 0x090U)
#define MP4_REG_VLDTOP_SRAM_ADDR (VDEC_VLDTOP_OFF + 0x2FCU)
#define MP4_REG_VLDTOP_SRAM_DATA (VDEC_VLDTOP_OFF + 0x300U)

#define MP4_REG_MC_REF0_Y (VDEC_MC_OFF + 0x000U)
#define MP4_REG_MC_REF0_C (VDEC_MC_OFF + 0x004U)
#define MP4_REG_MC_REF1_Y (VDEC_MC_OFF + 0x008U)
#define MP4_REG_MC_REF1_C (VDEC_MC_OFF + 0x00CU)
#define MP4_REG_MC_FWD_SEL (VDEC_MC_OFF + 0x018U)
#define MP4_REG_MC_CUR_SEL (VDEC_MC_OFF + 0x024U)
#define MP4_REG_MC_MB_Y (VDEC_MC_OFF + 0x028U)
#define MP4_REG_MC_MB_X (VDEC_MC_OFF + 0x02CU)
#define MP4_REG_MC_REF2_Y (VDEC_MC_OFF + 0x09CU)
#define MP4_REG_MC_REF2_C (VDEC_MC_OFF + 0x0A0U)
#define MP4_REG_MC_MPEG4_EN (VDEC_MC_OFF + 0x1FCU)
#define MP4_REG_MC_QPEL (VDEC_MC_OFF + 0x200U)
#define MP4_REG_MC_ROUND (VDEC_MC_OFF + 0x204U)
#define MP4_REG_MC_PIC_W (VDEC_MC_OFF + 0x208U)
#define MP4_REG_MC_PIC_H (VDEC_MC_OFF + 0x20CU)
#define MP4_REG_MC_GMC_WP (VDEC_MC_OFF + 0x210U)
#define MP4_REG_MC_GMC_Y (VDEC_MC_OFF + 0x214U)
#define MP4_REG_MC_GMC_C (VDEC_MC_OFF + 0x218U)
#define MP4_REG_MC_FMT_CFG (VDEC_MC_OFF + 0x21CU)
#define MP4_REG_MC_PP_EN (VDEC_MC_OFF + 0x220U)
#define MP4_REG_MC_OUT_Y (VDEC_MC_OFF + 0x224U)
#define MP4_REG_MC_OUT_C (VDEC_MC_OFF + 0x228U)
#define MP4_REG_MC_OUT_PITCH (VDEC_MC_OFF + 0x22CU)
#define MP4_REG_MC_PP_CFG0 (VDEC_MC_OFF + 0x238U)
#define MP4_REG_MC_PP_CFG1 (VDEC_MC_OFF + 0x250U)
#define MP4_REG_MC_MB_X_MAX (VDEC_MC_OFF + 0x260U)
#define MP4_REG_MC_MB_Y_MAX (VDEC_MC_OFF + 0x264U)
#define MP4_REG_MC_CFG_658 (VDEC_MC_OFF + 0x658U)
#define MP4_REG_MC_CFG_700 (VDEC_MC_OFF + 0x700U)
#define MP4_REG_MC_CFG_920 (VDEC_MC_OFF + 0x920U)
#define MP4_REG_MC_STRIDE_MB (VDEC_MC_OFF + 0x980U)

#define MP4_REG_PP_CFG_3C (VDEC_PP_OFF + 0x03CU)

#define MP4_REG_AVCMV_CUR_MV (VDEC_AVCMV_OFF + 0x20CU)
#define MP4_REG_AVCMV_BREF_I (VDEC_AVCMV_OFF + 0x218U)
#define MP4_REG_AVCMV_CFG (VDEC_AVCMV_OFF + 0x220U)
#define MP4_REG_AVCMV_QPEL_TFF (VDEC_AVCMV_OFF + 0x2D8U)
#define MP4_REG_AVCMV_GMC_Y (VDEC_AVCMV_OFF + 0x2DCU)
#define MP4_REG_AVCMV_TRD_TRB (VDEC_AVCMV_OFF + 0x2E0U)
#define MP4_REG_AVCMV_TRDI_TRBI (VDEC_AVCMV_OFF + 0x2E4U)
#define MP4_REG_AVCMV_TRDI_P1 (VDEC_AVCMV_OFF + 0x2E8U)
#define MP4_REG_AVCMV_TRDI_M1 (VDEC_AVCMV_OFF + 0x2ECU)
#define MP4_REG_AVCMV_SCALE_P (VDEC_AVCMV_OFF + 0x2F0U)
#define MP4_REG_AVCMV_SCALE_I (VDEC_AVCMV_OFF + 0x2F4U)
#define MP4_REG_AVCMV_SCALE_IP1 (VDEC_AVCMV_OFF + 0x2F8U)
#define MP4_REG_AVCMV_SCALE_IM1 (VDEC_AVCMV_OFF + 0x2FCU)
#define MP4_REG_AVCMV_DIRECT_SA (VDEC_AVCMV_OFF + 0x30CU)
#define MP4_REG_AVCMV_DIRECT_EA0 (VDEC_AVCMV_OFF + 0x310U)
#define MP4_REG_AVCMV_DIRECT_EA1 (VDEC_AVCMV_OFF + 0x314U)

#define MP4_REG_MISC_CFG_204 (VDEC_MISC_OFF + 0x204U)

struct mp4_bitreader {
    const uint8_t *data;
    size_t size_bytes;
    size_t bit_pos;
    size_t total_bits;
    bool overflow;
};

struct mp4_vol_info {
    bool valid;
    bool short_video_header;
    uint32_t vos_profile_level;
    uint32_t visual_object_verid;
    uint32_t vol_verid;
    uint32_t vol_shape;
    uint32_t aspect_ratio_info;
    uint32_t par_width;
    uint32_t par_height;
    uint32_t vol_control_parameters;
    uint32_t low_delay;
    uint32_t vop_time_inc_res;
    uint32_t vop_time_inc_bits;
    uint32_t fixed_vop_rate;
    uint32_t fixed_vop_time_inc;
    uint32_t pic_w;
    uint32_t pic_h;
    uint32_t interlaced;
    uint32_t obmc_disable;
    uint32_t sprite_enable;
    uint32_t no_of_sprite_warping_points;
    uint32_t sprite_warping_accuracy;
    uint32_t sprite_brightness_change;
    uint32_t quant_type;
    uint32_t load_intra_quant_mat;
    uint32_t load_nonintra_quant_mat;
    uint8_t intra_quant_mat[64];
    uint8_t nonintra_quant_mat[64];
    uint32_t quarter_sample;
    uint32_t complexity_estimation_disable;
    uint32_t resync_marker_disable;
    uint32_t data_partitioned;
    uint32_t reversible_vlc;
    uint32_t source_format;
};

struct mp4_vop_info {
    bool valid;
    bool short_video_header;
    uint32_t vop_coding_type;
    uint32_t vop_coded;
    uint32_t vop_rounding_type;
    uint32_t intra_dc_vlc_thr;
    uint32_t top_field_first;
    uint32_t alternate_vertical_scan_flag;
    uint32_t vop_quant;
    uint32_t vop_fcode_forward;
    uint32_t vop_fcode_backward;
    uint32_t vop_time_increment;
    uint32_t modulo_time_base;
    bool has_gov_time;
    int32_t gov_time_sec;
    uint32_t temporal_reference;
    uint32_t source_format;
    uint32_t pic_w;
    uint32_t pic_h;
    uint32_t unrestricted_mv;
    uint32_t sac;
    uint32_t ap;
    uint32_t pb;
    bool plus_ptype;
    uint32_t gmc_eff_wp;
    int32_t gmc_y_x;
    int32_t gmc_y_y;
    int32_t gmc_c_x;
    int32_t gmc_c_y;
    size_t sc_byte_offset;
    size_t payload_bit_offset;
};

struct mp4_ref_slot {
    bool valid;
    bool displayed;
    uint64_t fb_va;
    uint64_t timestamp;
    uint16_t frame_type;
};

struct vdec_mpeg4_ctx {
    struct vdec_hw_ops hw;
    uint64_t ap_inst_addr;
    uint32_t ctx_id;
    bool is_h263;

    bool header_parsed;
    bool no_reorder;
    bool wait_key_frame;
    bool got_key_frame;
    uint32_t decode_mode;
    uint32_t capture_fourcc;
    uint32_t capture_num_planes;

    struct mp4_vol_info vol;

    uint32_t cfg_pic_w;
    uint32_t cfg_pic_h;
    uint32_t cfg_buf_w;
    uint32_t cfg_buf_h;
    uint32_t cfg_dpb_sz;
    struct vcu_v4l2_rect cfg_crop;

    int32_t time_base;
    int32_t last_time_base;
    int32_t last_non_b_time;
    int32_t prev_non_b_time;
    int32_t trd;
    int32_t trb;
    int32_t trdi;
    int32_t trbi;
    int32_t tframe;
    uint32_t prev_ref_vop_type;

    uint32_t ref_idx;
    uint32_t ref_count;
    struct mp4_ref_slot ref_fb[2];

    bool bufs_allocated;
    uint32_t alloc_w16;
    uint32_t alloc_h16;
    uint32_t alloc_h32;
    uint32_t not_coded_sz;
    uint32_t mv_direct_range;
    struct vdec_mva_buf mc_buf[3];
    struct vdec_mva_buf dcac_mv_buf;
    struct vdec_mva_buf not_coded_buf;
    struct vdec_mva_buf data_part_buf;
    struct vdec_mva_buf mv_direct_buf;
    struct vdec_mva_buf bs_stage;
    uint8_t *bs_scratch;
    uint32_t bs_scratch_cap;
};

static uint32_t align_up(uint32_t v, uint32_t a) {
    return (v + a - 1U) & ~(a - 1U);
}

static uint32_t mp4_log2_ceil(uint32_t v) {
    uint32_t n = 0U;
    uint32_t p = 1U;

    if (v >= 2U) {
        while (v > p) {
            p <<= 1;
            n++;
        }
    }
    return (n > 1U) ? n : 1U;
}

static void br_init(struct mp4_bitreader *br, const uint8_t *data, size_t size_bytes) {
    br->data = data;
    br->size_bytes = size_bytes;
    br->bit_pos = 0U;
    br->total_bits = size_bytes * 8U;
    br->overflow = false;
}

static size_t br_bits_left(const struct mp4_bitreader *br) {
    if (br->bit_pos >= br->total_bits) {
        return 0U;
    }
    return br->total_bits - br->bit_pos;
}

static uint32_t br_peek_bits(const struct mp4_bitreader *br, uint32_t n) {
    uint32_t val = 0U;
    size_t pos = br->bit_pos;

    if (n == 0U || n > 32U || pos + n > br->total_bits) {
        return 0U;
    }
    for (uint32_t i = 0U; i < n; i++) {
        uint8_t byte = br->data[pos >> 3];
        uint32_t bit = (uint32_t)((byte >> (7U - (pos & 7U))) & 1U);
        val = (val << 1) | bit;
        pos++;
    }
    return val;
}

static uint32_t br_read_bits(struct mp4_bitreader *br, uint32_t n) {
    uint32_t val = 0U;

    if (n == 0U) {
        return 0U;
    }
    if (n > 32U || br->bit_pos + n > br->total_bits) {
        br->overflow = true;
        br->bit_pos = br->total_bits;
        return 0U;
    }
    for (uint32_t i = 0U; i < n; i++) {
        uint8_t byte = br->data[br->bit_pos >> 3];
        uint32_t bit = (uint32_t)((byte >> (7U - (br->bit_pos & 7U))) & 1U);
        val = (val << 1) | bit;
        br->bit_pos++;
    }
    return val;
}

static void br_skip_bits(struct mp4_bitreader *br, size_t n) {
    if (br->bit_pos + n > br->total_bits) {
        br->overflow = true;
        br->bit_pos = br->total_bits;
        return;
    }
    br->bit_pos += n;
}

static void reg_rmw(const struct vdec_hw_ops *ops, uint32_t off,
                    uint32_t keep_mask, uint32_t set_val) {
    uint32_t old = vdec_hw_reg_read(ops, off);
    vdec_hw_reg_write(ops, off, (old & keep_mask) | set_val);
}

static bool h263_dims_from_format(uint32_t fmt, uint32_t *out_w, uint32_t *out_h) {
    switch (fmt) {
    case 1U:
        *out_w = 128U;
        *out_h = 96U;
        return true;
    case 2U:
        *out_w = 176U;
        *out_h = 144U;
        return true;
    case 3U:
        *out_w = 352U;
        *out_h = 288U;
        return true;
    case 4U:
        *out_w = 704U;
        *out_h = 576U;
        return true;
    case 5U:
        *out_w = 1408U;
        *out_h = 1152U;
        return true;
    default:
        return false;
    }
}

static uint32_t h263_format_from_dims(uint32_t w, uint32_t h) {
    if (w == 128U && h == 96U) {
        return 1U;
    }
    if (w == 176U && h == 144U) {
        return 2U;
    }
    if (w == 352U && h == 288U) {
        return 3U;
    }
    if (w == 704U && h == 576U) {
        return 4U;
    }
    if (w == 1408U && h == 1152U) {
        return 5U;
    }
    return 0U;
}

static bool find_h263_psc(const uint8_t *data, size_t size, size_t start, size_t *out_off) {
    size_t p = start;

    if (size < 3U || start + 2U >= size) {
        return false;
    }
    while (p + 2U < size) {
        const uint8_t *hit = (const uint8_t *)memchr(data + p, 0x00, (size - 2U) - p);
        size_t idx;

        if (!hit) {
            return false;
        }
        idx = (size_t)(hit - data);
        if (data[idx + 1U] == 0x00U) {
            if ((data[idx + 2U] & 0xFCU) == 0x80U) {
                *out_off = idx;
                return true;
            }
            p = idx + 1U;
        } else {
            p = idx + 2U;
        }
    }
    return false;
}

static bool find_mp4_start_code(const uint8_t *data, size_t size, size_t start,
                                size_t *out_off, uint8_t *out_code) {
    size_t p = start + 2U;

    if (size < 4U || start + 3U >= size) {
        return false;
    }
    while (p + 1U < size) {
        const uint8_t *hit = (const uint8_t *)memchr(data + p, 0x01, (size - 1U) - p);
        size_t idx;

        if (!hit) {
            return false;
        }
        idx = (size_t)(hit - data);
        if (data[idx - 1U] == 0x00U && data[idx - 2U] == 0x00U) {
            *out_off = idx - 2U;
            *out_code = data[idx + 1U];
            return true;
        }
        p = idx + 3U;
    }
    return false;
}

static void parse_quant_matrix(struct mp4_bitreader *br, uint8_t mat[64]) {
    uint8_t last = 8U;
    uint32_t i = 0U;

    for (i = 0U; i < 64U; i++) {
        uint32_t v = br_read_bits(br, 8U);
        if (br->overflow) {
            break;
        }
        if (v == 0U) {
            if (i == 0U) {
                last = 0U;
            }
            break;
        }
        mat[i] = (uint8_t)v;
        last = (uint8_t)v;
    }
    for (; i < 64U; i++) {
        mat[i] = last;
    }
}

static int parse_vol_payload(const uint8_t *data, size_t size, size_t sc_off,
                             uint32_t vos_profile_level, uint32_t vo_verid,
                             struct mp4_vol_info *out) {
    struct mp4_bitreader br;
    struct mp4_vol_info vol;
    uint32_t is_ol_id;
    uint32_t marker;

    memset(&vol, 0, sizeof(vol));
    vol.vos_profile_level = vos_profile_level;
    vol.visual_object_verid = vo_verid ? vo_verid : 1U;
    vol.vol_verid = vol.visual_object_verid;
    vol.low_delay = (vos_profile_level <= 0x08U) ? 1U : 0U;
    vol.complexity_estimation_disable = 1U;

    br_init(&br, data, size);
    br.bit_pos = (sc_off + 4U) * 8U;

    (void)br_read_bits(&br, 1U);
    (void)br_read_bits(&br, 8U);
    is_ol_id = br_read_bits(&br, 1U);
    if (is_ol_id != 0U) {
        vol.vol_verid = br_read_bits(&br, 4U);
        (void)br_read_bits(&br, 3U);
    }

    vol.aspect_ratio_info = br_read_bits(&br, 4U);
    if (vol.aspect_ratio_info == 15U) {
        vol.par_width = br_read_bits(&br, 8U);
        vol.par_height = br_read_bits(&br, 8U);
    }

    vol.vol_control_parameters = br_read_bits(&br, 1U);
    if (vol.vol_control_parameters != 0U) {
        uint32_t vbv_params;
        (void)br_read_bits(&br, 2U);
        vol.low_delay = br_read_bits(&br, 1U);
        vbv_params = br_read_bits(&br, 1U);
        if (vbv_params != 0U) {
            br_skip_bits(&br, 79U);
        }
    }

    vol.vol_shape = br_read_bits(&br, 2U);
    if (br.overflow) {
        return -EINVAL;
    }
    if (vol.vol_shape != 0U) {
        return -ENOTSUP;
    }

    marker = br_read_bits(&br, 1U);
    (void)marker;
    vol.vop_time_inc_res = br_read_bits(&br, 16U);
    if (vol.vop_time_inc_res == 0U) {
        return -EINVAL;
    }
    vol.vop_time_inc_bits = mp4_log2_ceil(vol.vop_time_inc_res);
    (void)br_read_bits(&br, 1U);

    vol.fixed_vop_rate = br_read_bits(&br, 1U);
    if (vol.fixed_vop_rate != 0U) {
        vol.fixed_vop_time_inc = br_read_bits(&br, vol.vop_time_inc_bits);
    }

    (void)br_read_bits(&br, 1U);
    vol.pic_w = br_read_bits(&br, 13U);
    (void)br_read_bits(&br, 1U);
    vol.pic_h = br_read_bits(&br, 13U);
    (void)br_read_bits(&br, 1U);

    if (br.overflow || vol.pic_w < 16U || vol.pic_h < 16U ||
        vol.pic_w > MP4_MAX_W || vol.pic_h > MP4_MAX_H) {
        return -ENOTSUP;
    }

    vol.interlaced = br_read_bits(&br, 1U);
    vol.obmc_disable = br_read_bits(&br, 1U);

    if (vol.vol_verid == 1U) {
        vol.sprite_enable = br_read_bits(&br, 1U);
    } else {
        vol.sprite_enable = br_read_bits(&br, 2U);
    }
    if (vol.sprite_enable == 1U) {
        return -ENOTSUP;
    }
    if (vol.sprite_enable == 2U) {
        vol.no_of_sprite_warping_points = br_read_bits(&br, 6U);
        vol.sprite_warping_accuracy = br_read_bits(&br, 2U);
        vol.sprite_brightness_change = br_read_bits(&br, 1U);
        if (vol.sprite_brightness_change != 0U || vol.no_of_sprite_warping_points > 1U) {
            return -ENOTSUP;
        }
    }

    if (br_read_bits(&br, 1U) != 0U) {
        return -ENOTSUP;
    }

    vol.quant_type = br_read_bits(&br, 1U);
    if (vol.quant_type != 0U) {
        vol.load_intra_quant_mat = br_read_bits(&br, 1U);
        if (vol.load_intra_quant_mat != 0U) {
            parse_quant_matrix(&br, vol.intra_quant_mat);
        }
        vol.load_nonintra_quant_mat = br_read_bits(&br, 1U);
        if (vol.load_nonintra_quant_mat != 0U) {
            parse_quant_matrix(&br, vol.nonintra_quant_mat);
        }
    }

    if (vol.vol_verid != 1U) {
        vol.quarter_sample = br_read_bits(&br, 1U);
    }
    vol.complexity_estimation_disable = br_read_bits(&br, 1U);
    if (vol.complexity_estimation_disable != 1U) {
        return -ENOTSUP;
    }

    vol.resync_marker_disable = br_read_bits(&br, 1U);
    vol.data_partitioned = br_read_bits(&br, 1U);
    if (vol.data_partitioned != 0U) {
        vol.reversible_vlc = br_read_bits(&br, 1U);
    }

    if (vol.vol_verid != 1U) {
        uint32_t newpred_enable = br_read_bits(&br, 1U);
        if (newpred_enable != 0U) {
            return -ENOTSUP;
        }
        if (br_read_bits(&br, 1U) != 0U) {
            return -ENOTSUP;
        }
    }

    if (br_read_bits(&br, 1U) != 0U) {
        return -ENOTSUP;
    }

    if (br.overflow) {
        return -EINVAL;
    }

    vol.valid = true;
    vol.short_video_header = false;
    *out = vol;
    return 0;
}

static int parse_gmc_dmv_length(struct mp4_bitreader *br) {
    uint32_t v = br_read_bits(br, 2U);
    if (v == 0U) {
        return 0;
    }
    if (v == 1U) {
        return 1 + (int)br_read_bits(br, 1U);
    }
    if (v == 2U) {
        return 3 + (int)br_read_bits(br, 1U);
    }
    for (int len = 5; len <= 14; len++) {
        if (br_read_bits(br, 1U) == 0U) {
            return len;
        }
    }
    return -1;
}

static int32_t parse_gmc_dmv_code(struct mp4_bitreader *br, int len) {
    uint32_t sign;
    int32_t base;

    if (len <= 0) {
        return 0;
    }
    sign = br_read_bits(br, 1U);
    if (sign != 0U) {
        base = (int32_t)(1U << (uint32_t)(len - 1));
    } else {
        base = -(int32_t)((1U << (uint32_t)len) - 1U);
    }
    if (len > 1) {
        base += (int32_t)br_read_bits(br, (uint32_t)(len - 1));
    }
    return base;
}

static int parse_gmc_trajectory(struct mp4_bitreader *br,
                                const struct mp4_vol_info *vol,
                                struct mp4_vop_info *vop) {
    uint32_t nwp = vol->no_of_sprite_warping_points;
    int32_t wp_x = 0;
    int32_t wp_y = 0;
    uint32_t eff = 0U;

    if (nwp > 3U) {
        return -ENOTSUP;
    }
    for (uint32_t i = 0U; i < nwp; i++) {
        int lx = parse_gmc_dmv_length(br);
        int32_t dx;
        int ly;
        int32_t dy;

        if (lx < 0) {
            return -EINVAL;
        }
        dx = parse_gmc_dmv_code(br, lx);
        if (i == 0U) {
            wp_x = dx;
        }
        (void)br_read_bits(br, 1U);

        ly = parse_gmc_dmv_length(br);
        if (ly < 0) {
            return -EINVAL;
        }
        dy = parse_gmc_dmv_code(br, ly);
        if (i == 0U) {
            wp_y = dy;
        }
        if (dx != 0 || dy != 0) {
            eff++;
        }
        (void)br_read_bits(br, 1U);
    }

    if (eff > 1U) {
        return -ENOTSUP;
    }
    vop->gmc_eff_wp = eff;
    if (eff > 0U) {
        int32_t s = (int32_t)(2U << vol->sprite_warping_accuracy);
        int32_t sx = wp_x * s;
        int32_t sy = wp_y * s;
        uint32_t shift = vol->sprite_warping_accuracy + 1U;
        int32_t cx_num = (int32_t)(((uint32_t)sx & 0xFFFFFFFCU) | (((uint32_t)sx << 1) & 4U));
        int32_t cy_num = (int32_t)(((uint32_t)sy & 0xFFFFFFFCU) | (((uint32_t)sy << 1) & 4U));

        vop->gmc_y_x = (int32_t)(((uint32_t)sx << 1) >> shift);
        vop->gmc_y_y = (int32_t)(((uint32_t)sy << 1) >> shift);
        vop->gmc_c_x = cx_num / s;
        vop->gmc_c_y = cy_num / s;
    }
    return br->overflow ? -EINVAL : 0;
}

static int parse_mp4_vop(const uint8_t *data, size_t size, size_t sc_off,
                         const struct mp4_vol_info *vol, struct mp4_vop_info *out) {
    struct mp4_bitreader br;
    struct mp4_vop_info vop;
    uint32_t mod_cnt = 0U;

    memset(&vop, 0, sizeof(vop));
    vop.sc_byte_offset = sc_off;
    vop.short_video_header = false;

    br_init(&br, data, size);
    br.bit_pos = (sc_off + 4U) * 8U;

    vop.vop_coding_type = br_read_bits(&br, 2U);
    while (br_bits_left(&br) > 0U && br_peek_bits(&br, 1U) == 1U) {
        (void)br_read_bits(&br, 1U);
        mod_cnt++;
        if (mod_cnt > 64U) {
            return -EINVAL;
        }
    }
    vop.modulo_time_base = mod_cnt;
    (void)br_read_bits(&br, 1U);
    (void)br_read_bits(&br, 1U);

    vop.vop_time_increment = br_read_bits(&br, vol->vop_time_inc_bits);
    (void)br_read_bits(&br, 1U);

    vop.vop_coded = br_read_bits(&br, 1U);
    if (br.overflow) {
        return -EINVAL;
    }

    if (vop.vop_coded == 0U) {
        vop.valid = true;
        vop.payload_bit_offset = br.bit_pos;
        *out = vop;
        return 0;
    }

    if (vop.vop_coding_type == MP4_VOP_P ||
        (vop.vop_coding_type == MP4_VOP_S && vol->sprite_enable == 2U)) {
        vop.vop_rounding_type = br_read_bits(&br, 1U);
    } else {
        vop.vop_rounding_type = 0U;
    }

    vop.intra_dc_vlc_thr = br_read_bits(&br, 3U);

    if (vol->interlaced != 0U) {
        vop.top_field_first = br_read_bits(&br, 1U);
        vop.alternate_vertical_scan_flag = br_read_bits(&br, 1U);
    }

    if (vop.vop_coding_type == MP4_VOP_S &&
        (vol->sprite_enable == 1U || vol->sprite_enable == 2U)) {
        if (vol->no_of_sprite_warping_points > 0U) {
            int grc = parse_gmc_trajectory(&br, vol, &vop);
            if (grc != 0) {
                return grc;
            }
        }
        if (vol->sprite_enable == 1U) {
            return -ENOTSUP;
        }
    }

    vop.vop_quant = br_read_bits(&br, 5U);

    if (vop.vop_coding_type != MP4_VOP_I) {
        vop.vop_fcode_forward = br_read_bits(&br, 3U);
    } else {
        vop.vop_fcode_forward = 0U;
    }

    if (vop.vop_coding_type == MP4_VOP_B) {
        vop.vop_fcode_backward = br_read_bits(&br, 3U);
    } else {
        vop.vop_fcode_backward = 0U;
    }

    if (br.overflow) {
        return -EINVAL;
    }

    vop.valid = true;
    vop.payload_bit_offset = br.bit_pos;
    *out = vop;
    return 0;
}

static int parse_h263_header(const uint8_t *data, size_t size, size_t sc_off,
                             struct mp4_vop_info *out) {
    struct mp4_bitreader br;
    struct mp4_vop_info vop;
    uint32_t psc;
    uint32_t cpm;
    uint32_t pei;

    memset(&vop, 0, sizeof(vop));
    vop.sc_byte_offset = sc_off;
    vop.short_video_header = true;
    vop.vop_coded = 1U;
    vop.vop_fcode_forward = 1U;

    br_init(&br, data, size);
    br.bit_pos = sc_off * 8U;

    psc = br_read_bits(&br, 22U);
    if (psc != 0x20U) {
        return -EINVAL;
    }
    vop.temporal_reference = br_read_bits(&br, 8U);
    (void)br_read_bits(&br, 5U);
    vop.source_format = br_read_bits(&br, 3U);

    if (vop.source_format == 7U) {
        uint32_t ufep = br_read_bits(&br, 3U);
        uint32_t custom_w = 0U;
        uint32_t custom_h = 0U;
        uint32_t ext_fmt = 0U;
        uint32_t custom_pcf = 0U;
        uint32_t mpptype_type;

        vop.plus_ptype = true;
        if (ufep == 1U) {
            ext_fmt = br_read_bits(&br, 3U);
            custom_pcf = br_read_bits(&br, 1U);
            vop.unrestricted_mv = br_read_bits(&br, 1U);
            vop.sac = br_read_bits(&br, 1U);
            vop.ap = br_read_bits(&br, 1U);
            br_skip_bits(&br, 11U);
        } else if (ufep != 0U) {
            return -ENOTSUP;
        }
        mpptype_type = br_read_bits(&br, 3U);
        if (mpptype_type > 1U) {
            return -ENOTSUP;
        }
        vop.vop_coding_type = mpptype_type;
        (void)br_read_bits(&br, 1U);
        vop.vop_rounding_type = br_read_bits(&br, 1U);
        br_skip_bits(&br, 4U);

        cpm = br_read_bits(&br, 1U);
        if (cpm != 0U) {
            (void)br_read_bits(&br, 2U);
        }
        if (ufep == 1U) {
            if (ext_fmt == 6U) {
                uint32_t pwi;
                uint32_t pli;
                (void)br_read_bits(&br, 4U);
                pwi = br_read_bits(&br, 9U);
                (void)br_read_bits(&br, 1U);
                pli = br_read_bits(&br, 9U);
                custom_w = (pwi + 1U) * 4U;
                custom_h = pli * 4U;
            } else if (!h263_dims_from_format(ext_fmt, &custom_w, &custom_h)) {
                return -ENOTSUP;
            }
            if (custom_pcf != 0U) {
                (void)br_read_bits(&br, 8U);
            }
        }
        if (custom_pcf != 0U) {
            (void)br_read_bits(&br, 2U);
        }
        if (ufep == 1U && vop.unrestricted_mv != 0U) {
            if (br_read_bits(&br, 1U) == 0U) {
                (void)br_read_bits(&br, 1U);
            }
        }
        vop.vop_quant = br_read_bits(&br, 5U);
        vop.pic_w = custom_w;
        vop.pic_h = custom_h;
        vop.source_format = h263_format_from_dims(custom_w, custom_h);
    } else {
        if (!h263_dims_from_format(vop.source_format, &vop.pic_w, &vop.pic_h)) {
            return -ENOTSUP;
        }
        vop.vop_coding_type = br_read_bits(&br, 1U);
        vop.unrestricted_mv = br_read_bits(&br, 1U);
        vop.sac = br_read_bits(&br, 1U);
        vop.ap = br_read_bits(&br, 1U);
        vop.pb = br_read_bits(&br, 1U);
        if (vop.sac != 0U || vop.ap != 0U || vop.pb != 0U) {
            return -ENOTSUP;
        }
        vop.vop_quant = br_read_bits(&br, 5U);
        cpm = br_read_bits(&br, 1U);
        if (cpm != 0U) {
            (void)br_read_bits(&br, 2U);
        }
    }

    pei = br_read_bits(&br, 1U);
    while (pei != 0U && !br.overflow) {
        (void)br_read_bits(&br, 8U);
        pei = br_read_bits(&br, 1U);
    }

    if (br.overflow) {
        return -EINVAL;
    }

    vop.valid = true;
    vop.payload_bit_offset = br.bit_pos;
    *out = vop;
    return 0;
}

static int parse_mp4_packet(struct vdec_mpeg4_ctx *h, const uint8_t *bs, size_t bs_size,
                            struct mp4_vol_info *new_vol, bool *got_vol,
                            struct mp4_vop_info *new_vop, bool *got_vop,
                            bool *unsupported) {
    uint32_t vos_pl = h->vol.vos_profile_level;
    uint32_t vo_verid = h->vol.visual_object_verid ? h->vol.visual_object_verid : 1U;
    bool has_gov_time = false;
    int32_t gov_time_sec = 0;
    size_t pos = 0U;

    *got_vol = false;
    *got_vop = false;
    *unsupported = false;

    if (h->is_h263) {
        size_t psc_off = 0U;
        if (!find_h263_psc(bs, bs_size, 0U, &psc_off)) {
            return 0;
        }
        int prc = parse_h263_header(bs, bs_size, psc_off, new_vop);
        if (prc == -ENOTSUP) {
            *unsupported = true;
            return prc;
        }
        if (prc == 0) {
            if (new_vop->plus_ptype && new_vop->pic_w == 0U && h->vol.valid) {
                new_vop->pic_w = h->vol.pic_w;
                new_vop->pic_h = h->vol.pic_h;
                new_vop->source_format = h->vol.source_format;
            }
            if (new_vop->pic_w < H263_MIN_W || new_vop->pic_h < H263_MIN_H ||
                new_vop->pic_w > H263_MAX_W || new_vop->pic_h > H263_MAX_H ||
                new_vop->source_format < 1U || new_vop->source_format > 5U) {
                *unsupported = true;
                return -ENOTSUP;
            }
            memset(new_vol, 0, sizeof(*new_vol));
            new_vol->valid = true;
            new_vol->short_video_header = true;
            new_vol->low_delay = 1U;
            new_vol->pic_w = new_vop->pic_w;
            new_vol->pic_h = new_vop->pic_h;
            new_vol->source_format = new_vop->source_format;
            new_vol->resync_marker_disable = 1U;
            *got_vol = true;
            *got_vop = true;
        }
        return prc;
    }

    while (pos + 3U < bs_size) {
        size_t sc_off = 0U;
        uint8_t code = 0U;

        if (!find_mp4_start_code(bs, bs_size, pos, &sc_off, &code)) {
            break;
        }

        if (code == 0xB0U) {
            if (sc_off + 4U < bs_size) {
                vos_pl = bs[sc_off + 4U];
            }
            pos = sc_off + 4U;
        } else if (code == 0xB5U) {
            struct mp4_bitreader br;
            br_init(&br, bs, bs_size);
            br.bit_pos = (sc_off + 4U) * 8U;
            if (br_read_bits(&br, 1U) != 0U) {
                vo_verid = br_read_bits(&br, 4U);
                (void)br_read_bits(&br, 3U);
            } else {
                vo_verid = 1U;
            }
            pos = sc_off + 4U;
        } else if (code >= 0x20U && code <= 0x2FU) {
            int prc = parse_vol_payload(bs, bs_size, sc_off, vos_pl, vo_verid, new_vol);
            if (prc == -ENOTSUP) {
                *unsupported = true;
                return prc;
            }
            if (prc == 0) {
                *got_vol = true;
            }
            pos = sc_off + 4U;
        } else if (code == 0xB3U) {
            struct mp4_bitreader br;
            uint32_t hrs;
            uint32_t mins;
            uint32_t secs;
            br_init(&br, bs, bs_size);
            br.bit_pos = (sc_off + 4U) * 8U;
            hrs = br_read_bits(&br, 5U);
            mins = br_read_bits(&br, 6U);
            (void)br_read_bits(&br, 1U);
            secs = br_read_bits(&br, 6U);
            if (!br.overflow) {
                has_gov_time = true;
                gov_time_sec = (int32_t)(hrs * 3600U + mins * 60U + secs);
            }
            pos = sc_off + 4U;
        } else if (code == 0xB6U) {
            const struct mp4_vol_info *use_vol = (*got_vol) ? new_vol : &h->vol;
            if (use_vol->valid && !use_vol->short_video_header) {
                int prc = parse_mp4_vop(bs, bs_size, sc_off, use_vol, new_vop);
                if (prc == -ENOTSUP) {
                    *unsupported = true;
                    return prc;
                }
                if (prc == 0) {
                    new_vop->has_gov_time = has_gov_time;
                    new_vop->gov_time_sec = gov_time_sec;
                    *got_vop = true;
                    return 0;
                }
            }
            pos = sc_off + 4U;
        } else {
            pos = sc_off + 4U;
        }
    }

    if (!*got_vol && !*got_vop) {
        size_t psc_off = 0U;
        if (find_h263_psc(bs, bs_size, 0U, &psc_off)) {
            int prc = parse_h263_header(bs, bs_size, psc_off, new_vop);
            if (prc == -ENOTSUP) {
                *unsupported = true;
                return prc;
            }
            if (prc == 0 && new_vop->source_format >= 1U && new_vop->source_format <= 5U) {
                memset(new_vol, 0, sizeof(*new_vol));
                new_vol->valid = true;
                new_vol->short_video_header = true;
                new_vol->low_delay = 1U;
                new_vol->pic_w = new_vop->pic_w;
                new_vol->pic_h = new_vop->pic_h;
                new_vol->source_format = new_vop->source_format;
                new_vol->resync_marker_disable = 1U;
                *got_vol = true;
                *got_vop = true;
                return 0;
            }
        }
    }

    return 0;
}

static void update_temporal_state(struct vdec_mpeg4_ctx *h, const struct mp4_vop_info *vop) {
    int32_t display_time;
    int32_t vop_time;

    if (vop->short_video_header) {
        return;
    }

    if (vop->vop_coding_type != MP4_VOP_B) {
        h->last_time_base = h->time_base;
        if (vop->has_gov_time) {
            h->time_base = vop->gov_time_sec;
        }
        display_time = h->time_base;
        h->time_base += (int32_t)vop->modulo_time_base;
        display_time += (int32_t)vop->modulo_time_base;
    } else {
        display_time = h->last_time_base + (int32_t)vop->modulo_time_base;
    }

    vop_time = display_time * (int32_t)h->vol.vop_time_inc_res + (int32_t)vop->vop_time_increment;

    if (vop->vop_coding_type != MP4_VOP_B) {
        h->prev_non_b_time = h->last_non_b_time;
        h->last_non_b_time = vop_time;
        h->trd = h->last_non_b_time - h->prev_non_b_time;
    } else {
        h->trb = vop_time - h->prev_non_b_time;
        if (h->vol.interlaced != 0U) {
            if (h->tframe == -1) {
                h->tframe = h->trb;
            }
            if (h->tframe > 0) {
                int32_t half = h->tframe / 2;
                uint32_t denom = (uint32_t)h->tframe;
                uint32_t t_cur = (uint32_t)(vop_time + half) / denom;
                uint32_t t_prev = (uint32_t)(h->prev_non_b_time + half) / denom;
                uint32_t t_last = (uint32_t)(h->last_non_b_time + half) / denom;
                h->trbi = (int32_t)((t_cur - t_prev) << 1);
                h->trdi = (int32_t)((t_last - t_prev) << 1);
            }
        }
    }
}

static uint16_t vop_to_mtk_frame_type(uint32_t vop_coding_type) {
    switch (vop_coding_type) {
    case MP4_VOP_I:
        return MTK_FRAME_I;
    case MP4_VOP_B:
        return MTK_FRAME_B;
    default:
        return MTK_FRAME_P;
    }
}

static bool is_zero_reorder(const struct vdec_mpeg4_ctx *h) {
    if (h->is_h263 || h->vol.short_video_header || h->vol.low_delay != 0U) {
        return true;
    }
    if (h->no_reorder || h->decode_mode == 5U) {
        return true;
    }
    return false;
}

static void free_working_buffers(struct vdec_mpeg4_ctx *h) {
    if (!h || !h->hw.free_mva) {
        return;
    }
    for (uint32_t i = 0U; i < 3U; i++) {
        if (h->mc_buf[i].iova) {
            h->hw.free_mva(h->hw.ctx, &h->mc_buf[i]);
        }
    }
    if (h->dcac_mv_buf.iova) {
        h->hw.free_mva(h->hw.ctx, &h->dcac_mv_buf);
    }
    if (h->not_coded_buf.iova) {
        h->hw.free_mva(h->hw.ctx, &h->not_coded_buf);
    }
    if (h->data_part_buf.iova) {
        h->hw.free_mva(h->hw.ctx, &h->data_part_buf);
    }
    if (h->mv_direct_buf.iova) {
        h->hw.free_mva(h->hw.ctx, &h->mv_direct_buf);
    }
    h->bufs_allocated = false;
    h->alloc_w16 = 0U;
    h->alloc_h16 = 0U;
    h->alloc_h32 = 0U;
    h->not_coded_sz = 0U;
    h->mv_direct_range = 0U;
}

static int ensure_working_buffers(struct vdec_mpeg4_ctx *h, uint32_t pic_w, uint32_t pic_h) {
    uint32_t w16 = align_up(pic_w, 16U);
    uint32_t h16 = align_up(pic_h, 16U);
    uint32_t h32 = align_up(pic_h, 32U);
    uint32_t mb_w = w16 >> 4;
    uint32_t mb_h = h16 >> 4;
    uint32_t total_mb = mb_w * mb_h;
    uint32_t y_sz = w16 * h32;
    uint32_t c_sz = y_sz / 2U;
    uint32_t mc_sz = align_up(y_sz + c_sz, 4096U);
    uint32_t nc_sz = ((total_mb + 127U) >> 1) & ~63U;
    uint32_t nc_alloc = align_up(nc_sz < 64U ? 64U : nc_sz, 4096U);
    uint32_t dp_raw = ((w16 >> 3) & ~1U) * h16;
    uint32_t dp_alloc = align_up(dp_raw + MP4_DATA_PART_EXTRA_SIZE, 4096U);
    uint32_t mv_range = total_mb * 16U;
    uint32_t mv_alloc = align_up(total_mb * 32U, 4096U);
    int rc;

    if (nc_sz < 64U) {
        nc_sz = 64U;
    }

    if (h->bufs_allocated && h->alloc_w16 == w16 && h->alloc_h16 == h16 && h->alloc_h32 == h32) {
        return 0;
    }

    free_working_buffers(h);

    if (!h->hw.alloc_mva) {
        return -EINVAL;
    }

    for (uint32_t i = 0U; i < 3U; i++) {
        rc = h->hw.alloc_mva(h->hw.ctx, mc_sz, true, false, &h->mc_buf[i]);
        if (rc != 0) {
            free_working_buffers(h);
            return rc;
        }
        if (h->mc_buf[i].cpu_va) {
            uint8_t *p = (uint8_t *)h->mc_buf[i].cpu_va;
            memset(p, 0x00, y_sz);
            memset(p + y_sz, 0x80, c_sz);
            vdec_hw_wc_barrier();
            if (h->hw.unmap_iova) {
                h->hw.unmap_iova(h->hw.ctx, h->mc_buf[i].cpu_va, h->mc_buf[i].size);
                h->mc_buf[i].cpu_va = NULL;
            }
        }
    }

    rc = h->hw.alloc_mva(h->hw.ctx, MP4_DCAC_MV_BUF_SIZE, false, false, &h->dcac_mv_buf);
    if (rc != 0) {
        free_working_buffers(h);
        return rc;
    }

    rc = h->hw.alloc_mva(h->hw.ctx, nc_alloc, true, false, &h->not_coded_buf);
    if (rc != 0 || !h->not_coded_buf.cpu_va) {
        free_working_buffers(h);
        return (rc != 0) ? rc : -ENOMEM;
    }
    memset(h->not_coded_buf.cpu_va, 0, nc_alloc);
    vdec_hw_wc_barrier();

    rc = h->hw.alloc_mva(h->hw.ctx, dp_alloc, false, false, &h->data_part_buf);
    if (rc != 0) {
        free_working_buffers(h);
        return rc;
    }

    rc = h->hw.alloc_mva(h->hw.ctx, mv_alloc, false, false, &h->mv_direct_buf);
    if (rc != 0) {
        free_working_buffers(h);
        return rc;
    }

    h->alloc_w16 = w16;
    h->alloc_h16 = h16;
    h->alloc_h32 = h32;
    h->not_coded_sz = nc_sz;
    h->mv_direct_range = mv_range;
    h->bufs_allocated = true;
    return 0;
}

static int ensure_bs_scratch(struct vdec_mpeg4_ctx *h, uint32_t min_bytes) {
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
    need = align_up(min_bytes, 4096U);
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

static int ensure_bs_stage(struct vdec_mpeg4_ctx *h, uint32_t needed_bytes) {
    uint32_t alloc_sz;

    if (needed_bytes == 0U || needed_bytes > UINT32_MAX - 4095U) {
        return -ENOMEM;
    }
    if (h->bs_stage.iova && h->bs_stage.cpu_va && h->bs_stage.size >= needed_bytes) {
        return 0;
    }
    if (!h->hw.alloc_mva) {
        return -EINVAL;
    }
    if (h->bs_stage.iova && h->hw.free_mva) {
        h->hw.free_mva(h->hw.ctx, &h->bs_stage);
    }

    alloc_sz = align_up(needed_bytes, 4096U);
    if (alloc_sz < MP4_BS_STAGE_INIT_SIZE) {
        alloc_sz = MP4_BS_STAGE_INIT_SIZE;
    }
    return h->hw.alloc_mva(h->hw.ctx, alloc_sz, true, false, &h->bs_stage);
}

static void hw_set_init_reg(const struct vdec_hw_ops *ops) {
    vdec_hw_reg_write(ops, VDEC_REG_MISC_STATUS_CTL, 0U);
    (void)vdec_hw_wait_vld_sram(ops, 50000U);
    vdec_hw_reg_write(ops, VDEC_REG_VLD_RESET, 0x101U);
    vdec_hw_reg_write(ops, VDEC_REG_MISC_CLK_CFG0, 0U);
    vdec_hw_reg_write(ops, VDEC_REG_MISC_CLK_CFG1, 0U);
    vdec_hw_reg_write(ops, VDEC_REG_MISC_CLK_CFG2, 0U);
    vdec_hw_reg_write(ops, VDEC_REG_MISC_SAFE_BRK, 1U);
    vdec_hw_reg_write(ops, VDEC_REG_VLD_RESET, 0U);
    vdec_hw_reg_write(ops, VDEC_REG_SYS_RESET, 1U);
    vdec_hw_reg_write(ops, VDEC_REG_MISC_WP_CTL, 1U);
}

static int hw_init_barrel_shifter_mp4(const struct vdec_hw_ops *ops,
                                      uint64_t bs_iova,
                                      uint32_t bs_len,
                                      uint32_t bit_cnt) {
    bool fetch_ok = false;

    vdec_hw_reg_write(ops, MP4_REG_VLD_DEC_RST1, 0x100U);

    if (bit_cnt >= 513U) {
        uint32_t adv_blocks = bit_cnt >> 9;
        uint32_t adv_bytes = adv_blocks << 6;
        bs_iova += adv_bytes;
        if (bs_len > adv_bytes) {
            bs_len -= adv_bytes;
        } else {
            bs_len = 0U;
        }
        bit_cnt &= 511U;
    }

    (void)vdec_hw_reg_read(ops, VDEC_REG_VLD_SRAM_STAT);
    vdec_hw_reg_write(ops, VDEC_REG_VLD_BSA, (uint32_t)(bs_iova >> 6));
    vdec_hw_reg_write(ops, VDEC_REG_VLD_BEA, (uint32_t)((bs_iova + bs_len) >> 6) + 0xAU);
    vdec_hw_reg_write(ops, VDEC_REG_VLD_RPTR, (uint32_t)bs_iova);
    vdec_hw_reg_write(ops, VDEC_REG_VLD_WPTR, (uint32_t)(bs_iova + bs_len + 0x240U));
    vdec_hw_reg_write(ops, VDEC_REG_VLD_RESET, 0x100U);
    vdec_hw_reg_write(ops, VDEC_REG_VLD_RESET, 0U);
    reg_rmw(ops, MP4_REG_VLD_DEC_RST1, ~0x100U, 0x100U);

    vdec_hw_reg_write(ops, VDEC_REG_VLD_SHIFT_CTL, 0x00100000U);
    for (uint32_t i = 0U; i < MP4_POLL_MAX_ITERS; i++) {
        if ((vdec_hw_reg_read(ops, VDEC_REG_VLD_FETCH_RDY) & 1U) != 0U) {
            fetch_ok = true;
            break;
        }
    }
    if (!fetch_ok) {
        return -EIO;
    }

    vdec_hw_reg_write(ops, VDEC_REG_VLD_SHIFT_CTL, 0x00800000U);
    (void)vdec_hw_reg_read(ops, MP4_REG_VLD_BS_PEEK);

    while (bit_cnt >= 24U) {
        (void)vdec_hw_reg_read(ops, MP4_REG_VLD_SHIFT24);
        bit_cnt -= 24U;
    }
    if (bit_cnt > 0U) {
        (void)vdec_hw_reg_read(ops, VDEC_VLD_OFF + (bit_cnt << 2));
    }
    (void)vdec_hw_reg_read(ops, MP4_REG_VLD_BS_PEEK);

    vdec_hw_reg_write(ops, MP4_REG_VLD_DEC_RST0, 1U);
    vdec_hw_reg_write(ops, MP4_REG_VLD_DEC_RST0, 0U);
    vdec_hw_reg_write(ops, MP4_REG_VLD_DEC_RST1, 1U);
    vdec_hw_reg_write(ops, MP4_REG_VLD_DEC_RST1, 0U);
    vdec_hw_reg_write(ops, VDEC_REG_VLD_SHIFT_CTL, 0x08000000U);
    vdec_hw_reg_write(ops, MP4_REG_VLD_DEC_RST1, 0U);
    vdec_hw_reg_write(ops, MP4_REG_VLDTOP_CRC_EN, 0xFFFFFFFFU);
    reg_rmw(ops, MP4_REG_VLD_CFG_84, 0xFFFFFFFFU, 0x600U);
    vdec_hw_reg_write(ops, MP4_REG_VLD_DC_CFG, 0x00B00000U);
    return 0;
}

static uint32_t pack_scale_signed(int64_t num_lo, int64_t num_hi, int32_t denom) {
    int32_t lo;
    int32_t hi;

    if (denom == 0) {
        return 0U;
    }
    lo = (int32_t)(num_lo / (int64_t)denom);
    hi = (int32_t)(num_hi / (int64_t)denom);
    return ((uint32_t)lo & 0xFFFFU) | (((uint32_t)hi & 0xFFFFU) << 16);
}

static uint32_t pack_scale_unsigned(uint32_t num_lo, uint32_t num_hi, uint32_t denom) {
    uint32_t lo;
    uint32_t hi;

    if (denom == 0U) {
        return 0U;
    }
    lo = num_lo / denom;
    hi = num_hi / denom;
    return (lo & 0xFFFFU) | ((hi & 0xFFFFU) << 16);
}

static void hw_write_quant_matrices(const struct vdec_hw_ops *ops,
                                    const struct mp4_vol_info *vol) {
    if (vol->load_intra_quant_mat != 0U) {
        for (uint32_t off = 0U; off < 64U; off += 4U) {
            uint32_t w = ((uint32_t)vol->intra_quant_mat[off] << 24) |
                         ((uint32_t)vol->intra_quant_mat[off + 1U] << 16) |
                         ((uint32_t)vol->intra_quant_mat[off + 2U] << 8) |
                         (uint32_t)vol->intra_quant_mat[off + 3U];
            vdec_hw_reg_write(ops, VDEC_REG_VLD_SCALE_ADDR, off);
            vdec_hw_reg_write(ops, VDEC_REG_VLD_SCALE_DATA, w);
        }
        vdec_hw_reg_write(ops, MP4_REG_VLD_QM_COMMIT, 0x100U);
    }

    if (vol->load_nonintra_quant_mat != 0U) {
        for (uint32_t off = 0U; off < 64U; off += 4U) {
            uint32_t w = ((uint32_t)vol->nonintra_quant_mat[off] << 24) |
                         ((uint32_t)vol->nonintra_quant_mat[off + 1U] << 16) |
                         ((uint32_t)vol->nonintra_quant_mat[off + 2U] << 8) |
                         (uint32_t)vol->nonintra_quant_mat[off + 3U];
            vdec_hw_reg_write(ops, VDEC_REG_VLD_SCALE_ADDR, 0x40U + off);
            vdec_hw_reg_write(ops, VDEC_REG_VLD_SCALE_DATA, w);
        }
        vdec_hw_reg_write(ops, MP4_REG_VLD_QM_COMMIT, 0x200U);
    }
}

static void hw_sram_copy_not_coded(struct vdec_mpeg4_ctx *h, bool to_sram) {
    const struct vdec_hw_ops *ops = &h->hw;
    uint32_t bytes = h->not_coded_sz / MP4_NOT_CODED_DIVISOR;
    uint32_t words = bytes >> 2;
    uint32_t base_addr = MP4_NOT_CODED_SRAM_BASE << 2;
    uint32_t *cpu_words = (uint32_t *)h->not_coded_buf.cpu_va;

    if (!cpu_words || words == 0U) {
        return;
    }

    if (to_sram) {
        for (uint32_t i = 0U; i < words; i++) {
            vdec_hw_reg_write(ops, MP4_REG_VLDTOP_SRAM_ADDR,
                              MP4_NOT_CODED_SRAM_WRITE_BIT + base_addr + i);
            vdec_hw_reg_write(ops, MP4_REG_VLDTOP_SRAM_DATA, cpu_words[i]);
        }
    } else {
        for (uint32_t i = 0U; i < words; i++) {
            vdec_hw_reg_write(ops, MP4_REG_VLDTOP_SRAM_ADDR, base_addr + i);
            cpu_words[i] = vdec_hw_reg_read(ops, MP4_REG_VLDTOP_SRAM_DATA);
        }
    }
}

static int hw_decode_vp_copy(struct vdec_mpeg4_ctx *h,
                             uint32_t src_ref_slot,
                             uint64_t out_y_dma,
                             uint64_t out_c_dma,
                             uint32_t *out_err) {
    const struct vdec_hw_ops *ops = &h->hw;
    uint32_t w16 = h->alloc_w16;
    uint32_t h16 = h->alloc_h16;
    uint32_t h32 = h->alloc_h32;
    uint32_t mb_w = w16 >> 4;
    uint32_t mb_h = h16 >> 4;
    uint64_t y_plane_sz = (uint64_t)w16 * (uint64_t)h32;
    uint64_t src_iova = h->mc_buf[src_ref_slot & 1U].iova;
    int32_t isr_status = 0;
    int rc;

    hw_set_init_reg(ops);
    vdec_hw_reg_write(ops, VDEC_REG_MISC_MODE, 1U);

    vdec_hw_reg_write(ops, MP4_REG_MC_REF0_Y, (uint32_t)(src_iova >> 9));
    vdec_hw_reg_write(ops, MP4_REG_MC_REF0_C, (uint32_t)((src_iova + y_plane_sz) >> 8));
    vdec_hw_reg_write(ops, MP4_REG_MC_REF1_Y, (uint32_t)(out_y_dma >> 9));
    vdec_hw_reg_write(ops, MP4_REG_MC_REF1_C, (uint32_t)(out_c_dma >> 8));
    vdec_hw_reg_write(ops, MP4_REG_MC_REF2_Y, (uint32_t)(h->mc_buf[2].iova >> 9));
    vdec_hw_reg_write(ops, MP4_REG_MC_REF2_C, (uint32_t)((h->mc_buf[2].iova + y_plane_sz) >> 8));
    vdec_hw_reg_write(ops, MP4_REG_MC_CUR_SEL, 1U);
    vdec_hw_reg_write(ops, MP4_REG_MC_FWD_SEL, 0U);
    vdec_hw_reg_write(ops, MP4_REG_MC_PP_EN, 0U);
    vdec_hw_reg_write(ops, MP4_REG_MC_STRIDE_MB, mb_w);
    vdec_hw_reg_write(ops, MP4_REG_MC_PIC_W, h->cfg_pic_w);
    vdec_hw_reg_write(ops, MP4_REG_MC_PIC_H, h->cfg_pic_h);

    vdec_hw_reg_write(ops, VDEC_REG_VLDTOP_PIC_MB,
                      ((mb_w - 1U) & 0xFFFFU) | (((mb_h - 1U) & 0xFFFFU) << 16));
    vdec_hw_reg_write(ops, VDEC_REG_VLDTOP_PIC_WH, w16 | (h16 << 16));
    vdec_hw_reg_write(ops, MP4_REG_VLDTOP_VP_TRIG, 2U);
    vdec_hw_reg_write(ops, MP4_REG_VLDTOP_VP_TRIG, 3U);

    if (!ops->wait_isr) {
        return -EINVAL;
    }
    rc = ops->wait_isr(ops->ctx, h->ap_inst_addr, h->ctx_id, MTK_VDEC_CORE, &isr_status);

    vdec_hw_reg_write(ops, VDEC_REG_MISC_CLK_CFG0, 0U);
    vdec_hw_reg_write(ops, VDEC_REG_MISC_CLK_CFG1, 0U);
    vdec_hw_reg_write(ops, VDEC_REG_MISC_CLK_CFG2, 0U);
    vdec_hw_reg_write(ops, VDEC_REG_SYS_GCON_EN, 1U);

    if (out_err) {
        *out_err = vdec_hw_reg_read(ops, MP4_REG_VLD_ERR_STAT);
    }
    if (rc != 0 || isr_status != 0) {
        return (isr_status == -1) ? -ETIMEDOUT : ((rc != 0) ? rc : -EIO);
    }
    return 0;
}

static int hw_decode_vop(struct vdec_mpeg4_ctx *h,
                         const struct mp4_vop_info *vop,
                         uint32_t target_ref_idx,
                         uint64_t out_y_dma,
                         uint64_t out_c_dma,
                         uint64_t bs_iova,
                         uint32_t bs_len,
                         uint32_t bit_cnt,
                         uint32_t *out_err) {
    const struct vdec_hw_ops *ops = &h->hw;
    const struct mp4_vol_info *vol = &h->vol;
    uint32_t w16 = h->alloc_w16;
    uint32_t h16 = h->alloc_h16;
    uint32_t h32 = h->alloc_h32;
    uint32_t mb_w = w16 >> 4;
    uint32_t mb_h = h16 >> 4;
    uint32_t total_mb = mb_w * mb_h;
    uint64_t y_plane_sz = (uint64_t)w16 * (uint64_t)h32;
    uint32_t vld_1e8 = 0x100U;
    uint32_t vld_088;
    uint32_t vld_1c4;
    uint32_t gmc_avcmv;
    int32_t isr_status = 0;
    int rc;

    hw_set_init_reg(ops);

    vdec_hw_reg_write(ops, VDEC_REG_MISC_ULTRA_CFG, 0x0065FF10U);
    reg_rmw(ops, MP4_REG_MC_FMT_CFG, ~0x30000U, 0x30000U);
    vdec_hw_reg_write(ops, VDEC_REG_MISC_MODE, 1U);

    vdec_hw_reg_write(ops, MP4_REG_AVCMV_TRD_TRB,
                      ((uint32_t)h->trd & 0xFFFFU) | ((uint32_t)h->trb << 16));
    vdec_hw_reg_write(ops, MP4_REG_AVCMV_TRDI_TRBI,
                      ((uint32_t)h->trdi & 0xFFFFU) | ((uint32_t)h->trbi << 16));
    vdec_hw_reg_write(ops, MP4_REG_AVCMV_TRDI_P1,
                      ((uint32_t)(h->trdi + 1) & 0xFFFFU) | ((uint32_t)(h->trbi + 1) << 16));
    vdec_hw_reg_write(ops, MP4_REG_AVCMV_TRDI_M1,
                      ((uint32_t)(h->trdi - 1) & 0xFFFFU) | ((uint32_t)(h->trbi - 1) << 16));

    vdec_hw_reg_write(ops, MP4_REG_AVCMV_SCALE_P,
                      pack_scale_signed((int64_t)(h->trd - h->trb) * 16384,
                                        (int64_t)h->trb * 16384,
                                        h->trd));
    vdec_hw_reg_write(ops, MP4_REG_AVCMV_SCALE_I,
                      pack_scale_signed((int64_t)(h->trdi - h->trbi) * 16384,
                                        (int64_t)h->trbi * 16384,
                                        h->trdi));
    vdec_hw_reg_write(ops, MP4_REG_AVCMV_SCALE_IP1,
                      (h->trdi != -1) ?
                      pack_scale_signed((int64_t)(h->trdi - h->trbi) * 16384,
                                        (int64_t)h->trbi * 16384 + 16384,
                                        h->trdi + 1) : 0U);
    vdec_hw_reg_write(ops, MP4_REG_AVCMV_SCALE_IM1,
                      (h->trdi != 1) ?
                      pack_scale_unsigned((uint32_t)(h->trdi - h->trbi) << 14,
                                          ((uint32_t)h->trbi << 14) - 0x4000U,
                                          (uint32_t)(h->trdi - 1)) : 0U);

    vdec_hw_reg_write(ops, MP4_REG_AVCMV_QPEL_TFF,
                      (vol->quarter_sample & 1U) | ((vop->top_field_first & 1U) << 1));
    if (vol->quarter_sample != 0U) {
        gmc_avcmv = ((uint32_t)vop->gmc_y_x << 16) | ((uint32_t)vop->gmc_y_y & 0xFFFFU);
    } else {
        gmc_avcmv = (((uint32_t)vop->gmc_y_x << 15) & 0xFFFF0000U) |
                    (((uint32_t)vop->gmc_y_y >> 1) & 0xFFFFU);
    }
    vdec_hw_reg_write(ops, MP4_REG_AVCMV_GMC_Y, gmc_avcmv);

    vdec_hw_reg_write(ops, MP4_REG_AVCMV_CUR_MV, (uint32_t)(h->mv_direct_buf.iova >> 4));
    reg_rmw(ops, MP4_REG_AVCMV_BREF_I, ~1U,
            (vop->vop_coding_type == MP4_VOP_B && h->prev_ref_vop_type == MP4_VOP_I) ? 1U : 0U);
    reg_rmw(ops, MP4_REG_AVCMV_CFG, ~0x2000U, 0x2000U);
    vdec_hw_reg_write(ops, MP4_REG_AVCMV_DIRECT_SA, (uint32_t)(h->mv_direct_buf.iova >> 4));
    vdec_hw_reg_write(ops, MP4_REG_AVCMV_DIRECT_EA0,
                      (uint32_t)((h->mv_direct_buf.iova + h->mv_direct_range) >> 4) - 1U);
    vdec_hw_reg_write(ops, MP4_REG_AVCMV_DIRECT_EA1,
                      (uint32_t)((h->mv_direct_buf.iova + h->mv_direct_range) >> 4) - 1U);
    reg_rmw(ops, MP4_REG_AVCMV_CFG, ~2U, 2U);

    vdec_hw_reg_write(ops, MP4_REG_MC_MPEG4_EN, 1U);
    vdec_hw_reg_write(ops, MP4_REG_MC_QPEL, vol->quarter_sample);
    vdec_hw_reg_write(ops, MP4_REG_MC_ROUND, vop->vop_rounding_type);
    vdec_hw_reg_write(ops, MP4_REG_MC_PIC_W, w16 & 0x1FFFU);
    vdec_hw_reg_write(ops, MP4_REG_MC_PIC_H, h16 & 0x1FFFU);
    vdec_hw_reg_write(ops, MP4_REG_MC_FMT_CFG, 0U);
    if (vop->gmc_eff_wp != 0U) {
        vdec_hw_reg_write(ops, MP4_REG_MC_GMC_WP, vop->gmc_eff_wp);
        vdec_hw_reg_write(ops, MP4_REG_MC_GMC_Y,
                          ((uint32_t)vop->gmc_y_x << 16) | ((uint32_t)vop->gmc_y_y & 0xFFFFU));
        vdec_hw_reg_write(ops, MP4_REG_MC_GMC_C,
                          ((uint32_t)vop->gmc_c_x << 16) | ((uint32_t)vop->gmc_c_y & 0xFFFFU));
    }

    vdec_hw_reg_write(ops, MP4_REG_MC_REF0_Y, (uint32_t)(h->mc_buf[0].iova >> 9));
    vdec_hw_reg_write(ops, MP4_REG_MC_REF0_C, (uint32_t)((h->mc_buf[0].iova + y_plane_sz) >> 8));
    vdec_hw_reg_write(ops, MP4_REG_MC_REF1_Y, (uint32_t)(h->mc_buf[1].iova >> 9));
    vdec_hw_reg_write(ops, MP4_REG_MC_REF1_C, (uint32_t)((h->mc_buf[1].iova + y_plane_sz) >> 8));
    vdec_hw_reg_write(ops, MP4_REG_MC_REF2_Y, (uint32_t)(h->mc_buf[2].iova >> 9));
    vdec_hw_reg_write(ops, MP4_REG_MC_REF2_C, (uint32_t)((h->mc_buf[2].iova + y_plane_sz) >> 8));
    vdec_hw_reg_write(ops, MP4_REG_MC_CUR_SEL,
                      (vop->vop_coding_type == MP4_VOP_B) ? 4U : target_ref_idx);
    vdec_hw_reg_write(ops, MP4_REG_MC_FWD_SEL, target_ref_idx ^ 1U);

    reg_rmw(ops, MP4_REG_MC_CFG_920, ~0x01000000U, 0x01000000U);
    vdec_hw_reg_write(ops, MP4_REG_MC_STRIDE_MB, mb_w);
    reg_rmw(ops, MP4_REG_PP_CFG_3C, ~0x10000000U, 0x10000000U);
    vdec_hw_reg_write(ops, MP4_REG_MC_PP_EN, 1U);
    vdec_hw_reg_write(ops, MP4_REG_MC_OUT_Y, (uint32_t)(out_y_dma >> 9));
    vdec_hw_reg_write(ops, MP4_REG_MC_OUT_C, (uint32_t)(out_c_dma >> 8));
    vdec_hw_reg_write(ops, MP4_REG_MC_OUT_PITCH, mb_w);
    vdec_hw_reg_write(ops, MP4_REG_MC_CFG_700, 0U);
    vdec_hw_reg_write(ops, MP4_REG_MC_PP_CFG0, 3U);
    vdec_hw_reg_write(ops, MP4_REG_MC_PP_CFG1, 0U);
    reg_rmw(ops, MP4_REG_MC_CFG_658, ~1U, 0U);
    vdec_hw_reg_write(ops, MP4_REG_MC_MB_X_MAX, mb_w - 1U);
    vdec_hw_reg_write(ops, MP4_REG_MC_MB_Y_MAX, mb_h - 1U);

    if (!vop->short_video_header) {
        hw_write_quant_matrices(ops, vol);
    }

    if (vop->vop_coding_type == MP4_VOP_B) {
        if (h->prev_ref_vop_type == MP4_VOP_I) {
            vld_1e8 = 0x103U;
        } else if (h->prev_ref_vop_type == MP4_VOP_S) {
            vld_1e8 = 0x101U;
        }
    }
    reg_rmw(ops, MP4_REG_VLD_BREF_CFG, ~0x103U, vld_1e8);
    vdec_hw_reg_write(ops, MP4_REG_VLD_MPEG4_EN, 0x00010001U);

    vld_088 = (vop->vop_coding_type << 21) |
              ((vop->top_field_first & 1U) << 26) |
              ((vop->alternate_vertical_scan_flag & 1U) << 17) |
              (((vop->short_video_header ? 1U : vop->vop_fcode_forward) & 7U) << 12) |
              ((vop->vop_fcode_backward & 7U) << 4);
    vdec_hw_reg_write(ops, MP4_REG_VLD_VOP_HDR, vld_088);

    vld_1c4 = ((vol->resync_marker_disable & 1U) << 26) |
              ((vol->quarter_sample & 1U) << 25) |
              ((vol->quant_type & 1U) << 24) |
              ((vol->interlaced & 1U) << 22) |
              ((vol->data_partitioned & 1U) << 21) |
              ((((vop->vop_coding_type == MP4_VOP_B) ? 0U : vol->reversible_vlc) & 1U) << 20) |
              ((vop->short_video_header ? 1U : 0U) << 19) |
              (vol->vop_time_inc_res & 0xFFFFU);
    reg_rmw(ops, MP4_REG_VLD_VOL_CFG, 0xF8070000U, vld_1c4);

    vdec_hw_reg_write(ops, MP4_REG_VLD_SHV_FMT, vop->short_video_header ? vol->source_format : 0U);
    vdec_hw_reg_write(ops, MP4_REG_VLD_QUANT,
                      ((vop->intra_dc_vlc_thr & 7U) << 8) | (vop->vop_quant & 0x1FU));
    vdec_hw_reg_write(ops, MP4_REG_VLD_PRED_LIM0, 0x1FFU);
    vdec_hw_reg_write(ops, MP4_REG_VLD_PRED_LIM1, 0x1FFU);

    vdec_hw_reg_write(ops, VDEC_REG_VLDTOP_PIC_MB,
                      ((mb_w - 1U) & 0x1FFU) | (((mb_h - 1U) & 0x1FFU) << 16));
    vdec_hw_reg_write(ops, VDEC_REG_VLDTOP_PIC_WH,
                      (h->cfg_pic_w + 15U) | ((h->cfg_pic_h + 15U) << 16));
    vdec_hw_reg_write(ops, VDEC_REG_VLDTOP_PRED_ADDR, (uint32_t)h->dcac_mv_buf.iova);

    vdec_hw_reg_write(ops, MP4_REG_VLD_NOT_CODED, (uint32_t)h->not_coded_buf.iova);
    vdec_hw_reg_write(ops, MP4_REG_VLD_DATA_PART, (uint32_t)h->data_part_buf.iova);
    vdec_hw_reg_write(ops, MP4_REG_VLD_BUF_CFG, 0x06000000U | (h->not_coded_sz >> 4));
    vdec_hw_reg_write(ops, MP4_REG_VLD_MODE_CFG, vop->short_video_header ? 0x21U : 0x31U);

    reg_rmw(ops, MP4_REG_VLD_ERR_CFG0, ~0x00FF0000U, 0U);
    vdec_hw_reg_write(ops, MP4_REG_VLD_ERR_CFG2, 0x02800040U);
    vdec_hw_reg_write(ops, MP4_REG_VLD_ERR_CFG3, 0x00008003U);
    reg_rmw(ops, MP4_REG_VLD_ERR_CFG3, ~0x840U, vop->short_video_header ? 0x840U : 0U);
    if (vop->short_video_header) {
        reg_rmw(ops, MP4_REG_VLD_ERR_CFG2, ~0x100000U, 0U);
    }

    reg_rmw(ops, MP4_REG_VLD_MB_CFG0, ~0x03800000U, 0x03800000U);
    reg_rmw(ops, MP4_REG_VLD_MB_CFG1, 0xFFFFU, total_mb << 16);
    vdec_hw_reg_write(ops, MP4_REG_VLD_MB_CFG2, total_mb | (total_mb << 16));
    vdec_hw_reg_write(ops, MP4_REG_VLD_ERR_CFG1, 0U);

    rc = hw_init_barrel_shifter_mp4(ops, bs_iova, bs_len, bit_cnt);
    if (rc != 0) {
        return rc;
    }

    if (vop->vop_coding_type == MP4_VOP_B) {
        hw_sram_copy_not_coded(h, true);
    }

    if (vop->vop_coding_type == MP4_VOP_I) {
        reg_rmw(ops, MP4_REG_VLD_CONCEAL0, ~3U, 0U);
        reg_rmw(ops, MP4_REG_VLD_CONCEAL1, ~0x03FF03FFU, 0x000103FFU);
    } else {
        reg_rmw(ops, MP4_REG_VLD_CONCEAL0, ~0x4FU, 0x45U);
    }

    if (vop->short_video_header) {
        reg_rmw(ops, MP4_REG_VLD_ERR_CFG1, ~0x80000U, 0x80000U);
        reg_rmw(ops, MP4_REG_VLD_CONCEAL1, ~0x10000000U, 0x10000000U);
    } else {
        reg_rmw(ops, MP4_REG_VLD_ERR_CFG1, ~0x20000U, 0x20000U);
        reg_rmw(ops, MP4_REG_VLD_CONCEAL1, ~0x08000000U, 0x08000000U);
    }
    reg_rmw(ops, MP4_REG_VLD_MB_CFG0, ~0x8000U, 0x8000U);

    if (vol->data_partitioned != 0U) {
        reg_rmw(ops, MP4_REG_VLD_CONCEAL0, ~0x20000U, 0x20000U);
    }
    if (vop->vop_coding_type == MP4_VOP_I) {
        reg_rmw(ops, MP4_REG_VLD_CONCEAL0, ~0x10000U, 0x10000U);
    }

    reg_rmw(ops, MP4_REG_MISC_CFG_204, ~8U, 8U);

    vdec_hw_reg_write(ops, MP4_REG_VLD_DEC_TRIG, 1U);
    vdec_hw_reg_write(ops, MP4_REG_VLD_DEC_TRIG, 0U);

    if (!ops->wait_isr) {
        return -EINVAL;
    }
    rc = ops->wait_isr(ops->ctx, h->ap_inst_addr, h->ctx_id, MTK_VDEC_CORE, &isr_status);

    vdec_hw_reg_write(ops, VDEC_REG_MISC_CLK_CFG0, 0U);
    vdec_hw_reg_write(ops, VDEC_REG_MISC_CLK_CFG1, 0U);
    vdec_hw_reg_write(ops, VDEC_REG_MISC_CLK_CFG2, 0U);
    vdec_hw_reg_write(ops, VDEC_REG_SYS_GCON_EN, 1U);

    (void)vdec_hw_reg_read(ops, MP4_REG_MC_MB_Y);
    (void)vdec_hw_reg_read(ops, MP4_REG_MC_MB_X);
    if (out_err) {
        *out_err = vdec_hw_reg_read(ops, MP4_REG_VLD_ERR_STAT);
    }
    (void)vdec_hw_reg_read(ops, MP4_REG_VLD_DEC_STAT);
    (void)vdec_hw_reg_read(ops, MP4_REG_VLD_STATUS_314);

    if (rc != 0 || isr_status != 0) {
        return (isr_status == -1) ? -ETIMEDOUT : ((rc != 0) ? rc : -EIO);
    }

    if (vop->vop_coding_type == MP4_VOP_P) {
        hw_sram_copy_not_coded(h, false);
    }

    return 0;
}

static void dpb_drain(struct vdec_mpeg4_ctx *h, struct vdec_vsi *vsi, bool emit_disp) {
    uint32_t cur = h->ref_idx & 1U;
    uint32_t old = cur ^ 1U;

    if (h->ref_fb[cur].valid) {
        if (emit_disp && !h->ref_fb[cur].displayed) {
            (void)vdec_ring_push_fb(&vsi->list_disp, h->ref_fb[cur].fb_va,
                                    h->ref_fb[cur].timestamp, 0U,
                                    h->ref_fb[cur].frame_type, VDEC_FB_NO_FLAGS);
            h->ref_fb[cur].displayed = true;
        }
    }

    if (h->ref_fb[old].valid) {
        (void)vdec_ring_push_fb(&vsi->list_free, h->ref_fb[old].fb_va,
                                h->ref_fb[old].timestamp, 0U,
                                h->ref_fb[old].frame_type, VDEC_FB_NO_FLAGS);
        memset(&h->ref_fb[old], 0, sizeof(h->ref_fb[old]));
    }
    if (h->ref_fb[cur].valid) {
        (void)vdec_ring_push_fb(&vsi->list_free, h->ref_fb[cur].fb_va,
                                h->ref_fb[cur].timestamp, 0U,
                                h->ref_fb[cur].frame_type, VDEC_FB_NO_FLAGS);
        memset(&h->ref_fb[cur], 0, sizeof(h->ref_fb[cur]));
    }
    h->ref_count = 0U;
}

static void populate_vsi(struct vdec_mpeg4_ctx *h,
                         struct vdec_vsi *vsi,
                         const struct mp4_vol_info *vol) {
    uint32_t num_planes = h->capture_num_planes ? h->capture_num_planes :
                          (vsi->dec.fb_num_planes ? vsi->dec.fb_num_planes : 1U);
    uint32_t buf_w = align_up(vol->pic_w, 16U);
    uint32_t buf_h = align_up(vol->pic_h, 32U);
    uint32_t y_sz = buf_w * buf_h;
    uint32_t c_sz = y_sz / 2U;

    memset(&vsi->pic, 0, sizeof(vsi->pic));
    vsi->pic.pic_w = vol->pic_w;
    vsi->pic.pic_h = vol->pic_h;
    vsi->pic.buf_w = buf_w;
    vsi->pic.buf_h = buf_h;
    if (num_planes >= 2U) {
        vsi->pic.fb_sz[0] = y_sz;
        vsi->pic.fb_sz[1] = c_sz;
    } else {
        vsi->pic.fb_sz[0] = y_sz + c_sz;
        vsi->pic.fb_sz[1] = 0U;
    }
    vsi->pic.bitdepth = 8U;
    vsi->pic.layout_mode = 0U;
    vsi->pic.fourcc = h->capture_fourcc ? h->capture_fourcc : VCU_PIX_FMT_NV12;
    vsi->pic.field = 0U;

    vsi->crop.left = 0;
    vsi->crop.top = 0;
    vsi->crop.width = vol->pic_w;
    vsi->crop.height = vol->pic_h;

    memset(&vsi->color_desc, 0, sizeof(vsi->color_desc));
    if (vol->fixed_vop_rate != 0U && vol->vop_time_inc_res != 0U &&
        vol->fixed_vop_time_inc != 0U) {
        vsi->time_per_frame.numerator = vol->fixed_vop_time_inc;
        vsi->time_per_frame.denominator = vol->vop_time_inc_res;
    } else {
        vsi->time_per_frame.numerator = 0U;
        vsi->time_per_frame.denominator = 0U;
    }

    vsi->dec.dpb_sz = MP4_DEFAULT_DPB_SZ;
    vsi->dec.fb_num_planes = num_planes;
    vsi->input_driven = 0U;
    vsi->output_async = 0U;
    vsi->interlacing = vol->interlaced ? 1U : 0U;
    vsi->codec_fmt = h->is_h263 ? VCU_PIX_FMT_H263 : VCU_PIX_FMT_MPEG4;

    h->cfg_pic_w = vol->pic_w;
    h->cfg_pic_h = vol->pic_h;
    h->cfg_buf_w = buf_w;
    h->cfg_buf_h = buf_h;
    h->cfg_dpb_sz = MP4_DEFAULT_DPB_SZ;
    h->cfg_crop = vsi->crop;
}

static int mp4_common_init(void **out_priv, const struct vdec_hw_ops *hw_ops,
                           uint64_t ap_inst_addr, uint32_t ctx_id, bool is_h263) {
    struct vdec_mpeg4_ctx *h;

    if (!out_priv || !hw_ops) {
        return -EINVAL;
    }

    h = (struct vdec_mpeg4_ctx *)calloc(1U, sizeof(*h));
    if (!h) {
        return -ENOMEM;
    }
    h->hw = *hw_ops;
    h->ap_inst_addr = ap_inst_addr;
    h->ctx_id = ctx_id;
    h->is_h263 = is_h263;
    h->capture_fourcc = VCU_PIX_FMT_NV12;
    h->capture_num_planes = 1U;
    h->tframe = -1;

    *out_priv = h;
    return 0;
}

static int mpeg4_init(void **out_priv, const struct vdec_hw_ops *hw_ops,
                      uint64_t ap_inst_addr, uint32_t ctx_id) {
    return mp4_common_init(out_priv, hw_ops, ap_inst_addr, ctx_id, false);
}

static int h263_init(void **out_priv, const struct vdec_hw_ops *hw_ops,
                     uint64_t ap_inst_addr, uint32_t ctx_id) {
    return mp4_common_init(out_priv, hw_ops, ap_inst_addr, ctx_id, true);
}

static int mp4_reset(void *priv, struct vdec_vsi *vsi, uint32_t drain_type) {
    struct vdec_mpeg4_ctx *h = (struct vdec_mpeg4_ctx *)priv;
    bool emit_disp;

    if (!h || !vsi) {
        return -EINVAL;
    }

    emit_disp = (drain_type == VDEC_DRAIN || drain_type == VDEC_DRAIN_EOS);
    dpb_drain(h, vsi, emit_disp);
    h->got_key_frame = false;
    h->time_base = 0;
    h->last_time_base = 0;
    h->last_non_b_time = 0;
    h->prev_non_b_time = 0;
    h->trd = 0;
    h->trb = 0;
    h->trdi = 0;
    h->trbi = 0;
    h->tframe = -1;
    h->prev_ref_vop_type = 0U;
    h->ref_idx = 0U;
    return 0;
}

static int mp4_set_param(void *priv, struct vdec_vsi *vsi, uint32_t id,
                         const uint32_t data[10]) {
    struct vdec_mpeg4_ctx *h = (struct vdec_mpeg4_ctx *)priv;

    if (!h || !vsi) {
        return -EINVAL;
    }

    switch (id) {
    case SET_PARAM_DEC_PARAMS:
        h->decode_mode = vsi->dec_params.decode_mode;
        h->wait_key_frame = (vsi->dec_params.wait_key_frame != 0U);
        if (h->decode_mode == 5U) {
            h->no_reorder = true;
        }
        return 0;
    case SET_PARAM_NO_REORDER:
        h->no_reorder = (data[0] != 0U);
        return 0;
    case SET_PARAM_FB_NUM_PLANES:
        if (data[0] >= 1U && data[0] <= 2U) {
            h->capture_num_planes = data[0];
        }
        return 0;
    case SET_PARAM_WAIT_KEY_FRAME:
        h->wait_key_frame = (data[0] != 0U);
        return 0;
    case SET_PARAM_DECODE_MODE:
        h->decode_mode = data[0];
        if (h->decode_mode == 5U) {
            h->no_reorder = true;
        }
        return 0;
    default:
        return 0;
    }
}

static int mp4_start(void *priv, struct vdec_vsi *vsi, const uint32_t data[6]) {
    struct vdec_mpeg4_ctx *h = (struct vdec_mpeg4_ctx *)priv;
    uint32_t bs_size;
    uint64_t bs_dma;
    uint64_t bs_va;
    uint64_t fb_va;
    const uint8_t *bs_cpu = NULL;
    struct mp4_vol_info parsed_vol;
    struct mp4_vop_info parsed_vop;
    bool got_vol = false;
    bool got_vop = false;
    bool unsupported = false;
    uint64_t y_dma;
    uint64_t c_dma;
    uint32_t hw_err = 0U;
    uint32_t target_ref_idx;
    bool zero_reorder;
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
        dpb_drain(h, vsi, true);
        if (fb_va != 0ULL) {
            (void)vdec_ring_push_fb(&vsi->list_free, fb_va, 0ULL, 0U, 0U, 0U);
        }
        if (bs_va != 0ULL) {
            (void)vdec_ring_push_bs(&vsi->list_free_bs, bs_va);
        }
        return 0;
    }

    if (!h->hw.map_iova || !h->hw.unmap_iova) {
        return -EINVAL;
    }
    if (bs_size > UINT32_MAX - 4096U) {
        return -EINVAL;
    }

    const uint8_t *bs_buf = NULL;

    bs_cpu = (const uint8_t *)h->hw.map_iova(h->hw.ctx, bs_dma, bs_size, false);
    if (!bs_cpu) {
        vcu_log_msg(0, h->hw.log_level,
                    "%s map_iova failed ctx=%u dma=0x%llx sz=%u",
                    h->is_h263 ? "h263" : "mpeg4",
                    h->ctx_id, (unsigned long long)bs_dma, bs_size);
        return -EIO;
    }

    rc = ensure_bs_scratch(h, bs_size);
    if (rc != 0) {
        h->hw.unmap_iova(h->hw.ctx, (void *)(uintptr_t)bs_cpu, bs_size);
        return rc;
    }
    memcpy(h->bs_scratch, bs_cpu, bs_size);
    h->hw.unmap_iova(h->hw.ctx, (void *)(uintptr_t)bs_cpu, bs_size);
    bs_cpu = NULL;
    bs_buf = h->bs_scratch;

    memset(&parsed_vol, 0, sizeof(parsed_vol));
    memset(&parsed_vop, 0, sizeof(parsed_vop));
    (void)parse_mp4_packet(h, bs_buf, bs_size, &parsed_vol, &got_vol,
                           &parsed_vop, &got_vop, &unsupported);

    if (unsupported) {
        vsi->dec.vdec_changed_info = VDEC_HW_NOT_SUPPORT;
        if (bs_va != 0ULL) {
            (void)vdec_ring_push_bs(&vsi->list_free_bs, bs_va);
        }
        if (fb_va != 0ULL) {
            (void)vdec_ring_push_fb(&vsi->list_free, fb_va, 0ULL, 0U, 0U, 0U);
        }
        return 0;
    }

    if (!h->header_parsed || fb_va == 0ULL) {
        if (got_vol) {
            h->vol = parsed_vol;
            h->tframe = -1;
        }
        if (!h->vol.valid) {
            vsi->dec.vdec_changed_info = VDEC_NEED_SEQ_HEADER;
            if (bs_va != 0ULL) {
                (void)vdec_ring_push_bs(&vsi->list_free_bs, bs_va);
            }
            return 0;
        }
        populate_vsi(h, vsi, &h->vol);
        h->header_parsed = true;
        vsi->dec.vdec_changed_info = VDEC_RES_CHANGE;
        return 0;
    }

    if (got_vol) {
        uint32_t nbuf_w = align_up(parsed_vol.pic_w, 16U);
        uint32_t nbuf_h = align_up(parsed_vol.pic_h, 32U);
        if (parsed_vol.pic_w != h->cfg_pic_w || parsed_vol.pic_h != h->cfg_pic_h ||
            nbuf_w != h->cfg_buf_w || nbuf_h != h->cfg_buf_h) {
            dpb_drain(h, vsi, true);
            h->vol = parsed_vol;
            h->tframe = -1;
            populate_vsi(h, vsi, &h->vol);
            vsi->dec.vdec_changed_info = VDEC_RES_CHANGE;
            (void)vdec_ring_push_fb(&vsi->list_free, fb_va, 0ULL, 0U, 0U, 0U);
            return 0;
        }
        h->vol = parsed_vol;
    }

    if (!got_vop) {
        if (bs_va != 0ULL) {
            (void)vdec_ring_push_bs(&vsi->list_free_bs, bs_va);
        }
        (void)vdec_ring_push_fb(&vsi->list_free, fb_va, 0ULL, 0U, 0U, 0U);
        vsi->dec.vdec_changed_info = VDEC_OUTPUT_NOT_GENERATED;
        return 0;
    }

    if (h->wait_key_frame && !h->got_key_frame && parsed_vop.vop_coding_type != MP4_VOP_I) {
        if (bs_va != 0ULL) {
            (void)vdec_ring_push_bs(&vsi->list_free_bs, bs_va);
        }
        (void)vdec_ring_push_fb(&vsi->list_free, fb_va, 0ULL, 0U, 0U, 0U);
        vsi->dec.vdec_changed_info = VDEC_OUTPUT_NOT_GENERATED;
        return 0;
    }
    if (parsed_vop.vop_coding_type == MP4_VOP_I) {
        h->got_key_frame = true;
    }

    if (parsed_vop.vop_coding_type == MP4_VOP_B && h->ref_count < 2U) {
        if (bs_va != 0ULL) {
            (void)vdec_ring_push_bs(&vsi->list_free_bs, bs_va);
        }
        (void)vdec_ring_push_fb(&vsi->list_free, fb_va, 0ULL, 0U, 0U, 0U);
        vsi->dec.vdec_changed_info = VDEC_OUTPUT_NOT_GENERATED;
        return 0;
    }

    y_dma = vsi->dec.fb_dma[0];
    if (y_dma == 0ULL) {
        vcu_log_msg(0, h->hw.log_level,
                    "%s y_dma==0 ctx=%u fb_va=0x%llx planes=%u",
                    h->is_h263 ? "h263" : "mpeg4",
                    h->ctx_id, (unsigned long long)fb_va, vsi->dec.fb_num_planes);
        return -EINVAL;
    }
    if (vsi->dec.fb_num_planes >= 2U && vsi->dec.fb_dma[1] != 0ULL) {
        c_dma = vsi->dec.fb_dma[1];
    } else {
        c_dma = y_dma + (uint64_t)h->cfg_buf_w * (uint64_t)h->cfg_buf_h;
    }

    rc = ensure_working_buffers(h, h->cfg_pic_w, h->cfg_pic_h);
    if (rc != 0) {
        vcu_log_msg(0, h->hw.log_level,
                    "%s ensure_working_buffers failed ctx=%u rc=%d",
                    h->is_h263 ? "h263" : "mpeg4", h->ctx_id, rc);
        return rc;
    }

    update_temporal_state(h, &parsed_vop);

    if (!h->hw.lock_core || !h->hw.unlock_core) {
        return -EINVAL;
    }

    if (parsed_vop.vop_coded == 0U) {
        uint32_t src_slot = (parsed_vop.vop_coding_type == MP4_VOP_B && h->ref_count >= 2U) ?
                            (h->ref_idx ^ 1U) : h->ref_idx;

        rc = h->hw.lock_core(h->hw.ctx, h->ap_inst_addr, h->ctx_id);
        if (rc != 0) {
            vcu_log_msg(0, h->hw.log_level,
                        "%s lock_core failed (vp) ctx=%u rc=%d",
                        h->is_h263 ? "h263" : "mpeg4", h->ctx_id, rc);
            return rc;
        }
        rc = hw_decode_vp_copy(h, src_slot, y_dma, c_dma, &hw_err);
        (void)h->hw.unlock_core(h->hw.ctx, h->ap_inst_addr, h->ctx_id);

        if (rc != 0) {
            vsi->dec.error_code[MTK_VDEC_CORE] = (uint32_t)(-rc);
            if (bs_va != 0ULL) {
                (void)vdec_ring_push_bs(&vsi->list_free_bs, bs_va);
            }
            (void)vdec_ring_push_fb(&vsi->list_free, fb_va, 0ULL, 0U, 0U, 0U);
            return rc;
        }
        if ((hw_err & 0x100U) != 0U) {
            vsi->dec.error_map = hw_err;
        }
        vsi->hw_proc_cnt[MTK_VDEC_CORE]++;
        if (bs_va != 0ULL) {
            (void)vdec_ring_push_bs(&vsi->list_free_bs, bs_va);
        }

        if (parsed_vop.vop_coding_type != MP4_VOP_B &&
            h->ref_fb[h->ref_idx].valid && !h->ref_fb[h->ref_idx].displayed) {
            (void)vdec_ring_push_fb(&vsi->list_disp, h->ref_fb[h->ref_idx].fb_va,
                                    h->ref_fb[h->ref_idx].timestamp, 0U,
                                    h->ref_fb[h->ref_idx].frame_type, VDEC_FB_NO_FLAGS);
            h->ref_fb[h->ref_idx].displayed = true;
        }
        (void)vdec_ring_push_fb(&vsi->list_disp, fb_va, vsi->dec.timestamp, 0U,
                                vop_to_mtk_frame_type(parsed_vop.vop_coding_type),
                                VDEC_FB_NO_FLAGS);
        (void)vdec_ring_push_fb(&vsi->list_free, fb_va, vsi->dec.timestamp, 0U,
                                vop_to_mtk_frame_type(parsed_vop.vop_coding_type),
                                VDEC_FB_NO_FLAGS);
        return 0;
    }

    {
        uint32_t stage_start = (uint32_t)parsed_vop.sc_byte_offset;
        uint32_t stage_copy_len = bs_size - stage_start;
        uint32_t stage_bs_len;
        uint32_t stage_total;
        uint32_t rel_bit_cnt = (uint32_t)(parsed_vop.payload_bit_offset -
                                          parsed_vop.sc_byte_offset * 8U);
        uint8_t *dst;
        static const uint8_t mp4_tail[MP4_BS_TAIL_SC_LEN] = {
            0x00U, 0x00U, 0x01U, 0xB6U,
            0x00U, 0x00U, 0x01U, 0xB6U,
            0x00U, 0x00U, 0x01U, 0xB6U
        };
        static const uint8_t h263_tail[MP4_BS_TAIL_SC_LEN] = {
            0x00U, 0x00U, 0x00U, 0x00U,
            0x00U, 0xFCU, 0x00U, 0xFCU,
            0x00U, 0xFCU, 0x00U, 0xFCU
        };

        if (stage_copy_len > UINT32_MAX - (MP4_BS_TAIL_SC_LEN + MP4_BS_TAIL_PAD)) {
            return -EINVAL;
        }
        stage_bs_len = stage_copy_len + MP4_BS_TAIL_SC_LEN;
        stage_total = stage_bs_len + MP4_BS_TAIL_PAD;

        rc = ensure_bs_stage(h, stage_total);
        if (rc != 0) {
            vcu_log_msg(0, h->hw.log_level,
                        "%s ensure_bs_stage failed ctx=%u rc=%d",
                        h->is_h263 ? "h263" : "mpeg4", h->ctx_id, rc);
            return rc;
        }

        dst = (uint8_t *)h->bs_stage.cpu_va;
        memcpy(dst, bs_buf + stage_start, stage_copy_len);
        memcpy(dst + stage_copy_len,
               parsed_vop.short_video_header ? h263_tail : mp4_tail,
               MP4_BS_TAIL_SC_LEN);
        memset(dst + stage_bs_len, 0, MP4_BS_TAIL_PAD);
        vdec_hw_wc_barrier();

        target_ref_idx = (parsed_vop.vop_coding_type == MP4_VOP_B) ?
                         h->ref_idx : (h->ref_idx ^ 1U);

        rc = h->hw.lock_core(h->hw.ctx, h->ap_inst_addr, h->ctx_id);
        if (rc != 0) {
            vcu_log_msg(0, h->hw.log_level,
                        "%s lock_core failed ctx=%u rc=%d",
                        h->is_h263 ? "h263" : "mpeg4", h->ctx_id, rc);
            return rc;
        }

        rc = hw_decode_vop(h, &parsed_vop, target_ref_idx, y_dma, c_dma,
                           h->bs_stage.iova, stage_bs_len, rel_bit_cnt, &hw_err);

        (void)h->hw.unlock_core(h->hw.ctx, h->ap_inst_addr, h->ctx_id);
    }

    if (rc != 0) {
        vcu_log_msg(0, h->hw.log_level,
                    "%s hw_decode_vop failed ctx=%u rc=%d err=0x%x",
                    h->is_h263 ? "h263" : "mpeg4", h->ctx_id, rc, hw_err);
        vsi->dec.error_code[MTK_VDEC_CORE] = (uint32_t)(-rc);
        if (bs_va != 0ULL) {
            (void)vdec_ring_push_bs(&vsi->list_free_bs, bs_va);
        }
        (void)vdec_ring_push_fb(&vsi->list_free, fb_va, 0ULL, 0U, 0U, 0U);
        return rc;
    }

    if ((hw_err & 0x100U) != 0U) {
        vsi->dec.error_map = hw_err;
        vcu_log_msg(0, h->hw.log_level,
                    "%s hw decode err=0x%x ctx=%u type=%u",
                    h->is_h263 ? "h263" : "mpeg4",
                    hw_err, h->ctx_id, parsed_vop.vop_coding_type);
    }

    vsi->hw_proc_cnt[MTK_VDEC_CORE]++;
    if (bs_va != 0ULL) {
        (void)vdec_ring_push_bs(&vsi->list_free_bs, bs_va);
    }

    zero_reorder = is_zero_reorder(h);

    if (parsed_vop.vop_coding_type == MP4_VOP_B) {
        (void)vdec_ring_push_fb(&vsi->list_disp, fb_va, vsi->dec.timestamp, 0U,
                                MTK_FRAME_B, VDEC_FB_NO_FLAGS);
        (void)vdec_ring_push_fb(&vsi->list_free, fb_va, vsi->dec.timestamp, 0U,
                                MTK_FRAME_B, VDEC_FB_NO_FLAGS);
    } else {
        uint16_t ftype = vop_to_mtk_frame_type(parsed_vop.vop_coding_type);
        uint32_t prev_idx = h->ref_idx & 1U;
        uint32_t next_idx = target_ref_idx & 1U;

        if (h->ref_fb[prev_idx].valid && !h->ref_fb[prev_idx].displayed) {
            (void)vdec_ring_push_fb(&vsi->list_disp, h->ref_fb[prev_idx].fb_va,
                                    h->ref_fb[prev_idx].timestamp, 0U,
                                    h->ref_fb[prev_idx].frame_type, VDEC_FB_NO_FLAGS);
            h->ref_fb[prev_idx].displayed = true;
        }

        h->ref_idx = next_idx;
        if (h->ref_fb[next_idx].valid) {
            (void)vdec_ring_push_fb(&vsi->list_free, h->ref_fb[next_idx].fb_va,
                                    h->ref_fb[next_idx].timestamp, 0U,
                                    h->ref_fb[next_idx].frame_type, VDEC_FB_NO_FLAGS);
            memset(&h->ref_fb[next_idx], 0, sizeof(h->ref_fb[next_idx]));
        }

        if (zero_reorder) {
            (void)vdec_ring_push_fb(&vsi->list_disp, fb_va, vsi->dec.timestamp, 0U,
                                    ftype, VDEC_FB_NO_FLAGS);
            (void)vdec_ring_push_fb(&vsi->list_free, fb_va, vsi->dec.timestamp, 0U,
                                    ftype, VDEC_FB_NO_FLAGS);
        } else {
            h->ref_fb[next_idx].valid = true;
            h->ref_fb[next_idx].displayed = false;
            h->ref_fb[next_idx].fb_va = fb_va;
            h->ref_fb[next_idx].timestamp = vsi->dec.timestamp;
            h->ref_fb[next_idx].frame_type = ftype;
        }

        if (h->ref_count < 2U) {
            h->ref_count++;
        }
        h->prev_ref_vop_type = parsed_vop.vop_coding_type;
    }

    return 0;
}

static void mp4_deinit(void *priv) {
    struct vdec_mpeg4_ctx *h = (struct vdec_mpeg4_ctx *)priv;

    if (!h) {
        return;
    }
    free_working_buffers(h);
    if (h->bs_stage.iova && h->hw.free_mva) {
        h->hw.free_mva(h->hw.ctx, &h->bs_stage);
    }
    free(h->bs_scratch);
    free(h);
}

const struct vdec_codec_ops vdec_mpeg4_codec_ops = {
    .name = "mpeg4",
    .codec_id = VDEC_CODEC_MPEG4,
    .codec_bit = VDEC_OPEN_CODEC_MPEG4,
    .fourcc = VCU_PIX_FMT_MPEG4,
    .profile_mask = 0x3U,
    .max_level = 8U,
    .min_w = 16U,
    .max_w = MP4_MAX_W,
    .step_w = 16U,
    .min_h = 16U,
    .max_h = MP4_MAX_H,
    .step_h = 32U,
    .init = mpeg4_init,
    .start = mp4_start,
    .set_param = mp4_set_param,
    .reset = mp4_reset,
    .deinit = mp4_deinit
};

const struct vdec_codec_ops vdec_h263_codec_ops = {
    .name = "h263",
    .codec_id = VDEC_CODEC_H263,
    .codec_bit = VDEC_OPEN_CODEC_H263,
    .fourcc = VCU_PIX_FMT_H263,
    .profile_mask = 0x4U,
    .max_level = 7U,
    .min_w = H263_MIN_W,
    .max_w = H263_MAX_W,
    .step_w = 16U,
    .min_h = H263_MIN_H,
    .max_h = H263_MAX_H,
    .step_h = 32U,
    .init = h263_init,
    .start = mp4_start,
    .set_param = mp4_set_param,
    .reset = mp4_reset,
    .deinit = mp4_deinit
};
