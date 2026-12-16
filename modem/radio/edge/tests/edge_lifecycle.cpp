/*
 * SPDX-License-Identifier: Apache-2.0
 * SPDX-FileCopyrightText: 2026 The LineageOS Project
 */

#include "Edge.h"
#include "generated/RadioModem.h"
#include <cassert>
#include <chrono>
#include <condition_variable>
#include <deque>
#include <iostream>
#include <mutex>
#include <string>
#include <vector>

using namespace mindone::radio;
namespace m = ::aidl::android::hardware::radio::modem;

namespace {
struct MockBatch {
    std::vector<mr_output> outputs;
};

struct MockRuntime {
    std::mutex mu;
    std::condition_variable cv;
    bool stopped = false;
    bool predicateCalled = false;
    bool lastAirplane = false;
    bool lastWfc = false;
    uint8_t singleSim = 1;
    uint8_t initialModemOff = 0;
    std::vector<std::pair<uint64_t, uint32_t>> submitted;
    std::deque<std::vector<mr_output>> batches;
    std::map<uint64_t, std::unique_ptr<MockBatch>> liveBatches;
    uint64_t nextBatch = 100;
};

MockRuntime* g_rt = nullptr;
}

extern "C" {
uint32_t mr_abi_version(void) { return MR_ABI_VERSION; }
int32_t mr_create(mr_runtime* out) {
    *out = 1;
    return MR_OK;
}
int32_t mr_create_with_options(uint8_t single_sim, uint8_t initial_modem_off, mr_runtime* out) {
    g_rt->singleSim = single_sim;
    g_rt->initialModemOff = initial_modem_off;
    *out = 1;
    return MR_OK;
}
int32_t mr_submit(mr_runtime runtime, uint64_t id, const mr_request* req) {
    assert(runtime == 1);
    std::lock_guard lock(g_rt->mu);
    g_rt->submitted.push_back({id, req->kind});
    g_rt->cv.notify_all();
    return MR_OK;
}
int32_t mr_set_power_predicate(mr_runtime runtime, uint8_t airplane, uint8_t wfc) {
    assert(runtime == 1);
    std::lock_guard lock(g_rt->mu);
    g_rt->predicateCalled = true;
    g_rt->lastAirplane = airplane != 0;
    g_rt->lastWfc = wfc != 0;
    return MR_OK;
}
int32_t mr_next_batch(mr_runtime runtime, uint32_t timeout_ms, mr_batch* out) {
    assert(runtime == 1 && timeout_ms == MR_WAIT_FOREVER);
    std::unique_lock lock(g_rt->mu);
    g_rt->cv.wait(lock, [] { return g_rt->stopped || !g_rt->batches.empty(); });
    if (g_rt->batches.empty()) {
        *out = 0;
        return MR_STOPPED;
    }
    auto batch = std::make_unique<MockBatch>();
    batch->outputs = std::move(g_rt->batches.front());
    g_rt->batches.pop_front();
    const uint64_t id = ++g_rt->nextBatch;
    g_rt->liveBatches.emplace(id, std::move(batch));
    *out = id;
    return MR_OK;
}
int32_t mr_batch_count(mr_batch batch, uint32_t* out) {
    std::lock_guard lock(g_rt->mu);
    *out = static_cast<uint32_t>(g_rt->liveBatches.at(batch)->outputs.size());
    return MR_OK;
}
int32_t mr_batch_at(mr_batch batch, uint32_t index, const mr_output** out) {
    std::lock_guard lock(g_rt->mu);
    *out = &g_rt->liveBatches.at(batch)->outputs.at(index);
    return MR_OK;
}
int32_t mr_batch_free(mr_batch* batch) {
    std::lock_guard lock(g_rt->mu);
    assert(g_rt->liveBatches.erase(*batch) == 1);
    *batch = 0;
    return MR_OK;
}
int32_t mr_stop(mr_runtime runtime) {
    assert(runtime == 1);
    std::lock_guard lock(g_rt->mu);
    g_rt->stopped = true;
    g_rt->cv.notify_all();
    return MR_OK;
}
int32_t mr_destroy(mr_runtime* runtime) {
    assert(*runtime == 1);
    *runtime = 0;
    return MR_OK;
}
}

struct RecordingModemResp final : m::IRadioModemResponse {
    std::mutex mu;
    std::condition_variable cv;
    std::vector<std::pair<int32_t, RadioError>> powerResponses;
    ::ndk::ScopedAStatus setRadioPowerResponse(const ResponseInfo& info) override {
        std::lock_guard lock(mu);
        powerResponses.push_back({info.serial, info.error});
        cv.notify_all();
        return ::ndk::ScopedAStatus::ok();
    }
};

struct RecordingModemInd final : m::IRadioModemIndication {
    std::mutex mu;
    std::condition_variable cv;
    int connectedCount = 0;
    std::vector<m::RadioState> states;
    ::ndk::ScopedAStatus rilConnected(::aidl::android::hardware::radio::RadioIndicationType) override {
        std::lock_guard lock(mu);
        ++connectedCount;
        cv.notify_all();
        return ::ndk::ScopedAStatus::ok();
    }
    ::ndk::ScopedAStatus radioStateChanged(::aidl::android::hardware::radio::RadioIndicationType, m::RadioState st) override {
        std::lock_guard lock(mu);
        states.push_back(st);
        cv.notify_all();
        return ::ndk::ScopedAStatus::ok();
    }
};

int main() {
    MockRuntime rt;
    g_rt = &rt;

    Routes routes;
    routes.emplace(std::make_pair(Service::Modem, Method::ModemSetRadioPower), Route{
        [](mr_runtime runtime, uint64_t id, const std::any& args) {
            const auto* p = std::any_cast<RadioModem::SetRadioPowerArguments>(&args);
            mr_request req{};
            req.kind = MR_REQUEST_MODEM_SET_RADIO_POWER;
            req.power_on = static_cast<uint8_t>(std::get<0>(*p));
            return mr_submit(runtime, id, &req);
        },
        [](const Snapshot& snapshot, const ResponseInfo& info, const mr_value*) {
            auto cb = std::static_pointer_cast<m::IRadioModemResponse>(snapshot.response);
            return cb->setRadioPowerResponse(info);
        }
    });

    auto edge = std::make_shared<Edge>(std::move(routes));
    std::mutex sinkMu;
    std::condition_variable sinkCv;
    std::vector<uint32_t> sinkKinds;
    edge->setIndicationSink([&](const mr_indication& ind) {
        std::lock_guard lock(sinkMu);
        sinkKinds.push_back(ind.kind);
        sinkCv.notify_all();
    });
    assert(edge->start(false, true));
    assert(rt.singleSim == 0 && rt.initialModemOff == 1);

    edge->setPowerPredicate(true, false);
    assert(rt.predicateCalled && rt.lastAirplane && !rt.lastWfc);

    RadioModem slot1(edge, Service::Modem);
    RadioModem imsSlot1(edge, Service::ImsModem);
    RadioModem se1(edge, Service::SeModem);
    auto resp1 = std::make_shared<RecordingModemResp>();
    auto ind1 = std::make_shared<RecordingModemInd>();
    auto respIms = std::make_shared<RecordingModemResp>();
    auto indIms = std::make_shared<RecordingModemInd>();
    auto respSe = std::make_shared<RecordingModemResp>();
    auto indSe = std::make_shared<RecordingModemInd>();

    assert(slot1.setResponseFunctions(resp1, ind1).isOk());
    assert(imsSlot1.setResponseFunctions(respIms, indIms).isOk());
    assert(se1.setResponseFunctions(respSe, indSe).isOk());

    assert(imsSlot1.setRadioPower(77, true, false, false).isOk());
    uint64_t invId = 0;
    {
        std::unique_lock lock(rt.mu);
        rt.cv.wait(lock, [&] { return !rt.submitted.empty(); });
        assert(rt.submitted[0].second == MR_REQUEST_MODEM_SET_RADIO_POWER);
        invId = rt.submitted[0].first;
        mr_output out{};
        out.kind = MR_OUTPUT_RESPONSE;
        out.invocation_id = invId;
        out.error = MR_RADIO_ERROR_NONE;
        out.value_present = 1;
        out.value.kind = MR_VALUE_MODEM_VOID;
        mr_output radioInd{};
        radioInd.kind = MR_OUTPUT_INDICATION;
        radioInd.indication.kind = MR_INDICATION_RADIO_STATE_CHANGED;
        radioInd.indication.radio_state = MR_RADIO_ON;
        mr_output mtkInd{};
        mtkInd.kind = MR_OUTPUT_INDICATION;
        mtkInd.indication.kind = MR_INDICATION_IMS_BEARER_INIT;
        mr_output simSwitchInd{};
        simSwitchInd.kind = MR_OUTPUT_INDICATION;
        simSwitchInd.indication.kind = MR_INDICATION_SIM_SWITCH_NEEDED;
        rt.batches.push_back({out, radioInd, mtkInd, simSwitchInd});
        rt.cv.notify_all();
    }

    {
        std::unique_lock lock(respIms->mu);
        respIms->cv.wait(lock, [&] { return !respIms->powerResponses.empty(); });
        assert(respIms->powerResponses.size() == 1);
        assert(respIms->powerResponses[0].first == 77 && respIms->powerResponses[0].second == RadioError::NONE);
    }
    assert(resp1->powerResponses.empty() && respSe->powerResponses.empty());

    {
        std::unique_lock lock(ind1->mu);
        ind1->cv.wait(lock, [&] { return ind1->connectedCount >= 1; });
    }
    {
        std::unique_lock lock(indIms->mu);
        indIms->cv.wait(lock, [&] { return indIms->connectedCount >= 1; });
    }
    {
        std::unique_lock lock(indSe->mu);
        indSe->cv.wait(lock, [&] { return indSe->connectedCount >= 1; });
    }
    {
        std::unique_lock lock(sinkMu);
        sinkCv.wait(lock, [&] { return sinkKinds.size() == 2; });
        assert(sinkKinds[0] == MR_INDICATION_IMS_BEARER_INIT);
        assert(sinkKinds[1] == MR_INDICATION_SIM_SWITCH_NEEDED);
    }

    assert(slot1.setRadioPower(88, false, false, false).isOk());
    {
        std::unique_lock lock(rt.mu);
        rt.cv.wait(lock, [&] { return rt.submitted.size() == 2; });
    }
    edge->stop();
    assert(resp1->powerResponses.size() == 1);
    assert(resp1->powerResponses[0].first == 88 && resp1->powerResponses[0].second == RadioError::RADIO_NOT_AVAILABLE);

    std::cout << "Edge lifecycle, imsSlot1 isolation, power predicate and clean shutdown passed\n";
    return 0;
}
