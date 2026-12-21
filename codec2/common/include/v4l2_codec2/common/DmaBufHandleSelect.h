// SPDX-FileCopyrightText: 2026 The LineageOS Project
// SPDX-License-Identifier: BSD-3-Clause

#ifndef ANDROID_V4L2_CODEC2_COMMON_DMABUF_HANDLE_SELECT_H
#define ANDROID_V4L2_CODEC2_COMMON_DMABUF_HANDLE_SELECT_H

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <functional>
#include <limits>
#include <sys/stat.h>
#include <unistd.h>

namespace android {

struct DmaBufSelection {
    int fd = -1;
    struct stat info = {};
};

inline bool isDmaBufFdProc(int fd) {
    if (fd < 0) {
        return false;
    }
    char path[32];
    char link[64];
    snprintf(path, sizeof(path), "/proc/self/fd/%d", fd);
    ssize_t n = readlink(path, link, sizeof(link));
    return n >= 7 && strncmp(link, "/dmabuf", 7) == 0;
}

inline bool selectSingleBackingDmaBufFd(
        const int* fds, int numFds, DmaBufSelection* out,
        const std::function<bool(int)>& isDmaBufFn = {},
        const std::function<bool(int, struct stat*)>& statFn = {}) {
    if (!fds || numFds <= 0 || !out) {
        return false;
    }

    auto checkDmaBuf = [&](int fd) -> bool {
        return isDmaBufFn ? isDmaBufFn(fd) : isDmaBufFdProc(fd);
    };
    auto statFd = [&](int fd, struct stat* st) -> bool {
        return statFn ? statFn(fd, st) : (fstat(fd, st) == 0);
    };

    bool found = false;
    int selectedFd = -1;
    struct stat selectedInfo = {};

    for (int i = 0; i < numFds; ++i) {
        const int fd = fds[i];
        if (fd < 0 || !checkDmaBuf(fd)) {
            continue;
        }
        struct stat st = {};
        if (!statFd(fd, &st) || st.st_size <= 0 ||
            static_cast<uint64_t>(st.st_size) > std::numeric_limits<size_t>::max()) {
            return false;
        }
        if (!found) {
            selectedFd = fd;
            selectedInfo = st;
            found = true;
        } else if (st.st_dev != selectedInfo.st_dev || st.st_ino != selectedInfo.st_ino ||
                   st.st_size != selectedInfo.st_size) {
            return false;
        }
    }

    if (!found) {
        return false;
    }
    out->fd = selectedFd;
    out->info = selectedInfo;
    return true;
}

}

#endif
