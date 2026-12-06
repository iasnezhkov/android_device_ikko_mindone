/*
 * SPDX-FileCopyrightText: 2026 The LineageOS Project
 * SPDX-License-Identifier: Apache-2.0
 */

#pragma once

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <functional>
#include <mutex>
#include <thread>
#include <utility>
#include <vector>

namespace mindone::camera {

class CallWatchdog {
  public:
    using Clock = std::chrono::steady_clock;
    using Callback = std::function<void(const char*, int64_t)>;

    class Guard {
      public:
        Guard() = default;
        Guard(CallWatchdog* owner, uint64_t id) : mOwner(owner), mId(id) {}
        Guard(const Guard&) = delete;
        Guard& operator=(const Guard&) = delete;
        Guard(Guard&& other) noexcept : mOwner(other.mOwner), mId(other.mId) {
            other.mOwner = nullptr;
            other.mId = 0;
        }
        Guard& operator=(Guard&& other) noexcept {
            if (this != &other) {
                disarm();
                mOwner = other.mOwner;
                mId = other.mId;
                other.mOwner = nullptr;
                other.mId = 0;
            }
            return *this;
        }
        ~Guard() { disarm(); }
        void disarm() {
            if (mOwner != nullptr) {
                mOwner->disarm(mId);
                mOwner = nullptr;
                mId = 0;
            }
        }

      private:
        CallWatchdog* mOwner = nullptr;
        uint64_t mId = 0;
    };

    explicit CallWatchdog(Callback onTimeout)
        : mOnTimeout(std::move(onTimeout)), mWorker(&CallWatchdog::run, this) {}

    CallWatchdog(const CallWatchdog&) = delete;
    CallWatchdog& operator=(const CallWatchdog&) = delete;

    ~CallWatchdog() {
        {
            std::lock_guard<std::mutex> lock(mMutex);
            mStop = true;
        }
        mCv.notify_all();
        if (mWorker.joinable()) mWorker.join();
    }

    Guard arm(const char* op, std::chrono::milliseconds timeout) {
        if (timeout.count() <= 0) return {};
        const auto now = Clock::now();
        uint64_t id = 0;
        {
            std::lock_guard<std::mutex> lock(mMutex);
            id = ++mNextId;
            mEntries.push_back(Entry{id, op, now, now + timeout});
        }
        mCv.notify_all();
        return Guard(this, id);
    }

  private:
    struct Entry {
        uint64_t id;
        const char* op;
        Clock::time_point started;
        Clock::time_point deadline;
    };

    void disarm(uint64_t id) {
        {
            std::lock_guard<std::mutex> lock(mMutex);
            mEntries.erase(std::remove_if(mEntries.begin(), mEntries.end(),
                                          [id](const Entry& e) { return e.id == id; }),
                           mEntries.end());
        }
        mCv.notify_all();
    }

    void run() {
        std::unique_lock<std::mutex> lock(mMutex);
        while (!mStop) {
            if (mEntries.empty()) {
                mCv.wait(lock, [&] { return mStop || !mEntries.empty(); });
                continue;
            }
            auto earliest = std::min_element(
                    mEntries.begin(), mEntries.end(),
                    [](const Entry& a, const Entry& b) { return a.deadline < b.deadline; });
            const auto target = earliest->deadline;
            mCv.wait_until(lock, target);
            if (mStop) break;
            const auto now = Clock::now();
            std::vector<std::pair<const char*, int64_t>> expired;
            for (auto it = mEntries.begin(); it != mEntries.end();) {
                if (now >= it->deadline) {
                    const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
                                                 now - it->started)
                                                 .count();
                    expired.emplace_back(it->op, elapsed);
                    it = mEntries.erase(it);
                } else {
                    ++it;
                }
            }
            if (!expired.empty()) {
                lock.unlock();
                for (const auto& item : expired) {
                    if (mOnTimeout) mOnTimeout(item.first, item.second);
                }
                lock.lock();
            }
        }
    }

    Callback mOnTimeout;
    std::mutex mMutex;
    std::condition_variable mCv;
    std::vector<Entry> mEntries;
    uint64_t mNextId = 0;
    bool mStop = false;
    std::thread mWorker;
};

}
