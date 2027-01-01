/*
 * SPDX-FileCopyrightText: 2026 The LineageOS Project
 * SPDX-License-Identifier: Apache-2.0
 */
#pragma once

#include <cstddef>
#include <cstdint>

#include "KeyMintTypes.h"

namespace mindone::keymint {

struct KeyMintUpdateOutcome {
    int32_t error = kKmErrorOk;
    uint64_t abort_handle = 0u;
};

class KeyMintOperationState {
  public:
    KeyMintOperationState() = default;
    explicit KeyMintOperationState(uint64_t handle) : handle_(handle) {}

    uint64_t handle() const { return handle_; }

    bool active() const { return handle_ != 0u; }

    uint64_t release() {
        const uint64_t handle = handle_;
        handle_ = 0u;
        return handle;
    }

    KeyMintUpdateOutcome onUpdateAad(int32_t error) {
        if (error == kKmErrorOk) {
            return {};
        }
        return {error, release()};
    }

    KeyMintUpdateOutcome onUpdate(int32_t error, size_t input_consumed, size_t input_size) {
        if (error != kKmErrorOk) {
            return {error, release()};
        }
        if (input_consumed != input_size) {
            return {kKmErrorInvalidInputLength, release()};
        }
        return {};
    }

  private:
    uint64_t handle_ = 0u;
};

}
