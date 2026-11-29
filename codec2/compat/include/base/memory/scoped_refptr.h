// SPDX-FileCopyrightText: 2026 The LineageOS Project
// SPDX-License-Identifier: BSD-3-Clause

#pragma once

#include <base/logging.h>
#include <base/stl_util.h>

#include <cstddef>
#include <type_traits>
#include <utility>

template <typename T>
class scoped_refptr {
public:
    using element_type = T;

    constexpr scoped_refptr() noexcept = default;
    constexpr scoped_refptr(std::nullptr_t) noexcept {}

    scoped_refptr(T* p) : ptr_(p) {
        if (ptr_) ptr_->AddRef();
    }

    scoped_refptr(const scoped_refptr& r) : ptr_(r.ptr_) {
        if (ptr_) ptr_->AddRef();
    }

    template <typename U, std::enable_if_t<std::is_convertible_v<U*, T*>, int> = 0>
    scoped_refptr(const scoped_refptr<U>& r) : ptr_(r.get()) {
        if (ptr_) ptr_->AddRef();
    }

    scoped_refptr(scoped_refptr&& r) noexcept : ptr_(r.ptr_) { r.ptr_ = nullptr; }

    template <typename U, std::enable_if_t<std::is_convertible_v<U*, T*>, int> = 0>
    scoped_refptr(scoped_refptr<U>&& r) noexcept : ptr_(r.ptr_) {
        r.ptr_ = nullptr;
    }

    ~scoped_refptr() {
        if (ptr_) ptr_->Release();
    }

    scoped_refptr& operator=(std::nullptr_t) {
        reset();
        return *this;
    }

    scoped_refptr& operator=(T* p) {
        return *this = scoped_refptr(p);
    }

    scoped_refptr& operator=(const scoped_refptr& r) {
        return *this = scoped_refptr(r);
    }

    template <typename U, std::enable_if_t<std::is_convertible_v<U*, T*>, int> = 0>
    scoped_refptr& operator=(const scoped_refptr<U>& r) {
        return *this = scoped_refptr(r);
    }

    scoped_refptr& operator=(scoped_refptr&& r) noexcept {
        scoped_refptr(std::move(r)).swap(*this);
        return *this;
    }

    template <typename U, std::enable_if_t<std::is_convertible_v<U*, T*>, int> = 0>
    scoped_refptr& operator=(scoped_refptr<U>&& r) noexcept {
        scoped_refptr(std::move(r)).swap(*this);
        return *this;
    }

    void reset(T* p = nullptr) { scoped_refptr(p).swap(*this); }

    void swap(scoped_refptr& other) noexcept { std::swap(ptr_, other.ptr_); }

    T* get() const noexcept { return ptr_; }
    T& operator*() const noexcept { return *ptr_; }
    T* operator->() const noexcept { return ptr_; }
    explicit operator bool() const noexcept { return ptr_ != nullptr; }

    bool operator==(std::nullptr_t) const noexcept { return ptr_ == nullptr; }
    bool operator!=(std::nullptr_t) const noexcept { return ptr_ != nullptr; }

    template <typename U>
    bool operator==(const scoped_refptr<U>& rhs) const noexcept {
        return ptr_ == rhs.get();
    }

    template <typename U>
    bool operator!=(const scoped_refptr<U>& rhs) const noexcept {
        return ptr_ != rhs.get();
    }

private:
    template <typename U>
    friend class scoped_refptr;

    T* ptr_ = nullptr;
};

template <typename T>
bool operator==(std::nullptr_t, const scoped_refptr<T>& rhs) noexcept {
    return rhs.get() == nullptr;
}

template <typename T>
bool operator!=(std::nullptr_t, const scoped_refptr<T>& rhs) noexcept {
    return rhs.get() != nullptr;
}

namespace base {

using ::scoped_refptr;

template <typename T, typename... Args>
scoped_refptr<T> MakeRefCounted(Args&&... args) {
    return scoped_refptr<T>(new T(std::forward<Args>(args)...));
}

}
