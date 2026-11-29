// SPDX-FileCopyrightText: 2026 The LineageOS Project
// SPDX-License-Identifier: BSD-3-Clause

#pragma once

#include <base/callback_forward.h>

#include <cstddef>
#include <memory>
#include <utility>

namespace base {

template <typename R, typename... Args>
class RepeatingCallback<R(Args...)> {
public:
    struct Holder {
        virtual ~Holder() = default;
        virtual R Run(Args... args) const = 0;
    };

    template <typename Fn>
    struct HolderImpl final : Holder {
        explicit HolderImpl(Fn fn) : fn_(std::move(fn)) {}
        R Run(Args... args) const override { return fn_(std::forward<Args>(args)...); }
        mutable Fn fn_;
    };

    RepeatingCallback() = default;
    RepeatingCallback(std::nullptr_t) {}

    template <typename Fn>
    static RepeatingCallback Create(Fn&& fn) {
        RepeatingCallback cb;
        cb.holder_ = std::make_shared<HolderImpl<std::decay_t<Fn>>>(std::forward<Fn>(fn));
        return cb;
    }

    bool is_null() const noexcept { return !holder_; }
    explicit operator bool() const noexcept { return static_cast<bool>(holder_); }
    void Reset() noexcept { holder_.reset(); }

    RepeatingCallback& operator=(std::nullptr_t) noexcept {
        holder_.reset();
        return *this;
    }

    R Run(Args... args) const { return holder_->Run(std::forward<Args>(args)...); }

    bool operator==(std::nullptr_t) const noexcept { return !holder_; }
    bool operator!=(std::nullptr_t) const noexcept { return static_cast<bool>(holder_); }

private:
    template <typename>
    friend class OnceCallback;

    std::shared_ptr<Holder> holder_;
};

template <typename R, typename... Args>
class OnceCallback<R(Args...)> {
public:
    struct Holder {
        virtual ~Holder() = default;
        virtual R Run(Args... args) = 0;
    };

    template <typename Fn>
    struct HolderImpl final : Holder {
        explicit HolderImpl(Fn fn) : fn_(std::move(fn)) {}
        R Run(Args... args) override { return std::move(fn_)(std::forward<Args>(args)...); }
        Fn fn_;
    };

    OnceCallback() = default;
    OnceCallback(std::nullptr_t) {}
    OnceCallback(const OnceCallback&) = delete;
    OnceCallback& operator=(const OnceCallback&) = delete;
    OnceCallback(OnceCallback&&) noexcept = default;
    OnceCallback& operator=(OnceCallback&&) noexcept = default;

    OnceCallback(const RepeatingCallback<R(Args...)>& repeating) {
        if (repeating) {
            *this = Create([rep = repeating](Args... args) mutable -> R {
                return rep.Run(std::forward<Args>(args)...);
            });
        }
    }

    OnceCallback(RepeatingCallback<R(Args...)>&& repeating) {
        if (repeating) {
            *this = Create([rep = std::move(repeating)](Args... args) mutable -> R {
                return rep.Run(std::forward<Args>(args)...);
            });
        }
    }

    template <typename Fn>
    static OnceCallback Create(Fn&& fn) {
        OnceCallback cb;
        cb.holder_ = std::make_unique<HolderImpl<std::decay_t<Fn>>>(std::forward<Fn>(fn));
        return cb;
    }

    bool is_null() const noexcept { return !holder_; }
    explicit operator bool() const noexcept { return static_cast<bool>(holder_); }
    void Reset() noexcept { holder_.reset(); }

    OnceCallback& operator=(std::nullptr_t) noexcept {
        holder_.reset();
        return *this;
    }

    R Run(Args... args) && {
        auto h = std::move(holder_);
        return h->Run(std::forward<Args>(args)...);
    }

    R Run(Args... args) & {
        auto h = std::move(holder_);
        return h->Run(std::forward<Args>(args)...);
    }

    bool operator==(std::nullptr_t) const noexcept { return !holder_; }
    bool operator!=(std::nullptr_t) const noexcept { return static_cast<bool>(holder_); }

private:
    std::unique_ptr<Holder> holder_;
};

}
