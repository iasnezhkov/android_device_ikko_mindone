/*
 * SPDX-FileCopyrightText: 2026 The LineageOS Project
 * SPDX-License-Identifier: Apache-2.0
 */

#include "color.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

namespace camcolor {
namespace {

constexpr double kPi = 3.14159265358979323846;

constexpr unsigned kCcmBits = 13;
constexpr double kCcmUnit = 512.0;
constexpr int32_t kCcmMin = -4096;
constexpr int32_t kCcmMax = 4095;
constexpr double kCcmLimit = 8.0;
constexpr uint8_t kCcmReg[9] = {0, 0, 1, 2, 2, 3, 4, 4, 5};
constexpr uint8_t kCcmShift[9] = {0, 16, 0, 0, 16, 0, 0, 16, 0};
constexpr double kLuma709[3] = {0.2126, 0.7152, 0.0722};

constexpr double kCctMin = 2000.0;
constexpr double kCctMax = 10000.0;

constexpr unsigned kGgmBits = 10;
constexpr uint32_t kGgmMask = 0x3ff;
constexpr int32_t kGgmMax = 1023;

constexpr double kG2cxPivot = 512.0;

constexpr size_t kColorSatWord = 4;
constexpr size_t kColorContrastWord = 5;
constexpr uint32_t kColorFieldMask = 0x3ff;
constexpr int32_t kColorFieldMax = 255;

constexpr size_t kYnrCaptureOffset = 0x28394;
constexpr size_t kYnrStride = 208;
constexpr size_t kHfgCaptureOffset = 0x5d634;
constexpr size_t kHfgStride = 116;
constexpr size_t kCnrSceneOffset = 0xcf514;
constexpr size_t kCnrCaptureOffset = 0xd0394;
constexpr size_t kCnr50mpOffset = 0xd0e74;
constexpr size_t kCnrStride = 116;
constexpr size_t kEePreviewOffset = 0x107f54;
constexpr size_t kEeCaptureOffset = 0x109054;
constexpr size_t kEe50mpOffset = 0x109d14;
constexpr size_t kEeStride = 136;
constexpr size_t kNr3dOffset = 0x13d574;
constexpr size_t kNr3dStride = 132;
constexpr size_t kAbfCaptureOffset = 0x17e514;
constexpr size_t kAbfStride = 40;
constexpr size_t kDngValidOffset = 0x2b7e44;
constexpr size_t kDngCcmOffset = 0x2b7e48;
constexpr size_t kDngAwbOffset = 0x2b7ea8;
constexpr size_t kNoiseRefOffset = 0x4d29ac;
constexpr size_t kNoiseProfileOffset = 0x4d29b0;
constexpr size_t kAePlineMapCount = 3;
constexpr size_t kAePlineMapBytes = 0x5a0;
constexpr size_t kAePlineMapRows = 30;
constexpr size_t kAePlineMapCols = 12;
constexpr size_t kAePlineTableOffset = 0x10e0;
constexpr size_t kAePlineTableCount = 50;
constexpr size_t kAePlineTableStride = 0x1928;
constexpr size_t kAePlineCopyOffset = 4;
constexpr size_t kAePlineCopyBytes = kAePlineTableStride - kAePlineCopyOffset - 8;
constexpr size_t kAePline60HzOffset = 0x20;
constexpr size_t kAePline50HzOffset = 0xca0;
constexpr uint32_t kAePlineMaxRows = 200;
constexpr size_t kAwbNvramOffset = 0x17a8e8;
constexpr size_t kAwbNvramStride = 0x3858;
constexpr size_t kAwbNvramCount = 5;
constexpr size_t kAwbD65Offset = 0x054;
constexpr size_t kAwbOrigXyOffset = 0x0c0;
constexpr size_t kAwbRotXyOffset = 0x100;
constexpr size_t kAwbLightGainOffset = 0x140;
constexpr size_t kAwbRotMatrixOffset = 0x1a0;
constexpr size_t kAwbRefGainOffset = 0x1b4;
constexpr size_t kAwbRefGainCount = 5;
constexpr size_t kAwbWinOffset = 0x1f0;
constexpr size_t kAwbPresetGainOffset = 0x300;
constexpr size_t kAwbCctOffset = 0x360;
constexpr size_t kAwbCctXrOffset = kAwbCctOffset + 5 * 4;
constexpr size_t kAwbCctCount = 5;
constexpr size_t kAwbPrefGainOffset = 0x3dc;
constexpr size_t kAwbPrefGainCount = 8 * 23;
constexpr size_t kAwbExtraGainOffset = 0x1064;
constexpr size_t kAwbExtraAreaOffset = 0x1070;
constexpr size_t kAwbExtraStride = 0x78;
constexpr size_t kAwbExtraCount = 16;
constexpr int64_t kAwbScaleRNum = 1340;
constexpr int64_t kAwbScaleRDen = 1369;
constexpr int64_t kAwbScaleBNum = 955;
constexpr int64_t kAwbScaleBDen = 1017;
constexpr int32_t kAwbDx = 15;
constexpr int32_t kAwbDy = 31;
constexpr int32_t kAwbDxr = 21;
constexpr int32_t kAwbDyr = 28;
constexpr int64_t kLegacyV1AwbScaleRNum = 1148;
constexpr int64_t kLegacyV1AwbScaleRDen = 1212;
constexpr int64_t kLegacyV1AwbScaleBNum = 1074;
constexpr int64_t kLegacyV1AwbScaleBDen = 1261;
constexpr int32_t kLegacyV1AwbDx = 39;
constexpr int32_t kLegacyV1AwbDy = 79;
constexpr int32_t kLegacyV1AwbDxr = 54;
constexpr int32_t kLegacyV1AwbDyr = 70;
constexpr int64_t kLegacyV2AwbScaleRNum = 1410;
constexpr int64_t kLegacyV2AwbScaleRDen = 1369;
constexpr int64_t kLegacyV2AwbScaleBNum = 960;
constexpr int64_t kLegacyV2AwbScaleBDen = 1017;
constexpr int32_t kLegacyV2AwbDx = 32;
constexpr int32_t kLegacyV2AwbDy = 10;
constexpr int32_t kLegacyV2AwbDxr = 34;
constexpr int32_t kLegacyV2AwbDyr = 4;
constexpr int32_t kDonorRotMatrix[5] = {11, 251, 50, -183, 128};
constexpr int32_t kDonorCctTable[10] = {2300, 2850, 3750, 5100, 6500, -451, -371, -216, -129, 0};
constexpr int32_t kLegacyV2CctTable[10] = {2300, 2850, 3750, 5100, 6500, -417, -337, -182, -95, 34};
constexpr int32_t kPatchedCctTable[10] = {2300, 2850, 3750, 5100, 6500, -430, -350, -188, -73, 21};

struct AwbLightOverride {
    size_t index;
    int32_t gain_r;
    int32_t gain_b;
    int32_t orig_x;
    int32_t orig_y;
    int32_t rot_x;
    int32_t rot_y;
};

constexpr AwbLightOverride kAwbLightOverrides[3] = {
        {3, 1108, 1362, -76, -646, -201, -619},
        {4, 1202, 1308, -31, -662, -160, -643},
        {5, 1178, 1088, 29, -586, -86, -580},
};

struct AwbWinOverride {
    size_t index;
    int32_t right;
    int32_t left;
    int32_t upper;
    int32_t lower;
};

constexpr AwbWinOverride kAwbWinOverrides[4] = {
        {3, -149, -270, -518, -634},
        {4, -97, -270, -634, -690},
        {5, 38, -149, -518, -634},
        {7, 38, -97, -634, -690},
};

struct AwbRefGainOverride {
    size_t index;
    int32_t gain_r;
    int32_t gain_b;
};

constexpr AwbRefGainOverride kAwbRefGainOverrides[2] = {
        {1, 1176, 1088},
        {2, 1105, 1154},
};

constexpr size_t kLensAfTableOffset = 0x000c;
constexpr size_t kLensAfTableStride = 0x3b2c;
constexpr size_t kLensAfStillIndex = 0;
constexpr size_t kLensAfSharedIndex = 1;
constexpr size_t kLensAfVideoIndices[2] = {2, 3};

struct LensAfSimpleFieldFix {
    size_t offset;
    int32_t stock;
    int32_t patched;
};

struct LensAfFieldFix {
    size_t offset;
    int32_t stock;
    int32_t legacy_v1;
    int32_t legacy_v2;
    int32_t patched;
};

constexpr LensAfSimpleFieldFix kLensAfStillFixes[12] = {
        {0x052c, 55, 62},         {0x0548, 35, 42},         {0x0554, 40, 45},
        {0x06ac, 200210, 150160}, {0x06c0, 200200, 150150}, {0x0e38, 55, 70},
        {0x0e40, 60, 75},         {0x0e44, 50, 65},         {0x0e74, 0, 80},
        {0x0e78, 0, 85},          {0x0e94, 4, 3},           {0x0efc, 40, 45},
};

constexpr LensAfSimpleFieldFix kLensAfSharedFixes[9] = {
        {0x0548, 35, 40},         {0x06ac, 200210, 170180}, {0x06c0, 200200, 170170},
        {0x0e38, 55, 65},         {0x0e40, 60, 68},         {0x0e44, 50, 60},
        {0x0e74, 0, 80},          {0x0e78, 0, 85},          {0x0e94, 4, 3},
};

constexpr LensAfFieldFix kLensAfVideoFixes[21] = {
        {0x0518, 90, 95, 94, 94},       {0x051c, 96, 98, 97, 97},
        {0x052c, 55, 45, 48, 48},       {0x0548, 35, 30, 35, 35},
        {0x0554, 40, 30, 40, 40},       {0x063c, 20, 50, 30, 30},
        {0x0640, 2, 5, 3, 3},           {0x064c, 15, 12, 18, 18},
        {0x0664, 100, 120, 100, 100},   {0x0678, 5, 8, 5, 5},
        {0x0914, 15, 45, 25, 25},       {0x0920, 3010, 3020, 3015, 3015},
        {0x0924, 2002, 3003, 2002, 2002}, {0x092c, 2300, 3500, 2600, 2600},
        {0x0930, 3, 5, 3, 3},           {0x0984, 400, 700, 500, 500},
        {0x0e38, 55, 40, 50, 50},       {0x0e40, 60, 40, 50, 50},
        {0x0e74, 0, 0, 0, 65},          {0x0e78, 0, 0, 0, 70},
        {0x0efc, 40, 20, 35, 35},
};

enum class LensAfTableState {
    Stock,
    LegacyPatched,
    Patched,
    Unknown,
};

constexpr size_t kStrobePfDutyOffset = 0x118;
constexpr size_t kStrobeMfDutyMaxOffset = 0x11c;
constexpr size_t kStrobeMfDutyMinOffset = 0x120;
constexpr size_t kStrobeVbatLowOffset = 0x128;
constexpr size_t kStrobePfDutyLowOffset = 0x12c;
constexpr size_t kStrobeMfDutyMaxLowOffset = 0x130;
constexpr size_t kStrobeMfDutyMinLowOffset = 0x134;
constexpr size_t kStrobePfDutySubOffset = 0x13c;
constexpr size_t kStrobeMfDutyMaxSubOffset = 0x140;
constexpr size_t kStrobeMfDutyMinSubOffset = 0x144;
constexpr size_t kStrobeDutyMinOffsets[3] = {
        kStrobeMfDutyMinOffset,
        kStrobeMfDutyMinLowOffset,
        kStrobeMfDutyMinSubOffset,
};
constexpr int32_t kStrobeDutyMinPatched = 6;

constexpr size_t kFlashCaliHeaderOffset = 0x008;
constexpr size_t kFlashCaliYTabOffset = 0x018;
constexpr size_t kFlashCaliWbGainOffset = 0xc98;
constexpr size_t kFlashCaliDutyCount = 30;
constexpr size_t kFlashCaliTorchDutyCount = 7;
constexpr int16_t kFlashCaliTorchY = 5685;
constexpr int16_t kFlashCaliStrobeY = 9999;
constexpr int16_t kFlashCaliWbR = 1349;
constexpr int16_t kFlashCaliWbB = 1235;

struct AePlineEntry {
    uint32_t exposure_us;
    uint32_t afe_gain;
    uint32_t isp_gain;
    uint32_t misc;
};

struct AePlineTier {
    uint32_t exposure_us;
    uint32_t afe_cap;
    uint32_t isp_cap;
};

constexpr size_t kAeStillSlots[4] = {1, 2, 6, 11};
constexpr size_t kAeVideoSlot = 3;
constexpr int32_t kAeEisPlineIds[2] = {36, 35};
constexpr AePlineTier kAeVideo60[2] = {
        {33299u, 16384u, 4096u},
        {41663u, 16384u, 4096u},
};
constexpr AePlineTier kAeVideo50[2] = {
        {29996u, 16384u, 4096u},
        {40006u, 16384u, 4096u},
};
constexpr AePlineTier kAeMotion60[3] = {
        {8331u, 4096u, 1024u},
        {16661u, 8192u, 1024u},
        {41663u, 16384u, 2048u},
};
constexpr AePlineTier kAeMotion50[3] = {
        {9999u, 4096u, 1024u},
        {19997u, 8192u, 1024u},
        {40006u, 16384u, 2048u},
};
constexpr AePlineTier kAe4Cell60[3] = {
        {8331u, 4096u, 1024u},
        {16661u, 8192u, 1024u},
        {41663u, 15360u, 1024u},
};
constexpr AePlineTier kAe4Cell50[3] = {
        {9999u, 4096u, 1024u},
        {19997u, 8192u, 1024u},
        {40006u, 15360u, 1024u},
};

struct Field {
    uint8_t reg;
    uint8_t shift;
    uint8_t bits;
    int32_t limit;
};

constexpr Field kG2cxFields[12] = {
        {0, 0, 11, 1023}, {0, 16, 11, 1023}, {1, 0, 11, 1023}, {1, 16, 11, 1023},
        {2, 0, 11, 1023}, {2, 16, 11, 1023}, {3, 0, 11, 1023}, {3, 16, 10, 511},
        {4, 0, 11, 1023}, {4, 16, 11, 1023}, {5, 0, 11, 1023}, {5, 16, 10, 511},
};

constexpr size_t kMaxLine = 1024;
constexpr uint32_t kMaxMask = 0x3f;

int32_t sign_extend(uint32_t value, unsigned bits) {
    const uint32_t mask = (1u << bits) - 1u;
    const uint32_t sign = 1u << (bits - 1u);
    return static_cast<int32_t>((value & mask) ^ sign) - static_cast<int32_t>(sign);
}

uint32_t put_field(uint32_t reg, unsigned shift, unsigned bits, int32_t value) {
    const uint32_t mask = ((1u << bits) - 1u) << shift;
    return (reg & ~mask) | ((static_cast<uint32_t>(value) << shift) & mask);
}

int32_t round_clamp(double value, int32_t low, int32_t high) {
    if (!(value > low)) {
        return low;
    }
    if (!(value < high)) {
        return high;
    }
    return static_cast<int32_t>(lround(value));
}

double clamp01(double value) {
    if (!(value > 0.0)) {
        return 0.0;
    }
    return value < 1.0 ? value : 1.0;
}

uint32_t read_u32(const uint8_t* ptr) {
    uint32_t value = 0;
    memcpy(&value, ptr, sizeof(value));
    return value;
}

void write_u32(uint8_t* ptr, uint32_t value) {
    memcpy(ptr, &value, sizeof(value));
}

int16_t read_i16(const uint8_t* ptr) {
    int16_t value = 0;
    memcpy(&value, ptr, sizeof(value));
    return value;
}

void write_i16(uint8_t* ptr, int16_t value) {
    memcpy(ptr, &value, sizeof(value));
}

int32_t read_i32(const uint8_t* ptr) {
    int32_t value = 0;
    memcpy(&value, ptr, sizeof(value));
    return value;
}

void write_i32(uint8_t* ptr, int32_t value) {
    memcpy(ptr, &value, sizeof(value));
}

double read_f64(const uint8_t* ptr) {
    double value = 0.0;
    memcpy(&value, ptr, sizeof(value));
    return value;
}

void write_f64(uint8_t* ptr, double value) {
    memcpy(ptr, &value, sizeof(value));
}

void multiply(const double* a, const double* b, double* out) {
    for (size_t row = 0; row < 3; ++row) {
        for (size_t column = 0; column < 3; ++column) {
            double sum = 0.0;
            for (size_t k = 0; k < 3; ++k) {
                sum += a[row * 3 + k] * b[k * 3 + column];
            }
            out[row * 3 + column] = sum;
        }
    }
}

bool is_identity_matrix(const double* matrix) {
    for (size_t i = 0; i < 9; ++i) {
        if (matrix[i] != (i % 4 == 0 ? 1.0 : 0.0)) {
            return false;
        }
    }
    return true;
}

void normalize_rows(double* matrix) {
    for (size_t row = 0; row < 3; ++row) {
        const double sum = matrix[row * 3] + matrix[row * 3 + 1] + matrix[row * 3 + 2];
        if (fabs(sum) > 1e-6) {
            const double inv = 1.0 / sum;
            matrix[row * 3] *= inv;
            matrix[row * 3 + 1] *= inv;
            matrix[row * 3 + 2] *= inv;
        }
    }
}

void interpolate_cct(const CcmParams& params, int32_t cct_kelvin, double* out) {
    double k = static_cast<double>(cct_kelvin);
    if (k < kCctMin) {
        k = kCctMin;
    } else if (k > kCctMax) {
        k = kCctMax;
    }
    if (params.cct_count == 1 || k <= params.cct_kelvin[0]) {
        memcpy(out, params.cct_matrix[0], 9 * sizeof(double));
        normalize_rows(out);
        return;
    }
    if (k >= params.cct_kelvin[params.cct_count - 1]) {
        memcpy(out, params.cct_matrix[params.cct_count - 1], 9 * sizeof(double));
        normalize_rows(out);
        return;
    }
    for (size_t i = 1; i < params.cct_count; ++i) {
        if (k <= params.cct_kelvin[i]) {
            const double m0 = 1e6 / params.cct_kelvin[i - 1];
            const double m1 = 1e6 / params.cct_kelvin[i];
            const double mk = 1e6 / k;
            const double t = clamp01((m0 - mk) / (m0 - m1));
            for (size_t j = 0; j < 9; ++j) {
                out[j] = params.cct_matrix[i - 1][j] +
                         t * (params.cct_matrix[i][j] - params.cct_matrix[i - 1][j]);
            }
            normalize_rows(out);
            return;
        }
    }
    memcpy(out, params.cct_matrix[params.cct_count - 1], 9 * sizeof(double));
    normalize_rows(out);
}

double interpolate(const GgmParams& params, double value) {
    for (size_t i = 1; i < params.curve_points; ++i) {
        if (value <= params.curve_x[i]) {
            const double x0 = params.curve_x[i - 1];
            const double y0 = params.curve_y[i - 1];
            const double t = (value - x0) / (params.curve_x[i] - x0);
            return y0 + t * (params.curve_y[i] - y0);
        }
    }
    return params.curve_y[params.curve_points - 1];
}

double tone(const GgmParams& params, size_t channel, double value) {
    if (params.contrast != 0.0) {
        value -= params.contrast * sin(2.0 * kPi * value) / (2.0 * kPi);
    }
    if (params.gamma[channel] != 1.0) {
        value = pow(clamp01(value), 1.0 / params.gamma[channel]);
    }
    if (params.curve_points > 0) {
        value = interpolate(params, clamp01(value));
    }
    value = params.black + (params.white - params.black) * value;
    return value * params.gain[channel];
}

struct Parser {
    size_t line;
    char* error;
    size_t error_size;

    bool fail(const char* what, const char* key) {
        snprintf(error, error_size, "line %zu: %s: %s", line, key, what);
        return false;
    }
};

const char* skip_separators(const char* p) {
    while (*p == ' ' || *p == '\t' || *p == ',') {
        ++p;
    }
    return p;
}

bool parse_number(const char** cursor, double* out) {
    char* end = nullptr;
    const double value = strtod(*cursor, &end);
    if (end == *cursor || !isfinite(value)) {
        return false;
    }
    *out = value;
    *cursor = end;
    return true;
}

bool parse_list(const char* value, double* out, size_t max_count, size_t* count) {
    *count = 0;
    const char* p = skip_separators(value);
    while (*p != '\0') {
        if (*count == max_count || !parse_number(&p, &out[*count])) {
            return false;
        }
        ++*count;
        p = skip_separators(p);
    }
    return true;
}

bool parse_pairs(const char* value, double* x, double* y, size_t max_count, size_t* count) {
    *count = 0;
    const char* p = skip_separators(value);
    while (*p != '\0') {
        if (*count == max_count || !parse_number(&p, &x[*count]) || *p != ':') {
            return false;
        }
        ++p;
        if (!parse_number(&p, &y[*count])) {
            return false;
        }
        ++*count;
        p = skip_separators(p);
    }
    return true;
}

bool in_range(const double* values, size_t count, double low, double high) {
    for (size_t i = 0; i < count; ++i) {
        if (values[i] < low || values[i] > high) {
            return false;
        }
    }
    return true;
}

bool parse_scalar(Parser* parser, const char* key, const char* value, double low, double high,
                  double* out) {
    size_t count = 0;
    if (!parse_list(value, out, 1, &count) || count != 1) {
        return parser->fail("expected one number", key);
    }
    if (!in_range(out, 1, low, high)) {
        return parser->fail("out of range", key);
    }
    return true;
}

bool parse_triple(Parser* parser, const char* key, const char* value, double low, double high,
                  double* out) {
    size_t count = 0;
    if (!parse_list(value, out, 3, &count) || (count != 1 && count != 3)) {
        return parser->fail("expected one or three numbers", key);
    }
    if (count == 1) {
        out[1] = out[0];
        out[2] = out[0];
    }
    if (!in_range(out, 3, low, high)) {
        return parser->fail("out of range", key);
    }
    return true;
}

bool parse_matrix(Parser* parser, const char* key, const char* value, double* out) {
    size_t count = 0;
    if (!parse_list(value, out, 9, &count) || count != 9) {
        return parser->fail("expected nine numbers", key);
    }
    if (!in_range(out, 9, -kCcmLimit, kCcmLimit)) {
        return parser->fail("out of range", key);
    }
    return true;
}

bool parse_cct_entry(Parser* parser, const char* key, const char* value, CcmParams* ccm) {
    double items[10];
    size_t count = 0;
    if (!parse_list(value, items, 10, &count) || count != 10) {
        return parser->fail("expected kelvin and nine numbers", key);
    }
    if (items[0] < 1000.0 || items[0] > 20000.0 || !in_range(items + 1, 9, -kCcmLimit, kCcmLimit)) {
        return parser->fail("out of range", key);
    }
    if (ccm->cct_count >= kCctMax) {
        return parser->fail("too many cct entries", key);
    }
    const size_t idx = ccm->cct_count++;
    ccm->cct_kelvin[idx] = items[0];
    memcpy(ccm->cct_matrix[idx], items + 1, 9 * sizeof(double));
    return true;
}

bool parse_iso_desat(Parser* parser, const char* key, const char* value, CcmParams* ccm) {
    double items[3];
    size_t count = 0;
    if (!parse_list(value, items, 3, &count) || count != 3) {
        return parser->fail("expected start_iso end_iso min_sat", key);
    }
    if (items[0] < 100.0 || !(items[1] > items[0]) || items[2] < 0.0 || items[2] > 1.0) {
        return parser->fail("out of range", key);
    }
    ccm->has_iso_desat = true;
    ccm->iso_desat_start = items[0];
    ccm->iso_desat_end = items[1];
    ccm->iso_desat_min = items[2];
    return true;
}

bool parse_mask(Parser* parser, const char* key, const char* value, uint32_t* out) {
    char* end = nullptr;
    const unsigned long mask = strtoul(value, &end, 0);
    if (end == value || *skip_separators(end) != '\0' || mask > kMaxMask) {
        return parser->fail("expected a mask 0..0x3f", key);
    }
    *out = static_cast<uint32_t>(mask);
    return true;
}

bool parse_curve(Parser* parser, const char* key, const char* value, GgmParams* ggm) {
    size_t count = 0;
    if (!parse_pairs(value, ggm->curve_x, ggm->curve_y, kCurveMax, &count) || count < 2) {
        return parser->fail("expected 2..33 points x:y", key);
    }
    if (ggm->curve_x[0] != 0.0 || ggm->curve_x[count - 1] != 1.0 ||
        !in_range(ggm->curve_y, count, 0.0, 1.0)) {
        return parser->fail("points must span x 0..1 with y in 0..1", key);
    }
    for (size_t i = 1; i < count; ++i) {
        if (!(ggm->curve_x[i] > ggm->curve_x[i - 1]) || ggm->curve_y[i] < ggm->curve_y[i - 1]) {
            return parser->fail("x must increase and y must not decrease", key);
        }
    }
    ggm->curve_points = count;
    return true;
}

bool parse_entry(Parser* parser, const char* key, const char* value, Config* config) {
    double flag = 0.0;
    if (strcmp(key, "log") == 0) {
        if (!parse_scalar(parser, key, value, 0.0, 1.0, &flag)) {
            return false;
        }
        config->log = flag != 0.0;
        return true;
    }
    if (strcmp(key, "nvram.patch") == 0) {
        if (!parse_scalar(parser, key, value, 0.0, 1.0, &flag)) {
            return false;
        }
        config->nvram_patch = flag != 0.0;
        return true;
    }
    if (strcmp(key, "ae.street") == 0) {
        if (!parse_scalar(parser, key, value, 0.0, 2.0, &flag)) {
            return false;
        }
        if (floor(flag) != flag) {
            return parser->fail("expected integer 0, 1, or 2", key);
        }
        config->ae_street = static_cast<int>(flag);
        return true;
    }
    CcmParams& ccm = config->ccm;
    GgmParams& ggm = config->ggm;
    HsbcParams& hsbc = config->hsbc;
    ColorParams& color = config->color;
    if (strcmp(key, "ccm.mask") == 0) {
        return parse_mask(parser, key, value, &ccm.mask);
    }
    if (strcmp(key, "ccm.override") == 0) {
        ccm.has_override = true;
        return parse_matrix(parser, key, value, ccm.override_matrix);
    }
    if (strcmp(key, "ccm.matrix") == 0) {
        return parse_matrix(parser, key, value, ccm.matrix);
    }
    if (strcmp(key, "ccm.saturation") == 0) {
        return parse_scalar(parser, key, value, 0.0, 4.0, &ccm.saturation);
    }
    if (strncmp(key, "ccm.cct.", 8) == 0 && key[8] >= '0' && key[8] <= '5' && key[9] == '\0') {
        return parse_cct_entry(parser, key, value, &ccm);
    }
    if (strcmp(key, "ccm.iso_desat") == 0) {
        return parse_iso_desat(parser, key, value, &ccm);
    }
    if (strcmp(key, "ggm.mask") == 0) {
        return parse_mask(parser, key, value, &ggm.mask);
    }
    if (strcmp(key, "ggm.contrast") == 0) {
        return parse_scalar(parser, key, value, -0.95, 0.95, &ggm.contrast);
    }
    if (strcmp(key, "ggm.gamma") == 0) {
        return parse_triple(parser, key, value, 0.1, 10.0, ggm.gamma);
    }
    if (strcmp(key, "ggm.curve") == 0) {
        return parse_curve(parser, key, value, &ggm);
    }
    if (strcmp(key, "ggm.preview_curve") == 0) {
        return parse_curve(parser, key, value, &config->ggm_preview);
    }
    if (strcmp(key, "ggm.black") == 0) {
        return parse_scalar(parser, key, value, 0.0, 0.5, &ggm.black);
    }
    if (strcmp(key, "ggm.white") == 0) {
        return parse_scalar(parser, key, value, 0.5, 1.0, &ggm.white);
    }
    if (strcmp(key, "ggm.gain") == 0) {
        return parse_triple(parser, key, value, 0.01, 4.0, ggm.gain);
    }
    if (strcmp(key, "hsbc.saturation") == 0) {
        return parse_scalar(parser, key, value, 0.0, 4.0, &hsbc.saturation);
    }
    if (strcmp(key, "hsbc.hue") == 0) {
        return parse_scalar(parser, key, value, -180.0, 180.0, &hsbc.hue);
    }
    if (strcmp(key, "hsbc.brightness") == 0) {
        return parse_scalar(parser, key, value, -1023.0, 1023.0, &hsbc.brightness);
    }
    if (strcmp(key, "hsbc.contrast") == 0) {
        return parse_scalar(parser, key, value, 0.0, 4.0, &hsbc.contrast);
    }
    if (strcmp(key, "hsbc.cb_offset") == 0) {
        return parse_scalar(parser, key, value, -511.0, 511.0, &hsbc.cb_offset);
    }
    if (strcmp(key, "hsbc.cr_offset") == 0) {
        return parse_scalar(parser, key, value, -511.0, 511.0, &hsbc.cr_offset);
    }
    if (strcmp(key, "color.contrast") == 0) {
        return parse_scalar(parser, key, value, 0.5, 2.0, &color.contrast);
    }
    if (strcmp(key, "color.saturation") == 0) {
        return parse_scalar(parser, key, value, 0.0, 2.0, &color.saturation);
    }
    return parser->fail("unknown key", key);
}

void sort_cct_entries(CcmParams* ccm) {
    for (size_t i = 1; i < ccm->cct_count; ++i) {
        const double kelvin = ccm->cct_kelvin[i];
        double matrix[9];
        memcpy(matrix, ccm->cct_matrix[i], sizeof(matrix));
        size_t j = i;
        while (j > 0 && ccm->cct_kelvin[j - 1] > kelvin) {
            ccm->cct_kelvin[j] = ccm->cct_kelvin[j - 1];
            memcpy(ccm->cct_matrix[j], ccm->cct_matrix[j - 1], sizeof(matrix));
            --j;
        }
        ccm->cct_kelvin[j] = kelvin;
        memcpy(ccm->cct_matrix[j], matrix, sizeof(matrix));
    }
}

char* trim(char* begin, char* end) {
    while (begin < end && (*begin == ' ' || *begin == '\t' || *begin == '\r')) {
        ++begin;
    }
    while (end > begin && (end[-1] == ' ' || end[-1] == '\t' || end[-1] == '\r')) {
        --end;
    }
    *end = '\0';
    return begin;
}

enum class AwbTableState {
    Donor,
    LegacyV1,
    LegacyV2,
    Patched,
    Unknown,
};

bool gain_equals(const uint8_t* ptr, int32_t r, int32_t g, int32_t b) {
    return read_i32(ptr) == r && read_i32(ptr + 4) == g && read_i32(ptr + 8) == b;
}

bool win_equals(const uint8_t* ptr, int32_t right, int32_t left, int32_t upper, int32_t lower) {
    return read_i32(ptr) == right && read_i32(ptr + 4) == left && read_i32(ptr + 8) == upper &&
           read_i32(ptr + 12) == lower;
}

bool xy_equals(const uint8_t* ptr, int32_t x, int32_t y) {
    return read_i32(ptr) == x && read_i32(ptr + 4) == y;
}

bool i32_array_equals(const uint8_t* ptr, const int32_t* expected, size_t count) {
    for (size_t i = 0; i < count; ++i) {
        if (read_i32(ptr + i * 4) != expected[i]) {
            return false;
        }
    }
    return true;
}

int32_t scale_awb_channel(int32_t value, int64_t num, int64_t den) {
    const int64_t scaled = (static_cast<int64_t>(value) * num + den / 2) / den;
    if (scaled < 1) {
        return 1;
    }
    if (scaled > 8191) {
        return 8191;
    }
    return static_cast<int32_t>(scaled);
}

void scale_awb_gain(uint8_t* ptr, int64_t r_num, int64_t r_den, int64_t b_num, int64_t b_den) {
    const int32_t r = read_i32(ptr);
    const int32_t g = read_i32(ptr + 4);
    const int32_t b = read_i32(ptr + 8);
    if (g != 512 || (r == 512 && b == 512) || r <= 0 || b <= 0) {
        return;
    }
    write_i32(ptr, scale_awb_channel(r, r_num, r_den));
    write_i32(ptr + 8, scale_awb_channel(b, b_num, b_den));
}

bool is_awb_win_sentinel(const uint8_t* ptr) {
    int32_t w[4];
    for (size_t i = 0; i < 4; ++i) {
        w[i] = read_i32(ptr + i * 4);
        if (w[i] >= 4096 || w[i] <= -4096) {
            return true;
        }
    }
    return (w[0] == 0 && w[1] == 0 && w[2] == 0 && w[3] == 0) || w[0] < w[1] || w[2] < w[3];
}

void shift_awb_win(uint8_t* ptr, int32_t dxr, int32_t dyr) {
    if (is_awb_win_sentinel(ptr)) {
        return;
    }
    write_i32(ptr + 0, read_i32(ptr + 0) + dxr);
    write_i32(ptr + 4, read_i32(ptr + 4) + dxr);
    write_i32(ptr + 8, read_i32(ptr + 8) + dyr);
    write_i32(ptr + 12, read_i32(ptr + 12) + dyr);
}

bool pref_gains_valid(const uint8_t* base) {
    for (size_t k = 0; k < kAwbPrefGainCount; ++k) {
        const uint8_t* ptr = base + kAwbPrefGainOffset + k * 12;
        const int32_t r = read_i32(ptr);
        const int32_t g = read_i32(ptr + 4);
        const int32_t b = read_i32(ptr + 8);
        if (g != 512 || r < 256 || r > 1024 || b < 256 || b > 1024) {
            return false;
        }
    }
    return true;
}

bool pref_gains_neutral(const uint8_t* base) {
    for (size_t k = 0; k < kAwbPrefGainCount; ++k) {
        if (!gain_equals(base + kAwbPrefGainOffset + k * 12, 512, 512, 512)) {
            return false;
        }
    }
    return true;
}

bool xy_in_range(int32_t x, int32_t y) {
    return x > -4096 && x < 4096 && y > -4096 && y < 4096;
}

bool xy_coords_valid(const uint8_t* base) {
    for (size_t k = 1; k < 8; ++k) {
        const uint8_t* oxy = base + kAwbOrigXyOffset + k * 8;
        if (!xy_in_range(read_i32(oxy), read_i32(oxy + 4))) {
            return false;
        }
        const uint8_t* rxy = base + kAwbRotXyOffset + k * 8;
        if (!xy_in_range(read_i32(rxy), read_i32(rxy + 4))) {
            return false;
        }
    }
    return true;
}

void transform_awb_table(uint8_t* base, int64_t r_num, int64_t r_den, int64_t b_num, int64_t b_den,
                         int32_t dx, int32_t dy, int32_t dxr, int32_t dyr) {
    scale_awb_gain(base + kAwbD65Offset, r_num, r_den, b_num, b_den);
    for (size_t k = 0; k < 8; ++k) {
        scale_awb_gain(base + kAwbLightGainOffset + k * 12, r_num, r_den, b_num, b_den);
        scale_awb_gain(base + kAwbPresetGainOffset + k * 12, r_num, r_den, b_num, b_den);
    }
    for (size_t k = 0; k < kAwbRefGainCount; ++k) {
        scale_awb_gain(base + kAwbRefGainOffset + k * 12, r_num, r_den, b_num, b_den);
    }
    for (size_t k = 0; k < kAwbExtraCount; ++k) {
        scale_awb_gain(base + kAwbExtraGainOffset + k * kAwbExtraStride, r_num, r_den, b_num,
                       b_den);
        shift_awb_win(base + kAwbExtraAreaOffset + k * kAwbExtraStride, dxr, dyr);
    }
    for (size_t k = 1; k < 8; ++k) {
        uint8_t* oxy = base + kAwbOrigXyOffset + k * 8;
        const int32_t ox = read_i32(oxy);
        const int32_t oy = read_i32(oxy + 4);
        if ((ox != 0 || oy != 0) && xy_in_range(ox, oy)) {
            write_i32(oxy, ox + dx);
            write_i32(oxy + 4, oy + dy);
        }
        uint8_t* rxy = base + kAwbRotXyOffset + k * 8;
        const int32_t rx = read_i32(rxy);
        const int32_t ry = read_i32(rxy + 4);
        if ((rx != 0 || ry != 0) && xy_in_range(rx, ry)) {
            write_i32(rxy, rx + dxr);
            write_i32(rxy + 4, ry + dyr);
        }
    }
    for (size_t k = 1; k < 16; ++k) {
        shift_awb_win(base + kAwbWinOffset + k * 16, dxr, dyr);
    }
}

void apply_awb_v3_overrides(uint8_t* base) {
    for (const AwbLightOverride& ov : kAwbLightOverrides) {
        uint8_t* gain = base + kAwbLightGainOffset + ov.index * 12;
        write_i32(gain, ov.gain_r);
        write_i32(gain + 4, 512);
        write_i32(gain + 8, ov.gain_b);
        uint8_t* oxy = base + kAwbOrigXyOffset + ov.index * 8;
        write_i32(oxy, ov.orig_x);
        write_i32(oxy + 4, ov.orig_y);
        uint8_t* rxy = base + kAwbRotXyOffset + ov.index * 8;
        write_i32(rxy, ov.rot_x);
        write_i32(rxy + 4, ov.rot_y);
    }
    for (const AwbWinOverride& ov : kAwbWinOverrides) {
        uint8_t* win = base + kAwbWinOffset + ov.index * 16;
        write_i32(win + 0, ov.right);
        write_i32(win + 4, ov.left);
        write_i32(win + 8, ov.upper);
        write_i32(win + 12, ov.lower);
    }
    for (const AwbRefGainOverride& ov : kAwbRefGainOverrides) {
        uint8_t* ref = base + kAwbRefGainOffset + ov.index * 12;
        write_i32(ref, ov.gain_r);
        write_i32(ref + 4, 512);
        write_i32(ref + 8, ov.gain_b);
    }
}

bool is_donor_awb_geometry(const uint8_t* base) {
    return xy_coords_valid(base) && i32_array_equals(base + kAwbCctOffset, kDonorCctTable, 10) &&
           gain_equals(base + kAwbD65Offset, 1369, 512, 1017) &&
           gain_equals(base + kAwbLightGainOffset + 3 * 12, 1183, 512, 1516) &&
           gain_equals(base + kAwbLightGainOffset + 4 * 12, 1282, 512, 1456) &&
           gain_equals(base + kAwbLightGainOffset + 5 * 12, 1212, 512, 1261) &&
           gain_equals(base + kAwbLightGainOffset + 6 * 12, 1369, 512, 1017) &&
           win_equals(base + kAwbWinOffset + 16, -291, -637, -555, -659) &&
           xy_equals(base + kAwbRotXyOffset + 6 * 8, -13, -626);
}

AwbTableState classify_awb_table(const uint8_t* base) {
    if (!i32_array_equals(base + kAwbRotMatrixOffset, kDonorRotMatrix, 5) ||
        !xy_coords_valid(base)) {
        return AwbTableState::Unknown;
    }
    if (i32_array_equals(base + kAwbCctOffset, kDonorCctTable, 10) && pref_gains_valid(base) &&
        gain_equals(base + kAwbPrefGainOffset + 23 * 12, 518, 512, 502)) {
        if (is_donor_awb_geometry(base)) {
            return AwbTableState::Donor;
        }
        if (gain_equals(base + kAwbD65Offset, 1297, 512, 866) &&
            gain_equals(base + kAwbLightGainOffset + 3 * 12, 1121, 512, 1291) &&
            gain_equals(base + kAwbLightGainOffset + 4 * 12, 1214, 512, 1240) &&
            gain_equals(base + kAwbLightGainOffset + 5 * 12, 1148, 512, 1074) &&
            gain_equals(base + kAwbLightGainOffset + 6 * 12, 1297, 512, 866) &&
            win_equals(base + kAwbWinOffset + 16, -237, -583, -485, -589) &&
            xy_equals(base + kAwbRotXyOffset + 6 * 8, 41, -556)) {
            return AwbTableState::LegacyV1;
        }
    }
    if (i32_array_equals(base + kAwbCctOffset, kLegacyV2CctTable, 10) &&
        pref_gains_neutral(base) && gain_equals(base + kAwbD65Offset, 1410, 512, 960) &&
        gain_equals(base + kAwbLightGainOffset + 3 * 12, 1218, 512, 1431) &&
        gain_equals(base + kAwbLightGainOffset + 4 * 12, 1320, 512, 1374) &&
        gain_equals(base + kAwbLightGainOffset + 5 * 12, 1248, 512, 1190) &&
        gain_equals(base + kAwbLightGainOffset + 6 * 12, 1410, 512, 960) &&
        win_equals(base + kAwbWinOffset + 16, -257, -603, -551, -655) &&
        xy_equals(base + kAwbRotXyOffset + 6 * 8, 21, -622)) {
        return AwbTableState::LegacyV2;
    }
    if (i32_array_equals(base + kAwbCctOffset, kPatchedCctTable, 10) && pref_gains_neutral(base) &&
        gain_equals(base + kAwbD65Offset, 1340, 512, 955) &&
        gain_equals(base + kAwbLightGainOffset + 3 * 12, 1108, 512, 1362) &&
        gain_equals(base + kAwbLightGainOffset + 4 * 12, 1202, 512, 1308) &&
        gain_equals(base + kAwbLightGainOffset + 5 * 12, 1178, 512, 1088) &&
        gain_equals(base + kAwbLightGainOffset + 6 * 12, 1340, 512, 955) &&
        gain_equals(base + kAwbRefGainOffset + 0 * 12, 1340, 512, 955) &&
        gain_equals(base + kAwbRefGainOffset + 1 * 12, 1176, 512, 1088) &&
        gain_equals(base + kAwbRefGainOffset + 2 * 12, 1105, 512, 1154) &&
        xy_equals(base + kAwbOrigXyOffset + 3 * 8, -76, -646) &&
        xy_equals(base + kAwbOrigXyOffset + 4 * 8, -31, -662) &&
        xy_equals(base + kAwbOrigXyOffset + 5 * 8, 29, -586) &&
        xy_equals(base + kAwbRotXyOffset + 3 * 8, -201, -619) &&
        xy_equals(base + kAwbRotXyOffset + 4 * 8, -160, -643) &&
        xy_equals(base + kAwbRotXyOffset + 5 * 8, -86, -580) &&
        xy_equals(base + kAwbRotXyOffset + 6 * 8, 8, -598) &&
        win_equals(base + kAwbWinOffset + 1 * 16, -270, -616, -527, -631) &&
        win_equals(base + kAwbWinOffset + 3 * 16, -149, -270, -518, -634) &&
        win_equals(base + kAwbWinOffset + 4 * 16, -97, -270, -634, -690) &&
        win_equals(base + kAwbWinOffset + 5 * 16, 38, -149, -518, -634) &&
        win_equals(base + kAwbWinOffset + 7 * 16, 38, -97, -634, -690)) {
        return AwbTableState::Patched;
    }
    return AwbTableState::Unknown;
}

uint64_t ae_exposure(const AePlineEntry& entry) {
    return static_cast<uint64_t>(entry.exposure_us) * static_cast<uint64_t>(entry.afe_gain) *
           static_cast<uint64_t>(entry.isp_gain);
}

uint64_t ae_tier_cap(const AePlineTier& tier) {
    return static_cast<uint64_t>(tier.exposure_us) * static_cast<uint64_t>(tier.afe_cap) *
           static_cast<uint64_t>(tier.isp_cap);
}

uint32_t clamp_u32(uint32_t value, uint32_t low, uint32_t high) {
    if (value < low) {
        return low;
    }
    return value > high ? high : value;
}

uint32_t round_quantize(uint64_t num, uint64_t den, uint32_t step) {
    const uint64_t q = den * static_cast<uint64_t>(step);
    return static_cast<uint32_t>(((num + q / 2) / q) * static_cast<uint64_t>(step));
}

int map_ae_row(const AePlineEntry& src, const AePlineTier* tiers, size_t tier_count,
               AePlineEntry* dst) {
    *dst = src;
    const uint64_t e0 = ae_exposure(src);
    size_t k = 0;
    while (k < tier_count && e0 > ae_tier_cap(tiers[k])) {
        ++k;
    }
    if (k == tier_count || tiers[k].exposure_us > src.exposure_us ||
        e0 < (static_cast<uint64_t>(tiers[k].exposure_us) << 20)) {
        return -1;
    }
    const AePlineTier& tier = tiers[k];
    uint32_t afe = clamp_u32(round_quantize(e0, static_cast<uint64_t>(tier.exposure_us) << 10, 16u),
                             1024u, tier.afe_cap);
    uint32_t isp =
            afe < tier.afe_cap
                    ? 1024u
                    : clamp_u32(round_quantize(e0,
                                               static_cast<uint64_t>(tier.exposure_us) *
                                                       static_cast<uint64_t>(afe),
                                               8u),
                                1024u, tier.isp_cap);
    if (k > 0 &&
        static_cast<uint64_t>(tier.exposure_us) * static_cast<uint64_t>(afe) *
                        static_cast<uint64_t>(isp) <=
                ae_tier_cap(tiers[k - 1])) {
        if (afe < tier.afe_cap) {
            afe += 16u;
        } else {
            isp += 8u;
        }
    }
    dst->exposure_us = tier.exposure_us;
    dst->afe_gain = afe;
    dst->isp_gain = isp;
    return static_cast<int>(k);
}

void patch_ae_array(uint8_t* ptr, uint32_t count, const AePlineTier* tiers, size_t tier_count,
                    size_t freq_idx, uint32_t* rows_changed, bool track_tiers,
                    AePlinePatchStats* stats) {
    AePlineEntry prev_src = {};
    AePlineEntry prev_dst = {};
    for (uint32_t i = 0; i < count; ++i) {
        AePlineEntry src;
        AePlineEntry dst;
        memcpy(&src, ptr + static_cast<size_t>(i) * sizeof(AePlineEntry), sizeof(src));
        const uint64_t e_src = ae_exposure(src);
        if (e_src == 0) {
            ++stats->bad_rows;
            return;
        }
        const int tier_idx = map_ae_row(src, tiers, tier_count, &dst);
        const uint64_t e_dst = ae_exposure(dst);
        const double rel_err =
                fabs(static_cast<double>(e_dst) - static_cast<double>(e_src)) /
                static_cast<double>(e_src);
        if (rel_err > stats->max_rel_err) {
            stats->max_rel_err = rel_err;
        }
        if (dst.exposure_us > src.exposure_us) {
            ++stats->longer_shutter;
        }
        if (track_tiers && tier_idx >= 0 && tier_idx < 3) {
            ++stats->rows_tier[freq_idx][tier_idx];
        }
        if (memcmp(&src, &dst, sizeof(src)) != 0) {
            ++(*rows_changed);
            memcpy(ptr + static_cast<size_t>(i) * sizeof(AePlineEntry), &dst, sizeof(dst));
        }
        if (i > 0 && e_src > ae_exposure(prev_src) && e_dst <= ae_exposure(prev_dst)) {
            ++stats->mono_violations;
        }
        prev_src = src;
        prev_dst = dst;
    }
}

uint8_t* find_ae_table(uint8_t* buf, int32_t eid, AePlinePatchStats* stats) {
    uint8_t* hit = nullptr;
    uint32_t count = 0;
    for (size_t i = 0; i < kAePlineTableCount; ++i) {
        uint8_t* entry = buf + kAePlineTableOffset + i * kAePlineTableStride;
        if (read_i32(entry) == eid && read_u32(entry + 4) > 0u) {
            hit = entry;
            ++count;
        }
    }
    if (count == 0) {
        ++stats->eids_missing;
    } else if (count > 1) {
        ++stats->eids_dup;
    }
    return count == 1 ? hit : nullptr;
}

bool contains_i32(const int32_t* arr, size_t count, int32_t value) {
    for (size_t i = 0; i < count; ++i) {
        if (arr[i] == value) {
            return true;
        }
    }
    return false;
}

bool contains_size(const size_t* arr, size_t count, size_t value) {
    for (size_t i = 0; i < count; ++i) {
        if (arr[i] == value) {
            return true;
        }
    }
    return false;
}

LensAfTableState classify_lens_af_simple_table(const uint8_t* base,
                                               const LensAfSimpleFieldFix* fixes, size_t count) {
    if (read_i32(base + 0x0518) != 90 || read_i32(base + 0x051c) != 96) {
        return LensAfTableState::Unknown;
    }
    bool all_stock = true;
    bool all_patched = true;
    for (size_t i = 0; i < count; ++i) {
        const int32_t value = read_i32(base + fixes[i].offset);
        if (value != fixes[i].stock) {
            all_stock = false;
        }
        if (value != fixes[i].patched) {
            all_patched = false;
        }
    }
    if (all_stock) {
        return LensAfTableState::Stock;
    }
    if (all_patched) {
        return LensAfTableState::Patched;
    }
    return LensAfTableState::Unknown;
}

LensAfTableState classify_lens_af_table(const uint8_t* base) {
    bool all_stock = true;
    bool all_legacy_v1 = true;
    bool all_legacy_v2 = true;
    bool all_patched = true;
    for (const LensAfFieldFix& fix : kLensAfVideoFixes) {
        const int32_t value = read_i32(base + fix.offset);
        if (value != fix.stock) {
            all_stock = false;
        }
        if (value != fix.legacy_v1) {
            all_legacy_v1 = false;
        }
        if (value != fix.legacy_v2) {
            all_legacy_v2 = false;
        }
        if (value != fix.patched) {
            all_patched = false;
        }
    }
    if (all_stock) {
        return LensAfTableState::Stock;
    }
    if (all_legacy_v1 || all_legacy_v2) {
        return LensAfTableState::LegacyPatched;
    }
    if (all_patched) {
        return LensAfTableState::Patched;
    }
    return LensAfTableState::Unknown;
}

}

void config_default(Config* config) {
    memset(config, 0, sizeof(*config));
    config->nvram_patch = true;
    config->ccm.mask = 1u << 3;
    config->ccm.saturation = 1.0;
    for (size_t i = 0; i < 9; ++i) {
        config->ccm.matrix[i] = i % 4 == 0 ? 1.0 : 0.0;
    }
    config->ggm.mask = 1u << 5;
    config->ggm.white = 1.0;
    config->ggm_preview.mask = 1u << 5;
    config->ggm_preview.white = 1.0;
    for (size_t c = 0; c < 3; ++c) {
        config->ggm.gamma[c] = 1.0;
        config->ggm.gain[c] = 1.0;
        config->ggm_preview.gamma[c] = 1.0;
        config->ggm_preview.gain[c] = 1.0;
    }
    config->hsbc.saturation = 1.0;
    config->hsbc.contrast = 1.0;
    config->color.contrast = 1.0;
    config->color.saturation = 1.0;
}

bool config_parse(const char* text, size_t length, Config* config, char* error, size_t error_size) {
    Config parsed;
    config_default(&parsed);
    Parser parser = {0, error, error_size};
    size_t position = 0;
    while (position < length) {
        ++parser.line;
        size_t end = position;
        while (end < length && text[end] != '\n') {
            ++end;
        }
        if (end - position >= kMaxLine) {
            return parser.fail("line too long", "-");
        }
        if (memchr(text + position, '\0', end - position) != nullptr) {
            return parser.fail("NUL byte", "-");
        }
        char line[kMaxLine];
        memcpy(line, text + position, end - position);
        line[end - position] = '\0';
        position = end + 1;
        char* hash = strchr(line, '#');
        char* stop = hash != nullptr ? hash : line + strlen(line);
        char* content = trim(line, stop);
        if (*content == '\0') {
            continue;
        }
        char* equals = strchr(content, '=');
        if (equals == nullptr) {
            return parser.fail("expected key = value", content);
        }
        char* key = trim(content, equals);
        char* value = trim(equals + 1, equals + 1 + strlen(equals + 1));
        if (!parse_entry(&parser, key, value, &parsed)) {
            return false;
        }
    }
    if (!(parsed.ggm.white > parsed.ggm.black)) {
        parser.line = 0;
        return parser.fail("white must exceed black", "ggm.white");
    }
    sort_cct_entries(&parsed.ccm);
    for (size_t i = 1; i < parsed.ccm.cct_count; ++i) {
        if (parsed.ccm.cct_kelvin[i] == parsed.ccm.cct_kelvin[i - 1]) {
            parser.line = 0;
            return parser.fail("duplicate cct kelvin", "ccm.cct");
        }
    }
    parsed.ggm_preview.mask = parsed.ggm.mask;
    *config = parsed;
    return true;
}

bool ccm_is_identity(const CcmParams& params) {
    return !params.has_override && params.cct_count == 0 && !params.has_iso_desat &&
           params.saturation == 1.0 && is_identity_matrix(params.matrix);
}

bool ggm_is_identity(const GgmParams& params) {
    if (params.contrast != 0.0 || params.curve_points != 0 || params.black != 0.0 ||
        params.white != 1.0) {
        return false;
    }
    for (size_t c = 0; c < 3; ++c) {
        if (params.gamma[c] != 1.0 || params.gain[c] != 1.0) {
            return false;
        }
    }
    return true;
}

bool hsbc_is_identity(const HsbcParams& params) {
    return params.saturation == 1.0 && params.hue == 0.0 && params.brightness == 0.0 &&
           params.contrast == 1.0 && params.cb_offset == 0.0 && params.cr_offset == 0.0;
}

bool color_is_identity(const ColorParams& params) {
    return params.contrast == 1.0 && params.saturation == 1.0;
}

void ccm_decode(const uint32_t* regs, int32_t* coefficients) {
    for (size_t i = 0; i < 9; ++i) {
        coefficients[i] = sign_extend(regs[kCcmReg[i]] >> kCcmShift[i], kCcmBits);
    }
}

void ccm_apply_frame(const CcmParams& params, int32_t cct_kelvin, uint32_t iso, uint32_t* regs) {
    double base[9];
    if (params.cct_count > 0 && cct_kelvin > 0) {
        interpolate_cct(params, cct_kelvin, base);
    } else if (params.has_override) {
        memcpy(base, params.override_matrix, sizeof(base));
    } else {
        int32_t coefficients[9];
        ccm_decode(regs, coefficients);
        for (size_t i = 0; i < 9; ++i) {
            base[i] = coefficients[i] / kCcmUnit;
        }
    }
    double s = params.saturation;
    if (params.has_iso_desat && static_cast<double>(iso) > params.iso_desat_start) {
        const double t = clamp01((static_cast<double>(iso) - params.iso_desat_start) /
                                 (params.iso_desat_end - params.iso_desat_start));
        s *= 1.0 + t * (params.iso_desat_min - 1.0);
    }
    double saturation[9];
    for (size_t row = 0; row < 3; ++row) {
        for (size_t column = 0; column < 3; ++column) {
            saturation[row * 3 + column] = (1.0 - s) * kLuma709[column] + (row == column ? s : 0.0);
        }
    }
    double partial[9];
    double result[9];
    multiply(saturation, base, partial);
    multiply(params.matrix, partial, result);
    for (size_t i = 0; i < 9; ++i) {
        const int32_t value = round_clamp(result[i] * kCcmUnit, kCcmMin, kCcmMax);
        regs[kCcmReg[i]] = put_field(regs[kCcmReg[i]], kCcmShift[i], kCcmBits, value);
    }
}

void ccm_apply(const CcmParams& params, uint32_t* regs) {
    ccm_apply_frame(params, 0, 0, regs);
}

void ggm_apply(const GgmParams& params, uint32_t* regs) {
    for (size_t i = 0; i < kGgmWords; ++i) {
        uint32_t reg = regs[i];
        for (size_t channel = 0; channel < 3; ++channel) {
            const unsigned shift = static_cast<unsigned>(channel) * kGgmBits;
            const double value = static_cast<double>((reg >> shift) & kGgmMask) / kGgmMax;
            const int32_t out = round_clamp(tone(params, channel, value) * kGgmMax, 0, kGgmMax);
            reg = put_field(reg, shift, kGgmBits, out);
        }
        regs[i] = reg;
    }
}

void g2cx_decode(const uint32_t* regs, int32_t* fields) {
    for (size_t i = 0; i < 12; ++i) {
        const Field& field = kG2cxFields[i];
        fields[i] = sign_extend(regs[field.reg] >> field.shift, field.bits);
    }
}

void hsbc_apply(const HsbcParams& params, uint32_t* regs) {
    int32_t fields[12];
    g2cx_decode(regs, fields);
    double value[12];
    for (size_t i = 0; i < 12; ++i) {
        value[i] = fields[i];
    }
    const double contrast = params.contrast;
    for (size_t k = 0; k < 3; ++k) {
        value[k] *= contrast;
    }
    value[3] = contrast * value[3] + kG2cxPivot * (1.0 - contrast) + params.brightness;
    double cosine = 1.0;
    double sine = 0.0;
    if (params.hue != 0.0) {
        cosine = cos(params.hue * kPi / 180.0);
        sine = sin(params.hue * kPi / 180.0);
    }
    const double s = params.saturation;
    for (size_t k = 0; k < 4; ++k) {
        const double cb = value[4 + k];
        const double cr = value[8 + k];
        value[4 + k] = s * (cosine * cb - sine * cr);
        value[8 + k] = s * (sine * cb + cosine * cr);
    }
    value[7] += params.cb_offset;
    value[11] += params.cr_offset;
    for (size_t i = 0; i < 12; ++i) {
        const Field& field = kG2cxFields[i];
        const int32_t out = round_clamp(value[i], -field.limit, field.limit);
        regs[field.reg] = put_field(regs[field.reg], field.shift, field.bits, out);
    }
}

void color_apply(const ColorParams& params, uint32_t* regs) {
    if (params.saturation != 1.0) {
        const uint32_t current = regs[kColorSatWord] & kColorFieldMask;
        const int32_t scaled = round_clamp(current * params.saturation, 0, kColorFieldMax);
        regs[kColorSatWord] = put_field(regs[kColorSatWord], 0, 10, scaled);
    }
    if (params.contrast != 1.0) {
        const uint32_t current = regs[kColorContrastWord] & kColorFieldMask;
        const int32_t scaled = round_clamp(current * params.contrast, 0, kColorFieldMax);
        regs[kColorContrastWord] = put_field(regs[kColorContrastWord], 0, 10, scaled);
    }
}

bool caminfo_should_clear_awb_lock(CamInfoTracker* tracker, const void* self, int32_t ccm_mode,
                                   int32_t awb_lock) {
    const size_t used =
            tracker->count < kMaxCamInfoInstances ? tracker->count : kMaxCamInfoInstances;
    size_t slot = kMaxCamInfoInstances;
    for (size_t i = 0; i < used; ++i) {
        if (tracker->slots[i].self == self) {
            slot = i;
            break;
        }
    }
    if (slot == kMaxCamInfoInstances) {
        slot = tracker->count % kMaxCamInfoInstances;
        ++tracker->count;
        tracker->slots[slot].self = self;
        tracker->slots[slot].last_ccm_mode = ccm_mode;
        return false;
    }
    const bool exited_transform = tracker->slots[slot].last_ccm_mode == 0 && ccm_mode != 0;
    tracker->slots[slot].last_ccm_mode = ccm_mode;
    return exited_transform && awb_lock != 0;
}

void nvram_patch_isp(uint8_t* buf, size_t size, NvramPatchStats* stats) {
    memset(stats, 0, sizeof(*stats));
    if (buf == nullptr || size < kIspNvramSize) {
        return;
    }

    uint8_t* ynr = buf + kYnrCaptureOffset;
    if (read_u32(ynr + 14 * 4) == 0x23181109u &&
        read_u32(ynr + 2 * kYnrStride + 14 * 4) == 0x23181109u &&
        read_u32(ynr + 3 * kYnrStride + 14 * 4) == 0x100b0804u) {
        struct YnrIsoFix {
            uint32_t w14;
            uint32_t w16;
            uint32_t w18;
            uint32_t w19;
            uint32_t w20;
            uint32_t w21;
            uint32_t w22;
            uint32_t w27;
            uint32_t w28;
            uint32_t w30;
        };
        constexpr YnrIsoFix kYnrFixes[8] = {
                {0x07050301u, 0x05040201u, 0x04020101u, 0x01010000u, 0x06040301u, 0x05030201u,
                 0x03020101u, 0x01010000u, 0x0d090602u, 0x0c080602u},
                {0x0a070502u, 0x08060402u, 0x06040201u, 0x02010100u, 0x09060402u, 0x07050302u,
                 0x06040201u, 0x02010100u, 0x0d090602u, 0x0c080602u},
                {0x0e0a0703u, 0x0c080503u, 0x09060402u, 0x03020101u, 0x0c080603u, 0x0a070402u,
                 0x08050302u, 0x03020101u, 0x110c0804u, 0x0f0b0704u},
                {0x18110c06u, 0x130d0905u, 0x0e0a0704u, 0x07050302u, 0x150f0a05u, 0x110c0804u,
                 0x0c080603u, 0x06040302u, 0x18110c06u, 0x150f0a05u},
                {0x281c130au, 0x1d140e07u, 0x140e0a05u, 0x0c080603u, 0x24191109u, 0x1a120d06u,
                 0x120d0905u, 0x0b070503u, 0x25191209u, 0x21161008u},
                {0x3a281c0fu, 0x281c130au, 0x1b130d07u, 0x110c0804u, 0x3424190du, 0x24191109u,
                 0x18110c06u, 0x0f0b0704u, 0x2b1d140bu, 0x261a120au},
                {0x52392815u, 0x38271b0eu, 0x24191109u, 0x140e0a05u, 0x4a332413u, 0x3223180du,
                 0x20160f08u, 0x120d0905u, 0x2c22160cu, 0x30261c12u},
                {0x5c402d18u, 0x402c1f10u, 0x281c130au, 0x160f0b06u, 0x52392815u, 0x39281c0fu,
                 0x24191109u, 0x140e0a05u, 0x32261a0eu, 0x32281e14u},
        };
        for (size_t iso = 0; iso < 8; ++iso) {
            uint8_t* row = ynr + iso * kYnrStride;
            write_u32(row + 14 * 4, kYnrFixes[iso].w14);
            write_u32(row + 16 * 4, kYnrFixes[iso].w16);
            write_u32(row + 18 * 4, kYnrFixes[iso].w18);
            write_u32(row + 19 * 4, kYnrFixes[iso].w19);
            write_u32(row + 20 * 4, kYnrFixes[iso].w20);
            write_u32(row + 21 * 4, kYnrFixes[iso].w21);
            write_u32(row + 22 * 4, kYnrFixes[iso].w22);
            write_u32(row + 27 * 4, kYnrFixes[iso].w27);
            write_u32(row + 28 * 4, kYnrFixes[iso].w28);
            write_u32(row + 30 * 4, kYnrFixes[iso].w30);
        }
        stats->ynr_capture = true;
    }

    uint8_t* cnr = buf + kCnrCaptureOffset;
    if (read_u32(cnr + 10 * 4) == 0x0b080503u &&
        read_u32(cnr + 3 * kCnrStride + 10 * 4) == 0x17100b06u &&
        read_u32(cnr + 4 * kCnrStride + 10 * 4) == 0x110c0804u &&
        read_u32(cnr + 7 * kCnrStride + 13 * 4) == 0x0f0b0704u) {
        struct CnrIsoFix {
            uint32_t w10;
            uint32_t w11;
            uint32_t w12;
            uint32_t w13;
        };
        constexpr CnrIsoFix kCnrCapFixes[4] = {
                {0x25191209u, 0x21161008u, 0x25191209u, 0x21161008u},
                {0x38271b0eu, 0x3222180du, 0x38271b0eu, 0x3222180du},
                {0x50382714u, 0x48322312u, 0x50382714u, 0x48322312u},
                {0x64463019u, 0x5a3f2b16u, 0x64463019u, 0x5a3f2b16u},
        };
        for (size_t iso = 4; iso < 8; ++iso) {
            uint8_t* row = cnr + iso * kCnrStride;
            const CnrIsoFix& fix = kCnrCapFixes[iso - 4];
            write_u32(row + 10 * 4, fix.w10);
            write_u32(row + 11 * 4, fix.w11);
            write_u32(row + 12 * 4, fix.w12);
            write_u32(row + 13 * 4, fix.w13);
        }
        stats->cnr_capture = true;
    }

    uint8_t* cnr_scene = buf + kCnrSceneOffset;
    if (read_u32(cnr_scene + 0 * 4) == 0x010f0137u &&
        read_u32(cnr_scene + 4 * 4) == 0u &&
        read_u32(cnr_scene + 10 * 4) == 0u &&
        read_u32(cnr_scene + 1 * kCnrStride + 0 * 4) == 0x010f0136u &&
        read_u32(cnr_scene + 2 * kCnrStride + 10 * 4) == 0x25191209u) {
        struct CnrSceneFix {
            uint32_t w0;
            uint32_t w4;
            uint32_t w9;
            uint32_t w10;
            uint32_t w11;
            uint32_t w12;
            uint32_t w13;
        };
        constexpr CnrSceneFix kCnrSceneFixes[2] = {
                {0x010f0133u, 0x10101010u, 0x00281080u, 0x0b080503u, 0x0a070503u, 0x0b080503u,
                 0x0a070503u},
                {0x010f0133u, 0x10101010u, 0x00281080u, 0x130d0905u, 0x100b0804u, 0x130d0905u,
                 0x100b0804u},
        };
        for (size_t iso = 0; iso < 2; ++iso) {
            uint8_t* row = cnr_scene + iso * kCnrStride;
            const CnrSceneFix& fix = kCnrSceneFixes[iso];
            write_u32(row + 0 * 4, fix.w0);
            write_u32(row + 4 * 4, fix.w4);
            write_u32(row + 9 * 4, fix.w9);
            write_u32(row + 10 * 4, fix.w10);
            write_u32(row + 11 * 4, fix.w11);
            write_u32(row + 12 * 4, fix.w12);
            write_u32(row + 13 * 4, fix.w13);
        }
        stats->cnr_scene = true;
    }

    uint8_t* cnr_50mp = buf + kCnr50mpOffset;
    if (read_u32(cnr_50mp + 0 * 4) == 0x010f0103u &&
        read_u32(cnr_50mp + 4 * 4) == 0x08101010u &&
        read_u32(cnr_50mp + 10 * 4) == 0x06040302u &&
        read_u32(cnr_50mp + 3 * kCnrStride + 10 * 4) == 0x08060402u) {
        struct Cnr50mpFix {
            uint32_t w4;
            uint32_t w10;
            uint32_t w11;
            uint32_t w12;
            uint32_t w13;
        };
        constexpr Cnr50mpFix kCnr50mpFixes[4] = {
                {0x10101010u, 0x0e0a0704u, 0x0c090603u, 0x0e0a0704u, 0x0c090603u},
                {0x10101010u, 0x100b0804u, 0x0e0a0704u, 0x100b0804u, 0x0e0a0704u},
                {0x10101010u, 0x150f0a05u, 0x120d0905u, 0x150f0a05u, 0x120d0905u},
                {0x10101010u, 0x1a120d07u, 0x17100b06u, 0x1a120d07u, 0x17100b06u},
        };
        for (size_t iso = 0; iso < 4; ++iso) {
            uint8_t* row = cnr_50mp + iso * kCnrStride;
            const Cnr50mpFix& fix = kCnr50mpFixes[iso];
            write_u32(row + 4 * 4, fix.w4);
            write_u32(row + 10 * 4, fix.w10);
            write_u32(row + 11 * 4, fix.w11);
            write_u32(row + 12 * 4, fix.w12);
            write_u32(row + 13 * 4, fix.w13);
        }
        stats->cnr_50mp = true;
    }

    uint8_t* abf = buf + kAbfCaptureOffset;
    if (read_u32(abf + 0 * 4) == 0x00000601u &&
        read_u32(abf + 1 * 4) == 0x00000028u &&
        read_u32(abf + 3 * 4) == 0xba960100u &&
        read_u32(abf + 5 * 4) == 0xcdb88c84u &&
        read_u32(abf + 6 * 4) == 0x03f201ffu &&
        read_u32(abf + 9 * 4) == 0x00fafafau &&
        read_u32(abf + 7 * kAbfStride + 3 * 4) == 0xba960100u) {
        constexpr uint32_t kAbfWords[10] = {
                0x00000601u, 0x0000002cu, 0x014200beu, 0xfcec0100u, 0xd4c68a7eu,
                0xa8986c64u, 0x002000ffu, 0x0025002bu, 0x00200040u, 0x00dcdcdcu,
        };
        for (size_t iso = 0; iso < 8; ++iso) {
            uint8_t* row = abf + iso * kAbfStride;
            for (size_t w = 0; w < 10; ++w) {
                write_u32(row + w * 4, kAbfWords[w]);
            }
        }
        stats->abf_capture = true;
    }

    uint8_t* hfg = buf + kHfgCaptureOffset;
    if (read_u32(hfg) == 0u && read_u32(hfg + 1 * kHfgStride) == 0x147fu &&
        read_u32(hfg + 2 * kHfgStride) == 0x1455u && read_u32(hfg + 4 * kHfgStride) == 0x14a0u &&
        read_u32(hfg + 4 * kHfgStride + 5 * 4) == 3u) {
        for (size_t iso = 0; iso < 8; ++iso) {
            uint8_t* row = hfg + iso * kHfgStride;
            write_u32(row + 0 * 4, 0u);
            write_u32(row + 5 * 4, 0u);
            write_u32(row + 6 * 4, 0u);
        }
        stats->hfg_capture = true;
    }

    uint8_t* ee_cap = buf + kEeCaptureOffset;
    if (read_u32(ee_cap + 7 * 4) == 0x00320000u &&
        read_u32(ee_cap + 4 * kEeStride + 7 * 4) == 0x000b0000u) {
        struct EeCapFix {
            uint32_t w7;
            uint32_t w8;
            uint32_t w9;
            uint32_t w10;
            uint32_t w11;
            uint32_t clip;
        };
        constexpr EeCapFix kEeCapFixes[8] = {
                {0x001a0645u, 0x003a280fu, 0x00486004u, 0x003896fbu, 0x002000ffu, 8u},
                {0x00180640u, 0x0036280eu, 0x00446004u, 0x003496fbu, 0x002000ffu, 8u},
                {0x0016082cu, 0x0032280eu, 0x003e6003u, 0x003096fcu, 0x002000ffu, 7u},
                {0x00140828u, 0x002e280du, 0x00386003u, 0x002c96fcu, 0x002000ffu, 7u},
                {0x00001000u, 0x0018300cu, 0x00206402u, 0x001896fdu, 0x002000ffu, 8u},
                {0x00001200u, 0x00123408u, 0x00186802u, 0x001296feu, 0x002000ffu, 6u},
                {0x00001400u, 0x000c3805u, 0x00106c01u, 0x000c96feu, 0x002000ffu, 5u},
                {0x00001600u, 0x00083c03u, 0x000c7001u, 0x000896feu, 0x002000ffu, 4u},
        };
        for (size_t iso = 0; iso < 8; ++iso) {
            uint8_t* row = ee_cap + iso * kEeStride;
            write_u32(row + 7 * 4, kEeCapFixes[iso].w7);
            write_u32(row + 8 * 4, kEeCapFixes[iso].w8);
            write_u32(row + 9 * 4, kEeCapFixes[iso].w9);
            write_u32(row + 10 * 4, kEeCapFixes[iso].w10);
            write_u32(row + 11 * 4, kEeCapFixes[iso].w11);
            const uint32_t w14 = (read_u32(row + 14 * 4) & 0xffffff00u) | kEeCapFixes[iso].clip;
            write_u32(row + 14 * 4, w14);
        }
        stats->ee_capture = true;
    }

    uint8_t* ee_pre = buf + kEePreviewOffset;
    if (read_u32(ee_pre + 3 * 4) == 0x1fe60e16u && read_u32(ee_pre + 7 * 4) == 0x00dc0000u &&
        read_u32(ee_pre + 4 * kEeStride + 7 * 4) == 0u &&
        read_u32(ee_pre + 5 * kEeStride + 9 * 4) == 0x00c86428u) {
        struct EePreFix {
            uint32_t w3;
            uint32_t w7;
            uint32_t w8;
            uint32_t w9;
            uint32_t w10;
            uint32_t w11;
            uint32_t clip;
        };
        constexpr EePreFix kEePreFixes[8] = {
                {0x1fe6080cu, 0x00240660u, 0x0060281cu, 0x0080500du, 0x007878fdu, 0x002000feu, 0u},
                {0x1fe6080cu, 0x00240660u, 0x0060281cu, 0x0080500du, 0x007878fdu, 0x002000feu, 0u},
                {0x1fe6070bu, 0x00200840u, 0x0054281au, 0x0070500bu, 0x006878fdu, 0x002000feu, 0u},
                {0x1fe6070bu, 0x00200840u, 0x0054281au, 0x0070500bu, 0x006878fdu, 0x002000feu, 0u},
                {0x1fe30609u, 0x00001000u, 0x00203010u, 0x00306405u, 0x002496fcu, 0x002000ffu, 10u},
                {0x1fe20508u, 0x00001200u, 0x0016340au, 0x00206803u, 0x001896fdu, 0x002000ffu, 8u},
                {0x1fe20406u, 0x00001400u, 0x000e3806u, 0x00146c02u, 0x000e96feu, 0x002000ffu, 6u},
                {0x1fe10305u, 0x00001600u, 0x00083c03u, 0x000c7001u, 0x000896feu, 0x002000ffu, 5u},
        };
        for (size_t iso = 0; iso < 8; ++iso) {
            uint8_t* row = ee_pre + iso * kEeStride;
            write_u32(row + 3 * 4, kEePreFixes[iso].w3);
            write_u32(row + 7 * 4, kEePreFixes[iso].w7);
            write_u32(row + 8 * 4, kEePreFixes[iso].w8);
            write_u32(row + 9 * 4, kEePreFixes[iso].w9);
            write_u32(row + 10 * 4, kEePreFixes[iso].w10);
            write_u32(row + 11 * 4, kEePreFixes[iso].w11);
            if (kEePreFixes[iso].clip != 0u) {
                const uint32_t w14 =
                        (read_u32(row + 14 * 4) & 0xffffff00u) | kEePreFixes[iso].clip;
                write_u32(row + 14 * 4, w14);
            }
        }
        stats->ee_preview = true;
    }

    uint8_t* ee_50mp = buf + kEe50mpOffset;
    if (read_u32(ee_50mp + 7 * 4) == 0x00320000u &&
        read_u32(ee_50mp + 3 * kEeStride + 7 * 4) == 0x002f0000u &&
        read_u32(ee_50mp + 4 * kEeStride + 7 * 4) == 0x002d2315u) {
        struct Ee50mpFix {
            uint32_t w7;
            uint32_t w8;
            uint32_t w9;
            uint32_t w10;
            uint32_t w11;
            uint32_t clip;
        };
        constexpr Ee50mpFix kEe50mpFixes[4] = {
                {0x0016063bu, 0x0030280cu, 0x003a6003u, 0x002c96fcu, 0x002000ffu, 6u},
                {0x00140635u, 0x002c280bu, 0x00366003u, 0x002896fcu, 0x002000ffu, 6u},
                {0x00120824u, 0x0028280bu, 0x00306002u, 0x002496fcu, 0x002000ffu, 5u},
                {0x00100820u, 0x0024280au, 0x002c6002u, 0x002296fdu, 0x002000ffu, 5u},
        };
        for (size_t iso = 0; iso < 4; ++iso) {
            uint8_t* row = ee_50mp + iso * kEeStride;
            write_u32(row + 7 * 4, kEe50mpFixes[iso].w7);
            write_u32(row + 8 * 4, kEe50mpFixes[iso].w8);
            write_u32(row + 9 * 4, kEe50mpFixes[iso].w9);
            write_u32(row + 10 * 4, kEe50mpFixes[iso].w10);
            write_u32(row + 11 * 4, kEe50mpFixes[iso].w11);
            const uint32_t w14 = (read_u32(row + 14 * 4) & 0xffffff00u) | kEe50mpFixes[iso].clip;
            write_u32(row + 14 * 4, w14);
        }
        stats->ee_50mp = true;
    }

    uint8_t* nr3d = buf + kNr3dOffset;
    if (read_u32(nr3d) == 0x00100f10u && read_u32(nr3d + 4) == 0xc0000000u &&
        read_u32(nr3d + 4 * kNr3dStride) == 0x00100f10u &&
        read_u32(nr3d + 4 * kNr3dStride + 4) == 0xc0000000u &&
        read_u32(nr3d + kNr3dStride) == 0u && read_u32(nr3d + kNr3dStride + 4) == 0x80000000u) {
        for (size_t iso = 1; iso <= 2; ++iso) {
            uint8_t* dst = nr3d + iso * kNr3dStride;
            if (read_u32(dst) == 0u && read_u32(dst + 4) == 0x80000000u) {
                memcpy(dst, nr3d, kNr3dStride);
            }
        }
        for (size_t iso = 5; iso <= 7; ++iso) {
            uint8_t* dst = nr3d + iso * kNr3dStride;
            if (read_u32(dst) == 0u && read_u32(dst + 4) == 0x80000000u) {
                memcpy(dst, nr3d + 4 * kNr3dStride, kNr3dStride);
            }
        }
        stats->nr3d = true;
    }

    if (read_u32(buf + kDngValidOffset) == 1u &&
        read_u32(buf + kDngCcmOffset) == 0x1ece034eu &&
        read_i32(buf + kDngAwbOffset) == 1342) {
        constexpr uint32_t kDngCcmWords[4][6] = {
                {0x1ec8033du, 0x00001ffbu, 0x030a1f1au, 0x00001fdcu, 0x1ed70029u, 0x00000300u},
                {0x1edc0333u, 0x00001ff1u, 0x03151f0au, 0x00001fe1u, 0x1eb80024u, 0x00000324u},
                {0x1f050315u, 0x00001fe6u, 0x031f1efbu, 0x00001fe6u, 0x1e8f001fu, 0x00000352u},
                {0x1f5202c2u, 0x00001fecu, 0x02fb1f0au, 0x00001ffbu, 0x1e29000au, 0x000003cdu},
        };
        constexpr int32_t kDngAwbGains[4][3] = {
                {1306, 512, 983},
                {1162, 512, 1096},
                {1101, 512, 1459},
                {911, 512, 1869},
        };
        for (size_t i = 0; i < 4; ++i) {
            for (size_t w = 0; w < 6; ++w) {
                write_u32(buf + kDngCcmOffset + (i * 6 + w) * 4, kDngCcmWords[i][w]);
            }
            for (size_t c = 0; c < 3; ++c) {
                write_i32(buf + kDngAwbOffset + (i * 3 + c) * 4, kDngAwbGains[i][c]);
            }
        }
        stats->dng_ccm = true;
    }

    if (read_u32(buf + kNoiseRefOffset) == 3u && read_f64(buf + kNoiseProfileOffset + 24) < 0.0) {
        constexpr double kImx766Noise[4] = {5.50e-7, 0.0, 4.50e-9, 0.0};
        for (size_t ch = 0; ch < 4; ++ch) {
            for (size_t k = 0; k < 4; ++k) {
                write_f64(buf + kNoiseProfileOffset + (ch * 4 + k) * 8, kImx766Noise[k]);
            }
        }
        stats->noise_profile = true;
    }
}

void nvram_patch_3a(uint8_t* buf, size_t size, Awb3aPatchStats* stats) {
    memset(stats, 0, sizeof(*stats));
    if (buf == nullptr || size < k3aNvramSize) {
        stats->aborted = true;
        return;
    }

    const size_t total_bytes = kAwbNvramCount * kAwbNvramStride;
    uint8_t* work = static_cast<uint8_t*>(malloc(total_bytes));
    if (work == nullptr) {
        stats->aborted = true;
        return;
    }
    memcpy(work, buf + kAwbNvramOffset, total_bytes);

    for (size_t i = 0; i < kAwbNvramCount; ++i) {
        if (classify_awb_table(work + i * kAwbNvramStride) == AwbTableState::Unknown) {
            stats->aborted = true;
            free(work);
            return;
        }
    }

    for (size_t i = 0; i < kAwbNvramCount; ++i) {
        uint8_t* base = work + i * kAwbNvramStride;
        const AwbTableState state = classify_awb_table(base);
        if (state == AwbTableState::Patched) {
            ++stats->tables_already_patched;
            continue;
        }
        if (state == AwbTableState::LegacyV1) {
            transform_awb_table(base, kLegacyV1AwbScaleRDen, kLegacyV1AwbScaleRNum,
                                kLegacyV1AwbScaleBDen, kLegacyV1AwbScaleBNum, -kLegacyV1AwbDx,
                                -kLegacyV1AwbDy, -kLegacyV1AwbDxr, -kLegacyV1AwbDyr);
            if (classify_awb_table(base) != AwbTableState::Donor) {
                stats->tables_patched = 0;
                stats->tables_already_patched = 0;
                stats->aborted = true;
                free(work);
                return;
            }
        } else if (state == AwbTableState::LegacyV2) {
            transform_awb_table(base, kLegacyV2AwbScaleRDen, kLegacyV2AwbScaleRNum,
                                kLegacyV2AwbScaleBDen, kLegacyV2AwbScaleBNum, -kLegacyV2AwbDx,
                                -kLegacyV2AwbDy, -kLegacyV2AwbDxr, -kLegacyV2AwbDyr);
            for (size_t k = 0; k < kAwbCctCount; ++k) {
                uint8_t* xr = base + kAwbCctXrOffset + k * 4;
                write_i32(xr, read_i32(xr) - kLegacyV2AwbDxr);
            }
            if (!is_donor_awb_geometry(base) || !pref_gains_neutral(base)) {
                stats->tables_patched = 0;
                stats->tables_already_patched = 0;
                stats->aborted = true;
                free(work);
                return;
            }
        }

        transform_awb_table(base, kAwbScaleRNum, kAwbScaleRDen, kAwbScaleBNum, kAwbScaleBDen,
                            kAwbDx, kAwbDy, kAwbDxr, kAwbDyr);
        apply_awb_v3_overrides(base);
        for (size_t k = 0; k < 10; ++k) {
            write_i32(base + kAwbCctOffset + k * 4, kPatchedCctTable[k]);
        }
        for (size_t k = 0; k < kAwbPrefGainCount; ++k) {
            uint8_t* pref = base + kAwbPrefGainOffset + k * 12;
            write_i32(pref, 512);
            write_i32(pref + 4, 512);
            write_i32(pref + 8, 512);
        }

        if (classify_awb_table(base) != AwbTableState::Patched) {
            stats->tables_patched = 0;
            stats->tables_already_patched = 0;
            stats->aborted = true;
            free(work);
            return;
        }
        ++stats->tables_patched;
    }

    if (stats->tables_patched > 0) {
        memcpy(buf + kAwbNvramOffset, work, total_bytes);
    }
    free(work);
}

void nvram_patch_ae_pline(uint8_t* buf, size_t size, int street, AePlinePatchStats* stats) {
    memset(stats, 0, sizeof(*stats));
    for (size_t j = 0; j < 4; ++j) {
        stats->eid[j] = -1;
    }
    if (buf == nullptr || size < kAePlineSize || street < 0 || street > 2 || read_i32(buf) != 1) {
        stats->aborted = true;
        return;
    }

    uint8_t* work = static_cast<uint8_t*>(malloc(kAePlineSize));
    if (work == nullptr) {
        stats->aborted = true;
        return;
    }
    memcpy(work, buf, kAePlineSize);

    for (size_t j = 0; j < 4; ++j) {
        stats->eid[j] = read_i32(work + kAeStillSlots[j] * 4);
    }
    for (size_t m = 0; m < kAePlineMapCount; ++m) {
        for (size_t r = 0; r < kAePlineMapRows; ++r) {
            const uint8_t* row = work + m * kAePlineMapBytes + r * kAePlineMapCols * 4;
            bool empty = true;
            for (size_t s = 0; s < kAePlineMapCols; ++s) {
                if (read_i32(row + s * 4) != 0) {
                    empty = false;
                    break;
                }
            }
            if (empty) {
                continue;
            }
            for (size_t s = 1; s < kAePlineMapCols; ++s) {
                const int32_t id = read_i32(row + s * 4);
                if (!contains_i32(stats->eid, 4, id)) {
                    continue;
                }
                if (!contains_size(kAeStillSlots, 4, s)) {
                    ++stats->video_conflicts;
                } else if (m != 0 || r != 0) {
                    ++stats->shared_scene_refs;
                }
            }
        }
    }

    uint8_t* tabs[4];
    for (size_t j = 0; j < 4; ++j) {
        tabs[j] = find_ae_table(work, stats->eid[j], stats);
    }
    const int32_t video_eids[3] = {
            read_i32(work + kAeVideoSlot * 4),
            kAeEisPlineIds[0],
            kAeEisPlineIds[1],
    };
    for (size_t j = 0; j < 3; ++j) {
        if (contains_i32(stats->eid, 4, video_eids[j]) ||
            (j > 0 && contains_i32(video_eids, j, video_eids[j]))) {
            ++stats->video_conflicts;
        }
    }
    uint8_t* vtabs[3];
    for (size_t j = 0; j < 3; ++j) {
        vtabs[j] = find_ae_table(work, video_eids[j], stats);
    }
    if (stats->video_conflicts != 0 || stats->eids_missing != 0 || stats->eids_dup != 0) {
        stats->aborted = true;
        free(work);
        return;
    }

    const bool cap_valid = read_u32(tabs[1] + 4) == 162u && read_i32(tabs[1] + 12) == 103 &&
                           read_i32(tabs[1] + 16) == -57;
    const bool custom1_uncalibrated = read_u32(tabs[2] + 4) == 132u &&
                                      read_i32(tabs[2] + 12) == 117 &&
                                      read_i32(tabs[2] + 16) == -15;
    if (cap_valid && custom1_uncalibrated) {
        memcpy(tabs[2] + kAePlineCopyOffset, tabs[1] + kAePlineCopyOffset, kAePlineCopyBytes);
        stats->custom1_pline = true;
    }

    const bool video_valid = read_u32(vtabs[0] + 4) == 162u && read_i32(vtabs[0] + 12) == 103 &&
                             read_i32(vtabs[0] + 16) == -57;
    for (size_t j = 1; j < 3; ++j) {
        const bool eis_uncalibrated = read_u32(vtabs[j] + 4) == 132u &&
                                      read_i32(vtabs[j] + 12) == 117 &&
                                      read_i32(vtabs[j] + 16) == -15;
        if (video_valid && eis_uncalibrated) {
            memcpy(vtabs[j] + kAePlineCopyOffset, vtabs[0] + kAePlineCopyOffset,
                   kAePlineCopyBytes);
            stats->eis_pline = true;
        }
    }
    for (size_t j = 0; j < 3; ++j) {
        const uint32_t total = read_u32(vtabs[j] + 4);
        if (total == 0 || total > kAePlineMaxRows) {
            stats->aborted = true;
            free(work);
            return;
        }
        patch_ae_array(vtabs[j] + kAePline60HzOffset, total, kAeVideo60, 2, 0,
                       &stats->video_rows_changed[0], false, stats);
        patch_ae_array(vtabs[j] + kAePline50HzOffset, total, kAeVideo50, 2, 1,
                       &stats->video_rows_changed[1], false, stats);
        ++stats->video_eids_patched;
    }

    if (street > 0) {
        for (size_t j = 0; j < 4; ++j) {
            const uint32_t total = read_u32(tabs[j] + 4);
            if (total == 0 || total > kAePlineMaxRows) {
                stats->aborted = true;
                free(work);
                return;
            }
            const bool four_cell = (street == 2 || j == 2);
            patch_ae_array(tabs[j] + kAePline60HzOffset, total,
                           four_cell ? kAe4Cell60 : kAeMotion60, 3, 0, &stats->rows_changed[0],
                           true, stats);
            patch_ae_array(tabs[j] + kAePline50HzOffset, total,
                           four_cell ? kAe4Cell50 : kAeMotion50, 3, 1, &stats->rows_changed[1],
                           true, stats);
            ++stats->eids_patched;
        }
    }

    if (stats->bad_rows != 0 || stats->mono_violations != 0 || stats->longer_shutter != 0 ||
        stats->max_rel_err >= 0.015) {
        stats->aborted = true;
        free(work);
        return;
    }

    memcpy(buf, work, kAePlineSize);
    free(work);
}

void nvram_patch_lens(uint8_t* buf, size_t size, LensAfPatchStats* stats) {
    memset(stats, 0, sizeof(*stats));
    if (buf == nullptr || size < kLensNvramSize) {
        stats->aborted = true;
        return;
    }

    const uint8_t* still_base = buf + kLensAfTableOffset + kLensAfStillIndex * kLensAfTableStride;
    const LensAfTableState still_state = classify_lens_af_simple_table(
            still_base, kLensAfStillFixes, sizeof(kLensAfStillFixes) / sizeof(kLensAfStillFixes[0]));
    if (still_state == LensAfTableState::Unknown) {
        stats->aborted = true;
        return;
    }

    const uint8_t* shared_base = buf + kLensAfTableOffset + kLensAfSharedIndex * kLensAfTableStride;
    const LensAfTableState shared_state = classify_lens_af_simple_table(
            shared_base, kLensAfSharedFixes,
            sizeof(kLensAfSharedFixes) / sizeof(kLensAfSharedFixes[0]));
    if (shared_state == LensAfTableState::Unknown) {
        stats->aborted = true;
        return;
    }

    LensAfTableState video_states[2];
    for (size_t i = 0; i < 2; ++i) {
        const uint8_t* base = buf + kLensAfTableOffset + kLensAfVideoIndices[i] * kLensAfTableStride;
        video_states[i] = classify_lens_af_table(base);
        if (video_states[i] == LensAfTableState::Unknown) {
            stats->aborted = true;
            return;
        }
    }

    if (still_state == LensAfTableState::Patched) {
        ++stats->tables_already_patched;
    } else {
        uint8_t* base = buf + kLensAfTableOffset + kLensAfStillIndex * kLensAfTableStride;
        for (const LensAfSimpleFieldFix& fix : kLensAfStillFixes) {
            write_i32(base + fix.offset, fix.patched);
        }
        ++stats->tables_patched;
    }

    if (shared_state == LensAfTableState::Patched) {
        ++stats->tables_already_patched;
    } else {
        uint8_t* base = buf + kLensAfTableOffset + kLensAfSharedIndex * kLensAfTableStride;
        for (const LensAfSimpleFieldFix& fix : kLensAfSharedFixes) {
            write_i32(base + fix.offset, fix.patched);
        }
        ++stats->tables_patched;
    }

    for (size_t i = 0; i < 2; ++i) {
        if (video_states[i] == LensAfTableState::Patched) {
            ++stats->tables_already_patched;
            continue;
        }
        uint8_t* base = buf + kLensAfTableOffset + kLensAfVideoIndices[i] * kLensAfTableStride;
        for (const LensAfFieldFix& fix : kLensAfVideoFixes) {
            write_i32(base + fix.offset, fix.patched);
        }
        ++stats->tables_patched;
    }
}

void nvram_patch_strobe(uint8_t* buf, size_t size, StrobePatchStats* stats) {
    memset(stats, 0, sizeof(*stats));
    if (buf == nullptr || size < kStrobeNvramSize) {
        stats->aborted = true;
        return;
    }
    if (read_i32(buf + kStrobePfDutyOffset) != 6 ||
        read_i32(buf + kStrobeMfDutyMaxOffset) != 25 ||
        read_i32(buf + kStrobeVbatLowOffset) != 3600 ||
        read_i32(buf + kStrobePfDutyLowOffset) != 6 ||
        read_i32(buf + kStrobeMfDutyMaxLowOffset) != 6 ||
        read_i32(buf + kStrobePfDutySubOffset) != 6 ||
        read_i32(buf + kStrobeMfDutyMaxSubOffset) != 6) {
        stats->aborted = true;
        return;
    }
    bool all_stock = true;
    bool all_patched = true;
    for (size_t off : kStrobeDutyMinOffsets) {
        const int32_t value = read_i32(buf + off);
        if (value != -1) {
            all_stock = false;
        }
        if (value != kStrobeDutyMinPatched) {
            all_patched = false;
        }
    }
    if (all_patched) {
        stats->already_patched = true;
        return;
    }
    if (!all_stock) {
        stats->aborted = true;
        return;
    }
    for (size_t off : kStrobeDutyMinOffsets) {
        write_i32(buf + off, kStrobeDutyMinPatched);
    }
    stats->patched = true;
}

void nvram_patch_flash_cali(uint8_t* buf, size_t size, FlashCaliPatchStats* stats) {
    memset(stats, 0, sizeof(*stats));
    if (buf == nullptr || size < kFlashCaliNvramSize) {
        stats->aborted = true;
        return;
    }
    if (read_i32(buf + kFlashCaliHeaderOffset + 0) != 10000 ||
        read_i32(buf + kFlashCaliHeaderOffset + 4) != 1024 ||
        read_i32(buf + kFlashCaliHeaderOffset + 8) != 1024 ||
        read_i32(buf + kFlashCaliHeaderOffset + 12) != 0 ||
        read_i16(buf + kFlashCaliYTabOffset + kFlashCaliDutyCount * 2) != 0) {
        stats->aborted = true;
        return;
    }
    bool all_patched = true;
    for (size_t d = 0; d < kFlashCaliDutyCount; ++d) {
        const int16_t expected_y =
                d < kFlashCaliTorchDutyCount ? kFlashCaliTorchY : kFlashCaliStrobeY;
        if (read_i16(buf + kFlashCaliYTabOffset + d * 2) != expected_y ||
            read_i16(buf + kFlashCaliWbGainOffset + d * 4) != kFlashCaliWbR ||
            read_i16(buf + kFlashCaliWbGainOffset + d * 4 + 2) != kFlashCaliWbB) {
            all_patched = false;
            break;
        }
    }
    if (all_patched) {
        stats->already_patched = true;
        return;
    }
    const bool is_stock =
            read_i16(buf + kFlashCaliYTabOffset + 0 * 2) == 9999 &&
            read_i16(buf + kFlashCaliYTabOffset + 5 * 2) == 9988 &&
            read_i16(buf + kFlashCaliYTabOffset + 6 * 2) == 5636 &&
            read_i16(buf + kFlashCaliYTabOffset + 16 * 2) == -1 &&
            read_i16(buf + kFlashCaliYTabOffset + 17 * 2) == -1 &&
            read_i16(buf + kFlashCaliYTabOffset + 20 * 2) == -1 &&
            read_i16(buf + kFlashCaliYTabOffset + 21 * 2) == -1 &&
            read_i16(buf + kFlashCaliYTabOffset + 29 * 2) == 5692 &&
            read_i16(buf + kFlashCaliWbGainOffset + 0 * 4) == 514 &&
            read_i16(buf + kFlashCaliWbGainOffset + 0 * 4 + 2) == 512 &&
            read_i16(buf + kFlashCaliWbGainOffset + 5 * 4) == 515 &&
            read_i16(buf + kFlashCaliWbGainOffset + 5 * 4 + 2) == 512 &&
            read_i16(buf + kFlashCaliWbGainOffset + 6 * 4) == 1350 &&
            read_i16(buf + kFlashCaliWbGainOffset + 6 * 4 + 2) == 1228 &&
            read_i16(buf + kFlashCaliWbGainOffset + 16 * 4) == 512 &&
            read_i16(buf + kFlashCaliWbGainOffset + 16 * 4 + 2) == 512 &&
            read_i16(buf + kFlashCaliWbGainOffset + 29 * 4) == 1349 &&
            read_i16(buf + kFlashCaliWbGainOffset + 29 * 4 + 2) == 1237;
    if (!is_stock) {
        stats->aborted = true;
        return;
    }
    for (size_t d = 0; d < kFlashCaliDutyCount; ++d) {
        const int16_t y = d < kFlashCaliTorchDutyCount ? kFlashCaliTorchY : kFlashCaliStrobeY;
        write_i16(buf + kFlashCaliYTabOffset + d * 2, y);
        write_i16(buf + kFlashCaliWbGainOffset + d * 4, kFlashCaliWbR);
        write_i16(buf + kFlashCaliWbGainOffset + d * 4 + 2, kFlashCaliWbB);
    }
    stats->patched = true;
}

}
