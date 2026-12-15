// SPDX-FileCopyrightText: 2026 The LineageOS Project
// SPDX-License-Identifier: Apache-2.0

#pragma once

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <utility>

namespace android {

class RefBase {
  public:
    void incStrong(const void* id) const {
        mWeak += 1;
        mStrong += 1;
        if (mStrong == 1) const_cast<RefBase*>(this)->onFirstRef();
        (void)id;
    }

    void decStrong(const void* id) const {
        mStrong -= 1;
        if (mStrong == 0) {
            const_cast<RefBase*>(this)->onLastStrongRef(id);
            delete this;
            return;
        }
        mWeak -= 1;
    }

    int32_t getStrongCount() const { return mStrong; }

    virtual void onFirstRef() {}
    virtual void onLastStrongRef(const void*) {}
    virtual bool onIncStrongAttempted(uint32_t, const void*) { return true; }
    virtual void onLastWeakRef(const void*) {}

  protected:
    RefBase() = default;
    virtual ~RefBase() = default;

  private:
    mutable int32_t mStrong = 0;
    mutable int32_t mWeak = 0;
};

template <typename T>
class sp {
  public:
    sp() = default;
    sp(T* other) : mPtr(other) {
        if (mPtr != nullptr) mPtr->incStrong(this);
    }
    sp(const sp& other) : mPtr(other.mPtr) {
        if (mPtr != nullptr) mPtr->incStrong(this);
    }
    template <typename U>
    sp(const sp<U>& other) : mPtr(other.get()) {
        if (mPtr != nullptr) mPtr->incStrong(this);
    }
    sp& operator=(const sp& other) {
        T* oldPtr = mPtr;
        if (other.mPtr != nullptr) other.mPtr->incStrong(this);
        mPtr = other.mPtr;
        if (oldPtr != nullptr) oldPtr->decStrong(this);
        return *this;
    }
    ~sp() {
        if (mPtr != nullptr) mPtr->decStrong(this);
    }

    T* get() const { return mPtr; }
    T* operator->() const { return mPtr; }
    explicit operator bool() const { return mPtr != nullptr; }

    template <typename... Args>
    static sp<T> make(Args&&... args) {
        return sp<T>(new T(std::forward<Args>(args)...));
    }

  private:
    T* mPtr = nullptr;
};

namespace hardware {

struct Status {
    static Status ok() { return Status{0, 0, nullptr, {nullptr, nullptr}}; }
    static Status fromExceptionCode(int32_t exception) {
        return Status{exception, 0, nullptr, {nullptr, nullptr}};
    }
    bool isOk() const { return mException == 0; }
    int32_t exceptionCode() const { return mException; }

    int32_t mException;
    int32_t mErrorCode;
    void* mMessage;
    void* mReserved[2];
};

static_assert(sizeof(Status) == 0x20, "host Status must match the device hidl_base layout");

namespace details {

extern int gUncheckedErrorStatusAborts;

class return_status {
  public:
    return_status() = default;
    explicit return_status(Status status) : mStatus(status) {}
    return_status(return_status&& other) noexcept : mStatus(other.mStatus) {
        other.mCheckedStatus = true;
    }
    return_status& operator=(return_status&& other) noexcept {
        mStatus = other.mStatus;
        mCheckedStatus = false;
        other.mCheckedStatus = true;
        return *this;
    }
    return_status(const return_status&) = delete;
    return_status& operator=(const return_status&) = delete;

    bool isOk() const {
        mCheckedStatus = true;
        return mStatus.isOk();
    }

    ~return_status() {
        if (!mCheckedStatus) {
            mCheckedStatus = true;
            if (!mStatus.isOk()) {
                gUncheckedErrorStatusAborts += 1;
                std::fprintf(stderr,
                             "FATAL: Failed HIDL return status not checked (exception %d)\n",
                             mStatus.exceptionCode());
                std::abort();
            }
        }
    }

  private:
    Status mStatus = Status::ok();
    mutable bool mCheckedStatus = false;
};

static_assert(sizeof(return_status) == 0x28,
              "host return_status must match the device 0x28-byte layout");

}

template <typename T>
class Return : public details::return_status {
  public:
    Return(T value) : mValue(value) {}
    explicit Return(Status status) : details::return_status(status) {}
    T withDefault(T defaultValue) { return isOk() ? mValue : defaultValue; }

  private:
    T mValue = T();
};

template <>
class Return<void> : public details::return_status {
  public:
    Return() = default;
    explicit Return(Status status) : details::return_status(status) {}
};

inline Return<void> Void() {
    return Return<void>();
}

}
}
