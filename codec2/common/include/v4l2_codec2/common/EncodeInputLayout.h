// SPDX-FileCopyrightText: 2026 The LineageOS Project
// SPDX-License-Identifier: Apache-2.0

#ifndef ANDROID_V4L2_CODEC2_COMMON_ENCODE_INPUT_LAYOUT_H
#define ANDROID_V4L2_CODEC2_COMMON_ENCODE_INPUT_LAYOUT_H

#include <limits>
#include <stddef.h>
#include <stdint.h>

namespace android {

struct EncodePlaneSubmit {
    uint32_t dataOffset = 0u;
    size_t length = 0u;
    size_t bytesUsed = 0u;
};

inline bool computeEncodePlaneSubmit(uint32_t planeOffset, size_t codedPlaneSize,
                                     size_t codedBytesUsed, size_t visiblePlaneBytes,
                                     size_t fdSize, EncodePlaneSubmit* out) {
    if (!out || codedPlaneSize == 0u || codedBytesUsed == 0u) {
        return false;
    }
    const size_t offset = static_cast<size_t>(planeOffset);
    if (offset > std::numeric_limits<size_t>::max() - codedPlaneSize ||
        offset > std::numeric_limits<size_t>::max() - codedBytesUsed ||
        offset > std::numeric_limits<size_t>::max() - visiblePlaneBytes) {
        return false;
    }
    const size_t minRequired = offset + visiblePlaneBytes;
    if (fdSize > 0u && minRequired > fdSize) {
        return false;
    }
    size_t length = offset + codedPlaneSize;
    size_t bytesUsed = offset + codedBytesUsed;
    if (fdSize > 0u) {
        if (length > fdSize) {
            length = fdSize;
        }
        if (bytesUsed > length) {
            bytesUsed = length;
        }
    }
    if (bytesUsed < minRequired || length < bytesUsed || length < codedPlaneSize) {
        return false;
    }
    out->dataOffset = planeOffset;
    out->length = length;
    out->bytesUsed = bytesUsed;
    return true;
}

}

#endif
