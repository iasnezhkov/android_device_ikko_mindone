/*
 * SPDX-FileCopyrightText: 2026 The LineageOS Project
 * SPDX-License-Identifier: Apache-2.0
 */

#pragma once

#include <aidl/android/hardware/gnss/IGnssConfiguration.h>
#include <aidl/android/hardware/gnss/IGnssDebug.h>
#include <android/binder_auto_utils.h>

#include "Backend.h"

namespace mindone::gnss {

namespace A = ::aidl::android::hardware::gnss;

template <typename T>
ndk::ScopedAStatus makeExtension(const ::android::sp<::android::hardware::gnss::V2_1::IGnss>&,
                                 std::shared_ptr<T>* result, bool nullable) {
    result->reset();
    return nullable ? ndk::ScopedAStatus::ok()
                    : ndk::ScopedAStatus::fromExceptionCode(EX_UNSUPPORTED_OPERATION);
}

template <>
ndk::ScopedAStatus makeExtension(const ::android::sp<::android::hardware::gnss::V2_1::IGnss>&,
                                 std::shared_ptr<A::IGnssConfiguration>* result, bool);

template <>
ndk::ScopedAStatus makeExtension(const ::android::sp<::android::hardware::gnss::V2_1::IGnss>&,
                                 std::shared_ptr<A::IGnssDebug>* result, bool);

}
