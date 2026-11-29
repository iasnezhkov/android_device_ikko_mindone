// SPDX-FileCopyrightText: 2026 The LineageOS Project
// SPDX-License-Identifier: BSD-3-Clause

#pragma once

#include <cstdarg>
#include <cstdio>
#include <string>
#include <vector>

namespace base {

__attribute__((format(printf, 1, 2))) inline std::string StringPrintf(const char* fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    va_list ap_copy;
    va_copy(ap_copy, ap);
    char stack_buf[256];
    const int needed = std::vsnprintf(stack_buf, sizeof(stack_buf), fmt, ap);
    va_end(ap);
    if (needed < 0) {
        va_end(ap_copy);
        return {};
    }
    if (static_cast<size_t>(needed) < sizeof(stack_buf)) {
        va_end(ap_copy);
        return std::string(stack_buf, static_cast<size_t>(needed));
    }
    std::vector<char> heap_buf(static_cast<size_t>(needed) + 1);
    std::vsnprintf(heap_buf.data(), heap_buf.size(), fmt, ap_copy);
    va_end(ap_copy);
    return std::string(heap_buf.data(), static_cast<size_t>(needed));
}

}
