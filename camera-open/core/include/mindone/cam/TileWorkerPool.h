/*
 * SPDX-FileCopyrightText: 2026 The LineageOS Project
 * SPDX-License-Identifier: Apache-2.0
 */

#pragma once

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <functional>
#include <mutex>
#include <thread>
#include <vector>

namespace mindone::cam {

class TileWorkerPool {
  public:
    explicit TileWorkerPool(uint32_t requested_threads = 0);
    ~TileWorkerPool();

    TileWorkerPool(const TileWorkerPool&) = delete;
    TileWorkerPool& operator=(const TileWorkerPool&) = delete;

    uint32_t threadCount() const { return thread_count_; }

    void parallelFor(uint32_t begin, uint32_t end, uint32_t tile_size,
                     const std::function<void(uint32_t, uint32_t, uint32_t)>& fn);

    static uint32_t resolveThreadCount(uint32_t requested_threads);
    static TileWorkerPool& shared();
    static TileWorkerPool& sharedBackground();

  private:
    void workerLoop(uint32_t worker_id);
    void drainTask(uint32_t worker_id);

    uint32_t thread_count_ = 1;
    std::vector<std::thread> workers_;
    std::mutex call_mu_;
    std::mutex mu_;
    std::condition_variable cv_work_;
    std::condition_variable cv_done_;
    bool stop_ = false;
    uint64_t generation_ = 0;
    uint32_t active_workers_ = 0;

    uint32_t task_begin_ = 0;
    uint32_t task_end_ = 0;
    uint32_t task_tile_ = 1;
    std::atomic<uint32_t> next_index_{0};
    const std::function<void(uint32_t, uint32_t, uint32_t)>* current_fn_ = nullptr;
};

}
