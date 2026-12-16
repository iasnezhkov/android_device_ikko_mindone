/*
 * SPDX-License-Identifier: Apache-2.0
 * SPDX-FileCopyrightText: 2026 The LineageOS Project
 */

#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <stddef.h>
#include <stdint.h>
#include <termios.h>
#include <unistd.h>
#ifdef __linux__
#include <sys/ioctl.h>
#define MINDONE_CCCI_IOC_MAGIC 'C'
#define MINDONE_CCCI_IOC_SET_EFUN _IOW(MINDONE_CCCI_IOC_MAGIC, 55, unsigned int)
#define MINDONE_CCCI_IOC_ENTER_DEEP_FLIGHT_ENHANCED _IO(MINDONE_CCCI_IOC_MAGIC, 123)
#define MINDONE_CCCI_IOC_LEAVE_DEEP_FLIGHT_ENHANCED _IO(MINDONE_CCCI_IOC_MAGIC, 124)
#define MINDONE_CCCI_IOC_RILD_POWER_OFF_MD _IO(MINDONE_CCCI_IOC_MAGIC, 125)
#endif

struct mindone_radio_pollfd { int fd; uint32_t interests; uint32_t events; };

int mindone_radio_open(const char *path)
{
    int fd = open(path, O_RDWR | O_NOCTTY | O_NONBLOCK | O_CLOEXEC);
    if (fd < 0) return -errno;
    if (isatty(fd)) {
        struct termios tio;
        if (tcgetattr(fd, &tio) == 0) {
            cfmakeraw(&tio);
            (void)tcsetattr(fd, TCSANOW, &tio);
        }
    }
    return fd;
}

void mindone_radio_close(int fd)
{
    close(fd);
}

ssize_t mindone_radio_read(int fd, uint8_t *bytes, size_t length)
{
    ssize_t count = read(fd, bytes, length);
    return count < 0 ? -errno : count;
}

ssize_t mindone_radio_write(int fd, const uint8_t *bytes, size_t length)
{
    ssize_t count = write(fd, bytes, length);
    return count < 0 ? -errno : count;
}

int mindone_radio_pipe(int *descriptors)
{
    if (pipe(descriptors)) return -errno;
    for (size_t i = 0; i < 2; ++i) {
        if (fcntl(descriptors[i], F_SETFL, O_NONBLOCK) < 0 ||
            fcntl(descriptors[i], F_SETFD, FD_CLOEXEC) < 0) {
            int error = errno;
            close(descriptors[0]);
            close(descriptors[1]);
            return -error;
        }
    }
    return 0;
}

int mindone_radio_poll(struct mindone_radio_pollfd *entries, size_t count, int timeout)
{
    struct pollfd descriptors[6];
    if (count > 6 || timeout < -1) return -EINVAL;
    for (size_t i = 0; i < count; ++i) {
        descriptors[i].fd = entries[i].fd;
        descriptors[i].events = ((entries[i].interests & 1) ? POLLIN : 0) |
                                ((entries[i].interests & 2) ? POLLOUT : 0);
        descriptors[i].revents = 0;
        entries[i].events = 0;
    }
    if (poll(descriptors, (nfds_t)count, timeout) < 0) return -errno;
    for (size_t i = 0; i < count; ++i) {
        short events = descriptors[i].revents;
        entries[i].events = ((events & POLLIN) ? 1U : 0U) |
                            ((events & POLLOUT) ? 2U : 0U) |
                            ((events & (POLLHUP | POLLERR | POLLNVAL)) ? 4U : 0U);
    }
    return 0;
}

int mindone_radio_ccci_ioctl(const char *path, uint32_t op, uint32_t arg)
{
#ifdef __linux__
    int fd = open(path, O_RDWR | O_CLOEXEC);
    if (fd < 0) return -errno;
    int rc = 0;
    unsigned int val = arg;
    switch (op) {
        case 1: rc = ioctl(fd, MINDONE_CCCI_IOC_SET_EFUN, &val); break;
        case 2: rc = ioctl(fd, MINDONE_CCCI_IOC_RILD_POWER_OFF_MD, 0); break;
        case 3: rc = ioctl(fd, MINDONE_CCCI_IOC_ENTER_DEEP_FLIGHT_ENHANCED, 0); break;
        case 4: rc = ioctl(fd, MINDONE_CCCI_IOC_LEAVE_DEEP_FLIGHT_ENHANCED, 0); break;
        default: close(fd); return -EINVAL;
    }
    int err = rc < 0 ? -errno : 0;
    close(fd);
    return err;
#else
    (void)path;
    (void)op;
    (void)arg;
    return -ENOSYS;
#endif
}
