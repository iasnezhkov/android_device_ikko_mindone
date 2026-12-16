// SPDX-FileCopyrightText: 2026 The LineageOS Project
// SPDX-License-Identifier: BSD-3-Clause

#pragma once

#include <cstdint>

namespace android {
namespace hardware {
namespace graphics {
namespace common {
namespace V1_1 {

enum class PixelFormat : int32_t {
    IMPLEMENTATION_DEFINED = 0x22,
    YCBCR_420_888 = 0x23,
    YCBCR_P010 = 0x36,
    YV12 = 0x32315659,
};

}
}
}
}
}
