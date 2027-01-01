/*
 * SPDX-FileCopyrightText: 2026 The LineageOS Project
 * SPDX-License-Identifier: Apache-2.0
 */

#include "mindone/cam/BurstAlignMerge.h"
#include "mindone/cam/TileWorkerPool.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <limits>

#if defined(__aarch64__)
#include <arm_neon.h>
#endif

namespace mindone::cam {

namespace {

constexpr float kPi = 3.14159265358979323846f;
constexpr uint32_t kDctN = 16U;

struct Dct16Tables {
    alignas(16) std::array<std::array<float, kDctN>, kDctN> basis{};
    alignas(16) std::array<std::array<float, kDctN>, kDctN> basis_t{};
    alignas(16) std::array<float, kDctN> window{};

    Dct16Tables() {
        float inv_sqrt_n = 1.0f / std::sqrt(static_cast<float>(kDctN));
        float sqrt_2_n = std::sqrt(2.0f / static_cast<float>(kDctN));
        for (uint32_t k = 0; k < kDctN; ++k) {
            float alpha = (k == 0) ? inv_sqrt_n : sqrt_2_n;
            for (uint32_t n = 0; n < kDctN; ++n) {
                float v = alpha * std::cos(kPi * (static_cast<float>(n) + 0.5f) *
                                           static_cast<float>(k) / static_cast<float>(kDctN));
                basis[k][n] = v;
                basis_t[n][k] = v;
            }
            window[k] = 0.5f - 0.5f * std::cos(2.0f * kPi * (static_cast<float>(k) + 0.5f) /
                                               static_cast<float>(kDctN));
        }
    }
};

const Dct16Tables& dctTables() {
    static const Dct16Tables kTables;
    return kTables;
}

constexpr float kC1 = 0.995184727f;
constexpr float kC2 = 0.980785280f;
constexpr float kC3 = 0.956940336f;
constexpr float kC4 = 0.923879533f;
constexpr float kC5 = 0.881921264f;
constexpr float kC6 = 0.831469612f;
constexpr float kC7 = 0.773010453f;
constexpr float kC8 = 0.707106781f;
constexpr float kC9 = 0.634393284f;
constexpr float kC10 = 0.555570233f;
constexpr float kC11 = 0.471396737f;
constexpr float kC12 = 0.382683432f;
constexpr float kC13 = 0.290284677f;
constexpr float kC14 = 0.195090322f;
constexpr float kC15 = 0.098017140f;
constexpr float kS = 0.353553391f;
constexpr float kSc8 = 0.250000000f;

TileWorkerPool& sharedBurstPool() {
    return TileWorkerPool::shared();
}

#if defined(__aarch64__)
inline void transpose4x4(float32x4_t& r0, float32x4_t& r1, float32x4_t& r2, float32x4_t& r3) {
    float32x4_t t0 = vtrn1q_f32(r0, r1);
    float32x4_t t1 = vtrn2q_f32(r0, r1);
    float32x4_t t2 = vtrn1q_f32(r2, r3);
    float32x4_t t3 = vtrn2q_f32(r2, r3);
    r0 = vcombine_f32(vget_low_f32(t0), vget_low_f32(t2));
    r1 = vcombine_f32(vget_low_f32(t1), vget_low_f32(t3));
    r2 = vcombine_f32(vget_high_f32(t0), vget_high_f32(t2));
    r3 = vcombine_f32(vget_high_f32(t1), vget_high_f32(t3));
}

inline void fastDct4_4Neon(float32x4_t eo0, float32x4_t eo1, float32x4_t eo2, float32x4_t eo3,
                           float32x4_t& y0, float32x4_t& y1, float32x4_t& y2, float32x4_t& y3) {
    const float32x4_t c2 = vdupq_n_f32(kC2);
    const float32x4_t c14 = vdupq_n_f32(kC14);
    const float32x4_t c6 = vdupq_n_f32(kC6);
    const float32x4_t c10 = vdupq_n_f32(kC10);
    const float32x4_t c8 = vdupq_n_f32(kC8);
    const float32x4_t p0 = vfmaq_f32(vmulq_f32(eo0, c2), eo3, c14);
    const float32x4_t q0 = vfmsq_f32(vmulq_f32(eo3, c2), eo0, c14);
    const float32x4_t p1 = vfmaq_f32(vmulq_f32(eo1, c6), eo2, c10);
    const float32x4_t q1 = vfmsq_f32(vmulq_f32(eo2, c6), eo1, c10);
    const float32x4_t uc0 = vaddq_f32(p0, p1);
    const float32x4_t uc1 = vmulq_f32(vsubq_f32(p0, p1), c8);
    const float32x4_t us1 = vmulq_f32(vaddq_f32(q0, q1), c8);
    const float32x4_t us2 = vsubq_f32(q0, q1);
    y0 = uc0;
    y1 = vsubq_f32(uc1, us1);
    y2 = vaddq_f32(uc1, us1);
    y3 = vnegq_f32(us2);
}

inline void fastDct4_8Neon(float32x4_t o0, float32x4_t o1, float32x4_t o2, float32x4_t o3,
                           float32x4_t o4, float32x4_t o5, float32x4_t o6, float32x4_t o7,
                           float32x4_t& r0, float32x4_t& r1, float32x4_t& r2, float32x4_t& r3,
                           float32x4_t& r4, float32x4_t& r5, float32x4_t& r6, float32x4_t& r7) {
    const float32x4_t p0 = vfmaq_f32(vmulq_f32(o0, vdupq_n_f32(kC1)), o7, vdupq_n_f32(kC15));
    const float32x4_t q0 = vfmsq_f32(vmulq_f32(o7, vdupq_n_f32(kC1)), o0, vdupq_n_f32(kC15));
    const float32x4_t p1 = vfmaq_f32(vmulq_f32(o1, vdupq_n_f32(kC3)), o6, vdupq_n_f32(kC13));
    const float32x4_t q1 = vfmsq_f32(vmulq_f32(o6, vdupq_n_f32(kC3)), o1, vdupq_n_f32(kC13));
    const float32x4_t p2 = vfmaq_f32(vmulq_f32(o2, vdupq_n_f32(kC5)), o5, vdupq_n_f32(kC11));
    const float32x4_t q2 = vfmsq_f32(vmulq_f32(o5, vdupq_n_f32(kC5)), o2, vdupq_n_f32(kC11));
    const float32x4_t p3 = vfmaq_f32(vmulq_f32(o3, vdupq_n_f32(kC7)), o4, vdupq_n_f32(kC9));
    const float32x4_t q3 = vfmsq_f32(vmulq_f32(o4, vdupq_n_f32(kC7)), o3, vdupq_n_f32(kC9));

    const float32x4_t c4 = vdupq_n_f32(kC4);
    const float32x4_t c8 = vdupq_n_f32(kC8);
    const float32x4_t c12 = vdupq_n_f32(kC12);

    const float32x4_t pa0 = vaddq_f32(p0, p3);
    const float32x4_t pb0 = vsubq_f32(p0, p3);
    const float32x4_t pa1 = vaddq_f32(p1, p2);
    const float32x4_t pb1 = vsubq_f32(p1, p2);
    const float32x4_t uc0 = vaddq_f32(pa0, pa1);
    const float32x4_t uc2 = vmulq_f32(vsubq_f32(pa0, pa1), c8);
    const float32x4_t uc1 = vfmaq_f32(vmulq_f32(pb0, c4), pb1, c12);
    const float32x4_t uc3 = vfmsq_f32(vmulq_f32(pb0, c12), pb1, c4);

    const float32x4_t qa0 = vsubq_f32(q0, q3);
    const float32x4_t qb0 = vaddq_f32(q0, q3);
    const float32x4_t qa1 = vsubq_f32(q2, q1);
    const float32x4_t qb1 = vnegq_f32(vaddq_f32(q1, q2));
    const float32x4_t us4 = vaddq_f32(qa0, qa1);
    const float32x4_t us2 = vmulq_f32(vsubq_f32(qa0, qa1), c8);
    const float32x4_t us1 = vfmsq_f32(vmulq_f32(qb0, c12), qb1, c4);
    const float32x4_t us3 = vfmaq_f32(vmulq_f32(qb0, c4), qb1, c12);

    r0 = uc0;
    r1 = vsubq_f32(uc1, us1);
    r2 = vaddq_f32(uc1, us1);
    r3 = vsubq_f32(uc2, us2);
    r4 = vaddq_f32(uc2, us2);
    r5 = vsubq_f32(uc3, us3);
    r6 = vaddq_f32(uc3, us3);
    r7 = vnegq_f32(us4);
}

inline void fastDct16Neon4Cols(float32x4_t x[16]) {
    const float32x4_t e0 = vaddq_f32(x[0], x[15]);
    const float32x4_t o0 = vsubq_f32(x[0], x[15]);
    const float32x4_t e1 = vaddq_f32(x[1], x[14]);
    const float32x4_t o1 = vsubq_f32(x[1], x[14]);
    const float32x4_t e2 = vaddq_f32(x[2], x[13]);
    const float32x4_t o2 = vsubq_f32(x[2], x[13]);
    const float32x4_t e3 = vaddq_f32(x[3], x[12]);
    const float32x4_t o3 = vsubq_f32(x[3], x[12]);
    const float32x4_t e4 = vaddq_f32(x[4], x[11]);
    const float32x4_t o4 = vsubq_f32(x[4], x[11]);
    const float32x4_t e5 = vaddq_f32(x[5], x[10]);
    const float32x4_t o5 = vsubq_f32(x[5], x[10]);
    const float32x4_t e6 = vaddq_f32(x[6], x[9]);
    const float32x4_t o6 = vsubq_f32(x[6], x[9]);
    const float32x4_t e7 = vaddq_f32(x[7], x[8]);
    const float32x4_t o7 = vsubq_f32(x[7], x[8]);

    const float32x4_t ee0 = vaddq_f32(e0, e7);
    const float32x4_t eo0 = vsubq_f32(e0, e7);
    const float32x4_t ee1 = vaddq_f32(e1, e6);
    const float32x4_t eo1 = vsubq_f32(e1, e6);
    const float32x4_t ee2 = vaddq_f32(e2, e5);
    const float32x4_t eo2 = vsubq_f32(e2, e5);
    const float32x4_t ee3 = vaddq_f32(e3, e4);
    const float32x4_t eo3 = vsubq_f32(e3, e4);

    const float32x4_t a0 = vaddq_f32(ee0, ee3);
    const float32x4_t b0 = vsubq_f32(ee0, ee3);
    const float32x4_t a1 = vaddq_f32(ee1, ee2);
    const float32x4_t b1 = vsubq_f32(ee1, ee2);

    const float32x4_t vs = vdupq_n_f32(kS);
    const float32x4_t vsc8 = vdupq_n_f32(kSc8);
    const float32x4_t c4 = vdupq_n_f32(kC4);
    const float32x4_t c12 = vdupq_n_f32(kC12);

    float32x4_t ev0, ev1, ev2, ev3;
    fastDct4_4Neon(eo0, eo1, eo2, eo3, ev0, ev1, ev2, ev3);
    float32x4_t y1, y3, y5, y7, y9, y11, y13, y15;
    fastDct4_8Neon(o0, o1, o2, o3, o4, o5, o6, o7, y1, y3, y5, y7, y9, y11, y13, y15);

    x[0] = vmulq_f32(vaddq_f32(a0, a1), vsc8);
    x[8] = vmulq_f32(vsubq_f32(a0, a1), vsc8);
    x[4] = vmulq_f32(vfmaq_f32(vmulq_f32(b0, c4), b1, c12), vs);
    x[12] = vmulq_f32(vfmsq_f32(vmulq_f32(b0, c12), b1, c4), vs);
    x[2] = vmulq_f32(ev0, vs);
    x[6] = vmulq_f32(ev1, vs);
    x[10] = vmulq_f32(ev2, vs);
    x[14] = vmulq_f32(ev3, vs);
    x[1] = vmulq_f32(y1, vs);
    x[3] = vmulq_f32(y3, vs);
    x[5] = vmulq_f32(y5, vs);
    x[7] = vmulq_f32(y7, vs);
    x[9] = vmulq_f32(y9, vs);
    x[11] = vmulq_f32(y11, vs);
    x[13] = vmulq_f32(y13, vs);
    x[15] = vmulq_f32(y15, vs);
}

inline void fastIdct16Neon4Cols(float32x4_t y[16]) {
    const float32x4_t vs = vdupq_n_f32(kS);
    const float32x4_t vsc8 = vdupq_n_f32(kSc8);
    const float32x4_t c4 = vdupq_n_f32(kC4);
    const float32x4_t c12 = vdupq_n_f32(kC12);

    const float32x4_t a0 = vmulq_f32(vaddq_f32(y[0], y[8]), vsc8);
    const float32x4_t a1 = vmulq_f32(vsubq_f32(y[0], y[8]), vsc8);
    const float32x4_t b0 = vmulq_f32(vfmaq_f32(vmulq_f32(y[4], c4), y[12], c12), vs);
    const float32x4_t b1 = vmulq_f32(vfmsq_f32(vmulq_f32(y[4], c12), y[12], c4), vs);
    const float32x4_t ee0 = vaddq_f32(a0, b0);
    const float32x4_t ee3 = vsubq_f32(a0, b0);
    const float32x4_t ee1 = vaddq_f32(a1, b1);
    const float32x4_t ee2 = vsubq_f32(a1, b1);

    float32x4_t eo0, eo1, eo2, eo3;
    fastDct4_4Neon(y[2], y[6], y[10], y[14], eo0, eo1, eo2, eo3);
    eo0 = vmulq_f32(eo0, vs);
    eo1 = vmulq_f32(eo1, vs);
    eo2 = vmulq_f32(eo2, vs);
    eo3 = vmulq_f32(eo3, vs);

    float32x4_t o0, o1, o2, o3, o4, o5, o6, o7;
    fastDct4_8Neon(y[1], y[3], y[5], y[7], y[9], y[11], y[13], y[15], o0, o1, o2, o3, o4, o5, o6,
                   o7);
    o0 = vmulq_f32(o0, vs);
    o1 = vmulq_f32(o1, vs);
    o2 = vmulq_f32(o2, vs);
    o3 = vmulq_f32(o3, vs);
    o4 = vmulq_f32(o4, vs);
    o5 = vmulq_f32(o5, vs);
    o6 = vmulq_f32(o6, vs);
    o7 = vmulq_f32(o7, vs);

    const float32x4_t e0 = vaddq_f32(ee0, eo0);
    const float32x4_t e1 = vaddq_f32(ee1, eo1);
    const float32x4_t e2 = vaddq_f32(ee2, eo2);
    const float32x4_t e3 = vaddq_f32(ee3, eo3);
    const float32x4_t e4 = vsubq_f32(ee3, eo3);
    const float32x4_t e5 = vsubq_f32(ee2, eo2);
    const float32x4_t e6 = vsubq_f32(ee1, eo1);
    const float32x4_t e7 = vsubq_f32(ee0, eo0);

    y[0] = vaddq_f32(e0, o0);
    y[15] = vsubq_f32(e0, o0);
    y[1] = vaddq_f32(e1, o1);
    y[14] = vsubq_f32(e1, o1);
    y[2] = vaddq_f32(e2, o2);
    y[13] = vsubq_f32(e2, o2);
    y[3] = vaddq_f32(e3, o3);
    y[12] = vsubq_f32(e3, o3);
    y[4] = vaddq_f32(e4, o4);
    y[11] = vsubq_f32(e4, o4);
    y[5] = vaddq_f32(e5, o5);
    y[10] = vsubq_f32(e5, o5);
    y[6] = vaddq_f32(e6, o6);
    y[9] = vsubq_f32(e6, o6);
    y[7] = vaddq_f32(e7, o7);
    y[8] = vsubq_f32(e7, o7);
}
#else

inline void fastDct4_4Scalar(float eo0, float eo1, float eo2, float eo3, float& y0, float& y1,
                             float& y2, float& y3) {
    const float p0 = eo0 * kC2 + eo3 * kC14;
    const float q0 = -eo0 * kC14 + eo3 * kC2;
    const float p1 = eo1 * kC6 + eo2 * kC10;
    const float q1 = -eo1 * kC10 + eo2 * kC6;
    const float uc0 = p0 + p1;
    const float uc1 = (p0 - p1) * kC8;
    const float us1 = (q0 + q1) * kC8;
    const float us2 = q0 - q1;
    y0 = uc0;
    y1 = uc1 - us1;
    y2 = uc1 + us1;
    y3 = -us2;
}

inline void fastDct4_8Scalar(float o0, float o1, float o2, float o3, float o4, float o5, float o6,
                             float o7, float& r0, float& r1, float& r2, float& r3, float& r4,
                             float& r5, float& r6, float& r7) {
    const float p0 = o0 * kC1 + o7 * kC15;
    const float q0 = -o0 * kC15 + o7 * kC1;
    const float p1 = o1 * kC3 + o6 * kC13;
    const float q1 = -o1 * kC13 + o6 * kC3;
    const float p2 = o2 * kC5 + o5 * kC11;
    const float q2 = -o2 * kC11 + o5 * kC5;
    const float p3 = o3 * kC7 + o4 * kC9;
    const float q3 = -o3 * kC9 + o4 * kC7;
    const float pa0 = p0 + p3;
    const float pb0 = p0 - p3;
    const float pa1 = p1 + p2;
    const float pb1 = p1 - p2;
    const float uc0 = pa0 + pa1;
    const float uc2 = (pa0 - pa1) * kC8;
    const float uc1 = pb0 * kC4 + pb1 * kC12;
    const float uc3 = pb0 * kC12 - pb1 * kC4;
    const float qa0 = q0 - q3;
    const float qb0 = q0 + q3;
    const float qa1 = q2 - q1;
    const float qb1 = -(q1 + q2);
    const float us4 = qa0 + qa1;
    const float us2 = (qa0 - qa1) * kC8;
    const float us1 = qb0 * kC12 - qb1 * kC4;
    const float us3 = qb0 * kC4 + qb1 * kC12;
    r0 = uc0;
    r1 = uc1 - us1;
    r2 = uc1 + us1;
    r3 = uc2 - us2;
    r4 = uc2 + us2;
    r5 = uc3 - us3;
    r6 = uc3 + us3;
    r7 = -us4;
}

inline void fastDct16Scalar(float x[16]) {
    const float e0 = x[0] + x[15], o0 = x[0] - x[15];
    const float e1 = x[1] + x[14], o1 = x[1] - x[14];
    const float e2 = x[2] + x[13], o2 = x[2] - x[13];
    const float e3 = x[3] + x[12], o3 = x[3] - x[12];
    const float e4 = x[4] + x[11], o4 = x[4] - x[11];
    const float e5 = x[5] + x[10], o5 = x[5] - x[10];
    const float e6 = x[6] + x[9], o6 = x[6] - x[9];
    const float e7 = x[7] + x[8], o7 = x[7] - x[8];
    const float ee0 = e0 + e7, eo0 = e0 - e7;
    const float ee1 = e1 + e6, eo1 = e1 - e6;
    const float ee2 = e2 + e5, eo2 = e2 - e5;
    const float ee3 = e3 + e4, eo3 = e3 - e4;
    const float a0 = ee0 + ee3, b0 = ee0 - ee3;
    const float a1 = ee1 + ee2, b1 = ee1 - ee2;
    float ev0, ev1, ev2, ev3;
    fastDct4_4Scalar(eo0, eo1, eo2, eo3, ev0, ev1, ev2, ev3);
    float y1, y3, y5, y7, y9, y11, y13, y15;
    fastDct4_8Scalar(o0, o1, o2, o3, o4, o5, o6, o7, y1, y3, y5, y7, y9, y11, y13, y15);
    x[0] = (a0 + a1) * kSc8;
    x[8] = (a0 - a1) * kSc8;
    x[4] = (b0 * kC4 + b1 * kC12) * kS;
    x[12] = (b0 * kC12 - b1 * kC4) * kS;
    x[2] = ev0 * kS;
    x[6] = ev1 * kS;
    x[10] = ev2 * kS;
    x[14] = ev3 * kS;
    x[1] = y1 * kS;
    x[3] = y3 * kS;
    x[5] = y5 * kS;
    x[7] = y7 * kS;
    x[9] = y9 * kS;
    x[11] = y11 * kS;
    x[13] = y13 * kS;
    x[15] = y15 * kS;
}

inline void fastIdct16Scalar(float y[16]) {
    const float a0 = (y[0] + y[8]) * kSc8;
    const float a1 = (y[0] - y[8]) * kSc8;
    const float b0 = (y[4] * kC4 + y[12] * kC12) * kS;
    const float b1 = (y[4] * kC12 - y[12] * kC4) * kS;
    const float ee0 = a0 + b0, ee3 = a0 - b0;
    const float ee1 = a1 + b1, ee2 = a1 - b1;
    float eo0, eo1, eo2, eo3;
    fastDct4_4Scalar(y[2], y[6], y[10], y[14], eo0, eo1, eo2, eo3);
    eo0 *= kS; eo1 *= kS; eo2 *= kS; eo3 *= kS;
    float o0, o1, o2, o3, o4, o5, o6, o7;
    fastDct4_8Scalar(y[1], y[3], y[5], y[7], y[9], y[11], y[13], y[15], o0, o1, o2, o3, o4, o5,
                     o6, o7);
    o0 *= kS; o1 *= kS; o2 *= kS; o3 *= kS; o4 *= kS; o5 *= kS; o6 *= kS; o7 *= kS;
    const float e0 = ee0 + eo0, e1 = ee1 + eo1, e2 = ee2 + eo2, e3 = ee3 + eo3;
    const float e4 = ee3 - eo3, e5 = ee2 - eo2, e6 = ee1 - eo1, e7 = ee0 - eo0;
    y[0] = e0 + o0; y[15] = e0 - o0;
    y[1] = e1 + o1; y[14] = e1 - o1;
    y[2] = e2 + o2; y[13] = e2 - o2;
    y[3] = e3 + o3; y[12] = e3 - o3;
    y[4] = e4 + o4; y[11] = e4 - o4;
    y[5] = e5 + o5; y[10] = e5 - o5;
    y[6] = e6 + o6; y[9] = e6 - o6;
    y[7] = e7 + o7; y[8] = e7 - o7;
}
#endif

void dct2d16(const float* src, float* dst) {
    alignas(16) float tmp[kDctN * kDctN];
#if defined(__aarch64__)
    for (uint32_t cb = 0; cb < 16U; cb += 4U) {
        float32x4_t col[16];
        for (uint32_t r = 0; r < 16U; ++r) {
            col[r] = vld1q_f32(src + r * 16U + cb);
        }
        fastDct16Neon4Cols(col);
        for (uint32_t r = 0; r < 16U; r += 4U) {
            float32x4_t r0 = col[r + 0U];
            float32x4_t r1 = col[r + 1U];
            float32x4_t r2 = col[r + 2U];
            float32x4_t r3 = col[r + 3U];
            transpose4x4(r0, r1, r2, r3);
            vst1q_f32(tmp + (cb + 0U) * 16U + r, r0);
            vst1q_f32(tmp + (cb + 1U) * 16U + r, r1);
            vst1q_f32(tmp + (cb + 2U) * 16U + r, r2);
            vst1q_f32(tmp + (cb + 3U) * 16U + r, r3);
        }
    }
    for (uint32_t cb = 0; cb < 16U; cb += 4U) {
        float32x4_t col[16];
        for (uint32_t r = 0; r < 16U; ++r) {
            col[r] = vld1q_f32(tmp + r * 16U + cb);
        }
        fastDct16Neon4Cols(col);
        for (uint32_t r = 0; r < 16U; r += 4U) {
            float32x4_t r0 = col[r + 0U];
            float32x4_t r1 = col[r + 1U];
            float32x4_t r2 = col[r + 2U];
            float32x4_t r3 = col[r + 3U];
            transpose4x4(r0, r1, r2, r3);
            vst1q_f32(dst + (cb + 0U) * 16U + r, r0);
            vst1q_f32(dst + (cb + 1U) * 16U + r, r1);
            vst1q_f32(dst + (cb + 2U) * 16U + r, r2);
            vst1q_f32(dst + (cb + 3U) * 16U + r, r3);
        }
    }
#else
    for (uint32_t r = 0; r < kDctN; ++r) {
        float v[16];
        for (uint32_t c = 0; c < kDctN; ++c) v[c] = src[r * kDctN + c];
        fastDct16Scalar(v);
        for (uint32_t c = 0; c < kDctN; ++c) tmp[r * kDctN + c] = v[c];
    }
    for (uint32_t c = 0; c < kDctN; ++c) {
        float v[16];
        for (uint32_t r = 0; r < kDctN; ++r) v[r] = tmp[r * kDctN + c];
        fastDct16Scalar(v);
        for (uint32_t r = 0; r < kDctN; ++r) dst[r * kDctN + c] = v[r];
    }
#endif
}

void idct2d16(const float* src, float* dst) {
    alignas(16) float tmp[kDctN * kDctN];
#if defined(__aarch64__)
    for (uint32_t cb = 0; cb < 16U; cb += 4U) {
        float32x4_t col[16];
        for (uint32_t r = 0; r < 16U; ++r) {
            col[r] = vld1q_f32(src + r * 16U + cb);
        }
        fastIdct16Neon4Cols(col);
        for (uint32_t r = 0; r < 16U; r += 4U) {
            float32x4_t r0 = col[r + 0U];
            float32x4_t r1 = col[r + 1U];
            float32x4_t r2 = col[r + 2U];
            float32x4_t r3 = col[r + 3U];
            transpose4x4(r0, r1, r2, r3);
            vst1q_f32(tmp + (cb + 0U) * 16U + r, r0);
            vst1q_f32(tmp + (cb + 1U) * 16U + r, r1);
            vst1q_f32(tmp + (cb + 2U) * 16U + r, r2);
            vst1q_f32(tmp + (cb + 3U) * 16U + r, r3);
        }
    }
    for (uint32_t cb = 0; cb < 16U; cb += 4U) {
        float32x4_t col[16];
        for (uint32_t r = 0; r < 16U; ++r) {
            col[r] = vld1q_f32(tmp + r * 16U + cb);
        }
        fastIdct16Neon4Cols(col);
        for (uint32_t r = 0; r < 16U; r += 4U) {
            float32x4_t r0 = col[r + 0U];
            float32x4_t r1 = col[r + 1U];
            float32x4_t r2 = col[r + 2U];
            float32x4_t r3 = col[r + 3U];
            transpose4x4(r0, r1, r2, r3);
            vst1q_f32(dst + (cb + 0U) * 16U + r, r0);
            vst1q_f32(dst + (cb + 1U) * 16U + r, r1);
            vst1q_f32(dst + (cb + 2U) * 16U + r, r2);
            vst1q_f32(dst + (cb + 3U) * 16U + r, r3);
        }
    }
#else
    for (uint32_t r = 0; r < kDctN; ++r) {
        float v[16];
        for (uint32_t c = 0; c < kDctN; ++c) v[c] = src[r * kDctN + c];
        fastIdct16Scalar(v);
        for (uint32_t c = 0; c < kDctN; ++c) tmp[r * kDctN + c] = v[c];
    }
    for (uint32_t c = 0; c < kDctN; ++c) {
        float v[16];
        for (uint32_t r = 0; r < kDctN; ++r) v[r] = tmp[r * kDctN + c];
        fastIdct16Scalar(v);
        for (uint32_t r = 0; r < kDctN; ++r) dst[r * kDctN + c] = v[r];
    }
#endif
}

struct PyramidLevel {
    uint32_t w = 0;
    uint32_t h = 0;
    std::vector<float> data;
};

PyramidLevel downsampleGaussian2x(const PyramidLevel& src, TileWorkerPool& pool) {
    PyramidLevel dst;
    dst.w = std::max(1U, src.w / 2U);
    dst.h = std::max(1U, src.h / 2U);
    dst.data.assign(static_cast<size_t>(dst.w) * dst.h, 0.0f);
    auto at = [&](int32_t x, int32_t y) -> float {
        int32_t cx = std::clamp(x, 0, static_cast<int32_t>(src.w) - 1);
        int32_t cy = std::clamp(y, 0, static_cast<int32_t>(src.h) - 1);
        return src.data[static_cast<size_t>(cy) * src.w + static_cast<size_t>(cx)];
    };
    pool.parallelFor(0U, dst.h, 16U, [&](uint32_t y0, uint32_t y1, uint32_t) {
        for (uint32_t y = y0; y < y1; ++y) {
            int32_t sy = static_cast<int32_t>(y * 2U);
            float* drow = dst.data.data() + static_cast<size_t>(y) * dst.w;
            for (uint32_t x = 0; x < dst.w; ++x) {
                int32_t sx = static_cast<int32_t>(x * 2U);
                drow[x] = (at(sx - 1, sy - 1) + 2.0f * at(sx, sy - 1) + at(sx + 1, sy - 1) +
                           2.0f * at(sx - 1, sy) + 4.0f * at(sx, sy) + 2.0f * at(sx + 1, sy) +
                           at(sx - 1, sy + 1) + 2.0f * at(sx, sy + 1) + at(sx + 1, sy + 1)) *
                          (1.0f / 16.0f);
            }
        }
    });
    return dst;
}

std::vector<PyramidLevel> buildGaussianPyramid(const std::vector<float>& base, uint32_t w,
                                               uint32_t h, uint32_t requested_levels,
                                               TileWorkerPool& pool) {
    uint32_t levels = std::clamp(requested_levels, 1U, 5U);
    std::vector<PyramidLevel> pyr;
    pyr.reserve(levels);
    pyr.push_back({w, h, base});
    for (uint32_t l = 1; l < levels; ++l) {
        if (pyr.back().w < 16U || pyr.back().h < 16U) {
            break;
        }
        pyr.push_back(downsampleGaussian2x(pyr.back(), pool));
    }
    return pyr;
}

float blockCostAt(const PyramidLevel& ref, const PyramidLevel& alt, int32_t rx, int32_t ry,
                  int32_t dx, int32_t dy, uint32_t tile, bool use_l2) {
    int32_t rw = static_cast<int32_t>(ref.w);
    int32_t rh = static_cast<int32_t>(ref.h);
    int32_t t = static_cast<int32_t>(tile);
    bool inside = (rx >= 0 && ry >= 0 && rx + t <= rw && ry + t <= rh &&
                   rx + dx >= 0 && ry + dy >= 0 && rx + dx + t <= rw && ry + dy + t <= rh);
    float total = 0.0f;
    if (inside) {
#if defined(__aarch64__)
        float32x4_t vsum0 = vdupq_n_f32(0.0f);
        float32x4_t vsum1 = vdupq_n_f32(0.0f);
        for (int32_t row = 0; row < t; ++row) {
            const float* rp = ref.data.data() + static_cast<size_t>(ry + row) * ref.w + rx;
            const float* ap =
                alt.data.data() + static_cast<size_t>(ry + dy + row) * alt.w + (rx + dx);
            uint32_t x = 0U;
            if (use_l2) {
                for (; x + 8U <= tile; x += 8U) {
                    float32x4_t d0 = vsubq_f32(vld1q_f32(rp + x), vld1q_f32(ap + x));
                    float32x4_t d1 = vsubq_f32(vld1q_f32(rp + x + 4U), vld1q_f32(ap + x + 4U));
                    vsum0 = vfmaq_f32(vsum0, d0, d0);
                    vsum1 = vfmaq_f32(vsum1, d1, d1);
                }
                for (; x + 4U <= tile; x += 4U) {
                    float32x4_t d0 = vsubq_f32(vld1q_f32(rp + x), vld1q_f32(ap + x));
                    vsum0 = vfmaq_f32(vsum0, d0, d0);
                }
                for (; x < tile; ++x) {
                    float d = rp[x] - ap[x];
                    total += d * d;
                }
            } else {
                for (; x + 8U <= tile; x += 8U) {
                    vsum0 = vaddq_f32(vsum0, vabdq_f32(vld1q_f32(rp + x), vld1q_f32(ap + x)));
                    vsum1 =
                        vaddq_f32(vsum1, vabdq_f32(vld1q_f32(rp + x + 4U), vld1q_f32(ap + x + 4U)));
                }
                for (; x + 4U <= tile; x += 4U) {
                    vsum0 = vaddq_f32(vsum0, vabdq_f32(vld1q_f32(rp + x), vld1q_f32(ap + x)));
                }
                for (; x < tile; ++x) {
                    total += std::abs(rp[x] - ap[x]);
                }
            }
        }
        total += vaddvq_f32(vaddq_f32(vsum0, vsum1));
#else
        for (int32_t row = 0; row < t; ++row) {
            const float* rp = ref.data.data() + static_cast<size_t>(ry + row) * ref.w + rx;
            const float* ap =
                alt.data.data() + static_cast<size_t>(ry + dy + row) * alt.w + (rx + dx);
            if (use_l2) {
                for (uint32_t x = 0; x < tile; ++x) {
                    float d = rp[x] - ap[x];
                    total += d * d;
                }
            } else {
                for (uint32_t x = 0; x < tile; ++x) {
                    total += std::abs(rp[x] - ap[x]);
                }
            }
        }
#endif
    } else {
        for (int32_t row = 0; row < t; ++row) {
            int32_t rcy = std::clamp(ry + row, 0, rh - 1);
            int32_t acy = std::clamp(ry + dy + row, 0, rh - 1);
            const float* rp = ref.data.data() + static_cast<size_t>(rcy) * ref.w;
            const float* ap = alt.data.data() + static_cast<size_t>(acy) * alt.w;
            for (int32_t col = 0; col < t; ++col) {
                int32_t rcx = std::clamp(rx + col, 0, rw - 1);
                int32_t acx = std::clamp(rx + dx + col, 0, rw - 1);
                float d = rp[rcx] - ap[acx];
                total += use_l2 ? (d * d) : std::abs(d);
            }
        }
    }
    return total / static_cast<float>(tile * tile);
}

inline float sampleBilinearClamped(const std::vector<float>& plane, uint32_t w, uint32_t h,
                                   float fx, float fy) {
    if (w == 0U || h == 0U || plane.size() < static_cast<size_t>(w) * h) {
        return 0.0f;
    }
    const float max_x = static_cast<float>(w - 1U);
    const float max_y = static_cast<float>(h - 1U);
    const float cx = (fx >= 0.0f) ? (fx < max_x ? fx : max_x) : 0.0f;
    const float cy = (fy >= 0.0f) ? (fy < max_y ? fy : max_y) : 0.0f;
    const uint32_t x0 = static_cast<uint32_t>(cx);
    const uint32_t y0 = static_cast<uint32_t>(cy);
    const uint32_t x1 = (x0 + 1U < w) ? (x0 + 1U) : x0;
    const uint32_t y1 = (y0 + 1U < h) ? (y0 + 1U) : y0;
    const float tx = cx - static_cast<float>(x0);
    const float ty = cy - static_cast<float>(y0);
    const float* p = plane.data();
    const size_t r0 = static_cast<size_t>(y0) * w;
    const size_t r1 = static_cast<size_t>(y1) * w;
    const float top = p[r0 + x0] * (1.0f - tx) + p[r0 + x1] * tx;
    const float bot = p[r1 + x0] * (1.0f - tx) + p[r1 + x1] * tx;
    return top * (1.0f - ty) + bot * ty;
}

void splitBayerSubplanes(const RawImage& raw, std::array<std::vector<float>, 4>* planes,
                         std::vector<float>* luma, TileWorkerPool& pool, float ev_scale = 1.0f) {
    uint32_t qw = raw.width / 2U;
    uint32_t qh = raw.height / 2U;
    size_t qn = static_cast<size_t>(qw) * qh;
    for (uint32_t c = 0; c < 4U; ++c) {
        (*planes)[c].resize(qn);
    }
    luma->resize(qn);
    std::array<uint8_t, 4> cfa_map = {
        cfaChannelAt(raw.cfa, 0, 0),
        cfaChannelAt(raw.cfa, 1, 0),
        cfaChannelAt(raw.cfa, 0, 1),
        cfaChannelAt(raw.cfa, 1, 1),
    };
    std::array<float, 4> inv_span{};
    for (uint32_t c = 0; c < 4U; ++c) {
        inv_span[c] = 1.0f / std::max(raw.white_level - raw.black_level[cfa_map[c]], 1.0f);
    }
    const bool apply_ev =
        std::isfinite(ev_scale) && ev_scale > 0.0f && std::fabs(ev_scale - 1.0f) > 1e-4f;
    auto scaleNorm = [apply_ev, ev_scale](float v) -> float {
        if (!apply_ev) {
            return v;
        }
        if (ev_scale < 1.0f && v >= 0.96f) {
            return 1.0f;
        }
        return std::clamp(v * ev_scale, -0.25f, 1.5f);
    };
    pool.parallelFor(0U, qh, 32U, [&](uint32_t y0, uint32_t y1, uint32_t) {
        for (uint32_t y = y0; y < y1; ++y) {
            size_t r0 = static_cast<size_t>(y * 2U) * raw.width;
            size_t r1 = static_cast<size_t>(y * 2U + 1U) * raw.width;
            size_t qo = static_cast<size_t>(y) * qw;
            for (uint32_t x = 0; x < qw; ++x) {
                uint32_t bx = x * 2U;
                float p0 = scaleNorm((static_cast<float>(raw.pixels[r0 + bx]) -
                                      raw.black_level[cfa_map[0]]) *
                                     inv_span[0]);
                float p1 = scaleNorm((static_cast<float>(raw.pixels[r0 + bx + 1U]) -
                                      raw.black_level[cfa_map[1]]) *
                                     inv_span[1]);
                float p2 = scaleNorm((static_cast<float>(raw.pixels[r1 + bx]) -
                                      raw.black_level[cfa_map[2]]) *
                                     inv_span[2]);
                float p3 = scaleNorm((static_cast<float>(raw.pixels[r1 + bx + 1U]) -
                                      raw.black_level[cfa_map[3]]) *
                                     inv_span[3]);
                (*planes)[0][qo + x] = p0;
                (*planes)[1][qo + x] = p1;
                (*planes)[2][qo + x] = p2;
                (*planes)[3][qo + x] = p3;
                (*luma)[qo + x] = 0.25f * (p0 + p1 + p2 + p3);
            }
        }
    });
}

float parabolicSubpixel(float cm, float c0, float cp) {
    float denom = 2.0f * (cm - 2.0f * c0 + cp);
    if (denom <= 1e-7f) {
        return 0.0f;
    }
    return std::clamp((cm - cp) / denom, -0.5f, 0.5f);
}

Status alignFrameWithRefPyramid(const std::vector<PyramidLevel>& ref_pyr,
                                const std::vector<float>& alt_luma, uint32_t qw, uint32_t qh,
                                const BurstAlignConfig& cfg, TileWorkerPool& pool,
                                TileMotionField* out_field) {
    if (!out_field || ref_pyr.empty() || qw < 8U || qh < 8U ||
        alt_luma.size() != static_cast<size_t>(qw) * qh) {
        return Status::Error(ErrorCode::InvalidArgument, "invalid alignment luma planes");
    }

    uint32_t tile = kDctN;
    uint32_t stride = tile / 2U;
    uint32_t grid_w = (qw <= tile) ? 1U : ((qw - tile + stride - 1U) / stride + 1U);
    uint32_t grid_h = (qh <= tile) ? 1U : ((qh - tile + stride - 1U) / stride + 1U);

    auto alt_pyr = buildGaussianPyramid(alt_luma, qw, qh, cfg.pyramid_levels, pool);
    uint32_t levels = static_cast<uint32_t>(std::min(ref_pyr.size(), alt_pyr.size()));

    out_field->grid_w = grid_w;
    out_field->grid_h = grid_h;
    out_field->tile_size = tile;
    out_field->stride = stride;
    out_field->shifts.assign(static_cast<size_t>(grid_w) * grid_h, {});

    int32_t rad = std::clamp(cfg.search_radius, 1, 8);
    const uint32_t max_tx = (qw > tile) ? (qw - tile) : 0U;
    const uint32_t max_ty = (qh > tile) ? (qh - tile) : 0U;
    std::array<uint32_t, 5> lvl_gw{};
    std::array<uint32_t, 5> lvl_gh{};
    lvl_gw[0] = grid_w;
    lvl_gh[0] = grid_h;
    for (uint32_t l = 1U; l < levels; ++l) {
        lvl_gw[l] = (lvl_gw[l - 1U] + 1U) / 2U;
        lvl_gh[l] = (lvl_gh[l - 1U] + 1U) / 2U;
    }

    std::vector<std::array<int32_t, 2>> prev_shifts;
    std::vector<std::array<int32_t, 2>> cur_shifts;
    for (int32_t lv = static_cast<int32_t>(levels) - 1; lv >= 0; --lv) {
        const uint32_t ulv = static_cast<uint32_t>(lv);
        const uint32_t lgw = lvl_gw[ulv];
        const uint32_t lgh = lvl_gh[ulv];
        const uint32_t ltile =
            std::min({std::max(4U, tile >> std::min(ulv, 2U)), ref_pyr[ulv].w, ref_pyr[ulv].h});
        const bool use_l2 = (ulv > 0U);
        const bool coarsest = (ulv + 1U == levels);
        const int32_t lrad = coarsest ? rad : std::min(rad, 2);
        const uint32_t pgw = coarsest ? 0U : lvl_gw[ulv + 1U];
        const uint32_t pgh = coarsest ? 0U : lvl_gh[ulv + 1U];
        if (ulv > 0U) {
            cur_shifts.assign(static_cast<size_t>(lgw) * lgh, {0, 0});
        }
        pool.parallelFor(0U, lgh, 4U, [&](uint32_t gy0, uint32_t gy1, uint32_t) {
            for (uint32_t gy = gy0; gy < gy1; ++gy) {
                const uint32_t full_gy = gy << ulv;
                const int32_t base_y =
                    static_cast<int32_t>(std::min(full_gy * stride, max_ty)) >> ulv;
                for (uint32_t gx = 0; gx < lgw; ++gx) {
                    const uint32_t full_gx = gx << ulv;
                    const int32_t base_x =
                        static_cast<int32_t>(std::min(full_gx * stride, max_tx)) >> ulv;
                    int32_t cur_dx = 0;
                    int32_t cur_dy = 0;
                    if (!coarsest && pgw > 0U && pgh > 0U) {
                        const uint32_t pgx = std::min(gx >> 1U, pgw - 1U);
                        const uint32_t pgy = std::min(gy >> 1U, pgh - 1U);
                        const auto& ps = prev_shifts[static_cast<size_t>(pgy) * pgw + pgx];
                        cur_dx = ps[0] * 2;
                        cur_dy = ps[1] * 2;
                    }
                    int32_t best_dx = cur_dx;
                    int32_t best_dy = cur_dy;
                    float best_cost = std::numeric_limits<float>::max();
                    for (int32_t oy = -lrad; oy <= lrad; ++oy) {
                        for (int32_t ox = -lrad; ox <= lrad; ++ox) {
                            const int32_t cand_dx = cur_dx + ox;
                            const int32_t cand_dy = cur_dy + oy;
                            const float c = blockCostAt(ref_pyr[ulv], alt_pyr[ulv], base_x, base_y,
                                                        cand_dx, cand_dy, ltile, use_l2);
                            if (c < best_cost) {
                                best_cost = c;
                                best_dx = cand_dx;
                                best_dy = cand_dy;
                            }
                        }
                    }
                    if (ulv > 0U) {
                        cur_shifts[static_cast<size_t>(gy) * lgw + gx] = {best_dx, best_dy};
                    } else {
                        float sub_x = 0.0f;
                        float sub_y = 0.0f;
                        if (cfg.subpixel_refine) {
                            const float c0 = blockCostAt(ref_pyr[0], alt_pyr[0], base_x, base_y,
                                                         best_dx, best_dy, ltile, true);
                            const float cmx = blockCostAt(ref_pyr[0], alt_pyr[0], base_x, base_y,
                                                          best_dx - 1, best_dy, ltile, true);
                            const float cpx = blockCostAt(ref_pyr[0], alt_pyr[0], base_x, base_y,
                                                          best_dx + 1, best_dy, ltile, true);
                            const float cmy = blockCostAt(ref_pyr[0], alt_pyr[0], base_x, base_y,
                                                          best_dx, best_dy - 1, ltile, true);
                            const float cpy = blockCostAt(ref_pyr[0], alt_pyr[0], base_x, base_y,
                                                          best_dx, best_dy + 1, ltile, true);
                            sub_x = parabolicSubpixel(cmx, c0, cpx);
                            sub_y = parabolicSubpixel(cmy, c0, cpy);
                        }
                        out_field->shifts[static_cast<size_t>(gy) * grid_w + gx] = {
                            static_cast<float>(best_dx) + sub_x,
                            static_cast<float>(best_dy) + sub_y,
                            best_cost,
                        };
                    }
                }
            }
        });
        if (ulv > 0U) {
            prev_shifts.swap(cur_shifts);
        }
    }

    return Status::Ok();
}

}

TileShift TileMotionField::sampleBilinear(float qx, float qy) const {
    if (grid_w == 0 || grid_h == 0 ||
        shifts.size() < static_cast<size_t>(grid_w) * static_cast<size_t>(grid_h) ||
        !std::isfinite(qx) || !std::isfinite(qy)) {
        return {};
    }
    float fx = (qx - 0.5f * static_cast<float>(tile_size)) / static_cast<float>(std::max(stride, 1U));
    float fy = (qy - 0.5f * static_cast<float>(tile_size)) / static_cast<float>(std::max(stride, 1U));
    fx = std::clamp(fx, 0.0f, static_cast<float>(grid_w - 1U));
    fy = std::clamp(fy, 0.0f, static_cast<float>(grid_h - 1U));
    uint32_t x0 = static_cast<uint32_t>(fx);
    uint32_t y0 = static_cast<uint32_t>(fy);
    uint32_t x1 = std::min(x0 + 1U, grid_w - 1U);
    uint32_t y1 = std::min(y0 + 1U, grid_h - 1U);
    float tx = fx - static_cast<float>(x0);
    float ty = fy - static_cast<float>(y0);

    const TileShift& s00 = shifts[static_cast<size_t>(y0) * grid_w + x0];
    const TileShift& s10 = shifts[static_cast<size_t>(y0) * grid_w + x1];
    const TileShift& s01 = shifts[static_cast<size_t>(y1) * grid_w + x0];
    const TileShift& s11 = shifts[static_cast<size_t>(y1) * grid_w + x1];

    TileShift out;
    out.dx = (s00.dx * (1.0f - tx) + s10.dx * tx) * (1.0f - ty) +
             (s01.dx * (1.0f - tx) + s11.dx * tx) * ty;
    out.dy = (s00.dy * (1.0f - tx) + s10.dy * tx) * (1.0f - ty) +
             (s01.dy * (1.0f - tx) + s11.dy * tx) * ty;
    out.cost = (s00.cost * (1.0f - tx) + s10.cost * tx) * (1.0f - ty) +
               (s01.cost * (1.0f - tx) + s11.cost * tx) * ty;
    return out;
}

uint32_t selectSharpestReferenceFrame(const std::vector<const RawImage*>& burst,
                                      const std::vector<float>& frame_ev_scales) {
    if (burst.size() <= 1) {
        return 0;
    }
    const bool has_scales = (frame_ev_scales.size() == burst.size());
    uint32_t best_idx = 0;
    double best_score = -1.0;
    for (uint32_t i = 0; i < burst.size(); ++i) {
        if (!burst[i] || !burst[i]->valid()) {
            continue;
        }
        const auto& r = *burst[i];
        const float ev_scale =
            (has_scales && std::isfinite(frame_ev_scales[i]) && frame_ev_scales[i] > 0.0f)
                ? std::clamp(frame_ev_scales[i], 0.25f, 4.0f)
                : 1.0f;
        const float clip_dn = r.white_level * 0.94f;
        uint32_t x0 = r.width / 4U;
        uint32_t x1 = std::max(x0 + 4U, (r.width * 3U) / 4U);
        uint32_t y0 = r.height / 4U;
        uint32_t y1 = std::max(y0 + 4U, (r.height * 3U) / 4U);
        double energy = 0.0;
        uint64_t cnt = 0;
        RawImage::ScopedCpuReadSync cpu_sync(r.pixels.empty() ? &r : nullptr);
        for (uint32_t y = y0; y + 2U < y1; y += 4U) {
            for (uint32_t x = x0; x + 2U < x1; x += 4U) {
                const float c = static_cast<float>(r.samplePixel(x, y));
                const float rx = static_cast<float>(r.samplePixel(x + 2U, y));
                const float ry = static_cast<float>(r.samplePixel(x, y + 2U));
                if (has_scales && (c >= clip_dn || rx >= clip_dn || ry >= clip_dn)) {
                    continue;
                }
                const float gx = (rx - c) * ev_scale;
                const float gy = (ry - c) * ev_scale;
                energy += static_cast<double>(gx * gx + gy * gy);
                cnt++;
            }
        }
        double score = cnt > 0 ? energy / static_cast<double>(cnt) : 0.0;
        if (score > best_score) {
            best_score = score;
            best_idx = i;
        }
    }
    return best_idx;
}

uint32_t selectSharpestReferenceFrame(const std::vector<RawImage>& burst) {
    std::vector<const RawImage*> ptrs;
    ptrs.reserve(burst.size());
    for (const auto& img : burst) {
        ptrs.push_back(&img);
    }
    return selectSharpestReferenceFrame(ptrs);
}

Status alignFramePyramid(const std::vector<float>& ref_luma, const std::vector<float>& alt_luma,
                         uint32_t qw, uint32_t qh, const BurstAlignConfig& cfg,
                         TileMotionField* out_field) {
    if (!out_field || qw < 8U || qh < 8U ||
        ref_luma.size() != static_cast<size_t>(qw) * qh ||
        alt_luma.size() != static_cast<size_t>(qw) * qh) {
        return Status::Error(ErrorCode::InvalidArgument, "invalid alignment luma planes");
    }
    TileWorkerPool& pool = sharedBurstPool();
    auto ref_pyr = buildGaussianPyramid(ref_luma, qw, qh, cfg.pyramid_levels, pool);
    return alignFrameWithRefPyramid(ref_pyr, alt_luma, qw, qh, cfg, pool, out_field);
}

Status mergeHdrPlusBurst(const std::vector<RawImage>& burst, const SensorProfile& profile,
                         const BurstAlignConfig& cfg, BurstMergeResult* out_result) {
    std::vector<const RawImage*> ptrs;
    ptrs.reserve(burst.size());
    for (const auto& img : burst) {
        ptrs.push_back(&img);
    }
    return mergeHdrPlusBurst(ptrs, profile, cfg, out_result);
}

Status mergeHdrPlusBurst(const std::vector<const RawImage*>& burst, const SensorProfile& profile,
                         const BurstAlignConfig& cfg, BurstMergeResult* out_result) {
    if (!out_result || burst.empty() || !burst[0]) {
        return Status::Error(ErrorCode::InvalidArgument, "empty burst or null output");
    }
    const RawImage& first = *burst[0];
    if (!first.hasUnpackedRaw16() || (first.width & 1U) != 0 || (first.height & 1U) != 0 ||
        first.is_quad_bayer) {
        return Status::Error(ErrorCode::InvalidArgument,
                             "invalid burst frame dimensions or unsupported quad-bayer burst");
    }
    for (size_t i = 1; i < burst.size(); ++i) {
        if (!burst[i] || !burst[i]->hasUnpackedRaw16() || burst[i]->width != first.width ||
            burst[i]->height != first.height || burst[i]->is_quad_bayer) {
            return Status::Error(ErrorCode::InvalidArgument, "mismatched burst frame dimensions");
        }
    }

    uint32_t ref_idx = 0;
    if (cfg.ref_frame_index >= 0 && static_cast<size_t>(cfg.ref_frame_index) < burst.size()) {
        ref_idx = static_cast<uint32_t>(cfg.ref_frame_index);
    } else {
        ref_idx = selectSharpestReferenceFrame(burst, cfg.frame_ev_scales);
    }

    if (burst.size() == 1) {
        out_result->merged_raw = *burst[0];
        out_result->reference_index = 0;
        out_result->motion_fields.clear();
        out_result->mean_abs_shift_px = 0.0f;
        out_result->ghost_rejection_fraction = 0.0f;
        out_result->estimated_snr_gain_db = 0.0f;
        return Status::Ok();
    }

    uint32_t w = first.width;
    uint32_t h = first.height;
    uint32_t qw = w / 2U;
    uint32_t qh = h / 2U;
    size_t qn = static_cast<size_t>(qw) * qh;
    size_t nframes = burst.size();

    TileWorkerPool& pool = sharedBurstPool();
    std::vector<std::array<std::vector<float>, 4>> subplanes(nframes);
    std::vector<std::vector<float>> lumas(nframes);
    const bool has_ev_scales = (cfg.frame_ev_scales.size() == nframes);
    const float ref_scale =
        (has_ev_scales && std::isfinite(cfg.frame_ev_scales[ref_idx]) &&
         cfg.frame_ev_scales[ref_idx] > 0.0f)
            ? cfg.frame_ev_scales[ref_idx]
            : 1.0f;
    for (size_t i = 0; i < nframes; ++i) {
        float ev_scale = 1.0f;
        if (has_ev_scales && i != ref_idx && std::isfinite(cfg.frame_ev_scales[i]) &&
            cfg.frame_ev_scales[i] > 0.0f) {
            ev_scale = std::clamp(cfg.frame_ev_scales[i] / ref_scale, 0.25f, 4.0f);
        }
        splitBayerSubplanes(*burst[i], &subplanes[i], &lumas[i], pool, ev_scale);
    }

    std::vector<TileMotionField> fields(nframes);
    auto ref_pyr = buildGaussianPyramid(lumas[ref_idx], qw, qh, cfg.pyramid_levels, pool);
    double shift_sum = 0.0;
    uint64_t shift_cnt = 0;
    for (size_t i = 0; i < nframes; ++i) {
        if (i == ref_idx) {
            uint32_t stride = kDctN / 2U;
            fields[i].tile_size = kDctN;
            fields[i].stride = stride;
            fields[i].grid_w = (qw <= kDctN) ? 1U : ((qw - kDctN + stride - 1U) / stride + 1U);
            fields[i].grid_h = (qh <= kDctN) ? 1U : ((qh - kDctN + stride - 1U) / stride + 1U);
            fields[i].shifts.assign(static_cast<size_t>(fields[i].grid_w) * fields[i].grid_h, {});
            continue;
        }
        Status st = alignFrameWithRefPyramid(ref_pyr, lumas[i], qw, qh, cfg, pool, &fields[i]);
        if (!st.ok()) {
            return st;
        }
        for (const auto& s : fields[i].shifts) {
            shift_sum += static_cast<double>(std::hypot(s.dx, s.dy) * 2.0f);
            shift_cnt++;
        }
    }

    const uint32_t stride = kDctN / 2U;
    const uint32_t grid_w = fields[ref_idx].grid_w;
    const uint32_t grid_h = fields[ref_idx].grid_h;
    const auto& tbl = dctTables();
    float inv_n = 1.0f / static_cast<float>(nframes);
    float wiener_c = std::max(cfg.wiener_c, 0.5f);

    std::array<std::vector<float>, 4> merged_planes;
    for (uint32_t ch = 0; ch < 4U; ++ch) {
        merged_planes[ch].assign(qn, 0.0f);
    }
    std::vector<float> weight_acc(qn, 0.0f);

    struct MergeAcc {
        double shrink_sum = 0.0;
        uint64_t shrink_cnt = 0;
        double eff_weight_sq_sum = 0.0;
        uint64_t eff_weight_cnt = 0;
    };
    std::vector<MergeAcc> accs(pool.threadCount());

    const uint32_t max_tx = (qw > kDctN) ? (qw - kDctN) : 0U;
    const uint32_t max_ty = (qh > kDctN) ? (qh - kDctN) : 0U;
    const bool need_cls2_x =
        (grid_w >= 3U) && (std::min((grid_w - 1U) * stride, max_tx) < (grid_w - 3U) * stride + kDctN);
    const bool need_cls2_y =
        (grid_h >= 3U) && (std::min((grid_h - 1U) * stride, max_ty) < (grid_h - 3U) * stride + kDctN);

    for (uint32_t cls_y = 0; cls_y < 3U; ++cls_y) {
        if (cls_y == 2U && !need_cls2_y) {
            continue;
        }
        const uint32_t gy_base = (cls_y == 2U) ? (grid_h - 1U) : cls_y;
        const uint32_t gy_step = (cls_y == 2U) ? 1U : 2U;
        const uint32_t cnt_y =
            (cls_y == 2U) ? 1U : ((grid_h > cls_y) ? ((grid_h - cls_y + 1U) / 2U) : 0U);
        if (cnt_y == 0U) {
            continue;
        }
        for (uint32_t cls_x = 0; cls_x < 3U; ++cls_x) {
            if (cls_x == 2U && !need_cls2_x) {
                continue;
            }
            const uint32_t gx_base = (cls_x == 2U) ? (grid_w - 1U) : cls_x;
            const uint32_t gx_step = (cls_x == 2U) ? 1U : 2U;
            const uint32_t cnt_x =
                (cls_x == 2U) ? 1U : ((grid_w > cls_x) ? ((grid_w - cls_x + 1U) / 2U) : 0U);
            if (cnt_x == 0U) {
                continue;
            }
            const uint32_t pass_parity = cls_y * 3U + cls_x;
            pool.parallelFor(0U, cnt_y, 2U, [&](uint32_t iy0, uint32_t iy1, uint32_t wid) {
                auto& acc = accs[wid];
                alignas(16) float ref_tile[kDctN * kDctN];
                alignas(16) float alt_tile[kDctN * kDctN];
                alignas(16) float ref_dct[kDctN * kDctN];
                alignas(16) float alt_dct[kDctN * kDctN];
                alignas(16) float merged_dct[kDctN * kDctN];
                alignas(16) float merged_spatial[kDctN * kDctN];

                for (uint32_t iy = iy0; iy < iy1; ++iy) {
                    const uint32_t gy = gy_base + iy * gy_step;
                    if (gy >= grid_h) {
                        continue;
                    }
                    const uint32_t ty = std::min(gy * stride, max_ty);
                    const uint32_t py =
                        (gy == grid_h - 1U && gy >= 2U && ty < (gy - 2U) * stride + kDctN)
                            ? 2U
                            : (gy & 1U);
                    for (uint32_t ix = 0; ix < cnt_x; ++ix) {
                        const uint32_t gx = gx_base + ix * gx_step;
                        if (gx >= grid_w) {
                            continue;
                        }
                        const uint32_t tx = std::min(gx * stride, max_tx);
                        const uint32_t px =
                            (gx == grid_w - 1U && gx >= 2U && tx < (gx - 2U) * stride + kDctN)
                                ? 2U
                                : (gx & 1U);
                        if (py * 3U + px != pass_parity) {
                            continue;
                        }
                        const size_t tile_idx = static_cast<size_t>(gy) * grid_w + gx;

                        for (uint32_t r = 0; r < kDctN; ++r) {
                            const uint32_t sy = std::min(ty + r, qh - 1U);
                            float* wrow = weight_acc.data() + static_cast<size_t>(sy) * qw;
                            const float wr = tbl.window[r];
                            for (uint32_t c = 0; c < kDctN; ++c) {
                                const uint32_t sx = std::min(tx + c, qw - 1U);
                                wrow[sx] += wr * tbl.window[c];
                            }
                        }

                        for (uint32_t ch = 0; ch < 4U; ++ch) {
                            const auto& rplane = subplanes[ref_idx][ch];
                            float mean_sig = 0.0f;
                            float max_sig = 0.0f;
                            for (uint32_t r = 0; r < kDctN; ++r) {
                                const uint32_t sy = std::min(ty + r, qh - 1U);
                                const float* rrow = rplane.data() + static_cast<size_t>(sy) * qw;
                                for (uint32_t c = 0; c < kDctN; ++c) {
                                    const uint32_t sx = std::min(tx + c, qw - 1U);
                                    const float v = rrow[sx];
                                    ref_tile[r * kDctN + c] = v;
                                    mean_sig += v;
                                    max_sig = std::max(max_sig, v);
                                }
                            }
                            mean_sig *= (1.0f / static_cast<float>(kDctN * kDctN));

                            dct2d16(ref_tile, ref_dct);
                            for (uint32_t k = 0; k < kDctN * kDctN; ++k) {
                                merged_dct[k] = ref_dct[k];
                            }

                            const float noise_var = profile.noise_model.variance(
                                std::max(mean_sig, 0.0f), cfg.analog_gain, cfg.sensor_temp_c);
                            const float c_sigma2 = wiener_c * noise_var;
                            const float hi_guard = max_sig > 0.94f ? 0.35f : 1.0f;

                            double ref_w = static_cast<double>(inv_n);
                            double alt_w_sq = 0.0;

                            for (size_t i = 0; i < nframes; ++i) {
                                if (i == ref_idx) {
                                    continue;
                                }
                                const TileShift& sh = fields[i].shifts[tile_idx];
                                const auto& aplane = subplanes[i][ch];
                                const float sdx = std::isfinite(sh.dx) ? std::round(sh.dx) : 0.0f;
                                const float sdy = std::isfinite(sh.dy) ? std::round(sh.dy) : 0.0f;
                                const float bx = static_cast<float>(tx) + sdx;
                                const float by = static_cast<float>(ty) + sdy;
                                if (bx >= 0.0f && by >= 0.0f &&
                                    bx + static_cast<float>(kDctN) <= static_cast<float>(qw - 1U) &&
                                    by + static_cast<float>(kDctN) <= static_cast<float>(qh - 1U)) {
                                    const uint32_t bx_i = static_cast<uint32_t>(bx);
                                    const uint32_t by_i = static_cast<uint32_t>(by);
                                    const float ft_x = bx - static_cast<float>(bx_i);
                                    const float ft_y = by - static_cast<float>(by_i);
                                    const float w00 = (1.0f - ft_x) * (1.0f - ft_y);
                                    const float w10 = ft_x * (1.0f - ft_y);
                                    const float w01 = (1.0f - ft_x) * ft_y;
                                    const float w11 = ft_x * ft_y;
                                    const float* aptr = aplane.data();
#if defined(__aarch64__)
                                    const float32x4_t vw00 = vdupq_n_f32(w00);
                                    const float32x4_t vw10 = vdupq_n_f32(w10);
                                    const float32x4_t vw01 = vdupq_n_f32(w01);
                                    const float32x4_t vw11 = vdupq_n_f32(w11);
                                    for (uint32_t r = 0; r < kDctN; ++r) {
                                        const float* r0 =
                                            aptr + static_cast<size_t>(by_i + r) * qw + bx_i;
                                        const float* r1 = r0 + qw;
                                        float* dst_row = alt_tile + r * kDctN;
                                        for (uint32_t c = 0; c < kDctN; c += 4U) {
                                            float32x4_t s = vmulq_f32(vw00, vld1q_f32(r0 + c));
                                            s = vfmaq_f32(s, vw10, vld1q_f32(r0 + c + 1U));
                                            s = vfmaq_f32(s, vw01, vld1q_f32(r1 + c));
                                            s = vfmaq_f32(s, vw11, vld1q_f32(r1 + c + 1U));
                                            vst1q_f32(dst_row + c, s);
                                        }
                                    }
#else
                                    for (uint32_t r = 0; r < kDctN; ++r) {
                                        const float* r0 =
                                            aptr + static_cast<size_t>(by_i + r) * qw + bx_i;
                                        const float* r1 = r0 + qw;
                                        float* dst_row = alt_tile + r * kDctN;
                                        for (uint32_t c = 0; c < kDctN; ++c) {
                                            dst_row[c] = w00 * r0[c] + w10 * r0[c + 1U] +
                                                         w01 * r1[c] + w11 * r1[c + 1U];
                                        }
                                    }
#endif
                                } else {
                                    for (uint32_t r = 0; r < kDctN; ++r) {
                                        const float fy = by + static_cast<float>(r);
                                        for (uint32_t c = 0; c < kDctN; ++c) {
                                            const float fx = bx + static_cast<float>(c);
                                            alt_tile[r * kDctN + c] =
                                                sampleBilinearClamped(aplane, qw, qh, fx, fy);
                                        }
                                    }
                                }

                                dct2d16(alt_tile, alt_dct);
                                const float dc_diff = alt_dct[0] - ref_dct[0];
                                const float dc_d2 = (dc_diff * dc_diff) /
                                                    static_cast<float>(kDctN * kDctN);
                                const float dc_gate = (c_sigma2 * 4.0f) / (dc_d2 + c_sigma2 * 4.0f);

                                double tile_w_alt_sum = 0.0;
                                for (uint32_t k = 0; k < kDctN * kDctN; ++k) {
                                    const float d = alt_dct[k] - ref_dct[k];
                                    const float d2 = d * d;
                                    const float shrink = d2 / (d2 + c_sigma2);
                                    const float w_alt = (1.0f - shrink) * dc_gate * hi_guard;
                                    merged_dct[k] += ref_dct[k] + w_alt * d;
                                    acc.shrink_sum += static_cast<double>(1.0f - w_alt);
                                    acc.shrink_cnt++;
                                    tile_w_alt_sum += static_cast<double>(w_alt);
                                }
                                const double mean_w_alt =
                                    tile_w_alt_sum / static_cast<double>(kDctN * kDctN);
                                ref_w += (1.0 - mean_w_alt) * static_cast<double>(inv_n);
                                const double aw = mean_w_alt * static_cast<double>(inv_n);
                                alt_w_sq += aw * aw;
                            }

                            acc.eff_weight_sq_sum += ref_w * ref_w + alt_w_sq;
                            acc.eff_weight_cnt++;

                            for (uint32_t k = 0; k < kDctN * kDctN; ++k) {
                                merged_dct[k] *= inv_n;
                            }
                            if (cfg.enable_spatial_wiener) {
                                for (uint32_t r = 0; r < kDctN; ++r) {
                                    for (uint32_t c = 0; c < kDctN; ++c) {
                                        if (r == 0U && c == 0U) {
                                            continue;
                                        }
                                        const float freq =
                                            static_cast<float>(r + c) * (1.0f / 30.0f);
                                        const float sp_t =
                                            c_sigma2 * inv_n * (0.16f + 0.92f * freq * freq);
                                        const float v = merged_dct[r * kDctN + c];
                                        const float p2 = v * v;
                                        merged_dct[r * kDctN + c] = v * (p2 / (p2 + sp_t));
                                    }
                                }
                            }
                            idct2d16(merged_dct, merged_spatial);

                            for (uint32_t r = 0; r < kDctN; ++r) {
                                const uint32_t sy = std::min(ty + r, qh - 1U);
                                float* mrow = merged_planes[ch].data() + static_cast<size_t>(sy) * qw;
                                const float wr = tbl.window[r];
                                for (uint32_t c = 0; c < kDctN; ++c) {
                                    const uint32_t sx = std::min(tx + c, qw - 1U);
                                    mrow[sx] += wr * tbl.window[c] *
                                                merged_spatial[r * kDctN + c];
                                }
                            }
                        }
                    }
                }
            });
        }
    }

    double shrink_sum = 0.0;
    uint64_t shrink_cnt = 0;
    double eff_weight_sq_sum = 0.0;
    uint64_t eff_weight_cnt = 0;
    for (const auto& acc : accs) {
        shrink_sum += acc.shrink_sum;
        shrink_cnt += acc.shrink_cnt;
        eff_weight_sq_sum += acc.eff_weight_sq_sum;
        eff_weight_cnt += acc.eff_weight_cnt;
    }

    RawImage merged = *burst[ref_idx];
    merged.pixels.resize(static_cast<size_t>(w) * h);
    std::array<uint8_t, 4> cfa_map = {
        cfaChannelAt(merged.cfa, 0, 0),
        cfaChannelAt(merged.cfa, 1, 0),
        cfaChannelAt(merged.cfa, 0, 1),
        cfaChannelAt(merged.cfa, 1, 1),
    };
    std::array<float, 4> bl{};
    std::array<float, 4> span{};
    for (uint32_t c = 0; c < 4U; ++c) {
        bl[c] = merged.black_level[cfa_map[c]];
        span[c] = std::max(merged.white_level - bl[c], 1.0f);
    }
    const long max_dn = std::clamp(static_cast<long>(std::lround(merged.white_level)), 1L, 65535L);
    pool.parallelFor(0U, qh, 32U, [&](uint32_t y0, uint32_t y1, uint32_t) {
        for (uint32_t y = y0; y < y1; ++y) {
            size_t r0 = static_cast<size_t>(y * 2U) * w;
            size_t r1 = static_cast<size_t>(y * 2U + 1U) * w;
            size_t qo = static_cast<size_t>(y) * qw;
            for (uint32_t x = 0; x < qw; ++x) {
                float inv_w = 1.0f / std::max(weight_acc[qo + x], 1e-6f);
                uint32_t bx = x * 2U;
                merged.pixels[r0 + bx] = static_cast<uint16_t>(std::clamp(
                    std::lround(merged_planes[0][qo + x] * inv_w * span[0] + bl[0]), 0L, max_dn));
                merged.pixels[r0 + bx + 1U] = static_cast<uint16_t>(std::clamp(
                    std::lround(merged_planes[1][qo + x] * inv_w * span[1] + bl[1]), 0L, max_dn));
                merged.pixels[r1 + bx] = static_cast<uint16_t>(std::clamp(
                    std::lround(merged_planes[2][qo + x] * inv_w * span[2] + bl[2]), 0L, max_dn));
                merged.pixels[r1 + bx + 1U] = static_cast<uint16_t>(std::clamp(
                    std::lround(merged_planes[3][qo + x] * inv_w * span[3] + bl[3]), 0L, max_dn));
            }
        }
    });

    out_result->merged_raw = std::move(merged);
    out_result->reference_index = ref_idx;
    out_result->motion_fields = std::move(fields);
    out_result->mean_abs_shift_px =
        shift_cnt > 0 ? static_cast<float>(shift_sum / static_cast<double>(shift_cnt)) : 0.0f;
    out_result->ghost_rejection_fraction =
        shrink_cnt > 0 ? static_cast<float>(shrink_sum / static_cast<double>(shrink_cnt)) : 0.0f;
    if (eff_weight_cnt > 0) {
        double var_ratio = std::max(eff_weight_sq_sum / static_cast<double>(eff_weight_cnt), 1e-4);
        out_result->estimated_snr_gain_db = static_cast<float>(-10.0 * std::log10(var_ratio));
    } else {
        out_result->estimated_snr_gain_db = 0.0f;
    }
    return Status::Ok();
}

}
