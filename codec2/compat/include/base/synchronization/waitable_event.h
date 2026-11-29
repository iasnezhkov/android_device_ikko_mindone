// SPDX-FileCopyrightText: 2026 The LineageOS Project
// SPDX-License-Identifier: BSD-3-Clause

#pragma once

#include <condition_variable>
#include <mutex>

namespace base {

class WaitableEvent {
public:
    enum class ResetPolicy { MANUAL, AUTOMATIC };
    enum class InitialState { SIGNALED, NOT_SIGNALED };

    explicit WaitableEvent(ResetPolicy reset_policy = ResetPolicy::MANUAL,
                           InitialState initial_state = InitialState::NOT_SIGNALED)
        : manual_(reset_policy == ResetPolicy::MANUAL),
          signaled_(initial_state == InitialState::SIGNALED) {}

    WaitableEvent(const WaitableEvent&) = delete;
    WaitableEvent& operator=(const WaitableEvent&) = delete;

    void Signal() {
        {
            std::lock_guard<std::mutex> lock(mutex_);
            signaled_ = true;
        }
        if (manual_) {
            cv_.notify_all();
        } else {
            cv_.notify_one();
        }
    }

    void Reset() {
        std::lock_guard<std::mutex> lock(mutex_);
        signaled_ = false;
    }

    void Wait() {
        std::unique_lock<std::mutex> lock(mutex_);
        cv_.wait(lock, [this]() { return signaled_; });
        if (!manual_) {
            signaled_ = false;
        }
    }

    bool IsSignaled() {
        std::lock_guard<std::mutex> lock(mutex_);
        bool result = signaled_;
        if (result && !manual_) {
            signaled_ = false;
        }
        return result;
    }

private:
    bool manual_;
    std::mutex mutex_;
    std::condition_variable cv_;
    bool signaled_;
};

}
