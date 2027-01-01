/*
 * SPDX-FileCopyrightText: 2026 The LineageOS Project
 * SPDX-License-Identifier: Apache-2.0
 */
#include "LockoutTracker.h"
#include "RemovalBatch.h"
#include "SileadBackend.h"
#include "SileadDevice.h"
#include "SileadTaProtocol.h"
#include "TkKeyMintHatVerifier.h"
#include "TkTeecClient.h"

#include <atomic>
#include <cassert>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <filesystem>
#include <fstream>
#include <map>
#include <mutex>
#include <string>
#include <thread>
#include <unistd.h>
#include <vector>

namespace {

using namespace mindone;

void expect(bool cond, const char* msg) {
    if (!cond) {
        std::fprintf(stderr, "FAIL: %s\n", msg);
        std::abort();
    }
}

struct TempDir {
    std::string path;
    TempDir() {
        std::string tmpl = "/tmp/mindone-silead-test-XXXXXX";
        std::vector<char> buf(tmpl.begin(), tmpl.end());
        buf.push_back('\0');
        char* created = ::mkdtemp(buf.data());
        expect(created != nullptr, "mkdtemp");
        path = created;
    }
    ~TempDir() {
        std::error_code ec;
        std::filesystem::remove_all(path, ec);
    }
};

struct RecordedCall {
    uint32_t cmd = 0;
    uint32_t paramTypes = 0;
    uint32_t p0a = 0;
    uint32_t p0b = 0;
    uint32_t p1a = 0;
    uint32_t p1b = 0;
    std::vector<uint8_t> bufIn;
};

class MockTeecTransport : public ITkTeecTransport {
  public:
    using Handler = std::function<uint32_t(uint32_t cmdId, TeecOperation& op)>;

    bool openSession(const TeecUuid& uuid) override {
        openedUuid = uuid;
        open_ = true;
        return openSucceeds;
    }
    void closeSession() override {
        open_ = false;
        ++closeCount;
    }
    bool isOpen() const override { return open_; }

    uint32_t invokeCommand(uint32_t cmdId, TeecOperation& op, uint32_t* outOrigin) override {
        RecordedCall rec;
        rec.cmd = cmdId;
        rec.paramTypes = op.paramTypes;
        rec.p0a = op.params[0].value.a;
        rec.p0b = op.params[0].value.b;
        rec.p1a = op.params[1].value.a;
        rec.p1b = op.params[1].value.b;
        const uint32_t t2 = (op.paramTypes >> 8) & 0xfu;
        if ((t2 == kTeecParamMemrefTempInput || t2 == kTeecParamMemrefTempInout) &&
            op.params[2].tmpref.buffer != nullptr && op.params[2].tmpref.size > 0) {
            const auto* p = static_cast<const uint8_t*>(op.params[2].tmpref.buffer);
            rec.bufIn.assign(p, p + op.params[2].tmpref.size);
        }
        {
            std::lock_guard<std::mutex> g(lock);
            calls.push_back(std::move(rec));
        }
        if (outOrigin != nullptr) *outOrigin = kTeecOriginTrustedApp;
        if (handler) return handler(cmdId, op);
        op.params[0].value.a = 0;
        return kTeecSuccess;
    }

    uint32_t requestCancellation(TeecOperation&) override {
        ++cancelRequests;
        return kTeecSuccess;
    }

    TeecUuid openedUuid{};
    bool openSucceeds = true;
    int closeCount = 0;
    int cancelRequests = 0;
    std::mutex lock;
    std::vector<RecordedCall> calls;
    Handler handler;

  private:
    bool open_ = false;
};

struct PipeDeviceFixture {
    int pipeFds[2] = {-1, -1};
    std::mutex ioctlLock;
    std::condition_variable ioctlCv;
    std::vector<unsigned long> ioctls;
    std::vector<bool> wakeHoldHistory;
    uint32_t armedIrqCount = 0;
    uint32_t enableIrqCount = 0;
    unsigned long lastIoctlReq = 0;
    bool irqEnabled = false;
    bool screenOn = true;
    std::array<uint8_t, 48> config{};
    std::string batteryFile;

    explicit PipeDeviceFixture(const std::string& battPath) : batteryFile(battPath) {
        expect(::pipe(pipeFds) == 0, "pipe");
        const int fl = ::fcntl(pipeFds[0], F_GETFL, 0);
        ::fcntl(pipeFds[0], F_SETFL, fl | O_NONBLOCK);
        config[0] = 0x00u;
        config[1] = 0x08u;
        config[2] = 0x64u;
        config[3] = 0x00u;
        config[4] = 0x80u;
        config[5] = 0x84u;
        config[6] = 0x1eu;
        config[7] = 0x00u;
        std::memcpy(config.data() + 8, "/dev/spidev1.0", 14);
        config[26] = 0x01u;
    }

    ~PipeDeviceFixture() {
        if (pipeFds[0] >= 0) ::close(pipeFds[0]);
        if (pipeFds[1] >= 0) ::close(pipeFds[1]);
    }

    void pushEvent(uint8_t ev) {
        const ssize_t n = ::write(pipeFds[1], &ev, 1);
        expect(n == 1, "pushEvent write");
    }

    uint32_t currentArmedIrqCount() {
        std::lock_guard<std::mutex> g(ioctlLock);
        return armedIrqCount;
    }

    bool waitArmedIrqCount(uint32_t target, int timeoutMs = 2000) {
        std::unique_lock<std::mutex> ul(ioctlLock);
        return ioctlCv.wait_for(ul, std::chrono::milliseconds(timeoutMs),
                                [&] { return armedIrqCount >= target; });
    }

    uint32_t currentEnableIrqCount() {
        std::lock_guard<std::mutex> g(ioctlLock);
        return enableIrqCount;
    }

    bool waitEnableIrqCount(uint32_t target, int timeoutMs = 2000) {
        std::unique_lock<std::mutex> ul(ioctlLock);
        return ioctlCv.wait_for(ul, std::chrono::milliseconds(timeoutMs),
                                [&] { return enableIrqCount >= target; });
    }

    std::unique_ptr<SileadDevice> makeDevice() {
        auto ioctlFn = [this](int, unsigned long req, void* arg) -> int {
            std::lock_guard<std::mutex> g(ioctlLock);
            const unsigned long prevReq = lastIoctlReq;
            lastIoctlReq = req;
            ioctls.push_back(req);
            switch (req) {
                case kSilfpIocReset:
                case kSilfpIocHwReset:
                case kSilfpIocSetMode:
                    return 0;
                case kSilfpIocEnableIrqHal:
                    irqEnabled = true;
                    ++enableIrqCount;
                    if (prevReq == kSilfpIocWakeHold) {
                        ++armedIrqCount;
                    }
                    ioctlCv.notify_all();
                    return 0;
                case kSilfpIocDisableIrqHal:
                    irqEnabled = false;
                    return 0;
                case kSilfpIocGetConfig:
                    std::memcpy(arg, config.data(), config.size());
                    return 0;
                case kSilfpIocGetVersion:
                    std::memcpy(arg, "v0.3.8\0", 7);
                    return 0;
                case kSilfpIocGetScreenStatus:
                    *static_cast<char*>(arg) = screenOn ? 1 : 0;
                    return 0;
                case kSilfpIocWakeHold:
                    wakeHoldHistory.push_back(*static_cast<char*>(arg) != 0);
                    return 0;
                default:
                    return -1;
            }
        };
        return std::make_unique<SileadDevice>(pipeFds[0], ioctlFn, batteryFile);
    }
};

struct SyntheticTaState {
    uint32_t feature = 0u;
    uint32_t tplMaxSize = 4096u;
    uint32_t chipId = 0x61590000u;
    uint32_t subId = 0x00010002u;
    uint32_t vid = 0x12345678u;
    uint32_t taVer = 0x00030201u;
    uint32_t algoVer = 0x00040506u;
    uint64_t enrollChallenge = 0x1122334455667788ull;
    uint64_t taAuthId = 0x0102030405060708ull;
    bool acceptChallengeHat = true;
    uint32_t enrollStepsTotal = 3u;
    uint32_t enrollRemaining = 0u;
    uint32_t nextEnrollFid = 0x7f000101u;
    uint32_t authMatchFid = 0u;
    int32_t nextAuthStepRc = kSlSuccess;
    int32_t nextEnrollStepRc = kSlSuccess;
    int32_t calibrateRc = kSlSuccess;
    std::map<uint32_t, std::vector<uint8_t>> templates;
    std::vector<uint8_t> pendingSaveTpl = {0xde, 0xad, 0xbe, 0xef, 0x11, 0x22, 0x33, 0x44};
    std::vector<uint8_t> pendingUpdateTpl = {0xaa, 0xbb, 0xcc, 0xdd, 0x55, 0x66, 0x77, 0x88};
    std::vector<uint8_t> pendingCalConfig = {0x11, 0x22, 0x33, 0x44, 0x55, 0x66, 0x77, 0x88};
    std::vector<uint8_t> lastModeDownloads;
    std::vector<int32_t> modeDownloadRcQueue;
    std::vector<std::pair<int32_t, uint32_t>> authStepScript;
    std::vector<TaFingerStatus> fingerStatusQueue;
    std::vector<std::string> eventLog;
    std::vector<uint8_t> lastPwdnPayload;
    std::array<uint8_t, kSileadHatSize> lastGetAuthObjIn{};
    std::mutex lock;
    std::condition_variable cv;
    uint32_t authStartCount = 0;
    uint32_t authEndCount = 0;
    uint32_t authStepCalls = 0;
    uint32_t captureImgCalls = 0;
    uint32_t enrollStartCount = 0;
    uint32_t enrollEndCount = 0;
    uint32_t getConfigCount = 0;
    uint32_t pwdnNotifyCount = 0;
    uint32_t deepSleepCount = 0;
    uint32_t authTplUpdCount = 0;
    uint32_t updateTemplateCount = 0;
    uint32_t modeDownloadIntInvalidCount = 0;
    int32_t lastEnrollEndCancelFlag = 99;
    uint32_t lastGid = 0xffffffffu;
    uint32_t lastGidMagic = 0u;
    bool esdInjectOnce = false;
    uint32_t esdInjectCount = 0u;
    bool esdAlwaysFail = false;
    uint32_t esdFailObserved = 0u;
    bool fakeFingerEsdOnce = false;
    int32_t getAuthObjRc = 0;
    bool zeroAuthObjMac = false;
    uint32_t syncPullFid = 0u;
    uint32_t syncPullStatus = 0u;
    uint32_t syncPullLenOut = 0u;
    bool syncPullUseCustomLen = false;
    uint32_t syncAckCount = 0u;
    uint32_t lastSyncAckLen = 0u;
    uint32_t lastSyncAckHeaderStatus = 0u;

    void recordEvent(const char* name) {
        std::lock_guard<std::mutex> g(lock);
        eventLog.emplace_back(name);
    }

    uint32_t currentIdleEnterCount() {
        std::lock_guard<std::mutex> g(lock);
        return pwdnNotifyCount + deepSleepCount;
    }

    bool waitIdleEnterCount(uint32_t target, int timeoutMs = 2000) {
        std::unique_lock<std::mutex> ul(lock);
        return cv.wait_for(ul, std::chrono::milliseconds(timeoutMs),
                           [&] { return (pwdnNotifyCount + deepSleepCount) >= target; });
    }

    uint32_t currentPwdnNotifyCount() { return currentIdleEnterCount(); }

    bool waitPwdnNotifyCount(uint32_t target, int timeoutMs = 2000) {
        return waitIdleEnterCount(target, timeoutMs);
    }

    bool waitModeDownloadIntInvalid(uint32_t target, int timeoutMs = 2000) {
        std::unique_lock<std::mutex> ul(lock);
        return cv.wait_for(ul, std::chrono::milliseconds(timeoutMs),
                           [&] { return modeDownloadIntInvalidCount >= target; });
    }

    uint32_t handle(uint32_t cmdId, TeecOperation& op) {
        std::lock_guard<std::mutex> g(lock);
        const auto cmd = static_cast<SileadTaCmd>(cmdId);
        switch (cmd) {
            case SileadTaCmd::kSetSpiDev:
                op.params[0].value.a = 0u;
                return kTeecSuccess;
            case SileadTaCmd::kInit:
                op.params[0].value.a = 0u;
                op.params[0].value.b = chipId;
                op.params[1].value.a = subId;
                op.params[1].value.b = vid | 0x80000000u;
                return kTeecSuccess;
            case SileadTaCmd::kInit2:
                op.params[0].value.a = 0u;
                op.params[0].value.b = feature;
                op.params[1].value.a = tplMaxSize;
                return kTeecSuccess;
            case SileadTaCmd::kCalibrate:
                op.params[0].value.a = static_cast<uint32_t>(calibrateRc);
                return kTeecSuccess;
            case SileadTaCmd::kGetConfig: {
                ++getConfigCount;
                auto* out = static_cast<uint8_t*>(op.params[2].tmpref.buffer);
                const size_t n = std::min(op.params[2].tmpref.size, pendingCalConfig.size());
                if (n > 0) {
                    std::memcpy(out, pendingCalConfig.data(), n);
                }
                op.params[0].value.a = 0u;
                op.params[0].value.b = static_cast<uint32_t>(n);
                cv.notify_all();
                return kTeecSuccess;
            }
            case SileadTaCmd::kSendCmdWithBuf: {
                const uint32_t sub = op.params[0].value.a;
                if (sub == kSileadSubCmdPwdnNotify) {
                    ++pwdnNotifyCount;
                    const auto* p = static_cast<const uint8_t*>(op.params[2].tmpref.buffer);
                    lastPwdnPayload.assign(p, p + op.params[2].tmpref.size);
                    eventLog.emplace_back("ta:pwdnNotify");
                    cv.notify_all();
                }
                op.params[0].value.a = 0u;
                return kTeecSuccess;
            }
            case SileadTaCmd::kGetFingerStatus: {
                TaFingerStatus fs{};
                if (!fingerStatusQueue.empty()) {
                    fs = fingerStatusQueue.front();
                    fingerStatusQueue.erase(fingerStatusQueue.begin());
                }
                op.params[0].value.a = 0u;
                op.params[0].value.b = fs.status;
                op.params[1].value.a = fs.flags;
                return kTeecSuccess;
            }
            case SileadTaCmd::kDeinit:
            case SileadTaCmd::kSetEnrollChallenge:
            case SileadTaCmd::kCalibrate2:
            case SileadTaCmd::kUpdateCfg:
            case SileadTaCmd::kSetLogMode:
                op.params[0].value.a = 0u;
                return kTeecSuccess;
            case SileadTaCmd::kGetVersions:
                op.params[0].value.a = 0u;
                op.params[0].value.b = algoVer;
                op.params[1].value.a = taVer;
                return kTeecSuccess;
            case SileadTaCmd::kGetChipId:
                op.params[0].value.a = 0u;
                op.params[0].value.b = chipId;
                op.params[1].value.a = subId;
                return kTeecSuccess;
            case SileadTaCmd::kGetOtp:
                op.params[0].value.a = 0u;
                op.params[0].value.b = 0x11111111u;
                op.params[1].value.a = 0x22222222u;
                op.params[1].value.b = 0x33333333u;
                return kTeecSuccess;
            case SileadTaCmd::kModeDownload: {
                const uint8_t mode = static_cast<uint8_t>(op.params[0].value.a & 0xffu);
                lastModeDownloads.push_back(mode);
                if (mode == kSileadModeWaitUp) {
                    eventLog.emplace_back("ta:modeWaitUp");
                } else if (mode == kSileadModeDeepSleep) {
                    ++deepSleepCount;
                    eventLog.emplace_back("ta:deepSleep");
                    cv.notify_all();
                }
                if (mode != kSileadModeNormal && mode != kSileadModeDeepSleep &&
                    !modeDownloadRcQueue.empty()) {
                    const int32_t rc = modeDownloadRcQueue.front();
                    modeDownloadRcQueue.erase(modeDownloadRcQueue.begin());
                    if (rc == kSlErrIntInvalid) {
                        ++modeDownloadIntInvalidCount;
                        cv.notify_all();
                    }
                    op.params[0].value.a = static_cast<uint32_t>(rc);
                    return kTeecSuccess;
                }
                op.params[0].value.a = 0u;
                return kTeecSuccess;
            }
            case SileadTaCmd::kCheckEsd:
                if (fakeFingerEsdOnce) {
                    fakeFingerEsdOnce = false;
                    op.params[0].value.a = static_cast<uint32_t>(kSlErrFakeFinger);
                } else if (esdAlwaysFail) {
                    ++esdFailObserved;
                    op.params[0].value.a = static_cast<uint32_t>(kSlErrDetectedEsd);
                } else if (esdInjectCount > 0u) {
                    --esdInjectCount;
                    ++esdFailObserved;
                    op.params[0].value.a = static_cast<uint32_t>(kSlErrDetectedEsd);
                } else if (esdInjectOnce) {
                    esdInjectOnce = false;
                    ++esdFailObserved;
                    op.params[0].value.a = static_cast<uint32_t>(kSlErrDetectedEsd);
                } else {
                    op.params[0].value.a = 0u;
                }
                return kTeecSuccess;
            case SileadTaCmd::kSetGid:
                lastGid = op.params[0].value.a;
                lastGidMagic = op.params[0].value.b;
                op.params[0].value.a = 0u;
                return kTeecSuccess;
            case SileadTaCmd::kLoadUserDb:
                op.params[0].value.a = 0u;
                op.params[0].value.b = 0u;
                return kTeecSuccess;
            case SileadTaCmd::kLoadEnrollChallenge:
                op.params[0].value.a = 0u;
                op.params[0].value.b = static_cast<uint32_t>(enrollChallenge >> 32);
                op.params[1].value.a = static_cast<uint32_t>(enrollChallenge & 0xffffffffu);
                return kTeecSuccess;
            case SileadTaCmd::kVerifyEnrollChallenge:
                op.params[0].value.a = acceptChallengeHat
                                               ? 0u
                                               : static_cast<uint32_t>(kSlErrInvalidChallenge);
                return kTeecSuccess;
            case SileadTaCmd::kGetEnrollNum:
                op.params[0].value.a = 0u;
                op.params[0].value.b = enrollStepsTotal;
                return kTeecSuccess;
            case SileadTaCmd::kEnrollStart:
                ++enrollStartCount;
                enrollRemaining = enrollStepsTotal;
                op.params[0].value.a = 0u;
                return kTeecSuccess;
            case SileadTaCmd::kCaptureImg:
                ++captureImgCalls;
                op.params[0].value.a = 0u;
                return kTeecSuccess;
            case SileadTaCmd::kEnrollStep:
                if (nextEnrollStepRc < 0) {
                    const int32_t rc = nextEnrollStepRc;
                    nextEnrollStepRc = kSlSuccess;
                    op.params[0].value.a = static_cast<uint32_t>(rc);
                    op.params[0].value.b = enrollRemaining;
                    return kTeecSuccess;
                }
                if (enrollRemaining > 0) --enrollRemaining;
                op.params[0].value.a = 0u;
                op.params[0].value.b = enrollRemaining;
                return kTeecSuccess;
            case SileadTaCmd::kSaveTemplate: {
                auto* out = static_cast<uint8_t*>(op.params[2].tmpref.buffer);
                expect(op.params[2].tmpref.size >= pendingSaveTpl.size(), "save tpl buf");
                std::memcpy(out, pendingSaveTpl.data(), pendingSaveTpl.size());
                op.params[0].value.a = 0u;
                op.params[0].value.b = static_cast<uint32_t>(pendingSaveTpl.size());
                return kTeecSuccess;
            }
            case SileadTaCmd::kEnrollEnd: {
                ++enrollEndCount;
                lastEnrollEndCancelFlag = static_cast<int32_t>(op.params[0].value.a);
                uint32_t fid = op.params[0].value.b;
                if (lastEnrollEndCancelFlag == 0) {
                    if (fid == 0u) fid = nextEnrollFid++;
                    templates[fid] = pendingSaveTpl;
                    taAuthId += 0x101u;
                }
                op.params[0].value.a = 0u;
                op.params[0].value.b = fid;
                return kTeecSuccess;
            }
            case SileadTaCmd::kAuthStart:
                ++authStartCount;
                op.params[0].value.a = 0u;
                return kTeecSuccess;
            case SileadTaCmd::kAuthStep:
                ++authStepCalls;
                if (!authStepScript.empty()) {
                    const auto step = authStepScript.front();
                    authStepScript.erase(authStepScript.begin());
                    op.params[0].value.a = static_cast<uint32_t>(step.first);
                    op.params[0].value.b = step.first >= 0 ? authMatchFid : 0u;
                    op.params[1].value.a = step.second;
                    return kTeecSuccess;
                }
                if (nextAuthStepRc < 0) {
                    op.params[0].value.a = static_cast<uint32_t>(nextAuthStepRc);
                    op.params[0].value.b = 0u;
                    op.params[1].value.a = 1u;
                    return kTeecSuccess;
                }
                op.params[0].value.a = 0u;
                op.params[0].value.b = authMatchFid;
                op.params[1].value.a = 1u;
                return kTeecSuccess;
            case SileadTaCmd::kAuthEnd:
                ++authEndCount;
                eventLog.emplace_back("ta:authEnd");
                cv.notify_all();
                op.params[0].value.a = 0u;
                return kTeecSuccess;
            case SileadTaCmd::kGetAuthObj: {
                eventLog.emplace_back("ta:getAuthObj");
                auto* buf = static_cast<uint8_t*>(op.params[2].tmpref.buffer);
                expect(op.params[2].tmpref.size == kSileadHatSize, "hat len");
                std::memcpy(lastGetAuthObjIn.data(), buf, kSileadHatSize);
                if (getAuthObjRc < 0) {
                    op.params[0].value.a = static_cast<uint32_t>(getAuthObjRc);
                    return kTeecSuccess;
                }
                if (zeroAuthObjMac) {
                    std::memset(buf + 37, 0, 32);
                } else {
                    for (size_t i = 0; i < 32; ++i) {
                        buf[37 + i] = static_cast<uint8_t>(0xa0u + i);
                    }
                }
                op.params[0].value.a = static_cast<uint32_t>(getAuthObjRc);
                return kTeecSuccess;
            }
            case SileadTaCmd::kUpdateTemplate: {
                ++updateTemplateCount;
                eventLog.emplace_back("ta:updateTemplate");
                auto* out = static_cast<uint8_t*>(op.params[2].tmpref.buffer);
                std::memcpy(out, pendingUpdateTpl.data(), pendingUpdateTpl.size());
                op.params[0].value.a = 0u;
                op.params[0].value.b = static_cast<uint32_t>(pendingUpdateTpl.size());
                op.params[1].value.a = authMatchFid;
                return kTeecSuccess;
            }
            case SileadTaCmd::kLoadAuthId:
                op.params[0].value.a = 0u;
                op.params[0].value.b = static_cast<uint32_t>(taAuthId >> 32);
                op.params[1].value.a = static_cast<uint32_t>(taAuthId & 0xffffffffu);
                return kTeecSuccess;
            case SileadTaCmd::kGetDbCount:
                op.params[0].value.a = static_cast<uint32_t>(templates.size());
                return kTeecSuccess;
            case SileadTaCmd::kGetFingerprints: {
                auto* out = static_cast<uint32_t*>(op.params[2].tmpref.buffer);
                const uint32_t cap = static_cast<uint32_t>(op.params[2].tmpref.size / 4);
                uint32_t n = 0;
                for (const auto& kv : templates) {
                    if (n >= cap) break;
                    out[n++] = kv.first;
                }
                op.params[0].value.a = 0u;
                op.params[0].value.b = n;
                return kTeecSuccess;
            }
            case SileadTaCmd::kFpRemove:
                templates.erase(op.params[0].value.a);
                op.params[0].value.a = 0u;
                return kTeecSuccess;
            case SileadTaCmd::kLoadTemplate: {
                const uint32_t fid = op.params[0].value.a;
                const auto* p = static_cast<const uint8_t*>(op.params[2].tmpref.buffer);
                if (fid != 0u) {
                    templates[fid].assign(p, p + op.params[2].tmpref.size);
                }
                op.params[0].value.a = 0u;
                return kTeecSuccess;
            }
            case SileadTaCmd::kSendCmdWithBufGet: {
                const uint32_t sub = op.params[0].value.a;
                if (sub == kSileadSubCmdAuthTplUpd) {
                    ++authTplUpdCount;
                    expect(op.params[2].tmpref.size == 4u, "0x1011 buf len 4");
                    eventLog.emplace_back("ta:0x1011");
                    op.params[0].value.a = 0u;
                    op.params[0].value.b = 4u;
                    op.params[1].value.a = 0u;
                    return kTeecSuccess;
                }
                if (sub == kSileadSubCmdSyncTplPull) {
                    if (syncPullFid != 0u) {
                        auto* buf = static_cast<uint8_t*>(op.params[2].tmpref.buffer);
                        TaSyncTplHeader outHdr{};
                        outHdr.fid = syncPullFid;
                        outHdr.tplSize = 4u;
                        outHdr.reserveNum = 1u;
                        std::memcpy(buf, &outHdr, sizeof(outHdr));
                        const uint8_t payload[4] = {1u, 2u, 3u, 4u};
                        std::memcpy(buf + sizeof(TaSyncTplHeader), payload, sizeof(payload));
                        op.params[0].value.a = 0u;
                        op.params[0].value.b = syncPullUseCustomLen
                                                       ? syncPullLenOut
                                                       : static_cast<uint32_t>(
                                                                 sizeof(TaSyncTplHeader) + 4u);
                        op.params[1].value.a = syncPullStatus;
                        return kTeecSuccess;
                    }
                    op.params[0].value.a = static_cast<uint32_t>(kSlErrStoOp);
                    return kTeecSuccess;
                }
                if (sub == kSileadSubCmdSyncTplAck) {
                    ++syncAckCount;
                    lastSyncAckLen = static_cast<uint32_t>(op.params[2].tmpref.size);
                    if (op.params[2].tmpref.size >= sizeof(TaSyncTplHeader)) {
                        TaSyncTplHeader ackHdr{};
                        std::memcpy(&ackHdr, op.params[2].tmpref.buffer, sizeof(ackHdr));
                        lastSyncAckHeaderStatus = ackHdr.status;
                    }
                    syncPullFid = 0u;
                }
                op.params[0].value.a = 0u;
                op.params[0].value.b = static_cast<uint32_t>(op.params[2].tmpref.size);
                op.params[1].value.a = 0u;
                return kTeecSuccess;
            }
            default:
                op.params[0].value.a = 0u;
                return kTeecSuccess;
        }
    }
};

using TestSessionCallback = aidl::android::hardware::biometrics::fingerprint::ISessionCallback;

void testTkTeecClientAbiAndWire() {
    int openedCount = 0;
    int closedFds = 0;
    int unmappedCount = 0;
    std::vector<unsigned long> ioctlReqs;
    uint8_t fakeShmBacking[128]{};

    TkIoOps ops;
    ops.openFn = [&](const char* path, int flags) -> int {
        expect(std::strcmp(path, "/dev/tkcoredrv") == 0, "tk devPath");
        expect((flags & O_ACCMODE) == O_RDONLY && (flags & O_CLOEXEC) != 0, "tk O_RDONLY|O_CLOEXEC");
        ++openedCount;
        return 100;
    };
    ops.closeFn = [&](int fd) -> int {
        expect(fd == 100 || fd == 101 || fd == 102, "tk close fd");
        ++closedFds;
        return 0;
    };
    ops.ioctlFn = [&](int fd, unsigned long req, void* arg) -> int {
        ioctlReqs.push_back(req);
        if (req == kTeeQueryDrvFeatureIoc) {
            expect(fd == 100, "feature ctx fd");
            *static_cast<uint32_t*>(arg) = 0x1234u;
            return 0;
        }
        if (req == kTeeOpenSessionIoc) {
            expect(fd == 100, "open ctx fd");
            auto* cmd = static_cast<TeeCmdIo*>(arg);
            expect(cmd->cmd == kTeecLoginPublic, "login public");
            expect(cmd->uuid != nullptr, "uuid ptr");
            expect(cmd->uuid->timeLow == 0x511ead0au, "silead uuid");
            expect(cmd->op != nullptr, "empty op non-null");
            cmd->fdSess = 101;
            cmd->err = kTeecSuccess;
            cmd->origin = kTeecOriginTee;
            return 0;
        }
        if (req == kTeeInvokeCommandIoc) {
            expect(fd == 101, "invoke sess fd");
            auto* cmd = static_cast<TeeCmdIo*>(arg);
            expect(cmd->fdSess == -1, "invoke fdSess -1");
            expect(cmd->op != nullptr, "invoke op");
            if (cmd->cmd == 0x55u) {
                expect(cmd->op->paramTypes == 0x0033u, "normal 0x0033");
                expect(cmd->op->params[0].value.a == 11u, "normal v1");
                expect(cmd->op->params[0].value.b == 22u, "normal v2");
                expect(cmd->op->params[1].value.a == 33u, "normal v3");
                expect(cmd->op->params[1].value.b == 44u, "normal v4");
                cmd->op->params[0].value.a = 0u;
                cmd->op->params[0].value.b = 200u;
                cmd->op->params[1].value.a = 300u;
                cmd->op->params[1].value.b = 400u;
            } else if (cmd->cmd == 0x56u) {
                expect(cmd->op->paramTypes == 0x0523u, "mod dir0 0x0523");
                auto* b = static_cast<uint8_t*>(cmd->op->params[2].tmpref.buffer);
                expect(b[0] == 0x42u, "dir0 preserves input");
                cmd->op->params[0].value.a = 0u;
                cmd->op->params[0].value.b = 7u;
                cmd->op->params[1].value.a = 8u;
            } else if (cmd->cmd == 0x57u) {
                expect(cmd->op->paramTypes == 0x0723u, "mod dir1 0x0723");
                auto* b = static_cast<uint8_t*>(cmd->op->params[2].tmpref.buffer);
                expect(b[0] == 0x00u && b[3] == 0x00u, "dir1 pre-zeroes buf");
                b[0] = 0x99u;
                cmd->op->params[0].value.a = static_cast<uint32_t>(-1013);
                cmd->op->params[0].value.b = 777u;
            } else if (cmd->cmd == 0x58u) {
                expect(cmd->op->paramTypes == 0x0723u, "mod dir4 0x0723");
                auto* b = static_cast<uint8_t*>(cmd->op->params[2].tmpref.buffer);
                expect(b[0] == 0x5au, "dir4 preserves input");
                cmd->op->params[0].value.a = static_cast<uint32_t>(-1013);
                cmd->op->params[0].value.b = 888u;
                cmd->op->params[1].value.a = 999u;
            }
            cmd->err = kTeecSuccess;
            cmd->origin = kTeecOriginTrustedApp;
            return 0;
        }
        if (req == kTeeAllocShmIoc) {
            expect(fd == 100, "shm ctx fd");
            auto* shm = static_cast<TeeShmIo*>(arg);
            expect(shm->size == 64u, "shm size");
            shm->fdShm = 102;
            return 0;
        }
        if (req == kTeeRequestCancellationIoc) {
            expect(fd == 101, "cancel sess fd");
            auto* cmd = static_cast<TeeCmdIo*>(arg);
            cmd->err = kTeecSuccess;
            return 0;
        }
        return -1;
    };
    ops.mmapFn = [&](size_t size, int fd) -> void* {
        expect(size == 64u && fd == 102, "mmap args");
        return fakeShmBacking;
    };
    ops.munmapFn = [&](void* p, size_t size) {
        expect(p == fakeShmBacking && size == 64u, "munmap args");
        ++unmappedCount;
    };

    {
        TkTeecClient client("/dev/tkcoredrv", ops);
        expect(client.openSession(kSileadTaUuid), "openSession");
        expect(client.driverFeatures() == 0x1234u, "drv features");

        uint32_t v2 = 0, v3 = 0, v4 = 0;
        expect(TkTeecClient::sendNormal(client, 0x55u, 11u, 22u, 33u, 44u, &v2, &v3, &v4) == 0,
               "sendNormal ok");
        expect(v2 == 200u && v3 == 300u && v4 == 400u, "sendNormal outs");

        uint8_t buf[4] = {0x42u, 0x43u, 0x44u, 0x45u};
        uint32_t out2 = 0, out3 = 0;
        expect(TkTeecClient::sendModified(client, 0x56u, buf, 4u, 0u, 1u, 2u, &out2, &out3) == 0,
               "sendModified dir0");
        expect(out2 == 7u && out3 == 8u, "dir0 outs");

        out2 = 123u;
        expect(TkTeecClient::sendModified(client, 0x57u, buf, 4u, 1u, 0u, 0u, &out2, &out3) ==
                       -1013,
               "sendModified dir1 err");
        expect(out2 == 123u, "dir1 does not overwrite out2 on error");
        expect(buf[0] == 0x99u, "dir1 received bytes");

        buf[0] = 0x5au;
        out2 = 0u;
        out3 = 0u;
        expect(TkTeecClient::sendModified(client, 0x58u, buf, 4u, 4u, 0u, 0u, &out2, &out3) ==
                       -1013,
               "sendModified dir4 err");
        expect(out2 == 888u && out3 == 999u, "dir4 writes outs even on error");

        expect(TkTeecClient::sendModified(client, 0x56u, buf, 0u, 0u, 0u, 0u) == kSileadErrBadParams,
               "len 0 rejected");
        expect(TkTeecClient::sendModified(client, 0x56u, buf, kSileadTaMaxBufSize + 1u, 0u, 0u, 0u) ==
                       kSileadErrBadParams,
               "len > 0xff000 rejected");

        {
            TkShmHandle shm = client.allocateSharedMemory(64u);
            expect(shm.valid(), "shm valid");
            TkShmHandle moved = std::move(shm);
            expect(!shm.valid() && moved.valid(), "shm move");
        }
        expect(unmappedCount == 1, "shm RAII unmap");

        TeecOperation cancelOp{};
        expect(client.requestCancellation(cancelOp) == kTeecSuccess, "requestCancellation");
    }

    expect(openedCount == 1, "open count");
    expect(closedFds == 3, "ctx + sess + shm closed");
    expect(ioctlReqs.size() == 8, "ioctl sequence count");
}

void testSileadDevicePollCancelWakeHoldAndCharging() {
    TempDir tmp;
    const std::string battPath = tmp.path + "/battery_status";
    {
        std::ofstream f(battPath);
        f << "Charging\n";
    }

    PipeDeviceFixture fix(battPath);
    auto dev = fix.makeDevice();
    expect(dev->isOpen(), "preopened dev open");
    expect(dev->isCharging(), "charging true");

    {
        std::ofstream f(battPath);
        f << "Discharging\n";
    }
    expect(!dev->isCharging(), "discharging false");

    std::string ver;
    expect(dev->getVersion(ver) && ver == "v0.3.8", "dev getVersion");
    std::array<uint8_t, 48> cfg{};
    expect(dev->getConfig(cfg) && std::memcmp(cfg.data() + 8, "/dev/spidev1.0", 14) == 0,
           "dev getConfig");
    bool scr = false;
    expect(dev->getScreenStatus(scr) && scr, "dev getScreenStatus");
    expect(dev->reset() && dev->hwReset(0u) && dev->setMode(1u), "dev ioctls");

    {
        ScopedWakeHold hold(*dev);
        expect(dev->wakeHeld(), "wake held");
    }
    expect(!dev->wakeHeld(), "ScopedWakeHold releases WAKE_HOLD(0)");
    expect(fix.wakeHoldHistory.size() == 2 && fix.wakeHoldHistory[0] && !fix.wakeHoldHistory[1],
           "wake hold history 1 then 0");

    fix.pushEvent(kSilfpEventScreenOff);
    fix.pushEvent(kSilfpEventIrq);
    uint8_t ev = 0;
    expect(dev->waitEvent(500, ev) == DeviceWaitResult::kEvent && ev == kSilfpEventScreenOff,
           "event SCR_OFF");
    expect(dev->waitEvent(500, ev) == DeviceWaitResult::kEvent && ev == kSilfpEventIrq,
           "event IRQ");

    std::atomic<bool> started{false};
    DeviceWaitResult cancelRes = DeviceWaitResult::kError;
    auto t0 = std::chrono::steady_clock::now();
    std::thread waiter([&] {
        started.store(true, std::memory_order_release);
        uint8_t outEv = 0;
        cancelRes = dev->waitEvent(-1, outEv);
    });
    while (!started.load(std::memory_order_acquire)) {
        std::this_thread::yield();
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(15));
    t0 = std::chrono::steady_clock::now();
    dev->signalCancel();
    waiter.join();
    const auto elapsedMs = std::chrono::duration_cast<std::chrono::milliseconds>(
                                   std::chrono::steady_clock::now() - t0)
                                   .count();
    expect(cancelRes == DeviceWaitResult::kCanceled, "instant cancel result");
    expect(elapsedMs < 200, "instant cancel latency < 200ms");
}

void testSileadTaProtocolAllCommandsAndTplStore() {
    MockTeecTransport mock;
    SyntheticTaState st;
    st.feature = kSileadFeatStoreNormal | kSileadFeatTplUpdate;
    st.tplMaxSize = 0u;
    mock.handler = [&](uint32_t cmdId, TeecOperation& op) { return st.handle(cmdId, op); };

    SileadTaProtocol ta(mock);
    expect(ta.openSession(), "ta openSession");
    expect(mock.openedUuid.timeLow == 0x511ead0au, "ta uuid");

    std::array<uint8_t, 48> cfg{};
    cfg[0] = 0x00u;
    cfg[1] = 0x08u;
    cfg[2] = 0x64u;
    cfg[3] = 0x00u;
    cfg[4] = 0x80u;
    cfg[5] = 0x84u;
    cfg[6] = 0x1eu;
    cfg[7] = 0x00u;
    std::memcpy(cfg.data() + 8, "/dev/spidev1.0", 14);
    cfg[25] = 0x03u;
    cfg[26] = 0x04u;
    cfg[28] = 0x78u;
    cfg[29] = 0x56u;
    cfg[30] = 0x34u;
    cfg[31] = 0x12u;

    TaInitInfo initInfo{};
    expect(ta.init(cfg, initInfo) == 0, "INIT");
    expect(initInfo.chipId == st.chipId && initInfo.subId == st.subId &&
                   initInfo.vid == st.vid && initInfo.flag == 1u,
           "INIT decoded");

    TaInit2Info init2Info{};
    expect(ta.init2(init2Info) == 0, "INIT2");
    expect(init2Info.feature == st.feature && init2Info.tplMaxSize == kSileadDefaultTplMaxSize,
           "INIT2 default tplMaxSize");

    uint8_t cfgData[8] = {1, 2, 3, 4, 5, 6, 7, 8};
    expect(ta.updateCfg(cfgData, sizeof(cfgData)) == 0, "UPDATE_CFG");
    std::vector<uint8_t> gotCfg;
    expect(ta.getConfig(gotCfg, 64u) == 0, "GET_CONFIG");

    TaVersions vers{};
    expect(ta.getVersions(vers) == 0 && vers.taVer == st.taVer && vers.algoVer == st.algoVer,
           "GET_VERSIONS");
    TaChipId chip{};
    expect(ta.getChipId(chip) == 0 && chip.chipId == st.chipId && chip.subId == st.subId,
           "GET_CHIPID");
    expect(ta.setLogMode(1u, 2u) == 0, "SET_LOG_MODE");
    expect(ta.modeDownload(kSileadModeWaitDown, 1u) == 0, "MODE_DOWNLOAD");
    expect(ta.checkEsd() == 0, "CHECK_ESD");
    TaFingerStatus fs{};
    expect(ta.getFingerStatus(fs) == 0, "GET_FINGER_STATUS");
    TaOtpInfo otp{};
    expect(ta.getOtp(otp) == 0 && otp.word0 == 0x11111111u && otp.word2 == 0x33333333u,
           "GET_OTP");
    expect(ta.calibrate(nullptr) == 0, "CALIBRATE nullptr");
    expect(ta.calibrate2() == 0, "CALIBRATE2");

    uint64_t ch = 0;
    expect(ta.loadEnrollChallenge(ch) == 0 && ch == st.enrollChallenge, "LOAD_ENROLL_CHALLENGE");
    expect(ta.setEnrollChallenge() == 0, "SET_ENROLL_CHALLENGE");
    std::array<uint8_t, kSileadHatSize> hat{};
    hat[1] = 0x55u;
    expect(ta.verifyEnrollChallenge(hat) == 0, "VERIFY_ENROLL_CHALLENGE");
    uint32_t enrollNum = 0;
    expect(ta.getEnrollNum(enrollNum) == 0 && enrollNum == 3u, "GET_ENROLL_NUM");
    expect(ta.enrollStart() == 0, "ENROLL_START");
    expect(ta.captureImg(1u, 0u) == 0, "CAPTURE_IMG");
    uint32_t rem = 99;
    expect(ta.enrollStep(rem) == 0 && rem == 2u, "ENROLL_STEP");
    uint32_t fid = 0;
    expect(ta.enrollEnd(0, fid) == 0 && fid == 0x7f000101u, "ENROLL_END");

    expect(ta.authStart() == 0, "AUTH_START");
    st.authMatchFid = fid;
    TaAuthStepResult authRes{};
    expect(ta.authStep(0x0102030405060708ull, 0u, 0u, authRes) == 0 && authRes.fid == fid,
           "AUTH_STEP");
    expect(ta.authEnd() == 0, "AUTH_END");

    uint64_t rawAuthId = 0;
    expect(ta.loadAuthId(rawAuthId) == 0 && rawAuthId == st.taAuthId, "LOAD_AUTH_ID");
    hat.fill(0u);
    hat[1] = 0x77u;
    expect(ta.getAuthObj(hat) == 0 && hat[37] == 0xa0u && st.lastGetAuthObjIn[1] == 0x77u,
           "GET_AUTH_OBJ dir=2 INOUT");

    expect(ta.setGid(0u) == 0 && st.lastGid == 0u && st.lastGidMagic == kSileadSetGidMagic,
           "SET_GID magic 0xfdca");
    expect(ta.loadUserDb("/data/vendor_de/0/fpdata") == 0, "LOAD_USER_DB");
    int32_t dbCount = 0;
    expect(ta.getDbCount(dbCount) == 1 && dbCount == 1, "GET_DB_COUNT");
    std::vector<uint32_t> fids;
    expect(ta.getFingerprints(fids, 10u) == 1 && fids.size() == 1 && fids[0] == fid,
           "GET_FINGERPRINTS");
    expect(ta.loadTemplate(fid, cfgData, sizeof(cfgData)) == 0, "LOAD_TEMPLATE");
    std::vector<uint8_t> savedTpl;
    expect(ta.saveTemplate(savedTpl, 1024u) == 0 && savedTpl == st.pendingSaveTpl, "SAVE_TEMPLATE");
    std::vector<uint8_t> updTpl;
    uint32_t updFid = 0;
    expect(ta.updateTemplate(updTpl, updFid, 1024u) == 0 && updFid == fid &&
                   updTpl == st.pendingUpdateTpl,
           "UPDATE_TEMPLATE");
    expect(ta.sendCmdWithBuf(kSileadSubCmdPostInit, nullptr, 0u) == 0, "SEND_CMD_WITH_BUF");
    uint32_t subBuf = 0;
    uint32_t subLen = sizeof(subBuf);
    expect(ta.sendCmdWithBufGet(kSileadSubCmdNarrowMode, reinterpret_cast<uint8_t*>(&subBuf),
                                subLen) == 0,
           "SEND_CMD_WITH_BUF_GET");
    expect(ta.fpRemove(fid) == 0, "FP_REMOVE");
    ta.closeSession();

    bool sawInitPacked = false;
    bool sawInit2Tag = false;
    bool sawModeCharge = false;
    for (const auto& c : mock.calls) {
        if (c.cmd == static_cast<uint32_t>(SileadTaCmd::kInit)) {
            expect(c.p0a == 0x00080064u && c.p0b == 0x001e8480u &&
                           c.p1a == 0x00030002u && c.p1b == 0x12345678u,
                   "INIT exact v1..v4 packing");
            sawInitPacked = true;
        }
        if (c.cmd == static_cast<uint32_t>(SileadTaCmd::kInit2)) {
            expect(c.bufIn.size() == 9u && std::memcmp(c.bufIn.data(), "silead@fp", 9) == 0,
                   "INIT2 exact tag silead@fp");
            sawInit2Tag = true;
        }
        if (c.cmd == static_cast<uint32_t>(SileadTaCmd::kModeDownload) && c.p0a == 0x0101u) {
            sawModeCharge = true;
        }
    }
    expect(sawInitPacked && sawInit2Tag && sawModeCharge, "verified packed wire calls");

    std::vector<uint8_t> large(70000, 0x01u);
    const uint32_t csLarge = SileadTplStore::calcChecksum(large.data(), large.size());
    expect(csLarge == static_cast<uint32_t>(~0x1171u), "checksum carry-fold + ~32-bit");

    TempDir tmp;
    SileadTplStore store;
    store.setPath(tmp.path);
    uint32_t newFid = 0u;
    const std::vector<uint8_t> tpl1 = {1, 2, 3, 4, 5, 6, 7, 8, 9};
    expect(store.saveTemplate(tpl1.data(), static_cast<uint32_t>(tpl1.size()),
                              0xabcdef0123456789ull, newFid) == 0,
           "store saveTemplate");
    expect(newFid >= 0x7f000000u, "generated fid range");
    const uint64_t dbId1 = store.loadDbId();
    expect(dbId1 != 0u, "non-zero dbId");

    SileadTplStore reloaded;
    reloaded.setPath(tmp.path);
    const auto ids = reloaded.getIdList(true);
    expect(ids.size() == 1 && ids[0] == newFid, "reloaded id list");
    expect(reloaded.loadDbId() == dbId1, "reloaded dbId");
    expect(reloaded.getSecId(newFid) == 0xabcdef0123456789ull, "reloaded secId");
    std::vector<uint8_t> loadedTpl;
    expect(reloaded.loadTemplate(newFid, loadedTpl, 1024u) == static_cast<int32_t>(tpl1.size()),
           "reloaded loadTemplate");
    expect(loadedTpl == tpl1, "reloaded tpl bytes");

    const std::vector<uint8_t> tpl2 = {9, 8, 7, 6, 5, 4, 3, 2, 1, 0xaa};
    expect(reloaded.updateTemplate(newFid, tpl2.data(), static_cast<uint32_t>(tpl2.size())) ==
                   static_cast<int32_t>(tpl2.size()),
           "updateTemplate");
    expect(reloaded.loadTemplate(newFid, loadedTpl, 1024u) == static_cast<int32_t>(tpl2.size()) &&
                   loadedTpl == tpl2,
           "updated tpl bytes");

    char fname[64]{};
    std::snprintf(fname, sizeof(fname), "f%d.dat", static_cast<int32_t>(newFid));
    {
        std::ofstream corrupt(tmp.path + "/" + fname, std::ios::binary | std::ios::trunc);
        const uint8_t bad[10] = {0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff};
        corrupt.write(reinterpret_cast<const char*>(bad), sizeof(bad));
    }
    for (int i = 0; i < 5; ++i) {
        expect(reloaded.loadTemplate(newFid, loadedTpl, 1024u) == kSlErrStoOp,
               "corrupt tpl fails checksum");
    }
    expect(reloaded.getIdList(true).empty(), "corrupt tpl auto-removed after 5 failures");

    {
        TempDir countTmp;
        SileadTplStore counted;
        counted.setPath(countTmp.path);
        expect(counted.countTemplates() == 0u, "countTemplates empty store");

        const std::vector<uint8_t> tplA = {1, 1, 2, 3, 5, 8};
        const std::vector<uint8_t> tplB = {2, 7, 1, 8, 2, 8};
        uint32_t fidA = 0u;
        uint32_t fidB = 0u;
        expect(counted.saveTemplate(tplA.data(), static_cast<uint32_t>(tplA.size()),
                                    0x1111222233334444ull, fidA) == 0,
               "countTemplates saveTemplate A");
        expect(counted.countTemplates() == 1u, "countTemplates after first enrollment");
        expect(counted.saveTemplate(tplB.data(), static_cast<uint32_t>(tplB.size()),
                                    0x1111222233334444ull, fidB) == 0,
               "countTemplates saveTemplate B");
        expect(counted.countTemplates() == 2u, "countTemplates after second enrollment");

        expect(counted.removeTemplate(fidA) == 0, "countTemplates removeTemplate A");
        expect(counted.countTemplates() == 1u, "countTemplates after partial removal");
        expect(counted.getPrimarySecId() == 0x1111222233334444ull,
               "primary secId survives partial removal");

        expect(counted.removeTemplate(fidB) == 0, "countTemplates removeTemplate B");
        expect(counted.countTemplates() == 0u, "countTemplates reaches zero");
        expect(counted.getPrimarySecId() == 0u, "primary secId cleared at zero templates");

        SileadTplStore countedReload;
        countedReload.setPath(countTmp.path);
        expect(countedReload.countTemplates() == 0u, "countTemplates zero after reload");
    }

    TempDir legacyTmp;
    LegacyTplIndex legacy{};
    TplEntry legEntry{};
    legEntry.fid = 0x7f000042u;
    legEntry.size = 4u;
    std::snprintf(legEntry.filename, sizeof(legEntry.filename), "f%d.dat",
                  static_cast<int32_t>(0x7f000042u));
    const uint8_t legData[4] = {0x10, 0x20, 0x30, 0x40};
    legEntry.checksum = SileadTplStore::calcChecksum(legData, 4u);
    legEntry.secId = 0x5555666677778888ull;
    std::memcpy(legacy.entries, &legEntry, sizeof(legEntry));
    legacy.count = 1u;
    legacy.initialized = 1u;
    legacy.checksum = SileadTplStore::calcChecksum(reinterpret_cast<const uint8_t*>(&legacy),
                                                   offsetof(LegacyTplIndex, checksum));
    {
        std::ofstream f(legacyTmp.path + "/silead.tpl", std::ios::binary);
        f.write(reinterpret_cast<const char*>(&legacy), sizeof(legacy));
    }
    {
        std::ofstream f(legacyTmp.path + "/" + legEntry.filename, std::ios::binary);
        f.write(reinterpret_cast<const char*>(legData), sizeof(legData));
    }
    SileadTplStore upgraded;
    upgraded.setPath(legacyTmp.path);
    const auto legIds = upgraded.getIdList(true);
    expect(legIds.size() == 1 && legIds[0] == 0x7f000042u, "legacy 972B upgraded");
    expect(upgraded.loadDbId() != 0u, "upgraded dbId generated");
    expect(std::filesystem::file_size(legacyTmp.path + "/silead.tpl") == sizeof(TplIndex),
           "upgraded file size 1016B");
}

void testSileadBackendFullLifecycle(bool storeNormal) {
    TempDir tmp;
    const std::string storeDir = tmp.path + "/fpdata";
    const std::string calDir = tmp.path + "/cal";
    const std::string battFile = tmp.path + "/batt";
    const std::string lockoutDir = tmp.path + "/lockout";
    std::filesystem::create_directories(storeDir);
    std::filesystem::create_directories(calDir);
    std::filesystem::create_directories(lockoutDir);
    {
        std::ofstream f(battFile);
        f << "Discharging\n";
    }

    PipeDeviceFixture devFix(battFile);
    SyntheticTaState taState;
    taState.feature = storeNormal ? (kSileadFeatStoreNormal | kSileadFeatTplUpdate) : 0u;
    taState.enrollStepsTotal = 3u;
    taState.esdInjectOnce = true;

    auto transport = std::make_unique<MockTeecTransport>();
    transport->handler = [&](uint32_t cmdId, TeecOperation& op) {
        return taState.handle(cmdId, op);
    };
    auto device = devFix.makeDevice();
    auto* rawDevice = device.get();

    SileadBackend backend(std::move(transport), std::move(device), calDir);
    backend.setRetryDelayMs(5);
    expect(backend.initialize(), "backend initialize");
    expect(backend.isStoreNormal() == storeNormal, "storeNormal flag");
    expect(!rawDevice->wakeHeld(), "idle after init has WAKE_HOLD(0)");
    expect(backend.setActiveGroup(0u, storeDir) == 0, "setActiveGroup");

    expect(backend.preEnroll() == taState.enrollChallenge, "preEnroll");
    expect(backend.postEnroll() == 0, "postEnroll");

    std::mutex cbLock;
    std::condition_variable cbCv;
    std::vector<std::pair<uint32_t, uint32_t>> enrollEvents;
    std::vector<std::pair<int32_t, int32_t>> acqEvents;
    std::vector<std::pair<int32_t, int32_t>> errEvents;
    std::vector<std::pair<uint32_t, std::array<uint8_t, kSileadHatSize>>> authEvents;
    std::vector<uint32_t> enumIds;
    std::vector<uint32_t> removedIds;
    bool enumDone = false;
    bool removeDone = false;

    auto lockout = std::make_shared<LockoutTracker>(0, lockoutDir);
    auto lockoutCb = std::make_shared<TestSessionCallback>();
    lockout->attach(lockoutCb);

    BackendCallbacks cbs;
    cbs.onAcquired = [&](int32_t info, int32_t vendor) {
        std::lock_guard<std::mutex> g(cbLock);
        acqEvents.emplace_back(info, vendor);
        cbCv.notify_all();
    };
    cbs.onEnrollProgress = [&](uint32_t fid, uint32_t rem) {
        std::lock_guard<std::mutex> g(cbLock);
        enrollEvents.emplace_back(fid, rem);
        cbCv.notify_all();
    };
    cbs.onAuthenticated = [&](uint32_t fid, const std::array<uint8_t, kSileadHatSize>& hat) {
        if (fid == 0u) {
            if (lockout->addFailedAttempt()) {
                backend.cancel();
                lockout->notifyLockout(lockoutCb);
            }
        } else {
            lockout->reset();
        }
        std::lock_guard<std::mutex> g(cbLock);
        authEvents.emplace_back(fid, hat);
        cbCv.notify_all();
    };
    cbs.onError = [&](int32_t err, int32_t vendor) {
        std::lock_guard<std::mutex> g(cbLock);
        errEvents.emplace_back(err, vendor);
        cbCv.notify_all();
    };
    cbs.onEnumerated = [&](const std::vector<uint32_t>& ids) {
        std::lock_guard<std::mutex> g(cbLock);
        enumIds = ids;
        enumDone = true;
        cbCv.notify_all();
    };
    cbs.onRemoved = [&](const std::vector<uint32_t>& ids) {
        std::lock_guard<std::mutex> g(cbLock);
        removedIds = ids;
        removeDone = true;
        cbCv.notify_all();
    };
    backend.setCallbacks(cbs);

    std::array<uint8_t, kSileadHatSize> enrollHat{};
    const uint64_t userSecId = 0x1122334455667788ull;
    std::memcpy(enrollHat.data() + 9, &userSecId, sizeof(userSecId));

    taState.acceptChallengeHat = false;
    expect(backend.enroll(enrollHat, 0u, 30u) == kSlErrInvalidChallenge, "bad HAT rejected");
    expect(!errEvents.empty() && errEvents.back().first == kHalErrorUnableToProcess,
           "bad HAT emits UNABLE_TO_PROCESS");
    errEvents.clear();
    taState.acceptChallengeHat = true;

    uint32_t irqSeq = devFix.currentArmedIrqCount();
    auto pushArmedIrq = [&]() {
        ++irqSeq;
        expect(devFix.waitArmedIrqCount(irqSeq), "irq armed");
        devFix.pushEvent(kSilfpEventIrq);
    };

    taState.nextEnrollStepRc = kSlErrSameArea;
    expect(backend.enroll(enrollHat, 0u, 30u) == 0, "enroll start");

    for (int i = 0; i < 8; ++i) {
        pushArmedIrq();
    }

    {
        std::unique_lock<std::mutex> ul(cbLock);
        const bool ok = cbCv.wait_for(ul, std::chrono::seconds(3), [&] {
            return !enrollEvents.empty() && enrollEvents.back().second == 0u;
        });
        expect(ok, "enroll completed");
    }

    const uint32_t enrolledFid = enrollEvents.back().first;
    expect(enrolledFid >= kSileadMinValidFid, "enrolled fid valid");
    expect(!rawDevice->wakeHeld(), "WAKE_HOLD(0) after enroll");

    bool sawSameAreaVendor = false;
    for (const auto& e : acqEvents) {
        if (e.first == kHalAcquiredVendor && e.second == kHalVendorSameArea) {
            sawSameAreaVendor = true;
        }
    }
    expect(sawSameAreaVendor, "same-area mapped to vendor 1006");

    const uint64_t authId = backend.getAuthenticatorId();
    expect(authId != 0u, "authenticatorId non-zero");

    enumDone = false;
    expect(backend.enumerate() == 0, "enumerate");
    expect(enumDone && enumIds.size() == 1 && enumIds[0] == enrolledFid, "enumerate finds fid");

    taState.authMatchFid = enrolledFid;
    taState.nextAuthStepRc = kSlSuccess;
    const uint64_t opId = 0xfeedfacecafebeefull;
    expect(backend.authenticate(opId, 0u) == 0, "authenticate start");
    ++irqSeq;
    expect(devFix.waitArmedIrqCount(irqSeq), "auth irq armed");
    devFix.pushEvent(kSilfpEventScreenOff);
    for (int i = 0; i < 200 && backend.isScreenOn(); ++i) {
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    expect(!backend.isScreenOn(), "screen off observed");
    expect(!rawDevice->wakeHeld(), "WAKE_HOLD(0) during screen-off wait");
    uint32_t idleBeforeAuth = taState.currentIdleEnterCount();
    devFix.pushEvent(kSilfpEventIrq);
    {
        std::unique_lock<std::mutex> ul(cbLock);
        const bool ok = cbCv.wait_for(ul, std::chrono::seconds(3), [&] {
            return !authEvents.empty();
        });
        expect(ok, "auth matched");
    }
    ++irqSeq;
    expect(devFix.waitArmedIrqCount(irqSeq), "post-match finger-up irq armed");
    devFix.pushEvent(kSilfpEventIrq);
    expect(taState.waitIdleEnterCount(idleBeforeAuth + 1u), "auth post-match idle enter");
    expect(authEvents.back().first == enrolledFid, "matched fid");
    const auto& signedHat = authEvents.back().second;
    uint64_t gotChallenge = 0;
    uint64_t gotAuthId = 0;
    std::memcpy(&gotChallenge, signedHat.data() + 1, 8);
    std::memcpy(&gotAuthId, signedHat.data() + 17, 8);
    expect(gotChallenge == opId, "HAT challenge == opId");
    expect(gotAuthId == authId, "HAT authenticatorId == swapped authId");
    expect(signedHat[28] == 2u, "HAT authenticatorType == be32(2)");
    expect(signedHat[37] == 0xa0u && signedHat[68] == 0xbfu, "HAT TA-signed MAC intact");

    if (storeNormal) {
        SileadTplStore verifyUpd;
        verifyUpd.setPath(storeDir);
        std::vector<uint8_t> diskTpl;
        expect(verifyUpd.loadTemplate(enrolledFid, diskTpl, 4096u) ==
                       static_cast<int32_t>(taState.pendingUpdateTpl.size()),
               "UPDATE_TEMPLATE persisted to disk");
        expect(diskTpl == taState.pendingUpdateTpl, "updated tpl content on disk");
    }

    errEvents.clear();
    const uint32_t pwdnBeforeCancel = taState.currentPwdnNotifyCount();
    expect(backend.authenticate(opId, 0u) == 0, "auth for mid-op cancel");
    ++irqSeq;
    expect(devFix.waitArmedIrqCount(irqSeq), "cancel auth irq armed");
    const auto cancelT0 = std::chrono::steady_clock::now();
    expect(backend.cancel() == 0, "cancel mid-op");
    {
        std::unique_lock<std::mutex> ul(cbLock);
        const bool ok = cbCv.wait_for(ul, std::chrono::seconds(2), [&] {
            return !errEvents.empty() && errEvents.back().first == kHalErrorCanceled;
        });
        expect(ok, "cancel emitted CANCELED");
    }
    const auto cancelElapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
                                       std::chrono::steady_clock::now() - cancelT0)
                                       .count();
    expect(cancelElapsed < 300, "cancel mid-op fast");
    expect(!rawDevice->wakeHeld(), "WAKE_HOLD(0) after cancel");
    expect(taState.waitPwdnNotifyCount(pwdnBeforeCancel + 1u),
           "enterIdleState transitions sensor to idle after cancel");
    {
        std::lock_guard<std::mutex> g(taState.lock);
        expect(taState.lastPwdnPayload.size() == 1u && taState.lastPwdnPayload[0] == 0u,
               "PWDN_NOTIFY payload is single zero byte");
    }

    authEvents.clear();
    errEvents.clear();
    taState.nextAuthStepRc = kSlErrAuthMismatch;
    expect(backend.authenticate(opId, 0u) == 0, "auth mismatch lockout loop");
    for (int i = 0; i < 5; ++i) {
        pushArmedIrq();
        if (i < 4) pushArmedIrq();
    }
    {
        std::unique_lock<std::mutex> ul(cbLock);
        const bool ok = cbCv.wait_for(ul, std::chrono::seconds(3), [&] {
            return authEvents.size() >= 5;
        });
        expect(ok, "5 auth mismatches received");
    }
    expect(lockoutCb->timed.load() > 0, "5 mismatches triggered timed lockout");

    LockoutStore verifyStore(0, lockoutDir);
    LockoutStore::State persisted{};
    expect(verifyStore.load(persisted) && persisted.failed == 5u && persisted.deadlineMs != 0,
           "lockout persisted across direct backend failures");

    removeDone = false;
    expect(backend.remove(enrolledFid) == 0, "remove enrolled fid");
    expect(removeDone && removedIds.size() == 1 && removedIds[0] == enrolledFid,
           "removed callback fired");

    enumDone = false;
    expect(backend.enumerate() == 0, "enumerate after remove");
    expect(enumDone && enumIds.empty(), "empty after remove");

    backend.shutdown();
    expect(!rawDevice->wakeHeld(), "WAKE_HOLD(0) after shutdown");
}

void testTkTeecOpenSessionFailureNeverClosesFd0() {
    std::vector<int> closedFds;
    bool sawInitFdSessNeg1 = false;

    TkIoOps ops;
    ops.openFn = [](const char*, int) -> int { return 200; };
    ops.closeFn = [&](int fd) -> int {
        closedFds.push_back(fd);
        expect(fd != 0, "fd 0 must never be closed");
        return 0;
    };
    ops.ioctlFn = [&](int, unsigned long req, void* arg) -> int {
        if (req == kTeeQueryDrvFeatureIoc) {
            *static_cast<uint32_t*>(arg) = 0u;
            return 0;
        }
        if (req == kTeeOpenSessionIoc) {
            auto* cmd = static_cast<TeeCmdIo*>(arg);
            sawInitFdSessNeg1 = (cmd->fdSess == -1);
            cmd->fdSess = 0;
            return -1;
        }
        return -1;
    };
    ops.mmapFn = [](size_t, int) -> void* { return nullptr; };
    ops.munmapFn = [](void*, size_t) {};

    TkTeecClient client("/dev/tkcoredrv", ops);
    expect(!client.openSession(kSileadTaUuid), "failed openSession ioctl returns false");
    expect(sawInitFdSessNeg1, "openSession initializes cmd.fdSess to -1");
    expect(closedFds.size() == 1 && closedFds[0] == 200,
           "failed openSession ioctl closes only ctx fd");

    closedFds.clear();
    ops.ioctlFn = [&](int, unsigned long req, void* arg) -> int {
        if (req == kTeeQueryDrvFeatureIoc) {
            *static_cast<uint32_t*>(arg) = 0u;
            return 0;
        }
        if (req == kTeeOpenSessionIoc) {
            auto* cmd = static_cast<TeeCmdIo*>(arg);
            cmd->fdSess = 201;
            cmd->err = kTeecErrorGeneric;
            cmd->origin = kTeecOriginTee;
            return 0;
        }
        return -1;
    };
    TkTeecClient client2("/dev/tkcoredrv", ops);
    expect(!client2.openSession(kSileadTaUuid), "TA-error openSession returns false");
    expect(closedFds.size() == 2 && closedFds[0] == 201 && closedFds[1] == 200,
           "TA-error openSession with valid fdSess closes both sess and ctx");
}

void testSileadBackendR2Fixes() {
    TempDir tmp;
    const std::string storeDir = tmp.path + "/fpdata";
    const std::string calDir = tmp.path + "/cal";
    const std::string battFile = tmp.path + "/batt";
    std::filesystem::create_directories(storeDir);
    std::filesystem::create_directories(calDir);
    {
        std::ofstream f(battFile);
        f << "Discharging\n";
    }

    PipeDeviceFixture devFix(battFile);
    SyntheticTaState taState;
    taState.feature = kSileadFeatStoreNormal | kSileadFeatTplUpdate;
    taState.authMatchFid = 0x7f000201u;

    auto transport = std::make_unique<MockTeecTransport>();
    transport->handler = [&](uint32_t cmdId, TeecOperation& op) {
        return taState.handle(cmdId, op);
    };
    auto device = devFix.makeDevice();

    SileadBackend backend(std::move(transport), std::move(device), calDir);
    expect(backend.initialize(), "r2 backend initialize");
    expect(backend.setActiveGroup(0u, storeDir) == 0, "r2 setActiveGroup");

    const uint64_t initialAuthId = backend.getAuthenticatorId();
    expect(initialAuthId != 0u, "r2 initial authId non-zero");
    const uint64_t rotatedAuthId = backend.invalidateAuthenticatorId();
    expect(rotatedAuthId != 0u && rotatedAuthId != initialAuthId,
           "invalidateAuthenticatorId rotates to new non-zero ID");
    expect(backend.getAuthenticatorId() == rotatedAuthId,
           "getAuthenticatorId reflects rotated ID");
    SileadTplStore verifyReload;
    verifyReload.setPath(storeDir);
    expect(SileadTplStore::bswap64(verifyReload.loadDbId()) == rotatedAuthId,
           "rotated dbId persisted to silead.tpl");

    std::mutex cbLock;
    std::condition_variable cbCv;
    std::vector<std::pair<int32_t, int32_t>> errEvents;
    std::vector<std::pair<uint32_t, std::array<uint8_t, kSileadHatSize>>> authEvents;

    BackendCallbacks cbs;
    cbs.onAuthenticated = [&](uint32_t fid, const std::array<uint8_t, kSileadHatSize>& hat) {
        std::lock_guard<std::mutex> g(cbLock);
        authEvents.emplace_back(fid, hat);
        cbCv.notify_all();
    };
    cbs.onError = [&](int32_t err, int32_t vendor) {
        std::lock_guard<std::mutex> g(cbLock);
        errEvents.emplace_back(err, vendor);
        cbCv.notify_all();
    };
    backend.setCallbacks(cbs);

    taState.fakeFingerEsdOnce = true;
    taState.getAuthObjRc = 0;
    taState.zeroAuthObjMac = false;
    uint32_t irqSeq = devFix.currentArmedIrqCount();
    uint32_t enSeq = devFix.currentEnableIrqCount();
    expect(backend.authenticate(0x12345678ull, 0u) == 0, "fake-finger retry auth start");
    ++irqSeq;
    expect(devFix.waitArmedIrqCount(irqSeq), "fake-finger first irq armed");
    enSeq = devFix.currentEnableIrqCount();
    devFix.pushEvent(kSilfpEventIrq);
    expect(devFix.waitEnableIrqCount(enSeq + 1u),
           "fake-finger checkEsd re-enables IRQ instead of aborting");
    const uint32_t pwdnBeforeFake = taState.currentPwdnNotifyCount();
    devFix.pushEvent(kSilfpEventIrq);
    {
        std::unique_lock<std::mutex> ul(cbLock);
        const bool ok = cbCv.wait_for(ul, std::chrono::seconds(3), [&] {
            return !authEvents.empty() || !errEvents.empty();
        });
        expect(ok, "fake-finger retry completed");
    }
    ++irqSeq;
    expect(devFix.waitArmedIrqCount(irqSeq), "fake-finger post-match waitFingerUp irq armed");
    devFix.pushEvent(kSilfpEventIrq);
    expect(taState.waitPwdnNotifyCount(pwdnBeforeFake + 1u), "fake-finger idle pwdn notify");
    expect(errEvents.empty(), "fake-finger retry emitted no fatal error");
    expect(authEvents.size() == 1 && authEvents[0].first == taState.authMatchFid,
           "fake-finger retry matched on next IRQ");

    authEvents.clear();
    errEvents.clear();
    taState.getAuthObjRc = kSlErrTaOp;
    irqSeq = devFix.currentArmedIrqCount();
    expect(backend.authenticate(0x22345678ull, 0u) == 0, "getAuthObj fail auth start");
    ++irqSeq;
    expect(devFix.waitArmedIrqCount(irqSeq), "getAuthObj fail irq armed");
    devFix.pushEvent(kSilfpEventIrq);
    {
        std::unique_lock<std::mutex> ul(cbLock);
        const bool ok = cbCv.wait_for(ul, std::chrono::seconds(3), [&] {
            return !authEvents.empty() || !errEvents.empty();
        });
        expect(ok, "getAuthObj fail completed");
    }
    expect(authEvents.empty(), "getAuthObj error must not emit onAuthenticated");
    expect(errEvents.size() == 1 && errEvents[0].first == kHalErrorUnableToProcess,
           "getAuthObj error emits UNABLE_TO_PROCESS");

    authEvents.clear();
    errEvents.clear();
    taState.getAuthObjRc = 0;
    taState.zeroAuthObjMac = true;
    irqSeq = devFix.currentArmedIrqCount();
    expect(backend.authenticate(0x32345678ull, 0u) == 0, "zero-MAC HAT auth start");
    ++irqSeq;
    expect(devFix.waitArmedIrqCount(irqSeq), "zero-MAC HAT irq armed");
    devFix.pushEvent(kSilfpEventIrq);
    {
        std::unique_lock<std::mutex> ul(cbLock);
        const bool ok = cbCv.wait_for(ul, std::chrono::seconds(3), [&] {
            return !authEvents.empty() || !errEvents.empty();
        });
        expect(ok, "zero-MAC HAT completed");
    }
    expect(authEvents.empty(), "zero-MAC HAT must not emit onAuthenticated");
    expect(errEvents.size() == 1 && errEvents[0].first == kHalErrorUnableToProcess,
           "zero-MAC HAT emits UNABLE_TO_PROCESS");

    backend.shutdown();

    TempDir syncTmp;
    const std::string syncStoreDir = syncTmp.path + "/fpdata";
    std::filesystem::create_directories(syncStoreDir);
    SileadTplStore preSeed;
    preSeed.setPath(syncStoreDir);
    uint32_t existingFid = 0x7f000333u;
    const uint8_t existingBytes[4] = {0xaa, 0xbb, 0xcc, 0xdd};
    expect(preSeed.saveTemplate(existingBytes, sizeof(existingBytes), 1u, existingFid) == 0,
           "pre-seed duplicate fid");

    PipeDeviceFixture syncDevFix(battFile);
    SyntheticTaState syncTa;
    syncTa.feature = kSileadFeatStoreNormal;
    syncTa.syncPullFid = existingFid;
    auto syncTransport = std::make_unique<MockTeecTransport>();
    syncTransport->handler = [&](uint32_t cmdId, TeecOperation& op) {
        return syncTa.handle(cmdId, op);
    };
    SileadBackend syncBackend(std::move(syncTransport), syncDevFix.makeDevice(), calDir);
    expect(syncBackend.initialize(), "sync backend initialize");
    expect(syncBackend.setActiveGroup(0u, syncStoreDir) == 0, "sync setActiveGroup");
    expect(syncTa.syncAckCount == 0u,
           "syncTaTemplatesToRee must not ACK TA when saveTemplate fails");
    syncBackend.shutdown();

    RemovalBatch batch;
    std::mutex rmLock;
    std::condition_variable rmCv;
    bool rmCompleted = false;
    std::vector<int32_t> rmOut;
    std::vector<int32_t> rmDispatched;
    expect(batch.start(
                   {101, 102},
                   [&](int32_t id) {
                       std::lock_guard<std::mutex> g(rmLock);
                       rmDispatched.push_back(id);
                       rmCv.notify_all();
                       return true;
                   },
                   [&](const std::vector<int32_t>& ids) {
                       std::lock_guard<std::mutex> g(rmLock);
                       rmOut = ids;
                       rmCompleted = true;
                       rmCv.notify_all();
                   }),
           "removal batch start");
    {
        std::unique_lock<std::mutex> ul(rmLock);
        expect(rmCv.wait_for(ul, std::chrono::seconds(2), [&] { return rmDispatched.size() == 1; }),
               "first removal dispatched");
    }
    const int32_t unrelatedErr = kHalErrorCanceled;
    if (unrelatedErr == kHalErrorUnableToRemove) {
        batch.fail();
    }
    batch.result(101, 0u);
    {
        std::unique_lock<std::mutex> ul(rmLock);
        expect(rmCv.wait_for(ul, std::chrono::seconds(2), [&] { return rmDispatched.size() == 2; }),
               "second removal dispatched after unrelated CANCELED error");
    }
    batch.result(102, 0u);
    {
        std::unique_lock<std::mutex> ul(rmLock);
        expect(rmCv.wait_for(ul, std::chrono::seconds(2), [&] { return rmCompleted; }),
               "removal batch completed");
    }
    expect(rmOut.size() == 2 && rmOut[0] == 101 && rmOut[1] == 102,
           "both templates removed without premature abort");
}

void testFix1AuthOrderPositiveHatAndTplUpd() {
    TempDir tmp;
    const std::string storeDir = tmp.path + "/fpdata";
    const std::string calDir = tmp.path + "/cal";
    const std::string battFile = tmp.path + "/batt";
    std::filesystem::create_directories(storeDir);
    std::filesystem::create_directories(calDir);
    {
        std::ofstream f(battFile);
        f << "Discharging\n";
    }

    SileadTplStore seed;
    seed.setPath(storeDir);
    uint32_t fid = 0x7f000501u;
    const std::vector<uint8_t> initTpl = {1, 2, 3, 4, 5, 6};
    expect(seed.saveTemplate(initTpl.data(), static_cast<uint32_t>(initTpl.size()),
                             0x1122334455667788ull, fid) == 0,
           "fix1 seed tpl");

    PipeDeviceFixture devFix(battFile);
    SyntheticTaState taState;
    taState.feature = kSileadFeatStoreNormal | kSileadFeatTplUpdate;
    taState.authMatchFid = fid;
    taState.getAuthObjRc = static_cast<int32_t>(kSileadHatSize);

    auto transport = std::make_unique<MockTeecTransport>();
    transport->handler = [&](uint32_t cmdId, TeecOperation& op) {
        return taState.handle(cmdId, op);
    };
    SileadBackend backend(std::move(transport), devFix.makeDevice(), calDir);
    expect(backend.initialize(), "fix1 init");
    expect(backend.setActiveGroup(0u, storeDir) == 0, "fix1 setActiveGroup");

    std::mutex cbLock;
    std::condition_variable cbCv;
    std::vector<uint32_t> authFids;
    std::vector<int32_t> errCodes;
    bool tplUpdNotRunYetAtCallback = false;
    bool updateTplNotRunYetAtCallback = false;
    bool authEndNotRunYetAtCallback = false;

    BackendCallbacks cbs;
    cbs.onAuthenticated = [&](uint32_t f, const std::array<uint8_t, kSileadHatSize>&) {
        {
            std::lock_guard<std::mutex> g(taState.lock);
            tplUpdNotRunYetAtCallback = (taState.authTplUpdCount == 0u);
            updateTplNotRunYetAtCallback = (taState.updateTemplateCount == 0u);
            authEndNotRunYetAtCallback = (taState.authEndCount == 0u);
            taState.eventLog.emplace_back("cb:onAuthenticated");
        }
        std::lock_guard<std::mutex> g(cbLock);
        authFids.push_back(f);
        cbCv.notify_all();
    };
    cbs.onError = [&](int32_t err, int32_t) {
        std::lock_guard<std::mutex> g(cbLock);
        errCodes.push_back(err);
        cbCv.notify_all();
    };
    backend.setCallbacks(cbs);

    {
        std::lock_guard<std::mutex> g(taState.lock);
        taState.eventLog.clear();
    }
    uint32_t irqSeq = devFix.currentArmedIrqCount();
    const uint32_t pwdnBefore = taState.currentPwdnNotifyCount();
    expect(backend.authenticate(0xaa55aa55ull, 0u) == 0, "fix1 auth start");
    ++irqSeq;
    expect(devFix.waitArmedIrqCount(irqSeq), "fix1 down irq armed");
    devFix.pushEvent(kSilfpEventIrq);
    {
        std::unique_lock<std::mutex> ul(cbLock);
        expect(cbCv.wait_for(ul, std::chrono::seconds(2), [&] { return !authFids.empty(); }),
               "fix1 positive hatRc accepted");
    }
    expect(authFids.size() == 1 && authFids[0] == fid, "fix1 matched fid");
    expect(tplUpdNotRunYetAtCallback && updateTplNotRunYetAtCallback && authEndNotRunYetAtCallback,
           "fix1 emitAuthenticated fires before 0x1011, 0x1e, and authEnd");

    ++irqSeq;
    expect(devFix.waitArmedIrqCount(irqSeq), "fix1 post-match finger-up irq armed");
    devFix.pushEvent(kSilfpEventIrq);
    expect(taState.waitPwdnNotifyCount(pwdnBefore + 1u), "fix1 idle pwdn notify");

    {
        std::lock_guard<std::mutex> g(taState.lock);
        auto idxOf = [&](const std::string& tag) -> size_t {
            for (size_t i = 0; i < taState.eventLog.size(); ++i) {
                if (taState.eventLog[i] == tag) return i;
            }
            return taState.eventLog.size();
        };
        const size_t iHat = idxOf("ta:getAuthObj");
        const size_t iEmit = idxOf("cb:onAuthenticated");
        const size_t iUpd1011 = idxOf("ta:0x1011");
        const size_t iUpd1e = idxOf("ta:updateTemplate");
        const size_t iAuthEnd = idxOf("ta:authEnd");
        const size_t iWaitUp = idxOf("ta:modeWaitUp");
        const size_t iPwdn = idxOf("ta:pwdnNotify");
        expect(iHat < iEmit && iEmit < iUpd1011 && iUpd1011 < iUpd1e && iUpd1e < iAuthEnd &&
                       iAuthEnd < iWaitUp && iWaitUp < iPwdn && iPwdn < taState.eventLog.size(),
               "fix1 exact order getAuthObj -> emitAuthenticated -> 0x1011 -> 0x1e -> authEnd -> waitUp -> pwdn");
        expect(taState.authEndCount == 1u, "fix1 authEnd called exactly once");
    }

    SileadTplStore verifyUpd;
    verifyUpd.setPath(storeDir);
    std::vector<uint8_t> diskTpl;
    expect(verifyUpd.loadTemplate(fid, diskTpl, 4096u) ==
                   static_cast<int32_t>(taState.pendingUpdateTpl.size()) &&
                   diskTpl == taState.pendingUpdateTpl,
           "fix1 updated tpl saved to disk");

    authFids.clear();
    errCodes.clear();
    taState.zeroAuthObjMac = true;
    taState.getAuthObjRc = static_cast<int32_t>(kSileadHatSize);
    const uint32_t authEndBefore = taState.authEndCount;
    expect(backend.authenticate(0xbb66bb66ull, 0u) == 0, "fix1 zero-mac auth");
    ++irqSeq;
    expect(devFix.waitArmedIrqCount(irqSeq), "fix1 zero-mac irq armed");
    devFix.pushEvent(kSilfpEventIrq);
    {
        std::unique_lock<std::mutex> ul(cbLock);
        expect(cbCv.wait_for(ul, std::chrono::seconds(2), [&] { return !errCodes.empty(); }),
               "fix1 zero-mac positive hatRc rejected");
    }
    expect(authFids.empty() && errCodes.back() == kHalErrorUnableToProcess,
           "fix1 zero-mac emits UNABLE_TO_PROCESS");
    expect(taState.authEndCount == authEndBefore + 1u, "fix1 authEnd called on rejected HAT");
    backend.shutdown();
}

void testFix2CalibrationFlagStateMachine() {
    TempDir tmp;
    const std::string battFile = tmp.path + "/batt";
    {
        std::ofstream f(battFile);
        f << "Discharging\n";
    }

    {
        const std::string storeDir = tmp.path + "/fpdata_irq";
        const std::string calDir = tmp.path + "/cal_irq";
        std::filesystem::create_directories(storeDir);
        std::filesystem::create_directories(calDir);

        PipeDeviceFixture devFix(battFile);
        SyntheticTaState taState;
        taState.feature = kSileadFeatCalEnable | kSileadFeatCal2Enable;
        taState.calibrateRc = kSlErrConfigInvalid;
        taState.authMatchFid = 0x7f000601u;

        auto transport = std::make_unique<MockTeecTransport>();
        transport->handler = [&](uint32_t cmdId, TeecOperation& op) {
            return taState.handle(cmdId, op);
        };
        SileadBackend backend(std::move(transport), devFix.makeDevice(), calDir);
        expect(backend.initialize(), "fix2a init");
        expect(taState.getConfigCount == 0u, "fix2a no save after calibrate=-1007 alone (flags=1)");
        expect(!std::filesystem::exists(calDir + "/fpconfig.dat"), "fix2a fpconfig not yet written");

        std::mutex cbLock;
        std::condition_variable cbCv;
        uint32_t authCount = 0u;
        uint32_t getCfgAtAuthCb = 99u;
        BackendCallbacks cbs;
        cbs.onAuthenticated = [&](uint32_t, const std::array<uint8_t, kSileadHatSize>&) {
            {
                std::lock_guard<std::mutex> g(taState.lock);
                getCfgAtAuthCb = taState.getConfigCount;
            }
            std::lock_guard<std::mutex> g(cbLock);
            ++authCount;
            cbCv.notify_all();
        };
        backend.setCallbacks(cbs);

        uint32_t irqSeq = devFix.currentArmedIrqCount();
        const uint32_t pwdnBefore = taState.currentPwdnNotifyCount();
        expect(backend.authenticate(0x101u, 0u) == 0, "fix2a auth1");
        ++irqSeq;
        expect(devFix.waitArmedIrqCount(irqSeq), "fix2a down irq armed");
        devFix.pushEvent(kSilfpEventIrq);
        {
            std::unique_lock<std::mutex> ul(cbLock);
            expect(cbCv.wait_for(ul, std::chrono::seconds(2), [&] { return authCount == 1u; }),
                   "fix2a auth1 matched");
        }
        expect(getCfgAtAuthCb == 0u, "fix2a no save after WaitDown alone (flags=5)");

        ++irqSeq;
        expect(devFix.waitArmedIrqCount(irqSeq), "fix2a up irq armed");
        devFix.pushEvent(kSilfpEventIrq);
        expect(taState.waitPwdnNotifyCount(pwdnBefore + 1u), "fix2a idle after up");
        expect(taState.getConfigCount == 1u, "fix2a saved after 1 -> 4 -> 2 (flags==7)");

        std::ifstream f(calDir + "/fpconfig.dat", std::ios::binary);
        std::vector<uint8_t> saved((std::istreambuf_iterator<char>(f)),
                                   std::istreambuf_iterator<char>());
        expect(saved == taState.pendingCalConfig, "fix2a fpconfig.dat contents match");

        const uint32_t pwdnBefore2 = taState.currentPwdnNotifyCount();
        expect(backend.authenticate(0x102u, 0u) == 0, "fix2a auth2");
        ++irqSeq;
        expect(devFix.waitArmedIrqCount(irqSeq), "fix2a auth2 down");
        devFix.pushEvent(kSilfpEventIrq);
        ++irqSeq;
        expect(devFix.waitArmedIrqCount(irqSeq), "fix2a auth2 up");
        devFix.pushEvent(kSilfpEventIrq);
        expect(taState.waitPwdnNotifyCount(pwdnBefore2 + 1u), "fix2a auth2 idle");
        expect(taState.getConfigCount == 1u, "fix2a flags reset to 0 after save (no repeat save)");
        backend.shutdown();
    }

    {
        const std::string calDir = tmp.path + "/cal_waitup";
        std::filesystem::create_directories(calDir);

        PipeDeviceFixture devFix(battFile);
        SyntheticTaState taState;
        taState.feature =
                kSileadFeatCalEnable | kSileadFeatCal2Enable | kSileadFeatCalWaitFingerUp;
        taState.calibrateRc = kSlErrConfigInvalid;
        taState.authMatchFid = 0x7f000602u;

        auto transport = std::make_unique<MockTeecTransport>();
        transport->handler = [&](uint32_t cmdId, TeecOperation& op) {
            return taState.handle(cmdId, op);
        };
        SileadBackend backend(std::move(transport), devFix.makeDevice(), calDir);

        bool sawWaitUpMode = false;
        std::thread initFeeder([&] {
            expect(devFix.waitArmedIrqCount(1u), "fix2b init calWaitFingerUp irq armed");
            {
                std::lock_guard<std::mutex> g(taState.lock);
                sawWaitUpMode = !taState.lastModeDownloads.empty() &&
                                taState.lastModeDownloads.back() == kSileadModeWaitUp;
            }
            devFix.pushEvent(kSilfpEventIrq);
        });
        expect(backend.initialize(), "fix2b init with calWaitFingerUp succeeds without deadlock");
        initFeeder.join();
        expect(sawWaitUpMode, "fix2b calibrate=-1007 waited for WaitUp");
        expect(taState.getConfigCount == 0u, "fix2b flags=1|2=3 not saved yet");

        std::mutex cbLock;
        std::condition_variable cbCv;
        bool authed = false;
        BackendCallbacks cbs;
        cbs.onAuthenticated = [&](uint32_t, const std::array<uint8_t, kSileadHatSize>&) {
            std::lock_guard<std::mutex> g(cbLock);
            authed = true;
            cbCv.notify_all();
        };
        backend.setCallbacks(cbs);

        uint32_t irqSeq = devFix.currentArmedIrqCount();
        const uint32_t pwdnBefore = taState.currentPwdnNotifyCount();
        expect(backend.authenticate(0x201u, 0u) == 0, "fix2b auth");
        ++irqSeq;
        expect(devFix.waitArmedIrqCount(irqSeq), "fix2b down irq");
        devFix.pushEvent(kSilfpEventIrq);
        {
            std::unique_lock<std::mutex> ul(cbLock);
            expect(cbCv.wait_for(ul, std::chrono::seconds(2), [&] { return authed; }),
                   "fix2b auth matched");
        }
        expect(taState.getConfigCount == 1u, "fix2b flags 3|4=7 saved on WaitDown");
        ++irqSeq;
        expect(devFix.waitArmedIrqCount(irqSeq), "fix2b post-match up irq");
        devFix.pushEvent(kSilfpEventIrq);
        expect(taState.waitPwdnNotifyCount(pwdnBefore + 1u), "fix2b idle");
        backend.shutdown();
    }

    {
        const std::string calDir = tmp.path + "/cal_poll";
        std::filesystem::create_directories(calDir);

        PipeDeviceFixture devFix(battFile);
        SyntheticTaState taState;
        taState.feature =
                kSileadFeatCalEnable | kSileadFeatCal2Enable | kSileadFeatPollFingerStatus;
        taState.calibrateRc = kSlSuccess;
        taState.authMatchFid = 0x7f000603u;
        taState.fingerStatusQueue = {
                {1u, (1u << 31)},
                {0u, 0u},
        };

        auto transport = std::make_unique<MockTeecTransport>();
        transport->handler = [&](uint32_t cmdId, TeecOperation& op) {
            return taState.handle(cmdId, op);
        };
        SileadBackend backend(std::move(transport), devFix.makeDevice(), calDir);
        expect(backend.initialize(), "fix2c poll init");

        std::mutex cbLock;
        std::condition_variable cbCv;
        bool authed = false;
        uint32_t getCfgAtAuth = 99u;
        BackendCallbacks cbs;
        cbs.onAuthenticated = [&](uint32_t, const std::array<uint8_t, kSileadHatSize>&) {
            {
                std::lock_guard<std::mutex> g(taState.lock);
                getCfgAtAuth = taState.getConfigCount;
            }
            std::lock_guard<std::mutex> g(cbLock);
            authed = true;
            cbCv.notify_all();
        };
        backend.setCallbacks(cbs);

        const uint32_t pwdnBefore = taState.currentPwdnNotifyCount();
        expect(backend.authenticate(0x301u, 0u) == 0, "fix2c poll auth");
        {
            std::unique_lock<std::mutex> ul(cbLock);
            expect(cbCv.wait_for(ul, std::chrono::seconds(2), [&] { return authed; }),
                   "fix2c poll matched");
        }
        expect(getCfgAtAuth == 0u, "fix2c poll bit31 sets flag 1 then |4=5 without immediate save");
        expect(taState.waitPwdnNotifyCount(pwdnBefore + 1u), "fix2c poll post-match up idle");
        expect(taState.getConfigCount == 1u, "fix2c poll saved after WaitUp (flags=7)");
        expect(std::filesystem::exists(calDir + "/fpconfig.dat"), "fix2c poll fpconfig written");
        backend.shutdown();
    }
}

void testFix3ScreenEventsDoNotCallModeDownload() {
    TempDir tmp;
    const std::string battFile = tmp.path + "/batt";
    const std::string calDir = tmp.path + "/cal";
    std::filesystem::create_directories(calDir);
    {
        std::ofstream f(battFile);
        f << "Discharging\n";
    }

    PipeDeviceFixture devFix(battFile);
    SyntheticTaState taState;
    auto transport = std::make_unique<MockTeecTransport>();
    transport->handler = [&](uint32_t cmdId, TeecOperation& op) {
        return taState.handle(cmdId, op);
    };
    auto device = devFix.makeDevice();
    auto* rawDevice = device.get();

    SileadBackend backend(std::move(transport), std::move(device), calDir);
    expect(backend.initialize(), "fix3 init");

    uint32_t irqSeq = devFix.currentArmedIrqCount();
    expect(backend.authenticate(0x444u, 0u) == 0, "fix3 auth start");
    ++irqSeq;
    expect(devFix.waitArmedIrqCount(irqSeq), "fix3 irq armed");

    size_t modeCountBefore = 0u;
    {
        std::lock_guard<std::mutex> g(taState.lock);
        modeCountBefore = taState.lastModeDownloads.size();
    }

    devFix.pushEvent(kSilfpEventScreenOff);
    for (int i = 0; i < 200 && backend.isScreenOn(); ++i) {
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    expect(!backend.isScreenOn(), "fix3 screenOff updated");
    expect(!rawDevice->wakeHeld(), "fix3 wakeHold false on screenOff");
    {
        std::lock_guard<std::mutex> g(taState.lock);
        expect(taState.lastModeDownloads.size() == modeCountBefore,
               "fix3 SCR_OFF must not call modeDownload");
    }

    devFix.pushEvent(kSilfpEventScreenOn);
    for (int i = 0; i < 200 && !backend.isScreenOn(); ++i) {
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    expect(backend.isScreenOn(), "fix3 screenOn updated");
    {
        std::lock_guard<std::mutex> g(taState.lock);
        expect(taState.lastModeDownloads.size() == modeCountBefore,
               "fix3 SCR_ON must not call modeDownload");
    }

    expect(backend.cancel() == 0, "fix3 cancel");
    backend.shutdown();
}

void testFix4SendCmdWithBufGetPreservesOutsOnError() {
    MockTeecTransport mock;
    bool failTransport = false;
    mock.handler = [&](uint32_t cmdId, TeecOperation& op) -> uint32_t {
        if (failTransport) {
            return kTeecErrorCommunication;
        }
        if (cmdId == static_cast<uint32_t>(SileadTaCmd::kSendCmdWithBufGet)) {
            expect(op.paramTypes == kSileadModifiedInoutParamTypes, "fix4 dir4 paramTypes");
            auto* b = static_cast<uint8_t*>(op.params[2].tmpref.buffer);
            b[0] = 0x77u;
            op.params[0].value.a = static_cast<uint32_t>(kSlErrTaOp);
            op.params[0].value.b = 123u;
            op.params[1].value.a = 0xdeadbeefu;
            return kTeecSuccess;
        }
        op.params[0].value.a = 0u;
        return kTeecSuccess;
    };

    SileadTaProtocol ta(mock);
    expect(ta.openSession(), "fix4 openSession");

    uint8_t buf[16]{};
    buf[0] = 0x11u;
    uint32_t len = sizeof(buf);
    uint32_t status = 0u;
    const int32_t rc = ta.sendCmdWithBufGet(kSileadSubCmdSyncTplPull, buf, len, &status);
    expect(rc == kSlErrTaOp, "fix4 returns TA negative rc");
    expect(len == 123u, "fix4 preserves lenInOut on rc < 0");
    expect(status == 0xdeadbeefu, "fix4 preserves outStatus on rc < 0");
    expect(buf[0] == 0x77u, "fix4 preserves buffer contents");

    failTransport = true;
    len = 8u;
    status = 0x5555u;
    const int32_t trRc = ta.sendCmdWithBufGet(kSileadSubCmdSyncTplPull, buf, len, &status);
    expect(trRc == kSlErrTaSend, "fix4 transport failure returns kSlErrTaSend");
    expect(len == 8u && status == 0x5555u, "fix4 transport failure leaves outs untouched");

    failTransport = false;
    ta.closeSession();
}

void testFix5EnterIdleStateSendsPwdnNotify() {
    TempDir tmp;
    const std::string battFile = tmp.path + "/batt";
    const std::string calDir = tmp.path + "/cal";
    std::filesystem::create_directories(calDir);
    {
        std::ofstream f(battFile);
        f << "Discharging\n";
    }

    PipeDeviceFixture devFix(battFile);
    SyntheticTaState taState;
    taState.feature = kSileadFeatPwdnFlag;
    auto transport = std::make_unique<MockTeecTransport>();
    auto* rawTransport = transport.get();
    transport->handler = [&](uint32_t cmdId, TeecOperation& op) {
        return taState.handle(cmdId, op);
    };

    SileadBackend backend(std::move(transport), devFix.makeDevice(), calDir);
    expect(backend.initialize(), "fix5 init pwdnFlag=1");
    {
        std::lock_guard<std::mutex> g(taState.lock);
        expect(taState.pwdnNotifyCount == 1u, "fix5 init enterIdleState sends PWDN_NOTIFY");
        expect(taState.lastPwdnPayload.size() == 1u && taState.lastPwdnPayload[0] == 0u,
               "fix5 PWDN_NOTIFY 1-byte zero payload");
        expect(taState.lastModeDownloads.empty(),
               "fix5 init enterIdleState must not call modeDownload when pwdnFlag=1");
    }
    {
        std::lock_guard<std::mutex> g(rawTransport->lock);
        expect(!rawTransport->calls.empty(), "fix5 calls recorded");
        const auto& last = rawTransport->calls.back();
        expect(last.cmd == static_cast<uint32_t>(SileadTaCmd::kSendCmdWithBuf) &&
                       last.p0a == kSileadSubCmdPwdnNotify && last.bufIn.size() == 1u &&
                       last.bufIn[0] == 0u,
               "fix5 last TA call after init is 0x28(0x0000, {0})");
    }
    backend.shutdown();

    PipeDeviceFixture devFix2(battFile);
    SyntheticTaState taState2;
    taState2.feature = 0x01e00000u;
    auto transport2 = std::make_unique<MockTeecTransport>();
    auto* rawTransport2 = transport2.get();
    transport2->handler = [&](uint32_t cmdId, TeecOperation& op) {
        return taState2.handle(cmdId, op);
    };
    SileadBackend backend2(std::move(transport2), devFix2.makeDevice(), calDir);
    expect(backend2.initialize(), "fix5b init pwdnFlag=0");
    {
        std::lock_guard<std::mutex> g(taState2.lock);
        expect(taState2.pwdnNotifyCount == 1u,
               "fix5b pwdnFlag=0 enters idle via PWDN_NOTIFY");
        expect(taState2.lastPwdnPayload.size() == 1u && taState2.lastPwdnPayload[0] == 0u,
               "fix5b PWDN_NOTIFY 1-byte zero payload");
        expect(taState2.deepSleepCount == 0u && taState2.lastModeDownloads.empty(),
               "fix5b must never call unsupported modeDownload(kSileadModeDeepSleep)");
    }
    {
        std::lock_guard<std::mutex> g(rawTransport2->lock);
        expect(!rawTransport2->calls.empty(), "fix5b calls recorded");
        const auto& last = rawTransport2->calls.back();
        expect(last.cmd == static_cast<uint32_t>(SileadTaCmd::kSendCmdWithBuf) &&
                       last.p0a == kSileadSubCmdPwdnNotify && last.bufIn.size() == 1u &&
                       last.bufIn[0] == 0u,
               "fix5b last TA call after init is 0x28(0x0000, {0})");
    }
    backend2.shutdown();
}

void testFix6IrqIntInvalidAndEsdRecovery() {
    TempDir tmp;
    const std::string battFile = tmp.path + "/batt";
    const std::string calDir = tmp.path + "/cal";
    std::filesystem::create_directories(calDir);
    {
        std::ofstream f(battFile);
        f << "Discharging\n";
    }

    {
        PipeDeviceFixture devFix(battFile);
        SyntheticTaState taState;
        taState.authMatchFid = 0x7f000701u;
        for (int i = 0; i < 7; ++i) taState.modeDownloadRcQueue.push_back(kSlErrIntInvalid);
        taState.modeDownloadRcQueue.push_back(kSlSuccess);
        for (int i = 0; i < 7; ++i) taState.modeDownloadRcQueue.push_back(kSlErrIntInvalid);
        taState.modeDownloadRcQueue.push_back(kSlSuccess);
        taState.esdInjectCount = 1u;

        auto transport = std::make_unique<MockTeecTransport>();
        transport->handler = [&](uint32_t cmdId, TeecOperation& op) {
            return taState.handle(cmdId, op);
        };
        SileadBackend backend(std::move(transport), devFix.makeDevice(), calDir);
        expect(backend.retryDelayMs() == 300, "fix6 default retry delay is 300ms");
        backend.setRetryDelayMs(5);
        expect(backend.initialize(), "fix6a init");

        std::mutex cbLock;
        std::condition_variable cbCv;
        uint32_t matchedFid = 0u;
        BackendCallbacks cbs;
        cbs.onAuthenticated = [&](uint32_t fid, const std::array<uint8_t, kSileadHatSize>&) {
            std::lock_guard<std::mutex> g(cbLock);
            matchedFid = fid;
            cbCv.notify_all();
        };
        backend.setCallbacks(cbs);

        uint32_t irqSeq = devFix.currentArmedIrqCount();
        const uint32_t pwdnBefore = taState.currentPwdnNotifyCount();
        expect(backend.authenticate(0x601u, 0u) == 0, "fix6a auth");
        ++irqSeq;
        expect(devFix.waitArmedIrqCount(irqSeq), "fix6a irq1 armed after 7 intInvalid");
        devFix.pushEvent(kSilfpEventIrq);
        ++irqSeq;
        expect(devFix.waitArmedIrqCount(irqSeq),
               "fix6a irq2 armed after ESD reset attempt=0 and 7 more intInvalid");
        devFix.pushEvent(kSilfpEventIrq);
        {
            std::unique_lock<std::mutex> ul(cbLock);
            expect(cbCv.wait_for(ul, std::chrono::seconds(2), [&] { return matchedFid != 0u; }),
                   "fix6a auth matched after ESD reset");
        }
        expect(matchedFid == taState.authMatchFid, "fix6a matched expected fid");
        expect(taState.modeDownloadIntInvalidCount == 14u, "fix6a handled 14 intInvalid across ESD reset");

        ++irqSeq;
        expect(devFix.waitArmedIrqCount(irqSeq), "fix6a post-match up irq");
        devFix.pushEvent(kSilfpEventIrq);
        expect(taState.waitPwdnNotifyCount(pwdnBefore + 1u), "fix6a idle");
        backend.shutdown();
    }

    {
        PipeDeviceFixture devFix(battFile);
        SyntheticTaState taState;
        taState.esdAlwaysFail = true;

        auto transport = std::make_unique<MockTeecTransport>();
        transport->handler = [&](uint32_t cmdId, TeecOperation& op) {
            return taState.handle(cmdId, op);
        };
        SileadBackend backend(std::move(transport), devFix.makeDevice(), calDir);
        backend.setRetryDelayMs(1);
        expect(backend.initialize(), "fix6b init");

        std::mutex cbLock;
        std::condition_variable cbCv;
        int32_t gotErr = 0;
        BackendCallbacks cbs;
        cbs.onError = [&](int32_t err, int32_t) {
            std::lock_guard<std::mutex> g(cbLock);
            gotErr = err;
            cbCv.notify_all();
        };
        backend.setCallbacks(cbs);

        uint32_t irqSeq = devFix.currentArmedIrqCount();
        expect(backend.authenticate(0x602u, 0u) == 0, "fix6b auth");
        for (int i = 0; i < 16; ++i) {
            {
                std::lock_guard<std::mutex> g(cbLock);
                if (gotErr != 0) break;
            }
            if (devFix.waitArmedIrqCount(irqSeq + 1u, 200)) {
                ++irqSeq;
                devFix.pushEvent(kSilfpEventIrq);
            }
        }
        {
            std::unique_lock<std::mutex> ul(cbLock);
            expect(cbCv.wait_for(ul, std::chrono::seconds(2), [&] { return gotErr != 0; }),
                   "fix6b capped ESD exits with error");
        }
        expect(gotErr == kHalErrorUnableToProcess, "fix6b emits UNABLE_TO_PROCESS");
        expect(taState.esdFailObserved == 11u, "fix6b 3 ESD resets + 8 retries = 11 total");
        backend.shutdown();
    }

    {
        PipeDeviceFixture devFix(battFile);
        SyntheticTaState taState;
        for (int i = 0; i < 8; ++i) taState.modeDownloadRcQueue.push_back(kSlErrIntInvalid);

        auto transport = std::make_unique<MockTeecTransport>();
        transport->handler = [&](uint32_t cmdId, TeecOperation& op) {
            return taState.handle(cmdId, op);
        };
        SileadBackend backend(std::move(transport), devFix.makeDevice(), calDir);
        expect(backend.initialize(), "fix6c init");

        std::mutex cbLock;
        std::condition_variable cbCv;
        int32_t gotErr = 0;
        BackendCallbacks cbs;
        cbs.onError = [&](int32_t err, int32_t) {
            std::lock_guard<std::mutex> g(cbLock);
            gotErr = err;
            cbCv.notify_all();
        };
        backend.setCallbacks(cbs);

        expect(backend.authenticate(0x603u, 0u) == 0, "fix6c auth");
        expect(taState.waitModeDownloadIntInvalid(1u), "fix6c entered 300ms retry sleep");
        const auto t0 = std::chrono::steady_clock::now();
        expect(backend.cancel() == 0, "fix6c cancel during 300ms sleep");
        {
            std::unique_lock<std::mutex> ul(cbLock);
            expect(cbCv.wait_for(ul, std::chrono::seconds(2), [&] { return gotErr == kHalErrorCanceled; }),
                   "fix6c canceled");
        }
        const auto elapsedMs = std::chrono::duration_cast<std::chrono::milliseconds>(
                                       std::chrono::steady_clock::now() - t0)
                                       .count();
        expect(elapsedMs < 150, "fix6c interruptible sleep wakes promptly on cancel");
        backend.shutdown();
    }
}

void testFix7SyncTaTemplatesPassesStatusAndLen() {
    TempDir tmp;
    const std::string battFile = tmp.path + "/batt";
    const std::string calDir = tmp.path + "/cal";
    std::filesystem::create_directories(calDir);
    {
        std::ofstream f(battFile);
        f << "Discharging\n";
    }

    {
        const std::string storeDir = tmp.path + "/sync1";
        std::filesystem::create_directories(storeDir);

        PipeDeviceFixture devFix(battFile);
        SyntheticTaState taState;
        taState.feature = kSileadFeatStoreNormal;
        taState.tplMaxSize = 4096u;
        taState.syncPullFid = 0x7f000801u;
        taState.syncPullStatus = 0x13572468u;
        taState.syncPullUseCustomLen = true;
        taState.syncPullLenOut = static_cast<uint32_t>(sizeof(TaSyncTplHeader) + 4u);

        auto transport = std::make_unique<MockTeecTransport>();
        transport->handler = [&](uint32_t cmdId, TeecOperation& op) {
            return taState.handle(cmdId, op);
        };
        SileadBackend backend(std::move(transport), devFix.makeDevice(), calDir);
        expect(backend.initialize(), "fix7a init");
        expect(backend.setActiveGroup(0u, storeDir) == 0, "fix7a setActiveGroup");
        expect(taState.syncAckCount == 1u, "fix7a ack sent");
        expect(taState.lastSyncAckLen == sizeof(TaSyncTplHeader) + 4u,
               "fix7a ack reuses Pull lenInOut");
        expect(taState.lastSyncAckHeaderStatus == 0x13572468u,
               "fix7a Pull outStatus written into TaSyncTplHeader::status");
        backend.shutdown();
    }

    {
        const std::string storeDir = tmp.path + "/sync2";
        std::filesystem::create_directories(storeDir);

        PipeDeviceFixture devFix(battFile);
        SyntheticTaState taState;
        taState.feature = kSileadFeatStoreNormal;
        taState.tplMaxSize = 4096u;
        taState.syncPullFid = 0x7f000802u;
        taState.syncPullStatus = 0x24681357u;
        taState.syncPullUseCustomLen = true;
        taState.syncPullLenOut = 0u;

        auto transport = std::make_unique<MockTeecTransport>();
        transport->handler = [&](uint32_t cmdId, TeecOperation& op) {
            return taState.handle(cmdId, op);
        };
        SileadBackend backend(std::move(transport), devFix.makeDevice(), calDir);
        expect(backend.initialize(), "fix7b init");
        expect(backend.setActiveGroup(0u, storeDir) == 0, "fix7b setActiveGroup");
        expect(taState.syncAckCount == 1u, "fix7b ack sent");
        expect(taState.lastSyncAckLen == sizeof(TaSyncTplHeader) + 4096u,
               "fix7b zero Pull lenInOut clamps to buf.size()");
        expect(taState.lastSyncAckHeaderStatus == 0x24681357u,
               "fix7b status preserved when clamping");
        backend.shutdown();
    }
}

void testFix8AuthRetriesStickyMismatchAndPostMatchWaitUp() {
    TempDir tmp;
    const std::string battFile = tmp.path + "/batt";
    const std::string calDir = tmp.path + "/cal";
    std::filesystem::create_directories(calDir);
    {
        std::ofstream f(battFile);
        f << "Discharging\n";
    }

    {
        PipeDeviceFixture devFix(battFile);
        SyntheticTaState taState;
        taState.feature = (4u << 13);
        taState.authMatchFid = 0x7f000901u;
        taState.authStepScript = {
                {kSlErrQualityFailed, 0u},
                {kSlErrAuthMismatch, 0u},
                {kSlErrMoveTooFast, 0u},
                {kSlErrMoveTooFast, 0u},
                {kSlSuccess, 1u},
        };

        auto transport = std::make_unique<MockTeecTransport>();
        transport->handler = [&](uint32_t cmdId, TeecOperation& op) {
            return taState.handle(cmdId, op);
        };
        SileadBackend backend(std::move(transport), devFix.makeDevice(), calDir);
        expect(backend.initialize(), "fix8a init");

        std::mutex cbLock;
        std::condition_variable cbCv;
        std::vector<uint32_t> authFids;
        std::vector<std::pair<int32_t, int32_t>> acqs;
        BackendCallbacks cbs;
        cbs.onAuthenticated = [&](uint32_t fid, const std::array<uint8_t, kSileadHatSize>&) {
            std::lock_guard<std::mutex> g(cbLock);
            authFids.push_back(fid);
            cbCv.notify_all();
        };
        cbs.onAcquired = [&](int32_t info, int32_t vendor) {
            std::lock_guard<std::mutex> g(cbLock);
            acqs.emplace_back(info, vendor);
            cbCv.notify_all();
        };
        backend.setCallbacks(cbs);

        uint32_t irqSeq = devFix.currentArmedIrqCount();
        const uint32_t pwdnBefore = taState.currentPwdnNotifyCount();
        expect(backend.authenticate(0x801u, 0u) == 0, "fix8a auth");
        ++irqSeq;
        expect(devFix.waitArmedIrqCount(irqSeq), "fix8a touch1 down");
        devFix.pushEvent(kSilfpEventIrq);
        {
            std::unique_lock<std::mutex> ul(cbLock);
            expect(cbCv.wait_for(ul, std::chrono::seconds(2), [&] { return authFids.size() == 1u; }),
                   "fix8a sticky mismatch emitted fid=0");
        }
        expect(authFids[0] == 0u, "fix8a sticky mismatch reported as auth failure not TOO_FAST");
        expect(taState.authStepCalls == 4u, "fix8a feature>>13 selected 4 retries");
        for (const auto& a : acqs) {
            expect(a.first != kHalAcquiredTooFast, "fix8a no TOO_FAST emitted when sticky mismatch");
        }

        ++irqSeq;
        expect(devFix.waitArmedIrqCount(irqSeq), "fix8a touch1 up");
        devFix.pushEvent(kSilfpEventIrq);

        ++irqSeq;
        expect(devFix.waitArmedIrqCount(irqSeq), "fix8a touch2 down");
        devFix.pushEvent(kSilfpEventIrq);
        {
            std::unique_lock<std::mutex> ul(cbLock);
            expect(cbCv.wait_for(ul, std::chrono::seconds(2), [&] { return authFids.size() == 2u; }),
                   "fix8a touch2 matched");
        }
        expect(authFids[1] == taState.authMatchFid, "fix8a touch2 matched fid");
        expect(taState.currentPwdnNotifyCount() == pwdnBefore,
               "fix8a does not enterIdleState before post-match waitFingerUp");
        ++irqSeq;
        expect(devFix.waitArmedIrqCount(irqSeq), "fix8a post-match waitFingerUp armed");
        {
            std::lock_guard<std::mutex> g(taState.lock);
            expect(!taState.lastModeDownloads.empty() &&
                           taState.lastModeDownloads.back() == kSileadModeWaitUp,
                   "fix8a post-match mode is WaitUp");
        }
        devFix.pushEvent(kSilfpEventIrq);
        expect(taState.waitPwdnNotifyCount(pwdnBefore + 1u),
               "fix8a enterIdleState runs after post-match waitFingerUp");
        backend.shutdown();
    }

    {
        PipeDeviceFixture devFix(battFile);
        SyntheticTaState taState;
        taState.feature = 0u;
        taState.authStepScript = {
                {kSlErrMoveTooFast, 0u},
                {kSlErrMoveTooFast, 0u},
        };

        auto transport = std::make_unique<MockTeecTransport>();
        transport->handler = [&](uint32_t cmdId, TeecOperation& op) {
            return taState.handle(cmdId, op);
        };
        SileadBackend backend(std::move(transport), devFix.makeDevice(), calDir);
        expect(backend.initialize(), "fix8b init");

        std::mutex cbLock;
        std::condition_variable cbCv;
        bool sawTooFast = false;
        BackendCallbacks cbs;
        cbs.onAcquired = [&](int32_t info, int32_t) {
            if (info == kHalAcquiredTooFast) {
                std::lock_guard<std::mutex> g(cbLock);
                sawTooFast = true;
                cbCv.notify_all();
            }
        };
        backend.setCallbacks(cbs);

        uint32_t irqSeq = devFix.currentArmedIrqCount();
        expect(backend.authenticate(0x802u, 0u) == 0, "fix8b auth");
        ++irqSeq;
        expect(devFix.waitArmedIrqCount(irqSeq), "fix8b down");
        devFix.pushEvent(kSilfpEventIrq);
        {
            std::unique_lock<std::mutex> ul(cbLock);
            expect(cbCv.wait_for(ul, std::chrono::seconds(2), [&] { return sawTooFast; }),
                   "fix8b non-sticky MoveTooFast emits TOO_FAST");
        }
        expect(taState.authStepCalls == 2u, "fix8b default kAuthMaxRetries == 2");
        expect(backend.cancel() == 0, "fix8b cancel");
        backend.shutdown();
    }
}

void testStoreNormalZeroAuthIdAndKeyMintHatVerifier() {
    TempDir tmp;
    const std::string storeDir = tmp.path + "/fpdata_sn0";
    const std::string calDir = tmp.path + "/cal_sn0";
    const std::string battFile = tmp.path + "/batt_sn0";
    std::filesystem::create_directories(storeDir);
    std::filesystem::create_directories(calDir);
    {
        std::ofstream f(battFile);
        f << "Discharging\n";
    }
    {
        PipeDeviceFixture devFix(battFile);
        SyntheticTaState taState;
        taState.feature = 0x01e00000u;
        auto transport = std::make_unique<MockTeecTransport>();
        transport->handler = [&](uint32_t cmdId, TeecOperation& op) {
            return taState.handle(cmdId, op);
        };
        SileadBackend backend(std::move(transport), devFix.makeDevice(), calDir);
        expect(backend.initialize(), "sn0 init");
        expect(!backend.isStoreNormal(), "sn0 store_normal=0");
        expect(backend.setActiveGroup(0u, storeDir) == 0, "sn0 setActiveGroup");
        const uint64_t beforeId = backend.getAuthenticatorId();
        const uint64_t afterId = backend.invalidateAuthenticatorId();
        expect(beforeId != 0u && afterId == beforeId,
               "store_normal=0 silicon keeps TA-owned authenticatorId without faking REE rotation");
        backend.shutdown();
    }

    {
        std::array<uint8_t, kHwAuthTokenSize> hat{};
        hat[0] = 0u;
        hat[9] = 0x42u;
        hat[28] = 0x01u;
        hat[37] = 0xaau;

        const auto genWire = encodeKeyMintGenerateHmacKeyRequest(0x42u, 60u);
        expect(genWire.size() == 204u, "KeyMint 0x0D request size is 204 bytes");
        expect(genWire[0] == 196u && genWire[4] == 8u && genWire[200] == 0u,
               "KeyMint 0x0D header has 196B paramSet (8 params) and 0 attestation");

        const std::vector<uint8_t> fakeBlob = {0xde, 0xad, 0xbe, 0xef, 0x01, 0x02, 0x03, 0x04};
        const auto beginWire = encodeKeyMintBeginHmacRequest(fakeBlob, hat);
        expect(beginWire.size() == 4u + fakeBlob.size() + 4u + 52u + 4u + 69u,
               "KeyMint 0x10 begin request exact size");
        expect(std::memcmp(beginWire.data() + beginWire.size() - 69u, hat.data(), hat.size()) == 0,
               "KeyMint 0x10 trailing 69B HAT matches input");

        const auto finWire = encodeKeyMintFinishHmacRequest(hat);
        expect(finWire.size() == 85u, "KeyMint 0x12 finish request exact size");
        expect(finWire[0] == 0u && finWire[4] == 4u && finWire[8] == 0u && finWire[12] == 69u,
               "KeyMint 0x12 empty sig/params and 69B HAT");

        int genCalls = 0;
        int beginCalls = 0;
        int finCalls = 0;
        int abortCalls = 0;
        bool failFirstBeginTransport = false;
        bool failFinishTaOriginErr = false;
        bool staleKeyOnce = false;
        int32_t mockBeginErr = 0;
        int32_t mockFinErr = 0;
        uint32_t nextOpHandle = 77u;

        auto mockTransport = std::make_unique<MockTeecTransport>();
        mockTransport->handler = [&](uint32_t cmdId, TeecOperation& op) -> uint32_t {
            if (cmdId == kKeyMintCmdGenerateKey) {
                ++genCalls;
                expect(op.paramTypes == kKeyMintIoParamTypes, "0x0D paramTypes == 0x0653");
                expect(op.params[1].tmpref.size == 204u, "0x0D req size == 204");
                auto* out = static_cast<uint8_t*>(op.params[2].tmpref.buffer);
                const uint32_t n = static_cast<uint32_t>(fakeBlob.size());
                std::memcpy(out, &n, 4u);
                std::memcpy(out + 4u, fakeBlob.data(), fakeBlob.size());
                op.params[0].value.a = 0u;
                op.params[2].tmpref.size = 4u + fakeBlob.size();
                return kTeecSuccess;
            }
            if (cmdId == kKeyMintCmdBegin) {
                ++beginCalls;
                expect(op.paramTypes == kKeyMintIoParamTypes, "0x10 paramTypes == 0x0653");
                expect(op.params[0].value.a == kKmPurposeSign, "0x10 purpose == SIGN");
                if (failFirstBeginTransport) {
                    failFirstBeginTransport = false;
                    return kTeecErrorCommunication;
                }
                if (staleKeyOnce) {
                    staleKeyOnce = false;
                    op.params[0].value.a = static_cast<uint32_t>(kKmErrInvalidKeyBlob);
                    op.params[2].tmpref.size = 0u;
                    return kTeecSuccess;
                }
                op.params[0].value.a = static_cast<uint32_t>(mockBeginErr);
                op.params[0].value.b = nextOpHandle++;
                op.params[2].tmpref.size = 0u;
                return kTeecSuccess;
            }
            if (cmdId == kKeyMintCmdFinish) {
                ++finCalls;
                expect(op.paramTypes == kKeyMintIoParamTypes, "0x12 paramTypes == 0x0653");
                expect(op.params[1].tmpref.size == 85u, "0x12 req size == 85");
                if (failFinishTaOriginErr) {
                    failFinishTaOriginErr = false;
                    return 0xffff0006u;
                }
                op.params[0].value.a = static_cast<uint32_t>(mockFinErr);
                op.params[2].tmpref.size = 0u;
                return kTeecSuccess;
            }
            if (cmdId == kKeyMintCmdAbort) {
                ++abortCalls;
                expect(op.paramTypes == kKeyMintAbortParamTypes, "0x17 paramTypes == 0x0003");
                op.params[0].value.a = 0u;
                return kTeecSuccess;
            }
            expect(false, "unexpected KeyMint cmd");
            return kTeecErrorCommunication;
        };
        TkKeyMintHatVerifier verifier(std::move(mockTransport));

        int32_t errOut = -1;
        expect(verifier.verify(hat, &errOut) == HatValidationResult::kOk && errOut == 0,
               "KeyMint Option E valid token accepted");
        expect(genCalls == 1 && beginCalls == 1 && finCalls == 1,
               "first verify generates key + begin + finish");

        expect(verifier.verify(hat, &errOut) == HatValidationResult::kOk && errOut == 0,
               "second verify reuses cached key");
        expect(genCalls == 1 && beginCalls == 2 && finCalls == 2,
               "second verify skips generateKey via LRU cache");

        mockBeginErr = kKmErrKeyUserNotAuthenticated;
        expect(verifier.verify(hat, &errOut) == HatValidationResult::kTeeRejected &&
                       errOut == kKmErrKeyUserNotAuthenticated,
               "forged HAT rejected at begin with -26");
        expect(finCalls == 2, "rejected begin does not call finish");

        mockBeginErr = 0;
        mockFinErr = kKmErrKeyUserNotAuthenticated;
        expect(verifier.verify(hat, &errOut) == HatValidationResult::kTeeRejected &&
                       errOut == kKmErrKeyUserNotAuthenticated,
               "forged HAT rejected at finish with -26");

        mockFinErr = 0;
        staleKeyOnce = true;
        expect(verifier.verify(hat, &errOut) == HatValidationResult::kOk && errOut == 0,
               "INVALID_KEY_BLOB triggers cache eviction + regenerate + retry");
        expect(genCalls == 2, "regenerateKey invoked once on INVALID_KEY_BLOB");

        failFirstBeginTransport = true;
        expect(verifier.verify(hat, &errOut) == HatValidationResult::kOk && errOut == 0,
               "transient comms failure on begin retries once and succeeds");

        std::array<uint8_t, kHwAuthTokenSize> zeroUidHat = hat;
        zeroUidHat[9] = 0u;
        expect(verifier.verify(zeroUidHat, &errOut) == HatValidationResult::kInvalidStructure,
               "zero userId rejected structurally before TEE");

        std::array<uint8_t, kHwAuthTokenSize> chHat = hat;
        chHat[1] = 0x55u;
        expect(verifier.verify(chHat, &errOut, 0x99u) == HatValidationResult::kInvalidStructure,
               "mismatched non-zero challenge rejected structurally before TEE");
        expect(verifier.verify(chHat, &errOut, 0x55u) == HatValidationResult::kOk,
               "matching non-zero challenge accepted");

        expect(verifier.verify(hat, &errOut, 0u, 0x1122334455667788ull) ==
                       HatValidationResult::kInvalidStructure,
               "mismatched expectedUserId rejected structurally before TEE");
        expect(verifier.verify(hat, &errOut, 0u, 0x42u) == HatValidationResult::kOk,
               "matching expectedUserId accepted");

        failFinishTaOriginErr = true;
        expect(verifier.verify(hat, &errOut) == HatValidationResult::kTeeUnavailable,
               "TA-origin TEEC error on finish returns kTeeUnavailable");
        expect(abortCalls == 1, "TA-origin TEEC error on finish invokes abort(0x17) to avoid op leak");

        for (uint8_t u = 1u; u <= 6u; ++u) {
            std::array<uint8_t, kHwAuthTokenSize> uHat = hat;
            uHat[9] = u;
            expect(verifier.verify(uHat, &errOut) == HatValidationResult::kOk,
                   "LRU cache evicts cleanly across >4 distinct userIds");
        }
        expect(abortCalls == 1, "no extra aborts on normal finish paths");
    }
}

}

int main() {
    testTkTeecClientAbiAndWire();
    testTkTeecOpenSessionFailureNeverClosesFd0();
    testSileadDevicePollCancelWakeHoldAndCharging();
    testSileadTaProtocolAllCommandsAndTplStore();
    testSileadBackendFullLifecycle(false);
    testSileadBackendFullLifecycle(true);
    testSileadBackendR2Fixes();
    testFix1AuthOrderPositiveHatAndTplUpd();
    testFix2CalibrationFlagStateMachine();
    testFix3ScreenEventsDoNotCallModeDownload();
    testFix4SendCmdWithBufGetPreservesOutsOnError();
    testFix5EnterIdleStateSendsPwdnNotify();
    testFix6IrqIntInvalidAndEsdRecovery();
    testFix7SyncTaTemplatesPassesStatusAndLen();
    testFix8AuthRetriesStickyMismatchAndPostMatchWaitUp();
    testStoreNormalZeroAuthIdAndKeyMintHatVerifier();
    std::printf("PASS silead_direct_test: TkTeecClient, SileadDevice, SileadTaProtocol, silead.tpl, SileadBackend (store_normal=0 & store_normal=1), R2 fixes, 8 TA binary-contract fixes, KeyMint Option E HAT verifier, LockoutTracker\n");
    return 0;
}
