/*
 * SPDX-FileCopyrightText: 2026 The LineageOS Project
 * SPDX-License-Identifier: Apache-2.0
 */

#pragma once

#include <stddef.h>
#include <stdint.h>

namespace camcolor {

constexpr size_t kCcmWords = 6;
constexpr size_t kGgmWords = 192;
constexpr size_t kG2cxWords = 6;
constexpr size_t kColorWords = 117;
constexpr size_t kCurveMax = 33;
constexpr size_t kCctMax = 6;
constexpr size_t kIspNvramSize = 0x4d2a30;
constexpr size_t k3aNvramSize = 0x206d48;
constexpr size_t kAePlineSize = 0x53bf0;
constexpr size_t kLensNvramSize = 0x37000;
constexpr size_t kStrobeNvramSize = 0x1400;
constexpr size_t kFlashCaliNvramSize = 0x9648;
constexpr size_t kMaxCamInfoInstances = 4;

struct CcmParams {
    uint32_t mask;
    bool has_override;
    double override_matrix[9];
    double matrix[9];
    double saturation;
    size_t cct_count;
    double cct_kelvin[kCctMax];
    double cct_matrix[kCctMax][9];
    bool has_iso_desat;
    double iso_desat_start;
    double iso_desat_end;
    double iso_desat_min;
};

struct GgmParams {
    uint32_t mask;
    double contrast;
    double gamma[3];
    size_t curve_points;
    double curve_x[kCurveMax];
    double curve_y[kCurveMax];
    double black;
    double white;
    double gain[3];
};

struct HsbcParams {
    double saturation;
    double hue;
    double brightness;
    double contrast;
    double cb_offset;
    double cr_offset;
};

struct ColorParams {
    double contrast;
    double saturation;
};

struct Config {
    bool log;
    bool nvram_patch;
    int ae_street;
    CcmParams ccm;
    GgmParams ggm;
    GgmParams ggm_preview;
    HsbcParams hsbc;
    ColorParams color;
};

struct NvramPatchStats {
    bool ynr_capture;
    bool cnr_capture;
    bool cnr_scene;
    bool cnr_50mp;
    bool abf_capture;
    bool hfg_capture;
    bool ee_capture;
    bool ee_preview;
    bool ee_50mp;
    bool nr3d;
    bool dng_ccm;
    bool noise_profile;
};

struct AePlinePatchStats {
    int32_t eid[4];
    uint32_t eids_patched;
    uint32_t eids_missing;
    uint32_t eids_dup;
    uint32_t video_conflicts;
    uint32_t shared_scene_refs;
    uint32_t rows_changed[2];
    uint32_t rows_tier[2][3];
    uint32_t mono_violations;
    uint32_t longer_shutter;
    uint32_t bad_rows;
    double max_rel_err;
    bool custom1_pline;
    bool eis_pline;
    uint32_t video_eids_patched;
    uint32_t video_rows_changed[2];
    bool aborted;
};

struct Awb3aPatchStats {
    size_t tables_patched;
    size_t tables_already_patched;
    bool aborted;
};

struct LensAfPatchStats {
    size_t tables_patched;
    size_t tables_already_patched;
    bool aborted;
};

struct StrobePatchStats {
    bool patched;
    bool already_patched;
    bool aborted;
};

struct FlashCaliPatchStats {
    bool patched;
    bool already_patched;
    bool aborted;
};

struct CamInfoSlot {
    const void* self;
    int32_t last_ccm_mode;
};

struct CamInfoTracker {
    size_t count;
    CamInfoSlot slots[kMaxCamInfoInstances];
};

void config_default(Config* config);
bool config_parse(const char* text, size_t length, Config* config, char* error, size_t error_size);

bool ccm_is_identity(const CcmParams& params);
bool ggm_is_identity(const GgmParams& params);
bool hsbc_is_identity(const HsbcParams& params);
bool color_is_identity(const ColorParams& params);

void ccm_decode(const uint32_t* regs, int32_t* coefficients);
void ccm_apply(const CcmParams& params, uint32_t* regs);
void ccm_apply_frame(const CcmParams& params, int32_t cct_kelvin, uint32_t iso, uint32_t* regs);
void ggm_apply(const GgmParams& params, uint32_t* regs);
void g2cx_decode(const uint32_t* regs, int32_t* fields);
void hsbc_apply(const HsbcParams& params, uint32_t* regs);
void color_apply(const ColorParams& params, uint32_t* regs);

bool caminfo_should_clear_awb_lock(CamInfoTracker* tracker, const void* self, int32_t ccm_mode,
                                   int32_t awb_lock);
void nvram_patch_isp(uint8_t* buf, size_t size, NvramPatchStats* stats);
void nvram_patch_3a(uint8_t* buf, size_t size, Awb3aPatchStats* stats);
void nvram_patch_ae_pline(uint8_t* buf, size_t size, int street, AePlinePatchStats* stats);
void nvram_patch_lens(uint8_t* buf, size_t size, LensAfPatchStats* stats);
void nvram_patch_strobe(uint8_t* buf, size_t size, StrobePatchStats* stats);
void nvram_patch_flash_cali(uint8_t* buf, size_t size, FlashCaliPatchStats* stats);

}
