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
constexpr size_t kTdshpIndexWordOffset = 299872;
constexpr size_t kTdshpIndexByteOffset = kTdshpIndexWordOffset * sizeof(int32_t);
constexpr size_t kTdshpIndexSizeBytes = 0x3d98;

constexpr size_t kPropSlotShpEnable = 0x02;
constexpr size_t kPropSlotDShpEnable = 0x03;
constexpr size_t kPropSlotIsoShpEnable = 0x06;
constexpr size_t kPropSlotUltraResEnable = 0x07;
constexpr size_t kPropSlotHfgEnable = 0x08;
constexpr size_t kPropSlotMdpDreEnable = 0x18;
constexpr size_t kPropSlotDreDemoWinX = 0x1f;
constexpr size_t kPropSlotScltmSupport = 0x2b;
constexpr size_t kPropSlotMdpCcorrSupport = 0x31;
constexpr size_t kPropSlotUltraResSupport = 0x35;
constexpr size_t kPropSlotDcSupport = 0x36;
constexpr size_t kPropSlotDsSupport = 0x38;
constexpr size_t kPropSlotHfgSupport = 0x39;
constexpr size_t kPropSlotCaltmSupport = 0x3a;
constexpr size_t kPropSlotClearZoomSupport = 0x3b;
constexpr size_t kPropSlotEnd = 0x42;

constexpr int32_t kDefaultDreDemoWinX = 0x1fff0000;

static_assert(kAshmemSize % sizeof(int32_t) == 0);
static_assert(kTdshpIndexByteOffset == 0x124d80);
static_assert(kTdshpIndexByteOffset + kTdshpIndexSizeBytes <= kAshmemSize);
static_assert((kPropSlotEnd + 1) * sizeof(int32_t) < kTdshpIndexByteOffset);

struct PqPropertySnapshot {
    int32_t scltm = 0;
    int32_t caltm = 1;
    int32_t clearZoom = 0;
    int32_t hfg = 0;
    int32_t ds = 0;
    int32_t mdpCcorr = 0;
};

inline bool populatePqAshmem(uint8_t* dst, size_t dstSize, const uint8_t* tdshp, size_t tdshpSize,
                             const PqPropertySnapshot& props) {
    if (dst == nullptr || dstSize < kAshmemSize) return false;
    if (tdshp != nullptr && tdshpSize > kTdshpIndexSizeBytes) return false;
    std::memset(dst, 0, kAshmemSize);
    auto* words = reinterpret_cast<int32_t*>(dst);
    const int32_t dsEnabled = (props.clearZoom || props.ds) ? 1 : 0;
    words[kPropSlotShpEnable] = dsEnabled;
    words[kPropSlotDShpEnable] = dsEnabled;
    words[kPropSlotIsoShpEnable] = props.clearZoom ? 1 : 0;
    words[kPropSlotUltraResEnable] = 0;
    words[kPropSlotHfgEnable] = props.hfg ? 2 : 0;
    words[kPropSlotMdpDreEnable] = props.caltm ? 1 : 0;
    words[kPropSlotDreDemoWinX] = kDefaultDreDemoWinX;
    words[kPropSlotScltmSupport] = props.scltm;
    words[kPropSlotMdpCcorrSupport] = props.mdpCcorr;
    words[kPropSlotUltraResSupport] = 0;
    words[kPropSlotDcSupport] = 0;
    words[kPropSlotDsSupport] = props.ds;
    words[kPropSlotHfgSupport] = props.hfg;
    words[kPropSlotCaltmSupport] = props.caltm;
    words[kPropSlotClearZoomSupport] = props.clearZoom;
    if (tdshp != nullptr && tdshpSize > 0) {
        std::memcpy(dst + kTdshpIndexByteOffset, tdshp, tdshpSize);
    }
    return true;
}

}
