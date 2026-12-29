/*
 * Copyright (C) 2016 The Android Open Source Project
 * Copyright (C) 2024 The LineageOS Project
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include <cmath>
#include <functional>
#include <optional>
#include <vector>

#include <log/log.h>

#include "Vibrator.h"

namespace aidl {
namespace android {
namespace hardware {
namespace vibrator {

namespace {

using ::mindone::vibrator::Aw862xxCompositeStep;
using ::mindone::vibrator::Aw862xxController;
using ::mindone::vibrator::Aw862xxEffect;
using ::mindone::vibrator::Aw862xxPrimitive;
using ::mindone::vibrator::Aw862xxStatus;
using ::mindone::vibrator::Aw862xxStrength;

ndk::ScopedAStatus toAidlStatus(Aw862xxStatus status) {
    switch (status) {
        case Aw862xxStatus::Ok:
            return ndk::ScopedAStatus::ok();
        case Aw862xxStatus::InvalidArgument:
            return ndk::ScopedAStatus::fromExceptionCode(EX_ILLEGAL_ARGUMENT);
        case Aw862xxStatus::Unsupported:
            return ndk::ScopedAStatus::fromExceptionCode(EX_UNSUPPORTED_OPERATION);
        case Aw862xxStatus::Unavailable:
            return ndk::ScopedAStatus::fromExceptionCode(EX_ILLEGAL_STATE);
        case Aw862xxStatus::IoError:
            return ndk::ScopedAStatus::fromExceptionCode(EX_TRANSACTION_FAILED);
    }
    return ndk::ScopedAStatus::fromExceptionCode(EX_TRANSACTION_FAILED);
}

std::optional<Aw862xxEffect> mapEffect(Effect effect) {
    switch (effect) {
        case Effect::CLICK:
            return Aw862xxEffect::Click;
        case Effect::DOUBLE_CLICK:
            return Aw862xxEffect::DoubleClick;
        case Effect::TICK:
            return Aw862xxEffect::Tick;
        case Effect::THUD:
            return Aw862xxEffect::Thud;
        case Effect::POP:
            return Aw862xxEffect::Pop;
        case Effect::HEAVY_CLICK:
            return Aw862xxEffect::HeavyClick;
        case Effect::TEXTURE_TICK:
            return Aw862xxEffect::TextureTick;
        default:
            return std::nullopt;
    }
}

std::optional<Aw862xxStrength> mapStrength(EffectStrength strength) {
    switch (strength) {
        case EffectStrength::LIGHT:
            return Aw862xxStrength::Light;
        case EffectStrength::MEDIUM:
            return Aw862xxStrength::Medium;
        case EffectStrength::STRONG:
            return Aw862xxStrength::Strong;
        default:
            return std::nullopt;
    }
}

std::optional<Aw862xxPrimitive> mapPrimitive(CompositePrimitive primitive) {
    switch (primitive) {
        case CompositePrimitive::NOOP:
            return Aw862xxPrimitive::Noop;
        case CompositePrimitive::CLICK:
            return Aw862xxPrimitive::Click;
        case CompositePrimitive::THUD:
            return Aw862xxPrimitive::Thud;
        case CompositePrimitive::SPIN:
            return Aw862xxPrimitive::Spin;
        case CompositePrimitive::QUICK_RISE:
            return Aw862xxPrimitive::QuickRise;
        case CompositePrimitive::SLOW_RISE:
            return Aw862xxPrimitive::SlowRise;
        case CompositePrimitive::QUICK_FALL:
            return Aw862xxPrimitive::QuickFall;
        case CompositePrimitive::LIGHT_TICK:
            return Aw862xxPrimitive::LightTick;
        case CompositePrimitive::LOW_TICK:
            return Aw862xxPrimitive::LowTick;
        default:
            return std::nullopt;
    }
}

}

Vibrator::Vibrator() : mController("/sys/class/leds/vibrator") {
    if (!mController.isAvailable()) {
        ALOGE("AW862xx vibrator sysfs node unavailable");
    }
}

ndk::ScopedAStatus Vibrator::getCapabilities(int32_t* _aidl_return) {
    *_aidl_return = IVibrator::CAP_ON_CALLBACK |
                    IVibrator::CAP_PERFORM_CALLBACK |
                    IVibrator::CAP_AMPLITUDE_CONTROL |
                    IVibrator::CAP_COMPOSE_EFFECTS;
    return ndk::ScopedAStatus::ok();
}

ndk::ScopedAStatus Vibrator::off() {
    const auto status = mController.off();
    if (status != Aw862xxStatus::Ok) {
        ALOGE("off failed: %d", static_cast<int>(status));
    }
    return toAidlStatus(status);
}

ndk::ScopedAStatus Vibrator::on(int32_t timeoutMs,
                                const std::shared_ptr<IVibratorCallback>& callback) {
    std::function<void()> cb;
    if (callback != nullptr) {
        cb = [callback] { (void)callback->onComplete(); };
    }
    const auto status = mController.on(timeoutMs, std::move(cb));
    if (status != Aw862xxStatus::Ok) {
        ALOGE("on(%d) failed: %d", timeoutMs, static_cast<int>(status));
    }
    return toAidlStatus(status);
}

ndk::ScopedAStatus Vibrator::perform(Effect effect,
                                     EffectStrength strength,
                                     const std::shared_ptr<IVibratorCallback>& callback,
                                     int32_t* _aidl_return) {
    const auto mappedEffect = mapEffect(effect);
    const auto mappedStrength = mapStrength(strength);
    if (!mappedEffect.has_value() || !mappedStrength.has_value()) {
        return ndk::ScopedAStatus::fromExceptionCode(EX_UNSUPPORTED_OPERATION);
    }
    std::function<void()> cb;
    if (callback != nullptr) {
        cb = [callback] { (void)callback->onComplete(); };
    }
    const auto status = mController.perform(*mappedEffect,
                                            *mappedStrength,
                                            std::move(cb),
                                            _aidl_return);
    if (status != Aw862xxStatus::Ok) {
        ALOGE("perform failed: %d", static_cast<int>(status));
    }
    return toAidlStatus(status);
}

ndk::ScopedAStatus Vibrator::getSupportedEffects(std::vector<Effect>* _aidl_return) {
    *_aidl_return = {
        Effect::CLICK,
        Effect::DOUBLE_CLICK,
        Effect::TICK,
        Effect::THUD,
        Effect::POP,
        Effect::HEAVY_CLICK,
        Effect::TEXTURE_TICK,
    };
    return ndk::ScopedAStatus::ok();
}

ndk::ScopedAStatus Vibrator::setAmplitude(float amplitude) {
    const auto status = mController.setAmplitude(amplitude);
    if (status != Aw862xxStatus::Ok) {
        ALOGE("setAmplitude(%f) failed: %d", amplitude, static_cast<int>(status));
    }
    return toAidlStatus(status);
}

ndk::ScopedAStatus Vibrator::setExternalControl(bool) {
    return ndk::ScopedAStatus::fromExceptionCode(EX_UNSUPPORTED_OPERATION);
}

ndk::ScopedAStatus Vibrator::getCompositionDelayMax(int32_t* _aidl_return) {
    *_aidl_return = Aw862xxController::kMaxCompositionDelayMs;
    return ndk::ScopedAStatus::ok();
}

ndk::ScopedAStatus Vibrator::getCompositionSizeMax(int32_t* _aidl_return) {
    *_aidl_return = Aw862xxController::kMaxCompositionSize;
    return ndk::ScopedAStatus::ok();
}

ndk::ScopedAStatus Vibrator::getSupportedPrimitives(
        std::vector<CompositePrimitive>* _aidl_return) {
    *_aidl_return = {
        CompositePrimitive::NOOP,
        CompositePrimitive::CLICK,
        CompositePrimitive::THUD,
        CompositePrimitive::SPIN,
        CompositePrimitive::QUICK_RISE,
        CompositePrimitive::SLOW_RISE,
        CompositePrimitive::QUICK_FALL,
        CompositePrimitive::LIGHT_TICK,
        CompositePrimitive::LOW_TICK,
    };
    return ndk::ScopedAStatus::ok();
}

ndk::ScopedAStatus Vibrator::getPrimitiveDuration(CompositePrimitive primitive,
                                                  int32_t* _aidl_return) {
    const auto mapped = mapPrimitive(primitive);
    if (!mapped.has_value()) {
        return ndk::ScopedAStatus::fromExceptionCode(EX_UNSUPPORTED_OPERATION);
    }
    const auto duration = Aw862xxController::primitiveDurationMs(*mapped);
    if (!duration.has_value()) {
        return ndk::ScopedAStatus::fromExceptionCode(EX_UNSUPPORTED_OPERATION);
    }
    *_aidl_return = *duration;
    return ndk::ScopedAStatus::ok();
}

ndk::ScopedAStatus Vibrator::compose(const std::vector<CompositeEffect>& composite,
                                     const std::shared_ptr<IVibratorCallback>& callback) {
    if (composite.empty() ||
        composite.size() > static_cast<size_t>(Aw862xxController::kMaxCompositionSize)) {
        return ndk::ScopedAStatus::fromExceptionCode(EX_ILLEGAL_ARGUMENT);
    }
    std::vector<Aw862xxCompositeStep> steps;
    steps.reserve(composite.size());
    for (const auto& item : composite) {
        if (item.delayMs < 0 || item.delayMs > Aw862xxController::kMaxCompositionDelayMs ||
            std::isnan(item.scale) || item.scale < 0.0f || item.scale > 1.0f) {
            return ndk::ScopedAStatus::fromExceptionCode(EX_ILLEGAL_ARGUMENT);
        }
        const auto mapped = mapPrimitive(item.primitive);
        if (!mapped.has_value()) {
            return ndk::ScopedAStatus::fromExceptionCode(EX_UNSUPPORTED_OPERATION);
        }
        steps.push_back(Aw862xxCompositeStep{*mapped, item.scale, item.delayMs});
    }
    std::function<void()> cb;
    if (callback != nullptr) {
        cb = [callback] { (void)callback->onComplete(); };
    }
    const auto status = mController.compose(steps, std::move(cb));
    if (status != Aw862xxStatus::Ok) {
        ALOGE("compose(%zu) failed: %d", composite.size(), static_cast<int>(status));
    }
    return toAidlStatus(status);
}

ndk::ScopedAStatus Vibrator::getSupportedAlwaysOnEffects(std::vector<Effect>*) {
    return ndk::ScopedAStatus::fromExceptionCode(EX_UNSUPPORTED_OPERATION);
}

ndk::ScopedAStatus Vibrator::alwaysOnEnable(int32_t, Effect, EffectStrength) {
    return ndk::ScopedAStatus::fromExceptionCode(EX_UNSUPPORTED_OPERATION);
}

ndk::ScopedAStatus Vibrator::alwaysOnDisable(int32_t) {
    return ndk::ScopedAStatus::fromExceptionCode(EX_UNSUPPORTED_OPERATION);
}

ndk::ScopedAStatus Vibrator::getResonantFrequency(float*) {
    return ndk::ScopedAStatus::fromExceptionCode(EX_UNSUPPORTED_OPERATION);
}

ndk::ScopedAStatus Vibrator::getQFactor(float*) {
    return ndk::ScopedAStatus::fromExceptionCode(EX_UNSUPPORTED_OPERATION);
}

ndk::ScopedAStatus Vibrator::getFrequencyResolution(float*) {
    return ndk::ScopedAStatus::fromExceptionCode(EX_UNSUPPORTED_OPERATION);
}

ndk::ScopedAStatus Vibrator::getFrequencyMinimum(float*) {
    return ndk::ScopedAStatus::fromExceptionCode(EX_UNSUPPORTED_OPERATION);
}

ndk::ScopedAStatus Vibrator::getBandwidthAmplitudeMap(std::vector<float>*) {
    return ndk::ScopedAStatus::fromExceptionCode(EX_UNSUPPORTED_OPERATION);
}

ndk::ScopedAStatus Vibrator::getPwlePrimitiveDurationMax(int32_t*) {
    return ndk::ScopedAStatus::fromExceptionCode(EX_UNSUPPORTED_OPERATION);
}

ndk::ScopedAStatus Vibrator::getPwleCompositionSizeMax(int32_t*) {
    return ndk::ScopedAStatus::fromExceptionCode(EX_UNSUPPORTED_OPERATION);
}

ndk::ScopedAStatus Vibrator::getSupportedBraking(std::vector<Braking>*) {
    return ndk::ScopedAStatus::fromExceptionCode(EX_UNSUPPORTED_OPERATION);
}

ndk::ScopedAStatus Vibrator::composePwle(const std::vector<PrimitivePwle>&,
                                         const std::shared_ptr<IVibratorCallback>&) {
    return ndk::ScopedAStatus::fromExceptionCode(EX_UNSUPPORTED_OPERATION);
}

}
}
}
}
