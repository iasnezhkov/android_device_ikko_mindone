// SPDX-FileCopyrightText: 2026 The LineageOS Project
// SPDX-License-Identifier: BSD-3-Clause

#pragma once

#include <base/logging.h>

#include <mutex>
#include <thread>

namespace base {

class SequenceChecker {
public:
    SequenceChecker() : bound_(true), thread_id_(std::this_thread::get_id()) {}

    SequenceChecker(const SequenceChecker& other) {
        std::lock_guard<std::mutex> lock(other.mutex_);
        bound_ = other.bound_;
        thread_id_ = other.thread_id_;
    }

    SequenceChecker& operator=(const SequenceChecker& other) {
        if (this != &other) {
            std::scoped_lock lock(mutex_, other.mutex_);
            bound_ = other.bound_;
            thread_id_ = other.thread_id_;
        }
        return *this;
    }

    SequenceChecker(SequenceChecker&& other) noexcept {
        std::lock_guard<std::mutex> lock(other.mutex_);
        bound_ = other.bound_;
        thread_id_ = other.thread_id_;
    }

    SequenceChecker& operator=(SequenceChecker&& other) noexcept {
        if (this != &other) {
            std::scoped_lock lock(mutex_, other.mutex_);
            bound_ = other.bound_;
            thread_id_ = other.thread_id_;
        }
        return *this;
    }

    bool CalledOnValidSequence() const {
        std::lock_guard<std::mutex> lock(mutex_);
        const std::thread::id now = std::this_thread::get_id();
        if (!bound_) {
            thread_id_ = now;
            bound_ = true;
            return true;
        }
        return thread_id_ == now;
    }

    void DetachFromSequence() {
        std::lock_guard<std::mutex> lock(mutex_);
        bound_ = false;
    }

private:
    mutable std::mutex mutex_;
    mutable bool bound_ = false;
    mutable std::thread::id thread_id_;
};

}

#define SEQUENCE_CHECKER(name) ::base::SequenceChecker name
#define DCHECK_CALLED_ON_VALID_SEQUENCE(name) DCHECK((name).CalledOnValidSequence())
#define DETACH_FROM_SEQUENCE(name) (name).DetachFromSequence()
