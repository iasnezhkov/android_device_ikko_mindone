// SPDX-FileCopyrightText: 2026 The LineageOS Project
// SPDX-License-Identifier: BSD-3-Clause

#pragma once

#include <base/numerics/safe_conversions.h>

#include <cstdlib>
#include <type_traits>

namespace base {

template <typename T>
class CheckedNumeric {
    static_assert(std::is_integral_v<T>);

public:
    constexpr CheckedNumeric() = default;

    template <typename Src, std::enable_if_t<std::is_integral_v<Src>, int> = 0>
    constexpr CheckedNumeric(Src value) : valid_(IsValueInRangeForNumericType<T>(value)) {
        if (valid_) {
            value_ = static_cast<T>(value);
        }
    }

    constexpr bool IsValid() const { return valid_; }

    constexpr T ValueOrDie() const {
        if (!valid_) {
            std::abort();
        }
        return value_;
    }

    template <typename Rhs>
    constexpr CheckedNumeric& operator*=(Rhs rhs) {
        if (!valid_ || !IsValueInRangeForNumericType<T>(rhs)) {
            valid_ = false;
            return *this;
        }
        T out = 0;
        if (__builtin_mul_overflow(value_, static_cast<T>(rhs), &out)) {
            valid_ = false;
            return *this;
        }
        value_ = out;
        return *this;
    }

    template <typename Rhs>
    constexpr CheckedNumeric& operator+=(Rhs rhs) {
        if (!valid_ || !IsValueInRangeForNumericType<T>(rhs)) {
            valid_ = false;
            return *this;
        }
        T out = 0;
        if (__builtin_add_overflow(value_, static_cast<T>(rhs), &out)) {
            valid_ = false;
            return *this;
        }
        value_ = out;
        return *this;
    }

    template <typename Rhs>
    constexpr CheckedNumeric& operator-=(Rhs rhs) {
        if (!valid_ || !IsValueInRangeForNumericType<T>(rhs)) {
            valid_ = false;
            return *this;
        }
        T out = 0;
        if (__builtin_sub_overflow(value_, static_cast<T>(rhs), &out)) {
            valid_ = false;
            return *this;
        }
        value_ = out;
        return *this;
    }

private:
    bool valid_ = true;
    T value_ = 0;
};

}
