/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (C) 2026 iKKO MindOne Open VCU Project */

#ifndef VCU_OPEN_VCU_UAPI_H
#define VCU_OPEN_VCU_UAPI_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define VCU_DEVICE_PATH_DEFAULT "/dev/vcu"
#define VCU_FW_VERSION_STR "0.2.14"

#define SHARE_BUF_SIZE 64U
#define VCODEC_CMDQ_CMD_MAX 2048U
#define LOG_PROPERTY_SIZE 1024U

#define VCU_DMEM0_SIZE 0x80000UL
#define MAP_SHMEM_ALLOC_BASE 0x80000000UL
#define MAP_SHMEM_COMMIT_BASE 0x88000000UL
#define MAP_SHMEM_MM_BASE 0x2000000000UL
#define MAP_SHMEM_MM_CACHEABLE_BASE 0x4000000000UL
#define MAP_SHMEM_PA_BASE 0x8000000000UL

#define MAP_TYPE_SHMEM_NONE 0U
#define MAP_TYPE_SHMEM_MM 1U
#define MAP_TYPE_SHMEM_MM_CACHEABLE 2U

#define VCU_SET_OBJECT 0x40487600UL
#define VCU_MVA_ALLOCATION 0xc0207601UL
#define VCU_MVA_FREE 0xc0207602UL
#define VCU_CACHE_FLUSH_ALL 0xc0207603UL
#define VCU_CACHE_FLUSH_BUFF 0xc0207604UL
#define VCU_CACHE_INVALIDATE_BUFF 0xc0207605UL
#define VCU_PA_ALLOCATION 0xc0207606UL
#define VCU_PA_FREE 0xc0207607UL
#define VCU_GCE_SET_CMD_FLUSH 0x40207608UL
#define VCU_GCE_WAIT_CALLBACK 0x40107609UL
#define VCU_GET_OBJECT 0xc048760aUL
#define VCU_GET_LOG_OBJECT 0x4404760bUL
#define VCU_SET_LOG_OBJECT 0x4404760cUL
#define VCU_SET_MMAP_TYPE 0x4010760dUL

#define MTK_VENC_HW_BASE_PHYS 0x17020000UL
#define MTK_VENC_HW_REG_SIZE 0x2000UL
#define MTK_VDEC_HW_BASE_PHYS 0x16000000UL
#define MTK_VDEC_HW_REG_SIZE 0x40000UL

#define MTK_MAX_ENC_CODECS_SUPPORT 64U
#define MTK_MAX_DEC_CODECS_SUPPORT 128U
#define VENC_VIDEO_MAX_PLANES 8U
#define VDEC_VIDEO_MAX_PLANES 8U
#define VENC_MAX_FB_NUM 64U
#define DEC_MAX_FB_NUM 64U
#define DEC_MAX_BS_NUM 64U
#define MTK_VENC_HW_NUM 3U
#define MTK_VDEC_HW_NUM 4U
#define MTK_VENC_MULTIPLEX_RECORD_PARAM_SZ 10U
#define VDEC_HDR10_PLUS_MAX_SIZE 128U
#define VDEC_BW_COUNT 5U

#define VCU_FOURCC(a, b, c, d) \
    ((uint32_t)(uint8_t)(a) | ((uint32_t)(uint8_t)(b) << 8) | \
     ((uint32_t)(uint8_t)(c) << 16) | ((uint32_t)(uint8_t)(d) << 24))

#define VCU_PIX_FMT_NV12M VCU_FOURCC('N', 'M', '1', '2')
#define VCU_PIX_FMT_NV21M VCU_FOURCC('N', 'M', '2', '1')
#define VCU_PIX_FMT_YUV420M VCU_FOURCC('Y', 'M', '1', '2')
#define VCU_PIX_FMT_YVU420M VCU_FOURCC('Y', 'M', '2', '1')
#define VCU_PIX_FMT_YUV420 VCU_FOURCC('Y', 'U', '1', '2')
#define VCU_PIX_FMT_YVU420 VCU_FOURCC('Y', 'V', '1', '2')
#define VCU_PIX_FMT_NV12 VCU_FOURCC('N', 'V', '1', '2')
#define VCU_PIX_FMT_NV21 VCU_FOURCC('N', 'V', '2', '1')
#define VCU_PIX_FMT_BGR24 VCU_FOURCC('B', 'G', 'R', '3')
#define VCU_PIX_FMT_RGB24 VCU_FOURCC('R', 'G', 'B', '3')
#define VCU_PIX_FMT_ABGR32 VCU_FOURCC('A', 'R', '2', '4')
#define VCU_PIX_FMT_ARGB32 VCU_FOURCC('B', 'A', '2', '4')
#define VCU_PIX_FMT_BGR32 VCU_FOURCC('B', 'G', 'R', '4')
#define VCU_PIX_FMT_RGB32 VCU_FOURCC('R', 'G', 'B', '4')
#define VCU_PIX_FMT_H264 VCU_FOURCC('H', '2', '6', '4')
#define VCU_PIX_FMT_HEVC VCU_FOURCC('H', 'E', 'V', 'C')
#define VCU_PIX_FMT_H265 VCU_FOURCC('H', '2', '6', '5')
#define VCU_PIX_FMT_HEIF VCU_FOURCC('H', 'E', 'I', 'F')
#define VCU_PIX_FMT_VP8 VCU_FOURCC('V', 'P', '8', '0')
#define VCU_PIX_FMT_VP9 VCU_FOURCC('V', 'P', '9', '0')
#define VCU_PIX_FMT_MPEG4 VCU_FOURCC('M', 'P', 'G', '4')
#define VCU_PIX_FMT_H263 VCU_FOURCC('H', '2', '6', '3')
#define VCU_PIX_FMT_MM21 VCU_FOURCC('M', 'M', '2', '1')
#define VCU_PIX_FMT_M21S VCU_FOURCC('M', '2', '1', 'S')
#define VCU_PIX_FMT_MTST VCU_FOURCC('M', 'T', 'S', 'T')
#define VCU_PIX_FMT_MTSR VCU_FOURCC('M', 'T', 'S', 'R')

#define VCU_V4L2_H264_PROFILE_BASELINE 0U
#define VCU_V4L2_H264_PROFILE_CONSTRAINED_BASELINE 1U
#define VCU_V4L2_H264_PROFILE_MAIN 2U
#define VCU_V4L2_H264_PROFILE_HIGH 4U
#define VCU_V4L2_H264_PROFILE_CONSTRAINED_HIGH 17U

#define VCU_V4L2_H264_LEVEL_5_1 15U

#define VCU_V4L2_HEVC_PROFILE_MAIN 0U
#define VCU_V4L2_HEVC_PROFILE_MAIN_STILL 1U
#define VCU_V4L2_HEVC_PROFILE_MAIN_10 2U

#define VCU_V4L2_HEVC_LEVEL_1 0U
#define VCU_V4L2_HEVC_LEVEL_2 1U
#define VCU_V4L2_HEVC_LEVEL_2_1 2U
#define VCU_V4L2_HEVC_LEVEL_3 3U
#define VCU_V4L2_HEVC_LEVEL_3_1 4U
#define VCU_V4L2_HEVC_LEVEL_4 5U
#define VCU_V4L2_HEVC_LEVEL_4_1 6U
#define VCU_V4L2_HEVC_LEVEL_5 7U
#define VCU_V4L2_HEVC_LEVEL_5_1 8U
#define VCU_V4L2_HEVC_LEVEL_5_2 9U
#define VCU_V4L2_HEVC_LEVEL_6 10U
#define VCU_V4L2_HEVC_LEVEL_6_1 11U
#define VCU_V4L2_HEVC_LEVEL_6_2 12U

#define VCU_MTK_HEVC_PROFILE_MAIN 1U
#define VCU_MTK_HEVC_PROFILE_MAIN_10 2U
#define VCU_MTK_HEVC_PROFILE_MAIN_STILL 4U

#define VCU_MTK_HEVC_LEVEL_1_MAIN 2U
#define VCU_MTK_HEVC_LEVEL_1_HIGH 3U
#define VCU_MTK_HEVC_LEVEL_2_MAIN 8U
#define VCU_MTK_HEVC_LEVEL_2_HIGH 9U
#define VCU_MTK_HEVC_LEVEL_2_1_MAIN 10U
#define VCU_MTK_HEVC_LEVEL_2_1_HIGH 11U
#define VCU_MTK_HEVC_LEVEL_3_MAIN 13U
#define VCU_MTK_HEVC_LEVEL_3_HIGH 14U
#define VCU_MTK_HEVC_LEVEL_3_1_MAIN 15U
#define VCU_MTK_HEVC_LEVEL_3_1_HIGH 16U
#define VCU_MTK_HEVC_LEVEL_4_MAIN 18U
#define VCU_MTK_HEVC_LEVEL_4_HIGH 19U
#define VCU_MTK_HEVC_LEVEL_4_1_MAIN 20U
#define VCU_MTK_HEVC_LEVEL_4_1_HIGH 21U
#define VCU_MTK_HEVC_LEVEL_5_MAIN 23U
#define VCU_MTK_HEVC_LEVEL_5_HIGH 24U
#define VCU_MTK_HEVC_LEVEL_5_1_MAIN 25U
#define VCU_MTK_HEVC_LEVEL_5_1_HIGH 26U
#define VCU_MTK_HEVC_LEVEL_5_2_MAIN 27U
#define VCU_MTK_HEVC_LEVEL_5_2_HIGH 28U
#define VCU_MTK_HEVC_LEVEL_6_MAIN 29U
#define VCU_MTK_HEVC_LEVEL_6_HIGH 30U
#define VCU_MTK_HEVC_LEVEL_6_1_MAIN 31U
#define VCU_MTK_HEVC_LEVEL_6_1_HIGH 32U
#define VCU_MTK_HEVC_LEVEL_6_2_MAIN 33U
#define VCU_MTK_HEVC_LEVEL_6_2_HIGH 34U

#define VCU_V4L2_BITRATE_MODE_VBR 0U
#define VCU_V4L2_BITRATE_MODE_CBR 1U
#define VCU_V4L2_BITRATE_MODE_CQ 2U

#define VENC_FLAG_ENCODE_TIMEOUT 0x00000001U

enum vcu_ipi_id {
    IPI_VCU_INIT = 0,
    IPI_VDEC_COMMON = 1,
    IPI_VDEC_RESOURCE = 2,
    IPI_VENC_COMMON = 3,
    IPI_MAX = 20
};

enum vcu_codec_ipi_type {
    VCU_VDEC = 0,
    VCU_VENC = 1,
    VCU_RESOURCE = 2
};

enum vcu_gce_cmd_id {
    GCE_CMD_READ = 0,
    GCE_CMD_WRITE = 1,
    GCE_CMD_POLL_REG = 2,
    GCE_CMD_WAIT_EVENT = 3,
    GCE_CMD_MEM_MV = 4,
    GCE_CMD_POLL_ADDR = 5,
    GCE_CMD_SEC_WRITE = 6,
    GCE_CMD_MAX = 7
};

enum vcu_gce_event_id {
    GCE_EVENT_VENC_EOF = 32
};

enum vcu_mtk_fmt_type {
    MTK_FMT_DEC = 0,
    MTK_FMT_ENC = 1,
    MTK_FMT_FRAME = 2
};

enum vcu_venc_codec_id {
    VENC_CODEC_H264 = 13,
    VENC_CODEC_H265 = 14,
    VENC_CODEC_HEIF = 15
};

enum vcu_vdec_codec_id {
    VDEC_CODEC_UNKNOWN = 0,
    VDEC_CODEC_H264 = 1,
    VDEC_CODEC_H265 = 2,
    VDEC_CODEC_HEIF = 3,
    VDEC_CODEC_VP8 = 4,
    VDEC_CODEC_VP9 = 5,
    VDEC_CODEC_MPEG4 = 6,
    VDEC_CODEC_H263 = 7,
    VDEC_CODEC_MPEG12 = 8,
    VDEC_CODEC_WMV = 9,
    VDEC_CODEC_RV30 = 10,
    VDEC_CODEC_RV40 = 11,
    VDEC_CODEC_AV1 = 12
};

enum vcu_vdec_hw_id {
    MTK_VDEC_CORE = 0,
    MTK_VDEC_LAT = 1,
    MTK_VDEC_CORE1 = 2,
    MTK_VDEC_LAT1 = 3
};

enum vcu_mtk_frame_type {
    MTK_FRAME_NONE = 0,
    MTK_FRAME_I = 1,
    MTK_FRAME_P = 2,
    MTK_FRAME_B = 3
};

enum vdec_src_chg_type {
    VDEC_NO_CHANGE = 0U,
    VDEC_RES_CHANGE = (1U << 0),
    VDEC_REALLOC_MV_BUF = (1U << 1),
    VDEC_HW_NOT_SUPPORT = (1U << 2),
    VDEC_NEED_SEQ_HEADER = (1U << 3),
    VDEC_NEED_MORE_OUTPUT_BUF = (1U << 4),
    VDEC_CROP_CHANGED = (1U << 5),
    VDEC_OUTPUT_NOT_GENERATED = (1U << 6),
    VDEC_COLOR_ASPECT_CHANGED = (1U << 7)
};

enum vdec_fb_flag_type {
    VDEC_FB_NO_FLAGS = 0U,
    VDEC_FB_EOS = (1U << 0),
    VDEC_FB_NO_GENERATED = (1U << 1),
    VDEC_FB_CROP_CHANGED = (1U << 2)
};

enum vdec_ipi_msg_status {
    VDEC_IPI_MSG_STATUS_OK = 0,
    VDEC_IPI_MSG_STATUS_FAIL = -1,
    VDEC_IPI_MSG_STATUS_MAX_INST = -2,
    VDEC_IPI_MSG_STATUS_ILSEQ = -3,
    VDEC_IPI_MSG_STATUS_INVALID_ID = -4,
    VDEC_IPI_MSG_STATUS_DMA_FAIL = -5
};

enum vdec_ipi_msg_id {
    AP_IPIMSG_DEC_INIT = 0xa000,
    AP_IPIMSG_DEC_START = 0xa001,
    AP_IPIMSG_DEC_DEINIT = 0xa002,
    AP_IPIMSG_DEC_RESET = 0xa003,
    AP_IPIMSG_DEC_SET_PARAM = 0xa004,
    AP_IPIMSG_DEC_FRAME_BUFFER = 0xa005,

    AP_IPIMSG_DEC_QUERY_CAP = 0xa100,
    AP_IPIMSG_DEC_BACKUP = 0xa101,
    AP_IPIMSG_DEC_RESUME = 0xa102,
    AP_IPIMSG_DEC_PWR_CTRL = 0xa103,

    VCU_IPIMSG_DEC_INIT_DONE = 0xb000,
    VCU_IPIMSG_DEC_START_DONE = 0xb001,
    VCU_IPIMSG_DEC_DEINIT_DONE = 0xb002,
    VCU_IPIMSG_DEC_RESET_DONE = 0xb003,
    VCU_IPIMSG_DEC_SET_PARAM_DONE = 0xb004,
    VCU_IPIMSG_DEC_DONE = 0xb005,

    VCU_IPIMSG_DEC_QUERY_CAP_DONE = 0xb100,
    VCU_IPIMSG_DEC_BACKUP_DONE = 0xb101,
    VCU_IPIMSG_DEC_RESUME_DONE = 0xb102,
    VCU_IPIMSG_DEC_PWR_CTRL_DONE = 0xb103,

    VCU_IPIMSG_DEC_PUT_FRAME_BUFFER = 0xc000,
    VCU_IPIMSG_DEC_LOCK_CORE = 0xc001,
    VCU_IPIMSG_DEC_UNLOCK_CORE = 0xc002,
    VCU_IPIMSG_DEC_LOCK_LAT = 0xc003,
    VCU_IPIMSG_DEC_UNLOCK_LAT = 0xc004,
    VCU_IPIMSG_DEC_MEM_ALLOC = 0xc005,
    VCU_IPIMSG_DEC_MEM_FREE = 0xc006,
    VCU_IPIMSG_DEC_WAITISR = 0xc007,
    VCU_IPIMSG_DEC_CHECK_CODEC_ID = 0xc008,
    VCU_IPIMSG_DEC_GET_KERNEL_PARAM = 0xc009,
    VCU_IPIMSG_DEC_SMI_DBG_DUMP = 0xc00a,
    VCU_IPIMSG_DEC_GET_FRAME_BUFFER = 0xc00b,
    VCU_IPIMSG_DEC_SLICE_DONE_ISR = 0xc00c
};

enum vdec_reset_type {
    VDEC_FLUSH = 0,
    VDEC_DRAIN = 1,
    VDEC_DRAIN_EOS = 2
};

enum vdec_get_param_type {
    GET_PARAM_VDEC_CAP_SUPPORTED_FORMATS = 0,
    GET_PARAM_VDEC_CAP_FRAME_SIZES = 1,
    GET_PARAM_VDEC_CAP_FRAMEINTERVALS = 2,
    GET_PARAM_VDEC_CAP_MAX_BUF_INFO = 3
};

enum vdec_set_param_type {
    SET_PARAM_DECODE_MODE = 0,
    SET_PARAM_SET_FIXED_MAX_OUTPUT_BUFFER = 1,
    SET_PARAM_COMPRESSED_MODE = 2,
    SET_PARAM_CRC_PATH = 3,
    SET_PARAM_GOLDEN_PATH = 4,
    SET_PARAM_FB_NUM_PLANES = 5,
    SET_PARAM_WAIT_KEY_FRAME = 6,
    SET_PARAM_OPERATING_RATE = 7,
    SET_PARAM_TOTAL_BITSTREAM_BUFQ_COUNT = 8,
    SET_PARAM_TOTAL_FRAME_BUFQ_COUNT = 9,
    SET_PARAM_FRAME_BUFFER = 10,
    SET_PARAM_VDEC_PROPERTY = 11,
    SET_PARAM_VDEC_VCP_LOG_INFO = 12,
    SET_PARAM_SET_DV = 13,
    SET_PARAM_PUT_FB = 14,
    SET_PARAM_CROP_INFO = 15,
    SET_PARAM_HDR10_INFO = 16,
    SET_PARAM_TRICK_MODE = 17,
    SET_PARAM_NO_REORDER = 18,
    SET_PARAM_DECODE_ERROR_HANDLE_MODE = 19,
    SET_PARAM_DEC_PARAMS = 20,
    SET_PARAM_MMDVFS = 21,
    SET_PARAM_PER_FRAME_SUBSAMPLE_MODE = 22,
    SET_PARAM_ACQUIRE_RESOURCE = 23,
    SET_PARAM_VPEEK_MODE = 24,
    SET_PARAM_VDEC_PLUS_DROP_RATIO = 25,
    SET_PARAM_CONTAINER_FRAMERATE = 26,
    SET_PARAM_DISABLE_DEBLOCK = 27,
    SET_PARAM_LOW_LATENCY = 28,
    SET_PARAM_VDEC_LINECOUNT_THRESHOLD = 29
};

enum vcu_venc_ipi_msg_id {
    AP_IPIMSG_ENC_INIT = 0x1000,
    AP_IPIMSG_ENC_SET_PARAM = 0x1001,
    AP_IPIMSG_ENC_ENCODE = 0x1002,
    AP_IPIMSG_ENC_DEINIT = 0x1003,
    AP_IPIMSG_ENC_QUERY_CAP = 0x1100,

    VCU_IPIMSG_ENC_INIT_DONE = 0x2000,
    VCU_IPIMSG_ENC_SET_PARAM_DONE = 0x2001,
    VCU_IPIMSG_ENC_ENCODE_DONE = 0x2002,
    VCU_IPIMSG_ENC_DEINIT_DONE = 0x2003,
    VCU_IPIMSG_ENC_QUERY_CAP_DONE = 0x2100,

    VCU_IPIMSG_ENC_POWER_ON = 0x3000,
    VCU_IPIMSG_ENC_POWER_OFF = 0x3001,
    VCU_IPIMSG_ENC_PUT_BUFFER = 0x3002,
    VCU_IPIMSG_ENC_MEM_ALLOC = 0x3003,
    VCU_IPIMSG_ENC_MEM_FREE = 0x3004,
    VCU_IPIMSG_ENC_WAIT_ISR = 0x3005,
    VCU_IPIMSG_ENC_CHECK_CODEC_ID = 0x3006,
    VCU_IPIMSG_ENC_GET_BS_BUFFER = 0x3007
};

enum vcu_venc_get_param_type {
    GET_PARAM_VENC_CAP_SUPPORTED_FORMATS = 0,
    GET_PARAM_VENC_CAP_FRAME_SIZES = 1,
    GET_PARAM_VENC_CAP_COMMON = 2,
    GET_PARAM_FREE_BUFFERS = 3,
    GET_PARAM_ROI_RC_QP = 4,
    GET_PARAM_RESOLUTION_CHANGE = 5
};

enum vcu_venc_set_param_type {
    VENC_SET_PARAM_ENC = 0,
    VENC_SET_PARAM_FORCE_INTRA = 1,
    VENC_SET_PARAM_ADJUST_BITRATE = 2,
    VENC_SET_PARAM_ADJUST_FRAMERATE = 3,
    VENC_SET_PARAM_GOP_SIZE = 4,
    VENC_SET_PARAM_INTRA_PERIOD = 5,
    VENC_SET_PARAM_SKIP_FRAME = 6,
    VENC_SET_PARAM_PREPEND_HEADER = 7,
    VENC_SET_PARAM_TS_MODE = 8,
    VENC_SET_PARAM_SCENARIO = 9,
    VENC_SET_PARAM_NONREFP = 10,
    VENC_SET_PARAM_DETECTED_FRAMERATE = 11,
    VENC_SET_PARAM_RFS_ON = 12,
    VENC_SET_PARAM_PREPEND_SPSPPS_TO_IDR = 13,
    VENC_SET_PARAM_OPERATION_RATE = 14,
    VENC_SET_PARAM_BITRATE_MODE = 15,
    VENC_SET_PARAM_ROI_ON = 16,
    VENC_SET_PARAM_HEIF_GRID_SIZE = 17,
    VENC_SET_PARAM_COLOR_DESC = 18,
    VENC_SET_PARAM_SEC_MODE = 19,
    VENC_SET_PARAM_TSVC = 20,
    VENC_SET_PARAM_NONREFPFREQ = 21,
    VENC_SET_PARAM_ADJUST_MAX_QP = 22,
    VENC_SET_PARAM_ADJUST_MIN_QP = 23,
    VENC_SET_PARAM_ADJUST_I_P_QP_DELTA = 24,
    VENC_SET_PARAM_ADJUST_FRAME_LEVEL_QP = 25,
    VENC_SET_PARAM_ENABLE_HIGHQUALITY = 26,
    VENC_SET_PARAM_ENABLE_DUMMY_NAL = 27,
    VENC_SET_PARAM_PROPERTY = 28,
    VENC_SET_PARAM_VCP_LOG_INFO = 29,
    VENC_SET_PARAM_ADJUST_QP_CONTROL_MODE = 30,
    VENC_SET_PARAM_TEMPORAL_LAYER_CNT = 31,
    VENC_SET_PARAM_RELEASE_SLB = 32,
    VENC_SET_PARAM_VCU_VPUD_LOG = 33
};

enum vcu_venc_bs_mode {
    VENC_BS_MODE_SPS = 0,
    VENC_BS_MODE_PPS = 1,
    VENC_BS_MODE_SEQ_HDR = 2,
    VENC_BS_MODE_FRAME = 3,
    VENC_BS_MODE_FRAME_FINAL = 4,
    VENC_BS_MODE_THREAD_EXIT = 5,
    VENC_BS_MODE_MAX = 6
};

enum vcu_venc_ipi_msg_status {
    VENC_IPI_MSG_STATUS_OK = 0,
    VENC_IPI_MSG_STATUS_FAIL = 1
};

enum vcu_venc_enc_state {
    VEN_IPI_MSG_ENC_STATE_FRAME = 0,
    VEN_IPI_MSG_ENC_STATE_PART = 1,
    VEN_IPI_MSG_ENC_STATE_SKIP = 2,
    VEN_IPI_MSG_ENC_STATE_ERROR = 3
};

enum vcu_venc_yuv_fmt {
    VENC_YUV_FORMAT_I420 = 3,
    VENC_YUV_FORMAT_YV12 = 5,
    VENC_YUV_FORMAT_NV12 = 6,
    VENC_YUV_FORMAT_NV21 = 7,
    VENC_YUV_FORMAT_24bitRGB888 = 11,
    VENC_YUV_FORMAT_24bitBGR888 = 12,
    VENC_YUV_FORMAT_32bitRGBA8888 = 13,
    VENC_YUV_FORMAT_32bitBGRA8888 = 14,
    VENC_YUV_FORMAT_32bitARGB8888 = 15,
    VENC_YUV_FORMAT_32bitABGR8888 = 16
};

struct share_obj {
    int32_t id;
    uint32_t len;
    unsigned char share_buf[SHARE_BUF_SIZE];
};

struct mem_obj {
    uint64_t iova;
    uint32_t len;
    uint64_t pa;
    uint64_t va;
};

struct map_obj {
    uint32_t map_buf;
    uint32_t map_type;
    uint64_t reserved;
};

struct gce_cmds {
    uint8_t cmd[VCODEC_CMDQ_CMD_MAX];
    uint64_t addr[VCODEC_CMDQ_CMD_MAX];
    uint64_t data[VCODEC_CMDQ_CMD_MAX];
    uint32_t mask[VCODEC_CMDQ_CMD_MAX];
    uint32_t dma_offset[VCODEC_CMDQ_CMD_MAX];
    uint32_t dma_size[VCODEC_CMDQ_CMD_MAX];
    uint32_t cmd_cnt;
};

struct gce_cmdq_obj {
    uint64_t cmds_user_ptr;
    uint64_t gce_handle;
    uint32_t flush_order;
    uint32_t codec_type;
    uint32_t core_id;
    uint32_t secure;
};

struct gce_obj {
    uint64_t gce_handle;
    uint32_t flush_order;
    uint32_t codec_type;
};

struct log_test_nofuse {
    int32_t type;
    char log_info[LOG_PROPERTY_SIZE];
};

struct vcu_init_ipi_msg {
    uint32_t signaled;
    char fw_ver[16];
    uint32_t dec_cap;
    uint32_t enc_cap;
};

struct vcu_mtk_video_fmt {
    uint32_t fourcc;
    uint32_t type;
    uint32_t num_planes;
    uint32_t reserved;
};

struct vcu_frmsize_stepwise {
    uint32_t min_width;
    uint32_t max_width;
    uint32_t step_width;
    uint32_t min_height;
    uint32_t max_height;
    uint32_t step_height;
};

struct vcu_mtk_codec_framesizes {
    uint32_t fourcc;
    uint32_t profile;
    uint32_t level;
    uint32_t reserved;
    struct vcu_frmsize_stepwise stepwise;
};

struct vcu_color_desc {
    uint32_t color_primaries;
    uint32_t transform_character;
    uint32_t matrix_coeffs;
    uint32_t display_primaries_x[3];
    uint32_t display_primaries_y[3];
    uint32_t white_point_x;
    uint32_t white_point_y;
    uint32_t max_display_mastering_luminance;
    uint32_t min_display_mastering_luminance;
    uint32_t max_content_light_level;
    uint32_t max_pic_light_level;
    uint32_t hdr_type;
    uint32_t full_range;
    uint32_t reserved;
};

struct vcu_venc_multi_ref {
    uint32_t multi_ref_en;
    uint32_t intra_period;
    uint32_t superp_period;
    uint32_t superp_ref_type;
    uint32_t ref0_distance;
    uint32_t ref1_distance;
    uint32_t max_distance;
    uint32_t reserved;
};

struct vcu_venc_vui_info {
    uint32_t aspect_ratio_idc;
    uint32_t sar_width;
    uint32_t sar_height;
    uint32_t reserved;
};

struct vcu_venc_visual_quality {
    int32_t quant;
    int32_t psyrd;
    int32_t pfrmquant;
    int32_t bfrmquant;
    int32_t aqoffsetreduction;
    int32_t luma_aq_10bit_enhance;
};

struct vcu_venc_init_qp {
    int32_t enable;
    int32_t qpi;
    int32_t qpp;
    int32_t qpb;
};

struct vcu_venc_frame_qp_range {
    int32_t enable;
    int32_t max;
    int32_t min;
};

struct vcu_venc_nal_length {
    uint32_t prefer;
    uint32_t bytes;
};

struct vcu_venc_adab_info {
    uint32_t buf_width;
    uint32_t buf_height;
    uint32_t crop_width;
    uint32_t crop_height;
    uint32_t pixelformat;
};

struct vcu_venc_i_frame_size_control {
    int32_t max_i_ratio;
    int32_t shrink_i_ratio;
};

struct venc_vcu_config {
    uint32_t input_fourcc;
    uint32_t bitrate;
    uint32_t pic_w;
    uint32_t pic_h;
    uint32_t buf_w;
    uint32_t buf_h;
    uint32_t gop_size;
    uint32_t intra_period;
    uint32_t framerate;
    uint32_t profile;
    uint32_t level;
    uint32_t wfd;
    uint32_t lowlatencywfd;
    uint32_t operationrate;
    uint32_t scenario;
    uint32_t prependheader;
    uint32_t bitratemode;
    uint32_t roi_rc_qp;
    uint32_t roion;
    uint32_t heif_grid_size;
    uint32_t resolution_change;
    uint32_t max_w;
    uint32_t max_h;
    uint32_t num_b_frame;
    uint32_t slbc_ready;
    uint32_t slbc_cpu_used_performance;
    uint32_t i_qp;
    uint32_t p_qp;
    uint32_t b_qp;
    uint32_t svp_mode;
    uint32_t svp_is_hal_secure_handle;
    uint32_t tsvc;
    uint32_t max_qp;
    uint32_t min_qp;
    uint32_t max_qp_1;
    uint32_t min_qp_1;
    uint32_t max_qp_2;
    uint32_t min_qp_2;
    uint32_t i_p_qp_delta;
    uint32_t qp_control_mode;
    uint32_t frame_level_qp;
    int32_t highquality;
    uint32_t dummynal;
    uint32_t slbc_addr;
    uint32_t wpp_mode;
    uint32_t low_latency_mode;
    uint32_t slice_count;
    uint32_t hier_ref_layer;
    uint32_t hier_ref_type;
    uint32_t temporal_layer_pcount;
    uint32_t temporal_layer_bcount;
    uint32_t max_ltr_num;
    uint32_t slice_header_spacing;
    uint32_t sysram_enable;
    uint32_t ctx_id;
    int32_t priority;
    uint32_t codec_fmt;
    int32_t target_freq;
    uint32_t target_bw_factor;
    uint8_t cpu_hint;
    uint32_t mlvec_mode;
    struct vcu_color_desc color_desc;
    struct vcu_venc_multi_ref multi_ref;
    struct vcu_venc_vui_info vui_info;
    int32_t qpvbr_upper_enable;
    int32_t qpvbr_qp_upper_threshold;
    int32_t qpvbr_qp_max_brratio;
    int32_t qpvbr_lower_enable;
    int32_t qpvbr_qp_lower_threshold;
    int32_t qpvbr_qp_min_brratio;
    int32_t cb_qp_offset;
    int32_t cr_qp_offset;
    int32_t mbrc_tk_spd;
    int32_t ifrm_q_ltr;
    int32_t pfrm_q_ltr;
    int32_t bfrm_q_ltr;
    struct vcu_venc_visual_quality visual_quality;
    struct vcu_venc_init_qp init_qp;
    struct vcu_venc_frame_qp_range frame_qp_range;
    struct vcu_venc_nal_length nal_length;
    uint8_t use_clean_gop;
    struct vcu_venc_adab_info adab_info;
    struct vcu_venc_i_frame_size_control i_frm_sz_ctrl;
    uint32_t compatibility_option;
    uint32_t timing_info;
    uint32_t multiplex_record_enable;
    uint32_t multiplex_record_param[MTK_VENC_MULTIPLEX_RECORD_PARAM_SZ];
};

struct venc_info {
    uint64_t bs_dma;
    uint64_t bs_fd;
    uint64_t fb_dma[VENC_VIDEO_MAX_PLANES];
    uint64_t fb_fd[VENC_VIDEO_MAX_PLANES];
    uint64_t venc_bs_va;
    uint64_t venc_fb_va;
    uint32_t fb_num_planes;
    uint32_t index;
    uint64_t timestamp;
    uint64_t input_addr[3];
    uint64_t bs_addr;
    uint32_t qpmap;
    uint32_t reserved;
};

struct ring_input_list {
    uint64_t venc_bs_va_list[VENC_MAX_FB_NUM];
    uint64_t venc_fb_va_list[VENC_MAX_FB_NUM];
    uint32_t bs_size[VENC_MAX_FB_NUM];
    uint32_t is_key_frm[VENC_MAX_FB_NUM];
    int32_t read_idx;
    int32_t write_idx;
    int32_t count;
    int32_t reserved;
    int32_t is_last_slice[VENC_MAX_FB_NUM];
    uint32_t flags[VENC_MAX_FB_NUM];
};

struct venc_vsi {
    struct venc_vcu_config config;
    uint32_t sizeimage[VENC_VIDEO_MAX_PLANES];
    struct ring_input_list list_free;
    struct venc_info venc;
    uint32_t sync_mode;
    uint8_t query_encode_param;
    uint32_t meta_size;
    uint64_t meta_addr;
    uint32_t meta_offset;
    uint8_t put_async_handling;
    uint8_t is_aosp_qpmap;
    uint32_t qpmap_size;
    uint64_t qpmap_addr;
    uint32_t adab_size;
    uint64_t adab_addr;
    uint32_t qprects_size;
    uint64_t qprects_addr;
    uint32_t qprects_meta_size;
    uint64_t dynamicparams_addr;
    uint32_t dynamicparams_size;
    uint32_t dynamicparams_offset;
    uint64_t general_buf_dma;
    int32_t general_buf_fd;
    uint32_t general_buf_size;
    uint32_t hw_proc_cnt[MTK_VENC_HW_NUM];
    uint32_t hw_proc_time[MTK_VENC_HW_NUM];
};

struct venc_ap_ipi_msg_init {
    uint32_t msg_id;
    uint32_t ctx_id;
    uint64_t ap_inst_addr;
    int32_t status;
    uint32_t reserved;
};

struct venc_ap_ipi_query_cap {
    uint32_t msg_id;
    uint32_t ctx_id;
    uint64_t ap_inst_addr;
    int32_t status;
    uint32_t reserved;
    uint64_t ap_data_addr;
    uint32_t id;
};

struct venc_vcu_ipi_query_cap_ack {
    uint32_t msg_id;
    uint32_t ctx_id;
    uint64_t ap_inst_addr;
    int32_t status;
    uint32_t reserved;
    uint64_t ap_data_addr;
    uint64_t vcu_data_addr;
    uint32_t id;
};

struct venc_ap_ipi_msg_set_param {
    uint32_t msg_id;
    uint32_t ctx_id;
    uint64_t vcu_inst_addr;
    uint32_t param_id;
    uint32_t data_item;
    uint32_t data[8];
    uint32_t reserved;
};

struct venc_ap_ipi_msg_enc {
    uint32_t msg_id;
    uint32_t ctx_id;
    uint64_t vcu_inst_addr;
    uint32_t input_size[3];
    uint32_t bs_size;
    uint32_t data_offset[3];
    uint8_t fb_num_planes;
    uint8_t bs_mode;
    uint32_t sec_mem_handle;
    uint16_t reserved1;
    uint32_t reserved2;
};

struct venc_ap_ipi_msg_deinit {
    uint32_t msg_id;
    uint32_t ctx_id;
    uint64_t vcu_inst_addr;
    uint32_t reserved;
};

struct venc_vcu_ipi_msg_common {
    uint32_t msg_id;
    uint32_t ctx_id;
    uint64_t ap_inst_addr;
    int32_t status;
    uint32_t reserved;
    int32_t codec_id;
};

struct venc_vcu_ipi_msg_init {
    uint32_t msg_id;
    uint32_t ctx_id;
    uint64_t ap_inst_addr;
    int32_t status;
    uint32_t reserved;
    uint64_t vcu_inst_addr;
};

struct venc_vcu_ipi_msg_set_param {
    uint32_t msg_id;
    uint32_t ctx_id;
    uint64_t ap_inst_addr;
    int32_t status;
    uint32_t reserved;
    uint32_t param_id;
    uint32_t data_item;
    uint32_t data[6];
};

struct venc_vcu_ipi_msg_enc {
    uint32_t msg_id;
    uint32_t ctx_id;
    uint64_t ap_inst_addr;
    int32_t status;
    uint32_t reserved;
    uint32_t state;
    uint32_t is_key_frm;
    uint32_t bs_size;
};

struct venc_vcu_ipi_msg_deinit {
    uint32_t msg_id;
    uint32_t ctx_id;
    uint64_t ap_inst_addr;
    int32_t status;
    uint32_t reserved;
};

struct venc_vcu_ipi_msg_waitisr {
    uint32_t msg_id;
    uint32_t ctx_id;
    uint64_t ap_inst_addr;
    int32_t status;
    uint32_t reserved;
    uint32_t irq_status;
    uint32_t timeout;
};

struct venc_vcu_ipi_msg_get_bs {
    uint32_t msg_id;
    uint32_t ctx_id;
    uint64_t ap_inst_addr;
    int32_t status;
    uint32_t reserved;
    uint64_t bs_addr;
    uint32_t bs_size;
    int16_t bs_fd;
};

struct vcu_v4l2_rect {
    int32_t left;
    int32_t top;
    uint32_t width;
    uint32_t height;
};

struct vcu_v4l2_fract {
    uint32_t numerator;
    uint32_t denominator;
};

struct vcu_frmival_stepwise {
    struct vcu_v4l2_fract min;
    struct vcu_v4l2_fract max;
    struct vcu_v4l2_fract step;
};

struct vcu_vdec_frameintervals {
    uint32_t fourcc;
    uint32_t width;
    uint32_t height;
    struct vcu_frmival_stepwise stepwise;
};

struct vcu_vdec_max_buf_info {
    uint32_t pixelformat;
    uint32_t max_width;
    uint32_t max_height;
    uint32_t max_internal_buf_size;
    uint32_t max_dpb_count;
    uint32_t max_frame_buf_size;
};

struct vdec_ap_ipi_init {
    uint32_t msg_id;
    uint32_t ctx_id;
    uint64_t ap_inst_addr;
    int32_t status;
    uint32_t reserved;
};

struct vdec_vcu_ipi_init_ack {
    uint32_t msg_id;
    uint32_t ctx_id;
    uint64_t ap_inst_addr;
    int32_t status;
    uint32_t reserved;
    uint64_t vcu_inst_addr;
};

struct vdec_ap_ipi_cmd {
    uint32_t msg_id;
    uint32_t ctx_id;
    uint64_t vcu_inst_addr;
    uint32_t drain_type;
    uint32_t reserved;
};

struct vdec_ap_ipi_dec_start {
    uint32_t msg_id;
    uint32_t ctx_id;
    uint64_t vcu_inst_addr;
    uint32_t data[6];
};

struct vdec_ap_ipi_set_param {
    uint32_t msg_id;
    uint32_t ctx_id;
    uint64_t vcu_inst_addr;
    uint32_t id;
    uint32_t reserved;
    uint32_t data[10];
};

struct vdec_ap_ipi_query_cap {
    uint32_t msg_id;
    uint32_t ctx_id;
    uint64_t ap_inst_addr;
    int32_t status;
    uint32_t reserved;
    uint64_t ap_data_addr;
    uint32_t id;
    uint32_t pad0;
};

struct vdec_vcu_ipi_query_cap_ack {
    uint32_t msg_id;
    uint32_t ctx_id;
    uint64_t ap_inst_addr;
    int32_t status;
    uint32_t reserved;
    uint64_t ap_data_addr;
    uint64_t vcu_data_addr;
    uint32_t id;
    uint32_t pad0;
};

struct vdec_vcu_ipi_ack {
    uint32_t msg_id;
    uint32_t ctx_id;
    uint64_t ap_inst_addr;
    int32_t status;
    uint32_t reserved;
    int32_t id;
    uint32_t data;
    uint64_t payload;
};

struct vdec_fb_entry {
    uint64_t vdec_fb_va;
    uint64_t timestamp;
    uint16_t field;
    uint16_t frame_type;
    uint32_t flags;
};

struct vdec_ring_bs_list {
    uint64_t vdec_bs_va_list[DEC_MAX_BS_NUM];
    uint32_t read_idx;
    uint32_t write_idx;
    uint32_t count;
    uint32_t reserved;
};

struct vdec_ring_fb_list {
    struct vdec_fb_entry fb_list[DEC_MAX_FB_NUM];
    uint32_t read_idx;
    uint32_t write_idx;
    uint32_t count;
    uint32_t reserved;
};

struct mtk_dec_params {
    uint32_t dec_param_change;
    uint32_t decode_mode;
    uint32_t fixed_max_frame_size_width;
    uint32_t fixed_max_frame_size_height;
    uint32_t fixed_max_frame_buffer_mode;
    uint32_t pad0;
    uint64_t crc_path_64;
    uint64_t golden_path_64;
    uint8_t wait_key_frame;
    uint8_t svp_mode;
    uint8_t dv_mode;
    uint8_t reserved;
    uint32_t operating_rate;
    uint32_t decode_error_handle_mode;
    uint32_t queued_frame_buf_count;
    int32_t priority;
    int32_t slice_count;
    uint32_t vpeek;
    uint32_t linecount_threshold_mode;
};

struct vdec_dec_info {
    uint32_t dpb_sz;
    uint32_t vdec_changed_info;
    uint64_t bs_dma;
    uint64_t bs_fd;
    uint64_t bs_non_acp_dma;
    uint64_t fb_dma[VDEC_VIDEO_MAX_PLANES];
    uint64_t fb_fd[VDEC_VIDEO_MAX_PLANES];
    uint64_t vdec_bs_va;
    uint64_t vdec_fb_va;
    uint32_t fb_num_planes;
    uint32_t index;
    uint32_t error_map;
    uint32_t error_code[MTK_VDEC_HW_NUM];
    uint32_t pad0;
    uint64_t timestamp;
};

struct vdec_pic_info {
    uint32_t pic_w;
    uint32_t pic_h;
    uint32_t buf_w;
    uint32_t buf_h;
    uint32_t fb_sz[VDEC_VIDEO_MAX_PLANES];
    uint32_t bitdepth;
    uint32_t layout_mode;
    uint32_t fourcc;
    uint32_t field;
};

struct vdec_hdr10plus_info {
    uint8_t data[VDEC_HDR10_PLUS_MAX_SIZE];
    uint32_t size;
};

struct vdec_hdr10_info {
    uint8_t matrix_coefficients;
    uint8_t bits_per_channel;
    uint8_t chroma_subsampling_horz;
    uint8_t chroma_subsampling_vert;
    uint8_t cb_subsampling_horz;
    uint8_t cb_subsampling_vert;
    uint8_t chroma_siting_horz;
    uint8_t chroma_siting_vert;
    uint8_t color_range;
    uint8_t transfer_characteristics;
    uint8_t colour_primaries;
    uint8_t pad0;
    uint16_t max_cll;
    uint16_t max_fall;
    uint16_t primaries[3][2];
    uint16_t white_point[2];
    uint32_t max_luminance;
    uint32_t min_luminance;
};

struct vdec_resource_info {
    uint32_t usage;
    uint8_t hw_used[MTK_VDEC_HW_NUM];
    uint8_t gce;
    uint8_t pad0[3];
    uint32_t priority;
};

struct vdec_bandwidth_info {
    uint32_t bandwidth_per_pixel[VDEC_BW_COUNT];
    uint8_t compress;
    uint8_t vsd;
    uint8_t pad0[2];
    uint64_t modifier;
};

struct vdec_vsi {
    struct vdec_ring_bs_list list_free_bs;
    struct vdec_ring_fb_list list_free;
    struct vdec_ring_fb_list list_disp;
    struct mtk_dec_params dec_params;
    struct vdec_dec_info dec;
    struct vdec_pic_info pic;
    struct vcu_color_desc color_desc;
    struct vcu_v4l2_rect crop;
    struct vcu_v4l2_fract time_per_frame;
    uint32_t aspect_ratio;
    uint32_t fix_buffers;
    uint32_t interlacing;
    uint32_t codec_type;
    uint8_t input_driven;
    uint8_t output_async;
    uint8_t output_async_handling;
    uint8_t low_pw_mode;
    uint8_t dynamic_low_latency;
    uint8_t in_group;
    uint8_t cpu_hint;
    uint8_t thermal_hint;
    int8_t crc_path[256];
    int8_t golden_path[256];
    uint64_t general_buf_dma;
    int32_t general_buf_fd;
    uint32_t general_buf_size;
    uint64_t meta_buf_dma;
    int32_t meta_buf_fd;
    uint32_t meta_buf_size;
    uint32_t ipi_blocked;
    uint32_t interlacing_fieldseq;
    struct vdec_hdr10plus_info hdr10plus_buf;
    struct vdec_hdr10_info hdr10_info;
    uint8_t hdr10_info_valid;
    uint8_t trick_mode;
    uint8_t flush_type;
    uint8_t pad0;
    uint32_t ctx_id;
    uint32_t hw_proc_cnt[MTK_VDEC_HW_NUM];
    uint32_t hw_proc_time[MTK_VDEC_HW_NUM];
    int32_t op_rate;
    int32_t op_rate_adaptive;
    int32_t priority;
    uint32_t codec_fmt;
    int32_t target_freq;
    uint32_t is_active;
    struct vdec_resource_info res_info;
    uint32_t pad1;
    struct vdec_bandwidth_info bandwidth_info;
};

_Static_assert(sizeof(struct share_obj) == 72, "share_obj ABI mismatch");
_Static_assert(sizeof(struct mem_obj) == 32, "mem_obj ABI mismatch");
_Static_assert(sizeof(struct map_obj) == 16, "map_obj ABI mismatch");
_Static_assert(sizeof(struct gce_cmds) == 59400, "gce_cmds ABI mismatch");
_Static_assert(sizeof(struct gce_cmdq_obj) == 32, "gce_cmdq_obj ABI mismatch");
_Static_assert(sizeof(struct gce_obj) == 16, "gce_obj ABI mismatch");
_Static_assert(sizeof(struct log_test_nofuse) == 1028, "log_test_nofuse ABI mismatch");
_Static_assert(offsetof(struct log_test_nofuse, log_info) == 4, "log_test_nofuse.log_info offset mismatch");
_Static_assert(sizeof(struct vcu_init_ipi_msg) == 28, "vcu_init_ipi_msg ABI mismatch");
_Static_assert(sizeof(struct vcu_mtk_video_fmt) == 16, "vcu_mtk_video_fmt ABI mismatch");
_Static_assert(sizeof(struct vcu_mtk_codec_framesizes) == 40, "vcu_mtk_codec_framesizes ABI mismatch");
_Static_assert(sizeof(struct venc_vcu_config) == 556, "venc_vcu_config ABI mismatch");
_Static_assert(sizeof(struct ring_input_list) == 2064, "ring_input_list ABI mismatch");
_Static_assert(sizeof(struct venc_info) == 216, "venc_info ABI mismatch");
_Static_assert(sizeof(struct venc_vsi) == 3016, "venc_vsi ABI mismatch");
_Static_assert(offsetof(struct venc_vsi, sizeimage) == 0x22c, "venc_vsi.sizeimage offset mismatch");
_Static_assert(offsetof(struct venc_vsi, list_free) == 0x250, "venc_vsi.list_free offset mismatch");
_Static_assert(offsetof(struct venc_vsi, venc) == 0xa60, "venc_vsi.venc offset mismatch");
_Static_assert(offsetof(struct venc_vsi, sync_mode) == 0xb38, "venc_vsi.sync_mode offset mismatch");
_Static_assert(offsetof(struct venc_vsi, meta_addr) == 0xb48, "venc_vsi.meta_addr offset mismatch");
_Static_assert(offsetof(struct venc_vsi, qpmap_addr) == 0xb60, "venc_vsi.qpmap_addr offset mismatch");
_Static_assert(offsetof(struct venc_vsi, hw_proc_cnt) == 0xbb0, "venc_vsi.hw_proc_cnt offset mismatch");
_Static_assert(sizeof(struct venc_ap_ipi_msg_init) == 24, "venc_ap_ipi_msg_init ABI mismatch");
_Static_assert(sizeof(struct venc_ap_ipi_query_cap) == 40, "venc_ap_ipi_query_cap ABI mismatch");
_Static_assert(sizeof(struct venc_vcu_ipi_query_cap_ack) == 48, "venc_vcu_ipi_query_cap_ack ABI mismatch");
_Static_assert(sizeof(struct venc_ap_ipi_msg_set_param) == 64, "venc_ap_ipi_msg_set_param ABI mismatch");
_Static_assert(sizeof(struct venc_ap_ipi_msg_enc) == 64, "venc_ap_ipi_msg_enc ABI mismatch");
_Static_assert(sizeof(struct venc_ap_ipi_msg_deinit) == 24, "venc_ap_ipi_msg_deinit ABI mismatch");
_Static_assert(sizeof(struct venc_vcu_ipi_msg_common) == 32, "venc_vcu_ipi_msg_common ABI mismatch");
_Static_assert(sizeof(struct venc_vcu_ipi_msg_init) == 32, "venc_vcu_ipi_msg_init ABI mismatch");
_Static_assert(offsetof(struct venc_vcu_ipi_msg_init, status) == 16, "init.status offset mismatch");
_Static_assert(offsetof(struct venc_vcu_ipi_msg_init, vcu_inst_addr) == 24, "init.vcu_inst_addr offset mismatch");
_Static_assert(sizeof(struct venc_vcu_ipi_msg_set_param) == 56, "venc_vcu_ipi_msg_set_param ABI mismatch");
_Static_assert(sizeof(struct venc_vcu_ipi_msg_enc) == 40, "venc_vcu_ipi_msg_enc ABI mismatch");
_Static_assert(sizeof(struct venc_vcu_ipi_msg_deinit) == 24, "venc_vcu_ipi_msg_deinit ABI mismatch");
_Static_assert(sizeof(struct venc_vcu_ipi_msg_waitisr) == 32, "venc_vcu_ipi_msg_waitisr ABI mismatch");
_Static_assert(sizeof(struct venc_vcu_ipi_msg_get_bs) == 40, "venc_vcu_ipi_msg_get_bs ABI mismatch");
_Static_assert(sizeof(struct vcu_vdec_frameintervals) == 36, "vcu_vdec_frameintervals ABI mismatch");
_Static_assert(sizeof(struct vcu_vdec_max_buf_info) == 24, "vcu_vdec_max_buf_info ABI mismatch");
_Static_assert(sizeof(struct vdec_ap_ipi_init) == 24, "vdec_ap_ipi_init ABI mismatch");
_Static_assert(sizeof(struct vdec_vcu_ipi_init_ack) == 32, "vdec_vcu_ipi_init_ack ABI mismatch");
_Static_assert(sizeof(struct vdec_ap_ipi_cmd) == 24, "vdec_ap_ipi_cmd ABI mismatch");
_Static_assert(sizeof(struct vdec_ap_ipi_dec_start) == 40, "vdec_ap_ipi_dec_start ABI mismatch");
_Static_assert(offsetof(struct vdec_ap_ipi_dec_start, data) == 16, "vdec_ap_ipi_dec_start.data offset mismatch");
_Static_assert(sizeof(struct vdec_ap_ipi_set_param) == 64, "vdec_ap_ipi_set_param ABI mismatch");
_Static_assert(sizeof(struct vdec_ap_ipi_query_cap) == 40, "vdec_ap_ipi_query_cap ABI mismatch");
_Static_assert(sizeof(struct vdec_vcu_ipi_query_cap_ack) == 48, "vdec_vcu_ipi_query_cap_ack ABI mismatch");
_Static_assert(sizeof(struct vdec_vcu_ipi_ack) == 40, "vdec_vcu_ipi_ack ABI mismatch");
_Static_assert(offsetof(struct vdec_vcu_ipi_ack, status) == 16, "vdec_vcu_ipi_ack.status offset mismatch");
_Static_assert(sizeof(struct vdec_fb_entry) == 24, "vdec_fb_entry ABI mismatch");
_Static_assert(sizeof(struct vdec_ring_bs_list) == 528, "vdec_ring_bs_list ABI mismatch");
_Static_assert(sizeof(struct vdec_ring_fb_list) == 1552, "vdec_ring_fb_list ABI mismatch");
_Static_assert(sizeof(struct mtk_dec_params) == 72, "mtk_dec_params ABI mismatch");
_Static_assert(sizeof(struct vdec_dec_info) == 216, "vdec_dec_info ABI mismatch");
_Static_assert(sizeof(struct vdec_pic_info) == 64, "vdec_pic_info ABI mismatch");
_Static_assert(sizeof(struct vdec_hdr10_info) == 40, "vdec_hdr10_info ABI mismatch");
_Static_assert(sizeof(struct vdec_resource_info) == 16, "vdec_resource_info ABI mismatch");
_Static_assert(sizeof(struct vdec_bandwidth_info) == 32, "vdec_bandwidth_info ABI mismatch");
_Static_assert(sizeof(struct vdec_vsi) == 4944, "vdec_vsi ABI mismatch");
_Static_assert(offsetof(struct vdec_vsi, list_free_bs) == 0x0000, "vdec_vsi.list_free_bs offset mismatch");
_Static_assert(offsetof(struct vdec_vsi, list_free) == 0x0210, "vdec_vsi.list_free offset mismatch");
_Static_assert(offsetof(struct vdec_vsi, list_disp) == 0x0820, "vdec_vsi.list_disp offset mismatch");
_Static_assert(offsetof(struct vdec_vsi, dec_params) == 0x0e30, "vdec_vsi.dec_params offset mismatch");
_Static_assert(offsetof(struct vdec_vsi, dec) == 0x0e78, "vdec_vsi.dec offset mismatch");
_Static_assert(offsetof(struct vdec_vsi, pic) == 0x0f50, "vdec_vsi.pic offset mismatch");
_Static_assert(offsetof(struct vdec_vsi, color_desc) == 0x0f90, "vdec_vsi.color_desc offset mismatch");
_Static_assert(offsetof(struct vdec_vsi, crop) == 0x0fd8, "vdec_vsi.crop offset mismatch");
_Static_assert(offsetof(struct vdec_vsi, input_driven) == 0x1000, "vdec_vsi.input_driven offset mismatch");
_Static_assert(offsetof(struct vdec_vsi, codec_fmt) == 0x1310, "vdec_vsi.codec_fmt offset mismatch");

#ifdef __cplusplus
}
#endif

#endif
