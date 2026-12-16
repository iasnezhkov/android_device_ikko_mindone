/*
 * SPDX-License-Identifier: Apache-2.0
 * SPDX-FileCopyrightText: 2026 The LineageOS Project
 */

#include "Indications.h"
#include "Conversions.h"
#include <aidl/android/hardware/radio/RadioIndicationType.h>
#include <aidl/android/hardware/radio/modem/IRadioModemIndication.h>
#include <aidl/android/hardware/radio/network/IRadioNetworkIndication.h>
#include <aidl/android/hardware/radio/sim/IRadioSimIndication.h>
#include <android-base/logging.h>
#include <limits>
#include <string>

namespace mindone::radio {
namespace radio = ::aidl::android::hardware::radio;
constexpr auto unsolicited = radio::RadioIndicationType::UNSOLICITED;
template <typename Interface, typename Function>
void invoke(const Snapshot& snapshot, Function function) {
    if (!snapshot.current() || !snapshot.indication) return;
    auto status = function(std::static_pointer_cast<Interface>(snapshot.indication));
    if (!status.isOk()) LOG(ERROR) << "Radio indication delivery failed: " << status.getDescription();
}
void Indications::setExternalSink(ExternalSink sink) {
    std::lock_guard lock(mutex_);
    externalSink_ = std::move(sink);
}
void Indications::connected(Service service, const Snapshot& snapshot) {
    auto& slot = connectedGenerations_[static_cast<size_t>(service)];
    if (!connected_ || !snapshot.current() || !snapshot.indication || slot == snapshot.generation()) return;
    slot = snapshot.generation();
    invoke<radio::modem::IRadioModemIndication>(snapshot, [](auto callback) {
        return callback->rilConnected(unsolicited);
    });
}
void Indications::initial(Service service, const Snapshot& snapshot) {
    std::lock_guard delivery(deliveryMutex_);
    radio::modem::RadioState state;
    std::optional<radio::network::SignalStrength> signal;
    {
        std::lock_guard lock(mutex_);
        state = radio_;
        signal = signal_;
    }
    if (service == Service::Modem || service == Service::ImsModem || service == Service::SeModem) {
        connected(service, snapshot);
        invoke<radio::modem::IRadioModemIndication>(snapshot, [state](auto callback) {
            return callback->radioStateChanged(unsolicited, state);
        });
    } else if (service == Service::Network || service == Service::ImsNetwork) {
        invoke<radio::network::IRadioNetworkIndication>(snapshot, [](auto callback) {
            return callback->networkStateChanged(unsolicited);
        });
        if (signal) invoke<radio::network::IRadioNetworkIndication>(snapshot, [&signal](auto callback) {
            return callback->currentSignalStrength(unsolicited, *signal);
        });
    } else if (service == Service::Sim || service == Service::ImsSim || service == Service::SeSim) {
        invoke<radio::sim::IRadioSimIndication>(snapshot, [](auto callback) {
            return callback->simStatusChanged(unsolicited);
        });
    }
}
void Indications::deliver(const mr_indication& indication, const std::function<Snapshot(Service)>& current) {
    std::lock_guard delivery(deliveryMutex_);
    const auto modem = current(Service::Modem);
    const auto imsModem = current(Service::ImsModem);
    const auto seModem = current(Service::SeModem);
    const auto network = current(Service::Network);
    const auto imsNetwork = current(Service::ImsNetwork);
    const auto sim = current(Service::Sim);
    const auto imsSim = current(Service::ImsSim);
    const auto seSim = current(Service::SeSim);
    switch (indication.kind) {
        case MR_INDICATION_NETWORK_STATE_CHANGED:
            for (const auto& target : {network, imsNetwork}) {
                invoke<radio::network::IRadioNetworkIndication>(target, [](auto callback) {
                    return callback->networkStateChanged(unsolicited);
                });
            }
            break;
        case MR_INDICATION_CURRENT_SIGNAL_STRENGTH: {
            radio::network::SignalStrength signal;
            if (!convert::signal(indication.signal, signal)) return;
            {
                std::lock_guard lock(mutex_);
                signal_ = signal;
            }
            for (const auto& target : {network, imsNetwork}) {
                invoke<radio::network::IRadioNetworkIndication>(target, [&signal](auto callback) {
                    return callback->currentSignalStrength(unsolicited, signal);
                });
            }
            break;
        }
        case MR_INDICATION_RADIO_STATE_CHANGED: {
            radio::modem::RadioState state;
            switch (indication.radio_state) {
                case MR_RADIO_UNAVAILABLE: state = radio::modem::RadioState::UNAVAILABLE; break;
                case MR_RADIO_OFF: state = radio::modem::RadioState::OFF; break;
                case MR_RADIO_ON: state = radio::modem::RadioState::ON; break;
                default: LOG(ERROR) << "Invalid runtime radio state"; return;
            }
            if (state == radio::modem::RadioState::UNAVAILABLE) {
                connected_ = false;
                connectedGenerations_.fill(std::nullopt);
            } else {
                connected_ = true;
                connected(Service::Modem, modem);
                connected(Service::ImsModem, imsModem);
                connected(Service::SeModem, seModem);
            }
            {
                std::lock_guard lock(mutex_);
                if (radio_ == state) return;
                radio_ = state;
            }
            for (const auto& target : {modem, imsModem, seModem}) {
                invoke<radio::modem::IRadioModemIndication>(target, [state](auto callback) {
                    return callback->radioStateChanged(unsolicited, state);
                });
            }
            break;
        }
        case MR_INDICATION_SIM_STATUS_CHANGED:
            for (const auto& target : {sim, imsSim, seSim}) {
                invoke<radio::sim::IRadioSimIndication>(target, [](auto callback) {
                    return callback->simStatusChanged(unsolicited);
                });
            }
            break;
        case MR_INDICATION_MODEM_RESET:
            if (resetGeneration_ && indication.generation <= *resetGeneration_) return;
            resetGeneration_ = indication.generation;
            connected_ = false;
            connectedGenerations_.fill(std::nullopt);
            {
                std::lock_guard lock(mutex_);
                signal_.reset();
                radio_ = radio::modem::RadioState::UNAVAILABLE;
            }
            for (const auto& target : {modem, imsModem, seModem}) {
                invoke<radio::modem::IRadioModemIndication>(target, [&indication](auto callback) {
                    return callback->modemReset(unsolicited, "runtime modem reset; cause unavailable; generation " + std::to_string(indication.generation));
                });
                invoke<radio::modem::IRadioModemIndication>(target, [](auto callback) {
                    return callback->radioStateChanged(unsolicited, radio::modem::RadioState::UNAVAILABLE);
                });
            }
            break;
        case MR_INDICATION_IMS_REGISTRATION_INFO:
        case MR_INDICATION_IMS_BEARER_INIT:
        case MR_INDICATION_IMS_BEARER_STATE_NOTIFY:
        case MR_INDICATION_CALL_INFO:
        case MR_INDICATION_INCOMING_CALL:
        case MR_INDICATION_SIM_SWITCH_NEEDED: {
            ExternalSink sink;
            {
                std::lock_guard lock(mutex_);
                sink = externalSink_;
            }
            if (sink) sink(indication);
            break;
        }
        default: LOG(ERROR) << "Unknown runtime indication " << indication.kind;
    }
}
}
