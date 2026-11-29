// SPDX-FileCopyrightText: 2026 The LineageOS Project
// SPDX-License-Identifier: BSD-3-Clause

#pragma once

#include <base/stl_util.h>

#include <functional>
#include <map>

namespace base {

template <typename Key, typename Mapped, typename Compare = std::less<Key>>
using flat_map = std::map<Key, Mapped, Compare>;

}
