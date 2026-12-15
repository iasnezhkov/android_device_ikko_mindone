// SPDX-FileCopyrightText: 2026 The LineageOS Project
// SPDX-License-Identifier: Apache-2.0

#pragma once

#ifdef MINDONE_POWER_V2_0_HOST_ABI
#include "host_abi.h"
#else
#include <hidl/Status.h>
#include <utils/RefBase.h>
#include <utils/StrongPointer.h>
#endif

#include <cstddef>
#include <cstdint>
#include <string>

namespace vendor::mediatek::hardware::power::V2_0 {

struct IPower : virtual public ::android::RefBase {
    static ::android::sp<IPower> getService(const std::string& serviceName, bool getStub);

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

    virtual ~IPower();

    virtual ::android::hardware::Return<void> setInteractive(bool interactive) = 0;
    virtual ::android::hardware::Return<void> powerHint(int32_t hint, int32_t data) = 0;
    virtual ::android::hardware::Return<void> setFeature(int32_t feature, bool activate) = 0;
    virtual ::android::hardware::Return<void> getPlatformLowPowerStats() = 0;
    virtual ::android::hardware::Return<void> getSubsystemLowPowerStats() = 0;
    virtual ::android::hardware::Return<void> powerHintAsync(int32_t hint, int32_t data) = 0;
    virtual ::android::hardware::Return<void> powerHintAsync_1_2(int32_t hint, int32_t data) = 0;
    virtual ::android::hardware::Return<void> mtkPowerHint(int32_t hint, int32_t data) = 0;
    virtual ::android::hardware::Return<void> mtkCusPowerHint(int32_t hint, int32_t duration) = 0;
    virtual ::android::hardware::Return<void> notifyAppState() = 0;
    virtual ::android::hardware::Return<void> querySysInfo(int32_t cmd, int32_t data) = 0;
    virtual ::android::hardware::Return<void> scnReg() = 0;
    virtual ::android::hardware::Return<void> scnConfig(int32_t handle, int32_t cmd, int32_t param1,
                                                        int32_t param2, int32_t param3,
                                                        int32_t param4) = 0;
    virtual ::android::hardware::Return<void> scnUnreg(int32_t handle) = 0;
    virtual ::android::hardware::Return<void> scnEnable(int32_t handle, int32_t timeoutMs) = 0;
    virtual ::android::hardware::Return<void> scnDisable(int32_t handle) = 0;
    virtual ::android::hardware::Return<void> scnUltraCfg(int32_t handle, int32_t param1,
                                                          int32_t param2, int32_t param3,
                                                          int32_t param4, int32_t param5) = 0;
};

inline constexpr std::size_t kVtableSlotIsRemote = 0;
inline constexpr std::size_t kVtableSlotDestructorComplete = 11;
inline constexpr std::size_t kVtableSlotDestructorDeleting = 12;
inline constexpr std::size_t kVtableSlotScnUnreg = 26;
inline constexpr std::size_t kVtableSlotScnDisable = 28;
inline constexpr std::size_t kVtableSlotCount = 30;

inline constexpr std::ptrdiff_t kVtableByteOffsetScnUnreg =
        static_cast<std::ptrdiff_t>(kVtableSlotScnUnreg * sizeof(void*));
inline constexpr std::ptrdiff_t kVtableByteOffsetScnDisable =
        static_cast<std::ptrdiff_t>(kVtableSlotScnDisable * sizeof(void*));
inline constexpr std::ptrdiff_t kVtableByteOffsetVirtualBase =
        -3 * static_cast<std::ptrdiff_t>(sizeof(void*));

static_assert(kVtableByteOffsetScnUnreg == 0xd0, "scnUnreg must stay at vptr+0xd0");
static_assert(kVtableByteOffsetScnDisable == 0xe0, "scnDisable must stay at vptr+0xe0");
static_assert(kVtableByteOffsetVirtualBase == -0x18, "RefBase vbase offset must stay at vptr-0x18");

::android::sp<IPower> safeNoopInstance();

}
