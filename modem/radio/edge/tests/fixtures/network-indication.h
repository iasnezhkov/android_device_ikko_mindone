/*
 * SPDX-License-Identifier: Apache-2.0
 * SPDX-FileCopyrightText: 2026 The LineageOS Project
 */

#pragma once
#include <android/binder_interface_utils.h>
#include <aidl/android/hardware/radio/RadioIndicationType.h>
#include <aidl/android/hardware/radio/network/SignalStrength.h>
namespace aidl::android::hardware::radio::network {
struct IRadioNetworkIndication : ::ndk::ICInterface {
    virtual ::ndk::ScopedAStatus networkStateChanged(::aidl::android::hardware::radio::RadioIndicationType) { return ::ndk::ScopedAStatus::ok(); }
    virtual ::ndk::ScopedAStatus currentSignalStrength(::aidl::android::hardware::radio::RadioIndicationType, const SignalStrength&) { return ::ndk::ScopedAStatus::ok(); }
};
}
