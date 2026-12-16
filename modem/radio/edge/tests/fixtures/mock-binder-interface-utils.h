/*
 * SPDX-License-Identifier: Apache-2.0
 * SPDX-FileCopyrightText: 2026 The LineageOS Project
 */

#pragma once
#include <android/binder_ibinder.h>
#include <string>
namespace ndk {
struct SpAIBinder {
    AIBinder* ptr = nullptr;
    AIBinder* get() const { return ptr; }
};
struct ScopedAStatus {
    binder_status_t status = STATUS_OK;
    static ScopedAStatus ok() { return {STATUS_OK}; }
    static ScopedAStatus fromStatus(binder_status_t st) { return {st}; }
    bool isOk() const { return status == STATUS_OK; }
    binder_status_t getStatus() const { return status; }
    std::string getDescription() const { return {}; }
};
struct ICInterface {
    virtual ~ICInterface() = default;
    SpAIBinder asBinder() { return {}; }
};
}
