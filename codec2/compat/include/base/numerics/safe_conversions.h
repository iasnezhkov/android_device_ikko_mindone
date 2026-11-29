// SPDX-FileCopyrightText: 2026 The LineageOS Project
// SPDX-License-Identifier: BSD-3-Clause

#pragma once

#include <cstdlib>
#include <limits>
#include <type_traits>

namespace base {

template <typename Dst, typename Src>
constexpr bool IsValueInRangeForNumericType(Src value) {
    static_assert(std::is_integral_v<Dst> && std::is_integral_v<Src>);
    if constexpr (std::is_signed_v<Src> == std::is_signed_v<Dst>) {
        return value >= std::numeric_limits<Dst>::min() &&
               value <= std::numeric_limits<Dst>::max();
    } else if constexpr (std::is_signed_v<Src>) {
        if (value < 0) return false;
        using USrc = std::make_unsigned_t<Src>;
        return static_cast<USrc>(value) <= std::numeric_limits<Dst>::max();
    } else {
        using UDst = std::make_unsigned_t<Dst>;
        return value <= static_cast<UDst>(std::numeric_limits<Dst>::max());
    }
}

template <typename Dst, typename Src>
constexpr Dst checked_cast(Src value) {
    if (!IsValueInRangeForNumericType<Dst>(value)) {
        std::abort();
    }
    return static_cast<Dst>(value);
}

}
