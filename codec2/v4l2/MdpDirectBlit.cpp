// SPDX-FileCopyrightText: 2026 The LineageOS Project
// SPDX-License-Identifier: BSD-3-Clause

#define LOG_TAG "MdpDirectBlit"

#include <v4l2_codec2/v4l2/MdpDirectBlit.h>

#include <algorithm>
#include <cerrno>
#include <cstring>
#include <ctime>
#include <fcntl.h>
#include <limits>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <unistd.h>

#include <log/log.h>

namespace mdpdirect {

namespace {

constexpr uint32_t kWrotFifoMaxSize = 32768;
constexpr uint32_t kWrotMaxLineCount = 64;
constexpr uint32_t kWrotYFifoLimit = 32768;
constexpr uint32_t kWrotUvFifoLimit = 8192;

constexpr uint32_t kRdmaDummyVal = 0x00000000;
constexpr uint32_t kRdmaDummyMask = 0x00000007;
constexpr uint32_t kRdmaGmcifConVal = 0x00010371;
constexpr uint32_t kRdmaGmcifConMask = 0x00030071;
constexpr uint32_t kRdmaSrcConMm21Val = 0x0002860c;
constexpr uint32_t kRdmaSrcConMask = 0x038cfe0f;
constexpr uint32_t kRdmaCompConVal = 0x060b0800;
constexpr uint32_t kRdmaCompConMask = 0xb0000000;
constexpr uint32_t kRdmaConSimpleVal = 0x00000030;
constexpr uint32_t kRdmaBkgdSizeMask = 0x001fffff;
constexpr uint32_t kRdmaTransform0Mask = 0x0f810000;
constexpr uint32_t kRdmaDmabufCon0Val = 0x03000020;
constexpr uint32_t kRdmaDmabufCon0Mask = 0x07ff007f;
constexpr uint32_t kRdmaDmabufCon1Val = 0x01000010;
constexpr uint32_t kRdmaDmabufCon1Mask = 0x077f003f;
constexpr uint32_t kRdmaDmabufCon23Mask = 0x073f003f;

constexpr uint32_t kWrotCtrlMask = 0xf131510f;
constexpr uint32_t kWrotDummyReg48Mask = 0x00000007;
constexpr uint32_t kWrotDmaPreultraYuv420Val = 0x000d80c4;
constexpr uint32_t kWrotMatCtrlYuv8BitVal = 0x000000f1;
constexpr uint32_t kWrotDitherVal = 0xff000000;
constexpr uint32_t kWrotEolVal = 0x80000000;
constexpr uint32_t kWrotFifoTestVal = 0x00000100;
constexpr uint32_t kWrotMainBufFilterMask = 0x00000077;
constexpr uint32_t kWrotMainBufSizeMask = 0xffff7f00;
constexpr uint32_t kWrotRotEnFlagsVal = 0x00900000;

constexpr uint32_t kMutexMod0Rdma0Wrot0Val = (1u << 0) | (1u << 7);
constexpr uint32_t kMutexSofMask = 0x00000007;
constexpr uint32_t kMmsysRdma0MoutWrot0Val = 1u << 1;

constexpr uint32_t kMaskAll = 0xffffffff;

constexpr uint32_t CeilDiv(uint32_t num, uint32_t den) {
    return (num + den - 1u) / den;
}

constexpr uint32_t AlignUp(uint32_t value, uint32_t alignment) {
    return (value + alignment - 1u) & ~(alignment - 1u);
}

bool RangesOverlap(uint64_t aStart, uint64_t aLen, uint64_t bStart, uint64_t bLen) {
    return aStart < bStart + bLen && bStart < aStart + aLen;
}

bool RangeFits(size_t offset, uint64_t length, size_t totalSize) {
    const uint64_t off64 = static_cast<uint64_t>(offset);
    const uint64_t maxU32 = static_cast<uint64_t>(std::numeric_limits<uint32_t>::max());
    if (off64 > maxU32 || length > maxU32 || off64 + length > maxU32) {
        return false;
    }
    if (offset > totalSize) {
        return false;
    }
    return length <= static_cast<uint64_t>(totalSize - offset);
}

void EmitWrite(std::vector<mdpreplay::OpMeta>& ops, uint16_t engine, uint16_t offset,
               uint32_t value, uint32_t mask) {
    mdpreplay::OpMeta op{};
    op.op = mdpreplay::kOpWrite;
    op.engine = engine;
    op.offset = offset;
    op.value = value;
    op.mask = mask;
    ops.push_back(op);
}

void EmitWriteFd(std::vector<mdpreplay::OpMeta>& ops, uint16_t engine, uint16_t offset, int fd,
                 uint32_t fdOffset) {
    mdpreplay::OpMeta op{};
    op.op = mdpreplay::kOpWriteFd;
    op.engine = engine;
    op.offset = offset;
    op.fd = static_cast<uint32_t>(fd);
    op.fd_offset = fdOffset;
    ops.push_back(op);
}

void EmitEvent(std::vector<mdpreplay::OpMeta>& ops, uint8_t opCode, uint16_t eventId) {
    mdpreplay::OpMeta op{};
    op.op = opCode;
    op.event = eventId;
    ops.push_back(op);
}

long IoctlRetry(int fd, unsigned int request, void* arg) {
    long rc;
    do {
        rc = syscall(__NR_ioctl, fd, request, arg);
    } while (rc < 0 && errno == EINTR);
    return rc;
}

}

bool IsSupportedOutputFormat(OutputFormat format) {
    switch (format) {
        case OutputFormat::kNV12:
        case OutputFormat::kNV21:
        case OutputFormat::kI420:
        case OutputFormat::kYV12:
            return true;
    }
    return false;
}

bool IsThreePlaneFormat(OutputFormat format) {
    return format == OutputFormat::kI420 || format == OutputFormat::kYV12;
}

uint32_t ComputeWrotCtrl(OutputFormat format) {
    const uint32_t color = static_cast<uint32_t>(format);
    const uint32_t hwFormat = color & 0x1fu;
    const uint32_t swap = (color >> 5) & 0x1u;
    return 0x00005000u | (swap << 8) | hwFormat;
}

uint32_t ComputeWrotMainBufHeight(uint32_t tileWidth) {
    if (tileWidth == 0 || tileWidth > kMaxTileWidth) {
        return 0;
    }
    const uint32_t fifoCols = (kWrotFifoMaxSize / (2u * tileWidth)) * 2u;
    const uint32_t colGroups = CeilDiv(tileWidth, fifoCols) * 4u;
    uint32_t height = CeilDiv(tileWidth, colGroups) * 4u;
    const uint32_t alignedWidth = CeilDiv(tileWidth, 4u) * 4u;
    if (height > tileWidth) {
        height = alignedWidth;
    }
    if (height > kWrotMaxLineCount) {
        height = kWrotMaxLineCount;
    }
    const uint32_t uvWidth = tileWidth >> 1;
    while (height > 4u) {
        const uint32_t yBytes = height * height * CeilDiv(tileWidth, height);
        const uint32_t uvHeight = height >> 1;
        const uint32_t uvBytes = uvHeight * uvHeight * CeilDiv(uvWidth, uvHeight);
        if (yBytes <= kWrotYFifoLimit && uvBytes <= kWrotUvFifoLimit) {
            break;
        }
        height -= 4u;
    }
    return height;
}

bool ValidateParams(const BlitParams& params) {
    if (!IsSupportedOutputFormat(params.dstFormat)) {
        return false;
    }
    if (params.srcFd < 0 || params.dstFd < 0) {
        return false;
    }
    if (params.codedWidth <= 0 || params.codedHeight <= 0) {
        return false;
    }
    const uint32_t codedW = static_cast<uint32_t>(params.codedWidth);
    const uint32_t codedH = static_cast<uint32_t>(params.codedHeight);
    if (codedW > kMaxDimension || codedH > kMaxDimension) {
        return false;
    }
    if ((codedW % kBlockWidth) != 0 || (codedH % kBlockHeight) != 0) {
        return false;
    }

    uint32_t visX = 0;
    uint32_t visY = 0;
    uint32_t visW = codedW;
    uint32_t visH = codedH;
    if (params.cropWidth == 0 && params.cropHeight == 0) {
        if (params.cropX != 0 || params.cropY != 0) {
            return false;
        }
    } else {
        if (params.cropX < 0 || params.cropY < 0 || params.cropWidth <= 0 ||
            params.cropHeight <= 0) {
            return false;
        }
        visX = static_cast<uint32_t>(params.cropX);
        visY = static_cast<uint32_t>(params.cropY);
        visW = static_cast<uint32_t>(params.cropWidth);
        visH = static_cast<uint32_t>(params.cropHeight);
        if (static_cast<uint64_t>(visX) + visW > codedW ||
            static_cast<uint64_t>(visY) + visH > codedH) {
            return false;
        }
    }
    if ((visX & 1u) != 0 || (visY & 1u) != 0 || (visW & 1u) != 0 || (visH & 1u) != 0) {
        return false;
    }

    if (params.srcStrideY < codedW || (params.srcStrideY % kBlockWidth) != 0 ||
        params.srcStrideY > kMaxRdmaYStride) {
        return false;
    }
    if (params.srcStrideUV < codedW || (params.srcStrideUV % kBlockWidth) != 0 ||
        params.srcStrideUV > kMaxRdmaUVStride) {
        return false;
    }
    const uint64_t srcYBytes = static_cast<uint64_t>(params.srcStrideY) * codedH;
    const uint64_t srcUVBytes = static_cast<uint64_t>(params.srcStrideUV) * (codedH / 2u);
    if (srcYBytes > std::numeric_limits<uint32_t>::max() ||
        srcUVBytes > std::numeric_limits<uint32_t>::max()) {
        return false;
    }
    if (params.srcDmaBufSize == 0 || !RangeFits(params.srcOffsetY, srcYBytes, params.srcDmaBufSize) ||
        !RangeFits(params.srcOffsetUV, srcUVBytes, params.srcDmaBufSize)) {
        return false;
    }
    if (RangesOverlap(params.srcOffsetY, srcYBytes, params.srcOffsetUV, srcUVBytes)) {
        return false;
    }

    const uint64_t chromaW = (static_cast<uint64_t>(visW) + 1u) / 2u;
    const uint64_t chromaH = (static_cast<uint64_t>(visH) + 1u) / 2u;
    const bool threePlane = IsThreePlaneFormat(params.dstFormat);
    const uint64_t minChromaStride = threePlane ? chromaW : (chromaW * 2u);
    if (params.dstStrideY < visW ||
        params.dstStrideY > static_cast<uint32_t>(std::numeric_limits<int32_t>::max()) ||
        params.dstStrideUV < minChromaStride ||
        params.dstStrideUV > static_cast<uint32_t>(std::numeric_limits<int32_t>::max())) {
        return false;
    }

    const uint64_t dstYBytes = static_cast<uint64_t>(params.dstStrideY) * visH;
    const uint64_t dstChromaBytes = static_cast<uint64_t>(params.dstStrideUV) * chromaH;
    if (dstYBytes > std::numeric_limits<uint32_t>::max() ||
        dstChromaBytes > std::numeric_limits<uint32_t>::max()) {
        return false;
    }
    if (params.dstDmaBufSize == 0 ||
        !RangeFits(params.dstOffsetY, dstYBytes, params.dstDmaBufSize) ||
        !RangeFits(params.dstOffsetC, dstChromaBytes, params.dstDmaBufSize)) {
        return false;
    }
    if (RangesOverlap(params.dstOffsetY, dstYBytes, params.dstOffsetC, dstChromaBytes)) {
        return false;
    }

    if (!threePlane) {
        if (params.dstOffsetV != 0) {
            return false;
        }
    } else {
        if (!RangeFits(params.dstOffsetV, dstChromaBytes, params.dstDmaBufSize)) {
            return false;
        }
        if (RangesOverlap(params.dstOffsetY, dstYBytes, params.dstOffsetV, dstChromaBytes) ||
            RangesOverlap(params.dstOffsetC, dstChromaBytes, params.dstOffsetV, dstChromaBytes)) {
            return false;
        }
    }

    return true;
}

bool BuildBlitPlan(const BlitParams& params, BlitPlan* outPlan) {
    if (!outPlan || !ValidateParams(params)) {
        return false;
    }

    const uint32_t codedW = static_cast<uint32_t>(params.codedWidth);
    const uint32_t codedH = static_cast<uint32_t>(params.codedHeight);
    const uint32_t cropX =
            (params.cropWidth == 0 && params.cropHeight == 0) ? 0u : static_cast<uint32_t>(params.cropX);
    const uint32_t cropY =
            (params.cropWidth == 0 && params.cropHeight == 0) ? 0u : static_cast<uint32_t>(params.cropY);
    const uint32_t visW =
            (params.cropWidth == 0 && params.cropHeight == 0) ? codedW : static_cast<uint32_t>(params.cropWidth);
    const uint32_t visH =
            (params.cropWidth == 0 && params.cropHeight == 0) ? codedH : static_cast<uint32_t>(params.cropHeight);

    const uint32_t rdmaInTop = cropY & ~(kBlockHeight - 1u);
    const uint32_t rdmaInBottom = std::min(codedH, AlignUp(cropY + visH, kBlockHeight));
    const uint32_t rdmaInHeight = rdmaInBottom - rdmaInTop;
    const uint32_t clipOffY = cropY - rdmaInTop;

    outPlan->tiles.clear();
    uint32_t outX = 0;
    while (outX < visW) {
        const uint32_t srcX = cropX + outX;
        const uint32_t rdmaInLeft = srcX & ~(kBlockWidth - 1u);
        const uint32_t maxSrcEnd = std::min(cropX + visW, rdmaInLeft + kMaxTileWidth);
        uint32_t tileW = maxSrcEnd - srcX;
        if (outX + tileW < visW && (tileW & 1u) != 0) {
            tileW -= 1u;
        }
        const uint32_t rdmaInRight = std::min(codedW, AlignUp(srcX + tileW, kBlockWidth));
        const uint32_t rdmaInWidth = rdmaInRight - rdmaInLeft;
        if (tileW == 0 || rdmaInWidth > kMaxTileWidth) {
            return false;
        }

        TileRect tile{};
        tile.rdmaInLeft = rdmaInLeft;
        tile.rdmaInTop = rdmaInTop;
        tile.rdmaInWidth = rdmaInWidth;
        tile.rdmaInHeight = rdmaInHeight;
        tile.clipOffX = srcX - rdmaInLeft;
        tile.clipOffY = clipOffY;
        tile.outX = outX;
        tile.outY = 0;
        tile.width = tileW;
        tile.height = visH;
        outPlan->tiles.push_back(tile);
        outX += tileW;
    }

    const size_t totalOps = kFrameOpCount + outPlan->tiles.size() * kTileOpCount;
    outPlan->ops.clear();
    outPlan->ops.reserve(totalOps);

    const uint32_t rdmaMfBkgd = params.srcStrideY * kBlockHeight;
    const uint32_t rdmaSfBkgd = params.srcStrideUV * (kBlockHeight / 2u);
    const bool threePlane = IsThreePlaneFormat(params.dstFormat);

    EmitWrite(outPlan->ops, kEngineMdpRdma0, kRdmaDummyReg, kRdmaDummyVal, kRdmaDummyMask);
    EmitWrite(outPlan->ops, kEngineMdpRdma0, kRdmaGmcifCon, kRdmaGmcifConVal, kRdmaGmcifConMask);
    EmitWrite(outPlan->ops, kEngineMdpRdma0, kRdmaSrcCon, kRdmaSrcConMm21Val, kRdmaSrcConMask);
    EmitWrite(outPlan->ops, kEngineMdpRdma0, kRdmaCompCon, kRdmaCompConVal, kRdmaCompConMask);
    EmitWrite(outPlan->ops, kEngineMdpRdma0, kRdmaCon, kRdmaConSimpleVal, kMaskAll);
    EmitWriteFd(outPlan->ops, kEngineMdpRdma0, kRdmaSrcBase0, params.srcFd,
                static_cast<uint32_t>(params.srcOffsetY));
    EmitWriteFd(outPlan->ops, kEngineMdpRdma0, kRdmaSrcBase1, params.srcFd,
                static_cast<uint32_t>(params.srcOffsetUV));
    EmitWrite(outPlan->ops, kEngineMdpRdma0, kRdmaSrcBase2, 0u, kMaskAll);
    EmitWrite(outPlan->ops, kEngineMdpRdma0, kRdmaMfBkgdSizeInByte, rdmaMfBkgd, kRdmaBkgdSizeMask);
    EmitWrite(outPlan->ops, kEngineMdpRdma0, kRdmaSfBkgdSizeInByte, rdmaSfBkgd, kRdmaBkgdSizeMask);
    EmitWrite(outPlan->ops, kEngineMdpRdma0, kRdmaTransform0, 0u, kRdmaTransform0Mask);
    EmitWrite(outPlan->ops, kEngineMdpRdma0, kRdmaDmabufCon0, kRdmaDmabufCon0Val,
              kRdmaDmabufCon0Mask);
    EmitWrite(outPlan->ops, kEngineMdpRdma0, kRdmaDmabufCon1, kRdmaDmabufCon1Val,
              kRdmaDmabufCon1Mask);
    EmitWrite(outPlan->ops, kEngineMdpRdma0, kRdmaDmabufCon2, 0u, kRdmaDmabufCon23Mask);
    EmitWrite(outPlan->ops, kEngineMdpRdma0, kRdmaDmabufCon3, 0u, kRdmaDmabufCon23Mask);

    EmitWriteFd(outPlan->ops, kEngineMdpWrot0, kWrotBaseAddr, params.dstFd,
                static_cast<uint32_t>(params.dstOffsetY));
    EmitWriteFd(outPlan->ops, kEngineMdpWrot0, kWrotBaseAddrC, params.dstFd,
                static_cast<uint32_t>(params.dstOffsetC));
    if (threePlane) {
        EmitWriteFd(outPlan->ops, kEngineMdpWrot0, kWrotBaseAddrV, params.dstFd,
                    static_cast<uint32_t>(params.dstOffsetV));
    } else {
        EmitWrite(outPlan->ops, kEngineMdpWrot0, kWrotBaseAddrV, 0u, kMaskAll);
    }
    EmitWrite(outPlan->ops, kEngineMdpWrot0, kWrotCtrl, ComputeWrotCtrl(params.dstFormat),
              kWrotCtrlMask);
    EmitWrite(outPlan->ops, kEngineMdpWrot0, kWrotDummyRegDc, 0u, kMaskAll);
    EmitWrite(outPlan->ops, kEngineMdpWrot0, kWrotDummyRegE0, 0u, kMaskAll);
    EmitWrite(outPlan->ops, kEngineMdpWrot0, kWrotDummyReg48, 0u, kWrotDummyReg48Mask);
    EmitWrite(outPlan->ops, kEngineMdpWrot0, kWrotDmaPreultra, kWrotDmaPreultraYuv420Val, kMaskAll);
    EmitWrite(outPlan->ops, kEngineMdpWrot0, kWrotStride, params.dstStrideY, kMaskAll);
    EmitWrite(outPlan->ops, kEngineMdpWrot0, kWrotStrideC, params.dstStrideUV, kMaskAll);
    EmitWrite(outPlan->ops, kEngineMdpWrot0, kWrotStrideV, params.dstStrideUV, kMaskAll);
    EmitWrite(outPlan->ops, kEngineMdpWrot0, kWrotDitherCon, 0u, kMaskAll);
    EmitWrite(outPlan->ops, kEngineMdpWrot0, kWrotMatCtrl, kWrotMatCtrlYuv8BitVal, kMaskAll);
    EmitWrite(outPlan->ops, kEngineMdpWrot0, kWrotDither, kWrotDitherVal, kMaskAll);
    EmitWrite(outPlan->ops, kEngineMdpWrot0, kWrotEol, kWrotEolVal, kWrotEolVal);
    EmitWrite(outPlan->ops, kEngineMdpWrot0, kWrotFifoTest, kWrotFifoTestVal, kMaskAll);
    EmitWrite(outPlan->ops, kEngineMdpWrot0, kWrotMainBufSize, 0u, kWrotMainBufFilterMask);
    EmitWrite(outPlan->ops, kEngineMdpWrot0, kWrotRotEn, kWrotRotEnFlagsVal, kWrotRotEnFlagsVal);

    const uint32_t uvBytesPerPair = threePlane ? 1u : 2u;
    for (const TileRect& tile : outPlan->tiles) {
        const uint32_t mainBlkHeight = ComputeWrotMainBufHeight(tile.width);
        const uint32_t outYOff = tile.outY * params.dstStrideY + tile.outX;
        const uint32_t outCOff =
                (tile.outY >> 1) * params.dstStrideUV + (tile.outX >> 1) * uvBytesPerPair;
        const uint32_t rdmaOffY =
                (tile.rdmaInTop >> 5) * rdmaMfBkgd + tile.rdmaInLeft * kBlockHeight;
        const uint32_t rdmaOffUV =
                (tile.rdmaInTop >> 5) * rdmaSfBkgd + tile.rdmaInLeft * (kBlockHeight / 2u);
        const uint32_t tileSize = (tile.height << 16) | tile.width;
        const uint32_t rdmaSrcSize = (tile.rdmaInHeight << 16) | tile.rdmaInWidth;
        const uint32_t rdmaClipOff = (tile.clipOffY << 16) | tile.clipOffX;

        EmitWrite(outPlan->ops, kEngineMmsysMutex, kMutex3Mod0, kMutexMod0Rdma0Wrot0Val, kMaskAll);
        EmitWrite(outPlan->ops, kEngineMmsysMutex, kMutex3Mod1, 0u, kMaskAll);
        EmitWrite(outPlan->ops, kEngineMmsysMutex, kMutex3Sof, 0u, kMutexSofMask);

        EmitWrite(outPlan->ops, kEngineMmsysConfig, kMmsysRdma0MoutEn, kMmsysRdma0MoutWrot0Val,
                  kMaskAll);
        EmitWrite(outPlan->ops, kEngineMmsysConfig, kMmsysWrot0SelIn, 0u, kMaskAll);

        EmitWrite(outPlan->ops, kEngineMdpWrot0, kWrotOfstAddr, outYOff, kMaskAll);
        EmitWrite(outPlan->ops, kEngineMdpWrot0, kWrotOfstAddrC, outCOff, kMaskAll);
        EmitWrite(outPlan->ops, kEngineMdpWrot0, kWrotOfstAddrV, outCOff, kMaskAll);
        EmitWrite(outPlan->ops, kEngineMdpWrot0, kWrotInSize, tileSize, kMaskAll);
        EmitWrite(outPlan->ops, kEngineMdpWrot0, kWrotTarSize, tileSize, kMaskAll);
        EmitWrite(outPlan->ops, kEngineMdpWrot0, kWrotCropOfst, 0u, kMaskAll);
        EmitWrite(outPlan->ops, kEngineMdpWrot0, kWrotMainBufSize,
                  (tile.width << 16) | (mainBlkHeight << 8), kWrotMainBufSizeMask);
        EmitWrite(outPlan->ops, kEngineMdpWrot0, kWrotIntEn, 1u, kMaskAll);
        EmitWrite(outPlan->ops, kEngineMdpWrot0, kWrotRotEn, 1u, 1u);

        EmitWrite(outPlan->ops, kEngineMdpRdma0, kRdmaEn, 1u, 1u);
        EmitWrite(outPlan->ops, kEngineMdpRdma0, kRdmaSrcOffset0, rdmaOffY, kMaskAll);
        EmitWrite(outPlan->ops, kEngineMdpRdma0, kRdmaSrcOffset1, rdmaOffUV, kMaskAll);
        EmitWrite(outPlan->ops, kEngineMdpRdma0, kRdmaSrcOffset2, rdmaOffUV, kMaskAll);
        EmitWrite(outPlan->ops, kEngineMdpRdma0, kRdmaMfSrcSize, rdmaSrcSize, kMaskAll);
        EmitWrite(outPlan->ops, kEngineMdpRdma0, kRdmaMfClipSize, tileSize, kMaskAll);
        EmitWrite(outPlan->ops, kEngineMdpRdma0, kRdmaMfOffset1, rdmaClipOff, kMaskAll);

        EmitEvent(outPlan->ops, mdpreplay::kOpClear, kEventRdma0Sof);
        EmitEvent(outPlan->ops, mdpreplay::kOpClear, kEventWrot0Sof);
        EmitWrite(outPlan->ops, kEngineMmsysMutex, kMutex3En, 1u, kMaskAll);
        EmitEvent(outPlan->ops, mdpreplay::kOpWait, kEventRdma0Sof);
        EmitEvent(outPlan->ops, mdpreplay::kOpWait, kEventWrot0Sof);

        EmitEvent(outPlan->ops, mdpreplay::kOpWait, kEventRdma0Eof);
        EmitEvent(outPlan->ops, mdpreplay::kOpWait, kEventWrot0WriteEof);
        EmitWrite(outPlan->ops, kEngineMdpWrot0, kWrotRotEn, 0u, 1u);

        EmitWrite(outPlan->ops, kEngineMmsysConfig, kMmsysRdma0MoutEn, 0u, kMaskAll);
        EmitWrite(outPlan->ops, kEngineMmsysConfig, kMmsysWrot0SelIn, 0u, kMaskAll);
    }

    const uint32_t chromaH = (visH + 1u) / 2u;
    const uint64_t srcBytes64 =
            static_cast<uint64_t>(params.srcStrideY) * rdmaInHeight +
            static_cast<uint64_t>(params.srcStrideUV) * (rdmaInHeight / 2u);
    const uint64_t dstBytes64 =
            static_cast<uint64_t>(params.dstStrideY) * visH +
            static_cast<uint64_t>(params.dstStrideUV) * chromaH * (threePlane ? 2u : 1u);
    const uint64_t totalPixels64 = std::max(static_cast<uint64_t>(codedW) * rdmaInHeight,
                                            static_cast<uint64_t>(visW) * visH);
    const uint32_t srcBytes = static_cast<uint32_t>(
            std::min<uint64_t>(srcBytes64, std::numeric_limits<uint32_t>::max()));
    const uint32_t dstBytes = static_cast<uint32_t>(
            std::min<uint64_t>(dstBytes64, std::numeric_limits<uint32_t>::max()));
    const uint32_t totalPixels = static_cast<uint32_t>(
            std::min<uint64_t>(totalPixels64, std::numeric_limits<uint32_t>::max()));

    std::memset(&outPlan->pmqos, 0, sizeof(outPlan->pmqos));
    outPlan->pmqos.mdp_total_pixel = totalPixels;
    outPlan->pmqos.mdp_total_datasize = static_cast<uint32_t>(std::min<uint64_t>(
            static_cast<uint64_t>(srcBytes) + dstBytes, std::numeric_limits<uint32_t>::max()));
    outPlan->pmqos.qos2_mdp_port[0] = 8u;
    outPlan->pmqos.qos2_mdp_bandwidth[0] = srcBytes;
    outPlan->pmqos.qos2_mdp_total_pixel[0] = totalPixels;
    outPlan->pmqos.qos2_mdp_port[1] = 14u;
    outPlan->pmqos.qos2_mdp_bandwidth[1] = dstBytes;
    outPlan->pmqos.qos2_mdp_total_pixel[1] = totalPixels;
    outPlan->pmqos.qos2_mdp_count = 2u;

    std::memset(&outPlan->submit, 0, sizeof(outPlan->submit));
    outPlan->submit.metas = static_cast<mdpreplay::cmdqU32Ptr_t>(
            reinterpret_cast<uintptr_t>(outPlan->ops.data()));
    outPlan->submit.meta_count = static_cast<uint32_t>(outPlan->ops.size());
    outPlan->submit.priority = 10u;
    outPlan->submit.engine_flag = kDirectBlitEngineFlag;
    outPlan->submit.prop_size = static_cast<uint32_t>(sizeof(outPlan->pmqos));
    outPlan->submit.prop_addr =
            static_cast<mdpreplay::cmdqU32Ptr_t>(reinterpret_cast<uintptr_t>(&outPlan->pmqos));
    return true;
}

IovaCacheTracker::IovaCacheTracker(size_t maxEntries) : maxEntries_(maxEntries) {
    entries_.reserve(maxEntries_);
}

IovaCacheTracker::~IovaCacheTracker() {
    Clear({});
}

bool IovaCacheTracker::Track(int fd, const UnmapCallback& unmapFn) {
    if (fd < 0) {
        return false;
    }
    if (maxEntries_ == 0) {
        if (unmapFn) {
            unmapFn(fd);
        }
        return false;
    }
    struct stat st {};
    if (fstat(fd, &st) != 0) {
        if (unmapFn) {
            unmapFn(fd);
        }
        return false;
    }

    for (auto it = entries_.begin(); it != entries_.end(); ++it) {
        if (it->dev == st.st_dev && it->ino == st.st_ino) {
            std::rotate(it, it + 1, entries_.end());
            return true;
        }
    }

    const int dupFd = fcntl(fd, F_DUPFD_CLOEXEC, 0);
    if (dupFd < 0) {
        if (unmapFn) {
            unmapFn(fd);
        }
        return false;
    }

    if (entries_.size() >= maxEntries_) {
        const int evictedFd = entries_.front().dupFd;
        entries_.erase(entries_.begin());
        if (unmapFn) {
            unmapFn(evictedFd);
        }
        close(evictedFd);
    }

    entries_.push_back(Entry{st.st_dev, st.st_ino, dupFd});
    return true;
}

void IovaCacheTracker::Clear(const UnmapCallback& unmapFn) {
    for (const Entry& entry : entries_) {
        if (entry.dupFd >= 0) {
            if (unmapFn) {
                unmapFn(entry.dupFd);
            }
            close(entry.dupFd);
        }
    }
    entries_.clear();
}

MdpDirectBlit::MdpDirectBlit() = default;

MdpDirectBlit::~MdpDirectBlit() {
    Reset();
}

void MdpDirectBlit::unmapIovaFd(int fd) {
    if (mdpFd_ < 0 || !cacheEnabled_ || fd < 0) {
        return;
    }
    mdpreplay::MdpIovaUnmap req{};
    req.fd = fd;
    static_cast<void>(IoctlRetry(mdpFd_, mdpreplay::kCmdqIoctlIovaUnmap, &req));
}

bool MdpDirectBlit::Init() {
    if (mdpFd_ >= 0) {
        return true;
    }

    mdpFd_ = open(mdpreplay::kMdpDeviceNode, O_RDONLY | O_CLOEXEC);
    if (mdpFd_ < 0) {
        ALOGE("open(%s) failed: %s", mdpreplay::kMdpDeviceNode, strerror(errno));
        return false;
    }

    mdpreplay::MdpIovaUnmap probe{};
    probe.fd = -1;
    const long unmapRc = IoctlRetry(mdpFd_, mdpreplay::kCmdqIoctlIovaUnmap, &probe);
    iovaUnmapSupported_ = (unmapRc == 0 || errno == EINVAL);

    if (iovaUnmapSupported_) {
        mdpreplay::MdpIovaCacheCtl cacheReq{};
        cacheReq.enable = 1;
        const long cacheRc = IoctlRetry(mdpFd_, mdpreplay::kCmdqIoctlIovaCache, &cacheReq);
        cacheEnabled_ = (cacheRc == 0);
    } else {
        cacheEnabled_ = false;
    }

    return true;
}

void MdpDirectBlit::Reset() {
    if (mdpFd_ >= 0) {
        if (cacheEnabled_) {
            iovaCache_.Clear([this](int fd) { unmapIovaFd(fd); });
            mdpreplay::MdpIovaCacheCtl cacheReq{};
            cacheReq.enable = 0;
            static_cast<void>(IoctlRetry(mdpFd_, mdpreplay::kCmdqIoctlIovaCache, &cacheReq));
        } else {
            iovaCache_.Clear({});
        }
        close(mdpFd_);
        mdpFd_ = -1;
    } else {
        iovaCache_.Clear({});
    }
    cacheEnabled_ = false;
    iovaUnmapSupported_ = false;
    lastCodedWidth_ = 0;
    lastCodedHeight_ = 0;
}

bool MdpDirectBlit::Execute(const BlitParams& params) {
    if (mdpFd_ < 0 && !Init()) {
        return false;
    }
    if (!BuildBlitPlan(params, &plan_)) {
        return false;
    }
    if (cacheEnabled_ && (lastCodedWidth_ != 0 || lastCodedHeight_ != 0) &&
        (params.codedWidth != lastCodedWidth_ || params.codedHeight != lastCodedHeight_)) {
        iovaCache_.Clear([this](int fd) { unmapIovaFd(fd); });
    }
    lastCodedWidth_ = params.codedWidth;
    lastCodedHeight_ = params.codedHeight;

    timespec rt{};
    if (clock_gettime(CLOCK_REALTIME, &rt) == 0 && rt.tv_sec >= 0 && rt.tv_nsec >= 0) {
        const uint64_t targetUs = static_cast<uint64_t>(rt.tv_sec) * 1000000ULL +
                                  static_cast<uint64_t>(rt.tv_nsec) / 1000ULL + 5500ULL;
        plan_.pmqos.tv_sec = targetUs / 1000000ULL;
        plan_.pmqos.tv_usec = targetUs % 1000000ULL;
    }

    plan_.submit.metas =
            static_cast<mdpreplay::cmdqU32Ptr_t>(reinterpret_cast<uintptr_t>(plan_.ops.data()));
    plan_.submit.meta_count = static_cast<uint32_t>(plan_.ops.size());
    plan_.submit.prop_size = static_cast<uint32_t>(sizeof(plan_.pmqos));
    plan_.submit.prop_addr =
            static_cast<mdpreplay::cmdqU32Ptr_t>(reinterpret_cast<uintptr_t>(&plan_.pmqos));
    plan_.submit.job_id = 0;

    if (IoctlRetry(mdpFd_, mdpreplay::kCmdqIoctlAsyncExec, &plan_.submit) < 0) {
        ALOGE("CMDQ_IOCTL_ASYNC_EXEC failed: %s", strerror(errno));
        return false;
    }

    mdpreplay::MdpWait wait{};
    wait.job_id = plan_.submit.job_id;
    const bool waitOk = (IoctlRetry(mdpFd_, mdpreplay::kCmdqIoctlAsyncWait, &wait) >= 0);
    if (!waitOk) {
        ALOGE("CMDQ_IOCTL_ASYNC_WAIT failed (job_id=%llu): %s",
              static_cast<unsigned long long>(wait.job_id), strerror(errno));
    }

    if (cacheEnabled_) {
        auto unmap = [this](int fd) { unmapIovaFd(fd); };
        iovaCache_.Track(params.srcFd, unmap);
        iovaCache_.Track(params.dstFd, unmap);
    }

    return waitOk;
}

}
