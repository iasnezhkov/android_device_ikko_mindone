// SPDX-FileCopyrightText: 2026 The LineageOS Project
// SPDX-License-Identifier: BSD-3-Clause

#ifndef ANDROID_V4L2_CODEC2_COMMON_P010_CONVERT_H
#define ANDROID_V4L2_CODEC2_COMMON_P010_CONVERT_H

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <limits>

#include <v4l2_codec2/common/ImageConverter.h>

namespace android {

struct LinearP010Image {
    const uint8_t* y = nullptr;
    const uint8_t* uv = nullptr;
    size_t strideY = 0;
    size_t strideUV = 0;
    size_t bufferSize = 0;
};

inline bool validateLinearP010Source(const LinearP010Image& src, int width, int height,
                                     size_t* outYRowBytes, size_t* outChromaPairs,
                                     size_t* outChromaRows) {
    if (!src.y || !src.uv || width <= 0 || height <= 0 ||
        width == std::numeric_limits<int>::max() ||
        height == std::numeric_limits<int>::max() || src.bufferSize == 0) {
        return false;
    }
    const size_t yRowBytes = static_cast<size_t>(width) * 2u;
    const size_t chromaPairs = (static_cast<size_t>(width) + 1u) / 2u;
    const size_t uvRowBytes = chromaPairs * 4u;
    const size_t chromaRows = (static_cast<size_t>(height) + 1u) / 2u;
    if (src.strideY < yRowBytes || src.strideUV < uvRowBytes) {
        return false;
    }
    const uintptr_t yAddr = reinterpret_cast<uintptr_t>(src.y);
    const uintptr_t uvAddr = reinterpret_cast<uintptr_t>(src.uv);
    if (uvAddr < yAddr || uvAddr - yAddr > src.bufferSize ||
        src.bufferSize > std::numeric_limits<uintptr_t>::max() - yAddr) {
        return false;
    }
    const size_t uvOffset = uvAddr - yAddr;
    if (static_cast<uint64_t>(height - 1) >
        (std::numeric_limits<uint64_t>::max() - yRowBytes) / src.strideY) {
        return false;
    }
    const uint64_t ySpan = static_cast<uint64_t>(height - 1) * src.strideY + yRowBytes;
    if (ySpan > uvOffset) {
        return false;
    }
    if (static_cast<uint64_t>(chromaRows - 1) >
        (std::numeric_limits<uint64_t>::max() - uvRowBytes) / src.strideUV) {
        return false;
    }
    const uint64_t uvSpan = static_cast<uint64_t>(chromaRows - 1) * src.strideUV + uvRowBytes;
    if (uvSpan > src.bufferSize - uvOffset) {
        return false;
    }
    *outYRowBytes = yRowBytes;
    *outChromaPairs = chromaPairs;
    *outChromaRows = chromaRows;
    return true;
}

inline bool copyLinearP010ToP010(const LinearP010Image& src, const P010WritableImage& dst,
                                 int width, int height) {
    size_t yRowBytes = 0;
    size_t chromaPairs = 0;
    size_t chromaRows = 0;
    if (!validateLinearP010Source(src, width, height, &yRowBytes, &chromaPairs, &chromaRows)) {
        return false;
    }
    const size_t uvRowBytes = chromaPairs * 4u;
    if (!dst.y || !dst.uv || dst.strideY < yRowBytes || dst.strideUV < uvRowBytes) {
        return false;
    }
    for (int row = 0; row < height; ++row) {
        std::memcpy(dst.y + static_cast<size_t>(row) * dst.strideY,
                    src.y + static_cast<size_t>(row) * src.strideY, yRowBytes);
    }
    for (size_t row = 0; row < chromaRows; ++row) {
        std::memcpy(dst.uv + row * dst.strideUV, src.uv + row * src.strideUV, uvRowBytes);
    }
    return true;
}

inline bool convertLinearP010ToNV12(const LinearP010Image& src, const NV12WritableImage& dst,
                                    int width, int height, bool swapUV) {
    size_t yRowBytes = 0;
    size_t chromaPairs = 0;
    size_t chromaRows = 0;
    if (!validateLinearP010Source(src, width, height, &yRowBytes, &chromaPairs, &chromaRows)) {
        return false;
    }
    if (!dst.y || !dst.uv || dst.strideY < static_cast<size_t>(width) ||
        dst.strideUV < chromaPairs * 2u) {
        return false;
    }
    for (int row = 0; row < height; ++row) {
        const uint8_t* srcRow = src.y + static_cast<size_t>(row) * src.strideY;
        uint8_t* dstRow = dst.y + static_cast<size_t>(row) * dst.strideY;
        for (int x = 0; x < width; ++x) {
            dstRow[x] = srcRow[static_cast<size_t>(x) * 2u + 1u];
        }
    }
    for (size_t row = 0; row < chromaRows; ++row) {
        const uint8_t* srcRow = src.uv + row * src.strideUV;
        uint8_t* dstRow = dst.uv + row * dst.strideUV;
        for (size_t p = 0; p < chromaPairs; ++p) {
            const uint8_t u = srcRow[p * 4u + 1u];
            const uint8_t v = srcRow[p * 4u + 3u];
            dstRow[p * 2u] = swapUV ? v : u;
            dstRow[p * 2u + 1u] = swapUV ? u : v;
        }
    }
    return true;
}

inline bool convertLinearP010ToI420(const LinearP010Image& src, uint8_t* dstY, size_t strideY,
                                    uint8_t* dstU, size_t strideU, uint8_t* dstV, size_t strideV,
                                    int width, int height) {
    size_t yRowBytes = 0;
    size_t chromaPairs = 0;
    size_t chromaRows = 0;
    if (!validateLinearP010Source(src, width, height, &yRowBytes, &chromaPairs, &chromaRows)) {
        return false;
    }
    if (!dstY || !dstU || !dstV || strideY < static_cast<size_t>(width) ||
        strideU < chromaPairs || strideV < chromaPairs) {
        return false;
    }
    for (int row = 0; row < height; ++row) {
        const uint8_t* srcRow = src.y + static_cast<size_t>(row) * src.strideY;
        uint8_t* yRow = dstY + static_cast<size_t>(row) * strideY;
        for (int x = 0; x < width; ++x) {
            yRow[x] = srcRow[static_cast<size_t>(x) * 2u + 1u];
        }
    }
    for (size_t row = 0; row < chromaRows; ++row) {
        const uint8_t* srcRow = src.uv + row * src.strideUV;
        uint8_t* uRow = dstU + row * strideU;
        uint8_t* vRow = dstV + row * strideV;
        for (size_t p = 0; p < chromaPairs; ++p) {
            uRow[p] = srcRow[p * 4u + 1u];
            vRow[p] = srcRow[p * 4u + 3u];
        }
    }
    return true;
}

}

#endif
