/*
 * SPDX-FileCopyrightText: 2026 The LineageOS Project
 * SPDX-License-Identifier: Apache-2.0
 */

#include "kms_atomic_probe.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <sstream>

namespace mindone::kms {

namespace {

struct RoleEntry {
    const char* name;
    PropRole role;
};

constexpr std::array<RoleEntry, 20> kRoles = {{
    {"zpos", PropRole::Zpos},
    {"alpha", PropRole::Alpha},
    {"pixel blend mode", PropRole::PixelBlendMode},
    {"IN_FENCE_FD", PropRole::InFenceFd},
    {"OUT_FENCE_PTR", PropRole::OutFencePtr},
    {"MODE_ID", PropRole::ModeId},
    {"CRTC_PROP_LYE_IDX", PropRole::CrtcLyeIdx},
    {"CRTC_PROP_DISP_MODE_IDX", PropRole::CrtcDispModeIdx},
    {"ACTIVE", PropRole::Active},
    {"CRTC_ID", PropRole::CrtcId},
    {"FB_ID", PropRole::FbId},
    {"type", PropRole::PlaneType},
    {"IN_FORMATS", PropRole::InFormats},
    {"CTM", PropRole::Ctm},
    {"GAMMA_LUT", PropRole::GammaLut},
    {"DEGAMMA_LUT", PropRole::DegammaLut},
    {"COLOR_ENCODING", PropRole::ColorEncoding},
    {"COLOR_RANGE", PropRole::ColorRange},
    {"rotation", PropRole::Rotation},
    {"", PropRole::Other},
}};

struct ConnectorTypeEntry {
    uint32_t type;
    const char* name;
};

constexpr std::array<ConnectorTypeEntry, 21> kConnectorTypes = {{
    {0U, "Unknown"},  {1U, "VGA"},       {2U, "DVI-I"},    {3U, "DVI-D"},   {4U, "DVI-A"},
    {5U, "Composite"}, {6U, "SVIDEO"},   {7U, "LVDS"},     {8U, "Component"},
    {9U, "DIN"},      {10U, "DP"},       {11U, "HDMI-A"},  {12U, "HDMI-B"}, {13U, "TV"},
    {14U, "eDP"},     {15U, "Virtual"},  {16U, "DSI"},     {17U, "DPI"},    {18U, "Writeback"},
    {19U, "SPI"},     {20U, "USB"},
}};

uint64_t divRoundClosest(uint64_t num, uint64_t den) {
    if (den == 0ULL) {
        return 0ULL;
    }
    return (num + den / 2ULL) / den;
}

}

uint64_t modeVrefreshMilliHz(const ModeInfo& mode) {
    if (mode.htotal == 0U || mode.vtotal == 0U) {
        return 0ULL;
    }
    uint64_t num = static_cast<uint64_t>(mode.clock_khz) * 1000000ULL;
    uint64_t den = static_cast<uint64_t>(mode.htotal) * static_cast<uint64_t>(mode.vtotal);
    if ((mode.flags & kFlagInterlace) != 0U) {
        num *= 2ULL;
    }
    if ((mode.flags & kFlagDblscan) != 0U) {
        den *= 2ULL;
    }
    if (mode.vscan > 1U) {
        den *= static_cast<uint64_t>(mode.vscan);
    }
    return divRoundClosest(num, den);
}

std::string modeVrefreshText(const ModeInfo& mode) {
    const uint64_t mhz = modeVrefreshMilliHz(mode);
    char buf[32];
    std::snprintf(buf, sizeof(buf), "%llu.%03llu", static_cast<unsigned long long>(mhz / 1000ULL),
                  static_cast<unsigned long long>(mhz % 1000ULL));
    return buf;
}

PropRole classifyProperty(const std::string& name) {
    for (const auto& entry : kRoles) {
        if (name == entry.name) {
            return entry.role;
        }
    }
    return PropRole::Other;
}

PropKind classifyPropertyKind(uint32_t flags) {
    if ((flags & kPropRange) != 0U) {
        return PropKind::Range;
    }
    if ((flags & kPropSignedRange) != 0U) {
        return PropKind::SignedRange;
    }
    if ((flags & kPropEnum) != 0U) {
        return PropKind::Enum;
    }
    if ((flags & kPropBitmask) != 0U) {
        return PropKind::Bitmask;
    }
    if ((flags & kPropBlob) != 0U) {
        return PropKind::Blob;
    }
    if ((flags & kPropObject) != 0U) {
        return PropKind::Object;
    }
    return PropKind::Unknown;
}

std::string propKindName(PropKind kind) {
    switch (kind) {
        case PropKind::Range:
            return "range";
        case PropKind::SignedRange:
            return "srange";
        case PropKind::Enum:
            return "enum";
        case PropKind::Bitmask:
            return "bitmask";
        case PropKind::Blob:
            return "blob";
        case PropKind::Object:
            return "object";
        default:
            return "unknown";
    }
}

std::string propRoleName(PropRole role) {
    for (const auto& entry : kRoles) {
        if (entry.role == role && entry.name[0] != '\0') {
            return entry.name;
        }
    }
    return "other";
}

std::string fourccName(uint32_t fourcc) {
    std::string out;
    for (uint32_t i = 0; i < 4U; ++i) {
        const char c = static_cast<char>((fourcc >> (i * 8U)) & 0xFFU);
        out.push_back((c >= 0x20 && c < 0x7F) ? c : '?');
    }
    while (!out.empty() && out.back() == ' ') {
        out.pop_back();
    }
    return out;
}

std::string connectorTypeName(uint32_t type) {
    for (const auto& entry : kConnectorTypes) {
        if (entry.type == type) {
            return entry.name;
        }
    }
    return "Unknown";
}

std::string connectorName(const ConnectorInfo& connector) {
    return connectorTypeName(connector.type) + "-" + std::to_string(connector.type_id);
}

uint32_t planeTypeFromProperty(const PropertyInfo* type_prop) {
    if (type_prop == nullptr) {
        return kPlaneTypeOverlay;
    }
    for (const auto& e : type_prop->enums) {
        if (e.value != type_prop->value) {
            continue;
        }
        if (e.name == "Primary") {
            return kPlaneTypePrimary;
        }
        if (e.name == "Cursor") {
            return kPlaneTypeCursor;
        }
        if (e.name == "Overlay") {
            return kPlaneTypeOverlay;
        }
    }
    return static_cast<uint32_t>(type_prop->value);
}

std::string planeTypeName(uint32_t plane_type) {
    switch (plane_type) {
        case kPlaneTypePrimary:
            return "Primary";
        case kPlaneTypeCursor:
            return "Cursor";
        case kPlaneTypeOverlay:
            return "Overlay";
        default:
            return "Unknown";
    }
}

const PropertyInfo* findProperty(const std::vector<PropertyInfo>& props, PropRole role) {
    for (const auto& p : props) {
        if (p.role == role) {
            return &p;
        }
    }
    return nullptr;
}

const PropertyInfo* findPropertyByName(const std::vector<PropertyInfo>& props,
                                       const std::string& name) {
    for (const auto& p : props) {
        if (p.name == name) {
            return &p;
        }
    }
    return nullptr;
}

AtomicRequest buildAtomicRequest(const std::vector<AtomicItem>& items) {
    AtomicRequest req;
    std::vector<AtomicItem> sorted = items;
    std::stable_sort(sorted.begin(), sorted.end(), [](const AtomicItem& a, const AtomicItem& b) {
        return a.object_id < b.object_id;
    });
    for (const auto& item : sorted) {
        if (req.objs.empty() || req.objs.back() != item.object_id) {
            req.objs.push_back(item.object_id);
            req.count_props.push_back(0U);
        }
        req.count_props.back() += 1U;
        req.props.push_back(item.property_id);
        req.values.push_back(item.value);
    }
    return req;
}

bool parseInFormatsBlob(const uint8_t* data, size_t size, std::vector<FormatModifierPair>* out) {
    if (data == nullptr || out == nullptr || size < sizeof(FormatModifierBlobRaw)) {
        return false;
    }
    FormatModifierBlobRaw hdr {};
    std::memcpy(&hdr, data, sizeof(hdr));
    if (hdr.version != 1U) {
        return false;
    }
    const uint64_t fmt_bytes = static_cast<uint64_t>(hdr.count_formats) * sizeof(uint32_t);
    const uint64_t mod_bytes =
        static_cast<uint64_t>(hdr.count_modifiers) * sizeof(FormatModifierRaw);
    if (hdr.formats_offset > size || fmt_bytes > size - hdr.formats_offset) {
        return false;
    }
    if (hdr.modifiers_offset > size || mod_bytes > size - hdr.modifiers_offset) {
        return false;
    }
    std::vector<uint32_t> fmts(hdr.count_formats);
    for (uint32_t i = 0; i < hdr.count_formats; ++i) {
        std::memcpy(&fmts[i], data + hdr.formats_offset + static_cast<size_t>(i) * 4U,
                    sizeof(uint32_t));
    }
    out->clear();
    for (uint32_t m = 0; m < hdr.count_modifiers; ++m) {
        FormatModifierRaw mod {};
        std::memcpy(&mod,
                    data + hdr.modifiers_offset + static_cast<size_t>(m) * sizeof(mod),
                    sizeof(mod));
        for (uint32_t bit = 0; bit < 64U; ++bit) {
            if ((mod.formats & (1ULL << bit)) == 0ULL) {
                continue;
            }
            const uint64_t idx = static_cast<uint64_t>(mod.offset) + bit;
            if (idx < fmts.size()) {
                out->push_back({fmts[static_cast<size_t>(idx)], mod.modifier});
            }
        }
    }
    return true;
}

bool hasFormatModifier(const std::vector<FormatModifierPair>& pairs, uint32_t fourcc,
                       uint64_t modifier) {
    for (const auto& p : pairs) {
        if (p.fourcc == fourcc && p.modifier == modifier) {
            return true;
        }
    }
    return false;
}

bool afbc32x8MinSize(uint32_t width, uint32_t height, uint32_t pitch, uint32_t bpp,
                     uint64_t* out_size) {
    if (out_size == nullptr || bpp == 0U || width == 0U || height == 0U || pitch == 0U ||
        pitch > 0xffffU) {
        return false;
    }
    const uint64_t stride_align = 32ULL * static_cast<uint64_t>(bpp);
    if ((static_cast<uint64_t>(pitch) % stride_align) != 0ULL) {
        return false;
    }
    const uint64_t min_w = ((static_cast<uint64_t>(width) + 31ULL) & ~31ULL) * bpp;
    if (static_cast<uint64_t>(pitch) < min_w) {
        return false;
    }
    const uint64_t tiles_x = (static_cast<uint64_t>(pitch) / bpp) / 32ULL;
    const uint64_t tiles_y = ((static_cast<uint64_t>(height) + 15ULL) & ~15ULL) / 8ULL;
    const uint64_t tiles = tiles_x * tiles_y;
    if (tiles == 0ULL) {
        return false;
    }
    const uint64_t hdr = ((tiles * 16ULL) + 1023ULL) & ~1023ULL;
    const uint64_t body = tiles * 32ULL * 8ULL * static_cast<uint64_t>(bpp);
    *out_size = hdr + body;
    return true;
}

ColorCtmRaw encodeCtmS31_32(const double matrix[9]) {
    ColorCtmRaw out {};
    for (int i = 0; i < 9; ++i) {
        double v = matrix[i];
        if (!std::isfinite(v)) {
            v = 0.0;
        }
        const bool neg = std::signbit(v) && v != 0.0;
        double mag = std::fabs(v);
        if (mag > 4.0) {
            mag = 4.0;
        }
        const uint64_t fixed = static_cast<uint64_t>(std::llround(mag * 4294967296.0));
        out.matrix[i] = neg ? (fixed | (1ULL << 63U)) : fixed;
    }
    return out;
}

std::string jsonEscape(const std::string& in) {
    std::string out;
    out.reserve(in.size() + 8U);
    for (const char c : in) {
        switch (c) {
            case '"':
                out += "\\\"";
                break;
            case '\\':
                out += "\\\\";
                break;
            case '\n':
                out += "\\n";
                break;
            case '\r':
                out += "\\r";
                break;
            case '\t':
                out += "\\t";
                break;
            default:
                if (static_cast<unsigned char>(c) < 0x20U) {
                    char buf[8];
                    std::snprintf(buf, sizeof(buf), "\\u%04x", static_cast<unsigned>(c) & 0xFFU);
                    out += buf;
                } else {
                    out.push_back(c);
                }
        }
    }
    return out;
}

namespace {

void appendPropsJson(std::ostringstream& os, const std::vector<PropertyInfo>& props) {
    os << "[";
    for (size_t i = 0; i < props.size(); ++i) {
        const auto& p = props[i];
        if (i != 0U) {
            os << ",";
        }
        os << "{\"id\":" << p.id << ",\"name\":\"" << jsonEscape(p.name) << "\",\"kind\":\""
           << propKindName(p.kind) << "\",\"role\":\"" << propRoleName(p.role)
           << "\",\"immutable\":" << (p.immutable ? "true" : "false") << ",\"value\":" << p.value;
        if (!p.range.empty()) {
            os << ",\"range\":[";
            for (size_t r = 0; r < p.range.size(); ++r) {
                if (r != 0U) {
                    os << ",";
                }
                os << p.range[r];
            }
            os << "]";
        }
        if (!p.enums.empty()) {
            os << ",\"enums\":[";
            for (size_t e = 0; e < p.enums.size(); ++e) {
                if (e != 0U) {
                    os << ",";
                }
                os << "{\"value\":" << p.enums[e].value << ",\"name\":\""
                   << jsonEscape(p.enums[e].name) << "\"}";
            }
            os << "]";
        }
        os << "}";
    }
    os << "]";
}

void appendModeJson(std::ostringstream& os, const ModeInfo& m) {
    os << "{\"name\":\"" << jsonEscape(m.name) << "\",\"hdisplay\":" << m.hdisplay
       << ",\"vdisplay\":" << m.vdisplay << ",\"clock_khz\":" << m.clock_khz
       << ",\"htotal\":" << m.htotal << ",\"vtotal\":" << m.vtotal << ",\"vscan\":" << m.vscan
       << ",\"flags\":" << m.flags << ",\"type\":" << m.type
       << ",\"vrefresh_reported\":" << m.vrefresh_reported
       << ",\"vrefresh_mhz\":" << modeVrefreshMilliHz(m) << ",\"preferred\":"
       << (((m.type & kTypePreferred) != 0U) ? "true" : "false") << "}";
}

}

std::string formatJson(const ProbeReport& report, const std::vector<AtomicTestCase>& tests) {
    std::ostringstream os;
    os << "{\"device\":\"" << jsonEscape(report.device) << "\",\"driver\":{\"name\":\""
       << jsonEscape(report.driver_name) << "\",\"desc\":\"" << jsonEscape(report.driver_desc)
       << "\",\"version\":\"" << report.driver_major << "." << report.driver_minor << "."
       << report.driver_patch << "\"},\"caps\":{\"universal_planes\":"
       << (report.universal_planes ? "true" : "false") << ",\"atomic\":"
       << (report.atomic ? "true" : "false") << ",\"drm_master\":"
       << (report.drm_master ? "true" : "false") << "},\"connectors\":[";
    for (size_t i = 0; i < report.connectors.size(); ++i) {
        const auto& c = report.connectors[i];
        if (i != 0U) {
            os << ",";
        }
        os << "{\"id\":" << c.id << ",\"name\":\"" << jsonEscape(connectorName(c))
           << "\",\"connection\":" << c.connection << ",\"mm\":[" << c.mm_width << ","
           << c.mm_height << "],\"modes\":[";
        for (size_t m = 0; m < c.modes.size(); ++m) {
            if (m != 0U) {
                os << ",";
            }
            appendModeJson(os, c.modes[m]);
        }
        os << "],\"props\":";
        appendPropsJson(os, c.props);
        os << "}";
    }
    os << "],\"crtcs\":[";
    for (size_t i = 0; i < report.crtcs.size(); ++i) {
        const auto& c = report.crtcs[i];
        if (i != 0U) {
            os << ",";
        }
        os << "{\"id\":" << c.id << ",\"index\":" << c.index << ",\"mode_valid\":"
           << (c.mode_valid ? "true" : "false") << ",\"mode\":";
        appendModeJson(os, c.mode);
        os << ",\"props\":";
        appendPropsJson(os, c.props);
        os << "}";
    }
    os << "],\"planes\":[";
    for (size_t i = 0; i < report.planes.size(); ++i) {
        const auto& p = report.planes[i];
        if (i != 0U) {
            os << ",";
        }
        os << "{\"id\":" << p.id << ",\"crtc_id\":" << p.crtc_id << ",\"fb_id\":" << p.fb_id
           << ",\"possible_crtcs\":" << p.possible_crtcs << ",\"type\":" << p.plane_type
           << ",\"formats\":[";
        for (size_t f = 0; f < p.formats.size(); ++f) {
            if (f != 0U) {
                os << ",";
            }
            os << "\"" << jsonEscape(fourccName(p.formats[f])) << "\"";
        }
        os << "],\"props\":";
        appendPropsJson(os, p.props);
        os << "}";
    }
    os << "],\"atomic_tests\":[";
    for (size_t i = 0; i < tests.size(); ++i) {
        if (i != 0U) {
            os << ",";
        }
        os << "{\"name\":\"" << jsonEscape(tests[i].name) << "\",\"ok\":"
           << (tests[i].ok ? "true" : "false") << ",\"errno\":" << tests[i].err
           << ",\"detail\":\"" << jsonEscape(tests[i].detail) << "\"}";
    }
    os << "],\"notes\":[";
    for (size_t i = 0; i < report.notes.size(); ++i) {
        if (i != 0U) {
            os << ",";
        }
        os << "\"" << jsonEscape(report.notes[i]) << "\"";
    }
    os << "]}";
    return os.str();
}

std::string formatHuman(const ProbeReport& report, const std::vector<AtomicTestCase>& tests) {
    std::ostringstream os;
    os << "device " << report.device << "\n";
    os << "driver " << report.driver_name << " " << report.driver_major << "."
       << report.driver_minor << "." << report.driver_patch << " (" << report.driver_desc << ")\n";
    os << "caps universal_planes=" << (report.universal_planes ? 1 : 0)
       << " atomic=" << (report.atomic ? 1 : 0) << " drm_master=" << (report.drm_master ? 1 : 0)
       << "\n";

    for (const auto& c : report.connectors) {
        os << "connector " << c.id << " " << connectorName(c) << " connection=" << c.connection
           << " size=" << c.mm_width << "x" << c.mm_height << "mm modes=" << c.modes.size() << "\n";
        for (const auto& m : c.modes) {
            os << "  mode " << m.hdisplay << "x" << m.vdisplay << "@" << modeVrefreshText(m)
               << "Hz clock=" << m.clock_khz << "kHz htotal=" << m.htotal << " vtotal=" << m.vtotal
               << " reported=" << m.vrefresh_reported
               << (((m.type & kTypePreferred) != 0U) ? " preferred" : "") << " name=" << m.name
               << "\n";
        }
        for (const auto& p : c.props) {
            os << "  prop " << p.id << " " << p.name << " [" << propKindName(p.kind) << "]"
               << (p.immutable ? " immutable" : "") << " = " << p.value << "\n";
        }
    }

    for (const auto& c : report.crtcs) {
        os << "crtc " << c.id << " index=" << c.index;
        if (c.mode_valid) {
            os << " active_mode=" << c.mode.hdisplay << "x" << c.mode.vdisplay << "@"
               << modeVrefreshText(c.mode) << "Hz";
        }
        os << "\n";
        for (const auto& p : c.props) {
            os << "  prop " << p.id << " " << p.name << " [" << propKindName(p.kind) << "]"
               << (p.immutable ? " immutable" : "") << " = " << p.value << "\n";
            for (const auto& e : p.enums) {
                os << "    enum " << e.value << " " << e.name << "\n";
            }
        }
    }

    for (const auto& p : report.planes) {
        os << "plane " << p.id << " type=" << p.plane_type << " (" << planeTypeName(p.plane_type)
           << ") crtc=" << p.crtc_id
           << " fb=" << p.fb_id << " possible_crtcs=0x" << std::hex << p.possible_crtcs << std::dec
           << " formats=" << p.formats.size() << "\n";
        os << "  fmt";
        for (const auto f : p.formats) {
            os << " " << fourccName(f);
        }
        os << "\n";
        for (const auto& pr : p.props) {
            os << "  prop " << pr.id << " " << pr.name << " [" << propKindName(pr.kind) << "]"
               << (pr.immutable ? " immutable" : "") << " = " << pr.value << "\n";
            for (const auto& e : pr.enums) {
                os << "    enum " << e.value << " " << e.name << "\n";
            }
        }
    }

    for (const auto& t : tests) {
        os << (t.ok ? "PASS " : "FAIL ") << t.name;
        if (!t.ok && t.err != 0) {
            os << " errno=" << t.err;
        }
        if (!t.detail.empty()) {
            os << " " << t.detail;
        }
        os << "\n";
    }

    for (const auto& n : report.notes) {
        os << "note " << n << "\n";
    }
    return os.str();
}

}
