// SPDX-FileCopyrightText: 2026 The LineageOS Project
// SPDX-License-Identifier: BSD-3-Clause

#pragma once

#include <atomic>
#include <cstddef>
#include <memory>
#include <type_traits>
#include <utility>

namespace base {

template <typename T>
class WeakPtrFactory;

template <typename T>
class WeakPtr {
public:
    WeakPtr() = default;
    WeakPtr(std::nullptr_t) {}

    template <typename U, std::enable_if_t<std::is_convertible_v<U*, T*>, int> = 0>
    WeakPtr(const WeakPtr<U>& other) : ptr_(other.ptr_), alive_(other.alive_) {}

    template <typename U, std::enable_if_t<std::is_convertible_v<U*, T*>, int> = 0>
    WeakPtr(WeakPtr<U>&& other) noexcept : ptr_(other.ptr_), alive_(std::move(other.alive_)) {
        other.ptr_ = nullptr;
    }

    T* get() const {
        if (!alive_ || !alive_->load(std::memory_order_acquire)) {
            return nullptr;
        }
        return ptr_;
    }

    explicit operator bool() const { return get() != nullptr; }
    T* operator->() const { return get(); }
    T& operator*() const { return *get(); }

    void reset() {
        ptr_ = nullptr;
        alive_.reset();
    }

private:
    template <typename U>
    friend class WeakPtr;
    friend class WeakPtrFactory<T>;

    WeakPtr(T* ptr, std::shared_ptr<std::atomic<bool>> alive)
        : ptr_(ptr), alive_(std::move(alive)) {}

    T* ptr_ = nullptr;
    std::shared_ptr<std::atomic<bool>> alive_;
};

template <typename T>
class WeakPtrFactory {
public:
    explicit WeakPtrFactory(T* ptr)
        : ptr_(ptr), alive_(std::make_shared<std::atomic<bool>>(true)) {}

    WeakPtrFactory(const WeakPtrFactory&) = delete;
    WeakPtrFactory& operator=(const WeakPtrFactory&) = delete;

    ~WeakPtrFactory() { InvalidateWeakPtrs(); }

    WeakPtr<T> GetWeakPtr() { return WeakPtr<T>(ptr_, alive_); }

    void InvalidateWeakPtrs() {
        if (alive_) {
            alive_->store(false, std::memory_order_release);
        }
        alive_ = std::make_shared<std::atomic<bool>>(true);
    }

    bool HasWeakPtrs() const { return alive_ && alive_.use_count() > 1; }

private:
    T* ptr_;
    std::shared_ptr<std::atomic<bool>> alive_;
};

}
