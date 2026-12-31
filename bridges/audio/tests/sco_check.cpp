/*
 * SPDX-FileCopyrightText: 2026 The LineageOS Project
 * SPDX-License-Identifier: Apache-2.0
 */

#include <cassert>
#include <cerrno>
#include <cmath>
#include <iostream>
#include <limits>
#include <memory>
#include <vector>

#include "BluetoothMindone.h"
#include "ModuleMindone.h"
#include "StreamMindone.h"

extern "C" {
void sco_test_reset(void);
void sco_test_set_in_call(bool in_call, bool bt_sco_voice);
void sco_test_set_change_error(int err);
void sco_test_set_nrec_error(int err);
bool sco_test_bt_wb(void);
bool sco_test_bt_nrec(void);
unsigned int sco_test_nrec_mode_changes(void);
bool sco_test_out_reopen_pending(void);
bool sco_test_other_out_reopen_pending(void);
bool sco_test_in_reopen_pending(void);
void sco_test_clear_reopen_flags(void);
unsigned int sco_test_voice_change_count(void);
unsigned int sco_test_open_count(void);
unsigned int sco_test_close_count(void);
void sco_test_set_patch_create_error(int err);
unsigned int sco_test_patch_create_count(void);
unsigned int sco_test_patch_release_count(void);
audio_patch_handle_t sco_test_last_released_handle(void);
bool sco_test_released_before_create(void);
float sco_test_voice_volume(void);
unsigned int sco_test_voice_volume_calls(void);
void sco_test_set_voice_volume_error(int err);
}

namespace aidl::android::hardware::audio::core::mindone {

DriverMindone::DriverMindone(StreamContext& context, bool isInput,
                             std::shared_ptr<LegacyBackend> backend)
    : mBackend(std::move(backend)), mDriverContext(context), mIsInput(isInput) {}

::android::status_t DriverMindone::init(DriverCallbackInterface*) { return ::android::OK; }
::android::status_t DriverMindone::drain(StreamDescriptor::DrainMode) { return ::android::OK; }
::android::status_t DriverMindone::flush() { return ::android::OK; }
::android::status_t DriverMindone::pause() { return ::android::OK; }
::android::status_t DriverMindone::standby() { return ::android::OK; }
::android::status_t DriverMindone::start() { return ::android::OK; }
::android::status_t DriverMindone::transfer(void*, size_t, size_t*, int32_t*) {
    return ::android::OK;
}
::android::status_t DriverMindone::refinePosition(StreamDescriptor::Position*) {
    return ::android::OK;
}
void DriverMindone::shutdown() {}

StreamInMindone::StreamInMindone(
        StreamContext&& context,
        const ::aidl::android::hardware::audio::common::SinkMetadata&,
        const std::vector<::aidl::android::media::audio::common::MicrophoneInfo>&,
        std::shared_ptr<LegacyBackend> backend)
    : DriverMindone(context, true, std::move(backend)) {}

StreamInMindone::~StreamInMindone() {}

ndk::ScopedAStatus StreamInMindone::setConnectedDevices(
        const std::vector<::aidl::android::media::audio::common::AudioDevice>&) {
    return ndk::ScopedAStatus::ok();
}

ndk::ScopedAStatus StreamInMindone::updateMetadataCommon(const Metadata&) {
    return ndk::ScopedAStatus::ok();
}

StreamOutMindone::StreamOutMindone(
        StreamContext&& context,
        const ::aidl::android::hardware::audio::common::SourceMetadata&,
        const std::optional<::aidl::android::media::audio::common::AudioOffloadInfo>&,
        std::shared_ptr<LegacyBackend> backend)
    : DriverMindone(context, false, std::move(backend)) {}

StreamOutMindone::~StreamOutMindone() {}

ndk::ScopedAStatus StreamOutMindone::setConnectedDevices(
        const std::vector<::aidl::android::media::audio::common::AudioDevice>&) {
    return ndk::ScopedAStatus::ok();
}

}

using aidl::android::hardware::audio::common::RecordTrackMetadata;
using aidl::android::hardware::audio::common::SinkMetadata;
using aidl::android::hardware::audio::core::IBluetooth;
using aidl::android::hardware::audio::core::Module;
using aidl::android::hardware::audio::core::mindone::BluetoothMindone;
using aidl::android::hardware::audio::core::mindone::LegacyBackend;
using aidl::android::hardware::audio::core::mindone::ModuleMindone;
using aidl::android::media::audio::common::AudioSource;
using aidl::android::media::audio::common::Boolean;
using aidl::android::media::audio::common::Float;
using aidl::android::media::audio::common::Int;

namespace {
#include "stream_source_prod.inc"
}

using ScoConfig = IBluetooth::ScoConfig;
using HfpConfig = IBluetooth::HfpConfig;

int main() {
    sco_test_reset();
    {
        auto backend = LegacyBackend::open();
        assert(backend != nullptr);
        assert(sco_test_open_count() == 1);

        auto config = std::make_unique<Module::Configuration>();
        std::shared_ptr<Module> module =
                ndk::SharedRefBase::make<ModuleMindone>(std::move(config), backend);

        auto nullStatus = module->getBluetooth(nullptr);
        assert(!nullStatus.isOk());
        assert(nullStatus.getExceptionCode() == EX_ILLEGAL_ARGUMENT);

        std::shared_ptr<IBluetooth> bt1;
        std::shared_ptr<IBluetooth> bt2;
        assert(module->getBluetooth(&bt1).isOk());
        assert(bt1 != nullptr);
        assert(module->getBluetooth(&bt2).isOk());
        assert(bt1 == bt2);

        ScoConfig applied;
        assert(bt1->setScoConfig(ScoConfig{}, &applied).isOk());
        assert(applied.mode == ScoConfig::Mode::SCO);
        assert(applied.isEnabled.has_value() && !applied.isEnabled->value);
        assert(applied.isNrecEnabled.has_value() && !applied.isNrecEnabled->value);
        assert(!sco_test_bt_wb());
        assert(!sco_test_out_reopen_pending());
        assert(!sco_test_in_reopen_pending());
        assert(sco_test_voice_change_count() == 0);

        ScoConfig wbReq;
        wbReq.mode = ScoConfig::Mode::SCO_WB;
        assert(bt1->setScoConfig(wbReq, &applied).isOk());
        assert(applied.mode == ScoConfig::Mode::SCO_WB);
        assert(sco_test_bt_wb());
        assert(sco_test_out_reopen_pending());
        assert(!sco_test_other_out_reopen_pending());
        assert(sco_test_in_reopen_pending());
        assert(sco_test_voice_change_count() == 0);

        sco_test_clear_reopen_flags();
        ScoConfig partial;
        partial.isEnabled = Boolean{true};
        partial.isNrecEnabled = Boolean{true};
        partial.debugName = std::string("HFP-Test");
        assert(bt1->setScoConfig(partial, &applied).isOk());
        assert(applied.mode == ScoConfig::Mode::SCO_WB);
        assert(applied.isEnabled.has_value() && applied.isEnabled->value);
        assert(applied.isNrecEnabled.has_value() && applied.isNrecEnabled->value);
        assert(applied.debugName.has_value() && *applied.debugName == "HFP-Test");
        assert(sco_test_bt_wb());
        assert(!sco_test_out_reopen_pending());
        assert(!sco_test_in_reopen_pending());

        ScoConfig nbReq;
        nbReq.mode = ScoConfig::Mode::SCO;
        assert(bt1->setScoConfig(nbReq, &applied).isOk());
        assert(applied.mode == ScoConfig::Mode::SCO);
        assert(!sco_test_bt_wb());
        assert(sco_test_out_reopen_pending());
        assert(!sco_test_other_out_reopen_pending());
        assert(sco_test_in_reopen_pending());
        assert(sco_test_voice_change_count() == 0);

        sco_test_clear_reopen_flags();
        sco_test_set_in_call(true, true);
        assert(bt1->setScoConfig(wbReq, &applied).isOk());
        assert(applied.mode == ScoConfig::Mode::SCO_WB);
        assert(sco_test_bt_wb());
        assert(sco_test_voice_change_count() == 1);
        assert(sco_test_out_reopen_pending());
        assert(sco_test_in_reopen_pending());

        sco_test_clear_reopen_flags();
        assert(bt1->setScoConfig(wbReq, &applied).isOk());
        assert(applied.mode == ScoConfig::Mode::SCO_WB);
        assert(sco_test_voice_change_count() == 1);
        assert(!sco_test_out_reopen_pending());
        assert(!sco_test_in_reopen_pending());

        assert(bt1->setScoConfig(nbReq, &applied).isOk());
        assert(applied.mode == ScoConfig::Mode::SCO);
        assert(!sco_test_bt_wb());
        assert(sco_test_voice_change_count() == 2);

        ScoConfig swbReq;
        swbReq.mode = ScoConfig::Mode::SCO_SWB;
        swbReq.isEnabled = Boolean{false};
        auto swbStatus = bt1->setScoConfig(swbReq, &applied);
        assert(!swbStatus.isOk());
        assert(swbStatus.getExceptionCode() == EX_UNSUPPORTED_OPERATION);
        assert(!sco_test_bt_wb());
        assert(sco_test_voice_change_count() == 2);
        assert(bt1->setScoConfig(ScoConfig{}, &applied).isOk());
        assert(applied.isEnabled.has_value() && applied.isEnabled->value);
        assert(applied.mode == ScoConfig::Mode::SCO);

        ScoConfig badMode;
        badMode.mode = static_cast<ScoConfig::Mode>(99);
        auto badModeStatus = bt1->setScoConfig(badMode, &applied);
        assert(!badModeStatus.isOk());
        assert(badModeStatus.getExceptionCode() == EX_ILLEGAL_ARGUMENT);

        auto nullResult = bt1->setScoConfig(wbReq, nullptr);
        assert(!nullResult.isOk());
        assert(nullResult.getExceptionCode() == EX_ILLEGAL_ARGUMENT);

        sco_test_clear_reopen_flags();
        sco_test_set_change_error(-ETIMEDOUT);
        auto errStatus = bt1->setScoConfig(wbReq, &applied);
        assert(!errStatus.isOk());
        assert(errStatus.getExceptionCode() == EX_ILLEGAL_STATE);
        assert(sco_test_voice_change_count() == 3);
        assert(!sco_test_bt_wb());
        assert(!sco_test_out_reopen_pending());
        assert(!sco_test_in_reopen_pending());
        assert(bt1->setScoConfig(ScoConfig{}, &applied).isOk());
        assert(applied.mode == ScoConfig::Mode::SCO);

        sco_test_set_change_error(0);
        assert(bt1->setScoConfig(wbReq, &applied).isOk());
        assert(applied.mode == ScoConfig::Mode::SCO_WB);
        assert(sco_test_bt_wb());
        assert(sco_test_voice_change_count() == 4);
        assert(sco_test_out_reopen_pending());
        assert(sco_test_in_reopen_pending());

        HfpConfig hfpApplied;
        assert(bt1->setHfpConfig(HfpConfig{}, &hfpApplied).isOk());
        assert(hfpApplied.isEnabled.has_value() && !hfpApplied.isEnabled->value);
        assert(hfpApplied.sampleRate.has_value() && hfpApplied.sampleRate->value == 8000);
        assert(hfpApplied.volume.has_value() && hfpApplied.volume->value == HfpConfig::VOLUME_MAX);
        assert(sco_test_voice_volume_calls() == 0);

        HfpConfig hfpDisabledReq;
        hfpDisabledReq.isEnabled = Boolean{false};
        hfpDisabledReq.sampleRate = Int{8000};
        hfpDisabledReq.volume = Float{0.25f};
        assert(bt1->setHfpConfig(hfpDisabledReq, &hfpApplied).isOk());
        assert(hfpApplied.isEnabled.has_value() && !hfpApplied.isEnabled->value);
        assert(hfpApplied.sampleRate->value == 8000);
        assert(hfpApplied.volume->value == 0.25f);
        assert(sco_test_bt_wb());
        assert(sco_test_voice_volume_calls() == 0);

        HfpConfig hfpReq;
        hfpReq.isEnabled = Boolean{true};
        hfpReq.sampleRate = Int{16000};
        hfpReq.volume = Float{0.5f};
        assert(bt1->setHfpConfig(hfpReq, &hfpApplied).isOk());
        assert(hfpApplied.isEnabled.has_value() && hfpApplied.isEnabled->value);
        assert(hfpApplied.sampleRate.has_value() && hfpApplied.sampleRate->value == 16000);
        assert(hfpApplied.volume.has_value() && hfpApplied.volume->value == 0.5f);
        assert(sco_test_bt_wb());
        assert(sco_test_voice_volume_calls() == 1);
        assert(sco_test_voice_volume() == 0.5f);

        HfpConfig hfpDisable;
        hfpDisable.isEnabled = Boolean{false};
        hfpDisable.volume = Float{0.75f};
        assert(bt1->setHfpConfig(hfpDisable, &hfpApplied).isOk());
        assert(!hfpApplied.isEnabled->value);
        assert(hfpApplied.volume->value == 0.75f);
        assert(sco_test_voice_volume_calls() == 1);
        assert(sco_test_voice_volume() == 0.5f);

        HfpConfig hfpReenable;
        hfpReenable.isEnabled = Boolean{true};
        assert(bt1->setHfpConfig(hfpReenable, &hfpApplied).isOk());
        assert(hfpApplied.isEnabled->value);
        assert(sco_test_voice_volume_calls() == 2);
        assert(sco_test_voice_volume() == 0.75f);

        HfpConfig hfpNb;
        hfpNb.sampleRate = Int{8000};
        assert(bt1->setHfpConfig(hfpNb, &hfpApplied).isOk());
        assert(!sco_test_bt_wb());
        assert(hfpApplied.sampleRate->value == 8000);

        HfpConfig hfpSwb;
        hfpSwb.sampleRate = Int{32000};
        auto swbHfpStatus = bt1->setHfpConfig(hfpSwb, &hfpApplied);
        assert(!swbHfpStatus.isOk() &&
               swbHfpStatus.getExceptionCode() == EX_UNSUPPORTED_OPERATION);

        sco_test_set_voice_volume_error(-EIO);
        HfpConfig hfpRollback;
        hfpRollback.sampleRate = Int{16000};
        hfpRollback.volume = Float{0.8f};
        auto rbStatus = bt1->setHfpConfig(hfpRollback, &hfpApplied);
        assert(!rbStatus.isOk() && rbStatus.getExceptionCode() == EX_ILLEGAL_STATE);
        assert(!sco_test_bt_wb());
        assert(sco_test_voice_volume() == 0.75f);
        sco_test_set_voice_volume_error(0);

        for (int32_t badRate : {0, -1, -8000}) {
            HfpConfig bad;
            bad.sampleRate = Int{badRate};
            auto st = bt1->setHfpConfig(bad, &hfpApplied);
            assert(!st.isOk() && st.getExceptionCode() == EX_ILLEGAL_ARGUMENT);
        }
        for (float badVol : {-0.1f, 1.1f, std::numeric_limits<float>::quiet_NaN(),
                             std::numeric_limits<float>::infinity()}) {
            HfpConfig bad;
            bad.volume = Float{badVol};
            auto st = bt1->setHfpConfig(bad, &hfpApplied);
            assert(!st.isOk() && st.getExceptionCode() == EX_ILLEGAL_ARGUMENT);
        }
        assert(bt1->setHfpConfig(HfpConfig{}, nullptr).getExceptionCode() == EX_ILLEGAL_ARGUMENT);

        BluetoothMindone detached(nullptr);
        auto detachedStatus = detached.setScoConfig(wbReq, &applied);
        assert(!detachedStatus.isOk());
        assert(detachedStatus.getExceptionCode() == EX_ILLEGAL_STATE);

        using ::aidl::android::hardware::audio::core::AudioPatch;
        using ::aidl::android::media::audio::common::AudioPortConfig;
        using ::aidl::android::media::audio::common::AudioPortExt;
        auto cfg = std::make_unique<Module::Configuration>();
        cfg->portConfigs.push_back(AudioPortConfig{10, AudioPortExt{AudioPortExt::device}});
        cfg->portConfigs.push_back(AudioPortConfig{20, AudioPortExt{AudioPortExt::device}});
        cfg->portConfigs.push_back(AudioPortConfig{30, AudioPortExt{AudioPortExt::device}});
        cfg->portConfigs.push_back(AudioPortConfig{40, AudioPortExt{AudioPortExt::mix}});
        std::shared_ptr<Module> patchMod =
                ndk::SharedRefBase::make<ModuleMindone>(std::move(cfg), backend);
        AudioPatch outPatch;
        AudioPatch emptyPatch{1, {}, {}};
        assert(patchMod->setAudioPatch(emptyPatch, &outPatch).isOk());
        assert(sco_test_patch_create_count() == 0);

        AudioPatch mixPatch{2, {40}, {20}};
        assert(patchMod->setAudioPatch(mixPatch, &outPatch).isOk());
        assert(sco_test_patch_create_count() == 1);
        assert(sco_test_patch_release_count() == 0);

        sco_test_set_patch_create_error(-EINVAL);
        assert(patchMod->setAudioPatch(AudioPatch{2, {40}, {30}}, &outPatch).isOk());
        sco_test_set_patch_create_error(-EIO);
        auto mixErr = patchMod->setAudioPatch(AudioPatch{2, {40}, {20}}, &outPatch);
        assert(!mixErr.isOk() && mixErr.getExceptionCode() == EX_ILLEGAL_STATE);
        sco_test_set_patch_create_error(0);
        assert(patchMod->resetAudioPatch(2).isOk());
        assert(sco_test_patch_release_count() == 0);

        AudioPatch callPatch1{7, {10}, {20}};
        assert(patchMod->setAudioPatch(callPatch1, &outPatch).isOk());
        assert(sco_test_patch_create_count() == 2);
        assert(sco_test_patch_release_count() == 0);

        AudioPatch callPatch2{7, {10}, {30}};
        assert(patchMod->setAudioPatch(callPatch2, &outPatch).isOk());
        assert(sco_test_patch_create_count() == 3);
        assert(sco_test_patch_release_count() == 1);
        assert(sco_test_last_released_handle() == 2);
        assert(!sco_test_released_before_create());

        sco_test_set_patch_create_error(-EIO);
        auto failPatch = patchMod->setAudioPatch(AudioPatch{7, {10}, {20}}, &outPatch);
        assert(!failPatch.isOk());
        assert(failPatch.getExceptionCode() == EX_ILLEGAL_STATE);
        assert(sco_test_patch_release_count() == 1);
        sco_test_set_patch_create_error(0);

        assert(patchMod->resetAudioPatch(7).isOk());
        assert(sco_test_patch_release_count() == 2);
        assert(sco_test_last_released_handle() == 3);

        using ::aidl::android::media::audio::common::AudioDeviceDescription;
        using ::aidl::android::media::audio::common::AudioPort;
        auto makePort = [](int32_t id, AudioPortExt::Tag tag, const char* connection) {
            AudioPort port{};
            port.id = id;
            port.ext.tag = tag;
            if (connection != nullptr) {
                port.ext.deviceExt.device.type.connection = connection;
            }
            return port;
        };
        AudioPort connected{};
        assert(patchMod->connectExternalDevice(
                makePort(6, AudioPortExt::device, AudioDeviceDescription::CONNECTION_BT_SCO),
                &connected).isOk());
        assert(connected.id == 106);
        assert(patchMod->connectExternalDevice(
                makePort(12, AudioPortExt::device, AudioDeviceDescription::CONNECTION_BT_SCO),
                &connected).isOk());
        assert(connected.id == 112);
        assert(patchMod->connectExternalDevice(
                makePort(4, AudioPortExt::device, AudioDeviceDescription::CONNECTION_ANALOG),
                &connected).isOk());
        assert(connected.id == 104);
        assert(patchMod->connectExternalDevice(
                makePort(2, AudioPortExt::device, ""), &connected).isOk());
        assert(connected.id == 102);

        for (const char* unsupported : {AudioDeviceDescription::CONNECTION_USB,
                                        AudioDeviceDescription::CONNECTION_BT_A2DP}) {
            auto st = patchMod->connectExternalDevice(
                    makePort(20, AudioPortExt::device, unsupported), &connected);
            assert(!st.isOk());
            assert(st.getExceptionCode() == EX_ILLEGAL_ARGUMENT);
        }
        auto nonDeviceStatus = patchMod->connectExternalDevice(
                makePort(30, AudioPortExt::mix, AudioDeviceDescription::CONNECTION_BT_SCO),
                &connected);
        assert(!nonDeviceStatus.isOk());
        assert(nonDeviceStatus.getExceptionCode() == EX_ILLEGAL_ARGUMENT);

        class ExposedModuleMindone : public ModuleMindone {
          public:
            using ModuleMindone::ModuleMindone;
            using ModuleMindone::populateConnectedDevicePort;
        };
        ExposedModuleMindone exposed(std::make_unique<Module::Configuration>(), backend);
        auto nullPortStatus = exposed.populateConnectedDevicePort(nullptr, 1);
        assert(!nullPortStatus.isOk());
        assert(nullPortStatus.getExceptionCode() == EX_ILLEGAL_ARGUMENT);

        sco_test_set_in_call(false, false);
        ScoConfig nrecReq{};
        nrecReq.isNrecEnabled = Boolean{true};
        ScoConfig nrecOut{};
        assert(bt1->setScoConfig(nrecReq, &nrecOut).isOk());
        assert(sco_test_bt_nrec());
        assert(nrecOut.isNrecEnabled.has_value() && nrecOut.isNrecEnabled.value().value);
        assert(sco_test_nrec_mode_changes() == 0);

        sco_test_set_in_call(true, true);
        nrecReq.isNrecEnabled = Boolean{false};
        assert(bt1->setScoConfig(nrecReq, &nrecOut).isOk());
        assert(!sco_test_bt_nrec());
        assert(sco_test_nrec_mode_changes() == 1);

        sco_test_set_nrec_error(-EIO);
        nrecReq.mode = ScoConfig::Mode::SCO_WB;
        nrecReq.isNrecEnabled = Boolean{true};
        auto nrecFail = bt1->setScoConfig(nrecReq, &nrecOut);
        assert(!nrecFail.isOk());
        assert(nrecFail.getExceptionCode() == EX_ILLEGAL_STATE);
        assert(!sco_test_bt_nrec());
        assert(!sco_test_bt_wb());
        sco_test_set_nrec_error(0);
    }
    {
        auto pick = [](std::initializer_list<AudioSource> sources) {
            SinkMetadata md{};
            for (AudioSource s : sources) {
                md.tracks.push_back(RecordTrackMetadata{s});
            }
            return selectPrimaryAudioSource(md);
        };
        assert(pick({}) == 0);
        assert(pick({AudioSource::DEFAULT}) == 0);
        assert(pick({AudioSource::MIC}) == 1);
        assert(pick({AudioSource::VOICE_RECOGNITION}) == 6);
        assert(pick({AudioSource::CAMCORDER}) == 5);
        assert(pick({AudioSource::VOICE_COMMUNICATION}) == 7);
        assert(pick({AudioSource::UNPROCESSED}) == 9);
        assert(pick({AudioSource::VOICE_PERFORMANCE}) == 9);
        assert(pick({AudioSource::HOTWORD}) == 9);
        assert(pick({AudioSource::ULTRASOUND}) == 9);
        assert(pick({AudioSource::MIC, AudioSource::UNPROCESSED}) == 9);
        assert(pick({AudioSource::MIC, AudioSource::VOICE_COMMUNICATION}) == 7);
        assert(pick({AudioSource::MIC, AudioSource::CAMCORDER}) == 5);
        const auto unknownSource = static_cast<AudioSource>(1997);
        assert(pick({unknownSource}) == 9);
        assert(pick({unknownSource, AudioSource::MIC}) == 1);
        assert(pick({AudioSource::DEFAULT, unknownSource}) == 0);
    }
    assert(sco_test_close_count() == 1);
    std::cout << "PASS bridges/audio SCO, external device ports & patch wiring: getBluetooth, "
                 "populateConnectedDevicePort (bt-sco/analog/guards), setScoConfig WB/NB pre-call "
                 "& in-call rollback/retry, reopen flags, partial/error/SWB guards, setHfpConfig, "
                 "setAudioPatch/resetAudioPatch\n";
    return 0;
}
