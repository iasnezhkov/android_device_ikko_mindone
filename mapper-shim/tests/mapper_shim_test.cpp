/*
 * SPDX-FileCopyrightText: 2026 The LineageOS Project
 * SPDX-License-Identifier: Apache-2.0
 */

#include <dlfcn.h>

#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>

#include <android/hardware/graphics/mapper/IMapper.h>

struct MindOneFakeCounters {
    int importBuffer;
    int freeBuffer;
    int getMetadata;
    int getStandardMetadata;
    int setMetadata;
    int setStandardMetadata;
};

static const int32_t kFakeGetMetadataResult = 41;
static const int32_t kFakeGetStandardMetadataResult = 43;

#ifdef MINDONE_FAKE_VENDOR_MAPPER

namespace {

MindOneFakeCounters sCounters;
AIMapper* sFakeMapper = nullptr;
size_t sFakeMapperBytes = 0;

AIMapper_Error fakeImportBuffer(const native_handle_t* _Nonnull handle,
                                buffer_handle_t _Nullable* _Nonnull outBufferHandle) {
    sCounters.importBuffer++;
    *outBufferHandle = handle;
    return AIMAPPER_ERROR_NONE;
}

AIMapper_Error fakeFreeBuffer(buffer_handle_t _Nonnull) {
    sCounters.freeBuffer++;
    return AIMAPPER_ERROR_NONE;
}

AIMapper_Error fakeGetTransportSize(buffer_handle_t _Nonnull, uint32_t* _Nonnull outNumFds,
                                    uint32_t* _Nonnull outNumInts) {
    *outNumFds = 0;
    *outNumInts = 0;
    return AIMAPPER_ERROR_NONE;
}

AIMapper_Error fakeLock(buffer_handle_t _Nonnull, uint64_t, ARect, int,
                        void* _Nullable* _Nonnull outData) {
    *outData = nullptr;
    return AIMAPPER_ERROR_UNSUPPORTED;
}

AIMapper_Error fakeUnlock(buffer_handle_t _Nonnull, int* _Nonnull releaseFence) {
    *releaseFence = -1;
    return AIMAPPER_ERROR_NONE;
}

AIMapper_Error fakeFlushLockedBuffer(buffer_handle_t _Nonnull) {
    return AIMAPPER_ERROR_NONE;
}

AIMapper_Error fakeRereadLockedBuffer(buffer_handle_t _Nonnull) {
    return AIMAPPER_ERROR_NONE;
}

int32_t fakeGetMetadata(buffer_handle_t _Nonnull, AIMapper_MetadataType, void* _Nullable, size_t) {
    sCounters.getMetadata++;
    return kFakeGetMetadataResult;
}

int32_t fakeGetStandardMetadata(buffer_handle_t _Nonnull, int64_t, void* _Nullable, size_t) {
    sCounters.getStandardMetadata++;
    return kFakeGetStandardMetadataResult;
}

AIMapper_Error fakeSetMetadata(buffer_handle_t _Nonnull, AIMapper_MetadataType,
                               const void* _Nonnull, size_t) {
    sCounters.setMetadata++;
    return AIMAPPER_ERROR_NONE;
}

AIMapper_Error fakeSetStandardMetadata(buffer_handle_t _Nonnull, int64_t, const void* _Nonnull,
                                       size_t) {
    sCounters.setStandardMetadata++;
    return AIMAPPER_ERROR_NONE;
}

AIMapper_Error fakeListSupportedMetadataTypes(
        const AIMapper_MetadataTypeDescription* _Nullable* _Nonnull outDescriptionList,
        size_t* _Nonnull outNumberOfDescriptions) {
    *outDescriptionList = nullptr;
    *outNumberOfDescriptions = 0;
    return AIMAPPER_ERROR_NONE;
}

AIMapper_Error fakeDumpBuffer(buffer_handle_t _Nonnull, AIMapper_DumpBufferCallback _Nonnull,
                              void* _Null_unspecified) {
    return AIMAPPER_ERROR_UNSUPPORTED;
}

AIMapper_Error fakeDumpAllBuffers(AIMapper_BeginDumpBufferCallback _Nonnull,
                                  AIMapper_DumpBufferCallback _Nonnull, void* _Null_unspecified) {
    return AIMAPPER_ERROR_UNSUPPORTED;
}

AIMapper_Error fakeGetReservedRegion(buffer_handle_t _Nonnull,
                                     void* _Nullable* _Nonnull outReservedRegion,
                                     uint64_t* _Nonnull outReservedSize) {
    *outReservedRegion = nullptr;
    *outReservedSize = 0;
    return AIMAPPER_ERROR_NONE;
}

}

extern "C" MindOneFakeCounters* mindoneFakeCounters() {
    return &sCounters;
}

extern "C" void mindoneFakeReset() {
    std::memset(&sCounters, 0, sizeof(sCounters));
}

extern "C" AIMapper* mindoneFakeMapper() {
    return sFakeMapper;
}

extern "C" size_t mindoneFakeMapperBytes() {
    return sFakeMapperBytes;
}

extern "C" AIMapper_Error AIMapper_loadIMapper(AIMapper* _Nullable* _Nonnull outImplementation) {
    if (outImplementation == nullptr) {
        return AIMAPPER_ERROR_BAD_VALUE;
    }
    if (sFakeMapper == nullptr) {
        sFakeMapperBytes = offsetof(AIMapper, v6);
        void* raw = std::calloc(1, sFakeMapperBytes);
        if (raw == nullptr) {
            return AIMAPPER_ERROR_NO_RESOURCES;
        }
        AIMapper* mapper = static_cast<AIMapper*>(raw);
        mapper->version = AIMAPPER_VERSION_5;
        mapper->v5.importBuffer = fakeImportBuffer;
        mapper->v5.freeBuffer = fakeFreeBuffer;
        mapper->v5.getTransportSize = fakeGetTransportSize;
        mapper->v5.lock = fakeLock;
        mapper->v5.unlock = fakeUnlock;
        mapper->v5.flushLockedBuffer = fakeFlushLockedBuffer;
        mapper->v5.rereadLockedBuffer = fakeRereadLockedBuffer;
        mapper->v5.getMetadata = fakeGetMetadata;
        mapper->v5.getStandardMetadata = fakeGetStandardMetadata;
        mapper->v5.setMetadata = fakeSetMetadata;
        mapper->v5.setStandardMetadata = fakeSetStandardMetadata;
        mapper->v5.listSupportedMetadataTypes = fakeListSupportedMetadataTypes;
        mapper->v5.dumpBuffer = fakeDumpBuffer;
        mapper->v5.dumpAllBuffers = fakeDumpAllBuffers;
        mapper->v5.getReservedRegion = fakeGetReservedRegion;
        sFakeMapper = mapper;
    }
    *outImplementation = sFakeMapper;
    return AIMAPPER_ERROR_NONE;
}

extern "C" uint32_t ANDROID_HAL_MAPPER_VERSION = AIMAPPER_VERSION_5;

#else

namespace {

static const char kStandardMetadataTypeName[] =
        "android.hardware.graphics.common.StandardMetadataType";
static const char kVendorMetadataTypeName[] = "vendor.mediatek.foo";
static const int64_t kSmpte2094_50 = 24;
static const int64_t kSmpte2094_40 = 23;

int sFailures = 0;
int sChecks = 0;
buffer_handle_t sNullBuffer = nullptr;

void expectEq(const char* what, long long got, long long want) {
    sChecks++;
    if (got == want) {
        std::printf("    ok   %s = %lld\n", what, got);
        return;
    }
    std::printf("    FAIL %s: got %lld, want %lld\n", what, got, want);
    sFailures++;
}

void expectSame(const char* what, const void* got, const void* want) {
    sChecks++;
    if (got == want) {
        std::printf("    ok   %s\n", what);
        return;
    }
    std::printf("    FAIL %s: got %p, want %p\n", what, got, want);
    sFailures++;
}

void expectOther(const char* what, const void* got, const void* unwanted) {
    sChecks++;
    if (got != unwanted) {
        std::printf("    ok   %s\n", what);
        return;
    }
    std::printf("    FAIL %s: still %p\n", what, got);
    sFailures++;
}

AIMapper_MetadataType metadataType(const char* name, int64_t value) {
    AIMapper_MetadataType type;
    std::memset(&type, 0, sizeof(type));
    std::memcpy(&type.name, &name, sizeof(name));
    type.value = value;
    return type;
}

}

int main(int argc, char** argv) {
    if (argc != 3) {
        std::fprintf(stderr, "usage: mapper_shim_test SHIM_LIBRARY VENDOR_LIBRARY\n");
        return 2;
    }

    void* shim = dlopen(argv[1], RTLD_NOW | RTLD_LOCAL);
    if (shim == nullptr) {
        std::fprintf(stderr, "cannot dlopen %s: %s\n", argv[1], dlerror());
        return 2;
    }
    void* vendor = dlopen(argv[2], RTLD_NOW | RTLD_LOCAL);
    if (vendor == nullptr) {
        std::fprintf(stderr, "cannot dlopen %s: %s\n", argv[2], dlerror());
        return 2;
    }

    auto* version = static_cast<uint32_t*>(dlsym(shim, "ANDROID_HAL_MAPPER_VERSION"));
    auto load = reinterpret_cast<AIMapper_Error (*)(AIMapper**)>(
            dlsym(shim, "AIMapper_loadIMapper"));
    auto counters = reinterpret_cast<MindOneFakeCounters* (*)()>(
            dlsym(vendor, "mindoneFakeCounters"));
    auto reset = reinterpret_cast<void (*)()>(dlsym(vendor, "mindoneFakeReset"));
    auto vendorMapper = reinterpret_cast<AIMapper* (*)()>(dlsym(vendor, "mindoneFakeMapper"));
    auto vendorBytes = reinterpret_cast<size_t (*)()>(dlsym(vendor, "mindoneFakeMapperBytes"));
    if (version == nullptr || load == nullptr || counters == nullptr || reset == nullptr ||
        vendorMapper == nullptr || vendorBytes == nullptr) {
        std::fprintf(stderr, "missing exported symbol: %s\n", dlerror());
        return 2;
    }

    std::printf("  exported version symbol\n");
    expectEq("ANDROID_HAL_MAPPER_VERSION", *version, AIMAPPER_VERSION_5);

    std::printf("  AIMapper_loadIMapper contract\n");
    expectEq("AIMapper_loadIMapper(nullptr)", load(nullptr), AIMAPPER_ERROR_BAD_VALUE);
    AIMapper* mapper = nullptr;
    expectEq("AIMapper_loadIMapper(&mapper)", load(&mapper), AIMAPPER_ERROR_NONE);
    if (mapper == nullptr) {
        std::printf("    FAIL AIMapper_loadIMapper handed back a null implementation\n");
        return 1;
    }
    AIMapper* real = vendorMapper();
    if (real == nullptr) {
        std::printf("    FAIL the vendor mapper was never asked for an implementation\n");
        return 1;
    }
    expectEq("wrapped version", mapper->version, AIMAPPER_VERSION_5);
    expectOther("wrapper is a distinct AIMapper", mapper, real);
    AIMapper* again = nullptr;
    expectEq("AIMapper_loadIMapper(&again)", load(&again), AIMAPPER_ERROR_NONE);
    expectSame("repeated loads hand back one wrapper", again, mapper);

    std::printf("  vendor AIMapper is truncated to v5, so a struct copy would overrun it\n");
    expectEq("vendor allocation", static_cast<long long>(vendorBytes()),
             static_cast<long long>(offsetof(AIMapper, v6)));
    expectEq("vendor allocation is smaller than sizeof(AIMapper)",
             vendorBytes() < sizeof(AIMapper) ? 1 : 0, 1);

    std::printf("  untouched v5 entry points forward to the vendor mapper\n");
    expectSame("importBuffer", reinterpret_cast<const void*>(mapper->v5.importBuffer),
               reinterpret_cast<const void*>(real->v5.importBuffer));
    expectSame("freeBuffer", reinterpret_cast<const void*>(mapper->v5.freeBuffer),
               reinterpret_cast<const void*>(real->v5.freeBuffer));
    expectSame("getTransportSize", reinterpret_cast<const void*>(mapper->v5.getTransportSize),
               reinterpret_cast<const void*>(real->v5.getTransportSize));
    expectSame("lock", reinterpret_cast<const void*>(mapper->v5.lock),
               reinterpret_cast<const void*>(real->v5.lock));
    expectSame("unlock", reinterpret_cast<const void*>(mapper->v5.unlock),
               reinterpret_cast<const void*>(real->v5.unlock));
    expectSame("flushLockedBuffer", reinterpret_cast<const void*>(mapper->v5.flushLockedBuffer),
               reinterpret_cast<const void*>(real->v5.flushLockedBuffer));
    expectSame("rereadLockedBuffer", reinterpret_cast<const void*>(mapper->v5.rereadLockedBuffer),
               reinterpret_cast<const void*>(real->v5.rereadLockedBuffer));
    expectSame("listSupportedMetadataTypes",
               reinterpret_cast<const void*>(mapper->v5.listSupportedMetadataTypes),
               reinterpret_cast<const void*>(real->v5.listSupportedMetadataTypes));
    expectSame("dumpBuffer", reinterpret_cast<const void*>(mapper->v5.dumpBuffer),
               reinterpret_cast<const void*>(real->v5.dumpBuffer));
    expectSame("dumpAllBuffers", reinterpret_cast<const void*>(mapper->v5.dumpAllBuffers),
               reinterpret_cast<const void*>(real->v5.dumpAllBuffers));
    expectSame("getReservedRegion", reinterpret_cast<const void*>(mapper->v5.getReservedRegion),
               reinterpret_cast<const void*>(real->v5.getReservedRegion));

    std::printf("  the four metadata entry points are replaced\n");
    expectOther("getStandardMetadata",
                reinterpret_cast<const void*>(mapper->v5.getStandardMetadata),
                reinterpret_cast<const void*>(real->v5.getStandardMetadata));
    expectOther("getMetadata", reinterpret_cast<const void*>(mapper->v5.getMetadata),
                reinterpret_cast<const void*>(real->v5.getMetadata));
    expectOther("setStandardMetadata", reinterpret_cast<const void*>(mapper->v5.setStandardMetadata),
                reinterpret_cast<const void*>(real->v5.setStandardMetadata));
    expectOther("setMetadata", reinterpret_cast<const void*>(mapper->v5.setMetadata),
                reinterpret_cast<const void*>(real->v5.setMetadata));

    native_handle_t handle;
    std::memset(&handle, 0, sizeof(handle));
    handle.version = static_cast<int>(sizeof(native_handle_t));
    buffer_handle_t buffer = &handle;
    uint8_t payload[8];
    std::memset(payload, 0, sizeof(payload));
    const int32_t unsupported = -static_cast<int32_t>(AIMAPPER_ERROR_UNSUPPORTED);

    std::printf("  SMPTE2094_50 is answered without reaching the vendor mapper\n");
    reset();
    expectEq("getStandardMetadata(24)",
             mapper->v5.getStandardMetadata(buffer, kSmpte2094_50, nullptr, 0), unsupported);
    expectEq("vendor getStandardMetadata calls", counters()->getStandardMetadata, 0);
    expectEq("getMetadata({standard, 24})",
             mapper->v5.getMetadata(buffer, metadataType(kStandardMetadataTypeName, kSmpte2094_50),
                                    nullptr, 0),
             unsupported);
    expectEq("vendor getMetadata calls", counters()->getMetadata, 0);
    expectEq("setStandardMetadata(24)",
             mapper->v5.setStandardMetadata(buffer, kSmpte2094_50, payload, sizeof(payload)),
             AIMAPPER_ERROR_UNSUPPORTED);
    expectEq("vendor setStandardMetadata calls", counters()->setStandardMetadata, 0);
    expectEq("setMetadata({standard, 24})",
             mapper->v5.setMetadata(buffer, metadataType(kStandardMetadataTypeName, kSmpte2094_50),
                                    payload, sizeof(payload)),
             AIMAPPER_ERROR_UNSUPPORTED);
    expectEq("vendor setMetadata calls", counters()->setMetadata, 0);

    std::printf("  a null buffer handle is rejected before the SMPTE2094_50 short circuit\n");
    reset();
    const int32_t badBuffer = -static_cast<int32_t>(AIMAPPER_ERROR_BAD_BUFFER);
    expectEq("getStandardMetadata(nullptr, 24)",
             mapper->v5.getStandardMetadata(sNullBuffer, kSmpte2094_50, nullptr, 0), badBuffer);
    expectEq("getMetadata(nullptr, {standard, 24})",
             mapper->v5.getMetadata(sNullBuffer, metadataType(kStandardMetadataTypeName,
                                                              kSmpte2094_50),
                                    nullptr, 0),
             badBuffer);
    expectEq("setStandardMetadata(nullptr, 24)",
             mapper->v5.setStandardMetadata(sNullBuffer, kSmpte2094_50, payload, sizeof(payload)),
             AIMAPPER_ERROR_BAD_BUFFER);
    expectEq("setMetadata(nullptr, {standard, 24})",
             mapper->v5.setMetadata(sNullBuffer, metadataType(kStandardMetadataTypeName,
                                                              kSmpte2094_50),
                                    payload, sizeof(payload)),
             AIMAPPER_ERROR_BAD_BUFFER);
    expectEq("getStandardMetadata(nullptr, 23)",
             mapper->v5.getStandardMetadata(sNullBuffer, kSmpte2094_40, payload, sizeof(payload)),
             badBuffer);
    expectEq("setMetadata(nullptr, {vendor, 24})",
             mapper->v5.setMetadata(sNullBuffer, metadataType(kVendorMetadataTypeName,
                                                              kSmpte2094_50),
                                    payload, sizeof(payload)),
             AIMAPPER_ERROR_BAD_BUFFER);
    expectEq("vendor getStandardMetadata calls", counters()->getStandardMetadata, 0);
    expectEq("vendor getMetadata calls", counters()->getMetadata, 0);
    expectEq("vendor setStandardMetadata calls", counters()->setStandardMetadata, 0);
    expectEq("vendor setMetadata calls", counters()->setMetadata, 0);

    std::printf("  every other metadata query still reaches the vendor mapper\n");
    reset();
    expectEq("getStandardMetadata(23)",
             mapper->v5.getStandardMetadata(buffer, kSmpte2094_40, payload, sizeof(payload)),
             kFakeGetStandardMetadataResult);
    expectEq("vendor getStandardMetadata calls", counters()->getStandardMetadata, 1);
    expectEq("setStandardMetadata(23)",
             mapper->v5.setStandardMetadata(buffer, kSmpte2094_40, payload, sizeof(payload)),
             AIMAPPER_ERROR_NONE);
    expectEq("vendor setStandardMetadata calls", counters()->setStandardMetadata, 1);
    expectEq("getMetadata({standard, 23})",
             mapper->v5.getMetadata(buffer, metadataType(kStandardMetadataTypeName, kSmpte2094_40),
                                    payload, sizeof(payload)),
             kFakeGetMetadataResult);
    expectEq("getMetadata({vendor, 24})",
             mapper->v5.getMetadata(buffer, metadataType(kVendorMetadataTypeName, kSmpte2094_50),
                                    payload, sizeof(payload)),
             kFakeGetMetadataResult);
    expectEq("getMetadata({nullptr, 24})",
             mapper->v5.getMetadata(buffer, metadataType(nullptr, kSmpte2094_50), payload,
                                    sizeof(payload)),
             kFakeGetMetadataResult);
    expectEq("vendor getMetadata calls", counters()->getMetadata, 3);
    expectEq("setMetadata({vendor, 24})",
             mapper->v5.setMetadata(buffer, metadataType(kVendorMetadataTypeName, kSmpte2094_50),
                                    payload, sizeof(payload)),
             AIMAPPER_ERROR_NONE);
    expectEq("setMetadata({nullptr, 24})",
             mapper->v5.setMetadata(buffer, metadataType(nullptr, kSmpte2094_50), payload,
                                    sizeof(payload)),
             AIMAPPER_ERROR_NONE);
    expectEq("vendor setMetadata calls", counters()->setMetadata, 2);

    std::printf("  buffer import and release forward unchanged\n");
    reset();
    buffer_handle_t imported = nullptr;
    expectEq("importBuffer", mapper->v5.importBuffer(&handle, &imported), AIMAPPER_ERROR_NONE);
    expectSame("importBuffer handed back the vendor handle", imported, buffer);
    expectEq("vendor importBuffer calls", counters()->importBuffer, 1);
    expectEq("freeBuffer", mapper->v5.freeBuffer(imported), AIMAPPER_ERROR_NONE);
    expectEq("vendor freeBuffer calls", counters()->freeBuffer, 1);

    std::printf("  %d checks, %d failures\n", sChecks, sFailures);
    return sFailures == 0 ? 0 : 1;
}

#endif
