// SPDX-FileCopyrightText: 2026 The LineageOS Project
// SPDX-License-Identifier: BSD-3-Clause

#pragma once

#include <base/callback.h>

namespace base {

class DoNothing {
public:
    template <typename... Args>
    operator OnceCallback<void(Args...)>() const {
        return OnceCallback<void(Args...)>::Create([](Args...) {});
    }

    template <typename... Args>
    operator RepeatingCallback<void(Args...)>() const {
        return RepeatingCallback<void(Args...)>::Create([](Args...) {});
    }

    static OnceClosure Once() {
        return OnceClosure::Create([]() {});
    }

    static RepeatingClosure Repeatedly() {
        return RepeatingClosure::Create([]() {});
    }
};

}
