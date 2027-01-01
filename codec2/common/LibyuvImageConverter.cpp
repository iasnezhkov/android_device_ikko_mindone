// SPDX-FileCopyrightText: 2026 The LineageOS Project
// SPDX-License-Identifier: BSD-3-Clause

#define LOG_TAG "LibyuvImageConverter"

#include <v4l2_codec2/common/LibyuvImageConverter.h>

#include <algorithm>
#include <cstring>
#include <limits>

#if defined(__aarch64__) || defined(__ARM_NEON)
#include <arm_neon.h>
#endif

#include <libyuv/convert.h>
#include <log/log.h>

namespace android {

namespace {

constexpr int kMt10TileW = 16;
constexpr int kMt10LumaTileRows = 32;
constexpr int kMt10ChromaTileRows = 16;
constexpr int kMt10PartRows = 4;
constexpr int kMt10PartBytes = 80;
constexpr int kMt10PartLsbBytes = 16;
constexpr int kMt10MsbRowBytes = 16;
constexpr int kMt10LumaTileBytes = 640;
constexpr int kMt10ChromaTileBytes = 320;

void mt10DecodePlane(const uint8_t* src, int tileBytes, int tileRows, int tilesPerRow, int widthOut,
                     int heightRows, bool raster, uint8_t* dst, size_t dstStrideBytes,
                     int bytesPerSample) {
    const int fullTiles = widthOut / kMt10TileW;
    const int remCols = widthOut % kMt10TileW;
    for (int y = 0; y < heightRows; y++) {
        const int tileRow = y / tileRows;
        const int rowInTile = y % tileRows;
        const int partition = rowInTile / kMt10PartRows;
        const int rowInPart = rowInTile % kMt10PartRows;
        const int shiftNonRaster = rowInPart * 2;
        uint8_t* drow = dst + static_cast<size_t>(y) * dstStrideBytes;
        const uint8_t* tileBase = src + static_cast<size_t>(tileRow) * tilesPerRow * tileBytes +
                                  static_cast<size_t>(partition) * kMt10PartBytes;

        if (bytesPerSample == 1) {
            for (int tc = 0; tc < fullTiles; tc++) {
                const uint8_t* msbRow =
                        tileBase + static_cast<size_t>(tc) * tileBytes + kMt10PartLsbBytes +
                        rowInPart * kMt10MsbRowBytes;
                std::memcpy(drow + tc * kMt10TileW, msbRow, kMt10TileW);
            }
            if (remCols > 0) {
                const uint8_t* msbRow =
                        tileBase + static_cast<size_t>(fullTiles) * tileBytes + kMt10PartLsbBytes +
                        rowInPart * kMt10MsbRowBytes;
                std::memcpy(drow + fullTiles * kMt10TileW, msbRow, static_cast<size_t>(remCols));
            }
            continue;
        }

        if (!raster) {
            for (int tc = 0; tc < fullTiles; tc++) {
                const uint8_t* part = tileBase + static_cast<size_t>(tc) * tileBytes;
                const uint8_t* lsb = part;
                const uint8_t* msbRow = part + kMt10PartLsbBytes + rowInPart * kMt10MsbRowBytes;
                uint8_t* dout = drow + static_cast<size_t>(tc) * (kMt10TileW * 2);
#if defined(__aarch64__) || defined(__ARM_NEON)
                uint8x16_t v_lsb = vld1q_u8(lsb);
                uint8x16_t v_msb = vld1q_u8(msbRow);
                int8x16_t v_sh = vdupq_n_s8(static_cast<int8_t>(-shiftNonRaster));
                uint8x16_t v_lo =
                        vshlq_n_u8(vandq_u8(vshlq_u8(v_lsb, v_sh), vdupq_n_u8(3)), 6);
                uint8x16x2_t paired = {{v_lo, v_msb}};
                vst2q_u8(dout, paired);
#else
                for (int c = 0; c < kMt10TileW; c++) {
                    const uint8_t lsb2 = (lsb[c] >> shiftNonRaster) & 3U;
                    dout[c * 2] = static_cast<uint8_t>(lsb2 << 6);
                    dout[c * 2 + 1] = msbRow[c];
                }
#endif
            }
            if (remCols > 0) {
                const uint8_t* part = tileBase + static_cast<size_t>(fullTiles) * tileBytes;
                const uint8_t* lsb = part;
                const uint8_t* msbRow = part + kMt10PartLsbBytes + rowInPart * kMt10MsbRowBytes;
                uint8_t* dout = drow + static_cast<size_t>(fullTiles) * (kMt10TileW * 2);
                for (int c = 0; c < remCols; c++) {
                    const uint8_t lsb2 = (lsb[c] >> shiftNonRaster) & 3U;
                    dout[c * 2] = static_cast<uint8_t>(lsb2 << 6);
                    dout[c * 2 + 1] = msbRow[c];
                }
            }
        } else {
            const int lsbRowOff = rowInPart * 4;
            for (int tc = 0; tc < fullTiles; tc++) {
                const uint8_t* part = tileBase + static_cast<size_t>(tc) * tileBytes;
                const uint8_t* lsbRow = part + lsbRowOff;
                const uint8_t* msbRow = part + kMt10PartLsbBytes + rowInPart * kMt10MsbRowBytes;
                uint8_t* dout = drow + static_cast<size_t>(tc) * (kMt10TileW * 2);
                for (int g = 0; g < 4; g++) {
                    const uint8_t b = lsbRow[g];
                    const int base = g * 4;
                    dout[(base + 0) * 2] = static_cast<uint8_t>((b & 3U) << 6);
                    dout[(base + 0) * 2 + 1] = msbRow[base + 0];
                    dout[(base + 1) * 2] = static_cast<uint8_t>(((b >> 2) & 3U) << 6);
                    dout[(base + 1) * 2 + 1] = msbRow[base + 1];
                    dout[(base + 2) * 2] = static_cast<uint8_t>(((b >> 4) & 3U) << 6);
                    dout[(base + 2) * 2 + 1] = msbRow[base + 2];
                    dout[(base + 3) * 2] = static_cast<uint8_t>(((b >> 6) & 3U) << 6);
                    dout[(base + 3) * 2 + 1] = msbRow[base + 3];
                }
            }
            if (remCols > 0) {
                const uint8_t* part = tileBase + static_cast<size_t>(fullTiles) * tileBytes;
                const uint8_t* lsbRow = part + lsbRowOff;
                const uint8_t* msbRow = part + kMt10PartLsbBytes + rowInPart * kMt10MsbRowBytes;
                uint8_t* dout = drow + static_cast<size_t>(fullTiles) * (kMt10TileW * 2);
                for (int c = 0; c < remCols; c++) {
                    const uint8_t lsb2 = (lsbRow[c / 4] >> ((c % 4) * 2)) & 3U;
                    dout[c * 2] = static_cast<uint8_t>(lsb2 << 6);
                    dout[c * 2 + 1] = msbRow[c];
                }
            }
        }
    }
}

bool validateMT10Source(const TiledMT10Image& src, int width, int height,
                        int* outTilesPerRow, size_t* outYBytes) {
    if (!src.data || width <= 0 || height <= 0 ||
        width == std::numeric_limits<int>::max() ||
        height == std::numeric_limits<int>::max() ||
        src.strideY < static_cast<size_t>(width) || (src.strideY % kMt10TileW) != 0 ||
        src.strideY > static_cast<size_t>(std::numeric_limits<int>::max())) {
        return false;
    }
    const int tilesPerRow = static_cast<int>(src.strideY / kMt10TileW);
    const uint64_t lumaTileRows =
            (static_cast<uint64_t>(height) + kMt10LumaTileRows - 1u) / kMt10LumaTileRows;
    const uint64_t chromaRows = (static_cast<uint64_t>(height) + 1u) / 2u;
    const uint64_t chromaTileRows =
            (chromaRows + kMt10ChromaTileRows - 1u) / kMt10ChromaTileRows;
    const uint64_t yBytes =
            static_cast<uint64_t>(tilesPerRow) * lumaTileRows * kMt10LumaTileBytes;
    const uint64_t uvBytes =
            static_cast<uint64_t>(tilesPerRow) * chromaTileRows * kMt10ChromaTileBytes;
    if (yBytes > std::numeric_limits<size_t>::max() ||
        uvBytes > std::numeric_limits<size_t>::max() - yBytes) {
        return false;
    }
    const size_t totalBytes = static_cast<size_t>(yBytes + uvBytes);
    if (src.dmaBufSize != 0u && totalBytes > src.dmaBufSize) {
        return false;
    }
    *outTilesPerRow = tilesPerRow;
    *outYBytes = static_cast<size_t>(yBytes);
    return true;
}

}

bool LibyuvImageConverter::convertMT10ToP010(const TiledMT10Image& src, const P010WritableImage& dst,
                                             int width, int height) {
    int tilesPerRow = 0;
    size_t yBytes = 0;
    if (!dst.y || !dst.uv || !validateMT10Source(src, width, height, &tilesPerRow, &yBytes)) {
        ALOGE("convertMT10ToP010: invalid arguments, width=%d height=%d strideY=%zu size=%zu",
              width, height, src.strideY, src.dmaBufSize);
        return false;
    }
    const size_t yRowBytes = static_cast<size_t>(width) * 2u;
    const size_t uvRowBytes = ((static_cast<size_t>(width) + 1u) / 2u) * 4u;
    if (dst.strideY < yRowBytes || dst.strideUV < uvRowBytes) {
        return false;
    }

    mt10DecodePlane(src.data, kMt10LumaTileBytes, kMt10LumaTileRows, tilesPerRow, width, height,
                    src.raster, dst.y, dst.strideY, 2);
    mt10DecodePlane(src.data + yBytes, kMt10ChromaTileBytes, kMt10ChromaTileRows, tilesPerRow, width,
                    (height + 1) / 2, src.raster, dst.uv, dst.strideUV, 2);
    return true;
}

bool LibyuvImageConverter::convertMT10ToNV12(const TiledMT10Image& src, const NV12WritableImage& dst,
                                             int width, int height) {
    int tilesPerRow = 0;
    size_t yBytes = 0;
    if (!dst.y || !dst.uv || !validateMT10Source(src, width, height, &tilesPerRow, &yBytes)) {
        ALOGE("convertMT10ToNV12: invalid arguments, width=%d height=%d strideY=%zu size=%zu",
              width, height, src.strideY, src.dmaBufSize);
        return false;
    }
    const size_t uvRowBytes = ((static_cast<size_t>(width) + 1u) / 2u) * 2u;
    if (dst.strideY < static_cast<size_t>(width) || dst.strideUV < uvRowBytes) {
        return false;
    }

    mt10DecodePlane(src.data, kMt10LumaTileBytes, kMt10LumaTileRows, tilesPerRow, width, height,
                    src.raster, dst.y, dst.strideY, 1);
    mt10DecodePlane(src.data + yBytes, kMt10ChromaTileBytes, kMt10ChromaTileRows, tilesPerRow, width,
                    (height + 1) / 2, src.raster, dst.uv, dst.strideUV, 1);
    return true;
}

bool LibyuvImageConverter::convertMT10ToI420(const TiledMT10Image& src, uint8_t* y, size_t strideY,
                                             uint8_t* u, size_t strideU, uint8_t* v, size_t strideV,
                                             int width, int height) {
    int tilesPerRow = 0;
    size_t yBytes = 0;
    if (!y || !u || !v || !validateMT10Source(src, width, height, &tilesPerRow, &yBytes)) {
        ALOGE("convertMT10ToI420: invalid arguments, width=%d height=%d strideY=%zu size=%zu",
              width, height, src.strideY, src.dmaBufSize);
        return false;
    }
    const size_t chromaWidth = (static_cast<size_t>(width) + 1u) / 2u;
    if (strideY < static_cast<size_t>(width) || strideU < chromaWidth || strideV < chromaWidth) {
        return false;
    }

    mt10DecodePlane(src.data, kMt10LumaTileBytes, kMt10LumaTileRows, tilesPerRow, width, height,
                    src.raster, y, strideY, 1);

    const uint8_t* chromaSrc = src.data + yBytes;
    const int chromaRows = (height + 1) / 2;
    const int uvWidth = (width + 1) & ~1;
    for (int row = 0; row < chromaRows; ++row) {
        const int tileRow = row / kMt10ChromaTileRows;
        const int rowInTile = row % kMt10ChromaTileRows;
        const int partition = rowInTile / kMt10PartRows;
        const int rowInPart = rowInTile % kMt10PartRows;
        const uint8_t* rowBase = chromaSrc +
                                 static_cast<size_t>(tileRow) * tilesPerRow * kMt10ChromaTileBytes +
                                 static_cast<size_t>(partition) * kMt10PartBytes +
                                 kMt10PartLsbBytes + rowInPart * kMt10MsbRowBytes;
        uint8_t* uRow = u + static_cast<size_t>(row) * strideU;
        uint8_t* vRow = v + static_cast<size_t>(row) * strideV;
        for (int pair = 0; pair < static_cast<int>(chromaWidth); ++pair) {
            const int xU = pair * 2;
            const int xV = xU + 1;
            const uint8_t* tileU = rowBase + static_cast<size_t>(xU / kMt10TileW) * kMt10ChromaTileBytes;
            uRow[pair] = tileU[xU % kMt10TileW];
            if (xV < uvWidth) {
                const uint8_t* tileV =
                        rowBase + static_cast<size_t>(xV / kMt10TileW) * kMt10ChromaTileBytes;
                vRow[pair] = tileV[xV % kMt10TileW];
            } else {
                vRow[pair] = 128;
            }
        }
    }
    return true;
}

bool LibyuvImageConverter::convertMM21ToI420(const TiledMM21Image& src, uint8_t* y, size_t strideY,
                                           uint8_t* u, size_t strideU, uint8_t* v, size_t strideV,
                                           int width, int height) {
    const size_t maxStride = std::numeric_limits<int>::max();
    if (!src.y || !src.uv || !y || !u || !v || width <= 0 || height <= 0 ||
        width == std::numeric_limits<int>::max() ||
        height == std::numeric_limits<int>::max()) {
        return false;
    }
    const size_t chromaWidth = (static_cast<size_t>(width) + 1) / 2;
    if (src.strideY < static_cast<size_t>(width) || src.strideUV < chromaWidth * 2 ||
        src.strideY > maxStride / 32 || src.strideUV > maxStride / 16 ||
        src.strideY % 16 || src.strideUV % 16 ||
        strideY < static_cast<size_t>(width) || strideU < chromaWidth ||
        strideV < chromaWidth || strideY > maxStride || strideU > maxStride ||
        strideV > maxStride) {
        return false;
    }
    const uint64_t yRows = (static_cast<uint64_t>(height) + 31) / 32 * 32;
    const uint64_t uvRows = ((static_cast<uint64_t>(height) + 1) / 2 + 15) / 16 * 16;
    const uintptr_t sourceY = reinterpret_cast<uintptr_t>(src.y);
    const uintptr_t sourceUV = reinterpret_cast<uintptr_t>(src.uv);
    if (sourceUV < sourceY || sourceUV - sourceY > src.dmaBufSize ||
        src.dmaBufSize > std::numeric_limits<uintptr_t>::max() - sourceY ||
        src.strideY * yRows > sourceUV - sourceY ||
        src.strideUV * uvRows > src.dmaBufSize - (sourceUV - sourceY)) {
        return false;
    }
    return libyuv::MM21ToI420(src.y, static_cast<int>(src.strideY), src.uv,
                             static_cast<int>(src.strideUV), y, static_cast<int>(strideY),
                             u, static_cast<int>(strideU), v, static_cast<int>(strideV),
                             width, height) == 0;
}

bool LibyuvImageConverter::convertMM21ToNV12(const TiledMM21Image& src,
                                             const NV12WritableImage& dst, int width,
                                             int height) {
    const size_t maxStride = std::numeric_limits<int>::max();
    if (!src.y || !src.uv || !dst.y || !dst.uv || width <= 0 || height <= 0 ||
        width == std::numeric_limits<int>::max() ||
        height == std::numeric_limits<int>::max()) {
        ALOGE("convertMM21ToNV12: invalid arguments, width=%d height=%d", width, height);
        return false;
    }
    const size_t chromaWidth = (static_cast<size_t>(width) + 1) / 2;
    if (src.strideY < static_cast<size_t>(width) || src.strideUV < chromaWidth * 2 ||
        src.strideY > maxStride / 32 || src.strideUV > maxStride / 16 ||
        src.strideY % 16 || src.strideUV % 16 ||
        dst.strideY < static_cast<size_t>(width) || dst.strideUV < chromaWidth * 2 ||
        dst.strideY > maxStride || dst.strideUV > maxStride) {
        ALOGE("convertMM21ToNV12: invalid stride, width=%d height=%d src=%zu/%zu dst=%zu/%zu",
              width, height, src.strideY, src.strideUV, dst.strideY, dst.strideUV);
        return false;
    }
    if (src.dmaBufSize != 0u) {
        const uint64_t yRows = (static_cast<uint64_t>(height) + 31) / 32 * 32;
        const uint64_t uvRows = ((static_cast<uint64_t>(height) + 1) / 2 + 15) / 16 * 16;
        const uintptr_t sourceY = reinterpret_cast<uintptr_t>(src.y);
        const uintptr_t sourceUV = reinterpret_cast<uintptr_t>(src.uv);
        if (sourceUV < sourceY || sourceUV - sourceY > src.dmaBufSize ||
            src.dmaBufSize > std::numeric_limits<uintptr_t>::max() - sourceY ||
            src.strideY * yRows > sourceUV - sourceY ||
            src.strideUV * uvRows > src.dmaBufSize - (sourceUV - sourceY)) {
            ALOGE("convertMM21ToNV12: source DMA-BUF bounds exceeded");
            return false;
        }
    }

    const int ret = libyuv::MM21ToNV12(src.y, static_cast<int>(src.strideY), src.uv,
                                       static_cast<int>(src.strideUV), dst.y,
                                       static_cast<int>(dst.strideY), dst.uv,
                                       static_cast<int>(dst.strideUV), width, height);
    if (ret != 0) {
        ALOGE("libyuv::MM21ToNV12 failed, ret=%d", ret);
        return false;
    }
    return true;
}

}
