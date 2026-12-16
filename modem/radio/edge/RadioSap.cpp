/*
 * SPDX-License-Identifier: Apache-2.0
 * SPDX-FileCopyrightText: 2026 The LineageOS Project
 */

#include "RadioSap.h"

namespace mindone::radio {
namespace sap = ::aidl::android::hardware::radio::sap;

namespace {
sap::SapResultCode mapSapError(RadioError error) {
    if (error == RadioError::NONE) return sap::SapResultCode::SUCCESS;
    if (error == RadioError::REQUEST_NOT_SUPPORTED) return sap::SapResultCode::NOT_SUPPORTED;
    if (error == RadioError::SIM_ABSENT || error == RadioError::SIM_ERR) return sap::SapResultCode::CARD_REMOVED;
    return sap::SapResultCode::GENERIC_FAILURE;
}
}

::ndk::ScopedAStatus RadioSap::setCallback(const std::shared_ptr<sap::ISapCallback>& in_sapCallback) {
    edge_->replace(Service::Sap, in_sapCallback, in_sapCallback);
    return ::ndk::ScopedAStatus::ok();
}

::ndk::ScopedAStatus RadioSap::connectReq(int32_t in_token, int32_t in_maxMsgSize) {
    return edge_->submitDirect(
        Service::Sap, in_token,
        [in_maxMsgSize](mr_runtime runtime, uint64_t id) {
            mr_request req{};
            req.kind = MR_REQUEST_MODEM_SAP_CONNECT;
            req.integer = in_maxMsgSize;
            return mr_submit(runtime, id, &req);
        },
        [in_maxMsgSize](const Snapshot& snapshot, const ResponseInfo& info, const mr_value* value) {
            auto cb = std::static_pointer_cast<sap::ISapCallback>(snapshot.response);
            auto rsp = sap::SapConnectRsp::CONNECT_FAILURE;
            int32_t maxSize = in_maxMsgSize;
            if (info.error == RadioError::NONE && value && value->kind == MR_VALUE_MODEM_SAP_CONNECT) {
                rsp = value->sap_connect.result_code == 0 ? sap::SapConnectRsp::SUCCESS : sap::SapConnectRsp::CONNECT_FAILURE;
                maxSize = value->sap_connect.max_msg_size;
            }
            return cb->connectResponse(info.serial, rsp, maxSize);
        });
}

::ndk::ScopedAStatus RadioSap::disconnectReq(int32_t in_token) {
    return edge_->submitDirect(
        Service::Sap, in_token,
        [](mr_runtime runtime, uint64_t id) {
            mr_request req{};
            req.kind = MR_REQUEST_MODEM_SAP_DISCONNECT;
            return mr_submit(runtime, id, &req);
        },
        [](const Snapshot& snapshot, const ResponseInfo& info, const mr_value*) {
            auto cb = std::static_pointer_cast<sap::ISapCallback>(snapshot.response);
            return cb->disconnectResponse(info.serial);
        });
}

::ndk::ScopedAStatus RadioSap::apduReq(int32_t in_token, sap::SapApduType in_type, const std::vector<uint8_t>& in_command) {
    static_cast<void>(in_type);
    return edge_->submitDirect(
        Service::Sap, in_token,
        [cmd = in_command](mr_runtime runtime, uint64_t id) {
            if (cmd.empty() || cmd.size() > 512) return MR_INVALID_ARGUMENT;
            mr_request req{};
            req.kind = MR_REQUEST_MODEM_SAP_APDU;
            req.bytes_data = cmd.data();
            req.bytes_len = static_cast<uint32_t>(cmd.size());
            return mr_submit(runtime, id, &req);
        },
        [](const Snapshot& snapshot, const ResponseInfo& info, const mr_value* value) {
            auto cb = std::static_pointer_cast<sap::ISapCallback>(snapshot.response);
            std::vector<uint8_t> out;
            auto code = mapSapError(info.error);
            if (info.error == RadioError::NONE && value && value->kind == MR_VALUE_MODEM_SAP_PAYLOAD) {
                if (value->sap_payload.bytes_len && value->sap_payload.bytes_data) {
                    out.assign(value->sap_payload.bytes_data, value->sap_payload.bytes_data + value->sap_payload.bytes_len);
                }
            } else if (info.error == RadioError::NONE) {
                code = sap::SapResultCode::GENERIC_FAILURE;
            }
            return cb->apduResponse(info.serial, code, out);
        });
}

::ndk::ScopedAStatus RadioSap::transferAtrReq(int32_t in_token) {
    return edge_->submitDirect(
        Service::Sap, in_token,
        [](mr_runtime runtime, uint64_t id) {
            mr_request req{};
            req.kind = MR_REQUEST_MODEM_SAP_TRANSFER_ATR;
            return mr_submit(runtime, id, &req);
        },
        [](const Snapshot& snapshot, const ResponseInfo& info, const mr_value* value) {
            auto cb = std::static_pointer_cast<sap::ISapCallback>(snapshot.response);
            std::vector<uint8_t> atr;
            auto code = mapSapError(info.error);
            if (info.error == RadioError::NONE && value && value->kind == MR_VALUE_MODEM_SAP_PAYLOAD) {
                if (value->sap_payload.bytes_len && value->sap_payload.bytes_data) {
                    atr.assign(value->sap_payload.bytes_data, value->sap_payload.bytes_data + value->sap_payload.bytes_len);
                }
            } else if (info.error == RadioError::NONE) {
                code = sap::SapResultCode::GENERIC_FAILURE;
            }
            return cb->transferAtrResponse(info.serial, code, atr);
        });
}

::ndk::ScopedAStatus RadioSap::powerReq(int32_t in_token, bool in_state) {
    return edge_->submitDirect(
        Service::Sap, in_token,
        [in_state](mr_runtime runtime, uint64_t id) {
            mr_request req{};
            req.kind = MR_REQUEST_MODEM_SAP_POWER;
            req.boolean = static_cast<uint8_t>(in_state);
            return mr_submit(runtime, id, &req);
        },
        [](const Snapshot& snapshot, const ResponseInfo& info, const mr_value*) {
            auto cb = std::static_pointer_cast<sap::ISapCallback>(snapshot.response);
            return cb->powerResponse(info.serial, mapSapError(info.error));
        });
}

::ndk::ScopedAStatus RadioSap::resetSimReq(int32_t in_token) {
    return edge_->submitDirect(
        Service::Sap, in_token,
        [](mr_runtime runtime, uint64_t id) {
            mr_request req{};
            req.kind = MR_REQUEST_MODEM_SAP_RESET_SIM;
            return mr_submit(runtime, id, &req);
        },
        [](const Snapshot& snapshot, const ResponseInfo& info, const mr_value*) {
            auto cb = std::static_pointer_cast<sap::ISapCallback>(snapshot.response);
            return cb->resetSimResponse(info.serial, mapSapError(info.error));
        });
}

::ndk::ScopedAStatus RadioSap::transferCardReaderStatusReq(int32_t in_token) {
    return edge_->submitDirect(
        Service::Sap, in_token,
        [](mr_runtime runtime, uint64_t id) {
            mr_request req{};
            req.kind = MR_REQUEST_MODEM_SAP_TRANSFER_CARD_READER_STATUS;
            return mr_submit(runtime, id, &req);
        },
        [](const Snapshot& snapshot, const ResponseInfo& info, const mr_value* value) {
            auto cb = std::static_pointer_cast<sap::ISapCallback>(snapshot.response);
            int32_t status = 0;
            auto code = mapSapError(info.error);
            if (info.error == RadioError::NONE && value && value->kind == MR_VALUE_MODEM_INTEGER) {
                status = value->integer;
            } else if (info.error == RadioError::NONE) {
                code = sap::SapResultCode::GENERIC_FAILURE;
            }
            return cb->transferCardReaderStatusResponse(info.serial, code, status);
        });
}

::ndk::ScopedAStatus RadioSap::setTransferProtocolReq(int32_t in_token, sap::SapTransferProtocol in_transferProtocol) {
    const auto code = in_transferProtocol == sap::SapTransferProtocol::T0
        ? sap::SapResultCode::SUCCESS
        : sap::SapResultCode::NOT_SUPPORTED;
    return edge_->completeLocal(
        Service::Sap, in_token, RadioError::NONE,
        [code](const Snapshot& snapshot, const ResponseInfo& info, const mr_value*) {
            auto cb = std::static_pointer_cast<sap::ISapCallback>(snapshot.response);
            return cb->transferProtocolResponse(info.serial, code);
        });
}
}
