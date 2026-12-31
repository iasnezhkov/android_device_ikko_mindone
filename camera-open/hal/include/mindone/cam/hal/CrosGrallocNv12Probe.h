/*
 * SPDX-FileCopyrightText: 2026 The LineageOS Project
 * SPDX-License-Identifier: Apache-2.0
 */

#pragma once

#include <cstdint>
#include <limits>

namespace mindone::cam::hal {

constexpr uint32_t kCrosGrallocMagic = 0xABCDDCBAU;
constexpr uint32_t kDrmFormatNv12 = 0x3231564EU;
constexpr int kCrosGrallocMaxPlanes = 4;
constexpr int kCrosGrallocMaxFds = kCrosGrallocMaxPlanes + 1;
constexpr int kCrosGrallocStridesWord = 5;
constexpr int kCrosGrallocOffsetsWord = 9;
constexpr int kCrosGrallocWidthWord = 18;
constexpr int kCrosGrallocHeightWord = 19;
constexpr int kCrosGrallocFormatWord = 20;
constexpr int kCrosGrallocModifierLoWord = 22;
constexpr int kCrosGrallocModifierHiWord = 23;
constexpr int kCrosGrallocMagicWord = 26;
constexpr int kCrosGrallocNumPlanesWord = 31;
constexpr int kCrosGrallocReservedSizeLoWord = 32;
constexpr int kCrosGrallocReservedSizeHiWord = 33;
constexpr int kCrosGrallocTotalSizeLoWord = 34;
constexpr int kCrosGrallocTotalSizeHiWord = 35;
constexpr int kCrosGrallocHandleWords = 36;

inline int effectiveNv12PlaneFdCount(const int* data, int num_fds, int num_ints) {
    if (!data || num_fds <= 0) {
        return 0;
    }
    if (num_ints <= 0 || num_fds <= 1 || num_fds > kCrosGrallocMaxFds) {
        return num_fds;
    }
    const int64_t total_words = static_cast<int64_t>(num_fds) + static_cast<int64_t>(num_ints);
    if (total_words < kCrosGrallocHandleWords) {
        return num_fds;
    }
    if (static_cast<uint32_t>(data[kCrosGrallocMagicWord]) != kCrosGrallocMagic) {
        return num_fds;
    }
    const uint32_t num_planes = static_cast<uint32_t>(data[kCrosGrallocNumPlanesWord]);
    if (num_planes < 1U || num_planes > static_cast<uint32_t>(kCrosGrallocMaxPlanes) ||
        static_cast<uint32_t>(num_fds) != num_planes + 1U) {
        return num_fds;
    }
    for (int i = num_fds; i < kCrosGrallocMaxFds; ++i) {
        if (data[i] != -1) {
            return num_fds;
        }
    }
    const uint64_t reserved_size =
        static_cast<uint64_t>(static_cast<uint32_t>(data[kCrosGrallocReservedSizeLoWord])) |
        (static_cast<uint64_t>(static_cast<uint32_t>(data[kCrosGrallocReservedSizeHiWord])) << 32U);
    const uint64_t total_size =
        static_cast<uint64_t>(static_cast<uint32_t>(data[kCrosGrallocTotalSizeLoWord])) |
        (static_cast<uint64_t>(static_cast<uint32_t>(data[kCrosGrallocTotalSizeHiWord])) << 32U);
    if (reserved_size == 0ULL || total_size < reserved_size) {
        return num_fds;
    }
    return static_cast<int>(num_planes);
}

inline bool tryParseCrosGrallocNv12Layout(const int* data, int num_fds, int num_ints,
                                          uint32_t width, uint32_t height, uint64_t buf_size,
                                          uint32_t* out_y_offset, uint32_t* out_y_stride,
                                          uint32_t* out_uv_offset, uint32_t* out_uv_stride) {
    if (!data || !out_y_offset || !out_y_stride || !out_uv_offset || !out_uv_stride ||
        num_fds < 2 || num_fds > kCrosGrallocMaxFds || num_ints <= 0 || width < 4U ||
        height < 2U || (height & 1U) != 0U) {
        return false;
    }
    const int64_t total_words = static_cast<int64_t>(num_fds) + static_cast<int64_t>(num_ints);
    if (total_words < kCrosGrallocHandleWords) {
        return false;
    }
    if (static_cast<uint32_t>(data[kCrosGrallocMagicWord]) != kCrosGrallocMagic) {
        return false;
    }
    const uint32_t num_planes = static_cast<uint32_t>(data[kCrosGrallocNumPlanesWord]);
    if (num_planes != 2U) {
        return false;
    }
    const int plane_fds = effectiveNv12PlaneFdCount(data, num_fds, num_ints);
    if (plane_fds != 2) {
        return false;
    }
    for (int i = num_fds; i < kCrosGrallocMaxFds; ++i) {
        if (data[i] != -1) {
            return false;
        }
    }
    const uint32_t h_width = static_cast<uint32_t>(data[kCrosGrallocWidthWord]);
    const uint32_t h_height = static_cast<uint32_t>(data[kCrosGrallocHeightWord]);
    const uint32_t h_format = static_cast<uint32_t>(data[kCrosGrallocFormatWord]);
    const uint64_t h_modifier =
        static_cast<uint64_t>(static_cast<uint32_t>(data[kCrosGrallocModifierLoWord])) |
        (static_cast<uint64_t>(static_cast<uint32_t>(data[kCrosGrallocModifierHiWord])) << 32U);
    if (h_width != width || h_height != height || h_format != kDrmFormatNv12 || h_modifier != 0ULL) {
        return false;
    }
    const uint32_t y_stride = static_cast<uint32_t>(data[kCrosGrallocStridesWord + 0]);
    const uint32_t uv_stride = static_cast<uint32_t>(data[kCrosGrallocStridesWord + 1]);
    const uint32_t y_offset = static_cast<uint32_t>(data[kCrosGrallocOffsetsWord + 0]);
    const uint32_t uv_offset = static_cast<uint32_t>(data[kCrosGrallocOffsetsWord + 1]);
    if (y_offset != 0U || y_stride < width || (y_stride & 3U) != 0U || uv_stride != y_stride ||
        (uv_offset & 3U) != 0U) {
        return false;
    }
    const uint64_t y_bytes = static_cast<uint64_t>(y_stride) * height;
    const uint64_t uv_bytes = static_cast<uint64_t>(uv_stride) * (height / 2U);
    if (static_cast<uint64_t>(uv_offset) < y_bytes ||
        static_cast<uint64_t>(uv_offset) + uv_bytes > buf_size) {
        return false;
    }
    *out_y_offset = y_offset;
    *out_y_stride = y_stride;
    *out_uv_offset = uv_offset;
    *out_uv_stride = uv_stride;
    return true;
}

}
