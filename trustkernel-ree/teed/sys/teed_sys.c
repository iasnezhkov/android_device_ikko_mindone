/*
 * SPDX-FileCopyrightText: 2026 The LineageOS Project
 * SPDX-License-Identifier: Apache-2.0
 */
#include <errno.h>
#include <fcntl.h>
#include <grp.h>
#include <pthread.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/time.h>
#include <time.h>
#include <unistd.h>

#ifdef __linux__
#include <linux/capability.h>
#include <sys/prctl.h>
#endif

#ifdef __ANDROID__
#include <android/log.h>
#include <sys/system_properties.h>
#endif

#include "tee_ioc_abi.h"

struct teed_rpc_cmd {
    uint64_t buffer;
    uint32_t size;
    uint32_t type;
    int32_t fd;
    int32_t reserved;
};

struct teed_rpc_invoke {
    uint32_t cmd;
    uint32_t res;
    uint32_t nbr_bf;
    uint32_t reserved;
    struct teed_rpc_cmd cmds[5];
};

struct teed_rpmb_tk_arg {
    uint32_t blk_cnt;
    uint32_t pad;
    uint64_t buf;
};

struct teed_rpmb_rel_wr_info {
    uint8_t reserved[12];
    uint32_t rel_wr_sec_c;
};

struct teed_mmc_ioc_cmd {
    int32_t write_flag;
    int32_t is_acmd;
    uint32_t opcode;
    uint32_t arg;
    uint32_t response[4];
    uint32_t flags;
    uint32_t blksz;
    uint32_t blocks;
    uint32_t postsleep_min_us;
    uint32_t postsleep_max_us;
    uint32_t data_timeout_ns;
    uint32_t cmd_timeout_ms;
    uint64_t data_ptr;
};

struct teed_mmc_ioc_multi_hdr {
    uint64_t num_of_cmds;
};

struct teed_fs_rpc {
    int32_t op;
    int32_t flags;
    int32_t arg;
    int32_t fd;
    uint32_t len;
    int32_t res;
};

struct teed_fs_blk_rq {
    uint32_t type;
    uint32_t flags;
    uint64_t pad;
    uint32_t fn_len;
    uint32_t data_len;
};

_Static_assert(sizeof(struct teed_rpc_cmd) == 24, "tee_rpc_cmd size");
_Static_assert(offsetof(struct teed_rpc_cmd, size) == 8, "tee_rpc_cmd.size");
_Static_assert(offsetof(struct teed_rpc_cmd, type) == 12, "tee_rpc_cmd.type");
_Static_assert(offsetof(struct teed_rpc_cmd, fd) == 16, "tee_rpc_cmd.fd");
_Static_assert(sizeof(struct teed_rpc_invoke) == 136, "tee_rpc_invoke size");
_Static_assert(offsetof(struct teed_rpc_invoke, cmds) == 16, "tee_rpc_invoke.cmds");
_Static_assert(sizeof(struct teed_rpmb_tk_arg) == 16, "mindone_tk_rpmb_arg size");
_Static_assert(sizeof(struct teed_rpmb_rel_wr_info) == 16, "rpmb_reliable_wr_info size");
_Static_assert(sizeof(struct teed_mmc_ioc_cmd) == 72, "mmc_ioc_cmd size");
_Static_assert(offsetof(struct teed_mmc_ioc_cmd, data_ptr) == 64, "mmc_ioc_cmd.data_ptr");
_Static_assert(sizeof(struct teed_mmc_ioc_multi_hdr) == 8, "mmc_ioc_multi_cmd hdr size");
_Static_assert(sizeof(struct teed_fs_rpc) == 24, "tee_fs_rpc size");
_Static_assert(sizeof(struct teed_fs_blk_rq) == 24, "tee_fs_blk_rq size");
#ifdef __linux__
_Static_assert(
    _IOWR(179, 0, struct teed_mmc_ioc_cmd) == 0xC048B300u,
    "MTK_RPMB_MMC_IOC_CMD value");
_Static_assert(
    _IOWR(179, 1, uint64_t) == 0xC008B301u,
    "MMC_IOC_MULTI_CMD value");
_Static_assert(
    TEE_ALLOC_SHM_IOC == 0xC01874A5u,
    "TEE_ALLOC_SHM_IOC value");
_Static_assert(
    TEE_GET_FD_FOR_RPC_SHM_IOC == 0xC01874A7u,
    "TEE_GET_FD_FOR_RPC_SHM_IOC value");
_Static_assert(
    TEE_INSTALL_TA_RESP_IOC == 0x000074AFu,
    "TEE_INSTALL_TA_RESP_IOC value");
#endif

int teed_sys_drop_privs(void) {
#ifdef __linux__
    umask(0007);
    if (getuid() == 1000u && getgid() == 1000u) {
        return 0;
    }
    if (prctl(PR_SET_KEEPCAPS, 1, 0, 0, 0) < 0) {
        return -errno;
    }
    if (setgroups(0, NULL) != 0) {
        return -errno;
    }
    if (setgid(1000u) != 0) {
        return -errno;
    }
    if (setuid(1000u) != 0) {
        return -errno;
    }
    struct __user_cap_header_struct hdr;
    struct __user_cap_data_struct data[2];
    memset(&hdr, 0, sizeof(hdr));
    memset(data, 0, sizeof(data));
    hdr.version = 0x20080522u;
    hdr.pid = 0;
    data[0].effective = 1u << 17;
    data[0].permitted = 1u << 17;
    if (syscall(__NR_capset, &hdr, data) != 0) {
        return -errno;
    }
    if (prctl(PR_SET_KEEPCAPS, 0, 0, 0, 0) < 0) {
        return -errno;
    }
#endif
    return 0;
}

int teed_sys_set_thread_name(const char* name) {
    if (name == NULL) {
        return -EINVAL;
    }
#ifdef __linux__
    if (prctl(PR_SET_NAME, name, 0, 0, 0) != 0) {
        return -errno;
    }
#else
    (void)name;
#endif
    return 0;
}

int teed_sys_daemonize(void) {
#if defined(__linux__) && !defined(__ANDROID__)
    return daemon(0, 0) == 0 ? 0 : -errno;
#else
    pid_t pid = fork();
    if (pid < 0) {
        return -errno;
    }
    if (pid > 0) {
        _exit(0);
    }
    if (setsid() < 0) {
        return -errno;
    }
    int fd = open("/dev/null", O_RDWR);
    if (fd >= 0) {
        dup2(fd, 0);
        dup2(fd, 1);
        dup2(fd, 2);
        if (fd > 2) {
            close(fd);
        }
    }
    return 0;
#endif
}

int teed_sys_prop_get(const char* name, char* value, size_t cap) {
    if (name == NULL || value == NULL || cap == 0) {
        return -EINVAL;
    }
    value[0] = '\0';
#ifdef __ANDROID__
    char buf[PROP_VALUE_MAX];
    memset(buf, 0, sizeof(buf));
    int n = __system_property_get(name, buf);
    if (n <= 0) {
        return 0;
    }
    size_t copy_len = (size_t)n;
    if (copy_len >= cap) {
        copy_len = cap - 1;
    }
    memcpy(value, buf, copy_len);
    value[copy_len] = '\0';
    return (int)copy_len;
#else
    (void)name;
    return 0;
#endif
}

int teed_sys_prop_set(const char* name, const char* value) {
    if (name == NULL || value == NULL) {
        return -EINVAL;
    }
#ifdef __ANDROID__
    return __system_property_set(name, value) == 0 ? 0 : -1;
#else
    (void)name;
    (void)value;
    return 0;
#endif
}

int teed_sys_open_rw(const char* path) {
    if (path == NULL) {
        return -EINVAL;
    }
    int fd = open(path, O_RDWR | O_CLOEXEC);
    return fd >= 0 ? fd : -errno;
}

int teed_sys_close(int fd) {
    if (fd < 0) {
        return -EBADF;
    }
    return close(fd) == 0 ? 0 : -errno;
}

ssize_t teed_sys_read(int fd, void* buf, size_t len) {
    ssize_t n;
    do {
        n = read(fd, buf, len);
    } while (n < 0 && errno == EINTR);
    return n >= 0 ? n : -errno;
}

ssize_t teed_sys_write(int fd, const void* buf, size_t len) {
    ssize_t n;
    do {
        n = write(fd, buf, len);
    } while (n < 0 && errno == EINTR);
    return n >= 0 ? n : -errno;
}

int teed_sys_ioctl(int fd, unsigned long req, void* arg) {
    int rc = ioctl(fd, req, arg);
    return rc >= 0 ? rc : -errno;
}

void* teed_sys_mmap_rw(int fd, size_t size) {
    void* p = mmap(NULL, size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    return p == MAP_FAILED ? NULL : p;
}

int teed_sys_munmap(void* ptr, size_t size) {
    if (ptr == NULL || size == 0) {
        return 0;
    }
    return munmap(ptr, size) == 0 ? 0 : -errno;
}

int teed_sys_syncfs(int fd) {
#if defined(__linux__) && defined(__NR_syncfs)
    return syscall(__NR_syncfs, fd) == 0 ? 0 : -errno;
#else
    return fsync(fd) == 0 ? 0 : -errno;
#endif
}

int teed_sys_gettimeofday(uint32_t* sec, uint32_t* msec) {
    struct timeval tv;
    if (gettimeofday(&tv, NULL) != 0) {
        return -errno;
    }
    if (sec != NULL) {
        *sec = (uint32_t)tv.tv_sec;
    }
    if (msec != NULL) {
        *msec = (uint32_t)(tv.tv_usec / 1000);
    }
    return 0;
}

void teed_sys_format_log_header(char* buf, size_t cap) {
    if (buf == NULL || cap == 0) {
        return;
    }
    time_t now = time(NULL);
    struct tm tm_now;
    size_t n = 0;
    if (localtime_r(&now, &tm_now) != NULL) {
        n = strftime(buf, cap, "[%Y-%m-%d %H:%M:%S] TKCORE_LOG_START\n", &tm_now);
    }
    if (n == 0) {
        static const char fallback[] = "[yyyy-mm-dd hh:mm:ss] TKCORE_LOG_START\n";
        size_t len = sizeof(fallback) - 1;
        if (len >= cap) {
            len = cap - 1;
        }
        memcpy(buf, fallback, len);
        buf[len] = '\0';
    }
}

void teed_sys_log(int prio, const char* msg) {
    if (msg == NULL) {
        return;
    }
#ifdef __ANDROID__
    int android_prio = prio <= 1 ? ANDROID_LOG_ERROR : ANDROID_LOG_INFO;
    __android_log_write(android_prio, "TEED", msg);
#else
    (void)prio;
    (void)msg;
#endif
}
