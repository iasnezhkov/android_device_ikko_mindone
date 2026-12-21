/*
 * SPDX-FileCopyrightText: 2026 The LineageOS Project
 * SPDX-License-Identifier: Apache-2.0
 */

#include "kms_atomic_probe.h"

#include <cassert>
#include <cstdio>
#include <cstring>
#include <limits>
#include <string>

namespace {

using namespace mindone::kms;

ModeInfo panelMode96() {
    ModeInfo m;
    m.name = "1080x1240";
    m.clock_khz = 143270U;
    m.hdisplay = 1080U;
    m.hsync_start = 1108U;
    m.hsync_end = 1112U;
    m.htotal = 1148U;
    m.vdisplay = 1240U;
    m.vsync_start = 1282U;
    m.vsync_end = 1290U;
    m.vtotal = 1300U;
    m.vrefresh_reported = 96U;
    m.type = kTypePreferred;
    return m;
}

ModeInfo panelMode60() {
    ModeInfo m = panelMode96();
    m.vsync_start = 2062U;
    m.vsync_end = 2070U;
    m.vtotal = 2080U;
    m.vrefresh_reported = 60U;
    m.type = 0U;
    return m;
}

void checkVrefreshMath() {
    assert(modeVrefreshMilliHz(panelMode96()) == 96000ULL);
    assert(modeVrefreshText(panelMode96()) == "96.000");
    assert(modeVrefreshMilliHz(panelMode60()) == 60000ULL);
    assert(modeVrefreshText(panelMode60()) == "60.000");

    ModeInfo zero;
    assert(modeVrefreshMilliHz(zero) == 0ULL);
    zero.htotal = 100U;
    assert(modeVrefreshMilliHz(zero) == 0ULL);
    zero.vtotal = 100U;
    zero.clock_khz = 10U;
    assert(modeVrefreshMilliHz(zero) == 1000ULL);

    ModeInfo interlaced = panelMode96();
    interlaced.flags = kFlagInterlace;
    assert(modeVrefreshMilliHz(interlaced) == 191999ULL);

    ModeInfo dbl = panelMode96();
    dbl.flags = kFlagDblscan;
    assert(modeVrefreshMilliHz(dbl) == 48000ULL);

    ModeInfo scanned = panelMode96();
    scanned.vscan = 2U;
    assert(modeVrefreshMilliHz(scanned) == 48000ULL);
    scanned.vscan = 1U;
    assert(modeVrefreshMilliHz(scanned) == 96000ULL);

    ModeInfo rounding;
    rounding.clock_khz = 3U;
    rounding.htotal = 2U;
    rounding.vtotal = 1U;
    assert(modeVrefreshMilliHz(rounding) == 1500000ULL);
    assert(modeVrefreshText(rounding) == "1500.000");

    ModeInfo odd;
    odd.clock_khz = 1U;
    odd.htotal = 3U;
    odd.vtotal = 1U;
    assert(modeVrefreshMilliHz(odd) == 333333ULL);
    assert(modeVrefreshText(odd) == "333.333");
}

void checkPropertyTable() {
    assert(classifyProperty("zpos") == PropRole::Zpos);
    assert(classifyProperty("alpha") == PropRole::Alpha);
    assert(classifyProperty("pixel blend mode") == PropRole::PixelBlendMode);
    assert(classifyProperty("IN_FENCE_FD") == PropRole::InFenceFd);
    assert(classifyProperty("OUT_FENCE_PTR") == PropRole::OutFencePtr);
    assert(classifyProperty("MODE_ID") == PropRole::ModeId);
    assert(classifyProperty("CRTC_PROP_LYE_IDX") == PropRole::CrtcLyeIdx);
    assert(classifyProperty("CRTC_PROP_DISP_MODE_IDX") == PropRole::CrtcDispModeIdx);
    assert(classifyProperty("ACTIVE") == PropRole::Active);
    assert(classifyProperty("CRTC_ID") == PropRole::CrtcId);
    assert(classifyProperty("FB_ID") == PropRole::FbId);
    assert(classifyProperty("type") == PropRole::PlaneType);
    assert(classifyProperty("IN_FORMATS") == PropRole::InFormats);
    assert(classifyProperty("CTM") == PropRole::Ctm);
    assert(classifyProperty("GAMMA_LUT") == PropRole::GammaLut);
    assert(classifyProperty("DEGAMMA_LUT") == PropRole::DegammaLut);
    assert(classifyProperty("COLOR_ENCODING") == PropRole::ColorEncoding);
    assert(classifyProperty("COLOR_RANGE") == PropRole::ColorRange);
    assert(classifyProperty("rotation") == PropRole::Rotation);
    assert(classifyProperty("ZPOS") == PropRole::Other);
    assert(classifyProperty("") == PropRole::Other);
    assert(classifyProperty("SRC_W") == PropRole::Other);

    assert(propRoleName(PropRole::Zpos) == "zpos");
    assert(propRoleName(PropRole::CrtcDispModeIdx) == "CRTC_PROP_DISP_MODE_IDX");
    assert(propRoleName(PropRole::Other) == "other");

    assert(classifyPropertyKind(kPropRange) == PropKind::Range);
    assert(classifyPropertyKind(kPropSignedRange) == PropKind::SignedRange);
    assert(classifyPropertyKind(kPropEnum) == PropKind::Enum);
    assert(classifyPropertyKind(kPropBitmask) == PropKind::Bitmask);
    assert(classifyPropertyKind(kPropBlob) == PropKind::Blob);
    assert(classifyPropertyKind(kPropObject) == PropKind::Object);
    assert(classifyPropertyKind(0U) == PropKind::Unknown);
    assert(classifyPropertyKind(kPropRange | kPropImmutable) == PropKind::Range);
    assert(propKindName(PropKind::Bitmask) == "bitmask");
    assert(propKindName(PropKind::Unknown) == "unknown");

    std::vector<PropertyInfo> props;
    props.push_back({10U, "CRTC_ID", PropKind::Object, PropRole::CrtcId, false, true, 0U, {}, {}});
    props.push_back({11U, "zpos", PropKind::Range, PropRole::Zpos, true, true, 3U, {0U, 11U}, {}});
    assert(findProperty(props, PropRole::Zpos) != nullptr);
    assert(findProperty(props, PropRole::Zpos)->value == 3U);
    assert(findProperty(props, PropRole::Zpos)->immutable);
    assert(findProperty(props, PropRole::Alpha) == nullptr);
    assert(findPropertyByName(props, "CRTC_ID") != nullptr);
    assert(findPropertyByName(props, "CRTC_ID")->id == 10U);
    assert(findPropertyByName(props, "nope") == nullptr);

    assert(fourccName(0x34325258U) == "XR24");
    assert(fourccName(0x3231564EU) == "NV12");
    assert(fourccName(0x20203852U) == "R8");
    assert(connectorTypeName(16U) == "DSI");
    assert(connectorTypeName(14U) == "eDP");
    assert(connectorTypeName(99U) == "Unknown");

    ConnectorInfo conn;
    conn.type = 16U;
    conn.type_id = 1U;
    assert(connectorName(conn) == "DSI-1");

    PropertyInfo type_prop;
    type_prop.name = "type";
    type_prop.role = PropRole::PlaneType;
    type_prop.kind = PropKind::Enum;
    type_prop.immutable = true;
    type_prop.enums = {{0U, "Overlay"}, {1U, "Primary"}, {2U, "Cursor"}};
    type_prop.value = 1U;
    assert(planeTypeFromProperty(&type_prop) == kPlaneTypePrimary);
    type_prop.value = 2U;
    assert(planeTypeFromProperty(&type_prop) == kPlaneTypeCursor);
    type_prop.value = 0U;
    assert(planeTypeFromProperty(&type_prop) == kPlaneTypeOverlay);
    type_prop.enums = {{7U, "Primary"}, {8U, "Overlay"}, {9U, "Cursor"}};
    type_prop.value = 7U;
    assert(planeTypeFromProperty(&type_prop) == kPlaneTypePrimary);
    type_prop.value = 9U;
    assert(planeTypeFromProperty(&type_prop) == kPlaneTypeCursor);
    type_prop.enums.clear();
    type_prop.value = 5U;
    assert(planeTypeFromProperty(&type_prop) == 5U);
    assert(planeTypeFromProperty(nullptr) == kPlaneTypeOverlay);
    assert(planeTypeName(kPlaneTypePrimary) == "Primary");
    assert(planeTypeName(kPlaneTypeCursor) == "Cursor");
    assert(planeTypeName(kPlaneTypeOverlay) == "Overlay");
    assert(planeTypeName(9U) == "Unknown");
}

void checkAtomicSerialization() {
    std::vector<AtomicItem> items = {
        {70U, 20U, 1ULL}, {40U, 11U, 70ULL}, {70U, 21U, 5ULL},
        {40U, 12U, 0xFFFFULL}, {52U, 11U, 70ULL},
    };
    const AtomicRequest req = buildAtomicRequest(items);
    assert(req.objs.size() == 3U);
    assert(req.objs[0] == 40U);
    assert(req.objs[1] == 52U);
    assert(req.objs[2] == 70U);
    assert(req.count_props.size() == 3U);
    assert(req.count_props[0] == 2U);
    assert(req.count_props[1] == 1U);
    assert(req.count_props[2] == 2U);
    assert(req.props.size() == 5U);
    assert(req.values.size() == 5U);
    assert(req.props[0] == 11U && req.values[0] == 70ULL);
    assert(req.props[1] == 12U && req.values[1] == 0xFFFFULL);
    assert(req.props[2] == 11U && req.values[2] == 70ULL);
    assert(req.props[3] == 20U && req.values[3] == 1ULL);
    assert(req.props[4] == 21U && req.values[4] == 5ULL);

    uint32_t total = 0U;
    for (const auto c : req.count_props) {
        total += c;
    }
    assert(total == req.props.size());

    const AtomicRequest empty = buildAtomicRequest({});
    assert(empty.objs.empty());
    assert(empty.count_props.empty());
    assert(empty.props.empty());
    assert(empty.values.empty());

    const AtomicRequest single = buildAtomicRequest({{9U, 3U, 7ULL}});
    assert(single.objs.size() == 1U && single.objs[0] == 9U);
    assert(single.count_props[0] == 1U);
    assert(single.props[0] == 3U && single.values[0] == 7ULL);

    assert(sizeof(AtomicRaw) == 56U);
    assert(sizeof(ModeInfoRaw) == 68U);
}

ProbeReport sampleReport() {
    ProbeReport r;
    r.device = "/dev/dri/card0";
    r.driver_name = "mediatek";
    r.driver_desc = "MediaTek \"SoC\" DRM\n";
    r.driver_major = 1U;
    r.driver_minor = 0U;
    r.driver_patch = 0U;
    r.universal_planes = true;
    r.atomic = true;
    r.drm_master = false;

    ConnectorInfo conn;
    conn.id = 71U;
    conn.type = 16U;
    conn.type_id = 1U;
    conn.connection = 1U;
    conn.mm_width = 67U;
    conn.mm_height = 77U;
    conn.modes.push_back(panelMode96());
    conn.modes.push_back(panelMode60());
    conn.props.push_back({30U, "CRTC_ID", PropKind::Object, PropRole::CrtcId, false, true, 40U, {},
                          {}});
    r.connectors.push_back(conn);

    CrtcInfo crtc;
    crtc.id = 40U;
    crtc.index = 0U;
    crtc.mode_valid = true;
    crtc.mode = panelMode96();
    crtc.props.push_back({20U, "ACTIVE", PropKind::Range, PropRole::Active, false, true, 1U,
                          {0U, 1U}, {}});
    crtc.props.push_back({21U, "MODE_ID", PropKind::Blob, PropRole::ModeId, false, true, 93U, {},
                          {}});
    crtc.props.push_back({22U, "OUT_FENCE_PTR", PropKind::Range, PropRole::OutFencePtr, false, true,
                          0U, {0U, 0xFFFFFFFFFFFFFFFFULL}, {}});
    crtc.props.push_back({23U, "CRTC_PROP_DISP_MODE_IDX", PropKind::Range,
                          PropRole::CrtcDispModeIdx, false, false, 0U, {0U, 1U}, {}});
    r.crtcs.push_back(crtc);

    PlaneInfo plane;
    plane.id = 52U;
    plane.crtc_id = 40U;
    plane.fb_id = 0U;
    plane.possible_crtcs = 1U;
    plane.plane_type = kPlaneTypePrimary;
    plane.formats = {0x34325258U, 0x34325241U};
    plane.props.push_back({11U, "CRTC_ID", PropKind::Object, PropRole::CrtcId, false, true, 40U, {},
                           {}});
    plane.props.push_back({12U, "alpha", PropKind::Range, PropRole::Alpha, false, true, 0xFFFFU,
                           {0U, 0xFFFFU}, {}});
    plane.props.push_back({13U, "pixel blend mode", PropKind::Enum, PropRole::PixelBlendMode, false,
                           true, 0U, {},
                           {{0U, "Pre-multiplied"}, {1U, "Coverage"}, {2U, "None"}}});
    plane.props.push_back({14U, "IN_FENCE_FD", PropKind::SignedRange, PropRole::InFenceFd, false,
                           true, 0U, {}, {}});
    r.planes.push_back(plane);
    r.notes.push_back("read only probe");
    return r;
}

void checkJsonFormatting() {
    assert(jsonEscape("a\"b") == "a\\\"b");
    assert(jsonEscape("a\\b") == "a\\\\b");
    assert(jsonEscape("a\nb") == "a\\nb");
    assert(jsonEscape("a\tb") == "a\\tb");
    assert(jsonEscape("a\rb") == "a\\rb");
    assert(jsonEscape(std::string("a\x01" "b")) == "a\\u0001b");
    assert(jsonEscape("plain") == "plain");

    const ProbeReport report = sampleReport();
    std::vector<AtomicTestCase> tests = {
        {"atomic-test-only-1-planes", true, 0, "objs=2 props=4"},
        {"atomic-test-only-mode-switch", false, 22, "1080x1240@60.000Hz"},
    };
    const std::string json = formatJson(report, tests);

    assert(json.front() == '{');
    assert(json.back() == '}');
    assert(json.find("\"device\":\"/dev/dri/card0\"") != std::string::npos);
    assert(json.find("\"name\":\"mediatek\"") != std::string::npos);
    assert(json.find("MediaTek \\\"SoC\\\" DRM\\n") != std::string::npos);
    assert(json.find("\"universal_planes\":true") != std::string::npos);
    assert(json.find("\"drm_master\":false") != std::string::npos);
    assert(json.find("\"name\":\"DSI-1\"") != std::string::npos);
    assert(json.find("\"vrefresh_mhz\":96000") != std::string::npos);
    assert(json.find("\"vrefresh_mhz\":60000") != std::string::npos);
    assert(json.find("\"preferred\":true") != std::string::npos);
    assert(json.find("\"preferred\":false") != std::string::npos);
    assert(json.find("\"role\":\"OUT_FENCE_PTR\"") != std::string::npos);
    assert(json.find("\"role\":\"CRTC_PROP_DISP_MODE_IDX\"") != std::string::npos);
    assert(json.find("\"name\":\"Pre-multiplied\"") != std::string::npos);
    assert(json.find("\"formats\":[\"XR24\",\"AR24\"]") != std::string::npos);
    assert(json.find("\"errno\":22") != std::string::npos);
    assert(json.find("\"notes\":[\"read only probe\"]") != std::string::npos);

    size_t depth = 0;
    size_t max_depth = 0;
    bool in_string = false;
    bool escaped = false;
    for (const char c : json) {
        if (in_string) {
            if (escaped) {
                escaped = false;
            } else if (c == '\\') {
                escaped = true;
            } else if (c == '"') {
                in_string = false;
            }
            continue;
        }
        if (c == '"') {
            in_string = true;
        } else if (c == '{' || c == '[') {
            depth++;
            max_depth = (depth > max_depth) ? depth : max_depth;
        } else if (c == '}' || c == ']') {
            assert(depth > 0U);
            depth--;
        }
    }
    assert(!in_string);
    assert(depth == 0U);
    assert(max_depth >= 4U);

    const std::string human = formatHuman(report, tests);
    assert(human.find("device /dev/dri/card0\n") != std::string::npos);
    assert(human.find("connector 71 DSI-1") != std::string::npos);
    assert(human.find("mode 1080x1240@96.000Hz") != std::string::npos);
    assert(human.find("mode 1080x1240@60.000Hz") != std::string::npos);
    assert(human.find("preferred") != std::string::npos);
    assert(human.find("crtc 40 index=0 active_mode=1080x1240@96.000Hz") != std::string::npos);
    assert(human.find("plane 52 type=1 (Primary)") != std::string::npos);
    assert(human.find("fmt XR24 AR24") != std::string::npos);
    assert(human.find("enum 0 Pre-multiplied") != std::string::npos);
    assert(human.find("PASS atomic-test-only-1-planes") != std::string::npos);
    assert(human.find("FAIL atomic-test-only-mode-switch errno=22") != std::string::npos);
    assert(human.find("note read only probe") != std::string::npos);
    assert(human.back() == '\n');
}

void checkInFormatsParser() {
    std::vector<uint8_t> blob;
    const uint32_t fmts[] = {kFormatAbgr8888, kFormatXbgr8888, kFormatBgr888, kFormatAbgr2101010,
                             kFormatArgb8888, kFormatYuyv};
    FormatModifierBlobRaw hdr {};
    hdr.version = 1U;
    hdr.count_formats = 6U;
    hdr.formats_offset = sizeof(FormatModifierBlobRaw);
    hdr.count_modifiers = 2U;
    hdr.modifiers_offset = hdr.formats_offset + sizeof(fmts);
    FormatModifierRaw mods[2] = {};
    mods[0].formats = 0x0FULL;
    mods[0].offset = 0U;
    mods[0].modifier = kModAfbc32x8YtrSplitSparse;
    mods[1].formats = 0x3FULL;
    mods[1].offset = 0U;
    mods[1].modifier = kModLinear;

    blob.resize(hdr.modifiers_offset + sizeof(mods));
    std::memcpy(blob.data(), &hdr, sizeof(hdr));
    std::memcpy(blob.data() + hdr.formats_offset, fmts, sizeof(fmts));
    std::memcpy(blob.data() + hdr.modifiers_offset, mods, sizeof(mods));

    std::vector<FormatModifierPair> pairs;
    assert(parseInFormatsBlob(blob.data(), blob.size(), &pairs));
    assert(pairs.size() == 10U);
    assert(hasFormatModifier(pairs, kFormatAbgr8888, kModAfbc32x8YtrSplitSparse));
    assert(hasFormatModifier(pairs, kFormatXbgr8888, kModAfbc32x8YtrSplitSparse));
    assert(hasFormatModifier(pairs, kFormatBgr888, kModAfbc32x8YtrSplitSparse));
    assert(hasFormatModifier(pairs, kFormatAbgr2101010, kModAfbc32x8YtrSplitSparse));
    assert(!hasFormatModifier(pairs, kFormatArgb8888, kModAfbc32x8YtrSplitSparse));
    assert(!hasFormatModifier(pairs, kFormatYuyv, kModAfbc32x8YtrSplitSparse));
    assert(hasFormatModifier(pairs, kFormatArgb8888, kModLinear));
    assert(hasFormatModifier(pairs, kFormatYuyv, kModLinear));

    assert(!parseInFormatsBlob(blob.data(), sizeof(FormatModifierBlobRaw) - 1U, &pairs));
    assert(!parseInFormatsBlob(blob.data(), blob.size() - 1U, &pairs));
    blob[0] = 2U;
    assert(!parseInFormatsBlob(blob.data(), blob.size(), &pairs));
}

void checkAfbcAndCtmHelpers() {
    uint64_t sz = 0ULL;
    assert(afbc32x8MinSize(1080U, 1240U, 1088U * 4U, 4U, &sz));
    const uint64_t tiles_full = (1088ULL / 32ULL) * (1248ULL / 8ULL);
    const uint64_t expected_full = ((tiles_full * 16ULL + 1023ULL) & ~1023ULL) +
                                   tiles_full * 32ULL * 8ULL * 4ULL;
    assert(sz == expected_full);

    assert(afbc32x8MinSize(320U, 104U, 320U * 4U, 4U, &sz));
    const uint64_t tiles_odd = 10ULL * 14ULL;
    const uint64_t expected_odd = 3072ULL + tiles_odd * 1024ULL;
    assert(sz == expected_odd);
    assert(sz > 320ULL * 104ULL * 4ULL);

    assert(!afbc32x8MinSize(320U, 104U, 320U * 4U - 4U, 4U, &sz));
    assert(!afbc32x8MinSize(320U, 104U, 288U * 4U, 4U, &sz));
    assert(!afbc32x8MinSize(320U, 104U, 0x10000U, 4U, &sz));
    assert(!afbc32x8MinSize(0U, 104U, 128U, 4U, &sz));
    assert(!afbc32x8MinSize(320U, 104U, 1280U, 0U, &sz));

    const double mat[9] = {1.0, -0.5, 0.0, 0.25, 0.0, -1.0, 5.0,
                           std::numeric_limits<double>::quiet_NaN(), -0.0};
    const ColorCtmRaw ctm = encodeCtmS31_32(mat);
    assert(ctm.matrix[0] == (1ULL << 32U));
    assert(ctm.matrix[1] == ((1ULL << 63U) | (1ULL << 31U)));
    assert(ctm.matrix[2] == 0ULL);
    assert(ctm.matrix[3] == (1ULL << 30U));
    assert(ctm.matrix[5] == ((1ULL << 63U) | (1ULL << 32U)));
    assert(ctm.matrix[6] == (4ULL << 32U));
    assert(ctm.matrix[7] == 0ULL);
    assert(ctm.matrix[8] == 0ULL);
    assert(sizeof(FormatModifierBlobRaw) == 24U);
    assert(sizeof(FormatModifierRaw) == 24U);
    assert(sizeof(ColorCtmRaw) == 72U);
}

}

int main() {
    checkVrefreshMath();
    checkPropertyTable();
    checkAtomicSerialization();
    checkJsonFormatting();
    checkInFormatsParser();
    checkAfbcAndCtmHelpers();
    std::printf(
        "PASS kms-atomic-probe: 1080x1240 96/60 Hz vrefresh math incl. interlace, dblscan, vscan "
        "and rounding; 19 property roles plus 7 kinds; atomic request grouping, ordering and "
        "count_props invariants; IN_FORMATS modifier parser, AFBC 32x8 size math and S31.32 CTM "
        "encoder; JSON escaping, balance and every field; human report lines\n");
    return 0;
}
