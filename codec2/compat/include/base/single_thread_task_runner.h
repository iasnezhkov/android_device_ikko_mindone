// SPDX-FileCopyrightText: 2026 The LineageOS Project
// SPDX-License-Identifier: BSD-3-Clause

#pragma once

#include <base/sequenced_task_runner.h>

namespace base {

class SingleThreadTaskRunner : public SequencedTaskRunner {
public:
    bool BelongsToCurrentThread() const { return RunsTasksInCurrentSequence(); }

protected:
    ~SingleThreadTaskRunner() override = default;
};

}
