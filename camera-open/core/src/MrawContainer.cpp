/*
 * SPDX-FileCopyrightText: 2026 The LineageOS Project
 * SPDX-License-Identifier: Apache-2.0
 */

#include "mindone/cam/MrawContainer.h"
#include "mindone/cam/RawUnpacker.h"

#include <cmath>
#include <cstring>
#include <filesystem>
#include <fstream>

namespace mindone::cam {

namespace {

constexpr uint32_t kMrawMagic = 0x5741524DU;
constexpr uint32_t kMrawVersion = 1U;

template <typename T>
void writePod(std::ofstream& f, const T& val) {
    f.write(reinterpret_cast<const char*>(&val), static_cast<std::streamsize>(sizeof(T)));
}

template <typename T>
bool readPod(std::ifstream& f, T* val) {
    f.read(reinterpret_cast<char*>(val), static_cast<std::streamsize>(sizeof(T)));
    return f.gcount() == static_cast<std::streamsize>(sizeof(T));
}

}

Status writeMrawFile(const std::string& path, const MrawBurstContainer& burst) {
    if (burst.frames.empty()) {
        return Status::Error(ErrorCode::InvalidArgument, "MRAW burst has no frames");
    }
    std::ofstream f(path, std::ios::binary | std::ios::trunc);
    if (!f.is_open()) {
        return Status::Error(ErrorCode::IoError, "failed creating MRAW file: " + path);
    }

    writePod(f, kMrawMagic);
    writePod(f, kMrawVersion);
    uint32_t id_len = static_cast<uint32_t>(burst.sensor_id.size());
    writePod(f, id_len);
    if (id_len > 0) {
        f.write(burst.sensor_id.data(), static_cast<std::streamsize>(id_len));
    }
    uint32_t flags = burst.packed_raw10 ? 1U : 0U;
    uint32_t frame_count = static_cast<uint32_t>(burst.frames.size());
    writePod(f, flags);
    writePod(f, frame_count);

    std::vector<uint8_t> packed;
    for (const auto& rec : burst.frames) {
        if (!rec.raw.hasUnpackedRaw16()) {
            return Status::Error(ErrorCode::InvalidArgument, "invalid frame inside MRAW burst");
        }
        writePod(f, rec.sequence);
        writePod(f, rec.sof_boottime_ns);
        writePod(f, rec.mode_id);
        writePod(f, rec.vcm_code);
        writePod(f, rec.exposure_ns);
        writePod(f, rec.analog_gain);
        writePod(f, rec.sensor_temp_c);
        writePod(f, rec.accel_mps2);
        writePod(f, rec.gyro_rps);
        writePod(f, rec.ois_pos_x_rad);
        writePod(f, rec.ois_pos_y_rad);

        writePod(f, rec.raw.width);
        writePod(f, rec.raw.height);
        writePod(f, rec.raw.sensor_full_width);
        writePod(f, rec.raw.sensor_full_height);
        writePod(f, rec.raw.sensor_crop_x);
        writePod(f, rec.raw.sensor_crop_y);
        writePod(f, rec.raw.bit_depth);
        uint8_t cfa = static_cast<uint8_t>(rec.raw.cfa);
        uint8_t quad = rec.raw.is_quad_bayer ? 1U : 0U;
        writePod(f, cfa);
        writePod(f, quad);
        writePod(f, rec.raw.black_level);
        writePod(f, rec.raw.white_level);

        bool can_pack = burst.packed_raw10 && (rec.raw.width % 4U) == 0 && rec.raw.bit_depth <= 10;
        uint8_t frame_packed = can_pack ? 1U : 0U;
        writePod(f, frame_packed);
        if (can_pack) {
            Status st = packMipiRaw10(rec.raw.pixels.data(), rec.raw.width, rec.raw.height, &packed);
            if (!st.ok()) {
                return st;
            }
            uint64_t nbytes = packed.size();
            writePod(f, nbytes);
            f.write(reinterpret_cast<const char*>(packed.data()),
                    static_cast<std::streamsize>(packed.size()));
        } else {
            uint64_t nbytes = rec.raw.pixels.size() * sizeof(uint16_t);
            writePod(f, nbytes);
            f.write(reinterpret_cast<const char*>(rec.raw.pixels.data()),
                    static_cast<std::streamsize>(nbytes));
        }

        uint32_t pdaf_w = rec.pdaf.valid() ? rec.pdaf.width : 0U;
        uint32_t pdaf_h = rec.pdaf.valid() ? rec.pdaf.height : 0U;
        writePod(f, pdaf_w);
        writePod(f, pdaf_h);
        writePod(f, rec.pdaf.dcc_coeff);
        if (pdaf_w > 0 && pdaf_h > 0) {
            size_t cnt = static_cast<size_t>(pdaf_w) * pdaf_h;
            f.write(reinterpret_cast<const char*>(rec.pdaf.left.data()),
                    static_cast<std::streamsize>(cnt * sizeof(float)));
            f.write(reinterpret_cast<const char*>(rec.pdaf.right.data()),
                    static_cast<std::streamsize>(cnt * sizeof(float)));
        }
    }

    if (!f.good()) {
        return Status::Error(ErrorCode::IoError, "failed writing MRAW file");
    }
    return Status::Ok();
}

Status readMrawFile(const std::string& path, MrawBurstContainer* out_burst) {
    if (!out_burst) {
        return Status::Error(ErrorCode::InvalidArgument, "out_burst is null");
    }
    std::error_code fsz_ec;
    const uint64_t file_size = std::filesystem::file_size(path, fsz_ec);
    if (fsz_ec || file_size < 20ULL) {
        return Status::Error(ErrorCode::NotFound, "failed opening MRAW file: " + path);
    }
    std::ifstream f(path, std::ios::binary);
    if (!f.is_open()) {
        return Status::Error(ErrorCode::NotFound, "failed opening MRAW file: " + path);
    }
    auto remainingBytes = [&]() -> uint64_t {
        std::streampos pos = f.tellg();
        if (pos < 0 || static_cast<uint64_t>(pos) > file_size) {
            return 0ULL;
        }
        return file_size - static_cast<uint64_t>(pos);
    };

    uint32_t magic = 0;
    uint32_t version = 0;
    uint32_t id_len = 0;
    if (!readPod(f, &magic) || !readPod(f, &version) || !readPod(f, &id_len)) {
        return Status::Error(ErrorCode::UnsupportedFormat, "truncated MRAW header");
    }
    if (magic != kMrawMagic || version != kMrawVersion || id_len > 256U) {
        return Status::Error(ErrorCode::UnsupportedFormat, "invalid MRAW header or version");
    }
    MrawBurstContainer burst;
    burst.sensor_id.resize(id_len);
    if (id_len > 0) {
        f.read(burst.sensor_id.data(), static_cast<std::streamsize>(id_len));
        if (f.gcount() != static_cast<std::streamsize>(id_len)) {
            return Status::Error(ErrorCode::IoError, "truncated MRAW sensor id");
        }
    }
    uint32_t flags = 0;
    uint32_t frame_count = 0;
    if (!readPod(f, &flags) || !readPod(f, &frame_count) || frame_count == 0 || frame_count > 64U) {
        return Status::Error(ErrorCode::UnsupportedFormat, "invalid MRAW frame count");
    }
    burst.packed_raw10 = (flags & 1U) != 0;
    burst.frames.resize(frame_count);

    uint64_t total_alloc_bytes = 0ULL;
    constexpr uint64_t kMaxTotalBurstBytes = 1024ULL * 1024ULL * 1024ULL;
    std::vector<uint8_t> packed;
    for (uint32_t i = 0; i < frame_count; ++i) {
        auto& rec = burst.frames[i];
        uint8_t cfa = 0;
        uint8_t quad = 0;
        uint8_t frame_packed = 0;
        uint64_t nbytes = 0;
        if (!readPod(f, &rec.sequence) || !readPod(f, &rec.sof_boottime_ns) ||
            !readPod(f, &rec.mode_id) || !readPod(f, &rec.vcm_code) ||
            !readPod(f, &rec.exposure_ns) || !readPod(f, &rec.analog_gain) ||
            !readPod(f, &rec.sensor_temp_c) || !readPod(f, &rec.accel_mps2) ||
            !readPod(f, &rec.gyro_rps) || !readPod(f, &rec.ois_pos_x_rad) ||
            !readPod(f, &rec.ois_pos_y_rad) || !readPod(f, &rec.raw.width) ||
            !readPod(f, &rec.raw.height) || !readPod(f, &rec.raw.sensor_full_width) ||
            !readPod(f, &rec.raw.sensor_full_height) || !readPod(f, &rec.raw.sensor_crop_x) ||
            !readPod(f, &rec.raw.sensor_crop_y) || !readPod(f, &rec.raw.bit_depth) ||
            !readPod(f, &cfa) || !readPod(f, &quad) || !readPod(f, &rec.raw.black_level) ||
            !readPod(f, &rec.raw.white_level) || !readPod(f, &frame_packed) ||
            !readPod(f, &nbytes)) {
            return Status::Error(ErrorCode::IoError, "truncated MRAW frame header");
        }
        bool meta_finite = std::isfinite(rec.analog_gain) && std::isfinite(rec.sensor_temp_c) &&
                           std::isfinite(rec.ois_pos_x_rad) && std::isfinite(rec.ois_pos_y_rad) &&
                           std::isfinite(rec.raw.white_level) &&
                           std::isfinite(rec.accel_mps2.x) && std::isfinite(rec.accel_mps2.y) &&
                           std::isfinite(rec.accel_mps2.z) && std::isfinite(rec.gyro_rps.x) &&
                           std::isfinite(rec.gyro_rps.y) && std::isfinite(rec.gyro_rps.z);
        for (float v : rec.raw.black_level) meta_finite = meta_finite && std::isfinite(v);
        if (!meta_finite || cfa > 3U || rec.raw.width < 4 || rec.raw.height < 4 ||
            rec.raw.width > 16384U || rec.raw.height > 16384U || rec.raw.white_level <= 0.0f ||
            nbytes > 256ULL * 1024ULL * 1024ULL || nbytes > remainingBytes()) {
            return Status::Error(ErrorCode::UnsupportedFormat, "invalid MRAW frame metadata");
        }
        uint64_t frame_pixel_bytes = static_cast<uint64_t>(rec.raw.width) *
                                     static_cast<uint64_t>(rec.raw.height) * sizeof(uint16_t);
        if (frame_pixel_bytes > kMaxTotalBurstBytes - total_alloc_bytes) {
            return Status::Error(ErrorCode::UnsupportedFormat, "MRAW burst exceeds memory cap");
        }
        total_alloc_bytes += frame_pixel_bytes;
        rec.raw.cfa = static_cast<CfaPattern>(cfa);
        rec.raw.is_quad_bayer = (quad != 0);
        if (frame_packed) {
            packed.resize(static_cast<size_t>(nbytes));
            f.read(reinterpret_cast<char*>(packed.data()), static_cast<std::streamsize>(nbytes));
            if (f.gcount() != static_cast<std::streamsize>(nbytes)) {
                return Status::Error(ErrorCode::IoError, "truncated MRAW packed frame");
            }
            Status st = unpackMipiRaw10(packed.data(), packed.size(), rec.raw.width, rec.raw.height,
                                        0, &rec.raw.pixels);
            if (!st.ok()) {
                return st;
            }
        } else {
            if (nbytes != frame_pixel_bytes) {
                return Status::Error(ErrorCode::UnsupportedFormat, "MRAW frame byte size mismatch");
            }
            rec.raw.pixels.resize(static_cast<size_t>(rec.raw.width) * rec.raw.height);
            f.read(reinterpret_cast<char*>(rec.raw.pixels.data()),
                   static_cast<std::streamsize>(nbytes));
            if (f.gcount() != static_cast<std::streamsize>(nbytes)) {
                return Status::Error(ErrorCode::IoError, "truncated MRAW raw16 frame");
            }
        }

        uint32_t pdaf_w = 0;
        uint32_t pdaf_h = 0;
        if (!readPod(f, &pdaf_w) || !readPod(f, &pdaf_h) || !readPod(f, &rec.pdaf.dcc_coeff)) {
            return Status::Error(ErrorCode::IoError, "truncated MRAW PDAF header");
        }
        if (!std::isfinite(rec.pdaf.dcc_coeff)) {
            return Status::Error(ErrorCode::UnsupportedFormat, "invalid MRAW PDAF dcc_coeff");
        }
        if (pdaf_w > 0 && pdaf_h > 0) {
            uint64_t cnt64 = static_cast<uint64_t>(pdaf_w) * static_cast<uint64_t>(pdaf_h);
            uint64_t pdaf_bytes = cnt64 * 2ULL * sizeof(float);
            if (cnt64 > 4ULL * 1024ULL * 1024ULL || pdaf_bytes > remainingBytes() ||
                pdaf_bytes > kMaxTotalBurstBytes - total_alloc_bytes) {
                return Status::Error(ErrorCode::UnsupportedFormat, "MRAW PDAF buffer too large");
            }
            total_alloc_bytes += pdaf_bytes;
            size_t cnt = static_cast<size_t>(cnt64);
            rec.pdaf.width = pdaf_w;
            rec.pdaf.height = pdaf_h;
            rec.pdaf.left.resize(cnt);
            rec.pdaf.right.resize(cnt);
            f.read(reinterpret_cast<char*>(rec.pdaf.left.data()),
                   static_cast<std::streamsize>(cnt * sizeof(float)));
            f.read(reinterpret_cast<char*>(rec.pdaf.right.data()),
                   static_cast<std::streamsize>(cnt * sizeof(float)));
            if (!f.good()) {
                return Status::Error(ErrorCode::IoError, "truncated MRAW PDAF payload");
            }
            for (size_t k = 0; k < cnt; ++k) {
                if (!std::isfinite(rec.pdaf.left[k]) || !std::isfinite(rec.pdaf.right[k])) {
                    return Status::Error(ErrorCode::UnsupportedFormat, "non-finite MRAW PDAF sample");
                }
            }
        }
    }

    *out_burst = std::move(burst);
    return Status::Ok();
}

}
