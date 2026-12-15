/*
 * SPDX-FileCopyrightText: 2026 The LineageOS Project
 * SPDX-License-Identifier: Apache-2.0
 */

#pragma once

#include "mindone/cam/BurstAlignMerge.h"
#include "mindone/cam/IspPipeline.h"
#include "mindone/cam/WronskiMfsr.h"

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace mindone::cam::gpu {

struct SpirvShaderAsset {
    std::string name;
    std::string path;
    uint32_t spirv_version = 0;
    size_t byte_size = 0;
    std::vector<uint32_t> words;

    bool valid() const {
        return words.size() >= 5U && words[0] == 0x07230203U;
    }
};

struct VulkanDeviceInfo {
    bool loader_found = false;
    bool device_ready = false;
    bool using_cpu_fallback = true;
    std::string loader_path;
    std::string device_name;
    uint32_t api_version = 0;
    uint32_t compute_queue_family = 0;
    uint32_t loaded_shader_count = 0;
};

struct VulkanIspConfig {
    std::vector<std::string> shader_search_dirs = {
        "/data/vendor/camera/mindone/shaders",
        "/vendor/etc/camera/mindone/shaders",
    };
    bool force_cpu_fallback = false;
    bool require_all_shaders = false;
};

struct VulkanStageTimings {
    double total_ms = 0.0;
    bool used_gpu_device = false;
    uint32_t verified_shaders = 0;
};

class VulkanIspPipeline : public IIspPipeline {
  public:
    explicit VulkanIspPipeline(VulkanIspConfig cfg = {});
    ~VulkanIspPipeline() override;

    Status initialize();
    Status reloadShaders();
    void shutdown();

    Status process(const RawImage& raw, const SensorProfile& profile, const LinearIspConfig& cfg,
                   RgbImageF32* out_linear, RgbImageU8* out_srgb) override;

    Status processHdrPlusBurst(const std::vector<RawImage>& burst, const SensorProfile& profile,
                               const BurstAlignConfig& burst_cfg, const LinearIspConfig& isp_cfg,
                               RgbImageF32* out_linear, RgbImageU8* out_srgb,
                               BurstMergeResult* out_merge = nullptr);

    Status processMfsrBurst(const std::vector<RawImage>& burst, const SensorProfile& profile,
                            const WronskiMfsrConfig& mfsr_cfg, const LinearIspConfig& isp_cfg,
                            RgbImageF32* out_linear, RgbImageU8* out_srgb,
                            WronskiMfsrResult* out_mfsr = nullptr);

    const VulkanDeviceInfo& deviceInfo() const { return info_; }
    const VulkanStageTimings& lastTimings() const { return last_timings_; }
    const std::vector<SpirvShaderAsset>& loadedShaders() const { return shaders_; }

    static Status loadSpirvFile(const std::string& name, const std::string& path,
                                SpirvShaderAsset* out_asset);

  private:
    struct RuntimeHandles;

    Status probeVulkanDevice();
    Status loadAllShaderAssets();

    VulkanIspConfig cfg_;
    VulkanDeviceInfo info_;
    VulkanStageTimings last_timings_;
    std::vector<SpirvShaderAsset> shaders_;
    LinearIspPipeline cpu_fallback_;
    std::unique_ptr<RuntimeHandles> rt_;
    bool initialized_ = false;
};

}
