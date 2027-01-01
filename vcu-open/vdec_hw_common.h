/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (C) 2026 iKKO MindOne Open VCU Project */

#ifndef VCU_OPEN_VDEC_HW_COMMON_H
#define VCU_OPEN_VDEC_HW_COMMON_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "vcu_uapi.h"

#ifdef __cplusplus
extern "C" {
#endif

#define VDEC_BASE_OFF 0x00000U
#define VDEC_VLD_OFF 0x20000U
#define VDEC_VLDTOP_OFF 0x20800U
#define VDEC_MC_OFF 0x21000U
#define VDEC_AVCVLD_OFF 0x22000U
#define VDEC_AVCMV_OFF 0x23000U
#define VDEC_PP_OFF 0x24000U
#define VDEC_MISC_OFF 0x25000U
#define VDEC_VLD2_OFF 0x26000U
#define VDEC_VP8VLD2_OFF 0x26800U
#define VDEC_VP8VLD_OFF 0x27800U
#define VDEC_HEVCVLD_OFF 0x28000U
#define VDEC_VP9VLD_OFF 0x28400U
#define VDEC_UFO_OFF 0x29800U
#define VDEC_SYS_OFF 0x2f000U

#define VDEC_REG_SYS_GCON_EN (VDEC_SYS_OFF + 0x000U)
#define VDEC_REG_SYS_RESET (VDEC_SYS_OFF + 0x018U)

#define VDEC_REG_VLD_SHIFT_CTL (VDEC_VLD_OFF + 0x08CU)
#define VDEC_REG_VLD_RPTR (VDEC_VLD_OFF + 0x0B0U)
#define VDEC_REG_VLD_BSA (VDEC_VLD_OFF + 0x0B4U)
#define VDEC_REG_VLD_BEA (VDEC_VLD_OFF + 0x0B8U)
#define VDEC_REG_VLD_CFG (VDEC_VLD_OFF + 0x0C0U)
#define VDEC_REG_VLD_SHIFT_CFG (VDEC_VLD_OFF + 0x0CCU)
#define VDEC_REG_VLD_FETCH_RDY (VDEC_VLD_OFF + 0x0E8U)
#define VDEC_REG_VLD_MISC_CTL (VDEC_VLD_OFF + 0x0ECU)
#define VDEC_REG_VLD_SRAM_STAT (VDEC_VLD_OFF + 0x0F4U)
#define VDEC_REG_VLD_RESET (VDEC_VLD_OFF + 0x108U)
#define VDEC_REG_VLD_WPTR (VDEC_VLD_OFF + 0x110U)
#define VDEC_REG_VLD_SCALE_ADDR (VDEC_VLD_OFF + 0x260U)
#define VDEC_REG_VLD_SCALE_DATA (VDEC_VLD_OFF + 0x264U)

#define VDEC_REG_VLDTOP_PRED_ADDR (VDEC_VLDTOP_OFF + 0x028U)
#define VDEC_REG_VLDTOP_ERR_MASK (VDEC_VLDTOP_OFF + 0x050U)
#define VDEC_REG_VLDTOP_CTL (VDEC_VLDTOP_OFF + 0x054U)
#define VDEC_REG_VLDTOP_CRC_MASK (VDEC_VLDTOP_OFF + 0x058U)
#define VDEC_REG_VLDTOP_PIC_MB (VDEC_VLDTOP_OFF + 0x068U)
#define VDEC_REG_VLDTOP_TOTAL_MB (VDEC_VLDTOP_OFF + 0x06CU)
#define VDEC_REG_VLDTOP_PIC_WH (VDEC_VLDTOP_OFF + 0x070U)
#define VDEC_REG_VLDTOP_TIMEOUT (VDEC_VLDTOP_OFF + 0x09CU)
#define VDEC_REG_VLDTOP_BITDEPTH (VDEC_VLDTOP_OFF + 0x100U)

#define VDEC_REG_MISC_IRQ_EN (VDEC_MISC_OFF + 0x000U)
#define VDEC_REG_MISC_MODE (VDEC_MISC_OFF + 0x004U)
#define VDEC_REG_MISC_DRAM_EN (VDEC_MISC_OFF + 0x028U)
#define VDEC_REG_MISC_FB_MIN (VDEC_MISC_OFF + 0x03CU)
#define VDEC_REG_MISC_FB_MAX (VDEC_MISC_OFF + 0x040U)
#define VDEC_REG_MISC_MV_MIN (VDEC_MISC_OFF + 0x054U)
#define VDEC_REG_MISC_MV_MAX (VDEC_MISC_OFF + 0x058U)
#define VDEC_REG_MISC_SAFE_BRK (VDEC_MISC_OFF + 0x084U)
#define VDEC_REG_MISC_IRQ_CLR (VDEC_MISC_OFF + 0x0A4U)
#define VDEC_REG_MISC_CLK_CFG0 (VDEC_MISC_OFF + 0x0C8U)
#define VDEC_REG_MISC_CLK_CFG1 (VDEC_MISC_OFF + 0x0CCU)
#define VDEC_REG_MISC_WP_CTL (VDEC_MISC_OFF + 0x0ECU)
#define VDEC_REG_MISC_WP_SAVED (VDEC_MISC_OFF + 0x0F0U)
#define VDEC_REG_MISC_STATUS_CTL (VDEC_MISC_OFF + 0x0F4U)
#define VDEC_REG_MISC_ULTRA_CFG (VDEC_MISC_OFF + 0x160U)
#define VDEC_REG_MISC_CLK_CFG2 (VDEC_MISC_OFF + 0x178U)

struct vdec_mva_buf {
    uint64_t iova;
    uint64_t va_id;
    void *cpu_va;
    uint32_t size;
    bool cacheable;
};

struct vdec_hw_ops {
    void *ctx;
    void (*reg_write)(void *ctx, uint32_t offset, uint32_t value);
    uint32_t (*reg_read)(void *ctx, uint32_t offset);
    int (*lock_core)(void *ctx, uint64_t ap_inst_addr, uint32_t ctx_id);
    int (*unlock_core)(void *ctx, uint64_t ap_inst_addr, uint32_t ctx_id);
    int (*wait_isr)(void *ctx, uint64_t ap_inst_addr, uint32_t ctx_id,
                    uint32_t hw_id, int32_t *out_status);
    int (*check_codec_id)(void *ctx, uint64_t ap_inst_addr, uint32_t ctx_id,
                          int32_t codec_id, int32_t svp_mode);
    int (*alloc_mva)(void *ctx, uint32_t size, bool map_cpu, bool cacheable,
                     struct vdec_mva_buf *out);
    void (*free_mva)(void *ctx, struct vdec_mva_buf *buf);
    void *(*map_iova)(void *ctx, uint64_t iova, uint32_t size, bool cacheable);
    void (*unmap_iova)(void *ctx, void *va, uint32_t size);
    int (*cache_flush)(void *ctx, uint64_t iova, uint32_t size);
    int (*cache_invalidate)(void *ctx, uint64_t iova, uint32_t size);
    bool debug_trace;
    int log_level;
};

void vdec_hw_reg_write(const struct vdec_hw_ops *ops, uint32_t offset, uint32_t value);
uint32_t vdec_hw_reg_read(const struct vdec_hw_ops *ops, uint32_t offset);
bool vdec_hw_wait_vld_sram(const struct vdec_hw_ops *ops, uint32_t max_iters);
void vdec_hw_reset_h264_core(const struct vdec_hw_ops *ops);
void vdec_hw_post_isr_h264(const struct vdec_hw_ops *ops);

static inline void vdec_hw_wc_barrier(void) {
#if defined(__aarch64__)
    __asm__ volatile("dsb sy" ::: "memory");
#elif defined(__arm__)
    __asm__ volatile("dsb" ::: "memory");
#else
    __asm__ volatile("" ::: "memory");
#endif
}

#ifdef __cplusplus
}
#endif

#endif
