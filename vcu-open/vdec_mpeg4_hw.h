/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (C) 2026 iKKO MindOne Open VCU Project */

#ifndef VCU_OPEN_VDEC_MPEG4_HW_H
#define VCU_OPEN_VDEC_MPEG4_HW_H

#include "vdec_service.h"

#ifdef __cplusplus
extern "C" {
#endif

#ifndef VCU_PIX_FMT_MPEG4
#define VCU_PIX_FMT_MPEG4 VCU_FOURCC('M', 'P', 'G', '4')
#endif

#ifndef VCU_PIX_FMT_H263
#define VCU_PIX_FMT_H263 VCU_FOURCC('H', '2', '6', '3')
#endif

#ifndef VDEC_OPEN_CODEC_MPEG4
#define VDEC_OPEN_CODEC_MPEG4 (1U << 4)
#endif

#ifndef VDEC_OPEN_CODEC_H263
#define VDEC_OPEN_CODEC_H263 (1U << 5)
#endif

extern const struct vdec_codec_ops vdec_mpeg4_codec_ops;
extern const struct vdec_codec_ops vdec_h263_codec_ops;

#ifdef __cplusplus
}
#endif

#endif
