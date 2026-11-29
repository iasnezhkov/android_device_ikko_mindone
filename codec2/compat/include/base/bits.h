// SPDX-FileCopyrightText: 2026 The LineageOS Project
// SPDX-License-Identifier: BSD-3-Clause

#pragma once

#include <base/stl_util.h>

#include <cstddef>
#include <type_traits>

namespace base {
namespace bits {

template <typename T>
constexpr T Align(T size, size_t alignment) {
    using Unsigned = std::make_unsigned_t<T>;
    const Unsigned mask = static_cast<Unsigned>(alignment - 1);
    return static_cast<T>((static_cast<Unsigned>(size) + mask) & ~mask);
}

}
}
