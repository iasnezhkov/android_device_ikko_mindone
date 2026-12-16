/*
 * SPDX-License-Identifier: Apache-2.0
 * SPDX-FileCopyrightText: 2026 The LineageOS Project
 */

#pragma once
#include <cstdlib>
#include <iostream>
#define LOG(level) std::cerr
#define CHECK(v) do { if (!(v)) std::abort(); } while (false)
#define CHECK_EQ(a, b) do { if (!((a) == (b))) std::abort(); } while (false)
#define CHECK_NE(a, b) do { if (!((a) != (b))) std::abort(); } while (false)
