// SPDX-FileCopyrightText: 2026 The LineageOS Project
// SPDX-License-Identifier: Apache-2.0

#include "pq_v2_0_shim.h"

#include "CameraPqLayout.h"

#ifndef MINDONE_PQ_V2_0_HOST_ABI
#include <android-base/logging.h>
#include <android-base/properties.h>
#include <cutils/ashmem.h>
#include <cutils/native_handle.h>
#include <dlfcn.h>
#include <sys/mman.h>
#include <unistd.h>
#endif

#include <mutex>
#include <utility>

namespace vendor::mediatek::hardware::pq::V2_0 {

namespace {

#ifndef MINDONE_PQ_V2_0_HOST_ABI
constexpr char kPqCustLib[] = "/vendor/lib64/mt6789/libpq_cust_base.so";
constexpr char kPqCustLibFallback[] = "/vendor/lib64/libpq_cust_base.so";

mindone::camera_pq::PqPropertySnapshot readCameraPqProperties() {
    mindone::camera_pq::PqPropertySnapshot props;
    props.scltm = ::android::base::GetIntProperty("ro.vendor.pq.mtk_scltm_support", 0);
    props.caltm = ::android::base::GetIntProperty("ro.vendor.pq.mtk_caltm_support", 1);
    props.clearZoom = ::android::base::GetIntProperty("ro.vendor.pq.mtk_clearzoom_support", 0);
    props.hfg = ::android::base::GetIntProperty("ro.vendor.pq.mtk_hfg_support", 0);
    props.ds = ::android::base::GetIntProperty("ro.vendor.pq.mtk_ds_support", 0);
    props.mdpCcorr = ::android::base::GetIntProperty("ro.vendor.pq.mtk_mdp_ccorr_support", 0);
    return props;
}
#endif

struct InProcessPictureQuality : public IPictureQuality {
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

    ::android::hardware::Return<Result> setColorRegion(int32_t, int32_t, int32_t, int32_t,
                                                       int32_t) override {
        return unsupported();
    }
    ::android::hardware::Return<void> getColorRegion(
            std::function<void(Result, const dispPQWinParams&)>) override {
        return ok();
    }
    ::android::hardware::Return<Result> setPQMode(int32_t, int32_t) override {
        return unsupported();
    }
    ::android::hardware::Return<Result> setTDSHPFlag(int32_t) override { return unsupported(); }
    ::android::hardware::Return<void> getTDSHPFlag(
            std::function<void(Result, int32_t)> _hidl_cb) override {
        if (_hidl_cb) _hidl_cb(Result::NOT_SUPPORTED, 0);
        return ok();
    }
    ::android::hardware::Return<void> getMappedColorIndex(
            int32_t, int32_t, std::function<void(Result, const dispPQIndexParams&)>) override {
        return ok();
    }
    ::android::hardware::Return<void> getMappedTDSHPIndex(
            int32_t, int32_t, std::function<void(Result, const dispPQIndexParams&)>) override {
        return ok();
    }
    ::android::hardware::Return<void> getColorIndex(
            int32_t, int32_t, std::function<void(Result, const dispPQIndexParams&)>) override {
        return ok();
    }
    ::android::hardware::Return<void> getTDSHPIndex(
            int32_t, int32_t, std::function<void(Result, const dispPQIndexParams&)>) override {
        return ok();
    }
    ::android::hardware::Return<Result> setPQIndex(int32_t, int32_t, int32_t, int32_t,
                                                   int32_t) override {
        return unsupported();
    }
    ::android::hardware::Return<Result> setDISPScenario(int32_t, int32_t) override {
        return unsupported();
    }
    ::android::hardware::Return<Result> setFeatureSwitch(PQFeatureID, uint32_t) override {
        return unsupported();
    }
    ::android::hardware::Return<void> getFeatureSwitch(
            PQFeatureID, std::function<void(Result, uint32_t)> _hidl_cb) override {
        if (_hidl_cb) _hidl_cb(Result::NOT_SUPPORTED, 0);
        return ok();
    }
    ::android::hardware::Return<Result> enableBlueLight(bool, int32_t) override {
        return unsupported();
    }
    ::android::hardware::Return<void> getBlueLightEnabled(
            std::function<void(Result, bool)> _hidl_cb) override {
        if (_hidl_cb) _hidl_cb(Result::NOT_SUPPORTED, false);
        return ok();
    }
    ::android::hardware::Return<Result> setBlueLightStrength(int32_t, int32_t) override {
        return unsupported();
    }
    ::android::hardware::Return<void> getBlueLightStrength(
            std::function<void(Result, int32_t)> _hidl_cb) override {
        if (_hidl_cb) _hidl_cb(Result::NOT_SUPPORTED, 0);
        return ok();
    }
    ::android::hardware::Return<Result> enableChameleon(bool, int32_t) override {
        return unsupported();
    }
    ::android::hardware::Return<void> getChameleonEnabled(
            std::function<void(Result, bool)> _hidl_cb) override {
        if (_hidl_cb) _hidl_cb(Result::NOT_SUPPORTED, false);
        return ok();
    }
    ::android::hardware::Return<Result> setChameleonStrength(int32_t, int32_t) override {
        return unsupported();
    }
    ::android::hardware::Return<void> getChameleonStrength(
            std::function<void(Result, int32_t)> _hidl_cb) override {
        if (_hidl_cb) _hidl_cb(Result::NOT_SUPPORTED, 0);
        return ok();
    }
    ::android::hardware::Return<Result> setTuningField(int32_t, int32_t, int32_t) override {
        return unsupported();
    }
    ::android::hardware::Return<void> getTuningField(
            int32_t, int32_t, std::function<void(Result, int32_t)> _hidl_cb) override {
        if (_hidl_cb) _hidl_cb(Result::NOT_SUPPORTED, 0);
        return ok();
    }

    ::android::hardware::Return<void> getAshmem(getAshmem_cb _hidl_cb) override {
        ::android::hardware::hidl_memory mem;
        const bool ready = ensureAshmemLocked(&mem);
        if (_hidl_cb) {
            _hidl_cb(ready ? Result::OK : Result::NOT_SUPPORTED, mem);
        }
        return ok();
    }

    ::android::hardware::Return<Result> setAmbientLightCT(double, double, double) override {
        return unsupported();
    }
    ::android::hardware::Return<Result> setAmbientLightRGBW(int32_t, int32_t, int32_t,
                                                            int32_t) override {
        return unsupported();
    }
    ::android::hardware::Return<Result> setGammaIndex(int32_t, int32_t) override {
        return unsupported();
    }
    ::android::hardware::Return<void> getGammaIndex(
            std::function<void(Result, int32_t)> _hidl_cb) override {
        if (_hidl_cb) _hidl_cb(Result::NOT_SUPPORTED, 0);
        return ok();
    }
    ::android::hardware::Return<Result> setExternalPanelNits(uint32_t) override {
        return unsupported();
    }
    ::android::hardware::Return<void> getExternalPanelNits(
            std::function<void(Result, uint32_t)> _hidl_cb) override {
        if (_hidl_cb) _hidl_cb(Result::NOT_SUPPORTED, 0);
        return ok();
    }
    ::android::hardware::Return<Result> setColorTransform(const void*, int32_t, int32_t) override {
        return unsupported();
    }
    ::android::hardware::Return<void> execIoctl(
            const dispPQIoctlParams&, std::function<void(Result, const dispPQIoctlParams&)>) override {
        return ok();
    }
    ::android::hardware::Return<Result> setRGBGain(uint32_t, uint32_t, uint32_t, int32_t) override {
        return unsupported();
    }
    ::android::hardware::Return<Result> setGlobalPQSwitch(int32_t) override {
        return unsupported();
    }
    ::android::hardware::Return<void> getGlobalPQSwitch(getGlobalPQSwitch_cb _hidl_cb) override {
        if (_hidl_cb) _hidl_cb(Result::OK, 0);
        return ok();
    }
    ::android::hardware::Return<Result> setGlobalPQStrength(int32_t) override {
        return unsupported();
    }
    ::android::hardware::Return<void> getGlobalPQStrength(
            getGlobalPQStrength_cb _hidl_cb) override {
        if (_hidl_cb) _hidl_cb(Result::OK, 0);
        return ok();
    }
    ::android::hardware::Return<void> getGlobalPQStrengthRange(
            getGlobalPQStrengthRange_cb _hidl_cb) override {
        if (_hidl_cb) _hidl_cb(Result::OK, 255);
        return ok();
    }
    ::android::hardware::Return<void> getGlobalPQIndex(
            std::function<void(Result, const globalPQIndex_t&)>) override {
        return ok();
    }
    ::android::hardware::Return<Result> setGlobalPQStableStatus(int32_t) override {
        return unsupported();
    }
    ::android::hardware::Return<void> getGlobalPQStableStatus(
            getGlobalPQStableStatus_cb _hidl_cb) override {
        if (_hidl_cb) _hidl_cb(Result::OK, 0);
        return ok();
    }

  private:
    static ::android::hardware::Return<void> ok() { return ::android::hardware::Void(); }
    static ::android::hardware::Return<Result> unsupported() {
        return ::android::hardware::Return<Result>(Result::NOT_SUPPORTED);
    }

    bool ensureAshmemLocked(::android::hardware::hidl_memory* out) {
        std::lock_guard<std::mutex> lock(mMutex);
        if (!mHasAshmem) {
#ifdef MINDONE_PQ_V2_0_HOST_ABI
            mHostBacking.resize(mindone::camera_pq::kAshmemSize);
            if (!mindone::camera_pq::populatePqAshmem(mHostBacking.data(), mHostBacking.size(),
                                                      nullptr, 0,
                                                      mindone::camera_pq::PqPropertySnapshot{})) {
                return false;
            }
            mAshmem = ::android::hardware::hidl_memory("ashmem", mHostBacking.data(),
                                                       mindone::camera_pq::kAshmemSize);
            mHasAshmem = true;
#else
            const int fd =
                    ashmem_create_region("camera-pq-ashmem", mindone::camera_pq::kAshmemSize);
            if (fd < 0) {
                LOG(ERROR) << "ashmem_create_region failed";
                return false;
            }
            void* addr = mmap(nullptr, mindone::camera_pq::kAshmemSize, PROT_READ | PROT_WRITE,
                              MAP_SHARED, fd, 0);
            if (addr == MAP_FAILED) {
                LOG(ERROR) << "mmap failed for camera PQ ashmem";
                close(fd);
                return false;
            }
            const uint8_t* tdshp = nullptr;
            size_t tdshpSize = 0;
            void* dlHandle = dlopen(kPqCustLib, RTLD_NOW);
            if (dlHandle == nullptr) {
                dlHandle = dlopen(kPqCustLibFallback, RTLD_NOW);
            }
            if (dlHandle != nullptr) {
                const void* sym = dlsym(dlHandle, "tdshpindex");
                if (sym != nullptr) {
                    tdshp = static_cast<const uint8_t*>(sym);
                    tdshpSize = mindone::camera_pq::kTdshpIndexSizeBytes;
                }
            }
            const bool populated = mindone::camera_pq::populatePqAshmem(
                    static_cast<uint8_t*>(addr), mindone::camera_pq::kAshmemSize, tdshp, tdshpSize,
                    readCameraPqProperties());
            munmap(addr, mindone::camera_pq::kAshmemSize);
            if (dlHandle != nullptr) dlclose(dlHandle);
            if (!populated) {
                close(fd);
                return false;
            }
            native_handle_t* nh = native_handle_create(1, 0);
            if (nh == nullptr) {
                close(fd);
                return false;
            }
            nh->data[0] = fd;
            ::android::hardware::hidl_handle hh;
            hh.setTo(nh, true);
            mAshmem = ::android::hardware::hidl_memory("ashmem", std::move(hh),
                                                       mindone::camera_pq::kAshmemSize);
            mHasAshmem = true;
            LOG(INFO) << "in-process camera PQ ashmem ready (" << mindone::camera_pq::kAshmemSize
                      << " B, tdshp=" << tdshpSize << " B)";
#endif
        }
        *out = mAshmem;
        return true;
    }

    std::mutex mMutex;
    ::android::hardware::hidl_memory mAshmem;
#ifdef MINDONE_PQ_V2_0_HOST_ABI
    std::vector<uint8_t> mHostBacking;
#endif
    bool mHasAshmem = false;
};

}

IPictureQuality::~IPictureQuality() = default;

bool IPictureQuality::isRemote() const {
    return false;
}

::android::sp<IPictureQuality> inProcessPqInstance() {
    static const auto* instance =
            new ::android::sp<IPictureQuality>(::android::sp<InProcessPictureQuality>::make());
    return *instance;
}

::android::sp<IPictureQuality> IPictureQuality::getService(const std::string&, bool) {
    return inProcessPqInstance();
}

::android::sp<IPictureQuality> IPictureQuality::tryGetService(const std::string&, bool) {
    return inProcessPqInstance();
}

}
