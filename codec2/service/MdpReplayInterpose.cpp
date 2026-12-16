// SPDX-FileCopyrightText: 2026 The LineageOS Project
// SPDX-License-Identifier: BSD-3-Clause

#include <v4l2_codec2/v4l2/MdpReplay.h>

#include <cstdarg>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <unistd.h>

namespace {

bool isMdpDeviceFd(int fd) {
    struct stat mdpSt {};
    if (stat(mdpreplay::kMdpDeviceNode, &mdpSt) != 0 || !S_ISCHR(mdpSt.st_mode)) {
        return false;
    }
    struct stat fdSt {};
    if (fstat(fd, &fdSt) != 0 || !S_ISCHR(fdSt.st_mode)) {
        return false;
    }
    return fdSt.st_rdev == mdpSt.st_rdev;
}

}

extern "C" int ioctl(int fd, int request, ...) {
    va_list ap;
    va_start(ap, request);
    void *argp = va_arg(ap, void *);
    va_end(ap);

    const unsigned long req = static_cast<unsigned long>(static_cast<unsigned int>(request));
    mdpreplay::MdpReplayEngine *engine = mdpreplay::ActiveRecordingEngine();
    if (engine) {
        if (req == mdpreplay::kCmdqIoctlAsyncExec && argp && isMdpDeviceFd(fd)) {
            engine->OnAsyncExec(fd, argp);
        } else if (req == mdpreplay::kCmdqIoctlAsyncWait && isMdpDeviceFd(fd)) {
            engine->OnAsyncWait();
        }
    }

    return static_cast<int>(syscall(__NR_ioctl, fd, req, argp));
}
