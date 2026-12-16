// SPDX-FileCopyrightText: 2026 The LineageOS Project
// SPDX-License-Identifier: BSD-3-Clause

#pragma once

#include <climits>
#include <cstdint>
#include <functional>
#include <memory>

typedef int32_t c2_status_t;

enum : c2_status_t {
    C2_OK = 0,
    C2_BAD_VALUE = -22,
    C2_BAD_STATE = -38,
    C2_TIMED_OUT = -110,
    C2_BLOCKING = -11,
    C2_OMITTED = -95,
    C2_CORRUPTED = INT32_MIN,
};

struct C2MemoryUsage {
    enum : uint64_t {
        CPU_READ = 1ULL << 0,
        CPU_WRITE = 1ULL << 1,
        READ_PROTECTED = 1ULL << 2,
    };

    uint64_t expected = 0;
    explicit C2MemoryUsage(uint64_t usage = 0) : expected(usage) {}
};

struct C2Fence {
    bool isReady = true;
    std::function<c2_status_t(int64_t)> waitFn;

    bool ready() const { return isReady; }
    c2_status_t wait(int64_t timeoutNs) {
        if (waitFn) return waitFn(timeoutNs);
        return isReady ? C2_OK : C2_TIMED_OUT;
    }
};

struct C2Handle {
    int numFds = 1;
    int data[2] = {-1, -1};
};

class C2ConstGraphicBlock {};

class C2GraphicBlock {
public:
    explicit C2GraphicBlock(int fd = -1) { mHandle.data[0] = fd; }
    const C2Handle* handle() const { return &mHandle; }

private:
    C2Handle mHandle;
};

class C2BlockPool {
public:
    virtual ~C2BlockPool() = default;
    virtual c2_status_t fetchGraphicBlock(uint32_t width, uint32_t height, uint32_t format,
                                          C2MemoryUsage usage,
                                          std::shared_ptr<C2GraphicBlock>* block,
                                          C2Fence* fence) = 0;
    virtual c2_status_t fetchGraphicBlock(uint32_t width, uint32_t height, uint32_t format,
                                          C2MemoryUsage usage,
                                          std::shared_ptr<C2GraphicBlock>* block) {
        C2Fence fence;
        return fetchGraphicBlock(width, height, format, usage, block, &fence);
    }
};
