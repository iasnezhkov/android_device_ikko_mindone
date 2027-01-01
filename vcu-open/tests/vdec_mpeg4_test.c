/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (C) 2026 iKKO MindOne Open VCU Project */

#include <assert.h>
#include <errno.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../vcu_ipc.h"
#include "../vcu_uapi.h"
#include "../vdec_hw_common.h"
#include "../vdec_mpeg4_hw.h"
#include "../vdec_service.h"

void vcu_log_msg(int level, int max_level, const char *fmt, ...) {
    va_list ap;

    if (level > max_level) {
        return;
    }
    va_start(ap, fmt);
    vfprintf(stderr, fmt, ap);
    fprintf(stderr, "\n");
    va_end(ap);
}

#define MAX_REG_LOG 16384U
#define MAX_IOVA_MAPS 64U
#define MAX_MVA_SLOTS 64U
#define MAX_FRAMES 256U

#define TEST_VOP_I 0U
#define TEST_VOP_P 1U
#define TEST_VOP_B 2U

struct reg_event {
    bool is_write;
    uint32_t offset;
    uint32_t value;
};

struct fake_iova_map {
    bool used;
    uint64_t iova;
    uint8_t *buf;
    uint32_t size;
};

struct fake_mva_slot {
    bool used;
    uint64_t iova;
    void *cpu_va;
    uint32_t size;
};

struct fake_hw {
    uint32_t regs[0x40000U / 4U];
    struct reg_event log[MAX_REG_LOG];
    uint32_t log_cnt;

    struct fake_iova_map iova_maps[MAX_IOVA_MAPS];
    struct fake_mva_slot mvas[MAX_MVA_SLOTS];
    uint64_t next_mva;

    uint32_t active_mva_count;
    uint32_t total_mva_allocs;
    uint32_t total_mva_frees;
    uint32_t cacheable_violations;
    uint32_t misc_a4_writes;

    int lock_depth;
    uint32_t lock_calls;
    uint32_t unlock_calls;
    uint32_t wait_isr_calls;
    uint32_t vld_trig_pulses;
    uint32_t vp_trig_pulses;
    uint32_t sram_uploads;
    uint32_t sram_downloads;
    uint32_t qm_intra_commits;
    uint32_t qm_inter_commits;

    bool fail_fetch_rdy;
    int fail_wait_isr_rc;
    int32_t fail_wait_isr_status;
    uint32_t fake_sram[8192];
    uint32_t last_sram_addr;
};

static void fake_hw_init(struct fake_hw *hw) {
    memset(hw, 0, sizeof(*hw));
    hw->next_mva = 0x10000000ULL;
}

static void fake_hw_clear_log(struct fake_hw *hw) {
    hw->log_cnt = 0U;
}

static void fake_reg_write(void *ctx, uint32_t offset, uint32_t value) {
    struct fake_hw *hw = (struct fake_hw *)ctx;

    assert(hw->lock_depth == 1);
    assert(offset < 0x40000U);
    assert((offset & 3U) == 0U);

    if (offset == VDEC_REG_MISC_IRQ_CLR) {
        hw->misc_a4_writes++;
    }

    if (hw->log_cnt < MAX_REG_LOG) {
        hw->log[hw->log_cnt].is_write = true;
        hw->log[hw->log_cnt].offset = offset;
        hw->log[hw->log_cnt].value = value;
        hw->log_cnt++;
    }

    if (offset == (VDEC_VLD_OFF + 0x1E4U) && value == 1U) {
        hw->vld_trig_pulses++;
    }
    if (offset == (VDEC_VLDTOP_OFF + 0x090U) && value == 3U) {
        hw->vp_trig_pulses++;
    }
    if (offset == (VDEC_VLD_OFF + 0x104U)) {
        if (value == 0x100U) {
            hw->qm_intra_commits++;
        } else if (value == 0x200U) {
            hw->qm_inter_commits++;
        }
    }
    if (offset == (VDEC_VLDTOP_OFF + 0x2FCU)) {
        hw->last_sram_addr = value;
    }
    if (offset == (VDEC_VLDTOP_OFF + 0x300U)) {
        if ((hw->last_sram_addr & 0x10000U) != 0U) {
            uint32_t idx = hw->last_sram_addr & 0x1FFFU;
            hw->fake_sram[idx] = value;
            hw->sram_uploads++;
        }
    }

    hw->regs[offset >> 2] = value;
}

static uint32_t fake_reg_read(void *ctx, uint32_t offset) {
    struct fake_hw *hw = (struct fake_hw *)ctx;
    uint32_t val;

    assert(hw->lock_depth == 1);
    assert(offset < 0x40000U);
    assert((offset & 3U) == 0U);

    if (offset == VDEC_REG_VLD_FETCH_RDY) {
        val = hw->fail_fetch_rdy ? 0U : 1U;
    } else if (offset == VDEC_REG_VLD_SRAM_STAT) {
        val = 1U;
    } else if (offset == (VDEC_VLDTOP_OFF + 0x300U)) {
        uint32_t idx = hw->last_sram_addr & 0x1FFFU;
        val = hw->fake_sram[idx] ^ 0xA5A50000U;
        hw->sram_downloads++;
    } else if (offset == (VDEC_VLD_OFF + 0x3CCU)) {
        val = 0U;
    } else {
        val = hw->regs[offset >> 2];
    }

    if (hw->log_cnt < MAX_REG_LOG) {
        hw->log[hw->log_cnt].is_write = false;
        hw->log[hw->log_cnt].offset = offset;
        hw->log[hw->log_cnt].value = val;
        hw->log_cnt++;
    }
    return val;
}

static int fake_lock_core(void *ctx, uint64_t ap_inst_addr, uint32_t ctx_id) {
    struct fake_hw *hw = (struct fake_hw *)ctx;
    (void)ap_inst_addr;
    (void)ctx_id;
    assert(hw->lock_depth == 0);
    hw->lock_depth++;
    hw->lock_calls++;
    return 0;
}

static int fake_unlock_core(void *ctx, uint64_t ap_inst_addr, uint32_t ctx_id) {
    struct fake_hw *hw = (struct fake_hw *)ctx;
    (void)ap_inst_addr;
    (void)ctx_id;
    assert(hw->lock_depth == 1);
    hw->lock_depth--;
    hw->unlock_calls++;
    return 0;
}

static int fake_wait_isr(void *ctx, uint64_t ap_inst_addr, uint32_t ctx_id,
                         uint32_t hw_id, int32_t *out_status) {
    struct fake_hw *hw = (struct fake_hw *)ctx;
    (void)ap_inst_addr;
    (void)ctx_id;
    assert(hw->lock_depth == 1);
    assert(hw_id == MTK_VDEC_CORE);
    hw->wait_isr_calls++;
    if (out_status) {
        *out_status = hw->fail_wait_isr_status;
    }
    return hw->fail_wait_isr_rc;
}

static int fake_alloc_mva(void *ctx, uint32_t size, bool map_cpu, bool cacheable,
                          struct vdec_mva_buf *out) {
    struct fake_hw *hw = (struct fake_hw *)ctx;
    uint32_t aligned = (size + 4095U) & ~4095U;

    if (cacheable) {
        hw->cacheable_violations++;
    }
    for (uint32_t i = 0U; i < MAX_MVA_SLOTS; i++) {
        if (!hw->mvas[i].used) {
            void *mem = map_cpu ? calloc(1U, aligned) : NULL;
            if (map_cpu && !mem) {
                return -ENOMEM;
            }
            hw->mvas[i].used = true;
            hw->mvas[i].iova = hw->next_mva;
            hw->mvas[i].cpu_va = mem;
            hw->mvas[i].size = aligned;
            hw->next_mva += aligned + 4096ULL;
            hw->active_mva_count++;
            hw->total_mva_allocs++;
            out->iova = hw->mvas[i].iova;
            out->va_id = (uint64_t)(i + 1U);
            out->cpu_va = mem;
            out->size = aligned;
            out->cacheable = cacheable;
            return 0;
        }
    }
    return -ENOMEM;
}

static void fake_free_mva(void *ctx, struct vdec_mva_buf *buf) {
    struct fake_hw *hw = (struct fake_hw *)ctx;

    if (!buf || buf->iova == 0ULL) {
        return;
    }
    for (uint32_t i = 0U; i < MAX_MVA_SLOTS; i++) {
        if (hw->mvas[i].used && hw->mvas[i].iova == buf->iova) {
            free(hw->mvas[i].cpu_va);
            memset(&hw->mvas[i], 0, sizeof(hw->mvas[i]));
            hw->active_mva_count--;
            hw->total_mva_frees++;
            memset(buf, 0, sizeof(*buf));
            return;
        }
    }
    assert(false);
}

static uint64_t fake_register_bs(struct fake_hw *hw, const uint8_t *data, uint32_t size) {
    for (uint32_t i = 0U; i < MAX_IOVA_MAPS; i++) {
        if (!hw->iova_maps[i].used) {
            uint8_t *copy = (uint8_t *)malloc(size ? size : 1U);
            assert(copy != NULL);
            if (size > 0U) {
                memcpy(copy, data, size);
            }
            hw->iova_maps[i].used = true;
            hw->iova_maps[i].iova = 0x50000000ULL + ((uint64_t)i << 20);
            hw->iova_maps[i].buf = copy;
            hw->iova_maps[i].size = size;
            return hw->iova_maps[i].iova;
        }
    }
    assert(false);
    return 0ULL;
}

static void fake_unregister_bs(struct fake_hw *hw, uint64_t iova) {
    for (uint32_t i = 0U; i < MAX_IOVA_MAPS; i++) {
        if (hw->iova_maps[i].used && hw->iova_maps[i].iova == iova) {
            free(hw->iova_maps[i].buf);
            memset(&hw->iova_maps[i], 0, sizeof(hw->iova_maps[i]));
            return;
        }
    }
}

static void *fake_map_iova(void *ctx, uint64_t iova, uint32_t size, bool cacheable) {
    struct fake_hw *hw = (struct fake_hw *)ctx;

    if (cacheable) {
        hw->cacheable_violations++;
    }
    for (uint32_t i = 0U; i < MAX_IOVA_MAPS; i++) {
        if (hw->iova_maps[i].used && hw->iova_maps[i].iova == iova &&
            size <= hw->iova_maps[i].size) {
            return hw->iova_maps[i].buf;
        }
    }
    return NULL;
}

static void fake_unmap_iova(void *ctx, void *va, uint32_t size) {
    (void)ctx;
    (void)va;
    (void)size;
}

static int fake_cache_flush(void *ctx, uint64_t iova, uint32_t size) {
    (void)ctx;
    (void)iova;
    (void)size;
    return 0;
}

static struct vdec_hw_ops make_hw_ops(struct fake_hw *hw) {
    struct vdec_hw_ops ops;
    memset(&ops, 0, sizeof(ops));
    ops.ctx = hw;
    ops.reg_write = fake_reg_write;
    ops.reg_read = fake_reg_read;
    ops.lock_core = fake_lock_core;
    ops.unlock_core = fake_unlock_core;
    ops.wait_isr = fake_wait_isr;
    ops.alloc_mva = fake_alloc_mva;
    ops.free_mva = fake_free_mva;
    ops.map_iova = fake_map_iova;
    ops.unmap_iova = fake_unmap_iova;
    ops.cache_flush = fake_cache_flush;
    ops.log_level = 0;
    return ops;
}

static bool has_reg_write(const struct fake_hw *hw, uint32_t offset, uint32_t *out_last_val) {
    bool found = false;
    uint32_t val = 0U;

    for (uint32_t i = 0U; i < hw->log_cnt; i++) {
        if (hw->log[i].is_write && hw->log[i].offset == offset) {
            found = true;
            val = hw->log[i].value;
        }
    }
    if (out_last_val) {
        *out_last_val = val;
    }
    return found;
}

static uint8_t *load_file(const char *path, size_t *out_len) {
    FILE *f = fopen(path, "rb");
    long sz;
    uint8_t *buf;

    if (!f) {
        return NULL;
    }
    assert(fseek(f, 0, SEEK_END) == 0);
    sz = ftell(f);
    assert(sz > 0);
    assert(fseek(f, 0, SEEK_SET) == 0);
    buf = (uint8_t *)malloc((size_t)sz);
    assert(buf != NULL);
    assert(fread(buf, 1U, (size_t)sz, f) == (size_t)sz);
    fclose(f);
    *out_len = (size_t)sz;
    return buf;
}

struct frame_slice {
    size_t offset;
    size_t len;
};

static uint32_t split_mp4_frames(const uint8_t *data, size_t size,
                                 struct frame_slice *out, uint32_t max_frames) {
    size_t vop_offs[MAX_FRAMES];
    uint32_t vop_cnt = 0U;
    uint32_t cnt = 0U;

    for (size_t i = 0U; i + 3U < size && vop_cnt < MAX_FRAMES; i++) {
        if (data[i] == 0x00U && data[i + 1U] == 0x00U &&
            data[i + 2U] == 0x01U && data[i + 3U] == 0xB6U) {
            vop_offs[vop_cnt++] = i;
        }
    }
    assert(vop_cnt > 0U);

    for (uint32_t i = 0U; i < vop_cnt && cnt < max_frames; i++) {
        size_t start = (i == 0U) ? 0U : vop_offs[i];
        size_t end = (i + 1U < vop_cnt) ? vop_offs[i + 1U] : size;
        if (i > 0U && start >= 7U &&
            data[start - 7U] == 0x00U && data[start - 6U] == 0x00U &&
            data[start - 5U] == 0x01U && data[start - 4U] == 0xB3U) {
            start -= 7U;
        }
        if (i + 1U < vop_cnt && end >= 7U &&
            data[end - 7U] == 0x00U && data[end - 6U] == 0x00U &&
            data[end - 5U] == 0x01U && data[end - 4U] == 0xB3U) {
            end -= 7U;
        }
        out[cnt].offset = start;
        out[cnt].len = end - start;
        cnt++;
    }
    return cnt;
}

static uint32_t split_h263_frames(const uint8_t *data, size_t size,
                                  struct frame_slice *out, uint32_t max_frames) {
    size_t psc_offs[MAX_FRAMES];
    uint32_t psc_cnt = 0U;
    uint32_t cnt = 0U;

    for (size_t i = 0U; i + 2U < size && psc_cnt < MAX_FRAMES; i++) {
        if (data[i] == 0x00U && data[i + 1U] == 0x00U && (data[i + 2U] & 0xFCU) == 0x80U) {
            psc_offs[psc_cnt++] = i;
        }
    }
    assert(psc_cnt > 0U);

    for (uint32_t i = 0U; i < psc_cnt && cnt < max_frames; i++) {
        size_t start = psc_offs[i];
        size_t end = (i + 1U < psc_cnt) ? psc_offs[i + 1U] : size;
        out[cnt].offset = start;
        out[cnt].len = end - start;
        cnt++;
    }
    return cnt;
}

struct bitwriter {
    uint8_t buf[512];
    size_t bit_pos;
};

static void bw_put(struct bitwriter *bw, uint32_t val, uint32_t bits) {
    for (uint32_t i = 0U; i < bits; i++) {
        uint32_t b = (val >> (bits - 1U - i)) & 1U;
        if (b != 0U) {
            bw->buf[bw->bit_pos >> 3] |= (uint8_t)(1U << (7U - (bw->bit_pos & 7U)));
        }
        bw->bit_pos++;
    }
}

static void bw_align(struct bitwriter *bw) {
    while ((bw->bit_pos & 7U) != 0U) {
        bw_put(bw, 0U, 1U);
    }
}

static void test_codec_ops_metadata(void) {
    assert(strcmp(vdec_mpeg4_codec_ops.name, "mpeg4") == 0);
    assert(vdec_mpeg4_codec_ops.codec_id == VDEC_CODEC_MPEG4);
    assert(vdec_mpeg4_codec_ops.codec_bit == (1U << 4));
    assert(vdec_mpeg4_codec_ops.fourcc == VCU_PIX_FMT_MPEG4);
    assert(vdec_mpeg4_codec_ops.min_w == 16U);
    assert(vdec_mpeg4_codec_ops.max_w == 2048U);
    assert(vdec_mpeg4_codec_ops.step_w == 16U);
    assert(vdec_mpeg4_codec_ops.min_h == 16U);
    assert(vdec_mpeg4_codec_ops.max_h == 1088U);
    assert(vdec_mpeg4_codec_ops.step_h == 32U);

    assert(strcmp(vdec_h263_codec_ops.name, "h263") == 0);
    assert(vdec_h263_codec_ops.codec_id == VDEC_CODEC_H263);
    assert(vdec_h263_codec_ops.codec_bit == (1U << 5));
    assert(vdec_h263_codec_ops.fourcc == VCU_PIX_FMT_H263);
    assert(vdec_h263_codec_ops.min_w == 128U);
    assert(vdec_h263_codec_ops.max_w == 1408U);
    assert(vdec_h263_codec_ops.step_w == 16U);
    assert(vdec_h263_codec_ops.min_h == 96U);
    assert(vdec_h263_codec_ops.max_h == 1152U);
    assert(vdec_h263_codec_ops.step_h == 32U);
    printf("PASS test_codec_ops_metadata\n");
}

static void test_real_mpeg4_sp(const char *path) {
    struct fake_hw hw;
    struct vdec_hw_ops ops;
    struct vdec_vsi vsi;
    void *priv = NULL;
    size_t file_sz = 0U;
    uint8_t *file_data = load_file(path, &file_sz);
    struct frame_slice frames[MAX_FRAMES];
    uint32_t frame_cnt;
    uint32_t data[6];
    uint32_t disp_seen = 0U;
    uint32_t free_seen = 0U;
    uint32_t reg_val = 0U;

    assert(file_data != NULL);
    frame_cnt = split_mp4_frames(file_data, file_sz, frames, MAX_FRAMES);
    assert(frame_cnt >= 5U);

    fake_hw_init(&hw);
    ops = make_hw_ops(&hw);
    memset(&vsi, 0, sizeof(vsi));
    memset(data, 0, sizeof(data));

    assert(vdec_mpeg4_codec_ops.init(&priv, &ops, 0x1000ULL, 1U) == 0);

    {
        uint64_t bs_dma = fake_register_bs(&hw, file_data + frames[0].offset, (uint32_t)frames[0].len);
        vsi.dec.bs_dma = bs_dma;
        vsi.dec.vdec_bs_va = 0xAA0000ULL;
        vsi.dec.vdec_fb_va = 0ULL;
        data[0] = (uint32_t)frames[0].len;
        assert(vdec_mpeg4_codec_ops.start(priv, &vsi, data) == 0);
        assert(vsi.dec.vdec_changed_info == VDEC_RES_CHANGE);
        assert(vsi.pic.pic_w == 320U);
        assert(vsi.pic.pic_h == 240U);
        assert(vsi.pic.buf_w == 320U);
        assert(vsi.pic.buf_h == 256U);
        assert(vsi.pic.fb_sz[0] == 320U * 256U * 3U / 2U);
        assert(vsi.pic.fourcc == VCU_PIX_FMT_NV12);
        assert(vsi.pic.layout_mode == 0U);
        assert(vsi.dec.fb_num_planes == 1U);
        assert(vsi.codec_fmt == VCU_PIX_FMT_MPEG4);
        fake_unregister_bs(&hw, bs_dma);
    }

    for (uint32_t i = 0U; i < frame_cnt; i++) {
        uint64_t bs_dma = fake_register_bs(&hw, file_data + frames[i].offset, (uint32_t)frames[i].len);
        uint64_t fb_dma = 0x20000000ULL + (uint64_t)i * 0x40000ULL;
        uint64_t fb_va = 0xBB0000ULL + i;

        fake_hw_clear_log(&hw);
        vsi.dec.bs_dma = bs_dma;
        vsi.dec.vdec_bs_va = 0xAA0000ULL + i;
        vsi.dec.vdec_fb_va = fb_va;
        vsi.dec.fb_dma[0] = fb_dma;
        vsi.dec.fb_num_planes = 1U;
        vsi.dec.timestamp = (uint64_t)(i + 1U) * 40000ULL;
        data[0] = (uint32_t)frames[i].len;

        assert(vdec_mpeg4_codec_ops.start(priv, &vsi, data) == 0);
        assert(vsi.dec.vdec_changed_info == VDEC_NO_CHANGE);
        assert(has_reg_write(&hw, VDEC_REG_MISC_MODE, &reg_val) && reg_val == 1U);
        assert(has_reg_write(&hw, VDEC_MC_OFF + 0x220U, &reg_val) && reg_val == 1U);
        assert(has_reg_write(&hw, VDEC_MC_OFF + 0x224U, &reg_val) && reg_val == (uint32_t)(fb_dma >> 9));
        assert(has_reg_write(&hw, VDEC_MC_OFF + 0x228U, &reg_val) &&
               reg_val == (uint32_t)((fb_dma + 320U * 256U) >> 8));
        assert(has_reg_write(&hw, VDEC_VLD_OFF + 0x1E4U, &reg_val) && reg_val == 0U);
        fake_unregister_bs(&hw, bs_dma);
    }

    disp_seen = vsi.list_disp.count;
    free_seen = vsi.list_free.count;
    assert(disp_seen == frame_cnt);
    assert(free_seen == frame_cnt);
    assert(hw.sram_downloads > 0U);
    assert(hw.sram_uploads == 0U);
    assert(hw.vld_trig_pulses == frame_cnt);
    assert(hw.lock_calls == frame_cnt);
    assert(hw.unlock_calls == frame_cnt);
    assert(hw.lock_depth == 0);
    assert(hw.misc_a4_writes == 0U);
    assert(hw.cacheable_violations == 0U);

    vdec_mpeg4_codec_ops.deinit(priv);
    assert(hw.active_mva_count == 0U);
    assert(hw.total_mva_allocs == hw.total_mva_frees);
    free(file_data);
    printf("PASS test_real_mpeg4_sp (%u frames)\n", frame_cnt);
}

static void test_real_mpeg4_asp(const char *path) {
    struct fake_hw hw;
    struct vdec_hw_ops ops;
    struct vdec_vsi vsi;
    void *priv = NULL;
    size_t file_sz = 0U;
    uint8_t *file_data = load_file(path, &file_sz);
    struct frame_slice frames[MAX_FRAMES];
    uint32_t frame_cnt;
    uint32_t data[6];
    uint32_t reg_val = 0U;
    uint32_t b_frames_hw = 0U;
    uint32_t saw_nonzero_trd_trb = 0U;
    uint32_t saw_quant_type_mpeg = 0U;
    uint32_t disp_ids[MAX_FRAMES];
    uint32_t free_ids[MAX_FRAMES];

    assert(file_data != NULL);
    frame_cnt = split_mp4_frames(file_data, file_sz, frames, MAX_FRAMES);
    assert(frame_cnt >= 6U);

    fake_hw_init(&hw);
    ops = make_hw_ops(&hw);
    memset(&vsi, 0, sizeof(vsi));
    memset(data, 0, sizeof(data));

    assert(vdec_mpeg4_codec_ops.init(&priv, &ops, 0x2000ULL, 2U) == 0);

    {
        uint64_t bs_dma = fake_register_bs(&hw, file_data + frames[0].offset, (uint32_t)frames[0].len);
        vsi.dec.bs_dma = bs_dma;
        vsi.dec.vdec_bs_va = 0xAA1000ULL;
        vsi.dec.vdec_fb_va = 0ULL;
        data[0] = (uint32_t)frames[0].len;
        assert(vdec_mpeg4_codec_ops.start(priv, &vsi, data) == 0);
        assert(vsi.dec.vdec_changed_info == VDEC_RES_CHANGE);
        assert(vsi.pic.pic_w == 320U && vsi.pic.pic_h == 240U);
        assert(vsi.dec.fb_num_planes == 1U);
        fake_unregister_bs(&hw, bs_dma);
    }

    for (uint32_t i = 0U; i < frame_cnt; i++) {
        uint64_t bs_dma = fake_register_bs(&hw, file_data + frames[i].offset, (uint32_t)frames[i].len);
        uint64_t fb_dma = 0x30000000ULL + (uint64_t)i * 0x40000ULL;
        uint64_t fb_va = 0xCC0000ULL + i;

        fake_hw_clear_log(&hw);
        vsi.dec.bs_dma = bs_dma;
        vsi.dec.vdec_bs_va = 0xAA1000ULL + i;
        vsi.dec.vdec_fb_va = fb_va;
        vsi.dec.fb_dma[0] = fb_dma;
        vsi.dec.fb_num_planes = 1U;
        vsi.dec.timestamp = (uint64_t)(i + 1U) * 40000ULL;
        data[0] = (uint32_t)frames[i].len;

        assert(vdec_mpeg4_codec_ops.start(priv, &vsi, data) == 0);
        assert(has_reg_write(&hw, VDEC_VLD_OFF + 0x1C4U, &reg_val));
        if ((reg_val & (1U << 24)) != 0U) {
            saw_quant_type_mpeg++;
        }
        if (has_reg_write(&hw, VDEC_MC_OFF + 0x024U, &reg_val) && reg_val == 4U) {
            uint32_t trd_trb = 0U;
            uint32_t scale_p = 0U;
            b_frames_hw++;
            assert(has_reg_write(&hw, VDEC_AVCMV_OFF + 0x2E0U, &trd_trb));
            assert(has_reg_write(&hw, VDEC_AVCMV_OFF + 0x2F0U, &scale_p));
            if ((trd_trb & 0xFFFFU) > 0U && (trd_trb >> 16) > 0U && scale_p != 0U) {
                saw_nonzero_trd_trb++;
            }
        }
        fake_unregister_bs(&hw, bs_dma);
    }

    vsi.dec.bs_dma = 0ULL;
    vsi.dec.vdec_bs_va = 0ULL;
    vsi.dec.vdec_fb_va = 0ULL;
    data[0] = 0U;
    assert(vdec_mpeg4_codec_ops.start(priv, &vsi, data) == 0);

    assert(b_frames_hw > 0U);
    assert(saw_nonzero_trd_trb == b_frames_hw);
    assert(saw_quant_type_mpeg == frame_cnt);
    assert(hw.sram_uploads > 0U);
    assert(hw.sram_downloads > 0U);

    assert(vsi.list_disp.count == frame_cnt);
    assert(vsi.list_free.count == frame_cnt);
    memset(disp_ids, 0, sizeof(disp_ids));
    memset(free_ids, 0, sizeof(free_ids));
    for (uint32_t i = 0U; i < frame_cnt; i++) {
        uint64_t dva = vsi.list_disp.fb_list[i].vdec_fb_va;
        uint64_t fva = vsi.list_free.fb_list[i].vdec_fb_va;
        assert(dva >= 0xCC0000ULL && dva < 0xCC0000ULL + frame_cnt);
        assert(fva >= 0xCC0000ULL && fva < 0xCC0000ULL + frame_cnt);
        disp_ids[dva - 0xCC0000ULL]++;
        free_ids[fva - 0xCC0000ULL]++;
    }
    for (uint32_t i = 0U; i < frame_cnt; i++) {
        assert(disp_ids[i] == 1U);
        assert(free_ids[i] == 1U);
    }
    assert(vsi.list_disp.fb_list[0].vdec_fb_va == 0xCC0000ULL);
    assert(vsi.list_disp.fb_list[1].frame_type == MTK_FRAME_B);

    assert(hw.lock_calls == frame_cnt);
    assert(hw.unlock_calls == frame_cnt);
    assert(hw.lock_depth == 0);
    assert(hw.misc_a4_writes == 0U);
    assert(hw.cacheable_violations == 0U);

    vdec_mpeg4_codec_ops.deinit(priv);
    assert(hw.active_mva_count == 0U);
    assert(hw.total_mva_allocs == hw.total_mva_frees);
    free(file_data);
    printf("PASS test_real_mpeg4_asp (%u frames, %u B-VOPs reordered)\n", frame_cnt, b_frames_hw);
}

static void test_real_h263_cif(const char *path) {
    struct fake_hw hw;
    struct vdec_hw_ops ops;
    struct vdec_vsi vsi;
    void *priv = NULL;
    size_t file_sz = 0U;
    uint8_t *file_data = load_file(path, &file_sz);
    struct frame_slice frames[MAX_FRAMES];
    uint32_t frame_cnt;
    uint32_t data[6];
    uint32_t reg_val = 0U;

    assert(file_data != NULL);
    frame_cnt = split_h263_frames(file_data, file_sz, frames, MAX_FRAMES);
    assert(frame_cnt >= 5U);

    fake_hw_init(&hw);
    ops = make_hw_ops(&hw);
    memset(&vsi, 0, sizeof(vsi));
    memset(data, 0, sizeof(data));

    assert(vdec_h263_codec_ops.init(&priv, &ops, 0x3000ULL, 3U) == 0);

    {
        uint64_t bs_dma = fake_register_bs(&hw, file_data + frames[0].offset, (uint32_t)frames[0].len);
        vsi.dec.bs_dma = bs_dma;
        vsi.dec.vdec_bs_va = 0xDD0000ULL;
        vsi.dec.vdec_fb_va = 0ULL;
        data[0] = (uint32_t)frames[0].len;
        assert(vdec_h263_codec_ops.start(priv, &vsi, data) == 0);
        assert(vsi.dec.vdec_changed_info == VDEC_RES_CHANGE);
        assert(vsi.pic.pic_w == 352U);
        assert(vsi.pic.pic_h == 288U);
        assert(vsi.pic.buf_w == 352U);
        assert(vsi.pic.buf_h == 288U);
        assert(vsi.pic.fb_sz[0] == 352U * 288U * 3U / 2U);
        assert(vsi.dec.fb_num_planes == 1U);
        assert(vsi.codec_fmt == VCU_PIX_FMT_H263);
        fake_unregister_bs(&hw, bs_dma);
    }

    for (uint32_t i = 0U; i < frame_cnt; i++) {
        uint64_t bs_dma = fake_register_bs(&hw, file_data + frames[i].offset, (uint32_t)frames[i].len);
        uint64_t fb_dma = 0x40000000ULL + (uint64_t)i * 0x40000ULL;

        fake_hw_clear_log(&hw);
        vsi.dec.bs_dma = bs_dma;
        vsi.dec.vdec_bs_va = 0xDD0000ULL + i;
        vsi.dec.vdec_fb_va = 0xEE0000ULL + i;
        vsi.dec.fb_dma[0] = fb_dma;
        vsi.dec.fb_num_planes = 1U;
        vsi.dec.timestamp = (uint64_t)(i + 1U) * 40000ULL;
        data[0] = (uint32_t)frames[i].len;

        assert(vdec_h263_codec_ops.start(priv, &vsi, data) == 0);
        assert(has_reg_write(&hw, VDEC_VLD_OFF + 0x1D8U, &reg_val) && reg_val == 3U);
        assert(has_reg_write(&hw, VDEC_VLD_OFF + 0x1FCU, &reg_val) && reg_val == 0x21U);
        assert(has_reg_write(&hw, VDEC_VLD_OFF + 0x1C4U, &reg_val) && ((reg_val & (1U << 19)) != 0U));
        assert(has_reg_write(&hw, VDEC_VLD_OFF + 0x088U, &reg_val) && ((reg_val & 0x1000U) != 0U));
        assert(has_reg_write(&hw, VDEC_MC_OFF + 0x220U, &reg_val) && reg_val == 1U);
        assert(has_reg_write(&hw, VDEC_MC_OFF + 0x224U, &reg_val) && reg_val == (uint32_t)(fb_dma >> 9));
        assert(has_reg_write(&hw, VDEC_MC_OFF + 0x228U, &reg_val) &&
               reg_val == (uint32_t)((fb_dma + 352U * 288U) >> 8));
        fake_unregister_bs(&hw, bs_dma);
    }

    assert(vsi.list_disp.count == frame_cnt);
    assert(vsi.list_free.count == frame_cnt);
    assert(hw.lock_calls == frame_cnt);
    assert(hw.unlock_calls == frame_cnt);
    assert(hw.lock_depth == 0);
    assert(hw.misc_a4_writes == 0U);
    assert(hw.cacheable_violations == 0U);

    vdec_h263_codec_ops.deinit(priv);
    assert(hw.active_mva_count == 0U);
    assert(hw.total_mva_allocs == hw.total_mva_frees);
    free(file_data);
    printf("PASS test_real_h263_cif (%u frames)\n", frame_cnt);
}

static size_t build_synthetic_vol_custom_qm(uint8_t out[512], uint32_t w, uint32_t h,
                                            uint32_t shape) {
    struct bitwriter bw;
    memset(&bw, 0, sizeof(bw));

    bw_put(&bw, 0x000001B0U, 32U);
    bw_put(&bw, 0xF5U, 8U);
    bw_put(&bw, 0x00000120U, 32U);
    bw_put(&bw, 0U, 1U);
    bw_put(&bw, 0x01U, 8U);
    bw_put(&bw, 0U, 1U);
    bw_put(&bw, 1U, 4U);
    bw_put(&bw, 1U, 1U);
    bw_put(&bw, 1U, 2U);
    bw_put(&bw, 0U, 1U);
    bw_put(&bw, 0U, 1U);
    bw_put(&bw, shape, 2U);
    bw_put(&bw, 1U, 1U);
    bw_put(&bw, 30U, 16U);
    bw_put(&bw, 1U, 1U);
    bw_put(&bw, 0U, 1U);
    bw_put(&bw, 1U, 1U);
    bw_put(&bw, w, 13U);
    bw_put(&bw, 1U, 1U);
    bw_put(&bw, h, 13U);
    bw_put(&bw, 1U, 1U);
    bw_put(&bw, 0U, 1U);
    bw_put(&bw, 1U, 1U);
    bw_put(&bw, 0U, 1U);
    bw_put(&bw, 0U, 1U);
    bw_put(&bw, 1U, 1U);
    bw_put(&bw, 1U, 1U);
    bw_put(&bw, 8U, 8U);
    bw_put(&bw, 17U, 8U);
    bw_put(&bw, 18U, 8U);
    bw_put(&bw, 19U, 8U);
    bw_put(&bw, 0U, 8U);
    bw_put(&bw, 1U, 1U);
    bw_put(&bw, 16U, 8U);
    bw_put(&bw, 20U, 8U);
    bw_put(&bw, 0U, 8U);
    bw_put(&bw, 1U, 1U);
    bw_put(&bw, 1U, 1U);
    bw_put(&bw, 0U, 1U);
    bw_put(&bw, 0U, 1U);
    bw_align(&bw);
    memcpy(out, bw.buf, bw.bit_pos >> 3);
    return bw.bit_pos >> 3;
}

static size_t build_synthetic_vop(uint8_t out[128], uint32_t coding_type,
                                  uint32_t time_inc, uint32_t coded) {
    struct bitwriter bw;
    memset(&bw, 0, sizeof(bw));

    bw_put(&bw, 0x000001B6U, 32U);
    bw_put(&bw, coding_type, 2U);
    bw_put(&bw, 0U, 1U);
    bw_put(&bw, 1U, 1U);
    bw_put(&bw, time_inc, 5U);
    bw_put(&bw, 1U, 1U);
    bw_put(&bw, coded, 1U);
    if (coded != 0U) {
        if (coding_type == TEST_VOP_P) {
            bw_put(&bw, 0U, 1U);
        }
        bw_put(&bw, 0U, 3U);
        bw_put(&bw, 10U, 5U);
        if (coding_type != TEST_VOP_I) {
            bw_put(&bw, 1U, 3U);
        }
        if (coding_type == TEST_VOP_B) {
            bw_put(&bw, 1U, 3U);
        }
        bw_put(&bw, 0xAAU, 8U);
        bw_put(&bw, 0x55U, 8U);
    }
    bw_align(&bw);
    memcpy(out, bw.buf, bw.bit_pos >> 3);
    return bw.bit_pos >> 3;
}

static size_t build_synthetic_h263_plusptype(uint8_t out[128], uint32_t w, uint32_t h) {
    struct bitwriter bw;
    memset(&bw, 0, sizeof(bw));

    bw_put(&bw, 0x20U, 22U);
    bw_put(&bw, 0U, 8U);
    bw_put(&bw, 0x10U, 5U);
    bw_put(&bw, 7U, 3U);
    bw_put(&bw, 1U, 3U);
    bw_put(&bw, 6U, 3U);
    bw_put(&bw, 0U, 1U);
    bw_put(&bw, 0U, 1U);
    bw_put(&bw, 0U, 1U);
    bw_put(&bw, 0U, 1U);
    bw_put(&bw, 0U, 11U);
    bw_put(&bw, 0U, 3U);
    bw_put(&bw, 0U, 1U);
    bw_put(&bw, 0U, 1U);
    bw_put(&bw, 1U, 4U);
    bw_put(&bw, 0U, 1U);
    bw_put(&bw, 1U, 4U);
    bw_put(&bw, (w / 4U) - 1U, 9U);
    bw_put(&bw, 1U, 1U);
    bw_put(&bw, h / 4U, 9U);
    bw_put(&bw, 12U, 5U);
    bw_put(&bw, 0U, 1U);
    bw_put(&bw, 0xFFU, 8U);
    bw_align(&bw);
    memcpy(out, bw.buf, bw.bit_pos >> 3);
    return bw.bit_pos >> 3;
}

static void test_synthetic_edge_cases(void) {
    struct fake_hw hw;
    struct vdec_hw_ops ops;
    struct vdec_vsi vsi;
    void *priv = NULL;
    uint8_t pkt[640];
    uint8_t vol_buf[512];
    uint8_t vop_buf[128];
    size_t vol_len;
    size_t vop_len;
    uint32_t data[6];
    uint32_t sparam[10];
    uint32_t reg_val = 0U;

    fake_hw_init(&hw);
    ops = make_hw_ops(&hw);
    memset(&vsi, 0, sizeof(vsi));
    memset(data, 0, sizeof(data));
    memset(sparam, 0, sizeof(sparam));

    assert(vdec_mpeg4_codec_ops.init(&priv, &ops, 0x4000ULL, 4U) == 0);

    sparam[0] = 2U;
    assert(vdec_mpeg4_codec_ops.set_param(priv, &vsi, SET_PARAM_FB_NUM_PLANES, sparam) == 0);

    vol_len = build_synthetic_vol_custom_qm(vol_buf, 176U, 144U, 1U);
    {
        uint64_t bs_dma = fake_register_bs(&hw, vol_buf, (uint32_t)vol_len);
        vsi.dec.bs_dma = bs_dma;
        vsi.dec.vdec_bs_va = 0x100ULL;
        vsi.dec.vdec_fb_va = 0ULL;
        data[0] = (uint32_t)vol_len;
        assert(vdec_mpeg4_codec_ops.start(priv, &vsi, data) == 0);
        assert(vsi.dec.vdec_changed_info == VDEC_HW_NOT_SUPPORT);
        fake_unregister_bs(&hw, bs_dma);
    }

    vol_len = build_synthetic_vol_custom_qm(vol_buf, 176U, 144U, 0U);
    {
        uint64_t bs_dma = fake_register_bs(&hw, vol_buf, (uint32_t)vol_len);
        vsi.dec.bs_dma = bs_dma;
        vsi.dec.vdec_bs_va = 0x101ULL;
        vsi.dec.vdec_fb_va = 0ULL;
        data[0] = (uint32_t)vol_len;
        assert(vdec_mpeg4_codec_ops.start(priv, &vsi, data) == 0);
        assert(vsi.dec.vdec_changed_info == VDEC_RES_CHANGE);
        assert(vsi.pic.pic_w == 176U && vsi.pic.pic_h == 144U);
        assert(vsi.pic.buf_w == 176U && vsi.pic.buf_h == 160U);
        assert(vsi.dec.fb_num_planes == 2U);
        assert(vsi.pic.fb_sz[0] == 176U * 160U);
        assert(vsi.pic.fb_sz[1] == 176U * 160U / 2U);
        fake_unregister_bs(&hw, bs_dma);
    }

    vop_len = build_synthetic_vop(vop_buf, TEST_VOP_I, 0U, 1U);
    memcpy(pkt, vol_buf, vol_len);
    memcpy(pkt + vol_len, vop_buf, vop_len);
    {
        uint64_t bs_dma = fake_register_bs(&hw, pkt, (uint32_t)(vol_len + vop_len));
        fake_hw_clear_log(&hw);
        vsi.dec.bs_dma = bs_dma;
        vsi.dec.vdec_bs_va = 0x102ULL;
        vsi.dec.vdec_fb_va = 0xF001ULL;
        vsi.dec.fb_dma[0] = 0x60000000ULL;
        vsi.dec.fb_dma[1] = 0x61000000ULL;
        vsi.dec.fb_num_planes = 2U;
        data[0] = (uint32_t)(vol_len + vop_len);
        assert(vdec_mpeg4_codec_ops.start(priv, &vsi, data) == 0);
        assert(hw.qm_intra_commits == 1U);
        assert(hw.qm_inter_commits == 1U);
        assert(has_reg_write(&hw, VDEC_MC_OFF + 0x224U, &reg_val) && reg_val == (0x60000000U >> 9));
        assert(has_reg_write(&hw, VDEC_MC_OFF + 0x228U, &reg_val) && reg_val == (0x61000000U >> 8));
        fake_unregister_bs(&hw, bs_dma);
    }

    vop_len = build_synthetic_vop(vop_buf, TEST_VOP_P, 1U, 0U);
    {
        uint64_t bs_dma = fake_register_bs(&hw, vop_buf, (uint32_t)vop_len);
        fake_hw_clear_log(&hw);
        vsi.dec.bs_dma = bs_dma;
        vsi.dec.vdec_bs_va = 0x103ULL;
        vsi.dec.vdec_fb_va = 0xF002ULL;
        vsi.dec.fb_dma[0] = 0x62000000ULL;
        vsi.dec.fb_dma[1] = 0x63000000ULL;
        vsi.dec.fb_num_planes = 2U;
        data[0] = (uint32_t)vop_len;
        assert(vdec_mpeg4_codec_ops.start(priv, &vsi, data) == 0);
        assert(hw.vp_trig_pulses == 1U);
        assert(has_reg_write(&hw, VDEC_MC_OFF + 0x220U, &reg_val) && reg_val == 0U);
        assert(vsi.list_disp.count == 2U);
        fake_unregister_bs(&hw, bs_dma);
    }

    vop_len = build_synthetic_vop(vop_buf, TEST_VOP_P, 2U, 1U);
    {
        uint64_t bs_dma = fake_register_bs(&hw, vop_buf, (uint32_t)vop_len);
        hw.fail_wait_isr_rc = -ETIMEDOUT;
        vsi.dec.bs_dma = bs_dma;
        vsi.dec.vdec_bs_va = 0x104ULL;
        vsi.dec.vdec_fb_va = 0xF003ULL;
        vsi.dec.fb_dma[0] = 0x64000000ULL;
        vsi.dec.fb_dma[1] = 0x65000000ULL;
        data[0] = (uint32_t)vop_len;
        assert(vdec_mpeg4_codec_ops.start(priv, &vsi, data) == -ETIMEDOUT);
        assert(vsi.dec.error_code[MTK_VDEC_CORE] == ETIMEDOUT);
        assert(hw.lock_depth == 0);
        assert(hw.lock_calls == hw.unlock_calls);
        hw.fail_wait_isr_rc = 0;

        {
            uint32_t prev_sram_dl = hw.sram_downloads;
            uint32_t prev_disp_cnt = vsi.list_disp.count;

            hw.fail_wait_isr_status = -1;
            assert(vdec_mpeg4_codec_ops.start(priv, &vsi, data) == -ETIMEDOUT);
            assert(vsi.dec.error_code[MTK_VDEC_CORE] == ETIMEDOUT);
            assert(hw.sram_downloads == prev_sram_dl);
            assert(vsi.list_disp.count == prev_disp_cnt);
            assert(hw.lock_depth == 0);
            assert(hw.lock_calls == hw.unlock_calls);

            hw.fail_wait_isr_status = 1;
            assert(vdec_mpeg4_codec_ops.start(priv, &vsi, data) == -EIO);
            assert(vsi.dec.error_code[MTK_VDEC_CORE] == EIO);
            assert(hw.sram_downloads == prev_sram_dl);
            assert(vsi.list_disp.count == prev_disp_cnt);
            hw.fail_wait_isr_status = 0;
        }

        {
            uint32_t prev_disp_cnt = vsi.list_disp.count;
            uint32_t prev_allocs = hw.total_mva_allocs;

            data[0] = 0xFFFFFC00U;
            assert(vdec_mpeg4_codec_ops.start(priv, &vsi, data) == -EINVAL);
            data[0] = 0xFFFFF800U;
            assert(vdec_mpeg4_codec_ops.start(priv, &vsi, data) == -EINVAL);
            assert(hw.total_mva_allocs == prev_allocs);
            assert(vsi.list_disp.count == prev_disp_cnt);
            data[0] = (uint32_t)vop_len;
        }

        hw.fail_fetch_rdy = true;
        assert(vdec_mpeg4_codec_ops.start(priv, &vsi, data) == -EIO);
        assert(hw.lock_depth == 0);
        assert(hw.lock_calls == hw.unlock_calls);
        hw.fail_fetch_rdy = false;
        fake_unregister_bs(&hw, bs_dma);
    }

    vop_len = build_synthetic_vop(vop_buf, TEST_VOP_P, 3U, 0U);
    {
        uint64_t bs_dma = fake_register_bs(&hw, vop_buf, (uint32_t)vop_len);
        uint32_t prev_disp_cnt = vsi.list_disp.count;

        hw.fail_wait_isr_rc = 0;
        hw.fail_wait_isr_status = -1;
        vsi.dec.bs_dma = bs_dma;
        vsi.dec.vdec_bs_va = 0x105ULL;
        vsi.dec.vdec_fb_va = 0xF004ULL;
        vsi.dec.fb_dma[0] = 0x66000000ULL;
        vsi.dec.fb_dma[1] = 0x67000000ULL;
        data[0] = (uint32_t)vop_len;
        assert(vdec_mpeg4_codec_ops.start(priv, &vsi, data) == -ETIMEDOUT);
        assert(vsi.dec.error_code[MTK_VDEC_CORE] == ETIMEDOUT);
        assert(vsi.list_disp.count == prev_disp_cnt);
        assert(hw.lock_depth == 0);
        assert(hw.lock_calls == hw.unlock_calls);
        hw.fail_wait_isr_status = 0;
        fake_unregister_bs(&hw, bs_dma);
    }

    assert(vdec_mpeg4_codec_ops.reset(priv, &vsi, VDEC_FLUSH) == 0);
    assert(hw.misc_a4_writes == 0U);
    assert(hw.cacheable_violations == 0U);

    vdec_mpeg4_codec_ops.deinit(priv);
    assert(hw.active_mva_count == 0U);
    assert(hw.total_mva_allocs == hw.total_mva_frees);

    {
        void *h263_priv = NULL;
        struct vdec_vsi hvsi;
        size_t plen = build_synthetic_h263_plusptype(vop_buf, 352U, 288U);
        uint64_t bs_dma;

        fake_hw_init(&hw);
        ops = make_hw_ops(&hw);
        memset(&hvsi, 0, sizeof(hvsi));
        assert(vdec_h263_codec_ops.init(&h263_priv, &ops, 0x5000ULL, 5U) == 0);
        bs_dma = fake_register_bs(&hw, vop_buf, (uint32_t)plen);
        hvsi.dec.bs_dma = bs_dma;
        hvsi.dec.vdec_bs_va = 0x200ULL;
        hvsi.dec.vdec_fb_va = 0ULL;
        data[0] = (uint32_t)plen;
        assert(vdec_h263_codec_ops.start(h263_priv, &hvsi, data) == 0);
        assert(hvsi.dec.vdec_changed_info == VDEC_RES_CHANGE);
        assert(hvsi.pic.pic_w == 352U && hvsi.pic.pic_h == 288U);
        assert(hvsi.dec.fb_num_planes == 1U);
        fake_unregister_bs(&hw, bs_dma);
        vdec_h263_codec_ops.deinit(h263_priv);
        assert(hw.active_mva_count == 0U);
        assert(hw.misc_a4_writes == 0U);
    }

    printf("PASS test_synthetic_edge_cases\n");
}

int main(int argc, char **argv) {
    test_codec_ops_metadata();
    test_synthetic_edge_cases();
    if (argc >= 4) {
        test_real_mpeg4_sp(argv[1]);
        test_real_mpeg4_asp(argv[2]);
        test_real_h263_cif(argv[3]);
    }
    printf("ALL MPEG4/H263 TESTS PASSED\n");
    return 0;
}
