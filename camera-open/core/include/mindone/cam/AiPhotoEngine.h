/*
 * SPDX-FileCopyrightText: 2026 The LineageOS Project
 * SPDX-License-Identifier: Apache-2.0
 */

#pragma once

#include "IspPipeline.h"
#include "SensorProfile.h"
#include "Types.h"

#include <array>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace mindone::cam {

struct AiPhotoConfig {
    std::string model_dir = "/vendor/etc/camera/mindone/models";
    std::string cache_dir = "/data/vendor/camera/mindone";
    bool enable_pmrid = true;
    bool enable_ia3dlut = true;
    bool enable_c5_awb = true;
    bool enable_sci_night = true;
    bool enable_selfie_mask = true;
    bool pmrid_use_opencl = false;
    uint32_t cpu_threads = 4U;
    float pmrid_min_gain = 24.0f;
    float pmrid_min_gain_50mp = 4.0f;
    float pmrid_strength = 0.70f;
    float ia3dlut_blend = 0.65f;
    float c5_awb_blend = 0.40f;
    float sci_max_strength = 0.65f;
    float sci_min_illum = 0.30f;

    static Status loadJsonOverride(const std::string& path, AiPhotoConfig* cfg);
};

struct AiPhotoStats {
    bool mnn_compiled = false;
    bool mnn_bridge_loaded = false;
    bool pmrid_loaded = false;
    bool pmrid_using_opencl = false;
    bool ia3dlut_loaded = false;
    bool c5_awb_loaded = false;
    bool sci_loaded = false;
    bool selfie_loaded = false;
    double last_pmrid_ms = 0.0;
    double last_ia3dlut_ms = 0.0;
    double last_c5_ms = 0.0;
    double last_sci_ms = 0.0;
    double last_selfie_ms = 0.0;
};

class AiPhotoEngine {
  public:
    AiPhotoEngine();
    ~AiPhotoEngine();
    AiPhotoEngine(const AiPhotoEngine&) = delete;
    AiPhotoEngine& operator=(const AiPhotoEngine&) = delete;

    Status initialize(const AiPhotoConfig& cfg);
    void shutdown();

    AiPhotoConfig config() const;
    AiPhotoStats stats() const;
    bool shouldRunPmrid(uint32_t width, uint32_t height, float analog_gain,
                        bool night_mode) const;

    Status denoiseBayerPmrid(RawImage* raw, const SensorProfile& profile, float effective_iso,
                             float strength = -1.0f);
    Status predictAdaptiveLut(const RgbImageU8& srgb_preview, const Lut3D* base_lut,
                              float blend, Lut3D* out_lut);
    Status estimateNeuralAwb(const RawImage& raw, const SensorProfile& profile,
                             std::array<float, 3>* out_wb, float* out_cct);
    Status enhanceLowLightSci(RgbImageU8* srgb, float strength = -1.0f);
    Status segmentSelfieMask(const RgbImageU8& srgb_preview, std::vector<float>* out_mask_256);

    static void buildC5LogUvHistogram(const RawImage& raw, std::vector<float>* out_hist_2ch_64x64);
    static void blendBasisLuts(const float* basis_luts, uint32_t num_luts, uint32_t dim,
                               const float* weights, const Lut3D* base_lut, float blend,
                               Lut3D* out_lut);
    static void computeAnalyticalIllumination256(const RgbImageU8& srgb,
                                                 std::vector<float>* out_illum_256_rgb);
    static void applyIlluminationMapSrgb(RgbImageU8* srgb, const float* illum_rgb, uint32_t mw,
                                         uint32_t mh, float strength, float min_illum);
    static void downsampleRgbBilinear(const RgbImageU8& src, uint32_t dst_w, uint32_t dst_h,
                                      std::vector<float>* out_nchw_rgb);
    static void buildFastThumbnail256FromRaw(const RawImage& raw, const SensorProfile& profile,
                                             const LinearIspConfig& cfg, RgbImageU8* out_256);

    static void anchorAndBlendPredictedLut(const float* basis_luts, uint32_t num_luts, uint32_t dim,
                                           const float* weights, const Lut3D* base_lut, float blend,
                                           Lut3D* out_lut);
    static std::array<float, 3> clampWbToPlanckianCorridor(const SensorProfile& profile,
                                                           const std::array<float, 3>& wb,
                                                           float max_log_dist = 0.14f);

  private:
    struct Impl;
    AiPhotoConfig cfg_;
    std::unique_ptr<Impl> impl_;
};

}
