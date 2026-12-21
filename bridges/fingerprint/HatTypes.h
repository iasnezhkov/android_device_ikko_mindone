/*
 * SPDX-FileCopyrightText: 2026 The LineageOS Project
 * SPDX-License-Identifier: Apache-2.0
 */
#ifndef MINDONE_HAT_TYPES_H_
#define MINDONE_HAT_TYPES_H_

#include <cstddef>

namespace mindone {

inline constexpr size_t kHwAuthTokenSize = 69u;

enum class HatValidationResult {
    kOk = 0,
    kInvalidStructure,
    kTeeRejected,
    kTeeUnavailable,
};

}

#endif
