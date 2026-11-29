// SPDX-FileCopyrightText: 2026 The LineageOS Project
// SPDX-License-Identifier: BSD-3-Clause

#pragma once

#include <unistd.h>

#include <utility>

namespace base {

class ScopedFD {
public:
    ScopedFD() = default;
    explicit ScopedFD(int fd) noexcept : fd_(fd) {}
    ScopedFD(const ScopedFD&) = delete;
    ScopedFD& operator=(const ScopedFD&) = delete;

    ScopedFD(ScopedFD&& other) noexcept : fd_(other.release()) {}
    ScopedFD& operator=(ScopedFD&& other) noexcept {
        if (this != &other) {
            reset(other.release());
        }
        return *this;
    }

    ~ScopedFD() { reset(); }

    int get() const noexcept { return fd_; }
    bool is_valid() const noexcept { return fd_ >= 0; }

    void reset(int fd = -1) noexcept {
        if (fd_ >= 0 && fd_ != fd) {
            ::close(fd_);
        }
        fd_ = fd;
    }

    int release() noexcept {
        int fd = fd_;
        fd_ = -1;
        return fd;
    }

    bool operator==(const ScopedFD& other) const noexcept { return fd_ == other.fd_; }
    bool operator!=(const ScopedFD& other) const noexcept { return fd_ != other.fd_; }

private:
    int fd_ = -1;
};

}
