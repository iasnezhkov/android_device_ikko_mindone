// SPDX-FileCopyrightText: 2026 The LineageOS Project
// SPDX-License-Identifier: Apache-2.0

#include "power_v2_0_shim.h"

namespace vendor::mediatek::hardware::power::V2_0 {

namespace {

struct SafeNoopPower : public IPower {
    bool isRemote() const override { return false; }

    ::android::hardware::Return<void> interfaceChain() override { return ok(); }
    ::android::hardware::Return<void> debug() override { return ok(); }
    ::android::hardware::Return<void> interfaceDescriptor() override { return ok(); }
    ::android::hardware::Return<void> getHashChain() override { return ok(); }
    ::android::hardware::Return<void> setHALInstrumentation() override { return ok(); }
    ::android::hardware::Return<void> linkToDeath() override { return ok(); }
    ::android::hardware::Return<void> ping() override { return ok(); }
    ::android::hardware::Return<void> getDebugInfo() override { return ok(); }
    ::android::hardware::Return<void> notifySyspropsChanged() override { return ok(); }
    ::android::hardware::Return<void> unlinkToDeath() override { return ok(); }

    ::android::hardware::Return<void> setInteractive(bool) override { return ok(); }
    ::android::hardware::Return<void> powerHint(int32_t, int32_t) override { return ok(); }
    ::android::hardware::Return<void> setFeature(int32_t, bool) override { return ok(); }
    ::android::hardware::Return<void> getPlatformLowPowerStats() override { return ok(); }
    ::android::hardware::Return<void> getSubsystemLowPowerStats() override { return ok(); }
    ::android::hardware::Return<void> powerHintAsync(int32_t, int32_t) override { return ok(); }
    ::android::hardware::Return<void> powerHintAsync_1_2(int32_t, int32_t) override { return ok(); }
    ::android::hardware::Return<void> mtkPowerHint(int32_t, int32_t) override { return ok(); }
    ::android::hardware::Return<void> mtkCusPowerHint(int32_t, int32_t) override { return ok(); }
    ::android::hardware::Return<void> notifyAppState() override { return ok(); }
    ::android::hardware::Return<void> querySysInfo(int32_t, int32_t) override { return ok(); }
    ::android::hardware::Return<void> scnReg() override { return ok(); }
    ::android::hardware::Return<void> scnConfig(int32_t, int32_t, int32_t, int32_t, int32_t,
                                                int32_t) override {
        return ok();
    }
    ::android::hardware::Return<void> scnUnreg(int32_t) override { return ok(); }
    ::android::hardware::Return<void> scnEnable(int32_t, int32_t) override { return ok(); }
    ::android::hardware::Return<void> scnDisable(int32_t) override { return ok(); }
    ::android::hardware::Return<void> scnUltraCfg(int32_t, int32_t, int32_t, int32_t, int32_t,
                                                  int32_t) override {
        return ok();
    }

  private:
    static ::android::hardware::Return<void> ok() { return ::android::hardware::Void(); }
};

}

IPower::~IPower() = default;

bool IPower::isRemote() const {
    return false;
}

::android::sp<IPower> safeNoopInstance() {
    static const auto* instance = new ::android::sp<IPower>(::android::sp<SafeNoopPower>::make());
    return *instance;
}

::android::sp<IPower> IPower::getService(const std::string&, bool) {
    return safeNoopInstance();
}

}
