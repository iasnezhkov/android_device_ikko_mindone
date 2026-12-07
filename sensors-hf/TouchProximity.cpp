/*
 * SPDX-FileCopyrightText: 2026 The LineageOS Project
 * SPDX-License-Identifier: Apache-2.0
 */

#include "TouchProximity.h"

#include <fcntl.h>
#include <unistd.h>

#include <cerrno>
#include <cstdlib>
#include <cstring>
#include <utility>

namespace mindone {
namespace sensors {

TouchProximity::TouchProximity()
    : enablePath_(kDefaultEnablePath), statePath_(kDefaultStatePath) {}

TouchProximity::TouchProximity(std::string enablePath, std::string statePath)
    : enablePath_(std::move(enablePath)), statePath_(std::move(statePath)) {}

bool TouchProximity::probe() const {
    return ::access(enablePath_.c_str(), R_OK | W_OK) == 0 &&
           ::access(statePath_.c_str(), R_OK) == 0;
}

bool TouchProximity::setEnabled(bool enabled) const {
    const int fd = ::open(enablePath_.c_str(), O_WRONLY | O_CLOEXEC);
    if (fd < 0) return false;
    const char payload[2] = {enabled ? '1' : '0', '\n'};
    ssize_t written = -1;
    do {
        written = ::write(fd, payload, sizeof(payload));
    } while (written < 0 && errno == EINTR);
    ::close(fd);
    return written == static_cast<ssize_t>(sizeof(payload));
}

int TouchProximity::openStateFd() const {
    const int fd = ::open(statePath_.c_str(), O_RDONLY | O_CLOEXEC);
    if (fd < 0) return -1;
    char discard[64];
    ssize_t n = -1;
    do {
        n = ::pread(fd, discard, sizeof(discard), 0);
    } while (n < 0 && errno == EINTR);
    return fd;
}

bool TouchProximity::readStateFd(int fd, Sample* out) const {
    if (fd < 0 || out == nullptr) return false;
    char buf[64];
    ssize_t n = -1;
    do {
        n = ::pread(fd, buf, sizeof(buf) - 1, 0);
    } while (n < 0 && errno == EINTR);
    if (n <= 0) return false;
    buf[n] = '\0';
    return parseState(buf, out);
}

bool TouchProximity::parseState(const char* text, Sample* out) {
    if (text == nullptr || out == nullptr) return false;
    char* end = nullptr;
    errno = 0;
    const unsigned long rawState = std::strtoul(text, &end, 10);
    if (errno != 0 || end == text || (rawState != 0UL && rawState != 1UL)) {
        return false;
    }
    int64_t tsNs = 0;
    while (*end == ' ' || *end == '\t') ++end;
    if (*end != '\0' && *end != '\n' && *end != '\r') {
        char* tsEnd = nullptr;
        errno = 0;
        const long long parsedTs = std::strtoll(end, &tsEnd, 10);
        if (errno != 0 || tsEnd == end || parsedTs < 0) {
            return false;
        }
        while (*tsEnd == ' ' || *tsEnd == '\t' || *tsEnd == '\n' || *tsEnd == '\r') ++tsEnd;
        if (*tsEnd != '\0') return false;
        tsNs = static_cast<int64_t>(parsedTs);
    }
    out->near = (rawState == 0UL);
    out->timestampNs = tsNs;
    return true;
}

}
}
