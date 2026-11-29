// SPDX-FileCopyrightText: 2026 The LineageOS Project
// SPDX-License-Identifier: BSD-3-Clause

#pragma once

#include <cstdlib>

#ifndef DCHECK
#define DCHECK(condition)       \
    do {                        \
        if (!(condition)) {     \
            std::abort();       \
        }                       \
    } while (0)
#endif

namespace logging {

inline void SetMinLogLevel(int) {}

}
