/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (C) 2026 iKKO MindOne Open VCU Project */

#ifndef VCU_OPEN_VDEC_HEVC_HW_H
#define VCU_OPEN_VDEC_HEVC_HW_H

#include "vdec_service.h"

#ifdef __cplusplus
extern "C" {
#endif

#define VDEC_HEVC_CODEC_BIT VDEC_OPEN_CODEC_HEVC

extern const struct vdec_codec_ops vdec_hevc_codec_ops;

#ifdef __cplusplus
}
#endif

#endif
