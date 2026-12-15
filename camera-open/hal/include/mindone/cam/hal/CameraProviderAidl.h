/*
 * SPDX-FileCopyrightText: 2026 The LineageOS Project
 * SPDX-License-Identifier: Apache-2.0
 */

#pragma once

#include "CameraSessionCore.h"

#include <memory>
#include <string>

#if defined(__ANDROID__) && defined(MINDONE_AOSP_AIDL_BUILD)
#include <aidl/android/hardware/camera/provider/BnCameraProvider.h>
#endif

namespace mindone::cam::hal {

#if defined(__ANDROID__) && defined(MINDONE_AOSP_AIDL_BUILD)
std::shared_ptr<::aidl::android::hardware::camera::provider::ICameraProvider>
createOpenCameraProviderAidl(std::shared_ptr<CameraProviderCore> core);
#endif

}
