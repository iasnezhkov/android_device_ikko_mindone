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
constexpr size_t kEePreviewOffset = 0x107f54;
constexpr size_t kEeCaptureOffset = 0x109054;
constexpr size_t kEeStride = 136;
constexpr size_t kNr3dOffset = 0x13d574;
constexpr size_t kNr3dStride = 132;
constexpr size_t kDngValidOffset = 0x2b7e44;
constexpr size_t kDngCcmOffset = 0x2b7e48;
constexpr size_t kDngAwbOffset = 0x2b7ea8;
constexpr size_t kNoiseRefOffset = 0x4d29ac;
constexpr size_t kNoiseProfileOffset = 0x4d29b0;
constexpr size_t kAePlineTableOffset = 0x10e0;
constexpr size_t kAePlineTableCount = 50;
constexpr size_t kAePlineTableStride = 0x1928;
constexpr size_t kAePlineCopyOffset = 4;
constexpr size_t kAePlineCopyBytes = kAePlineTableStride - kAePlineCopyOffset - 8;
constexpr size_t kAwbNvramOffset = 0x17a8e8;
constexpr size_t kAwbNvramStride = 0x3858;
constexpr size_t kAwbNvramCount = 5;
constexpr size_t kAwbD65Offset = 0x054;
constexpr size_t kAwbLightGainOffset = 0x140;
constexpr size_t kAwbRefGainOffset = 0x1b4;
constexpr size_t kAwbRefGainCount = 5;
constexpr size_t kAwbTailGainOffset = 0x1064;
constexpr size_t kAwbTailGainStride = 0x78;
constexpr size_t kAwbTailGainCount = 16;
constexpr int32_t kDonorD65R = 1369;
constexpr int32_t kDonorD65G = 512;
constexpr int32_t kDonorD65B = 1017;
constexpr int32_t kMindoneD65R = 1291;
constexpr int32_t kMindoneD65B = 962;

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
    for (size_t c = 0; c < 3; ++c) {
        config->ggm.gamma[c] = 1.0;
        config->ggm.gain[c] = 1.0;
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
    size_t slot = kMaxCamInfoInstances;
    for (size_t i = 0; i < tracker->count; ++i) {
        if (tracker->slots[i].self == self) {
            slot = i;
            break;
        }
    }
    if (slot == kMaxCamInfoInstances) {
        if (tracker->count < kMaxCamInfoInstances) {
            slot = tracker->count++;
            tracker->slots[slot].self = self;
            tracker->slots[slot].last_ccm_mode = ccm_mode;
        }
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
        };
        constexpr YnrIsoFix kYnrFixes[3] = {
                {0x09060402u, 0x07050302u, 0x05030201u, 0x02010100u, 0x08050402u, 0x06040301u,
                 0x04030201u},
                {0x0c080603u, 0x0a070503u, 0x08050302u, 0x02020101u, 0x0b070503u, 0x09060402u,
                 0x07050301u},
                {0x0f0b0804u, 0x0d090603u, 0x0a070503u, 0x03020101u, 0x0d090704u, 0x0b080503u,
                 0x09060402u},
        };
        for (size_t iso = 0; iso < 3; ++iso) {
            uint8_t* row = ynr + iso * kYnrStride;
            write_u32(row + 14 * 4, kYnrFixes[iso].w14);
            write_u32(row + 16 * 4, kYnrFixes[iso].w16);
            write_u32(row + 18 * 4, kYnrFixes[iso].w18);
            write_u32(row + 19 * 4, kYnrFixes[iso].w19);
            write_u32(row + 20 * 4, kYnrFixes[iso].w20);
            write_u32(row + 21 * 4, kYnrFixes[iso].w21);
            write_u32(row + 22 * 4, kYnrFixes[iso].w22);
        }
        stats->ynr_capture = true;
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
                {0x0030067fu, 0x00782822u, 0x00a0600bu, 0x008c96fau, 0x002000feu, 16u},
                {0x002c0675u, 0x00702820u, 0x0098600bu, 0x008496fau, 0x002000feu, 16u},
                {0x00280850u, 0x00682820u, 0x0090600bu, 0x007c96fau, 0x002000feu, 16u},
                {0x00240848u, 0x0060281eu, 0x00806009u, 0x007096fbu, 0x002000feu, 15u},
                {0x001c0a2du, 0x00482817u, 0x00606007u, 0x005496fcu, 0x002000feu, 14u},
                {0x00180a26u, 0x00402815u, 0x00546006u, 0x004896fcu, 0x002000feu, 13u},
                {0x00120c18u, 0x00302811u, 0x00406005u, 0x003896feu, 0x002000ffu, 11u},
                {0x000e0c13u, 0x0024280du, 0x00306003u, 0x002a96feu, 0x002000ffu, 10u},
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
    if (read_u32(ee_pre + 3 * 4) == 0x1fe60e16u && read_u32(ee_pre + 7 * 4) == 0x00dc0000u) {
        struct EePreFix {
            uint32_t w3;
            uint32_t w7;
            uint32_t w8;
            uint32_t w9;
            uint32_t w10;
            uint32_t w11;
        };
        constexpr EePreFix kEePreFixes[4] = {
                {0x1fe6080cu, 0x00240660u, 0x0060281cu, 0x0080500du, 0x007878fdu, 0x002000feu},
                {0x1fe6080cu, 0x00240660u, 0x0060281cu, 0x0080500du, 0x007878fdu, 0x002000feu},
                {0x1fe6070bu, 0x00200840u, 0x0054281au, 0x0070500bu, 0x006878fdu, 0x002000feu},
                {0x1fe6070bu, 0x00200840u, 0x0054281au, 0x0070500bu, 0x006878fdu, 0x002000feu},
        };
        for (size_t iso = 0; iso < 4; ++iso) {
            uint8_t* row = ee_pre + iso * kEeStride;
            write_u32(row + 3 * 4, kEePreFixes[iso].w3);
            write_u32(row + 7 * 4, kEePreFixes[iso].w7);
            write_u32(row + 8 * 4, kEePreFixes[iso].w8);
            write_u32(row + 9 * 4, kEePreFixes[iso].w9);
            write_u32(row + 10 * 4, kEePreFixes[iso].w10);
            write_u32(row + 11 * 4, kEePreFixes[iso].w11);
        }
        stats->ee_preview = true;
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
        return;
    }

    const double scale_r = static_cast<double>(kMindoneD65R) / static_cast<double>(kDonorD65R);
    const double scale_b = static_cast<double>(kMindoneD65B) / static_cast<double>(kDonorD65B);

    auto scale_gain = [&](uint8_t* ptr) {
        const int32_t r = read_i32(ptr);
        const int32_t g = read_i32(ptr + 4);
        const int32_t b = read_i32(ptr + 8);
        if (g != kDonorD65G || (r == kDonorD65G && b == kDonorD65G) || r <= 0 || b <= 0) {
            return;
        }
        write_i32(ptr, round_clamp(static_cast<double>(r) * scale_r, 1, 8191));
        write_i32(ptr + 8, round_clamp(static_cast<double>(b) * scale_b, 1, 8191));
    };

    for (size_t i = 0; i < kAwbNvramCount; ++i) {
        uint8_t* base = buf + kAwbNvramOffset + i * kAwbNvramStride;
        const bool match_d65 = read_i32(base + kAwbD65Offset) == kDonorD65R &&
                               read_i32(base + kAwbD65Offset + 4) == kDonorD65G &&
                               read_i32(base + kAwbD65Offset + 8) == kDonorD65B;
        const bool match_daylight = read_i32(base + kAwbLightGainOffset + 5 * 12) == 1212 &&
                                    read_i32(base + kAwbLightGainOffset + 5 * 12 + 4) == kDonorD65G &&
                                    read_i32(base + kAwbLightGainOffset + 5 * 12 + 8) == 1261;
        const bool match_shade = read_i32(base + kAwbLightGainOffset + 6 * 12) == kDonorD65R &&
                                 read_i32(base + kAwbLightGainOffset + 6 * 12 + 4) == kDonorD65G &&
                                 read_i32(base + kAwbLightGainOffset + 6 * 12 + 8) == kDonorD65B;
        if (!match_d65 || !match_daylight || !match_shade) {
            continue;
        }

        write_i32(base + kAwbD65Offset, kMindoneD65R);
        write_i32(base + kAwbD65Offset + 8, kMindoneD65B);

        for (size_t light = 1; light <= 6; ++light) {
            scale_gain(base + kAwbLightGainOffset + light * 12);
        }
        for (size_t ref = 0; ref < kAwbRefGainCount; ++ref) {
            scale_gain(base + kAwbRefGainOffset + ref * 12);
        }
        for (size_t k = 0; k < kAwbTailGainCount; ++k) {
            uint8_t* tail = base + kAwbTailGainOffset + k * kAwbTailGainStride;
            if (read_i32(tail) == kDonorD65R && read_i32(tail + 4) == kDonorD65G &&
                read_i32(tail + 8) == kDonorD65B) {
                write_i32(tail, kMindoneD65R);
                write_i32(tail + 8, kMindoneD65B);
            }
        }
        ++stats->tables_patched;
    }
}

void nvram_patch_ae_pline(uint8_t* buf, size_t size, AePlinePatchStats* stats) {
    memset(stats, 0, sizeof(*stats));
    if (buf == nullptr || size < kAePlineSize) {
        return;
    }

    const uint8_t* src = nullptr;
    uint8_t* dst = nullptr;
    for (size_t i = 0; i < kAePlineTableCount; ++i) {
        uint8_t* entry = buf + kAePlineTableOffset + i * kAePlineTableStride;
        const int32_t eid = read_i32(entry);
        const uint32_t total = read_u32(entry + 4);
        const int32_t max_bv = read_i32(entry + 12);
        const int32_t min_bv = read_i32(entry + 16);
        if (src == nullptr && eid == 1 && total == 162u && max_bv == 103 && min_bv == -57) {
            src = entry;
        } else if (dst == nullptr && eid == 5 && total == 132u && max_bv == 117 && min_bv == -15) {
            dst = entry;
        }
    }
    if (src != nullptr && dst != nullptr) {
        memcpy(dst + kAePlineCopyOffset, src + kAePlineCopyOffset, kAePlineCopyBytes);
        stats->custom1_pline = true;
    }
}

}
