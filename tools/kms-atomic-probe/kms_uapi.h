/*
 * SPDX-FileCopyrightText: 2026 The LineageOS Project
 * SPDX-License-Identifier: Apache-2.0
 */

#pragma once

#include <cstdint>

#if defined(__linux__) && __has_include(<drm/drm.h>) && __has_include(<drm/drm_mode.h>)
#define MINDONE_KMS_HAVE_DRM_UAPI 1
#include <drm/drm.h>
#include <drm/drm_mode.h>
#include <sys/ioctl.h>
#if __has_include(<drm/drm_fourcc.h>)
#define MINDONE_KMS_HAVE_DRM_FOURCC 1
#include <drm/drm_fourcc.h>
#else
#define MINDONE_KMS_HAVE_DRM_FOURCC 0
#endif
#else
#define MINDONE_KMS_HAVE_DRM_UAPI 0
#define MINDONE_KMS_HAVE_DRM_FOURCC 0
#endif

namespace mindone::kms {

struct ModeInfoRaw {
    uint32_t clock;
    uint16_t hdisplay;
    uint16_t hsync_start;
    uint16_t hsync_end;
    uint16_t htotal;
    uint16_t hskew;
    uint16_t vdisplay;
    uint16_t vsync_start;
    uint16_t vsync_end;
    uint16_t vtotal;
    uint16_t vscan;
    uint32_t vrefresh;
    uint32_t flags;
    uint32_t type;
    char name[32];
};

struct AtomicRaw {
    uint32_t flags;
    uint32_t count_objs;
    uint64_t objs_ptr;
    uint64_t count_props_ptr;
    uint64_t props_ptr;
    uint64_t prop_values_ptr;
    uint64_t reserved;
    uint64_t user_data;
};

constexpr uint32_t kFlagInterlace = 1U << 4U;
constexpr uint32_t kFlagDblscan = 1U << 5U;
constexpr uint32_t kTypePreferred = 1U << 3U;

constexpr uint32_t kCapUniversalPlanes = 2U;
constexpr uint32_t kCapAtomic = 3U;

constexpr uint32_t kAtomicTestOnly = 0x0100U;
constexpr uint32_t kAtomicNonblock = 0x0200U;
constexpr uint32_t kAtomicAllowModeset = 0x0400U;
constexpr uint32_t kPageFlipEvent = 0x01U;

constexpr uint32_t kPlaneTypeOverlay = 0U;
constexpr uint32_t kPlaneTypePrimary = 1U;
constexpr uint32_t kPlaneTypeCursor = 2U;

constexpr uint32_t kPropPending = 1U << 0U;
constexpr uint32_t kPropRange = 1U << 1U;
constexpr uint32_t kPropImmutable = 1U << 2U;
constexpr uint32_t kPropEnum = 1U << 3U;
constexpr uint32_t kPropBlob = 1U << 4U;
constexpr uint32_t kPropBitmask = 1U << 5U;
constexpr uint32_t kPropObject = 1U << 6U;
constexpr uint32_t kPropSignedRange = 1U << 7U;

constexpr uint32_t kFormatXrgb8888 = 0x34325258U;
constexpr uint32_t kDumbBitsPerPixel = 32U;

#if MINDONE_KMS_HAVE_DRM_UAPI
static_assert(sizeof(ModeInfoRaw) == sizeof(struct drm_mode_modeinfo));
static_assert(offsetof(ModeInfoRaw, vrefresh) == offsetof(struct drm_mode_modeinfo, vrefresh));
static_assert(offsetof(ModeInfoRaw, flags) == offsetof(struct drm_mode_modeinfo, flags));
static_assert(offsetof(ModeInfoRaw, name) == offsetof(struct drm_mode_modeinfo, name));
static_assert(sizeof(AtomicRaw) == sizeof(struct drm_mode_atomic));
static_assert(offsetof(AtomicRaw, objs_ptr) == offsetof(struct drm_mode_atomic, objs_ptr));
static_assert(offsetof(AtomicRaw, prop_values_ptr) ==
              offsetof(struct drm_mode_atomic, prop_values_ptr));
static_assert(kFlagInterlace == DRM_MODE_FLAG_INTERLACE);
static_assert(kFlagDblscan == DRM_MODE_FLAG_DBLSCAN);
static_assert(kTypePreferred == DRM_MODE_TYPE_PREFERRED);
static_assert(kCapUniversalPlanes == DRM_CLIENT_CAP_UNIVERSAL_PLANES);
static_assert(kCapAtomic == DRM_CLIENT_CAP_ATOMIC);
static_assert(kAtomicTestOnly == DRM_MODE_ATOMIC_TEST_ONLY);
static_assert(kAtomicNonblock == DRM_MODE_ATOMIC_NONBLOCK);
static_assert(kAtomicAllowModeset == DRM_MODE_ATOMIC_ALLOW_MODESET);
static_assert(kPageFlipEvent == DRM_MODE_PAGE_FLIP_EVENT);
static_assert(kPropRange == DRM_MODE_PROP_RANGE);
static_assert(kPropImmutable == DRM_MODE_PROP_IMMUTABLE);
static_assert(kPropEnum == DRM_MODE_PROP_ENUM);
static_assert(kPropBlob == DRM_MODE_PROP_BLOB);
static_assert(kPropBitmask == DRM_MODE_PROP_BITMASK);
static_assert(kPropObject == DRM_MODE_PROP_OBJECT);
static_assert(kPropSignedRange == DRM_MODE_PROP_SIGNED_RANGE);
#if MINDONE_KMS_HAVE_DRM_FOURCC
static_assert(kFormatXrgb8888 == DRM_FORMAT_XRGB8888);
#endif
#endif

}
