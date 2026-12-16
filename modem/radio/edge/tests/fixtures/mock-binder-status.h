/*
 * SPDX-License-Identifier: Apache-2.0
 * SPDX-FileCopyrightText: 2026 The LineageOS Project
 */

#pragma once
#include <cstdint>
using binder_status_t = int32_t;
constexpr binder_status_t STATUS_OK = 0;
constexpr binder_status_t STATUS_BAD_VALUE = -22;
constexpr binder_status_t STATUS_DEAD_OBJECT = -32;
constexpr binder_status_t STATUS_UNKNOWN_TRANSACTION = -38;
