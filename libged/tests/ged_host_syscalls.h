/* SPDX-FileCopyrightText: 2026 The LineageOS Project */
/* SPDX-License-Identifier: Apache-2.0 */

#ifndef MINDONE_GED_HOST_SYSCALLS_H
#define MINDONE_GED_HOST_SYSCALLS_H

#include <fcntl.h>
#include <stdint.h>

int ged_host_open(const char *path, int flags);
int ged_host_ioctl(int fd, unsigned int request, void *arg);
int ged_host_close(int fd);
void ged_host_reset_bridge_fd(void);

#define GED_SYS_OPEN(path, flags) ged_host_open((path), (flags))
#define GED_SYS_IOCTL(fd, request, arg) ged_host_ioctl((fd), (request), (arg))
#define GED_SYS_CLOSE(fd) ged_host_close((fd))

#endif
