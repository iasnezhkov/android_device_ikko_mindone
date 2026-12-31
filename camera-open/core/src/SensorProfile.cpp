/*
 * SPDX-FileCopyrightText: 2026 The LineageOS Project
 * SPDX-License-Identifier: Apache-2.0
 */

#include "mindone/cam/SensorProfile.h"
#include "mindone/cam/Imx766Profile.h"

#include <algorithm>
#include <atomic>
#include <cctype>
#include <cerrno>
#include <cmath>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <map>
#include <sstream>

namespace mindone::cam {

namespace {

struct JsonVal {
    enum class Kind { Null, Bool, Number, String, Array, Object };
    Kind kind = Kind::Null;
    bool bval = false;
    double nval = 0.0;
    std::string sval;
    std::vector<JsonVal> aval;
    std::map<std::string, JsonVal> oval;

    const JsonVal* get(const std::string& key) const {
        if (kind != Kind::Object) return nullptr;
        auto it = oval.find(key);
        return it == oval.end() ? nullptr : &it->second;
    }

    double numOr(double def) const { return (kind == Kind::Number && std::isfinite(nval)) ? nval : def; }
    uint32_t u32Or(uint32_t def, uint32_t max_val = UINT32_MAX) const {
        if (kind != Kind::Number || !std::isfinite(nval) || nval < 0.0 ||
            nval > static_cast<double>(max_val)) {
            return def;
        }
        return static_cast<uint32_t>(nval);
    }
    bool boolOr(bool def) const { return kind == Kind::Bool ? bval : def; }
    std::string strOr(const std::string& def) const { return kind == Kind::String ? sval : def; }
};

class MiniJsonParser {
  public:
    explicit MiniJsonParser(const std::string& src) : s_(src) {}

    bool parse(JsonVal* out) {
        skipWs();
        if (!parseValue(out, 0)) return false;
        skipWs();
        return pos_ == s_.size();
    }

  private:
    void skipWs() {
        while (pos_ < s_.size() && std::isspace(static_cast<unsigned char>(s_[pos_]))) {
            ++pos_;
        }
    }

    bool parseValue(JsonVal* out, int depth) {
        if (depth > 32 || pos_ >= s_.size() || ++nodes_ > 65536U) return false;
        skipWs();
        if (pos_ >= s_.size()) return false;
        char ch = s_[pos_];
        if (ch == '{') return parseObject(out, depth + 1);
        if (ch == '[') return parseArray(out, depth + 1);
        if (ch == '"') {
            out->kind = JsonVal::Kind::String;
            return parseString(&out->sval);
        }
        if (ch == 't' && s_.compare(pos_, 4, "true") == 0) {
            pos_ += 4;
            out->kind = JsonVal::Kind::Bool;
            out->bval = true;
            return true;
        }
        if (ch == 'f' && s_.compare(pos_, 5, "false") == 0) {
            pos_ += 5;
            out->kind = JsonVal::Kind::Bool;
            out->bval = false;
            return true;
        }
        if (ch == 'n' && s_.compare(pos_, 4, "null") == 0) {
            pos_ += 4;
            out->kind = JsonVal::Kind::Null;
            return true;
        }
        return parseNumber(out);
    }

    bool parseString(std::string* out) {
        if (pos_ >= s_.size() || s_[pos_] != '"') return false;
        ++pos_;
        out->clear();
        while (pos_ < s_.size()) {
            char ch = s_[pos_++];
            if (ch == '"') return true;
            if (ch == '\\') {
                if (pos_ >= s_.size()) return false;
                char esc = s_[pos_++];
                switch (esc) {
                    case '"': out->push_back('"'); break;
                    case '\\': out->push_back('\\'); break;
                    case '/': out->push_back('/'); break;
                    case 'n': out->push_back('\n'); break;
                    case 'r': out->push_back('\r'); break;
                    case 't': out->push_back('\t'); break;
                    default: out->push_back(esc); break;
                }
            } else {
                out->push_back(ch);
            }
        }
        return false;
    }

    bool parseNumber(JsonVal* out) {
        if (pos_ >= s_.size()) return false;
        char c0 = s_[pos_];
        if (c0 != '-' && (c0 < '0' || c0 > '9')) return false;
        const char* start = s_.c_str() + pos_;
        char* end = nullptr;
        double v = std::strtod(start, &end);
        if (end == start || !std::isfinite(v)) return false;
        pos_ = static_cast<size_t>(end - s_.c_str());
        out->kind = JsonVal::Kind::Number;
        out->nval = v;
        return true;
    }

    bool parseArray(JsonVal* out, int depth) {
        ++pos_;
        out->kind = JsonVal::Kind::Array;
        out->aval.clear();
        skipWs();
        if (pos_ < s_.size() && s_[pos_] == ']') {
            ++pos_;
            return true;
        }
        while (pos_ < s_.size()) {
            JsonVal elem;
            if (!parseValue(&elem, depth)) return false;
            out->aval.push_back(std::move(elem));
            skipWs();
            if (pos_ < s_.size() && s_[pos_] == ',') {
                ++pos_;
                skipWs();
                continue;
            }
            if (pos_ < s_.size() && s_[pos_] == ']') {
                ++pos_;
                return true;
            }
            return false;
        }
        return false;
    }

    bool parseObject(JsonVal* out, int depth) {
        ++pos_;
        out->kind = JsonVal::Kind::Object;
        out->oval.clear();
        skipWs();
        if (pos_ < s_.size() && s_[pos_] == '}') {
            ++pos_;
            return true;
        }
        while (pos_ < s_.size()) {
            skipWs();
            std::string key;
            if (!parseString(&key)) return false;
            skipWs();
            if (pos_ >= s_.size() || s_[pos_] != ':') return false;
            ++pos_;
            JsonVal val;
            if (!parseValue(&val, depth)) return false;
            out->oval[std::move(key)] = std::move(val);
            skipWs();
            if (pos_ < s_.size() && s_[pos_] == ',') {
                ++pos_;
                continue;
            }
            if (pos_ < s_.size() && s_[pos_] == '}') {
                ++pos_;
                return true;
            }
            return false;
        }
        return false;
    }

    const std::string& s_;
    size_t pos_ = 0;
    size_t nodes_ = 0;
};

uint32_t parseHexOrDec(const JsonVal* v, uint32_t def) {
    if (!v) return def;
    if (v->kind == JsonVal::Kind::Number) {
        return static_cast<uint32_t>(std::max(0.0, v->nval));
    }
    if (v->kind == JsonVal::Kind::String && !v->sval.empty()) {
        errno = 0;
        char* end = nullptr;
        unsigned long parsed = std::strtoul(v->sval.c_str(), &end, 0);
        if (end != v->sval.c_str() && *end == '\0' && errno == 0) {
            return static_cast<uint32_t>(parsed);
        }
        return def;
    }
    return def;
}

CfaPattern parseCfaName(const std::string& name) {
    if (name == "GRBG") return CfaPattern::Grbg;
    if (name == "GBRG") return CfaPattern::Gbrg;
    if (name == "BGGR") return CfaPattern::Bggr;
    return CfaPattern::Rggb;
}

LscTable buildRadialLscFromCorners(uint32_t gw, uint32_t gh, float max_clamp,
                                   const std::array<float, 4>& corner) {
    LscTable tbl;
    tbl.grid_w = std::max(gw, 2U);
    tbl.grid_h = std::max(gh, 2U);
    tbl.max_gain_clamp = std::max(max_clamp, 1.0f);
    tbl.gains.resize(static_cast<size_t>(tbl.grid_w) * tbl.grid_h * 4U);
    static constexpr float kCenter[4] = {1.019f, 1.019f, 1.019f, 1.018f};
    for (uint32_t y = 0; y < tbl.grid_h; ++y) {
        float ny = (static_cast<float>(y) / static_cast<float>(tbl.grid_h - 1U)) * 2.0f - 1.0f;
        float ry = ny * 0.75f;
        for (uint32_t x = 0; x < tbl.grid_w; ++x) {
            float nx = (static_cast<float>(x) / static_cast<float>(tbl.grid_w - 1U)) * 2.0f - 1.0f;
            float r2 = std::min((nx * nx + ry * ry) / 1.5625f, 1.0f);
            float radial = 1.25f * r2 - 0.25f * r2 * r2;
            size_t idx = (static_cast<size_t>(y) * tbl.grid_w + x) * 4U;
            for (uint32_t c = 0; c < 4U; ++c) {
                float gain = kCenter[c] + (corner[c] - kCenter[c]) * radial;
                tbl.gains[idx + c] = std::clamp(gain, 1.0f, tbl.max_gain_clamp);
            }
        }
    }
    tbl.bumpGeneration();
    return tbl;
}

}

void LscTable::bumpGeneration() {
    static std::atomic<uint64_t> next_gen{1ULL};
    generation = next_gen.fetch_add(1ULL, std::memory_order_relaxed);
}

float NoiseModel::variance(float linear_signal, float analog_gain, float temp_c) const {
    float g = std::max(analog_gain, 1.0f);
    float s = std::max(linear_signal, 0.0f);
    float temp_scale = std::exp(temp_dark_current_k * std::max(temp_c - 25.0f, 0.0f));
    float read_var = read_noise_var_base * g * g * temp_scale;
    float shot_var = shot_noise_slope * g * s;
    return std::max(read_var + shot_var, 1e-9f);
}

float LscTable::sample(float norm_x, float norm_y, uint8_t channel) const {
    if (!valid() || channel >= 4) {
        return 1.0f;
    }
    float nx = std::isfinite(norm_x) ? norm_x : 0.0f;
    float ny = std::isfinite(norm_y) ? norm_y : 0.0f;
    float fx = std::clamp(nx, 0.0f, 1.0f) * static_cast<float>(grid_w - 1);
    float fy = std::clamp(ny, 0.0f, 1.0f) * static_cast<float>(grid_h - 1);
    uint32_t x0 = static_cast<uint32_t>(fx);
    uint32_t y0 = static_cast<uint32_t>(fy);
    uint32_t x1 = std::min(x0 + 1, grid_w - 1);
    uint32_t y1 = std::min(y0 + 1, grid_h - 1);
    float tx = fx - static_cast<float>(x0);
    float ty = fy - static_cast<float>(y0);

    auto at = [&](uint32_t gx, uint32_t gy) -> float {
        return gains[(static_cast<size_t>(gy) * grid_w + gx) * 4 + channel];
    };
    float top = at(x0, y0) * (1.0f - tx) + at(x1, y0) * tx;
    float bot = at(x0, y1) * (1.0f - tx) + at(x1, y1) * tx;
    float val = top * (1.0f - ty) + bot * ty;
    return std::clamp(val, 1.0f, max_gain_clamp);
}

void LscTable::sampleQuad(float norm_x, float norm_y, float out_gains[4]) const {
    if (!valid()) {
        out_gains[0] = 1.0f;
        out_gains[1] = 1.0f;
        out_gains[2] = 1.0f;
        out_gains[3] = 1.0f;
        return;
    }
    const float nx = std::isfinite(norm_x) ? norm_x : 0.0f;
    const float ny = std::isfinite(norm_y) ? norm_y : 0.0f;
    const float fx = std::clamp(nx, 0.0f, 1.0f) * static_cast<float>(grid_w - 1);
    const float fy = std::clamp(ny, 0.0f, 1.0f) * static_cast<float>(grid_h - 1);
    const uint32_t x0 = static_cast<uint32_t>(fx);
    const uint32_t y0 = static_cast<uint32_t>(fy);
    const uint32_t x1 = std::min(x0 + 1U, grid_w - 1U);
    const uint32_t y1 = std::min(y0 + 1U, grid_h - 1U);
    const float tx = fx - static_cast<float>(x0);
    const float ty = fy - static_cast<float>(y0);
    const float omt_x = 1.0f - tx;
    const float omt_y = 1.0f - ty;
    const float* g00 = gains.data() + (static_cast<size_t>(y0) * grid_w + x0) * 4U;
    const float* g10 = gains.data() + (static_cast<size_t>(y0) * grid_w + x1) * 4U;
    const float* g01 = gains.data() + (static_cast<size_t>(y1) * grid_w + x0) * 4U;
    const float* g11 = gains.data() + (static_cast<size_t>(y1) * grid_w + x1) * 4U;
    for (uint32_t c = 0U; c < 4U; ++c) {
        const float top = g00[c] * omt_x + g10[c] * tx;
        const float bot = g01[c] * omt_x + g11[c] * tx;
        out_gains[c] = std::clamp(top * omt_y + bot * ty, 1.0f, max_gain_clamp);
    }
}

uint16_t VcmGravityModel::compensateCode(uint16_t horiz_code, const Vec3f& gravity_unit,
                                         bool flipped_front) const {
    float sign = flipped_front ? hinge_sign_front : hinge_sign_rear;
    float gz = std::clamp(sign * gravity_unit.z, -1.0f, 1.0f);
    float compensated = static_cast<float>(horiz_code) + gravity_sag_codes_per_g * gz;
    int32_t rounded = static_cast<int32_t>(std::lround(compensated));
    uint16_t lo_code = std::min(min_code, max_code);
    uint16_t hi_code = std::max(min_code, max_code);
    return static_cast<uint16_t>(
        std::clamp(rounded, static_cast<int32_t>(lo_code), static_cast<int32_t>(hi_code)));
}

const SensorMode* SensorProfile::findMode(uint32_t id) const {
    for (const auto& m : modes) {
        if (m.id == id) {
            return &m;
        }
    }
    return nullptr;
}

const SensorMode* SensorProfile::findModeBySize(uint32_t width, uint32_t height) const {
    for (const auto& m : modes) {
        if (m.width == width && m.height == height) {
            return &m;
        }
    }
    return nullptr;
}

Matrix3x3 SensorProfile::interpolateCcm(float cct) const {
    if (illuminants.empty()) {
        return {};
    }
    if (illuminants.size() == 1) {
        return illuminants[0].ccm_srgb;
    }

    std::vector<const IlluminantCalibration*> sorted;
    sorted.reserve(illuminants.size());
    for (const auto& cal : illuminants) {
        if (std::isfinite(cal.cct) && cal.cct >= 1000.0f) {
            sorted.push_back(&cal);
        }
    }
    if (sorted.empty()) {
        return {};
    }
    std::sort(sorted.begin(), sorted.end(),
              [](const IlluminantCalibration* a, const IlluminantCalibration* b) {
                  return a->cct < b->cct;
              });

    float safe_cct = std::isfinite(cct) ? cct : 5200.0f;
    float clamped = std::clamp(safe_cct, sorted.front()->cct, sorted.back()->cct);
    for (size_t i = 0; i + 1 < sorted.size(); ++i) {
        if (clamped >= sorted[i]->cct && clamped <= sorted[i + 1]->cct) {
            float inv0 = 1.0f / sorted[i]->cct;
            float inv1 = 1.0f / sorted[i + 1]->cct;
            float invc = 1.0f / clamped;
            float denom = inv1 - inv0;
            float t = std::abs(denom) > 1e-9f ? std::clamp((invc - inv0) / denom, 0.0f, 1.0f) : 0.0f;
            Matrix3x3 out;
            for (size_t k = 0; k < 9; ++k) {
                out.m[k] = sorted[i]->ccm_srgb.m[k] * (1.0f - t) +
                           sorted[i + 1]->ccm_srgb.m[k] * t;
            }
            return out;
        }
    }
    return sorted.back()->ccm_srgb;
}

std::array<float, 3> SensorProfile::interpolateWbGains(float cct) const {
    if (illuminants.empty()) {
        return {1.96f, 1.0f, 1.56f};
    }
    std::vector<const IlluminantCalibration*> sorted;
    sorted.reserve(illuminants.size());
    for (const auto& cal : illuminants) {
        if (std::isfinite(cal.cct) && cal.cct >= 1000.0f && cal.wb_rg > 0.05f &&
            cal.wb_bg > 0.05f) {
            sorted.push_back(&cal);
        }
    }
    if (sorted.empty()) {
        return {1.96f, 1.0f, 1.56f};
    }
    std::sort(sorted.begin(), sorted.end(),
              [](const IlluminantCalibration* a, const IlluminantCalibration* b) {
                  return a->cct < b->cct;
              });
    float safe_cct = std::isfinite(cct) ? cct : 5200.0f;
    float clamped = std::clamp(safe_cct, sorted.front()->cct, sorted.back()->cct);
    float rg = sorted.back()->wb_rg;
    float bg = sorted.back()->wb_bg;
    if (sorted.size() == 1U) {
        rg = sorted[0]->wb_rg;
        bg = sorted[0]->wb_bg;
    } else {
        for (size_t i = 0; i + 1U < sorted.size(); ++i) {
            if (clamped >= sorted[i]->cct && clamped <= sorted[i + 1U]->cct) {
                float inv0 = 1.0f / sorted[i]->cct;
                float inv1 = 1.0f / sorted[i + 1U]->cct;
                float invc = 1.0f / clamped;
                float denom = inv1 - inv0;
                float t =
                    std::abs(denom) > 1e-9f ? std::clamp((invc - inv0) / denom, 0.0f, 1.0f) : 0.0f;
                rg = sorted[i]->wb_rg * (1.0f - t) + sorted[i + 1U]->wb_rg * t;
                bg = sorted[i]->wb_bg * (1.0f - t) + sorted[i + 1U]->wb_bg * t;
                break;
            }
        }
    }
    return {std::clamp(1.0f / std::max(rg, 0.1f), 0.85f, 4.8f), 1.0f,
            std::clamp(1.0f / std::max(bg, 0.1f), 0.85f, 4.8f)};
}

float SensorProfile::samplePdafDcc(float norm_x, float norm_y) const {
    if (pdaf_dcc_grid_w >= 2U && pdaf_dcc_grid_h >= 2U &&
        pdaf_dcc_grid.size() == static_cast<size_t>(pdaf_dcc_grid_w) * pdaf_dcc_grid_h) {
        const float u = std::isfinite(norm_x) ? std::clamp(norm_x, 0.0f, 1.0f) : 0.5f;
        const float v = std::isfinite(norm_y) ? std::clamp(norm_y, 0.0f, 1.0f) : 0.5f;
        const float fx = u * static_cast<float>(pdaf_dcc_grid_w - 1U);
        const float fy = v * static_cast<float>(pdaf_dcc_grid_h - 1U);
        const uint32_t x0 = std::min<uint32_t>(static_cast<uint32_t>(fx), pdaf_dcc_grid_w - 1U);
        const uint32_t y0 = std::min<uint32_t>(static_cast<uint32_t>(fy), pdaf_dcc_grid_h - 1U);
        const uint32_t x1 = std::min<uint32_t>(x0 + 1U, pdaf_dcc_grid_w - 1U);
        const uint32_t y1 = std::min<uint32_t>(y0 + 1U, pdaf_dcc_grid_h - 1U);
        const float tx = fx - static_cast<float>(x0);
        const float ty = fy - static_cast<float>(y0);
        const float v00 = pdaf_dcc_grid[static_cast<size_t>(y0) * pdaf_dcc_grid_w + x0];
        const float v10 = pdaf_dcc_grid[static_cast<size_t>(y0) * pdaf_dcc_grid_w + x1];
        const float v01 = pdaf_dcc_grid[static_cast<size_t>(y1) * pdaf_dcc_grid_w + x0];
        const float v11 = pdaf_dcc_grid[static_cast<size_t>(y1) * pdaf_dcc_grid_w + x1];
        const float top = v00 * (1.0f - tx) + v10 * tx;
        const float bot = v01 * (1.0f - tx) + v11 * tx;
        const float val = top * (1.0f - ty) + bot * ty;
        if (std::isfinite(val) && val >= 4.0f && val <= 64.0f) {
            return std::min(val, 60.0f);
        }
    }
    if (std::isfinite(pdaf_dcc_coeff) && pdaf_dcc_coeff >= 4.0f && pdaf_dcc_coeff <= 64.0f) {
        return std::min(pdaf_dcc_coeff, 60.0f);
    }
    return 18.0f;
}

void SensorRegistry::registerProfile(SensorProfile profile) {
    for (auto& existing : profiles_) {
        if (existing.sensor_id == profile.sensor_id) {
            existing = std::move(profile);
            return;
        }
    }
    profiles_.push_back(std::move(profile));
}

Status SensorRegistry::loadProfileFromJson(const std::string& json_text,
                                           SensorProfile* out_profile) {
    if (!out_profile || json_text.empty()) {
        return Status::Error(ErrorCode::InvalidArgument, "invalid JSON sensor profile input");
    }
    JsonVal root;
    MiniJsonParser parser(json_text);
    if (!parser.parse(&root) || root.kind != JsonVal::Kind::Object) {
        return Status::Error(ErrorCode::UnsupportedFormat, "failed parsing sensor profile JSON");
    }

    SensorProfile p = createImx766MindOneProfile();
    if (const auto* v = root.get("sensor_id")) p.sensor_id = v->strOr(p.sensor_id);
    if (const auto* v = root.get("vendor")) p.vendor = v->strOr(p.vendor);
    if (const auto* v = root.get("model")) p.model = v->strOr(p.model);
    if (p.sensor_id.empty()) {
        return Status::Error(ErrorCode::UnsupportedFormat, "missing sensor_id in profile JSON");
    }

    if (const auto* cfa = root.get("cfa")) {
        if (const auto* v = cfa->get("bayer_order")) p.cfa = parseCfaName(v->strOr("RGGB"));
        if (const auto* v = cfa->get("quad_bayer")) p.quad_bayer = v->boolOr(p.quad_bayer);
        if (const auto* v = cfa->get("bit_depth")) {
            p.bit_depth = v->u32Or(p.bit_depth, 16U);
        }
    }

    if (const auto* geo = root.get("geometry")) {
        if (const auto* fa = geo->get("full_array"); fa && fa->aval.size() >= 2) {
            p.full_width = fa->aval[0].u32Or(p.full_width, 32768U);
            p.full_height = fa->aval[1].u32Or(p.full_height, 32768U);
        }
        if (const auto* ba = geo->get("binned_array"); ba && ba->aval.size() >= 2) {
            p.binned_width = ba->aval[0].u32Or(p.binned_width, 32768U);
            p.binned_height = ba->aval[1].u32Or(p.binned_height, 32768U);
        }
        if (const auto* v = geo->get("focal_length_mm")) {
            p.focal_length_mm = static_cast<float>(v->numOr(p.focal_length_mm));
        }
        if (const auto* v = geo->get("aperture_f")) {
            p.aperture_f = static_cast<float>(v->numOr(p.aperture_f));
        }
        if (const auto* v = geo->get("pixel_pitch_um_full")) {
            p.pixel_pitch_um_full = static_cast<float>(v->numOr(p.pixel_pitch_um_full));
        }
        if (const auto* v = geo->get("pixel_pitch_um_binned")) {
            p.pixel_pitch_um_binned = static_cast<float>(v->numOr(p.pixel_pitch_um_binned));
        }
        if (const auto* fh = geo->get("flip_hinge")) {
            p.flip_hinge.has_flip_hinge = true;
            if (const auto* v = fh->get("enabled")) p.flip_hinge.has_flip_hinge = v->boolOr(true);
            if (const auto* v = fh->get("hall_sysfs")) {
                p.flip_hinge.hall_sysfs_path = v->strOr(p.flip_hinge.hall_sysfs_path);
            }
            if (const auto* v = fh->get("rear_orient")) {
                p.flip_hinge.rear_orientation = static_cast<int32_t>(v->numOr(90));
            }
            if (const auto* v = fh->get("front_orient")) {
                p.flip_hinge.front_orientation = static_cast<int32_t>(v->numOr(270));
            }
        } else {
            p.flip_hinge.has_flip_hinge = false;
            p.flip_hinge.rear_orientation = 90;
        }
    }

    if (const auto* rad = root.get("radiometry")) {
        if (const auto* bl = rad->get("black_level_10bit"); bl && bl->aval.size() >= 4) {
            for (size_t i = 0; i < 4; ++i) {
                p.black_level[i] = static_cast<float>(bl->aval[i].numOr(64.0));
            }
        }
        if (const auto* v = rad->get("white_level_10bit")) {
            float wl = static_cast<float>(v->numOr(p.white_level));
            if (wl > 0.0f) {
                p.white_level = wl;
            }
        }
        if (const auto* v = rad->get("iso_base")) {
            p.iso_base = v->u32Or(p.iso_base, 100000U);
        }
        if (const auto* gr = rad->get("analog_gain_range_binned"); gr && gr->aval.size() >= 2) {
            p.min_analog_gain = static_cast<float>(gr->aval[0].numOr(1.0));
            p.max_analog_gain_binned = static_cast<float>(gr->aval[1].numOr(64.0));
        }
        if (const auto* grf = rad->get("analog_gain_range_full"); grf && grf->aval.size() >= 2) {
            p.max_analog_gain_full = static_cast<float>(grf->aval[1].numOr(16.0));
        }
        if (const auto* nm = rad->get("noise_model")) {
            if (const auto* v = nm->get("read_noise_var_base")) {
                p.noise_model.read_noise_var_base = static_cast<float>(v->numOr(1.85e-7));
            }
            if (const auto* v = nm->get("shot_noise_slope")) {
                p.noise_model.shot_noise_slope = static_cast<float>(v->numOr(2.12e-4));
            }
            if (const auto* v = nm->get("temp_dark_current_k")) {
                p.noise_model.temp_dark_current_k = static_cast<float>(v->numOr(0.04));
            }
        }
    }

    if (const auto* i2c = root.get("i2c_bus")) {
        p.i2c_bus = static_cast<uint8_t>(parseHexOrDec(i2c->get("bus_index"), p.i2c_bus));
        p.i2c_addr_7bit =
            static_cast<uint8_t>(parseHexOrDec(i2c->get("sensor_addr_7bit"), p.i2c_addr_7bit));
        p.chip_id = static_cast<uint16_t>(parseHexOrDec(i2c->get("sensor_chip_id"), p.chip_id));
        p.vcm_gravity.i2c_addr_7bit = static_cast<uint8_t>(
            parseHexOrDec(i2c->get("vcm_addr_7bit"), p.vcm_gravity.i2c_addr_7bit));
        p.eeprom.i2c_addr_7bit = static_cast<uint8_t>(
            parseHexOrDec(i2c->get("eeprom_addr_7bit"), p.eeprom.i2c_addr_7bit));
    }

    if (const auto* ee = root.get("eeprom_map")) {
        if (const auto* lsc = ee->get("lsc_table")) {
            uint32_t gw = 17;
            uint32_t gh = 17;
            if (const auto* g = lsc->get("grid"); g && g->aval.size() >= 2) {
                gw = static_cast<uint32_t>(std::clamp(g->aval[0].numOr(17), 2.0, 129.0));
                gh = static_cast<uint32_t>(std::clamp(g->aval[1].numOr(17), 2.0, 129.0));
            }
            float clamp_g = static_cast<float>(
                lsc->get("max_gain_clamp") ? lsc->get("max_gain_clamp")->numOr(4.5) : 4.5);
            std::array<float, 4> corners = {3.900f, 3.580f, 3.580f, 3.380f};
            if (const auto* cg = lsc->get("corner_gain_rggb"); cg && cg->aval.size() >= 4) {
                for (size_t i = 0; i < 4; ++i) {
                    corners[i] = static_cast<float>(cg->aval[i].numOr(corners[i]));
                }
            }
            p.default_lsc = buildRadialLscFromCorners(gw, gh, clamp_g, corners);
        }
        if (const auto* af = ee->get("af_otp")) {
            if (const auto* v = af->get("infinity_code")) {
                p.vcm_gravity.infinity_code_horiz = static_cast<uint16_t>(v->numOr(240));
            }
            if (const auto* v = af->get("macro_code")) {
                p.vcm_gravity.macro_code_horiz = static_cast<uint16_t>(v->numOr(680));
            }
        }
    }

    if (const auto* vg = root.get("vcm_gravity")) {
        if (const auto* v = vg->get("actuator")) {
            p.vcm_gravity.actuator_name = v->strOr(p.vcm_gravity.actuator_name);
        }
        if (const auto* cr = vg->get("code_range"); cr && cr->aval.size() >= 2) {
            uint16_t lo = static_cast<uint16_t>(std::clamp(cr->aval[0].numOr(0), 0.0, 65535.0));
            uint16_t hi = static_cast<uint16_t>(std::clamp(cr->aval[1].numOr(1023), 0.0, 65535.0));
            p.vcm_gravity.min_code = std::min(lo, hi);
            p.vcm_gravity.max_code = std::max(lo, hi);
        }
        if (const auto* v = vg->get("settle_ms")) {
            p.vcm_gravity.settle_ms = static_cast<uint32_t>(v->numOr(14));
        }
        if (const auto* v = vg->get("gravity_sag_codes_per_g")) {
            p.vcm_gravity.gravity_sag_codes_per_g = static_cast<float>(v->numOr(42.0));
        }
    }

    if (const auto* modes = root.get("modes"); modes && modes->kind == JsonVal::Kind::Array &&
                                               !modes->aval.empty()) {
        p.modes.clear();
        for (const auto& mv : modes->aval) {
            SensorMode m;
            if (const auto* v = mv.get("id")) m.id = static_cast<uint32_t>(v->numOr(0));
            if (const auto* v = mv.get("name")) m.name = v->strOr("mode");
            if (const auto* v = mv.get("width")) m.width = static_cast<uint32_t>(v->numOr(0));
            if (const auto* v = mv.get("height")) m.height = static_cast<uint32_t>(v->numOr(0));
            if (const auto* cr = mv.get("crop"); cr && cr->aval.size() >= 4) {
                m.crop.x = static_cast<uint32_t>(cr->aval[0].numOr(0));
                m.crop.y = static_cast<uint32_t>(cr->aval[1].numOr(0));
                m.crop.width = static_cast<uint32_t>(cr->aval[2].numOr(m.width));
                m.crop.height = static_cast<uint32_t>(cr->aval[3].numOr(m.height));
            }
            m.bit_depth = p.bit_depth;
            m.cfa = p.cfa;
            if (const auto* v = mv.get("quad_bayer")) m.is_quad_bayer = v->boolOr(false);
            if (const auto* v = mv.get("pclk_hz")) m.pclk_hz = static_cast<uint64_t>(v->numOr(0));
            if (const auto* v = mv.get("line_length")) {
                m.line_length = static_cast<uint32_t>(v->numOr(0));
            }
            if (const auto* v = mv.get("frame_length")) {
                m.frame_length = static_cast<uint32_t>(v->numOr(0));
            }
            if (const auto* v = mv.get("mipi_pixel_rate")) {
                m.mipi_pixel_rate = static_cast<uint64_t>(v->numOr(0));
            }
            if (const auto* v = mv.get("max_fps")) m.max_fps = static_cast<float>(v->numOr(30.0));
            if (m.pclk_hz > 0 && m.line_length > 0) {
                m.line_time_ns = static_cast<uint64_t>((static_cast<double>(m.line_length) * 1e9) /
                                                       static_cast<double>(m.pclk_hz));
                m.readout_time_ns = m.line_time_ns * m.height;
            }
            if (const auto* v = mv.get("has_pdaf")) m.has_pdaf = v->boolOr(false);
            if (const auto* v = mv.get("pdaf_bytes_per_line")) {
                m.pdaf_width_bytes = static_cast<uint32_t>(v->numOr(0));
            }
            if (const auto* v = mv.get("pdaf_lines")) {
                m.pdaf_height_lines = static_cast<uint32_t>(v->numOr(0));
            }
            m.max_analog_gain =
                m.is_quad_bayer ? p.max_analog_gain_full : p.max_analog_gain_binned;
            p.modes.push_back(std::move(m));
        }
    }

    if (const auto* cc = root.get("color_calibration")) {
        if (const auto* ills = cc->get("illuminants");
            ills && ills->kind == JsonVal::Kind::Array && !ills->aval.empty()) {
            p.illuminants.clear();
            for (const auto& iv : ills->aval) {
                IlluminantCalibration cal;
                if (const auto* v = iv.get("name")) cal.name = v->strOr("ill");
                if (const auto* v = iv.get("cct")) {
                    cal.cct = static_cast<float>(std::clamp(v->numOr(5000.0), 1000.0, 20000.0));
                }
                if (const auto* wb = iv.get("wb_rg_bg"); wb && wb->aval.size() >= 2) {
                    cal.wb_rg = static_cast<float>(wb->aval[0].numOr(0.4406));
                    cal.wb_bg = static_cast<float>(wb->aval[1].numOr(0.4672));
                }
                if (const auto* mat = iv.get("ccm_srgb"); mat && mat->aval.size() >= 3) {
                    for (size_t r = 0; r < 3; ++r) {
                        if (mat->aval[r].aval.size() >= 3) {
                            for (size_t c = 0; c < 3; ++c) {
                                cal.ccm_srgb.at(r, c) =
                                    static_cast<float>(mat->aval[r].aval[c].numOr(r == c ? 1.0 : 0.0));
                            }
                        }
                    }
                }
                p.illuminants.push_back(std::move(cal));
            }
        }
    }

    *out_profile = std::move(p);
    return Status::Ok();
}

Status SensorRegistry::loadProfileFromJsonFile(const std::string& path,
                                               SensorProfile* out_profile) {
    std::error_code sz_ec;
    auto fsz = std::filesystem::file_size(path, sz_ec);
    if (sz_ec || fsz > 1048576ULL) {
        return Status::Error(ErrorCode::InvalidArgument, "sensor profile JSON unreadable or too large");
    }
    std::ifstream f(path, std::ios::binary);
    if (!f.is_open()) {
        return Status::Error(ErrorCode::NotFound, "failed opening sensor profile JSON: " + path);
    }
    std::string text(static_cast<size_t>(fsz), '\0');
    if (fsz > 0ULL) {
        f.read(text.data(), static_cast<std::streamsize>(fsz));
        text.resize(static_cast<size_t>(f.gcount()));
    }
    return loadProfileFromJson(text, out_profile);
}

Status SensorRegistry::registerFromJsonFile(const std::string& path) {
    SensorProfile prof;
    Status st = loadProfileFromJsonFile(path, &prof);
    if (!st.ok()) {
        return st;
    }
    registerProfile(std::move(prof));
    return Status::Ok();
}

const SensorProfile* SensorRegistry::find(const std::string& sensor_id) const {
    for (const auto& p : profiles_) {
        if (p.sensor_id == sensor_id) {
            return &p;
        }
    }
    return nullptr;
}

std::vector<std::string> SensorRegistry::listIds() const {
    std::vector<std::string> ids;
    ids.reserve(profiles_.size());
    for (const auto& p : profiles_) {
        ids.push_back(p.sensor_id);
    }
    return ids;
}

SensorRegistry SensorRegistry::createDefault() {
    SensorRegistry reg;
    reg.registerProfile(createImx766MindOneProfile());
    return reg;
}

}
