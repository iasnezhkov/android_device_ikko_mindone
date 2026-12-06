/*
 * SPDX-FileCopyrightText: 2026 The LineageOS Project
 * SPDX-License-Identifier: Apache-2.0
 */

#pragma once

#include <cstddef>
#include <cstdint>
#include <cstring>

namespace mindone::camera_pq {

constexpr size_t kAshmemSize = 0x284680;
constexpr size_t kTdshpIndexWordOffset = 234336;
constexpr size_t kTdshpIndexByteOffset = kTdshpIndexWordOffset * sizeof(int32_t);
constexpr size_t kTdshpIndexSizeBytes = 0x3d98;

constexpr size_t kPropSlotScltm = 0x02;
constexpr size_t kPropSlotCaltm = 0x03;
constexpr size_t kPropSlotClearZoom = 0x06;
constexpr size_t kPropSlotHfg = 0x07;
constexpr size_t kPropSlotHfgEnable = 0x08;
constexpr size_t kPropSlotDre30 = 0x09;
constexpr size_t kPropSlotDs = 0x0a;
constexpr size_t kPropSlotAal = 0x0e;
constexpr size_t kPropSlotMdpCcorr = 0x10;
constexpr size_t kPropSlotHfgSupport = 0x39;
constexpr size_t kPropSlotEnd = 0x42;

static_assert(kAshmemSize % sizeof(int32_t) == 0);
static_assert(kTdshpIndexByteOffset + kTdshpIndexSizeBytes <= kAshmemSize);
static_assert((kPropSlotEnd + 1) * sizeof(int32_t) < kTdshpIndexByteOffset);

struct PqPropertySnapshot {
    int32_t scltm = 0;
    int32_t caltm = 1;
    int32_t clearZoom = 1;
    int32_t hfg = 0;
    int32_t dre30 = 0;
    int32_t ds = 0;
    int32_t aal = 0;
    int32_t mdpCcorr = 0;
};

inline bool populatePqAshmem(uint8_t* dst, size_t dstSize, const uint8_t* tdshp, size_t tdshpSize,
                             const PqPropertySnapshot& props) {
    if (dst == nullptr || dstSize < kAshmemSize) return false;
    if (tdshp != nullptr && tdshpSize > kTdshpIndexSizeBytes) return false;
    std::memset(dst, 0, kAshmemSize);
    auto* words = reinterpret_cast<int32_t*>(dst);
    words[kPropSlotScltm] = props.scltm;
    words[kPropSlotCaltm] = props.caltm;
    words[kPropSlotClearZoom] = props.clearZoom;
    words[kPropSlotHfg] = props.hfg;
    words[kPropSlotHfgEnable] = props.hfg;
    words[kPropSlotDre30] = props.dre30;
    words[kPropSlotDs] = props.ds;
    words[kPropSlotAal] = props.aal;
    words[kPropSlotMdpCcorr] = props.mdpCcorr;
    words[kPropSlotHfgSupport] = props.hfg;
    if (tdshp != nullptr && tdshpSize > 0) {
        std::memcpy(dst + kTdshpIndexByteOffset, tdshp, tdshpSize);
    }
    return true;
}

}
