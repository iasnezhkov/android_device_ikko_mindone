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
    assert(props.clearZoom == 0);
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
    props.ds = 0;
    props.mdpCcorr = 0;
    assert(populatePqAshmem(buf.data(), buf.size(), tdshp.data(), tdshp.size(), props));

    const auto* words = reinterpret_cast<const int32_t*>(buf.data());
    assert(kTdshpIndexWordOffset == 299872);
    assert(kTdshpIndexByteOffset == 0x124d80);
    assert(words[kPropSlotShpEnable] == 1);
    assert(words[kPropSlotDShpEnable] == 1);
    assert(words[kPropSlotIsoShpEnable] == 1);
    assert(words[kPropSlotUltraResEnable] == 0);
    assert(words[kPropSlotHfgEnable] == 0);
    assert(words[kPropSlotMdpDreEnable] == 1);
    assert(words[kPropSlotDreDemoWinX] == kDefaultDreDemoWinX);
    assert(words[kPropSlotScltmSupport] == 0);
    assert(words[kPropSlotMdpCcorrSupport] == 0);
    assert(words[kPropSlotUltraResSupport] == 0);
    assert(words[kPropSlotDcSupport] == 0);
    assert(words[kPropSlotDsSupport] == 0);
    assert(words[kPropSlotHfgSupport] == 0);
    assert(words[kPropSlotCaltmSupport] == 1);
    assert(words[kPropSlotClearZoomSupport] == 1);

    for (size_t i = 0; i < tdshp.size(); ++i) {
        assert(buf[kTdshpIndexByteOffset + i] == tdshp[i]);
    }
    assert(buf[kTdshpIndexByteOffset - 1] == 0);
    assert(buf[kTdshpIndexByteOffset + kTdshpIndexSizeBytes] == 0);

    props.caltm = 0;
    props.clearZoom = 0;
    props.ds = 1;
    assert(populatePqAshmem(buf.data(), buf.size(), nullptr, 0, props));
    assert(words[kPropSlotShpEnable] == 1);
    assert(words[kPropSlotDShpEnable] == 1);
    assert(words[kPropSlotIsoShpEnable] == 0);
    assert(words[kPropSlotDsSupport] == 1);
    assert(words[kPropSlotMdpDreEnable] == 0);
    assert(words[kPropSlotCaltmSupport] == 0);
    assert(words[kPropSlotClearZoomSupport] == 0);
    assert(words[kPropSlotDreDemoWinX] == kDefaultDreDemoWinX);

    props.ds = 0;
    assert(populatePqAshmem(buf.data(), buf.size(), nullptr, 0, props));
    assert(words[kPropSlotShpEnable] == 0);
    assert(words[kPropSlotDShpEnable] == 0);
    assert(words[kPropSlotIsoShpEnable] == 0);
    assert(words[kPropSlotDsSupport] == 0);

    std::cout << "PASS camera_pq_test: ashmem layout (" << kAshmemSize << " B), tdshp offset "
              << kTdshpIndexWordOffset << ", property slots, bounds checks\n";
    return 0;
}
