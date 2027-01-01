/*
 * SPDX-FileCopyrightText: 2026 The LineageOS Project
 * SPDX-License-Identifier: Apache-2.0
 */

#include "mindone/cam/IspPipeline.h"
#include "mindone/cam/TileWorkerPool.h"

#if defined(__aarch64__)
#include <arm_neon.h>
#endif

#include <algorithm>
#include <array>
#include <cerrno>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <memory>
#include <sstream>

namespace mindone::cam {

namespace {

class FastFloatBuf {
  public:
    FastFloatBuf() = default;
    explicit FastFloatBuf(size_t n) { ensure(n); }

    void ensure(size_t n) {
        if (n > cap_) {
            data_.reset(new float[n]);
            cap_ = n;
        }
        size_ = n;
    }

    float* data() { return data_.get(); }
    const float* data() const { return data_.get(); }
    size_t size() const { return size_; }
    float& operator[](size_t i) { return data_[i]; }
    const float& operator[](size_t i) const { return data_[i]; }

    void swap(FastFloatBuf& other) noexcept {
        data_.swap(other.data_);
        std::swap(size_, other.size_);
        std::swap(cap_, other.cap_);
    }

  private:
    std::unique_ptr<float[]> data_;
    size_t size_ = 0;
    size_t cap_ = 0;
};

inline float finiteOr(float v, float fallback) {
    return std::isfinite(v) ? v : fallback;
}

inline float smoothstep(float edge0, float edge1, float x) {
    if (edge1 <= edge0) {
        return x >= edge1 ? 1.0f : 0.0f;
    }
    float t = std::clamp((x - edge0) / (edge1 - edge0), 0.0f, 1.0f);
    return t * t * (3.0f - 2.0f * t);
}

inline float srgbOetf(float lin) {
    float c = std::clamp(lin, 0.0f, 1.0f);
    if (c <= 0.0031308f) {
        return 12.92f * c;
    }
    return 1.055f * std::pow(c, 1.0f / 2.4f) - 0.055f;
}

inline float atClampedPtr(const float* img, uint32_t w, uint32_t h, int32_t x, int32_t y) {
    int32_t cx = std::clamp(x, 0, static_cast<int32_t>(w) - 1);
    int32_t cy = std::clamp(y, 0, static_cast<int32_t>(h) - 1);
    return img[static_cast<size_t>(cy) * w + static_cast<size_t>(cx)];
}

#if defined(__aarch64__)

inline float32x4_t neonClamp01(float32x4_t x) {
    return vminq_f32(vmaxq_f32(x, vdupq_n_f32(0.0f)), vdupq_n_f32(1.0f));
}

inline float32x4_t neonSanitizeFinite(float32x4_t x, float32x4_t fallback) {
    uint32x4_t finite = vcltq_u32(
        vandq_u32(vreinterpretq_u32_f32(x), vdupq_n_u32(0x7F800000U)),
        vdupq_n_u32(0x7F800000U));
    return vbslq_f32(finite, x, fallback);
}

inline float32x4_t neonSmoothstep(float32x4_t edge0, float32x4_t inv_span, float32x4_t x) {
    float32x4_t t = neonClamp01(vmulq_f32(vsubq_f32(x, edge0), inv_span));
    float32x4_t tt = vmulq_f32(t, t);
    return vmulq_f32(tt, vfmsq_f32(vdupq_n_f32(3.0f), vdupq_n_f32(2.0f), t));
}

inline float32x4_t neonSrgbOetf(float32x4_t lin) {
    float32x4_t c = neonClamp01(lin);
    float32x4_t lin_part = vmulq_f32(vdupq_n_f32(12.92f), c);
    float32x4_t safe_c = vmaxq_f32(c, vdupq_n_f32(0.0031308f));
    float32x4_t u = vsqrtq_f32(vsqrtq_f32(safe_c));
    float32x4_t p = vdupq_n_f32(-0.06061478f);
    p = vfmaq_f32(vdupq_n_f32(0.26088987f), p, u);
    p = vfmaq_f32(vdupq_n_f32(-0.52976633f), p, u);
    p = vfmaq_f32(vdupq_n_f32(1.17910564f), p, u);
    p = vfmaq_f32(vdupq_n_f32(0.15672608f), p, u);
    p = vfmaq_f32(vdupq_n_f32(-0.00635094f), p, u);
    float32x4_t pow_part =
        neonClamp01(vsubq_f32(vmulq_f32(vdupq_n_f32(1.055f), p), vdupq_n_f32(0.055f)));
    uint32x4_t mask = vcleq_f32(c, vdupq_n_f32(0.0031308f));
    return vbslq_f32(mask, lin_part, pow_part);
}

inline float32x4_t neonExpNeg(float32x4_t x) {
    float32x4_t xc = vmaxq_f32(vminq_f32(x, vdupq_n_f32(0.0f)), vdupq_n_f32(-80.0f));
    float32x4_t kf = vrndnq_f32(vmulq_f32(xc, vdupq_n_f32(1.4426950408889634f)));
    float32x4_t r = vfmsq_f32(xc, kf, vdupq_n_f32(0.6931471805599453f));
    float32x4_t p = vdupq_n_f32(0.00837191f);
    p = vfmaq_f32(vdupq_n_f32(0.04189468f), p, r);
    p = vfmaq_f32(vdupq_n_f32(0.16666456f), p, r);
    p = vfmaq_f32(vdupq_n_f32(0.49999086f), p, r);
    p = vfmaq_f32(vdupq_n_f32(1.00000003f), p, r);
    p = vfmaq_f32(vdupq_n_f32(1.00000005f), p, r);
    int32x4_t ki = vcvtq_s32_f32(kf);
    float32x4_t pow2n = vreinterpretq_f32_s32(vshlq_n_s32(vaddq_s32(ki, vdupq_n_s32(127)), 23));
    return vmulq_f32(p, pow2n);
}

inline float32x4_t neonDetailPow012(float32x4_t detail) {
    float32x4_t d = vminq_f32(vmaxq_f32(detail, vdupq_n_f32(0.70f)), vdupq_n_f32(1.40f));
    float32x4_t t = vsubq_f32(d, vdupq_n_f32(1.0f));
    float32x4_t p = vdupq_n_f32(-0.02177835f);
    p = vfmaq_f32(vdupq_n_f32(0.03524514f), p, t);
    p = vfmaq_f32(vdupq_n_f32(-0.05304566f), p, t);
    p = vfmaq_f32(vdupq_n_f32(0.11995035f), p, t);
    p = vfmaq_f32(vdupq_n_f32(1.00000231f), p, t);
    return p;
}

#endif

void demosaicBayerEdgeAwareScalar(const float* p_data, uint32_t w, uint32_t h, CfaPattern pat,
                                  float* out_rgb) {
    const size_t npix = static_cast<size_t>(w) * h;
    FastFloatBuf g_plane(npix);
    float* g_data = g_plane.data();

    for (uint32_t y = 0; y < h; ++y) {
        for (uint32_t x = 0; x < w; ++x) {
            uint8_t color = cfaColorAt(pat, x, y, false);
            size_t idx = static_cast<size_t>(y) * w + x;
            if (color == 1U) {
                g_data[idx] = p_data[idx];
            } else {
                int32_t ix = static_cast<int32_t>(x);
                int32_t iy = static_cast<int32_t>(y);
                float c = p_data[idx];
                float gl = atClampedPtr(p_data, w, h, ix - 1, iy);
                float gr = atClampedPtr(p_data, w, h, ix + 1, iy);
                float gu = atClampedPtr(p_data, w, h, ix, iy - 1);
                float gd = atClampedPtr(p_data, w, h, ix, iy + 1);
                float cl2 = atClampedPtr(p_data, w, h, ix - 2, iy);
                float cr2 = atClampedPtr(p_data, w, h, ix + 2, iy);
                float cu2 = atClampedPtr(p_data, w, h, ix, iy - 2);
                float cd2 = atClampedPtr(p_data, w, h, ix, iy + 2);

                float dh = std::abs(gl - gr) + std::abs(2.0f * c - cl2 - cr2);
                float dv = std::abs(gu - gd) + std::abs(2.0f * c - cu2 - cd2);
                float gh = std::max(-0.25f, 0.5f * (gl + gr) + 0.125f * (2.0f * c - cl2 - cr2));
                float gv = std::max(-0.25f, 0.5f * (gu + gd) + 0.125f * (2.0f * c - cu2 - cd2));
                float wh = 1.0f / (dh + 1e-4f);
                float wv = 1.0f / (dv + 1e-4f);
                g_data[idx] = (wh * gh + wv * gv) / (wh + wv);
            }
        }
    }

    for (uint32_t y = 0; y < h; ++y) {
        for (uint32_t x = 0; x < w; ++x) {
            uint8_t color = cfaColorAt(pat, x, y, false);
            int32_t ix = static_cast<int32_t>(x);
            int32_t iy = static_cast<int32_t>(y);
            size_t idx = static_cast<size_t>(y) * w + x;
            float g = g_data[idx];
            float r = g;
            float b = g;

            if (color == 0U || color == 2U) {
                float d = 0.25f * ((atClampedPtr(p_data, w, h, ix - 1, iy - 1) -
                                    atClampedPtr(g_data, w, h, ix - 1, iy - 1)) +
                                   (atClampedPtr(p_data, w, h, ix + 1, iy - 1) -
                                    atClampedPtr(g_data, w, h, ix + 1, iy - 1)) +
                                   (atClampedPtr(p_data, w, h, ix - 1, iy + 1) -
                                    atClampedPtr(g_data, w, h, ix - 1, iy + 1)) +
                                   (atClampedPtr(p_data, w, h, ix + 1, iy + 1) -
                                    atClampedPtr(g_data, w, h, ix + 1, iy + 1)));
                if (color == 0U) {
                    r = p_data[idx];
                    b = g + d;
                } else {
                    b = p_data[idx];
                    r = g + d;
                }
            } else {
                uint8_t left_c = cfaColorAt(pat, x > 0U ? x - 1U : x + 1U, y, false);
                float h_diff = 0.5f * ((atClampedPtr(p_data, w, h, ix - 1, iy) -
                                        atClampedPtr(g_data, w, h, ix - 1, iy)) +
                                       (atClampedPtr(p_data, w, h, ix + 1, iy) -
                                        atClampedPtr(g_data, w, h, ix + 1, iy)));
                float v_diff = 0.5f * ((atClampedPtr(p_data, w, h, ix, iy - 1) -
                                        atClampedPtr(g_data, w, h, ix, iy - 1)) +
                                       (atClampedPtr(p_data, w, h, ix, iy + 1) -
                                        atClampedPtr(g_data, w, h, ix, iy + 1)));
                if (left_c == 0U) {
                    r = g + h_diff;
                    b = g + v_diff;
                } else {
                    b = g + h_diff;
                    r = g + v_diff;
                }
            }

            out_rgb[idx * 3U + 0U] = r;
            out_rgb[idx * 3U + 1U] = g;
            out_rgb[idx * 3U + 2U] = b;
        }
    }
}

void demosaicBayerEdgeAwareFast(const float* p_data, uint32_t w, uint32_t h, CfaPattern pat,
                                TileWorkerPool& pool, bool use_neon, FastFloatBuf& g_plane,
                                FastFloatBuf& diff_plane, float* rgb_data) {
    if (!use_neon && pool.threadCount() <= 1U) {
        demosaicBayerEdgeAwareScalar(p_data, w, h, pat, rgb_data);
        return;
    }
    const size_t npix = static_cast<size_t>(w) * h;
    g_plane.ensure(npix);
    diff_plane.ensure(npix);
    float* g_data = g_plane.data();
    float* d_data = diff_plane.data();

    pool.parallelFor(0U, h, 32U, [&](uint32_t y0, uint32_t y1, uint32_t) {
        auto computeGreenBorderPixel = [&](uint32_t x, uint32_t y) {
            size_t idx = static_cast<size_t>(y) * w + x;
            uint8_t color = cfaColorAt(pat, x, y, false);
            if (color == 1U) {
                g_data[idx] = p_data[idx];
                d_data[idx] = 0.0f;
            } else {
                int32_t ix = static_cast<int32_t>(x);
                int32_t iy = static_cast<int32_t>(y);
                float c = p_data[idx];
                float gl = atClampedPtr(p_data, w, h, ix - 1, iy);
                float gr = atClampedPtr(p_data, w, h, ix + 1, iy);
                float gu = atClampedPtr(p_data, w, h, ix, iy - 1);
                float gd = atClampedPtr(p_data, w, h, ix, iy + 1);
                float cl2 = atClampedPtr(p_data, w, h, ix - 2, iy);
                float cr2 = atClampedPtr(p_data, w, h, ix + 2, iy);
                float cu2 = atClampedPtr(p_data, w, h, ix, iy - 2);
                float cd2 = atClampedPtr(p_data, w, h, ix, iy + 2);
                float dh = std::abs(gl - gr) + std::abs(2.0f * c - cl2 - cr2);
                float dv = std::abs(gu - gd) + std::abs(2.0f * c - cu2 - cd2);
                float gh = std::max(-0.25f, 0.5f * (gl + gr) + 0.125f * (2.0f * c - cl2 - cr2));
                float gv = std::max(-0.25f, 0.5f * (gu + gd) + 0.125f * (2.0f * c - cu2 - cd2));
                float wh = 1.0f / (dh + 1e-4f);
                float wv = 1.0f / (dv + 1e-4f);
                float g = (wh * gh + wv * gv) / (wh + wv);
                g_data[idx] = g;
                d_data[idx] = c - g;
            }
        };

        for (uint32_t y = y0; y < y1; ++y) {
            if (y < 2U || y + 2U >= h || w < 12U) {
                for (uint32_t x = 0; x < w; ++x) {
                    computeGreenBorderPixel(x, y);
                }
                continue;
            }
            computeGreenBorderPixel(0U, y);
            computeGreenBorderPixel(1U, y);

            const bool even_is_green = (cfaColorAt(pat, 0U, y, false) == 1U);
            const float* row0 = p_data + static_cast<size_t>(y) * w;
            const float* row_m1 = row0 - w;
            const float* row_p1 = row0 + w;
            const float* row_m2 = row0 - 2U * w;
            const float* row_p2 = row0 + 2U * w;
            float* g_row = g_data + static_cast<size_t>(y) * w;
            float* d_row = d_data + static_cast<size_t>(y) * w;
            uint32_t x = 2U;

#if defined(__aarch64__)
            if (use_neon) {
                const float32x4_t vzero = vdupq_n_f32(0.0f);
                const float32x4_t vmin_neg = vdupq_n_f32(-0.25f);
                const float32x4_t vhalf = vdupq_n_f32(0.5f);
                const float32x4_t v0125 = vdupq_n_f32(0.125f);
                const float32x4_t vtwo = vdupq_n_f32(2.0f);
                const float32x4_t veps = vdupq_n_f32(1e-4f);
                const float32x4_t vone = vdupq_n_f32(1.0f);
                for (; x + 8U <= w - 2U; x += 8U) {
                    float32x4x2_t cur = vld2q_f32(row0 + x);
                    float32x4x2_t m2_h = vld2q_f32(row0 + x - 2U);
                    float32x4x2_t p2_h = vld2q_f32(row0 + x + 2U);
                    float32x4x2_t vm1 = vld2q_f32(row_m1 + x);
                    float32x4x2_t vp1 = vld2q_f32(row_p1 + x);
                    float32x4x2_t vm2 = vld2q_f32(row_m2 + x);
                    float32x4x2_t vp2 = vld2q_f32(row_p2 + x);

                    float32x4_t c;
                    float32x4_t gl;
                    float32x4_t gr;
                    float32x4_t cl2;
                    float32x4_t cr2;
                    float32x4_t gu;
                    float32x4_t gd;
                    float32x4_t cu2;
                    float32x4_t cd2;
                    if (even_is_green) {
                        c = cur.val[1];
                        gl = cur.val[0];
                        gr = p2_h.val[0];
                        cl2 = m2_h.val[1];
                        cr2 = p2_h.val[1];
                        gu = vm1.val[1];
                        gd = vp1.val[1];
                        cu2 = vm2.val[1];
                        cd2 = vp2.val[1];
                    } else {
                        c = cur.val[0];
                        gl = m2_h.val[1];
                        gr = cur.val[1];
                        cl2 = m2_h.val[0];
                        cr2 = p2_h.val[0];
                        gu = vm1.val[0];
                        gd = vp1.val[0];
                        cu2 = vm2.val[0];
                        cd2 = vp2.val[0];
                    }
                    float32x4_t two_c = vmulq_f32(vtwo, c);
                    float32x4_t lap_h = vsubq_f32(two_c, vaddq_f32(cl2, cr2));
                    float32x4_t lap_v = vsubq_f32(two_c, vaddq_f32(cu2, cd2));
                    float32x4_t dh = vaddq_f32(vabdq_f32(gl, gr), vabsq_f32(lap_h));
                    float32x4_t dv = vaddq_f32(vabdq_f32(gu, gd), vabsq_f32(lap_v));
                    float32x4_t gh = vmaxq_f32(
                        vmin_neg, vfmaq_f32(vmulq_f32(vhalf, vaddq_f32(gl, gr)), v0125, lap_h));
                    float32x4_t gv = vmaxq_f32(
                        vmin_neg, vfmaq_f32(vmulq_f32(vhalf, vaddq_f32(gu, gd)), v0125, lap_v));
                    float32x4_t wh = vdivq_f32(vone, vaddq_f32(dh, veps));
                    float32x4_t wv = vdivq_f32(vone, vaddq_f32(dv, veps));
                    float32x4_t g_interp =
                        vdivq_f32(vfmaq_f32(vmulq_f32(wh, gh), wv, gv), vaddq_f32(wh, wv));
                    float32x4_t d_chroma = vsubq_f32(c, g_interp);

                    float32x4x2_t g_out;
                    float32x4x2_t d_out;
                    if (even_is_green) {
                        g_out.val[0] = cur.val[0];
                        g_out.val[1] = g_interp;
                        d_out.val[0] = vzero;
                        d_out.val[1] = d_chroma;
                    } else {
                        g_out.val[0] = g_interp;
                        g_out.val[1] = cur.val[1];
                        d_out.val[0] = d_chroma;
                        d_out.val[1] = vzero;
                    }
                    vst2q_f32(g_row + x, g_out);
                    vst2q_f32(d_row + x, d_out);
                }
            }
#endif
            for (; x < w - 2U; ++x) {
                bool is_g = ((x & 1U) == 0U) ? even_is_green : !even_is_green;
                if (is_g) {
                    g_row[x] = row0[x];
                    d_row[x] = 0.0f;
                } else {
                    float c = row0[x];
                    float gl = row0[x - 1U];
                    float gr = row0[x + 1U];
                    float gu = row_m1[x];
                    float gd = row_p1[x];
                    float cl2 = row0[x - 2U];
                    float cr2 = row0[x + 2U];
                    float cu2 = row_m2[x];
                    float cd2 = row_p2[x];
                    float dh = std::abs(gl - gr) + std::abs(2.0f * c - cl2 - cr2);
                    float dv = std::abs(gu - gd) + std::abs(2.0f * c - cu2 - cd2);
                    float gh = std::max(-0.25f, 0.5f * (gl + gr) + 0.125f * (2.0f * c - cl2 - cr2));
                    float gv = std::max(-0.25f, 0.5f * (gu + gd) + 0.125f * (2.0f * c - cu2 - cd2));
                    float wh = 1.0f / (dh + 1e-4f);
                    float wv = 1.0f / (dv + 1e-4f);
                    float g = (wh * gh + wv * gv) / (wh + wv);
                    g_row[x] = g;
                    d_row[x] = c - g;
                }
            }
            computeGreenBorderPixel(w - 2U, y);
            computeGreenBorderPixel(w - 1U, y);
        }
    });

    pool.parallelFor(0U, h, 32U, [&](uint32_t y0, uint32_t y1, uint32_t) {
        auto computeRgbBorderPixel = [&](uint32_t x, uint32_t y) {
            size_t idx = static_cast<size_t>(y) * w + x;
            uint8_t color = cfaColorAt(pat, x, y, false);
            int32_t ix = static_cast<int32_t>(x);
            int32_t iy = static_cast<int32_t>(y);
            float g = g_data[idx];
            float r = g;
            float b = g;
            if (color == 0U || color == 2U) {
                float diag = 0.25f * (atClampedPtr(d_data, w, h, ix - 1, iy - 1) +
                                      atClampedPtr(d_data, w, h, ix + 1, iy - 1) +
                                      atClampedPtr(d_data, w, h, ix - 1, iy + 1) +
                                      atClampedPtr(d_data, w, h, ix + 1, iy + 1));
                if (color == 0U) {
                    r = p_data[idx];
                    b = g + diag;
                } else {
                    b = p_data[idx];
                    r = g + diag;
                }
            } else {
                uint8_t left_c = cfaColorAt(pat, x > 0U ? x - 1U : x + 1U, y, false);
                float h_diff = 0.5f * (atClampedPtr(d_data, w, h, ix - 1, iy) +
                                       atClampedPtr(d_data, w, h, ix + 1, iy));
                float v_diff = 0.5f * (atClampedPtr(d_data, w, h, ix, iy - 1) +
                                       atClampedPtr(d_data, w, h, ix, iy + 1));
                if (left_c == 0U) {
                    r = g + h_diff;
                    b = g + v_diff;
                } else {
                    b = g + h_diff;
                    r = g + v_diff;
                }
            }
            rgb_data[idx * 3U + 0U] = r;
            rgb_data[idx * 3U + 1U] = g;
            rgb_data[idx * 3U + 2U] = b;
        };

        for (uint32_t y = y0; y < y1; ++y) {
            if (y < 1U || y + 1U >= h || w < 12U) {
                for (uint32_t x = 0; x < w; ++x) {
                    computeRgbBorderPixel(x, y);
                }
                continue;
            }
            computeRgbBorderPixel(0U, y);
            computeRgbBorderPixel(1U, y);

            const uint8_t c_even = cfaColorAt(pat, 0U, y, false);
            const uint8_t c_odd = cfaColorAt(pat, 1U, y, false);
            [[maybe_unused]] const bool even_is_chroma = (c_even != 1U);
            const bool row_has_blue = (c_even == 2U || c_odd == 2U);

            const float* p_row = p_data + static_cast<size_t>(y) * w;
            const float* g_row = g_data + static_cast<size_t>(y) * w;
            const float* d_row = d_data + static_cast<size_t>(y) * w;
            const float* d_m1 = d_row - w;
            const float* d_p1 = d_row + w;
            float* out_row = rgb_data + static_cast<size_t>(y) * w * 3U;
            uint32_t x = 2U;

#if defined(__aarch64__)
            if (use_neon) {
                const float32x4_t v025 = vdupq_n_f32(0.25f);
                const float32x4_t v050 = vdupq_n_f32(0.5f);
                for (; x + 8U <= w - 2U; x += 8U) {
                    float32x4x2_t p_cur = vld2q_f32(p_row + x);
                    float32x4x2_t g_cur = vld2q_f32(g_row + x);
                    float32x4x2_t d0 = vld2q_f32(d_row + x);
                    float32x4x2_t dm1 = vld2q_f32(d_m1 + x);
                    float32x4x2_t dp1 = vld2q_f32(d_p1 + x);

                    float32x4_t r_even;
                    float32x4_t g_even = g_cur.val[0];
                    float32x4_t b_even;
                    float32x4_t r_odd;
                    float32x4_t g_odd = g_cur.val[1];
                    float32x4_t b_odd;

                    if (even_is_chroma) {
                        float32x4x2_t dm1_m2 = vld2q_f32(d_m1 + x - 2U);
                        float32x4x2_t dp1_m2 = vld2q_f32(d_p1 + x - 2U);
                        float32x4x2_t d0_p2 = vld2q_f32(d_row + x + 2U);

                        float32x4_t diag = vaddq_f32(vaddq_f32(dm1_m2.val[1], dm1.val[1]),
                                                     vaddq_f32(dp1_m2.val[1], dp1.val[1]));
                        float32x4_t ch_same_even = p_cur.val[0];
                        float32x4_t ch_opp_even = vfmaq_f32(g_even, v025, diag);

                        float32x4_t ch_same_odd =
                            vfmaq_f32(g_odd, v050, vaddq_f32(d0.val[0], d0_p2.val[0]));
                        float32x4_t ch_opp_odd =
                            vfmaq_f32(g_odd, v050, vaddq_f32(dm1.val[1], dp1.val[1]));

                        if (!row_has_blue) {
                            r_even = ch_same_even;
                            b_even = ch_opp_even;
                            r_odd = ch_same_odd;
                            b_odd = ch_opp_odd;
                        } else {
                            b_even = ch_same_even;
                            r_even = ch_opp_even;
                            b_odd = ch_same_odd;
                            r_odd = ch_opp_odd;
                        }
                    } else {
                        float32x4x2_t d0_m2 = vld2q_f32(d_row + x - 2U);
                        float32x4x2_t dm1_p2 = vld2q_f32(d_m1 + x + 2U);
                        float32x4x2_t dp1_p2 = vld2q_f32(d_p1 + x + 2U);

                        float32x4_t ch_same_even =
                            vfmaq_f32(g_even, v050, vaddq_f32(d0_m2.val[1], d0.val[1]));
                        float32x4_t ch_opp_even =
                            vfmaq_f32(g_even, v050, vaddq_f32(dm1.val[0], dp1.val[0]));

                        float32x4_t diag = vaddq_f32(vaddq_f32(dm1.val[0], dm1_p2.val[0]),
                                                     vaddq_f32(dp1.val[0], dp1_p2.val[0]));
                        float32x4_t ch_same_odd = p_cur.val[1];
                        float32x4_t ch_opp_odd = vfmaq_f32(g_odd, v025, diag);

                        if (!row_has_blue) {
                            r_even = ch_same_even;
                            b_even = ch_opp_even;
                            r_odd = ch_same_odd;
                            b_odd = ch_opp_odd;
                        } else {
                            b_even = ch_same_even;
                            r_even = ch_opp_even;
                            b_odd = ch_same_odd;
                            r_odd = ch_opp_odd;
                        }
                    }

                    float32x4x3_t out0;
                    out0.val[0] = vzip1q_f32(r_even, r_odd);
                    out0.val[1] = vzip1q_f32(g_even, g_odd);
                    out0.val[2] = vzip1q_f32(b_even, b_odd);
                    vst3q_f32(out_row + x * 3U, out0);

                    float32x4x3_t out1;
                    out1.val[0] = vzip2q_f32(r_even, r_odd);
                    out1.val[1] = vzip2q_f32(g_even, g_odd);
                    out1.val[2] = vzip2q_f32(b_even, b_odd);
                    vst3q_f32(out_row + (x + 4U) * 3U, out1);
                }
            }
#endif
            for (; x < w - 2U; ++x) {
                uint8_t color = ((x & 1U) == 0U) ? c_even : c_odd;
                float g = g_row[x];
                float r = g;
                float b = g;
                if (color == 0U || color == 2U) {
                    float diag =
                        0.25f * (d_m1[x - 1U] + d_m1[x + 1U] + d_p1[x - 1U] + d_p1[x + 1U]);
                    if (color == 0U) {
                        r = p_row[x];
                        b = g + diag;
                    } else {
                        b = p_row[x];
                        r = g + diag;
                    }
                } else {
                    float h_diff = 0.5f * (d_row[x - 1U] + d_row[x + 1U]);
                    float v_diff = 0.5f * (d_m1[x] + d_p1[x]);
                    if (!row_has_blue) {
                        r = g + h_diff;
                        b = g + v_diff;
                    } else {
                        b = g + h_diff;
                        r = g + v_diff;
                    }
                }
                out_row[x * 3U + 0U] = r;
                out_row[x * 3U + 1U] = g;
                out_row[x * 3U + 2U] = b;
            }
            computeRgbBorderPixel(w - 2U, y);
            computeRgbBorderPixel(w - 1U, y);
        }
    });
}

void demosaicQuadBayerSnrAdaptive(const float* plane, uint32_t w, uint32_t h, CfaPattern pat,
                                  const NoiseModel& noise, const LinearIspConfig& cfg,
                                  TileWorkerPool& pool, bool use_neon, FastFloatBuf& scratch_a,
                                  FastFloatBuf& scratch_b, float* out_rgb) {
    uint32_t hw = w / 2U;
    uint32_t hh = h / 2U;
    FastFloatBuf binned(static_cast<size_t>(hw) * hh);
    pool.parallelFor(0U, hh, 32U, [&](uint32_t by0, uint32_t by1, uint32_t) {
        for (uint32_t by = by0; by < by1; ++by) {
            uint32_t y = by * 2U;
            const float* r0 = plane + static_cast<size_t>(y) * w;
            const float* r1 = r0 + w;
            float* dst = binned.data() + static_cast<size_t>(by) * hw;
            for (uint32_t bx = 0; bx < hw; ++bx) {
                uint32_t x = bx * 2U;
                dst[bx] = 0.25f * (r0[x] + r0[x + 1U] + r1[x] + r1[x + 1U]);
            }
        }
    });

    FastFloatBuf binned_rgb(static_cast<size_t>(hw) * hh * 3U);
    demosaicBayerEdgeAwareFast(binned.data(), hw, hh, pat, pool, use_neon, scratch_a, scratch_b,
                               binned_rgb.data());

    const float g_clamped = std::max(cfg.analog_gain, 1.0f);
    const float temp_scale =
        std::exp(noise.temp_dark_current_k * std::max(cfg.sensor_temp_c - 25.0f, 0.0f));
    const float read_var = 4.0f * noise.read_noise_var_base * g_clamped * g_clamped * temp_scale;
    const float shot_k = 4.0f * noise.shot_noise_slope * g_clamped;
    const float damp_hi = std::max(cfg.quad_gain_damp_high, cfg.quad_gain_damp_low + 1e-4f);
    const float gain_damp = 1.0f - smoothstep(cfg.quad_gain_damp_low, damp_hi, g_clamped);

    FastFloatBuf remosaiced(static_cast<size_t>(w) * h);
    pool.parallelFor(0U, h, 32U, [&](uint32_t y0, uint32_t y1, uint32_t) {
        for (uint32_t y = y0; y < y1; ++y) {
            uint32_t by = std::min(y / 2U, hh - 1U);
            for (uint32_t x = 0; x < w; ++x) {
                uint8_t quad_color = cfaColorAt(pat, x, y, true);
                uint8_t bayer_color = cfaColorAt(pat, x, y, false);
                size_t idx = static_cast<size_t>(y) * w + x;
                uint32_t bx = std::min(x / 2U, hw - 1U);
                size_t bidx = (static_cast<size_t>(by) * hw + bx) * 3U;
                float bin_same = binned_rgb[bidx + quad_color];
                float sigma_px = std::sqrt(std::max(read_var + shot_k * std::max(bin_same, 0.0f), 1e-9f));
                float hf = plane[idx] - bin_same;
                float shrink = smoothstep(0.75f * sigma_px, 2.25f * sigma_px, std::abs(hf));
                float hf_clean = hf * shrink;
                float base_val = (quad_color == bayer_color) ? bin_same : binned_rgb[bidx + bayer_color];
                remosaiced[idx] = std::clamp(base_val + hf_clean, -0.25f, 3.0f);
            }
        }
    });

    FastFloatBuf full_rgb(static_cast<size_t>(w) * h * 3U);
    demosaicBayerEdgeAwareFast(remosaiced.data(), w, h, pat, pool, use_neon, scratch_a, scratch_b,
                               full_rgb.data());

    pool.parallelFor(0U, h, 32U, [&](uint32_t ry0, uint32_t ry1, uint32_t) {
        for (uint32_t y = ry0; y < ry1; ++y) {
            float fy = (static_cast<float>(y) + 0.5f) * 0.5f - 0.5f;
            uint32_t y0 =
                static_cast<uint32_t>(std::clamp(std::floor(fy), 0.0f, static_cast<float>(hh - 1)));
            uint32_t y1 = std::min(y0 + 1U, hh - 1U);
            float ty = std::clamp(fy - static_cast<float>(y0), 0.0f, 1.0f);
            for (uint32_t x = 0; x < w; ++x) {
                float fx = (static_cast<float>(x) + 0.5f) * 0.5f - 0.5f;
                uint32_t x0 = static_cast<uint32_t>(
                    std::clamp(std::floor(fx), 0.0f, static_cast<float>(hw - 1)));
                uint32_t x1 = std::min(x0 + 1U, hw - 1U);
                float tx = std::clamp(fx - static_cast<float>(x0), 0.0f, 1.0f);

                size_t idx = (static_cast<size_t>(y) * w + x) * 3U;
                size_t i00 = (static_cast<size_t>(y0) * hw + x0) * 3U;
                size_t i10 = (static_cast<size_t>(y0) * hw + x1) * 3U;
                size_t i01 = (static_cast<size_t>(y1) * hw + x0) * 3U;
                size_t i11 = (static_cast<size_t>(y1) * hw + x1) * 3U;
                float b_interp[3];
                for (int c = 0; c < 3; ++c) {
                    b_interp[c] =
                        (binned_rgb[i00 + c] * (1.0f - tx) + binned_rgb[i10 + c] * tx) *
                            (1.0f - ty) +
                        (binned_rgb[i01 + c] * (1.0f - tx) + binned_rgb[i11 + c] * tx) * ty;
                }
                float bin_luma = 0.2126f * b_interp[0] + 0.7152f * b_interp[1] + 0.0722f * b_interp[2];
                float var = std::max(read_var + shot_k * std::max(bin_luma, 0.0f), 1e-9f);
                float sigma = std::sqrt(var);
                float snr_loc = bin_luma / std::max(sigma, 1e-6f);
                float alpha = smoothstep(cfg.quad_snr_low, cfg.quad_snr_high, snr_loc) * gain_damp;

                for (int c = 0; c < 3; ++c) {
                    out_rgb[idx + c] = b_interp[c] * (1.0f - alpha) + full_rgb[idx + c] * alpha;
                }
            }
        }
    });
}

void boxBlurSeparable(const float* s_data, uint32_t w, uint32_t h, int32_t radius,
                      TileWorkerPool& pool, bool use_neon, FastFloatBuf& tmp_buf,
                      FastFloatBuf& dst_buf) {
    const size_t npix = static_cast<size_t>(w) * h;
    tmp_buf.ensure(npix);
    dst_buf.ensure(npix);
    const float inv = 1.0f / static_cast<float>(2 * radius + 1);
    float* t_data = tmp_buf.data();
    float* d_data = dst_buf.data();
    const int32_t iw = static_cast<int32_t>(w);
    const int32_t ih = static_cast<int32_t>(h);

    pool.parallelFor(0U, h, 32U, [&](uint32_t y0, uint32_t y1, uint32_t) {
        for (uint32_t y = y0; y < y1; ++y) {
            const float* srow = s_data + static_cast<size_t>(y) * w;
            float* trow = t_data + static_cast<size_t>(y) * w;
            float acc = 0.0f;
            for (int32_t k = -radius; k <= radius; ++k) {
                acc += srow[std::clamp(k, 0, iw - 1)];
            }
            trow[0] = acc * inv;
            uint32_t x = 1U;
            uint32_t left_end = std::min(w, static_cast<uint32_t>(radius + 1));
            for (; x < left_end; ++x) {
                int32_t add_x = std::min(static_cast<int32_t>(x) + radius, iw - 1);
                int32_t sub_x = std::max(static_cast<int32_t>(x) - radius - 1, 0);
                acc += srow[add_x] - srow[sub_x];
                trow[x] = acc * inv;
            }
            uint32_t mid_end = (w > static_cast<uint32_t>(radius))
                                   ? (w - static_cast<uint32_t>(radius))
                                   : left_end;
            for (; x < mid_end; ++x) {
                acc += srow[x + static_cast<uint32_t>(radius)] -
                       srow[x - static_cast<uint32_t>(radius) - 1U];
                trow[x] = acc * inv;
            }
            for (; x < w; ++x) {
                int32_t add_x = std::min(static_cast<int32_t>(x) + radius, iw - 1);
                int32_t sub_x = std::max(static_cast<int32_t>(x) - radius - 1, 0);
                acc += srow[add_x] - srow[sub_x];
                trow[x] = acc * inv;
            }
        }
    });

    if (!use_neon && pool.threadCount() <= 1U) {
        for (uint32_t x = 0; x < w; ++x) {
            float acc = 0.0f;
            for (int32_t k = -radius; k <= radius; ++k) {
                int32_t cy = std::clamp(k, 0, ih - 1);
                acc += t_data[static_cast<size_t>(cy) * w + x];
            }
            d_data[x] = acc * inv;
            for (uint32_t y = 1U; y < h; ++y) {
                int32_t add_y = std::min(static_cast<int32_t>(y) + radius, ih - 1);
                int32_t sub_y = std::max(static_cast<int32_t>(y) - radius - 1, 0);
                acc += t_data[static_cast<size_t>(add_y) * w + x] -
                       t_data[static_cast<size_t>(sub_y) * w + x];
                d_data[static_cast<size_t>(y) * w + x] = acc * inv;
            }
        }
        return;
    }

    constexpr uint32_t kBlock = 128U;
    const uint32_t num_blocks = (w + kBlock - 1U) / kBlock;
    pool.parallelFor(0U, num_blocks, 1U, [&](uint32_t b0, uint32_t b1, uint32_t) {
        alignas(16) float acc_buf[kBlock];
        for (uint32_t bi = b0; bi < b1; ++bi) {
            const uint32_t bx = bi * kBlock;
            const uint32_t bw = std::min(kBlock, w - bx);
            std::memset(acc_buf, 0, bw * sizeof(float));
            for (int32_t k = -radius; k <= radius; ++k) {
                int32_t cy = std::clamp(k, 0, ih - 1);
                const float* row = t_data + static_cast<size_t>(cy) * w + bx;
                uint32_t j = 0;
#if defined(__aarch64__)
                if (use_neon) {
                    for (; j + 4U <= bw; j += 4U) {
                        vst1q_f32(acc_buf + j,
                                  vaddq_f32(vld1q_f32(acc_buf + j), vld1q_f32(row + j)));
                    }
                }
#endif
                for (; j < bw; ++j) {
                    acc_buf[j] += row[j];
                }
            }
            float* d0 = d_data + bx;
            {
                uint32_t j = 0;
#if defined(__aarch64__)
                if (use_neon) {
                    float32x4_t vinv = vdupq_n_f32(inv);
                    for (; j + 4U <= bw; j += 4U) {
                        vst1q_f32(d0 + j, vmulq_f32(vld1q_f32(acc_buf + j), vinv));
                    }
                }
#endif
                for (; j < bw; ++j) {
                    d0[j] = acc_buf[j] * inv;
                }
            }
            for (uint32_t y = 1U; y < h; ++y) {
                int32_t add_y = std::min(static_cast<int32_t>(y) + radius, ih - 1);
                int32_t sub_y = std::max(static_cast<int32_t>(y) - radius - 1, 0);
                const float* add_row = t_data + static_cast<size_t>(add_y) * w + bx;
                const float* sub_row = t_data + static_cast<size_t>(sub_y) * w + bx;
                float* drow = d_data + static_cast<size_t>(y) * w + bx;
                uint32_t j = 0;
#if defined(__aarch64__)
                if (use_neon) {
                    float32x4_t vinv = vdupq_n_f32(inv);
                    for (; j + 4U <= bw; j += 4U) {
                        float32x4_t a = vld1q_f32(acc_buf + j);
                        float32x4_t diff =
                            vsubq_f32(vld1q_f32(add_row + j), vld1q_f32(sub_row + j));
                        a = vaddq_f32(a, diff);
                        vst1q_f32(acc_buf + j, a);
                        vst1q_f32(drow + j, vmulq_f32(a, vinv));
                    }
                }
#endif
                for (; j < bw; ++j) {
                    acc_buf[j] += add_row[j] - sub_row[j];
                    drow[j] = acc_buf[j] * inv;
                }
            }
        }
    });
}

void gaussianBlurSeparable(const float* s_data, uint32_t w, uint32_t h, float sigma,
                           TileWorkerPool& pool, [[maybe_unused]] bool use_neon,
                           FastFloatBuf& tmp_buf, FastFloatBuf& dst_buf) {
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

    const size_t npix = static_cast<size_t>(w) * h;
    tmp_buf.ensure(npix);
    dst_buf.ensure(npix);
    float* t_data = tmp_buf.data();
    float* d_data = dst_buf.data();
    const int32_t iw = static_cast<int32_t>(w);
    const int32_t ih = static_cast<int32_t>(h);
    const uint32_t ur = static_cast<uint32_t>(radius);

    pool.parallelFor(0U, h, 32U, [&](uint32_t y0, uint32_t y1, uint32_t) {
        for (uint32_t y = y0; y < y1; ++y) {
            const float* srow = s_data + static_cast<size_t>(y) * w;
            float* trow = t_data + static_cast<size_t>(y) * w;
            uint32_t left_end = std::min(w, ur);
            for (uint32_t x = 0; x < left_end; ++x) {
                float acc = 0.0f;
                for (int32_t d = -radius; d <= radius; ++d) {
                    int32_t cx = std::clamp(static_cast<int32_t>(x) + d, 0, iw - 1);
                    acc += srow[cx] * k[static_cast<size_t>(d + radius)];
                }
                trow[x] = acc;
            }
            uint32_t x = left_end;
            uint32_t right_start = w > ur ? w - ur : left_end;
#if defined(__aarch64__)
            if (use_neon && radius == 2 && right_start > x + 4U) {
                float32x4_t vk0 = vdupq_n_f32(k[2]);
                float32x4_t vk1 = vdupq_n_f32(k[1]);
                float32x4_t vk2 = vdupq_n_f32(k[0]);
                for (; x + 4U <= right_start; x += 4U) {
                    float32x4_t acc = vmulq_f32(vk0, vld1q_f32(srow + x));
                    acc = vfmaq_f32(acc, vk1,
                                    vaddq_f32(vld1q_f32(srow + x - 1U), vld1q_f32(srow + x + 1U)));
                    acc = vfmaq_f32(acc, vk2,
                                    vaddq_f32(vld1q_f32(srow + x - 2U), vld1q_f32(srow + x + 2U)));
                    vst1q_f32(trow + x, acc);
                }
            } else if (use_neon && right_start > x + 4U) {
                for (; x + 4U <= right_start; x += 4U) {
                    float32x4_t acc = vmulq_f32(vdupq_n_f32(k[ur]), vld1q_f32(srow + x));
                    for (int32_t d = 1; d <= radius; ++d) {
                        float32x4_t kd = vdupq_n_f32(k[static_cast<size_t>(radius - d)]);
                        acc = vfmaq_f32(
                            acc, kd,
                            vaddq_f32(vld1q_f32(srow + x - d), vld1q_f32(srow + x + d)));
                    }
                    vst1q_f32(trow + x, acc);
                }
            }
#endif
            for (; x < right_start; ++x) {
                float acc = srow[x] * k[ur];
                for (int32_t d = 1; d <= radius; ++d) {
                    acc += (srow[x - static_cast<uint32_t>(d)] +
                            srow[x + static_cast<uint32_t>(d)]) *
                           k[static_cast<size_t>(radius - d)];
                }
                trow[x] = acc;
            }
            for (; x < w; ++x) {
                float acc = 0.0f;
                for (int32_t d = -radius; d <= radius; ++d) {
                    int32_t cx = std::clamp(static_cast<int32_t>(x) + d, 0, iw - 1);
                    acc += srow[cx] * k[static_cast<size_t>(d + radius)];
                }
                trow[x] = acc;
            }
        }
    });

    pool.parallelFor(0U, h, 32U, [&](uint32_t y0, uint32_t y1, uint32_t) {
        std::vector<const float*> rows(static_cast<size_t>(2 * radius + 1));
        for (uint32_t y = y0; y < y1; ++y) {
            for (int32_t d = -radius; d <= radius; ++d) {
                int32_t cy = std::clamp(static_cast<int32_t>(y) + d, 0, ih - 1);
                rows[static_cast<size_t>(d + radius)] = t_data + static_cast<size_t>(cy) * w;
            }
            float* drow = d_data + static_cast<size_t>(y) * w;
            uint32_t x = 0;
#if defined(__aarch64__)
            if (use_neon && radius == 2) {
                const float* rm2 = rows[0];
                const float* rm1 = rows[1];
                const float* r0 = rows[2];
                const float* rp1 = rows[3];
                const float* rp2 = rows[4];
                float32x4_t vk0 = vdupq_n_f32(k[2]);
                float32x4_t vk1 = vdupq_n_f32(k[1]);
                float32x4_t vk2 = vdupq_n_f32(k[0]);
                for (; x + 4U <= w; x += 4U) {
                    float32x4_t acc = vmulq_f32(vk0, vld1q_f32(r0 + x));
                    acc = vfmaq_f32(acc, vk1, vaddq_f32(vld1q_f32(rm1 + x), vld1q_f32(rp1 + x)));
                    acc = vfmaq_f32(acc, vk2, vaddq_f32(vld1q_f32(rm2 + x), vld1q_f32(rp2 + x)));
                    vst1q_f32(drow + x, acc);
                }
            } else if (use_neon) {
                for (; x + 4U <= w; x += 4U) {
                    float32x4_t acc = vmulq_f32(vdupq_n_f32(k[ur]), vld1q_f32(rows[ur] + x));
                    for (int32_t d = 1; d <= radius; ++d) {
                        float32x4_t kd = vdupq_n_f32(k[static_cast<size_t>(radius - d)]);
                        acc = vfmaq_f32(acc, kd,
                                        vaddq_f32(vld1q_f32(rows[static_cast<size_t>(radius - d)] + x),
                                                  vld1q_f32(rows[static_cast<size_t>(radius + d)] + x)));
                    }
                    vst1q_f32(drow + x, acc);
                }
            }
#endif
            for (; x < w; ++x) {
                float acc = rows[ur][x] * k[ur];
                for (int32_t d = 1; d <= radius; ++d) {
                    acc += (rows[static_cast<size_t>(radius - d)][x] +
                            rows[static_cast<size_t>(radius + d)][x]) *
                           k[static_cast<size_t>(radius - d)];
                }
                drow[x] = acc;
            }
        }
    });
}

void richardsonLucyDeconvLuma(const float* in_ptr, uint32_t w, uint32_t h, uint32_t iterations,
                              float psf_sigma, float damping, TileWorkerPool& pool, bool use_neon,
                              FastFloatBuf& tmp_buf, FastFloatBuf& blurred, FastFloatBuf& ratio,
                              FastFloatBuf& corr, FastFloatBuf& y_out) {
    const size_t npix = static_cast<size_t>(w) * h;
    y_out.ensure(npix);
    blurred.ensure(npix);
    ratio.ensure(npix);
    corr.ensure(npix);

    float* out_ptr = y_out.data();
    pool.parallelFor(0U, h, 32U, [&](uint32_t y0, uint32_t y1, uint32_t) {
        size_t off = static_cast<size_t>(y0) * w;
        size_t cnt = static_cast<size_t>(y1 - y0) * w;
        std::memcpy(out_ptr + off, in_ptr + off, cnt * sizeof(float));
    });

    uint32_t iters = std::clamp(iterations, 1U, 8U);
    float damp = std::max(damping, 1e-4f);
    float damp2 = damp * damp;
    float* blur_ptr = blurred.data();
    float* ratio_ptr = ratio.data();
    float* corr_ptr = corr.data();

    for (uint32_t it = 0; it < iters; ++it) {
        gaussianBlurSeparable(out_ptr, w, h, psf_sigma, pool, use_neon, tmp_buf, blurred);
        pool.parallelFor(0U, h, 32U, [&](uint32_t y0, uint32_t y1, uint32_t) {
            size_t begin = static_cast<size_t>(y0) * w;
            size_t end = static_cast<size_t>(y1) * w;
            size_t i = begin;
#if defined(__aarch64__)
            if (use_neon) {
                float32x4_t vzero = vdupq_n_f32(0.0f);
                float32x4_t veps = vdupq_n_f32(1e-4f);
                float32x4_t vdamp2 = vdupq_n_f32(damp2);
                float32x4_t vone = vdupq_n_f32(1.0f);
                float32x4_t vlo = vdupq_n_f32(0.72f);
                float32x4_t vhi = vdupq_n_f32(1.38f);
                for (; i + 4U <= end; i += 4U) {
                    float32x4_t obs = vmaxq_f32(vld1q_f32(in_ptr + i), vzero);
                    float32x4_t est = vmaxq_f32(vld1q_f32(blur_ptr + i), veps);
                    float32x4_t diff = vsubq_f32(obs, est);
                    float32x4_t diff2 = vmulq_f32(diff, diff);
                    float32x4_t gate = vdivq_f32(diff2, vaddq_f32(diff2, vdamp2));
                    float32x4_t quot = vdivq_f32(vaddq_f32(obs, veps), vaddq_f32(est, veps));
                    float32x4_t r = vfmaq_f32(vone, gate, vsubq_f32(quot, vone));
                    vst1q_f32(ratio_ptr + i, vminq_f32(vmaxq_f32(r, vlo), vhi));
                }
            }
#endif
            for (; i < end; ++i) {
                float obs = std::max(in_ptr[i], 0.0f);
                float est = std::max(blur_ptr[i], 1e-4f);
                float diff = obs - est;
                float gate = (diff * diff) / (diff * diff + damp2);
                float r = 1.0f + gate * ((obs + 1e-4f) / (est + 1e-4f) - 1.0f);
                ratio_ptr[i] = std::clamp(r, 0.72f, 1.38f);
            }
        });
        gaussianBlurSeparable(ratio_ptr, w, h, psf_sigma, pool, use_neon, tmp_buf, corr);
        pool.parallelFor(0U, h, 32U, [&](uint32_t y0, uint32_t y1, uint32_t) {
            size_t begin = static_cast<size_t>(y0) * w;
            size_t end = static_cast<size_t>(y1) * w;
            size_t i = begin;
#if defined(__aarch64__)
            if (use_neon) {
                for (; i + 4U <= end; i += 4U) {
                    float32x4_t v = vmulq_f32(vld1q_f32(out_ptr + i), vld1q_f32(corr_ptr + i));
                    vst1q_f32(out_ptr + i, neonClamp01(v));
                }
            }
#endif
            for (; i < end; ++i) {
                out_ptr[i] = std::clamp(out_ptr[i] * corr_ptr[i], 0.0f, 1.0f);
            }
        });
    }
}

void extractLuma(const float* rgb_data, uint32_t w, uint32_t h, float cr, float cg, float cb,
                 TileWorkerPool& pool, [[maybe_unused]] bool use_neon, FastFloatBuf& out_lum) {
    out_lum.ensure(static_cast<size_t>(w) * h);
    float* lum_data = out_lum.data();
    pool.parallelFor(0U, h, 32U, [&](uint32_t y0, uint32_t y1, uint32_t) {
        size_t begin = static_cast<size_t>(y0) * w;
        size_t end = static_cast<size_t>(y1) * w;
        size_t i = begin;
#if defined(__aarch64__)
        if (use_neon) {
            float32x4_t vcr = vdupq_n_f32(cr);
            float32x4_t vcg = vdupq_n_f32(cg);
            float32x4_t vcb = vdupq_n_f32(cb);
            for (; i + 4U <= end; i += 4U) {
                float32x4x3_t p = vld3q_f32(rgb_data + i * 3U);
                float32x4_t y = vfmaq_f32(vfmaq_f32(vmulq_f32(vcr, p.val[0]), vcg, p.val[1]),
                                          vcb, p.val[2]);
                vst1q_f32(lum_data + i, y);
            }
        }
#endif
        for (; i < end; ++i) {
            lum_data[i] = cr * rgb_data[i * 3U + 0U] + cg * rgb_data[i * 3U + 1U] +
                          cb * rgb_data[i * 3U + 2U];
        }
    });
}

inline Vec3f sampleTetrahedralFast(const float* table, uint32_t size, float max_i, size_t stride_g,
                                   size_t stride_b, float rx, float gx, float bx) {
    const float rx_s = std::isfinite(rx) ? std::clamp(rx, 0.0f, 1.0f) : 0.0f;
    const float gx_s = std::isfinite(gx) ? std::clamp(gx, 0.0f, 1.0f) : 0.0f;
    const float bx_s = std::isfinite(bx) ? std::clamp(bx, 0.0f, 1.0f) : 0.0f;
    float fr = rx_s * max_i;
    float fg = gx_s * max_i;
    float fb = bx_s * max_i;

    uint32_t r0 = std::min(static_cast<uint32_t>(fr), size - 1U);
    uint32_t g0 = std::min(static_cast<uint32_t>(fg), size - 1U);
    uint32_t b0 = std::min(static_cast<uint32_t>(fb), size - 1U);
    uint32_t r1 = r0 + (r0 + 1U < size ? 1U : 0U);
    uint32_t g1 = g0 + (g0 + 1U < size ? 1U : 0U);
    uint32_t b1 = b0 + (b0 + 1U < size ? 1U : 0U);

    float dr = fr - static_cast<float>(r0);
    float dg = fg - static_cast<float>(g0);
    float db = fb - static_cast<float>(b0);

    size_t base000 = static_cast<size_t>(b0) * stride_b + static_cast<size_t>(g0) * stride_g +
                     static_cast<size_t>(r0) * 3U;
    size_t dr_off = static_cast<size_t>(r1 - r0) * 3U;
    size_t dg_off = static_cast<size_t>(g1 - g0) * stride_g;
    size_t db_off = static_cast<size_t>(b1 - b0) * stride_b;

    const float* c000 = table + base000;
    const float* c111 = table + base000 + dr_off + dg_off + db_off;
    const float* ca = nullptr;
    const float* cb = nullptr;
    float w0 = 0.0f;
    float wa = 0.0f;
    float wb = 0.0f;
    float w3 = 0.0f;

    if (dr >= dg) {
        if (dg >= db) {
            w0 = 1.0f - dr;
            wa = dr - dg;
            wb = dg - db;
            w3 = db;
            ca = c000 + dr_off;
            cb = ca + dg_off;
        } else if (dr >= db) {
            w0 = 1.0f - dr;
            wa = dr - db;
            wb = db - dg;
            w3 = dg;
            ca = c000 + dr_off;
            cb = ca + db_off;
        } else {
            w0 = 1.0f - db;
            wa = db - dr;
            wb = dr - dg;
            w3 = dg;
            ca = c000 + db_off;
            cb = ca + dr_off;
        }
    } else if (db >= dg) {
        w0 = 1.0f - db;
        wa = db - dg;
        wb = dg - dr;
        w3 = dr;
        ca = c000 + db_off;
        cb = ca + dg_off;
    } else if (db >= dr) {
        w0 = 1.0f - dg;
        wa = dg - db;
        wb = db - dr;
        w3 = dr;
        ca = c000 + dg_off;
        cb = ca + db_off;
    } else {
        w0 = 1.0f - dg;
        wa = dg - dr;
        wb = dr - db;
        w3 = db;
        ca = c000 + dg_off;
        cb = ca + dr_off;
    }

    return {
        c000[0] * w0 + ca[0] * wa + cb[0] * wb + c111[0] * w3,
        c000[1] * w0 + ca[1] * wa + cb[1] * wb + c111[1] * w3,
        c000[2] * w0 + ca[2] * wa + cb[2] * wb + c111[2] * w3,
    };
}

std::array<float, 1025> buildTonemapCurveLut(const std::vector<float>& curve) {
    std::array<float, 1025> lut{};
    if (curve.size() < 4U || (curve.size() & 1U) != 0U) {
        for (size_t i = 0; i < lut.size(); ++i) {
            lut[i] = srgbOetf(static_cast<float>(i) / 1024.0f);
        }
        return lut;
    }
    const size_t n = curve.size() / 2U;
    std::vector<float> xs(n);
    std::vector<float> ys(n);
    float prev_x = 0.0f;
    for (size_t i = 0; i < n; ++i) {
        float x = std::clamp(finiteOr(curve[i * 2U], 0.0f), 0.0f, 1.0f);
        if (i > 0U && x < prev_x) {
            x = prev_x;
        }
        prev_x = x;
        xs[i] = x;
        ys[i] = std::clamp(finiteOr(curve[i * 2U + 1U], x), 0.0f, 1.0f);
    }
    size_t seg = 0U;
    for (size_t i = 0; i < lut.size(); ++i) {
        const float x = static_cast<float>(i) / 1024.0f;
        if (x <= xs.front()) {
            lut[i] = ys.front();
            continue;
        }
        if (x >= xs.back()) {
            lut[i] = ys.back();
            continue;
        }
        while (seg + 1U < n && xs[seg + 1U] < x) {
            ++seg;
        }
        const float dx = xs[seg + 1U] - xs[seg];
        if (dx <= 1e-6f) {
            lut[i] = ys[seg + 1U];
        } else {
            const float t = std::clamp((x - xs[seg]) / dx, 0.0f, 1.0f);
            lut[i] = std::clamp(ys[seg] * (1.0f - t) + ys[seg + 1U] * t, 0.0f, 1.0f);
        }
    }
    return lut;
}

float sampleTonemapLut(const std::array<float, 1025>& lut, float x) {
    const float fx = std::clamp(finiteOr(x, 0.0f), 0.0f, 1.0f) * 1024.0f;
    const size_t idx = std::min<size_t>(static_cast<size_t>(fx), 1023U);
    const float frac = fx - static_cast<float>(idx);
    return lut[idx] * (1.0f - frac) + lut[idx + 1U] * frac;
}

Status finishLinearRgbInPlace(float* rgb_data, uint32_t w, uint32_t h, const float* sat_ptr,
                              const SensorProfile& profile, const LinearIspConfig& cfg,
                              TileWorkerPool& pool, FastFloatBuf& scratch0, FastFloatBuf& scratch1,
                              FastFloatBuf& scratch2, FastFloatBuf& scratch3,
                              FastFloatBuf& scratch4, RgbImageF32* out_linear,
                              RgbImageU8* out_srgb) {
    if (!rgb_data || w == 0U || h == 0U) {
        return Status::Error(ErrorCode::InvalidArgument, "invalid linear RGB image");
    }
    const size_t npix = static_cast<size_t>(w) * h;
#if defined(__aarch64__)
    const bool use_neon = !cfg.force_scalar;
#else
    const bool use_neon = false;
#endif

    const float safe_cct = finiteOr(cfg.cct_kelvin, 5200.0f);
    const float safe_gain = std::max(finiteOr(cfg.analog_gain, 1.0f), 1.0f);
    const float safe_temp = finiteOr(cfg.sensor_temp_c, 35.0f);
    const float safe_sat = finiteOr(cfg.saturation, 1.10f);
    const float safe_cnr = finiteOr(cfg.chroma_nr_strength, 0.45f);
    const float safe_ynr = finiteOr(cfg.luma_nr_strength, 0.80f);
    const float safe_rl_str = finiteOr(cfg.rl_strength, 0.30f);
    const float safe_rl_sigma = finiteOr(cfg.rl_psf_sigma, 0.65f);
    const float safe_rl_damp = finiteOr(cfg.rl_damping, 0.04f);
    const float safe_sharp = finiteOr(cfg.sharpen_amount, 0.16f);
    const float safe_over = finiteOr(cfg.sharpen_overshoot_limit, 0.052f);
    const float safe_cas = finiteOr(cfg.cas_strength, 0.65f);
    const float safe_cor = finiteOr(cfg.cas_coring, 0.005f);
    const float safe_detail = finiteOr(cfg.detail_boost, 0.22f);
    const float safe_lc_fine = finiteOr(cfg.local_contrast_fine, 0.14f);
    const float safe_lc_mid = finiteOr(cfg.local_contrast_mid, 0.10f);
    const float safe_shadow_lift = finiteOr(cfg.shadow_lift, 0.42f);
    const float safe_hi_rolloff = finiteOr(cfg.highlight_rolloff, 0.88f);
    const float safe_despill_luma = std::clamp(finiteOr(cfg.highlight_despill_luma, 222.0f / 255.0f), 0.10f, 0.99f);
    const float despill_luma_lo = std::max(safe_despill_luma - 0.13f, 0.10f);

    const Matrix3x3 ccm = cfg.use_custom_ccm ? cfg.custom_ccm : profile.interpolateCcm(safe_cct);
    const float hi_iso_t = smoothstep(1.20f, 6.0f, std::log2(safe_gain));
    const float chroma_iso_t = smoothstep(0.85f, 4.0f, std::log2(safe_gain));
    const float iso_desat = 1.0f - 0.14f * smoothstep(16.0f, 64.0f, safe_gain);
    const float eff_sat = std::clamp(safe_sat, 0.0f, 2.0f) * iso_desat;
    const float eff_cnr =
        std::clamp(safe_cnr + (0.96f - safe_cnr) * chroma_iso_t, 0.0f, 0.97f);
    const float eff_wide_cnr =
        (cfg.enable_chroma_nr && safe_cnr > 0.0f)
            ? std::clamp(0.96f * smoothstep(0.05f, 0.60f, chroma_iso_t), 0.0f, 0.96f)
            : 0.0f;
    const float eff_ynr =
        (cfg.enable_luma_nr && safe_ynr > 0.0f)
            ? std::clamp(safe_ynr * hi_iso_t, 0.0f, 0.65f)
            : 0.0f;
    const float sharp_iso_scale = 1.0f - 0.78f * hi_iso_t;
    const float eff_rl_strength = std::clamp(safe_rl_str * (1.0f - 0.85f * hi_iso_t), 0.0f, 1.0f);
    const float eff_sharpen = std::max(safe_sharp, 0.0f) * sharp_iso_scale;
    const float eff_cas_strength = std::clamp(safe_cas * (1.0f - 0.62f * hi_iso_t), 0.0f, 1.0f);
    const float eff_cas_coring = std::max(safe_cor, 0.0f) + 0.022f * hi_iso_t;
    const float eff_detail = std::max(safe_detail, 0.0f) * sharp_iso_scale;
    const float eff_lc_fine = std::max(safe_lc_fine, 0.0f) * (1.0f - 0.68f * hi_iso_t);
    const float eff_lc_mid = std::max(safe_lc_mid, 0.0f);

    const bool do_custom_tm =
        cfg.use_custom_tonemap_curve && cfg.tonemap_curve_r.size() >= 4U &&
        (cfg.tonemap_curve_r.size() & 1U) == 0U && cfg.tonemap_curve_g.size() >= 4U &&
        (cfg.tonemap_curve_g.size() & 1U) == 0U && cfg.tonemap_curve_b.size() >= 4U &&
        (cfg.tonemap_curve_b.size() & 1U) == 0U;
    const bool do_ltm = cfg.enable_ltm && !do_custom_tm;
    const bool do_lc =
        cfg.enable_local_contrast && (eff_lc_fine > 0.0f || eff_lc_mid > 0.0f);
    const bool do_lut = cfg.enable_lut && cfg.lut.valid();
    const bool do_cnr = cfg.enable_chroma_nr && safe_cnr > 0.0f;
    const bool do_wide_cnr = do_cnr && eff_wide_cnr > 0.01f;
    const bool do_ynr = cfg.enable_luma_nr && eff_ynr > 0.005f;
    const bool do_nr_fine = do_cnr || do_ynr;
    const bool do_rl = cfg.enable_rl_deconv && safe_rl_str > 0.0f && cfg.rl_iterations > 0U;
    const bool do_sharp =
        cfg.enable_sharpen &&
        (safe_sharp > 0.0f || safe_cas > 0.0f || safe_detail > 0.0f);

    if (out_linear) {
        out_linear->width = w;
        out_linear->height = h;
        out_linear->rgb.resize(npix * 3U);
    }
    float* lin_out_ptr = out_linear ? out_linear->rgb.data() : nullptr;

    const uint32_t n_workers = pool.threadCount();
    std::vector<std::array<uint64_t, 512>> local_hists;
    float* ltm_lum_data = nullptr;
    if (do_ltm) {
        scratch0.ensure(npix);
        ltm_lum_data = scratch0.data();
        local_hists.resize(n_workers);
        for (auto& lh : local_hists) {
            lh.fill(0);
        }
    }

    pool.parallelFor(0U, h, 32U, [&](uint32_t y0, uint32_t y1, uint32_t wid) {
        size_t begin = static_cast<size_t>(y0) * w;
        size_t end = static_cast<size_t>(y1) * w;
        size_t i = begin;
        auto* lh = do_ltm ? &local_hists[wid] : nullptr;
        constexpr float kBinScale = 511.0f / 2.5f;
#if defined(__aarch64__)
        if (use_neon) {
            const float32x4_t m00 = vdupq_n_f32(ccm.m[0]);
            const float32x4_t m01 = vdupq_n_f32(ccm.m[1]);
            const float32x4_t m02 = vdupq_n_f32(ccm.m[2]);
            const float32x4_t m10 = vdupq_n_f32(ccm.m[3]);
            const float32x4_t m11 = vdupq_n_f32(ccm.m[4]);
            const float32x4_t m12 = vdupq_n_f32(ccm.m[5]);
            const float32x4_t m20 = vdupq_n_f32(ccm.m[6]);
            const float32x4_t m21 = vdupq_n_f32(ccm.m[7]);
            const float32x4_t m22 = vdupq_n_f32(ccm.m[8]);
            const float32x4_t vzero = vdupq_n_f32(0.0f);
            const float32x4_t vone = vdupq_n_f32(1.0f);
            const float32x4_t vkr = vdupq_n_f32(0.2126f);
            const float32x4_t vkg = vdupq_n_f32(0.7152f);
            const float32x4_t vkb = vdupq_n_f32(0.0722f);
            const float32x4_t vsat = vdupq_n_f32(eff_sat);
            const float32x4_t v095 = vdupq_n_f32(0.95f);
            const float32x4_t vinv040 = vdupq_n_f32(1.0f / (1.35f - 0.95f));
            const float32x4_t vinv035 = vdupq_n_f32(1.0f / (1.30f - 0.95f));
            const float32x4_t v092 = vdupq_n_f32(0.92f);
            const float32x4_t vinv046 = vdupq_n_f32(1.0f / (1.38f - 0.92f));
            const float32x4_t v045 = vdupq_n_f32(0.45f);
            const float32x4_t vinv040_sh = vdupq_n_f32(1.0f / (0.85f - 0.45f));
            const float32x4_t vinv038_sh = vdupq_n_f32(1.0f / (1.38f - 1.00f));
            const float32x4_t vdesp_lo = vdupq_n_f32(despill_luma_lo);
            const float desp_span = std::max(safe_despill_luma - despill_luma_lo, 1e-5f);
            const float32x4_t vdesp_inv = vdupq_n_f32(1.0f / desp_span);
            const float32x4_t v010 = vdupq_n_f32(0.10f);
            const float32x4_t vinv024 = vdupq_n_f32(1.0f / (0.34f - 0.10f));
            const float32x4_t v022 = vdupq_n_f32(0.22f);
            const float32x4_t vinv016 = vdupq_n_f32(1.0f / (0.38f - 0.22f));
            const float32x4_t veps4 = vdupq_n_f32(1e-4f);
            const float32x4_t veps6 = vdupq_n_f32(1e-6f);
            const float32x4_t vbs = vdupq_n_f32(kBinScale);
            const float32x4_t vmax511 = vdupq_n_f32(511.0f);
            alignas(16) uint32_t bins[4];

            for (; i + 4U <= end; i += 4U) {
                float32x4x3_t in = vld3q_f32(rgb_data + i * 3U);
                in.val[0] = neonSanitizeFinite(in.val[0], vzero);
                in.val[1] = neonSanitizeFinite(in.val[1], vzero);
                in.val[2] = neonSanitizeFinite(in.val[2], vzero);
                if (cfg.enable_highlight_magenta_despill) {
                    float32x4_t min_rb = vminq_f32(in.val[0], in.val[2]);
                    uint32x4_t rec_m =
                        vandq_u32(vcgtq_f32(min_rb, in.val[1]), vcgtq_f32(min_rb, v095));
                    if (vmaxvq_u32(rec_m) != 0U) {
                        float32x4_t rec =
                            vbslq_f32(rec_m, neonSmoothstep(v095, vinv040, min_rb), vzero);
                        float32x4_t tgt = vmaxq_f32(in.val[1], min_rb);
                        float32x4_t inv_rec = vsubq_f32(vone, rec);
                        in.val[0] = vfmaq_f32(vmulq_f32(in.val[0], inv_rec), tgt, rec);
                        in.val[1] = vfmaq_f32(vmulq_f32(in.val[1], inv_rec), tgt, rec);
                        in.val[2] = vfmaq_f32(vmulq_f32(in.val[2], inv_rec), tgt, rec);
                    }
                }
                float32x4_t cx = vfmaq_f32(
                    vfmaq_f32(vmulq_f32(m00, in.val[0]), m01, in.val[1]), m02, in.val[2]);
                float32x4_t cy = vfmaq_f32(
                    vfmaq_f32(vmulq_f32(m10, in.val[0]), m11, in.val[1]), m12, in.val[2]);
                float32x4_t cz = vfmaq_f32(
                    vfmaq_f32(vmulq_f32(m20, in.val[0]), m21, in.val[1]), m22, in.val[2]);
                float32x4_t y_signed =
                    vfmaq_f32(vfmaq_f32(vmulq_f32(vkr, cx), vkg, cy), vkb, cz);
                float32x4_t y_lin = vmaxq_f32(vzero, y_signed);
                float32x4_t c_min_s = vminq_f32(vminq_f32(cx, cy), cz);
                uint32x4_t neg_ch = vcltq_f32(c_min_s, vzero);
                uint32x4_t pos_y = vcgtq_f32(y_signed, vzero);
                float32x4_t denom =
                    vmaxq_f32(vsubq_f32(y_lin, vminq_f32(vzero, c_min_s)), veps6);
                float32x4_t t_clip = vbslq_f32(
                    pos_y, vbslq_f32(neg_ch, vdivq_f32(y_lin, denom), vone), vzero);
                cx = vmaxq_f32(vzero, vfmaq_f32(y_lin, t_clip, vsubq_f32(cx, y_lin)));
                cy = vmaxq_f32(vzero, vfmaq_f32(y_lin, t_clip, vsubq_f32(cy, y_lin)));
                cz = vmaxq_f32(vzero, vfmaq_f32(y_lin, t_clip, vsubq_f32(cz, y_lin)));
                float32x4_t r_out = vmaxq_f32(vzero, vfmaq_f32(y_lin, vsat, vsubq_f32(cx, y_lin)));
                float32x4_t g_out = vmaxq_f32(vzero, vfmaq_f32(y_lin, vsat, vsubq_f32(cy, y_lin)));
                float32x4_t b_out = vmaxq_f32(vzero, vfmaq_f32(y_lin, vsat, vsubq_f32(cz, y_lin)));

                float32x4_t sm = sat_ptr ? neonClamp01(neonSanitizeFinite(vld1q_f32(sat_ptr + i), vzero)) : vzero;
                float32x4_t c_max = vmaxq_f32(vmaxq_f32(r_out, g_out), b_out);
                float32x4_t c_min = vminq_f32(vminq_f32(r_out, g_out), b_out);
                float32x4_t c_mid = vmaxq_f32(vminq_f32(r_out, g_out),
                                              vminq_f32(vmaxq_f32(r_out, g_out), b_out));
                float32x4_t hi_sh = vmulq_f32(
                    neonSmoothstep(v092, vinv046, c_max),
                    vmaxq_f32(neonSmoothstep(v045, vinv040_sh, c_min),
                              neonSmoothstep(vone, vinv038_sh, c_mid)));
                float32x4_t sm_eff = vmaxq_f32(sm, hi_sh);
                if (vmaxvq_u32(vcgtq_f32(sm_eff, vzero)) != 0U) {
                    float32x4_t neutral = vmaxq_f32(vmaxq_f32(y_lin, g_out), c_min);
                    float32x4_t inv_sm = vsubq_f32(vone, sm_eff);
                    r_out = vfmaq_f32(vmulq_f32(r_out, inv_sm), neutral, sm_eff);
                    g_out = vfmaq_f32(vmulq_f32(g_out, inv_sm), neutral, sm_eff);
                    b_out = vfmaq_f32(vmulq_f32(b_out, inv_sm), neutral, sm_eff);
                }

                if (cfg.enable_highlight_magenta_despill) {
                    float32x4_t min_rb_post = vminq_f32(r_out, b_out);
                    float32x4_t mag_ex = vsubq_f32(min_rb_post, g_out);
                    if (vmaxvq_u32(vcgtq_f32(mag_ex, vzero)) != 0U) {
                        float32x4_t y_post =
                            vfmaq_f32(vfmaq_f32(vmulq_f32(vkr, r_out), vkg, g_out), vkb, b_out);
                        float32x4_t srgb_l = neonSrgbOetf(vminq_f32(y_post, vone));
                        uint32x4_t active =
                            vandq_u32(vcgtq_f32(srgb_l, vdesp_lo), vcgtq_f32(mag_ex, vzero));
                        if (vmaxvq_u32(active) != 0U) {
                            float32x4_t sr = neonSrgbOetf(vminq_f32(r_out, vone));
                            float32x4_t sg = neonSrgbOetf(vminq_f32(g_out, vone));
                            float32x4_t sb = neonSrgbOetf(vminq_f32(b_out, vone));
                            float32x4_t smax = vmaxq_f32(vmaxq_f32(sr, sg), vmaxq_f32(sb, veps4));
                            float32x4_t smin = vminq_f32(vminq_f32(sr, sg), sb);
                            float32x4_t srgb_chroma = vdivq_f32(vsubq_f32(smax, smin), smax);
                            float32x4_t luma_w = neonSmoothstep(vdesp_lo, vdesp_inv, srgb_l);
                            float32x4_t clip_mag = neonSmoothstep(v095, vinv035, min_rb_post);
                            float32x4_t rb_asym = vdivq_f32(
                                vabsq_f32(vsubq_f32(sr, sb)),
                                vmaxq_f32(vsubq_f32(vminq_f32(sr, sb), sg), veps4));
                            float32x4_t led_w = vmaxq_f32(
                                vmaxq_f32(vsubq_f32(vone,
                                                    neonSmoothstep(v010, vinv024, rb_asym)),
                                          clip_mag),
                                sm);
                            float32x4_t neutral_w = vmaxq_f32(
                                vsubq_f32(vone, neonSmoothstep(v022, vinv016, srgb_chroma)),
                                clip_mag);
                            float32x4_t despill = vbslq_f32(
                                active,
                                vmulq_f32(vmulq_f32(vmulq_f32(luma_w, neutral_w), led_w), v092),
                                vzero);
                            float32x4_t inv_d = vsubq_f32(vone, despill);
                            r_out = vfmaq_f32(vmulq_f32(r_out, inv_d), y_post, despill);
                            g_out = vfmaq_f32(vmulq_f32(g_out, inv_d), y_post, despill);
                            b_out = vfmaq_f32(vmulq_f32(b_out, inv_d), y_post, despill);
                        }
                    }
                }

                float32x4x3_t out;
                out.val[0] = r_out;
                out.val[1] = g_out;
                out.val[2] = b_out;
                vst3q_f32(rgb_data + i * 3U, out);
                if (lin_out_ptr) {
                    vst3q_f32(lin_out_ptr + i * 3U, out);
                }
                if (do_ltm) {
                    float32x4_t raw_l =
                        vfmaq_f32(vfmaq_f32(vmulq_f32(vkr, r_out), vkg, g_out), vkb, b_out);
                    uint32x4_t not_nan = vceqq_f32(raw_l, raw_l);
                    float32x4_t l = vmaxq_f32(vbslq_f32(not_nan, raw_l, veps6), veps6);
                    vst1q_f32(ltm_lum_data + i, l);
                    uint32x4_t bv =
                        vcvtq_u32_f32(vminq_f32(vmaxq_f32(vmulq_f32(l, vbs), vzero), vmax511));
                    vst1q_u32(bins, bv);
                    (*lh)[std::min<uint32_t>(bins[0], 511U)]++;
                    (*lh)[std::min<uint32_t>(bins[1], 511U)]++;
                    (*lh)[std::min<uint32_t>(bins[2], 511U)]++;
                    (*lh)[std::min<uint32_t>(bins[3], 511U)]++;
                }
            }
        }
#endif
        for (; i < end; ++i) {
            Vec3f in = {finiteOr(rgb_data[i * 3U + 0U], 0.0f),
                        finiteOr(rgb_data[i * 3U + 1U], 0.0f),
                        finiteOr(rgb_data[i * 3U + 2U], 0.0f)};
            if (cfg.enable_highlight_magenta_despill) {
                float min_rb = std::min(in.x, in.z);
                if (min_rb > in.y && min_rb > 0.95f) {
                    float rec = smoothstep(0.95f, 1.35f, min_rb);
                    float tgt = std::max(in.y, min_rb);
                    in.x = in.x * (1.0f - rec) + tgt * rec;
                    in.y = in.y * (1.0f - rec) + tgt * rec;
                    in.z = in.z * (1.0f - rec) + tgt * rec;
                }
            }
            Vec3f c = ccm.mul(in);
            float y_lin = 0.2126f * c.x + 0.7152f * c.y + 0.0722f * c.z;
            if (y_lin <= 0.0f) {
                c = {0.0f, 0.0f, 0.0f};
                y_lin = 0.0f;
            } else {
                float c_min_s = std::min({c.x, c.y, c.z});
                if (c_min_s < 0.0f) {
                    float t_clip = y_lin / (y_lin - c_min_s);
                    c.x = std::max(0.0f, y_lin + (c.x - y_lin) * t_clip);
                    c.y = std::max(0.0f, y_lin + (c.y - y_lin) * t_clip);
                    c.z = std::max(0.0f, y_lin + (c.z - y_lin) * t_clip);
                }
            }
            float r_out = std::max(0.0f, y_lin + (c.x - y_lin) * eff_sat);
            float g_out = std::max(0.0f, y_lin + (c.y - y_lin) * eff_sat);
            float b_out = std::max(0.0f, y_lin + (c.z - y_lin) * eff_sat);
            float sm = sat_ptr ? std::clamp(finiteOr(sat_ptr[i], 0.0f), 0.0f, 1.0f) : 0.0f;
            float c_max = std::max({r_out, g_out, b_out});
            float c_min = std::min({r_out, g_out, b_out});
            float c_mid = std::max(std::min(r_out, g_out), std::min(std::max(r_out, g_out), b_out));
            float hi_shoulder =
                smoothstep(0.92f, 1.38f, c_max) *
                std::max(smoothstep(0.45f, 0.85f, c_min),
                         smoothstep(1.00f, 1.38f, c_mid));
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
                float min_rb_post = std::min(r_out, b_out);
                float mag_excess = min_rb_post - g_out;
                if (srgb_l > despill_luma_lo && mag_excess > 0.0f) {
                    float sr = srgbOetf(std::min(r_out, 1.0f));
                    float sg = srgbOetf(std::min(g_out, 1.0f));
                    float sb = srgbOetf(std::min(b_out, 1.0f));
                    float smax = std::max({sr, sg, sb, 1e-4f});
                    float smin = std::min({sr, sg, sb});
                    float srgb_chroma = (smax - smin) / smax;
                    float luma_w = smoothstep(despill_luma_lo, safe_despill_luma, srgb_l);
                    float clip_mag = smoothstep(0.95f, 1.30f, min_rb_post);
                    float rb_asym = std::abs(sr - sb) /
                                    std::max(std::min(sr, sb) - sg, 1e-4f);
                    float led_w = std::max(std::max(1.0f - smoothstep(0.10f, 0.34f, rb_asym),
                                                    clip_mag),
                                           sm);
                    float neutral_w = std::max(1.0f - smoothstep(0.22f, 0.38f, srgb_chroma),
                                               clip_mag);
                    float despill = luma_w * neutral_w * led_w * 0.92f;
                    r_out = r_out * (1.0f - despill) + y_post * despill;
                    g_out = g_out * (1.0f - despill) + y_post * despill;
                    b_out = b_out * (1.0f - despill) + y_post * despill;
                }
            }
            rgb_data[i * 3U + 0U] = r_out;
            rgb_data[i * 3U + 1U] = g_out;
            rgb_data[i * 3U + 2U] = b_out;
            if (lin_out_ptr) {
                lin_out_ptr[i * 3U + 0U] = r_out;
                lin_out_ptr[i * 3U + 1U] = g_out;
                lin_out_ptr[i * 3U + 2U] = b_out;
            }
            if (do_ltm) {
                float raw_l = 0.2126f * r_out + 0.7152f * g_out + 0.0722f * b_out;
                float l = std::isfinite(raw_l) ? std::max(1e-6f, raw_l) : 1e-6f;
                ltm_lum_data[i] = l;
                size_t bin = static_cast<size_t>(std::clamp(l * kBinScale, 0.0f, 511.0f));
                (*lh)[bin]++;
            }
        }
    });

    bool lc_luma_ready = false;
    if (do_ltm) {
        std::array<uint64_t, 512> hist{};
        for (uint32_t t = 0; t < n_workers; ++t) {
            for (size_t b = 0; b < 512; ++b) {
                hist[b] += local_hists[t][b];
            }
        }

        float ae_gain = 1.0f;
        float backlit_w = 0.0f;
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
            float p95 = histPct(0.95);
            float p98 = histPct(0.98);
            if (p50 > 0.005f) {
                float gain_mid = 0.175f / std::max(p50, 0.025f);
                float gain_hi = 1.25f / std::max(p98, 0.25f);
                ae_gain = std::clamp(std::min(gain_mid, std::max(gain_hi, 1.0f)), 0.85f, 1.95f);
                const float ae_seed = finiteOr(cfg.ae_gain_seed, 0.0f);
                if (ae_seed > 0.1f) {
                    const float seed_lo = std::max(ae_seed * 0.82f, 0.85f);
                    const float seed_hi = std::min(ae_seed * 1.18f, 1.95f);
                    ae_gain = std::clamp(ae_gain, std::min(seed_lo, seed_hi),
                                         std::max(seed_lo, seed_hi));
                }
                float eff_p50 = p50 * ae_gain;
                float eff_p95 = p95 * ae_gain;
                float backlit_hi = smoothstep(0.60f, 0.92f, eff_p95);
                float backlit_lo = 1.0f - smoothstep(0.055f, 0.115f, eff_p50);
                backlit_w = backlit_hi * backlit_lo;
                if (finiteOr(cfg.ae_gain_seed, 0.0f) > 0.1f) {
                    const float seed_bk =
                        std::clamp(finiteOr(cfg.video_backlit_k, 0.0f), 0.0f, 0.88f) / 0.88f;
                    backlit_w = std::clamp(0.5f * backlit_w + 0.5f * seed_bk, 0.0f, 1.0f);
                }
            }
        }

        int32_t blur_r = std::clamp(static_cast<int32_t>(std::min(w, h) / 64U), 2, 16);
        boxBlurSeparable(ltm_lum_data, w, h, blur_r, pool, use_neon, scratch4, scratch1);
        const float* base_data = scratch1.data();

        const float knee = 0.62f;
        const float w_span = std::max(safe_hi_rolloff * 2.2f - knee, 0.45f);
        const float inv_w_span = 1.0f / w_span;
        const float alpha = (1.0f - knee) / w_span;
        const float shadow_k = std::clamp(safe_shadow_lift, 0.0f, 2.0f) * 0.85f;
        const float backlit_k = backlit_w * 0.88f;
        lc_luma_ready = do_lc;

        pool.parallelFor(0U, h, 32U, [&](uint32_t y0, uint32_t y1, uint32_t) {
            size_t begin = static_cast<size_t>(y0) * w;
            size_t end = static_cast<size_t>(y1) * w;
            size_t i = begin;
#if defined(__aarch64__)
            if (use_neon) {
                const float32x4_t vzero = vdupq_n_f32(0.0f);
                const float32x4_t vone = vdupq_n_f32(1.0f);
                const float32x4_t veps4 = vdupq_n_f32(1e-4f);
                const float32x4_t vae = vdupq_n_f32(ae_gain);
                const float32x4_t vsh_k = vdupq_n_f32(shadow_k);
                const float32x4_t vneg75 = vdupq_n_f32(-7.5f);
                const float32x4_t vbl_k = vdupq_n_f32(backlit_k);
                const float32x4_t vneg40 = vdupq_n_f32(-4.0f);
                const float32x4_t v0008 = vdupq_n_f32(0.008f);
                const float32x4_t vinv0024 = vdupq_n_f32(1.0f / (0.032f - 0.008f));
                const float32x4_t vknee = vdupq_n_f32(knee);
                const float32x4_t v1mknee = vdupq_n_f32(1.0f - knee);
                const float32x4_t vinv_span = vdupq_n_f32(inv_w_span);
                const float32x4_t valpha = vdupq_n_f32(alpha);
                const float32x4_t v076 = vdupq_n_f32(0.76f);
                const float32x4_t vinv016 = vdupq_n_f32(1.0f / (0.92f - 0.76f));
                const float32x4_t v048 = vdupq_n_f32(0.48f);
                const float32x4_t vinv024 = vdupq_n_f32(1.0f / (0.72f - 0.48f));
                const float32x4_t v105 = vdupq_n_f32(1.05f);
                const float32x4_t vinv040_hw = vdupq_n_f32(1.0f / (1.45f - 1.05f));
                const float32x4_t vkr = vdupq_n_f32(0.2126f);
                const float32x4_t vkg = vdupq_n_f32(0.7152f);
                const float32x4_t vkb = vdupq_n_f32(0.0722f);

                for (; i + 4U <= end; i += 4U) {
                    float32x4_t l = vld1q_f32(ltm_lum_data + i);
                    float32x4_t bl_raw = vmaxq_f32(vld1q_f32(base_data + i), veps4);
                    float32x4_t bl_s = vmulq_f32(bl_raw, vae);
                    float32x4_t sh_boost =
                        vfmaq_f32(vone, vsh_k, neonExpNeg(vmulq_f32(bl_s, vneg75)));
                    if (backlit_k > 0.0f) {
                        float32x4_t mid_sh =
                            vmulq_f32(vmulq_f32(vbl_k, neonSmoothstep(v0008, vinv0024, bl_s)),
                                      neonExpNeg(vmulq_f32(bl_s, vneg40)));
                        sh_boost = vaddq_f32(sh_boost, mid_sh);
                    }
                    float32x4_t x = vmulq_f32(vmulq_f32(l, vae), sh_boost);
                    float32x4_t t = vmulq_f32(vsubq_f32(x, vknee), vinv_span);
                    float32x4_t rolled =
                        vfmaq_f32(vknee, v1mknee, vdivq_f32(t, vaddq_f32(t, valpha)));
                    float32x4_t mapped = vbslq_f32(vcgtq_f32(x, vknee), rolled, x);
                    float32x4_t detail = vdivq_f32(l, bl_raw);
                    float32x4_t out_l = neonClamp01(vmulq_f32(mapped, neonDetailPow012(detail)));
                    float32x4_t ratio = vdivq_f32(out_l, l);

                    float32x4x3_t p = vld3q_f32(rgb_data + i * 3U);
                    float32x4_t sr = vmulq_f32(p.val[0], ratio);
                    float32x4_t sg = vmulq_f32(p.val[1], ratio);
                    float32x4_t sb = vmulq_f32(p.val[2], ratio);
                    float32x4_t mn = vminq_f32(vminq_f32(sr, sg), sb);
                    float32x4_t mid =
                        vmaxq_f32(vminq_f32(sr, sg), vminq_f32(vmaxq_f32(sr, sg), sb));
                    float32x4_t hi_w = vmulq_f32(
                        neonSmoothstep(v076, vinv016, out_l),
                        vmaxq_f32(neonSmoothstep(v048, vinv024, mn),
                                  neonSmoothstep(v105, vinv040_hw, mid)));
                    if (vmaxvq_u32(vcgtq_f32(hi_w, vzero)) != 0U) {
                        float32x4_t inv_hw = vsubq_f32(vone, hi_w);
                        sr = vfmaq_f32(vmulq_f32(sr, inv_hw), out_l, hi_w);
                        sg = vfmaq_f32(vmulq_f32(sg, inv_hw), out_l, hi_w);
                        sb = vfmaq_f32(vmulq_f32(sb, inv_hw), out_l, hi_w);
                    }
                    p.val[0] = neonSrgbOetf(neonClamp01(sr));
                    p.val[1] = neonSrgbOetf(neonClamp01(sg));
                    p.val[2] = neonSrgbOetf(neonClamp01(sb));
                    vst3q_f32(rgb_data + i * 3U, p);
                    if (lc_luma_ready) {
                        float32x4_t sy =
                            vfmaq_f32(vfmaq_f32(vmulq_f32(vkr, p.val[0]), vkg, p.val[1]), vkb,
                                      p.val[2]);
                        vst1q_f32(ltm_lum_data + i, sy);
                    }
                }
            }
#endif
            for (; i < end; ++i) {
                float l = ltm_lum_data[i];
                float bl_raw = std::max(base_data[i], 1e-4f);
                float bl_s = bl_raw * ae_gain;
                float shadow_boost = 1.0f + shadow_k * std::exp(-bl_s * 7.5f);
                if (backlit_k > 0.0f) {
                    shadow_boost +=
                        backlit_k * smoothstep(0.008f, 0.032f, bl_s) * std::exp(-bl_s * 4.0f);
                }
                float x = l * ae_gain * shadow_boost;
                float mapped = x;
                if (x > knee) {
                    float t = (x - knee) * inv_w_span;
                    mapped = knee + (1.0f - knee) * (t / (t + alpha));
                }
                float detail = std::clamp(l / bl_raw, 0.70f, 1.40f);
                float out_l = std::clamp(mapped * std::pow(detail, 0.12f), 0.0f, 1.0f);
                float ratio = out_l / l;
                float sr = rgb_data[i * 3U + 0U] * ratio;
                float sg = rgb_data[i * 3U + 1U] * ratio;
                float sb = rgb_data[i * 3U + 2U] * ratio;
                float mn = std::min({sr, sg, sb});
                float mid = std::max(std::min(sr, sg), std::min(std::max(sr, sg), sb));
                float hi_white = smoothstep(0.76f, 0.92f, out_l) *
                                 std::max(smoothstep(0.48f, 0.72f, mn),
                                          smoothstep(1.05f, 1.45f, mid));
                if (hi_white > 0.0f) {
                    sr = sr * (1.0f - hi_white) + out_l * hi_white;
                    sg = sg * (1.0f - hi_white) + out_l * hi_white;
                    sb = sb * (1.0f - hi_white) + out_l * hi_white;
                }
                float or_v = srgbOetf(std::clamp(sr, 0.0f, 1.0f));
                float og_v = srgbOetf(std::clamp(sg, 0.0f, 1.0f));
                float ob_v = srgbOetf(std::clamp(sb, 0.0f, 1.0f));
                rgb_data[i * 3U + 0U] = or_v;
                rgb_data[i * 3U + 1U] = og_v;
                rgb_data[i * 3U + 2U] = ob_v;
                if (lc_luma_ready) {
                    ltm_lum_data[i] = 0.2126f * or_v + 0.7152f * og_v + 0.0722f * ob_v;
                }
            }
        });
    } else if (do_custom_tm) {
        const auto lut_r = buildTonemapCurveLut(cfg.tonemap_curve_r);
        const auto lut_g = buildTonemapCurveLut(cfg.tonemap_curve_g);
        const auto lut_b = buildTonemapCurveLut(cfg.tonemap_curve_b);
        pool.parallelFor(0U, h, 32U, [&](uint32_t y0, uint32_t y1, uint32_t) {
            const size_t begin = static_cast<size_t>(y0) * w;
            const size_t end = static_cast<size_t>(y1) * w;
            for (size_t i = begin; i < end; ++i) {
                rgb_data[i * 3U + 0U] = sampleTonemapLut(lut_r, rgb_data[i * 3U + 0U]);
                rgb_data[i * 3U + 1U] = sampleTonemapLut(lut_g, rgb_data[i * 3U + 1U]);
                rgb_data[i * 3U + 2U] = sampleTonemapLut(lut_b, rgb_data[i * 3U + 2U]);
            }
        });
    } else {
        pool.parallelFor(0U, h, 32U, [&](uint32_t y0, uint32_t y1, uint32_t) {
            size_t begin = static_cast<size_t>(y0) * w * 3U;
            size_t end = static_cast<size_t>(y1) * w * 3U;
            size_t i = begin;
#if defined(__aarch64__)
            if (use_neon) {
                for (; i + 4U <= end; i += 4U) {
                    vst1q_f32(rgb_data + i, neonSrgbOetf(vld1q_f32(rgb_data + i)));
                }
            }
#endif
            for (; i < end; ++i) {
                rgb_data[i] = srgbOetf(rgb_data[i]);
            }
        });
    }

    bool lut_done = false;
    bool cnr_ycbcr_ready = false;
    if (do_lc) {
        if (!lc_luma_ready) {
            extractLuma(rgb_data, w, h, 0.2126f, 0.7152f, 0.0722f, pool, use_neon, scratch0);
        }
        boxBlurSeparable(scratch0.data(), w, h, 2, pool, use_neon, scratch4, scratch1);
        int32_t mid_r = std::clamp(static_cast<int32_t>(std::min(w, h) / 48U), 4, 12);
        boxBlurSeparable(scratch1.data(), w, h, mid_r, pool, use_neon, scratch4, scratch2);

        const float lim = std::clamp(safe_over * 0.9f, 0.01f, 0.06f);
        const float g_clamped = safe_gain;
        const float temp_scale = std::exp(
            profile.noise_model.temp_dark_current_k * std::max(safe_temp - 25.0f, 0.0f));
        const float read_var =
            profile.noise_model.read_noise_var_base * g_clamped * g_clamped * temp_scale;
        const float shot_k = profile.noise_model.shot_noise_slope * g_clamped;
        const float* lum_ptr = scratch0.data();
        const float* fine_ptr = scratch1.data();
        const float* mid_ptr = scratch2.data();

        const float* lut_table = do_lut ? cfg.lut.table.data() : nullptr;
        const uint32_t lsz = do_lut ? cfg.lut.size : 0U;
        const float lmax_i = do_lut ? static_cast<float>(lsz - 1U) : 0.0f;
        const size_t lstride_g = static_cast<size_t>(lsz) * 3U;
        const size_t lstride_b = static_cast<size_t>(lsz) * lstride_g;
        lut_done = do_lut;

        float* cnr_y = nullptr;
        float* cnr_cb = nullptr;
        float* cnr_cr = nullptr;
        if (do_nr_fine) {
            scratch3.ensure(npix);
            scratch4.ensure(npix);
            cnr_y = scratch0.data();
            cnr_cb = scratch3.data();
            cnr_cr = scratch4.data();
            cnr_ycbcr_ready = true;
        }

        pool.parallelFor(0U, h, 32U, [&](uint32_t y0, uint32_t y1, uint32_t) {
            size_t begin = static_cast<size_t>(y0) * w;
            size_t end = static_cast<size_t>(y1) * w;
            size_t i = begin;
#if defined(__aarch64__)
            if (use_neon) {
                const float32x4_t vread = vdupq_n_f32(read_var);
                const float32x4_t vshot = vdupq_n_f32(shot_k);
                const float32x4_t vmin_s = vdupq_n_f32(0.005f);
                const float32x4_t vmin_v = vdupq_n_f32(1e-9f);
                const float32x4_t v25 = vdupq_n_f32(2.5f);
                const float32x4_t vnf_min = vdupq_n_f32(0.012f);
                const float32x4_t v08 = vdupq_n_f32(0.8f);
                const float32x4_t v05 = vdupq_n_f32(0.5f);
                const float32x4_t vinv16 = vdupq_n_f32(1.0f / 1.6f);
                const float32x4_t vcf = vdupq_n_f32(eff_lc_fine);
                const float32x4_t vcm = vdupq_n_f32(eff_lc_mid);
                const float32x4_t vone = vdupq_n_f32(1.0f);
                const float32x4_t v086 = vdupq_n_f32(0.86f);
                const float32x4_t vinv012 = vdupq_n_f32(1.0f / (0.98f - 0.86f));
                const float32x4_t v005 = vdupq_n_f32(0.05f);
                const float32x4_t vinv011 = vdupq_n_f32(1.0f / (0.16f - 0.05f));
                const float32x4_t vlim = vdupq_n_f32(lim);
                const float32x4_t vnlim = vdupq_n_f32(-lim);
                const float32x4_t vkr6 = vdupq_n_f32(0.299f);
                const float32x4_t vkg6 = vdupq_n_f32(0.587f);
                const float32x4_t vkb6 = vdupq_n_f32(0.114f);
                const float32x4_t vcb_s = vdupq_n_f32(0.564f);
                const float32x4_t vcr_s = vdupq_n_f32(0.713f);
                alignas(16) float r4[4];
                alignas(16) float g4[4];
                alignas(16) float b4[4];

                for (; i + 4U <= end; i += 4U) {
                    float32x4_t l = vld1q_f32(lum_ptr + i);
                    float32x4_t f = vld1q_f32(fine_ptr + i);
                    float32x4_t m = vld1q_f32(mid_ptr + i);
                    float32x4_t sig = vsqrtq_f32(vmaxq_f32(
                        vfmaq_f32(vread, vshot, vmaxq_f32(vmulq_f32(l, l), vmin_s)), vmin_v));
                    float32x4_t nf = vmaxq_f32(vmulq_f32(sig, v25), vnf_min);
                    float32x4_t df = vsubq_f32(l, f);
                    float32x4_t dm = vsubq_f32(f, m);
                    float32x4_t inv_2nf = vdivq_f32(v05, nf);
                    float32x4_t gf = neonSmoothstep(nf, inv_2nf, vabsq_f32(df));
                    float32x4_t nf08 = vmulq_f32(nf, v08);
                    float32x4_t gm =
                        neonSmoothstep(nf08, vdivq_f32(vinv16, nf), vabsq_f32(dm));
                    float32x4_t hi_t = vsubq_f32(vone, neonSmoothstep(v086, vinv012, l));
                    float32x4_t sh_t = neonSmoothstep(v005, vinv011, l);
                    float32x4_t raw_d =
                        vmulq_f32(vfmaq_f32(vmulq_f32(vmulq_f32(df, vcf), gf),
                                            vmulq_f32(dm, vcm), gm),
                                  vmulq_f32(hi_t, sh_t));
                    float32x4_t delta = vminq_f32(vmaxq_f32(raw_d, vnlim), vlim);
                    float32x4x3_t p = vld3q_f32(rgb_data + i * 3U);
                    p.val[0] = neonClamp01(vaddq_f32(p.val[0], delta));
                    p.val[1] = neonClamp01(vaddq_f32(p.val[1], delta));
                    p.val[2] = neonClamp01(vaddq_f32(p.val[2], delta));
                    if (do_lut) {
                        vst1q_f32(r4, p.val[0]);
                        vst1q_f32(g4, p.val[1]);
                        vst1q_f32(b4, p.val[2]);
                        for (uint32_t k = 0; k < 4U; ++k) {
                            Vec3f mv = sampleTetrahedralFast(lut_table, lsz, lmax_i, lstride_g,
                                                             lstride_b, r4[k], g4[k], b4[k]);
                            r4[k] = mv.x;
                            g4[k] = mv.y;
                            b4[k] = mv.z;
                        }
                        p.val[0] = vld1q_f32(r4);
                        p.val[1] = vld1q_f32(g4);
                        p.val[2] = vld1q_f32(b4);
                    }
                    if (do_nr_fine) {
                        float32x4_t y6 =
                            vfmaq_f32(vfmaq_f32(vmulq_f32(vkr6, p.val[0]), vkg6, p.val[1]), vkb6,
                                      p.val[2]);
                        vst1q_f32(cnr_y + i, y6);
                        vst1q_f32(cnr_cb + i, vmulq_f32(vsubq_f32(p.val[2], y6), vcb_s));
                        vst1q_f32(cnr_cr + i, vmulq_f32(vsubq_f32(p.val[0], y6), vcr_s));
                    } else {
                        vst3q_f32(rgb_data + i * 3U, p);
                    }
                }
            }
#endif
            for (; i < end; ++i) {
                float l = lum_ptr[i];
                float var = std::max(read_var + shot_k * std::max(l * l, 0.005f), 1e-9f);
                float sigma = std::sqrt(var);
                float noise_floor = std::max(sigma * 2.5f, 0.012f);
                float d_fine = l - fine_ptr[i];
                float d_mid = fine_ptr[i] - mid_ptr[i];
                float gate_fine = smoothstep(noise_floor, noise_floor * 3.0f, std::abs(d_fine));
                float gate_mid =
                    smoothstep(noise_floor * 0.8f, noise_floor * 2.4f, std::abs(d_mid));
                float hi_taper = 1.0f - smoothstep(0.86f, 0.98f, l);
                float sh_taper = smoothstep(0.05f, 0.16f, l);
                float delta = (d_fine * eff_lc_fine * gate_fine +
                               d_mid * eff_lc_mid * gate_mid) *
                              hi_taper * sh_taper;
                delta = std::clamp(delta, -lim, lim);
                float r = std::clamp(rgb_data[i * 3U + 0U] + delta, 0.0f, 1.0f);
                float g = std::clamp(rgb_data[i * 3U + 1U] + delta, 0.0f, 1.0f);
                float b = std::clamp(rgb_data[i * 3U + 2U] + delta, 0.0f, 1.0f);
                if (do_lut) {
                    Vec3f mv =
                        sampleTetrahedralFast(lut_table, lsz, lmax_i, lstride_g, lstride_b, r, g, b);
                    r = mv.x;
                    g = mv.y;
                    b = mv.z;
                }
                if (do_nr_fine) {
                    float y6 = 0.299f * r + 0.587f * g + 0.114f * b;
                    cnr_y[i] = y6;
                    cnr_cb[i] = (b - y6) * 0.564f;
                    cnr_cr[i] = (r - y6) * 0.713f;
                } else {
                    rgb_data[i * 3U + 0U] = r;
                    rgb_data[i * 3U + 1U] = g;
                    rgb_data[i * 3U + 2U] = b;
                }
            }
        });
    }

    if (do_lut && !lut_done) {
        const float* table = cfg.lut.table.data();
        const uint32_t lsz = cfg.lut.size;
        const float max_i = static_cast<float>(lsz - 1U);
        const size_t stride_g = static_cast<size_t>(lsz) * 3U;
        const size_t stride_b = static_cast<size_t>(lsz) * stride_g;
        pool.parallelFor(0U, h, 32U, [&](uint32_t y0, uint32_t y1, uint32_t) {
            size_t begin = static_cast<size_t>(y0) * w;
            size_t end = static_cast<size_t>(y1) * w;
            for (size_t i = begin; i < end; ++i) {
                Vec3f mapped = sampleTetrahedralFast(
                    table, lsz, max_i, stride_g, stride_b, rgb_data[i * 3U + 0U],
                    rgb_data[i * 3U + 1U], rgb_data[i * 3U + 2U]);
                rgb_data[i * 3U + 0U] = mapped.x;
                rgb_data[i * 3U + 1U] = mapped.y;
                rgb_data[i * 3U + 2U] = mapped.z;
            }
        });
    }

    bool rl_luma_ready = false;
    if (do_nr_fine) {
        if (!cnr_ycbcr_ready) {
            scratch0.ensure(npix);
            scratch3.ensure(npix);
            scratch4.ensure(npix);
            float* y_ptr = scratch0.data();
            float* cb_ptr = scratch3.data();
            float* cr_ptr = scratch4.data();

            pool.parallelFor(0U, h, 32U, [&](uint32_t y0, uint32_t y1, uint32_t) {
                size_t begin = static_cast<size_t>(y0) * w;
                size_t end = static_cast<size_t>(y1) * w;
                size_t i = begin;
#if defined(__aarch64__)
                if (use_neon) {
                    const float32x4_t vkr = vdupq_n_f32(0.299f);
                    const float32x4_t vkg = vdupq_n_f32(0.587f);
                    const float32x4_t vkb = vdupq_n_f32(0.114f);
                    const float32x4_t vcb_s = vdupq_n_f32(0.564f);
                    const float32x4_t vcr_s = vdupq_n_f32(0.713f);
                    for (; i + 4U <= end; i += 4U) {
                        float32x4x3_t p = vld3q_f32(rgb_data + i * 3U);
                        float32x4_t y = vfmaq_f32(
                            vfmaq_f32(vmulq_f32(vkr, p.val[0]), vkg, p.val[1]), vkb, p.val[2]);
                        vst1q_f32(y_ptr + i, y);
                        vst1q_f32(cb_ptr + i, vmulq_f32(vsubq_f32(p.val[2], y), vcb_s));
                        vst1q_f32(cr_ptr + i, vmulq_f32(vsubq_f32(p.val[0], y), vcr_s));
                    }
                }
#endif
                for (; i < end; ++i) {
                    float r = rgb_data[i * 3U + 0U];
                    float g = rgb_data[i * 3U + 1U];
                    float b = rgb_data[i * 3U + 2U];
                    float y = 0.299f * r + 0.587f * g + 0.114f * b;
                    y_ptr[i] = y;
                    cb_ptr[i] = (b - y) * 0.564f;
                    cr_ptr[i] = (r - y) * 0.713f;
                }
            });
        }

        const LscTable& lsc_ref = cfg.custom_lsc.valid() ? cfg.custom_lsc : profile.default_lsc;
        const bool nr_lsc_rad = cfg.enable_lsc && lsc_ref.valid();
        const float rad_gain = nr_lsc_rad ? 0.65f : 0.0f;
        const float ynr_rad_gain = nr_lsc_rad ? 0.30f : 0.0f;
        const float sig_cy = 0.075f + 0.065f * chroma_iso_t;
        const float sig_cuv_wide = 0.22f + 0.12f * chroma_iso_t;
        const float sig_cuv_fine = 0.18f + 0.10f * chroma_iso_t;
        const float sig_y_base = 0.011f + 0.028f * hi_iso_t;
        const float inv_half_w = 2.0f / static_cast<float>(std::max<uint32_t>(w, 1U));
        const float inv_half_h = 2.0f / static_cast<float>(std::max<uint32_t>(h, 1U));
        const int32_t wi = static_cast<int32_t>(w);
        const int32_t hi = static_cast<int32_t>(h);

        auto radialR2 = [&](uint32_t x, uint32_t y) -> float {
            const float nx = static_cast<float>(x) * inv_half_w - 1.0f;
            const float ny = static_cast<float>(y) * inv_half_h - 1.0f;
            return std::clamp(nx * nx + ny * ny, 0.0f, 1.6f);
        };

        auto runJointBilateralChroma = [&](const float* y_in, float* cb_io, float* cr_io,
                                           int32_t half_taps, int32_t step,
                                           const float* spatial_w, float sig_cuv, float blend) {
            scratch1.ensure(npix);
            scratch2.ensure(npix);
            float* cb_h = scratch1.data();
            float* cr_h = scratch2.data();
            const float inv2uv = 0.5f / (sig_cuv * sig_cuv);

            pool.parallelFor(0U, h, 32U, [&](uint32_t y0, uint32_t y1, uint32_t) {
                for (uint32_t y = y0; y < y1; ++y) {
                    const size_t row = static_cast<size_t>(y) * w;
                    for (uint32_t x = 0; x < w; ++x) {
                        const float r2 = radialR2(x, y);
                        const float sig_y_c = sig_cy * std::sqrt(1.0f + rad_gain * r2);
                        const float inv2y = 0.5f / (sig_y_c * sig_y_c);
                        const float yc = y_in[row + x];
                        const float cbc = cb_io[row + x];
                        const float crc = cr_io[row + x];
                        float acc_cb = 0.0f;
                        float acc_cr = 0.0f;
                        float wsum = 0.0f;
                        for (int32_t k = -half_taps; k <= half_taps; ++k) {
                            const int32_t sx = std::clamp(static_cast<int32_t>(x) + k * step, 0, wi - 1);
                            const size_t si = row + static_cast<size_t>(sx);
                            const float dy = y_in[si] - yc;
                            const float dcb = cb_io[si] - cbc;
                            const float dcr = cr_io[si] - crc;
                            const float wt =
                                spatial_w[k + half_taps] *
                                std::exp(-(dy * dy) * inv2y - (dcb * dcb + dcr * dcr) * inv2uv);
                            acc_cb += cb_io[si] * wt;
                            acc_cr += cr_io[si] * wt;
                            wsum += wt;
                        }
                        const float inv_w = 1.0f / std::max(wsum, 1e-6f);
                        cb_h[row + x] = acc_cb * inv_w;
                        cr_h[row + x] = acc_cr * inv_w;
                    }
                }
            });

            pool.parallelFor(0U, h, 32U, [&](uint32_t y0, uint32_t y1, uint32_t) {
                for (uint32_t y = y0; y < y1; ++y) {
                    const size_t row = static_cast<size_t>(y) * w;
                    for (uint32_t x = 0; x < w; ++x) {
                        const float r2 = radialR2(x, y);
                        const float sig_y_c = sig_cy * std::sqrt(1.0f + rad_gain * r2);
                        const float inv2y = 0.5f / (sig_y_c * sig_y_c);
                        const float yc = y_in[row + x];
                        const float cbc = cb_h[row + x];
                        const float crc = cr_h[row + x];
                        float acc_cb = 0.0f;
                        float acc_cr = 0.0f;
                        float wsum = 0.0f;
                        for (int32_t k = -half_taps; k <= half_taps; ++k) {
                            const int32_t sy = std::clamp(static_cast<int32_t>(y) + k * step, 0, hi - 1);
                            const size_t si = static_cast<size_t>(sy) * w + x;
                            const float dy = y_in[si] - yc;
                            const float dcb = cb_h[si] - cbc;
                            const float dcr = cr_h[si] - crc;
                            const float wt =
                                spatial_w[k + half_taps] *
                                std::exp(-(dy * dy) * inv2y - (dcb * dcb + dcr * dcr) * inv2uv);
                            acc_cb += cb_h[si] * wt;
                            acc_cr += cr_h[si] * wt;
                            wsum += wt;
                        }
                        const float inv_w = 1.0f / std::max(wsum, 1e-6f);
                        const float fv_cb = acc_cb * inv_w;
                        const float fv_cr = acc_cr * inv_w;
                        cb_io[row + x] += (fv_cb - cb_io[row + x]) * blend;
                        cr_io[row + x] += (fv_cr - cr_io[row + x]) * blend;
                    }
                }
            });
        };

        float* y_ptr = scratch0.data();
        float* cb_ptr = scratch3.data();
        float* cr_ptr = scratch4.data();

        if (do_wide_cnr) {
            constexpr float kWideSw[9] = {0.50f, 0.72f, 0.88f, 0.96f, 1.00f,
                                          0.96f, 0.88f, 0.72f, 0.50f};
            runJointBilateralChroma(y_ptr, cb_ptr, cr_ptr, 4, 2, kWideSw, sig_cuv_wide,
                                    eff_wide_cnr);
        }
        if (do_cnr) {
            constexpr float kFineSw[5] = {0.65f, 0.88f, 1.00f, 0.88f, 0.65f};
            runJointBilateralChroma(y_ptr, cb_ptr, cr_ptr, 2, 1, kFineSw, sig_cuv_fine, eff_cnr);
        }

        if (do_ynr) {
            constexpr float kLumaSw[3] = {0.72f, 1.00f, 0.72f};
            scratch1.ensure(npix);
            scratch2.ensure(npix);
            float* y_h = scratch1.data();
            float* y_out = scratch2.data();

            pool.parallelFor(0U, h, 32U, [&](uint32_t y0, uint32_t y1, uint32_t) {
                for (uint32_t y = y0; y < y1; ++y) {
                    const size_t row = static_cast<size_t>(y) * w;
                    for (uint32_t x = 0; x < w; ++x) {
                        const float r2 = radialR2(x, y);
                        const float yc = y_ptr[row + x];
                        const float sh_b = 1.0f + 0.30f * (1.0f - smoothstep(0.15f, 0.70f, yc));
                        const float sy_px = sig_y_base * (1.0f + rad_gain * r2) * sh_b;
                        const float inv2 = 0.5f / (sy_px * sy_px);
                        float acc = 0.0f;
                        float wsum = 0.0f;
                        for (int32_t k = -1; k <= 1; ++k) {
                            const int32_t sx = std::clamp(static_cast<int32_t>(x) + k, 0, wi - 1);
                            const float yn = y_ptr[row + static_cast<size_t>(sx)];
                            const float dy = yn - yc;
                            const float wt = kLumaSw[k + 1] * std::exp(-(dy * dy) * inv2);
                            acc += yn * wt;
                            wsum += wt;
                        }
                        y_h[row + x] = acc / std::max(wsum, 1e-6f);
                    }
                }
            });

            pool.parallelFor(0U, h, 32U, [&](uint32_t y0, uint32_t y1, uint32_t) {
                for (uint32_t y = y0; y < y1; ++y) {
                    const size_t row = static_cast<size_t>(y) * w;
                    for (uint32_t x = 0; x < w; ++x) {
                        const float r2 = radialR2(x, y);
                        const float yc = y_h[row + x];
                        const float sh_b = 1.0f + 0.30f * (1.0f - smoothstep(0.15f, 0.70f, yc));
                        const float sy_px = sig_y_base * (1.0f + rad_gain * r2) * sh_b;
                        const float inv2 = 0.5f / (sy_px * sy_px);
                        float acc = 0.0f;
                        float wsum = 0.0f;
                        for (int32_t k = -1; k <= 1; ++k) {
                            const int32_t sy = std::clamp(static_cast<int32_t>(y) + k, 0, hi - 1);
                            const float yn = y_h[static_cast<size_t>(sy) * w + x];
                            const float dy = yn - yc;
                            const float wt = kLumaSw[k + 1] * std::exp(-(dy * dy) * inv2);
                            acc += yn * wt;
                            wsum += wt;
                        }
                        const float yv = acc / std::max(wsum, 1e-6f);
                        const float k_px =
                            std::clamp(eff_ynr * (1.0f + ynr_rad_gain * r2), 0.0f, 0.90f);
                        y_out[row + x] = y_ptr[row + x] + (yv - y_ptr[row + x]) * k_px;
                    }
                }
            });
            std::memcpy(y_ptr, y_out, npix * sizeof(float));
        }

        rl_luma_ready = do_rl;

        pool.parallelFor(0U, h, 32U, [&](uint32_t y0, uint32_t y1, uint32_t) {
            size_t begin = static_cast<size_t>(y0) * w;
            size_t end = static_cast<size_t>(y1) * w;
            size_t i = begin;
#if defined(__aarch64__)
            if (use_neon) {
                const float32x4_t v1402 = vdupq_n_f32(1.402f);
                const float32x4_t v0344 = vdupq_n_f32(0.344136f);
                const float32x4_t v0714 = vdupq_n_f32(0.714136f);
                const float32x4_t v1772 = vdupq_n_f32(1.772f);
                const float32x4_t vkr = vdupq_n_f32(0.2126f);
                const float32x4_t vkg = vdupq_n_f32(0.7152f);
                const float32x4_t vkb = vdupq_n_f32(0.0722f);
                for (; i + 4U <= end; i += 4U) {
                    float32x4_t y = vld1q_f32(y_ptr + i);
                    float32x4_t cb = vld1q_f32(cb_ptr + i);
                    float32x4_t cr = vld1q_f32(cr_ptr + i);
                    float32x4x3_t p;
                    p.val[0] = neonClamp01(vfmaq_f32(y, v1402, cr));
                    p.val[1] = neonClamp01(vfmsq_f32(vfmsq_f32(y, v0344, cb), v0714, cr));
                    p.val[2] = neonClamp01(vfmaq_f32(y, v1772, cb));
                    vst3q_f32(rgb_data + i * 3U, p);
                    if (rl_luma_ready) {
                        vst1q_f32(y_ptr + i,
                                  vfmaq_f32(vfmaq_f32(vmulq_f32(vkr, p.val[0]), vkg, p.val[1]), vkb,
                                            p.val[2]));
                    }
                }
            }
#endif
            for (; i < end; ++i) {
                float y = y_ptr[i];
                float cb = cb_ptr[i];
                float cr = cr_ptr[i];
                float r = std::clamp(y + 1.402f * cr, 0.0f, 1.0f);
                float g = std::clamp(y - 0.344136f * cb - 0.714136f * cr, 0.0f, 1.0f);
                float b = std::clamp(y + 1.772f * cb, 0.0f, 1.0f);
                rgb_data[i * 3U + 0U] = r;
                rgb_data[i * 3U + 1U] = g;
                rgb_data[i * 3U + 2U] = b;
                if (rl_luma_ready) {
                    y_ptr[i] = 0.2126f * r + 0.7152f * g + 0.0722f * b;
                }
            }
        });
    }

    bool sharp_luma_ready = false;
    if (do_rl) {
        if (!rl_luma_ready) {
            extractLuma(rgb_data, w, h, 0.2126f, 0.7152f, 0.0722f, pool, use_neon, scratch0);
        }
        FastFloatBuf y_rl;
        float eff_damp = safe_rl_damp * (1.0f + 0.18f * std::max(safe_gain - 1.0f, 0.0f));
        richardsonLucyDeconvLuma(scratch0.data(), w, h, cfg.rl_iterations, safe_rl_sigma,
                                 eff_damp, pool, use_neon, scratch4, scratch1, scratch2, scratch3,
                                 y_rl);
        const float lim = std::clamp(safe_over, 0.01f, 0.08f);
        const float strength = eff_rl_strength;
        float* y_ptr = scratch0.data();
        const float* rl_ptr = y_rl.data();
        sharp_luma_ready = do_sharp;

        pool.parallelFor(0U, h, 32U, [&](uint32_t y0, uint32_t y1, uint32_t) {
            size_t begin = static_cast<size_t>(y0) * w;
            size_t end = static_cast<size_t>(y1) * w;
            size_t i = begin;
#if defined(__aarch64__)
            if (use_neon) {
                const float32x4_t vone = vdupq_n_f32(1.0f);
                const float32x4_t v088 = vdupq_n_f32(0.88f);
                const float32x4_t vinv011 = vdupq_n_f32(1.0f / (0.99f - 0.88f));
                const float32x4_t vstr = vdupq_n_f32(strength);
                const float32x4_t vlim = vdupq_n_f32(lim);
                const float32x4_t vnlim = vdupq_n_f32(-lim);
                const float32x4_t vkr = vdupq_n_f32(0.2126f);
                const float32x4_t vkg = vdupq_n_f32(0.7152f);
                const float32x4_t vkb = vdupq_n_f32(0.0722f);
                for (; i + 4U <= end; i += 4U) {
                    float32x4_t yc = vld1q_f32(y_ptr + i);
                    float32x4_t yr = vld1q_f32(rl_ptr + i);
                    float32x4_t hi_t = vsubq_f32(vone, neonSmoothstep(v088, vinv011, yc));
                    float32x4_t delta = vminq_f32(
                        vmaxq_f32(vmulq_f32(vmulq_f32(vsubq_f32(yr, yc), vstr), hi_t), vnlim),
                        vlim);
                    float32x4x3_t p = vld3q_f32(rgb_data + i * 3U);
                    p.val[0] = neonClamp01(vaddq_f32(p.val[0], delta));
                    p.val[1] = neonClamp01(vaddq_f32(p.val[1], delta));
                    p.val[2] = neonClamp01(vaddq_f32(p.val[2], delta));
                    vst3q_f32(rgb_data + i * 3U, p);
                    if (sharp_luma_ready) {
                        vst1q_f32(y_ptr + i,
                                  vfmaq_f32(vfmaq_f32(vmulq_f32(vkr, p.val[0]), vkg, p.val[1]), vkb,
                                            p.val[2]));
                    }
                }
            }
#endif
            for (; i < end; ++i) {
                float hi_taper = 1.0f - smoothstep(0.88f, 0.99f, y_ptr[i]);
                float delta = std::clamp((rl_ptr[i] - y_ptr[i]) * strength * hi_taper, -lim, lim);
                float r = std::clamp(rgb_data[i * 3U + 0U] + delta, 0.0f, 1.0f);
                float g = std::clamp(rgb_data[i * 3U + 1U] + delta, 0.0f, 1.0f);
                float b = std::clamp(rgb_data[i * 3U + 2U] + delta, 0.0f, 1.0f);
                rgb_data[i * 3U + 0U] = r;
                rgb_data[i * 3U + 1U] = g;
                rgb_data[i * 3U + 2U] = b;
                if (sharp_luma_ready) {
                    y_ptr[i] = 0.2126f * r + 0.7152f * g + 0.0722f * b;
                }
            }
        });
    }

    bool srgb_written = false;
    if (do_sharp) {
        if (!sharp_luma_ready) {
            extractLuma(rgb_data, w, h, 0.2126f, 0.7152f, 0.0722f, pool, use_neon, scratch0);
        }
        const float lim = std::clamp(safe_over, 0.01f, 0.08f);
        const float cas_s = eff_cas_strength;
        const float coring = eff_cas_coring;
        const float detail_amt = eff_detail;
        const float cas_peak = -1.0f / (9.5f - 3.5f * cas_s);
        const bool use_cas_or_detail = (cas_s > 0.0f || detail_amt > 0.0f);
        if (!use_cas_or_detail) {
            boxBlurSeparable(scratch0.data(), w, h, 1, pool, use_neon, scratch4, scratch1);
        }
        const float* y_ptr = scratch0.data();
        const float* b_ptr = use_cas_or_detail ? nullptr : scratch1.data();
        uint8_t* dst_u8 = nullptr;
        if (out_srgb) {
            out_srgb->width = w;
            out_srgb->height = h;
            out_srgb->rgb.resize(npix * 3U);
            dst_u8 = out_srgb->rgb.data();
            srgb_written = true;
        }

        pool.parallelFor(0U, h, 32U, [&](uint32_t y0, uint32_t y1, uint32_t) {
            if (!use_cas_or_detail) {
                size_t begin = static_cast<size_t>(y0) * w;
                size_t end = static_cast<size_t>(y1) * w;
                size_t i = begin;
#if defined(__aarch64__)
                if (use_neon) {
                    const float32x4_t vamt = vdupq_n_f32(eff_sharpen);
                    const float32x4_t vlim = vdupq_n_f32(lim);
                    const float32x4_t vnlim = vdupq_n_f32(-lim);
                    const float32x4_t v255 = vdupq_n_f32(255.0f);
                    const float32x4_t vhalf = vdupq_n_f32(0.5f);
                    for (; i + 4U <= end; i += 4U) {
                        float32x4_t diff = vsubq_f32(vld1q_f32(y_ptr + i), vld1q_f32(b_ptr + i));
                        float32x4_t delta = vminq_f32(vmaxq_f32(vmulq_f32(diff, vamt), vnlim), vlim);
                        float32x4x3_t p = vld3q_f32(rgb_data + i * 3U);
                        p.val[0] = neonClamp01(vaddq_f32(p.val[0], delta));
                        p.val[1] = neonClamp01(vaddq_f32(p.val[1], delta));
                        p.val[2] = neonClamp01(vaddq_f32(p.val[2], delta));
                        if (dst_u8) {
                            uint16x4_t r16 = vqmovn_u32(vcvtq_u32_f32(vfmaq_f32(vhalf, p.val[0], v255)));
                            uint16x4_t g16 = vqmovn_u32(vcvtq_u32_f32(vfmaq_f32(vhalf, p.val[1], v255)));
                            uint16x4_t b16 = vqmovn_u32(vcvtq_u32_f32(vfmaq_f32(vhalf, p.val[2], v255)));
                            uint8x8x3_t out8;
                            out8.val[0] = vqmovn_u16(vcombine_u16(r16, r16));
                            out8.val[1] = vqmovn_u16(vcombine_u16(g16, g16));
                            out8.val[2] = vqmovn_u16(vcombine_u16(b16, b16));
                            uint8_t tmp12[24];
                            vst3_u8(tmp12, out8);
                            std::memcpy(dst_u8 + i * 3U, tmp12, 12U);
                        } else {
                            vst3q_f32(rgb_data + i * 3U, p);
                        }
                    }
                }
#endif
                for (; i < end; ++i) {
                    float diff = y_ptr[i] - b_ptr[i];
                    float delta = std::clamp(diff * eff_sharpen, -lim, lim);
                    float r = std::clamp(rgb_data[i * 3U + 0U] + delta, 0.0f, 1.0f);
                    float g = std::clamp(rgb_data[i * 3U + 1U] + delta, 0.0f, 1.0f);
                    float b = std::clamp(rgb_data[i * 3U + 2U] + delta, 0.0f, 1.0f);
                    if (dst_u8) {
                        dst_u8[i * 3U + 0U] = static_cast<uint8_t>(std::lround(r * 255.0f));
                        dst_u8[i * 3U + 1U] = static_cast<uint8_t>(std::lround(g * 255.0f));
                        dst_u8[i * 3U + 2U] = static_cast<uint8_t>(std::lround(b * 255.0f));
                    } else {
                        rgb_data[i * 3U + 0U] = r;
                        rgb_data[i * 3U + 1U] = g;
                        rgb_data[i * 3U + 2U] = b;
                    }
                }
                return;
            }

            constexpr float kInv9 = 1.0f / 9.0f;
            auto processScalarPixel = [&](const float* row_t, const float* row_c,
                                          const float* row_b, size_t row_off, uint32_t x) {
                const uint32_t xm = (x > 0U) ? (x - 1U) : 0U;
                const uint32_t xp = (x + 1U < w) ? (x + 1U) : (w - 1U);
                const float center = row_c[x];
                const float yt = row_t[x];
                const float yb = row_b[x];
                const float yl = row_c[xm];
                const float yr = row_c[xp];
                const float ytl = row_t[xm];
                const float ytr = row_t[xp];
                const float ybl = row_b[xm];
                const float ybr = row_b[xp];
                const float blur =
                    ((ytl + yt + ytr) + (yl + center + yr) + (ybl + yb + ybr)) * kInv9;
                const float diff = center - blur;
                const float mn5 =
                    std::min(center, std::min(std::min(yt, yb), std::min(yl, yr)));
                const float mx5 =
                    std::max(center, std::max(std::max(yt, yb), std::max(yl, yr)));
                const float mn9 =
                    std::min(mn5, std::min(std::min(ytl, ytr), std::min(ybl, ybr)));
                const float mx9 =
                    std::max(mx5, std::max(std::max(ytl, ytr), std::max(ybl, ybr)));
                const float span = mx9 - mn9;
                float u_delta = diff * eff_sharpen;
                if (detail_amt > 0.0f) {
                    const float d_gate = (coring > 0.0f)
                                             ? smoothstep(coring, coring * 2.5f, std::abs(diff))
                                             : 1.0f;
                    u_delta += diff * detail_amt * d_gate;
                }
                float cas_delta = 0.0f;
                if (cas_s > 0.0f) {
                    const float mn = 0.5f * (mn5 + mn9);
                    const float mx = 0.5f * (mx5 + mx9);
                    const float c_gate = (coring > 0.0f)
                                             ? smoothstep(coring, coring * 2.5f, span)
                                             : 1.0f;
                    const float amp = std::sqrt(
                        std::clamp(std::min(mn, 1.0f - mx) / std::max(mx, 1e-4f), 0.0f, 1.0f));
                    const float wt = amp * cas_peak * c_gate;
                    const float cas_y = (center + wt * (yt + yb + yl + yr)) / (1.0f + 4.0f * wt);
                    cas_delta = cas_y - center;
                }
                const float raw_delta = std::clamp(u_delta + cas_delta, -lim, lim);
                const float edge_taper = 0.22f + 0.78f * (1.0f - smoothstep(0.10f, 0.30f, span));
                const float max_over = std::min(lim, 0.010f + span * 0.28f * edge_taper);
                const float out_y =
                    std::clamp(center + raw_delta, mn9 - max_over, mx9 + max_over);
                const float delta = out_y - center;
                const size_t i = row_off + x;
                const float r = std::clamp(rgb_data[i * 3U + 0U] + delta, 0.0f, 1.0f);
                const float g = std::clamp(rgb_data[i * 3U + 1U] + delta, 0.0f, 1.0f);
                const float b = std::clamp(rgb_data[i * 3U + 2U] + delta, 0.0f, 1.0f);
                if (dst_u8) {
                    dst_u8[i * 3U + 0U] = static_cast<uint8_t>(std::lround(r * 255.0f));
                    dst_u8[i * 3U + 1U] = static_cast<uint8_t>(std::lround(g * 255.0f));
                    dst_u8[i * 3U + 2U] = static_cast<uint8_t>(std::lround(b * 255.0f));
                } else {
                    rgb_data[i * 3U + 0U] = r;
                    rgb_data[i * 3U + 1U] = g;
                    rgb_data[i * 3U + 2U] = b;
                }
            };

#if defined(__aarch64__)
            const float32x4_t vinv9 = vdupq_n_f32(kInv9);
            const float32x4_t vsharp = vdupq_n_f32(eff_sharpen);
            const float32x4_t vdetail = vdupq_n_f32(detail_amt);
            const float32x4_t vcoring = vdupq_n_f32(coring);
            const float32x4_t vinv_cor =
                vdupq_n_f32(coring > 0.0f ? (1.0f / (1.5f * coring)) : 0.0f);
            const float32x4_t vzero = vdupq_n_f32(0.0f);
            const float32x4_t vone = vdupq_n_f32(1.0f);
            const float32x4_t vhalf = vdupq_n_f32(0.5f);
            const float32x4_t vfour = vdupq_n_f32(4.0f);
            const float32x4_t veps4 = vdupq_n_f32(1e-4f);
            const float32x4_t vcas_peak = vdupq_n_f32(cas_peak);
            const float32x4_t vlim = vdupq_n_f32(lim);
            const float32x4_t vnlim = vdupq_n_f32(-lim);
            const float32x4_t v010 = vdupq_n_f32(0.10f);
            const float32x4_t vinv020 = vdupq_n_f32(1.0f / (0.30f - 0.10f));
            const float32x4_t v022 = vdupq_n_f32(0.22f);
            const float32x4_t v078 = vdupq_n_f32(0.78f);
            const float32x4_t v0010 = vdupq_n_f32(0.010f);
            const float32x4_t v028 = vdupq_n_f32(0.28f);
            const float32x4_t v255 = vdupq_n_f32(255.0f);
#endif

            for (uint32_t y = y0; y < y1; ++y) {
                const uint32_t ym = (y > 0U) ? (y - 1U) : 0U;
                const uint32_t yp = (y + 1U < h) ? (y + 1U) : (h - 1U);
                const float* row_t = y_ptr + static_cast<size_t>(ym) * w;
                const float* row_c = y_ptr + static_cast<size_t>(y) * w;
                const float* row_b = y_ptr + static_cast<size_t>(yp) * w;
                const size_t row_off = static_cast<size_t>(y) * w;
                uint32_t x = 0U;
#if defined(__aarch64__)
                if (use_neon && w >= 6U) {
                    processScalarPixel(row_t, row_c, row_b, row_off, 0U);
                    x = 1U;
                    for (; x + 4U <= w - 1U; x += 4U) {
                        const float32x4_t v_ytl = vld1q_f32(row_t + x - 1U);
                        const float32x4_t v_yt = vld1q_f32(row_t + x);
                        const float32x4_t v_ytr = vld1q_f32(row_t + x + 1U);
                        const float32x4_t v_yl = vld1q_f32(row_c + x - 1U);
                        const float32x4_t v_c = vld1q_f32(row_c + x);
                        const float32x4_t v_yr = vld1q_f32(row_c + x + 1U);
                        const float32x4_t v_ybl = vld1q_f32(row_b + x - 1U);
                        const float32x4_t v_yb = vld1q_f32(row_b + x);
                        const float32x4_t v_ybr = vld1q_f32(row_b + x + 1U);

                        const float32x4_t sum_t = vaddq_f32(vaddq_f32(v_ytl, v_yt), v_ytr);
                        const float32x4_t sum_c = vaddq_f32(vaddq_f32(v_yl, v_c), v_yr);
                        const float32x4_t sum_b = vaddq_f32(vaddq_f32(v_ybl, v_yb), v_ybr);
                        const float32x4_t v_blur =
                            vmulq_f32(vaddq_f32(vaddq_f32(sum_t, sum_c), sum_b), vinv9);
                        const float32x4_t v_diff = vsubq_f32(v_c, v_blur);

                        const float32x4_t v_mn5 = vminq_f32(
                            v_c, vminq_f32(vminq_f32(v_yt, v_yb), vminq_f32(v_yl, v_yr)));
                        const float32x4_t v_mx5 = vmaxq_f32(
                            v_c, vmaxq_f32(vmaxq_f32(v_yt, v_yb), vmaxq_f32(v_yl, v_yr)));
                        const float32x4_t v_mn9 = vminq_f32(
                            v_mn5, vminq_f32(vminq_f32(v_ytl, v_ytr), vminq_f32(v_ybl, v_ybr)));
                        const float32x4_t v_mx9 = vmaxq_f32(
                            v_mx5, vmaxq_f32(vmaxq_f32(v_ytl, v_ytr), vmaxq_f32(v_ybl, v_ybr)));
                        const float32x4_t v_span = vsubq_f32(v_mx9, v_mn9);

                        float32x4_t v_udelta = vmulq_f32(v_diff, vsharp);
                        if (detail_amt > 0.0f) {
                            const float32x4_t v_dgate =
                                (coring > 0.0f)
                                    ? neonSmoothstep(vcoring, vinv_cor, vabsq_f32(v_diff))
                                    : vone;
                            v_udelta = vfmaq_f32(v_udelta, vmulq_f32(v_diff, vdetail), v_dgate);
                        }

                        float32x4_t v_cas_delta = vzero;
                        if (cas_s > 0.0f) {
                            const float32x4_t v_mn = vmulq_f32(vhalf, vaddq_f32(v_mn5, v_mn9));
                            const float32x4_t v_mx = vmulq_f32(vhalf, vaddq_f32(v_mx5, v_mx9));
                            const float32x4_t v_cgate =
                                (coring > 0.0f) ? neonSmoothstep(vcoring, vinv_cor, v_span) : vone;
                            const float32x4_t v_num = vminq_f32(v_mn, vsubq_f32(vone, v_mx));
                            const float32x4_t v_den = vmaxq_f32(v_mx, veps4);
                            const float32x4_t v_amp = vsqrtq_f32(neonClamp01(vdivq_f32(v_num, v_den)));
                            const float32x4_t v_wt =
                                vmulq_f32(vmulq_f32(v_amp, vcas_peak), v_cgate);
                            const float32x4_t v_cross =
                                vaddq_f32(vaddq_f32(v_yt, v_yb), vaddq_f32(v_yl, v_yr));
                            const float32x4_t v_casy = vdivq_f32(
                                vfmaq_f32(v_c, v_wt, v_cross), vfmaq_f32(vone, vfour, v_wt));
                            v_cas_delta = vsubq_f32(v_casy, v_c);
                        }

                        const float32x4_t v_raw_delta =
                            vminq_f32(vmaxq_f32(vaddq_f32(v_udelta, v_cas_delta), vnlim), vlim);
                        const float32x4_t v_edge_taper = vfmaq_f32(
                            v022, v078, vsubq_f32(vone, neonSmoothstep(v010, vinv020, v_span)));
                        const float32x4_t v_max_over = vminq_f32(
                            vlim, vfmaq_f32(v0010, vmulq_f32(v_span, v028), v_edge_taper));
                        const float32x4_t v_out_y =
                            vminq_f32(vmaxq_f32(vaddq_f32(v_c, v_raw_delta),
                                                vsubq_f32(v_mn9, v_max_over)),
                                      vaddq_f32(v_mx9, v_max_over));
                        const float32x4_t v_delta = vsubq_f32(v_out_y, v_c);

                        const size_t i = row_off + x;
                        float32x4x3_t p = vld3q_f32(rgb_data + i * 3U);
                        p.val[0] = neonClamp01(vaddq_f32(p.val[0], v_delta));
                        p.val[1] = neonClamp01(vaddq_f32(p.val[1], v_delta));
                        p.val[2] = neonClamp01(vaddq_f32(p.val[2], v_delta));
                        if (dst_u8) {
                            uint16x4_t r16 =
                                vqmovn_u32(vcvtq_u32_f32(vfmaq_f32(vhalf, p.val[0], v255)));
                            uint16x4_t g16 =
                                vqmovn_u32(vcvtq_u32_f32(vfmaq_f32(vhalf, p.val[1], v255)));
                            uint16x4_t b16 =
                                vqmovn_u32(vcvtq_u32_f32(vfmaq_f32(vhalf, p.val[2], v255)));
                            uint8x8x3_t out8;
                            out8.val[0] = vqmovn_u16(vcombine_u16(r16, r16));
                            out8.val[1] = vqmovn_u16(vcombine_u16(g16, g16));
                            out8.val[2] = vqmovn_u16(vcombine_u16(b16, b16));
                            uint8_t tmp12[24];
                            vst3_u8(tmp12, out8);
                            std::memcpy(dst_u8 + i * 3U, tmp12, 12U);
                        } else {
                            vst3q_f32(rgb_data + i * 3U, p);
                        }
                    }
                }
#endif
                for (; x < w; ++x) {
                    processScalarPixel(row_t, row_c, row_b, row_off, x);
                }
            }
        });
    }

    if (out_srgb && !srgb_written) {
        out_srgb->width = w;
        out_srgb->height = h;
        out_srgb->rgb.resize(npix * 3U);
        uint8_t* dst_u8 = out_srgb->rgb.data();
        pool.parallelFor(0U, h, 32U, [&](uint32_t y0, uint32_t y1, uint32_t) {
            size_t begin = static_cast<size_t>(y0) * w * 3U;
            size_t end = static_cast<size_t>(y1) * w * 3U;
            size_t i = begin;
#if defined(__aarch64__)
            if (use_neon) {
                const float32x4_t v255 = vdupq_n_f32(255.0f);
                const float32x4_t vhalf = vdupq_n_f32(0.5f);
                for (; i + 8U <= end; i += 8U) {
                    float32x4_t f0 = vfmaq_f32(vhalf, neonClamp01(vld1q_f32(rgb_data + i)), v255);
                    float32x4_t f1 =
                        vfmaq_f32(vhalf, neonClamp01(vld1q_f32(rgb_data + i + 4U)), v255);
                    uint16x4_t u0 = vqmovn_u32(vcvtq_u32_f32(f0));
                    uint16x4_t u1 = vqmovn_u32(vcvtq_u32_f32(f1));
                    uint8x8_t u8 = vqmovn_u16(vcombine_u16(u0, u1));
                    vst1_u8(dst_u8 + i, u8);
                }
            }
#endif
            for (; i < end; ++i) {
                dst_u8[i] = static_cast<uint8_t>(
                    std::lround(std::clamp(rgb_data[i], 0.0f, 1.0f) * 255.0f));
            }
        });
    }

    return Status::Ok();
}

}

Lut3D Lut3D::createIdentity(uint32_t dim) {
    Lut3D lut;
    lut.size = std::clamp(dim, 2U, 65U);
    lut.table.resize(static_cast<size_t>(lut.size) * lut.size * lut.size * 3U);
    float scale = 1.0f / static_cast<float>(lut.size - 1U);
    for (uint32_t b = 0; b < lut.size; ++b) {
        for (uint32_t g = 0; g < lut.size; ++g) {
            for (uint32_t r = 0; r < lut.size; ++r) {
                size_t idx = ((static_cast<size_t>(b) * lut.size + g) * lut.size + r) * 3U;
                lut.table[idx + 0U] = static_cast<float>(r) * scale;
                lut.table[idx + 1U] = static_cast<float>(g) * scale;
                lut.table[idx + 2U] = static_cast<float>(b) * scale;
            }
        }
    }
    return lut;
}

Status Lut3D::loadCubeFile(const std::string& path, Lut3D* out_lut) {
    if (!out_lut) {
        return Status::Error(ErrorCode::InvalidArgument, "out_lut is null");
    }
    constexpr std::streamoff kMaxCubeFileBytes = 16 * 1024 * 1024;
    constexpr size_t kMaxLutFloats = 65U * 65U * 65U * 3U;
    std::ifstream f(path, std::ios::binary | std::ios::ate);
    if (!f.is_open()) {
        return Status::Error(ErrorCode::NotFound, "failed opening cube LUT: " + path);
    }
    const std::streamoff file_len = f.tellg();
    if (file_len <= 0 || file_len > kMaxCubeFileBytes) {
        return Status::Error(ErrorCode::UnsupportedFormat, "cube LUT file size out of range");
    }
    f.seekg(0, std::ios::beg);
    std::string buf(static_cast<size_t>(file_len), '\0');
    f.read(buf.data(), file_len);
    buf.resize(static_cast<size_t>(f.gcount()));

    Lut3D lut;
    size_t max_expected_floats = kMaxLutFloats;
    const char* p = buf.c_str();
    const char* end_all = p + buf.size();
    while (p < end_all) {
        const char* line_end = static_cast<const char*>(std::memchr(p, '\n', static_cast<size_t>(end_all - p)));
        if (!line_end) {
            line_end = end_all;
        }
        const char* cur = p;
        p = (line_end < end_all) ? (line_end + 1) : end_all;
        while (cur < line_end && (*cur == ' ' || *cur == '\t' || *cur == '\r')) {
            ++cur;
        }
        if (cur >= line_end || *cur == '#') {
            continue;
        }
        const size_t rem = static_cast<size_t>(line_end - cur);
        if (rem >= 11U && std::memcmp(cur, "LUT_3D_SIZE", 11U) == 0 &&
            (rem == 11U || cur[11] == ' ' || cur[11] == '\t' || cur[11] == '\r')) {
            const char* np = cur + 11U;
            while (np < line_end && (*np == ' ' || *np == '\t')) {
                ++np;
            }
            char* ep = nullptr;
            unsigned long parsed = std::strtoul(np, &ep, 10);
            if (ep == np || parsed < 2UL || parsed > 65UL) {
                return Status::Error(ErrorCode::UnsupportedFormat, "invalid LUT_3D_SIZE");
            }
            lut.size = static_cast<uint32_t>(parsed);
            max_expected_floats = static_cast<size_t>(lut.size) * lut.size * lut.size * 3U;
            lut.table.reserve(max_expected_floats);
            continue;
        }
        if ((rem >= 5U && std::memcmp(cur, "TITLE", 5U) == 0) ||
            (rem >= 10U && std::memcmp(cur, "DOMAIN_MIN", 10U) == 0) ||
            (rem >= 10U && std::memcmp(cur, "DOMAIN_MAX", 10U) == 0)) {
            continue;
        }
        errno = 0;
        char* e1 = nullptr;
        float r = std::strtof(cur, &e1);
        if (e1 == cur || e1 > line_end || errno == ERANGE ||
            (e1 < line_end && *e1 != ' ' && *e1 != '\t' && *e1 != '\r')) {
            continue;
        }
        errno = 0;
        char* e2 = nullptr;
        float g = std::strtof(e1, &e2);
        if (e2 == e1 || e2 > line_end || errno == ERANGE) {
            continue;
        }
        errno = 0;
        char* e3 = nullptr;
        float b = std::strtof(e2, &e3);
        if (e3 == e2 || e3 > line_end || errno == ERANGE) {
            continue;
        }
        if (!std::isfinite(r) || !std::isfinite(g) || !std::isfinite(b)) {
            return Status::Error(ErrorCode::UnsupportedFormat, "non-finite LUT value");
        }
        if (lut.table.size() + 3U > max_expected_floats) {
            return Status::Error(ErrorCode::UnsupportedFormat, "cube LUT entry overflow");
        }
        lut.table.push_back(r);
        lut.table.push_back(g);
        lut.table.push_back(b);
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
    float rx = std::isfinite(rgb.x) ? rgb.x : 0.0f;
    float gx = std::isfinite(rgb.y) ? rgb.y : 0.0f;
    float bx = std::isfinite(rgb.z) ? rgb.z : 0.0f;
    size_t stride_g = static_cast<size_t>(size) * 3U;
    size_t stride_b = static_cast<size_t>(size) * stride_g;
    return sampleTetrahedralFast(table.data(), size, static_cast<float>(size - 1U), stride_g,
                                 stride_b, rx, gx, bx);
}

Status LinearIspPipeline::finishLinearRgb(const RgbImageF32& camera_rgb,
                                          const std::vector<float>& sat_mask,
                                          const SensorProfile& profile, const LinearIspConfig& cfg,
                                          RgbImageF32* out_linear, RgbImageU8* out_srgb) const {
    if (!camera_rgb.valid()) {
        return Status::Error(ErrorCode::InvalidArgument, "invalid linear RGB image");
    }
    std::unique_ptr<TileWorkerPool> owned_pool;
    if (cfg.num_threads > 0U) {
        owned_pool = std::make_unique<TileWorkerPool>(cfg.num_threads);
    }
    TileWorkerPool& pool = owned_pool ? *owned_pool : TileWorkerPool::shared();
    const size_t npix = static_cast<size_t>(camera_rgb.width) * camera_rgb.height;
    FastFloatBuf rgb_buf(npix * 3U);
    std::memcpy(rgb_buf.data(), camera_rgb.rgb.data(), npix * 3U * sizeof(float));
    FastFloatBuf s0;
    FastFloatBuf s1;
    FastFloatBuf s2;
    FastFloatBuf s3;
    FastFloatBuf s4;
    const float* sat_ptr = sat_mask.size() == npix ? sat_mask.data() : nullptr;
    return finishLinearRgbInPlace(rgb_buf.data(), camera_rgb.width, camera_rgb.height, sat_ptr,
                                  profile, cfg, pool, s0, s1, s2, s3, s4, out_linear, out_srgb);
}

std::array<float, 8> estimateQuadRowFpn8(const RawImage& raw, const NoiseModel& noise,
                                         const LinearIspConfig& cfg) {
    std::array<float, 8> out = {0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f};
    const bool has_unpacked =
        raw.pixels.size() >= static_cast<size_t>(raw.width) * raw.height && !raw.pixels.empty();
    const bool has_packed = !has_unpacked && raw.hasPackedMtkRaw10();
    if (!cfg.enable_quad_row_fpn || !raw.is_quad_bayer || raw.height < 16U || raw.width < 16U ||
        (!has_unpacked && !has_packed)) {
        return out;
    }

    const float wl = std::max(finiteOr(raw.white_level, 1023.0f), 1.0f);
    const float dn_scale = wl / 1023.0f;
    const float max_dn =
        std::clamp(finiteOr(cfg.quad_row_fpn_max_dn, 4.0f), 0.0f, 16.0f) * dn_scale;
    if (max_dn <= 0.0f) {
        return out;
    }

    float bl_sum = 0.0f;
    for (int i = 0; i < 4; ++i) {
        bl_sum += finiteOr(raw.black_level[i], 0.0f);
    }
    const float bl_avg = 0.25f * bl_sum;
    const float g = std::max(finiteOr(cfg.analog_gain, 1.0f), 1.0f);
    const float temp_scale = std::exp(
        noise.temp_dark_current_k * std::max(finiteOr(cfg.sensor_temp_c, 35.0f) - 25.0f, 0.0f));
    const float sigma_lin =
        std::sqrt(std::max(4.0f * (noise.read_noise_var_base * g * g * temp_scale +
                                   noise.shot_noise_slope * g * 0.05f),
                           1e-9f));
    const float sigma_dn = sigma_lin * std::max(wl - bl_avg, 1.0f);
    const float grad_thresh = std::max(8.0f * dn_scale, 3.0f * sigma_dn);
    const float resid_thresh = std::max(6.0f * dn_scale, 3.0f * sigma_dn);
    const float hi_thresh = 0.85f * wl;

    const uint32_t w = raw.width;
    const uint32_t h = raw.height;
    const uint32_t step_x = (w >= 2048U) ? 6U : 2U;
    const uint16_t* raw_ptr = has_unpacked ? raw.pixels.data() : nullptr;
    RawImage::ScopedCpuReadSync cpu_sync(has_packed ? &raw : nullptr);

    std::array<double, 8> sum = {0.0, 0.0, 0.0, 0.0, 0.0, 0.0, 0.0, 0.0};
    std::array<uint64_t, 8> count = {0, 0, 0, 0, 0, 0, 0, 0};

    for (uint32_t y = 4U; y + 4U < h; ++y) {
        const uint32_t phase = (raw.sensor_crop_y + y) & 7U;
        const uint16_t* row_c = raw_ptr ? (raw_ptr + static_cast<size_t>(y) * w) : nullptr;
        const uint16_t* row_u = raw_ptr ? (raw_ptr + static_cast<size_t>(y - 4U) * w) : nullptr;
        const uint16_t* row_d = raw_ptr ? (raw_ptr + static_cast<size_t>(y + 4U) * w) : nullptr;
        for (uint32_t x = 0U; x < w; x += step_x) {
            const uint8_t quad_ch = cfaChannelAt(raw.cfa, x >> 1U, y >> 1U);
            const float bl_ch = finiteOr(raw.black_level[quad_ch], 0.0f);
            const float lo_thresh = bl_ch - 4.0f * dn_scale;
            const float c = static_cast<float>(row_c ? row_c[x] : raw.samplePixel(x, y));
            const float u = static_cast<float>(row_u ? row_u[x] : raw.samplePixel(x, y - 4U));
            const float d = static_cast<float>(row_d ? row_d[x] : raw.samplePixel(x, y + 4U));
            const float vmax = std::max({c, u, d});
            const float vmin = std::min({c, u, d});
            if (vmax > hi_thresh || vmin <= lo_thresh) {
                continue;
            }
            if (std::abs(d - u) > grad_thresh) {
                continue;
            }
            const float r = c - 0.5f * (u + d);
            if (std::abs(r) > resid_thresh) {
                continue;
            }
            sum[phase] += static_cast<double>(r);
            count[phase] += 1ULL;
        }
    }

    for (uint32_t p = 0U; p < 4U; ++p) {
        if (count[p] >= 64ULL && count[p + 4U] >= 64ULL) {
            const double mean_p = sum[p] / static_cast<double>(count[p]);
            const double mean_q = sum[p + 4U] / static_cast<double>(count[p + 4U]);
            const float off =
                std::clamp(static_cast<float>(0.25 * (mean_p - mean_q)), -max_dn, max_dn);
            out[p] = off;
            out[p + 4U] = -off;
        }
    }
    return out;
}

Status LinearIspPipeline::process(const RawImage& raw, const SensorProfile& profile,
                                  const LinearIspConfig& cfg, RgbImageF32* out_linear,
                                  RgbImageU8* out_srgb) {
    if (!raw.hasUnpackedRaw16()) {
        return Status::Error(ErrorCode::InvalidArgument, "invalid input RawImage");
    }
    const uint32_t w = raw.width;
    const uint32_t h = raw.height;
    const size_t npix = static_cast<size_t>(w) * h;
#if defined(__aarch64__)
    const bool use_neon = !cfg.force_scalar;
#else
    const bool use_neon = false;
#endif
    std::unique_ptr<TileWorkerPool> owned_pool;
    if (cfg.num_threads > 0U) {
        owned_pool = std::make_unique<TileWorkerPool>(cfg.num_threads);
    }
    TileWorkerPool& pool = owned_pool ? *owned_pool : TileWorkerPool::shared();

    FastFloatBuf plane(npix);
    FastFloatBuf sat_mask(npix);
    FastFloatBuf scratch0(npix);
    FastFloatBuf scratch1(npix);
    FastFloatBuf scratch2;
    FastFloatBuf scratch3;
    FastFloatBuf scratch4;

    const float ev_scale = std::pow(2.0f, std::clamp(finiteOr(cfg.exposure_ev_offset, 0.0f), -12.0f, 12.0f));
    const std::array<float, 3> safe_wb = {
        std::clamp(finiteOr(cfg.wb_gains[0], 1.0f), 0.1f, 16.0f),
        std::clamp(finiteOr(cfg.wb_gains[1], 1.0f), 0.1f, 16.0f),
        std::clamp(finiteOr(cfg.wb_gains[2], 1.0f), 0.1f, 16.0f),
    };
    const uint32_t full_w = raw.sensor_full_width >= w ? raw.sensor_full_width : w;
    const uint32_t full_h = raw.sensor_full_height >= h ? raw.sensor_full_height : h;
    const float inv_full_w = full_w > 1U ? 1.0f / static_cast<float>(full_w - 1U) : 0.0f;
    const float inv_full_h = full_h > 1U ? 1.0f / static_cast<float>(full_h - 1U) : 0.0f;
    const LscTable& lsc = cfg.custom_lsc.valid() ? cfg.custom_lsc : profile.default_lsc;
    const bool do_lsc = cfg.enable_lsc && lsc.valid();

    const float sat_lo = std::clamp(finiteOr(cfg.highlight_sat_threshold, 0.84f), 0.70f, 0.92f);
    const float sat_hi = std::min(sat_lo + 0.08f, 0.94f);
    [[maybe_unused]] const float inv_sat_span = 1.0f / std::max(sat_hi - sat_lo, 1e-5f);
    const float wl = std::max(finiteOr(raw.white_level, 1023.0f), 1.0f);
    const float inv_wl = 1.0f / wl;

    std::vector<uint32_t> lsc_x0;
    std::vector<uint32_t> lsc_x1;
    std::vector<float> lsc_tx;
    if (do_lsc) {
        lsc_x0.resize(w);
        lsc_x1.resize(w);
        lsc_tx.resize(w);
        const float gw_m1 = static_cast<float>(lsc.grid_w - 1U);
        for (uint32_t x = 0; x < w; ++x) {
            float nx = std::clamp(static_cast<float>(raw.sensor_crop_x + x) * inv_full_w, 0.0f, 1.0f);
            float fx = nx * gw_m1;
            uint32_t x0 = static_cast<uint32_t>(fx);
            lsc_x0[x] = x0;
            lsc_x1[x] = std::min(x0 + 1U, lsc.grid_w - 1U);
            lsc_tx[x] = fx - static_cast<float>(x0);
        }
    }

    const uint16_t* raw_ptr = raw.pixels.data();
    float* plane_ptr = plane.data();
    float* sat_ptr = sat_mask.data();
    const std::array<float, 8> quad_row_fpn = estimateQuadRowFpn8(raw, profile.noise_model, cfg);

    pool.parallelFor(0U, h, 32U, [&](uint32_t ry0, uint32_t ry1, uint32_t) {
        std::vector<float> row_lsc;
        if (do_lsc) {
            row_lsc.resize(static_cast<size_t>(lsc.grid_w) * 4U);
        }
        const float gh_m1 = do_lsc ? static_cast<float>(lsc.grid_h - 1U) : 0.0f;

        for (uint32_t y = ry0; y < ry1; ++y) {
            const uint32_t qy0 = y & ~1U;
            const uint32_t qy1 = std::min(qy0 + 1U, h - 1U);
            const uint16_t* row_y = raw_ptr + static_cast<size_t>(y) * w;
            const uint16_t* row_qy0 = raw_ptr + static_cast<size_t>(qy0) * w;
            const uint16_t* row_qy1 = raw_ptr + static_cast<size_t>(qy1) * w;
            float* p_row = plane_ptr + static_cast<size_t>(y) * w;
            float* s_row = sat_ptr + static_cast<size_t>(y) * w;

            if (do_lsc) {
                float ny =
                    std::clamp(static_cast<float>(raw.sensor_crop_y + y) * inv_full_h, 0.0f, 1.0f);
                float fy = ny * gh_m1;
                uint32_t ly0 = static_cast<uint32_t>(fy);
                uint32_t ly1 = std::min(ly0 + 1U, lsc.grid_h - 1U);
                float ty = fy - static_cast<float>(ly0);
                const float* g0 = lsc.gains.data() + static_cast<size_t>(ly0) * lsc.grid_w * 4U;
                const float* g1 = lsc.gains.data() + static_cast<size_t>(ly1) * lsc.grid_w * 4U;
                for (size_t k = 0; k < row_lsc.size(); ++k) {
                    row_lsc[k] = g0[k] * (1.0f - ty) + g1[k] * ty;
                }
            }

            if (!raw.is_quad_bayer) {
                const uint8_t ch0 = cfaChannelAt(raw.cfa, 0U, y);
                const uint8_t ch1 = cfaChannelAt(raw.cfa, 1U, y);
                const float bl0 = finiteOr(raw.black_level[ch0], 0.0f);
                const float bl1 = finiteOr(raw.black_level[ch1], 0.0f);
                const float denom0 = std::max(wl - bl0, 1.0f);
                const float denom1 = std::max(wl - bl1, 1.0f);
                const float scale0 =
                    (safe_wb[cfaColorAt(raw.cfa, 0U, y, false)] * ev_scale) / denom0;
                const float scale1 =
                    (safe_wb[cfaColorAt(raw.cfa, 1U, y, false)] * ev_scale) / denom1;

                uint32_t x = 0;
                const uint32_t cfa_m = static_cast<uint32_t>(raw.cfa) & 3U;
                const bool diag_g = (cfa_m == 0U || cfa_m == 3U);
                const float bl_g_quad =
                    0.5f * (finiteOr(raw.black_level[1], 0.0f) + finiteOr(raw.black_level[2], 0.0f));
                const float g_quad_scale = (safe_wb[1] * ev_scale) / std::max(wl - bl_g_quad, 1.0f);
#if defined(__aarch64__)
                if (use_neon) {
                    const float32x4_t vbl = {bl0, bl1, bl0, bl1};
                    const float32x4_t vscale = {scale0, scale1, scale0, scale1};
                    const float32x4_t vmin_neg = vdupq_n_f32(-0.25f);
                    const float32x4_t vmax3 = vdupq_n_f32(3.0f);
                    const float32x4_t vinv_wl = vdupq_n_f32(inv_wl);
                    const float32x4_t vsat_lo = vdupq_n_f32(sat_lo);
                    const float32x4_t vsat_inv = vdupq_n_f32(inv_sat_span);
                    const float32x4_t vlsc_lo = vdupq_n_f32(1.0f);
                    const float32x4_t vlsc_hi = vdupq_n_f32(lsc.max_gain_clamp);
                    const uint16_t sat_lo_u16 = static_cast<uint16_t>(
                        std::clamp(static_cast<int>(std::floor(sat_lo * wl)), 0, 65535));

                    for (; x + 8U <= w; x += 8U) {
                        uint16x8_t q0 = vld1q_u16(row_qy0 + x);
                        uint16x8_t q1 = vld1q_u16(row_qy1 + x);
                        uint16x8_t vmax_v = vmaxq_u16(q0, q1);
                        uint16x8_t pmax = vpmaxq_u16(vmax_v, vmax_v);
                        uint16x8_t mq = vzip1q_u16(pmax, pmax);

                        float32x4_t mq_f0 = vcvtq_f32_u32(vmovl_u16(vget_low_u16(mq)));
                        float32x4_t mq_f1 = vcvtq_f32_u32(vmovl_high_u16(mq));
                        vst1q_f32(s_row + x,
                                  neonSmoothstep(vsat_lo, vsat_inv, vmulq_f32(mq_f0, vinv_wl)));
                        vst1q_f32(s_row + x + 4U,
                                  neonSmoothstep(vsat_lo, vsat_inv, vmulq_f32(mq_f1, vinv_wl)));

                        uint16x8_t pix = vld1q_u16(row_y + x);
                        float32x4_t pf0 = vcvtq_f32_u32(vmovl_u16(vget_low_u16(pix)));
                        float32x4_t pf1 = vcvtq_f32_u32(vmovl_high_u16(pix));
                        float32x4_t v0 = vmulq_f32(vsubq_f32(pf0, vbl), vscale);
                        float32x4_t v1 = vmulq_f32(vsubq_f32(pf1, vbl), vscale);

                        alignas(16) float g_arr[8] = {1.0f, 1.0f, 1.0f, 1.0f,
                                                      1.0f, 1.0f, 1.0f, 1.0f};
                        if (do_lsc) {
                            for (uint32_t k = 0; k < 8U; k += 2U) {
                                uint32_t xi0 = x + k;
                                uint32_t xi1 = xi0 + 1U;
                                float tx0 = lsc_tx[xi0];
                                float tx1 = lsc_tx[xi1];
                                g_arr[k] = std::clamp(
                                    row_lsc[lsc_x0[xi0] * 4U + ch0] * (1.0f - tx0) +
                                        row_lsc[lsc_x1[xi0] * 4U + ch0] * tx0,
                                    1.0f, lsc.max_gain_clamp);
                                g_arr[k + 1U] = std::clamp(
                                    row_lsc[lsc_x0[xi1] * 4U + ch1] * (1.0f - tx1) +
                                        row_lsc[lsc_x1[xi1] * 4U + ch1] * tx1,
                                    1.0f, lsc.max_gain_clamp);
                            }
                            float32x4_t lg0 =
                                vminq_f32(vmaxq_f32(vld1q_f32(g_arr), vlsc_lo), vlsc_hi);
                            float32x4_t lg1 =
                                vminq_f32(vmaxq_f32(vld1q_f32(g_arr + 4U), vlsc_lo), vlsc_hi);
                            v0 = vmulq_f32(v0, lg0);
                            v1 = vmulq_f32(v1, lg1);
                        }
                        vst1q_f32(p_row + x, vmaxq_f32(vminq_f32(v0, vmax3), vmin_neg));
                        vst1q_f32(p_row + x + 4U, vmaxq_f32(vminq_f32(v1, vmax3), vmin_neg));
                        if (vmaxvq_u16(vmax_v) >= sat_lo_u16) {
                            for (uint32_t k = 0; k < 8U; ++k) {
                                const uint8_t ch_k = ((k & 1U) == 0U) ? ch0 : ch1;
                                if (ch_k == 1U || ch_k == 2U) {
                                    continue;
                                }
                                const uint32_t xi = x + k;
                                const uint32_t qx0 = xi & ~1U;
                                const uint32_t qx1 = std::min(qx0 + 1U, w - 1U);
                                const float g0_raw =
                                    static_cast<float>(diag_g ? row_qy0[qx1] : row_qy0[qx0]);
                                const float g1_raw =
                                    static_cast<float>(diag_g ? row_qy1[qx0] : row_qy1[qx1]);
                                const float g_sat = smoothstep(
                                    sat_lo, sat_hi, std::max(g0_raw, g1_raw) * inv_wl);
                                if (g_sat > 0.0f) {
                                    float lg_g = 1.0f;
                                    if (do_lsc) {
                                        const float txg = lsc_tx[xi];
                                        lg_g = std::clamp(
                                            row_lsc[lsc_x0[xi] * 4U + 1U] * (1.0f - txg) +
                                                row_lsc[lsc_x1[xi] * 4U + 1U] * txg,
                                            1.0f, lsc.max_gain_clamp);
                                    }
                                    const float g_quad = std::clamp(
                                        (0.5f * (g0_raw + g1_raw) - bl_g_quad) * g_quad_scale *
                                            lg_g,
                                        0.0f, 3.0f);
                                    if (p_row[xi] > g_quad) {
                                        p_row[xi] = p_row[xi] * (1.0f - g_sat) + g_quad * g_sat;
                                    }
                                }
                            }
                        }
                    }
                }
#endif
                for (; x < w; ++x) {
                    uint32_t qx0 = x & ~1U;
                    uint32_t qx1 = std::min(qx0 + 1U, w - 1U);
                    const uint16_t p00 = row_qy0[qx0];
                    const uint16_t p10 = row_qy0[qx1];
                    const uint16_t p01 = row_qy1[qx0];
                    const uint16_t p11 = row_qy1[qx1];
                    uint16_t max_quad = std::max({p00, p10, p01, p11});
                    s_row[x] = smoothstep(sat_lo, sat_hi, static_cast<float>(max_quad) * inv_wl);
                    bool even = (x & 1U) == 0U;
                    uint8_t ch = even ? ch0 : ch1;
                    float bl = even ? bl0 : bl1;
                    float sc = even ? scale0 : scale1;
                    float lg_clamped = 1.0f;
                    float lg_g = 1.0f;
                    if (do_lsc) {
                        float tx = lsc_tx[x];
                        float lg = row_lsc[lsc_x0[x] * 4U + ch] * (1.0f - tx) +
                                   row_lsc[lsc_x1[x] * 4U + ch] * tx;
                        lg_clamped = std::clamp(lg, 1.0f, lsc.max_gain_clamp);
                        if (ch == 1U || ch == 2U) {
                            lg_g = lg_clamped;
                        } else {
                            float lgg = row_lsc[lsc_x0[x] * 4U + 1U] * (1.0f - tx) +
                                        row_lsc[lsc_x1[x] * 4U + 1U] * tx;
                            lg_g = std::clamp(lgg, 1.0f, lsc.max_gain_clamp);
                        }
                    }
                    float v = std::clamp((static_cast<float>(row_y[x]) - bl) * sc * lg_clamped,
                                         -0.25f, 3.0f);
                    if (ch != 1U && ch != 2U) {
                        const float g0_raw = static_cast<float>(diag_g ? p10 : p00);
                        const float g1_raw = static_cast<float>(diag_g ? p01 : p11);
                        const float g_sat =
                            smoothstep(sat_lo, sat_hi, std::max(g0_raw, g1_raw) * inv_wl);
                        if (g_sat > 0.0f) {
                            const float g_quad = std::clamp(
                                (0.5f * (g0_raw + g1_raw) - bl_g_quad) * g_quad_scale * lg_g,
                                0.0f, 3.0f);
                            if (v > g_quad) {
                                v = v * (1.0f - g_sat) + g_quad * g_sat;
                            }
                        }
                    }
                    p_row[x] = v;
                }
            } else {
                const float row_off = quad_row_fpn[(raw.sensor_crop_y + y) & 7U];
                for (uint32_t x = 0; x < w; ++x) {
                    uint32_t qx0 = x & ~1U;
                    uint32_t qx1 = std::min(qx0 + 1U, w - 1U);
                    uint16_t max_quad =
                        std::max({row_qy0[qx0], row_qy0[qx1], row_qy1[qx0], row_qy1[qx1]});
                    s_row[x] = smoothstep(sat_lo, sat_hi, static_cast<float>(max_quad) * inv_wl);
                    uint8_t quad_ch = cfaChannelAt(raw.cfa, x >> 1U, y >> 1U);
                    float bl = finiteOr(raw.black_level[quad_ch], 0.0f);
                    float denom = std::max(wl - bl, 1.0f);
                    float v = (static_cast<float>(row_y[x]) - bl - row_off) / denom;
                    if (do_lsc) {
                        float tx = lsc_tx[x];
                        float lg = row_lsc[lsc_x0[x] * 4U + quad_ch] * (1.0f - tx) +
                                   row_lsc[lsc_x1[x] * 4U + quad_ch] * tx;
                        v *= std::clamp(lg, 1.0f, lsc.max_gain_clamp);
                    }
                    uint8_t color = cfaColorAt(raw.cfa, x, y, true);
                    p_row[x] = std::clamp(v * safe_wb[color] * ev_scale, -0.25f, 3.0f);
                }
            }
        }
    });

    if (cfg.enable_dpc) {
        const uint32_t step = raw.is_quad_bayer ? 4U : 2U;
        if (h > 2U * step && w > 2U * step) {
            float* cln_ptr = scratch0.data();
            std::memcpy(cln_ptr, plane_ptr, static_cast<size_t>(step) * w * sizeof(float));
            std::memcpy(cln_ptr + static_cast<size_t>(h - step) * w,
                        plane_ptr + static_cast<size_t>(h - step) * w,
                        static_cast<size_t>(step) * w * sizeof(float));

            pool.parallelFor(step, h - step, 32U, [&](uint32_t y0, uint32_t y1, uint32_t) {
                for (uint32_t y = y0; y < y1; ++y) {
                    const float* r0 = plane_ptr + static_cast<size_t>(y) * w;
                    const float* ru = plane_ptr + static_cast<size_t>(y - step) * w;
                    const float* rd = plane_ptr + static_cast<size_t>(y + step) * w;
                    float* dst = cln_ptr + static_cast<size_t>(y) * w;
                    for (uint32_t x = 0; x < step; ++x) {
                        dst[x] = r0[x];
                    }
                    uint32_t x = step;
                    uint32_t x_end = w - step;
#if defined(__aarch64__)
                    if (use_neon) {
                        const float32x4_t vmin_sp = vdupq_n_f32(0.08f);
                        const float32x4_t v15 = vdupq_n_f32(1.5f);
                        for (; x + 4U <= x_end; x += 4U) {
                            float32x4_t c = vld1q_f32(r0 + x);
                            float32x4_t n0 = vld1q_f32(r0 + x - step);
                            float32x4_t n1 = vld1q_f32(r0 + x + step);
                            float32x4_t n2 = vld1q_f32(ru + x);
                            float32x4_t n3 = vld1q_f32(rd + x);
                            float32x4_t nmin = vminq_f32(vminq_f32(n0, n1), vminq_f32(n2, n3));
                            float32x4_t nmax = vmaxq_f32(vmaxq_f32(n0, n1), vmaxq_f32(n2, n3));
                            float32x4_t span = vmaxq_f32(vsubq_f32(nmax, nmin), vmin_sp);
                            float32x4_t margin = vmulq_f32(v15, span);
                            uint32x4_t out_m = vorrq_u32(vcgtq_f32(c, vaddq_f32(nmax, margin)),
                                                         vcltq_f32(c, vsubq_f32(nmin, margin)));
                            if (vmaxvq_u32(out_m) == 0U) {
                                vst1q_f32(dst + x, c);
                            } else {
                                for (uint32_t k = 0; k < 4U; ++k) {
                                    uint32_t xi = x + k;
                                    float cv = r0[xi];
                                    std::array<float, 4> nv = {r0[xi - step], r0[xi + step], ru[xi],
                                                               rd[xi]};
                                    float mn = std::min({nv[0], nv[1], nv[2], nv[3]});
                                    float mx = std::max({nv[0], nv[1], nv[2], nv[3]});
                                    float sp = std::max(mx - mn, 0.08f);
                                    if (cv > mx + 1.5f * sp || cv < mn - 1.5f * sp) {
                                        std::sort(nv.begin(), nv.end());
                                        dst[xi] = 0.5f * (nv[1] + nv[2]);
                                    } else {
                                        dst[xi] = cv;
                                    }
                                }
                            }
                        }
                    }
#endif
                    for (; x < x_end; ++x) {
                        float cv = r0[x];
                        std::array<float, 4> nv = {r0[x - step], r0[x + step], ru[x], rd[x]};
                        float mn = std::min({nv[0], nv[1], nv[2], nv[3]});
                        float mx = std::max({nv[0], nv[1], nv[2], nv[3]});
                        float sp = std::max(mx - mn, 0.08f);
                        if (cv > mx + 1.5f * sp || cv < mn - 1.5f * sp) {
                            std::sort(nv.begin(), nv.end());
                            dst[x] = 0.5f * (nv[1] + nv[2]);
                        } else {
                            dst[x] = cv;
                        }
                    }
                    for (uint32_t xr = x_end; xr < w; ++xr) {
                        dst[xr] = r0[xr];
                    }
                }
            });
            plane.swap(scratch0);
            plane_ptr = plane.data();
        }
    }

    FastFloatBuf rgb_buf(npix * 3U);
    if (raw.is_quad_bayer) {
        demosaicQuadBayerSnrAdaptive(plane_ptr, w, h, raw.cfa, profile.noise_model, cfg, pool,
                                     use_neon, scratch0, scratch1, rgb_buf.data());
    } else {
        demosaicBayerEdgeAwareFast(plane_ptr, w, h, raw.cfa, pool, use_neon, scratch0, scratch1,
                                   rgb_buf.data());
    }

    return finishLinearRgbInPlace(rgb_buf.data(), w, h, sat_ptr, profile, cfg, pool, scratch0,
                                  scratch1, scratch2, scratch3, scratch4, out_linear, out_srgb);
}

IqMetrics evaluateIqMetrics(const RgbImageU8& srgb) {
    IqMetrics m;
    if (!srgb.valid()) {
        return m;
    }
    const uint32_t w = srgb.width;
    const uint32_t h = srgb.height;
    const size_t npix = static_cast<size_t>(w) * h;

    TileWorkerPool& pool = TileWorkerPool::shared();
    const uint32_t nw = pool.threadCount();

    struct LumaAcc {
        std::array<uint64_t, 256> hist{};
        double sum_r = 0.0;
        double sum_g = 0.0;
        double sum_b = 0.0;
        uint64_t crushed = 0;
        uint64_t clipped = 0;
        double hi_chroma_sum = 0.0;
        uint64_t hi_chroma_cnt = 0;
    };
    std::vector<LumaAcc> accs(nw);
    FastFloatBuf luma(npix);
    const uint8_t* rgb_ptr = srgb.rgb.data();
    float* lum_ptr = luma.data();

    pool.parallelFor(0U, h, 32U, [&](uint32_t y0, uint32_t y1, uint32_t wid) {
        auto& a = accs[wid];
        size_t begin = static_cast<size_t>(y0) * w;
        size_t end = static_cast<size_t>(y1) * w;
        for (size_t i = begin; i < end; ++i) {
            float r = static_cast<float>(rgb_ptr[i * 3U + 0U]);
            float g = static_cast<float>(rgb_ptr[i * 3U + 1U]);
            float b = static_cast<float>(rgb_ptr[i * 3U + 2U]);
            a.sum_r += r;
            a.sum_g += g;
            a.sum_b += b;
            float y = 0.2126f * r + 0.7152f * g + 0.0722f * b;
            lum_ptr[i] = y;
            uint8_t bin = static_cast<uint8_t>(std::clamp(static_cast<int>(y + 0.5f), 0, 255));
            a.hist[bin]++;
            if (bin < 10U) a.crushed++;
            if (bin >= 253U) a.clipped++;
            if (y >= 238.0f && std::min({r, g, b}) >= 200.0f) {
                a.hi_chroma_sum += static_cast<double>(std::max({r, g, b}) - std::min({r, g, b}));
                a.hi_chroma_cnt++;
            }
        }
    });

    std::array<uint64_t, 256> hist{};
    double sum_r = 0.0;
    double sum_g = 0.0;
    double sum_b = 0.0;
    uint64_t crushed = 0;
    uint64_t clipped = 0;
    double hi_chroma_sum = 0.0;
    uint64_t hi_chroma_cnt = 0;
    for (const auto& a : accs) {
        for (size_t b = 0; b < 256; ++b) {
            hist[b] += a.hist[b];
        }
        sum_r += a.sum_r;
        sum_g += a.sum_g;
        sum_b += a.sum_b;
        crushed += a.crushed;
        clipped += a.clipped;
        hi_chroma_sum += a.hi_chroma_sum;
        hi_chroma_cnt += a.hi_chroma_cnt;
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

    struct EdgeAcc {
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
    };
    std::vector<EdgeAcc> eaccs(nw);

    if (h > 4U && w > 4U) {
        pool.parallelFor(2U, h - 2U, 32U, [&](uint32_t y0, uint32_t y1, uint32_t wid) {
            auto& e = eaccs[wid];
            for (uint32_t y = y0; y < y1; ++y) {
                const float* row = lum_ptr + static_cast<size_t>(y) * w;
                const float* rm1 = row - w;
                const float* rp1 = row + w;
                const float* rm2 = row - 2U * w;
                const float* rp2 = row + 2U * w;
                for (uint32_t x = 2U; x + 2U < w; ++x) {
                    float c = row[x];
                    float gx = row[x + 1U] - row[x - 1U];
                    float gy = rp1[x] - rm1[x];
                    float gmag2 = gx * gx + gy * gy;
                    float gmag = std::sqrt(gmag2);
                    e.grad_sum += gmag;
                    e.grad_cnt++;

                    if (gmag2 > 784.0f) {
                        float local_min = std::min({row[x - 2U], row[x + 2U], rm2[x], rp2[x]});
                        float local_max = std::max({row[x - 2U], row[x + 2U], rm2[x], rp2[x]});
                        float step_amp = std::max(local_max - local_min, 15.0f);
                        float over = std::max({0.0f, c - local_max, local_min - c});
                        e.overshoot_sum += static_cast<double>(over / step_amp);
                        e.edge_grad_sum += static_cast<double>(gmag);
                        e.edge_amp_sum += static_cast<double>(step_amp);
                        e.edge_cnt++;
                    } else if (gmag2 < 16.0f && c > 20.0f && c < 230.0f) {
                        float lap = std::abs(4.0f * c - row[x - 1U] - row[x + 1U] - rm1[x] - rp1[x]);
                        e.noise_var_sum += static_cast<double>(lap * lap) / 20.0;
                        e.flat_cnt++;
                    }

                    if (c < 75.0f) {
                        float hf = std::abs(2.0f * c - row[x - 1U] - row[x + 1U]) +
                                   std::abs(2.0f * c - rm1[x] - rp1[x]);
                        float mf = std::abs(2.0f * c - row[x - 2U] - row[x + 2U]) +
                                   std::abs(2.0f * c - rm2[x] - rp2[x]);
                        e.shadow_hf += hf;
                        e.shadow_mf += mf;
                        e.shadow_cnt++;
                    }
                }
            }
        });
    }

    EdgeAcc tot;
    for (const auto& e : eaccs) {
        tot.grad_sum += e.grad_sum;
        tot.grad_cnt += e.grad_cnt;
        tot.edge_grad_sum += e.edge_grad_sum;
        tot.edge_amp_sum += e.edge_amp_sum;
        tot.overshoot_sum += e.overshoot_sum;
        tot.edge_cnt += e.edge_cnt;
        tot.shadow_hf += e.shadow_hf;
        tot.shadow_mf += e.shadow_mf;
        tot.shadow_cnt += e.shadow_cnt;
        tot.noise_var_sum += e.noise_var_sum;
        tot.flat_cnt += e.flat_cnt;
    }

    m.edge_sharpness =
        tot.grad_cnt > 0 ? static_cast<float>(tot.grad_sum / static_cast<double>(tot.grad_cnt))
                         : 0.0f;
    m.mtf50_proxy = (tot.edge_cnt > 0 && tot.edge_amp_sum > 1e-3)
                        ? std::clamp(static_cast<float>(0.22 * (tot.edge_grad_sum / tot.edge_amp_sum)),
                                     0.0f, 0.50f)
                        : 0.0f;
    m.ee_overshoot_pct =
        tot.edge_cnt > 0
            ? 100.0f * static_cast<float>(tot.overshoot_sum / static_cast<double>(tot.edge_cnt))
            : 0.0f;
    m.hf_mf_shadow_ratio = tot.shadow_cnt > 0 && tot.shadow_mf > 1e-3
                               ? static_cast<float>(tot.shadow_hf / tot.shadow_mf)
                               : 0.0f;
    if (tot.flat_cnt > 0 && tot.noise_var_sum > 1e-6) {
        double sigma = std::sqrt(tot.noise_var_sum / static_cast<double>(tot.flat_cnt));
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
    static const std::array<float, 256> kSrgbEotfLut = []() {
        std::array<float, 256> lut{};
        for (size_t i = 0; i < 256U; ++i) {
            float c = static_cast<float>(i) / 255.0f;
            lut[i] = (c <= 0.04045f) ? (c / 12.92f) : std::pow((c + 0.055f) / 1.055f, 2.4f);
        }
        return lut;
    }();

    out_srgb->width = p3_img.width;
    out_srgb->height = p3_img.height;
    out_srgb->rgb.resize(p3_img.rgb.size());
    size_t npix = static_cast<size_t>(p3_img.width) * p3_img.height;
    for (size_t i = 0; i < npix; ++i) {
        Vec3f lin_p3 = {
            kSrgbEotfLut[p3_img.rgb[i * 3U + 0U]],
            kSrgbEotfLut[p3_img.rgb[i * 3U + 1U]],
            kSrgbEotfLut[p3_img.rgb[i * 3U + 2U]],
        };
        Vec3f lin_srgb = kP3ToSrgb.mul(lin_p3);
        out_srgb->rgb[i * 3U + 0U] =
            static_cast<uint8_t>(std::lround(srgbOetf(lin_srgb.x) * 255.0f));
        out_srgb->rgb[i * 3U + 1U] =
            static_cast<uint8_t>(std::lround(srgbOetf(lin_srgb.y) * 255.0f));
        out_srgb->rgb[i * 3U + 2U] =
            static_cast<uint8_t>(std::lround(srgbOetf(lin_srgb.z) * 255.0f));
    }
    return Status::Ok();
}

}
