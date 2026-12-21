// SPDX-FileCopyrightText: 2026 The LineageOS Project
// SPDX-License-Identifier: Apache-2.0

#pragma once

#include "../../mtkpower/compat_v2_0/tests/host_abi.h"

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace android::hardware {

class hidl_memory {
  public:
    hidl_memory() = default;
    hidl_memory(const char* name, void* backing, size_t size)
        : mName(name != nullptr ? name : ""), mBacking(backing), mSize(size) {}

    const std::string& name() const { return mName; }
    void* backing() const { return mBacking; }
    size_t size() const { return mSize; }

  private:
    std::string mName;
    void* mBacking = nullptr;
    size_t mSize = 0;
};

}
