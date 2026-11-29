// SPDX-FileCopyrightText: 2026 The LineageOS Project
// SPDX-License-Identifier: BSD-3-Clause

#pragma once

#include <base/memory/scoped_refptr.h>
#include <base/sequenced_task_runner.h>

namespace base {

class SequencedTaskRunnerHandle {
public:
    static scoped_refptr<SequencedTaskRunner> Get() { return current(); }
    static bool IsSet() { return current() != nullptr; }

    class ScopedOverride {
    public:
        explicit ScopedOverride(scoped_refptr<SequencedTaskRunner> runner)
            : previous_(std::move(current())) {
            current() = std::move(runner);
        }
        ~ScopedOverride() { current() = std::move(previous_); }

    private:
        scoped_refptr<SequencedTaskRunner> previous_;
    };

private:
    static scoped_refptr<SequencedTaskRunner>& current() {
        static thread_local scoped_refptr<SequencedTaskRunner> runner;
        return runner;
    }
};

}
