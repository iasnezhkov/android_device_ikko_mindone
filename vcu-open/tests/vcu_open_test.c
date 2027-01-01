/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (C) 2026 iKKO MindOne Open VCU Project */

#define _GNU_SOURCE

#include <errno.h>
#include <math.h>
#include <poll.h>
#include <pthread.h>
#include <signal.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "../vcu_ipc.h"
#include "../vcu_uapi.h"
#include "../vdec_h264_hw.h"
#include "../vdec_h264_parse.h"
#include "../vdec_hw_common.h"
#include "../vdec_service.h"
#include "../venc_bitstream.h"
#include "../venc_mt6789_hw.h"
#include "../venc_rc.h"

#define TEST_ASSERT(cond)                                                       \
    do {                                                                        \
        if (!(cond)) {                                                          \
            fprintf(stderr, "ASSERT FAILED at %s:%d: %s\n",                     \
                    __FILE__, __LINE__, #cond);                                 \
            exit(1);                                                            \
        }                                                                       \
    } while (0)

#define MOCK_MAX_REG_WRITES 512U
#define MOCK_MAX_ALLOCS 64U
#define MOCK_BS_BUF_SIZE (256U * 1024U)
#define MOCK_QUEUE_CAP 64U

struct mock_reg_write {
    uint32_t offset;
    uint32_t value;
};

struct mock_env {
    pthread_mutex_t lock;
    pthread_cond_t rx_cond;
    pthread_cond_t tx_cond;

    struct share_obj rx_q[MOCK_QUEUE_CAP];
    uint32_t rx_head;
    uint32_t rx_tail;
    uint32_t rx_count;
    bool rx_closed;

    struct share_obj tx_last;
    bool tx_has_last;
    uint32_t init_alive_cnt;
    uint32_t init_dead_cnt;
    uint32_t last_dec_cap;
    char last_fw_ver[16];

    int32_t expected_codec_id;
    uint32_t power_on_cnt;
    uint32_t power_off_cnt;

    struct mock_reg_write writes[MOCK_MAX_REG_WRITES];
    uint32_t write_cnt;
    uint32_t regs[MTK_VENC_HW_REG_SIZE / 4U];

    struct gce_cmds last_gce;
    uint64_t last_gce_handle;
    uint32_t last_gce_flush_order;
    uint32_t gce_flush_cnt;
    uint32_t inject_hw_bytes;
    uint32_t inject_irq_status;
    uint32_t inject_isr_timeout;
    bool leave_check_codec_untouched;
    bool leave_wait_isr_untouched;

    uint32_t active_mva_allocs;
    uint32_t active_pa_allocs;
    uint64_t next_iova;
    uint64_t next_pa;
    uint32_t pa_storage[16][2];
    uint32_t pa_used;

    uint64_t bs_iova;
    uint8_t bs_mem[MOCK_BS_BUF_SIZE];
    uint32_t cache_flush_cnt;
    uint32_t cache_inv_cnt;
};

static void mock_env_init(struct mock_env *env, int32_t expected_codec_id) {
    memset(env, 0, sizeof(*env));
    pthread_mutex_init(&env->lock, NULL);
    pthread_cond_init(&env->rx_cond, NULL);
    pthread_cond_init(&env->tx_cond, NULL);
    env->expected_codec_id = expected_codec_id;
    env->next_iova = 0x20000000ULL;
    env->next_pa = 0x90000000ULL;
    env->bs_iova = 0x40000000ULL;
    env->inject_hw_bytes = 4096U;
    env->inject_irq_status = VENC_IRQ_STATUS_FRM;
}

static void mock_env_destroy(struct mock_env *env) {
    pthread_cond_destroy(&env->tx_cond);
    pthread_cond_destroy(&env->rx_cond);
    pthread_mutex_destroy(&env->lock);
}

static void mock_reset_capture(struct mock_env *env) {
    env->write_cnt = 0U;
    memset(env->writes, 0, sizeof(env->writes));
    memset(&env->last_gce, 0, sizeof(env->last_gce));
}

static bool mock_find_reg_write(const struct mock_env *env, uint32_t offset,
                                bool last, uint32_t *out_val) {
    bool found = false;
    uint32_t val = 0U;
    for (uint32_t i = 0U; i < env->write_cnt; i++) {
        if (env->writes[i].offset == offset) {
            val = env->writes[i].value;
            found = true;
            if (!last) {
                break;
            }
        }
    }
    if (found && out_val) {
        *out_val = val;
    }
    return found;
}

static bool mock_find_gce_reg_write(const struct gce_cmds *g, uint32_t offset,
                                    bool last, uint32_t *out_val) {
    bool found = false;
    uint32_t val = 0U;
    uint64_t target = (uint64_t)(MTK_VENC_HW_BASE_PHYS + offset);
    for (uint32_t i = 0U; i < g->cmd_cnt; i++) {
        if (g->cmd[i] == (uint8_t)GCE_CMD_WRITE && g->addr[i] == target) {
            val = (uint32_t)g->data[i];
            found = true;
            if (!last) {
                break;
            }
        }
    }
    if (found && out_val) {
        *out_val = val;
    }
    return found;
}

static int mock_transport_send(void *ctx, struct share_obj *obj) {
    struct mock_env *env = (struct mock_env *)ctx;

    pthread_mutex_lock(&env->lock);
    if (obj->id == IPI_VCU_INIT && obj->len >= sizeof(struct vcu_init_ipi_msg)) {
        struct vcu_init_ipi_msg init_msg;
        memcpy(&init_msg, obj->share_buf, sizeof(init_msg));
        memcpy(env->last_fw_ver, init_msg.fw_ver, sizeof(env->last_fw_ver));
        env->last_dec_cap = init_msg.dec_cap;
        if (init_msg.signaled != 0U) {
            env->init_alive_cnt++;
        } else {
            env->init_dead_cnt++;
            env->rx_closed = true;
            pthread_cond_broadcast(&env->rx_cond);
        }
        pthread_cond_broadcast(&env->tx_cond);
        pthread_mutex_unlock(&env->lock);
        return 0;
    }

    if (obj->id == IPI_VENC_COMMON && obj->len >= sizeof(uint32_t)) {
        uint32_t msg_id = 0U;
        memcpy(&msg_id, obj->share_buf, sizeof(msg_id));
        if (msg_id == VCU_IPIMSG_ENC_CHECK_CODEC_ID) {
            if (!env->leave_check_codec_untouched) {
                struct venc_vcu_ipi_msg_common m;
                memcpy(&m, obj->share_buf, sizeof(m));
                m.status = (m.codec_id == env->expected_codec_id) ? 0 : -1;
                memcpy(obj->share_buf, &m, sizeof(m));
            }
            pthread_mutex_unlock(&env->lock);
            return 0;
        }
        if (msg_id == VCU_IPIMSG_ENC_POWER_ON || msg_id == VCU_IPIMSG_ENC_POWER_OFF) {
            struct venc_vcu_ipi_msg_common m;
            memcpy(&m, obj->share_buf, sizeof(m));
            m.status = VENC_IPI_MSG_STATUS_OK;
            memcpy(obj->share_buf, &m, sizeof(m));
            pthread_mutex_unlock(&env->lock);
            return 0;
        }
        if (msg_id == VCU_IPIMSG_ENC_WAIT_ISR) {
            if (!env->leave_wait_isr_untouched) {
                struct venc_vcu_ipi_msg_waitisr m;
                memcpy(&m, obj->share_buf, sizeof(m));
                m.irq_status = env->inject_irq_status;
                m.timeout = env->inject_isr_timeout;
                memcpy(obj->share_buf, &m, sizeof(m));
            }
            pthread_mutex_unlock(&env->lock);
            return 0;
        }
    }

    env->tx_last = *obj;
    env->tx_has_last = true;
    pthread_cond_broadcast(&env->tx_cond);
    pthread_mutex_unlock(&env->lock);
    return 0;
}

static int mock_transport_get(void *ctx, struct share_obj *obj) {
    struct mock_env *env = (struct mock_env *)ctx;

    pthread_mutex_lock(&env->lock);
    while (env->rx_count == 0U && !env->rx_closed) {
        pthread_cond_wait(&env->rx_cond, &env->lock);
    }
    if (env->rx_count == 0U && env->rx_closed) {
        pthread_mutex_unlock(&env->lock);
        return -EIO;
    }
    *obj = env->rx_q[env->rx_head];
    env->rx_head = (env->rx_head + 1U) % MOCK_QUEUE_CAP;
    env->rx_count--;
    pthread_mutex_unlock(&env->lock);
    return 0;
}

static void mock_push_rx(struct mock_env *env, const struct share_obj *obj) {
    pthread_mutex_lock(&env->lock);
    TEST_ASSERT(env->rx_count < MOCK_QUEUE_CAP);
    env->tx_has_last = false;
    env->rx_q[env->rx_tail] = *obj;
    env->rx_tail = (env->rx_tail + 1U) % MOCK_QUEUE_CAP;
    env->rx_count++;
    pthread_cond_signal(&env->rx_cond);
    pthread_mutex_unlock(&env->lock);
}

static struct share_obj mock_wait_tx(struct mock_env *env) {
    struct share_obj out;
    pthread_mutex_lock(&env->lock);
    while (!env->tx_has_last) {
        pthread_cond_wait(&env->tx_cond, &env->lock);
    }
    out = env->tx_last;
    env->tx_has_last = false;
    pthread_mutex_unlock(&env->lock);
    return out;
}

static int mock_hw_power_on(void *ctx, uint64_t ap_inst_addr, uint32_t ctx_id, uint32_t core_id) {
    struct mock_env *env = (struct mock_env *)ctx;
    (void)ap_inst_addr;
    (void)ctx_id;
    TEST_ASSERT(core_id == 0U);
    env->power_on_cnt++;
    return 0;
}

static int mock_hw_power_off(void *ctx, uint64_t ap_inst_addr, uint32_t ctx_id, uint32_t core_id) {
    struct mock_env *env = (struct mock_env *)ctx;
    (void)ap_inst_addr;
    (void)ctx_id;
    TEST_ASSERT(core_id == 0U);
    env->power_off_cnt++;
    return 0;
}

static void mock_hw_reg_write(void *ctx, uint32_t offset, uint32_t value) {
    struct mock_env *env = (struct mock_env *)ctx;
    TEST_ASSERT((offset & 3U) == 0U && offset < MTK_VENC_HW_REG_SIZE);
    env->regs[offset / 4U] = value;
    if (env->write_cnt < MOCK_MAX_REG_WRITES) {
        env->writes[env->write_cnt].offset = offset;
        env->writes[env->write_cnt].value = value;
        env->write_cnt++;
    }
    if (offset == VENC_REG_CMD_TRIGGER && value == VENC_CMD_ENCODE_FRAME) {
        uint64_t bs_addr = ((uint64_t)env->regs[VENC_REG_BS_ADDR / 4U]) << 4;
        if (bs_addr >= env->bs_iova && bs_addr < env->bs_iova + MOCK_BS_BUF_SIZE) {
            size_t rel = (size_t)(bs_addr - env->bs_iova);
            size_t n = env->inject_hw_bytes;
            if (rel + n <= MOCK_BS_BUF_SIZE && n >= 5U) {
                env->bs_mem[rel + 0U] = 0x00U;
                env->bs_mem[rel + 1U] = 0x00U;
                env->bs_mem[rel + 2U] = 0x00U;
                env->bs_mem[rel + 3U] = 0x01U;
                env->bs_mem[rel + 4U] = 0x65U;
                memset(&env->bs_mem[rel + 5U], 0xAB, n - 5U);
            }
        }
        env->regs[VENC_REG_BS_BYTE_CNT / 4U] = env->inject_hw_bytes;
    }
}

static uint32_t mock_hw_reg_read(void *ctx, uint32_t offset) {
    struct mock_env *env = (struct mock_env *)ctx;
    TEST_ASSERT((offset & 3U) == 0U && offset < MTK_VENC_HW_REG_SIZE);
    return env->regs[offset / 4U];
}

static int mock_hw_wait_isr(void *ctx, uint64_t ap_inst_addr, uint32_t ctx_id,
                            uint32_t core_id, uint32_t *out_irq_status, uint32_t *out_timeout) {
    struct mock_env *env = (struct mock_env *)ctx;
    (void)ap_inst_addr;
    (void)ctx_id;
    TEST_ASSERT(core_id == 0U);
    if (out_irq_status) {
        *out_irq_status = env->inject_irq_status;
    }
    if (out_timeout) {
        *out_timeout = env->inject_isr_timeout;
    }
    return 0;
}

static int mock_hw_gce_flush_and_wait(void *ctx, uint64_t gce_handle, uint32_t flush_order,
                                      const struct gce_cmds *cmds, uint32_t core_id) {
    struct mock_env *env = (struct mock_env *)ctx;
    uint64_t bs_addr = 0ULL;

    TEST_ASSERT(core_id == 0U);
    TEST_ASSERT(gce_handle != 0ULL);
    TEST_ASSERT(cmds != NULL && cmds->cmd_cnt > 0U && cmds->cmd_cnt <= VCODEC_CMDQ_CMD_MAX);
    env->last_gce = *cmds;
    env->last_gce_handle = gce_handle;
    env->last_gce_flush_order = flush_order;
    env->gce_flush_cnt++;

    for (uint32_t i = 0U; i < cmds->cmd_cnt; i++) {
        if (cmds->cmd[i] == (uint8_t)GCE_CMD_WRITE &&
            cmds->addr[i] == (uint64_t)(MTK_VENC_HW_BASE_PHYS + VENC_REG_BS_ADDR)) {
            bs_addr = cmds->data[i] << 4;
        }
        if (cmds->cmd[i] == (uint8_t)GCE_CMD_MEM_MV &&
            cmds->addr[i] == (uint64_t)(MTK_VENC_HW_BASE_PHYS + VENC_REG_BS_BYTE_CNT)) {
            uint64_t pa = cmds->data[i];
            if (pa >= 0x90000000ULL && ((pa - 0x90000000ULL) % 4096ULL) == 0ULL) {
                uint32_t idx = (uint32_t)((pa - 0x90000000ULL) / 4096ULL);
                if (idx < 16U) {
                    env->pa_storage[idx][0] = env->inject_hw_bytes;
                }
            }
        }
        if (cmds->cmd[i] == (uint8_t)GCE_CMD_MEM_MV &&
            cmds->addr[i] == (uint64_t)(MTK_VENC_HW_BASE_PHYS + VENC_REG_IRQ_STATUS)) {
            uint64_t pa = cmds->data[i];
            if (pa >= 0x90000004ULL && ((pa - 0x90000000ULL) % 4096ULL) == 4ULL) {
                uint32_t idx = (uint32_t)((pa - 0x90000000ULL) / 4096ULL);
                if (idx < 16U) {
                    env->pa_storage[idx][1] = env->inject_irq_status;
                }
            }
        }
    }

    if (bs_addr >= env->bs_iova && bs_addr < env->bs_iova + MOCK_BS_BUF_SIZE) {
        size_t rel = (size_t)(bs_addr - env->bs_iova);
        size_t n = env->inject_hw_bytes;
        if (rel + n <= MOCK_BS_BUF_SIZE && n >= 5U) {
            env->bs_mem[rel + 0U] = 0x00U;
            env->bs_mem[rel + 1U] = 0x00U;
            env->bs_mem[rel + 2U] = 0x00U;
            env->bs_mem[rel + 3U] = 0x01U;
            env->bs_mem[rel + 4U] = 0x26U;
            memset(&env->bs_mem[rel + 5U], 0xCD, n - 5U);
        }
    }
    return 0;
}

static int mock_hw_alloc_mva(void *ctx, uint32_t size, bool map_cpu, struct venc_mva_buf *out) {
    struct mock_env *env = (struct mock_env *)ctx;
    (void)map_cpu;
    TEST_ASSERT(size > 0U && (size & 0xFFFU) == 0U);
    memset(out, 0, sizeof(*out));
    out->iova = env->next_iova;
    out->va_id = env->next_iova;
    out->size = size;
    env->next_iova += (uint64_t)size + 0x10000ULL;
    env->active_mva_allocs++;
    return 0;
}

static void mock_hw_free_mva(void *ctx, struct venc_mva_buf *buf) {
    struct mock_env *env = (struct mock_env *)ctx;
    if (buf && buf->iova != 0ULL) {
        TEST_ASSERT(env->active_mva_allocs > 0U);
        env->active_mva_allocs--;
        memset(buf, 0, sizeof(*buf));
    }
}

static int mock_hw_alloc_pa_page(void *ctx, struct venc_pa_buf *out) {
    struct mock_env *env = (struct mock_env *)ctx;
    uint32_t idx = env->pa_used;
    TEST_ASSERT(idx < 16U);
    env->pa_used++;
    env->pa_storage[idx][0] = 0U;
    env->pa_storage[idx][1] = 0U;
    out->pa = 0x90000000ULL + (uint64_t)idx * 4096ULL;
    out->va_id = out->pa;
    out->cpu_va = &env->pa_storage[idx][0];
    out->size = 4096U;
    env->active_pa_allocs++;
    return 0;
}

static void mock_hw_free_pa_page(void *ctx, struct venc_pa_buf *buf) {
    struct mock_env *env = (struct mock_env *)ctx;
    if (buf && buf->pa != 0ULL) {
        TEST_ASSERT(env->active_pa_allocs > 0U);
        env->active_pa_allocs--;
        memset(buf, 0, sizeof(*buf));
    }
}

static void *mock_hw_map_io_iova(void *ctx, uint64_t iova, uint32_t size, bool cacheable) {
    struct mock_env *env = (struct mock_env *)ctx;
    (void)cacheable;
    if (iova >= env->bs_iova && (iova - env->bs_iova) + size <= MOCK_BS_BUF_SIZE) {
        return env->bs_mem + (size_t)(iova - env->bs_iova);
    }
    return NULL;
}

static void mock_hw_unmap_io_iova(void *ctx, void *va, uint32_t size) {
    (void)ctx;
    (void)va;
    (void)size;
}

static int mock_hw_cache_flush(void *ctx, uint64_t iova, uint32_t size) {
    struct mock_env *env = (struct mock_env *)ctx;
    (void)iova;
    (void)size;
    env->cache_flush_cnt++;
    return 0;
}

static int mock_hw_cache_inv(void *ctx, uint64_t iova, uint32_t size) {
    struct mock_env *env = (struct mock_env *)ctx;
    (void)iova;
    (void)size;
    env->cache_inv_cnt++;
    return 0;
}

static struct venc_hw_ops make_mock_hw_ops(struct mock_env *env,
                                           enum venc_hw_backend_type backend) {
    struct venc_hw_ops ops;
    memset(&ops, 0, sizeof(ops));
    ops.ctx = env;
    ops.backend = backend;
    ops.power_on = mock_hw_power_on;
    ops.power_off = mock_hw_power_off;
    ops.reg_write = mock_hw_reg_write;
    ops.reg_read = mock_hw_reg_read;
    ops.wait_isr = mock_hw_wait_isr;
    ops.gce_flush_and_wait = mock_hw_gce_flush_and_wait;
    ops.alloc_mva = mock_hw_alloc_mva;
    ops.free_mva = mock_hw_free_mva;
    ops.alloc_pa_page = mock_hw_alloc_pa_page;
    ops.free_pa_page = mock_hw_free_pa_page;
    ops.map_io_iova = mock_hw_map_io_iova;
    ops.unmap_io_iova = mock_hw_unmap_io_iova;
    ops.cache_flush = mock_hw_cache_flush;
    ops.cache_invalidate = mock_hw_cache_inv;
    return ops;
}

static void test_wire_abi(void) {
    struct vcu_mtk_video_fmt fmts[MTK_MAX_ENC_CODECS_SUPPORT];
    struct vcu_mtk_codec_framesizes fsizes[MTK_MAX_ENC_CODECS_SUPPORT];
    uint32_t enc_cnt = 0U;
    uint32_t frm_cnt = 0U;

    TEST_ASSERT(sizeof(struct share_obj) == 72U);
    TEST_ASSERT(sizeof(struct mem_obj) == 32U);
    TEST_ASSERT(sizeof(struct map_obj) == 16U);
    TEST_ASSERT(sizeof(struct gce_cmds) == 59400U);
    TEST_ASSERT(sizeof(struct gce_cmdq_obj) == 32U);
    TEST_ASSERT(sizeof(struct gce_obj) == 16U);
    TEST_ASSERT(sizeof(struct log_test_nofuse) == 1028U);
    TEST_ASSERT(offsetof(struct log_test_nofuse, log_info) == 4U);
    TEST_ASSERT(sizeof(struct vcu_init_ipi_msg) == 28U);
    TEST_ASSERT(sizeof(struct venc_vcu_config) == 556U);
    TEST_ASSERT(sizeof(struct ring_input_list) == 2064U);
    TEST_ASSERT(sizeof(struct venc_info) == 216U);
    TEST_ASSERT(sizeof(struct venc_vsi) == 3016U);
    TEST_ASSERT(offsetof(struct venc_vsi, sizeimage) == 0x22cU);
    TEST_ASSERT(offsetof(struct venc_vsi, list_free) == 0x250U);
    TEST_ASSERT(offsetof(struct venc_vsi, venc) == 0xa60U);
    TEST_ASSERT(offsetof(struct venc_vsi, sync_mode) == 0xb38U);
    TEST_ASSERT(offsetof(struct venc_vsi, meta_addr) == 0xb48U);
    TEST_ASSERT(offsetof(struct venc_vsi, qpmap_addr) == 0xb60U);
    TEST_ASSERT(offsetof(struct venc_vsi, hw_proc_cnt) == 0xbb0U);

    TEST_ASSERT(VCU_SET_OBJECT == 0x40487600UL);
    TEST_ASSERT(VCU_MVA_ALLOCATION == 0xc0207601UL);
    TEST_ASSERT(VCU_MVA_FREE == 0xc0207602UL);
    TEST_ASSERT(VCU_CACHE_FLUSH_BUFF == 0xc0207604UL);
    TEST_ASSERT(VCU_CACHE_INVALIDATE_BUFF == 0xc0207605UL);
    TEST_ASSERT(VCU_PA_ALLOCATION == 0xc0207606UL);
    TEST_ASSERT(VCU_PA_FREE == 0xc0207607UL);
    TEST_ASSERT(VCU_GCE_SET_CMD_FLUSH == 0x40207608UL);
    TEST_ASSERT(VCU_GCE_WAIT_CALLBACK == 0x40107609UL);
    TEST_ASSERT(VCU_GET_OBJECT == 0xc048760aUL);
    TEST_ASSERT(VCU_SET_MMAP_TYPE == 0x4010760dUL);

    {
        bool found_h265 = false;
        bool found_hevc = false;
        vcu_fill_supported_formats(fmts);
        for (uint32_t i = 0U; i < MTK_MAX_ENC_CODECS_SUPPORT; i++) {
            if (fmts[i].fourcc == 0U) {
                continue;
            }
            if (fmts[i].fourcc == VCU_PIX_FMT_H265) {
                found_h265 = true;
            }
            if (fmts[i].fourcc == VCU_PIX_FMT_HEVC) {
                found_hevc = true;
            }
            if (fmts[i].type == MTK_FMT_ENC) {
                TEST_ASSERT(fmts[i].num_planes == 1U);
                enc_cnt++;
            } else if (fmts[i].type == MTK_FMT_FRAME) {
                TEST_ASSERT(fmts[i].num_planes >= 1U && fmts[i].num_planes <= VENC_VIDEO_MAX_PLANES);
                frm_cnt++;
            }
        }
        TEST_ASSERT(found_h265 && !found_hevc);
    }
    TEST_ASSERT(enc_cnt == 3U);
    TEST_ASSERT(frm_cnt == 14U);

    vcu_fill_supported_framesizes(fsizes);
    TEST_ASSERT(fsizes[0].fourcc == VCU_PIX_FMT_H264);
    TEST_ASSERT(fsizes[1].fourcc == VCU_PIX_FMT_H265);
    TEST_ASSERT(fsizes[2].fourcc == VCU_PIX_FMT_HEIF);
    for (uint32_t i = 0U; i < 3U; i++) {
        TEST_ASSERT(fsizes[i].profile != 0U);
        TEST_ASSERT(fsizes[i].level > 0U);
        TEST_ASSERT(fsizes[i].stepwise.min_width <= fsizes[i].stepwise.max_width);
        TEST_ASSERT(fsizes[i].stepwise.min_height <= fsizes[i].stepwise.max_height);
        TEST_ASSERT(fsizes[i].stepwise.step_width > 0U);
        TEST_ASSERT(fsizes[i].stepwise.step_height > 0U);
    }

    printf("[PASS] test_wire_abi\n");
}

static void assert_no_unescaped_start_codes(const uint8_t *buf, size_t len) {
    size_t pos = 0U;
    uint32_t nal_count = 0U;

    TEST_ASSERT(len >= 8U);
    while (pos < len) {
        size_t next;
        TEST_ASSERT(pos + 4U < len);
        TEST_ASSERT(buf[pos] == 0x00U && buf[pos + 1U] == 0x00U &&
                    buf[pos + 2U] == 0x00U && buf[pos + 3U] == 0x01U);
        nal_count++;
        pos += 4U;
        next = pos;
        while (next < len) {
            if (next + 4U <= len &&
                buf[next] == 0x00U && buf[next + 1U] == 0x00U &&
                buf[next + 2U] == 0x00U && buf[next + 3U] == 0x01U) {
                break;
            }
            next++;
        }
        TEST_ASSERT(next > pos);
        for (size_t i = pos; i + 2U < next; i++) {
            if (buf[i] == 0x00U && buf[i + 1U] == 0x00U) {
                TEST_ASSERT(buf[i + 2U] >= 0x03U);
            }
        }
        pos = next;
    }
    TEST_ASSERT(nal_count >= 2U);
}

static void dump_bitstream_file(const char *dump_dir, const char *name,
                                const uint8_t *buf, size_t len) {
    char path[512];
    FILE *fp;
    if (!dump_dir) {
        return;
    }
    snprintf(path, sizeof(path), "%s/%s", dump_dir, name);
    fp = fopen(path, "wb");
    TEST_ASSERT(fp != NULL);
    TEST_ASSERT(fwrite(buf, 1U, len, fp) == len);
    fclose(fp);
}

static void test_bitstream_headers(const char *dump_dir) {
    struct h264_case {
        const char *name;
        uint32_t w;
        uint32_t h;
        uint8_t profile;
        bool constrained;
        bool constrained_high;
        bool cabac;
        bool t8x8;
        uint8_t primaries;
        uint8_t transfer;
        uint8_t matrix;
        bool full_range;
        uint32_t fps;
    };
    static const struct h264_case h264_cases[] = {
        { "h264_1080p_high_bt709_lim.h264", 1920U, 1080U, VENC_H264_PROFILE_HIGH, false, false, true, true, 1U, 1U, 1U, false, 30U },
        { "h264_1080p_chigh_bt709_lim.h264", 1920U, 1080U, VENC_H264_PROFILE_HIGH, false, true, true, true, 1U, 1U, 1U, false, 30U },
        { "h264_720p_main_bt709_full.h264", 1280U, 720U, VENC_H264_PROFILE_MAIN, false, false, true, false, 1U, 1U, 1U, true, 60U },
        { "h264_1080sq_high_bt601_full.h264", 1080U, 1080U, VENC_H264_PROFILE_HIGH, false, false, true, true, 5U, 6U, 5U, true, 30U },
        { "h264_4k_high_bt2020_lim.h264", 4096U, 2304U, VENC_H264_PROFILE_HIGH, false, false, true, true, 9U, 14U, 9U, false, 30U },
        { "h264_vga_cbase_bt601_lim.h264", 640U, 480U, VENC_H264_PROFILE_BASELINE, true, false, false, false, 6U, 6U, 6U, false, 30U }
    };

    struct hevc_case {
        const char *name;
        uint32_t w;
        uint32_t h;
        uint8_t primaries;
        uint8_t transfer;
        uint8_t matrix;
        bool full_range;
        uint32_t fps;
    };
    static const struct hevc_case hevc_cases[] = {
        { "hevc_1080p_bt709_lim.h265", 1920U, 1080U, 1U, 1U, 1U, false, 30U },
        { "hevc_720p_bt709_full.h265", 1280U, 720U, 1U, 1U, 1U, true, 60U },
        { "hevc_1080sq_bt601_full.h265", 1080U, 1080U, 5U, 6U, 5U, true, 30U },
        { "hevc_1240x1080_bt709_full.h265", 1240U, 1080U, 1U, 1U, 1U, true, 60U },
        { "hevc_4k_bt2020_lim.h265", 4096U, 2304U, 9U, 14U, 9U, false, 30U }
    };

    uint8_t buf[512];
    size_t len = 0U;

    for (size_t i = 0U; i < sizeof(h264_cases) / sizeof(h264_cases[0]); i++) {
        const struct h264_case *c = &h264_cases[i];
        struct venc_h264_hdr_params p;
        memset(&p, 0, sizeof(p));
        p.width = c->w;
        p.height = c->h;
        p.profile_idc = c->profile;
        p.level_idc = venc_h264_compute_level_idc(c->w, c->h, c->fps);
        p.constrained_baseline = c->constrained;
        p.constrained_high = c->constrained_high;
        p.cabac = c->cabac;
        p.transform_8x8 = c->t8x8;
        p.max_num_ref_frames = 1U;
        p.log2_max_frame_num_minus4 = 12U;
        p.log2_max_pic_order_cnt_lsb_minus4 = 12U;
        p.deblocking_filter_control_present = true;
        p.vui.present = true;
        p.vui.color_present = true;
        p.vui.color_primaries = c->primaries;
        p.vui.transfer_characteristics = c->transfer;
        p.vui.matrix_coeffs = c->matrix;
        p.vui.full_range = c->full_range;
        p.vui.timing_present = true;
        p.vui.fps_num = c->fps;
        p.vui.fps_den = 1U;

        TEST_ASSERT(venc_bs_write_h264_headers(&p, buf, sizeof(buf), &len) == 0);
        TEST_ASSERT(len >= 20U && len < sizeof(buf));
        TEST_ASSERT(buf[4] == 0x67U);
        assert_no_unescaped_start_codes(buf, len);
        dump_bitstream_file(dump_dir, c->name, buf, len);
    }

    for (size_t i = 0U; i < sizeof(hevc_cases) / sizeof(hevc_cases[0]); i++) {
        const struct hevc_case *c = &hevc_cases[i];
        struct venc_hevc_hdr_params p;
        memset(&p, 0, sizeof(p));
        p.width = c->w;
        p.height = c->h;
        p.profile_idc = 1U;
        p.tier_flag = 0U;
        p.level_idc = venc_hevc_compute_level_idc(c->w, c->h, c->fps);
        p.max_num_reorder_pics = 0U;
        p.max_dec_pic_buffering_minus1 = 1U;
        p.log2_min_luma_coding_block_size_minus3 = 1U;
        p.log2_diff_max_min_luma_coding_block_size = 1U;
        p.log2_min_transform_block_size_minus2 = 1U;
        p.log2_diff_max_min_transform_block_size = 1U;
        p.max_transform_hierarchy_depth_inter = 1U;
        p.max_transform_hierarchy_depth_intra = 0U;
        p.sao_enabled = true;
        p.temporal_mvp_enabled = true;
        p.strong_intra_smoothing_enabled = true;
        p.vui.present = true;
        p.vui.color_present = true;
        p.vui.color_primaries = c->primaries;
        p.vui.transfer_characteristics = c->transfer;
        p.vui.matrix_coeffs = c->matrix;
        p.vui.full_range = c->full_range;
        p.vui.timing_present = true;
        p.vui.fps_num = c->fps;
        p.vui.fps_den = 1U;

        TEST_ASSERT(venc_bs_write_hevc_headers(&p, buf, sizeof(buf), &len) == 0);
        TEST_ASSERT(len >= 40U && len < sizeof(buf));
        TEST_ASSERT(buf[4] == 0x40U && buf[5] == 0x01U);
        assert_no_unescaped_start_codes(buf, len);
        dump_bitstream_file(dump_dir, c->name, buf, len);
    }

    {
        struct venc_h264_hdr_params bad;
        memset(&bad, 0, sizeof(bad));
        bad.width = 1921U;
        bad.height = 1080U;
        bad.profile_idc = VENC_H264_PROFILE_HIGH;
        bad.level_idc = 41U;
        TEST_ASSERT(venc_bs_write_h264_headers(&bad, buf, sizeof(buf), &len) != 0);
        bad.width = 1920U;
        TEST_ASSERT(venc_bs_write_h264_headers(&bad, buf, 4U, &len) != 0);
    }

    {
        struct venc_hevc_hdr_params bad;
        memset(&bad, 0, sizeof(bad));
        bad.width = 0U;
        bad.height = 1080U;
        TEST_ASSERT(venc_bs_write_hevc_headers(&bad, buf, sizeof(buf), &len) != 0);
    }

    printf("[PASS] test_bitstream_headers\n");
}

static uint32_t synth_encoded_bytes(uint32_t qp, bool is_idr, double base_bytes) {
    double scale = pow(2.0, (26.0 - (double)qp) / 6.0);
    double bytes = base_bytes * scale * (is_idr ? 3.0 : 1.0);
    if (bytes < 128.0) {
        bytes = 128.0;
    }
    return (uint32_t)bytes;
}

static void test_rate_control(void) {
    struct venc_rc_config cfg;
    struct venc_rc_state rc;
    uint64_t steady_bits = 0ULL;
    uint32_t idr_cnt = 0U;
    double mean_bps;
    double qp_low_br_sum = 0.0;
    double qp_high_br_sum = 0.0;

    memset(&cfg, 0, sizeof(cfg));
    cfg.mode = VENC_RC_MODE_CBR;
    cfg.width = 1920U;
    cfg.height = 1080U;
    cfg.bitrate_bps = 4000000U;
    cfg.fps = 30U;
    cfg.gop_size = 30U;
    cfg.min_qp = 12U;
    cfg.max_qp = 46U;
    cfg.ip_qp_delta = 2;

    TEST_ASSERT(venc_rc_init(&rc, &cfg) == 0);

    for (uint32_t f = 0U; f < 60U; f++) {
        bool is_idr = false;
        uint32_t qp = venc_rc_select_qp(&rc, &is_idr);
        uint32_t bytes;

        TEST_ASSERT(qp >= cfg.min_qp && qp <= cfg.max_qp);
        TEST_ASSERT(!isnan(rc.cur_qp) && !isinf(rc.cur_qp));
        TEST_ASSERT(is_idr == (f == 0U || f == 30U));
        if (is_idr) {
            idr_cnt++;
        }

        bytes = synth_encoded_bytes(qp, is_idr, 16000.0);
        venc_rc_post_encode(&rc, bytes, qp, is_idr);
        if (f >= 15U) {
            steady_bits += (uint64_t)bytes * 8ULL;
        }
    }

    TEST_ASSERT(idr_cnt == 2U);
    mean_bps = ((double)steady_bits / 45.0) * 30.0;
    TEST_ASSERT(mean_bps > 4000000.0 * 0.75 && mean_bps < 4000000.0 * 1.25);

    venc_rc_set_bitrate(&rc, 1500000U);
    for (uint32_t f = 0U; f < 30U; f++) {
        bool is_idr = false;
        uint32_t qp = venc_rc_select_qp(&rc, &is_idr);
        uint32_t bytes = synth_encoded_bytes(qp, is_idr, 16000.0);
        venc_rc_post_encode(&rc, bytes, qp, is_idr);
        if (f >= 15U) {
            qp_low_br_sum += (double)qp;
        }
    }

    venc_rc_set_bitrate(&rc, 8000000U);
    for (uint32_t f = 0U; f < 30U; f++) {
        bool is_idr = false;
        uint32_t qp = venc_rc_select_qp(&rc, &is_idr);
        uint32_t bytes = synth_encoded_bytes(qp, is_idr, 16000.0);
        venc_rc_post_encode(&rc, bytes, qp, is_idr);
        if (f >= 15U) {
            qp_high_br_sum += (double)qp;
        }
    }
    TEST_ASSERT(qp_low_br_sum > qp_high_br_sum + 30.0);

    venc_rc_force_idr(&rc);
    TEST_ASSERT(venc_rc_is_next_idr(&rc));
    {
        bool is_idr = false;
        uint32_t qp = venc_rc_select_qp(&rc, &is_idr);
        TEST_ASSERT(is_idr);
        venc_rc_post_encode(&rc, 0U, qp, is_idr);
        venc_rc_post_encode(&rc, 10000000U, qp, false);
        TEST_ASSERT(!isnan(rc.cur_qp) && !isinf(rc.cur_qp));
    }

    venc_rc_set_frame_qp_override(&rc, 22U);
    {
        bool is_idr = false;
        uint32_t qp = venc_rc_select_qp(&rc, &is_idr);
        TEST_ASSERT(qp == 22U);
        venc_rc_post_encode(&rc, 8000U, qp, is_idr);
    }

    memset(&cfg, 0, sizeof(cfg));
    cfg.mode = VENC_RC_MODE_CQ;
    cfg.width = 1280U;
    cfg.height = 720U;
    cfg.bitrate_bps = 0U;
    cfg.fps = 0U;
    cfg.gop_size = 15U;
    cfg.min_qp = 12U;
    cfg.max_qp = 48U;
    cfg.fixed_qp_i = 24U;
    cfg.fixed_qp_p = 28U;
    TEST_ASSERT(venc_rc_init(&rc, &cfg) == 0);
    {
        bool idr0 = false;
        bool idr1 = false;
        uint32_t q0 = venc_rc_select_qp(&rc, &idr0);
        venc_rc_post_encode(&rc, 50000U, q0, idr0);
        uint32_t q1 = venc_rc_select_qp(&rc, &idr1);
        TEST_ASSERT(idr0 && !idr1);
        TEST_ASSERT(q0 == 24U && q1 == 28U);
    }

    cfg.min_qp = 40U;
    cfg.max_qp = 20U;
    TEST_ASSERT(venc_rc_init(&rc, &cfg) == 0);
    TEST_ASSERT(rc.cfg.min_qp <= rc.cfg.max_qp);
    {
        bool idr_inv = false;
        uint32_t q_inv = venc_rc_select_qp(&rc, &idr_inv);
        TEST_ASSERT(q_inv >= 8U && q_inv <= 51U);
    }

    memset(&cfg, 0, sizeof(cfg));
    cfg.mode = VENC_RC_MODE_VBR;
    cfg.width = 1920U;
    cfg.height = 1080U;
    cfg.bitrate_bps = 20000000U;
    cfg.fps = 30U;
    cfg.gop_size = 30U;
    cfg.min_qp = 0U;
    cfg.max_qp = 0U;
    TEST_ASSERT(venc_rc_init(&rc, &cfg) == 0);
    TEST_ASSERT(rc.cfg.min_qp == 10U);
    TEST_ASSERT(rc.cfg.max_qp == 48U);

    venc_rc_set_qp_bounds(&rc, 0U, 48U);
    TEST_ASSERT(rc.cfg.min_qp == 8U);
    TEST_ASSERT(rc.cfg.max_qp == 48U);
    TEST_ASSERT(rc.cfg.min_qp <= rc.cfg.max_qp);
    TEST_ASSERT(rc.cur_qp >= 8.0 && rc.cur_qp <= 48.0);

    venc_rc_set_qp_bounds(&rc, 0U, 0U);
    TEST_ASSERT(rc.cfg.min_qp == 8U);
    TEST_ASSERT(rc.cfg.max_qp == 48U);

    venc_rc_set_qp_bounds(&rc, 8U, 30U);
    TEST_ASSERT(rc.cfg.min_qp == 8U && rc.cfg.max_qp == 30U);

    venc_rc_set_qp_bounds(&rc, 0xFFFFFFFFU, 30U);
    TEST_ASSERT(rc.cfg.min_qp == 8U && rc.cfg.max_qp == 30U);

    venc_rc_set_qp_bounds(&rc, 0U, 4U);
    TEST_ASSERT(rc.cfg.min_qp == 8U && rc.cfg.max_qp == 8U);
    TEST_ASSERT(rc.cfg.min_qp <= rc.cfg.max_qp);

    {
        struct venc_rc_config hq_cfg;
        struct venc_rc_state hq;
        bool hq_idr = false;
        uint32_t hq_qp;

        memset(&hq_cfg, 0, sizeof(hq_cfg));
        hq_cfg.mode = VENC_RC_MODE_VBR;
        hq_cfg.width = 2560U;
        hq_cfg.height = 1440U;
        hq_cfg.bitrate_bps = 120000000U;
        hq_cfg.fps = 30U;
        hq_cfg.gop_size = 30U;
        hq_cfg.min_qp = 0U;
        hq_cfg.max_qp = 0U;
        TEST_ASSERT(venc_rc_init(&hq, &hq_cfg) == 0);
        TEST_ASSERT(hq.cfg.min_qp == 10U);
        hq_qp = venc_rc_select_qp(&hq, &hq_idr);
        TEST_ASSERT(hq_qp >= hq.cfg.min_qp && hq_qp < 14U);
    }

    printf("[PASS] test_rate_control (steady CBR mean=%.2f Mbps)\n", mean_bps / 1e6);
}

static struct share_obj make_venc_share_obj(const void *payload, uint32_t len) {
    struct share_obj obj;
    memset(&obj, 0, sizeof(obj));
    obj.id = IPI_VENC_COMMON;
    obj.len = len;
    memcpy(obj.share_buf, payload, len);
    return obj;
}

static void run_single_lifecycle(enum venc_hw_codec codec,
                                 enum venc_hw_backend_type backend,
                                 uint32_t yuv_fmt,
                                 uint32_t pic_w,
                                 uint32_t pic_h) {
    struct mock_env env;
    struct vcu_transport_ops tops;
    struct venc_hw_ops hw_ops;
    struct vcu_service svc;
    static uint8_t shmem[128U * 1024U];
    struct venc_ap_ipi_query_cap qcap;
    struct venc_vcu_ipi_query_cap_ack qack;
    struct venc_ap_ipi_msg_init init_req;
    struct venc_vcu_ipi_msg_init init_ack;
    struct venc_ap_ipi_msg_set_param sp_req;
    struct venc_vcu_ipi_msg_set_param sp_ack;
    struct venc_ap_ipi_msg_enc enc_req;
    struct venc_vcu_ipi_msg_enc enc_ack;
    struct venc_ap_ipi_msg_deinit deinit_req;
    struct venc_vcu_ipi_msg_deinit deinit_ack;
    struct venc_vsi *vsi;
    struct share_obj obj;
    uint32_t val = 0U;
    uint32_t ref0_luma = 0U;
    uint32_t rec0_luma = 0U;
    uint32_t ref1_luma = 0U;
    uint32_t rec1_luma = 0U;

    mock_env_init(&env, (codec == VENC_HW_CODEC_H264) ? VENC_CODEC_H264 : VENC_CODEC_H265);
    tops.ctx = &env;
    tops.send_obj = mock_transport_send;
    tops.get_obj = mock_transport_get;
    hw_ops = make_mock_hw_ops(&env, backend);

    TEST_ASSERT(vcu_service_init_custom(&svc, VCU_MODE_OPEN_ONLY, &tops, &hw_ops,
                                        shmem, sizeof(shmem), 0) == 0);

    memset(&qcap, 0, sizeof(qcap));
    qcap.msg_id = AP_IPIMSG_ENC_QUERY_CAP;
    qcap.ctx_id = 7U;
    qcap.ap_inst_addr = 7U;
    qcap.id = GET_PARAM_VENC_CAP_SUPPORTED_FORMATS;
    obj = make_venc_share_obj(&qcap, (uint32_t)sizeof(qcap));
    TEST_ASSERT(vcu_service_handle_ipi(&svc, &obj) == 0);
    memcpy(&qack, env.tx_last.share_buf, sizeof(qack));
    TEST_ASSERT(qack.msg_id == VCU_IPIMSG_ENC_QUERY_CAP_DONE);
    TEST_ASSERT(qack.status == VENC_IPI_MSG_STATUS_OK);
    TEST_ASSERT(qack.vcu_data_addr == (uint64_t)(uintptr_t)svc.shmem.formats);

    qcap.id = GET_PARAM_VENC_CAP_FRAME_SIZES;
    obj = make_venc_share_obj(&qcap, (uint32_t)sizeof(qcap));
    TEST_ASSERT(vcu_service_handle_ipi(&svc, &obj) == 0);
    memcpy(&qack, env.tx_last.share_buf, sizeof(qack));
    TEST_ASSERT(qack.status == VENC_IPI_MSG_STATUS_OK);
    TEST_ASSERT(qack.vcu_data_addr == (uint64_t)(uintptr_t)svc.shmem.framesizes);

    memset(&init_req, 0, sizeof(init_req));
    init_req.msg_id = AP_IPIMSG_ENC_INIT;
    init_req.ctx_id = 7U;
    init_req.ap_inst_addr = 7U;
    obj = make_venc_share_obj(&init_req, (uint32_t)sizeof(init_req));
    TEST_ASSERT(vcu_service_handle_ipi(&svc, &obj) == 0);
    memcpy(&init_ack, env.tx_last.share_buf, sizeof(init_ack));
    TEST_ASSERT(init_ack.msg_id == VCU_IPIMSG_ENC_INIT_DONE);
    TEST_ASSERT(init_ack.status == VENC_IPI_MSG_STATUS_OK);
    TEST_ASSERT(init_ack.vcu_inst_addr != 0ULL);

    vsi = (struct venc_vsi *)(uintptr_t)init_ack.vcu_inst_addr;
    TEST_ASSERT(vsi->sync_mode == 1U);

    vsi->config.input_fourcc = yuv_fmt;
    vsi->config.bitrate = 4000000U;
    vsi->config.pic_w = pic_w;
    vsi->config.pic_h = pic_h;
    vsi->config.buf_w = (pic_w + 15U) & ~15U;
    vsi->config.buf_h = (pic_h + 15U) & ~15U;
    vsi->config.gop_size = 30U;
    vsi->config.framerate = 30U;
    vsi->config.profile = (codec == VENC_HW_CODEC_H264) ?
                          VCU_V4L2_H264_PROFILE_HIGH : VCU_MTK_HEVC_PROFILE_MAIN;
    vsi->config.level = (codec == VENC_HW_CODEC_H264) ?
                        VCU_V4L2_H264_LEVEL_5_1 : VCU_MTK_HEVC_LEVEL_5_1_MAIN;
    vsi->config.bitratemode = VCU_V4L2_BITRATE_MODE_CBR;
    vsi->config.prependheader = 1U;
    vsi->config.color_desc.color_primaries = 1U;
    vsi->config.color_desc.transform_character = 1U;
    vsi->config.color_desc.matrix_coeffs = 1U;
    vsi->config.color_desc.full_range = 1U;

    memset(&sp_req, 0, sizeof(sp_req));
    sp_req.msg_id = AP_IPIMSG_ENC_SET_PARAM;
    sp_req.ctx_id = 7U;
    sp_req.vcu_inst_addr = init_ack.vcu_inst_addr;
    sp_req.param_id = VENC_SET_PARAM_ENC;
    obj = make_venc_share_obj(&sp_req, (uint32_t)sizeof(sp_req));
    TEST_ASSERT(vcu_service_handle_ipi(&svc, &obj) == 0);
    memcpy(&sp_ack, env.tx_last.share_buf, sizeof(sp_ack));
    TEST_ASSERT(sp_ack.status == VENC_IPI_MSG_STATUS_OK);
    TEST_ASSERT(vsi->sizeimage[0] >= 512U * 1024U);
    TEST_ASSERT(env.active_mva_allocs == 6U);
    TEST_ASSERT(env.active_pa_allocs == (backend == VENC_HW_BACKEND_GCE ? 1U : 0U));

    sp_req.param_id = VENC_SET_PARAM_SEC_MODE;
    sp_req.data_item = 1U;
    sp_req.data[0] = 1U;
    obj = make_venc_share_obj(&sp_req, (uint32_t)sizeof(sp_req));
    TEST_ASSERT(vcu_service_handle_ipi(&svc, &obj) == 0);
    memcpy(&sp_ack, env.tx_last.share_buf, sizeof(sp_ack));
    TEST_ASSERT(sp_ack.status == VENC_IPI_MSG_STATUS_FAIL);

    memset(env.bs_mem, 0, sizeof(env.bs_mem));
    vsi->venc.bs_dma = env.bs_iova;
    vsi->venc.venc_bs_va = 1001ULL;
    memset(&enc_req, 0, sizeof(enc_req));
    enc_req.msg_id = AP_IPIMSG_ENC_ENCODE;
    enc_req.ctx_id = 7U;
    enc_req.vcu_inst_addr = init_ack.vcu_inst_addr;
    enc_req.bs_mode = VENC_BS_MODE_SEQ_HDR;
    enc_req.bs_size = MOCK_BS_BUF_SIZE;
    obj = make_venc_share_obj(&enc_req, (uint32_t)sizeof(enc_req));
    TEST_ASSERT(vcu_service_handle_ipi(&svc, &obj) == 0);
    memcpy(&enc_ack, env.tx_last.share_buf, sizeof(enc_ack));
    TEST_ASSERT(enc_ack.status == VENC_IPI_MSG_STATUS_OK);
    TEST_ASSERT(enc_ack.bs_size >= 20U);
    TEST_ASSERT(vsi->list_free.count == 1);
    TEST_ASSERT(vsi->list_free.bs_size[0] == enc_ack.bs_size);
    assert_no_unescaped_start_codes(env.bs_mem, enc_ack.bs_size);

    mock_reset_capture(&env);
    memset(env.bs_mem, 0, sizeof(env.bs_mem));
    vsi->venc.fb_dma[0] = 0x30000000ULL;
    vsi->venc.fb_dma[1] = 0x30400000ULL;
    vsi->venc.fb_dma[2] = 0x30500000ULL;
    vsi->venc.bs_dma = env.bs_iova;
    vsi->venc.venc_bs_va = 1002ULL;
    vsi->venc.venc_fb_va = 2002ULL;
    enc_req.bs_mode = VENC_BS_MODE_FRAME;
    enc_req.fb_num_planes = (yuv_fmt == VENC_YUV_FORMAT_YV12 || yuv_fmt == VENC_YUV_FORMAT_I420) ? 3U :
                            (yuv_fmt == VENC_YUV_FORMAT_NV12 || yuv_fmt == VENC_YUV_FORMAT_NV21) ? 2U : 1U;
    if (enc_req.fb_num_planes == 3U) {
        enc_req.input_size[0] = vsi->config.buf_w * vsi->config.buf_h;
        enc_req.input_size[1] = (vsi->config.buf_w / 2U) * (vsi->config.buf_h / 2U);
        enc_req.input_size[2] = (vsi->config.buf_w / 2U) * (vsi->config.buf_h / 2U);
    } else if (enc_req.fb_num_planes == 2U) {
        enc_req.input_size[0] = vsi->config.buf_w * vsi->config.buf_h;
        enc_req.input_size[1] = vsi->config.buf_w * (vsi->config.buf_h / 2U);
    } else {
        enc_req.input_size[0] = vsi->config.buf_w * vsi->config.buf_h * 4U;
    }
    enc_req.bs_size = MOCK_BS_BUF_SIZE;
    obj = make_venc_share_obj(&enc_req, (uint32_t)sizeof(enc_req));
    TEST_ASSERT(vcu_service_handle_ipi(&svc, &obj) == 0);
    memcpy(&enc_ack, env.tx_last.share_buf, sizeof(enc_ack));
    TEST_ASSERT(enc_ack.status == VENC_IPI_MSG_STATUS_OK);
    TEST_ASSERT(enc_ack.state == VEN_IPI_MSG_ENC_STATE_FRAME);
    TEST_ASSERT(enc_ack.is_key_frm == 1U);
    TEST_ASSERT(enc_ack.bs_size > env.inject_hw_bytes);
    TEST_ASSERT(env.bs_mem[0] == 0x00U && env.bs_mem[1] == 0x00U &&
                env.bs_mem[2] == 0x00U && env.bs_mem[3] == 0x01U);
    TEST_ASSERT(vsi->list_free.count == 2);
    TEST_ASSERT(vsi->list_free.is_key_frm[1] == 1U);
    TEST_ASSERT(vsi->hw_proc_cnt[0] == 1U);

    if (backend == VENC_HW_BACKEND_MMIO) {
        TEST_ASSERT(env.power_on_cnt == 1U && env.power_off_cnt == 1U);
        TEST_ASSERT(mock_find_reg_write(&env, VENC_REG_SW_RESET, false, &val) && val == 0U);
        TEST_ASSERT(mock_find_reg_write(&env, VENC_REG_SW_RESET, true, &val) && val == 1U);
        TEST_ASSERT(mock_find_reg_write(&env, VENC_REG_HW_MODE_SEL, true, &val));
        TEST_ASSERT((val & VENC_MODE_SEL_RC_ENABLE_BIT) == 0U);
        TEST_ASSERT((val & VENC_MODE_SEL_RCPU_BITS_MASK) == 0U);
        TEST_ASSERT(!mock_find_reg_write(&env, VENC_REG_RCPU_CODE_ADDR, true, NULL));
        TEST_ASSERT(!mock_find_reg_write(&env, VENC_REG_RCPU_INFO_ADDR, true, NULL));
        TEST_ASSERT(!mock_find_reg_write(&env, VENC_REG_RCPU_WORK_ADDR, true, NULL));
        TEST_ASSERT(mock_find_reg_write(&env, VENC_REG_SRC_Y_ADDR, true, &val) && val == (0x30000000U >> 4));
        TEST_ASSERT(mock_find_reg_write(&env, VENC_REG_REF_LUMA_ADDR, true, &ref0_luma));
        TEST_ASSERT(mock_find_reg_write(&env, VENC_REG_REC_LUMA_ADDR, true, &rec0_luma));
        TEST_ASSERT(ref0_luma != rec0_luma);
        TEST_ASSERT(mock_find_reg_write(&env, VENC_REG_CMD_TRIGGER, true, &val) && val == VENC_CMD_ENCODE_FRAME);
        TEST_ASSERT(mock_find_reg_write(&env, VENC_REG_IRQ_ACK, true, &val) && val == VENC_IRQ_STATUS_FRM);
        TEST_ASSERT(mock_find_reg_write(&env, VENC_REG_START, false, &val) && val == 1U);
        TEST_ASSERT(mock_find_reg_write(&env, VENC_REG_START, true, &val) && val == 0U);
        TEST_ASSERT(mock_find_reg_write(&env, VENC_REG_IRQ_EN, true, &val));
        TEST_ASSERT(val == ((codec == VENC_HW_CODEC_H264) ? VENC_IRQ_EN_H264_MMIO : VENC_IRQ_EN_HEVC_MMIO));
        if (codec == VENC_HW_CODEC_HEVC) {
            TEST_ASSERT(mock_find_reg_write(&env, VENC_REG_HEVC_FIXED_QP, true, &val) && val == 1U);
            TEST_ASSERT(mock_find_reg_write(&env, VENC_REG_HW_MODE_SEL, true, &val) &&
                        val == (VENC_MODE_SEL_HEVC_CQP_BASE | VENC_MODE_SEL_FIRST_FRAME_BIT));
        } else {
            TEST_ASSERT(mock_find_reg_write(&env, VENC_REG_HW_MODE_SEL, true, &val) &&
                        val == VENC_MODE_SEL_H264_CQP_BASE);
        }
    } else {
        bool saw_wait = false;
        bool saw_mem_mv_bs = false;
        bool saw_mem_mv_irq = false;
        TEST_ASSERT(env.gce_flush_cnt == 1U);
        TEST_ASSERT(env.last_gce_handle == init_ack.vcu_inst_addr);
        TEST_ASSERT(env.last_gce_flush_order == 0U);
        TEST_ASSERT(mock_find_gce_reg_write(&env.last_gce, VENC_REG_HW_MODE_SEL, true, &val));
        TEST_ASSERT((val & VENC_MODE_SEL_RC_ENABLE_BIT) == 0U);
        TEST_ASSERT((val & VENC_MODE_SEL_RCPU_BITS_MASK) == 0U);
        TEST_ASSERT(!mock_find_gce_reg_write(&env.last_gce, VENC_REG_RCPU_CODE_ADDR, true, NULL));
        TEST_ASSERT(!mock_find_gce_reg_write(&env.last_gce, VENC_REG_RCPU_INFO_ADDR, true, NULL));
        TEST_ASSERT(!mock_find_gce_reg_write(&env.last_gce, VENC_REG_RCPU_WORK_ADDR, true, NULL));
        TEST_ASSERT(mock_find_gce_reg_write(&env.last_gce, VENC_REG_IRQ_EN, true, &val) && val == 0U);
        TEST_ASSERT(mock_find_gce_reg_write(&env.last_gce, VENC_REG_REF_LUMA_ADDR, true, &ref0_luma));
        TEST_ASSERT(mock_find_gce_reg_write(&env.last_gce, VENC_REG_REC_LUMA_ADDR, true, &rec0_luma));
        if (yuv_fmt == VENC_YUV_FORMAT_YV12) {
            TEST_ASSERT(mock_find_gce_reg_write(&env.last_gce, VENC_REG_SRC_U_ADDR, true, &val) &&
                        val == (0x30500000U >> 4));
            TEST_ASSERT(mock_find_gce_reg_write(&env.last_gce, VENC_REG_SRC_V_ADDR, true, &val) &&
                        val == (0x30400000U >> 4));
        }
        if (yuv_fmt == VENC_YUV_FORMAT_32bitRGBA8888) {
            TEST_ASSERT(mock_find_gce_reg_write(&env.last_gce, VENC_REG_ARGB_FMT, true, &val) &&
                        val == 0x80000100U);
            TEST_ASSERT(mock_find_gce_reg_write(&env.last_gce, VENC_REG_ARGB_PITCH, true, &val) &&
                        val == vsi->config.buf_w * 4U);
            TEST_ASSERT(mock_find_gce_reg_write(&env.last_gce, VENC_REG_ARGB_CSC, true, &val) &&
                        val == 0x08U);
        }
        for (uint32_t i = 0U; i < env.last_gce.cmd_cnt; i++) {
            if (env.last_gce.cmd[i] == (uint8_t)GCE_CMD_WAIT_EVENT &&
                env.last_gce.addr[i] == 0ULL &&
                env.last_gce.data[i] == (uint64_t)GCE_EVENT_VENC_EOF &&
                env.last_gce.mask[i] == 0U) {
                saw_wait = true;
            }
            if (env.last_gce.cmd[i] == (uint8_t)GCE_CMD_MEM_MV &&
                env.last_gce.addr[i] == (uint64_t)(MTK_VENC_HW_BASE_PHYS + VENC_REG_BS_BYTE_CNT)) {
                saw_mem_mv_bs = true;
            }
            if (env.last_gce.cmd[i] == (uint8_t)GCE_CMD_MEM_MV &&
                env.last_gce.addr[i] == (uint64_t)(MTK_VENC_HW_BASE_PHYS + VENC_REG_IRQ_STATUS)) {
                saw_mem_mv_irq = true;
            }
        }
        TEST_ASSERT(saw_wait && saw_mem_mv_bs && saw_mem_mv_irq);
    }

    mock_reset_capture(&env);
    vsi->venc.venc_bs_va = 1003ULL;
    vsi->venc.venc_fb_va = 2003ULL;
    obj = make_venc_share_obj(&enc_req, (uint32_t)sizeof(enc_req));
    TEST_ASSERT(vcu_service_handle_ipi(&svc, &obj) == 0);
    memcpy(&enc_ack, env.tx_last.share_buf, sizeof(enc_ack));
    TEST_ASSERT(enc_ack.status == VENC_IPI_MSG_STATUS_OK);
    TEST_ASSERT(enc_ack.is_key_frm == 0U);
    TEST_ASSERT(enc_ack.bs_size == env.inject_hw_bytes);

    if (backend == VENC_HW_BACKEND_MMIO) {
        TEST_ASSERT(mock_find_reg_write(&env, VENC_REG_REF_LUMA_ADDR, true, &ref1_luma));
        TEST_ASSERT(mock_find_reg_write(&env, VENC_REG_REC_LUMA_ADDR, true, &rec1_luma));
        TEST_ASSERT(mock_find_reg_write(&env, VENC_REG_FRM_NUM, true, &val) && val == 1U);
        if (codec == VENC_HW_CODEC_HEVC) {
            TEST_ASSERT(mock_find_reg_write(&env, VENC_REG_HW_MODE_SEL, true, &val) &&
                        val == VENC_MODE_SEL_HEVC_CQP_BASE);
        }
    } else {
        TEST_ASSERT(mock_find_gce_reg_write(&env.last_gce, VENC_REG_REF_LUMA_ADDR, true, &ref1_luma));
        TEST_ASSERT(mock_find_gce_reg_write(&env.last_gce, VENC_REG_REC_LUMA_ADDR, true, &rec1_luma));
    }
    TEST_ASSERT(ref1_luma == rec0_luma);
    TEST_ASSERT(rec1_luma == ref0_luma);

    sp_req.param_id = VENC_SET_PARAM_FORCE_INTRA;
    sp_req.data_item = 0U;
    obj = make_venc_share_obj(&sp_req, (uint32_t)sizeof(sp_req));
    TEST_ASSERT(vcu_service_handle_ipi(&svc, &obj) == 0);
    memcpy(&sp_ack, env.tx_last.share_buf, sizeof(sp_ack));
    TEST_ASSERT(sp_ack.status == VENC_IPI_MSG_STATUS_OK);

    if (backend == VENC_HW_BACKEND_MMIO) {
        env.inject_irq_status = VENC_IRQ_STATUS_FRM | VENC_IRQ_STATUS_DRAM;
    } else {
        env.inject_irq_status = VENC_IRQ_STATUS_FRM | VENC_IRQ_STATUS_DRAM;
    }
    obj = make_venc_share_obj(&enc_req, (uint32_t)sizeof(enc_req));
    TEST_ASSERT(vcu_service_handle_ipi(&svc, &obj) == 0);
    memcpy(&enc_ack, env.tx_last.share_buf, sizeof(enc_ack));
    TEST_ASSERT(enc_ack.status == VENC_IPI_MSG_STATUS_OK);
    TEST_ASSERT(enc_ack.is_key_frm == 1U);
    TEST_ASSERT(enc_ack.state == VEN_IPI_MSG_ENC_STATE_PART);

    enc_req.bs_mode = VENC_BS_MODE_FRAME_FINAL;
    vsi->venc.venc_bs_va = 1099ULL;
    vsi->venc.venc_fb_va = 2099ULL;
    obj = make_venc_share_obj(&enc_req, (uint32_t)sizeof(enc_req));
    TEST_ASSERT(vcu_service_handle_ipi(&svc, &obj) == 0);
    memcpy(&enc_ack, env.tx_last.share_buf, sizeof(enc_ack));
    TEST_ASSERT(enc_ack.status == VENC_IPI_MSG_STATUS_OK);
    TEST_ASSERT(enc_ack.bs_size == 0U);
    TEST_ASSERT(vsi->list_free.count == 5);
    TEST_ASSERT(vsi->list_free.venc_bs_va_list[4] == 1099ULL);
    TEST_ASSERT(vsi->list_free.venc_fb_va_list[4] == 2099ULL);
    TEST_ASSERT(vsi->list_free.is_last_slice[4] == 1);

    enc_req.bs_mode = VENC_BS_MODE_THREAD_EXIT;
    obj = make_venc_share_obj(&enc_req, (uint32_t)sizeof(enc_req));
    TEST_ASSERT(vcu_service_handle_ipi(&svc, &obj) == 0);
    memcpy(&enc_ack, env.tx_last.share_buf, sizeof(enc_ack));
    TEST_ASSERT(enc_ack.status == VENC_IPI_MSG_STATUS_OK);

    memset(&deinit_req, 0, sizeof(deinit_req));
    deinit_req.msg_id = AP_IPIMSG_ENC_DEINIT;
    deinit_req.ctx_id = 7U;
    deinit_req.vcu_inst_addr = init_ack.vcu_inst_addr;
    obj = make_venc_share_obj(&deinit_req, (uint32_t)sizeof(deinit_req));
    TEST_ASSERT(vcu_service_handle_ipi(&svc, &obj) == 0);
    memcpy(&deinit_ack, env.tx_last.share_buf, sizeof(deinit_ack));
    TEST_ASSERT(deinit_ack.msg_id == VCU_IPIMSG_ENC_DEINIT_DONE);
    TEST_ASSERT(deinit_ack.status == VENC_IPI_MSG_STATUS_OK);
    TEST_ASSERT(env.active_mva_allocs == 0U);
    TEST_ASSERT(env.active_pa_allocs == 0U);

    vcu_service_deinit(&svc);
    mock_env_destroy(&env);
}

static void test_venc_lifecycle_all(void) {
    run_single_lifecycle(VENC_HW_CODEC_H264, VENC_HW_BACKEND_MMIO, VENC_YUV_FORMAT_NV12, 1920U, 1080U);
    run_single_lifecycle(VENC_HW_CODEC_HEVC, VENC_HW_BACKEND_MMIO, VENC_YUV_FORMAT_NV21, 1920U, 1080U);
    run_single_lifecycle(VENC_HW_CODEC_H264, VENC_HW_BACKEND_GCE, VENC_YUV_FORMAT_YV12, 1280U, 720U);
    run_single_lifecycle(VENC_HW_CODEC_HEVC, VENC_HW_BACKEND_GCE, VENC_YUV_FORMAT_32bitRGBA8888, 1080U, 1080U);
    run_single_lifecycle(VENC_HW_CODEC_H264, VENC_HW_BACKEND_MMIO, VENC_YUV_FORMAT_I420, 640U, 480U);
    printf("[PASS] test_venc_lifecycle_all (H264+HEVC, MMIO+GCE, NV12/NV21/YV12/I420/RGBA)\n");
}

static volatile sig_atomic_t g_test_stop = 0;

static void test_sigterm_handler(int sig) {
    (void)sig;
    g_test_stop = 1;
    vcu_service_notify_stop();
}

struct daemon_runner_arg {
    struct vcu_service *svc;
    int rc;
};

static void *daemon_runner_thread(void *arg) {
    struct daemon_runner_arg *r = (struct daemon_runner_arg *)arg;
    r->rc = vcu_service_run_loop(r->svc, &g_test_stop);
    return NULL;
}

static void test_daemon_dispatch_and_fuzz(void) {
    struct mock_env env;
    struct vcu_transport_ops tops;
    struct venc_hw_ops hw_ops;
    struct vcu_service svc;
    static uint8_t shmem[128U * 1024U];
    struct daemon_runner_arg runner;
    pthread_t thr;
    struct sigaction sa;
    struct sigaction old_sa;
    uint64_t inst_addrs[VCU_MAX_VENC_INSTANCES];
    uint32_t seed = 0x13579BDFU;

    mock_env_init(&env, VENC_CODEC_H264);
    tops.ctx = &env;
    tops.send_obj = mock_transport_send;
    tops.get_obj = mock_transport_get;
    hw_ops = make_mock_hw_ops(&env, VENC_HW_BACKEND_MMIO);

    TEST_ASSERT(vcu_service_init_custom(&svc, VCU_MODE_OPEN_ONLY, &tops, &hw_ops,
                                        shmem, sizeof(shmem), 0) == 0);

    g_test_stop = 0;
    memset(&sa, 0, sizeof(sa));
    sa.sa_handler = test_sigterm_handler;
    sigemptyset(&sa.sa_mask);
    TEST_ASSERT(sigaction(SIGTERM, &sa, &old_sa) == 0);

    runner.svc = &svc;
    runner.rc = -1;
    TEST_ASSERT(pthread_create(&thr, NULL, daemon_runner_thread, &runner) == 0);

    pthread_mutex_lock(&env.lock);
    while (env.init_alive_cnt == 0U) {
        pthread_cond_wait(&env.tx_cond, &env.lock);
    }
    pthread_mutex_unlock(&env.lock);
    TEST_ASSERT(strcmp(env.last_fw_ver, VCU_FW_VERSION_STR) == 0);

    for (uint32_t i = 0U; i < VCU_MAX_VENC_INSTANCES; i++) {
        struct venc_ap_ipi_msg_init req;
        struct venc_vcu_ipi_msg_init ack;
        struct share_obj obj;
        struct share_obj reply;

        memset(&req, 0, sizeof(req));
        req.msg_id = AP_IPIMSG_ENC_INIT;
        req.ctx_id = i + 1U;
        req.ap_inst_addr = i + 1U;
        obj = make_venc_share_obj(&req, (uint32_t)sizeof(req));
        mock_push_rx(&env, &obj);
        reply = mock_wait_tx(&env);
        memcpy(&ack, reply.share_buf, sizeof(ack));
        TEST_ASSERT(ack.status == VENC_IPI_MSG_STATUS_OK);
        TEST_ASSERT(ack.vcu_inst_addr != 0ULL);
        inst_addrs[i] = ack.vcu_inst_addr;
    }

    {
        struct venc_ap_ipi_msg_init req;
        struct venc_vcu_ipi_msg_init ack;
        struct share_obj obj;
        struct share_obj reply;

        memset(&req, 0, sizeof(req));
        req.msg_id = AP_IPIMSG_ENC_INIT;
        req.ctx_id = 99U;
        req.ap_inst_addr = 99U;
        obj = make_venc_share_obj(&req, (uint32_t)sizeof(req));
        mock_push_rx(&env, &obj);
        reply = mock_wait_tx(&env);
        memcpy(&ack, reply.share_buf, sizeof(ack));
        TEST_ASSERT(ack.status == VENC_IPI_MSG_STATUS_FAIL);
    }

    for (uint32_t i = 0U; i < VCU_MAX_VENC_INSTANCES; i++) {
        struct venc_ap_ipi_msg_deinit req;
        struct venc_vcu_ipi_msg_deinit ack;
        struct share_obj obj;
        struct share_obj reply;

        memset(&req, 0, sizeof(req));
        req.msg_id = AP_IPIMSG_ENC_DEINIT;
        req.ctx_id = i + 1U;
        req.vcu_inst_addr = inst_addrs[i];
        obj = make_venc_share_obj(&req, (uint32_t)sizeof(req));
        mock_push_rx(&env, &obj);
        reply = mock_wait_tx(&env);
        memcpy(&ack, reply.share_buf, sizeof(ack));
        TEST_ASSERT(ack.status == VENC_IPI_MSG_STATUS_OK);
    }

    {
        struct share_obj bad;
        memset(&bad, 0, sizeof(bad));
        bad.id = IPI_VDEC_COMMON;
        bad.len = 16U;
        TEST_ASSERT(vcu_service_handle_ipi(&svc, &bad) == -EOPNOTSUPP);

        bad.id = IPI_VENC_COMMON;
        bad.len = 0U;
        TEST_ASSERT(vcu_service_handle_ipi(&svc, &bad) == -EINVAL);

        bad.len = 3U;
        TEST_ASSERT(vcu_service_handle_ipi(&svc, &bad) == -EINVAL);

        bad.len = SHARE_BUF_SIZE + 1U;
        TEST_ASSERT(vcu_service_handle_ipi(&svc, &bad) == -EINVAL);

        bad.len = 0xFFFFFFFFU;
        TEST_ASSERT(vcu_service_handle_ipi(&svc, &bad) == -EINVAL);

        bad.id = -1;
        bad.len = 16U;
        TEST_ASSERT(vcu_service_handle_ipi(&svc, &bad) == -EINVAL);

        bad.id = IPI_VENC_COMMON;
        bad.len = 32U;
        uint32_t bogus = 0xDEADBEEFU;
        memcpy(bad.share_buf, &bogus, sizeof(bogus));
        TEST_ASSERT(vcu_service_handle_ipi(&svc, &bad) == -EINVAL);

        for (uint32_t f = 0U; f < 500U; f++) {
            struct share_obj fuzzed;
            seed = seed * 1664525U + 1013904223U;
            fuzzed.id = (int32_t)(seed % 6U) - 1;
            seed = seed * 1664525U + 1013904223U;
            fuzzed.len = seed % 80U;
            for (uint32_t b = 0U; b < SHARE_BUF_SIZE; b++) {
                seed = seed * 1664525U + 1013904223U;
                fuzzed.share_buf[b] = (uint8_t)(seed >> 24);
            }
            if ((f & 3U) == 0U) {
                static const uint32_t ids[5] = {
                    AP_IPIMSG_ENC_INIT,
                    AP_IPIMSG_ENC_SET_PARAM,
                    AP_IPIMSG_ENC_ENCODE,
                    AP_IPIMSG_ENC_DEINIT,
                    AP_IPIMSG_ENC_QUERY_CAP
                };
                uint32_t mid = ids[f % 5U];
                fuzzed.id = IPI_VENC_COMMON;
                fuzzed.len = SHARE_BUF_SIZE;
                memcpy(fuzzed.share_buf, &mid, sizeof(mid));
            }
            (void)vcu_service_handle_ipi(&svc, &fuzzed);
        }
    }

    TEST_ASSERT(raise(SIGTERM) == 0);
    TEST_ASSERT(pthread_join(thr, NULL) == 0);
    TEST_ASSERT(sigaction(SIGTERM, &old_sa, NULL) == 0);
    TEST_ASSERT(runner.rc == 0);
    TEST_ASSERT(env.init_alive_cnt == 1U);
    TEST_ASSERT(env.init_dead_cnt == 1U);

    vcu_service_deinit(&svc);
    TEST_ASSERT(env.active_mva_allocs == 0U);
    TEST_ASSERT(env.active_pa_allocs == 0U);
    mock_env_destroy(&env);

    printf("[PASS] test_daemon_dispatch_and_fuzz (10 concurrent + 500 fuzz + SIGTERM)\n");
}

static bool mock_find_reg_order(const struct mock_env *env, uint32_t off_first, uint32_t val_first,
                                uint32_t off_second, uint32_t val_second) {
    int first_idx = -1;
    int second_idx = -1;
    for (uint32_t i = 0U; i < env->write_cnt; i++) {
        if (first_idx < 0 && env->writes[i].offset == off_first && env->writes[i].value == val_first) {
            first_idx = (int)i;
        }
        if (env->writes[i].offset == off_second && env->writes[i].value == val_second) {
            second_idx = (int)i;
        }
    }
    return first_idx >= 0 && second_idx > first_idx;
}

static void test_regression_gce_and_instances(void) {
    struct mock_env env;
    struct vcu_transport_ops tops;
    struct venc_hw_ops hw_ops;
    struct vcu_service svc;
    static uint8_t shmem[128U * 1024U];
    struct venc_ap_ipi_msg_init init_req;
    struct venc_vcu_ipi_msg_init ack0;
    struct venc_vcu_ipi_msg_init ack1;
    struct venc_ap_ipi_msg_set_param sp_req;
    struct venc_ap_ipi_msg_enc enc_req;
    struct venc_vcu_ipi_msg_enc enc_ack;
    struct venc_vsi *vsi0;
    struct venc_vsi *vsi1;
    struct share_obj obj;
    uint64_t h0;
    uint64_t h1;

    mock_env_init(&env, VENC_CODEC_H264);
    tops.ctx = &env;
    tops.send_obj = mock_transport_send;
    tops.get_obj = mock_transport_get;
    hw_ops = make_mock_hw_ops(&env, VENC_HW_BACKEND_GCE);
    TEST_ASSERT(vcu_service_init_custom(&svc, VCU_MODE_OPEN_ONLY, &tops, &hw_ops,
                                        shmem, sizeof(shmem), 0) == 0);

    memset(&init_req, 0, sizeof(init_req));
    init_req.msg_id = AP_IPIMSG_ENC_INIT;
    init_req.ctx_id = 11U;
    init_req.ap_inst_addr = 11U;
    obj = make_venc_share_obj(&init_req, (uint32_t)sizeof(init_req));
    TEST_ASSERT(vcu_service_handle_ipi(&svc, &obj) == 0);
    memcpy(&ack0, env.tx_last.share_buf, sizeof(ack0));
    TEST_ASSERT(ack0.status == VENC_IPI_MSG_STATUS_OK);

    init_req.ctx_id = 12U;
    init_req.ap_inst_addr = 12U;
    obj = make_venc_share_obj(&init_req, (uint32_t)sizeof(init_req));
    TEST_ASSERT(vcu_service_handle_ipi(&svc, &obj) == 0);
    memcpy(&ack1, env.tx_last.share_buf, sizeof(ack1));
    TEST_ASSERT(ack1.status == VENC_IPI_MSG_STATUS_OK);
    TEST_ASSERT(ack0.vcu_inst_addr != ack1.vcu_inst_addr);

    vsi0 = (struct venc_vsi *)(uintptr_t)ack0.vcu_inst_addr;
    vsi1 = (struct venc_vsi *)(uintptr_t)ack1.vcu_inst_addr;

    for (int s = 0; s < 2; s++) {
        struct venc_vsi *v = (s == 0) ? vsi0 : vsi1;
        v->config.input_fourcc = VENC_YUV_FORMAT_NV12;
        v->config.bitrate = 2000000U;
        v->config.pic_w = 640U;
        v->config.pic_h = 480U;
        v->config.buf_w = 640U;
        v->config.buf_h = 480U;
        v->config.gop_size = 30U;
        v->config.framerate = 30U;
        v->config.profile = VCU_V4L2_H264_PROFILE_HIGH;
        v->config.level = VCU_V4L2_H264_LEVEL_5_1;
        v->config.bitratemode = VCU_V4L2_BITRATE_MODE_CBR;
        memset(&sp_req, 0, sizeof(sp_req));
        sp_req.msg_id = AP_IPIMSG_ENC_SET_PARAM;
        sp_req.ctx_id = (s == 0) ? 11U : 12U;
        sp_req.vcu_inst_addr = (s == 0) ? ack0.vcu_inst_addr : ack1.vcu_inst_addr;
        sp_req.param_id = VENC_SET_PARAM_ENC;
        obj = make_venc_share_obj(&sp_req, (uint32_t)sizeof(sp_req));
        TEST_ASSERT(vcu_service_handle_ipi(&svc, &obj) == 0);
    }

    memset(&enc_req, 0, sizeof(enc_req));
    enc_req.msg_id = AP_IPIMSG_ENC_ENCODE;
    enc_req.bs_mode = VENC_BS_MODE_FRAME;
    enc_req.fb_num_planes = 2U;
    enc_req.input_size[0] = 640U * 480U;
    enc_req.input_size[1] = 640U * 240U;
    enc_req.bs_size = 8192U;

    vsi0->venc.fb_dma[0] = 0x30000000ULL;
    vsi0->venc.fb_dma[1] = 0x30100000ULL;
    vsi0->venc.bs_dma = env.bs_iova;
    enc_req.ctx_id = 11U;
    enc_req.vcu_inst_addr = ack0.vcu_inst_addr;
    obj = make_venc_share_obj(&enc_req, (uint32_t)sizeof(enc_req));
    TEST_ASSERT(vcu_service_handle_ipi(&svc, &obj) == 0);
    h0 = env.last_gce_handle;
    TEST_ASSERT(h0 == ack0.vcu_inst_addr);
    TEST_ASSERT(env.last_gce_flush_order == 0U);

    vsi1->venc.fb_dma[0] = 0x31000000ULL;
    vsi1->venc.fb_dma[1] = 0x31100000ULL;
    vsi1->venc.bs_dma = env.bs_iova;
    enc_req.ctx_id = 12U;
    enc_req.vcu_inst_addr = ack1.vcu_inst_addr;
    obj = make_venc_share_obj(&enc_req, (uint32_t)sizeof(enc_req));
    TEST_ASSERT(vcu_service_handle_ipi(&svc, &obj) == 0);
    h1 = env.last_gce_handle;
    TEST_ASSERT(h1 == ack1.vcu_inst_addr);
    TEST_ASSERT(h0 != h1);
    TEST_ASSERT(env.last_gce_flush_order == 0U);

    env.inject_hw_bytes = 8192U;
    env.inject_irq_status = VENC_IRQ_STATUS_FRM;
    enc_req.ctx_id = 11U;
    enc_req.vcu_inst_addr = ack0.vcu_inst_addr;
    obj = make_venc_share_obj(&enc_req, (uint32_t)sizeof(enc_req));
    TEST_ASSERT(vcu_service_handle_ipi(&svc, &obj) == 0);
    memcpy(&enc_ack, env.tx_last.share_buf, sizeof(enc_ack));
    TEST_ASSERT(env.last_gce_handle == h0);
    TEST_ASSERT(env.last_gce_flush_order == 1U);
    TEST_ASSERT(enc_ack.status == VENC_IPI_MSG_STATUS_OK);
    TEST_ASSERT(enc_ack.state == VEN_IPI_MSG_ENC_STATE_PART);

    vcu_service_deinit(&svc);
    TEST_ASSERT(env.active_mva_allocs == 0U);
    TEST_ASSERT(env.active_pa_allocs == 0U);
    mock_env_destroy(&env);
    printf("[PASS] test_regression_gce_and_instances\n");
}

static void test_regression_hw_validation_and_regs(void) {
    struct mock_env env;
    struct venc_hw_ops hw_ops;
    struct venc_mt6789_enc enc_h264;
    struct venc_mt6789_enc enc_hevc;
    struct venc_vcu_config cfg;
    struct venc_frame_io io;
    struct venc_frame_result res;
    uint32_t val = 0U;
    uint32_t i420_fmt = 0U;
    uint32_t yv12_fmt = 0U;

    mock_env_init(&env, VENC_CODEC_H264);
    hw_ops = make_mock_hw_ops(&env, VENC_HW_BACKEND_MMIO);

    TEST_ASSERT(venc_mt6789_init(&enc_h264, &hw_ops, VENC_HW_CODEC_H264, 1ULL, 1U) == 0);
    memset(&cfg, 0, sizeof(cfg));
    cfg.input_fourcc = VENC_YUV_FORMAT_NV12;
    cfg.pic_w = 1920U;
    cfg.pic_h = 1080U;
    cfg.buf_w = 1928U;
    cfg.buf_h = 1088U;
    cfg.framerate = 30U;
    cfg.gop_size = 30U;
    cfg.bitrate = 4000000U;
    TEST_ASSERT(venc_mt6789_configure(&enc_h264, &cfg, NULL) == -EINVAL);

    cfg.pic_w = 1056U;
    cfg.pic_h = 720U;
    cfg.buf_w = 1072U;
    cfg.buf_h = 720U;
    cfg.input_fourcc = VENC_YUV_FORMAT_I420;
    cfg.profile = VCU_V4L2_H264_PROFILE_MAIN;
    cfg.level = VCU_V4L2_H264_LEVEL_5_1;
    TEST_ASSERT(venc_mt6789_configure(&enc_h264, &cfg, NULL) == 0);

    memset(&io, 0, sizeof(io));
    io.num_planes = 3U;
    io.src_dma[0] = 0x30000000ULL;
    io.src_dma[1] = 0x30200000ULL;
    io.src_dma[2] = 0x30300000ULL;
    io.src_size[0] = cfg.buf_w * cfg.buf_h;
    io.src_size[1] = (cfg.buf_w / 2U) * (cfg.buf_h / 2U);
    io.src_size[2] = (cfg.buf_w / 2U) * (cfg.buf_h / 2U);
    io.bs_dma = env.bs_iova;
    io.bs_capacity = MOCK_BS_BUF_SIZE;

    mock_reset_capture(&env);
    TEST_ASSERT(venc_mt6789_encode_frame(&enc_h264, &io, &res) == 0);
    TEST_ASSERT(mock_find_reg_write(&env, VENC_REG_SRC_FMT, true, &i420_fmt));
    TEST_ASSERT(((i420_fmt >> 20) & 0x1FFU) == 67U);
    TEST_ASSERT(mock_find_reg_write(&env, VENC_REG_FRM_TYPE, true, &val));
    TEST_ASSERT(val == 0x0332b406U);
    TEST_ASSERT(mock_find_reg_order(&env, VENC_REG_START, 1U, VENC_REG_CMD_TRIGGER, VENC_CMD_ENCODE_FRAME));

    cfg.input_fourcc = VENC_YUV_FORMAT_YV12;
    TEST_ASSERT(venc_mt6789_configure(&enc_h264, &cfg, NULL) == 0);
    mock_reset_capture(&env);
    TEST_ASSERT(venc_mt6789_encode_frame(&enc_h264, &io, &res) == 0);
    TEST_ASSERT(mock_find_reg_write(&env, VENC_REG_SRC_FMT, true, &yv12_fmt));
    TEST_ASSERT(i420_fmt == yv12_fmt);

    cfg.input_fourcc = VENC_YUV_FORMAT_32bitRGBA8888;
    cfg.pic_w = 640U;
    cfg.pic_h = 480U;
    cfg.buf_w = 640U;
    cfg.buf_h = 480U;
    TEST_ASSERT(venc_mt6789_configure(&enc_h264, &cfg, NULL) == 0);
    io.num_planes = 1U;
    io.src_size[0] = 640U * 480U * 4U;
    mock_reset_capture(&env);
    TEST_ASSERT(venc_mt6789_encode_frame(&enc_h264, &io, &res) == 0);
    TEST_ASSERT(mock_find_reg_write(&env, VENC_REG_ARGB_FMT, true, &val) && val == 0x80000100U);

    cfg.input_fourcc = VENC_YUV_FORMAT_NV12;
    TEST_ASSERT(venc_mt6789_configure(&enc_h264, &cfg, NULL) == 0);
    io.num_planes = 2U;
    io.src_size[0] = 640U * 480U;
    io.src_size[1] = 640U * 240U;
    mock_reset_capture(&env);
    TEST_ASSERT(venc_mt6789_encode_frame(&enc_h264, &io, &res) == 0);
    TEST_ASSERT(mock_find_reg_write(&env, VENC_REG_ARGB_FMT, true, &val) && val == 0U);
    TEST_ASSERT(mock_find_reg_write(&env, VENC_REG_ARGB_PITCH, true, &val) && val == 0U);
    TEST_ASSERT(mock_find_reg_write(&env, VENC_REG_ARGB_CSC, true, &val) && val == 0U);
    TEST_ASSERT(mock_find_reg_write(&env, VENC_REG_CROP_EN, true, &val) && val == 0U);
    TEST_ASSERT(mock_find_reg_write(&env, VENC_REG_CROP_DIM, true, &val) && val == 0U);
    TEST_ASSERT(mock_find_reg_write(&env, VENC_REG_HEVC_FIXED_QP, true, &val) && val == 0U);
    TEST_ASSERT(mock_find_reg_write(&env, VENC_REG_SRC_FMT, true, &val));
    TEST_ASSERT(((val >> 20) & 0x1FFU) == ((val >> 11) & 0x1FFU));

    memset(&res, 0xA5, sizeof(res));
    io.src_dma[0] = 0x30000008ULL;
    TEST_ASSERT(venc_mt6789_encode_frame(&enc_h264, &io, &res) == -EINVAL);
    TEST_ASSERT(res.bs_bytes == 0U && !res.timed_out && !res.is_key_frame);

    io.src_dma[0] = 0x30000000ULL;
    io.src_offset[0] = 4U;
    TEST_ASSERT(venc_mt6789_encode_frame(&enc_h264, &io, &res) == -EINVAL);
    io.src_offset[0] = 0U;

    io.bs_dma = env.bs_iova + 8ULL;
    TEST_ASSERT(venc_mt6789_encode_frame(&enc_h264, &io, &res) == -EINVAL);
    io.bs_dma = env.bs_iova;

    io.src_size[1] = 640U * 240U - 1U;
    TEST_ASSERT(venc_mt6789_encode_frame(&enc_h264, &io, &res) == -EINVAL);
    io.src_size[1] = 640U * 240U;

    venc_rc_set_frame_qp_override(&enc_h264.rc, 21U);
    env.inject_irq_status = VENC_IRQ_STATUS_PAUSE;
    {
        uint32_t fn_before = enc_h264.frame_num;
        uint32_t par_before = enc_h264.ref_parity;
        TEST_ASSERT(venc_mt6789_encode_frame(&enc_h264, &io, &res) == -EIO);
        TEST_ASSERT(enc_h264.frame_num == fn_before);
        TEST_ASSERT(enc_h264.ref_parity == par_before);
        TEST_ASSERT(enc_h264.rc.frame_qp_override_pending);
    }
    env.inject_irq_status = VENC_IRQ_STATUS_FRM;
    TEST_ASSERT(venc_mt6789_encode_frame(&enc_h264, &io, &res) == 0);
    TEST_ASSERT(res.used_qp == 21U);
    TEST_ASSERT(!enc_h264.rc.frame_qp_override_pending);

    enc_h264.frame_num = 0xFFFFU;
    enc_h264.poc = 0xFFFFU;
    enc_h264.rc.frames_since_idr = 1U;
    enc_h264.rc.cfg.gop_size = 0U;
    TEST_ASSERT(venc_mt6789_encode_frame(&enc_h264, &io, &res) == 0);
    TEST_ASSERT(enc_h264.frame_num == 0U);
    TEST_ASSERT(enc_h264.poc == 0U);

    cfg.profile = VCU_V4L2_H264_PROFILE_CONSTRAINED_HIGH;
    cfg.prependheader = 1U;
    TEST_ASSERT(venc_mt6789_configure(&enc_h264, &cfg, NULL) == 0);
    {
        uint32_t hdr_bytes = 0U;
        memset(env.bs_mem, 0, sizeof(env.bs_mem));
        TEST_ASSERT(venc_mt6789_encode_header(&enc_h264, env.bs_iova, MOCK_BS_BUF_SIZE, &hdr_bytes) == 0);
        TEST_ASSERT(hdr_bytes >= 16U);
        TEST_ASSERT(env.bs_mem[4] == 0x67U);
        TEST_ASSERT(env.bs_mem[5] == 100U);
        TEST_ASSERT(env.bs_mem[6] == 0x0CU);
    }
    mock_reset_capture(&env);
    TEST_ASSERT(venc_mt6789_encode_frame(&enc_h264, &io, &res) == 0);
    TEST_ASSERT(mock_find_reg_write(&env, VENC_REG_ENC_INFO_3, true, &val) && val == 0x924f8000U);

    cfg.profile = VCU_V4L2_H264_PROFILE_BASELINE;
    TEST_ASSERT(venc_mt6789_configure(&enc_h264, &cfg, NULL) == 0);
    mock_reset_capture(&env);
    TEST_ASSERT(venc_mt6789_encode_frame(&enc_h264, &io, &res) == 0);
    TEST_ASSERT(mock_find_reg_write(&env, VENC_REG_ENC_INFO_3, true, &val) && val == 0x0c4f8000U);

    cfg.profile = VCU_V4L2_H264_PROFILE_MAIN;
    TEST_ASSERT(venc_mt6789_configure(&enc_h264, &cfg, NULL) == 0);
    mock_reset_capture(&env);
    TEST_ASSERT(venc_mt6789_encode_frame(&enc_h264, &io, &res) == 0);
    TEST_ASSERT(mock_find_reg_write(&env, VENC_REG_ENC_INFO_3, true, &val) && val == 0x0c4f8000U);

    {
        struct venc_hw_ops no_map_ops = hw_ops;
        struct venc_mt6789_enc enc_nomap;
        uint32_t hdr_bytes = 123U;
        no_map_ops.map_io_iova = NULL;
        TEST_ASSERT(venc_mt6789_init(&enc_nomap, &no_map_ops, VENC_HW_CODEC_H264, 2ULL, 2U) == 0);
        TEST_ASSERT(venc_mt6789_configure(&enc_nomap, &cfg, NULL) == 0);
        TEST_ASSERT(venc_mt6789_encode_header(&enc_nomap, env.bs_iova, MOCK_BS_BUF_SIZE, &hdr_bytes) == -EINVAL);
        TEST_ASSERT(venc_mt6789_encode_frame(&enc_nomap, &io, &res) == -EINVAL);
        venc_mt6789_deinit(&enc_nomap);
    }

    TEST_ASSERT(venc_mt6789_init(&enc_hevc, &hw_ops, VENC_HW_CODEC_HEVC, 3ULL, 3U) == 0);
    memset(&cfg, 0, sizeof(cfg));
    cfg.input_fourcc = VENC_YUV_FORMAT_NV12;
    cfg.pic_w = 1920U;
    cfg.pic_h = 1080U;
    cfg.buf_w = 1920U;
    cfg.buf_h = 1088U;
    cfg.framerate = 30U;
    cfg.gop_size = 30U;
    cfg.bitrate = 4000000U;
    cfg.profile = VCU_MTK_HEVC_PROFILE_MAIN_10;
    TEST_ASSERT(venc_mt6789_configure(&enc_hevc, &cfg, NULL) == -EOPNOTSUPP);

    cfg.profile = VCU_MTK_HEVC_PROFILE_MAIN_STILL;
    cfg.level = VCU_MTK_HEVC_LEVEL_6_2_MAIN;
    TEST_ASSERT(venc_mt6789_configure(&enc_hevc, &cfg, NULL) == 0);
    TEST_ASSERT(enc_hevc.hevc_profile_code == 1U);
    TEST_ASSERT(enc_hevc.hevc_level_code == 62U);
    TEST_ASSERT(enc_hevc.hevc_level_idc == 186U);

    cfg.profile = VCU_MTK_HEVC_PROFILE_MAIN;
    cfg.level = VCU_MTK_HEVC_LEVEL_5_1_MAIN;
    TEST_ASSERT(venc_mt6789_configure(&enc_hevc, &cfg, NULL) == 0);
    io.num_planes = 2U;
    io.src_size[0] = 1920U * 1088U;
    io.src_size[1] = 1920U * 544U;
    mock_reset_capture(&env);
    TEST_ASSERT(venc_mt6789_encode_frame(&enc_hevc, &io, &res) == 0);
    TEST_ASSERT(mock_find_reg_write(&env, VENC_REG_PIC_SIZE, true, &val) && val == ((68U << 16) | 120U));
    TEST_ASSERT(mock_find_reg_write(&env, VENC_REG_HEVC_PIC_1154, true, &val) && val == ((120U << 16) | 120U));
    TEST_ASSERT(mock_find_reg_write(&env, VENC_REG_HEVC_DIM_114C, true, &val) && val == ((1088U << 16) | 1920U));
    TEST_ASSERT(mock_find_reg_write(&env, VENC_REG_HEVC_CROP_1150, true, &val) && val == 0U);
    TEST_ASSERT(mock_find_reg_write(&env, VENC_REG_HEVC_DIM_115C, true, &val) && val == ((68U << 12) | 120U));
    TEST_ASSERT(mock_find_reg_write(&env, VENC_REG_PROFILE_LEVEL, true, &val) && val == ((0U << 29) | (51U << 22)));
    TEST_ASSERT(mock_find_reg_write(&env, VENC_REG_HEVC_SLICE_CFG, false, &val) && val == 0x0000213bU);
    TEST_ASSERT(mock_find_reg_order(&env, VENC_REG_HEVC_SLICE_CFG, 0x000021bbU,
                                    VENC_REG_CMD_TRIGGER, VENC_CMD_ENCODE_FRAME));
    TEST_ASSERT(mock_find_reg_write(&env, VENC_REG_HEVC_SLICE_CFG, true, &val) && val == 0U);
    TEST_ASSERT(mock_find_reg_write(&env, VENC_REG_SLICE_CTRL, true, &val) && val == 0U);
    TEST_ASSERT(mock_find_reg_write(&env, VENC_REG_HEVC_PREULTRA, true, &val) && val == 0x000001ffU);
    TEST_ASSERT(mock_find_reg_write(&env, VENC_REG_SMI_ULTRA, true, &val) && val == 0x00000600U);
    TEST_ASSERT(mock_find_reg_write(&env, VENC_REG_GCE_CTRL, true, &val) && val == 0U);
    TEST_ASSERT(mock_find_reg_write(&env, VENC_REG_MB_CTU_CNT, true, &val));
    TEST_ASSERT((val & (1U << 31)) != 0U);
    TEST_ASSERT((val & 0x1FFFFU) == (60U * 34U));

    enc_hevc.poc = 0xFFU;
    enc_hevc.rc.frames_since_idr = 1U;
    enc_hevc.rc.cfg.gop_size = 0U;
    TEST_ASSERT(venc_mt6789_encode_frame(&enc_hevc, &io, &res) == 0);
    TEST_ASSERT(enc_hevc.poc == 0U);

    venc_mt6789_deinit(&enc_hevc);
    venc_mt6789_deinit(&enc_h264);
    TEST_ASSERT(env.active_mva_allocs == 0U);
    mock_env_destroy(&env);
    printf("[PASS] test_regression_hw_validation_and_regs\n");
}

struct pipe_fail_ctx {
    int pipe_fd[2];
    bool fail_init_handshake;
    bool fail_get_io;
};

static int pipe_transport_send(void *ctx, struct share_obj *obj) {
    struct pipe_fail_ctx *p = (struct pipe_fail_ctx *)ctx;
    if (obj->id == IPI_VCU_INIT && p->fail_init_handshake) {
        return -EIO;
    }
    return 0;
}

static int pipe_transport_get(void *ctx, struct share_obj *obj) {
    struct pipe_fail_ctx *p = (struct pipe_fail_ctx *)ctx;
    struct pollfd pfd;
    int rc;

    (void)obj;
    if (p->fail_get_io) {
        return -ENODEV;
    }
    pfd.fd = p->pipe_fd[0];
    pfd.events = POLLIN;
    pfd.revents = 0;
    rc = poll(&pfd, 1, -1);
    if (rc < 0) {
        return -errno;
    }
    return 0;
}

static void test_regression_ipc_and_daemon(void) {
    struct mock_env env;
    struct vcu_transport_ops tops;
    struct venc_hw_ops hw_ops;
    struct vcu_service svc;
    static uint8_t shmem[128U * 1024U];
    struct venc_ap_ipi_query_cap qcap;
    struct venc_vcu_ipi_query_cap_ack qack;
    struct venc_ap_ipi_msg_init init_req;
    struct venc_vcu_ipi_msg_init init_ack;
    struct venc_ap_ipi_msg_enc enc_req;
    struct venc_vcu_ipi_msg_enc enc_ack;
    struct share_obj obj;

    mock_env_init(&env, VENC_CODEC_H264);
    tops.ctx = &env;
    tops.send_obj = mock_transport_send;
    tops.get_obj = mock_transport_get;
    hw_ops = make_mock_hw_ops(&env, VENC_HW_BACKEND_MMIO);
    TEST_ASSERT(vcu_service_init_custom(&svc, VCU_MODE_OPEN_ONLY, &tops, &hw_ops,
                                        shmem, sizeof(shmem), 0) == 0);

    memset(&qcap, 0, sizeof(qcap));
    qcap.msg_id = AP_IPIMSG_ENC_QUERY_CAP;
    qcap.ctx_id = 1U;
    qcap.ap_inst_addr = 1U;
    qcap.id = GET_PARAM_VENC_CAP_COMMON;
    obj = make_venc_share_obj(&qcap, (uint32_t)sizeof(qcap));
    TEST_ASSERT(vcu_service_handle_ipi(&svc, &obj) == 0);
    memcpy(&qack, env.tx_last.share_buf, sizeof(qack));
    TEST_ASSERT(qack.status == VENC_IPI_MSG_STATUS_OK);
    TEST_ASSERT(qack.vcu_data_addr == (uint64_t)(uintptr_t)svc.shmem.cap_common);

    env.leave_check_codec_untouched = true;
    memset(&init_req, 0, sizeof(init_req));
    init_req.msg_id = AP_IPIMSG_ENC_INIT;
    init_req.ctx_id = 2U;
    init_req.ap_inst_addr = 2U;
    obj = make_venc_share_obj(&init_req, (uint32_t)sizeof(init_req));
    TEST_ASSERT(vcu_service_handle_ipi(&svc, &obj) == 0);
    memcpy(&init_ack, env.tx_last.share_buf, sizeof(init_ack));
    TEST_ASSERT(init_ack.status == VENC_IPI_MSG_STATUS_FAIL);

    env.leave_check_codec_untouched = false;
    obj = make_venc_share_obj(&init_req, (uint32_t)sizeof(init_req));
    TEST_ASSERT(vcu_service_handle_ipi(&svc, &obj) == 0);
    memcpy(&init_ack, env.tx_last.share_buf, sizeof(init_ack));
    TEST_ASSERT(init_ack.status == VENC_IPI_MSG_STATUS_OK);

    memset(&enc_req, 0, sizeof(enc_req));
    enc_req.msg_id = AP_IPIMSG_ENC_ENCODE;
    enc_req.ctx_id = 2U;
    enc_req.vcu_inst_addr = init_ack.vcu_inst_addr;
    enc_req.bs_mode = VENC_BS_MODE_SEQ_HDR;
    enc_req.bs_size = 0U;
    obj = make_venc_share_obj(&enc_req, (uint32_t)sizeof(enc_req));
    TEST_ASSERT(vcu_service_handle_ipi(&svc, &obj) == 0);
    memcpy(&enc_ack, env.tx_last.share_buf, sizeof(enc_ack));
    TEST_ASSERT(enc_ack.status == VENC_IPI_MSG_STATUS_FAIL);

    enc_req.bs_mode = VENC_BS_MODE_FRAME;
    enc_req.fb_num_planes = 0U;
    enc_req.bs_size = 4096U;
    obj = make_venc_share_obj(&enc_req, (uint32_t)sizeof(enc_req));
    TEST_ASSERT(vcu_service_handle_ipi(&svc, &obj) == 0);
    memcpy(&enc_ack, env.tx_last.share_buf, sizeof(enc_ack));
    TEST_ASSERT(enc_ack.status == VENC_IPI_MSG_STATUS_FAIL);

    vcu_service_deinit(&svc);
    mock_env_destroy(&env);

    {
        struct pipe_fail_ctx pctx;
        struct vcu_transport_ops ptops;
        struct venc_hw_ops phw;
        struct vcu_service psvc;
        volatile sig_atomic_t stop = 0;

        memset(&pctx, 0, sizeof(pctx));
        TEST_ASSERT(pipe(pctx.pipe_fd) == 0);
        pctx.fail_init_handshake = true;
        pctx.fail_get_io = false;
        memset(&ptops, 0, sizeof(ptops));
        ptops.ctx = &pctx;
        ptops.send_obj = pipe_transport_send;
        ptops.get_obj = pipe_transport_get;
        memset(&phw, 0, sizeof(phw));

        TEST_ASSERT(vcu_service_init_custom(&psvc, VCU_MODE_OPEN_ONLY, &ptops, &phw,
                                            shmem, sizeof(shmem), 0) == 0);
        TEST_ASSERT(vcu_service_run_loop(&psvc, &stop) == -EIO);
        vcu_service_deinit(&psvc);

        pctx.fail_init_handshake = false;
        pctx.fail_get_io = true;
        TEST_ASSERT(vcu_service_init_custom(&psvc, VCU_MODE_OPEN_ONLY, &ptops, &phw,
                                            shmem, sizeof(shmem), 0) == 0);
        TEST_ASSERT(vcu_service_run_loop(&psvc, &stop) == -EIO);
        vcu_service_deinit(&psvc);

        close(pctx.pipe_fd[0]);
        close(pctx.pipe_fd[1]);
    }

    printf("[PASS] test_regression_ipc_and_daemon\n");
}

struct hybrid_deinit_event {
    uint32_t kind;
    int32_t ipi_id;
    uint32_t ipi_len;
    char payload[8];
};

static struct hybrid_deinit_event g_hybrid_events[8];
static uint32_t g_hybrid_event_cnt;

static void mock_hybrid_ipi_handler(struct share_obj *obj) {
    if (g_hybrid_event_cnt < 8U && obj) {
        struct hybrid_deinit_event *ev = &g_hybrid_events[g_hybrid_event_cnt++];
        ev->kind = 1U;
        ev->ipi_id = obj->id;
        ev->ipi_len = obj->len;
        memcpy(ev->payload, obj->share_buf, sizeof(ev->payload));
        memset(obj->share_buf, 0xCC, 16U);
    }
}

static void mock_hybrid_apps_exit(void) {
    if (g_hybrid_event_cnt < 8U) {
        struct hybrid_deinit_event *ev = &g_hybrid_events[g_hybrid_event_cnt++];
        memset(ev, 0, sizeof(*ev));
        ev->kind = 2U;
    }
}

static void test_regression_final_review_s1s(void) {
    static uint8_t shmem[128U * 1024U];
    struct mock_env env;
    struct vcu_transport_ops tops;
    struct venc_hw_ops hw_ops;
    struct vcu_service svc;
    struct venc_mt6789_enc enc_h264;
    struct venc_mt6789_enc enc_hevc;
    struct venc_vcu_config cfg;
    struct venc_frame_io io;
    struct venc_frame_result res;
    struct vcu_mtk_video_fmt fmts[MTK_MAX_ENC_CODECS_SUPPORT];
    struct vcu_mtk_codec_framesizes fsizes[MTK_MAX_ENC_CODECS_SUPPORT];
    uint32_t val = 0U;

    mock_env_init(&env, VENC_CODEC_H264);
    tops.ctx = &env;
    tops.send_obj = mock_transport_send;
    tops.get_obj = mock_transport_get;
    hw_ops = make_mock_hw_ops(&env, VENC_HW_BACKEND_MMIO);

    memset(g_hybrid_events, 0, sizeof(g_hybrid_events));
    g_hybrid_event_cnt = 0U;
    TEST_ASSERT(vcu_service_init_custom(&svc, VCU_MODE_HYBRID, &tops, &hw_ops,
                                        shmem, sizeof(shmem), 0) == 0);
    svc.hybrid_vdec.active = true;
    svc.hybrid_vdec.dl_handle = NULL;
    svc.hybrid_vdec.ipi_handler = mock_hybrid_ipi_handler;
    svc.hybrid_vdec.apps_exit = mock_hybrid_apps_exit;
    vcu_service_deinit(&svc);

    TEST_ASSERT(g_hybrid_event_cnt == 3U);
    TEST_ASSERT(g_hybrid_events[0].kind == 1U);
    TEST_ASSERT(g_hybrid_events[0].ipi_id == IPI_VDEC_COMMON);
    TEST_ASSERT(g_hybrid_events[0].ipi_len == SHARE_BUF_SIZE);
    TEST_ASSERT(memcmp(g_hybrid_events[0].payload, "SIGTERM", 8U) == 0);
    TEST_ASSERT(g_hybrid_events[1].kind == 1U);
    TEST_ASSERT(g_hybrid_events[1].ipi_id == IPI_VENC_COMMON);
    TEST_ASSERT(g_hybrid_events[1].ipi_len == SHARE_BUF_SIZE);
    TEST_ASSERT(memcmp(g_hybrid_events[1].payload, "SIGTERM", 8U) == 0);
    TEST_ASSERT(g_hybrid_events[2].kind == 2U);

    TEST_ASSERT(venc_mt6789_init(&enc_h264, &hw_ops, VENC_HW_CODEC_H264, 1ULL, 1U) == 0);
    memset(&cfg, 0, sizeof(cfg));
    cfg.input_fourcc = VENC_YUV_FORMAT_NV12;
    cfg.pic_w = 1920U;
    cfg.pic_h = 1080U;
    cfg.buf_w = 1920U;
    cfg.buf_h = 1088U;
    cfg.framerate = 30U;
    cfg.gop_size = 30U;
    cfg.bitrate = 4000000U;
    cfg.bitratemode = VCU_V4L2_BITRATE_MODE_CBR;
    cfg.min_qp = 0xFFFFFFFFU;
    cfg.max_qp = 0xFFFFFFFFU;
    cfg.i_p_qp_delta = 0xFFFFFFFFU;
    cfg.i_qp = 51U;
    cfg.p_qp = 51U;
    cfg.b_qp = 51U;
    TEST_ASSERT(venc_mt6789_configure(&enc_h264, &cfg, NULL) == 0);
    TEST_ASSERT(enc_h264.rc.cfg.min_qp == 10U);
    TEST_ASSERT(enc_h264.rc.cfg.max_qp == 48U);
    TEST_ASSERT(enc_h264.rc.cfg.ip_qp_delta == 2);

    memset(&io, 0, sizeof(io));
    io.num_planes = 2U;
    io.src_dma[0] = 0x30000000ULL;
    io.src_dma[1] = 0x30400000ULL;
    io.src_size[0] = 1920U * 1088U;
    io.src_size[1] = 1920U * 544U;
    io.bs_dma = env.bs_iova;
    io.bs_capacity = MOCK_BS_BUF_SIZE;

    TEST_ASSERT(venc_mt6789_encode_frame(&enc_h264, &io, &res) == 0);
    TEST_ASSERT(res.used_qp >= 20U && res.used_qp <= 38U);

    {
        uint32_t neg1 = 0xFFFFFFFFU;
        uint32_t oob = 52U;
        uint32_t zero = 0U;
        TEST_ASSERT(venc_mt6789_set_param(&enc_h264, VENC_SET_PARAM_ADJUST_MIN_QP, &neg1, 1U, NULL) == 0);
        TEST_ASSERT(venc_mt6789_set_param(&enc_h264, VENC_SET_PARAM_ADJUST_MAX_QP, &neg1, 1U, NULL) == 0);
        TEST_ASSERT(venc_mt6789_set_param(&enc_h264, VENC_SET_PARAM_ADJUST_I_P_QP_DELTA, &neg1, 1U, NULL) == 0);
        TEST_ASSERT(venc_mt6789_set_param(&enc_h264, VENC_SET_PARAM_ADJUST_FRAME_LEVEL_QP, &neg1, 1U, NULL) == 0);
        TEST_ASSERT(venc_mt6789_set_param(&enc_h264, VENC_SET_PARAM_ADJUST_MIN_QP, &oob, 1U, NULL) == 0);
        TEST_ASSERT(venc_mt6789_set_param(&enc_h264, VENC_SET_PARAM_ADJUST_MAX_QP, &oob, 1U, NULL) == 0);
        TEST_ASSERT(venc_mt6789_set_param(&enc_h264, VENC_SET_PARAM_ADJUST_FRAME_LEVEL_QP, &oob, 1U, NULL) == 0);
        TEST_ASSERT(enc_h264.rc.cfg.min_qp == 10U);
        TEST_ASSERT(enc_h264.rc.cfg.max_qp == 48U);
        TEST_ASSERT(enc_h264.rc.cfg.ip_qp_delta == 2);
        TEST_ASSERT(!enc_h264.rc.frame_qp_override_pending);
        TEST_ASSERT(venc_mt6789_set_param(&enc_h264, VENC_SET_PARAM_ADJUST_I_P_QP_DELTA, &zero, 1U, NULL) == 0);
        TEST_ASSERT(enc_h264.rc.cfg.ip_qp_delta == 0);
        TEST_ASSERT(venc_mt6789_set_param(&enc_h264, VENC_SET_PARAM_ADJUST_MIN_QP, &zero, 1U, NULL) == 0);
        TEST_ASSERT(enc_h264.rc.cfg.min_qp == 8U);
        TEST_ASSERT(enc_h264.rc.cfg.max_qp == 48U);
        {
            uint32_t in_range = 20U;

            TEST_ASSERT(venc_mt6789_set_param(&enc_h264, VENC_SET_PARAM_ADJUST_MIN_QP,
                                              &in_range, 1U, NULL) == 0);
            TEST_ASSERT(enc_h264.rc.cfg.min_qp == 20U);
            TEST_ASSERT(enc_h264.rc.cfg.max_qp == 48U);
            TEST_ASSERT(venc_mt6789_set_param(&enc_h264, VENC_SET_PARAM_ADJUST_MIN_QP,
                                              &neg1, 1U, NULL) == 0);
            TEST_ASSERT(enc_h264.rc.cfg.min_qp == 20U);
            TEST_ASSERT(venc_mt6789_set_param(&enc_h264, VENC_SET_PARAM_ADJUST_MAX_QP,
                                              &zero, 1U, NULL) == 0);
            TEST_ASSERT(enc_h264.rc.cfg.max_qp == 48U);
        }
    }

    cfg.bitratemode = VCU_V4L2_BITRATE_MODE_VBR;
    cfg.max_qp = 51U;
    TEST_ASSERT(venc_mt6789_configure(&enc_h264, &cfg, NULL) == 0);
    TEST_ASSERT(venc_mt6789_encode_frame(&enc_h264, &io, &res) == 0);
    TEST_ASSERT(res.used_qp >= 20U && res.used_qp <= 38U);

    {
        bool fmt_h265 = false;
        bool fmt_hevc = false;
        bool fsz_h265 = false;
        bool fsz_hevc = false;
        vcu_fill_supported_formats(fmts);
        vcu_fill_supported_framesizes(fsizes);
        for (uint32_t i = 0U; i < MTK_MAX_ENC_CODECS_SUPPORT; i++) {
            if (fmts[i].fourcc == VCU_PIX_FMT_H265 && fmts[i].type == MTK_FMT_ENC) {
                fmt_h265 = true;
            }
            if (fmts[i].fourcc == VCU_PIX_FMT_HEVC) {
                fmt_hevc = true;
            }
            if (fsizes[i].fourcc == VCU_PIX_FMT_H265) {
                fsz_h265 = true;
            }
            if (fsizes[i].fourcc == VCU_PIX_FMT_HEVC) {
                fsz_hevc = true;
            }
        }
        TEST_ASSERT(fmt_h265 && !fmt_hevc);
        TEST_ASSERT(fsz_h265 && !fsz_hevc);
    }

    TEST_ASSERT(venc_mt6789_init(&enc_hevc, &hw_ops, VENC_HW_CODEC_HEVC, 2ULL, 2U) == 0);
    {
        static const uint32_t tri_fmts[2] = { VENC_YUV_FORMAT_I420, VENC_YUV_FORMAT_YV12 };
        for (uint32_t k = 0U; k < 2U; k++) {
            memset(&cfg, 0, sizeof(cfg));
            cfg.input_fourcc = tri_fmts[k];
            cfg.pic_w = 720U;
            cfg.pic_h = 480U;
            cfg.buf_w = 720U;
            cfg.buf_h = 480U;
            cfg.framerate = 30U;
            cfg.gop_size = 30U;
            cfg.bitrate = 2000000U;

            memset(&io, 0, sizeof(io));
            io.num_planes = 3U;
            io.src_dma[0] = 0x30000000ULL;
            io.src_dma[1] = 0x30100000ULL;
            io.src_dma[2] = 0x30200000ULL;
            io.src_size[0] = 720U * 480U;
            io.src_size[1] = 360U * 240U;
            io.src_size[2] = 360U * 240U;
            io.bs_dma = env.bs_iova;
            io.bs_capacity = MOCK_BS_BUF_SIZE;

            TEST_ASSERT(venc_mt6789_configure(&enc_h264, &cfg, NULL) == 0);
            mock_reset_capture(&env);
            TEST_ASSERT(venc_mt6789_encode_frame(&enc_h264, &io, &res) == 0);
            TEST_ASSERT(mock_find_reg_write(&env, VENC_REG_SRC_FMT, true, &val));
            TEST_ASSERT(((val >> 11) & 0x1FFU) == 45U);
            TEST_ASSERT(((val >> 20) & 0x1FFU) == 45U);

            TEST_ASSERT(venc_mt6789_configure(&enc_hevc, &cfg, NULL) == 0);
            mock_reset_capture(&env);
            TEST_ASSERT(venc_mt6789_encode_frame(&enc_hevc, &io, &res) == 0);
            TEST_ASSERT(mock_find_reg_write(&env, VENC_REG_SRC_FMT, true, &val));
            TEST_ASSERT(((val >> 11) & 0x1FFU) == 45U);
            TEST_ASSERT(((val >> 20) & 0x1FFU) == 45U);
            TEST_ASSERT(mock_find_reg_write(&env, VENC_REG_HEVC_PIC_1154, true, &val));
            TEST_ASSERT(val == ((45U << 16) | 45U));
        }
    }

    memset(&cfg, 0, sizeof(cfg));
    cfg.input_fourcc = VENC_YUV_FORMAT_NV12;
    cfg.pic_w = 640U;
    cfg.pic_h = 480U;
    cfg.buf_w = 640U;
    cfg.buf_h = 480U;
    cfg.framerate = 30U;
    cfg.gop_size = 30U;
    cfg.bitrate = 2000000U;
    TEST_ASSERT(venc_mt6789_configure(&enc_h264, &cfg, NULL) == 0);
    memset(&io, 0, sizeof(io));
    io.num_planes = 2U;
    io.src_dma[0] = 0x30000000ULL;
    io.src_dma[1] = 0x30100000ULL;
    io.src_size[0] = 640U * 480U;
    io.src_size[1] = 640U * 240U;
    io.bs_dma = env.bs_iova;
    io.bs_capacity = MOCK_BS_BUF_SIZE;

    for (uint32_t f = 0U; f < 3U; f++) {
        uint32_t reg_fnum = 99U;
        uint32_t reg_poc = 99U;
        uint32_t reg_ftype = 0U;
        mock_reset_capture(&env);
        TEST_ASSERT(venc_mt6789_encode_frame(&enc_h264, &io, &res) == 0);
        TEST_ASSERT(mock_find_reg_write(&env, VENC_REG_FRM_NUM, true, &reg_fnum));
        TEST_ASSERT(mock_find_reg_write(&env, VENC_REG_POC, true, &reg_poc));
        TEST_ASSERT(mock_find_reg_write(&env, VENC_REG_FRM_TYPE, true, &reg_ftype));
        TEST_ASSERT(reg_fnum == f);
        TEST_ASSERT(reg_poc == f);
        TEST_ASSERT((reg_ftype & 0x0FF20400U) == 0x03320400U);
        if (f == 0U) {
            TEST_ASSERT((reg_ftype & 0x0000b006U) == 0x0000b006U);
            TEST_ASSERT((reg_ftype & 0x00000100U) == 0U);
        } else if (f == 1U) {
            TEST_ASSERT((reg_ftype & 0x00000100U) == 0U);
        } else {
            TEST_ASSERT((reg_ftype & 0x00000100U) == 0x00000100U);
        }
    }

    memset(&cfg, 0, sizeof(cfg));
    cfg.input_fourcc = VENC_YUV_FORMAT_32bitRGBA8888;
    cfg.pic_w = 1240U;
    cfg.pic_h = 1080U;
    cfg.buf_w = 1240U;
    cfg.buf_h = 1080U;
    cfg.framerate = 30U;
    cfg.gop_size = 30U;
    cfg.bitrate = 4000000U;
    TEST_ASSERT(venc_mt6789_configure(&enc_h264, &cfg, NULL) == 0);
    TEST_ASSERT(venc_mt6789_configure(&enc_hevc, &cfg, NULL) == 0);
    memset(&io, 0, sizeof(io));
    io.num_planes = 1U;
    io.src_dma[0] = 0x30000000ULL;
    io.src_size[0] = 1240U * 1080U * 4U;
    io.bs_dma = env.bs_iova;
    io.bs_capacity = MOCK_BS_BUF_SIZE;

    mock_reset_capture(&env);
    TEST_ASSERT(venc_mt6789_encode_frame(&enc_h264, &io, &res) == 0);
    TEST_ASSERT(mock_find_reg_write(&env, VENC_REG_ARGB_PITCH, true, &val) && val == 4960U);
    TEST_ASSERT(mock_find_reg_write(&env, VENC_REG_SRC_FMT, true, &val) && (((val >> 11) & 0x1FFU) == 78U));

    mock_reset_capture(&env);
    TEST_ASSERT(venc_mt6789_encode_frame(&enc_hevc, &io, &res) == 0);
    TEST_ASSERT(mock_find_reg_write(&env, VENC_REG_ARGB_PITCH, true, &val) && val == 4960U);
    TEST_ASSERT(mock_find_reg_write(&env, VENC_REG_PIC_SIZE, true, &val) && val == ((68U << 16) | 78U));
    TEST_ASSERT(mock_find_reg_write(&env, VENC_REG_HEVC_DIM_115C, true, &val) && val == ((68U << 12) | 78U));

    cfg.buf_w = 1242U;
    TEST_ASSERT(venc_mt6789_configure(&enc_h264, &cfg, NULL) == -EINVAL);
    cfg.input_fourcc = VENC_YUV_FORMAT_24bitRGB888;
    cfg.buf_w = 1240U;
    TEST_ASSERT(venc_mt6789_configure(&enc_h264, &cfg, NULL) == -EINVAL);

    {
        struct vcu_service ipc_svc;
        struct share_obj req_obj;
        struct venc_ap_ipi_msg_init init_req;
        struct venc_ap_ipi_msg_set_param sp_req;
        struct venc_ap_ipi_msg_enc enc_req;
        struct venc_vcu_ipi_msg_init init_ack;
        struct venc_vcu_ipi_msg_enc enc_ack;
        struct venc_vsi *vsi;
        const uint64_t y_base = 0x40000000ULL;
        const uint32_t y_bytes = 1088U * 1240U;
        const uint32_t uv_bytes = 1088U * 620U;
        uint32_t reg_y = 0U;
        uint32_t reg_u = 0U;
        struct mock_env ipc_env;
        struct vcu_transport_ops ipc_tops;
        struct venc_hw_ops ipc_hw;

        mock_env_init(&ipc_env, VENC_CODEC_H264);
        ipc_tops.ctx = &ipc_env;
        ipc_tops.send_obj = mock_transport_send;
        ipc_tops.get_obj = mock_transport_get;
        ipc_hw = make_mock_hw_ops(&ipc_env, VENC_HW_BACKEND_MMIO);
        TEST_ASSERT(vcu_service_init_custom(&ipc_svc, VCU_MODE_OPEN_ONLY, &ipc_tops, &ipc_hw,
                                            shmem, sizeof(shmem), 0) == 0);

        memset(&init_req, 0, sizeof(init_req));
        init_req.msg_id = AP_IPIMSG_ENC_INIT;
        init_req.ctx_id = 77U;
        init_req.ap_inst_addr = 0xCAFE0077ULL;
        req_obj = make_venc_share_obj(&init_req, (uint32_t)sizeof(init_req));
        TEST_ASSERT(vcu_service_handle_ipi(&ipc_svc, &req_obj) == 0);
        memcpy(&init_ack, ipc_env.tx_last.share_buf, sizeof(init_ack));
        TEST_ASSERT(init_ack.status == VENC_IPI_MSG_STATUS_OK);
        vsi = (struct venc_vsi *)(uintptr_t)init_ack.vcu_inst_addr;

        vsi->config.input_fourcc = VENC_YUV_FORMAT_NV12;
        vsi->config.pic_w = 1080U;
        vsi->config.pic_h = 1240U;
        vsi->config.buf_w = 1088U;
        vsi->config.buf_h = 1240U;
        vsi->config.framerate = 96U;
        vsi->config.gop_size = 192U;
        vsi->config.bitrate = 6000000U;
        memset(&sp_req, 0, sizeof(sp_req));
        sp_req.msg_id = AP_IPIMSG_ENC_SET_PARAM;
        sp_req.ctx_id = 77U;
        sp_req.vcu_inst_addr = init_ack.vcu_inst_addr;
        sp_req.param_id = VENC_SET_PARAM_ENC;
        req_obj = make_venc_share_obj(&sp_req, (uint32_t)sizeof(sp_req));
        TEST_ASSERT(vcu_service_handle_ipi(&ipc_svc, &req_obj) == 0);

        vsi->venc.fb_dma[0] = y_base;
        vsi->venc.fb_dma[1] = y_base + y_bytes;
        vsi->venc.bs_dma = ipc_env.bs_iova;
        memset(&enc_req, 0, sizeof(enc_req));
        enc_req.msg_id = AP_IPIMSG_ENC_ENCODE;
        enc_req.ctx_id = 77U;
        enc_req.vcu_inst_addr = init_ack.vcu_inst_addr;
        enc_req.bs_mode = VENC_BS_MODE_FRAME;
        enc_req.fb_num_planes = 2U;
        enc_req.input_size[0] = y_bytes;
        enc_req.input_size[1] = uv_bytes;
        enc_req.data_offset[0] = 0U;
        enc_req.data_offset[1] = y_bytes;
        enc_req.bs_size = MOCK_BS_BUF_SIZE;
        req_obj = make_venc_share_obj(&enc_req, (uint32_t)sizeof(enc_req));
        mock_reset_capture(&ipc_env);
        TEST_ASSERT(vcu_service_handle_ipi(&ipc_svc, &req_obj) == 0);
        memcpy(&enc_ack, ipc_env.tx_last.share_buf, sizeof(enc_ack));
        TEST_ASSERT(enc_ack.status == VENC_IPI_MSG_STATUS_OK);
        TEST_ASSERT(mock_find_reg_write(&ipc_env, VENC_REG_SRC_Y_ADDR, true, &reg_y));
        TEST_ASSERT(mock_find_reg_write(&ipc_env, VENC_REG_SRC_U_ADDR, true, &reg_u));
        TEST_ASSERT(reg_y == (uint32_t)(y_base >> 4));
        TEST_ASSERT(reg_u == (uint32_t)((y_base + y_bytes) >> 4));

        vcu_service_deinit(&ipc_svc);
        mock_env_destroy(&ipc_env);
    }

    venc_mt6789_deinit(&enc_hevc);
    venc_mt6789_deinit(&enc_h264);
    TEST_ASSERT(env.active_mva_allocs == 0U);
    mock_env_destroy(&env);
    printf("[PASS] test_regression_final_review_s1s\n");
}

struct h264_test_bw {
    uint8_t buf[512];
    size_t bit_pos;
};

static void bw_put_bits(struct h264_test_bw *bw, uint32_t val, uint32_t n) {
    for (uint32_t i = 0U; i < n; i++) {
        uint32_t bit = (val >> (n - 1U - i)) & 1U;
        size_t byte_i = bw->bit_pos >> 3;
        uint32_t shift = 7U - (uint32_t)(bw->bit_pos & 7U);
        TEST_ASSERT(byte_i < sizeof(bw->buf));
        if (bit) {
            bw->buf[byte_i] |= (uint8_t)(1U << shift);
        }
        bw->bit_pos++;
    }
}

static void bw_put_ue(struct h264_test_bw *bw, uint32_t val) {
    uint32_t code = val + 1U;
    uint32_t bits = 0U;
    uint32_t tmp = code;
    while (tmp > 1U) {
        tmp >>= 1;
        bits++;
    }
    bw_put_bits(bw, 0U, bits);
    bw_put_bits(bw, code, bits + 1U);
}

static void bw_put_se(struct h264_test_bw *bw, int32_t val) {
    uint32_t code = (val <= 0) ? (uint32_t)(-2 * val) : (uint32_t)(2 * val - 1);
    bw_put_ue(bw, code);
}

static size_t bw_finish_rbsp(struct h264_test_bw *bw) {
    bw_put_bits(bw, 1U, 1U);
    while ((bw->bit_pos & 7U) != 0U) {
        bw_put_bits(bw, 0U, 1U);
    }
    return bw->bit_pos >> 3;
}

static size_t append_annexb_nal(uint8_t *dst, size_t dst_cap, uint8_t nal_hdr,
                                const uint8_t *rbsp, size_t rbsp_len) {
    size_t pos = 0U;
    uint32_t zeros = 0U;

    TEST_ASSERT(dst_cap >= 5U + rbsp_len * 2U);
    dst[pos++] = 0x00U;
    dst[pos++] = 0x00U;
    dst[pos++] = 0x00U;
    dst[pos++] = 0x01U;
    dst[pos++] = nal_hdr;
    for (size_t i = 0U; i < rbsp_len; i++) {
        uint8_t b = rbsp[i];
        if (zeros >= 2U && b <= 0x03U) {
            dst[pos++] = 0x03U;
            zeros = 0U;
        }
        dst[pos++] = b;
        zeros = (b == 0x00U) ? (zeros + 1U) : 0U;
    }
    return pos;
}

static size_t build_test_sps_nal(uint8_t *out, size_t cap,
                                 uint8_t profile_idc, uint8_t sps_id,
                                 uint32_t mb_w, uint32_t mb_h,
                                 uint32_t crop_b, uint8_t poc_type,
                                 uint8_t max_refs, bool with_scaling,
                                 uint32_t max_reorder, uint32_t max_dpb) {
    struct h264_test_bw bw;
    memset(&bw, 0, sizeof(bw));
    bw_put_bits(&bw, profile_idc, 8U);
    bw_put_bits(&bw, (profile_idc == 66U) ? 0xC0U : 0x00U, 8U);
    bw_put_bits(&bw, 41U, 8U);
    bw_put_ue(&bw, sps_id);
    if (profile_idc == 100U) {
        bw_put_ue(&bw, 1U);
        bw_put_ue(&bw, 0U);
        bw_put_ue(&bw, 0U);
        bw_put_bits(&bw, 0U, 1U);
        bw_put_bits(&bw, with_scaling ? 1U : 0U, 1U);
        if (with_scaling) {
            for (uint32_t i = 0U; i < 8U; i++) {
                bw_put_bits(&bw, (i == 0U) ? 1U : 0U, 1U);
                if (i == 0U) {
                    for (uint32_t j = 0U; j < 16U; j++) {
                        bw_put_se(&bw, (j == 0U) ? 8 : 0);
                    }
                }
            }
        }
    }
    bw_put_ue(&bw, 0U);
    bw_put_ue(&bw, poc_type);
    if (poc_type == 0U) {
        bw_put_ue(&bw, 2U);
    } else if (poc_type == 1U) {
        bw_put_bits(&bw, 0U, 1U);
        bw_put_se(&bw, 0);
        bw_put_se(&bw, 0);
        bw_put_ue(&bw, 2U);
        bw_put_se(&bw, 2);
        bw_put_se(&bw, 2);
    }
    bw_put_ue(&bw, max_refs);
    bw_put_bits(&bw, 0U, 1U);
    bw_put_ue(&bw, mb_w - 1U);
    bw_put_ue(&bw, mb_h - 1U);
    bw_put_bits(&bw, 1U, 1U);
    bw_put_bits(&bw, 1U, 1U);
    if (crop_b > 0U) {
        bw_put_bits(&bw, 1U, 1U);
        bw_put_ue(&bw, 0U);
        bw_put_ue(&bw, 0U);
        bw_put_ue(&bw, 0U);
        bw_put_ue(&bw, crop_b);
    } else {
        bw_put_bits(&bw, 0U, 1U);
    }
    bw_put_bits(&bw, 1U, 1U);
    bw_put_bits(&bw, 0U, 1U);
    bw_put_bits(&bw, 0U, 1U);
    bw_put_bits(&bw, 1U, 1U);
    bw_put_bits(&bw, 5U, 3U);
    bw_put_bits(&bw, 0U, 1U);
    bw_put_bits(&bw, 1U, 1U);
    bw_put_bits(&bw, 1U, 8U);
    bw_put_bits(&bw, 1U, 8U);
    bw_put_bits(&bw, 1U, 8U);
    bw_put_bits(&bw, 0U, 1U);
    bw_put_bits(&bw, 1U, 1U);
    bw_put_bits(&bw, 1001U, 32U);
    bw_put_bits(&bw, 60000U, 32U);
    bw_put_bits(&bw, 1U, 1U);
    bw_put_bits(&bw, 0U, 1U);
    bw_put_bits(&bw, 0U, 1U);
    bw_put_bits(&bw, 0U, 1U);
    bw_put_bits(&bw, 1U, 1U);
    bw_put_bits(&bw, 1U, 1U);
    bw_put_ue(&bw, 0U);
    bw_put_ue(&bw, 0U);
    bw_put_ue(&bw, 10U);
    bw_put_ue(&bw, 10U);
    bw_put_ue(&bw, max_reorder);
    bw_put_ue(&bw, max_dpb);
    size_t rbsp_len = bw_finish_rbsp(&bw);
    return append_annexb_nal(out, cap, 0x67U, bw.buf, rbsp_len);
}

static size_t build_test_pps_nal(uint8_t *out, size_t cap, uint8_t pps_id,
                                 uint8_t sps_id, bool cabac, bool weighted_pred,
                                 bool transform_8x8) {
    struct h264_test_bw bw;
    memset(&bw, 0, sizeof(bw));
    bw_put_ue(&bw, pps_id);
    bw_put_ue(&bw, sps_id);
    bw_put_bits(&bw, cabac ? 1U : 0U, 1U);
    bw_put_bits(&bw, 0U, 1U);
    bw_put_ue(&bw, 0U);
    bw_put_ue(&bw, 0U);
    bw_put_ue(&bw, 0U);
    bw_put_bits(&bw, weighted_pred ? 1U : 0U, 1U);
    bw_put_bits(&bw, 0U, 2U);
    bw_put_se(&bw, 0);
    bw_put_se(&bw, 0);
    bw_put_se(&bw, -2);
    bw_put_bits(&bw, 1U, 1U);
    bw_put_bits(&bw, 0U, 1U);
    bw_put_bits(&bw, 0U, 1U);
    if (transform_8x8) {
        bw_put_bits(&bw, 1U, 1U);
        bw_put_bits(&bw, 0U, 1U);
        bw_put_se(&bw, -2);
    }
    size_t rbsp_len = bw_finish_rbsp(&bw);
    return append_annexb_nal(out, cap, 0x68U, bw.buf, rbsp_len);
}

static size_t build_test_slice_nal(uint8_t *out, size_t cap,
                                   uint8_t nal_ref_idc, bool is_idr,
                                   uint32_t first_mb, uint8_t slice_type,
                                   uint8_t pps_id, uint32_t frame_num,
                                   uint32_t poc_lsb, bool cabac,
                                   bool direct_spatial,
                                   bool with_rplm_l0, uint32_t rplm_diff,
                                   bool with_wp, int32_t qp_delta,
                                   uint8_t mmco_op, uint32_t mmco_arg1) {
    struct h264_test_bw bw;
    uint8_t nal_hdr = (uint8_t)(((nal_ref_idc & 3U) << 5) |
                                (is_idr ? VDEC_H264_NAL_IDR_SLICE : VDEC_H264_NAL_SLICE));
    memset(&bw, 0, sizeof(bw));
    bw_put_ue(&bw, first_mb);
    bw_put_ue(&bw, slice_type);
    bw_put_ue(&bw, pps_id);
    bw_put_bits(&bw, frame_num, 4U);
    if (is_idr) {
        bw_put_ue(&bw, 0U);
    }
    bw_put_bits(&bw, poc_lsb, 6U);
    if (slice_type == 1U) {
        bw_put_bits(&bw, direct_spatial ? 1U : 0U, 1U);
    }
    if (slice_type == 0U || slice_type == 1U) {
        bw_put_bits(&bw, 0U, 1U);
        bw_put_bits(&bw, with_rplm_l0 ? 1U : 0U, 1U);
        if (with_rplm_l0) {
            bw_put_ue(&bw, 0U);
            bw_put_ue(&bw, rplm_diff);
            bw_put_ue(&bw, 3U);
        }
        if (slice_type == 1U) {
            bw_put_bits(&bw, 0U, 1U);
        }
    }
    if (with_wp && slice_type == 0U) {
        bw_put_ue(&bw, 5U);
        bw_put_ue(&bw, 5U);
        bw_put_bits(&bw, 1U, 1U);
        bw_put_se(&bw, 32);
        bw_put_se(&bw, 0);
        bw_put_bits(&bw, 0U, 1U);
    }
    if (nal_ref_idc != 0U) {
        if (is_idr) {
            bw_put_bits(&bw, 0U, 1U);
            bw_put_bits(&bw, 0U, 1U);
        } else if (mmco_op != 0U) {
            bw_put_bits(&bw, 1U, 1U);
            bw_put_ue(&bw, mmco_op);
            if (mmco_op == 1U || mmco_op == 2U || mmco_op == 4U || mmco_op == 6U) {
                bw_put_ue(&bw, mmco_arg1);
            }
            bw_put_ue(&bw, 0U);
        } else {
            bw_put_bits(&bw, 0U, 1U);
        }
    }
    if (cabac && slice_type != 2U) {
        bw_put_ue(&bw, 1U);
    }
    bw_put_se(&bw, qp_delta);
    bw_put_ue(&bw, 0U);
    bw_put_se(&bw, -1);
    bw_put_se(&bw, 1);
    bw_put_bits(&bw, 0xAAU, 8U);
    bw_put_bits(&bw, 0x55U, 8U);
    size_t rbsp_len = bw_finish_rbsp(&bw);
    return append_annexb_nal(out, cap, nal_hdr, bw.buf, rbsp_len);
}

#define MOCK_VDEC_MAX_WRITES 4096U
#define MOCK_VDEC_MAX_MVA 64U

struct mock_vdec_mva_rec {
    bool active;
    uint64_t iova;
    uint8_t *mem;
    uint32_t size;
};

struct mock_vdec_env {
    struct mock_env base;
    struct mock_reg_write vdec_writes[MOCK_VDEC_MAX_WRITES];
    uint32_t vdec_write_cnt;
    bool saw_irq_clr_write;

    uint32_t lock_core_cnt;
    uint32_t unlock_core_cnt;
    uint32_t wait_isr_cnt;
    int32_t inject_isr_status;
    int32_t expected_vdec_codec_id;
    uint32_t slices_before_complete;
    uint32_t slices_run_this_frame;

    struct mock_vdec_mva_rec mvas[MOCK_VDEC_MAX_MVA];
    uint32_t active_mva_cnt;
    uint64_t next_vdec_iova;

    const uint8_t *ext_bs_ptr;
    uint64_t ext_bs_iova;
    uint32_t ext_bs_size;

    uint64_t fifo_sa;
    uint64_t fifo_ea;
    uint8_t bs_rbsp[65536];
    size_t bs_rbsp_len;
    struct vdec_h264_br hw_br;
    uint32_t vld_fetch_rdy;
    uint32_t avcvld_sc_stat;
    uint32_t avcvld_pps0;
    uint32_t avcvld_shdr1;
    uint32_t avcvld_err_mask1;
    uint32_t avcvld_err_stat;
    uint32_t avcvld_pic_comp;
    uint32_t misc_irq_en;
    uint32_t sys_gcon;
    uint32_t vldtop_ctl;
    uint32_t vld_misc_ctl;
    uint32_t avcmv_cfg;
    uint32_t mc_cfg_5e4;
    uint32_t mc_cfg_920;
    uint32_t mc_field_cfg;
    uint32_t vldtop_timeout;
    uint32_t misc_dram_en;
    uint32_t pp_ultra;
};

static uint8_t *mock_vdec_find_iova(struct mock_vdec_env *ve, uint64_t iova, uint32_t *out_avail) {
    uint32_t low = (uint32_t)iova;
    for (uint32_t i = 0U; i < MOCK_VDEC_MAX_MVA; i++) {
        if (ve->mvas[i].active) {
            uint32_t base = (uint32_t)ve->mvas[i].iova;
            if (low >= base && low < base + ve->mvas[i].size) {
                uint32_t off = low - base;
                if (out_avail) {
                    *out_avail = ve->mvas[i].size - off;
                }
                return ve->mvas[i].mem + off;
            }
        }
    }
    if (ve->ext_bs_ptr && low >= (uint32_t)ve->ext_bs_iova &&
        low < (uint32_t)ve->ext_bs_iova + ve->ext_bs_size) {
        uint32_t off = low - (uint32_t)ve->ext_bs_iova;
        if (out_avail) {
            *out_avail = ve->ext_bs_size - off;
        }
        return (uint8_t *)(uintptr_t)(ve->ext_bs_ptr + off);
    }
    return NULL;
}

static uint32_t mock_hw_peek32(const struct vdec_h264_br *br) {
    struct vdec_h264_br tmp = *br;
    uint32_t val = 0U;
    for (uint32_t i = 0U; i < 32U; i++) {
        val = (val << 1) | (tmp.bit_pos < tmp.size * 8U ? vdec_h264_br_u1(&tmp) : 0U);
    }
    return val;
}

static void mock_vdec_hw_load_stage(struct mock_vdec_env *ve) {
    uint32_t avail = 0U;
    const uint8_t *p = mock_vdec_find_iova(ve, ve->fifo_sa, &avail);
    TEST_ASSERT(p != NULL && avail > 0U);
    size_t copy_n = (avail < sizeof(ve->bs_rbsp)) ? avail : sizeof(ve->bs_rbsp);
    memcpy(ve->bs_rbsp, p, copy_n);
    ve->bs_rbsp_len = copy_n;
    vdec_h264_br_init(&ve->hw_br, ve->bs_rbsp, ve->bs_rbsp_len);
}

static void mock_vdec_hw_find_sc(struct mock_vdec_env *ve) {
    size_t byte_pos = (ve->hw_br.bit_pos + 7U) >> 3;
    ve->avcvld_sc_stat = 0U;
    while (byte_pos + 3U < ve->bs_rbsp_len) {
        if (ve->bs_rbsp[byte_pos] == 0x00U &&
            ve->bs_rbsp[byte_pos + 1U] == 0x00U &&
            ve->bs_rbsp[byte_pos + 2U] == 0x01U) {
            ve->hw_br.bit_pos = byte_pos * 8U;
            ve->avcvld_sc_stat = (1U << 11);
            return;
        }
        byte_pos++;
    }
}

static void mock_vdec_hw_unescape_current_nal(struct mock_vdec_env *ve) {
    size_t start = ve->hw_br.bit_pos >> 3;
    size_t end = ve->bs_rbsp_len;
    uint8_t tmp[4096];
    size_t ulen;

    for (size_t j = start; j + 2U < ve->bs_rbsp_len; j++) {
        if (ve->bs_rbsp[j] == 0x00U && ve->bs_rbsp[j + 1U] == 0x00U &&
            (ve->bs_rbsp[j + 2U] == 0x01U ||
             (j + 3U < ve->bs_rbsp_len && ve->bs_rbsp[j + 2U] == 0x00U &&
              ve->bs_rbsp[j + 3U] == 0x01U))) {
            end = j;
            break;
        }
    }
    size_t raw_len = (end > start) ? (end - start) : 0U;
    if (raw_len > sizeof(tmp)) {
        raw_len = sizeof(tmp);
    }
    ulen = vdec_h264_unescape_rbsp(ve->bs_rbsp + start, raw_len, tmp, sizeof(tmp));
    memmove(ve->bs_rbsp + start + ulen, ve->bs_rbsp + end, ve->bs_rbsp_len - end);
    memcpy(ve->bs_rbsp + start, tmp, ulen);
    ve->bs_rbsp_len = start + ulen + (ve->bs_rbsp_len - end);
    ve->hw_br.size = ve->bs_rbsp_len;
}

static void mock_vdec_consume_rplm(struct vdec_h264_br *br, uint32_t slice_type) {
    if (vdec_h264_br_u1(br)) {
        while (!br->error) {
            uint32_t idc = vdec_h264_br_ue(br);
            if (idc == 3U) {
                break;
            }
            (void)vdec_h264_br_ue(br);
        }
    }
    if (slice_type == 1U) {
        if (vdec_h264_br_u1(br)) {
            while (!br->error) {
                uint32_t idc = vdec_h264_br_ue(br);
                if (idc == 3U) {
                    break;
                }
                (void)vdec_h264_br_ue(br);
            }
        }
    }
}

static void mock_vdec_consume_wp(struct vdec_h264_br *br, uint32_t slice_type,
                                 uint32_t l0_m1, uint32_t l1_m1) {
    (void)vdec_h264_br_ue(br);
    (void)vdec_h264_br_ue(br);
    for (uint32_t i = 0U; i <= l0_m1; i++) {
        if (vdec_h264_br_u1(br)) {
            (void)vdec_h264_br_se(br);
            (void)vdec_h264_br_se(br);
        }
        if (vdec_h264_br_u1(br)) {
            (void)vdec_h264_br_se(br);
            (void)vdec_h264_br_se(br);
            (void)vdec_h264_br_se(br);
            (void)vdec_h264_br_se(br);
        }
    }
    if (slice_type == 1U) {
        for (uint32_t i = 0U; i <= l1_m1; i++) {
            if (vdec_h264_br_u1(br)) {
                (void)vdec_h264_br_se(br);
                (void)vdec_h264_br_se(br);
            }
            if (vdec_h264_br_u1(br)) {
                (void)vdec_h264_br_se(br);
                (void)vdec_h264_br_se(br);
                (void)vdec_h264_br_se(br);
                (void)vdec_h264_br_se(br);
            }
        }
    }
}

static void mock_vdec_reg_write(void *ctx, uint32_t offset, uint32_t value) {
    struct mock_vdec_env *ve = (struct mock_vdec_env *)ctx;

    if (offset == VDEC_REG_MISC_IRQ_CLR) {
        ve->saw_irq_clr_write = true;
    }
    if (ve->vdec_write_cnt < MOCK_VDEC_MAX_WRITES) {
        ve->vdec_writes[ve->vdec_write_cnt].offset = offset;
        ve->vdec_writes[ve->vdec_write_cnt].value = value;
        ve->vdec_write_cnt++;
    }

    switch (offset) {
    case VDEC_REG_SYS_GCON_EN:
        ve->sys_gcon = value;
        break;
    case VDEC_REG_MISC_IRQ_EN:
        ve->misc_irq_en = value;
        break;
    case VDEC_REG_VLD_RPTR:
        ve->fifo_sa = value;
        break;
    case VDEC_REG_VLD_WPTR:
        ve->fifo_ea = value;
        break;
    case VDEC_REG_VLD_SHIFT_CTL:
        if (value == 0x00100000U) {
            ve->vld_fetch_rdy = 1U;
            mock_vdec_hw_load_stage(ve);
        }
        break;
    case VDEC_REG_VLDTOP_CTL:
        ve->vldtop_ctl = value;
        break;
    case VDEC_REG_VLD_MISC_CTL:
        ve->vld_misc_ctl = value;
        break;
    case (VDEC_AVCVLD_OFF + 0x2D8U):
        if (value == 1U) {
            mock_vdec_hw_find_sc(ve);
        }
        break;
    case (VDEC_AVCVLD_OFF + 0x090U):
        ve->avcvld_pps0 = value;
        break;
    case (VDEC_AVCVLD_OFF + 0x098U):
        ve->avcvld_shdr1 = value;
        break;
    case (VDEC_AVCVLD_OFF + 0x22CU):
        if (value == 1U) {
            uint32_t st = ((ve->avcvld_shdr1 >> 13) & 0xFU) % 5U;
            mock_vdec_consume_rplm(&ve->hw_br, st);
        }
        break;
    case (VDEC_AVCVLD_OFF + 0x230U):
        if (value == 1U) {
            uint32_t st = ((ve->avcvld_shdr1 >> 13) & 0xFU) % 5U;
            uint32_t l0 = (ve->avcvld_shdr1 >> 20) & 0x1FU;
            uint32_t l1 = (ve->avcvld_shdr1 >> 25) & 0x1FU;
            mock_vdec_consume_wp(&ve->hw_br, st, l0, l1);
        }
        break;
    case (VDEC_AVCVLD_OFF + 0x238U):
        if (value == 1U) {
            ve->slices_run_this_frame++;
            if (ve->slices_run_this_frame >= ve->slices_before_complete) {
                ve->avcvld_pic_comp = (1U << 31);
            } else {
                ve->avcvld_pic_comp = 0U;
            }
            ve->avcvld_err_stat = 0U;
        }
        break;
    case (VDEC_AVCVLD_OFF + 0x280U):
        ve->avcvld_err_mask1 = value;
        break;
    case (VDEC_AVCMV_OFF + 0x220U):
        ve->avcmv_cfg = value;
        break;
    case (VDEC_MC_OFF + 0x5E4U):
        ve->mc_cfg_5e4 = value;
        break;
    case (VDEC_MC_OFF + 0x920U):
        ve->mc_cfg_920 = value;
        break;
    case (VDEC_MC_OFF + 0x768U):
        ve->mc_field_cfg = value;
        break;
    case VDEC_REG_VLDTOP_TIMEOUT:
        ve->vldtop_timeout = value;
        break;
    case VDEC_REG_MISC_DRAM_EN:
        ve->misc_dram_en = value;
        break;
    case (VDEC_PP_OFF + 0xB80U):
        ve->pp_ultra = value;
        break;
    default:
        break;
    }
}

static uint32_t mock_vdec_reg_read(void *ctx, uint32_t offset) {
    struct mock_vdec_env *ve = (struct mock_vdec_env *)ctx;

    if (offset == (VDEC_AVCVLD_OFF + 0x000U)) {
        return mock_hw_peek32(&ve->hw_br);
    }
    if (offset >= (VDEC_AVCVLD_OFF + 0x004U) && offset <= (VDEC_AVCVLD_OFF + 0x080U)) {
        uint32_t bits = (offset - VDEC_AVCVLD_OFF) >> 2;
        uint32_t w = mock_hw_peek32(&ve->hw_br);
        (void)vdec_h264_br_u(&ve->hw_br, bits);
        if (bits == 32U && (w & 0xFFFFFF00U) == 0x00000100U) {
            mock_vdec_hw_unescape_current_nal(ve);
        }
        return 0U;
    }
    switch (offset) {
    case (VDEC_AVCVLD_OFF + 0x084U):
        return 0x6600E007U;
    case (VDEC_AVCVLD_OFF + 0x23CU):
        return vdec_h264_br_ue(&ve->hw_br);
    case (VDEC_AVCVLD_OFF + 0x240U):
        return (uint32_t)vdec_h264_br_se(&ve->hw_br);
    case (VDEC_AVCVLD_OFF + 0x2C8U):
        return ve->avcvld_sc_stat;
    case (VDEC_AVCVLD_OFF + 0x280U):
        return ve->avcvld_err_mask1;
    case (VDEC_AVCVLD_OFF + 0x284U):
        return ve->avcvld_err_stat;
    case (VDEC_AVCVLD_OFF + 0x22CU):
    case (VDEC_AVCVLD_OFF + 0x230U):
        return 1U;
    case (VDEC_AVCVLD_OFF + 0x278U):
        return ve->avcvld_pic_comp;
    case VDEC_REG_VLD_FETCH_RDY:
        return ve->vld_fetch_rdy;
    case VDEC_REG_SYS_GCON_EN:
        return ve->sys_gcon;
    case VDEC_REG_MISC_IRQ_EN:
        return ve->misc_irq_en;
    case VDEC_REG_VLDTOP_CTL:
        return ve->vldtop_ctl;
    case VDEC_REG_VLD_MISC_CTL:
        return ve->vld_misc_ctl;
    case (VDEC_AVCMV_OFF + 0x220U):
        return ve->avcmv_cfg;
    case (VDEC_MC_OFF + 0x5E4U):
        return ve->mc_cfg_5e4;
    case (VDEC_MC_OFF + 0x920U):
        return ve->mc_cfg_920;
    case (VDEC_MC_OFF + 0x768U):
        return ve->mc_field_cfg;
    case VDEC_REG_VLDTOP_TIMEOUT:
        return ve->vldtop_timeout;
    case VDEC_REG_MISC_DRAM_EN:
        return ve->misc_dram_en;
    case (VDEC_PP_OFF + 0xB80U):
        return ve->pp_ultra;
    default:
        return 0U;
    }
}

static int mock_vdec_lock_core(void *ctx, uint64_t ap_inst_addr, uint32_t ctx_id) {
    struct mock_vdec_env *ve = (struct mock_vdec_env *)ctx;
    (void)ap_inst_addr;
    (void)ctx_id;
    ve->lock_core_cnt++;
    return 0;
}

static int mock_vdec_unlock_core(void *ctx, uint64_t ap_inst_addr, uint32_t ctx_id) {
    struct mock_vdec_env *ve = (struct mock_vdec_env *)ctx;
    (void)ap_inst_addr;
    (void)ctx_id;
    ve->unlock_core_cnt++;
    return 0;
}

static int mock_vdec_wait_isr(void *ctx, uint64_t ap_inst_addr, uint32_t ctx_id,
                              uint32_t hw_id, int32_t *out_status) {
    struct mock_vdec_env *ve = (struct mock_vdec_env *)ctx;
    (void)ap_inst_addr;
    (void)ctx_id;
    TEST_ASSERT(hw_id == MTK_VDEC_CORE);
    ve->wait_isr_cnt++;
    if (out_status) {
        *out_status = ve->inject_isr_status;
    }
    return 0;
}

static int mock_vdec_check_codec_id(void *ctx, uint64_t ap_inst_addr, uint32_t ctx_id,
                                    int32_t codec_id, int32_t svp_mode) {
    struct mock_vdec_env *ve = (struct mock_vdec_env *)ctx;
    (void)ap_inst_addr;
    (void)ctx_id;
    if (svp_mode == 0 && codec_id == ve->expected_vdec_codec_id) {
        return 0;
    }
    return -ENOENT;
}

static int mock_vdec_alloc_mva(void *ctx, uint32_t size, bool map_cpu, bool cacheable,
                               struct vdec_mva_buf *out) {
    struct mock_vdec_env *ve = (struct mock_vdec_env *)ctx;
    uint32_t aligned = (size + 4095U) & ~4095U;

    for (uint32_t i = 0U; i < MOCK_VDEC_MAX_MVA; i++) {
        if (!ve->mvas[i].active) {
            uint8_t *mem = (uint8_t *)calloc(1U, aligned);
            TEST_ASSERT(mem != NULL);
            ve->mvas[i].active = true;
            ve->mvas[i].iova = ve->next_vdec_iova;
            ve->mvas[i].mem = mem;
            ve->mvas[i].size = aligned;
            ve->next_vdec_iova += (uint64_t)aligned + 4096ULL;
            ve->active_mva_cnt++;
            memset(out, 0, sizeof(*out));
            out->iova = ve->mvas[i].iova;
            out->va_id = (uint64_t)(i + 1U);
            out->cpu_va = map_cpu ? mem : NULL;
            out->size = aligned;
            out->cacheable = cacheable;
            return 0;
        }
    }
    return -ENOMEM;
}

static void mock_vdec_free_mva(void *ctx, struct vdec_mva_buf *buf) {
    struct mock_vdec_env *ve = (struct mock_vdec_env *)ctx;
    for (uint32_t i = 0U; i < MOCK_VDEC_MAX_MVA; i++) {
        if (ve->mvas[i].active && ve->mvas[i].iova == buf->iova) {
            free(ve->mvas[i].mem);
            memset(&ve->mvas[i], 0, sizeof(ve->mvas[i]));
            TEST_ASSERT(ve->active_mva_cnt > 0U);
            ve->active_mva_cnt--;
            memset(buf, 0, sizeof(*buf));
            return;
        }
    }
    TEST_ASSERT(0);
}

static void *mock_vdec_map_iova(void *ctx, uint64_t iova, uint32_t size, bool cacheable) {
    struct mock_vdec_env *ve = (struct mock_vdec_env *)ctx;
    uint32_t avail = 0U;
    uint8_t *p = mock_vdec_find_iova(ve, iova, &avail);
    (void)cacheable;
    if (!p || avail < size) {
        return NULL;
    }
    return p;
}

static void mock_vdec_unmap_iova(void *ctx, void *va, uint32_t size) {
    (void)ctx;
    (void)va;
    (void)size;
}

static int mock_vdec_cache_sync(void *ctx, uint64_t iova, uint32_t size) {
    (void)ctx;
    (void)iova;
    (void)size;
    return 0;
}

static bool mock_vdec_find_write(const struct mock_vdec_env *ve, uint32_t offset,
                                 bool last, uint32_t *out_val) {
    bool found = false;
    uint32_t val = 0U;
    for (uint32_t i = 0U; i < ve->vdec_write_cnt; i++) {
        if (ve->vdec_writes[i].offset == offset) {
            val = ve->vdec_writes[i].value;
            found = true;
            if (!last) {
                break;
            }
        }
    }
    if (found && out_val) {
        *out_val = val;
    }
    return found;
}

static struct share_obj make_vdec_share_obj(const void *msg, uint32_t len) {
    struct share_obj obj;
    memset(&obj, 0, sizeof(obj));
    obj.id = IPI_VDEC_COMMON;
    obj.len = len;
    memcpy(obj.share_buf, msg, len);
    return obj;
}

static void test_vdec_uapi_and_parser(void) {
    uint8_t stream[1024];
    size_t len = 0U;
    struct vdec_h264_nal nals[8];
    struct vdec_h264_sps sps_tbl[VDEC_H264_MAX_SPS];
    struct vdec_h264_pps pps_tbl[VDEC_H264_MAX_PPS];
    struct vdec_h264_slice_hdr sh;
    struct vdec_pic_info pic;
    struct vcu_v4l2_rect crop;
    struct vcu_color_desc color;
    struct vcu_v4l2_fract tpf;
    uint32_t dpb_sz = 0U;
    uint32_t mask = 0U;

    TEST_ASSERT(sizeof(struct vdec_vsi) == 4944U);
    TEST_ASSERT(offsetof(struct vdec_vsi, list_free_bs) == 0x0000U);
    TEST_ASSERT(offsetof(struct vdec_vsi, list_free) == 0x0210U);
    TEST_ASSERT(offsetof(struct vdec_vsi, list_disp) == 0x0820U);
    TEST_ASSERT(offsetof(struct vdec_vsi, dec_params) == 0x0e30U);
    TEST_ASSERT(offsetof(struct vdec_vsi, dec) == 0x0e78U);
    TEST_ASSERT(offsetof(struct vdec_vsi, pic) == 0x0f50U);
    TEST_ASSERT(offsetof(struct vdec_vsi, color_desc) == 0x0f90U);
    TEST_ASSERT(offsetof(struct vdec_vsi, crop) == 0x0fd8U);
    TEST_ASSERT(offsetof(struct vdec_vsi, input_driven) == 0x1000U);
    TEST_ASSERT(offsetof(struct vdec_vsi, codec_fmt) == 0x1310U);

    TEST_ASSERT(vdec_parse_open_codecs("none", &mask) == 0 && mask == VDEC_OPEN_CODEC_NONE);
    TEST_ASSERT(vdec_parse_open_codecs("h264", &mask) == 0 && mask == VDEC_OPEN_CODEC_H264);
    TEST_ASSERT(vdec_parse_open_codecs("hevc", &mask) == 0 && mask == VDEC_OPEN_CODEC_HEVC);
    TEST_ASSERT(vdec_parse_open_codecs("vp9", &mask) == 0 && mask == VDEC_OPEN_CODEC_VP9);
    TEST_ASSERT(vdec_parse_open_codecs("vp8", &mask) == 0 && mask == VDEC_OPEN_CODEC_VP8);
    TEST_ASSERT(vdec_parse_open_codecs("mpeg4", &mask) == 0 && mask == VDEC_OPEN_CODEC_MPEG4);
    TEST_ASSERT(vdec_parse_open_codecs("h263", &mask) == 0 && mask == VDEC_OPEN_CODEC_H263);
    TEST_ASSERT(vdec_parse_open_codecs("h264,hevc,vp9,vp8,mpeg4,h263", &mask) == 0 &&
                mask == VDEC_OPEN_CODEC_ALL);
    TEST_ASSERT(vdec_parse_open_codecs("all", &mask) == 0 && mask == VDEC_OPEN_CODEC_ALL &&
                mask == 0x3FU);
    TEST_ASSERT(vdec_parse_open_codecs("bogus", &mask) != 0);

    {
        struct vcu_mtk_video_fmt fmts[MTK_MAX_DEC_CODECS_SUPPORT];
        struct vcu_mtk_codec_framesizes fsizes[MTK_MAX_DEC_CODECS_SUPPORT];
        static const uint32_t want_fourccs[6] = {
            VCU_PIX_FMT_H264,
            VCU_PIX_FMT_HEVC,
            VCU_PIX_FMT_VP9,
            VCU_PIX_FMT_VP8,
            VCU_PIX_FMT_MPEG4,
            VCU_PIX_FMT_H263
        };

        vdec_fill_supported_formats(VDEC_OPEN_CODEC_ALL, fmts);
        vdec_fill_supported_framesizes(VDEC_OPEN_CODEC_ALL, fsizes);
        for (uint32_t c = 0U; c < 6U; c++) {
            TEST_ASSERT(fmts[c].fourcc == want_fourccs[c] && fmts[c].type == MTK_FMT_DEC);
            TEST_ASSERT(fsizes[c].fourcc == want_fourccs[c]);
        }

        static const struct vcu_mtk_video_fmt want_frames[5] = {
            { VCU_PIX_FMT_NV12, MTK_FMT_FRAME, 1U, 0U },
            { VCU_PIX_FMT_YVU420, MTK_FMT_FRAME, 1U, 0U },
            { VCU_PIX_FMT_MM21, MTK_FMT_FRAME, 2U, 0U },
            { VCU_PIX_FMT_MTST, MTK_FMT_FRAME, 1U, 0U },
            { VCU_PIX_FMT_MTSR, MTK_FMT_FRAME, 1U, 0U }
        };

        for (uint32_t c = 0U; c < 5U; c++) {
            TEST_ASSERT(fmts[6U + c].fourcc == want_frames[c].fourcc);
            TEST_ASSERT(fmts[6U + c].type == want_frames[c].type);
            TEST_ASSERT(fmts[6U + c].num_planes == want_frames[c].num_planes);
        }
        TEST_ASSERT(fmts[11].fourcc == 0U && fmts[11].type == 0U &&
                    fmts[11].num_planes == 1U);
    }

    {
        static const uint8_t edge_bs[] = {
            0x00U, 0x00U, 0x00U, 0x00U, 0x01U, 0x67U, 0xAAU, 0x00U, 0x00U,
            0x00U, 0x00U, 0x01U, 0x00U, 0x00U, 0x01U, 0x68U, 0xBBU,
            0x00U, 0x00U, 0x01U, 0x65U, 0xCCU, 0x00U, 0x00U
        };
        struct vdec_h264_nal edge_nals[8];
        uint32_t edge_cnt = vdec_h264_scan_nals(edge_bs, sizeof(edge_bs), edge_nals, 8U);

        TEST_ASSERT(edge_cnt == 3U);
        TEST_ASSERT(edge_nals[0].sc_offset == 1U && edge_nals[0].nal_offset == 5U &&
                    edge_nals[0].nal_size == 2U && edge_nals[0].nal_unit_type == 7U);
        TEST_ASSERT(edge_nals[1].sc_offset == 12U && edge_nals[1].nal_offset == 15U &&
                    edge_nals[1].nal_size == 2U && edge_nals[1].nal_unit_type == 8U);
        TEST_ASSERT(edge_nals[2].sc_offset == 17U && edge_nals[2].nal_offset == 20U &&
                    edge_nals[2].nal_size == 2U && edge_nals[2].nal_unit_type == 5U);
    }

    memset(sps_tbl, 0, sizeof(sps_tbl));
    memset(pps_tbl, 0, sizeof(pps_tbl));

    len += build_test_sps_nal(stream + len, sizeof(stream) - len,
                              100U, 0U, 120U, 68U, 4U, 0U, 4U, true, 2U, 4U);
    len += build_test_pps_nal(stream + len, sizeof(stream) - len,
                              0U, 0U, true, true, true);
    len += build_test_slice_nal(stream + len, sizeof(stream) - len,
                                3U, true, 0U, 2U, 0U, 0U, 0U, true,
                                false, false, 0U, false, -3, 0U, 0U);

    TEST_ASSERT(vdec_h264_scan_nals(stream, len, nals, 8U) == 3U);
    TEST_ASSERT(nals[0].nal_unit_type == VDEC_H264_NAL_SPS);
    TEST_ASSERT(nals[1].nal_unit_type == VDEC_H264_NAL_PPS);
    TEST_ASSERT(nals[2].nal_unit_type == VDEC_H264_NAL_IDR_SLICE);

    TEST_ASSERT(vdec_h264_parse_sps(stream + nals[0].nal_offset, nals[0].nal_size,
                                    &sps_tbl[0]) == 0);
    TEST_ASSERT(sps_tbl[0].profile_idc == 100U);
    TEST_ASSERT(sps_tbl[0].pic_width_in_mbs_minus1 == 119U);
    TEST_ASSERT(sps_tbl[0].pic_height_in_map_units_minus1 == 67U);
    TEST_ASSERT(sps_tbl[0].seq_scaling_matrix_present_flag == 1U);
    TEST_ASSERT(sps_tbl[0].scaling_list_4x4[0][0] == 16U);
    TEST_ASSERT(sps_tbl[0].max_num_reorder_frames == 2U);
    TEST_ASSERT(sps_tbl[0].max_dec_frame_buffering == 4U);

    vdec_h264_compute_stream_info(&sps_tbl[0], VCU_PIX_FMT_NV12, 1U,
                                  &pic, &crop, &dpb_sz, &color, &tpf);
    TEST_ASSERT(pic.pic_w == 1920U && pic.pic_h == 1080U);
    TEST_ASSERT(pic.buf_w == 1920U && pic.buf_h == 1088U);
    TEST_ASSERT(pic.fb_sz[0] == 1920U * 1088U * 3U / 2U);
    TEST_ASSERT(crop.left == 0 && crop.top == 0 && crop.width == 1920U && crop.height == 1080U);
    TEST_ASSERT(dpb_sz == 4U);
    TEST_ASSERT(color.color_primaries == 1U && color.full_range == 0U);
    TEST_ASSERT(tpf.numerator == 2002U && tpf.denominator == 60000U);

    TEST_ASSERT(vdec_h264_parse_pps(stream + nals[1].nal_offset, nals[1].nal_size,
                                    sps_tbl, &pps_tbl[0]) == 0);
    TEST_ASSERT(pps_tbl[0].entropy_coding_mode_flag == 1U);
    TEST_ASSERT(pps_tbl[0].weighted_pred_flag == 1U);
    TEST_ASSERT(pps_tbl[0].transform_8x8_mode_flag == 1U);

    TEST_ASSERT(vdec_h264_parse_slice_header(stream + nals[2].nal_offset, nals[2].nal_size,
                                             sps_tbl, pps_tbl, &sh) == 0);
    TEST_ASSERT(sh.is_idr && sh.slice_type == 2U && sh.slice_qp_delta == -3);
    TEST_ASSERT(sh.slice_alpha_c0_offset_div2 == -1 && sh.slice_beta_offset_div2 == 1);

    {
        struct vdec_h264_dpb dpb;
        struct vdec_h264_dpb_output disp[8];
        struct vdec_h264_dpb_output freed[8];
        struct vdec_h264_ref_lists refs;
        uint32_t dc = 0U;
        uint32_t fc = 0U;
        struct vdec_h264_slice_hdr sh_p;
        struct vdec_h264_slice_hdr sh_b;
        int32_t tp = 0;
        int32_t bp = 0;
        int32_t fp = 0;
        int32_t msb = 0;
        uint32_t fno = 0U;

        vdec_h264_dpb_init(&dpb, 4U, 2U);
        vdec_h264_dpb_commit_frame(&dpb, &sps_tbl[0], &sh, 0, 0, 0, 0, 0, 0U,
                                   101ULL, 0x110000000ULL, 0x110200000ULL, 1000ULL,
                                   disp, &dc, 8U, freed, &fc, 8U);
        TEST_ASSERT(dc == 0U && fc == 0U);

        memset(&sh_p, 0, sizeof(sh_p));
        sh_p.nal_ref_idc = 2U;
        sh_p.slice_type = 0U;
        sh_p.frame_num = 1U;
        sh_p.pic_order_cnt_lsb = 4U;
        vdec_h264_dpb_calc_poc(&dpb, &sps_tbl[0], &sh_p, &tp, &bp, &fp, &msb, &fno);
        TEST_ASSERT(fp == 4);
        vdec_h264_dpb_commit_frame(&dpb, &sps_tbl[0], &sh_p, 1, tp, bp, fp, msb, fno,
                                   102ULL, 0x110400000ULL, 0x110600000ULL, 3000ULL,
                                   disp, &dc, 8U, freed, &fc, 8U);
        TEST_ASSERT(dc == 0U);

        memset(&sh_b, 0, sizeof(sh_b));
        sh_b.nal_ref_idc = 0U;
        sh_b.slice_type = 1U;
        sh_b.frame_num = 2U;
        sh_b.pic_order_cnt_lsb = 2U;
        vdec_h264_dpb_calc_poc(&dpb, &sps_tbl[0], &sh_b, &tp, &bp, &fp, &msb, &fno);
        TEST_ASSERT(fp == 2);
        vdec_h264_dpb_build_ref_lists(&dpb, &sps_tbl[0], &sh_b, fp, &refs);
        TEST_ASSERT(refs.b_l0_cnt == 2U && refs.b_l0[0].dpb_idx == 0U && refs.b_l0[1].dpb_idx == 1U);
        TEST_ASSERT(refs.b_l1_cnt == 2U && refs.b_l1[0].dpb_idx == 1U && refs.b_l1[1].dpb_idx == 0U);

        vdec_h264_dpb_build_ref_lists(&dpb, &sps_tbl[0], &sh_b, 6, &refs);
        TEST_ASSERT(refs.b_l0_cnt == 2U && refs.b_l1_cnt == 2U);
        TEST_ASSERT(refs.b_l0[0].dpb_idx == 1U && refs.b_l0[1].dpb_idx == 0U);
        TEST_ASSERT(refs.b_l1[0].dpb_idx == 0U && refs.b_l1[1].dpb_idx == 1U);

        vdec_h264_dpb_commit_frame(&dpb, &sps_tbl[0], &sh_b, 2, tp, bp, fp, msb, fno,
                                   103ULL, 0x110800000ULL, 0x110A00000ULL, 2000ULL,
                                   disp, &dc, 8U, freed, &fc, 8U);
        TEST_ASSERT(dc == 1U && disp[0].fb_va == 101ULL);

        dc = 0U;
        fc = 0U;
        vdec_h264_dpb_drain(&dpb, true, disp, &dc, 8U, freed, &fc, 8U);
        TEST_ASSERT(dc == 2U && disp[0].fb_va == 103ULL && disp[1].fb_va == 102ULL);
        TEST_ASSERT(fc == 3U);

        struct vdec_h264_sps sps_poc2;
        uint8_t sps2_buf[256];
        size_t sps2_len = build_test_sps_nal(sps2_buf, sizeof(sps2_buf),
                                             66U, 1U, 20U, 15U, 0U, 2U, 2U, false, 0U, 2U);
        TEST_ASSERT(vdec_h264_scan_nals(sps2_buf, sps2_len, nals, 8U) == 1U);
        TEST_ASSERT(vdec_h264_parse_sps(sps2_buf + nals[0].nal_offset, nals[0].nal_size,
                                        &sps_poc2) == 0);
        vdec_h264_dpb_init(&dpb, 2U, 0U);
        sh_p.is_idr = false;
        sh_p.frame_num = 3U;
        sh_p.nal_ref_idc = 2U;
        vdec_h264_dpb_calc_poc(&dpb, &sps_poc2, &sh_p, &tp, &bp, &fp, &msb, &fno);
        TEST_ASSERT(fp == 6);
    }

    printf("[PASS] test_vdec_uapi_and_parser\n");
}

static void test_vdec_h264_hw_lifecycle(void) {
    static uint8_t shmem[VCU_DMEM0_SIZE];
    struct mock_vdec_env ve;
    struct vcu_transport_ops tops;
    struct venc_hw_ops venc_ops;
    struct vdec_hw_ops vdec_ops;
    struct vcu_service svc;
    struct vdec_ap_ipi_query_cap qreq;
    struct vdec_vcu_ipi_query_cap_ack qack;
    struct vdec_ap_ipi_init ireq;
    struct vdec_vcu_ipi_init_ack iack;
    struct vdec_ap_ipi_dec_start sreq;
    struct vdec_ap_ipi_cmd creq;
    struct vdec_vcu_ipi_ack ack;
    struct vdec_vsi *vsi;
    struct share_obj obj;
    uint8_t au[2048];
    size_t au_len;
    uint32_t val = 0U;

    memset(&ve, 0, sizeof(ve));
    mock_env_init(&ve.base, VENC_CODEC_H264);
    ve.expected_vdec_codec_id = VDEC_CODEC_H264;
    ve.next_vdec_iova = 0x150000000ULL;
    ve.slices_before_complete = 1U;

    tops.ctx = &ve.base;
    tops.send_obj = mock_transport_send;
    tops.get_obj = mock_transport_get;
    venc_ops = make_mock_hw_ops(&ve.base, VENC_HW_BACKEND_MMIO);

    memset(&vdec_ops, 0, sizeof(vdec_ops));
    vdec_ops.ctx = &ve;
    vdec_ops.reg_write = mock_vdec_reg_write;
    vdec_ops.reg_read = mock_vdec_reg_read;
    vdec_ops.lock_core = mock_vdec_lock_core;
    vdec_ops.unlock_core = mock_vdec_unlock_core;
    vdec_ops.wait_isr = mock_vdec_wait_isr;
    vdec_ops.check_codec_id = mock_vdec_check_codec_id;
    vdec_ops.alloc_mva = mock_vdec_alloc_mva;
    vdec_ops.free_mva = mock_vdec_free_mva;
    vdec_ops.map_iova = mock_vdec_map_iova;
    vdec_ops.unmap_iova = mock_vdec_unmap_iova;
    vdec_ops.cache_flush = mock_vdec_cache_sync;
    vdec_ops.cache_invalidate = mock_vdec_cache_sync;

    TEST_ASSERT(vcu_service_init_custom_ex(&svc, VCU_MODE_OPEN_ONLY, &tops, &venc_ops,
                                           &vdec_ops, VDEC_OPEN_CODEC_H264,
                                           shmem, sizeof(shmem), 0) == 0);
    TEST_ASSERT(vcu_service_send_init_handshake(&svc, true) == 0);
    TEST_ASSERT(ve.base.init_alive_cnt == 1U && ve.base.last_dec_cap == 16U);

    memset(&qreq, 0, sizeof(qreq));
    qreq.msg_id = AP_IPIMSG_DEC_QUERY_CAP;
    qreq.ctx_id = 3U;
    qreq.ap_inst_addr = 3U;
    qreq.id = GET_PARAM_VDEC_CAP_SUPPORTED_FORMATS;
    obj = make_vdec_share_obj(&qreq, (uint32_t)sizeof(qreq));
    TEST_ASSERT(vcu_service_handle_ipi(&svc, &obj) == 0);
    memcpy(&qack, ve.base.tx_last.share_buf, sizeof(qack));
    TEST_ASSERT(qack.msg_id == VCU_IPIMSG_DEC_QUERY_CAP_DONE && qack.status == 0);
    {
        const struct vcu_mtk_video_fmt *fmts =
            (const struct vcu_mtk_video_fmt *)(uintptr_t)qack.vcu_data_addr;
        TEST_ASSERT(fmts[0].fourcc == VCU_PIX_FMT_H264 && fmts[0].type == MTK_FMT_DEC &&
                    fmts[0].num_planes == 1U);
        TEST_ASSERT(fmts[1].fourcc == VCU_PIX_FMT_NV12 && fmts[1].type == MTK_FMT_FRAME &&
                    fmts[1].num_planes == 1U);
        TEST_ASSERT(fmts[6].fourcc == 0U && fmts[6].type == 0U && fmts[6].num_planes == 1U);
    }

    qreq.id = GET_PARAM_VDEC_CAP_FRAME_SIZES;
    obj = make_vdec_share_obj(&qreq, (uint32_t)sizeof(qreq));
    TEST_ASSERT(vcu_service_handle_ipi(&svc, &obj) == 0);
    memcpy(&qack, ve.base.tx_last.share_buf, sizeof(qack));
    TEST_ASSERT(qack.status == 0);
    {
        const struct vcu_mtk_codec_framesizes *fs =
            (const struct vcu_mtk_codec_framesizes *)(uintptr_t)qack.vcu_data_addr;
        TEST_ASSERT(fs[0].fourcc == VCU_PIX_FMT_H264 && fs[0].stepwise.min_width == 64U &&
                    fs[0].stepwise.max_width == 2560U);
    }

    qreq.id = GET_PARAM_VDEC_CAP_FRAMEINTERVALS;
    obj = make_vdec_share_obj(&qreq, (uint32_t)sizeof(qreq));
    TEST_ASSERT(vcu_service_handle_ipi(&svc, &obj) == 0);
    memcpy(&qack, ve.base.tx_last.share_buf, sizeof(qack));
    TEST_ASSERT(qack.status == 0);

    qreq.id = GET_PARAM_VDEC_CAP_MAX_BUF_INFO;
    obj = make_vdec_share_obj(&qreq, (uint32_t)sizeof(qreq));
    TEST_ASSERT(vcu_service_handle_ipi(&svc, &obj) == 0);
    memcpy(&qack, ve.base.tx_last.share_buf, sizeof(qack));
    TEST_ASSERT(qack.status == 0);

    memset(&ireq, 0, sizeof(ireq));
    ireq.msg_id = AP_IPIMSG_DEC_INIT;
    ireq.ctx_id = 11U;
    ireq.ap_inst_addr = 11U;
    obj = make_vdec_share_obj(&ireq, (uint32_t)sizeof(ireq));
    TEST_ASSERT(vcu_service_handle_ipi(&svc, &obj) == 0);
    memcpy(&iack, ve.base.tx_last.share_buf, sizeof(iack));
    TEST_ASSERT(iack.msg_id == VCU_IPIMSG_DEC_INIT_DONE && iack.status == 0);
    TEST_ASSERT(iack.vcu_inst_addr != 0ULL);
    vsi = (struct vdec_vsi *)(uintptr_t)iack.vcu_inst_addr;

    au_len = 0U;
    au_len += build_test_sps_nal(au + au_len, sizeof(au) - au_len,
                                 100U, 0U, 120U, 68U, 4U, 0U, 4U, true, 1U, 4U);
    au_len += build_test_pps_nal(au + au_len, sizeof(au) - au_len,
                                 0U, 0U, true, true, true);
    au_len += build_test_slice_nal(au + au_len, sizeof(au) - au_len,
                                   3U, true, 0U, 2U, 0U, 0U, 0U, true,
                                   false, false, 0U, false, -2, 0U, 0U);
    ve.ext_bs_ptr = au;
    ve.ext_bs_iova = 0x180000000ULL;
    ve.ext_bs_size = (uint32_t)au_len;

    vsi->dec.bs_dma = ve.ext_bs_iova;
    vsi->dec.vdec_bs_va = 1ULL;
    vsi->dec.vdec_fb_va = 0ULL;
    vsi->dec.fb_num_planes = 0U;
    memset(&sreq, 0, sizeof(sreq));
    sreq.msg_id = AP_IPIMSG_DEC_START;
    sreq.ctx_id = 11U;
    sreq.vcu_inst_addr = iack.vcu_inst_addr;
    sreq.data[0] = (uint32_t)au_len;
    sreq.data[1] = 65536U;
    obj = make_vdec_share_obj(&sreq, (uint32_t)sizeof(sreq));
    TEST_ASSERT(vcu_service_handle_ipi(&svc, &obj) == 0);
    memcpy(&ack, ve.base.tx_last.share_buf, sizeof(ack));
    TEST_ASSERT(ack.msg_id == VCU_IPIMSG_DEC_START_DONE && ack.status == 0);
    TEST_ASSERT(vsi->dec.vdec_changed_info == VDEC_RES_CHANGE);
    TEST_ASSERT(vsi->pic.pic_w == 1920U && vsi->pic.pic_h == 1080U);
    TEST_ASSERT(vsi->pic.buf_w == 1920U && vsi->pic.buf_h == 1088U);
    TEST_ASSERT(vsi->dec.dpb_sz == 4U);
    TEST_ASSERT(vsi->list_free_bs.count == 0U);
    TEST_ASSERT(ve.lock_core_cnt == 0U && ve.vdec_write_cnt == 0U);

    vsi->dec.vdec_bs_va = 1ULL;
    vsi->dec.vdec_fb_va = 1ULL;
    vsi->dec.fb_num_planes = 1U;
    vsi->dec.fb_dma[0] = 0x190000000ULL;
    vsi->dec.timestamp = 10000ULL;
    ve.vdec_write_cnt = 0U;
    ve.slices_run_this_frame = 0U;
    TEST_ASSERT(vcu_service_handle_ipi(&svc, &obj) == 0);
    memcpy(&ack, ve.base.tx_last.share_buf, sizeof(ack));
    TEST_ASSERT(ack.status == 0);
    TEST_ASSERT(ve.lock_core_cnt == 1U && ve.unlock_core_cnt == 1U && ve.wait_isr_cnt == 1U);
    TEST_ASSERT(!ve.saw_irq_clr_write);
    TEST_ASSERT(ve.active_mva_cnt == 5U);
    TEST_ASSERT(mock_vdec_find_write(&ve, VDEC_MC_OFF + 0x220U, true, &val) && val == 1U);
    TEST_ASSERT(mock_vdec_find_write(&ve, VDEC_MC_OFF + 0x224U, true, &val) &&
                val == (0x90000000U >> 9));
    TEST_ASSERT(mock_vdec_find_write(&ve, VDEC_MC_OFF + 0x228U, true, &val) &&
                val == ((0x90000000U + 1920U * 1088U) >> 8));
    TEST_ASSERT(mock_vdec_find_write(&ve, VDEC_AVCVLD_OFF + 0x234U, true, &val) && val == 1U);
    TEST_ASSERT(mock_vdec_find_write(&ve, VDEC_AVCVLD_OFF + 0x238U, true, &val) && val == 1U);
    TEST_ASSERT(mock_vdec_find_write(&ve, VDEC_AVCVLD_OFF + 0x09CU, true, &val) &&
                (val & 0x7FU) == ((uint32_t)(-2) & 0x7FU) &&
                ((val >> 19) & 1U) == 1U && ((val >> 17) & 3U) == 3U);
    TEST_ASSERT(mock_vdec_find_write(&ve, VDEC_REG_MISC_CLK_CFG0, true, &val) && val == 0xF7U);
    TEST_ASSERT(mock_vdec_find_write(&ve, VDEC_REG_MISC_CLK_CFG1, true, &val) && val == 0x53220180U);
    TEST_ASSERT(vsi->list_free_bs.count == 1U && vsi->list_free_bs.vdec_bs_va_list[0] == 1ULL);

    au_len = build_test_slice_nal(au, sizeof(au), 2U, false, 0U, 0U, 0U, 1U, 4U,
                                  true, false, true, 0U, true, 1, 0U, 0U);
    ve.ext_bs_size = (uint32_t)au_len;
    vsi->dec.vdec_bs_va = 2ULL;
    vsi->dec.vdec_fb_va = 2ULL;
    vsi->dec.fb_dma[0] = 0x191000000ULL;
    vsi->dec.timestamp = 30000ULL;
    sreq.data[0] = (uint32_t)au_len;
    obj = make_vdec_share_obj(&sreq, (uint32_t)sizeof(sreq));
    ve.vdec_write_cnt = 0U;
    ve.slices_run_this_frame = 0U;
    TEST_ASSERT(vcu_service_handle_ipi(&svc, &obj) == 0);
    TEST_ASSERT(ve.active_mva_cnt == 6U);
    TEST_ASSERT(mock_vdec_find_write(&ve, VDEC_AVCVLD_OFF + 0x22CU, true, &val) && val == 1U);
    TEST_ASSERT(mock_vdec_find_write(&ve, VDEC_AVCVLD_OFF + 0x230U, true, &val) && val == 1U);
    TEST_ASSERT(mock_vdec_find_write(&ve, VDEC_MC_OFF + 0x3DCU, true, &val) && val == 0x90000000U);

    au_len = build_test_slice_nal(au, sizeof(au), 0U, false, 0U, 1U, 0U, 2U, 2U,
                                  true, true, false, 0U, false, 0, 0U, 0U);
    ve.ext_bs_size = (uint32_t)au_len;
    vsi->dec.vdec_bs_va = 3ULL;
    vsi->dec.vdec_fb_va = 3ULL;
    vsi->dec.fb_dma[0] = 0x192000000ULL;
    vsi->dec.timestamp = 20000ULL;
    sreq.data[0] = (uint32_t)au_len;
    obj = make_vdec_share_obj(&sreq, (uint32_t)sizeof(sreq));
    ve.vdec_write_cnt = 0U;
    ve.slices_run_this_frame = 0U;
    TEST_ASSERT(vcu_service_handle_ipi(&svc, &obj) == 0);
    TEST_ASSERT(ve.active_mva_cnt == 7U);
    TEST_ASSERT(mock_vdec_find_write(&ve, VDEC_AVCVLD_OFF + 0x098U, true, &val) &&
                ((val >> 19) & 1U) == 1U && ((val >> 13) & 0xFU) == 1U);
    TEST_ASSERT(mock_vdec_find_write(&ve, VDEC_MC_OFF + 0x45CU, true, &val) && val == 0x90000000U);
    TEST_ASSERT(mock_vdec_find_write(&ve, VDEC_MC_OFF + 0x4DCU, true, &val) && val == 0x91000000U);
    TEST_ASSERT(vsi->list_disp.count == 2U);
    TEST_ASSERT(vsi->list_disp.fb_list[0].vdec_fb_va == 1ULL);
    TEST_ASSERT(vsi->list_disp.fb_list[1].vdec_fb_va == 3ULL);
    TEST_ASSERT(vsi->list_free.count == 1U && vsi->list_free.fb_list[0].vdec_fb_va == 3ULL);

    {
        uint32_t saved_d0 = sreq.data[0];
        uint32_t prev_mvas = ve.active_mva_cnt;
        uint32_t prev_locks = ve.lock_core_cnt;

        sreq.data[0] = 0xFFFFFC00U;
        obj = make_vdec_share_obj(&sreq, (uint32_t)sizeof(sreq));
        TEST_ASSERT(vcu_service_handle_ipi(&svc, &obj) == 0);
        memcpy(&ack, ve.base.tx_last.share_buf, sizeof(ack));
        TEST_ASSERT(ack.status == VDEC_IPI_MSG_STATUS_FAIL);

        sreq.data[0] = 0xFFFFF800U;
        obj = make_vdec_share_obj(&sreq, (uint32_t)sizeof(sreq));
        TEST_ASSERT(vcu_service_handle_ipi(&svc, &obj) == 0);
        memcpy(&ack, ve.base.tx_last.share_buf, sizeof(ack));
        TEST_ASSERT(ack.status == VDEC_IPI_MSG_STATUS_FAIL);

        TEST_ASSERT(ve.active_mva_cnt == prev_mvas);
        TEST_ASSERT(ve.lock_core_cnt == prev_locks);
        sreq.data[0] = saved_d0;
    }

    au_len = 0U;
    au_len += build_test_slice_nal(au + au_len, sizeof(au) - au_len,
                                   2U, false, 0U, 0U, 0U, 2U, 6U,
                                   true, false, false, 0U, true, 0, 0U, 0U);
    au_len += build_test_slice_nal(au + au_len, sizeof(au) - au_len,
                                   2U, false, 40U, 0U, 0U, 2U, 6U,
                                   true, false, false, 0U, true, 0, 0U, 0U);
    ve.ext_bs_size = (uint32_t)au_len;
    ve.slices_before_complete = 2U;
    ve.slices_run_this_frame = 0U;
    ve.vdec_write_cnt = 0U;
    vsi->dec.vdec_bs_va = 4ULL;
    vsi->dec.vdec_fb_va = 4ULL;
    vsi->dec.fb_dma[0] = 0x193000000ULL;
    sreq.data[0] = (uint32_t)au_len;
    obj = make_vdec_share_obj(&sreq, (uint32_t)sizeof(sreq));
    TEST_ASSERT(vcu_service_handle_ipi(&svc, &obj) == 0);
    TEST_ASSERT(ve.slices_run_this_frame == 2U);
    TEST_ASSERT(mock_vdec_find_write(&ve, VDEC_AVCVLD_OFF + 0x08CU, false, &val) && (val & 0x1FFFU) == 0U);
    TEST_ASSERT(mock_vdec_find_write(&ve, VDEC_AVCVLD_OFF + 0x08CU, true, &val) && (val & 0x1FFFU) == 40U);

    ve.slices_before_complete = 1U;
    ve.inject_isr_status = -1;
    ve.slices_run_this_frame = 0U;
    vsi->dec.vdec_bs_va = 5ULL;
    vsi->dec.vdec_fb_va = 5ULL;
    obj = make_vdec_share_obj(&sreq, (uint32_t)sizeof(sreq));
    TEST_ASSERT(vcu_service_handle_ipi(&svc, &obj) == 0);
    memcpy(&ack, ve.base.tx_last.share_buf, sizeof(ack));
    TEST_ASSERT(ack.status == VDEC_IPI_MSG_STATUS_FAIL);
    TEST_ASSERT(ve.lock_core_cnt == ve.unlock_core_cnt);
    TEST_ASSERT(vsi->dec.error_code[MTK_VDEC_CORE] != 0U);
    ve.inject_isr_status = 0;

    memset(&creq, 0, sizeof(creq));
    creq.msg_id = AP_IPIMSG_DEC_RESET;
    creq.ctx_id = 11U;
    creq.vcu_inst_addr = iack.vcu_inst_addr;
    creq.drain_type = VDEC_DRAIN_EOS;
    obj = make_vdec_share_obj(&creq, (uint32_t)sizeof(creq));
    uint32_t disp_before_drain = vsi->list_disp.count;
    TEST_ASSERT(vcu_service_handle_ipi(&svc, &obj) == 0);
    TEST_ASSERT(vsi->list_disp.count == disp_before_drain + 1U);

    au_len = 0U;
    au_len += build_test_sps_nal(au + au_len, sizeof(au) - au_len,
                                 100U, 0U, 80U, 45U, 0U, 0U, 2U, false, 0U, 2U);
    au_len += build_test_pps_nal(au + au_len, sizeof(au) - au_len,
                                 0U, 0U, true, false, false);
    au_len += build_test_slice_nal(au + au_len, sizeof(au) - au_len,
                                   3U, true, 0U, 2U, 0U, 0U, 0U, true,
                                   false, false, 0U, false, 0, 0U, 0U);
    ve.ext_bs_size = (uint32_t)au_len;
    vsi->dec.vdec_bs_va = 6ULL;
    vsi->dec.vdec_fb_va = 6ULL;
    vsi->dec.fb_dma[0] = 0x194000000ULL;
    sreq.data[0] = (uint32_t)au_len;
    obj = make_vdec_share_obj(&sreq, (uint32_t)sizeof(sreq));
    TEST_ASSERT(vcu_service_handle_ipi(&svc, &obj) == 0);
    TEST_ASSERT(vsi->dec.vdec_changed_info == VDEC_RES_CHANGE);
    TEST_ASSERT(vsi->pic.pic_w == 1280U && vsi->pic.pic_h == 720U);
    TEST_ASSERT(vsi->pic.buf_w == 1280U && vsi->pic.buf_h == 736U);
    TEST_ASSERT(vsi->dec.dpb_sz == 2U);

    ve.slices_run_this_frame = 0U;
    TEST_ASSERT(vcu_service_handle_ipi(&svc, &obj) == 0);
    TEST_ASSERT(vsi->dec.vdec_changed_info == VDEC_NO_CHANGE);

    creq.drain_type = VDEC_FLUSH;
    obj = make_vdec_share_obj(&creq, (uint32_t)sizeof(creq));
    uint32_t disp_before_flush = vsi->list_disp.count;
    TEST_ASSERT(vcu_service_handle_ipi(&svc, &obj) == 0);
    TEST_ASSERT(vsi->list_disp.count == disp_before_flush);

    creq.msg_id = AP_IPIMSG_DEC_DEINIT;
    obj = make_vdec_share_obj(&creq, (uint32_t)sizeof(creq));
    TEST_ASSERT(vcu_service_handle_ipi(&svc, &obj) == 0);
    memcpy(&ack, ve.base.tx_last.share_buf, sizeof(ack));
    TEST_ASSERT(ack.msg_id == VCU_IPIMSG_DEC_DEINIT_DONE && ack.status == 0);
    TEST_ASSERT(ve.active_mva_cnt == 0U);
    TEST_ASSERT(!ve.saw_irq_clr_write);

    vcu_service_deinit(&svc);
    mock_env_destroy(&ve.base);
    printf("[PASS] test_vdec_h264_hw_lifecycle\n");
}

int main(int argc, char **argv) {
    const char *dump_dir = NULL;

    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--dump-dir") == 0 && i + 1 < argc) {
            dump_dir = argv[++i];
        }
    }

    test_wire_abi();
    test_bitstream_headers(dump_dir);
    test_rate_control();
    test_venc_lifecycle_all();
    test_daemon_dispatch_and_fuzz();
    test_regression_gce_and_instances();
    test_regression_hw_validation_and_regs();
    test_regression_ipc_and_daemon();
    test_regression_final_review_s1s();
    test_vdec_uapi_and_parser();
    test_vdec_h264_hw_lifecycle();

    printf("ALL VCU-OPEN HOST TESTS PASSED\n");
    return 0;
}
