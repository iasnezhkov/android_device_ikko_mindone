/*
 * SPDX-FileCopyrightText: 2026 The LineageOS Project
 * SPDX-License-Identifier: Apache-2.0
 */

#include <dlfcn.h>
#include <pthread.h>

#include <cstddef>
#include <cstdint>
#include <cstring>

#include <android/hardware/graphics/mapper/IMapper.h>

#ifndef MINDONE_REAL_MAPPER_PATH
#define MINDONE_REAL_MAPPER_PATH "/vendor/lib64/hw/mt6789/mapper.mediatek.so"
#endif

extern "C" AIMapper_Error AIMapper_loadIMapper(AIMapper* _Nullable* _Nonnull outImplementation);

namespace {

constexpr int64_t kSmpte2094_50 = 24;
constexpr char kStandardMetadataTypeName[] =
        "android.hardware.graphics.common.StandardMetadataType";

AIMapper* sRealMapper = nullptr;
AIMapper sWrapped;
pthread_once_t sLoadOnce = PTHREAD_ONCE_INIT;

bool isStandardSmpte2094_50(AIMapper_MetadataType metadataType) {
    return metadataType.value == kSmpte2094_50 && metadataType.name != nullptr &&
            std::strcmp(metadataType.name, kStandardMetadataTypeName) == 0;
}

int32_t getStandardMetadataHook(buffer_handle_t _Nonnull buffer, int64_t standardMetadataType,
                                void* _Nullable destBuffer, size_t destBufferSize) {
    if (buffer == nullptr) {
        return -static_cast<int32_t>(AIMAPPER_ERROR_BAD_BUFFER);
    }
    if (standardMetadataType == kSmpte2094_50) {
        return -static_cast<int32_t>(AIMAPPER_ERROR_UNSUPPORTED);
    }
    return sRealMapper->v5.getStandardMetadata(buffer, standardMetadataType, destBuffer,
                                               destBufferSize);
}

int32_t getMetadataHook(buffer_handle_t _Nonnull buffer, AIMapper_MetadataType metadataType,
                        void* _Nullable destBuffer, size_t destBufferSize) {
    if (buffer == nullptr) {
        return -static_cast<int32_t>(AIMAPPER_ERROR_BAD_BUFFER);
    }
    if (isStandardSmpte2094_50(metadataType)) {
        return -static_cast<int32_t>(AIMAPPER_ERROR_UNSUPPORTED);
    }
    return sRealMapper->v5.getMetadata(buffer, metadataType, destBuffer, destBufferSize);
}

AIMapper_Error setStandardMetadataHook(buffer_handle_t _Nonnull buffer,
                                       int64_t standardMetadataType,
                                       const void* _Nonnull metadata, size_t metadataSize) {
    if (buffer == nullptr) {
        return AIMAPPER_ERROR_BAD_BUFFER;
    }
    if (standardMetadataType == kSmpte2094_50) {
        return AIMAPPER_ERROR_UNSUPPORTED;
    }
    return sRealMapper->v5.setStandardMetadata(buffer, standardMetadataType, metadata,
                                               metadataSize);
}

AIMapper_Error setMetadataHook(buffer_handle_t _Nonnull buffer,
                               AIMapper_MetadataType metadataType, const void* _Nonnull metadata,
                               size_t metadataSize) {
    if (buffer == nullptr) {
        return AIMAPPER_ERROR_BAD_BUFFER;
    }
    if (isStandardSmpte2094_50(metadataType)) {
        return AIMAPPER_ERROR_UNSUPPORTED;
    }
    return sRealMapper->v5.setMetadata(buffer, metadataType, metadata, metadataSize);
}

void loadRealMapper() {
    void* library = dlopen(MINDONE_REAL_MAPPER_PATH, RTLD_NOW | RTLD_LOCAL);
    if (library == nullptr) {
        return;
    }
    auto loadIMapper = reinterpret_cast<AIMapper_Error (*)(AIMapper**)>(
            dlsym(library, "AIMapper_loadIMapper"));
    if (loadIMapper == nullptr || loadIMapper == &AIMapper_loadIMapper) {
        dlclose(library);
        return;
    }
    AIMapper* mapper = nullptr;
    if (loadIMapper(&mapper) != AIMAPPER_ERROR_NONE || mapper == nullptr ||
        mapper->version < AIMAPPER_VERSION_5) {
        dlclose(library);
        return;
    }
    if (mapper->v5.getStandardMetadata == nullptr || mapper->v5.getMetadata == nullptr ||
        mapper->v5.setStandardMetadata == nullptr || mapper->v5.setMetadata == nullptr) {
        dlclose(library);
        return;
    }
    sWrapped.version = AIMAPPER_VERSION_5;
    sWrapped.v5 = mapper->v5;
    sWrapped.v5.getStandardMetadata = getStandardMetadataHook;
    sWrapped.v5.getMetadata = getMetadataHook;
    sWrapped.v5.setStandardMetadata = setStandardMetadataHook;
    sWrapped.v5.setMetadata = setMetadataHook;
    sRealMapper = mapper;
}

}

extern "C" uint32_t ANDROID_HAL_MAPPER_VERSION = AIMAPPER_VERSION_5;

extern "C" AIMapper_Error AIMapper_loadIMapper(AIMapper* _Nullable* _Nonnull outImplementation) {
    if (outImplementation == nullptr) {
        return AIMAPPER_ERROR_BAD_VALUE;
    }
    pthread_once(&sLoadOnce, loadRealMapper);
    if (sRealMapper == nullptr) {
        return AIMAPPER_ERROR_UNSUPPORTED;
    }
    *outImplementation = &sWrapped;
    return AIMAPPER_ERROR_NONE;
}
