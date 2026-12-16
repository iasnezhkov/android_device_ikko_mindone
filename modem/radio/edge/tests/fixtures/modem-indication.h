/*
 * SPDX-License-Identifier: Apache-2.0
 * SPDX-FileCopyrightText: 2026 The LineageOS Project
 */

#pragma once
#include <android/binder_interface_utils.h>
#include <aidl/android/hardware/radio/RadioIndicationType.h>
#include <aidl/android/hardware/radio/modem/RadioState.h>
#include <string>
namespace aidl::android::hardware::radio::modem {
struct IRadioModemIndication : ::ndk::ICInterface {
    virtual ::ndk::ScopedAStatus rilConnected(::aidl::android::hardware::radio::RadioIndicationType) { return ::ndk::ScopedAStatus::ok(); }
    virtual ::ndk::ScopedAStatus radioStateChanged(::aidl::android::hardware::radio::RadioIndicationType, RadioState) { return ::ndk::ScopedAStatus::ok(); }
    virtual ::ndk::ScopedAStatus modemReset(::aidl::android::hardware::radio::RadioIndicationType, const std::string&) { return ::ndk::ScopedAStatus::ok(); }
};
}
