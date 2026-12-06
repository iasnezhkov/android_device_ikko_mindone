/*
 * SPDX-FileCopyrightText: 2026 The LineageOS Project
 * SPDX-License-Identifier: Apache-2.0
 */

#define LOG_TAG "mindone-camera-pq"

#include "CameraPqLayout.h"

#include <android-base/logging.h>
#include <android-base/properties.h>
#include <android/hidl/base/1.0/BnHwBase.h>
#include <android/hidl/manager/1.0/IServiceManager.h>
#include <cutils/ashmem.h>
#include <cutils/native_handle.h>
#include <dlfcn.h>
#include <hidl/HidlTransportSupport.h>
#include <hidl/ServiceManagement.h>
#include <hidl/Static.h>
#include <hidl/Status.h>
#include <hwbinder/Parcel.h>
#include <sys/mman.h>
#include <unistd.h>

#include <array>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <mutex>

namespace {

using ::android::sp;
using ::android::status_t;
using ::android::hardware::IBinder;
using ::android::hardware::Parcel;
using ::android::hardware::Return;
using ::android::hardware::Status;
using ::android::hardware::hidl_array;
using ::android::hardware::hidl_handle;
using ::android::hardware::hidl_memory;
using ::android::hardware::hidl_string;
using ::android::hardware::hidl_vec;
using ::android::hardware::writeEmbeddedToParcel;
using ::android::hardware::writeToParcel;
using ::android::hidl::base::V1_0::BnHwBase;
using ::android::hidl::base::V1_0::IBase;

constexpr char kPqDescriptor[] = "vendor.mediatek.hardware.pq@2.0::IPictureQuality";
constexpr char kBaseDescriptor[] = "android.hidl.base@1.0::IBase";
constexpr char kPqCustLib[] = "/vendor/lib64/mt6789/libpq_cust_base.so";

constexpr uint32_t kTxGetAshmem = 24;
constexpr uint32_t kTxGetGlobalPQSwitch = 35;
constexpr uint32_t kTxGetGlobalPQStrength = 37;
constexpr uint32_t kTxGetGlobalPQStrengthRange = 38;
constexpr uint32_t kTxGetGlobalPQStableStatus = 41;
constexpr int32_t kResultOk = 0;
constexpr int32_t kResultNotSupported = 1;

constexpr std::array<uint8_t, 32> kPqHash = {
        0x31, 0x3f, 0xe2, 0xf9, 0xd0, 0xac, 0x38, 0x8d,
        0x59, 0xd4, 0x66, 0xfe, 0x94, 0xae, 0xb8, 0x4e,
        0xdf, 0x74, 0x62, 0x9a, 0x46, 0x81, 0x1a, 0x51,
        0x6a, 0xcb, 0x14, 0x93, 0xe4, 0xff, 0x3d, 0xee,
};

constexpr std::array<uint8_t, 32> kBaseHash = {
        0xec, 0x7f, 0xd7, 0x9e, 0xd0, 0x2d, 0xfa, 0x85,
        0xbc, 0x49, 0x94, 0x26, 0xad, 0xae, 0x3e, 0xbe,
        0x23, 0xef, 0x05, 0x24, 0xf3, 0xcd, 0x69, 0x57,
        0x13, 0x93, 0x24, 0xb8, 0x3b, 0x18, 0xca, 0x4c,
};

mindone::camera_pq::PqPropertySnapshot readCameraPqProperties() {
    mindone::camera_pq::PqPropertySnapshot props;
    props.scltm = ::android::base::GetIntProperty("ro.vendor.pq.mtk_scltm_support", 0);
    props.caltm = ::android::base::GetIntProperty("ro.vendor.pq.mtk_caltm_support", 1);
    props.clearZoom = ::android::base::GetIntProperty("ro.vendor.pq.mtk_clearzoom_support", 1);
    props.hfg = ::android::base::GetIntProperty("ro.vendor.pq.mtk_hfg_support", 0);
    props.dre30 = ::android::base::GetIntProperty("ro.vendor.pq.mtk_dre30_support", 0);
    props.ds = ::android::base::GetIntProperty("ro.vendor.pq.mtk_ds_support", 0);
    props.aal = 0;
    props.mdpCcorr = ::android::base::GetIntProperty("ro.vendor.pq.mtk_mdp_ccorr_support", 0);
    return props;
}

class CameraPqBase : public IBase {
  public:
    bool initAshmem() {
        std::lock_guard<std::mutex> lock(mMutex);
        if (mHasAshmem) return true;
        const int fd = ashmem_create_region("camera-pq-ashmem", mindone::camera_pq::kAshmemSize);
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
        if (dlHandle != nullptr) {
            const void* sym = dlsym(dlHandle, "tdshpindex");
            if (sym != nullptr) {
                tdshp = static_cast<const uint8_t*>(sym);
                tdshpSize = mindone::camera_pq::kTdshpIndexSizeBytes;
            }
        }
        const bool ok = mindone::camera_pq::populatePqAshmem(
                static_cast<uint8_t*>(addr), mindone::camera_pq::kAshmemSize, tdshp, tdshpSize,
                readCameraPqProperties());
        munmap(addr, mindone::camera_pq::kAshmemSize);
        if (dlHandle != nullptr) dlclose(dlHandle);
        if (!ok) {
            close(fd);
            return false;
        }
        native_handle_t* nh = native_handle_create(1, 0);
        if (nh == nullptr) {
            close(fd);
            return false;
        }
        nh->data[0] = fd;
        hidl_handle hh;
        hh.setTo(nh, true);
        mAshmem = hidl_memory("ashmem", std::move(hh), mindone::camera_pq::kAshmemSize);
        mHasAshmem = true;
        LOG(INFO) << "camera PQ ashmem ready (" << mindone::camera_pq::kAshmemSize
                  << " B, tdshp=" << tdshpSize << " B)";
        return true;
    }

    bool getAshmemCopy(hidl_memory* out) {
        std::lock_guard<std::mutex> lock(mMutex);
        if (!mHasAshmem) return false;
        *out = mAshmem;
        return true;
    }

    Return<void> interfaceChain(interfaceChain_cb _hidl_cb) override {
        hidl_vec<hidl_string> chain(2);
        chain[0] = kPqDescriptor;
        chain[1] = kBaseDescriptor;
        _hidl_cb(chain);
        return ::android::hardware::Void();
    }

    Return<void> interfaceDescriptor(interfaceDescriptor_cb _hidl_cb) override {
        _hidl_cb(kPqDescriptor);
        return ::android::hardware::Void();
    }

    Return<void> getHashChain(getHashChain_cb _hidl_cb) override {
        hidl_vec<hidl_array<uint8_t, 32>> hashes(2);
        std::memcpy(hashes[0].data(), kPqHash.data(), kPqHash.size());
        std::memcpy(hashes[1].data(), kBaseHash.data(), kBaseHash.size());
        _hidl_cb(hashes);
        return ::android::hardware::Void();
    }

  private:
    std::mutex mMutex;
    hidl_memory mAshmem;
    bool mHasAshmem = false;
};

class CameraPqBinder : public BnHwBase {
  public:
    explicit CameraPqBinder(const sp<CameraPqBase>& impl) : BnHwBase(impl), mImpl(impl) {}

    status_t onTransact(uint32_t code, const Parcel& data, Parcel* reply, uint32_t flags,
                        TransactCallback callback) override {
        switch (code) {
            case kTxGetAshmem: {
                if (!data.enforceInterface(kPqDescriptor)) return ::android::BAD_TYPE;
                hidl_memory mem;
                const int32_t result = mImpl->getAshmemCopy(&mem) ? kResultOk : kResultNotSupported;
                writeToParcel(Status::ok(), reply);
                reply->writeInt32(result);
                size_t parent = 0;
                status_t err = reply->writeBuffer(&mem, sizeof(mem), &parent);
                if (err == ::android::OK) {
                    err = writeEmbeddedToParcel(mem, reply, parent, 0);
                }
                if (err == ::android::OK) callback(*reply);
                return err;
            }
            case kTxGetGlobalPQSwitch:
            case kTxGetGlobalPQStrength:
            case kTxGetGlobalPQStableStatus: {
                if (!data.enforceInterface(kPqDescriptor)) return ::android::BAD_TYPE;
                writeToParcel(Status::ok(), reply);
                reply->writeInt32(kResultOk);
                reply->writeInt32(0);
                callback(*reply);
                return ::android::OK;
            }
            case kTxGetGlobalPQStrengthRange: {
                if (!data.enforceInterface(kPqDescriptor)) return ::android::BAD_TYPE;
                writeToParcel(Status::ok(), reply);
                reply->writeInt32(kResultOk);
                reply->writeInt32(255);
                callback(*reply);
                return ::android::OK;
            }
            default:
                return BnHwBase::onTransact(code, data, reply, flags, callback);
        }
    }

  private:
    sp<CameraPqBase> mImpl;
};

}

int main() {
    ::android::hardware::configureRpcThreadpool(4, true);
    auto service = sp<CameraPqBase>::make();
    if (!service->initAshmem()) {
        LOG(ERROR) << "continuing without pre-populated ashmem";
    }
    ::android::hardware::details::getBnConstructorMap().set(
            kPqDescriptor, [](void* raw) -> sp<IBinder> {
                return sp<CameraPqBinder>::make(sp<CameraPqBase>(static_cast<CameraPqBase*>(raw)));
            });
    const status_t rc = ::android::hardware::details::registerAsServiceInternal(service, "default");
    if (rc != ::android::OK) {
        LOG(ERROR) << "failed to register " << kPqDescriptor << "/default: " << rc;
        return EXIT_FAILURE;
    }
    LOG(INFO) << "registered camera-only " << kPqDescriptor << "/default";
    ::android::hardware::joinRpcThreadpool();
    return EXIT_FAILURE;
}
