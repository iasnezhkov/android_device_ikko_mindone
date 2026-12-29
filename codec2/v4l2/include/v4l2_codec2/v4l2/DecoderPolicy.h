// SPDX-FileCopyrightText: 2026 The LineageOS Project
// SPDX-License-Identifier: Apache-2.0

#ifndef ANDROID_V4L2_CODEC2_V4L2_DECODER_POLICY_H
#define ANDROID_V4L2_CODEC2_V4L2_DECODER_POLICY_H

#include <stdint.h>

namespace android {

constexpr uint32_t kV4l2EventSourceChange = 5u;
constexpr uint32_t kV4l2EventSrcChResolution = 1u << 0;
constexpr uint32_t kV4l2EventMtkVdecError = 0x08000000u + 0x2001u;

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

    uint32_t consecutiveFailures = 0u;
    bool disabled = false;

    bool recordPrimaryFailure() {
        if (disabled) {
            return false;
        }
        ++consecutiveFailures;
        if (consecutiveFailures >= kMaxConsecutiveFailures) {
            disabled = true;
            return true;
        }
        return false;
    }

    void recordSuccess() { consecutiveFailures = 0u; }

    void resetForResolutionChange() {
        consecutiveFailures = 0u;
        disabled = false;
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
