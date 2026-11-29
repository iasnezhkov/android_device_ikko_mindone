// SPDX-FileCopyrightText: 2026 The LineageOS Project
// SPDX-License-Identifier: BSD-3-Clause

#pragma once

#include <base/callback.h>

#include <utility>

namespace base {

class ScopedClosureRunner {
public:
    ScopedClosureRunner() = default;
    explicit ScopedClosureRunner(OnceClosure closure) : closure_(std::move(closure)) {}

    ScopedClosureRunner(const ScopedClosureRunner&) = delete;
    ScopedClosureRunner& operator=(const ScopedClosureRunner&) = delete;

    ScopedClosureRunner(ScopedClosureRunner&& other) noexcept
        : closure_(std::move(other.closure_)) {}

    ScopedClosureRunner& operator=(ScopedClosureRunner&& other) noexcept {
        if (this != &other) {
            RunAndReset();
            closure_ = std::move(other.closure_);
        }
        return *this;
    }

    ~ScopedClosureRunner() { RunAndReset(); }

    void RunAndReset() {
        if (closure_) {
            std::move(closure_).Run();
        }
    }

    void ReplaceClosure(OnceClosure closure) { closure_ = std::move(closure); }

    OnceClosure Release() { return std::move(closure_); }

private:
    OnceClosure closure_;
};

}
