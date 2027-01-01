/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (C) 2026 iKKO MindOne Open VCU Project */

#ifndef VCU_OPEN_VENC_MT6789_HW_H
#define VCU_OPEN_VENC_MT6789_HW_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "vcu_uapi.h"
#include "venc_bitstream.h"
#include "venc_rc.h"

#ifdef __cplusplus
extern "C" {
#endif

#define VENC_REG_HW_MODE_SEL 0x0000U
#define VENC_REG_ENC_INFO 0x0004U
#define VENC_REG_ENC_INFO_2 0x0008U
#define VENC_REG_ENC_INFO_3 0x000cU
#define VENC_REG_FRM_TYPE 0x0010U
#define VENC_REG_FRM_NUM 0x0014U
#define VENC_REG_POC 0x0018U
#define VENC_REG_IDR_FRM_NUM 0x001cU
#define VENC_REG_REF_DIST 0x0020U
#define VENC_REG_PIC_SIZE 0x0024U
#define VENC_REG_SRC_FMT 0x0028U
#define VENC_REG_MB_CTU_CNT 0x002cU
#define VENC_REG_PROFILE_LEVEL 0x0030U
#define VENC_REG_HEVC_SLICE_CFG 0x0038U
#define VENC_REG_RC_CTRL 0x0048U
#define VENC_REG_RC_PARAM 0x004cU
#define VENC_REG_QP_RANGE 0x0050U
#define VENC_REG_AQ_CFG 0x0054U
#define VENC_REG_CMD_TRIGGER 0x0058U
#define VENC_REG_IRQ_STATUS 0x005cU
#define VENC_REG_IRQ_ACK 0x0060U
#define VENC_REG_BS_ADDR 0x0064U
#define VENC_REG_BS_SIZE 0x0068U
#define VENC_REG_SRC_Y_ADDR 0x006cU
#define VENC_REG_SRC_U_ADDR 0x0070U
#define VENC_REG_REF_LUMA_ADDR 0x0074U
#define VENC_REG_REF_CHROMA_ADDR 0x0078U
#define VENC_REG_REC_LUMA_ADDR 0x007cU
#define VENC_REG_REC_CHROMA_ADDR 0x0080U
#define VENC_REG_MV1_ADDR 0x0084U
#define VENC_REG_MV2_ADDR 0x0088U
#define VENC_REG_RCPU_CODE_ADDR 0x008cU
#define VENC_REG_RCPU_INFO_ADDR 0x0090U
#define VENC_REG_SRC_V_ADDR 0x0094U
#define VENC_REG_BS_BYTE_CNT 0x0098U
#define VENC_REG_IRQ_EN 0x00a4U
#define VENC_REG_SW_RESET 0x00a8U
#define VENC_REG_RC_RESET 0x00e4U
#define VENC_REG_START 0x00ecU
#define VENC_REG_NONREF_CNT 0x0124U
#define VENC_REG_SLICE_CTRL 0x0128U
#define VENC_REG_SMI_ULTRA 0x012cU
#define VENC_REG_GCE_IRQ_CFG 0x0130U
#define VENC_REG_CORE_CFG 0x013cU
#define VENC_REG_ARGB_CSC 0x0144U
#define VENC_REG_GOP_IDX 0x016cU
#define VENC_REG_HEVC_CLK_0 0x0180U
#define VENC_REG_HEVC_CLK_1 0x0184U
#define VENC_REG_HEVC_FPS 0x0190U
#define VENC_REG_HEVC_CLK_2 0x0194U
#define VENC_REG_CROP_EN 0x01c0U
#define VENC_REG_CROP_DIM 0x01c4U
#define VENC_REG_ARGB_FMT 0x01ecU
#define VENC_REG_ARGB_PITCH 0x01f0U
#define VENC_REG_GCE_CTRL 0x1030U
#define VENC_REG_HEVC_DIM_114C 0x114cU
#define VENC_REG_HEVC_CROP_1150 0x1150U
#define VENC_REG_HEVC_PIC_1154 0x1154U
#define VENC_REG_HEVC_DIM_115C 0x115cU
#define VENC_REG_CORE_DIST 0x1168U
#define VENC_REG_RCPU_WORK_ADDR 0x1170U
#define VENC_REG_SMI_BURST_0 0x11a0U
#define VENC_REG_CORE_ID 0x11c0U
#define VENC_REG_CORE_FRM_DELTA 0x11c4U
#define VENC_REG_AQ_EXT 0x11c8U
#define VENC_REG_HEVC_SAO 0x11ccU
#define VENC_REG_EXT_204 0x1204U
#define VENC_REG_HEVC_FIXED_QP 0x1240U
#define VENC_REG_AFBC_MODE 0x1268U
#define VENC_REG_SMI_BURST_1 0x129cU
#define VENC_REG_HEVC_PREULTRA 0x12b0U

#define VENC_MODE_SEL_H264_CQP_BASE 0x0200bf60U
#define VENC_MODE_SEL_HEVC_CQP_BASE 0x0200ffe5U
#define VENC_MODE_SEL_RC_ENABLE_BIT (1U << 4)
#define VENC_MODE_SEL_RCPU_BITS_MASK 0x0de00000U
#define VENC_MODE_SEL_FIRST_FRAME_BIT (1U << 19)

#define VENC_IRQ_STATUS_SPS 0x01U
#define VENC_IRQ_STATUS_PPS 0x02U
#define VENC_IRQ_STATUS_FRM 0x04U
#define VENC_IRQ_STATUS_DRAM 0x08U
#define VENC_IRQ_STATUS_PAUSE 0x10U
#define VENC_IRQ_STATUS_SWITCH 0x20U
#define VENC_IRQ_STATUS_VPS 0x80U

#define VENC_IRQ_EN_H264_MMIO 0x3fU
#define VENC_IRQ_EN_HEVC_MMIO 0xbfU

#define VENC_CMD_ENCODE_SPS 0x01U
#define VENC_CMD_ENCODE_PPS 0x02U
#define VENC_CMD_ENCODE_FRAME 0x04U
#define VENC_CMD_ENCODE_VPS 0x20U

enum venc_hw_codec {
    VENC_HW_CODEC_NONE = 0,
    VENC_HW_CODEC_H264 = 1,
    VENC_HW_CODEC_HEVC = 2
};

enum venc_hw_backend_type {
    VENC_HW_BACKEND_MMIO = 0,
    VENC_HW_BACKEND_GCE = 1
};

struct venc_mva_buf {
    uint64_t iova;
    uint64_t va_id;
    void *cpu_va;
    uint32_t size;
};

struct venc_pa_buf {
    uint64_t pa;
    uint64_t va_id;
    void *cpu_va;
    uint32_t size;
};

struct venc_hw_ops {
    void *ctx;
    enum venc_hw_backend_type backend;
    int (*power_on)(void *ctx, uint64_t ap_inst_addr, uint32_t ctx_id, uint32_t core_id);
    int (*power_off)(void *ctx, uint64_t ap_inst_addr, uint32_t ctx_id, uint32_t core_id);
    void (*reg_write)(void *ctx, uint32_t offset, uint32_t value);
    uint32_t (*reg_read)(void *ctx, uint32_t offset);
    int (*wait_isr)(void *ctx, uint64_t ap_inst_addr, uint32_t ctx_id,
                    uint32_t core_id, uint32_t *out_irq_status, uint32_t *out_timeout);
    int (*gce_flush_and_wait)(void *ctx, uint64_t gce_handle, uint32_t flush_order,
                              const struct gce_cmds *cmds, uint32_t core_id);
    int (*alloc_mva)(void *ctx, uint32_t size, bool map_cpu, struct venc_mva_buf *out);
    void (*free_mva)(void *ctx, struct venc_mva_buf *buf);
    int (*alloc_pa_page)(void *ctx, struct venc_pa_buf *out);
    void (*free_pa_page)(void *ctx, struct venc_pa_buf *buf);
    void *(*map_io_iova)(void *ctx, uint64_t iova, uint32_t size, bool cacheable);
    void (*unmap_io_iova)(void *ctx, void *va, uint32_t size);
    int (*cache_flush)(void *ctx, uint64_t iova, uint32_t size);
    int (*cache_invalidate)(void *ctx, uint64_t iova, uint32_t size);
    int (*get_next_bs_buf)(void *ctx, uint64_t ap_inst_addr, uint32_t ctx_id,
                           uint64_t *out_bs_dma, uint32_t *out_bs_size);
};

struct venc_mt6789_enc {
    const struct venc_hw_ops *ops;
    enum venc_hw_codec codec;
    uint64_t ap_inst_addr;
    uint32_t ctx_id;
    uint64_t gce_handle;
    uint32_t gce_flush_order;

    uint32_t pic_w;
    uint32_t pic_h;
    uint32_t buf_w;
    uint32_t buf_h;
    uint32_t yuv_fmt;
    uint32_t framerate;
    uint32_t gop_size;
    uint32_t intra_period;
    bool prepend_header;

    uint8_t h264_profile_idc;
    uint8_t h264_level_idc;
    bool h264_constrained_baseline;
    bool h264_constrained_high;
    bool h264_cabac;
    bool h264_transform_8x8;

    uint8_t hevc_profile_code;
    uint8_t hevc_level_code;
    uint8_t hevc_level_idc;
    uint8_t hevc_tier_flag;

    struct vcu_color_desc color_desc;
    bool has_color_desc;

    struct venc_rc_state rc;
    struct venc_mva_buf rec_luma[2];
    struct venc_mva_buf rec_chroma[2];
    struct venc_mva_buf mv_buf[2];
    struct venc_pa_buf gce_bs_cnt_page;
    struct gce_cmds *gce_cmds;
    bool work_bufs_ready;
    bool configured;

    uint32_t ref_parity;
    uint32_t frame_num;
    uint32_t poc;
    uint32_t idr_frame_num;
    uint32_t idr_id;
    uint64_t encoded_frames;

    uint8_t cached_hdr[256];
    size_t cached_hdr_len;
    bool hdr_valid;
    uint8_t *prepend_scratch;
    uint32_t prepend_scratch_cap;
};

struct venc_frame_io {
    uint64_t src_dma[3];
    uint32_t src_size[3];
    uint32_t src_offset[3];
    uint32_t num_planes;
    uint64_t bs_dma;
    uint32_t bs_capacity;
};

struct venc_frame_result {
    uint32_t bs_bytes;
    bool is_key_frame;
    bool is_bs_full;
    bool timed_out;
    uint32_t used_qp;
};

int venc_mt6789_init(struct venc_mt6789_enc *enc,
                     const struct venc_hw_ops *ops,
                     enum venc_hw_codec codec,
                     uint64_t ap_inst_addr,
                     uint32_t ctx_id);

int venc_mt6789_configure(struct venc_mt6789_enc *enc,
                          const struct venc_vcu_config *cfg,
                          uint32_t out_sizeimage[VENC_VIDEO_MAX_PLANES]);

int venc_mt6789_set_param(struct venc_mt6789_enc *enc,
                          uint32_t param_id,
                          const uint32_t *data,
                          uint32_t data_item,
                          const struct venc_vcu_config *cfg);

int venc_mt6789_encode_header(struct venc_mt6789_enc *enc,
                              uint64_t bs_dma,
                              uint32_t bs_capacity,
                              uint32_t *out_bytes);

int venc_mt6789_encode_frame(struct venc_mt6789_enc *enc,
                             const struct venc_frame_io *io,
                             struct venc_frame_result *res);

void venc_mt6789_deinit(struct venc_mt6789_enc *enc);

uint32_t venc_mt6789_source_scan_type(uint32_t yuv_fmt);

#ifdef __cplusplus
}
#endif

#endif
