/*
 * SPDX-FileCopyrightText: 2026 The LineageOS Project
 * SPDX-License-Identifier: Apache-2.0
 */

#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace mindone::cam {

enum class ErrorCode : int32_t {
    Ok = 0,
    InvalidArgument = -1,
    NotFound = -2,
    IoError = -3,
    UnsupportedFormat = -4,
    Busy = -5,
    InvalidState = -6,
    HardwareError = -7,
    Disconnected = -8,
};

struct Status {
    ErrorCode code = ErrorCode::Ok;
    std::string message;

    bool ok() const { return code == ErrorCode::Ok; }
    static Status Ok() { return {}; }
    static Status Error(ErrorCode c, std::string msg) { return {c, std::move(msg)}; }
};

enum class PixelFormat : uint32_t {
    Raw10MipiPacked = 0,
    Raw16Unpacked = 1,
    RgbFloat32 = 2,
    Rgb8 = 3,
    Nv12 = 4,
    Pdaf2x2Ocl = 5,
};

enum class CfaPattern : uint8_t {
    Rggb = 0,
    Grbg = 1,
    Gbrg = 2,
    Bggr = 3,
};

struct Vec3f {
    float x = 0.0f;
    float y = 0.0f;
    float z = 0.0f;
};

struct Rect {
    uint32_t x = 0;
    uint32_t y = 0;
    uint32_t width = 0;
    uint32_t height = 0;
};

struct Matrix3x3 {
    std::array<float, 9> m = {
        1.0f, 0.0f, 0.0f,
        0.0f, 1.0f, 0.0f,
        0.0f, 0.0f, 1.0f,
    };

    float at(size_t row, size_t col) const { return m[row * 3 + col]; }
    float& at(size_t row, size_t col) { return m[row * 3 + col]; }

    Vec3f mul(const Vec3f& v) const {
        return {
            m[0] * v.x + m[1] * v.y + m[2] * v.z,
            m[3] * v.x + m[4] * v.y + m[5] * v.z,
            m[6] * v.x + m[7] * v.y + m[8] * v.z,
        };
    }
};

struct RawImage {
    uint32_t width = 0;
    uint32_t height = 0;
    uint32_t sensor_full_width = 0;
    uint32_t sensor_full_height = 0;
    uint32_t sensor_crop_x = 0;
    uint32_t sensor_crop_y = 0;
    uint32_t bit_depth = 10;
    CfaPattern cfa = CfaPattern::Rggb;
    bool is_quad_bayer = false;
    std::array<float, 4> black_level = {64.0f, 64.0f, 64.0f, 64.0f};
    float white_level = 1023.0f;
    std::vector<uint16_t> pixels;
    std::vector<uint8_t> packed_raw10;
    uint32_t packed_stride_bytes = 0;
    bool packed_is_mtk_raw10 = false;
    int borrowed_dmabuf_fd = -1;
    uint64_t borrowed_dmabuf_key = 0ULL;
    size_t borrowed_dmabuf_size = 0U;
    const uint8_t* borrowed_mapped_ptr = nullptr;
    std::shared_ptr<void> borrowed_lease;
    bool borrowed_needs_cpu_sync = false;
    std::function<void(int, bool)> borrowed_cpu_sync_fn;

    struct ScopedCpuReadSync {
        const RawImage* raw = nullptr;
        bool active = false;
        explicit ScopedCpuReadSync(const RawImage* r) : raw(r) {
            if (raw && raw->borrowed_needs_cpu_sync && raw->hasBorrowedDmabuf() &&
                raw->borrowed_cpu_sync_fn) {
                raw->borrowed_cpu_sync_fn(raw->borrowed_dmabuf_fd, true);
                active = true;
            }
        }
        ~ScopedCpuReadSync() {
            if (active && raw && raw->borrowed_cpu_sync_fn) {
                raw->borrowed_cpu_sync_fn(raw->borrowed_dmabuf_fd, false);
            }
        }
        ScopedCpuReadSync(const ScopedCpuReadSync&) = delete;
        ScopedCpuReadSync& operator=(const ScopedCpuReadSync&) = delete;
    };

    const uint8_t* packedData() const {
        return borrowed_mapped_ptr ? borrowed_mapped_ptr : packed_raw10.data();
    }

    size_t packedSize() const {
        return borrowed_mapped_ptr ? borrowed_dmabuf_size : packed_raw10.size();
    }

    bool hasBorrowedDmabuf() const {
        return borrowed_dmabuf_fd >= 0 && borrowed_dmabuf_size > 0U &&
               borrowed_mapped_ptr != nullptr && borrowed_lease != nullptr;
    }

    void releaseBorrowed() {
        borrowed_dmabuf_fd = -1;
        borrowed_dmabuf_key = 0ULL;
        borrowed_dmabuf_size = 0U;
        borrowed_mapped_ptr = nullptr;
        borrowed_lease.reset();
        borrowed_needs_cpu_sync = false;
        borrowed_cpu_sync_fn = nullptr;
    }

    bool hasPackedMtkRaw10() const {
        if (!packed_is_mtk_raw10 || width < 4U || height < 4U || (width % 4U) != 0U) {
            return false;
        }
        const size_t min_stride = static_cast<size_t>(width / 4U) * 5U;
        const size_t stride =
            packed_stride_bytes > 0U ? static_cast<size_t>(packed_stride_bytes) : min_stride;
        return stride >= min_stride && packedData() != nullptr &&
               packedSize() >= stride * static_cast<size_t>(height);
    }

    uint16_t samplePixel(uint32_t x, uint32_t y) const {
        if (!pixels.empty()) {
            return pixels[static_cast<size_t>(y) * width + x];
        }
        const size_t min_stride = static_cast<size_t>(width / 4U) * 5U;
        const size_t stride =
            packed_stride_bytes > 0U ? static_cast<size_t>(packed_stride_bytes) : min_stride;
        const uint8_t* row = packedData() + static_cast<size_t>(y) * stride;
        const size_t boff = static_cast<size_t>(x >> 2U) * 5U;
        const uint32_t sub = x & 3U;
        const uint64_t w = static_cast<uint64_t>(row[boff + 0U]) |
                           (static_cast<uint64_t>(row[boff + 1U]) << 8U) |
                           (static_cast<uint64_t>(row[boff + 2U]) << 16U) |
                           (static_cast<uint64_t>(row[boff + 3U]) << 24U) |
                           (static_cast<uint64_t>(row[boff + 4U]) << 32U);
        return static_cast<uint16_t>((w >> (sub * 10U)) & 0x03FFU);
    }

    bool hasUnpackedRaw16() const {
        return width >= 4U && height >= 4U &&
               pixels.size() == static_cast<size_t>(width) * height;
    }

    bool valid() const { return hasUnpackedRaw16() || hasPackedMtkRaw10(); }
};

struct RgbImageF32 {
    uint32_t width = 0;
    uint32_t height = 0;
    std::vector<float> rgb;

    bool valid() const {
        return width > 0 && height > 0 && rgb.size() == static_cast<size_t>(width) * height * 3;
    }
};

struct RgbImageU8 {
    uint32_t width = 0;
    uint32_t height = 0;
    std::vector<uint8_t> rgb;

    bool valid() const {
        return width > 0 && height > 0 && rgb.size() == static_cast<size_t>(width) * height * 3;
    }
};

struct DngMetadata {
    uint32_t width = 0;
    uint32_t height = 0;
    uint32_t bit_depth = 10;
    CfaPattern cfa = CfaPattern::Rggb;
    std::array<float, 4> black_level = {64.0f, 64.0f, 64.0f, 64.0f};
    float white_level = 1023.0f;
    std::array<float, 3> as_shot_neutral = {0.51f, 1.0f, 0.64f};
    Matrix3x3 color_matrix1;
    Matrix3x3 color_matrix2;
    Matrix3x3 forward_matrix1;
    Matrix3x3 forward_matrix2;
    float baseline_exposure = 0.0f;
    float analog_gain = 1.0f;
    uint64_t exposure_ns = 10000000ULL;
    uint32_t iso = 100;
    bool has_color_matrix1 = false;
    bool has_as_shot_neutral = false;
    bool has_gain_map = false;
    uint32_t gain_map_width = 0;
    uint32_t gain_map_height = 0;
    std::vector<float> gain_map_gains;
};

struct IqMetrics {
    float l_p5 = 0.0f;
    float l_p50 = 0.0f;
    float l_p95 = 0.0f;
    float shadow_crush_pct = 0.0f;
    float highlight_clip_pct = 0.0f;
    float highlight_chroma_err = 0.0f;
    float ee_overshoot_pct = 0.0f;
    float hf_mf_shadow_ratio = 0.0f;
    float edge_sharpness = 0.0f;
    float mtf50_proxy = 0.0f;
    float snr_db = 0.0f;
    float mean_r = 0.0f;
    float mean_g = 0.0f;
    float mean_b = 0.0f;
};

inline uint8_t cfaChannelAt(CfaPattern pat, uint32_t x, uint32_t y) {
    static constexpr uint8_t kLut[4][4] = {
        {0, 1, 2, 3},
        {1, 0, 3, 2},
        {2, 3, 0, 1},
        {3, 2, 1, 0},
    };
    return kLut[static_cast<uint8_t>(pat)][((y & 1U) << 1U) | (x & 1U)];
}

inline uint8_t cfaColorAt(CfaPattern pat, uint32_t x, uint32_t y, bool is_quad_bayer) {
    uint32_t cx = is_quad_bayer ? (x >> 1U) : x;
    uint32_t cy = is_quad_bayer ? (y >> 1U) : y;
    uint8_t ch = cfaChannelAt(pat, cx, cy);
    if (ch == 0) return 0;
    if (ch == 3) return 2;
    return 1;
}

}
