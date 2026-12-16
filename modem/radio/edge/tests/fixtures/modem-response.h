/*
 * SPDX-License-Identifier: Apache-2.0
 * SPDX-FileCopyrightText: 2026 The LineageOS Project
 */

#pragma once
#include <android/binder_interface_utils.h>
#include <aidl/android/hardware/radio/RadioResponseInfo.h>
#include <aidl/android/hardware/radio/modem/ActivityStatsInfo.h>
#include <aidl/android/hardware/radio/modem/HardwareConfig.h>
#include <aidl/android/hardware/radio/modem/ImeiInfo.h>
#include <aidl/android/hardware/radio/modem/RadioCapability.h>
#include <optional>
#include <string>
#include <vector>
namespace aidl::android::hardware::radio::modem {
struct IRadioModemResponse : ::ndk::ICInterface {
    virtual ::ndk::ScopedAStatus enableModemResponse(const ::aidl::android::hardware::radio::RadioResponseInfo&) { return ::ndk::ScopedAStatus::ok(); }
    virtual ::ndk::ScopedAStatus getBasebandVersionResponse(const ::aidl::android::hardware::radio::RadioResponseInfo&, const std::string&) { return ::ndk::ScopedAStatus::ok(); }
    virtual ::ndk::ScopedAStatus getDeviceIdentityResponse(const ::aidl::android::hardware::radio::RadioResponseInfo&, const std::string&, const std::string&, const std::string&, const std::string&) { return ::ndk::ScopedAStatus::ok(); }
    virtual ::ndk::ScopedAStatus getHardwareConfigResponse(const ::aidl::android::hardware::radio::RadioResponseInfo&, const std::vector<HardwareConfig>&) { return ::ndk::ScopedAStatus::ok(); }
    virtual ::ndk::ScopedAStatus getModemActivityInfoResponse(const ::aidl::android::hardware::radio::RadioResponseInfo&, const ActivityStatsInfo&) { return ::ndk::ScopedAStatus::ok(); }
    virtual ::ndk::ScopedAStatus getModemStackStatusResponse(const ::aidl::android::hardware::radio::RadioResponseInfo&, bool) { return ::ndk::ScopedAStatus::ok(); }
    virtual ::ndk::ScopedAStatus getRadioCapabilityResponse(const ::aidl::android::hardware::radio::RadioResponseInfo&, const RadioCapability&) { return ::ndk::ScopedAStatus::ok(); }
    virtual ::ndk::ScopedAStatus nvReadItemResponse(const ::aidl::android::hardware::radio::RadioResponseInfo&, const std::string&) { return ::ndk::ScopedAStatus::ok(); }
    virtual ::ndk::ScopedAStatus nvResetConfigResponse(const ::aidl::android::hardware::radio::RadioResponseInfo&) { return ::ndk::ScopedAStatus::ok(); }
    virtual ::ndk::ScopedAStatus nvWriteCdmaPrlResponse(const ::aidl::android::hardware::radio::RadioResponseInfo&) { return ::ndk::ScopedAStatus::ok(); }
    virtual ::ndk::ScopedAStatus nvWriteItemResponse(const ::aidl::android::hardware::radio::RadioResponseInfo&) { return ::ndk::ScopedAStatus::ok(); }
    virtual ::ndk::ScopedAStatus requestShutdownResponse(const ::aidl::android::hardware::radio::RadioResponseInfo&) { return ::ndk::ScopedAStatus::ok(); }
    virtual ::ndk::ScopedAStatus sendDeviceStateResponse(const ::aidl::android::hardware::radio::RadioResponseInfo&) { return ::ndk::ScopedAStatus::ok(); }
    virtual ::ndk::ScopedAStatus setRadioCapabilityResponse(const ::aidl::android::hardware::radio::RadioResponseInfo&, const RadioCapability&) { return ::ndk::ScopedAStatus::ok(); }
    virtual ::ndk::ScopedAStatus setRadioPowerResponse(const ::aidl::android::hardware::radio::RadioResponseInfo&) { return ::ndk::ScopedAStatus::ok(); }
    virtual ::ndk::ScopedAStatus getImeiResponse(const ::aidl::android::hardware::radio::RadioResponseInfo&, const std::optional<ImeiInfo>&) { return ::ndk::ScopedAStatus::ok(); }
};
}
