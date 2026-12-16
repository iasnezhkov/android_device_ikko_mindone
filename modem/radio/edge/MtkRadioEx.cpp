/*
 * SPDX-License-Identifier: Apache-2.0
 * SPDX-FileCopyrightText: 2026 The LineageOS Project
 */

#include "MtkRadioEx.h"
#include <android/binder_parcel.h>
#include <android/binder_stability.h>
#include <android/binder_status.h>
#include <cstring>
#include <string>
#include <vector>

namespace mindone::radio {
namespace {
constexpr transaction_code_t kTxInterfaceVersion = FIRST_CALL_TRANSACTION + 16777214;
constexpr transaction_code_t kTxInterfaceHash = FIRST_CALL_TRANSACTION + 16777213;

struct Node {
    std::shared_ptr<MtkRadioExManager> manager;
};

void* onCreateNode(void* args) { return args; }
void onDestroyNode(void* userData) { delete static_cast<Node*>(userData); }

void* onCreateRemote(void* args) { return args; }
void onDestroyRemote(void*) {}
binder_status_t onRemoteTransact(AIBinder*, transaction_code_t, const AParcel*, AParcel*) {
    return STATUS_UNKNOWN_TRANSACTION;
}

const AIBinder_Class* callbackClass(const char* descriptor) {
    return AIBinder_Class_define(descriptor, onCreateRemote, onDestroyRemote, onRemoteTransact);
}

const AIBinder_Class* imsResponseClass() {
    static const AIBinder_Class* cls = callbackClass("vendor.mediatek.hardware.mtkradioex.ims.IMtkRadioExImsResponse");
    return cls;
}
const AIBinder_Class* imsIndicationClass() {
    static const AIBinder_Class* cls = callbackClass("vendor.mediatek.hardware.mtkradioex.ims.IMtkRadioExImsIndication");
    return cls;
}
const AIBinder_Class* mwiResponseClass() {
    static const AIBinder_Class* cls = callbackClass("vendor.mediatek.hardware.mtkradioex.mwi.IMwiRadioResponse");
    return cls;
}
const AIBinder_Class* mwiIndicationClass() {
    static const AIBinder_Class* cls = callbackClass("vendor.mediatek.hardware.mtkradioex.mwi.IMwiRadioIndication");
    return cls;
}
const AIBinder_Class* voiceResponseClass() {
    static const AIBinder_Class* cls = callbackClass("vendor.mediatek.hardware.mtkradioex.voice.IMtkRadioExVoiceResponse");
    return cls;
}
const AIBinder_Class* voiceIndicationClass() {
    static const AIBinder_Class* cls = callbackClass("vendor.mediatek.hardware.mtkradioex.voice.IMtkRadioExVoiceIndication");
    return cls;
}
const AIBinder_Class* modemResponseClass() {
    static const AIBinder_Class* cls = callbackClass("vendor.mediatek.hardware.mtkradioex.modem.IMtkRadioExModemResponse");
    return cls;
}
const AIBinder_Class* modemIndicationClass() {
    static const AIBinder_Class* cls = callbackClass("vendor.mediatek.hardware.mtkradioex.modem.IMtkRadioExModemIndication");
    return cls;
}

bool stringAlloc(void* data, int32_t length, char** buffer) {
    auto* out = static_cast<std::string*>(data);
    if (length <= 0) {
        out->clear();
        *buffer = nullptr;
        return true;
    }
    out->resize(static_cast<size_t>(length - 1));
    *buffer = out->data();
    return true;
}

bool stringArrayAlloc(void* data, int32_t length) {
    auto* vec = static_cast<std::vector<std::string>*>(data);
    if (length < 0 || length > 256) return false;
    vec->clear();
    vec->resize(static_cast<size_t>(length));
    return true;
}

bool stringArrayElemAlloc(void* data, size_t index, int32_t length, char** buffer) {
    auto* vec = static_cast<std::vector<std::string>*>(data);
    if (index >= vec->size()) return false;
    return stringAlloc(&(*vec)[index], length, buffer);
}

const char* stringArrayElemGet(const void* data, size_t index, int32_t* outLength) {
    const auto* vec = static_cast<const std::vector<std::string>*>(data);
    const std::string& item = (*vec)[index];
    *outLength = static_cast<int32_t>(item.size());
    return item.c_str();
}

binder_status_t readStdString(const AParcel* in, std::string& out) {
    return AParcel_readString(in, &out, stringAlloc);
}

binder_status_t readStdStringVector(const AParcel* in, std::vector<std::string>& out) {
    return AParcel_readStringArray(in, &out, stringArrayAlloc, stringArrayElemAlloc);
}

binder_status_t writeStdString(AParcel* out, const std::string& value) {
    return AParcel_writeString(out, value.c_str(), static_cast<int32_t>(value.size()));
}

binder_status_t writeStdStringVector(AParcel* out, const std::vector<std::string>& values) {
    return AParcel_writeStringArray(out, &values, static_cast<int32_t>(values.size()), stringArrayElemGet);
}

binder_status_t writeRadioResponseInfo(AParcel* p, int32_t serial, int32_t error) {
    binder_status_t st = AParcel_writeInt32(p, 1);
    if (st != STATUS_OK) return st;
    const int32_t start = AParcel_getDataPosition(p);
    st = AParcel_writeInt32(p, 0);
    if (st != STATUS_OK) return st;
    st = AParcel_writeInt32(p, 0);
    if (st != STATUS_OK) return st;
    st = AParcel_writeInt32(p, serial);
    if (st != STATUS_OK) return st;
    st = AParcel_writeInt32(p, error);
    if (st != STATUS_OK) return st;
    const int32_t end = AParcel_getDataPosition(p);
    st = AParcel_setDataPosition(p, start);
    if (st != STATUS_OK) return st;
    st = AParcel_writeInt32(p, end - start);
    if (st != STATUS_OK) return st;
    return AParcel_setDataPosition(p, end);
}

template <typename Writer>
::ndk::ScopedAStatus sendOneway(const BinderRef& target, transaction_code_t tx, Writer&& writer) {
    if (!target) return ::ndk::ScopedAStatus::ok();
    AParcel* in = nullptr;
    AParcel* out = nullptr;
    binder_status_t st = AIBinder_prepareTransaction(target.ptr, &in);
    if (st != STATUS_OK) return ::ndk::ScopedAStatus::fromStatus(st);
    st = writer(in);
    if (st != STATUS_OK) {
        AParcel_delete(in);
        return ::ndk::ScopedAStatus::fromStatus(st);
    }
    st = AIBinder_transact(target.ptr, tx, &in, &out, FLAG_ONEWAY);
    if (out) AParcel_delete(out);
    return st == STATUS_OK ? ::ndk::ScopedAStatus::ok() : ::ndk::ScopedAStatus::fromStatus(st);
}

::ndk::ScopedAStatus sendVoidResponse(const BinderRef& target, transaction_code_t tx, const ResponseInfo& info) {
    return sendOneway(target, tx, [&](AParcel* p) {
        return writeRadioResponseInfo(p, info.serial, static_cast<int32_t>(info.error));
    });
}

::ndk::ScopedAStatus sendIntResponse(const BinderRef& target, transaction_code_t tx, const ResponseInfo& info, int32_t value) {
    return sendOneway(target, tx, [&](AParcel* p) {
        binder_status_t st = writeRadioResponseInfo(p, info.serial, static_cast<int32_t>(info.error));
        if (st != STATUS_OK) return st;
        return AParcel_writeInt32(p, value);
    });
}

void associateCallback(AIBinder*& binder, const AIBinder_Class* cls) {
    if (binder && !AIBinder_associateClass(binder, cls)) {
        AIBinder_decStrong(binder);
        binder = nullptr;
    }
}

binder_status_t skipInt32(const AParcel* in) { int32_t v = 0; return AParcel_readInt32(in, &v); }
binder_status_t skipBool(const AParcel* in) { bool v = false; return AParcel_readBool(in, &v); }
binder_status_t skipString(const AParcel* in) { std::string v; return readStdString(in, v); }
binder_status_t skipStringVector(const AParcel* in) { std::vector<std::string> v; return readStdStringVector(in, v); }

binder_status_t readVoiceUnsupportedClientId(transaction_code_t code, const AParcel* in, int32_t& clientId) {
    binder_status_t st = STATUS_OK;
    switch (code) {
        case 6: case 8:
            break;
        case 13:
            st = skipBool(in);
            break;
        case 14: case 15: case 16: case 17: case 21:
            st = skipInt32(in);
            break;
        case 18:
            st = skipString(in);
            if (st == STATUS_OK) st = skipInt32(in);
            if (st == STATUS_OK) st = skipInt32(in);
            if (st == STATUS_OK) st = skipInt32(in);
            break;
        case 19: case 24:
            st = skipString(in);
            if (st == STATUS_OK) st = skipString(in);
            break;
        case 20:
            st = skipStringVector(in);
            break;
        case 22: case 23:
            st = skipString(in);
            break;
        default:
            clientId = 0;
            return STATUS_OK;
    }
    if (st != STATUS_OK) return st;
    return AParcel_readInt32(in, &clientId);
}

binder_status_t readModemUnsupportedClientId(transaction_code_t code, const AParcel* in, int32_t& clientId) {
    binder_status_t st = STATUS_OK;
    switch (code) {
        case 5:
            break;
        case 12: case 18:
            st = skipInt32(in);
            if (st == STATUS_OK) st = skipString(in);
            break;
        case 15: case 16: case 17: case 19:
            st = skipInt32(in);
            break;
        case 21:
            st = skipString(in);
            if (st == STATUS_OK) st = skipInt32(in);
            if (st == STATUS_OK) st = skipString(in);
            if (st == STATUS_OK) st = skipString(in);
            if (st == STATUS_OK) st = skipInt32(in);
            if (st == STATUS_OK) st = skipString(in);
            break;
        case 23:
            st = skipString(in);
            if (st == STATUS_OK) st = skipString(in);
            if (st == STATUS_OK) st = skipString(in);
            if (st == STATUS_OK) st = skipInt32(in);
            if (st == STATUS_OK) st = skipInt32(in);
            if (st == STATUS_OK) st = skipString(in);
            if (st == STATUS_OK) st = skipString(in);
            if (st == STATUS_OK) st = skipInt32(in);
            if (st == STATUS_OK) st = skipString(in);
            break;
        case 24:
            st = skipString(in);
            if (st == STATUS_OK) st = skipString(in);
            if (st == STATUS_OK) st = skipString(in);
            if (st == STATUS_OK) st = skipString(in);
            break;
        default:
            clientId = 0;
            return STATUS_OK;
    }
    if (st != STATUS_OK) return st;
    return AParcel_readInt32(in, &clientId);
}

::ndk::ScopedAStatus sendStringResponse(const BinderRef& target, transaction_code_t tx, const ResponseInfo& info, const std::string& value) {
    return sendOneway(target, tx, [&](AParcel* p) {
        binder_status_t st = writeRadioResponseInfo(p, info.serial, static_cast<int32_t>(info.error));
        if (st != STATUS_OK) return st;
        return writeStdString(p, value);
    });
}

::ndk::ScopedAStatus sendStringsResponse(const BinderRef& target, transaction_code_t tx, const ResponseInfo& info, const std::vector<std::string>& values) {
    return sendOneway(target, tx, [&](AParcel* p) {
        binder_status_t st = writeRadioResponseInfo(p, info.serial, static_cast<int32_t>(info.error));
        if (st != STATUS_OK) return st;
        return writeStdStringVector(p, values);
    });
}

binder_status_t writeVersion(AParcel* out, int32_t version) {
    binder_status_t st = AParcel_writeInt32(out, 0);
    if (st != STATUS_OK) return st;
    return AParcel_writeInt32(out, version);
}

binder_status_t writeHash(AParcel* out, const char* hash) {
    binder_status_t st = AParcel_writeInt32(out, 0);
    if (st != STATUS_OK) return st;
    return AParcel_writeString(out, hash, static_cast<int32_t>(std::strlen(hash)));
}

std::string mrStringToStd(const mr_string& s) {
    if (!s.len || !s.data) return {};
    return std::string(reinterpret_cast<const char*>(s.data), s.len);
}

binder_status_t onImsDispatch(AIBinder* binder, transaction_code_t code, const AParcel* in, AParcel* out) {
    auto* node = static_cast<Node*>(AIBinder_getUserData(binder));
    return node && node->manager ? node->manager->onImsTransact(code, in, out) : STATUS_DEAD_OBJECT;
}
binder_status_t onVoiceDispatch(AIBinder* binder, transaction_code_t code, const AParcel* in, AParcel* out) {
    auto* node = static_cast<Node*>(AIBinder_getUserData(binder));
    return node && node->manager ? node->manager->onVoiceTransact(code, in, out) : STATUS_DEAD_OBJECT;
}
binder_status_t onModemDispatch(AIBinder* binder, transaction_code_t code, const AParcel* in, AParcel* out) {
    auto* node = static_cast<Node*>(AIBinder_getUserData(binder));
    return node && node->manager ? node->manager->onModemTransact(code, in, out) : STATUS_DEAD_OBJECT;
}
}

MtkRadioExManager::MtkRadioExManager(std::shared_ptr<Edge> edge) : edge_(std::move(edge)) {}
MtkRadioExManager::~MtkRadioExManager() = default;

BinderRef MtkRadioExManager::createImsBinder() {
    static AIBinder_Class* cls = AIBinder_Class_define(kImsDescriptor, onCreateNode, onDestroyNode, onImsDispatch);
    AIBinder* binder = AIBinder_new(cls, new Node{shared_from_this()});
    if (binder) AIBinder_markVintfStability(binder);
    return BinderRef(binder);
}

BinderRef MtkRadioExManager::createVoiceBinder() {
    static AIBinder_Class* cls = AIBinder_Class_define(kVoiceDescriptor, onCreateNode, onDestroyNode, onVoiceDispatch);
    AIBinder* binder = AIBinder_new(cls, new Node{shared_from_this()});
    if (binder) AIBinder_markVintfStability(binder);
    return BinderRef(binder);
}

BinderRef MtkRadioExManager::createModemBinder() {
    static AIBinder_Class* cls = AIBinder_Class_define(kModemDescriptor, onCreateNode, onDestroyNode, onModemDispatch);
    AIBinder* binder = AIBinder_new(cls, new Node{shared_from_this()});
    if (binder) AIBinder_markVintfStability(binder);
    return BinderRef(binder);
}

BinderRef MtkRadioExManager::imsResponse() const {
    std::lock_guard lock(mutex_);
    return imsResp_;
}
BinderRef MtkRadioExManager::imsIndication() const {
    std::lock_guard lock(mutex_);
    return imsInd_;
}
BinderRef MtkRadioExManager::mwiResponse() const {
    std::lock_guard lock(mutex_);
    return mwiResp_;
}
BinderRef MtkRadioExManager::voiceResponse(bool imsClient) const {
    std::lock_guard lock(mutex_);
    if (imsClient) return voiceRespIms_ ? voiceRespIms_ : voiceRespMtk_;
    return voiceRespMtk_ ? voiceRespMtk_ : voiceRespIms_;
}
BinderRef MtkRadioExManager::voiceIndication(bool imsClient) const {
    std::lock_guard lock(mutex_);
    return imsClient ? voiceIndIms_ : voiceIndMtk_;
}
BinderRef MtkRadioExManager::modemResponse(bool imsClient) const {
    std::lock_guard lock(mutex_);
    if (imsClient) return modemRespIms_ ? modemRespIms_ : modemRespMtk_;
    return modemRespMtk_ ? modemRespMtk_ : modemRespIms_;
}

binder_status_t MtkRadioExManager::onImsTransact(transaction_code_t code, const AParcel* in, AParcel* out) {
    if (code == kTxInterfaceVersion) return writeVersion(out, kImsVersion);
    if (code == kTxInterfaceHash) return writeHash(out, kImsHash);
    if (code == 57) return STATUS_OK;
    if (code == 58) {
        AIBinder* resp = nullptr;
        AIBinder* ind = nullptr;
        if (AParcel_readStrongBinder(in, &resp) != STATUS_OK) return STATUS_BAD_VALUE;
        if (AParcel_readStrongBinder(in, &ind) != STATUS_OK) {
            if (resp) AIBinder_decStrong(resp);
            return STATUS_BAD_VALUE;
        }
        associateCallback(resp, imsResponseClass());
        associateCallback(ind, imsIndicationClass());
        std::lock_guard lock(mutex_);
        imsResp_.reset(resp, false);
        imsInd_.reset(ind, false);
        return STATUS_OK;
    }
    if (code == 59) {
        AIBinder* resp = nullptr;
        AIBinder* ind = nullptr;
        if (AParcel_readStrongBinder(in, &resp) != STATUS_OK) return STATUS_BAD_VALUE;
        if (AParcel_readStrongBinder(in, &ind) != STATUS_OK) {
            if (resp) AIBinder_decStrong(resp);
            return STATUS_BAD_VALUE;
        }
        associateCallback(resp, mwiResponseClass());
        associateCallback(ind, mwiIndicationClass());
        std::lock_guard lock(mutex_);
        mwiResp_.reset(resp, false);
        mwiInd_.reset(ind, false);
        return STATUS_OK;
    }
    int32_t serial = 0;
    if (AParcel_readInt32(in, &serial) != STATUS_OK) return STATUS_BAD_VALUE;
    auto target = imsResponse();
    switch (code) {
        case 1: {
            int32_t aid = 0, action = 0, status = 0, clientId = 0;
            if (AParcel_readInt32(in, &aid) != STATUS_OK || AParcel_readInt32(in, &action) != STATUS_OK ||
                AParcel_readInt32(in, &status) != STATUS_OK || AParcel_readInt32(in, &clientId) != STATUS_OK) return STATUS_BAD_VALUE;
            edge_->submitDirect(Service::MtkIms, serial,
                [aid, action, status](mr_runtime rt, uint64_t id) {
                    mr_request req{};
                    req.kind = MR_REQUEST_MODEM_IMS_BEARER_STATE_CONFIRM;
                    req.integer = aid; req.integer2 = action; req.integer3 = status;
                    return mr_submit(rt, id, &req);
                },
                [target](const Snapshot&, const ResponseInfo& info, const mr_value*) { return sendVoidResponse(target, 1, info); });
            return STATUS_OK;
        }
        case 2: {
            int32_t enable = 0, clientId = 0;
            if (AParcel_readInt32(in, &enable) != STATUS_OK || AParcel_readInt32(in, &clientId) != STATUS_OK) return STATUS_BAD_VALUE;
            edge_->submitDirect(Service::MtkIms, serial,
                [enable](mr_runtime rt, uint64_t id) {
                    mr_request req{};
                    req.kind = MR_REQUEST_MODEM_SET_IMS_BEARER_NOTIFICATION;
                    req.boolean = static_cast<uint8_t>(enable != 0);
                    return mr_submit(rt, id, &req);
                },
                [target](const Snapshot&, const ResponseInfo& info, const mr_value*) { return sendVoidResponse(target, 2, info); });
            return STATUS_OK;
        }
        case 11: {
            int32_t clientId = 0;
            if (AParcel_readInt32(in, &clientId) != STATUS_OK) return STATUS_BAD_VALUE;
            edge_->submitDirect(Service::MtkIms, serial,
                [](mr_runtime rt, uint64_t id) {
                    mr_request req{};
                    req.kind = MR_REQUEST_MODEM_QUERY_VOPS_STATUS;
                    return mr_submit(rt, id, &req);
                },
                [target](const Snapshot&, const ResponseInfo& info, const mr_value* value) {
                    const int32_t vops = (info.error == RadioError::NONE && value && value->kind == MR_VALUE_MODEM_INTEGER) ? value->integer : 0;
                    return sendIntResponse(target, 12, info, vops);
                });
            return STATUS_OK;
        }
        case 12: {
            int32_t clientId = 0;
            if (AParcel_readInt32(in, &clientId) != STATUS_OK) return STATUS_BAD_VALUE;
            edge_->submitDirect(Service::MtkIms, serial,
                [](mr_runtime rt, uint64_t id) {
                    mr_request req{};
                    req.kind = MR_REQUEST_MODEM_SET_IMS_REGISTRATION_REPORT;
                    return mr_submit(rt, id, &req);
                },
                [target](const Snapshot&, const ResponseInfo& info, const mr_value*) { return sendVoidResponse(target, 11, info); });
            return STATUS_OK;
        }
        case 24: {
            int32_t callId = 0, mode = 0, clientId = 0;
            if (AParcel_readInt32(in, &callId) != STATUS_OK || AParcel_readInt32(in, &mode) != STATUS_OK ||
                AParcel_readInt32(in, &clientId) != STATUS_OK) return STATUS_BAD_VALUE;
            edge_->submitDirect(Service::MtkIms, serial,
                [callId, mode](mr_runtime rt, uint64_t id) {
                    mr_request req{};
                    req.kind = MR_REQUEST_MODEM_CONTROL_CALL;
                    req.integer = callId; req.integer2 = mode;
                    return mr_submit(rt, id, &req);
                },
                [target](const Snapshot&, const ResponseInfo& info, const mr_value*) { return sendVoidResponse(target, 29, info); });
            return STATUS_OK;
        }
        case 28: {
            int32_t callId = 0, clientId = 0;
            if (AParcel_readInt32(in, &callId) != STATUS_OK || AParcel_readInt32(in, &clientId) != STATUS_OK) return STATUS_BAD_VALUE;
            edge_->submitDirect(Service::MtkIms, serial,
                [callId](mr_runtime rt, uint64_t id) {
                    mr_request req{};
                    req.kind = MR_REQUEST_MODEM_FORCE_RELEASE_CALL;
                    req.integer = callId;
                    return mr_submit(rt, id, &req);
                },
                [target](const Snapshot&, const ResponseInfo& info, const mr_value*) { return sendVoidResponse(target, 28, info); });
            return STATUS_OK;
        }
        case 41: {
            bool volte = false, vilte = false, vowifi = false, viwifi = false, sms = false, eims = false;
            int32_t clientId = 0;
            if (AParcel_readBool(in, &volte) != STATUS_OK || AParcel_readBool(in, &vilte) != STATUS_OK ||
                AParcel_readBool(in, &vowifi) != STATUS_OK || AParcel_readBool(in, &viwifi) != STATUS_OK ||
                AParcel_readBool(in, &sms) != STATUS_OK || AParcel_readBool(in, &eims) != STATUS_OK ||
                AParcel_readInt32(in, &clientId) != STATUS_OK) return STATUS_BAD_VALUE;
            edge_->submitDirect(Service::MtkIms, serial,
                [volte, vilte, vowifi, viwifi, sms, eims](mr_runtime rt, uint64_t id) {
                    mr_request req{};
                    req.kind = MR_REQUEST_MODEM_SET_IMS_CFG;
                    req.ims_config = {static_cast<uint8_t>(volte), static_cast<uint8_t>(vilte),
                        static_cast<uint8_t>(vowifi), static_cast<uint8_t>(viwifi),
                        static_cast<uint8_t>(sms), static_cast<uint8_t>(eims)};
                    return mr_submit(rt, id, &req);
                },
                [target](const Snapshot&, const ResponseInfo& info, const mr_value*) { return sendVoidResponse(target, 35, info); });
            return STATUS_OK;
        }
        case 43: {
            int32_t profile = 0, clientId = 0;
            if (AParcel_readInt32(in, &profile) != STATUS_OK || AParcel_readInt32(in, &clientId) != STATUS_OK) return STATUS_BAD_VALUE;
            edge_->submitDirect(Service::MtkIms, serial,
                [profile](mr_runtime rt, uint64_t id) {
                    mr_request req{};
                    req.kind = MR_REQUEST_MODEM_SET_WFC_PROFILE;
                    req.integer = profile;
                    return mr_submit(rt, id, &req);
                },
                [target](const Snapshot&, const ResponseInfo& info, const mr_value*) { return sendVoidResponse(target, 42, info); });
            return STATUS_OK;
        }
        case 47: {
            int32_t state = 0, clientId = 0;
            if (AParcel_readInt32(in, &state) != STATUS_OK || AParcel_readInt32(in, &clientId) != STATUS_OK) return STATUS_BAD_VALUE;
            auto mwiTarget = mwiResponse();
            edge_->submitDirect(Service::MtkIms, serial,
                [state](mr_runtime rt, uint64_t id) {
                    mr_request req{};
                    req.kind = MR_REQUEST_MODEM_NOTIFY_EPDG_SCREEN_STATE;
                    req.integer = state;
                    return mr_submit(rt, id, &req);
                },
                [mwiTarget](const Snapshot&, const ResponseInfo& info, const mr_value*) { return sendVoidResponse(mwiTarget, 2, info); });
            return STATUS_OK;
        }
        case 53: {
            std::string ifname;
            int32_t enabled = 0, flight = 0, clientId = 0;
            if (readStdString(in, ifname) != STATUS_OK || AParcel_readInt32(in, &enabled) != STATUS_OK ||
                AParcel_readInt32(in, &flight) != STATUS_OK || AParcel_readInt32(in, &clientId) != STATUS_OK) return STATUS_BAD_VALUE;
            auto mwiTarget = mwiResponse();
            edge_->submitDirect(Service::MtkIms, serial,
                [ifname, enabled, flight](mr_runtime rt, uint64_t id) {
                    mr_request req{};
                    req.kind = MR_REQUEST_MODEM_SET_WIFI_ENABLED;
                    req.text = {reinterpret_cast<const uint8_t*>(ifname.data()), static_cast<uint32_t>(ifname.size())};
                    req.integer = enabled; req.integer2 = flight;
                    return mr_submit(rt, id, &req);
                },
                [mwiTarget](const Snapshot&, const ResponseInfo& info, const mr_value*) { return sendVoidResponse(mwiTarget, 8, info); });
            return STATUS_OK;
        }
        case 56: {
            int32_t rssi = 0, snr = 0, clientId = 0;
            if (AParcel_readInt32(in, &rssi) != STATUS_OK || AParcel_readInt32(in, &snr) != STATUS_OK ||
                AParcel_readInt32(in, &clientId) != STATUS_OK) return STATUS_BAD_VALUE;
            auto mwiTarget = mwiResponse();
            edge_->submitDirect(Service::MtkIms, serial,
                [rssi, snr](mr_runtime rt, uint64_t id) {
                    mr_request req{};
                    req.kind = MR_REQUEST_MODEM_SET_WIFI_SIGNAL_LEVEL;
                    req.integer = rssi; req.integer2 = snr;
                    return mr_submit(rt, id, &req);
                },
                [mwiTarget](const Snapshot&, const ResponseInfo& info, const mr_value*) { return sendVoidResponse(mwiTarget, 11, info); });
            return STATUS_OK;
        }
        default: {
            if (code >= 46 && code <= 55) {
                auto mwiTarget = mwiResponse();
                const transaction_code_t mwiRespTx = code - 45;
                if (code == 46) {
                    edge_->completeLocal(Service::MtkIms, serial, RadioError::REQUEST_NOT_SUPPORTED,
                        [mwiTarget](const Snapshot&, const ResponseInfo& info, const mr_value*) {
                            return sendIntResponse(mwiTarget, 1, info, 0);
                        });
                } else {
                    edge_->completeLocal(Service::MtkIms, serial, RadioError::REQUEST_NOT_SUPPORTED,
                        [mwiTarget, mwiRespTx](const Snapshot&, const ResponseInfo& info, const mr_value*) {
                            return sendVoidResponse(mwiTarget, mwiRespTx, info);
                        });
                }
                return STATUS_OK;
            }
            if (code == 44) {
                edge_->completeLocal(Service::MtkIms, serial, RadioError::REQUEST_NOT_SUPPORTED,
                    [target](const Snapshot&, const ResponseInfo& info, const mr_value*) {
                        return sendStringResponse(target, 36, info, "");
                    });
                return STATUS_OK;
            }
            transaction_code_t respTx = 0;
            switch (code) {
                case 13: respTx = 14; break;
                case 14: respTx = 15; break;
                case 15: respTx = 13; break;
                case 16: respTx = 16; break;
                case 18: respTx = 18; break;
                case 19: respTx = 21; break;
                case 21: respTx = 19; break;
                case 22: respTx = 20; break;
                case 23: respTx = 27; break;
                case 25: respTx = 30; break;
                case 26: respTx = 23; break;
                case 27: respTx = 26; break;
                case 29: respTx = 24; break;
                case 30: respTx = 25; break;
                case 31: respTx = 34; break;
                case 32: respTx = 33; break;
                case 33: respTx = 31; break;
                case 34: respTx = 32; break;
                case 39: respTx = 37; break;
                case 40: respTx = 39; break;
                case 42: respTx = 43; break;
                case 60: respTx = 46; break;
                default: break;
            }
            if (respTx != 0) {
                edge_->completeLocal(Service::MtkIms, serial, RadioError::REQUEST_NOT_SUPPORTED,
                    [target, respTx](const Snapshot&, const ResponseInfo& info, const mr_value*) {
                        return sendVoidResponse(target, respTx, info);
                    });
            }
            return STATUS_OK;
        }
    }
}

binder_status_t MtkRadioExManager::onVoiceTransact(transaction_code_t code, const AParcel* in, AParcel* out) {
    if (code == kTxInterfaceVersion) return writeVersion(out, kVoiceVersion);
    if (code == kTxInterfaceHash) return writeHash(out, kVoiceHash);
    if (code == 25) return STATUS_OK;
    if (code == 26 || code == 27) {
        AIBinder* resp = nullptr;
        AIBinder* ind = nullptr;
        if (AParcel_readStrongBinder(in, &resp) != STATUS_OK) return STATUS_BAD_VALUE;
        if (AParcel_readStrongBinder(in, &ind) != STATUS_OK) {
            if (resp) AIBinder_decStrong(resp);
            return STATUS_BAD_VALUE;
        }
        associateCallback(resp, voiceResponseClass());
        associateCallback(ind, voiceIndicationClass());
        std::lock_guard lock(mutex_);
        if (code == 26) {
            voiceRespMtk_.reset(resp, false);
            voiceIndMtk_.reset(ind, false);
        } else {
            voiceRespIms_.reset(resp, false);
            voiceIndIms_.reset(ind, false);
        }
        return STATUS_OK;
    }
    int32_t serial = 0;
    if (AParcel_readInt32(in, &serial) != STATUS_OK) return STATUS_BAD_VALUE;
    switch (code) {
        case 1: {
            int32_t clientId = 0;
            if (AParcel_readInt32(in, &clientId) != STATUS_OK) return STATUS_BAD_VALUE;
            auto target = voiceResponse(clientId == 1);
            edge_->submitDirect(Service::MtkVoice, serial,
                [](mr_runtime rt, uint64_t id) {
                    mr_request req{};
                    req.kind = MR_REQUEST_MODEM_HANGUP_ALL;
                    return mr_submit(rt, id, &req);
                },
                [target](const Snapshot&, const ResponseInfo& info, const mr_value*) { return sendVoidResponse(target, 1, info); });
            return STATUS_OK;
        }
        case 2: {
            int32_t callId = 0, reason = 0, clientId = 0;
            if (AParcel_readInt32(in, &callId) != STATUS_OK || AParcel_readInt32(in, &reason) != STATUS_OK ||
                AParcel_readInt32(in, &clientId) != STATUS_OK) return STATUS_BAD_VALUE;
            auto target = voiceResponse(clientId == 1);
            edge_->submitDirect(Service::MtkVoice, serial,
                [callId, reason](mr_runtime rt, uint64_t id) {
                    mr_request req{};
                    req.kind = MR_REQUEST_MODEM_HANGUP_WITH_REASON;
                    req.integer = callId; req.integer2 = reason;
                    return mr_submit(rt, id, &req);
                },
                [target](const Snapshot&, const ResponseInfo& info, const mr_value*) { return sendVoidResponse(target, 2, info); });
            return STATUS_OK;
        }
        case 12: {
            int32_t mode = 0, callId = 0, seqNumber = 0, cause = 0, clientId = 0;
            if (AParcel_readInt32(in, &mode) != STATUS_OK || AParcel_readInt32(in, &callId) != STATUS_OK ||
                AParcel_readInt32(in, &seqNumber) != STATUS_OK || AParcel_readInt32(in, &cause) != STATUS_OK ||
                AParcel_readInt32(in, &clientId) != STATUS_OK) return STATUS_BAD_VALUE;
            auto target = voiceResponse(clientId == 1);
            edge_->submitDirect(Service::MtkVoice, serial,
                [mode, callId, seqNumber, cause](mr_runtime rt, uint64_t id) {
                    mr_request req{};
                    req.kind = MR_REQUEST_MODEM_SET_CALL_INDICATION;
                    req.integer = mode; req.integer2 = callId; req.integer3 = seqNumber; req.integer4 = cause;
                    return mr_submit(rt, id, &req);
                },
                [target](const Snapshot&, const ResponseInfo& info, const mr_value*) { return sendVoidResponse(target, 11, info); });
            return STATUS_OK;
        }
        default: {
            transaction_code_t respTx = 0;
            switch (code) {
                case 6: respTx = 6; break;
                case 8: respTx = 8; break;
                case 13: respTx = 12; break;
                case 14: respTx = 13; break;
                case 15: respTx = 14; break;
                case 16: respTx = 15; break;
                case 17: respTx = 16; break;
                case 18: respTx = 17; break;
                case 19: respTx = 18; break;
                case 20: respTx = 19; break;
                case 21: respTx = 20; break;
                case 22: respTx = 21; break;
                case 23: respTx = 22; break;
                case 24: respTx = 23; break;
                default: break;
            }
            if (respTx != 0) {
                int32_t clientId = 0;
                if (readVoiceUnsupportedClientId(code, in, clientId) != STATUS_OK) return STATUS_BAD_VALUE;
                auto target = voiceResponse(clientId == 1);
                edge_->completeLocal(Service::MtkVoice, serial, RadioError::REQUEST_NOT_SUPPORTED,
                    [target, respTx](const Snapshot&, const ResponseInfo& info, const mr_value*) {
                        return sendVoidResponse(target, respTx, info);
                    });
            }
            return STATUS_OK;
        }
    }
}

binder_status_t MtkRadioExManager::onModemTransact(transaction_code_t code, const AParcel* in, AParcel* out) {
    if (code == kTxInterfaceVersion) return writeVersion(out, kModemVersion);
    if (code == kTxInterfaceHash) return writeHash(out, kModemHash);
    if (code == 25) return STATUS_OK;
    if (code == 26 || code == 27) {
        AIBinder* resp = nullptr;
        AIBinder* ind = nullptr;
        if (AParcel_readStrongBinder(in, &resp) != STATUS_OK) return STATUS_BAD_VALUE;
        if (AParcel_readStrongBinder(in, &ind) != STATUS_OK) {
            if (resp) AIBinder_decStrong(resp);
            return STATUS_BAD_VALUE;
        }
        associateCallback(resp, modemResponseClass());
        associateCallback(ind, modemIndicationClass());
        std::lock_guard lock(mutex_);
        if (code == 26) {
            modemRespMtk_.reset(resp, false);
            modemIndMtk_.reset(ind, false);
        } else {
            modemRespIms_.reset(resp, false);
            modemIndIms_.reset(ind, false);
        }
        return STATUS_OK;
    }
    if (code >= 28 && code <= 34) return STATUS_OK;
    int32_t serial = 0;
    if (AParcel_readInt32(in, &serial) != STATUS_OK) return STATUS_BAD_VALUE;
    switch (code) {
        case 11: {
            std::vector<std::string> strings;
            int32_t clientId = 0;
            if (readStdStringVector(in, strings) != STATUS_OK || AParcel_readInt32(in, &clientId) != STATUS_OK) return STATUS_BAD_VALUE;
            auto target = modemResponse(clientId == 1);
            edge_->submitDirect(Service::MtkModem, serial,
                [strings](mr_runtime rt, uint64_t id) {
                    std::vector<mr_string> wire;
                    wire.reserve(strings.size());
                    for (const auto& s : strings) {
                        wire.push_back({reinterpret_cast<const uint8_t*>(s.data()), static_cast<uint32_t>(s.size())});
                    }
                    mr_request req{};
                    req.kind = MR_REQUEST_MODEM_SEND_OEM_HOOK_STRINGS;
                    req.strings_data = wire.empty() ? nullptr : wire.data();
                    req.strings_len = static_cast<uint32_t>(wire.size());
                    return mr_submit(rt, id, &req);
                },
                [target](const Snapshot&, const ResponseInfo& info, const mr_value* value) {
                    std::vector<std::string> lines;
                    if (info.error == RadioError::NONE && value && value->kind == MR_VALUE_MODEM_STRINGS && value->strings_data) {
                        lines.reserve(value->strings_len);
                        for (uint32_t i = 0; i < value->strings_len; ++i) {
                            lines.push_back(mrStringToStd(value->strings_data[i]));
                        }
                    }
                    return sendStringsResponse(target, 7, info, lines);
                });
            return STATUS_OK;
        }
        case 14: {
            bool powerOn = false;
            int32_t clientId = 0;
            if (AParcel_readBool(in, &powerOn) != STATUS_OK || AParcel_readInt32(in, &clientId) != STATUS_OK) return STATUS_BAD_VALUE;
            auto target = modemResponse(clientId == 1);
            edge_->submitDirect(Service::MtkModem, serial,
                [powerOn](mr_runtime rt, uint64_t id) {
                    mr_request req{};
                    req.kind = MR_REQUEST_MODEM_SET_MODEM_POWER;
                    req.boolean = static_cast<uint8_t>(powerOn);
                    return mr_submit(rt, id, &req);
                },
                [target](const Snapshot&, const ResponseInfo& info, const mr_value*) { return sendVoidResponse(target, 9, info); });
            return STATUS_OK;
        }
        case 22: {
            std::string ifname;
            int32_t enabled = 0, clientId = 0;
            if (readStdString(in, ifname) != STATUS_OK || AParcel_readInt32(in, &enabled) != STATUS_OK ||
                AParcel_readInt32(in, &clientId) != STATUS_OK) return STATUS_BAD_VALUE;
            auto target = modemResponse(clientId == 1);
            edge_->submitDirect(Service::MtkModem, serial,
                [ifname, enabled](mr_runtime rt, uint64_t id) {
                    mr_request req{};
                    req.kind = MR_REQUEST_MODEM_SET_WIFI_ENABLED;
                    req.text = {reinterpret_cast<const uint8_t*>(ifname.data()), static_cast<uint32_t>(ifname.size())};
                    req.integer = enabled; req.integer2 = 0;
                    return mr_submit(rt, id, &req);
                },
                [target](const Snapshot&, const ResponseInfo& info, const mr_value*) { return sendVoidResponse(target, 16, info); });
            return STATUS_OK;
        }
        default: {
            transaction_code_t respTx = 0;
            switch (code) {
                case 5: respTx = 3; break;
                case 12: respTx = 8; break;
                case 15: respTx = 10; break;
                case 16: respTx = 11; break;
                case 17: respTx = 12; break;
                case 18: respTx = 13; break;
                case 19: respTx = 14; break;
                case 21: respTx = 15; break;
                case 23: respTx = 17; break;
                case 24: respTx = 18; break;
                default: break;
            }
            if (respTx != 0) {
                int32_t clientId = 0;
                if (readModemUnsupportedClientId(code, in, clientId) != STATUS_OK) return STATUS_BAD_VALUE;
                auto target = modemResponse(clientId == 1);
                edge_->completeLocal(Service::MtkModem, serial, RadioError::REQUEST_NOT_SUPPORTED,
                    [target, respTx](const Snapshot&, const ResponseInfo& info, const mr_value*) {
                        return sendVoidResponse(target, respTx, info);
                    });
            }
            return STATUS_OK;
        }
    }
}

void MtkRadioExManager::onIndication(const mr_indication& indication) {
    switch (indication.kind) {
        case MR_INDICATION_IMS_REGISTRATION_INFO: {
            auto target = imsIndication();
            const int32_t regInfo = indication.boolean ? 1 : 0;
            const int32_t extInfo = static_cast<int32_t>(indication.ext_info);
            static_cast<void>(sendOneway(target, 14, [&](AParcel* p) {
                binder_status_t st = AParcel_writeInt32(p, 0);
                if (st != STATUS_OK) return st;
                st = AParcel_writeInt32(p, regInfo);
                if (st != STATUS_OK) return st;
                return AParcel_writeInt32(p, extInfo);
            }));
            break;
        }
        case MR_INDICATION_IMS_BEARER_INIT: {
            auto target = imsIndication();
            static_cast<void>(sendOneway(target, 2, [](AParcel* p) { return AParcel_writeInt32(p, 0); }));
            break;
        }
        case MR_INDICATION_IMS_BEARER_STATE_NOTIFY: {
            auto target = imsIndication();
            const int32_t aid = indication.integer;
            const int32_t action = indication.integer2;
            const std::string capability = mrStringToStd(indication.text);
            static_cast<void>(sendOneway(target, 1, [&](AParcel* p) {
                binder_status_t st = AParcel_writeInt32(p, 0);
                if (st != STATUS_OK) return st;
                st = AParcel_writeInt32(p, aid);
                if (st != STATUS_OK) return st;
                st = AParcel_writeInt32(p, action);
                if (st != STATUS_OK) return st;
                return writeStdString(p, capability);
            }));
            break;
        }
        case MR_INDICATION_CALL_INFO: {
            auto target = imsIndication();
            std::vector<std::string> fields;
            if (indication.strings_data) {
                fields.reserve(indication.strings_len);
                for (uint32_t i = 0; i < indication.strings_len; ++i) {
                    fields.push_back(mrStringToStd(indication.strings_data[i]));
                }
            }
            static_cast<void>(sendOneway(target, 29, [&](AParcel* p) {
                binder_status_t st = AParcel_writeInt32(p, 0);
                if (st != STATUS_OK) return st;
                return writeStdStringVector(p, fields);
            }));
            break;
        }
        case MR_INDICATION_INCOMING_CALL: {
            const std::string callId = mrStringToStd(indication.incoming_call.call_id);
            const std::string number = mrStringToStd(indication.incoming_call.number);
            const std::string toa = mrStringToStd(indication.incoming_call.toa);
            const std::string callMode = mrStringToStd(indication.incoming_call.call_mode);
            const std::string seqNo = mrStringToStd(indication.incoming_call.seq_no);
            const std::string redirect = mrStringToStd(indication.incoming_call.redirect_number);
            const std::string toNumber = mrStringToStd(indication.incoming_call.to_number);
            for (bool imsClient : {false, true}) {
                auto target = voiceIndication(imsClient);
                static_cast<void>(sendOneway(target, 8, [&](AParcel* p) {
                    binder_status_t st = AParcel_writeInt32(p, 0);
                    if (st != STATUS_OK) return st;
                    st = AParcel_writeInt32(p, 1);
                    if (st != STATUS_OK) return st;
                    const int32_t start = AParcel_getDataPosition(p);
                    st = AParcel_writeInt32(p, 0);
                    if (st != STATUS_OK) return st;
                    for (const auto* s : {&callId, &number, &toa, &callMode, &seqNo, &redirect, &toNumber}) {
                        st = writeStdString(p, *s);
                        if (st != STATUS_OK) return st;
                    }
                    const int32_t end = AParcel_getDataPosition(p);
                    st = AParcel_setDataPosition(p, start);
                    if (st != STATUS_OK) return st;
                    st = AParcel_writeInt32(p, end - start);
                    if (st != STATUS_OK) return st;
                    return AParcel_setDataPosition(p, end);
                }));
            }
            break;
        }
        default: break;
    }
}
}
