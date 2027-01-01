/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (C) 2026 iKKO MindOne Open VCU Project */

#include "vdec_hw_common.h"

#include "vcu_ipc.h"

void vdec_hw_reg_write(const struct vdec_hw_ops *ops, uint32_t offset, uint32_t value) {
    if (!ops || !ops->reg_write) {
        return;
    }
    if (offset == VDEC_REG_MISC_IRQ_CLR) {
        return;
    }
    if (ops->debug_trace) {
        vcu_log_msg(3, ops->log_level, "VDEC WR [0x%05x] = 0x%08x", offset, value);
    }
    ops->reg_write(ops->ctx, offset, value);
}

uint32_t vdec_hw_reg_read(const struct vdec_hw_ops *ops, uint32_t offset) {
    uint32_t val;

    if (!ops || !ops->reg_read) {
        return 0U;
    }
    val = ops->reg_read(ops->ctx, offset);
    if (ops->debug_trace) {
        vcu_log_msg(3, ops->log_level, "VDEC RD [0x%05x] -> 0x%08x", offset, val);
    }
    return val;
}

bool vdec_hw_wait_vld_sram(const struct vdec_hw_ops *ops, uint32_t max_iters) {
    uint32_t st;

    st = vdec_hw_reg_read(ops, VDEC_REG_VLD_SRAM_STAT);
    if ((st & 0x8000U) == 0U) {
        return true;
    }
    for (uint32_t i = 0U; i < max_iters; i++) {
        if ((vdec_hw_reg_read(ops, VDEC_REG_VLD_SRAM_STAT) & 1U) != 0U) {
            return true;
        }
    }
    return false;
}

void vdec_hw_reset_h264_core(const struct vdec_hw_ops *ops) {
    uint32_t irq_en;

    vdec_hw_reg_write(ops, VDEC_REG_SYS_GCON_EN, 1U);
    (void)vdec_hw_reg_read(ops, VDEC_REG_SYS_GCON_EN);
    vdec_hw_reg_write(ops, VDEC_REG_MISC_STATUS_CTL, 0U);
    (void)vdec_hw_wait_vld_sram(ops, 50000U);

    vdec_hw_reg_write(ops, VDEC_REG_VLD_RESET, 0x101U);
    vdec_hw_reg_write(ops, VDEC_REG_MISC_SAFE_BRK, 0x2U);

    irq_en = vdec_hw_reg_read(ops, VDEC_REG_MISC_IRQ_EN);
    irq_en = (irq_en & 0xFFC00000U) | 0x00801FF0U;
    vdec_hw_reg_write(ops, VDEC_REG_MISC_IRQ_EN, irq_en);
    (void)vdec_hw_reg_read(ops, VDEC_REG_MISC_IRQ_EN);

    vdec_hw_reg_write(ops, VDEC_REG_MISC_CLK_CFG0, 0x0000FFF7U);
    vdec_hw_reg_write(ops, VDEC_REG_MISC_CLK_CFG1, 0x51E30182U);
    vdec_hw_reg_write(ops, VDEC_REG_MISC_CLK_CFG2, 0xFFFFFE60U);
    vdec_hw_reg_write(ops, VDEC_REG_MISC_SAFE_BRK, 0x2U);
    vdec_hw_reg_write(ops, VDEC_REG_VLD_RESET, 0x0U);
    vdec_hw_reg_write(ops, VDEC_REG_SYS_RESET, 0x1U);
    vdec_hw_reg_write(ops, VDEC_REG_MISC_WP_CTL, 0x1U);
    vdec_hw_reg_write(ops, VDEC_REG_MISC_MODE, 0x10U);
    vdec_hw_reg_write(ops, VDEC_REG_MISC_ULTRA_CFG, 0x0065FF10U);
}

void vdec_hw_post_isr_h264(const struct vdec_hw_ops *ops) {
    uint32_t gcon;

    vdec_hw_reg_write(ops, VDEC_REG_MISC_CLK_CFG0, 0x000000F7U);
    vdec_hw_reg_write(ops, VDEC_REG_MISC_CLK_CFG1, 0x53220180U);
    gcon = vdec_hw_reg_read(ops, VDEC_REG_SYS_GCON_EN);
    vdec_hw_reg_write(ops, VDEC_REG_SYS_GCON_EN, (gcon & ~1U) | 1U);
}
