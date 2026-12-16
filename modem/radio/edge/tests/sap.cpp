/*
 * SPDX-License-Identifier: Apache-2.0
 * SPDX-FileCopyrightText: 2026 The LineageOS Project
 */

#include "RadioSap.h"
#include <cassert>
#include <iostream>
#include <vector>

using namespace mindone::radio;
namespace sap = ::aidl::android::hardware::radio::sap;

static mr_request g_last_req{};
static std::vector<uint8_t> g_last_bytes;
static int g_submit_calls = 0;

extern "C" int32_t mr_submit(mr_runtime runtime, uint64_t id, const mr_request* req) {
    assert(runtime == 11 && id == 1);
    g_last_req = *req;
    g_last_bytes.clear();
    if (req->bytes_data && req->bytes_len) {
        g_last_bytes.assign(req->bytes_data, req->bytes_data + req->bytes_len);
    }
    ++g_submit_calls;
    return MR_OK;
}

struct MockSapCallback final : sap::ISapCallback {
    int calls = 0;
    int32_t lastToken = -1;
    sap::SapConnectRsp lastConnect = sap::SapConnectRsp::CONNECT_FAILURE;
    int32_t lastMaxSize = 0;
    sap::SapResultCode lastCode = sap::SapResultCode::GENERIC_FAILURE;
    std::vector<uint8_t> lastBytes;
    int32_t lastReaderStatus = -1;

    ::ndk::ScopedAStatus connectResponse(int32_t token, sap::SapConnectRsp rsp, int32_t maxMsgSize) override {
        ++calls; lastToken = token; lastConnect = rsp; lastMaxSize = maxMsgSize;
        return ::ndk::ScopedAStatus::ok();
    }
    ::ndk::ScopedAStatus disconnectResponse(int32_t token) override {
        ++calls; lastToken = token;
        return ::ndk::ScopedAStatus::ok();
    }
    ::ndk::ScopedAStatus apduResponse(int32_t token, sap::SapResultCode code, const std::vector<uint8_t>& apduRsp) override {
        ++calls; lastToken = token; lastCode = code; lastBytes = apduRsp;
        return ::ndk::ScopedAStatus::ok();
    }
    ::ndk::ScopedAStatus transferAtrResponse(int32_t token, sap::SapResultCode code, const std::vector<uint8_t>& atr) override {
        ++calls; lastToken = token; lastCode = code; lastBytes = atr;
        return ::ndk::ScopedAStatus::ok();
    }
    ::ndk::ScopedAStatus powerResponse(int32_t token, sap::SapResultCode code) override {
        ++calls; lastToken = token; lastCode = code;
        return ::ndk::ScopedAStatus::ok();
    }
    ::ndk::ScopedAStatus resetSimResponse(int32_t token, sap::SapResultCode code) override {
        ++calls; lastToken = token; lastCode = code;
        return ::ndk::ScopedAStatus::ok();
    }
    ::ndk::ScopedAStatus transferCardReaderStatusResponse(int32_t token, sap::SapResultCode code, int32_t status) override {
        ++calls; lastToken = token; lastCode = code; lastReaderStatus = status;
        return ::ndk::ScopedAStatus::ok();
    }
    ::ndk::ScopedAStatus transferProtocolResponse(int32_t token, sap::SapResultCode code) override {
        ++calls; lastToken = token; lastCode = code;
        return ::ndk::ScopedAStatus::ok();
    }
};

int main() {
    auto edge = std::make_shared<Edge>();
    RadioSap radio(edge);
    auto cb = std::make_shared<MockSapCallback>();
    assert(radio.setCallback(cb).isOk());
    assert(edge->snapshot.response == cb);

    mr_value connectVal{};
    connectVal.kind = MR_VALUE_MODEM_SAP_CONNECT;
    connectVal.sap_connect = {0, 1024};
    edge->nextValue = &connectVal;
    edge->nextError = RadioError::NONE;
    assert(radio.connectReq(10, 1024).isOk());
    assert(g_last_req.kind == MR_REQUEST_MODEM_SAP_CONNECT && g_last_req.integer == 1024);
    assert(cb->lastToken == 10 && cb->lastConnect == sap::SapConnectRsp::SUCCESS && cb->lastMaxSize == 1024);

    edge->nextValue = nullptr;
    assert(radio.disconnectReq(11).isOk());
    assert(g_last_req.kind == MR_REQUEST_MODEM_SAP_DISCONNECT && cb->lastToken == 11);

    const uint8_t rspBytes[] = {0x90, 0x00};
    mr_value payloadVal{};
    payloadVal.kind = MR_VALUE_MODEM_SAP_PAYLOAD;
    payloadVal.sap_payload = {0, rspBytes, 2};
    edge->nextValue = &payloadVal;
    assert(radio.apduReq(12, sap::SapApduType::APDU, {0x00, 0xa4, 0x04, 0x00}).isOk());
    assert(g_last_req.kind == MR_REQUEST_MODEM_SAP_APDU);
    assert((g_last_bytes == std::vector<uint8_t>{0x00, 0xa4, 0x04, 0x00}));
    assert(cb->lastToken == 12 && cb->lastCode == sap::SapResultCode::SUCCESS && (cb->lastBytes == std::vector<uint8_t>{0x90, 0x00}));

    const int beforeEmpty = g_submit_calls;
    assert(radio.apduReq(13, sap::SapApduType::APDU, {}).isOk());
    assert(g_submit_calls == beforeEmpty && cb->lastToken == 13 && cb->lastCode == sap::SapResultCode::GENERIC_FAILURE);

    const uint8_t atrBytes[] = {0x3b, 0x00};
    payloadVal.sap_payload = {0, atrBytes, 2};
    edge->nextValue = &payloadVal;
    edge->nextError = RadioError::NONE;
    assert(radio.transferAtrReq(14).isOk());
    assert(g_last_req.kind == MR_REQUEST_MODEM_SAP_TRANSFER_ATR);
    assert(cb->lastToken == 14 && cb->lastCode == sap::SapResultCode::SUCCESS && (cb->lastBytes == std::vector<uint8_t>{0x3b, 0x00}));

    edge->nextValue = nullptr;
    edge->nextError = RadioError::SIM_ABSENT;
    assert(radio.powerReq(15, true).isOk());
    assert(g_last_req.kind == MR_REQUEST_MODEM_SAP_POWER && g_last_req.boolean == 1);
    assert(cb->lastToken == 15 && cb->lastCode == sap::SapResultCode::CARD_REMOVED);

    edge->nextError = RadioError::NONE;
    assert(radio.resetSimReq(16).isOk());
    assert(g_last_req.kind == MR_REQUEST_MODEM_SAP_RESET_SIM && cb->lastToken == 16 && cb->lastCode == sap::SapResultCode::SUCCESS);

    mr_value statusVal{};
    statusVal.kind = MR_VALUE_MODEM_INTEGER;
    statusVal.integer = 7;
    edge->nextValue = &statusVal;
    assert(radio.transferCardReaderStatusReq(17).isOk());
    assert(g_last_req.kind == MR_REQUEST_MODEM_SAP_TRANSFER_CARD_READER_STATUS);
    assert(cb->lastToken == 17 && cb->lastCode == sap::SapResultCode::SUCCESS && cb->lastReaderStatus == 7);

    assert(radio.setTransferProtocolReq(18, sap::SapTransferProtocol::T0).isOk());
    assert(cb->lastToken == 18 && cb->lastCode == sap::SapResultCode::SUCCESS);
    assert(radio.setTransferProtocolReq(19, sap::SapTransferProtocol::T1).isOk());
    assert(cb->lastToken == 19 && cb->lastCode == sap::SapResultCode::NOT_SUPPORTED);

    assert(cb->calls == 10);
    std::cout << "ISap/slot1 all 9 methods and error mapping passed\n";
    return 0;
}
