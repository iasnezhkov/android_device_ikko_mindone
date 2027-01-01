/*
 * SPDX-FileCopyrightText: 2026 The LineageOS Project
 * SPDX-License-Identifier: Apache-2.0
 */

#include "mindone/cam/WronskiMfsr.h"
#include "mindone/cam/BurstAlignMerge.h"
#include "mindone/cam/TileWorkerPool.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>

#if defined(__aarch64__) || defined(_M_ARM64)
#include <arm_neon.h>
#endif

namespace mindone::cam {

namespace {

inline bool isAborted(const std::atomic<bool>* abort_flag) {
    return abort_flag != nullptr && abort_flag->load(std::memory_order_acquire);
}

float smoothstep(float e0, float e1, float x) {
    if (e1 <= e0) {
        return x >= e1 ? 1.0f : 0.0f;
    }
    float t = std::clamp((x - e0) / (e1 - e0), 0.0f, 1.0f);
    return t * t * (3.0f - 2.0f * t);
}

inline float sampleBilinear(const std::vector<float>& img, uint32_t w, uint32_t h, float fx,
                            float fy) {
    float cx = std::clamp(fx, 0.0f, static_cast<float>(w - 1U));
    float cy = std::clamp(fy, 0.0f, static_cast<float>(h - 1U));
    uint32_t x0 = static_cast<uint32_t>(cx);
    uint32_t y0 = static_cast<uint32_t>(cy);
    uint32_t x1 = std::min(x0 + 1U, w - 1U);
    uint32_t y1 = std::min(y0 + 1U, h - 1U);
    float tx = cx - static_cast<float>(x0);
    float ty = cy - static_cast<float>(y0);
    const size_t r0 = static_cast<size_t>(y0) * w;
    const size_t r1 = static_cast<size_t>(y1) * w;
    float p00 = img[r0 + x0];
    float p10 = img[r0 + x1];
    float p01 = img[r1 + x0];
    float p11 = img[r1 + x1];
    return (p00 * (1.0f - tx) + p10 * tx) * (1.0f - ty) +
           (p01 * (1.0f - tx) + p11 * tx) * ty;
}

const std::array<float, 1025>& expNegHalfLut() {
    static const std::array<float, 1025> kLut = []() {
        std::array<float, 1025> t{};
        for (size_t i = 0; i < t.size(); ++i) {
            const float m2 = (static_cast<float>(i) * 9.0f) / 1024.0f;
            t[i] = std::exp(-0.5f * m2);
        }
        return t;
    }();
    return kLut;
}

inline float fastExpNegHalf(float m2, const float* lut) {
    const float clamped = m2 > 0.0f ? m2 : 0.0f;
    const float pos = clamped * (1024.0f / 9.0f);
    const uint32_t idx = std::min<uint32_t>(static_cast<uint32_t>(pos), 1023U);
    const float frac = pos - static_cast<float>(idx);
    return lut[idx] + (lut[idx + 1U] - lut[idx]) * frac;
}

const std::array<float, 1025>& expNegLut() {
    static const std::array<float, 1025> kLut = []() {
        std::array<float, 1025> t{};
        for (size_t i = 0; i < t.size(); ++i) {
            const float x = (static_cast<float>(i) * 16.0f) / 1024.0f;
            t[i] = std::exp(-x);
        }
        return t;
    }();
    return kLut;
}

inline float fastExpNeg(float x, const float* lut) {
    if (x <= 0.0f) {
        return 1.0f;
    }
    if (x >= 16.0f) {
        return 0.0f;
    }
    const float pos = x * (1024.0f / 16.0f);
    const uint32_t idx = std::min<uint32_t>(static_cast<uint32_t>(pos), 1023U);
    const float frac = pos - static_cast<float>(idx);
    return lut[idx] + (lut[idx + 1U] - lut[idx]) * frac;
}

void buildNormalizedBayerAndLuma(const RawImage& raw, const SensorProfile& profile,
                                 const LinearIspConfig& cfg, float frame_ev_scale,
                                 TileWorkerPool& pool, std::vector<float>* bayer_norm,
                                 std::vector<float>* luma_full, std::vector<float>* sat_mask_out) {
    uint32_t w = raw.width;
    uint32_t h = raw.height;
    size_t npix = static_cast<size_t>(w) * h;
    bayer_norm->assign(npix, 0.0f);
    luma_full->assign(npix, 0.0f);
    if (sat_mask_out) {
        sat_mask_out->assign(npix, 0.0f);
    }

    float safe_ev =
        std::isfinite(frame_ev_scale) ? std::clamp(frame_ev_scale, 0.25f, 4.0f) : 1.0f;
    float ev_scale = std::pow(2.0f, cfg.exposure_ev_offset) * safe_ev;
    uint32_t full_w = std::max(raw.sensor_full_width, raw.sensor_crop_x + w);
    uint32_t full_h = std::max(raw.sensor_full_height, raw.sensor_crop_y + h);
    float inv_full_w = full_w > 1U ? 1.0f / static_cast<float>(full_w - 1U) : 0.0f;
    float inv_full_h = full_h > 1U ? 1.0f / static_cast<float>(full_h - 1U) : 0.0f;
    const LscTable& lsc = cfg.custom_lsc.valid() ? cfg.custom_lsc : profile.default_lsc;
    const bool do_lsc = cfg.enable_lsc && lsc.valid();

    float sat_lo = std::clamp(cfg.highlight_sat_threshold, 0.70f, 0.94f);
    float sat_hi = std::min(sat_lo + 0.08f, 0.97f);
    float inv_wl = 1.0f / std::max(raw.white_level, 1.0f);

    std::array<float, 4> bl_arr = raw.black_level;
    std::array<float, 4> inv_denom_arr{};
    std::array<float, 4> wb_ev_ch{};
    for (uint32_t ch = 0U; ch < 4U; ++ch) {
        inv_denom_arr[ch] = 1.0f / std::max(raw.white_level - bl_arr[ch], 1.0f);
        uint32_t color = (ch == 0U) ? 0U : (ch == 3U ? 2U : 1U);
        wb_ev_ch[ch] = cfg.wb_gains[color] * ev_scale;
    }

    const uint16_t* raw_pix = raw.pixels.data();
    float* bn_ptr = bayer_norm->data();
    float* sat_ptr = sat_mask_out ? sat_mask_out->data() : nullptr;

    auto runNorm = [&](uint32_t y_begin, uint32_t y_end, uint32_t) {
        for (uint32_t y = y_begin; y < y_end; ++y) {
            const uint32_t qy0 = y & ~1U;
            const uint32_t qy1 = std::min(qy0 + 1U, h - 1U);
            const float ny =
                std::clamp(static_cast<float>(raw.sensor_crop_y + y) * inv_full_h, 0.0f, 1.0f);
            const uint8_t ch_even = cfaChannelAt(raw.cfa, 0U, y);
            const uint8_t ch_odd = cfaChannelAt(raw.cfa, 1U, y);
            const size_t row_off = static_cast<size_t>(y) * w;
            const uint16_t* row_pix = raw_pix + row_off;
            const uint16_t* row_q0 = raw_pix + static_cast<size_t>(qy0) * w;
            const uint16_t* row_q1 = raw_pix + static_cast<size_t>(qy1) * w;
            float* bn_row = bn_ptr + row_off;
            float* sat_row = sat_ptr ? (sat_ptr + row_off) : nullptr;
            for (uint32_t x = 0; x < w; ++x) {
                if (sat_row) {
                    const uint32_t qx0 = x & ~1U;
                    const uint32_t qx1 = std::min(qx0 + 1U, w - 1U);
                    const uint16_t max_q = std::max(
                        std::max(row_q0[qx0], row_q0[qx1]),
                        std::max(row_q1[qx0], row_q1[qx1]));
                    sat_row[x] = smoothstep(sat_lo, sat_hi, static_cast<float>(max_q) * inv_wl);
                }
                const uint8_t quad_ch = (x & 1U) ? ch_odd : ch_even;
                float v = (static_cast<float>(row_pix[x]) - bl_arr[quad_ch]) * inv_denom_arr[quad_ch];
                if (do_lsc) {
                    const float nx = std::clamp(
                        static_cast<float>(raw.sensor_crop_x + x) * inv_full_w, 0.0f, 1.0f);
                    v *= lsc.sample(nx, ny, quad_ch);
                }
                bn_row[x] = std::clamp(v * wb_ev_ch[quad_ch], -0.25f, 3.0f);
            }
        }
    };
    if (h >= 64U) {
        pool.parallelFor(0U, h, 32U, runNorm);
    } else {
        runNorm(0U, h, 0U);
    }

    float* luma_ptr = luma_full->data();
    auto runLuma = [&](uint32_t y_begin, uint32_t y_end, uint32_t) {
        for (uint32_t y = y_begin; y < y_end; ++y) {
            const uint32_t y_up = (y > 0U) ? (y - 1U) : 0U;
            const uint32_t y_dn = (y + 1U < h) ? (y + 1U) : (h - 1U);
            const float* row_c = bn_ptr + static_cast<size_t>(y) * w;
            const float* row_u = bn_ptr + static_cast<size_t>(y_up) * w;
            const float* row_d = bn_ptr + static_cast<size_t>(y_dn) * w;
            float* l_row = luma_ptr + static_cast<size_t>(y) * w;
            const bool even_is_green = (cfaColorAt(raw.cfa, 0U, y, false) == 1U);
            if (even_is_green) {
                l_row[0] = row_c[0];
                if (w > 1U) {
                    for (uint32_t x = 1U; x + 1U < w; x += 2U) {
                        l_row[x] = 0.25f * (row_c[x - 1U] + row_c[x + 1U] + row_u[x] + row_d[x]);
                        l_row[x + 1U] = row_c[x + 1U];
                    }
                    if ((w & 1U) == 0U) {
                        const uint32_t lx = w - 1U;
                        l_row[lx] = 0.25f * (row_c[lx - 1U] + row_c[lx] + row_u[lx] + row_d[lx]);
                    }
                }
            } else {
                const uint32_t x1 = (w > 1U) ? 1U : 0U;
                l_row[0] = 0.25f * (row_c[0] + row_c[x1] + row_u[0] + row_d[0]);
                for (uint32_t x = 1U; x + 1U < w; x += 2U) {
                    l_row[x] = row_c[x];
                    const uint32_t nx = x + 1U;
                    const uint32_t nx_r = (nx + 1U < w) ? (nx + 1U) : nx;
                    l_row[nx] = 0.25f * (row_c[nx - 1U] + row_c[nx_r] + row_u[nx] + row_d[nx]);
                }
                if ((w & 1U) == 0U && w > 1U) {
                    l_row[w - 1U] = row_c[w - 1U];
                }
            }
        }
    };
    if (h >= 64U) {
        pool.parallelFor(0U, h, 32U, runLuma);
    } else {
        runLuma(0U, h, 0U);
    }
}

std::vector<float> smooth3x3(const std::vector<float>& src, uint32_t w, uint32_t h,
                             TileWorkerPool& pool) {
    std::vector<float> dst(src.size(), 0.0f);
    const float* sptr = src.data();
    float* dptr = dst.data();
    auto runRows = [&](uint32_t y_begin, uint32_t y_end, uint32_t) {
        for (uint32_t y = y_begin; y < y_end; ++y) {
            const uint32_t y_u = (y > 0U) ? (y - 1U) : 0U;
            const uint32_t y_d = (y + 1U < h) ? (y + 1U) : (h - 1U);
            const float* ru = sptr + static_cast<size_t>(y_u) * w;
            const float* rc = sptr + static_cast<size_t>(y) * w;
            const float* rd = sptr + static_cast<size_t>(y_d) * w;
            float* out = dptr + static_cast<size_t>(y) * w;
            const uint32_t x1 = (w > 1U) ? 1U : 0U;
            out[0] = (ru[0] + 2.0f * ru[0] + ru[x1] + 2.0f * rc[0] + 4.0f * rc[0] +
                      2.0f * rc[x1] + rd[0] + 2.0f * rd[0] + rd[x1]) *
                     (1.0f / 16.0f);
            for (uint32_t x = 1U; x + 1U < w; ++x) {
                out[x] = (ru[x - 1U] + 2.0f * ru[x] + ru[x + 1U] + 2.0f * rc[x - 1U] +
                          4.0f * rc[x] + 2.0f * rc[x + 1U] + rd[x - 1U] + 2.0f * rd[x] +
                          rd[x + 1U]) *
                         (1.0f / 16.0f);
            }
            if (w > 1U) {
                const uint32_t lx = w - 1U;
                out[lx] = (ru[lx - 1U] + 2.0f * ru[lx] + ru[lx] + 2.0f * rc[lx - 1U] +
                           4.0f * rc[lx] + 2.0f * rc[lx] + rd[lx - 1U] + 2.0f * rd[lx] + rd[lx]) *
                          (1.0f / 16.0f);
            }
        }
    };
    if (h >= 64U) {
        pool.parallelFor(0U, h, 32U, runRows);
    } else {
        runRows(0U, h, 0U);
    }
    return dst;
}

float fullLumaShiftCost(const std::vector<float>& ref_luma, const std::vector<float>& alt_luma,
                        uint32_t w, uint32_t h, float dx, float dy) {
    uint32_t margin = 6U;
    if (w <= margin * 2U || h <= margin * 2U) {
        return 0.0f;
    }
    const uint32_t step = std::max<uint32_t>(2U, std::min(w, h) / 128U);
    double sum = 0.0;
    uint64_t cnt = 0;
    for (uint32_t y = margin; y + margin < h; y += step) {
        for (uint32_t x = margin; x + margin < w; x += step) {
            float sx = static_cast<float>(x) + dx;
            float sy = static_cast<float>(y) + dy;
            if (sx < 1.0f || sx > static_cast<float>(w - 2U) || sy < 1.0f ||
                sy > static_cast<float>(h - 2U)) {
                continue;
            }
            sum += std::abs(sampleBilinear(alt_luma, w, h, sx, sy) -
                            ref_luma[static_cast<size_t>(y) * w + x]);
            cnt++;
        }
    }
    return cnt > 0 ? static_cast<float>(sum / static_cast<double>(cnt)) : 1e6f;
}

std::array<float, 2> estimateSubpixelShiftLk(const std::vector<float>& ref_luma,
                                             const std::vector<float>& ref_s1,
                                             const std::vector<float>& ref_s2,
                                             const std::vector<float>& alt_luma, uint32_t w,
                                             uint32_t h, float init_dx, float init_dy,
                                             uint32_t iterations, TileWorkerPool& pool) {
    const uint32_t step_x = (w > 320U) ? std::max<uint32_t>(1U, w / 256U) : 1U;
    const uint32_t step_y = (h > 320U) ? std::max<uint32_t>(1U, h / 256U) : 1U;

    auto runPass = [&](const std::vector<float>& r_img, const std::vector<float>& a_img,
                       float dx, float dy, uint32_t iters) -> std::array<float, 2> {
        uint32_t margin = 4U;
        if (w <= margin * 2U + 4U || h <= margin * 2U + 4U) {
            return {dx, dy};
        }
        for (uint32_t it = 0; it < iters; ++it) {
            double a00 = 0.0;
            double a01 = 0.0;
            double a11 = 0.0;
            double b0 = 0.0;
            double b1 = 0.0;
            for (uint32_t y = margin; y + margin < h; y += step_y) {
                for (uint32_t x = margin; x + margin < w; x += step_x) {
                    float sx = static_cast<float>(x) + dx;
                    float sy = static_cast<float>(y) + dy;
                    if (sx < 2.0f || sx > static_cast<float>(w - 3U) || sy < 2.0f ||
                        sy > static_cast<float>(h - 3U)) {
                        continue;
                    }
                    float rgx = 0.5f * (r_img[static_cast<size_t>(y) * w + (x + 1U)] -
                                        r_img[static_cast<size_t>(y) * w + (x - 1U)]);
                    float rgy = 0.5f * (r_img[static_cast<size_t>(y + 1U) * w + x] -
                                        r_img[static_cast<size_t>(y - 1U) * w + x]);
                    float agx = 0.5f * (sampleBilinear(a_img, w, h, sx + 1.0f, sy) -
                                        sampleBilinear(a_img, w, h, sx - 1.0f, sy));
                    float agy = 0.5f * (sampleBilinear(a_img, w, h, sx, sy + 1.0f) -
                                        sampleBilinear(a_img, w, h, sx, sy - 1.0f));
                    float gx = 0.5f * (rgx + agx);
                    float gy = 0.5f * (rgy + agy);
                    float err = sampleBilinear(a_img, w, h, sx, sy) -
                                r_img[static_cast<size_t>(y) * w + x];
                    a00 += static_cast<double>(gx * gx);
                    a01 += static_cast<double>(gx * gy);
                    a11 += static_cast<double>(gy * gy);
                    b0 += static_cast<double>(gx * err);
                    b1 += static_cast<double>(gy * err);
                }
            }
            double det = a00 * a11 - a01 * a01;
            if (det < 1e-8) {
                break;
            }
            float step_dx = static_cast<float>(-(a11 * b0 - a01 * b1) / det);
            float step_dy = static_cast<float>(-(-a01 * b0 + a00 * b1) / det);
            step_dx = std::clamp(step_dx, -1.0f, 1.0f);
            step_dy = std::clamp(step_dy, -1.0f, 1.0f);
            dx += step_dx;
            dy += step_dy;
            if (std::hypot(step_dx, step_dy) < 1e-3f) {
                break;
            }
        }
        return {dx, dy};
    };

    auto a_s1 = smooth3x3(alt_luma, w, h, pool);
    auto a_s2 = smooth3x3(a_s1, w, h, pool);
    auto p1 = runPass(ref_s2, a_s2, init_dx, init_dy, std::max(3U, iterations));
    auto p2 = runPass(ref_s1, a_s1, p1[0], p1[1], std::max(3U, iterations));
    return runPass(ref_luma, alt_luma, p2[0], p2[1], iterations);
}

struct InvCov2x2 {
    float o00 = 1.0f;
    float o01 = 0.0f;
    float o11 = 1.0f;
};

void computeStructureKernels(const std::vector<float>& ref_luma, uint32_t w, uint32_t h,
                             const WronskiMfsrConfig& cfg, TileWorkerPool& pool,
                             std::vector<InvCov2x2>* out_kernels,
                             std::vector<float>* out_local_var) {
    size_t npix = static_cast<size_t>(w) * h;
    std::vector<float> jxx(npix, 0.0f);
    std::vector<float> jxy(npix, 0.0f);
    std::vector<float> jyy(npix, 0.0f);
    out_local_var->assign(npix, 0.0f);

    const float* luma_ptr = ref_luma.data();
    float* jxx_ptr = jxx.data();
    float* jxy_ptr = jxy.data();
    float* jyy_ptr = jyy.data();
    float* lvar_ptr = out_local_var->data();

    auto runGrad = [&](uint32_t y_begin, uint32_t y_end, uint32_t) {
        for (uint32_t y = y_begin; y < y_end; ++y) {
            const uint32_t yu = (y > 0U) ? (y - 1U) : 0U;
            const uint32_t yd = (y + 1U < h) ? (y + 1U) : (h - 1U);
            const float* ru = luma_ptr + static_cast<size_t>(yu) * w;
            const float* rc = luma_ptr + static_cast<size_t>(y) * w;
            const float* rd = luma_ptr + static_cast<size_t>(yd) * w;
            const size_t row_off = static_cast<size_t>(y) * w;
            for (uint32_t x = 0; x < w; ++x) {
                const uint32_t xl = (x > 0U) ? (x - 1U) : 0U;
                const uint32_t xr = (x + 1U < w) ? (x + 1U) : (w - 1U);
                const float gx = 0.5f * (rc[xr] - rc[xl]);
                const float gy = 0.5f * (rd[x] - ru[x]);
                const size_t idx = row_off + x;
                jxx_ptr[idx] = gx * gx;
                jxy_ptr[idx] = gx * gy;
                jyy_ptr[idx] = gy * gy;

                const float v00 = ru[xl], v01 = ru[x], v02 = ru[xr];
                const float v10 = rc[xl], v11 = rc[x], v12 = rc[xr];
                const float v20 = rd[xl], v21 = rd[x], v22 = rd[xr];
                const float mean =
                    (v00 + v01 + v02 + v10 + v11 + v12 + v20 + v21 + v22) * (1.0f / 9.0f);
                const float sq = v00 * v00 + v01 * v01 + v02 * v02 + v10 * v10 + v11 * v11 +
                                 v12 * v12 + v20 * v20 + v21 * v21 + v22 * v22;
                lvar_ptr[idx] = std::max(sq * (1.0f / 9.0f) - mean * mean, 0.0f);
            }
        }
    };
    if (h >= 64U) {
        pool.parallelFor(0U, h, 32U, runGrad);
    } else {
        runGrad(0U, h, 0U);
    }

    out_kernels->resize(npix);
    InvCov2x2* kern_ptr = out_kernels->data();
    float k_det = std::isfinite(cfg.k_detail) ? std::clamp(cfg.k_detail, 0.1f, 4.0f) : 0.35f;
    float k_str = std::isfinite(cfg.k_stretch) ? std::clamp(cfg.k_stretch, 0.1f, 6.0f) : 1.0f;
    float k_den = std::isfinite(cfg.k_denoise) ? std::clamp(cfg.k_denoise, 0.1f, 6.0f) : 1.0f;
    float var_detail = std::max(k_det * k_det, 0.02f);
    float var_stretch = std::max(k_str * k_str, var_detail);
    float var_denoise = std::max(k_den * k_den, var_detail);

    auto runTensor = [&](uint32_t y_begin, uint32_t y_end, uint32_t) {
        for (uint32_t y = y_begin; y < y_end; ++y) {
            const uint32_t yu = (y > 0U) ? (y - 1U) : 0U;
            const uint32_t yd = (y + 1U < h) ? (y + 1U) : (h - 1U);
            const size_t ou = static_cast<size_t>(yu) * w;
            const size_t oc = static_cast<size_t>(y) * w;
            const size_t od = static_cast<size_t>(yd) * w;
            for (uint32_t x = 0; x < w; ++x) {
                const uint32_t xl = (x > 0U) ? (x - 1U) : 0U;
                const uint32_t xr = (x + 1U < w) ? (x + 1U) : (w - 1U);
                auto blur3 = [&](const float* p) -> float {
                    return (p[ou + xl] + 2.0f * p[ou + x] + p[ou + xr] +
                            2.0f * p[oc + xl] + 4.0f * p[oc + x] + 2.0f * p[oc + xr] +
                            p[od + xl] + 2.0f * p[od + x] + p[od + xr]) *
                           (1.0f / 16.0f);
                };
                const float sxx = blur3(jxx_ptr);
                const float sxy = blur3(jxy_ptr);
                const float syy = blur3(jyy_ptr);

                const float tr = sxx + syy;
                const float diff = sxx - syy;
                const float disc = std::sqrt(diff * diff + 4.0f * sxy * sxy);
                const float lam1 = 0.5f * (tr + disc);
                const float lam2 = 0.5f * std::max(tr - disc, 0.0f);
                const float aniso =
                    (lam1 + lam2 > 1e-6f) ? ((lam1 - lam2) / (lam1 + lam2 + 1e-5f)) : 0.0f;
                const float edge_strength = smoothstep(0.0005f, 0.015f, lam1);
                const float a = aniso * edge_strength;

                float c2 = 1.0f;
                float s2 = 0.0f;
                float cs = 0.0f;
                if (disc > 1e-12f) {
                    const float inv_disc = 1.0f / disc;
                    const float cos2t = diff * inv_disc;
                    c2 = 0.5f * (1.0f + cos2t);
                    s2 = 0.5f * (1.0f - cos2t);
                    cs = sxy * inv_disc;
                }

                const float v_perp = var_denoise * (1.0f - a) + var_detail * a;
                const float v_para = var_denoise * (1.0f - a) + var_stretch * a;
                const float inv_perp = 1.0f / v_perp;
                const float inv_para = 1.0f / v_para;

                InvCov2x2 k;
                k.o00 = inv_perp * c2 + inv_para * s2;
                k.o01 = (inv_perp - inv_para) * cs;
                k.o11 = inv_perp * s2 + inv_para * c2;
                kern_ptr[oc + x] = k;
            }
        }
    };
    if (h >= 64U) {
        pool.parallelFor(0U, h, 32U, runTensor);
    } else {
        runTensor(0U, h, 0U);
    }
}

}

Status computeEvenBayerRoi(uint32_t src_w, uint32_t src_h, const std::array<float, 4>& norm_crop,
                           uint32_t border_margin_px, BayerRoiCropResult* out_crop) {
    if (!out_crop || src_w < 8U || src_h < 8U) {
        return Status::Error(ErrorCode::InvalidArgument, "invalid source dimensions for Bayer ROI");
    }
    const uint32_t even_w = src_w & ~1U;
    const uint32_t even_h = src_h & ~1U;
    if (even_w < 8U || even_h < 8U) {
        return Status::Error(ErrorCode::InvalidArgument, "source too small for Bayer ROI");
    }

    const float sw = static_cast<float>(src_w);
    const float sh = static_cast<float>(src_h);
    const float nx = std::isfinite(norm_crop[0]) ? std::clamp(norm_crop[0], 0.0f, 0.999f) : 0.0f;
    const float ny = std::isfinite(norm_crop[1]) ? std::clamp(norm_crop[1], 0.0f, 0.999f) : 0.0f;
    const float nw =
        std::isfinite(norm_crop[2]) ? std::clamp(norm_crop[2], 1e-4f, 1.0f - nx) : (1.0f - nx);
    const float nh =
        std::isfinite(norm_crop[3]) ? std::clamp(norm_crop[3], 1e-4f, 1.0f - ny) : (1.0f - ny);

    const float bx0 = nx * sw;
    const float by0 = ny * sh;
    const float bw = std::clamp(nw * sw, 1.0f, sw - bx0);
    const float bh = std::clamp(nh * sh, 1.0f, sh - by0);
    const float bx1 = std::min(bx0 + bw, sw);
    const float by1 = std::min(by0 + bh, sh);

    const uint32_t eff_margin = std::min<uint32_t>(border_margin_px, std::min(src_w, src_h) / 8U);
    const float fm = static_cast<float>(eff_margin);
    const uint32_t mx0 = static_cast<uint32_t>(std::max(0.0f, std::floor(bx0) - fm));
    const uint32_t my0 = static_cast<uint32_t>(std::max(0.0f, std::floor(by0) - fm));
    const uint32_t mx1 = static_cast<uint32_t>(std::min(sw, std::ceil(bx1) + fm));
    const uint32_t my1 = static_cast<uint32_t>(std::min(sh, std::ceil(by1) + fm));

    uint32_t rx0 = mx0 & ~1U;
    uint32_t ry0 = my0 & ~1U;
    uint32_t rx1 = std::min(even_w, (mx1 + 1U) & ~1U);
    uint32_t ry1 = std::min(even_h, (my1 + 1U) & ~1U);

    if (rx1 <= rx0 + 2U) {
        rx0 = (rx0 >= 4U) ? (rx0 - 4U) : 0U;
        rx1 = std::min(even_w, rx0 + 4U);
    }
    if (ry1 <= ry0 + 2U) {
        ry0 = (ry0 >= 4U) ? (ry0 - 4U) : 0U;
        ry1 = std::min(even_h, ry0 + 4U);
    }
    const uint32_t rw = rx1 - rx0;
    const uint32_t rh = ry1 - ry0;
    if (rw < 4U || rh < 4U || (rw & 1U) != 0U || (rh & 1U) != 0U) {
        return Status::Error(ErrorCode::InvalidArgument, "degenerate even Bayer ROI");
    }

    const float frw = static_cast<float>(rw);
    const float frh = static_cast<float>(rh);
    const float rnx = std::clamp((bx0 - static_cast<float>(rx0)) / frw, 0.0f, 0.999f);
    const float rny = std::clamp((by0 - static_cast<float>(ry0)) / frh, 0.0f, 0.999f);
    const float rnw = std::clamp(bw / frw, 1e-4f, 1.0f - rnx);
    const float rnh = std::clamp(bh / frh, 1e-4f, 1.0f - rny);

    out_crop->roi = {rx0, ry0, rw, rh};
    out_crop->remapped_norm_crop = {rnx, rny, rnw, rnh};
    return Status::Ok();
}

Status cropBayerRawRoi(const RawImage& src, const Rect& roi, RawImage* out_cropped) {
    const bool has_unpacked = src.hasUnpackedRaw16();
    const bool has_packed = !has_unpacked && src.hasPackedMtkRaw10();
    if (!out_cropped || out_cropped == &src || (!has_unpacked && !has_packed) ||
        src.is_quad_bayer) {
        return Status::Error(ErrorCode::InvalidArgument, "invalid source RawImage for Bayer crop");
    }
    if ((roi.x & 1U) != 0U || (roi.y & 1U) != 0U || (roi.width & 1U) != 0U ||
        (roi.height & 1U) != 0U || roi.width < 4U || roi.height < 4U ||
        roi.x > src.width || roi.y > src.height || roi.width > src.width - roi.x ||
        roi.height > src.height - roi.y) {
        return Status::Error(ErrorCode::InvalidArgument, "invalid even-aligned Bayer ROI");
    }

    const uint32_t base_full_w =
        src.sensor_full_width >= src.width ? src.sensor_full_width : src.width;
    const uint32_t base_full_h =
        src.sensor_full_height >= src.height ? src.sensor_full_height : src.height;

    RawImage cropped;
    cropped.width = roi.width;
    cropped.height = roi.height;
    cropped.sensor_crop_x = src.sensor_crop_x + roi.x;
    cropped.sensor_crop_y = src.sensor_crop_y + roi.y;
    cropped.sensor_full_width = std::max(base_full_w, cropped.sensor_crop_x + roi.width);
    cropped.sensor_full_height = std::max(base_full_h, cropped.sensor_crop_y + roi.height);
    cropped.bit_depth = src.bit_depth;
    cropped.cfa = src.cfa;
    cropped.is_quad_bayer = false;
    cropped.black_level = src.black_level;
    cropped.white_level = src.white_level;

    std::vector<uint16_t> cropped_pixels(static_cast<size_t>(roi.width) * roi.height);
    if (has_unpacked) {
        const size_t row_bytes = static_cast<size_t>(roi.width) * sizeof(uint16_t);
        for (uint32_t y = 0; y < roi.height; ++y) {
            const uint16_t* srow =
                src.pixels.data() + static_cast<size_t>(roi.y + y) * src.width + roi.x;
            uint16_t* drow = cropped_pixels.data() + static_cast<size_t>(y) * roi.width;
            std::memcpy(drow, srow, row_bytes);
        }
    } else {
        RawImage::ScopedCpuReadSync cpu_sync(&src);
        const size_t min_stride = static_cast<size_t>(src.width / 4U) * 5U;
        const size_t stride =
            src.packed_stride_bytes > 0U ? static_cast<size_t>(src.packed_stride_bytes) : min_stride;
        const uint8_t* base = src.packedData();
        const uint32_t lead = (roi.x & 3U) ? (4U - (roi.x & 3U)) : 0U;
        auto unpackRows = [&](uint32_t y_begin, uint32_t y_end, uint32_t) {
            for (uint32_t y = y_begin; y < y_end; ++y) {
                const uint8_t* srow = base + static_cast<size_t>(roi.y + y) * stride;
                uint16_t* drow = cropped_pixels.data() + static_cast<size_t>(y) * roi.width;
                uint32_t dx = 0U;
                const uint32_t lead_n = std::min(lead, roi.width);
                for (; dx < lead_n; ++dx) {
                    const uint32_t sx = roi.x + dx;
                    const size_t boff = static_cast<size_t>(sx >> 2U) * 5U;
                    const uint32_t sub = sx & 3U;
                    const uint64_t w5 = static_cast<uint64_t>(srow[boff + 0U]) |
                                        (static_cast<uint64_t>(srow[boff + 1U]) << 8U) |
                                        (static_cast<uint64_t>(srow[boff + 2U]) << 16U) |
                                        (static_cast<uint64_t>(srow[boff + 3U]) << 24U) |
                                        (static_cast<uint64_t>(srow[boff + 4U]) << 32U);
                    drow[dx] = static_cast<uint16_t>((w5 >> (sub * 10U)) & 0x03FFU);
                }
                const uint8_t* p = srow + static_cast<size_t>((roi.x + dx) >> 2U) * 5U;
                for (; dx + 4U <= roi.width; dx += 4U, p += 5U) {
                    const uint16_t b0 = p[0];
                    const uint16_t b1 = p[1];
                    const uint16_t b2 = p[2];
                    const uint16_t b3 = p[3];
                    const uint16_t b4 = p[4];
                    drow[dx + 0U] = static_cast<uint16_t>(b0 | ((b1 & 0x03U) << 8U));
                    drow[dx + 1U] = static_cast<uint16_t>((b1 >> 2U) | ((b2 & 0x0FU) << 6U));
                    drow[dx + 2U] = static_cast<uint16_t>((b2 >> 4U) | ((b3 & 0x3FU) << 4U));
                    drow[dx + 3U] = static_cast<uint16_t>((b3 >> 6U) | (b4 << 2U));
                }
                for (; dx < roi.width; ++dx) {
                    const uint32_t sx = roi.x + dx;
                    const size_t boff = static_cast<size_t>(sx >> 2U) * 5U;
                    const uint32_t sub = sx & 3U;
                    const uint64_t w5 = static_cast<uint64_t>(srow[boff + 0U]) |
                                        (static_cast<uint64_t>(srow[boff + 1U]) << 8U) |
                                        (static_cast<uint64_t>(srow[boff + 2U]) << 16U) |
                                        (static_cast<uint64_t>(srow[boff + 3U]) << 24U) |
                                        (static_cast<uint64_t>(srow[boff + 4U]) << 32U);
                    drow[dx] = static_cast<uint16_t>((w5 >> (sub * 10U)) & 0x03FFU);
                }
            }
        };
        if (roi.height >= 128U) {
            TileWorkerPool::sharedBackground().parallelFor(0U, roi.height, 64U, unpackRows);
        } else {
            unpackRows(0U, roi.height, 0U);
        }
    }
    cropped.pixels = std::move(cropped_pixels);
    *out_cropped = std::move(cropped);
    return Status::Ok();
}

Status runWronskiMfsr(const std::vector<RawImage>& burst, const SensorProfile& profile,
                      const LinearIspConfig& isp_cfg, const WronskiMfsrConfig& mfsr_cfg,
                      WronskiMfsrResult* out_result, const std::atomic<bool>* abort_flag) {
    if (!out_result || burst.empty()) {
        return Status::Error(ErrorCode::InvalidArgument, "invalid MFSR burst input");
    }
    if (isAborted(abort_flag)) {
        return Status::Error(ErrorCode::InvalidState, "MFSR aborted");
    }
    const RawImage& first = burst[0];
    if (!first.hasUnpackedRaw16() || first.is_quad_bayer || !std::isfinite(mfsr_cfg.scale) ||
        mfsr_cfg.scale < 1.0f || mfsr_cfg.scale > 4.0f) {
        return Status::Error(ErrorCode::InvalidArgument,
                             "invalid MFSR dimensions, scale, or quad-bayer input");
    }
    for (size_t i = 1; i < burst.size(); ++i) {
        if (!burst[i].hasUnpackedRaw16() || burst[i].is_quad_bayer ||
            burst[i].width != first.width || burst[i].height != first.height) {
            return Status::Error(ErrorCode::InvalidArgument, "mismatched MFSR burst frames");
        }
    }

    uint32_t ref_idx = 0;
    if (mfsr_cfg.ref_frame_index >= 0 &&
        static_cast<size_t>(mfsr_cfg.ref_frame_index) < burst.size()) {
        ref_idx = static_cast<uint32_t>(mfsr_cfg.ref_frame_index);
    } else {
        ref_idx = selectSharpestReferenceFrame(burst);
    }

    uint32_t w = first.width;
    uint32_t h = first.height;
    size_t nframes = burst.size();
    uint32_t out_w = static_cast<uint32_t>(std::lround(static_cast<float>(w) * mfsr_cfg.scale));
    uint32_t out_h = static_cast<uint32_t>(std::lround(static_cast<float>(h) * mfsr_cfg.scale));
    out_w = std::max(out_w, 4U);
    out_h = std::max(out_h, 4U);

    TileWorkerPool& pool = TileWorkerPool::sharedBackground();
    std::vector<std::vector<float>> bayers(nframes);
    std::vector<std::vector<float>> lumas(nframes);
    std::vector<float> ref_sat_mask;
    for (size_t i = 0; i < nframes; ++i) {
        if (isAborted(abort_flag)) {
            return Status::Error(ErrorCode::InvalidState, "MFSR aborted");
        }
        const float ev_sc = (i < mfsr_cfg.frame_ev_scales.size()) ? mfsr_cfg.frame_ev_scales[i]
                                                                  : 1.0f;
        buildNormalizedBayerAndLuma(burst[i], profile, isp_cfg, ev_sc, pool, &bayers[i], &lumas[i],
                                    i == ref_idx ? &ref_sat_mask : nullptr);
    }

    std::vector<float> ref_s1;
    std::vector<float> ref_s2;
    std::vector<float> rq;
    const uint32_t qw = w / 2U;
    const uint32_t qh = h / 2U;

    std::vector<std::array<float, 2>> shifts(nframes, {0.0f, 0.0f});
    for (size_t i = 0; i < nframes; ++i) {
        if (isAborted(abort_flag)) {
            return Status::Error(ErrorCode::InvalidState, "MFSR aborted");
        }
        if (i == ref_idx) {
            shifts[i] = {0.0f, 0.0f};
            continue;
        }
        if (mfsr_cfg.use_provided_shifts && i < mfsr_cfg.provided_shifts_px.size()) {
            const auto& ps = mfsr_cfg.provided_shifts_px[i];
            if (!std::isfinite(ps[0]) || !std::isfinite(ps[1])) {
                return Status::Error(ErrorCode::InvalidArgument, "non-finite MFSR shift");
            }
            shifts[i] = ps;
            continue;
        }
        if (ref_s1.empty()) {
            ref_s1 = smooth3x3(lumas[ref_idx], w, h, pool);
            ref_s2 = smooth3x3(ref_s1, w, h, pool);
        }
        float init_dx = 0.0f;
        float init_dy = 0.0f;
        if (w >= 32U && h >= 32U) {
            auto downsample2x = [&](const std::vector<float>& src_l, std::vector<float>* dst_q) {
                dst_q->resize(static_cast<size_t>(qw) * qh);
                const float* sp = src_l.data();
                float* dp = dst_q->data();
                auto runDs = [&](uint32_t y_b, uint32_t y_e, uint32_t) {
                    for (uint32_t y = y_b; y < y_e; ++y) {
                        const float* r0 = sp + static_cast<size_t>(y * 2U) * w;
                        const float* r1 = sp + static_cast<size_t>(y * 2U + 1U) * w;
                        float* dr = dp + static_cast<size_t>(y) * qw;
                        for (uint32_t x = 0; x < qw; ++x) {
                            const uint32_t sx = x * 2U;
                            dr[x] = 0.25f * (r0[sx] + r0[sx + 1U] + r1[sx] + r1[sx + 1U]);
                        }
                    }
                };
                if (qh >= 64U) {
                    pool.parallelFor(0U, qh, 32U, runDs);
                } else {
                    runDs(0U, qh, 0U);
                }
            };
            if (rq.empty()) {
                downsample2x(lumas[ref_idx], &rq);
            }
            std::vector<float> aq;
            downsample2x(lumas[i], &aq);
            BurstAlignConfig acfg;
            acfg.pyramid_levels = 4;
            acfg.search_radius = 4;
            TileMotionField field;
            if (alignFramePyramid(rq, aq, qw, qh, acfg, &field).ok() && !field.shifts.empty()) {
                double sx = 0.0;
                double sy = 0.0;
                for (const auto& s : field.shifts) {
                    sx += s.dx;
                    sy += s.dy;
                }
                float cand_dx =
                    static_cast<float>(2.0 * sx / static_cast<double>(field.shifts.size()));
                float cand_dy =
                    static_cast<float>(2.0 * sy / static_cast<double>(field.shifts.size()));
                float cost_zero = fullLumaShiftCost(lumas[ref_idx], lumas[i], w, h, 0.0f, 0.0f);
                float cost_cand =
                    fullLumaShiftCost(lumas[ref_idx], lumas[i], w, h, cand_dx, cand_dy);
                if (cost_cand < cost_zero) {
                    init_dx = cand_dx;
                    init_dy = cand_dy;
                }
            }
        }
        shifts[i] = estimateSubpixelShiftLk(lumas[ref_idx], ref_s1, ref_s2, lumas[i], w, h, init_dx,
                                            init_dy, std::clamp(mfsr_cfg.lk_iterations, 1U, 12U),
                                            pool);
    }
    ref_s1.clear();
    ref_s1.shrink_to_fit();
    ref_s2.clear();
    ref_s2.shrink_to_fit();
    rq.clear();
    rq.shrink_to_fit();

    if (isAborted(abort_flag)) {
        return Status::Error(ErrorCode::InvalidState, "MFSR aborted");
    }

    std::vector<InvCov2x2> kernels;
    std::vector<float> local_var;
    computeStructureKernels(lumas[ref_idx], w, h, mfsr_cfg, pool, &kernels, &local_var);

    if (isAborted(abort_flag)) {
        return Status::Error(ErrorCode::InvalidState, "MFSR aborted");
    }

    size_t out_npix = static_cast<size_t>(out_w) * out_h;
    out_result->linear_camera_rgb.width = out_w;
    out_result->linear_camera_rgb.height = out_h;
    out_result->linear_camera_rgb.rgb.assign(out_npix * 3U, 0.0f);
    out_result->sat_mask.assign(out_npix, 0.0f);

    float inv_scale = 1.0f / mfsr_cfg.scale;
    float k_det = std::isfinite(mfsr_cfg.k_detail) ? std::clamp(mfsr_cfg.k_detail, 0.1f, 4.0f)
                                                   : 0.35f;
    float k_str = std::isfinite(mfsr_cfg.k_stretch) ? std::clamp(mfsr_cfg.k_stretch, 0.1f, 6.0f)
                                                    : 1.0f;
    float k_den = std::isfinite(mfsr_cfg.k_denoise) ? std::clamp(mfsr_cfg.k_denoise, 0.1f, 6.0f)
                                                    : 1.0f;
    float max_sigma = std::max({k_str, k_den, k_det});
    int32_t splat_r =
        std::clamp(static_cast<int32_t>(std::ceil(2.4f * max_sigma * mfsr_cfg.scale)), 2, 5);
    float rob_s =
        std::isfinite(mfsr_cfg.robustness_s) ? std::max(mfsr_cfg.robustness_s, 0.5f) : 2.0f;
    float rob_t =
        std::isfinite(mfsr_cfg.robustness_t) ? std::max(mfsr_cfg.robustness_t, 0.5f) : 2.0f;
    const float inv_rob_t = 1.0f / rob_t;
    const float* exp_lut = expNegHalfLut().data();
    const float* exp_rob_lut = expNegLut().data();
    const float nm_g = std::max(isp_cfg.analog_gain, 1.0f);
    const float nm_temp_scale = std::exp(
        profile.noise_model.temp_dark_current_k * std::max(isp_cfg.sensor_temp_c - 25.0f, 0.0f));
    const float nm_read_var =
        profile.noise_model.read_noise_var_base * nm_g * nm_g * nm_temp_scale;
    const float nm_shot_slope = profile.noise_model.shot_noise_slope * nm_g;

    const uint32_t nworkers = std::max(1U, pool.threadCount());
    std::vector<double> worker_rob_sum(nworkers, 0.0);
    std::vector<uint64_t> worker_rob_cnt(nworkers, 0ULL);
    std::atomic<bool> band_aborted{false};

    auto runBand = [&](uint32_t oy_begin, uint32_t oy_end, uint32_t wid) {
        if (isAborted(abort_flag) || band_aborted.load(std::memory_order_relaxed)) {
            band_aborted.store(true, std::memory_order_release);
            return;
        }
        const uint32_t band_h = oy_end - oy_begin;
        const size_t band_plane = static_cast<size_t>(band_h) * out_w;
        std::array<std::vector<float>, 3> band_num;
        std::array<std::vector<float>, 3> band_den;
        for (uint32_t c = 0U; c < 3U; ++c) {
            band_num[c].assign(band_plane, 0.0f);
            band_den[c].assign(band_plane, 0.0f);
        }
        double local_rob_sum = 0.0;
        uint64_t local_rob_cnt = 0ULL;

        for (size_t fi = 0; fi < nframes; ++fi) {
            if (isAborted(abort_flag)) {
                band_aborted.store(true, std::memory_order_release);
                return;
            }
            const float dx = shifts[fi][0];
            const float dy = shifts[fi][1];
            const auto& bayer = bayers[fi];
            const auto& luma = lumas[fi];
            const CfaPattern cfa = burst[fi].cfa;

            const int32_t y_min = std::max<int32_t>(
                0, static_cast<int32_t>(std::floor(
                       dy + (static_cast<float>(static_cast<int32_t>(oy_begin) - splat_r) - 1.0f) *
                                inv_scale)));
            const int32_t y_max = std::min<int32_t>(
                static_cast<int32_t>(h) - 1,
                static_cast<int32_t>(std::ceil(
                    dy + (static_cast<float>(static_cast<int32_t>(oy_end) + splat_r) + 1.0f) *
                             inv_scale)));

            for (int32_t yi = y_min; yi <= y_max; ++yi) {
                const uint32_t y = static_cast<uint32_t>(yi);
                const float ref_y = static_cast<float>(y) - dy;
                if (!std::isfinite(ref_y) || ref_y < -1.0f || ref_y > static_cast<float>(h)) {
                    continue;
                }
                const float cy_out = ref_y * mfsr_cfg.scale;
                const int32_t oy_center = static_cast<int32_t>(std::floor(cy_out + 0.5f));
                const int32_t oy0 =
                    std::max<int32_t>(static_cast<int32_t>(oy_begin), oy_center - splat_r);
                const int32_t oy1 =
                    std::min<int32_t>(static_cast<int32_t>(oy_end) - 1, oy_center + splat_r);
                if (oy0 > oy1) {
                    continue;
                }
                const bool center_in_band = (oy_center >= static_cast<int32_t>(oy_begin) &&
                                             oy_center < static_cast<int32_t>(oy_end));
                const uint32_t ky = static_cast<uint32_t>(
                    std::clamp(static_cast<int32_t>(std::floor(ref_y + 0.5f)), 0,
                               static_cast<int32_t>(h) - 1));
                const size_t y_row = static_cast<size_t>(y) * w;
                const size_t ky_row = static_cast<size_t>(ky) * w;
                const uint8_t color_even = cfaColorAt(cfa, 0U, y, false);
                const uint8_t color_odd = cfaColorAt(cfa, 1U, y, false);

                for (uint32_t x = 0; x < w; ++x) {
                    const float ref_x = static_cast<float>(x) - dx;
                    if (!std::isfinite(ref_x) || ref_x < -1.0f || ref_x > static_cast<float>(w)) {
                        continue;
                    }
                    const uint32_t kx = static_cast<uint32_t>(
                        std::clamp(static_cast<int32_t>(std::floor(ref_x + 0.5f)), 0,
                                   static_cast<int32_t>(w) - 1));
                    const size_t kidx = ky_row + kx;

                    float r_w = 1.0f;
                    if (fi != ref_idx) {
                        const float ref_l = sampleBilinear(lumas[ref_idx], w, h, ref_x, ref_y);
                        const float alt_l = luma[y_row + x];
                        const float diff = alt_l - ref_l;
                        const float s_pos = ref_l > 0.0f ? ref_l : 0.0f;
                        const float noise_var =
                            std::max(nm_read_var + nm_shot_slope * s_pos, 1e-9f);
                        const float sig2 = noise_var + local_var[kidx] + 1e-4f;
                        const float arg = (diff * diff * inv_rob_t) / sig2;
                        r_w = (arg >= 16.0f) ? 0.0f
                                             : std::clamp(rob_s * fastExpNeg(arg, exp_rob_lut),
                                                          0.0f, 1.0f);
                        if (center_in_band) {
                            local_rob_sum += static_cast<double>(r_w);
                            local_rob_cnt++;
                        }
                        if (r_w < 1e-3f) {
                            continue;
                        }
                    }

                    const uint8_t color = (x & 1U) ? color_odd : color_even;
                    const float val = bayer[y_row + x];
                    const InvCov2x2& cov = kernels[kidx];
                    const float det = std::max(cov.o00 * cov.o11 - cov.o01 * cov.o01, 1e-8f);
                    const float inv_o00 = 1.0f / std::max(cov.o00, 1e-8f);
                    const float uy_max = std::sqrt(9.0f * cov.o00 / det) + 1e-3f;
                    const int32_t p_oy0 = std::max<int32_t>(
                        oy0, static_cast<int32_t>(std::ceil((ref_y - uy_max) * mfsr_cfg.scale)));
                    const int32_t p_oy1 = std::min<int32_t>(
                        oy1, static_cast<int32_t>(std::floor((ref_y + uy_max) * mfsr_cfg.scale)));
                    if (p_oy0 > p_oy1) {
                        continue;
                    }

                    const float cx_out = ref_x * mfsr_cfg.scale;
                    const int32_t ox_center = static_cast<int32_t>(std::floor(cx_out + 0.5f));
                    const int32_t ox0 = std::max(0, ox_center - splat_r);
                    const int32_t ox1 = std::min(static_cast<int32_t>(out_w) - 1,
                                                 ox_center + splat_r);
                    float* num_plane = band_num[color].data();
                    float* den_plane = band_den[color].data();

                    for (int32_t oy = p_oy0; oy <= p_oy1; ++oy) {
                        const float uy = static_cast<float>(oy) * inv_scale - ref_y;
                        const float disc_x = 9.0f * cov.o00 - det * uy * uy;
                        if (disc_x < 0.0f) {
                            continue;
                        }
                        const float half_ux = std::sqrt(disc_x) * inv_o00 + 1e-3f;
                        const float ux_mid = -cov.o01 * uy * inv_o00;
                        const int32_t p_ox0 = std::max<int32_t>(
                            ox0, static_cast<int32_t>(
                                     std::ceil((ref_x + ux_mid - half_ux) * mfsr_cfg.scale)));
                        const int32_t p_ox1 = std::min<int32_t>(
                            ox1, static_cast<int32_t>(
                                     std::floor((ref_x + ux_mid + half_ux) * mfsr_cfg.scale)));
                        if (p_ox0 > p_ox1) {
                            continue;
                        }
                        const float c11_uy2 = cov.o11 * uy * uy;
                        const float c01_2uy = 2.0f * cov.o01 * uy;
                        const size_t row_off =
                            static_cast<size_t>(oy - static_cast<int32_t>(oy_begin)) * out_w;
                        float* num_row = num_plane + row_off;
                        float* den_row = den_plane + row_off;
                        float ux = static_cast<float>(p_ox0) * inv_scale - ref_x;
                        int32_t ox = p_ox0;
#if defined(__aarch64__) || defined(_M_ARM64)
                        const float32x4_t v_o00 = vdupq_n_f32(cov.o00);
                        const float32x4_t v_c01 = vdupq_n_f32(c01_2uy);
                        const float32x4_t v_c11 = vdupq_n_f32(c11_uy2);
                        const float32x4_t v_step = {0.0f, inv_scale, 2.0f * inv_scale,
                                                    3.0f * inv_scale};
                        const float32x4_t v_rw = vdupq_n_f32(r_w);
                        const float32x4_t v_val = vdupq_n_f32(val);
                        for (; ox + 3 <= p_ox1; ox += 4, ux += 4.0f * inv_scale) {
                            const float32x4_t v_ux = vaddq_f32(vdupq_n_f32(ux), v_step);
                            const float32x4_t v_m2 =
                                vmlaq_f32(vmlaq_f32(v_c11, v_c01, v_ux), v_o00,
                                          vmulq_f32(v_ux, v_ux));
                            alignas(16) float m2_arr[4];
                            vst1q_f32(m2_arr, v_m2);
                            alignas(16) float ew_arr[4];
                            for (int lane = 0; lane < 4; ++lane) {
                                ew_arr[lane] = (m2_arr[lane] <= 9.0f)
                                                   ? fastExpNegHalf(m2_arr[lane], exp_lut)
                                                   : 0.0f;
                            }
                            const float32x4_t v_kw = vmulq_f32(v_rw, vld1q_f32(ew_arr));
                            vst1q_f32(num_row + ox, vmlaq_f32(vld1q_f32(num_row + ox), v_kw, v_val));
                            vst1q_f32(den_row + ox, vaddq_f32(vld1q_f32(den_row + ox), v_kw));
                        }
#endif
                        for (; ox <= p_ox1; ++ox, ux += inv_scale) {
                            const float m2 = cov.o00 * ux * ux + c01_2uy * ux + c11_uy2;
                            if (m2 > 9.0f) {
                                continue;
                            }
                            const float kw = r_w * fastExpNegHalf(m2, exp_lut);
                            num_row[ox] += kw * val;
                            den_row[ox] += kw;
                        }
                    }
                }
            }
        }

        if (wid < nworkers) {
            worker_rob_sum[wid] += local_rob_sum;
            worker_rob_cnt[wid] += local_rob_cnt;
        }

        for (uint32_t oy = oy_begin; oy < oy_end; ++oy) {
            const float fy = static_cast<float>(oy) * inv_scale;
            const size_t brow = static_cast<size_t>(oy - oy_begin) * out_w;
            const size_t orow = static_cast<size_t>(oy) * out_w;
            for (uint32_t ox = 0; ox < out_w; ++ox) {
                const float fx = static_cast<float>(ox) * inv_scale;
                const size_t pidx = orow + ox;
                const size_t bidx = brow + ox;
                out_result->sat_mask[pidx] = sampleBilinear(ref_sat_mask, w, h, fx, fy);
                const float fallback_l = sampleBilinear(lumas[ref_idx], w, h, fx, fy);
                const float fb = fallback_l > 0.0f ? fallback_l : 0.0f;
                float* dst_rgb = out_result->linear_camera_rgb.rgb.data() + pidx * 3U;
                for (uint32_t c = 0; c < 3U; ++c) {
                    const float den = band_den[c][bidx];
                    if (den > 1e-5f) {
                        const float ratio = band_num[c][bidx] / den;
                        dst_rgb[c] = ratio > 0.0f ? ratio : 0.0f;
                    } else {
                        dst_rgb[c] = fb;
                    }
                }
            }
        }
    };

    if (out_h >= 64U) {
        pool.parallelFor(0U, out_h, 64U, runBand);
    } else {
        runBand(0U, out_h, 0U);
    }
    if (band_aborted.load(std::memory_order_acquire) || isAborted(abort_flag)) {
        return Status::Error(ErrorCode::InvalidState, "MFSR aborted");
    }

    double rob_sum = 0.0;
    uint64_t rob_cnt = 0ULL;
    for (uint32_t wi = 0; wi < nworkers; ++wi) {
        rob_sum += worker_rob_sum[wi];
        rob_cnt += worker_rob_cnt[wi];
    }

    out_result->reference_index = ref_idx;
    out_result->estimated_shifts_px = std::move(shifts);
    out_result->mean_robustness =
        rob_cnt > 0 ? static_cast<float>(rob_sum / static_cast<double>(rob_cnt)) : 1.0f;
    return Status::Ok();
}

Status developWronskiMfsrBurst(const std::vector<RawImage>& burst, const SensorProfile& profile,
                               const LinearIspConfig& isp_cfg, const WronskiMfsrConfig& mfsr_cfg,
                               RgbImageF32* out_linear, RgbImageU8* out_srgb,
                               WronskiMfsrResult* out_meta, const std::atomic<bool>* abort_flag) {
    WronskiMfsrResult mfsr;
    Status st = runWronskiMfsr(burst, profile, isp_cfg, mfsr_cfg, &mfsr, abort_flag);
    if (!st.ok()) {
        return st;
    }
    if (isAborted(abort_flag)) {
        return Status::Error(ErrorCode::InvalidState, "MFSR aborted");
    }
    LinearIspPipeline pipe;
    st = pipe.finishLinearRgb(mfsr.linear_camera_rgb, mfsr.sat_mask, profile, isp_cfg, out_linear,
                              out_srgb);
    if (!st.ok()) {
        return st;
    }
    if (out_meta) {
        *out_meta = std::move(mfsr);
    }
    return Status::Ok();
}

}
