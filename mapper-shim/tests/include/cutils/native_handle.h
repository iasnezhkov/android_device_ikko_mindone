/*
 * SPDX-FileCopyrightText: 2026 The LineageOS Project
 * SPDX-License-Identifier: Apache-2.0
 */

#pragma once

#include <stddef.h>
#include <stdint.h>
#include <sys/cdefs.h>

__BEGIN_DECLS

typedef struct native_handle {
    int version;
    int numFds;
    int numInts;
    int data[1];
} native_handle_t;

typedef const native_handle_t* buffer_handle_t;

__END_DECLS
