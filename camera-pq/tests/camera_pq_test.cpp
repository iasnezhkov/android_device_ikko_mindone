/*
 * SPDX-FileCopyrightText: 2026 The LineageOS Project
 * SPDX-License-Identifier: Apache-2.0
 */

#include "CameraPqLayout.h"

#include <cassert>
#include <cstdint>
#include <iostream>
#include <vector>

using namespace mindone::camera_pq;

int main() {
    std::vector<uint8_t> small(kAshmemSize - 1, 0xff);
    PqPropertySnapshot props;
    assert(props.hfg == 0);
    assert(props.caltm == 1);
    assert(props.clearZoom == 1);
    assert(!populatePqAshmem(nullptr, kAshmemSize, nullptr, 0, props));
    assert(!populatePqAshmem(small.data(), small.size(), nullptr, 0, props));

    std::vector<uint8_t> buf(kAshmemSize, 0xaa);
    std::vector<uint8_t> oversizeTdshp(kTdshpIndexSizeBytes + 4, 0x33);
    assert(!populatePqAshmem(buf.data(), buf.size(), oversizeTdshp.data(), oversizeTdshp.size(), props));

    std::vector<uint8_t> tdshp(kTdshpIndexSizeBytes);
    for (size_t i = 0; i < tdshp.size(); ++i) {
        tdshp[i] = static_cast<uint8_t>((i * 37 + 11) & 0xff);
    }
    props.scltm = 0;
    props.caltm = 1;
    props.clearZoom = 1;
    props.hfg = 0;
    props.dre30 = 0;
    props.ds = 0;
    props.aal = 0;
    props.mdpCcorr = 0;
    assert(populatePqAshmem(buf.data(), buf.size(), tdshp.data(), tdshp.size(), props));

    const auto* words = reinterpret_cast<const int32_t*>(buf.data());
    assert(words[kPropSlotScltm] == 0);
    assert(words[kPropSlotCaltm] == 1);
    assert(words[kPropSlotClearZoom] == 1);
    assert(words[kPropSlotHfg] == 0);
    assert(words[kPropSlotHfgEnable] == 0);
    assert(words[kPropSlotDre30] == 0);
    assert(words[kPropSlotDs] == 0);
    assert(words[kPropSlotAal] == 0);
    assert(words[kPropSlotMdpCcorr] == 0);
    assert(words[kPropSlotHfgSupport] == 0);

    for (size_t i = 0; i < tdshp.size(); ++i) {
        assert(buf[kTdshpIndexByteOffset + i] == tdshp[i]);
    }
    assert(buf[kTdshpIndexByteOffset - 1] == 0);
    assert(buf[kTdshpIndexByteOffset + kTdshpIndexSizeBytes] == 0);

    std::cout << "PASS camera_pq_test: ashmem layout (" << kAshmemSize << " B), tdshp offset "
              << kTdshpIndexWordOffset << ", property slots, bounds checks\n";
    return 0;
}
