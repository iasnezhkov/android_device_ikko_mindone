/*
 * SPDX-FileCopyrightText: 2026 The LineageOS Project
 * SPDX-License-Identifier: Apache-2.0
 */

#include <errno.h>

__attribute__((visibility("default")))
int mt_ion_open(const char *name)
{
    (void)name;
    errno = ENOENT;
    return -1;
}

__attribute__((visibility("default")))
int mt_ion_close(int fd)
{
    if (fd < 0) {
        errno = EBADF;
        return -1;
    }
    errno = ENOTTY;
    return -1;
}

__attribute__((visibility("default")))
int ion_custom_ioctl(int fd, unsigned int cmd, void *arg)
{
    (void)cmd;
    (void)arg;
    if (fd < 0) {
        errno = EBADF;
        return -EBADF;
    }
    errno = ENOTTY;
    return -ENOTTY;
}

__attribute__((visibility("default")))
int ion_share_close(int fd, int handle_fd)
{
    if (fd < 0 || handle_fd < 0) {
        errno = EBADF;
        return -1;
    }
    errno = ENOTTY;
    return -1;
}
