// SPDX-FileCopyrightText: 2026 The LineageOS Project
// SPDX-License-Identifier: Apache-2.0

#define _GNU_SOURCE

#include "wmt_sys.h"

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <pthread.h>
#include <signal.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <unistd.h>

#ifdef __ANDROID__
#include <android/log.h>
#include <linux/ioctl.h>
#include <sys/system_properties.h>

_Static_assert((uint32_t)_IOR('w', 0, int) == 0x80047700U, "COMBO_IOCTL_GET_CHIP_ID");
_Static_assert((uint32_t)_IOW('w', 1, int) == 0x40047701U, "COMBO_IOCTL_SET_CHIP_ID");
_Static_assert((uint32_t)_IOR('w', 2, int) == 0x80047702U, "COMBO_IOCTL_EXT_CHIP_DETECT");
_Static_assert((uint32_t)_IOR('w', 3, int) == 0x80047703U, "COMBO_IOCTL_GET_SOC_CHIP_ID");
_Static_assert((uint32_t)_IOR('w', 4, int) == 0x80047704U, "COMBO_IOCTL_DO_MODULE_INIT");
_Static_assert((uint32_t)_IOR('w', 5, int) == 0x80047705U, "COMBO_IOCTL_MODULE_CLEANUP");
_Static_assert((uint32_t)_IOR('w', 6, int) == 0x80047706U, "COMBO_IOCTL_EXT_CHIP_PWR_ON");
_Static_assert((uint32_t)_IOR('w', 7, int) == 0x80047707U, "COMBO_IOCTL_EXT_CHIP_PWR_OFF");
_Static_assert((uint32_t)_IOR('w', 8, int) == 0x80047708U, "COMBO_IOCTL_DO_SDIO_AUDOK");
_Static_assert((uint32_t)_IOR('w', 9, int) == 0x80047709U, "COMBO_IOCTL_GET_ADIE_CHIP_ID");
_Static_assert((uint32_t)_IOR('w', 10, int) == 0x8004770aU, "COMBO_IOCTL_CONNSYS_SOC_HW_INIT");

_Static_assert((uint32_t)_IOW(0xa0, 4, char *) == 0x4008a004U, "WMT_IOCTL_SET_PATCH_NAME");
_Static_assert((uint32_t)_IOW(0xa0, 5, int) == 0x4004a005U, "WMT_IOCTL_SET_STP_MODE");
_Static_assert((uint32_t)_IOW(0xa0, 6, int) == 0x4004a006U, "WMT_IOCTL_FUNC_ONOFF_CTRL");
_Static_assert((uint32_t)_IOW(0xa0, 7, int) == 0x4004a007U, "WMT_IOCTL_LPBK_POWER_CTRL");
_Static_assert((uint32_t)_IOR(0xa0, 12, int) == 0x8004a00cU, "WMT_IOCTL_GET_CHIP_INFO");
_Static_assert((uint32_t)_IOW(0xa0, 13, int) == 0x4004a00dU, "WMT_IOCTL_SET_LAUNCHER_KILL");
_Static_assert((uint32_t)_IOW(0xa0, 14, int) == 0x4004a00eU, "WMT_IOCTL_SET_PATCH_NUM");
_Static_assert((uint32_t)_IOW(0xa0, 15, char *) == 0x4008a00fU, "WMT_IOCTL_SET_PATCH_INFO");
_Static_assert((uint32_t)_IOWR(0xa0, 20, char *) == 0xc008a014U, "WMT_IOCTL_PORT_NAME");
_Static_assert((uint32_t)_IOWR(0xa0, 21, char *) == 0xc008a015U, "WMT_IOCTL_WMT_CFG_NAME");
_Static_assert((uint32_t)_IOR(0xa0, 22, int) == 0x8004a016U, "WMT_IOCTL_WMT_QUERY_CHIPID");
_Static_assert((uint32_t)_IOW(0xa0, 23, int) == 0x4004a017U, "WMT_IOCTL_WMT_TELL_CHIPID");
_Static_assert((uint32_t)_IOR(0xa0, 29, int) == 0x8004a01dU, "WMT_IOCTL_FW_DBGLOG_CTRL");
_Static_assert((uint32_t)_IOR(0xa0, 30, char *) == 0x8008a01eU, "WMT_IOCTL_DYNAMIC_DUMP_CTRL");
_Static_assert((uint32_t)_IOW(0xa0, 31, char *) == 0x4008a01fU, "WMT_IOCTL_SET_ROM_PATCH_INFO");
_Static_assert((uint32_t)_IOW(0xa0, 35, int) == 0x4004a023U, "WMT_IOCTL_GET_VENDOR_PATCH_NUM");
_Static_assert((uint32_t)_IOR(0xa0, 36, char *) == 0x8008a024U, "WMT_IOCTL_GET_VENDOR_PATCH_VERSION");
_Static_assert((uint32_t)_IOR(0xa0, 38, int) == 0x8004a026U, "WMT_IOCTL_GET_CHECK_PATCH_STATUS");
_Static_assert((uint32_t)_IOW(0xa0, 39, int) == 0x4004a027U, "WMT_IOCTL_SET_CHECK_PATCH_STATUS");
_Static_assert((uint32_t)_IOR(0xa0, 40, char *) == 0x8008a028U, "WMT_IOCTL_SET_ACTIVE_PATCH_VERSION");
_Static_assert((uint32_t)_IOR(0xa0, 41, char *) == 0x8008a029U, "WMT_IOCTL_GET_ACTIVE_PATCH_VERSION");
#endif

#define WMT_LPBK_POWER_CTRL_REQ 0x4004a007U

static volatile sig_atomic_t g_stop_requested = 0;
static int g_sig_pipe[2] = {-1, -1};

struct pwr_on_ctx {
    int fd;
    unsigned long arg;
};

static void wmt_signal_handler(int sig) {
    (void)sig;
    g_stop_requested = 1;
    if (g_sig_pipe[1] >= 0) {
        uint8_t byte = 1;
        ssize_t ignored = write(g_sig_pipe[1], &byte, sizeof(byte));
        (void)ignored;
    }
}

static void *wmt_pwr_on_thread(void *raw) {
    struct pwr_on_ctx *ctx = (struct pwr_on_ctx *)raw;
    int fd = ctx->fd;
    unsigned long arg = ctx->arg;
    free(ctx);

#ifdef __ANDROID__
    int ret = ioctl(fd, (int)WMT_LPBK_POWER_CTRL_REQ, arg);
    if (ret != 0 && arg == 1UL) {
        (void)ioctl(fd, (int)WMT_LPBK_POWER_CTRL_REQ, 0UL);
    }
#else
    (void)arg;
#endif
    close(fd);
    return NULL;
}

int wmt_sys_open_rw(const char *path, int *out_errno) {
    errno = 0;
    int fd = open(path, O_RDWR | O_NOCTTY | O_CLOEXEC);
    if (out_errno != NULL) {
        *out_errno = (fd < 0) ? errno : 0;
    }
    return fd;
}

void wmt_sys_close(int fd) {
    if (fd >= 0) {
        close(fd);
    }
}

int wmt_sys_ioctl_int(int fd, uint32_t req, unsigned long arg, int *out_errno) {
    errno = 0;
#ifdef __ANDROID__
    int ret = ioctl(fd, (int)req, arg);
#else
    int ret = ioctl(fd, (unsigned long)req, arg);
#endif
    if (out_errno != NULL) {
        *out_errno = (ret < 0) ? errno : 0;
    }
    return ret;
}

int wmt_sys_ioctl_buf(int fd, uint32_t req, void *buf, int *out_errno) {
    errno = 0;
#ifdef __ANDROID__
    int ret = ioctl(fd, (int)req, buf);
#else
    int ret = ioctl(fd, (unsigned long)req, buf);
#endif
    if (out_errno != NULL) {
        *out_errno = (ret < 0) ? errno : 0;
    }
    return ret;
}

int wmt_sys_poll_readable(int fd, int timeout_ms, int *out_errno) {
    if (g_stop_requested != 0) {
        if (out_errno != NULL) {
            *out_errno = 0;
        }
        return 2;
    }

    struct pollfd pfds[2];
    nfds_t nfds = 1;
    pfds[0].fd = fd;
    pfds[0].events = POLLIN;
    pfds[0].revents = 0;

    if (g_sig_pipe[0] >= 0) {
        pfds[1].fd = g_sig_pipe[0];
        pfds[1].events = POLLIN;
        pfds[1].revents = 0;
        nfds = 2;
    }

    errno = 0;
    int ret = poll(pfds, nfds, timeout_ms);
    if (ret < 0) {
        int saved = errno;
        if (out_errno != NULL) {
            *out_errno = saved;
        }
        if (saved == EINTR) {
            return (g_stop_requested != 0) ? 2 : -4;
        }
        return -1;
    }

    if (out_errno != NULL) {
        *out_errno = 0;
    }
    if (g_stop_requested != 0 || (nfds == 2 && (pfds[1].revents & POLLIN) != 0)) {
        return 2;
    }
    if (ret == 0) {
        return 0;
    }
    if ((pfds[0].revents & (POLLERR | POLLHUP | POLLNVAL)) != 0) {
        return 3;
    }
    if ((pfds[0].revents & POLLIN) != 0) {
        return 1;
    }
    return 0;
}

ssize_t wmt_sys_read(int fd, uint8_t *buf, size_t len, int *out_errno) {
    errno = 0;
    ssize_t ret = read(fd, buf, len);
    if (out_errno != NULL) {
        *out_errno = (ret < 0) ? errno : 0;
    }
    return ret;
}

ssize_t wmt_sys_write(int fd, const uint8_t *buf, size_t len, int *out_errno) {
    errno = 0;
    ssize_t ret = write(fd, buf, len);
    if (out_errno != NULL) {
        *out_errno = (ret < 0) ? errno : 0;
    }
    return ret;
}

int wmt_sys_chown(const char *path, uint32_t uid, uint32_t gid, int *out_errno) {
    errno = 0;
    int ret = chown(path, (uid_t)uid, (gid_t)gid);
    if (out_errno != NULL) {
        *out_errno = (ret < 0) ? errno : 0;
    }
    return ret;
}

int wmt_sys_get_prop(const char *key, char *out_buf, size_t out_len) {
    if (key == NULL || out_buf == NULL || out_len == 0) {
        return -1;
    }
    out_buf[0] = '\0';
#ifdef __ANDROID__
    char tmp[PROP_VALUE_MAX];
    memset(tmp, 0, sizeof(tmp));
    int len = __system_property_get(key, tmp);
    if (len <= 0) {
        return 0;
    }
    size_t copy_len = (size_t)len;
    if (copy_len >= out_len) {
        copy_len = out_len - 1;
    }
    memcpy(out_buf, tmp, copy_len);
    out_buf[copy_len] = '\0';
    return (int)copy_len;
#else
    return 0;
#endif
}

int wmt_sys_set_prop(const char *key, const char *value) {
    if (key == NULL || value == NULL) {
        return -1;
    }
#ifdef __ANDROID__
    return __system_property_set(key, value);
#else
    return -1;
#endif
}

int wmt_sys_install_signals(int *out_errno) {
    g_stop_requested = 0;
    if (g_sig_pipe[0] < 0) {
        errno = 0;
#ifdef __ANDROID__
        if (pipe2(g_sig_pipe, O_NONBLOCK | O_CLOEXEC) != 0) {
            if (out_errno != NULL) {
                *out_errno = errno;
            }
            return -1;
        }
#else
        if (pipe(g_sig_pipe) != 0) {
            if (out_errno != NULL) {
                *out_errno = errno;
            }
            return -1;
        }
#endif
    }

    struct sigaction sa;
    memset(&sa, 0, sizeof(sa));
    sa.sa_handler = wmt_signal_handler;
    sigemptyset(&sa.sa_mask);
    sa.sa_flags = 0;

    if (sigaction(SIGTERM, &sa, NULL) != 0 || sigaction(SIGINT, &sa, NULL) != 0) {
        if (out_errno != NULL) {
            *out_errno = errno;
        }
        return -1;
    }
    if (out_errno != NULL) {
        *out_errno = 0;
    }
    return 0;
}

int wmt_sys_should_stop(void) {
    return (g_stop_requested != 0) ? 1 : 0;
}

int wmt_sys_spawn_power_on(int fd, unsigned long arg, int *out_errno) {
    errno = 0;
    int dup_fd = fcntl(fd, F_DUPFD_CLOEXEC, 0);
    if (dup_fd < 0) {
        if (out_errno != NULL) {
            *out_errno = errno;
        }
        return -1;
    }

    struct pwr_on_ctx *ctx = (struct pwr_on_ctx *)malloc(sizeof(*ctx));
    if (ctx == NULL) {
        close(dup_fd);
        if (out_errno != NULL) {
            *out_errno = ENOMEM;
        }
        return -1;
    }
    ctx->fd = dup_fd;
    ctx->arg = arg;

    pthread_attr_t attr;
    int rc = pthread_attr_init(&attr);
    if (rc != 0) {
        close(dup_fd);
        free(ctx);
        if (out_errno != NULL) {
            *out_errno = rc;
        }
        return -1;
    }
    (void)pthread_attr_setdetachstate(&attr, PTHREAD_CREATE_DETACHED);

    pthread_t tid;
    rc = pthread_create(&tid, &attr, wmt_pwr_on_thread, ctx);
    (void)pthread_attr_destroy(&attr);
    if (rc != 0) {
        close(dup_fd);
        free(ctx);
        if (out_errno != NULL) {
            *out_errno = rc;
        }
        return -1;
    }
    if (out_errno != NULL) {
        *out_errno = 0;
    }
    return 0;
}

void wmt_sys_log(int prio, const char *tag, const char *msg) {
#ifdef __ANDROID__
    __android_log_write(prio, tag, msg);
#else
    (void)prio;
    (void)tag;
    (void)msg;
#endif
}
