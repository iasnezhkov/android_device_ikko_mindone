/*
 * SPDX-License-Identifier: Apache-2.0
 * SPDX-FileCopyrightText: 2026 The LineageOS Project
 */

#pragma once
#include <aidl/android/hardware/radio/modem/DeviceStateType.h>
#include <aidl/android/hardware/radio/modem/IRadioModemIndication.h>
#include <aidl/android/hardware/radio/modem/IRadioModemResponse.h>
#include <aidl/android/hardware/radio/modem/NvItem.h>
#include <aidl/android/hardware/radio/modem/NvWriteItem.h>
#include <aidl/android/hardware/radio/modem/RadioCapability.h>
#include <aidl/android/hardware/radio/modem/ResetNvType.h>
#include <memory>
#include <vector>
namespace aidl::android::hardware::radio::modem {
struct BnRadioModem : ::ndk::ICInterface {
    virtual ::ndk::ScopedAStatus enableModem(int32_t, bool) = 0;
    virtual ::ndk::ScopedAStatus getBasebandVersion(int32_t) = 0;
    virtual ::ndk::ScopedAStatus getDeviceIdentity(int32_t) = 0;
    virtual ::ndk::ScopedAStatus getHardwareConfig(int32_t) = 0;
    virtual ::ndk::ScopedAStatus getModemActivityInfo(int32_t) = 0;
    virtual ::ndk::ScopedAStatus getModemStackStatus(int32_t) = 0;
    virtual ::ndk::ScopedAStatus getRadioCapability(int32_t) = 0;
    virtual ::ndk::ScopedAStatus nvReadItem(int32_t, NvItem) = 0;
    virtual ::ndk::ScopedAStatus nvResetConfig(int32_t, ResetNvType) = 0;
    virtual ::ndk::ScopedAStatus nvWriteCdmaPrl(int32_t, const std::vector<uint8_t>&) = 0;
    virtual ::ndk::ScopedAStatus nvWriteItem(int32_t, const NvWriteItem&) = 0;
    virtual ::ndk::ScopedAStatus requestShutdown(int32_t) = 0;
    virtual ::ndk::ScopedAStatus responseAcknowledgement() = 0;
    virtual ::ndk::ScopedAStatus sendDeviceState(int32_t, DeviceStateType, bool) = 0;
    virtual ::ndk::ScopedAStatus setRadioCapability(int32_t, const RadioCapability&) = 0;
    virtual ::ndk::ScopedAStatus setRadioPower(int32_t, bool, bool, bool) = 0;
    virtual ::ndk::ScopedAStatus setResponseFunctions(const std::shared_ptr<IRadioModemResponse>&, const std::shared_ptr<IRadioModemIndication>&) = 0;
    virtual ::ndk::ScopedAStatus getImei(int32_t) = 0;
};
}
