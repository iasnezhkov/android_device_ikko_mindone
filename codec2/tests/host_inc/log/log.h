// SPDX-FileCopyrightText: 2026 The LineageOS Project
// SPDX-License-Identifier: BSD-3-Clause

#pragma once

#include <sys/syscall.h>

#if !defined(__NR_ioctl) && defined(SYS_ioctl)
#define __NR_ioctl SYS_ioctl
#endif

#if defined(__APPLE__) && defined(__clang__)
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
#endif

#define ALOGE(...) ((void)0)
#define ALOGI(...) ((void)0)
#define ALOGW(...) ((void)0)
#define ALOGV(...) ((void)0)
#define ALOGD(...) ((void)0)
#define ALOG_ASSERT(cond, ...) ((void)(cond))
