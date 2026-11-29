// SPDX-FileCopyrightText: 2026 The LineageOS Project
// SPDX-License-Identifier: BSD-3-Clause

#pragma once

#include <base/memory/scoped_refptr.h>

#include <atomic>
#include <type_traits>

namespace base {

namespace subtle {
struct RefCountedBaseTag {};
}

template <typename T>
class RefCountedThreadSafe : public subtle::RefCountedBaseTag {
public:
    RefCountedThreadSafe(const RefCountedThreadSafe&) = delete;
    RefCountedThreadSafe& operator=(const RefCountedThreadSafe&) = delete;

    void AddRef() const { ref_count_.fetch_add(1, std::memory_order_relaxed); }

    void Release() const {
        if (ref_count_.fetch_sub(1, std::memory_order_acq_rel) == 1) {
            delete static_cast<const T*>(this);
        }
    }

protected:
    RefCountedThreadSafe() = default;
    ~RefCountedThreadSafe() = default;

private:
    mutable std::atomic<int> ref_count_{0};
};

}
