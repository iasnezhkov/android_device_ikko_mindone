/*
 * SPDX-FileCopyrightText: 2026 The LineageOS Project
 * SPDX-License-Identifier: Apache-2.0
 */

#define LOG_TAG "rild-mindone"

#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <termios.h>
#include <unistd.h>

#include <cutils/properties.h>
#include <log/log.h>
#include <sys/system_properties.h>

#include <atomic>
#include <thread>
#include <vector>

#include "MainProtocolFix.h"
#include "ModemPowerShim.h"

extern "C" {
using RIL_Token = void*;
using RIL_TimedCallback = void (*)(void*);
using RIL_RequestFunc = void (*)(int request, void* data, size_t datalen, RIL_Token t, int slot_id);
using RIL_StateRequestFunc = int (*)(int slot_id);

struct RIL_RadioFunctions {
    int version;
    RIL_RequestFunc onRequest;
    RIL_StateRequestFunc onStateRequest;
    void* reserved[4];
};

void RIL_onRequestComplete(RIL_Token token, int error, void* response, size_t length);
void RIL_onUnsolicitedResponse(int response, const void* data, size_t length, int socket_id);
void RIL_requestTimedCallback(RIL_TimedCallback callback, void* parameter,
                              const struct timeval* relative_time);
void RIL_onRequestAck(RIL_Token token);

struct RIL_Env {
    decltype(&RIL_onRequestComplete) OnRequestComplete;
    decltype(&RIL_onUnsolicitedResponse) OnUnsolicitedResponse;
    decltype(&RIL_requestTimedCallback) RequestTimedCallback;
    decltype(&RIL_onRequestAck) OnRequestAck;
};

const RIL_RadioFunctions* RIL_Init(const RIL_Env* env, int argc, char** argv);
const RIL_RadioFunctions* RIL_SAP_Init(const RIL_Env* env, int argc, char** argv);
void RIL_startEventLoop();
void RIL_initReadAndWriteLockOwnerListMutex();
void RIL_register(const RIL_RadioFunctions* functions);
void RIL_register_socket(decltype(&RIL_SAP_Init) initialize, int socket_type, int argc,
                         char** argv);
void rilc_thread_pool();
}

static_assert(sizeof(RIL_Env) == 32);
static_assert(offsetof(RIL_Env, OnRequestComplete) == 0);
static_assert(offsetof(RIL_Env, OnUnsolicitedResponse) == 8);
static_assert(offsetof(RIL_Env, RequestTimedCallback) == 16);
static_assert(offsetof(RIL_Env, OnRequestAck) == 24);

static_assert(sizeof(RIL_RadioFunctions) == 56);
static_assert(offsetof(RIL_RadioFunctions, version) == 0);
static_assert(offsetof(RIL_RadioFunctions, onRequest) == 8);
static_assert(offsetof(RIL_RadioFunctions, onStateRequest) == 16);

namespace {

constexpr time_t kPowerOffTimeoutSec = 15;
constexpr time_t kPowerOnTimeoutSec = 3;
constexpr time_t kRadioOffTimeoutSec = 15;
constexpr long kPredicateWatchBackoffUs = 200000;

RIL_Env g_orig_env = {};
std::atomic<RIL_RequestFunc> g_orig_on_request{nullptr};
std::atomic<RIL_StateRequestFunc> g_orig_on_state_request{nullptr};
std::atomic<mindone::ModemPowerShim*> g_modem_power_shim{nullptr};

bool IsAirplaneModeOn() {
    return property_get_bool("persist.radio.airplane_mode_on", 0) != 0;
}

bool IsWfcEnabled() {
    return property_get_int32("persist.vendor.mtk.wfc.enable", 0) != 0;
}

bool ShouldPowerOffModemForAirplaneMode() {
    return IsAirplaneModeOn() && !IsWfcEnabled();
}

bool IsModemPoweredOffAtInit() {
    return property_get_int32("vendor.ril.ipo.radiooff", 0) == 1;
}

int MainProtocolSlot() {
    int sim_switch = property_get_int32("persist.vendor.radio.simswitch", 1);
    return sim_switch > 0 ? sim_switch - 1 : 0;
}

bool IsSingleSimMode() {
    char multisim[PROPERTY_VALUE_MAX] = {};
    property_get("persist.radio.multisim.config", multisim, "ss");
    return strcmp(multisim, "ss") == 0;
}

void RepairSingleSimMainProtocolIfNeeded() {
    if (!IsSingleSimMode()) {
        return;
    }
    constexpr const char* kAtChannelPath = "/dev/radio/pttycmd1";
    constexpr int kAtTimeoutMs = 2000;
    constexpr int kOpenTimeoutMs = 2000;
    constexpr int kPtyRecreateTimeoutMs = 1000;

    mindone::MuxPtySnapshot before_snap;
    int fd = -1;
    const int64_t open_deadline = mindone::monotonicNowMs() + kOpenTimeoutMs;
    for (;;) {
        before_snap = mindone::captureMuxPtySnapshot(kAtChannelPath);
        fd = open(kAtChannelPath, O_RDWR | O_NOCTTY | O_NONBLOCK | O_CLOEXEC);
        if (fd >= 0) {
            break;
        }
        if ((errno != ENOENT && errno != EAGAIN) || mindone::monotonicNowMs() >= open_deadline) {
            ALOGW("Skip pre-init ES3G check: cannot open %s (%s)", kAtChannelPath, strerror(errno));
            return;
        }
        usleep(50000);
    }

    if (isatty(fd)) {
        struct termios tio = {};
        if (tcgetattr(fd, &tio) == 0) {
            cfmakeraw(&tio);
            (void)tcsetattr(fd, TCSANOW, &tio);
        }
    }

    mindone::MainProtocolFixReport report;
    const mindone::MainProtocolFixOutcome outcome = mindone::ensureSingleSimMainProtocol(
            true, [fd](const char* cmd) { return mindone::sendAtOnFd(fd, cmd, kAtTimeoutMs); },
            [](const char* value) {
                char current[PROPERTY_VALUE_MAX] = {};
                property_get("persist.vendor.radio.simswitch", current, "");
                if (strcmp(current, value) != 0) {
                    property_set("persist.vendor.radio.simswitch", value);
                }
            },
            &report);
    close(fd);
    if (before_snap.valid &&
        !mindone::waitForMuxPtyRecreate(kAtChannelPath, before_snap, kPtyRecreateTimeoutMs)) {
        ALOGW("Pre-init ES3G check: timed out waiting for %s PTY recreate", kAtChannelPath);
    }

    switch (outcome) {
        case mindone::MainProtocolFixOutcome::kAlreadySlot1:
            ALOGI("Pre-init ES3G check: main protocol already on SIM1");
            break;
        case mindone::MainProtocolFixOutcome::kFixedImmediate:
            ALOGW("Pre-init ES3G fix: switched main protocol mask %d -> %d", report.initial_mask,
                  report.final_mask);
            break;
        case mindone::MainProtocolFixOutcome::kFixedPendingReboot:
            ALOGW("Pre-init ES3G fix: wrote SIM1 main protocol for mask %d (pending modem reset)",
                  report.initial_mask);
            break;
        case mindone::MainProtocolFixOutcome::kWriteFailed:
            ALOGE("Pre-init ES3G fix failed for stale mask %d", report.initial_mask);
            break;
        case mindone::MainProtocolFixOutcome::kQueryFailed:
            ALOGW("Pre-init ES3G query failed; continuing to RIL_Init");
            break;
        case mindone::MainProtocolFixOutcome::kSkippedNonSingleSim:
            break;
    }
}

void OnTransitionTimeoutCallback(void* param) {
    auto* generation = static_cast<uint64_t*>(param);
    const uint64_t gen = *generation;
    delete generation;
    auto* shim = g_modem_power_shim.load(std::memory_order_acquire);
    if (shim != nullptr) {
        shim->onTransitionTimeout(gen);
    }
}

void ScheduleTransitionTimeout(uint64_t generation, int request) {
    static const struct timeval kPowerOffTimeout = {kPowerOffTimeoutSec, 0};
    static const struct timeval kPowerOnTimeout = {kPowerOnTimeoutSec, 0};
    static const struct timeval kRadioOffTimeout = {kRadioOffTimeoutSec, 0};
    const struct timeval* timeout = &kPowerOffTimeout;
    if (request == mindone::kRequestModemPowerOn) {
        timeout = &kPowerOnTimeout;
    } else if (request == mindone::kRequestRadioPower) {
        timeout = &kRadioOffTimeout;
    }
    auto* param = new uint64_t(generation);
    g_orig_env.RequestTimedCallback(&OnTransitionTimeoutCallback, param, timeout);
}

void WatchModemPowerPredicate() {
    uint32_t serial = __system_property_area_serial();
    bool last = ShouldPowerOffModemForAirplaneMode();
    for (;;) {
        uint32_t next = serial;
        if (!__system_property_wait(nullptr, serial, &next, nullptr)) {
            usleep(kPredicateWatchBackoffUs);
            continue;
        }
        serial = next;
        const bool now = ShouldPowerOffModemForAirplaneMode();
        if (now == last) {
            continue;
        }
        last = now;
        auto* shim = g_modem_power_shim.load(std::memory_order_acquire);
        if (shim == nullptr) {
            continue;
        }
        ALOGI("Modem power predicate changed: airplane %d wfc %d -> power off %d",
              static_cast<int>(IsAirplaneModeOn()), static_cast<int>(IsWfcEnabled()),
              static_cast<int>(now));
        shim->onPredicateChanged();
    }
}

void ShimOnRequest(int request, void* data, size_t datalen, RIL_Token token, int slot_id) {
    auto* shim = g_modem_power_shim.load(std::memory_order_acquire);
    if (shim != nullptr) {
        shim->onRequest(request, data, datalen, token, slot_id);
        return;
    }
    auto orig = g_orig_on_request.load(std::memory_order_acquire);
    if (orig != nullptr) {
        orig(request, data, datalen, token, slot_id);
    }
}

int ShimOnStateRequest(int slot_id) {
    auto* shim = g_modem_power_shim.load(std::memory_order_acquire);
    if (shim != nullptr && shim->shouldReportRadioOff()) {
        return mindone::kRadioStateOff;
    }
    auto orig = g_orig_on_state_request.load(std::memory_order_acquire);
    return orig != nullptr ? orig(slot_id) : mindone::kRadioStateOff;
}

void ShimOnRequestComplete(RIL_Token token, int error, void* response, size_t length) {
    auto* shim = g_modem_power_shim.load(std::memory_order_acquire);
    if (shim != nullptr) {
        shim->onRequestComplete(token, error, response, length);
        return;
    }
    g_orig_env.OnRequestComplete(token, error, response, length);
}

void ShimOnRequestAck(RIL_Token token) {
    auto* shim = g_modem_power_shim.load(std::memory_order_acquire);
    if (shim != nullptr && shim->isSyntheticToken(token)) {
        return;
    }
    g_orig_env.OnRequestAck(token);
}

}

template <typename T>
static T LoadSymbol(void* library, const char* name) {
    dlerror();
    auto symbol = reinterpret_cast<T>(dlsym(library, name));
    const char* error = dlerror();
    if (error != nullptr || symbol == nullptr) {
        ALOGE("Cannot resolve %s: %s", name, error != nullptr ? error : "null symbol");
        return nullptr;
    }
    return symbol;
}

int main(int argc, char** argv) {
    const char* library_path = "libmtk-ril.so";
    char default_client_id[] = "0";
    char* client_id = default_client_id;
    int argument_start = argc;
    bool explicit_arguments = false;
    for (int i = 1; i < argc; ++i) {
        if (strcmp(argv[i], "--") == 0) {
            argument_start = i + 1;
            explicit_arguments = true;
            break;
        }
        if (strcmp(argv[i], "-l") == 0 && i + 1 < argc) {
            library_path = argv[++i];
        } else if (strcmp(argv[i], "-c") == 0 && i + 1 < argc) {
            client_id = argv[++i];
        } else {
            ALOGE("Usage: %s [-l library] [-c client_id] [-- library_arguments]", argv[0]);
            return EXIT_FAILURE;
        }
    }

    std::vector<char*> ril_arguments{argv[0]};
    char property_arguments[PROPERTY_VALUE_MAX] = {};
    if (explicit_arguments) {
        for (int i = argument_start; i < argc; ++i) {
            ril_arguments.push_back(argv[i]);
        }
    } else {
        property_get("vendor.rild.libargs", property_arguments, "");
        char* state = nullptr;
        for (char* argument = strtok_r(property_arguments, " ", &state); argument != nullptr;
             argument = strtok_r(nullptr, " ", &state)) {
            ril_arguments.push_back(argument);
        }
    }
    char client_option[] = "-c";
    ril_arguments.push_back(client_option);
    ril_arguments.push_back(client_id);
    const int ril_argc = static_cast<int>(ril_arguments.size());
    ril_arguments.push_back(nullptr);

    void* fusion = dlopen("librilfusion.so", RTLD_NOW | RTLD_GLOBAL);
    if (fusion == nullptr) {
        ALOGE("Cannot load librilfusion.so: %s", dlerror());
        return EXIT_FAILURE;
    }
    auto start_event_loop = LoadSymbol<decltype(&RIL_startEventLoop)>(fusion, "RIL_startEventLoop");
    auto initialize_locks = LoadSymbol<decltype(&RIL_initReadAndWriteLockOwnerListMutex)>(
            fusion, "RIL_initReadAndWriteLockOwnerListMutex");
    auto register_radio = LoadSymbol<decltype(&RIL_register)>(fusion, "RIL_register");
    auto thread_pool = LoadSymbol<decltype(&rilc_thread_pool)>(fusion, "rilc_thread_pool");
    g_orig_env = {
            LoadSymbol<decltype(&RIL_onRequestComplete)>(fusion, "RIL_onRequestComplete"),
            LoadSymbol<decltype(&RIL_onUnsolicitedResponse)>(fusion, "RIL_onUnsolicitedResponse"),
            LoadSymbol<decltype(&RIL_requestTimedCallback)>(fusion, "RIL_requestTimedCallback"),
            LoadSymbol<decltype(&RIL_onRequestAck)>(fusion, "RIL_onRequestAck"),
    };
    if (start_event_loop == nullptr || initialize_locks == nullptr || register_radio == nullptr ||
        thread_pool == nullptr || g_orig_env.OnRequestComplete == nullptr ||
        g_orig_env.OnUnsolicitedResponse == nullptr || g_orig_env.RequestTimedCallback == nullptr ||
        g_orig_env.OnRequestAck == nullptr) {
        return EXIT_FAILURE;
    }

    static const RIL_Env wrapped_env = {
            &ShimOnRequestComplete,
            g_orig_env.OnUnsolicitedResponse,
            g_orig_env.RequestTimedCallback,
            &ShimOnRequestAck,
    };

    auto* shim = new mindone::ModemPowerShim(
            [](int request, void* data, size_t datalen, RIL_Token token, int slot_id) {
                auto orig = g_orig_on_request.load(std::memory_order_acquire);
                if (orig != nullptr) {
                    orig(request, data, datalen, token, slot_id);
                }
            },
            [](RIL_Token token, int error, void* response, size_t length) {
                g_orig_env.OnRequestComplete(token, error, response, length);
            },
            &ShouldPowerOffModemForAirplaneMode, &MainProtocolSlot, &ScheduleTransitionTimeout,
            IsModemPoweredOffAtInit());
    g_modem_power_shim.store(shim, std::memory_order_release);

    RepairSingleSimMainProtocolIfNeeded();

    void* implementation = dlopen(library_path, RTLD_NOW);
    if (implementation == nullptr) {
        ALOGE("Cannot load %s: %s", library_path, dlerror());
        return EXIT_FAILURE;
    }
    start_event_loop();
    auto initialize = LoadSymbol<decltype(&RIL_Init)>(implementation, "RIL_Init");
    if (initialize == nullptr) {
        return EXIT_FAILURE;
    }
    dlerror();
    auto initialize_sap = reinterpret_cast<decltype(&RIL_SAP_Init)>(
            dlsym(implementation, "RIL_SAP_Init"));
    const char* sap_error = dlerror();
    if (sap_error != nullptr || initialize_sap == nullptr) {
        ALOGW("Optional RIL_SAP_Init unavailable in %s", library_path);
        initialize_sap = nullptr;
    }
    initialize_locks();
    const RIL_RadioFunctions* functions = initialize(&wrapped_env, ril_argc, ril_arguments.data());
    if (functions == nullptr || functions->onRequest == nullptr) {
        ALOGE("RIL_Init returned null");
        return EXIT_FAILURE;
    }
    g_orig_on_request.store(functions->onRequest, std::memory_order_release);
    g_orig_on_state_request.store(functions->onStateRequest, std::memory_order_release);

    static RIL_RadioFunctions wrapped_functions = {};
    wrapped_functions = *functions;
    wrapped_functions.onRequest = &ShimOnRequest;
    if (functions->onStateRequest != nullptr) {
        wrapped_functions.onStateRequest = &ShimOnStateRequest;
    }
    register_radio(&wrapped_functions);

    std::thread(&WatchModemPowerPredicate).detach();

    if (initialize_sap != nullptr) {
        auto register_socket =
                LoadSymbol<decltype(&RIL_register_socket)>(fusion, "RIL_register_socket");
        if (register_socket == nullptr) {
            return EXIT_FAILURE;
        }
        register_socket(initialize_sap, 1, ril_argc, ril_arguments.data());
    }
    thread_pool();
    ALOGE("rilc_thread_pool returned unexpectedly");
    return EXIT_FAILURE;
}
