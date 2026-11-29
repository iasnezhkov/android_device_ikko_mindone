// SPDX-FileCopyrightText: 2026 The LineageOS Project
// SPDX-License-Identifier: BSD-3-Clause

#pragma once

namespace base {

struct Location {
    const char* file = nullptr;
    int line = 0;
};

}

#define FROM_HERE ::base::Location{__FILE__, __LINE__}
