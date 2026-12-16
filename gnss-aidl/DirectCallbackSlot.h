/*
 * SPDX-FileCopyrightText: 2026 The LineageOS Project
 * SPDX-License-Identifier: Apache-2.0
 */

#pragma once

#include <aidl/android/hardware/gnss/IGnss.h>
#include <android/binder_ibinder.h>

#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <mutex>
#include <thread>
#include <utility>

namespace mindone::gnss {

inline thread_local size_t directCallbacksInFlight = 0;

inline ndk::ScopedAStatus directError(
        int32_t code = ::aidl::android::hardware::gnss::IGnss::ERROR_GENERIC) {
    return ndk::ScopedAStatus::fromServiceSpecificError(code);
}

inline ndk::ScopedAStatus directErrorMsg(
        const char* message,
        int32_t code = ::aidl::android::hardware::gnss::IGnss::ERROR_GENERIC) {
    return ndk::ScopedAStatus::fromServiceSpecificErrorWithMessage(code, message);
}

template <typename T>
class DirectCallbackSlot : public std::enable_shared_from_this<DirectCallbackSlot<T>> {
  public:
    explicit DirectCallbackSlot(std::shared_ptr<T> callback) : callback_(std::move(callback)) {}

    std::shared_ptr<T> get() {
        std::lock_guard lock(mutex_);
        if (!callback_) {
            return nullptr;
        }
        ++inFlight_;
        ++directCallbacksInFlight;
        auto ownerThread = std::this_thread::get_id();
        return std::shared_ptr<T>(callback_.get(),
                                  [target = callback_, slot = this->shared_from_this(),
                                   ownerThread](T*) {
                                      static_cast<void>(target);
                                      if (std::this_thread::get_id() == ownerThread &&
                                          directCallbacksInFlight > 0) {
                                          --directCallbacksInFlight;
                                      }
                                      std::lock_guard lock(slot->mutex_);
                                      --slot->inFlight_;
                                      slot->drained_.notify_all();
                                  });
    }

    void invalidate() {
        std::unique_lock lock(mutex_);
        callback_.reset();
        drained_.wait(lock, [this] { return inFlight_ == 0; });
    }

  private:
    std::mutex mutex_;
    std::condition_variable drained_;
    size_t inFlight_ = 0;
    std::shared_ptr<T> callback_;
};

template <typename Owner>
class DirectClientDeath {
  public:
    DirectClientDeath()
        : death_(AIBinder_DeathRecipient_new([](void* cookie) {
              if (auto owner = static_cast<std::weak_ptr<Owner>*>(cookie)->lock()) {
                  owner->onClientDied(cookie);
              }
          })) {
        AIBinder_DeathRecipient_setOnUnlinked(death_.get(), [](void* cookie) {
            delete static_cast<std::weak_ptr<Owner>*>(cookie);
        });
    }

    ~DirectClientDeath() { reset(); }

    template <typename T>
    bool attach(const std::shared_ptr<T>& callback, const std::shared_ptr<Owner>& owner) {
        reset();
        binder_ = callback->asBinder();
        auto* cookie = new std::weak_ptr<Owner>(owner);
        if (AIBinder_linkToDeath(binder_.get(), death_.get(), cookie) != STATUS_OK) {
            binder_ = ndk::SpAIBinder();
            return false;
        }
        cookie_ = cookie;
        return true;
    }

    bool matches(const void* cookie) const { return cookie != nullptr && cookie == cookie_; }

    void reset() {
        if (cookie_ != nullptr) {
            AIBinder_unlinkToDeath(binder_.get(), death_.get(), cookie_);
            cookie_ = nullptr;
        }
        binder_ = ndk::SpAIBinder();
    }

  private:
    ndk::SpAIBinder binder_;
    ndk::ScopedAIBinder_DeathRecipient death_;
    std::weak_ptr<Owner>* cookie_ = nullptr;
};

}
