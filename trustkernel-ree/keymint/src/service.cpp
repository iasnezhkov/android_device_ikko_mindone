/*
 * SPDX-FileCopyrightText: 2026 The LineageOS Project
 * SPDX-License-Identifier: Apache-2.0
 */
#define LOG_TAG "mindone-keymint"

#include <android-base/logging.h>
#include <android/binder_manager.h>
#include <android/binder_process.h>

#include <memory>
#include <string>

#include "KeyMintDevice.h"
#include "KeyMintPkcs8.h"
#include "KeyMintTaClient.h"
#include "RemotelyProvisionedComponent.h"
#include "SecureClock.h"
#include "SharedSecret.h"

using ::aidl::android::hardware::security::keymint::SecurityLevel;
using ::mindone::keymint::KeyMintTaClient;
using ::mindone::keymint::MindOneKeyMintDevice;
using ::mindone::keymint::MindOneRemotelyProvisionedComponent;
using ::mindone::keymint::MindOneSecureClock;
using ::mindone::keymint::MindOneSharedSecret;
using ::mindone::keymint::Pkcs8Parser;
using ::mindone::keymint::TeecKeyMintTransport;

namespace {

template <typename T>
bool registerService(const std::shared_ptr<T>& service) {
    const std::string instance = std::string(T::descriptor) + "/default";
    const binder_status_t st = AServiceManager_addService(service->asBinder().get(), instance.c_str());
    if (st != STATUS_OK) {
        LOG(ERROR) << "addService(" << instance << ") failed: " << st;
        return false;
    }
    LOG(INFO) << "registered " << instance;
    return true;
}

}

int main() {
    ABinderProcess_setThreadPoolMaxThreadCount(0);

    Pkcs8Parser parser;
    parser.parse_rsa = ::mindone::keymint::parsePkcs8RsaKey;
    parser.parse_ec = ::mindone::keymint::parsePkcs8EcKey;

    auto client = std::make_shared<KeyMintTaClient>(
        std::make_unique<TeecKeyMintTransport>(), std::move(parser));

    auto keymint = ::ndk::SharedRefBase::make<MindOneKeyMintDevice>(
        client, SecurityLevel::TRUSTED_ENVIRONMENT);
    if (!keymint->ensureConfigured(10u, 300u)) {
        LOG(ERROR) << "KeyMint TA not ready after startup retries; registering degraded";
    }
    auto secure_clock = ::ndk::SharedRefBase::make<MindOneSecureClock>(client);
    auto shared_secret = ::ndk::SharedRefBase::make<MindOneSharedSecret>(client);
    auto rkp = ::ndk::SharedRefBase::make<MindOneRemotelyProvisionedComponent>(client);

    if (!registerService(keymint) || !registerService(secure_clock) ||
        !registerService(shared_secret) || !registerService(rkp)) {
        return 1;
    }

    ABinderProcess_joinThreadPool();
    return 1;
}
