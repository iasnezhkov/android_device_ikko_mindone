// SPDX-FileCopyrightText: 2026 The LineageOS Project
// SPDX-License-Identifier: BSD-3-Clause

#ifndef ANDROID_V4L2_CODEC2_COMMON_MTK_COLOR_DESC_H
#define ANDROID_V4L2_CODEC2_COMMON_MTK_COLOR_DESC_H

#include <stdint.h>

namespace android {

struct MtkColorDesc {
    uint32_t colorPrimaries;
    uint32_t transformCharacter;
    uint32_t matrixCoeffs;
    uint32_t displayPrimariesX[3];
    uint32_t displayPrimariesY[3];
    uint32_t whitePointX;
    uint32_t whitePointY;
    uint32_t maxDisplayMasteringLuminance;
    uint32_t minDisplayMasteringLuminance;
    uint32_t maxContentLightLevel;
    uint32_t maxPicLightLevel;
    uint32_t isHdr;
    uint32_t fullRange;
};

static_assert(sizeof(MtkColorDesc) == 68u, "MtkColorDesc must match 68-byte kernel struct mtk_color_desc");

inline bool hasValidIsoColorDesc(const MtkColorDesc& desc) {
    const bool hasPrimaries = desc.colorPrimaries != 0u && desc.colorPrimaries != 2u;
    const bool hasTransfer = desc.transformCharacter != 0u && desc.transformCharacter != 2u;
    const bool hasMatrix = desc.matrixCoeffs != 0u && desc.matrixCoeffs != 2u;
    return hasPrimaries || hasTransfer || hasMatrix || desc.fullRange != 0u;
}

inline void mergeMtkColorDescDefaults(const MtkColorDesc& defaults, MtkColorDesc* target) {
    if (!target) {
        return;
    }
    if (target->colorPrimaries == 0u || target->colorPrimaries == 2u) {
        target->colorPrimaries = defaults.colorPrimaries;
    }
    if (target->transformCharacter == 0u || target->transformCharacter == 2u) {
        target->transformCharacter = defaults.transformCharacter;
    }
    if (target->matrixCoeffs == 0u || target->matrixCoeffs == 2u) {
        target->matrixCoeffs = defaults.matrixCoeffs;
    }
}

}

#endif
