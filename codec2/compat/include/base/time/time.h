// SPDX-FileCopyrightText: 2026 The LineageOS Project
// SPDX-License-Identifier: BSD-3-Clause

#pragma once

#include <chrono>
#include <cstdint>

namespace base {

class Time {
public:
    static constexpr int64_t kMillisecondsPerSecond = 1000;
    static constexpr int64_t kMicrosecondsPerMillisecond = 1000;
    static constexpr int64_t kMicrosecondsPerSecond = 1000000;
};

class TimeDelta {
public:
    constexpr TimeDelta() = default;

    static constexpr TimeDelta FromMicroseconds(int64_t us) { return TimeDelta(us); }
    static constexpr TimeDelta FromMilliseconds(int64_t ms) {
        return TimeDelta(ms * Time::kMicrosecondsPerMillisecond);
    }
    static constexpr TimeDelta FromSeconds(int64_t s) {
        return TimeDelta(s * Time::kMicrosecondsPerSecond);
    }

    constexpr int64_t InMicroseconds() const { return us_; }
    constexpr int64_t InMilliseconds() const { return us_ / Time::kMicrosecondsPerMillisecond; }
    constexpr bool is_zero() const { return us_ == 0; }
    constexpr std::chrono::microseconds ToChrono() const { return std::chrono::microseconds(us_); }

    constexpr bool operator==(const TimeDelta& o) const { return us_ == o.us_; }
    constexpr bool operator!=(const TimeDelta& o) const { return us_ != o.us_; }
    constexpr bool operator<(const TimeDelta& o) const { return us_ < o.us_; }
    constexpr bool operator<=(const TimeDelta& o) const { return us_ <= o.us_; }
    constexpr bool operator>(const TimeDelta& o) const { return us_ > o.us_; }
    constexpr bool operator>=(const TimeDelta& o) const { return us_ >= o.us_; }

private:
    explicit constexpr TimeDelta(int64_t us) : us_(us) {}
    int64_t us_ = 0;
};

}
