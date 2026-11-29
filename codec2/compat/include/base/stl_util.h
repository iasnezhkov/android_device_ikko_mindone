// SPDX-FileCopyrightText: 2026 The LineageOS Project
// SPDX-License-Identifier: BSD-3-Clause

#pragma once

#include <algorithm>
#include <cstddef>

#ifndef WARN_UNUSED_RESULT
#define WARN_UNUSED_RESULT __attribute__((warn_unused_result))
#endif

namespace base {

template <typename T, size_t N>
constexpr size_t size(const T (&)[N]) noexcept {
    return N;
}

template <typename C>
constexpr auto size(const C& c) -> decltype(c.size()) {
    return c.size();
}

}
