/*
 * SPDX-FileCopyrightText: 2026 The LineageOS Project
 * SPDX-License-Identifier: Apache-2.0
 */

#pragma once

#include <array>
#include <cstdint>
#include <set>

namespace mindone::camera {

constexpr int64_t kMinStreamUseCase = 0;
constexpr int64_t kMaxStreamUseCase = 5;

constexpr int32_t kDngMatrixDenom = 65536;
constexpr std::array<int32_t, 9> kDngColorMatrix1 = {
        50851, -13789, -8121, -3673, 71423, -2201, -3076, 10718, 24190,
};
constexpr std::array<int32_t, 9> kDngColorMatrix2 = {
        77219, -43475, -12735, -2842, 71107, -6881, 732, 6118, 31006,
};
constexpr std::array<int32_t, 9> kDngForwardMatrix1 = {
        35691, 15487, 12013, 2799, 60213, 2524, 2360, -18030, 69751,
};
constexpr std::array<int32_t, 9> kDngForwardMatrix2 = {
        27513, 19258, 16421, -2348, 61390, 6495, -859, -33888, 88828,
};

constexpr uint8_t kDefaultStillJpegQuality = 96;
constexpr uint8_t kDefaultThumbnailJpegQuality = 90;

constexpr bool validStreamUseCase(int64_t useCase) {
    return useCase >= kMinStreamUseCase && useCase <= kMaxStreamUseCase;
}

inline bool validOutputStreamBuffer(const std::set<int32_t>& configuredStreams, int32_t streamId,
                                    int64_t bufferId, bool emptyHandle) {
    if (configuredStreams.find(streamId) == configuredStreams.end()) return false;
    if (bufferId == 0 && emptyHandle) return false;
    return true;
}

}
