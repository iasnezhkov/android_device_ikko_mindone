/*
 * SPDX-FileCopyrightText: 2026 The LineageOS Project
 * SPDX-License-Identifier: Apache-2.0
 */

#include "mindone/cam/RawUnpacker.h"
#include "mindone/cam/TileWorkerPool.h"

#if defined(__aarch64__)
#include <arm_neon.h>
#endif

#include <algorithm>
#include <cmath>
#include <cstring>
#include <fstream>
#include <limits>
#include <unordered_map>

namespace mindone::cam {

namespace {

uint16_t readU16(const uint8_t* p, bool le) {
    if (le) {
        return static_cast<uint16_t>(p[0]) | (static_cast<uint16_t>(p[1]) << 8U);
    }
    return (static_cast<uint16_t>(p[0]) << 8U) | static_cast<uint16_t>(p[1]);
}

uint32_t readU32(const uint8_t* p, bool le) {
    if (le) {
        return static_cast<uint32_t>(p[0]) | (static_cast<uint32_t>(p[1]) << 8U) |
               (static_cast<uint32_t>(p[2]) << 16U) | (static_cast<uint32_t>(p[3]) << 24U);
    }
    return (static_cast<uint32_t>(p[0]) << 24U) | (static_cast<uint32_t>(p[1]) << 16U) |
           (static_cast<uint32_t>(p[2]) << 8U) | static_cast<uint32_t>(p[3]);
}

int32_t readS32(const uint8_t* p, bool le) {
    return static_cast<int32_t>(readU32(p, le));
}

void appendU16LE(std::vector<uint8_t>& out, uint16_t v) {
    out.push_back(static_cast<uint8_t>(v & 0xFFU));
    out.push_back(static_cast<uint8_t>((v >> 8U) & 0xFFU));
}

void appendU32LE(std::vector<uint8_t>& out, uint32_t v) {
    out.push_back(static_cast<uint8_t>(v & 0xFFU));
    out.push_back(static_cast<uint8_t>((v >> 8U) & 0xFFU));
    out.push_back(static_cast<uint8_t>((v >> 16U) & 0xFFU));
    out.push_back(static_cast<uint8_t>((v >> 24U) & 0xFFU));
}

void appendS32LE(std::vector<uint8_t>& out, int32_t v) {
    appendU32LE(out, static_cast<uint32_t>(v));
}

struct TiffTag {
    uint16_t tag = 0;
    uint16_t type = 0;
    uint32_t count = 0;
    uint32_t value_or_offset = 0;
    std::array<uint8_t, 4> inline_bytes{};
};

size_t tiffTypeSize(uint16_t type) {
    switch (type) {
        case 1:
        case 2:
        case 6:
        case 7:
            return 1;
        case 3:
        case 8:
            return 2;
        case 4:
        case 9:
        case 11:
            return 4;
        case 5:
        case 10:
        case 12:
            return 8;
        default:
            return 0;
    }
}

bool readFileSlice(std::ifstream& f, uint64_t offset, uint8_t* dst, size_t len) {
    f.seekg(static_cast<std::streamoff>(offset), std::ios::beg);
    if (!f.good()) {
        return false;
    }
    f.read(reinterpret_cast<char*>(dst), static_cast<std::streamsize>(len));
    return f.gcount() == static_cast<std::streamsize>(len);
}

bool parseIfd(std::ifstream& f, uint64_t file_size, uint64_t ifd_offset, bool le,
              std::unordered_map<uint16_t, TiffTag>* out_tags) {
    if (ifd_offset + 2 > file_size) {
        return false;
    }
    uint8_t cnt_buf[2];
    if (!readFileSlice(f, ifd_offset, cnt_buf, 2)) {
        return false;
    }
    uint16_t num_entries = readU16(cnt_buf, le);
    if (ifd_offset + 2 + static_cast<uint64_t>(num_entries) * 12 > file_size) {
        return false;
    }
    std::vector<uint8_t> raw_entries(static_cast<size_t>(num_entries) * 12);
    if (!readFileSlice(f, ifd_offset + 2, raw_entries.data(), raw_entries.size())) {
        return false;
    }
    out_tags->clear();
    for (uint16_t i = 0; i < num_entries; ++i) {
        const uint8_t* e = raw_entries.data() + static_cast<size_t>(i) * 12;
        TiffTag t;
        t.tag = readU16(e, le);
        t.type = readU16(e + 2, le);
        t.count = readU32(e + 4, le);
        t.value_or_offset = readU32(e + 8, le);
        std::memcpy(t.inline_bytes.data(), e + 8, 4);
        (*out_tags)[t.tag] = t;
    }
    return true;
}

bool readTagBytes(std::ifstream& f, uint64_t file_size, const TiffTag& tag,
                  std::vector<uint8_t>* out) {
    size_t elem = tiffTypeSize(tag.type);
    if (elem == 0 || tag.count == 0) {
        return false;
    }
    uint64_t total = static_cast<uint64_t>(elem) * tag.count;
    if (total > 64ULL * 1024ULL * 1024ULL) {
        return false;
    }
    if (total <= 4) {
        out->resize(static_cast<size_t>(total));
        std::memcpy(out->data(), tag.inline_bytes.data(), static_cast<size_t>(total));
        return true;
    }
    if (total > file_size || static_cast<uint64_t>(tag.value_or_offset) > file_size - total) {
        return false;
    }
    out->resize(static_cast<size_t>(total));
    return readFileSlice(f, tag.value_or_offset, out->data(), static_cast<size_t>(total));
}

bool readTagU32Vector(std::ifstream& f, uint64_t file_size, const TiffTag& tag, bool le,
                      std::vector<uint32_t>* out) {
    std::vector<uint8_t> bytes;
    if (!readTagBytes(f, file_size, tag, &bytes)) {
        return false;
    }
    out->resize(tag.count);
    for (uint32_t i = 0; i < tag.count; ++i) {
        if (tag.type == 3) {
            (*out)[i] = readU16(bytes.data() + static_cast<size_t>(i) * 2, le);
        } else if (tag.type == 4) {
            (*out)[i] = readU32(bytes.data() + static_cast<size_t>(i) * 4, le);
        } else if (tag.type == 1) {
            (*out)[i] = bytes[i];
        } else {
            return false;
        }
    }
    return true;
}

bool readTagFloatVector(std::ifstream& f, uint64_t file_size, const TiffTag& tag, bool le,
                        std::vector<float>* out) {
    std::vector<uint8_t> bytes;
    if (!readTagBytes(f, file_size, tag, &bytes)) {
        return false;
    }
    out->resize(tag.count);
    for (uint32_t i = 0; i < tag.count; ++i) {
        if (tag.type == 5) {
            uint32_t num = readU32(bytes.data() + static_cast<size_t>(i) * 8, le);
            uint32_t den = readU32(bytes.data() + static_cast<size_t>(i) * 8 + 4, le);
            (*out)[i] = den != 0 ? static_cast<float>(num) / static_cast<float>(den) : 0.0f;
        } else if (tag.type == 10) {
            int32_t num = readS32(bytes.data() + static_cast<size_t>(i) * 8, le);
            int32_t den = readS32(bytes.data() + static_cast<size_t>(i) * 8 + 4, le);
            (*out)[i] = den != 0 ? static_cast<float>(num) / static_cast<float>(den) : 0.0f;
        } else if (tag.type == 3) {
            (*out)[i] = static_cast<float>(readU16(bytes.data() + static_cast<size_t>(i) * 2, le));
        } else if (tag.type == 4) {
            (*out)[i] = static_cast<float>(readU32(bytes.data() + static_cast<size_t>(i) * 4, le));
        } else {
            return false;
        }
    }
    return true;
}

float readBeF32(const uint8_t* p) {
    uint32_t bits = readU32(p, false);
    float val = 0.0f;
    std::memcpy(&val, &bits, sizeof(float));
    return val;
}

void parseOpcodeList2GainMap(const std::vector<uint8_t>& bytes, DngMetadata* meta) {
    if (!meta || bytes.size() < 4) {
        return;
    }
    uint32_t count = readU32(bytes.data(), false);
    size_t off = 4;
    uint32_t grid_w = 0;
    uint32_t grid_h = 0;
    std::vector<float> table;
    uint8_t mask = 0;

    for (uint32_t i = 0; i < count && off + 16 <= bytes.size(); ++i) {
        uint32_t op_id = readU32(bytes.data() + off, false);
        uint32_t param_bytes = readU32(bytes.data() + off + 12, false);
        off += 16;
        if (off + param_bytes > bytes.size()) {
            break;
        }
        if (op_id == 9U && param_bytes >= 76U) {
            const uint8_t* p = bytes.data() + off;
            uint32_t top = readU32(p + 0, false);
            uint32_t left = readU32(p + 4, false);
            uint32_t row_pitch = readU32(p + 24, false);
            uint32_t col_pitch = readU32(p + 28, false);
            uint32_t map_v = readU32(p + 32, false);
            uint32_t map_h = readU32(p + 36, false);
            uint32_t map_planes = readU32(p + 72, false);
            if (row_pitch == 2U && col_pitch == 2U && map_planes == 1U &&
                map_v >= 2U && map_h >= 2U && map_v <= 256U && map_h <= 256U) {
                uint64_t need =
                    76ULL + static_cast<uint64_t>(map_v) * static_cast<uint64_t>(map_h) * 4ULL;
                if (static_cast<uint64_t>(param_bytes) >= need) {
                    uint8_t ch = static_cast<uint8_t>(((top & 1U) << 1U) | (left & 1U));
                    if (grid_w == 0 && grid_h == 0) {
                        grid_w = map_h;
                        grid_h = map_v;
                        table.assign(static_cast<size_t>(grid_w) * grid_h * 4U, 1.0f);
                    }
                    if (grid_w == map_h && grid_h == map_v) {
                        const uint8_t* fp = p + 76;
                        for (uint32_t gy = 0; gy < grid_h; ++gy) {
                            for (uint32_t gx = 0; gx < grid_w; ++gx) {
                                size_t src_i = static_cast<size_t>(gy) * grid_w + gx;
                                float g = readBeF32(fp + src_i * 4U);
                                table[src_i * 4U + ch] =
                                    std::isfinite(g) ? std::clamp(g, 1.0f, 4.5f) : 1.0f;
                            }
                        }
                        mask |= static_cast<uint8_t>(1U << ch);
                    }
                }
            }
        }
        off += param_bytes;
    }

    if (mask == 0x0FU && grid_w >= 2U && grid_h >= 2U) {
        meta->has_gain_map = true;
        meta->gain_map_width = grid_w;
        meta->gain_map_height = grid_h;
        meta->gain_map_gains = std::move(table);
    }
}

uint32_t tagSingleU32(const TiffTag& tag, bool le) {
    if (tag.type == 3) {
        return readU16(tag.inline_bytes.data(), le);
    }
    if (tag.type == 4) {
        return readU32(tag.inline_bytes.data(), le);
    }
    if (tag.type == 1) {
        return tag.inline_bytes[0];
    }
    return tag.value_or_offset;
}

CfaPattern decodeCfaPattern(const std::vector<uint8_t>& bytes) {
    if (bytes.size() < 4) {
        return CfaPattern::Rggb;
    }
    if (bytes[0] == 0 && bytes[1] == 1 && bytes[2] == 1 && bytes[3] == 2) return CfaPattern::Rggb;
    if (bytes[0] == 1 && bytes[1] == 0 && bytes[2] == 2 && bytes[3] == 1) return CfaPattern::Grbg;
    if (bytes[0] == 1 && bytes[1] == 2 && bytes[2] == 0 && bytes[3] == 1) return CfaPattern::Gbrg;
    if (bytes[0] == 2 && bytes[1] == 1 && bytes[2] == 1 && bytes[3] == 0) return CfaPattern::Bggr;
    return CfaPattern::Rggb;
}

std::array<uint8_t, 4> encodeCfaPattern(CfaPattern pat) {
    switch (pat) {
        case CfaPattern::Rggb: return {0, 1, 1, 2};
        case CfaPattern::Grbg: return {1, 0, 2, 1};
        case CfaPattern::Gbrg: return {1, 2, 0, 1};
        case CfaPattern::Bggr: return {2, 1, 1, 0};
    }
    return {0, 1, 1, 2};
}

Status readDngImpl(const std::string& path, bool use_crop, Rect crop, RawImage* out_raw,
                   DngMetadata* out_meta) {
    if (!out_raw) {
        return Status::Error(ErrorCode::InvalidArgument, "out_raw is null");
    }
    std::ifstream f(path, std::ios::binary | std::ios::ate);
    if (!f.is_open()) {
        return Status::Error(ErrorCode::NotFound, "failed to open DNG file: " + path);
    }
    std::streamoff end_pos = f.tellg();
    if (end_pos < 16) {
        return Status::Error(ErrorCode::UnsupportedFormat, "DNG file too small");
    }
    uint64_t file_size = static_cast<uint64_t>(end_pos);

    uint8_t hdr[8];
    if (!readFileSlice(f, 0, hdr, 8)) {
        return Status::Error(ErrorCode::IoError, "failed reading TIFF header");
    }
    bool le = false;
    if (hdr[0] == 'I' && hdr[1] == 'I') {
        le = true;
    } else if (hdr[0] == 'M' && hdr[1] == 'M') {
        le = false;
    } else {
        return Status::Error(ErrorCode::UnsupportedFormat, "invalid TIFF byte order");
    }
    if (readU16(hdr + 2, le) != 42) {
        return Status::Error(ErrorCode::UnsupportedFormat, "invalid TIFF magic");
    }
    uint32_t ifd0_offset = readU32(hdr + 4, le);

    std::unordered_map<uint16_t, TiffTag> ifd0;
    if (!parseIfd(f, file_size, ifd0_offset, le, &ifd0)) {
        return Status::Error(ErrorCode::UnsupportedFormat, "failed parsing IFD0");
    }

    std::unordered_map<uint16_t, TiffTag> raw_ifd = ifd0;
    auto isCfaIfd = [&](const std::unordered_map<uint16_t, TiffTag>& tags) {
        auto it = tags.find(0x0106);
        return it != tags.end() && tagSingleU32(it->second, le) == 32803U;
    };

    if (!isCfaIfd(raw_ifd)) {
        auto sub_it = ifd0.find(0x014A);
        if (sub_it != ifd0.end()) {
            std::vector<uint32_t> sub_offsets;
            if (readTagU32Vector(f, file_size, sub_it->second, le, &sub_offsets)) {
                for (uint32_t off : sub_offsets) {
                    std::unordered_map<uint16_t, TiffTag> cand;
                    if (parseIfd(f, file_size, off, le, &cand) && isCfaIfd(cand)) {
                        raw_ifd = std::move(cand);
                        break;
                    }
                }
            }
        }
    }

    if (!isCfaIfd(raw_ifd)) {
        return Status::Error(ErrorCode::UnsupportedFormat, "no CFA raw IFD found in DNG");
    }

    auto w_it = raw_ifd.find(0x0100);
    auto h_it = raw_ifd.find(0x0101);
    auto bps_it = raw_ifd.find(0x0102);
    auto comp_it = raw_ifd.find(0x0103);
    auto soff_it = raw_ifd.find(0x0111);
    auto rps_it = raw_ifd.find(0x0116);
    auto sbc_it = raw_ifd.find(0x0117);

    if (w_it == raw_ifd.end() || h_it == raw_ifd.end() || bps_it == raw_ifd.end() ||
        soff_it == raw_ifd.end() || sbc_it == raw_ifd.end()) {
        return Status::Error(ErrorCode::UnsupportedFormat, "missing mandatory TIFF raw tags");
    }

    uint32_t full_w = tagSingleU32(w_it->second, le);
    uint32_t full_h = tagSingleU32(h_it->second, le);
    uint32_t bps = tagSingleU32(bps_it->second, le);
    uint32_t compression = comp_it != raw_ifd.end() ? tagSingleU32(comp_it->second, le) : 1U;
    uint32_t rows_per_strip =
        rps_it != raw_ifd.end() ? tagSingleU32(rps_it->second, le) : full_h;

    if (compression != 1U || bps != 16U) {
        return Status::Error(ErrorCode::UnsupportedFormat,
                             "only uncompressed 16-bit DNG strips are supported");
    }
    if (full_w < 4 || full_h < 4 || full_w > 16384U || full_h > 16384U || rows_per_strip == 0) {
        return Status::Error(ErrorCode::UnsupportedFormat, "invalid DNG dimensions");
    }
    uint64_t min_dng_bytes = static_cast<uint64_t>(full_w) * static_cast<uint64_t>(full_h) * 2ULL;
    if (min_dng_bytes > file_size) {
        return Status::Error(ErrorCode::IoError, "DNG file smaller than declared image dimensions");
    }

    std::vector<uint32_t> strip_offsets;
    std::vector<uint32_t> strip_counts;
    if (!readTagU32Vector(f, file_size, soff_it->second, le, &strip_offsets) ||
        !readTagU32Vector(f, file_size, sbc_it->second, le, &strip_counts) ||
        strip_offsets.size() != strip_counts.size()) {
        return Status::Error(ErrorCode::UnsupportedFormat, "invalid strip offset/byte count table");
    }

    DngMetadata meta;
    meta.width = full_w;
    meta.height = full_h;
    meta.bit_depth = 10;

    auto findTag = [&](uint16_t id) -> const TiffTag* {
        auto it = raw_ifd.find(id);
        if (it != raw_ifd.end()) return &it->second;
        auto it0 = ifd0.find(id);
        if (it0 != ifd0.end()) return &it0->second;
        return nullptr;
    };

    bool is_quad_bayer = false;
    if (const TiffTag* cfa_dim_tag = findTag(0x828D)) {
        std::vector<uint32_t> dims;
        if (readTagU32Vector(f, file_size, *cfa_dim_tag, le, &dims) && dims.size() >= 2) {
            is_quad_bayer = (dims[0] == 4U && dims[1] == 4U);
        }
    }
    if (const TiffTag* cfa_tag = findTag(0x828E)) {
        std::vector<uint8_t> cfa_bytes;
        if (readTagBytes(f, file_size, *cfa_tag, &cfa_bytes)) {
            meta.cfa = decodeCfaPattern(cfa_bytes);
        }
    }
    if (const TiffTag* bl_tag = findTag(0xC61A)) {
        std::vector<float> bl;
        if (readTagFloatVector(f, file_size, *bl_tag, le, &bl) && !bl.empty()) {
            for (size_t i = 0; i < 4; ++i) {
                meta.black_level[i] = bl[std::min(i, bl.size() - 1)];
            }
        }
    }
    if (const TiffTag* wl_tag = findTag(0xC61D)) {
        std::vector<float> wl;
        if (readTagFloatVector(f, file_size, *wl_tag, le, &wl) && !wl.empty()) {
            meta.white_level = wl[0];
            if (meta.white_level > 4095.0f) {
                meta.bit_depth = 14;
            } else if (meta.white_level > 1023.0f) {
                meta.bit_depth = 12;
            } else {
                meta.bit_depth = 10;
            }
        }
    }
    if (const TiffTag* asn_tag = findTag(0xC628)) {
        std::vector<float> asn;
        if (readTagFloatVector(f, file_size, *asn_tag, le, &asn) && asn.size() >= 3) {
            meta.as_shot_neutral = {asn[0], asn[1], asn[2]};
            meta.has_as_shot_neutral = true;
        }
    }
    auto loadMat = [&](uint16_t id, Matrix3x3* dst, bool* flag) {
        if (const TiffTag* mt = findTag(id)) {
            std::vector<float> vals;
            if (readTagFloatVector(f, file_size, *mt, le, &vals) && vals.size() >= 9) {
                for (size_t i = 0; i < 9; ++i) {
                    dst->m[i] = vals[i];
                }
                if (flag) *flag = true;
            }
        }
    };
    loadMat(0xC621, &meta.color_matrix1, &meta.has_color_matrix1);
    loadMat(0xC622, &meta.color_matrix2, nullptr);
    loadMat(0xC714, &meta.forward_matrix1, nullptr);
    loadMat(0xC715, &meta.forward_matrix2, nullptr);

    if (const TiffTag* be_tag = findTag(0xC62A)) {
        std::vector<float> be;
        if (readTagFloatVector(f, file_size, *be_tag, le, &be) && !be.empty()) {
            meta.baseline_exposure = be[0];
        }
    }
    if (const TiffTag* op2_tag = findTag(0xC741)) {
        std::vector<uint8_t> op2_bytes;
        if (readTagBytes(f, file_size, *op2_tag, &op2_bytes)) {
            parseOpcodeList2GainMap(op2_bytes, &meta);
        }
    }

    Rect region = {0, 0, full_w, full_h};
    if (use_crop) {
        uint32_t align = is_quad_bayer ? 4U : 2U;
        uint32_t rx = (crop.x / align) * align;
        uint32_t ry = (crop.y / align) * align;
        if (rx >= full_w || ry >= full_h) {
            return Status::Error(ErrorCode::InvalidArgument, "crop origin outside DNG bounds");
        }
        uint32_t rw = std::min(crop.width, full_w - rx);
        uint32_t rh = std::min(crop.height, full_h - ry);
        rw = (rw / align) * align;
        rh = (rh / align) * align;
        if (rw < 4 || rh < 4) {
            return Status::Error(ErrorCode::InvalidArgument, "crop dimensions too small");
        }
        region = {rx, ry, rw, rh};
    }

    out_raw->width = region.width;
    out_raw->height = region.height;
    out_raw->sensor_full_width = full_w;
    out_raw->sensor_full_height = full_h;
    out_raw->sensor_crop_x = region.x;
    out_raw->sensor_crop_y = region.y;
    out_raw->bit_depth = meta.bit_depth;
    out_raw->cfa = meta.cfa;
    out_raw->is_quad_bayer = is_quad_bayer;
    out_raw->black_level = meta.black_level;
    out_raw->white_level = meta.white_level;
    out_raw->pixels.resize(static_cast<size_t>(region.width) * region.height);

    std::vector<uint8_t> row_buf(static_cast<size_t>(region.width) * 2);
    uint64_t full_row_bytes = static_cast<uint64_t>(full_w) * 2;

    if (le && region.x == 0 && region.width == full_w) {
        uint32_t y = 0;
        while (y < region.height) {
            uint32_t src_y = region.y + y;
            uint32_t strip_idx = src_y / rows_per_strip;
            uint32_t row_in_strip = src_y % rows_per_strip;
            if (strip_idx >= strip_offsets.size()) {
                return Status::Error(ErrorCode::UnsupportedFormat, "strip index out of bounds");
            }
            uint32_t rows_avail_in_strip = rows_per_strip - row_in_strip;
            uint32_t chunk_rows = std::min(rows_avail_in_strip, region.height - y);
            uint64_t chunk_bytes = static_cast<uint64_t>(chunk_rows) * full_row_bytes;
            uint64_t row_rel = static_cast<uint64_t>(row_in_strip) * full_row_bytes;
            if (strip_idx < strip_counts.size()) {
                uint64_t scnt = static_cast<uint64_t>(strip_counts[strip_idx]);
                if (chunk_bytes > scnt || row_rel > scnt - chunk_bytes) {
                    return Status::Error(ErrorCode::IoError, "DNG pixel strip exceeds byte count");
                }
            }
            uint64_t soff = static_cast<uint64_t>(strip_offsets[strip_idx]);
            if (row_rel > file_size || soff > file_size - row_rel) {
                return Status::Error(ErrorCode::IoError, "DNG pixel strip offset out of bounds");
            }
            uint64_t off = soff + row_rel;
            if (chunk_bytes > file_size || off > file_size - chunk_bytes) {
                return Status::Error(ErrorCode::IoError, "DNG pixel strip truncated");
            }
            uint8_t* dst_bytes = reinterpret_cast<uint8_t*>(
                out_raw->pixels.data() + static_cast<size_t>(y) * region.width);
            if (!readFileSlice(f, off, dst_bytes, static_cast<size_t>(chunk_bytes))) {
                return Status::Error(ErrorCode::IoError, "failed reading DNG pixel strip");
            }
            y += chunk_rows;
        }
    } else {
        for (uint32_t y = 0; y < region.height; ++y) {
            uint32_t src_y = region.y + y;
            uint32_t strip_idx = src_y / rows_per_strip;
            uint32_t row_in_strip = src_y % rows_per_strip;
            if (strip_idx >= strip_offsets.size()) {
                return Status::Error(ErrorCode::UnsupportedFormat, "strip index out of bounds");
            }
            uint64_t row_rel = static_cast<uint64_t>(row_in_strip) * full_row_bytes +
                               static_cast<uint64_t>(region.x) * 2;
            uint64_t rb_sz = static_cast<uint64_t>(row_buf.size());
            if (strip_idx < strip_counts.size()) {
                uint64_t scnt = static_cast<uint64_t>(strip_counts[strip_idx]);
                if (rb_sz > scnt || row_rel > scnt - rb_sz) {
                    return Status::Error(ErrorCode::IoError, "DNG pixel row exceeds strip byte count");
                }
            }
            uint64_t soff = static_cast<uint64_t>(strip_offsets[strip_idx]);
            if (row_rel > file_size || soff > file_size - row_rel) {
                return Status::Error(ErrorCode::IoError, "DNG pixel row offset out of bounds");
            }
            uint64_t row_off = soff + row_rel;
            if (rb_sz > file_size || row_off > file_size - rb_sz) {
                return Status::Error(ErrorCode::IoError, "DNG pixel strip truncated");
            }
            if (!readFileSlice(f, row_off, row_buf.data(), row_buf.size())) {
                return Status::Error(ErrorCode::IoError, "failed reading DNG pixel row");
            }
            uint16_t* dst_row = out_raw->pixels.data() + static_cast<size_t>(y) * region.width;
            if (le) {
                std::memcpy(dst_row, row_buf.data(), row_buf.size());
            } else {
                for (uint32_t x = 0; x < region.width; ++x) {
                    dst_row[x] = readU16(row_buf.data() + static_cast<size_t>(x) * 2, false);
                }
            }
        }
    }

    if (out_meta) {
        *out_meta = meta;
    }
    return Status::Ok();
}

}

Status unpackMipiRaw10Scalar(const uint8_t* src, size_t src_bytes, uint32_t width, uint32_t height,
                             uint32_t stride_bytes, std::vector<uint16_t>* out_pixels) {
    if (!src || !out_pixels || width == 0 || height == 0 || (width % 4U) != 0) {
        return Status::Error(ErrorCode::InvalidArgument, "invalid RAW10 unpack arguments");
    }
    size_t min_stride = static_cast<size_t>(width / 4U) * 5U;
    size_t stride = stride_bytes == 0 ? min_stride : static_cast<size_t>(stride_bytes);
    if (stride < min_stride) {
        return Status::Error(ErrorCode::InvalidArgument, "RAW10 stride smaller than row bytes");
    }
    if (static_cast<size_t>(height) > 0 && stride > src_bytes / static_cast<size_t>(height)) {
        return Status::Error(ErrorCode::InvalidArgument, "RAW10 buffer too small");
    }

    out_pixels->resize(static_cast<size_t>(width) * height);
    for (uint32_t y = 0; y < height; ++y) {
        const uint8_t* row = src + static_cast<size_t>(y) * stride;
        uint16_t* dst = out_pixels->data() + static_cast<size_t>(y) * width;
        for (uint32_t x = 0, bx = 0; x < width; x += 4, bx += 5) {
            uint8_t lsbs = row[bx + 4];
            dst[x + 0] = (static_cast<uint16_t>(row[bx + 0]) << 2U) | (lsbs & 0x03U);
            dst[x + 1] = (static_cast<uint16_t>(row[bx + 1]) << 2U) | ((lsbs >> 2U) & 0x03U);
            dst[x + 2] = (static_cast<uint16_t>(row[bx + 2]) << 2U) | ((lsbs >> 4U) & 0x03U);
            dst[x + 3] = (static_cast<uint16_t>(row[bx + 3]) << 2U) | ((lsbs >> 6U) & 0x03U);
        }
    }
    return Status::Ok();
}

Status unpackMipiRaw10(const uint8_t* src, size_t src_bytes, uint32_t width, uint32_t height,
                       uint32_t stride_bytes, std::vector<uint16_t>* out_pixels) {
#if defined(__aarch64__)
    if (!src || !out_pixels || width == 0 || height == 0 || (width % 4U) != 0) {
        return Status::Error(ErrorCode::InvalidArgument, "invalid RAW10 unpack arguments");
    }
    size_t min_stride = static_cast<size_t>(width / 4U) * 5U;
    size_t stride = stride_bytes == 0 ? min_stride : static_cast<size_t>(stride_bytes);
    if (stride < min_stride) {
        return Status::Error(ErrorCode::InvalidArgument, "RAW10 stride smaller than row bytes");
    }
    if (static_cast<size_t>(height) > 0 && stride > src_bytes / static_cast<size_t>(height)) {
        return Status::Error(ErrorCode::InvalidArgument, "RAW10 buffer too small");
    }

    out_pixels->resize(static_cast<size_t>(width) * height);
    static constexpr uint8_t kMsbIdx[16] = {
        0, 1, 2, 3, 5, 6, 7, 8, 10, 11, 12, 13, 15, 28, 29, 30,
    };
    static constexpr uint8_t kLsbIdx[16] = {
        4, 4, 4, 4, 9, 9, 9, 9, 14, 14, 14, 14, 31, 31, 31, 31,
    };
    static constexpr int8_t kLsbShift[16] = {
        0, -2, -4, -6, 0, -2, -4, -6, 0, -2, -4, -6, 0, -2, -4, -6,
    };
    const uint8x16_t msb_idx = vld1q_u8(kMsbIdx);
    const uint8x16_t lsb_idx = vld1q_u8(kLsbIdx);
    const int8x16_t lsb_shift = vld1q_s8(kLsbShift);
    const uint8x16_t mask3 = vdupq_n_u8(0x03U);

    auto unpackRows = [&](uint32_t y0, uint32_t y1) {
        for (uint32_t y = y0; y < y1; ++y) {
            const uint8_t* row = src + static_cast<size_t>(y) * stride;
            uint16_t* dst = out_pixels->data() + static_cast<size_t>(y) * width;
            uint32_t x = 0;
            uint32_t bx = 0;
            for (; x + 16U <= width; x += 16U, bx += 20U) {
                uint8x16x2_t tbl;
                tbl.val[0] = vld1q_u8(row + bx);
                tbl.val[1] = vld1q_u8(row + bx + 4U);
                uint8x16_t msbs = vqtbl2q_u8(tbl, msb_idx);
                uint8x16_t lsbs_raw = vqtbl2q_u8(tbl, lsb_idx);
                uint8x16_t lsbs = vandq_u8(vshlq_u8(lsbs_raw, lsb_shift), mask3);
                uint16x8_t lo = vorrq_u16(vshll_n_u8(vget_low_u8(msbs), 2), vmovl_u8(vget_low_u8(lsbs)));
                uint16x8_t hi = vorrq_u16(vshll_high_n_u8(msbs, 2), vmovl_high_u8(lsbs));
                vst1q_u16(dst + x, lo);
                vst1q_u16(dst + x + 8U, hi);
            }
            for (; x < width; x += 4U, bx += 5U) {
                uint8_t lsbs = row[bx + 4U];
                dst[x + 0U] = (static_cast<uint16_t>(row[bx + 0U]) << 2U) | (lsbs & 0x03U);
                dst[x + 1U] = (static_cast<uint16_t>(row[bx + 1U]) << 2U) | ((lsbs >> 2U) & 0x03U);
                dst[x + 2U] = (static_cast<uint16_t>(row[bx + 2U]) << 2U) | ((lsbs >> 4U) & 0x03U);
                dst[x + 3U] = (static_cast<uint16_t>(row[bx + 3U]) << 2U) | ((lsbs >> 6U) & 0x03U);
            }
        }
    };
    if (height >= 512U && static_cast<uint64_t>(width) * height >= 1048576ULL) {
        TileWorkerPool::shared().parallelFor(0U, height, 64U, [&](uint32_t y0, uint32_t y1, uint32_t) {
            unpackRows(y0, y1);
        });
    } else {
        unpackRows(0U, height);
    }
    return Status::Ok();
#else
    return unpackMipiRaw10Scalar(src, src_bytes, width, height, stride_bytes, out_pixels);
#endif
}

Status packMipiRaw10(const uint16_t* src, uint32_t width, uint32_t height,
                     std::vector<uint8_t>* out_packed) {
    if (!src || !out_packed || width == 0 || height == 0 || (width % 4U) != 0) {
        return Status::Error(ErrorCode::InvalidArgument, "invalid RAW10 pack arguments");
    }
    size_t row_bytes = static_cast<size_t>(width / 4U) * 5U;
    out_packed->resize(row_bytes * height);
    for (uint32_t y = 0; y < height; ++y) {
        const uint16_t* row = src + static_cast<size_t>(y) * width;
        uint8_t* dst = out_packed->data() + static_cast<size_t>(y) * row_bytes;
        for (uint32_t x = 0, bx = 0; x < width; x += 4, bx += 5) {
            uint16_t p0 = row[x + 0] & 0x03FFU;
            uint16_t p1 = row[x + 1] & 0x03FFU;
            uint16_t p2 = row[x + 2] & 0x03FFU;
            uint16_t p3 = row[x + 3] & 0x03FFU;
            dst[bx + 0] = static_cast<uint8_t>(p0 >> 2U);
            dst[bx + 1] = static_cast<uint8_t>(p1 >> 2U);
            dst[bx + 2] = static_cast<uint8_t>(p2 >> 2U);
            dst[bx + 3] = static_cast<uint8_t>(p3 >> 2U);
            dst[bx + 4] = static_cast<uint8_t>((p0 & 3U) | ((p1 & 3U) << 2U) |
                                               ((p2 & 3U) << 4U) | ((p3 & 3U) << 6U));
        }
    }
    return Status::Ok();
}

Status unpackMtkRaw10(const uint8_t* src, size_t src_bytes, uint32_t width, uint32_t height,
                      uint32_t stride_bytes, std::vector<uint16_t>* out_pixels) {
    if (!src || !out_pixels || width == 0 || height == 0 || (width % 4U) != 0) {
        return Status::Error(ErrorCode::InvalidArgument, "invalid MTK RAW10 unpack arguments");
    }
    size_t min_stride = static_cast<size_t>(width / 4U) * 5U;
    size_t stride = stride_bytes == 0 ? min_stride : static_cast<size_t>(stride_bytes);
    if (stride < min_stride) {
        return Status::Error(ErrorCode::InvalidArgument, "MTK RAW10 stride smaller than row bytes");
    }
    if (static_cast<size_t>(height) > 0 && stride > src_bytes / static_cast<size_t>(height)) {
        return Status::Error(ErrorCode::InvalidArgument, "MTK RAW10 buffer too small");
    }

    out_pixels->resize(static_cast<size_t>(width) * height);
    auto unpackMtkRows = [&](uint32_t y0, uint32_t y1) {
#if defined(__aarch64__)
        static constexpr uint8_t kLoIdx[16] = {
            0, 1, 1, 2, 2, 3, 3, 4, 5, 6, 6, 7, 7, 8, 8, 9,
        };
        static constexpr uint8_t kHiIdx[16] = {
            10, 11, 11, 12, 12, 13, 13, 14, 15, 28, 28, 29, 29, 30, 30, 31,
        };
        static constexpr int16_t kShift16[8] = {0, -2, -4, -6, 0, -2, -4, -6};
        const uint8x16_t lo_idx = vld1q_u8(kLoIdx);
        const uint8x16_t hi_idx = vld1q_u8(kHiIdx);
        const int16x8_t sh16 = vld1q_s16(kShift16);
        const uint16x8_t mask10 = vdupq_n_u16(0x03FFU);
#endif
        for (uint32_t y = y0; y < y1; ++y) {
            const uint8_t* row = src + static_cast<size_t>(y) * stride;
            uint16_t* dst = out_pixels->data() + static_cast<size_t>(y) * width;
            uint32_t x = 0;
            uint32_t bx = 0;
#if defined(__aarch64__)
            for (; x + 16U <= width; x += 16U, bx += 20U) {
                uint8x16x2_t tbl;
                tbl.val[0] = vld1q_u8(row + bx);
                tbl.val[1] = vld1q_u8(row + bx + 4U);
                uint16x8_t lo = vreinterpretq_u16_u8(vqtbl2q_u8(tbl, lo_idx));
                uint16x8_t hi = vreinterpretq_u16_u8(vqtbl2q_u8(tbl, hi_idx));
                vst1q_u16(dst + x, vandq_u16(vshlq_u16(lo, sh16), mask10));
                vst1q_u16(dst + x + 8U, vandq_u16(vshlq_u16(hi, sh16), mask10));
            }
#endif
            for (; x < width; x += 4U, bx += 5U) {
                uint64_t b0 = row[bx + 0U];
                uint64_t b1 = row[bx + 1U];
                uint64_t b2 = row[bx + 2U];
                uint64_t b3 = row[bx + 3U];
                uint64_t b4 = row[bx + 4U];
                uint64_t w = b0 | (b1 << 8U) | (b2 << 16U) | (b3 << 24U) | (b4 << 32U);
                dst[x + 0U] = static_cast<uint16_t>(w & 0x03FFU);
                dst[x + 1U] = static_cast<uint16_t>((w >> 10U) & 0x03FFU);
                dst[x + 2U] = static_cast<uint16_t>((w >> 20U) & 0x03FFU);
                dst[x + 3U] = static_cast<uint16_t>((w >> 30U) & 0x03FFU);
            }
        }
    };
    if (height >= 512U && static_cast<uint64_t>(width) * height >= 1048576ULL) {
        TileWorkerPool::shared().parallelFor(0U, height, 64U, [&](uint32_t y0, uint32_t y1, uint32_t) {
            unpackMtkRows(y0, y1);
        });
    } else {
        unpackMtkRows(0U, height);
    }
    return Status::Ok();
}

Status ensureUnpackedRaw16(RawImage* raw) {
    if (!raw || raw->width < 4U || raw->height < 4U) {
        return Status::Error(ErrorCode::InvalidArgument, "invalid RawImage for lazy unpack");
    }
    if (raw->pixels.size() == static_cast<size_t>(raw->width) * raw->height) {
        return Status::Ok();
    }
    if (!raw->hasPackedMtkRaw10()) {
        return Status::Error(ErrorCode::InvalidArgument, "RawImage lacks pixels and packed RAW10");
    }
    RawImage::ScopedCpuReadSync cpu_sync(raw);
    return unpackMtkRaw10(raw->packedData(), raw->packedSize(), raw->width,
                          raw->height, raw->packed_stride_bytes, &raw->pixels);
}

Status packMtkRaw10(const uint16_t* src, uint32_t width, uint32_t height,
                    std::vector<uint8_t>* out_packed) {
    if (!src || !out_packed || width == 0 || height == 0 || (width % 4U) != 0) {
        return Status::Error(ErrorCode::InvalidArgument, "invalid MTK RAW10 pack arguments");
    }
    size_t row_bytes = static_cast<size_t>(width / 4U) * 5U;
    out_packed->resize(row_bytes * height);
    for (uint32_t y = 0; y < height; ++y) {
        const uint16_t* row = src + static_cast<size_t>(y) * width;
        uint8_t* dst = out_packed->data() + static_cast<size_t>(y) * row_bytes;
        for (uint32_t x = 0, bx = 0; x < width; x += 4U, bx += 5U) {
            uint64_t p0 = row[x + 0U] & 0x03FFU;
            uint64_t p1 = row[x + 1U] & 0x03FFU;
            uint64_t p2 = row[x + 2U] & 0x03FFU;
            uint64_t p3 = row[x + 3U] & 0x03FFU;
            uint64_t w = p0 | (p1 << 10U) | (p2 << 20U) | (p3 << 30U);
            dst[bx + 0U] = static_cast<uint8_t>(w & 0xFFU);
            dst[bx + 1U] = static_cast<uint8_t>((w >> 8U) & 0xFFU);
            dst[bx + 2U] = static_cast<uint8_t>((w >> 16U) & 0xFFU);
            dst[bx + 3U] = static_cast<uint8_t>((w >> 24U) & 0xFFU);
            dst[bx + 4U] = static_cast<uint8_t>((w >> 32U) & 0xFFU);
        }
    }
    return Status::Ok();
}

Status readDngFile(const std::string& path, RawImage* out_raw, DngMetadata* out_meta) {
    return readDngImpl(path, false, {}, out_raw, out_meta);
}

Status readDngCrop(const std::string& path, Rect crop, RawImage* out_raw, DngMetadata* out_meta) {
    return readDngImpl(path, true, crop, out_raw, out_meta);
}

Status writeDngFile(const std::string& path, const RawImage& raw, const DngMetadata& meta) {
    if (!raw.hasUnpackedRaw16()) {
        return Status::Error(ErrorCode::InvalidArgument, "invalid raw image for DNG write");
    }

    struct OutTag {
        uint16_t tag;
        uint16_t type;
        uint32_t count;
        std::vector<uint8_t> data;
    };

    auto makeU32 = [](uint16_t tag, uint32_t v) {
        OutTag t{tag, 4, 1, {}};
        appendU32LE(t.data, v);
        return t;
    };
    auto makeU16 = [](uint16_t tag, uint16_t v) {
        OutTag t{tag, 3, 1, {}};
        appendU16LE(t.data, v);
        return t;
    };
    auto makeMat = [](uint16_t tag, const Matrix3x3& m) {
        OutTag t{tag, 10, 9, {}};
        for (float v : m.m) {
            appendS32LE(t.data, static_cast<int32_t>(std::lround(v * 65536.0f)));
            appendS32LE(t.data, 65536);
        }
        return t;
    };

    uint64_t strip_bytes_64 = static_cast<uint64_t>(raw.width) * static_cast<uint64_t>(raw.height) * 2ULL;
    if (strip_bytes_64 > static_cast<uint64_t>(std::numeric_limits<uint32_t>::max())) {
        return Status::Error(ErrorCode::InvalidArgument, "DNG strip exceeds 32-bit TIFF limit");
    }
    uint32_t strip_bytes = static_cast<uint32_t>(strip_bytes_64);

    OutTag cfa_dim{0x828D, 3, 2, {}};
    uint16_t repeat_dim = raw.is_quad_bayer ? 4U : 2U;
    appendU16LE(cfa_dim.data, repeat_dim);
    appendU16LE(cfa_dim.data, repeat_dim);

    auto pat = encodeCfaPattern(raw.cfa);
    OutTag cfa_pat{0x828E, 1, raw.is_quad_bayer ? 16U : 4U, {}};
    if (raw.is_quad_bayer) {
        cfa_pat.data.resize(16U);
        for (uint32_t y = 0; y < 4U; ++y) {
            for (uint32_t x = 0; x < 4U; ++x) {
                cfa_pat.data[y * 4U + x] = pat[(y >> 1U) * 2U + (x >> 1U)];
            }
        }
    } else {
        cfa_pat.data = {pat[0], pat[1], pat[2], pat[3]};
    }

    OutTag dng_ver{0xC612, 1, 4, {1, 6, 0, 0}};
    OutTag dng_back{0xC613, 1, 4, {1, 4, 0, 0}};

    OutTag bl_dim{0xC619, 3, 2, {}};
    appendU16LE(bl_dim.data, 2);
    appendU16LE(bl_dim.data, 2);

    OutTag bl_tag{0xC61A, 5, 4, {}};
    for (float bl : raw.black_level) {
        appendU32LE(bl_tag.data, static_cast<uint32_t>(std::lround(std::max(bl, 0.0f) * 100.0f)));
        appendU32LE(bl_tag.data, 100U);
    }

    OutTag asn_tag{0xC628, 5, 3, {}};
    for (float n : meta.as_shot_neutral) {
        appendU32LE(asn_tag.data,
                    static_cast<uint32_t>(std::lround(std::clamp(n, 0.01f, 10.0f) * 65536.0f)));
        appendU32LE(asn_tag.data, 65536U);
    }

    OutTag base_exp{0xC62A, 10, 1, {}};
    appendS32LE(base_exp.data, static_cast<int32_t>(std::lround(meta.baseline_exposure * 1000.0f)));
    appendS32LE(base_exp.data, 1000);

    std::vector<OutTag> tags = {
        makeU32(0x00FE, 0),
        makeU32(0x0100, raw.width),
        makeU32(0x0101, raw.height),
        makeU16(0x0102, 16),
        makeU16(0x0103, 1),
        makeU16(0x0106, 32803),
        makeU32(0x0111, 0),
        makeU16(0x0115, 1),
        makeU32(0x0116, raw.height),
        makeU32(0x0117, strip_bytes),
        cfa_dim,
        cfa_pat,
        dng_ver,
        dng_back,
        bl_dim,
        bl_tag,
        makeU32(0xC61D, static_cast<uint32_t>(std::lround(raw.white_level))),
        makeMat(0xC621, meta.color_matrix1),
        makeMat(0xC622, meta.color_matrix2),
        asn_tag,
        base_exp,
        makeU16(0xC65A, 17),
        makeU16(0xC65B, 21),
        makeMat(0xC714, meta.forward_matrix1),
        makeMat(0xC715, meta.forward_matrix2),
    };

    std::sort(tags.begin(), tags.end(),
              [](const OutTag& a, const OutTag& b) { return a.tag < b.tag; });

    uint32_t ifd_offset = 8;
    uint32_t ifd_size = 2 + static_cast<uint32_t>(tags.size()) * 12 + 4;
    uint32_t extra_offset = ifd_offset + ifd_size;

    std::vector<uint8_t> extra_data;
    std::vector<uint32_t> tag_offsets(tags.size(), 0);
    for (size_t i = 0; i < tags.size(); ++i) {
        if (tags[i].data.size() > 4) {
            tag_offsets[i] = extra_offset + static_cast<uint32_t>(extra_data.size());
            extra_data.insert(extra_data.end(), tags[i].data.begin(), tags[i].data.end());
            if (extra_data.size() & 1U) {
                extra_data.push_back(0);
            }
        }
    }

    uint32_t pixel_offset = extra_offset + static_cast<uint32_t>(extra_data.size());
    for (size_t i = 0; i < tags.size(); ++i) {
        if (tags[i].tag == 0x0111) {
            tags[i].data.clear();
            appendU32LE(tags[i].data, pixel_offset);
        }
    }

    std::vector<uint8_t> file_hdr;
    file_hdr.reserve(pixel_offset);
    file_hdr.push_back('I');
    file_hdr.push_back('I');
    appendU16LE(file_hdr, 42);
    appendU32LE(file_hdr, ifd_offset);
    appendU16LE(file_hdr, static_cast<uint16_t>(tags.size()));
    for (size_t i = 0; i < tags.size(); ++i) {
        appendU16LE(file_hdr, tags[i].tag);
        appendU16LE(file_hdr, tags[i].type);
        appendU32LE(file_hdr, tags[i].count);
        if (tags[i].data.size() <= 4) {
            for (size_t b = 0; b < 4; ++b) {
                file_hdr.push_back(b < tags[i].data.size() ? tags[i].data[b] : 0);
            }
        } else {
            appendU32LE(file_hdr, tag_offsets[i]);
        }
    }
    appendU32LE(file_hdr, 0);
    file_hdr.insert(file_hdr.end(), extra_data.begin(), extra_data.end());

    std::ofstream f(path, std::ios::binary | std::ios::trunc);
    if (!f.is_open()) {
        return Status::Error(ErrorCode::IoError, "failed to create DNG file: " + path);
    }
    f.write(reinterpret_cast<const char*>(file_hdr.data()),
            static_cast<std::streamsize>(file_hdr.size()));
    f.write(reinterpret_cast<const char*>(raw.pixels.data()),
            static_cast<std::streamsize>(raw.pixels.size() * sizeof(uint16_t)));
    if (!f.good()) {
        return Status::Error(ErrorCode::IoError, "failed writing DNG bytes");
    }
    return Status::Ok();
}

Status writePpmFile(const std::string& path, const RgbImageU8& img) {
    if (!img.valid()) {
        return Status::Error(ErrorCode::InvalidArgument, "invalid RGB image for PPM write");
    }
    std::ofstream f(path, std::ios::binary | std::ios::trunc);
    if (!f.is_open()) {
        return Status::Error(ErrorCode::IoError, "failed to create PPM file: " + path);
    }
    std::string header =
        "P6\n" + std::to_string(img.width) + " " + std::to_string(img.height) + "\n255\n";
    f.write(header.data(), static_cast<std::streamsize>(header.size()));
    f.write(reinterpret_cast<const char*>(img.rgb.data()),
            static_cast<std::streamsize>(img.rgb.size()));
    if (!f.good()) {
        return Status::Error(ErrorCode::IoError, "failed writing PPM data");
    }
    return Status::Ok();
}

Status writePngFile(const std::string& path, const RgbImageU8& img) {
    if (!img.valid()) {
        return Status::Error(ErrorCode::InvalidArgument, "invalid RGB image for PNG write");
    }

    auto crc32Update = [](uint32_t crc, const uint8_t* data, size_t len) -> uint32_t {
        static const std::array<uint32_t, 256> kTable = []() {
            std::array<uint32_t, 256> t{};
            for (uint32_t i = 0; i < 256U; ++i) {
                uint32_t c = i;
                for (int k = 0; k < 8; ++k) {
                    c = (c & 1U) ? (0xEDB88320U ^ (c >> 1U)) : (c >> 1U);
                }
                t[i] = c;
            }
            return t;
        }();
        uint32_t c = crc;
        for (size_t i = 0; i < len; ++i) {
            c = kTable[(c ^ data[i]) & 0xFFU] ^ (c >> 8U);
        }
        return c;
    };

    auto pushU32BE = [](std::vector<uint8_t>& dst, uint32_t v) {
        dst.push_back(static_cast<uint8_t>((v >> 24U) & 0xFFU));
        dst.push_back(static_cast<uint8_t>((v >> 16U) & 0xFFU));
        dst.push_back(static_cast<uint8_t>((v >> 8U) & 0xFFU));
        dst.push_back(static_cast<uint8_t>(v & 0xFFU));
    };

    auto appendChunk = [&](std::vector<uint8_t>& out, const char type[4],
                           const uint8_t* data, size_t len) {
        pushU32BE(out, static_cast<uint32_t>(len));
        size_t type_pos = out.size();
        out.insert(out.end(), type, type + 4);
        if (len > 0) {
            out.insert(out.end(), data, data + len);
        }
        uint32_t crc = crc32Update(0xFFFFFFFFU, out.data() + type_pos, 4 + len) ^ 0xFFFFFFFFU;
        pushU32BE(out, crc);
    };

    size_t row_bytes = static_cast<size_t>(img.width) * 3U;
    size_t raw_size = static_cast<size_t>(img.height) * (1U + row_bytes);
    std::vector<uint8_t> scanlines;
    scanlines.reserve(raw_size);
    uint32_t adler_s1 = 1U;
    uint32_t adler_s2 = 0U;
    for (uint32_t y = 0; y < img.height; ++y) {
        scanlines.push_back(0U);
        adler_s1 = (adler_s1 + 0U) % 65521U;
        adler_s2 = (adler_s2 + adler_s1) % 65521U;
        const uint8_t* row = img.rgb.data() + static_cast<size_t>(y) * row_bytes;
        scanlines.insert(scanlines.end(), row, row + row_bytes);
        for (size_t i = 0; i < row_bytes; ++i) {
            adler_s1 += row[i];
            if (adler_s1 >= 65521U) adler_s1 -= 65521U;
            adler_s2 += adler_s1;
            if (adler_s2 >= 65521U) adler_s2 -= 65521U;
        }
    }

    std::vector<uint8_t> zlib_data;
    size_t num_blocks = (scanlines.size() + 65534U) / 65535U;
    zlib_data.reserve(2U + scanlines.size() + num_blocks * 5U + 4U);
    zlib_data.push_back(0x78U);
    zlib_data.push_back(0x01U);

    size_t offset = 0;
    while (offset < scanlines.size()) {
        size_t chunk = std::min<size_t>(65535U, scanlines.size() - offset);
        uint8_t bfinal = (offset + chunk >= scanlines.size()) ? 1U : 0U;
        zlib_data.push_back(bfinal);
        uint16_t len16 = static_cast<uint16_t>(chunk);
        uint16_t nlen16 = static_cast<uint16_t>(~len16);
        zlib_data.push_back(static_cast<uint8_t>(len16 & 0xFFU));
        zlib_data.push_back(static_cast<uint8_t>((len16 >> 8U) & 0xFFU));
        zlib_data.push_back(static_cast<uint8_t>(nlen16 & 0xFFU));
        zlib_data.push_back(static_cast<uint8_t>((nlen16 >> 8U) & 0xFFU));
        zlib_data.insert(zlib_data.end(), scanlines.begin() + static_cast<std::ptrdiff_t>(offset),
                         scanlines.begin() + static_cast<std::ptrdiff_t>(offset + chunk));
        offset += chunk;
    }
    pushU32BE(zlib_data, (adler_s2 << 16U) | adler_s1);

    std::vector<uint8_t> png;
    png.reserve(64U + zlib_data.size());
    static constexpr uint8_t kSig[8] = {0x89U, 0x50U, 0x4EU, 0x47U, 0x0DU, 0x0AU, 0x1AU, 0x0AU};
    png.insert(png.end(), kSig, kSig + 8);

    std::vector<uint8_t> ihdr;
    ihdr.reserve(13);
    pushU32BE(ihdr, img.width);
    pushU32BE(ihdr, img.height);
    ihdr.push_back(8U);
    ihdr.push_back(2U);
    ihdr.push_back(0U);
    ihdr.push_back(0U);
    ihdr.push_back(0U);
    appendChunk(png, "IHDR", ihdr.data(), ihdr.size());
    appendChunk(png, "IDAT", zlib_data.data(), zlib_data.size());
    appendChunk(png, "IEND", nullptr, 0);

    std::ofstream f(path, std::ios::binary | std::ios::trunc);
    if (!f.is_open()) {
        return Status::Error(ErrorCode::IoError, "failed to create PNG file: " + path);
    }
    f.write(reinterpret_cast<const char*>(png.data()), static_cast<std::streamsize>(png.size()));
    if (!f.good()) {
        return Status::Error(ErrorCode::IoError, "failed writing PNG data");
    }
    return Status::Ok();
}

Status remosaicQuadBayerRaw16(RawImage* raw) {
    if (!raw) {
        return Status::Error(ErrorCode::InvalidArgument, "null raw image");
    }
    if (!raw->is_quad_bayer) {
        return Status::Ok();
    }
    if (raw->width < 4U || raw->height < 4U || (raw->width & 3U) != 0U ||
        (raw->height & 3U) != 0U) {
        return Status::Error(ErrorCode::InvalidArgument, "quad-bayer dimensions must be multiples of 4");
    }
    const size_t n_px = static_cast<size_t>(raw->width) * raw->height;
    if (raw->pixels.size() != n_px) {
        return Status::Error(ErrorCode::InvalidArgument, "unpacked raw pixels required for remosaic");
    }

    const uint32_t w = raw->width;
    const uint32_t h = raw->height;
    const uint32_t hw = w >> 1U;
    const uint32_t hh = h >> 1U;
    const uint32_t qw = w >> 2U;
    const uint32_t qh = h >> 2U;

    uint16_t* pix = raw->pixels.data();
    std::vector<uint16_t> binned(static_cast<size_t>(hw) * hh);
    TileWorkerPool& pool = TileWorkerPool::shared();
    auto binRows = [&](uint32_t y0, uint32_t y1, uint32_t) {
        for (uint32_t by = y0; by < y1; ++by) {
            const uint16_t* r0 = pix + static_cast<size_t>(by * 2U) * w;
            const uint16_t* r1 = r0 + w;
            uint16_t* dst_b = binned.data() + static_cast<size_t>(by) * hw;
            for (uint32_t bx = 0; bx < hw; ++bx) {
                const uint32_t x = bx * 2U;
                const uint32_t s = static_cast<uint32_t>(r0[x]) + static_cast<uint32_t>(r0[x + 1U]) +
                                   static_cast<uint32_t>(r1[x]) + static_cast<uint32_t>(r1[x + 1U]);
                dst_b[bx] = static_cast<uint16_t>((s + 2U) >> 2U);
            }
        }
    };
    if (hh >= 64U) {
        pool.parallelFor(0U, hh, 32U, binRows);
    } else {
        binRows(0U, hh, 0U);
    }

    struct AxisTap {
        uint32_t b0;
        uint32_t b1;
        int32_t w0;
        int32_t w1;
    };
    auto buildTaps = [](uint32_t dim, uint32_t qdim, uint32_t phase, std::vector<AxisTap>* out) {
        out->resize(dim);
        for (uint32_t i = 0; i < dim; ++i) {
            const uint32_t k = i >> 2U;
            const int32_t r = static_cast<int32_t>(i & 3U);
            const int32_t off = 2 * r - (4 * static_cast<int32_t>(phase) + 1);
            uint32_t k0 = 0U;
            uint32_t k1 = 0U;
            int32_t w0 = 0;
            int32_t w1 = 0;
            if (off < 0) {
                k0 = (k > 0U) ? (k - 1U) : 0U;
                k1 = k;
                w0 = -off;
                w1 = 8 + off;
            } else {
                k0 = k;
                k1 = (k + 1U < qdim) ? (k + 1U) : (qdim - 1U);
                w0 = 8 - off;
                w1 = off;
            }
            (*out)[i] = {k0 * 2U + phase, k1 * 2U + phase, w0, w1};
        }
    };

    std::vector<AxisTap> x_taps[2];
    std::vector<AxisTap> y_taps[2];
    buildTaps(w, qw, 0U, &x_taps[0]);
    buildTaps(w, qw, 1U, &x_taps[1]);
    buildTaps(h, qh, 0U, &y_taps[0]);
    buildTaps(h, qh, 1U, &y_taps[1]);

    const int32_t max_dn =
        raw->white_level > 0.0f
            ? static_cast<int32_t>(std::clamp(std::lround(raw->white_level), 1L, 65535L))
            : static_cast<int32_t>((raw->bit_depth > 0U && raw->bit_depth <= 16U)
                                       ? ((1U << raw->bit_depth) - 1U)
                                       : 65535U);

    auto remosaicRows = [&](uint32_t y0, uint32_t y1, uint32_t) {
        for (uint32_t y = y0; y < y1; ++y) {
            const uint32_t tpy = y & 1U;
            const uint32_t spy = (y >> 1U) & 1U;
            const AxisTap& ty = y_taps[tpy][y];
            const AxisTap& sy = y_taps[spy][y];
            const uint16_t* tb0 = binned.data() + static_cast<size_t>(ty.b0) * hw;
            const uint16_t* tb1 = binned.data() + static_cast<size_t>(ty.b1) * hw;
            const uint16_t* sb0 = binned.data() + static_cast<size_t>(sy.b0) * hw;
            const uint16_t* sb1 = binned.data() + static_cast<size_t>(sy.b1) * hw;
            uint16_t* row = pix + static_cast<size_t>(y) * w;

            for (uint32_t x = 0; x < w; ++x) {
                const uint32_t tpx = x & 1U;
                const uint32_t spx = (x >> 1U) & 1U;
                if (spx == tpx && spy == tpy) {
                    continue;
                }
                const AxisTap& tx = x_taps[tpx][x];
                const AxisTap& sx = x_taps[spx][x];
                const int32_t t0 = tx.w0 * static_cast<int32_t>(tb0[tx.b0]) +
                                   tx.w1 * static_cast<int32_t>(tb0[tx.b1]);
                const int32_t t1 = tx.w0 * static_cast<int32_t>(tb1[tx.b0]) +
                                   tx.w1 * static_cast<int32_t>(tb1[tx.b1]);
                const int32_t target_base = (ty.w0 * t0 + ty.w1 * t1 + 32) >> 6;

                const int32_t u0 = sx.w0 * static_cast<int32_t>(sb0[sx.b0]) +
                                   sx.w1 * static_cast<int32_t>(sb0[sx.b1]);
                const int32_t u1 = sx.w0 * static_cast<int32_t>(sb1[sx.b0]) +
                                   sx.w1 * static_cast<int32_t>(sb1[sx.b1]);
                const int32_t same_base = (sy.w0 * u0 + sy.w1 * u1 + 32) >> 6;

                const int32_t val = target_base + (static_cast<int32_t>(row[x]) - same_base);
                row[x] = static_cast<uint16_t>(std::clamp(val, 0, max_dn));
            }
        }
    };
    if (h >= 128U) {
        pool.parallelFor(0U, h, 32U, remosaicRows);
    } else {
        remosaicRows(0U, h, 0U);
    }

    raw->is_quad_bayer = false;
    return Status::Ok();
}

}
