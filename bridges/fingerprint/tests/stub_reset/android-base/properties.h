/*
 * SPDX-FileCopyrightText: 2026 The LineageOS Project
 * SPDX-License-Identifier: Apache-2.0
 */
#pragma once
#include <string>
namespace android::base {
inline bool gFakeTeeHatVerifyProp = false;
inline bool GetBoolProperty(const std::string&, bool def) {
    return gFakeTeeHatVerifyProp || def;
}
}
