/*
 * SPDX-FileCopyrightText: 2026 The LineageOS Project
 * SPDX-License-Identifier: Apache-2.0
 */

#define LOG_TAG "mindone.camera.aidl"

#include "FlipWatcher.h"

#include <android-base/strings.h>
#include <log/log.h>

#include <fcntl.h>
#include <poll.h>
#include <unistd.h>

#include <cerrno>
#include <cstring>
#include <utility>

namespace mindone::camera {
namespace {

const std::string kNames[] = {"device@1.1/internal/0", "device@1.1/internal/1"};

int parseHallValue(const char* buf, ssize_t len) {
    if (len <= 0) return -1;
    std::string raw(buf, static_cast<size_t>(len));
    size_t end = raw.size();
    while (end > 0) {
        while (end > 0 && (raw[end - 1] == '\n' || raw[end - 1] == '\r')) --end;
        if (end == 0) break;
        size_t start = end;
        while (start > 0 && raw[start - 1] != '\n' && raw[start - 1] != '\r') --start;
        std::string token = android::base::Trim(raw.substr(start, end - start));
        if (!token.empty()) {
            if (token == "1") return 0;
            if (token == "0") return 1;
            return -1;
        }
        end = start;
    }
    return -1;
}

}

std::shared_ptr<FlipWatcher> FlipWatcher::create(const std::string& hallPath, Hooks hooks) {
    android::base::unique_fd fd(open(hallPath.c_str(), O_RDONLY | O_CLOEXEC));
    if (fd.get() < 0) {
        ALOGE("Cannot open %s (%s), both camera IDs stay present", hallPath.c_str(),
              strerror(errno));
        return nullptr;
    }
    return createForTest(std::move(fd), POLLPRI | POLLERR, true, std::move(hooks));
}

std::shared_ptr<FlipWatcher> FlipWatcher::createForTest(android::base::unique_fd fd,
                                                        short pollEvents, bool usePread,
                                                        Hooks hooks) {
    if (fd.get() < 0) return nullptr;
    int stopFds[2] = {-1, -1};
    if (pipe2(stopFds, O_CLOEXEC | O_NONBLOCK) != 0) {
        ALOGE("Failed to create flip watcher stop pipe (%s)", strerror(errno));
        return nullptr;
    }
    std::shared_ptr<FlipWatcher> watcher(new FlipWatcher(
            std::move(fd), android::base::unique_fd(stopFds[0]),
            android::base::unique_fd(stopFds[1]), pollEvents, usePread, std::move(hooks)));
    const int active = watcher->readHallFd();
    if (active < 0) {
        ALOGE("No flip position on hall fd, both camera IDs stay present");
        return nullptr;
    }
    watcher->apply(active);
    watcher->mWorker = std::thread([raw = watcher.get()] { raw->run(); });
    return watcher;
}

FlipWatcher::FlipWatcher(android::base::unique_fd hallFd, android::base::unique_fd stopReadFd,
                         android::base::unique_fd stopWriteFd, short pollEvents, bool usePread,
                         Hooks hooks)
    : mHallFd(std::move(hallFd)),
      mStopReadFd(std::move(stopReadFd)),
      mStopWriteFd(std::move(stopWriteFd)),
      mPollEvents(pollEvents),
      mUsePread(usePread),
      mHooks(std::move(hooks)) {}

FlipWatcher::~FlipWatcher() {
    stop();
}

void FlipWatcher::stop() {
    std::lock_guard<std::mutex> slock(mStopMutex);
    bool expected = false;
    if (mStopRequested.compare_exchange_strong(expected, true, std::memory_order_acq_rel)) {
        if (mStopWriteFd.get() >= 0) {
            const uint8_t b = 1;
            (void)write(mStopWriteFd.get(), &b, 1);
        }
    }
    if (mWorker.joinable()) {
        mWorker.join();
    }
}

int FlipWatcher::readHallFd() {
    char buf[32] = {};
    ssize_t bytes = 0;
    do {
        bytes = mUsePread ? pread(mHallFd.get(), buf, sizeof(buf) - 1, 0)
                          : read(mHallFd.get(), buf, sizeof(buf) - 1);
    } while (bytes < 0 && errno == EINTR);
    if (bytes <= 0) return -1;
    return parseHallValue(buf, bytes);
}

void FlipWatcher::attach() {
    std::lock_guard<std::mutex> lock(mMutex);
    if (mActive >= 0) mHooks.report(kNames[1 - mActive], false);
}

void FlipWatcher::apply(int active) {
    std::lock_guard<std::mutex> lock(mMutex);
    if (active == mActive) return;
    if (active < 0) {
        if (mActive < 0) return;
        const std::string hidden = kNames[1 - mActive];
        mActive = -1;
        mHooks.setAbsent({});
        mHooks.report(hidden, true);
        ALOGW("Flip exclusivity stopped, %s is present again", hidden.c_str());
        return;
    }
    const std::string& going = kNames[1 - active];
    const std::string& coming = kNames[active];
    const bool comingAbsent = mActive == 1 - active;
    mHooks.setAbsent({going, coming});
    mHooks.leave(going);
    mHooks.report(going, false);
    mActive = active;
    mHooks.setAbsent({going});
    if (comingAbsent) mHooks.report(coming, true);
    ALOGI("Flip position: %s present, %s not present", coming.c_str(), going.c_str());
}

void FlipWatcher::run() {
    int lastErr = 0;
    for (;;) {
        struct pollfd fds[2] = {
                {mHallFd.get(), mPollEvents, 0},
                {mStopReadFd.get(), POLLIN, 0},
        };
        int pr = poll(fds, 2, -1);
        if (pr < 0) {
            if (errno == EINTR) continue;
            lastErr = errno;
            break;
        }
        if ((fds[1].revents & POLLIN) != 0 || mStopRequested.load(std::memory_order_acquire)) {
            return;
        }
        if ((fds[0].revents & POLLNVAL) != 0) {
            lastErr = EBADF;
            break;
        }
        if ((fds[0].revents & (mPollEvents | POLLHUP)) != 0) {
            errno = 0;
            const int active = readHallFd();
            if (active < 0) {
                if (mStopRequested.load(std::memory_order_acquire)) return;
                lastErr = errno ? errno : EINVAL;
                break;
            }
            apply(active);
        }
    }
    (void)lastErr;
    ALOGE("Lost hall sysfs watcher (%s), both camera IDs stay present", strerror(lastErr));
    apply(-1);
}

}
