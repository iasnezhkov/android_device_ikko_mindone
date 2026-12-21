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

struct ArmedTimeout {
    uint64_t generation;
    int request;
};

struct Harness {
    bool airplane_mode = false;
    bool wfc_enabled = false;
    int main_slot = 0;
    std::vector<SentRequest> sent;
    std::vector<Completion> completed;
    std::vector<ArmedTimeout> armed_timeouts;
    mindone::ModemPowerShim shim;

    std::vector<uint64_t> syntheticArms() const {
        std::vector<uint64_t> arms;
        for (const ArmedTimeout& arm : armed_timeouts) {
            if (arm.request != mindone::kRequestRadioPower) {
                arms.push_back(arm.generation);
            }
        }
        return arms;
    }

    std::vector<uint64_t> radioOffArms() const {
        std::vector<uint64_t> arms;
        for (const ArmedTimeout& arm : armed_timeouts) {
            if (arm.request == mindone::kRequestRadioPower) {
                arms.push_back(arm.generation);
            }
        }
        return arms;
    }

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
               [this](uint64_t gen, int req) {
                   armed_timeouts.push_back(ArmedTimeout{gen, req});
               },
               initial_modem_off) {}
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
    CHECK(h.shim.state() == mindone::ModemPowerShim::State::kUnknown);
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
    CHECK(h.syntheticArms().size() == 1);
    CHECK(h.armed_timeouts.back().request == mindone::kRequestModemPowerOff);
    CHECK(h.radioOffArms().size() == 1);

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
    CHECK(h.shim.state() == mindone::ModemPowerShim::State::kUnknown);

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
    CHECK(h.shim.state() == mindone::ModemPowerShim::State::kUnknown);
    CHECK(!h.shim.shouldReportRadioOff());
    CHECK(h.sent.size() == 2);
    CHECK(h.sent[1].request == mindone::kRequestRadioPower && h.sent[1].token == &tok_on);

    h.shim.onRequestComplete(&tok_on, 2, nullptr, 0);
    CHECK(h.shim.state() == mindone::ModemPowerShim::State::kUnknown);

    int32_t tok_ecc = 402;
    int ecc_args[3] = {1, 1, 1};
    h.shim.onRequest(mindone::kRequestRadioPower, ecc_args, sizeof(ecc_args), &tok_ecc, 0);
    CHECK(h.sent.size() == 3);
    CHECK(h.sent[2].request == mindone::kRequestModemPowerOn);
    CHECK(h.shim.state() == mindone::ModemPowerShim::State::kPoweringOn);

    h.shim.onRequestComplete(h.sent[2].token, 0, nullptr, 0);
    CHECK(h.shim.state() == mindone::ModemPowerShim::State::kOn);
    CHECK(h.sent.size() == 4);
    CHECK(h.sent[3].request == mindone::kRequestRadioPower && h.sent[3].token == &tok_ecc);
}

void testFreshStartInAirplaneModeHandshakesBeforeRadioOn() {
    Harness h;
    h.airplane_mode = true;
    CHECK(h.shim.state() == mindone::ModemPowerShim::State::kUnknown);
    CHECK(!h.shim.shouldReportRadioOff());

    int32_t tok_on = 801;
    int on_args[3] = {1, 0, 0};
    h.shim.onRequest(mindone::kRequestRadioPower, on_args, sizeof(on_args), &tok_on, 0);
    CHECK(h.sent.size() == 1);
    CHECK(h.sent[0].request == mindone::kRequestModemPowerOn);
    CHECK(h.sent[0].slot_id == h.main_slot);

    h.shim.onRequestComplete(h.sent[0].token, 0, nullptr, 0);
    CHECK(h.shim.state() == mindone::ModemPowerShim::State::kOn);
    CHECK(h.sent.size() == 2);
    CHECK(h.sent[1].request == mindone::kRequestRadioPower && h.sent[1].token == &tok_on);
    h.shim.onRequestComplete(&tok_on, 0, nullptr, 0);
    CHECK(h.sent.size() == 2);
}

void testEpofFailureLeavesStateUnprovenAndRetriesHandshake() {
    Harness h;
    h.airplane_mode = true;
    int32_t tok_off = 901;
    int off_args[3] = {0, 0, 0};
    h.shim.onRequest(mindone::kRequestRadioPower, off_args, sizeof(off_args), &tok_off, 0);
    h.shim.onRequestComplete(&tok_off, 0, nullptr, 0);
    CHECK(h.sent.size() == 2);
    CHECK(h.sent[1].request == mindone::kRequestModemPowerOff);
    CHECK(h.shim.state() == mindone::ModemPowerShim::State::kPoweringOff);

    h.shim.onRequestComplete(h.sent[1].token, 2, nullptr, 0);
    CHECK(h.shim.state() == mindone::ModemPowerShim::State::kUnknown);
    CHECK(!h.shim.shouldReportRadioOff());

    int32_t tok_ecc = 902;
    int ecc_args[3] = {1, 1, 1};
    h.shim.onRequest(mindone::kRequestRadioPower, ecc_args, sizeof(ecc_args), &tok_ecc, 0);
    CHECK(h.sent.size() == 3);
    CHECK(h.sent[2].request == mindone::kRequestModemPowerOn);
    h.shim.onRequestComplete(h.sent[2].token, 0, nullptr, 0);
    CHECK(h.sent.size() == 4);
    CHECK(h.sent[3].request == mindone::kRequestRadioPower && h.sent[3].token == &tok_ecc);
    CHECK(h.shim.state() == mindone::ModemPowerShim::State::kOn);
}

void testRepeatedAirplaneRadioOffSendsSingleEpof() {
    Harness h;
    h.airplane_mode = true;
    int off_args[3] = {0, 0, 0};
    int32_t tok_a = 1001;
    h.shim.onRequest(mindone::kRequestRadioPower, off_args, sizeof(off_args), &tok_a, 0);
    h.shim.onRequestComplete(&tok_a, 0, nullptr, 0);
    CHECK(h.sent.size() == 2);
    CHECK(h.sent[1].request == mindone::kRequestModemPowerOff);
    h.shim.onRequestComplete(h.sent[1].token, 0, nullptr, 0);
    CHECK(h.shim.state() == mindone::ModemPowerShim::State::kOff);

    for (int32_t i = 0; i < 4; ++i) {
        int32_t tok = 1010 + i;
        h.shim.onRequest(mindone::kRequestRadioPower, off_args, sizeof(off_args), &tok, 0);
        CHECK(h.sent.size() == 2);
        CHECK(h.shim.state() == mindone::ModemPowerShim::State::kOff);
        CHECK(h.shim.shouldReportRadioOff());
    }
    CHECK(h.completed.size() == 5);
    CHECK(h.syntheticArms().size() == 1);
}

void testExternalModemPowerOffFailureLeavesStateUnproven() {
    Harness h;
    int32_t tok = 1101;
    h.shim.onRequest(mindone::kRequestModemPowerOff, nullptr, 0, &tok, 0);
    CHECK(h.sent.size() == 1);
    CHECK(h.sent[0].request == mindone::kRequestModemPowerOff);
    h.shim.onRequestComplete(&tok, 2, nullptr, 0);
    CHECK(h.shim.state() == mindone::ModemPowerShim::State::kUnknown);
    CHECK(!h.shim.shouldReportRadioOff());
    CHECK(h.completed.size() == 1);

    int32_t tok_on = 1102;
    int on_args[3] = {1, 0, 0};
    h.shim.onRequest(mindone::kRequestRadioPower, on_args, sizeof(on_args), &tok_on, 0);
    CHECK(h.sent.size() == 2);
    CHECK(h.sent[1].request == mindone::kRequestModemPowerOn);
}

void testPowerOnHandshakeTimeoutDoesNotLoop() {
    Harness h(true);
    int32_t tok_on = 1201;
    int on_args[3] = {1, 0, 0};
    h.shim.onRequest(mindone::kRequestRadioPower, on_args, sizeof(on_args), &tok_on, 0);
    CHECK(h.sent.size() == 1);
    CHECK(h.sent[0].request == mindone::kRequestModemPowerOn);
    CHECK(h.armed_timeouts.size() == 1);
    CHECK(h.armed_timeouts[0].request == mindone::kRequestModemPowerOn);

    h.shim.onTransitionTimeout(h.armed_timeouts[0].generation);
    CHECK(h.shim.state() == mindone::ModemPowerShim::State::kUnknown);
    CHECK(h.sent.size() == 2);
    CHECK(h.sent[1].request == mindone::kRequestRadioPower && h.sent[1].token == &tok_on);
    CHECK(h.armed_timeouts.size() == 1);

    h.shim.onRequestComplete(h.sent[0].token, 0, nullptr, 0);
    CHECK(h.sent.size() == 2);
}

void testTransitionTimeoutRecoversAndIgnoresStaleCompletion() {
    Harness h;
    h.airplane_mode = true;
    int32_t tok1 = 501;
    int off_args[3] = {0, 0, 0};
    h.shim.onRequest(mindone::kRequestRadioPower, off_args, sizeof(off_args), &tok1, 0);
    h.shim.onRequestComplete(&tok1, 0, nullptr, 0);
    CHECK(h.shim.state() == mindone::ModemPowerShim::State::kPoweringOff);
    CHECK(h.syntheticArms().size() == 1);
    mindone::RilToken stale_tok = h.sent[1].token;

    int32_t tok_ecc = 502;
    int ecc_args[3] = {1, 1, 1};
    h.shim.onRequest(mindone::kRequestRadioPower, ecc_args, sizeof(ecc_args), &tok_ecc, 0);
    CHECK(h.sent.size() == 2);

    h.shim.onTransitionTimeout(h.syntheticArms()[0]);
    CHECK(h.shim.state() == mindone::ModemPowerShim::State::kPoweringOn);
    CHECK(h.sent.size() == 3);
    CHECK(h.sent[2].request == mindone::kRequestModemPowerOn);
    CHECK(h.syntheticArms().size() == 2);
    CHECK(h.armed_timeouts.back().request == mindone::kRequestModemPowerOn);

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
    h2.shim.onTransitionTimeout(h2.syntheticArms()[0]);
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
            []() { return 0; }, [](uint64_t, int) {}, true);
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
    CHECK(h.shim.state() == mindone::ModemPowerShim::State::kUnknown);
    CHECK(!h.shim.shouldReportRadioOff());
    CHECK(h.syntheticArms().empty());
}

void testRildRestartRadioOffStillEponsForEmergencyCall() {
    Harness h;
    h.airplane_mode = true;
    h.wfc_enabled = true;
    CHECK(h.shim.state() == mindone::ModemPowerShim::State::kUnknown);

    int off_args[3] = {0, 0, 0};
    int32_t tok_off = 1301;
    h.shim.onRequest(mindone::kRequestRadioPower, off_args, sizeof(off_args), &tok_off, 0);
    CHECK(h.sent.size() == 1);
    CHECK(h.sent[0].request == mindone::kRequestRadioPower);
    h.shim.onRequestComplete(&tok_off, 0, nullptr, 0);
    CHECK(h.sent.size() == 1);
    CHECK(h.shim.state() == mindone::ModemPowerShim::State::kUnknown);
    CHECK(h.syntheticArms().empty());

    int32_t tok_ecc = 1302;
    int ecc_args[3] = {1, 1, 1};
    h.shim.onRequest(mindone::kRequestRadioPower, ecc_args, sizeof(ecc_args), &tok_ecc, 0);
    CHECK(h.sent.size() == 2);
    CHECK(h.sent[1].request == mindone::kRequestModemPowerOn);
    CHECK(h.sent[1].command_info_req == mindone::kRequestModemPowerOn);
    CHECK(h.shim.state() == mindone::ModemPowerShim::State::kPoweringOn);

    h.shim.onRequestComplete(h.sent[1].token, 0, nullptr, 0);
    CHECK(h.sent.size() == 3);
    CHECK(h.sent[2].request == mindone::kRequestRadioPower && h.sent[2].token == &tok_ecc);
    CHECK(h.shim.state() == mindone::ModemPowerShim::State::kOn);

    Harness nosub;
    nosub.airplane_mode = false;
    int32_t tok_nosub_off = 1311;
    nosub.shim.onRequest(mindone::kRequestRadioPower, off_args, sizeof(off_args), &tok_nosub_off,
                         0);
    nosub.shim.onRequestComplete(&tok_nosub_off, 0, nullptr, 0);
    CHECK(nosub.sent.size() == 1);
    CHECK(nosub.shim.state() == mindone::ModemPowerShim::State::kUnknown);

    int32_t tok_nosub_ecc = 1312;
    nosub.shim.onRequest(mindone::kRequestRadioPower, ecc_args, sizeof(ecc_args), &tok_nosub_ecc,
                         0);
    CHECK(nosub.sent.size() == 2);
    CHECK(nosub.sent[1].request == mindone::kRequestModemPowerOn);
}

void testSyntheticTimeoutsCarryRequestKind() {
    Harness h(true);
    int32_t tok_on = 1401;
    int on_args[3] = {1, 0, 0};
    h.shim.onRequest(mindone::kRequestRadioPower, on_args, sizeof(on_args), &tok_on, 0);
    CHECK(h.armed_timeouts.size() == 1);
    CHECK(h.armed_timeouts[0].request == mindone::kRequestModemPowerOn);
    CHECK(h.syntheticArms().size() == 1);
    CHECK(h.armed_timeouts[0].generation == h.syntheticArms()[0]);

    Harness h2;
    h2.airplane_mode = true;
    int off_args[3] = {0, 0, 0};
    int32_t tok_off = 1402;
    h2.shim.onRequest(mindone::kRequestRadioPower, off_args, sizeof(off_args), &tok_off, 0);
    CHECK(h2.armed_timeouts.size() == 1);
    CHECK(h2.armed_timeouts[0].request == mindone::kRequestRadioPower);
    h2.shim.onRequestComplete(&tok_off, 0, nullptr, 0);
    CHECK(h2.armed_timeouts.size() == 2);
    CHECK(h2.armed_timeouts[1].request == mindone::kRequestModemPowerOff);
    CHECK(h2.armed_timeouts[0].generation != h2.armed_timeouts[1].generation);
}

void testWfcEnabledInAirplaneModeDrivesEpon() {
    Harness h;
    h.airplane_mode = true;
    int off_args[3] = {0, 0, 0};
    int32_t tok_off = 1501;
    h.shim.onRequest(mindone::kRequestRadioPower, off_args, sizeof(off_args), &tok_off, 0);
    h.shim.onRequestComplete(&tok_off, 0, nullptr, 0);
    CHECK(h.sent.size() == 2);
    CHECK(h.sent[1].request == mindone::kRequestModemPowerOff);
    h.shim.onRequestComplete(h.sent[1].token, 0, nullptr, 0);
    CHECK(h.shim.state() == mindone::ModemPowerShim::State::kOff);
    CHECK(h.shim.shouldReportRadioOff());

    h.wfc_enabled = true;
    h.shim.onPredicateChanged();
    CHECK(h.sent.size() == 3);
    CHECK(h.sent[2].request == mindone::kRequestModemPowerOn);
    CHECK(h.sent[2].command_info_req == mindone::kRequestModemPowerOn);
    CHECK(h.sent[2].slot_id == h.main_slot);
    CHECK(h.shim.state() == mindone::ModemPowerShim::State::kPoweringOn);
    CHECK(!h.shim.shouldReportRadioOff());

    h.shim.onRequestComplete(h.sent[2].token, 0, nullptr, 0);
    CHECK(h.shim.state() == mindone::ModemPowerShim::State::kOn);
    CHECK(h.sent.size() == 3);

    h.shim.onPredicateChanged();
    CHECK(h.sent.size() == 3);
}

void testWfcDisabledInAirplaneModeDrivesEpof() {
    Harness h;
    h.airplane_mode = true;
    h.wfc_enabled = true;
    int off_args[3] = {0, 0, 0};
    int32_t tok_off = 1601;
    h.shim.onRequest(mindone::kRequestRadioPower, off_args, sizeof(off_args), &tok_off, 0);
    h.shim.onRequestComplete(&tok_off, 0, nullptr, 0);
    CHECK(h.sent.size() == 1);
    CHECK(h.shim.state() == mindone::ModemPowerShim::State::kUnknown);

    h.wfc_enabled = false;
    h.shim.onPredicateChanged();
    CHECK(h.sent.size() == 2);
    CHECK(h.sent[1].request == mindone::kRequestModemPowerOff);
    CHECK(h.sent[1].command_info_req == mindone::kRequestModemPowerOff);
    CHECK(h.shim.state() == mindone::ModemPowerShim::State::kPoweringOff);
    CHECK(h.syntheticArms().size() == 1);

    h.shim.onRequestComplete(h.sent[1].token, 0, nullptr, 0);
    CHECK(h.shim.state() == mindone::ModemPowerShim::State::kOff);
    CHECK(h.shim.shouldReportRadioOff());

    h.shim.onPredicateChanged();
    CHECK(h.sent.size() == 2);
}

void testPredicateChangeWithoutRadioOffKeepsModemPowered() {
    Harness h;
    h.airplane_mode = true;
    h.shim.onPredicateChanged();
    CHECK(h.sent.empty());
    CHECK(h.shim.state() == mindone::ModemPowerShim::State::kUnknown);
    CHECK(!h.shim.shouldReportRadioOff());

    Harness ext;
    ext.airplane_mode = true;
    int32_t tok_ext = 1701;
    ext.shim.onRequest(mindone::kRequestModemPowerOff, nullptr, 0, &tok_ext, 0);
    ext.shim.onRequestComplete(&tok_ext, 0, nullptr, 0);
    CHECK(ext.shim.state() == mindone::ModemPowerShim::State::kOff);
    ext.airplane_mode = false;
    ext.shim.onPredicateChanged();
    CHECK(ext.sent.size() == 1);
    CHECK(ext.shim.state() == mindone::ModemPowerShim::State::kOff);
}

void testStalledRadioOffDoesNotBlockEpofForever() {
    Harness h;
    h.airplane_mode = true;
    int off_args[3] = {0, 0, 0};
    int32_t tok_stuck = 1801;
    h.shim.onRequest(mindone::kRequestRadioPower, off_args, sizeof(off_args), &tok_stuck, 0);
    CHECK(h.sent.size() == 1);
    CHECK(h.radioOffArms().size() == 1);

    int32_t tok_later = 1802;
    h.shim.onRequest(mindone::kRequestRadioPower, off_args, sizeof(off_args), &tok_later, 0);
    h.shim.onRequestComplete(&tok_later, 0, nullptr, 0);
    CHECK(h.sent.size() == 2);
    CHECK(h.radioOffArms().size() == 1);
    CHECK(h.syntheticArms().empty());

    h.shim.onTransitionTimeout(h.radioOffArms()[0]);
    CHECK(h.sent.size() == 2);
    CHECK(h.shim.state() == mindone::ModemPowerShim::State::kUnknown);

    int32_t tok_next = 1803;
    h.shim.onRequest(mindone::kRequestRadioPower, off_args, sizeof(off_args), &tok_next, 0);
    CHECK(h.sent.size() == 3);
    CHECK(h.radioOffArms().size() == 2);
    h.shim.onRequestComplete(&tok_next, 0, nullptr, 0);
    CHECK(h.sent.size() == 4);
    CHECK(h.sent[3].request == mindone::kRequestModemPowerOff);
    CHECK(h.shim.state() == mindone::ModemPowerShim::State::kPoweringOff);

    h.shim.onRequestComplete(&tok_stuck, 0, nullptr, 0);
    CHECK(h.sent.size() == 4);
    CHECK(h.shim.state() == mindone::ModemPowerShim::State::kPoweringOff);
}

void testExternalModemPowerTokenDoesNotOverwriteTransition() {
    Harness h;
    h.airplane_mode = true;
    int off_args[3] = {0, 0, 0};
    int32_t tok_off = 1901;
    h.shim.onRequest(mindone::kRequestRadioPower, off_args, sizeof(off_args), &tok_off, 0);
    h.shim.onRequestComplete(&tok_off, 0, nullptr, 0);
    CHECK(h.sent.size() == 2);
    CHECK(h.sent[1].request == mindone::kRequestModemPowerOff);
    CHECK(h.shim.state() == mindone::ModemPowerShim::State::kPoweringOff);

    int32_t tok_ext = 1902;
    h.shim.onRequest(mindone::kRequestModemPowerOff, nullptr, 0, &tok_ext, 0);
    CHECK(h.sent.size() == 3);
    h.shim.onRequestComplete(&tok_ext, 2, nullptr, 0);
    CHECK(h.shim.state() == mindone::ModemPowerShim::State::kPoweringOff);
    CHECK(h.shim.shouldReportRadioOff());

    h.shim.onRequestComplete(h.sent[1].token, 0, nullptr, 0);
    CHECK(h.shim.state() == mindone::ModemPowerShim::State::kOff);
}

void testLatePowerOnSuccessIsCredited() {
    Harness h(true);
    int32_t tok_on = 2001;
    int on_args[3] = {1, 0, 0};
    h.shim.onRequest(mindone::kRequestRadioPower, on_args, sizeof(on_args), &tok_on, 0);
    CHECK(h.sent.size() == 1);
    CHECK(h.sent[0].request == mindone::kRequestModemPowerOn);

    h.shim.onTransitionTimeout(h.armed_timeouts[0].generation);
    CHECK(h.shim.state() == mindone::ModemPowerShim::State::kUnknown);
    CHECK(h.sent.size() == 2);
    CHECK(h.sent[1].request == mindone::kRequestRadioPower && h.sent[1].token == &tok_on);

    h.shim.onRequestComplete(h.sent[0].token, 0, nullptr, 0);
    CHECK(h.shim.state() == mindone::ModemPowerShim::State::kOn);
    CHECK(h.sent.size() == 2);

    h.shim.onRequestComplete(&tok_on, 0, nullptr, 0);
    int32_t tok_on2 = 2002;
    h.shim.onRequest(mindone::kRequestRadioPower, on_args, sizeof(on_args), &tok_on2, 0);
    CHECK(h.sent.size() == 3);
    CHECK(h.sent[2].request == mindone::kRequestRadioPower && h.sent[2].token == &tok_on2);
}

void checkOemHookAt(const SentRequest& req, const char* expected_at, int expected_slot) {
    CHECK(req.request == mindone::kRequestOemHookStrings);
    CHECK(req.slot_id == expected_slot);
    CHECK(req.command_info_req == mindone::kRequestOemHookStrings);
    CHECK(req.payload.size() == 2 * sizeof(const char*));
    const char* argv[2] = {nullptr, nullptr};
    memcpy(argv, req.payload.data(), sizeof(argv));
    CHECK(argv[0] != nullptr && strcmp(argv[0], expected_at) == 0);
    CHECK(argv[1] != nullptr && argv[1][0] == '\0');
}

void testEimsessScreenOffMuteAndScreenOnRestore() {
    Harness h;
    int32_t tok1 = 2101;
    int32_t filter_on = 0x1f;
    h.shim.onRequest(mindone::kRequestSetUnsolResponseFilter, &filter_on, sizeof(filter_on), &tok1,
                     0);
    CHECK(h.sent.size() == 1);
    CHECK(h.sent[0].request == mindone::kRequestSetUnsolResponseFilter);
    h.shim.onRequestComplete(&tok1, 0, nullptr, 0);
    CHECK(h.completed.size() == 1);

    int32_t tok2 = 2102;
    int32_t filter_off = 0x00;
    h.shim.onRequest(mindone::kRequestSetUnsolResponseFilter, &filter_off, sizeof(filter_off),
                     &tok2, 0);
    CHECK(h.sent.size() == 3);
    CHECK(h.sent[1].request == mindone::kRequestSetUnsolResponseFilter);
    checkOemHookAt(h.sent[2], "AT+EIMSESS=0", 0);
    CHECK(h.shim.isSyntheticToken(h.sent[2].token));
    h.shim.onRequestComplete(&tok2, 0, nullptr, 0);
    h.shim.onRequestComplete(h.sent[2].token, 0, nullptr, 0);
    CHECK(h.completed.size() == 2);
    CHECK(!h.shim.isSyntheticToken(h.sent[2].token));

    int32_t tok3 = 2103;
    int32_t filter_off_signal_only = 0x01;
    h.shim.onRequest(mindone::kRequestSetUnsolResponseFilter, &filter_off_signal_only,
                     sizeof(filter_off_signal_only), &tok3, 0);
    CHECK(h.sent.size() == 4);
    h.shim.onRequestComplete(&tok3, 0, nullptr, 0);

    int32_t tok4 = 2104;
    int32_t filter_wake = 0x02;
    h.shim.onRequest(mindone::kRequestSetUnsolResponseFilter, &filter_wake, sizeof(filter_wake),
                     &tok4, 0);
    CHECK(h.sent.size() == 6);
    checkOemHookAt(h.sent[5], "AT+EIMSESS=1", 0);
    h.shim.onRequestComplete(h.sent[5].token, 0, nullptr, 0);
    h.shim.onRequestComplete(&tok4, 0, nullptr, 0);
    CHECK(h.completed.size() == 4);
    CHECK(h.armed_timeouts.empty());
}

void testEimsessErrorRollbackAndModemOffReset() {
    Harness h;
    int32_t tok1 = 2201;
    int32_t filter_off = 0;
    h.shim.onRequest(mindone::kRequestSetUnsolResponseFilter, &filter_off, sizeof(filter_off),
                     &tok1, 0);
    CHECK(h.sent.size() == 2);
    checkOemHookAt(h.sent[1], "AT+EIMSESS=0", 0);
    h.shim.onRequestComplete(h.sent[1].token, 2, nullptr, 0);
    h.shim.onRequestComplete(&tok1, 0, nullptr, 0);

    int32_t tok2 = 2202;
    h.shim.onRequest(mindone::kRequestSetUnsolResponseFilter, &filter_off, sizeof(filter_off),
                     &tok2, 0);
    CHECK(h.sent.size() == 4);
    checkOemHookAt(h.sent[3], "AT+EIMSESS=0", 0);
    h.shim.onRequestComplete(h.sent[3].token, 0, nullptr, 0);
    h.shim.onRequestComplete(&tok2, 0, nullptr, 0);

    h.airplane_mode = true;
    int off_args[3] = {0, 0, 0};
    int32_t tok_off = 2203;
    h.shim.onRequest(mindone::kRequestRadioPower, off_args, sizeof(off_args), &tok_off, 0);
    h.shim.onRequestComplete(&tok_off, 0, nullptr, 0);
    CHECK(h.sent.size() == 6);
    CHECK(h.sent[5].request == mindone::kRequestModemPowerOff);

    int32_t tok3 = 2204;
    int32_t filter_on = 0x1f;
    h.shim.onRequest(mindone::kRequestSetUnsolResponseFilter, &filter_on, sizeof(filter_on), &tok3,
                     0);
    CHECK(h.sent.size() == 7);
    h.shim.onRequestComplete(&tok3, 0, nullptr, 0);

    h.shim.onRequestComplete(h.sent[5].token, 0, nullptr, 0);
    CHECK(h.shim.state() == mindone::ModemPowerShim::State::kOff);

    int32_t tok4 = 2205;
    h.shim.onRequest(mindone::kRequestSetUnsolResponseFilter, &filter_off, sizeof(filter_off),
                     &tok4, 0);
    CHECK(h.sent.size() == 8);
    h.shim.onRequestComplete(&tok4, 0, nullptr, 0);

    h.airplane_mode = false;
    int on_args[3] = {1, 0, 0};
    int32_t tok_on = 2206;
    h.shim.onRequest(mindone::kRequestRadioPower, on_args, sizeof(on_args), &tok_on, 0);
    CHECK(h.sent.size() == 9);
    CHECK(h.sent[8].request == mindone::kRequestModemPowerOn);
    h.shim.onRequestComplete(h.sent[8].token, 0, nullptr, 0);
    CHECK(h.shim.state() == mindone::ModemPowerShim::State::kOn);
    CHECK(h.sent.size() == 11);
    CHECK(h.sent[9].request == mindone::kRequestRadioPower);
    checkOemHookAt(h.sent[10], "AT+EIMSESS=0", 0);
    h.shim.onRequestComplete(h.sent[10].token, 0, nullptr, 0);
    h.shim.onRequestComplete(&tok_on, 0, nullptr, 0);

    int32_t tok5 = 2207;
    h.shim.onRequest(mindone::kRequestSetUnsolResponseFilter, &filter_off, sizeof(filter_off),
                     &tok5, 0);
    CHECK(h.sent.size() == 12);
    CHECK(h.sent[11].request == mindone::kRequestSetUnsolResponseFilter);
    h.shim.onRequestComplete(&tok5, 0, nullptr, 0);
}

void testEimsessSerializationAndPowerFailureRecovery() {
    Harness h;
    int32_t tok1 = 2301;
    int32_t tok2 = 2302;
    int32_t filter_off = 0x00;
    int32_t filter_on = 0x1f;
    h.shim.onRequest(mindone::kRequestSetUnsolResponseFilter, &filter_off, sizeof(filter_off),
                     &tok1, 0);
    CHECK(h.sent.size() == 2);
    checkOemHookAt(h.sent[1], "AT+EIMSESS=0", 0);

    h.shim.onRequest(mindone::kRequestSetUnsolResponseFilter, &filter_on, sizeof(filter_on), &tok2,
                     0);
    CHECK(h.sent.size() == 3);
    CHECK(h.sent[2].request == mindone::kRequestSetUnsolResponseFilter);

    h.shim.onRequestComplete(h.sent[1].token, 0, nullptr, 0);
    CHECK(h.sent.size() == 4);
    checkOemHookAt(h.sent[3], "AT+EIMSESS=1", 0);
    h.shim.onRequestComplete(h.sent[3].token, 0, nullptr, 0);
    h.shim.onRequestComplete(&tok1, 0, nullptr, 0);
    h.shim.onRequestComplete(&tok2, 0, nullptr, 0);

    Harness h_fail;
    int32_t ftok1 = 2311;
    int32_t ftok2 = 2312;
    int32_t ftok3 = 2313;
    h_fail.shim.onRequest(mindone::kRequestSetUnsolResponseFilter, &filter_off, sizeof(filter_off),
                          &ftok1, 0);
    CHECK(h_fail.sent.size() == 2);
    checkOemHookAt(h_fail.sent[1], "AT+EIMSESS=0", 0);
    h_fail.shim.onRequest(mindone::kRequestSetUnsolResponseFilter, &filter_on, sizeof(filter_on),
                          &ftok2, 0);
    CHECK(h_fail.sent.size() == 3);
    h_fail.shim.onRequestComplete(h_fail.sent[1].token, 2, nullptr, 0);
    CHECK(h_fail.sent.size() == 3);
    h_fail.shim.onRequest(mindone::kRequestSetUnsolResponseFilter, &filter_off, sizeof(filter_off),
                          &ftok3, 0);
    CHECK(h_fail.sent.size() == 5);
    checkOemHookAt(h_fail.sent[4], "AT+EIMSESS=0", 0);
    h_fail.shim.onRequestComplete(h_fail.sent[4].token, 0, nullptr, 0);
    h_fail.shim.onRequestComplete(&ftok1, 0, nullptr, 0);
    h_fail.shim.onRequestComplete(&ftok2, 0, nullptr, 0);
    h_fail.shim.onRequestComplete(&ftok3, 0, nullptr, 0);

    Harness h_epof;
    int32_t etok1 = 2321;
    h_epof.shim.onRequest(mindone::kRequestSetUnsolResponseFilter, &filter_off, sizeof(filter_off),
                          &etok1, 0);
    CHECK(h_epof.sent.size() == 2);
    checkOemHookAt(h_epof.sent[1], "AT+EIMSESS=0", 0);
    h_epof.shim.onRequestComplete(h_epof.sent[1].token, 0, nullptr, 0);
    h_epof.shim.onRequestComplete(&etok1, 0, nullptr, 0);

    h_epof.airplane_mode = true;
    int off_args[3] = {0, 0, 0};
    int32_t etok_off = 2322;
    h_epof.shim.onRequest(mindone::kRequestRadioPower, off_args, sizeof(off_args), &etok_off, 0);
    h_epof.shim.onRequestComplete(&etok_off, 0, nullptr, 0);
    CHECK(h_epof.shim.state() == mindone::ModemPowerShim::State::kPoweringOff);
    CHECK(h_epof.sent.size() == 4);
    CHECK(h_epof.sent[3].request == mindone::kRequestModemPowerOff);

    int32_t etok_wake = 2323;
    h_epof.shim.onRequest(mindone::kRequestSetUnsolResponseFilter, &filter_on, sizeof(filter_on),
                          &etok_wake, 0);
    CHECK(h_epof.sent.size() == 5);
    CHECK(h_epof.sent[4].request == mindone::kRequestSetUnsolResponseFilter);
    h_epof.shim.onRequestComplete(&etok_wake, 0, nullptr, 0);

    h_epof.shim.onRequestComplete(h_epof.sent[3].token, 2, nullptr, 0);
    CHECK(h_epof.shim.state() == mindone::ModemPowerShim::State::kUnknown);
    CHECK(h_epof.sent.size() == 6);
    checkOemHookAt(h_epof.sent[5], "AT+EIMSESS=1", 0);
    h_epof.shim.onRequestComplete(h_epof.sent[5].token, 0, nullptr, 0);

    std::vector<std::string> cmds;
    int32_t rtok1 = 2331;
    int32_t rtok2 = 2332;
    bool injected = false;
    mindone::ModemPowerShim* shim_ptr = nullptr;
    mindone::ModemPowerShim rshim(
            [&](int req, void* data, size_t datalen, mindone::RilToken tok, int) {
                if (req == mindone::kRequestSetUnsolResponseFilter && !injected) {
                    injected = true;
                    shim_ptr->onRequest(mindone::kRequestSetUnsolResponseFilter, &filter_on,
                                        sizeof(filter_on), &rtok2, 0);
                } else if (req == mindone::kRequestOemHookStrings) {
                    CHECK(datalen == 2 * sizeof(const char*));
                    const char* const* argv = static_cast<const char* const*>(data);
                    cmds.emplace_back(argv[0]);
                    shim_ptr->onRequestComplete(tok, 0, nullptr, 0);
                }
            },
            [](mindone::RilToken, int, void*, size_t) {}, []() { return false; }, []() { return 0; },
            [](uint64_t, int) {}, false);
    shim_ptr = &rshim;
    rshim.onRequest(mindone::kRequestSetUnsolResponseFilter, &filter_off, sizeof(filter_off), &rtok1,
                    0);
    CHECK(cmds.size() == 2);
    CHECK(cmds[0] == "AT+EIMSESS=0");
    CHECK(cmds[1] == "AT+EIMSESS=1");

    Harness h_stall;
    int32_t stok_off = 2341;
    int32_t stok_flt = 2342;
    h_stall.shim.onRequest(mindone::kRequestRadioPower, off_args, sizeof(off_args), &stok_off, 0);
    CHECK(h_stall.armed_timeouts.size() == 1);
    h_stall.shim.onRequest(mindone::kRequestSetUnsolResponseFilter, &filter_off, sizeof(filter_off),
                           &stok_flt, 0);
    CHECK(h_stall.sent.size() == 2);
    h_stall.shim.onTransitionTimeout(h_stall.armed_timeouts[0].generation);
    CHECK(h_stall.sent.size() == 3);
    checkOemHookAt(h_stall.sent[2], "AT+EIMSESS=0", 0);
    h_stall.shim.onRequestComplete(h_stall.sent[2].token, 0, nullptr, 0);
    h_stall.shim.onRequestComplete(&stok_flt, 0, nullptr, 0);
}

void testPredicateToggleDuringPoweringOffAndOnReconciles() {
    Harness h;
    h.airplane_mode = true;
    int off_args[3] = {0, 0, 0};
    int32_t tok_off = 2401;
    h.shim.onRequest(mindone::kRequestRadioPower, off_args, sizeof(off_args), &tok_off, 0);
    h.shim.onRequestComplete(&tok_off, 0, nullptr, 0);
    CHECK(h.sent.size() == 2);
    CHECK(h.sent[1].request == mindone::kRequestModemPowerOff);
    CHECK(h.shim.state() == mindone::ModemPowerShim::State::kPoweringOff);

    h.wfc_enabled = true;
    h.shim.onPredicateChanged();
    CHECK(h.sent.size() == 2);

    h.shim.onRequestComplete(h.sent[1].token, 0, nullptr, 0);
    CHECK(h.sent.size() == 3);
    CHECK(h.sent[2].request == mindone::kRequestModemPowerOn);
    CHECK(h.shim.state() == mindone::ModemPowerShim::State::kPoweringOn);

    h.wfc_enabled = false;
    h.shim.onPredicateChanged();
    CHECK(h.sent.size() == 3);

    h.shim.onRequestComplete(h.sent[2].token, 0, nullptr, 0);
    CHECK(h.sent.size() == 4);
    CHECK(h.sent[3].request == mindone::kRequestModemPowerOff);
    CHECK(h.shim.state() == mindone::ModemPowerShim::State::kPoweringOff);

    h.shim.onRequestComplete(h.sent[3].token, 2, nullptr, 0);
    CHECK(h.sent.size() == 4);
    CHECK(h.shim.state() == mindone::ModemPowerShim::State::kUnknown);
}

}

int main() {
    testNoSimRadioOffOutsideAirplaneMode();
    testAirplaneOnOffEmergencyWakeAndRadioOffMask();
    testDualSlotWaitsForLastRadioOffBeforeEpof();
    testRapidToggleDuringPoweringOffAndOn();
    testPowerOnFailureStillReplaysRadioPower();
    testFreshStartInAirplaneModeHandshakesBeforeRadioOn();
    testEpofFailureLeavesStateUnprovenAndRetriesHandshake();
    testRepeatedAirplaneRadioOffSendsSingleEpof();
    testExternalModemPowerOffFailureLeavesStateUnproven();
    testPowerOnHandshakeTimeoutDoesNotLoop();
    testTransitionTimeoutRecoversAndIgnoresStaleCompletion();
    testDispatchSerializationPreventsReentrantReordering();
    testAirplaneModeSkipsEpofWhenWfcEnabled();
    testRildRestartRadioOffStillEponsForEmergencyCall();
    testSyntheticTimeoutsCarryRequestKind();
    testWfcEnabledInAirplaneModeDrivesEpon();
    testWfcDisabledInAirplaneModeDrivesEpof();
    testPredicateChangeWithoutRadioOffKeepsModemPowered();
    testStalledRadioOffDoesNotBlockEpofForever();
    testExternalModemPowerTokenDoesNotOverwriteTransition();
    testLatePowerOnSuccessIsCredited();
    testEimsessScreenOffMuteAndScreenOnRestore();
    testEimsessErrorRollbackAndModemOffReset();
    testEimsessSerializationAndPowerFailureRecovery();
    testPredicateToggleDuringPoweringOffAndOnReconciles();
    printf("MODEM_POWER_SHIM_TESTS_PASS\n");
    return 0;
}
