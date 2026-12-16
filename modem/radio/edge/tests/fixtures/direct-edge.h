/*
 * SPDX-License-Identifier: Apache-2.0
 * SPDX-FileCopyrightText: 2026 The LineageOS Project
 */

#pragma once
#include "route-edge.h"
namespace mindone::radio {
class Edge {
public:
    Snapshot snapshot;
    const mr_value* nextValue = nullptr;
    RadioError nextError = RadioError::NONE;
    void replace(Service, std::shared_ptr<::ndk::ICInterface> response, std::shared_ptr<::ndk::ICInterface>) {
        snapshot.response = std::move(response);
    }
    ::ndk::ScopedAStatus submitDirect(Service, int32_t serial, DirectSubmit submit, Reply reply) {
        const int32_t st = submit(11, 1);
        ResponseInfo info{};
        info.serial = serial;
        info.error = st == MR_OK ? nextError : RadioError::INVALID_ARGUMENTS;
        return reply(snapshot, info, st == MR_OK ? nextValue : nullptr);
    }
    ::ndk::ScopedAStatus completeLocal(Service, int32_t serial, RadioError error, Reply reply) {
        ResponseInfo info{};
        info.serial = serial;
        info.error = error;
        return reply(snapshot, info, nullptr);
    }
};
}
