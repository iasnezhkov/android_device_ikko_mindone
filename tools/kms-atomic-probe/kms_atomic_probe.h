/*
 * SPDX-FileCopyrightText: 2026 The LineageOS Project
 * SPDX-License-Identifier: Apache-2.0
 */

#pragma once

#include "kms_uapi.h"

#include <cstdint>
#include <string>
#include <vector>

namespace mindone::kms {

enum class PropKind {
    Unknown,
    Range,
    SignedRange,
    Enum,
    Bitmask,
    Blob,
    Object,
};

enum class PropRole {
    Other,
    Zpos,
    Alpha,
    PixelBlendMode,
    InFenceFd,
    OutFencePtr,
    ModeId,
    CrtcLyeIdx,
    CrtcDispModeIdx,
    Active,
    CrtcId,
    FbId,
    PlaneType,
    InFormats,
    Ctm,
    GammaLut,
    DegammaLut,
    ColorEncoding,
    ColorRange,
    Rotation,
};

struct FormatModifierPair {
    uint32_t fourcc = 0;
    uint64_t modifier = 0;
};

struct PropEnumValue {
    uint64_t value = 0;
    std::string name;
};

struct PropertyInfo {
    uint32_t id = 0;
    std::string name;
    PropKind kind = PropKind::Unknown;
    PropRole role = PropRole::Other;
    bool immutable = false;
    bool atomic = false;
    uint64_t value = 0;
    std::vector<uint64_t> range;
    std::vector<PropEnumValue> enums;
};

struct ModeInfo {
    uint32_t clock_khz = 0;
    uint32_t hdisplay = 0;
    uint32_t hsync_start = 0;
    uint32_t hsync_end = 0;
    uint32_t htotal = 0;
    uint32_t vdisplay = 0;
    uint32_t vsync_start = 0;
    uint32_t vsync_end = 0;
    uint32_t vtotal = 0;
    uint32_t vscan = 0;
    uint32_t vrefresh_reported = 0;
    uint32_t flags = 0;
    uint32_t type = 0;
    std::string name;
};

struct PlaneInfo {
    uint32_t id = 0;
    uint32_t crtc_id = 0;
    uint32_t fb_id = 0;
    uint32_t possible_crtcs = 0;
    uint32_t plane_type = kPlaneTypeOverlay;
    std::vector<uint32_t> formats;
    std::vector<PropertyInfo> props;
};

struct CrtcInfo {
    uint32_t id = 0;
    uint32_t index = 0;
    bool mode_valid = false;
    ModeInfo mode;
    std::vector<PropertyInfo> props;
};

struct ConnectorInfo {
    uint32_t id = 0;
    uint32_t type = 0;
    uint32_t type_id = 0;
    uint32_t connection = 0;
    uint32_t mm_width = 0;
    uint32_t mm_height = 0;
    std::vector<uint32_t> encoders;
    std::vector<ModeInfo> modes;
    std::vector<PropertyInfo> props;
};

struct ProbeReport {
    std::string device;
    std::string driver_name;
    std::string driver_desc;
    uint32_t driver_major = 0;
    uint32_t driver_minor = 0;
    uint32_t driver_patch = 0;
    bool universal_planes = false;
    bool atomic = false;
    bool drm_master = false;
    std::vector<ConnectorInfo> connectors;
    std::vector<CrtcInfo> crtcs;
    std::vector<PlaneInfo> planes;
    std::vector<std::string> notes;
};

struct AtomicItem {
    uint32_t object_id = 0;
    uint32_t property_id = 0;
    uint64_t value = 0;
};

struct AtomicRequest {
    std::vector<uint32_t> objs;
    std::vector<uint32_t> count_props;
    std::vector<uint32_t> props;
    std::vector<uint64_t> values;
};

struct AtomicTestCase {
    std::string name;
    bool ok = false;
    int32_t err = 0;
    std::string detail;
};

uint64_t modeVrefreshMilliHz(const ModeInfo& mode);
std::string modeVrefreshText(const ModeInfo& mode);
PropRole classifyProperty(const std::string& name);
PropKind classifyPropertyKind(uint32_t flags);
std::string propKindName(PropKind kind);
std::string propRoleName(PropRole role);
std::string fourccName(uint32_t fourcc);
std::string connectorTypeName(uint32_t type);
std::string connectorName(const ConnectorInfo& connector);
uint32_t planeTypeFromProperty(const PropertyInfo* type_prop);
std::string planeTypeName(uint32_t plane_type);
const PropertyInfo* findProperty(const std::vector<PropertyInfo>& props, PropRole role);
const PropertyInfo* findPropertyByName(const std::vector<PropertyInfo>& props,
                                       const std::string& name);

AtomicRequest buildAtomicRequest(const std::vector<AtomicItem>& items);
bool parseInFormatsBlob(const uint8_t* data, size_t size, std::vector<FormatModifierPair>* out);
bool hasFormatModifier(const std::vector<FormatModifierPair>& pairs, uint32_t fourcc,
                       uint64_t modifier);
bool afbc32x8MinSize(uint32_t width, uint32_t height, uint32_t pitch, uint32_t bpp,
                     uint64_t* out_size);
ColorCtmRaw encodeCtmS31_32(const double matrix[9]);
std::string jsonEscape(const std::string& in);
std::string formatJson(const ProbeReport& report, const std::vector<AtomicTestCase>& tests);
std::string formatHuman(const ProbeReport& report, const std::vector<AtomicTestCase>& tests);

}
