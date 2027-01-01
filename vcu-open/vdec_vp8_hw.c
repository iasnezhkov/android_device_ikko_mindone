/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (C) 2026 iKKO MindOne Open VCU Project */

#include "vdec_vp8_hw.h"

#include <errno.h>
#include <stdlib.h>
#include <string.h>

#include "vcu_ipc.h"
#include "vdec_hw_common.h"

#define VP8_SEG_ID_BUF_SIZE 0x40000U
#define VP8_VLD_WRAP_BUF_SIZE 0x0F000U
#define VP8_PP_WRAP_BUF_SIZE 0x1E000U
#define VP8_BS_STAGE_INIT_SIZE (512U * 1024U)
#define VP8_BS_TAIL_PAD 0x400U
#define VP8_SRAM_WORDS 0x440U
#define VP8_POOL_SIZE 8U

#define VP8_REG_SOC_GCON_EN (VDEC_BASE_OFF + 0x0F000U)
#define VP8_REG_SOC_GCON_F0 (VDEC_BASE_OFF + 0x0F0F0U)
#define VP8_REG_VLD_INFO_120 (VDEC_VLD_OFF + 0x120U)
#define VP8_REG_VLDTOP_SEG_ID (VDEC_VLDTOP_OFF + 0x03CU)
#define VP8_REG_VLDTOP_ARM_5C (VDEC_VLDTOP_OFF + 0x05CU)
#define VP8_REG_MV_SIGN_BIAS (VDEC_AVCMV_OFF + 0x2D4U)

#define VP8_REG_MC_PIC_W (VDEC_MC_OFF + 0x208U)
#define VP8_REG_MC_PIC_H (VDEC_MC_OFF + 0x20CU)
#define VP8_REG_MC_PP_EN (VDEC_MC_OFF + 0x220U)
#define VP8_REG_MC_OUT_Y (VDEC_MC_OFF + 0x224U)
#define VP8_REG_MC_OUT_C (VDEC_MC_OFF + 0x228U)
#define VP8_REG_MC_OUT_PITCH (VDEC_MC_OFF + 0x22CU)
#define VP8_REG_MC_PP_CFG0 (VDEC_MC_OFF + 0x238U)
#define VP8_REG_MC_PP_CFG1 (VDEC_MC_OFF + 0x250U)
#define VP8_REG_MC_MB_X_MAX (VDEC_MC_OFF + 0x260U)
#define VP8_REG_MC_MB_Y_MAX (VDEC_MC_OFF + 0x264U)
#define VP8_REG_MC_LAST_Y (VDEC_MC_OFF + 0x3E0U)
#define VP8_REG_MC_GOLDEN_Y (VDEC_MC_OFF + 0x3E4U)
#define VP8_REG_MC_ALTREF_Y (VDEC_MC_OFF + 0x3E8U)
#define VP8_REG_MC_CFG_57C (VDEC_MC_OFF + 0x57CU)
#define VP8_REG_MC_DRAM_MAX (VDEC_MC_OFF + 0x850U)
#define VP8_REG_MC_DRAM_MIN (VDEC_MC_OFF + 0x854U)
#define VP8_REG_MC_DRAM_EN (VDEC_MC_OFF + 0x858U)
#define VP8_REG_MC_CFG_920 (VDEC_MC_OFF + 0x920U)
#define VP8_REG_MC_C_OFFSET (VDEC_MC_OFF + 0x934U)
#define VP8_REG_MC_SRAM_ADDR (VDEC_MC_OFF + 0x93CU)
#define VP8_REG_MC_SRAM_DATA (VDEC_MC_OFF + 0x940U)
#define VP8_REG_MC_VER_CFG (VDEC_MC_OFF + 0x97CU)
#define VP8_REG_MC_STRIDE_MB (VDEC_MC_OFF + 0x980U)
#define VP8_REG_MC_VLD_WRAP (VDEC_MC_OFF + 0xA20U)
#define VP8_REG_MC_PP_WRAP (VDEC_MC_OFF + 0xA24U)

#define VP8_REG_PP_LF_CFG (VDEC_PP_OFF + 0x020U)
#define VP8_REG_PP_LF_SEG_LVL (VDEC_PP_OFF + 0x024U)
#define VP8_REG_PP_LF_REF_DELTA (VDEC_PP_OFF + 0x028U)
#define VP8_REG_PP_LF_MODE_DELTA (VDEC_PP_OFF + 0x02CU)

#define VP8_REG_VLD_EN (VDEC_VP8VLD_OFF + 0x0A4U)
#define VP8_REG_VLD_HDR0 (VDEC_VP8VLD_OFF + 0x0A8U)
#define VP8_REG_VLD_HDR1 (VDEC_VP8VLD_OFF + 0x0ACU)
#define VP8_REG_VLD_PROB_HDR (VDEC_VP8VLD_OFF + 0x0B0U)
#define VP8_REG_VLD_TRIG (VDEC_VP8VLD_OFF + 0x0B8U)
#define VP8_REG_VLD_PART_ADDR_BASE (VDEC_VP8VLD_OFF + 0x0C0U)
#define VP8_REG_VLD_PART_SIZE_BASE (VDEC_VP8VLD_OFF + 0x0E0U)
#define VP8_REG_VLD_COEF_ADDR (VDEC_VP8VLD_OFF + 0x100U)
#define VP8_REG_VLD_COEF_DATA (VDEC_VP8VLD_OFF + 0x104U)
#define VP8_REG_VLD_CTX_ADDR (VDEC_VP8VLD_OFF + 0x108U)
#define VP8_REG_VLD_CTX_DATA (VDEC_VP8VLD_OFF + 0x10CU)
#define VP8_REG_VLD_BOOL_INIT0 (VDEC_VP8VLD_OFF + 0x110U)
#define VP8_REG_VLD_BOOL_INIT1 (VDEC_VP8VLD_OFF + 0x114U)
#define VP8_REG_VLD_MV_HEAD (VDEC_VP8VLD_OFF + 0x120U)
#define VP8_REG_VLD_PART_RST (VDEC_VP8VLD_OFF + 0x144U)
#define VP8_REG_VLD_COEF_UPD (VDEC_VP8VLD_OFF + 0x148U)
#define VP8_REG_VLD_MV_UPD (VDEC_VP8VLD_OFF + 0x14CU)
#define VP8_REG_VLD_ERR_STAT (VDEC_VP8VLD_OFF + 0x15CU)
#define VP8_REG_VLD_VOKR (VDEC_VP8VLD_OFF + 0x170U)
#define VP8_REG_VLD_PFR (VDEC_VP8VLD_OFF + 0x174U)

static const uint16_t vp8_dc_qlookup[128] = {
    4U, 5U, 6U, 7U, 8U, 9U, 10U, 10U, 11U, 12U, 13U, 14U, 15U, 16U, 17U, 17U,
    18U, 19U, 20U, 20U, 21U, 21U, 22U, 22U, 23U, 23U, 24U, 25U, 25U, 26U, 27U, 28U,
    29U, 30U, 31U, 32U, 33U, 34U, 35U, 36U, 37U, 37U, 38U, 39U, 40U, 41U, 42U, 43U,
    44U, 45U, 46U, 46U, 47U, 48U, 49U, 50U, 51U, 52U, 53U, 54U, 55U, 56U, 57U, 58U,
    59U, 60U, 61U, 62U, 63U, 64U, 65U, 66U, 67U, 68U, 69U, 70U, 71U, 72U, 73U, 74U,
    75U, 76U, 76U, 77U, 78U, 79U, 80U, 81U, 82U, 83U, 84U, 85U, 86U, 87U, 88U, 89U,
    91U, 93U, 95U, 96U, 98U, 100U, 101U, 102U, 104U, 106U, 108U, 110U, 112U, 114U, 116U, 118U,
    122U, 124U, 126U, 128U, 130U, 132U, 134U, 136U, 138U, 140U, 143U, 145U, 148U, 151U, 154U, 157U
};

static const uint16_t vp8_ac_qlookup[128] = {
    4U, 5U, 6U, 7U, 8U, 9U, 10U, 11U, 12U, 13U, 14U, 15U, 16U, 17U, 18U, 19U,
    20U, 21U, 22U, 23U, 24U, 25U, 26U, 27U, 28U, 29U, 30U, 31U, 32U, 33U, 34U, 35U,
    36U, 37U, 38U, 39U, 40U, 41U, 42U, 43U, 44U, 45U, 46U, 47U, 48U, 49U, 50U, 51U,
    52U, 53U, 54U, 55U, 56U, 57U, 58U, 60U, 62U, 64U, 66U, 68U, 70U, 72U, 74U, 76U,
    78U, 80U, 82U, 84U, 86U, 88U, 90U, 92U, 94U, 96U, 98U, 100U, 102U, 104U, 106U, 108U,
    110U, 112U, 114U, 116U, 119U, 122U, 125U, 128U, 131U, 134U, 137U, 140U, 143U, 146U, 149U, 152U,
    155U, 158U, 161U, 164U, 167U, 170U, 173U, 177U, 181U, 185U, 189U, 193U, 197U, 201U, 205U, 209U,
    213U, 217U, 221U, 225U, 229U, 234U, 239U, 245U, 249U, 254U, 259U, 264U, 269U, 274U, 279U, 284U
};

static const uint8_t vp8_default_y_mode_probs[4] = { 112U, 86U, 140U, 37U };
static const uint8_t vp8_default_uv_mode_probs[3] = { 162U, 101U, 204U };

static const uint8_t vp8_default_mv_probs[2][19] = {
    {
        162U, 128U, 225U, 146U, 172U, 147U, 214U, 39U, 156U,
        128U, 129U, 132U, 75U, 145U, 178U, 206U, 239U, 254U, 254U
    },
    {
        164U, 128U, 204U, 170U, 119U, 235U, 140U, 230U, 228U,
        128U, 130U, 130U, 74U, 148U, 180U, 203U, 236U, 254U, 254U
    }
};

static const uint8_t vp8_default_coef_probs[4][8][3][11] = {
    {
        {
            { 128U, 128U, 128U, 128U, 128U, 128U, 128U, 128U, 128U, 128U, 128U },
            { 128U, 128U, 128U, 128U, 128U, 128U, 128U, 128U, 128U, 128U, 128U },
            { 128U, 128U, 128U, 128U, 128U, 128U, 128U, 128U, 128U, 128U, 128U }
        },
        {
            { 253U, 136U, 254U, 255U, 228U, 219U, 128U, 128U, 128U, 128U, 128U },
            { 189U, 129U, 242U, 255U, 227U, 213U, 255U, 219U, 128U, 128U, 128U },
            { 106U, 126U, 227U, 252U, 214U, 209U, 255U, 255U, 128U, 128U, 128U }
        },
        {
            { 1U, 98U, 248U, 255U, 236U, 226U, 255U, 255U, 128U, 128U, 128U },
            { 181U, 133U, 238U, 254U, 221U, 234U, 255U, 154U, 128U, 128U, 128U },
            { 78U, 134U, 202U, 247U, 198U, 180U, 255U, 219U, 128U, 128U, 128U }
        },
        {
            { 1U, 185U, 249U, 255U, 243U, 255U, 128U, 128U, 128U, 128U, 128U },
            { 184U, 150U, 247U, 255U, 236U, 224U, 128U, 128U, 128U, 128U, 128U },
            { 77U, 110U, 216U, 255U, 236U, 230U, 128U, 128U, 128U, 128U, 128U }
        },
        {
            { 1U, 101U, 251U, 255U, 241U, 255U, 128U, 128U, 128U, 128U, 128U },
            { 170U, 139U, 241U, 252U, 236U, 209U, 255U, 255U, 128U, 128U, 128U },
            { 37U, 116U, 196U, 243U, 228U, 255U, 255U, 255U, 128U, 128U, 128U }
        },
        {
            { 1U, 204U, 254U, 255U, 245U, 255U, 128U, 128U, 128U, 128U, 128U },
            { 207U, 160U, 250U, 255U, 238U, 128U, 128U, 128U, 128U, 128U, 128U },
            { 102U, 103U, 231U, 255U, 211U, 171U, 128U, 128U, 128U, 128U, 128U }
        },
        {
            { 1U, 152U, 252U, 255U, 240U, 255U, 128U, 128U, 128U, 128U, 128U },
            { 177U, 135U, 243U, 255U, 234U, 225U, 128U, 128U, 128U, 128U, 128U },
            { 80U, 129U, 211U, 255U, 194U, 224U, 128U, 128U, 128U, 128U, 128U }
        },
        {
            { 1U, 1U, 255U, 128U, 128U, 128U, 128U, 128U, 128U, 128U, 128U },
            { 246U, 1U, 255U, 128U, 128U, 128U, 128U, 128U, 128U, 128U, 128U },
            { 255U, 128U, 128U, 128U, 128U, 128U, 128U, 128U, 128U, 128U, 128U }
        }
    },
    {
        {
            { 198U, 35U, 237U, 223U, 193U, 187U, 162U, 160U, 145U, 155U, 62U },
            { 131U, 45U, 198U, 221U, 172U, 176U, 220U, 157U, 252U, 221U, 1U },
            { 68U, 47U, 146U, 208U, 149U, 167U, 221U, 162U, 255U, 223U, 128U }
        },
        {
            { 1U, 149U, 241U, 255U, 221U, 224U, 255U, 255U, 128U, 128U, 128U },
            { 184U, 141U, 234U, 253U, 222U, 220U, 255U, 199U, 128U, 128U, 128U },
            { 81U, 99U, 181U, 242U, 176U, 190U, 249U, 202U, 255U, 255U, 128U }
        },
        {
            { 1U, 129U, 232U, 253U, 214U, 197U, 242U, 196U, 255U, 255U, 128U },
            { 99U, 121U, 210U, 250U, 201U, 198U, 255U, 202U, 128U, 128U, 128U },
            { 23U, 91U, 163U, 242U, 170U, 187U, 247U, 210U, 255U, 255U, 128U }
        },
        {
            { 1U, 200U, 246U, 255U, 234U, 255U, 128U, 128U, 128U, 128U, 128U },
            { 109U, 178U, 241U, 255U, 231U, 245U, 255U, 255U, 128U, 128U, 128U },
            { 44U, 130U, 201U, 253U, 205U, 192U, 255U, 255U, 128U, 128U, 128U }
        },
        {
            { 1U, 132U, 239U, 251U, 219U, 209U, 255U, 165U, 128U, 128U, 128U },
            { 94U, 136U, 225U, 251U, 218U, 190U, 255U, 255U, 128U, 128U, 128U },
            { 22U, 100U, 174U, 245U, 186U, 161U, 255U, 199U, 128U, 128U, 128U }
        },
        {
            { 1U, 182U, 249U, 255U, 232U, 235U, 128U, 128U, 128U, 128U, 128U },
            { 124U, 143U, 241U, 255U, 227U, 234U, 128U, 128U, 128U, 128U, 128U },
            { 35U, 77U, 181U, 251U, 193U, 211U, 255U, 205U, 128U, 128U, 128U }
        },
        {
            { 1U, 157U, 247U, 255U, 236U, 231U, 255U, 255U, 128U, 128U, 128U },
            { 121U, 141U, 235U, 255U, 225U, 227U, 255U, 255U, 128U, 128U, 128U },
            { 45U, 99U, 188U, 251U, 195U, 217U, 255U, 224U, 128U, 128U, 128U }
        },
        {
            { 1U, 1U, 251U, 255U, 213U, 255U, 128U, 128U, 128U, 128U, 128U },
            { 203U, 1U, 248U, 255U, 255U, 128U, 128U, 128U, 128U, 128U, 128U },
            { 137U, 1U, 177U, 255U, 224U, 255U, 128U, 128U, 128U, 128U, 128U }
        }
    },
    {
        {
            { 253U, 9U, 248U, 251U, 207U, 208U, 255U, 192U, 128U, 128U, 128U },
            { 175U, 13U, 224U, 243U, 193U, 185U, 249U, 198U, 255U, 255U, 128U },
            { 73U, 17U, 171U, 221U, 161U, 179U, 236U, 167U, 255U, 234U, 128U }
        },
        {
            { 1U, 95U, 247U, 253U, 212U, 183U, 255U, 255U, 128U, 128U, 128U },
            { 239U, 90U, 244U, 250U, 211U, 209U, 255U, 255U, 128U, 128U, 128U },
            { 155U, 77U, 195U, 248U, 188U, 195U, 255U, 255U, 128U, 128U, 128U }
        },
        {
            { 1U, 24U, 239U, 251U, 218U, 219U, 255U, 205U, 128U, 128U, 128U },
            { 201U, 51U, 219U, 255U, 196U, 186U, 128U, 128U, 128U, 128U, 128U },
            { 69U, 46U, 190U, 239U, 201U, 218U, 255U, 228U, 128U, 128U, 128U }
        },
        {
            { 1U, 191U, 251U, 255U, 255U, 128U, 128U, 128U, 128U, 128U, 128U },
            { 223U, 165U, 249U, 255U, 213U, 255U, 128U, 128U, 128U, 128U, 128U },
            { 141U, 124U, 248U, 255U, 255U, 128U, 128U, 128U, 128U, 128U, 128U }
        },
        {
            { 1U, 16U, 248U, 255U, 255U, 128U, 128U, 128U, 128U, 128U, 128U },
            { 190U, 36U, 230U, 255U, 236U, 255U, 128U, 128U, 128U, 128U, 128U },
            { 149U, 1U, 255U, 128U, 128U, 128U, 128U, 128U, 128U, 128U, 128U }
        },
        {
            { 1U, 226U, 255U, 128U, 128U, 128U, 128U, 128U, 128U, 128U, 128U },
            { 247U, 192U, 255U, 128U, 128U, 128U, 128U, 128U, 128U, 128U, 128U },
            { 240U, 128U, 255U, 128U, 128U, 128U, 128U, 128U, 128U, 128U, 128U }
        },
        {
            { 1U, 134U, 252U, 255U, 255U, 128U, 128U, 128U, 128U, 128U, 128U },
            { 213U, 62U, 250U, 255U, 255U, 128U, 128U, 128U, 128U, 128U, 128U },
            { 55U, 93U, 255U, 128U, 128U, 128U, 128U, 128U, 128U, 128U, 128U }
        },
        {
            { 128U, 128U, 128U, 128U, 128U, 128U, 128U, 128U, 128U, 128U, 128U },
            { 128U, 128U, 128U, 128U, 128U, 128U, 128U, 128U, 128U, 128U, 128U },
            { 128U, 128U, 128U, 128U, 128U, 128U, 128U, 128U, 128U, 128U, 128U }
        }
    },
    {
        {
            { 202U, 24U, 213U, 235U, 186U, 191U, 220U, 160U, 240U, 175U, 255U },
            { 126U, 38U, 182U, 232U, 169U, 184U, 228U, 174U, 255U, 187U, 128U },
            { 61U, 46U, 138U, 219U, 151U, 178U, 240U, 170U, 255U, 216U, 128U }
        },
        {
            { 1U, 112U, 230U, 250U, 199U, 191U, 247U, 159U, 255U, 255U, 128U },
            { 166U, 109U, 228U, 252U, 211U, 215U, 255U, 174U, 128U, 128U, 128U },
            { 39U, 77U, 162U, 232U, 172U, 180U, 245U, 178U, 255U, 255U, 128U }
        },
        {
            { 1U, 52U, 220U, 246U, 198U, 199U, 249U, 220U, 255U, 255U, 128U },
            { 124U, 74U, 191U, 243U, 183U, 193U, 250U, 221U, 255U, 255U, 128U },
            { 24U, 71U, 130U, 219U, 154U, 170U, 243U, 182U, 255U, 255U, 128U }
        },
        {
            { 1U, 182U, 225U, 249U, 219U, 240U, 255U, 224U, 128U, 128U, 128U },
            { 149U, 150U, 226U, 252U, 216U, 205U, 255U, 171U, 128U, 128U, 128U },
            { 28U, 108U, 170U, 242U, 183U, 194U, 254U, 223U, 255U, 255U, 128U }
        },
        {
            { 1U, 81U, 230U, 252U, 204U, 203U, 255U, 192U, 128U, 128U, 128U },
            { 123U, 102U, 209U, 247U, 188U, 196U, 255U, 233U, 128U, 128U, 128U },
            { 20U, 95U, 153U, 243U, 164U, 173U, 255U, 203U, 128U, 128U, 128U }
        },
        {
            { 1U, 222U, 248U, 255U, 216U, 213U, 128U, 128U, 128U, 128U, 128U },
            { 168U, 175U, 246U, 252U, 235U, 205U, 255U, 255U, 128U, 128U, 128U },
            { 47U, 116U, 215U, 255U, 211U, 212U, 255U, 255U, 128U, 128U, 128U }
        },
        {
            { 1U, 121U, 236U, 253U, 212U, 214U, 255U, 255U, 128U, 128U, 128U },
            { 141U, 84U, 213U, 252U, 201U, 202U, 255U, 219U, 128U, 128U, 128U },
            { 42U, 80U, 160U, 240U, 162U, 185U, 255U, 205U, 128U, 128U, 128U }
        },
        {
            { 1U, 1U, 255U, 128U, 128U, 128U, 128U, 128U, 128U, 128U, 128U },
            { 244U, 1U, 255U, 128U, 128U, 128U, 128U, 128U, 128U, 128U, 128U },
            { 238U, 1U, 255U, 128U, 128U, 128U, 128U, 128U, 128U, 128U, 128U }
        }
    }
};

struct vp8_probs {
    uint8_t y_mode[4];
    uint8_t uv_mode[3];
    uint8_t coef[4][8][3][11];
    uint8_t mv[2][19];
};

struct vp8_fb_slot {
    bool in_use;
    uint32_t ref_cnt;
    uint64_t fb_va;
    uint64_t y_dma;
    uint64_t c_dma;
};

struct vp8_frame_info {
    uint8_t frame_type;
    uint8_t version;
    uint8_t show_frame;
    uint32_t first_part_size;
    uint32_t width;
    uint32_t height;
    uint8_t color_space;
    uint8_t clamping_type;
    uint8_t filter_type;
    uint8_t filter_level;
    uint8_t sharpness;
    uint8_t nbr_dct_log2;
    uint8_t refresh_last;
    uint8_t refresh_golden;
    uint8_t refresh_altref;
    uint8_t copy_to_golden;
    uint8_t copy_to_altref;
    uint8_t sign_bias_golden;
    uint8_t sign_bias_altref;
    uint8_t refresh_entropy_probs;
    uint8_t mb_no_skip_coeff;
    uint8_t prob_skip_false;
    uint8_t prob_intra;
    uint8_t prob_last;
    uint8_t prob_gf;
    uint8_t y_ac_qi;
    int8_t y_dc_delta;
    int8_t y2_dc_delta;
    int8_t y2_ac_delta;
    int8_t uv_dc_delta;
    int8_t uv_ac_delta;
};

struct vdec_vp8_ctx {
    struct vdec_hw_ops hw;
    uint64_t ap_inst_addr;
    uint32_t ctx_id;

    bool header_parsed;
    bool wait_key_frame;
    bool got_key_frame;
    uint32_t decode_mode;
    uint32_t capture_fourcc;
    uint32_t capture_num_planes;

    uint32_t cfg_pic_w;
    uint32_t cfg_pic_h;
    uint32_t cfg_buf_w;
    uint32_t cfg_buf_h;
    uint8_t cfg_color_space;

    uint8_t seg_enabled;
    uint8_t seg_update_map;
    uint8_t seg_abs_delta;
    int8_t seg_q[4];
    int8_t seg_lf[4];
    uint8_t seg_tree_probs[3];

    uint8_t lf_delta_enabled;
    int8_t ref_lf_deltas[4];
    int8_t mode_lf_deltas[4];

    struct vp8_probs probs;
    uint32_t sram_save[VP8_SRAM_WORDS];

    struct vp8_fb_slot pool[VP8_POOL_SIZE];
    int32_t ref_last;
    int32_t ref_golden;
    int32_t ref_altref;

    bool bufs_allocated;
    struct vdec_mva_buf seg_id_buf;
    struct vdec_mva_buf vld_wrap_buf;
    struct vdec_mva_buf pp_wrap_buf;
    struct vdec_mva_buf bs_stage;
};

static uint32_t vp8_align_up(uint32_t v, uint32_t a) {
    return (v + a - 1U) & ~(a - 1U);
}

static int32_t vp8_clamp_i32(int32_t v, int32_t lo, int32_t hi) {
    if (v < lo) {
        return lo;
    }
    if (v > hi) {
        return hi;
    }
    return v;
}

static void vp8_reset_probs(struct vp8_probs *p) {
    memcpy(p->y_mode, vp8_default_y_mode_probs, sizeof(p->y_mode));
    memcpy(p->uv_mode, vp8_default_uv_mode_probs, sizeof(p->uv_mode));
    memcpy(p->coef, vp8_default_coef_probs, sizeof(p->coef));
    memcpy(p->mv, vp8_default_mv_probs, sizeof(p->mv));
}

static void vp8_reset_codec_state(struct vdec_vp8_ctx *h) {
    h->seg_enabled = 0U;
    h->seg_update_map = 0U;
    h->seg_abs_delta = 0U;
    memset(h->seg_q, 0, sizeof(h->seg_q));
    memset(h->seg_lf, 0, sizeof(h->seg_lf));
    memset(h->seg_tree_probs, 255, sizeof(h->seg_tree_probs));
    h->lf_delta_enabled = 0U;
    memset(h->ref_lf_deltas, 0, sizeof(h->ref_lf_deltas));
    memset(h->mode_lf_deltas, 0, sizeof(h->mode_lf_deltas));
    vp8_reset_probs(&h->probs);
    memset(h->sram_save, 0, sizeof(h->sram_save));
}

static int vp8_alloc_uncached_mva(struct vdec_vp8_ctx *h, uint32_t size,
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

static void vp8_free_mva(struct vdec_vp8_ctx *h, struct vdec_mva_buf *buf) {
    if (h->hw.free_mva && buf->iova != 0ULL) {
        h->hw.free_mva(h->hw.ctx, buf);
    }
}

static void vp8_free_working_buffers(struct vdec_vp8_ctx *h) {
    vp8_free_mva(h, &h->seg_id_buf);
    vp8_free_mva(h, &h->vld_wrap_buf);
    vp8_free_mva(h, &h->pp_wrap_buf);
    h->bufs_allocated = false;
}

static int vp8_ensure_working_buffers(struct vdec_vp8_ctx *h) {
    int rc;

    if (h->bufs_allocated) {
        return 0;
    }
    rc = vp8_alloc_uncached_mva(h, VP8_SEG_ID_BUF_SIZE, false, &h->seg_id_buf);
    if (rc != 0) {
        goto fail;
    }
    rc = vp8_alloc_uncached_mva(h, VP8_VLD_WRAP_BUF_SIZE, false, &h->vld_wrap_buf);
    if (rc != 0) {
        goto fail;
    }
    rc = vp8_alloc_uncached_mva(h, VP8_PP_WRAP_BUF_SIZE, false, &h->pp_wrap_buf);
    if (rc != 0) {
        goto fail;
    }
    h->bufs_allocated = true;
    return 0;

fail:
    vp8_free_working_buffers(h);
    return rc;
}

static int vp8_ensure_bs_stage(struct vdec_vp8_ctx *h, uint32_t min_bytes) {
    uint32_t need;

    if (min_bytes == 0U || min_bytes > UINT32_MAX - 4095U) {
        return -ENOMEM;
    }
    need = vp8_align_up(min_bytes, 4096U);
    if (need < VP8_BS_STAGE_INIT_SIZE) {
        need = VP8_BS_STAGE_INIT_SIZE;
    }
    if (h->bs_stage.iova != 0ULL && h->bs_stage.size >= need && h->bs_stage.cpu_va) {
        return 0;
    }
    if (!h->hw.alloc_mva) {
        return -EINVAL;
    }
    vp8_free_mva(h, &h->bs_stage);
    return h->hw.alloc_mva(h->hw.ctx, need, true, false, &h->bs_stage);
}

static void vp8_release_dpb(struct vdec_vp8_ctx *h, struct vdec_vsi *vsi) {
    h->ref_last = -1;
    h->ref_golden = -1;
    h->ref_altref = -1;
    for (uint32_t i = 0U; i < VP8_POOL_SIZE; i++) {
        if (h->pool[i].in_use) {
            if (h->pool[i].fb_va != 0ULL && vsi) {
                (void)vdec_ring_push_fb(&vsi->list_free, h->pool[i].fb_va, 0ULL, 0U, 0U, 0U);
            }
            h->pool[i].in_use = false;
            h->pool[i].ref_cnt = 0U;
            h->pool[i].fb_va = 0ULL;
            h->pool[i].y_dma = 0ULL;
            h->pool[i].c_dma = 0ULL;
        }
    }
}

static int32_t vp8_alloc_slot(struct vdec_vp8_ctx *h) {
    for (uint32_t i = 0U; i < VP8_POOL_SIZE; i++) {
        if (!h->pool[i].in_use) {
            return (int32_t)i;
        }
    }
    return -1;
}

static void vp8_slot_dec_ref(struct vdec_vp8_ctx *h, struct vdec_vsi *vsi, int32_t slot_idx) {
    if (slot_idx < 0 || slot_idx >= (int32_t)VP8_POOL_SIZE || !h->pool[slot_idx].in_use) {
        return;
    }
    if (h->pool[slot_idx].ref_cnt > 0U) {
        h->pool[slot_idx].ref_cnt--;
    }
    if (h->pool[slot_idx].ref_cnt == 0U) {
        if (h->pool[slot_idx].fb_va != 0ULL && vsi) {
            (void)vdec_ring_push_fb(&vsi->list_free, h->pool[slot_idx].fb_va, 0ULL, 0U, 0U, 0U);
        }
        h->pool[slot_idx].in_use = false;
        h->pool[slot_idx].fb_va = 0ULL;
        h->pool[slot_idx].y_dma = 0ULL;
        h->pool[slot_idx].c_dma = 0ULL;
    }
}

static void vp8_commit_dpb(struct vdec_vp8_ctx *h, struct vdec_vsi *vsi,
                           int32_t cur_idx, const struct vp8_frame_info *fi) {
    int32_t old_last = h->ref_last;
    int32_t old_golden = h->ref_golden;
    int32_t old_altref = h->ref_altref;
    int32_t new_last;
    int32_t new_golden;
    int32_t new_altref;

    if (fi->frame_type == 0U) {
        new_last = cur_idx;
        new_golden = cur_idx;
        new_altref = cur_idx;
    } else {
        if (fi->refresh_golden) {
            new_golden = cur_idx;
        } else if (fi->copy_to_golden == 1U) {
            new_golden = old_last;
        } else if (fi->copy_to_golden == 2U) {
            new_golden = old_altref;
        } else {
            new_golden = old_golden;
        }

        if (fi->refresh_altref) {
            new_altref = cur_idx;
        } else if (fi->copy_to_altref == 1U) {
            new_altref = old_last;
        } else if (fi->copy_to_altref == 2U) {
            new_altref = old_golden;
        } else {
            new_altref = old_altref;
        }

        new_last = fi->refresh_last ? cur_idx : old_last;
    }

    if (new_last >= 0) {
        h->pool[new_last].ref_cnt++;
    }
    if (new_golden >= 0) {
        h->pool[new_golden].ref_cnt++;
    }
    if (new_altref >= 0) {
        h->pool[new_altref].ref_cnt++;
    }

    vp8_slot_dec_ref(h, vsi, old_last);
    vp8_slot_dec_ref(h, vsi, old_golden);
    vp8_slot_dec_ref(h, vsi, old_altref);

    h->ref_last = new_last;
    h->ref_golden = new_golden;
    h->ref_altref = new_altref;

    if (h->pool[cur_idx].in_use && h->pool[cur_idx].ref_cnt == 0U) {
        if (h->pool[cur_idx].fb_va != 0ULL && vsi) {
            (void)vdec_ring_push_fb(&vsi->list_free, h->pool[cur_idx].fb_va, 0ULL, 0U, 0U, 0U);
        }
        h->pool[cur_idx].in_use = false;
        h->pool[cur_idx].fb_va = 0ULL;
        h->pool[cur_idx].y_dma = 0ULL;
        h->pool[cur_idx].c_dma = 0ULL;
    }
}

static void vp8_populate_vsi(struct vdec_vp8_ctx *h, struct vdec_vsi *vsi,
                             uint32_t pic_w, uint32_t pic_h) {
    uint32_t buf_w = vp8_align_up(pic_w, 16U);
    uint32_t buf_h = vp8_align_up(pic_h, 32U);
    uint32_t y_size = buf_w * buf_h;
    uint32_t num_planes = h->capture_num_planes ? h->capture_num_planes :
                          (vsi->dec.fb_num_planes ? vsi->dec.fb_num_planes : 1U);

    memset(&vsi->pic, 0, sizeof(vsi->pic));
    vsi->pic.pic_w = pic_w;
    vsi->pic.pic_h = pic_h;
    vsi->pic.buf_w = buf_w;
    vsi->pic.buf_h = buf_h;
    if (num_planes >= 2U) {
        vsi->pic.fb_sz[0] = y_size;
        vsi->pic.fb_sz[1] = y_size >> 1;
    } else {
        vsi->pic.fb_sz[0] = y_size + (y_size >> 1);
    }
    vsi->pic.bitdepth = 8U;
    vsi->pic.layout_mode = 0U;
    vsi->pic.fourcc = h->capture_fourcc;
    vsi->pic.field = 0U;

    vsi->crop.left = 0;
    vsi->crop.top = 0;
    vsi->crop.width = pic_w;
    vsi->crop.height = pic_h;

    memset(&vsi->color_desc, 0, sizeof(vsi->color_desc));
    vsi->color_desc.full_range = 0U;
    if (h->cfg_color_space == 0U) {
        vsi->color_desc.color_primaries = 6U;
        vsi->color_desc.transform_character = 6U;
        vsi->color_desc.matrix_coeffs = 6U;
    } else {
        vsi->color_desc.color_primaries = 2U;
        vsi->color_desc.transform_character = 2U;
        vsi->color_desc.matrix_coeffs = 2U;
    }

    vsi->dec.dpb_sz = 4U;
    vsi->dec.fb_num_planes = num_planes;
    vsi->input_driven = 0U;
    vsi->output_async = 0U;
    vsi->interlacing = 0U;
    vsi->codec_fmt = VCU_PIX_FMT_VP8;

    h->cfg_pic_w = pic_w;
    h->cfg_pic_h = pic_h;
    h->cfg_buf_w = buf_w;
    h->cfg_buf_h = buf_h;
}

static int vp8_probe_uncompressed(const uint8_t *bs, uint32_t sz,
                                  uint8_t *out_frame_type,
                                  uint8_t *out_version,
                                  uint8_t *out_show_frame,
                                  uint32_t *out_first_part_sz,
                                  uint32_t *out_w,
                                  uint32_t *out_h) {
    uint32_t tag;
    uint8_t ft;
    uint32_t fp_sz;

    if (!bs || sz < 3U) {
        return -EINVAL;
    }
    tag = (uint32_t)bs[0] | ((uint32_t)bs[1] << 8) | ((uint32_t)bs[2] << 16);
    ft = (uint8_t)(tag & 1U);
    fp_sz = (tag >> 5) & 0x7FFFFU;

    if (out_frame_type) {
        *out_frame_type = ft;
    }
    if (out_version) {
        *out_version = (uint8_t)((tag >> 1) & 7U);
    }
    if (out_show_frame) {
        *out_show_frame = (uint8_t)((tag >> 4) & 1U);
    }
    if (out_first_part_sz) {
        *out_first_part_sz = fp_sz;
    }

    if (ft == 0U) {
        uint32_t w_raw;
        uint32_t h_raw;

        if (sz < 10U || bs[3] != 0x9DU || bs[4] != 0x01U || bs[5] != 0x2AU) {
            return -EINVAL;
        }
        w_raw = (uint32_t)bs[6] | ((uint32_t)bs[7] << 8);
        h_raw = (uint32_t)bs[8] | ((uint32_t)bs[9] << 8);
        if (out_w) {
            *out_w = w_raw & 0x3FFFU;
        }
        if (out_h) {
            *out_h = h_raw & 0x3FFFU;
        }
        if (10U + fp_sz > sz) {
            return -EINVAL;
        }
    } else {
        if (3U + fp_sz > sz) {
            return -EINVAL;
        }
    }
    return 0;
}

static uint32_t vp8_hw_vld_get_bits(const struct vdec_hw_ops *ops, uint32_t vld_id, uint32_t n) {
    uint32_t base = (vld_id != 0U) ? (VDEC_VP8VLD_OFF + 0x200U) : VDEC_VP8VLD_OFF;
    uint32_t word;

    if (n == 0U) {
        return 0U;
    }
    if (n > 32U) {
        n = 32U;
    }
    word = vdec_hw_reg_read(ops, base);
    (void)vdec_hw_reg_read(ops, base + n * 4U);
    return (n == 32U) ? word : (word >> (32U - n));
}

static uint32_t vp8_hw_vld_read_lit(const struct vdec_hw_ops *ops, uint32_t n) {
    return vdec_hw_reg_read(ops, VDEC_VP8VLD_OFF + 0x80U + n * 4U);
}

static int32_t vp8_hw_vld_read_signed(const struct vdec_hw_ops *ops, uint32_t n) {
    int32_t mag = (int32_t)vp8_hw_vld_read_lit(ops, n);
    uint32_t sign = vp8_hw_vld_read_lit(ops, 1U);

    return sign ? -mag : mag;
}

static int8_t vp8_hw_vld_read_delta_q(const struct vdec_hw_ops *ops) {
    if (vp8_hw_vld_read_lit(ops, 1U) != 0U) {
        return (int8_t)vp8_hw_vld_read_signed(ops, 4U);
    }
    return 0;
}

static void vp8_hw_init_bool_coder(const struct vdec_hw_ops *ops, uint32_t vld_id) {
    (void)vdec_hw_reg_read(ops, (vld_id != 0U) ? VP8_REG_VLD_BOOL_INIT1 : VP8_REG_VLD_BOOL_INIT0);
}

static void vp8_hw_reset_vld(const struct vdec_hw_ops *ops, bool is_vld2) {
    uint32_t vld_base = is_vld2 ? VDEC_VP8VLD2_OFF : VDEC_VLD_OFF;
    uint32_t status_ctl;
    uint32_t mc920;

    vdec_hw_reg_write(ops, VP8_REG_SOC_GCON_EN, 1U);
    vdec_hw_reg_write(ops, VP8_REG_SOC_GCON_F0, 0x40000004U);
    vdec_hw_reg_write(ops, VDEC_REG_SYS_GCON_EN, 1U);
    status_ctl = vdec_hw_reg_read(ops, VDEC_REG_MISC_STATUS_CTL);
    vdec_hw_reg_write(ops, VDEC_REG_MISC_STATUS_CTL, status_ctl & ~1U);
    vdec_hw_reg_write(ops, VDEC_REG_SYS_GCON_EN, 1U);
    vdec_hw_reg_write(ops, vld_base + 0x108U, 0x101U);
    vdec_hw_reg_write(ops, VDEC_REG_MISC_SAFE_BRK, 1U);
    vdec_hw_reg_write(ops, VDEC_REG_MISC_CLK_CFG0, 0x0000FF7FU);
    vdec_hw_reg_write(ops, VDEC_REG_MISC_CLK_CFG1, 0x71201102U);
    vdec_hw_reg_write(ops, VDEC_REG_MISC_CLK_CFG2, 0xFFFFFFFBU);
    mc920 = vdec_hw_reg_read(ops, VP8_REG_MC_CFG_920);
    vdec_hw_reg_write(ops, VP8_REG_MC_CFG_920, mc920 | 0x01000000U);
    vdec_hw_reg_write(ops, vld_base + 0x108U, 0U);
    vdec_hw_reg_write(ops, VDEC_REG_SYS_RESET, 1U);
    vdec_hw_reg_write(ops, VDEC_REG_MISC_WP_CTL, 1U);
    vdec_hw_reg_write(ops, VP8_REG_VLD_EN, 1U);
    vdec_hw_reg_write(ops, VDEC_REG_MISC_ULTRA_CFG, 0x0065FF10U);
}

static bool vp8_hw_wait_vld_sram(const struct vdec_hw_ops *ops) {
    uint32_t stat = vdec_hw_reg_read(ops, VDEC_REG_VLD_SRAM_STAT);

    if ((stat & 0x8000U) == 0U) {
        return true;
    }
    for (uint32_t i = 0U; i < 50000U; i++) {
        if ((vdec_hw_reg_read(ops, VDEC_REG_VLD_SRAM_STAT) & 1U) != 0U) {
            return true;
        }
    }
    return false;
}

static int vp8_hw_init_barrel_shifter(const struct vdec_hw_ops *ops,
                                      uint32_t vld_id,
                                      uint32_t fifo_sa,
                                      uint32_t fifo_ea,
                                      uint32_t rp,
                                      uint32_t wp) {
    uint32_t vld_base = (vld_id != 0U) ? VDEC_VP8VLD2_OFF : VDEC_VLD_OFF;
    uint32_t aligned_rem = rp & 0xFU;

    (void)vp8_hw_wait_vld_sram(ops);
    vdec_hw_reg_write(ops, vld_base + 0x0B4U, fifo_sa >> 6);
    vdec_hw_reg_write(ops, vld_base + 0x0B8U, (fifo_ea + VP8_BS_TAIL_PAD) >> 6);

    for (uint32_t attempt = 0U; attempt < 5U; attempt++) {
        bool fetch_ok = false;

        vdec_hw_reg_write(ops, vld_base + 0x0B0U, rp);
        vdec_hw_reg_write(ops, vld_base + 0x110U, wp);
        vdec_hw_reg_write(ops, vld_base + 0x108U, 0x100U);
        vdec_hw_reg_write(ops, vld_base + 0x108U, 0U);
        vdec_hw_reg_write(ops, vld_base + 0x08CU, 0x00100000U);

        for (uint32_t i = 0U; i < 50000U; i++) {
            if ((vdec_hw_reg_read(ops, vld_base + 0x0E8U) & 1U) != 0U) {
                fetch_ok = true;
                break;
            }
        }
        if (fetch_ok && vp8_hw_wait_vld_sram(ops)) {
            vdec_hw_reg_write(ops, vld_base + 0x08CU, 0x00800000U);
            for (uint32_t b = 0U; b < aligned_rem; b++) {
                (void)vp8_hw_vld_get_bits(ops, vld_id, 8U);
            }
            return 0;
        }
    }
    return -ETIMEDOUT;
}

static void vp8_hw_restore_sram(struct vdec_vp8_ctx *h) {
    const struct vdec_hw_ops *ops = &h->hw;
    uint32_t base;

    vp8_hw_reset_vld(ops, false);
    base = (vdec_hw_reg_read(ops, VP8_REG_VLDTOP_SEG_ID) >> 4) << 2;
    for (uint32_t i = 0U; i < VP8_SRAM_WORDS; i += 4U) {
        for (int32_t j = 3; j >= 0; j--) {
            uint32_t idx = i + (uint32_t)j;
            vdec_hw_reg_write(ops, VP8_REG_MC_SRAM_ADDR, 0x00010000U + base + idx);
            vdec_hw_reg_write(ops, VP8_REG_MC_SRAM_DATA, h->sram_save[idx]);
        }
    }
}

static void vp8_hw_save_sram(struct vdec_vp8_ctx *h) {
    const struct vdec_hw_ops *ops = &h->hw;
    uint32_t base = (vdec_hw_reg_read(ops, VP8_REG_VLDTOP_SEG_ID) >> 4) << 2;

    for (uint32_t i = 0U; i < VP8_SRAM_WORDS; i += 4U) {
        for (int32_t j = 3; j >= 0; j--) {
            uint32_t idx = i + (uint32_t)j;
            vdec_hw_reg_write(ops, VP8_REG_MC_SRAM_ADDR, base + idx);
            h->sram_save[idx] = vdec_hw_reg_read(ops, VP8_REG_MC_SRAM_DATA);
        }
    }
}

static void vp8_hw_flush_ctx_probs(const struct vdec_hw_ops *ops,
                                   const struct vp8_probs *p,
                                   bool is_inter) {
    uint32_t w;

    if (!is_inter) {
        vdec_hw_reg_write(ops, VP8_REG_VLD_MV_HEAD, 0x8080A2A4U);

        vdec_hw_reg_write(ops, VP8_REG_VLD_CTX_ADDR, 0x0CU);
        vdec_hw_reg_write(ops, VP8_REG_VLD_CTX_DATA, 0x93AC92E1U);
        vdec_hw_reg_write(ops, VP8_REG_VLD_CTX_DATA, 0x009C27D6U);

        vdec_hw_reg_write(ops, VP8_REG_VLD_CTX_ADDR, 0x10U);
        vdec_hw_reg_write(ops, VP8_REG_VLD_CTX_DATA, 0x4B848180U);
        vdec_hw_reg_write(ops, VP8_REG_VLD_CTX_DATA, 0xEFCEB291U);
        vdec_hw_reg_write(ops, VP8_REG_VLD_CTX_DATA, 0x0000FEFEU);

        vdec_hw_reg_write(ops, VP8_REG_VLD_CTX_ADDR, 0x14U);
        vdec_hw_reg_write(ops, VP8_REG_VLD_CTX_DATA, 0xEB77AACCU);
        vdec_hw_reg_write(ops, VP8_REG_VLD_CTX_DATA, 0x00E48CE6U);

        vdec_hw_reg_write(ops, VP8_REG_VLD_CTX_ADDR, 0x18U);
        vdec_hw_reg_write(ops, VP8_REG_VLD_CTX_DATA, 0x4A828280U);
        vdec_hw_reg_write(ops, VP8_REG_VLD_CTX_DATA, 0xECCBB494U);
        vdec_hw_reg_write(ops, VP8_REG_VLD_CTX_DATA, 0x0000FEFEU);
        return;
    }

    vdec_hw_reg_write(ops, VP8_REG_VLD_CTX_ADDR, 0x04U);
    w = (uint32_t)p->y_mode[0] | ((uint32_t)p->y_mode[1] << 8) |
        ((uint32_t)p->y_mode[2] << 16) | ((uint32_t)p->y_mode[3] << 24);
    vdec_hw_reg_write(ops, VP8_REG_VLD_CTX_DATA, w);

    vdec_hw_reg_write(ops, VP8_REG_VLD_CTX_ADDR, 0x08U);
    w = (uint32_t)p->uv_mode[0] | ((uint32_t)p->uv_mode[1] << 8) |
        ((uint32_t)p->uv_mode[2] << 16);
    vdec_hw_reg_write(ops, VP8_REG_VLD_CTX_DATA, w);

    w = (uint32_t)p->mv[1][0] | ((uint32_t)p->mv[0][0] << 8) |
        ((uint32_t)p->mv[1][1] << 16) | ((uint32_t)p->mv[0][1] << 24);
    vdec_hw_reg_write(ops, VP8_REG_VLD_MV_HEAD, w);

    vdec_hw_reg_write(ops, VP8_REG_VLD_CTX_ADDR, 0x0CU);
    w = (uint32_t)p->mv[0][2] | ((uint32_t)p->mv[0][3] << 8) |
        ((uint32_t)p->mv[0][4] << 16) | ((uint32_t)p->mv[0][5] << 24);
    vdec_hw_reg_write(ops, VP8_REG_VLD_CTX_DATA, w);
    w = (uint32_t)p->mv[0][6] | ((uint32_t)p->mv[0][7] << 8) |
        ((uint32_t)p->mv[0][8] << 16);
    vdec_hw_reg_write(ops, VP8_REG_VLD_CTX_DATA, w);

    vdec_hw_reg_write(ops, VP8_REG_VLD_CTX_ADDR, 0x10U);
    w = (uint32_t)p->mv[0][9] | ((uint32_t)p->mv[0][10] << 8) |
        ((uint32_t)p->mv[0][11] << 16) | ((uint32_t)p->mv[0][12] << 24);
    vdec_hw_reg_write(ops, VP8_REG_VLD_CTX_DATA, w);
    w = (uint32_t)p->mv[0][13] | ((uint32_t)p->mv[0][14] << 8) |
        ((uint32_t)p->mv[0][15] << 16) | ((uint32_t)p->mv[0][16] << 24);
    vdec_hw_reg_write(ops, VP8_REG_VLD_CTX_DATA, w);
    w = (uint32_t)p->mv[0][17] | ((uint32_t)p->mv[0][18] << 8);
    vdec_hw_reg_write(ops, VP8_REG_VLD_CTX_DATA, w);

    vdec_hw_reg_write(ops, VP8_REG_VLD_CTX_ADDR, 0x14U);
    w = (uint32_t)p->mv[1][2] | ((uint32_t)p->mv[1][3] << 8) |
        ((uint32_t)p->mv[1][4] << 16) | ((uint32_t)p->mv[1][5] << 24);
    vdec_hw_reg_write(ops, VP8_REG_VLD_CTX_DATA, w);
    w = (uint32_t)p->mv[1][6] | ((uint32_t)p->mv[1][7] << 8) |
        ((uint32_t)p->mv[1][8] << 16);
    vdec_hw_reg_write(ops, VP8_REG_VLD_CTX_DATA, w);

    vdec_hw_reg_write(ops, VP8_REG_VLD_CTX_ADDR, 0x18U);
    w = (uint32_t)p->mv[1][9] | ((uint32_t)p->mv[1][10] << 8) |
        ((uint32_t)p->mv[1][11] << 16) | ((uint32_t)p->mv[1][12] << 24);
    vdec_hw_reg_write(ops, VP8_REG_VLD_CTX_DATA, w);
    w = (uint32_t)p->mv[1][13] | ((uint32_t)p->mv[1][14] << 8) |
        ((uint32_t)p->mv[1][15] << 16) | ((uint32_t)p->mv[1][16] << 24);
    vdec_hw_reg_write(ops, VP8_REG_VLD_CTX_DATA, w);
    w = (uint32_t)p->mv[1][17] | ((uint32_t)p->mv[1][18] << 8);
    vdec_hw_reg_write(ops, VP8_REG_VLD_CTX_DATA, w);
}

static void vp8_hw_load_ctx_probs(const struct vdec_hw_ops *ops, struct vp8_probs *p) {
    uint32_t w;

    vdec_hw_reg_write(ops, VP8_REG_VLD_CTX_ADDR, 0x04U);
    w = vdec_hw_reg_read(ops, VP8_REG_VLD_CTX_DATA);
    p->y_mode[0] = (uint8_t)(w & 0xFFU);
    p->y_mode[1] = (uint8_t)((w >> 8) & 0xFFU);
    p->y_mode[2] = (uint8_t)((w >> 16) & 0xFFU);
    p->y_mode[3] = (uint8_t)((w >> 24) & 0xFFU);

    vdec_hw_reg_write(ops, VP8_REG_VLD_CTX_ADDR, 0x08U);
    w = vdec_hw_reg_read(ops, VP8_REG_VLD_CTX_DATA);
    p->uv_mode[0] = (uint8_t)(w & 0xFFU);
    p->uv_mode[1] = (uint8_t)((w >> 8) & 0xFFU);
    p->uv_mode[2] = (uint8_t)((w >> 16) & 0xFFU);

    w = vdec_hw_reg_read(ops, VP8_REG_VLD_MV_HEAD);
    p->mv[1][0] = (uint8_t)(w & 0xFFU);
    p->mv[0][0] = (uint8_t)((w >> 8) & 0xFFU);
    p->mv[1][1] = (uint8_t)((w >> 16) & 0xFFU);
    p->mv[0][1] = (uint8_t)((w >> 24) & 0xFFU);

    vdec_hw_reg_write(ops, VP8_REG_VLD_CTX_ADDR, 0x0CU);
    w = vdec_hw_reg_read(ops, VP8_REG_VLD_CTX_DATA);
    p->mv[0][2] = (uint8_t)(w & 0xFFU);
    p->mv[0][3] = (uint8_t)((w >> 8) & 0xFFU);
    p->mv[0][4] = (uint8_t)((w >> 16) & 0xFFU);
    p->mv[0][5] = (uint8_t)((w >> 24) & 0xFFU);
    w = vdec_hw_reg_read(ops, VP8_REG_VLD_CTX_DATA);
    p->mv[0][6] = (uint8_t)(w & 0xFFU);
    p->mv[0][7] = (uint8_t)((w >> 8) & 0xFFU);
    p->mv[0][8] = (uint8_t)((w >> 16) & 0xFFU);

    vdec_hw_reg_write(ops, VP8_REG_VLD_CTX_ADDR, 0x10U);
    w = vdec_hw_reg_read(ops, VP8_REG_VLD_CTX_DATA);
    p->mv[0][9] = (uint8_t)(w & 0xFFU);
    p->mv[0][10] = (uint8_t)((w >> 8) & 0xFFU);
    p->mv[0][11] = (uint8_t)((w >> 16) & 0xFFU);
    p->mv[0][12] = (uint8_t)((w >> 24) & 0xFFU);
    w = vdec_hw_reg_read(ops, VP8_REG_VLD_CTX_DATA);
    p->mv[0][13] = (uint8_t)(w & 0xFFU);
    p->mv[0][14] = (uint8_t)((w >> 8) & 0xFFU);
    p->mv[0][15] = (uint8_t)((w >> 16) & 0xFFU);
    p->mv[0][16] = (uint8_t)((w >> 24) & 0xFFU);
    w = vdec_hw_reg_read(ops, VP8_REG_VLD_CTX_DATA);
    p->mv[0][17] = (uint8_t)(w & 0xFFU);
    p->mv[0][18] = (uint8_t)((w >> 8) & 0xFFU);

    vdec_hw_reg_write(ops, VP8_REG_VLD_CTX_ADDR, 0x14U);
    w = vdec_hw_reg_read(ops, VP8_REG_VLD_CTX_DATA);
    p->mv[1][2] = (uint8_t)(w & 0xFFU);
    p->mv[1][3] = (uint8_t)((w >> 8) & 0xFFU);
    p->mv[1][4] = (uint8_t)((w >> 16) & 0xFFU);
    p->mv[1][5] = (uint8_t)((w >> 24) & 0xFFU);
    w = vdec_hw_reg_read(ops, VP8_REG_VLD_CTX_DATA);
    p->mv[1][6] = (uint8_t)(w & 0xFFU);
    p->mv[1][7] = (uint8_t)((w >> 8) & 0xFFU);
    p->mv[1][8] = (uint8_t)((w >> 16) & 0xFFU);

    vdec_hw_reg_write(ops, VP8_REG_VLD_CTX_ADDR, 0x18U);
    w = vdec_hw_reg_read(ops, VP8_REG_VLD_CTX_DATA);
    p->mv[1][9] = (uint8_t)(w & 0xFFU);
    p->mv[1][10] = (uint8_t)((w >> 8) & 0xFFU);
    p->mv[1][11] = (uint8_t)((w >> 16) & 0xFFU);
    p->mv[1][12] = (uint8_t)((w >> 24) & 0xFFU);
    w = vdec_hw_reg_read(ops, VP8_REG_VLD_CTX_DATA);
    p->mv[1][13] = (uint8_t)(w & 0xFFU);
    p->mv[1][14] = (uint8_t)((w >> 8) & 0xFFU);
    p->mv[1][15] = (uint8_t)((w >> 16) & 0xFFU);
    p->mv[1][16] = (uint8_t)((w >> 24) & 0xFFU);
    w = vdec_hw_reg_read(ops, VP8_REG_VLD_CTX_DATA);
    p->mv[1][17] = (uint8_t)(w & 0xFFU);
    p->mv[1][18] = (uint8_t)((w >> 8) & 0xFFU);
}

static void vp8_hw_flush_coef_probs(const struct vdec_hw_ops *ops, const struct vp8_probs *p) {
    uint32_t addr = 0U;

    for (uint32_t t = 0U; t < 4U; t++) {
        for (uint32_t b = 0U; b < 8U; b++) {
            for (uint32_t c = 0U; c < 3U; c++) {
                const uint8_t *cp = p->coef[t][b][c];
                uint32_t w0 = (uint32_t)cp[0] | ((uint32_t)cp[1] << 8) |
                              ((uint32_t)cp[2] << 16) | ((uint32_t)cp[3] << 24);
                uint32_t w1 = (uint32_t)cp[4] | ((uint32_t)cp[5] << 8) |
                              ((uint32_t)cp[6] << 16) | ((uint32_t)cp[7] << 24);
                uint32_t w2 = (uint32_t)cp[8] | ((uint32_t)cp[9] << 8) |
                              ((uint32_t)cp[10] << 16);

                vdec_hw_reg_write(ops, VP8_REG_VLD_COEF_ADDR, addr);
                vdec_hw_reg_write(ops, VP8_REG_VLD_COEF_DATA, w0);
                vdec_hw_reg_write(ops, VP8_REG_VLD_COEF_DATA, w1);
                vdec_hw_reg_write(ops, VP8_REG_VLD_COEF_DATA, w2);
                addr += 4U;
            }
        }
    }
}

static void vp8_hw_load_coef_probs(const struct vdec_hw_ops *ops, struct vp8_probs *p) {
    uint32_t addr = 0U;

    for (uint32_t t = 0U; t < 4U; t++) {
        for (uint32_t b = 0U; b < 8U; b++) {
            for (uint32_t c = 0U; c < 3U; c++) {
                uint8_t *cp = p->coef[t][b][c];
                uint32_t w0;
                uint32_t w1;
                uint32_t w2;

                vdec_hw_reg_write(ops, VP8_REG_VLD_COEF_ADDR, addr);
                w0 = vdec_hw_reg_read(ops, VP8_REG_VLD_COEF_DATA);
                w1 = vdec_hw_reg_read(ops, VP8_REG_VLD_COEF_DATA);
                w2 = vdec_hw_reg_read(ops, VP8_REG_VLD_COEF_DATA);
                cp[0] = (uint8_t)(w0 & 0xFFU);
                cp[1] = (uint8_t)((w0 >> 8) & 0xFFU);
                cp[2] = (uint8_t)((w0 >> 16) & 0xFFU);
                cp[3] = (uint8_t)((w0 >> 24) & 0xFFU);
                cp[4] = (uint8_t)(w1 & 0xFFU);
                cp[5] = (uint8_t)((w1 >> 8) & 0xFFU);
                cp[6] = (uint8_t)((w1 >> 16) & 0xFFU);
                cp[7] = (uint8_t)((w1 >> 24) & 0xFFU);
                cp[8] = (uint8_t)(w2 & 0xFFU);
                cp[9] = (uint8_t)((w2 >> 8) & 0xFFU);
                cp[10] = (uint8_t)((w2 >> 16) & 0xFFU);
                addr += 4U;
            }
        }
    }
}

static void vp8_hw_write_dequant(struct vdec_vp8_ctx *h, const struct vp8_frame_info *fi) {
    const struct vdec_hw_ops *ops = &h->hw;

    for (uint32_t s = 0U; s < 4U; s++) {
        int32_t q = (int32_t)fi->y_ac_qi;
        uint32_t y1_dc;
        uint32_t y1_ac;
        uint32_t y2_dc;
        uint32_t y2_ac;
        uint32_t uv_dc;
        uint32_t uv_ac;

        if (h->seg_enabled) {
            q = h->seg_abs_delta ? (int32_t)h->seg_q[s] : (q + (int32_t)h->seg_q[s]);
        }
        q = vp8_clamp_i32(q, 0, 127);

        y1_dc = vp8_dc_qlookup[vp8_clamp_i32(q + fi->y_dc_delta, 0, 127)];
        y1_ac = vp8_ac_qlookup[q];
        y2_dc = (uint32_t)vp8_dc_qlookup[vp8_clamp_i32(q + fi->y2_dc_delta, 0, 127)] * 2U;
        y2_ac = ((uint32_t)vp8_ac_qlookup[vp8_clamp_i32(q + fi->y2_ac_delta, 0, 127)] * 155U) / 100U;
        if (y2_ac < 8U) {
            y2_ac = 8U;
        }
        uv_dc = vp8_dc_qlookup[vp8_clamp_i32(q + fi->uv_dc_delta, 0, 127)];
        if (uv_dc > 132U) {
            uv_dc = 132U;
        }
        uv_ac = vp8_ac_qlookup[vp8_clamp_i32(q + fi->uv_ac_delta, 0, 127)];

        vdec_hw_reg_write(ops, VDEC_REG_VLD_SCALE_ADDR, s * 16U + 0U);
        vdec_hw_reg_write(ops, VDEC_REG_VLD_SCALE_DATA, (y2_dc << 16) | (y2_ac & 0xFFFFU));
        vdec_hw_reg_write(ops, VDEC_REG_VLD_SCALE_ADDR, s * 16U + 4U);
        vdec_hw_reg_write(ops, VDEC_REG_VLD_SCALE_DATA, (y1_dc << 16) | (y1_ac & 0xFFFFU));
        vdec_hw_reg_write(ops, VDEC_REG_VLD_SCALE_ADDR, s * 16U + 8U);
        vdec_hw_reg_write(ops, VDEC_REG_VLD_SCALE_DATA, (uv_dc << 16) | (uv_ac & 0xFFFFU));
    }
}

static int vp8_hw_dec_reset(const struct vdec_hw_ops *ops,
                            uint32_t fifo_sa,
                            uint32_t fifo_ea) {
    uint32_t wptr = fifo_ea + VP8_BS_TAIL_PAD;
    int rc = -ETIMEDOUT;

    for (uint32_t retry = 0U; retry < 10U; retry++) {
        vp8_hw_reset_vld(ops, false);
        rc = vp8_hw_init_barrel_shifter(ops, 0U, fifo_sa, fifo_ea, fifo_sa, wptr);
        if (rc == 0) {
            break;
        }
    }
    if (rc != 0) {
        return rc;
    }
    vdec_hw_reg_write(ops, VP8_REG_VLD_PART_RST, 1U);
    vdec_hw_reg_write(ops, VP8_REG_VLD_PART_RST, 0U);
    vp8_hw_reset_vld(ops, true);
    vdec_hw_reg_write(ops, VDEC_VP8VLD2_OFF + 0x0B4U, fifo_sa >> 6);
    vdec_hw_reg_write(ops, VDEC_VP8VLD2_OFF + 0x0B8U, wptr >> 6);
    vdec_hw_reg_write(ops, VDEC_REG_MISC_MODE, 1U);
    return 0;
}

static int vp8_hw_parse_frame_header(struct vdec_vp8_ctx *h,
                                     uint32_t fifo_sa,
                                     uint32_t frame_size,
                                     struct vp8_frame_info *fi,
                                     struct vp8_probs *saved_probs) {
    const struct vdec_hw_ops *ops = &h->hw;
    uint32_t fifo_ea = fifo_sa + frame_size;
    uint32_t raw_tag;
    uint32_t tag;
    uint32_t hdr_len;
    uint32_t mb_w;
    uint32_t mb_h;
    uint32_t tok_pa;
    uint32_t num_parts;
    uint32_t part_pa;
    uint32_t rem;
    uint32_t reg_ac;
    int rc;

    memset(fi, 0, sizeof(*fi));
    raw_tag = vp8_hw_vld_get_bits(ops, 0U, 24U);
    tag = ((raw_tag & 0xFFU) << 16) | (raw_tag & 0xFF00U) | ((raw_tag >> 16) & 0xFFU);

    fi->frame_type = (uint8_t)(tag & 1U);
    fi->version = (uint8_t)((tag >> 1) & 7U);
    fi->show_frame = (uint8_t)((tag >> 4) & 1U);
    fi->first_part_size = (tag >> 5) & 0x7FFFFU;

    if (fi->frame_type == 0U) {
        uint32_t sc = vp8_hw_vld_get_bits(ops, 0U, 24U);
        uint32_t w_be = vp8_hw_vld_get_bits(ops, 0U, 16U);
        uint32_t h_be = vp8_hw_vld_get_bits(ops, 0U, 16U);
        if (sc != 0x009D012AU) {
            return -EINVAL;
        }
        fi->width = (((w_be & 0xFFU) << 8) | ((w_be >> 8) & 0xFFU)) & 0x3FFFU;
        fi->height = (((h_be & 0xFFU) << 8) | ((h_be >> 8) & 0xFFU)) & 0x3FFFU;
        hdr_len = 10U;
    } else {
        fi->width = h->cfg_pic_w;
        fi->height = h->cfg_pic_h;
        hdr_len = 3U;
    }

    if (fi->width < 64U || fi->height < 64U || fi->width > 1920U || fi->height > 1088U ||
        fi->width != h->cfg_pic_w || fi->height != h->cfg_pic_h ||
        hdr_len + fi->first_part_size > frame_size) {
        return -EINVAL;
    }

    mb_w = (fi->width + 15U) >> 4;
    mb_h = (fi->height + 15U) >> 4;
    vdec_hw_reg_write(ops, VDEC_REG_VLDTOP_PIC_MB,
                      ((mb_w - 1U) & 0x3FFU) | (((mb_h - 1U) & 0x3FFU) << 16));
    vdec_hw_reg_write(ops, VP8_REG_VLD_HDR0,
                      (fi->frame_type & 1U) |
                      (((uint32_t)fi->version & 7U) << 1) |
                      (((fi->first_part_size + hdr_len) & 0x7FFFFU) << 8));

    if (fi->frame_type == 0U) {
        vp8_hw_flush_ctx_probs(ops, &h->probs, false);
    }

    vp8_hw_init_bool_coder(ops, 0U);

    if (fi->frame_type == 0U) {
        fi->color_space = (uint8_t)vp8_hw_vld_read_lit(ops, 1U);
        fi->clamping_type = (uint8_t)vp8_hw_vld_read_lit(ops, 1U);
        h->cfg_color_space = fi->color_space;
        vp8_reset_probs(&h->probs);
        h->seg_enabled = 0U;
        h->seg_update_map = 0U;
        h->seg_abs_delta = 0U;
        memset(h->seg_q, 0, sizeof(h->seg_q));
        memset(h->seg_lf, 0, sizeof(h->seg_lf));
        memset(h->seg_tree_probs, 255, sizeof(h->seg_tree_probs));
        h->lf_delta_enabled = 0U;
        memset(h->ref_lf_deltas, 0, sizeof(h->ref_lf_deltas));
        memset(h->mode_lf_deltas, 0, sizeof(h->mode_lf_deltas));
    }

    h->seg_enabled = (uint8_t)vp8_hw_vld_read_lit(ops, 1U);
    h->seg_update_map = 0U;
    if (h->seg_enabled) {
        uint8_t update_data;
        h->seg_update_map = (uint8_t)vp8_hw_vld_read_lit(ops, 1U);
        update_data = (uint8_t)vp8_hw_vld_read_lit(ops, 1U);
        if (update_data) {
            h->seg_abs_delta = (uint8_t)vp8_hw_vld_read_lit(ops, 1U);
            for (uint32_t i = 0U; i < 4U; i++) {
                h->seg_q[i] = vp8_hw_vld_read_lit(ops, 1U) ?
                              (int8_t)vp8_hw_vld_read_signed(ops, 7U) : 0;
            }
            for (uint32_t i = 0U; i < 4U; i++) {
                h->seg_lf[i] = vp8_hw_vld_read_lit(ops, 1U) ?
                               (int8_t)vp8_hw_vld_read_signed(ops, 6U) : 0;
            }
        }
        if (h->seg_update_map) {
            for (uint32_t i = 0U; i < 3U; i++) {
                h->seg_tree_probs[i] = vp8_hw_vld_read_lit(ops, 1U) ?
                                       (uint8_t)vp8_hw_vld_read_lit(ops, 8U) : 255U;
            }
        }
        vdec_hw_reg_write(ops, VP8_REG_VLD_CTX_ADDR, 0U);
        vdec_hw_reg_write(ops, VP8_REG_VLD_CTX_DATA,
                          (uint32_t)h->seg_tree_probs[0] |
                          ((uint32_t)h->seg_tree_probs[1] << 8) |
                          ((uint32_t)h->seg_tree_probs[2] << 16));
    }

    fi->filter_type = (uint8_t)vp8_hw_vld_read_lit(ops, 1U);
    fi->filter_level = (uint8_t)vp8_hw_vld_read_lit(ops, 6U);
    fi->sharpness = (uint8_t)vp8_hw_vld_read_lit(ops, 3U);
    h->lf_delta_enabled = (uint8_t)vp8_hw_vld_read_lit(ops, 1U);
    if (h->lf_delta_enabled) {
        if (vp8_hw_vld_read_lit(ops, 1U) != 0U) {
            for (uint32_t i = 0U; i < 4U; i++) {
                if (vp8_hw_vld_read_lit(ops, 1U) != 0U) {
                    h->ref_lf_deltas[i] = (int8_t)vp8_hw_vld_read_signed(ops, 6U);
                }
            }
            for (uint32_t i = 0U; i < 4U; i++) {
                if (vp8_hw_vld_read_lit(ops, 1U) != 0U) {
                    h->mode_lf_deltas[i] = (int8_t)vp8_hw_vld_read_signed(ops, 6U);
                }
            }
        }
    }

    tok_pa = fifo_sa + hdr_len + fi->first_part_size;
    rc = -ETIMEDOUT;
    for (uint32_t retry = 0U; retry < 10U; retry++) {
        rc = vp8_hw_init_barrel_shifter(ops, 1U, fifo_sa, fifo_ea, tok_pa,
                                        fifo_ea + VP8_BS_TAIL_PAD);
        if (rc == 0) {
            break;
        }
        vp8_hw_reset_vld(ops, true);
    }
    if (rc != 0) {
        return rc;
    }

    fi->nbr_dct_log2 = (uint8_t)vp8_hw_vld_read_lit(ops, 2U);
    num_parts = 1U << (fi->nbr_dct_log2 & 3U);
    if (hdr_len + fi->first_part_size + 3U * (num_parts - 1U) > frame_size) {
        return -EINVAL;
    }

    part_pa = tok_pa + 3U * (num_parts - 1U);
    rem = frame_size - hdr_len - fi->first_part_size - 3U * (num_parts - 1U);
    for (uint32_t p = 0U; p < num_parts; p++) {
        vdec_hw_reg_write(ops, VP8_REG_VLD_PART_ADDR_BASE + p * 4U, part_pa);
        if (p + 1U < num_parts) {
            uint32_t raw_sz = vp8_hw_vld_get_bits(ops, 1U, 24U);
            uint32_t psz = ((raw_sz & 0xFFU) << 16) |
                           (raw_sz & 0xFF00U) |
                           ((raw_sz >> 16) & 0xFFU);
            if (psz > rem) {
                psz = rem;
            }
            vdec_hw_reg_write(ops, VP8_REG_VLD_PART_SIZE_BASE + p * 4U, psz);
            part_pa += psz;
            rem -= psz;
        } else {
            vdec_hw_reg_write(ops, VP8_REG_VLD_PART_SIZE_BASE + p * 4U, rem);
        }
    }

    vdec_hw_reg_write(ops, VP8_REG_VLD_PART_RST, 0x100U);
    vdec_hw_reg_write(ops, VP8_REG_VLD_PART_RST, 0U);
    (void)vdec_hw_reg_read(ops, VP8_REG_VLD_PART_RST);
    (void)vdec_hw_reg_read(ops, VP8_REG_VLD_PART_RST);
    (void)vdec_hw_reg_read(ops, VP8_REG_VLD_PART_RST);
    vp8_hw_init_bool_coder(ops, 1U);

    fi->y_ac_qi = (uint8_t)vp8_hw_vld_read_lit(ops, 7U);
    fi->y_dc_delta = vp8_hw_vld_read_delta_q(ops);
    fi->y2_dc_delta = vp8_hw_vld_read_delta_q(ops);
    fi->y2_ac_delta = vp8_hw_vld_read_delta_q(ops);
    fi->uv_dc_delta = vp8_hw_vld_read_delta_q(ops);
    fi->uv_ac_delta = vp8_hw_vld_read_delta_q(ops);
    vp8_hw_write_dequant(h, fi);

    if (fi->frame_type == 0U) {
        fi->refresh_entropy_probs = (uint8_t)vp8_hw_vld_read_lit(ops, 1U);
        fi->refresh_last = 1U;
        fi->refresh_golden = 1U;
        fi->refresh_altref = 1U;
    } else {
        fi->refresh_golden = (uint8_t)vp8_hw_vld_read_lit(ops, 1U);
        fi->refresh_altref = (uint8_t)vp8_hw_vld_read_lit(ops, 1U);
        if (!fi->refresh_golden) {
            fi->copy_to_golden = (uint8_t)vp8_hw_vld_read_lit(ops, 2U);
        }
        if (!fi->refresh_altref) {
            fi->copy_to_altref = (uint8_t)vp8_hw_vld_read_lit(ops, 2U);
        }
        fi->sign_bias_golden = (uint8_t)vp8_hw_vld_read_lit(ops, 1U);
        fi->sign_bias_altref = (uint8_t)vp8_hw_vld_read_lit(ops, 1U);
        vdec_hw_reg_write(ops, VP8_REG_MV_SIGN_BIAS,
                          (fi->sign_bias_golden & 1U) |
                          (((uint32_t)fi->sign_bias_altref & 1U) << 1));
        fi->refresh_entropy_probs = (uint8_t)vp8_hw_vld_read_lit(ops, 1U);
        fi->refresh_last = (uint8_t)vp8_hw_vld_read_lit(ops, 1U);
    }

    if (!fi->refresh_entropy_probs && saved_probs) {
        *saved_probs = h->probs;
    }

    vp8_hw_flush_coef_probs(ops, &h->probs);
    vdec_hw_reg_write(ops, VP8_REG_VLD_COEF_UPD, 1U);
    {
        bool ok = false;
        for (uint32_t i = 0U; i < 50000U; i++) {
            if (vdec_hw_reg_read(ops, VP8_REG_VLD_COEF_UPD) == 0U) {
                ok = true;
                break;
            }
        }
        if (!ok) {
            return -ETIMEDOUT;
        }
    }

    fi->mb_no_skip_coeff = (uint8_t)vp8_hw_vld_read_lit(ops, 1U);

    reg_ac = ((uint32_t)fi->clamping_type & 1U) |
             (((uint32_t)h->seg_enabled & 1U) << 4) |
             (((h->seg_enabled && h->seg_update_map) ? 1U : 0U) << 8) |
             (((uint32_t)fi->nbr_dct_log2 & 3U) << 12) |
             (((uint32_t)fi->mb_no_skip_coeff & 1U) << 16);
    vdec_hw_reg_write(ops, VP8_REG_VLD_HDR1, reg_ac);

    if (fi->mb_no_skip_coeff) {
        fi->prob_skip_false = (uint8_t)vp8_hw_vld_read_lit(ops, 8U);
    }

    if (fi->frame_type == 0U) {
        if (fi->mb_no_skip_coeff) {
            vdec_hw_reg_write(ops, VP8_REG_VLD_PROB_HDR, fi->prob_skip_false);
        }
    } else {
        fi->prob_intra = (uint8_t)vp8_hw_vld_read_lit(ops, 8U);
        fi->prob_last = (uint8_t)vp8_hw_vld_read_lit(ops, 8U);
        fi->prob_gf = (uint8_t)vp8_hw_vld_read_lit(ops, 8U);
        vdec_hw_reg_write(ops, VP8_REG_VLD_PROB_HDR,
                          (uint32_t)fi->prob_skip_false |
                          ((uint32_t)fi->prob_intra << 8) |
                          ((uint32_t)fi->prob_last << 16) |
                          ((uint32_t)fi->prob_gf << 24));
        if (vp8_hw_vld_read_lit(ops, 1U) != 0U) {
            for (uint32_t i = 0U; i < 4U; i++) {
                h->probs.y_mode[i] = (uint8_t)vp8_hw_vld_read_lit(ops, 8U);
            }
        }
        if (vp8_hw_vld_read_lit(ops, 1U) != 0U) {
            for (uint32_t i = 0U; i < 3U; i++) {
                h->probs.uv_mode[i] = (uint8_t)vp8_hw_vld_read_lit(ops, 8U);
            }
        }
        vp8_hw_flush_ctx_probs(ops, &h->probs, true);
        vdec_hw_reg_write(ops, VP8_REG_VLD_MV_UPD, 1U);
        {
            bool ok = false;
            for (uint32_t i = 0U; i < 50000U; i++) {
                if (vdec_hw_reg_read(ops, VP8_REG_VLD_MV_UPD) == 0U) {
                    ok = true;
                    break;
                }
            }
            if (!ok) {
                return -ETIMEDOUT;
            }
        }
    }

    return 0;
}

static uint32_t vp8_ver_mc_flags(uint8_t version) {
    switch (version) {
    case 0U:
        return 0x10U;
    case 3U:
        return 0x100U;
    default:
        return 0U;
    }
}

static int vp8_hw_dec_start_and_wait(struct vdec_vp8_ctx *h,
                                     const struct vp8_frame_info *fi,
                                     uint64_t cur_y_dma,
                                     uint64_t cur_c_dma,
                                     uint32_t *out_hw_err) {
    const struct vdec_hw_ops *ops = &h->hw;
    uint32_t aligned_w = vp8_align_up(fi->width, 16U);
    uint32_t aligned_h16 = vp8_align_up(fi->height, 16U);
    uint32_t mb_w = aligned_w >> 4;
    uint32_t mb_h = aligned_h16 >> 4;
    uint32_t c_offset = (cur_c_dma >= cur_y_dma) ?
                        (uint32_t)(cur_c_dma - cur_y_dma) :
                        (h->cfg_buf_w * h->cfg_buf_h);
    uint32_t last_y = (h->ref_last >= 0 && h->pool[h->ref_last].in_use) ?
                      (uint32_t)h->pool[h->ref_last].y_dma : (uint32_t)cur_y_dma;
    uint32_t golden_y = (h->ref_golden >= 0 && h->pool[h->ref_golden].in_use) ?
                        (uint32_t)h->pool[h->ref_golden].y_dma : (uint32_t)cur_y_dma;
    uint32_t altref_y = (h->ref_altref >= 0 && h->pool[h->ref_altref].in_use) ?
                        (uint32_t)h->pool[h->ref_altref].y_dma : (uint32_t)cur_y_dma;
    uint32_t mc97c;
    uint32_t wp_saved;
    uint32_t arm5c;
    uint32_t pp_en;
    int32_t isr_status = 0;
    uint32_t pfr;
    uint32_t vokr;
    int rc;

    vdec_hw_reg_write(ops, VP8_REG_MC_PIC_W, aligned_w & 0xFFF0U);
    vdec_hw_reg_write(ops, VP8_REG_MC_PIC_H, aligned_h16 & 0xFFF0U);
    (void)vdec_hw_reg_read(ops, VP8_REG_VLD_INFO_120);
    vdec_hw_reg_write(ops, VP8_REG_MC_STRIDE_MB, mb_w & 0x3FFU);

    mc97c = vdec_hw_reg_read(ops, VP8_REG_MC_VER_CFG);
    vdec_hw_reg_write(ops, VP8_REG_MC_VER_CFG, (mc97c & 1U) | vp8_ver_mc_flags(fi->version));

    vdec_hw_reg_write(ops, VP8_REG_MC_C_OFFSET, c_offset);
    vdec_hw_reg_write(ops, VP8_REG_MC_LAST_Y, last_y);
    vdec_hw_reg_write(ops, VP8_REG_MC_GOLDEN_Y, golden_y);
    vdec_hw_reg_write(ops, VP8_REG_MC_ALTREF_Y, altref_y);

    vdec_hw_reg_write(ops, VP8_REG_MC_PP_EN, 1U);
    vdec_hw_reg_write(ops, VP8_REG_MC_PP_CFG1, 1U);
    vdec_hw_reg_write(ops, VP8_REG_MC_OUT_Y, (uint32_t)cur_y_dma >> 9);
    vdec_hw_reg_write(ops, VP8_REG_MC_OUT_C, (uint32_t)cur_c_dma >> 8);
    vdec_hw_reg_write(ops, VP8_REG_MC_OUT_PITCH, mb_w);
    vdec_hw_reg_write(ops, VP8_REG_MC_MB_X_MAX, mb_w - 1U);
    vdec_hw_reg_write(ops, VP8_REG_MC_MB_Y_MAX, mb_h - 1U);
    vdec_hw_reg_write(ops, VP8_REG_MC_CFG_57C, 0U);

    vdec_hw_reg_write(ops, VP8_REG_VLDTOP_SEG_ID, (uint32_t)h->seg_id_buf.iova);
    vdec_hw_reg_write(ops, VP8_REG_MC_VLD_WRAP, (uint32_t)h->vld_wrap_buf.iova);
    vdec_hw_reg_write(ops, VP8_REG_MC_PP_WRAP, (uint32_t)h->pp_wrap_buf.iova);

    wp_saved = vdec_hw_reg_read(ops, VDEC_REG_MISC_WP_SAVED);
    vdec_hw_reg_write(ops, VDEC_REG_MISC_WP_SAVED, wp_saved | 1U);

    if (fi->filter_level >= 1U) {
        uint32_t seg_lvls = 0U;
        uint32_t ref_d = ((uint32_t)(uint8_t)h->ref_lf_deltas[0]) |
                         ((uint32_t)(uint8_t)h->ref_lf_deltas[1] << 8) |
                         ((uint32_t)(uint8_t)h->ref_lf_deltas[2] << 16) |
                         ((uint32_t)(uint8_t)h->ref_lf_deltas[3] << 24);
        uint32_t mode_d = ((uint32_t)(uint8_t)h->mode_lf_deltas[0]) |
                          ((uint32_t)(uint8_t)h->mode_lf_deltas[1] << 8) |
                          ((uint32_t)(uint8_t)h->mode_lf_deltas[2] << 16) |
                          ((uint32_t)(uint8_t)h->mode_lf_deltas[3] << 24);

        for (uint32_t s = 0U; s < 4U; s++) {
            int32_t lv = (int32_t)fi->filter_level;
            if (h->seg_enabled) {
                lv = h->seg_abs_delta ? (int32_t)h->seg_lf[s] : (lv + (int32_t)h->seg_lf[s]);
            }
            lv = vp8_clamp_i32(lv, 0, 63);
            seg_lvls |= ((uint32_t)lv << (s * 8U));
        }

        vdec_hw_reg_write(ops, VP8_REG_MC_PP_CFG0, (fi->filter_type == 0U) ? 3U : 2U);
        vdec_hw_reg_write(ops, VP8_REG_PP_LF_CFG,
                          1U |
                          (((uint32_t)fi->filter_type & 1U) << 4) |
                          (((uint32_t)h->lf_delta_enabled & 1U) << 8) |
                          (((uint32_t)fi->frame_type & 1U) << 12) |
                          (((uint32_t)fi->sharpness & 7U) << 16));
        vdec_hw_reg_write(ops, VP8_REG_PP_LF_SEG_LVL, seg_lvls);
        vdec_hw_reg_write(ops, VP8_REG_PP_LF_REF_DELTA, ref_d);
        vdec_hw_reg_write(ops, VP8_REG_PP_LF_MODE_DELTA, mode_d);
    }

    {
        uint64_t y_bytes = (uint64_t)h->cfg_buf_w * (uint64_t)h->cfg_buf_h;
        uint64_t c_bytes = y_bytes >> 1;
        uint64_t dram_min = (cur_y_dma < cur_c_dma) ? cur_y_dma : cur_c_dma;
        uint64_t y_end = cur_y_dma + y_bytes;
        uint64_t c_end = cur_c_dma + c_bytes;
        uint64_t dram_max = (y_end > c_end) ? y_end : c_end;

        vdec_hw_reg_write(ops, VP8_REG_MC_DRAM_MAX, (uint32_t)(dram_max >> 4));
        vdec_hw_reg_write(ops, VP8_REG_MC_DRAM_MIN, (uint32_t)(dram_min >> 4));
        vdec_hw_reg_write(ops, VP8_REG_MC_DRAM_EN, 1U);
    }

    arm5c = vdec_hw_reg_read(ops, VP8_REG_VLDTOP_ARM_5C);
    vdec_hw_reg_write(ops, VP8_REG_VLDTOP_ARM_5C, (arm5c & 0x9FFFFFFFU) | 0x20000000U);

    pp_en = vdec_hw_reg_read(ops, VP8_REG_MC_PP_EN);
    vdec_hw_reg_write(ops, VDEC_REG_MISC_MODE, 1U | ((pp_en & 1U) << 1));

    vdec_hw_reg_write(ops, VP8_REG_VLD_TRIG, 1U);
    vdec_hw_reg_write(ops, VP8_REG_VLD_TRIG, 0U);

    if (!ops->wait_isr) {
        return -EINVAL;
    }
    rc = ops->wait_isr(ops->ctx, h->ap_inst_addr, h->ctx_id, MTK_VDEC_CORE, &isr_status);
    if (rc != 0 || isr_status != 0) {
        return (isr_status == -1) ? -ETIMEDOUT : -EIO;
    }

    {
        bool finished = false;
        for (uint32_t i = 0U; i < 50000U; i++) {
            pfr = vdec_hw_reg_read(ops, VP8_REG_VLD_PFR);
            if ((pfr & 1U) != 0U) {
                finished = true;
                break;
            }
            vokr = vdec_hw_reg_read(ops, VP8_REG_VLD_VOKR);
            if ((vokr & 1U) != 0U) {
                finished = true;
                break;
            }
        }
        if (!finished) {
            return -EIO;
        }
    }

    if (out_hw_err) {
        *out_hw_err = vdec_hw_reg_read(ops, VP8_REG_VLD_ERR_STAT);
    }
    return 0;
}

static int vp8_init(void **out_priv, const struct vdec_hw_ops *hw_ops,
                    uint64_t ap_inst_addr, uint32_t ctx_id) {
    struct vdec_vp8_ctx *h;

    if (!out_priv || !hw_ops) {
        return -EINVAL;
    }
    h = (struct vdec_vp8_ctx *)calloc(1U, sizeof(*h));
    if (!h) {
        return -ENOMEM;
    }
    h->hw = *hw_ops;
    h->ap_inst_addr = ap_inst_addr;
    h->ctx_id = ctx_id;
    h->capture_fourcc = VCU_PIX_FMT_NV12;
    h->capture_num_planes = 1U;
    h->ref_last = -1;
    h->ref_golden = -1;
    h->ref_altref = -1;
    vp8_reset_codec_state(h);

    *out_priv = h;
    return 0;
}

static int vp8_set_param(void *priv, struct vdec_vsi *vsi, uint32_t id,
                         const uint32_t data[10]) {
    struct vdec_vp8_ctx *h = (struct vdec_vp8_ctx *)priv;

    if (!h || !vsi) {
        return -EINVAL;
    }
    switch (id) {
    case SET_PARAM_DEC_PARAMS:
        h->decode_mode = vsi->dec_params.decode_mode;
        h->wait_key_frame = (vsi->dec_params.wait_key_frame != 0U);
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

static int vp8_reset(void *priv, struct vdec_vsi *vsi, uint32_t drain_type) {
    struct vdec_vp8_ctx *h = (struct vdec_vp8_ctx *)priv;

    (void)drain_type;
    if (!h || !vsi) {
        return -EINVAL;
    }
    vp8_release_dpb(h, vsi);
    vp8_reset_codec_state(h);
    h->got_key_frame = false;
    return 0;
}

static void vp8_deinit(void *priv) {
    struct vdec_vp8_ctx *h = (struct vdec_vp8_ctx *)priv;

    if (!h) {
        return;
    }
    vp8_free_working_buffers(h);
    vp8_free_mva(h, &h->bs_stage);
    free(h);
}

static void vp8_return_unused_bufs(struct vdec_vsi *vsi, uint64_t bs_va, uint64_t fb_va) {
    if (bs_va != 0ULL) {
        (void)vdec_ring_push_bs(&vsi->list_free_bs, bs_va);
    }
    if (fb_va != 0ULL) {
        (void)vdec_ring_push_fb(&vsi->list_free, fb_va, 0ULL, 0U, 0U, 0U);
    }
}

static int vp8_start(void *priv, struct vdec_vsi *vsi, const uint32_t data[6]) {
    struct vdec_vp8_ctx *h = (struct vdec_vp8_ctx *)priv;
    uint32_t bs_size;
    uint64_t bs_dma;
    uint64_t bs_va;
    uint64_t fb_va;
    const uint8_t *bs_cpu = NULL;
    uint8_t probe_ft = 0U;
    uint32_t probe_w = 0U;
    uint32_t probe_h = 0U;
    struct vp8_frame_info fi;
    struct vp8_probs orig_probs;
    struct vp8_probs saved_probs;
    uint32_t hw_err = 0U;
    int32_t slot_idx;
    uint64_t y_dma;
    uint64_t c_dma;
    uint32_t num_planes;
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
        vp8_release_dpb(h, vsi);
        if (fb_va != 0ULL) {
            (void)vdec_ring_push_fb(&vsi->list_free, fb_va, 0ULL, 0U, 0U, 0U);
        }
        if (bs_va != 0ULL) {
            (void)vdec_ring_push_bs(&vsi->list_free_bs, bs_va);
        }
        return 0;
    }

    if (!h->hw.map_iova || !h->hw.unmap_iova) {
        vp8_return_unused_bufs(vsi, bs_va, fb_va);
        return -EINVAL;
    }
    if (bs_size > UINT32_MAX - VP8_BS_TAIL_PAD) {
        vp8_return_unused_bufs(vsi, bs_va, fb_va);
        return -EINVAL;
    }

    bs_cpu = (const uint8_t *)h->hw.map_iova(h->hw.ctx, bs_dma, bs_size, false);
    if (!bs_cpu) {
        vp8_return_unused_bufs(vsi, bs_va, fb_va);
        return -EIO;
    }

    if (!h->header_parsed || fb_va == 0ULL) {
        uint8_t hdr10[10];
        uint32_t probe_len = (bs_size < (uint32_t)sizeof(hdr10)) ? bs_size : (uint32_t)sizeof(hdr10);
        memset(hdr10, 0, sizeof(hdr10));
        memcpy(hdr10, bs_cpu, probe_len);
        h->hw.unmap_iova(h->hw.ctx, (void *)(uintptr_t)bs_cpu, bs_size);
        bs_cpu = NULL;
        rc = vp8_probe_uncompressed(hdr10, bs_size, &probe_ft, NULL, NULL, NULL,
                                    &probe_w, &probe_h);
        if (rc != 0 || probe_ft != 0U || probe_w == 0U || probe_h == 0U) {
            vsi->dec.vdec_changed_info = VDEC_NEED_SEQ_HEADER;
            if (bs_va != 0ULL) {
                (void)vdec_ring_push_bs(&vsi->list_free_bs, bs_va);
            }
            if (fb_va != 0ULL) {
                (void)vdec_ring_push_fb(&vsi->list_free, fb_va, 0ULL, 0U, 0U, 0U);
            }
            return 0;
        }
        if (probe_w < 64U || probe_h < 64U || probe_w > 1920U || probe_h > 1088U) {
            vsi->dec.vdec_changed_info = VDEC_HW_NOT_SUPPORT;
            if (bs_va != 0ULL) {
                (void)vdec_ring_push_bs(&vsi->list_free_bs, bs_va);
            }
            if (fb_va != 0ULL) {
                (void)vdec_ring_push_fb(&vsi->list_free, fb_va, 0ULL, 0U, 0U, 0U);
            }
            return 0;
        }
        vp8_populate_vsi(h, vsi, probe_w, probe_h);
        h->header_parsed = true;
        vsi->dec.vdec_changed_info = VDEC_RES_CHANGE;
        if (fb_va != 0ULL) {
            (void)vdec_ring_push_fb(&vsi->list_free, fb_va, 0ULL, 0U, 0U, 0U);
        }
        return 0;
    }

    rc = vp8_ensure_bs_stage(h, bs_size + VP8_BS_TAIL_PAD);
    if (rc != 0) {
        h->hw.unmap_iova(h->hw.ctx, (void *)(uintptr_t)bs_cpu, bs_size);
        vp8_return_unused_bufs(vsi, bs_va, fb_va);
        return rc;
    }

    {
        uint8_t *dst = (uint8_t *)h->bs_stage.cpu_va;
        memcpy(dst, bs_cpu, bs_size);
        memset(dst + bs_size, 0, VP8_BS_TAIL_PAD);
        vdec_hw_wc_barrier();
    }
    h->hw.unmap_iova(h->hw.ctx, (void *)(uintptr_t)bs_cpu, bs_size);
    bs_cpu = NULL;

    {
        const uint8_t *staged = (const uint8_t *)h->bs_stage.cpu_va;
        uint8_t hdr10[10];
        uint32_t probe_len = (bs_size < (uint32_t)sizeof(hdr10)) ? bs_size : (uint32_t)sizeof(hdr10);
        memset(hdr10, 0, sizeof(hdr10));
        memcpy(hdr10, staged, probe_len);
        rc = vp8_probe_uncompressed(hdr10, bs_size, &probe_ft, NULL, NULL, NULL,
                                    &probe_w, &probe_h);
    }
    if (rc != 0) {
        vsi->dec.vdec_changed_info = VDEC_NEED_SEQ_HEADER;
        if (bs_va != 0ULL) {
            (void)vdec_ring_push_bs(&vsi->list_free_bs, bs_va);
        }
        if (fb_va != 0ULL) {
            (void)vdec_ring_push_fb(&vsi->list_free, fb_va, 0ULL, 0U, 0U, 0U);
        }
        return 0;
    }

    if (probe_ft == 0U && (probe_w != h->cfg_pic_w || probe_h != h->cfg_pic_h)) {
        if (probe_w < 64U || probe_h < 64U || probe_w > 1920U || probe_h > 1088U) {
            vsi->dec.vdec_changed_info = VDEC_HW_NOT_SUPPORT;
            if (bs_va != 0ULL) {
                (void)vdec_ring_push_bs(&vsi->list_free_bs, bs_va);
            }
            (void)vdec_ring_push_fb(&vsi->list_free, fb_va, 0ULL, 0U, 0U, 0U);
            return 0;
        }
        vp8_release_dpb(h, vsi);
        vp8_reset_codec_state(h);
        vp8_populate_vsi(h, vsi, probe_w, probe_h);
        vsi->dec.vdec_changed_info = VDEC_RES_CHANGE;
        (void)vdec_ring_push_fb(&vsi->list_free, fb_va, 0ULL, 0U, 0U, 0U);
        return 0;
    }

    if (h->wait_key_frame && !h->got_key_frame && probe_ft != 0U) {
        if (bs_va != 0ULL) {
            (void)vdec_ring_push_bs(&vsi->list_free_bs, bs_va);
        }
        (void)vdec_ring_push_fb(&vsi->list_free, fb_va, 0ULL, 0U, 0U, 0U);
        vsi->dec.vdec_changed_info = VDEC_OUTPUT_NOT_GENERATED;
        return 0;
    }
    if (probe_ft == 0U) {
        h->got_key_frame = true;
    }

    y_dma = vsi->dec.fb_dma[0];
    num_planes = vsi->dec.fb_num_planes ? vsi->dec.fb_num_planes : h->capture_num_planes;
    if (y_dma == 0ULL) {
        vp8_return_unused_bufs(vsi, bs_va, fb_va);
        return -EINVAL;
    }
    if (num_planes >= 2U && vsi->dec.fb_dma[1] != 0ULL) {
        c_dma = vsi->dec.fb_dma[1];
    } else {
        c_dma = y_dma + (uint64_t)h->cfg_buf_w * (uint64_t)h->cfg_buf_h;
    }

    rc = vp8_ensure_working_buffers(h);
    if (rc != 0) {
        vp8_return_unused_bufs(vsi, bs_va, fb_va);
        return rc;
    }

    slot_idx = vp8_alloc_slot(h);
    if (slot_idx < 0) {
        vp8_release_dpb(h, vsi);
        slot_idx = vp8_alloc_slot(h);
        if (slot_idx < 0) {
            vp8_return_unused_bufs(vsi, bs_va, fb_va);
            return -ENOSPC;
        }
    }

    if (!h->hw.lock_core || !h->hw.unlock_core) {
        vp8_return_unused_bufs(vsi, bs_va, fb_va);
        return -EINVAL;
    }

    rc = h->hw.lock_core(h->hw.ctx, h->ap_inst_addr, h->ctx_id);
    if (rc != 0) {
        vp8_return_unused_bufs(vsi, bs_va, fb_va);
        return rc;
    }

    orig_probs = h->probs;
    saved_probs = h->probs;

    vp8_hw_restore_sram(h);

    rc = vp8_hw_dec_reset(&h->hw, (uint32_t)h->bs_stage.iova,
                          (uint32_t)h->bs_stage.iova + bs_size);
    if (rc != 0) {
        goto unlock_out;
    }

    rc = vp8_hw_parse_frame_header(h, (uint32_t)h->bs_stage.iova, bs_size, &fi, &saved_probs);
    if (rc != 0) {
        goto unlock_out;
    }

    rc = vp8_hw_dec_start_and_wait(h, &fi, y_dma, c_dma, &hw_err);
    if (rc != 0) {
        vsi->dec.error_code[MTK_VDEC_CORE] = (uint32_t)(-rc);
        goto unlock_out;
    }

    if (fi.refresh_entropy_probs) {
        vp8_hw_load_coef_probs(&h->hw, &h->probs);
        if (fi.frame_type != 0U) {
            vp8_hw_load_ctx_probs(&h->hw, &h->probs);
        }
    } else {
        h->probs = saved_probs;
    }

    vp8_hw_save_sram(h);
    rc = 0;

unlock_out:
    (void)h->hw.unlock_core(h->hw.ctx, h->ap_inst_addr, h->ctx_id);

    if (bs_va != 0ULL) {
        (void)vdec_ring_push_bs(&vsi->list_free_bs, bs_va);
    }

    if (rc != 0) {
        h->probs = orig_probs;
        (void)vdec_ring_push_fb(&vsi->list_free, fb_va, 0ULL, 0U, 0U, 0U);
        return rc;
    }

    vsi->hw_proc_cnt[MTK_VDEC_CORE]++;
    if (hw_err != 0U) {
        vsi->dec.error_map = hw_err;
        vcu_log_msg(1, h->hw.log_level, "vp8 hw err=0x%x ctx=%u", hw_err, h->ctx_id);
    }

    h->pool[slot_idx].in_use = true;
    h->pool[slot_idx].ref_cnt = 0U;
    h->pool[slot_idx].fb_va = fb_va;
    h->pool[slot_idx].y_dma = y_dma;
    h->pool[slot_idx].c_dma = c_dma;

    if (fi.show_frame != 0U) {
        uint16_t ft = (fi.frame_type == 0U) ? MTK_FRAME_I : MTK_FRAME_P;
        (void)vdec_ring_push_fb(&vsi->list_disp, fb_va, vsi->dec.timestamp,
                                0U, ft, VDEC_FB_NO_FLAGS);
    } else {
        vsi->dec.vdec_changed_info = VDEC_OUTPUT_NOT_GENERATED;
    }

    vp8_commit_dpb(h, vsi, slot_idx, &fi);
    return 0;
}

const struct vdec_codec_ops vdec_vp8_codec_ops = {
    .name = "vp8",
    .codec_id = VDEC_CODEC_VP8,
    .codec_bit = VDEC_OPEN_CODEC_VP8,
    .fourcc = VCU_PIX_FMT_VP8,
    .profile_mask = 0xFU,
    .max_level = 0U,
    .min_w = 64U,
    .max_w = 1920U,
    .step_w = 16U,
    .min_h = 64U,
    .max_h = 1088U,
    .step_h = 32U,
    .init = vp8_init,
    .start = vp8_start,
    .set_param = vp8_set_param,
    .reset = vp8_reset,
    .deinit = vp8_deinit
};
