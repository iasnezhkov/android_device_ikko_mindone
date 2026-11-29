// SPDX-FileCopyrightText: 2026 The LineageOS Project
// SPDX-License-Identifier: BSD-3-Clause

#pragma once

#include <base/single_thread_task_runner.h>
#include <base/threading/sequenced_task_runner_handle.h>

#include <pthread.h>

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <deque>
#include <mutex>
#include <queue>
#include <string>
#include <thread>
#include <utility>
#include <vector>

namespace base {

namespace internal {

class ThreadTaskRunner final : public SingleThreadTaskRunner {
public:
    using Clock = std::chrono::steady_clock;

    bool PostTask(const Location&, OnceClosure task) override {
        if (!task) return false;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            if (stopping_) return false;
            immediate_.push_back(std::move(task));
        }
        cv_.notify_one();
        return true;
    }

    bool PostDelayedTask(const Location&, OnceClosure task, TimeDelta delay) override {
        if (!task) return false;
        if (delay.InMicroseconds() <= 0) {
            return PostTask({}, std::move(task));
        }
        {
            std::lock_guard<std::mutex> lock(mutex_);
            if (stopping_) return false;
            delayed_.push(DelayedTask{Clock::now() + delay.ToChrono(), next_seq_++, std::move(task)});
        }
        cv_.notify_one();
        return true;
    }

    bool RunsTasksInCurrentSequence() const override {
        std::lock_guard<std::mutex> lock(mutex_);
        return thread_id_valid_ && thread_id_ == std::this_thread::get_id();
    }

    void SetThreadId(std::thread::id id) {
        std::lock_guard<std::mutex> lock(mutex_);
        thread_id_ = id;
        thread_id_valid_ = true;
    }

    void RequestStop() {
        {
            std::lock_guard<std::mutex> lock(mutex_);
            stopping_ = true;
        }
        cv_.notify_all();
    }

    void RunLoop() {
        SequencedTaskRunnerHandle::ScopedOverride handle(scoped_refptr<SequencedTaskRunner>(this));
        while (true) {
            OnceClosure task;
            {
                std::unique_lock<std::mutex> lock(mutex_);
                while (true) {
                    const auto now = Clock::now();
                    while (!delayed_.empty() && delayed_.top().when <= now) {
                        immediate_.push_back(std::move(const_cast<DelayedTask&>(delayed_.top()).task));
                        delayed_.pop();
                    }
                    if (!immediate_.empty()) {
                        task = std::move(immediate_.front());
                        immediate_.pop_front();
                        break;
                    }
                    if (stopping_) {
                        while (!delayed_.empty()) {
                            delayed_.pop();
                        }
                        return;
                    }
                    if (delayed_.empty()) {
                        cv_.wait(lock);
                    } else {
                        cv_.wait_until(lock, delayed_.top().when);
                    }
                }
            }
            if (task) {
                std::move(task).Run();
            }
        }
    }

protected:
    ~ThreadTaskRunner() override = default;

private:
    struct DelayedTask {
        Clock::time_point when;
        uint64_t seq;
        OnceClosure task;

        bool operator>(const DelayedTask& other) const {
            if (when != other.when) return when > other.when;
            return seq > other.seq;
        }
    };

    mutable std::mutex mutex_;
    std::condition_variable cv_;
    std::deque<OnceClosure> immediate_;
    std::priority_queue<DelayedTask, std::vector<DelayedTask>, std::greater<DelayedTask>> delayed_;
    std::thread::id thread_id_{};
    bool thread_id_valid_ = false;
    bool stopping_ = false;
    uint64_t next_seq_ = 0;
};

}

class Thread {
public:
    explicit Thread(std::string name) : name_(std::move(name)) {}
    Thread(const Thread&) = delete;
    Thread& operator=(const Thread&) = delete;

    ~Thread() { Stop(); }

    bool Start() {
        if (running_.load(std::memory_order_acquire)) {
            return true;
        }
        auto runner = MakeRefCounted<internal::ThreadTaskRunner>();
        std::mutex start_mutex;
        std::condition_variable start_cv;
        bool started = false;

        thread_ = std::thread([this, runner, &start_mutex, &start_cv, &started]() {
            if (!name_.empty()) {
                const std::string short_name = name_.substr(0, 15);
#if defined(__APPLE__)
                pthread_setname_np(short_name.c_str());
#else
                pthread_setname_np(pthread_self(), short_name.c_str());
#endif
            }
            runner->SetThreadId(std::this_thread::get_id());
            {
                std::lock_guard<std::mutex> lock(start_mutex);
                started = true;
            }
            start_cv.notify_one();
            runner->RunLoop();
        });

        {
            std::unique_lock<std::mutex> lock(start_mutex);
            start_cv.wait(lock, [&]() { return started; });
        }
        runner_ = std::move(runner);
        running_.store(true, std::memory_order_release);
        return true;
    }

    void Stop() {
        if (!running_.exchange(false, std::memory_order_acq_rel)) {
            return;
        }
        if (runner_) {
            runner_->RequestStop();
        }
        if (thread_.joinable()) {
            thread_.join();
        }
        runner_.reset();
    }

    bool IsRunning() const { return running_.load(std::memory_order_acquire); }

    scoped_refptr<SingleThreadTaskRunner> task_runner() const { return runner_; }

private:
    std::string name_;
    std::atomic<bool> running_{false};
    scoped_refptr<internal::ThreadTaskRunner> runner_;
    std::thread thread_;
};

}
