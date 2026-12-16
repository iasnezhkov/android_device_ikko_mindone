/*
 * SPDX-License-Identifier: Apache-2.0
 * SPDX-FileCopyrightText: 2026 The LineageOS Project
 */

#include "Edge.h"
#include "MtkRadioEx.h"
#include "RadioSap.h"
#include "generated/RadioConfig.h"
#include "generated/RadioData.h"
#include "generated/RadioIms.h"
#include "generated/RadioMessaging.h"
#include "generated/RadioModem.h"
#include "generated/RadioNetwork.h"
#include "generated/RadioSim.h"
#include "generated/RadioVoice.h"
#include <android-base/logging.h>
#include <android/binder_manager.h>
#include <android/binder_process.h>
#include <cutils/properties.h>
#include <sys/system_properties.h>
#include <unistd.h>
#include <cstdlib>
#include <string>
#include <thread>
#include <vector>

namespace mindone::radio {
namespace {
constexpr useconds_t kPredicateWaitRetryUs = 200000;

bool readAirplaneMode() {
    return property_get_bool("persist.radio.airplane_mode_on", 0) != 0;
}

bool readWfcEnabled() {
    return property_get_int32("persist.vendor.mtk.wfc.enable", 0) != 0;
}

bool readSingleSim() {
    char value[PROPERTY_VALUE_MAX] = {};
    property_get("persist.radio.multisim.config", value, "");
    const std::string cfg(value);
    return cfg.empty() || cfg == "ssss" || cfg == "ss";
}

bool readInitialModemOff() {
    return property_get_int32("vendor.ril.ipo.radiooff", 0) != 0;
}

void watchPowerPredicate(std::weak_ptr<Edge> weakEdge) {
    uint32_t serial = __system_property_area_serial();
    bool lastAirplane = readAirplaneMode();
    bool lastWfc = readWfcEnabled();
    if (auto edge = weakEdge.lock()) {
        edge->setPowerPredicate(lastAirplane, lastWfc);
    }
    for (;;) {
        uint32_t next = serial;
        if (!__system_property_wait(nullptr, serial, &next, nullptr)) {
            usleep(kPredicateWaitRetryUs);
            continue;
        }
        serial = next;
        const bool airplane = readAirplaneMode();
        const bool wfc = readWfcEnabled();
        if (airplane == lastAirplane && wfc == lastWfc) {
            continue;
        }
        lastAirplane = airplane;
        lastWfc = wfc;
        auto edge = weakEdge.lock();
        if (!edge) {
            return;
        }
        edge->setPowerPredicate(airplane, wfc);
    }
}

void publishRawBinder(const char* descriptor, const char* instance, BinderRef binder,
                      std::vector<BinderRef>& rawServices) {
    const auto name = std::string(descriptor) + "/" + instance;
    CHECK(AServiceManager_isDeclared(name.c_str())) << name;
    CHECK_EQ(AServiceManager_addService(binder.ptr, name.c_str()), STATUS_OK) << name;
    rawServices.push_back(std::move(binder));
}
}

template <typename Interface, typename... Args>
void publish(const std::shared_ptr<Edge>& edge, const char* instance,
             std::vector<std::shared_ptr<::ndk::ICInterface>>& services, Args&&... args) {
    const auto name = std::string(Interface::descriptor) + "/" + instance;
    CHECK(AServiceManager_isDeclared(name.c_str())) << name;
    auto service = ::ndk::SharedRefBase::make<Interface>(edge, std::forward<Args>(args)...);
    CHECK_EQ(AServiceManager_addService(service->asBinder().get(), name.c_str()), STATUS_OK) << name;
    services.push_back(std::move(service));
}
}

int main(int argc, char** argv) {
    static_cast<void>(argc);
    android::base::InitLogging(argv, android::base::LogdLogger(android::base::RADIO));
    ABinderProcess_setThreadPoolMaxThreadCount(4);
    ABinderProcess_startThreadPool();
    auto edge = std::make_shared<mindone::radio::Edge>(mindone::radio::makeRoutes());
    auto mtk = std::make_shared<mindone::radio::MtkRadioExManager>(edge);
    edge->setIndicationSink([weakMtk = std::weak_ptr<mindone::radio::MtkRadioExManager>(mtk)](const mr_indication& indication) {
        if (indication.kind == MR_INDICATION_SIM_SWITCH_NEEDED) {
            property_set("persist.vendor.radio.simswitch", "1");
            return;
        }
        if (auto target = weakMtk.lock()) target->onIndication(indication);
    });
    CHECK(edge->start(mindone::radio::readSingleSim(), mindone::radio::readInitialModemOff()));
    std::thread(mindone::radio::watchPowerPredicate, std::weak_ptr<mindone::radio::Edge>(edge)).detach();

    std::vector<std::shared_ptr<::ndk::ICInterface>> services;
    std::vector<mindone::radio::BinderRef> rawServices;
    mindone::radio::publish<mindone::radio::RadioConfig>(edge, "default", services);
    mindone::radio::publish<mindone::radio::RadioData>(edge, "slot1", services);
    mindone::radio::publish<mindone::radio::RadioMessaging>(edge, "slot1", services);
    mindone::radio::publish<mindone::radio::RadioModem>(edge, "slot1", services, mindone::radio::Service::Modem);
    mindone::radio::publish<mindone::radio::RadioModem>(edge, "imsSlot1", services, mindone::radio::Service::ImsModem);
    mindone::radio::publish<mindone::radio::RadioModem>(edge, "se1", services, mindone::radio::Service::SeModem);
    mindone::radio::publish<mindone::radio::RadioNetwork>(edge, "slot1", services, mindone::radio::Service::Network);
    mindone::radio::publish<mindone::radio::RadioNetwork>(edge, "imsSlot1", services, mindone::radio::Service::ImsNetwork);
    mindone::radio::publish<mindone::radio::RadioSim>(edge, "slot1", services, mindone::radio::Service::Sim);
    mindone::radio::publish<mindone::radio::RadioSim>(edge, "imsSlot1", services, mindone::radio::Service::ImsSim);
    mindone::radio::publish<mindone::radio::RadioSim>(edge, "se1", services, mindone::radio::Service::SeSim);
    mindone::radio::publish<mindone::radio::RadioVoice>(edge, "slot1", services, mindone::radio::Service::Voice);
    mindone::radio::publish<mindone::radio::RadioVoice>(edge, "imsSlot1", services, mindone::radio::Service::ImsVoice);
    mindone::radio::publish<mindone::radio::RadioIms>(edge, "slot1", services);
    mindone::radio::publish<mindone::radio::RadioSap>(edge, "slot1", services);
    mindone::radio::publishRawBinder(mindone::radio::MtkRadioExManager::kImsDescriptor, "slot1",
                                     mtk->createImsBinder(), rawServices);
    mindone::radio::publishRawBinder(mindone::radio::MtkRadioExManager::kVoiceDescriptor, "slot1",
                                     mtk->createVoiceBinder(), rawServices);
    mindone::radio::publishRawBinder(mindone::radio::MtkRadioExManager::kModemDescriptor, "slot1",
                                     mtk->createModemBinder(), rawServices);

    ABinderProcess_joinThreadPool();
    edge->stop();
    return EXIT_FAILURE;
}
