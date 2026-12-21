/*
 * SPDX-FileCopyrightText: 2026 The LineageOS Project
 * SPDX-License-Identifier: Apache-2.0
 */

#include "mindone/cam/hal/HallFlipMonitor.h"

#include <fcntl.h>
#include <poll.h>
#include <unistd.h>

#include <cerrno>
#include <cstring>
#include <fstream>
#include <sstream>

namespace mindone::cam::hal {

namespace {

const std::string kCamIds[2] = {"0", "1"};

std::string trimLine(const std::string& s) {
    size_t a = 0;
    while (a < s.size() && (s[a] == ' ' || s[a] == '\t' || s[a] == '\r' || s[a] == '\n')) {
        ++a;
    }
    size_t b = s.size();
    while (b > a && (s[b - 1] == ' ' || s[b - 1] == '\t' || s[b - 1] == '\r' || s[b - 1] == '\n')) {
        --b;
    }
    return s.substr(a, b - a);
}

int parseHallValue(const std::string& raw) {
    size_t end = raw.size();
    while (end > 0) {
        while (end > 0 && (raw[end - 1] == '\n' || raw[end - 1] == '\r')) --end;
        if (end == 0) break;
        size_t start = end;
        while (start > 0 && raw[start - 1] != '\n' && raw[start - 1] != '\r') --start;
        std::string token = trimLine(raw.substr(start, end - start));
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

int HallFlipMonitor::readHallActiveIndex(const std::string& hall_sysfs_path) {
    std::ifstream f(hall_sysfs_path);
    if (!f.is_open()) {
        return -1;
    }
    std::ostringstream oss;
    oss << f.rdbuf();
    return parseHallValue(oss.str());
}

std::unique_ptr<HallFlipMonitor> HallFlipMonitor::create(const std::string& hall_sysfs_path,
                                                         FlipSensorArbiter* arbiter, Hooks hooks) {
    int fd = ::open(hall_sysfs_path.c_str(), O_RDONLY | O_CLOEXEC);
    if (fd < 0) {
        return nullptr;
    }
    int stop_fds[2] = {-1, -1};
    if (::pipe(stop_fds) != 0) {
        ::close(fd);
        return nullptr;
    }
    (void)::fcntl(stop_fds[0], F_SETFD, FD_CLOEXEC);
    (void)::fcntl(stop_fds[1], F_SETFD, FD_CLOEXEC);

    std::unique_ptr<HallFlipMonitor> mon(new HallFlipMonitor(
        fd, POLLPRI | POLLERR, true, stop_fds[0], stop_fds[1], hall_sysfs_path, arbiter,
        std::move(hooks)));
    bool eof = false;
    const int initial = mon->readWatchFd(&eof);
    if (initial < 0) {
        return nullptr;
    }
    mon->apply(initial);
    mon->running_.store(true, std::memory_order_release);
    mon->worker_ = std::thread(&HallFlipMonitor::run, mon.get());
    return mon;
}

std::unique_ptr<HallFlipMonitor> HallFlipMonitor::createWithFd(int notify_fd,
                                                               const std::string& hall_sysfs_path,
                                                               FlipSensorArbiter* arbiter,
                                                               Hooks hooks) {
    if (notify_fd < 0) {
        return nullptr;
    }
    const int initial = readHallActiveIndex(hall_sysfs_path);
    if (initial < 0) {
        ::close(notify_fd);
        return nullptr;
    }
    int stop_fds[2] = {-1, -1};
    if (::pipe(stop_fds) != 0) {
        ::close(notify_fd);
        return nullptr;
    }
    (void)::fcntl(stop_fds[0], F_SETFD, FD_CLOEXEC);
    (void)::fcntl(stop_fds[1], F_SETFD, FD_CLOEXEC);

    std::unique_ptr<HallFlipMonitor> mon(new HallFlipMonitor(
        notify_fd, POLLIN | POLLPRI | POLLERR, false, stop_fds[0], stop_fds[1], hall_sysfs_path,
        arbiter, std::move(hooks)));
    mon->apply(initial);
    mon->running_.store(true, std::memory_order_release);
    mon->worker_ = std::thread(&HallFlipMonitor::run, mon.get());
    return mon;
}

HallFlipMonitor::HallFlipMonitor(int watch_fd, short poll_events, bool use_pread, int stop_read_fd,
                                 int stop_write_fd, std::string hall_sysfs_path,
                                 FlipSensorArbiter* arbiter, Hooks hooks)
    : watch_fd_(watch_fd),
      poll_events_(poll_events),
      use_pread_(use_pread),
      stop_read_fd_(stop_read_fd),
      stop_write_fd_(stop_write_fd),
      hall_sysfs_path_(std::move(hall_sysfs_path)),
      arbiter_(arbiter),
      hooks_(std::move(hooks)) {}

HallFlipMonitor::~HallFlipMonitor() {
    stop();
}

void HallFlipMonitor::attach() {
    std::lock_guard<std::mutex> lock(apply_mu_);
    int cur = activeCameraIndex();
    if (cur >= 0 && hooks_.on_presence_changed) {
        hooks_.on_presence_changed(kCamIds[1 - cur], false);
    }
}

void HallFlipMonitor::stop() {
    std::lock_guard<std::mutex> slock(stop_mu_);
    bool expected = false;
    if (stop_requested_.compare_exchange_strong(expected, true, std::memory_order_acq_rel)) {
        if (stop_write_fd_ >= 0) {
            uint8_t byte = 1U;
            (void)::write(stop_write_fd_, &byte, 1U);
        }
    }
    if (worker_.joinable()) {
        worker_.join();
    }
    if (watch_fd_ >= 0) {
        ::close(watch_fd_);
        watch_fd_ = -1;
    }
    if (stop_read_fd_ >= 0) {
        ::close(stop_read_fd_);
        stop_read_fd_ = -1;
    }
    if (stop_write_fd_ >= 0) {
        ::close(stop_write_fd_);
        stop_write_fd_ = -1;
    }
    running_.store(false, std::memory_order_release);
}

int HallFlipMonitor::activeCameraIndex() const {
    std::lock_guard<std::mutex> lock(state_mu_);
    return active_;
}

std::string HallFlipMonitor::activeCameraId() const {
    int idx = activeCameraIndex();
    if (idx == 0 || idx == 1) {
        return kCamIds[idx];
    }
    return {};
}

int HallFlipMonitor::readWatchFd(bool* eof) {
    char buf[64] = {};
    ssize_t bytes = 0;
    do {
        bytes = use_pread_ ? ::pread(watch_fd_, buf, sizeof(buf) - 1U, 0)
                           : ::read(watch_fd_, buf, sizeof(buf) - 1U);
    } while (bytes < 0 && errno == EINTR);
    if (bytes <= 0) {
        if (eof) *eof = true;
        return -1;
    }
    if (eof) *eof = false;
    int parsed = parseHallValue(std::string(buf, static_cast<size_t>(bytes)));
    if (parsed >= 0) {
        return parsed;
    }
    return readHallActiveIndex(hall_sysfs_path_);
}

void HallFlipMonitor::apply(int active) {
    std::lock_guard<std::mutex> lock(apply_mu_);
    int prev = activeCameraIndex();
    if (active == prev) {
        return;
    }
    if (active < 0) {
        if (prev >= 0) {
            const std::string& hidden = kCamIds[1 - prev];
            {
                std::lock_guard<std::mutex> sl(state_mu_);
                active_ = -1;
            }
            if (arbiter_) {
                arbiter_->setAbsentCameras({});
            }
            if (hooks_.on_presence_changed) {
                hooks_.on_presence_changed(hidden, true);
            }
        }
        return;
    }

    const std::string& going = kCamIds[1 - active];
    const std::string& coming = kCamIds[active];
    const bool coming_was_absent = (prev == 1 - active);

    if (arbiter_) {
        arbiter_->setAbsentCameras({going, coming});
        arbiter_->forceRelease(going);
    }
    if (prev >= 0 && hooks_.on_camera_leaving) {
        hooks_.on_camera_leaving(going);
    }
    if (hooks_.on_presence_changed) {
        hooks_.on_presence_changed(going, false);
    }
    {
        std::lock_guard<std::mutex> sl(state_mu_);
        active_ = active;
    }
    if (arbiter_) {
        arbiter_->setAbsentCameras({going});
    }
    if (coming_was_absent && hooks_.on_presence_changed) {
        hooks_.on_presence_changed(coming, true);
    }
}

void HallFlipMonitor::run() {
    for (;;) {
        struct pollfd fds[2];
        fds[0].fd = watch_fd_;
        fds[0].events = poll_events_;
        fds[0].revents = 0;
        fds[1].fd = stop_read_fd_;
        fds[1].events = POLLIN;
        fds[1].revents = 0;

        int pr = ::poll(fds, 2, -1);
        if (pr < 0) {
            if (errno == EINTR) {
                continue;
            }
            break;
        }
        if ((fds[1].revents & POLLIN) != 0 || stop_requested_.load(std::memory_order_acquire)) {
            break;
        }
        if ((fds[0].revents & POLLNVAL) != 0) {
            if (!stop_requested_.load(std::memory_order_acquire)) {
                apply(-1);
            }
            break;
        }
        if ((fds[0].revents & (poll_events_ | POLLHUP)) != 0) {
            bool eof = false;
            int active = readWatchFd(&eof);
            if (eof) {
                if (!stop_requested_.load(std::memory_order_acquire)) {
                    apply(-1);
                }
                break;
            }
            if (active >= 0) {
                apply(active);
            }
        }
    }
    running_.store(false, std::memory_order_release);
}

}
