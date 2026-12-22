/*
 * SPDX-FileCopyrightText: 2026 The LineageOS Project
 * SPDX-License-Identifier: Apache-2.0
 */

#include "color.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

namespace {

int g_failures = 0;

void check(bool ok, const char* what, int line) {
    if (!ok) {
        fprintf(stderr, "FAIL line %d: %s\n", line, what);
        ++g_failures;
    }
}

#define CHECK(x) check((x), #x, __LINE__)

uint32_t g_seed = 12345;

uint32_t next_random() {
    g_seed = g_seed * 1664525u + 1013904223u;
    return g_seed;
}

uint32_t pack(int32_t low, int32_t high, unsigned bits_low, unsigned bits_high) {
    const uint32_t lo = static_cast<uint32_t>(low) & ((1u << bits_low) - 1u);
    const uint32_t hi = static_cast<uint32_t>(high) & ((1u << bits_high) - 1u);
    return lo | (hi << 16);
}

int32_t vendor_round(double value, int32_t limit) {
    const int32_t rounded = static_cast<int32_t>(value + (value > 0.0 ? 0.5 : -0.5));
    if (rounded > limit) {
        return limit;
    }
    return rounded < -limit ? -limit : rounded;
}

void vendor_hsbc(double hue, double saturation, double brightness, double contrast, uint32_t* regs) {
    const double angle = hue * 3.1415926 / 180.0;
    const double sc = saturation * cos(angle);
    const double ss = saturation * sin(angle);
    const int32_t y0 = vendor_round(153.0 * contrast, 1023);
    const int32_t y1 = vendor_round(301.0 * contrast, 1023);
    const int32_t y2 = vendor_round(58.0 * contrast, 1023);
    const int32_t yo = vendor_round(brightness - 512.0 * (contrast - 1.0), 1023);
    const int32_t cb0 = vendor_round(sc * -86.0 - ss * 256.0, 1023);
    const int32_t cb1 = vendor_round(sc * -170.0 + ss * 214.0, 1023);
    const int32_t cb2 = vendor_round(sc * 256.0 + ss * 42.0, 1023);
    const int32_t cr0 = vendor_round(ss * -86.0 + sc * 256.0, 1023);
    const int32_t cr1 = vendor_round(ss * -170.0 - sc * 214.0, 1023);
    const int32_t cr2 = vendor_round(ss * 256.0 - sc * 42.0, 1023);
    regs[0] = pack(y0, y1, 11, 11);
    regs[1] = pack(y2, yo, 11, 11);
    regs[2] = pack(cb0, cb1, 11, 11);
    regs[3] = pack(cb2, 0, 11, 10);
    regs[4] = pack(cr0, cr1, 11, 11);
    regs[5] = pack(cr2, 0, 11, 10);
}

void test_defaults() {
    camcolor::Config config;
    camcolor::config_default(&config);
    CHECK(camcolor::ccm_is_identity(config.ccm));
    CHECK(camcolor::ggm_is_identity(config.ggm));
    CHECK(camcolor::hsbc_is_identity(config.hsbc));
    CHECK(config.ccm.mask == 0x08);
    CHECK(config.ggm.mask == 0x20);
    CHECK(!config.log);
    const char empty[] = "  \n\n   \n";
    char error[128];
    CHECK(camcolor::config_parse(empty, strlen(empty), &config, error, sizeof(error)));
    CHECK(camcolor::ccm_is_identity(config.ccm));
}

void test_parse() {
    const char text[] =
            "log = 1\n"
            "ae.street = 2\n"
            "ccm.mask = 0x18\n"
            "ccm.matrix = 1.1 0 0, 0 1 0, 0 0 0.9\n"
            "ccm.saturation = 1.2\n"
            "ggm.mask = 0x08\n"
            "ggm.contrast = 0.2\n"
            "ggm.gamma = 1.1\n"
            "ggm.curve = 0:0 0.5:0.55 1:1\n"
            "ggm.black = 0.01\n"
            "ggm.white = 0.99\n"
            "ggm.gain = 1 1 0.9\n"
            "hsbc.saturation = 1.1   \n"
            "hsbc.hue = -5 # trailing note\n"
            "hsbc.brightness = 16\n"
            "hsbc.contrast = 1.05\r\n"
            "hsbc.cb_offset = -3\n"
            "hsbc.cr_offset = 4";
    camcolor::Config config;
    char error[128] = {};
    CHECK(camcolor::config_parse(text, strlen(text), &config, error, sizeof(error)));
    CHECK(config.log);
    CHECK(config.ae_street == 2);
    CHECK(config.ccm.mask == 0x18);
    CHECK(config.ccm.matrix[0] == 1.1 && config.ccm.matrix[8] == 0.9 && config.ccm.matrix[4] == 1.0);
    CHECK(config.ccm.saturation == 1.2);
    CHECK(config.ggm.gamma[0] == 1.1 && config.ggm.gamma[2] == 1.1);
    CHECK(config.ggm.curve_points == 3 && config.ggm.curve_y[1] == 0.55);
    CHECK(config.ggm.gain[2] == 0.9 && config.ggm.gain[0] == 1.0);
    CHECK(config.hsbc.hue == -5.0 && config.hsbc.contrast == 1.05);
    CHECK(config.hsbc.cr_offset == 4.0);

    const char* bad[] = {
            "unknown.key = 1\n",
            "ccm.matrix = 1 0 0 0 1 0 0 0\n",
            "ccm.matrix = 1 0 0 0 1 0 0 0 9\n",
            "ccm.mask = 0x40\n",
            "ggm.gamma = 1 2\n",
            "ggm.curve = 0:0 0.6:0.5 0.5:0.6 1:1\n",
            "ggm.curve = 0.1:0 1:1\n",
            "ggm.contrast = 1\n",
            "hsbc.hue = abc\n",
            "hsbc.brightness = nan\n",
            "ggm.black = 0.5\nggm.white = 0.5\n",
            "ae.street = 3\n",
            "ae.street = -1\n",
            "ae.street = 1.5\n",
            "no equals sign\n",
    };
    for (const char* entry : bad) {
        camcolor::Config previous;
        camcolor::config_default(&previous);
        previous.log = true;
        CHECK(!camcolor::config_parse(entry, strlen(entry), &previous, error, sizeof(error)));
        CHECK(previous.log);
    }
}

void test_ccm_roundtrip() {
    for (int round = 0; round < 1000; ++round) {
        uint32_t regs[camcolor::kCcmWords];
        for (uint32_t& reg : regs) {
            reg = next_random();
        }
        uint32_t copy[camcolor::kCcmWords];
        memcpy(copy, regs, sizeof(regs));
        camcolor::Config config;
        camcolor::config_default(&config);
        camcolor::ccm_apply(config.ccm, regs);
        CHECK(memcmp(copy, regs, sizeof(regs)) == 0);
    }
}

void test_ccm_gain() {
    const int32_t stock[9] = {600, -60, -28, -80, 680, -88, -10, -150, 672};
    uint32_t regs[camcolor::kCcmWords] = {
            pack(stock[0], stock[1], 13, 13) | 0xe000e000u, pack(stock[2], 0, 13, 13) | 0x00a00000u,
            pack(stock[3], stock[4], 13, 13), pack(stock[5], 0, 13, 13),
            pack(stock[6], stock[7], 13, 13), pack(stock[8], 0, 13, 13),
    };
    int32_t decoded[9];
    camcolor::ccm_decode(regs, decoded);
    CHECK(memcmp(decoded, stock, sizeof(stock)) == 0);
    camcolor::Config config;
    camcolor::config_default(&config);
    config.ccm.matrix[0] = 1.1;
    camcolor::ccm_apply(config.ccm, regs);
    camcolor::ccm_decode(regs, decoded);
    CHECK(decoded[0] == 660 && decoded[1] == -66 && decoded[2] == -31);
    CHECK(memcmp(decoded + 3, stock + 3, 6 * sizeof(int32_t)) == 0);
    CHECK((regs[0] & 0xe000e000u) == 0xe000e000u);
    CHECK((regs[1] & 0xffffe000u) == 0x00a00000u);

    config.ccm.matrix[0] = 0.0;
    config.ccm.matrix[2] = 1.0;
    config.ccm.matrix[6] = 1.0;
    config.ccm.matrix[8] = 0.0;
    uint32_t swapped[camcolor::kCcmWords] = {
            pack(stock[0], stock[1], 13, 13), pack(stock[2], 0, 13, 13),
            pack(stock[3], stock[4], 13, 13), pack(stock[5], 0, 13, 13),
            pack(stock[6], stock[7], 13, 13), pack(stock[8], 0, 13, 13),
    };
    camcolor::ccm_apply(config.ccm, swapped);
    camcolor::ccm_decode(swapped, decoded);
    CHECK(decoded[0] == stock[6] && decoded[1] == stock[7] && decoded[2] == stock[8]);
    CHECK(decoded[6] == stock[0] && decoded[7] == stock[1] && decoded[8] == stock[2]);

    camcolor::config_default(&config);
    config.ccm.saturation = 0.0;
    uint32_t grey[camcolor::kCcmWords] = {
            pack(stock[0], stock[1], 13, 13), pack(stock[2], 0, 13, 13),
            pack(stock[3], stock[4], 13, 13), pack(stock[5], 0, 13, 13),
            pack(stock[6], stock[7], 13, 13), pack(stock[8], 0, 13, 13),
    };
    camcolor::ccm_apply(config.ccm, grey);
    camcolor::ccm_decode(grey, decoded);
    for (int column = 0; column < 3; ++column) {
        CHECK(decoded[column] == decoded[3 + column] && decoded[column] == decoded[6 + column]);
    }

    camcolor::config_default(&config);
    config.ccm.has_override = true;
    const double override_matrix[9] = {1.5, -0.3, -0.2, -0.2, 1.4, -0.2, 0.0, -0.5, 1.5};
    memcpy(config.ccm.override_matrix, override_matrix, sizeof(override_matrix));
    camcolor::ccm_apply(config.ccm, grey);
    camcolor::ccm_decode(grey, decoded);
    CHECK(decoded[0] == 768 && decoded[1] == -154 && decoded[4] == 717 && decoded[7] == -256);

    config.ccm.has_override = false;
    config.ccm.matrix[0] = 8.0;
    camcolor::ccm_apply(config.ccm, grey);
    camcolor::ccm_decode(grey, decoded);
    CHECK(decoded[0] == 4095);
}

void test_hsbc_against_vendor() {
    uint32_t middle[camcolor::kG2cxWords];
    vendor_hsbc(0.0, 1.0, 0.0, 1.0, middle);
    int32_t fields[12];
    camcolor::g2cx_decode(middle, fields);
    const int32_t expected[12] = {153, 301, 58, 0, -86, -170, 256, 0, 256, -214, -42, 0};
    CHECK(memcmp(fields, expected, sizeof(expected)) == 0);

    const double levels[3][4] = {
            {-40.0, 0.6875, -64.0, 0.84375},
            {40.0, 1.3125, 64.0, 1.15625},
            {40.0, 0.6875, -64.0, 1.15625},
    };
    for (const auto& level : levels) {
        uint32_t ours[camcolor::kG2cxWords];
        memcpy(ours, middle, sizeof(ours));
        camcolor::HsbcParams params = {level[1], level[0], level[2], level[3], 0.0, 0.0};
        camcolor::hsbc_apply(params, ours);
        uint32_t vendor[camcolor::kG2cxWords];
        vendor_hsbc(level[0], level[1], level[2], level[3], vendor);
        int32_t a[12];
        int32_t b[12];
        camcolor::g2cx_decode(ours, a);
        camcolor::g2cx_decode(vendor, b);
        for (int i = 0; i < 12; ++i) {
            if (abs(a[i] - b[i]) > 1) {
                fprintf(stderr, "field %d ours %d vendor %d\n", i, a[i], b[i]);
            }
            CHECK(abs(a[i] - b[i]) <= 1);
        }
    }

    for (int round = 0; round < 1000; ++round) {
        uint32_t regs[camcolor::kG2cxWords];
        for (uint32_t& reg : regs) {
            reg = next_random();
        }
        int32_t before[12];
        camcolor::g2cx_decode(regs, before);
        bool in_limits = true;
        for (int i = 0; i < 12; ++i) {
            const int32_t limit = (i == 7 || i == 11) ? 511 : 1023;
            in_limits = in_limits && before[i] >= -limit && before[i] <= limit;
        }
        if (!in_limits) {
            continue;
        }
        uint32_t copy[camcolor::kG2cxWords];
        memcpy(copy, regs, sizeof(regs));
        camcolor::HsbcParams identity = {1.0, 0.0, 0.0, 1.0, 0.0, 0.0};
        camcolor::hsbc_apply(identity, regs);
        CHECK(memcmp(copy, regs, sizeof(regs)) == 0);
    }

    uint32_t offsets[camcolor::kG2cxWords];
    memcpy(offsets, middle, sizeof(offsets));
    offsets[1] |= 0xf800f800u;
    offsets[3] |= 0xfc00f800u;
    camcolor::HsbcParams shift = {0.0, 0.0, 600.0, 1.0, -600.0, 7.0};
    camcolor::hsbc_apply(shift, offsets);
    camcolor::g2cx_decode(offsets, fields);
    CHECK(fields[3] == 600 && fields[7] == -511 && fields[11] == 7);
    CHECK(fields[4] == 0 && fields[5] == 0 && fields[10] == 0);
    CHECK((offsets[1] & 0xf800f800u) == 0xf800f800u);
    CHECK((offsets[3] & 0xfc00f800u) == 0xfc00f800u);
}

void test_ggm() {
    uint32_t regs[camcolor::kGgmWords];
    for (size_t i = 0; i < camcolor::kGgmWords; ++i) {
        const uint32_t v = static_cast<uint32_t>(i * 1023 / (camcolor::kGgmWords - 1));
        regs[i] = v | (v << 10) | (v << 20) | 0xc0000000u;
    }
    uint32_t copy[camcolor::kGgmWords];
    memcpy(copy, regs, sizeof(regs));
    camcolor::Config config;
    camcolor::config_default(&config);
    camcolor::ggm_apply(config.ggm, regs);
    CHECK(memcmp(copy, regs, sizeof(regs)) == 0);

    config.ggm.gain[2] = 0.5;
    camcolor::ggm_apply(config.ggm, regs);
    for (size_t i = 0; i < camcolor::kGgmWords; ++i) {
        const uint32_t r = regs[i] & 0x3ff;
        const uint32_t g = (regs[i] >> 10) & 0x3ff;
        const uint32_t b = (regs[i] >> 20) & 0x3ff;
        CHECK(r == (copy[i] & 0x3ff) && g == r);
        CHECK(static_cast<long>(b) == lround(r * 0.5));
        CHECK((regs[i] & 0xc0000000u) == 0xc0000000u);
    }

    camcolor::config_default(&config);
    config.ggm.contrast = 0.5;
    config.ggm.gamma[0] = config.ggm.gamma[1] = config.ggm.gamma[2] = 1.2;
    config.ggm.black = 0.02;
    config.ggm.white = 0.98;
    memcpy(regs, copy, sizeof(regs));
    camcolor::ggm_apply(config.ggm, regs);
    uint32_t previous = 0;
    for (size_t i = 0; i < camcolor::kGgmWords; ++i) {
        const uint32_t g = (regs[i] >> 10) & 0x3ff;
        CHECK(g >= previous);
        previous = g;
    }
    CHECK(((regs[0] >> 10) & 0x3ff) == 20);
    CHECK(((regs[camcolor::kGgmWords - 1] >> 10) & 0x3ff) == 1003);

    camcolor::config_default(&config);
    config.ggm.curve_points = 3;
    config.ggm.curve_x[0] = 0.0;
    config.ggm.curve_y[0] = 0.0;
    config.ggm.curve_x[1] = 0.5;
    config.ggm.curve_y[1] = 0.75;
    config.ggm.curve_x[2] = 1.0;
    config.ggm.curve_y[2] = 1.0;
    uint32_t mid[camcolor::kGgmWords] = {};
    mid[0] = 511u | (511u << 10) | (511u << 20);
    camcolor::ggm_apply(config.ggm, mid);
    CHECK((mid[0] & 0x3ff) == 767);
}

void test_cct_and_iso_desat() {
    const char text[] =
            "nvram.patch = 1\n"
            "ccm.mask = 0x08\n"
            "ccm.cct.0 = 6500 1.62 -0.61 -0.01, -0.45 1.52 -0.07, 0.08 -0.58 1.50\n"
            "ccm.cct.1 = 2856 1.38 -0.34 -0.04, -0.48 1.49 -0.01, 0.02 -0.92 1.90\n"
            "ccm.cct.2 = 4000 1.54 -0.49 -0.05, -0.51 1.56 -0.05, 0.06 -0.72 1.66\n"
            "ccm.iso_desat = 1600 6400 0.85\n"
            "color.contrast = 1.1\n"
            "color.saturation = 0.9\n";
    camcolor::Config config;
    char error[128] = {};
    CHECK(camcolor::config_parse(text, strlen(text), &config, error, sizeof(error)));
    CHECK(config.nvram_patch);
    CHECK(!camcolor::ccm_is_identity(config.ccm));
    CHECK(!camcolor::color_is_identity(config.color));
    CHECK(config.ccm.cct_count == 3);
    CHECK(config.ccm.cct_kelvin[0] == 2856.0 && config.ccm.cct_kelvin[1] == 4000.0 &&
          config.ccm.cct_kelvin[2] == 6500.0);

    uint32_t regs[camcolor::kCcmWords] = {};
    int32_t decoded[9];
    camcolor::ccm_apply_frame(config.ccm, 2856, 100, regs);
    camcolor::ccm_decode(regs, decoded);
    CHECK(abs(decoded[0] - 707) <= 1 && abs(decoded[8] - 973) <= 1);
    for (int r = 0; r < 3; ++r) {
        CHECK(abs((decoded[r * 3] + decoded[r * 3 + 1] + decoded[r * 3 + 2]) - 512) <= 2);
    }

    uint32_t mid[camcolor::kCcmWords] = {};
    camcolor::ccm_apply_frame(config.ccm, 5000, 100, mid);
    camcolor::ccm_decode(mid, decoded);
    CHECK(decoded[0] > 788 && decoded[0] < 830);
    for (int r = 0; r < 3; ++r) {
        CHECK(abs((decoded[r * 3] + decoded[r * 3 + 1] + decoded[r * 3 + 2]) - 512) <= 2);
    }

    uint32_t high_iso[camcolor::kCcmWords] = {};
    camcolor::ccm_apply_frame(config.ccm, 6500, 6400, high_iso);
    int32_t low_dec[9];
    uint32_t low_iso[camcolor::kCcmWords] = {};
    camcolor::ccm_apply_frame(config.ccm, 6500, 100, low_iso);
    camcolor::ccm_decode(low_iso, low_dec);
    camcolor::ccm_decode(high_iso, decoded);
    CHECK(decoded[0] < low_dec[0] && decoded[4] < low_dec[4] && decoded[8] < low_dec[8]);
    for (int r = 0; r < 3; ++r) {
        CHECK(abs((decoded[r * 3] + decoded[r * 3 + 1] + decoded[r * 3 + 2]) - 512) <= 2);
    }

    uint32_t cregs[6] = {0, 0, 0, 0, 0x04000086u, 0x000000a4u};
    camcolor::color_apply(config.color, cregs);
    CHECK((cregs[4] & 0xfffffc00u) == 0x04000000u);
    CHECK((cregs[4] & 0x3ffu) == static_cast<uint32_t>(lround(134 * 0.9)));
    CHECK((cregs[5] & 0x3ffu) == static_cast<uint32_t>(lround(164 * 1.1)));

    const char bad_dup[] =
            "ccm.cct.0 = 4000 1 0 0 0 1 0 0 0 1\n"
            "ccm.cct.1 = 4000 1 0 0 0 1 0 0 0 1\n";
    CHECK(!camcolor::config_parse(bad_dup, strlen(bad_dup), &config, error, sizeof(error)));

    const char bad_desat[] = "ccm.iso_desat = 3200 1600 0.8\n";
    CHECK(!camcolor::config_parse(bad_desat, strlen(bad_desat), &config, error, sizeof(error)));
}

void test_shipped_config() {
    FILE* fp = fopen("color.conf", "rb");
    if (fp == nullptr) {
        fp = fopen("camcolor/color.conf", "rb");
    }
    if (fp == nullptr) {
        fp = fopen("device/ikko/mindone/camcolor/color.conf", "rb");
    }
    CHECK(fp != nullptr);
    if (fp == nullptr) {
        return;
    }
    char buf[8192];
    const size_t n = fread(buf, 1, sizeof(buf) - 1, fp);
    fclose(fp);
    buf[n] = '\0';
    camcolor::Config config;
    char error[160] = {};
    CHECK(camcolor::config_parse(buf, n, &config, error, sizeof(error)));
    CHECK(config.nvram_patch);
    CHECK(config.ae_street == 1);
    CHECK(!config.log);
    CHECK(config.ccm.mask == 0x08 && config.ccm.cct_count == 4);
    for (size_t i = 0; i < 9; ++i) {
        CHECK(config.ccm.matrix[i] == (i % 4 == 0 ? 1.0 : 0.0));
    }
    CHECK(config.ccm.saturation >= 1.09 && config.ccm.saturation <= 1.11);
    CHECK(config.ccm.has_iso_desat);
    CHECK(config.ggm.mask == 0x20 && !camcolor::ggm_is_identity(config.ggm));
    CHECK(config.ggm.contrast == 0.0 && config.ggm.curve_points == 12);
    CHECK(config.ggm.gamma[0] == 1.0 && config.ggm.gamma[1] == 1.0 && config.ggm.gamma[2] == 1.0);
    CHECK(config.ggm.curve_x[0] == 0.0 && config.ggm.curve_y[0] == 0.0);
    CHECK(config.ggm.curve_x[1] == 0.04 && config.ggm.curve_y[1] > config.ggm.curve_x[1] &&
          config.ggm.curve_y[1] <= 0.05);
    CHECK(config.ggm.curve_x[11] == 1.0 && config.ggm.curve_y[11] == 1.0);
    double slopes[11];
    for (size_t i = 1; i < config.ggm.curve_points; ++i) {
        const double dx = config.ggm.curve_x[i] - config.ggm.curve_x[i - 1];
        const double dy = config.ggm.curve_y[i] - config.ggm.curve_y[i - 1];
        slopes[i - 1] = dy / dx;
        CHECK(slopes[i - 1] >= 0.85 && slopes[i - 1] <= 1.25);
        if (i >= 2) {
            CHECK(fabs(slopes[i - 1] - slopes[i - 2]) <= 0.12);
        }
    }
    CHECK(config.ggm.curve_y[2] > config.ggm.curve_x[2]);
    CHECK(config.ggm.curve_y[3] > config.ggm.curve_x[3]);
    CHECK(config.ggm.curve_y[4] > config.ggm.curve_x[4]);
    CHECK(config.ggm.curve_y[7] < config.ggm.curve_x[7]);
    CHECK(config.ggm.curve_y[8] < config.ggm.curve_x[8]);
    CHECK(config.ggm.curve_y[9] < config.ggm.curve_x[9]);
    CHECK(config.ggm.curve_y[10] < config.ggm.curve_x[10]);
    CHECK(config.ggm_preview.mask == 0x20 && !camcolor::ggm_is_identity(config.ggm_preview));
    CHECK(config.ggm_preview.curve_points == 12);
    CHECK(config.ggm_preview.curve_x[0] == 0.0 && config.ggm_preview.curve_y[0] == 0.0);
    CHECK(config.ggm_preview.curve_x[11] == 1.0 && config.ggm_preview.curve_y[11] == 1.0);
    for (size_t i = 1; i < config.ggm_preview.curve_points; ++i) {
        const double dx = config.ggm_preview.curve_x[i] - config.ggm_preview.curve_x[i - 1];
        const double dy = config.ggm_preview.curve_y[i] - config.ggm_preview.curve_y[i - 1];
        const double s = dy / dx;
        CHECK(s >= 0.80 && s <= 1.40);
    }
    CHECK(config.ggm_preview.curve_y[2] > config.ggm_preview.curve_x[2]);
    CHECK(config.ggm_preview.curve_y[7] < config.ggm.curve_y[7]);
    CHECK(config.ggm_preview.curve_y[8] < config.ggm.curve_y[8]);
    CHECK(config.ggm_preview.curve_y[9] < config.ggm.curve_y[9]);
    CHECK(config.ggm_preview.curve_y[10] < config.ggm.curve_y[10]);
    for (size_t i = 0; i < config.ccm.cct_count; ++i) {
        for (int row = 0; row < 3; ++row) {
            const double* m = config.ccm.cct_matrix[i];
            const double sum = m[row * 3] + m[row * 3 + 1] + m[row * 3 + 2];
            CHECK(fabs(sum - 1.0) < 1e-6);
        }
    }
    double stretch[camcolor::kCctMax] = {};
    for (size_t i = 0; i < config.ccm.cct_count; ++i) {
        const double* m = config.ccm.cct_matrix[i];
        for (size_t k = 0; k < 9; ++k) {
            if (k % 4 != 0) {
                stretch[i] += fabs(m[k]);
            }
        }
    }
    const size_t daylight = config.ccm.cct_count - 1;
    CHECK(config.ccm.cct_kelvin[daylight] == 6500.0);
    CHECK(config.ccm.cct_matrix[daylight][8] <= config.ccm.cct_matrix[daylight - 1][8]);
    CHECK(config.ccm.cct_matrix[daylight][2] >= 0.0);
    CHECK(stretch[daylight] <= stretch[daylight - 1]);

    uint32_t lut[camcolor::kGgmWords];
    for (size_t i = 0; i < camcolor::kGgmWords; ++i) {
        const uint32_t v = static_cast<uint32_t>(i * 1023 / (camcolor::kGgmWords - 1));
        lut[i] = v | (v << 10) | (v << 20);
    }
    uint32_t before[camcolor::kGgmWords];
    memcpy(before, lut, sizeof(lut));
    camcolor::ggm_apply(config.ggm, lut);
    uint32_t prev = 0;
    size_t sat_before = 0;
    size_t sat_after = 0;
    for (size_t i = 0; i < camcolor::kGgmWords; ++i) {
        const uint32_t in = before[i] & 0x3ffu;
        const uint32_t r = lut[i] & 0x3ffu;
        const uint32_t g = (lut[i] >> 10) & 0x3ffu;
        const uint32_t b = (lut[i] >> 20) & 0x3ffu;
        CHECK(r == g && g == b);
        CHECK(i == 0 || g > prev);
        prev = g;
        if (in == 1023u) {
            ++sat_before;
        }
        if (g == 1023u) {
            ++sat_after;
        }
        if (in == 0u) {
            CHECK(lut[i] == 0u);
        }
    }
    CHECK((lut[0] & 0x3ffu) == 0u);
    CHECK(((lut[96] >> 10) & 0x3ffu) == 529u);
    CHECK((lut[camcolor::kGgmWords - 1] & 0x3ffu) == 1023u);
    CHECK(sat_after <= sat_before);
}

void test_caminfo_awb_lock_fix() {
    camcolor::CamInfoTracker tracker = {};
    int inst0 = 0;
    int inst1 = 0;
    CHECK(!camcolor::caminfo_should_clear_awb_lock(&tracker, &inst0, 1, 1));
    CHECK(!camcolor::caminfo_should_clear_awb_lock(&tracker, &inst0, 0, 1));
    CHECK(camcolor::caminfo_should_clear_awb_lock(&tracker, &inst0, 1, 1));
    CHECK(!camcolor::caminfo_should_clear_awb_lock(&tracker, &inst0, 1, 1));
    CHECK(!camcolor::caminfo_should_clear_awb_lock(&tracker, &inst0, 0, 0));
    CHECK(!camcolor::caminfo_should_clear_awb_lock(&tracker, &inst0, 2, 0));
    CHECK(!camcolor::caminfo_should_clear_awb_lock(&tracker, &inst1, 0, 1));
    CHECK(camcolor::caminfo_should_clear_awb_lock(&tracker, &inst1, 2, 1));
}

void test_caminfo_tracker_evicts_oldest_instance() {
    camcolor::CamInfoTracker tracker = {};
    int inst[camcolor::kMaxCamInfoInstances + 1];
    for (size_t i = 0; i < camcolor::kMaxCamInfoInstances; ++i) {
        CHECK(!camcolor::caminfo_should_clear_awb_lock(&tracker, &inst[i], 0, 1));
    }
    const size_t last = camcolor::kMaxCamInfoInstances;
    CHECK(!camcolor::caminfo_should_clear_awb_lock(&tracker, &inst[last], 0, 1));
    CHECK(camcolor::caminfo_should_clear_awb_lock(&tracker, &inst[last], 1, 1));
    for (size_t i = 1; i < camcolor::kMaxCamInfoInstances; ++i) {
        CHECK(camcolor::caminfo_should_clear_awb_lock(&tracker, &inst[i], 1, 1));
    }
    CHECK(!camcolor::caminfo_should_clear_awb_lock(&tracker, &inst[0], 1, 1));
}

void test_caminfo_pp_sequence_resets_on_return_to_fast() {
    camcolor::CamInfoTracker tracker = {};
    int inst = 0;
    const int32_t kTransformMatrix = 0;
    const int32_t kFast = 1;
    const int32_t kHighQuality = 2;
    const int32_t kLocked = 1;
    CHECK(!camcolor::caminfo_should_clear_awb_lock(&tracker, &inst, kFast, kLocked));
    CHECK(!camcolor::caminfo_should_clear_awb_lock(&tracker, &inst, kFast, kLocked));
    CHECK(!camcolor::caminfo_should_clear_awb_lock(&tracker, &inst, kFast, kLocked));
    CHECK(!camcolor::caminfo_should_clear_awb_lock(&tracker, &inst, kTransformMatrix, kLocked));
    CHECK(!camcolor::caminfo_should_clear_awb_lock(&tracker, &inst, kTransformMatrix, kLocked));
    CHECK(camcolor::caminfo_should_clear_awb_lock(&tracker, &inst, kFast, kLocked));
    CHECK(!camcolor::caminfo_should_clear_awb_lock(&tracker, &inst, kFast, kLocked));
    CHECK(!camcolor::caminfo_should_clear_awb_lock(&tracker, &inst, kTransformMatrix, kLocked));
    CHECK(camcolor::caminfo_should_clear_awb_lock(&tracker, &inst, kHighQuality, kLocked));
    CHECK(!camcolor::caminfo_should_clear_awb_lock(&tracker, &inst, kHighQuality, kLocked));
}

void test_nvram_patch_isp() {
    uint8_t* buf = static_cast<uint8_t*>(calloc(1, camcolor::kIspNvramSize));
    CHECK(buf != nullptr);
    if (buf == nullptr) {
        return;
    }
    auto put_u32 = [&](size_t off, uint32_t v) { memcpy(buf + off, &v, sizeof(v)); };
    auto get_u32 = [&](size_t off) {
        uint32_t v = 0;
        memcpy(&v, buf + off, sizeof(v));
        return v;
    };
    auto put_i32 = [&](size_t off, int32_t v) { memcpy(buf + off, &v, sizeof(v)); };
    auto get_i32 = [&](size_t off) {
        int32_t v = 0;
        memcpy(&v, buf + off, sizeof(v));
        return v;
    };
    auto put_f64 = [&](size_t off, double v) { memcpy(buf + off, &v, sizeof(v)); };
    auto get_f64 = [&](size_t off) {
        double v = 0.0;
        memcpy(&v, buf + off, sizeof(v));
        return v;
    };

    camcolor::NvramPatchStats stats;
    camcolor::nvram_patch_isp(buf, camcolor::kIspNvramSize - 1, &stats);
    CHECK(!stats.ynr_capture && !stats.cnr_capture && !stats.cnr_scene && !stats.cnr_50mp &&
          !stats.abf_capture && !stats.hfg_capture && !stats.ee_capture && !stats.ee_50mp &&
          !stats.ee_preview && !stats.nr3d && !stats.dng_ccm && !stats.noise_profile);

    camcolor::nvram_patch_isp(buf, camcolor::kIspNvramSize, &stats);
    CHECK(!stats.ynr_capture && !stats.cnr_capture && !stats.cnr_scene && !stats.cnr_50mp &&
          !stats.abf_capture && !stats.hfg_capture && !stats.ee_capture && !stats.ee_50mp &&
          !stats.ee_preview && !stats.nr3d && !stats.dng_ccm && !stats.noise_profile);

    put_u32(0x28394 + 14 * 4, 0x23181109u);
    put_u32(0x28394 + 2 * 208 + 14 * 4, 0x23181109u);
    put_u32(0x28394 + 3 * 208 + 14 * 4, 0x100b0804u);

    put_u32(0xd0394 + 10 * 4, 0x0b080503u);
    put_u32(0xd0394 + 3 * 116 + 10 * 4, 0x17100b06u);
    put_u32(0xd0394 + 4 * 116 + 10 * 4, 0x110c0804u);
    put_u32(0xd0394 + 7 * 116 + 13 * 4, 0x0f0b0704u);

    put_u32(0x5d634 + 0 * 116 + 6 * 4, 1u);
    put_u32(0x5d634 + 1 * 116 + 0 * 4, 0x147fu);
    put_u32(0x5d634 + 2 * 116 + 0 * 4, 0x1455u);
    put_u32(0x5d634 + 4 * 116 + 0 * 4, 0x14a0u);
    put_u32(0x5d634 + 4 * 116 + 5 * 4, 3u);

    put_u32(0x109054 + 7 * 4, 0x00320000u);
    put_u32(0x109054 + 14 * 4, 0x4b4b4b0cu);
    put_u32(0x109054 + 4 * 136 + 7 * 4, 0x000b0000u);
    for (size_t iso = 4; iso < 8; ++iso) {
        put_u32(0x109054 + iso * 136 + 14 * 4, 0x4b4b4a0fu);
    }

    put_u32(0x107f54 + 3 * 4, 0x1fe60e16u);
    put_u32(0x107f54 + 7 * 4, 0x00dc0000u);
    put_u32(0x107f54 + 14 * 4, 0x4b4b4b12u);
    put_u32(0x107f54 + 4 * 136 + 7 * 4, 0u);
    put_u32(0x107f54 + 5 * 136 + 9 * 4, 0x00c86428u);
    for (size_t iso = 4; iso < 8; ++iso) {
        put_u32(0x107f54 + iso * 136 + 14 * 4, 0x4b4b4b11u);
    }

    put_u32(0xcf514 + 0 * 4, 0x010f0137u);
    put_u32(0xcf514 + 4 * 4, 0u);
    put_u32(0xcf514 + 10 * 4, 0u);
    put_u32(0xcf514 + 1 * 116 + 0 * 4, 0x010f0136u);
    put_u32(0xcf514 + 2 * 116 + 10 * 4, 0x25191209u);

    put_u32(0xd0e74 + 0 * 4, 0x010f0103u);
    put_u32(0xd0e74 + 4 * 4, 0x08101010u);
    put_u32(0xd0e74 + 10 * 4, 0x06040302u);
    put_u32(0xd0e74 + 3 * 116 + 10 * 4, 0x08060402u);

    for (size_t iso = 0; iso < 8; ++iso) {
        const size_t row = 0x17e514 + iso * 40;
        put_u32(row + 0 * 4, 0x00000601u);
        put_u32(row + 1 * 4, 0x00000028u);
        put_u32(row + 2 * 4, 0x014200beu);
        put_u32(row + 3 * 4, 0xba960100u);
        put_u32(row + 4 * 4, 0xd2c68a7eu);
        put_u32(row + 5 * 4, 0xcdb88c84u);
        put_u32(row + 6 * 4, 0x03f201ffu);
        put_u32(row + 7 * 4, 0x03dc0038u);
        put_u32(row + 8 * 4, 0x03e80040u);
        put_u32(row + 9 * 4, 0x00fafafau);
    }

    put_u32(0x109d14 + 7 * 4, 0x00320000u);
    put_u32(0x109d14 + 14 * 4, 0x4b4b4b0cu);
    put_u32(0x109d14 + 3 * 136 + 7 * 4, 0x002f0000u);
    put_u32(0x109d14 + 3 * 136 + 14 * 4, 0x424b4a0fu);
    put_u32(0x109d14 + 4 * 136 + 7 * 4, 0x002d2315u);
    put_u32(0x109d14 + 4 * 136 + 14 * 4, 0xff000000u);

    put_u32(0x13d574, 0x00100f10u);
    put_u32(0x13d574 + 4, 0xc0000000u);
    put_u32(0x13d574 + 8, 0x421083e0u);
    put_u32(0x13d574 + 1 * 132, 0u);
    put_u32(0x13d574 + 1 * 132 + 4, 0x80000000u);
    put_u32(0x13d574 + 2 * 132, 0u);
    put_u32(0x13d574 + 2 * 132 + 4, 0x80000000u);
    put_u32(0x13d574 + 4 * 132, 0x00100f10u);
    put_u32(0x13d574 + 4 * 132 + 4, 0xc0000000u);
    put_u32(0x13d574 + 4 * 132 + 8, 0x42108720u);
    for (size_t iso = 5; iso <= 7; ++iso) {
        put_u32(0x13d574 + iso * 132, 0u);
        put_u32(0x13d574 + iso * 132 + 4, 0x80000000u);
    }

    put_u32(0x2b7e44, 1u);
    put_u32(0x2b7e48, 0x1ece034eu);
    put_i32(0x2b7ea8, 1342);

    put_u32(0x4d29ac, 3u);
    put_f64(0x4d29b0 + 24, -2.336529e-4);

    camcolor::nvram_patch_isp(buf, camcolor::kIspNvramSize, &stats);
    CHECK(stats.ynr_capture && stats.cnr_capture && stats.cnr_scene && stats.cnr_50mp &&
          stats.abf_capture && stats.hfg_capture && stats.ee_capture && stats.ee_preview &&
          stats.ee_50mp && stats.nr3d && stats.dng_ccm && stats.noise_profile);

    uint32_t prev_ynr_l0 = 0;
    uint32_t prev_ynr_l3 = 0;
    uint32_t prev_ynr_c = 0;
    for (size_t iso = 0; iso < 8; ++iso) {
        const uint32_t l0 = get_u32(0x28394 + iso * 208 + 14 * 4) & 0xffu;
        const uint32_t l3 = get_u32(0x28394 + iso * 208 + 27 * 4) & 0xffu;
        const uint32_t c = get_u32(0x28394 + iso * 208 + 28 * 4) & 0xffu;
        if (iso > 0) {
            CHECK(l0 > prev_ynr_l0);
            CHECK(l3 >= prev_ynr_l3);
            CHECK(c >= prev_ynr_c);
        }
        prev_ynr_l0 = l0;
        prev_ynr_l3 = l3;
        prev_ynr_c = c;
    }
    CHECK((get_u32(0x28394 + 0 * 208 + 14 * 4) & 0xffu) == 0x01u);
    CHECK((get_u32(0x28394 + 1 * 208 + 14 * 4) & 0xffu) == 0x02u);
    CHECK((get_u32(0x28394 + 2 * 208 + 14 * 4) & 0xffu) == 0x03u);
    CHECK((get_u32(0x28394 + 5 * 208 + 14 * 4) & 0xffu) == 0x0fu);
    CHECK((get_u32(0x28394 + 7 * 208 + 28 * 4) & 0xffu) == 0x0eu);

    uint32_t prev_cnr = get_u32(0xd0394 + 3 * 116 + 10 * 4) & 0xffu;
    for (size_t iso = 4; iso < 8; ++iso) {
        const uint32_t cur = get_u32(0xd0394 + iso * 116 + 10 * 4) & 0xffu;
        CHECK(cur > prev_cnr);
        prev_cnr = cur;
    }

    CHECK((get_u32(0xcf514 + 0 * 4) & 1u) == 1u);
    CHECK((get_u32(0xcf514 + 1 * 116 + 0 * 4) & 1u) == 1u);
    CHECK(get_u32(0xcf514 + 4 * 4) == 0x10101010u && get_u32(0xcf514 + 10 * 4) == 0x0b080503u);
    CHECK(get_u32(0xcf514 + 1 * 116 + 10 * 4) == 0x130d0905u);
    CHECK(get_u32(0xd0e74 + 4 * 4) == 0x10101010u && get_u32(0xd0e74 + 10 * 4) == 0x0e0a0704u);
    CHECK(get_u32(0xd0e74 + 3 * 116 + 10 * 4) == 0x1a120d07u);
    for (size_t iso = 0; iso < 8; ++iso) {
        const size_t row = 0x17e514 + iso * 40;
        CHECK(get_u32(row + 0 * 4) == 0x00000601u);
        CHECK(get_u32(row + 1 * 4) == 0x0000002cu);
        CHECK(get_u32(row + 3 * 4) == 0xfcec0100u);
        CHECK(get_u32(row + 5 * 4) == 0xa8986c64u);
        CHECK(get_u32(row + 6 * 4) == 0x002000ffu);
        CHECK(get_u32(row + 9 * 4) == 0x00dcdcdcu);
    }
    const uint32_t expected_ee_50mp_clips[4] = {6u, 6u, 5u, 5u};
    for (size_t iso = 0; iso < 4; ++iso) {
        const size_t row = 0x109d14 + iso * 136;
        const uint32_t y1 = (get_u32(row + 7 * 4) >> 16) & 0xffu;
        const uint32_t y2 = (get_u32(row + 8 * 4) >> 16) & 0xffu;
        const uint32_t y3 = (get_u32(row + 9 * 4) >> 16) & 0xffu;
        const uint32_t y4 = (get_u32(row + 10 * 4) >> 16) & 0xffu;
        CHECK(y1 <= 22u && y2 <= 48u && y3 <= 58u && y4 <= 44u);
        CHECK((get_u32(row + 14 * 4) & 0xffu) == expected_ee_50mp_clips[iso]);
    }
    CHECK((get_u32(0x109d14 + 14 * 4) & 0xffffff00u) == 0x4b4b4b00u);
    CHECK((get_u32(0x109d14 + 3 * 136 + 14 * 4) & 0xffffff00u) == 0x424b4a00u);
    CHECK(get_u32(0x109d14 + 4 * 136 + 7 * 4) == 0x002d2315u);
    CHECK(get_u32(0x109d14 + 4 * 136 + 14 * 4) == 0xff000000u);

    for (size_t iso = 0; iso < 8; ++iso) {
        CHECK(get_u32(0x5d634 + iso * 116 + 0 * 4) == 0u);
        CHECK(get_u32(0x5d634 + iso * 116 + 5 * 4) == 0u);
        CHECK(get_u32(0x5d634 + iso * 116 + 6 * 4) == 0u);
    }

    CHECK((get_u32(0x109054 + 14 * 4) & 0xffffff00u) == 0x4b4b4b00u);
    const uint32_t expected_ee_cap_low_clips[4] = {8u, 8u, 7u, 7u};
    for (size_t iso = 0; iso < 4; ++iso) {
        const size_t row = 0x109054 + iso * 136;
        const uint32_t y1 = (get_u32(row + 7 * 4) >> 16) & 0xffu;
        const uint32_t y2 = (get_u32(row + 8 * 4) >> 16) & 0xffu;
        const uint32_t y3 = (get_u32(row + 9 * 4) >> 16) & 0xffu;
        const uint32_t y4 = (get_u32(row + 10 * 4) >> 16) & 0xffu;
        CHECK(y1 <= 26u && y2 <= 58u && y3 <= 72u && y4 <= 56u);
        CHECK((get_u32(row + 14 * 4) & 0xffu) == expected_ee_cap_low_clips[iso]);
    }
    const uint32_t expected_ee_cap_clips[4] = {8u, 6u, 5u, 4u};
    for (size_t iso = 4; iso < 8; ++iso) {
        const uint32_t w7 = get_u32(0x109054 + iso * 136 + 7 * 4);
        CHECK((w7 >> 16) == 0u && ((w7 >> 8) & 0xffu) >= 16u);
        CHECK((get_u32(0x109054 + iso * 136 + 14 * 4) & 0xffffff00u) == 0x4b4b4a00u);
        CHECK((get_u32(0x109054 + iso * 136 + 14 * 4) & 0xffu) == expected_ee_cap_clips[iso - 4]);
    }
    CHECK((get_u32(0x107f54 + 3 * 4) & 0xffu) == 12u);
    CHECK((get_u32(0x107f54 + 14 * 4) & 0xffu) == 18u);
    const uint32_t expected_ee_pre_clips[4] = {10u, 8u, 6u, 5u};
    for (size_t iso = 4; iso < 8; ++iso) {
        const uint32_t w7 = get_u32(0x107f54 + iso * 136 + 7 * 4);
        CHECK((w7 >> 16) == 0u && ((w7 >> 8) & 0xffu) >= 16u);
        CHECK((get_u32(0x107f54 + iso * 136 + 14 * 4) & 0xffffff00u) == 0x4b4b4b00u);
        CHECK((get_u32(0x107f54 + iso * 136 + 14 * 4) & 0xffu) == expected_ee_pre_clips[iso - 4]);
    }

    uint8_t* patched_snap = static_cast<uint8_t*>(malloc(camcolor::kIspNvramSize));
    CHECK(patched_snap != nullptr);
    memcpy(patched_snap, buf, camcolor::kIspNvramSize);
    camcolor::NvramPatchStats stats2;
    camcolor::nvram_patch_isp(buf, camcolor::kIspNvramSize, &stats2);
    CHECK(!stats2.ynr_capture && !stats2.cnr_capture && !stats2.cnr_scene && !stats2.cnr_50mp &&
          !stats2.abf_capture && !stats2.hfg_capture && !stats2.ee_capture && !stats2.ee_preview &&
          !stats2.ee_50mp && !stats2.nr3d && !stats2.dng_ccm && !stats2.noise_profile);
    CHECK(memcmp(buf, patched_snap, camcolor::kIspNvramSize) == 0);
    free(patched_snap);

    CHECK(get_u32(0x13d574 + 1 * 132 + 8) == 0x421083e0u);
    CHECK(get_u32(0x13d574 + 2 * 132 + 8) == 0x421083e0u);
    CHECK(get_u32(0x13d574 + 5 * 132 + 8) == 0x42108720u);
    CHECK(get_u32(0x13d574 + 7 * 132 + 8) == 0x42108720u);

    for (size_t i = 0; i < 4; ++i) {
        uint32_t regs[6];
        for (size_t w = 0; w < 6; ++w) {
            regs[w] = get_u32(0x2b7e48 + (i * 6 + w) * 4);
        }
        int32_t coeff[9];
        camcolor::ccm_decode(regs, coeff);
        for (int r = 0; r < 3; ++r) {
            CHECK(coeff[r * 3] + coeff[r * 3 + 1] + coeff[r * 3 + 2] == 512);
        }
        CHECK(get_i32(0x2b7ea8 + (i * 3 + 1) * 4) == 512);
    }
    for (size_t ch = 0; ch < 4; ++ch) {
        CHECK(get_f64(0x4d29b0 + (ch * 4 + 0) * 8) > 0.0);
        CHECK(get_f64(0x4d29b0 + (ch * 4 + 1) * 8) >= 0.0);
        CHECK(get_f64(0x4d29b0 + (ch * 4 + 2) * 8) > 0.0);
        CHECK(get_f64(0x4d29b0 + (ch * 4 + 3) * 8) >= 0.0);
    }
    free(buf);
}

void test_nvram_patch_ae_pline() {
    uint8_t* buf = static_cast<uint8_t*>(calloc(1, camcolor::kAePlineSize));
    CHECK(buf != nullptr);
    if (buf == nullptr) {
        return;
    }
    auto put_u32 = [&](size_t off, uint32_t v) { memcpy(buf + off, &v, sizeof(v)); };
    auto get_u32 = [&](size_t off) {
        uint32_t v = 0;
        memcpy(&v, buf + off, sizeof(v));
        return v;
    };
    auto put_i32 = [&](size_t off, int32_t v) { memcpy(buf + off, &v, sizeof(v)); };
    auto get_i32 = [&](size_t off) {
        int32_t v = 0;
        memcpy(&v, buf + off, sizeof(v));
        return v;
    };
    auto put_row = [&](size_t off, uint32_t t, uint32_t afe, uint32_t isp, uint32_t misc) {
        put_u32(off + 0, t);
        put_u32(off + 4, afe);
        put_u32(off + 8, isp);
        put_u32(off + 12, misc);
    };

    camcolor::AePlinePatchStats stats;
    camcolor::nvram_patch_ae_pline(buf, camcolor::kAePlineSize - 1, 1, &stats);
    CHECK(stats.aborted);
    camcolor::nvram_patch_ae_pline(buf, camcolor::kAePlineSize, 1, &stats);
    CHECK(stats.aborted);

    const int32_t map0_row0[12] = {1, 0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 32};
    for (size_t c = 0; c < 12; ++c) {
        put_i32(c * 4, map0_row0[c]);
    }

    const size_t base = 0x10e0;
    const size_t stride = 0x1928;
    const int32_t eids[7] = {0, 1, 2, 5, 32, 35, 36};
    for (size_t s = 0; s < 7; ++s) {
        const size_t slot = base + s * stride;
        const int32_t eid = eids[s];
        put_i32(slot + 0, eid);
        if (eid == 5 || eid == 35 || eid == 36) {
            put_u32(slot + 4, 132u);
            put_i32(slot + 8, -20);
            put_i32(slot + 12, 117);
            put_i32(slot + 16, -15);
            put_row(slot + 0x20, 68u, 1024u, 1024u, 7u);
            put_row(slot + 0xca0 + 100 * 16, 40001u, 1024u, 1024u, 9u);
            const uint32_t sentinel =
                    eid == 5 ? 0x55667788u : (eid == 35 ? 0x66778899u : 0x778899aau);
            put_u32(slot + stride - 8, sentinel);
        } else {
            put_u32(slot + 4, 162u);
            put_i32(slot + 8, -20);
            put_i32(slot + 12, 103);
            put_i32(slot + 16, -57);
            for (uint32_t i = 0; i < 162; ++i) {
                const double ev = 91.0 * pow(2.0, static_cast<double>(i) * 0.1);
                uint32_t t60 = 25003u;
                if (i < 65) {
                    t60 = static_cast<uint32_t>(lround(ev));
                } else if (i < 75) {
                    t60 = 8331u;
                } else if (i < 81) {
                    t60 = 16661u;
                } else if (i < 115) {
                    t60 = 25003u;
                } else if (i < 120) {
                    t60 = 33299u;
                } else if (i < 130) {
                    t60 = 41663u;
                } else if (i < 150) {
                    t60 = 66667u;
                } else {
                    t60 = 99997u;
                }
                double gain60 = ev / static_cast<double>(t60);
                uint32_t afe60 = static_cast<uint32_t>(lround(gain60 * 1024.0));
                uint32_t isp60 = 1024u;
                if (afe60 < 1024u) {
                    afe60 = 1024u;
                }
                if (afe60 > 16384u) {
                    isp60 = static_cast<uint32_t>(lround(gain60 / 16.0 * 1024.0));
                    if (isp60 < 1024u) {
                        isp60 = 1024u;
                    }
                    if (isp60 > 4096u) {
                        isp60 = 4096u;
                    }
                    afe60 = 16384u;
                }
                put_row(slot + 0x20 + i * 16, t60, afe60, isp60, 0x100u + i);

                uint32_t t50 = 29996u;
                if (i < 68) {
                    t50 = static_cast<uint32_t>(lround(ev));
                } else if (i < 77) {
                    t50 = 9999u;
                } else if (i < 83) {
                    t50 = 19997u;
                } else if (i < 116) {
                    t50 = 29996u;
                } else if (i < 129) {
                    t50 = 40006u;
                } else if (i < 150) {
                    t50 = 69997u;
                } else {
                    t50 = 99997u;
                }
                double gain50 = ev / static_cast<double>(t50);
                uint32_t afe50 = static_cast<uint32_t>(lround(gain50 * 1024.0));
                uint32_t isp50 = 1024u;
                if (afe50 < 1024u) {
                    afe50 = 1024u;
                }
                if (afe50 > 16384u) {
                    isp50 = static_cast<uint32_t>(lround(gain50 / 16.0 * 1024.0));
                    if (isp50 < 1024u) {
                        isp50 = 1024u;
                    }
                    if (isp50 > 4096u) {
                        isp50 = 4096u;
                    }
                    afe50 = 16384u;
                }
                put_row(slot + 0xca0 + i * 16, t50, afe50, isp50, 0x200u + i);
            }
            put_u32(slot + stride - 8, 0x11223344u + static_cast<uint32_t>(s));
        }
    }

    uint8_t* stock_copy = static_cast<uint8_t*>(malloc(camcolor::kAePlineSize));
    CHECK(stock_copy != nullptr);
    memcpy(stock_copy, buf, camcolor::kAePlineSize);

    const int32_t bad_row1[12] = {2, 0, 28, 1, 3, 4, 5, 6, 7, 8, 9, 28};
    for (size_t c = 0; c < 12; ++c) {
        put_i32(48 + c * 4, bad_row1[c]);
    }
    camcolor::nvram_patch_ae_pline(buf, camcolor::kAePlineSize, 1, &stats);
    CHECK(stats.aborted && stats.video_conflicts == 1);
    CHECK(memcmp(buf + 0x10e0, stock_copy + 0x10e0, camcolor::kAePlineSize - 0x10e0) == 0);
    for (size_t c = 0; c < 12; ++c) {
        put_i32(48 + c * 4, 0);
    }

    const size_t slot2 = base + 2 * stride;
    const size_t slot5 = base + 3 * stride;
    const size_t slot35 = base + 5 * stride;
    const size_t slot36 = base + 6 * stride;

    camcolor::nvram_patch_ae_pline(buf, camcolor::kAePlineSize, 0, &stats);
    CHECK(!stats.aborted && stats.custom1_pline && stats.eis_pline && stats.eids_patched == 0);
    CHECK(stats.video_eids_patched == 3 && stats.video_rows_changed[0] > 0 &&
          stats.video_rows_changed[1] > 0);
    CHECK(get_i32(slot5 + 0) == 5 && get_u32(slot5 + 4) == 162u);
    CHECK(get_u32(slot5 + stride - 8) == 0x55667788u);
    CHECK(get_i32(slot35 + 0) == 35 && get_u32(slot35 + 4) == 162u &&
          get_i32(slot35 + 12) == 103 && get_i32(slot35 + 16) == -57);
    CHECK(get_u32(slot35 + stride - 8) == 0x66778899u);
    CHECK(get_i32(slot36 + 0) == 36 && get_u32(slot36 + 4) == 162u &&
          get_i32(slot36 + 12) == 103 && get_i32(slot36 + 16) == -57);
    CHECK(get_u32(slot36 + stride - 8) == 0x778899aau);
    CHECK(memcmp(buf + base + 0 * stride, stock_copy + base + 0 * stride, stride) == 0);
    CHECK(memcmp(buf + base + 1 * stride, stock_copy + base + 1 * stride, stride) == 0);
    CHECK(memcmp(buf + base + 4 * stride, stock_copy + base + 4 * stride, stride) == 0);

    memcpy(buf, stock_copy, camcolor::kAePlineSize);
    camcolor::nvram_patch_ae_pline(buf, camcolor::kAePlineSize, 1, &stats);
    CHECK(!stats.aborted && stats.custom1_pline && stats.eis_pline && stats.eids_patched == 4);
    CHECK(stats.video_eids_patched == 3 && stats.video_rows_changed[0] > 0 &&
          stats.video_rows_changed[1] > 0);
    CHECK(stats.video_conflicts == 0 && stats.mono_violations == 0 && stats.longer_shutter == 0);
    CHECK(stats.max_rel_err <= 0.008);
    CHECK(stats.rows_changed[0] > 0 && stats.rows_changed[1] > 0);
    CHECK(get_u32(slot5 + stride - 8) == 0x55667788u);
    CHECK(get_u32(slot35 + stride - 8) == 0x66778899u);
    CHECK(get_u32(slot36 + stride - 8) == 0x778899aau);
    CHECK(memcmp(buf + slot35 + 0x20, buf + slot2 + 0x20, 0x1900) == 0);
    CHECK(memcmp(buf + slot36 + 0x20, buf + slot2 + 0x20, 0x1900) == 0);
    CHECK(memcmp(buf, stock_copy, 0x10e0) == 0);
    for (uint32_t i = 0; i < 162; ++i) {
        const uint32_t t60 = get_u32(slot5 + 0x20 + i * 16);
        const uint32_t afe60 = get_u32(slot5 + 0x20 + i * 16 + 4);
        const uint32_t isp60 = get_u32(slot5 + 0x20 + i * 16 + 8);
        const uint32_t t50 = get_u32(slot5 + 0xca0 + i * 16);
        CHECK(t50 != 8000u);
        if (t60 == 8331u || t60 == 16661u) {
            CHECK(afe60 <= 8192u && isp60 == 1024u);
        }
        if (t60 == 41663u && i <= 127u) {
            CHECK(afe60 <= 15360u && isp60 == 1024u);
        }
    }
    const size_t slot1 = base + 1 * stride;
    bool saw_ois_60 = false;
    bool saw_ois_50 = false;
    for (uint32_t i = 0; i < 162; ++i) {
        const uint32_t t60 = get_u32(slot1 + 0x20 + i * 16);
        const uint32_t afe60 = get_u32(slot1 + 0x20 + i * 16 + 4);
        const uint32_t isp60 = get_u32(slot1 + 0x20 + i * 16 + 8);
        const uint32_t t50 = get_u32(slot1 + 0xca0 + i * 16);
        const uint32_t afe50 = get_u32(slot1 + 0xca0 + i * 16 + 4);
        const uint32_t isp50 = get_u32(slot1 + 0xca0 + i * 16 + 8);
        if (t60 == 16661u) {
            CHECK(afe60 <= 8192u && isp60 == 1024u);
        }
        if (t50 == 19997u) {
            CHECK(afe50 <= 8192u && isp50 == 1024u);
        }
        if (t60 == 41663u && afe60 == 16384u && isp60 > 1024u) {
            saw_ois_60 = true;
        }
        if (t50 == 40006u && afe50 == 16384u && isp50 > 1024u) {
            saw_ois_50 = true;
        }
    }
    CHECK(saw_ois_60 && saw_ois_50);
    const size_t vslots[3] = {slot2, slot35, slot36};
    for (const size_t vslot : vslots) {
        uint32_t max_afe60_30 = 0;
        uint32_t max_isp60_30 = 0;
        uint32_t max_afe60_24 = 0;
        uint32_t max_isp60_24 = 0;
        uint32_t max_afe50_30 = 0;
        uint32_t max_isp50_30 = 0;
        uint32_t max_afe50_24 = 0;
        uint32_t max_isp50_24 = 0;
        bool saw_tail60 = false;
        bool saw_tail50 = false;
        for (uint32_t i = 0; i < 162; ++i) {
            const uint32_t st60 = get_u32(slot2 + 0x20 + i * 16);
            const uint32_t st50 = get_u32(slot2 + 0xca0 + i * 16);
            const uint32_t t60 = get_u32(vslot + 0x20 + i * 16);
            const uint32_t afe60 = get_u32(vslot + 0x20 + i * 16 + 4);
            const uint32_t isp60 = get_u32(vslot + 0x20 + i * 16 + 8);
            const uint32_t t50 = get_u32(vslot + 0xca0 + i * 16);
            const uint32_t afe50 = get_u32(vslot + 0xca0 + i * 16 + 4);
            const uint32_t isp50 = get_u32(vslot + 0xca0 + i * 16 + 8);
            if (st60 < 33299u) {
                CHECK(memcmp(buf + vslot + 0x20 + i * 16, stock_copy + slot2 + 0x20 + i * 16, 16) ==
                      0);
            }
            if (st50 < 29996u) {
                CHECK(memcmp(buf + vslot + 0xca0 + i * 16, stock_copy + slot2 + 0xca0 + i * 16,
                             16) == 0);
            }
            if (10000000u / t60 >= 285u &&
                static_cast<uint64_t>(afe60) * isp60 >
                        static_cast<uint64_t>(max_afe60_30) * max_isp60_30) {
                max_afe60_30 = afe60;
                max_isp60_30 = isp60;
            }
            if (10000000u / t60 >= 228u &&
                static_cast<uint64_t>(afe60) * isp60 >
                        static_cast<uint64_t>(max_afe60_24) * max_isp60_24) {
                max_afe60_24 = afe60;
                max_isp60_24 = isp60;
            }
            if (10000000u / t50 >= 285u &&
                static_cast<uint64_t>(afe50) * isp50 >
                        static_cast<uint64_t>(max_afe50_30) * max_isp50_30) {
                max_afe50_30 = afe50;
                max_isp50_30 = isp50;
            }
            if (10000000u / t50 >= 228u &&
                static_cast<uint64_t>(afe50) * isp50 >
                        static_cast<uint64_t>(max_afe50_24) * max_isp50_24) {
                max_afe50_24 = afe50;
                max_isp50_24 = isp50;
            }
            if (t60 == 99997u && afe60 == 16384u) {
                saw_tail60 = true;
            }
            if (t50 == 99997u && afe50 == 16384u) {
                saw_tail50 = true;
            }
        }
        CHECK(max_afe60_30 == 16384u && max_isp60_30 >= 3500u);
        CHECK(max_afe60_24 == 16384u && max_isp60_24 >= 3500u);
        CHECK(max_afe50_30 == 16384u && max_isp50_30 >= 3500u);
        CHECK(max_afe50_24 == 16384u && max_isp50_24 >= 3500u);
        CHECK(saw_tail60 && saw_tail50);
    }

    uint8_t* patched_copy = static_cast<uint8_t*>(malloc(camcolor::kAePlineSize));
    CHECK(patched_copy != nullptr);
    memcpy(patched_copy, buf, camcolor::kAePlineSize);
    camcolor::nvram_patch_ae_pline(buf, camcolor::kAePlineSize, 1, &stats);
    CHECK(!stats.aborted && !stats.custom1_pline && !stats.eis_pline &&
          stats.rows_changed[0] == 0 && stats.rows_changed[1] == 0 &&
          stats.video_rows_changed[0] == 0 && stats.video_rows_changed[1] == 0);
    CHECK(memcmp(buf, patched_copy, camcolor::kAePlineSize) == 0);

    memcpy(buf, stock_copy, camcolor::kAePlineSize);
    put_u32(slot36 + 4, 0u);
    uint8_t* missing_copy = static_cast<uint8_t*>(malloc(camcolor::kAePlineSize));
    CHECK(missing_copy != nullptr);
    memcpy(missing_copy, buf, camcolor::kAePlineSize);
    camcolor::nvram_patch_ae_pline(buf, camcolor::kAePlineSize, 1, &stats);
    CHECK(stats.aborted && stats.eids_missing == 1);
    CHECK(memcmp(buf, missing_copy, camcolor::kAePlineSize) == 0);

    free(missing_copy);
    free(patched_copy);
    free(stock_copy);
    free(buf);
}

void test_nvram_patch_3a() {
    uint8_t* buf = static_cast<uint8_t*>(calloc(1, camcolor::k3aNvramSize));
    CHECK(buf != nullptr);
    if (buf == nullptr) {
        return;
    }
    auto put_i32 = [&](size_t off, int32_t v) { memcpy(buf + off, &v, sizeof(v)); };
    auto put_gain = [&](size_t off, int32_t r, int32_t g, int32_t b) {
        put_i32(off, r);
        put_i32(off + 4, g);
        put_i32(off + 8, b);
    };
    auto put_xy = [&](size_t off, int32_t x, int32_t y) {
        put_i32(off, x);
        put_i32(off + 4, y);
    };
    auto put_win = [&](size_t off, int32_t r, int32_t l, int32_t u, int32_t d) {
        put_i32(off, r);
        put_i32(off + 4, l);
        put_i32(off + 8, u);
        put_i32(off + 12, d);
    };
    auto get_i32 = [&](size_t off) {
        int32_t v = 0;
        memcpy(&v, buf + off, sizeof(v));
        return v;
    };

    camcolor::Awb3aPatchStats stats;
    camcolor::nvram_patch_3a(buf, camcolor::k3aNvramSize - 1, &stats);
    CHECK(stats.aborted && stats.tables_patched == 0);
    camcolor::nvram_patch_3a(buf, camcolor::k3aNvramSize, &stats);
    CHECK(stats.aborted && stats.tables_patched == 0);

    const int32_t rot_mat[5] = {11, 251, 50, -183, 128};
    const int32_t cct_tab[10] = {2300, 2850, 3750, 5100, 6500, -451, -371, -216, -129, 0};
    const int32_t oxy[8][2] = {
            {0, 0}, {-332, -709}, {-251, -704}, {-92, -710},
            {-47, -725}, {-15, -651}, {110, -617}, {0, 0},
    };
    const int32_t rxy[8][2] = {
            {0, 0}, {-464, -630}, {-384, -641}, {-229, -678},
            {-188, -702}, {-142, -635}, {-13, -626}, {-30, -693},
    };
    const int32_t wins[17][4] = {
            {0, 0, 0, 0},
            {-291, -637, -555, -659},
            {-291, -864, -659, -792},
            {-170, -291, -546, -690},
            {-118, -291, -690, -782},
            {17, -170, -546, -690},
            {245, 17, -546, -656},
            {17, -118, -690, -782},
            {245, -864, -521, -792},
            {42, -170, -546, -690},
            {142, -33, -546, -690},
            {242, -33, -546, -690},
            {-170, -330, -546, -690},
            {37, -329, -576, -752},
            {-284, -484, -576, -752},
            {-284, -484, -546, -690},
            {5000, -5000, 5000, -5000},
    };
    const int32_t preset[8][3] = {
            {1280, 512, 1094}, {1452, 512, 906},  {1531, 512, 836},  {1050, 512, 1471},
            {1262, 512, 1309}, {980, 512, 1912},  {911, 512, 1821},  {512, 512, 512},
    };

    auto fill_donor = [&]() {
        memset(buf, 0, camcolor::k3aNvramSize);
        for (size_t i = 0; i < 5; ++i) {
            const size_t base = 0x17a8e8 + i * 0x3858;
            put_gain(base + 0x054, 1369, 512, 1017);
            for (size_t k = 0; k < 8; ++k) {
                put_xy(base + 0x0c0 + k * 8, oxy[k][0], oxy[k][1]);
                put_xy(base + 0x100 + k * 8, rxy[k][0], rxy[k][1]);
            }
            put_gain(base + 0x140 + 0 * 12, 512, 512, 512);
            put_gain(base + 0x140 + 1 * 12, 852, 512, 2096);
            put_gain(base + 0x140 + 2 * 12, 946, 512, 1864);
            put_gain(base + 0x140 + 3 * 12, 1183, 512, 1516);
            put_gain(base + 0x140 + 4 * 12, 1282, 512, 1456);
            put_gain(base + 0x140 + 5 * 12, 1212, 512, 1261);
            put_gain(base + 0x140 + 6 * 12, 1369, 512, 1017);
            put_gain(base + 0x140 + 7 * 12, 512, 512, 512);
            for (size_t k = 0; k < 5; ++k) {
                put_i32(base + 0x1a0 + k * 4, rot_mat[k]);
            }
            put_gain(base + 0x1b4 + 0 * 12, 1369, 512, 1017);
            put_gain(base + 0x1b4 + 1 * 12, 1210, 512, 1261);
            put_gain(base + 0x1b4 + 2 * 12, 1137, 512, 1337);
            put_gain(base + 0x1b4 + 3 * 12, 1204, 512, 955);
            put_gain(base + 0x1b4 + 4 * 12, 1113, 512, 1160);
            for (size_t k = 0; k < 17; ++k) {
                put_win(base + 0x1f0 + k * 16, wins[k][0], wins[k][1], wins[k][2], wins[k][3]);
            }
            for (size_t k = 0; k < 8; ++k) {
                put_gain(base + 0x300 + k * 12, preset[k][0], preset[k][1], preset[k][2]);
            }
            for (size_t k = 0; k < 10; ++k) {
                put_i32(base + 0x360 + k * 4, cct_tab[k]);
            }
            put_i32(base + 0x3d4, 1);
            put_i32(base + 0x3d8, 20);
            for (size_t k = 0; k < 8 * 23; ++k) {
                put_gain(base + 0x3dc + k * 12, 512, 512, 512);
            }
            put_gain(base + 0x4f0, 518, 512, 502);
            put_gain(base + 0x3dc + (1 * 23 + 8) * 12, 458, 512, 552);
            put_gain(base + 0x3dc + (2 * 23 + 8) * 12, 442, 512, 572);
            put_gain(base + 0x3dc + (3 * 23 + 12) * 12, 542, 512, 452);
            put_gain(base + 0x3dc + (5 * 23 + 12) * 12, 532, 512, 470);
            put_gain(base + 0x3dc + (6 * 23 + 12) * 12, 522, 512, 482);
            put_gain(base + 0x3dc + (7 * 23 + 13) * 12, 543, 512, 522);
            put_i32(base + 0xc7c, 115);
            put_i32(base + 0xc80, 155);
            put_i32(base + 0xc84, 80);
            put_i32(base + 0xc88, 135);
            for (size_t k = 0; k < 16; ++k) {
                put_gain(base + 0x1064 + k * 0x78, 1369, 512, 1017);
                if (k == 0) {
                    put_win(base + 0x1070 + k * 0x78, -68, -341, -782, -882);
                }
            }
        }
    };

    auto apply_legacy_v1_table = [&](size_t base) {
        auto scale_ch = [](int32_t v, int64_t num, int64_t den) {
            return static_cast<int32_t>((static_cast<int64_t>(v) * num + den / 2) / den);
        };
        auto scale_g = [&](size_t off) {
            const int32_t r = get_i32(off);
            const int32_t g = get_i32(off + 4);
            const int32_t b = get_i32(off + 8);
            if (g != 512 || (r == 512 && b == 512) || r <= 0 || b <= 0) {
                return;
            }
            put_i32(off, scale_ch(r, 1148, 1212));
            put_i32(off + 8, scale_ch(b, 1074, 1261));
        };
        auto shift_w = [&](size_t off) {
            int32_t w[4];
            for (size_t k = 0; k < 4; ++k) {
                w[k] = get_i32(off + k * 4);
                if (w[k] >= 4096 || w[k] <= -4096) {
                    return;
                }
            }
            if ((w[0] == 0 && w[1] == 0 && w[2] == 0 && w[3] == 0) || w[0] < w[1] || w[2] < w[3]) {
                return;
            }
            put_win(off, w[0] + 54, w[1] + 54, w[2] + 70, w[3] + 70);
        };
        scale_g(base + 0x054);
        for (size_t k = 0; k < 8; ++k) {
            scale_g(base + 0x140 + k * 12);
            scale_g(base + 0x300 + k * 12);
        }
        for (size_t k = 0; k < 5; ++k) {
            scale_g(base + 0x1b4 + k * 12);
        }
        for (size_t k = 0; k < 16; ++k) {
            scale_g(base + 0x1064 + k * 0x78);
            shift_w(base + 0x1070 + k * 0x78);
        }
        for (size_t k = 1; k < 8; ++k) {
            const int32_t ox = get_i32(base + 0x0c0 + k * 8);
            const int32_t oy = get_i32(base + 0x0c0 + k * 8 + 4);
            if (ox != 0 || oy != 0) {
                put_xy(base + 0x0c0 + k * 8, ox + 39, oy + 79);
            }
            const int32_t rx = get_i32(base + 0x100 + k * 8);
            const int32_t ry = get_i32(base + 0x100 + k * 8 + 4);
            if (rx != 0 || ry != 0) {
                put_xy(base + 0x100 + k * 8, rx + 54, ry + 70);
            }
        }
        for (size_t k = 1; k < 16; ++k) {
            shift_w(base + 0x1f0 + k * 16);
        }
    };

    auto apply_legacy_v2_table = [&](size_t base) {
        auto scale_ch = [](int32_t v, int64_t num, int64_t den) {
            return static_cast<int32_t>((static_cast<int64_t>(v) * num + den / 2) / den);
        };
        auto scale_g = [&](size_t off) {
            const int32_t r = get_i32(off);
            const int32_t g = get_i32(off + 4);
            const int32_t b = get_i32(off + 8);
            if (g != 512 || (r == 512 && b == 512) || r <= 0 || b <= 0) {
                return;
            }
            put_i32(off, scale_ch(r, 1410, 1369));
            put_i32(off + 8, scale_ch(b, 960, 1017));
        };
        auto shift_w = [&](size_t off) {
            int32_t w[4];
            for (size_t k = 0; k < 4; ++k) {
                w[k] = get_i32(off + k * 4);
                if (w[k] >= 4096 || w[k] <= -4096) {
                    return;
                }
            }
            if ((w[0] == 0 && w[1] == 0 && w[2] == 0 && w[3] == 0) || w[0] < w[1] || w[2] < w[3]) {
                return;
            }
            put_win(off, w[0] + 34, w[1] + 34, w[2] + 4, w[3] + 4);
        };
        scale_g(base + 0x054);
        for (size_t k = 0; k < 8; ++k) {
            scale_g(base + 0x140 + k * 12);
            scale_g(base + 0x300 + k * 12);
        }
        for (size_t k = 0; k < 5; ++k) {
            scale_g(base + 0x1b4 + k * 12);
        }
        for (size_t k = 0; k < 16; ++k) {
            scale_g(base + 0x1064 + k * 0x78);
            shift_w(base + 0x1070 + k * 0x78);
        }
        for (size_t k = 1; k < 8; ++k) {
            const int32_t ox = get_i32(base + 0x0c0 + k * 8);
            const int32_t oy = get_i32(base + 0x0c0 + k * 8 + 4);
            if (ox != 0 || oy != 0) {
                put_xy(base + 0x0c0 + k * 8, ox + 32, oy + 10);
            }
            const int32_t rx = get_i32(base + 0x100 + k * 8);
            const int32_t ry = get_i32(base + 0x100 + k * 8 + 4);
            if (rx != 0 || ry != 0) {
                put_xy(base + 0x100 + k * 8, rx + 34, ry + 4);
            }
        }
        for (size_t k = 1; k < 16; ++k) {
            shift_w(base + 0x1f0 + k * 16);
        }
        for (size_t k = 0; k < 5; ++k) {
            const size_t off = base + 0x374 + k * 4;
            put_i32(off, get_i32(off) + 34);
        }
        for (size_t k = 0; k < 8 * 23; ++k) {
            put_gain(base + 0x3dc + k * 12, 512, 512, 512);
        }
    };

    fill_donor();
    put_gain(0x17a8e8 + 4 * 0x3858 + 0x054, 1291, 512, 962);
    camcolor::nvram_patch_3a(buf, camcolor::k3aNvramSize, &stats);
    CHECK(stats.aborted && stats.tables_patched == 0);
    CHECK(get_i32(0x17a8e8 + 0x054) == 1369);

    fill_donor();
    put_gain(0x17a8e8 + 4 * 0x3858 + 0x3dc + 100 * 12, 512, 0, 512);
    camcolor::nvram_patch_3a(buf, camcolor::k3aNvramSize, &stats);
    CHECK(stats.aborted && stats.tables_patched == 0);
    CHECK(get_i32(0x17a8e8 + 0x054) == 1369);

    fill_donor();
    put_i32(0x17a8e8 + 2 * 0x3858 + 0x0c0 + 1 * 8, INT32_MAX - 5);
    camcolor::nvram_patch_3a(buf, camcolor::k3aNvramSize, &stats);
    CHECK(stats.aborted && stats.tables_patched == 0);
    CHECK(get_i32(0x17a8e8 + 0x054) == 1369);

    fill_donor();
    apply_legacy_v2_table(0x17a8e8 + 2 * 0x3858);
    put_i32(0x17a8e8 + 2 * 0x3858 + 0x100 + 2 * 8, INT32_MIN + 5);
    camcolor::nvram_patch_3a(buf, camcolor::k3aNvramSize, &stats);
    CHECK(stats.aborted && stats.tables_patched == 0);
    CHECK(get_i32(0x17a8e8 + 0x054) == 1369);

    fill_donor();
    camcolor::nvram_patch_3a(buf, camcolor::k3aNvramSize, &stats);
    CHECK(!stats.aborted && stats.tables_patched == 5 && stats.tables_already_patched == 0);
    const int32_t expected_cct[10] = {2300, 2850, 3750, 5100, 6500, -430, -350, -188, -73, 21};
    for (size_t i = 0; i < 5; ++i) {
        const size_t base = 0x17a8e8 + i * 0x3858;
        CHECK(get_i32(base + 0x054) == 1340 && get_i32(base + 0x058) == 512 &&
              get_i32(base + 0x05c) == 955);
        CHECK(get_i32(base + 0x140) == 512 && get_i32(base + 0x148) == 512);
        CHECK(get_i32(base + 0x140 + 1 * 12) == 834 &&
              get_i32(base + 0x140 + 1 * 12 + 8) == 1968);
        CHECK(get_i32(base + 0x140 + 2 * 12) == 926 &&
              get_i32(base + 0x140 + 2 * 12 + 8) == 1750);
        CHECK(get_i32(base + 0x140 + 3 * 12) == 1108 &&
              get_i32(base + 0x140 + 3 * 12 + 8) == 1362);
        CHECK(get_i32(base + 0x140 + 4 * 12) == 1202 &&
              get_i32(base + 0x140 + 4 * 12 + 8) == 1308);
        CHECK(get_i32(base + 0x140 + 5 * 12) == 1178 &&
              get_i32(base + 0x140 + 5 * 12 + 8) == 1088);
        CHECK(get_i32(base + 0x140 + 6 * 12) == 1340 &&
              get_i32(base + 0x140 + 6 * 12 + 8) == 955);
        CHECK(get_i32(base + 0x140 + 7 * 12) == 512 &&
              get_i32(base + 0x140 + 7 * 12 + 8) == 512);
        CHECK(get_i32(base + 0x1b4) == 1340 && get_i32(base + 0x1bc) == 955);
        CHECK(get_i32(base + 0x1b4 + 1 * 12) == 1176 &&
              get_i32(base + 0x1b4 + 1 * 12 + 8) == 1088);
        CHECK(get_i32(base + 0x1b4 + 2 * 12) == 1105 &&
              get_i32(base + 0x1b4 + 2 * 12 + 8) == 1154);
        CHECK(get_i32(base + 0x300) == 1253 && get_i32(base + 0x308) == 1027);
        CHECK(get_i32(base + 0x300 + 7 * 12) == 512 &&
              get_i32(base + 0x300 + 7 * 12 + 8) == 512);
        CHECK(get_i32(base + 0x0c0 + 3 * 8) == -76 && get_i32(base + 0x0c0 + 3 * 8 + 4) == -646);
        CHECK(get_i32(base + 0x0c0 + 4 * 8) == -31 && get_i32(base + 0x0c0 + 4 * 8 + 4) == -662);
        CHECK(get_i32(base + 0x0c0 + 5 * 8) == 29 && get_i32(base + 0x0c0 + 5 * 8 + 4) == -586);
        CHECK(get_i32(base + 0x0c0 + 6 * 8) == 125 && get_i32(base + 0x0c0 + 6 * 8 + 4) == -586);
        CHECK(get_i32(base + 0x100 + 3 * 8) == -201 && get_i32(base + 0x100 + 3 * 8 + 4) == -619);
        CHECK(get_i32(base + 0x100 + 4 * 8) == -160 && get_i32(base + 0x100 + 4 * 8 + 4) == -643);
        CHECK(get_i32(base + 0x100 + 5 * 8) == -86 && get_i32(base + 0x100 + 5 * 8 + 4) == -580);
        CHECK(get_i32(base + 0x100 + 6 * 8) == 8 && get_i32(base + 0x100 + 6 * 8 + 4) == -598);
        CHECK(get_i32(base + 0x100 + 7 * 8) == -9 && get_i32(base + 0x100 + 7 * 8 + 4) == -665);
        CHECK(get_i32(base + 0x1f0) == 0 && get_i32(base + 0x1f4) == 0 &&
              get_i32(base + 0x1f8) == 0 && get_i32(base + 0x1fc) == 0);
        CHECK(get_i32(base + 0x200) == -270 && get_i32(base + 0x204) == -616 &&
              get_i32(base + 0x208) == -527 && get_i32(base + 0x20c) == -631);
        CHECK(get_i32(base + 0x220) == -149 && get_i32(base + 0x224) == -270 &&
              get_i32(base + 0x228) == -518 && get_i32(base + 0x22c) == -634);
        CHECK(get_i32(base + 0x230) == -97 && get_i32(base + 0x234) == -270 &&
              get_i32(base + 0x238) == -634 && get_i32(base + 0x23c) == -690);
        CHECK(get_i32(base + 0x240) == 38 && get_i32(base + 0x244) == -149 &&
              get_i32(base + 0x248) == -518 && get_i32(base + 0x24c) == -634);
        CHECK(get_i32(base + 0x260) == 38 && get_i32(base + 0x264) == -97 &&
              get_i32(base + 0x268) == -634 && get_i32(base + 0x26c) == -690);
        CHECK(get_i32(base + 0x2e0) == -263 && get_i32(base + 0x2e4) == -463 &&
              get_i32(base + 0x2e8) == -518 && get_i32(base + 0x2ec) == -662);
        CHECK(get_i32(base + 0x2f0) == 5000 && get_i32(base + 0x2f4) == -5000 &&
              get_i32(base + 0x2f8) == 5000 && get_i32(base + 0x2fc) == -5000);
        for (size_t k = 0; k < 10; ++k) {
            CHECK(get_i32(base + 0x360 + k * 4) == expected_cct[k]);
        }
        CHECK(get_i32(base + 0x3d4) == 1 && get_i32(base + 0x3d8) == 20);
        for (size_t k = 0; k < 8 * 23; ++k) {
            CHECK(get_i32(base + 0x3dc + k * 12) == 512 &&
                  get_i32(base + 0x3dc + k * 12 + 4) == 512 &&
                  get_i32(base + 0x3dc + k * 12 + 8) == 512);
        }
        CHECK(get_i32(base + 0xc7c) == 115 && get_i32(base + 0xc80) == 155 &&
              get_i32(base + 0xc84) == 80 && get_i32(base + 0xc88) == 135);
        CHECK(get_i32(base + 0x1064) == 1340 && get_i32(base + 0x106c) == 955);
        CHECK(get_i32(base + 0x1070) == -47 && get_i32(base + 0x1074) == -320 &&
              get_i32(base + 0x1078) == -754 && get_i32(base + 0x107c) == -854);
        CHECK(get_i32(base + 0x1064 + 15 * 0x78) == 1340 &&
              get_i32(base + 0x1064 + 15 * 0x78 + 8) == 955);
    }

    uint8_t* snap = static_cast<uint8_t*>(malloc(camcolor::k3aNvramSize));
    CHECK(snap != nullptr);
    memcpy(snap, buf, camcolor::k3aNvramSize);
    camcolor::nvram_patch_3a(buf, camcolor::k3aNvramSize, &stats);
    CHECK(!stats.aborted && stats.tables_patched == 0 && stats.tables_already_patched == 5);
    CHECK(memcmp(buf, snap, camcolor::k3aNvramSize) == 0);

    const size_t mutated_offsets[] = {
            0x0c0 + 3 * 8, 0x0c0 + 4 * 8, 0x0c0 + 5 * 8,
            0x100 + 3 * 8, 0x100 + 4 * 8, 0x100 + 5 * 8,
            0x1b4, 0x1b4 + 1 * 12, 0x1b4 + 2 * 12,
            0x220 + 12, 0x230 + 12, 0x240 + 12, 0x260 + 12,
    };
    for (size_t off : mutated_offsets) {
        memcpy(buf, snap, camcolor::k3aNvramSize);
        const size_t target = 0x17a8e8 + 3 * 0x3858 + off;
        put_i32(target, get_i32(target) + 1);
        camcolor::nvram_patch_3a(buf, camcolor::k3aNvramSize, &stats);
        CHECK(stats.aborted && stats.tables_patched == 0 && stats.tables_already_patched == 0);
    }

    fill_donor();
    for (size_t i = 0; i < 5; ++i) {
        apply_legacy_v1_table(0x17a8e8 + i * 0x3858);
    }
    camcolor::nvram_patch_3a(buf, camcolor::k3aNvramSize, &stats);
    CHECK(!stats.aborted && stats.tables_patched == 5 && stats.tables_already_patched == 0);
    for (size_t i = 0; i < 5; ++i) {
        const size_t base = 0x17a8e8 + i * 0x3858;
        for (size_t off = 0; off < 0x3858; off += 4) {
            int32_t expected = 0;
            memcpy(&expected, snap + base + off, sizeof(expected));
            const int32_t got = get_i32(base + off);
            if (off == 0x344) {
                CHECK(abs(got - expected) <= 1);
            } else {
                CHECK(got == expected);
            }
        }
    }
    uint8_t* mig_snap = static_cast<uint8_t*>(malloc(camcolor::k3aNvramSize));
    CHECK(mig_snap != nullptr);
    memcpy(mig_snap, buf, camcolor::k3aNvramSize);
    camcolor::nvram_patch_3a(buf, camcolor::k3aNvramSize, &stats);
    CHECK(!stats.aborted && stats.tables_patched == 0 && stats.tables_already_patched == 5);
    CHECK(memcmp(buf, mig_snap, camcolor::k3aNvramSize) == 0);

    fill_donor();
    for (size_t i = 0; i < 5; ++i) {
        apply_legacy_v2_table(0x17a8e8 + i * 0x3858);
    }
    camcolor::nvram_patch_3a(buf, camcolor::k3aNvramSize, &stats);
    CHECK(!stats.aborted && stats.tables_patched == 5 && stats.tables_already_patched == 0);
    for (size_t i = 0; i < 5; ++i) {
        const size_t base = 0x17a8e8 + i * 0x3858;
        for (size_t off = 0; off < 0x3858; off += 4) {
            int32_t expected = 0;
            memcpy(&expected, snap + base + off, sizeof(expected));
            const int32_t got = get_i32(base + off);
            if (off == 0x154 || off == 0x160 || off == 0x1e0) {
                CHECK(abs(got - expected) <= 1);
            } else {
                CHECK(got == expected);
            }
        }
    }
    memcpy(mig_snap, buf, camcolor::k3aNvramSize);
    camcolor::nvram_patch_3a(buf, camcolor::k3aNvramSize, &stats);
    CHECK(!stats.aborted && stats.tables_patched == 0 && stats.tables_already_patched == 5);
    CHECK(memcmp(buf, mig_snap, camcolor::k3aNvramSize) == 0);

    fill_donor();
    for (size_t i = 0; i < 5; ++i) {
        const size_t base = 0x17a8e8 + i * 0x3858;
        apply_legacy_v1_table(base);
        auto scale_ch = [](int32_t v, int64_t num, int64_t den) {
            return static_cast<int32_t>((static_cast<int64_t>(v) * num + den / 2) / den);
        };
        auto undo_g = [&](size_t off) {
            const int32_t r = get_i32(off);
            const int32_t g = get_i32(off + 4);
            const int32_t b = get_i32(off + 8);
            if (g != 512 || (r == 512 && b == 512) || r <= 0 || b <= 0) {
                return;
            }
            put_i32(off, scale_ch(r, 1212, 1148));
            put_i32(off + 8, scale_ch(b, 1261, 1074));
        };
        auto undo_w = [&](size_t off) {
            int32_t w[4];
            for (size_t k = 0; k < 4; ++k) {
                w[k] = get_i32(off + k * 4);
                if (w[k] >= 4096 || w[k] <= -4096) {
                    return;
                }
            }
            if ((w[0] == 0 && w[1] == 0 && w[2] == 0 && w[3] == 0) || w[0] < w[1] || w[2] < w[3]) {
                return;
            }
            put_win(off, w[0] - 54, w[1] - 54, w[2] - 70, w[3] - 70);
        };
        undo_g(base + 0x054);
        for (size_t k = 0; k < 8; ++k) {
            undo_g(base + 0x140 + k * 12);
            undo_g(base + 0x300 + k * 12);
        }
        for (size_t k = 0; k < 5; ++k) {
            undo_g(base + 0x1b4 + k * 12);
        }
        for (size_t k = 0; k < 16; ++k) {
            undo_g(base + 0x1064 + k * 0x78);
            undo_w(base + 0x1070 + k * 0x78);
        }
        for (size_t k = 1; k < 8; ++k) {
            const int32_t ox = get_i32(base + 0x0c0 + k * 8);
            const int32_t oy = get_i32(base + 0x0c0 + k * 8 + 4);
            if (ox != 0 || oy != 0) {
                put_xy(base + 0x0c0 + k * 8, ox - 39, oy - 79);
            }
            const int32_t rx = get_i32(base + 0x100 + k * 8);
            const int32_t ry = get_i32(base + 0x100 + k * 8 + 4);
            if (rx != 0 || ry != 0) {
                put_xy(base + 0x100 + k * 8, rx - 54, ry - 70);
            }
        }
        for (size_t k = 1; k < 16; ++k) {
            undo_w(base + 0x1f0 + k * 16);
        }
        apply_legacy_v2_table(base);
    }
    camcolor::nvram_patch_3a(buf, camcolor::k3aNvramSize, &stats);
    CHECK(!stats.aborted && stats.tables_patched == 5 && stats.tables_already_patched == 0);
    for (size_t i = 0; i < 5; ++i) {
        const size_t base = 0x17a8e8 + i * 0x3858;
        for (size_t off = 0; off < 0x3858; off += 4) {
            int32_t expected = 0;
            memcpy(&expected, snap + base + off, sizeof(expected));
            const int32_t got = get_i32(base + off);
            if (off == 0x154 || off == 0x160 || off == 0x1e0 || off == 0x344) {
                CHECK(abs(got - expected) <= 1);
            } else {
                CHECK(got == expected);
            }
        }
    }

    fill_donor();
    memcpy(buf + 0x17a8e8, snap + 0x17a8e8, 2 * 0x3858);
    apply_legacy_v1_table(0x17a8e8 + 2 * 0x3858);
    apply_legacy_v2_table(0x17a8e8 + 3 * 0x3858);
    camcolor::nvram_patch_3a(buf, camcolor::k3aNvramSize, &stats);
    CHECK(!stats.aborted && stats.tables_patched == 3 && stats.tables_already_patched == 2);
    camcolor::nvram_patch_3a(buf, camcolor::k3aNvramSize, &stats);
    CHECK(!stats.aborted && stats.tables_patched == 0 && stats.tables_already_patched == 5);

    fill_donor();
    memcpy(buf + 0x17a8e8, snap + 0x17a8e8, 1 * 0x3858);
    apply_legacy_v1_table(0x17a8e8 + 1 * 0x3858);
    put_i32(0x17a8e8 + 1 * 0x3858 + 0x140 + 3 * 12, 1122);
    memcpy(mig_snap, buf, camcolor::k3aNvramSize);
    camcolor::nvram_patch_3a(buf, camcolor::k3aNvramSize, &stats);
    CHECK(stats.aborted && stats.tables_patched == 0 && stats.tables_already_patched == 0);
    CHECK(memcmp(buf, mig_snap, camcolor::k3aNvramSize) == 0);

    fill_donor();
    memcpy(buf + 0x17a8e8, snap + 0x17a8e8, 1 * 0x3858);
    apply_legacy_v2_table(0x17a8e8 + 1 * 0x3858);
    put_i32(0x17a8e8 + 1 * 0x3858 + 0x140 + 4 * 12, 1321);
    memcpy(mig_snap, buf, camcolor::k3aNvramSize);
    camcolor::nvram_patch_3a(buf, camcolor::k3aNvramSize, &stats);
    CHECK(stats.aborted && stats.tables_patched == 0 && stats.tables_already_patched == 0);
    CHECK(memcmp(buf, mig_snap, camcolor::k3aNvramSize) == 0);

    free(mig_snap);
    free(snap);
    free(buf);
}

void test_nvram_patch_lens() {
    uint8_t* buf = static_cast<uint8_t*>(calloc(1, camcolor::kLensNvramSize));
    CHECK(buf != nullptr);
    if (buf == nullptr) {
        return;
    }
    auto put_i32 = [&](size_t off, int32_t v) { memcpy(buf + off, &v, sizeof(v)); };
    auto get_i32 = [&](size_t off) {
        int32_t v = 0;
        memcpy(&v, buf + off, sizeof(v));
        return v;
    };

    camcolor::LensAfPatchStats stats;
    camcolor::nvram_patch_lens(nullptr, camcolor::kLensNvramSize, &stats);
    CHECK(stats.aborted && stats.tables_patched == 0);
    camcolor::nvram_patch_lens(buf, camcolor::kLensNvramSize - 1, &stats);
    CHECK(stats.aborted && stats.tables_patched == 0);
    camcolor::nvram_patch_lens(buf, camcolor::kLensNvramSize, &stats);
    CHECK(stats.aborted && stats.tables_patched == 0);

    const struct {
        size_t off;
        int32_t stock;
        int32_t patched;
    } still_fields[12] = {
            {0x052c, 55, 62},         {0x0548, 35, 42},         {0x0554, 40, 45},
            {0x06ac, 200210, 150160}, {0x06c0, 200200, 150150}, {0x0e38, 55, 70},
            {0x0e40, 60, 75},         {0x0e44, 50, 65},         {0x0e74, 0, 80},
            {0x0e78, 0, 85},          {0x0e94, 4, 3},           {0x0efc, 40, 45},
    };
    const struct {
        size_t off;
        int32_t stock;
        int32_t patched;
    } shared_fields[9] = {
            {0x0548, 35, 40},         {0x06ac, 200210, 170180}, {0x06c0, 200200, 170170},
            {0x0e38, 55, 65},         {0x0e40, 60, 68},         {0x0e44, 50, 60},
            {0x0e74, 0, 80},          {0x0e78, 0, 85},          {0x0e94, 4, 3},
    };
    const struct {
        size_t off;
        int32_t stock;
        int32_t legacy_v1;
        int32_t legacy_v2;
        int32_t patched;
    } video_fields[21] = {
            {0x0518, 90, 95, 94, 94},         {0x051c, 96, 98, 97, 97},
            {0x052c, 55, 45, 48, 48},         {0x0548, 35, 30, 35, 35},
            {0x0554, 40, 30, 40, 40},         {0x063c, 20, 50, 30, 30},
            {0x0640, 2, 5, 3, 3},             {0x064c, 15, 12, 18, 18},
            {0x0664, 100, 120, 100, 100},     {0x0678, 5, 8, 5, 5},
            {0x0914, 15, 45, 25, 25},         {0x0920, 3010, 3020, 3015, 3015},
            {0x0924, 2002, 3003, 2002, 2002}, {0x092c, 2300, 3500, 2600, 2600},
            {0x0930, 3, 5, 3, 3},             {0x0984, 400, 700, 500, 500},
            {0x0e38, 55, 40, 50, 50},         {0x0e40, 60, 40, 50, 50},
            {0x0e74, 0, 0, 0, 65},            {0x0e78, 0, 0, 0, 70},
            {0x0efc, 40, 20, 35, 35},
    };

    auto fill_stock = [&]() {
        memset(buf, 0, camcolor::kLensNvramSize);
        put_i32(0x0008, 1023);
        for (size_t idx = 0; idx < 5; ++idx) {
            const size_t base = 0x000c + idx * 0x3b2c;
            put_i32(base + 0x0000, static_cast<int32_t>(0x1000 + idx));
            for (const auto& f : video_fields) {
                put_i32(base + f.off, f.stock);
            }
            for (const auto& f : still_fields) {
                put_i32(base + f.off, f.stock);
            }
        }
        put_i32(0x127e8, 0x55aa1234);
        put_i32(camcolor::kLensNvramSize - 4, 0x76543210);
    };

    fill_stock();
    uint8_t* stock_snap = static_cast<uint8_t*>(malloc(camcolor::kLensNvramSize));
    CHECK(stock_snap != nullptr);
    memcpy(stock_snap, buf, camcolor::kLensNvramSize);

    put_i32(0x000c + 3 * 0x3b2c + 0x063c, 999);
    camcolor::nvram_patch_lens(buf, camcolor::kLensNvramSize, &stats);
    CHECK(stats.aborted && stats.tables_patched == 0 && stats.tables_already_patched == 0);
    CHECK(get_i32(0x000c + 0 * 0x3b2c + 0x0e74) == 0);
    CHECK(get_i32(0x000c + 2 * 0x3b2c + 0x063c) == 20);

    fill_stock();
    put_i32(0x000c + 1 * 0x3b2c + 0x06ac, 123456);
    camcolor::nvram_patch_lens(buf, camcolor::kLensNvramSize, &stats);
    CHECK(stats.aborted && stats.tables_patched == 0 && stats.tables_already_patched == 0);
    CHECK(get_i32(0x000c + 0 * 0x3b2c + 0x0e74) == 0);

    fill_stock();
    put_i32(0x000c + 0 * 0x3b2c + 0x0518, 91);
    camcolor::nvram_patch_lens(buf, camcolor::kLensNvramSize, &stats);
    CHECK(stats.aborted && stats.tables_patched == 0 && stats.tables_already_patched == 0);
    CHECK(memcmp(buf + 0x000c + 1 * 0x3b2c, stock_snap + 0x000c + 1 * 0x3b2c, 4 * 0x3b2c) == 0);

    fill_stock();
    put_i32(0x000c + 0 * 0x3b2c + 0x0e38, 777);
    camcolor::nvram_patch_lens(buf, camcolor::kLensNvramSize, &stats);
    CHECK(stats.aborted && stats.tables_patched == 0 && stats.tables_already_patched == 0);
    CHECK(memcmp(buf + 0x000c + 1 * 0x3b2c, stock_snap + 0x000c + 1 * 0x3b2c, 4 * 0x3b2c) == 0);

    fill_stock();
    camcolor::nvram_patch_lens(buf, camcolor::kLensNvramSize, &stats);
    CHECK(!stats.aborted && stats.tables_patched == 4 && stats.tables_already_patched == 0);
    CHECK(memcmp(buf + 0x000c + 4 * 0x3b2c, stock_snap + 0x000c + 4 * 0x3b2c, 0x3b2c) == 0);
    CHECK(memcmp(buf + 0x127e8, stock_snap + 0x127e8, camcolor::kLensNvramSize - 0x127e8) == 0);
    for (const auto& f : still_fields) {
        CHECK(get_i32(0x000c + 0 * 0x3b2c + f.off) == f.patched);
    }
    CHECK(get_i32(0x000c + 0 * 0x3b2c + 0x0518) == 90);
    CHECK(get_i32(0x000c + 0 * 0x3b2c + 0x051c) == 96);
    for (const auto& f : shared_fields) {
        CHECK(get_i32(0x000c + 1 * 0x3b2c + f.off) == f.patched);
    }
    CHECK(get_i32(0x000c + 1 * 0x3b2c + 0x052c) == 55);
    CHECK(get_i32(0x000c + 1 * 0x3b2c + 0x0efc) == 40);
    const size_t video_indices[2] = {2, 3};
    for (size_t idx : video_indices) {
        const size_t base = 0x000c + idx * 0x3b2c;
        for (const auto& f : video_fields) {
            CHECK(get_i32(base + f.off) == f.patched);
        }
        CHECK(get_i32(base + 0x06ac) == 200210);
        CHECK(get_i32(base + 0x0e44) == 50);
        CHECK(get_i32(base + 0x0e94) == 4);
    }

    uint8_t* patched_snap = static_cast<uint8_t*>(malloc(camcolor::kLensNvramSize));
    CHECK(patched_snap != nullptr);
    memcpy(patched_snap, buf, camcolor::kLensNvramSize);
    camcolor::nvram_patch_lens(buf, camcolor::kLensNvramSize, &stats);
    CHECK(!stats.aborted && stats.tables_patched == 0 && stats.tables_already_patched == 4);
    CHECK(memcmp(buf, patched_snap, camcolor::kLensNvramSize) == 0);

    memcpy(buf + 0x000c + 3 * 0x3b2c, stock_snap + 0x000c + 3 * 0x3b2c, 0x3b2c);
    camcolor::nvram_patch_lens(buf, camcolor::kLensNvramSize, &stats);
    CHECK(!stats.aborted && stats.tables_patched == 1 && stats.tables_already_patched == 3);
    CHECK(memcmp(buf, patched_snap, camcolor::kLensNvramSize) == 0);

    fill_stock();
    for (size_t idx : video_indices) {
        const size_t base = 0x000c + idx * 0x3b2c;
        for (const auto& f : video_fields) {
            put_i32(base + f.off, f.legacy_v1);
        }
    }
    camcolor::nvram_patch_lens(buf, camcolor::kLensNvramSize, &stats);
    CHECK(!stats.aborted && stats.tables_patched == 4 && stats.tables_already_patched == 0);
    CHECK(memcmp(buf, patched_snap, camcolor::kLensNvramSize) == 0);

    fill_stock();
    for (size_t idx : video_indices) {
        const size_t base = 0x000c + idx * 0x3b2c;
        for (const auto& f : video_fields) {
            put_i32(base + f.off, f.legacy_v2);
        }
    }
    camcolor::nvram_patch_lens(buf, camcolor::kLensNvramSize, &stats);
    CHECK(!stats.aborted && stats.tables_patched == 4 && stats.tables_already_patched == 0);
    CHECK(memcmp(buf, patched_snap, camcolor::kLensNvramSize) == 0);

    free(patched_snap);
    free(stock_snap);
    free(buf);
}

void test_nvram_patch_strobe() {
    uint8_t* buf = static_cast<uint8_t*>(calloc(1, camcolor::kStrobeNvramSize));
    CHECK(buf != nullptr);
    if (buf == nullptr) {
        return;
    }
    auto put_i32 = [&](size_t off, int32_t v) { memcpy(buf + off, &v, sizeof(v)); };
    auto get_i32 = [&](size_t off) {
        int32_t v = 0;
        memcpy(&v, buf + off, sizeof(v));
        return v;
    };

    camcolor::StrobePatchStats stats;
    camcolor::nvram_patch_strobe(nullptr, camcolor::kStrobeNvramSize, &stats);
    CHECK(stats.aborted && !stats.patched && !stats.already_patched);
    camcolor::nvram_patch_strobe(buf, camcolor::kStrobeNvramSize - 1, &stats);
    CHECK(stats.aborted && !stats.patched);
    camcolor::nvram_patch_strobe(buf, camcolor::kStrobeNvramSize, &stats);
    CHECK(stats.aborted && !stats.patched);

    auto fill_stock = [&]() {
        memset(buf, 0, camcolor::kStrobeNvramSize);
        put_i32(0x118, 6);
        put_i32(0x11c, 25);
        put_i32(0x120, -1);
        put_i32(0x128, 3600);
        put_i32(0x12c, 6);
        put_i32(0x130, 6);
        put_i32(0x134, -1);
        put_i32(0x13c, 6);
        put_i32(0x140, 6);
        put_i32(0x144, -1);
        put_i32(0x718, 0x12345678);
        put_i32(camcolor::kStrobeNvramSize - 4, 0x76543210);
    };

    fill_stock();
    put_i32(0x134, 0);
    camcolor::nvram_patch_strobe(buf, camcolor::kStrobeNvramSize, &stats);
    CHECK(stats.aborted && !stats.patched && !stats.already_patched);
    CHECK(get_i32(0x120) == -1 && get_i32(0x144) == -1);

    fill_stock();
    uint8_t* stock_snap = static_cast<uint8_t*>(malloc(camcolor::kStrobeNvramSize));
    CHECK(stock_snap != nullptr);
    memcpy(stock_snap, buf, camcolor::kStrobeNvramSize);

    camcolor::nvram_patch_strobe(buf, camcolor::kStrobeNvramSize, &stats);
    CHECK(!stats.aborted && stats.patched && !stats.already_patched);
    CHECK(get_i32(0x120) == 6 && get_i32(0x134) == 6 && get_i32(0x144) == 6);
    CHECK(get_i32(0x118) == 6 && get_i32(0x11c) == 25);
    CHECK(memcmp(buf + 0x1cc, stock_snap + 0x1cc, camcolor::kStrobeNvramSize - 0x1cc) == 0);

    uint8_t* patched_snap = static_cast<uint8_t*>(malloc(camcolor::kStrobeNvramSize));
    CHECK(patched_snap != nullptr);
    memcpy(patched_snap, buf, camcolor::kStrobeNvramSize);
    camcolor::nvram_patch_strobe(buf, camcolor::kStrobeNvramSize, &stats);
    CHECK(!stats.aborted && !stats.patched && stats.already_patched);
    CHECK(memcmp(buf, patched_snap, camcolor::kStrobeNvramSize) == 0);

    free(patched_snap);
    free(stock_snap);
    free(buf);
}

void test_nvram_patch_flash_cali() {
    uint8_t* buf = static_cast<uint8_t*>(calloc(1, camcolor::kFlashCaliNvramSize));
    CHECK(buf != nullptr);
    if (buf == nullptr) {
        return;
    }
    auto put_i32 = [&](size_t off, int32_t v) { memcpy(buf + off, &v, sizeof(v)); };
    auto put_i16 = [&](size_t off, int16_t v) { memcpy(buf + off, &v, sizeof(v)); };
    auto get_i16 = [&](size_t off) {
        int16_t v = 0;
        memcpy(&v, buf + off, sizeof(v));
        return v;
    };

    camcolor::FlashCaliPatchStats stats;
    camcolor::nvram_patch_flash_cali(nullptr, camcolor::kFlashCaliNvramSize, &stats);
    CHECK(stats.aborted && !stats.patched && !stats.already_patched);
    camcolor::nvram_patch_flash_cali(buf, camcolor::kFlashCaliNvramSize - 1, &stats);
    CHECK(stats.aborted && !stats.patched);
    camcolor::nvram_patch_flash_cali(buf, camcolor::kFlashCaliNvramSize, &stats);
    CHECK(stats.aborted && !stats.patched);

    auto fill_stock = [&]() {
        memset(buf, 0, camcolor::kFlashCaliNvramSize);
        put_i32(0x008, 10000);
        put_i32(0x00c, 1024);
        put_i32(0x010, 1024);
        put_i32(0x014, 0);
        const int16_t ytab[30] = {9999, 9999, 9994, 9992, 9989, 9988, 5636, 5664, 5675, 5675,
                                  5682, 5686, 5692, 5692, 5697, 5689, -1,   -1,   5688, 5692,
                                  -1,   -1,   5696, 5689, 5692, 5688, 5683, 5695, 5694, 5692};
        for (size_t d = 0; d < 30; ++d) {
            put_i16(0x018 + d * 2, ytab[d]);
            if (d < 6) {
                put_i16(0xc98 + d * 4, d == 1 ? 512 : (d < 3 ? 514 : 515));
                put_i16(0xc98 + d * 4 + 2, 512);
            } else if (d == 16 || d == 17 || d == 20 || d == 21) {
                put_i16(0xc98 + d * 4, 512);
                put_i16(0xc98 + d * 4 + 2, 512);
            } else {
                put_i16(0xc98 + d * 4, d <= 7 ? 1350 : 1349);
                put_i16(0xc98 + d * 4 + 2, d == 6 ? 1228 : 1237);
            }
        }
        for (size_t d = 30; d < 1600; ++d) {
            put_i16(0xc98 + d * 4, 512);
            put_i16(0xc98 + d * 4 + 2, 512);
        }
        put_i32(0x2598, 0x55aa1234);
        put_i32(camcolor::kFlashCaliNvramSize - 4, 0x76543210);
    };

    fill_stock();
    put_i16(0x018 + 6 * 2, 1234);
    camcolor::nvram_patch_flash_cali(buf, camcolor::kFlashCaliNvramSize, &stats);
    CHECK(stats.aborted && !stats.patched && !stats.already_patched);
    CHECK(get_i16(0x018) == 9999 && get_i16(0xc98) == 514);

    fill_stock();
    uint8_t* stock_snap = static_cast<uint8_t*>(malloc(camcolor::kFlashCaliNvramSize));
    CHECK(stock_snap != nullptr);
    memcpy(stock_snap, buf, camcolor::kFlashCaliNvramSize);

    camcolor::nvram_patch_flash_cali(buf, camcolor::kFlashCaliNvramSize, &stats);
    CHECK(!stats.aborted && stats.patched && !stats.already_patched);
    int16_t prev_y = 0;
    for (size_t d = 0; d < 30; ++d) {
        const int16_t y = get_i16(0x018 + d * 2);
        CHECK(y == (d < 7 ? 5685 : 9999));
        CHECK(y > 0 && y >= prev_y);
        prev_y = y;
        CHECK(get_i16(0xc98 + d * 4) == 1349 && get_i16(0xc98 + d * 4 + 2) == 1235);
    }
    CHECK(get_i16(0x018 + 30 * 2) == 0);
    CHECK(get_i16(0xc98 + 30 * 4) == 512 && get_i16(0xc98 + 30 * 4 + 2) == 512);
    CHECK(memcmp(buf + 0x2598, stock_snap + 0x2598, camcolor::kFlashCaliNvramSize - 0x2598) == 0);

    uint8_t* patched_snap = static_cast<uint8_t*>(malloc(camcolor::kFlashCaliNvramSize));
    CHECK(patched_snap != nullptr);
    memcpy(patched_snap, buf, camcolor::kFlashCaliNvramSize);
    camcolor::nvram_patch_flash_cali(buf, camcolor::kFlashCaliNvramSize, &stats);
    CHECK(!stats.aborted && !stats.patched && stats.already_patched);
    CHECK(memcmp(buf, patched_snap, camcolor::kFlashCaliNvramSize) == 0);

    free(patched_snap);
    free(stock_snap);
    free(buf);
}

}

int main() {
    test_defaults();
    test_parse();
    test_ccm_roundtrip();
    test_ccm_gain();
    test_hsbc_against_vendor();
    test_ggm();
    test_cct_and_iso_desat();
    test_shipped_config();
    test_caminfo_awb_lock_fix();
    test_caminfo_tracker_evicts_oldest_instance();
    test_caminfo_pp_sequence_resets_on_return_to_fast();
    test_nvram_patch_isp();
    test_nvram_patch_3a();
    test_nvram_patch_ae_pline();
    test_nvram_patch_lens();
    test_nvram_patch_strobe();
    test_nvram_patch_flash_cali();
    if (g_failures != 0) {
        fprintf(stderr, "%d failure(s)\n", g_failures);
        return 1;
    }
    printf("camcolor_test: all checks passed\n");
    return 0;
}
