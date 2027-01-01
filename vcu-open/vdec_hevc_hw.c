/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (C) 2026 iKKO MindOne Open VCU Project */

#include "vdec_hevc_hw.h"

#include <errno.h>
#include <stdlib.h>
#include <string.h>

#include "vcu_ipc.h"
#include "vdec_hevc_parse.h"
#include "vdec_hw_common.h"

#define HEVC_BS_STAGE_INIT_SIZE (512U * 1024U)
#define HEVC_BS_SENTINEL_LEN 5U
#define HEVC_BS_TAIL_PAD 0x200U

#define HEVC_REG_VLDTOP_CTB_WH (VDEC_VLDTOP_OFF + 0x094U)

#define HEVC_REG_MC_PIC_W (VDEC_MC_OFF + 0x208U)
#define HEVC_REG_MC_PIC_H (VDEC_MC_OFF + 0x20CU)
#define HEVC_REG_MC_PP_EN (VDEC_MC_OFF + 0x220U)
#define HEVC_REG_MC_OUT_Y (VDEC_MC_OFF + 0x224U)
#define HEVC_REG_MC_OUT_C (VDEC_MC_OFF + 0x228U)
#define HEVC_REG_MC_OUT_PITCH (VDEC_MC_OFF + 0x22CU)
#define HEVC_REG_MC_PP_CFG0 (VDEC_MC_OFF + 0x238U)
#define HEVC_REG_MC_PP_CFG1 (VDEC_MC_OFF + 0x250U)
#define HEVC_REG_MC_MB_X_MAX (VDEC_MC_OFF + 0x260U)
#define HEVC_REG_MC_MB_Y_MAX (VDEC_MC_OFF + 0x264U)
#define HEVC_REG_MC_L0REF_Y_BASE (VDEC_MC_OFF + 0x45CU)
#define HEVC_REG_MC_L1REF_Y_BASE (VDEC_MC_OFF + 0x4DCU)
#define HEVC_REG_MC_10B_EC_MODE (VDEC_MC_OFF + 0x800U)
#define HEVC_REG_MC_8B_EC_MODE (VDEC_MC_OFF + 0x818U)
#define HEVC_REG_MC_STRIDE_MB (VDEC_MC_OFF + 0x980U)
#define HEVC_REG_MC_UFO_EN (VDEC_MC_OFF + 0xA60U)
#define HEVC_REG_MC_CFG_AF8 (VDEC_MC_OFF + 0xAF8U)
#define HEVC_REG_MC_CFG_B5C (VDEC_MC_OFF + 0xB5CU)
#define HEVC_REG_MC_L0REF_C_BASE (VDEC_MC_OFF + 0xBE0U)
#define HEVC_REG_MC_L1REF_C_BASE (VDEC_MC_OFF + 0xC60U)
#define HEVC_REG_MC_10BIT_EN (VDEC_MC_OFF + 0xCECU)

#define HEVC_REG_MV_L0_BASE (VDEC_AVCMV_OFF + 0x000U)
#define HEVC_REG_MV_L1_BASE (VDEC_AVCMV_OFF + 0x040U)
#define HEVC_REG_MV_CUR_MV (VDEC_AVCMV_OFF + 0x20CU)
#define HEVC_REG_MV_CLOSEST_L0 (VDEC_AVCMV_OFF + 0x210U)
#define HEVC_REG_MV_NO_BWD_PRED (VDEC_AVCMV_OFF + 0x320U)
#define HEVC_REG_MV_LT_FLAGS (VDEC_AVCMV_OFF + 0x324U)
#define HEVC_REG_MV_DPB_IDS (VDEC_AVCMV_OFF + 0x328U)
#define HEVC_REG_MV_L0_POC_BASE (VDEC_AVCMV_OFF + 0x338U)
#define HEVC_REG_MV_L1_POC_BASE (VDEC_AVCMV_OFF + 0x378U)

#define HEVC_REG_PP_ERR_HANDLE (VDEC_PP_OFF + 0x040U)
#define HEVC_REG_PP_SCALE_SRAM (VDEC_PP_OFF + 0x504U)
#define HEVC_REG_PP_SCALE_EN (VDEC_PP_OFF + 0x630U)
#define HEVC_REG_PP_SCALE_DC0 (VDEC_PP_OFF + 0x634U)
#define HEVC_REG_PP_SCALE_DC1 (VDEC_PP_OFF + 0x638U)
#define HEVC_REG_PP_ULTRA (VDEC_PP_OFF + 0xB80U)
#define HEVC_REG_PP_10BIT_EN (VDEC_PP_OFF + 0xB8CU)
#define HEVC_REG_PP_10BIT_COMPACT (VDEC_PP_OFF + 0xB90U)

#define HEVC_REG_MISC_ESL_LCU (VDEC_MISC_OFF + 0x1F0U)
#define HEVC_REG_UFO_JUMP (VDEC_UFO_OFF + 0x00CU)

#define HEVC_REG_VLD_BS_PEEK (VDEC_HEVCVLD_OFF + 0x000U)
#define HEVC_REG_VLD_BS_SHIFT1 (VDEC_HEVCVLD_OFF + 0x004U)
#define HEVC_REG_VLD_BS_SHIFT8 (VDEC_HEVCVLD_OFF + 0x020U)
#define HEVC_REG_VLD_BS_SHIFT32 (VDEC_HEVCVLD_OFF + 0x080U)
#define HEVC_REG_VLD_CTL (VDEC_HEVCVLD_OFF + 0x084U)
#define HEVC_REG_VLD_BITS_RST (VDEC_HEVCVLD_OFF + 0x088U)
#define HEVC_REG_VLD_DEC_START (VDEC_HEVCVLD_OFF + 0x090U)
#define HEVC_REG_VLD_HW_TRIG (VDEC_HEVCVLD_OFF + 0x094U)
#define HEVC_REG_VLD_UE (VDEC_HEVCVLD_OFF + 0x098U)
#define HEVC_REG_VLD_SE (VDEC_HEVCVLD_OFF + 0x09CU)
#define HEVC_REG_VLD_SPS0 (VDEC_HEVCVLD_OFF + 0x0A0U)
#define HEVC_REG_VLD_SPS1 (VDEC_HEVCVLD_OFF + 0x0A4U)
#define HEVC_REG_VLD_SPS2 (VDEC_HEVCVLD_OFF + 0x0A8U)
#define HEVC_REG_VLD_PPS0 (VDEC_HEVCVLD_OFF + 0x0ACU)
#define HEVC_REG_VLD_PPS1 (VDEC_HEVCVLD_OFF + 0x0B0U)
#define HEVC_REG_VLD_PPS2 (VDEC_HEVCVLD_OFF + 0x0B4U)
#define HEVC_REG_VLD_PPS3 (VDEC_HEVCVLD_OFF + 0x0B8U)
#define HEVC_REG_VLD_SHDR0 (VDEC_HEVCVLD_OFF + 0x0BCU)
#define HEVC_REG_VLD_SHDR1 (VDEC_HEVCVLD_OFF + 0x0C0U)
#define HEVC_REG_VLD_SHDR2 (VDEC_HEVCVLD_OFF + 0x0C4U)
#define HEVC_REG_VLD_SHDR3 (VDEC_HEVCVLD_OFF + 0x0C8U)
#define HEVC_REG_VLD_SHDR4 (VDEC_HEVCVLD_OFF + 0x0CCU)
#define HEVC_REG_VLD_TILE_MODE (VDEC_HEVCVLD_OFF + 0x0D0U)
#define HEVC_REG_VLD_ERR_CFG (VDEC_HEVCVLD_OFF + 0x0D4U)
#define HEVC_REG_VLD_ERR_MASK (VDEC_HEVCVLD_OFF + 0x0E0U)
#define HEVC_REG_VLD_ERR_STAT0 (VDEC_HEVCVLD_OFF + 0x0E4U)
#define HEVC_REG_VLD_ERR_STAT1 (VDEC_HEVCVLD_OFF + 0x0E8U)
#define HEVC_REG_VLD_NAL_TYPE (VDEC_HEVCVLD_OFF + 0x0F4U)
#define HEVC_REG_VLD_LCU_XY (VDEC_HEVCVLD_OFF + 0x12CU)
#define HEVC_REG_VLD_TILE_COL_BASE (VDEC_HEVCVLD_OFF + 0x140U)
#define HEVC_REG_VLD_TILE_ROW_BASE (VDEC_HEVCVLD_OFF + 0x180U)
#define HEVC_REG_VLD_TILE_COL_16 (VDEC_HEVCVLD_OFF + 0x1C0U)
#define HEVC_REG_VLD_TILE_ROW_16 (VDEC_HEVCVLD_OFF + 0x1D0U)
#define HEVC_REG_VLD_PIC_COMP (VDEC_HEVCVLD_OFF + 0x278U)
#define HEVC_REG_VLD_EC_CFG (VDEC_HEVCVLD_OFF + 0x2A8U)
#define HEVC_REG_VLD_CFG_2AC (VDEC_HEVCVLD_OFF + 0x2ACU)

struct vdec_hevc_ctx {
    struct vdec_hw_ops hw;
    uint64_t ap_inst_addr;
    uint32_t ctx_id;

    bool header_parsed;
    bool no_reorder;
    bool wait_key_frame;
    bool got_key_frame;
    uint32_t decode_mode;
    uint32_t capture_fourcc;
    uint32_t capture_num_planes;

    struct vdec_hevc_vps vps[VDEC_HEVC_MAX_VPS];
    struct vdec_hevc_sps sps[VDEC_HEVC_MAX_SPS];
    struct vdec_hevc_pps pps[VDEC_HEVC_MAX_PPS];
    int32_t active_sps_id;

    uint32_t cfg_pic_w;
    uint32_t cfg_pic_h;
    uint32_t cfg_buf_w;
    uint32_t cfg_buf_h;
    uint32_t cfg_dpb_sz;
    uint32_t cfg_bitdepth;
    uint32_t cfg_fourcc;
    struct vcu_v4l2_rect cfg_crop;

    struct vdec_hevc_dpb dpb;

    bool bufs_allocated;
    uint32_t mv_buf_size;
    struct vdec_mva_buf mv_buf[VDEC_HEVC_MAX_DPB_SLOTS];
    struct vdec_mva_buf bs_stage;
    uint8_t *bs_scratch;
    uint32_t bs_scratch_cap;
};

static uint32_t align_up(uint32_t v, uint32_t a) {
    return (v + a - 1U) & ~(a - 1U);
}

static uint32_t ceil_log2_u32(uint32_t v) {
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

static uint32_t ceil_log2_min1(uint32_t n) {
    uint32_t k = 1U;

    while (k < 7U && n > (1U << k)) {
        k++;
    }
    return k & 7U;
}

static int32_t clamp_s8(int32_t v) {
    if (v > 127) {
        return 127;
    }
    if (v < -128) {
        return -128;
    }
    return v;
}

static uint32_t calc_mv_buf_size(uint32_t buf_w, uint32_t buf_h) {
    uint32_t row_bytes = (buf_w << 2) & ~0x3FU;
    uint32_t mb_rows = buf_h >> 4;
    uint32_t raw = row_bytes * mb_rows + 0x200U;
    return align_up(raw, 4096U);
}

static uint64_t calc_10bit_y_plane_bytes(uint32_t buf_w, uint32_t buf_h) {
    uint64_t raw = ((uint64_t)buf_w * (uint64_t)buf_h * 5ULL) >> 2;
    return (raw + 511ULL) & ~511ULL;
}

static void free_working_buffers(struct vdec_hevc_ctx *h) {
    if (!h || !h->hw.free_mva) {
        return;
    }
    for (uint32_t i = 0U; i < VDEC_HEVC_MAX_DPB_SLOTS; i++) {
        if (h->mv_buf[i].iova) {
            h->hw.free_mva(h->hw.ctx, &h->mv_buf[i]);
        }
    }
    h->bufs_allocated = false;
    h->mv_buf_size = 0U;
}

static int alloc_and_zero_mva(struct vdec_hevc_ctx *h, uint32_t size,
                              bool keep_mapped, struct vdec_mva_buf *out) {
    int rc;

    if (!h->hw.alloc_mva) {
        return -EINVAL;
    }
    rc = h->hw.alloc_mva(h->hw.ctx, size, true, false, out);
    if (rc != 0) {
        return rc;
    }
    if (out->cpu_va) {
        memset(out->cpu_va, 0, out->size);
        vdec_hw_wc_barrier();
        if (!keep_mapped && h->hw.unmap_iova) {
            h->hw.unmap_iova(h->hw.ctx, out->cpu_va, out->size);
            out->cpu_va = NULL;
        }
    }
    return 0;
}

static int ensure_working_buffers(struct vdec_hevc_ctx *h, uint32_t buf_w, uint32_t buf_h) {
    uint32_t want_mv = calc_mv_buf_size(buf_w, buf_h);

    if (h->bufs_allocated && h->mv_buf_size == want_mv) {
        return 0;
    }

    free_working_buffers(h);
    h->mv_buf_size = want_mv;
    h->bufs_allocated = true;
    return 0;
}

static int ensure_mv_buf(struct vdec_hevc_ctx *h, uint32_t slot) {
    if (slot >= VDEC_HEVC_MAX_DPB_SLOTS || h->mv_buf_size == 0U) {
        return -EINVAL;
    }
    if (h->mv_buf[slot].iova != 0ULL) {
        return 0;
    }
    return alloc_and_zero_mva(h, h->mv_buf_size, false, &h->mv_buf[slot]);
}

static int ensure_bs_scratch(struct vdec_hevc_ctx *h, uint32_t min_bytes) {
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

static int ensure_bs_stage(struct vdec_hevc_ctx *h, uint32_t min_bytes) {
    uint32_t need;

    if (min_bytes == 0U || min_bytes > UINT32_MAX - 4095U) {
        return -ENOMEM;
    }
    need = align_up(min_bytes, 4096U);
    if (need < HEVC_BS_STAGE_INIT_SIZE) {
        need = HEVC_BS_STAGE_INIT_SIZE;
    }
    if (h->bs_stage.iova && h->bs_stage.size >= need && h->bs_stage.cpu_va) {
        return 0;
    }
    if (!h->hw.alloc_mva) {
        return -EINVAL;
    }
    if (h->bs_stage.iova && h->hw.free_mva) {
        h->hw.free_mva(h->hw.ctx, &h->bs_stage);
    }
    return h->hw.alloc_mva(h->hw.ctx, need, true, false, &h->bs_stage);
}

static void hw_init_hevc_hw(const struct vdec_hw_ops *ops) {
    (void)vdec_hw_wait_vld_sram(ops, 50000U);
    vdec_hw_reg_write(ops, VDEC_REG_VLD_RESET, 0x00000101U);
    vdec_hw_reg_write(ops, VDEC_REG_MISC_STATUS_CTL, 0x00000000U);
    vdec_hw_reg_write(ops, VDEC_REG_VLD_RESET, 0x00000101U);
    vdec_hw_reg_write(ops, VDEC_REG_MISC_CLK_CFG0, 0x0000FEFFU);
    vdec_hw_reg_write(ops, VDEC_REG_MISC_CLK_CFG1, 0x77E30180U);
    vdec_hw_reg_write(ops, VDEC_REG_MISC_CLK_CFG2, 0xFFFDFA60U);
    vdec_hw_reg_write(ops, VDEC_REG_MISC_SAFE_BRK, 0x00000002U);
    vdec_hw_reg_write(ops, VDEC_REG_VLD_RESET, 0x00000000U);
    vdec_hw_reg_write(ops, VDEC_REG_SYS_RESET, 0x00000001U);
    vdec_hw_reg_write(ops, VDEC_REG_MISC_WP_CTL, 0x00000001U);
    vdec_hw_reg_write(ops, VDEC_REG_MISC_MODE, 0x00000100U);
    vdec_hw_reg_write(ops, HEVC_REG_VLD_CTL, 0x00000001U);
}

static uint32_t hw_bs_flag(const struct vdec_hw_ops *ops) {
    uint32_t word = vdec_hw_reg_read(ops, HEVC_REG_VLD_BS_PEEK);
    (void)vdec_hw_reg_read(ops, HEVC_REG_VLD_BS_SHIFT1);
    return word >> 31;
}

static uint32_t hw_bs_bits(const struct vdec_hw_ops *ops, uint32_t n) {
    uint32_t word;

    if (n == 0U) {
        return 0U;
    }
    if (n > 32U) {
        n = 32U;
    }
    word = vdec_hw_reg_read(ops, HEVC_REG_VLD_BS_PEEK);
    (void)vdec_hw_reg_read(ops, VDEC_HEVCVLD_OFF + n * 4U);
    return (n == 32U) ? word : (word >> (32U - n));
}

static uint32_t hw_bs_ue(const struct vdec_hw_ops *ops) {
    return vdec_hw_reg_read(ops, HEVC_REG_VLD_UE);
}

static int32_t hw_bs_se(const struct vdec_hw_ops *ops) {
    return (int32_t)vdec_hw_reg_read(ops, HEVC_REG_VLD_SE);
}

static void hw_trailing_bits(const struct vdec_hw_ops *ops) {
    uint32_t ctl = vdec_hw_reg_read(ops, HEVC_REG_VLD_CTL);
    uint32_t bit_off = (ctl >> 8) & 7U;
    uint32_t shift_bits = (bit_off == 0U) ? 8U : (8U - bit_off);
    (void)vdec_hw_reg_read(ops, VDEC_HEVCVLD_OFF + shift_bits * 4U);
}

static int hw_init_barrel_shifter(const struct vdec_hw_ops *ops,
                                  uint64_t bs_iova,
                                  uint32_t start_off,
                                  uint32_t total_len) {
    uint32_t fifo_sa = (uint32_t)bs_iova;
    uint32_t fifo_ea = (uint32_t)(bs_iova + total_len + HEVC_BS_TAIL_PAD);
    uint32_t bs_rp = (uint32_t)(bs_iova + start_off);

    for (uint32_t attempt = 0U; attempt < 5U; attempt++) {
        bool fetch_ok = false;

        if (attempt > 0U) {
            hw_init_hevc_hw(ops);
        }

        vdec_hw_reg_write(ops, VDEC_REG_VLD_MISC_CTL, 0x10000000U);
        vdec_hw_reg_write(ops, VDEC_REG_VLD_BSA, fifo_sa >> 6);
        vdec_hw_reg_write(ops, VDEC_REG_VLD_BEA, fifo_ea >> 6);
        (void)vdec_hw_wait_vld_sram(ops, 50000U);

        vdec_hw_reg_write(ops, VDEC_REG_VLD_RPTR, bs_rp);
        vdec_hw_reg_write(ops, VDEC_REG_VLD_WPTR, fifo_ea & ~0x3FU);
        vdec_hw_reg_write(ops, VDEC_REG_VLD_RESET, 0x00000100U);
        vdec_hw_reg_write(ops, VDEC_REG_VLD_RESET, 0x00000000U);

        vdec_hw_reg_write(ops, VDEC_REG_VLD_SHIFT_CTL, 0x00100000U);
        for (uint32_t i = 0U; i < 4096U; i++) {
            if ((vdec_hw_reg_read(ops, VDEC_REG_VLD_FETCH_RDY) & 1U) != 0U) {
                fetch_ok = true;
                break;
            }
        }
        if (!fetch_ok) {
            continue;
        }

        vdec_hw_reg_write(ops, VDEC_REG_VLD_SHIFT_CTL, 0x00800000U);

        {
            uint32_t byte_off = bs_rp & 0xFU;
            uint32_t epb_prev = vdec_hw_reg_read(ops, HEVC_REG_VLD_CTL) >> 24;
            for (uint32_t i = 0U; i < byte_off; ) {
                uint32_t epb_now;
                uint32_t delta;
                (void)vdec_hw_reg_read(ops, HEVC_REG_VLD_BS_SHIFT8);
                epb_now = vdec_hw_reg_read(ops, HEVC_REG_VLD_CTL) >> 24;
                delta = (epb_now - epb_prev) & 0xFFU;
                epb_prev = epb_now;
                i += 1U + delta;
            }
        }

        (void)vdec_hw_reg_read(ops, HEVC_REG_VLD_BS_PEEK);
        return 0;
    }

    return -EIO;
}

static int hw_get_start_code_pic_start(const struct vdec_hw_ops *ops, uint8_t *out_nal_type) {
    uint32_t word = vdec_hw_reg_read(ops, HEVC_REG_VLD_BS_PEEK);
    uint32_t nal_word;

    if (word != 0x00000001U && (word & 0xFFFFFF00U) != 0x00000100U) {
        uint32_t ctl = vdec_hw_reg_read(ops, HEVC_REG_VLD_CTL);
        bool done = false;

        vdec_hw_reg_write(ops, HEVC_REG_VLD_CTL, ctl | 0x10U);
        vdec_hw_reg_write(ops, HEVC_REG_VLD_HW_TRIG, 0x100U);
        for (uint32_t i = 0U; i < 0x20000U; i++) {
            if ((vdec_hw_reg_read(ops, HEVC_REG_VLD_HW_TRIG) & 0x100U) == 0U) {
                done = true;
                break;
            }
        }
        if (!done) {
            return -ENOENT;
        }
        word = vdec_hw_reg_read(ops, HEVC_REG_VLD_BS_PEEK);
    }

    if (word == 0x00000001U) {
        (void)vdec_hw_reg_read(ops, HEVC_REG_VLD_BS_PEEK);
        (void)vdec_hw_reg_read(ops, HEVC_REG_VLD_BS_SHIFT8);
    }
    (void)vdec_hw_reg_read(ops, HEVC_REG_VLD_BS_PEEK);
    (void)vdec_hw_reg_read(ops, HEVC_REG_VLD_BS_SHIFT8);
    nal_word = vdec_hw_reg_read(ops, HEVC_REG_VLD_BS_PEEK);
    (void)vdec_hw_reg_read(ops, HEVC_REG_VLD_BS_SHIFT32);
    (void)vdec_hw_reg_read(ops, HEVC_REG_VLD_BS_PEEK);

    if (out_nal_type) {
        *out_nal_type = (uint8_t)((nal_word >> 9) & 0x3FU);
    }
    return 0;
}

static void hw_set_sps_hevld(const struct vdec_hw_ops *ops,
                             const struct vdec_hevc_sps *sps,
                             const struct vdec_hevc_pps *pps) {
    uint32_t log2_min_cb = (uint32_t)sps->log2_min_luma_coding_block_size_minus3 + 3U;
    uint32_t log2_ctb = sps->ctb_log2_size_y;
    uint32_t log2_min_tb = (uint32_t)sps->log2_min_luma_transform_block_size_minus2 + 2U;
    uint32_t log2_max_tb = log2_min_tb + (uint32_t)sps->log2_diff_max_min_luma_transform_block_size;
    uint32_t ctb_w = sps->pic_width_in_ctbs_y;
    uint32_t ctb_h = sps->pic_height_in_ctbs_y;
    uint32_t sps0;
    uint32_t sps1;
    uint32_t sps2;

    vdec_hw_reg_write(ops, VDEC_REG_VLDTOP_PIC_MB,
                      ((ctb_w - 1U) & 0xFFFU) | (((ctb_h - 1U) & 0xFFFU) << 16));
    vdec_hw_reg_write(ops, VDEC_REG_VLDTOP_PIC_WH,
                      (sps->pic_width_in_luma_samples & 0xFFFFU) |
                      ((sps->pic_height_in_luma_samples & 0xFFFFU) << 16));
    vdec_hw_reg_write(ops, HEVC_REG_VLDTOP_CTB_WH,
                      (ctb_w & 0xFFFU) | ((ctb_h & 0xFFFU) << 16));
    vdec_hw_reg_write(ops, VDEC_REG_VLDTOP_BITDEPTH,
                      ((uint32_t)sps->bit_depth_luma_minus8 & 0xFU) |
                      (((uint32_t)sps->bit_depth_chroma_minus8 & 0xFU) << 4));

    sps0 = ((uint32_t)sps->chroma_format_idc & 3U) |
           (((uint32_t)sps->pcm_enabled_flag & 1U) << 2) |
           (((uint32_t)pps->lists_modification_present_flag & 1U) << 3) |
           (((uint32_t)sps->amp_enabled_flag & 1U) << 4) |
           (((uint32_t)sps->sample_adaptive_offset_enabled_flag & 1U) << 5) |
           (((uint32_t)sps->pcm_loop_filter_disabled_flag & 1U) << 6) |
           (((uint32_t)sps->sps_temporal_mvp_enabled_flag & 1U) << 7) |
           (((uint32_t)sps->pcm_sample_bit_depth_luma_minus1 & 0xFU) << 8) |
           (((uint32_t)sps->pcm_sample_bit_depth_chroma_minus1 & 0xFU) << 12) |
           (((uint32_t)sps->num_long_term_ref_pics_sps & 0x3FU) << 16) |
           (((uint32_t)sps->long_term_ref_pics_present_flag & 1U) << 22) |
           (((uint32_t)sps->num_short_term_ref_pic_sets & 0x7FU) << 24);
    vdec_hw_reg_write(ops, HEVC_REG_VLD_SPS0, sps0);

    sps1 = (((uint32_t)sps->log2_max_pic_order_cnt_lsb_minus4 + 4U) & 0x1FU) |
           (ceil_log2_min1((uint32_t)sps->num_short_term_ref_pic_sets & 0x7FU) << 8) |
           (ceil_log2_min1((uint32_t)sps->num_long_term_ref_pics_sps & 0x3FU) << 12) |
           (((uint32_t)sps->strong_intra_smoothing_enabled_flag & 1U) << 16);
    vdec_hw_reg_write(ops, HEVC_REG_VLD_SPS1, sps1);

    sps2 = (log2_min_cb & 7U) |
           ((log2_ctb & 7U) << 4) |
           ((log2_min_tb & 7U) << 8) |
           ((log2_max_tb & 7U) << 12) |
           (((uint32_t)sps->log2_min_pcm_cb & 7U) << 16) |
           (((uint32_t)sps->log2_max_pcm_cb & 7U) << 20) |
           (((uint32_t)sps->max_transform_hierarchy_depth_inter & 7U) << 24) |
           (((uint32_t)sps->max_transform_hierarchy_depth_intra & 7U) << 28);
    vdec_hw_reg_write(ops, HEVC_REG_VLD_SPS2, sps2);
}

static void hw_set_pps_hevld(const struct vdec_hw_ops *ops,
                             const struct vdec_hevc_sps *sps,
                             const struct vdec_hevc_pps *pps) {
    uint32_t pps0;
    uint32_t pps1;
    uint32_t pps2;
    uint32_t pps3;
    uint32_t min_cu_qp_delta_size = (sps->ctb_log2_size_y >= pps->diff_cu_qp_delta_depth) ?
                                    (sps->ctb_log2_size_y - pps->diff_cu_qp_delta_depth) : 0U;

    pps0 = ((uint32_t)pps->sign_data_hiding_enabled_flag & 1U) |
           (((uint32_t)pps->cabac_init_present_flag & 1U) << 1) |
           (((uint32_t)pps->constrained_intra_pred_flag & 1U) << 2) |
           (((uint32_t)pps->transform_skip_enabled_flag & 1U) << 3) |
           (((uint32_t)pps->weighted_pred_flag & 1U) << 4) |
           (((uint32_t)pps->weighted_bipred_flag & 1U) << 5) |
           (((uint32_t)pps->output_flag_present_flag & 1U) << 6) |
           (((uint32_t)pps->transquant_bypass_enabled_flag & 1U) << 7) |
           (((uint32_t)pps->dependent_slice_segments_enabled_flag & 1U) << 8) |
           (((uint32_t)pps->entropy_coding_sync_enabled_flag & 1U) << 9) |
           (((uint32_t)pps->slice_segment_header_extension_present_flag & 1U) << 11) |
           (((uint32_t)pps->num_ref_idx_l0_default_active_minus1 & 0xFU) << 16) |
           (((uint32_t)pps->num_ref_idx_l1_default_active_minus1 & 0xFU) << 20) |
           ((((uint32_t)pps->log2_parallel_merge_level_minus2 + 2U) & 7U) << 24) |
           (((uint32_t)pps->num_extra_slice_header_bits & 7U) << 28);
    vdec_hw_reg_write(ops, HEVC_REG_VLD_PPS0, pps0);

    pps1 = ((uint32_t)pps->cu_qp_delta_enabled_flag & 1U) |
           (((uint32_t)pps->pps_slice_chroma_qp_offsets_present_flag & 1U) << 1) |
           ((min_cu_qp_delta_size & 7U) << 4) |
           (((uint32_t)((int32_t)pps->init_qp_minus26 + 26) & 0x7FU) << 8) |
           (((uint32_t)(int32_t)pps->pps_cb_qp_offset & 0x1FU) << 16) |
           (((uint32_t)(int32_t)pps->pps_cr_qp_offset & 0x1FU) << 24);
    vdec_hw_reg_write(ops, HEVC_REG_VLD_PPS1, pps1);

    pps2 = ((uint32_t)pps->tiles_enabled_flag & 1U) |
           (((uint32_t)pps->num_tile_columns_minus1 & 0x1FU) << 8) |
           (((uint32_t)pps->num_tile_rows_minus1 & 0x1FU) << 16) |
           (((uint32_t)pps->loop_filter_across_tiles_enabled_flag & 1U) << 24);
    vdec_hw_reg_write(ops, HEVC_REG_VLD_PPS2, pps2);

    pps3 = ((uint32_t)pps->pps_loop_filter_across_slices_enabled_flag & 1U) |
           (((uint32_t)pps->deblocking_filter_control_present_flag & 1U) << 1) |
           (((uint32_t)pps->deblocking_filter_override_enabled_flag & 1U) << 2) |
           (((uint32_t)pps->pps_deblocking_filter_disabled_flag & 1U) << 3) |
           (((uint32_t)(int32_t)pps->pps_beta_offset_div2 & 0x1FU) << 4) |
           (((uint32_t)(int32_t)pps->pps_tc_offset_div2 & 0x1FU) << 9);
    vdec_hw_reg_write(ops, HEVC_REG_VLD_PPS3, pps3);
}

static uint32_t build_shdr0_reg(const struct vdec_hevc_sps *sps,
                                const struct vdec_hevc_slice_hdr *sh) {
    uint32_t pic_ctbs = sps->pic_width_in_ctbs_y * sps->pic_height_in_ctbs_y;
    uint32_t ctb_bits = ceil_log2_u32(pic_ctbs);

    return ((ctb_bits & 0x1FU) << 20) |
           (((uint32_t)sh->slice_type & 3U) << 28) |
           (((uint32_t)sh->dependent_slice_segment_flag & 1U) << 30) |
           ((sh->is_idr ? 1U : 0U) << 31);
}

static void hw_set_shdr_hevld(const struct vdec_hw_ops *ops,
                              const struct vdec_hevc_sps *sps,
                              const struct vdec_hevc_pps *pps,
                              const struct vdec_hevc_slice_hdr *sh) {
    uint32_t sao_en = sps->sample_adaptive_offset_enabled_flag ? 1U : 0U;
    int32_t slice_qp = (int32_t)pps->init_qp_minus26 + 26 + sh->slice_qp_delta;
    int32_t cb_qp = (int32_t)pps->pps_cb_qp_offset + sh->slice_cb_qp_offset;
    int32_t cr_qp = (int32_t)pps->pps_cr_qp_offset + sh->slice_cr_qp_offset;
    uint32_t max_merge_cand = (sh->five_minus_max_num_merge_cand <= 4U) ?
                              (5U - (uint32_t)sh->five_minus_max_num_merge_cand) : 1U;
    uint32_t shdr1;
    uint32_t shdr2;
    uint32_t shdr3;
    uint32_t shdr4;

    vdec_hw_reg_write(ops, HEVC_REG_VLD_SHDR0, build_shdr0_reg(sps, sh));

    shdr1 = ((((uint32_t)sh->slice_sao_luma_flag & sao_en) & 1U) << 5) |
            ((((uint32_t)sh->slice_sao_chroma_flag & sao_en) & 1U) << 6) |
            (((uint32_t)sh->cabac_init_flag & 1U) << 7) |
            (((uint32_t)slice_qp & 0x7FU) << 8) |
            (((uint32_t)cb_qp & 0x1FU) << 16) |
            (((uint32_t)cr_qp & 0x1FU) << 24);
    vdec_hw_reg_write(ops, HEVC_REG_VLD_SHDR1, shdr1);

    shdr2 = ((uint32_t)sh->num_ref_idx_l0_active_minus1 & 0xFU) |
            (((uint32_t)sh->num_ref_idx_l1_active_minus1 & 0xFU) << 4) |
            (((uint32_t)sh->collocated_ref_idx & 0xFU) << 8) |
            ((max_merge_cand & 7U) << 12) |
            (((uint32_t)(int32_t)sh->slice_beta_offset_div2 & 0x1FU) << 16) |
            (((uint32_t)(int32_t)sh->slice_tc_offset_div2 & 0x1FU) << 21) |
            (((uint32_t)sh->slice_temporal_mvp_enabled_flag & 1U) << 26) |
            (((uint32_t)sh->collocated_from_l0_flag & 1U) << 27) |
            (((uint32_t)sh->mvd_l1_zero_flag & 1U) << 28) |
            (((uint32_t)sh->slice_loop_filter_across_slices_enabled_flag & 1U) << 29) |
            (((uint32_t)sh->slice_deblocking_filter_disabled_flag & 1U) << 30);
    vdec_hw_reg_write(ops, HEVC_REG_VLD_SHDR2, shdr2);

    shdr3 = ((uint32_t)sh->st_rps.num_delta_pocs_ref_rps & 0x1FU) |
            (((uint32_t)sh->st_rps.num_delta_pocs & 0x3FU) << 8);
    vdec_hw_reg_write(ops, HEVC_REG_VLD_SHDR3, shdr3);

    shdr4 = (sh->num_pic_total_curr & 0xFU) |
            ((ceil_log2_u32(sh->num_pic_total_curr) & 7U) << 4);
    vdec_hw_reg_write(ops, HEVC_REG_VLD_SHDR4, shdr4);

    vdec_hw_reg_write(ops, HEVC_REG_VLD_NAL_TYPE,
                      0xFFFF0015U | ((uint32_t)sh->nal_unit_type << 8));
}

static int hw_trigger_and_wait_vld(const struct vdec_hw_ops *ops, uint32_t mask) {
    vdec_hw_reg_write(ops, HEVC_REG_VLD_HW_TRIG, mask);
    for (uint32_t i = 0U; i < 200000U; i++) {
        if ((vdec_hw_reg_read(ops, HEVC_REG_VLD_HW_TRIG) & mask) == 0U) {
            return 0;
        }
    }
    return -ETIMEDOUT;
}

static int hw_step_slice_header(const struct vdec_hw_ops *ops,
                                const struct vdec_hevc_sps *sps,
                                const struct vdec_hevc_pps *pps,
                                const struct vdec_hevc_slice_hdr *sh) {
    uint32_t bits_rst;
    int rc;

    hw_set_sps_hevld(ops, sps, pps);
    hw_set_pps_hevld(ops, sps, pps);

    bits_rst = vdec_hw_reg_read(ops, HEVC_REG_VLD_BITS_RST);
    vdec_hw_reg_write(ops, HEVC_REG_VLD_BITS_RST, bits_rst | 0x100U);
    vdec_hw_reg_write(ops, HEVC_REG_VLD_BITS_RST, bits_rst & ~0x100U);

    (void)hw_bs_flag(ops);
    if (sh->is_irap) {
        (void)hw_bs_flag(ops);
    }
    (void)hw_bs_ue(ops);

    if (!sh->first_slice_segment_in_pic_flag) {
        uint32_t pic_ctbs = sps->pic_width_in_ctbs_y * sps->pic_height_in_ctbs_y;
        uint32_t addr_bits = ceil_log2_u32(pic_ctbs);
        if (pps->dependent_slice_segments_enabled_flag) {
            (void)hw_bs_flag(ops);
        }
        if (addr_bits > 0U) {
            (void)hw_bs_bits(ops, addr_bits);
        }
    }

    if (!sh->dependent_slice_segment_flag) {
        for (uint32_t i = 0U; i < pps->num_extra_slice_header_bits; i++) {
            (void)hw_bs_flag(ops);
        }
        (void)hw_bs_ue(ops);
        vdec_hw_reg_write(ops, HEVC_REG_VLD_SHDR0, build_shdr0_reg(sps, sh));

        if (pps->output_flag_present_flag) {
            (void)hw_bs_flag(ops);
        }
        if (sps->separate_colour_plane_flag) {
            (void)hw_bs_bits(ops, 2U);
        }

        if (!sh->is_idr) {
            uint32_t poc_bits = (uint32_t)sps->log2_max_pic_order_cnt_lsb_minus4 + 4U;

            (void)hw_bs_bits(ops, poc_bits);
            (void)hw_bs_flag(ops);
            if (!sh->short_term_ref_pic_set_sps_flag) {
                if (sps->num_short_term_ref_pic_sets != 0U) {
                    (void)hw_bs_flag(ops);
                }
                if (sh->st_rps.inter_ref_pic_set_prediction_flag) {
                    (void)hw_bs_ue(ops);
                    (void)hw_bs_flag(ops);
                    (void)hw_bs_ue(ops);
                    for (uint32_t j = 0U; j <= sh->st_rps.num_delta_pocs_ref_rps; j++) {
                        (void)hw_bs_flag(ops);
                        if (!sh->st_rps.raw_used_by_curr[j]) {
                            (void)hw_bs_flag(ops);
                        }
                    }
                } else {
                    (void)hw_bs_ue(ops);
                    (void)hw_bs_ue(ops);
                    for (uint32_t i = 0U; i < sh->st_rps.num_negative_pics; i++) {
                        (void)hw_bs_ue(ops);
                        (void)hw_bs_flag(ops);
                    }
                    for (uint32_t i = 0U; i < sh->st_rps.num_positive_pics; i++) {
                        (void)hw_bs_ue(ops);
                        (void)hw_bs_flag(ops);
                    }
                }
            } else if (sps->num_short_term_ref_pic_sets > 1U) {
                (void)hw_bs_bits(ops, ceil_log2_u32(sps->num_short_term_ref_pic_sets));
            }

            if (sps->long_term_ref_pics_present_flag) {
                uint32_t total_lt = (uint32_t)sh->num_long_term_sps +
                                    (uint32_t)sh->num_long_term_pics;
                if (sps->num_long_term_ref_pics_sps > 0U) {
                    (void)hw_bs_ue(ops);
                }
                (void)hw_bs_ue(ops);
                for (uint32_t i = 0U; i < total_lt; i++) {
                    if (i < sh->num_long_term_sps) {
                        if (sps->num_long_term_ref_pics_sps > 1U) {
                            (void)hw_bs_bits(ops, ceil_log2_u32(sps->num_long_term_ref_pics_sps));
                        }
                    } else {
                        (void)hw_bs_bits(ops, poc_bits);
                        (void)hw_bs_flag(ops);
                    }
                    (void)hw_bs_flag(ops);
                    if (sh->lt_entries[i].delta_poc_msb_present_flag) {
                        (void)hw_bs_ue(ops);
                    }
                }
            }

            if (sps->sps_temporal_mvp_enabled_flag) {
                (void)hw_bs_flag(ops);
            }
        }

        if (sps->sample_adaptive_offset_enabled_flag) {
            (void)hw_bs_flag(ops);
            if (sps->chroma_format_idc != 0U) {
                (void)hw_bs_flag(ops);
            }
        }

        if (sh->slice_type == VDEC_HEVC_SLICE_P || sh->slice_type == VDEC_HEVC_SLICE_B) {
            (void)hw_bs_flag(ops);
            if (sh->num_ref_idx_active_override_flag) {
                (void)hw_bs_ue(ops);
                if (sh->slice_type == VDEC_HEVC_SLICE_B) {
                    (void)hw_bs_ue(ops);
                }
            }

            vdec_hw_reg_write(ops, HEVC_REG_VLD_SHDR2,
                              ((uint32_t)sh->num_ref_idx_l0_active_minus1 & 0xFU) |
                              (((uint32_t)sh->num_ref_idx_l1_active_minus1 & 0xFU) << 4));

            if (pps->lists_modification_present_flag && sh->num_pic_total_curr > 1U) {
                vdec_hw_reg_write(ops, HEVC_REG_VLD_SHDR4,
                                  (sh->num_pic_total_curr & 0xFU) |
                                  ((ceil_log2_u32(sh->num_pic_total_curr) & 7U) << 4));
                rc = hw_trigger_and_wait_vld(ops, 0x10U);
                if (rc != 0) {
                    return rc;
                }
            }

            if (sh->slice_type == VDEC_HEVC_SLICE_B) {
                (void)hw_bs_flag(ops);
            }
            if (pps->cabac_init_present_flag) {
                (void)hw_bs_flag(ops);
            }
            if (sh->slice_temporal_mvp_enabled_flag) {
                if (sh->slice_type == VDEC_HEVC_SLICE_B) {
                    (void)hw_bs_flag(ops);
                }
                if ((sh->collocated_from_l0_flag && sh->num_ref_idx_l0_active_minus1 > 0U) ||
                    (!sh->collocated_from_l0_flag && sh->num_ref_idx_l1_active_minus1 > 0U)) {
                    (void)hw_bs_ue(ops);
                }
            }

            if (sh->has_pred_weight_table) {
                rc = hw_trigger_and_wait_vld(ops, 0x01U);
                if (rc != 0) {
                    return rc;
                }
            }

            (void)hw_bs_ue(ops);
        }

        (void)hw_bs_se(ops);
        if (pps->pps_slice_chroma_qp_offsets_present_flag) {
            (void)hw_bs_se(ops);
            (void)hw_bs_se(ops);
        }

        if (pps->deblocking_filter_override_enabled_flag) {
            (void)hw_bs_flag(ops);
        }
        if (sh->deblocking_filter_override_flag) {
            (void)hw_bs_flag(ops);
            if (!sh->slice_deblocking_filter_disabled_flag) {
                (void)hw_bs_se(ops);
                (void)hw_bs_se(ops);
            }
        }

        if (pps->pps_loop_filter_across_slices_enabled_flag &&
            (sh->slice_sao_luma_flag || sh->slice_sao_chroma_flag ||
             !sh->slice_deblocking_filter_disabled_flag)) {
            (void)hw_bs_flag(ops);
        }
    }

    if (pps->tiles_enabled_flag || pps->entropy_coding_sync_enabled_flag) {
        (void)hw_bs_ue(ops);
        if (sh->num_entry_point_offsets > 0U) {
            (void)hw_bs_ue(ops);
            for (uint32_t i = 0U; i < sh->num_entry_point_offsets; i++) {
                (void)hw_bs_bits(ops, (uint32_t)sh->offset_len_minus1 + 1U);
            }
        }
    }

    if (pps->slice_segment_header_extension_present_flag) {
        (void)hw_bs_ue(ops);
        for (uint32_t i = 0U; i < sh->slice_segment_header_extension_length; i++) {
            (void)hw_bs_bits(ops, 8U);
        }
    }

    hw_trailing_bits(ops);
    return 0;
}

static void hw_set_tiles_info(const struct vdec_hw_ops *ops,
                              const struct vdec_hevc_sps *sps,
                              const struct vdec_hevc_pps *pps) {
    uint32_t col_mask[17];
    uint32_t row_mask[17];

    vdec_hevc_compute_tile_edges(sps, pps, col_mask, row_mask);
    for (uint32_t w = 0U; w < 16U; w++) {
        vdec_hw_reg_write(ops, HEVC_REG_VLD_TILE_COL_BASE + w * 4U, col_mask[w]);
        vdec_hw_reg_write(ops, HEVC_REG_VLD_TILE_ROW_BASE + w * 4U, row_mask[w]);
    }
    vdec_hw_reg_write(ops, HEVC_REG_VLD_TILE_COL_16, col_mask[16]);
    vdec_hw_reg_write(ops, HEVC_REG_VLD_TILE_ROW_16, row_mask[16]);
}

static void hw_write_scaling_matrix_4x4(const struct vdec_hw_ops *ops,
                                        const uint8_t m[16],
                                        uint32_t *sram_addr) {
    for (uint32_t col = 0U; col < 4U; col++) {
        uint32_t word = (uint32_t)m[0U * 4U + col] |
                        ((uint32_t)m[1U * 4U + col] << 8) |
                        ((uint32_t)m[2U * 4U + col] << 16) |
                        ((uint32_t)m[3U * 4U + col] << 24);
        vdec_hw_reg_write(ops, VDEC_REG_VLD_SCALE_ADDR, *sram_addr);
        vdec_hw_reg_write(ops, VDEC_REG_VLD_SCALE_DATA, word);
        (*sram_addr)++;
    }
}

static void hw_write_scaling_matrix_8x8(const struct vdec_hw_ops *ops,
                                        const uint8_t m[64],
                                        uint32_t *sram_addr) {
    for (uint32_t col = 0U; col < 8U; col++) {
        uint32_t w0 = (uint32_t)m[0U * 8U + col] |
                      ((uint32_t)m[1U * 8U + col] << 8) |
                      ((uint32_t)m[2U * 8U + col] << 16) |
                      ((uint32_t)m[3U * 8U + col] << 24);
        uint32_t w1 = (uint32_t)m[4U * 8U + col] |
                      ((uint32_t)m[5U * 8U + col] << 8) |
                      ((uint32_t)m[6U * 8U + col] << 16) |
                      ((uint32_t)m[7U * 8U + col] << 24);
        vdec_hw_reg_write(ops, VDEC_REG_VLD_SCALE_ADDR, *sram_addr);
        vdec_hw_reg_write(ops, VDEC_REG_VLD_SCALE_DATA, w0);
        (*sram_addr)++;
        vdec_hw_reg_write(ops, VDEC_REG_VLD_SCALE_ADDR, *sram_addr);
        vdec_hw_reg_write(ops, VDEC_REG_VLD_SCALE_DATA, w1);
        (*sram_addr)++;
    }
}

static void hw_assign_quant_param(const struct vdec_hw_ops *ops,
                                  const struct vdec_hevc_sps *sps,
                                  const struct vdec_hevc_pps *pps) {
    struct vdec_hevc_scaling_list sl;
    uint32_t dc0;
    uint32_t dc1;
    uint32_t pp504;
    uint32_t sram_addr = 0U;

    vdec_hw_reg_write(ops, HEVC_REG_PP_SCALE_EN, sps->scaling_list_enabled_flag ? 1U : 0U);
    if (!sps->scaling_list_enabled_flag) {
        return;
    }

    vdec_hevc_resolve_scaling_list(sps, pps, &sl);

    dc0 = (uint32_t)sl.dc_16x16[0] |
          ((uint32_t)sl.dc_16x16[1] << 8) |
          ((uint32_t)sl.dc_16x16[2] << 16) |
          ((uint32_t)sl.dc_16x16[3] << 24);
    dc1 = (uint32_t)sl.dc_16x16[4] |
          ((uint32_t)sl.dc_16x16[5] << 8) |
          ((uint32_t)sl.dc_32x32[0] << 16) |
          ((uint32_t)sl.dc_32x32[1] << 24);
    vdec_hw_reg_write(ops, HEVC_REG_PP_SCALE_DC0, dc0);
    vdec_hw_reg_write(ops, HEVC_REG_PP_SCALE_DC1, dc1);

    pp504 = vdec_hw_reg_read(ops, HEVC_REG_PP_SCALE_SRAM);
    vdec_hw_reg_write(ops, HEVC_REG_PP_SCALE_SRAM, pp504 | 0x1U);
    vdec_hw_reg_write(ops, HEVC_REG_PP_SCALE_SRAM, pp504 | 0x10001U);
    vdec_hw_reg_write(ops, VDEC_REG_VLD_SCALE_ADDR, 0U);

    for (uint32_t i = 0U; i < 6U; i++) {
        hw_write_scaling_matrix_4x4(ops, sl.sl_4x4[i], &sram_addr);
    }
    for (uint32_t i = 0U; i < 6U; i++) {
        hw_write_scaling_matrix_8x8(ops, sl.sl_8x8[i], &sram_addr);
    }
    for (uint32_t i = 0U; i < 6U; i++) {
        hw_write_scaling_matrix_8x8(ops, sl.sl_16x16[i], &sram_addr);
    }
    for (uint32_t i = 0U; i < 2U; i++) {
        hw_write_scaling_matrix_8x8(ops, sl.sl_32x32[i], &sram_addr);
    }

    vdec_hw_reg_write(ops, HEVC_REG_PP_SCALE_SRAM, 0U);
}

static void hw_set_ref_pic_list_reg(struct vdec_hevc_ctx *h,
                                    const struct vdec_hevc_pps *pps,
                                    const struct vdec_hevc_ref_lists *refs,
                                    int32_t curr_poc,
                                    uint64_t cur_y_dma,
                                    uint64_t cur_c_dma,
                                    uint64_t cur_mv_iova) {
    const struct vdec_hw_ops *ops = &h->hw;
    uint32_t cur_y = (uint32_t)cur_y_dma;
    uint32_t cur_c = (uint32_t)cur_c_dma;
    uint32_t cur_mv = (uint32_t)cur_mv_iova >> 4;
    uint32_t pp_ultra;
    uint32_t ufo_jump;
    uint32_t cfg_2ac;
    uint32_t mc_b5c;

    vdec_hw_reg_write(ops, HEVC_REG_MC_UFO_EN, 0U);

    pp_ultra = vdec_hw_reg_read(ops, HEVC_REG_PP_ULTRA);
    vdec_hw_reg_write(ops, HEVC_REG_PP_ULTRA, pp_ultra & ~0x4U);
    ufo_jump = vdec_hw_reg_read(ops, HEVC_REG_UFO_JUMP);
    vdec_hw_reg_write(ops, HEVC_REG_UFO_JUMP, ufo_jump & ~0x1U);

    for (uint32_t i = 0U; i < 16U; i++) {
        vdec_hw_reg_write(ops, HEVC_REG_MC_L0REF_Y_BASE + i * 4U, cur_y);
        vdec_hw_reg_write(ops, HEVC_REG_MC_L1REF_Y_BASE + i * 4U, cur_y);
        vdec_hw_reg_write(ops, HEVC_REG_MC_L0REF_C_BASE + i * 4U, cur_c);
        vdec_hw_reg_write(ops, HEVC_REG_MC_L1REF_C_BASE + i * 4U, cur_c);
        vdec_hw_reg_write(ops, HEVC_REG_MV_L0_BASE + i * 4U, cur_mv);
        vdec_hw_reg_write(ops, HEVC_REG_MV_L1_BASE + i * 4U, cur_mv);
    }

    vdec_hw_reg_write(ops, HEVC_REG_VLD_ERR_MASK, 0xFFFEF7FBU);
    if (!pps->entropy_coding_sync_enabled_flag) {
        uint32_t cols_m1 = pps->tiles_enabled_flag ? (uint32_t)pps->num_tile_columns_minus1 : 0U;
        vdec_hw_reg_write(ops, HEVC_REG_VLD_TILE_MODE, cols_m1 + 5U);
    }
    cfg_2ac = vdec_hw_reg_read(ops, HEVC_REG_VLD_CFG_2AC);
    vdec_hw_reg_write(ops, HEVC_REG_VLD_CFG_2AC, cfg_2ac | 0x80000000U);
    vdec_hw_reg_write(ops, HEVC_REG_VLD_ERR_CFG, 0x04011D01U);
    vdec_hw_reg_write(ops, HEVC_REG_PP_ERR_HANDLE, 0x0000F011U);

    vdec_hw_reg_write(ops, HEVC_REG_MV_CLOSEST_L0, refs->closest_l0_idx << 4);
    vdec_hw_reg_write(ops, HEVC_REG_MV_NO_BWD_PRED, refs->no_backward_pred_flag ? 1U : 0U);

    if (refs->num_pic_total_curr >= 1U) {
        uint32_t n = refs->num_pic_total_curr;
        uint32_t lt_mask = 0U;
        uint32_t dpb_words[4] = { 0U, 0U, 0U, 0U };

        for (uint32_t i = 0U; i < 16U; i++) {
            uint32_t idx = i % n;
            if (refs->temp_l0[idx].is_long_term) {
                lt_mask |= (1U << i);
            }
            if (refs->temp_l1[idx].is_long_term) {
                lt_mask |= (1U << (16U + i));
            }
        }
        vdec_hw_reg_write(ops, HEVC_REG_MV_LT_FLAGS, lt_mask);

        for (uint32_t j = 0U; j < refs->active_dpb_cnt && j < 16U; j++) {
            uint32_t id = (refs->active_dpb_ids[j] + 1U) & 0x1FU;
            dpb_words[j >> 2] |= (id << ((j & 3U) * 8U));
        }
        for (uint32_t w = 0U; w < 4U; w++) {
            vdec_hw_reg_write(ops, HEVC_REG_MV_DPB_IDS + w * 4U, dpb_words[w]);
        }

        for (uint32_t i = 0U; i < 16U; i++) {
            uint32_t idx = i % n;
            const struct vdec_hevc_ref_entry *r0 = &refs->temp_l0[idx];
            const struct vdec_hevc_ref_entry *r1 = &refs->temp_l1[idx];
            uint32_t s0 = (r0->dpb_idx + 1U) & 0x1FU;
            uint32_t s1 = (r1->dpb_idx + 1U) & 0x1FU;
            uint32_t d0 = (uint32_t)clamp_s8(curr_poc - r0->poc) & 0xFFU;
            uint32_t d1 = (uint32_t)clamp_s8(curr_poc - r1->poc) & 0xFFU;
            vdec_hw_reg_write(ops, HEVC_REG_MV_L0_POC_BASE + i * 4U, (s0 << 8) | d0);
            vdec_hw_reg_write(ops, HEVC_REG_MV_L1_POC_BASE + i * 4U, (s1 << 8) | d1);
        }
    }

    vdec_hw_reg_write(ops, HEVC_REG_MV_CUR_MV, cur_mv);
    mc_b5c = vdec_hw_reg_read(ops, HEVC_REG_MC_CFG_B5C);
    vdec_hw_reg_write(ops, HEVC_REG_MC_CFG_B5C, mc_b5c | 0x1U);

    if (refs->num_pic_total_curr >= 1U) {
        uint32_t n = refs->num_pic_total_curr;
        for (uint32_t i = 0U; i < 16U; i++) {
            uint32_t idx = i % n;
            const struct vdec_hevc_ref_entry *r0 = &refs->temp_l0[idx];
            const struct vdec_hevc_ref_entry *r1 = &refs->temp_l1[idx];
            uint64_t mv0 = (r0->mv_idx < VDEC_HEVC_MAX_DPB_SLOTS && h->mv_buf[r0->mv_idx].iova) ?
                           h->mv_buf[r0->mv_idx].iova : cur_mv_iova;
            uint64_t mv1 = (r1->mv_idx < VDEC_HEVC_MAX_DPB_SLOTS && h->mv_buf[r1->mv_idx].iova) ?
                           h->mv_buf[r1->mv_idx].iova : cur_mv_iova;

            vdec_hw_reg_write(ops, HEVC_REG_MV_L0_BASE + i * 4U, (uint32_t)mv0 >> 4);
            vdec_hw_reg_write(ops, HEVC_REG_MC_L0REF_Y_BASE + i * 4U, (uint32_t)r0->y_dma);
            vdec_hw_reg_write(ops, HEVC_REG_MC_L0REF_C_BASE + i * 4U, (uint32_t)r0->c_dma);

            vdec_hw_reg_write(ops, HEVC_REG_MV_L1_BASE + i * 4U, (uint32_t)mv1 >> 4);
            vdec_hw_reg_write(ops, HEVC_REG_MC_L1REF_Y_BASE + i * 4U, (uint32_t)r1->y_dma);
            vdec_hw_reg_write(ops, HEVC_REG_MC_L1REF_C_BASE + i * 4U, (uint32_t)r1->c_dma);
        }
    }
}

static void hw_set_pic_info_reg(const struct vdec_hw_ops *ops,
                                const struct vdec_hevc_sps *sps,
                                uint64_t cur_y_dma,
                                uint64_t cur_c_dma) {
    uint32_t w = sps->pic_width_in_luma_samples;
    uint32_t h = sps->pic_height_in_luma_samples;
    uint32_t lcu = sps->ctb_size_y;
    uint32_t w_lcu = align_up(w, lcu);
    uint32_t h_lcu = align_up(h, lcu);
    uint32_t alloc_w = align_up(w, 64U);
    bool is_10bit = (sps->bit_depth_luma_minus8 != 0U || sps->bit_depth_chroma_minus8 != 0U);
    uint32_t mc_af8;

    mc_af8 = vdec_hw_reg_read(ops, HEVC_REG_MC_CFG_AF8);
    vdec_hw_reg_write(ops, HEVC_REG_MC_CFG_AF8, mc_af8 | 0x100U);
    vdec_hw_reg_write(ops, HEVC_REG_MC_PIC_W, w);
    vdec_hw_reg_write(ops, HEVC_REG_MC_PIC_H, h);
    vdec_hw_reg_write(ops, HEVC_REG_MC_STRIDE_MB, alloc_w >> 4);
    vdec_hw_reg_write(ops, HEVC_REG_MC_PP_EN, 1U);
    vdec_hw_reg_write(ops, HEVC_REG_MC_OUT_Y, (uint32_t)cur_y_dma >> 9);
    vdec_hw_reg_write(ops, HEVC_REG_MC_OUT_C, (uint32_t)cur_c_dma >> 8);
    vdec_hw_reg_write(ops, HEVC_REG_MC_OUT_PITCH, w_lcu >> 4);
    vdec_hw_reg_write(ops, HEVC_REG_MC_PP_CFG0, (sps->chroma_format_idc == 0U) ? 2U : 3U);
    vdec_hw_reg_write(ops, HEVC_REG_MC_PP_CFG1, 1U);
    vdec_hw_reg_write(ops, HEVC_REG_MC_MB_X_MAX, (w_lcu >> 4) - 1U);
    vdec_hw_reg_write(ops, HEVC_REG_MC_MB_Y_MAX, (h_lcu >> 4) - 1U);

    if (is_10bit) {
        vdec_hw_reg_write(ops, HEVC_REG_MC_10BIT_EN, 1U);
        vdec_hw_reg_write(ops, HEVC_REG_PP_10BIT_EN, 1U);
        vdec_hw_reg_write(ops, HEVC_REG_PP_10BIT_COMPACT, 1U);
    }
}

static void hw_set_heif_ec_mode_reg(const struct vdec_hw_ops *ops,
                                    const struct vdec_hevc_sps *sps) {
    if (sps->bit_depth_luma_minus8 == 2U || sps->bit_depth_chroma_minus8 == 2U) {
        vdec_hw_reg_write(ops, HEVC_REG_MC_10B_EC_MODE, 0x80200002U);
    } else {
        vdec_hw_reg_write(ops, HEVC_REG_MC_8B_EC_MODE, 0x20080002U);
    }
    vdec_hw_reg_write(ops, HEVC_REG_VLD_EC_CFG, 0x00001800U);
}

static void hw_esl_setting(const struct vdec_hw_ops *ops,
                           const struct vdec_hevc_sps *sps,
                           const struct vdec_hevc_pps *pps) {
    uint32_t misc_160;
    uint32_t lcu = sps->ctb_size_y;
    uint32_t esl_val;

    if (!pps->tiles_enabled_flag) {
        uint32_t pp_ultra = vdec_hw_reg_read(ops, HEVC_REG_PP_ULTRA);
        vdec_hw_reg_write(ops, HEVC_REG_PP_ULTRA, pp_ultra | 0x1000U);
    }
    misc_160 = vdec_hw_reg_read(ops, VDEC_REG_MISC_ULTRA_CFG);
    vdec_hw_reg_write(ops, VDEC_REG_MISC_ULTRA_CFG, misc_160 | 0x10U);

    if (lcu == 16U) {
        esl_val = 0x001E0FFFU;
    } else if (lcu == 32U) {
        esl_val = 0x00790FFFU;
    } else {
        esl_val = 0x01E40FFFU;
    }
    vdec_hw_reg_write(ops, HEVC_REG_MISC_ESL_LCU, esl_val);
}

static int hw_dec_start_and_wait(struct vdec_hevc_ctx *h,
                                 const struct vdec_hevc_sps *sps,
                                 uint32_t *out_err,
                                 uint32_t *out_complete) {
    const struct vdec_hw_ops *ops = &h->hw;
    int32_t isr_status = 0;
    uint32_t err;
    uint32_t comp;
    uint32_t lcu_xy;
    uint32_t lcu_x;
    uint32_t lcu_y;
    int rc;

    (void)vdec_hw_reg_read(ops, HEVC_REG_VLD_BS_PEEK);
    vdec_hw_reg_write(ops, HEVC_REG_VLD_DEC_START, 1U);

    if (!ops->wait_isr) {
        return -EINVAL;
    }
    rc = ops->wait_isr(ops->ctx, h->ap_inst_addr, h->ctx_id, MTK_VDEC_CORE, &isr_status);
    if (rc != 0 || isr_status != 0) {
        return (isr_status == -1) ? -ETIMEDOUT : -EIO;
    }

    err = (vdec_hw_reg_read(ops, HEVC_REG_VLD_ERR_STAT1) |
           vdec_hw_reg_read(ops, HEVC_REG_VLD_ERR_STAT0)) &
          vdec_hw_reg_read(ops, HEVC_REG_VLD_ERR_MASK);
    comp = (vdec_hw_reg_read(ops, HEVC_REG_VLD_PIC_COMP) >> 31) & 1U;
    lcu_xy = vdec_hw_reg_read(ops, HEVC_REG_VLD_LCU_XY);
    lcu_x = lcu_xy & 0xFFFFU;
    lcu_y = lcu_xy >> 16;
    if (comp == 0U && sps->pic_width_in_ctbs_y > 0U && sps->pic_height_in_ctbs_y > 0U &&
        lcu_x >= sps->pic_width_in_ctbs_y - 1U && lcu_y >= sps->pic_height_in_ctbs_y - 1U) {
        comp = 1U;
    }

    if (out_err) {
        *out_err = err;
    }
    if (out_complete) {
        *out_complete = comp;
    }
    return 0;
}

static void emit_dpb_outputs(struct vdec_vsi *vsi,
                             const struct vdec_hevc_dpb_output *disp, uint32_t disp_cnt,
                             const struct vdec_hevc_dpb_output *free_list, uint32_t free_cnt) {
    for (uint32_t i = 0U; i < disp_cnt; i++) {
        (void)vdec_ring_push_fb(&vsi->list_disp, disp[i].fb_va, disp[i].timestamp,
                                0U, disp[i].frame_type, disp[i].flags);
    }
    for (uint32_t i = 0U; i < free_cnt; i++) {
        (void)vdec_ring_push_fb(&vsi->list_free, free_list[i].fb_va, free_list[i].timestamp,
                                0U, free_list[i].frame_type, free_list[i].flags);
    }
}

static uint32_t compute_reorder_depth(const struct vdec_hevc_ctx *h,
                                      const struct vdec_hevc_sps *sps,
                                      uint32_t dpb_sz) {
    uint32_t max_sub;
    uint32_t reorder;

    if (h->no_reorder || h->decode_mode == 5U) {
        return 0U;
    }
    max_sub = sps->sps_max_sub_layers_minus1;
    if (max_sub >= VDEC_HEVC_MAX_SUB_LAYERS) {
        max_sub = 0U;
    }
    reorder = sps->sps_max_num_reorder_pics[max_sub];
    if (reorder > dpb_sz) {
        reorder = dpb_sz;
    }
    return reorder;
}

static void populate_vsi_from_sps(struct vdec_hevc_ctx *h,
                                  struct vdec_vsi *vsi,
                                  const struct vdec_hevc_sps *sps) {
    uint32_t dpb_sz = 1U;
    bool is_10bit = (sps->bit_depth_luma_minus8 != 0U || sps->bit_depth_chroma_minus8 != 0U);
    uint32_t num_planes = is_10bit ? 1U :
                          (h->capture_num_planes ? h->capture_num_planes :
                           (vsi->dec.fb_num_planes ? vsi->dec.fb_num_planes : 1U));

    vdec_hevc_compute_stream_info(sps, h->capture_fourcc, num_planes,
                                  &vsi->pic, &vsi->crop, &dpb_sz,
                                  &vsi->color_desc, &vsi->time_per_frame);
    vsi->dec.dpb_sz = dpb_sz;
    vsi->dec.fb_num_planes = num_planes;
    vsi->input_driven = 0U;
    vsi->output_async = 0U;
    vsi->interlacing = 0U;
    vsi->codec_fmt = VCU_PIX_FMT_HEVC;

    h->cfg_pic_w = vsi->pic.pic_w;
    h->cfg_pic_h = vsi->pic.pic_h;
    h->cfg_buf_w = vsi->pic.buf_w;
    h->cfg_buf_h = vsi->pic.buf_h;
    h->cfg_dpb_sz = dpb_sz;
    h->cfg_bitdepth = vsi->pic.bitdepth;
    h->cfg_fourcc = vsi->pic.fourcc;
    h->cfg_crop = vsi->crop;
}

static int hevc_init(void **out_priv, const struct vdec_hw_ops *hw_ops,
                     uint64_t ap_inst_addr, uint32_t ctx_id) {
    struct vdec_hevc_ctx *h;

    if (!out_priv || !hw_ops) {
        return -EINVAL;
    }

    h = (struct vdec_hevc_ctx *)calloc(1U, sizeof(*h));
    if (!h) {
        return -ENOMEM;
    }
    h->hw = *hw_ops;
    h->ap_inst_addr = ap_inst_addr;
    h->ctx_id = ctx_id;
    h->active_sps_id = -1;
    h->capture_fourcc = VCU_PIX_FMT_NV12;
    h->capture_num_planes = 1U;
    vdec_hevc_dpb_init(&h->dpb, 4U, 0U);

    *out_priv = h;
    return 0;
}

static int hevc_reset(void *priv, struct vdec_vsi *vsi, uint32_t drain_type) {
    struct vdec_hevc_ctx *h = (struct vdec_hevc_ctx *)priv;
    struct vdec_hevc_dpb_output disp[VDEC_HEVC_MAX_DPB_SLOTS];
    struct vdec_hevc_dpb_output free_list[VDEC_HEVC_MAX_DPB_SLOTS];
    uint32_t disp_cnt = 0U;
    uint32_t free_cnt = 0U;
    bool emit_disp;

    if (!h || !vsi) {
        return -EINVAL;
    }

    emit_disp = (drain_type == VDEC_DRAIN || drain_type == VDEC_DRAIN_EOS);
    vdec_hevc_dpb_drain(&h->dpb, emit_disp,
                        disp, &disp_cnt, VDEC_HEVC_MAX_DPB_SLOTS,
                        free_list, &free_cnt, VDEC_HEVC_MAX_DPB_SLOTS);
    emit_dpb_outputs(vsi, disp, disp_cnt, free_list, free_cnt);
    h->got_key_frame = false;
    return 0;
}

static int hevc_set_param(void *priv, struct vdec_vsi *vsi, uint32_t id,
                          const uint32_t data[10]) {
    struct vdec_hevc_ctx *h = (struct vdec_hevc_ctx *)priv;

    if (!h || !vsi) {
        return -EINVAL;
    }

    switch (id) {
    case SET_PARAM_DEC_PARAMS:
        h->decode_mode = vsi->dec_params.decode_mode;
        h->wait_key_frame = (vsi->dec_params.wait_key_frame != 0U);
        if (h->decode_mode == 5U) {
            h->no_reorder = true;
            h->dpb.max_num_reorder_pics = 0U;
        }
        return 0;
    case SET_PARAM_NO_REORDER:
        h->no_reorder = (data[0] != 0U);
        if (h->no_reorder) {
            h->dpb.max_num_reorder_pics = 0U;
        }
        return 0;
    case SET_PARAM_FB_NUM_PLANES:
        if (data[0] >= 1U && data[0] <= 2U) {
            h->capture_num_planes = data[0];
        }
        return 0;
    default:
        return 0;
    }
}

static int hevc_start(void *priv, struct vdec_vsi *vsi, const uint32_t data[6]) {
    struct vdec_hevc_ctx *h = (struct vdec_hevc_ctx *)priv;
    uint32_t bs_size;
    uint64_t bs_dma;
    uint64_t bs_va;
    uint64_t fb_va;
    const uint8_t *bs_cpu = NULL;
    struct vdec_hevc_nal nals[VDEC_HEVC_MAX_NALS];
    uint32_t nal_cnt;
    uint32_t slice_idx[VDEC_HEVC_MAX_NALS];
    uint32_t slice_cnt = 0U;
    int32_t latest_sps_id = -1;
    bool unsupported_sps = false;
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
        struct vdec_hevc_dpb_output disp[VDEC_HEVC_MAX_DPB_SLOTS];
        struct vdec_hevc_dpb_output free_list[VDEC_HEVC_MAX_DPB_SLOTS];
        uint32_t disp_cnt = 0U;
        uint32_t free_cnt = 0U;

        vdec_hevc_dpb_drain(&h->dpb, true,
                            disp, &disp_cnt, VDEC_HEVC_MAX_DPB_SLOTS,
                            free_list, &free_cnt, VDEC_HEVC_MAX_DPB_SLOTS);
        emit_dpb_outputs(vsi, disp, disp_cnt, free_list, free_cnt);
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
                    "hevc map_iova failed ctx=%u dma=0x%llx sz=%u",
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

    nal_cnt = vdec_hevc_scan_nals(bs_buf, bs_size, nals, VDEC_HEVC_MAX_NALS);
    for (uint32_t i = 0U; i < nal_cnt; i++) {
        const uint8_t *nal_ptr = bs_buf + nals[i].nal_offset;
        size_t nal_len = nals[i].nal_size;
        uint8_t nt = nals[i].nal_unit_type;

        if (nt == VDEC_HEVC_NAL_VPS) {
            struct vdec_hevc_vps parsed;
            if (vdec_hevc_parse_vps(nal_ptr, nal_len, &parsed) == 0) {
                h->vps[parsed.vps_id] = parsed;
            }
        } else if (nt == VDEC_HEVC_NAL_SPS) {
            struct vdec_hevc_sps parsed;
            int prc = vdec_hevc_parse_sps(nal_ptr, nal_len, &parsed);
            if (prc == 0) {
                h->sps[parsed.sps_id] = parsed;
                latest_sps_id = parsed.sps_id;
            } else if (prc == -ENOTSUP) {
                unsupported_sps = true;
            }
        } else if (nt == VDEC_HEVC_NAL_PPS) {
            struct vdec_hevc_pps parsed;
            if (vdec_hevc_parse_pps(nal_ptr, nal_len, h->sps, &parsed) == 0) {
                h->pps[parsed.pps_id] = parsed;
            }
        } else if (vdec_hevc_nal_is_vcl(nt)) {
            slice_idx[slice_cnt++] = i;
        }
    }

    if (unsupported_sps) {
        vcu_log_msg(0, h->hw.log_level, "hevc unsupported sps ctx=%u", h->ctx_id);
        vsi->dec.vdec_changed_info = VDEC_HW_NOT_SUPPORT;
        if (bs_va != 0ULL) {
            (void)vdec_ring_push_bs(&vsi->list_free_bs, bs_va);
        }
        return 0;
    }

    if (!h->header_parsed || fb_va == 0ULL) {
        int32_t use_sps = latest_sps_id;
        if (use_sps < 0 && slice_cnt > 0U) {
            struct vdec_hevc_slice_hdr tmp_sh;
            const struct vdec_hevc_nal *sn = &nals[slice_idx[0]];
            if (vdec_hevc_parse_slice_header(bs_buf + sn->nal_offset, sn->nal_size,
                                             h->sps, h->pps, &tmp_sh) == 0) {
                use_sps = h->pps[tmp_sh.pps_id].sps_id;
            }
        }
        if (use_sps < 0) {
            use_sps = h->active_sps_id;
        }
        if (use_sps < 0 || !h->sps[use_sps].valid) {
            vsi->dec.vdec_changed_info = VDEC_NEED_SEQ_HEADER;
            if (bs_va != 0ULL) {
                (void)vdec_ring_push_bs(&vsi->list_free_bs, bs_va);
            }
            return 0;
        }

        h->active_sps_id = use_sps;
        populate_vsi_from_sps(h, vsi, &h->sps[use_sps]);
        vdec_hevc_dpb_init(&h->dpb, h->cfg_dpb_sz,
                           compute_reorder_depth(h, &h->sps[use_sps], h->cfg_dpb_sz));
        h->header_parsed = true;
        vsi->dec.vdec_changed_info = VDEC_RES_CHANGE;
        return 0;
    }

    if (slice_cnt == 0U) {
        if (latest_sps_id >= 0) {
            struct vdec_pic_info npic;
            struct vcu_v4l2_rect ncrop;
            uint32_t ndpb = 1U;
            bool is_10b = (h->sps[latest_sps_id].bit_depth_luma_minus8 != 0U ||
                           h->sps[latest_sps_id].bit_depth_chroma_minus8 != 0U);
            uint32_t nplanes = is_10b ? 1U :
                               (vsi->dec.fb_num_planes ? vsi->dec.fb_num_planes : h->capture_num_planes);

            vdec_hevc_compute_stream_info(&h->sps[latest_sps_id], h->capture_fourcc, nplanes,
                                          &npic, &ncrop, &ndpb, NULL, NULL);
            if (npic.buf_w != h->cfg_buf_w || npic.buf_h != h->cfg_buf_h ||
                npic.pic_w != h->cfg_pic_w || npic.pic_h != h->cfg_pic_h ||
                npic.bitdepth != h->cfg_bitdepth || npic.fourcc != h->cfg_fourcc ||
                ndpb != h->cfg_dpb_sz) {
                struct vdec_hevc_dpb_output disp[VDEC_HEVC_MAX_DPB_SLOTS];
                struct vdec_hevc_dpb_output free_list[VDEC_HEVC_MAX_DPB_SLOTS];
                uint32_t disp_cnt = 0U;
                uint32_t free_cnt = 0U;

                vdec_hevc_dpb_drain(&h->dpb, true,
                                    disp, &disp_cnt, VDEC_HEVC_MAX_DPB_SLOTS,
                                    free_list, &free_cnt, VDEC_HEVC_MAX_DPB_SLOTS);
                emit_dpb_outputs(vsi, disp, disp_cnt, free_list, free_cnt);
                h->active_sps_id = latest_sps_id;
                populate_vsi_from_sps(h, vsi, &h->sps[latest_sps_id]);
                vdec_hevc_dpb_init(&h->dpb, h->cfg_dpb_sz,
                                   compute_reorder_depth(h, &h->sps[latest_sps_id], h->cfg_dpb_sz));
                vsi->dec.vdec_changed_info = VDEC_RES_CHANGE;
                (void)vdec_ring_push_fb(&vsi->list_free, fb_va, 0ULL, 0U, 0U, 0U);
                return 0;
            }
        }

        if (bs_va != 0ULL) {
            (void)vdec_ring_push_bs(&vsi->list_free_bs, bs_va);
        }
        (void)vdec_ring_push_fb(&vsi->list_free, fb_va, 0ULL, 0U, 0U, 0U);
        vsi->dec.vdec_changed_info = VDEC_OUTPUT_NOT_GENERATED;
        return 0;
    }

    struct vdec_hevc_slice_hdr first_sh;
    {
        const struct vdec_hevc_nal *sn0 = &nals[slice_idx[0]];
        rc = vdec_hevc_parse_slice_header(bs_buf + sn0->nal_offset, sn0->nal_size,
                                          h->sps, h->pps, &first_sh);
        if (rc != 0) {
            vcu_log_msg(0, h->hw.log_level, "hevc parse_slice_header failed ctx=%u rc=%d",
                        h->ctx_id, rc);
            if (bs_va != 0ULL) {
                (void)vdec_ring_push_bs(&vsi->list_free_bs, bs_va);
            }
            (void)vdec_ring_push_fb(&vsi->list_free, fb_va, 0ULL, 0U, 0U, 0U);
            return 0;
        }
    }

    const struct vdec_hevc_pps *first_pps = &h->pps[first_sh.pps_id];
    const struct vdec_hevc_sps *active_sps = &h->sps[first_pps->sps_id];

    {
        struct vdec_pic_info npic;
        struct vcu_v4l2_rect ncrop;
        uint32_t ndpb = 1U;
        bool is_10b = (active_sps->bit_depth_luma_minus8 != 0U ||
                       active_sps->bit_depth_chroma_minus8 != 0U);
        uint32_t nplanes = is_10b ? 1U :
                           (vsi->dec.fb_num_planes ? vsi->dec.fb_num_planes : h->capture_num_planes);

        vdec_hevc_compute_stream_info(active_sps, h->capture_fourcc, nplanes,
                                      &npic, &ncrop, &ndpb, NULL, NULL);
        if (npic.buf_w != h->cfg_buf_w || npic.buf_h != h->cfg_buf_h ||
            npic.pic_w != h->cfg_pic_w || npic.pic_h != h->cfg_pic_h ||
            npic.bitdepth != h->cfg_bitdepth || npic.fourcc != h->cfg_fourcc ||
            ndpb != h->cfg_dpb_sz) {
            struct vdec_hevc_dpb_output disp[VDEC_HEVC_MAX_DPB_SLOTS];
            struct vdec_hevc_dpb_output free_list[VDEC_HEVC_MAX_DPB_SLOTS];
            uint32_t disp_cnt = 0U;
            uint32_t free_cnt = 0U;

            vdec_hevc_dpb_drain(&h->dpb, true,
                                disp, &disp_cnt, VDEC_HEVC_MAX_DPB_SLOTS,
                                free_list, &free_cnt, VDEC_HEVC_MAX_DPB_SLOTS);
            emit_dpb_outputs(vsi, disp, disp_cnt, free_list, free_cnt);
            h->active_sps_id = active_sps->sps_id;
            populate_vsi_from_sps(h, vsi, active_sps);
            vdec_hevc_dpb_init(&h->dpb, h->cfg_dpb_sz,
                               compute_reorder_depth(h, active_sps, h->cfg_dpb_sz));
            vsi->dec.vdec_changed_info = VDEC_RES_CHANGE;
            (void)vdec_ring_push_fb(&vsi->list_free, fb_va, 0ULL, 0U, 0U, 0U);
            return 0;
        }
    }

    if (first_sh.is_rasl && h->dpb.no_rasl_output_flag) {
        if (bs_va != 0ULL) {
            (void)vdec_ring_push_bs(&vsi->list_free_bs, bs_va);
        }
        (void)vdec_ring_push_fb(&vsi->list_free, fb_va, 0ULL, 0U, 0U, 0U);
        vsi->dec.vdec_changed_info = VDEC_OUTPUT_NOT_GENERATED;
        return 0;
    }

    if (h->wait_key_frame && !h->got_key_frame &&
        !first_sh.is_irap && first_sh.slice_type != VDEC_HEVC_SLICE_I) {
        if (bs_va != 0ULL) {
            (void)vdec_ring_push_bs(&vsi->list_free_bs, bs_va);
        }
        (void)vdec_ring_push_fb(&vsi->list_free, fb_va, 0ULL, 0U, 0U, 0U);
        vsi->dec.vdec_changed_info = VDEC_OUTPUT_NOT_GENERATED;
        return 0;
    }
    if (first_sh.is_irap || first_sh.slice_type == VDEC_HEVC_SLICE_I) {
        h->got_key_frame = true;
    }

    rc = ensure_working_buffers(h, h->cfg_buf_w, h->cfg_buf_h);
    if (rc != 0) {
        vcu_log_msg(0, h->hw.log_level, "hevc ensure_working_buffers failed ctx=%u rc=%d",
                    h->ctx_id, rc);
        return rc;
    }

    uint32_t stage_start = nals[slice_idx[0]].sc_offset;
    uint32_t stage_copy_len = bs_size - stage_start;
    uint32_t stage_total;

    if (stage_copy_len > UINT32_MAX - (HEVC_BS_SENTINEL_LEN + HEVC_BS_TAIL_PAD)) {
        return -EINVAL;
    }
    stage_total = stage_copy_len + HEVC_BS_SENTINEL_LEN + HEVC_BS_TAIL_PAD;

    rc = ensure_bs_stage(h, stage_total);
    if (rc != 0) {
        vcu_log_msg(0, h->hw.log_level, "hevc ensure_bs_stage failed ctx=%u rc=%d",
                    h->ctx_id, rc);
        return rc;
    }

    {
        uint8_t *dst = (uint8_t *)h->bs_stage.cpu_va;
        static const uint8_t au_sentinel[HEVC_BS_SENTINEL_LEN] = {
            0x00U, 0x00U, 0x00U, 0x01U, 0xFFU
        };
        memcpy(dst, bs_buf + stage_start, stage_copy_len);
        memcpy(dst + stage_copy_len, au_sentinel, HEVC_BS_SENTINEL_LEN);
        memset(dst + stage_copy_len + HEVC_BS_SENTINEL_LEN, 0, HEVC_BS_TAIL_PAD);
        vdec_hw_wc_barrier();
    }

    uint64_t y_dma = vsi->dec.fb_dma[0];
    uint64_t c_dma;
    bool is_10bit = (active_sps->bit_depth_luma_minus8 != 0U ||
                     active_sps->bit_depth_chroma_minus8 != 0U);

    if (y_dma == 0ULL) {
        vcu_log_msg(0, h->hw.log_level, "hevc y_dma==0 ctx=%u fb_va=0x%llx planes=%u",
                    h->ctx_id, (unsigned long long)fb_va, vsi->dec.fb_num_planes);
        return -EINVAL;
    }
    if (vsi->dec.fb_num_planes >= 2U && vsi->dec.fb_dma[1] != 0ULL) {
        c_dma = vsi->dec.fb_dma[1];
    } else if (is_10bit) {
        c_dma = y_dma + calc_10bit_y_plane_bytes(h->cfg_buf_w, h->cfg_buf_h);
    } else {
        c_dma = y_dma + (uint64_t)h->cfg_buf_w * (uint64_t)h->cfg_buf_h;
    }

    int32_t poc_msb = 0;
    int32_t curr_poc = vdec_hevc_dpb_calc_poc(&h->dpb, active_sps, &first_sh, &poc_msb);
    struct vdec_hevc_ref_lists refs;
    struct vdec_hevc_dpb_output pre_disp[VDEC_HEVC_MAX_DPB_SLOTS];
    struct vdec_hevc_dpb_output pre_free[VDEC_HEVC_MAX_DPB_SLOTS];
    uint32_t pre_disp_cnt = 0U;
    uint32_t pre_free_cnt = 0U;
    int32_t dpb_slot;
    uint64_t cur_mv_iova;

    vdec_hevc_dpb_apply_rps_and_build_refs(&h->dpb, active_sps, &first_sh, curr_poc,
                                           &refs,
                                           pre_disp, &pre_disp_cnt, VDEC_HEVC_MAX_DPB_SLOTS,
                                           pre_free, &pre_free_cnt, VDEC_HEVC_MAX_DPB_SLOTS);
    emit_dpb_outputs(vsi, pre_disp, pre_disp_cnt, pre_free, pre_free_cnt);

    dpb_slot = vdec_hevc_dpb_alloc_slot(&h->dpb);
    if (dpb_slot < 0) {
        struct vdec_hevc_dpb_output disp[VDEC_HEVC_MAX_DPB_SLOTS];
        struct vdec_hevc_dpb_output free_list[VDEC_HEVC_MAX_DPB_SLOTS];
        uint32_t disp_cnt = 0U;
        uint32_t free_cnt = 0U;

        vdec_hevc_dpb_drain(&h->dpb, true,
                            disp, &disp_cnt, VDEC_HEVC_MAX_DPB_SLOTS,
                            free_list, &free_cnt, VDEC_HEVC_MAX_DPB_SLOTS);
        emit_dpb_outputs(vsi, disp, disp_cnt, free_list, free_cnt);
        dpb_slot = vdec_hevc_dpb_alloc_slot(&h->dpb);
        if (dpb_slot < 0) {
            vcu_log_msg(0, h->hw.log_level, "hevc no free dpb slot ctx=%u", h->ctx_id);
            return -ENOSPC;
        }
    }
    rc = ensure_mv_buf(h, (uint32_t)dpb_slot);
    if (rc != 0) {
        vcu_log_msg(0, h->hw.log_level, "hevc ensure_mv_buf failed ctx=%u slot=%d rc=%d",
                    h->ctx_id, dpb_slot, rc);
        return rc;
    }
    cur_mv_iova = h->mv_buf[dpb_slot].iova;

    if (!h->hw.lock_core || !h->hw.unlock_core) {
        return -EINVAL;
    }

    rc = h->hw.lock_core(h->hw.ctx, h->ap_inst_addr, h->ctx_id);
    if (rc != 0) {
        vcu_log_msg(0, h->hw.log_level, "hevc lock_core failed ctx=%u rc=%d", h->ctx_id, rc);
        return rc;
    }

    uint32_t hw_err = 0U;
    uint32_t hw_comp = 0U;
    uint8_t sc_nal_type = 0U;

    hw_init_hevc_hw(&h->hw);
    rc = hw_init_barrel_shifter(&h->hw, h->bs_stage.iova, 0U,
                                stage_copy_len + HEVC_BS_SENTINEL_LEN);
    if (rc != 0) {
        vcu_log_msg(0, h->hw.log_level, "hevc barrel_shifter failed ctx=%u rc=%d iova=0x%llx",
                    h->ctx_id, rc, (unsigned long long)h->bs_stage.iova);
        goto unlock_out;
    }

    rc = hw_get_start_code_pic_start(&h->hw, &sc_nal_type);
    if (rc != 0) {
        vcu_log_msg(0, h->hw.log_level, "hevc get_start_code failed ctx=%u rc=%d", h->ctx_id, rc);
        goto unlock_out;
    }

    rc = hw_step_slice_header(&h->hw, active_sps, first_pps, &first_sh);
    if (rc != 0) {
        vcu_log_msg(0, h->hw.log_level, "hevc step_slice_header failed ctx=%u rc=%d",
                    h->ctx_id, rc);
        goto unlock_out;
    }

    hw_set_ref_pic_list_reg(h, first_pps, &refs, curr_poc, y_dma, c_dma, cur_mv_iova);
    hw_set_pic_info_reg(&h->hw, active_sps, y_dma, c_dma);
    hw_assign_quant_param(&h->hw, active_sps, first_pps);
    hw_set_shdr_hevld(&h->hw, active_sps, first_pps, &first_sh);
    hw_set_sps_hevld(&h->hw, active_sps, first_pps);
    hw_set_pps_hevld(&h->hw, active_sps, first_pps);
    hw_set_tiles_info(&h->hw, active_sps, first_pps);
    hw_set_heif_ec_mode_reg(&h->hw, active_sps);
    hw_esl_setting(&h->hw, active_sps, first_pps);

    rc = hw_dec_start_and_wait(h, active_sps, &hw_err, &hw_comp);
    if (rc != 0) {
        vcu_log_msg(0, h->hw.log_level, "hevc dec_start_wait failed ctx=%u rc=%d poc=%d",
                    h->ctx_id, rc, curr_poc);
        vsi->dec.error_code[MTK_VDEC_CORE] = (uint32_t)(-rc);
        goto unlock_out;
    }

    if (hw_err != 0U && hw_comp == 0U) {
        vsi->dec.error_map = hw_err;
        vcu_log_msg(1, h->hw.log_level,
                    "hevc hw decode err=0x%x comp=%u ctx=%u poc=%d",
                    hw_err, hw_comp, h->ctx_id, curr_poc);
    }

unlock_out:
    (void)h->hw.unlock_core(h->hw.ctx, h->ap_inst_addr, h->ctx_id);

    if (rc != 0) {
        if (bs_va != 0ULL) {
            (void)vdec_ring_push_bs(&vsi->list_free_bs, bs_va);
        }
        (void)vdec_ring_push_fb(&vsi->list_free, fb_va, 0ULL, 0U, 0U, 0U);
        return rc;
    }

    vsi->hw_proc_cnt[MTK_VDEC_CORE]++;
    if (bs_va != 0ULL) {
        (void)vdec_ring_push_bs(&vsi->list_free_bs, bs_va);
    }

    {
        struct vdec_hevc_dpb_output disp[VDEC_HEVC_MAX_DPB_SLOTS];
        struct vdec_hevc_dpb_output free_list[VDEC_HEVC_MAX_DPB_SLOTS];
        uint32_t disp_cnt = 0U;
        uint32_t free_cnt = 0U;

        vdec_hevc_dpb_commit_frame(&h->dpb, active_sps, &first_sh, dpb_slot,
                                   curr_poc, poc_msb,
                                   fb_va, y_dma, c_dma, vsi->dec.timestamp,
                                   disp, &disp_cnt, VDEC_HEVC_MAX_DPB_SLOTS,
                                   free_list, &free_cnt, VDEC_HEVC_MAX_DPB_SLOTS);
        emit_dpb_outputs(vsi, disp, disp_cnt, free_list, free_cnt);
    }

    return 0;
}

static void hevc_deinit(void *priv) {
    struct vdec_hevc_ctx *h = (struct vdec_hevc_ctx *)priv;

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

const struct vdec_codec_ops vdec_hevc_codec_ops = {
    .name = "hevc",
    .codec_id = VDEC_CODEC_H265,
    .codec_bit = VDEC_HEVC_CODEC_BIT,
    .fourcc = VCU_PIX_FMT_HEVC,
    .profile_mask = (1U << VCU_V4L2_HEVC_PROFILE_MAIN) |
                    (1U << VCU_V4L2_HEVC_PROFILE_MAIN_10),
    .max_level = VCU_V4L2_HEVC_LEVEL_5_1,
    .min_w = 64U,
    .max_w = 2560U,
    .step_w = 64U,
    .min_h = 64U,
    .max_h = 1440U,
    .step_h = 64U,
    .init = hevc_init,
    .start = hevc_start,
    .set_param = hevc_set_param,
    .reset = hevc_reset,
    .deinit = hevc_deinit
};
