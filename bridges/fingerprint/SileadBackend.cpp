/*
 * SPDX-FileCopyrightText: 2026 The LineageOS Project
 * SPDX-License-Identifier: Apache-2.0
 */
#include "SileadBackend.h"

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <cstdio>
#include <cstring>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#include <utility>

namespace mindone {

namespace {
constexpr uint32_t kAuthMaxRetries = 2u;
constexpr uint32_t kMaxWaitIrqRetries = 8u;
constexpr uint32_t kMaxEsdResets = 3u;
constexpr uint32_t kDefaultEnrollSteps = 12u;
constexpr int kFingerUpTimeoutMs = 5000;
constexpr uint32_t kAuthTypeFingerprint = 2u;

bool hasNonZeroMac(const std::array<uint8_t, kSileadHatSize>& hat) {
    for (size_t i = 37; i < kSileadHatSize; ++i) {
        if (hat[i] != 0u) return true;
    }
    return false;
}
}

SileadBackend::SileadBackend(std::unique_ptr<ITkTeecTransport> transport,
                             std::unique_ptr<ISileadDevice> device,
                             std::string calDir)
    : transport_(std::move(transport)),
      device_(std::move(device)),
      ta_(*transport_),
      calDir_(std::move(calDir)) {}

SileadBackend::~SileadBackend() {
    shutdown();
}

uint64_t SileadBackend::readHostU64(const uint8_t* p) {
    uint64_t v = 0;
    std::memcpy(&v, p, sizeof(v));
    return v;
}

void SileadBackend::writeHostU64(uint8_t* p, uint64_t v) {
    std::memcpy(p, &v, sizeof(v));
}

void SileadBackend::writeBe32(uint8_t* p, uint32_t v) {
    p[0] = static_cast<uint8_t>((v >> 24) & 0xffu);
    p[1] = static_cast<uint8_t>((v >> 16) & 0xffu);
    p[2] = static_cast<uint8_t>((v >> 8) & 0xffu);
    p[3] = static_cast<uint8_t>(v & 0xffu);
}

void SileadBackend::writeBe64(uint8_t* p, uint64_t v) {
    for (int i = 0; i < 8; ++i) {
        p[i] = static_cast<uint8_t>((v >> (56 - i * 8)) & 0xffu);
    }
}

std::string SileadBackend::firmwareVersionString() const {
    char buf[64]{};
    std::snprintf(buf, sizeof(buf), "direct-ta-%x.%x", versions_.taVer, versions_.algoVer);
    return std::string(buf);
}

bool SileadBackend::initialize() {
    if (initialized_.load(std::memory_order_acquire)) {
        return true;
    }
    if (!transport_ || !device_) {
        return false;
    }

    std::unique_lock<std::mutex> taGuard(taLock_);
    if (!device_->open()) {
        return false;
    }
    device_->getVersion(devVersion_);
    if (!device_->getConfig(devConfig_)) {
        device_->close();
        return false;
    }
    bool scrOn = true;
    if (device_->getScreenStatus(scrOn)) {
        screenOn_.store(scrOn, std::memory_order_release);
    }
    device_->hwReset(0u);

    if (!ta_.openSession()) {
        device_->close();
        return false;
    }

    if (ta_.init(devConfig_, initInfo_) < 0) {
        ta_.closeSession();
        device_->close();
        return false;
    }

    if (ta_.init2(init2Info_) < 0) {
        init2Info_.feature = 0u;
        init2Info_.tplMaxSize = kSileadDefaultTplMaxSize;
    }
    featureFlags_.store(init2Info_.feature, std::memory_order_release);

    ta_.getVersions(versions_);

    uint32_t narrowMode = 0u;
    uint32_t narrowLen = sizeof(narrowMode);
    ta_.sendCmdWithBufGet(kSileadSubCmdNarrowMode, reinterpret_cast<uint8_t*>(&narrowMode),
                          narrowLen);

    if ((featureFlags_.load(std::memory_order_acquire) & kSileadFeatPostInit1005) != 0) {
        ta_.sendCmdWithBuf(kSileadSubCmdPostInit, nullptr, 0u);
        device_->hwReset(0u);
        ta_.modeDownload(kSileadModeNormal, 0u);
    }

    TaOtpInfo otp{};
    ta_.getOtp(otp);

    runNormalCalibration(taGuard);
    enterIdleState();

    {
        std::lock_guard<std::mutex> stGuard(stateLock_);
        state_ = WorkerState::kIdle;
        workerBusy_ = false;
        opGeneration_ = 0u;
    }
    initialized_.store(true, std::memory_order_release);
    worker_ = std::thread([this] { workerLoop(); });
    return true;
}

void SileadBackend::shutdown() {
    if (!initialized_.exchange(false, std::memory_order_acq_rel)) {
        return;
    }
    {
        std::lock_guard<std::mutex> stGuard(stateLock_);
        state_ = WorkerState::kExit;
        ++opGeneration_;
    }
    if (device_) {
        device_->signalCancel();
    }
    stateCv_.notify_all();
    if (worker_.joinable()) {
        worker_.join();
    }

    std::lock_guard<std::mutex> taGuard(taLock_);
    if (device_ && device_->isOpen()) {
        device_->disableIrq();
        device_->setWakeHold(false);
    }
    if (ta_.isOpen()) {
        const uint8_t zero = 0u;
        ta_.sendCmdWithBuf(kSileadSubCmdPwdnNotify, &zero, 1u);
        ta_.closeSession();
    }
    if (device_ && device_->isOpen()) {
        device_->close();
    }
    activeGroupLoaded_ = false;
    loadedStorePath_.clear();
}

void SileadBackend::setCallbacks(BackendCallbacks callbacks) {
    std::lock_guard<std::mutex> guard(stateLock_);
    callbacks_ = std::move(callbacks);
}

void SileadBackend::detachCallbacks() {
    setCallbacks({});
    cancelAndWaitIdle();
}

uint64_t SileadBackend::getEnrolledUserSecureId() {
    std::lock_guard<std::mutex> taGuard(taLock_);
    if (!isStoreNormal()) {
        return 0u;
    }
    return tplStore_.getPrimarySecId();
}

std::optional<size_t> SileadBackend::enrolledTemplateCount() {
    std::lock_guard<std::mutex> taGuard(taLock_);
    if (!isStoreNormal()) {
        return std::nullopt;
    }
    return tplStore_.countTemplates();
}

BackendCallbacks SileadBackend::copyCallbacks() const {
    std::lock_guard<std::mutex> guard(stateLock_);
    return callbacks_;
}

bool SileadBackend::isOpCanceled(uint64_t generation) const {
    std::lock_guard<std::mutex> guard(stateLock_);
    if (generation == 0u) {
        return state_ == WorkerState::kExit;
    }
    return state_ == WorkerState::kExit || state_ == WorkerState::kIdle ||
           opGeneration_ != generation;
}

bool SileadBackend::sleepInterruptible(uint64_t generation, int delayMs) {
    if (delayMs <= 0) {
        return !isOpCanceled(generation);
    }
    std::unique_lock<std::mutex> lock(stateLock_);
    auto canceled = [this, generation]() {
        if (generation == 0u) {
            return state_ == WorkerState::kExit;
        }
        return state_ == WorkerState::kExit || state_ == WorkerState::kIdle ||
               opGeneration_ != generation;
    };
    stateCv_.wait_for(lock, std::chrono::milliseconds(delayMs), canceled);
    return !canceled();
}

void SileadBackend::cancelAndWaitIdle() {
    {
        std::lock_guard<std::mutex> guard(stateLock_);
        if (state_ != WorkerState::kExit) {
            state_ = WorkerState::kIdle;
        }
        ++opGeneration_;
    }
    if (device_) {
        device_->signalCancel();
    }
    stateCv_.notify_all();

    if (std::this_thread::get_id() == worker_.get_id()) {
        return;
    }
    std::unique_lock<std::mutex> lock(stateLock_);
    stateCv_.wait(lock, [this] { return !workerBusy_ || state_ == WorkerState::kExit; });
}

void SileadBackend::enterIdleState() {
    if (device_ && device_->isOpen()) {
        device_->disableIrq();
        device_->setWakeHold(false);
    }
    if (ta_.isOpen()) {
        const uint8_t zero = 0u;
        ta_.sendCmdWithBuf(kSileadSubCmdPwdnNotify, &zero, 1u);
    }
}

void SileadBackend::updateCalibrationFlagsLocked(uint32_t flags, bool overwrite) {
    const uint32_t feat = featureFlags_.load(std::memory_order_acquire);
    if ((feat & kSileadFeatCalEnable) == 0 || (feat & kSileadFeatCal2Enable) == 0) {
        return;
    }
    if (overwrite) {
        calUpdateFlags_ = flags;
    } else {
        calUpdateFlags_ |= flags;
    }
    if ((calUpdateFlags_ & 7u) == 7u) {
        calUpdateFlags_ = 0u;
        saveCalibrationConfig();
    }
}

void SileadBackend::runNormalCalibration(std::unique_lock<std::mutex>& taGuard) {
    const uint32_t feat = featureFlags_.load(std::memory_order_acquire);
    const bool calEnable = (feat & kSileadFeatCalEnable) != 0;
    const bool cal2Enable = (feat & kSileadFeatCal2Enable) != 0;
    if (!calEnable && !cal2Enable) return;

    if (calEnable) {
        device_->hwReset(0u);
        ta_.modeDownload(kSileadModeNormal, 0u);

        std::vector<uint8_t> calBuf;
        const std::string cfgPath = calDir_.empty()
                                            ? "fpconfig.dat"
                                            : (calDir_.back() == '/' ? calDir_ + "fpconfig.dat"
                                                                     : calDir_ + "/fpconfig.dat");
        FILE* fp = std::fopen(cfgPath.c_str(), "rb");
        if (fp != nullptr) {
            std::fseek(fp, 0, SEEK_END);
            const long sz = std::ftell(fp);
            std::fseek(fp, 0, SEEK_SET);
            if (sz > 0 && sz <= static_cast<long>(kSileadTaMaxBufSize)) {
                calBuf.resize(static_cast<size_t>(sz));
                const size_t n = std::fread(calBuf.data(), 1, calBuf.size(), fp);
                if (n != calBuf.size()) calBuf.clear();
            }
            std::fclose(fp);
        }

        const int32_t rc = ta_.calibrate(calBuf.empty() ? nullptr : &calBuf);
        if (rc == kSlErrConfigInvalid) {
            updateCalibrationFlagsLocked(1u, true);
            if ((feat & kSileadFeatCalWaitFingerUp) != 0) {
                device_->resetCancel();
                taGuard.unlock();
                waitFingerUp(0u, kFingerUpTimeoutMs);
                taGuard.lock();
            }
        }
    }

    if (cal2Enable) {
        device_->hwReset(0u);
        ta_.modeDownload(kSileadModeNormal, 0u);
        ta_.calibrate2();
    }

    device_->hwReset(0u);
    ta_.modeDownload(kSileadModeNormal, 0u);
}

void SileadBackend::saveCalibrationConfig() {
    const uint32_t feat = featureFlags_.load(std::memory_order_acquire);
    if ((feat & kSileadFeatCalEnable) == 0 || (feat & kSileadFeatCal2Enable) == 0) {
        return;
    }
    std::vector<uint8_t> cfg;
    if (ta_.getConfig(cfg, 16384u) < 0 || cfg.size() < 5u) {
        return;
    }
    if (!calDir_.empty() && !SileadTplStore::ensureDirectory(calDir_)) {
        return;
    }
    const std::string cfgPath = calDir_.empty()
                                        ? "fpconfig.dat"
                                        : (calDir_.back() == '/' ? calDir_ + "fpconfig.dat"
                                                                 : calDir_ + "/fpconfig.dat");
    SileadTplStore::writeFileAtomic(cfgPath, cfg.data(), cfg.size());
}

void SileadBackend::syncTaTemplatesToRee() {
    if (tplSynced_) return;
    const uint32_t maxTpl =
            init2Info_.tplMaxSize > 0 ? init2Info_.tplMaxSize : kSileadDefaultTplMaxSize;
    if (maxTpl + sizeof(TaSyncTplHeader) > kSileadTaMaxBufSize) {
        tplSynced_ = true;
        return;
    }

    bool syncFailed = false;
    std::vector<uint8_t> buf(sizeof(TaSyncTplHeader) + maxTpl, 0u);
    for (int iter = 0; iter < 10; ++iter) {
        std::fill(buf.begin(), buf.end(), 0u);
        TaSyncTplHeader hdr{};
        hdr.headerOffset = 24u;
        hdr.maxTplSize = maxTpl;
        hdr.payloadPtr = reinterpret_cast<uint64_t>(buf.data() + sizeof(TaSyncTplHeader));
        std::memcpy(buf.data(), &hdr, sizeof(hdr));

        uint32_t lenInOut = static_cast<uint32_t>(buf.size());
        auto* statusPtr =
                reinterpret_cast<uint32_t*>(buf.data() + offsetof(TaSyncTplHeader, status));
        const int32_t rc = ta_.sendCmdWithBufGet(kSileadSubCmdSyncTplPull, buf.data(),
                                                 lenInOut, statusPtr);
        if (rc < 0) break;

        TaSyncTplHeader outHdr{};
        std::memcpy(&outHdr, buf.data(), sizeof(outHdr));
        if (outHdr.tplSize == 0 || outHdr.tplSize > maxTpl || outHdr.fid == 0) {
            break;
        }
        const uint64_t secId =
                (static_cast<uint64_t>(outHdr.sidHi) << 32) | static_cast<uint64_t>(outHdr.sidLo);
        uint32_t fid = outHdr.fid;
        if (tplStore_.saveTemplate(buf.data() + sizeof(TaSyncTplHeader), outHdr.tplSize, secId,
                                   fid) < 0) {
            syncFailed = true;
            break;
        }

        uint32_t ackLen = (lenInOut == 0u || lenInOut > buf.size())
                                  ? static_cast<uint32_t>(buf.size())
                                  : lenInOut;
        const int32_t ackRc = ta_.sendCmdWithBufGet(kSileadSubCmdSyncTplAck, buf.data(),
                                                    ackLen, statusPtr);
        if (ackRc < 0 || outHdr.reserveNum < 2u) {
            break;
        }
    }
    if (!syncFailed) {
        tplSynced_ = true;
    }
}

void SileadBackend::migrateReeTemplatesToTa(const std::string& storePath) {
    if (tplSynced_) return;
    const std::string indexPath =
            storePath.back() == '/' ? storePath + "silead.tpl" : storePath + "/silead.tpl";
    if (::access(indexPath.c_str(), F_OK) != 0) {
        tplSynced_ = true;
        return;
    }

    const uint32_t maxTpl =
            init2Info_.tplMaxSize > 0 ? init2Info_.tplMaxSize : kSileadDefaultTplMaxSize;
    tplStore_.setPath(storePath);
    const std::vector<uint32_t> ids = tplStore_.getIdList(true);
    for (uint32_t fid : ids) {
        std::vector<uint8_t> payload;
        if (tplStore_.loadTemplate(fid, payload, maxTpl) > 0 && payload.size() <= maxTpl) {
            const uint64_t secId = tplStore_.getSecId(fid);
            std::vector<uint8_t> framed(sizeof(uint64_t) + payload.size(), 0u);
            writeHostU64(framed.data(), secId);
            std::memcpy(framed.data() + sizeof(uint64_t), payload.data(), payload.size());
            ta_.loadTemplate(fid, framed.data(), static_cast<uint32_t>(framed.size()));
            tplStore_.removeTemplate(fid);
        }
    }
    const uint8_t doneMarker[2] = {0xffu, 0xffu};
    ta_.loadTemplate(0u, doneMarker, sizeof(doneMarker));
    tplStore_.removeAll();
    tplSynced_ = true;
}

uint64_t SileadBackend::refreshAuthIdLocked() {
    uint64_t raw = 0u;
    ta_.loadAuthId(raw);
    if (isStoreNormal()) {
        raw = tplStore_.loadDbId();
    }
    cachedAuthId_ = SileadTplStore::bswap64(raw);
    return cachedAuthId_;
}

int32_t SileadBackend::setActiveGroup(uint32_t gid, const std::string& storePath) {
    if (!initialized_.load(std::memory_order_acquire) || storePath.empty()) {
        return kSlErrBadParams;
    }
    cancelAndWaitIdle();

    std::lock_guard<std::mutex> taGuard(taLock_);
    if (activeGroupLoaded_ && loadedGid_ == gid && loadedStorePath_ == storePath) {
        return kSlSuccess;
    }
    activeGroupLoaded_ = false;
    storePath_ = storePath;

    const int32_t gidRc = ta_.setGid(gid);
    if (gidRc < 0) return gidRc;

    const int32_t dbRc = ta_.loadUserDb(storePath);
    if (dbRc < 0) return dbRc;

    if (isStoreNormal()) {
        tplStore_.setPath(storePath);
        syncTaTemplatesToRee();
        const uint32_t maxTpl =
                init2Info_.tplMaxSize > 0 ? init2Info_.tplMaxSize : kSileadDefaultTplMaxSize;
        const std::vector<uint32_t> ids = tplStore_.getIdList(true);
        for (uint32_t fid : ids) {
            std::vector<uint8_t> tpl;
            const int32_t loadedLen = tplStore_.loadTemplate(fid, tpl, maxTpl);
            if (loadedLen > 0 && static_cast<uint32_t>(loadedLen) <= maxTpl) {
                const int32_t rc =
                        ta_.loadTemplate(fid, tpl.data(), static_cast<uint32_t>(loadedLen));
                if (rc == kSlErrTemplateInvalid) {
                    tplStore_.incFailCount(fid);
                }
            }
        }
    } else {
        migrateReeTemplatesToTa(storePath);
    }

    refreshAuthIdLocked();
    loadedGid_ = gid;
    loadedStorePath_ = storePath;
    activeGroupLoaded_ = true;
    return kSlSuccess;
}

uint64_t SileadBackend::preEnroll() {
    if (!initialized_.load(std::memory_order_acquire)) return 0u;
    std::lock_guard<std::mutex> taGuard(taLock_);
    uint64_t challenge = 0u;
    if (ta_.loadEnrollChallenge(challenge) < 0) return 0u;
    return challenge;
}

int32_t SileadBackend::postEnroll() {
    if (!initialized_.load(std::memory_order_acquire)) return kSlErrDevOpen;
    std::lock_guard<std::mutex> taGuard(taLock_);
    return ta_.setEnrollChallenge();
}

uint64_t SileadBackend::getAuthenticatorId() {
    if (!initialized_.load(std::memory_order_acquire)) return 0u;
    std::lock_guard<std::mutex> taGuard(taLock_);
    return refreshAuthIdLocked();
}

uint64_t SileadBackend::invalidateAuthenticatorId() {
    if (!initialized_.load(std::memory_order_acquire)) return 0u;
    std::lock_guard<std::mutex> taGuard(taLock_);
    if (isStoreNormal()) {
        const uint64_t newDbId = tplStore_.rotateDbId();
        if (newDbId != 0u) {
            cachedAuthId_ = SileadTplStore::bswap64(newDbId);
            return cachedAuthId_;
        }
    }
    return refreshAuthIdLocked();
}

int32_t SileadBackend::enroll(const std::array<uint8_t, kSileadHatSize>& hatBytes, uint32_t gid,
                              uint32_t timeoutSec) {
    if (!initialized_.load(std::memory_order_acquire)) {
        emitError(kHalErrorHwUnavailable, 0);
        return kSlErrDevOpen;
    }
    cancelAndWaitIdle();

    uint64_t secId = readHostU64(hatBytes.data() + 9);
    int32_t verifyRc = kSlSuccess;
    {
        std::lock_guard<std::mutex> taGuard(taLock_);
        verifyRc = ta_.verifyEnrollChallenge(hatBytes);
    }
    if (verifyRc < 0) {
        emitError(kHalErrorUnableToProcess, 0);
        return verifyRc;
    }

    bool exited = false;
    {
        std::lock_guard<std::mutex> stGuard(stateLock_);
        if (state_ == WorkerState::kExit) {
            exited = true;
        } else {
            ++opGeneration_;
            activeGid_ = gid;
            enrollSecId_ = secId;
            enrollTimeoutSec_ = timeoutSec > 0 ? timeoutSec : 60u;
            state_ = WorkerState::kEnroll;
            device_->resetCancel();
        }
    }
    if (exited) {
        emitError(kHalErrorHwUnavailable, 0);
        return kSlErrCanceled;
    }
    stateCv_.notify_all();
    return kSlSuccess;
}

int32_t SileadBackend::authenticate(uint64_t operationId, uint32_t gid) {
    if (!initialized_.load(std::memory_order_acquire)) {
        emitError(kHalErrorHwUnavailable, 0);
        return kSlErrDevOpen;
    }
    cancelAndWaitIdle();

    bool exited = false;
    {
        std::lock_guard<std::mutex> stGuard(stateLock_);
        if (state_ == WorkerState::kExit) {
            exited = true;
        } else {
            ++opGeneration_;
            activeOpId_ = operationId;
            activeGid_ = gid;
            state_ = WorkerState::kAuth;
            device_->resetCancel();
        }
    }
    if (exited) {
        emitError(kHalErrorHwUnavailable, 0);
        return kSlErrCanceled;
    }
    stateCv_.notify_all();
    return kSlSuccess;
}

int32_t SileadBackend::cancel() {
    bool hadActive = false;
    {
        std::lock_guard<std::mutex> guard(stateLock_);
        if (state_ == WorkerState::kEnroll || state_ == WorkerState::kAuth) {
            hadActive = true;
            state_ = WorkerState::kIdle;
            ++opGeneration_;
        }
    }
    if (device_) {
        device_->signalCancel();
    }
    stateCv_.notify_all();
    if (!hadActive) {
        emitError(kHalErrorCanceled, 0);
    }
    return kSlSuccess;
}

int32_t SileadBackend::enumerate() {
    if (!initialized_.load(std::memory_order_acquire)) {
        emitEnumerated({});
        return kSlErrDevOpen;
    }
    cancelAndWaitIdle();

    std::vector<uint32_t> ids;
    {
        std::lock_guard<std::mutex> taGuard(taLock_);
        const int32_t rc = ta_.getFingerprints(ids, static_cast<uint32_t>(kSileadMaxTplSlots));
        if (rc < 0 && isStoreNormal()) {
            ids = tplStore_.getIdList(false);
        }
    }
    emitEnumerated(ids);
    return kSlSuccess;
}

int32_t SileadBackend::remove(uint32_t fid) {
    return removeBatch({fid});
}

int32_t SileadBackend::removeBatch(const std::vector<uint32_t>& fids) {
    if (!initialized_.load(std::memory_order_acquire)) {
        emitRemoved({});
        return kSlErrDevOpen;
    }
    cancelAndWaitIdle();

    std::vector<uint32_t> removed;
    {
        std::lock_guard<std::mutex> taGuard(taLock_);
        for (uint32_t requested : fids) {
            std::vector<uint32_t> targets;
            if (requested == 0u) {
                ta_.getFingerprints(targets, static_cast<uint32_t>(kSileadMaxTplSlots));
                if (targets.empty() && isStoreNormal()) {
                    targets = tplStore_.getIdList(false);
                }
            } else {
                targets.push_back(requested);
            }
            for (uint32_t target : targets) {
                int32_t rc = kSlSuccess;
                if (isStoreNormal()) {
                    rc = tplStore_.removeTemplate(target);
                }
                if (rc >= 0) {
                    rc = ta_.fpRemove(target);
                }
                if (rc >= 0) {
                    removed.push_back(target);
                }
            }
        }
        refreshAuthIdLocked();
    }
    emitRemoved(removed);
    return kSlSuccess;
}

void SileadBackend::emitAcquired(int32_t info, int32_t vendorCode) {
    auto cb = copyCallbacks();
    if (cb.onAcquired) cb.onAcquired(info, vendorCode);
}

void SileadBackend::emitEnrollProgress(uint32_t fid, uint32_t remaining) {
    auto cb = copyCallbacks();
    if (cb.onEnrollProgress) cb.onEnrollProgress(fid, remaining);
}

void SileadBackend::emitAuthenticated(uint32_t fid,
                                      const std::array<uint8_t, kSileadHatSize>& hatBytes) {
    auto cb = copyCallbacks();
    if (cb.onAuthenticated) cb.onAuthenticated(fid, hatBytes);
}

void SileadBackend::emitError(int32_t errorCode, int32_t vendorCode) {
    auto cb = copyCallbacks();
    if (cb.onError) cb.onError(errorCode, vendorCode);
}

void SileadBackend::emitEnumerated(const std::vector<uint32_t>& ids) {
    auto cb = copyCallbacks();
    if (cb.onEnumerated) cb.onEnumerated(ids);
}

void SileadBackend::emitRemoved(const std::vector<uint32_t>& ids) {
    auto cb = copyCallbacks();
    if (cb.onRemoved) cb.onRemoved(ids);
}

void SileadBackend::mapEnrollErrorToAcquired(int32_t rc, int32_t& outInfo, int32_t& outVendor) {
    outVendor = 0;
    switch (rc) {
        case kSlErrEnrollDuplicate:
            outInfo = kHalAcquiredVendor;
            outVendor = kHalVendorEnrollDuplicate;
            break;
        case kSlErrMoveTooFast:
        case kSlErrDetectNoFinger:
            outInfo = kHalAcquiredTooFast;
            break;
        case kSlErrSameArea:
            outInfo = kHalAcquiredVendor;
            outVendor = kHalVendorSameArea;
            break;
        case kSlErrCoverAreaFailed:
        case kSlErrQualityCoverAreaFailed:
            outInfo = kHalAcquiredPartial;
            break;
        case kSlErrFakeFinger:
            outInfo = kHalAcquiredVendor;
            outVendor = kHalVendorFakeFinger;
            break;
        case kSlErrQualityFailed:
        case kSlErrGainImproveTimeout:
        case kSlErrSpiTimeout:
            outInfo = kHalAcquiredImagerDirty;
            break;
        default:
            outInfo = kHalAcquiredInsufficient;
            break;
    }
}

void SileadBackend::mapAuthErrorToAcquired(int32_t rc, int32_t& outInfo, int32_t& outVendor) {
    outVendor = 0;
    switch (rc) {
        case kSlErrMoveTooFast:
        case kSlErrDetectNoFinger:
            outInfo = kHalAcquiredTooFast;
            break;
        case kSlErrCoverAreaFailed:
        case kSlErrQualityCoverAreaFailed:
            outInfo = kHalAcquiredPartial;
            break;
        case kSlErrQualityFailed:
        case kSlErrGainImproveTimeout:
        case kSlErrSpiTimeout:
            outInfo = kHalAcquiredImagerDirty;
            break;
        case kSlErrFakeFinger:
            outInfo = kHalAcquiredVendor;
            outVendor = kHalVendorFakeFinger;
            break;
        default:
            outInfo = kHalAcquiredInsufficient;
            break;
    }
}

int32_t SileadBackend::waitFingerStatusIrq(uint64_t generation, uint8_t mode, int timeoutMs,
                                           bool* outTimedOut) {
    if (outTimedOut != nullptr) *outTimedOut = false;

    const auto start = std::chrono::steady_clock::now();
    auto sleepForRetry = [&]() -> int32_t {
        int sleepMs = retryDelayMs_.load(std::memory_order_acquire);
        if (timeoutMs >= 0) {
            const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
                                         std::chrono::steady_clock::now() - start)
                                         .count();
            if (elapsed >= timeoutMs) {
                if (outTimedOut != nullptr) *outTimedOut = true;
                return kSlErrSpiTimeout;
            }
            sleepMs = std::min(sleepMs, static_cast<int>(timeoutMs - elapsed));
        }
        if (!sleepInterruptible(generation, sleepMs)) {
            return kSlErrCanceled;
        }
        if (timeoutMs >= 0) {
            const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
                                         std::chrono::steady_clock::now() - start)
                                         .count();
            if (elapsed >= timeoutMs) {
                if (outTimedOut != nullptr) *outTimedOut = true;
                return kSlErrSpiTimeout;
            }
        }
        return kSlSuccess;
    };

    const uint32_t calBit = (mode == kSileadModeWaitDown || mode == kSileadModeNav) ? 4u : 2u;
    uint32_t esdResets = 0u;
    uint32_t attempt = 0u;
    while (attempt < kMaxWaitIrqRetries) {
        if (isOpCanceled(generation)) return kSlErrCanceled;

        const uint8_t charging = device_->isCharging() ? 1u : 0u;
        bool intInvalid = false;
        {
            std::lock_guard<std::mutex> taGuard(taLock_);
            if ((featureFlags_.load(std::memory_order_acquire) & kSileadFeatPwdnBeforeWait) != 0) {
                const uint8_t zero = 0u;
                ta_.sendCmdWithBuf(kSileadSubCmdPwdnNotify, &zero, 1u);
            } else {
                device_->hwReset(0u);
                ta_.modeDownload(kSileadModeNormal, 0u);
                device_->clearIrq();
                const int32_t mdRc = ta_.modeDownload(mode, charging);
                if (mdRc == kSlErrIntInvalid) {
                    intInvalid = true;
                } else if (mdRc < 0) {
                    return mdRc;
                }
            }
            if (!intInvalid) {
                device_->setWakeHold(false);
                device_->enableIrq();
            }
        }
        if (intInvalid) {
            ++attempt;
            if (attempt >= kMaxWaitIrqRetries) {
                return kSlErrIntInvalid;
            }
            const int32_t sleepRc = sleepForRetry();
            if (sleepRc < 0) return sleepRc;
            continue;
        }

        bool retryForEsd = false;
        while (true) {
            if (isOpCanceled(generation)) {
                std::lock_guard<std::mutex> taGuard(taLock_);
                device_->disableIrq();
                return kSlErrCanceled;
            }
            int remainingMs = timeoutMs;
            if (timeoutMs >= 0) {
                const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
                                             std::chrono::steady_clock::now() - start)
                                             .count();
                if (elapsed >= timeoutMs) {
                    std::lock_guard<std::mutex> taGuard(taLock_);
                    device_->disableIrq();
                    if (outTimedOut != nullptr) *outTimedOut = true;
                    return kSlErrSpiTimeout;
                }
                remainingMs = static_cast<int>(timeoutMs - elapsed);
            }

            uint8_t ev = 0u;
            const DeviceWaitResult wr = device_->waitEvent(remainingMs, ev);
            if (wr == DeviceWaitResult::kCanceled || isOpCanceled(generation)) {
                std::lock_guard<std::mutex> taGuard(taLock_);
                device_->disableIrq();
                return kSlErrCanceled;
            }
            if (wr == DeviceWaitResult::kTimeout) {
                std::lock_guard<std::mutex> taGuard(taLock_);
                device_->disableIrq();
                if (outTimedOut != nullptr) *outTimedOut = true;
                return kSlErrSpiTimeout;
            }
            if (wr == DeviceWaitResult::kError) {
                std::lock_guard<std::mutex> taGuard(taLock_);
                device_->disableIrq();
                return kSlErrDevIoctl;
            }

            if (ev == kSilfpEventScreenOff) {
                screenOn_.store(false, std::memory_order_release);
                std::lock_guard<std::mutex> taGuard(taLock_);
                device_->setWakeHold(false);
                continue;
            }
            if (ev == kSilfpEventScreenOn) {
                screenOn_.store(true, std::memory_order_release);
                continue;
            }
            if (ev == kSilfpEventIrq) {
                int32_t esdRc = kSlSuccess;
                {
                    std::lock_guard<std::mutex> taGuard(taLock_);
                    device_->disableIrq();
                    if ((featureFlags_.load(std::memory_order_acquire) &
                         kSileadFeatReinitAfterIrq) != 0) {
                        if (mode == kSileadModeWaitDown || mode == kSileadModeNav) {
                            device_->hwReset(0u);
                            ta_.modeDownload(kSileadModeNormal, 0u);
                        }
                        updateCalibrationFlagsLocked(calBit, false);
                        return kSlSuccess;
                    }
                    esdRc = ta_.checkEsd();
                    if (esdRc == kSlErrFakeFinger) {
                        device_->enableIrq();
                        continue;
                    }
                    if (esdRc >= 0) {
                        updateCalibrationFlagsLocked(calBit, false);
                        return kSlSuccess;
                    }
                }
                if (esdRc == kSlErrDetectedEsd) {
                    retryForEsd = true;
                    break;
                }
                return esdRc;
            }
        }

        if (retryForEsd) {
            if (esdResets < kMaxEsdResets) {
                ++esdResets;
                attempt = 0u;
            } else {
                ++attempt;
                if (attempt >= kMaxWaitIrqRetries) {
                    return kSlErrDetectedEsd;
                }
            }
            const int32_t sleepRc = sleepForRetry();
            if (sleepRc < 0) return sleepRc;
        }
    }
    return kSlErrIntInvalid;
}

int32_t SileadBackend::waitFingerStatusPoll(uint64_t generation, bool expectDown, int timeoutMs,
                                            bool* outTimedOut) {
    if (outTimedOut != nullptr) *outTimedOut = false;
    const auto start = std::chrono::steady_clock::now();

    {
        std::lock_guard<std::mutex> taGuard(taLock_);
        device_->hwReset(0u);
        ta_.modeDownload(kSileadModeNormal, 0u);
    }

    while (!isOpCanceled(generation)) {
        if (timeoutMs >= 0) {
            const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
                                         std::chrono::steady_clock::now() - start)
                                         .count();
            if (elapsed >= timeoutMs) {
                if (outTimedOut != nullptr) *outTimedOut = true;
                return kSlErrSpiTimeout;
            }
        }

        TaFingerStatus fs{};
        int32_t rc = kSlSuccess;
        {
            std::lock_guard<std::mutex> taGuard(taLock_);
            rc = ta_.getFingerStatus(fs);
            if (rc == kSlErrDetectedEsd) {
                device_->hwReset(0u);
                ta_.modeDownload(kSileadModeNormal, 0u);
                continue;
            }
            if (rc < 0) return rc;
            if ((fs.flags & (1u << 30)) != 0) {
                const uint32_t updated =
                        featureFlags_.fetch_and(~kSileadFeatPollFingerStatus,
                                                std::memory_order_acq_rel) &
                        ~kSileadFeatPollFingerStatus;
                init2Info_.feature = updated;
            }
            if ((fs.flags & (1u << 31)) != 0) {
                updateCalibrationFlagsLocked(1u, true);
            }
            const bool isDown = (fs.status != 0u);
            if (isDown == expectDown) {
                updateCalibrationFlagsLocked(expectDown ? 4u : 2u, false);
                return kSlSuccess;
            }
        }
        uint8_t ev = 0u;
        const DeviceWaitResult wr = device_->waitEvent(10, ev);
        if (wr == DeviceWaitResult::kCanceled) return kSlErrCanceled;
    }
    return kSlErrCanceled;
}

int32_t SileadBackend::waitFingerDown(uint64_t generation, int timeoutMs, bool* outTimedOut) {
    if ((featureFlags_.load(std::memory_order_acquire) & kSileadFeatPollFingerStatus) != 0) {
        return waitFingerStatusPoll(generation, true, timeoutMs, outTimedOut);
    }
    return waitFingerStatusIrq(generation, kSileadModeWaitDown, timeoutMs, outTimedOut);
}

int32_t SileadBackend::waitFingerUp(uint64_t generation, int timeoutMs) {
    if ((featureFlags_.load(std::memory_order_acquire) & kSileadFeatPollFingerStatus) != 0) {
        return waitFingerStatusPoll(generation, false, timeoutMs, nullptr);
    }
    return waitFingerStatusIrq(generation, kSileadModeWaitUp, timeoutMs, nullptr);
}

void SileadBackend::workerLoop() {
    std::unique_lock<std::mutex> lock(stateLock_);
    while (state_ != WorkerState::kExit) {
        stateCv_.wait(lock, [this] { return state_ != WorkerState::kIdle; });
        if (state_ == WorkerState::kExit) break;

        const WorkerState job = state_;
        const uint64_t gen = opGeneration_;
        const uint64_t opId = activeOpId_;
        const uint64_t secId = enrollSecId_;
        const uint32_t timeoutSec = enrollTimeoutSec_;
        workerBusy_ = true;
        lock.unlock();

        if (job == WorkerState::kEnroll) {
            runEnrollLocked(gen, secId, timeoutSec);
        } else if (job == WorkerState::kAuth) {
            runAuthLocked(gen, opId);
        }

        lock.lock();
        if (opGeneration_ == gen && state_ != WorkerState::kExit) {
            state_ = WorkerState::kIdle;
        }
        workerBusy_ = false;
        stateCv_.notify_all();
    }
}

void SileadBackend::runEnrollLocked(uint64_t generation, uint64_t secId, uint32_t timeoutSec) {
    uint32_t remaining = 0u;
    int32_t startRc = kSlSuccess;
    {
        std::lock_guard<std::mutex> taGuard(taLock_);
        ta_.getEnrollNum(remaining);
        if (remaining == 0u) remaining = kDefaultEnrollSteps;
        startRc = ta_.enrollStart();
        if (startRc < 0) {
            activeGroupLoaded_ = false;
            enterIdleState();
        }
    }
    if (startRc < 0) {
        emitError(kHalErrorUnableToProcess, 0);
        return;
    }

    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(timeoutSec);
    bool timedOut = false;
    bool fatalError = false;

    while (!isOpCanceled(generation) && remaining > 0u) {
        const auto now = std::chrono::steady_clock::now();
        if (now >= deadline) {
            timedOut = true;
            break;
        }
        const int remMs = static_cast<int>(
                std::chrono::duration_cast<std::chrono::milliseconds>(deadline - now).count());

        const int32_t waitRc = waitFingerDown(generation, remMs, &timedOut);
        if (waitRc == kSlErrCanceled || isOpCanceled(generation)) break;
        if (timedOut) break;
        if (waitRc < 0) {
            fatalError = true;
            break;
        }

        emitAcquired(kHalAcquiredVendor, kHalVendorFingerDown);

        int32_t stepRc = kSlSuccess;
        {
            std::lock_guard<std::mutex> taGuard(taLock_);
            ScopedWakeHold wake(*device_);
            stepRc = ta_.captureImg(1u, 0u);
            if (stepRc >= 0) {
                stepRc = ta_.enrollStep(remaining);
            }
        }

        if (isOpCanceled(generation)) break;

        if (stepRc >= 0) {
            if (remaining > 0u) {
                emitAcquired(kHalAcquiredGood, 0);
                emitEnrollProgress(0u, remaining);
            }
        } else if (stepRc == kSlErrCanceled) {
            break;
        } else {
            int32_t acqInfo = kHalAcquiredInsufficient;
            int32_t acqVendor = 0;
            mapEnrollErrorToAcquired(stepRc, acqInfo, acqVendor);
            emitAcquired(kHalAcquiredGood, 0);
            emitAcquired(acqInfo, acqVendor);
        }

        if (remaining == 0u) break;

        const int32_t upRc = waitFingerUp(generation, kFingerUpTimeoutMs);
        if (upRc >= 0) {
            emitAcquired(kHalAcquiredVendor, kHalVendorFingerUp);
        }
        if (upRc == kSlErrCanceled || isOpCanceled(generation)) break;
    }

    const bool canceled = isOpCanceled(generation);
    uint32_t fid = 0u;
    int32_t endRc = kSlSuccess;
    {
        std::lock_guard<std::mutex> taGuard(taLock_);
        {
            ScopedWakeHold wake(*device_);
            int32_t cancelFlag = (canceled || timedOut || fatalError || remaining > 0u) ? -1 : 0;
            if (cancelFlag == 0 && isStoreNormal()) {
                const uint32_t maxTpl =
                        init2Info_.tplMaxSize > 0 ? init2Info_.tplMaxSize : kSileadDefaultTplMaxSize;
                std::vector<uint8_t> tpl;
                const int32_t saveTaRc = ta_.saveTemplate(tpl, maxTpl);
                if (saveTaRc < 0 || tpl.empty() || tpl.size() > maxTpl) {
                    cancelFlag = -1;
                    endRc = kSlErrStoOp;
                } else {
                    const int32_t stoRc =
                            tplStore_.saveTemplate(tpl.data(), static_cast<uint32_t>(tpl.size()),
                                                   secId, fid);
                    if (stoRc < 0) {
                        cancelFlag = -1;
                        endRc = stoRc;
                    }
                }
            }
            const int32_t taEndRc = ta_.enrollEnd(cancelFlag, fid);
            if (endRc >= 0) endRc = taEndRc;
            if (taEndRc < 0) {
                activeGroupLoaded_ = false;
            }
            if (cancelFlag != 0 && fid != 0u) {
                if (isStoreNormal()) tplStore_.removeTemplate(fid);
                ta_.fpRemove(fid);
            }
            if (cancelFlag == 0 && endRc >= 0) {
                refreshAuthIdLocked();
            }
        }
        enterIdleState();
    }

    if (canceled) {
        emitError(kHalErrorCanceled, 0);
    } else if (timedOut) {
        emitError(kHalErrorTimeout, 0);
    } else if (fatalError || endRc < 0 || remaining > 0u) {
        emitError(kHalErrorUnableToProcess, 0);
    } else {
        emitAcquired(kHalAcquiredGood, 0);
        emitEnrollProgress(fid, 0u);
    }
}

void SileadBackend::runAuthLocked(uint64_t generation, uint64_t opId) {
    int32_t startRc = kSlSuccess;
    {
        std::lock_guard<std::mutex> taGuard(taLock_);
        startRc = ta_.authStart();
        if (startRc < 0) {
            activeGroupLoaded_ = false;
            enterIdleState();
        }
    }
    if (startRc < 0) {
        emitError(kHalErrorUnableToProcess, 0);
        return;
    }

    bool matched = false;
    bool hardwareFailed = false;
    bool authEnded = false;
    std::array<uint8_t, kSileadHatSize> matchedHat{};

    while (!isOpCanceled(generation) && !matched) {
        const int32_t waitRc = waitFingerDown(generation, -1, nullptr);
        if (waitRc == kSlErrCanceled || isOpCanceled(generation)) break;
        if (waitRc < 0) {
            hardwareFailed = true;
            break;
        }

        emitAcquired(kHalAcquiredVendor, kHalVendorFingerDown);

        int32_t authRc = kSlErrAuthMismatch;
        TaAuthStepResult stepRes{};
        {
            std::lock_guard<std::mutex> taGuard(taLock_);
            ScopedWakeHold wake(*device_);
            const uint32_t featRetries =
                    (featureFlags_.load(std::memory_order_acquire) >> 13) & 0xfu;
            const uint32_t maxRetries = featRetries != 0u ? featRetries : kAuthMaxRetries;
            uint32_t stepIdx = 0u;
            bool hadMismatch = false;
            for (uint32_t retry = 0; retry < maxRetries; ++retry) {
                if (isOpCanceled(generation)) {
                    authRc = kSlErrCanceled;
                    break;
                }
                const int32_t capRc = ta_.captureImg(0u, retry);
                if (capRc < 0) {
                    authRc = capRc;
                } else {
                    authRc = ta_.authStep(opId, stepIdx, 0u, stepRes);
                    if (authRc >= 0) break;
                    ++stepIdx;
                }
                if (authRc == kSlErrAuthMismatch) {
                    hadMismatch = true;
                }
                if (authRc == kSlErrFakeFinger || stepRes.stopRetry != 0u) {
                    break;
                }
            }
            if (authRc == kSlErrMoveTooFast && hadMismatch) {
                authRc = kSlErrAuthMismatch;
            }
        }

        if (isOpCanceled(generation)) break;

        if (authRc >= 0 && stepRes.fid != 0u) {
            bool hatValid = false;
            {
                std::lock_guard<std::mutex> taGuard(taLock_);
                ScopedWakeHold wake(*device_);
                const uint64_t secId = isStoreNormal() ? tplStore_.getSecId(stepRes.fid) : 0u;
                matchedHat.fill(0u);
                matchedHat[0] = 0u;
                writeHostU64(matchedHat.data() + 1, opId);
                writeHostU64(matchedHat.data() + 9, secId);
                writeHostU64(matchedHat.data() + 17, cachedAuthId_);
                writeBe32(matchedHat.data() + 25, kAuthTypeFingerprint);
                writeBe64(matchedHat.data() + 29, SileadTaProtocol::monotonicTimeMs());
                const int32_t hatRc = ta_.getAuthObj(matchedHat);
                hatValid = (hatRc >= 0 && hasNonZeroMac(matchedHat));
            }
            if (!hatValid) {
                hardwareFailed = true;
                matched = false;
                break;
            }
            if (isOpCanceled(generation)) {
                break;
            }
            matched = true;
            emitAcquired(kHalAcquiredGood, 0);
            emitAuthenticated(stepRes.fid, matchedHat);

            {
                std::lock_guard<std::mutex> taGuard(taLock_);
                ScopedWakeHold wake(*device_);
                uint8_t updBuf[4]{};
                uint32_t updLen = 4u;
                uint32_t updStatus = 0u;
                ta_.sendCmdWithBufGet(kSileadSubCmdAuthTplUpd, updBuf, updLen, &updStatus);
                if ((featureFlags_.load(std::memory_order_acquire) &
                     (kSileadFeatStoreNormal | kSileadFeatTplUpdate)) ==
                    (kSileadFeatStoreNormal | kSileadFeatTplUpdate)) {
                    const uint32_t maxTpl = init2Info_.tplMaxSize > 0
                                                    ? init2Info_.tplMaxSize
                                                    : kSileadDefaultTplMaxSize;
                    std::vector<uint8_t> updTpl;
                    uint32_t updFid = 0u;
                    if (ta_.updateTemplate(updTpl, updFid, maxTpl) >= 0 && !updTpl.empty() &&
                        updFid != 0u) {
                        tplStore_.updateTemplate(updFid, updTpl.data(),
                                                 static_cast<uint32_t>(updTpl.size()));
                    }
                }
                ta_.authEnd();
                authEnded = true;
            }
            break;
        }

        if (authRc == kSlErrAuthMismatch) {
            const std::array<uint8_t, kSileadHatSize> emptyHat{};
            emitAuthenticated(0u, emptyHat);
        } else if (authRc == kSlErrDetectedMistouch && !screenOn_.load(std::memory_order_acquire)) {
            emitAcquired(kHalAcquiredInsufficient, 0);
        } else if (authRc != kSlErrCanceled) {
            int32_t acqInfo = kHalAcquiredInsufficient;
            int32_t acqVendor = 0;
            mapAuthErrorToAcquired(authRc, acqInfo, acqVendor);
            emitAcquired(acqInfo, acqVendor);
        }

        if (!isOpCanceled(generation)) {
            const int32_t upRc = waitFingerUp(generation, kFingerUpTimeoutMs);
            if (upRc >= 0) {
                emitAcquired(kHalAcquiredVendor, kHalVendorFingerUp);
            }
        }
    }

    if (matched) {
        if (!isOpCanceled(generation)) {
            waitFingerUp(generation, kFingerUpTimeoutMs);
        }
        std::lock_guard<std::mutex> taGuard(taLock_);
        enterIdleState();
    } else {
        {
            std::lock_guard<std::mutex> taGuard(taLock_);
            if (!authEnded) {
                ta_.authEnd();
            }
            enterIdleState();
        }
        if (isOpCanceled(generation)) {
            emitError(kHalErrorCanceled, 0);
        } else if (hardwareFailed) {
            emitError(kHalErrorUnableToProcess, 0);
        }
    }
}

}
