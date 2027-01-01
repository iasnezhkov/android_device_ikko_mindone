/*
 * SPDX-FileCopyrightText: 2026 The LineageOS Project
 * SPDX-License-Identifier: Apache-2.0
 */

#pragma once

#include "mindone/cam/BurstAlignMerge.h"
#include "mindone/cam/IspPipeline.h"
#include "mindone/cam/PortraitBokeh.h"
#include "mindone/cam/ThreeAEngine.h"
#include "mindone/cam/VideoEisPipeline.h"
#include "mindone/cam/WronskiMfsr.h"
#include "mindone/cam/YuvEncoder.h"

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

struct AHardwareBuffer;

namespace mindone::cam::gpu {

using YuvImageNv12 = Nv12Image;
using DirectYuvWriteFn = std::function<bool(const uint8_t* src_y, const uint8_t* src_uv,
                                            uint32_t src_pitch, uint32_t width, uint32_t height)>;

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
    uint32_t max_storage_buffer_range = 0;
    bool ahb_import_supported = false;
    bool dmabuf_import_supported = false;
};

struct VulkanIspConfig {
    std::vector<std::string> shader_search_dirs = {
        "/vendor/etc/camera/mindone/shaders",
        "/data/vendor/camera/mindone/shaders",
    };
    bool force_cpu_fallback = false;
    bool require_all_shaders = false;
};

struct VulkanPassTimings {
    double hdr_merge_ms = 0.0;
    double black_lsc_ms = 0.0;
    double demosaic_ms = 0.0;
    double ltm_prep_ms = 0.0;
    double ccm_tonemap_ms = 0.0;
    double rl_deconv_ms = 0.0;
    double readback_ms = 0.0;
    double total_ms = 0.0;
    uint32_t strips_dispatched = 0;
    bool used_gpu_device = false;
    uint32_t verified_shaders = 0;
};

using VulkanStageTimings = VulkanPassTimings;

struct DirectNv12DmabufTarget {
    uint64_t key = 0ULL;
    int dmabuf_fd = -1;
    uint64_t buf_size = 0ULL;
    uint32_t y_offset = 0U;
    uint32_t y_stride = 0U;
    uint32_t uv_offset = 0U;
    uint32_t uv_stride = 0U;
    bool valid() const {
        return key != 0ULL && dmabuf_fd >= 0 && buf_size > 0ULL && y_stride > 0U &&
               y_stride == uv_stride && (y_stride & 3U) == 0U && (y_offset & 3U) == 0U &&
               (uv_offset & 3U) == 0U;
    }
};

struct DualVideoOutputSpec {
    uint32_t out_w = 0;
    uint32_t out_h = 0;
    YuvColorStandard standard = YuvColorStandard::Bt601;
    YuvRange range = YuvRange::Full;
    float src_x0 = 0.0f;
    float src_y0 = 0.0f;
    float src_w = 0.0f;
    float src_h = 0.0f;
    Nv12Image* out_nv12 = nullptr;
    DirectYuvWriteFn direct_sink;
    const DirectNv12DmabufTarget* direct_out_dmabuf = nullptr;
    bool* out_zero_copy_dmabuf = nullptr;
};

struct PreimportDmabufSpec {
    uint64_t key = 0ULL;
    int dmabuf_fd = -1;
    uint64_t buf_size = 0ULL;
    uint64_t req_bytes = 0ULL;
};

struct VideoGpuTimings {
    double upload_ms = 0.0;
    double gpu_kernel_ms = 0.0;
    double readback_ms = 0.0;
    double total_ms = 0.0;
    bool used_gpu_device = false;
    bool zero_copy_ahb = false;
    bool zero_copy_dmabuf = false;
    bool zero_copy_out_dmabuf = false;
    bool collect_gpu_timestamps = false;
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

    Status processWithAbort(const RawImage& raw, const SensorProfile& profile,
                            const LinearIspConfig& cfg, RgbImageF32* out_linear,
                            RgbImageU8* out_srgb, const std::atomic<bool>* abort_flag);

    Status processVideoFrame(const RawImage& raw, const SensorProfile& profile,
                             const LinearIspConfig& cfg, const RollingShutterMesh& eis_mesh,
                             uint32_t out_w, uint32_t out_h, Nv12Image* out_nv12,
                             VideoGpuTimings* out_timings = nullptr,
                             YuvColorStandard standard = YuvColorStandard::Bt709,
                             YuvRange range = YuvRange::Full, uint64_t raw_frame_token = 0ULL,
                             const DirectYuvWriteFn& direct_sink = nullptr,
                             bool allow_full_res_mhc = true,
                             const DirectNv12DmabufTarget* direct_out_dmabuf = nullptr,
                             const DualVideoOutputSpec* secondary_out = nullptr,
                             StatsGrid* out_gpu_3a_stats = nullptr,
                             bool gpu_3a_need_sharpness = false);

    Status processVideoFrameAhb(AHardwareBuffer* raw_ahb, uint32_t raw_width, uint32_t raw_height,
                                CfaPattern bayer, uint16_t white_level,
                                const SensorProfile& profile, const LinearIspConfig& cfg,
                                const RollingShutterMesh& eis_mesh, uint32_t out_w, uint32_t out_h,
                                Nv12Image* out_nv12, VideoGpuTimings* out_timings = nullptr,
                                YuvColorStandard standard = YuvColorStandard::Bt709,
                                YuvRange range = YuvRange::Full);

    void invalidateImportedBuffer(AHardwareBuffer* raw_ahb);
    void invalidateImportedDmabuf(uint64_t key);
    size_t preimportDmabufs(const std::vector<PreimportDmabufSpec>& specs);
    void clearImportedBuffers();
    void clearImportedDmabufs();
    void releaseVideoBuffers();
    void releaseStillBuffers();
    void reclaimIdleStillBuffers(uint64_t idle_ms = 15000ULL);
    size_t importedBufferCount() const;

    bool applyPortraitBokeh(RgbImageU8* srgb, const std::vector<float>& mask_256,
                            float strength = 1.0f, const PortraitBokehConfig* cfg = nullptr,
                            const std::atomic<bool>* abort_flag = nullptr);

    Status mergeHdrPlusBurstRaw(const std::vector<const RawImage*>& burst,
                                const SensorProfile& profile, const BurstAlignConfig& burst_cfg,
                                BurstMergeResult* out_merge, bool* out_used_gpu = nullptr,
                                const std::atomic<bool>* abort_flag = nullptr);

    Status mergeHdrPlusBurstRaw(const std::vector<RawImage>& burst, const SensorProfile& profile,
                                const BurstAlignConfig& burst_cfg, BurstMergeResult* out_merge,
                                bool* out_used_gpu = nullptr,
                                const std::atomic<bool>* abort_flag = nullptr);

    Status processHdrPlusBurst(const std::vector<const RawImage*>& burst,
                               const SensorProfile& profile, const BurstAlignConfig& burst_cfg,
                               const LinearIspConfig& isp_cfg, RgbImageF32* out_linear,
                               RgbImageU8* out_srgb, BurstMergeResult* out_merge = nullptr,
                               const std::atomic<bool>* abort_flag = nullptr);

    Status processHdrPlusBurst(const std::vector<RawImage>& burst, const SensorProfile& profile,
                               const BurstAlignConfig& burst_cfg, const LinearIspConfig& isp_cfg,
                               RgbImageF32* out_linear, RgbImageU8* out_srgb,
                               BurstMergeResult* out_merge = nullptr,
                               const std::atomic<bool>* abort_flag = nullptr);

    Status processMfsrBurst(const std::vector<RawImage>& burst, const SensorProfile& profile,
                            const WronskiMfsrConfig& mfsr_cfg, const LinearIspConfig& isp_cfg,
                            RgbImageF32* out_linear, RgbImageU8* out_srgb,
                            WronskiMfsrResult* out_mfsr = nullptr);

    VulkanDeviceInfo deviceInfo() const;
    VulkanPassTimings lastTimings() const;
    float lastVideoAeGain() const;
    std::vector<SpirvShaderAsset> loadedShaders() const;

    static Status loadSpirvFile(const std::string& name, const std::string& path,
                                SpirvShaderAsset* out_asset);

  private:
    struct RuntimeHandles;
    struct ImportedAhbSlot;
    struct ImportedDmabufSlot;

    Status probeVulkanDevice();
    Status loadAllShaderAssetsLocked();
    Status initializeLocked();
    bool processGpu(const RawImage& raw, const SensorProfile& profile, const LinearIspConfig& cfg,
                    RgbImageF32* out_linear, RgbImageU8* out_srgb, VulkanPassTimings* out_timings,
                    const std::atomic<bool>* abort_flag = nullptr, bool* out_aborted = nullptr);
    bool processGpuLocked(const RawImage& raw, const SensorProfile& profile,
                          const LinearIspConfig& cfg, RgbImageF32* out_linear,
                          RgbImageU8* out_srgb, VulkanPassTimings* out_timings,
                          bool use_gpu_hdr_out = false,
                          const std::atomic<bool>* abort_flag = nullptr,
                          bool* out_aborted = nullptr);
    bool processVideoFrameGpu(const RawImage& raw, const uint16_t* host_pixels,
                              AHardwareBuffer* raw_ahb, const SensorProfile& profile,
                              const LinearIspConfig& cfg, const RollingShutterMesh& eis_mesh,
                              uint32_t out_w, uint32_t out_h, YuvColorStandard standard,
                              YuvRange range, Nv12Image* out_nv12, VideoGpuTimings* out_timings,
                              Status* out_error = nullptr, uint64_t raw_frame_token = 0ULL,
                              const DirectYuvWriteFn& direct_sink = nullptr,
                              bool allow_full_res_mhc = true,
                              const DirectNv12DmabufTarget* direct_out_dmabuf = nullptr,
                              const DualVideoOutputSpec* secondary_out = nullptr,
                              StatsGrid* out_gpu_3a_stats = nullptr,
                              bool gpu_3a_need_sharpness = false);
    Status processVideoFrameCpu(const RawImage& raw, const SensorProfile& profile,
                                const LinearIspConfig& cfg, const RollingShutterMesh& eis_mesh,
                                uint32_t out_w, uint32_t out_h, YuvColorStandard standard,
                                YuvRange range, Nv12Image* out_nv12,
                                bool allow_full_res_mhc = true);
    bool mergeHdrPlusBurstGpu(const std::vector<const RawImage*>& burst,
                              const SensorProfile& profile, const BurstAlignConfig& cfg,
                              BurstMergeResult* out_result, double* out_merge_ms,
                              const std::atomic<bool>* abort_flag = nullptr,
                              bool* out_aborted = nullptr);
    bool mergeHdrPlusBurstGpuLocked(const std::vector<const RawImage*>& burst,
                                    const SensorProfile& profile, const BurstAlignConfig& cfg,
                                    BurstMergeResult* out_result, double* out_merge_ms,
                                    bool readback_raw = true,
                                    const std::atomic<bool>* abort_flag = nullptr,
                                    bool* out_aborted = nullptr);
    bool applyPortraitBokehGpu(RgbImageU8* srgb, const std::vector<float>& mask_256,
                               float strength, const PortraitBokehConfig& eff,
                               const std::atomic<bool>* abort_flag, bool* out_aborted);

    VulkanIspConfig cfg_;
    VulkanDeviceInfo info_;
    VulkanPassTimings last_timings_;
    std::vector<SpirvShaderAsset> shaders_;
    LinearIspPipeline cpu_fallback_;
    std::unique_ptr<RuntimeHandles> rt_;
    mutable std::mutex state_mu_;
    mutable std::mutex timings_mu_;
    std::atomic<bool> initialized_{false};
    std::atomic<uint32_t> loaded_shader_count_{0};
    std::atomic<float> video_ae_gain_{0.0f};
    std::atomic<bool> hdr_buffers_warm_{false};
    std::atomic<uint64_t> hdr_last_used_ns_{0ULL};
    std::atomic<bool> bokeh_buffers_warm_{false};
    std::atomic<uint64_t> bokeh_last_used_ns_{0ULL};
};

}
