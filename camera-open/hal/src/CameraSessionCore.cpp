/*
 * SPDX-FileCopyrightText: 2026 The LineageOS Project
 * SPDX-License-Identifier: Apache-2.0
 */

#include "mindone/cam/hal/CameraSessionCore.h"
#include "mindone/cam/BurstAlignMerge.h"
#include "mindone/cam/Imx766Eeprom.h"
#include "mindone/cam/JpegEncoder.h"
#include "mindone/cam/PortraitBokeh.h"
#include "mindone/cam/RawUnpacker.h"
#include "mindone/cam/UltraHdrGainmap.h"
#include "mindone/cam/WronskiMfsr.h"
#include "mindone/cam/YuvEncoder.h"
#include "mindone/cam/hal/HallFlipMonitor.h"
#include "mindone/cam/hal/HfImuPoller.h"
#include "mindone/cam/hal/MtkIsp6sLegacyBackend.h"
#include "mindone/cam/hal/OisController.h"
#include "mindone/cam/hal/V4l2CaptureBackend.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <unistd.h>

#if defined(__ANDROID__)
#include <sys/system_properties.h>
#endif

namespace mindone::cam::hal {

namespace {

std::string formatExifDateTimeNow() {
    std::time_t now = std::time(nullptr);
    std::tm tm_buf{};
    if (localtime_r(&now, &tm_buf) == nullptr) {
        return "2026:01:01 00:00:00";
    }
    char out[32] = {};
    std::snprintf(out, sizeof(out), "%04d:%02d:%02d %02d:%02d:%02d", tm_buf.tm_year + 1900,
                  tm_buf.tm_mon + 1, tm_buf.tm_mday, tm_buf.tm_hour, tm_buf.tm_min, tm_buf.tm_sec);
    return std::string(out);
}

uint16_t jpegDegreesToExifOrientation(int32_t degrees) {
    int32_t norm = ((degrees % 360) + 360) % 360;
    if (norm == 90) return 6U;
    if (norm == 180) return 3U;
    if (norm == 270) return 8U;
    return 1U;
}

bool allowWritableAiOverride() {
#if defined(__ANDROID__)
    char prop[PROP_VALUE_MAX] = {};
    if (__system_property_get("ro.debuggable", prop) > 0 && prop[0] == '1' && prop[1] == '\0') {
        return true;
    }
    char btype[PROP_VALUE_MAX] = {};
    if (__system_property_get("ro.build.type", btype) > 0 &&
        (std::strcmp(btype, "userdebug") == 0 || std::strcmp(btype, "eng") == 0)) {
        return true;
    }
    return false;
#else
    return true;
#endif
}

bool isValidLookName(const std::string& raw) {
    if (raw.empty() || raw.size() > 32U) {
        return false;
    }
    for (char ch : raw) {
        const bool ok =
            (ch >= 'a' && ch <= 'z') || (ch >= '0' && ch <= '9') || ch == '_' || ch == '-';
        if (!ok) {
            return false;
        }
    }
    return true;
}

std::string resolveDefaultLookName() {
#if defined(__ANDROID__)
    char prop[PROP_VALUE_MAX] = {};
    if (__system_property_get("persist.vendor.camera.look", prop) > 0 && prop[0] != '\0') {
        std::string val(prop);
        if (isValidLookName(val)) {
            return val;
        }
    }
#endif
    return "natural";
}

Status loadLookPresetFromDirectory(const std::string& looks_dir, const std::string& explicit_name,
                                   LookPreset* out_look) {
    if (!out_look || looks_dir.empty()) {
        return Status::Error(ErrorCode::InvalidArgument, "invalid look preset directory");
    }
    if (!explicit_name.empty() && !isValidLookName(explicit_name)) {
        return Status::Error(ErrorCode::InvalidArgument, "invalid look preset name");
    }
    const std::string name = explicit_name.empty() ? resolveDefaultLookName() : explicit_name;
    Status st = loadLookPresetJsonFile(looks_dir + "/" + name + ".json", out_look);
    if (st.ok()) {
        return st;
    }
    if (explicit_name.empty() && name != "natural") {
        return loadLookPresetJsonFile(looks_dir + "/natural.json", out_look);
    }
    return st;
}

std::shared_ptr<ICaptureBackend> createDefaultCaptureBackend() {
    auto rep = MtkIsp6sLegacyBackend::probeHardware();
    if (rep.recommended_backend == "legacy_mtk_isp6s") {
        return std::make_shared<MtkIsp6sLegacyBackend>();
    }
    V4l2DevicePaths paths;
    paths.buffer_count = 6U;
    paths.exposure_pipeline_lag_frames = 2U;
    return std::make_shared<V4l2CaptureBackend>(paths);
}

bool downsampleRawForC5(const RawImage& src, RawImage* dst) {
    if (!dst || !src.valid() || src.width < 4U || src.height < 4U) {
        return false;
    }
    const uint32_t cell = src.is_quad_bayer ? 4U : 2U;
    const uint32_t align_mask = ~(cell - 1U);
    const uint32_t dst_qw = std::min<uint32_t>(64U, std::max<uint32_t>(2U, src.width / cell));
    const uint32_t dst_qh = std::min<uint32_t>(48U, std::max<uint32_t>(2U, src.height / cell));
    dst->width = dst_qw * 2U;
    dst->height = dst_qh * 2U;
    dst->sensor_full_width = dst->width;
    dst->sensor_full_height = dst->height;
    dst->sensor_crop_x = 0U;
    dst->sensor_crop_y = 0U;
    dst->bit_depth = src.bit_depth;
    dst->cfa = src.cfa;
    dst->is_quad_bayer = false;
    dst->black_level = src.black_level;
    dst->white_level = src.white_level;
    dst->packed_raw10.clear();
    dst->packed_stride_bytes = 0U;
    dst->packed_is_mtk_raw10 = false;
    dst->releaseBorrowed();
    dst->pixels.resize(static_cast<size_t>(dst->width) * dst->height);

    const bool use_packed = src.pixels.empty() && src.hasPackedMtkRaw10();
    const uint16_t* raw_pixels = src.pixels.empty() ? nullptr : src.pixels.data();
    if (!raw_pixels && !use_packed) {
        return false;
    }
    RawImage::ScopedCpuReadSync cpu_sync(use_packed ? &src : nullptr);
    const uint8_t* packed_base = use_packed ? src.packedData() : nullptr;
    const size_t min_stride = static_cast<size_t>(src.width / 4U) * 5U;
    const size_t packed_stride =
        src.packed_stride_bytes > 0U ? static_cast<size_t>(src.packed_stride_bytes) : min_stride;
    const uint32_t half = cell >> 1U;
    const uint32_t src_w = src.width;

    auto sampleU16 = [&](uint32_t px, uint32_t py) -> uint16_t {
        if (raw_pixels) {
            return raw_pixels[static_cast<size_t>(py) * src_w + px];
        }
        const uint8_t* grp = packed_base + static_cast<size_t>(py) * packed_stride +
                             static_cast<size_t>(px >> 2U) * 5U;
        uint32_t lo = 0U;
        std::memcpy(&lo, grp, sizeof(lo));
        const uint64_t w = static_cast<uint64_t>(lo) | (static_cast<uint64_t>(grp[4]) << 32U);
        return static_cast<uint16_t>((w >> ((px & 3U) * 10U)) & 0x03FFU);
    };

    const uint32_t max_sx = (src.width - cell) & align_mask;
    const uint32_t max_sy = (src.height - cell) & align_mask;
    for (uint32_t qy = 0U; qy < dst_qh; ++qy) {
        const uint32_t sy =
            std::min<uint32_t>(
                static_cast<uint32_t>((static_cast<uint64_t>(qy) * src.height) / dst_qh), max_sy) &
            align_mask;
        uint16_t* d0 = dst->pixels.data() + static_cast<size_t>(qy * 2U) * dst->width;
        uint16_t* d1 = d0 + dst->width;
        for (uint32_t qx = 0U; qx < dst_qw; ++qx) {
            const uint32_t sx =
                std::min<uint32_t>(
                    static_cast<uint32_t>((static_cast<uint64_t>(qx) * src.width) / dst_qw),
                    max_sx) &
                align_mask;
            d0[qx * 2U + 0U] = sampleU16(sx, sy);
            d0[qx * 2U + 1U] = sampleU16(sx + half, sy);
            d1[qx * 2U + 0U] = sampleU16(sx, sy + half);
            d1[qx * 2U + 1U] = sampleU16(sx + half, sy + half);
        }
    }
    return true;
}

float smoothstepClamp(float lo, float hi, float x) {
    const float t = std::clamp((x - lo) / std::max(hi - lo, 1e-6f), 0.0f, 1.0f);
    return t * t * (3.0f - 2.0f * t);
}

struct AspectCropRect {
    float ox = 0.0f;
    float oy = 0.0f;
    float w = 0.0f;
    float h = 0.0f;
};

AspectCropRect computeAspectMatchedCrop(uint32_t src_w, uint32_t src_h, uint32_t dst_w,
                                        uint32_t dst_h, const std::array<float, 4>& norm_crop) {
    const float sw = static_cast<float>(src_w);
    const float sh = static_cast<float>(src_h);
    const float nx = std::isfinite(norm_crop[0]) ? std::clamp(norm_crop[0], 0.0f, 0.999f) : 0.0f;
    const float ny = std::isfinite(norm_crop[1]) ? std::clamp(norm_crop[1], 0.0f, 0.999f) : 0.0f;
    const float nw =
        std::isfinite(norm_crop[2]) ? std::clamp(norm_crop[2], 1e-4f, 1.0f - nx) : (1.0f - nx);
    const float nh =
        std::isfinite(norm_crop[3]) ? std::clamp(norm_crop[3], 1e-4f, 1.0f - ny) : (1.0f - ny);
    const float bx = nx * sw;
    const float by = ny * sh;
    const float bw = std::clamp(nw * sw, 1.0f, sw);
    const float bh = std::clamp(nh * sh, 1.0f, sh);
    const float box_aspect = bw / std::max(bh, 1e-4f);
    const float dst_aspect = static_cast<float>(dst_w) / static_cast<float>(std::max(dst_h, 1U));
    float crop_w = bw;
    float crop_h = bh;
    float ox = bx;
    float oy = by;
    if (box_aspect > dst_aspect * 1.001f) {
        crop_w = std::clamp(bh * dst_aspect, 1.0f, bw);
        ox = bx + 0.5f * (bw - crop_w);
    } else if (dst_aspect > box_aspect * 1.001f) {
        crop_h = std::clamp(bw / dst_aspect, 1.0f, bh);
        oy = by + 0.5f * (bh - crop_h);
    }
    ox = std::clamp(ox, 0.0f, std::max(0.0f, sw - crop_w));
    oy = std::clamp(oy, 0.0f, std::max(0.0f, sh - crop_h));
    return {ox, oy, crop_w, crop_h};
}

void applyCropAndAspectToMesh(RollingShutterMesh* mesh, uint32_t raw_w, uint32_t raw_h,
                              uint32_t dst_w, uint32_t dst_h,
                              const std::array<float, 4>& norm_crop) {
    if (!mesh || mesh->width < 2U || mesh->height < 2U || raw_w == 0U || raw_h == 0U ||
        dst_w == 0U || dst_h == 0U) {
        return;
    }
    const AspectCropRect cr = computeAspectMatchedCrop(raw_w, raw_h, dst_w, dst_h, norm_crop);
    const float rx = std::clamp(cr.w / static_cast<float>(raw_w), 1e-4f, 1.0f);
    const float ry = std::clamp(cr.h / static_cast<float>(raw_h), 1e-4f, 1.0f);
    const float tx = (cr.ox / static_cast<float>(raw_w)) * static_cast<float>(mesh->width);
    const float ty = (cr.oy / static_cast<float>(raw_h)) * static_cast<float>(mesh->height);
    if (std::fabs(rx - 1.0f) < 1e-4f && std::fabs(ry - 1.0f) < 1e-4f && std::fabs(tx) < 1e-3f &&
        std::fabs(ty) < 1e-3f) {
        return;
    }
    for (auto& h : mesh->homographies) {
        const auto m = h.m;
        h.m[0] = m[0] * rx;
        h.m[1] = m[1] * ry;
        h.m[2] = m[0] * tx + m[1] * ty + m[2];
        h.m[3] = m[3] * rx;
        h.m[4] = m[4] * ry;
        h.m[5] = m[3] * tx + m[4] * ty + m[5];
        h.m[6] = m[6] * rx;
        h.m[7] = m[7] * ry;
        h.m[8] = m[6] * tx + m[7] * ty + m[8];
    }
}

RgbImageU8 resizeRgbBilinear(const RgbImageU8& src, uint32_t dst_w, uint32_t dst_h,
                             TileWorkerPool& pool,
                             const std::array<float, 4>& norm_crop = {0.0f, 0.0f, 1.0f, 1.0f}) {
    if (!src.valid() || dst_w == 0 || dst_h == 0) {
        return src;
    }
    const AspectCropRect cr =
        computeAspectMatchedCrop(src.width, src.height, dst_w, dst_h, norm_crop);
    if (src.width == dst_w && src.height == dst_h && cr.ox <= 0.5f && cr.oy <= 0.5f &&
        cr.w >= static_cast<float>(src.width) - 0.5f &&
        cr.h >= static_cast<float>(src.height) - 0.5f) {
        return src;
    }
    if (std::fabs(cr.w - static_cast<float>(dst_w)) <= 0.5f &&
        std::fabs(cr.h - static_cast<float>(dst_h)) <= 0.5f) {
        const uint32_t ix = static_cast<uint32_t>(
            std::clamp<long>(std::lround(cr.ox), 0L,
                             static_cast<long>(src.width > dst_w ? src.width - dst_w : 0U)));
        const uint32_t iy = static_cast<uint32_t>(
            std::clamp<long>(std::lround(cr.oy), 0L,
                             static_cast<long>(src.height > dst_h ? src.height - dst_h : 0U)));
        if (ix + dst_w <= src.width && iy + dst_h <= src.height) {
            RgbImageU8 dst;
            dst.width = dst_w;
            dst.height = dst_h;
            dst.rgb.resize(static_cast<size_t>(dst_w) * dst_h * 3U);
            const size_t src_stride = static_cast<size_t>(src.width) * 3U;
            const size_t dst_stride = static_cast<size_t>(dst_w) * 3U;
            const uint8_t* src_ptr = src.rgb.data() + static_cast<size_t>(ix) * 3U;
            uint8_t* dst_ptr = dst.rgb.data();
            auto copyRows = [&](uint32_t y_begin, uint32_t y_end, uint32_t) {
                for (uint32_t y = y_begin; y < y_end; ++y) {
                    std::memcpy(dst_ptr + static_cast<size_t>(y) * dst_stride,
                                src_ptr + static_cast<size_t>(iy + y) * src_stride, dst_stride);
                }
            };
            if (static_cast<size_t>(dst_w) * dst_h >= 262144U && dst_h >= 64U) {
                pool.parallelFor(0U, dst_h, 64U, copyRows);
            } else {
                copyRows(0U, dst_h, 0U);
            }
            return dst;
        }
    }
    RgbImageU8 dst;
    dst.width = dst_w;
    dst.height = dst_h;
    dst.rgb.resize(static_cast<size_t>(dst_w) * dst_h * 3U);
    const float crop_w = cr.w;
    const float crop_h = cr.h;
    const float ox = cr.ox;
    const float oy = cr.oy;
    const float sx = dst_w > 1U ? std::max(0.0f, crop_w - 1.0f) / static_cast<float>(dst_w - 1U)
                                : 0.0f;
    const float sy = dst_h > 1U ? std::max(0.0f, crop_h - 1.0f) / static_cast<float>(dst_h - 1U)
                                : 0.0f;
    std::vector<uint32_t> x0_lut(dst_w);
    std::vector<uint32_t> x1_lut(dst_w);
    std::vector<float> tx_lut(dst_w);
    const uint32_t max_sx = src.width - 1U;
    for (uint32_t x = 0; x < dst_w; ++x) {
        const float fx = std::clamp(ox + static_cast<float>(x) * sx, 0.0f,
                                    static_cast<float>(max_sx));
        const uint32_t x0 = std::min(static_cast<uint32_t>(fx), max_sx);
        const uint32_t x1 = std::min(x0 + 1U, max_sx);
        x0_lut[x] = x0 * 3U;
        x1_lut[x] = x1 * 3U;
        tx_lut[x] = fx - static_cast<float>(x0);
    }
    const uint8_t* src_ptr = src.rgb.data();
    uint8_t* dst_ptr = dst.rgb.data();
    const size_t src_stride = static_cast<size_t>(src.width) * 3U;
    const size_t dst_stride = static_cast<size_t>(dst_w) * 3U;
    const uint32_t max_sy = src.height - 1U;
    auto runRows = [&](uint32_t y_begin, uint32_t y_end, uint32_t) {
        for (uint32_t y = y_begin; y < y_end; ++y) {
            const float fy = std::clamp(oy + static_cast<float>(y) * sy, 0.0f,
                                        static_cast<float>(max_sy));
            const uint32_t y0 = std::min(static_cast<uint32_t>(fy), max_sy);
            const uint32_t y1 = std::min(y0 + 1U, max_sy);
            const float ty = fy - static_cast<float>(y0);
            const float ity = 1.0f - ty;
            const uint8_t* r0 = src_ptr + static_cast<size_t>(y0) * src_stride;
            const uint8_t* r1 = src_ptr + static_cast<size_t>(y1) * src_stride;
            uint8_t* out = dst_ptr + static_cast<size_t>(y) * dst_stride;
            for (uint32_t x = 0; x < dst_w; ++x) {
                const uint32_t o0 = x0_lut[x];
                const uint32_t o1 = x1_lut[x];
                const float tx = tx_lut[x];
                const float itx = 1.0f - tx;
                uint8_t* px = out + static_cast<size_t>(x) * 3U;
                for (int c = 0; c < 3; ++c) {
                    const float top = static_cast<float>(r0[o0 + c]) * itx +
                                      static_cast<float>(r0[o1 + c]) * tx;
                    const float bot = static_cast<float>(r1[o0 + c]) * itx +
                                      static_cast<float>(r1[o1 + c]) * tx;
                    px[c] = static_cast<uint8_t>(std::clamp(top * ity + bot * ty, 0.0f, 255.0f));
                }
            }
        }
    };
    if (static_cast<size_t>(dst_w) * dst_h >= 65536U && dst_h >= 64U) {
        pool.parallelFor(0U, dst_h, 32U, runRows);
    } else {
        runRows(0U, dst_h, 0U);
    }
    return dst;
}

RgbImageF32 resizeLinearBilinear(const RgbImageF32& src, uint32_t dst_w, uint32_t dst_h,
                                 TileWorkerPool& pool,
                                 const std::array<float, 4>& norm_crop = {0.0f, 0.0f, 1.0f, 1.0f}) {
    if (!src.valid() || dst_w == 0 || dst_h == 0) {
        return src;
    }
    const AspectCropRect cr =
        computeAspectMatchedCrop(src.width, src.height, dst_w, dst_h, norm_crop);
    if (src.width == dst_w && src.height == dst_h && cr.ox <= 0.5f && cr.oy <= 0.5f &&
        cr.w >= static_cast<float>(src.width) - 0.5f &&
        cr.h >= static_cast<float>(src.height) - 0.5f) {
        return src;
    }
    if (std::fabs(cr.w - static_cast<float>(dst_w)) <= 0.5f &&
        std::fabs(cr.h - static_cast<float>(dst_h)) <= 0.5f) {
        const uint32_t ix = static_cast<uint32_t>(
            std::clamp<long>(std::lround(cr.ox), 0L,
                             static_cast<long>(src.width > dst_w ? src.width - dst_w : 0U)));
        const uint32_t iy = static_cast<uint32_t>(
            std::clamp<long>(std::lround(cr.oy), 0L,
                             static_cast<long>(src.height > dst_h ? src.height - dst_h : 0U)));
        if (ix + dst_w <= src.width && iy + dst_h <= src.height) {
            RgbImageF32 dst;
            dst.width = dst_w;
            dst.height = dst_h;
            dst.rgb.resize(static_cast<size_t>(dst_w) * dst_h * 3U);
            const size_t src_stride = static_cast<size_t>(src.width) * 3U;
            const size_t dst_stride = static_cast<size_t>(dst_w) * 3U;
            const float* src_ptr = src.rgb.data() + static_cast<size_t>(ix) * 3U;
            float* dst_ptr = dst.rgb.data();
            auto copyRows = [&](uint32_t y_begin, uint32_t y_end, uint32_t) {
                for (uint32_t y = y_begin; y < y_end; ++y) {
                    std::memcpy(dst_ptr + static_cast<size_t>(y) * dst_stride,
                                src_ptr + static_cast<size_t>(iy + y) * src_stride,
                                dst_stride * sizeof(float));
                }
            };
            if (static_cast<size_t>(dst_w) * dst_h >= 262144U && dst_h >= 64U) {
                pool.parallelFor(0U, dst_h, 64U, copyRows);
            } else {
                copyRows(0U, dst_h, 0U);
            }
            return dst;
        }
    }
    RgbImageF32 dst;
    dst.width = dst_w;
    dst.height = dst_h;
    dst.rgb.resize(static_cast<size_t>(dst_w) * dst_h * 3U);
    const float crop_w = cr.w;
    const float crop_h = cr.h;
    const float ox = cr.ox;
    const float oy = cr.oy;
    const float sx = dst_w > 1U ? std::max(0.0f, crop_w - 1.0f) / static_cast<float>(dst_w - 1U)
                                : 0.0f;
    const float sy = dst_h > 1U ? std::max(0.0f, crop_h - 1.0f) / static_cast<float>(dst_h - 1U)
                                : 0.0f;
    std::vector<uint32_t> x0_lut(dst_w);
    std::vector<uint32_t> x1_lut(dst_w);
    std::vector<float> tx_lut(dst_w);
    const uint32_t max_sx = src.width - 1U;
    for (uint32_t x = 0; x < dst_w; ++x) {
        const float fx = std::clamp(ox + static_cast<float>(x) * sx, 0.0f,
                                    static_cast<float>(max_sx));
        const uint32_t x0 = std::min(static_cast<uint32_t>(fx), max_sx);
        const uint32_t x1 = std::min(x0 + 1U, max_sx);
        x0_lut[x] = x0 * 3U;
        x1_lut[x] = x1 * 3U;
        tx_lut[x] = fx - static_cast<float>(x0);
    }
    const float* src_ptr = src.rgb.data();
    float* dst_ptr = dst.rgb.data();
    const size_t src_stride = static_cast<size_t>(src.width) * 3U;
    const size_t dst_stride = static_cast<size_t>(dst_w) * 3U;
    const uint32_t max_sy = src.height - 1U;
    auto runRows = [&](uint32_t y_begin, uint32_t y_end, uint32_t) {
        for (uint32_t y = y_begin; y < y_end; ++y) {
            const float fy = std::clamp(oy + static_cast<float>(y) * sy, 0.0f,
                                        static_cast<float>(max_sy));
            const uint32_t y0 = std::min(static_cast<uint32_t>(fy), max_sy);
            const uint32_t y1 = std::min(y0 + 1U, max_sy);
            const float ty = fy - static_cast<float>(y0);
            const float ity = 1.0f - ty;
            const float* r0 = src_ptr + static_cast<size_t>(y0) * src_stride;
            const float* r1 = src_ptr + static_cast<size_t>(y1) * src_stride;
            float* out = dst_ptr + static_cast<size_t>(y) * dst_stride;
            for (uint32_t x = 0; x < dst_w; ++x) {
                const uint32_t o0 = x0_lut[x];
                const uint32_t o1 = x1_lut[x];
                const float tx = tx_lut[x];
                const float itx = 1.0f - tx;
                float* px = out + static_cast<size_t>(x) * 3U;
                for (int c = 0; c < 3; ++c) {
                    const float top = r0[o0 + c] * itx + r0[o1 + c] * tx;
                    const float bot = r1[o0 + c] * itx + r1[o1 + c] * tx;
                    const float v = top * ity + bot * ty;
                    px[c] = std::isfinite(v) ? std::max(0.0f, v) : 0.0f;
                }
            }
        }
    };
    if (static_cast<size_t>(dst_w) * dst_h >= 65536U && dst_h >= 64U) {
        pool.parallelFor(0U, dst_h, 32U, runRows);
    } else {
        runRows(0U, dst_h, 0U);
    }
    return dst;
}

float estimateLumaP50Fast(const RgbImageU8& srgb) {
    if (!srgb.valid()) {
        return 100.0f;
    }
    const uint32_t w = srgb.width;
    const uint32_t h = srgb.height;
    const uint32_t step_x = std::max<uint32_t>(1U, w / 128U);
    const uint32_t step_y = std::max<uint32_t>(1U, h / 128U);
    std::array<uint32_t, 256> hist{};
    uint32_t total = 0U;
    const uint8_t* ptr = srgb.rgb.data();
    for (uint32_t y = 0; y < h; y += step_y) {
        const uint8_t* row = ptr + static_cast<size_t>(y) * w * 3U;
        for (uint32_t x = 0; x < w; x += step_x) {
            const uint8_t* px = row + static_cast<size_t>(x) * 3U;
            const uint32_t y8 = (54U * px[0] + 183U * px[1] + 19U * px[2] + 128U) >> 8U;
            hist[std::min<uint32_t>(y8, 255U)]++;
            total++;
        }
    }
    if (total == 0U) {
        return 100.0f;
    }
    const uint32_t target = (total + 1U) / 2U;
    uint32_t acc = 0U;
    for (size_t b = 0; b < 256U; ++b) {
        acc += hist[b];
        if (acc >= target) {
            return static_cast<float>(b) * (100.0f / 255.0f);
        }
    }
    return 100.0f;
}

RollingShutterMesh makeIdentityMesh(uint64_t sof_ns, uint32_t w, uint32_t h) {
    RollingShutterMesh mesh;
    mesh.frame_sof_ns = sof_ns;
    mesh.width = w;
    mesh.height = h;
    mesh.num_slices = 1;
    mesh.homographies = {Matrix3x3{}};
    return mesh;
}

uint16_t dioptersToVcmCode(float diopters, const SensorProfile& profile, float min_focus_distance) {
    const uint16_t inf_code = std::clamp(profile.vcm_gravity.infinity_code_horiz,
                                         profile.vcm_gravity.min_code,
                                         profile.vcm_gravity.max_code);
    const uint16_t macro_code = std::clamp(profile.vcm_gravity.macro_code_horiz, inf_code,
                                           profile.vcm_gravity.max_code);
    const float safe_d = std::isfinite(diopters) ? std::max(0.0f, diopters) : 0.0f;
    const float max_d = std::max(min_focus_distance, 1e-3f);
    const float frac = std::clamp(safe_d / max_d, 0.0f, 1.0f);
    const int32_t code = static_cast<int32_t>(std::lround(
        static_cast<float>(inf_code) + frac * static_cast<float>(macro_code - inf_code)));
    return static_cast<uint16_t>(std::clamp(code, static_cast<int32_t>(inf_code),
                                            static_cast<int32_t>(macro_code)));
}

float vcmCodeToDiopters(uint16_t vcm_code, const SensorProfile& profile, float min_focus_distance) {
    const uint16_t inf_code = std::clamp(profile.vcm_gravity.infinity_code_horiz,
                                         profile.vcm_gravity.min_code,
                                         profile.vcm_gravity.max_code);
    const uint16_t macro_code = std::clamp(profile.vcm_gravity.macro_code_horiz, inf_code,
                                           profile.vcm_gravity.max_code);
    const float max_d = std::max(min_focus_distance, 1e-3f);
    if (macro_code <= inf_code) {
        return 0.0f;
    }
    const float frac = std::clamp(
        static_cast<float>(static_cast<int32_t>(vcm_code) - static_cast<int32_t>(inf_code)) /
            static_cast<float>(macro_code - inf_code),
        0.0f, 1.0f);
    return frac * max_d;
}

bool hasValidTonemapCurves(const CaptureRequest& request) {
    return request.tonemap_curve_r.size() >= 4U && (request.tonemap_curve_r.size() & 1U) == 0U &&
           request.tonemap_curve_g.size() >= 4U && (request.tonemap_curve_g.size() & 1U) == 0U &&
           request.tonemap_curve_b.size() >= 4U && (request.tonemap_curve_b.size() & 1U) == 0U;
}

const std::vector<float>& defaultSrgbTonemapCurve() {
    static const std::vector<float> kCurve = []() {
        std::vector<float> c;
        c.reserve(34U);
        for (uint32_t i = 0; i <= 16U; ++i) {
            const float x = static_cast<float>(i) / 16.0f;
            const float y = (x <= 0.0031308f) ? (12.92f * x)
                                              : (1.055f * std::pow(x, 1.0f / 2.4f) - 0.055f);
            c.push_back(x);
            c.push_back(std::clamp(y, 0.0f, 1.0f));
        }
        return c;
    }();
    return kCurve;
}

Status encodeStillBlobOutput(const StreamConfig& sc, const RgbImageU8& processed_srgb,
                             const RgbImageF32& processed_linear, const SensorProfile& profile,
                             const CapturedFrame& frame, int32_t jpeg_orientation,
                             uint8_t jpeg_quality, const std::array<float, 4>& norm_crop,
                             TileWorkerPool& pool, OutputFrame* out_f,
                             bool populate_preview_rgb = true) {
    const bool identity_crop =
        std::fabs(norm_crop[0]) <= 1e-4f && std::fabs(norm_crop[1]) <= 1e-4f &&
        std::fabs(norm_crop[2] - 1.0f) <= 1e-4f && std::fabs(norm_crop[3] - 1.0f) <= 1e-4f;
    const bool exact_srgb =
        identity_crop && processed_srgb.width == sc.width && processed_srgb.height == sc.height;
    RgbImageU8 resized_srgb_storage;
    const RgbImageU8* srgb_src = nullptr;
    if (exact_srgb) {
        if (populate_preview_rgb) {
            out_f->preview_or_still = processed_srgb;
            srgb_src = &out_f->preview_or_still;
        } else {
            srgb_src = &processed_srgb;
        }
    } else if (populate_preview_rgb) {
        out_f->preview_or_still =
            resizeRgbBilinear(processed_srgb, sc.width, sc.height, pool, norm_crop);
        srgb_src = &out_f->preview_or_still;
    } else {
        resized_srgb_storage =
            resizeRgbBilinear(processed_srgb, sc.width, sc.height, pool, norm_crop);
        srgb_src = &resized_srgb_storage;
    }
    JpegEncodeOptions jopts;
    jopts.quality = std::clamp<uint8_t>(jpeg_quality, 1U, 100U);
    jopts.subsample_420 = true;
    jopts.include_exif = true;
    jopts.exif.make = "iKKO";
    jopts.exif.model = "MindOne";
    jopts.exif.software = "MindOne Open Camera";
    jopts.exif.date_time = formatExifDateTimeNow();
    jopts.exif.orientation = jpegDegreesToExifOrientation(jpeg_orientation);
    jopts.exif.iso = static_cast<uint32_t>(std::max(
        1L, std::lround(static_cast<double>(profile.iso_base) * frame.analog_gain)));
    jopts.exif.exposure_ns = frame.exposure_ns;
    jopts.exif.focal_length_mm = profile.focal_length_mm;
    jopts.exif.aperture_f = profile.aperture_f;
    jopts.exif.image_width = srgb_src->width;
    jopts.exif.image_height = srgb_src->height;
    if (sc.format == StreamFormat::Blob) {
        return encodeBaselineJpeg(*srgb_src, jopts, &out_f->jpeg_bytes);
    }
    const bool exact_linear =
        identity_crop && processed_linear.width == sc.width && processed_linear.height == sc.height;
    RgbImageF32 hdr_resized_storage;
    const RgbImageF32* hdr_src = &processed_linear;
    if (!exact_linear) {
        hdr_resized_storage =
            resizeLinearBilinear(processed_linear, sc.width, sc.height, pool, norm_crop);
        hdr_src = &hdr_resized_storage;
    }
    UltraHdrGainmapImage gainmap;
    Status gst = generateUltraHdrGainmap(*hdr_src, *srgb_src, 4U, &gainmap);
    if (!gst.ok()) {
        return gst;
    }
    return encodeUltraHdrJpeg(*srgb_src, gainmap, jopts, &out_f->jpeg_bytes);
}

Status executeStillIspCore(const DeferredStillTask& task, RgbImageF32* out_linear,
                           RgbImageU8* out_srgb, std::array<float, 4>* out_effective_norm_crop,
                           bool* out_used_vulkan, bool* out_used_ai_lut, bool* out_used_ai_pmrid,
                           bool* out_used_ai_sci, bool* out_used_ai_bokeh,
                           bool* out_used_wronski_mfsr, bool* out_used_hdr_burst,
                           uint32_t* out_hdr_frames_merged) {
    if (out_effective_norm_crop) {
        *out_effective_norm_crop = task.norm_crop;
    }
    auto isFlushed = [&]() -> bool {
        return task.flush_flag && task.flush_flag->load(std::memory_order_acquire);
    };
    if (!task.trigger_frame || !task.isp) {
        return Status::Error(ErrorCode::InvalidArgument, "invalid still task");
    }
    if (isFlushed()) {
        return Status::Error(ErrorCode::InvalidState, "capture request aborted by flush");
    }
    auto unpackMetadataOnlyCopy = [](const RawImage& src, RawImage* dst) -> Status {
        if (!dst) {
            return Status::Error(ErrorCode::InvalidArgument, "null RawImage output");
        }
        dst->width = src.width;
        dst->height = src.height;
        dst->sensor_full_width = src.sensor_full_width;
        dst->sensor_full_height = src.sensor_full_height;
        dst->sensor_crop_x = src.sensor_crop_x;
        dst->sensor_crop_y = src.sensor_crop_y;
        dst->bit_depth = src.bit_depth;
        dst->cfa = src.cfa;
        dst->is_quad_bayer = src.is_quad_bayer;
        dst->black_level = src.black_level;
        dst->white_level = src.white_level;
        dst->packed_stride_bytes = 0;
        dst->packed_is_mtk_raw10 = false;
        dst->packed_raw10.clear();
        dst->releaseBorrowed();
        RawImage::ScopedCpuReadSync cpu_sync(&src);
        return unpackMtkRaw10(src.packedData(), src.packedSize(), src.width,
                              src.height, src.packed_stride_bytes, &dst->pixels);
    };

    const CapturedFrame& frame = *task.trigger_frame;
    RawImage trigger_unpacked;
    const RawImage& trigger_raw = frame.raw;
    auto ensureTriggerUnpacked = [&]() -> Status {
        if (trigger_raw.hasUnpackedRaw16()) {
            return Status::Ok();
        }
        if (trigger_unpacked.hasUnpackedRaw16()) {
            return Status::Ok();
        }
        if (!trigger_raw.hasPackedMtkRaw10()) {
            return Status::Error(ErrorCode::InvalidArgument, "invalid trigger RawImage");
        }
        return unpackMetadataOnlyCopy(trigger_raw, &trigger_unpacked);
    };
    LinearIspConfig isp_cfg = task.isp_cfg;

    if (isFlushed()) {
        return Status::Error(ErrorCode::InvalidState, "capture request aborted by flush");
    }
    if (!isp_cfg.use_custom_tonemap_curve && !isp_cfg.use_custom_ccm && task.ai_engine &&
        task.ai_engine->config().enable_ia3dlut && task.ai_engine->stats().ia3dlut_loaded) {
        RgbImageU8 thumb_256;
        AiPhotoEngine::buildFastThumbnail256FromRaw(trigger_raw, task.profile, isp_cfg, &thumb_256);
        Lut3D adaptive_lut;
        const Lut3D* base_lut_ptr =
            (isp_cfg.enable_lut && isp_cfg.lut.valid()) ? &isp_cfg.lut : nullptr;
        if (task.ai_engine
                ->predictAdaptiveLut(thumb_256, base_lut_ptr,
                                     task.ai_engine->config().ia3dlut_blend, &adaptive_lut)
                .ok() &&
            adaptive_lut.valid()) {
            isp_cfg.lut = std::move(adaptive_lut);
            isp_cfg.enable_lut = true;
            if (out_used_ai_lut) {
                *out_used_ai_lut = true;
            }
        }
    }

    bool ran_hdr_burst = false;
    if (task.want_hdr_burst && task.burst_holders.size() >= 2U) {
        std::vector<const RawImage*> burst;
        burst.reserve(task.burst_holders.size());
        std::vector<float> filtered_scales;
        filtered_scales.reserve(task.burst_holders.size());
        int32_t filtered_ref_index = -1;
        for (size_t bi = 0; bi < task.burst_holders.size(); ++bi) {
            const auto& cf = task.burst_holders[bi];
            if (isFlushed()) {
                return Status::Error(ErrorCode::InvalidState, "capture request aborted by flush");
            }
            if (!cf) {
                continue;
            }
            if (task.ref_frame_index >= 0 &&
                static_cast<size_t>(task.ref_frame_index) == bi) {
                filtered_ref_index = static_cast<int32_t>(burst.size());
            }
            const float sc = (bi < task.burst_scales.size()) ? task.burst_scales[bi] : 1.0f;
            burst.push_back(&cf->raw);
            filtered_scales.push_back(sc);
        }

        auto buildUnpackedBurst = [&](std::vector<RawImage>* storage,
                                      std::vector<const RawImage*>* out_ptrs) -> Status {
            storage->clear();
            storage->reserve(burst.size());
            out_ptrs->clear();
            out_ptrs->reserve(burst.size());
            for (const RawImage* rp : burst) {
                if (isFlushed()) {
                    return Status::Error(ErrorCode::InvalidState,
                                         "capture request aborted by flush");
                }
                if (!rp || !rp->valid()) {
                    return Status::Error(ErrorCode::InvalidArgument, "invalid burst frame");
                }
                if (!rp->hasUnpackedRaw16() && rp->hasPackedMtkRaw10()) {
                    storage->emplace_back();
                    Status ust = unpackMetadataOnlyCopy(*rp, &storage->back());
                    if (!ust.ok()) {
                        return ust;
                    }
                    out_ptrs->push_back(&storage->back());
                } else {
                    out_ptrs->push_back(rp);
                }
            }
            return Status::Ok();
        };

        const bool try_wronski_mfsr =
            task.is_still_photo && (task.eff_zoom >= 1.8f) && !task.night_scene &&
            !trigger_raw.is_quad_bayer && !isp_cfg.use_custom_ccm &&
            !isp_cfg.use_custom_tonemap_curve && (task.eff_nr_mode != 0U) &&
            (burst.size() >= 3U);
        if (try_wronski_mfsr) {
            BayerRoiCropResult roi_crop{};
            if (computeEvenBayerRoi(trigger_raw.width, trigger_raw.height, task.norm_crop, 16U,
                                    &roi_crop)
                    .ok() &&
                roi_crop.roi.width >= 16U && roi_crop.roi.height >= 16U &&
                static_cast<uint64_t>(roi_crop.roi.width) * roi_crop.roi.height <=
                    2600ULL * 2000ULL) {
                std::vector<RawImage> cropped_burst;
                cropped_burst.reserve(burst.size());
                bool crop_ok = true;
                for (const RawImage* bptr : burst) {
                    if (isFlushed()) {
                        return Status::Error(ErrorCode::InvalidState,
                                             "capture request aborted by flush");
                    }
                    cropped_burst.emplace_back();
                    if (!bptr ||
                        !cropBayerRawRoi(*bptr, roi_crop.roi, &cropped_burst.back()).ok()) {
                        crop_ok = false;
                        break;
                    }
                }
                if (crop_ok && cropped_burst.size() >= 3U) {
                    WronskiMfsrConfig mcfg;
                    mcfg.scale = 2.0f;
                    mcfg.ref_frame_index = filtered_ref_index;
                    mcfg.frame_ev_scales = filtered_scales;
                    LinearIspConfig mfsr_isp_cfg = isp_cfg;
                    mfsr_isp_cfg.analog_gain = std::max(
                        1.0f,
                        frame.analog_gain / std::sqrt(static_cast<float>(cropped_burst.size())));
                    Status mst = developWronskiMfsrBurst(
                        cropped_burst, task.profile, mfsr_isp_cfg, mcfg,
                        task.need_linear ? out_linear : nullptr, out_srgb, nullptr,
                        task.flush_flag.get());
                    if (isFlushed()) {
                        return Status::Error(ErrorCode::InvalidState,
                                             "capture request aborted by flush");
                    }
                    if (mst.ok() && out_srgb && out_srgb->valid()) {
                        if (out_effective_norm_crop) {
                            *out_effective_norm_crop = roi_crop.remapped_norm_crop;
                        }
                        if (out_used_wronski_mfsr) {
                            *out_used_wronski_mfsr = true;
                        }
                        if (out_used_hdr_burst) {
                            *out_used_hdr_burst = true;
                        }
                        if (out_hdr_frames_merged) {
                            *out_hdr_frames_merged = static_cast<uint32_t>(cropped_burst.size());
                        }
                        ran_hdr_burst = true;
                    }
                }
            }
        }

        if (!ran_hdr_burst && burst.size() >= 2U) {
            BurstAlignConfig bcfg;
            bcfg.analog_gain = frame.analog_gain;
            bcfg.enable_spatial_wiener = (task.eff_nr_mode > 0U) && !task.want_pmrid;
            bcfg.ref_frame_index = filtered_ref_index;
            bcfg.frame_ev_scales = filtered_scales;
            BurstMergeResult mres;
            Status hst;
            if (isFlushed()) {
                return Status::Error(ErrorCode::InvalidState, "capture request aborted by flush");
            }
            if (task.want_pmrid) {
                if (task.vk_isp) {
                    bool used_gpu = false;
                    hst = task.vk_isp->mergeHdrPlusBurstRaw(burst, task.profile, bcfg, &mres,
                                                            &used_gpu, task.flush_flag.get());
                    if (out_used_vulkan && used_gpu) {
                        *out_used_vulkan = true;
                    }
                } else {
                    std::vector<RawImage> cpu_storage;
                    std::vector<const RawImage*> cpu_burst;
                    hst = buildUnpackedBurst(&cpu_storage, &cpu_burst);
                    if (hst.ok()) {
                        hst = mergeHdrPlusBurst(cpu_burst, task.profile, bcfg, &mres);
                    }
                }
                if (hst.ok() && isFlushed()) {
                    return Status::Error(ErrorCode::InvalidState,
                                         "capture request aborted by flush");
                }
                if (hst.ok()) {
                    const float eff_iso = std::max(
                        50.0f, (frame.analog_gain * 100.0f) /
                                   std::sqrt(static_cast<float>(burst.size())));
                    if (task.ai_engine &&
                        task.ai_engine->denoiseBayerPmrid(&mres.merged_raw, task.profile, eff_iso)
                            .ok()) {
                        if (out_used_ai_pmrid) {
                            *out_used_ai_pmrid = true;
                        }
                    }
                    if (isFlushed()) {
                        return Status::Error(ErrorCode::InvalidState,
                                             "capture request aborted by flush");
                    }
                    LinearIspConfig post_cfg = isp_cfg;
                    post_cfg.analog_gain = std::max(
                        1.0f, frame.analog_gain /
                                  (std::sqrt(static_cast<float>(burst.size())) * 2.0f));
                    if (task.vk_isp && task.isp.get() == task.vk_isp.get()) {
                        hst = task.vk_isp->processWithAbort(
                            mres.merged_raw, task.profile, post_cfg,
                            task.need_linear ? out_linear : nullptr, out_srgb,
                            task.flush_flag.get());
                    } else {
                        hst = task.isp->process(mres.merged_raw, task.profile, post_cfg,
                                                task.need_linear ? out_linear : nullptr, out_srgb);
                    }
                    if (out_used_vulkan && task.vk_isp &&
                        task.vk_isp->lastTimings().used_gpu_device) {
                        *out_used_vulkan = true;
                    }
                }
            } else if (task.vk_isp) {
                hst = task.vk_isp->processHdrPlusBurst(
                    burst, task.profile, bcfg, isp_cfg, task.need_linear ? out_linear : nullptr,
                    out_srgb, nullptr, task.flush_flag.get());
                if (out_used_vulkan && task.vk_isp->lastTimings().used_gpu_device) {
                    *out_used_vulkan = true;
                }
            } else {
                std::vector<RawImage> cpu_storage;
                std::vector<const RawImage*> cpu_burst;
                hst = buildUnpackedBurst(&cpu_storage, &cpu_burst);
                if (hst.ok()) {
                    hst = mergeHdrPlusBurst(cpu_burst, task.profile, bcfg, &mres);
                }
                if (hst.ok() && isFlushed()) {
                    return Status::Error(ErrorCode::InvalidState,
                                         "capture request aborted by flush");
                }
                if (hst.ok()) {
                    LinearIspConfig post_cfg = isp_cfg;
                    post_cfg.analog_gain = std::max(
                        1.0f, frame.analog_gain / std::sqrt(static_cast<float>(burst.size())));
                    hst = task.isp->process(mres.merged_raw, task.profile, post_cfg,
                                            task.need_linear ? out_linear : nullptr, out_srgb);
                }
            }
            if (!hst.ok()) {
                return hst;
            }
            if (out_used_hdr_burst) {
                *out_used_hdr_burst = true;
            }
            if (out_hdr_frames_merged) {
                *out_hdr_frames_merged = static_cast<uint32_t>(burst.size());
            }
            ran_hdr_burst = true;
        }
    }

    if (!ran_hdr_burst) {
        const RawImage* isp_raw = &trigger_raw;
        RawImage work_raw;
        LinearIspConfig single_cfg = isp_cfg;
        if (task.want_pmrid && task.ai_engine) {
            Status ust = ensureTriggerUnpacked();
            if (!ust.ok()) {
                return ust;
            }
            work_raw = trigger_raw.hasUnpackedRaw16() ? trigger_raw : trigger_unpacked;
            if (task.ai_engine
                    ->denoiseBayerPmrid(&work_raw, task.profile, frame.analog_gain * 100.0f)
                    .ok()) {
                if (out_used_ai_pmrid) {
                    *out_used_ai_pmrid = true;
                }
                single_cfg.analog_gain = std::max(1.0f, frame.analog_gain * 0.45f);
                isp_raw = &work_raw;
            }
        }
        if (isFlushed()) {
            return Status::Error(ErrorCode::InvalidState, "capture request aborted by flush");
        }
        Status ist;
        if (task.vk_isp && task.isp.get() == task.vk_isp.get()) {
            ist = task.vk_isp->processWithAbort(*isp_raw, task.profile, single_cfg,
                                                task.need_linear ? out_linear : nullptr, out_srgb,
                                                task.flush_flag.get());
        } else {
            if (!isp_raw->hasUnpackedRaw16()) {
                Status ust = ensureTriggerUnpacked();
                if (!ust.ok()) {
                    return ust;
                }
                isp_raw = &trigger_unpacked;
            }
            ist = task.isp->process(*isp_raw, task.profile, single_cfg,
                                    task.need_linear ? out_linear : nullptr, out_srgb);
        }
        if (!ist.ok()) {
            return ist;
        }
        if (out_used_vulkan && task.vk_isp && task.vk_isp->lastTimings().used_gpu_device) {
            *out_used_vulkan = true;
        }
    }

    if (isFlushed()) {
        return Status::Error(ErrorCode::InvalidState, "capture request aborted by flush");
    }
    if (!isp_cfg.use_custom_tonemap_curve && !isp_cfg.use_custom_ccm && out_srgb &&
        out_srgb->valid() && task.ai_engine) {
        if (task.ai_engine->config().enable_sci_night &&
            (task.night_scene || frame.analog_gain >= 12.0f)) {
            const float sci_p50_thresh = task.night_scene ? 90.0f : 42.0f;
            if (estimateLumaP50Fast(*out_srgb) < sci_p50_thresh) {
                if (task.ai_engine->enhanceLowLightSci(out_srgb).ok() && out_used_ai_sci) {
                    *out_used_ai_sci = true;
                }
            }
        }
        if (task.portrait_scene && task.is_still_photo && task.ai_engine &&
            task.ai_engine->config().enable_selfie_mask &&
            task.ai_engine->stats().selfie_loaded) {
            if (isFlushed()) {
                return Status::Error(ErrorCode::InvalidState, "capture request aborted by flush");
            }
            std::vector<float> mask_256;
            if (task.ai_engine->segmentSelfieMask(*out_srgb, &mask_256).ok()) {
                if (isFlushed()) {
                    return Status::Error(ErrorCode::InvalidState,
                                         "capture request aborted by flush");
                }
                const bool applied_bokeh =
                    task.vk_isp
                        ? task.vk_isp->applyPortraitBokeh(out_srgb, mask_256, 1.0f, nullptr,
                                                          task.flush_flag.get())
                        : applyPortraitBokeh(out_srgb, mask_256, 1.0f, nullptr,
                                             task.flush_flag.get());
                if (isFlushed()) {
                    return Status::Error(ErrorCode::InvalidState,
                                         "capture request aborted by flush");
                }
                if (applied_bokeh && out_used_ai_bokeh) {
                    *out_used_ai_bokeh = true;
                }
            }
        }
    }
    return Status::Ok();
}

}

ZslRingBuffer::ZslRingBuffer(size_t capacity) : capacity_(std::max<size_t>(capacity, 1)) {}

void ZslRingBuffer::push(CapturedFrame frame) {
    push(std::make_shared<CapturedFrame>(std::move(frame)));
}

void ZslRingBuffer::push(std::shared_ptr<const CapturedFrame> frame) {
    if (!frame) {
        return;
    }
    if (ring_.size() >= capacity_) {
        ring_.pop_front();
    }
    ring_.push_back(std::move(frame));
}

const CapturedFrame* ZslRingBuffer::latest() const {
    return ring_.empty() ? nullptr : ring_.back().get();
}

std::shared_ptr<const CapturedFrame> ZslRingBuffer::latestShared() const {
    return ring_.empty() ? nullptr : ring_.back();
}

std::vector<CapturedFrame> ZslRingBuffer::snapshotBurst(size_t max_frames) const {
    std::vector<CapturedFrame> out;
    if (ring_.empty() || max_frames == 0) {
        return out;
    }
    size_t count = std::min(max_frames, ring_.size());
    out.reserve(count);
    for (size_t i = ring_.size() - count; i < ring_.size(); ++i) {
        out.push_back(*ring_[i]);
    }
    return out;
}

std::vector<std::shared_ptr<const CapturedFrame>> ZslRingBuffer::snapshotBurstShared(
    size_t max_frames) const {
    std::vector<std::shared_ptr<const CapturedFrame>> out;
    if (ring_.empty() || max_frames == 0) {
        return out;
    }
    size_t count = std::min(max_frames, ring_.size());
    out.reserve(count);
    for (size_t i = ring_.size() - count; i < ring_.size(); ++i) {
        out.push_back(ring_[i]);
    }
    return out;
}

std::vector<uint64_t> ZslRingBuffer::borrowedDmabufKeys(bool exclude_oldest_if_full) const {
    std::vector<uint64_t> keys;
    keys.reserve(ring_.size());
    const size_t start = (exclude_oldest_if_full && ring_.size() >= capacity_) ? 1U : 0U;
    for (size_t i = start; i < ring_.size(); ++i) {
        const auto& f = ring_[i];
        if (f && f->raw.hasBorrowedDmabuf() && f->raw.borrowed_dmabuf_key != 0ULL) {
            keys.push_back(f->raw.borrowed_dmabuf_key);
        }
    }
    return keys;
}

void ZslRingBuffer::clear() {
    ring_.clear();
}

bool FlipSensorArbiter::acquire(const std::string& camera_id) {
    std::lock_guard<std::mutex> lock(mu_);
    if (absent_.count(camera_id) != 0U || !owner_.empty()) {
        return false;
    }
    owner_ = camera_id;
    return true;
}

void FlipSensorArbiter::release(const std::string& camera_id) {
    std::lock_guard<std::mutex> lock(mu_);
    if (owner_ == camera_id) {
        owner_.clear();
    }
}

void FlipSensorArbiter::forceRelease(const std::string& camera_id) {
    std::lock_guard<std::mutex> lock(mu_);
    if (owner_ == camera_id) {
        owner_.clear();
    }
}

void FlipSensorArbiter::setAbsentCameras(const std::set<std::string>& absent) {
    std::lock_guard<std::mutex> lock(mu_);
    absent_ = absent;
}

bool FlipSensorArbiter::isCameraPresent(const std::string& camera_id) const {
    std::lock_guard<std::mutex> lock(mu_);
    return absent_.count(camera_id) == 0U;
}

std::string FlipSensorArbiter::activeOwner() const {
    std::lock_guard<std::mutex> lock(mu_);
    return owner_;
}

CameraSessionCore::CameraSessionCore(SensorProfile profile, LogicalCameraInfo logical,
                                     std::shared_ptr<ICaptureBackend> backend,
                                     std::shared_ptr<IIspPipeline> isp,
                                     std::shared_ptr<IVideoEncoderBridge> video_bridge,
                                     size_t zsl_capacity)
    : profile_(std::move(profile)),
      logical_(std::move(logical)),
      characteristics_(StaticMetadataBuilder::build(profile_, logical_)),
      backend_(std::move(backend)),
      isp_(isp ? std::move(isp) : std::make_shared<gpu::VulkanIspPipeline>()),
      vk_isp_(std::dynamic_pointer_cast<gpu::VulkanIspPipeline>(isp_)),
      video_bridge_(std::move(video_bridge)),
      three_a_(profile_),
      zsl_(zsl_capacity),
      flipped_front_(logical_.facing_front) {}

CameraSessionCore::~CameraSessionCore() {
    close();
}

Status CameraSessionCore::open() {
    std::lock_guard<std::mutex> lock(mu_);
    if (state_ != SessionState::Closed) {
        return Status::Error(ErrorCode::InvalidState, "session already open");
    }
    if (!backend_) {
        return Status::Error(ErrorCode::HardwareError, "capture backend is null");
    }
    if (vk_isp_) {
        (void)vk_isp_->initialize();
    }
    Status st = backend_->open(profile_);
    if (!st.ok()) {
        return st;
    }
    if (!eeprom_loaded_) {
        std::vector<uint8_t> ee_blob;
        Status ee_st = Status::Error(ErrorCode::NotFound, "no EEPROM backend");
        if (auto legacy = std::dynamic_pointer_cast<MtkIsp6sLegacyBackend>(backend_)) {
            ee_st = legacy->readEeprom(0U, 8192U, &ee_blob);
        } else if (auto v4l2_ee = std::dynamic_pointer_cast<V4l2CaptureBackend>(backend_)) {
            ee_st = v4l2_ee->readEeprom(0U, 8192U, &ee_blob);
        }
        if (ee_st.ok() && !ee_blob.empty()) {
            Imx766EepromData ee{};
            if (parseImx766Eeprom(ee_blob, &ee).ok()) {
                applyImx766EepromToProfile(ee, &profile_, true);
                if (auto v4l2_ee = std::dynamic_pointer_cast<V4l2CaptureBackend>(backend_)) {
                    v4l2_ee->updateProfile(profile_);
                }
                eeprom_loaded_ = true;
            }
        }
    }
    if (!default_look_loaded_) {
        if (::access("/vendor/etc/camera/mindone/looks", R_OK) == 0) {
            LookPreset loaded_look;
            if (loadLookPresetFromDirectory("/vendor/etc/camera/mindone/looks", "", &loaded_look)
                    .ok()) {
                default_look_ = std::move(loaded_look);
                has_default_look_ = true;
            }
        }
        default_look_loaded_ = true;
    }
    if (auto v4l2 = std::dynamic_pointer_cast<V4l2CaptureBackend>(backend_)) {
        const bool hw_flip_180 =
            flipped_front_ && (logical_.orientation_deg == profile_.flip_hinge.rear_orientation);
        (void)v4l2->setFlipOrientation(hw_flip_180, hw_flip_180);
    }
    if (auto ois_ctrl = std::dynamic_pointer_cast<OisController>(ois_)) {
        ois_ctrl->invalidateModeCache();
    }
    three_a_.reset(profile_);
    if (warm_seed_.valid) {
        three_a_.seedWarmState(warm_seed_);
        last_applied_exp_ns_ =
            std::clamp<uint64_t>(warm_seed_.exposure_ns, 50000ULL, 2000000000ULL);
        last_applied_gain_ = std::isfinite(warm_seed_.analog_gain)
                                 ? std::clamp(warm_seed_.analog_gain, profile_.min_analog_gain,
                                              profile_.max_analog_gain_binned)
                                 : profile_.min_analog_gain;
        last_wb_gains_ = warm_seed_.wb_gains;
        last_estimated_cct_ = warm_seed_.estimated_cct;
        if (warm_seed_.active_antiflicker_hz == 50U || warm_seed_.active_antiflicker_hz == 60U) {
            last_active_antiflicker_hz_ = warm_seed_.active_antiflicker_hz;
        }
        has_3a_state_ = false;
        pending_warm_exposure_apply_ = true;
    } else {
        has_3a_state_ = false;
        pending_warm_exposure_apply_ = false;
        last_active_antiflicker_hz_ = 50U;
    }
    last_ae_state_ = AeState::Inactive;
    last_af_state_ = AfState::Inactive;
    pdaf_skip_ctr_ = 0U;
    last_pdaf_res_ = {};
    gpu_3a_dispatch_ctr_ = 0U;
    flicker_frame_ctr_ = 0U;
    smooth_video_backlit_k_ = 0.0f;
    smooth_ae_gain_ = 0.0f;
    zsl_.clear();
    cached_video_stats_ = {};
    gpu_prev_stats_ = {};
    gpu_prev_exp_ns_ = 10000000ULL;
    gpu_prev_gain_ = 1.0f;
    gpu_prev_stats_valid_ = false;
    gpu_prev_stats_has_sharpness_ = false;
    last_3a_converged_ = false;
    video_stats_skip_ctr_ = 0U;
    c5_has_cached_ = false;
    c5_dispatched_once_ = false;
    c5_last_seq_ = 0;
    c5_last_dispatch_seq_ = 0;
    c5_smooth_init_ = false;
    {
        std::lock_guard<std::mutex> clk(c5_worker_mu_);
        c5_result_ready_ = false;
    }
    torch_active_ = false;
    flush_flag_->store(false, std::memory_order_release);
    state_ = SessionState::Opened;
    return Status::Ok();
}

const SensorMode* CameraSessionCore::selectModeForStreams(const std::vector<StreamConfig>& streams,
                                                          bool max_res) const {
    if (max_res) {
        for (const auto& m : profile_.modes) {
            if (m.is_quad_bayer && m.width == profile_.full_width) {
                return &m;
            }
        }
    }
    bool video_16_9 = false;
    uint32_t requested_max_fps = 0U;
    uint32_t max_video_w = 0U;
    uint32_t max_video_h = 0U;
    bool has_large_non_video = false;
    bool want_video_eis = false;
    for (const auto& s : streams) {
        if (s.target_max_fps > requested_max_fps) {
            requested_max_fps = s.target_max_fps;
        }
        if (s.video_stabilization) {
            want_video_eis = true;
        }
        if (s.use_case == StreamUseCase::VideoRecord) {
            max_video_w = std::max(max_video_w, s.width);
            max_video_h = std::max(max_video_h, s.height);
            const uint32_t big = std::max(s.width, s.height);
            const uint32_t small = std::max(1U, std::min(s.width, s.height));
            if (static_cast<uint64_t>(big) * 100ULL >= static_cast<uint64_t>(small) * 155ULL) {
                video_16_9 = true;
            }
        } else if (s.format == StreamFormat::Raw16 || s.width > 2048U || s.height > 1152U) {
            has_large_non_video = true;
        }
    }
    if (requested_max_fps > 60U) {
        if (const SensorMode* m = profile_.findMode(3)) return m;
    }
    if (requested_max_fps > 30U) {
        if (const SensorMode* m = profile_.findMode(2)) return m;
    }
    if (video_16_9) {
        const bool prefer_oversampled_1080p =
            (want_video_eis || (requested_max_fps > 0U && requested_max_fps <= 30U)) &&
            requested_max_fps <= 30U && max_video_w <= 2048U && max_video_h <= 1152U;
        if (!prefer_oversampled_1080p && max_video_w <= 2048U && max_video_h <= 1152U &&
            !has_large_non_video) {
            if (const SensorMode* m = profile_.findMode(2)) return m;
        }
        if (const SensorMode* m = profile_.findMode(1)) return m;
    }
    return profile_.modes.empty() ? nullptr : &profile_.modes[0];
}

Status CameraSessionCore::configureStreams(const std::vector<StreamConfig>& streams) {
    std::lock_guard<std::mutex> lock(mu_);
    if (state_ == SessionState::Closed) {
        return Status::Error(ErrorCode::InvalidState, "session is closed");
    }
    if (streams.empty()) {
        return Status::Error(ErrorCode::InvalidArgument, "stream list is empty");
    }

    bool has_max_res_stream = false;
    bool has_default_stream = false;
    bool next_has_video = false;
    uint32_t video_w = 0;
    uint32_t video_h = 0;
    bool video_hlg10 = false;
    uint32_t eis_w = 1920;
    uint32_t eis_h = 1080;

    const uint32_t max_stream_w = std::max<uint32_t>(
        std::max(characteristics_.active_array_width, characteristics_.max_res_active_array_width),
        8192U);
    const uint32_t max_stream_h = std::max<uint32_t>(
        std::max(characteristics_.active_array_height, characteristics_.max_res_active_array_height),
        6144U);

    std::unordered_map<int32_t, StreamConfig> next_streams;
    for (const auto& s : streams) {
        if (s.stream_id < 0 || s.width == 0 || s.height == 0 ||
            s.width > max_stream_w || s.height > max_stream_h) {
            return Status::Error(ErrorCode::InvalidArgument, "invalid stream dimensions or id");
        }
        if (s.format == StreamFormat::Ycbcr420888 ||
            s.format == StreamFormat::ImplementationDefined) {
            if (s.width < 2U || s.height < 2U || (s.width & 1U) != 0U || (s.height & 1U) != 0U) {
                return Status::Error(ErrorCode::InvalidArgument,
                                     "YUV stream dimensions must be even and >= 2");
            }
        }
        if (s.max_resolution && !characteristics_.supports_ultra_high_res) {
            return Status::Error(ErrorCode::UnsupportedFormat, "max_resolution unsupported");
        }
        if (s.dynamic_range_hlg10 && !characteristics_.supports_hlg10) {
            return Status::Error(ErrorCode::UnsupportedFormat, "hlg10 unsupported");
        }
        if (s.max_resolution) {
            has_max_res_stream = true;
        } else {
            has_default_stream = true;
        }
        const bool is_video_uc =
            (s.use_case == StreamUseCase::VideoRecord ||
             s.use_case == StreamUseCase::PreviewVideoStill ||
             s.use_case == StreamUseCase::VideoCall);
        if (is_video_uc) {
            next_has_video = true;
            video_w = s.width;
            video_h = s.height;
            video_hlg10 = s.dynamic_range_hlg10;
            eis_w = s.width;
            eis_h = s.height;
        } else if (!next_has_video && (s.format == StreamFormat::Ycbcr420888 ||
                                       s.format == StreamFormat::ImplementationDefined)) {
            eis_w = s.width;
            eis_h = s.height;
        }
        if (!next_streams.emplace(s.stream_id, s).second) {
            return Status::Error(ErrorCode::InvalidArgument, "duplicate stream_id");
        }
    }

    const bool initial_max_res = has_max_res_stream && !has_default_stream;
    const SensorMode* chosen = selectModeForStreams(streams, initial_max_res);
    if (!chosen) {
        return Status::Error(ErrorCode::HardwareError, "no matching sensor mode available");
    }

    zsl_.clear();
    waitForDeferredBorrowedRelease();
    if (vk_isp_) {
        vk_isp_->clearImportedDmabufs();
        vk_isp_->releaseStillBuffers();
    }

    if (state_ == SessionState::Streaming) {
        stopImuPollingLocked();
        stopOisPollingLocked();
        Status stop_st = backend_->stopStreaming();
        state_ = SessionState::Opened;
        if (!stop_st.ok()) {
            return stop_st;
        }
    } else if (state_ == SessionState::Configured) {
        stopImuPollingLocked();
        stopOisPollingLocked();
        state_ = SessionState::Opened;
    }

    if (auto v4l2 = std::dynamic_pointer_cast<V4l2CaptureBackend>(backend_)) {
        const bool hw_flip_180 =
            flipped_front_ && (logical_.orientation_deg == profile_.flip_hinge.rear_orientation);
        (void)v4l2->setFlipOrientation(hw_flip_180, hw_flip_180);
    }

    if (auto v4l2 = std::dynamic_pointer_cast<V4l2CaptureBackend>(backend_)) {
        bool has_still_stream = false;
        for (const auto& s : streams) {
            if (s.format == StreamFormat::Blob || s.format == StreamFormat::JpegR ||
                s.format == StreamFormat::Raw16) {
                has_still_stream = true;
                break;
            }
        }
        const bool pure_video_gpu =
            next_has_video && vk_isp_ && !vk_isp_->deviceInfo().using_cpu_fallback;
        v4l2->setVideoOnlyBuffers(next_has_video && !has_still_stream);
        v4l2->setSkipCpuCacheInvalidate(pure_video_gpu);
    }

    Status st = backend_->configureMode(*chosen);
    if (!st.ok()) {
        return st;
    }
    if (vk_isp_) {
        if (auto v4l2 = std::dynamic_pointer_cast<V4l2CaptureBackend>(backend_)) {
            const auto exported = v4l2->exportedVideoDmabufs();
            if (!exported.empty()) {
                std::vector<gpu::PreimportDmabufSpec> specs;
                specs.reserve(exported.size());
                for (const auto& e : exported) {
                    specs.push_back({e.key, e.dmabuf_fd, static_cast<uint64_t>(e.buf_size),
                                     static_cast<uint64_t>(e.req_bytes)});
                }
                (void)vk_isp_->preimportDmabufs(specs);
            }
        }
    }
    default_mode_ = *chosen;
    if (pending_warm_exposure_apply_ && warm_seed_.valid) {
        if (auto sensor = std::dynamic_pointer_cast<ISensorDriver>(backend_)) {
            const uint64_t def_min_dur =
                chosen->max_fps > 0.0f
                    ? static_cast<uint64_t>(1e9 / static_cast<double>(chosen->max_fps))
                    : 33333333ULL;
            (void)sensor->applyExposure(last_applied_exp_ns_, last_applied_gain_,
                                        std::max(def_min_dur, last_applied_exp_ns_));
        }
        pending_warm_exposure_apply_ = false;
    }

    if (next_has_video && video_bridge_) {
        uint32_t fps = static_cast<uint32_t>(std::min(chosen->max_fps, 120.0f));
        Status vst = video_bridge_->configure(video_w, video_h, fps, video_hlg10);
        if (!vst.ok()) {
            return vst;
        }
    }

    stopImuPollingLocked();
    stopOisPollingLocked();

    VideoEisConfig ecfg;
    ecfg.frame_width = eis_w;
    ecfg.frame_height = eis_h;
    ecfg.focal_length_px =
        static_cast<float>(eis_w) * (profile_.focal_length_mm /
                                     std::max(characteristics_.physical_width_mm, 1.0f));
    ecfg.readout_time_ns = chosen->readout_time_ns > 0ULL ? chosen->readout_time_ns : 11500000ULL;
    ecfg.crop_margin = (chosen->max_fps > 30.0f) ? 0.07f : 0.12f;
    ecfg.flipped_front = flipped_front_;
    ecfg.enable_ois_fusion = (ois_ != nullptr);
    {
        std::lock_guard<std::mutex> elock(eis_mu_);
        eis_.reset(ecfg);
    }
    has_external_imu_.store(false, std::memory_order_release);
    eis_active_ = false;

    has_video_stream_ = next_has_video;
    active_mode_ = *chosen;
    streams_ = std::move(next_streams);
    zsl_.clear();
    cached_video_stats_ = {};
    gpu_prev_stats_ = {};
    gpu_prev_exp_ns_ = 10000000ULL;
    gpu_prev_gain_ = 1.0f;
    gpu_prev_stats_valid_ = false;
    gpu_prev_stats_has_sharpness_ = false;
    last_3a_converged_ = false;
    last_af_state_ = AfState::Inactive;
    pdaf_skip_ctr_ = 0U;
    last_pdaf_res_ = {};
    gpu_3a_dispatch_ctr_ = 0U;
    flicker_frame_ctr_ = 0U;
    smooth_video_backlit_k_ = 0.0f;
    smooth_ae_gain_ = 0.0f;
    video_stats_skip_ctr_ = 0U;
    c5_dispatched_once_ = false;
    c5_last_dispatch_seq_ = 0ULL;
    c5_last_seq_ = 0ULL;
    {
        std::lock_guard<std::mutex> clk(c5_worker_mu_);
        c5_result_ready_ = false;
    }
    if (frame_pool_) {
        frame_pool_->clear();
    }
    frame_pool_ = std::make_shared<FramePoolState>();
    flush_flag_->store(false, std::memory_order_release);
    state_ = SessionState::Configured;
    return Status::Ok();
}

void CameraSessionCore::waitForDeferredBorrowedRelease() {
    auto st = deferred_borrowed_;
    if (!st) {
        return;
    }
    std::unique_lock<std::mutex> dlock(st->mu);
    st->empty_cv.wait(dlock, [&]() { return st->counts.empty(); });
}

void CameraSessionCore::setAsyncStillDrainSafe(bool safe) {
    std::lock_guard<std::mutex> lock(mu_);
    async_still_drain_safe_ = safe;
}

bool CameraSessionCore::requestNeedsMaxResModeSwitch(const CaptureRequest& request) const {
    std::lock_guard<std::mutex> lock(mu_);
    if (active_mode_.is_quad_bayer || !characteristics_.supports_ultra_high_res) {
        return false;
    }
    if (request.request_max_resolution) {
        return true;
    }
    for (int32_t sid : request.output_stream_ids) {
        auto sit = streams_.find(sid);
        if (sit != streams_.end() && sit->second.max_resolution) {
            return true;
        }
    }
    return false;
}

void CameraSessionCore::pushGyroSample(const ImuGyroSample& sample) {
    has_external_imu_.store(true, std::memory_order_release);
    std::lock_guard<std::mutex> lock(eis_mu_);
    eis_.pushGyroSample(sample);
}

Status CameraSessionCore::processCaptureRequest(const CaptureRequest& request,
                                                CaptureResult* out_result) {
    return processCaptureRequestInternal(request, out_result, nullptr);
}

Status CameraSessionCore::processCaptureRequestSplit(
    const CaptureRequest& request, CaptureResult* out_immediate_result,
    std::unique_ptr<DeferredStillTask>* out_deferred_still) {
    return processCaptureRequestInternal(request, out_immediate_result, out_deferred_still);
}

Status CameraSessionCore::executeDeferredStillTask(const DeferredStillTask& task,
                                                   std::vector<OutputFrame>* out_frames) {
    if (!out_frames || !task.trigger_frame) {
        return Status::Error(ErrorCode::InvalidArgument, "invalid deferred still task");
    }
    if (task.flush_flag && task.flush_flag->load(std::memory_order_acquire)) {
        return Status::Error(ErrorCode::InvalidState, "capture request aborted by flush");
    }
    out_frames->clear();
    RgbImageF32 processed_linear;
    RgbImageU8 processed_srgb;
    std::array<float, 4> effective_norm_crop = task.norm_crop;
    Status st = executeStillIspCore(task, &processed_linear, &processed_srgb, &effective_norm_crop,
                                    nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr,
                                    nullptr);
    if (!st.ok()) {
        return st;
    }
    if (task.flush_flag && task.flush_flag->load(std::memory_order_acquire)) {
        return Status::Error(ErrorCode::InvalidState, "capture request aborted by flush");
    }
    TileWorkerPool& pool = TileWorkerPool::sharedBackground();
    out_frames->reserve(task.still_streams.size());
    for (const auto& sc : task.still_streams) {
        if (task.flush_flag && task.flush_flag->load(std::memory_order_acquire)) {
            return Status::Error(ErrorCode::InvalidState, "capture request aborted by flush");
        }
        OutputFrame out_f;
        out_f.stream_id = sc.stream_id;
        out_f.format = sc.format;
        out_f.width = sc.width;
        out_f.height = sc.height;
        out_f.timestamp_ns = task.sensor_timestamp_ns;
        Status est = encodeStillBlobOutput(sc, processed_srgb, processed_linear, task.profile,
                                           *task.trigger_frame, task.jpeg_orientation,
                                           task.jpeg_quality, effective_norm_crop, pool, &out_f,
                                           false);
        if (!est.ok()) {
            return est;
        }
        out_frames->push_back(std::move(out_f));
    }
    return Status::Ok();
}

Status CameraSessionCore::processCaptureRequestInternal(
    const CaptureRequest& request, CaptureResult* out_result,
    std::unique_ptr<DeferredStillTask>* out_deferred_still) {
    if (out_deferred_still) {
        out_deferred_still->reset();
    }
    if (flush_flag_->load(std::memory_order_acquire)) {
        return Status::Error(ErrorCode::InvalidState, "capture request aborted by flush");
    }
    std::lock_guard<std::mutex> lock(mu_);
    if (flush_flag_->load(std::memory_order_acquire)) {
        return Status::Error(ErrorCode::InvalidState, "capture request aborted by flush");
    }
    if (!out_result) {
        return Status::Error(ErrorCode::InvalidArgument, "out_result is null");
    }
    if (state_ != SessionState::Configured && state_ != SessionState::Streaming) {
        return Status::Error(ErrorCode::InvalidState, "session not configured");
    }
    if (request.output_stream_ids.empty()) {
        return Status::Error(ErrorCode::InvalidArgument, "request has no output streams");
    }
    bool req_uses_max_res = request.request_max_resolution;
    bool has_still_blob_early = request.is_still_capture;
    for (int32_t sid : request.output_stream_ids) {
        auto sit = streams_.find(sid);
        if (sit == streams_.end()) {
            return Status::Error(ErrorCode::InvalidArgument, "unknown output stream_id");
        }
        if (sit->second.max_resolution) {
            req_uses_max_res = true;
        }
        if (sit->second.format == StreamFormat::Blob || sit->second.format == StreamFormat::JpegR) {
            has_still_blob_early = true;
        }
    }

    bool temp_switched_to_max_res = false;
    struct ModeRestoreGuard {
        CameraSessionCore* self = nullptr;
        bool active = false;
        ~ModeRestoreGuard() {
            if (!active || !self || !self->backend_) {
                return;
            }
            self->zsl_.clear();
            self->waitForDeferredBorrowedRelease();
            if (self->vk_isp_) {
                self->vk_isp_->clearImportedDmabufs();
            }
            if (self->state_ == SessionState::Streaming) {
                (void)self->backend_->stopStreaming();
                self->state_ = SessionState::Configured;
            }
            if (self->backend_->configureMode(self->default_mode_).ok()) {
                self->active_mode_ = self->default_mode_;
                if (auto sensor = std::dynamic_pointer_cast<ISensorDriver>(self->backend_)) {
                    const uint64_t def_min_dur =
                        self->default_mode_.max_fps > 0.0f
                            ? static_cast<uint64_t>(1e9 / static_cast<double>(self->default_mode_.max_fps))
                            : 33333333ULL;
                    (void)sensor->applyExposure(
                        self->last_applied_exp_ns_, self->last_applied_gain_,
                        std::max(def_min_dur, self->last_applied_exp_ns_));
                }
                if (auto actuator = std::dynamic_pointer_cast<IActuatorDriver>(self->backend_)) {
                    (void)actuator->moveTo(self->last_applied_vcm_code_);
                }
                if (!self->flush_flag_->load(std::memory_order_acquire) &&
                    self->backend_->startStreaming().ok()) {
                    self->state_ = SessionState::Streaming;
                }
            } else {
                self->state_ = SessionState::Opened;
            }
        }
    };
    ModeRestoreGuard mode_restore_guard{this, false};

    if (req_uses_max_res && !active_mode_.is_quad_bayer &&
        characteristics_.supports_ultra_high_res) {
        if (const SensorMode* m50 = selectModeForStreams({}, true)) {
            zsl_.clear();
            waitForDeferredBorrowedRelease();
            if (vk_isp_) {
                vk_isp_->clearImportedDmabufs();
            }
            if (state_ == SessionState::Streaming) {
                Status stop_st = backend_->stopStreaming();
                state_ = SessionState::Configured;
                if (!stop_st.ok()) {
                    return stop_st;
                }
            }
            Status cfg_st = backend_->configureMode(*m50);
            if (!cfg_st.ok()) {
                mode_restore_guard.active = true;
                return cfg_st;
            }
            active_mode_ = *m50;
            temp_switched_to_max_res = true;
            mode_restore_guard.active = true;
            if (request.ae_off && request.manual_exposure_ns > 0ULL &&
                request.manual_analog_gain > 0.0f &&
                std::isfinite(request.manual_analog_gain)) {
                if (auto sensor = std::dynamic_pointer_cast<ISensorDriver>(backend_)) {
                    const float max_g =
                        m50->max_analog_gain > 1.0f ? m50->max_analog_gain : 16.0f;
                    const uint64_t min_dur50 =
                        m50->max_fps > 0.0f
                            ? static_cast<uint64_t>(1e9 / static_cast<double>(m50->max_fps))
                            : 100000000ULL;
                    const uint64_t pre_exp = request.manual_exposure_ns;
                    const float pre_gain = std::clamp(request.manual_analog_gain, 1.0f, max_g);
                    uint64_t pre_dur = std::max(min_dur50, pre_exp);
                    if (request.manual_frame_duration_ns > 0ULL) {
                        pre_dur = std::max(pre_dur, request.manual_frame_duration_ns);
                    }
                    (void)sensor->applyExposure(pre_exp, pre_gain, pre_dur);
                }
            } else if (!request.ae_off) {
                if (auto sensor = std::dynamic_pointer_cast<ISensorDriver>(backend_)) {
                    const float max_g =
                        m50->max_analog_gain > 1.0f ? m50->max_analog_gain : 16.0f;
                    float g50 = std::clamp(last_applied_gain_, 1.0f, max_g);
                    uint64_t exp50 = last_applied_exp_ns_;
                    if (last_applied_gain_ > max_g && g50 > 0.0f) {
                        const double scale =
                            static_cast<double>(last_applied_gain_) / static_cast<double>(g50);
                        exp50 = std::min<uint64_t>(
                            200000000ULL,
                            static_cast<uint64_t>(static_cast<double>(exp50) * scale));
                    }
                    const uint64_t min_dur50 =
                        m50->max_fps > 0.0f
                            ? static_cast<uint64_t>(1e9 / static_cast<double>(m50->max_fps))
                            : 100000000ULL;
                    (void)sensor->applyExposure(exp50, g50, std::max(min_dur50, exp50));
                }
            }
            if (request.af_mode != AfMode::Off) {
                if (auto actuator = std::dynamic_pointer_cast<IActuatorDriver>(backend_)) {
                    (void)actuator->moveTo(last_applied_vcm_code_);
                }
            }
        }
    }

    if (state_ == SessionState::Configured) {
        Status st = backend_->startStreaming();
        if (!st.ok()) {
            return st;
        }
        state_ = SessionState::Streaming;
    }

    const uint8_t req_ae_mode = (request.android_ae_mode >= 0)
                                    ? static_cast<uint8_t>(request.android_ae_mode)
                                    : (request.ae_off ? 0U : 1U);
    const bool auto_flash_ae = (req_ae_mode == 2U || req_ae_mode == 4U);
    const bool ae_controls_flash = auto_flash_ae || (req_ae_mode == 3U);
    bool flash_fired = false;
    if (auto flash = std::dynamic_pointer_cast<IFlashDriver>(backend_)) {
        const bool want_torch = !ae_controls_flash && (request.android_flash_mode == 2U);
        if (want_torch) {
            if (!torch_active_) {
                if (flash->setTorch(true).ok()) {
                    torch_active_ = true;
                    flash_fired = true;
                }
            } else {
                flash_fired = true;
            }
        } else {
            if (torch_active_) {
                (void)flash->setTorch(false);
                torch_active_ = false;
            }
            const bool want_strobe_pre =
                (!ae_controls_flash && request.android_flash_mode == 1U) ||
                (has_still_blob_early &&
                 (req_ae_mode == 3U ||
                  (auto_flash_ae && last_ae_state_ == AeState::FlashRequired)));
            if (want_strobe_pre) {
                if (flash->armStrobe(300U).ok()) {
                    flash_fired = true;
                }
            }
        }
    }

    if (auto v4l2 = std::dynamic_pointer_cast<V4l2CaptureBackend>(backend_)) {
        static constexpr std::array<float, 4> kDefaultAfRoi = {0.30f, 0.30f, 0.70f, 0.70f};
        v4l2->setPdafRoi(request.has_af_roi ? request.af_roi_norm : kDefaultAfRoi);
    }

    uint64_t min_frame_dur_ns =
        active_mode_.max_fps > 0.0f
            ? static_cast<uint64_t>(1e9 / static_cast<double>(active_mode_.max_fps))
            : 33333333ULL;
    if (request.target_fps_max > 0U) {
        const uint64_t req_min_dur = 1000000000ULL / static_cast<uint64_t>(request.target_fps_max);
        min_frame_dur_ns = std::max(min_frame_dur_ns, req_min_dur);
    }

    bool applied_manual_exposure_pre = false;
    if (request.ae_off && request.manual_exposure_ns > 0ULL && request.manual_analog_gain > 0.0f &&
        std::isfinite(request.manual_analog_gain)) {
        if (auto sensor = std::dynamic_pointer_cast<ISensorDriver>(backend_)) {
            const uint64_t pre_exp = request.manual_exposure_ns;
            const float pre_gain = std::clamp(request.manual_analog_gain, 1.0f, 256.0f);
            uint64_t pre_dur = std::max(min_frame_dur_ns, pre_exp);
            if (request.manual_frame_duration_ns > 0ULL) {
                pre_dur = std::max(pre_dur, request.manual_frame_duration_ns);
            }
            (void)sensor->applyExposure(pre_exp, pre_gain, pre_dur);
            applied_manual_exposure_pre = true;
        }
    }

    bool applied_manual_focus_pre = false;
    uint16_t manual_vcm_code = profile_.vcm_gravity.infinity_code_horiz;
    if (request.af_mode == AfMode::Off && request.has_manual_focus_distance) {
        manual_vcm_code = dioptersToVcmCode(request.manual_focus_distance, profile_,
                                            characteristics_.min_focus_distance);
        if (auto actuator = std::dynamic_pointer_cast<IActuatorDriver>(backend_)) {
            (void)actuator->moveTo(manual_vcm_code);
        }
        applied_manual_focus_pre = true;
    }

    auto materializeAndReleaseBorrowed = [](RawImage* raw) {
        if (!raw || !raw->hasBorrowedDmabuf()) {
            return;
        }
        const size_t min_stride = static_cast<size_t>(raw->width / 4U) * 5U;
        const size_t stride =
            raw->packed_stride_bytes >= min_stride ? raw->packed_stride_bytes : min_stride;
        const size_t need_bytes = stride * static_cast<size_t>(raw->height);
        if (raw->borrowed_dmabuf_size >= need_bytes && need_bytes > 0U) {
            RawImage::ScopedCpuReadSync cpu_sync(raw);
            if (raw->packed_raw10.size() != need_bytes) {
                raw->packed_raw10.resize(need_bytes);
            }
            const uint8_t* src_ptr = raw->borrowed_mapped_ptr;
            uint8_t* dst_ptr = raw->packed_raw10.data();
            if (need_bytes >= 1048576U && raw->height >= 256U) {
                TileWorkerPool::shared().parallelFor(
                    0U, raw->height, 256U, [&](uint32_t y0, uint32_t y1, uint32_t) {
                        const size_t off = static_cast<size_t>(y0) * stride;
                        const size_t len = static_cast<size_t>(y1 - y0) * stride;
                        std::memcpy(dst_ptr + off, src_ptr + off, len);
                    });
            } else {
                std::memcpy(dst_ptr, src_ptr, need_bytes);
            }
        }
        raw->releaseBorrowed();
    };

    auto frame_ptr = acquireFrame();
    struct BorrowedFrameGuard {
        std::shared_ptr<CapturedFrame>* fp = nullptr;
        ~BorrowedFrameGuard() {
            if (fp && *fp) {
                (*fp)->raw.releaseBorrowed();
            }
        }
    } borrowed_frame_guard{&frame_ptr};
    Status dq = backend_->dequeueFrame(frame_ptr.get());
    if (!dq.ok()) {
        return dq;
    }
    const CapturedFrame& frame = *frame_ptr;
    if (flush_flag_->load(std::memory_order_acquire)) {
        return Status::Error(ErrorCode::InvalidState, "capture request aborted by flush");
    }

    const bool scene_active =
        (request.android_control_mode == 2) ||
        (request.android_control_mode < 0 && request.android_scene_mode != 0U);
    const bool night_scene = scene_active && (request.android_scene_mode == 5U);
    const bool portrait_scene = scene_active && (request.android_scene_mode == 3U);
    const bool hdr_scene = scene_active && (request.android_scene_mode == 18U);
    const bool night_still_capture = night_scene && has_still_blob_early;
    const bool night_preview = night_scene && !has_still_blob_early;
    ThreeAInput in_3a;
    in_3a.frame_number = request.frame_number;
    in_3a.sof_boottime_ns = frame.sof_boottime_ns;
    in_3a.af_mode = request.af_mode;
    in_3a.af_trigger_start = request.af_trigger;
    in_3a.af_trigger_cancel = request.af_trigger_cancel;
    in_3a.has_af_roi = request.has_af_roi;
    in_3a.af_roi_norm = request.af_roi_norm;
    in_3a.has_ae_roi = request.has_ae_roi;
    in_3a.ae_roi_norm = request.ae_roi_norm;
    in_3a.vcm_pipeline_lag_frames = (frame.raw.width >= 1920U) ? 2U : 0U;
    in_3a.ae_mode = req_ae_mode;
    in_3a.ae_lock = request.ae_lock;
    in_3a.ae_precapture_start = request.ae_precapture_start;
    in_3a.ae_precapture_cancel = request.ae_precapture_cancel;
    in_3a.user_ev_compensation =
        static_cast<float>(std::clamp(request.ae_exposure_compensation, -12, 12)) / 3.0f;
    in_3a.awb_lock = request.awb_lock;
    in_3a.flipped_front = flipped_front_;
    const bool is_video_req =
        has_video_stream_ ||
        request.android_capture_intent == 3U ||
        request.android_capture_intent == 4U ||
        request.af_mode == AfMode::ContinuousVideo ||
        request.android_video_stabilization_mode > 0;
    in_3a.video_mode = is_video_req;
    in_3a.night_scene = night_scene;
    in_3a.antiflicker_hz = request.antiflicker_hz;
    in_3a.line_time_ns = active_mode_.line_time_ns;
    const bool want_auto_flicker =
        (request.android_antibanding_mode == 3) ||
        (request.android_antibanding_mode < 0 && request.antiflicker_hz != 0U &&
         request.antiflicker_hz != 60U);
    in_3a.antiflicker_auto = want_auto_flicker;
    if (want_auto_flicker) {
        uint32_t det_this_frame = 0U;
        if (flicker_frame_ctr_ < 12U || (flicker_frame_ctr_ % 15U) == 0U) {
            const uint64_t ro_ns =
                active_mode_.readout_time_ns > 0ULL ? active_mode_.readout_time_ns : 11500000ULL;
            const uint32_t det = OpenThreeAEngine::detectFlickerHzFromRaw(
                frame.raw, ro_ns, frame.exposure_ns);
            if (det == 50U || det == 60U) {
                det_this_frame = det;
            }
        }
        ++flicker_frame_ctr_;
        in_3a.detected_flicker_hz = det_this_frame;
    }
    if (is_video_req) {
        in_3a.max_shutter_ns =
            (min_frame_dur_ns > 800000ULL) ? (min_frame_dur_ns - 800000ULL) : min_frame_dur_ns;
    } else if (night_preview) {
        in_3a.max_shutter_ns = 80000000ULL;
    } else if (request.target_fps_min > 0U && !night_still_capture) {
        in_3a.max_shutter_ns = 1000000000ULL / static_cast<uint64_t>(request.target_fps_min);
    }
    in_3a.current_vcm_code = applied_manual_focus_pre ? manual_vcm_code : frame.vcm_code;
    in_3a.current_exposure_ns = frame.exposure_ns;
    in_3a.current_analog_gain = frame.analog_gain;
    in_3a.accel_mps2 = frame.accel_mps2;
    in_3a.gyro_rps = frame.gyro_rps;
    if (imu_ && imu_->isPolling()) {
        const int32_t rear_orient = profile_.flip_hinge.rear_orientation;
        Vec3f dev_accel{};
        if (imu_->latestAccelMps2(&dev_accel)) {
            const bool frame_accel_default =
                std::fabs(frame.accel_mps2.x) < 1e-4f &&
                std::fabs(frame.accel_mps2.y - 9.81f) < 1e-3f &&
                std::fabs(frame.accel_mps2.z) < 1e-4f;
            if (frame_accel_default) {
                in_3a.accel_mps2 =
                    HfImuPoller::rotateDeviceAccelToCameraFrame(dev_accel, rear_orient);
            }
        }
        Vec3f dev_gyro{};
        if (imu_->latestGyroRps(&dev_gyro)) {
            const bool frame_gyro_zero =
                frame.gyro_rps.x == 0.0f && frame.gyro_rps.y == 0.0f && frame.gyro_rps.z == 0.0f;
            if (frame_gyro_zero) {
                in_3a.gyro_rps =
                    HfImuPoller::rotateDeviceGyroToCameraFrame(dev_gyro, rear_orient);
            }
        }
    }
    PdafResult pdaf_res{};
    if (request.af_mode != AfMode::Off && frame.pdaf.valid()) {
        const bool af_locked_stable =
            (last_af_state_ == AfState::PassiveFocused ||
             last_af_state_ == AfState::FocusedLocked) &&
            !request.af_trigger && !request.af_trigger_cancel && !three_a_.isAfScanning();
        if (af_locked_stable && last_pdaf_res_.valid && pdaf_skip_ctr_ < 5U) {
            pdaf_res = last_pdaf_res_;
            ++pdaf_skip_ctr_;
        } else {
            pdaf_res = OpenThreeAEngine::solvePdafPhase(frame.pdaf);
            last_pdaf_res_ = pdaf_res;
            pdaf_skip_ctr_ = 0U;
        }
    } else {
        last_pdaf_res_ = {};
        pdaf_skip_ctr_ = 0U;
    }
    in_3a.pdaf = frame.pdaf;
    in_3a.has_pdaf_result = true;
    in_3a.pdaf_result = pdaf_res;
    const bool need_sharpness =
        request.af_mode != AfMode::Off &&
        (three_a_.isPdafFallbackActive() || !pdaf_res.valid || pdaf_res.confidence < 0.35f);
    const bool can_use_gpu_prev_stats =
        gpu_prev_stats_valid_ && gpu_prev_stats_.valid() && !three_a_.isAfScanning() &&
        !need_sharpness && !request.ae_precapture_start &&
        !request.af_trigger && !has_still_blob_early;
    if (can_use_gpu_prev_stats) {
        in_3a.current_exposure_ns = gpu_prev_exp_ns_;
        in_3a.current_analog_gain = gpu_prev_gain_;
    }
    in_3a.ae_pipeline_lag_frames =
        (frame.raw.width >= 1920U) ? (can_use_gpu_prev_stats ? 4U : 3U) : 0U;
    const bool can_reuse_video_stats =
        is_video_req && !need_sharpness && last_3a_converged_ && cached_video_stats_.valid() &&
        !request.ae_precapture_start && !request.af_trigger && ((video_stats_skip_ctr_ & 1U) == 1U);
    if (can_use_gpu_prev_stats) {
        in_3a.stats = gpu_prev_stats_;
    } else if (can_reuse_video_stats) {
        in_3a.stats = cached_video_stats_;
        ++video_stats_skip_ctr_;
    } else {
        in_3a.stats =
            extractStatsGridFromRaw(frame.raw, 32, 24, &profile_.default_lsc, need_sharpness);
        if (is_video_req) {
            cached_video_stats_ = in_3a.stats;
            ++video_stats_skip_ctr_;
        } else {
            cached_video_stats_ = {};
            video_stats_skip_ctr_ = 0U;
        }
    }

    ThreeAOutput out_3a = three_a_.process(in_3a);
    last_ae_state_ = out_3a.ae_state;
    last_af_state_ = out_3a.af_state;
    last_3a_converged_ =
        (out_3a.ae_state == AeState::Converged || out_3a.ae_state == AeState::Locked ||
         out_3a.ae_state == AeState::FlashRequired) &&
        (out_3a.awb_state == AwbState::Converged || out_3a.awb_state == AwbState::Locked);

    uint64_t eff_exp_ns =
        (request.ae_off && request.manual_exposure_ns > 0ULL)
            ? request.manual_exposure_ns
            : out_3a.target_exposure_ns;
    float eff_gain =
        (request.ae_off && request.manual_analog_gain > 0.0f)
            ? request.manual_analog_gain
            : out_3a.target_analog_gain;

    uint64_t applied_frame_dur_ns = std::max(min_frame_dur_ns, eff_exp_ns);
    if (request.ae_off && request.manual_frame_duration_ns > 0ULL) {
        applied_frame_dur_ns = std::max(applied_frame_dur_ns, request.manual_frame_duration_ns);
    }
    const uint8_t eff_tm_mode =
        (request.android_tonemap_mode >= 0) ? static_cast<uint8_t>(request.android_tonemap_mode) : 2U;
    const uint8_t eff_cc_mode = (request.android_color_correction_mode >= 0)
                                    ? static_cast<uint8_t>(request.android_color_correction_mode)
                                    : 2U;
    const bool use_custom_tm = (eff_tm_mode == 0U) && hasValidTonemapCurves(request);
    const bool use_custom_ccm = (eff_cc_mode == 0U) && request.has_custom_color_transform;
    const bool use_custom_gains = (eff_cc_mode == 0U) && request.has_custom_color_gains;

    bool has_still_blob = false;
    bool any_yuv_output = false;
    bool any_raw16_output = false;
    bool need_linear = false;
    bool need_non_still_isp = false;
    for (int32_t sid : request.output_stream_ids) {
        const StreamConfig& sc = streams_[sid];
        if (sc.format == StreamFormat::Blob || sc.format == StreamFormat::JpegR) {
            has_still_blob = true;
        }
        if (sc.format == StreamFormat::Ycbcr420888 ||
            sc.format == StreamFormat::ImplementationDefined) {
            any_yuv_output = true;
        }
        if (sc.format == StreamFormat::Raw16) {
            any_raw16_output = true;
        }
        if (sc.format == StreamFormat::JpegR) {
            need_linear = true;
        }
    }
    const uint8_t eff_stab_mode =
        (request.android_video_stabilization_mode >= 0)
            ? ((request.android_video_stabilization_mode <= 2)
                   ? static_cast<uint8_t>(request.android_video_stabilization_mode)
                   : 0U)
            : (request.enable_video_eis ? 1U : 0U);
    const bool eff_video_eis = (eff_stab_mode > 0U);
    const bool is_still_photo = (request.is_still_capture || has_still_blob);
    for (int32_t sid : request.output_stream_ids) {
        const StreamConfig& sc = streams_[sid];
        if (sc.format == StreamFormat::Ycbcr420888 ||
            sc.format == StreamFormat::ImplementationDefined) {
            const bool preview_use_case =
                (sc.use_case == StreamUseCase::Preview || sc.use_case == StreamUseCase::Default ||
                 sc.use_case == StreamUseCase::PreviewVideoStill ||
                 sc.use_case == StreamUseCase::VideoCall);
            const bool can_use_video_pipe =
                !use_custom_tm && (vk_isp_ != nullptr) && (sc.width >= 2U) && (sc.height >= 2U) &&
                ((sc.width & 1U) == 0U) && ((sc.height & 1U) == 0U) &&
                (eff_video_eis || sc.use_case == StreamUseCase::VideoRecord ||
                 ((!is_still_photo || (has_still_blob && out_deferred_still != nullptr)) &&
                  preview_use_case &&
                  (!frame.raw.is_quad_bayer ||
                   (frame.raw.width >= 4U && frame.raw.height >= 4U))));
            if (!can_use_video_pipe) {
                need_non_still_isp = true;
            }
        }
    }
    const bool need_still_isp = has_still_blob || need_non_still_isp;
    const bool is_ultra_res =
        frame.raw.is_quad_bayer || frame.raw.width > 4096U || frame.raw.height > 4096U;
    const bool use_max_res_coords =
        (active_mode_.is_quad_bayer && active_mode_.width == profile_.full_width) &&
        characteristics_.max_res_active_array_width > 0U &&
        characteristics_.max_res_active_array_height > 0U;
    const int32_t coord_w = static_cast<int32_t>(
        use_max_res_coords ? characteristics_.max_res_active_array_width
                           : characteristics_.active_array_width);
    const int32_t coord_h = static_cast<int32_t>(
        use_max_res_coords ? characteristics_.max_res_active_array_height
                           : characteristics_.active_array_height);
    const float max_zoom = std::max(characteristics_.max_digital_zoom, 1.0f);
    float eff_zoom =
        std::isfinite(request.zoom_ratio) ? std::clamp(request.zoom_ratio, 1.0f, max_zoom) : 1.0f;
    std::array<int32_t, 4> applied_crop = {0, 0, coord_w, coord_h};
    std::array<float, 4> norm_crop = {0.0f, 0.0f, 1.0f, 1.0f};
    if (request.has_scaler_crop_region && request.scaler_crop_region[2] > 0 &&
        request.scaler_crop_region[3] > 0 && coord_w > 0 && coord_h > 0 &&
        (!request.has_zoom_ratio || eff_zoom <= 1.001f)) {
        const int32_t cx = std::clamp(request.scaler_crop_region[0], 0, coord_w - 1);
        const int32_t cy = std::clamp(request.scaler_crop_region[1], 0, coord_h - 1);
        const int32_t cw = std::clamp(request.scaler_crop_region[2], 1, coord_w - cx);
        const int32_t ch = std::clamp(request.scaler_crop_region[3], 1, coord_h - cy);
        applied_crop = {cx, cy, cw, ch};
        const float zx = static_cast<float>(coord_w) / static_cast<float>(cw);
        const float zy = static_cast<float>(coord_h) / static_cast<float>(ch);
        eff_zoom = std::clamp(std::min(zx, zy), 1.0f, max_zoom);
        norm_crop = {
            static_cast<float>(cx) / static_cast<float>(coord_w),
            static_cast<float>(cy) / static_cast<float>(coord_h),
            static_cast<float>(cw) / static_cast<float>(coord_w),
            static_cast<float>(ch) / static_cast<float>(coord_h),
        };
    } else if (coord_w > 0 && coord_h > 0 && eff_zoom > 1.001f) {
        const int32_t cw =
            std::max<int32_t>(1, static_cast<int32_t>(std::lround(coord_w / eff_zoom)));
        const int32_t ch =
            std::max<int32_t>(1, static_cast<int32_t>(std::lround(coord_h / eff_zoom)));
        applied_crop = {(coord_w - cw) / 2, (coord_h - ch) / 2, cw, ch};
        const float inv_z = 1.0f / eff_zoom;
        norm_crop = {0.5f * (1.0f - inv_z), 0.5f * (1.0f - inv_z), inv_z, inv_z};
    }
    const bool want_super_res_zoom =
        need_still_isp && is_still_photo && (eff_zoom >= 1.8f) && !night_scene && !flash_fired &&
        !frame.raw.is_quad_bayer && !is_ultra_res && !use_custom_ccm && !use_custom_tm &&
        !request.ae_off && (request.android_noise_reduction_mode != 0) &&
        frame.raw.width >= 32U && frame.raw.height >= 32U;
    const bool adaptive_still_burst =
        need_still_isp && is_still_photo && !request.enable_hdr_plus && !night_scene &&
        !flash_fired && !request.ae_off && !use_custom_tm && !use_custom_ccm &&
        (request.android_noise_reduction_mode != 0) && !is_ultra_res &&
        frame.raw.width >= 32U && frame.raw.height >= 32U &&
        (frame.analog_gain >= 4.5f || in_3a.stats.highlight_clipped_fraction >= 0.06f);
    const bool defer_exposure_for_burst =
        need_still_isp &&
        (request.enable_hdr_plus || night_still_capture || adaptive_still_burst ||
         want_super_res_zoom) &&
        is_still_photo && !is_ultra_res && frame.raw.width >= 32U && frame.raw.height >= 32U;
    if (!defer_exposure_for_burst && !applied_manual_exposure_pre && !temp_switched_to_max_res) {
        if (auto sensor = std::dynamic_pointer_cast<ISensorDriver>(backend_)) {
            (void)sensor->applyExposure(eff_exp_ns, eff_gain, applied_frame_dur_ns);
        }
    }
    if (!temp_switched_to_max_res) {
        last_applied_exp_ns_ = eff_exp_ns;
        last_applied_gain_ = eff_gain;
    }
    if (!applied_manual_focus_pre) {
        if (!temp_switched_to_max_res) {
            if (auto actuator = std::dynamic_pointer_cast<IActuatorDriver>(backend_)) {
                (void)actuator->moveTo(out_3a.target_vcm_code);
            }
            last_applied_vcm_code_ = out_3a.target_vcm_code;
        }
    } else if (!temp_switched_to_max_res) {
        last_applied_vcm_code_ = manual_vcm_code;
    }

    const bool stabilizing_video = has_video_stream_ || eff_video_eis;
    const bool still_only_request = has_still_blob && !any_yuv_output;
    if (eff_video_eis) {
        if (!eis_active_) {
            resetEisStateLocked();
            eis_active_ = true;
        }
        if (!imu_polling_owned_ || imu_polling_hz_ < 200U) {
            startImuPollingLocked(200U);
        }
        if (!ois_polling_owned_) {
            startOisPollingLocked();
        }
    } else if (!still_only_request) {
        const bool want_low_rate_imu =
            imu_ && imu_->isAvailable() && imu_->isAccelerometerEnabled();
        if (want_low_rate_imu) {
            if (!imu_polling_owned_ || imu_polling_hz_ > 60U) {
                startImuPollingLocked(50U);
            }
        } else if (imu_polling_owned_) {
            stopImuPollingLocked();
        }
        if (ois_polling_owned_) {
            stopOisPollingLocked();
        }
        if (eis_active_) {
            resetEisStateLocked();
            eis_active_ = false;
        }
    }

    OisRequestMode eff_ois_mode = out_3a.ois_mode;
    if (request.android_ois_mode == 0) {
        eff_ois_mode = OisRequestMode::Center;
    } else if (request.android_ois_mode == 1) {
        eff_ois_mode =
            stabilizing_video ? OisRequestMode::StabilizeVideo : OisRequestMode::StabilizeStill;
    }

    if (ois_) {
        (void)ois_->setMode(eff_ois_mode);
        if (auto ois_ctrl = std::dynamic_pointer_cast<OisController>(ois_)) {
            if (ois_ctrl->isPolling()) {
                std::lock_guard<std::mutex> elock(eis_mu_);
                (void)ois_ctrl->feedEisFromRing(&eis_);
            } else if (eff_video_eis) {
                std::lock_guard<std::mutex> elock(eis_mu_);
                (void)ois_ctrl->pollAndFeedEis(&eis_, frame.sof_boottime_ns);
            }
        }
    } else if (auto ois = std::dynamic_pointer_cast<IOisDriver>(backend_)) {
        (void)ois->setMode(eff_ois_mode);
    }

    const bool frame_has_gyro =
        (frame.gyro_rps.x != 0.0f || frame.gyro_rps.y != 0.0f || frame.gyro_rps.z != 0.0f);
    if (!has_external_imu_.load(std::memory_order_acquire) || frame_has_gyro) {
        std::lock_guard<std::mutex> elock(eis_mu_);
        eis_.pushGyroSample({frame.sof_boottime_ns, frame.gyro_rps});
    }
    uint32_t v4l2_buf_count = 0U;
    if (auto v4l2 = std::dynamic_pointer_cast<V4l2CaptureBackend>(backend_)) {
        v4l2_buf_count = v4l2->negotiatedFormat().buffer_count;
    }
    auto countUniqueBorrowedKeysWithNew = [&](uint64_t new_key, bool will_evict_front) -> uint32_t {
        std::set<uint64_t> uniq;
        const auto zkeys = zsl_.borrowedDmabufKeys(will_evict_front);
        for (uint64_t k : zkeys) {
            uniq.insert(k);
        }
        if (deferred_borrowed_) {
            std::lock_guard<std::mutex> dlock(deferred_borrowed_->mu);
            for (const auto& kv : deferred_borrowed_->counts) {
                if (kv.second > 0U) {
                    uniq.insert(kv.first);
                }
            }
        }
        if (new_key != 0ULL) {
            uniq.insert(new_key);
        }
        return static_cast<uint32_t>(uniq.size());
    };
    const bool defer_still =
        (out_deferred_still != nullptr) && has_still_blob && !need_non_still_isp;
    const bool pushed_to_zsl = !is_video_req && !is_ultra_res;
    bool can_defer_borrowed_zsl =
        async_still_drain_safe_ && defer_still && !any_raw16_output &&
        !temp_switched_to_max_res && !night_scene &&
        v4l2_buf_count >= static_cast<uint32_t>(zsl_.capacity()) + 3U;
    if (can_defer_borrowed_zsl && frame_ptr->raw.hasBorrowedDmabuf()) {
        const uint32_t uniq_if_kept =
            countUniqueBorrowedKeysWithNew(frame_ptr->raw.borrowed_dmabuf_key, pushed_to_zsl);
        if (v4l2_buf_count < uniq_if_kept + 3U) {
            can_defer_borrowed_zsl = false;
        }
    }
    const bool eager_materialize =
        (!can_defer_borrowed_zsl && need_still_isp) || any_raw16_output || temp_switched_to_max_res;
    bool pushed_frame_to_zsl_early = false;
    if (eager_materialize) {
        materializeAndReleaseBorrowed(&frame_ptr->raw);
        if (pushed_to_zsl) {
            zsl_.push(frame_ptr);
            pushed_frame_to_zsl_early = true;
        }
    } else if (can_defer_borrowed_zsl && pushed_to_zsl) {
        borrowed_frame_guard.fp = nullptr;
        zsl_.push(frame_ptr);
        pushed_frame_to_zsl_early = true;
    }

    LinearIspConfig isp_cfg;
    isp_cfg.cct_kelvin = out_3a.estimated_cct;
    isp_cfg.wb_gains = out_3a.wb_gains;
    isp_cfg.analog_gain = frame.analog_gain;
    isp_cfg.exposure_ev_offset = 0.0f;
    isp_cfg.enable_video_digital_ae = false;
    if (!request.ae_off && !use_custom_tm && in_3a.stats.valid() &&
        !in_3a.stats.linear_rgb.empty()) {
        backlit_luma_scratch_.clear();
        backlit_luma_scratch_.reserve(in_3a.stats.linear_rgb.size());
        for (const auto& c : in_3a.stats.linear_rgb) {
            const float yv = 0.2126f * c.x + 0.7152f * c.y + 0.0722f * c.z;
            backlit_luma_scratch_.push_back(std::isfinite(yv) ? std::max(0.0f, yv) : 0.0f);
        }
        const size_t n_lum = backlit_luma_scratch_.size();
        const size_t idx50 = n_lum / 2U;
        const size_t idx95 = std::min(n_lum - 1U, (n_lum * 95U) / 100U);
        std::nth_element(backlit_luma_scratch_.begin(),
                         backlit_luma_scratch_.begin() + static_cast<std::ptrdiff_t>(idx50),
                         backlit_luma_scratch_.end());
        const float p50 = backlit_luma_scratch_[idx50];
        std::nth_element(backlit_luma_scratch_.begin() + static_cast<std::ptrdiff_t>(idx50),
                         backlit_luma_scratch_.begin() + static_cast<std::ptrdiff_t>(idx95),
                         backlit_luma_scratch_.end());
        const float p95 = backlit_luma_scratch_[idx95];
        const float raw_bk = smoothstepClamp(0.60f, 0.92f, p95) *
                             (1.0f - smoothstepClamp(0.055f, 0.115f, p50)) * 0.30f;
        smooth_video_backlit_k_ =
            std::clamp(0.94f * smooth_video_backlit_k_ + 0.06f * raw_bk, 0.0f, 0.30f);
        isp_cfg.video_backlit_k = smooth_video_backlit_k_;
    } else {
        smooth_video_backlit_k_ = 0.0f;
        isp_cfg.video_backlit_k = 0.0f;
    }
    if (request.ae_off) {
        isp_cfg.enable_auto_exposure = false;
    } else if (isp_cfg.enable_auto_exposure && smooth_ae_gain_ > 0.1f) {
        isp_cfg.ae_gain_seed = smooth_ae_gain_;
    }

    const uint8_t eff_nr_mode =
        (request.android_noise_reduction_mode >= 0)
            ? static_cast<uint8_t>(request.android_noise_reduction_mode)
            : 2U;
    const uint8_t eff_edge_mode =
        (request.android_edge_mode >= 0) ? static_cast<uint8_t>(request.android_edge_mode) : 2U;

    if (eff_nr_mode == 0U) {
        isp_cfg.enable_chroma_nr = false;
        isp_cfg.enable_luma_nr = false;
    }
    if (eff_edge_mode == 0U) {
        isp_cfg.enable_rl_deconv = false;
        isp_cfg.enable_sharpen = false;
        isp_cfg.cas_strength = 0.0f;
        isp_cfg.detail_boost = 0.0f;
    } else if (eff_edge_mode == 3U) {
        isp_cfg.enable_rl_deconv = false;
        isp_cfg.enable_sharpen = true;
        isp_cfg.cas_strength = flipped_front_ ? 0.35f : 0.55f;
        isp_cfg.detail_boost = flipped_front_ ? 0.08f : 0.14f;
    } else if (eff_edge_mode == 1U) {
        isp_cfg.enable_rl_deconv = false;
        isp_cfg.enable_sharpen = true;
        isp_cfg.cas_strength = flipped_front_ ? 0.35f : 0.55f;
        isp_cfg.detail_boost = flipped_front_ ? 0.08f : 0.14f;
    } else {
        if (flipped_front_) {
            isp_cfg.cas_strength = 0.40f;
            isp_cfg.detail_boost = 0.10f;
        }
    }

    if (!use_custom_gains && !use_custom_ccm && ai_engine_ && request.android_awb_mode != 0 &&
        !request.awb_lock && ai_engine_->stats().c5_awb_loaded) {
        {
            std::lock_guard<std::mutex> clk(c5_worker_mu_);
            if (c5_result_ready_) {
                c5_cached_wb_ = c5_result_wb_;
                c5_cached_cct_ = c5_result_cct_;
                c5_last_seq_ = c5_result_seq_;
                c5_has_cached_ = true;
                c5_result_ready_ = false;
            }
        }
        if (is_still_photo) {
            const bool run_still_c5 = !c5_has_cached_ || (frame.sequence < c5_last_seq_) ||
                                      (frame.sequence >= c5_last_seq_ + 15ULL);
            if (run_still_c5) {
                std::array<float, 3> ai_wb{};
                float ai_cct = out_3a.estimated_cct;
                if (ai_engine_->estimateNeuralAwb(frame.raw, profile_, &ai_wb, &ai_cct).ok()) {
                    c5_cached_wb_ = ai_wb;
                    c5_cached_cct_ = ai_cct;
                    c5_has_cached_ = true;
                    c5_last_seq_ = frame.sequence;
                }
            }
        } else {
            const bool want_async_c5 = !c5_dispatched_once_ ||
                                       (frame.sequence < c5_last_dispatch_seq_) ||
                                       (frame.sequence >= c5_last_dispatch_seq_ + 30ULL);
            if (want_async_c5) {
                bool can_submit = false;
                {
                    std::lock_guard<std::mutex> clk(c5_worker_mu_);
                    can_submit = !c5_worker_pending_ && !c5_worker_busy_ && !c5_worker_stop_;
                }
                if (can_submit) {
                    RawImage thumb_raw;
                    if (downsampleRawForC5(frame.raw, &thumb_raw)) {
                        std::lock_guard<std::mutex> clk(c5_worker_mu_);
                        if (!c5_worker_stop_) {
                            if (!c5_worker_thread_.joinable()) {
                                c5_worker_thread_ =
                                    std::thread(&CameraSessionCore::c5WorkerLoop, this);
                            }
                            c5_job_raw_ = std::move(thumb_raw);
                            c5_job_profile_ = profile_;
                            c5_job_ai_ = ai_engine_;
                            c5_job_seq_ = frame.sequence;
                            c5_worker_pending_ = true;
                            c5_dispatched_once_ = true;
                            c5_last_dispatch_seq_ = frame.sequence;
                        }
                        c5_worker_cv_.notify_one();
                    }
                }
            }
        }
        if (c5_has_cached_) {
            std::array<float, 3> eff_c5_wb = c5_cached_wb_;
            float eff_c5_cct = c5_cached_cct_;
            if (!is_still_photo) {
                const float target_lr = std::log(std::clamp(c5_cached_wb_[0], 0.85f, 4.80f));
                const float target_lb = std::log(std::clamp(c5_cached_wb_[2], 0.85f, 4.80f));
                if (!c5_smooth_init_) {
                    c5_smooth_log_rg_ = target_lr;
                    c5_smooth_log_bg_ = target_lb;
                    c5_smooth_cct_ = c5_cached_cct_;
                    c5_smooth_init_ = true;
                } else {
                    constexpr float kC5IirAlpha = 0.08f;
                    c5_smooth_log_rg_ += kC5IirAlpha * (target_lr - c5_smooth_log_rg_);
                    c5_smooth_log_bg_ += kC5IirAlpha * (target_lb - c5_smooth_log_bg_);
                    c5_smooth_cct_ += kC5IirAlpha * (c5_cached_cct_ - c5_smooth_cct_);
                }
                eff_c5_wb = {std::exp(c5_smooth_log_rg_), 1.0f, std::exp(c5_smooth_log_bg_)};
                eff_c5_cct = c5_smooth_cct_;
            }
            const float wb_b = std::clamp(ai_engine_->config().c5_awb_blend, 0.0f, 1.0f);
            for (size_t c = 0; c < 3U; ++c) {
                isp_cfg.wb_gains[c] = out_3a.wb_gains[c] * (1.0f - wb_b) + eff_c5_wb[c] * wb_b;
            }
            isp_cfg.cct_kelvin = out_3a.estimated_cct * (1.0f - wb_b) + eff_c5_cct * wb_b;
            out_3a.wb_gains = isp_cfg.wb_gains;
            out_3a.estimated_cct = isp_cfg.cct_kelvin;
        }
    }

    last_wb_gains_ = out_3a.wb_gains;
    last_estimated_cct_ = out_3a.estimated_cct;
    if (out_3a.active_antiflicker_hz == 50U || out_3a.active_antiflicker_hz == 60U) {
        last_active_antiflicker_hz_ = out_3a.active_antiflicker_hz;
    }
    has_3a_state_ = true;

    if (has_default_look_ && eff_tm_mode != 0U && eff_cc_mode != 0U) {
        const bool need_lut_copy =
            need_still_isp || !vk_isp_ || vk_isp_->deviceInfo().using_cpu_fallback;
        isp_cfg.awb_manual = use_custom_gains;
        if (need_lut_copy) {
            applyLookPresetToConfig(default_look_, profile_, &isp_cfg);
        } else {
            isp_cfg.saturation = default_look_.saturation;
            isp_cfg.shadow_lift = default_look_.shadow_lift;
            isp_cfg.highlight_rolloff = default_look_.highlight_rolloff;
            isp_cfg.local_contrast_fine = default_look_.local_contrast_fine;
            isp_cfg.local_contrast_mid = default_look_.local_contrast_mid;
            isp_cfg.rl_strength = default_look_.rl_strength;
            applyWarmthShiftToConfig(default_look_, profile_, &isp_cfg);
        }
    }
    if (hdr_scene) {
        isp_cfg.shadow_lift = std::max(isp_cfg.shadow_lift, 0.54f);
    }

    if (use_custom_gains) {
        auto safeGain = [](float g) -> float {
            return std::isfinite(g) ? std::clamp(g, 0.1f, 16.0f) : 1.0f;
        };
        const float r_g = safeGain(request.custom_color_gains[0]);
        const float g_g =
            0.5f * (safeGain(request.custom_color_gains[1]) + safeGain(request.custom_color_gains[2]));
        const float b_g = safeGain(request.custom_color_gains[3]);
        isp_cfg.wb_gains = {r_g, g_g, b_g};
        out_3a.wb_gains = isp_cfg.wb_gains;
    }
    if (use_custom_ccm) {
        isp_cfg.use_custom_ccm = true;
        isp_cfg.custom_ccm = request.custom_color_transform;
        isp_cfg.saturation = 1.0f;
        isp_cfg.enable_highlight_magenta_despill = false;
    }
    if (use_custom_tm) {
        isp_cfg.use_custom_tonemap_curve = true;
        isp_cfg.tonemap_curve_r = request.tonemap_curve_r;
        isp_cfg.tonemap_curve_g = request.tonemap_curve_g;
        isp_cfg.tonemap_curve_b = request.tonemap_curve_b;
        isp_cfg.enable_ltm = false;
        isp_cfg.enable_auto_exposure = false;
        isp_cfg.enable_local_contrast = false;
    }

    const uint64_t reported_exp_ns = (frame.exposure_ns > 0ULL) ? frame.exposure_ns : eff_exp_ns;
    const float reported_gain =
        (frame.analog_gain > 0.0f && std::isfinite(frame.analog_gain)) ? frame.analog_gain : eff_gain;
    uint64_t reported_frame_dur_ns = std::max(min_frame_dur_ns, reported_exp_ns);
    if (request.ae_off && request.manual_frame_duration_ns > 0ULL) {
        reported_frame_dur_ns =
            std::max(reported_frame_dur_ns, request.manual_frame_duration_ns);
    }

    *out_result = {};
    out_result->frame_number = request.frame_number;
    out_result->sensor_timestamp_ns = frame.sof_boottime_ns;
    out_result->three_a = out_3a;
    out_result->reported_ois_mode =
        (request.android_ois_mode >= 0) ? static_cast<uint8_t>(request.android_ois_mode)
                                        : OisController::toAndroidOisMode(eff_ois_mode);
    out_result->applied_exposure_ns = reported_exp_ns;
    out_result->applied_frame_duration_ns = reported_frame_dur_ns;
    const uint64_t readout_ns =
        active_mode_.readout_time_ns > 0ULL ? active_mode_.readout_time_ns : 11500000ULL;
    out_result->rolling_shutter_skew_ns = std::min(readout_ns, reported_frame_dur_ns);
    out_result->applied_analog_gain = reported_gain;
    out_result->applied_vcm_code = out_3a.target_vcm_code;
    const float safe_manual_focus =
        std::isfinite(request.manual_focus_distance)
            ? std::clamp(request.manual_focus_distance, 0.0f, characteristics_.min_focus_distance)
            : 0.0f;
    out_result->applied_focus_distance =
        applied_manual_focus_pre
            ? safe_manual_focus
            : vcmCodeToDiopters(out_3a.target_vcm_code, profile_,
                                characteristics_.min_focus_distance);
    out_result->lens_moving =
        (out_3a.af_state == AfState::PassiveScan || out_3a.af_state == AfState::ActiveScan ||
         out_3a.target_vcm_code != frame.vcm_code);
    out_result->applied_flash_mode = request.android_flash_mode;
    out_result->flash_fired = flash_fired;
    out_result->applied_capture_intent = request.android_capture_intent;
    out_result->applied_control_mode =
        request.android_control_mode >= 0
            ? static_cast<uint8_t>(request.android_control_mode)
            : (request.ae_off ? 0U : ((scene_active || request.enable_hdr_plus) ? 2U : 1U));
    out_result->applied_scene_mode = scene_active ? request.android_scene_mode : 0U;
    out_result->applied_ae_mode = request.android_ae_mode >= 0
                                      ? static_cast<uint8_t>(request.android_ae_mode)
                                      : (request.ae_off ? 0U : 1U);
    out_result->applied_ae_lock = request.ae_lock;
    out_result->applied_awb_lock = request.awb_lock;
    out_result->applied_ae_precapture_trigger = request.android_ae_precapture_trigger;
    out_result->applied_ae_target_fps_range =
        (request.target_fps_min > 0U && request.target_fps_max >= request.target_fps_min)
            ? std::array<int32_t, 2>{static_cast<int32_t>(request.target_fps_min),
                                     static_cast<int32_t>(request.target_fps_max)}
            : std::array<int32_t, 2>{15, 30};
    out_result->applied_ae_exposure_compensation =
        std::clamp(request.ae_exposure_compensation, -12, 12);
    out_result->applied_af_mode = request.af_mode;
    out_result->applied_af_region = request.android_af_region;
    out_result->applied_ae_region = request.android_ae_region;
    out_result->applied_awb_mode = request.android_awb_mode >= 0
                                       ? static_cast<uint8_t>(request.android_awb_mode)
                                       : (request.ae_off ? 0U : 1U);
    out_result->applied_tonemap_mode = eff_tm_mode;
    if (use_custom_tm) {
        out_result->applied_tonemap_curve_r = request.tonemap_curve_r;
        out_result->applied_tonemap_curve_g = request.tonemap_curve_g;
        out_result->applied_tonemap_curve_b = request.tonemap_curve_b;
    } else {
        out_result->applied_tonemap_curve_r = defaultSrgbTonemapCurve();
        out_result->applied_tonemap_curve_g = defaultSrgbTonemapCurve();
        out_result->applied_tonemap_curve_b = defaultSrgbTonemapCurve();
    }
    out_result->applied_color_correction_mode = eff_cc_mode;
    out_result->applied_noise_reduction_mode = eff_nr_mode;
    out_result->applied_edge_mode = eff_edge_mode;
    out_result->applied_antibanding_mode =
        request.android_antibanding_mode >= 0
            ? static_cast<uint8_t>(request.android_antibanding_mode)
            : (request.antiflicker_hz == 0U ? 0U : (request.antiflicker_hz == 60U ? 2U : 3U));
    out_result->applied_jpeg_orientation = request.jpeg_orientation;
    out_result->applied_jpeg_quality = std::clamp<uint8_t>(request.jpeg_quality, 1U, 100U);
    out_result->applied_zoom_ratio = eff_zoom;
    out_result->applied_scaler_crop_region = applied_crop;
    const double noise_o =
        std::max(0.0, static_cast<double>(profile_.noise_model.variance(0.0f, reported_gain)));
    const double noise_s = std::max(
        0.0, static_cast<double>(profile_.noise_model.variance(1.0f, reported_gain)) - noise_o);
    out_result->sensor_noise_profile = {noise_s, noise_o, noise_s, noise_o,
                                        noise_s, noise_o, noise_s, noise_o};
    out_result->dynamic_black_level = profile_.black_level;
    if (request.request_lsc_map && characteristics_.lsc_map_width >= 2U &&
        characteristics_.lsc_map_height >= 2U) {
        const uint32_t lw = characteristics_.lsc_map_width;
        const uint32_t lh = characteristics_.lsc_map_height;
        out_result->lens_shading_map.resize(static_cast<size_t>(lw) * lh * 4U);
        for (uint32_t ly = 0; ly < lh; ++ly) {
            const float ny = static_cast<float>(ly) / static_cast<float>(lh - 1U);
            for (uint32_t lx = 0; lx < lw; ++lx) {
                const float nx = static_cast<float>(lx) / static_cast<float>(lw - 1U);
                const size_t base = (static_cast<size_t>(ly) * lw + lx) * 4U;
                for (uint8_t ch = 0; ch < 4U; ++ch) {
                    out_result->lens_shading_map[base + ch] =
                        std::max(1.0f, profile_.default_lsc.sample(nx, ny, ch));
                }
            }
        }
    }
    out_result->used_max_resolution =
        active_mode_.is_quad_bayer && active_mode_.width == profile_.full_width;
    out_result->color_correction_transform =
        use_custom_ccm ? request.custom_color_transform : profile_.interpolateCcm(isp_cfg.cct_kelvin);
    out_result->color_correction_gains =
        use_custom_gains ? request.custom_color_gains
                         : std::array<float, 4>{isp_cfg.wb_gains[0], isp_cfg.wb_gains[1],
                                                isp_cfg.wb_gains[1], isp_cfg.wb_gains[2]};
    out_result->status = Status::Ok();
    out_result->outputs.clear();

    std::unique_ptr<DeferredStillTask> pending_deferred_task;
    std::shared_ptr<const CapturedFrame> still_meta_frame = frame_ptr;
    RgbImageF32 processed_linear;
    RgbImageU8 processed_srgb;
    std::array<float, 4> effective_still_norm_crop = norm_crop;
    if (need_still_isp) {
        if (is_still_photo && !use_custom_tm && !use_custom_ccm && (eff_nr_mode >= 2U)) {
            ensureAiEngineLocked();
        }
        const bool want_pmrid =
            is_still_photo && !use_custom_tm && !use_custom_ccm && (eff_nr_mode >= 2U) &&
            !frame.raw.is_quad_bayer && ai_engine_ &&
            ai_engine_->shouldRunPmrid(frame.raw.width, frame.raw.height, frame.analog_gain,
                                       night_scene);
        const bool want_hdr_burst = defer_exposure_for_burst;

        auto task = std::make_unique<DeferredStillTask>();
        task->frame_number = request.frame_number;
        task->sensor_timestamp_ns = frame.sof_boottime_ns;
        task->profile = profile_;
        task->trigger_frame = frame_ptr;
        task->want_hdr_burst = want_hdr_burst;
        task->want_pmrid = want_pmrid;
        task->night_scene = night_scene;
        task->portrait_scene = portrait_scene;
        task->is_still_photo = is_still_photo;
        task->need_linear = need_linear;
        task->eff_nr_mode = eff_nr_mode;
        task->eff_zoom = eff_zoom;
        task->norm_crop = norm_crop;
        task->jpeg_orientation = request.jpeg_orientation;
        task->jpeg_quality = std::clamp<uint8_t>(request.jpeg_quality, 1U, 100U);
        task->isp_cfg = isp_cfg;
        task->isp = isp_;
        task->vk_isp = vk_isp_;
        task->ai_engine = is_still_photo ? ai_engine_ : nullptr;
        task->flush_flag = flush_flag_;

        if (want_hdr_burst) {
            const uint32_t adaptive_n =
                want_super_res_zoom ? 4U : ((frame.analog_gain >= 6.0f) ? 3U : 2U);
            const uint32_t target_n = std::clamp<uint32_t>(
                night_scene
                    ? std::max<uint32_t>(request.hdr_burst_frames, 8U)
                    : (request.enable_hdr_plus
                           ? (want_super_res_zoom ? std::max<uint32_t>(request.hdr_burst_frames, 4U)
                                                  : request.hdr_burst_frames)
                           : adaptive_n),
                2U, 8U);
            const uint64_t pre_burst_exp_ns = frame.exposure_ns;
            const float pre_burst_gain = frame.analog_gain;
            struct NightExpRestoreGuard {
                CameraSessionCore* self = nullptr;
                uint64_t restore_exp = 0ULL;
                float restore_gain = 1.0f;
                uint64_t min_dur = 0ULL;
                bool active = false;
                void restoreNow() {
                    if (!active || !self) {
                        return;
                    }
                    active = false;
                    if (auto sensor = std::dynamic_pointer_cast<ISensorDriver>(self->backend_)) {
                        const uint64_t exp = restore_exp > 0ULL ? restore_exp : min_dur;
                        const float gain = (restore_gain > 0.0f && std::isfinite(restore_gain))
                                               ? restore_gain
                                               : 1.0f;
                        (void)sensor->applyExposure(exp, gain, std::max(min_dur, exp));
                        self->last_applied_exp_ns_ = exp;
                        self->last_applied_gain_ = gain;
                    }
                }
                ~NightExpRestoreGuard() { restoreNow(); }
            } night_exp_guard{this, pre_burst_exp_ns, pre_burst_gain, min_frame_dur_ns, false};
            bool applied_night_long_exp = false;
            double ref_total_ev =
                (frame.exposure_ns > 0ULL && frame.analog_gain > 0.0f &&
                 std::isfinite(frame.analog_gain))
                    ? (static_cast<double>(frame.exposure_ns) *
                       static_cast<double>(frame.analog_gain))
                    : 0.0;
            auto matchesBurstFrame = [&](const CapturedFrame& cand, float* out_scale) -> bool {
                const bool cand_ultra =
                    cand.raw.is_quad_bayer || cand.raw.width > 4096U || cand.raw.height > 4096U;
                if (!cand.raw.valid() || cand.raw.width != frame.raw.width ||
                    cand.raw.height != frame.raw.height || cand.raw.cfa != frame.raw.cfa ||
                    cand_ultra || cand.mode_id != frame.mode_id) {
                    return false;
                }
                float scale = 1.0f;
                if (ref_total_ev > 0.0 && cand.exposure_ns > 0ULL && cand.analog_gain > 0.0f &&
                    std::isfinite(cand.analog_gain)) {
                    const double cand_total_ev = static_cast<double>(cand.exposure_ns) *
                                                 static_cast<double>(cand.analog_gain);
                    const double ev_ratio = cand_total_ev / ref_total_ev;
                    if (!std::isfinite(ev_ratio) || ev_ratio < 0.25 || ev_ratio > 4.0) {
                        return false;
                    }
                    scale = static_cast<float>(std::clamp(ref_total_ev / cand_total_ev, 0.25, 4.0));
                }
                if (out_scale) {
                    *out_scale = scale;
                }
                return true;
            };
            task->burst_holders.reserve(target_n);
            task->burst_scales.reserve(target_n);
            if (!night_scene) {
                auto snap = zsl_.snapshotBurstShared(target_n);
                for (const auto& cf : snap) {
                    float sc = 1.0f;
                    if (cf && matchesBurstFrame(*cf, &sc)) {
                        if (cf->raw.hasBorrowedDmabuf() && !can_defer_borrowed_zsl) {
                            auto copy = std::make_shared<CapturedFrame>(*cf);
                            materializeAndReleaseBorrowed(&copy->raw);
                            task->burst_holders.push_back(std::move(copy));
                        } else {
                            task->burst_holders.push_back(cf);
                        }
                        task->burst_scales.push_back(sc);
                    }
                }
                if (!pushed_to_zsl && frame.raw.valid() && !is_ultra_res &&
                    task->burst_holders.size() < target_n) {
                    task->burst_holders.push_back(frame_ptr);
                    task->burst_scales.push_back(1.0f);
                }
            } else {
                if (!applied_manual_exposure_pre &&
                    eff_exp_ns > frame.exposure_ns + frame.exposure_ns / 2ULL) {
                    if (auto sensor = std::dynamic_pointer_cast<ISensorDriver>(backend_)) {
                        if (sensor->applyExposure(eff_exp_ns, eff_gain, applied_frame_dur_ns)
                                .ok()) {
                            applied_night_long_exp = true;
                            night_exp_guard.active = true;
                        }
                    }
                }
                if (applied_night_long_exp) {
                    std::shared_ptr<CapturedFrame> night_anchor;
                    const uint64_t exp_thresh_ns = (eff_exp_ns * 3ULL) / 4ULL;
                    for (uint32_t lag = 0U; lag < 3U; ++lag) {
                        if (flush_flag_->load(std::memory_order_acquire)) {
                            return Status::Error(ErrorCode::InvalidState,
                                                 "capture request aborted by flush");
                        }
                        auto cand_ptr = acquireFrame();
                        if (!backend_->dequeueFrame(cand_ptr.get()).ok()) {
                            break;
                        }
                        materializeAndReleaseBorrowed(&cand_ptr->raw);
                        if (!cand_ptr->raw.valid() || cand_ptr->raw.width != frame.raw.width ||
                            cand_ptr->raw.height != frame.raw.height ||
                            cand_ptr->raw.cfa != frame.raw.cfa ||
                            cand_ptr->mode_id != frame.mode_id) {
                            continue;
                        }
                        night_anchor = cand_ptr;
                        if (cand_ptr->exposure_ns >= exp_thresh_ns) {
                            break;
                        }
                    }
                    if (night_anchor) {
                        still_meta_frame = night_anchor;
                        task->trigger_frame = night_anchor;
                        task->sensor_timestamp_ns = night_anchor->sof_boottime_ns;
                        task->isp_cfg.analog_gain = night_anchor->analog_gain;
                        out_result->sensor_timestamp_ns = night_anchor->sof_boottime_ns;
                        if (night_anchor->exposure_ns > 0ULL) {
                            out_result->applied_exposure_ns = night_anchor->exposure_ns;
                            out_result->applied_frame_duration_ns =
                                std::max(min_frame_dur_ns, night_anchor->exposure_ns);
                        }
                        if (night_anchor->analog_gain > 0.0f &&
                            std::isfinite(night_anchor->analog_gain)) {
                            out_result->applied_analog_gain = night_anchor->analog_gain;
                        }
                        ref_total_ev =
                            (night_anchor->exposure_ns > 0ULL && night_anchor->analog_gain > 0.0f &&
                             std::isfinite(night_anchor->analog_gain))
                                ? (static_cast<double>(night_anchor->exposure_ns) *
                                   static_cast<double>(night_anchor->analog_gain))
                                : 0.0;
                        task->burst_holders.push_back(night_anchor);
                        task->burst_scales.push_back(1.0f);
                    } else if (frame.raw.valid() && !is_ultra_res) {
                        task->burst_holders.push_back(frame_ptr);
                        task->burst_scales.push_back(1.0f);
                    }
                } else if (frame.raw.valid() && !is_ultra_res) {
                    task->burst_holders.push_back(frame_ptr);
                    task->burst_scales.push_back(1.0f);
                }
            }
            const bool zsl_only_adaptive =
                adaptive_still_burst && !request.enable_hdr_plus && !night_scene &&
                !want_super_res_zoom;
            uint32_t attempts = 0U;
            const uint32_t max_attempts = target_n * 2U;
            while (!zsl_only_adaptive && task->burst_holders.size() < target_n &&
                   attempts < max_attempts) {
                if (flush_flag_->load(std::memory_order_acquire)) {
                    return Status::Error(ErrorCode::InvalidState, "capture request aborted by flush");
                }
                ++attempts;
                auto extra_ptr = acquireFrame();
                if (!backend_->dequeueFrame(extra_ptr.get()).ok()) {
                    break;
                }
                materializeAndReleaseBorrowed(&extra_ptr->raw);
                const bool extra_ultra = extra_ptr->raw.is_quad_bayer ||
                                         extra_ptr->raw.width > 4096U ||
                                         extra_ptr->raw.height > 4096U;
                if (!has_video_stream_ && !extra_ultra && !night_scene) {
                    zsl_.push(extra_ptr);
                }
                float sc = 1.0f;
                if (matchesBurstFrame(*extra_ptr, &sc)) {
                    task->burst_holders.push_back(extra_ptr);
                    task->burst_scales.push_back(sc);
                }
            }
            if (applied_night_long_exp) {
                night_exp_guard.restoreNow();
            } else if (defer_exposure_for_burst && !applied_manual_exposure_pre) {
                if (auto sensor = std::dynamic_pointer_cast<ISensorDriver>(backend_)) {
                    (void)sensor->applyExposure(eff_exp_ns, eff_gain, applied_frame_dur_ns);
                }
            }
            if (flush_flag_->load(std::memory_order_acquire)) {
                return Status::Error(ErrorCode::InvalidState, "capture request aborted by flush");
            }
            if (task->burst_holders.size() >= 2U) {
                bool has_ev_spread = false;
                for (float sc : task->burst_scales) {
                    if (std::fabs(sc - 1.0f) > 0.02f) {
                        has_ev_spread = true;
                        break;
                    }
                }
                if (has_ev_spread) {
                    std::vector<const RawImage*> matched_ptrs;
                    std::vector<float> matched_scales;
                    std::vector<size_t> matched_indices;
                    size_t closest_idx = 0U;
                    float closest_diff = std::fabs(task->burst_scales[0] - 1.0f);
                    for (size_t i = 0; i < task->burst_holders.size(); ++i) {
                        const float diff = std::fabs(task->burst_scales[i] - 1.0f);
                        if (diff < closest_diff) {
                            closest_diff = diff;
                            closest_idx = i;
                        }
                        if (task->burst_scales[i] >= 0.85f && task->burst_scales[i] <= 1.15f) {
                            matched_ptrs.push_back(&task->burst_holders[i]->raw);
                            matched_scales.push_back(task->burst_scales[i]);
                            matched_indices.push_back(i);
                        }
                    }
                    if (!matched_indices.empty()) {
                        const uint32_t pick =
                            selectSharpestReferenceFrame(matched_ptrs, matched_scales);
                        task->ref_frame_index = static_cast<int32_t>(matched_indices[pick]);
                    } else {
                        task->ref_frame_index = static_cast<int32_t>(closest_idx);
                    }
                }
            }
        }

        if (defer_still) {
            for (int32_t sid : request.output_stream_ids) {
                const StreamConfig& sc = streams_[sid];
                if (sc.format == StreamFormat::Blob || sc.format == StreamFormat::JpegR) {
                    task->still_streams.push_back(sc);
                }
            }
            if (want_hdr_burst && task->burst_holders.size() >= 2U) {
                out_result->used_hdr_plus_burst = true;
                out_result->hdr_frames_merged = static_cast<uint32_t>(task->burst_holders.size());
            }
            if (can_defer_borrowed_zsl && deferred_borrowed_) {
                std::set<uint64_t> held_keys;
                if (task->trigger_frame && task->trigger_frame->raw.hasBorrowedDmabuf() &&
                    task->trigger_frame->raw.borrowed_dmabuf_key != 0ULL) {
                    held_keys.insert(task->trigger_frame->raw.borrowed_dmabuf_key);
                }
                for (const auto& bh : task->burst_holders) {
                    if (bh && bh->raw.hasBorrowedDmabuf() && bh->raw.borrowed_dmabuf_key != 0ULL) {
                        held_keys.insert(bh->raw.borrowed_dmabuf_key);
                    }
                }
                if (!held_keys.empty()) {
                    std::vector<uint64_t> key_vec(held_keys.begin(), held_keys.end());
                    {
                        std::lock_guard<std::mutex> dlock(deferred_borrowed_->mu);
                        for (uint64_t k : key_vec) {
                            deferred_borrowed_->counts[k]++;
                        }
                    }
                    std::weak_ptr<DeferredBorrowedState> weak_state = deferred_borrowed_;
                    task->borrowed_budget_token = std::shared_ptr<void>(
                        new std::vector<uint64_t>(std::move(key_vec)),
                        [weak_state](void* p) {
                            auto* keys = static_cast<std::vector<uint64_t>*>(p);
                            if (auto st = weak_state.lock()) {
                                bool now_empty = false;
                                {
                                    std::lock_guard<std::mutex> dlock(st->mu);
                                    for (uint64_t k : *keys) {
                                        auto it = st->counts.find(k);
                                        if (it != st->counts.end()) {
                                            if (it->second <= 1U) {
                                                st->counts.erase(it);
                                            } else {
                                                --it->second;
                                            }
                                        }
                                    }
                                    now_empty = st->counts.empty();
                                }
                                if (now_empty) {
                                    st->empty_cv.notify_all();
                                }
                            }
                            delete keys;
                        });
                }
            }
            pending_deferred_task = std::move(task);
        } else {
            Status ist = executeStillIspCore(
                *task, &processed_linear, &processed_srgb, &effective_still_norm_crop,
                &out_result->used_vulkan_gpu, &out_result->used_ai_lut, &out_result->used_ai_pmrid,
                &out_result->used_ai_sci, &out_result->used_ai_bokeh,
                &out_result->used_wronski_mfsr, &out_result->used_hdr_plus_burst,
                &out_result->hdr_frames_merged);
            if (!ist.ok()) {
                return ist;
            }
        }
    }

    bool has_frame_eis_mesh = false;
    RollingShutterMesh frame_eis_mesh;
    if (eff_video_eis && any_yuv_output) {
        Status mst;
        {
            std::lock_guard<std::mutex> elock(eis_mu_);
            mst = eis_.computeFrameMesh(frame.sof_boottime_ns, frame.exposure_ns,
                                        &frame_eis_mesh);
        }
        has_frame_eis_mesh = mst.ok();
    }

    const uint64_t frame_raw_token = ++upload_token_counter_;

    auto isVideoPipeEligible = [&](const StreamConfig& sc) -> bool {
        return (sc.format == StreamFormat::Ycbcr420888 ||
                sc.format == StreamFormat::ImplementationDefined) &&
               !use_custom_tm && vk_isp_ != nullptr && sc.width >= 2U && sc.height >= 2U &&
               (sc.width & 1U) == 0U && (sc.height & 1U) == 0U &&
               (eff_video_eis || sc.use_case == StreamUseCase::VideoRecord || !need_non_still_isp);
    };

    int32_t dual_primary_sid = -1;
    int32_t dual_secondary_sid = -1;
    AspectCropRect dual_primary_crop{};
    AspectCropRect dual_secondary_crop{};
    if (vk_isp_ && !use_custom_tm && !video_bridge_ && prefer_nv12_preview_ &&
        frame.raw.width >= 2U && frame.raw.height >= 2U) {
        for (int32_t sid : request.output_stream_ids) {
            const StreamConfig& sc = streams_[sid];
            if (sc.use_case == StreamUseCase::VideoRecord && isVideoPipeEligible(sc)) {
                if (dual_primary_sid < 0 ||
                    static_cast<uint64_t>(sc.width) * sc.height >
                        static_cast<uint64_t>(streams_[dual_primary_sid].width) *
                            streams_[dual_primary_sid].height) {
                    dual_primary_sid = sid;
                }
            }
        }
        if (dual_primary_sid >= 0) {
            const StreamConfig& psc = streams_[dual_primary_sid];
            dual_primary_crop = computeAspectMatchedCrop(frame.raw.width, frame.raw.height,
                                                         psc.width, psc.height, norm_crop);
            for (int32_t sid : request.output_stream_ids) {
                if (sid == dual_primary_sid) {
                    continue;
                }
                const StreamConfig& ssc = streams_[sid];
                if (ssc.use_case == StreamUseCase::VideoRecord || !isVideoPipeEligible(ssc) ||
                    ssc.width > psc.width || ssc.height > psc.height) {
                    continue;
                }
                const AspectCropRect scr = computeAspectMatchedCrop(
                    frame.raw.width, frame.raw.height, ssc.width, ssc.height, norm_crop);
                if (scr.ox >= dual_primary_crop.ox - 0.5f &&
                    scr.oy >= dual_primary_crop.oy - 0.5f &&
                    scr.ox + scr.w <= dual_primary_crop.ox + dual_primary_crop.w + 0.5f &&
                    scr.oy + scr.h <= dual_primary_crop.oy + dual_primary_crop.h + 0.5f &&
                    dual_primary_crop.w > 0.5f && dual_primary_crop.h > 0.5f) {
                    dual_secondary_sid = sid;
                    dual_secondary_crop = scr;
                    break;
                }
            }
        }
    }

    bool captured_gpu_3a_stats = false;
    StatsGrid next_gpu_3a_stats{};
    const bool want_next_gpu_3a_sharpness =
        (request.af_mode != AfMode::Off) &&
        (three_a_.isPdafFallbackActive() || need_sharpness || !pdaf_res.valid ||
         pdaf_res.confidence < 0.55f);
    const bool skip_gpu_3a_this_frame =
        last_3a_converged_ && !three_a_.isAfScanning() && gpu_prev_stats_valid_ &&
        (!want_next_gpu_3a_sharpness || gpu_prev_stats_has_sharpness_) &&
        !request.ae_precapture_start && !request.af_trigger && !has_still_blob_early &&
        ((gpu_3a_dispatch_ctr_ & 1U) == 1U);
    ++gpu_3a_dispatch_ctr_;
    bool has_dual_pair = false;
    bool dual_primary_only_done = false;
    OutputFrame dual_primary_out;
    OutputFrame dual_secondary_out;
    if (dual_primary_sid >= 0 && dual_secondary_sid >= 0) {
        const StreamConfig& psc = streams_[dual_primary_sid];
        const StreamConfig& ssc = streams_[dual_secondary_sid];
        dual_primary_out.stream_id = dual_primary_sid;
        dual_primary_out.format = psc.format;
        dual_primary_out.width = psc.width;
        dual_primary_out.height = psc.height;
        dual_primary_out.timestamp_ns = frame.sof_boottime_ns;

        dual_secondary_out.stream_id = dual_secondary_sid;
        dual_secondary_out.format = ssc.format;
        dual_secondary_out.width = ssc.width;
        dual_secondary_out.height = ssc.height;
        dual_secondary_out.timestamp_ns = frame.sof_boottime_ns;

        gpu::DirectNv12DmabufTarget p_zc_target{};
        const gpu::DirectNv12DmabufTarget* p_zc_ptr = nullptr;
        bool p_zc_fence_failed = false;
        if (request.acquire_direct_nv12_target) {
            CaptureRequest::DirectNv12OutputTarget hal_target{};
            if (request.acquire_direct_nv12_target(dual_primary_sid, psc.width, psc.height,
                                                   &hal_target, &p_zc_fence_failed)) {
                p_zc_target.key = hal_target.key;
                p_zc_target.dmabuf_fd = hal_target.dmabuf_fd;
                p_zc_target.buf_size = hal_target.buf_size;
                p_zc_target.y_offset = hal_target.y_offset;
                p_zc_target.y_stride = hal_target.y_stride;
                p_zc_target.uv_offset = hal_target.uv_offset;
                p_zc_target.uv_stride = hal_target.uv_stride;
                if (p_zc_target.valid()) {
                    p_zc_ptr = &p_zc_target;
                }
            }
        }
        if (p_zc_fence_failed) {
            dual_primary_out.written_direct = true;
            dual_primary_only_done = true;
        } else {
            gpu::DirectNv12DmabufTarget s_zc_target{};
            const gpu::DirectNv12DmabufTarget* s_zc_ptr = nullptr;
            bool s_zc_fence_failed = false;
            if (request.acquire_direct_nv12_target) {
                CaptureRequest::DirectNv12OutputTarget hal_target{};
                if (request.acquire_direct_nv12_target(dual_secondary_sid, ssc.width, ssc.height,
                                                       &hal_target, &s_zc_fence_failed)) {
                    s_zc_target.key = hal_target.key;
                    s_zc_target.dmabuf_fd = hal_target.dmabuf_fd;
                    s_zc_target.buf_size = hal_target.buf_size;
                    s_zc_target.y_offset = hal_target.y_offset;
                    s_zc_target.y_stride = hal_target.y_stride;
                    s_zc_target.uv_offset = hal_target.uv_offset;
                    s_zc_target.uv_stride = hal_target.uv_stride;
                    if (s_zc_target.valid()) {
                        s_zc_ptr = &s_zc_target;
                    }
                }
            }

            RollingShutterMesh mesh;
            if (eff_video_eis) {
                mesh = has_frame_eis_mesh
                           ? frame_eis_mesh
                           : makeIdentityMesh(frame.sof_boottime_ns, psc.width, psc.height);
                if (has_frame_eis_mesh) {
                    out_result->used_video_eis = true;
                }
            } else {
                mesh = makeIdentityMesh(frame.sof_boottime_ns, psc.width, psc.height);
            }
            applyCropAndAspectToMesh(&mesh, frame.raw.width, frame.raw.height, psc.width,
                                     psc.height, norm_crop);

            gpu::DirectYuvWriteFn p_sink;
            if (request.direct_yuv_sink) {
                p_sink = [&](const uint8_t* src_y, const uint8_t* src_uv, uint32_t src_pitch,
                             uint32_t w, uint32_t h) -> bool {
                    if (request.direct_yuv_sink(dual_primary_sid, src_y, src_uv, src_pitch, w, h)) {
                        dual_primary_out.written_direct = true;
                        return true;
                    }
                    return false;
                };
            }

            gpu::DualVideoOutputSpec sec_spec{};
            bool sec_zc_used = false;
            const gpu::DualVideoOutputSpec* sec_spec_ptr = nullptr;
            if (s_zc_fence_failed) {
                dual_secondary_out.written_direct = true;
            } else {
                sec_spec.out_w = ssc.width;
                sec_spec.out_h = ssc.height;
                sec_spec.standard = YuvColorStandard::Bt601;
                sec_spec.range = YuvRange::Full;
                sec_spec.src_x0 = ((dual_secondary_crop.ox - dual_primary_crop.ox) /
                                   dual_primary_crop.w) *
                                  static_cast<float>(psc.width);
                sec_spec.src_y0 = ((dual_secondary_crop.oy - dual_primary_crop.oy) /
                                   dual_primary_crop.h) *
                                  static_cast<float>(psc.height);
                sec_spec.src_w = (dual_secondary_crop.w / dual_primary_crop.w) *
                                 static_cast<float>(psc.width);
                sec_spec.src_h = (dual_secondary_crop.h / dual_primary_crop.h) *
                                 static_cast<float>(psc.height);
                sec_spec.out_nv12 = &dual_secondary_out.nv12;
                sec_spec.direct_out_dmabuf = s_zc_ptr;
                sec_spec.out_zero_copy_dmabuf = &sec_zc_used;
                if (request.direct_yuv_sink) {
                    sec_spec.direct_sink = [&](const uint8_t* src_y, const uint8_t* src_uv,
                                               uint32_t src_pitch, uint32_t w, uint32_t h) -> bool {
                        if (request.direct_yuv_sink(dual_secondary_sid, src_y, src_uv, src_pitch, w,
                                                    h)) {
                            dual_secondary_out.written_direct = true;
                            return true;
                        }
                        return false;
                    };
                }
                sec_spec_ptr = &sec_spec;
            }

            gpu::VideoGpuTimings vtimings{};
            const bool allow_mhc = !is_video_req;
            StatsGrid* gpu_3a_ptr =
                (captured_gpu_3a_stats || skip_gpu_3a_this_frame) ? nullptr : &next_gpu_3a_stats;
            Status vst = vk_isp_->processVideoFrame(
                frame.raw, profile_, isp_cfg, mesh, psc.width, psc.height,
                &dual_primary_out.nv12, &vtimings, YuvColorStandard::Bt709, YuvRange::Limited,
                frame_raw_token, p_sink, allow_mhc, p_zc_ptr, sec_spec_ptr, gpu_3a_ptr,
                want_next_gpu_3a_sharpness);
            if (!vst.ok()) {
                return vst;
            }
            if (gpu_3a_ptr && next_gpu_3a_stats.valid()) {
                captured_gpu_3a_stats = true;
            }
            updateAeSeedFromVideoLocked();
            if (vtimings.zero_copy_out_dmabuf) {
                dual_primary_out.written_direct = true;
                if (request.mark_direct_nv12_written) {
                    request.mark_direct_nv12_written(dual_primary_sid);
                }
            }
            if (sec_zc_used) {
                dual_secondary_out.written_direct = true;
                if (request.mark_direct_nv12_written) {
                    request.mark_direct_nv12_written(dual_secondary_sid);
                }
            }
            out_result->used_vulkan_gpu = out_result->used_vulkan_gpu || vtimings.used_gpu_device;
            has_dual_pair = true;
        }
    }

    bool dual_primary_emitted = false;
    bool dual_secondary_emitted = false;
    for (int32_t sid : request.output_stream_ids) {
        if ((has_dual_pair || dual_primary_only_done) && sid == dual_primary_sid &&
            !dual_primary_emitted) {
            out_result->outputs.push_back(std::move(dual_primary_out));
            dual_primary_emitted = true;
            continue;
        }
        if (has_dual_pair && sid == dual_secondary_sid && !dual_secondary_emitted) {
            out_result->outputs.push_back(std::move(dual_secondary_out));
            dual_secondary_emitted = true;
            continue;
        }
        const StreamConfig& sc = streams_[sid];
        if (defer_still && (sc.format == StreamFormat::Blob || sc.format == StreamFormat::JpegR)) {
            continue;
        }
        OutputFrame out_f;
        out_f.stream_id = sid;
        out_f.format = sc.format;
        out_f.width = sc.width;
        out_f.height = sc.height;
        out_f.timestamp_ns = frame.sof_boottime_ns;
        if (sc.format == StreamFormat::Raw16) {
            if (frame.raw.pixels.empty() && frame.raw.hasPackedMtkRaw10()) {
                out_f.raw_copy.width = frame.raw.width;
                out_f.raw_copy.height = frame.raw.height;
                out_f.raw_copy.sensor_full_width = frame.raw.sensor_full_width;
                out_f.raw_copy.sensor_full_height = frame.raw.sensor_full_height;
                out_f.raw_copy.sensor_crop_x = frame.raw.sensor_crop_x;
                out_f.raw_copy.sensor_crop_y = frame.raw.sensor_crop_y;
                out_f.raw_copy.bit_depth = frame.raw.bit_depth;
                out_f.raw_copy.cfa = frame.raw.cfa;
                out_f.raw_copy.is_quad_bayer = frame.raw.is_quad_bayer;
                out_f.raw_copy.black_level = frame.raw.black_level;
                out_f.raw_copy.white_level = frame.raw.white_level;
                Status ust;
                {
                    RawImage::ScopedCpuReadSync cpu_sync(&frame.raw);
                    ust = unpackMtkRaw10(
                        frame.raw.packedData(), frame.raw.packedSize(), frame.raw.width,
                        frame.raw.height, frame.raw.packed_stride_bytes, &out_f.raw_copy.pixels);
                }
                if (!ust.ok()) {
                    return ust;
                }
            } else {
                out_f.raw_copy = frame.raw;
                out_f.raw_copy.packed_raw10.clear();
                out_f.raw_copy.packed_raw10.shrink_to_fit();
                out_f.raw_copy.packed_is_mtk_raw10 = false;
            }
            if (out_f.raw_copy.is_quad_bayer) {
                Status rst = remosaicQuadBayerRaw16(&out_f.raw_copy);
                if (!rst.ok()) {
                    return rst;
                }
            }
        } else if ((sc.format == StreamFormat::Ycbcr420888 ||
                    sc.format == StreamFormat::ImplementationDefined) &&
                   !use_custom_tm && vk_isp_ && sc.width >= 2U && sc.height >= 2U &&
                   (sc.width & 1U) == 0U && (sc.height & 1U) == 0U &&
                   (eff_video_eis || sc.use_case == StreamUseCase::VideoRecord ||
                    !need_non_still_isp)) {
            RollingShutterMesh mesh;
            if (eff_video_eis) {
                mesh = has_frame_eis_mesh
                           ? frame_eis_mesh
                           : makeIdentityMesh(frame.sof_boottime_ns, sc.width, sc.height);
                if (has_frame_eis_mesh) {
                    out_result->used_video_eis = true;
                }
            } else {
                mesh = makeIdentityMesh(frame.sof_boottime_ns, sc.width, sc.height);
            }
            applyCropAndAspectToMesh(&mesh, frame.raw.width, frame.raw.height, sc.width, sc.height,
                                     norm_crop);
            gpu::VideoGpuTimings vtimings{};
            const bool is_video_rec = (sc.use_case == StreamUseCase::VideoRecord);
            const YuvColorStandard yuv_std =
                is_video_rec ? YuvColorStandard::Bt709 : YuvColorStandard::Bt601;
            const YuvRange yuv_range = is_video_rec ? YuvRange::Limited : YuvRange::Full;
            const bool need_rgb_preview =
                (!prefer_nv12_preview_ && sc.use_case != StreamUseCase::VideoRecord) ||
                (sc.use_case == StreamUseCase::VideoRecord && video_bridge_);
            gpu::DirectNv12DmabufTarget zc_out_target{};
            const gpu::DirectNv12DmabufTarget* zc_out_ptr = nullptr;
            bool zc_fence_failed = false;
            if (!need_rgb_preview && request.acquire_direct_nv12_target) {
                CaptureRequest::DirectNv12OutputTarget hal_target{};
                if (request.acquire_direct_nv12_target(sid, sc.width, sc.height, &hal_target,
                                                       &zc_fence_failed)) {
                    zc_out_target.key = hal_target.key;
                    zc_out_target.dmabuf_fd = hal_target.dmabuf_fd;
                    zc_out_target.buf_size = hal_target.buf_size;
                    zc_out_target.y_offset = hal_target.y_offset;
                    zc_out_target.y_stride = hal_target.y_stride;
                    zc_out_target.uv_offset = hal_target.uv_offset;
                    zc_out_target.uv_stride = hal_target.uv_stride;
                    if (zc_out_target.valid()) {
                        zc_out_ptr = &zc_out_target;
                    }
                }
            }
            if (zc_fence_failed) {
                out_f.written_direct = true;
                out_result->outputs.push_back(std::move(out_f));
                continue;
            }
            gpu::DirectYuvWriteFn direct_sink;
            if (!need_rgb_preview && request.direct_yuv_sink) {
                direct_sink = [&](const uint8_t* src_y, const uint8_t* src_uv, uint32_t src_pitch,
                                  uint32_t w, uint32_t h) -> bool {
                    if (request.direct_yuv_sink(sid, src_y, src_uv, src_pitch, w, h)) {
                        out_f.written_direct = true;
                        return true;
                    }
                    return false;
                };
            }
            const bool allow_mhc = !is_video_req;
            StatsGrid* gpu_3a_ptr =
                (captured_gpu_3a_stats || skip_gpu_3a_this_frame) ? nullptr : &next_gpu_3a_stats;
            Status vst = vk_isp_->processVideoFrame(
                frame.raw, profile_, isp_cfg, mesh, sc.width, sc.height, &out_f.nv12, &vtimings,
                yuv_std, yuv_range, frame_raw_token, direct_sink, allow_mhc, zc_out_ptr, nullptr,
                gpu_3a_ptr, want_next_gpu_3a_sharpness);
            if (!vst.ok()) {
                return vst;
            }
            if (gpu_3a_ptr && next_gpu_3a_stats.valid()) {
                captured_gpu_3a_stats = true;
            }
            updateAeSeedFromVideoLocked();
            if (vtimings.zero_copy_out_dmabuf) {
                out_f.written_direct = true;
                if (request.mark_direct_nv12_written) {
                    request.mark_direct_nv12_written(sid);
                }
            }
            out_result->used_vulkan_gpu = out_result->used_vulkan_gpu || vtimings.used_gpu_device;
            if (need_rgb_preview) {
                if (processed_srgb.valid() && !eff_video_eis) {
                    out_f.preview_or_still = resizeRgbBilinear(
                        processed_srgb, sc.width, sc.height, TileWorkerPool::shared(),
                        effective_still_norm_crop);
                } else {
                    Status dst = decodeNv12ToRgb(out_f.nv12, &out_f.preview_or_still);
                    if (!dst.ok()) {
                        return dst;
                    }
                }
            }
            if (sc.use_case == StreamUseCase::VideoRecord && video_bridge_) {
                Status bst =
                    video_bridge_->submitFrame(out_f.preview_or_still, frame.sof_boottime_ns);
                if (!bst.ok()) {
                    return bst;
                }
            }
        } else if (sc.format == StreamFormat::Blob || sc.format == StreamFormat::JpegR) {
            const CapturedFrame& meta_ref = still_meta_frame ? *still_meta_frame : frame;
            out_f.timestamp_ns = meta_ref.sof_boottime_ns;
            Status est = encodeStillBlobOutput(
                sc, processed_srgb, processed_linear, profile_, meta_ref, request.jpeg_orientation,
                request.jpeg_quality, effective_still_norm_crop,
                TileWorkerPool::sharedBackground(), &out_f);
            if (!est.ok()) {
                return est;
            }
        } else {
            out_f.preview_or_still = resizeRgbBilinear(
                processed_srgb, sc.width, sc.height, TileWorkerPool::shared(),
                effective_still_norm_crop);
            if (sc.format == StreamFormat::Ycbcr420888 ||
                sc.format == StreamFormat::ImplementationDefined) {
                if (eff_video_eis && has_frame_eis_mesh) {
                    RgbImageU8 warped;
                    if (VideoEisPipeline::warpFrameRgb(out_f.preview_or_still, frame_eis_mesh,
                                                       &warped)
                            .ok()) {
                        out_f.preview_or_still = std::move(warped);
                        out_result->used_video_eis = true;
                    }
                }
                if ((sc.width & 1U) == 0U && (sc.height & 1U) == 0U && sc.width >= 2U &&
                    sc.height >= 2U) {
                    const bool is_video_rec = (sc.use_case == StreamUseCase::VideoRecord);
                    const YuvColorStandard yuv_std =
                        is_video_rec ? YuvColorStandard::Bt709 : YuvColorStandard::Bt601;
                    const YuvRange yuv_range = is_video_rec ? YuvRange::Limited : YuvRange::Full;
                    Status yst = encodeRgbToNv12(out_f.preview_or_still, yuv_std, yuv_range,
                                                 &out_f.nv12);
                    if (!yst.ok()) {
                        return yst;
                    }
                }
            }
            if (sc.use_case == StreamUseCase::VideoRecord && video_bridge_) {
                Status vst =
                    video_bridge_->submitFrame(out_f.preview_or_still, frame.sof_boottime_ns);
                if (!vst.ok()) {
                    return vst;
                }
            }
        }
        out_result->outputs.push_back(std::move(out_f));
    }

    if (!eager_materialize && !pushed_frame_to_zsl_early) {
        if (pushed_to_zsl) {
            bool hold_borrowed_in_zsl = false;
            if (frame_ptr->raw.hasBorrowedDmabuf()) {
                const uint32_t uniq_if_kept =
                    countUniqueBorrowedKeysWithNew(frame_ptr->raw.borrowed_dmabuf_key, true);
                if (v4l2_buf_count >= uniq_if_kept + 3U) {
                    hold_borrowed_in_zsl = true;
                }
            }
            if (!hold_borrowed_in_zsl) {
                materializeAndReleaseBorrowed(&frame_ptr->raw);
            } else {
                borrowed_frame_guard.fp = nullptr;
            }
            zsl_.push(frame_ptr);
        } else if (pending_deferred_task && can_defer_borrowed_zsl) {
            borrowed_frame_guard.fp = nullptr;
        } else {
            frame_ptr->raw.releaseBorrowed();
        }
    }

    if (pending_deferred_task && out_deferred_still) {
        *out_deferred_still = std::move(pending_deferred_task);
    }

    if (temp_switched_to_max_res) {
        gpu_prev_stats_valid_ = false;
    } else if (captured_gpu_3a_stats && next_gpu_3a_stats.valid()) {
        gpu_prev_stats_ = std::move(next_gpu_3a_stats);
        gpu_prev_exp_ns_ = frame.exposure_ns;
        gpu_prev_gain_ = frame.analog_gain;
        gpu_prev_stats_valid_ = true;
        gpu_prev_stats_has_sharpness_ = want_next_gpu_3a_sharpness;
    }

    out_result->applied_video_stabilization_mode =
        out_result->used_video_eis ? eff_stab_mode : 0U;
    return Status::Ok();
}

void CameraSessionCore::requestFlushAbort() {
    flush_flag_->store(true, std::memory_order_release);
}

Status CameraSessionCore::flush() {
    flush_flag_->store(true, std::memory_order_release);
    std::lock_guard<std::mutex> lock(mu_);
    zsl_.clear();
    waitForDeferredBorrowedRelease();
    cached_video_stats_ = {};
    gpu_prev_stats_ = {};
    gpu_prev_exp_ns_ = 10000000ULL;
    gpu_prev_gain_ = 1.0f;
    gpu_prev_stats_valid_ = false;
    gpu_prev_stats_has_sharpness_ = false;
    last_3a_converged_ = false;
    last_ae_state_ = AeState::Inactive;
    last_af_state_ = AfState::Inactive;
    pdaf_skip_ctr_ = 0U;
    last_pdaf_res_ = {};
    gpu_3a_dispatch_ctr_ = 0U;
    flicker_frame_ctr_ = 0U;
    smooth_video_backlit_k_ = 0.0f;
    smooth_ae_gain_ = 0.0f;
    video_stats_skip_ctr_ = 0U;
    c5_dispatched_once_ = false;
    c5_last_dispatch_seq_ = 0ULL;
    c5_last_seq_ = 0ULL;
    {
        std::lock_guard<std::mutex> clk(c5_worker_mu_);
        c5_result_ready_ = false;
    }
    if (vk_isp_) {
        vk_isp_->clearImportedDmabufs();
        vk_isp_->releaseStillBuffers();
    }
    Status st = Status::Ok();
    if (state_ == SessionState::Streaming) {
        state_ = SessionState::Flushing;
        st = backend_->stopStreaming();
        state_ = SessionState::Configured;
    }
    stopImuPollingLocked();
    stopOisPollingLocked();
    resetEisStateLocked();
    eis_active_ = false;
    flush_flag_->store(false, std::memory_order_release);
    return st;
}

void CameraSessionCore::stopC5Worker() {
    std::thread to_join;
    {
        std::lock_guard<std::mutex> clk(c5_worker_mu_);
        c5_worker_stop_ = true;
        c5_worker_pending_ = false;
        c5_result_ready_ = false;
        c5_job_raw_ = {};
        c5_job_ai_.reset();
        to_join = std::move(c5_worker_thread_);
    }
    c5_worker_cv_.notify_all();
    if (to_join.joinable()) {
        to_join.join();
    }
    {
        std::lock_guard<std::mutex> clk(c5_worker_mu_);
        c5_worker_stop_ = false;
    }
}

void CameraSessionCore::c5WorkerLoop() {
    for (;;) {
        RawImage raw_local;
        SensorProfile prof_local;
        std::shared_ptr<AiPhotoEngine> ai_local;
        uint64_t seq_local = 0ULL;
        {
            std::unique_lock<std::mutex> clk(c5_worker_mu_);
            c5_worker_cv_.wait(clk, [this]() { return c5_worker_stop_ || c5_worker_pending_; });
            if (c5_worker_stop_) {
                return;
            }
            raw_local = std::move(c5_job_raw_);
            prof_local = c5_job_profile_;
            ai_local = std::move(c5_job_ai_);
            seq_local = c5_job_seq_;
            c5_worker_pending_ = false;
            c5_worker_busy_ = true;
        }
        std::array<float, 3> ai_wb{};
        float ai_cct = 5200.0f;
        const bool ok =
            ai_local && raw_local.valid() &&
            ai_local->estimateNeuralAwb(raw_local, prof_local, &ai_wb, &ai_cct).ok();
        {
            std::lock_guard<std::mutex> clk(c5_worker_mu_);
            if (ok && !c5_worker_stop_) {
                c5_result_wb_ = ai_wb;
                c5_result_cct_ = ai_cct;
                c5_result_seq_ = seq_local;
                c5_result_ready_ = true;
            }
            c5_worker_busy_ = false;
        }
    }
}

void CameraSessionCore::close() {
    flush_flag_->store(true, std::memory_order_release);
    std::lock_guard<std::mutex> lock(mu_);
    stopC5Worker();
    stopImuPollingLocked();
    stopOisPollingLocked();
    eis_active_ = false;
    if (state_ == SessionState::Closed) {
        return;
    }
    if (torch_active_) {
        if (auto flash = std::dynamic_pointer_cast<IFlashDriver>(backend_)) {
            (void)flash->setTorch(false);
        }
        torch_active_ = false;
    }
    if (ois_) {
        (void)ois_->setMode(OisRequestMode::Off);
    }
    zsl_.clear();
    waitForDeferredBorrowedRelease();
    cached_video_stats_ = {};
    gpu_prev_stats_ = {};
    gpu_prev_exp_ns_ = 10000000ULL;
    gpu_prev_gain_ = 1.0f;
    gpu_prev_stats_valid_ = false;
    gpu_prev_stats_has_sharpness_ = false;
    last_3a_converged_ = false;
    last_ae_state_ = AeState::Inactive;
    last_af_state_ = AfState::Inactive;
    pdaf_skip_ctr_ = 0U;
    last_pdaf_res_ = {};
    gpu_3a_dispatch_ctr_ = 0U;
    flicker_frame_ctr_ = 0U;
    smooth_video_backlit_k_ = 0.0f;
    smooth_ae_gain_ = 0.0f;
    video_stats_skip_ctr_ = 0U;
    if (vk_isp_) {
        vk_isp_->clearImportedDmabufs();
    }
    if (backend_) {
        backend_->close();
    }
    if (vk_isp_) {
        vk_isp_->releaseVideoBuffers();
        vk_isp_->releaseStillBuffers();
    }
    zsl_.clear();
    if (frame_pool_) {
        frame_pool_->clear();
    }
    frame_pool_ = std::make_shared<FramePoolState>();
    streams_.clear();
    state_ = SessionState::Closed;
}

std::shared_ptr<CapturedFrame> CameraSessionCore::acquireFrame() {
    std::unique_ptr<CapturedFrame> raw_ptr;
    if (frame_pool_) {
        std::lock_guard<std::mutex> lock(frame_pool_->mu);
        if (!frame_pool_->free_list.empty()) {
            raw_ptr = std::move(frame_pool_->free_list.back());
            frame_pool_->free_list.pop_back();
        }
    }
    if (!raw_ptr) {
        raw_ptr = std::make_unique<CapturedFrame>();
    } else {
        raw_ptr->sequence = 0;
        raw_ptr->sof_boottime_ns = 0;
        raw_ptr->mode_id = 0;
        raw_ptr->vcm_code = 240;
        raw_ptr->exposure_ns = 10000000ULL;
        raw_ptr->analog_gain = 1.0f;
        raw_ptr->raw.width = 0;
        raw_ptr->raw.height = 0;
        raw_ptr->raw.sensor_full_width = 0;
        raw_ptr->raw.sensor_full_height = 0;
        raw_ptr->raw.sensor_crop_x = 0;
        raw_ptr->raw.sensor_crop_y = 0;
        raw_ptr->raw.bit_depth = 10;
        raw_ptr->raw.cfa = CfaPattern::Rggb;
        raw_ptr->raw.is_quad_bayer = false;
        raw_ptr->raw.black_level = {64.0f, 64.0f, 64.0f, 64.0f};
        raw_ptr->raw.white_level = 1023.0f;
        raw_ptr->raw.packed_stride_bytes = 0;
        raw_ptr->raw.packed_is_mtk_raw10 = false;
        raw_ptr->raw.pixels.clear();
        raw_ptr->raw.releaseBorrowed();
        raw_ptr->pdaf = {};
        raw_ptr->accel_mps2 = {0.0f, 9.81f, 0.0f};
        raw_ptr->gyro_rps = {0.0f, 0.0f, 0.0f};
    }
    std::weak_ptr<FramePoolState> weak_pool = frame_pool_;
    return std::shared_ptr<CapturedFrame>(raw_ptr.release(), [weak_pool](CapturedFrame* p) {
        if (!p) {
            return;
        }
        p->raw.releaseBorrowed();
        constexpr size_t kMaxPooledPackedBytes = 24U * 1024U * 1024U;
        if (auto pool = weak_pool.lock()) {
            if (p->raw.packed_raw10.capacity() <= kMaxPooledPackedBytes) {
                std::lock_guard<std::mutex> lock(pool->mu);
                if (pool->free_list.size() < pool->max_pooled) {
                    p->raw.pixels.clear();
                    p->raw.pixels.shrink_to_fit();
                    p->raw.packed_raw10.clear();
                    p->raw.packed_raw10.shrink_to_fit();
                    p->pdaf = {};
                    pool->free_list.emplace_back(p);
                    return;
                }
            }
        }
        delete p;
    });
}

void CameraSessionCore::closeWarm() {
    flush_flag_->store(true, std::memory_order_release);
    std::lock_guard<std::mutex> lock(mu_);
    stopC5Worker();
    stopImuPollingLocked();
    stopOisPollingLocked();
    eis_active_ = false;
    if (state_ == SessionState::Closed) {
        return;
    }
    if (torch_active_) {
        if (auto flash = std::dynamic_pointer_cast<IFlashDriver>(backend_)) {
            (void)flash->setTorch(false);
        }
        torch_active_ = false;
    }
    if (ois_) {
        (void)ois_->setMode(OisRequestMode::Center);
    }
    zsl_.clear();
    waitForDeferredBorrowedRelease();
    cached_video_stats_ = {};
    gpu_prev_stats_ = {};
    gpu_prev_exp_ns_ = 10000000ULL;
    gpu_prev_gain_ = 1.0f;
    gpu_prev_stats_valid_ = false;
    gpu_prev_stats_has_sharpness_ = false;
    last_3a_converged_ = false;
    last_ae_state_ = AeState::Inactive;
    last_af_state_ = AfState::Inactive;
    pdaf_skip_ctr_ = 0U;
    last_pdaf_res_ = {};
    gpu_3a_dispatch_ctr_ = 0U;
    flicker_frame_ctr_ = 0U;
    smooth_video_backlit_k_ = 0.0f;
    smooth_ae_gain_ = 0.0f;
    video_stats_skip_ctr_ = 0U;
    if (vk_isp_) {
        vk_isp_->clearImportedDmabufs();
        vk_isp_->releaseStillBuffers();
    }
    if (auto v4l2 = std::dynamic_pointer_cast<V4l2CaptureBackend>(backend_)) {
        if (!v4l2->enterWarmStandby().ok()) {
            v4l2->closeNow();
        }
    } else if (backend_) {
        backend_->close();
    }
    zsl_.clear();
    if (frame_pool_) {
        frame_pool_->clear();
    }
    frame_pool_ = std::make_shared<FramePoolState>();
    streams_.clear();
    state_ = SessionState::Closed;
}

void CameraSessionCore::setOisDriver(std::shared_ptr<IOisDriver> ois) {
    std::lock_guard<std::mutex> lock(mu_);
    stopOisPollingLocked();
    ois_ = std::move(ois);
}

void CameraSessionCore::startOisPollingLocked() {
    auto ois_ctrl = std::dynamic_pointer_cast<OisController>(ois_);
    if (!ois_ctrl || !ois_ctrl->isAvailable()) {
        return;
    }
    if (ois_ctrl->startPolling(100U).ok()) {
        ois_polling_owned_ = true;
    }
}

void CameraSessionCore::stopOisPollingLocked() {
    if (ois_polling_owned_) {
        if (auto ois_ctrl = std::dynamic_pointer_cast<OisController>(ois_)) {
            ois_ctrl->stopPolling();
        }
        ois_polling_owned_ = false;
    }
}

void CameraSessionCore::resetEisStateLocked() {
    {
        std::lock_guard<std::mutex> elock(eis_mu_);
        const VideoEisConfig cfg = eis_.config();
        eis_.reset(cfg);
    }
    has_external_imu_.store(false, std::memory_order_release);
}

void CameraSessionCore::startImuPollingLocked(uint32_t target_hz) {
    if (!imu_ || !imu_->isAvailable()) {
        return;
    }
    const int32_t rear_orient = profile_.flip_hinge.rear_orientation;
    Status st = imu_->startPolling(target_hz, [this, rear_orient](const ImuGyroSample& dev_sample) {
        ImuGyroSample cam_sample;
        cam_sample.timestamp_ns = dev_sample.timestamp_ns;
        cam_sample.angular_vel_rps =
            HfImuPoller::rotateDeviceGyroToCameraFrame(dev_sample.angular_vel_rps, rear_orient);
        pushGyroSample(cam_sample);
    });
    if (st.ok()) {
        imu_polling_owned_ = true;
        imu_polling_hz_ = target_hz;
    } else {
        imu_polling_owned_ = false;
        imu_polling_hz_ = 0U;
    }
}

void CameraSessionCore::stopImuPollingLocked() {
    if (imu_polling_owned_) {
        if (imu_) {
            imu_->stopPolling();
        }
        imu_polling_owned_ = false;
        imu_polling_hz_ = 0U;
    }
}

void CameraSessionCore::setImuGyroDriver(std::shared_ptr<IImuGyroDriver> imu) {
    std::lock_guard<std::mutex> lock(mu_);
    stopImuPollingLocked();
    imu_ = std::move(imu);
}

void CameraSessionCore::updateAeSeedFromVideoLocked() {
    if (!vk_isp_) {
        return;
    }
    const float gain = vk_isp_->lastVideoAeGain();
    if (!std::isfinite(gain) || gain <= 0.1f) {
        return;
    }
    smooth_ae_gain_ =
        (smooth_ae_gain_ > 0.1f) ? (0.85f * smooth_ae_gain_ + 0.15f * gain) : gain;
}

void CameraSessionCore::ensureAiEngineLocked() {
    if (ai_engine_) {
        return;
    }
    auto ai = std::make_shared<AiPhotoEngine>();
    AiPhotoConfig aicfg;
    aicfg.enable_selfie_mask = true;
    if (allowWritableAiOverride()) {
        (void)AiPhotoConfig::loadJsonOverride("/data/vendor/camera/mindone/ai_override.json",
                                             &aicfg);
    }
    if (!ai->initialize(aicfg).ok()) {
        return;
    }
    ai_engine_ = std::move(ai);
}

void CameraSessionCore::setAiEngine(std::shared_ptr<AiPhotoEngine> ai) {
    std::lock_guard<std::mutex> lock(mu_);
    ai_engine_ = std::move(ai);
}

void CameraSessionCore::setAiEngineIfUnset(std::shared_ptr<AiPhotoEngine> ai) {
    std::lock_guard<std::mutex> lock(mu_);
    if (!ai_engine_) {
        ai_engine_ = std::move(ai);
    }
}

void CameraSessionCore::setWarmThreeASeed(const WarmThreeASeed& seed) {
    std::lock_guard<std::mutex> lock(mu_);
    warm_seed_ = seed;
}

WarmThreeASeed CameraSessionCore::warmThreeASeed() const {
    std::lock_guard<std::mutex> lock(mu_);
    WarmThreeASeed seed;
    seed.valid = has_3a_state_;
    seed.exposure_ns = last_applied_exp_ns_;
    seed.analog_gain = last_applied_gain_;
    seed.wb_gains = last_wb_gains_;
    seed.estimated_cct = last_estimated_cct_;
    seed.active_antiflicker_hz = last_active_antiflicker_hz_;
    return seed;
}

void CameraSessionCore::setDefaultLookPreset(const LookPreset& look) {
    std::lock_guard<std::mutex> lock(mu_);
    default_look_ = look;
    has_default_look_ = true;
    default_look_loaded_ = true;
}

void CameraSessionCore::clearDefaultLookPreset() {
    std::lock_guard<std::mutex> lock(mu_);
    default_look_ = {};
    has_default_look_ = false;
    default_look_loaded_ = true;
}

Status CameraSessionCore::loadDefaultLookPresetFromDir(const std::string& looks_dir,
                                                       const std::string& look_name) {
    LookPreset loaded;
    Status st = loadLookPresetFromDirectory(looks_dir, look_name, &loaded);
    if (!st.ok()) {
        return st;
    }
    std::lock_guard<std::mutex> lock(mu_);
    default_look_ = std::move(loaded);
    has_default_look_ = true;
    default_look_loaded_ = true;
    return Status::Ok();
}

CameraProviderCore::CameraProviderCore(SensorRegistry registry,
                                       std::shared_ptr<ICaptureBackend> backend)
    : registry_(std::move(registry)), backend_(std::move(backend)) {
    const auto ids = registry_.listIds();
    uint32_t next_id = 0;
    for (const auto& sid : ids) {
        const SensorProfile* prof = registry_.find(sid);
        if (!prof) continue;
        LogicalCameraInfo rear;
        rear.camera_id = std::to_string(next_id++);
        rear.sensor_id = sid;
        rear.facing_front = false;
        rear.orientation_deg = prof->flip_hinge.rear_orientation;
        rear.exclusive_flip_pair = prof->flip_hinge.has_flip_hinge;
        cameras_.emplace(rear.camera_id, rear);

        if (prof->flip_hinge.has_flip_hinge) {
            LogicalCameraInfo front;
            front.camera_id = std::to_string(next_id++);
            front.sensor_id = sid;
            front.facing_front = true;
            front.orientation_deg = prof->flip_hinge.front_orientation;
            front.exclusive_flip_pair = true;
            cameras_.emplace(front.camera_id, front);
        }
    }
}

CameraProviderCore::~CameraProviderCore() {
    if (look_prewarm_thread_.joinable()) {
        look_prewarm_thread_.join();
    }
    detachHallFlipMonitor();
    {
        std::lock_guard<std::mutex> slk(standby_mu_);
        standby_stop_ = true;
        standby_active_ = false;
    }
    standby_cv_.notify_all();
    if (standby_worker_.joinable()) {
        standby_worker_.join();
    }
    flushWarmStandby();
}

void CameraProviderCore::setWarmStandbyMs(uint32_t ms) {
    std::lock_guard<std::mutex> llock(lifecycle_mu_);
    {
        std::lock_guard<std::mutex> slk(standby_mu_);
        warm_standby_ms_ = ms;
    }
    if (ms == 0U) {
        flushWarmStandbyLocked();
    }
}

bool CameraProviderCore::isWarmStandby() const {
    std::lock_guard<std::mutex> slk(standby_mu_);
    return standby_active_;
}

void CameraProviderCore::cancelWarmStandby() {
    std::lock_guard<std::mutex> slk(standby_mu_);
    standby_active_ = false;
    standby_cv_.notify_all();
}

void CameraProviderCore::armWarmStandbyLocked() {
    bool disabled = false;
    {
        std::lock_guard<std::mutex> slk(standby_mu_);
        if (warm_standby_ms_ == 0U || standby_stop_) {
            disabled = true;
        } else {
            if (!standby_worker_.joinable()) {
                standby_worker_ = std::thread(&CameraProviderCore::standbyLoop, this);
            }
            standby_deadline_ =
                std::chrono::steady_clock::now() + std::chrono::milliseconds(warm_standby_ms_);
            standby_active_ = true;
            standby_cv_.notify_all();
        }
    }
    if (disabled) {
        flushWarmStandbyLocked();
    }
}

void CameraProviderCore::flushWarmStandbyLocked() {
    std::shared_ptr<ICaptureBackend> backend_copy;
    std::shared_ptr<IOisDriver> ois_copy;
    std::shared_ptr<IIspPipeline> isp_copy;
    bool has_active = false;
    {
        std::lock_guard<std::mutex> lock(sessions_mu_);
        backend_copy = backend_;
        ois_copy = ois_;
        isp_copy = isp_;
        has_active = !active_sessions_.empty();
        if (!has_active) {
            warm_3a_seed_ = {};
        }
    }
    if (!has_active) {
        if (auto v4l2 = std::dynamic_pointer_cast<V4l2CaptureBackend>(backend_copy)) {
            if (v4l2->isWarmStandby()) {
                v4l2->closeNow();
            }
        }
        if (auto vk = std::dynamic_pointer_cast<gpu::VulkanIspPipeline>(isp_copy)) {
            vk->releaseVideoBuffers();
            vk->releaseStillBuffers();
        }
        if (ois_copy) {
            (void)ois_copy->setMode(OisRequestMode::Off);
        }
    }
    cancelWarmStandby();
}

void CameraProviderCore::flushWarmStandby() {
    std::lock_guard<std::mutex> llock(lifecycle_mu_);
    flushWarmStandbyLocked();
}

void CameraProviderCore::prewarmEeprom() {
    std::shared_ptr<ICaptureBackend> backend_copy;
    std::vector<std::pair<std::string, SensorProfile>> targets;
    {
        std::lock_guard<std::mutex> lock(sessions_mu_);
        backend_copy = backend_;
        for (const auto& sid : registry_.listIds()) {
            if (cached_eeprom_profiles_.find(sid) != cached_eeprom_profiles_.end()) {
                continue;
            }
            if (const SensorProfile* prof = registry_.find(sid)) {
                targets.emplace_back(sid, *prof);
            }
        }
    }
    if (targets.empty()) {
        return;
    }
    auto v4l2 = std::dynamic_pointer_cast<V4l2CaptureBackend>(backend_copy);
    if (!v4l2) {
        return;
    }
    std::vector<uint8_t> ee_blob;
    if (!v4l2->readEeprom(0U, 8192U, &ee_blob).ok() || ee_blob.empty()) {
        return;
    }
    Imx766EepromData ee{};
    if (!parseImx766Eeprom(ee_blob, &ee).ok()) {
        return;
    }
    bool updated_eeprom = false;
    {
        std::lock_guard<std::mutex> lock(sessions_mu_);
        for (auto& kv : targets) {
            if (cached_eeprom_profiles_.find(kv.first) == cached_eeprom_profiles_.end()) {
                applyImx766EepromToProfile(ee, &kv.second, true);
                cached_eeprom_profiles_.emplace(kv.first, std::move(kv.second));
                updated_eeprom = true;
            }
        }
    }
    if (updated_eeprom) {
        chars_version_.fetch_add(1ULL, std::memory_order_acq_rel);
    }
}

void CameraProviderCore::prewarmDefaultLook() {
    const std::string desired_look_name = resolveDefaultLookName();
    {
        std::lock_guard<std::mutex> lock(sessions_mu_);
        if (default_look_explicit_ ||
            (default_look_loaded_ && default_look_name_ == desired_look_name)) {
            return;
        }
    }
    LookPreset disk_look;
    const bool loaded_ok =
        loadLookPresetFromDirectory("/vendor/etc/camera/mindone/looks", desired_look_name,
                                    &disk_look)
            .ok() ||
        (desired_look_name != "natural" &&
         loadLookPresetFromDirectory("/vendor/etc/camera/mindone/looks", "natural", &disk_look)
             .ok());
    std::vector<std::shared_ptr<CameraSessionCore>> sessions;
    LookPreset handoff_look;
    bool handoff_valid = false;
    {
        std::lock_guard<std::mutex> lock(sessions_mu_);
        if (!default_look_explicit_) {
            if (loaded_ok) {
                default_look_ = std::move(disk_look);
                has_default_look_ = true;
                handoff_look = default_look_;
                handoff_valid = true;
            } else {
                default_look_ = {};
                has_default_look_ = false;
            }
            default_look_name_ = desired_look_name;
            default_look_loaded_ = true;
            sessions.reserve(active_sessions_.size());
            for (const auto& kv : active_sessions_) {
                if (auto s = kv.second.lock()) {
                    sessions.push_back(std::move(s));
                }
            }
        }
    }
    if (handoff_valid) {
        for (const auto& s : sessions) {
            s->setDefaultLookPreset(handoff_look);
        }
    }
}

void CameraProviderCore::standbyLoop() {
    for (;;) {
        std::chrono::steady_clock::time_point deadline;
        {
            std::unique_lock<std::mutex> slk(standby_mu_);
            standby_cv_.wait(slk, [&]() { return standby_stop_ || standby_active_; });
            if (standby_stop_) {
                return;
            }
            deadline = standby_deadline_;
            standby_cv_.wait_until(slk, deadline, [&]() {
                return standby_stop_ || !standby_active_ || standby_deadline_ != deadline;
            });
            if (standby_stop_) {
                return;
            }
            if (!standby_active_ || std::chrono::steady_clock::now() < standby_deadline_) {
                continue;
            }
        }
        std::lock_guard<std::mutex> llock(lifecycle_mu_);
        {
            std::lock_guard<std::mutex> slk(standby_mu_);
            if (standby_stop_ || !standby_active_ ||
                std::chrono::steady_clock::now() < standby_deadline_) {
                continue;
            }
        }
        flushWarmStandbyLocked();
    }
}

std::vector<std::string> CameraProviderCore::getCameraIdList() const {
    std::vector<std::string> ids;
    ids.reserve(cameras_.size());
    for (const auto& kv : cameras_) {
        ids.push_back(kv.first);
    }
    std::sort(ids.begin(), ids.end());
    return ids;
}

Status CameraProviderCore::getCharacteristics(const std::string& camera_id,
                                              StaticCameraCharacteristics* out_chars) const {
    if (!out_chars) {
        return Status::Error(ErrorCode::InvalidArgument, "out_chars is null");
    }
    auto it = cameras_.find(camera_id);
    if (it == cameras_.end()) {
        return Status::Error(ErrorCode::NotFound, "unknown camera id: " + camera_id);
    }
    const SensorProfile* base_prof = registry_.find(it->second.sensor_id);
    if (!base_prof) {
        return Status::Error(ErrorCode::NotFound, "sensor profile missing");
    }
    SensorProfile effective_prof = *base_prof;
    std::shared_ptr<AiPhotoEngine> ai_copy;
    {
        std::lock_guard<std::mutex> lock(sessions_mu_);
        auto ee_it = cached_eeprom_profiles_.find(it->second.sensor_id);
        if (ee_it != cached_eeprom_profiles_.end()) {
            effective_prof = ee_it->second;
        }
        ai_copy = ai_engine_;
    }
    StaticCameraCharacteristics built = StaticMetadataBuilder::build(effective_prof, it->second);
    if (base_prof->default_lsc.grid_w >= 2U && base_prof->default_lsc.grid_h >= 2U) {
        built.lsc_map_width = base_prof->default_lsc.grid_w;
        built.lsc_map_height = base_prof->default_lsc.grid_h;
    }
    bool portrait_supported = true;
    if (ai_copy) {
        portrait_supported =
            ai_copy->config().enable_selfie_mask && ai_copy->stats().selfie_loaded;
    } else {
#if defined(__ANDROID__)
        portrait_supported =
            (::access("/vendor/etc/camera/mindone/models/selfie_segmenter_fp16.mnn", R_OK) == 0);
#endif
    }
    if (!portrait_supported) {
        built.available_scene_modes.erase(
            std::remove(built.available_scene_modes.begin(), built.available_scene_modes.end(), 3U),
            built.available_scene_modes.end());
    }
    *out_chars = std::move(built);
    return Status::Ok();
}

void CameraProviderCore::setOisDriver(std::shared_ptr<IOisDriver> ois) {
    std::lock_guard<std::mutex> lock(sessions_mu_);
    ois_ = std::move(ois);
}

std::shared_ptr<IOisDriver> CameraProviderCore::oisDriver() const {
    std::lock_guard<std::mutex> lock(sessions_mu_);
    return ois_;
}

void CameraProviderCore::setImuGyroDriver(std::shared_ptr<IImuGyroDriver> imu) {
    std::lock_guard<std::mutex> lock(sessions_mu_);
    imu_ = std::move(imu);
}

std::shared_ptr<IImuGyroDriver> CameraProviderCore::imuGyroDriver() const {
    std::lock_guard<std::mutex> lock(sessions_mu_);
    return imu_;
}

void CameraProviderCore::setIspPipeline(std::shared_ptr<IIspPipeline> isp) {
    std::lock_guard<std::mutex> lock(sessions_mu_);
    isp_ = std::move(isp);
}

void CameraProviderCore::setAiEngine(std::shared_ptr<AiPhotoEngine> ai) {
    std::vector<std::shared_ptr<CameraSessionCore>> sessions;
    {
        std::lock_guard<std::mutex> lock(sessions_mu_);
        ai_engine_ = ai;
        sessions.reserve(active_sessions_.size());
        for (const auto& kv : active_sessions_) {
            if (auto s = kv.second.lock()) {
                sessions.push_back(std::move(s));
            }
        }
    }
    chars_version_.fetch_add(1ULL, std::memory_order_acq_rel);
    if (ai) {
        for (const auto& s : sessions) {
            s->setAiEngineIfUnset(ai);
        }
    }
}

std::shared_ptr<AiPhotoEngine> CameraProviderCore::aiEngine() const {
    std::lock_guard<std::mutex> lock(sessions_mu_);
    return ai_engine_;
}

void CameraProviderCore::prewarmAiEngine() {
    if (ai_prewarm_started_.exchange(true, std::memory_order_acq_rel)) {
        return;
    }
    {
        std::lock_guard<std::mutex> lock(sessions_mu_);
        if (ai_engine_) {
            return;
        }
    }
    auto ai = std::make_shared<AiPhotoEngine>();
    AiPhotoConfig aicfg;
    aicfg.enable_selfie_mask = true;
    if (allowWritableAiOverride()) {
        (void)AiPhotoConfig::loadJsonOverride(
            "/data/vendor/camera/mindone/ai_override.json", &aicfg);
    }
    (void)ai->initialize(aicfg);
    std::vector<std::shared_ptr<CameraSessionCore>> sessions;
    std::shared_ptr<AiPhotoEngine> handoff;
    bool installed = false;
    {
        std::lock_guard<std::mutex> lock(sessions_mu_);
        if (!ai_engine_) {
            ai_engine_ = ai;
            installed = true;
        }
        handoff = ai_engine_;
        sessions.reserve(active_sessions_.size());
        for (const auto& kv : active_sessions_) {
            if (auto s = kv.second.lock()) {
                sessions.push_back(std::move(s));
            }
        }
    }
    if (installed) {
        chars_version_.fetch_add(1ULL, std::memory_order_acq_rel);
    }
    if (handoff) {
        for (const auto& s : sessions) {
            s->setAiEngineIfUnset(handoff);
        }
    }
}

void CameraProviderCore::setDefaultLookPreset(const LookPreset& look) {
    std::lock_guard<std::mutex> lock(sessions_mu_);
    default_look_ = look;
    default_look_name_ = look.name;
    has_default_look_ = true;
    default_look_loaded_ = true;
    default_look_explicit_ = true;
}

void CameraProviderCore::clearDefaultLookPreset() {
    std::lock_guard<std::mutex> lock(sessions_mu_);
    default_look_ = {};
    default_look_name_.clear();
    has_default_look_ = false;
    default_look_loaded_ = true;
    default_look_explicit_ = true;
}

Status CameraProviderCore::loadDefaultLookPresetFromDir(const std::string& looks_dir,
                                                        const std::string& look_name) {
    LookPreset loaded;
    Status st = loadLookPresetFromDirectory(looks_dir, look_name, &loaded);
    if (!st.ok()) {
        return st;
    }
    std::lock_guard<std::mutex> lock(sessions_mu_);
    default_look_ = std::move(loaded);
    default_look_name_ = default_look_.name;
    has_default_look_ = true;
    default_look_loaded_ = true;
    default_look_explicit_ = true;
    return Status::Ok();
}

std::shared_ptr<IIspPipeline> CameraProviderCore::ispPipeline() const {
    std::lock_guard<std::mutex> lock(sessions_mu_);
    return isp_;
}

void CameraProviderCore::setPresenceCallback(PresenceCallback cb) {
    const bool has_cb = static_cast<bool>(cb);
    std::shared_ptr<HallFlipMonitor> mon;
    {
        std::lock_guard<std::mutex> lock(sessions_mu_);
        presence_cb_ = std::move(cb);
        mon = hall_monitor_;
    }
    if (has_cb && mon) {
        mon->attach();
    }
}

void CameraProviderCore::setTorchCallback(TorchCallback cb) {
    std::lock_guard<std::mutex> lock(sessions_mu_);
    torch_cb_ = std::move(cb);
}

void CameraProviderCore::notifyTorchStatus(const std::string& camera_id, TorchModeState state) {
    TorchCallback cb;
    {
        std::lock_guard<std::mutex> lock(sessions_mu_);
        cb = torch_cb_;
    }
    if (cb) {
        cb(camera_id, state);
    }
}

bool CameraProviderCore::attachHallFlipMonitor(const std::string& hall_sysfs_path) {
    detachHallFlipMonitor();
    HallFlipMonitor::Hooks hooks;
    hooks.on_camera_leaving = [this](const std::string& leaving_id) {
        handleCameraLeaving(leaving_id);
    };
    hooks.on_presence_changed = [this](const std::string& cam_id, bool present) {
        handlePresenceChanged(cam_id, present);
    };
    std::shared_ptr<HallFlipMonitor> mon =
        HallFlipMonitor::create(hall_sysfs_path, &arbiter_, std::move(hooks));
    std::shared_ptr<HallFlipMonitor> prev;
    {
        std::lock_guard<std::mutex> lock(sessions_mu_);
        prev = std::move(hall_monitor_);
        hall_monitor_ = mon;
    }
    if (prev) {
        prev->stop();
    }
    return mon != nullptr;
}

bool CameraProviderCore::attachHallFlipMonitorWithFd(int notify_fd,
                                                     const std::string& hall_sysfs_path) {
    detachHallFlipMonitor();
    HallFlipMonitor::Hooks hooks;
    hooks.on_camera_leaving = [this](const std::string& leaving_id) {
        handleCameraLeaving(leaving_id);
    };
    hooks.on_presence_changed = [this](const std::string& cam_id, bool present) {
        handlePresenceChanged(cam_id, present);
    };
    std::shared_ptr<HallFlipMonitor> mon =
        HallFlipMonitor::createWithFd(notify_fd, hall_sysfs_path, &arbiter_, std::move(hooks));
    std::shared_ptr<HallFlipMonitor> prev;
    {
        std::lock_guard<std::mutex> lock(sessions_mu_);
        prev = std::move(hall_monitor_);
        hall_monitor_ = mon;
    }
    if (prev) {
        prev->stop();
    }
    return mon != nullptr;
}

void CameraProviderCore::detachHallFlipMonitor() {
    std::shared_ptr<HallFlipMonitor> mon;
    {
        std::lock_guard<std::mutex> lock(sessions_mu_);
        mon = std::move(hall_monitor_);
    }
    if (mon) {
        mon->stop();
    }
}

bool CameraProviderCore::isCameraPresent(const std::string& camera_id) const {
    if (cameras_.find(camera_id) == cameras_.end()) {
        return false;
    }
    return arbiter_.isCameraPresent(camera_id);
}

std::string CameraProviderCore::activeHallCameraId() const {
    std::shared_ptr<HallFlipMonitor> mon;
    {
        std::lock_guard<std::mutex> lock(sessions_mu_);
        mon = hall_monitor_;
    }
    return mon ? mon->activeCameraId() : std::string{};
}

Status CameraProviderCore::setTorchMode(const std::string& camera_id, bool enable) {
    auto it = cameras_.find(camera_id);
    if (it == cameras_.end()) {
        return Status::Error(ErrorCode::NotFound, "unknown camera id: " + camera_id);
    }
    {
        std::lock_guard<std::mutex> llock(lifecycle_mu_);
        if (!arbiter_.isCameraPresent(camera_id)) {
            return Status::Error(ErrorCode::Disconnected, "camera faces away");
        }
        flushWarmStandbyLocked();
        std::shared_ptr<ICaptureBackend> backend_copy;
        {
            std::lock_guard<std::mutex> lock(sessions_mu_);
            if (!active_sessions_.empty() || !arbiter_.activeOwner().empty()) {
                return Status::Error(ErrorCode::Busy, "camera in use");
            }
            if (!backend_) {
                backend_ = createDefaultCaptureBackend();
            }
            backend_copy = backend_;
        }
        auto flash = std::dynamic_pointer_cast<IFlashDriver>(backend_copy);
        if (!flash) {
            return Status::Error(ErrorCode::UnsupportedFormat, "flash driver unavailable");
        }
        Status st = flash->setTorch(enable);
        if (!st.ok()) {
            return st;
        }
        {
            std::lock_guard<std::mutex> lock(sessions_mu_);
            torch_enabled_ = enable;
            torch_camera_id_ = enable ? camera_id : std::string{};
        }
    }
    notifyTorchStatus(camera_id,
                      enable ? TorchModeState::AvailableOn : TorchModeState::AvailableOff);
    return Status::Ok();
}

bool CameraProviderCore::isTorchOn(const std::string& camera_id) const {
    std::lock_guard<std::mutex> lock(sessions_mu_);
    if (!torch_enabled_) {
        return false;
    }
    return torch_camera_id_.empty() || torch_camera_id_ == camera_id;
}

int32_t CameraProviderCore::getTorchStrengthLevel(const std::string& camera_id) const {
    return isTorchOn(camera_id) ? 1 : 0;
}

bool CameraProviderCore::isStreamCombinationSupported(
    const std::string& camera_id, const std::vector<StreamConfig>& streams) const {
    if (streams.empty() || streams.size() > 5U) {
        return false;
    }
    StaticCameraCharacteristics chars;
    if (!getCharacteristics(camera_id, &chars).ok()) {
        return false;
    }
    uint32_t raw_count = 0;
    uint32_t blob_count = 0;
    uint32_t jpegr_count = 0;
    uint32_t yuv_count = 0;
    for (const auto& s : streams) {
        if (s.max_resolution && !chars.supports_ultra_high_res) {
            return false;
        }
        if (s.dynamic_range_hlg10 && !chars.supports_hlg10) {
            return false;
        }
        const uint32_t max_w =
            s.max_resolution ? chars.max_res_active_array_width : chars.active_array_width;
        const uint32_t max_h =
            s.max_resolution ? chars.max_res_active_array_height : chars.active_array_height;
        if (s.width == 0U || s.height == 0U || s.width > max_w || s.height > max_h) {
            return false;
        }
        if (s.format == StreamFormat::Raw16) {
            raw_count++;
        } else if (s.format == StreamFormat::Blob) {
            blob_count++;
        } else if (s.format == StreamFormat::JpegR) {
            jpegr_count++;
        } else if (s.format == StreamFormat::Ycbcr420888 ||
                   s.format == StreamFormat::ImplementationDefined) {
            if (s.width < 2U || s.height < 2U || (s.width & 1U) != 0U || (s.height & 1U) != 0U) {
                return false;
            }
            yuv_count++;
        } else {
            return false;
        }
    }
    return raw_count <= 1U && blob_count <= 1U && jpegr_count <= 1U && yuv_count <= 3U;
}

void CameraProviderCore::handleCameraLeaving(const std::string& leaving_id) {
    {
        std::lock_guard<std::mutex> llock(lifecycle_mu_);
        std::shared_ptr<CameraSessionCore> session_to_close;
        std::shared_ptr<IOisDriver> ois_copy;
        std::shared_ptr<ICaptureBackend> backend_copy;
        {
            std::lock_guard<std::mutex> lock(sessions_mu_);
            auto it = active_sessions_.find(leaving_id);
            if (it != active_sessions_.end()) {
                session_to_close = it->second.lock();
                active_sessions_.erase(it);
            }
            ois_copy = ois_;
            backend_copy = backend_;
            torch_enabled_ = false;
            torch_camera_id_.clear();
        }
        bool entered_warm = false;
        WarmThreeASeed leaving_seed;
        if (session_to_close) {
            leaving_seed = session_to_close->warmThreeASeed();
            uint32_t standby_ms = 0U;
            {
                std::lock_guard<std::mutex> slk(standby_mu_);
                standby_ms = warm_standby_ms_;
            }
            if (standby_ms > 0U && std::dynamic_pointer_cast<V4l2CaptureBackend>(backend_copy)) {
                session_to_close->closeWarm();
                if (auto v4l2 = std::dynamic_pointer_cast<V4l2CaptureBackend>(backend_copy)) {
                    entered_warm = v4l2->isWarmStandby();
                }
            } else {
                session_to_close->close();
            }
        }
        if (entered_warm && leaving_seed.valid) {
            std::lock_guard<std::mutex> lock(sessions_mu_);
            warm_3a_seed_ = leaving_seed;
            warm_3a_seed_time_ = std::chrono::steady_clock::now();
        }
        bool keep_warm = entered_warm;
        if (!keep_warm) {
            if (auto v4l2 = std::dynamic_pointer_cast<V4l2CaptureBackend>(backend_copy)) {
                keep_warm = v4l2->isWarmStandby();
            }
        }
        if (entered_warm) {
            armWarmStandbyLocked();
        } else if (!keep_warm && ois_copy) {
            (void)ois_copy->setMode(OisRequestMode::Off);
        }
        if (auto flash = std::dynamic_pointer_cast<IFlashDriver>(backend_copy)) {
            (void)flash->setTorch(false);
        }
    }
    notifyTorchStatus(leaving_id, TorchModeState::NotAvailable);
}

void CameraProviderCore::handlePresenceChanged(const std::string& camera_id, bool present) {
    PresenceCallback cb;
    bool busy = false;
    {
        std::lock_guard<std::mutex> lock(sessions_mu_);
        cb = presence_cb_;
        busy = !active_sessions_.empty();
    }
    if (cb) {
        cb(camera_id, present);
    }
    if (!present) {
        notifyTorchStatus(camera_id, TorchModeState::NotAvailable);
    } else if (!busy) {
        notifyTorchStatus(camera_id, TorchModeState::AvailableOff);
    }
}

Status CameraProviderCore::openSession(const std::string& camera_id,
                                       std::shared_ptr<CameraSessionCore>* out_session) {
    if (!out_session) {
        return Status::Error(ErrorCode::InvalidArgument, "out_session is null");
    }
    auto it = cameras_.find(camera_id);
    if (it == cameras_.end()) {
        return Status::Error(ErrorCode::NotFound, "unknown camera id: " + camera_id);
    }
    const SensorProfile* prof = registry_.find(it->second.sensor_id);
    if (!prof) {
        return Status::Error(ErrorCode::NotFound, "sensor profile missing");
    }

    std::shared_ptr<CameraSessionCore> session;
    {
        std::lock_guard<std::mutex> llock(lifecycle_mu_);
        if (it->second.exclusive_flip_pair) {
            if (!arbiter_.isCameraPresent(camera_id)) {
                return Status::Error(ErrorCode::Disconnected, "flip camera faces away");
            }
            if (!arbiter_.acquire(camera_id)) {
                return Status::Error(ErrorCode::Busy, "flip camera physical sensor busy");
            }
        }

        cancelWarmStandby();

        std::shared_ptr<IOisDriver> ois_copy;
        std::shared_ptr<IImuGyroDriver> imu_copy;
        std::shared_ptr<IIspPipeline> isp_copy;
        std::shared_ptr<ICaptureBackend> backend_copy;
        std::shared_ptr<AiPhotoEngine> ai_copy;
        WarmThreeASeed warm_seed_copy;
        bool has_look_copy = false;
        LookPreset look_copy;
        bool need_load_look = false;
        const std::string desired_look_name = resolveDefaultLookName();
        SensorProfile session_profile = *prof;
        bool cached_eeprom = false;
        bool was_torch_on = false;
        {
            std::lock_guard<std::mutex> lock(sessions_mu_);
            need_load_look =
                !default_look_loaded_ ||
                (!default_look_explicit_ && default_look_name_ != desired_look_name);
        }
        if (need_load_look) {
            if (::access("/vendor/etc/camera/mindone/looks", R_OK) != 0) {
                std::lock_guard<std::mutex> lock(sessions_mu_);
                if (!default_look_explicit_) {
                    default_look_ = {};
                    has_default_look_ = false;
                    default_look_name_ = desired_look_name;
                    default_look_loaded_ = true;
                }
            } else if (!look_prewarm_started_.exchange(true, std::memory_order_acq_rel)) {
                if (look_prewarm_thread_.joinable()) {
                    look_prewarm_thread_.join();
                }
                look_prewarm_thread_ = std::thread([this]() {
                    prewarmDefaultLook();
                    look_prewarm_started_.store(false, std::memory_order_release);
                });
            }
        }
        {
            std::lock_guard<std::mutex> lock(sessions_mu_);
            ois_copy = ois_;
            imu_copy = imu_;
            if (!isp_) {
                auto vk = std::make_shared<gpu::VulkanIspPipeline>();
                (void)vk->initialize();
                isp_ = vk;
            }
            isp_copy = isp_;
            ai_copy = ai_engine_;
            has_look_copy = has_default_look_;
            if (has_look_copy) {
                look_copy = default_look_;
            }
            if (warm_3a_seed_.valid) {
                const auto age = std::chrono::steady_clock::now() - warm_3a_seed_time_;
                if (age < std::chrono::seconds(5)) {
                    warm_seed_copy = warm_3a_seed_;
                }
                warm_3a_seed_ = {};
            }
            auto ee_it = cached_eeprom_profiles_.find(it->second.sensor_id);
            if (ee_it != cached_eeprom_profiles_.end()) {
                session_profile = ee_it->second;
                cached_eeprom = true;
            }
            if (!backend_) {
                backend_ = createDefaultCaptureBackend();
            }
            backend_copy = backend_;
            was_torch_on = torch_enabled_;
            torch_enabled_ = false;
            torch_camera_id_.clear();
        }

        if (was_torch_on) {
            if (auto flash = std::dynamic_pointer_cast<IFlashDriver>(backend_copy)) {
                (void)flash->setTorch(false);
            }
        }

        size_t zsl_cap = 3U;
        if (auto v4l2 = std::dynamic_pointer_cast<V4l2CaptureBackend>(backend_copy)) {
            if (v4l2->requestedBufferCount() >= 7U) {
                zsl_cap = 4U;
            }
        }
        session = std::make_shared<CameraSessionCore>(session_profile, it->second,
                                                      std::move(backend_copy), isp_copy, nullptr,
                                                      zsl_cap);
        if (prof->default_lsc.grid_w >= 2U && prof->default_lsc.grid_h >= 2U) {
            session->setAdvertisedLscMapSize(prof->default_lsc.grid_w, prof->default_lsc.grid_h);
        }
        if (ai_copy) {
            session->setAiEngine(ai_copy);
        }
        if (has_look_copy) {
            session->setDefaultLookPreset(look_copy);
        } else {
            session->clearDefaultLookPreset();
        }
        if (warm_seed_copy.valid) {
            session->setWarmThreeASeed(warm_seed_copy);
        }
        if (cached_eeprom) {
            session->setEepromLoaded(true);
        }
        if (ois_copy) {
            session->setOisDriver(ois_copy);
        }
        if (imu_copy) {
            session->setImuGyroDriver(imu_copy);
        }
        Status st = session->open();
        if (!st.ok()) {
            if (it->second.exclusive_flip_pair) {
                arbiter_.release(camera_id);
            }
            flushWarmStandbyLocked();
            return st;
        }
        bool updated_eeprom = false;
        bool late_has_look = false;
        LookPreset late_look;
        std::shared_ptr<AiPhotoEngine> late_ai;
        {
            std::lock_guard<std::mutex> lock(sessions_mu_);
            if (!cached_eeprom && session->eepromLoaded()) {
                cached_eeprom_profiles_[it->second.sensor_id] = session->profileSnapshot();
                updated_eeprom = true;
            }
            if (!has_look_copy && has_default_look_) {
                late_look = default_look_;
                late_has_look = true;
            }
            if (!ai_copy && ai_engine_) {
                late_ai = ai_engine_;
            }
            active_sessions_[camera_id] = session;
        }
        if (late_has_look) {
            session->setDefaultLookPreset(late_look);
        }
        if (late_ai) {
            session->setAiEngineIfUnset(late_ai);
        }
        if (updated_eeprom) {
            chars_version_.fetch_add(1ULL, std::memory_order_acq_rel);
        }
    }
    notifyTorchStatus(camera_id, TorchModeState::NotAvailable);
    *out_session = std::move(session);
    return Status::Ok();
}

void CameraProviderCore::closeSession(const std::string& camera_id) {
    bool notify_avail_off = false;
    {
        std::lock_guard<std::mutex> llock(lifecycle_mu_);
        std::shared_ptr<CameraSessionCore> session_to_close;
        std::shared_ptr<IOisDriver> ois_copy;
        std::shared_ptr<ICaptureBackend> backend_copy;
        bool no_remaining = false;
        {
            std::lock_guard<std::mutex> lock(sessions_mu_);
            auto it = active_sessions_.find(camera_id);
            if (it != active_sessions_.end()) {
                session_to_close = it->second.lock();
                active_sessions_.erase(it);
            }
            ois_copy = ois_;
            backend_copy = backend_;
            no_remaining = active_sessions_.empty();
            if (no_remaining) {
                torch_enabled_ = false;
                torch_camera_id_.clear();
            }
        }
        bool entered_warm = false;
        WarmThreeASeed closing_seed;
        if (session_to_close) {
            closing_seed = session_to_close->warmThreeASeed();
            uint32_t standby_ms = 0U;
            {
                std::lock_guard<std::mutex> slk(standby_mu_);
                standby_ms = warm_standby_ms_;
            }
            if (no_remaining && standby_ms > 0U &&
                std::dynamic_pointer_cast<V4l2CaptureBackend>(backend_copy)) {
                session_to_close->closeWarm();
                if (auto v4l2 = std::dynamic_pointer_cast<V4l2CaptureBackend>(backend_copy)) {
                    entered_warm = v4l2->isWarmStandby();
                }
            } else {
                session_to_close->close();
            }
        }
        if (entered_warm && closing_seed.valid) {
            std::lock_guard<std::mutex> lock(sessions_mu_);
            warm_3a_seed_ = closing_seed;
            warm_3a_seed_time_ = std::chrono::steady_clock::now();
        }
        bool keep_warm = entered_warm;
        if (!keep_warm) {
            if (auto v4l2 = std::dynamic_pointer_cast<V4l2CaptureBackend>(backend_copy)) {
                keep_warm = v4l2->isWarmStandby();
            }
        }
        if (entered_warm) {
            armWarmStandbyLocked();
        } else if (no_remaining && !keep_warm && ois_copy) {
            (void)ois_copy->setMode(OisRequestMode::Off);
        }
        arbiter_.release(camera_id);
        notify_avail_off = no_remaining && arbiter_.isCameraPresent(camera_id);
    }
    if (notify_avail_off) {
        notifyTorchStatus(camera_id, TorchModeState::AvailableOff);
    }
}

}
