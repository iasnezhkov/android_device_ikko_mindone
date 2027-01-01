/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (C) 2026 iKKO MindOne Open VCU Project */

#include "vdec_h264_hw.h"

#include <errno.h>
#include <stdlib.h>
#include <string.h>

#include "vcu_ipc.h"
#include "vdec_h264_parse.h"
#include "vdec_hw_common.h"

#define H264_PRED_BUF_SIZE 32768U
#define H264_PP_WRAP_BUF_SIZE 122880U
#define H264_VLD_WRAP_BUF_SIZE 61440U
#define H264_BS_STAGE_INIT_SIZE (512U * 1024U)
#define H264_BS_TAIL_PAD 0x180U
#define H264_BS_AUD_TAIL_LEN 5U

#define H264_REG_MC_MODE (VDEC_MC_OFF + 0x024U)
#define H264_REG_MC_CODEC_SEL (VDEC_MC_OFF + 0x090U)
#define H264_REG_MC_PIC_W (VDEC_MC_OFF + 0x208U)
#define H264_REG_MC_PIC_H (VDEC_MC_OFF + 0x20CU)
#define H264_REG_MC_PP_EN (VDEC_MC_OFF + 0x220U)
#define H264_REG_MC_OUT_Y (VDEC_MC_OFF + 0x224U)
#define H264_REG_MC_OUT_C (VDEC_MC_OFF + 0x228U)
#define H264_REG_MC_OUT_PITCH (VDEC_MC_OFF + 0x22CU)
#define H264_REG_MC_PP_CFG0 (VDEC_MC_OFF + 0x238U)
#define H264_REG_MC_PP_CFG1 (VDEC_MC_OFF + 0x250U)
#define H264_REG_MC_MB_X_MAX (VDEC_MC_OFF + 0x260U)
#define H264_REG_MC_MB_Y_MAX (VDEC_MC_OFF + 0x264U)
#define H264_REG_MC_PREF_Y_BASE (VDEC_MC_OFF + 0x3DCU)
#define H264_REG_MC_B0REF_Y_BASE (VDEC_MC_OFF + 0x45CU)
#define H264_REG_MC_B1REF_Y_BASE (VDEC_MC_OFF + 0x4DCU)
#define H264_REG_MC_Y_SIZE (VDEC_MC_OFF + 0x55CU)
#define H264_REG_MC_CUR_Y (VDEC_MC_OFF + 0x560U)
#define H264_REG_MC_PREF_EXT (VDEC_MC_OFF + 0x564U)
#define H264_REG_MC_B0REF_EXT (VDEC_MC_OFF + 0x568U)
#define H264_REG_MC_B1REF_EXT (VDEC_MC_OFF + 0x56CU)
#define H264_REG_MC_CFG_5E4 (VDEC_MC_OFF + 0x5E4U)
#define H264_REG_MC_FIELD_CFG (VDEC_MC_OFF + 0x768U)
#define H264_REG_MC_DRAM_MAX (VDEC_MC_OFF + 0x850U)
#define H264_REG_MC_DRAM_MIN (VDEC_MC_OFF + 0x854U)
#define H264_REG_MC_DRAM_EN (VDEC_MC_OFF + 0x858U)
#define H264_REG_MC_CFG_920 (VDEC_MC_OFF + 0x920U)
#define H264_REG_MC_STRIDE_MB (VDEC_MC_OFF + 0x980U)
#define H264_REG_MC_VLD_WRAP (VDEC_MC_OFF + 0xA20U)
#define H264_REG_MC_PP_WRAP (VDEC_MC_OFF + 0xA24U)
#define H264_REG_MC_PREF_C_BASE (VDEC_MC_OFF + 0xB60U)
#define H264_REG_MC_B0REF_C_BASE (VDEC_MC_OFF + 0xBE0U)
#define H264_REG_MC_B1REF_C_BASE (VDEC_MC_OFF + 0xC60U)

#define H264_REG_AVCVLD_BS_PEEK (VDEC_AVCVLD_OFF + 0x000U)
#define H264_REG_AVCVLD_BS_SHIFT1 (VDEC_AVCVLD_OFF + 0x004U)
#define H264_REG_AVCVLD_BS_SHIFT8 (VDEC_AVCVLD_OFF + 0x020U)
#define H264_REG_AVCVLD_BS_SHIFT32 (VDEC_AVCVLD_OFF + 0x080U)
#define H264_REG_AVCVLD_CTL (VDEC_AVCVLD_OFF + 0x084U)
#define H264_REG_AVCVLD_SPS (VDEC_AVCVLD_OFF + 0x088U)
#define H264_REG_AVCVLD_FIRST_MB (VDEC_AVCVLD_OFF + 0x08CU)
#define H264_REG_AVCVLD_PPS0 (VDEC_AVCVLD_OFF + 0x090U)
#define H264_REG_AVCVLD_PPS1 (VDEC_AVCVLD_OFF + 0x094U)
#define H264_REG_AVCVLD_SHDR1 (VDEC_AVCVLD_OFF + 0x098U)
#define H264_REG_AVCVLD_SHDR2 (VDEC_AVCVLD_OFF + 0x09CU)
#define H264_REG_AVCVLD_MAX_FN (VDEC_AVCVLD_OFF + 0x0A0U)
#define H264_REG_AVCVLD_CUR_FN (VDEC_AVCVLD_OFF + 0x0A4U)
#define H264_REG_AVCVLD_PREF_PICNUM (VDEC_AVCVLD_OFF + 0x0A8U)
#define H264_REG_AVCVLD_WP_RESTORE (VDEC_AVCVLD_OFF + 0x0F0U)
#define H264_REG_AVCVLD_B0REF_PICNUM (VDEC_AVCVLD_OFF + 0x128U)
#define H264_REG_AVCVLD_B1REF_PICNUM (VDEC_AVCVLD_OFF + 0x1A8U)
#define H264_REG_AVCVLD_INIT_REF (VDEC_AVCVLD_OFF + 0x228U)
#define H264_REG_AVCVLD_REORDER (VDEC_AVCVLD_OFF + 0x22CU)
#define H264_REG_AVCVLD_PRED_WEIGHT (VDEC_AVCVLD_OFF + 0x230U)
#define H264_REG_AVCVLD_CABAC_INIT (VDEC_AVCVLD_OFF + 0x234U)
#define H264_REG_AVCVLD_DEC_START (VDEC_AVCVLD_OFF + 0x238U)
#define H264_REG_AVCVLD_UE (VDEC_AVCVLD_OFF + 0x23CU)
#define H264_REG_AVCVLD_SE (VDEC_AVCVLD_OFF + 0x240U)
#define H264_REG_AVCVLD_CABAC_STAT (VDEC_AVCVLD_OFF + 0x25CU)
#define H264_REG_AVCVLD_ERR_MASK0 (VDEC_AVCVLD_OFF + 0x26CU)
#define H264_REG_AVCVLD_ERR_SYNC (VDEC_AVCVLD_OFF + 0x270U)
#define H264_REG_AVCVLD_PIC_COMP (VDEC_AVCVLD_OFF + 0x278U)
#define H264_REG_AVCVLD_ERR_MASK1 (VDEC_AVCVLD_OFF + 0x280U)
#define H264_REG_AVCVLD_ERR_STAT (VDEC_AVCVLD_OFF + 0x284U)
#define H264_REG_AVCVLD_BS_RST (VDEC_AVCVLD_OFF + 0x28CU)
#define H264_REG_AVCVLD_CFG_2B4 (VDEC_AVCVLD_OFF + 0x2B4U)
#define H264_REG_AVCVLD_CFG_2B8 (VDEC_AVCVLD_OFF + 0x2B8U)
#define H264_REG_AVCVLD_SC_STAT (VDEC_AVCVLD_OFF + 0x2C8U)
#define H264_REG_AVCVLD_CFG_2D0 (VDEC_AVCVLD_OFF + 0x2D0U)
#define H264_REG_AVCVLD_CFG_2D4 (VDEC_AVCVLD_OFF + 0x2D4U)
#define H264_REG_AVCVLD_SC_FIND (VDEC_AVCVLD_OFF + 0x2D8U)

#define H264_REG_AVCMV_PREF_BASE (VDEC_AVCMV_OFF + 0x000U)
#define H264_REG_AVCMV_B0REF_BASE (VDEC_AVCMV_OFF + 0x080U)
#define H264_REG_AVCMV_B1REF_BASE (VDEC_AVCMV_OFF + 0x100U)
#define H264_REG_AVCMV_B1MV_BASE (VDEC_AVCMV_OFF + 0x180U)
#define H264_REG_AVCMV_CUR_FPOC (VDEC_AVCMV_OFF + 0x200U)
#define H264_REG_AVCMV_CUR_TPOC (VDEC_AVCMV_OFF + 0x204U)
#define H264_REG_AVCMV_CUR_BPOC (VDEC_AVCMV_OFF + 0x208U)
#define H264_REG_AVCMV_CUR_MV (VDEC_AVCMV_OFF + 0x20CU)
#define H264_REG_AVCMV_CFG (VDEC_AVCMV_OFF + 0x220U)

#define H264_REG_PP_ULTRA (VDEC_PP_OFF + 0xB80U)

struct vdec_h264_ctx {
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

    struct vdec_h264_sps sps[VDEC_H264_MAX_SPS];
    struct vdec_h264_pps pps[VDEC_H264_MAX_PPS];
    int32_t active_sps_id;

    uint32_t cfg_pic_w;
    uint32_t cfg_pic_h;
    uint32_t cfg_buf_w;
    uint32_t cfg_buf_h;
    uint32_t cfg_dpb_sz;
    uint32_t cfg_bitdepth;
    uint32_t cfg_fourcc;
    struct vcu_v4l2_rect cfg_crop;

    struct vdec_h264_dpb dpb;

    bool bufs_allocated;
    uint32_t mv_buf_size;
    struct vdec_mva_buf pred_buf;
    struct vdec_mva_buf pp_wrap_buf;
    struct vdec_mva_buf vld_wrap_buf;
    struct vdec_mva_buf mv_buf[VDEC_H264_MAX_DPB_SLOTS];
    struct vdec_mva_buf bs_stage;
    uint8_t *bs_scratch;
    uint32_t bs_scratch_cap;
};

static uint32_t align_up(uint32_t v, uint32_t a) {
    return (v + a - 1U) & ~(a - 1U);
}

static uint32_t calc_mv_buf_size(uint32_t buf_w, uint32_t buf_h) {
    uint32_t row_bytes = (buf_w << 2) & ~0x3FU;
    uint32_t mb_rows = buf_h >> 4;
    uint32_t raw = row_bytes * mb_rows + 512U;
    return align_up(raw, 4096U);
}

static void free_working_buffers(struct vdec_h264_ctx *h) {
    if (!h || !h->hw.free_mva) {
        return;
    }
    if (h->pred_buf.iova) {
        h->hw.free_mva(h->hw.ctx, &h->pred_buf);
    }
    if (h->pp_wrap_buf.iova) {
        h->hw.free_mva(h->hw.ctx, &h->pp_wrap_buf);
    }
    if (h->vld_wrap_buf.iova) {
        h->hw.free_mva(h->hw.ctx, &h->vld_wrap_buf);
    }
    for (uint32_t i = 0U; i < VDEC_H264_MAX_DPB_SLOTS; i++) {
        if (h->mv_buf[i].iova) {
            h->hw.free_mva(h->hw.ctx, &h->mv_buf[i]);
        }
    }
    h->bufs_allocated = false;
    h->mv_buf_size = 0U;
}

static int alloc_and_zero_mva(struct vdec_h264_ctx *h, uint32_t size,
                              bool keep_mapped, bool cacheable,
                              struct vdec_mva_buf *out) {
    int rc;

    if (!h->hw.alloc_mva) {
        return -EINVAL;
    }
    rc = h->hw.alloc_mva(h->hw.ctx, size, true, cacheable, out);
    if (rc != 0) {
        return rc;
    }
    if (out->cpu_va) {
        memset(out->cpu_va, 0, out->size);
        if (cacheable) {
            if (h->hw.cache_flush) {
                (void)h->hw.cache_flush(h->hw.ctx, out->iova, out->size);
            }
        } else {
            vdec_hw_wc_barrier();
        }
        if (!keep_mapped && h->hw.unmap_iova) {
            h->hw.unmap_iova(h->hw.ctx, out->cpu_va, out->size);
            out->cpu_va = NULL;
        }
    }
    return 0;
}

static int ensure_working_buffers(struct vdec_h264_ctx *h, uint32_t buf_w, uint32_t buf_h) {
    uint32_t want_mv = calc_mv_buf_size(buf_w, buf_h);
    int rc;

    if (h->bufs_allocated && h->mv_buf_size == want_mv) {
        return 0;
    }

    free_working_buffers(h);

    rc = alloc_and_zero_mva(h, H264_PRED_BUF_SIZE, false, false, &h->pred_buf);
    if (rc != 0) {
        goto fail;
    }
    rc = alloc_and_zero_mva(h, H264_PP_WRAP_BUF_SIZE, false, false, &h->pp_wrap_buf);
    if (rc != 0) {
        goto fail;
    }
    rc = alloc_and_zero_mva(h, H264_VLD_WRAP_BUF_SIZE, false, false, &h->vld_wrap_buf);
    if (rc != 0) {
        goto fail;
    }

    h->mv_buf_size = want_mv;
    h->bufs_allocated = true;
    return 0;

fail:
    free_working_buffers(h);
    return rc;
}

static int ensure_mv_buf(struct vdec_h264_ctx *h, uint32_t slot) {
    if (slot >= VDEC_H264_MAX_DPB_SLOTS || h->mv_buf_size == 0U) {
        return -EINVAL;
    }
    if (h->mv_buf[slot].iova != 0ULL) {
        return 0;
    }
    return alloc_and_zero_mva(h, h->mv_buf_size, false, false, &h->mv_buf[slot]);
}

static int ensure_bs_scratch(struct vdec_h264_ctx *h, uint32_t min_bytes) {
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

static int ensure_bs_stage(struct vdec_h264_ctx *h, uint32_t min_bytes) {
    uint32_t need;

    if (min_bytes == 0U || min_bytes > UINT32_MAX - 4095U) {
        return -ENOMEM;
    }
    need = align_up(min_bytes, 4096U);
    if (need < H264_BS_STAGE_INIT_SIZE) {
        need = H264_BS_STAGE_INIT_SIZE;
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

static uint32_t hw_bs_bits(const struct vdec_hw_ops *ops, uint32_t n) {
    uint32_t word;

    if (n == 0U) {
        return 0U;
    }
    if (n > 32U) {
        n = 32U;
    }
    word = vdec_hw_reg_read(ops, H264_REG_AVCVLD_BS_PEEK);
    (void)vdec_hw_reg_read(ops, VDEC_AVCVLD_OFF + n * 4U);
    return (n == 32U) ? word : (word >> (32U - n));
}

static uint32_t hw_bs_flag(const struct vdec_hw_ops *ops) {
    uint32_t word = vdec_hw_reg_read(ops, H264_REG_AVCVLD_BS_PEEK);
    (void)vdec_hw_reg_read(ops, H264_REG_AVCVLD_BS_SHIFT1);
    return word >> 31;
}

static uint32_t hw_bs_ue(const struct vdec_hw_ops *ops) {
    return vdec_hw_reg_read(ops, H264_REG_AVCVLD_UE);
}

static int32_t hw_bs_se(const struct vdec_hw_ops *ops) {
    return (int32_t)vdec_hw_reg_read(ops, H264_REG_AVCVLD_SE);
}

static int hw_init_barrel_shifter(struct vdec_h264_ctx *h,
                                  uint64_t bs_iova,
                                  uint32_t start_off,
                                  uint32_t total_len,
                                  bool do_reset_on_retry) {
    const struct vdec_hw_ops *ops = &h->hw;
    uint32_t fifo_sa = (uint32_t)(bs_iova + start_off);
    uint32_t fifo_ea = (uint32_t)(bs_iova + total_len + H264_BS_TAIL_PAD);

    for (uint32_t attempt = 0U; attempt < 5U; attempt++) {
        uint32_t vld_ctl;
        uint32_t vldtop_ctl;
        uint32_t wptr;
        bool fetch_ok = false;

        if (attempt > 0U && do_reset_on_retry) {
            vdec_hw_reset_h264_core(ops);
        }

        vdec_hw_reg_write(ops, VDEC_REG_VLD_CFG, 0x40000U);
        vdec_hw_reg_write(ops, H264_REG_AVCVLD_CTL, 0x6600E007U);

        vldtop_ctl = vdec_hw_reg_read(ops, VDEC_REG_VLDTOP_CTL);
        vdec_hw_reg_write(ops, VDEC_REG_VLDTOP_CTL, vldtop_ctl | 1U);
        vdec_hw_reg_write(ops, H264_REG_MC_MODE, 0x6U);

        vdec_hw_reg_write(ops, VDEC_REG_VLD_BSA, fifo_sa >> 6);
        vdec_hw_reg_write(ops, VDEC_REG_VLD_BEA, fifo_ea >> 6);

        vld_ctl = vdec_hw_reg_read(ops, VDEC_REG_VLD_MISC_CTL);
        vdec_hw_reg_write(ops, VDEC_REG_VLD_MISC_CTL, vld_ctl | 0x10000000U);
        vdec_hw_reg_write(ops, VDEC_REG_VLDTOP_PRED_ADDR, (uint32_t)h->pred_buf.iova);

        vdec_hw_reg_write(ops, H264_REG_AVCVLD_BS_RST, 1U);
        vdec_hw_reg_write(ops, H264_REG_AVCVLD_BS_RST, 0U);
        (void)vdec_hw_wait_vld_sram(ops, 50000U);

        wptr = vdec_hw_reg_read(ops, VDEC_REG_VLD_WPTR);
        vdec_hw_reg_write(ops, VDEC_REG_VLD_WPTR, wptr | 1U);
        vdec_hw_reg_write(ops, VDEC_REG_VLD_RPTR, fifo_sa);
        vdec_hw_reg_write(ops, VDEC_REG_VLD_RPTR, fifo_sa);
        vdec_hw_reg_write(ops, VDEC_REG_VLD_WPTR, fifo_ea);

        vdec_hw_reg_write(ops, H264_REG_AVCVLD_BS_RST, 1U);
        vdec_hw_reg_write(ops, VDEC_REG_VLD_RESET, 0x100U);
        vdec_hw_reg_write(ops, VDEC_REG_VLD_RESET, 0U);
        vdec_hw_reg_write(ops, VDEC_REG_VLD_SHIFT_CFG, 0U);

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
        vdec_hw_reg_write(ops, H264_REG_AVCVLD_BS_RST, 0U);

        for (uint32_t b = 0U; b < (fifo_sa & 0xFU); b++) {
            (void)vdec_hw_reg_read(ops, H264_REG_AVCVLD_BS_SHIFT8);
        }
        (void)vdec_hw_reg_read(ops, H264_REG_AVCVLD_BS_PEEK);
        return 0;
    }

    return -EIO;
}

static int hw_get_start_code(const struct vdec_hw_ops *ops, uint8_t *out_nal_hdr) {
    uint32_t word = vdec_hw_reg_read(ops, H264_REG_AVCVLD_BS_PEEK);
    uint32_t ctl = vdec_hw_reg_read(ops, H264_REG_AVCVLD_CTL);

    if ((word & 0xFFFFFF00U) != 0x00000100U || (ctl & 0x80000000U) != 0U) {
        bool done = false;
        vdec_hw_reg_write(ops, H264_REG_AVCVLD_SC_FIND, 1U);
        for (uint32_t i = 0U; i < 0x100000U; i++) {
            if ((vdec_hw_reg_read(ops, H264_REG_AVCVLD_SC_FIND) & 1U) == 0U) {
                done = true;
                break;
            }
        }
        if (!done) {
            if ((vdec_hw_reg_read(ops, H264_REG_AVCVLD_SC_STAT) & (1U << 11)) == 0U) {
                return -ENOENT;
            }
        }
        word = vdec_hw_reg_read(ops, H264_REG_AVCVLD_BS_PEEK);
    }

    (void)vdec_hw_reg_read(ops, H264_REG_AVCVLD_BS_SHIFT32);
    if (out_nal_hdr) {
        *out_nal_hdr = (uint8_t)(word & 0xFFU);
    }
    return 0;
}

static void hw_write_scaling_lists(const struct vdec_hw_ops *ops,
                                   const uint8_t list4[6][16],
                                   const uint8_t list8[2][64]) {
    for (uint32_t idx = 0U; idx < 6U; idx++) {
        uint32_t addr = idx * 16U;
        for (uint32_t j = 0U; j < 16U; j += 4U) {
            uint32_t w = ((uint32_t)list4[idx][j] << 24) |
                         ((uint32_t)list4[idx][j + 1U] << 16) |
                         ((uint32_t)list4[idx][j + 2U] << 8) |
                         (uint32_t)list4[idx][j + 3U];
            vdec_hw_reg_write(ops, VDEC_REG_VLD_SCALE_ADDR, addr | 0x200U);
            vdec_hw_reg_write(ops, VDEC_REG_VLD_SCALE_DATA, w);
            vdec_hw_reg_write(ops, VDEC_REG_VLD_SCALE_ADDR, addr | 0x100U);
            addr += 4U;
        }
    }
    for (uint32_t idx = 0U; idx < 2U; idx++) {
        uint32_t addr = (idx == 0U) ? 0x60U : 0xA0U;
        for (uint32_t j = 0U; j < 64U; j += 4U) {
            uint32_t w = ((uint32_t)list8[idx][j] << 24) |
                         ((uint32_t)list8[idx][j + 1U] << 16) |
                         ((uint32_t)list8[idx][j + 2U] << 8) |
                         (uint32_t)list8[idx][j + 3U];
            vdec_hw_reg_write(ops, VDEC_REG_VLD_SCALE_ADDR, addr | 0x200U);
            vdec_hw_reg_write(ops, VDEC_REG_VLD_SCALE_DATA, w);
            vdec_hw_reg_write(ops, VDEC_REG_VLD_SCALE_ADDR, addr | 0x100U);
            addr += 4U;
        }
    }
}

static void hw_set_sps_pps_shdr1(const struct vdec_hw_ops *ops,
                                 const struct vdec_h264_sps *sps,
                                 const struct vdec_h264_pps *pps,
                                 const struct vdec_h264_slice_hdr *sh) {
    uint8_t sl4[6][16];
    uint8_t sl8[2][64];
    uint8_t sl_present[8];
    uint8_t matrix_en = 0U;
    uint32_t sps_reg;
    uint32_t pps0_reg;
    uint32_t pps1_reg;
    uint32_t first_mb_reg;
    uint32_t shdr1_reg;

    vdec_h264_resolve_scaling_lists(sps, pps, sl4, sl8, sl_present, &matrix_en);
    if (matrix_en) {
        hw_write_scaling_lists(ops, sl4, sl8);
    }

    sps_reg = ((uint32_t)sps->chroma_format_idc & 3U) |
              (((uint32_t)sps->log2_max_frame_num_minus4 & 0xFU) << 2) |
              (((uint32_t)sps->pic_order_cnt_type & 3U) << 6) |
              (((uint32_t)sps->log2_max_pic_order_cnt_lsb_minus4 & 0xFU) << 8) |
              (((uint32_t)sps->delta_pic_order_always_zero_flag & 1U) << 12) |
              (((uint32_t)sps->max_num_ref_frames & 0x1FU) << 13) |
              (((uint32_t)sps->frame_mbs_only_flag & 1U) << 18) |
              (((uint32_t)sps->mb_adaptive_frame_field_flag & 1U) << 19) |
              (((uint32_t)sps->direct_8x8_inference_flag & 1U) << 20) |
              0x200000U;
    vdec_hw_reg_write(ops, H264_REG_AVCVLD_SPS, sps_reg);

    vdec_hw_reg_write(ops, VDEC_REG_VLDTOP_PIC_MB,
                      (sps->pic_width_in_mbs_minus1 & 0xFFFFU) |
                      ((sps->pic_height_in_map_units_minus1 & 0xFFFFU) << 16));
    vdec_hw_reg_write(ops, VDEC_REG_VLDTOP_BITDEPTH,
                      ((uint32_t)sps->bit_depth_luma_minus8 & 0xFU) |
                      (((uint32_t)sps->bit_depth_chroma_minus8 & 0xFU) << 4));

    pps0_reg = ((uint32_t)pps->entropy_coding_mode_flag & 1U) |
               (((uint32_t)pps->bottom_field_pic_order_in_frame_present_flag & 1U) << 1) |
               (((uint32_t)pps->weighted_pred_flag & 1U) << 2) |
               (((uint32_t)pps->weighted_bipred_idc & 3U) << 3) |
               (((uint32_t)(int32_t)pps->pic_init_qp_minus26 & 0x3FU) << 5) |
               (((uint32_t)(int32_t)pps->chroma_qp_index_offset & 0x1FU) << 11) |
               (((uint32_t)pps->deblocking_filter_control_present_flag & 1U) << 16) |
               (((uint32_t)pps->constrained_intra_pred_flag & 1U) << 17) |
               (((uint32_t)pps->transform_8x8_mode_flag & 1U) << 18) |
               (((uint32_t)(int32_t)pps->second_chroma_qp_index_offset & 0x1FU) << 19);
    vdec_hw_reg_write(ops, H264_REG_AVCVLD_PPS0, pps0_reg);

    pps1_reg = ((uint32_t)pps->num_ref_idx_l0_default_active_minus1 & 0x1FU) |
               (((uint32_t)pps->num_ref_idx_l1_default_active_minus1 & 0x1FU) << 5) |
               (((uint32_t)matrix_en & 0xFFU) << 18);
    for (uint32_t i = 0U; i < 8U; i++) {
        pps1_reg |= ((uint32_t)(sl_present[i] & 1U) << (10U + i));
    }
    vdec_hw_reg_write(ops, H264_REG_AVCVLD_PPS1, pps1_reg);

    first_mb_reg = vdec_hw_reg_read(ops, H264_REG_AVCVLD_FIRST_MB);
    first_mb_reg = (first_mb_reg & 0xFFFE0000U) | (sh->first_mb_in_slice & 0x1FFFU);
    vdec_hw_reg_write(ops, H264_REG_AVCVLD_FIRST_MB, first_mb_reg);

    shdr1_reg = vdec_hw_reg_read(ops, H264_REG_AVCVLD_SHDR1);
    shdr1_reg = (shdr1_reg & 0x1FFFU) |
                (((uint32_t)sh->slice_type_raw & 0xFU) << 13) |
                (((uint32_t)sh->field_pic_flag & 1U) << 17) |
                (((uint32_t)sh->bottom_field_flag & 1U) << 18) |
                (((uint32_t)sh->direct_spatial_mv_pred_flag & 1U) << 19) |
                (((uint32_t)sh->num_ref_idx_l0_active_minus1 & 0x1FU) << 20) |
                (((uint32_t)sh->num_ref_idx_l1_active_minus1 & 0x1FU) << 25);
    vdec_hw_reg_write(ops, H264_REG_AVCVLD_SHDR1, shdr1_reg);
}

static void hw_set_ref_lists(struct vdec_h264_ctx *h,
                             const struct vdec_h264_sps *sps,
                             const struct vdec_h264_slice_hdr *sh,
                             const struct vdec_h264_ref_lists *refs,
                             int32_t top_poc,
                             int32_t bot_poc,
                             int32_t frame_poc,
                             uint64_t cur_y_dma,
                             uint64_t cur_c_dma,
                             uint64_t cur_mv_iova) {
    const struct vdec_hw_ops *ops = &h->hw;
    uint32_t max_fn = 1U << (sps->log2_max_frame_num_minus4 + 4U);
    uint32_t mv_step = sps->direct_8x8_inference_flag ? 2U : 4U;

    vdec_hw_reg_write(ops, H264_REG_AVCMV_CUR_TPOC, (uint32_t)top_poc & 0x3FFFFU);
    vdec_hw_reg_write(ops, H264_REG_AVCMV_CUR_BPOC, (uint32_t)bot_poc & 0x3FFFFU);
    vdec_hw_reg_write(ops, H264_REG_AVCMV_CUR_FPOC, (uint32_t)frame_poc & 0x3FFFFU);

    vdec_hw_reg_write(ops, H264_REG_MC_PREF_EXT, 0U);
    vdec_hw_reg_write(ops, H264_REG_AVCVLD_INIT_REF, 1U);
    for (uint32_t i = 0U; i < 4096U; i++) {
        if ((vdec_hw_reg_read(ops, H264_REG_AVCVLD_INIT_REF) & 1U) == 0U) {
            break;
        }
    }
    vdec_hw_reg_write(ops, H264_REG_AVCVLD_MAX_FN, max_fn);
    vdec_hw_reg_write(ops, H264_REG_AVCVLD_CUR_FN, sh->frame_num);

    for (uint32_t i = 0U; i < 32U; i++) {
        vdec_hw_reg_write(ops, H264_REG_MC_PREF_Y_BASE + i * 4U, (uint32_t)cur_y_dma);
        vdec_hw_reg_write(ops, H264_REG_MC_PREF_C_BASE + i * 4U, (uint32_t)cur_c_dma);
        vdec_hw_reg_write(ops, H264_REG_AVCMV_PREF_BASE + i * 4U, 0U);
        vdec_hw_reg_write(ops, H264_REG_AVCMV_B1MV_BASE + i * 4U, (uint32_t)cur_mv_iova >> 4);
    }

    for (uint32_t i = 0U; i < refs->p_l0_cnt && i < 16U; i++) {
        const struct vdec_h264_ref_entry *e = &refs->p_l0[i];
        uint32_t lt_vld = e->is_long_term ? (1U << 19) : 0U;
        uint32_t lt_mv = e->is_long_term ? (1U << 20) : 0U;

        vdec_hw_reg_write(ops, H264_REG_MC_PREF_Y_BASE + i * 4U, (uint32_t)e->y_dma);
        vdec_hw_reg_write(ops, H264_REG_MC_PREF_C_BASE + i * 4U, (uint32_t)e->c_dma);
        vdec_hw_reg_write(ops, H264_REG_AVCVLD_PREF_PICNUM + i * 4U,
                          (e->pic_num & 0x7FFFFU) | lt_vld);
        vdec_hw_reg_write(ops, H264_REG_AVCMV_PREF_BASE + i * 8U,
                          ((e->dpb_idx & 0x1FU) << 23) | lt_mv);
        vdec_hw_reg_write(ops, H264_REG_AVCMV_PREF_BASE + i * 8U + 4U,
                          ((e->dpb_idx & 0x1FU) << 23) | (1U << 22) | lt_mv);
    }

    if (sh->slice_type == 1U) {
        vdec_hw_reg_write(ops, H264_REG_MC_B0REF_EXT, 0U);
        vdec_hw_reg_write(ops, H264_REG_MC_B1REF_EXT, 0U);

        if (sps->direct_8x8_inference_flag) {
            uint32_t cfg = vdec_hw_reg_read(ops, H264_REG_AVCMV_CFG);
            vdec_hw_reg_write(ops, H264_REG_AVCMV_CFG, cfg | 0x20U);
        }

        for (uint32_t i = 0U; i < 32U; i++) {
            vdec_hw_reg_write(ops, H264_REG_MC_B0REF_Y_BASE + i * 4U, (uint32_t)cur_y_dma);
            vdec_hw_reg_write(ops, H264_REG_MC_B1REF_Y_BASE + i * 4U, (uint32_t)cur_y_dma);
            vdec_hw_reg_write(ops, H264_REG_MC_B0REF_C_BASE + i * 4U, (uint32_t)cur_c_dma);
            vdec_hw_reg_write(ops, H264_REG_MC_B1REF_C_BASE + i * 4U, (uint32_t)cur_c_dma);
            vdec_hw_reg_write(ops, H264_REG_AVCMV_B0REF_BASE + i * 4U, 0U);
            vdec_hw_reg_write(ops, H264_REG_AVCMV_B1REF_BASE + i * 4U, 0U);
        }

        for (uint32_t i = 0U; i < refs->b_l0_cnt && i < 16U; i++) {
            const struct vdec_h264_ref_entry *e = &refs->b_l0[i];
            uint32_t lt_vld = e->is_long_term ? (1U << 19) : 0U;
            uint32_t lt_mv = e->is_long_term ? (1U << 20) : 0U;

            vdec_hw_reg_write(ops, H264_REG_MC_B0REF_Y_BASE + i * 4U, (uint32_t)e->y_dma);
            vdec_hw_reg_write(ops, H264_REG_MC_B0REF_C_BASE + i * 4U, (uint32_t)e->c_dma);
            vdec_hw_reg_write(ops, H264_REG_AVCVLD_B0REF_PICNUM + i * 4U,
                              (e->pic_num & 0x7FFFFU) | lt_vld);
            vdec_hw_reg_write(ops, H264_REG_AVCMV_B0REF_BASE + i * 8U,
                              ((uint32_t)e->top_poc & 0x3FFFFU) |
                              ((e->dpb_idx & 0x1FU) << 23) | lt_mv);
            vdec_hw_reg_write(ops, H264_REG_AVCMV_B0REF_BASE + i * 8U + 4U,
                              ((uint32_t)e->bot_poc & 0x3FFFFU) |
                              ((e->dpb_idx & 0x1FU) << 23) | (1U << 22) | lt_mv);
        }

        for (uint32_t i = 0U; i < refs->b_l1_cnt && i < 16U; i++) {
            const struct vdec_h264_ref_entry *e = &refs->b_l1[i];
            uint32_t lt_vld = e->is_long_term ? (1U << 19) : 0U;
            uint32_t lt_mv = e->is_long_term ? (1U << 20) : 0U;
            uint64_t ref_mv = (e->mv_idx < VDEC_H264_MAX_DPB_SLOTS && h->mv_buf[e->mv_idx].iova) ?
                              h->mv_buf[e->mv_idx].iova : cur_mv_iova;
            uint32_t mv_addr = (uint32_t)ref_mv >> 4;

            vdec_hw_reg_write(ops, H264_REG_MC_B1REF_Y_BASE + i * 4U, (uint32_t)e->y_dma);
            vdec_hw_reg_write(ops, H264_REG_MC_B1REF_C_BASE + i * 4U, (uint32_t)e->c_dma);
            vdec_hw_reg_write(ops, H264_REG_AVCVLD_B1REF_PICNUM + i * 4U,
                              (e->pic_num & 0x7FFFFU) | lt_vld);
            vdec_hw_reg_write(ops, H264_REG_AVCMV_B1REF_BASE + i * 8U,
                              ((uint32_t)e->top_poc & 0x3FFFFU) |
                              ((e->dpb_idx & 0x1FU) << 23) | lt_mv);
            vdec_hw_reg_write(ops, H264_REG_AVCMV_B1REF_BASE + i * 8U + 4U,
                              ((uint32_t)e->bot_poc & 0x3FFFFU) |
                              ((e->dpb_idx & 0x1FU) << 23) | (1U << 22) | lt_mv);
            vdec_hw_reg_write(ops, H264_REG_AVCMV_B1MV_BASE + i * 8U, mv_addr);
            vdec_hw_reg_write(ops, H264_REG_AVCMV_B1MV_BASE + i * 8U + 4U, mv_addr + mv_step);
        }
    }
}

static int hw_step_slice_header_pre(const struct vdec_hw_ops *ops,
                                    const struct vdec_h264_sps *sps,
                                    const struct vdec_h264_pps *pps,
                                    const struct vdec_h264_slice_hdr *sh) {
    uint32_t first_mb = hw_bs_ue(ops);
    uint32_t slice_type_raw = hw_bs_ue(ops);
    uint32_t pps_id = hw_bs_ue(ops);

    (void)first_mb;
    (void)slice_type_raw;
    (void)pps_id;

    if (sps->separate_colour_plane_flag) {
        (void)hw_bs_bits(ops, 2U);
    }

    (void)hw_bs_bits(ops, (uint32_t)sps->log2_max_frame_num_minus4 + 4U);
    if (!sps->frame_mbs_only_flag) {
        uint32_t fpf = hw_bs_flag(ops);
        if (fpf) {
            (void)hw_bs_flag(ops);
        }
    }

    if (sh->is_idr) {
        (void)hw_bs_ue(ops);
    }

    if (sps->pic_order_cnt_type == 0U) {
        (void)hw_bs_bits(ops, (uint32_t)sps->log2_max_pic_order_cnt_lsb_minus4 + 4U);
        if (pps->bottom_field_pic_order_in_frame_present_flag && !sh->field_pic_flag) {
            (void)hw_bs_se(ops);
        }
    } else if (sps->pic_order_cnt_type == 1U && !sps->delta_pic_order_always_zero_flag) {
        (void)hw_bs_se(ops);
        if (pps->bottom_field_pic_order_in_frame_present_flag && !sh->field_pic_flag) {
            (void)hw_bs_se(ops);
        }
    }

    if (pps->redundant_pic_cnt_present_flag) {
        (void)hw_bs_ue(ops);
    }

    if (sh->slice_type == 1U) {
        (void)hw_bs_flag(ops);
    }

    if (sh->slice_type == 0U || sh->slice_type == 3U || sh->slice_type == 1U) {
        uint32_t ov = hw_bs_flag(ops);
        if (ov) {
            (void)hw_bs_ue(ops);
            if (sh->slice_type == 1U) {
                (void)hw_bs_ue(ops);
            }
        }
    }
    return 0;
}

static int hw_step_slice_header_post(const struct vdec_hw_ops *ops,
                                     const struct vdec_h264_pps *pps,
                                     const struct vdec_h264_slice_hdr *sh) {
    if (sh->slice_type != 2U && sh->slice_type != 4U) {
        bool ok = false;
        vdec_hw_reg_write(ops, H264_REG_AVCVLD_REORDER, 1U);
        for (uint32_t i = 0U; i < 100000U; i++) {
            if (vdec_hw_reg_read(ops, H264_REG_AVCVLD_REORDER) != 0U) {
                ok = true;
                break;
            }
        }
        if (!ok) {
            return -ETIMEDOUT;
        }
    }

    if ((pps->weighted_pred_flag && (sh->slice_type == 0U || sh->slice_type == 3U)) ||
        (pps->weighted_bipred_idc == 1U && sh->slice_type == 1U)) {
        uint32_t saved = vdec_hw_reg_read(ops, VDEC_REG_MISC_WP_SAVED);
        bool ok = false;
        vdec_hw_reg_write(ops, H264_REG_AVCVLD_PRED_WEIGHT, 1U);
        for (uint32_t i = 0U; i < 100000U; i++) {
            if (vdec_hw_reg_read(ops, H264_REG_AVCVLD_PRED_WEIGHT) != 0U) {
                ok = true;
                break;
            }
        }
        vdec_hw_reg_write(ops, H264_REG_AVCVLD_WP_RESTORE, saved & ~1U);
        if (!ok) {
            return -ETIMEDOUT;
        }
    }

    if (sh->nal_ref_idc != 0U) {
        if (sh->is_idr) {
            (void)hw_bs_flag(ops);
            (void)hw_bs_flag(ops);
        } else {
            uint32_t adaptive = hw_bs_flag(ops);
            if (adaptive) {
                for (uint32_t iter = 0U; iter < 64U; iter++) {
                    uint32_t op = hw_bs_ue(ops);
                    if (op == 0U) {
                        break;
                    }
                    if (op == 1U || op == 2U || op == 4U || op == 6U) {
                        (void)hw_bs_ue(ops);
                    } else if (op == 3U) {
                        (void)hw_bs_ue(ops);
                        (void)hw_bs_ue(ops);
                    } else if (op > 6U) {
                        return -EINVAL;
                    }
                }
            }
        }
    }

    if (pps->entropy_coding_mode_flag && sh->slice_type != 2U && sh->slice_type != 4U) {
        (void)hw_bs_ue(ops);
    }

    (void)hw_bs_se(ops);

    if (sh->slice_type == 3U || sh->slice_type == 4U) {
        if (sh->slice_type == 3U) {
            (void)hw_bs_flag(ops);
        }
        (void)hw_bs_se(ops);
    }

    if (pps->deblocking_filter_control_present_flag) {
        uint32_t idc = hw_bs_ue(ops);
        if (idc != 1U) {
            (void)hw_bs_se(ops);
            (void)hw_bs_se(ops);
        }
    }

    return 0;
}

static int hw_dec_start_and_wait(struct vdec_h264_ctx *h,
                                 const struct vdec_h264_sps *sps,
                                 const struct vdec_h264_pps *pps,
                                 const struct vdec_h264_slice_hdr *sh,
                                 uint64_t y_dma,
                                 uint64_t c_dma,
                                 uint64_t cur_mv_iova,
                                 uint32_t *out_err,
                                 uint32_t *out_complete) {
    const struct vdec_hw_ops *ops = &h->hw;
    uint32_t buf_w = h->cfg_buf_w;
    uint32_t buf_h = h->cfg_buf_h;
    uint32_t coded_w = (sps->pic_width_in_mbs_minus1 + 1U) * 16U;
    uint32_t coded_h = (sps->pic_height_in_map_units_minus1 + 1U) * 16U;
    uint32_t coded_mb_w = sps->pic_width_in_mbs_minus1 + 1U;
    uint32_t coded_mb_h = sps->pic_height_in_map_units_minus1 + 1U;
    uint32_t stride_mb_w = (buf_w + 15U) >> 4;
    uint32_t y_size = buf_w * buf_h;
    uint32_t y_low = (uint32_t)y_dma;
    uint32_t c_low = (uint32_t)c_dma;
    uint32_t c_stride_off = (c_dma >= y_dma && (c_dma - y_dma) <= 0xFFFFFFFFULL) ?
                            (uint32_t)(c_dma - y_dma) : y_size;
    uint32_t fb_min = (y_low < c_low) ? y_low : c_low;
    uint32_t y_end = y_low + y_size;
    uint32_t c_end = c_low + (y_size >> 1);
    uint32_t fb_max = (y_end > c_end) ? y_end : c_end;
    uint32_t mv_min = (uint32_t)cur_mv_iova;
    uint32_t mv_max = mv_min;
    uint32_t shdr2;
    uint32_t total_mbs;
    int32_t isr_status = 0;
    int rc;

    for (uint32_t i = 0U; i < VDEC_H264_MAX_DPB_SLOTS; i++) {
        if (h->mv_buf[i].iova == 0ULL) {
            continue;
        }
        uint32_t a = (uint32_t)h->mv_buf[i].iova;
        if (a < mv_min) {
            mv_min = a;
        }
        if (a > mv_max) {
            mv_max = a;
        }
    }

    if (sps->direct_8x8_inference_flag) {
        uint32_t cfg = vdec_hw_reg_read(ops, H264_REG_AVCMV_CFG);
        vdec_hw_reg_write(ops, H264_REG_AVCMV_CFG, cfg | 0x20U);
    }

    vdec_hw_reg_write(ops, VDEC_REG_MISC_MODE, 0x3U);
    vdec_hw_reg_write(ops, H264_REG_MC_CODEC_SEL, 0x4U);
    vdec_hw_reg_write(ops, VDEC_REG_VLDTOP_CRC_MASK, 0xFFFFFFFFU);
    vdec_hw_reg_write(ops, H264_REG_MC_PIC_W, coded_w);
    vdec_hw_reg_write(ops, H264_REG_MC_PIC_H, coded_h);
    vdec_hw_reg_write(ops, VDEC_REG_MISC_MODE, 0x10U);
    vdec_hw_reg_write(ops, VDEC_REG_VLDTOP_PIC_WH, coded_w | (coded_h << 16));

    vdec_hw_reg_write(ops, H264_REG_AVCVLD_ERR_MASK1, 0x7FFFBCB7U);
    vdec_hw_reg_write(ops, H264_REG_AVCVLD_ERR_MASK0, 0x7FFFBCB7U);

    vdec_hw_reg_write(ops, H264_REG_MC_PP_EN, 1U);
    vdec_hw_reg_write(ops, H264_REG_MC_OUT_Y, y_low >> 9);
    vdec_hw_reg_write(ops, H264_REG_MC_OUT_C, c_low >> 8);
    vdec_hw_reg_write(ops, H264_REG_MC_PP_CFG1, 1U);
    vdec_hw_reg_write(ops, H264_REG_MC_PP_CFG0, 3U);
    vdec_hw_reg_write(ops, H264_REG_MC_MB_X_MAX, coded_mb_w - 1U);
    vdec_hw_reg_write(ops, H264_REG_MC_MB_Y_MAX, coded_mb_h - 1U);
    vdec_hw_reg_write(ops, H264_REG_MC_OUT_PITCH, stride_mb_w);

    vdec_hw_reg_write(ops, H264_REG_MC_DRAM_MAX, fb_max >> 4);
    vdec_hw_reg_write(ops, H264_REG_MC_DRAM_MIN, fb_min >> 4);
    vdec_hw_reg_write(ops, H264_REG_MC_DRAM_EN, 1U);

    vdec_hw_reg_write(ops, H264_REG_MC_CFG_5E4, 0x20000U);
    vdec_hw_reg_write(ops, H264_REG_MC_CUR_Y, y_low);
    vdec_hw_reg_write(ops, H264_REG_MC_Y_SIZE, c_stride_off);
    vdec_hw_reg_write(ops, H264_REG_MC_STRIDE_MB, stride_mb_w);

    vdec_hw_reg_write(ops, H264_REG_AVCVLD_SC_STAT, 0xF900A03BU);
    vdec_hw_reg_write(ops, H264_REG_AVCVLD_CFG_2D0, 0x08009101U);
    vdec_hw_reg_write(ops, H264_REG_AVCVLD_CFG_2B4, 0xFFFFFFFFU);
    vdec_hw_reg_write(ops, H264_REG_AVCVLD_CFG_2B8, 0xFFFFFFFFU);

    vdec_hw_reg_write(ops, H264_REG_AVCMV_CUR_MV, (uint32_t)cur_mv_iova >> 4);

    shdr2 = ((uint32_t)sh->slice_qp_delta & 0x7FU) |
            (((uint32_t)sh->disable_deblocking_filter_idc & 3U) << 7) |
            (((uint32_t)sh->slice_alpha_c0_offset_div2 & 0xFU) << 9) |
            (((uint32_t)sh->slice_beta_offset_div2 & 0xFU) << 13) |
            (((uint32_t)sh->nal_ref_idc & 3U) << 17) |
            ((sh->is_idr ? 1U : 0U) << 19) |
            (((uint32_t)sh->cabac_init_idc & 3U) << 20);
    vdec_hw_reg_write(ops, H264_REG_AVCVLD_SHDR2, shdr2);

    if (pps->entropy_coding_mode_flag) {
        bool cabac_ok = false;
        vdec_hw_reg_write(ops, H264_REG_AVCVLD_CABAC_INIT, 1U);
        for (uint32_t i = 0U; i < 100000U; i++) {
            if ((vdec_hw_reg_read(ops, H264_REG_AVCVLD_CABAC_STAT) & 0x02000000U) == 0U) {
                cabac_ok = true;
                break;
            }
        }
        if (!cabac_ok) {
            return -ETIMEDOUT;
        }
    }

    vdec_hw_reg_write(ops, H264_REG_MC_CFG_5E4,
                      vdec_hw_reg_read(ops, H264_REG_MC_CFG_5E4) | 0x1000U);
    vdec_hw_reg_write(ops, H264_REG_MC_CFG_920,
                      vdec_hw_reg_read(ops, H264_REG_MC_CFG_920) | 0x01000000U);
    vdec_hw_reg_write(ops, H264_REG_MC_FIELD_CFG,
                      (vdec_hw_reg_read(ops, H264_REG_MC_FIELD_CFG) & ~7U) | 3U);

    total_mbs = (sps->pic_width_in_mbs_minus1 + 1U) *
                (sps->pic_height_in_map_units_minus1 + 1U);
    vdec_hw_reg_write(ops, VDEC_REG_VLDTOP_TOTAL_MB, total_mbs);
    vdec_hw_reg_write(ops, VDEC_REG_VLDTOP_ERR_MASK, 0xFFFFFFFFU);

    vdec_hw_reg_write(ops, H264_REG_MC_VLD_WRAP, (uint32_t)h->vld_wrap_buf.iova);
    vdec_hw_reg_write(ops, H264_REG_MC_PP_WRAP, (uint32_t)h->pp_wrap_buf.iova);

    vdec_hw_reg_write(ops, H264_REG_AVCVLD_CFG_2D0, 0x08001201U);
    vdec_hw_reg_write(ops, H264_REG_AVCVLD_CFG_2D4, 0x00204008U);
    (void)vdec_hw_reg_read(ops, H264_REG_AVCVLD_BS_PEEK);

    vdec_hw_reg_write(ops, VDEC_REG_VLDTOP_TIMEOUT,
                      (vdec_hw_reg_read(ops, VDEC_REG_VLDTOP_TIMEOUT) & ~0x1FFFU) | 0x800U);

    if (y_size > 0x1FE000U) {
        vdec_hw_reg_write(ops, VDEC_REG_MISC_ULTRA_CFG, 0x001EFF10U);
        vdec_hw_reg_write(ops, H264_REG_PP_ULTRA,
                          vdec_hw_reg_read(ops, H264_REG_PP_ULTRA) | 0x1000U);
    }

    vdec_hw_reg_write(ops, VDEC_REG_MISC_DRAM_EN,
                      vdec_hw_reg_read(ops, VDEC_REG_MISC_DRAM_EN) | 1U);
    vdec_hw_reg_write(ops, VDEC_REG_MISC_FB_MIN, fb_min);
    vdec_hw_reg_write(ops, VDEC_REG_MISC_FB_MAX, fb_max);
    vdec_hw_reg_write(ops, VDEC_REG_MISC_MV_MIN, mv_min);
    vdec_hw_reg_write(ops, VDEC_REG_MISC_MV_MAX, mv_max + h->mv_buf_size);

    vdec_hw_reg_write(ops, H264_REG_AVCVLD_CTL, 0x6600E007U);
    vdec_hw_reg_write(ops, H264_REG_AVCVLD_DEC_START, 1U);

    if (!ops->wait_isr) {
        return -EINVAL;
    }
    rc = ops->wait_isr(ops->ctx, h->ap_inst_addr, h->ctx_id, MTK_VDEC_CORE, &isr_status);
    vdec_hw_post_isr_h264(ops);

    if (rc != 0 || isr_status != 0) {
        return (isr_status == -1) ? -ETIMEDOUT : -EIO;
    }

    (void)vdec_hw_reg_read(ops, H264_REG_AVCVLD_ERR_SYNC);
    if (out_err) {
        *out_err = vdec_hw_reg_read(ops, H264_REG_AVCVLD_ERR_MASK1) &
                   vdec_hw_reg_read(ops, H264_REG_AVCVLD_ERR_STAT);
    }
    if (out_complete) {
        *out_complete = (vdec_hw_reg_read(ops, H264_REG_AVCVLD_PIC_COMP) >> 31) & 1U;
    }
    return 0;
}

static void emit_dpb_outputs(struct vdec_vsi *vsi,
                             const struct vdec_h264_dpb_output *disp, uint32_t disp_cnt,
                             const struct vdec_h264_dpb_output *free_list, uint32_t free_cnt) {
    for (uint32_t i = 0U; i < disp_cnt; i++) {
        (void)vdec_ring_push_fb(&vsi->list_disp, disp[i].fb_va, disp[i].timestamp,
                                0U, disp[i].frame_type, disp[i].flags);
    }
    for (uint32_t i = 0U; i < free_cnt; i++) {
        (void)vdec_ring_push_fb(&vsi->list_free, free_list[i].fb_va, free_list[i].timestamp,
                                0U, free_list[i].frame_type, free_list[i].flags);
    }
}

static uint32_t compute_reorder_depth(const struct vdec_h264_ctx *h,
                                      const struct vdec_h264_sps *sps,
                                      uint32_t dpb_sz) {
    if (h->no_reorder || h->decode_mode == 5U) {
        return 0U;
    }
    if (sps->bitstream_restriction_flag) {
        return (sps->max_num_reorder_frames <= dpb_sz) ? sps->max_num_reorder_frames : dpb_sz;
    }
    if (sps->profile_idc == 66U || sps->profile_idc == 44U ||
        (sps->constraint_flags & 0x40U) != 0U ||
        (sps->profile_idc == 100U && (sps->constraint_flags & 0x0CU) == 0x0CU) ||
        sps->pic_order_cnt_type == 2U) {
        return 0U;
    }
    return dpb_sz;
}

static void populate_vsi_from_sps(struct vdec_h264_ctx *h,
                                  struct vdec_vsi *vsi,
                                  const struct vdec_h264_sps *sps) {
    uint32_t dpb_sz = 1U;
    uint32_t num_planes = h->capture_num_planes ? h->capture_num_planes :
                          (vsi->dec.fb_num_planes ? vsi->dec.fb_num_planes : 1U);

    vdec_h264_compute_stream_info(sps, h->capture_fourcc, num_planes,
                                  &vsi->pic, &vsi->crop, &dpb_sz,
                                  &vsi->color_desc, &vsi->time_per_frame);
    vsi->dec.dpb_sz = dpb_sz;
    vsi->dec.fb_num_planes = num_planes;
    vsi->input_driven = 0U;
    vsi->output_async = 0U;
    vsi->interlacing = sps->frame_mbs_only_flag ? 0U : 1U;
    vsi->codec_fmt = VCU_PIX_FMT_H264;

    h->cfg_pic_w = vsi->pic.pic_w;
    h->cfg_pic_h = vsi->pic.pic_h;
    h->cfg_buf_w = vsi->pic.buf_w;
    h->cfg_buf_h = vsi->pic.buf_h;
    h->cfg_dpb_sz = dpb_sz;
    h->cfg_bitdepth = vsi->pic.bitdepth;
    h->cfg_fourcc = vsi->pic.fourcc;
    h->cfg_crop = vsi->crop;
}

static int h264_init(void **out_priv, const struct vdec_hw_ops *hw_ops,
                     uint64_t ap_inst_addr, uint32_t ctx_id) {
    struct vdec_h264_ctx *h;

    if (!out_priv || !hw_ops) {
        return -EINVAL;
    }

    h = (struct vdec_h264_ctx *)calloc(1U, sizeof(*h));
    if (!h) {
        return -ENOMEM;
    }
    h->hw = *hw_ops;
    h->ap_inst_addr = ap_inst_addr;
    h->ctx_id = ctx_id;
    h->active_sps_id = -1;
    h->capture_fourcc = VCU_PIX_FMT_NV12;
    h->capture_num_planes = 1U;
    vdec_h264_dpb_init(&h->dpb, 4U, 0U);

    *out_priv = h;
    return 0;
}

static int h264_reset(void *priv, struct vdec_vsi *vsi, uint32_t drain_type) {
    struct vdec_h264_ctx *h = (struct vdec_h264_ctx *)priv;
    struct vdec_h264_dpb_output disp[VDEC_H264_MAX_DPB_SLOTS];
    struct vdec_h264_dpb_output free_list[VDEC_H264_MAX_DPB_SLOTS];
    uint32_t disp_cnt = 0U;
    uint32_t free_cnt = 0U;
    bool emit_disp;

    if (!h || !vsi) {
        return -EINVAL;
    }

    emit_disp = (drain_type == VDEC_DRAIN || drain_type == VDEC_DRAIN_EOS);
    vdec_h264_dpb_drain(&h->dpb, emit_disp,
                        disp, &disp_cnt, VDEC_H264_MAX_DPB_SLOTS,
                        free_list, &free_cnt, VDEC_H264_MAX_DPB_SLOTS);
    emit_dpb_outputs(vsi, disp, disp_cnt, free_list, free_cnt);
    h->got_key_frame = false;
    return 0;
}

static int h264_set_param(void *priv, struct vdec_vsi *vsi, uint32_t id,
                          const uint32_t data[10]) {
    struct vdec_h264_ctx *h = (struct vdec_h264_ctx *)priv;

    if (!h || !vsi) {
        return -EINVAL;
    }

    switch (id) {
    case SET_PARAM_DEC_PARAMS:
        h->decode_mode = vsi->dec_params.decode_mode;
        h->wait_key_frame = (vsi->dec_params.wait_key_frame != 0U);
        if (h->decode_mode == 5U) {
            h->no_reorder = true;
            h->dpb.max_num_reorder_frames = 0U;
        }
        return 0;
    case SET_PARAM_NO_REORDER:
        h->no_reorder = (data[0] != 0U);
        if (h->no_reorder) {
            h->dpb.max_num_reorder_frames = 0U;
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

static int h264_start(void *priv, struct vdec_vsi *vsi, const uint32_t data[6]) {
    struct vdec_h264_ctx *h = (struct vdec_h264_ctx *)priv;
    uint32_t bs_size;
    uint64_t bs_dma;
    uint64_t bs_va;
    uint64_t fb_va;
    const uint8_t *bs_cpu = NULL;
    struct vdec_h264_nal nals[VDEC_H264_MAX_NALS];
    uint32_t nal_cnt;
    uint32_t slice_idx[VDEC_H264_MAX_NALS];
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
        struct vdec_h264_dpb_output disp[VDEC_H264_MAX_DPB_SLOTS];
        struct vdec_h264_dpb_output free_list[VDEC_H264_MAX_DPB_SLOTS];
        uint32_t disp_cnt = 0U;
        uint32_t free_cnt = 0U;

        vdec_h264_dpb_drain(&h->dpb, true,
                            disp, &disp_cnt, VDEC_H264_MAX_DPB_SLOTS,
                            free_list, &free_cnt, VDEC_H264_MAX_DPB_SLOTS);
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
                    "h264 map_iova failed ctx=%u dma=0x%llx sz=%u",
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

    nal_cnt = vdec_h264_scan_nals(bs_buf, bs_size, nals, VDEC_H264_MAX_NALS);
    for (uint32_t i = 0U; i < nal_cnt; i++) {
        const uint8_t *nal_ptr = bs_buf + nals[i].nal_offset;
        size_t nal_len = nals[i].nal_size;

        if (nals[i].nal_unit_type == VDEC_H264_NAL_SPS) {
            struct vdec_h264_sps parsed;
            int prc = vdec_h264_parse_sps(nal_ptr, nal_len, &parsed);
            if (prc == 0) {
                h->sps[parsed.sps_id] = parsed;
                latest_sps_id = parsed.sps_id;
            } else if (prc == -ENOTSUP) {
                unsupported_sps = true;
            }
        } else if (nals[i].nal_unit_type == VDEC_H264_NAL_PPS) {
            struct vdec_h264_pps parsed;
            if (vdec_h264_parse_pps(nal_ptr, nal_len, h->sps, &parsed) == 0) {
                h->pps[parsed.pps_id] = parsed;
            }
        } else if (nals[i].nal_unit_type == VDEC_H264_NAL_SLICE ||
                   nals[i].nal_unit_type == VDEC_H264_NAL_IDR_SLICE) {
            slice_idx[slice_cnt++] = i;
        }
    }

    if (unsupported_sps) {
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
        int32_t use_sps = latest_sps_id;
        if (use_sps < 0 && slice_cnt > 0U) {
            struct vdec_h264_slice_hdr tmp_sh;
            const struct vdec_h264_nal *sn = &nals[slice_idx[0]];
            if (vdec_h264_parse_slice_header(bs_buf + sn->nal_offset, sn->nal_size,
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

        const struct vdec_h264_sps *use_sps_ptr = &h->sps[use_sps];
        uint32_t use_w = (use_sps_ptr->pic_width_in_mbs_minus1 + 1U) * 16U;
        uint32_t use_h = (use_sps_ptr->pic_height_in_map_units_minus1 + 1U) *
                         (2U - use_sps_ptr->frame_mbs_only_flag) * 16U;
        if (use_w < 64U || use_h < 64U || use_w > 2560U || use_h > 1440U) {
            vsi->dec.vdec_changed_info = VDEC_HW_NOT_SUPPORT;
            if (bs_va != 0ULL) {
                (void)vdec_ring_push_bs(&vsi->list_free_bs, bs_va);
            }
            if (fb_va != 0ULL) {
                (void)vdec_ring_push_fb(&vsi->list_free, fb_va, 0ULL, 0U, 0U, 0U);
            }
            return 0;
        }

        h->active_sps_id = use_sps;
        populate_vsi_from_sps(h, vsi, use_sps_ptr);
        vdec_h264_dpb_init(&h->dpb, h->cfg_dpb_sz,
                           compute_reorder_depth(h, use_sps_ptr, h->cfg_dpb_sz));
        h->header_parsed = true;
        vsi->dec.vdec_changed_info = VDEC_RES_CHANGE;
        return 0;
    }

    if (slice_cnt == 0U) {
        if (latest_sps_id >= 0) {
            const struct vdec_h264_sps *cand_sps = &h->sps[latest_sps_id];
            uint32_t cand_w = (cand_sps->pic_width_in_mbs_minus1 + 1U) * 16U;
            uint32_t cand_h = (cand_sps->pic_height_in_map_units_minus1 + 1U) *
                              (2U - cand_sps->frame_mbs_only_flag) * 16U;
            if (cand_w < 64U || cand_h < 64U || cand_w > 2560U || cand_h > 1440U) {
                vsi->dec.vdec_changed_info = VDEC_HW_NOT_SUPPORT;
                if (bs_va != 0ULL) {
                    (void)vdec_ring_push_bs(&vsi->list_free_bs, bs_va);
                }
                (void)vdec_ring_push_fb(&vsi->list_free, fb_va, 0ULL, 0U, 0U, 0U);
                return 0;
            }
            struct vdec_pic_info npic;
            struct vcu_v4l2_rect ncrop;
            uint32_t ndpb = 1U;
            vdec_h264_compute_stream_info(cand_sps, h->capture_fourcc,
                                          vsi->dec.fb_num_planes ? vsi->dec.fb_num_planes : 1U,
                                          &npic, &ncrop, &ndpb, NULL, NULL);
            if (npic.buf_w != h->cfg_buf_w || npic.buf_h != h->cfg_buf_h ||
                npic.pic_w != h->cfg_pic_w || npic.pic_h != h->cfg_pic_h ||
                npic.bitdepth != h->cfg_bitdepth || npic.fourcc != h->cfg_fourcc ||
                ndpb != h->cfg_dpb_sz) {
                struct vdec_h264_dpb_output disp[VDEC_H264_MAX_DPB_SLOTS];
                struct vdec_h264_dpb_output free_list[VDEC_H264_MAX_DPB_SLOTS];
                uint32_t disp_cnt = 0U;
                uint32_t free_cnt = 0U;
                vdec_h264_dpb_drain(&h->dpb, true,
                                    disp, &disp_cnt, VDEC_H264_MAX_DPB_SLOTS,
                                    free_list, &free_cnt, VDEC_H264_MAX_DPB_SLOTS);
                emit_dpb_outputs(vsi, disp, disp_cnt, free_list, free_cnt);
                h->active_sps_id = latest_sps_id;
                populate_vsi_from_sps(h, vsi, &h->sps[latest_sps_id]);
                vdec_h264_dpb_init(&h->dpb, h->cfg_dpb_sz,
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

    struct vdec_h264_slice_hdr first_sh;
    {
        const struct vdec_h264_nal *sn0 = &nals[slice_idx[0]];
        rc = vdec_h264_parse_slice_header(bs_buf + sn0->nal_offset, sn0->nal_size,
                                          h->sps, h->pps, &first_sh);
        if (rc != 0) {
            if (bs_va != 0ULL) {
                (void)vdec_ring_push_bs(&vsi->list_free_bs, bs_va);
            }
            (void)vdec_ring_push_fb(&vsi->list_free, fb_va, 0ULL, 0U, 0U, 0U);
            return 0;
        }
    }

    const struct vdec_h264_pps *first_pps = &h->pps[first_sh.pps_id];
    const struct vdec_h264_sps *active_sps = &h->sps[first_pps->sps_id];

    {
        uint32_t act_w = (active_sps->pic_width_in_mbs_minus1 + 1U) * 16U;
        uint32_t act_h = (active_sps->pic_height_in_map_units_minus1 + 1U) *
                         (2U - active_sps->frame_mbs_only_flag) * 16U;
        if (act_w < 64U || act_h < 64U || act_w > 2560U || act_h > 1440U) {
            vsi->dec.vdec_changed_info = VDEC_HW_NOT_SUPPORT;
            if (bs_va != 0ULL) {
                (void)vdec_ring_push_bs(&vsi->list_free_bs, bs_va);
            }
            (void)vdec_ring_push_fb(&vsi->list_free, fb_va, 0ULL, 0U, 0U, 0U);
            return 0;
        }
    }

    {
        struct vdec_pic_info npic;
        struct vcu_v4l2_rect ncrop;
        uint32_t ndpb = 1U;
        uint32_t num_planes = vsi->dec.fb_num_planes ? vsi->dec.fb_num_planes : h->capture_num_planes;

        vdec_h264_compute_stream_info(active_sps, h->capture_fourcc, num_planes,
                                      &npic, &ncrop, &ndpb, NULL, NULL);
        if (npic.buf_w != h->cfg_buf_w || npic.buf_h != h->cfg_buf_h ||
            npic.pic_w != h->cfg_pic_w || npic.pic_h != h->cfg_pic_h ||
            npic.bitdepth != h->cfg_bitdepth || npic.fourcc != h->cfg_fourcc ||
            ndpb != h->cfg_dpb_sz) {
            struct vdec_h264_dpb_output disp[VDEC_H264_MAX_DPB_SLOTS];
            struct vdec_h264_dpb_output free_list[VDEC_H264_MAX_DPB_SLOTS];
            uint32_t disp_cnt = 0U;
            uint32_t free_cnt = 0U;

            vdec_h264_dpb_drain(&h->dpb, true,
                                disp, &disp_cnt, VDEC_H264_MAX_DPB_SLOTS,
                                free_list, &free_cnt, VDEC_H264_MAX_DPB_SLOTS);
            emit_dpb_outputs(vsi, disp, disp_cnt, free_list, free_cnt);
            h->active_sps_id = active_sps->sps_id;
            populate_vsi_from_sps(h, vsi, active_sps);
            vdec_h264_dpb_init(&h->dpb, h->cfg_dpb_sz,
                               compute_reorder_depth(h, active_sps, h->cfg_dpb_sz));
            vsi->dec.vdec_changed_info = VDEC_RES_CHANGE;
            (void)vdec_ring_push_fb(&vsi->list_free, fb_va, 0ULL, 0U, 0U, 0U);
            return 0;
        }
    }

    if (h->wait_key_frame && !h->got_key_frame && !first_sh.is_idr &&
        first_sh.slice_type != 2U && first_sh.slice_type != 4U) {
        if (bs_va != 0ULL) {
            (void)vdec_ring_push_bs(&vsi->list_free_bs, bs_va);
        }
        (void)vdec_ring_push_fb(&vsi->list_free, fb_va, 0ULL, 0U, 0U, 0U);
        vsi->dec.vdec_changed_info = VDEC_OUTPUT_NOT_GENERATED;
        return 0;
    }
    if (first_sh.is_idr || first_sh.slice_type == 2U || first_sh.slice_type == 4U) {
        h->got_key_frame = true;
    }

    rc = ensure_working_buffers(h, h->cfg_buf_w, h->cfg_buf_h);
    if (rc != 0) {
        vcu_log_msg(0, h->hw.log_level, "h264 ensure_working_buffers failed ctx=%u rc=%d", h->ctx_id, rc);
        return rc;
    }

    uint32_t stage_start = nals[slice_idx[0]].sc_offset;
    uint32_t stage_copy_len = bs_size - stage_start;
    uint32_t stage_total;

    if (stage_copy_len > UINT32_MAX - (H264_BS_AUD_TAIL_LEN + H264_BS_TAIL_PAD)) {
        return -EINVAL;
    }
    stage_total = stage_copy_len + H264_BS_AUD_TAIL_LEN + H264_BS_TAIL_PAD;

    rc = ensure_bs_stage(h, stage_total);
    if (rc != 0) {
        vcu_log_msg(0, h->hw.log_level, "h264 ensure_bs_stage failed ctx=%u rc=%d", h->ctx_id, rc);
        return rc;
    }

    {
        uint8_t *dst = (uint8_t *)h->bs_stage.cpu_va;
        static const uint8_t aud_tail[H264_BS_AUD_TAIL_LEN] = {
            0x00U, 0x00U, 0x00U, 0x01U, 0x09U
        };
        memcpy(dst, bs_buf + stage_start, stage_copy_len);
        memcpy(dst + stage_copy_len, aud_tail, H264_BS_AUD_TAIL_LEN);
        memset(dst + stage_copy_len + H264_BS_AUD_TAIL_LEN, 0, H264_BS_TAIL_PAD);
        vdec_hw_wc_barrier();
    }

    int32_t top_poc = 0;
    int32_t bot_poc = 0;
    int32_t frame_poc = 0;
    int32_t poc_msb = 0;
    uint32_t fn_offset = 0U;
    struct vdec_h264_ref_lists refs;
    int32_t dpb_slot;
    uint64_t y_dma = vsi->dec.fb_dma[0];
    uint64_t c_dma;
    uint64_t cur_mv_iova;

    if (y_dma == 0ULL) {
        vcu_log_msg(0, h->hw.log_level, "h264 y_dma==0 ctx=%u fb_va=0x%llx planes=%u",
                    h->ctx_id, (unsigned long long)fb_va, vsi->dec.fb_num_planes);
        return -EINVAL;
    }
    if (vsi->dec.fb_num_planes >= 2U && vsi->dec.fb_dma[1] != 0ULL) {
        c_dma = vsi->dec.fb_dma[1];
    } else {
        c_dma = y_dma + (uint64_t)h->cfg_buf_w * (uint64_t)h->cfg_buf_h;
    }

    vdec_h264_dpb_calc_poc(&h->dpb, active_sps, &first_sh,
                           &top_poc, &bot_poc, &frame_poc, &poc_msb, &fn_offset);
    vdec_h264_dpb_build_ref_lists(&h->dpb, active_sps, &first_sh, frame_poc, &refs);

    dpb_slot = vdec_h264_dpb_alloc_slot(&h->dpb);
    if (dpb_slot < 0) {
        struct vdec_h264_dpb_output disp[VDEC_H264_MAX_DPB_SLOTS];
        struct vdec_h264_dpb_output free_list[VDEC_H264_MAX_DPB_SLOTS];
        uint32_t disp_cnt = 0U;
        uint32_t free_cnt = 0U;
        vdec_h264_dpb_drain(&h->dpb, true,
                            disp, &disp_cnt, VDEC_H264_MAX_DPB_SLOTS,
                            free_list, &free_cnt, VDEC_H264_MAX_DPB_SLOTS);
        emit_dpb_outputs(vsi, disp, disp_cnt, free_list, free_cnt);
        dpb_slot = vdec_h264_dpb_alloc_slot(&h->dpb);
        if (dpb_slot < 0) {
            return -ENOSPC;
        }
    }
    rc = ensure_mv_buf(h, (uint32_t)dpb_slot);
    if (rc != 0) {
        vcu_log_msg(0, h->hw.log_level, "h264 ensure_mv_buf failed ctx=%u slot=%d rc=%d",
                    h->ctx_id, dpb_slot, rc);
        return rc;
    }
    cur_mv_iova = h->mv_buf[dpb_slot].iova;

    if (!h->hw.lock_core || !h->hw.unlock_core) {
        return -EINVAL;
    }
    rc = h->hw.lock_core(h->hw.ctx, h->ap_inst_addr, h->ctx_id);
    if (rc != 0) {
        vcu_log_msg(0, h->hw.log_level, "h264 lock_core failed ctx=%u rc=%d", h->ctx_id, rc);
        return rc;
    }

    vdec_hw_reset_h264_core(&h->hw);
    rc = hw_init_barrel_shifter(h, h->bs_stage.iova, 0U,
                                stage_copy_len + H264_BS_AUD_TAIL_LEN, true);
    if (rc != 0) {
        vcu_log_msg(0, h->hw.log_level, "h264 barrel_shifter failed ctx=%u rc=%d iova=0x%llx",
                    h->ctx_id, rc, (unsigned long long)h->bs_stage.iova);
        goto unlock_out;
    }

    bool frame_ok = false;
    uint32_t last_hw_err = 0U;

    for (uint32_t s = 0U; s < slice_cnt; s++) {
        struct vdec_h264_slice_hdr sh;
        const struct vdec_h264_nal *sn = &nals[slice_idx[s]];
        const struct vdec_h264_pps *pps;
        const struct vdec_h264_sps *sps;
        uint8_t sc_nal_hdr = 0U;
        uint32_t hw_err = 0U;
        uint32_t hw_comp = 0U;
        bool found_slice_nal = false;

        if (s == 0U) {
            sh = first_sh;
        } else {
            if (vdec_h264_parse_slice_header(bs_buf + sn->nal_offset, sn->nal_size,
                                             h->sps, h->pps, &sh) != 0) {
                rc = -EINVAL;
                goto unlock_out;
            }
            if (!h->pps[sh.pps_id].valid ||
                h->pps[sh.pps_id].sps_id != active_sps->sps_id) {
                rc = -EINVAL;
                goto unlock_out;
            }
        }
        pps = &h->pps[sh.pps_id];
        sps = &h->sps[pps->sps_id];

        for (uint32_t skip = 0U; skip < VDEC_H264_MAX_NALS; skip++) {
            rc = hw_get_start_code(&h->hw, &sc_nal_hdr);
            if (rc != 0) {
                vcu_log_msg(0, h->hw.log_level, "h264 hw_get_start_code failed ctx=%u slice=%u skip=%u rc=%d",
                            h->ctx_id, s, skip, rc);
                goto unlock_out;
            }
            if ((sc_nal_hdr & 0x1FU) == VDEC_H264_NAL_SLICE ||
                (sc_nal_hdr & 0x1FU) == VDEC_H264_NAL_IDR_SLICE) {
                found_slice_nal = true;
                break;
            }
        }
        if (!found_slice_nal) {
            vcu_log_msg(0, h->hw.log_level, "h264 start_code not found ctx=%u slice=%u", h->ctx_id, s);
            rc = -ENOENT;
            goto unlock_out;
        }

        rc = hw_step_slice_header_pre(&h->hw, sps, pps, &sh);
        if (rc != 0) {
            vcu_log_msg(0, h->hw.log_level, "h264 shdr_pre failed ctx=%u slice=%u rc=%d", h->ctx_id, s, rc);
            goto unlock_out;
        }

        hw_set_ref_lists(h, sps, &sh, &refs, top_poc, bot_poc, frame_poc,
                         y_dma, c_dma, cur_mv_iova);
        hw_set_sps_pps_shdr1(&h->hw, sps, pps, &sh);

        rc = hw_step_slice_header_post(&h->hw, pps, &sh);
        if (rc != 0) {
            vcu_log_msg(0, h->hw.log_level, "h264 shdr_post failed ctx=%u slice=%u rc=%d", h->ctx_id, s, rc);
            goto unlock_out;
        }

        rc = hw_dec_start_and_wait(h, sps, pps, &sh, y_dma, c_dma, cur_mv_iova,
                                   &hw_err, &hw_comp);
        if (rc != 0) {
            vcu_log_msg(0, h->hw.log_level, "h264 dec_start_wait failed ctx=%u slice=%u rc=%d", h->ctx_id, s, rc);
            vsi->dec.error_code[MTK_VDEC_CORE] = (uint32_t)(-rc);
            goto unlock_out;
        }

        last_hw_err = hw_err;
        if (hw_err == 0U || (hw_err == 8U && hw_comp == 1U)) {
            frame_ok = true;
        }
        if (hw_comp == 1U) {
            break;
        }
    }

    if (!frame_ok && last_hw_err != 0U) {
        vsi->dec.error_map = last_hw_err;
        vcu_log_msg(1, h->hw.log_level,
                    "h264 hw decode err=0x%x ctx=%u poc=%d",
                    last_hw_err, h->ctx_id, frame_poc);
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
        struct vdec_h264_dpb_output disp[VDEC_H264_MAX_DPB_SLOTS];
        struct vdec_h264_dpb_output free_list[VDEC_H264_MAX_DPB_SLOTS];
        uint32_t disp_cnt = 0U;
        uint32_t free_cnt = 0U;

        vdec_h264_dpb_commit_frame(&h->dpb, active_sps, &first_sh, dpb_slot,
                                   top_poc, bot_poc, frame_poc, poc_msb, fn_offset,
                                   fb_va, y_dma, c_dma, vsi->dec.timestamp,
                                   disp, &disp_cnt, VDEC_H264_MAX_DPB_SLOTS,
                                   free_list, &free_cnt, VDEC_H264_MAX_DPB_SLOTS);
        emit_dpb_outputs(vsi, disp, disp_cnt, free_list, free_cnt);
    }

    return 0;
}

static void h264_deinit(void *priv) {
    struct vdec_h264_ctx *h = (struct vdec_h264_ctx *)priv;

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

const struct vdec_codec_ops vdec_h264_codec_ops = {
    .name = "h264",
    .codec_id = VDEC_CODEC_H264,
    .codec_bit = VDEC_OPEN_CODEC_H264,
    .fourcc = VCU_PIX_FMT_H264,
    .profile_mask = (1U << VCU_V4L2_H264_PROFILE_BASELINE) |
                    (1U << VCU_V4L2_H264_PROFILE_CONSTRAINED_BASELINE) |
                    (1U << VCU_V4L2_H264_PROFILE_MAIN) |
                    (1U << VCU_V4L2_H264_PROFILE_HIGH) |
                    (1U << VCU_V4L2_H264_PROFILE_CONSTRAINED_HIGH),
    .max_level = VCU_V4L2_H264_LEVEL_5_1,
    .min_w = 64U,
    .max_w = 2560U,
    .step_w = 16U,
    .min_h = 64U,
    .max_h = 1440U,
    .step_h = 32U,
    .init = h264_init,
    .start = h264_start,
    .set_param = h264_set_param,
    .reset = h264_reset,
    .deinit = h264_deinit
};
