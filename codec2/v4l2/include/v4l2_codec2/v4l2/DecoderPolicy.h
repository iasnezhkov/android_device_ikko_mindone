// SPDX-FileCopyrightText: 2026 The LineageOS Project
// SPDX-License-Identifier: Apache-2.0

#ifndef ANDROID_V4L2_CODEC2_V4L2_DECODER_POLICY_H
#define ANDROID_V4L2_CODEC2_V4L2_DECODER_POLICY_H

#include <stddef.h>
#include <stdint.h>

#include <algorithm>
#include <cmath>

namespace android {

constexpr uint32_t kV4l2EventSourceChange = 5u;
constexpr uint32_t kV4l2EventSrcChResolution = 1u << 0;
constexpr uint32_t kV4l2EventMtkVdecError = 0x08000000u + 0x2001u;

constexpr uint32_t kV4l2CtrlClassMpeg = 0x00990000u;
constexpr uint32_t kV4l2CidMtkDecodeMode = kV4l2CtrlClassMpeg | 0x2002u;
constexpr uint32_t kV4l2CidMtkColorDesc = kV4l2CtrlClassMpeg | 0x2007u;
constexpr uint32_t kV4l2CidMtkOperatingRate = kV4l2CtrlClassMpeg | 0x2010u;
constexpr uint32_t kV4l2CidMtkEncodeOperationRate = kV4l2CtrlClassMpeg | 0x2018u;
constexpr uint32_t kV4l2CidMtkEncodeEnableHighQuality = kV4l2CtrlClassMpeg | 0x202du;
constexpr uint32_t kV4l2CidMtkRealTimePriority = kV4l2CtrlClassMpeg | 0x2030u;

constexpr int32_t kMtkDecodeModeNormal = 1;
constexpr int32_t kMtkDecodeModeLowLatency = 4;

constexpr uint32_t kV4l2BufFlagNoCacheInvalidate = 0x00000800u;
constexpr uint32_t kV4l2BufFlagNoCacheClean = 0x00001000u;

struct MtkDvfsControls {
    int32_t operatingRate;
    int32_t realTimePriority;
};

inline MtkDvfsControls computeDecoderDvfsControls(float operatingRate, int32_t c2Priority) {
    MtkDvfsControls result{};
    if (!std::isfinite(operatingRate) || operatingRate <= 0.0f) {
        result.operatingRate = 0;
    } else if (operatingRate >= 4096.0f) {
        result.operatingRate = 4096;
    } else {
        const long rounded = std::lround(operatingRate);
        result.operatingRate = static_cast<int32_t>(std::clamp(rounded, 1L, 4096L));
    }
    result.realTimePriority = (c2Priority < 0) ? -1 : 0;
    return result;
}

inline uint32_t computeEncoderOperatingRate(uint32_t framerate, float operatingRate) {
    uint32_t opRate = 0u;
    if (std::isfinite(operatingRate) && operatingRate > 0.0f) {
        if (operatingRate >= 2048.0f) {
            opRate = 2048u;
        } else {
            const long rounded = std::lround(operatingRate);
            opRate = static_cast<uint32_t>(std::clamp(rounded, 1L, 2048L));
        }
    }
    const uint32_t effective = std::max(framerate, opRate);
    return std::clamp(effective, 1u, 2048u);
}

inline bool shouldEnableEncoderHighQuality(uint32_t effectiveOperatingRate) {
    return effectiveOperatingRate <= 60u;
}

constexpr int32_t kEncoderDefaultMinQp = 10;
constexpr int32_t kEncoderDefaultMaxQp = 51;

inline size_t computeDecoderOutputBufferCount(size_t driverMinBuffers, size_t fallbackMinBuffers,
                                              bool lowLatency) {
    const size_t extraMargin = lowLatency ? 3u : 7u;
    if (driverMinBuffers == 0u) {
        return lowLatency ? std::min(fallbackMinBuffers, size_t{8u}) : fallbackMinBuffers;
    }
    const size_t required = driverMinBuffers + extraMargin;
    const size_t floorCount = lowLatency ? size_t{4u} : size_t{8u};
    return std::max(required, floorCount);
}

inline uint32_t computeCaptureQueueDmaBufFlags(bool cpuDirectReadWithoutSync) {
    if (cpuDirectReadWithoutSync) {
        return 0u;
    }
    return kV4l2BufFlagNoCacheClean | kV4l2BufFlagNoCacheInvalidate;
}

inline uint32_t computeEncodeInputDmaBufFlags(bool swWriteUsage) {
    return swWriteUsage ? 0u : kV4l2BufFlagNoCacheClean;
}

enum class DecoderEventAction {
    kNone,
    kResolutionChange,
    kFatalError,
};

inline DecoderEventAction classifyDecoderEvent(uint32_t type, uint32_t srcChanges) {
    if (type == kV4l2EventMtkVdecError) {
        return DecoderEventAction::kFatalError;
    }
    if (type == kV4l2EventSourceChange && (srcChanges & kV4l2EventSrcChResolution) != 0u) {
        return DecoderEventAction::kResolutionChange;
    }
    return DecoderEventAction::kNone;
}

struct MdpFallbackTracker {
    static constexpr uint32_t kMaxConsecutiveFailures = 3u;
    static constexpr uint32_t kMdpRetryIntervalFrames = 300u;

    uint32_t consecutiveFailures = 0u;
    uint32_t framesSinceDisabled = 0u;
    bool disabled = false;

    void recordPrimaryAttempt() { framesSinceDisabled = 0u; }

    bool recordPrimaryFailure() {
        if (disabled) {
            framesSinceDisabled = 0u;
            return false;
        }
        ++consecutiveFailures;
        if (consecutiveFailures >= kMaxConsecutiveFailures) {
            disabled = true;
            framesSinceDisabled = 0u;
            return true;
        }
        return false;
    }

    void recordSuccess() {
        consecutiveFailures = 0u;
        framesSinceDisabled = 0u;
        disabled = false;
    }

    void recordCpuFallbackFrame() {
        if (disabled && framesSinceDisabled < kMdpRetryIntervalFrames) {
            ++framesSinceDisabled;
        }
    }

    void resetForResolutionChange() {
        consecutiveFailures = 0u;
        framesSinceDisabled = 0u;
        disabled = false;
    }

    bool shouldTryPrimary() const {
        return !disabled || framesSinceDisabled >= kMdpRetryIntervalFrames;
    }

    bool isDisabled() const { return disabled; }
};

struct CaptureErrorTracker {
    static constexpr uint32_t kMaxConsecutiveErrors = 8u;

    uint32_t consecutiveErrors = 0u;

    bool recordError() {
        ++consecutiveErrors;
        return consecutiveErrors >= kMaxConsecutiveErrors;
    }

    void recordGoodFrame() { consecutiveErrors = 0u; }

    void reset() { consecutiveErrors = 0u; }
};

}

#endif
