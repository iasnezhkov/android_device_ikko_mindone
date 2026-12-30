// SPDX-FileCopyrightText: 2026 The LineageOS Project
// SPDX-License-Identifier: BSD-3-Clause

#ifndef V4L2_CODEC2_V4L2_MDP_DIRECT_BLIT_H
#define V4L2_CODEC2_V4L2_MDP_DIRECT_BLIT_H

#include <cstddef>
#include <cstdint>
#include <functional>
#include <sys/types.h>
#include <vector>

#include <v4l2_codec2/v4l2/MdpReplay.h>

namespace mdpdirect {

enum class OutputFormat : uint32_t {
    kNV12 = 0x4c084c,
    kNV21 = 0x4c086c,
    kI420 = 0x6c0848,
    kYV12 = 0x6c0868,
};

inline constexpr uint32_t kSrcColorMM21 = 0x00cd004c;

inline constexpr uint16_t kEngineMmsysConfig = 0;
inline constexpr uint16_t kEngineMdpRdma0 = 1;
inline constexpr uint16_t kEngineMdpWrot0 = 6;
inline constexpr uint16_t kEngineMmsysMutex = 9;

inline constexpr uint64_t kCmdqEngFlagRdma0 = 1ULL << 8;
inline constexpr uint64_t kCmdqEngFlagWrot0 = 1ULL << 14;
inline constexpr uint64_t kDirectBlitEngineFlag = kCmdqEngFlagRdma0 | kCmdqEngFlagWrot0;

inline constexpr uint16_t kEventRdma0Sof = 0;
inline constexpr uint16_t kEventWrot0Sof = 14;
inline constexpr uint16_t kEventRdma0Eof = 19;
inline constexpr uint16_t kEventWrot0WriteEof = 33;

inline constexpr uint32_t kBlockWidth = 16;
inline constexpr uint32_t kBlockHeight = 32;
inline constexpr uint32_t kMaxTileWidth = 640;
inline constexpr uint32_t kMaxDimension = 16000;
inline constexpr uint32_t kMaxRdmaYStride = 0x001fffff / kBlockHeight;
inline constexpr uint32_t kMaxRdmaUVStride = 0x001fffff / (kBlockHeight / 2);
inline constexpr uint32_t kFrameOpCount = 33;
inline constexpr uint32_t kTileOpCount = 31;
inline constexpr size_t kMaxIovaCacheEntries = 64;

inline constexpr uint16_t kMmsysRdma0MoutEn = 0x0f20;
inline constexpr uint16_t kMmsysWrot0SelIn = 0x0f70;

inline constexpr uint16_t kMutex3En = 0x0080;
inline constexpr uint16_t kMutex3Sof = 0x008c;
inline constexpr uint16_t kMutex3Mod0 = 0x0090;
inline constexpr uint16_t kMutex3Mod1 = 0x0094;

inline constexpr uint16_t kRdmaEn = 0x0000;
inline constexpr uint16_t kRdmaCon = 0x0020;
inline constexpr uint16_t kRdmaGmcifCon = 0x0028;
inline constexpr uint16_t kRdmaSrcCon = 0x0030;
inline constexpr uint16_t kRdmaCompCon = 0x0038;
inline constexpr uint16_t kRdmaMfBkgdSizeInByte = 0x0060;
inline constexpr uint16_t kRdmaMfSrcSize = 0x0070;
inline constexpr uint16_t kRdmaMfClipSize = 0x0078;
inline constexpr uint16_t kRdmaMfOffset1 = 0x0080;
inline constexpr uint16_t kRdmaSfBkgdSizeInByte = 0x0090;
inline constexpr uint16_t kRdmaSrcOffset0 = 0x0118;
inline constexpr uint16_t kRdmaSrcOffset1 = 0x0120;
inline constexpr uint16_t kRdmaSrcOffset2 = 0x0128;
inline constexpr uint16_t kRdmaTransform0 = 0x0200;
inline constexpr uint16_t kRdmaDmabufCon0 = 0x0240;
inline constexpr uint16_t kRdmaDmabufCon1 = 0x0258;
inline constexpr uint16_t kRdmaDmabufCon2 = 0x0270;
inline constexpr uint16_t kRdmaDmabufCon3 = 0x0288;
inline constexpr uint16_t kRdmaDummyReg = 0x02a8;
inline constexpr uint16_t kRdmaSrcBase0 = 0x0f00;
inline constexpr uint16_t kRdmaSrcBase1 = 0x0f08;
inline constexpr uint16_t kRdmaSrcBase2 = 0x0f10;

inline constexpr uint16_t kWrotCtrl = 0x0000;
inline constexpr uint16_t kWrotMainBufSize = 0x0008;
inline constexpr uint16_t kWrotIntEn = 0x001c;
inline constexpr uint16_t kWrotCropOfst = 0x0020;
inline constexpr uint16_t kWrotTarSize = 0x0024;
inline constexpr uint16_t kWrotOfstAddr = 0x002c;
inline constexpr uint16_t kWrotStride = 0x0030;
inline constexpr uint16_t kWrotOfstAddrC = 0x0038;
inline constexpr uint16_t kWrotStrideC = 0x003c;
inline constexpr uint16_t kWrotDummyReg48 = 0x0048;
inline constexpr uint16_t kWrotDither = 0x0054;
inline constexpr uint16_t kWrotDitherCon = 0x0058;
inline constexpr uint16_t kWrotOfstAddrV = 0x0068;
inline constexpr uint16_t kWrotStrideV = 0x006c;
inline constexpr uint16_t kWrotEol = 0x0070;
inline constexpr uint16_t kWrotDmaPreultra = 0x0074;
inline constexpr uint16_t kWrotInSize = 0x0078;
inline constexpr uint16_t kWrotRotEn = 0x007c;
inline constexpr uint16_t kWrotFifoTest = 0x0080;
inline constexpr uint16_t kWrotMatCtrl = 0x0084;
inline constexpr uint16_t kWrotDummyRegDc = 0x00dc;
inline constexpr uint16_t kWrotDummyRegE0 = 0x00e0;
inline constexpr uint16_t kWrotBaseAddr = 0x0f00;
inline constexpr uint16_t kWrotBaseAddrC = 0x0f04;
inline constexpr uint16_t kWrotBaseAddrV = 0x0f08;

struct BlitParams {
    int32_t codedWidth = 0;
    int32_t codedHeight = 0;
    int32_t cropX = 0;
    int32_t cropY = 0;
    int32_t cropWidth = 0;
    int32_t cropHeight = 0;

    int srcFd = -1;
    uint32_t srcStrideY = 0;
    uint32_t srcStrideUV = 0;
    size_t srcOffsetY = 0;
    size_t srcOffsetUV = 0;
    size_t srcDmaBufSize = 0;

    int dstFd = -1;
    OutputFormat dstFormat = OutputFormat::kNV12;
    uint32_t dstStrideY = 0;
    uint32_t dstStrideUV = 0;
    size_t dstOffsetY = 0;
    size_t dstOffsetC = 0;
    size_t dstOffsetV = 0;
    size_t dstDmaBufSize = 0;
};

struct TileRect {
    uint32_t rdmaInLeft = 0;
    uint32_t rdmaInTop = 0;
    uint32_t rdmaInWidth = 0;
    uint32_t rdmaInHeight = 0;
    uint32_t clipOffX = 0;
    uint32_t clipOffY = 0;
    uint32_t outX = 0;
    uint32_t outY = 0;
    uint32_t width = 0;
    uint32_t height = 0;
};

struct BlitPlan {
    std::vector<mdpreplay::OpMeta> ops;
    std::vector<TileRect> tiles;
    mdpreplay::MdpPmqos pmqos{};
    mdpreplay::MdpSubmit submit{};
};

bool IsSupportedOutputFormat(OutputFormat format);
bool IsThreePlaneFormat(OutputFormat format);
uint32_t ComputeWrotCtrl(OutputFormat format);
uint32_t ComputeWrotMainBufHeight(uint32_t tileWidth);
bool ValidateParams(const BlitParams& params);
bool BuildBlitPlan(const BlitParams& params, BlitPlan* outPlan);

class IovaCacheTracker {
public:
    using UnmapCallback = std::function<void(int)>;

    explicit IovaCacheTracker(size_t maxEntries = kMaxIovaCacheEntries);
    ~IovaCacheTracker();
    IovaCacheTracker(const IovaCacheTracker&) = delete;
    IovaCacheTracker& operator=(const IovaCacheTracker&) = delete;

    bool Track(int fd, const UnmapCallback& unmapFn);
    void Clear(const UnmapCallback& unmapFn);

    size_t size() const { return entries_.size(); }
    size_t capacity() const { return maxEntries_; }

private:
    struct Entry {
        dev_t dev = 0;
        ino_t ino = 0;
        int dupFd = -1;
    };

    size_t maxEntries_ = kMaxIovaCacheEntries;
    std::vector<Entry> entries_;
};

class MdpDirectBlit {
public:
    MdpDirectBlit();
    ~MdpDirectBlit();
    MdpDirectBlit(const MdpDirectBlit&) = delete;
    MdpDirectBlit& operator=(const MdpDirectBlit&) = delete;

    bool Init();
    void Reset();
    bool Execute(const BlitParams& params);

    bool ready() const { return mdpFd_ >= 0; }
    bool iovaCacheEnabled() const { return cacheEnabled_; }
    bool iovaUnmapSupported() const { return iovaUnmapSupported_; }
    size_t trackedIovaCount() const { return iovaCache_.size(); }

private:
    void unmapIovaFd(int fd);

    int mdpFd_ = -1;
    bool cacheEnabled_ = false;
    bool iovaUnmapSupported_ = false;
    int32_t lastCodedWidth_ = 0;
    int32_t lastCodedHeight_ = 0;
    IovaCacheTracker iovaCache_;
    BlitPlan plan_;
};

}

#endif
