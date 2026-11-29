// SPDX-FileCopyrightText: 2026 The LineageOS Project
// SPDX-License-Identifier: BSD-3-Clause

#pragma once

#include <base/callback.h>
#include <base/location.h>
#include <base/logging.h>
#include <base/memory/ref_counted.h>
#include <base/memory/scoped_refptr.h>
#include <base/memory/weak_ptr.h>
#include <base/stl_util.h>

#include <tuple>
#include <type_traits>
#include <utility>

namespace base {

template <typename T>
struct UnretainedWrapper {
    T* ptr;
};

template <typename T>
UnretainedWrapper<T> Unretained(T* ptr) {
    return UnretainedWrapper<T>{ptr};
}

namespace internal {

template <typename T>
struct IsWeakPtr : std::false_type {};
template <typename T>
struct IsWeakPtr<WeakPtr<T>> : std::true_type {};

template <typename T>
struct IsUnretained : std::false_type {};
template <typename T>
struct IsUnretained<UnretainedWrapper<T>> : std::true_type {};

template <typename T>
struct IsScopedRefPtr : std::false_type {};
template <typename T>
struct IsScopedRefPtr<scoped_refptr<T>> : std::true_type {};

template <typename T>
auto StoreArg(T&& arg) {
    using D = std::decay_t<T>;
    if constexpr (std::is_pointer_v<D> &&
                  std::is_base_of_v<subtle::RefCountedBaseTag, std::remove_pointer_t<D>>) {
        return scoped_refptr<std::remove_pointer_t<D>>(arg);
    } else {
        return std::forward<T>(arg);
    }
}

template <typename T>
decltype(auto) UnwrapOnce(T& arg) {
    if constexpr (IsUnretained<std::decay_t<T>>::value) {
        return arg.ptr;
    } else {
        return std::move(arg);
    }
}

template <typename T>
decltype(auto) UnwrapRepeating(const T& arg) {
    if constexpr (IsUnretained<std::decay_t<T>>::value) {
        return arg.ptr;
    } else {
        return arg;
    }
}

template <size_t N, typename Tuple, typename Enable = void>
struct DropFirst;

template <typename... Args>
struct DropFirst<0, std::tuple<Args...>> {
    using type = std::tuple<Args...>;
};

template <size_t N, typename Head, typename... Tail>
struct DropFirst<N, std::tuple<Head, Tail...>, std::enable_if_t<(N > 0)>> {
    using type = typename DropFirst<N - 1, std::tuple<Tail...>>::type;
};

template <typename R, typename Tuple>
struct MakeOnceCallback;

template <typename R, typename... Args>
struct MakeOnceCallback<R, std::tuple<Args...>> {
    using type = OnceCallback<R(Args...)>;
};

template <typename R, typename Tuple>
struct MakeRepeatingCallback;

template <typename R, typename... Args>
struct MakeRepeatingCallback<R, std::tuple<Args...>> {
    using type = RepeatingCallback<R(Args...)>;
};

template <typename F, typename Enable = void>
struct CallableTraits;

template <typename R, typename... Args>
struct CallableTraits<R (*)(Args...)> {
    static constexpr bool is_member = false;
    using ReturnType = R;
    using ArgsTuple = std::tuple<Args...>;
};

template <typename R, typename... Args>
struct CallableTraits<R (&)(Args...)> : CallableTraits<R (*)(Args...)> {};

template <typename R, typename C, typename... Args>
struct CallableTraits<R (C::*)(Args...)> {
    static constexpr bool is_member = true;
    using ReturnType = R;
    using ArgsTuple = std::tuple<Args...>;
};

template <typename R, typename C, typename... Args>
struct CallableTraits<R (C::*)(Args...) const> {
    static constexpr bool is_member = true;
    using ReturnType = R;
    using ArgsTuple = std::tuple<Args...>;
};

template <typename R, typename... Args>
struct CallableTraits<OnceCallback<R(Args...)>> {
    static constexpr bool is_member = false;
    using ReturnType = R;
    using ArgsTuple = std::tuple<Args...>;
};

template <typename R, typename... Args>
struct CallableTraits<RepeatingCallback<R(Args...)>> {
    static constexpr bool is_member = false;
    using ReturnType = R;
    using ArgsTuple = std::tuple<Args...>;
};

template <typename F>
struct CallableTraits<F, std::void_t<decltype(&F::operator())>> {
    using OpTraits = CallableTraits<decltype(&F::operator())>;
    static constexpr bool is_member = false;
    using ReturnType = typename OpTraits::ReturnType;
    using ArgsTuple = typename OpTraits::ArgsTuple;
};

template <typename R, typename Method, typename Recv, typename... Bound>
auto MakeMemberOnce(Method method, Recv&& recv, Bound&&... bound) {
    using UnboundTuple = typename DropFirst<sizeof...(Bound), typename CallableTraits<Method>::ArgsTuple>::type;
    using CB = typename MakeOnceCallback<R, UnboundTuple>::type;
    auto stored_recv = StoreArg(std::forward<Recv>(recv));
    auto stored_args = std::make_tuple(StoreArg(std::forward<Bound>(bound))...);

    return [&]<typename... Unbound>(std::tuple<Unbound...>*) -> CB {
        return CB::Create([method, r = std::move(stored_recv),
                           b = std::move(stored_args)](Unbound... unbound) mutable -> R {
            using RecvT = std::decay_t<decltype(r)>;
            auto call = [&](auto* obj) -> R {
                return std::apply(
                        [&](auto&... ba) -> R {
                            return (obj->*method)(UnwrapOnce(ba)...,
                                                  std::forward<Unbound>(unbound)...);
                        },
                        b);
            };
            if constexpr (IsWeakPtr<RecvT>::value) {
                if (auto* obj = r.get()) {
                    return call(obj);
                }
                if constexpr (!std::is_void_v<R>) {
                    return R{};
                } else {
                    return;
                }
            } else if constexpr (IsUnretained<RecvT>::value) {
                return call(r.ptr);
            } else if constexpr (IsScopedRefPtr<RecvT>::value) {
                return call(r.get());
            } else {
                return call(r);
            }
        });
    }(static_cast<UnboundTuple*>(nullptr));
}

template <typename R, typename Method, typename Recv, typename... Bound>
auto MakeMemberRepeating(Method method, Recv&& recv, Bound&&... bound) {
    using UnboundTuple = typename DropFirst<sizeof...(Bound), typename CallableTraits<Method>::ArgsTuple>::type;
    using CB = typename MakeRepeatingCallback<R, UnboundTuple>::type;
    auto stored_recv = StoreArg(std::forward<Recv>(recv));
    auto stored_args = std::make_tuple(StoreArg(std::forward<Bound>(bound))...);

    return [&]<typename... Unbound>(std::tuple<Unbound...>*) -> CB {
        return CB::Create([method, r = std::move(stored_recv),
                           b = std::move(stored_args)](Unbound... unbound) -> R {
            using RecvT = std::decay_t<decltype(r)>;
            auto call = [&](auto* obj) -> R {
                return std::apply(
                        [&](const auto&... ba) -> R {
                            return (obj->*method)(UnwrapRepeating(ba)...,
                                                  std::forward<Unbound>(unbound)...);
                        },
                        b);
            };
            if constexpr (IsWeakPtr<RecvT>::value) {
                if (auto* obj = r.get()) {
                    return call(obj);
                }
                if constexpr (!std::is_void_v<R>) {
                    return R{};
                } else {
                    return;
                }
            } else if constexpr (IsUnretained<RecvT>::value) {
                return call(r.ptr);
            } else if constexpr (IsScopedRefPtr<RecvT>::value) {
                return call(r.get());
            } else {
                return call(r);
            }
        });
    }(static_cast<UnboundTuple*>(nullptr));
}

template <typename T>
struct IsOnceCallback : std::false_type {};
template <typename S>
struct IsOnceCallback<OnceCallback<S>> : std::true_type {};

template <typename T>
struct IsRepeatingCallback : std::false_type {};
template <typename S>
struct IsRepeatingCallback<RepeatingCallback<S>> : std::true_type {};

template <typename R, typename Fn, typename... Bound>
auto MakeFreeOnce(Fn&& fn, Bound&&... bound) {
    using D = std::decay_t<Fn>;
    using UnboundTuple = typename DropFirst<sizeof...(Bound), typename CallableTraits<D>::ArgsTuple>::type;
    using CB = typename MakeOnceCallback<R, UnboundTuple>::type;
    auto stored_args = std::make_tuple(StoreArg(std::forward<Bound>(bound))...);

    return [&]<typename... Unbound>(std::tuple<Unbound...>*) -> CB {
        return CB::Create([f = std::forward<Fn>(fn),
                           b = std::move(stored_args)](Unbound... unbound) mutable -> R {
            return std::apply(
                    [&](auto&... ba) -> R {
                        if constexpr (IsOnceCallback<D>::value) {
                            return std::move(f).Run(UnwrapOnce(ba)...,
                                                    std::forward<Unbound>(unbound)...);
                        } else if constexpr (IsRepeatingCallback<D>::value) {
                            return f.Run(UnwrapOnce(ba)..., std::forward<Unbound>(unbound)...);
                        } else {
                            return f(UnwrapOnce(ba)..., std::forward<Unbound>(unbound)...);
                        }
                    },
                    b);
        });
    }(static_cast<UnboundTuple*>(nullptr));
}

template <typename R, typename Fn, typename... Bound>
auto MakeFreeRepeating(Fn&& fn, Bound&&... bound) {
    using D = std::decay_t<Fn>;
    using UnboundTuple = typename DropFirst<sizeof...(Bound), typename CallableTraits<D>::ArgsTuple>::type;
    using CB = typename MakeRepeatingCallback<R, UnboundTuple>::type;
    auto stored_args = std::make_tuple(StoreArg(std::forward<Bound>(bound))...);

    return [&]<typename... Unbound>(std::tuple<Unbound...>*) -> CB {
        return CB::Create([f = std::forward<Fn>(fn),
                           b = std::move(stored_args)](Unbound... unbound) -> R {
            return std::apply(
                    [&](const auto&... ba) -> R {
                        if constexpr (IsRepeatingCallback<D>::value) {
                            return f.Run(UnwrapRepeating(ba)...,
                                         std::forward<Unbound>(unbound)...);
                        } else {
                            return f(UnwrapRepeating(ba)..., std::forward<Unbound>(unbound)...);
                        }
                    },
                    b);
        });
    }(static_cast<UnboundTuple*>(nullptr));
}

}

template <typename Fn, typename... Args>
auto BindOnce(Fn&& fn, Args&&... args) {
    using Traits = internal::CallableTraits<std::decay_t<Fn>>;
    if constexpr (Traits::is_member) {
        return internal::MakeMemberOnce<typename Traits::ReturnType>(
                std::forward<Fn>(fn), std::forward<Args>(args)...);
    } else {
        return internal::MakeFreeOnce<typename Traits::ReturnType>(
                std::forward<Fn>(fn), std::forward<Args>(args)...);
    }
}

template <typename Fn, typename... Args>
auto BindRepeating(Fn&& fn, Args&&... args) {
    using Traits = internal::CallableTraits<std::decay_t<Fn>>;
    if constexpr (Traits::is_member) {
        return internal::MakeMemberRepeating<typename Traits::ReturnType>(
                std::forward<Fn>(fn), std::forward<Args>(args)...);
    } else {
        return internal::MakeFreeRepeating<typename Traits::ReturnType>(
                std::forward<Fn>(fn), std::forward<Args>(args)...);
    }
}

template <typename Fn, typename... Args>
auto Bind(Fn&& fn, Args&&... args) {
    return BindRepeating(std::forward<Fn>(fn), std::forward<Args>(args)...);
}

}
