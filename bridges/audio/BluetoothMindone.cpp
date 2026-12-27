/*
 * SPDX-FileCopyrightText: 2026 The LineageOS Project
 * SPDX-License-Identifier: Apache-2.0
 */

#include "BluetoothMindone.h"

#include <cmath>
#include <optional>
#include <utility>

using aidl::android::media::audio::common::Boolean;
using aidl::android::media::audio::common::Float;
using aidl::android::media::audio::common::Int;

namespace aidl::android::hardware::audio::core::mindone {

BluetoothMindone::BluetoothMindone(std::shared_ptr<LegacyBackend> backend)
    : mBackend(std::move(backend)) {
    mScoConfig.isEnabled = Boolean{false};
    mScoConfig.isNrecEnabled = Boolean{false};
    mScoConfig.mode = ScoConfig::Mode::SCO;
    mHfpConfig.isEnabled = Boolean{false};
    mHfpConfig.sampleRate = Int{8000};
    mHfpConfig.volume = Float{HfpConfig::VOLUME_MAX};
}

ndk::ScopedAStatus BluetoothMindone::setScoConfig(const ScoConfig& config, ScoConfig* result) {
    if (result == nullptr) {
        return ndk::ScopedAStatus::fromExceptionCode(EX_ILLEGAL_ARGUMENT);
    }
    std::lock_guard lock(mMutex);
    std::optional<mindone_audio_sco_band> targetBand;
    switch (config.mode) {
        case ScoConfig::Mode::UNSPECIFIED:
            break;
        case ScoConfig::Mode::SCO:
            targetBand = MINDONE_AUDIO_SCO_NB;
            break;
        case ScoConfig::Mode::SCO_WB:
            targetBand = MINDONE_AUDIO_SCO_WB;
            break;
        case ScoConfig::Mode::SCO_SWB:
            return ndk::ScopedAStatus::fromExceptionCode(EX_UNSUPPORTED_OPERATION);
        default:
            return ndk::ScopedAStatus::fromExceptionCode(EX_ILLEGAL_ARGUMENT);
    }
    const ScoConfig::Mode prevMode = mScoConfig.mode;
    if (targetBand.has_value()) {
        if (mBackend == nullptr || mBackend->setSco(*targetBand) != 0) {
            return ndk::ScopedAStatus::fromExceptionCode(EX_ILLEGAL_STATE);
        }
    }
    if (config.isNrecEnabled.has_value()) {
        if (mBackend == nullptr || mBackend->setBtNrec(config.isNrecEnabled.value().value) != 0) {
            if (targetBand.has_value()) {
                const mindone_audio_sco_band rollbackBand =
                        prevMode == ScoConfig::Mode::SCO_WB ? MINDONE_AUDIO_SCO_WB
                                                            : MINDONE_AUDIO_SCO_NB;
                (void)mBackend->setSco(rollbackBand);
            }
            return ndk::ScopedAStatus::fromExceptionCode(EX_ILLEGAL_STATE);
        }
        mScoConfig.isNrecEnabled = config.isNrecEnabled;
    }
    if (targetBand.has_value()) {
        mScoConfig.mode = config.mode;
    }
    if (config.isEnabled.has_value()) {
        mScoConfig.isEnabled = config.isEnabled;
    }
    if (config.debugName.has_value()) {
        mScoConfig.debugName = config.debugName;
    }
    *result = mScoConfig;
    return ndk::ScopedAStatus::ok();
}

ndk::ScopedAStatus BluetoothMindone::setHfpConfig(const HfpConfig& config, HfpConfig* result) {
    if (result == nullptr) {
        return ndk::ScopedAStatus::fromExceptionCode(EX_ILLEGAL_ARGUMENT);
    }
    std::lock_guard lock(mMutex);
    std::optional<mindone_audio_sco_band> targetBand;
    std::optional<ScoConfig::Mode> targetMode;
    if (config.sampleRate.has_value()) {
        const int32_t rate = config.sampleRate.value().value;
        if (rate <= 0) {
            return ndk::ScopedAStatus::fromExceptionCode(EX_ILLEGAL_ARGUMENT);
        }
        if (rate == 8000) {
            targetBand = MINDONE_AUDIO_SCO_NB;
            targetMode = ScoConfig::Mode::SCO;
        } else if (rate == 16000) {
            targetBand = MINDONE_AUDIO_SCO_WB;
            targetMode = ScoConfig::Mode::SCO_WB;
        } else {
            return ndk::ScopedAStatus::fromExceptionCode(EX_UNSUPPORTED_OPERATION);
        }
    }
    if (config.volume.has_value()) {
        const float volume = config.volume.value().value;
        if (!std::isfinite(volume) || volume < HfpConfig::VOLUME_MIN ||
            volume > HfpConfig::VOLUME_MAX) {
            return ndk::ScopedAStatus::fromExceptionCode(EX_ILLEGAL_ARGUMENT);
        }
    }
    const bool wasEnabled =
            mHfpConfig.isEnabled.has_value() && mHfpConfig.isEnabled.value().value;
    const bool nextEnabled =
            config.isEnabled.has_value() ? config.isEnabled.value().value : wasEnabled;
    std::optional<mindone_audio_sco_band> applyBand;
    if (nextEnabled) {
        applyBand = targetBand;
        if (!applyBand.has_value() && !wasEnabled && mHfpConfig.sampleRate.has_value()) {
            applyBand = mHfpConfig.sampleRate.value().value == 16000 ? MINDONE_AUDIO_SCO_WB
                                                                     : MINDONE_AUDIO_SCO_NB;
        }
        std::optional<float> applyVolume;
        if (config.volume.has_value()) {
            applyVolume = config.volume.value().value;
        } else if (!wasEnabled && mHfpConfig.volume.has_value()) {
            applyVolume = mHfpConfig.volume.value().value;
        }
        if (applyBand.has_value()) {
            if (mBackend == nullptr || mBackend->setSco(*applyBand) != 0) {
                return ndk::ScopedAStatus::fromExceptionCode(EX_ILLEGAL_STATE);
            }
        }
        if (applyVolume.has_value()) {
            if (mBackend == nullptr || mBackend->setVoiceVolume(*applyVolume) != 0) {
                if (applyBand.has_value()) {
                    const mindone_audio_sco_band prevBand =
                            mScoConfig.mode == ScoConfig::Mode::SCO_WB ? MINDONE_AUDIO_SCO_WB
                                                                       : MINDONE_AUDIO_SCO_NB;
                    (void)mBackend->setSco(prevBand);
                }
                return ndk::ScopedAStatus::fromExceptionCode(EX_ILLEGAL_STATE);
            }
        }
    }
    if (applyBand.has_value()) {
        mScoConfig.mode = *applyBand == MINDONE_AUDIO_SCO_WB ? ScoConfig::Mode::SCO_WB
                                                             : ScoConfig::Mode::SCO;
    }
    if (targetMode.has_value()) {
        mHfpConfig.sampleRate = config.sampleRate;
    }
    if (config.volume.has_value()) {
        mHfpConfig.volume = config.volume;
    }
    if (config.isEnabled.has_value()) {
        mHfpConfig.isEnabled = config.isEnabled;
    }
    *result = mHfpConfig;
    return ndk::ScopedAStatus::ok();
}

}
