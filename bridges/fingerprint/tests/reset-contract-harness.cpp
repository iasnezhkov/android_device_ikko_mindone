/*
 * SPDX-FileCopyrightText: 2026 The LineageOS Project
 * SPDX-License-Identifier: Apache-2.0
 */
#include "HatValidation.h"
#include "LockoutTracker.h"
#include "TkKeyMintHatVerifier.h"
#include <android-base/properties.h>

#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <iostream>
#include <limits>
#include <memory>
#include <mutex>
#include <set>
#include <sstream>
#include <string>
#include <vector>

static int64_t fakeNow;
namespace android::base {
struct boot_clock {
    static std::chrono::time_point<boot_clock, std::chrono::milliseconds> now() {
        return std::chrono::time_point<boot_clock, std::chrono::milliseconds>(
                std::chrono::milliseconds(fakeNow));
    }
};
}
namespace ndk {
struct ScopedAStatus {
    static ScopedAStatus ok() { return {}; }
};
}
namespace mindone {

namespace fp {
using Error = ::aidl::android::hardware::biometrics::fingerprint::Error;
}
namespace km = ::aidl::android::hardware::keymaster;
using ::aidl::android::hardware::keymaster::HardwareAuthToken;
using Callback = mindone::LockoutTracker::Callback;

class SileadBackend {
  public:
    bool isStoreNormal() const { return storeNormal_; }
    uint64_t getEnrolledUserSecureId() { return enrolledSecId_; }
    bool storeNormal_ = true;
    uint64_t enrolledSecId_ = 0u;
};

class SessionBridge {
  public:
    std::shared_ptr<SileadBackend> backend_;
    std::shared_ptr<mindone::LockoutTracker> lockout_ =
            std::make_shared<mindone::LockoutTracker>(0, std::getenv("MINDONE_FP_TEST_DATA"));
    std::unique_ptr<mindone::TkKeyMintHatVerifier> hatVerifier_;
    std::mutex hatVerifierLock_;
    std::mutex authLock_;
    bool lockedOut_ = false;
    std::atomic<bool> active_{true};
    std::atomic<bool> dead_{false};
    std::shared_ptr<Callback> cb_ = std::make_shared<Callback>();
    ndk::ScopedAStatus resetLockout(const HardwareAuthToken& hat);
};

#define LOG(...) std::ostringstream()
PRODUCTION_FUNCTION
#undef LOG

}

using ::aidl::android::hardware::keymaster::HardwareAuthToken;
using mindone::SessionBridge;

static int cases;
static void testToken(int64_t now, const HardwareAuthToken& token, bool dead, bool expected) {
    const std::string hatTsPath = std::string(std::getenv("MINDONE_FP_TEST_DATA")) + "/0.hat_ts";
    ::unlink(hatTsPath.c_str());
    fakeNow = now;
    SessionBridge session;
    session.dead_ = dead;
    session.resetLockout(token);
    if (session.cb_->cleared != int(expected) || session.cb_->errors != int(!expected)) {
        std::cerr << "FAIL now=" << now << " timestamp=" << token.timestamp.milliSeconds
                  << " userId=" << token.userId << " macLen=" << token.mac.size()
                  << " dead=" << dead << " cleared=" << session.cb_->cleared
                  << " errors=" << session.cb_->errors << '\n';
        std::exit(1);
    }
    ++cases;
}

static void test(int64_t now, int64_t timestamp, bool dead, bool expected) {
    HardwareAuthToken token;
    token.timestamp.milliSeconds = timestamp;
    testToken(now, token, dead, expected);
}

int main() {
    const int64_t lo = std::numeric_limits<int64_t>::min();
    const int64_t hi = std::numeric_limits<int64_t>::max();
    for (int64_t now : {lo, lo + 1, int64_t(-60001), int64_t(-60000), int64_t(-1),
                       int64_t(0), int64_t(1), int64_t(59999), int64_t(60000),
                       int64_t(100000), hi - 1, hi}) {
        std::set<int64_t> values = {lo, lo + 1, -1, 0, 1, 39999, 40000, 40001,
                                  59999, 60000, 60001, 100000, hi - 1, hi};
        values.insert(now);
        if (now < hi) values.insert(now + 1);
        if (now > lo) values.insert(now - 1);
        if (now >= 60000) {
            values.insert(now - 60000);
            values.insert(now - 59999);
            if (now >= 60001) values.insert(now - 60001);
        }
        for (int64_t timestamp : values) {
            const __int128 age = static_cast<__int128>(now) - timestamp;
            const bool expected = timestamp >= 0 && age >= 0 && age <= 60000;
            test(now, timestamp, false, expected);
        }
    }
    test(100000, lo, true, false);
    test(100000, 100000, true, true);
    {
        HardwareAuthToken badUser;
        badUser.timestamp.milliSeconds = 100000;
        badUser.userId = 0;
        testToken(100000, badUser, false, false);

        HardwareAuthToken badAuth;
        badAuth.timestamp.milliSeconds = 100000;
        badAuth.authenticatorType =
                ::aidl::android::hardware::keymaster::HardwareAuthenticatorType::FINGERPRINT;
        testToken(100000, badAuth, false, false);

        HardwareAuthToken emptyMac;
        emptyMac.timestamp.milliSeconds = 100000;
        emptyMac.mac.clear();
        testToken(100000, emptyMac, false, false);

        HardwareAuthToken shortMac;
        shortMac.timestamp.milliSeconds = 100000;
        shortMac.mac.assign(31, 0x5a);
        testToken(100000, shortMac, false, false);

        HardwareAuthToken zeroMac;
        zeroMac.timestamp.milliSeconds = 100000;
        zeroMac.mac.assign(32, 0x00);
        testToken(100000, zeroMac, false, false);

        android::base::gFakeTeeHatVerifyProp = true;
        HardwareAuthToken validStruct;
        validStruct.timestamp.milliSeconds = 100000;
        testToken(100000, validStruct, false, false);
        android::base::gFakeTeeHatVerifyProp = false;

        const std::string hatTsPath = std::string(std::getenv("MINDONE_FP_TEST_DATA")) + "/0.hat_ts";
        ::unlink(hatTsPath.c_str());
        fakeNow = 100000;
        SessionBridge replaySession;
        HardwareAuthToken replayTok;
        replayTok.timestamp.milliSeconds = 95000;
        replaySession.resetLockout(replayTok);
        if (replaySession.cb_->cleared != 1 || replaySession.cb_->errors != 0) {
            std::cerr << "FAIL initial HAT reset rejected\n";
            std::exit(1);
        }
        replaySession.resetLockout(replayTok);
        if (replaySession.cb_->cleared != 1 || replaySession.cb_->errors != 1) {
            std::cerr << "FAIL replayed HAT was not rejected\n";
            std::exit(1);
        }
        ++cases;

        ::unlink(hatTsPath.c_str());
        const std::string secIdPath = std::string(std::getenv("MINDONE_FP_TEST_DATA")) + "/0.secid";
        ::unlink(secIdPath.c_str());
        {
            SessionBridge boundSession;
            boundSession.lockout_->bindSecureUserId(0x1111222233334444ull);
            HardwareAuthToken wrongUser;
            wrongUser.timestamp.milliSeconds = 96000;
            wrongUser.userId = 0x5555666677778888ll;
            boundSession.resetLockout(wrongUser);
            if (boundSession.cb_->cleared != 0 || boundSession.cb_->errors != 1) {
                std::cerr << "FAIL cross-user HAT was not rejected\n";
                std::exit(1);
            }
            HardwareAuthToken rightUser;
            rightUser.timestamp.milliSeconds = 96000;
            rightUser.userId = 0x1111222233334444ll;
            boundSession.resetLockout(rightUser);
            if (boundSession.cb_->cleared != 1 || boundSession.cb_->errors != 1) {
                std::cerr << "FAIL matching user HAT rejected\n";
                std::exit(1);
            }
            ++cases;
        }
        ::unlink(secIdPath.c_str());
        ::unlink(hatTsPath.c_str());
        {
            fakeNow = 100000;
            SessionBridge enrolledSession;
            enrolledSession.backend_ = std::make_shared<mindone::SileadBackend>();
            enrolledSession.backend_->enrolledSecId_ = 0x1111222233334444ull;
            enrolledSession.lockout_->bindSecureUserId(0x1111222233334444ull);
            HardwareAuthToken wrongUser;
            wrongUser.timestamp.milliSeconds = 96200;
            wrongUser.userId = 0x5555666677778888ll;
            enrolledSession.resetLockout(wrongUser);
            if (enrolledSession.cb_->cleared != 0 || enrolledSession.cb_->errors != 1) {
                std::cerr << "FAIL cross-user HAT accepted while a template is enrolled\n";
                std::exit(1);
            }
            HardwareAuthToken rightUser;
            rightUser.timestamp.milliSeconds = 96300;
            rightUser.userId = 0x1111222233334444ll;
            enrolledSession.resetLockout(rightUser);
            if (enrolledSession.cb_->cleared != 1 || enrolledSession.cb_->errors != 1) {
                std::cerr << "FAIL enrolled-user HAT rejected\n";
                std::exit(1);
            }
            ++cases;
        }
        ::unlink(secIdPath.c_str());
        ::unlink(hatTsPath.c_str());
        {
            fakeNow = 100000;
            SessionBridge staleSession;
            staleSession.backend_ = std::make_shared<mindone::SileadBackend>();
            staleSession.lockout_->bindSecureUserId(0x1111222233334444ull);
            HardwareAuthToken newSid;
            newSid.timestamp.milliSeconds = 97200;
            newSid.userId = 0x99990000aaaabbbbll;
            staleSession.resetLockout(newSid);
            if (staleSession.cb_->cleared != 0 || staleSession.cb_->errors != 1) {
                std::cerr << "FAIL stale bound SID accepted a new-SID HAT\n";
                std::exit(1);
            }
            staleSession.lockout_->clearSecureUserIdBinding();
            if (staleSession.lockout_->boundSecureUserId() != 0u) {
                std::cerr << "FAIL clearSecureUserIdBinding left a bound SID\n";
                std::exit(1);
            }
            HardwareAuthToken rebound;
            rebound.timestamp.milliSeconds = 97300;
            rebound.userId = 0x99990000aaaabbbbll;
            staleSession.resetLockout(rebound);
            if (staleSession.cb_->cleared != 1 || staleSession.cb_->errors != 1) {
                std::cerr << "FAIL new-SID HAT rejected after all templates were removed\n";
                std::exit(1);
            }
            staleSession.lockout_->bindSecureUserId(0x99990000aaaabbbbull);
            if (staleSession.lockout_->boundSecureUserId() != 0x99990000aaaabbbbull) {
                std::cerr << "FAIL re-enrollment did not bind the new SID\n";
                std::exit(1);
            }
            ++cases;
        }
        ::unlink(secIdPath.c_str());
        ::unlink(hatTsPath.c_str());
        {
            SessionBridge inactiveSession;
            inactiveSession.active_.store(false);
            HardwareAuthToken validTok;
            validTok.timestamp.milliSeconds = 97000;
            inactiveSession.resetLockout(validTok);
            if (inactiveSession.cb_->cleared != 0 || inactiveSession.cb_->errors != 1) {
                std::cerr << "FAIL inactive session accepted resetLockout\n";
                std::exit(1);
            }
            ++cases;
        }
    }
    std::cout << "PASS cases=" << cases << '\n';
    return 0;
}
