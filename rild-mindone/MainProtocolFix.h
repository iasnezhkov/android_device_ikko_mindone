/*
 * SPDX-FileCopyrightText: 2026 The LineageOS Project
 * SPDX-License-Identifier: Apache-2.0
 */

#pragma once

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include <functional>
#include <string>
#include <vector>

namespace mindone {

enum class AtStatus {
    kOk,
    kError,
    kTimeout,
    kIoError,
};

struct AtResponse {
    AtStatus status = AtStatus::kIoError;
    std::vector<std::string> lines;
};

enum class MainProtocolFixOutcome {
    kSkippedNonSingleSim,
    kQueryFailed,
    kAlreadySlot1,
    kFixedImmediate,
    kFixedPendingReboot,
    kWriteFailed,
};

struct MainProtocolFixReport {
    MainProtocolFixOutcome outcome = MainProtocolFixOutcome::kQueryFailed;
    int initial_mask = 0;
    int final_mask = 0;
};

inline std::string trimAsciiWhitespace(const std::string& input) {
    size_t start = 0;
    while (start < input.size() &&
           (input[start] == ' ' || input[start] == '\t' || input[start] == '\r' ||
            input[start] == '\n')) {
        ++start;
    }
    size_t end = input.size();
    while (end > start &&
           (input[end - 1] == ' ' || input[end - 1] == '\t' || input[end - 1] == '\r' ||
            input[end - 1] == '\n')) {
        --end;
    }
    return input.substr(start, end - start);
}

inline bool parseEs3gMask(const std::vector<std::string>& lines, int* mask_out) {
    if (mask_out == nullptr) {
        return false;
    }
    constexpr const char* kPrefix = "+ES3G:";
    constexpr size_t kPrefixLen = 6;
    for (const std::string& raw : lines) {
        const std::string line = trimAsciiWhitespace(raw);
        if (line.size() <= kPrefixLen || line.compare(0, kPrefixLen, kPrefix) != 0) {
            continue;
        }
        size_t pos = kPrefixLen;
        while (pos < line.size() && (line[pos] == ' ' || line[pos] == '\t')) {
            ++pos;
        }
        if (pos >= line.size() || line[pos] < '0' || line[pos] > '9') {
            continue;
        }
        int value = 0;
        bool overflow = false;
        while (pos < line.size() && line[pos] >= '0' && line[pos] <= '9') {
            if (value > 100000) {
                overflow = true;
                break;
            }
            value = value * 10 + (line[pos] - '0');
            ++pos;
        }
        if (overflow || value <= 0) {
            continue;
        }
        if (pos < line.size() && line[pos] != ',' && line[pos] != ' ' && line[pos] != '\t') {
            continue;
        }
        *mask_out = value;
        return true;
    }
    return false;
}

inline int64_t monotonicNowMs() {
    struct timespec ts = {};
    if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0) {
        return 0;
    }
    return static_cast<int64_t>(ts.tv_sec) * 1000 + ts.tv_nsec / 1000000;
}

inline bool isTerminalErrorLine(const std::string& line) {
    return line == "ERROR" || line == "NO CARRIER" ||
           line.compare(0, 10, "+CME ERROR") == 0 || line.compare(0, 10, "+CMS ERROR") == 0;
}

inline AtResponse sendAtOnFd(int fd, const char* command, int timeout_ms) {
    AtResponse response;
    if (fd < 0 || command == nullptr || timeout_ms <= 0) {
        response.status = AtStatus::kIoError;
        return response;
    }

    char drain[256];
    for (int i = 0; i < 32; ++i) {
        ssize_t n = read(fd, drain, sizeof(drain));
        if (n <= 0) {
            break;
        }
    }

    const int64_t deadline = monotonicNowMs() + timeout_ms;
    std::string wire(command);
    wire.push_back('\r');

    size_t written = 0;
    while (written < wire.size()) {
        const int64_t now = monotonicNowMs();
        if (now >= deadline) {
            response.status = AtStatus::kTimeout;
            return response;
        }
        ssize_t n = write(fd, wire.data() + written, wire.size() - written);
        if (n > 0) {
            written += static_cast<size_t>(n);
            continue;
        }
        if (n < 0 && errno == EINTR) {
            continue;
        }
        if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) {
            struct pollfd pfd = {};
            pfd.fd = fd;
            pfd.events = POLLOUT;
            const int wait_ms = static_cast<int>(deadline - now);
            int prc = poll(&pfd, 1, wait_ms > 0 ? wait_ms : 1);
            if (prc < 0 && errno == EINTR) {
                continue;
            }
            if (prc == 0) {
                response.status = AtStatus::kTimeout;
                return response;
            }
            if (prc < 0 || (pfd.revents & (POLLERR | POLLHUP | POLLNVAL)) != 0) {
                response.status = AtStatus::kIoError;
                return response;
            }
            continue;
        }
        response.status = AtStatus::kIoError;
        return response;
    }

    std::string current_line;
    constexpr size_t kMaxLineBytes = 512;
    constexpr size_t kMaxStoredLines = 64;
    char buf[256];

    for (;;) {
        const int64_t now = monotonicNowMs();
        if (now >= deadline) {
            response.status = AtStatus::kTimeout;
            return response;
        }
        struct pollfd pfd = {};
        pfd.fd = fd;
        pfd.events = POLLIN;
        const int wait_ms = static_cast<int>(deadline - now);
        int prc = poll(&pfd, 1, wait_ms > 0 ? wait_ms : 1);
        if (prc < 0) {
            if (errno == EINTR) {
                continue;
            }
            response.status = AtStatus::kIoError;
            return response;
        }
        if (prc == 0) {
            response.status = AtStatus::kTimeout;
            return response;
        }
        if ((pfd.revents & POLLIN) == 0) {
            response.status = AtStatus::kIoError;
            return response;
        }
        ssize_t n = read(fd, buf, sizeof(buf));
        if (n < 0) {
            if (errno == EINTR || errno == EAGAIN || errno == EWOULDBLOCK) {
                continue;
            }
            response.status = AtStatus::kIoError;
            return response;
        }
        if (n == 0) {
            response.status = AtStatus::kIoError;
            return response;
        }
        for (ssize_t i = 0; i < n; ++i) {
            const char ch = buf[i];
            if (ch == '\r' || ch == '\n') {
                if (!current_line.empty()) {
                    const std::string trimmed = trimAsciiWhitespace(current_line);
                    current_line.clear();
                    if (trimmed == "OK") {
                        response.status = AtStatus::kOk;
                        return response;
                    }
                    if (isTerminalErrorLine(trimmed)) {
                        response.status = AtStatus::kError;
                        return response;
                    }
                    if (!trimmed.empty() && response.lines.size() < kMaxStoredLines) {
                        response.lines.push_back(trimmed);
                    }
                }
            } else if (current_line.size() < kMaxLineBytes) {
                current_line.push_back(ch);
            }
        }
    }
}

struct MuxPtySnapshot {
    bool valid = false;
    dev_t dev = 0;
    ino_t ino = 0;
    int64_t ctime_sec = 0;
    int64_t ctime_nsec = 0;
    std::string link_target;
};

inline MuxPtySnapshot captureMuxPtySnapshot(const char* path) {
    MuxPtySnapshot snap;
    if (path == nullptr) {
        return snap;
    }
    struct stat st = {};
    if (lstat(path, &st) != 0) {
        return snap;
    }
    snap.valid = true;
    snap.dev = st.st_dev;
    snap.ino = st.st_ino;
#if defined(__APPLE__)
    snap.ctime_sec = static_cast<int64_t>(st.st_ctimespec.tv_sec);
    snap.ctime_nsec = static_cast<int64_t>(st.st_ctimespec.tv_nsec);
#else
    snap.ctime_sec = static_cast<int64_t>(st.st_ctim.tv_sec);
    snap.ctime_nsec = static_cast<int64_t>(st.st_ctim.tv_nsec);
#endif
    if (S_ISLNK(st.st_mode)) {
        char target[256] = {};
        ssize_t n = readlink(path, target, sizeof(target) - 1);
        if (n > 0) {
            snap.link_target.assign(target, static_cast<size_t>(n));
        }
    }
    return snap;
}

inline bool waitForMuxPtyRecreate(const char* path, const MuxPtySnapshot& before, int timeout_ms) {
    if (path == nullptr || !before.valid || timeout_ms <= 0) {
        return false;
    }
    bool saw_missing = false;
    const int64_t deadline = monotonicNowMs() + timeout_ms;
    while (monotonicNowMs() < deadline) {
        const MuxPtySnapshot current = captureMuxPtySnapshot(path);
        if (!current.valid) {
            saw_missing = true;
        } else if (saw_missing || current.dev != before.dev || current.ino != before.ino ||
                   current.ctime_sec != before.ctime_sec ||
                   current.ctime_nsec != before.ctime_nsec ||
                   current.link_target != before.link_target) {
            return true;
        }
        usleep(5000);
    }
    return false;
}

using AtSendFn = std::function<AtResponse(const char* command)>;
using SetSimSwitchFn = std::function<void(const char* value)>;

inline MainProtocolFixOutcome ensureSingleSimMainProtocol(bool single_sim, const AtSendFn& send_at,
                                                          const SetSimSwitchFn& set_simswitch,
                                                          MainProtocolFixReport* report_out = nullptr) {
    MainProtocolFixReport report;
    auto finish = [&](MainProtocolFixOutcome outcome) {
        report.outcome = outcome;
        if (report_out != nullptr) {
            *report_out = report;
        }
        return outcome;
    };

    if (!single_sim) {
        return finish(MainProtocolFixOutcome::kSkippedNonSingleSim);
    }

    const AtResponse query = send_at("AT+ES3G?");
    int initial_mask = 0;
    if (query.status != AtStatus::kOk || !parseEs3gMask(query.lines, &initial_mask)) {
        return finish(MainProtocolFixOutcome::kQueryFailed);
    }
    report.initial_mask = initial_mask;
    report.final_mask = initial_mask;
    if (initial_mask == 1) {
        if (set_simswitch) {
            set_simswitch("1");
        }
        return finish(MainProtocolFixOutcome::kAlreadySlot1);
    }

    auto isTransportFatal = [](AtStatus status) {
        return status == AtStatus::kIoError || status == AtStatus::kTimeout;
    };

    const AtResponse es3g_lte = send_at("AT+ES3G = 1,7");
    if (isTransportFatal(es3g_lte.status)) {
        if (set_simswitch) {
            set_simswitch("1");
        }
        return finish(MainProtocolFixOutcome::kFixedPendingReboot);
    }
    if (es3g_lte.status == AtStatus::kOk) {
        const AtResponse check1 = send_at("AT+ES3G?");
        if (isTransportFatal(check1.status)) {
            if (set_simswitch) {
                set_simswitch("1");
            }
            return finish(MainProtocolFixOutcome::kFixedPendingReboot);
        }
        int check1_mask = 0;
        if (check1.status == AtStatus::kOk && parseEs3gMask(check1.lines, &check1_mask)) {
            report.final_mask = check1_mask;
            if (check1_mask == 1) {
                if (set_simswitch) {
                    set_simswitch("1");
                }
                return finish(MainProtocolFixOutcome::kFixedImmediate);
            }
        }
        if (set_simswitch) {
            set_simswitch("1");
        }
        return finish(MainProtocolFixOutcome::kFixedPendingReboot);
    }

    bool any_write_ok = false;

    const AtResponse efun = send_at("AT+EFUN=0,3");
    if (isTransportFatal(efun.status)) {
        return finish(MainProtocolFixOutcome::kWriteFailed);
    }
    const AtResponse eboot = send_at("AT+EBOOT=1");
    if (isTransportFatal(eboot.status)) {
        return finish(MainProtocolFixOutcome::kWriteFailed);
    }
    const AtResponse esimmap = send_at("AT+ESIMMAP=1");
    if (isTransportFatal(esimmap.status)) {
        return finish(MainProtocolFixOutcome::kWriteFailed);
    }
    if (esimmap.status == AtStatus::kOk) {
        any_write_ok = true;
    }

    const AtResponse epsmap = send_at("AT+EPSMAP=1,7");
    if (isTransportFatal(epsmap.status)) {
        if (any_write_ok && set_simswitch) {
            set_simswitch("1");
        }
        return finish(any_write_ok ? MainProtocolFixOutcome::kFixedPendingReboot
                                   : MainProtocolFixOutcome::kWriteFailed);
    }
    if (epsmap.status == AtStatus::kOk) {
        any_write_ok = true;
    } else {
        const AtResponse retry_lte = send_at("AT+ES3G = 1,7");
        if (isTransportFatal(retry_lte.status)) {
            if (set_simswitch) {
                set_simswitch("1");
            }
            return finish(MainProtocolFixOutcome::kFixedPendingReboot);
        }
        if (retry_lte.status == AtStatus::kOk) {
            any_write_ok = true;
        } else {
            const AtResponse retry_3g = send_at("AT+ES3G = 1,3");
            if (isTransportFatal(retry_3g.status)) {
                if (set_simswitch) {
                    set_simswitch("1");
                }
                return finish(MainProtocolFixOutcome::kFixedPendingReboot);
            }
            if (retry_3g.status == AtStatus::kOk) {
                any_write_ok = true;
            }
        }
    }

    const AtResponse check2 = send_at("AT+ES3G?");
    int check2_mask = 0;
    if (check2.status == AtStatus::kOk && parseEs3gMask(check2.lines, &check2_mask)) {
        report.final_mask = check2_mask;
        if (check2_mask == 1) {
            if (set_simswitch) {
                set_simswitch("1");
            }
            return finish(MainProtocolFixOutcome::kFixedImmediate);
        }
    }

    if (any_write_ok) {
        if (set_simswitch) {
            set_simswitch("1");
        }
        return finish(MainProtocolFixOutcome::kFixedPendingReboot);
    }

    return finish(MainProtocolFixOutcome::kWriteFailed);
}

}
