/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (C) 2026 iKKO MindOne Open VCU Project */

#define _GNU_SOURCE

#include <errno.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "../vcu_uapi.h"
#include "../vdec_hw_common.h"
#include "../vdec_service.h"
#include "../vdec_vp8_hw.h"
#include "../vdec_vp9_hw.h"
#include "../vdec_vp9_parse.h"

#define TEST_ASSERT(cond)                                                       \
    do {                                                                        \
        if (!(cond)) {                                                          \
            fprintf(stderr, "ASSERT FAILED at %s:%d: %s\n",                     \
                    __FILE__, __LINE__, #cond);                                 \
            exit(1);                                                            \
        }                                                                       \
    } while (0)

#define MOCK_MAX_REG_WRITES 32768U
#define MOCK_MAX_BUFFERS 64U
#define MOCK_REG_WORDS (MTK_VDEC_HW_REG_SIZE / 4U)

static const uint8_t mock_vp8_coef_upd[4][8][3][11] = {
    {
        {
            { 255U, 255U, 255U, 255U, 255U, 255U, 255U, 255U, 255U, 255U, 255U },
            { 255U, 255U, 255U, 255U, 255U, 255U, 255U, 255U, 255U, 255U, 255U },
            { 255U, 255U, 255U, 255U, 255U, 255U, 255U, 255U, 255U, 255U, 255U }
        },
        {
            { 176U, 246U, 255U, 255U, 255U, 255U, 255U, 255U, 255U, 255U, 255U },
            { 223U, 241U, 252U, 255U, 255U, 255U, 255U, 255U, 255U, 255U, 255U },
            { 249U, 253U, 253U, 255U, 255U, 255U, 255U, 255U, 255U, 255U, 255U }
        },
        {
            { 255U, 244U, 252U, 255U, 255U, 255U, 255U, 255U, 255U, 255U, 255U },
            { 234U, 254U, 254U, 255U, 255U, 255U, 255U, 255U, 255U, 255U, 255U },
            { 253U, 255U, 255U, 255U, 255U, 255U, 255U, 255U, 255U, 255U, 255U }
        },
        {
            { 255U, 246U, 254U, 255U, 255U, 255U, 255U, 255U, 255U, 255U, 255U },
            { 239U, 253U, 254U, 255U, 255U, 255U, 255U, 255U, 255U, 255U, 255U },
            { 254U, 255U, 254U, 255U, 255U, 255U, 255U, 255U, 255U, 255U, 255U }
        },
        {
            { 255U, 248U, 254U, 255U, 255U, 255U, 255U, 255U, 255U, 255U, 255U },
            { 251U, 255U, 254U, 255U, 255U, 255U, 255U, 255U, 255U, 255U, 255U },
            { 255U, 255U, 255U, 255U, 255U, 255U, 255U, 255U, 255U, 255U, 255U }
        },
        {
            { 255U, 253U, 254U, 255U, 255U, 255U, 255U, 255U, 255U, 255U, 255U },
            { 251U, 254U, 254U, 255U, 255U, 255U, 255U, 255U, 255U, 255U, 255U },
            { 254U, 255U, 254U, 255U, 255U, 255U, 255U, 255U, 255U, 255U, 255U }
        },
        {
            { 255U, 254U, 253U, 255U, 254U, 255U, 255U, 255U, 255U, 255U, 255U },
            { 250U, 255U, 254U, 255U, 254U, 255U, 255U, 255U, 255U, 255U, 255U },
            { 254U, 255U, 255U, 255U, 255U, 255U, 255U, 255U, 255U, 255U, 255U }
        },
        {
            { 255U, 255U, 255U, 255U, 255U, 255U, 255U, 255U, 255U, 255U, 255U },
            { 255U, 255U, 255U, 255U, 255U, 255U, 255U, 255U, 255U, 255U, 255U },
            { 255U, 255U, 255U, 255U, 255U, 255U, 255U, 255U, 255U, 255U, 255U }
        }
    },
    {
        {
            { 217U, 255U, 255U, 255U, 255U, 255U, 255U, 255U, 255U, 255U, 255U },
            { 225U, 252U, 241U, 253U, 255U, 255U, 254U, 255U, 255U, 255U, 255U },
            { 234U, 250U, 241U, 250U, 253U, 255U, 253U, 254U, 255U, 255U, 255U }
        },
        {
            { 255U, 254U, 255U, 255U, 255U, 255U, 255U, 255U, 255U, 255U, 255U },
            { 223U, 254U, 254U, 255U, 255U, 255U, 255U, 255U, 255U, 255U, 255U },
            { 238U, 253U, 254U, 254U, 255U, 255U, 255U, 255U, 255U, 255U, 255U }
        },
        {
            { 255U, 248U, 254U, 255U, 255U, 255U, 255U, 255U, 255U, 255U, 255U },
            { 249U, 254U, 255U, 255U, 255U, 255U, 255U, 255U, 255U, 255U, 255U },
            { 255U, 255U, 255U, 255U, 255U, 255U, 255U, 255U, 255U, 255U, 255U }
        },
        {
            { 255U, 253U, 255U, 255U, 255U, 255U, 255U, 255U, 255U, 255U, 255U },
            { 247U, 254U, 255U, 255U, 255U, 255U, 255U, 255U, 255U, 255U, 255U },
            { 255U, 255U, 255U, 255U, 255U, 255U, 255U, 255U, 255U, 255U, 255U }
        },
        {
            { 255U, 253U, 254U, 255U, 255U, 255U, 255U, 255U, 255U, 255U, 255U },
            { 252U, 255U, 255U, 255U, 255U, 255U, 255U, 255U, 255U, 255U, 255U },
            { 255U, 255U, 255U, 255U, 255U, 255U, 255U, 255U, 255U, 255U, 255U }
        },
        {
            { 255U, 254U, 254U, 255U, 255U, 255U, 255U, 255U, 255U, 255U, 255U },
            { 253U, 255U, 255U, 255U, 255U, 255U, 255U, 255U, 255U, 255U, 255U },
            { 255U, 255U, 255U, 255U, 255U, 255U, 255U, 255U, 255U, 255U, 255U }
        },
        {
            { 255U, 254U, 253U, 255U, 255U, 255U, 255U, 255U, 255U, 255U, 255U },
            { 250U, 255U, 255U, 255U, 255U, 255U, 255U, 255U, 255U, 255U, 255U },
            { 254U, 255U, 255U, 255U, 255U, 255U, 255U, 255U, 255U, 255U, 255U }
        },
        {
            { 255U, 255U, 255U, 255U, 255U, 255U, 255U, 255U, 255U, 255U, 255U },
            { 255U, 255U, 255U, 255U, 255U, 255U, 255U, 255U, 255U, 255U, 255U },
            { 255U, 255U, 255U, 255U, 255U, 255U, 255U, 255U, 255U, 255U, 255U }
        }
    },
    {
        {
            { 186U, 251U, 250U, 255U, 255U, 255U, 255U, 255U, 255U, 255U, 255U },
            { 234U, 251U, 244U, 254U, 255U, 255U, 255U, 255U, 255U, 255U, 255U },
            { 251U, 251U, 243U, 253U, 254U, 255U, 254U, 255U, 255U, 255U, 255U }
        },
        {
            { 255U, 253U, 254U, 255U, 255U, 255U, 255U, 255U, 255U, 255U, 255U },
            { 236U, 253U, 254U, 255U, 255U, 255U, 255U, 255U, 255U, 255U, 255U },
            { 251U, 253U, 253U, 254U, 254U, 255U, 255U, 255U, 255U, 255U, 255U }
        },
        {
            { 255U, 254U, 254U, 255U, 255U, 255U, 255U, 255U, 255U, 255U, 255U },
            { 254U, 254U, 254U, 255U, 255U, 255U, 255U, 255U, 255U, 255U, 255U },
            { 255U, 255U, 255U, 255U, 255U, 255U, 255U, 255U, 255U, 255U, 255U }
        },
        {
            { 255U, 254U, 255U, 255U, 255U, 255U, 255U, 255U, 255U, 255U, 255U },
            { 254U, 254U, 255U, 255U, 255U, 255U, 255U, 255U, 255U, 255U, 255U },
            { 254U, 255U, 255U, 255U, 255U, 255U, 255U, 255U, 255U, 255U, 255U }
        },
        {
            { 255U, 255U, 255U, 255U, 255U, 255U, 255U, 255U, 255U, 255U, 255U },
            { 254U, 255U, 255U, 255U, 255U, 255U, 255U, 255U, 255U, 255U, 255U },
            { 255U, 255U, 255U, 255U, 255U, 255U, 255U, 255U, 255U, 255U, 255U }
        },
        {
            { 255U, 255U, 255U, 255U, 255U, 255U, 255U, 255U, 255U, 255U, 255U },
            { 255U, 255U, 255U, 255U, 255U, 255U, 255U, 255U, 255U, 255U, 255U },
            { 255U, 255U, 255U, 255U, 255U, 255U, 255U, 255U, 255U, 255U, 255U }
        },
        {
            { 255U, 255U, 255U, 255U, 255U, 255U, 255U, 255U, 255U, 255U, 255U },
            { 255U, 255U, 255U, 255U, 255U, 255U, 255U, 255U, 255U, 255U, 255U },
            { 255U, 255U, 255U, 255U, 255U, 255U, 255U, 255U, 255U, 255U, 255U }
        },
        {
            { 255U, 255U, 255U, 255U, 255U, 255U, 255U, 255U, 255U, 255U, 255U },
            { 255U, 255U, 255U, 255U, 255U, 255U, 255U, 255U, 255U, 255U, 255U },
            { 255U, 255U, 255U, 255U, 255U, 255U, 255U, 255U, 255U, 255U, 255U }
        }
    },
    {
        {
            { 248U, 255U, 255U, 255U, 255U, 255U, 255U, 255U, 255U, 255U, 255U },
            { 250U, 254U, 252U, 254U, 255U, 255U, 255U, 255U, 255U, 255U, 255U },
            { 248U, 254U, 249U, 253U, 255U, 255U, 255U, 255U, 255U, 255U, 255U }
        },
        {
            { 255U, 253U, 253U, 255U, 255U, 255U, 255U, 255U, 255U, 255U, 255U },
            { 246U, 253U, 253U, 255U, 255U, 255U, 255U, 255U, 255U, 255U, 255U },
            { 252U, 254U, 251U, 254U, 254U, 255U, 255U, 255U, 255U, 255U, 255U }
        },
        {
            { 255U, 254U, 252U, 255U, 255U, 255U, 255U, 255U, 255U, 255U, 255U },
            { 248U, 254U, 253U, 255U, 255U, 255U, 255U, 255U, 255U, 255U, 255U },
            { 253U, 255U, 254U, 254U, 255U, 255U, 255U, 255U, 255U, 255U, 255U }
        },
        {
            { 255U, 251U, 254U, 255U, 255U, 255U, 255U, 255U, 255U, 255U, 255U },
            { 245U, 251U, 254U, 255U, 255U, 255U, 255U, 255U, 255U, 255U, 255U },
            { 253U, 253U, 254U, 255U, 255U, 255U, 255U, 255U, 255U, 255U, 255U }
        },
        {
            { 255U, 251U, 253U, 255U, 255U, 255U, 255U, 255U, 255U, 255U, 255U },
            { 252U, 253U, 254U, 255U, 255U, 255U, 255U, 255U, 255U, 255U, 255U },
            { 255U, 254U, 255U, 255U, 255U, 255U, 255U, 255U, 255U, 255U, 255U }
        },
        {
            { 255U, 252U, 255U, 255U, 255U, 255U, 255U, 255U, 255U, 255U, 255U },
            { 249U, 255U, 254U, 255U, 255U, 255U, 255U, 255U, 255U, 255U, 255U },
            { 255U, 255U, 254U, 255U, 255U, 255U, 255U, 255U, 255U, 255U, 255U }
        },
        {
            { 255U, 255U, 253U, 255U, 255U, 255U, 255U, 255U, 255U, 255U, 255U },
            { 250U, 255U, 255U, 255U, 255U, 255U, 255U, 255U, 255U, 255U, 255U },
            { 255U, 255U, 255U, 255U, 255U, 255U, 255U, 255U, 255U, 255U, 255U }
        },
        {
            { 255U, 255U, 255U, 255U, 255U, 255U, 255U, 255U, 255U, 255U, 255U },
            { 254U, 255U, 255U, 255U, 255U, 255U, 255U, 255U, 255U, 255U, 255U },
            { 255U, 255U, 255U, 255U, 255U, 255U, 255U, 255U, 255U, 255U, 255U }
        }
    }
};

static const uint8_t mock_vp8_mv_upd[2][19] = {
    {
        237U, 246U, 253U, 253U, 254U, 254U, 254U, 254U, 254U,
        254U, 254U, 254U, 254U, 254U, 250U, 250U, 252U, 254U, 254U
    },
    {
        231U, 243U, 245U, 253U, 254U, 254U, 254U, 254U, 254U,
        254U, 254U, 254U, 254U, 254U, 251U, 251U, 254U, 254U, 254U
    }
};

struct mock_reg_write {
    uint32_t offset;
    uint32_t value;
};

struct mock_buf {
    bool in_use;
    bool is_mva;
    uint64_t iova;
    uint32_t size;
    uint8_t *mem;
};

struct mock_vp8_bool {
    const uint8_t *data;
    uint32_t size;
    uint32_t byte_pos;
    uint32_t bit_pos;
    uint32_t range;
    uint32_t value;
};

struct mock_hw {
    uint32_t regs[MOCK_REG_WORDS];
    struct mock_reg_write writes[MOCK_MAX_REG_WRITES];
    uint32_t write_cnt;

    struct mock_buf bufs[MOCK_MAX_BUFFERS];
    uint64_t next_iova;
    uint32_t active_mvas;
    uint32_t active_maps;
    uint32_t total_allocs;
    bool saw_cacheable_alloc;
    bool saw_cacheable_map;
    bool saw_misc_a4_write;

    uint32_t lock_cnt;
    uint32_t unlock_cnt;
    int inject_lock_rc;
    int inject_isr_rc;
    int32_t inject_isr_status;

    uint32_t vp9_sram0[512];
    uint32_t vp9_sram1[256];
    uint32_t vp9_sram0_ptr;
    uint32_t vp9_sram1_ptr;
    uint32_t vp9_tile_sram[64];
    uint32_t vp9_tile_sram_cnt;
    uint32_t vp9_wdma_cnt;
    uint32_t vp9_trig_cnt;
    uint8_t vp9_frame_marker;
    uint32_t vp9_init_bool_cnt;
    uint32_t vp9_prob_upd_mask;
    uint8_t vp9_vld_buf_idx;
    uint32_t vp9_vld_byte_pos;
    struct mock_vp8_bool vp9_bd;

    uint8_t vp8_vld1_buf_idx;
    uint32_t vp8_vld1_bit_pos;
    uint8_t vp8_vld2_buf_idx;
    uint32_t vp8_vld2_bit_pos;
    struct mock_vp8_bool vp8_bd;
    uint32_t vp8_coef_sram[96][3];
    uint32_t vp8_coef_addr;
    uint32_t vp8_coef_word;
    uint32_t vp8_ctx_sram[8][3];
    uint32_t vp8_ctx_addr;
    uint32_t vp8_ctx_word;
    uint32_t vp8_mv_head;
    uint32_t vp8_internal_sram[0x440];
    uint32_t vp8_sram_addr;
    uint32_t vp8_sram_writes;
    uint32_t vp8_sram_reads;
    uint32_t vp8_trig_hi_cnt;
    uint32_t vp8_trig_lo_cnt;
    uint32_t vp8_inject_pfr;
    uint32_t vp8_inject_vokr;
};

static struct mock_buf *mock_find_buf_by_iova(struct mock_hw *m, uint64_t iova, uint32_t *out_off) {
    for (uint32_t i = 0U; i < MOCK_MAX_BUFFERS; i++) {
        if (m->bufs[i].in_use && iova >= m->bufs[i].iova &&
            iova < m->bufs[i].iova + (uint64_t)m->bufs[i].size) {
            if (out_off) {
                *out_off = (uint32_t)(iova - m->bufs[i].iova);
            }
            return &m->bufs[i];
        }
    }
    return NULL;
}

static uint64_t mock_register_ext_buf(struct mock_hw *m, const uint8_t *src, uint32_t size) {
    uint32_t alloc_sz = (size + 4095U) & ~4095U;
    if (alloc_sz == 0U) {
        alloc_sz = 4096U;
    }
    for (uint32_t i = 0U; i < MOCK_MAX_BUFFERS; i++) {
        if (!m->bufs[i].in_use) {
            m->bufs[i].in_use = true;
            m->bufs[i].is_mva = false;
            m->bufs[i].iova = m->next_iova;
            m->bufs[i].size = alloc_sz;
            m->bufs[i].mem = (uint8_t *)calloc(1U, alloc_sz);
            TEST_ASSERT(m->bufs[i].mem != NULL);
            if (src && size > 0U) {
                memcpy(m->bufs[i].mem, src, size);
            }
            m->next_iova += (uint64_t)alloc_sz + 0x10000ULL;
            return m->bufs[i].iova;
        }
    }
    TEST_ASSERT(0);
    return 0ULL;
}

static void mock_release_ext_buf(struct mock_hw *m, uint64_t iova) {
    for (uint32_t i = 0U; i < MOCK_MAX_BUFFERS; i++) {
        if (m->bufs[i].in_use && !m->bufs[i].is_mva && m->bufs[i].iova == iova) {
            free(m->bufs[i].mem);
            memset(&m->bufs[i], 0, sizeof(m->bufs[i]));
            return;
        }
    }
    TEST_ASSERT(0);
}

static uint32_t mock_vp8_bd_next_bit(struct mock_vp8_bool *bd) {
    uint32_t bit;

    if (bd->byte_pos >= bd->size) {
        return 0U;
    }
    bit = ((uint32_t)bd->data[bd->byte_pos] >> (7U - bd->bit_pos)) & 1U;
    bd->bit_pos++;
    if (bd->bit_pos == 8U) {
        bd->bit_pos = 0U;
        bd->byte_pos++;
    }
    return bit;
}

static uint32_t mock_vp8_bd_read(struct mock_vp8_bool *bd, uint32_t prob) {
    uint32_t split = 1U + (((bd->range - 1U) * prob) >> 8);
    uint32_t bit;

    if (bd->value >= split) {
        bit = 1U;
        bd->range -= split;
        bd->value -= split;
    } else {
        bit = 0U;
        bd->range = split;
    }
    while (bd->range < 128U) {
        bd->range <<= 1;
        bd->value = (bd->value << 1) | mock_vp8_bd_next_bit(bd);
    }
    return bit;
}

static uint32_t mock_vp8_bd_lit(struct mock_vp8_bool *bd, uint32_t n) {
    uint32_t v = 0U;

    for (uint32_t i = 0U; i < n; i++) {
        v = (v << 1) | mock_vp8_bd_read(bd, 128U);
    }
    return v;
}

static uint32_t mock_vp8_peek_bits(const struct mock_hw *m, uint32_t vld_id) {
    uint8_t idx = (vld_id != 0U) ? m->vp8_vld2_buf_idx : m->vp8_vld1_buf_idx;
    uint32_t bit_pos = (vld_id != 0U) ? m->vp8_vld2_bit_pos : m->vp8_vld1_bit_pos;
    uint32_t val = 0U;

    if (idx >= MOCK_MAX_BUFFERS || !m->bufs[idx].in_use) {
        return 0U;
    }
    for (uint32_t i = 0U; i < 32U; i++) {
        uint32_t bp = bit_pos + i;
        uint32_t byte_i = bp >> 3;
        uint32_t bit = 0U;
        if (byte_i < m->bufs[idx].size) {
            bit = ((uint32_t)m->bufs[idx].mem[byte_i] >> (7U - (bp & 7U))) & 1U;
        }
        val = (val << 1) | bit;
    }
    return val;
}

static void mock_vp8_run_coef_upd(struct mock_hw *m) {
    uint32_t slot = 0U;

    for (uint32_t t = 0U; t < 4U; t++) {
        for (uint32_t b = 0U; b < 8U; b++) {
            for (uint32_t c = 0U; c < 3U; c++) {
                uint8_t p[12];
                memset(p, 0, sizeof(p));
                for (uint32_t w = 0U; w < 3U; w++) {
                    uint32_t wd = m->vp8_coef_sram[slot][w];
                    p[w * 4U + 0U] = (uint8_t)(wd & 0xFFU);
                    p[w * 4U + 1U] = (uint8_t)((wd >> 8) & 0xFFU);
                    p[w * 4U + 2U] = (uint8_t)((wd >> 16) & 0xFFU);
                    p[w * 4U + 3U] = (uint8_t)((wd >> 24) & 0xFFU);
                }
                for (uint32_t k = 0U; k < 11U; k++) {
                    if (mock_vp8_bd_read(&m->vp8_bd, mock_vp8_coef_upd[t][b][c][k]) != 0U) {
                        p[k] = (uint8_t)mock_vp8_bd_lit(&m->vp8_bd, 8U);
                    }
                }
                for (uint32_t w = 0U; w < 3U; w++) {
                    m->vp8_coef_sram[slot][w] =
                        (uint32_t)p[w * 4U + 0U] |
                        ((uint32_t)p[w * 4U + 1U] << 8) |
                        ((uint32_t)p[w * 4U + 2U] << 16) |
                        ((uint32_t)p[w * 4U + 3U] << 24);
                }
                slot++;
            }
        }
    }
}

static void mock_vp8_run_mv_upd(struct mock_hw *m) {
    uint8_t mv[2][19];

    mv[1][0] = (uint8_t)(m->vp8_mv_head & 0xFFU);
    mv[0][0] = (uint8_t)((m->vp8_mv_head >> 8) & 0xFFU);
    mv[1][1] = (uint8_t)((m->vp8_mv_head >> 16) & 0xFFU);
    mv[0][1] = (uint8_t)((m->vp8_mv_head >> 24) & 0xFFU);

    for (uint32_t comp = 0U; comp < 2U; comp++) {
        uint32_t s_slot = (comp == 0U) ? 3U : 5U;
        uint32_t l_slot = (comp == 0U) ? 4U : 6U;

        for (uint32_t i = 0U; i < 4U; i++) {
            mv[comp][2U + i] = (uint8_t)((m->vp8_ctx_sram[s_slot][0] >> (i * 8U)) & 0xFFU);
        }
        for (uint32_t i = 0U; i < 3U; i++) {
            mv[comp][6U + i] = (uint8_t)((m->vp8_ctx_sram[s_slot][1] >> (i * 8U)) & 0xFFU);
        }
        for (uint32_t i = 0U; i < 4U; i++) {
            mv[comp][9U + i] = (uint8_t)((m->vp8_ctx_sram[l_slot][0] >> (i * 8U)) & 0xFFU);
            mv[comp][13U + i] = (uint8_t)((m->vp8_ctx_sram[l_slot][1] >> (i * 8U)) & 0xFFU);
        }
        mv[comp][17] = (uint8_t)(m->vp8_ctx_sram[l_slot][2] & 0xFFU);
        mv[comp][18] = (uint8_t)((m->vp8_ctx_sram[l_slot][2] >> 8) & 0xFFU);
    }

    for (uint32_t comp = 0U; comp < 2U; comp++) {
        for (uint32_t k = 0U; k < 19U; k++) {
            if (mock_vp8_bd_read(&m->vp8_bd, mock_vp8_mv_upd[comp][k]) != 0U) {
                uint32_t raw = mock_vp8_bd_lit(&m->vp8_bd, 7U);
                mv[comp][k] = raw ? (uint8_t)(raw << 1) : 1U;
            }
        }
    }

    m->vp8_mv_head = (uint32_t)mv[1][0] | ((uint32_t)mv[0][0] << 8) |
                     ((uint32_t)mv[1][1] << 16) | ((uint32_t)mv[0][1] << 24);
    for (uint32_t comp = 0U; comp < 2U; comp++) {
        uint32_t s_slot = (comp == 0U) ? 3U : 5U;
        uint32_t l_slot = (comp == 0U) ? 4U : 6U;

        m->vp8_ctx_sram[s_slot][0] =
            (uint32_t)mv[comp][2] | ((uint32_t)mv[comp][3] << 8) |
            ((uint32_t)mv[comp][4] << 16) | ((uint32_t)mv[comp][5] << 24);
        m->vp8_ctx_sram[s_slot][1] =
            (uint32_t)mv[comp][6] | ((uint32_t)mv[comp][7] << 8) |
            ((uint32_t)mv[comp][8] << 16);
        m->vp8_ctx_sram[l_slot][0] =
            (uint32_t)mv[comp][9] | ((uint32_t)mv[comp][10] << 8) |
            ((uint32_t)mv[comp][11] << 16) | ((uint32_t)mv[comp][12] << 24);
        m->vp8_ctx_sram[l_slot][1] =
            (uint32_t)mv[comp][13] | ((uint32_t)mv[comp][14] << 8) |
            ((uint32_t)mv[comp][15] << 16) | ((uint32_t)mv[comp][16] << 24);
        m->vp8_ctx_sram[l_slot][2] =
            (uint32_t)mv[comp][17] | ((uint32_t)mv[comp][18] << 8);
    }
}

static void mock_put_le32(uint8_t *buf, size_t off, uint32_t v) {
    buf[off + 0U] = (uint8_t)(v & 0xFFU);
    buf[off + 1U] = (uint8_t)((v >> 8) & 0xFFU);
    buf[off + 2U] = (uint8_t)((v >> 16) & 0xFFU);
    buf[off + 3U] = (uint8_t)((v >> 24) & 0xFFU);
}

static void mock_reg_write(void *ctx, uint32_t offset, uint32_t value) {
    struct mock_hw *m = (struct mock_hw *)ctx;

    if (offset == VDEC_REG_MISC_IRQ_CLR) {
        m->saw_misc_a4_write = true;
    }
    if (offset < MTK_VDEC_HW_REG_SIZE) {
        m->regs[offset / 4U] = value;
    }
    if (m->write_cnt < MOCK_MAX_REG_WRITES) {
        m->writes[m->write_cnt].offset = offset;
        m->writes[m->write_cnt].value = value;
        m->write_cnt++;
    }

    if (offset == (VDEC_VP9VLD_OFF + 0x1A8U) && (value & 1U) != 0U) {
        m->regs[offset / 4U] = 0U;
    } else if (offset == (VDEC_VP9VLD_OFF + 0x110U) && value == 1U) {
        uint8_t idx = m->vp9_vld_buf_idx;
        uint32_t byte_off = m->vp9_vld_byte_pos;
        m->vp9_init_bool_cnt++;
        m->regs[offset / 4U] = (1U << 16);
        memset(&m->vp9_bd, 0, sizeof(m->vp9_bd));
        if (idx < MOCK_MAX_BUFFERS && m->bufs[idx].in_use && byte_off < m->bufs[idx].size) {
            m->vp9_bd.data = m->bufs[idx].mem + byte_off;
            m->vp9_bd.size = m->bufs[idx].size - byte_off;
            m->vp9_bd.range = 255U;
            m->vp9_bd.value = m->vp9_bd.data[0];
            m->vp9_bd.byte_pos = 1U;
            m->vp9_bd.bit_pos = 0U;
            (void)mock_vp8_bd_read(&m->vp9_bd, 128U);
        }
    } else if (offset == (VDEC_VP9VLD_OFF + 0x0C8U)) {
        if (value != 0U) {
            m->vp9_prob_upd_mask |= value;
            m->regs[(VDEC_VP9VLD_OFF + 0x0CCU) / 4U] |= value;
        }
    } else if (offset == (VDEC_VP9VLD_OFF + 0x198U)) {
        m->vp9_sram0_ptr = value & 0xFFFFU;
    } else if (offset == (VDEC_VP9VLD_OFF + 0x19CU)) {
        if (m->vp9_sram0_ptr < 512U) {
            m->vp9_sram0[m->vp9_sram0_ptr++] = value;
        }
    } else if (offset == (VDEC_VP9VLD_OFF + 0x1A0U)) {
        m->vp9_sram1_ptr = value & 0xFFFFU;
    } else if (offset == (VDEC_VP9VLD_OFF + 0x1A4U)) {
        if (m->vp9_sram1_ptr < 256U) {
            m->vp9_sram1[m->vp9_sram1_ptr++] = value;
        }
    } else if (offset == (VDEC_VP9VLD_OFF + 0x100U)) {
        m->vp9_tile_sram_cnt = 0U;
    } else if (offset == (VDEC_VP9VLD_OFF + 0x104U)) {
        if (m->vp9_tile_sram_cnt < 64U) {
            m->vp9_tile_sram[m->vp9_tile_sram_cnt++] = value;
        }
    } else if (offset == (VDEC_VP9VLD_OFF + 0x0B8U) && value == 1U) {
        uint64_t out_y = ((uint64_t)m->regs[(VDEC_MC_OFF + 0x224U) / 4U]) << 9;
        uint32_t off = 0U;
        struct mock_buf *fb = mock_find_buf_by_iova(m, out_y, &off);
        m->vp9_trig_cnt++;
        m->vp9_frame_marker++;
        if (fb && off < fb->size) {
            memset(fb->mem + off, (int)(0xA0U + (m->vp9_frame_marker & 0x3FU)),
                   (fb->size - off > 64U) ? 64U : (fb->size - off));
        }
    } else if (offset == (VDEC_VP9VLD_OFF + 0x1E8U) && value == 1U) {
        uint64_t cnt_pa = (uint64_t)m->regs[(VDEC_VP9VLD_OFF + 0x1E0U) / 4U];
        uint32_t off = 0U;
        struct mock_buf *cb = mock_find_buf_by_iova(m, cnt_pa, &off);
        m->vp9_wdma_cnt++;
        m->regs[(VDEC_VP9VLD_OFF + 0x1ECU) / 4U] = 1U;
        if (cb && off + VDEC_VP9_COUNT_TBL_SIZE <= cb->size) {
            uint8_t *p = cb->mem + off;
            memset(p, 0, VDEC_VP9_COUNT_TBL_SIZE);
            mock_put_le32(p, 0x0000U, 24U);
            mock_put_le32(p, 0x1000U, 4U);
            mock_put_le32(p, 0x1004U, 2U);
            mock_put_le32(p, 0x1008U, 2U);
            mock_put_le32(p, 0x100CU, 16U);
            mock_put_le32(p, 0x3100U, 18U);
            mock_put_le32(p, 0x3104U, 2U);
            mock_put_le32(p, 0x3120U, 16U);
            mock_put_le32(p, 0x3124U, 4U);
            mock_put_le32(p, 0x3620U, 15U);
            mock_put_le32(p, 0x3624U, 5U);
        }
    } else if (offset == VDEC_REG_VLD_RPTR) {
        uint32_t off = 0U;
        struct mock_buf *b = mock_find_buf_by_iova(m, (uint64_t)value, &off);
        if (b) {
            m->vp8_vld1_buf_idx = (uint8_t)(b - m->bufs);
            m->vp8_vld1_bit_pos = (off & ~0xFU) * 8U;
            m->vp9_vld_buf_idx = (uint8_t)(b - m->bufs);
            m->vp9_vld_byte_pos = off & ~0xFU;
        }
    } else if (offset == (VDEC_VP8VLD2_OFF + 0x0B0U)) {
        uint32_t off = 0U;
        struct mock_buf *b = mock_find_buf_by_iova(m, (uint64_t)value, &off);
        if (b) {
            m->vp8_vld2_buf_idx = (uint8_t)(b - m->bufs);
            m->vp8_vld2_bit_pos = (off & ~0xFU) * 8U;
        }
    } else if (offset == (VDEC_VP8VLD_OFF + 0x100U)) {
        m->vp8_coef_addr = (value >> 2) % 96U;
        m->vp8_coef_word = 0U;
    } else if (offset == (VDEC_VP8VLD_OFF + 0x104U)) {
        if (m->vp8_coef_addr < 96U && m->vp8_coef_word < 3U) {
            m->vp8_coef_sram[m->vp8_coef_addr][m->vp8_coef_word++] = value;
        }
    } else if (offset == (VDEC_VP8VLD_OFF + 0x108U)) {
        m->vp8_ctx_addr = (value >> 2) % 8U;
        m->vp8_ctx_word = 0U;
    } else if (offset == (VDEC_VP8VLD_OFF + 0x10CU)) {
        if (m->vp8_ctx_addr < 8U && m->vp8_ctx_word < 3U) {
            m->vp8_ctx_sram[m->vp8_ctx_addr][m->vp8_ctx_word++] = value;
        }
    } else if (offset == (VDEC_VP8VLD_OFF + 0x120U)) {
        m->vp8_mv_head = value;
    } else if (offset == (VDEC_VP8VLD_OFF + 0x148U) && value == 1U) {
        mock_vp8_run_coef_upd(m);
        m->regs[offset / 4U] = 0U;
    } else if (offset == (VDEC_VP8VLD_OFF + 0x14CU) && value == 1U) {
        mock_vp8_run_mv_upd(m);
        m->regs[offset / 4U] = 0U;
    } else if (offset == (VDEC_MC_OFF + 0x93CU)) {
        m->vp8_sram_addr = value & 0xFFFFU;
    } else if (offset == (VDEC_MC_OFF + 0x940U)) {
        m->vp8_sram_writes++;
        if (m->vp8_sram_addr < 0x440U) {
            m->vp8_internal_sram[m->vp8_sram_addr] = value;
        }
    } else if (offset == (VDEC_VP8VLD_OFF + 0x0B8U)) {
        if (value == 1U) {
            m->vp8_trig_hi_cnt++;
        } else if (value == 0U) {
            m->vp8_trig_lo_cnt++;
        }
    }
}

static uint32_t mock_reg_read(void *ctx, uint32_t offset) {
    struct mock_hw *m = (struct mock_hw *)ctx;

    if (offset == VDEC_REG_VLD_FETCH_RDY || offset == (VDEC_VP8VLD2_OFF + 0x0E8U)) {
        return 1U;
    }
    if (offset == VDEC_REG_VLD_SRAM_STAT || offset == (VDEC_VP8VLD2_OFF + 0x0F4U)) {
        return 1U;
    }
    if (offset == (VDEC_MISC_OFF + 0x104U)) {
        return 0x11U;
    }
    if (offset == (VDEC_VP9VLD_OFF + 0x020U)) {
        m->vp9_vld_byte_pos++;
        return 0U;
    }
    if (offset == (VDEC_VP9VLD_OFF + 0x084U)) {
        return mock_vp8_bd_lit(&m->vp9_bd, 1U);
    }
    if (offset == (VDEC_VP9VLD_OFF + 0x088U)) {
        return mock_vp8_bd_lit(&m->vp9_bd, 2U);
    }
    if (offset == (VDEC_VP8VLD_OFF + 0x174U)) {
        return m->vp8_inject_pfr;
    }
    if (offset == (VDEC_VP8VLD_OFF + 0x170U)) {
        return m->vp8_inject_vokr;
    }
    if (offset == (VDEC_VP8VLD_OFF + 0x110U)) {
        uint8_t idx = m->vp8_vld1_buf_idx;
        uint32_t byte_off = m->vp8_vld1_bit_pos >> 3;
        memset(&m->vp8_bd, 0, sizeof(m->vp8_bd));
        if (idx < MOCK_MAX_BUFFERS && m->bufs[idx].in_use && byte_off < m->bufs[idx].size) {
            m->vp8_bd.data = m->bufs[idx].mem + byte_off;
            m->vp8_bd.size = m->bufs[idx].size - byte_off;
            m->vp8_bd.range = 255U;
            m->vp8_bd.value = m->vp8_bd.data[0];
            m->vp8_bd.byte_pos = 1U;
            m->vp8_bd.bit_pos = 0U;
        }
        return 0U;
    }
    if (offset == (VDEC_VP8VLD_OFF + 0x114U)) {
        return 0U;
    }
    if (offset >= VDEC_VP8VLD_OFF && offset <= VDEC_VP8VLD_OFF + 0x080U) {
        uint32_t n = (offset - VDEC_VP8VLD_OFF) / 4U;
        uint32_t peek = mock_vp8_peek_bits(m, 0U);
        if (n > 0U) {
            m->vp8_vld1_bit_pos += n;
        }
        return peek;
    }
    if (offset >= VDEC_VP8VLD_OFF + 0x200U && offset <= VDEC_VP8VLD_OFF + 0x280U) {
        uint32_t n = (offset - (VDEC_VP8VLD_OFF + 0x200U)) / 4U;
        uint32_t peek = mock_vp8_peek_bits(m, 1U);
        if (n > 0U) {
            m->vp8_vld2_bit_pos += n;
        }
        return peek;
    }
    if (offset >= VDEC_VP8VLD_OFF + 0x084U && offset <= VDEC_VP8VLD_OFF + 0x0A0U) {
        uint32_t n = (offset - (VDEC_VP8VLD_OFF + 0x080U)) / 4U;
        return mock_vp8_bd_lit(&m->vp8_bd, n);
    }
    if (offset == (VDEC_VP8VLD_OFF + 0x104U)) {
        if (m->vp8_coef_addr < 96U && m->vp8_coef_word < 3U) {
            return m->vp8_coef_sram[m->vp8_coef_addr][m->vp8_coef_word++];
        }
        return 0U;
    }
    if (offset == (VDEC_VP8VLD_OFF + 0x10CU)) {
        if (m->vp8_ctx_addr < 8U && m->vp8_ctx_word < 3U) {
            return m->vp8_ctx_sram[m->vp8_ctx_addr][m->vp8_ctx_word++];
        }
        return 0U;
    }
    if (offset == (VDEC_VP8VLD_OFF + 0x120U)) {
        return m->vp8_mv_head;
    }
    if (offset == (VDEC_MC_OFF + 0x940U)) {
        m->vp8_sram_reads++;
        if (m->vp8_sram_addr < 0x440U) {
            return m->vp8_internal_sram[m->vp8_sram_addr];
        }
        return 0U;
    }
    if (offset < MTK_VDEC_HW_REG_SIZE) {
        return m->regs[offset / 4U];
    }
    return 0U;
}

static int mock_lock_core(void *ctx, uint64_t ap_inst_addr, uint32_t ctx_id) {
    struct mock_hw *m = (struct mock_hw *)ctx;

    (void)ap_inst_addr;
    (void)ctx_id;
    if (m->inject_lock_rc != 0) {
        return m->inject_lock_rc;
    }
    m->lock_cnt++;
    return 0;
}

static int mock_unlock_core(void *ctx, uint64_t ap_inst_addr, uint32_t ctx_id) {
    struct mock_hw *m = (struct mock_hw *)ctx;

    (void)ap_inst_addr;
    (void)ctx_id;
    m->unlock_cnt++;
    return 0;
}

static int mock_wait_isr(void *ctx, uint64_t ap_inst_addr, uint32_t ctx_id,
                         uint32_t hw_id, int32_t *out_status) {
    struct mock_hw *m = (struct mock_hw *)ctx;

    (void)ap_inst_addr;
    (void)ctx_id;
    (void)hw_id;
    if (out_status) {
        *out_status = m->inject_isr_status;
    }
    return m->inject_isr_rc;
}

static int mock_alloc_mva(void *ctx, uint32_t size, bool map_cpu, bool cacheable,
                          struct vdec_mva_buf *out) {
    struct mock_hw *m = (struct mock_hw *)ctx;
    uint32_t alloc_sz = (size + 4095U) & ~4095U;

    if (cacheable) {
        m->saw_cacheable_alloc = true;
    }
    if (alloc_sz == 0U) {
        alloc_sz = 4096U;
    }
    for (uint32_t i = 0U; i < MOCK_MAX_BUFFERS; i++) {
        if (!m->bufs[i].in_use) {
            m->bufs[i].in_use = true;
            m->bufs[i].is_mva = true;
            m->bufs[i].iova = m->next_iova;
            m->bufs[i].size = alloc_sz;
            m->bufs[i].mem = (uint8_t *)calloc(1U, alloc_sz);
            TEST_ASSERT(m->bufs[i].mem != NULL);
            m->next_iova += (uint64_t)alloc_sz + 0x10000ULL;
            m->active_mvas++;
            m->total_allocs++;

            memset(out, 0, sizeof(*out));
            out->iova = m->bufs[i].iova;
            out->va_id = i + 1U;
            out->cpu_va = map_cpu ? m->bufs[i].mem : NULL;
            out->size = alloc_sz;
            out->cacheable = cacheable;
            return 0;
        }
    }
    return -ENOMEM;
}

static void mock_free_mva(void *ctx, struct vdec_mva_buf *buf) {
    struct mock_hw *m = (struct mock_hw *)ctx;

    for (uint32_t i = 0U; i < MOCK_MAX_BUFFERS; i++) {
        if (m->bufs[i].in_use && m->bufs[i].is_mva && m->bufs[i].iova == buf->iova) {
            free(m->bufs[i].mem);
            memset(&m->bufs[i], 0, sizeof(m->bufs[i]));
            TEST_ASSERT(m->active_mvas > 0U);
            m->active_mvas--;
            memset(buf, 0, sizeof(*buf));
            return;
        }
    }
    TEST_ASSERT(0);
}

static void *mock_map_iova(void *ctx, uint64_t iova, uint32_t size, bool cacheable) {
    struct mock_hw *m = (struct mock_hw *)ctx;
    uint32_t off = 0U;
    struct mock_buf *b = mock_find_buf_by_iova(m, iova, &off);

    if (cacheable) {
        m->saw_cacheable_map = true;
    }
    TEST_ASSERT(b != NULL);
    TEST_ASSERT(off + size <= b->size);
    m->active_maps++;
    return b->mem + off;
}

static void mock_unmap_iova(void *ctx, void *va, uint32_t size) {
    struct mock_hw *m = (struct mock_hw *)ctx;

    (void)size;
    if (!va) {
        return;
    }
    for (uint32_t i = 0U; i < MOCK_MAX_BUFFERS; i++) {
        if (m->bufs[i].in_use && m->bufs[i].is_mva && m->bufs[i].mem == va) {
            return;
        }
    }
    TEST_ASSERT(m->active_maps > 0U);
    m->active_maps--;
}

static void mock_hw_init(struct mock_hw *m, struct vdec_hw_ops *ops) {
    memset(m, 0, sizeof(*m));
    m->next_iova = 0x20000000ULL;
    m->vp8_inject_pfr = 1U;
    m->vp8_inject_vokr = 1U;

    memset(ops, 0, sizeof(*ops));
    ops->ctx = m;
    ops->reg_write = mock_reg_write;
    ops->reg_read = mock_reg_read;
    ops->lock_core = mock_lock_core;
    ops->unlock_core = mock_unlock_core;
    ops->wait_isr = mock_wait_isr;
    ops->alloc_mva = mock_alloc_mva;
    ops->free_mva = mock_free_mva;
    ops->map_iova = mock_map_iova;
    ops->unmap_iova = mock_unmap_iova;
}

static void mock_hw_destroy(struct mock_hw *m) {
    for (uint32_t i = 0U; i < MOCK_MAX_BUFFERS; i++) {
        if (m->bufs[i].in_use) {
            free(m->bufs[i].mem);
            memset(&m->bufs[i], 0, sizeof(m->bufs[i]));
        }
    }
}

static bool mock_find_write(const struct mock_hw *m, uint32_t offset, bool last, uint32_t *out) {
    bool found = false;
    uint32_t v = 0U;

    for (uint32_t i = 0U; i < m->write_cnt; i++) {
        if (m->writes[i].offset == offset) {
            v = m->writes[i].value;
            found = true;
            if (!last) {
                break;
            }
        }
    }
    if (found && out) {
        *out = v;
    }
    return found;
}

struct ivf_frame {
    uint8_t *data;
    uint32_t size;
    uint64_t pts;
};

struct ivf_stream {
    struct ivf_frame *frames;
    uint32_t count;
    uint32_t width;
    uint32_t height;
};

static uint32_t rd_le32(const uint8_t *p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static uint16_t rd_le16(const uint8_t *p) {
    return (uint16_t)((uint32_t)p[0] | ((uint32_t)p[1] << 8));
}

static void ivf_load(const char *path, struct ivf_stream *out) {
    FILE *fp = fopen(path, "rb");
    uint8_t hdr[32];
    uint32_t cap = 64U;

    TEST_ASSERT(fp != NULL);
    TEST_ASSERT(fread(hdr, 1U, 32U, fp) == 32U);
    TEST_ASSERT(memcmp(hdr, "DKIF", 4U) == 0);

    memset(out, 0, sizeof(*out));
    out->width = rd_le16(hdr + 12);
    out->height = rd_le16(hdr + 14);
    out->frames = (struct ivf_frame *)calloc(cap, sizeof(*out->frames));
    TEST_ASSERT(out->frames != NULL);

    for (;;) {
        uint8_t fhdr[12];
        uint32_t fsz;
        uint64_t pts;

        if (fread(fhdr, 1U, 12U, fp) != 12U) {
            break;
        }
        fsz = rd_le32(fhdr);
        pts = (uint64_t)rd_le32(fhdr + 4) | ((uint64_t)rd_le32(fhdr + 8) << 32);
        if (out->count >= cap) {
            cap *= 2U;
            out->frames = (struct ivf_frame *)realloc(out->frames, cap * sizeof(*out->frames));
            TEST_ASSERT(out->frames != NULL);
        }
        out->frames[out->count].data = (uint8_t *)malloc(fsz ? fsz : 1U);
        TEST_ASSERT(out->frames[out->count].data != NULL);
        if (fsz > 0U) {
            TEST_ASSERT(fread(out->frames[out->count].data, 1U, fsz, fp) == fsz);
        }
        out->frames[out->count].size = fsz;
        out->frames[out->count].pts = pts;
        out->count++;
    }
    fclose(fp);
    TEST_ASSERT(out->count > 0U);
}

static void ivf_free(struct ivf_stream *s) {
    for (uint32_t i = 0U; i < s->count; i++) {
        free(s->frames[i].data);
    }
    free(s->frames);
    memset(s, 0, sizeof(*s));
}

static void run_ffmpeg(const char *cmd) {
    int rc = system(cmd);
    TEST_ASSERT(rc == 0);
}

static void test_vp9_prob_sram_and_count_adapt(void) {
    struct vdec_vp9_frame_ctx fc;
    struct vdec_vp9_frame_hdr hdr;
    uint32_t s0_coef[VDEC_VP9_PROB_SRAM0_COEF_WORDS];
    uint32_t s1_coef[VDEC_VP9_PROB_SRAM1_COEF_WORDS];
    uint32_t s0_mode[VDEC_VP9_PROB_SRAM0_MODE_WORDS];
    uint32_t s1_mode[VDEC_VP9_PROB_SRAM1_MODE_WORDS];
    uint8_t cnt_tbl[VDEC_VP9_COUNT_TBL_SIZE];

    vdec_vp9_default_frame_ctx(&fc);
    fc.coef[0][0][0][1][5][0] = 0x11U;
    fc.coef[0][0][0][1][5][1] = 0x22U;
    fc.coef[0][0][0][1][5][2] = 0x33U;
    fc.mv.sign[0] = 0xA1U;
    fc.mv.sign[1] = 0xB2U;
    fc.mv.classes[0][0] = 0xA3U;
    fc.mv.classes[1][0] = 0xB4U;
    fc.mv.class0_bit[0] = 0xC1U;
    fc.mv.class0_bit[1] = 0xD2U;
    fc.mv.hp[0] = 0xE1U;
    fc.mv.hp[1] = 0xF2U;

    vdec_vp9_pack_prob_sram(&fc, s0_coef, s1_coef, s0_mode, s1_mode);

    TEST_ASSERT(s0_coef[0] == (195U | (29U << 8) | (183U << 16) | (84U << 24)));
    TEST_ASSERT(s1_coef[0] == 0U);
    TEST_ASSERT((s0_coef[7] >> 24) == 0x11U);
    TEST_ASSERT((s1_coef[1] & 0xFFFFU) == (0x22U | (0x33U << 8)));
    TEST_ASSERT((s0_mode[56] & 0xFFFFU) == (0xA1U | (0xA3U << 8)));
    TEST_ASSERT((s0_mode[60] & 0xFFFFU) == (0xB2U | (0xB4U << 8)));
    TEST_ASSERT((s0_mode[64] & 0xFFU) == 0xC1U);
    TEST_ASSERT((s0_mode[68] & 0xFFU) == 0xD2U);
    TEST_ASSERT(((s0_mode[74] >> 16) & 0xFFU) == 0xE1U);
    TEST_ASSERT(((s0_mode[78] >> 16) & 0xFFU) == 0xF2U);
    TEST_ASSERT(s1_mode[30] == (9U | (102U << 8) | (187U << 16) | (225U << 24)));

    memset(cnt_tbl, 0, sizeof(cnt_tbl));
    memset(&hdr, 0, sizeof(hdr));
    hdr.frame_type = VDEC_VP9_INTER_FRAME;
    hdr.tx_mode = VDEC_VP9_TX_MODE_SELECT;
    hdr.interp_filter = VDEC_VP9_INTERP_SWITCHABLE;
    hdr.allow_high_precision_mv = 1U;

    vdec_vp9_default_frame_ctx(&fc);
    mock_put_le32(cnt_tbl, 0x0000U, 24U);
    mock_put_le32(cnt_tbl, 0x1000U, 20U);
    mock_put_le32(cnt_tbl, 0x1004U, 2U);
    mock_put_le32(cnt_tbl, 0x1008U, 2U);
    mock_put_le32(cnt_tbl, 0x100CU, 12U);
    mock_put_le32(cnt_tbl, 0x3100U, 20U);
    mock_put_le32(cnt_tbl, 0x3104U, 0U);
    mock_put_le32(cnt_tbl, 0x3118U, 0U);
    mock_put_le32(cnt_tbl, 0x311CU, 20U);
    mock_put_le32(cnt_tbl, 0x3120U, 0U);
    mock_put_le32(cnt_tbl, 0x3124U, 20U);
    mock_put_le32(cnt_tbl, 0x3140U, 20U);
    mock_put_le32(cnt_tbl, 0x3144U, 0U);
    mock_put_le32(cnt_tbl, 0x3620U, 0U);
    mock_put_le32(cnt_tbl, 0x3624U, 20U);
    mock_put_le32(cnt_tbl, 0x35D0U, 20U);
    mock_put_le32(cnt_tbl, 0x35D4U, 0U);
    mock_put_le32(cnt_tbl, 0x3740U, 20U);
    mock_put_le32(cnt_tbl, 0x3744U, 0U);

    {
        struct vdec_vp9_frame_ctx pre_fc;
        struct vdec_vp9_frame_ctx dst_fc;
        uint8_t old_p0;
        uint8_t old_is_inter;
        uint8_t old_is_inter3;
        uint8_t old_comp_mode0;
        uint8_t old_comp_mode4;
        uint8_t old_skip;
        uint8_t old_tx8;
        uint8_t old_mv1_sign;
        uint8_t old_sref;

        vdec_vp9_default_frame_ctx(&pre_fc);
        dst_fc = pre_fc;
        old_p0 = pre_fc.coef[0][0][0][0][0][0];
        old_is_inter = pre_fc.is_inter[0];
        old_is_inter3 = pre_fc.is_inter[3];
        old_comp_mode0 = pre_fc.comp_mode[0];
        old_comp_mode4 = pre_fc.comp_mode[4];
        old_skip = pre_fc.skip[0];
        old_tx8 = pre_fc.tx8[0][0];
        old_mv1_sign = pre_fc.mv.sign[1];
        old_sref = pre_fc.single_ref[0][0];

        dst_fc.coef[0][0][0][0][0][0] = 77U;
        dst_fc.coef[0][0][0][0][1][0] = 88U;
        dst_fc.single_ref[0][0] = 99U;
        hdr.comp_pred_mode = VDEC_VP9_COMPOUND_PRED_ONLY;

        vdec_vp9_adapt_probs_from_count_table(&pre_fc, &dst_fc, cnt_tbl, &hdr, false);

        TEST_ASSERT(dst_fc.coef[0][0][0][0][0][0] != old_p0);
        TEST_ASSERT(dst_fc.coef[0][0][0][0][0][0] == 166U);
        TEST_ASSERT(dst_fc.coef[0][0][0][0][1][0] == pre_fc.coef[0][0][0][0][1][0]);
        TEST_ASSERT(dst_fc.single_ref[0][0] == old_sref);
        TEST_ASSERT(dst_fc.is_inter[0] > old_is_inter);
        TEST_ASSERT(dst_fc.is_inter[3] < old_is_inter3);
        TEST_ASSERT(dst_fc.comp_mode[0] < old_comp_mode0);
        TEST_ASSERT(dst_fc.comp_mode[4] > old_comp_mode4);
        TEST_ASSERT(dst_fc.skip[0] < old_skip);
        TEST_ASSERT(dst_fc.tx8[0][0] > old_tx8);
        TEST_ASSERT(dst_fc.mv.sign[1] > old_mv1_sign);

        dst_fc = pre_fc;
        vdec_vp9_adapt_probs_from_count_table(&pre_fc, &dst_fc, cnt_tbl, &hdr, true);
        TEST_ASSERT(dst_fc.coef[0][0][0][0][0][0] == 162U);
    }

    {
        struct {
            uint32_t low;
            uint32_t range;
            int32_t count;
            uint8_t buf[512];
            size_t len;
        } enc;
        struct vdec_vp9_frame_hdr mv_hdr;
        struct vdec_vp9_frame_ctx mv_fc;

        memset(&enc, 0, sizeof(enc));
        enc.range = 255U;
        enc.count = -24;

#define TEST_BOOL_ENC_BIT(bit_val, prob_val)                                    \
        do {                                                                    \
            uint32_t split = 1U + (((enc.range - 1U) * (uint32_t)(prob_val)) >> 8); \
            if ((bit_val) != 0U) {                                              \
                enc.low += split;                                               \
                enc.range -= split;                                             \
            } else {                                                            \
                enc.range = split;                                              \
            }                                                                   \
            while (enc.range < 128U) {                                          \
                enc.range <<= 1;                                                \
                if ((enc.low & 0x80000000U) != 0U) {                            \
                    size_t k = enc.len;                                         \
                    while (k > 0U && enc.buf[k - 1U] == 0xFFU) {                \
                        enc.buf[k - 1U] = 0U;                                   \
                        k--;                                                    \
                    }                                                           \
                    if (k > 0U) {                                               \
                        enc.buf[k - 1U]++;                                      \
                    }                                                           \
                }                                                               \
                enc.low <<= 1;                                                  \
                enc.count++;                                                    \
                if (enc.count == 0) {                                           \
                    TEST_ASSERT(enc.len < sizeof(enc.buf));                     \
                    enc.buf[enc.len++] = (uint8_t)(enc.low >> 24);              \
                    enc.low &= 0x00FFFFFFU;                                     \
                    enc.count = -8;                                             \
                }                                                               \
            }                                                                   \
        } while (0)

        TEST_BOOL_ENC_BIT(0U, 128U);
        TEST_BOOL_ENC_BIT(0U, 128U);
        TEST_BOOL_ENC_BIT(0U, 128U);
        TEST_BOOL_ENC_BIT(0U, 128U);
        for (uint32_t i = 0U; i < 3U; i++) {
            TEST_BOOL_ENC_BIT(0U, 252U);
        }
        for (uint32_t i = 0U; i < 21U; i++) {
            TEST_BOOL_ENC_BIT(0U, 252U);
        }
        for (uint32_t i = 0U; i < 4U; i++) {
            TEST_BOOL_ENC_BIT(0U, 252U);
        }
        for (uint32_t i = 0U; i < 10U; i++) {
            TEST_BOOL_ENC_BIT(0U, 252U);
        }
        for (uint32_t i = 0U; i < 36U; i++) {
            TEST_BOOL_ENC_BIT(0U, 252U);
        }
        for (uint32_t i = 0U; i < 48U; i++) {
            TEST_BOOL_ENC_BIT(0U, 252U);
        }
        {
            const uint32_t raws[3] = { 0U, 16U, 127U };
            for (uint32_t j = 0U; j < 3U; j++) {
                TEST_BOOL_ENC_BIT(1U, 252U);
                for (int b = 6; b >= 0; b--) {
                    TEST_BOOL_ENC_BIT((raws[j] >> (uint32_t)b) & 1U, 128U);
                }
            }
        }
        for (uint32_t i = 0U; i < 62U; i++) {
            TEST_BOOL_ENC_BIT(0U, 252U);
        }
        for (uint32_t i = 0U; i < 32U; i++) {
            TEST_BOOL_ENC_BIT(0U, 128U);
        }
#undef TEST_BOOL_ENC_BIT

        memset(&mv_hdr, 0, sizeof(mv_hdr));
        mv_hdr.frame_type = VDEC_VP9_INTER_FRAME;
        mv_hdr.interp_filter = VDEC_VP9_INTERP_EIGHTTAP;
        mv_hdr.allow_high_precision_mv = 0U;
        vdec_vp9_default_frame_ctx(&mv_fc);
        TEST_ASSERT(vdec_vp9_parse_compressed(enc.buf, enc.len, &mv_hdr, &mv_fc) == 0);
        TEST_ASSERT(mv_fc.mv.joint[0] == 1U);
        TEST_ASSERT(mv_fc.mv.joint[1] == 33U);
        TEST_ASSERT(mv_fc.mv.joint[2] == 255U);
    }
}

static void test_vp9_real_streams_and_hw(void) {
    const char *p0_path = "/tmp/vdec_test_vp9_p0.ivf";
    const char *mt_path = "/tmp/vdec_test_vp9_mt.ivf";
    const char *qhd_path = "/tmp/vdec_test_vp9_qhd.ivf";
    const char *p2_path = "/tmp/vdec_test_vp9_p2.ivf";
    struct ivf_stream s_p0;
    struct ivf_stream s_mt;
    struct ivf_stream s_qhd;
    struct ivf_stream s_p2;
    struct mock_hw m;
    struct vdec_hw_ops hw_ops;
    struct vdec_vsi vsi;
    void *priv = NULL;
    uint32_t superframe_cnt = 0U;
    uint32_t inv_subframe_cnt = 0U;
    uint32_t disp_total = 0U;
    uint64_t fb_iova_pool[12];
    uint32_t fb_size;

    run_ffmpeg("ffmpeg -y -loglevel error -f lavfi -i testsrc2=s=320x240:r=30:d=1.2 "
               "-c:v libvpx-vp9 -profile:v 0 -pix_fmt yuv420p -frame-parallel 0 -pass 1 "
               "-passlogfile /tmp/vdec_test_vp9_pass -b:v 250k -lag-in-frames 25 "
               "-auto-alt-ref 1 -f null /dev/null");
    run_ffmpeg("ffmpeg -y -loglevel error -f lavfi -i testsrc2=s=320x240:r=30:d=1.2 "
               "-c:v libvpx-vp9 -profile:v 0 -pix_fmt yuv420p -frame-parallel 0 -pass 2 "
               "-passlogfile /tmp/vdec_test_vp9_pass -b:v 250k -lag-in-frames 25 "
               "-auto-alt-ref 1 -frames:v 30 /tmp/vdec_test_vp9_p0.ivf");
    run_ffmpeg("ffmpeg -y -loglevel error -f lavfi -i testsrc2=s=1280x720:r=30:d=0.1 "
               "-c:v libvpx-vp9 -profile:v 0 -pix_fmt yuv420p -frame-parallel 0 "
               "-tile-columns 2 -tile-rows 2 -frames:v 2 /tmp/vdec_test_vp9_mt.ivf");
    run_ffmpeg("ffmpeg -y -loglevel error -f lavfi -i testsrc2=s=2560x1440:r=30:d=0.05 "
               "-c:v libvpx-vp9 -profile:v 0 -pix_fmt yuv420p -frames:v 1 /tmp/vdec_test_vp9_qhd.ivf");
    run_ffmpeg("ffmpeg -y -loglevel error -f lavfi -i testsrc2=s=320x240:r=30:d=0.1 "
               "-c:v libvpx-vp9 -profile:v 2 -pix_fmt yuv420p10le -frames:v 2 /tmp/vdec_test_vp9_p2.ivf");

    ivf_load(p0_path, &s_p0);
    ivf_load(mt_path, &s_mt);
    ivf_load(qhd_path, &s_qhd);
    ivf_load(p2_path, &s_p2);

    mock_hw_init(&m, &hw_ops);
    TEST_ASSERT(vdec_vp9_codec_ops.codec_id == VDEC_CODEC_VP9);
    TEST_ASSERT(vdec_vp9_codec_ops.codec_bit == (1U << 2));
    TEST_ASSERT(vdec_vp9_codec_ops.fourcc == VCU_PIX_FMT_VP9);
    TEST_ASSERT(vdec_vp9_codec_ops.init(&priv, &hw_ops, 0x1000ULL, 1U) == 0);

    memset(&vsi, 0, sizeof(vsi));
    {
        uint64_t bs0 = mock_register_ext_buf(&m, s_p0.frames[0].data, s_p0.frames[0].size);
        uint32_t data[6] = { s_p0.frames[0].size, 0U, 0U, 0U, 0U, 0U };
        vsi.dec.bs_dma = bs0;
        vsi.dec.vdec_bs_va = 0xAA00ULL;
        vsi.dec.vdec_fb_va = 0ULL;
        TEST_ASSERT(vdec_vp9_codec_ops.start(priv, &vsi, data) == 0);
        TEST_ASSERT(vsi.dec.vdec_changed_info == VDEC_RES_CHANGE);
        TEST_ASSERT(vsi.pic.pic_w == 320U && vsi.pic.pic_h == 240U);
        TEST_ASSERT(vsi.pic.buf_w == 320U && vsi.pic.buf_h == 256U);
        TEST_ASSERT(vsi.pic.fb_sz[0] == 320U * 256U * 3U / 2U);
        TEST_ASSERT(vsi.dec.dpb_sz == 8U);
        TEST_ASSERT(vsi.dec.fb_num_planes == 1U);
        TEST_ASSERT(m.lock_cnt == 0U && m.unlock_cnt == 0U);
        mock_release_ext_buf(&m, bs0);
    }

    fb_size = vsi.pic.fb_sz[0];
    for (uint32_t i = 0U; i < 12U; i++) {
        fb_iova_pool[i] = mock_register_ext_buf(&m, NULL, fb_size);
    }

    for (uint32_t f = 0U; f < s_p0.count; f++) {
        struct vdec_vp9_superframe sf;
        uint64_t bs_iova = mock_register_ext_buf(&m, s_p0.frames[f].data, s_p0.frames[f].size);
        uint32_t data[6] = { s_p0.frames[f].size, 0U, 0U, 0U, 0U, 0U };
        uint32_t fb_idx = f % 12U;

        TEST_ASSERT(vdec_vp9_split_superframe(s_p0.frames[f].data, s_p0.frames[f].size, &sf) == 0);
        if (sf.is_superframe && sf.count >= 2U) {
            superframe_cnt++;
        }
        for (uint32_t k = 0U; k < sf.count; k++) {
            uint8_t b0 = s_p0.frames[f].data[sf.frames[k].offset];
            if (((b0 >> 6) & 3U) == 2U && ((b0 >> 3) & 1U) == 0U && ((b0 >> 1) & 1U) == 0U) {
                inv_subframe_cnt++;
            }
        }

        m.write_cnt = 0U;
        m.vp9_init_bool_cnt = 0U;
        m.vp9_prob_upd_mask = 0U;
        m.regs[(VDEC_VP9VLD_OFF + 0x0CCU) / 4U] = 0U;
        vsi.list_disp.count = 0U;
        vsi.list_disp.read_idx = 0U;
        vsi.list_disp.write_idx = 0U;
        vsi.list_free.count = 0U;
        vsi.list_free.read_idx = 0U;
        vsi.list_free.write_idx = 0U;
        vsi.list_free_bs.count = 0U;
        vsi.list_free_bs.read_idx = 0U;
        vsi.list_free_bs.write_idx = 0U;

        vsi.dec.bs_dma = bs_iova;
        vsi.dec.vdec_bs_va = 0xB000ULL + f;
        vsi.dec.vdec_fb_va = 0xF000ULL + fb_idx;
        vsi.dec.fb_dma[0] = fb_iova_pool[fb_idx];
        vsi.dec.fb_num_planes = 1U;
        vsi.dec.timestamp = 1000ULL * (f + 1U);

        TEST_ASSERT(vdec_vp9_codec_ops.start(priv, &vsi, data) == 0);
        TEST_ASSERT(vsi.list_free_bs.count == 1U);
        TEST_ASSERT(m.lock_cnt == m.unlock_cnt);
        disp_total += vsi.list_disp.count;

        if (f == 0U) {
            uint32_t val = 0U;
            bool saw_p0_190 = false;
            bool saw_p1_7e = false;
            bool saw_p1_70 = false;
            for (uint32_t wi = 0U; wi < m.write_cnt; wi++) {
                if (m.writes[wi].offset == VDEC_VP9VLD_OFF + 0x198U &&
                    m.writes[wi].value == 0x00010190U) {
                    saw_p0_190 = true;
                }
                if (m.writes[wi].offset == VDEC_VP9VLD_OFF + 0x1A0U &&
                    m.writes[wi].value == 0x0001007EU) {
                    saw_p1_7e = true;
                }
                if (m.writes[wi].offset == VDEC_VP9VLD_OFF + 0x1A0U &&
                    m.writes[wi].value == 0x00010070U) {
                    saw_p1_70 = true;
                }
            }
            TEST_ASSERT(mock_find_write(&m, VDEC_REG_MISC_MODE, true, &val) && val == 3U);
            TEST_ASSERT(mock_find_write(&m, VDEC_REG_MISC_CLK_CFG0, true, &val) && val == 0xFDFFU);
            TEST_ASSERT(mock_find_write(&m, VDEC_REG_MISC_CLK_CFG1, true, &val) && val == 0x71E31182U);
            TEST_ASSERT(mock_find_write(&m, VDEC_REG_MISC_CLK_CFG2, true, &val) && val == 0xFFFFF041U);
            TEST_ASSERT(!mock_find_write(&m, VDEC_REG_VLDTOP_BITDEPTH, true, &val));
            TEST_ASSERT(!mock_find_write(&m, VDEC_VLDTOP_OFF + 0x118U, true, &val));
            TEST_ASSERT(!mock_find_write(&m, VDEC_VLDTOP_OFF + 0x11CU, true, &val));
            TEST_ASSERT(saw_p0_190 && saw_p1_7e && saw_p1_70);
            TEST_ASSERT(m.vp9_init_bool_cnt == 1U);
            TEST_ASSERT((m.vp9_prob_upd_mask & 0x0006U) == 0x0006U);
            TEST_ASSERT((m.vp9_prob_upd_mask & 0x3FF8U) == 0U);
            TEST_ASSERT(mock_find_write(&m, VDEC_VP8VLD2_OFF + 0x0B4U, true, &val) && val != 0U);
            TEST_ASSERT(mock_find_write(&m, VDEC_VP8VLD2_OFF + 0x0B8U, true, &val) && val != 0U);
            TEST_ASSERT(mock_find_write(&m, VDEC_VP8VLD2_OFF + 0x0ECU, true, &val) &&
                        (val & 0x10000000U) != 0U);
            TEST_ASSERT(mock_find_write(&m, VDEC_VP8VLD2_OFF + 0x140U, true, &val) &&
                        val == 0x00100014U);
            TEST_ASSERT(!mock_find_write(&m, VDEC_VLD2_OFF + 0x0B4U, true, &val));
            TEST_ASSERT(!mock_find_write(&m, VDEC_VLD2_OFF + 0x140U, true, &val));
            TEST_ASSERT(mock_find_write(&m, VDEC_VP9VLD_OFF + 0x0A8U, true, &val) &&
                        ((val >> 3) & 1U) == 0U);
            TEST_ASSERT(mock_find_write(&m, VDEC_VP9VLD_OFF + 0x0BCU, true, &val) && val == 0x00010111U);
        } else if (m.vp9_init_bool_cnt > 0U) {
            TEST_ASSERT((m.vp9_prob_upd_mask & 0x1E2EU) == 0x1E2EU);
        }

        mock_release_ext_buf(&m, bs_iova);
    }

    TEST_ASSERT(superframe_cnt > 0U);
    TEST_ASSERT(inv_subframe_cnt > 0U);
    TEST_ASSERT(disp_total == s_p0.count);
    TEST_ASSERT(m.vp9_wdma_cnt > 0U);

    {
        uint32_t prev_trig = m.vp9_trig_cnt;
        uint8_t show_ex_frame[1] = { 0x88U };
        uint64_t bs_iova = mock_register_ext_buf(&m, show_ex_frame, 1U);
        uint32_t data[6] = { 1U, 0U, 0U, 0U, 0U, 0U };

        vsi.list_disp.count = 0U;
        vsi.list_disp.read_idx = 0U;
        vsi.list_disp.write_idx = 0U;
        vsi.list_free.count = 0U;
        vsi.list_free.read_idx = 0U;
        vsi.list_free.write_idx = 0U;
        vsi.list_free_bs.count = 0U;
        vsi.list_free_bs.read_idx = 0U;
        vsi.list_free_bs.write_idx = 0U;
        vsi.dec.bs_dma = bs_iova;
        vsi.dec.vdec_bs_va = 0xCC01ULL;
        vsi.dec.vdec_fb_va = 0xF00BU;
        vsi.dec.fb_dma[0] = fb_iova_pool[11];
        vsi.dec.fb_num_planes = 1U;
        vsi.dec.timestamp = 99999ULL;

        TEST_ASSERT(vdec_vp9_codec_ops.start(priv, &vsi, data) == 0);
        TEST_ASSERT(m.vp9_trig_cnt == prev_trig);
        TEST_ASSERT(vsi.list_disp.count == 1U);
        TEST_ASSERT(vsi.list_free_bs.count == 1U);
        mock_release_ext_buf(&m, bs_iova);
    }

    {
        uint8_t intra_only_frame[18] = {
            0xA4U, 0x92U, 0x4DU, 0xC1U, 0x0BU, 0xFCU, 0x04U, 0xFCU,
            0x03U, 0xB8U, 0x00U, 0x00U, 0x20U, 0x00U, 0x00U, 0x00U,
            0x00U, 0x00U
        };
        uint32_t rw[8] = { 320U, 320U, 320U, 320U, 320U, 320U, 320U, 320U };
        uint32_t rh[8] = { 240U, 240U, 240U, 240U, 240U, 240U, 240U, 240U };
        struct vdec_vp9_lf_state lf;
        struct vdec_vp9_seg_state seg;
        struct vdec_vp9_frame_hdr ihdr;
        uint8_t io_pkt[32];
        size_t pos = 0U;
        uint64_t bits = 0ULL;
        uint32_t nbits = 0U;

        memset(io_pkt, 0, sizeof(io_pkt));
        (void)intra_only_frame;
        bits = (bits << 2) | 2U; nbits += 2U;
        bits = (bits << 2) | 0U; nbits += 2U;
        bits = (bits << 1) | 0U; nbits += 1U;
        bits = (bits << 1) | 1U; nbits += 1U;
        bits = (bits << 1) | 0U; nbits += 1U;
        bits = (bits << 1) | 0U; nbits += 1U;
        bits = (bits << 1) | 1U; nbits += 1U;
        bits = (bits << 2) | 0U; nbits += 2U;
        bits = (bits << 8) | 0x49U; nbits += 8U;
        bits = (bits << 8) | 0x83U; nbits += 8U;
        bits = (bits << 8) | 0x42U; nbits += 8U;
        bits = (bits << 8) | 0x01U; nbits += 8U;
        bits = (bits << 16) | 319U; nbits += 16U;
        for (uint32_t i = 0U; i < nbits; i++) {
            uint32_t bit = (uint32_t)((bits >> (nbits - 1U - i)) & 1ULL);
            io_pkt[i >> 3] |= (uint8_t)(bit << (7U - (i & 7U)));
        }
        pos = nbits;
        {
            uint64_t bits2 = 0ULL;
            uint32_t nbits2 = 0U;
            bits2 = (bits2 << 16) | 239U; nbits2 += 16U;
            bits2 = (bits2 << 1) | 0U; nbits2 += 1U;
            bits2 = (bits2 << 1) | 0U; nbits2 += 1U;
            bits2 = (bits2 << 1) | 1U; nbits2 += 1U;
            bits2 = (bits2 << 2) | 0U; nbits2 += 2U;
            bits2 = (bits2 << 6) | 0U; nbits2 += 6U;
            bits2 = (bits2 << 3) | 0U; nbits2 += 3U;
            bits2 = (bits2 << 1) | 0U; nbits2 += 1U;
            bits2 = (bits2 << 8) | 20U; nbits2 += 8U;
            bits2 = (bits2 << 3) | 0U; nbits2 += 3U;
            bits2 = (bits2 << 1) | 0U; nbits2 += 1U;
            bits2 = (bits2 << 1) | 0U; nbits2 += 1U;
            bits2 = (bits2 << 16) | 0U; nbits2 += 16U;
            for (uint32_t i = 0U; i < nbits2; i++) {
                uint32_t bit = (uint32_t)((bits2 >> (nbits2 - 1U - i)) & 1ULL);
                uint32_t idx = (uint32_t)pos + i;
                io_pkt[idx >> 3] |= (uint8_t)(bit << (7U - (idx & 7U)));
            }
            pos += nbits2;
        }
        {
            uint32_t byte_len = (uint32_t)((pos + 7U) >> 3) + 4U;
            uint64_t bs_iova;
            uint32_t data[6] = { byte_len, 0U, 0U, 0U, 0U, 0U };
            uint32_t reg_a8 = 0U;

            vdec_vp9_reset_lf_state(&lf);
            vdec_vp9_reset_seg_state(&seg);
            TEST_ASSERT(vdec_vp9_parse_uncompressed(io_pkt, byte_len, rw, rh, &lf, &seg, &ihdr) == 0);
            TEST_ASSERT(ihdr.frame_type == 1U && ihdr.intra_only == 1U && ihdr.show_frame == 0U);

            bs_iova = mock_register_ext_buf(&m, io_pkt, byte_len);
            m.write_cnt = 0U;
            vsi.list_disp.count = 0U;
            vsi.list_free.count = 0U;
            vsi.list_free_bs.count = 0U;
            vsi.dec.bs_dma = bs_iova;
            vsi.dec.vdec_bs_va = 0xCC02ULL;
            vsi.dec.vdec_fb_va = 0xF00AU;
            vsi.dec.fb_dma[0] = fb_iova_pool[10];
            TEST_ASSERT(vdec_vp9_codec_ops.start(priv, &vsi, data) == 0);
            TEST_ASSERT(mock_find_write(&m, VDEC_VP9VLD_OFF + 0x0A8U, true, &reg_a8));
            TEST_ASSERT((reg_a8 & 1U) == 0U);
            TEST_ASSERT(((reg_a8 >> 1) & 1U) == 1U);
            TEST_ASSERT(vsi.dec.vdec_changed_info == VDEC_OUTPUT_NOT_GENERATED);
            mock_release_ext_buf(&m, bs_iova);

            {
                uint32_t prev_trig = m.vp9_trig_cnt;
                uint8_t show_ex0[1] = { 0x88U };
                uint64_t bs_se = mock_register_ext_buf(&m, show_ex0, 1U);
                uint32_t se_data[6] = { 1U, 0U, 0U, 0U, 0U, 0U };

                vsi.list_disp.count = 0U;
                vsi.list_disp.read_idx = 0U;
                vsi.list_disp.write_idx = 0U;
                vsi.list_free.count = 0U;
                vsi.list_free.read_idx = 0U;
                vsi.list_free.write_idx = 0U;
                vsi.list_free_bs.count = 0U;
                vsi.list_free_bs.read_idx = 0U;
                vsi.list_free_bs.write_idx = 0U;
                vsi.dec.bs_dma = bs_se;
                vsi.dec.vdec_bs_va = 0xCC03ULL;
                vsi.dec.vdec_fb_va = 0xF008ULL;
                vsi.dec.fb_dma[0] = fb_iova_pool[8];
                vsi.dec.timestamp = 123456ULL;
                TEST_ASSERT(vdec_vp9_codec_ops.start(priv, &vsi, se_data) == 0);
                TEST_ASSERT(m.vp9_trig_cnt == prev_trig);
                TEST_ASSERT(vsi.list_disp.count == 1U);
                TEST_ASSERT(vsi.list_disp.fb_list[0].vdec_fb_va == 0xF00AU);
                TEST_ASSERT(vsi.list_free.count == 1U);
                TEST_ASSERT(vsi.list_free.fb_list[0].vdec_fb_va == 0xF008ULL);
                mock_release_ext_buf(&m, bs_se);
            }
        }
    }

    {
        uint64_t bs_iova = mock_register_ext_buf(&m, s_p0.frames[0].data, s_p0.frames[0].size);
        uint32_t data[6] = { s_p0.frames[0].size, 0U, 0U, 0U, 0U, 0U };

        m.inject_isr_status = -1;
        vsi.list_free.count = 0U;
        vsi.list_free_bs.count = 0U;
        vsi.dec.bs_dma = bs_iova;
        vsi.dec.vdec_bs_va = 0xEE01ULL;
        vsi.dec.vdec_fb_va = 0xF009ULL;
        vsi.dec.fb_dma[0] = fb_iova_pool[9];
        TEST_ASSERT(vdec_vp9_codec_ops.start(priv, &vsi, data) == -ETIMEDOUT);
        TEST_ASSERT(m.lock_cnt == m.unlock_cnt);
        TEST_ASSERT(vsi.list_free_bs.count == 1U);
        TEST_ASSERT(vsi.list_free.count == 1U);
        m.inject_isr_status = 0;

        m.inject_lock_rc = -EBUSY;
        vsi.list_free.count = 0U;
        vsi.list_free_bs.count = 0U;
        TEST_ASSERT(vdec_vp9_codec_ops.start(priv, &vsi, data) == -EBUSY);
        TEST_ASSERT(m.lock_cnt == m.unlock_cnt);
        TEST_ASSERT(vsi.list_free_bs.count == 1U);
        TEST_ASSERT(vsi.list_free.count == 1U);
        m.inject_lock_rc = 0;

        mock_release_ext_buf(&m, bs_iova);
    }

    TEST_ASSERT(vdec_vp9_codec_ops.reset(priv, &vsi, VDEC_FLUSH) == 0);
    vdec_vp9_codec_ops.deinit(priv);
    priv = NULL;
    for (uint32_t i = 0U; i < 12U; i++) {
        mock_release_ext_buf(&m, fb_iova_pool[i]);
    }
    TEST_ASSERT(m.active_mvas == 0U);
    TEST_ASSERT(m.active_maps == 0U);
    TEST_ASSERT(!m.saw_cacheable_alloc);
    TEST_ASSERT(!m.saw_cacheable_map);
    TEST_ASSERT(!m.saw_misc_a4_write);

    TEST_ASSERT(vdec_vp9_codec_ops.init(&priv, &hw_ops, 0x2000ULL, 2U) == 0);
    memset(&vsi, 0, sizeof(vsi));
    {
        uint64_t bs0 = mock_register_ext_buf(&m, s_mt.frames[0].data, s_mt.frames[0].size);
        uint32_t data[6] = { s_mt.frames[0].size, 0U, 0U, 0U, 0U, 0U };
        uint64_t fb_mt;
        uint32_t val = 0U;

        vsi.dec.bs_dma = bs0;
        vsi.dec.vdec_bs_va = 0x1100ULL;
        TEST_ASSERT(vdec_vp9_codec_ops.start(priv, &vsi, data) == 0);
        TEST_ASSERT(vsi.dec.vdec_changed_info == VDEC_RES_CHANGE);
        TEST_ASSERT(vsi.pic.buf_w == 1280U && vsi.pic.buf_h == 768U);
        TEST_ASSERT(vsi.dec.fb_num_planes == 1U);

        fb_mt = mock_register_ext_buf(&m, NULL, vsi.pic.fb_sz[0]);
        m.write_cnt = 0U;
        vsi.dec.vdec_fb_va = 0x1200ULL;
        vsi.dec.fb_dma[0] = fb_mt;
        TEST_ASSERT(vdec_vp9_codec_ops.start(priv, &vsi, data) == 0);
        TEST_ASSERT(mock_find_write(&m, VDEC_VP9VLD_OFF + 0x0BCU, true, &val) && val == 0x00010111U);
        TEST_ASSERT(mock_find_write(&m, VDEC_VP9VLD_OFF + 0x0C4U, true, &val) && val == 3U);
        TEST_ASSERT(m.vp9_tile_sram_cnt == 16U);

        {
            uint8_t t16_pkt[128];
            uint32_t bit_pos = 0U;
            uint32_t byte_pos;
            uint64_t bs_t16;
            uint32_t d16[6];
            uint32_t tile_addr = 0U;
            uint32_t c4 = 0U;
            uint8_t fields[2] = { 0U, 0U };

            memset(t16_pkt, 0, sizeof(t16_pkt));
            (void)fields;
            {
                struct { uint32_t val; uint32_t n; } seq[] = {
                    { 2U, 2U }, { 0U, 2U }, { 0U, 1U }, { 0U, 1U }, { 1U, 1U }, { 0U, 1U },
                    { 0x49U, 8U }, { 0x83U, 8U }, { 0x42U, 8U },
                    { 1U, 3U }, { 0U, 1U },
                    { 1279U, 16U }, { 719U, 16U }, { 0U, 1U },
                    { 0U, 1U }, { 1U, 1U }, { 0U, 2U },
                    { 0U, 6U }, { 0U, 3U }, { 0U, 1U },
                    { 20U, 8U }, { 0U, 3U }, { 0U, 1U },
                    { 1U, 1U }, { 1U, 1U },
                    { 1U, 1U }, { 1U, 1U },
                    { 0U, 16U }
                };
                for (size_t si = 0U; si < sizeof(seq) / sizeof(seq[0]); si++) {
                    for (uint32_t b = 0U; b < seq[si].n; b++) {
                        uint32_t bit = (seq[si].val >> (seq[si].n - 1U - b)) & 1U;
                        t16_pkt[bit_pos >> 3] |= (uint8_t)(bit << (7U - (bit_pos & 7U)));
                        bit_pos++;
                    }
                }
            }
            byte_pos = (bit_pos + 7U) >> 3;
            for (uint32_t ti = 0U; ti < 15U; ti++) {
                t16_pkt[byte_pos + 0U] = 0U;
                t16_pkt[byte_pos + 1U] = 0U;
                t16_pkt[byte_pos + 2U] = 0U;
                t16_pkt[byte_pos + 3U] = 2U;
                t16_pkt[byte_pos + 4U] = (uint8_t)(0x10U + ti);
                t16_pkt[byte_pos + 5U] = 0x22U;
                byte_pos += 6U;
            }
            t16_pkt[byte_pos++] = 0x77U;
            t16_pkt[byte_pos++] = 0x88U;

            bs_t16 = mock_register_ext_buf(&m, t16_pkt, byte_pos);
            memset(d16, 0, sizeof(d16));
            d16[0] = byte_pos;
            m.write_cnt = 0U;
            vsi.list_disp.count = 0U;
            vsi.list_free.count = 0U;
            vsi.list_free_bs.count = 0U;
            vsi.dec.bs_dma = bs_t16;
            vsi.dec.vdec_bs_va = 0x1101ULL;
            vsi.dec.vdec_fb_va = 0x1201ULL;
            vsi.dec.fb_dma[0] = fb_mt;
            TEST_ASSERT(vdec_vp9_codec_ops.start(priv, &vsi, d16) == 0);
            TEST_ASSERT(mock_find_write(&m, VDEC_VP9VLD_OFF + 0x0C4U, true, &c4) &&
                        c4 == (3U | (3U << 16)));
            TEST_ASSERT(mock_find_write(&m, VDEC_VP9VLD_OFF + 0x0BCU, true, &val) &&
                        val == 0x00000111U);
            TEST_ASSERT(mock_find_write(&m, VDEC_VLDTOP_OFF + 0x0B8U, true, &tile_addr) &&
                        tile_addr != 0U && (tile_addr & 0xFU) == 0U);
            mock_release_ext_buf(&m, bs_t16);
        }

        mock_release_ext_buf(&m, fb_mt);
        mock_release_ext_buf(&m, bs0);
    }
    vdec_vp9_codec_ops.deinit(priv);
    priv = NULL;
    TEST_ASSERT(m.active_mvas == 0U);

    TEST_ASSERT(vdec_vp9_codec_ops.init(&priv, &hw_ops, 0x3000ULL, 3U) == 0);
    memset(&vsi, 0, sizeof(vsi));
    {
        uint64_t bs0 = mock_register_ext_buf(&m, s_qhd.frames[0].data, s_qhd.frames[0].size);
        uint32_t data[6] = { s_qhd.frames[0].size, 0U, 0U, 0U, 0U, 0U };
        uint64_t fb_qhd;
        uint32_t val = 0U;

        vsi.dec.bs_dma = bs0;
        vsi.dec.vdec_bs_va = 0x2100ULL;
        TEST_ASSERT(vdec_vp9_codec_ops.start(priv, &vsi, data) == 0);
        TEST_ASSERT(vsi.dec.vdec_changed_info == VDEC_RES_CHANGE);
        TEST_ASSERT(vsi.pic.pic_w == 2560U && vsi.pic.pic_h == 1440U);
        TEST_ASSERT(vsi.pic.buf_w == 2560U && vsi.pic.buf_h == 1472U);

        fb_qhd = mock_register_ext_buf(&m, NULL, vsi.pic.fb_sz[0]);
        m.write_cnt = 0U;
        vsi.dec.vdec_fb_va = 0x2200ULL;
        vsi.dec.fb_dma[0] = fb_qhd;
        TEST_ASSERT(vdec_vp9_codec_ops.start(priv, &vsi, data) == 0);
        TEST_ASSERT(mock_find_write(&m, VDEC_REG_MISC_ULTRA_CFG, true, &val) && val == 0x0030FF10U);
        TEST_ASSERT(mock_find_write(&m, VDEC_MISC_OFF + 0x1F0U, true, &val) && val == 0x01D00FFFU);
        mock_release_ext_buf(&m, fb_qhd);
        mock_release_ext_buf(&m, bs0);
    }
    vdec_vp9_codec_ops.deinit(priv);
    priv = NULL;
    TEST_ASSERT(m.active_mvas == 0U);

    TEST_ASSERT(vdec_vp9_codec_ops.init(&priv, &hw_ops, 0x3500ULL, 35U) == 0);
    memset(&vsi, 0, sizeof(vsi));
    {
        uint64_t bs0 = mock_register_ext_buf(&m, s_p0.frames[0].data, s_p0.frames[0].size);
        uint32_t data0[6] = { s_p0.frames[0].size, 0U, 0U, 0U, 0U, 0U };
        uint64_t fb_small;
        uint32_t sf0_sz = s_p0.frames[0].size;
        uint32_t sf1_sz = s_qhd.frames[0].size;
        uint32_t sf_total = sf0_sz + sf1_sz + 10U;
        uint8_t *sf_buf = (uint8_t *)malloc(sf_total);
        uint64_t sf_iova;
        uint32_t data_sf[6] = { sf_total, 0U, 0U, 0U, 0U, 0U };

        TEST_ASSERT(sf_buf != NULL);
        memcpy(sf_buf, s_p0.frames[0].data, sf0_sz);
        memcpy(sf_buf + sf0_sz, s_qhd.frames[0].data, sf1_sz);
        sf_buf[sf0_sz + sf1_sz + 0U] = 0xD9U;
        sf_buf[sf0_sz + sf1_sz + 1U] = (uint8_t)(sf0_sz & 0xFFU);
        sf_buf[sf0_sz + sf1_sz + 2U] = (uint8_t)((sf0_sz >> 8U) & 0xFFU);
        sf_buf[sf0_sz + sf1_sz + 3U] = (uint8_t)((sf0_sz >> 16U) & 0xFFU);
        sf_buf[sf0_sz + sf1_sz + 4U] = (uint8_t)((sf0_sz >> 24U) & 0xFFU);
        sf_buf[sf0_sz + sf1_sz + 5U] = (uint8_t)(sf1_sz & 0xFFU);
        sf_buf[sf0_sz + sf1_sz + 6U] = (uint8_t)((sf1_sz >> 8U) & 0xFFU);
        sf_buf[sf0_sz + sf1_sz + 7U] = (uint8_t)((sf1_sz >> 16U) & 0xFFU);
        sf_buf[sf0_sz + sf1_sz + 8U] = (uint8_t)((sf1_sz >> 24U) & 0xFFU);
        sf_buf[sf0_sz + sf1_sz + 9U] = 0xD9U;

        vsi.dec.bs_dma = bs0;
        vsi.dec.vdec_bs_va = 0x3510ULL;
        TEST_ASSERT(vdec_vp9_codec_ops.start(priv, &vsi, data0) == 0);
        TEST_ASSERT(vsi.dec.vdec_changed_info == VDEC_RES_CHANGE);
        TEST_ASSERT(vsi.pic.pic_w == 320U && vsi.pic.pic_h == 240U);

        fb_small = mock_register_ext_buf(&m, NULL, vsi.pic.fb_sz[0]);
        sf_iova = mock_register_ext_buf(&m, sf_buf, sf_total);
        vsi.list_disp.count = 0U;
        vsi.list_disp.read_idx = 0U;
        vsi.list_disp.write_idx = 0U;
        vsi.list_free.count = 0U;
        vsi.list_free.read_idx = 0U;
        vsi.list_free.write_idx = 0U;
        vsi.list_free_bs.count = 0U;
        vsi.list_free_bs.read_idx = 0U;
        vsi.list_free_bs.write_idx = 0U;
        vsi.dec.bs_dma = sf_iova;
        vsi.dec.vdec_bs_va = 0x3520ULL;
        vsi.dec.vdec_fb_va = 0x3530ULL;
        vsi.dec.fb_dma[0] = fb_small;
        vsi.hw_proc_cnt[MTK_VDEC_CORE] = 0U;
        TEST_ASSERT(vdec_vp9_codec_ops.start(priv, &vsi, data_sf) == 0);
        TEST_ASSERT(vsi.dec.vdec_changed_info == VDEC_HW_NOT_SUPPORT);
        TEST_ASSERT(vsi.hw_proc_cnt[MTK_VDEC_CORE] == 1U);
        TEST_ASSERT(vsi.list_free_bs.count == 1U);

        vsi.list_free.count = 0U;
        vsi.list_free.read_idx = 0U;
        vsi.list_free.write_idx = 0U;
        vsi.list_free_bs.count = 0U;
        vsi.list_free_bs.read_idx = 0U;
        vsi.list_free_bs.write_idx = 0U;
        vsi.dec.bs_dma = bs0;
        vsi.dec.vdec_bs_va = 0x3540ULL;
        vsi.dec.vdec_fb_va = 0x3550ULL;
        vsi.dec.fb_dma[0] = 0ULL;
        TEST_ASSERT(vdec_vp9_codec_ops.start(priv, &vsi, data0) == -EINVAL);
        TEST_ASSERT(vsi.list_free.count == 1U && vsi.list_free_bs.count == 1U);

        mock_release_ext_buf(&m, sf_iova);
        mock_release_ext_buf(&m, fb_small);
        mock_release_ext_buf(&m, bs0);
        free(sf_buf);
    }
    vdec_vp9_codec_ops.deinit(priv);
    priv = NULL;
    TEST_ASSERT(m.active_mvas == 0U);

    TEST_ASSERT(vdec_vp9_codec_ops.init(&priv, &hw_ops, 0x4000ULL, 4U) == 0);
    memset(&vsi, 0, sizeof(vsi));
    {
        uint64_t bs0 = mock_register_ext_buf(&m, s_p2.frames[0].data, s_p2.frames[0].size);
        uint32_t data[6] = { s_p2.frames[0].size, 0U, 0U, 0U, 0U, 0U };
        struct vdec_vp9_lf_state lf;
        struct vdec_vp9_seg_state seg;
        struct vdec_vp9_frame_hdr hdr;

        vdec_vp9_reset_lf_state(&lf);
        vdec_vp9_reset_seg_state(&seg);
        TEST_ASSERT(vdec_vp9_parse_uncompressed(s_p2.frames[0].data, s_p2.frames[0].size,
                                                NULL, NULL, &lf, &seg, &hdr) == -ENOTSUP);
        TEST_ASSERT(hdr.profile == 2U);

        vsi.dec.bs_dma = bs0;
        vsi.dec.vdec_bs_va = 0x3100ULL;
        TEST_ASSERT(vdec_vp9_codec_ops.start(priv, &vsi, data) == 0);
        TEST_ASSERT(vsi.dec.vdec_changed_info == VDEC_HW_NOT_SUPPORT);
        TEST_ASSERT(vsi.list_free_bs.count == 1U);
        mock_release_ext_buf(&m, bs0);
    }
    vdec_vp9_codec_ops.deinit(priv);
    TEST_ASSERT(m.active_mvas == 0U);
    TEST_ASSERT(m.active_maps == 0U);
    TEST_ASSERT(!m.saw_cacheable_alloc);
    TEST_ASSERT(!m.saw_cacheable_map);
    TEST_ASSERT(!m.saw_misc_a4_write);
    mock_hw_destroy(&m);

    ivf_free(&s_p0);
    ivf_free(&s_mt);
    ivf_free(&s_qhd);
    ivf_free(&s_p2);
    unlink(p0_path);
    unlink(mt_path);
    unlink(qhd_path);
    unlink(p2_path);
    unlink("/tmp/vdec_test_vp9_pass-0.log");
}

struct vp9_cs_expect {
    const char *ff_colorspace;
    const char *path;
    uint32_t primaries;
    uint32_t transfer;
    uint32_t matrix;
};

static void test_vp9_color_aspects(void) {
    {
        static const uint8_t srgb_key_hdr[] = { 0x82U, 0x49U, 0x83U, 0x42U, 0xE0U };
        struct vdec_vp9_lf_state lf;
        struct vdec_vp9_seg_state seg;
        struct vdec_vp9_frame_hdr hdr;

        vdec_vp9_reset_lf_state(&lf);
        vdec_vp9_reset_seg_state(&seg);
        TEST_ASSERT(vdec_vp9_parse_uncompressed(srgb_key_hdr, sizeof(srgb_key_hdr),
                                                NULL, NULL, &lf, &seg, &hdr) == -ENOTSUP);
        TEST_ASSERT(hdr.profile == 0U);
        TEST_ASSERT(hdr.frame_type == VDEC_VP9_KEY_FRAME);
        TEST_ASSERT(hdr.color_space == 7U);
    }

    static const struct vp9_cs_expect cases[] = {
        { "bt470bg", "/tmp/vdec_test_vp9_cs_bt601.ivf", 6U, 6U, 6U },
        { "bt709", "/tmp/vdec_test_vp9_cs_bt709.ivf", 1U, 1U, 1U },
        { "smpte170m", "/tmp/vdec_test_vp9_cs_170.ivf", 6U, 6U, 6U },
        { "smpte240m", "/tmp/vdec_test_vp9_cs_240.ivf", 7U, 7U, 7U },
        { "bt2020nc", "/tmp/vdec_test_vp9_cs_2020.ivf", 9U, 14U, 9U }
    };

    for (uint32_t c = 0U; c < sizeof(cases) / sizeof(cases[0]); c++) {
        struct ivf_stream s;
        struct mock_hw m;
        struct vdec_hw_ops hw_ops;
        struct vdec_vsi vsi;
        void *priv = NULL;
        char cmd[768];
        uint64_t bs0;
        uint32_t data[6];

        snprintf(cmd, sizeof(cmd),
                 "ffmpeg -y -loglevel error -f lavfi -i testsrc2=s=320x240:r=30:d=0.2 "
                 "-c:v libvpx-vp9 -pix_fmt yuv420p -colorspace %s -b:v 200k "
                 "-frames:v 2 %s",
                 cases[c].ff_colorspace, cases[c].path);
        run_ffmpeg(cmd);
        ivf_load(cases[c].path, &s);

        mock_hw_init(&m, &hw_ops);
        TEST_ASSERT(vdec_vp9_codec_ops.init(&priv, &hw_ops, 0x9000ULL, 9U) == 0);

        memset(&vsi, 0, sizeof(vsi));
        bs0 = mock_register_ext_buf(&m, s.frames[0].data, s.frames[0].size);
        data[0] = s.frames[0].size;
        data[1] = 0U;
        data[2] = 0U;
        data[3] = 0U;
        data[4] = 0U;
        data[5] = 0U;
        vsi.dec.bs_dma = bs0;
        vsi.dec.vdec_bs_va = 0x9100ULL;
        vsi.dec.vdec_fb_va = 0ULL;

        TEST_ASSERT(vdec_vp9_codec_ops.start(priv, &vsi, data) == 0);
        TEST_ASSERT(vsi.dec.vdec_changed_info == VDEC_RES_CHANGE);
        TEST_ASSERT(vsi.color_desc.color_primaries == cases[c].primaries);
        TEST_ASSERT(vsi.color_desc.transform_character == cases[c].transfer);
        TEST_ASSERT(vsi.color_desc.matrix_coeffs == cases[c].matrix);

        mock_release_ext_buf(&m, bs0);
        vdec_vp9_codec_ops.deinit(priv);
        mock_hw_destroy(&m);
        ivf_free(&s);
        unlink(cases[c].path);
    }
}

static void test_vp8_real_stream_and_hw(void) {
    const char *vp8_path = "/tmp/vdec_test_vp8.ivf";
    struct ivf_stream s_vp8;
    struct mock_hw m;
    struct vdec_hw_ops hw_ops;
    struct vdec_vsi vsi;
    void *priv = NULL;
    uint64_t fb_iova_pool[8];
    uint32_t fb_size;
    uint32_t disp_cnt = 0U;
    uint32_t invisible_cnt = 0U;
    uint32_t multi_part_cnt = 0U;
    uint32_t distinct_altref_cnt = 0U;

    run_ffmpeg("ffmpeg -y -loglevel error -f lavfi -i testsrc2=s=320x240:r=30:d=1.2 "
               "-c:v libvpx -pix_fmt yuv420p -pass 1 -passlogfile /tmp/vdec_test_vp8_pass "
               "-auto-alt-ref 1 -lag-in-frames 16 -slices 2 -b:v 250k -f null /dev/null");
    run_ffmpeg("ffmpeg -y -loglevel error -f lavfi -i testsrc2=s=320x240:r=30:d=1.2 "
               "-c:v libvpx -pix_fmt yuv420p -pass 2 -passlogfile /tmp/vdec_test_vp8_pass "
               "-auto-alt-ref 1 -lag-in-frames 16 -slices 2 -b:v 250k "
               "-frames:v 30 /tmp/vdec_test_vp8.ivf");
    ivf_load(vp8_path, &s_vp8);

    mock_hw_init(&m, &hw_ops);
    TEST_ASSERT(vdec_vp8_codec_ops.codec_id == VDEC_CODEC_VP8);
    TEST_ASSERT(vdec_vp8_codec_ops.codec_bit == (1U << 3));
    TEST_ASSERT(vdec_vp8_codec_ops.fourcc == VCU_PIX_FMT_VP8);
    TEST_ASSERT(vdec_vp8_codec_ops.init(&priv, &hw_ops, 0x5000ULL, 5U) == 0);

    memset(&vsi, 0, sizeof(vsi));
    {
        uint64_t bs0 = mock_register_ext_buf(&m, s_vp8.frames[0].data, s_vp8.frames[0].size);
        uint32_t data[6] = { s_vp8.frames[0].size, 0U, 0U, 0U, 0U, 0U };

        vsi.dec.bs_dma = bs0;
        vsi.dec.vdec_bs_va = 0x5100ULL;
        vsi.dec.vdec_fb_va = 0ULL;
        TEST_ASSERT(vdec_vp8_codec_ops.start(priv, &vsi, data) == 0);
        TEST_ASSERT(vsi.dec.vdec_changed_info == VDEC_RES_CHANGE);
        TEST_ASSERT(vsi.pic.pic_w == 320U && vsi.pic.pic_h == 240U);
        TEST_ASSERT(vsi.pic.buf_w == 320U && vsi.pic.buf_h == 256U);
        TEST_ASSERT(vsi.pic.fb_sz[0] == 320U * 256U * 3U / 2U);
        TEST_ASSERT(vsi.dec.dpb_sz == 4U);
        TEST_ASSERT(vsi.dec.fb_num_planes == 1U);
        TEST_ASSERT(vsi.color_desc.color_primaries == 6U);
        TEST_ASSERT(vsi.color_desc.transform_character == 6U);
        TEST_ASSERT(vsi.color_desc.matrix_coeffs == 6U);
        TEST_ASSERT(vsi.color_desc.full_range == 0U);
        mock_release_ext_buf(&m, bs0);
    }

    fb_size = vsi.pic.fb_sz[0];
    for (uint32_t i = 0U; i < 8U; i++) {
        fb_iova_pool[i] = mock_register_ext_buf(&m, NULL, fb_size);
    }

    for (uint32_t f = 0U; f < s_vp8.count; f++) {
        uint64_t bs_iova = mock_register_ext_buf(&m, s_vp8.frames[f].data, s_vp8.frames[f].size);
        uint32_t data[6] = { s_vp8.frames[f].size, 0U, 0U, 0U, 0U, 0U };
        uint32_t fb_idx = f % 8U;
        uint32_t val = 0U;

        m.write_cnt = 0U;
        m.vp8_sram_writes = 0U;
        m.vp8_sram_reads = 0U;
        m.vp8_trig_hi_cnt = 0U;
        m.vp8_trig_lo_cnt = 0U;

        vsi.list_disp.count = 0U;
        vsi.list_disp.read_idx = 0U;
        vsi.list_disp.write_idx = 0U;
        vsi.list_free.count = 0U;
        vsi.list_free.read_idx = 0U;
        vsi.list_free.write_idx = 0U;
        vsi.list_free_bs.count = 0U;
        vsi.list_free_bs.read_idx = 0U;
        vsi.list_free_bs.write_idx = 0U;

        vsi.dec.bs_dma = bs_iova;
        vsi.dec.vdec_bs_va = 0x6000ULL + f;
        vsi.dec.vdec_fb_va = 0x7000ULL + fb_idx;
        vsi.dec.fb_dma[0] = fb_iova_pool[fb_idx];
        vsi.dec.fb_num_planes = 1U;
        vsi.dec.timestamp = 2000ULL * (f + 1U);

        TEST_ASSERT(vdec_vp8_codec_ops.start(priv, &vsi, data) == 0);
        TEST_ASSERT(vsi.list_free_bs.count == 1U);
        TEST_ASSERT(m.lock_cnt == m.unlock_cnt);
        TEST_ASSERT(m.vp8_sram_writes == 0x440U);
        TEST_ASSERT(m.vp8_sram_reads == 0x440U);
        TEST_ASSERT(m.vp8_trig_hi_cnt == 1U && m.vp8_trig_lo_cnt == 1U);

        TEST_ASSERT(mock_find_write(&m, VDEC_BASE_OFF + 0x0F000U, true, &val) && val == 1U);
        TEST_ASSERT(mock_find_write(&m, VDEC_BASE_OFF + 0x0F0F0U, true, &val) && val == 0x40000004U);
        TEST_ASSERT(!mock_find_write(&m, VDEC_SYS_OFF + 0x0F0U, true, &val));
        {
            uint32_t rp1 = 0U;
            uint32_t wp1 = 0U;
            uint32_t wp2 = 0U;
            TEST_ASSERT(mock_find_write(&m, VDEC_REG_VLD_RPTR, true, &rp1));
            TEST_ASSERT(mock_find_write(&m, VDEC_REG_VLD_WPTR, true, &wp1));
            TEST_ASSERT(mock_find_write(&m, VDEC_VP8VLD2_OFF + 0x110U, true, &wp2));
            TEST_ASSERT(wp1 == rp1 + s_vp8.frames[f].size + 0x400U);
            TEST_ASSERT(wp2 == wp1);
        }
        TEST_ASSERT(mock_find_write(&m, VDEC_REG_MISC_SAFE_BRK, true, &val) && val == 1U);
        TEST_ASSERT(mock_find_write(&m, VDEC_REG_MISC_CLK_CFG0, true, &val) && val == 0xFF7FU);
        TEST_ASSERT(mock_find_write(&m, VDEC_REG_MISC_CLK_CFG1, true, &val) && val == 0x71201102U);
        TEST_ASSERT(mock_find_write(&m, VDEC_REG_MISC_CLK_CFG2, true, &val) && val == 0xFFFFFFFBU);
        TEST_ASSERT(mock_find_write(&m, VDEC_REG_MISC_ULTRA_CFG, true, &val) && val == 0x0065FF10U);
        TEST_ASSERT(mock_find_write(&m, VDEC_MC_OFF + 0x934U, true, &val) && val == 320U * 256U);
        TEST_ASSERT(mock_find_write(&m, VDEC_REG_MISC_MODE, true, &val) && val == 3U);
        if (mock_find_write(&m, VDEC_VP8VLD_OFF + 0x0ACU, true, &val) &&
            (((val >> 12) & 3U) >= 1U)) {
            multi_part_cnt++;
        }
        {
            uint32_t last_y = 0U;
            uint32_t alt_y = 0U;
            if (mock_find_write(&m, VDEC_MC_OFF + 0x3E0U, true, &last_y) &&
                mock_find_write(&m, VDEC_MC_OFF + 0x3E8U, true, &alt_y) &&
                last_y != alt_y) {
                distinct_altref_cnt++;
            }
        }

        if (vsi.list_disp.count == 1U) {
            disp_cnt++;
        } else {
            TEST_ASSERT(vsi.dec.vdec_changed_info == VDEC_OUTPUT_NOT_GENERATED);
            invisible_cnt++;
        }

        mock_release_ext_buf(&m, bs_iova);
    }

    TEST_ASSERT(disp_cnt > 0U);
    TEST_ASSERT(invisible_cnt > 0U);
    TEST_ASSERT(multi_part_cnt > 0U);
    TEST_ASSERT(distinct_altref_cnt > 0U);
    TEST_ASSERT(disp_cnt + invisible_cnt == s_vp8.count);

    {
        uint64_t bs0 = mock_register_ext_buf(&m, s_vp8.frames[0].data, s_vp8.frames[0].size);
        uint32_t data[6] = { s_vp8.frames[0].size, 0U, 0U, 0U, 0U, 0U };

        m.vp8_inject_pfr = 0U;
        m.vp8_inject_vokr = 0U;
        vsi.list_free.count = 0U;
        vsi.list_free_bs.count = 0U;
        vsi.dec.bs_dma = bs0;
        vsi.dec.vdec_bs_va = 0x8001ULL;
        vsi.dec.vdec_fb_va = 0x7007ULL;
        vsi.dec.fb_dma[0] = fb_iova_pool[7];
        TEST_ASSERT(vdec_vp8_codec_ops.start(priv, &vsi, data) == -EIO);
        TEST_ASSERT(m.lock_cnt == m.unlock_cnt);
        TEST_ASSERT(vsi.list_free.count == 1U && vsi.list_free_bs.count == 1U);

        m.vp8_inject_pfr = 1U;
        m.vp8_inject_vokr = 0U;
        vsi.list_disp.count = 0U;
        vsi.list_free.count = 0U;
        vsi.list_free_bs.count = 0U;
        TEST_ASSERT(vdec_vp8_codec_ops.start(priv, &vsi, data) == 0);
        TEST_ASSERT(m.lock_cnt == m.unlock_cnt);
        TEST_ASSERT(vsi.list_disp.count == 1U && vsi.list_free_bs.count == 1U);

        m.vp8_inject_pfr = 0U;
        m.vp8_inject_vokr = 1U;
        vsi.list_disp.count = 0U;
        vsi.list_free.count = 0U;
        vsi.list_free_bs.count = 0U;
        TEST_ASSERT(vdec_vp8_codec_ops.start(priv, &vsi, data) == 0);
        TEST_ASSERT(m.lock_cnt == m.unlock_cnt);
        TEST_ASSERT(vsi.list_disp.count == 1U && vsi.list_free_bs.count == 1U);
        m.vp8_inject_pfr = 1U;
        m.vp8_inject_vokr = 1U;

        m.inject_isr_status = -1;
        vsi.list_free.count = 0U;
        vsi.list_free_bs.count = 0U;
        TEST_ASSERT(vdec_vp8_codec_ops.start(priv, &vsi, data) == -ETIMEDOUT);
        TEST_ASSERT(m.lock_cnt == m.unlock_cnt);
        m.inject_isr_status = 0;

        m.inject_lock_rc = -EBUSY;
        vsi.list_free.count = 0U;
        vsi.list_free_bs.count = 0U;
        TEST_ASSERT(vdec_vp8_codec_ops.start(priv, &vsi, data) == -EBUSY);
        TEST_ASSERT(m.lock_cnt == m.unlock_cnt);
        TEST_ASSERT(vsi.list_free.count == 1U && vsi.list_free_bs.count == 1U);
        m.inject_lock_rc = 0;

        mock_release_ext_buf(&m, bs0);
    }

    TEST_ASSERT(vdec_vp8_codec_ops.reset(priv, &vsi, VDEC_FLUSH) == 0);
    vdec_vp8_codec_ops.deinit(priv);
    for (uint32_t i = 0U; i < 8U; i++) {
        mock_release_ext_buf(&m, fb_iova_pool[i]);
    }

    TEST_ASSERT(m.active_mvas == 0U);
    TEST_ASSERT(m.active_maps == 0U);
    TEST_ASSERT(!m.saw_cacheable_alloc);
    TEST_ASSERT(!m.saw_cacheable_map);
    TEST_ASSERT(!m.saw_misc_a4_write);
    mock_hw_destroy(&m);

    ivf_free(&s_vp8);
    unlink(vp8_path);
    unlink("/tmp/vdec_test_vp8_pass-0.log");
}

int main(int argc, char **argv) {
    bool run_ffmpeg_suites = true;
    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--no-ffmpeg") == 0) {
            run_ffmpeg_suites = false;
        }
    }
    test_vp9_prob_sram_and_count_adapt();
    printf("PASS: test_vp9_prob_sram_and_count_adapt\n");
    if (run_ffmpeg_suites) {
        test_vp9_real_streams_and_hw();
        printf("PASS: test_vp9_real_streams_and_hw\n");
        test_vp9_color_aspects();
        printf("PASS: test_vp9_color_aspects\n");
        test_vp8_real_stream_and_hw();
        printf("PASS: test_vp8_real_stream_and_hw\n");
    }
    printf("ALL VP9+VP8 HOST TESTS PASSED\n");
    return 0;
}
