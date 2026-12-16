/*
 * SPDX-License-Identifier: Apache-2.0
 * SPDX-FileCopyrightText: 2026 The LineageOS Project
 */

#pragma once
#define MINDONE_MOCK_BINDER 1
#include <android/binder_status.h>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>
struct AParcel;
struct AIBinder;
using transaction_code_t = uint32_t;
using binder_flags_t = uint32_t;
constexpr transaction_code_t FIRST_CALL_TRANSACTION = 1;
constexpr binder_flags_t FLAG_ONEWAY = 1;
using AIBinder_Class_onCreate = void*(*)(void*);
using AIBinder_Class_onDestroy = void(*)(void*);
using AIBinder_Class_onTransact = binder_status_t(*)(AIBinder*, transaction_code_t, const AParcel*, AParcel*);
struct AIBinder_Class {
    std::string desc;
    AIBinder_Class_onCreate onCreate;
    AIBinder_Class_onDestroy onDestroy;
    AIBinder_Class_onTransact onTransact;
};
struct AIBinder {
    const AIBinder_Class* cls = nullptr;
    void* userData = nullptr;
    std::atomic<int32_t> refs{1};
    bool vintfStable = false;
    bool associateClassSucceeds = true;
};
struct AIBinder_DeathRecipient {
    void(*onDied)(void*) = nullptr;
    void(*onUnlinked)(void*) = nullptr;
};
inline AIBinder_Class* AIBinder_Class_define(const char* d, AIBinder_Class_onCreate c, AIBinder_Class_onDestroy del, AIBinder_Class_onTransact tx) {
    return new AIBinder_Class{d ? d : "", c, del, tx};
}
inline AIBinder* AIBinder_new(const AIBinder_Class* cls, void* args) {
    auto* b = new AIBinder();
    b->cls = cls;
    b->userData = cls && cls->onCreate ? cls->onCreate(args) : args;
    return b;
}
inline void AIBinder_incStrong(AIBinder* b) { if (b) b->refs.fetch_add(1); }
inline void AIBinder_decStrong(AIBinder* b) {
    if (!b) return;
    if (b->refs.fetch_sub(1) == 1) {
        if (b->cls && b->cls->onDestroy) b->cls->onDestroy(b->userData);
        delete b;
    }
}
inline void* AIBinder_getUserData(AIBinder* b) { return b ? b->userData : nullptr; }
inline bool AIBinder_associateClass(AIBinder* b, const AIBinder_Class*) { return b && b->associateClassSucceeds; }
inline bool AIBinder_isRemote(const AIBinder*) { return false; }
inline AIBinder_DeathRecipient* AIBinder_DeathRecipient_new(void(*onDied)(void*)) {
    auto* r = new AIBinder_DeathRecipient();
    r->onDied = onDied;
    return r;
}
inline void AIBinder_DeathRecipient_setOnUnlinked(AIBinder_DeathRecipient* r, void(*fn)(void*)) { if (r) r->onUnlinked = fn; }
inline void AIBinder_DeathRecipient_delete(AIBinder_DeathRecipient* r) { delete r; }
inline binder_status_t AIBinder_linkToDeath(AIBinder*, AIBinder_DeathRecipient*, void*) { return STATUS_OK; }
binder_status_t AIBinder_prepareTransaction(AIBinder* b, AParcel** in);
binder_status_t AIBinder_transact(AIBinder* b, transaction_code_t code, AParcel** in, AParcel** out, binder_flags_t flags);
