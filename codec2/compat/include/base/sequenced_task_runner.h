// SPDX-FileCopyrightText: 2026 The LineageOS Project
// SPDX-License-Identifier: BSD-3-Clause

#pragma once

#include <base/callback.h>
#include <base/location.h>
#include <base/memory/ref_counted.h>
#include <base/time/time.h>

namespace base {

class SequencedTaskRunner : public RefCountedThreadSafe<SequencedTaskRunner> {
public:
    virtual bool PostTask(const Location& from_here, OnceClosure task) = 0;
    virtual bool PostDelayedTask(const Location& from_here, OnceClosure task, TimeDelta delay) = 0;
    virtual bool RunsTasksInCurrentSequence() const = 0;

protected:
    friend class RefCountedThreadSafe<SequencedTaskRunner>;
    virtual ~SequencedTaskRunner() = default;
};

}
