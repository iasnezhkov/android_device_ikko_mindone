/*
 * SPDX-FileCopyrightText: 2026 The LineageOS Project
 * SPDX-License-Identifier: Apache-2.0
 */

#include "mindone/cam/IspPipeline.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <fstream>
#include <sstream>

namespace mindone::cam {

namespace {

float smoothstep(float edge0, float edge1, float x) {
    if (edge1 <= edge0) {
        return x >= edge1 ? 1.0f : 0.0f;
    }
    float t = std::clamp((x - edge0) / (edge1 - edge0), 0.0f, 1.0f);
    return t * t * (3.0f - 2.0f * t);
}

float srgbOetf(float lin) {
    float c = std::clamp(lin, 0.0f, 1.0f);
    if (c <= 0.0031308f) {
        return 12.92f * c;
    }
    return 1.055f * std::pow(c, 1.0f / 2.4f) - 0.055f;
}

float atClamped(const std::vector<float>& img, uint32_t w, uint32_t h, int32_t x, int32_t y) {
    int32_t cx = std::clamp(x, 0, static_cast<int32_t>(w) - 1);
    int32_t cy = std::clamp(y, 0, static_cast<int32_t>(h) - 1);
    return img[static_cast<size_t>(cy) * w + static_cast<size_t>(cx)];
}

void demosaicBayerEdgeAware(const std::vector<float>& plane, uint32_t w, uint32_t h,
                            CfaPattern pat, std::vector<float>* out_rgb) {
    out_rgb->assign(static_cast<size_t>(w) * h * 3, 0.0f);
    std::vector<float> g_plane(static_cast<size_t>(w) * h, 0.0f);

    for (uint32_t y = 0; y < h; ++y) {
        for (uint32_t x = 0; x < w; ++x) {
            uint8_t color = cfaColorAt(pat, x, y, false);
            size_t idx = static_cast<size_t>(y) * w + x;
            if (color == 1) {
                g_plane[idx] = plane[idx];
            } else {
                int32_t ix = static_cast<int32_t>(x);
                int32_t iy = static_cast<int32_t>(y);
                float c = plane[idx];
                float gl = atClamped(plane, w, h, ix - 1, iy);
                float gr = atClamped(plane, w, h, ix + 1, iy);
                float gu = atClamped(plane, w, h, ix, iy - 1);
                float gd = atClamped(plane, w, h, ix, iy + 1);
                float cl2 = atClamped(plane, w, h, ix - 2, iy);
                float cr2 = atClamped(plane, w, h, ix + 2, iy);
                float cu2 = atClamped(plane, w, h, ix, iy - 2);
                float cd2 = atClamped(plane, w, h, ix, iy + 2);

                float dh = std::abs(gl - gr) + std::abs(2.0f * c - cl2 - cr2);
                float dv = std::abs(gu - gd) + std::abs(2.0f * c - cu2 - cd2);
                float gh = 0.5f * (gl + gr) + 0.125f * (2.0f * c - cl2 - cr2);
                float gv = 0.5f * (gu + gd) + 0.125f * (2.0f * c - cu2 - cd2);
                float wh = 1.0f / (dh + 1e-4f);
                float wv = 1.0f / (dv + 1e-4f);
                g_plane[idx] = std::max(0.0f, (wh * gh + wv * gv) / (wh + wv));
            }
        }
    }

    for (uint32_t y = 0; y < h; ++y) {
        for (uint32_t x = 0; x < w; ++x) {
            uint8_t color = cfaColorAt(pat, x, y, false);
            int32_t ix = static_cast<int32_t>(x);
            int32_t iy = static_cast<int32_t>(y);
            size_t idx = static_cast<size_t>(y) * w + x;
            float g = g_plane[idx];
            float r = g;
            float b = g;

            if (color == 0) {
                r = plane[idx];
                float bd = 0.25f * ((atClamped(plane, w, h, ix - 1, iy - 1) -
                                     atClamped(g_plane, w, h, ix - 1, iy - 1)) +
                                    (atClamped(plane, w, h, ix + 1, iy - 1) -
                                     atClamped(g_plane, w, h, ix + 1, iy - 1)) +
                                    (atClamped(plane, w, h, ix - 1, iy + 1) -
                                     atClamped(g_plane, w, h, ix - 1, iy + 1)) +
                                    (atClamped(plane, w, h, ix + 1, iy + 1) -
                                     atClamped(g_plane, w, h, ix + 1, iy + 1)));
                b = std::max(0.0f, g + bd);
            } else if (color == 2) {
                b = plane[idx];
                float rd = 0.25f * ((atClamped(plane, w, h, ix - 1, iy - 1) -
                                     atClamped(g_plane, w, h, ix - 1, iy - 1)) +
                                    (atClamped(plane, w, h, ix + 1, iy - 1) -
                                     atClamped(g_plane, w, h, ix + 1, iy - 1)) +
                                    (atClamped(plane, w, h, ix - 1, iy + 1) -
                                     atClamped(g_plane, w, h, ix - 1, iy + 1)) +
                                    (atClamped(plane, w, h, ix + 1, iy + 1) -
                                     atClamped(g_plane, w, h, ix + 1, iy + 1)));
                r = std::max(0.0f, g + rd);
            } else {
                uint8_t left_c = cfaColorAt(pat, x > 0 ? x - 1 : x + 1, y, false);
                float h_diff = 0.5f * ((atClamped(plane, w, h, ix - 1, iy) -
                                        atClamped(g_plane, w, h, ix - 1, iy)) +
                                       (atClamped(plane, w, h, ix + 1, iy) -
                                        atClamped(g_plane, w, h, ix + 1, iy)));
                float v_diff = 0.5f * ((atClamped(plane, w, h, ix, iy - 1) -
                                        atClamped(g_plane, w, h, ix, iy - 1)) +
                                       (atClamped(plane, w, h, ix, iy + 1) -
                                        atClamped(g_plane, w, h, ix, iy + 1)));
                if (left_c == 0) {
                    r = std::max(0.0f, g + h_diff);
                    b = std::max(0.0f, g + v_diff);
                } else {
                    b = std::max(0.0f, g + h_diff);
                    r = std::max(0.0f, g + v_diff);
                }
            }

            (*out_rgb)[idx * 3 + 0] = r;
            (*out_rgb)[idx * 3 + 1] = g;
            (*out_rgb)[idx * 3 + 2] = b;
        }
    }
}

void demosaicQuadBayerSnrAdaptive(const std::vector<float>& plane, uint32_t w, uint32_t h,
                                  CfaPattern pat, const NoiseModel& noise,
                                  const LinearIspConfig& cfg, std::vector<float>* out_rgb) {
    uint32_t hw = w / 2U;
    uint32_t hh = h / 2U;
    std::vector<float> binned(static_cast<size_t>(hw) * hh, 0.0f);
    for (uint32_t by = 0; by < hh; ++by) {
        for (uint32_t bx = 0; bx < hw; ++bx) {
            uint32_t x = bx * 2U;
            uint32_t y = by * 2U;
            float avg = 0.25f * (plane[static_cast<size_t>(y) * w + x] +
                                 plane[static_cast<size_t>(y) * w + x + 1] +
                                 plane[static_cast<size_t>(y + 1) * w + x] +
                                 plane[static_cast<size_t>(y + 1) * w + x + 1]);
            binned[static_cast<size_t>(by) * hw + bx] = avg;
        }
    }

    std::vector<float> binned_rgb;
    demosaicBayerEdgeAware(binned, hw, hh, pat, &binned_rgb);

    std::vector<float> remosaiced(static_cast<size_t>(w) * h, 0.0f);
    for (uint32_t y = 0; y < h; ++y) {
        for (uint32_t x = 0; x < w; ++x) {
            uint8_t quad_color = cfaColorAt(pat, x, y, true);
            uint8_t bayer_color = cfaColorAt(pat, x, y, false);
            size_t idx = static_cast<size_t>(y) * w + x;
            if (quad_color == bayer_color) {
                remosaiced[idx] = plane[idx];
            } else {
                uint32_t bx = std::min(x / 2U, hw - 1U);
                uint32_t by = std::min(y / 2U, hh - 1U);
                float bin_same = binned_rgb[(static_cast<size_t>(by) * hw + bx) * 3 + quad_color];
                float bin_target = binned_rgb[(static_cast<size_t>(by) * hw + bx) * 3 + bayer_color];
                float detail = plane[idx] - bin_same;
                remosaiced[idx] = std::max(0.0f, bin_target + detail);
            }
        }
    }

    std::vector<float> full_rgb;
    demosaicBayerEdgeAware(remosaiced, w, h, pat, &full_rgb);

    out_rgb->resize(static_cast<size_t>(w) * h * 3);
    for (uint32_t y = 0; y < h; ++y) {
        float fy = (static_cast<float>(y) + 0.5f) * 0.5f - 0.5f;
        uint32_t y0 = static_cast<uint32_t>(std::clamp(std::floor(fy), 0.0f, static_cast<float>(hh - 1)));
        uint32_t y1 = std::min(y0 + 1U, hh - 1U);
        float ty = std::clamp(fy - static_cast<float>(y0), 0.0f, 1.0f);
        for (uint32_t x = 0; x < w; ++x) {
            float fx = (static_cast<float>(x) + 0.5f) * 0.5f - 0.5f;
            uint32_t x0 = static_cast<uint32_t>(std::clamp(std::floor(fx), 0.0f, static_cast<float>(hw - 1)));
            uint32_t x1 = std::min(x0 + 1U, hw - 1U);
            float tx = std::clamp(fx - static_cast<float>(x0), 0.0f, 1.0f);

            float bin_val = binned[static_cast<size_t>(std::min(y / 2U, hh - 1U)) * hw +
                                   std::min(x / 2U, hw - 1U)];
            float sigma = std::sqrt(noise.variance(bin_val, cfg.analog_gain, cfg.sensor_temp_c));
            float snr_loc = bin_val / std::max(sigma, 1e-6f);
            float alpha = smoothstep(cfg.quad_snr_low, cfg.quad_snr_high, snr_loc);

            size_t idx = (static_cast<size_t>(y) * w + x) * 3;
            for (int c = 0; c < 3; ++c) {
                float b00 = binned_rgb[(static_cast<size_t>(y0) * hw + x0) * 3 + c];
                float b10 = binned_rgb[(static_cast<size_t>(y0) * hw + x1) * 3 + c];
                float b01 = binned_rgb[(static_cast<size_t>(y1) * hw + x0) * 3 + c];
                float b11 = binned_rgb[(static_cast<size_t>(y1) * hw + x1) * 3 + c];
                float b_interp = (b00 * (1.0f - tx) + b10 * tx) * (1.0f - ty) +
                                 (b01 * (1.0f - tx) + b11 * tx) * ty;
                (*out_rgb)[idx + c] = b_interp * (1.0f - alpha) + full_rgb[idx + c] * alpha;
            }
        }
    }
}

void boxBlurSeparable(const std::vector<float>& src, uint32_t w, uint32_t h, int32_t radius,
                      std::vector<float>* dst) {
    std::vector<float> tmp(src.size(), 0.0f);
    dst->assign(src.size(), 0.0f);
    float inv = 1.0f / static_cast<float>(2 * radius + 1);

    for (uint32_t y = 0; y < h; ++y) {
        const float* srow = src.data() + static_cast<size_t>(y) * w;
        float* trow = tmp.data() + static_cast<size_t>(y) * w;
        float acc = 0.0f;
        for (int32_t k = -radius; k <= radius; ++k) {
            acc += srow[std::clamp(k, 0, static_cast<int32_t>(w) - 1)];
        }
        trow[0] = acc * inv;
        for (uint32_t x = 1; x < w; ++x) {
            int32_t add_x = std::min(static_cast<int32_t>(x) + radius, static_cast<int32_t>(w) - 1);
            int32_t sub_x = std::max(static_cast<int32_t>(x) - radius - 1, 0);
            acc += srow[add_x] - srow[sub_x];
            trow[x] = acc * inv;
        }
    }

    for (uint32_t x = 0; x < w; ++x) {
        float acc = 0.0f;
        for (int32_t k = -radius; k <= radius; ++k) {
            int32_t cy = std::clamp(k, 0, static_cast<int32_t>(h) - 1);
            acc += tmp[static_cast<size_t>(cy) * w + x];
        }
        (*dst)[x] = acc * inv;
        for (uint32_t y = 1; y < h; ++y) {
            int32_t add_y = std::min(static_cast<int32_t>(y) + radius, static_cast<int32_t>(h) - 1);
            int32_t sub_y = std::max(static_cast<int32_t>(y) - radius - 1, 0);
            acc += tmp[static_cast<size_t>(add_y) * w + x] -
                   tmp[static_cast<size_t>(sub_y) * w + x];
            (*dst)[static_cast<size_t>(y) * w + x] = acc * inv;
        }
    }
}

void gaussianBlurSeparable(const std::vector<float>& src, uint32_t w, uint32_t h, float sigma,
                           std::vector<float>* dst) {
    float s = std::clamp(sigma, 0.25f, 3.0f);
    int32_t radius = std::max(1, static_cast<int32_t>(std::ceil(s * 2.5f)));
    std::vector<float> k(static_cast<size_t>(2 * radius + 1), 0.0f);
    float ksum = 0.0f;
    for (int32_t i = -radius; i <= radius; ++i) {
        float v = std::exp(-0.5f * static_cast<float>(i * i) / (s * s));
        k[static_cast<size_t>(i + radius)] = v;
        ksum += v;
    }
    for (float& v : k) {
        v /= ksum;
    }

    std::vector<float> tmp(src.size(), 0.0f);
    dst->assign(src.size(), 0.0f);
    for (uint32_t y = 0; y < h; ++y) {
        const float* srow = src.data() + static_cast<size_t>(y) * w;
        float* trow = tmp.data() + static_cast<size_t>(y) * w;
        for (uint32_t x = 0; x < w; ++x) {
            float acc = 0.0f;
            for (int32_t d = -radius; d <= radius; ++d) {
                int32_t cx = std::clamp(static_cast<int32_t>(x) + d, 0, static_cast<int32_t>(w) - 1);
                acc += srow[cx] * k[static_cast<size_t>(d + radius)];
            }
            trow[x] = acc;
        }
    }
    for (uint32_t y = 0; y < h; ++y) {
        float* drow = dst->data() + static_cast<size_t>(y) * w;
        for (uint32_t x = 0; x < w; ++x) {
            float acc = 0.0f;
            for (int32_t d = -radius; d <= radius; ++d) {
                int32_t cy = std::clamp(static_cast<int32_t>(y) + d, 0, static_cast<int32_t>(h) - 1);
                acc += tmp[static_cast<size_t>(cy) * w + x] * k[static_cast<size_t>(d + radius)];
            }
            drow[x] = acc;
        }
    }
}

void richardsonLucyDeconvLuma(const std::vector<float>& y_in, uint32_t w, uint32_t h,
                              uint32_t iterations, float psf_sigma, float damping,
                              std::vector<float>* y_out) {
    size_t npix = y_in.size();
    *y_out = y_in;
    uint32_t iters = std::clamp(iterations, 1U, 8U);
    float damp = std::max(damping, 1e-4f);
    std::vector<float> blurred;
    std::vector<float> ratio(npix, 1.0f);
    std::vector<float> corr;

    for (uint32_t it = 0; it < iters; ++it) {
        gaussianBlurSeparable(*y_out, w, h, psf_sigma, &blurred);
        for (size_t i = 0; i < npix; ++i) {
            float obs = std::max(y_in[i], 0.0f);
            float est = std::max(blurred[i], 1e-4f);
            float diff = obs - est;
            float gate = (diff * diff) / (diff * diff + damp * damp);
            float r = 1.0f + gate * ((obs + 1e-4f) / (est + 1e-4f) - 1.0f);
            ratio[i] = std::clamp(r, 0.72f, 1.38f);
        }
        gaussianBlurSeparable(ratio, w, h, psf_sigma, &corr);
        for (size_t i = 0; i < npix; ++i) {
            (*y_out)[i] = std::clamp((*y_out)[i] * corr[i], 0.0f, 1.0f);
        }
    }
}

}

Lut3D Lut3D::createIdentity(uint32_t dim) {
    Lut3D lut;
    lut.size = std::max(dim, 2U);
    lut.table.resize(static_cast<size_t>(lut.size) * lut.size * lut.size * 3);
    float scale = 1.0f / static_cast<float>(lut.size - 1U);
    for (uint32_t b = 0; b < lut.size; ++b) {
        for (uint32_t g = 0; g < lut.size; ++g) {
            for (uint32_t r = 0; r < lut.size; ++r) {
                size_t idx = ((static_cast<size_t>(b) * lut.size + g) * lut.size + r) * 3;
                lut.table[idx + 0] = static_cast<float>(r) * scale;
                lut.table[idx + 1] = static_cast<float>(g) * scale;
                lut.table[idx + 2] = static_cast<float>(b) * scale;
            }
        }
    }
    return lut;
}

Status Lut3D::loadCubeFile(const std::string& path, Lut3D* out_lut) {
    if (!out_lut) {
        return Status::Error(ErrorCode::InvalidArgument, "out_lut is null");
    }
    std::ifstream f(path);
    if (!f.is_open()) {
        return Status::Error(ErrorCode::NotFound, "failed opening cube LUT: " + path);
    }
    Lut3D lut;
    std::string line;
    while (std::getline(f, line)) {
        if (line.empty() || line[0] == '#') {
            continue;
        }
        std::istringstream iss(line);
        std::string tok;
        iss >> tok;
        if (tok == "LUT_3D_SIZE") {
            uint32_t parsed_sz = 0;
            if (!(iss >> parsed_sz) || parsed_sz < 2U || parsed_sz > 65U) {
                return Status::Error(ErrorCode::UnsupportedFormat, "invalid LUT_3D_SIZE");
            }
            lut.size = parsed_sz;
            lut.table.reserve(static_cast<size_t>(lut.size) * lut.size * lut.size * 3);
        } else if (tok == "TITLE" || tok == "DOMAIN_MIN" || tok == "DOMAIN_MAX") {
            continue;
        } else {
            try {
                float r = std::stof(tok);
                float g = 0.0f;
                float b = 0.0f;
                if (iss >> g >> b) {
                    if (!std::isfinite(r) || !std::isfinite(g) || !std::isfinite(b)) {
                        return Status::Error(ErrorCode::UnsupportedFormat, "non-finite LUT value");
                    }
                    lut.table.push_back(r);
                    lut.table.push_back(g);
                    lut.table.push_back(b);
                }
            } catch (...) {
                continue;
            }
        }
    }
    if (!lut.valid()) {
        return Status::Error(ErrorCode::UnsupportedFormat, "invalid or incomplete .cube LUT");
    }
    *out_lut = std::move(lut);
    return Status::Ok();
}

Vec3f Lut3D::sampleTetrahedral(const Vec3f& rgb) const {
    if (!valid()) {
        return rgb;
    }
    float max_i = static_cast<float>(size - 1U);
    float rx = std::isfinite(rgb.x) ? rgb.x : 0.0f;
    float gx = std::isfinite(rgb.y) ? rgb.y : 0.0f;
    float bx = std::isfinite(rgb.z) ? rgb.z : 0.0f;
    float fr = std::clamp(rx, 0.0f, 1.0f) * max_i;
    float fg = std::clamp(gx, 0.0f, 1.0f) * max_i;
    float fb = std::clamp(bx, 0.0f, 1.0f) * max_i;

    uint32_t r0 = static_cast<uint32_t>(fr);
    uint32_t g0 = static_cast<uint32_t>(fg);
    uint32_t b0 = static_cast<uint32_t>(fb);
    uint32_t r1 = std::min(r0 + 1U, size - 1U);
    uint32_t g1 = std::min(g0 + 1U, size - 1U);
    uint32_t b1 = std::min(b0 + 1U, size - 1U);

    float dr = fr - static_cast<float>(r0);
    float dg = fg - static_cast<float>(g0);
    float db = fb - static_cast<float>(b0);

    auto fetch = [&](uint32_t r, uint32_t g, uint32_t b) -> Vec3f {
        size_t idx = ((static_cast<size_t>(b) * size + g) * size + r) * 3;
        return {table[idx], table[idx + 1], table[idx + 2]};
    };
    auto blend4 = [](const Vec3f& c0, float w0, const Vec3f& c1, float w1,
                     const Vec3f& c2, float w2, const Vec3f& c3, float w3) -> Vec3f {
        return {
            c0.x * w0 + c1.x * w1 + c2.x * w2 + c3.x * w3,
            c0.y * w0 + c1.y * w1 + c2.y * w2 + c3.y * w3,
            c0.z * w0 + c1.z * w1 + c2.z * w2 + c3.z * w3,
        };
    };

    Vec3f c000 = fetch(r0, g0, b0);
    Vec3f c111 = fetch(r1, g1, b1);

    if (dr >= dg) {
        if (dg >= db) {
            return blend4(c000, 1.0f - dr, fetch(r1, g0, b0), dr - dg,
                          fetch(r1, g1, b0), dg - db, c111, db);
        }
        if (dr >= db) {
            return blend4(c000, 1.0f - dr, fetch(r1, g0, b0), dr - db,
                          fetch(r1, g0, b1), db - dg, c111, dg);
        }
        return blend4(c000, 1.0f - db, fetch(r0, g0, b1), db - dr,
                      fetch(r1, g0, b1), dr - dg, c111, dg);
    }
    if (db >= dg) {
        return blend4(c000, 1.0f - db, fetch(r0, g0, b1), db - dg,
                      fetch(r0, g1, b1), dg - dr, c111, dr);
    }
    if (db >= dr) {
        return blend4(c000, 1.0f - dg, fetch(r0, g1, b0), dg - db,
                      fetch(r0, g1, b1), db - dr, c111, dr);
    }
    return blend4(c000, 1.0f - dg, fetch(r0, g1, b0), dg - dr,
                  fetch(r1, g1, b0), dr - db, c111, db);
}

Status LinearIspPipeline::finishLinearRgb(const RgbImageF32& camera_rgb,
                                          const std::vector<float>& sat_mask,
                                          const SensorProfile& profile, const LinearIspConfig& cfg,
                                          RgbImageF32* out_linear, RgbImageU8* out_srgb) const {
    if (!camera_rgb.valid()) {
        return Status::Error(ErrorCode::InvalidArgument, "invalid linear RGB image");
    }
    uint32_t w = camera_rgb.width;
    uint32_t h = camera_rgb.height;
    size_t npix = static_cast<size_t>(w) * h;
    std::vector<float> rgb = camera_rgb.rgb;

    Matrix3x3 ccm = profile.interpolateCcm(cfg.cct_kelvin);
    float iso_desat = 1.0f - 0.14f * smoothstep(16.0f, 64.0f, cfg.analog_gain);
    float eff_sat = std::clamp(cfg.saturation, 0.0f, 2.0f) * iso_desat;
    bool has_sat_mask = sat_mask.size() == npix;

    for (size_t i = 0; i < npix; ++i) {
        Vec3f in = {rgb[i * 3 + 0], rgb[i * 3 + 1], rgb[i * 3 + 2]};
        Vec3f c = ccm.mul(in);
        c.x = std::max(0.0f, c.x);
        c.y = std::max(0.0f, c.y);
        c.z = std::max(0.0f, c.z);
        float y_lin = 0.2126f * c.x + 0.7152f * c.y + 0.0722f * c.z;
        float r_out = std::max(0.0f, y_lin + (c.x - y_lin) * eff_sat);
        float g_out = std::max(0.0f, y_lin + (c.y - y_lin) * eff_sat);
        float b_out = std::max(0.0f, y_lin + (c.z - y_lin) * eff_sat);
        float sm = has_sat_mask ? sat_mask[i] : 0.0f;
        float c_max = std::max({r_out, g_out, b_out});
        float c_min = std::min({r_out, g_out, b_out});
        float hi_shoulder = smoothstep(0.92f, 1.38f, c_max) * smoothstep(0.45f, 0.85f, c_min);
        float sm_eff = std::max(sm, hi_shoulder);
        if (sm_eff > 0.0f) {
            float neutral = std::max({y_lin, g_out, c_min});
            r_out = r_out * (1.0f - sm_eff) + neutral * sm_eff;
            g_out = g_out * (1.0f - sm_eff) + neutral * sm_eff;
            b_out = b_out * (1.0f - sm_eff) + neutral * sm_eff;
        }
        if (cfg.enable_highlight_magenta_despill) {
            float y_post = 0.2126f * r_out + 0.7152f * g_out + 0.0722f * b_out;
            float srgb_l = srgbOetf(std::min(y_post, 1.0f));
            float mag_excess = std::min(r_out, b_out) - g_out;
            if (srgb_l > cfg.highlight_despill_luma && mag_excess > 0.0f) {
                float sr = srgbOetf(std::min(r_out, 1.0f));
                float sg = srgbOetf(std::min(g_out, 1.0f));
                float sb = srgbOetf(std::min(b_out, 1.0f));
                float smax = std::max({sr, sg, sb, 1e-4f});
                float smin = std::min({sr, sg, sb});
                float srgb_chroma = (smax - smin) / smax;
                float luma_w = smoothstep(cfg.highlight_despill_luma, 0.83f, srgb_l);
                float neutral_w = 1.0f - smoothstep(0.22f, 0.38f, srgb_chroma);
                float despill = luma_w * neutral_w * 0.92f;
                r_out = r_out * (1.0f - despill) + y_post * despill;
                g_out = g_out * (1.0f - despill) + y_post * despill;
                b_out = b_out * (1.0f - despill) + y_post * despill;
            }
        }
        rgb[i * 3 + 0] = r_out;
        rgb[i * 3 + 1] = g_out;
        rgb[i * 3 + 2] = b_out;
    }

    if (out_linear) {
        out_linear->width = w;
        out_linear->height = h;
        out_linear->rgb = rgb;
    }

    if (cfg.enable_ltm) {
        std::vector<float> lum(npix, 0.0f);
        std::array<uint64_t, 512> hist{};
        for (size_t i = 0; i < npix; ++i) {
            float raw_l =
                0.2126f * rgb[i * 3 + 0] + 0.7152f * rgb[i * 3 + 1] + 0.0722f * rgb[i * 3 + 2];
            float l = std::isfinite(raw_l) ? std::max(1e-6f, raw_l) : 1e-6f;
            lum[i] = l;
            size_t bin = static_cast<size_t>(
                std::clamp(l * (511.0f / 2.5f), 0.0f, 511.0f));
            hist[bin]++;
        }

        float ae_gain = 1.0f;
        if (cfg.enable_auto_exposure && npix > 0) {
            auto histPct = [&](double frac) -> float {
                uint64_t target = static_cast<uint64_t>(frac * static_cast<double>(npix));
                uint64_t acc = 0;
                for (size_t b = 0; b < 512; ++b) {
                    acc += hist[b];
                    if (acc >= target) {
                        return (static_cast<float>(b) + 0.5f) * (2.5f / 511.0f);
                    }
                }
                return 2.5f;
            };
            float p50 = histPct(0.50);
            float p98 = histPct(0.98);
            if (p50 > 0.005f) {
                float gain_mid = 0.175f / std::max(p50, 0.025f);
                float gain_hi = 1.25f / std::max(p98, 0.25f);
                ae_gain = std::clamp(std::min(gain_mid, std::max(gain_hi, 1.0f)), 0.85f, 1.95f);
            }
        }

        std::vector<float> base_lum;
        int32_t blur_r = std::clamp(static_cast<int32_t>(std::min(w, h) / 64U), 2, 16);
        boxBlurSeparable(lum, w, h, blur_r, &base_lum);

        float knee = 0.62f;
        float w_span = std::max(cfg.highlight_rolloff * 2.2f - knee, 0.45f);
        float alpha = (1.0f - knee) / w_span;
        for (size_t i = 0; i < npix; ++i) {
            float l = lum[i];
            float bl_raw = std::max(base_lum[i], 1e-4f);
            float bl_s = bl_raw * ae_gain;
            float shadow_boost = 1.0f + cfg.shadow_lift * 0.85f * std::exp(-bl_s * 7.5f);
            float x = l * ae_gain * shadow_boost;
            float mapped = x;
            if (x > knee) {
                float t = (x - knee) / w_span;
                mapped = knee + (1.0f - knee) * (t / (t + alpha));
            }
            float detail = std::clamp(l / bl_raw, 0.70f, 1.40f);
            float out_l = std::clamp(mapped * std::pow(detail, 0.12f), 0.0f, 1.0f);
            float ratio = out_l / l;
            float sr = rgb[i * 3 + 0] * ratio;
            float sg = rgb[i * 3 + 1] * ratio;
            float sb = rgb[i * 3 + 2] * ratio;
            float mn = std::min({sr, sg, sb});
            float hi_white = smoothstep(0.76f, 0.92f, out_l) * smoothstep(0.48f, 0.72f, mn);
            if (hi_white > 0.0f) {
                sr = sr * (1.0f - hi_white) + out_l * hi_white;
                sg = sg * (1.0f - hi_white) + out_l * hi_white;
                sb = sb * (1.0f - hi_white) + out_l * hi_white;
            }
            rgb[i * 3 + 0] = std::clamp(sr, 0.0f, 1.0f);
            rgb[i * 3 + 1] = std::clamp(sg, 0.0f, 1.0f);
            rgb[i * 3 + 2] = std::clamp(sb, 0.0f, 1.0f);
        }
    }

    for (size_t i = 0; i < npix * 3; ++i) {
        rgb[i] = srgbOetf(rgb[i]);
    }

    if (cfg.enable_local_contrast &&
        (cfg.local_contrast_fine > 0.0f || cfg.local_contrast_mid > 0.0f)) {
        std::vector<float> lum(npix, 0.0f);
        for (size_t i = 0; i < npix; ++i) {
            lum[i] = 0.2126f * rgb[i * 3 + 0] + 0.7152f * rgb[i * 3 + 1] + 0.0722f * rgb[i * 3 + 2];
        }
        std::vector<float> fine_base;
        std::vector<float> mid_base;
        boxBlurSeparable(lum, w, h, 2, &fine_base);
        int32_t mid_r = std::clamp(static_cast<int32_t>(std::min(w, h) / 48U), 4, 12);
        boxBlurSeparable(fine_base, w, h, mid_r, &mid_base);

        float lim = std::clamp(cfg.sharpen_overshoot_limit * 0.9f, 0.01f, 0.06f);
        for (size_t i = 0; i < npix; ++i) {
            float l = lum[i];
            float sigma = std::sqrt(
                profile.noise_model.variance(std::max(l * l, 0.005f), cfg.analog_gain, cfg.sensor_temp_c));
            float noise_floor = std::max(sigma * 2.5f, 0.012f);
            float d_fine = l - fine_base[i];
            float d_mid = fine_base[i] - mid_base[i];
            float gate_fine = smoothstep(noise_floor, noise_floor * 3.0f, std::abs(d_fine));
            float gate_mid = smoothstep(noise_floor * 0.8f, noise_floor * 2.4f, std::abs(d_mid));
            float hi_taper = 1.0f - smoothstep(0.86f, 0.98f, l);
            float sh_taper = smoothstep(0.05f, 0.16f, l);
            float delta = (d_fine * cfg.local_contrast_fine * gate_fine +
                           d_mid * cfg.local_contrast_mid * gate_mid) *
                          hi_taper * sh_taper;
            delta = std::clamp(delta, -lim, lim);
            rgb[i * 3 + 0] = std::clamp(rgb[i * 3 + 0] + delta, 0.0f, 1.0f);
            rgb[i * 3 + 1] = std::clamp(rgb[i * 3 + 1] + delta, 0.0f, 1.0f);
            rgb[i * 3 + 2] = std::clamp(rgb[i * 3 + 2] + delta, 0.0f, 1.0f);
        }
    }

    if (cfg.enable_lut && cfg.lut.valid()) {
        for (size_t i = 0; i < npix; ++i) {
            Vec3f mapped = cfg.lut.sampleTetrahedral({rgb[i * 3], rgb[i * 3 + 1], rgb[i * 3 + 2]});
            rgb[i * 3 + 0] = mapped.x;
            rgb[i * 3 + 1] = mapped.y;
            rgb[i * 3 + 2] = mapped.z;
        }
    }

    if (cfg.enable_chroma_nr && cfg.chroma_nr_strength > 0.0f) {
        std::vector<float> y_ch(npix);
        std::vector<float> cb_ch(npix);
        std::vector<float> cr_ch(npix);
        for (size_t i = 0; i < npix; ++i) {
            float r = rgb[i * 3 + 0];
            float g = rgb[i * 3 + 1];
            float b = rgb[i * 3 + 2];
            float y = 0.299f * r + 0.587f * g + 0.114f * b;
            y_ch[i] = y;
            cb_ch[i] = (b - y) * 0.564f;
            cr_ch[i] = (r - y) * 0.713f;
        }
        std::vector<float> cb_blur;
        std::vector<float> cr_blur;
        boxBlurSeparable(cb_ch, w, h, 2, &cb_blur);
        boxBlurSeparable(cr_ch, w, h, 2, &cr_blur);
        float k = std::clamp(cfg.chroma_nr_strength, 0.0f, 1.0f);
        for (size_t i = 0; i < npix; ++i) {
            float y = y_ch[i];
            float cb = cb_ch[i] * (1.0f - k) + cb_blur[i] * k;
            float cr = cr_ch[i] * (1.0f - k) + cr_blur[i] * k;
            rgb[i * 3 + 0] = std::clamp(y + 1.402f * cr, 0.0f, 1.0f);
            rgb[i * 3 + 1] = std::clamp(y - 0.344136f * cb - 0.714136f * cr, 0.0f, 1.0f);
            rgb[i * 3 + 2] = std::clamp(y + 1.772f * cb, 0.0f, 1.0f);
        }
    }

    if (cfg.enable_rl_deconv && cfg.rl_strength > 0.0f && cfg.rl_iterations > 0U) {
        std::vector<float> y_ch(npix);
        for (size_t i = 0; i < npix; ++i) {
            y_ch[i] = 0.2126f * rgb[i * 3] + 0.7152f * rgb[i * 3 + 1] + 0.0722f * rgb[i * 3 + 2];
        }
        std::vector<float> y_rl;
        float eff_damp = cfg.rl_damping * (1.0f + 0.35f * std::max(cfg.analog_gain - 1.0f, 0.0f));
        richardsonLucyDeconvLuma(y_ch, w, h, cfg.rl_iterations, cfg.rl_psf_sigma, eff_damp, &y_rl);
        float lim = std::clamp(cfg.sharpen_overshoot_limit, 0.01f, 0.08f);
        float strength = std::clamp(cfg.rl_strength, 0.0f, 1.0f);
        for (size_t i = 0; i < npix; ++i) {
            float hi_taper = 1.0f - smoothstep(0.88f, 0.99f, y_ch[i]);
            float delta = std::clamp((y_rl[i] - y_ch[i]) * strength * hi_taper, -lim, lim);
            rgb[i * 3 + 0] = std::clamp(rgb[i * 3 + 0] + delta, 0.0f, 1.0f);
            rgb[i * 3 + 1] = std::clamp(rgb[i * 3 + 1] + delta, 0.0f, 1.0f);
            rgb[i * 3 + 2] = std::clamp(rgb[i * 3 + 2] + delta, 0.0f, 1.0f);
        }
    }

    if (cfg.enable_sharpen && cfg.sharpen_amount > 0.0f) {
        std::vector<float> y_ch(npix);
        for (size_t i = 0; i < npix; ++i) {
            y_ch[i] = 0.2126f * rgb[i * 3] + 0.7152f * rgb[i * 3 + 1] + 0.0722f * rgb[i * 3 + 2];
        }
        std::vector<float> y_blur;
        boxBlurSeparable(y_ch, w, h, 1, &y_blur);
        float lim = std::clamp(cfg.sharpen_overshoot_limit, 0.01f, 0.08f);
        for (size_t i = 0; i < npix; ++i) {
            float diff = y_ch[i] - y_blur[i];
            float delta = std::clamp(diff * cfg.sharpen_amount, -lim, lim);
            rgb[i * 3 + 0] = std::clamp(rgb[i * 3 + 0] + delta, 0.0f, 1.0f);
            rgb[i * 3 + 1] = std::clamp(rgb[i * 3 + 1] + delta, 0.0f, 1.0f);
            rgb[i * 3 + 2] = std::clamp(rgb[i * 3 + 2] + delta, 0.0f, 1.0f);
        }
    }

    if (out_srgb) {
        out_srgb->width = w;
        out_srgb->height = h;
        out_srgb->rgb.resize(npix * 3);
        for (size_t i = 0; i < npix * 3; ++i) {
            out_srgb->rgb[i] =
                static_cast<uint8_t>(std::lround(std::clamp(rgb[i], 0.0f, 1.0f) * 255.0f));
        }
    }

    return Status::Ok();
}

Status LinearIspPipeline::process(const RawImage& raw, const SensorProfile& profile,
                                  const LinearIspConfig& cfg, RgbImageF32* out_linear,
                                  RgbImageU8* out_srgb) {
    if (!raw.valid()) {
        return Status::Error(ErrorCode::InvalidArgument, "invalid input RawImage");
    }
    uint32_t w = raw.width;
    uint32_t h = raw.height;
    size_t npix = static_cast<size_t>(w) * h;

    std::vector<float> plane(npix, 0.0f);
    std::vector<float> sat_mask(npix, 0.0f);
    float ev_scale = std::pow(2.0f, cfg.exposure_ev_offset);
    uint32_t full_w = raw.sensor_full_width >= w ? raw.sensor_full_width : w;
    uint32_t full_h = raw.sensor_full_height >= h ? raw.sensor_full_height : h;
    float inv_full_w = full_w > 1 ? 1.0f / static_cast<float>(full_w - 1U) : 0.0f;
    float inv_full_h = full_h > 1 ? 1.0f / static_cast<float>(full_h - 1U) : 0.0f;
    const LscTable& lsc = cfg.custom_lsc.valid() ? cfg.custom_lsc : profile.default_lsc;

    float sat_lo = std::clamp(cfg.highlight_sat_threshold, 0.70f, 0.94f);
    float sat_hi = std::min(sat_lo + 0.08f, 0.97f);
    float wl = std::max(raw.white_level, 1.0f);

    for (uint32_t y = 0; y < h; ++y) {
        uint32_t qy0 = y & ~1U;
        uint32_t qy1 = std::min(qy0 + 1U, h - 1U);
        float ny = static_cast<float>(raw.sensor_crop_y + y) * inv_full_h;
        for (uint32_t x = 0; x < w; ++x) {
            uint32_t qx0 = x & ~1U;
            uint32_t qx1 = std::min(qx0 + 1U, w - 1U);
            uint16_t max_quad = std::max({
                raw.pixels[static_cast<size_t>(qy0) * w + qx0],
                raw.pixels[static_cast<size_t>(qy0) * w + qx1],
                raw.pixels[static_cast<size_t>(qy1) * w + qx0],
                raw.pixels[static_cast<size_t>(qy1) * w + qx1],
            });
            size_t idx = static_cast<size_t>(y) * w + x;
            sat_mask[idx] = smoothstep(sat_lo, sat_hi, static_cast<float>(max_quad) / wl);

            uint8_t quad_ch = cfaChannelAt(raw.cfa, raw.is_quad_bayer ? (x >> 1U) : x,
                                           raw.is_quad_bayer ? (y >> 1U) : y);
            float bl = raw.black_level[quad_ch];
            float denom = std::max(raw.white_level - bl, 1.0f);
            float v = std::max(static_cast<float>(raw.pixels[idx]) - bl, 0.0f) / denom;
            if (cfg.enable_lsc && lsc.valid()) {
                float nx = static_cast<float>(raw.sensor_crop_x + x) * inv_full_w;
                v *= lsc.sample(nx, ny, quad_ch);
            }
            uint8_t color = cfaColorAt(raw.cfa, x, y, raw.is_quad_bayer);
            float wb = cfg.wb_gains[color];
            plane[idx] = std::min(v * wb * ev_scale, 3.0f);
        }
    }

    if (cfg.enable_dpc) {
        int32_t step = raw.is_quad_bayer ? 4 : 2;
        std::vector<float> cleaned = plane;
        for (uint32_t y = static_cast<uint32_t>(step); y + static_cast<uint32_t>(step) < h; ++y) {
            for (uint32_t x = static_cast<uint32_t>(step); x + static_cast<uint32_t>(step) < w;
                 ++x) {
                size_t idx = static_cast<size_t>(y) * w + x;
                float c = plane[idx];
                std::array<float, 4> n = {
                    plane[static_cast<size_t>(y) * w + (x - step)],
                    plane[static_cast<size_t>(y) * w + (x + step)],
                    plane[static_cast<size_t>(y - step) * w + x],
                    plane[static_cast<size_t>(y + step) * w + x],
                };
                float nmin = std::min({n[0], n[1], n[2], n[3]});
                float nmax = std::max({n[0], n[1], n[2], n[3]});
                float span = std::max(nmax - nmin, 0.08f);
                if (c > nmax + 1.5f * span || c < nmin - 1.5f * span) {
                    std::sort(n.begin(), n.end());
                    cleaned[idx] = 0.5f * (n[1] + n[2]);
                }
            }
        }
        plane.swap(cleaned);
    }

    RgbImageF32 camera_rgb;
    camera_rgb.width = w;
    camera_rgb.height = h;
    if (raw.is_quad_bayer) {
        demosaicQuadBayerSnrAdaptive(plane, w, h, raw.cfa, profile.noise_model, cfg,
                                     &camera_rgb.rgb);
    } else {
        demosaicBayerEdgeAware(plane, w, h, raw.cfa, &camera_rgb.rgb);
    }

    return finishLinearRgb(camera_rgb, sat_mask, profile, cfg, out_linear, out_srgb);
}

IqMetrics evaluateIqMetrics(const RgbImageU8& srgb) {
    IqMetrics m;
    if (!srgb.valid()) {
        return m;
    }
    uint32_t w = srgb.width;
    uint32_t h = srgb.height;
    size_t npix = static_cast<size_t>(w) * h;

    std::array<uint64_t, 256> hist{};
    std::vector<float> luma(npix, 0.0f);
    double sum_r = 0.0;
    double sum_g = 0.0;
    double sum_b = 0.0;
    uint64_t crushed = 0;
    uint64_t clipped = 0;
    double hi_chroma_sum = 0.0;
    uint64_t hi_chroma_cnt = 0;

    for (size_t i = 0; i < npix; ++i) {
        float r = static_cast<float>(srgb.rgb[i * 3 + 0]);
        float g = static_cast<float>(srgb.rgb[i * 3 + 1]);
        float b = static_cast<float>(srgb.rgb[i * 3 + 2]);
        sum_r += r;
        sum_g += g;
        sum_b += b;
        float y = 0.2126f * r + 0.7152f * g + 0.0722f * b;
        luma[i] = y;
        uint8_t bin = static_cast<uint8_t>(std::clamp(std::lround(y), 0L, 255L));
        hist[bin]++;
        if (bin < 10) crushed++;
        if (bin >= 253) clipped++;
        if (y >= 238.0f && std::min({r, g, b}) >= 200.0f) {
            float spread = std::max({r, g, b}) - std::min({r, g, b});
            hi_chroma_sum += static_cast<double>(spread);
            hi_chroma_cnt++;
        }
    }

    auto percentile = [&](double p) -> float {
        uint64_t target = static_cast<uint64_t>(p * static_cast<double>(npix));
        uint64_t acc = 0;
        for (size_t b = 0; b < 256; ++b) {
            acc += hist[b];
            if (acc >= target) {
                return static_cast<float>(b) * (100.0f / 255.0f);
            }
        }
        return 100.0f;
    };

    m.l_p5 = percentile(0.05);
    m.l_p50 = percentile(0.50);
    m.l_p95 = percentile(0.95);
    m.shadow_crush_pct = 100.0f * static_cast<float>(crushed) / static_cast<float>(npix);
    m.highlight_clip_pct = 100.0f * static_cast<float>(clipped) / static_cast<float>(npix);
    m.highlight_chroma_err =
        hi_chroma_cnt > 0 ? static_cast<float>(hi_chroma_sum / static_cast<double>(hi_chroma_cnt))
                          : 0.0f;
    m.mean_r = static_cast<float>(sum_r / static_cast<double>(npix));
    m.mean_g = static_cast<float>(sum_g / static_cast<double>(npix));
    m.mean_b = static_cast<float>(sum_b / static_cast<double>(npix));

    double grad_sum = 0.0;
    uint64_t grad_cnt = 0;
    double edge_grad_sum = 0.0;
    double edge_amp_sum = 0.0;
    double overshoot_sum = 0.0;
    uint64_t edge_cnt = 0;
    double shadow_hf = 0.0;
    double shadow_mf = 0.0;
    uint64_t shadow_cnt = 0;
    double noise_var_sum = 0.0;
    uint64_t flat_cnt = 0;

    for (uint32_t y = 2; y + 2 < h; ++y) {
        for (uint32_t x = 2; x + 2 < w; ++x) {
            size_t idx = static_cast<size_t>(y) * w + x;
            float c = luma[idx];
            float gx = luma[idx + 1] - luma[idx - 1];
            float gy = luma[idx + w] - luma[idx - w];
            float gmag = std::sqrt(gx * gx + gy * gy);
            grad_sum += gmag;
            grad_cnt++;

            if (gmag > 28.0f) {
                float local_min = std::min({luma[idx - 2], luma[idx + 2], luma[idx - 2 * w],
                                            luma[idx + 2 * w]});
                float local_max = std::max({luma[idx - 2], luma[idx + 2], luma[idx - 2 * w],
                                            luma[idx + 2 * w]});
                float step_amp = std::max(local_max - local_min, 15.0f);
                float over = std::max({0.0f, c - local_max, local_min - c});
                overshoot_sum += static_cast<double>(over / step_amp);
                edge_grad_sum += static_cast<double>(gmag);
                edge_amp_sum += static_cast<double>(step_amp);
                edge_cnt++;
            } else if (gmag < 4.0f && c > 20.0f && c < 230.0f) {
                float lap = std::abs(4.0f * c - luma[idx - 1] - luma[idx + 1] - luma[idx - w] -
                                     luma[idx + w]);
                noise_var_sum += static_cast<double>(lap * lap) / 20.0;
                flat_cnt++;
            }

            if (c < 75.0f) {
                float hf = std::abs(2.0f * c - luma[idx - 1] - luma[idx + 1]) +
                           std::abs(2.0f * c - luma[idx - w] - luma[idx + w]);
                float mf = std::abs(2.0f * c - luma[idx - 2] - luma[idx + 2]) +
                           std::abs(2.0f * c - luma[idx - 2 * w] - luma[idx + 2 * w]);
                shadow_hf += hf;
                shadow_mf += mf;
                shadow_cnt++;
            }
        }
    }

    m.edge_sharpness = grad_cnt > 0 ? static_cast<float>(grad_sum / static_cast<double>(grad_cnt)) : 0.0f;
    m.mtf50_proxy = (edge_cnt > 0 && edge_amp_sum > 1e-3)
                        ? std::clamp(static_cast<float>(0.22 * (edge_grad_sum / edge_amp_sum)),
                                     0.0f, 0.50f)
                        : 0.0f;
    m.ee_overshoot_pct =
        edge_cnt > 0 ? 100.0f * static_cast<float>(overshoot_sum / static_cast<double>(edge_cnt))
                     : 0.0f;
    m.hf_mf_shadow_ratio =
        shadow_cnt > 0 && shadow_mf > 1e-3 ? static_cast<float>(shadow_hf / shadow_mf) : 0.0f;
    if (flat_cnt > 0 && noise_var_sum > 1e-6) {
        double sigma = std::sqrt(noise_var_sum / static_cast<double>(flat_cnt));
        m.snr_db = static_cast<float>(20.0 * std::log10(255.0 / std::max(sigma, 0.1)));
    } else {
        m.snr_db = 48.0f;
    }

    return m;
}

Status convertDisplayP3ToSrgb(const RgbImageU8& p3_img, RgbImageU8* out_srgb) {
    if (!p3_img.valid() || !out_srgb) {
        return Status::Error(ErrorCode::InvalidArgument, "invalid Display P3 image");
    }
    static constexpr Matrix3x3 kP3ToSrgb = {{
        1.2249401f, -0.2249402f, 0.0000000f,
        -0.0420569f, 1.0420571f, 0.0000000f,
        -0.0196376f, -0.0786361f, 1.0982735f,
    }};
    auto srgbEotf = [](uint8_t v) -> float {
        float c = static_cast<float>(v) / 255.0f;
        if (c <= 0.04045f) {
            return c / 12.92f;
        }
        return std::pow((c + 0.055f) / 1.055f, 2.4f);
    };

    out_srgb->width = p3_img.width;
    out_srgb->height = p3_img.height;
    out_srgb->rgb.resize(p3_img.rgb.size());
    size_t npix = static_cast<size_t>(p3_img.width) * p3_img.height;
    for (size_t i = 0; i < npix; ++i) {
        Vec3f lin_p3 = {
            srgbEotf(p3_img.rgb[i * 3 + 0]),
            srgbEotf(p3_img.rgb[i * 3 + 1]),
            srgbEotf(p3_img.rgb[i * 3 + 2]),
        };
        Vec3f lin_srgb = kP3ToSrgb.mul(lin_p3);
        out_srgb->rgb[i * 3 + 0] =
            static_cast<uint8_t>(std::lround(srgbOetf(lin_srgb.x) * 255.0f));
        out_srgb->rgb[i * 3 + 1] =
            static_cast<uint8_t>(std::lround(srgbOetf(lin_srgb.y) * 255.0f));
        out_srgb->rgb[i * 3 + 2] =
            static_cast<uint8_t>(std::lround(srgbOetf(lin_srgb.z) * 255.0f));
    }
    return Status::Ok();
}

}
