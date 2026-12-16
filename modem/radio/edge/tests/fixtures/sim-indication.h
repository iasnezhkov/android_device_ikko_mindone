/*
 * SPDX-License-Identifier: Apache-2.0
 * SPDX-FileCopyrightText: 2026 The LineageOS Project
 */

#pragma once
#include <android/binder_interface_utils.h>
#include <aidl/android/hardware/radio/RadioIndicationType.h>
namespace aidl::android::hardware::radio::sim {
struct IRadioSimIndication : ::ndk::ICInterface {
    virtual ::ndk::ScopedAStatus simStatusChanged(::aidl::android::hardware::radio::RadioIndicationType) { return ::ndk::ScopedAStatus::ok(); }
};
}
