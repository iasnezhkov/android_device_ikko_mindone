/*
 * SPDX-FileCopyrightText: 2026 The LineageOS Project
 * SPDX-License-Identifier: Apache-2.0
 */

#pragma once

#include "Types.h"

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace mindone::cam {

Status unpackMipiRaw10(const uint8_t* src, size_t src_bytes, uint32_t width, uint32_t height,
                       uint32_t stride_bytes, std::vector<uint16_t>* out_pixels);

Status unpackMipiRaw10Scalar(const uint8_t* src, size_t src_bytes, uint32_t width, uint32_t height,
                             uint32_t stride_bytes, std::vector<uint16_t>* out_pixels);

Status unpackMtkRaw10(const uint8_t* src, size_t src_bytes, uint32_t width, uint32_t height,
                      uint32_t stride_bytes, std::vector<uint16_t>* out_pixels);

Status ensureUnpackedRaw16(RawImage* raw);

Status remosaicQuadBayerRaw16(RawImage* raw);

Status packMipiRaw10(const uint16_t* src, uint32_t width, uint32_t height,
                     std::vector<uint8_t>* out_packed);

Status packMtkRaw10(const uint16_t* src, uint32_t width, uint32_t height,
                    std::vector<uint8_t>* out_packed);

Status readDngFile(const std::string& path, RawImage* out_raw, DngMetadata* out_meta);

Status readDngCrop(const std::string& path, Rect crop, RawImage* out_raw, DngMetadata* out_meta);

Status writeDngFile(const std::string& path, const RawImage& raw, const DngMetadata& meta);

Status writePpmFile(const std::string& path, const RgbImageU8& img);

Status writePngFile(const std::string& path, const RgbImageU8& img);

}
