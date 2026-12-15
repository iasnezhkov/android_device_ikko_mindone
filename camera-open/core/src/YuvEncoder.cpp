/*
 * SPDX-FileCopyrightText: 2026 The LineageOS Project
 * SPDX-License-Identifier: Apache-2.0
 */

#include "mindone/cam/YuvEncoder.h"

#if defined(__aarch64__)
#include <arm_neon.h>
#endif

#include <algorithm>
#include <cmath>
#include <cstring>

namespace mindone::cam {

namespace {

struct YuvCoeffs {
    float yr;
    float yg;
    float yb;
    float y_off;
    float ur;
    float ug;
    float ub;
    float vr;
    float vg;
    float vb;
    uint8_t y_min;
    uint8_t y_max;
    uint8_t uv_min;
    uint8_t uv_max;
    uint8_t yr_q8;
    uint8_t yg_q8;
    uint8_t yb_q8;
    int32_t ur_q15;
    int32_t ug_q15;
    int32_t ub_q15;
    int32_t vr_q15;
    int32_t vg_q15;
    int32_t vb_q15;
};

YuvCoeffs getYuvCoeffs(YuvColorStandard standard, YuvRange range) {
    YuvCoeffs c{};
    const bool bt709 = (standard == YuvColorStandard::Bt709);
    const bool full = (range == YuvRange::Full);
    const float kr = bt709 ? 0.2126f : 0.2990f;
    const float kb = bt709 ? 0.0722f : 0.1140f;
    const float kg = 1.0f - kr - kb;

    const float y_scale = full ? 1.0f : (219.0f / 255.0f);
    const float uv_scale = full ? 1.0f : (224.0f / 255.0f);
    c.y_off = full ? 0.0f : 16.0f;
    c.y_min = full ? 0U : 16U;
    c.y_max = full ? 255U : 235U;
    c.uv_min = full ? 0U : 16U;
    c.uv_max = full ? 255U : 240U;

    c.yr = kr * y_scale;
    c.yg = kg * y_scale;
    c.yb = kb * y_scale;

    const float u_den = 2.0f * (1.0f - kb);
    const float v_den = 2.0f * (1.0f - kr);
    c.ur = (-kr / u_den) * uv_scale;
    c.ug = (-kg / u_den) * uv_scale;
    c.ub = 0.5f * uv_scale;
    c.vr = 0.5f * uv_scale;
    c.vg = (-kg / v_den) * uv_scale;
    c.vb = (-kb / v_den) * uv_scale;

    c.yr_q8 = static_cast<uint8_t>(std::lround(c.yr * 256.0f));
    c.yg_q8 = static_cast<uint8_t>(std::lround(c.yg * 256.0f));
    c.yb_q8 = static_cast<uint8_t>(std::lround(c.yb * 256.0f));
    c.ur_q15 = static_cast<int32_t>(std::lround(c.ur * 32768.0f));
    c.ug_q15 = static_cast<int32_t>(std::lround(c.ug * 32768.0f));
    c.ub_q15 = static_cast<int32_t>(std::lround(c.ub * 32768.0f));
    c.vr_q15 = static_cast<int32_t>(std::lround(c.vr * 32768.0f));
    c.vg_q15 = static_cast<int32_t>(std::lround(c.vg * 32768.0f));
    c.vb_q15 = static_cast<int32_t>(std::lround(c.vb * 32768.0f));
    return c;
}

inline uint8_t clampU8(int32_t v, uint8_t lo, uint8_t hi) {
    return static_cast<uint8_t>(
        std::clamp(v, static_cast<int32_t>(lo), static_cast<int32_t>(hi)));
}

#if defined(__aarch64__)
inline uint8x16_t neonComputeYRow(const uint8x16x3_t& rgb, const YuvCoeffs& c) {
    uint8x8_t yr = vdup_n_u8(c.yr_q8);
    uint8x8_t yg = vdup_n_u8(c.yg_q8);
    uint8x8_t yb = vdup_n_u8(c.yb_q8);
    uint16x8_t off = vdupq_n_u16(static_cast<uint16_t>(c.y_off) * 256U);

    uint16x8_t lo = vmlal_u8(vmlal_u8(vmlal_u8(off, vget_low_u8(rgb.val[0]), yr),
                                      vget_low_u8(rgb.val[1]), yg),
                             vget_low_u8(rgb.val[2]), yb);
    uint16x8_t hi = vmlal_u8(vmlal_u8(vmlal_u8(off, vget_high_u8(rgb.val[0]), yr),
                                      vget_high_u8(rgb.val[1]), yg),
                             vget_high_u8(rgb.val[2]), yb);
    uint8x8_t ylo = vqrshrn_n_u16(lo, 8);
    uint8x8_t yhi = vqrshrn_n_u16(hi, 8);
    uint8x16_t y = vcombine_u8(ylo, yhi);
    return vminq_u8(vmaxq_u8(y, vdupq_n_u8(c.y_min)), vdupq_n_u8(c.y_max));
}

inline int32x4_t neonChroma4(int32x4_t r4, int32x4_t g4, int32x4_t b4, int32_t cr, int32_t cg,
                             int32_t cb) {
    int32x4_t sum = vdupq_n_s32(128 * 32768 + 16384);
    sum = vmlaq_n_s32(sum, r4, cr);
    sum = vmlaq_n_s32(sum, g4, cg);
    sum = vmlaq_n_s32(sum, b4, cb);
    return vshrq_n_s32(sum, 15);
}
#endif

}

std::vector<uint8_t> Nv12Image::contiguousBytes() const {
    if (!valid()) {
        return {};
    }
    std::vector<uint8_t> out(static_cast<size_t>(width) * height * 3U / 2U);
    uint8_t* dst = out.data();
    for (uint32_t y = 0; y < height; ++y) {
        std::memcpy(dst + static_cast<size_t>(y) * width,
                    y_plane.data() + static_cast<size_t>(y) * y_stride, width);
    }
    uint8_t* uv_dst = dst + static_cast<size_t>(width) * height;
    for (uint32_t cy = 0; cy < height / 2U; ++cy) {
        std::memcpy(uv_dst + static_cast<size_t>(cy) * width,
                    uv_plane.data() + static_cast<size_t>(cy) * uv_stride, width);
    }
    return out;
}

Status encodeRgbToNv12(const RgbImageU8& rgb, YuvColorStandard standard, YuvRange range,
                       Nv12Image* out_nv12, bool force_scalar) {
    if (!rgb.valid() || !out_nv12) {
        return Status::Error(ErrorCode::InvalidArgument, "invalid RGB image for NV12 encoding");
    }
    const uint32_t w = rgb.width & ~1U;
    const uint32_t h = rgb.height & ~1U;
    if (w < 2U || h < 2U) {
        return Status::Error(ErrorCode::InvalidArgument, "NV12 dimensions must be at least 2x2");
    }

    const YuvCoeffs c = getYuvCoeffs(standard, range);
    out_nv12->width = w;
    out_nv12->height = h;
    out_nv12->y_stride = w;
    out_nv12->uv_stride = w;
    out_nv12->standard = standard;
    out_nv12->range = range;
    out_nv12->y_plane.resize(static_cast<size_t>(w) * h);
    out_nv12->uv_plane.resize(static_cast<size_t>(w) * (h / 2U));

    const uint32_t src_w = rgb.width;
    const uint8_t* src = rgb.rgb.data();
    uint8_t* y_dst = out_nv12->y_plane.data();
    uint8_t* uv_dst = out_nv12->uv_plane.data();

#if defined(__aarch64__)
    const bool use_neon = !force_scalar;
#else
    (void)force_scalar;
    const bool use_neon = false;
#endif

    for (uint32_t y = 0; y < h; y += 2U) {
        const uint8_t* srow0 = src + static_cast<size_t>(y) * src_w * 3U;
        const uint8_t* srow1 = src + static_cast<size_t>(y + 1U) * src_w * 3U;
        uint8_t* yrow0 = y_dst + static_cast<size_t>(y) * w;
        uint8_t* yrow1 = y_dst + static_cast<size_t>(y + 1U) * w;
        uint8_t* uvrow = uv_dst + static_cast<size_t>(y / 2U) * w;
        uint32_t x = 0;

#if defined(__aarch64__)
        if (use_neon) {
            const uint8x8_t vuv_min = vdup_n_u8(c.uv_min);
            const uint8x8_t vuv_max = vdup_n_u8(c.uv_max);
            for (; x + 16U <= w; x += 16U) {
                uint8x16x3_t r0 = vld3q_u8(srow0 + x * 3U);
                uint8x16x3_t r1 = vld3q_u8(srow1 + x * 3U);
                vst1q_u8(yrow0 + x, neonComputeYRow(r0, c));
                vst1q_u8(yrow1 + x, neonComputeYRow(r1, c));

                uint16x8_t r_sum = vaddq_u16(vpaddlq_u8(r0.val[0]), vpaddlq_u8(r1.val[0]));
                uint16x8_t g_sum = vaddq_u16(vpaddlq_u8(r0.val[1]), vpaddlq_u8(r1.val[1]));
                uint16x8_t b_sum = vaddq_u16(vpaddlq_u8(r0.val[2]), vpaddlq_u8(r1.val[2]));
                uint16x8_t r_avg = vrshrq_n_u16(r_sum, 2);
                uint16x8_t g_avg = vrshrq_n_u16(g_sum, 2);
                uint16x8_t b_avg = vrshrq_n_u16(b_sum, 2);

                int32x4_t r_lo = vreinterpretq_s32_u32(vmovl_u16(vget_low_u16(r_avg)));
                int32x4_t g_lo = vreinterpretq_s32_u32(vmovl_u16(vget_low_u16(g_avg)));
                int32x4_t b_lo = vreinterpretq_s32_u32(vmovl_u16(vget_low_u16(b_avg)));
                int32x4_t r_hi = vreinterpretq_s32_u32(vmovl_high_u16(r_avg));
                int32x4_t g_hi = vreinterpretq_s32_u32(vmovl_high_u16(g_avg));
                int32x4_t b_hi = vreinterpretq_s32_u32(vmovl_high_u16(b_avg));

                int32x4_t u_lo = neonChroma4(r_lo, g_lo, b_lo, c.ur_q15, c.ug_q15, c.ub_q15);
                int32x4_t u_hi = neonChroma4(r_hi, g_hi, b_hi, c.ur_q15, c.ug_q15, c.ub_q15);
                int32x4_t v_lo = neonChroma4(r_lo, g_lo, b_lo, c.vr_q15, c.vg_q15, c.vb_q15);
                int32x4_t v_hi = neonChroma4(r_hi, g_hi, b_hi, c.vr_q15, c.vg_q15, c.vb_q15);

                uint8x8_t u8 = vqmovun_s16(vcombine_s16(vqmovn_s32(u_lo), vqmovn_s32(u_hi)));
                uint8x8_t v8 = vqmovun_s16(vcombine_s16(vqmovn_s32(v_lo), vqmovn_s32(v_hi)));
                uint8x8x2_t uv;
                uv.val[0] = vmin_u8(vmax_u8(u8, vuv_min), vuv_max);
                uv.val[1] = vmin_u8(vmax_u8(v8, vuv_min), vuv_max);
                vst2_u8(uvrow + x, uv);
            }
        }
#endif

        for (; x < w; x += 2U) {
            const uint8_t* p00 = srow0 + x * 3U;
            const uint8_t* p01 = p00 + 3U;
            const uint8_t* p10 = srow1 + x * 3U;
            const uint8_t* p11 = p10 + 3U;

            auto evalY = [&](const uint8_t* p) -> uint8_t {
                float yv = c.yr * static_cast<float>(p[0]) + c.yg * static_cast<float>(p[1]) +
                           c.yb * static_cast<float>(p[2]) + c.y_off;
                return clampU8(static_cast<int32_t>(std::lround(yv)), c.y_min, c.y_max);
            };
            yrow0[x] = evalY(p00);
            yrow0[x + 1U] = evalY(p01);
            yrow1[x] = evalY(p10);
            yrow1[x + 1U] = evalY(p11);

            float avg_r = 0.25f * static_cast<float>(p00[0] + p01[0] + p10[0] + p11[0]);
            float avg_g = 0.25f * static_cast<float>(p00[1] + p01[1] + p10[1] + p11[1]);
            float avg_b = 0.25f * static_cast<float>(p00[2] + p01[2] + p10[2] + p11[2]);
            float u = c.ur * avg_r + c.ug * avg_g + c.ub * avg_b + 128.0f;
            float v = c.vr * avg_r + c.vg * avg_g + c.vb * avg_b + 128.0f;
            uvrow[x] = clampU8(static_cast<int32_t>(std::lround(u)), c.uv_min, c.uv_max);
            uvrow[x + 1U] = clampU8(static_cast<int32_t>(std::lround(v)), c.uv_min, c.uv_max);
        }
    }

    return Status::Ok();
}

Status decodeNv12ToRgb(const Nv12Image& nv12, RgbImageU8* out_rgb) {
    if (!nv12.valid() || !out_rgb) {
        return Status::Error(ErrorCode::InvalidArgument, "invalid NV12 image for decode");
    }
    const uint32_t w = nv12.width;
    const uint32_t h = nv12.height;
    out_rgb->width = w;
    out_rgb->height = h;
    out_rgb->rgb.resize(static_cast<size_t>(w) * h * 3U);

    const bool bt709 = (nv12.standard == YuvColorStandard::Bt709);
    const bool full = (nv12.range == YuvRange::Full);
    const float kr = bt709 ? 0.2126f : 0.2990f;
    const float kb = bt709 ? 0.0722f : 0.1140f;
    const float kg = 1.0f - kr - kb;

    const float y_scale = full ? 1.0f : (255.0f / 219.0f);
    const float uv_scale = full ? 1.0f : (255.0f / 224.0f);
    const float y_off = full ? 0.0f : 16.0f;

    const float c_rv = 2.0f * (1.0f - kr) * uv_scale;
    const float c_bu = 2.0f * (1.0f - kb) * uv_scale;
    const float c_gu = (-2.0f * kb * (1.0f - kb) / kg) * uv_scale;
    const float c_gv = (-2.0f * kr * (1.0f - kr) / kg) * uv_scale;

    for (uint32_t y = 0; y < h; ++y) {
        const uint8_t* yrow = nv12.y_plane.data() + static_cast<size_t>(y) * nv12.y_stride;
        const uint8_t* uvrow =
            nv12.uv_plane.data() + static_cast<size_t>(y / 2U) * nv12.uv_stride;
        uint8_t* dst = out_rgb->rgb.data() + static_cast<size_t>(y) * w * 3U;
        for (uint32_t x = 0; x < w; ++x) {
            uint32_t ux = x & ~1U;
            float yv = (static_cast<float>(yrow[x]) - y_off) * y_scale;
            float cb = static_cast<float>(uvrow[ux]) - 128.0f;
            float cr = static_cast<float>(uvrow[ux + 1U]) - 128.0f;
            float r = yv + c_rv * cr;
            float g = yv + c_gu * cb + c_gv * cr;
            float b = yv + c_bu * cb;
            dst[x * 3U + 0U] = clampU8(static_cast<int32_t>(std::lround(r)), 0U, 255U);
            dst[x * 3U + 1U] = clampU8(static_cast<int32_t>(std::lround(g)), 0U, 255U);
            dst[x * 3U + 2U] = clampU8(static_cast<int32_t>(std::lround(b)), 0U, 255U);
        }
    }
    return Status::Ok();
}

double computeRgbPsnrDb(const RgbImageU8& a, const RgbImageU8& b) {
    if (!a.valid() || !b.valid() || a.width != b.width || a.height != b.height) {
        return 0.0;
    }
    double mse = 0.0;
    const size_t n = a.rgb.size();
    for (size_t i = 0; i < n; ++i) {
        double d = static_cast<double>(a.rgb[i]) - static_cast<double>(b.rgb[i]);
        mse += d * d;
    }
    mse /= static_cast<double>(n);
    if (mse < 1e-12) {
        return 99.0;
    }
    return 10.0 * std::log10((255.0 * 255.0) / mse);
}

}
