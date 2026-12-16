// SPDX-FileCopyrightText: 2026 The LineageOS Project
// SPDX-License-Identifier: BSD-3-Clause

#pragma once

#include <cstdint>

namespace android {
namespace hardware {
namespace graphics {
namespace common {
namespace V1_0 {

enum class BufferUsage : uint64_t {
    VIDEO_DECODER = 1ULL << 22,
};

}
}
}
}
}
