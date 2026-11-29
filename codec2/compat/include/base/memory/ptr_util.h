// SPDX-FileCopyrightText: 2026 The LineageOS Project
// SPDX-License-Identifier: BSD-3-Clause

#pragma once

#include <memory>

namespace base {

template <typename T>
std::unique_ptr<T> WrapUnique(T* ptr) {
    return std::unique_ptr<T>(ptr);
}

}
