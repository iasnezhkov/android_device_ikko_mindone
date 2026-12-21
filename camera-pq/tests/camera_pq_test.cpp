/*
 * SPDX-FileCopyrightText: 2026 The LineageOS Project
 * SPDX-License-Identifier: Apache-2.0
 */

#include "CameraPqLayout.h"

#ifdef MINDONE_PQ_V2_0_HOST_ABI
#include "pq_v2_0_shim.cpp"
#endif

#include <cassert>
#include <cstdint>
#include <cstring>
#include <iostream>
#include <vector>

#ifdef MINDONE_PQ_V2_0_HOST_ABI
namespace android::hardware::details {
int gUncheckedErrorStatusAborts = 0;
}
#endif

using namespace mindone::camera_pq;

namespace {

void checkAshmemLayout() {
    std::vector<uint8_t> small(kAshmemSize - 1, 0xff);
    PqPropertySnapshot props;
    assert(props.hfg == 0);
    assert(props.caltm == 1);
    assert(props.clearZoom == 0);
    assert(!populatePqAshmem(nullptr, kAshmemSize, nullptr, 0, props));
    assert(!populatePqAshmem(small.data(), small.size(), nullptr, 0, props));

    std::vector<uint8_t> buf(kAshmemSize, 0xaa);
    std::vector<uint8_t> oversizeTdshp(kTdshpIndexSizeBytes + 4, 0x33);
    assert(!populatePqAshmem(buf.data(), buf.size(), oversizeTdshp.data(), oversizeTdshp.size(),
                             props));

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
}

#ifdef MINDONE_PQ_V2_0_HOST_ABI
using ::vendor::mediatek::hardware::pq::V2_0::IPictureQuality;
using ::vendor::mediatek::hardware::pq::V2_0::Result;
using ::vendor::mediatek::hardware::pq::V2_0::kVtableByteOffsetGetAshmem;
using ::vendor::mediatek::hardware::pq::V2_0::kVtableByteOffsetGetGlobalPQStableStatus;
using ::vendor::mediatek::hardware::pq::V2_0::kVtableByteOffsetGetGlobalPQStrength;
using ::vendor::mediatek::hardware::pq::V2_0::kVtableByteOffsetGetGlobalPQStrengthRange;
using ::vendor::mediatek::hardware::pq::V2_0::kVtableByteOffsetGetGlobalPQSwitch;
using ::vendor::mediatek::hardware::pq::V2_0::kVtableByteOffsetVirtualBase;
using ::vendor::mediatek::hardware::pq::V2_0::kVtableSlotCount;

void* const* vptrOf(const void* object) {
    void* const* const* asVptr = reinterpret_cast<void* const* const*>(object);
    return *asVptr;
}

template <typename Fn>
Fn slotAt(const void* object, std::ptrdiff_t byteOffset) {
    const unsigned char* base = reinterpret_cast<const unsigned char*>(vptrOf(object));
    void* entry = nullptr;
    std::memcpy(&entry, base + byteOffset, sizeof(entry));
    return reinterpret_cast<Fn>(entry);
}

std::ptrdiff_t virtualBaseOffsetOf(const void* object) {
    const unsigned char* base = reinterpret_cast<const unsigned char*>(vptrOf(object));
    std::ptrdiff_t offset = 0;
    std::memcpy(&offset, base + kVtableByteOffsetVirtualBase, sizeof(offset));
    return offset;
}

void checkShimAbi() {
    assert(kVtableSlotCount == 54);
    assert(kVtableByteOffsetGetAshmem == 0x120);
    assert(kVtableByteOffsetGetGlobalPQSwitch == 0x178);
    assert(kVtableByteOffsetGetGlobalPQStrength == 0x188);
    assert(kVtableByteOffsetGetGlobalPQStrengthRange == 0x190);
    assert(kVtableByteOffsetGetGlobalPQStableStatus == 0x1a8);
    assert(kVtableByteOffsetVirtualBase == -0x18);

    ::android::sp<IPictureQuality> svc = IPictureQuality::getService("default", false);
    ::android::sp<IPictureQuality> trySvc = IPictureQuality::tryGetService("default", false);
    assert(svc.get() != nullptr);
    assert(svc.get() == trySvc.get());
    assert(!svc->isRemote());

    const unsigned char* obj = reinterpret_cast<const unsigned char*>(svc.get());
    const unsigned char* refBase =
            reinterpret_cast<const unsigned char*>(static_cast<const ::android::RefBase*>(svc.get()));
    assert(virtualBaseOffsetOf(svc.get()) == refBase - obj);

    using GetAshmemFn = ::android::hardware::Return<void> (*)(void*, IPictureQuality::getAshmem_cb);
    using GetIntFn = ::android::hardware::Return<void> (*)(void*, std::function<void(Result, int32_t)>);

    Result ashmemResult = Result::NOT_SUPPORTED;
    size_t ashmemSize = 0;
    const int32_t* words = nullptr;
    auto ashmemRet = slotAt<GetAshmemFn>(svc.get(), kVtableByteOffsetGetAshmem)(
            svc.get(), [&](Result res, const ::android::hardware::hidl_memory& mem) {
                ashmemResult = res;
                ashmemSize = mem.size();
                words = static_cast<const int32_t*>(mem.backing());
            });
    assert(ashmemRet.isOk());
    assert(ashmemResult == Result::OK);
    assert(ashmemSize == kAshmemSize);
    assert(words != nullptr);
    assert(words[kPropSlotMdpDreEnable] == 1);
    assert(words[kPropSlotDreDemoWinX] == kDefaultDreDemoWinX);

    auto checkIntSlot = [&](std::ptrdiff_t offset, int32_t expected) {
        Result r = Result::NOT_SUPPORTED;
        int32_t v = -1;
        auto ret = slotAt<GetIntFn>(svc.get(), offset)(svc.get(), [&](Result res, int32_t val) {
            r = res;
            v = val;
        });
        assert(ret.isOk());
        assert(r == Result::OK);
        assert(v == expected);
    };
    checkIntSlot(kVtableByteOffsetGetGlobalPQSwitch, 0);
    checkIntSlot(kVtableByteOffsetGetGlobalPQStrength, 0);
    checkIntSlot(kVtableByteOffsetGetGlobalPQStrengthRange, 255);
    checkIntSlot(kVtableByteOffsetGetGlobalPQStableStatus, 0);

    auto unsup = svc->setPQMode(0, 0);
    assert(unsup.withDefault(Result::OK) == Result::NOT_SUPPORTED);
    assert(::android::hardware::details::gUncheckedErrorStatusAborts == 0);
}
#endif

}

int main() {
    checkAshmemLayout();
#ifdef MINDONE_PQ_V2_0_HOST_ABI
    checkShimAbi();
#endif
    std::cout << "PASS camera_pq_test: ashmem layout (" << kAshmemSize << " B), tdshp offset "
              << kTdshpIndexWordOffset << ", property slots, bounds checks"
#ifdef MINDONE_PQ_V2_0_HOST_ABI
              << ", pq@2.0 in-process ABI (vptr+0x120 getAshmem, +0x178/+0x188/+0x190/+0x1a8 GlobalPQ)"
#endif
              << "\n";
    return 0;
}
