/*
 * SPDX-FileCopyrightText: 2026 The LineageOS Project
 * SPDX-License-Identifier: Apache-2.0
 */

#include "mindone/cam/JpegEncoder.h"
#include "mindone/cam/TileWorkerPool.h"

#if defined(__aarch64__)
#include <arm_neon.h>
#endif

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <fstream>
#include <sstream>

namespace mindone::cam {

namespace {

constexpr uint8_t kZigZag[64] = {
    0,  1,  8,  16, 9,  2,  3,  10, 17, 24, 32, 25, 18, 11, 4,  5,
    12, 19, 26, 33, 40, 48, 41, 34, 27, 20, 13, 6,  7,  14, 21, 28,
    35, 42, 49, 56, 57, 50, 43, 36, 29, 22, 15, 23, 30, 37, 44, 51,
    58, 59, 52, 45, 38, 31, 39, 46, 53, 60, 61, 54, 47, 55, 62, 63,
};

constexpr uint8_t kBaseQuantLum[64] = {
    16, 11, 10, 16, 24,  40,  51,  61,  12, 12, 14, 19, 26,  58,  60,  55,
    14, 13, 16, 24, 40,  57,  69,  56,  14, 17, 22, 29, 51,  87,  80,  62,
    18, 22, 37, 56, 68,  109, 103, 77,  24, 35, 55, 64, 81,  104, 113, 92,
    49, 64, 78, 87, 103, 121, 120, 101, 72, 92, 95, 98, 112, 100, 103, 99,
};

constexpr uint8_t kBaseQuantChroma[64] = {
    17, 18, 24, 47, 99, 99, 99, 99, 18, 21, 26, 66, 99, 99, 99, 99,
    24, 26, 56, 99, 99, 99, 99, 99, 47, 66, 99, 99, 99, 99, 99, 99,
    99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99,
    99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99,
};

constexpr uint8_t kDcLumBits[16] = {0, 1, 5, 1, 1, 1, 1, 1, 1, 0, 0, 0, 0, 0, 0, 0};
constexpr uint8_t kDcLumVals[12] = {0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11};

constexpr uint8_t kDcChromaBits[16] = {0, 3, 1, 1, 1, 1, 1, 1, 1, 1, 1, 0, 0, 0, 0, 0};
constexpr uint8_t kDcChromaVals[12] = {0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11};

constexpr uint8_t kAcLumBits[16] = {0, 2, 1, 3, 3, 2, 4, 3, 5, 5, 4, 4, 0, 0, 1, 125};
constexpr uint8_t kAcLumVals[162] = {
    0x01, 0x02, 0x03, 0x00, 0x04, 0x11, 0x05, 0x12, 0x21, 0x31, 0x41, 0x06, 0x13, 0x51, 0x61, 0x07,
    0x22, 0x71, 0x14, 0x32, 0x81, 0x91, 0xA1, 0x08, 0x23, 0x42, 0xB1, 0xC1, 0x15, 0x52, 0xD1, 0xF0,
    0x24, 0x33, 0x62, 0x72, 0x82, 0x09, 0x0A, 0x16, 0x17, 0x18, 0x19, 0x1A, 0x25, 0x26, 0x27, 0x28,
    0x29, 0x2A, 0x34, 0x35, 0x36, 0x37, 0x38, 0x39, 0x3A, 0x43, 0x44, 0x45, 0x46, 0x47, 0x48, 0x49,
    0x4A, 0x53, 0x54, 0x55, 0x56, 0x57, 0x58, 0x59, 0x5A, 0x63, 0x64, 0x65, 0x66, 0x67, 0x68, 0x69,
    0x6A, 0x73, 0x74, 0x75, 0x76, 0x77, 0x78, 0x79, 0x7A, 0x83, 0x84, 0x85, 0x86, 0x87, 0x88, 0x89,
    0x8A, 0x92, 0x93, 0x94, 0x95, 0x96, 0x97, 0x98, 0x99, 0x9A, 0xA2, 0xA3, 0xA4, 0xA5, 0xA6, 0xA7,
    0xA8, 0xA9, 0xAA, 0xB2, 0xB3, 0xB4, 0xB5, 0xB6, 0xB7, 0xB8, 0xB9, 0xBA, 0xC2, 0xC3, 0xC4, 0xC5,
    0xC6, 0xC7, 0xC8, 0xC9, 0xCA, 0xD2, 0xD3, 0xD4, 0xD5, 0xD6, 0xD7, 0xD8, 0xD9, 0xDA, 0xE1, 0xE2,
    0xE3, 0xE4, 0xE5, 0xE6, 0xE7, 0xE8, 0xE9, 0xEA, 0xF1, 0xF2, 0xF3, 0xF4, 0xF5, 0xF6, 0xF7, 0xF8,
    0xF9, 0xFA,
};

constexpr uint8_t kAcChromaBits[16] = {0, 2, 1, 2, 4, 4, 3, 4, 7, 5, 4, 4, 0, 1, 2, 119};
constexpr uint8_t kAcChromaVals[162] = {
    0x00, 0x01, 0x02, 0x03, 0x11, 0x04, 0x05, 0x21, 0x31, 0x06, 0x12, 0x41, 0x51, 0x07, 0x61, 0x71,
    0x13, 0x22, 0x32, 0x81, 0x08, 0x14, 0x42, 0x91, 0xA1, 0xB1, 0xC1, 0x09, 0x23, 0x33, 0x52, 0xF0,
    0x15, 0x62, 0x72, 0xD1, 0x0A, 0x16, 0x24, 0x34, 0xE1, 0x25, 0xF1, 0x17, 0x18, 0x19, 0x1A, 0x26,
    0x27, 0x28, 0x29, 0x2A, 0x35, 0x36, 0x37, 0x38, 0x39, 0x3A, 0x43, 0x44, 0x45, 0x46, 0x47, 0x48,
    0x49, 0x4A, 0x53, 0x54, 0x55, 0x56, 0x57, 0x58, 0x59, 0x5A, 0x63, 0x64, 0x65, 0x66, 0x67, 0x68,
    0x69, 0x6A, 0x73, 0x74, 0x75, 0x76, 0x77, 0x78, 0x79, 0x7A, 0x82, 0x83, 0x84, 0x85, 0x86, 0x87,
    0x88, 0x89, 0x8A, 0x92, 0x93, 0x94, 0x95, 0x96, 0x97, 0x98, 0x99, 0x9A, 0xA2, 0xA3, 0xA4, 0xA5,
    0xA6, 0xA7, 0xA8, 0xA9, 0xAA, 0xB2, 0xB3, 0xB4, 0xB5, 0xB6, 0xB7, 0xB8, 0xB9, 0xBA, 0xC2, 0xC3,
    0xC4, 0xC5, 0xC6, 0xC7, 0xC8, 0xC9, 0xCA, 0xD2, 0xD3, 0xD4, 0xD5, 0xD6, 0xD7, 0xD8, 0xD9, 0xDA,
    0xE2, 0xE3, 0xE4, 0xE5, 0xE6, 0xE7, 0xE8, 0xE9, 0xEA, 0xF2, 0xF3, 0xF4, 0xF5, 0xF6, 0xF7, 0xF8,
    0xF9, 0xFA,
};

struct HuffCode {
    uint16_t code = 0;
    uint8_t bits = 0;
};

struct HuffTable {
    std::array<HuffCode, 256> entries{};
};

HuffTable buildHuffTable(const uint8_t bits[16], const uint8_t* vals) {
    HuffTable tbl;
    uint32_t code = 0;
    size_t idx = 0;
    for (uint8_t len = 1; len <= 16; ++len) {
        for (uint8_t k = 0; k < bits[len - 1]; ++k) {
            uint8_t sym = vals[idx++];
            tbl.entries[sym] = {static_cast<uint16_t>(code), len};
            ++code;
        }
        code <<= 1U;
    }
    return tbl;
}

constexpr float kAanScale[8] = {
    1.0f,
    1.387039845f,
    1.306562965f,
    1.175875602f,
    1.0f,
    0.785694958f,
    0.541196100f,
    0.275899379f,
};

void buildAanInvQuantTable(const uint8_t qtable_zz[64], float inv_q_zz[64]) {
    for (size_t i = 0; i < 64; ++i) {
        const size_t idx = kZigZag[i];
        const size_t v = idx >> 3U;
        const size_t u = idx & 7U;
        inv_q_zz[i] = 1.0f / (8.0f * kAanScale[u] * kAanScale[v] * static_cast<float>(qtable_zz[i]));
    }
}

#if defined(__aarch64__)
inline void transpose4x4Neon(float32x4_t& r0, float32x4_t& r1,
                             float32x4_t& r2, float32x4_t& r3) {
    const float32x4_t t0 = vtrn1q_f32(r0, r1);
    const float32x4_t t1 = vtrn2q_f32(r0, r1);
    const float32x4_t t2 = vtrn1q_f32(r2, r3);
    const float32x4_t t3 = vtrn2q_f32(r2, r3);
    r0 = vcombine_f32(vget_low_f32(t0), vget_low_f32(t2));
    r1 = vcombine_f32(vget_low_f32(t1), vget_low_f32(t3));
    r2 = vcombine_f32(vget_high_f32(t0), vget_high_f32(t2));
    r3 = vcombine_f32(vget_high_f32(t1), vget_high_f32(t3));
}

inline void aan8ColNeon(float32x4_t& r0, float32x4_t& r1, float32x4_t& r2, float32x4_t& r3,
                        float32x4_t& r4, float32x4_t& r5, float32x4_t& r6, float32x4_t& r7) {
    constexpr float kC1 = 0.707106781f;
    constexpr float kC2 = 0.382683433f;
    constexpr float kC3 = 0.541196100f;
    constexpr float kC4 = 1.306562965f;

    const float32x4_t t0 = vaddq_f32(r0, r7);
    const float32x4_t t7 = vsubq_f32(r0, r7);
    const float32x4_t t1 = vaddq_f32(r1, r6);
    const float32x4_t t6 = vsubq_f32(r1, r6);
    const float32x4_t t2 = vaddq_f32(r2, r5);
    const float32x4_t t5 = vsubq_f32(r2, r5);
    const float32x4_t t3 = vaddq_f32(r3, r4);
    const float32x4_t t4 = vsubq_f32(r3, r4);

    const float32x4_t t10 = vaddq_f32(t0, t3);
    const float32x4_t t13 = vsubq_f32(t0, t3);
    const float32x4_t t11 = vaddq_f32(t1, t2);
    const float32x4_t t12 = vsubq_f32(t1, t2);

    r0 = vaddq_f32(t10, t11);
    r4 = vsubq_f32(t10, t11);
    const float32x4_t z1 = vmulq_n_f32(vaddq_f32(t12, t13), kC1);
    r2 = vaddq_f32(t13, z1);
    r6 = vsubq_f32(t13, z1);

    const float32x4_t u10 = vaddq_f32(t4, t5);
    const float32x4_t u11 = vaddq_f32(t5, t6);
    const float32x4_t u12 = vaddq_f32(t6, t7);
    const float32x4_t z5 = vmulq_n_f32(vsubq_f32(u10, u12), kC2);
    const float32x4_t z2 = vfmaq_n_f32(z5, u10, kC3);
    const float32x4_t z4 = vfmaq_n_f32(z5, u12, kC4);
    const float32x4_t z3 = vmulq_n_f32(u11, kC1);
    const float32x4_t z11 = vaddq_f32(t7, z3);
    const float32x4_t z13 = vsubq_f32(t7, z3);

    r5 = vaddq_f32(z13, z2);
    r3 = vsubq_f32(z13, z2);
    r1 = vaddq_f32(z11, z4);
    r7 = vsubq_f32(z11, z4);
}
#endif

void fdct8x8Aan(const float in[64], float out[64]) {
#if defined(__aarch64__)
    float32x4_t a0 = vld1q_f32(in + 0 * 8);
    float32x4_t a1 = vld1q_f32(in + 1 * 8);
    float32x4_t a2 = vld1q_f32(in + 2 * 8);
    float32x4_t a3 = vld1q_f32(in + 3 * 8);
    float32x4_t a4 = vld1q_f32(in + 4 * 8);
    float32x4_t a5 = vld1q_f32(in + 5 * 8);
    float32x4_t a6 = vld1q_f32(in + 6 * 8);
    float32x4_t a7 = vld1q_f32(in + 7 * 8);

    float32x4_t b0 = vld1q_f32(in + 0 * 8 + 4);
    float32x4_t b1 = vld1q_f32(in + 1 * 8 + 4);
    float32x4_t b2 = vld1q_f32(in + 2 * 8 + 4);
    float32x4_t b3 = vld1q_f32(in + 3 * 8 + 4);
    float32x4_t b4 = vld1q_f32(in + 4 * 8 + 4);
    float32x4_t b5 = vld1q_f32(in + 5 * 8 + 4);
    float32x4_t b6 = vld1q_f32(in + 6 * 8 + 4);
    float32x4_t b7 = vld1q_f32(in + 7 * 8 + 4);

    aan8ColNeon(a0, a1, a2, a3, a4, a5, a6, a7);
    aan8ColNeon(b0, b1, b2, b3, b4, b5, b6, b7);

    transpose4x4Neon(a0, a1, a2, a3);
    transpose4x4Neon(a4, a5, a6, a7);
    transpose4x4Neon(b0, b1, b2, b3);
    transpose4x4Neon(b4, b5, b6, b7);

    aan8ColNeon(a0, a1, a2, a3, b0, b1, b2, b3);
    aan8ColNeon(a4, a5, a6, a7, b4, b5, b6, b7);

    transpose4x4Neon(a0, a1, a2, a3);
    transpose4x4Neon(a4, a5, a6, a7);
    transpose4x4Neon(b0, b1, b2, b3);
    transpose4x4Neon(b4, b5, b6, b7);

    vst1q_f32(out + 0 * 8, a0);
    vst1q_f32(out + 1 * 8, a1);
    vst1q_f32(out + 2 * 8, a2);
    vst1q_f32(out + 3 * 8, a3);
    vst1q_f32(out + 4 * 8, a4);
    vst1q_f32(out + 5 * 8, a5);
    vst1q_f32(out + 6 * 8, a6);
    vst1q_f32(out + 7 * 8, a7);

    vst1q_f32(out + 0 * 8 + 4, b0);
    vst1q_f32(out + 1 * 8 + 4, b1);
    vst1q_f32(out + 2 * 8 + 4, b2);
    vst1q_f32(out + 3 * 8 + 4, b3);
    vst1q_f32(out + 4 * 8 + 4, b4);
    vst1q_f32(out + 5 * 8 + 4, b5);
    vst1q_f32(out + 6 * 8 + 4, b6);
    vst1q_f32(out + 7 * 8 + 4, b7);
#else
    constexpr float kC1 = 0.707106781f;
    constexpr float kC2 = 0.382683433f;
    constexpr float kC3 = 0.541196100f;
    constexpr float kC4 = 1.306562965f;

    float tmp[64];
    for (size_t r = 0; r < 8; ++r) {
        const float* s = in + r * 8;
        const float t0 = s[0] + s[7];
        const float t7 = s[0] - s[7];
        const float t1 = s[1] + s[6];
        const float t6 = s[1] - s[6];
        const float t2 = s[2] + s[5];
        const float t5 = s[2] - s[5];
        const float t3 = s[3] + s[4];
        const float t4 = s[3] - s[4];

        const float t10 = t0 + t3;
        const float t13 = t0 - t3;
        const float t11 = t1 + t2;
        const float t12 = t1 - t2;

        float* d = tmp + r * 8;
        d[0] = t10 + t11;
        d[4] = t10 - t11;
        const float z1 = (t12 + t13) * kC1;
        d[2] = t13 + z1;
        d[6] = t13 - z1;

        const float u10 = t4 + t5;
        const float u11 = t5 + t6;
        const float u12 = t6 + t7;
        const float z5 = (u10 - u12) * kC2;
        const float z2 = kC3 * u10 + z5;
        const float z4 = kC4 * u12 + z5;
        const float z3 = u11 * kC1;
        const float z11 = t7 + z3;
        const float z13 = t7 - z3;

        d[5] = z13 + z2;
        d[3] = z13 - z2;
        d[1] = z11 + z4;
        d[7] = z11 - z4;
    }

    for (size_t c = 0; c < 8; ++c) {
        const float t0 = tmp[0 * 8 + c] + tmp[7 * 8 + c];
        const float t7 = tmp[0 * 8 + c] - tmp[7 * 8 + c];
        const float t1 = tmp[1 * 8 + c] + tmp[6 * 8 + c];
        const float t6 = tmp[1 * 8 + c] - tmp[6 * 8 + c];
        const float t2 = tmp[2 * 8 + c] + tmp[5 * 8 + c];
        const float t5 = tmp[2 * 8 + c] - tmp[5 * 8 + c];
        const float t3 = tmp[3 * 8 + c] + tmp[4 * 8 + c];
        const float t4 = tmp[3 * 8 + c] - tmp[4 * 8 + c];

        const float t10 = t0 + t3;
        const float t13 = t0 - t3;
        const float t11 = t1 + t2;
        const float t12 = t1 - t2;

        out[0 * 8 + c] = t10 + t11;
        out[4 * 8 + c] = t10 - t11;
        const float z1 = (t12 + t13) * kC1;
        out[2 * 8 + c] = t13 + z1;
        out[6 * 8 + c] = t13 - z1;

        const float u10 = t4 + t5;
        const float u11 = t5 + t6;
        const float u12 = t6 + t7;
        const float z5 = (u10 - u12) * kC2;
        const float z2 = kC3 * u10 + z5;
        const float z4 = kC4 * u12 + z5;
        const float z3 = u11 * kC1;
        const float z11 = t7 + z3;
        const float z13 = t7 - z3;

        out[5 * 8 + c] = z13 + z2;
        out[3 * 8 + c] = z13 - z2;
        out[1 * 8 + c] = z11 + z4;
        out[7 * 8 + c] = z11 - z4;
    }
#endif
}

class BitWriter {
  public:
    explicit BitWriter(std::vector<uint8_t>* dst) : dst_(dst) {}

    ~BitWriter() { flushBytes(); }

    inline void putBits(uint32_t value, uint8_t nbits) {
        bit_buf_ = (bit_buf_ << nbits) | static_cast<uint64_t>(value & ((1U << nbits) - 1U));
        bit_cnt_ += nbits;
        while (bit_cnt_ >= 8) {
            bit_cnt_ -= 8;
            uint8_t b = static_cast<uint8_t>((bit_buf_ >> bit_cnt_) & 0xFFU);
            emitByte(b);
            if (b == 0xFFU) {
                emitByte(0x00U);
            }
        }
    }

    void flush() {
        if (bit_cnt_ > 0) {
            uint8_t pad = static_cast<uint8_t>(8 - bit_cnt_);
            putBits((1U << pad) - 1U, pad);
        }
        flushBytes();
    }

  private:
    inline void emitByte(uint8_t b) {
        buf_[buf_pos_++] = b;
        if (buf_pos_ == sizeof(buf_)) {
            flushBytes();
        }
    }

    inline void flushBytes() {
        if (buf_pos_ > 0U) {
            dst_->insert(dst_->end(), buf_, buf_ + buf_pos_);
            buf_pos_ = 0U;
        }
    }

    std::vector<uint8_t>* dst_;
    uint64_t bit_buf_ = 0;
    int bit_cnt_ = 0;
    size_t buf_pos_ = 0;
    uint8_t buf_[256];
};

inline uint8_t bitCategory(int32_t v) {
    uint32_t mag = static_cast<uint32_t>(v < 0 ? -v : v);
    if (mag == 0U) {
        return 0U;
    }
#if defined(__GNUC__) || defined(__clang__)
    return static_cast<uint8_t>(32 - __builtin_clz(mag));
#else
    uint8_t cat = 0;
    while (mag > 0U) {
        ++cat;
        mag >>= 1U;
    }
    return cat;
#endif
}

inline int32_t fastRoundI32(float v) {
    return static_cast<int32_t>(v >= 0.0f ? (v + 0.5f) : (v - 0.5f));
}

void encodeBlock(const float pixels[64], const float inv_q_zz[64], const HuffTable& dc_tbl,
                 const HuffTable& ac_tbl, int32_t* prev_dc, BitWriter& bw) {
    float dct[64];
    fdct8x8Aan(pixels, dct);
    int32_t zz[64];
    for (size_t i = 0; i < 64; ++i) {
        zz[i] = fastRoundI32(dct[kZigZag[i]] * inv_q_zz[i]);
    }

    int32_t diff = zz[0] - *prev_dc;
    *prev_dc = zz[0];
    uint8_t dc_cat = bitCategory(diff);
    HuffCode hc = dc_tbl.entries[dc_cat];
    bw.putBits(hc.code, hc.bits);
    if (dc_cat > 0) {
        uint32_t bits = diff < 0 ? static_cast<uint32_t>(diff + ((1 << dc_cat) - 1))
                                 : static_cast<uint32_t>(diff);
        bw.putBits(bits, dc_cat);
    }

    size_t zero_run = 0;
    for (size_t i = 1; i < 64; ++i) {
        int32_t ac = zz[i];
        if (ac == 0) {
            ++zero_run;
            continue;
        }
        while (zero_run >= 16) {
            HuffCode zrl = ac_tbl.entries[0xF0];
            bw.putBits(zrl.code, zrl.bits);
            zero_run -= 16;
        }
        uint8_t ac_cat = bitCategory(ac);
        uint8_t sym = static_cast<uint8_t>((zero_run << 4U) | ac_cat);
        HuffCode ahc = ac_tbl.entries[sym];
        bw.putBits(ahc.code, ahc.bits);
        uint32_t bits = ac < 0 ? static_cast<uint32_t>(ac + ((1 << ac_cat) - 1))
                               : static_cast<uint32_t>(ac);
        bw.putBits(bits, ac_cat);
        zero_run = 0;
    }
    if (zero_run > 0) {
        HuffCode eob = ac_tbl.entries[0x00];
        bw.putBits(eob.code, eob.bits);
    }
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

void pushU16LE(std::vector<uint8_t>& out, uint16_t v) {
    out.push_back(static_cast<uint8_t>(v & 0xFFU));
    out.push_back(static_cast<uint8_t>((v >> 8U) & 0xFFU));
}

void pushU32LE(std::vector<uint8_t>& out, uint32_t v) {
    out.push_back(static_cast<uint8_t>(v & 0xFFU));
    out.push_back(static_cast<uint8_t>((v >> 8U) & 0xFFU));
    out.push_back(static_cast<uint8_t>((v >> 16U) & 0xFFU));
    out.push_back(static_cast<uint8_t>((v >> 24U) & 0xFFU));
}

void writeU32BEAt(std::vector<uint8_t>& out, size_t pos, uint32_t v) {
    out[pos + 0U] = static_cast<uint8_t>((v >> 24U) & 0xFFU);
    out[pos + 1U] = static_cast<uint8_t>((v >> 16U) & 0xFFU);
    out[pos + 2U] = static_cast<uint8_t>((v >> 8U) & 0xFFU);
    out[pos + 3U] = static_cast<uint8_t>(v & 0xFFU);
}

uint16_t readU16BE(const uint8_t* p) {
    return static_cast<uint16_t>((static_cast<uint16_t>(p[0]) << 8U) | p[1]);
}

uint32_t readU32BE(const uint8_t* p) {
    return (static_cast<uint32_t>(p[0]) << 24U) | (static_cast<uint32_t>(p[1]) << 16U) |
           (static_cast<uint32_t>(p[2]) << 8U) | static_cast<uint32_t>(p[3]);
}

uint16_t readU16Endian(const uint8_t* p, bool le) {
    if (le) {
        return static_cast<uint16_t>(p[0] | (static_cast<uint16_t>(p[1]) << 8U));
    }
    return readU16BE(p);
}

uint32_t readU32Endian(const uint8_t* p, bool le) {
    if (le) {
        return static_cast<uint32_t>(p[0]) | (static_cast<uint32_t>(p[1]) << 8U) |
               (static_cast<uint32_t>(p[2]) << 16U) | (static_cast<uint32_t>(p[3]) << 24U);
    }
    return readU32BE(p);
}

bool appendSegment(std::vector<uint8_t>& out, uint8_t marker, const std::vector<uint8_t>& payload) {
    if (payload.size() > 65533U) {
        return false;
    }
    out.push_back(0xFFU);
    out.push_back(marker);
    pushU16BE(out, static_cast<uint16_t>(payload.size() + 2U));
    out.insert(out.end(), payload.begin(), payload.end());
    return true;
}

void buildScaledQuantTable(const uint8_t base[64], uint32_t quality, uint8_t out_zz[64]) {
    uint32_t q = std::clamp(quality, 1U, 100U);
    uint32_t scale = (q < 50U) ? (5000U / q) : (200U - 2U * q);
    for (size_t i = 0; i < 64; ++i) {
        uint32_t v = (static_cast<uint32_t>(base[kZigZag[i]]) * scale + 50U) / 100U;
        out_zz[i] = static_cast<uint8_t>(std::clamp(v, 1U, 255U));
    }
}

void appendDqt(std::vector<uint8_t>& out, uint8_t table_id, const uint8_t qtable_zz[64]) {
    std::vector<uint8_t> payload;
    payload.reserve(65);
    payload.push_back(table_id);
    payload.insert(payload.end(), qtable_zz, qtable_zz + 64);
    appendSegment(out, 0xDBU, payload);
}

void appendDht(std::vector<uint8_t>& out, uint8_t tc_th, const uint8_t bits[16],
               const uint8_t* vals, size_t val_cnt) {
    std::vector<uint8_t> payload;
    payload.reserve(1U + 16U + val_cnt);
    payload.push_back(tc_th);
    payload.insert(payload.end(), bits, bits + 16);
    payload.insert(payload.end(), vals, vals + val_cnt);
    appendSegment(out, 0xC4U, payload);
}

std::vector<uint8_t> buildExifApp1Segment(const ExifMetadata& exif, uint32_t w, uint32_t h) {
    struct IfdEntry {
        uint16_t tag;
        uint16_t type;
        uint32_t count;
        std::vector<uint8_t> data;
    };

    auto makeAscii = [](uint16_t tag, const std::string& s) {
        IfdEntry e{tag, 2, static_cast<uint32_t>(s.size() + 1U), {}};
        e.data.assign(s.begin(), s.end());
        e.data.push_back(0);
        return e;
    };
    auto makeShort = [](uint16_t tag, uint16_t v) {
        IfdEntry e{tag, 3, 1, {}};
        pushU16LE(e.data, v);
        return e;
    };
    auto makeLong = [](uint16_t tag, uint32_t v) {
        IfdEntry e{tag, 4, 1, {}};
        pushU32LE(e.data, v);
        return e;
    };
    auto makeRational = [](uint16_t tag, uint32_t num, uint32_t den) {
        IfdEntry e{tag, 5, 1, {}};
        pushU32LE(e.data, num);
        pushU32LE(e.data, std::max(den, 1U));
        return e;
    };
    auto makeUndef4 = [](uint16_t tag, const char s[4]) {
        IfdEntry e{tag, 7, 4, {static_cast<uint8_t>(s[0]), static_cast<uint8_t>(s[1]),
                              static_cast<uint8_t>(s[2]), static_cast<uint8_t>(s[3])}};
        return e;
    };

    uint32_t ew = exif.image_width > 0U ? exif.image_width : w;
    uint32_t eh = exif.image_height > 0U ? exif.image_height : h;
    uint32_t exp_us = static_cast<uint32_t>(std::max<uint64_t>(1ULL, exif.exposure_ns / 1000ULL));
    uint32_t fnum_100 = static_cast<uint32_t>(std::lround(std::max(exif.aperture_f, 0.5f) * 100.0f));
    uint32_t fl_100 =
        static_cast<uint32_t>(std::lround(std::max(exif.focal_length_mm, 0.5f) * 100.0f));

    std::vector<IfdEntry> sub_ifd = {
        makeRational(0x829A, exp_us, 1000000U),
        makeRational(0x829D, fnum_100, 100U),
        makeShort(0x8827, static_cast<uint16_t>(std::clamp(exif.iso, 1U, 65535U))),
        makeUndef4(0x9000, "0232"),
        makeRational(0x920A, fl_100, 100U),
        makeLong(0xA002, ew),
        makeLong(0xA003, eh),
    };

    std::vector<IfdEntry> ifd0 = {
        makeAscii(0x010F, exif.make.empty() ? "iKKO" : exif.make),
        makeAscii(0x0110, exif.model.empty() ? "MindOne" : exif.model),
        makeShort(0x0112, exif.orientation == 0U ? 1U : exif.orientation),
        makeAscii(0x0131, exif.software.empty() ? "MindOne Open Camera" : exif.software),
        makeAscii(0x0132, exif.date_time.empty() ? "2026:12:15 12:00:00" : exif.date_time),
        makeLong(0x8769, 0U),
    };

    auto sortEntries = [](std::vector<IfdEntry>& v) {
        std::sort(v.begin(), v.end(),
                  [](const IfdEntry& a, const IfdEntry& b) { return a.tag < b.tag; });
    };
    sortEntries(ifd0);
    sortEntries(sub_ifd);

    std::vector<uint8_t> tiff;
    tiff.push_back('I');
    tiff.push_back('I');
    pushU16LE(tiff, 42);
    pushU32LE(tiff, 8);

    const uint32_t ifd0_size = 2U + static_cast<uint32_t>(ifd0.size()) * 12U + 4U;
    uint32_t cursor = 8U + ifd0_size;

    std::vector<uint8_t> ifd0_extra;
    std::vector<uint32_t> ifd0_offs(ifd0.size(), 0);
    for (size_t i = 0; i < ifd0.size(); ++i) {
        if (ifd0[i].data.size() > 4U) {
            ifd0_offs[i] = cursor + static_cast<uint32_t>(ifd0_extra.size());
            ifd0_extra.insert(ifd0_extra.end(), ifd0[i].data.begin(), ifd0[i].data.end());
            if (ifd0_extra.size() & 1U) {
                ifd0_extra.push_back(0);
            }
        }
    }
    const uint32_t sub_ifd_off = cursor + static_cast<uint32_t>(ifd0_extra.size());
    for (auto& e : ifd0) {
        if (e.tag == 0x8769) {
            e.data.clear();
            pushU32LE(e.data, sub_ifd_off);
        }
    }

    auto emitIfd = [&](const std::vector<IfdEntry>& entries,
                       const std::vector<uint32_t>& offs) {
        pushU16LE(tiff, static_cast<uint16_t>(entries.size()));
        for (size_t i = 0; i < entries.size(); ++i) {
            pushU16LE(tiff, entries[i].tag);
            pushU16LE(tiff, entries[i].type);
            pushU32LE(tiff, entries[i].count);
            if (entries[i].data.size() <= 4U) {
                for (size_t b = 0; b < 4U; ++b) {
                    tiff.push_back(b < entries[i].data.size() ? entries[i].data[b] : 0U);
                }
            } else {
                pushU32LE(tiff, offs[i]);
            }
        }
        pushU32LE(tiff, 0U);
    };

    emitIfd(ifd0, ifd0_offs);
    tiff.insert(tiff.end(), ifd0_extra.begin(), ifd0_extra.end());

    const uint32_t sub_size = 2U + static_cast<uint32_t>(sub_ifd.size()) * 12U + 4U;
    uint32_t sub_cursor = sub_ifd_off + sub_size;
    std::vector<uint8_t> sub_extra;
    std::vector<uint32_t> sub_offs(sub_ifd.size(), 0);
    for (size_t i = 0; i < sub_ifd.size(); ++i) {
        if (sub_ifd[i].data.size() > 4U) {
            sub_offs[i] = sub_cursor + static_cast<uint32_t>(sub_extra.size());
            sub_extra.insert(sub_extra.end(), sub_ifd[i].data.begin(), sub_ifd[i].data.end());
            if (sub_extra.size() & 1U) {
                sub_extra.push_back(0);
            }
        }
    }
    emitIfd(sub_ifd, sub_offs);
    tiff.insert(tiff.end(), sub_extra.begin(), sub_extra.end());

    std::vector<uint8_t> payload = {'E', 'x', 'i', 'f', 0, 0};
    payload.insert(payload.end(), tiff.begin(), tiff.end());
    std::vector<uint8_t> seg;
    appendSegment(seg, 0xE1U, payload);
    return seg;
}

std::vector<uint8_t> buildXmpApp1Segment(const std::string& xml) {
    static constexpr char kXmpPrefix[] = "http://ns.adobe.com/xap/1.0/";
    std::vector<uint8_t> payload(kXmpPrefix, kXmpPrefix + sizeof(kXmpPrefix));
    payload.insert(payload.end(), xml.begin(), xml.end());
    std::vector<uint8_t> seg;
    appendSegment(seg, 0xE1U, payload);
    return seg;
}

std::vector<uint8_t> buildIso21496App2Segment(const std::vector<uint8_t>& iso_payload) {
    static constexpr char kIsoPrefix[] = "urn:iso:std:iso:ts:21496:-1";
    std::vector<uint8_t> payload(kIsoPrefix, kIsoPrefix + sizeof(kIsoPrefix));
    payload.insert(payload.end(), iso_payload.begin(), iso_payload.end());
    std::vector<uint8_t> seg;
    appendSegment(seg, 0xE2U, payload);
    return seg;
}

std::string buildPrimaryUltraHdrXmp(uint32_t gainmap_length) {
    std::ostringstream oss;
    oss << "<x:xmpmeta xmlns:x=\"adobe:ns:meta/\">\n"
        << "  <rdf:RDF xmlns:rdf=\"http://www.w3.org/1999/02/22-rdf-syntax-ns#\">\n"
        << "    <rdf:Description rdf:about=\"\"\n"
        << "      xmlns:hdrgm=\"http://ns.adobe.com/hdr-gain-map/1.0/\"\n"
        << "      xmlns:Container=\"http://ns.google.com/photos/1.0/container/\"\n"
        << "      xmlns:Item=\"http://ns.google.com/photos/1.0/container/item/\"\n"
        << "      hdrgm:Version=\"1.0\">\n"
        << "      <Container:Directory>\n"
        << "        <rdf:Seq>\n"
        << "          <rdf:li rdf:parseType=\"Resource\">\n"
        << "            <Container:Item Item:Semantic=\"Primary\" Item:Mime=\"image/jpeg\"/>\n"
        << "          </rdf:li>\n"
        << "          <rdf:li rdf:parseType=\"Resource\">\n"
        << "            <Container:Item Item:Semantic=\"GainMap\" Item:Mime=\"image/jpeg\" "
        << "Item:Length=\"" << gainmap_length << "\"/>\n"
        << "          </rdf:li>\n"
        << "        </rdf:Seq>\n"
        << "      </Container:Directory>\n"
        << "    </rdf:Description>\n"
        << "  </rdf:RDF>\n"
        << "</x:xmpmeta>\n";
    return oss.str();
}

struct MpfPatchOffsets {
    size_t mpf_tiff_pos = 0;
    size_t primary_size_pos = 0;
    size_t secondary_size_pos = 0;
    size_t secondary_offset_pos = 0;
};

MpfPatchOffsets appendMpfApp2Placeholder(std::vector<uint8_t>& out, uint32_t secondary_size) {
    std::vector<uint8_t> payload;
    payload.reserve(96);
    payload.push_back('M');
    payload.push_back('P');
    payload.push_back('F');
    payload.push_back(0);
    const size_t tiff_rel = payload.size();
    payload.push_back('M');
    payload.push_back('M');
    pushU16BE(payload, 42);
    pushU32BE(payload, 8);

    pushU16BE(payload, 3);
    pushU16BE(payload, 0xB000);
    pushU16BE(payload, 7);
    pushU32BE(payload, 4);
    payload.push_back('0');
    payload.push_back('1');
    payload.push_back('0');
    payload.push_back('0');

    pushU16BE(payload, 0xB001);
    pushU16BE(payload, 4);
    pushU32BE(payload, 1);
    pushU32BE(payload, 2);

    const uint32_t mp_entry_offset = 8U + 2U + 3U * 12U + 4U;
    pushU16BE(payload, 0xB002);
    pushU16BE(payload, 7);
    pushU32BE(payload, 32);
    pushU32BE(payload, mp_entry_offset);
    pushU32BE(payload, 0);

    pushU32BE(payload, 0x20030000U);
    const size_t prim_sz_rel = payload.size();
    pushU32BE(payload, 0);
    pushU32BE(payload, 0);
    pushU32BE(payload, 0);

    pushU32BE(payload, 0x00000000U);
    const size_t sec_sz_rel = payload.size();
    pushU32BE(payload, secondary_size);
    const size_t sec_off_rel = payload.size();
    pushU32BE(payload, 0);
    pushU32BE(payload, 0);

    const size_t payload_start = out.size() + 4U;
    appendSegment(out, 0xE2U, payload);
    MpfPatchOffsets p;
    p.mpf_tiff_pos = payload_start + tiff_rel;
    p.primary_size_pos = payload_start + prim_sz_rel;
    p.secondary_size_pos = payload_start + sec_sz_rel;
    p.secondary_offset_pos = payload_start + sec_off_rel;
    return p;
}

Status encodeRgbJpegBody(const RgbImageU8& img, const JpegEncodeOptions& opts,
                         const std::vector<uint8_t>& extra_app_segments,
                         std::vector<uint8_t>* out_jpeg, MpfPatchOffsets* out_mpf_patch,
                         uint32_t mpf_secondary_size) {
    if (!img.valid() || !out_jpeg) {
        return Status::Error(ErrorCode::InvalidArgument, "invalid RGB image for JPEG encode");
    }
    if (img.width > 65535U || img.height > 65535U) {
        return Status::Error(ErrorCode::InvalidArgument, "JPEG dimension exceeds 65535");
    }

    uint8_t q_lum[64];
    uint8_t q_chr[64];
    buildScaledQuantTable(kBaseQuantLum, opts.quality, q_lum);
    buildScaledQuantTable(kBaseQuantChroma, opts.quality, q_chr);
    float inv_q_lum[64];
    float inv_q_chr[64];
    buildAanInvQuantTable(q_lum, inv_q_lum);
    buildAanInvQuantTable(q_chr, inv_q_chr);

    static const HuffTable kDcLumTbl = buildHuffTable(kDcLumBits, kDcLumVals);
    static const HuffTable kDcChrTbl = buildHuffTable(kDcChromaBits, kDcChromaVals);
    static const HuffTable kAcLumTbl = buildHuffTable(kAcLumBits, kAcLumVals);
    static const HuffTable kAcChrTbl = buildHuffTable(kAcChromaBits, kAcChromaVals);

    out_jpeg->clear();
    out_jpeg->reserve(static_cast<size_t>(img.width) * img.height / 2U + 4096U);
    out_jpeg->push_back(0xFFU);
    out_jpeg->push_back(0xD8U);

    if (opts.include_exif) {
        auto exif_seg = buildExifApp1Segment(opts.exif, img.width, img.height);
        out_jpeg->insert(out_jpeg->end(), exif_seg.begin(), exif_seg.end());
    }
    if (!extra_app_segments.empty()) {
        out_jpeg->insert(out_jpeg->end(), extra_app_segments.begin(), extra_app_segments.end());
    }
    if (out_mpf_patch) {
        *out_mpf_patch = appendMpfApp2Placeholder(*out_jpeg, mpf_secondary_size);
    }

    appendDqt(*out_jpeg, 0U, q_lum);
    appendDqt(*out_jpeg, 1U, q_chr);

    std::vector<uint8_t> sof0;
    sof0.push_back(8U);
    pushU16BE(sof0, static_cast<uint16_t>(img.height));
    pushU16BE(sof0, static_cast<uint16_t>(img.width));
    sof0.push_back(3U);
    sof0.push_back(1U);
    sof0.push_back(opts.subsample_420 ? 0x22U : 0x11U);
    sof0.push_back(0U);
    sof0.push_back(2U);
    sof0.push_back(0x11U);
    sof0.push_back(1U);
    sof0.push_back(3U);
    sof0.push_back(0x11U);
    sof0.push_back(1U);
    appendSegment(*out_jpeg, 0xC0U, sof0);

    appendDht(*out_jpeg, 0x00U, kDcLumBits, kDcLumVals, sizeof(kDcLumVals));
    appendDht(*out_jpeg, 0x10U, kAcLumBits, kAcLumVals, sizeof(kAcLumVals));
    appendDht(*out_jpeg, 0x01U, kDcChromaBits, kDcChromaVals, sizeof(kDcChromaVals));
    appendDht(*out_jpeg, 0x11U, kAcChromaBits, kAcChromaVals, sizeof(kAcChromaVals));

    const uint32_t w = img.width;
    const uint32_t h = img.height;
    const uint8_t* src = img.rgb.data();
    const uint32_t mcu_step = opts.subsample_420 ? 16U : 8U;
    const uint32_t mcu_cols = (w + mcu_step - 1U) / mcu_step;
    const uint32_t mcu_rows = (h + mcu_step - 1U) / mcu_step;
    const bool use_parallel_dri =
        (static_cast<uint64_t>(w) * h >= 262144ULL) && (mcu_rows >= 8U) && (mcu_cols <= 65535U);

    if (use_parallel_dri) {
        std::vector<uint8_t> dri;
        pushU16BE(dri, static_cast<uint16_t>(mcu_cols));
        appendSegment(*out_jpeg, 0xDDU, dri);
    }

    std::vector<uint8_t> sos = {3, 1, 0x00, 2, 0x11, 3, 0x11, 0, 63, 0};
    appendSegment(*out_jpeg, 0xDAU, sos);

    auto encodeMcuRow = [&](uint32_t row_idx, int32_t* dc_y, int32_t* dc_cb, int32_t* dc_cr,
                            BitWriter& bw) {
        const uint32_t my = row_idx * mcu_step;
        if (opts.subsample_420) {
            float y_blk[4][64];
            float cb_blk[64];
            float cr_blk[64];
            const uint8_t* row_ptrs[16];
            for (uint32_t ly = 0; ly < 16U; ++ly) {
                const uint32_t cy = std::min(my + ly, h - 1U);
                row_ptrs[ly] = src + static_cast<size_t>(cy) * w * 3U;
            }
            for (uint32_t mx = 0; mx < w; mx += 16U) {
                const bool full_x = (mx + 16U <= w);
#if defined(__aarch64__)
                if (full_x) {
                    const float32x4_t v_neg128 = vdupq_n_f32(-128.0f);
                    const float32x4_t v_yr = vdupq_n_f32(0.299000f);
                    const float32x4_t v_yg = vdupq_n_f32(0.587000f);
                    const float32x4_t v_yb = vdupq_n_f32(0.114000f);
                    const float32x4_t v_cbr = vdupq_n_f32(-0.168736f * 0.25f);
                    const float32x4_t v_cbg = vdupq_n_f32(-0.331264f * 0.25f);
                    const float32x4_t v_cbb = vdupq_n_f32(0.500000f * 0.25f);
                    const float32x4_t v_crr = vdupq_n_f32(0.500000f * 0.25f);
                    const float32x4_t v_crg = vdupq_n_f32(-0.418688f * 0.25f);
                    const float32x4_t v_crb = vdupq_n_f32(-0.081312f * 0.25f);
                    auto storeY8 = [&](const uint8x8_t r8, const uint8x8_t g8, const uint8x8_t b8,
                                       float* dst_y) {
                        const uint16x8_t r16 = vmovl_u8(r8);
                        const uint16x8_t g16 = vmovl_u8(g8);
                        const uint16x8_t b16 = vmovl_u8(b8);
                        const float32x4_t rlo = vcvtq_f32_u32(vmovl_u16(vget_low_u16(r16)));
                        const float32x4_t glo = vcvtq_f32_u32(vmovl_u16(vget_low_u16(g16)));
                        const float32x4_t blo = vcvtq_f32_u32(vmovl_u16(vget_low_u16(b16)));
                        const float32x4_t ylo =
                            vfmaq_f32(vfmaq_f32(vfmaq_f32(v_neg128, rlo, v_yr), glo, v_yg), blo,
                                      v_yb);
                        vst1q_f32(dst_y, ylo);
                        const float32x4_t rhi = vcvtq_f32_u32(vmovl_u16(vget_high_u16(r16)));
                        const float32x4_t ghi = vcvtq_f32_u32(vmovl_u16(vget_high_u16(g16)));
                        const float32x4_t bhi = vcvtq_f32_u32(vmovl_u16(vget_high_u16(b16)));
                        const float32x4_t yhi =
                            vfmaq_f32(vfmaq_f32(vfmaq_f32(v_neg128, rhi, v_yr), ghi, v_yg), bhi,
                                      v_yb);
                        vst1q_f32(dst_y + 4, yhi);
                    };
                    for (uint32_t by = 0; by < 8U; ++by) {
                        const uint8x16x3_t row0 = vld3q_u8(row_ptrs[by * 2U] + mx * 3U);
                        const uint8x16x3_t row1 = vld3q_u8(row_ptrs[by * 2U + 1U] + mx * 3U);
                        const uint32_t qy = (by >= 4U) ? 2U : 0U;
                        const uint32_t ly0 = (by & 3U) * 2U;
                        const uint32_t ly1 = ly0 + 1U;
                        storeY8(vget_low_u8(row0.val[0]), vget_low_u8(row0.val[1]),
                                vget_low_u8(row0.val[2]), y_blk[qy] + ly0 * 8U);
                        storeY8(vget_high_u8(row0.val[0]), vget_high_u8(row0.val[1]),
                                vget_high_u8(row0.val[2]), y_blk[qy + 1U] + ly0 * 8U);
                        storeY8(vget_low_u8(row1.val[0]), vget_low_u8(row1.val[1]),
                                vget_low_u8(row1.val[2]), y_blk[qy] + ly1 * 8U);
                        storeY8(vget_high_u8(row1.val[0]), vget_high_u8(row1.val[1]),
                                vget_high_u8(row1.val[2]), y_blk[qy + 1U] + ly1 * 8U);

                        const uint16x8_t rsum =
                            vaddq_u16(vpaddlq_u8(row0.val[0]), vpaddlq_u8(row1.val[0]));
                        const uint16x8_t gsum =
                            vaddq_u16(vpaddlq_u8(row0.val[1]), vpaddlq_u8(row1.val[1]));
                        const uint16x8_t bsum =
                            vaddq_u16(vpaddlq_u8(row0.val[2]), vpaddlq_u8(row1.val[2]));

                        const float32x4_t rlo = vcvtq_f32_u32(vmovl_u16(vget_low_u16(rsum)));
                        const float32x4_t glo = vcvtq_f32_u32(vmovl_u16(vget_low_u16(gsum)));
                        const float32x4_t blo = vcvtq_f32_u32(vmovl_u16(vget_low_u16(bsum)));
                        const float32x4_t cblo =
                            vfmaq_f32(vfmaq_f32(vmulq_f32(rlo, v_cbr), glo, v_cbg), blo, v_cbb);
                        const float32x4_t crlo =
                            vfmaq_f32(vfmaq_f32(vmulq_f32(rlo, v_crr), glo, v_crg), blo, v_crb);
                        vst1q_f32(cb_blk + by * 8U, cblo);
                        vst1q_f32(cr_blk + by * 8U, crlo);

                        const float32x4_t rhi = vcvtq_f32_u32(vmovl_u16(vget_high_u16(rsum)));
                        const float32x4_t ghi = vcvtq_f32_u32(vmovl_u16(vget_high_u16(gsum)));
                        const float32x4_t bhi = vcvtq_f32_u32(vmovl_u16(vget_high_u16(bsum)));
                        const float32x4_t cbhi =
                            vfmaq_f32(vfmaq_f32(vmulq_f32(rhi, v_cbr), ghi, v_cbg), bhi, v_cbb);
                        const float32x4_t crhi =
                            vfmaq_f32(vfmaq_f32(vmulq_f32(rhi, v_crr), ghi, v_crg), bhi, v_crb);
                        vst1q_f32(cb_blk + by * 8U + 4U, cbhi);
                        vst1q_f32(cr_blk + by * 8U + 4U, crhi);
                    }
                    for (uint32_t q = 0; q < 4U; ++q) {
                        encodeBlock(y_blk[q], inv_q_lum, kDcLumTbl, kAcLumTbl, dc_y, bw);
                    }
                    encodeBlock(cb_blk, inv_q_chr, kDcChrTbl, kAcChrTbl, dc_cb, bw);
                    encodeBlock(cr_blk, inv_q_chr, kDcChrTbl, kAcChrTbl, dc_cr, bw);
                    continue;
                }
#endif
                for (uint32_t by = 0; by < 8U; ++by) {
                    const uint8_t* r0 = row_ptrs[by * 2U];
                    const uint8_t* r1 = row_ptrs[by * 2U + 1U];
                    const uint32_t qy = (by >= 4U) ? 2U : 0U;
                    const uint32_t ly0 = (by & 3U) * 2U;
                    const uint32_t ly1 = ly0 + 1U;
                    for (uint32_t bx = 0; bx < 8U; ++bx) {
                        const uint32_t px0 = full_x ? (mx + bx * 2U) : std::min(mx + bx * 2U, w - 1U);
                        const uint32_t px1 = full_x ? (px0 + 1U) : std::min(mx + bx * 2U + 1U, w - 1U);
                        const uint8_t* p00 = r0 + px0 * 3U;
                        const uint8_t* p01 = r0 + px1 * 3U;
                        const uint8_t* p10 = r1 + px0 * 3U;
                        const uint8_t* p11 = r1 + px1 * 3U;

                        const float r00 = static_cast<float>(p00[0]);
                        const float g00 = static_cast<float>(p00[1]);
                        const float b00 = static_cast<float>(p00[2]);
                        const float r01 = static_cast<float>(p01[0]);
                        const float g01 = static_cast<float>(p01[1]);
                        const float b01 = static_cast<float>(p01[2]);
                        const float r10 = static_cast<float>(p10[0]);
                        const float g10 = static_cast<float>(p10[1]);
                        const float b10 = static_cast<float>(p10[2]);
                        const float r11 = static_cast<float>(p11[0]);
                        const float g11 = static_cast<float>(p11[1]);
                        const float b11 = static_cast<float>(p11[2]);

                        const uint32_t q = qy + ((bx >= 4U) ? 1U : 0U);
                        const uint32_t lx0 = (bx & 3U) * 2U;
                        y_blk[q][ly0 * 8U + lx0] =
                            0.299000f * r00 + 0.587000f * g00 + 0.114000f * b00 - 128.0f;
                        y_blk[q][ly0 * 8U + lx0 + 1U] =
                            0.299000f * r01 + 0.587000f * g01 + 0.114000f * b01 - 128.0f;
                        y_blk[q][ly1 * 8U + lx0] =
                            0.299000f * r10 + 0.587000f * g10 + 0.114000f * b10 - 128.0f;
                        y_blk[q][ly1 * 8U + lx0 + 1U] =
                            0.299000f * r11 + 0.587000f * g11 + 0.114000f * b11 - 128.0f;

                        const float rs = 0.25f * (r00 + r01 + r10 + r11);
                        const float gs = 0.25f * (g00 + g01 + g10 + g11);
                        const float bs = 0.25f * (b00 + b01 + b10 + b11);
                        cb_blk[by * 8U + bx] = -0.168736f * rs - 0.331264f * gs + 0.500000f * bs;
                        cr_blk[by * 8U + bx] = 0.500000f * rs - 0.418688f * gs - 0.081312f * bs;
                    }
                }
                for (uint32_t q = 0; q < 4U; ++q) {
                    encodeBlock(y_blk[q], inv_q_lum, kDcLumTbl, kAcLumTbl, dc_y, bw);
                }
                encodeBlock(cb_blk, inv_q_chr, kDcChrTbl, kAcChrTbl, dc_cb, bw);
                encodeBlock(cr_blk, inv_q_chr, kDcChrTbl, kAcChrTbl, dc_cr, bw);
            }
        } else {
            float y_blk[64];
            float cb_blk[64];
            float cr_blk[64];
            const uint8_t* row_ptrs[8];
            for (uint32_t ly = 0; ly < 8U; ++ly) {
                const uint32_t cy = std::min(my + ly, h - 1U);
                row_ptrs[ly] = src + static_cast<size_t>(cy) * w * 3U;
            }
            for (uint32_t mx = 0; mx < w; mx += 8U) {
                for (uint32_t by = 0; by < 8U; ++by) {
                    const uint8_t* rp = row_ptrs[by];
                    for (uint32_t bx = 0; bx < 8U; ++bx) {
                        const uint32_t cx = std::min(mx + bx, w - 1U);
                        const uint8_t* p = rp + cx * 3U;
                        const float r = static_cast<float>(p[0]);
                        const float g = static_cast<float>(p[1]);
                        const float b = static_cast<float>(p[2]);
                        const size_t bi = by * 8U + bx;
                        y_blk[bi] = 0.299000f * r + 0.587000f * g + 0.114000f * b - 128.0f;
                        cb_blk[bi] = -0.168736f * r - 0.331264f * g + 0.500000f * b;
                        cr_blk[bi] = 0.500000f * r - 0.418688f * g - 0.081312f * b;
                    }
                }
                encodeBlock(y_blk, inv_q_lum, kDcLumTbl, kAcLumTbl, dc_y, bw);
                encodeBlock(cb_blk, inv_q_chr, kDcChrTbl, kAcChrTbl, dc_cb, bw);
                encodeBlock(cr_blk, inv_q_chr, kDcChrTbl, kAcChrTbl, dc_cr, bw);
            }
        }
    };

    if (use_parallel_dri) {
        std::vector<std::vector<uint8_t>> row_chunks(mcu_rows);
        const size_t est_row_bytes = std::max<size_t>(256U, static_cast<size_t>(w) * mcu_step / 3U);
        TileWorkerPool::sharedBackground().parallelFor(
            0U, mcu_rows, 4U, [&](uint32_t r0, uint32_t r1, uint32_t) {
            for (uint32_t r = r0; r < r1; ++r) {
                auto& buf = row_chunks[r];
                buf.reserve(est_row_bytes);
                BitWriter rbw(&buf);
                int32_t dc_y = 0;
                int32_t dc_cb = 0;
                int32_t dc_cr = 0;
                encodeMcuRow(r, &dc_y, &dc_cb, &dc_cr, rbw);
                rbw.flush();
            }
        });
        size_t total_scan = 0;
        for (const auto& c : row_chunks) {
            total_scan += c.size() + 2U;
        }
        out_jpeg->reserve(out_jpeg->size() + total_scan + 16U);
        for (uint32_t r = 0; r < mcu_rows; ++r) {
            const auto& c = row_chunks[r];
            out_jpeg->insert(out_jpeg->end(), c.begin(), c.end());
            if (r + 1U < mcu_rows) {
                out_jpeg->push_back(0xFFU);
                out_jpeg->push_back(static_cast<uint8_t>(0xD0U + (r & 7U)));
            }
        }
    } else {
        BitWriter bw(out_jpeg);
        int32_t dc_y = 0;
        int32_t dc_cb = 0;
        int32_t dc_cr = 0;
        for (uint32_t r = 0; r < mcu_rows; ++r) {
            encodeMcuRow(r, &dc_y, &dc_cb, &dc_cr, bw);
        }
        bw.flush();
    }
    out_jpeg->push_back(0xFFU);
    out_jpeg->push_back(0xD9U);
    return Status::Ok();
}

bool inspectSingleJpegSlice(const uint8_t* data, size_t len, ParsedJpegInfo* info,
                            size_t* out_mpf_tiff_abs) {
    if (!data || len < 4U || data[0] != 0xFFU || data[1] != 0xD8U) {
        return false;
    }
    size_t pos = 2U;
    while (pos + 2U <= len) {
        if (data[pos] != 0xFFU) {
            ++pos;
            continue;
        }
        while (pos < len && data[pos] == 0xFFU) {
            ++pos;
        }
        if (pos >= len) {
            break;
        }
        uint8_t marker = data[pos++];
        if (marker == 0xD9U) {
            info->has_eoi = true;
            break;
        }
        if (marker == 0x00U || marker == 0x01U || (marker >= 0xD0U && marker <= 0xD7U)) {
            continue;
        }
        if (pos + 2U > len) {
            return false;
        }
        uint16_t seg_len = readU16BE(data + pos);
        if (seg_len < 2U || pos + seg_len > len) {
            return false;
        }
        const uint8_t* seg = data + pos + 2U;
        size_t payload_len = static_cast<size_t>(seg_len - 2U);

        if (marker == 0xDBU) {
            info->has_dqt = true;
        } else if (marker == 0xC4U) {
            info->has_dht = true;
        } else if (marker == 0xC0U && payload_len >= 6U) {
            info->has_sof0 = true;
            info->height = readU16BE(seg + 1U);
            info->width = readU16BE(seg + 3U);
            info->num_components = seg[5U];
        } else if (marker == 0xE1U) {
            if (payload_len >= 14U && std::memcmp(seg, "Exif\0\0", 6) == 0) {
                const uint8_t* tiff = seg + 6U;
                bool le = (tiff[0] == 'I' && tiff[1] == 'I');
                bool be = (tiff[0] == 'M' && tiff[1] == 'M');
                if ((le || be) && readU16Endian(tiff + 2U, le) == 42U) {
                    info->has_exif_app1 = true;
                }
            } else if (payload_len >= 29U &&
                       std::memcmp(seg, "http://ns.adobe.com/xap/1.0/\0", 29) == 0) {
                info->has_xmp_app1 = true;
                info->xmp_xml.assign(reinterpret_cast<const char*>(seg + 29U), payload_len - 29U);
            }
        } else if (marker == 0xE2U) {
            if (payload_len >= 28U &&
                std::memcmp(seg, "urn:iso:std:iso:ts:21496:-1\0", 28) == 0) {
                info->has_iso21496_app2 = true;
                std::vector<uint8_t> iso_bin(seg + 28U, seg + payload_len);
                if (iso_bin.size() >= 21U) {
                    UltraHdrMetadata parsed;
                    if (parseIso21496Binary(iso_bin, &parsed).ok()) {
                        info->parsed_iso21496 = parsed;
                    }
                }
            } else if (payload_len >= 12U && std::memcmp(seg, "MPF\0", 4) == 0) {
                const uint8_t* tiff = seg + 4U;
                size_t tiff_len = payload_len - 4U;
                bool le = (tiff[0] == 'I' && tiff[1] == 'I');
                bool be = (tiff[0] == 'M' && tiff[1] == 'M');
                if ((le || be) && readU16Endian(tiff + 2U, le) == 42U) {
                    info->has_mpf_app2 = true;
                    if (out_mpf_tiff_abs) {
                        *out_mpf_tiff_abs = static_cast<size_t>(tiff - data);
                    }
                    uint32_t ifd_off = readU32Endian(tiff + 4U, le);
                    if (tiff_len >= 2U && static_cast<size_t>(ifd_off) <= tiff_len - 2U) {
                        uint16_t cnt = readU16Endian(tiff + ifd_off, le);
                        for (uint16_t k = 0; k < cnt; ++k) {
                            size_t eoff =
                                static_cast<size_t>(ifd_off) + 2U + static_cast<size_t>(k) * 12U;
                            if (tiff_len < 12U || eoff > tiff_len - 12U) break;
                            uint16_t tag = readU16Endian(tiff + eoff, le);
                            uint32_t count = readU32Endian(tiff + eoff + 4U, le);
                            uint32_t val = readU32Endian(tiff + eoff + 8U, le);
                            if (tag == 0xB001) {
                                info->mpf_image_count = val;
                            } else if (tag == 0xB002 && count >= 32U && tiff_len >= 32U &&
                                       static_cast<size_t>(val) <= tiff_len - 32U) {
                                const uint8_t* entry1 = tiff + static_cast<size_t>(val) + 16U;
                                info->gainmap_jpeg_size = readU32Endian(entry1 + 4U, le);
                                info->gainmap_jpeg_offset = readU32Endian(entry1 + 8U, le);
                            }
                        }
                    }
                }
            }
        } else if (marker == 0xDAU) {
            info->has_sos = true;
            pos += seg_len;
            while (pos + 1U < len) {
                if (data[pos] == 0xFFU) {
                    uint8_t next = data[pos + 1U];
                    if (next == 0x00U || (next >= 0xD0U && next <= 0xD7U)) {
                        pos += 2U;
                        continue;
                    }
                    if (next == 0xD9U) {
                        info->has_eoi = true;
                        break;
                    }
                }
                ++pos;
            }
            break;
        }
        pos += seg_len;
    }

    info->valid = info->has_dqt && info->has_sof0 && info->has_dht && info->has_sos &&
                  info->has_eoi && info->width > 0U && info->height > 0U;
    return info->valid;
}

}

Status encodeBaselineJpeg(const RgbImageU8& img, const JpegEncodeOptions& opts,
                          std::vector<uint8_t>* out_jpeg) {
    return encodeRgbJpegBody(img, opts, {}, out_jpeg, nullptr, 0U);
}

Status encodeGrayscaleJpeg(const uint8_t* gray, uint32_t width, uint32_t height, uint32_t quality,
                           const std::vector<uint8_t>& extra_app_segments,
                           std::vector<uint8_t>* out_jpeg) {
    if (!gray || !out_jpeg || width == 0U || height == 0U || width > 65535U || height > 65535U) {
        return Status::Error(ErrorCode::InvalidArgument, "invalid grayscale JPEG encode arguments");
    }
    uint8_t q_lum[64];
    buildScaledQuantTable(kBaseQuantLum, quality, q_lum);
    float inv_q_lum[64];
    buildAanInvQuantTable(q_lum, inv_q_lum);
    static const HuffTable kDcLumTbl = buildHuffTable(kDcLumBits, kDcLumVals);
    static const HuffTable kAcLumTbl = buildHuffTable(kAcLumBits, kAcLumVals);

    out_jpeg->clear();
    out_jpeg->reserve(static_cast<size_t>(width) * height / 2U + 1024U);
    out_jpeg->push_back(0xFFU);
    out_jpeg->push_back(0xD8U);
    if (!extra_app_segments.empty()) {
        out_jpeg->insert(out_jpeg->end(), extra_app_segments.begin(), extra_app_segments.end());
    }

    appendDqt(*out_jpeg, 0U, q_lum);

    std::vector<uint8_t> sof0;
    sof0.push_back(8U);
    pushU16BE(sof0, static_cast<uint16_t>(height));
    pushU16BE(sof0, static_cast<uint16_t>(width));
    sof0.push_back(1U);
    sof0.push_back(1U);
    sof0.push_back(0x11U);
    sof0.push_back(0U);
    appendSegment(*out_jpeg, 0xC0U, sof0);

    appendDht(*out_jpeg, 0x00U, kDcLumBits, kDcLumVals, sizeof(kDcLumVals));
    appendDht(*out_jpeg, 0x10U, kAcLumBits, kAcLumVals, sizeof(kAcLumVals));

    std::vector<uint8_t> sos = {1, 1, 0x00, 0, 63, 0};
    appendSegment(*out_jpeg, 0xDAU, sos);

    BitWriter bw(out_jpeg);
    int32_t dc_y = 0;
    float blk[64];
    for (uint32_t my = 0; my < height; my += 8U) {
        for (uint32_t mx = 0; mx < width; mx += 8U) {
            for (uint32_t by = 0; by < 8U; ++by) {
                uint32_t cy = std::min(my + by, height - 1U);
                for (uint32_t bx = 0; bx < 8U; ++bx) {
                    uint32_t cx = std::min(mx + bx, width - 1U);
                    blk[by * 8U + bx] =
                        static_cast<float>(gray[static_cast<size_t>(cy) * width + cx]) - 128.0f;
                }
            }
            encodeBlock(blk, inv_q_lum, kDcLumTbl, kAcLumTbl, &dc_y, bw);
        }
    }
    bw.flush();
    out_jpeg->push_back(0xFFU);
    out_jpeg->push_back(0xD9U);
    return Status::Ok();
}

Status encodeUltraHdrJpeg(const RgbImageU8& sdr_srgb, const UltraHdrGainmapImage& gainmap,
                          const JpegEncodeOptions& opts, std::vector<uint8_t>* out_jpeg) {
    if (!sdr_srgb.valid() || !gainmap.valid() || gainmap.channels != 1U || !out_jpeg) {
        return Status::Error(ErrorCode::InvalidArgument, "invalid UltraHDR JPEG encode inputs");
    }

    std::vector<uint8_t> gm_extra;
    auto gm_xmp = buildXmpApp1Segment(serializeUltraHdrXmp(gainmap.metadata));
    auto gm_iso = buildIso21496App2Segment(serializeIso21496Binary(gainmap.metadata));
    gm_extra.insert(gm_extra.end(), gm_xmp.begin(), gm_xmp.end());
    gm_extra.insert(gm_extra.end(), gm_iso.begin(), gm_iso.end());

    std::vector<uint8_t> gm_jpeg;
    uint32_t gm_quality = std::clamp(opts.quality, 75U, 95U);
    Status st = encodeGrayscaleJpeg(gainmap.pixels.data(), gainmap.width, gainmap.height,
                                    gm_quality, gm_extra, &gm_jpeg);
    if (!st.ok()) {
        return st;
    }

    std::vector<uint8_t> prim_extra;
    auto prim_xmp = buildXmpApp1Segment(buildPrimaryUltraHdrXmp(static_cast<uint32_t>(gm_jpeg.size())));
    auto prim_iso = buildIso21496App2Segment({0, 0, 0, 0});
    prim_extra.insert(prim_extra.end(), prim_xmp.begin(), prim_xmp.end());
    prim_extra.insert(prim_extra.end(), prim_iso.begin(), prim_iso.end());

    MpfPatchOffsets patch;
    st = encodeRgbJpegBody(sdr_srgb, opts, prim_extra, out_jpeg, &patch,
                           static_cast<uint32_t>(gm_jpeg.size()));
    if (!st.ok()) {
        return st;
    }

    const uint32_t primary_size = static_cast<uint32_t>(out_jpeg->size());
    const uint32_t rel_offset =
        static_cast<uint32_t>(out_jpeg->size() - patch.mpf_tiff_pos);
    writeU32BEAt(*out_jpeg, patch.primary_size_pos, primary_size);
    writeU32BEAt(*out_jpeg, patch.secondary_size_pos, static_cast<uint32_t>(gm_jpeg.size()));
    writeU32BEAt(*out_jpeg, patch.secondary_offset_pos, rel_offset);

    out_jpeg->insert(out_jpeg->end(), gm_jpeg.begin(), gm_jpeg.end());
    return Status::Ok();
}

Status writeJpegFile(const std::string& path, const std::vector<uint8_t>& jpeg_bytes) {
    if (jpeg_bytes.size() < 4U) {
        return Status::Error(ErrorCode::InvalidArgument, "empty JPEG payload");
    }
    std::ofstream f(path, std::ios::binary | std::ios::trunc);
    if (!f.is_open()) {
        return Status::Error(ErrorCode::IoError, "failed creating JPEG file: " + path);
    }
    f.write(reinterpret_cast<const char*>(jpeg_bytes.data()),
            static_cast<std::streamsize>(jpeg_bytes.size()));
    if (!f.good()) {
        return Status::Error(ErrorCode::IoError, "failed writing JPEG bytes");
    }
    return Status::Ok();
}

Status inspectJpegContainer(const std::vector<uint8_t>& jpeg, ParsedJpegInfo* out_info) {
    if (!out_info) {
        return Status::Error(ErrorCode::InvalidArgument, "out_info is null");
    }
    *out_info = {};
    size_t mpf_tiff_abs = 0;
    if (!inspectSingleJpegSlice(jpeg.data(), jpeg.size(), out_info, &mpf_tiff_abs)) {
        return Status::Error(ErrorCode::UnsupportedFormat, "invalid JPEG bitstream structure");
    }
    if (out_info->has_mpf_app2 && out_info->mpf_image_count >= 2U &&
        out_info->gainmap_jpeg_size >= 4U) {
        size_t abs_off = mpf_tiff_abs + static_cast<size_t>(out_info->gainmap_jpeg_offset);
        if (abs_off + static_cast<size_t>(out_info->gainmap_jpeg_size) <= jpeg.size()) {
            out_info->gainmap_jpeg_offset = static_cast<uint32_t>(abs_off);
            ParsedJpegInfo gm_info;
            if (inspectSingleJpegSlice(jpeg.data() + abs_off, out_info->gainmap_jpeg_size, &gm_info,
                                       nullptr)) {
                out_info->gainmap_valid = true;
                out_info->gainmap_width = gm_info.width;
                out_info->gainmap_height = gm_info.height;
                out_info->gainmap_has_iso21496 = gm_info.has_iso21496_app2;
                out_info->parsed_iso21496 = gm_info.parsed_iso21496;
            }
        }
    }
    return Status::Ok();
}

}
