/*
 * SPDX-License-Identifier: Apache-2.0
 * SPDX-FileCopyrightText: 2026 The LineageOS Project
 */

#include "MtkRadioEx.h"
#include <android/binder_parcel.h>
#include <cassert>
#include <cstring>
#include <iostream>
#include <string>
#include <vector>

using namespace mindone::radio;

static mr_request g_last_req{};
static std::string g_last_text;
static std::vector<std::string> g_last_strings;
static int g_submit_count = 0;

extern "C" int32_t mr_submit(mr_runtime runtime, uint64_t id, const mr_request* req) {
    assert(runtime == 11 && id == 1);
    g_last_req = *req;
    g_last_text.clear();
    if (req->text.data && req->text.len) {
        g_last_text.assign(reinterpret_cast<const char*>(req->text.data), req->text.len);
    }
    g_last_strings.clear();
    if (req->strings_data && req->strings_len) {
        for (uint32_t i = 0; i < req->strings_len; ++i) {
            const auto& s = req->strings_data[i];
            g_last_strings.emplace_back(s.data ? reinterpret_cast<const char*>(s.data) : "", s.len);
        }
    }
    ++g_submit_count;
    return MR_OK;
}

struct RecordedTx {
    AIBinder* target = nullptr;
    transaction_code_t code = 0;
    std::vector<uint8_t> data;
};

static std::vector<RecordedTx> g_sent;

static binder_status_t recordCallbackTx(AIBinder* binder, transaction_code_t code, const AParcel* in, AParcel*) {
    g_sent.push_back({binder, code, in->bytes});
    return STATUS_OK;
}

static bool allocStr(void* data, int32_t len, char** buf) {
    auto* s = static_cast<std::string*>(data);
    if (len <= 0) { s->clear(); *buf = nullptr; return true; }
    s->resize(static_cast<size_t>(len - 1));
    *buf = s->data();
    return true;
}

static std::string readStr(AParcel& p) {
    std::string out;
    assert(AParcel_readString(&p, &out, allocStr) == STATUS_OK);
    return out;
}

static int32_t readI32(AParcel& p) {
    int32_t v = 0;
    assert(AParcel_readInt32(&p, &v) == STATUS_OK);
    return v;
}

static void assertResponseHeader(AParcel& p, int32_t expectedSerial, int32_t expectedError) {
    assert(readI32(p) == 1);
    const int32_t size = readI32(p);
    assert(size == 16);
    assert(readI32(p) == 0);
    assert(readI32(p) == expectedSerial);
    assert(readI32(p) == expectedError);
}

static mr_string toMr(const std::string& s) {
    return {reinterpret_cast<const uint8_t*>(s.data()), static_cast<uint32_t>(s.size())};
}

int main() {
    auto edge = std::make_shared<Edge>();
    auto mgr = std::make_shared<MtkRadioExManager>(edge);
    auto imsBinder = mgr->createImsBinder();
    auto voiceBinder = mgr->createVoiceBinder();
    auto modemBinder = mgr->createModemBinder();
    assert(imsBinder && voiceBinder && modemBinder);
    assert(imsBinder.ptr->vintfStable && voiceBinder.ptr->vintfStable && modemBinder.ptr->vintfStable);

    static AIBinder_Class* mockCbClass = AIBinder_Class_define("mock.callback", [](void* a) { return a; }, [](void*) {}, recordCallbackTx);
    auto makeCb = [&]() { return BinderRef(AIBinder_new(mockCbClass, nullptr)); };
    auto imsResp = makeCb();
    auto imsInd = makeCb();
    auto mwiResp = makeCb();
    auto mwiInd = makeCb();
    auto voiceRespMtk = makeCb();
    auto voiceIndMtk = makeCb();
    auto voiceRespIms = makeCb();
    auto voiceIndIms = makeCb();
    auto modemRespMtk = makeCb();
    auto modemIndMtk = makeCb();
    auto modemResp = makeCb();
    auto modemInd = makeCb();

    auto checkVersionHash = [](AIBinder* b, int32_t expectedVer, const char* expectedHash) {
        AParcel in{}, out{};
        assert(b->cls->onTransact(b, FIRST_CALL_TRANSACTION + 16777214, &in, &out) == STATUS_OK);
        out.pos = 0;
        assert(readI32(out) == 0 && readI32(out) == expectedVer);
        AParcel outH{};
        assert(b->cls->onTransact(b, FIRST_CALL_TRANSACTION + 16777213, &in, &outH) == STATUS_OK);
        outH.pos = 0;
        assert(readI32(outH) == 0 && readStr(outH) == expectedHash);
    };
    checkVersionHash(imsBinder.ptr, MtkRadioExManager::kImsVersion, MtkRadioExManager::kImsHash);
    checkVersionHash(voiceBinder.ptr, MtkRadioExManager::kVoiceVersion, MtkRadioExManager::kVoiceHash);
    checkVersionHash(modemBinder.ptr, MtkRadioExManager::kModemVersion, MtkRadioExManager::kModemHash);

    auto registerPair = [](AIBinder* b, transaction_code_t code, AIBinder* r, AIBinder* i) {
        AParcel in{}, out{};
        assert(AParcel_writeStrongBinder(&in, r) == STATUS_OK);
        assert(AParcel_writeStrongBinder(&in, i) == STATUS_OK);
        in.pos = 0;
        assert(b->cls->onTransact(b, code, &in, &out) == STATUS_OK);
    };
    registerPair(imsBinder.ptr, 58, imsResp.ptr, imsInd.ptr);
    registerPair(imsBinder.ptr, 59, mwiResp.ptr, mwiInd.ptr);
    registerPair(voiceBinder.ptr, 26, voiceRespMtk.ptr, voiceIndMtk.ptr);
    registerPair(voiceBinder.ptr, 27, voiceRespIms.ptr, voiceIndIms.ptr);
    registerPair(modemBinder.ptr, 26, modemRespMtk.ptr, modemIndMtk.ptr);
    registerPair(modemBinder.ptr, 27, modemResp.ptr, modemInd.ptr);

    {
        AParcel in{}, out{};
        assert(AParcel_writeInt32(&in, 101) == STATUS_OK);
        assert(AParcel_writeBool(&in, true) == STATUS_OK);
        assert(AParcel_writeBool(&in, false) == STATUS_OK);
        assert(AParcel_writeBool(&in, true) == STATUS_OK);
        assert(AParcel_writeBool(&in, false) == STATUS_OK);
        assert(AParcel_writeBool(&in, true) == STATUS_OK);
        assert(AParcel_writeBool(&in, true) == STATUS_OK);
        assert(AParcel_writeInt32(&in, 1) == STATUS_OK);
        in.pos = 0;
        g_sent.clear();
        assert(imsBinder.ptr->cls->onTransact(imsBinder.ptr, 41, &in, &out) == STATUS_OK);
        assert(g_last_req.kind == MR_REQUEST_MODEM_SET_IMS_CFG);
        assert(g_last_req.ims_config.volte == 1 && g_last_req.ims_config.vilte == 0 && g_last_req.ims_config.vowifi == 1);
        assert(g_sent.size() == 1 && g_sent[0].target == imsResp.ptr && g_sent[0].code == 35);
        AParcel p{}; p.bytes = g_sent[0].data;
        assertResponseHeader(p, 101, 0);
    }

    {
        AParcel in{}, out{};
        assert(AParcel_writeInt32(&in, 102) == STATUS_OK);
        assert(AParcel_writeInt32(&in, 1) == STATUS_OK);
        in.pos = 0;
        g_sent.clear();
        assert(imsBinder.ptr->cls->onTransact(imsBinder.ptr, 12, &in, &out) == STATUS_OK);
        assert(g_last_req.kind == MR_REQUEST_MODEM_SET_IMS_REGISTRATION_REPORT);
        assert(g_sent.size() == 1 && g_sent[0].code == 11);
    }

    {
        mr_value vops{};
        vops.kind = MR_VALUE_MODEM_INTEGER;
        vops.integer = 1;
        edge->nextValue = &vops;
        AParcel in{}, out{};
        assert(AParcel_writeInt32(&in, 103) == STATUS_OK);
        assert(AParcel_writeInt32(&in, 1) == STATUS_OK);
        in.pos = 0;
        g_sent.clear();
        assert(imsBinder.ptr->cls->onTransact(imsBinder.ptr, 11, &in, &out) == STATUS_OK);
        edge->nextValue = nullptr;
        assert(g_last_req.kind == MR_REQUEST_MODEM_QUERY_VOPS_STATUS);
        assert(g_sent.size() == 1 && g_sent[0].code == 12);
        AParcel p{}; p.bytes = g_sent[0].data;
        assertResponseHeader(p, 103, 0);
        assert(readI32(p) == 1);
    }

    {
        AParcel in{}, out{};
        assert(AParcel_writeInt32(&in, 104) == STATUS_OK);
        assert(AParcel_writeInt32(&in, 2) == STATUS_OK);
        assert(AParcel_writeInt32(&in, 1) == STATUS_OK);
        in.pos = 0;
        g_sent.clear();
        assert(imsBinder.ptr->cls->onTransact(imsBinder.ptr, 43, &in, &out) == STATUS_OK);
        assert(g_last_req.kind == MR_REQUEST_MODEM_SET_WFC_PROFILE && g_last_req.integer == 2);
        assert(g_sent.size() == 1 && g_sent[0].code == 42);
    }

    {
        AParcel in{}, out{};
        assert(AParcel_writeInt32(&in, 105) == STATUS_OK);
        assert(AParcel_writeInt32(&in, 1) == STATUS_OK);
        assert(AParcel_writeInt32(&in, 1) == STATUS_OK);
        assert(AParcel_writeInt32(&in, 0) == STATUS_OK);
        assert(AParcel_writeInt32(&in, 1) == STATUS_OK);
        in.pos = 0;
        g_sent.clear();
        assert(imsBinder.ptr->cls->onTransact(imsBinder.ptr, 1, &in, &out) == STATUS_OK);
        assert(g_last_req.kind == MR_REQUEST_MODEM_IMS_BEARER_STATE_CONFIRM && g_last_req.integer == 1 && g_last_req.integer2 == 1 && g_last_req.integer3 == 0);
        assert(g_sent.size() == 1 && g_sent[0].code == 1);
    }

    {
        AParcel in{}, out{};
        assert(AParcel_writeInt32(&in, 106) == STATUS_OK);
        assert(AParcel_writeInt32(&in, 1) == STATUS_OK);
        assert(AParcel_writeInt32(&in, 1) == STATUS_OK);
        in.pos = 0;
        g_sent.clear();
        assert(imsBinder.ptr->cls->onTransact(imsBinder.ptr, 2, &in, &out) == STATUS_OK);
        assert(g_last_req.kind == MR_REQUEST_MODEM_SET_IMS_BEARER_NOTIFICATION && g_last_req.boolean == 1);
        assert(g_sent.size() == 1 && g_sent[0].code == 2);
    }

    {
        AParcel in{}, out{};
        assert(AParcel_writeInt32(&in, 107) == STATUS_OK);
        assert(AParcel_writeInt32(&in, 13) == STATUS_OK);
        in.pos = 0;
        g_sent.clear();
        assert(imsBinder.ptr->cls->onTransact(imsBinder.ptr, 13, &in, &out) == STATUS_OK);
        assert(g_sent.size() == 1 && g_sent[0].code == 14);
        AParcel p{}; p.bytes = g_sent[0].data;
        assertResponseHeader(p, 107, static_cast<int32_t>(RadioError::REQUEST_NOT_SUPPORTED));
    }

    {
        AParcel in{}, out{};
        assert(AParcel_writeInt32(&in, 201) == STATUS_OK);
        assert(AParcel_writeInt32(&in, 0) == STATUS_OK);
        assert(AParcel_writeInt32(&in, 1) == STATUS_OK);
        assert(AParcel_writeInt32(&in, 7) == STATUS_OK);
        assert(AParcel_writeInt32(&in, 0) == STATUS_OK);
        assert(AParcel_writeInt32(&in, 1) == STATUS_OK);
        in.pos = 0;
        g_sent.clear();
        assert(voiceBinder.ptr->cls->onTransact(voiceBinder.ptr, 12, &in, &out) == STATUS_OK);
        assert(g_last_req.kind == MR_REQUEST_MODEM_SET_CALL_INDICATION && g_last_req.integer2 == 1 && g_last_req.integer3 == 7);
        assert(g_sent.size() == 1 && g_sent[0].target == voiceRespIms.ptr && g_sent[0].code == 11);
    }

    {
        AParcel in{}, out{};
        assert(AParcel_writeInt32(&in, 202) == STATUS_OK);
        assert(AParcel_writeInt32(&in, 0) == STATUS_OK);
        in.pos = 0;
        g_sent.clear();
        assert(voiceBinder.ptr->cls->onTransact(voiceBinder.ptr, 1, &in, &out) == STATUS_OK);
        assert(g_last_req.kind == MR_REQUEST_MODEM_HANGUP_ALL);
        assert(g_sent.size() == 1 && g_sent[0].target == voiceRespMtk.ptr && g_sent[0].code == 1);
    }

    {
        const std::string replyLine = "+EIMSESS: 0";
        mr_string replyWire = toMr(replyLine);
        mr_value stringsVal{};
        stringsVal.kind = MR_VALUE_MODEM_STRINGS;
        stringsVal.strings_data = &replyWire;
        stringsVal.strings_len = 1;
        edge->nextValue = &stringsVal;
        std::vector<std::string> cmd = {"AT+EIMSESS=0", ""};
        AParcel in{}, out{};
        assert(AParcel_writeInt32(&in, 301) == STATUS_OK);
        assert(AParcel_writeStringArray(&in, &cmd, 2, [](const void* d, size_t idx, int32_t* len) {
            const auto& v = (*static_cast<const std::vector<std::string>*>(d))[idx];
            *len = static_cast<int32_t>(v.size());
            return v.c_str();
        }) == STATUS_OK);
        assert(AParcel_writeInt32(&in, 1) == STATUS_OK);
        in.pos = 0;
        g_sent.clear();
        assert(modemBinder.ptr->cls->onTransact(modemBinder.ptr, 11, &in, &out) == STATUS_OK);
        edge->nextValue = nullptr;
        assert(g_last_req.kind == MR_REQUEST_MODEM_SEND_OEM_HOOK_STRINGS && g_last_strings.size() == 2 && g_last_strings[0] == "AT+EIMSESS=0");
        assert(g_sent.size() == 1 && g_sent[0].target == modemResp.ptr && g_sent[0].code == 7);
    }

    {
        AParcel in{}, out{};
        assert(AParcel_writeInt32(&in, 302) == STATUS_OK);
        assert(AParcel_writeBool(&in, false) == STATUS_OK);
        assert(AParcel_writeInt32(&in, 1) == STATUS_OK);
        in.pos = 0;
        g_sent.clear();
        assert(modemBinder.ptr->cls->onTransact(modemBinder.ptr, 14, &in, &out) == STATUS_OK);
        assert(g_last_req.kind == MR_REQUEST_MODEM_SET_MODEM_POWER && g_last_req.boolean == 0);
        assert(g_sent.size() == 1 && g_sent[0].code == 9);
    }

    g_sent.clear();
    mr_indication regInd{};
    regInd.kind = MR_INDICATION_IMS_REGISTRATION_INFO;
    regInd.boolean = 1;
    regInd.ext_info = 0x0f;
    mgr->onIndication(regInd);
    assert(g_sent.size() == 1 && g_sent[0].target == imsInd.ptr && g_sent[0].code == 14);
    {
        AParcel p{}; p.bytes = g_sent[0].data;
        assert(readI32(p) == 0 && readI32(p) == 1 && readI32(p) == 0x0f);
    }

    g_sent.clear();
    mr_indication initInd{};
    initInd.kind = MR_INDICATION_IMS_BEARER_INIT;
    mgr->onIndication(initInd);
    assert(g_sent.size() == 1 && g_sent[0].target == imsInd.ptr && g_sent[0].code == 2);

    g_sent.clear();
    const std::string cap = "ims";
    mr_indication bearerInd{};
    bearerInd.kind = MR_INDICATION_IMS_BEARER_STATE_NOTIFY;
    bearerInd.integer = 1;
    bearerInd.integer2 = 1;
    bearerInd.text = toMr(cap);
    mgr->onIndication(bearerInd);
    assert(g_sent.size() == 1 && g_sent[0].target == imsInd.ptr && g_sent[0].code == 1);
    {
        AParcel p{}; p.bytes = g_sent[0].data;
        assert(readI32(p) == 0 && readI32(p) == 1 && readI32(p) == 1 && readStr(p) == "ims");
    }

    g_sent.clear();
    const std::string c1 = "1", c2 = "130";
    mr_string callFields[] = {toMr(c1), toMr(c2)};
    mr_indication ecpiInd{};
    ecpiInd.kind = MR_INDICATION_CALL_INFO;
    ecpiInd.strings_data = callFields;
    ecpiInd.strings_len = 2;
    mgr->onIndication(ecpiInd);
    assert(g_sent.size() == 1 && g_sent[0].target == imsInd.ptr && g_sent[0].code == 29);

    g_sent.clear();
    const std::string cid = "1", num = "+819012345678", toa = "145", cmode = "20", seq = "7", redir = "", toNum = "";
    mr_indication eaicInd{};
    eaicInd.kind = MR_INDICATION_INCOMING_CALL;
    eaicInd.incoming_call = {toMr(cid), toMr(num), toMr(toa), toMr(cmode), toMr(seq), toMr(redir), toMr(toNum)};
    mgr->onIndication(eaicInd);
    assert(g_sent.size() == 2);
    assert(g_sent[0].target == voiceIndMtk.ptr && g_sent[0].code == 8);
    assert(g_sent[1].target == voiceIndIms.ptr && g_sent[1].code == 8);
    {
        AParcel p{}; p.bytes = g_sent[0].data;
        assert(readI32(p) == 0 && readI32(p) == 1);
        const int32_t sz = readI32(p);
        assert(sz > 0);
        assert(readStr(p) == "1" && readStr(p) == "+819012345678" && readStr(p) == "145");
    }

    {
        AParcel in{}, out{};
        assert(AParcel_writeInt32(&in, 401) == STATUS_OK);
        assert(AParcel_writeInt32(&in, 1) == STATUS_OK);
        assert(AParcel_writeInt32(&in, 1) == STATUS_OK);
        in.pos = 0;
        g_sent.clear();
        assert(imsBinder.ptr->cls->onTransact(imsBinder.ptr, 47, &in, &out) == STATUS_OK);
        assert(g_last_req.kind == MR_REQUEST_MODEM_NOTIFY_EPDG_SCREEN_STATE);
        assert(g_sent.size() == 1 && g_sent[0].target == mwiResp.ptr && g_sent[0].code == 2);
        AParcel p{}; p.bytes = g_sent[0].data;
        assertResponseHeader(p, 401, 0);
    }

    {
        AParcel in{}, out{};
        const std::string ifname = "wlan0";
        assert(AParcel_writeInt32(&in, 402) == STATUS_OK);
        assert(AParcel_writeString(&in, ifname.c_str(), static_cast<int32_t>(ifname.size())) == STATUS_OK);
        assert(AParcel_writeInt32(&in, 1) == STATUS_OK);
        assert(AParcel_writeInt32(&in, 0) == STATUS_OK);
        assert(AParcel_writeInt32(&in, 1) == STATUS_OK);
        in.pos = 0;
        g_sent.clear();
        assert(imsBinder.ptr->cls->onTransact(imsBinder.ptr, 53, &in, &out) == STATUS_OK);
        assert(g_last_req.kind == MR_REQUEST_MODEM_SET_WIFI_ENABLED && g_last_text == "wlan0");
        assert(g_sent.size() == 1 && g_sent[0].target == mwiResp.ptr && g_sent[0].code == 8);
        AParcel p{}; p.bytes = g_sent[0].data;
        assertResponseHeader(p, 402, 0);
    }

    {
        AParcel in{}, out{};
        assert(AParcel_writeInt32(&in, 403) == STATUS_OK);
        assert(AParcel_writeInt32(&in, -60) == STATUS_OK);
        assert(AParcel_writeInt32(&in, 25) == STATUS_OK);
        assert(AParcel_writeInt32(&in, 1) == STATUS_OK);
        in.pos = 0;
        g_sent.clear();
        assert(imsBinder.ptr->cls->onTransact(imsBinder.ptr, 56, &in, &out) == STATUS_OK);
        assert(g_last_req.kind == MR_REQUEST_MODEM_SET_WIFI_SIGNAL_LEVEL && g_last_req.integer == -60);
        assert(g_sent.size() == 1 && g_sent[0].target == mwiResp.ptr && g_sent[0].code == 11);
        AParcel p{}; p.bytes = g_sent[0].data;
        assertResponseHeader(p, 403, 0);
    }

    {
        AParcel in{}, out{};
        assert(AParcel_writeInt32(&in, 404) == STATUS_OK);
        in.pos = 0;
        g_sent.clear();
        assert(imsBinder.ptr->cls->onTransact(imsBinder.ptr, 46, &in, &out) == STATUS_OK);
        assert(g_sent.size() == 1 && g_sent[0].target == mwiResp.ptr && g_sent[0].code == 1);
        AParcel p{}; p.bytes = g_sent[0].data;
        assertResponseHeader(p, 404, static_cast<int32_t>(RadioError::REQUEST_NOT_SUPPORTED));
        assert(readI32(p) == 0);
    }

    for (transaction_code_t code : {48u, 49u, 50u, 51u, 52u, 54u, 55u}) {
        AParcel in{}, out{};
        assert(AParcel_writeInt32(&in, static_cast<int32_t>(410 + code)) == STATUS_OK);
        in.pos = 0;
        g_sent.clear();
        assert(imsBinder.ptr->cls->onTransact(imsBinder.ptr, code, &in, &out) == STATUS_OK);
        assert(g_sent.size() == 1 && g_sent[0].target == mwiResp.ptr && g_sent[0].code == code - 45);
        AParcel p{}; p.bytes = g_sent[0].data;
        assertResponseHeader(p, static_cast<int32_t>(410 + code), static_cast<int32_t>(RadioError::REQUEST_NOT_SUPPORTED));
    }

    {
        AParcel in{}, out{};
        assert(AParcel_writeInt32(&in, 499) == STATUS_OK);
        in.pos = 0;
        g_sent.clear();
        assert(imsBinder.ptr->cls->onTransact(imsBinder.ptr, 44, &in, &out) == STATUS_OK);
        assert(g_sent.size() == 1 && g_sent[0].target == imsResp.ptr && g_sent[0].code == 36);
        AParcel p{}; p.bytes = g_sent[0].data;
        assertResponseHeader(p, 499, static_cast<int32_t>(RadioError::REQUEST_NOT_SUPPORTED));
        assert(readStr(p).empty());
    }

    for (int32_t clientId : {0, 1}) {
        AParcel in{}, out{};
        assert(AParcel_writeInt32(&in, 500 + clientId) == STATUS_OK);
        assert(AParcel_writeInt32(&in, clientId) == STATUS_OK);
        in.pos = 0;
        g_sent.clear();
        assert(voiceBinder.ptr->cls->onTransact(voiceBinder.ptr, 6, &in, &out) == STATUS_OK);
        assert(g_sent.size() == 1 && g_sent[0].code == 6);
        assert(g_sent[0].target == (clientId == 1 ? voiceRespIms.ptr : voiceRespMtk.ptr));
        AParcel p{}; p.bytes = g_sent[0].data;
        assertResponseHeader(p, 500 + clientId, static_cast<int32_t>(RadioError::REQUEST_NOT_SUPPORTED));
    }

    for (int32_t clientId : {0, 1}) {
        AParcel in{}, out{};
        const std::string param = "0";
        assert(AParcel_writeInt32(&in, 510 + clientId) == STATUS_OK);
        assert(AParcel_writeInt32(&in, 1) == STATUS_OK);
        assert(AParcel_writeString(&in, param.c_str(), static_cast<int32_t>(param.size())) == STATUS_OK);
        assert(AParcel_writeInt32(&in, clientId) == STATUS_OK);
        in.pos = 0;
        g_sent.clear();
        assert(modemBinder.ptr->cls->onTransact(modemBinder.ptr, 12, &in, &out) == STATUS_OK);
        assert(g_sent.size() == 1 && g_sent[0].code == 8);
        assert(g_sent[0].target == (clientId == 1 ? modemResp.ptr : modemRespMtk.ptr));
        AParcel p{}; p.bytes = g_sent[0].data;
        assertResponseHeader(p, 510 + clientId, static_cast<int32_t>(RadioError::REQUEST_NOT_SUPPORTED));
    }

    {
        auto badResp = makeCb();
        auto badInd = makeCb();
        badResp.ptr->associateClassSucceeds = false;
        badInd.ptr->associateClassSucceeds = false;
        assert(badResp.ptr->refs.load() == 1 && badInd.ptr->refs.load() == 1);
        registerPair(imsBinder.ptr, 59, badResp.ptr, badInd.ptr);
        assert(badResp.ptr->refs.load() == 1 && badInd.ptr->refs.load() == 1);
        AParcel in{}, out{};
        assert(AParcel_writeInt32(&in, 600) == STATUS_OK);
        assert(AParcel_writeInt32(&in, 1) == STATUS_OK);
        assert(AParcel_writeInt32(&in, 1) == STATUS_OK);
        in.pos = 0;
        g_sent.clear();
        assert(imsBinder.ptr->cls->onTransact(imsBinder.ptr, 47, &in, &out) == STATUS_OK);
        assert(g_sent.empty());
    }

    std::cout << "IMtkRadioEx{Ims,Voice,Modem}/slot1 requests, MWI, VINTF stability, clientId routing and associateClass checks passed\n";
    return 0;
}
