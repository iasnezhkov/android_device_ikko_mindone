// SPDX-FileCopyrightText: 2026 The LineageOS Project
// SPDX-License-Identifier: Apache-2.0

#pragma once

namespace android::hardware {

template <typename T>
class Return {
public:
    Return(T value, bool ok = true) : value_(value), ok_(ok) {}
    static Return transportError() { return Return(T{}, false); }
    bool isOk() const { return ok_; }
    explicit operator T() const { return value_; }

private:
    T value_;
    bool ok_;
};

template <>
class Return<void> {
public:
    explicit Return(bool ok = true) : ok_(ok) {}
    static Return transportError() { return Return(false); }
    bool isOk() const { return ok_; }

private:
    bool ok_;
};

}
