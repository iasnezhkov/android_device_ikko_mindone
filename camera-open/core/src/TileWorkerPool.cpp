/*
 * SPDX-FileCopyrightText: 2026 The LineageOS Project
 * SPDX-License-Identifier: Apache-2.0
 */

#include "mindone/cam/TileWorkerPool.h"

#include <algorithm>

namespace mindone::cam {

namespace {

thread_local const TileWorkerPool* g_active_pool = nullptr;

struct ActivePoolGuard {
    const TileWorkerPool* prev = nullptr;
    explicit ActivePoolGuard(const TileWorkerPool* cur) : prev(g_active_pool) {
        g_active_pool = cur;
    }
    ~ActivePoolGuard() { g_active_pool = prev; }
};

}

uint32_t TileWorkerPool::resolveThreadCount(uint32_t requested_threads) {
    if (requested_threads > 0U) {
        return std::min(requested_threads, 64U);
    }
    uint32_t hw = std::thread::hardware_concurrency();
    return std::clamp(hw == 0U ? 4U : hw, 1U, 64U);
}

TileWorkerPool& TileWorkerPool::shared() {
    static TileWorkerPool instance(0U);
    return instance;
}

TileWorkerPool& TileWorkerPool::sharedBackground() {
    static TileWorkerPool instance(std::clamp(resolveThreadCount(0U), 1U, 4U));
    return instance;
}

TileWorkerPool::TileWorkerPool(uint32_t requested_threads)
    : thread_count_(resolveThreadCount(requested_threads)) {
    if (thread_count_ > 1U) {
        workers_.reserve(thread_count_ - 1U);
        for (uint32_t i = 1U; i < thread_count_; ++i) {
            workers_.emplace_back(&TileWorkerPool::workerLoop, this, i);
        }
    }
}

TileWorkerPool::~TileWorkerPool() {
    if (!workers_.empty()) {
        {
            std::lock_guard<std::mutex> lock(mu_);
            stop_ = true;
            ++generation_;
        }
        cv_work_.notify_all();
        for (auto& t : workers_) {
            if (t.joinable()) {
                t.join();
            }
        }
    }
}

void TileWorkerPool::drainTask(uint32_t worker_id) {
    ActivePoolGuard guard(this);
    const auto* fn = current_fn_;
    if (!fn) {
        return;
    }
    uint32_t end = task_end_;
    uint32_t tile = task_tile_;
    for (;;) {
        uint32_t start = next_index_.fetch_add(tile, std::memory_order_relaxed);
        if (start >= end) {
            break;
        }
        uint32_t stop = std::min(start + tile, end);
        (*fn)(start, stop, worker_id);
    }
}

void TileWorkerPool::workerLoop(uint32_t worker_id) {
    uint64_t seen_gen = 0;
    for (;;) {
        {
            std::unique_lock<std::mutex> lock(mu_);
            cv_work_.wait(lock, [&] { return stop_ || generation_ != seen_gen; });
            if (stop_) {
                return;
            }
            seen_gen = generation_;
        }
        drainTask(worker_id);
        {
            std::lock_guard<std::mutex> lock(mu_);
            if (active_workers_ > 0U) {
                --active_workers_;
            }
            if (active_workers_ == 0U) {
                cv_done_.notify_one();
            }
        }
    }
}

void TileWorkerPool::parallelFor(uint32_t begin, uint32_t end, uint32_t tile_size,
                                 const std::function<void(uint32_t, uint32_t, uint32_t)>& fn) {
    if (begin >= end || !fn) {
        return;
    }
    uint32_t tile = std::max(tile_size, 1U);
    uint32_t span = end - begin;
    if (thread_count_ <= 1U || workers_.empty() || span <= tile || g_active_pool == this) {
        fn(begin, end, 0U);
        return;
    }
    std::lock_guard<std::mutex> call_lock(call_mu_);
    {
        std::lock_guard<std::mutex> lock(mu_);
        task_begin_ = begin;
        task_end_ = end;
        task_tile_ = tile;
        next_index_.store(begin, std::memory_order_relaxed);
        current_fn_ = &fn;
        active_workers_ = static_cast<uint32_t>(workers_.size());
        ++generation_;
    }
    cv_work_.notify_all();
    drainTask(0U);
    {
        std::unique_lock<std::mutex> lock(mu_);
        cv_done_.wait(lock, [&] { return active_workers_ == 0U; });
        current_fn_ = nullptr;
    }
}

}
