/*
 * SPDX-FileCopyrightText: 2026 The LineageOS Project
 * SPDX-License-Identifier: Apache-2.0
 */

#include "mindone/cam/BurstAlignMerge.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <limits>

#if defined(__ARM_NEON) || defined(__ARM_NEON__)
#include <arm_neon.h>
#endif

namespace mindone::cam {

namespace {

constexpr float kPi = 3.14159265358979323846f;
constexpr uint32_t kDctN = 16U;

struct Dct16Tables {
    std::array<std::array<float, kDctN>, kDctN> basis{};
    std::array<float, kDctN> window{};

    Dct16Tables() {
        float inv_sqrt_n = 1.0f / std::sqrt(static_cast<float>(kDctN));
        float sqrt_2_n = std::sqrt(2.0f / static_cast<float>(kDctN));
        for (uint32_t k = 0; k < kDctN; ++k) {
            float alpha = (k == 0) ? inv_sqrt_n : sqrt_2_n;
            for (uint32_t n = 0; n < kDctN; ++n) {
                basis[k][n] = alpha * std::cos(kPi * (static_cast<float>(n) + 0.5f) *
                                               static_cast<float>(k) / static_cast<float>(kDctN));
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

float dot16(const float* a, const float* b) {
#if defined(__ARM_NEON) || defined(__ARM_NEON__)
    float32x4_t acc0 = vmulq_f32(vld1q_f32(a), vld1q_f32(b));
    float32x4_t acc1 = vmulq_f32(vld1q_f32(a + 4), vld1q_f32(b + 4));
    acc0 = vmlaq_f32(acc0, vld1q_f32(a + 8), vld1q_f32(b + 8));
    acc1 = vmlaq_f32(acc1, vld1q_f32(a + 12), vld1q_f32(b + 12));
    float32x4_t sum = vaddq_f32(acc0, acc1);
    return vaddvq_f32(sum);
#else
    float acc = 0.0f;
    for (uint32_t i = 0; i < kDctN; ++i) {
        acc += a[i] * b[i];
    }
    return acc;
#endif
}

float rowL1Cost(const float* a, const float* b, uint32_t len) {
    float acc = 0.0f;
    uint32_t x = 0;
#if defined(__ARM_NEON) || defined(__ARM_NEON__)
    float32x4_t vsum = vdupq_n_f32(0.0f);
    for (; x + 4U <= len; x += 4U) {
        float32x4_t va = vld1q_f32(a + x);
        float32x4_t vb = vld1q_f32(b + x);
        vsum = vaddq_f32(vsum, vabdq_f32(va, vb));
    }
    acc += vaddvq_f32(vsum);
#endif
    for (; x < len; ++x) {
        acc += std::abs(a[x] - b[x]);
    }
    return acc;
}

float rowL2Cost(const float* a, const float* b, uint32_t len) {
    float acc = 0.0f;
    uint32_t x = 0;
#if defined(__ARM_NEON) || defined(__ARM_NEON__)
    float32x4_t vsum = vdupq_n_f32(0.0f);
    for (; x + 4U <= len; x += 4U) {
        float32x4_t d = vsubq_f32(vld1q_f32(a + x), vld1q_f32(b + x));
        vsum = vmlaq_f32(vsum, d, d);
    }
    acc += vaddvq_f32(vsum);
#endif
    for (; x < len; ++x) {
        float d = a[x] - b[x];
        acc += d * d;
    }
    return acc;
}

void dct2d16(const float* src, float* dst) {
    const auto& tbl = dctTables();
    alignas(16) float tmp[kDctN * kDctN];
    for (uint32_t r = 0; r < kDctN; ++r) {
        const float* srow = src + r * kDctN;
        for (uint32_t k = 0; k < kDctN; ++k) {
            tmp[r * kDctN + k] = dot16(srow, tbl.basis[k].data());
        }
    }
    alignas(16) float col[kDctN];
    for (uint32_t c = 0; c < kDctN; ++c) {
        for (uint32_t r = 0; r < kDctN; ++r) {
            col[r] = tmp[r * kDctN + c];
        }
        for (uint32_t k = 0; k < kDctN; ++k) {
            dst[k * kDctN + c] = dot16(col, tbl.basis[k].data());
        }
    }
}

void idct2d16(const float* src, float* dst) {
    const auto& tbl = dctTables();
    alignas(16) float basis_t[kDctN][kDctN];
    for (uint32_t n = 0; n < kDctN; ++n) {
        for (uint32_t k = 0; k < kDctN; ++k) {
            basis_t[n][k] = tbl.basis[k][n];
        }
    }
    alignas(16) float tmp[kDctN * kDctN];
    for (uint32_t r = 0; r < kDctN; ++r) {
        const float* srow = src + r * kDctN;
        for (uint32_t n = 0; n < kDctN; ++n) {
            tmp[r * kDctN + n] = dot16(srow, basis_t[n]);
        }
    }
    alignas(16) float col[kDctN];
    for (uint32_t c = 0; c < kDctN; ++c) {
        for (uint32_t r = 0; r < kDctN; ++r) {
            col[r] = tmp[r * kDctN + c];
        }
        for (uint32_t n = 0; n < kDctN; ++n) {
            dst[n * kDctN + c] = dot16(col, basis_t[n]);
        }
    }
}

struct PyramidLevel {
    uint32_t w = 0;
    uint32_t h = 0;
    std::vector<float> data;
};

PyramidLevel downsampleGaussian2x(const PyramidLevel& src) {
    PyramidLevel dst;
    dst.w = std::max(1U, src.w / 2U);
    dst.h = std::max(1U, src.h / 2U);
    dst.data.assign(static_cast<size_t>(dst.w) * dst.h, 0.0f);
    auto at = [&](int32_t x, int32_t y) -> float {
        int32_t cx = std::clamp(x, 0, static_cast<int32_t>(src.w) - 1);
        int32_t cy = std::clamp(y, 0, static_cast<int32_t>(src.h) - 1);
        return src.data[static_cast<size_t>(cy) * src.w + static_cast<size_t>(cx)];
    };
    for (uint32_t y = 0; y < dst.h; ++y) {
        int32_t sy = static_cast<int32_t>(y * 2U);
        for (uint32_t x = 0; x < dst.w; ++x) {
            int32_t sx = static_cast<int32_t>(x * 2U);
            float v = (at(sx - 1, sy - 1) + 2.0f * at(sx, sy - 1) + at(sx + 1, sy - 1) +
                       2.0f * at(sx - 1, sy) + 4.0f * at(sx, sy) + 2.0f * at(sx + 1, sy) +
                       at(sx - 1, sy + 1) + 2.0f * at(sx, sy + 1) + at(sx + 1, sy + 1)) *
                      (1.0f / 16.0f);
            dst.data[static_cast<size_t>(y) * dst.w + x] = v;
        }
    }
    return dst;
}

std::vector<PyramidLevel> buildGaussianPyramid(const std::vector<float>& base, uint32_t w,
                                               uint32_t h, uint32_t requested_levels) {
    uint32_t levels = std::clamp(requested_levels, 1U, 5U);
    std::vector<PyramidLevel> pyr;
    pyr.reserve(levels);
    pyr.push_back({w, h, base});
    for (uint32_t l = 1; l < levels; ++l) {
        if (pyr.back().w < 16U || pyr.back().h < 16U) {
            break;
        }
        pyr.push_back(downsampleGaussian2x(pyr.back()));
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
        for (int32_t row = 0; row < t; ++row) {
            const float* rp = ref.data.data() + static_cast<size_t>(ry + row) * ref.w + rx;
            const float* ap = alt.data.data() + static_cast<size_t>(ry + dy + row) * alt.w +
                              (rx + dx);
            total += use_l2 ? rowL2Cost(rp, ap, tile) : rowL1Cost(rp, ap, tile);
        }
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

float sampleBilinearClamped(const std::vector<float>& plane, uint32_t w, uint32_t h, float fx,
                            float fy) {
    float cx = std::clamp(fx, 0.0f, static_cast<float>(w - 1U));
    float cy = std::clamp(fy, 0.0f, static_cast<float>(h - 1U));
    uint32_t x0 = static_cast<uint32_t>(cx);
    uint32_t y0 = static_cast<uint32_t>(cy);
    uint32_t x1 = std::min(x0 + 1U, w - 1U);
    uint32_t y1 = std::min(y0 + 1U, h - 1U);
    float tx = cx - static_cast<float>(x0);
    float ty = cy - static_cast<float>(y0);
    float p00 = plane[static_cast<size_t>(y0) * w + x0];
    float p10 = plane[static_cast<size_t>(y0) * w + x1];
    float p01 = plane[static_cast<size_t>(y1) * w + x0];
    float p11 = plane[static_cast<size_t>(y1) * w + x1];
    float top = p00 * (1.0f - tx) + p10 * tx;
    float bot = p01 * (1.0f - tx) + p11 * tx;
    return top * (1.0f - ty) + bot * ty;
}

void splitBayerSubplanes(const RawImage& raw, std::array<std::vector<float>, 4>* planes,
                         std::vector<float>* luma) {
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
    for (uint32_t y = 0; y < qh; ++y) {
        size_t r0 = static_cast<size_t>(y * 2U) * raw.width;
        size_t r1 = static_cast<size_t>(y * 2U + 1U) * raw.width;
        size_t qo = static_cast<size_t>(y) * qw;
        for (uint32_t x = 0; x < qw; ++x) {
            uint32_t bx = x * 2U;
            float p0 = std::max(static_cast<float>(raw.pixels[r0 + bx]) -
                                    raw.black_level[cfa_map[0]],
                                0.0f) *
                       inv_span[0];
            float p1 = std::max(static_cast<float>(raw.pixels[r0 + bx + 1U]) -
                                    raw.black_level[cfa_map[1]],
                                0.0f) *
                       inv_span[1];
            float p2 = std::max(static_cast<float>(raw.pixels[r1 + bx]) -
                                    raw.black_level[cfa_map[2]],
                                0.0f) *
                       inv_span[2];
            float p3 = std::max(static_cast<float>(raw.pixels[r1 + bx + 1U]) -
                                    raw.black_level[cfa_map[3]],
                                0.0f) *
                       inv_span[3];
            (*planes)[0][qo + x] = p0;
            (*planes)[1][qo + x] = p1;
            (*planes)[2][qo + x] = p2;
            (*planes)[3][qo + x] = p3;
            (*luma)[qo + x] = 0.25f * (p0 + p1 + p2 + p3);
        }
    }
}

float parabolicSubpixel(float cm, float c0, float cp) {
    float denom = 2.0f * (cm - 2.0f * c0 + cp);
    if (denom <= 1e-7f) {
        return 0.0f;
    }
    return std::clamp((cm - cp) / denom, -0.5f, 0.5f);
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

uint32_t selectSharpestReferenceFrame(const std::vector<RawImage>& burst) {
    if (burst.size() <= 1) {
        return 0;
    }
    uint32_t best_idx = 0;
    double best_score = -1.0;
    for (uint32_t i = 0; i < burst.size(); ++i) {
        const auto& r = burst[i];
        if (!r.valid()) {
            continue;
        }
        uint32_t x0 = r.width / 4U;
        uint32_t x1 = std::max(x0 + 4U, (r.width * 3U) / 4U);
        uint32_t y0 = r.height / 4U;
        uint32_t y1 = std::max(y0 + 4U, (r.height * 3U) / 4U);
        double energy = 0.0;
        uint64_t cnt = 0;
        for (uint32_t y = y0; y + 2U < y1; y += 2U) {
            size_t row = static_cast<size_t>(y) * r.width;
            for (uint32_t x = x0; x + 2U < x1; x += 2U) {
                float c = static_cast<float>(r.pixels[row + x]);
                float gx = static_cast<float>(r.pixels[row + x + 2U]) - c;
                float gy = static_cast<float>(r.pixels[row + 2U * r.width + x]) - c;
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

Status alignFramePyramid(const std::vector<float>& ref_luma, const std::vector<float>& alt_luma,
                         uint32_t qw, uint32_t qh, const BurstAlignConfig& cfg,
                         TileMotionField* out_field) {
    if (!out_field || qw < 8U || qh < 8U ||
        ref_luma.size() != static_cast<size_t>(qw) * qh ||
        alt_luma.size() != static_cast<size_t>(qw) * qh) {
        return Status::Error(ErrorCode::InvalidArgument, "invalid alignment luma planes");
    }

    uint32_t tile = kDctN;
    uint32_t stride = tile / 2U;
    uint32_t grid_w = (qw <= tile) ? 1U : ((qw - tile + stride - 1U) / stride + 1U);
    uint32_t grid_h = (qh <= tile) ? 1U : ((qh - tile + stride - 1U) / stride + 1U);

    auto ref_pyr = buildGaussianPyramid(ref_luma, qw, qh, cfg.pyramid_levels);
    auto alt_pyr = buildGaussianPyramid(alt_luma, qw, qh, cfg.pyramid_levels);
    uint32_t levels = static_cast<uint32_t>(ref_pyr.size());

    out_field->grid_w = grid_w;
    out_field->grid_h = grid_h;
    out_field->tile_size = tile;
    out_field->stride = stride;
    out_field->shifts.assign(static_cast<size_t>(grid_w) * grid_h, {});

    int32_t rad = std::clamp(cfg.search_radius, 1, 8);
    for (uint32_t gy = 0; gy < grid_h; ++gy) {
        int32_t base_y = static_cast<int32_t>(std::min(gy * stride, qh > tile ? qh - tile : 0U));
        for (uint32_t gx = 0; gx < grid_w; ++gx) {
            int32_t base_x =
                static_cast<int32_t>(std::min(gx * stride, qw > tile ? qw - tile : 0U));

            int32_t cur_dx = 0;
            int32_t cur_dy = 0;
            float best_cost = std::numeric_limits<float>::max();

            for (int32_t lv = static_cast<int32_t>(levels) - 1; lv >= 0; --lv) {
                uint32_t shift_bits = static_cast<uint32_t>(lv);
                int32_t lx = base_x >> shift_bits;
                int32_t ly = base_y >> shift_bits;
                uint32_t ltile = std::max(4U, tile >> std::min(shift_bits, 2U));
                ltile = std::min({ltile, ref_pyr[lv].w, ref_pyr[lv].h});
                bool use_l2 = (lv > 0);
                int32_t lrad = (lv == static_cast<int32_t>(levels) - 1) ? rad : std::min(rad, 3);

                if (lv < static_cast<int32_t>(levels) - 1) {
                    cur_dx *= 2;
                    cur_dy *= 2;
                }

                int32_t best_dx = cur_dx;
                int32_t best_dy = cur_dy;
                best_cost = std::numeric_limits<float>::max();

                for (int32_t oy = -lrad; oy <= lrad; ++oy) {
                    for (int32_t ox = -lrad; ox <= lrad; ++ox) {
                        int32_t cand_dx = cur_dx + ox;
                        int32_t cand_dy = cur_dy + oy;
                        float c = blockCostAt(ref_pyr[lv], alt_pyr[lv], lx, ly, cand_dx, cand_dy,
                                              ltile, use_l2);
                        if (c < best_cost) {
                            best_cost = c;
                            best_dx = cand_dx;
                            best_dy = cand_dy;
                        }
                    }
                }
                cur_dx = best_dx;
                cur_dy = best_dy;
            }

            float sub_x = 0.0f;
            float sub_y = 0.0f;
            if (cfg.subpixel_refine) {
                uint32_t t0 = std::min({tile, ref_pyr[0].w, ref_pyr[0].h});
                float c0 = blockCostAt(ref_pyr[0], alt_pyr[0], base_x, base_y, cur_dx, cur_dy, t0,
                                       true);
                float cmx = blockCostAt(ref_pyr[0], alt_pyr[0], base_x, base_y, cur_dx - 1, cur_dy,
                                        t0, true);
                float cpx = blockCostAt(ref_pyr[0], alt_pyr[0], base_x, base_y, cur_dx + 1, cur_dy,
                                        t0, true);
                float cmy = blockCostAt(ref_pyr[0], alt_pyr[0], base_x, base_y, cur_dx, cur_dy - 1,
                                        t0, true);
                float cpy = blockCostAt(ref_pyr[0], alt_pyr[0], base_x, base_y, cur_dx, cur_dy + 1,
                                        t0, true);
                sub_x = parabolicSubpixel(cmx, c0, cpx);
                sub_y = parabolicSubpixel(cmy, c0, cpy);
            }

            out_field->shifts[static_cast<size_t>(gy) * grid_w + gx] = {
                static_cast<float>(cur_dx) + sub_x,
                static_cast<float>(cur_dy) + sub_y,
                best_cost,
            };
        }
    }

    return Status::Ok();
}

Status mergeHdrPlusBurst(const std::vector<RawImage>& burst, const SensorProfile& profile,
                         const BurstAlignConfig& cfg, BurstMergeResult* out_result) {
    if (!out_result || burst.empty()) {
        return Status::Error(ErrorCode::InvalidArgument, "empty burst or null output");
    }
    const RawImage& first = burst[0];
    if (!first.valid() || (first.width & 1U) != 0 || (first.height & 1U) != 0 ||
        first.is_quad_bayer) {
        return Status::Error(ErrorCode::InvalidArgument,
                             "invalid burst frame dimensions or unsupported quad-bayer burst");
    }
    for (size_t i = 1; i < burst.size(); ++i) {
        if (!burst[i].valid() || burst[i].width != first.width || burst[i].height != first.height ||
            burst[i].is_quad_bayer) {
            return Status::Error(ErrorCode::InvalidArgument, "mismatched burst frame dimensions");
        }
    }

    uint32_t ref_idx = 0;
    if (cfg.ref_frame_index >= 0 && static_cast<size_t>(cfg.ref_frame_index) < burst.size()) {
        ref_idx = static_cast<uint32_t>(cfg.ref_frame_index);
    } else {
        ref_idx = selectSharpestReferenceFrame(burst);
    }

    if (burst.size() == 1) {
        out_result->merged_raw = burst[0];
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

    std::vector<std::array<std::vector<float>, 4>> subplanes(nframes);
    std::vector<std::vector<float>> lumas(nframes);
    for (size_t i = 0; i < nframes; ++i) {
        splitBayerSubplanes(burst[i], &subplanes[i], &lumas[i]);
    }

    std::vector<TileMotionField> fields(nframes);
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
        Status st = alignFramePyramid(lumas[ref_idx], lumas[i], qw, qh, cfg, &fields[i]);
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

    double shrink_sum = 0.0;
    uint64_t shrink_cnt = 0;
    double eff_weight_sq_sum = 0.0;
    uint64_t eff_weight_cnt = 0;

    alignas(16) float ref_tile[kDctN * kDctN];
    alignas(16) float alt_tile[kDctN * kDctN];
    alignas(16) float ref_dct[kDctN * kDctN];
    alignas(16) float alt_dct[kDctN * kDctN];
    alignas(16) float merged_dct[kDctN * kDctN];
    alignas(16) float merged_spatial[kDctN * kDctN];

    for (uint32_t gy = 0; gy < grid_h; ++gy) {
        uint32_t ty = std::min(gy * stride, qh > kDctN ? qh - kDctN : 0U);
        for (uint32_t gx = 0; gx < grid_w; ++gx) {
            uint32_t tx = std::min(gx * stride, qw > kDctN ? qw - kDctN : 0U);
            size_t tile_idx = static_cast<size_t>(gy) * grid_w + gx;

            for (uint32_t r = 0; r < kDctN; ++r) {
                uint32_t sy = std::min(ty + r, qh - 1U);
                for (uint32_t c = 0; c < kDctN; ++c) {
                    uint32_t sx = std::min(tx + c, qw - 1U);
                    weight_acc[static_cast<size_t>(sy) * qw + sx] += tbl.window[r] * tbl.window[c];
                }
            }

            for (uint32_t ch = 0; ch < 4U; ++ch) {
                const auto& rplane = subplanes[ref_idx][ch];
                float mean_sig = 0.0f;
                float max_sig = 0.0f;
                for (uint32_t r = 0; r < kDctN; ++r) {
                    uint32_t sy = std::min(ty + r, qh - 1U);
                    for (uint32_t c = 0; c < kDctN; ++c) {
                        uint32_t sx = std::min(tx + c, qw - 1U);
                        float v = rplane[static_cast<size_t>(sy) * qw + sx];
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

                float noise_var =
                    profile.noise_model.variance(mean_sig, cfg.analog_gain, cfg.sensor_temp_c);
                float c_sigma2 = wiener_c * noise_var;
                float hi_guard = max_sig > 0.94f ? 0.35f : 1.0f;

                double ref_w = static_cast<double>(inv_n);
                double alt_w_sq = 0.0;

                for (size_t i = 0; i < nframes; ++i) {
                    if (i == ref_idx) {
                        continue;
                    }
                    const TileShift& sh = fields[i].shifts[tile_idx];
                    const auto& aplane = subplanes[i][ch];
                    for (uint32_t r = 0; r < kDctN; ++r) {
                        float fy = static_cast<float>(ty + r) + sh.dy;
                        for (uint32_t c = 0; c < kDctN; ++c) {
                            float fx = static_cast<float>(tx + c) + sh.dx;
                            alt_tile[r * kDctN + c] =
                                sampleBilinearClamped(aplane, qw, qh, fx, fy);
                        }
                    }

                    dct2d16(alt_tile, alt_dct);
                    float dc_diff = alt_dct[0] - ref_dct[0];
                    float dc_d2 = dc_diff * dc_diff;
                    float dc_gate = (c_sigma2 * 4.0f) / (dc_d2 + c_sigma2 * 4.0f);

                    double tile_w_alt_sum = 0.0;
                    for (uint32_t k = 0; k < kDctN * kDctN; ++k) {
                        float d = alt_dct[k] - ref_dct[k];
                        float d2 = d * d;
                        float shrink = d2 / (d2 + c_sigma2);
                        float w_alt = (1.0f - shrink) * dc_gate * hi_guard;
                        merged_dct[k] += ref_dct[k] + w_alt * d;
                        shrink_sum += static_cast<double>(1.0f - w_alt);
                        shrink_cnt++;
                        tile_w_alt_sum += static_cast<double>(w_alt);
                    }
                    double mean_w_alt = tile_w_alt_sum / static_cast<double>(kDctN * kDctN);
                    ref_w += (1.0 - mean_w_alt) * static_cast<double>(inv_n);
                    double aw = mean_w_alt * static_cast<double>(inv_n);
                    alt_w_sq += aw * aw;
                }

                eff_weight_sq_sum += ref_w * ref_w + alt_w_sq;
                eff_weight_cnt++;

                for (uint32_t k = 0; k < kDctN * kDctN; ++k) {
                    merged_dct[k] *= inv_n;
                }
                idct2d16(merged_dct, merged_spatial);

                for (uint32_t r = 0; r < kDctN; ++r) {
                    uint32_t sy = std::min(ty + r, qh - 1U);
                    for (uint32_t c = 0; c < kDctN; ++c) {
                        uint32_t sx = std::min(tx + c, qw - 1U);
                        float win = tbl.window[r] * tbl.window[c];
                        merged_planes[ch][static_cast<size_t>(sy) * qw + sx] +=
                            win * std::max(0.0f, merged_spatial[r * kDctN + c]);
                    }
                }
            }
        }
    }

    RawImage merged = burst[ref_idx];
    merged.pixels.resize(static_cast<size_t>(w) * h);
    std::array<uint8_t, 4> cfa_map = {
        cfaChannelAt(merged.cfa, 0, 0),
        cfaChannelAt(merged.cfa, 1, 0),
        cfaChannelAt(merged.cfa, 0, 1),
        cfaChannelAt(merged.cfa, 1, 1),
    };
    long max_dn = std::clamp(static_cast<long>(std::lround(merged.white_level)), 1L, 65535L);
    for (uint32_t y = 0; y < qh; ++y) {
        size_t r0 = static_cast<size_t>(y * 2U) * w;
        size_t r1 = static_cast<size_t>(y * 2U + 1U) * w;
        size_t qo = static_cast<size_t>(y) * qw;
        for (uint32_t x = 0; x < qw; ++x) {
            float inv_w = 1.0f / std::max(weight_acc[qo + x], 1e-6f);
            auto toU16 = [&](uint32_t ch) -> uint16_t {
                float norm = merged_planes[ch][qo + x] * inv_w;
                float bl = merged.black_level[cfa_map[ch]];
                float span = std::max(merged.white_level - bl, 1.0f);
                float val = norm * span + bl;
                return static_cast<uint16_t>(std::clamp(std::lround(val), 0L, max_dn));
            };
            uint32_t bx = x * 2U;
            merged.pixels[r0 + bx] = toU16(0);
            merged.pixels[r0 + bx + 1U] = toU16(1);
            merged.pixels[r1 + bx] = toU16(2);
            merged.pixels[r1 + bx + 1U] = toU16(3);
        }
    }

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
