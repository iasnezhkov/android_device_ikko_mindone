// SPDX-FileCopyrightText: 2026 The LineageOS Project
// SPDX-License-Identifier: Apache-2.0

#pragma once

#ifdef MINDONE_PQ_V2_0_HOST_ABI
#include "host_abi.h"
#else
#include <hidl/HidlSupport.h>
#include <hidl/Status.h>
#include <utils/RefBase.h>
#include <utils/StrongPointer.h>
#endif

#include <cstddef>
#include <cstdint>
#include <functional>
#include <string>

namespace vendor::mediatek::hardware::pq::V2_0 {

enum class Result : int32_t {
    OK = 0,
    NOT_SUPPORTED = 1,
    INVALID_ARGUMENTS = 2,
    INVALID_STATE = 3,
    NO_MEMORY = 4,
};

struct dispPQWinParams;
struct dispPQIndexParams;
struct dispPQIoctlParams;
struct globalPQIndex_t;
enum class PQFeatureID : int32_t;

struct IPictureQuality : virtual public ::android::RefBase {
    using getAshmem_cb = std::function<void(Result, const ::android::hardware::hidl_memory&)>;
    using getGlobalPQSwitch_cb = std::function<void(Result, int32_t)>;
    using getGlobalPQStrength_cb = std::function<void(Result, int32_t)>;
    using getGlobalPQStrengthRange_cb = std::function<void(Result, int32_t)>;
    using getGlobalPQStableStatus_cb = std::function<void(Result, int32_t)>;

    static ::android::sp<IPictureQuality> getService(const std::string& serviceName = "default",
                                                     bool getStub = false);
    static ::android::sp<IPictureQuality> tryGetService(const std::string& serviceName = "default",
                                                        bool getStub = false);

    virtual bool isRemote() const;

    virtual ::android::hardware::Return<void> interfaceChain() = 0;
    virtual ::android::hardware::Return<void> debug() = 0;
    virtual ::android::hardware::Return<void> interfaceDescriptor() = 0;
    virtual ::android::hardware::Return<void> getHashChain() = 0;
    virtual ::android::hardware::Return<void> setHALInstrumentation() = 0;
    virtual ::android::hardware::Return<void> linkToDeath() = 0;
    virtual ::android::hardware::Return<void> ping() = 0;
    virtual ::android::hardware::Return<void> getDebugInfo() = 0;
    virtual ::android::hardware::Return<void> notifySyspropsChanged() = 0;
    virtual ::android::hardware::Return<void> unlinkToDeath() = 0;

    virtual ~IPictureQuality();

    virtual ::android::hardware::Return<Result> setColorRegion(int32_t, int32_t, int32_t, int32_t,
                                                               int32_t) = 0;
    virtual ::android::hardware::Return<void> getColorRegion(
            std::function<void(Result, const dispPQWinParams&)>) = 0;
    virtual ::android::hardware::Return<Result> setPQMode(int32_t, int32_t) = 0;
    virtual ::android::hardware::Return<Result> setTDSHPFlag(int32_t) = 0;
    virtual ::android::hardware::Return<void> getTDSHPFlag(
            std::function<void(Result, int32_t)>) = 0;
    virtual ::android::hardware::Return<void> getMappedColorIndex(
            int32_t, int32_t, std::function<void(Result, const dispPQIndexParams&)>) = 0;
    virtual ::android::hardware::Return<void> getMappedTDSHPIndex(
            int32_t, int32_t, std::function<void(Result, const dispPQIndexParams&)>) = 0;
    virtual ::android::hardware::Return<void> getColorIndex(
            int32_t, int32_t, std::function<void(Result, const dispPQIndexParams&)>) = 0;
    virtual ::android::hardware::Return<void> getTDSHPIndex(
            int32_t, int32_t, std::function<void(Result, const dispPQIndexParams&)>) = 0;
    virtual ::android::hardware::Return<Result> setPQIndex(int32_t, int32_t, int32_t, int32_t,
                                                           int32_t) = 0;
    virtual ::android::hardware::Return<Result> setDISPScenario(int32_t, int32_t) = 0;
    virtual ::android::hardware::Return<Result> setFeatureSwitch(PQFeatureID, uint32_t) = 0;
    virtual ::android::hardware::Return<void> getFeatureSwitch(
            PQFeatureID, std::function<void(Result, uint32_t)>) = 0;
    virtual ::android::hardware::Return<Result> enableBlueLight(bool, int32_t) = 0;
    virtual ::android::hardware::Return<void> getBlueLightEnabled(
            std::function<void(Result, bool)>) = 0;
    virtual ::android::hardware::Return<Result> setBlueLightStrength(int32_t, int32_t) = 0;
    virtual ::android::hardware::Return<void> getBlueLightStrength(
            std::function<void(Result, int32_t)>) = 0;
    virtual ::android::hardware::Return<Result> enableChameleon(bool, int32_t) = 0;
    virtual ::android::hardware::Return<void> getChameleonEnabled(
            std::function<void(Result, bool)>) = 0;
    virtual ::android::hardware::Return<Result> setChameleonStrength(int32_t, int32_t) = 0;
    virtual ::android::hardware::Return<void> getChameleonStrength(
            std::function<void(Result, int32_t)>) = 0;
    virtual ::android::hardware::Return<Result> setTuningField(int32_t, int32_t, int32_t) = 0;
    virtual ::android::hardware::Return<void> getTuningField(
            int32_t, int32_t, std::function<void(Result, int32_t)>) = 0;
    virtual ::android::hardware::Return<void> getAshmem(getAshmem_cb _hidl_cb) = 0;
    virtual ::android::hardware::Return<Result> setAmbientLightCT(double, double, double) = 0;
    virtual ::android::hardware::Return<Result> setAmbientLightRGBW(int32_t, int32_t, int32_t,
                                                                    int32_t) = 0;
    virtual ::android::hardware::Return<Result> setGammaIndex(int32_t, int32_t) = 0;
    virtual ::android::hardware::Return<void> getGammaIndex(
            std::function<void(Result, int32_t)>) = 0;
    virtual ::android::hardware::Return<Result> setExternalPanelNits(uint32_t) = 0;
    virtual ::android::hardware::Return<void> getExternalPanelNits(
            std::function<void(Result, uint32_t)>) = 0;
    virtual ::android::hardware::Return<Result> setColorTransform(const void*, int32_t,
                                                                  int32_t) = 0;
    virtual ::android::hardware::Return<void> execIoctl(
            const dispPQIoctlParams&, std::function<void(Result, const dispPQIoctlParams&)>) = 0;
    virtual ::android::hardware::Return<Result> setRGBGain(uint32_t, uint32_t, uint32_t,
                                                           int32_t) = 0;
    virtual ::android::hardware::Return<Result> setGlobalPQSwitch(int32_t) = 0;
    virtual ::android::hardware::Return<void> getGlobalPQSwitch(getGlobalPQSwitch_cb _hidl_cb) = 0;
    virtual ::android::hardware::Return<Result> setGlobalPQStrength(int32_t) = 0;
    virtual ::android::hardware::Return<void> getGlobalPQStrength(
            getGlobalPQStrength_cb _hidl_cb) = 0;
    virtual ::android::hardware::Return<void> getGlobalPQStrengthRange(
            getGlobalPQStrengthRange_cb _hidl_cb) = 0;
    virtual ::android::hardware::Return<void> getGlobalPQIndex(
            std::function<void(Result, const globalPQIndex_t&)>) = 0;
    virtual ::android::hardware::Return<Result> setGlobalPQStableStatus(int32_t) = 0;
    virtual ::android::hardware::Return<void> getGlobalPQStableStatus(
            getGlobalPQStableStatus_cb _hidl_cb) = 0;
};

inline constexpr std::size_t kVtableSlotIsRemote = 0;
inline constexpr std::size_t kVtableSlotDestructorComplete = 11;
inline constexpr std::size_t kVtableSlotDestructorDeleting = 12;
inline constexpr std::size_t kVtableSlotSetColorRegion = 13;
inline constexpr std::size_t kVtableSlotGetAshmem = 36;
inline constexpr std::size_t kVtableSlotGetGlobalPQSwitch = 47;
inline constexpr std::size_t kVtableSlotGetGlobalPQStrength = 49;
inline constexpr std::size_t kVtableSlotGetGlobalPQStrengthRange = 50;
inline constexpr std::size_t kVtableSlotGetGlobalPQStableStatus = 53;
inline constexpr std::size_t kVtableSlotCount = 54;

inline constexpr std::ptrdiff_t kVtableByteOffsetGetAshmem =
        static_cast<std::ptrdiff_t>(kVtableSlotGetAshmem * sizeof(void*));
inline constexpr std::ptrdiff_t kVtableByteOffsetGetGlobalPQSwitch =
        static_cast<std::ptrdiff_t>(kVtableSlotGetGlobalPQSwitch * sizeof(void*));
inline constexpr std::ptrdiff_t kVtableByteOffsetGetGlobalPQStrength =
        static_cast<std::ptrdiff_t>(kVtableSlotGetGlobalPQStrength * sizeof(void*));
inline constexpr std::ptrdiff_t kVtableByteOffsetGetGlobalPQStrengthRange =
        static_cast<std::ptrdiff_t>(kVtableSlotGetGlobalPQStrengthRange * sizeof(void*));
inline constexpr std::ptrdiff_t kVtableByteOffsetGetGlobalPQStableStatus =
        static_cast<std::ptrdiff_t>(kVtableSlotGetGlobalPQStableStatus * sizeof(void*));
inline constexpr std::ptrdiff_t kVtableByteOffsetVirtualBase =
        -3 * static_cast<std::ptrdiff_t>(sizeof(void*));

static_assert(kVtableByteOffsetGetAshmem == 0x120);
static_assert(kVtableByteOffsetGetGlobalPQSwitch == 0x178);
static_assert(kVtableByteOffsetGetGlobalPQStrength == 0x188);
static_assert(kVtableByteOffsetGetGlobalPQStrengthRange == 0x190);
static_assert(kVtableByteOffsetGetGlobalPQStableStatus == 0x1a8);
static_assert(kVtableByteOffsetVirtualBase == -0x18);

::android::sp<IPictureQuality> inProcessPqInstance();

}
