/*
 * SPDX-License-Identifier: Apache-2.0
 * SPDX-FileCopyrightText: 2026 The LineageOS Project
 */

#pragma once
#include "Edge.h"
#include "mindone_radio.h"
#include <android/binder_ibinder.h>
#include <cstdint>
#include <memory>
#include <mutex>

namespace mindone::radio {
struct BinderRef {
    AIBinder* ptr = nullptr;
    BinderRef() = default;
    explicit BinderRef(AIBinder* raw) : ptr(raw) {}
    BinderRef(const BinderRef& other) : ptr(other.ptr) {
        if (ptr) AIBinder_incStrong(ptr);
    }
    BinderRef(BinderRef&& other) noexcept : ptr(other.ptr) { other.ptr = nullptr; }
    BinderRef& operator=(const BinderRef& other) {
        if (this == &other) return *this;
        reset(other.ptr, true);
        return *this;
    }
    BinderRef& operator=(BinderRef&& other) noexcept {
        if (this == &other) return *this;
        reset(other.ptr, false);
        other.ptr = nullptr;
        return *this;
    }
    ~BinderRef() { reset(nullptr, false); }
    void reset(AIBinder* next, bool inc) {
        if (inc && next) AIBinder_incStrong(next);
        if (ptr) AIBinder_decStrong(ptr);
        ptr = next;
    }
    explicit operator bool() const { return ptr != nullptr; }
};

class MtkRadioExManager : public std::enable_shared_from_this<MtkRadioExManager> {
public:
    explicit MtkRadioExManager(std::shared_ptr<Edge> edge);
    ~MtkRadioExManager();
    BinderRef createImsBinder();
    BinderRef createVoiceBinder();
    BinderRef createModemBinder();
    void onIndication(const mr_indication& indication);
    static constexpr const char* kImsDescriptor = "vendor.mediatek.hardware.mtkradioex.ims.IMtkRadioExIms";
    static constexpr const char* kVoiceDescriptor = "vendor.mediatek.hardware.mtkradioex.voice.IMtkRadioExVoice";
    static constexpr const char* kModemDescriptor = "vendor.mediatek.hardware.mtkradioex.modem.IMtkRadioExModem";
    static constexpr int32_t kImsVersion = 3;
    static constexpr int32_t kVoiceVersion = 1;
    static constexpr int32_t kModemVersion = 5;
    static constexpr const char* kImsHash = "b6191c55369c4d5d70b8158a8e4c34dc461825de";
    static constexpr const char* kVoiceHash = "6fb707faf11116647ab6b8daa3ee47c2662abaa2";
    static constexpr const char* kModemHash = "343450221c89bcee3b0e260bb10c69390c3cb226";
    binder_status_t onImsTransact(transaction_code_t code, const AParcel* in, AParcel* out);
    binder_status_t onVoiceTransact(transaction_code_t code, const AParcel* in, AParcel* out);
    binder_status_t onModemTransact(transaction_code_t code, const AParcel* in, AParcel* out);
private:
    BinderRef imsResponse() const;
    BinderRef imsIndication() const;
    BinderRef mwiResponse() const;
    BinderRef voiceResponse(bool imsClient) const;
    BinderRef voiceIndication(bool imsClient) const;
    BinderRef modemResponse(bool imsClient) const;
    std::shared_ptr<Edge> edge_;
    mutable std::mutex mutex_;
    BinderRef imsResp_;
    BinderRef imsInd_;
    BinderRef mwiResp_;
    BinderRef mwiInd_;
    BinderRef voiceRespMtk_;
    BinderRef voiceIndMtk_;
    BinderRef voiceRespIms_;
    BinderRef voiceIndIms_;
    BinderRef modemRespMtk_;
    BinderRef modemIndMtk_;
    BinderRef modemRespIms_;
    BinderRef modemIndIms_;
};
}
