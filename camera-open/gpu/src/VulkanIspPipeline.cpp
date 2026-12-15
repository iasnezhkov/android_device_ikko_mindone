/*
 * SPDX-FileCopyrightText: 2026 The LineageOS Project
 * SPDX-License-Identifier: Apache-2.0
 */

#include "mindone/cam/gpu/VulkanIspPipeline.h"

#include <array>
#include <chrono>
#include <cstring>
#include <dlfcn.h>
#include <filesystem>
#include <fstream>

namespace mindone::cam::gpu {

namespace {

namespace fs = std::filesystem;

constexpr uint32_t kSpirvMagic = 0x07230203U;
constexpr uint32_t kVkStructureTypeApplicationInfo = 0U;
constexpr uint32_t kVkStructureTypeInstanceCreateInfo = 1U;
constexpr uint32_t kVkStructureTypeDeviceQueueCreateInfo = 2U;
constexpr uint32_t kVkStructureTypeDeviceCreateInfo = 3U;
constexpr uint32_t kVkStructureTypeShaderModuleCreateInfo = 16U;
constexpr uint32_t kVkQueueComputeBit = 0x00000002U;
constexpr uint32_t kVkApiVersion13 = (1U << 22U) | (3U << 12U);

struct VkApplicationInfoRaw {
    uint32_t sType;
    const void* pNext;
    const char* pApplicationName;
    uint32_t applicationVersion;
    const char* pEngineName;
    uint32_t engineVersion;
    uint32_t apiVersion;
};

struct VkInstanceCreateInfoRaw {
    uint32_t sType;
    const void* pNext;
    uint32_t flags;
    const VkApplicationInfoRaw* pApplicationInfo;
    uint32_t enabledLayerCount;
    const char* const* ppEnabledLayerNames;
    uint32_t enabledExtensionCount;
    const char* const* ppEnabledExtensionNames;
};

struct VkDeviceQueueCreateInfoRaw {
    uint32_t sType;
    const void* pNext;
    uint32_t flags;
    uint32_t queueFamilyIndex;
    uint32_t queueCount;
    const float* pQueuePriorities;
};

struct VkDeviceCreateInfoRaw {
    uint32_t sType;
    const void* pNext;
    uint32_t flags;
    uint32_t queueCreateInfoCount;
    const VkDeviceQueueCreateInfoRaw* pQueueCreateInfos;
    uint32_t enabledLayerCount;
    const char* const* ppEnabledLayerNames;
    uint32_t enabledExtensionCount;
    const char* const* ppEnabledExtensionNames;
    const void* pEnabledFeatures;
};

struct VkShaderModuleCreateInfoRaw {
    uint32_t sType;
    const void* pNext;
    uint32_t flags;
    size_t codeSize;
    const uint32_t* pCode;
};

struct VkExtent3DRaw {
    uint32_t width;
    uint32_t height;
    uint32_t depth;
};

struct VkQueueFamilyPropertiesRaw {
    uint32_t queueFlags;
    uint32_t queueCount;
    uint32_t timestampValidBits;
    VkExtent3DRaw minImageTransferGranularity;
};

struct VkPhysicalDevicePropertiesHead {
    uint32_t apiVersion;
    uint32_t driverVersion;
    uint32_t vendorID;
    uint32_t deviceID;
    uint32_t deviceType;
    char deviceName[256];
    uint8_t rest[768];
};

using VkInstanceHandle = void*;
using VkPhysicalDeviceHandle = void*;
using VkDeviceHandle = void*;
using VkShaderModuleHandle = uint64_t;
using PfnVoid = void (*)();
using PfnGetInstanceProcAddr = PfnVoid (*)(VkInstanceHandle, const char*);
using PfnCreateInstance = int32_t (*)(const VkInstanceCreateInfoRaw*, const void*, VkInstanceHandle*);
using PfnDestroyInstance = void (*)(VkInstanceHandle, const void*);
using PfnEnumeratePhysicalDevices = int32_t (*)(VkInstanceHandle, uint32_t*, VkPhysicalDeviceHandle*);
using PfnGetPhysicalDeviceProperties = void (*)(VkPhysicalDeviceHandle, VkPhysicalDevicePropertiesHead*);
using PfnGetQueueFamilies = void (*)(VkPhysicalDeviceHandle, uint32_t*, VkQueueFamilyPropertiesRaw*);
using PfnCreateDevice = int32_t (*)(VkPhysicalDeviceHandle, const VkDeviceCreateInfoRaw*, const void*, VkDeviceHandle*);
using PfnDestroyDevice = void (*)(VkDeviceHandle, const void*);
using PfnCreateShaderModule = int32_t (*)(VkDeviceHandle, const VkShaderModuleCreateInfoRaw*, const void*, VkShaderModuleHandle*);
using PfnDestroyShaderModule = void (*)(VkDeviceHandle, VkShaderModuleHandle, const void*);

static const std::array<const char*, 6> kShaderNames = {
    "black_lsc",
    "demosaic_ahd",
    "ccm_tonemap",
    "rl_deconv",
    "hdr_align_merge",
    "video_isp_eis",
};

}

struct VulkanIspPipeline::RuntimeHandles {
    void* lib = nullptr;
    VkInstanceHandle instance = nullptr;
    VkPhysicalDeviceHandle phys = nullptr;
    VkDeviceHandle device = nullptr;
    PfnDestroyInstance destroy_instance = nullptr;
    PfnDestroyDevice destroy_device = nullptr;
    PfnCreateShaderModule create_shader = nullptr;
    PfnDestroyShaderModule destroy_shader = nullptr;
    std::vector<VkShaderModuleHandle> shader_modules;

    void releaseShaders() {
        if (device && destroy_shader) {
            for (VkShaderModuleHandle mod : shader_modules) {
                if (mod != 0) {
                    destroy_shader(device, mod, nullptr);
                }
            }
        }
        shader_modules.clear();
    }

    void releaseAll() {
        releaseShaders();
        if (device && destroy_device) {
            destroy_device(device, nullptr);
            device = nullptr;
        }
        if (instance && destroy_instance) {
            destroy_instance(instance, nullptr);
            instance = nullptr;
        }
        if (lib) {
            ::dlclose(lib);
            lib = nullptr;
        }
        phys = nullptr;
    }

    ~RuntimeHandles() { releaseAll(); }
};

VulkanIspPipeline::VulkanIspPipeline(VulkanIspConfig cfg)
    : cfg_(std::move(cfg)), rt_(std::make_unique<RuntimeHandles>()) {}

VulkanIspPipeline::~VulkanIspPipeline() {
    shutdown();
}

Status VulkanIspPipeline::loadSpirvFile(const std::string& name, const std::string& path,
                                        SpirvShaderAsset* out_asset) {
    if (!out_asset) {
        return Status::Error(ErrorCode::InvalidArgument, "out_asset is null");
    }
    std::ifstream f(path, std::ios::binary | std::ios::ate);
    if (!f.is_open()) {
        return Status::Error(ErrorCode::NotFound, "missing SPIR-V shader: " + path);
    }
    std::streamoff len = f.tellg();
    if (len < 20 || (len % 4) != 0 || len > 16 * 1024 * 1024) {
        return Status::Error(ErrorCode::UnsupportedFormat, "invalid SPIR-V file size: " + path);
    }
    f.seekg(0, std::ios::beg);
    SpirvShaderAsset asset;
    asset.name = name;
    asset.path = path;
    asset.byte_size = static_cast<size_t>(len);
    asset.words.resize(asset.byte_size / 4U);
    f.read(reinterpret_cast<char*>(asset.words.data()), len);
    if (!f.good() || asset.words[0] != kSpirvMagic) {
        return Status::Error(ErrorCode::UnsupportedFormat, "invalid SPIR-V magic in: " + path);
    }
    asset.spirv_version = asset.words[1];
    *out_asset = std::move(asset);
    return Status::Ok();
}

Status VulkanIspPipeline::probeVulkanDevice() {
    rt_->releaseAll();
    info_ = {};
    info_.using_cpu_fallback = true;
    if (cfg_.force_cpu_fallback) {
        return Status::Ok();
    }

    static const std::array<const char*, 5> kCandidates = {
        "libvulkan.so.1",
        "libvulkan.so",
        "libvulkan.1.dylib",
        "/usr/local/lib/libvulkan.1.dylib",
        "/opt/homebrew/lib/libvulkan.1.dylib",
    };

    for (const char* cand : kCandidates) {
        void* handle = ::dlopen(cand, RTLD_NOW | RTLD_LOCAL);
        if (handle) {
            rt_->lib = handle;
            info_.loader_found = true;
            info_.loader_path = cand;
            break;
        }
    }
    if (!rt_->lib) {
        return Status::Ok();
    }

    auto get_proc = reinterpret_cast<PfnGetInstanceProcAddr>(
        ::dlsym(rt_->lib, "vkGetInstanceProcAddr"));
    if (!get_proc) {
        rt_->releaseAll();
        return Status::Ok();
    }
    auto create_instance = reinterpret_cast<PfnCreateInstance>(get_proc(nullptr, "vkCreateInstance"));
    if (!create_instance) {
        rt_->releaseAll();
        return Status::Ok();
    }

    VkApplicationInfoRaw app{};
    app.sType = kVkStructureTypeApplicationInfo;
    app.pApplicationName = "mindone_open_camera";
    app.applicationVersion = 1U;
    app.pEngineName = "mindone_isp";
    app.engineVersion = 1U;
    app.apiVersion = kVkApiVersion13;

    VkInstanceCreateInfoRaw ici{};
    ici.sType = kVkStructureTypeInstanceCreateInfo;
    ici.pApplicationInfo = &app;

    if (create_instance(&ici, nullptr, &rt_->instance) != 0 || !rt_->instance) {
        rt_->releaseAll();
        return Status::Ok();
    }

    rt_->destroy_instance =
        reinterpret_cast<PfnDestroyInstance>(get_proc(rt_->instance, "vkDestroyInstance"));
    auto enum_devs = reinterpret_cast<PfnEnumeratePhysicalDevices>(
        get_proc(rt_->instance, "vkEnumeratePhysicalDevices"));
    auto get_props = reinterpret_cast<PfnGetPhysicalDeviceProperties>(
        get_proc(rt_->instance, "vkGetPhysicalDeviceProperties"));
    auto get_qfams = reinterpret_cast<PfnGetQueueFamilies>(
        get_proc(rt_->instance, "vkGetPhysicalDeviceQueueFamilyProperties"));
    auto create_dev =
        reinterpret_cast<PfnCreateDevice>(get_proc(rt_->instance, "vkCreateDevice"));
    rt_->destroy_device =
        reinterpret_cast<PfnDestroyDevice>(get_proc(rt_->instance, "vkDestroyDevice"));
    rt_->create_shader =
        reinterpret_cast<PfnCreateShaderModule>(get_proc(rt_->instance, "vkCreateShaderModule"));
    rt_->destroy_shader =
        reinterpret_cast<PfnDestroyShaderModule>(get_proc(rt_->instance, "vkDestroyShaderModule"));

    if (!rt_->destroy_instance || !rt_->destroy_device || !enum_devs || !get_props || !get_qfams ||
        !create_dev) {
        rt_->releaseAll();
        return Status::Ok();
    }

    uint32_t dev_count = 0;
    if (enum_devs(rt_->instance, &dev_count, nullptr) != 0 || dev_count == 0) {
        rt_->releaseAll();
        return Status::Ok();
    }
    std::vector<VkPhysicalDeviceHandle> devs(dev_count);
    if (enum_devs(rt_->instance, &dev_count, devs.data()) != 0) {
        rt_->releaseAll();
        return Status::Ok();
    }

    for (VkPhysicalDeviceHandle cand_dev : devs) {
        uint32_t qcount = 0;
        get_qfams(cand_dev, &qcount, nullptr);
        if (qcount == 0) continue;
        std::vector<VkQueueFamilyPropertiesRaw> qprops(qcount);
        get_qfams(cand_dev, &qcount, qprops.data());
        for (uint32_t qi = 0; qi < qcount; ++qi) {
            if ((qprops[qi].queueFlags & kVkQueueComputeBit) != 0U) {
                float prio = 1.0f;
                VkDeviceQueueCreateInfoRaw qci{};
                qci.sType = kVkStructureTypeDeviceQueueCreateInfo;
                qci.queueFamilyIndex = qi;
                qci.queueCount = 1U;
                qci.pQueuePriorities = &prio;

                VkDeviceCreateInfoRaw dci{};
                dci.sType = kVkStructureTypeDeviceCreateInfo;
                dci.queueCreateInfoCount = 1U;
                dci.pQueueCreateInfos = &qci;

                if (create_dev(cand_dev, &dci, nullptr, &rt_->device) == 0 && rt_->device) {
                    VkPhysicalDevicePropertiesHead props{};
                    get_props(cand_dev, &props);
                    rt_->phys = cand_dev;
                    info_.device_ready = true;
                    info_.using_cpu_fallback = true;
                    info_.device_name = props.deviceName;
                    info_.api_version = props.apiVersion;
                    info_.compute_queue_family = qi;
                    return Status::Ok();
                }
            }
        }
    }

    rt_->releaseAll();
    return Status::Ok();
}

Status VulkanIspPipeline::loadAllShaderAssets() {
    shaders_.clear();
    rt_->releaseShaders();

    for (const char* name : kShaderNames) {
        std::string filename = std::string(name) + ".spv";
        bool found = false;
        for (const auto& dir : cfg_.shader_search_dirs) {
            if (dir.empty()) continue;
            fs::path cand = fs::path(dir) / filename;
            if (!fs::exists(cand)) continue;
            SpirvShaderAsset asset;
            Status st = loadSpirvFile(name, cand.string(), &asset);
            if (st.ok()) {
                if (rt_->device && rt_->create_shader) {
                    VkShaderModuleCreateInfoRaw smci{};
                    smci.sType = kVkStructureTypeShaderModuleCreateInfo;
                    smci.codeSize = asset.words.size() * sizeof(uint32_t);
                    smci.pCode = asset.words.data();
                    VkShaderModuleHandle mod = 0;
                    if (rt_->create_shader(rt_->device, &smci, nullptr, &mod) == 0 && mod != 0) {
                        rt_->shader_modules.push_back(mod);
                    }
                }
                shaders_.push_back(std::move(asset));
                found = true;
                break;
            }
        }
        if (!found && cfg_.require_all_shaders) {
            return Status::Error(ErrorCode::NotFound, "required SPIR-V shader missing: " + filename);
        }
    }
    info_.loaded_shader_count = static_cast<uint32_t>(shaders_.size());
    return Status::Ok();
}

Status VulkanIspPipeline::initialize() {
    if (initialized_) {
        return Status::Ok();
    }
    Status pst = probeVulkanDevice();
    if (!pst.ok()) {
        return pst;
    }
    Status sst = loadAllShaderAssets();
    if (!sst.ok()) {
        rt_->releaseAll();
        info_ = {};
        info_.using_cpu_fallback = true;
        return sst;
    }
    initialized_ = true;
    return Status::Ok();
}

Status VulkanIspPipeline::reloadShaders() {
    if (!initialized_) {
        return initialize();
    }
    return loadAllShaderAssets();
}

void VulkanIspPipeline::shutdown() {
    if (rt_) {
        rt_->releaseAll();
    }
    shaders_.clear();
    info_ = {};
    info_.using_cpu_fallback = true;
    initialized_ = false;
}

Status VulkanIspPipeline::process(const RawImage& raw, const SensorProfile& profile,
                                  const LinearIspConfig& cfg, RgbImageF32* out_linear,
                                  RgbImageU8* out_srgb) {
    if (!initialized_) {
        Status ist = initialize();
        if (!ist.ok()) {
            return ist;
        }
    }
    auto t0 = std::chrono::steady_clock::now();
    Status st = cpu_fallback_.process(raw, profile, cfg, out_linear, out_srgb);
    auto t1 = std::chrono::steady_clock::now();
    last_timings_.total_ms = std::chrono::duration<double, std::milli>(t1 - t0).count();
    last_timings_.used_gpu_device = false;
    last_timings_.verified_shaders = info_.loaded_shader_count;
    return st;
}

Status VulkanIspPipeline::processHdrPlusBurst(const std::vector<RawImage>& burst,
                                              const SensorProfile& profile,
                                              const BurstAlignConfig& burst_cfg,
                                              const LinearIspConfig& isp_cfg,
                                              RgbImageF32* out_linear, RgbImageU8* out_srgb,
                                              BurstMergeResult* out_merge) {
    if (!initialized_) {
        Status ist = initialize();
        if (!ist.ok()) {
            return ist;
        }
    }
    auto t0 = std::chrono::steady_clock::now();
    BurstMergeResult merged;
    Status st = mergeHdrPlusBurst(burst, profile, burst_cfg, &merged);
    if (!st.ok()) {
        return st;
    }
    st = cpu_fallback_.process(merged.merged_raw, profile, isp_cfg, out_linear, out_srgb);
    auto t1 = std::chrono::steady_clock::now();
    last_timings_.total_ms = std::chrono::duration<double, std::milli>(t1 - t0).count();
    last_timings_.used_gpu_device = false;
    last_timings_.verified_shaders = info_.loaded_shader_count;
    if (out_merge && st.ok()) {
        *out_merge = std::move(merged);
    }
    return st;
}

Status VulkanIspPipeline::processMfsrBurst(const std::vector<RawImage>& burst,
                                           const SensorProfile& profile,
                                           const WronskiMfsrConfig& mfsr_cfg,
                                           const LinearIspConfig& isp_cfg,
                                           RgbImageF32* out_linear, RgbImageU8* out_srgb,
                                           WronskiMfsrResult* out_mfsr) {
    if (!initialized_) {
        Status ist = initialize();
        if (!ist.ok()) {
            return ist;
        }
    }
    auto t0 = std::chrono::steady_clock::now();
    Status st = developWronskiMfsrBurst(burst, profile, isp_cfg, mfsr_cfg, out_linear, out_srgb,
                                        out_mfsr);
    auto t1 = std::chrono::steady_clock::now();
    last_timings_.total_ms = std::chrono::duration<double, std::milli>(t1 - t0).count();
    last_timings_.used_gpu_device = false;
    last_timings_.verified_shaders = info_.loaded_shader_count;
    return st;
}

}
