// SPDX-FileCopyrightText: 2026 The LineageOS Project
// SPDX-License-Identifier: Apache-2.0

#include "power_v2_0_shim.cpp"

#include <cassert>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

namespace android::hardware::details {
int gUncheckedErrorStatusAborts = 0;
}

namespace {

using ::vendor::mediatek::hardware::power::V2_0::IPower;
using ::vendor::mediatek::hardware::power::V2_0::kVtableByteOffsetScnDisable;
using ::vendor::mediatek::hardware::power::V2_0::kVtableByteOffsetScnUnreg;
using ::vendor::mediatek::hardware::power::V2_0::kVtableByteOffsetVirtualBase;
using ::vendor::mediatek::hardware::power::V2_0::kVtableSlotCount;
using ::vendor::mediatek::hardware::power::V2_0::kVtableSlotDestructorComplete;
using ::vendor::mediatek::hardware::power::V2_0::kVtableSlotDestructorDeleting;
using ::vendor::mediatek::hardware::power::V2_0::kVtableSlotIsRemote;
using ::vendor::mediatek::hardware::power::V2_0::kVtableSlotScnDisable;
using ::vendor::mediatek::hardware::power::V2_0::kVtableSlotScnUnreg;
using ::vendor::mediatek::hardware::power::V2_0::safeNoopInstance;

std::vector<std::string>& probeTrace() {
    static std::vector<std::string> trace;
    return trace;
}

struct ProbePower : public IPower {
    bool isRemote() const override {
        probeTrace().push_back("isRemote");
        return false;
    }

    ::android::hardware::Return<void> interfaceChain() override { return mark("interfaceChain"); }
    ::android::hardware::Return<void> debug() override { return mark("debug"); }
    ::android::hardware::Return<void> interfaceDescriptor() override {
        return mark("interfaceDescriptor");
    }
    ::android::hardware::Return<void> getHashChain() override { return mark("getHashChain"); }
    ::android::hardware::Return<void> setHALInstrumentation() override {
        return mark("setHALInstrumentation");
    }
    ::android::hardware::Return<void> linkToDeath() override { return mark("linkToDeath"); }
    ::android::hardware::Return<void> ping() override { return mark("ping"); }
    ::android::hardware::Return<void> getDebugInfo() override { return mark("getDebugInfo"); }
    ::android::hardware::Return<void> notifySyspropsChanged() override {
        return mark("notifySyspropsChanged");
    }
    ::android::hardware::Return<void> unlinkToDeath() override { return mark("unlinkToDeath"); }

    ::android::hardware::Return<void> setInteractive(bool) override { return mark("setInteractive"); }
    ::android::hardware::Return<void> powerHint(int32_t, int32_t) override {
        return mark("powerHint");
    }
    ::android::hardware::Return<void> setFeature(int32_t, bool) override { return mark("setFeature"); }
    ::android::hardware::Return<void> getPlatformLowPowerStats() override {
        return mark("getPlatformLowPowerStats");
    }
    ::android::hardware::Return<void> getSubsystemLowPowerStats() override {
        return mark("getSubsystemLowPowerStats");
    }
    ::android::hardware::Return<void> powerHintAsync(int32_t, int32_t) override {
        return mark("powerHintAsync");
    }
    ::android::hardware::Return<void> powerHintAsync_1_2(int32_t, int32_t) override {
        return mark("powerHintAsync_1_2");
    }
    ::android::hardware::Return<void> mtkPowerHint(int32_t, int32_t) override {
        return mark("mtkPowerHint");
    }
    ::android::hardware::Return<void> mtkCusPowerHint(int32_t, int32_t) override {
        return mark("mtkCusPowerHint");
    }
    ::android::hardware::Return<void> notifyAppState() override { return mark("notifyAppState"); }
    ::android::hardware::Return<void> querySysInfo(int32_t, int32_t) override {
        return mark("querySysInfo");
    }
    ::android::hardware::Return<void> scnReg() override { return mark("scnReg"); }
    ::android::hardware::Return<void> scnConfig(int32_t, int32_t, int32_t, int32_t, int32_t,
                                                int32_t) override {
        return mark("scnConfig");
    }
    ::android::hardware::Return<void> scnUnreg(int32_t handle) override {
        lastHandle = handle;
        return mark("scnUnreg");
    }
    ::android::hardware::Return<void> scnEnable(int32_t, int32_t) override {
        return mark("scnEnable");
    }
    ::android::hardware::Return<void> scnDisable(int32_t handle) override {
        lastHandle = handle;
        return mark("scnDisable");
    }
    ::android::hardware::Return<void> scnUltraCfg(int32_t, int32_t, int32_t, int32_t, int32_t,
                                                  int32_t) override {
        return mark("scnUltraCfg");
    }

    int32_t lastHandle = 0;

  private:
    static ::android::hardware::Return<void> mark(const char* name) {
        probeTrace().push_back(name);
        return ::android::hardware::Void();
    }
};

using ScenarioFn = ::android::hardware::Return<void> (*)(void*, int32_t);

void* const* vptrOf(const void* object) {
    void* const* const* asVptr = reinterpret_cast<void* const* const*>(object);
    return *asVptr;
}

ScenarioFn slotAt(const void* object, std::ptrdiff_t byteOffset) {
    const unsigned char* base = reinterpret_cast<const unsigned char*>(vptrOf(object));
    void* entry = nullptr;
    std::memcpy(&entry, base + byteOffset, sizeof(entry));
    return reinterpret_cast<ScenarioFn>(entry);
}

std::ptrdiff_t virtualBaseOffsetOf(const void* object) {
    const unsigned char* base = reinterpret_cast<const unsigned char*>(vptrOf(object));
    std::ptrdiff_t offset = 0;
    std::memcpy(&offset, base + kVtableByteOffsetVirtualBase, sizeof(offset));
    return offset;
}

void replayExitPerfService(IPower* power, int32_t handle) {
    {
        ::android::hardware::Return<void> disabled =
                slotAt(power, kVtableByteOffsetScnDisable)(power, handle);
        (void)disabled;
    }
    {
        ::android::hardware::Return<void> unregistered =
                slotAt(power, kVtableByteOffsetScnUnreg)(power, handle);
        (void)unregistered;
    }
}

struct ExitTimeScenarioUser {
    ~ExitTimeScenarioUser() {
        ::android::sp<IPower> service = IPower::getService("default", false);
        assert(service.get() != nullptr);
        assert(service->isRemote() == false);
        replayExitPerfService(service.get(), 7);
        assert(::android::hardware::details::gUncheckedErrorStatusAborts == 0);
        std::printf("PASS power@2.0 shim exit-time scenario teardown\n");
    }
};

void armExitTimeScenarioUser() {
    static ExitTimeScenarioUser user;
    (void)user;
}

void checkSlotConstants() {
    assert(kVtableSlotIsRemote == 0);
    assert(kVtableSlotDestructorComplete == 11);
    assert(kVtableSlotDestructorDeleting == 12);
    assert(kVtableSlotScnUnreg == 26);
    assert(kVtableSlotScnDisable == 28);
    assert(kVtableSlotCount == 30);
    assert(kVtableByteOffsetScnUnreg == 0xd0);
    assert(kVtableByteOffsetScnDisable == 0xe0);
    assert(kVtableByteOffsetVirtualBase == -0x18);
}

void checkVtableSlotIdentity() {
    ::android::sp<ProbePower> probe = ::android::sp<ProbePower>::make();
    IPower* asInterface = probe.get();
    assert(static_cast<const void*>(asInterface) == static_cast<const void*>(probe.get()));

    probeTrace().clear();
    slotAt(asInterface, kVtableByteOffsetScnDisable)(asInterface, 7);
    assert(probeTrace().size() == 1);
    assert(probeTrace()[0] == "scnDisable");
    assert(probe->lastHandle == 7);

    probeTrace().clear();
    slotAt(asInterface, kVtableByteOffsetScnUnreg)(asInterface, 9);
    assert(probeTrace().size() == 1);
    assert(probeTrace()[0] == "scnUnreg");
    assert(probe->lastHandle == 9);

    probeTrace().clear();
    replayExitPerfService(asInterface, 42);
    assert(probeTrace().size() == 2);
    assert(probeTrace()[0] == "scnDisable");
    assert(probeTrace()[1] == "scnUnreg");
    assert(probe->lastHandle == 42);
    probeTrace().clear();
}

void checkVirtualBaseOffset() {
    ::android::sp<ProbePower> probe = ::android::sp<ProbePower>::make();
    const unsigned char* probeObject = reinterpret_cast<const unsigned char*>(probe.get());
    const unsigned char* probeRefBase =
            reinterpret_cast<const unsigned char*>(static_cast<const ::android::RefBase*>(probe.get()));
    assert(virtualBaseOffsetOf(probe.get()) == probeRefBase - probeObject);

    ::android::sp<IPower> service = safeNoopInstance();
    const unsigned char* object = reinterpret_cast<const unsigned char*>(service.get());
    const unsigned char* refBase =
            reinterpret_cast<const unsigned char*>(static_cast<const ::android::RefBase*>(service.get()));
    assert(virtualBaseOffsetOf(service.get()) == refBase - object);
    assert(virtualBaseOffsetOf(service.get()) == static_cast<std::ptrdiff_t>(sizeof(void*)));
}

void checkGetServiceIsNeverNull() {
    for (int attempt = 0; attempt < 4; ++attempt) {
        ::android::sp<IPower> service = IPower::getService("default", false);
        assert(service.get() != nullptr);
        assert(service->isRemote() == false);
    }
    ::android::sp<IPower> stub = IPower::getService("default", true);
    assert(stub.get() != nullptr);
    ::android::sp<IPower> named = IPower::getService(std::string("mtkpower"), false);
    assert(named.get() != nullptr);
    assert(named.get() == stub.get());
    ::android::sp<IPower> empty = IPower::getService(std::string(), false);
    assert(empty.get() != nullptr);
}

void checkSingletonSurvivesReleaseCycles() {
    const IPower* first = nullptr;
    {
        ::android::sp<IPower> service = IPower::getService("default", false);
        first = service.get();
        assert(first->getStrongCount() >= 2);
    }
    for (int attempt = 0; attempt < 1000; ++attempt) {
        ::android::sp<IPower> service = IPower::getService("default", false);
        assert(service.get() == first);
        replayExitPerfService(service.get(), attempt);
    }
    ::android::sp<IPower> service = IPower::getService("default", false);
    assert(service.get() == first);
    assert(service->getStrongCount() >= 2);
}

void checkProductionScenarioPathIsSafe() {
    ::android::sp<IPower> service = safeNoopInstance();
    assert(service.get() != nullptr);
    for (int32_t handle : {0, 1, -2, 1 << 30, -(1 << 30)}) {
        replayExitPerfService(service.get(), handle);
    }
    assert(::android::hardware::details::gUncheckedErrorStatusAborts == 0);
}

void checkUncheckedOkReturnIsNotFatal() {
    for (int attempt = 0; attempt < 64; ++attempt) {
        ::android::hardware::Return<void> value = ::android::hardware::Void();
        (void)value;
    }
    assert(::android::hardware::details::gUncheckedErrorStatusAborts == 0);
    ::android::hardware::Return<void> checkedError(
            ::android::hardware::Status::fromExceptionCode(1));
    assert(checkedError.isOk() == false);
    assert(::android::hardware::details::gUncheckedErrorStatusAborts == 0);
}

}

int main() {
    armExitTimeScenarioUser();
    checkSlotConstants();
    checkVtableSlotIdentity();
    checkVirtualBaseOffset();
    checkGetServiceIsNeverNull();
    checkSingletonSurvivesReleaseCycles();
    checkProductionScenarioPathIsSafe();
    checkUncheckedOkReturnIsNotFatal();
    std::printf(
            "PASS power@2.0 shim ABI: getService non-null, vptr+0xd0 scnUnreg, vptr+0xe0 "
            "scnDisable, vbase offset at vptr-0x18, unchecked Return<void> teardown safe, "
            "singleton survives 1000 release cycles and stays usable at exit time\n");
    return 0;
}
