/*
 * SPDX-FileCopyrightText: 2026 The LineageOS Project
 * SPDX-License-Identifier: Apache-2.0
 */

#include "mindone/cam/PortraitBokeh.h"
#include "mindone/cam/TileWorkerPool.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <vector>

namespace mindone::cam {

namespace {

inline bool isAborted(const std::atomic<bool>* abort_flag) {
    return abort_flag != nullptr && abort_flag->load(std::memory_order_acquire);
}

const std::array<float, 256>& srgbToLinearLut() {
    static const std::array<float, 256> kLut = []() {
        std::array<float, 256> t{};
        for (uint32_t i = 0; i < 256U; ++i) {
            const float c = static_cast<float>(i) * (1.0f / 255.0f);
            t[i] = (c <= 0.04045f) ? (c / 12.92f) : std::pow((c + 0.055f) / 1.055f, 2.4f);
        }
        return t;
    }();
    return kLut;
}

const std::array<float, 4097>& linearToSrgbLut() {
    static const std::array<float, 4097> kLut = []() {
        std::array<float, 4097> t{};
        for (uint32_t i = 0; i <= 4096U; ++i) {
            const float x = static_cast<float>(i) * (1.0f / 4096.0f);
            const float s = (x <= 0.0031308f) ? (12.92f * x)
                                              : (1.055f * std::pow(x, 1.0f / 2.4f) - 0.055f);
            t[i] = std::clamp(s, 0.0f, 1.0f) * 255.0f;
        }
        return t;
    }();
    return kLut;
}

inline uint8_t linearToSrgbU8(float lin, const float* lut) {
    if (!std::isfinite(lin) || lin <= 0.0f) {
        return 0U;
    }
    const float c = std::min(lin, 1.0f);
    if (c <= 0.0031308f) {
        return static_cast<uint8_t>(std::clamp(c * (12.92f * 255.0f) + 0.5f, 0.0f, 255.0f));
    }
    const float pos = c * 4096.0f;
    const uint32_t idx = std::min<uint32_t>(static_cast<uint32_t>(pos), 4095U);
    const float frac = pos - static_cast<float>(idx);
    const float s = lut[idx] + (lut[idx + 1U] - lut[idx]) * frac;
    return static_cast<uint8_t>(std::clamp(s + 0.5f, 0.0f, 255.0f));
}

inline float smoothstep01(float e0, float e1, float x) {
    if (e1 <= e0) {
        return x >= e1 ? 1.0f : 0.0f;
    }
    const float t = std::clamp((x - e0) / (e1 - e0), 0.0f, 1.0f);
    return t * t * (3.0f - 2.0f * t);
}

inline float sampleMaskBilinear(const std::vector<float>& mask, uint32_t dim, float fx, float fy) {
    const float max_c = static_cast<float>(dim - 1U);
    const float cx = std::clamp(fx, 0.0f, max_c);
    const float cy = std::clamp(fy, 0.0f, max_c);
    const uint32_t x0 = static_cast<uint32_t>(cx);
    const uint32_t y0 = static_cast<uint32_t>(cy);
    const uint32_t x1 = std::min(x0 + 1U, dim - 1U);
    const uint32_t y1 = std::min(y0 + 1U, dim - 1U);
    const float tx = cx - static_cast<float>(x0);
    const float ty = cy - static_cast<float>(y0);
    const size_t r0 = static_cast<size_t>(y0) * dim;
    const size_t r1 = static_cast<size_t>(y1) * dim;
    const float top = mask[r0 + x0] * (1.0f - tx) + mask[r0 + x1] * tx;
    const float bot = mask[r1 + x0] * (1.0f - tx) + mask[r1 + x1] * tx;
    return top * (1.0f - ty) + bot * ty;
}

void boxBlur4ChPass(const std::vector<float>& src, uint32_t w, uint32_t h, int radius,
                    TileWorkerPool& pool, std::vector<float>* tmp, std::vector<float>* dst) {
    const size_t total = static_cast<size_t>(w) * h * 4U;
    tmp->resize(total);
    dst->resize(total);
    const double inv_k = 1.0 / static_cast<double>(2 * radius + 1);
    const int iw = static_cast<int>(w);
    const int ih = static_cast<int>(h);

    auto runHoriz = [&](uint32_t y0, uint32_t y1, uint32_t) {
        for (uint32_t y = y0; y < y1; ++y) {
            const float* srow = src.data() + static_cast<size_t>(y) * w * 4U;
            float* trow = tmp->data() + static_cast<size_t>(y) * w * 4U;
            double acc0 = static_cast<double>(radius + 1) * static_cast<double>(srow[0]);
            double acc1 = static_cast<double>(radius + 1) * static_cast<double>(srow[1]);
            double acc2 = static_cast<double>(radius + 1) * static_cast<double>(srow[2]);
            double acc3 = static_cast<double>(radius + 1) * static_cast<double>(srow[3]);
            for (int dx = 1; dx <= radius; ++dx) {
                const int sx = std::min(dx, iw - 1);
                const float* sp = srow + static_cast<size_t>(sx) * 4U;
                acc0 += static_cast<double>(sp[0]);
                acc1 += static_cast<double>(sp[1]);
                acc2 += static_cast<double>(sp[2]);
                acc3 += static_cast<double>(sp[3]);
            }
            for (int x = 0; x < iw; ++x) {
                float* dp = trow + static_cast<size_t>(x) * 4U;
                dp[0] = static_cast<float>(acc0 * inv_k);
                dp[1] = static_cast<float>(acc1 * inv_k);
                dp[2] = static_cast<float>(acc2 * inv_k);
                dp[3] = static_cast<float>(acc3 * inv_k);
                const int x_add = std::min(x + radius + 1, iw - 1);
                const int x_sub = std::max(x - radius, 0);
                const float* pa = srow + static_cast<size_t>(x_add) * 4U;
                const float* ps = srow + static_cast<size_t>(x_sub) * 4U;
                acc0 += static_cast<double>(pa[0]) - static_cast<double>(ps[0]);
                acc1 += static_cast<double>(pa[1]) - static_cast<double>(ps[1]);
                acc2 += static_cast<double>(pa[2]) - static_cast<double>(ps[2]);
                acc3 += static_cast<double>(pa[3]) - static_cast<double>(ps[3]);
            }
        }
    };
    if (h >= 64U) {
        pool.parallelFor(0U, h, 32U, runHoriz);
    } else {
        runHoriz(0U, h, 0U);
    }

    const size_t stride = static_cast<size_t>(w) * 4U;
    auto runVert = [&](uint32_t x0, uint32_t x1, uint32_t) {
        for (uint32_t x = x0; x < x1; ++x) {
            const float* col_src = tmp->data() + static_cast<size_t>(x) * 4U;
            float* col_dst = dst->data() + static_cast<size_t>(x) * 4U;
            double acc0 = static_cast<double>(radius + 1) * static_cast<double>(col_src[0]);
            double acc1 = static_cast<double>(radius + 1) * static_cast<double>(col_src[1]);
            double acc2 = static_cast<double>(radius + 1) * static_cast<double>(col_src[2]);
            double acc3 = static_cast<double>(radius + 1) * static_cast<double>(col_src[3]);
            for (int dy = 1; dy <= radius; ++dy) {
                const int sy = std::min(dy, ih - 1);
                const float* sp = col_src + static_cast<size_t>(sy) * stride;
                acc0 += static_cast<double>(sp[0]);
                acc1 += static_cast<double>(sp[1]);
                acc2 += static_cast<double>(sp[2]);
                acc3 += static_cast<double>(sp[3]);
            }
            for (int y = 0; y < ih; ++y) {
                float* dp = col_dst + static_cast<size_t>(y) * stride;
                dp[0] = static_cast<float>(acc0 * inv_k);
                dp[1] = static_cast<float>(acc1 * inv_k);
                dp[2] = static_cast<float>(acc2 * inv_k);
                dp[3] = static_cast<float>(acc3 * inv_k);
                const int y_add = std::min(y + radius + 1, ih - 1);
                const int y_sub = std::max(y - radius, 0);
                const float* pa = col_src + static_cast<size_t>(y_add) * stride;
                const float* ps = col_src + static_cast<size_t>(y_sub) * stride;
                acc0 += static_cast<double>(pa[0]) - static_cast<double>(ps[0]);
                acc1 += static_cast<double>(pa[1]) - static_cast<double>(ps[1]);
                acc2 += static_cast<double>(pa[2]) - static_cast<double>(ps[2]);
                acc3 += static_cast<double>(pa[3]) - static_cast<double>(ps[3]);
            }
        }
    };
    if (w >= 64U) {
        pool.parallelFor(0U, w, 32U, runVert);
    } else {
        runVert(0U, w, 0U);
    }
}

void pushPullFillBackground(std::vector<float>* rgba, uint32_t w, uint32_t h) {
    struct Level {
        uint32_t w = 0;
        uint32_t h = 0;
        std::vector<float> data;
    };
    std::vector<Level> pyr;
    uint32_t cw = w;
    uint32_t ch = h;
    const float* cur_ptr = rgba->data();

    while (cw > 1U || ch > 1U) {
        const uint32_t nw = std::max(1U, (cw + 1U) / 2U);
        const uint32_t nh = std::max(1U, (ch + 1U) / 2U);
        Level next;
        next.w = nw;
        next.h = nh;
        next.data.assign(static_cast<size_t>(nw) * nh * 4U, 0.0f);
        bool next_has_holes = false;
        for (uint32_t y = 0; y < nh; ++y) {
            const uint32_t sy0 = std::min(y * 2U, ch - 1U);
            const uint32_t sy1 = std::min(sy0 + 1U, ch - 1U);
            const float* r0 = cur_ptr + static_cast<size_t>(sy0) * cw * 4U;
            const float* r1 = cur_ptr + static_cast<size_t>(sy1) * cw * 4U;
            float* dst_row = next.data.data() + static_cast<size_t>(y) * nw * 4U;
            for (uint32_t x = 0; x < nw; ++x) {
                const uint32_t sx0 = std::min(x * 2U, cw - 1U);
                const uint32_t sx1 = std::min(sx0 + 1U, cw - 1U);
                const float* p00 = r0 + static_cast<size_t>(sx0) * 4U;
                const float* p10 = r0 + static_cast<size_t>(sx1) * 4U;
                const float* p01 = r1 + static_cast<size_t>(sx0) * 4U;
                const float* p11 = r1 + static_cast<size_t>(sx1) * 4U;
                const float w00 = p00[3];
                const float w10 = p10[3];
                const float w01 = p01[3];
                const float w11 = p11[3];
                const float sw = w00 + w10 + w01 + w11;
                float* dp = dst_row + static_cast<size_t>(x) * 4U;
                if (sw > 1e-4f) {
                    const float inv_sw = 1.0f / sw;
                    dp[0] = (p00[0] * w00 + p10[0] * w10 + p01[0] * w01 + p11[0] * w11) * inv_sw;
                    dp[1] = (p00[1] * w00 + p10[1] * w10 + p01[1] * w01 + p11[1] * w11) * inv_sw;
                    dp[2] = (p00[2] * w00 + p10[2] * w10 + p01[2] * w01 + p11[2] * w11) * inv_sw;
                    dp[3] = 1.0f;
                } else {
                    next_has_holes = true;
                }
            }
        }
        pyr.push_back(std::move(next));
        cw = pyr.back().w;
        ch = pyr.back().h;
        cur_ptr = pyr.back().data.data();
        if (!next_has_holes) {
            break;
        }
    }

    auto pullLevel = [](float* child, uint32_t dst_w, uint32_t dst_h, const float* parent,
                        uint32_t src_w, uint32_t src_h) {
        const float max_px = static_cast<float>(src_w - 1U);
        const float max_py = static_cast<float>(src_h - 1U);
        for (uint32_t y = 0; y < dst_h; ++y) {
            const float fy =
                std::clamp((static_cast<float>(y) + 0.5f) * 0.5f - 0.5f, 0.0f, max_py);
            const uint32_t py0 = static_cast<uint32_t>(fy);
            const uint32_t py1 = std::min(py0 + 1U, src_h - 1U);
            const float ty = fy - static_cast<float>(py0);
            const float ity = 1.0f - ty;
            const float* pr0 = parent + static_cast<size_t>(py0) * src_w * 4U;
            const float* pr1 = parent + static_cast<size_t>(py1) * src_w * 4U;
            float* drow = child + static_cast<size_t>(y) * dst_w * 4U;
            for (uint32_t x = 0; x < dst_w; ++x) {
                float* dp = drow + static_cast<size_t>(x) * 4U;
                if (dp[3] > 0.02f) {
                    continue;
                }
                const float fx =
                    std::clamp((static_cast<float>(x) + 0.5f) * 0.5f - 0.5f, 0.0f, max_px);
                const uint32_t px0 = static_cast<uint32_t>(fx);
                const uint32_t px1 = std::min(px0 + 1U, src_w - 1U);
                const float tx = fx - static_cast<float>(px0);
                const float itx = 1.0f - tx;
                const float* p00 = pr0 + static_cast<size_t>(px0) * 4U;
                const float* p10 = pr0 + static_cast<size_t>(px1) * 4U;
                const float* p01 = pr1 + static_cast<size_t>(px0) * 4U;
                const float* p11 = pr1 + static_cast<size_t>(px1) * 4U;
                const float w00 = itx * ity * p00[3];
                const float w10 = tx * ity * p10[3];
                const float w01 = itx * ty * p01[3];
                const float w11 = tx * ty * p11[3];
                const float sw = w00 + w10 + w01 + w11;
                if (sw > 1e-4f) {
                    const float inv_sw = 1.0f / sw;
                    dp[0] = (p00[0] * w00 + p10[0] * w10 + p01[0] * w01 + p11[0] * w11) * inv_sw;
                    dp[1] = (p00[1] * w00 + p10[1] * w10 + p01[1] * w01 + p11[1] * w11) * inv_sw;
                    dp[2] = (p00[2] * w00 + p10[2] * w10 + p01[2] * w01 + p11[2] * w11) * inv_sw;
                    dp[3] = 1.0f;
                }
            }
        }
    };

    for (size_t k = pyr.size(); k > 0U; --k) {
        const Level& parent = pyr[k - 1U];
        if (k > 1U) {
            Level& child = pyr[k - 2U];
            pullLevel(child.data.data(), child.w, child.h, parent.data.data(), parent.w, parent.h);
        } else {
            pullLevel(rgba->data(), w, h, parent.data.data(), parent.w, parent.h);
        }
    }
}

}

bool applyPortraitBokeh(RgbImageU8* srgb, const std::vector<float>& mask_256, float strength,
                        const PortraitBokehConfig* cfg, const std::atomic<bool>* abort_flag) {
    constexpr uint32_t kMaskDim = 256U;
    constexpr size_t kMaskPixels = static_cast<size_t>(kMaskDim) * kMaskDim;
    if (isAborted(abort_flag) || !srgb || !srgb->valid() || srgb->width < 8U || srgb->height < 8U ||
        mask_256.size() != kMaskPixels || !std::isfinite(strength)) {
        return false;
    }
    const float str = std::clamp(strength, 0.0f, 1.0f);
    if (str < 0.05f) {
        return false;
    }
    const PortraitBokehConfig eff = cfg ? *cfg : PortraitBokehConfig{};
    const float min_fg = std::clamp(eff.min_fg_ratio, 0.0f, 0.99f);
    const float max_fg = std::clamp(eff.max_fg_ratio, min_fg, 1.0f);
    const float edge_lo = std::clamp(eff.edge_lo, 0.0f, 0.95f);
    const float edge_hi = std::clamp(eff.edge_hi, edge_lo + 0.02f, 1.0f);

    std::vector<float> clean_mask(kMaskPixels);
    uint32_t fg_count = 0U;
    for (size_t i = 0; i < kMaskPixels; ++i) {
        const float m = std::isfinite(mask_256[i]) ? std::clamp(mask_256[i], 0.0f, 1.0f) : 0.0f;
        clean_mask[i] = m;
        if (m > 0.5f) {
            ++fg_count;
        }
    }
    const float fg_ratio = static_cast<float>(fg_count) / static_cast<float>(kMaskPixels);
    if (fg_ratio < min_fg || fg_ratio > max_fg) {
        return false;
    }

    std::vector<float> tmp_mask(kMaskPixels);
    std::vector<float> feathered_mask(kMaskPixels);
    std::vector<float> dilated_tmp(kMaskPixels);
    std::vector<float> fg_dilated(kMaskPixels);
    for (uint32_t y = 0; y < kMaskDim; ++y) {
        const size_t row = static_cast<size_t>(y) * kMaskDim;
        for (uint32_t x = 0; x < kMaskDim; ++x) {
            const uint32_t xm = (x > 0U) ? (x - 1U) : 0U;
            const uint32_t xp = std::min(x + 1U, kMaskDim - 1U);
            tmp_mask[row + x] =
                0.25f * clean_mask[row + xm] + 0.50f * clean_mask[row + x] +
                0.25f * clean_mask[row + xp];
            dilated_tmp[row + x] =
                std::max({clean_mask[row + xm], clean_mask[row + x], clean_mask[row + xp]});
        }
    }
    for (uint32_t y = 0; y < kMaskDim; ++y) {
        const uint32_t ym = (y > 0U) ? (y - 1U) : 0U;
        const uint32_t yp = std::min(y + 1U, kMaskDim - 1U);
        const size_t r0 = static_cast<size_t>(ym) * kMaskDim;
        const size_t r1 = static_cast<size_t>(y) * kMaskDim;
        const size_t r2 = static_cast<size_t>(yp) * kMaskDim;
        for (uint32_t x = 0; x < kMaskDim; ++x) {
            feathered_mask[r1 + x] =
                0.25f * tmp_mask[r0 + x] + 0.50f * tmp_mask[r1 + x] + 0.25f * tmp_mask[r2 + x];
            fg_dilated[r1 + x] =
                std::max({dilated_tmp[r0 + x], dilated_tmp[r1 + x], dilated_tmp[r2 + x]});
        }
    }

    if (isAborted(abort_flag)) {
        return false;
    }

    const uint32_t w = srgb->width;
    const uint32_t h = srgb->height;
    const uint32_t min_dim = std::min(w, h);
    const uint32_t ds = (min_dim >= 960U) ? 4U : ((min_dim >= 192U) ? 2U : 1U);
    const uint32_t bw = std::max(4U, (w + ds - 1U) / ds);
    const uint32_t bh = std::max(4U, (h + ds - 1U) / ds);
    const float blur_frac = std::clamp(eff.blur_radius_fraction, 0.002f, 0.06f);
    const float target_sigma = str * 0.5f * blur_frac * static_cast<float>(min_dim);
    const int radius =
        std::clamp(static_cast<int>(std::lround(target_sigma / static_cast<float>(ds))), 1, 24);

    const float* srgb_to_lin = srgbToLinearLut().data();
    const float* lin_to_srgb = linearToSrgbLut().data();
    TileWorkerPool& pool = TileWorkerPool::sharedBackground();
    std::vector<float> buf_a(static_cast<size_t>(bw) * bh * 4U, 0.0f);
    const uint8_t* src_ptr = srgb->rgb.data();
    const float inv_w = 1.0f / static_cast<float>(w);
    const float inv_h = 1.0f / static_cast<float>(h);

    auto populateDownsample = [&](bool use_dilation) -> uint64_t {
        std::atomic<uint64_t> valid_bg_cells{0ULL};
        auto runDownsample = [&](uint32_t by0, uint32_t by1, uint32_t) {
            uint64_t local_valid = 0ULL;
            for (uint32_t by = by0; by < by1; ++by) {
                const uint32_t sy0 = std::min(by * ds, h - 1U);
                const uint32_t sy1 = std::min(sy0 + ds, h);
                const float my =
                    (0.5f * static_cast<float>(sy0 + sy1) * inv_h) * static_cast<float>(kMaskDim) -
                    0.5f;
                float* drow = buf_a.data() + static_cast<size_t>(by) * bw * 4U;
                for (uint32_t bx = 0; bx < bw; ++bx) {
                    const uint32_t sx0 = std::min(bx * ds, w - 1U);
                    const uint32_t sx1 = std::min(sx0 + ds, w);
                    const float mx =
                        (0.5f * static_cast<float>(sx0 + sx1) * inv_w) *
                            static_cast<float>(kMaskDim) -
                        0.5f;
                    float m_guard = sampleMaskBilinear(feathered_mask, kMaskDim, mx, my);
                    if (use_dilation) {
                        m_guard = std::max(m_guard,
                                           sampleMaskBilinear(fg_dilated, kMaskDim, mx, my));
                    }
                    const float fg_s = smoothstep01(edge_lo, edge_hi, m_guard);
                    const float w_bg = std::max(1.0f - fg_s, 0.0f);
                    float* dp = drow + static_cast<size_t>(bx) * 4U;
                    if (w_bg <= 1e-4f) {
                        dp[0] = 0.0f;
                        dp[1] = 0.0f;
                        dp[2] = 0.0f;
                        dp[3] = 0.0f;
                        continue;
                    }
                    ++local_valid;
                    double sr = 0.0;
                    double sg = 0.0;
                    double sb = 0.0;
                    uint32_t cnt = 0U;
                    for (uint32_t sy = sy0; sy < sy1; ++sy) {
                        const uint8_t* srow = src_ptr + static_cast<size_t>(sy) * w * 3U;
                        for (uint32_t sx = sx0; sx < sx1; ++sx) {
                            const uint8_t* px = srow + static_cast<size_t>(sx) * 3U;
                            sr += static_cast<double>(srgb_to_lin[px[0]]);
                            sg += static_cast<double>(srgb_to_lin[px[1]]);
                            sb += static_cast<double>(srgb_to_lin[px[2]]);
                            ++cnt;
                        }
                    }
                    const double inv_c =
                        cnt > 0U ? (static_cast<double>(w_bg) / static_cast<double>(cnt)) : 0.0;
                    dp[0] = static_cast<float>(sr * inv_c);
                    dp[1] = static_cast<float>(sg * inv_c);
                    dp[2] = static_cast<float>(sb * inv_c);
                    dp[3] = w_bg;
                }
            }
            valid_bg_cells.fetch_add(local_valid, std::memory_order_relaxed);
        };
        if (bh >= 64U) {
            pool.parallelFor(0U, bh, 32U, runDownsample);
        } else {
            runDownsample(0U, bh, 0U);
        }
        return valid_bg_cells.load(std::memory_order_relaxed);
    };

    if (populateDownsample(true) == 0ULL) {
        if (populateDownsample(false) == 0ULL) {
            return false;
        }
    }

    std::vector<float> buf_tmp;
    std::vector<float> buf_b;
    for (int pass = 0; pass < 3; ++pass) {
        if (isAborted(abort_flag)) {
            return false;
        }
        boxBlur4ChPass(buf_a, bw, bh, radius, pool, &buf_tmp, &buf_b);
        buf_a.swap(buf_b);
    }

    if (isAborted(abort_flag)) {
        return false;
    }

    const size_t b_npix = static_cast<size_t>(bw) * bh;
    std::vector<float> blurred_rgba(b_npix * 4U, 0.0f);
    bool has_holes = false;
    bool has_valid = false;
    for (size_t i = 0; i < b_npix; ++i) {
        const float wt = buf_a[i * 4U + 3U];
        float* dp = blurred_rgba.data() + i * 4U;
        if (wt > 0.02f) {
            const float inv_wt = 1.0f / wt;
            dp[0] = std::clamp(buf_a[i * 4U + 0U] * inv_wt, 0.0f, 1.0f);
            dp[1] = std::clamp(buf_a[i * 4U + 1U] * inv_wt, 0.0f, 1.0f);
            dp[2] = std::clamp(buf_a[i * 4U + 2U] * inv_wt, 0.0f, 1.0f);
            dp[3] = 1.0f;
            has_valid = true;
        } else {
            dp[0] = 0.0f;
            dp[1] = 0.0f;
            dp[2] = 0.0f;
            dp[3] = 0.0f;
            has_holes = true;
        }
    }
    if (!has_valid) {
        return false;
    }
    if (has_holes) {
        pushPullFillBackground(&blurred_rgba, bw, bh);
    }

    if (isAborted(abort_flag)) {
        return false;
    }

    std::vector<uint32_t> mx0_lut(w);
    std::vector<uint32_t> mx1_lut(w);
    std::vector<float> mtx_lut(w);
    std::vector<uint32_t> bx0_lut(w);
    std::vector<uint32_t> bx1_lut(w);
    std::vector<float> btx_lut(w);
    const float max_mx = static_cast<float>(kMaskDim - 1U);
    const float max_bx = static_cast<float>(bw - 1U);
    const float inv_ds = 1.0f / static_cast<float>(ds);
    for (uint32_t x = 0; x < w; ++x) {
        const float u = (static_cast<float>(x) + 0.5f) * inv_w;
        const float mfx = std::clamp(u * static_cast<float>(kMaskDim) - 0.5f, 0.0f, max_mx);
        const uint32_t mx0 = static_cast<uint32_t>(mfx);
        mx0_lut[x] = mx0;
        mx1_lut[x] = std::min(mx0 + 1U, kMaskDim - 1U);
        mtx_lut[x] = mfx - static_cast<float>(mx0);

        const float bfx = std::clamp((static_cast<float>(x) + 0.5f) * inv_ds - 0.5f, 0.0f, max_bx);
        const uint32_t bx0 = static_cast<uint32_t>(bfx);
        bx0_lut[x] = bx0 * 4U;
        bx1_lut[x] = std::min(bx0 + 1U, bw - 1U) * 4U;
        btx_lut[x] = bfx - static_cast<float>(bx0);
    }

    uint8_t* dst_ptr = srgb->rgb.data();
    const float* m_ptr = feathered_mask.data();
    const float* b_ptr = blurred_rgba.data();
    const size_t b_stride = static_cast<size_t>(bw) * 4U;
    const float max_my = static_cast<float>(kMaskDim - 1U);
    const float max_by = static_cast<float>(bh - 1U);

    auto runComposite = [&](uint32_t y0, uint32_t y1, uint32_t) {
        for (uint32_t y = y0; y < y1; ++y) {
            const float v = (static_cast<float>(y) + 0.5f) * inv_h;
            const float mfy = std::clamp(v * static_cast<float>(kMaskDim) - 0.5f, 0.0f, max_my);
            const uint32_t my0 = static_cast<uint32_t>(mfy);
            const uint32_t my1 = std::min(my0 + 1U, kMaskDim - 1U);
            const float mty = mfy - static_cast<float>(my0);
            const float imty = 1.0f - mty;
            const float* mr0 = m_ptr + static_cast<size_t>(my0) * kMaskDim;
            const float* mr1 = m_ptr + static_cast<size_t>(my1) * kMaskDim;

            const float bfy =
                std::clamp((static_cast<float>(y) + 0.5f) * inv_ds - 0.5f, 0.0f, max_by);
            const uint32_t by0 = static_cast<uint32_t>(bfy);
            const uint32_t by1 = std::min(by0 + 1U, bh - 1U);
            const float bty = bfy - static_cast<float>(by0);
            const float ibty = 1.0f - bty;
            const float* br0 = b_ptr + static_cast<size_t>(by0) * b_stride;
            const float* br1 = b_ptr + static_cast<size_t>(by1) * b_stride;

            uint8_t* out_row = dst_ptr + static_cast<size_t>(y) * w * 3U;
            for (uint32_t x = 0; x < w; ++x) {
                const uint32_t mx0 = mx0_lut[x];
                const uint32_t mx1 = mx1_lut[x];
                const float mtx = mtx_lut[x];
                const float imtx = 1.0f - mtx;
                const float m_top = mr0[mx0] * imtx + mr0[mx1] * mtx;
                const float m_bot = mr1[mx0] * imtx + mr1[mx1] * mtx;
                const float m_val = m_top * imty + m_bot * mty;
                const float fg = smoothstep01(edge_lo, edge_hi, m_val);
                const float bg_alpha = 1.0f - fg;
                if (bg_alpha <= 1e-4f) {
                    continue;
                }
                const float fg_alpha = fg;
                const uint32_t bo0 = bx0_lut[x];
                const uint32_t bo1 = bx1_lut[x];
                const float btx = btx_lut[x];
                const float ibtx = 1.0f - btx;
                uint8_t* px = out_row + static_cast<size_t>(x) * 3U;
                for (uint32_t c = 0; c < 3U; ++c) {
                    const float top = br0[bo0 + c] * ibtx + br0[bo1 + c] * btx;
                    const float bot = br1[bo0 + c] * ibtx + br1[bo1 + c] * btx;
                    const float blur_lin = top * ibty + bot * bty;
                    const float src_lin = srgb_to_lin[px[c]];
                    const float mixed_lin = src_lin * fg_alpha + blur_lin * bg_alpha;
                    px[c] = linearToSrgbU8(mixed_lin, lin_to_srgb);
                }
            }
        }
    };
    if (static_cast<size_t>(w) * h >= 65536U && h >= 64U) {
        pool.parallelFor(0U, h, 32U, runComposite);
    } else {
        runComposite(0U, h, 0U);
    }
    return true;
}

}
