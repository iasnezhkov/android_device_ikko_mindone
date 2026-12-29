/*
 * SPDX-FileCopyrightText: 2026 The LineageOS Project
 * SPDX-License-Identifier: Apache-2.0
 */

#include "mindone/cam/UltraHdrGainmap.h"
#include "mindone/cam/TileWorkerPool.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <fstream>
#include <iomanip>
#include <sstream>

namespace mindone::cam {

namespace {

constexpr uint32_t kFixedDenom = 1000000U;

inline float srgbEotfU8(uint8_t v) {
    static const std::array<float, 256> kLut = []() {
        std::array<float, 256> t{};
        for (size_t i = 0; i < 256; ++i) {
            float c = static_cast<float>(i) / 255.0f;
            t[i] = (c <= 0.04045f) ? (c / 12.92f) : std::pow((c + 0.055f) / 1.055f, 2.4f);
        }
        return t;
    }();
    return kLut[v];
}

void pushU16BE(std::vector<uint8_t>& out, uint16_t v) {
    out.push_back(static_cast<uint8_t>((v >> 8U) & 0xFFU));
    out.push_back(static_cast<uint8_t>(v & 0xFFU));
}

void pushU32BE(std::vector<uint8_t>& out, uint32_t v) {
    out.push_back(static_cast<uint8_t>((v >> 24U) & 0xFFU));
    out.push_back(static_cast<uint8_t>((v >> 16U) & 0xFFU));
    out.push_back(static_cast<uint8_t>((v >> 8U) & 0xFFU));
    out.push_back(static_cast<uint8_t>(v & 0xFFU));
}

void pushS32BE(std::vector<uint8_t>& out, int32_t v) {
    pushU32BE(out, static_cast<uint32_t>(v));
}

void pushUnsignedFrac(std::vector<uint8_t>& out, float v) {
    float safe = std::isfinite(v) ? std::max(v, 0.0f) : 0.0f;
    uint32_t num = static_cast<uint32_t>(
        std::clamp(std::llround(static_cast<double>(safe) * kFixedDenom), 0LL,
                   static_cast<long long>(UINT32_MAX)));
    pushU32BE(out, num);
    pushU32BE(out, kFixedDenom);
}

void pushSignedFrac(std::vector<uint8_t>& out, float v) {
    float safe = std::isfinite(v) ? std::clamp(v, -2000.0f, 2000.0f) : 0.0f;
    int32_t num = static_cast<int32_t>(
        std::clamp(std::llround(static_cast<double>(safe) * kFixedDenom),
                   static_cast<long long>(INT32_MIN), static_cast<long long>(INT32_MAX)));
    pushS32BE(out, num);
    pushU32BE(out, kFixedDenom);
}

bool readU16BE(const std::vector<uint8_t>& buf, size_t* off, uint16_t* out) {
    if (*off + 2 > buf.size()) return false;
    *out = (static_cast<uint16_t>(buf[*off]) << 8U) | static_cast<uint16_t>(buf[*off + 1]);
    *off += 2;
    return true;
}

bool readU32BE(const std::vector<uint8_t>& buf, size_t* off, uint32_t* out) {
    if (*off + 4 > buf.size()) return false;
    *out = (static_cast<uint32_t>(buf[*off]) << 24U) |
           (static_cast<uint32_t>(buf[*off + 1]) << 16U) |
           (static_cast<uint32_t>(buf[*off + 2]) << 8U) | static_cast<uint32_t>(buf[*off + 3]);
    *off += 4;
    return true;
}

bool readUnsignedFrac(const std::vector<uint8_t>& buf, size_t* off, float* out) {
    uint32_t num = 0;
    uint32_t den = 0;
    if (!readU32BE(buf, off, &num) || !readU32BE(buf, off, &den) || den == 0) {
        return false;
    }
    *out = static_cast<float>(static_cast<double>(num) / static_cast<double>(den));
    return true;
}

bool readSignedFrac(const std::vector<uint8_t>& buf, size_t* off, float* out) {
    uint32_t unum = 0;
    uint32_t den = 0;
    if (!readU32BE(buf, off, &unum) || !readU32BE(buf, off, &den) || den == 0) {
        return false;
    }
    int32_t num = static_cast<int32_t>(unum);
    *out = static_cast<float>(static_cast<double>(num) / static_cast<double>(den));
    return true;
}

}

Status generateUltraHdrGainmap(const RgbImageF32& hdr_linear, const RgbImageU8& sdr_srgb,
                               uint32_t downsample_factor, UltraHdrGainmapImage* out_gainmap) {
    if (!out_gainmap || !hdr_linear.valid() || !sdr_srgb.valid() ||
        hdr_linear.width != sdr_srgb.width || hdr_linear.height != sdr_srgb.height) {
        return Status::Error(ErrorCode::InvalidArgument, "mismatched HDR/SDR dimensions");
    }

    uint32_t ds = std::clamp(downsample_factor, 1U, 8U);
    uint32_t w = hdr_linear.width;
    uint32_t h = hdr_linear.height;
    uint32_t gw = std::max(1U, (w + ds - 1U) / ds);
    uint32_t gh = std::max(1U, (h + ds - 1U) / ds);

    constexpr float kOffset = 0.015625f;
    std::vector<float> log_gains(static_cast<size_t>(gw) * gh, 0.0f);
    TileWorkerPool& pool = TileWorkerPool::sharedBackground();
    const uint32_t n_workers = pool.threadCount();
    std::vector<float> t_min(n_workers, 4.0f);
    std::vector<float> t_max(n_workers, -2.0f);
    std::vector<uint8_t> t_has(n_workers, 0U);

    pool.parallelFor(0U, gh, 16U, [&](uint32_t gy0, uint32_t gy1, uint32_t wid) {
        float lmin = t_min[wid];
        float lmax = t_max[wid];
        bool lhas = t_has[wid] != 0U;
        for (uint32_t gy = gy0; gy < gy1; ++gy) {
            uint32_t y0 = gy * ds;
            uint32_t y1 = std::min(y0 + ds, h);
            float* grow = log_gains.data() + static_cast<size_t>(gy) * gw;
            for (uint32_t gx = 0; gx < gw; ++gx) {
                uint32_t x0 = gx * ds;
                uint32_t x1 = std::min(x0 + ds, w);
                float sum_hdr = 0.0f;
                float sum_sdr = 0.0f;
                uint32_t cnt = 0;
                for (uint32_t y = y0; y < y1; ++y) {
                    const float* hrow = hdr_linear.rgb.data() + static_cast<size_t>(y) * w * 3U;
                    const uint8_t* srow = sdr_srgb.rgb.data() + static_cast<size_t>(y) * w * 3U;
                    for (uint32_t x = x0; x < x1; ++x) {
                        const size_t xo = static_cast<size_t>(x) * 3U;
                        float hr = hrow[xo + 0U];
                        float hg = hrow[xo + 1U];
                        float hb = hrow[xo + 2U];
                        hr = std::isfinite(hr) ? std::max(hr, 0.0f) : 0.0f;
                        hg = std::isfinite(hg) ? std::max(hg, 0.0f) : 0.0f;
                        hb = std::isfinite(hb) ? std::max(hb, 0.0f) : 0.0f;
                        sum_hdr += 0.2126f * hr + 0.7152f * hg + 0.0722f * hb;
                        sum_sdr += 0.2126f * srgbEotfU8(srow[xo + 0U]) +
                                   0.7152f * srgbEotfU8(srow[xo + 1U]) +
                                   0.0722f * srgbEotfU8(srow[xo + 2U]);
                        ++cnt;
                    }
                }
                float inv_c = cnt > 0U ? (1.0f / static_cast<float>(cnt)) : 0.0f;
                float g = std::log2((sum_hdr * inv_c + kOffset) / (sum_sdr * inv_c + kOffset));
                g = std::isfinite(g) ? std::clamp(g, -2.0f, 4.0f) : 0.0f;
                grow[gx] = g;
                if (!lhas) {
                    lmin = g;
                    lmax = g;
                    lhas = true;
                } else {
                    lmin = std::min(lmin, g);
                    lmax = std::max(lmax, g);
                }
            }
        }
        t_min[wid] = lmin;
        t_max[wid] = lmax;
        t_has[wid] = lhas ? 1U : 0U;
    });

    float min_log = 0.0f;
    float max_log = 0.0f;
    bool first = true;
    for (uint32_t i = 0; i < n_workers; ++i) {
        if (!t_has[i]) continue;
        if (first) {
            min_log = t_min[i];
            max_log = t_max[i];
            first = false;
        } else {
            min_log = std::min(min_log, t_min[i]);
            max_log = std::max(max_log, t_max[i]);
        }
    }

    if (max_log - min_log < 0.05f) {
        max_log = min_log + 0.05f;
    }

    UltraHdrMetadata meta;
    meta.min_version = 0;
    meta.writer_version = 0;
    meta.is_multichannel = false;
    meta.use_base_color_space = true;
    meta.gain_map_min = {min_log, min_log, min_log};
    meta.gain_map_max = {max_log, max_log, max_log};
    meta.gamma = {1.0f, 1.0f, 1.0f};
    meta.base_offset = {kOffset, kOffset, kOffset};
    meta.alternate_offset = {kOffset, kOffset, kOffset};
    meta.base_hdr_headroom = 0.0f;
    meta.alternate_hdr_headroom = std::max(0.1f, max_log);

    out_gainmap->width = gw;
    out_gainmap->height = gh;
    out_gainmap->channels = 1;
    out_gainmap->metadata = meta;
    out_gainmap->pixels.resize(static_cast<size_t>(gw) * gh);

    float inv_span = 1.0f / (max_log - min_log);
    for (size_t i = 0; i < log_gains.size(); ++i) {
        float norm = std::clamp((log_gains[i] - min_log) * inv_span, 0.0f, 1.0f);
        out_gainmap->pixels[i] = static_cast<uint8_t>(std::lround(norm * 255.0f));
    }

    return Status::Ok();
}

Status reconstructHdrFromUltraHdr(const RgbImageU8& sdr_srgb, const UltraHdrGainmapImage& gainmap,
                                  float display_boost_stops, RgbImageF32* out_hdr_linear) {
    if (!sdr_srgb.valid() || !gainmap.valid() || !out_hdr_linear) {
        return Status::Error(ErrorCode::InvalidArgument, "invalid UltraHDR reconstruction inputs");
    }
    const auto& m = gainmap.metadata;
    float base_hr = std::isfinite(m.base_hdr_headroom) ? m.base_hdr_headroom : 0.0f;
    float alt_hr = std::isfinite(m.alternate_hdr_headroom) ? m.alternate_hdr_headroom : 1.0f;
    float boost = std::isfinite(display_boost_stops) ? display_boost_stops : base_hr;
    float denom = std::max(alt_hr - base_hr, 1e-4f);
    float weight = std::clamp((boost - base_hr) / denom, 0.0f, 1.0f);

    uint32_t w = sdr_srgb.width;
    uint32_t h = sdr_srgb.height;
    out_hdr_linear->width = w;
    out_hdr_linear->height = h;
    out_hdr_linear->rgb.resize(static_cast<size_t>(w) * h * 3U);

    float scale_x = w > 1 ? static_cast<float>(gainmap.width - 1U) / static_cast<float>(w - 1U) : 0.0f;
    float scale_y = h > 1 ? static_cast<float>(gainmap.height - 1U) / static_cast<float>(h - 1U) : 0.0f;

    auto sampleGain = [&](float gx, float gy, uint32_t ch) -> float {
        uint32_t c_idx = gainmap.channels == 3 ? ch : 0U;
        uint32_t x0 = static_cast<uint32_t>(std::clamp(gx, 0.0f, static_cast<float>(gainmap.width - 1U)));
        uint32_t y0 = static_cast<uint32_t>(std::clamp(gy, 0.0f, static_cast<float>(gainmap.height - 1U)));
        uint32_t x1 = std::min(x0 + 1U, gainmap.width - 1U);
        uint32_t y1 = std::min(y0 + 1U, gainmap.height - 1U);
        float tx = gx - static_cast<float>(x0);
        float ty = gy - static_cast<float>(y0);
        auto at = [&](uint32_t ix, uint32_t iy) -> float {
            return static_cast<float>(
                       gainmap.pixels[(static_cast<size_t>(iy) * gainmap.width + ix) *
                                          gainmap.channels +
                                      c_idx]) /
                   255.0f;
        };
        float top = at(x0, y0) * (1.0f - tx) + at(x1, y0) * tx;
        float bot = at(x0, y1) * (1.0f - tx) + at(x1, y1) * tx;
        return top * (1.0f - ty) + bot * ty;
    };

    for (uint32_t y = 0; y < h; ++y) {
        float gy = static_cast<float>(y) * scale_y;
        for (uint32_t x = 0; x < w; ++x) {
            float gx = static_cast<float>(x) * scale_x;
            size_t idx = (static_cast<size_t>(y) * w + x) * 3U;
            for (uint32_t c = 0; c < 3U; ++c) {
                float sdr_lin = srgbEotfU8(sdr_srgb.rgb[idx + c]);
                float gv = std::clamp(sampleGain(gx, gy, c), 0.0f, 1.0f);
                float gam = std::isfinite(m.gamma[c]) ? std::max(m.gamma[c], 1e-4f) : 1.0f;
                float gmn = std::isfinite(m.gain_map_min[c]) ? m.gain_map_min[c] : 0.0f;
                float gmx = std::isfinite(m.gain_map_max[c]) ? m.gain_map_max[c] : 0.0f;
                float boff = std::isfinite(m.base_offset[c]) ? m.base_offset[c] : 0.0f;
                float aoff = std::isfinite(m.alternate_offset[c]) ? m.alternate_offset[c] : 0.0f;
                float inv_gamma = 1.0f / gam;
                float log_g = gmn + (gmx - gmn) * std::pow(gv, inv_gamma);
                float hdr = (sdr_lin + boff) * std::exp2(weight * log_g) - aoff;
                out_hdr_linear->rgb[idx + c] = std::isfinite(hdr) ? std::max(0.0f, hdr) : 0.0f;
            }
        }
    }

    return Status::Ok();
}

std::string serializeUltraHdrXmp(const UltraHdrMetadata& meta) {
    std::ostringstream oss;
    oss << std::fixed << std::setprecision(6);
    oss << "<x:xmpmeta xmlns:x=\"adobe:ns:meta/\">\n"
        << "  <rdf:RDF xmlns:rdf=\"http://www.w3.org/1999/02/22-rdf-syntax-ns#\">\n"
        << "    <rdf:Description rdf:about=\"\"\n"
        << "      xmlns:hdrgm=\"http://ns.adobe.com/hdr-gain-map/1.0/\"\n"
        << "      hdrgm:Version=\"1.0\"\n"
        << "      hdrgm:GainMapMin=\"" << meta.gain_map_min[0] << "\"\n"
        << "      hdrgm:GainMapMax=\"" << meta.gain_map_max[0] << "\"\n"
        << "      hdrgm:Gamma=\"" << meta.gamma[0] << "\"\n"
        << "      hdrgm:OffsetSDR=\"" << meta.base_offset[0] << "\"\n"
        << "      hdrgm:OffsetHDR=\"" << meta.alternate_offset[0] << "\"\n"
        << "      hdrgm:HDRCapacityMin=\"" << meta.base_hdr_headroom << "\"\n"
        << "      hdrgm:HDRCapacityMax=\"" << meta.alternate_hdr_headroom << "\"\n"
        << "      hdrgm:BaseRenditionIsHDR=\"False\"/>\n"
        << "  </rdf:RDF>\n"
        << "</x:xmpmeta>\n";
    return oss.str();
}

std::vector<uint8_t> serializeIso21496Binary(const UltraHdrMetadata& meta) {
    std::vector<uint8_t> out;
    out.reserve(96);
    pushU16BE(out, meta.min_version);
    pushU16BE(out, meta.writer_version);
    uint8_t flags = 0;
    if (meta.is_multichannel) flags |= 0x80U;
    if (meta.use_base_color_space) flags |= 0x40U;
    out.push_back(flags);
    pushUnsignedFrac(out, meta.base_hdr_headroom);
    pushUnsignedFrac(out, meta.alternate_hdr_headroom);
    uint32_t channels = meta.is_multichannel ? 3U : 1U;
    for (uint32_t c = 0; c < channels; ++c) {
        pushSignedFrac(out, meta.gain_map_min[c]);
        pushSignedFrac(out, meta.gain_map_max[c]);
        pushUnsignedFrac(out, meta.gamma[c]);
        pushSignedFrac(out, meta.base_offset[c]);
        pushSignedFrac(out, meta.alternate_offset[c]);
    }
    return out;
}

Status parseIso21496Binary(const std::vector<uint8_t>& payload, UltraHdrMetadata* out_meta) {
    if (!out_meta || payload.size() < 21U) {
        return Status::Error(ErrorCode::UnsupportedFormat, "ISO 21496-1 payload too small");
    }
    size_t off = 0;
    UltraHdrMetadata meta;
    if (!readU16BE(payload, &off, &meta.min_version) ||
        !readU16BE(payload, &off, &meta.writer_version) || off >= payload.size()) {
        return Status::Error(ErrorCode::UnsupportedFormat, "truncated ISO 21496-1 header");
    }
    if (meta.min_version > 0U) {
        return Status::Error(ErrorCode::UnsupportedFormat, "unsupported ISO 21496-1 min_version");
    }
    uint8_t flags = payload[off++];
    if ((flags & 0x08U) != 0U) {
        return Status::Error(ErrorCode::UnsupportedFormat,
                             "ISO 21496-1 common_denominator flag not supported");
    }
    meta.is_multichannel = (flags & 0x80U) != 0;
    meta.use_base_color_space = (flags & 0x40U) != 0;
    if (!readUnsignedFrac(payload, &off, &meta.base_hdr_headroom) ||
        !readUnsignedFrac(payload, &off, &meta.alternate_hdr_headroom)) {
        return Status::Error(ErrorCode::UnsupportedFormat, "truncated ISO 21496-1 headroom");
    }
    uint32_t channels = meta.is_multichannel ? 3U : 1U;
    for (uint32_t c = 0; c < channels; ++c) {
        if (!readSignedFrac(payload, &off, &meta.gain_map_min[c]) ||
            !readSignedFrac(payload, &off, &meta.gain_map_max[c]) ||
            !readUnsignedFrac(payload, &off, &meta.gamma[c]) ||
            !readSignedFrac(payload, &off, &meta.base_offset[c]) ||
            !readSignedFrac(payload, &off, &meta.alternate_offset[c])) {
            return Status::Error(ErrorCode::UnsupportedFormat, "truncated ISO 21496-1 channel");
        }
        if (!std::isfinite(meta.gamma[c]) || meta.gamma[c] <= 0.0f) {
            return Status::Error(ErrorCode::UnsupportedFormat, "invalid ISO 21496-1 gamma");
        }
    }
    if (!meta.is_multichannel) {
        for (uint32_t c = 1; c < 3U; ++c) {
            meta.gain_map_min[c] = meta.gain_map_min[0];
            meta.gain_map_max[c] = meta.gain_map_max[0];
            meta.gamma[c] = meta.gamma[0];
            meta.base_offset[c] = meta.base_offset[0];
            meta.alternate_offset[c] = meta.alternate_offset[0];
        }
    }
    *out_meta = meta;
    return Status::Ok();
}

Status writePgmGainmapFile(const std::string& path, const UltraHdrGainmapImage& gainmap) {
    if (!gainmap.valid() || gainmap.channels != 1U) {
        return Status::Error(ErrorCode::InvalidArgument, "invalid single-channel gainmap");
    }
    std::ofstream f(path, std::ios::binary | std::ios::trunc);
    if (!f.is_open()) {
        return Status::Error(ErrorCode::IoError, "failed creating PGM gainmap: " + path);
    }
    std::string hdr =
        "P5\n" + std::to_string(gainmap.width) + " " + std::to_string(gainmap.height) + "\n255\n";
    f.write(hdr.data(), static_cast<std::streamsize>(hdr.size()));
    f.write(reinterpret_cast<const char*>(gainmap.pixels.data()),
            static_cast<std::streamsize>(gainmap.pixels.size()));
    if (!f.good()) {
        return Status::Error(ErrorCode::IoError, "failed writing PGM gainmap");
    }
    return Status::Ok();
}

}
