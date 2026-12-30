// SPDX-FileCopyrightText: 2026 The LineageOS Project
// SPDX-License-Identifier: BSD-3-Clause

#ifndef ANDROID_V4L2_CODEC2_V4L2_MDP_IMAGE_VALIDATION_H
#define ANDROID_V4L2_CODEC2_V4L2_MDP_IMAGE_VALIDATION_H

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <limits>

#include <v4l2_codec2/common/ImageConverter.h>
#include <v4l2_codec2/v4l2/MdpDirectBlit.h>

namespace android {

struct ValidatedMdpMM21Layout {
    uint64_t yBytes = 0;
    uint64_t uvBytes = 0;
    uint64_t dstChromaBytes = 0;
    size_t first = 0;
    size_t second = 0;
    mdpdirect::OutputFormat dstFormat = mdpdirect::OutputFormat::kNV12;
    size_t dstOffsetC = 0;
    size_t dstOffsetV = 0;
};

inline bool validateMdpMM21ToNV12Args(const TiledMM21Image& src, const NV12WritableImage& dst,
                                      int width, int height, bool useDirect,
                                      ValidatedMdpMM21Layout* out) {
    if (!out || src.dmaBufFd < 0 || dst.dmaBufFd < 0 || width <= 0 || height <= 0) {
        return false;
    }
    if ((src.y == nullptr) != (src.uv == nullptr) ||
        src.strideY > UINT32_MAX || src.strideUV > UINT32_MAX) {
        return false;
    }

    const uint64_t yBytes = static_cast<uint64_t>(src.strideY) * height;
    const uint64_t uvBytes = static_cast<uint64_t>(src.strideUV) * (height / 2);
    const bool validSrcStride = useDirect
                                        ? (src.strideY >= static_cast<size_t>(width) &&
                                           (src.strideY % 16) == 0)
                                        : (src.strideY == static_cast<size_t>(width));
    if (width % 16 || height % 32 || !validSrcStride ||
        src.strideUV != src.strideY || yBytes > UINT32_MAX || uvBytes > UINT32_MAX ||
        yBytes + uvBytes > src.dmaBufSize ||
        dst.offsetY != 0 ||
        dst.strideY < static_cast<size_t>(width) || dst.strideY > INT32_MAX ||
        dst.strideUV > INT32_MAX || dst.strideV != dst.strideUV ||
        (dst.chromaStep != 1 && dst.chromaStep != 2)) {
        return false;
    }
    if (src.y != nullptr) {
        const uintptr_t yAddr = reinterpret_cast<uintptr_t>(src.y);
        const uintptr_t uvAddr = reinterpret_cast<uintptr_t>(src.uv);
        if (uvAddr < yAddr || uvAddr - yAddr != yBytes) {
            return false;
        }
    }

    const uint64_t chromaWidth = (static_cast<uint64_t>(width) + 1) / 2;
    const uint64_t chromaRows = (static_cast<uint64_t>(height) + 1) / 2;
    const uint64_t dstYBytes = static_cast<uint64_t>(dst.strideY) * height;
    const uint64_t dstChromaBytes = static_cast<uint64_t>(dst.strideUV) * chromaRows;
    const size_t first = std::min(dst.offsetUV, dst.offsetV);
    const size_t second = std::max(dst.offsetUV, dst.offsetV);
    if (dst.strideUV < chromaWidth * dst.chromaStep || first < dstYBytes ||
        first > UINT32_MAX || second >= dst.dmaBufSize ||
        dstYBytes > dst.sizeY || dstChromaBytes > UINT32_MAX) {
        return false;
    }

    mdpdirect::OutputFormat dstFormat;
    size_t dstOffsetC = 0;
    size_t dstOffsetV = 0;
    if (dst.chromaStep == 2) {
        if (second - first != 1 || dstChromaBytes > dst.dmaBufSize - first ||
            dstChromaBytes > (dst.offsetUV == first ? dst.sizeUV : dst.sizeV)) {
            return false;
        }
        dstFormat = dst.offsetUV == first ? mdpdirect::OutputFormat::kNV12
                                          : mdpdirect::OutputFormat::kNV21;
        dstOffsetC = first;
    } else {
        if (second - first < dstChromaBytes || second - first > UINT32_MAX ||
            dstChromaBytes > dst.dmaBufSize - second ||
            dstChromaBytes > dst.sizeUV || dstChromaBytes > dst.sizeV) {
            return false;
        }
        dstFormat = dst.offsetUV == first ? mdpdirect::OutputFormat::kI420
                                          : mdpdirect::OutputFormat::kYV12;
        dstOffsetC = dst.offsetUV;
        dstOffsetV = dst.offsetV;
    }

    out->yBytes = yBytes;
    out->uvBytes = uvBytes;
    out->dstChromaBytes = dstChromaBytes;
    out->first = first;
    out->second = second;
    out->dstFormat = dstFormat;
    out->dstOffsetC = dstOffsetC;
    out->dstOffsetV = dstOffsetV;
    return true;
}

}

#endif
