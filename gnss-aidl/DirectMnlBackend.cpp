/*
 * SPDX-FileCopyrightText: 2026 The LineageOS Project
 * SPDX-License-Identifier: Apache-2.0
 */

#include "DirectMnlBackend.h"

#include "GnssSanitize.h"

#include <algorithm>
#include <cmath>
#include <ctime>
#include <limits>
#include <utility>
#if defined(__linux__)
#include <cerrno>
#include <poll.h>
#include <sys/eventfd.h>
#include <sys/timerfd.h>
#include <unistd.h>
#endif

namespace mindone::gnss {

namespace {

constexpr uint32_t kStateTowDecoded = 1u << 3;
constexpr uint32_t kStateGloTodDecoded = 1u << 7;
constexpr uint32_t kStateTowKnown = 1u << 14;
constexpr uint32_t kStateGloTodKnown = 1u << 15;
constexpr uint8_t kSvFlagHasEphemeris = 1u << 0;
constexpr uint8_t kSvFlagHasAlmanac = 1u << 1;
constexpr int32_t kPowerCapabilityMask = 0x3f;
constexpr float kDefaultTimeUncNs = 1000000.0f;
constexpr float kDefaultFreqUncNsps = 50000.0f;

int64_t currentUtcMs() {
    auto now = std::chrono::system_clock::now();
    return std::chrono::duration_cast<std::chrono::milliseconds>(now.time_since_epoch()).count();
}

}

thread_local size_t DirectMnlBackend::sDispatchDepth_ = 0;

DirectMnlBackend::DirectMnlBackend(std::shared_ptr<mnl::IMnlTransport> transport,
                                   DirectBackendOptions options)
    : transport_(std::move(transport)),
      options_(std::move(options)),
      gnssName_(options_.defaultGnssName) {}

DirectMnlBackend::~DirectMnlBackend() { stop(); }

bool DirectMnlBackend::isDispatching() { return sDispatchDepth_ != 0; }

bool DirectMnlBackend::isValidNmeaSentence(std::string_view nmea) {
    if (nmea.size() < 4 || nmea.size() > 82 || nmea.front() != '$' ||
        nmea.substr(nmea.size() - 2) != "\r\n") {
        return false;
    }
    nmea.remove_suffix(2);
    return std::all_of(nmea.begin(), nmea.end(), [](unsigned char value) {
        return value >= 0x20 && value <= 0x7e;
    });
}

int64_t DirectMnlBackend::bootTimeNs() {
    struct timespec ts {};
#ifdef CLOCK_BOOTTIME
    if (clock_gettime(CLOCK_BOOTTIME, &ts) == 0) {
        return static_cast<int64_t>(ts.tv_sec) * 1000000000LL + ts.tv_nsec;
    }
#endif
    if (clock_gettime(CLOCK_MONOTONIC, &ts) == 0) {
        return static_cast<int64_t>(ts.tv_sec) * 1000000000LL + ts.tv_nsec;
    }
    return 0;
}

bool DirectMnlBackend::start() {
    std::lock_guard lifecycleLock(lifecycleMutex_);
    if (!transport_) {
        return false;
    }
    {
        std::lock_guard lock(stateMutex_);
        if (started_) {
            return true;
        }
        started_ = true;
    }
    startTimerThread();
    bool ok = transport_->start(
            [this](std::span<const uint8_t> datagram) { handlePacket(datagram); });
    if (!ok) {
        {
            std::lock_guard lock(stateMutex_);
            started_ = false;
            ++sessionGen_;
        }
        stopTimerThread();
        return false;
    }
    if (options_.sendHalRebootOnStart) {
        static_cast<void>(sendEncoded(mnl::encodeHalReboot()));
    }
    return true;
}

void DirectMnlBackend::stop() {
    releaseWakelockIfHeld();
    std::lock_guard lifecycleLock(lifecycleMutex_);
    {
        std::lock_guard lock(stateMutex_);
        if (!started_) {
            return;
        }
        started_ = false;
        sessionOpen_ = false;
        locationActive_ = false;
        svStatusEnabled_ = false;
        nmeaEnabled_ = false;
        dutyCyclePaused_ = false;
        wakelockHeld_ = false;
        measActive_ = false;
        navActive_ = false;
        ++sessionGen_;
        cancelScheduleTimerLocked();
    }
    if (transport_) {
        transport_->stop();
    }
    stopTimerThread();
    std::unique_lock lock(stateMutex_);
    gnssListener_.reset();
    agnssListener_.reset();
    agnssRilListener_.reset();
    measurementListener_.reset();
    navigationListener_.reset();
    visibilityListener_.reset();
    powerListener_.reset();
    niListener_.reset();
    waitForCallbacksDrainedLocked(lock);
}

bool DirectMnlBackend::isRunning() const {
    std::lock_guard lock(stateMutex_);
    return started_ && transport_ && transport_->isRunning();
}

void DirectMnlBackend::startTimerThread() {
    std::lock_guard lock(timerMutex_);
    if (timerThread_.joinable()) {
        return;
    }
    timerStop_ = false;
    timerArmed_ = false;
#if defined(__linux__)
    if (timerFd_ < 0) {
        timerFd_ = ::timerfd_create(CLOCK_BOOTTIME_ALARM, TFD_NONBLOCK | TFD_CLOEXEC);
        if (timerFd_ < 0) {
            timerFd_ = ::timerfd_create(CLOCK_BOOTTIME, TFD_NONBLOCK | TFD_CLOEXEC);
        }
    }
    if (timerWakeFd_ < 0) {
        timerWakeFd_ = ::eventfd(0, EFD_NONBLOCK | EFD_CLOEXEC);
    }
#endif
    timerThread_ = std::thread(&DirectMnlBackend::timerLoop, this);
}

void DirectMnlBackend::stopTimerThread() {
    std::thread thread;
    {
        std::lock_guard lock(timerMutex_);
        timerStop_ = true;
        timerArmed_ = false;
        ++timerGeneration_;
#if defined(__linux__)
        if (timerFd_ >= 0) {
            struct itimerspec disarm{};
            (void)::timerfd_settime(timerFd_, 0, &disarm, nullptr);
        }
        if (timerWakeFd_ >= 0) {
            uint64_t one = 1;
            (void)::write(timerWakeFd_, &one, sizeof(one));
        }
#endif
        timerCv_.notify_all();
        thread = std::move(timerThread_);
    }
    if (thread.joinable()) {
        thread.join();
    }
#if defined(__linux__)
    std::lock_guard lock(timerMutex_);
    if (timerFd_ >= 0) {
        ::close(timerFd_);
        timerFd_ = -1;
    }
    if (timerWakeFd_ >= 0) {
        ::close(timerWakeFd_);
        timerWakeFd_ = -1;
    }
#endif
}

void DirectMnlBackend::armScheduleTimerLocked(std::chrono::milliseconds delay,
                                              uint64_t sessionGen) {
    std::lock_guard lock(timerMutex_);
    if (timerStop_) {
        return;
    }
    ++timerGeneration_;
    timerSessionGen_ = sessionGen;
    timerArmed_ = true;
    timerDeadline_ = std::chrono::steady_clock::now() + delay;
#if defined(__linux__)
    if (timerFd_ >= 0) {
        const int64_t ms = std::max<int64_t>(1, delay.count());
        struct itimerspec spec{};
        spec.it_value.tv_sec = static_cast<time_t>(ms / 1000);
        spec.it_value.tv_nsec = static_cast<long>((ms % 1000) * 1000000LL);
        (void)::timerfd_settime(timerFd_, 0, &spec, nullptr);
    }
    if (timerWakeFd_ >= 0) {
        uint64_t one = 1;
        (void)::write(timerWakeFd_, &one, sizeof(one));
    }
#endif
    timerCv_.notify_all();
}

void DirectMnlBackend::cancelScheduleTimerLocked() {
    std::lock_guard lock(timerMutex_);
    ++timerGeneration_;
    timerArmed_ = false;
#if defined(__linux__)
    if (timerFd_ >= 0) {
        struct itimerspec disarm{};
        (void)::timerfd_settime(timerFd_, 0, &disarm, nullptr);
    }
    if (timerWakeFd_ >= 0) {
        uint64_t one = 1;
        (void)::write(timerWakeFd_, &one, sizeof(one));
    }
#endif
    timerCv_.notify_all();
}

void DirectMnlBackend::timerLoop() {
#if defined(__linux__)
    int tfd = -1;
    int wfd = -1;
    {
        std::lock_guard lock(timerMutex_);
        tfd = timerFd_;
        wfd = timerWakeFd_;
    }
    if (tfd >= 0 && wfd >= 0) {
        for (;;) {
            {
                std::lock_guard lock(timerMutex_);
                if (timerStop_) {
                    break;
                }
            }
            struct pollfd fds[2]{};
            fds[0].fd = wfd;
            fds[0].events = POLLIN;
            fds[1].fd = tfd;
            fds[1].events = POLLIN;
            int rc = ::poll(fds, 2, -1);
            if (rc < 0) {
                if (errno == EINTR) {
                    continue;
                }
                break;
            }
            if ((fds[0].revents & (POLLERR | POLLHUP | POLLNVAL)) != 0 ||
                (fds[1].revents & (POLLERR | POLLHUP | POLLNVAL)) != 0) {
                break;
            }
            if ((fds[0].revents & POLLIN) != 0) {
                uint64_t drained = 0;
                (void)::read(wfd, &drained, sizeof(drained));
            }
            uint64_t armedSessionGen = 0;
            {
                std::lock_guard lock(timerMutex_);
                if (timerStop_) {
                    break;
                }
                if ((fds[1].revents & POLLIN) == 0 || !timerArmed_) {
                    continue;
                }
                uint64_t expirations = 0;
                ssize_t n = ::read(tfd, &expirations, sizeof(expirations));
                if (n != static_cast<ssize_t>(sizeof(expirations)) || expirations == 0) {
                    continue;
                }
                timerArmed_ = false;
                armedSessionGen = timerSessionGen_;
            }
            std::lock_guard cmdLock(cmdMutex_);
            bool shouldRestart = false;
            {
                std::lock_guard lock(stateMutex_);
                if (started_ && sessionOpen_ && locationActive_ && dutyCyclePaused_ &&
                    sessionGen_ == armedSessionGen) {
                    dutyCyclePaused_ = false;
                    shouldRestart = true;
                }
            }
            if (shouldRestart) {
                static_cast<void>(sendEncoded(mnl::encodeGpsStart()));
            }
        }
        return;
    }
#endif
    for (;;) {
        uint64_t armedSessionGen = 0;
        {
            std::unique_lock lock(timerMutex_);
            timerCv_.wait(lock, [this] { return timerStop_ || timerArmed_; });
            if (timerStop_) {
                break;
            }
            auto deadline = timerDeadline_;
            uint64_t expectedGen = timerGeneration_;
            timerCv_.wait_until(lock, deadline, [this, expectedGen] {
                return timerStop_ || !timerArmed_ || timerGeneration_ != expectedGen;
            });
            if (timerStop_) {
                break;
            }
            if (!timerArmed_ || timerGeneration_ != expectedGen) {
                continue;
            }
            timerArmed_ = false;
            armedSessionGen = timerSessionGen_;
        }
        std::lock_guard cmdLock(cmdMutex_);
        bool shouldRestart = false;
        {
            std::lock_guard lock(stateMutex_);
            if (started_ && sessionOpen_ && locationActive_ && dutyCyclePaused_ &&
                sessionGen_ == armedSessionGen) {
                dutyCyclePaused_ = false;
                shouldRestart = true;
            }
        }
        if (shouldRestart) {
            static_cast<void>(sendEncoded(mnl::encodeGpsStart()));
        }
    }
}

bool DirectMnlBackend::sendEncoded(const std::optional<std::vector<uint8_t>>& packet) {
    if (!packet.has_value() || !transport_) {
        return false;
    }
    return transport_->send(*packet);
}

template <typename Listener, typename Fn>
void DirectMnlBackend::dispatch(const std::shared_ptr<Listener>& listener, Fn&& fn) {
    if (!listener) {
        return;
    }
    {
        std::lock_guard lock(stateMutex_);
        ++callbacksInFlight_;
    }
    ++sDispatchDepth_;
    fn(*listener);
    --sDispatchDepth_;
    {
        std::lock_guard lock(stateMutex_);
        --callbacksInFlight_;
        callbacksDrained_.notify_all();
    }
}

void DirectMnlBackend::waitForCallbacksDrainedLocked(std::unique_lock<std::mutex>& lock) {
    if (sDispatchDepth_ != 0) {
        return;
    }
    callbacksDrained_.wait(lock, [this] { return callbacksInFlight_ == 0; });
}

bool DirectMnlBackend::openSessionNoCallbacks(std::shared_ptr<GnssEventListener> listener,
                                              InitialSessionInfo* outInfo) {
    if (!listener) {
        return false;
    }
    InitialSessionInfo info{};
    info.yearOfHw = options_.yearOfHw;
    {
        std::lock_guard cmdLock(cmdMutex_);
        {
            std::unique_lock lock(stateMutex_);
            if (!started_) {
                return false;
            }
            gnssListener_ = listener;
            sessionOpen_ = true;
            wakelockHeld_ = false;
            locationActive_ = false;
            svStatusEnabled_ = false;
            nmeaEnabled_ = false;
            dutyCyclePaused_ = false;
            reportIntervalSec_ = 1.0f;
            positionIntervalMs_ = 1000;
            fixDecimationCounter_ = 0;
            fixDecimationModulus_ = 1;
            ++sessionGen_;
            cancelScheduleTimerLocked();
            info.gnssName = gnssName_;
            info.hasGpsCaps = hasGpsCaps_;
            info.gpsCaps = rawGpsCaps_;
            info.aidlCaps = rawAidlCaps_;
        }
        static_cast<void>(sendEncoded(mnl::encodeGpsInit()));
        static_cast<void>(sendEncoded(mnl::encodeRequestAidlCapability()));
    }
    if (outInfo != nullptr) {
        *outInfo = std::move(info);
    }
    return true;
}

void DirectMnlBackend::dispatchInitialSessionInfo(const std::shared_ptr<GnssEventListener>& listener,
                                                  const InitialSessionInfo& info) {
    dispatch(listener, [&](const GnssEventListener& cb) {
        if (cb.onSystemInfo) {
            cb.onSystemInfo(info.yearOfHw, info.gnssName);
        }
        if (info.hasGpsCaps && cb.onCapabilities) {
            cb.onCapabilities(info.gpsCaps, info.aidlCaps);
        }
    });
}

bool DirectMnlBackend::openSession(std::shared_ptr<GnssEventListener> listener) {
    InitialSessionInfo info{};
    if (!openSessionNoCallbacks(listener, &info)) {
        return false;
    }
    dispatchInitialSessionInfo(listener, info);
    return true;
}

bool DirectMnlBackend::closeSession() {
    bool ok = true;
    std::shared_ptr<GnssEventListener> wakeListener;
    {
        std::lock_guard cmdLock(cmdMutex_);
        bool wasOpen = false;
        bool wasLocation = false;
        bool wasMeas = false;
        bool wasNav = false;
        {
            std::unique_lock lock(stateMutex_);
            wasOpen = sessionOpen_;
            wasLocation = locationActive_;
            wasMeas = measActive_;
            wasNav = navActive_;
            sessionOpen_ = false;
            locationActive_ = false;
            svStatusEnabled_ = false;
            nmeaEnabled_ = false;
            dutyCyclePaused_ = false;
            reportIntervalSec_ = 1.0f;
            positionIntervalMs_ = 1000;
            fixDecimationCounter_ = 0;
            fixDecimationModulus_ = 1;
            measActive_ = false;
            navActive_ = false;
            ++sessionGen_;
            cachedPvt_.reset();
            cancelScheduleTimerLocked();
            if (wakelockHeld_) {
                wakeListener = std::move(gnssListener_);
                wakelockHeld_ = false;
            }
            gnssListener_.reset();
            measurementListener_.reset();
            navigationListener_.reset();
            agnssListener_.reset();
            agnssRilListener_.reset();
            visibilityListener_.reset();
            powerListener_.reset();
            niListener_.reset();
        }
        if (wasMeas) {
            ok = sendEncoded(mnl::encodeSetGpsMeasurement(false, false, false)) && ok;
        }
        if (wasNav) {
            ok = sendEncoded(mnl::encodeSetGpsNavigation(false)) && ok;
        }
        if (wasOpen) {
            if (wasLocation) {
                ok = sendEncoded(mnl::encodeGpsStop()) && ok;
            }
            ok = sendEncoded(mnl::encodeGpsCleanup()) && ok;
        }
    }
    if (wakeListener) {
        dispatch(wakeListener, [](const GnssEventListener& cb) {
            if (cb.onReleaseWakelock) {
                cb.onReleaseWakelock();
            }
        });
    }
    std::unique_lock lock(stateMutex_);
    waitForCallbacksDrainedLocked(lock);
    return ok;
}

bool DirectMnlBackend::startLocation() {
    std::lock_guard cmdLock(cmdMutex_);
    bool needSend = false;
    {
        std::lock_guard lock(stateMutex_);
        if (!started_ || !sessionOpen_) {
            return false;
        }
        if (!locationActive_) {
            locationActive_ = true;
            dutyCyclePaused_ = false;
            fixDecimationCounter_ = 0;
            ++sessionGen_;
            cancelScheduleTimerLocked();
            needSend = true;
        }
    }
    if (!needSend) {
        return true;
    }
    if (!sendEncoded(mnl::encodeGpsStart())) {
        std::lock_guard lock(stateMutex_);
        locationActive_ = false;
        ++sessionGen_;
        return false;
    }
    return true;
}

bool DirectMnlBackend::stopLocation() {
    std::lock_guard cmdLock(cmdMutex_);
    bool needSend = false;
    {
        std::lock_guard lock(stateMutex_);
        if (!started_ || !sessionOpen_) {
            return false;
        }
        cancelScheduleTimerLocked();
        reportIntervalSec_ = 1.0f;
        positionIntervalMs_ = 1000;
        fixDecimationCounter_ = 0;
        fixDecimationModulus_ = 1;
        ++sessionGen_;
        if (locationActive_) {
            locationActive_ = false;
            dutyCyclePaused_ = false;
            needSend = true;
        }
    }
    if (!needSend) {
        return true;
    }
    return sendEncoded(mnl::encodeGpsStop());
}

bool DirectMnlBackend::setSvStatusEnabled(bool enabled) {
    std::lock_guard lock(stateMutex_);
    if (!started_ || !sessionOpen_) {
        return false;
    }
    svStatusEnabled_ = enabled;
    return true;
}

bool DirectMnlBackend::setNmeaEnabled(bool enabled) {
    std::lock_guard lock(stateMutex_);
    if (!started_ || !sessionOpen_) {
        return false;
    }
    nmeaEnabled_ = enabled;
    return true;
}

bool DirectMnlBackend::injectTime(int64_t timeMs, int64_t referenceMs, int32_t uncertaintyMs) {
    {
        std::lock_guard lock(stateMutex_);
        if (!started_ || !sessionOpen_) {
            return false;
        }
    }
    return sendEncoded(mnl::encodeInjectTime(timeMs, referenceMs, uncertaintyMs));
}

bool DirectMnlBackend::injectLocation(double latitudeDegrees, double longitudeDegrees,
                                      float accuracyMeters) {
    {
        std::lock_guard lock(stateMutex_);
        if (!started_ || !sessionOpen_) {
            return false;
        }
    }
    return sendEncoded(mnl::encodeInjectLocation(latitudeDegrees, longitudeDegrees, accuracyMeters));
}

bool DirectMnlBackend::deleteAidingData(uint16_t flags) {
    {
        std::lock_guard lock(stateMutex_);
        if (!started_ || !sessionOpen_) {
            return false;
        }
    }
    return sendEncoded(mnl::encodeDeleteAidingData(flags));
}

bool DirectMnlBackend::setPositionMode(int32_t mode, int32_t recurrence, int32_t minIntervalMs,
                                       int32_t preferredAccuracyMeters, int32_t preferredTimeMs,
                                       bool lowPowerMode) {
    std::lock_guard cmdLock(cmdMutex_);
    bool shouldResumeFromDutyCycle = false;
    float newIntervalSec =
            minIntervalMs <= 1000 ? 1.0f : static_cast<float>(minIntervalMs) / 1000.0f;
    int32_t newModulus = 1;
    if (minIntervalMs > 1000) {
        newModulus = minIntervalMs / 1000 + (minIntervalMs % 1000 != 0 ? 1 : 0);
    }
    {
        std::lock_guard lock(stateMutex_);
        if (!started_ || !sessionOpen_) {
            return false;
        }
        float oldIntervalSec = reportIntervalSec_;
        cachedPositionMode_ = PositionModeState{mode,
                                                recurrence,
                                                minIntervalMs,
                                                preferredAccuracyMeters,
                                                preferredTimeMs,
                                                lowPowerMode};
        reportIntervalSec_ = newIntervalSec;
        positionIntervalMs_ = clampIntervalMs(minIntervalMs);
        fixDecimationCounter_ = 0;
        fixDecimationModulus_ = newModulus;
        if (locationActive_ && oldIntervalSec >= 10.0f && minIntervalMs < 10000) {
            cancelScheduleTimerLocked();
            ++sessionGen_;
            if (dutyCyclePaused_) {
                dutyCyclePaused_ = false;
                shouldResumeFromDutyCycle = true;
            }
        }
    }
    bool ok = sendEncoded(mnl::encodeSetPositionMode(
            mode, recurrence, minIntervalMs, preferredAccuracyMeters, preferredTimeMs, lowPowerMode));
    if (ok && shouldResumeFromDutyCycle) {
        ok = sendEncoded(mnl::encodeGpsStart());
    }
    return ok;
}

void DirectMnlBackend::setAGnssListener(std::shared_ptr<AGnssEventListener> listener) {
    std::unique_lock lock(stateMutex_);
    agnssListener_ = std::move(listener);
}

void DirectMnlBackend::clearAGnssListener() {
    std::unique_lock lock(stateMutex_);
    agnssListener_.reset();
    waitForCallbacksDrainedLocked(lock);
}

bool DirectMnlBackend::dataConnOpen(int64_t networkHandle, std::string_view apn,
                                    int32_t apnIpType) {
    return sendEncoded(mnl::encodeDataConnOpenWithApnIpType(networkHandle, apn, apnIpType));
}

bool DirectMnlBackend::dataConnClosed() { return sendEncoded(mnl::encodeDataConnClosed()); }

bool DirectMnlBackend::dataConnFailed() { return sendEncoded(mnl::encodeDataConnFailed()); }

bool DirectMnlBackend::setServer(int32_t type, std::string_view hostname, int32_t port) {
    {
        std::lock_guard lock(stateMutex_);
        cachedServer_ = ServerState{type, std::string(hostname), port};
    }
    return sendEncoded(mnl::encodeSetServer(type, hostname, port));
}

void DirectMnlBackend::setAGnssRilListener(std::shared_ptr<AGnssRilEventListener> listener) {
    std::unique_lock lock(stateMutex_);
    agnssRilListener_ = std::move(listener);
}

void DirectMnlBackend::clearAGnssRilListener() {
    std::unique_lock lock(stateMutex_);
    agnssRilListener_.reset();
    waitForCallbacksDrainedLocked(lock);
}

bool DirectMnlBackend::setRefLocation(int32_t type, int32_t mcc, int32_t mnc, int32_t lac,
                                      int32_t cid) {
    return sendEncoded(mnl::encodeSetRefLocation(type, mcc, mnc, lac, cid));
}

bool DirectMnlBackend::setSetId(int32_t type, std::string_view id) {
    return sendEncoded(mnl::encodeSetId(type, id));
}

bool DirectMnlBackend::updateNetworkState(int64_t networkHandle, bool isConnected,
                                          uint16_t capabilities, std::string_view apn) {
    return sendEncoded(mnl::encodeUpdateNetworkState(networkHandle, isConnected, capabilities, apn));
}

bool DirectMnlBackend::updateNetworkAvailability(int32_t available, std::string_view apn) {
    return sendEncoded(mnl::encodeUpdateNetworkAvailability(available, apn));
}

void DirectMnlBackend::setNiListener(std::shared_ptr<NiEventListener> listener) {
    std::unique_lock lock(stateMutex_);
    niListener_ = std::move(listener);
}

void DirectMnlBackend::clearNiListener() {
    std::unique_lock lock(stateMutex_);
    niListener_.reset();
    waitForCallbacksDrainedLocked(lock);
}

bool DirectMnlBackend::injectNiMessage(std::span<const uint8_t> message) {
    return sendEncoded(mnl::encodeNiMessage(message));
}

bool DirectMnlBackend::respondNi(int32_t notifId, int32_t userResponse) {
    return sendEncoded(mnl::encodeNiRespond(notifId, userResponse));
}

bool DirectMnlBackend::setMeasurementListener(std::shared_ptr<MeasurementEventListener> listener,
                                              bool enableFullTracking, bool enableCorrVecOutputs,
                                              int32_t intervalMs) {
    if (!listener) {
        return false;
    }
    {
        std::unique_lock lock(stateMutex_);
        if (!started_) {
            return false;
        }
        measurementListener_ = std::move(listener);
        measActive_ = true;
        measFullTracking_ = enableFullTracking;
        measCorrVec_ = enableCorrVecOutputs;
        measurementThrottle_ = MeasurementThrottle(intervalMs);
    }
    if (!sendEncoded(mnl::encodeSetGpsMeasurement(true, enableFullTracking, enableCorrVecOutputs))) {
        std::unique_lock lock(stateMutex_);
        measurementListener_.reset();
        measActive_ = false;
        measFullTracking_ = false;
        waitForCallbacksDrainedLocked(lock);
        return false;
    }
    if (enableFullTracking) {
        std::lock_guard cmdLock(cmdMutex_);
        bool shouldWake = false;
        {
            std::lock_guard lock(stateMutex_);
            if (started_ && sessionOpen_ && locationActive_ && dutyCyclePaused_) {
                cancelScheduleTimerLocked();
                ++sessionGen_;
                dutyCyclePaused_ = false;
                shouldWake = true;
            }
        }
        if (shouldWake) {
            static_cast<void>(sendEncoded(mnl::encodeGpsStart()));
        }
    }
    return true;
}

bool DirectMnlBackend::closeMeasurement() {
    bool wasActive = false;
    {
        std::unique_lock lock(stateMutex_);
        wasActive = measActive_;
        measActive_ = false;
        measFullTracking_ = false;
        measCorrVec_ = false;
        cachedPvt_.reset();
        measurementListener_.reset();
        waitForCallbacksDrainedLocked(lock);
    }
    if (!wasActive) {
        return true;
    }
    return sendEncoded(mnl::encodeSetGpsMeasurement(false, false, false));
}

bool DirectMnlBackend::setNavigationListener(std::shared_ptr<NavigationEventListener> listener) {
    if (!listener) {
        return false;
    }
    {
        std::unique_lock lock(stateMutex_);
        if (!started_) {
            return false;
        }
        navigationListener_ = std::move(listener);
        navActive_ = true;
    }
    if (!sendEncoded(mnl::encodeSetGpsNavigation(true))) {
        std::unique_lock lock(stateMutex_);
        navigationListener_.reset();
        navActive_ = false;
        waitForCallbacksDrainedLocked(lock);
        return false;
    }
    return true;
}

bool DirectMnlBackend::closeNavigation() {
    bool wasActive = false;
    {
        std::unique_lock lock(stateMutex_);
        wasActive = navActive_;
        navActive_ = false;
        navigationListener_.reset();
        waitForCallbacksDrainedLocked(lock);
    }
    if (!wasActive) {
        return true;
    }
    return sendEncoded(mnl::encodeSetGpsNavigation(false));
}

bool DirectMnlBackend::sendConfigUpdate(const std::string& key, const std::string& formattedLine) {
    {
        std::lock_guard lock(stateMutex_);
        cachedConfigs_[key] = formattedLine;
    }
    return sendEncoded(mnl::encodeUpdateGnssConfig(formattedLine));
}

bool DirectMnlBackend::setSuplVersion(int32_t version) {
    return sendConfigUpdate("SUPL_VER", "SUPL_VER=" + std::to_string(version) + "\n");
}

bool DirectMnlBackend::setSuplMode(int32_t mode) {
    return sendConfigUpdate("SUPL_MODE", "SUPL_MODE=" + std::to_string(mode) + "\n");
}

bool DirectMnlBackend::setLppProfile(int32_t profile) {
    return sendConfigUpdate("LPP_PROFILE", "LPP_PROFILE=" + std::to_string(profile) + "\n");
}

bool DirectMnlBackend::setGlonassPositioningProtocol(int32_t protocol) {
    return sendConfigUpdate(
            "A_GLONASS_POS_PROTOCOL_SELECT",
            "A_GLONASS_POS_PROTOCOL_SELECT=" + std::to_string(protocol) + "\n");
}

bool DirectMnlBackend::setEmergencySuplPdn(bool enable) {
    return sendConfigUpdate(
            "USE_EMERGENCY_PDN_FOR_EMERGENCY_SUPL",
            std::string("USE_EMERGENCY_PDN_FOR_EMERGENCY_SUPL=") + (enable ? "1\n" : "0\n"));
}

bool DirectMnlBackend::setEsExtensionSec(int32_t seconds) {
    return sendConfigUpdate("emergencyExtensionSeconds",
                            "emergencyExtensionSeconds=" + std::to_string(seconds) + "\n");
}

bool DirectMnlBackend::setBlocklist(std::span<const std::pair<uint8_t, int16_t>> sources) {
    auto masks = mnl::buildBlacklistMasks(sources);
    {
        std::lock_guard lock(stateMutex_);
        cachedBlacklist_ = masks;
    }
    return sendEncoded(mnl::encodeSetBlacklist(masks));
}

bool DirectMnlBackend::setMeasurementCorrections(
        const mnl::MnlMeasurementCorrections& corrections) {
    return sendEncoded(mnl::encodeSetCorrection(corrections));
}

void DirectMnlBackend::setVisibilityListener(std::shared_ptr<VisibilityEventListener> listener) {
    std::unique_lock lock(stateMutex_);
    visibilityListener_ = std::move(listener);
}

void DirectMnlBackend::clearVisibilityListener() {
    std::unique_lock lock(stateMutex_);
    visibilityListener_.reset();
    waitForCallbacksDrainedLocked(lock);
}

bool DirectMnlBackend::enableNfwLocationAccess(std::span<const std::string> proxyApps) {
    std::string joined = mnl::joinNfwProxyApps(proxyApps);
    {
        std::lock_guard lock(stateMutex_);
        cachedNfwApps_ = joined;
    }
    return sendEncoded(mnl::encodeSetNfwAccess(joined));
}

bool DirectMnlBackend::setPowerListener(std::shared_ptr<PowerEventListener> listener,
                                        std::optional<int32_t>* outCachedCaps) {
    if (outCachedCaps) {
        outCachedCaps->reset();
    }
    if (!listener) {
        return false;
    }
    std::optional<int32_t> cachedCaps;
    {
        std::unique_lock lock(stateMutex_);
        if (!started_) {
            return false;
        }
        powerListener_ = std::move(listener);
        cachedCaps = cachedPowerCapabilities_;
    }
    if (!sendEncoded(mnl::encodeRequestPowerCapability())) {
        return false;
    }
    if (outCachedCaps) {
        *outCachedCaps = cachedCaps;
    }
    return true;
}

void DirectMnlBackend::clearPowerListener() {
    std::unique_lock lock(stateMutex_);
    powerListener_.reset();
    waitForCallbacksDrainedLocked(lock);
}

bool DirectMnlBackend::requestPowerStats() {
    {
        std::lock_guard lock(stateMutex_);
        if (!started_ || !powerListener_) {
            return false;
        }
    }
    return sendEncoded(mnl::encodeRequestPowerStats());
}

DebugDataSnapshot DirectMnlBackend::getDebugSnapshot() const {
    DebugDataSnapshot snap;
    std::lock_guard lock(debugMutex_);
    snap.position = debugPos_;
    if (snap.position.valid && debugPosUpdatedAt_.has_value()) {
        auto elapsed = std::chrono::duration<float>(std::chrono::steady_clock::now() -
                                                    *debugPosUpdatedAt_);
        snap.position.ageSeconds = std::max(0.0f, elapsed.count());
    }
    snap.time.timeEstimateMs = currentUtcMs();
    snap.time.timeUncertaintyNs = debugTimeUncNs_ > 0.0f ? debugTimeUncNs_ : kDefaultTimeUncNs;
    snap.time.frequencyUncertaintyNsPerSec =
            debugFreqUncNsps_ > 0.0f ? debugFreqUncNsps_ : kDefaultFreqUncNsps;
    snap.satellites = debugSats_;
    return snap;
}

void DirectMnlBackend::handlePacket(std::span<const uint8_t> datagram) {
    auto decoded = mnl::decodeMnl2HalPacket(datagram);
    if (!decoded.has_value()) {
        malformedPackets_.fetch_add(1, std::memory_order_relaxed);
        return;
    }
    switch (decoded->opcode) {
        case mnl::Mnl2HalOpcode::MnldReboot:
            handleMnldReboot();
            break;
        case mnl::Mnl2HalOpcode::Location:
            handleLocation(std::get<mnl::MnlLocation>(decoded->payload));
            break;
        case mnl::Mnl2HalOpcode::GpsStatus:
            handleStatus(std::get<uint32_t>(decoded->payload));
            break;
        case mnl::Mnl2HalOpcode::GpsSv:
            handleSvStatus(std::get<mnl::MnlSvStatus>(decoded->payload));
            break;
        case mnl::Mnl2HalOpcode::Nmea:
            handleNmea(std::get<mnl::MnlNmea>(decoded->payload));
            break;
        case mnl::Mnl2HalOpcode::GpsCapabilities:
            handleCapabilities(std::get<uint32_t>(decoded->payload));
            break;
        case mnl::Mnl2HalOpcode::GnssMeasurements:
            handleMeasurements(std::move(std::get<mnl::MnlGnssData>(decoded->payload)));
            break;
        case mnl::Mnl2HalOpcode::GpsNavigation:
        case mnl::Mnl2HalOpcode::GnssNavigation:
            handleNavigation(std::get<mnl::MnlNavigationMessage>(decoded->payload));
            break;
        case mnl::Mnl2HalOpcode::RequestWakelock: {
            std::shared_ptr<GnssEventListener> cb;
            {
                std::lock_guard lock(stateMutex_);
                cb = gnssListener_;
                if (cb) {
                    wakelockHeld_ = true;
                }
            }
            dispatch(cb, [](const GnssEventListener& l) {
                if (l.onAcquireWakelock) {
                    l.onAcquireWakelock();
                }
            });
            break;
        }
        case mnl::Mnl2HalOpcode::ReleaseWakelock: {
            std::shared_ptr<GnssEventListener> cb;
            {
                std::lock_guard lock(stateMutex_);
                cb = gnssListener_;
                wakelockHeld_ = false;
            }
            dispatch(cb, [](const GnssEventListener& l) {
                if (l.onReleaseWakelock) {
                    l.onReleaseWakelock();
                }
            });
            break;
        }
        case mnl::Mnl2HalOpcode::RequestUtcTime: {
            std::shared_ptr<GnssEventListener> cb;
            {
                std::lock_guard lock(stateMutex_);
                cb = gnssListener_;
            }
            dispatch(cb, [](const GnssEventListener& l) {
                if (l.onRequestTime) {
                    l.onRequestTime();
                }
            });
            break;
        }
        case mnl::Mnl2HalOpcode::RequestDataConn: {
            const auto& req = std::get<mnl::MnlDataConnRequest>(decoded->payload);
            std::shared_ptr<AGnssEventListener> cb;
            {
                std::lock_guard lock(stateMutex_);
                cb = agnssListener_;
            }
            dispatch(cb, [&](const AGnssEventListener& l) {
                if (l.onDataConnRequest) {
                    l.onDataConnRequest(req.agpsType);
                }
            });
            break;
        }
        case mnl::Mnl2HalOpcode::ReleaseDataConn: {
            int32_t agpsType = std::get<int32_t>(decoded->payload);
            std::shared_ptr<AGnssEventListener> cb;
            {
                std::lock_guard lock(stateMutex_);
                cb = agnssListener_;
            }
            dispatch(cb, [&](const AGnssEventListener& l) {
                if (l.onDataConnRelease) {
                    l.onDataConnRelease(agpsType);
                }
            });
            break;
        }
        case mnl::Mnl2HalOpcode::RequestNiNotify: {
            const auto& ni = std::get<mnl::MnlNiNotification>(decoded->payload);
            std::shared_ptr<NiEventListener> cb;
            {
                std::lock_guard lock(stateMutex_);
                cb = niListener_;
            }
            dispatch(cb, [&](const NiEventListener& l) {
                if (l.onNiNotify) {
                    l.onNiNotify(ni);
                }
            });
            break;
        }
        case mnl::Mnl2HalOpcode::RequestSetId: {
            uint32_t flags = static_cast<uint32_t>(std::get<int32_t>(decoded->payload));
            std::shared_ptr<AGnssRilEventListener> cb;
            {
                std::lock_guard lock(stateMutex_);
                cb = agnssRilListener_;
            }
            dispatch(cb, [&](const AGnssRilEventListener& l) {
                if (l.onRequestSetId) {
                    l.onRequestSetId(flags);
                }
            });
            break;
        }
        case mnl::Mnl2HalOpcode::RequestRefLoc: {
            std::shared_ptr<AGnssRilEventListener> cb;
            {
                std::lock_guard lock(stateMutex_);
                cb = agnssRilListener_;
            }
            dispatch(cb, [](const AGnssRilEventListener& l) {
                if (l.onRequestRefLoc) {
                    l.onRequestRefLoc();
                }
            });
            break;
        }
        case mnl::Mnl2HalOpcode::UpdateGnssName:
            handleGnssName(std::get<mnl::MnlGnssName>(decoded->payload));
            break;
        case mnl::Mnl2HalOpcode::RequestNlp: {
            const auto& nlp = std::get<mnl::MnlNlpRequest>(decoded->payload);
            std::shared_ptr<GnssEventListener> cb;
            {
                std::lock_guard lock(stateMutex_);
                cb = gnssListener_;
            }
            dispatch(cb, [&](const GnssEventListener& l) {
                if (l.onRequestLocation) {
                    l.onRequestLocation(nlp.independentFromGnss, nlp.isUserEmergency);
                }
            });
            break;
        }
        case mnl::Mnl2HalOpcode::NfwAccessNotify: {
            const auto& nfw = std::get<mnl::MnlNfwNotification>(decoded->payload);
            std::shared_ptr<VisibilityEventListener> cb;
            {
                std::lock_guard lock(stateMutex_);
                cb = visibilityListener_;
            }
            dispatch(cb, [&](const VisibilityEventListener& l) {
                if (l.onNfwNotify) {
                    l.onNfwNotify(nfw);
                }
            });
            break;
        }
        case mnl::Mnl2HalOpcode::UpdateGnssPowerStats:
            handlePowerStats(std::get<mnl::MnlPowerStats>(decoded->payload));
            break;
        case mnl::Mnl2HalOpcode::UpdateGnssPowerCapability:
            handlePowerCapability(std::get<int32_t>(decoded->payload));
            break;
        case mnl::Mnl2HalOpcode::UpdateGnssAidlCapability:
            handleAidlCapabilities(std::get<int32_t>(decoded->payload));
            break;
        case mnl::Mnl2HalOpcode::UpdateGnssPvtCorrelation:
            handlePvtCorrelation(std::move(std::get<mnl::MnlPvtCorrelation>(decoded->payload)));
            break;
        case mnl::Mnl2HalOpcode::GpsMeasurements:
        case mnl::Mnl2HalOpcode::OutputVzwDebug:
        case mnl::Mnl2HalOpcode::AgpsLocation:
            break;
    }
}

void DirectMnlBackend::releaseWakelockIfHeld() {
    std::shared_ptr<GnssEventListener> cb;
    {
        std::lock_guard lock(stateMutex_);
        if (!wakelockHeld_) {
            return;
        }
        wakelockHeld_ = false;
        cb = gnssListener_;
    }
    dispatch(cb, [](const GnssEventListener& l) {
        if (l.onReleaseWakelock) {
            l.onReleaseWakelock();
        }
    });
}

void DirectMnlBackend::handleMnldReboot() {
    mnldReboots_.fetch_add(1, std::memory_order_relaxed);
    releaseWakelockIfHeld();
    std::lock_guard cmdLock(cmdMutex_);
    std::optional<std::string> nfwApps;
    std::optional<std::array<uint64_t, mnl::kMaxBlacklistConstellations>> blacklist;
    std::vector<std::string> configs;
    std::optional<ServerState> server;
    bool sessionOpen = false;
    std::optional<PositionModeState> posMode;
    bool restartLocation = false;
    bool measActive = false;
    bool measFull = false;
    bool measCorr = false;
    bool navActive = false;
    bool powerActive = false;
    {
        std::lock_guard lock(stateMutex_);
        if (!started_) {
            return;
        }
        nfwApps = cachedNfwApps_;
        blacklist = cachedBlacklist_;
        for (const auto& [k, v] : cachedConfigs_) {
            static_cast<void>(k);
            configs.push_back(v);
        }
        server = cachedServer_;
        sessionOpen = sessionOpen_;
        posMode = cachedPositionMode_;
        restartLocation = sessionOpen_ && locationActive_ && !dutyCyclePaused_;
        measActive = measActive_;
        measFull = measFullTracking_;
        measCorr = measCorrVec_;
        navActive = navActive_;
        powerActive = powerListener_ != nullptr;
        cachedPvt_.reset();
    }
    if (nfwApps.has_value()) {
        static_cast<void>(sendEncoded(mnl::encodeSetNfwAccess(*nfwApps)));
    }
    if (blacklist.has_value()) {
        static_cast<void>(sendEncoded(mnl::encodeSetBlacklist(*blacklist)));
    }
    for (const auto& cfg : configs) {
        static_cast<void>(sendEncoded(mnl::encodeUpdateGnssConfig(cfg)));
    }
    if (server.has_value()) {
        static_cast<void>(sendEncoded(mnl::encodeSetServer(server->type, server->hostname,
                                                           server->port)));
    }
    if (sessionOpen) {
        static_cast<void>(sendEncoded(mnl::encodeGpsInit()));
        static_cast<void>(sendEncoded(mnl::encodeRequestAidlCapability()));
        if (posMode.has_value()) {
            static_cast<void>(sendEncoded(mnl::encodeSetPositionMode(
                    posMode->mode, posMode->recurrence, posMode->minIntervalMs,
                    posMode->preferredAccuracyMeters, posMode->preferredTimeMs,
                    posMode->lowPowerMode)));
        }
        if (restartLocation) {
            static_cast<void>(sendEncoded(mnl::encodeGpsStart()));
        }
    }
    if (measActive) {
        static_cast<void>(sendEncoded(mnl::encodeSetGpsMeasurement(true, measFull, measCorr)));
    }
    if (navActive) {
        static_cast<void>(sendEncoded(mnl::encodeSetGpsNavigation(true)));
    }
    if (powerActive) {
        static_cast<void>(sendEncoded(mnl::encodeRequestPowerCapability()));
    }
}

void DirectMnlBackend::handleLocation(const mnl::MnlLocation& location) {
    {
        const sanitize::Location clean = sanitize::location(location);
        std::lock_guard dlock(debugMutex_);
        debugPos_.valid = clean.valid && (clean.flags & sanitize::kLocHasLatLong) != 0;
        debugPos_.latitudeDegrees = clean.latitudeDegrees;
        debugPos_.longitudeDegrees = clean.longitudeDegrees;
        debugPos_.altitudeMeters = clean.altitudeMeters;
        debugPos_.speedMetersPerSec = clean.speedMetersPerSec;
        debugPos_.bearingDegrees = clean.bearingDegrees;
        debugPos_.horizontalAccuracyMeters = clean.horizontalAccuracyMeters;
        debugPos_.verticalAccuracyMeters = clean.verticalAccuracyMeters;
        debugPos_.speedAccuracyMetersPerSecond = clean.speedAccuracyMetersPerSecond;
        debugPos_.bearingAccuracyDegrees = clean.bearingAccuracyDegrees;
        debugPos_.ageSeconds = 0.0f;
        debugPosUpdatedAt_ = std::chrono::steady_clock::now();
    }
    std::shared_ptr<GnssEventListener> cb;
    bool shouldDeliver = false;
    bool enterDutyCycleSleep = false;
    uint64_t expectedGen = 0;
    std::chrono::milliseconds sleepDelay{0};
    {
        std::lock_guard lock(stateMutex_);
        if (!sessionOpen_ || !locationActive_ || !gnssListener_) {
            return;
        }
        cb = gnssListener_;
        expectedGen = sessionGen_;
        if (reportIntervalSec_ >= 10.0f) {
            shouldDeliver = true;
            if (!dutyCyclePaused_ && !(measActive_ && measFullTracking_)) {
                enterDutyCycleSleep = true;
                double delayMs = static_cast<double>(reportIntervalSec_) * 1000.0 *
                                 options_.scheduleTimerScale;
                int64_t clampedMs =
                        std::max<int64_t>(1, static_cast<int64_t>(std::llround(delayMs)));
                sleepDelay = std::chrono::milliseconds(clampedMs);
            }
        } else if (fixDecimationModulus_ > 1) {
            int32_t modulus = std::max<int32_t>(1, fixDecimationModulus_);
            if (fixDecimationCounter_ == 0) {
                shouldDeliver = true;
            }
            fixDecimationCounter_ = (fixDecimationCounter_ + 1) % modulus;
        } else {
            shouldDeliver = true;
        }
    }
    if (shouldDeliver) {
        dispatch(cb, [&](const GnssEventListener& l) {
            if (l.onLocation) {
                l.onLocation(location);
            }
        });
    }
    if (enterDutyCycleSleep) {
        std::lock_guard cmdLock(cmdMutex_);
        bool shouldPause = false;
        uint64_t armedSessionGen = 0;
        {
            std::lock_guard lock(stateMutex_);
            if (started_ && sessionOpen_ && locationActive_ && !dutyCyclePaused_ &&
                !(measActive_ && measFullTracking_) &&
                sessionGen_ == expectedGen && reportIntervalSec_ >= 10.0f) {
                dutyCyclePaused_ = true;
                armedSessionGen = sessionGen_;
                shouldPause = true;
            }
        }
        if (shouldPause) {
            static_cast<void>(sendEncoded(mnl::encodeGpsStop()));
            std::lock_guard lock(stateMutex_);
            if (started_ && sessionOpen_ && locationActive_ && dutyCyclePaused_ &&
                sessionGen_ == armedSessionGen) {
                armScheduleTimerLocked(sleepDelay, armedSessionGen);
            }
        }
    }
}

void DirectMnlBackend::handleStatus(uint32_t status) {
    std::shared_ptr<GnssEventListener> cb;
    {
        std::lock_guard lock(stateMutex_);
        if (!sessionOpen_) {
            return;
        }
        cb = gnssListener_;
    }
    dispatch(cb, [&](const GnssEventListener& l) {
        if (l.onStatus) {
            l.onStatus(status);
        }
    });
}

void DirectMnlBackend::handleSvStatus(const mnl::MnlSvStatus& status) {
    {
        std::lock_guard dlock(debugMutex_);
        debugSats_.clear();
        debugSats_.reserve(status.svs.size());
        for (const auto& sv : status.svs) {
            DebugSatelliteSnapshot entry;
            entry.svid = sv.svid;
            entry.constellation = sv.constellation;
            entry.hasEphemeris = (sv.flags & kSvFlagHasEphemeris) != 0;
            entry.hasAlmanac = (sv.flags & kSvFlagHasAlmanac) != 0;
            debugSats_.push_back(entry);
        }
    }
    std::shared_ptr<GnssEventListener> cb;
    {
        std::lock_guard lock(stateMutex_);
        if (!sessionOpen_ || !svStatusEnabled_) {
            return;
        }
        cb = gnssListener_;
    }
    dispatch(cb, [&](const GnssEventListener& l) {
        if (l.onSvStatus) {
            l.onSvStatus(status);
        }
    });
}

void DirectMnlBackend::handleNmea(const mnl::MnlNmea& nmea) {
    std::string_view view = nmea.sentence;
    if (nmea.declaredLength > 0 && static_cast<size_t>(nmea.declaredLength) < view.size()) {
        view = view.substr(0, static_cast<size_t>(nmea.declaredLength));
    }
    if (!isValidNmeaSentence(view)) {
        return;
    }
    std::shared_ptr<GnssEventListener> cb;
    {
        std::lock_guard lock(stateMutex_);
        if (!sessionOpen_ || !nmeaEnabled_) {
            return;
        }
        cb = gnssListener_;
    }
    dispatch(cb, [&](const GnssEventListener& l) {
        if (l.onNmea) {
            l.onNmea(nmea.timestampMs, view);
        }
    });
}

void DirectMnlBackend::handleCapabilities(uint32_t rawCaps) {
    std::shared_ptr<GnssEventListener> cb;
    int32_t aidlCaps = 0;
    {
        std::lock_guard lock(stateMutex_);
        rawGpsCaps_ = rawCaps;
        hasGpsCaps_ = true;
        aidlCaps = rawAidlCaps_;
        if (!sessionOpen_) {
            return;
        }
        cb = gnssListener_;
    }
    dispatch(cb, [&](const GnssEventListener& l) {
        if (l.onCapabilities) {
            l.onCapabilities(rawCaps, aidlCaps);
        }
    });
}

void DirectMnlBackend::handleAidlCapabilities(int32_t aidlCaps) {
    std::shared_ptr<GnssEventListener> cb;
    uint32_t rawCaps = 0;
    bool emit = false;
    {
        std::lock_guard lock(stateMutex_);
        rawAidlCaps_ = aidlCaps;
        rawCaps = rawGpsCaps_;
        emit = sessionOpen_ && hasGpsCaps_;
        if (emit) {
            cb = gnssListener_;
        }
    }
    if (emit) {
        dispatch(cb, [&](const GnssEventListener& l) {
            if (l.onCapabilities) {
                l.onCapabilities(rawCaps, aidlCaps);
            }
        });
    }
}

void DirectMnlBackend::handleGnssName(const mnl::MnlGnssName& name) {
    std::string updated = name.name;
    if (name.declaredLength > 0 && static_cast<size_t>(name.declaredLength) < updated.size()) {
        updated.resize(static_cast<size_t>(name.declaredLength));
    }
    if (updated.empty()) {
        return;
    }
    std::shared_ptr<GnssEventListener> cb;
    {
        std::lock_guard lock(stateMutex_);
        gnssName_ = updated;
        if (!sessionOpen_) {
            return;
        }
        cb = gnssListener_;
    }
    dispatch(cb, [&](const GnssEventListener& l) {
        if (l.onSystemInfo) {
            l.onSystemInfo(options_.yearOfHw, updated);
        }
    });
}

void DirectMnlBackend::handlePvtCorrelation(mnl::MnlPvtCorrelation pvt) {
    std::lock_guard lock(stateMutex_);
    cachedPvt_ = std::move(pvt);
}

void DirectMnlBackend::handleMeasurements(mnl::MnlGnssData data) {
    for (auto& m : data.measurements) {
        if ((m.state & kStateTowDecoded) != 0) {
            m.state |= kStateTowKnown;
        }
        if ((m.state & kStateGloTodDecoded) != 0) {
            m.state |= kStateGloTodKnown;
        }
    }
    {
        std::lock_guard dlock(debugMutex_);
        if (std::isfinite(data.clock.timeUncertaintyNs) && data.clock.timeUncertaintyNs > 0.0) {
            debugTimeUncNs_ = static_cast<float>(data.clock.timeUncertaintyNs);
        }
        if (std::isfinite(data.clock.driftUncertaintyNsps) &&
            data.clock.driftUncertaintyNsps > 0.0) {
            debugFreqUncNsps_ = static_cast<float>(data.clock.driftUncertaintyNsps);
        }
    }
    std::shared_ptr<MeasurementEventListener> cb;
    std::optional<mnl::MnlPvtCorrelation> matchedPvt;
    int64_t nowNs = bootTimeNs();
    {
        std::lock_guard lock(stateMutex_);
        if (!measActive_ || !measurementListener_) {
            return;
        }
        if (!measurementThrottle_.shouldDispatch(nowNs, locationActive_, positionIntervalMs_)) {
            return;
        }
        cb = measurementListener_;
        if (cachedPvt_.has_value() && cachedPvt_->syncTimestamp == data.syncTimestamp &&
            !data.measurements.empty()) {
            matchedPvt = *cachedPvt_;
        }
    }
    dispatch(cb, [&](const MeasurementEventListener& l) {
        if (l.onMeasurement) {
            l.onMeasurement(data, matchedPvt.has_value() ? &(*matchedPvt) : nullptr);
        }
    });
}

void DirectMnlBackend::handleNavigation(const mnl::MnlNavigationMessage& nav) {
    std::shared_ptr<NavigationEventListener> cb;
    {
        std::lock_guard lock(stateMutex_);
        if (!navActive_ || !navigationListener_) {
            return;
        }
        cb = navigationListener_;
    }
    dispatch(cb, [&](const NavigationEventListener& l) {
        if (l.onNavigationMessage) {
            l.onNavigationMessage(nav);
        }
    });
}

void DirectMnlBackend::handlePowerCapability(int32_t capabilities) {
    int32_t masked = capabilities & kPowerCapabilityMask;
    std::shared_ptr<PowerEventListener> cb;
    {
        std::lock_guard lock(stateMutex_);
        cachedPowerCapabilities_ = masked;
        cb = powerListener_;
    }
    dispatch(cb, [&](const PowerEventListener& l) {
        if (l.onPowerCapabilities) {
            l.onPowerCapabilities(masked);
        }
    });
}

void DirectMnlBackend::handlePowerStats(const mnl::MnlPowerStats& stats) {
    std::shared_ptr<PowerEventListener> cb;
    {
        std::lock_guard lock(stateMutex_);
        cb = powerListener_;
    }
    dispatch(cb, [&](const PowerEventListener& l) {
        if (l.onPowerStats) {
            l.onPowerStats(stats);
        }
    });
}

}
