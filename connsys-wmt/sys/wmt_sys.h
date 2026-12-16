// SPDX-FileCopyrightText: 2026 The LineageOS Project
// SPDX-License-Identifier: Apache-2.0

#ifndef MINDONE_CONNSYS_WMT_SYS_H
#define MINDONE_CONNSYS_WMT_SYS_H

#include <stddef.h>
#include <stdint.h>
#include <sys/types.h>

int wmt_sys_open_rw(const char *path, int *out_errno);
void wmt_sys_close(int fd);
int wmt_sys_ioctl_int(int fd, uint32_t req, unsigned long arg, int *out_errno);
int wmt_sys_ioctl_buf(int fd, uint32_t req, void *buf, int *out_errno);
int wmt_sys_poll_readable(int fd, int timeout_ms, int *out_errno);
ssize_t wmt_sys_read(int fd, uint8_t *buf, size_t len, int *out_errno);
ssize_t wmt_sys_write(int fd, const uint8_t *buf, size_t len, int *out_errno);
int wmt_sys_chown(const char *path, uint32_t uid, uint32_t gid, int *out_errno);
int wmt_sys_get_prop(const char *key, char *out_buf, size_t out_len);
int wmt_sys_set_prop(const char *key, const char *value);
int wmt_sys_install_signals(int *out_errno);
int wmt_sys_should_stop(void);
int wmt_sys_spawn_power_on(int fd, unsigned long arg, int *out_errno);
void wmt_sys_log(int prio, const char *tag, const char *msg);

#endif
