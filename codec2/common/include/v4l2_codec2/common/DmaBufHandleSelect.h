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

constexpr uint32_t kCrosGrallocMagic = 0xABCDDCBAu;
constexpr int kCrosGrallocMaxPlanes = 4;
constexpr int kCrosGrallocMaxFds = kCrosGrallocMaxPlanes + 1;
constexpr int kCrosGrallocMagicWord = 26;
constexpr int kCrosGrallocNumPlanesWord = 31;
constexpr int kCrosGrallocReservedSizeLoWord = 32;
constexpr int kCrosGrallocReservedSizeHiWord = 33;
constexpr int kCrosGrallocTotalSizeLoWord = 34;
constexpr int kCrosGrallocTotalSizeHiWord = 35;
constexpr int kCrosGrallocHandleWords = 36;

inline int effectivePlaneFdCount(const int* data, int numFds, int numInts) {
    if (!data || numFds <= 0) {
        return 0;
    }
    if (numInts <= 0 || numFds <= 1 || numFds > kCrosGrallocMaxFds) {
        return numFds;
    }
    const int64_t totalWords = static_cast<int64_t>(numFds) + static_cast<int64_t>(numInts);
    if (totalWords < kCrosGrallocHandleWords) {
        return numFds;
    }
    if (static_cast<uint32_t>(data[kCrosGrallocMagicWord]) != kCrosGrallocMagic) {
        return numFds;
    }
    const uint32_t numPlanes = static_cast<uint32_t>(data[kCrosGrallocNumPlanesWord]);
    if (numPlanes < 1u || numPlanes > static_cast<uint32_t>(kCrosGrallocMaxPlanes) ||
        static_cast<uint32_t>(numFds) != numPlanes + 1u) {
        return numFds;
    }
    for (int i = numFds; i < kCrosGrallocMaxFds; ++i) {
        if (data[i] != -1) {
            return numFds;
        }
    }
    const uint64_t reservedSize =
            static_cast<uint64_t>(static_cast<uint32_t>(data[kCrosGrallocReservedSizeLoWord])) |
            (static_cast<uint64_t>(static_cast<uint32_t>(data[kCrosGrallocReservedSizeHiWord]))
             << 32);
    const uint64_t totalSize =
            static_cast<uint64_t>(static_cast<uint32_t>(data[kCrosGrallocTotalSizeLoWord])) |
            (static_cast<uint64_t>(static_cast<uint32_t>(data[kCrosGrallocTotalSizeHiWord]))
             << 32);
    if (reservedSize == 0u || totalSize < reservedSize) {
        return numFds;
    }
    return static_cast<int>(numPlanes);
}

inline bool selectSingleBackingDmaBufFd(
        const int* data, int numFds, int numInts, DmaBufSelection* out,
        const std::function<bool(int)>& isDmaBufFn = {},
        const std::function<bool(int, struct stat*)>& statFn = {}) {
    if (!data || numFds <= 0 || !out) {
        return false;
    }

    auto checkDmaBuf = [&](int fd) -> bool {
        return isDmaBufFn ? isDmaBufFn(fd) : isDmaBufFdProc(fd);
    };
    auto statFd = [&](int fd, struct stat* st) -> bool {
        return statFn ? statFn(fd, st) : (fstat(fd, st) == 0);
    };

    const int scanFds = effectivePlaneFdCount(data, numFds, numInts);
    bool found = false;
    int selectedFd = -1;
    struct stat selectedInfo = {};

    for (int i = 0; i < scanFds; ++i) {
        const int fd = data[i];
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

inline bool selectSingleBackingDmaBufFd(
        const int* fds, int numFds, DmaBufSelection* out,
        const std::function<bool(int)>& isDmaBufFn = {},
        const std::function<bool(int, struct stat*)>& statFn = {}) {
    return selectSingleBackingDmaBufFd(fds, numFds, 0, out, isDmaBufFn, statFn);
}

}

#endif
