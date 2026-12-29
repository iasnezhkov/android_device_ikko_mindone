// SPDX-FileCopyrightText: 2026 The LineageOS Project
// SPDX-License-Identifier: BSD-3-Clause

#define LOG_TAG "MdpImageConverter"

#include <v4l2_codec2/v4l2/MdpImageConverter.h>

#include <errno.h>
#include <fcntl.h>
#include <string.h>
#include <unistd.h>

#include <algorithm>
#include <limits>
#include <memory>

#include <log/log.h>

#ifndef MINDONE_CODEC2_NO_DPFRAMEWORK
#include <cutils/properties.h>
#include <dlfcn.h>
#include <sys/time.h>

#include <mutex>
#include <new>

enum DP_COLOR_ENUM {
    DP_COLOR_420_BLKP = 13434956,
    DP_COLOR_NV12 = 0x4c084c,
    DP_COLOR_NV21 = 0x4c086c,
    DP_COLOR_I420 = 0x6c0848,
    DP_COLOR_YV12 = 0x6c0868,
};

enum DpInterlaceFormat {
    DP_INTERLACE_NONE = 0,
};

enum DP_PROFILE_ENUM { DP_PROFILE_BT601 = 0 };
enum DpSecure { DP_SECURE_NONE = 0 };

struct DpRect;
#endif

namespace android {

namespace {
constexpr const char* kMdpDeviceNode = "/dev/mtk_mdp";
#ifndef MINDONE_CODEC2_NO_DPFRAMEWORK
constexpr size_t kDpBlitStreamStorageSize = 8192;
constexpr const char* kMdpModeProperty = "vendor.mindone.codec2.mdp_mode";

struct DpBlitApi {
    using CtorFn = void* (*)(void*);
    using DtorFn = void* (*)(void*);
    using SetSrcConfigFn = int (*)(void*, int, int, DP_COLOR_ENUM, DpInterlaceFormat, DpRect*);
    using SetSrcBufferFn = int (*)(void*, int, unsigned int*, unsigned int);
    using SetDstConfigFn = int (*)(void*, int, int, int, int, DP_COLOR_ENUM, DP_PROFILE_ENUM,
                                   DpInterlaceFormat, DpRect*, DpSecure, bool);
    using SetDstBufferFn = int (*)(void*, int, unsigned int*, unsigned int);
    using InvalidateFn = int (*)(void*, struct timeval*);

    void* handle = nullptr;
    CtorFn ctor = nullptr;
    DtorFn dtor = nullptr;
    SetSrcConfigFn setSrcConfig = nullptr;
    SetSrcBufferFn setSrcBuffer = nullptr;
    SetDstConfigFn setDstConfig = nullptr;
    SetDstBufferFn setDstBuffer = nullptr;
    InvalidateFn invalidate = nullptr;
    bool loaded = false;

    static const DpBlitApi* get() {
        static std::once_flag once;
        static DpBlitApi api;
        std::call_once(once, []() {
            const char* kCandidates[] = {
                    "libdpframework.so",
                    "/vendor/lib64/libdpframework.so",
                    "/vendor/lib64/mt6789/libdpframework.so",
            };
            for (const char* path : kCandidates) {
                api.handle = dlopen(path, RTLD_NOW | RTLD_LOCAL | RTLD_NODELETE);
                if (api.handle) break;
            }
            if (!api.handle) {
                ALOGE("dlopen(libdpframework.so) failed: %s", dlerror());
                return;
            }
            auto loadSym = [](void* h, const char* name) -> void* {
                void* sym = dlsym(h, name);
                if (!sym) {
                    ALOGE("dlsym(%s) failed: %s", name, dlerror());
                }
                return sym;
            };
            api.ctor = reinterpret_cast<CtorFn>(loadSym(api.handle, "_ZN12DpBlitStreamC1Ev"));
            api.dtor = reinterpret_cast<DtorFn>(loadSym(api.handle, "_ZN12DpBlitStreamD1Ev"));
            api.setSrcConfig = reinterpret_cast<SetSrcConfigFn>(loadSym(
                    api.handle,
                    "_ZN12DpBlitStream12setSrcConfigEii13DP_COLOR_ENUM17DpInterlaceFormatP6DpRect"));
            api.setSrcBuffer = reinterpret_cast<SetSrcBufferFn>(
                    loadSym(api.handle, "_ZN12DpBlitStream12setSrcBufferEiPjj"));
            api.setDstConfig = reinterpret_cast<SetDstConfigFn>(loadSym(
                    api.handle,
                    "_ZN12DpBlitStream12setDstConfigEiiii13DP_COLOR_ENUM15DP_PROFILE_ENUM17DpInterlaceFormatP6DpRect8DpSecureb"));
            api.setDstBuffer = reinterpret_cast<SetDstBufferFn>(
                    loadSym(api.handle, "_ZN12DpBlitStream12setDstBufferEiPjj"));
            api.invalidate = reinterpret_cast<InvalidateFn>(
                    loadSym(api.handle, "_ZN12DpBlitStream10invalidateEP7timeval"));
            api.loaded = api.ctor && api.dtor && api.setSrcConfig && api.setSrcBuffer &&
                         api.setDstConfig && api.setDstBuffer && api.invalidate;
        });
        return api.loaded ? &api : nullptr;
    }
};

class DpBlitStream {
public:
    int setSrcConfig(int width, int height, DP_COLOR_ENUM color, DpInterlaceFormat interlace,
                     DpRect* roi) {
        return DpBlitApi::get()->setSrcConfig(this, width, height, color, interlace, roi);
    }
    int setSrcBuffer(int fd, unsigned int* planeSizes, unsigned int planeCount) {
        return DpBlitApi::get()->setSrcBuffer(this, fd, planeSizes, planeCount);
    }
    int setDstConfig(int width, int height, int yPitch, int uvPitch, DP_COLOR_ENUM color,
                     DP_PROFILE_ENUM profile, DpInterlaceFormat interlace, DpRect* roi,
                     DpSecure secure, bool dither) {
        return DpBlitApi::get()->setDstConfig(this, width, height, yPitch, uvPitch, color, profile,
                                              interlace, roi, secure, dither);
    }
    int setDstBuffer(int fd, unsigned int* planeSizes, unsigned int planeCount) {
        return DpBlitApi::get()->setDstBuffer(this, fd, planeSizes, planeCount);
    }
    int invalidate(struct timeval* tv) {
        return DpBlitApi::get()->invalidate(this, tv);
    }
};
#endif
}

#ifndef MINDONE_CODEC2_NO_DPFRAMEWORK
struct MdpImageConverter::Impl {
    alignas(16) unsigned char storage[kDpBlitStreamStorageSize];
    const DpBlitApi* api = nullptr;
    DpBlitStream* stream = nullptr;
};
#endif

std::unique_ptr<MdpImageConverter> MdpImageConverter::Create() {
    const int probe = open(kMdpDeviceNode, O_RDONLY | O_CLOEXEC);
    if (probe < 0) {
        ALOGE("MDP device %s not accessible: %s", kMdpDeviceNode, strerror(errno));
        return nullptr;
    }
    close(probe);

    std::unique_ptr<MdpImageConverter> converter(new MdpImageConverter());
    if (!converter->init()) {
        return nullptr;
    }
    return converter;
}

MdpImageConverter::MdpImageConverter() = default;

MdpImageConverter::~MdpImageConverter() {
#ifndef MINDONE_CODEC2_NO_DPFRAMEWORK
    if (mImpl && mImpl->stream && mImpl->api) {
        mImpl->api->dtor(mImpl->stream);
    }
#endif
}

bool MdpImageConverter::init() {
#ifdef MINDONE_CODEC2_NO_DPFRAMEWORK
    mUseDirect = mDirectBlit.Init();
    return mUseDirect;
#else
    char mode[PROPERTY_VALUE_MAX] = {};
    property_get(kMdpModeProperty, mode, "auto");
    if (strcmp(mode, "direct") == 0) {
        ALOGI("MDP mode=direct: using MdpDirectBlit without libdpframework.so");
        mUseDirect = mDirectBlit.Init();
        return mUseDirect;
    }

    const DpBlitApi* api = DpBlitApi::get();
    if (!api) {
        ALOGI("libdpframework.so unavailable: falling back to MdpDirectBlit");
        mUseDirect = mDirectBlit.Init();
        return mUseDirect;
    }
    mImpl = std::make_unique<Impl>();
    mImpl->api = api;
    mImpl->stream = reinterpret_cast<DpBlitStream*>(mImpl->storage);
    api->ctor(mImpl->stream);
    mUseDirect = false;
    return true;
#endif
}

bool MdpImageConverter::convertMM21ToNV12(const TiledMM21Image& src, const NV12WritableImage& dst,
                                          int width, int height) {
#ifdef MINDONE_CODEC2_NO_DPFRAMEWORK
    const bool ready = mUseDirect && mDirectBlit.ready();
#else
    const bool ready = mUseDirect ? mDirectBlit.ready() : (mImpl && mImpl->stream);
#endif
    if (!ready || src.dmaBufFd < 0 || dst.dmaBufFd < 0 || width <= 0 || height <= 0) {
        ALOGE("convertMM21ToNV12: invalid arguments (srcFd=%d dstFd=%d width=%d height=%d)",
              src.dmaBufFd, dst.dmaBufFd, width, height);
        return false;
    }

    if (!src.y || !src.uv || src.strideY > UINT32_MAX || src.strideUV > UINT32_MAX) {
        return false;
    }
    const uint64_t yBytes = static_cast<uint64_t>(src.strideY) * height;
    const uint64_t uvBytes = static_cast<uint64_t>(src.strideUV) * (height / 2);
    const bool validSrcStride = mUseDirect
                                        ? (src.strideY >= static_cast<size_t>(width) &&
                                           (src.strideY % 16) == 0)
                                        : (src.strideY == static_cast<size_t>(width));
    if (width % 16 || height % 32 || !validSrcStride ||
        src.strideUV != src.strideY || yBytes > UINT32_MAX || uvBytes > UINT32_MAX ||
        yBytes + uvBytes > src.dmaBufSize ||
        reinterpret_cast<uintptr_t>(src.uv) < reinterpret_cast<uintptr_t>(src.y) ||
        reinterpret_cast<uintptr_t>(src.uv) - reinterpret_cast<uintptr_t>(src.y) != yBytes ||
        dst.offsetY != 0 ||
        dst.strideY < static_cast<size_t>(width) || dst.strideY > INT32_MAX ||
        dst.strideUV > INT32_MAX || dst.strideV != dst.strideUV ||
        (dst.chromaStep != 1 && dst.chromaStep != 2)) {
        return false;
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

    if (mUseDirect) {
        mdpdirect::BlitParams params{};
        params.codedWidth = width;
        params.codedHeight = height;
        params.cropX = 0;
        params.cropY = 0;
        params.cropWidth = width;
        params.cropHeight = height;
        params.srcFd = src.dmaBufFd;
        params.srcStrideY = static_cast<uint32_t>(src.strideY);
        params.srcStrideUV = static_cast<uint32_t>(src.strideUV);
        params.srcOffsetY = 0;
        params.srcOffsetUV = static_cast<size_t>(yBytes);
        params.srcDmaBufSize = src.dmaBufSize;
        params.dstFd = dst.dmaBufFd;
        params.dstFormat = dstFormat;
        params.dstStrideY = static_cast<uint32_t>(dst.strideY);
        params.dstStrideUV = static_cast<uint32_t>(dst.strideUV);
        params.dstOffsetY = dst.offsetY;
        params.dstOffsetC = dstOffsetC;
        params.dstOffsetV = dstOffsetV;
        params.dstDmaBufSize = dst.dmaBufSize;
        return mDirectBlit.Execute(params);
    }

#ifndef MINDONE_CODEC2_NO_DPFRAMEWORK
    unsigned int srcPlaneSizes[2] = {static_cast<unsigned int>(yBytes),
                                     static_cast<unsigned int>(uvBytes)};
    unsigned int dstPlaneSizes[3] = {static_cast<unsigned int>(first), 0, 0};
    unsigned int dstPlaneCount;
    const DP_COLOR_ENUM dstColor = static_cast<DP_COLOR_ENUM>(static_cast<uint32_t>(dstFormat));
    if (dst.chromaStep == 2) {
        dstPlaneCount = 2;
        dstPlaneSizes[1] = static_cast<unsigned int>(dstChromaBytes);
    } else {
        dstPlaneCount = 3;
        dstPlaneSizes[1] = static_cast<unsigned int>(second - first);
        dstPlaneSizes[2] = static_cast<unsigned int>(dstChromaBytes);
    }
    int rc;

    mdpreplay::Config cfg;
    cfg.width = width;
    cfg.height = height;
    cfg.srcPlaneSize0 = srcPlaneSizes[0];
    cfg.srcPlaneSize1 = srcPlaneSizes[1];
    cfg.dstPlaneSize0 = dstPlaneSizes[0];
    cfg.dstPlaneSize1 = dstPlaneSizes[1];
    cfg.dstPlaneSize2 = dstPlaneSizes[2];
    cfg.dstPlaneCount = dstPlaneCount;
    cfg.dstColor = dstColor;
    cfg.dstStrideY = dst.strideY;
    cfg.dstStrideUV = dst.strideUV;

    if (!mEngine.permanentlyDisabled() && mEngine.configMatches(cfg) &&
        mEngine.Replay(src.dmaBufFd, dst.dmaBufFd)) {
        return true;
    }

    DpBlitStream* const stream = mImpl->stream;

    rc = stream->setSrcConfig(width, height, DP_COLOR_420_BLKP, DP_INTERLACE_NONE, nullptr);
    if (rc != 0) {
        ALOGE("DpBlitStream::setSrcConfig failed, rc=%d", rc);
        return false;
    }
    rc = stream->setSrcBuffer(src.dmaBufFd, srcPlaneSizes, 2);
    if (rc != 0) {
        ALOGE("DpBlitStream::setSrcBuffer failed, rc=%d", rc);
        return false;
    }
    rc = stream->setDstConfig(width, height, static_cast<int>(dst.strideY),
                              static_cast<int>(dst.strideUV), dstColor, DP_PROFILE_BT601,
                              DP_INTERLACE_NONE, nullptr, DP_SECURE_NONE, true);
    if (rc != 0) {
        ALOGE("DpBlitStream::setDstConfig failed, rc=%d", rc);
        return false;
    }
    rc = stream->setDstBuffer(dst.dmaBufFd, dstPlaneSizes, dstPlaneCount);
    if (rc != 0) {
        ALOGE("DpBlitStream::setDstBuffer failed, rc=%d", rc);
        return false;
    }

    if (mEngine.permanentlyDisabled()) {
        rc = stream->invalidate(nullptr);
    } else {
        mEngine.BeginRecord(cfg, src.dmaBufFd, dst.dmaBufFd);
        rc = stream->invalidate(nullptr);
        char reason[mdpreplay::kReasonBufSize];
        if (!mEngine.EndRecord(cfg, src.dmaBufFd, dst.dmaBufFd, rc == 0, reason, sizeof(reason))) {
            ALOGI("MDP replay capture not armed for %dx%d: %s", width, height, reason);
        } else {
            ALOGI("MDP replay capture armed for %dx%d, %d job(s)", width, height,
                  mEngine.jobCount());
        }
    }

    if (rc != 0) {
        ALOGE("DpBlitStream::invalidate failed, rc=%d", rc);
        return false;
    }
    return true;
#else
    return false;
#endif
}

}
