/*
 * SPDX-FileCopyrightText: 2026 The LineageOS Project
 * SPDX-License-Identifier: Apache-2.0
 */
#pragma once
#if defined(__linux__)
#include_next <endian.h>
#else
#include <cstdint>
inline uint32_t htobe32(uint32_t v) { return __builtin_bswap32(v); }
inline uint64_t htobe64(uint64_t v) { return __builtin_bswap64(v); }
inline uint32_t be32toh(uint32_t v) { return __builtin_bswap32(v); }
inline uint64_t be64toh(uint64_t v) { return __builtin_bswap64(v); }
#endif
