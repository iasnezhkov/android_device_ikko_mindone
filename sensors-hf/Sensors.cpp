/*
 * SPDX-FileCopyrightText: 2026 The LineageOS Project
 * SPDX-License-Identifier: Apache-2.0
 */
#define LOG_TAG "mindone.sensors"

#include "Sensors.h"

#if defined(MINDONE_HF_RUST_WIRE)
#include "HfRustCore.h"
#endif

#include <aidl/android/hardware/common/NativeHandle.h>
#include <android/binder_ibinder.h>
#include <android/binder_status.h>
#include <cinttypes>
#include <log/log.h>
#include <utils/Errors.h>

#include <fcntl.h>
#include <poll.h>
#include <pthread.h>
#include <sched.h>
#include <unistd.h>

#include <algorithm>
#include <chrono>
#include <cerrno>
#include <cstring>
#include <limits>

namespace mindone {
namespace sensors {

using ::aidl::android::hardware::common::fmq::MQDescriptor;
using ::aidl::android::hardware::sensors::SensorType;
using ::mindone::hf::hf_manager_event;
using EventPayload = Event::EventPayload;

namespace {

constexpr int kReadyTimeoutMs = 40000;

constexpr uint32_t kEventQueueFlagBitsReadAndProcess = 1;
constexpr uint32_t kEventQueueFlagBitsEventsRead =
        static_cast<uint32_t>(ISensors::EVENT_QUEUE_FLAG_BITS_EVENTS_READ);

}

Sensors::Sensors()
    : calibrationStore_("/mnt/vendor/nvcfg/sensor", true),
      deathGuard_(std::make_shared<DeathGuard>()),
      deathRecipient_(AIBinder_DeathRecipient_new(&Sensors::onCallbackBinderDied)) {
    deathGuard_->self = this;
    if (deathRecipient_.get() != nullptr) {
        AIBinder_DeathRecipient_setOnUnlinked(deathRecipient_.get(),
                                              &Sensors::onCallbackBinderUnlinked);
    }
    if (::pipe2(proxWakePipe_, O_CLOEXEC | O_NONBLOCK) != 0) {
        proxWakePipe_[0] = -1;
        proxWakePipe_[1] = -1;
        ALOGE("pipe2 for touch proximity wake failed: %s", strerror(errno));
    }
    if (::pipe2(readerWakePipe_, O_CLOEXEC | O_NONBLOCK) != 0) {
        readerWakePipe_[0] = -1;
        readerWakePipe_[1] = -1;
        ALOGE("pipe2 for hf_manager reader wake failed: %s", strerror(errno));
    }
    if (!hf_.open()) {
        ALOGE("could not open /dev/hf_manager - sensors will report an empty list");
    }
}

Sensors::~Sensors() {
    {
        std::lock_guard<std::mutex> guard(deathGuard_->mu);
        deathGuard_->self = nullptr;
    }
    std::lock_guard<std::mutex> lock(mutex_);
    unlinkCallbackLocked();
    stopReaderLocked();
    deactivateAllSensorsLocked();
    if (proxWakePipe_[0] >= 0) ::close(proxWakePipe_[0]);
    if (proxWakePipe_[1] >= 0) ::close(proxWakePipe_[1]);
    if (readerWakePipe_[0] >= 0) ::close(readerWakePipe_[0]);
    if (readerWakePipe_[1] >= 0) ::close(readerWakePipe_[1]);
}

void Sensors::onCallbackBinderDied(void* cookie) {
    auto* link = static_cast<LinkCookie*>(cookie);
    if (link == nullptr || !link->guard) return;
    std::lock_guard<std::mutex> guard(link->guard->mu);
    if (link->guard->self != nullptr &&
        link->guard->generation.load(std::memory_order_acquire) == link->generation) {
        link->guard->self->onClientDied(link->generation);
    }
}

void Sensors::onCallbackBinderUnlinked(void* cookie) {
    delete static_cast<LinkCookie*>(cookie);
}

void Sensors::unlinkCallbackLocked() {
    if (callback_ && linkedDeathCookie_ != nullptr && deathRecipient_.get() != nullptr) {
        AIBinder* binder = callback_->asBinder().get();
        if (binder != nullptr) {
            AIBinder_unlinkToDeath(binder, deathRecipient_.get(), linkedDeathCookie_);
        }
        linkedDeathCookie_ = nullptr;
    }
}

void Sensors::onClientDied(uint64_t generation) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (deathGuard_->generation.load(std::memory_order_acquire) != generation) return;
    ALOGW("ISensorsCallback binder died (gen=%" PRIu64 ") - deactivating active sensors",
          generation);
    linkedDeathCookie_ = nullptr;
    stopReaderLocked();
    deactivateAllSensorsLocked();
    callback_.reset();
    {
        std::lock_guard<std::mutex> writeGuard(writeLock_);
        eventQueue_.reset();
    }
    wakeLockQueue_.reset();
}

void Sensors::deactivateAllSensorsLocked() {
    const auto directHandles = directChannels_.clearAllChannels();
    std::vector<int32_t> disabledHandles;
    disabledHandles.reserve(state_.size());
    for (auto& entry : state_) {
        const int32_t handle = entry.first;
        SensorState& st = entry.second;
        if (!st.active) continue;
        if (isTouchProximityHandle(handle)) {
            touchProx_.setEnabled(false);
            st.active = false;
            disabledHandles.push_back(handle);
            continue;
        }
        if (hf_.isOpen()) {
            enableSensorLocked(handle, false, st.samplingPeriodNs, st.maxReportLatencyNs);
        }
        st.active = false;
        disabledHandles.push_back(handle);
    }
    state_.clear();
    for (int32_t handle : directHandles) {
        if (std::find(disabledHandles.begin(), disabledHandles.end(), handle) !=
            disabledHandles.end()) {
            continue;
        }
        if (!isTouchProximityHandle(handle) && hf_.isOpen()) {
            enableSensorLocked(handle, false, 200000000, 0);
        }
    }
    for (auto& flag : normalActive_) {
        flag.store(false, std::memory_order_release);
    }
    magActive_.store(false, std::memory_order_release);
    uncalMagActive_.store(false, std::memory_order_release);
}

void Sensors::ensureEnumerated() {
    std::lock_guard<std::mutex> lock(mutex_);
    ensureEnumeratedLocked();
}

void Sensors::ensureEnumeratedLocked() {
    if (enumerated_) return;
    if (!hf_.isOpen()) {
        enumerated_ = true;
        return;
    }

    hf_.waitUntilReady(kReadyTimeoutMs);

    sensorList_.clear();
    gainByHandle_.clear();
    wakeUpByHandle_.clear();
    for (auto& flag : oneShotByHandle_) {
        flag.store(false, std::memory_order_release);
    }

    for (int t = 1; t < ::mindone::hf::SENSOR_TYPE_SENSOR_MAX; ++t) {
        auto typeInfo = ::mindone::hf::lookupSensorTypeInfo(static_cast<uint8_t>(t));
        if (!typeInfo) continue;

        ::mindone::hf::sensor_info raw{};
        if (!hf_.querySensorInfo(static_cast<uint8_t>(t), &raw)) continue;

        SensorInfo info{};
        info.sensorHandle = t;
        info.name = std::string(raw.name, strnlen(raw.name, sizeof(raw.name)));
        info.vendor = std::string(raw.vendor, strnlen(raw.vendor, sizeof(raw.vendor)));
        info.version = 1;
        info.type = typeInfo->aidlType;
        info.typeAsString = typeInfo->typeAsString;
        info.maxRange = typeInfo->maxRange;
        info.resolution = typeInfo->resolution;
        info.power = typeInfo->power;
        info.minDelayUs = typeInfo->minDelayUs;
        info.fifoReservedEventCount = typeInfo->fifoReservedEventCount;
        info.fifoMaxEventCount = typeInfo->fifoMaxEventCount;
        info.requiredPermission = typeInfo->requiredPermission;
        info.maxDelayUs = typeInfo->maxDelayUs;
        info.flags = typeInfo->flags;

        sensorList_.push_back(info);
        gainByHandle_[t] = raw.gain ? raw.gain : 1;
        wakeUpByHandle_[t] = (typeInfo->flags & ::mindone::hf::kFlagWakeUp) != 0;
        const bool isOneShot = (typeInfo->flags & ::mindone::hf::kReportingModeMask) ==
                               ::mindone::hf::kReportingModeOneShot;
        oneShotByHandle_[static_cast<size_t>(t)].store(isOneShot, std::memory_order_release);
        if (!typeInfo->verified) {
            ALOGW("sensor %s (type=%d handle=%d): SensorInfo numeric fields are "
                  "PLACEHOLDERS, not verified against the real chip - see plan doc",
                  info.name.c_str(), t, t);
        }
    }

    ALOGI("hf_manager enumeration done: %zu AIDL-mappable sensors found", sensorList_.size());

    hasTouchProximity_ = false;
    if (gainByHandle_.find(::mindone::hf::SENSOR_TYPE_PROXIMITY) == gainByHandle_.end() &&
        touchProx_.probe()) {
        auto typeInfo = ::mindone::hf::lookupSensorTypeInfo(::mindone::hf::SENSOR_TYPE_PROXIMITY);
        if (typeInfo) {
            SensorInfo info{};
            info.sensorHandle = ::mindone::hf::SENSOR_TYPE_PROXIMITY;
            info.name = "cst3640_prox";
            info.vendor = "hynitron";
            info.version = 1;
            info.type = typeInfo->aidlType;
            info.typeAsString = typeInfo->typeAsString;
            info.maxRange = typeInfo->maxRange;
            info.resolution = typeInfo->resolution;
            info.power = typeInfo->power;
            info.minDelayUs = typeInfo->minDelayUs;
            info.fifoReservedEventCount = typeInfo->fifoReservedEventCount;
            info.fifoMaxEventCount = typeInfo->fifoMaxEventCount;
            info.requiredPermission = typeInfo->requiredPermission;
            info.maxDelayUs = typeInfo->maxDelayUs;
            info.flags = typeInfo->flags;
            sensorList_.push_back(info);
            wakeUpByHandle_[::mindone::hf::SENSOR_TYPE_PROXIMITY] = true;
            hasTouchProximity_ = true;
            ALOGI("touch proximity enabled: %s (handle=%d)", info.name.c_str(), info.sensorHandle);
        }
    }

    calibrationStore_.pushAll(hf_);

    if (gainByHandle_.find(::mindone::hf::SENSOR_TYPE_MAGNETIC_FIELD) != gainByHandle_.end()) {
        magCalibrator_.load();
        if (!hf_.setRawData(::mindone::hf::SENSOR_TYPE_MAGNETIC_FIELD, true)) {
            ALOGE("failed to enable raw magnetometer mode");
        }
    }

    enumerated_ = true;
}

void Sensors::signalProxWake() {
    if (proxWakePipe_[1] < 0) return;
    const uint8_t byte = 1;
    ssize_t n = ::write(proxWakePipe_[1], &byte, sizeof(byte));
    (void)n;
}

void Sensors::signalReaderWake() {
    if (readerWakePipe_[1] < 0) return;
    const uint8_t byte = 1;
    ssize_t n = ::write(readerWakePipe_[1], &byte, sizeof(byte));
    (void)n;
}

void Sensors::startReaderLocked() {
    stopReader_.store(false);
    if (!readerThread_.joinable()) {
        readerThread_ = std::thread(&Sensors::readerLoop, this);
    }
    if (hasTouchProximity_ && proxWakePipe_[0] >= 0 && !proxThread_.joinable()) {
        proxThread_ = std::thread(&Sensors::proxLoop, this);
    }
}

void Sensors::stopReaderLocked() {
    stopReader_.store(true);
    signalProxWake();
    signalReaderWake();
    if (eventQueueFlag_) eventQueueFlag_->wake(kEventQueueFlagBitsEventsRead);
    if (readerThread_.joinable()) readerThread_.join();
    if (proxThread_.joinable()) proxThread_.join();
    if (hasTouchProximity_) {
        auto it = state_.find(::mindone::hf::SENSOR_TYPE_PROXIMITY);
        if (it != state_.end() && it->second.active) {
            touchProx_.setEnabled(false);
            it->second.active = false;
        }
    }
    {
        std::lock_guard<std::mutex> lock(proxLock_);
        proxActive_ = false;
        proxFaulted_ = false;
        proxHasLastNear_ = false;
        if (proxPendingOpenFd_ >= 0) {
            ::close(proxPendingOpenFd_);
            proxPendingOpenFd_ = -1;
        }
        proxPendingEvents_.clear();
    }
    stopWakeLockThreadLocked();
    if (eventQueueFlag_)
        EventFlag::deleteEventFlag(&eventQueueFlag_);
}

void Sensors::proxLoop() {
    int activeFd = -1;
    while (!stopReader_.load()) {
        std::vector<Event> pending;
        {
            std::lock_guard<std::mutex> lock(proxLock_);
            if (!proxPendingEvents_.empty()) {
                pending = std::move(proxPendingEvents_);
                proxPendingEvents_.clear();
            }
            if (proxPendingOpenFd_ >= 0) {
                if (activeFd >= 0) ::close(activeFd);
                activeFd = proxPendingOpenFd_;
                proxPendingOpenFd_ = -1;
            }
            if ((!proxActive_ || proxFaulted_) && activeFd >= 0) {
                ::close(activeFd);
                activeFd = -1;
            } else if (proxActive_ && !proxFaulted_ && activeFd < 0) {
                activeFd = touchProx_.openStateFd();
                if (activeFd < 0) {
                    proxFaulted_ = true;
                    ALOGE("touch proximity openStateFd failed in poll loop: %s", strerror(errno));
                }
            }
        }
        if (!pending.empty()) {
            postEvents(pending);
        }
        if (stopReader_.load()) break;

        struct pollfd pfds[2]{};
        pfds[0].fd = proxWakePipe_[0];
        pfds[0].events = POLLIN;
        nfds_t nfds = 1;
        if (activeFd >= 0) {
            pfds[1].fd = activeFd;
            pfds[1].events = POLLPRI | POLLERR;
            nfds = 2;
        }
        const int r = ::poll(pfds, nfds, -1);
        if (r < 0) {
            if (errno == EINTR) continue;
            ALOGE("poll(touch proximity) failed: %s", strerror(errno));
            break;
        }
        if (pfds[0].revents & POLLIN) {
            char drain[64];
            while (::read(proxWakePipe_[0], drain, sizeof(drain)) > 0) {}
        }
        if (nfds == 2 && (pfds[1].revents & (POLLHUP | POLLNVAL))) {
            ALOGE("touch proximity sysfs poll hangup/invalid (revents=0x%x)", pfds[1].revents);
            ::close(activeFd);
            activeFd = -1;
            std::lock_guard<std::mutex> lock(proxLock_);
            proxFaulted_ = true;
        } else if (nfds == 2 && (pfds[1].revents & (POLLPRI | POLLERR))) {
            TouchProximity::Sample sample{};
            if (touchProx_.readStateFd(activeFd, &sample)) {
                std::optional<Event> ev;
                {
                    std::lock_guard<std::mutex> lock(proxLock_);
                    if (proxActive_ && (!proxHasLastNear_ || sample.near != proxLastNear_)) {
                        proxHasLastNear_ = true;
                        proxLastNear_ = sample.near;
                        int64_t ts = sample.timestampNs > 0 ? sample.timestampNs
                                                            : ::android::elapsedRealtimeNano();
                        if (ts <= proxLastTsNs_) ts = proxLastTsNs_ + 1;
                        proxLastTsNs_ = ts;
                        Event e{};
                        e.timestamp = ts;
                        e.sensorHandle = ::mindone::hf::SENSOR_TYPE_PROXIMITY;
                        e.sensorType = SensorType::PROXIMITY;
                        e.payload.set<EventPayload::scalar>(
                                TouchProximity::distanceCm(sample.near));
                        ev = std::move(e);
                    }
                }
                if (ev) {
                    postEvents({*ev});
                }
            } else {
                ALOGE("touch proximity readStateFd failed: %s", strerror(errno));
                ::close(activeFd);
                activeFd = -1;
                std::lock_guard<std::mutex> lock(proxLock_);
                proxFaulted_ = true;
            }
        }
    }
    if (activeFd >= 0) ::close(activeFd);
}

bool Sensors::isTouchProximityHandle(int32_t handle) const {
    return hasTouchProximity_ && handle == ::mindone::hf::SENSOR_TYPE_PROXIMITY;
}

::ndk::ScopedAStatus Sensors::activateTouchProximityLocked(bool enabled) {
    const bool wasActive = state_[::mindone::hf::SENSOR_TYPE_PROXIMITY].active;
    if (!enabled && !wasActive) {
        {
            std::lock_guard<std::mutex> lock(proxLock_);
            proxActive_ = false;
            proxFaulted_ = false;
            proxHasLastNear_ = false;
            if (proxPendingOpenFd_ >= 0) {
                ::close(proxPendingOpenFd_);
                proxPendingOpenFd_ = -1;
            }
            proxPendingEvents_.clear();
        }
        signalProxWake();
        return ::ndk::ScopedAStatus::ok();
    }
    if (enabled && wasActive) {
        std::lock_guard<std::mutex> lock(proxLock_);
        if (!proxFaulted_) {
            return ::ndk::ScopedAStatus::ok();
        }
    }
    if (!touchProx_.setEnabled(enabled)) {
        ALOGE("touch proximity setEnabled(%d) failed: %s", enabled ? 1 : 0, strerror(errno));
        return ::ndk::ScopedAStatus::fromServiceSpecificError(EIO);
    }
    if (enabled) {
        const int newFd = touchProx_.openStateFd();
        if (newFd < 0) {
            ALOGE("touch proximity openStateFd failed: %s", strerror(errno));
            touchProx_.setEnabled(false);
            return ::ndk::ScopedAStatus::fromServiceSpecificError(EIO);
        }
        TouchProximity::Sample sample{};
        if (!touchProx_.readStateFd(newFd, &sample)) {
            sample.near = false;
            sample.timestampNs = ::android::elapsedRealtimeNano();
        }
        {
            std::lock_guard<std::mutex> lock(proxLock_);
            if (proxPendingOpenFd_ >= 0) ::close(proxPendingOpenFd_);
            proxPendingOpenFd_ = newFd;
            proxActive_ = true;
            proxFaulted_ = false;
            proxHasLastNear_ = true;
            proxLastNear_ = sample.near;
            int64_t ts = sample.timestampNs > 0 ? sample.timestampNs
                                                : ::android::elapsedRealtimeNano();
            if (ts <= proxLastTsNs_) ts = proxLastTsNs_ + 1;
            proxLastTsNs_ = ts;
            Event e{};
            e.timestamp = ts;
            e.sensorHandle = ::mindone::hf::SENSOR_TYPE_PROXIMITY;
            e.sensorType = SensorType::PROXIMITY;
            e.payload.set<EventPayload::scalar>(TouchProximity::distanceCm(sample.near));
            proxPendingEvents_.push_back(std::move(e));
        }
        state_[::mindone::hf::SENSOR_TYPE_PROXIMITY].active = true;
    } else {
        {
            std::lock_guard<std::mutex> lock(proxLock_);
            proxActive_ = false;
            proxFaulted_ = false;
            proxHasLastNear_ = false;
            if (proxPendingOpenFd_ >= 0) {
                ::close(proxPendingOpenFd_);
                proxPendingOpenFd_ = -1;
            }
            proxPendingEvents_.clear();
        }
        state_[::mindone::hf::SENSOR_TYPE_PROXIMITY].active = false;
    }
    signalProxWake();
    return ::ndk::ScopedAStatus::ok();
}

::ndk::ScopedAStatus Sensors::batchTouchProximityLocked(int64_t samplingPeriodNs,
                                                        int64_t maxReportLatencyNs) {
    if (samplingPeriodNs < 0 || maxReportLatencyNs < 0) {
        return ::ndk::ScopedAStatus::fromExceptionCode(EX_ILLEGAL_ARGUMENT);
    }
    SensorState& st = state_[::mindone::hf::SENSOR_TYPE_PROXIMITY];
    st.samplingPeriodNs = samplingPeriodNs;
    st.maxReportLatencyNs = maxReportLatencyNs;
    return ::ndk::ScopedAStatus::ok();
}

::ndk::ScopedAStatus Sensors::flushTouchProximityLocked() {
    auto it = state_.find(::mindone::hf::SENSOR_TYPE_PROXIMITY);
    if (it == state_.end() || !it->second.active) {
        return ::ndk::ScopedAStatus::fromExceptionCode(EX_ILLEGAL_ARGUMENT);
    }
    Event e{};
    e.timestamp = 0;
    e.sensorHandle = ::mindone::hf::SENSOR_TYPE_PROXIMITY;
    e.sensorType = SensorType::META_DATA;
    EventPayload::MetaData meta{};
    meta.what = EventPayload::MetaData::MetaDataEventType::META_DATA_FLUSH_COMPLETE;
    e.payload.set<EventPayload::meta>(meta);
    {
        std::lock_guard<std::mutex> lock(proxLock_);
        proxPendingEvents_.push_back(std::move(e));
    }
    signalProxWake();
    return ::ndk::ScopedAStatus::ok();
}

void Sensors::readerLoop() {
    struct sched_param sp{};
    sp.sched_priority = 10;
    (void)::pthread_setschedparam(::pthread_self(), SCHED_FIFO, &sp);

    std::vector<hf_manager_event> kevents;
    kevents.reserve(128);
    std::vector<Event> aidlEvents;
    aidlEvents.reserve(128);
    unsigned int consecutiveFailures = 0;
    const int wakeFd = readerWakePipe_[0];
    const int readerTimeoutMs = wakeFd >= 0 ? -1 : 5000;
    while (!stopReader_.load()) {
        if (!hf_.waitAndReadEvents(readerTimeoutMs, &kevents, wakeFd)) {
            if (stopReader_.load()) return;
            ++consecutiveFailures;
            ALOGE("hf_manager event read failed (%u consecutive)", consecutiveFailures);
            if (consecutiveFailures >= 64) {
                ALOGE("hf_manager event stream permanently broken - exiting for init restart");
                ::_exit(1);
            }
            ::usleep(10000);
            continue;
        }
        consecutiveFailures = 0;
        if (kevents.empty()) continue;

        aidlEvents.clear();
        for (const auto& ke : kevents) {
            if (ke.action == ::mindone::hf::RAW_ACTION &&
                ke.sensor_type == ::mindone::hf::SENSOR_TYPE_MAGNETIC_FIELD) {
                translateRawMag(ke, &aidlEvents);
                continue;
            }
            auto e = translateEvent(ke);
            if (!e) continue;
            if (ke.action == ::mindone::hf::DATA_ACTION &&
                directChannels_.isSensorDirectActive(ke.sensor_type)) {
                publishEventToDirectChannel(*e);
            }
            const bool deliverNormal = (ke.action == ::mindone::hf::FLUSH_ACTION) ||
                                       isNormalActive(ke.sensor_type);
            if (ke.action == ::mindone::hf::DATA_ACTION && isOneShotSensor(ke.sensor_type)) {
                onOneShotTriggered(ke.sensor_type);
            }
            if (deliverNormal) {
                aidlEvents.push_back(std::move(*e));
            }
        }
        if (!aidlEvents.empty()) postEvents(aidlEvents);
    }
}

std::optional<Event> Sensors::translateEvent(const hf_manager_event& ke) {
    auto typeInfo = ::mindone::hf::lookupSensorTypeInfo(ke.sensor_type);
    if (!typeInfo) return std::nullopt;

    Event e{};
    e.timestamp = ke.timestamp;
    e.sensorHandle = ke.sensor_type;
    e.sensorType = typeInfo->aidlType;

    if (ke.action == ::mindone::hf::FLUSH_ACTION) {
        EventPayload::MetaData meta;
        meta.what = EventPayload::MetaData::MetaDataEventType::META_DATA_FLUSH_COMPLETE;
        e.sensorType = SensorType::META_DATA;
        e.payload.set<EventPayload::meta>(meta);
        return e;
    }
    if (ke.action != ::mindone::hf::DATA_ACTION) {
        if (ke.sensor_type != ::mindone::hf::SENSOR_TYPE_MAGNETIC_FIELD) {
            calibrationStore_.onKernelEvent(ke);
        }
        return std::nullopt;
    }

    if (typeInfo->aidlType == SensorType::MAGNETIC_FIELD ||
        typeInfo->aidlType == SensorType::MAGNETIC_FIELD_UNCALIBRATED) {
        rearmMagRawMode(ke.timestamp);
        return std::nullopt;
    }

    auto gainIt = gainByHandle_.find(ke.sensor_type);
    const float gain = (gainIt != gainByHandle_.end() && gainIt->second != 0)
                                ? static_cast<float>(gainIt->second)
                                : 1.0f;
    auto scaled = [&](int idx) { return static_cast<float>(ke.word[idx]) / gain; };
    auto status = static_cast<::aidl::android::hardware::sensors::SensorStatus>(ke.accurancy);

    switch (typeInfo->aidlType) {
        case SensorType::ACCELEROMETER:
        case SensorType::MAGNETIC_FIELD:
        case SensorType::GYROSCOPE:
        case SensorType::GRAVITY:
        case SensorType::LINEAR_ACCELERATION:
        case SensorType::ORIENTATION: {
            EventPayload::Vec3 v3;
            v3.x = scaled(0);
            v3.y = scaled(1);
            v3.z = scaled(2);
            v3.status = status;
            if (typeInfo->aidlType == SensorType::GYROSCOPE) {
                recordGyroSample(ke.timestamp, v3.x, v3.y, v3.z);
            }
            e.payload.set<EventPayload::vec3>(v3);
            break;
        }
        case SensorType::MAGNETIC_FIELD_UNCALIBRATED:
        case SensorType::GYROSCOPE_UNCALIBRATED:
        case SensorType::ACCELEROMETER_UNCALIBRATED: {
            EventPayload::Uncal u;
            u.x = scaled(0);
            u.y = scaled(1);
            u.z = scaled(2);
            u.xBias = scaled(3);
            u.yBias = scaled(4);
            u.zBias = scaled(5);
            if (typeInfo->aidlType == SensorType::GYROSCOPE_UNCALIBRATED) {
                recordGyroSample(ke.timestamp, u.x - u.xBias, u.y - u.yBias, u.z - u.zBias);
            }
            e.payload.set<EventPayload::uncal>(u);
            break;
        }
        case SensorType::GAME_ROTATION_VECTOR: {
            EventPayload::Vec4 v4;
            v4.x = scaled(0);
            v4.y = scaled(1);
            v4.z = scaled(2);
            v4.w = scaled(3);
            e.payload.set<EventPayload::vec4>(v4);
            break;
        }
        case SensorType::ROTATION_VECTOR:
        case SensorType::GEOMAGNETIC_ROTATION_VECTOR: {
            EventPayload::Data data{};
            for (int i = 0; i < 4; ++i) data.values[i] = scaled(i);
            data.values[4] = -1.0f;
            e.payload.set<EventPayload::data>(data);
            break;
        }
        case SensorType::STEP_COUNTER:
            e.payload.set<EventPayload::stepCount>(static_cast<int64_t>(ke.word[0]));
            break;
        default:
            e.payload.set<EventPayload::scalar>(scaled(0));
            break;
    }
    return e;
}

void Sensors::translateRawMag(const hf_manager_event& ke, std::vector<Event>* out) {
    constexpr int32_t kMag = ::mindone::hf::SENSOR_TYPE_MAGNETIC_FIELD;
    constexpr int32_t kUncal = ::mindone::hf::SENSOR_TYPE_MAGNETIC_FIELD_UNCALIBRATED;
    const bool magOn = magActive_.load(std::memory_order_acquire);
    const bool uncalOn = uncalMagActive_.load(std::memory_order_acquire);
    const bool magDirect = directChannels_.isSensorDirectActive(kMag);
    const bool uncalDirect = directChannels_.isSensorDirectActive(kUncal);
    if (!magOn && !uncalOn && !magDirect && !uncalDirect) return;
    auto gainIt = gainByHandle_.find(kMag);
    const float gain = (gainIt != gainByHandle_.end() && gainIt->second != 0)
                                ? static_cast<float>(gainIt->second)
                                : 1.0f;
    const float rawX = static_cast<float>(ke.word[0]) / gain;
    const float rawY = -static_cast<float>(ke.word[1]) / gain;
    const float rawZ = -static_cast<float>(ke.word[2]) / gain;
    const auto sample = magCalibrator_.onRawMag(ke.timestamp, rawX, rawY, rawZ);
    if (magDirect) {
        float data[16]{};
        data[0] = sample.calX;
        data[1] = sample.calY;
        data[2] = sample.calZ;
        const uint32_t statusWord = static_cast<uint8_t>(sample.status);
        std::memcpy(&data[3], &statusWord, sizeof(statusWord));
        directChannels_.publishEvent(kMag, static_cast<int32_t>(SensorType::MAGNETIC_FIELD),
                                     ke.timestamp, data);
    }
    if (uncalDirect) {
        float data[16]{};
        data[0] = rawX;
        data[1] = rawY;
        data[2] = rawZ;
        data[3] = sample.biasX;
        data[4] = sample.biasY;
        data[5] = sample.biasZ;
        directChannels_.publishEvent(
                kUncal, static_cast<int32_t>(SensorType::MAGNETIC_FIELD_UNCALIBRATED),
                ke.timestamp, data);
    }
    if (magOn) {
        Event e{};
        e.timestamp = ke.timestamp;
        e.sensorHandle = kMag;
        e.sensorType = SensorType::MAGNETIC_FIELD;
        EventPayload::Vec3 v3{};
        v3.x = sample.calX;
        v3.y = sample.calY;
        v3.z = sample.calZ;
        v3.status = static_cast<::aidl::android::hardware::sensors::SensorStatus>(sample.status);
        e.payload.set<EventPayload::vec3>(v3);
        out->push_back(std::move(e));
    }
    if (uncalOn) {
        Event e{};
        e.timestamp = ke.timestamp;
        e.sensorHandle = kUncal;
        e.sensorType = SensorType::MAGNETIC_FIELD_UNCALIBRATED;
        EventPayload::Uncal u{};
        u.x = rawX;
        u.y = rawY;
        u.z = rawZ;
        u.xBias = sample.biasX;
        u.yBias = sample.biasY;
        u.zBias = sample.biasZ;
        e.payload.set<EventPayload::uncal>(u);
        out->push_back(std::move(e));
    }
}

bool Sensors::enableSensorLocked(int32_t handle, bool nextActive, int64_t nextPeriodNs,
                                 int64_t nextLatencyNs) {
    constexpr int32_t kMag = ::mindone::hf::SENSOR_TYPE_MAGNETIC_FIELD;
    constexpr int32_t kUncal = ::mindone::hf::SENSOR_TYPE_MAGNETIC_FIELD_UNCALIBRATED;
    auto combineWithDirect = [&](int32_t h, const SensorState& normal) -> SensorState {
        const auto direct = directChannels_.effectiveRequest(h);
        if (!direct.active) return normal;
        if (!normal.active) return SensorState{true, direct.minPeriodNs, 0};
        return SensorState{true, std::min(normal.samplingPeriodNs, direct.minPeriodNs), 0};
    };
    auto setNormalFlag = [&](int32_t h, bool active) {
        if (h > 0 && h < static_cast<int32_t>(normalActive_.size())) {
            normalActive_[static_cast<size_t>(h)].store(active, std::memory_order_release);
        }
    };
    if (handle != kMag && handle != kUncal) {
        const SensorState eff = combineWithDirect(handle, {nextActive, nextPeriodNs, nextLatencyNs});
        if (!hf_.setEnable(static_cast<uint8_t>(handle), eff.active, eff.samplingPeriodNs,
                           eff.maxReportLatencyNs)) {
            return false;
        }
        setNormalFlag(handle, nextActive);
        return true;
    }
    auto stOf = [&](int32_t h) {
        if (h == handle) return SensorState{nextActive, nextPeriodNs, nextLatencyNs};
        auto it = state_.find(h);
        return it == state_.end() ? SensorState{} : it->second;
    };
    const SensorState magSt = combineWithDirect(kMag, stOf(kMag));
    const SensorState uncalSt = combineWithDirect(kUncal, stOf(kUncal));
    const bool needRaw = magSt.active || uncalSt.active;
    int64_t effPeriod = nextPeriodNs;
    int64_t effLatency = nextLatencyNs;
    if (magSt.active && uncalSt.active) {
        effPeriod = std::min(magSt.samplingPeriodNs, uncalSt.samplingPeriodNs);
        effLatency = std::min(magSt.maxReportLatencyNs, uncalSt.maxReportLatencyNs);
    } else if (magSt.active) {
        effPeriod = magSt.samplingPeriodNs;
        effLatency = magSt.maxReportLatencyNs;
    } else if (uncalSt.active) {
        effPeriod = uncalSt.samplingPeriodNs;
        effLatency = uncalSt.maxReportLatencyNs;
    }
    SensorState prevUncal{};
    if (handle == kUncal) {
        auto it = state_.find(kUncal);
        if (it != state_.end()) prevUncal = combineWithDirect(kUncal, it->second);
        else prevUncal = combineWithDirect(kUncal, SensorState{});
        if (!hf_.setEnable(static_cast<uint8_t>(kUncal), uncalSt.active, uncalSt.samplingPeriodNs,
                           uncalSt.maxReportLatencyNs)) {
            return false;
        }
    }
    if (!hf_.setEnable(static_cast<uint8_t>(kMag), needRaw, effPeriod, effLatency)) {
        if (handle == kUncal) {
            hf_.setEnable(static_cast<uint8_t>(kUncal), prevUncal.active,
                          prevUncal.samplingPeriodNs, prevUncal.maxReportLatencyNs);
        }
        return false;
    }
    setNormalFlag(handle, nextActive);
    return true;
}

bool Sensors::syncDirectSensorLocked(int32_t handle) {
    if (!hf_.isOpen() || isTouchProximityHandle(handle)) {
        return false;
    }
    auto it = state_.find(handle);
    const SensorState st = (it != state_.end()) ? it->second : SensorState{};
    return enableSensorLocked(handle, st.active, st.samplingPeriodNs, st.maxReportLatencyNs);
}

void Sensors::onOneShotTriggered(int32_t handle) {
    if (handle <= 0 || handle >= static_cast<int32_t>(normalActive_.size())) {
        return;
    }
    normalActive_[static_cast<size_t>(handle)].store(false, std::memory_order_release);
    while (!stopReader_.load(std::memory_order_acquire)) {
        if (mutex_.try_lock()) {
            std::lock_guard<std::mutex> lock(mutex_, std::adopt_lock);
            auto it = state_.find(handle);
            if (it != state_.end() && it->second.active) {
                it->second.active = false;
                if (hf_.isOpen()) {
                    enableSensorLocked(handle, false, it->second.samplingPeriodNs,
                                       it->second.maxReportLatencyNs);
                }
            }
            return;
        }
        std::this_thread::sleep_for(std::chrono::microseconds(100));
    }
}

bool Sensors::isNormalActive(int32_t handle) const {
    if (handle <= 0 || handle >= static_cast<int32_t>(normalActive_.size())) {
        return false;
    }
    return normalActive_[static_cast<size_t>(handle)].load(std::memory_order_acquire);
}

bool Sensors::isOneShotSensor(int32_t handle) const {
    if (handle <= 0 || handle >= static_cast<int32_t>(oneShotByHandle_.size())) {
        return false;
    }
    return oneShotByHandle_[static_cast<size_t>(handle)].load(std::memory_order_acquire);
}

DirectRateLevel Sensors::maxDirectRateLevelLocked(int32_t handle) const {
    if (isTouchProximityHandle(handle) || gainByHandle_.find(handle) == gainByHandle_.end()) {
        return DirectRateLevel::Stop;
    }
    for (const auto& si : sensorList_) {
        if (si.sensorHandle != handle) continue;
        if ((si.flags & SensorInfo::SENSOR_FLAG_BITS_DIRECT_CHANNEL_ASHMEM) == 0) {
            return DirectRateLevel::Stop;
        }
        const int32_t rateBits = (si.flags & SensorInfo::SENSOR_FLAG_BITS_MASK_DIRECT_REPORT) >>
                                 SensorInfo::SENSOR_FLAG_SHIFT_DIRECT_REPORT;
        switch (rateBits) {
            case 1:
                return DirectRateLevel::Normal;
            case 2:
                return DirectRateLevel::Fast;
            case 3:
                return DirectRateLevel::VeryFast;
            default:
                return DirectRateLevel::Stop;
        }
    }
    return DirectRateLevel::Stop;
}

void Sensors::publishEventToDirectChannel(const Event& ev) {
    float data[16]{};
    switch (ev.payload.getTag()) {
        case EventPayload::vec3: {
            const auto& v = ev.payload.get<EventPayload::vec3>();
            data[0] = v.x;
            data[1] = v.y;
            data[2] = v.z;
            const uint32_t statusWord = static_cast<uint8_t>(v.status);
            std::memcpy(&data[3], &statusWord, sizeof(statusWord));
            break;
        }
        case EventPayload::uncal: {
            const auto& u = ev.payload.get<EventPayload::uncal>();
            data[0] = u.x;
            data[1] = u.y;
            data[2] = u.z;
            data[3] = u.xBias;
            data[4] = u.yBias;
            data[5] = u.zBias;
            break;
        }
        case EventPayload::vec4: {
            const auto& v = ev.payload.get<EventPayload::vec4>();
            data[0] = v.x;
            data[1] = v.y;
            data[2] = v.z;
            data[3] = v.w;
            break;
        }
        case EventPayload::data: {
            const auto& d = ev.payload.get<EventPayload::data>();
            for (size_t i = 0; i < 16 && i < d.values.size(); ++i) {
                data[i] = d.values[i];
            }
            break;
        }
        case EventPayload::scalar:
            data[0] = ev.payload.get<EventPayload::scalar>();
            break;
        default:
            return;
    }
    directChannels_.publishEvent(ev.sensorHandle, static_cast<int32_t>(ev.sensorType),
                                 ev.timestamp, data);
}

void Sensors::rearmMagRawMode(int64_t timestampNs) {
    constexpr int64_t kRearmIntervalNs = 1000LL * 1000 * 1000;
    if (lastMagRearmNs_ != 0 && timestampNs - lastMagRearmNs_ < kRearmIntervalNs) return;
    lastMagRearmNs_ = timestampNs;
    hf_.setRawData(::mindone::hf::SENSOR_TYPE_MAGNETIC_FIELD, false);
    if (!hf_.setRawData(::mindone::hf::SENSOR_TYPE_MAGNETIC_FIELD, true)) {
        ALOGE("failed to re-enable raw magnetometer mode");
    }
}

void Sensors::recordGyroSample(int64_t timestampNs, float wx, float wy, float wz) {
    magCalibrator_.onGyro(timestampNs, wx, wy, wz);
}

void Sensors::postEvents(const std::vector<Event>& events) {
    constexpr int64_t kSpaceWaitNs = 5000LL * 1000 * 1000;
    constexpr int kMaxWakeLockRetries = 5;
    size_t offset = 0;
    int wakeLockRetries = 0;
    while (offset < events.size() && !stopReader_.load()) {
        bool retryDelay = false;
        {
            std::lock_guard<std::mutex> lock(writeLock_);
            if (!eventQueue_ || !eventQueueFlag_) return;
            const size_t count = std::min(events.size() - offset, eventQueue_->availableToWrite());
            if (count > 0) {
                int32_t wakeUp = 0;
                for (size_t i = offset; i < offset + count; ++i) {
                    if (events[i].sensorType != SensorType::META_DATA) {
                        auto it = wakeUpByHandle_.find(events[i].sensorHandle);
                        if (it != wakeUpByHandle_.end() && it->second) ++wakeUp;
                    }
                }
                std::lock_guard<std::mutex> wakeLock(wakeLockLock_);
                const int64_t previousDeadline = autoReleaseWakeLockTime_;
                if (wakeUp > 0) updateWakeLockLocked(wakeUp, 0);
                const bool wakeLockReady = wakeUp == 0 || hasWakeLock_;
                const bool allowWithoutWakeLock =
                        !wakeLockReady && wakeLockRetries >= kMaxWakeLockRetries;
                if (allowWithoutWakeLock) {
                    ALOGE("hf_manager->AIDL: wake lock unavailable after %d retries, delivering %zu events",
                          wakeLockRetries, count);
                }
                if ((wakeLockReady || allowWithoutWakeLock) &&
                        eventQueue_->write(events.data() + offset, count)) {
                    if (allowWithoutWakeLock && wakeUp > 0) {
                        autoReleaseWakeLockTime_ = previousDeadline;
                        updateWakeLockLocked(0, wakeUp);
                    }
                    eventQueueFlag_->wake(kEventQueueFlagBitsReadAndProcess);
                    offset += count;
                    wakeLockRetries = 0;
                    continue;
                }
                if (wakeUp > 0) {
                    autoReleaseWakeLockTime_ = previousDeadline;
                    updateWakeLockLocked(0, wakeUp);
                }
                if (!wakeLockReady) ++wakeLockRetries;
                retryDelay = true;
            }
        }
        if (stopReader_.load()) break;
        if (retryDelay) {
            std::this_thread::sleep_for(std::chrono::milliseconds(100));
            continue;
        }
        uint32_t state = 0;
        const auto status = eventQueueFlag_->wait(kEventQueueFlagBitsEventsRead, &state,
                                                  kSpaceWaitNs, true);
        if (status != ::android::OK && status != ::android::TIMED_OUT) {
            ALOGE("hf_manager->AIDL: event FMQ wait failed: %d", status);
            std::this_thread::sleep_for(std::chrono::milliseconds(100));
        }
    }
}

void Sensors::startWakeLockThreadLocked() {
    if (wakeLockThread_.joinable()) return;
    readWakeLockQueueRun_.store(true);
    wakeLockThread_ = std::thread(&Sensors::readWakeLockFMQ, this);
}

void Sensors::stopWakeLockThreadLocked() {
    readWakeLockQueueRun_.store(false);
    if (wakeLockQueueFlag_) {
        wakeLockQueueFlag_->wake(
                static_cast<uint32_t>(ISensors::WAKE_LOCK_QUEUE_FLAG_BITS_DATA_WRITTEN));
    }
    if (wakeLockThread_.joinable()) wakeLockThread_.join();
    if (wakeLockQueueFlag_) {
        EventFlag::deleteEventFlag(&wakeLockQueueFlag_);
    }
    std::lock_guard<std::mutex> lock(wakeLockLock_);
    if (hasWakeLock_ && release_wake_lock(kWakeLockName) == 0) hasWakeLock_ = false;
    outstandingWakeUpEvents_ = 0;
}

void Sensors::readWakeLockFMQ() {
    constexpr int64_t kHeldTimeoutNs = 500LL * 1000 * 1000;
    constexpr int64_t kIdleTimeoutNs = 5000LL * 1000 * 1000;

    while (readWakeLockQueueRun_.load()) {
        int64_t timeoutNs;
        {
            std::lock_guard<std::mutex> lock(wakeLockLock_);
            timeoutNs = hasWakeLock_ ? kHeldTimeoutNs : kIdleTimeoutNs;
        }
        int64_t eventsHandled = 0;
        if (wakeLockQueue_ && wakeLockQueueFlag_) {
            uint32_t efState = 0;
            wakeLockQueueFlag_->wait(
                    static_cast<uint32_t>(ISensors::WAKE_LOCK_QUEUE_FLAG_BITS_DATA_WRITTEN),
                    &efState, timeoutNs, true);
            if (!readWakeLockQueueRun_.load()) break;
            int32_t count = 0;
            while (wakeLockQueue_->availableToRead() > 0 && wakeLockQueue_->read(&count, 1)) {
                if (count > 0) {
                    eventsHandled = std::min<int64_t>(
                            eventsHandled + static_cast<int64_t>(count),
                            std::numeric_limits<int32_t>::max());
                }
            }
        } else {
            usleep(static_cast<useconds_t>(timeoutNs / 1000));
            if (!readWakeLockQueueRun_.load()) break;
        }
        updateWakeLock(0, static_cast<int32_t>(eventsHandled));
    }
}

void Sensors::updateWakeLock(int32_t eventsWritten, int32_t eventsHandled) {
    std::lock_guard<std::mutex> lock(wakeLockLock_);
    updateWakeLockLocked(eventsWritten, eventsHandled);
}

void Sensors::updateWakeLockLocked(int32_t eventsWritten, int32_t eventsHandled) {
    const int64_t written = eventsWritten > 0 ? static_cast<int64_t>(eventsWritten) : 0;
    const int64_t handled = eventsHandled > 0 ? static_cast<int64_t>(eventsHandled) : 0;
    const int64_t newVal = static_cast<int64_t>(outstandingWakeUpEvents_) + written - handled;
    outstandingWakeUpEvents_ = static_cast<int32_t>(
            std::clamp<int64_t>(newVal, 0, std::numeric_limits<int32_t>::max()));
    if (eventsWritten > 0) {
        autoReleaseWakeLockTime_ =
                ::android::uptimeMillis() +
                static_cast<int64_t>(ISensors::WAKE_LOCK_TIMEOUT_SECONDS) * 1000;
    }
    if (!hasWakeLock_ && outstandingWakeUpEvents_ > 0 &&
        acquire_wake_lock(PARTIAL_WAKE_LOCK, kWakeLockName) == 0) {
        hasWakeLock_ = true;
    } else if (hasWakeLock_) {
        if (::android::uptimeMillis() > autoReleaseWakeLockTime_) {
            ALOGD("no wake-lock FMQ acknowledgements for %d s, auto-releasing the wake lock",
                  static_cast<int>(ISensors::WAKE_LOCK_TIMEOUT_SECONDS));
            outstandingWakeUpEvents_ = 0;
        }
        if (outstandingWakeUpEvents_ == 0 && release_wake_lock(kWakeLockName) == 0) {
            hasWakeLock_ = false;
        }
    }
}


::ndk::ScopedAStatus Sensors::getSensorsList(std::vector<SensorInfo>* _aidl_return) {
    ensureEnumerated();
    std::lock_guard<std::mutex> lock(mutex_);
    *_aidl_return = sensorList_;
    return ::ndk::ScopedAStatus::ok();
}

::ndk::ScopedAStatus Sensors::initialize(
        const MQDescriptor<Event, SynchronizedReadWrite>& in_eventQueueDescriptor,
        const MQDescriptor<int32_t, SynchronizedReadWrite>& in_wakeLockDescriptor,
        const std::shared_ptr<ISensorsCallback>& in_sensorsCallback) {
    std::lock_guard<std::mutex> lock(mutex_);
    const uint64_t nextGen = deathGuard_->generation.fetch_add(1, std::memory_order_acq_rel) + 1;
    unlinkCallbackLocked();
    stopReaderLocked();
    deactivateAllSensorsLocked();
    callback_.reset();
    {
        std::lock_guard<std::mutex> writeGuard(writeLock_);
        eventQueue_.reset();
    }
    wakeLockQueue_.reset();

    auto nextEventQueue = std::make_unique<AidlMessageQueue<Event, SynchronizedReadWrite>>(
            in_eventQueueDescriptor);
    auto nextWakeLockQueue = std::make_unique<AidlMessageQueue<int32_t, SynchronizedReadWrite>>(
            in_wakeLockDescriptor);
    if (!nextEventQueue->isValid() || !nextWakeLockQueue->isValid()) {
        ALOGE("initialize(): invalid FMQ descriptor");
        return ::ndk::ScopedAStatus::fromExceptionCode(EX_ILLEGAL_ARGUMENT);
    }
    EventFlag* nextEventFlag = nullptr;
    if (EventFlag::createEventFlag(nextEventQueue->getEventFlagWord(), &nextEventFlag) !=
        ::android::OK) {
        ALOGE("initialize(): EventFlag::createEventFlag(eventQueue) failed");
        return ::ndk::ScopedAStatus::fromExceptionCode(EX_ILLEGAL_STATE);
    }
    EventFlag* nextWakeFlag = nullptr;
    if (EventFlag::createEventFlag(nextWakeLockQueue->getEventFlagWord(), &nextWakeFlag) !=
        ::android::OK) {
        EventFlag::deleteEventFlag(&nextEventFlag);
        ALOGE("initialize(): EventFlag::createEventFlag(wakeLockQueue) failed");
        return ::ndk::ScopedAStatus::fromExceptionCode(EX_ILLEGAL_STATE);
    }
    {
        std::lock_guard<std::mutex> writeGuard(writeLock_);
        eventQueue_ = std::move(nextEventQueue);
        eventQueueFlag_ = nextEventFlag;
    }
    wakeLockQueue_ = std::move(nextWakeLockQueue);
    wakeLockQueueFlag_ = nextWakeFlag;
    callback_ = in_sensorsCallback;
    if (callback_ && deathRecipient_.get() != nullptr) {
        AIBinder* binder = callback_->asBinder().get();
        if (binder != nullptr) {
            auto* cookie = new LinkCookie{deathGuard_, nextGen};
            const binder_status_t st =
                    AIBinder_linkToDeath(binder, deathRecipient_.get(), cookie);
            if (st == STATUS_OK) {
                linkedDeathCookie_ = cookie;
            } else {
                ALOGW("initialize(): AIBinder_linkToDeath failed: %d", st);
            }
        }
    }

    ensureEnumeratedLocked();

    startWakeLockThreadLocked();
    startReaderLocked();
    return ::ndk::ScopedAStatus::ok();
}

::ndk::ScopedAStatus Sensors::activate(int32_t in_sensorHandle, bool in_enabled) {
    ensureEnumerated();
    std::lock_guard<std::mutex> lock(mutex_);
    if (isTouchProximityHandle(in_sensorHandle)) {
        return activateTouchProximityLocked(in_enabled);
    }
    if (gainByHandle_.find(in_sensorHandle) == gainByHandle_.end()) {
        return ::ndk::ScopedAStatus::fromExceptionCode(EX_ILLEGAL_ARGUMENT);
    }
#if defined(MINDONE_HF_RUST_WIRE)
    const auto found = state_.find(in_sensorHandle);
    const SensorState st = found == state_.end() ? SensorState{} : found->second;
    const mindone_hf_state current{st.samplingPeriodNs, st.maxReportLatencyNs,
                                   st.active ? 1u : 0u, 0};
    mindone_hf_state_transition transition{};
    if (mindone_hf_state_activate(&current, in_sensorHandle, in_enabled ? 1u : 0u,
                                  &transition) != 0) {
        return ::ndk::ScopedAStatus::fromExceptionCode(EX_ILLEGAL_ARGUMENT);
    }
    if (!enableSensorLocked(in_sensorHandle, transition.next.active != 0,
                            transition.next.period_ns, transition.next.latency_ns)) {
        return ::ndk::ScopedAStatus::fromServiceSpecificError(EIO);
    }
    state_[in_sensorHandle] = {transition.next.active != 0, transition.next.period_ns,
                               transition.next.latency_ns};
#else
    SensorState& st = state_[in_sensorHandle];
    if (!enableSensorLocked(in_sensorHandle, in_enabled, st.samplingPeriodNs,
                            st.maxReportLatencyNs)) {
        return ::ndk::ScopedAStatus::fromServiceSpecificError(EIO);
    }
    st.active = in_enabled;
#endif
    if (in_sensorHandle == ::mindone::hf::SENSOR_TYPE_MAGNETIC_FIELD) {
        magActive_.store(in_enabled, std::memory_order_release);
    } else if (in_sensorHandle == ::mindone::hf::SENSOR_TYPE_MAGNETIC_FIELD_UNCALIBRATED) {
        uncalMagActive_.store(in_enabled, std::memory_order_release);
    }
    return ::ndk::ScopedAStatus::ok();
}

::ndk::ScopedAStatus Sensors::batch(int32_t in_sensorHandle, int64_t in_samplingPeriodNs,
                                     int64_t in_maxReportLatencyNs) {
    ensureEnumerated();
    std::lock_guard<std::mutex> lock(mutex_);
    if (isTouchProximityHandle(in_sensorHandle)) {
        return batchTouchProximityLocked(in_samplingPeriodNs, in_maxReportLatencyNs);
    }
    if (gainByHandle_.find(in_sensorHandle) == gainByHandle_.end()) {
        return ::ndk::ScopedAStatus::fromExceptionCode(EX_ILLEGAL_ARGUMENT);
    }
#if defined(MINDONE_HF_RUST_WIRE)
    const auto found = state_.find(in_sensorHandle);
    const SensorState st = found == state_.end() ? SensorState{} : found->second;
    const mindone_hf_state current{st.samplingPeriodNs, st.maxReportLatencyNs,
                                   st.active ? 1u : 0u, 0};
    mindone_hf_state_transition transition{};
    if (mindone_hf_state_batch(&current, in_sensorHandle, in_samplingPeriodNs,
                               in_maxReportLatencyNs, &transition) != 0) {
        return ::ndk::ScopedAStatus::fromExceptionCode(EX_ILLEGAL_ARGUMENT);
    }
    if (transition.command == MINDONE_HF_STATE_ENABLE &&
        !enableSensorLocked(in_sensorHandle, transition.next.active != 0,
                            transition.next.period_ns, transition.next.latency_ns)) {
        return ::ndk::ScopedAStatus::fromServiceSpecificError(EIO);
    }
    state_[in_sensorHandle] = {transition.next.active != 0, transition.next.period_ns,
                               transition.next.latency_ns};
#else
    if (in_samplingPeriodNs < 0 || in_maxReportLatencyNs < 0) {
        return ::ndk::ScopedAStatus::fromExceptionCode(EX_ILLEGAL_ARGUMENT);
    }
    SensorState& st = state_[in_sensorHandle];
    if (st.active) {
        if (!enableSensorLocked(in_sensorHandle, true, in_samplingPeriodNs,
                            in_maxReportLatencyNs)) {
            return ::ndk::ScopedAStatus::fromServiceSpecificError(EIO);
        }
    }
    st.samplingPeriodNs = in_samplingPeriodNs;
    st.maxReportLatencyNs = in_maxReportLatencyNs;
#endif
    return ::ndk::ScopedAStatus::ok();
}

::ndk::ScopedAStatus Sensors::flush(int32_t in_sensorHandle) {
    ensureEnumerated();
    std::lock_guard<std::mutex> lock(mutex_);
    if (isTouchProximityHandle(in_sensorHandle)) {
        return flushTouchProximityLocked();
    }
#if defined(MINDONE_HF_RUST_WIRE)
    auto it = state_.find(in_sensorHandle);
    if (gainByHandle_.find(in_sensorHandle) == gainByHandle_.end() || it == state_.end()) {
        return ::ndk::ScopedAStatus::fromExceptionCode(EX_ILLEGAL_ARGUMENT);
    }
    bool oneShot = false;
    for (const auto& si : sensorList_) {
        if (si.sensorHandle == in_sensorHandle) {
            oneShot = (si.flags & SensorInfo::SENSOR_FLAG_BITS_MASK_REPORTING_MODE) ==
                    SensorInfo::SENSOR_FLAG_BITS_ONE_SHOT_MODE;
            break;
        }
    }
    const SensorState& st = it->second;
    const mindone_hf_state current{st.samplingPeriodNs, st.maxReportLatencyNs,
                                   st.active ? 1u : 0u, 0};
    mindone_hf_state_transition transition{};
    if (mindone_hf_state_flush(&current, in_sensorHandle, oneShot ? 1u : 0u, &transition) != 0) {
        return ::ndk::ScopedAStatus::fromExceptionCode(EX_ILLEGAL_ARGUMENT);
    }
    if (!hf_.requestFlush(static_cast<uint8_t>(in_sensorHandle))) {
        return ::ndk::ScopedAStatus::fromServiceSpecificError(EIO);
    }
    return ::ndk::ScopedAStatus::ok();
#else
    if (gainByHandle_.find(in_sensorHandle) == gainByHandle_.end()) {
        return ::ndk::ScopedAStatus::fromExceptionCode(EX_ILLEGAL_ARGUMENT);
    }
    for (const auto& si : sensorList_) {
        if (si.sensorHandle == in_sensorHandle &&
            (si.flags & SensorInfo::SENSOR_FLAG_BITS_MASK_REPORTING_MODE) ==
                    SensorInfo::SENSOR_FLAG_BITS_ONE_SHOT_MODE) {
            return ::ndk::ScopedAStatus::fromExceptionCode(EX_ILLEGAL_ARGUMENT);
        }
    }
    auto it = state_.find(in_sensorHandle);
    if (it == state_.end() || !it->second.active) {
        return ::ndk::ScopedAStatus::fromExceptionCode(EX_ILLEGAL_ARGUMENT);
    }
    if (!hf_.requestFlush(static_cast<uint8_t>(in_sensorHandle))) {
        return ::ndk::ScopedAStatus::fromServiceSpecificError(EIO);
    }
    return ::ndk::ScopedAStatus::ok();
#endif
}

::ndk::ScopedAStatus Sensors::setOperationMode(ISensors::OperationMode in_mode) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (in_mode != ISensors::OperationMode::NORMAL) {
        return ::ndk::ScopedAStatus::fromExceptionCode(EX_UNSUPPORTED_OPERATION);
    }
    mode_ = in_mode;
    return ::ndk::ScopedAStatus::ok();
}

::ndk::ScopedAStatus Sensors::injectSensorData(const Event& ) {
    return ::ndk::ScopedAStatus::fromExceptionCode(EX_UNSUPPORTED_OPERATION);
}

::ndk::ScopedAStatus Sensors::registerDirectChannel(const ISensors::SharedMemInfo& in_mem,
                                                     int32_t* _aidl_return) {
    ensureEnumerated();
    *_aidl_return = -1;
    if (in_mem.format != ISensors::SharedMemInfo::SharedMemFormat::SENSORS_EVENT ||
        in_mem.type != ISensors::SharedMemInfo::SharedMemType::ASHMEM ||
        in_mem.size < static_cast<int32_t>(sizeof(DirectSensorEvent)) ||
        static_cast<size_t>(in_mem.size) > kMaxDirectChannelBytes ||
        in_mem.memoryHandle.fds.size() != 1) {
        return ::ndk::ScopedAStatus::fromExceptionCode(EX_ILLEGAL_ARGUMENT);
    }
    const int fd = in_mem.memoryHandle.fds[0].get();
    const auto res = directChannels_.registerAshmemChannel(
            fd, static_cast<size_t>(in_mem.size), _aidl_return);
    switch (res) {
        case DirectChannelManager::RegisterResult::Ok:
            return ::ndk::ScopedAStatus::ok();
        case DirectChannelManager::RegisterResult::InvalidArgument:
            return ::ndk::ScopedAStatus::fromExceptionCode(EX_ILLEGAL_ARGUMENT);
        case DirectChannelManager::RegisterResult::NoMemory:
            return ::ndk::ScopedAStatus::fromServiceSpecificError(ISensors::ERROR_NO_MEMORY);
    }
    return ::ndk::ScopedAStatus::fromServiceSpecificError(ISensors::ERROR_NO_MEMORY);
}

::ndk::ScopedAStatus Sensors::unregisterDirectChannel(int32_t in_channelHandle) {
    std::lock_guard<std::mutex> lock(mutex_);
    const auto affected = directChannels_.unregisterChannel(in_channelHandle);
    for (int32_t handle : affected) {
        syncDirectSensorLocked(handle);
    }
    return ::ndk::ScopedAStatus::ok();
}

::ndk::ScopedAStatus Sensors::configDirectReport(int32_t in_sensorHandle,
                                                  int32_t in_channelHandle,
                                                  ISensors::RateLevel in_rate,
                                                  int32_t* _aidl_return) {
    ensureEnumerated();
    *_aidl_return = 0;

    DirectRateLevel rate = DirectRateLevel::Stop;
    switch (in_rate) {
        case ISensors::RateLevel::STOP:
            rate = DirectRateLevel::Stop;
            break;
        case ISensors::RateLevel::NORMAL:
            rate = DirectRateLevel::Normal;
            break;
        case ISensors::RateLevel::FAST:
            rate = DirectRateLevel::Fast;
            break;
        case ISensors::RateLevel::VERY_FAST:
            rate = DirectRateLevel::VeryFast;
            break;
        default:
            return ::ndk::ScopedAStatus::fromExceptionCode(EX_ILLEGAL_ARGUMENT);
    }

    std::lock_guard<std::mutex> lock(mutex_);
    DirectRateLevel maxRate = DirectRateLevel::Stop;
    if (in_sensorHandle != -1) {
        maxRate = maxDirectRateLevelLocked(in_sensorHandle);
        if (maxRate == DirectRateLevel::Stop) {
            return ::ndk::ScopedAStatus::fromExceptionCode(EX_ILLEGAL_ARGUMENT);
        }
    }

    std::vector<int32_t> affected;
    DirectRateLevel prevRate = DirectRateLevel::Stop;
    int32_t token = 0;
    if (!directChannels_.configReport(in_channelHandle, in_sensorHandle, rate, maxRate, &token,
                                      &affected, &prevRate)) {
        return ::ndk::ScopedAStatus::fromExceptionCode(EX_ILLEGAL_ARGUMENT);
    }

    bool ok = true;
    for (int32_t handle : affected) {
        if (!syncDirectSensorLocked(handle)) {
            ok = false;
        }
    }
    if (!ok && in_sensorHandle != -1) {
        int32_t ignoredToken = 0;
        directChannels_.configReport(in_channelHandle, in_sensorHandle, prevRate, maxRate,
                                     &ignoredToken, nullptr, nullptr);
        syncDirectSensorLocked(in_sensorHandle);
        return ::ndk::ScopedAStatus::fromServiceSpecificError(EIO);
    }
    *_aidl_return = token;
    return ::ndk::ScopedAStatus::ok();
}

}
}
