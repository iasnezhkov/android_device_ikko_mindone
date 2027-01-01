/*
 * SPDX-FileCopyrightText: 2026 The LineageOS Project
 * SPDX-License-Identifier: Apache-2.0
 */

#include "mindone/cam/LookPreset.h"

#include <algorithm>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <sstream>

namespace mindone::cam {

namespace {

namespace fs = std::filesystem;

float sCurve(float x, float strength) {
    float c = std::clamp(x, 0.0f, 1.0f);
    float s = c * c * (3.0f - 2.0f * c);
    return c * (1.0f - strength) + s * strength;
}

Lut3D buildLookLut(const LookPreset& look, uint32_t dim) {
    Lut3D lut;
    lut.size = std::clamp(dim, 2U, 33U);
    lut.table.resize(static_cast<size_t>(lut.size) * lut.size * lut.size * 3U);
    float inv = 1.0f / static_cast<float>(lut.size - 1U);

    for (uint32_t b = 0; b < lut.size; ++b) {
        for (uint32_t g = 0; g < lut.size; ++g) {
            for (uint32_t r = 0; r < lut.size; ++r) {
                float fr = static_cast<float>(r) * inv;
                float fg = static_cast<float>(g) * inv;
                float fb = static_cast<float>(b) * inv;

                float out_r = fr;
                float out_g = fg;
                float out_b = fb;

                if (look.monochrome) {
                    float y = look.mono_filter_rgb[0] * fr + look.mono_filter_rgb[1] * fg +
                              look.mono_filter_rgb[2] * fb;
                    float m = sCurve(y, 0.24f);
                    out_r = m;
                    out_g = m;
                    out_b = m;
                } else if (look.name == "iphone_like") {
                    float y = 0.2126f * fr + 0.7152f * fg + 0.0722f * fb;
                    float mid_w = 4.0f * y * (1.0f - y) * (1.0f - 0.35f * y);
                    out_r = std::clamp(sCurve(fr, 0.14f) + 0.0105f * mid_w, 0.0f, 1.0f);
                    out_g = std::clamp(sCurve(fg, 0.14f) + 0.0028f * mid_w, 0.0f, 1.0f);
                    out_b = std::clamp(sCurve(fb, 0.14f) - 0.0110f * mid_w, 0.0f, 1.0f);
                    float blue_dom = fb - std::max(fr, fg);
                    if (blue_dom > 0.12f && y > 0.30f) {
                        float sky = std::clamp((blue_dom - 0.12f) * 2.0f, 0.0f, 1.0f);
                        out_b = std::clamp(out_b + 0.012f * sky * (1.0f - out_b), 0.0f, 1.0f);
                    }
                } else if (look.name == "vivid") {
                    float y = 0.2126f * fr + 0.7152f * fg + 0.0722f * fb;
                    bool skin_like = (fr > fg && fg > fb && (fr - fb) > 0.05f && (fr - fg) < 0.35f);
                    float boost = skin_like ? 1.06f : 1.18f;
                    out_r = std::clamp(sCurve(y + (fr - y) * boost, 0.12f), 0.0f, 1.0f);
                    out_g = std::clamp(sCurve(y + (fg - y) * boost, 0.12f), 0.0f, 1.0f);
                    out_b = std::clamp(sCurve(y + (fb - y) * boost, 0.12f), 0.0f, 1.0f);
                } else {
                    out_r = std::clamp(sCurve(fr, 0.04f), 0.0f, 1.0f);
                    out_g = std::clamp(sCurve(fg, 0.04f), 0.0f, 1.0f);
                    out_b = std::clamp(sCurve(fb, 0.04f), 0.0f, 1.0f);
                }

                size_t idx = ((static_cast<size_t>(b) * lut.size + g) * lut.size + r) * 3U;
                lut.table[idx + 0] = out_r;
                lut.table[idx + 1] = out_g;
                lut.table[idx + 2] = out_b;
            }
        }
    }
    return lut;
}

bool extractJsonNumber(const std::string& text, const std::string& key, float* out) {
    std::string needle = "\"" + key + "\"";
    size_t pos = text.find(needle);
    if (pos == std::string::npos) return false;
    pos = text.find(':', pos + needle.size());
    if (pos == std::string::npos) return false;
    ++pos;
    while (pos < text.size() &&
           (text[pos] == ' ' || text[pos] == '\t' || text[pos] == '\r' || text[pos] == '\n')) {
        ++pos;
    }
    char* end = nullptr;
    float v = std::strtof(text.c_str() + pos, &end);
    if (end == text.c_str() + pos || !std::isfinite(v)) return false;
    *out = v;
    return true;
}

bool extractJsonString(const std::string& text, const std::string& key, std::string* out) {
    std::string needle = "\"" + key + "\"";
    size_t pos = text.find(needle);
    if (pos == std::string::npos) return false;
    pos = text.find(':', pos + needle.size());
    if (pos == std::string::npos) return false;
    size_t scan = pos + 1;
    while (scan < text.size() &&
           (text[scan] == ' ' || text[scan] == '\t' || text[scan] == '\r' || text[scan] == '\n')) {
        ++scan;
    }
    if (scan >= text.size() || text[scan] != '"') return false;
    size_t q0 = scan;
    size_t q1 = text.find('"', q0 + 1);
    if (q1 == std::string::npos) return false;
    *out = text.substr(q0 + 1, q1 - q0 - 1);
    return true;
}

bool extractJsonBool(const std::string& text, const std::string& key, bool* out) {
    std::string needle = "\"" + key + "\"";
    size_t pos = text.find(needle);
    if (pos == std::string::npos) return false;
    pos = text.find(':', pos + needle.size());
    if (pos == std::string::npos) return false;
    ++pos;
    while (pos < text.size() &&
           (text[pos] == ' ' || text[pos] == '\t' || text[pos] == '\r' || text[pos] == '\n')) {
        ++pos;
    }
    if (text.compare(pos, 4, "true") == 0) {
        *out = true;
        return true;
    }
    if (text.compare(pos, 5, "false") == 0) {
        *out = false;
        return true;
    }
    return false;
}

}

Status createBuiltinLookPreset(const std::string& name, LookPreset* out_preset, uint32_t lut_dim) {
    if (!out_preset) {
        return Status::Error(ErrorCode::InvalidArgument, "out_preset is null");
    }
    LookPreset p;
    if (name == "natural") {
        p.name = "natural";
        p.lut_file = "natural.cube";
        p.saturation = 1.10f;
        p.shadow_lift = 0.42f;
        p.highlight_rolloff = 0.88f;
        p.local_contrast_fine = 0.14f;
        p.local_contrast_mid = 0.10f;
        p.rl_strength = 0.30f;
        p.warmth_shift_k = 0.0f;
        p.monochrome = false;
    } else if (name == "iphone_like") {
        p.name = "iphone_like";
        p.lut_file = "iphone_like.cube";
        p.saturation = 1.10f;
        p.shadow_lift = 0.48f;
        p.highlight_rolloff = 0.92f;
        p.local_contrast_fine = 0.16f;
        p.local_contrast_mid = 0.14f;
        p.rl_strength = 0.30f;
        p.warmth_shift_k = -80.0f;
        p.monochrome = false;
    } else if (name == "vivid") {
        p.name = "vivid";
        p.lut_file = "vivid.cube";
        p.saturation = 1.22f;
        p.shadow_lift = 0.44f;
        p.highlight_rolloff = 0.88f;
        p.local_contrast_fine = 0.16f;
        p.local_contrast_mid = 0.12f;
        p.rl_strength = 0.32f;
        p.warmth_shift_k = -80.0f;
        p.monochrome = false;
    } else if (name == "monochrome") {
        p.name = "monochrome";
        p.lut_file = "monochrome.cube";
        p.saturation = 0.0f;
        p.shadow_lift = 0.36f;
        p.highlight_rolloff = 0.86f;
        p.local_contrast_fine = 0.18f;
        p.local_contrast_mid = 0.15f;
        p.rl_strength = 0.34f;
        p.warmth_shift_k = 0.0f;
        p.monochrome = true;
        p.mono_filter_rgb = {0.38f, 0.52f, 0.10f};
    } else {
        return Status::Error(ErrorCode::NotFound, "unknown look preset: " + name);
    }

    p.lut = buildLookLut(p, lut_dim);
    *out_preset = std::move(p);
    return Status::Ok();
}

Status loadLookPresetJsonFile(const std::string& json_path, LookPreset* out_preset) {
    if (!out_preset) {
        return Status::Error(ErrorCode::InvalidArgument, "out_preset is null");
    }
    std::error_code sz_ec;
    auto fsz = fs::file_size(json_path, sz_ec);
    if (sz_ec || fsz > 65536ULL) {
        return Status::Error(ErrorCode::InvalidArgument, "look preset file unreadable or too large");
    }
    std::ifstream f(json_path, std::ios::binary);
    if (!f.is_open()) {
        return Status::Error(ErrorCode::NotFound, "failed opening look preset: " + json_path);
    }
    std::string text(static_cast<size_t>(fsz), '\0');
    if (fsz > 0ULL) {
        f.read(text.data(), static_cast<std::streamsize>(fsz));
        text.resize(static_cast<size_t>(f.gcount()));
    }

    std::string name = "natural";
    extractJsonString(text, "name", &name);
    LookPreset p;
    if (name == "natural") {
        p.name = "natural";
        p.lut_file = "natural.cube";
        p.saturation = 1.10f;
        p.shadow_lift = 0.42f;
        p.highlight_rolloff = 0.88f;
        p.local_contrast_fine = 0.14f;
        p.local_contrast_mid = 0.10f;
        p.rl_strength = 0.30f;
        p.warmth_shift_k = 0.0f;
        p.monochrome = false;
    } else if (name == "iphone_like") {
        p.name = "iphone_like";
        p.lut_file = "iphone_like.cube";
        p.saturation = 1.10f;
        p.shadow_lift = 0.48f;
        p.highlight_rolloff = 0.92f;
        p.local_contrast_fine = 0.16f;
        p.local_contrast_mid = 0.14f;
        p.rl_strength = 0.30f;
        p.warmth_shift_k = -80.0f;
        p.monochrome = false;
    } else if (name == "vivid") {
        p.name = "vivid";
        p.lut_file = "vivid.cube";
        p.saturation = 1.22f;
        p.shadow_lift = 0.44f;
        p.highlight_rolloff = 0.88f;
        p.local_contrast_fine = 0.16f;
        p.local_contrast_mid = 0.12f;
        p.rl_strength = 0.32f;
        p.warmth_shift_k = -80.0f;
        p.monochrome = false;
    } else if (name == "monochrome") {
        p.name = "monochrome";
        p.lut_file = "monochrome.cube";
        p.saturation = 0.0f;
        p.shadow_lift = 0.36f;
        p.highlight_rolloff = 0.86f;
        p.local_contrast_fine = 0.18f;
        p.local_contrast_mid = 0.15f;
        p.rl_strength = 0.34f;
        p.warmth_shift_k = 0.0f;
        p.monochrome = true;
        p.mono_filter_rgb = {0.38f, 0.52f, 0.10f};
    } else {
        p.name = name;
    }

    extractJsonString(text, "lut_file", &p.lut_file);
    extractJsonNumber(text, "saturation", &p.saturation);
    extractJsonNumber(text, "shadow_lift", &p.shadow_lift);
    extractJsonNumber(text, "highlight_rolloff", &p.highlight_rolloff);
    extractJsonNumber(text, "local_contrast_fine", &p.local_contrast_fine);
    extractJsonNumber(text, "local_contrast_mid", &p.local_contrast_mid);
    extractJsonNumber(text, "rl_strength", &p.rl_strength);
    extractJsonNumber(text, "warmth_shift_k", &p.warmth_shift_k);
    extractJsonBool(text, "monochrome", &p.monochrome);

    p.saturation = std::clamp(p.saturation, 0.0f, 2.0f);
    p.shadow_lift = std::clamp(p.shadow_lift, 0.0f, 1.0f);
    p.highlight_rolloff = std::clamp(p.highlight_rolloff, 0.1f, 2.0f);
    p.local_contrast_fine = std::clamp(p.local_contrast_fine, 0.0f, 1.0f);
    p.local_contrast_mid = std::clamp(p.local_contrast_mid, 0.0f, 1.0f);
    p.rl_strength = std::clamp(p.rl_strength, 0.0f, 1.0f);
    p.warmth_shift_k = std::clamp(p.warmth_shift_k, -2000.0f, 2000.0f);

    bool loaded_cube = false;
    if (!p.lut_file.empty()) {
        fs::path lp(p.lut_file);
        if (lp.is_absolute() || lp.filename() != lp || p.lut_file == "." || p.lut_file == ".." ||
            p.lut_file.find('/') != std::string::npos || p.lut_file.find('\\') != std::string::npos) {
            return Status::Error(ErrorCode::InvalidArgument, "invalid lut_file path in look preset");
        }
        fs::path base_dir = fs::path(json_path).parent_path();
        fs::path cube_path = base_dir / lp;
        std::error_code ec;
        if (fs::is_symlink(cube_path, ec) && !ec) {
            return Status::Error(ErrorCode::InvalidArgument, "symlink lut_file rejected");
        }
        ec.clear();
        if (fs::exists(cube_path, ec) && !ec) {
            fs::path canon_base = fs::weakly_canonical(base_dir, ec);
            fs::path canon_cube = fs::weakly_canonical(cube_path, ec);
            if (!ec && canon_cube.parent_path() == canon_base) {
                Lut3D loaded;
                if (Lut3D::loadCubeFile(canon_cube.string(), &loaded).ok()) {
                    p.lut = std::move(loaded);
                    loaded_cube = true;
                }
            }
        }
    }
    if (!loaded_cube) {
        if (p.name == "natural" || p.name == "iphone_like" || p.name == "vivid" ||
            p.name == "monochrome") {
            p.lut = buildLookLut(p, 33U);
        }
    }

    *out_preset = std::move(p);
    return Status::Ok();
}

Status saveCubeLutFile(const std::string& path, const std::string& title, const Lut3D& lut) {
    if (!lut.valid()) {
        return Status::Error(ErrorCode::InvalidArgument, "invalid 3D LUT for .cube write");
    }
    std::ofstream f(path, std::ios::trunc);
    if (!f.is_open()) {
        return Status::Error(ErrorCode::IoError, "failed creating .cube file: " + path);
    }
    f << "TITLE \"" << title << "\"\n";
    f << "LUT_3D_SIZE " << lut.size << "\n";
    f << "DOMAIN_MIN 0.0 0.0 0.0\n";
    f << "DOMAIN_MAX 1.0 1.0 1.0\n";
    f << std::fixed << std::setprecision(6);
    size_t entries = static_cast<size_t>(lut.size) * lut.size * lut.size;
    for (size_t i = 0; i < entries; ++i) {
        f << lut.table[i * 3 + 0] << " " << lut.table[i * 3 + 1] << " " << lut.table[i * 3 + 2]
          << "\n";
    }
    if (!f.good()) {
        return Status::Error(ErrorCode::IoError, "failed writing .cube file");
    }
    return Status::Ok();
}

void applyWarmthShiftToConfig(const LookPreset& look, const SensorProfile& profile,
                              LinearIspConfig* cfg) {
    if (!cfg) return;
    const float shift = std::isfinite(look.warmth_shift_k) ? look.warmth_shift_k : 0.0f;
    const float base_cct =
        std::clamp(std::isfinite(cfg->cct_kelvin) ? cfg->cct_kelvin : 5200.0f, 2300.0f, 9000.0f);
    const float shifted_cct = std::clamp(base_cct + shift, 2300.0f, 9000.0f);
    cfg->cct_kelvin = shifted_cct;
    if (shift == 0.0f || cfg->awb_manual || shifted_cct == base_cct) {
        return;
    }
    const std::array<float, 3> base_gains = profile.interpolateWbGains(base_cct);
    const std::array<float, 3> shifted_gains = profile.interpolateWbGains(shifted_cct);
    if (base_gains[0] <= 1e-3f || base_gains[2] <= 1e-3f) {
        return;
    }
    const float kr = std::clamp(shifted_gains[0] / base_gains[0], 0.72f, 1.38f);
    const float kb = std::clamp(shifted_gains[2] / base_gains[2], 0.72f, 1.38f);
    if (std::isfinite(cfg->wb_gains[0])) {
        cfg->wb_gains[0] = std::clamp(cfg->wb_gains[0] * kr, 0.1f, 16.0f);
    }
    if (std::isfinite(cfg->wb_gains[2])) {
        cfg->wb_gains[2] = std::clamp(cfg->wb_gains[2] * kb, 0.1f, 16.0f);
    }
}

void applyLookPresetToConfig(const LookPreset& look, const SensorProfile& profile,
                             LinearIspConfig* cfg) {
    if (!cfg) return;
    cfg->saturation = look.saturation;
    cfg->shadow_lift = look.shadow_lift;
    cfg->highlight_rolloff = look.highlight_rolloff;
    cfg->local_contrast_fine = look.local_contrast_fine;
    cfg->local_contrast_mid = look.local_contrast_mid;
    cfg->rl_strength = look.rl_strength;
    applyWarmthShiftToConfig(look, profile, cfg);
    if (look.lut.valid()) {
        cfg->enable_lut = true;
        cfg->lut = look.lut;
    }
}

}
