/*
 * SPDX-License-Identifier: Apache-2.0
 * SPDX-FileCopyrightText: 2026 The LineageOS Project
 */

#pragma once
#include <android/binder_ibinder.h>
#include <cstring>
#include <vector>
struct AParcel {
    std::vector<uint8_t> bytes;
    mutable size_t pos = 0;
};
using AParcel_stringAllocator = bool(*)(void*, int32_t, char**);
using AParcel_stringArrayAllocator = bool(*)(void*, int32_t);
using AParcel_stringArrayElementAllocator = bool(*)(void*, size_t, int32_t, char**);
using AParcel_stringArrayElementGetter = const char*(*)(const void*, size_t, int32_t*);
inline void AParcel_delete(AParcel* p) { delete p; }
inline int32_t AParcel_getDataPosition(const AParcel* p) { return static_cast<int32_t>(p->pos); }
inline binder_status_t AParcel_setDataPosition(const AParcel* p, int32_t pos) {
    if (pos < 0) return STATUS_BAD_VALUE;
    p->pos = static_cast<size_t>(pos);
    return STATUS_OK;
}
inline binder_status_t AParcel_writeInt32(AParcel* p, int32_t v) {
    if (p->pos + sizeof(v) > p->bytes.size()) p->bytes.resize(p->pos + sizeof(v));
    std::memcpy(p->bytes.data() + p->pos, &v, sizeof(v));
    p->pos += sizeof(v);
    return STATUS_OK;
}
inline binder_status_t AParcel_readInt32(const AParcel* p, int32_t* v) {
    if (p->pos + sizeof(*v) > p->bytes.size()) return STATUS_BAD_VALUE;
    std::memcpy(v, p->bytes.data() + p->pos, sizeof(*v));
    p->pos += sizeof(*v);
    return STATUS_OK;
}
inline binder_status_t AParcel_writeBool(AParcel* p, bool v) { return AParcel_writeInt32(p, v ? 1 : 0); }
inline binder_status_t AParcel_readBool(const AParcel* p, bool* v) {
    int32_t raw = 0;
    binder_status_t st = AParcel_readInt32(p, &raw);
    if (st != STATUS_OK) return st;
    *v = raw != 0;
    return STATUS_OK;
}
inline binder_status_t AParcel_writeStrongBinder(AParcel* p, AIBinder* b) {
    if (b) AIBinder_incStrong(b);
    uintptr_t raw = reinterpret_cast<uintptr_t>(b);
    if (p->pos + sizeof(raw) > p->bytes.size()) p->bytes.resize(p->pos + sizeof(raw));
    std::memcpy(p->bytes.data() + p->pos, &raw, sizeof(raw));
    p->pos += sizeof(raw);
    return STATUS_OK;
}
inline binder_status_t AParcel_readStrongBinder(const AParcel* p, AIBinder** b) {
    uintptr_t raw = 0;
    if (p->pos + sizeof(raw) > p->bytes.size()) return STATUS_BAD_VALUE;
    std::memcpy(&raw, p->bytes.data() + p->pos, sizeof(raw));
    p->pos += sizeof(raw);
    *b = reinterpret_cast<AIBinder*>(raw);
    return STATUS_OK;
}
inline binder_status_t AParcel_writeString(AParcel* p, const char* s, int32_t len) {
    if (!s || len < 0) return AParcel_writeInt32(p, -1);
    AParcel_writeInt32(p, len);
    if (p->pos + static_cast<size_t>(len) > p->bytes.size()) p->bytes.resize(p->pos + static_cast<size_t>(len));
    if (len > 0) std::memcpy(p->bytes.data() + p->pos, s, static_cast<size_t>(len));
    p->pos += static_cast<size_t>(len);
    return STATUS_OK;
}
inline binder_status_t AParcel_readString(const AParcel* p, void* data, AParcel_stringAllocator alloc) {
    int32_t len = 0;
    binder_status_t st = AParcel_readInt32(p, &len);
    if (st != STATUS_OK) return st;
    if (len < 0) { char* buf = nullptr; return alloc(data, -1, &buf) ? STATUS_OK : STATUS_BAD_VALUE; }
    if (p->pos + static_cast<size_t>(len) > p->bytes.size()) return STATUS_BAD_VALUE;
    char* buf = nullptr;
    if (!alloc(data, len + 1, &buf)) return STATUS_BAD_VALUE;
    if (len > 0) std::memcpy(buf, p->bytes.data() + p->pos, static_cast<size_t>(len));
    p->pos += static_cast<size_t>(len);
    return STATUS_OK;
}
inline binder_status_t AParcel_writeStringArray(AParcel* p, const void* data, int32_t len, AParcel_stringArrayElementGetter getter) {
    AParcel_writeInt32(p, len);
    for (int32_t i = 0; i < len; ++i) {
        int32_t elen = 0;
        const char* str = getter(data, static_cast<size_t>(i), &elen);
        binder_status_t st = AParcel_writeString(p, str, elen);
        if (st != STATUS_OK) return st;
    }
    return STATUS_OK;
}
inline binder_status_t AParcel_readStringArray(const AParcel* p, void* data, AParcel_stringArrayAllocator alloc, AParcel_stringArrayElementAllocator elemAlloc) {
    int32_t len = 0;
    binder_status_t st = AParcel_readInt32(p, &len);
    if (st != STATUS_OK || !alloc(data, len)) return STATUS_BAD_VALUE;
    for (int32_t i = 0; i < len; ++i) {
        int32_t elen = 0;
        st = AParcel_readInt32(p, &elen);
        if (st != STATUS_OK || elen < 0 || p->pos + static_cast<size_t>(elen) > p->bytes.size()) return STATUS_BAD_VALUE;
        char* buf = nullptr;
        if (!elemAlloc(data, static_cast<size_t>(i), elen + 1, &buf)) return STATUS_BAD_VALUE;
        if (elen > 0) std::memcpy(buf, p->bytes.data() + p->pos, static_cast<size_t>(elen));
        p->pos += static_cast<size_t>(elen);
    }
    return STATUS_OK;
}
inline binder_status_t AIBinder_prepareTransaction(AIBinder*, AParcel** in) {
    *in = new AParcel();
    return STATUS_OK;
}
inline binder_status_t AIBinder_transact(AIBinder* b, transaction_code_t code, AParcel** in, AParcel** out, binder_flags_t) {
    AParcel* reply = new AParcel();
    (*in)->pos = 0;
    binder_status_t st = (b && b->cls && b->cls->onTransact) ? b->cls->onTransact(b, code, *in, reply) : STATUS_DEAD_OBJECT;
    delete *in;
    *in = nullptr;
    *out = reply;
    return st;
}
