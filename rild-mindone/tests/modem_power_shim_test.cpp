/*
 * SPDX-FileCopyrightText: 2026 The LineageOS Project
 * SPDX-License-Identifier: Apache-2.0
 */

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <vector>

#include "../ModemPowerShim.h"

namespace {

void check(bool condition, const char* expr, int line) {
    if (!condition) {
        fprintf(stderr, "FAIL line %d: %s\n", line, expr);
        abort();
    }
}

#define CHECK(expr) check((expr), #expr, __LINE__)

struct SentRequest {
    int request;
    std::vector<uint8_t> payload;
    mindone::RilToken token;
    int slot_id;
    int32_t token_serial;
    int command_info_req;
};

struct Completion {
    mindone::RilToken token;
    int error;
};

struct Harness {
    bool airplane_mode = false;
    bool wfc_enabled = false;
    int main_slot = 0;
    std::vector<SentRequest> sent;
    std::vector<Completion> completed;
    std::vector<uint64_t> armed_timeouts;
    mindone::ModemPowerShim shim;

    explicit Harness(bool initial_modem_off = false)
        : shim([this](int req, void* data, size_t len, mindone::RilToken tok, int slot) {
                   SentRequest r;
                   r.request = req;
                   if (data != nullptr && len > 0) {
                       const auto* b = static_cast<const uint8_t*>(data);
                       r.payload.assign(b, b + len);
                   }
                   r.token = tok;
                   r.slot_id = slot;
                   r.command_info_req = -1;
                   CHECK(tok != nullptr);
                   memcpy(&r.token_serial, tok, sizeof(r.token_serial));
                   if (shim.isSyntheticToken(tok)) {
                       const auto* syn = static_cast<const mindone::SyntheticRilToken*>(tok);
                       CHECK(syn->command_info != nullptr);
                       r.command_info_req = syn->command_info->request_number;
                       for (uint8_t b : syn->zero_tail) {
                           CHECK(b == 0);
                       }
                   }
                   sent.push_back(std::move(r));
               },
               [this](mindone::RilToken tok, int err, void*, size_t) {
                   completed.push_back(Completion{tok, err});
               },
               [this]() { return airplane_mode && !wfc_enabled; },
               [this]() { return main_slot; },
               [this](uint64_t gen) { armed_timeouts.push_back(gen); }, initial_modem_off) {}
};

void testNoSimRadioOffOutsideAirplaneMode() {
    Harness h;
    h.airplane_mode = false;
    int32_t tok1 = 101;
    int args[3] = {0, 0, 0};
    h.shim.onRequest(mindone::kRequestRadioPower, args, sizeof(args), &tok1, 0);
    CHECK(h.sent.size() == 1);
    CHECK(h.sent[0].request == mindone::kRequestRadioPower);
    h.shim.onRequestComplete(&tok1, 0, nullptr, 0);
    CHECK(h.sent.size() == 1);
    CHECK(h.completed.size() == 1);
    CHECK(h.completed[0].token == &tok1);
    CHECK(h.shim.state() == mindone::ModemPowerShim::State::kOn);
    CHECK(!h.shim.shouldReportRadioOff());
}

void testAirplaneOnOffEmergencyWakeAndRadioOffMask() {
    Harness h;
    h.airplane_mode = true;
    int32_t tok1 = 201;
    int off_args[3] = {0, 0, 0};
    h.shim.onRequest(mindone::kRequestRadioPower, off_args, sizeof(off_args), &tok1, 0);
    h.shim.onRequestComplete(&tok1, 0, nullptr, 0);
    CHECK(h.completed.size() == 1);
    CHECK(h.sent.size() == 2);
    CHECK(h.sent[1].request == mindone::kRequestModemPowerOff);
    CHECK(h.sent[1].command_info_req == mindone::kRequestModemPowerOff);
    CHECK(h.sent[1].token_serial < 0);
    CHECK(h.shim.shouldReportRadioOff());
    CHECK(h.armed_timeouts.size() == 1);

    h.shim.onRequestComplete(h.sent[1].token, 0, nullptr, 0);
    CHECK(h.shim.state() == mindone::ModemPowerShim::State::kOff);
    CHECK(h.shim.shouldReportRadioOff());

    int32_t tok_dup_off = 2011;
    h.shim.onRequest(mindone::kRequestRadioPower, off_args, sizeof(off_args), &tok_dup_off, 0);
    CHECK(h.sent.size() == 2);
    CHECK(h.completed.size() == 2);
    CHECK(h.completed[1].token == &tok_dup_off && h.completed[1].error == 0);

    int32_t tok_ecc = 202;
    int ecc_args[3] = {1, 1, 1};
    h.shim.onRequest(mindone::kRequestRadioPower, ecc_args, sizeof(ecc_args), &tok_ecc, 0);
    CHECK(h.sent.size() == 3);
    CHECK(h.sent[2].request == mindone::kRequestModemPowerOn);
    CHECK(h.sent[2].command_info_req == mindone::kRequestModemPowerOn);
    CHECK(h.shim.state() == mindone::ModemPowerShim::State::kPoweringOn);
    CHECK(!h.shim.shouldReportRadioOff());

    h.shim.onRequestComplete(h.sent[2].token, 0, nullptr, 0);
    CHECK(h.sent.size() == 4);
    CHECK(h.sent[3].request == mindone::kRequestRadioPower);
    CHECK(h.sent[3].token == &tok_ecc);
    int replayed[3] = {};
    memcpy(replayed, h.sent[3].payload.data(), sizeof(replayed));
    CHECK(replayed[0] == 1 && replayed[1] == 1 && replayed[2] == 1);
    CHECK(h.shim.state() == mindone::ModemPowerShim::State::kOn);
}

void testDualSlotWaitsForLastRadioOffBeforeEpof() {
    Harness h;
    h.airplane_mode = true;
    h.main_slot = 0;
    int32_t tok_s0 = 250;
    int32_t tok_s1 = 251;
    int off_args[3] = {0, 0, 0};
    h.shim.onRequest(mindone::kRequestRadioPower, off_args, sizeof(off_args), &tok_s0, 0);
    h.shim.onRequest(mindone::kRequestRadioPower, off_args, sizeof(off_args), &tok_s1, 1);
    CHECK(h.sent.size() == 2);

    h.shim.onRequestComplete(&tok_s0, 0, nullptr, 0);
    CHECK(h.sent.size() == 2);
    CHECK(h.shim.state() == mindone::ModemPowerShim::State::kOn);

    h.shim.onRequestComplete(&tok_s1, 0, nullptr, 0);
    CHECK(h.sent.size() == 3);
    CHECK(h.sent[2].request == mindone::kRequestModemPowerOff);
    CHECK(h.sent[2].slot_id == 0);
}

void testRapidToggleDuringPoweringOffAndOn() {
    Harness h;
    h.airplane_mode = true;
    int32_t tok1 = 301;
    int off_args[3] = {0, 0, 0};
    h.shim.onRequest(mindone::kRequestRadioPower, off_args, sizeof(off_args), &tok1, 0);
    h.shim.onRequestComplete(&tok1, 0, nullptr, 0);
    CHECK(h.shim.state() == mindone::ModemPowerShim::State::kPoweringOff);

    h.airplane_mode = false;
    int32_t tok_on = 302;
    int on_args[3] = {1, 0, 0};
    h.shim.onRequest(mindone::kRequestRadioPower, on_args, sizeof(on_args), &tok_on, 0);

    h.airplane_mode = true;
    int32_t tok_off2 = 303;
    h.shim.onRequest(mindone::kRequestRadioPower, off_args, sizeof(off_args), &tok_off2, 0);
    CHECK(h.sent.size() == 2);

    h.shim.onRequestComplete(h.sent[1].token, 0, nullptr, 0);
    CHECK(h.sent.size() == 3);
    CHECK(h.sent[2].request == mindone::kRequestModemPowerOn);

    h.shim.onRequestComplete(h.sent[2].token, 0, nullptr, 0);
    CHECK(h.sent.size() == 5);
    CHECK(h.sent[3].request == mindone::kRequestRadioPower && h.sent[3].token == &tok_on);
    CHECK(h.sent[4].request == mindone::kRequestRadioPower && h.sent[4].token == &tok_off2);

    h.shim.onRequestComplete(&tok_on, 0, nullptr, 0);
    h.shim.onRequestComplete(&tok_off2, 0, nullptr, 0);
    CHECK(h.sent.size() == 6);
    CHECK(h.sent[5].request == mindone::kRequestModemPowerOff);
}

void testPowerOnFailureStillReplaysRadioPower() {
    Harness h(true);
    int32_t tok_on = 401;
    int on_args[3] = {1, 1, 1};
    h.shim.onRequest(mindone::kRequestRadioPower, on_args, sizeof(on_args), &tok_on, 0);
    CHECK(h.sent.size() == 1);
    CHECK(h.sent[0].request == mindone::kRequestModemPowerOn);

    h.shim.onRequestComplete(h.sent[0].token, 2, nullptr, 0);
    CHECK(h.shim.state() == mindone::ModemPowerShim::State::kOn);
    CHECK(h.sent.size() == 2);
    CHECK(h.sent[1].request == mindone::kRequestRadioPower && h.sent[1].token == &tok_on);
}

void testTransitionTimeoutRecoversAndIgnoresStaleCompletion() {
    Harness h;
    h.airplane_mode = true;
    int32_t tok1 = 501;
    int off_args[3] = {0, 0, 0};
    h.shim.onRequest(mindone::kRequestRadioPower, off_args, sizeof(off_args), &tok1, 0);
    h.shim.onRequestComplete(&tok1, 0, nullptr, 0);
    CHECK(h.shim.state() == mindone::ModemPowerShim::State::kPoweringOff);
    CHECK(h.armed_timeouts.size() == 1);
    mindone::RilToken stale_tok = h.sent[1].token;

    int32_t tok_ecc = 502;
    int ecc_args[3] = {1, 1, 1};
    h.shim.onRequest(mindone::kRequestRadioPower, ecc_args, sizeof(ecc_args), &tok_ecc, 0);
    CHECK(h.sent.size() == 2);

    h.shim.onTransitionTimeout(h.armed_timeouts[0]);
    CHECK(h.shim.state() == mindone::ModemPowerShim::State::kPoweringOn);
    CHECK(h.sent.size() == 3);
    CHECK(h.sent[2].request == mindone::kRequestModemPowerOn);
    CHECK(h.armed_timeouts.size() == 2);

    h.shim.onRequestComplete(stale_tok, 0, nullptr, 0);
    CHECK(h.shim.state() == mindone::ModemPowerShim::State::kPoweringOn);

    h.shim.onRequestComplete(h.sent[2].token, 0, nullptr, 0);
    CHECK(h.shim.state() == mindone::ModemPowerShim::State::kOn);
    CHECK(h.sent.size() == 4);
    CHECK(h.sent[3].request == mindone::kRequestRadioPower && h.sent[3].token == &tok_ecc);

    Harness h2;
    h2.airplane_mode = true;
    int32_t tok2 = 503;
    h2.shim.onRequest(mindone::kRequestRadioPower, off_args, sizeof(off_args), &tok2, 0);
    h2.shim.onRequestComplete(&tok2, 0, nullptr, 0);
    h2.shim.onTransitionTimeout(h2.armed_timeouts[0]);
    CHECK(h2.shim.state() == mindone::ModemPowerShim::State::kOff);
    CHECK(h2.shim.shouldReportRadioOff());
    h2.shim.onRequestComplete(h2.sent[1].token, 0, nullptr, 0);
    CHECK(h2.shim.state() == mindone::ModemPowerShim::State::kOff);
}

void testDispatchSerializationPreventsReentrantReordering() {
    bool airplane = true;
    std::vector<int32_t> order;
    int32_t tok_on = 601;
    int32_t tok_off = 602;
    int on_args[3] = {1, 0, 0};
    int off_args[3] = {0, 0, 0};
    bool injected = false;
    mindone::ModemPowerShim* shim_ptr = nullptr;
    mindone::ModemPowerShim shim(
            [&](int req, void*, size_t, mindone::RilToken tok, int) {
                if (req == mindone::kRequestRadioPower) {
                    int32_t serial = 0;
                    memcpy(&serial, tok, sizeof(serial));
                    order.push_back(serial);
                    if (!injected && serial == 601) {
                        injected = true;
                        shim_ptr->onRequest(mindone::kRequestRadioPower, off_args, sizeof(off_args),
                                            &tok_off, 0);
                    }
                } else if (req == mindone::kRequestModemPowerOn) {
                    shim_ptr->onRequestComplete(tok, 0, nullptr, 0);
                }
            },
            [](mindone::RilToken, int, void*, size_t) {}, [&]() { return airplane; },
            []() { return 0; }, [](uint64_t) {}, true);
    shim_ptr = &shim;

    shim.onRequest(mindone::kRequestRadioPower, on_args, sizeof(on_args), &tok_on, 0);
    CHECK(order.size() == 2);
    CHECK(order[0] == 601 && order[1] == 602);
}

void testAirplaneModeSkipsEpofWhenWfcEnabled() {
    Harness h;
    h.airplane_mode = true;
    h.wfc_enabled = true;
    int32_t tok1 = 701;
    int off_args[3] = {0, 0, 0};
    h.shim.onRequest(mindone::kRequestRadioPower, off_args, sizeof(off_args), &tok1, 0);
    CHECK(h.sent.size() == 1);
    CHECK(h.sent[0].request == mindone::kRequestRadioPower);
    h.shim.onRequestComplete(&tok1, 0, nullptr, 0);
    CHECK(h.sent.size() == 1);
    CHECK(h.completed.size() == 1);
    CHECK(h.completed[0].token == &tok1);
    CHECK(h.shim.state() == mindone::ModemPowerShim::State::kOn);
    CHECK(!h.shim.shouldReportRadioOff());
    CHECK(h.armed_timeouts.empty());
}

}

int main() {
    testNoSimRadioOffOutsideAirplaneMode();
    testAirplaneOnOffEmergencyWakeAndRadioOffMask();
    testDualSlotWaitsForLastRadioOffBeforeEpof();
    testRapidToggleDuringPoweringOffAndOn();
    testPowerOnFailureStillReplaysRadioPower();
    testTransitionTimeoutRecoversAndIgnoresStaleCompletion();
    testDispatchSerializationPreventsReentrantReordering();
    testAirplaneModeSkipsEpofWhenWfcEnabled();
    printf("MODEM_POWER_SHIM_TESTS_PASS\n");
    return 0;
}
