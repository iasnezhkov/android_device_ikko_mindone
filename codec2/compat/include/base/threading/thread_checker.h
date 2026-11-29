// SPDX-FileCopyrightText: 2026 The LineageOS Project
// SPDX-License-Identifier: BSD-3-Clause

#pragma once

#include <base/sequence_checker.h>

namespace base {

using ThreadChecker = SequenceChecker;

}

#define THREAD_CHECKER(name) SEQUENCE_CHECKER(name)
#define DCHECK_CALLED_ON_VALID_THREAD(name) DCHECK_CALLED_ON_VALID_SEQUENCE(name)
#define DETACH_FROM_THREAD(name) DETACH_FROM_SEQUENCE(name)
