/*
 * SPDX-FileCopyrightText: 2026 The LineageOS Project
 * SPDX-License-Identifier: Apache-2.0
 */

#include "mindone/cam/hal/HallFlipMonitor.h"

#include <dirent.h>
#include <fcntl.h>
#include <poll.h>
#include <unistd.h>

#if defined(__linux__)
#include <linux/input.h>
#include <sys/ioctl.h>
static_assert(sizeof(struct input_event) == sizeof(mindone::cam::hal::EvdevEvent64),
              "Linux input_event size mismatch");
#endif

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

int openKeypadDevice(const std::string& input_dir) {
#if defined(__linux__)
    DIR* dir = ::opendir(input_dir.c_str());
    if (!dir) {
        return -1;
    }
    int found_fd = -1;
    while (dirent* entry = ::readdir(dir)) {
        if (std::strncmp(entry->d_name, "event", 5) != 0) {
            continue;
        }
        std::string path = input_dir + "/" + entry->d_name;
        int fd = ::open(path.c_str(), O_RDONLY | O_CLOEXEC);
        if (fd < 0) {
            continue;
        }
        char name[64] = {};
        if (::ioctl(fd, EVIOCGNAME(sizeof(name) - 1), name) >= 0 &&
            std::strcmp(name, HallFlipMonitor::kKeypadName) == 0) {
            found_fd = fd;
            break;
        }
        ::close(fd);
    }
    ::closedir(dir);
    return found_fd;
#else
    (void)input_dir;
    return -1;
#endif
}

}

int HallFlipMonitor::readHallActiveIndex(const std::string& hall_sysfs_path) {
    std::ifstream f(hall_sysfs_path);
    if (!f.is_open()) {
        return -1;
    }
    std::ostringstream oss;
    oss << f.rdbuf();
    std::string val = trimLine(oss.str());
    if (val == "1") return 0;
    if (val == "0") return 1;
    return -1;
}

std::unique_ptr<HallFlipMonitor> HallFlipMonitor::create(const std::string& hall_sysfs_path,
                                                         const std::string& input_dir,
                                                         FlipSensorArbiter* arbiter, Hooks hooks) {
    int fd = openKeypadDevice(input_dir);
    if (fd < 0) {
        return nullptr;
    }
    return createWithFd(fd, hall_sysfs_path, arbiter, std::move(hooks));
}

std::unique_ptr<HallFlipMonitor> HallFlipMonitor::createWithFd(int input_fd,
                                                               const std::string& hall_sysfs_path,
                                                               FlipSensorArbiter* arbiter,
                                                               Hooks hooks) {
    if (input_fd < 0) {
        return nullptr;
    }
    const int initial = readHallActiveIndex(hall_sysfs_path);
    if (initial < 0) {
        ::close(input_fd);
        return nullptr;
    }
    int stop_fds[2] = {-1, -1};
    if (::pipe(stop_fds) != 0) {
        ::close(input_fd);
        return nullptr;
    }
    (void)::fcntl(stop_fds[0], F_SETFD, FD_CLOEXEC);
    (void)::fcntl(stop_fds[1], F_SETFD, FD_CLOEXEC);

    std::unique_ptr<HallFlipMonitor> mon(new HallFlipMonitor(
        input_fd, stop_fds[0], stop_fds[1], hall_sysfs_path, arbiter, std::move(hooks)));
    mon->apply(initial);
    mon->running_.store(true, std::memory_order_release);
    mon->worker_ = std::thread(&HallFlipMonitor::run, mon.get());
    return mon;
}

HallFlipMonitor::HallFlipMonitor(int input_fd, int stop_read_fd, int stop_write_fd,
                                 std::string hall_sysfs_path, FlipSensorArbiter* arbiter,
                                 Hooks hooks)
    : input_fd_(input_fd),
      stop_read_fd_(stop_read_fd),
      stop_write_fd_(stop_write_fd),
      hall_sysfs_path_(std::move(hall_sysfs_path)),
      arbiter_(arbiter),
      hooks_(std::move(hooks)) {}

HallFlipMonitor::~HallFlipMonitor() {
    stop();
}

void HallFlipMonitor::attach() {
    int cur = -1;
    {
        std::lock_guard<std::mutex> lock(apply_mu_);
        cur = activeCameraIndex();
    }
    if (cur >= 0 && hooks_.on_presence_changed) {
        hooks_.on_presence_changed(kCamIds[1 - cur], false);
    }
}

void HallFlipMonitor::stop() {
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
    if (input_fd_ >= 0) {
        ::close(input_fd_);
        input_fd_ = -1;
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
    EvdevEvent64 events[16];
    for (;;) {
        struct pollfd fds[2];
        fds[0].fd = input_fd_;
        fds[0].events = POLLIN;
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
        if ((fds[0].revents & (POLLIN | POLLHUP | POLLERR)) != 0) {
            ssize_t bytes = 0;
            do {
                bytes = ::read(input_fd_, events, sizeof(events));
            } while (bytes < 0 && errno == EINTR);
            if (bytes <= 0 || (static_cast<size_t>(bytes) % sizeof(EvdevEvent64)) != 0U) {
                if (!stop_requested_.load(std::memory_order_acquire)) {
                    apply(-1);
                }
                break;
            }
            size_t count = static_cast<size_t>(bytes) / sizeof(EvdevEvent64);
            for (size_t i = 0; i < count; ++i) {
                if (events[i].type != kEvKey || events[i].value != 1) {
                    continue;
                }
                int keyed = -1;
                if (events[i].code == kKeyF2) {
                    keyed = 0;
                } else if (events[i].code == kKeyF3) {
                    keyed = 1;
                }
                if (keyed < 0) {
                    continue;
                }
                int hall = readHallActiveIndex(hall_sysfs_path_);
                apply(hall < 0 ? keyed : hall);
            }
        }
    }
    running_.store(false, std::memory_order_release);
}

}
