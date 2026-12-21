/*
 * SPDX-FileCopyrightText: 2026 The LineageOS Project
 * SPDX-License-Identifier: Apache-2.0
 */

#pragma once

#include <android-base/unique_fd.h>

#include <atomic>
#include <functional>
#include <memory>
#include <mutex>
#include <set>
#include <string>
#include <thread>

namespace mindone::camera {

class FlipWatcher {
  public:
    struct Hooks {
        std::function<void(const std::set<std::string>& absent)> setAbsent;
        std::function<void(const std::string& name)> leave;
        std::function<bool(const std::string& name, bool present)> report;
    };

    static std::shared_ptr<FlipWatcher> create(const std::string& hallPath, Hooks hooks);
    static std::shared_ptr<FlipWatcher> createForTest(android::base::unique_fd fd, short pollEvents,
                                                      bool usePread, Hooks hooks);

    ~FlipWatcher();

    void attach();
    void stop();

  private:
    FlipWatcher(android::base::unique_fd hallFd, android::base::unique_fd stopReadFd,
                android::base::unique_fd stopWriteFd, short pollEvents, bool usePread, Hooks hooks);
    int readHallFd();
    void apply(int active);
    void run();

    const android::base::unique_fd mHallFd;
    const android::base::unique_fd mStopReadFd;
    const android::base::unique_fd mStopWriteFd;
    const short mPollEvents;
    const bool mUsePread;
    const Hooks mHooks;
    std::mutex mMutex;
    std::mutex mStopMutex;
    std::atomic<bool> mStopRequested{false};
    std::thread mWorker;
    int mActive = -1;
};

}
