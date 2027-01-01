/*
 * SPDX-FileCopyrightText: 2026 The LineageOS Project
 * SPDX-License-Identifier: Apache-2.0
 */

#include "mindone/cam/gpu/VulkanIspPipeline.h"
#include "mindone/cam/RawUnpacker.h"
#include "mindone/cam/TileWorkerPool.h"

#if defined(__aarch64__)
#include <arm_neon.h>
#endif

#include <algorithm>
#include <array>
#include <cerrno>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdlib>
#include <cstring>
#include <dlfcn.h>
#include <fcntl.h>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <sys/stat.h>
#include <unistd.h>
#include <vector>

#if defined(__ANDROID__)
#include <sys/system_properties.h>
#endif

namespace mindone::cam::gpu {

namespace {

namespace fs = std::filesystem;

constexpr uint32_t kSpirvMagic = 0x07230203U;
constexpr size_t kMaxSpirvFileBytes = 4U * 1024U * 1024U;
constexpr size_t kMaxPipelineCacheBytes = 16U * 1024U * 1024U;
constexpr int32_t kVkSuccess = 0;
constexpr int32_t kVkTimeout = 2;
constexpr int32_t kVkErrorDeviceLost = -4;
constexpr uint32_t kVkApiVersion11 = (1U << 22U) | (1U << 12U);
constexpr uint32_t kVkApiVersion13 = (1U << 22U) | (3U << 12U);
constexpr uint64_t kVkWholeSize = ~0ULL;
constexpr uint64_t kVkFenceTimeoutNs = 10000000000ULL;

bool allowWritableShaderOverride() {
#if defined(__ANDROID__)
    char val[PROP_VALUE_MAX] = {};
    if (__system_property_get("ro.debuggable", val) > 0 && val[0] == '1') {
        return true;
    }
    char btype[PROP_VALUE_MAX] = {};
    if (__system_property_get("ro.build.type", btype) > 0 &&
        (std::strcmp(btype, "userdebug") == 0 || std::strcmp(btype, "eng") == 0)) {
        return true;
    }
    return false;
#else
    return true;
#endif
}

bool isWritableDataDir(const std::string& dir) {
    return dir.rfind("/data/", 0) == 0 || dir == "/data";
}

constexpr uint32_t kVkStructureTypeApplicationInfo = 0U;
constexpr uint32_t kVkStructureTypeInstanceCreateInfo = 1U;
constexpr uint32_t kVkStructureTypeDeviceQueueCreateInfo = 2U;
constexpr uint32_t kVkStructureTypeDeviceCreateInfo = 3U;
constexpr uint32_t kVkStructureTypeSubmitInfo = 4U;
constexpr uint32_t kVkStructureTypeMemoryAllocateInfo = 5U;
constexpr uint32_t kVkStructureTypeMappedMemoryRange = 6U;
constexpr uint32_t kVkStructureTypeFenceCreateInfo = 8U;
constexpr uint32_t kVkStructureTypeQueryPoolCreateInfo = 11U;
constexpr uint32_t kVkStructureTypeBufferCreateInfo = 12U;
constexpr uint32_t kVkStructureTypeShaderModuleCreateInfo = 16U;
constexpr uint32_t kVkStructureTypePipelineCacheCreateInfo = 17U;
constexpr uint32_t kVkStructureTypePipelineShaderStageCreateInfo = 18U;
constexpr uint32_t kVkStructureTypeComputePipelineCreateInfo = 29U;
constexpr uint32_t kVkStructureTypePipelineLayoutCreateInfo = 30U;
constexpr uint32_t kVkStructureTypeDescriptorSetLayoutCreateInfo = 32U;
constexpr uint32_t kVkStructureTypeDescriptorPoolCreateInfo = 33U;
constexpr uint32_t kVkStructureTypeDescriptorSetAllocateInfo = 34U;
constexpr uint32_t kVkStructureTypeWriteDescriptorSet = 35U;
constexpr uint32_t kVkStructureTypeCommandPoolCreateInfo = 39U;
constexpr uint32_t kVkStructureTypeCommandBufferAllocateInfo = 40U;
constexpr uint32_t kVkStructureTypeCommandBufferBeginInfo = 42U;
constexpr uint32_t kVkStructureTypeMemoryBarrier = 46U;
constexpr uint32_t kVkStructureTypeExternalMemoryBufferCreateInfo = 1000072000U;
constexpr uint32_t kVkStructureTypeAndroidHardwareBufferPropertiesAndroid = 1000129001U;
constexpr uint32_t kVkStructureTypeImportAndroidHardwareBufferInfoAndroid = 1000129003U;
constexpr uint32_t kVkStructureTypeMemoryDedicatedAllocateInfo = 1000127001U;
constexpr uint32_t kVkStructureTypePhysicalDeviceExternalBufferInfo = 1000071002U;
constexpr uint32_t kVkStructureTypeExternalBufferProperties = 1000071003U;
constexpr uint32_t kVkStructureTypeImportMemoryFdInfoKhr = 1000074000U;
constexpr uint32_t kVkStructureTypeMemoryFdPropertiesKhr = 1000074001U;
constexpr uint32_t kVkStructureTypeDeviceQueueGlobalPriorityCreateInfoKhr = 1000174000U;
constexpr uint32_t kVkQueueGlobalPriorityLowKhr = 128U;
constexpr uint32_t kVkExternalMemoryHandleTypeDmabufBitExt = 0x00000200U;
constexpr uint32_t kVkExternalMemoryHandleTypeAndroidHardwareBufferBit = 0x00000400U;
constexpr uint32_t kVkExternalMemoryFeatureDedicatedOnlyBit = 0x00000001U;
constexpr uint32_t kVkExternalMemoryFeatureImportableBit = 0x00000004U;
constexpr uint32_t kVkMaxExtensionNameSize = 256U;
constexpr uint32_t kAhbFormatBlob = 0x21U;
constexpr uint64_t kAhbUsageGpuDataBuffer = 1ULL << 24U;
constexpr size_t kMaxImportedAhbSlots = 16U;
constexpr size_t kMaxImportedDmabufSlots = 32U;

constexpr const char* kAhbExtensionName = "VK_ANDROID_external_memory_android_hardware_buffer";
constexpr const char* kQueueFamilyForeignExtensionName = "VK_EXT_queue_family_foreign";
constexpr const char* kExtMemFdExtensionName = "VK_KHR_external_memory_fd";
constexpr const char* kExtMemDmabufExtensionName = "VK_EXT_external_memory_dma_buf";
constexpr const char* kGlobalPriorityKhrExtensionName = "VK_KHR_global_priority";
constexpr const char* kGlobalPriorityExtExtensionName = "VK_EXT_global_priority";

constexpr uint32_t kVkQueueComputeBit = 0x00000002U;
constexpr uint32_t kVkBufferUsageUniformBufferBit = 0x00000010U;
constexpr uint32_t kVkBufferUsageStorageBufferBit = 0x00000020U;
constexpr uint32_t kVkSharingModeExclusive = 0U;
constexpr uint32_t kVkMemoryPropertyDeviceLocalBit = 0x00000001U;
constexpr uint32_t kVkMemoryPropertyHostVisibleBit = 0x00000002U;
constexpr uint32_t kVkMemoryPropertyHostCoherentBit = 0x00000004U;
constexpr uint32_t kVkMemoryPropertyHostCachedBit = 0x00000008U;
constexpr uint32_t kVkDescriptorTypeUniformBuffer = 6U;
constexpr uint32_t kVkDescriptorTypeStorageBuffer = 7U;
constexpr uint32_t kVkShaderStageComputeBit = 0x00000020U;
constexpr uint32_t kVkPipelineBindPointCompute = 1U;
constexpr uint32_t kVkCommandPoolCreateResetCommandBufferBit = 0x00000002U;
constexpr uint32_t kVkCommandBufferLevelPrimary = 0U;
constexpr uint32_t kVkCommandBufferUsageOneTimeSubmitBit = 0x00000001U;
constexpr uint32_t kVkPipelineStageTopOfPipeBit = 0x00000001U;
constexpr uint32_t kVkPipelineStageComputeShaderBit = 0x00000800U;
constexpr uint32_t kVkPipelineStageBottomOfPipeBit = 0x00002000U;
constexpr uint32_t kVkPipelineStageHostBit = 0x00004000U;
constexpr uint32_t kVkAccessShaderReadBit = 0x00000020U;
constexpr uint32_t kVkAccessShaderWriteBit = 0x00000040U;
constexpr uint32_t kVkAccessHostReadBit = 0x00002000U;
constexpr uint32_t kVkQueryTypeTimestamp = 2U;
constexpr uint32_t kVkQueryResult64Bit = 0x00000001U;
constexpr uint32_t kVkQueryResultWaitBit = 0x00000002U;

using VkInstanceHandle = void*;
using VkPhysicalDeviceHandle = void*;
using VkDeviceHandle = void*;
using VkQueueHandle = void*;
using VkCommandBufferHandle = void*;
using VkShaderModuleHandle = uint64_t;
using VkBufferHandle = uint64_t;
using VkDeviceMemoryHandle = uint64_t;
using VkDescriptorSetLayoutHandle = uint64_t;
using VkPipelineLayoutHandle = uint64_t;
using VkPipelineCacheHandle = uint64_t;
using VkPipelineHandle = uint64_t;
using VkDescriptorPoolHandle = uint64_t;
using VkDescriptorSetHandle = uint64_t;
using VkCommandPoolHandle = uint64_t;
using VkFenceHandle = uint64_t;
using VkSemaphoreHandle = uint64_t;
using VkQueryPoolHandle = uint64_t;
using VkDeviceSizeRaw = uint64_t;
using VkBool32Raw = uint32_t;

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

struct VkDeviceQueueGlobalPriorityCreateInfoKhrRaw {
    uint32_t sType;
    const void* pNext;
    uint32_t globalPriority;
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

struct VkPipelineCacheCreateInfoRaw {
    uint32_t sType;
    const void* pNext;
    uint32_t flags;
    size_t initialDataSize;
    const void* pInitialData;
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

struct alignas(8) VkPhysicalDevicePropertiesRaw {
    uint32_t apiVersion;
    uint32_t driverVersion;
    uint32_t vendorID;
    uint32_t deviceID;
    uint32_t deviceType;
    char deviceName[256];
    uint8_t tail[748];
};

struct VkMemoryTypeRaw {
    uint32_t propertyFlags;
    uint32_t heapIndex;
};

struct VkMemoryHeapRaw {
    VkDeviceSizeRaw size;
    uint32_t flags;
};

struct VkPhysicalDeviceMemoryPropertiesRaw {
    uint32_t memoryTypeCount;
    VkMemoryTypeRaw memoryTypes[32];
    uint32_t memoryHeapCount;
    VkMemoryHeapRaw memoryHeaps[16];
};

struct VkBufferCreateInfoRaw {
    uint32_t sType;
    const void* pNext;
    uint32_t flags;
    VkDeviceSizeRaw size;
    uint32_t usage;
    uint32_t sharingMode;
    uint32_t queueFamilyIndexCount;
    const uint32_t* pQueueFamilyIndices;
};

struct VkMemoryRequirementsRaw {
    VkDeviceSizeRaw size;
    VkDeviceSizeRaw alignment;
    uint32_t memoryTypeBits;
};

struct VkMemoryAllocateInfoRaw {
    uint32_t sType;
    const void* pNext;
    VkDeviceSizeRaw allocationSize;
    uint32_t memoryTypeIndex;
};

struct VkMappedMemoryRangeRaw {
    uint32_t sType;
    const void* pNext;
    VkDeviceMemoryHandle memory;
    VkDeviceSizeRaw offset;
    VkDeviceSizeRaw size;
};

struct VkDescriptorSetLayoutBindingRaw {
    uint32_t binding;
    uint32_t descriptorType;
    uint32_t descriptorCount;
    uint32_t stageFlags;
    const void* pImmutableSamplers;
};

struct VkDescriptorSetLayoutCreateInfoRaw {
    uint32_t sType;
    const void* pNext;
    uint32_t flags;
    uint32_t bindingCount;
    const VkDescriptorSetLayoutBindingRaw* pBindings;
};

struct VkPushConstantRangeRaw {
    uint32_t stageFlags;
    uint32_t offset;
    uint32_t size;
};

struct VkPipelineLayoutCreateInfoRaw {
    uint32_t sType;
    const void* pNext;
    uint32_t flags;
    uint32_t setLayoutCount;
    const VkDescriptorSetLayoutHandle* pSetLayouts;
    uint32_t pushConstantRangeCount;
    const VkPushConstantRangeRaw* pPushConstantRanges;
};

struct VkSpecializationMapEntryRaw {
    uint32_t constantID;
    uint32_t offset;
    size_t size;
};

struct VkSpecializationInfoRaw {
    uint32_t mapEntryCount;
    const VkSpecializationMapEntryRaw* pMapEntries;
    size_t dataSize;
    const void* pData;
};

struct VkPipelineShaderStageCreateInfoRaw {
    uint32_t sType;
    const void* pNext;
    uint32_t flags;
    uint32_t stage;
    VkShaderModuleHandle module;
    const char* pName;
    const void* pSpecializationInfo;
};

struct VkComputePipelineCreateInfoRaw {
    uint32_t sType;
    const void* pNext;
    uint32_t flags;
    VkPipelineShaderStageCreateInfoRaw stage;
    VkPipelineLayoutHandle layout;
    VkPipelineHandle basePipelineHandle;
    int32_t basePipelineIndex;
};

struct VkDescriptorPoolSizeRaw {
    uint32_t type;
    uint32_t descriptorCount;
};

struct VkDescriptorPoolCreateInfoRaw {
    uint32_t sType;
    const void* pNext;
    uint32_t flags;
    uint32_t maxSets;
    uint32_t poolSizeCount;
    const VkDescriptorPoolSizeRaw* pPoolSizes;
};

struct VkDescriptorSetAllocateInfoRaw {
    uint32_t sType;
    const void* pNext;
    VkDescriptorPoolHandle descriptorPool;
    uint32_t descriptorSetCount;
    const VkDescriptorSetLayoutHandle* pSetLayouts;
};

struct VkDescriptorBufferInfoRaw {
    VkBufferHandle buffer;
    VkDeviceSizeRaw offset;
    VkDeviceSizeRaw range;
};

struct VkWriteDescriptorSetRaw {
    uint32_t sType;
    const void* pNext;
    VkDescriptorSetHandle dstSet;
    uint32_t dstBinding;
    uint32_t dstArrayElement;
    uint32_t descriptorCount;
    uint32_t descriptorType;
    const void* pImageInfo;
    const VkDescriptorBufferInfoRaw* pBufferInfo;
    const void* pTexelBufferView;
};

struct VkCommandPoolCreateInfoRaw {
    uint32_t sType;
    const void* pNext;
    uint32_t flags;
    uint32_t queueFamilyIndex;
};

struct VkCommandBufferAllocateInfoRaw {
    uint32_t sType;
    const void* pNext;
    VkCommandPoolHandle commandPool;
    uint32_t level;
    uint32_t commandBufferCount;
};

struct VkCommandBufferBeginInfoRaw {
    uint32_t sType;
    const void* pNext;
    uint32_t flags;
    const void* pInheritanceInfo;
};

struct VkMemoryBarrierRaw {
    uint32_t sType;
    const void* pNext;
    uint32_t srcAccessMask;
    uint32_t dstAccessMask;
};

struct VkExtensionPropertiesRaw {
    char extensionName[kVkMaxExtensionNameSize];
    uint32_t specVersion;
};

struct VkExternalMemoryBufferCreateInfoRaw {
    uint32_t sType;
    const void* pNext;
    uint32_t handleTypes;
};

struct VkAndroidHardwareBufferPropertiesRaw {
    uint32_t sType;
    void* pNext;
    VkDeviceSizeRaw allocationSize;
    uint32_t memoryTypeBits;
};

struct VkImportAndroidHardwareBufferInfoRaw {
    uint32_t sType;
    const void* pNext;
    AHardwareBuffer* buffer;
};

struct VkImportMemoryFdInfoKhrRaw {
    uint32_t sType;
    const void* pNext;
    uint32_t handleType;
    int32_t fd;
};

struct VkMemoryFdPropertiesKhrRaw {
    uint32_t sType;
    void* pNext;
    uint32_t memoryTypeBits;
};

struct VkMemoryDedicatedAllocateInfoRaw {
    uint32_t sType;
    const void* pNext;
    uint64_t image;
    VkBufferHandle buffer;
};

struct VkPhysicalDeviceExternalBufferInfoRaw {
    uint32_t sType;
    const void* pNext;
    uint32_t flags;
    uint32_t usage;
    uint32_t handleType;
};

struct VkExternalMemoryPropertiesRaw {
    uint32_t externalMemoryFeatures;
    uint32_t exportFromImportedHandleTypes;
    uint32_t compatibleHandleTypes;
};

struct VkExternalBufferPropertiesRaw {
    uint32_t sType;
    void* pNext;
    VkExternalMemoryPropertiesRaw externalMemoryProperties;
};

struct AHardwareBufferDescRaw {
    uint32_t width;
    uint32_t height;
    uint32_t layers;
    uint32_t format;
    uint64_t usage;
    uint32_t stride;
    uint32_t rfu0;
    uint64_t rfu1;
};

struct VkSubmitInfoRaw {
    uint32_t sType;
    const void* pNext;
    uint32_t waitSemaphoreCount;
    const VkSemaphoreHandle* pWaitSemaphores;
    const uint32_t* pWaitDstStageMask;
    uint32_t commandBufferCount;
    const VkCommandBufferHandle* pCommandBuffers;
    uint32_t signalSemaphoreCount;
    const VkSemaphoreHandle* pSignalSemaphores;
};

struct VkFenceCreateInfoRaw {
    uint32_t sType;
    const void* pNext;
    uint32_t flags;
};

struct VkQueryPoolCreateInfoRaw {
    uint32_t sType;
    const void* pNext;
    uint32_t flags;
    uint32_t queryType;
    uint32_t queryCount;
    uint32_t pipelineStatistics;
};

static_assert(sizeof(VkPhysicalDevicePropertiesRaw) >= 824U);
static_assert(sizeof(VkPhysicalDeviceMemoryPropertiesRaw) == 520U);
static_assert(sizeof(VkBufferCreateInfoRaw) == 56U);
static_assert(sizeof(VkMemoryRequirementsRaw) == 24U);
static_assert(sizeof(VkMemoryAllocateInfoRaw) == 32U);
static_assert(sizeof(VkMappedMemoryRangeRaw) == 40U);
static_assert(sizeof(VkDescriptorSetLayoutBindingRaw) == 24U);
static_assert(sizeof(VkDescriptorSetLayoutCreateInfoRaw) == 32U);
static_assert(sizeof(VkPushConstantRangeRaw) == 12U);
static_assert(sizeof(VkPipelineLayoutCreateInfoRaw) == 48U);
static_assert(sizeof(VkPipelineShaderStageCreateInfoRaw) == 48U);
static_assert(sizeof(VkComputePipelineCreateInfoRaw) == 96U);
static_assert(sizeof(VkDescriptorPoolSizeRaw) == 8U);
static_assert(sizeof(VkDescriptorPoolCreateInfoRaw) == 40U);
static_assert(sizeof(VkDescriptorSetAllocateInfoRaw) == 40U);
static_assert(sizeof(VkDescriptorBufferInfoRaw) == 24U);
static_assert(sizeof(VkWriteDescriptorSetRaw) == 64U);
static_assert(sizeof(VkCommandPoolCreateInfoRaw) == 24U);
static_assert(sizeof(VkCommandBufferAllocateInfoRaw) == 32U);
static_assert(sizeof(VkCommandBufferBeginInfoRaw) == 32U);
static_assert(sizeof(VkMemoryBarrierRaw) == 24U);
static_assert(sizeof(VkExtensionPropertiesRaw) == 260U);
static_assert(sizeof(VkExternalMemoryBufferCreateInfoRaw) == 24U);
static_assert(sizeof(VkAndroidHardwareBufferPropertiesRaw) == 32U);
static_assert(offsetof(VkAndroidHardwareBufferPropertiesRaw, allocationSize) == 16U);
static_assert(offsetof(VkAndroidHardwareBufferPropertiesRaw, memoryTypeBits) == 24U);
static_assert(sizeof(VkImportAndroidHardwareBufferInfoRaw) == 24U);
static_assert(sizeof(VkImportMemoryFdInfoKhrRaw) == 24U);
static_assert(offsetof(VkImportMemoryFdInfoKhrRaw, handleType) == 16U);
static_assert(offsetof(VkImportMemoryFdInfoKhrRaw, fd) == 20U);
static_assert(sizeof(VkMemoryFdPropertiesKhrRaw) == 24U);
static_assert(offsetof(VkMemoryFdPropertiesKhrRaw, memoryTypeBits) == 16U);
static_assert(sizeof(VkMemoryDedicatedAllocateInfoRaw) == 32U);
static_assert(offsetof(VkMemoryDedicatedAllocateInfoRaw, image) == 16U);
static_assert(offsetof(VkMemoryDedicatedAllocateInfoRaw, buffer) == 24U);
static_assert(sizeof(VkPhysicalDeviceExternalBufferInfoRaw) == 32U);
static_assert(offsetof(VkPhysicalDeviceExternalBufferInfoRaw, flags) == 16U);
static_assert(offsetof(VkPhysicalDeviceExternalBufferInfoRaw, usage) == 20U);
static_assert(offsetof(VkPhysicalDeviceExternalBufferInfoRaw, handleType) == 24U);
static_assert(sizeof(VkExternalMemoryPropertiesRaw) == 12U);
static_assert(sizeof(VkExternalBufferPropertiesRaw) == 32U);
static_assert(offsetof(VkExternalBufferPropertiesRaw, externalMemoryProperties) == 16U);
static_assert(sizeof(AHardwareBufferDescRaw) == 40U);
static_assert(offsetof(AHardwareBufferDescRaw, format) == 12U);
static_assert(offsetof(AHardwareBufferDescRaw, usage) == 16U);
static_assert(sizeof(VkSubmitInfoRaw) == 72U);
static_assert(sizeof(VkFenceCreateInfoRaw) == 24U);
static_assert(sizeof(VkQueryPoolCreateInfoRaw) == 32U);
static_assert(sizeof(VkPipelineCacheCreateInfoRaw) == 40U);

struct alignas(16) BlackLscPush {
    uint32_t width;
    uint32_t height;
    uint32_t full_w;
    uint32_t full_h;
    uint32_t crop_x;
    uint32_t crop_y;
    uint32_t cfa_pattern;
    uint32_t is_quad_bayer;
    uint32_t lsc_w;
    uint32_t lsc_h;
    uint32_t enable_lsc;
    uint32_t enable_dpc;
    float black_level[4];
    float wb_ev[4];
    float white_sat[4];
    float row_fpn_lo[4];
    float row_fpn_hi[4];
};
static_assert(sizeof(BlackLscPush) == 128U);
static_assert(offsetof(BlackLscPush, black_level) == 48U);
static_assert(offsetof(BlackLscPush, wb_ev) == 64U);
static_assert(offsetof(BlackLscPush, white_sat) == 80U);
static_assert(offsetof(BlackLscPush, row_fpn_lo) == 96U);
static_assert(offsetof(BlackLscPush, row_fpn_hi) == 112U);

struct DemosaicPush {
    uint32_t width;
    uint32_t height;
    uint32_t cfa_pattern;
    uint32_t is_quad_bayer;
    float analog_gain;
    float read_noise_var;
    float shot_noise_slope;
    float quad_snr_low;
    float quad_snr_high;
    float quad_gain_damp_low;
    float quad_gain_damp_high;
};
static_assert(sizeof(DemosaicPush) == 44U);
static_assert(offsetof(DemosaicPush, analog_gain) == 16U);
static_assert(offsetof(DemosaicPush, quad_snr_high) == 32U);
static_assert(offsetof(DemosaicPush, quad_gain_damp_high) == 40U);

struct LtmBlurPush {
    uint32_t full_w;
    uint32_t full_h;
    uint32_t ds_w;
    uint32_t ds_h;
    uint32_t ds;
    uint32_t mode;
    int32_t radius;
};
static_assert(sizeof(LtmBlurPush) == 28U);
static_assert(offsetof(LtmBlurPush, ds) == 16U);
static_assert(offsetof(LtmBlurPush, radius) == 24U);

struct alignas(16) ToneParamsUbo {
    float ccm_row0[4];
    float ccm_row1[4];
    float ccm_row2[4];
    float color_params[4];
    float tone_params[4];
    float contrast_params[4];
    uint32_t dims[4];
    uint32_t blur_dims[4];
};
static_assert(sizeof(ToneParamsUbo) == 128U);
static_assert(offsetof(ToneParamsUbo, ccm_row1) == 16U);
static_assert(offsetof(ToneParamsUbo, color_params) == 48U);
static_assert(offsetof(ToneParamsUbo, tone_params) == 64U);
static_assert(offsetof(ToneParamsUbo, contrast_params) == 80U);
static_assert(offsetof(ToneParamsUbo, dims) == 96U);
static_assert(offsetof(ToneParamsUbo, blur_dims) == 112U);

struct RlDeconvPush {
    uint32_t width;
    uint32_t height;
    uint32_t pass_mode;
    float w0;
    float w1;
    float w2;
    float damping;
    float strength;
    float overshoot_limit;
};
static_assert(sizeof(RlDeconvPush) == 36U);
static_assert(offsetof(RlDeconvPush, w0) == 12U);
static_assert(offsetof(RlDeconvPush, overshoot_limit) == 32U);

struct CcmTonemapPush {
    uint32_t pass_mode;
    uint32_t full_h;
    uint32_t strip_y_off;
    float cnr_strength;
    float ynr_strength;
    float sig_cy;
    float sig_cuv;
    float sig_y;
    float rad_gain;
    float ynr_rad_gain;
};
static_assert(sizeof(CcmTonemapPush) == 40U);

struct alignas(16) Nv12ScaleParamsUbo {
    uint32_t src_dims[4];
    uint32_t dst_dims[4];
    float crop_scale[4];
    float y_conv[4];
    float u_conv[4];
    float v_conv[4];
    float clamps[4];
};
static_assert(sizeof(Nv12ScaleParamsUbo) == 112U);

struct alignas(16) VideoParamsUbo {
    float ccm_row0[4];
    float ccm_row1[4];
    float ccm_row2[4];
    float black_level[4];
    float wb_ev[4];
    float lsc_white[4];
    float tone_extra[4];
    uint32_t dims[4];
    uint32_t crop_full[4];
    uint32_t meta[4];
    uint32_t flags[4];
    float inv_bl_span[4];
    float precomp0[4];
    float precomp1[4];
    float y_coeff_hi[4];
    float u_coeff_lo[4];
    float v_coeff_hi[4];
    float ae_params[4];
    uint32_t ae_grid[4];
    float sec_y_coeff_hi[4];
    float sec_u_coeff_lo[4];
    float sec_v_coeff_hi[4];
    float sec_precomp[4];
};
static_assert(sizeof(VideoParamsUbo) == 368U);
static_assert(offsetof(VideoParamsUbo, black_level) == 48U);
static_assert(offsetof(VideoParamsUbo, wb_ev) == 64U);
static_assert(offsetof(VideoParamsUbo, lsc_white) == 80U);
static_assert(offsetof(VideoParamsUbo, tone_extra) == 96U);
static_assert(offsetof(VideoParamsUbo, dims) == 112U);
static_assert(offsetof(VideoParamsUbo, crop_full) == 128U);
static_assert(offsetof(VideoParamsUbo, meta) == 144U);
static_assert(offsetof(VideoParamsUbo, flags) == 160U);
static_assert(offsetof(VideoParamsUbo, inv_bl_span) == 176U);
static_assert(offsetof(VideoParamsUbo, ae_grid) == 288U);
static_assert(offsetof(VideoParamsUbo, sec_y_coeff_hi) == 304U);
static_assert(offsetof(VideoParamsUbo, sec_precomp) == 352U);

struct HdrMergePush {
    uint32_t width;
    uint32_t height;
    uint32_t grid_w;
    uint32_t grid_h;
    uint32_t stride;
    uint32_t mode;
    uint32_t pass_parity;
    uint32_t level;
    float read_noise_c;
    float shot_noise_c;
    float inv_nframes;
    uint32_t is_ref_frame;
    uint32_t num_alts;
    uint32_t alt_stride;
    uint32_t pyr_stride;
    uint32_t alt_base;
    uint32_t search_rad;
    uint32_t parity_x_base;
    uint32_t parity_x_step;
    uint32_t parity_y_base;
    uint32_t parity_y_step;
    uint32_t level_count;
    uint32_t shift_src_base;
    uint32_t shift_dst_base;
    uint32_t prev_grid_w;
    uint32_t prev_grid_h;
    uint32_t raw_row_u32;
    uint32_t raw_frame_u32;
};
static_assert(sizeof(HdrMergePush) == 112U);
static_assert(offsetof(HdrMergePush, read_noise_c) == 32U);
static_assert(offsetof(HdrMergePush, is_ref_frame) == 44U);
static_assert(offsetof(HdrMergePush, level_count) == 84U);
static_assert(offsetof(HdrMergePush, shift_src_base) == 88U);
static_assert(offsetof(HdrMergePush, raw_row_u32) == 104U);

struct PortraitBokehPush {
    uint32_t w;
    uint32_t h;
    uint32_t bw;
    uint32_t bh;
    uint32_t ds;
    uint32_t radius;
    uint32_t use_dilation;
    uint32_t src_w;
    uint32_t src_h;
    uint32_t dst_w;
    uint32_t dst_h;
    uint32_t src_off;
    uint32_t dst_off;
    uint32_t src_in_b;
    float edge_lo;
    float edge_hi;
};
static_assert(sizeof(PortraitBokehPush) == 64U);
static_assert(offsetof(PortraitBokehPush, edge_lo) == 56U);

struct alignas(16) HdrDctBasisUbo {
    float hann_win[16];
    float bl_arr[4];
    float inv_span[4];
    float span_arr[4];
    float max_dn_pad[4];
    float frame_ev_scale[16];
};
static_assert(sizeof(HdrDctBasisUbo) == 192U);
static_assert(offsetof(HdrDctBasisUbo, bl_arr) == 64U);
static_assert(offsetof(HdrDctBasisUbo, max_dn_pad) == 112U);
static_assert(offsetof(HdrDctBasisUbo, frame_ev_scale) == 128U);

using PfnVoid = void (*)();
using PfnGetInstanceProcAddr = PfnVoid (*)(VkInstanceHandle, const char*);
using PfnGetDeviceProcAddr = PfnVoid (*)(VkDeviceHandle, const char*);
using PfnCreateInstance = int32_t (*)(const VkInstanceCreateInfoRaw*, const void*, VkInstanceHandle*);
using PfnEnumerateInstanceVersion = int32_t (*)(uint32_t*);
using PfnDestroyInstance = void (*)(VkInstanceHandle, const void*);
using PfnEnumeratePhysicalDevices = int32_t (*)(VkInstanceHandle, uint32_t*, VkPhysicalDeviceHandle*);
using PfnGetPhysicalDeviceProperties = void (*)(VkPhysicalDeviceHandle, VkPhysicalDevicePropertiesRaw*);
using PfnGetPhysicalDeviceMemoryProperties =
    void (*)(VkPhysicalDeviceHandle, VkPhysicalDeviceMemoryPropertiesRaw*);
using PfnGetQueueFamilies = void (*)(VkPhysicalDeviceHandle, uint32_t*, VkQueueFamilyPropertiesRaw*);
using PfnCreateDevice =
    int32_t (*)(VkPhysicalDeviceHandle, const VkDeviceCreateInfoRaw*, const void*, VkDeviceHandle*);
using PfnDestroyDevice = void (*)(VkDeviceHandle, const void*);
using PfnDeviceWaitIdle = int32_t (*)(VkDeviceHandle);
using PfnQueueWaitIdle = int32_t (*)(VkQueueHandle);
using PfnGetDeviceQueue = void (*)(VkDeviceHandle, uint32_t, uint32_t, VkQueueHandle*);
using PfnCreateShaderModule =
    int32_t (*)(VkDeviceHandle, const VkShaderModuleCreateInfoRaw*, const void*, VkShaderModuleHandle*);
using PfnDestroyShaderModule = void (*)(VkDeviceHandle, VkShaderModuleHandle, const void*);
using PfnCreateDescriptorSetLayout = int32_t (*)(VkDeviceHandle,
                                                 const VkDescriptorSetLayoutCreateInfoRaw*,
                                                 const void*, VkDescriptorSetLayoutHandle*);
using PfnDestroyDescriptorSetLayout =
    void (*)(VkDeviceHandle, VkDescriptorSetLayoutHandle, const void*);
using PfnCreatePipelineLayout = int32_t (*)(VkDeviceHandle, const VkPipelineLayoutCreateInfoRaw*,
                                            const void*, VkPipelineLayoutHandle*);
using PfnDestroyPipelineLayout = void (*)(VkDeviceHandle, VkPipelineLayoutHandle, const void*);
using PfnCreatePipelineCache = int32_t (*)(VkDeviceHandle, const VkPipelineCacheCreateInfoRaw*,
                                           const void*, VkPipelineCacheHandle*);
using PfnDestroyPipelineCache = void (*)(VkDeviceHandle, VkPipelineCacheHandle, const void*);
using PfnGetPipelineCacheData = int32_t (*)(VkDeviceHandle, VkPipelineCacheHandle, size_t*, void*);
using PfnCreateComputePipelines = int32_t (*)(VkDeviceHandle, VkPipelineCacheHandle, uint32_t,
                                              const VkComputePipelineCreateInfoRaw*, const void*,
                                              VkPipelineHandle*);
using PfnDestroyPipeline = void (*)(VkDeviceHandle, VkPipelineHandle, const void*);
using PfnCreateBuffer =
    int32_t (*)(VkDeviceHandle, const VkBufferCreateInfoRaw*, const void*, VkBufferHandle*);
using PfnDestroyBuffer = void (*)(VkDeviceHandle, VkBufferHandle, const void*);
using PfnGetBufferMemoryRequirements =
    void (*)(VkDeviceHandle, VkBufferHandle, VkMemoryRequirementsRaw*);
using PfnAllocateMemory =
    int32_t (*)(VkDeviceHandle, const VkMemoryAllocateInfoRaw*, const void*, VkDeviceMemoryHandle*);
using PfnFreeMemory = void (*)(VkDeviceHandle, VkDeviceMemoryHandle, const void*);
using PfnBindBufferMemory =
    int32_t (*)(VkDeviceHandle, VkBufferHandle, VkDeviceMemoryHandle, VkDeviceSizeRaw);
using PfnMapMemory = int32_t (*)(VkDeviceHandle, VkDeviceMemoryHandle, VkDeviceSizeRaw,
                                 VkDeviceSizeRaw, uint32_t, void**);
using PfnUnmapMemory = void (*)(VkDeviceHandle, VkDeviceMemoryHandle);
using PfnFlushMappedMemoryRanges =
    int32_t (*)(VkDeviceHandle, uint32_t, const VkMappedMemoryRangeRaw*);
using PfnInvalidateMappedMemoryRanges =
    int32_t (*)(VkDeviceHandle, uint32_t, const VkMappedMemoryRangeRaw*);
using PfnCreateDescriptorPool = int32_t (*)(VkDeviceHandle, const VkDescriptorPoolCreateInfoRaw*,
                                            const void*, VkDescriptorPoolHandle*);
using PfnDestroyDescriptorPool = void (*)(VkDeviceHandle, VkDescriptorPoolHandle, const void*);
using PfnAllocateDescriptorSets =
    int32_t (*)(VkDeviceHandle, const VkDescriptorSetAllocateInfoRaw*, VkDescriptorSetHandle*);
using PfnUpdateDescriptorSets =
    void (*)(VkDeviceHandle, uint32_t, const VkWriteDescriptorSetRaw*, uint32_t, const void*);
using PfnCreateCommandPool = int32_t (*)(VkDeviceHandle, const VkCommandPoolCreateInfoRaw*,
                                         const void*, VkCommandPoolHandle*);
using PfnDestroyCommandPool = void (*)(VkDeviceHandle, VkCommandPoolHandle, const void*);
using PfnAllocateCommandBuffers =
    int32_t (*)(VkDeviceHandle, const VkCommandBufferAllocateInfoRaw*, VkCommandBufferHandle*);
using PfnFreeCommandBuffers =
    void (*)(VkDeviceHandle, VkCommandPoolHandle, uint32_t, const VkCommandBufferHandle*);
using PfnBeginCommandBuffer =
    int32_t (*)(VkCommandBufferHandle, const VkCommandBufferBeginInfoRaw*);
using PfnEndCommandBuffer = int32_t (*)(VkCommandBufferHandle);
using PfnResetCommandBuffer = int32_t (*)(VkCommandBufferHandle, uint32_t);
using PfnCmdBindPipeline = void (*)(VkCommandBufferHandle, uint32_t, VkPipelineHandle);
using PfnCmdBindDescriptorSets = void (*)(VkCommandBufferHandle, uint32_t, VkPipelineLayoutHandle,
                                          uint32_t, uint32_t, const VkDescriptorSetHandle*, uint32_t,
                                          const uint32_t*);
using PfnCmdPushConstants =
    void (*)(VkCommandBufferHandle, VkPipelineLayoutHandle, uint32_t, uint32_t, uint32_t, const void*);
using PfnCmdDispatch = void (*)(VkCommandBufferHandle, uint32_t, uint32_t, uint32_t);
using PfnCmdPipelineBarrier = void (*)(VkCommandBufferHandle, uint32_t, uint32_t, uint32_t, uint32_t,
                                       const VkMemoryBarrierRaw*, uint32_t, const void*, uint32_t,
                                       const void*);
using PfnCreateFence =
    int32_t (*)(VkDeviceHandle, const VkFenceCreateInfoRaw*, const void*, VkFenceHandle*);
using PfnDestroyFence = void (*)(VkDeviceHandle, VkFenceHandle, const void*);
using PfnWaitForFences =
    int32_t (*)(VkDeviceHandle, uint32_t, const VkFenceHandle*, VkBool32Raw, uint64_t);
using PfnResetFences = int32_t (*)(VkDeviceHandle, uint32_t, const VkFenceHandle*);
using PfnQueueSubmit =
    int32_t (*)(VkQueueHandle, uint32_t, const VkSubmitInfoRaw*, VkFenceHandle);
using PfnCreateQueryPool =
    int32_t (*)(VkDeviceHandle, const VkQueryPoolCreateInfoRaw*, const void*, VkQueryPoolHandle*);
using PfnDestroyQueryPool = void (*)(VkDeviceHandle, VkQueryPoolHandle, const void*);
using PfnCmdResetQueryPool = void (*)(VkCommandBufferHandle, VkQueryPoolHandle, uint32_t, uint32_t);
using PfnCmdWriteTimestamp = void (*)(VkCommandBufferHandle, uint32_t, VkQueryPoolHandle, uint32_t);
using PfnGetQueryPoolResults = int32_t (*)(VkDeviceHandle, VkQueryPoolHandle, uint32_t, uint32_t,
                                           size_t, void*, VkDeviceSizeRaw, uint32_t);
using PfnEnumerateDeviceExtensionProperties = int32_t (*)(VkPhysicalDeviceHandle, const char*,
                                                          uint32_t*, VkExtensionPropertiesRaw*);
using PfnGetAhbProperties = int32_t (*)(VkDeviceHandle, const AHardwareBuffer*,
                                        VkAndroidHardwareBufferPropertiesRaw*);
using PfnGetMemoryFdProperties = int32_t (*)(VkDeviceHandle, uint32_t, int32_t,
                                             VkMemoryFdPropertiesKhrRaw*);
using PfnAhbAcquire = void (*)(AHardwareBuffer*);
using PfnAhbRelease = void (*)(AHardwareBuffer*);
using PfnAhbDescribe = void (*)(const AHardwareBuffer*, AHardwareBufferDescRaw*);
using PfnGetPhysicalDeviceExternalBufferProperties =
    void (*)(VkPhysicalDeviceHandle, const VkPhysicalDeviceExternalBufferInfoRaw*,
             VkExternalBufferPropertiesRaw*);

static const std::array<const char*, 9> kShaderNames = {
    "black_lsc",
    "demosaic_ahd",
    "ltm_blur",
    "ccm_tonemap",
    "rl_deconv",
    "hdr_align_merge",
    "video_isp_eis",
    "nv12_scale_convert",
    "portrait_bokeh",
};

static Nv12ScaleParamsUbo buildNv12ScaleUbo(uint32_t src_w, uint32_t src_h,
                                            uint32_t src_y_stride_u32, uint32_t src_uv_stride_u32,
                                            YuvColorStandard src_std, YuvRange src_range,
                                            uint32_t dst_w, uint32_t dst_h,
                                            uint32_t dst_y_stride_u32, uint32_t dst_uv_stride_u32,
                                            YuvColorStandard dst_std, YuvRange dst_range,
                                            float src_x0, float src_y0, float src_roi_w,
                                            float src_roi_h) {
    const bool s709 = (src_std == YuvColorStandard::Bt709);
    const bool sfull = (src_range == YuvRange::Full);
    const float skr = s709 ? 0.2126f : 0.2990f;
    const float skb = s709 ? 0.0722f : 0.1140f;
    const float skg = 1.0f - skr - skb;
    const float sy_sc = sfull ? 1.0f : (219.0f / 255.0f);
    const float suv_sc = sfull ? 1.0f : (224.0f / 255.0f);
    const float sy_off = sfull ? 0.0f : 16.0f;

    const bool d709 = (dst_std == YuvColorStandard::Bt709);
    const bool dfull = (dst_range == YuvRange::Full);
    const float dkr = d709 ? 0.2126f : 0.2990f;
    const float dkb = d709 ? 0.0722f : 0.1140f;
    const float dkg = 1.0f - dkr - dkb;
    const float dy_sc = dfull ? 1.0f : (219.0f / 255.0f);
    const float duv_sc = dfull ? 1.0f : (224.0f / 255.0f);
    const float dy_off = dfull ? 0.0f : 16.0f;

    const float inv_sy = 1.0f / sy_sc;
    const float inv_suv = 1.0f / suv_sc;
    const float inv_m[3][3] = {
        {inv_sy, 0.0f, (2.0f * (1.0f - skr)) * inv_suv},
        {inv_sy, -(2.0f * skb * (1.0f - skb) / skg) * inv_suv,
         -(2.0f * skr * (1.0f - skr) / skg) * inv_suv},
        {inv_sy, (2.0f * (1.0f - skb)) * inv_suv, 0.0f},
    };
    const float fwd_m[3][3] = {
        {dkr * dy_sc, dkg * dy_sc, dkb * dy_sc},
        {(-dkr / (2.0f * (1.0f - dkb))) * duv_sc, (-dkg / (2.0f * (1.0f - dkb))) * duv_sc,
         0.5f * duv_sc},
        {0.5f * duv_sc, (-dkg / (2.0f * (1.0f - dkr))) * duv_sc,
         (-dkb / (2.0f * (1.0f - dkr))) * duv_sc},
    };
    float mat[3][3]{};
    for (int r = 0; r < 3; ++r) {
        for (int c = 0; c < 3; ++c) {
            mat[r][c] = fwd_m[r][0] * inv_m[0][c] + fwd_m[r][1] * inv_m[1][c] +
                        fwd_m[r][2] * inv_m[2][c];
        }
    }

    Nv12ScaleParamsUbo u{};
    u.src_dims[0] = src_w;
    u.src_dims[1] = src_h;
    u.src_dims[2] = src_y_stride_u32;
    u.src_dims[3] = src_uv_stride_u32;
    u.dst_dims[0] = dst_w;
    u.dst_dims[1] = dst_h;
    u.dst_dims[2] = dst_y_stride_u32;
    u.dst_dims[3] = dst_uv_stride_u32;
    const float eff_roi_w = src_roi_w > 0.5f ? src_roi_w : static_cast<float>(src_w);
    const float eff_roi_h = src_roi_h > 0.5f ? src_roi_h : static_cast<float>(src_h);
    u.crop_scale[0] = std::clamp(src_x0, 0.0f, static_cast<float>(src_w > 1U ? src_w - 1U : 0U));
    u.crop_scale[1] = std::clamp(src_y0, 0.0f, static_cast<float>(src_h > 1U ? src_h - 1U : 0U));
    u.crop_scale[2] = eff_roi_w / static_cast<float>(std::max(dst_w, 1U));
    u.crop_scale[3] = eff_roi_h / static_cast<float>(std::max(dst_h, 1U));
    u.y_conv[0] = mat[0][0];
    u.y_conv[1] = mat[0][1];
    u.y_conv[2] = mat[0][2];
    u.y_conv[3] = dy_off - mat[0][0] * sy_off;
    u.u_conv[0] = mat[1][0];
    u.u_conv[1] = mat[1][1];
    u.u_conv[2] = mat[1][2];
    u.u_conv[3] = -mat[1][0] * sy_off;
    u.v_conv[0] = mat[2][0];
    u.v_conv[1] = mat[2][1];
    u.v_conv[2] = mat[2][2];
    u.v_conv[3] = -mat[2][0] * sy_off;
    u.clamps[0] = dfull ? 0.0f : 16.0f;
    u.clamps[1] = dfull ? 255.0f : 235.0f;
    u.clamps[2] = dfull ? 0.0f : 16.0f;
    u.clamps[3] = dfull ? 255.0f : 240.0f;
    return u;
}

static Status scaleConvertNv12Cpu(const Nv12Image& src, const DualVideoOutputSpec& spec) {
    if (!src.valid() || !spec.out_nv12 || spec.out_w < 2U || spec.out_h < 2U ||
        (spec.out_w & 1U) != 0U || (spec.out_h & 1U) != 0U) {
        return Status::Error(ErrorCode::InvalidArgument, "invalid NV12 scale/convert arguments");
    }
    const uint32_t sw = src.width;
    const uint32_t sh = src.height;
    const uint32_t sy_st = src.y_stride >= sw ? src.y_stride : sw;
    const uint32_t suv_st = src.uv_stride >= sw ? src.uv_stride : sw;
    const Nv12ScaleParamsUbo u = buildNv12ScaleUbo(
        sw, sh, (sy_st + 3U) / 4U, (suv_st + 3U) / 4U, src.standard, src.range, spec.out_w,
        spec.out_h, (spec.out_w + 3U) / 4U, (spec.out_w + 3U) / 4U, spec.standard, spec.range,
        spec.src_x0, spec.src_y0, spec.src_w, spec.src_h);
    Nv12Image& dst = *spec.out_nv12;
    dst.width = spec.out_w;
    dst.height = spec.out_h;
    dst.y_stride = spec.out_w;
    dst.uv_stride = spec.out_w;
    dst.standard = spec.standard;
    dst.range = spec.range;
    dst.y_plane.resize(static_cast<size_t>(spec.out_w) * spec.out_h);
    dst.uv_plane.resize(static_cast<size_t>(spec.out_w) * (spec.out_h / 2U));
    const uint32_t scw = std::max(sw / 2U, 1U);
    const uint32_t sch = std::max(sh / 2U, 1U);
    auto sampleY = [&](uint32_t x, uint32_t y) -> float {
        return static_cast<float>(src.y_plane[static_cast<size_t>(y) * sy_st + x]);
    };
    auto sampleUv = [&](uint32_t cx, uint32_t cy, float* ou, float* ov) {
        const size_t idx = static_cast<size_t>(cy) * suv_st + static_cast<size_t>(cx) * 2U;
        *ou = static_cast<float>(src.uv_plane[idx]) - 128.0f;
        *ov = static_cast<float>(src.uv_plane[idx + 1U]) - 128.0f;
    };
    std::vector<float> tmp_u(static_cast<size_t>(spec.out_w) * spec.out_h, 0.0f);
    std::vector<float> tmp_v(static_cast<size_t>(spec.out_w) * spec.out_h, 0.0f);
    for (uint32_t oy = 0; oy < spec.out_h; ++oy) {
        const float fy = std::clamp(u.crop_scale[1] + (static_cast<float>(oy) + 0.5f) * u.crop_scale[3] - 0.5f,
                                    0.0f, static_cast<float>(sh - 1U));
        const uint32_t y0 = static_cast<uint32_t>(fy);
        const uint32_t y1 = std::min(y0 + 1U, sh - 1U);
        const float ty = fy - static_cast<float>(y0);
        const float cfy = std::clamp(0.5f * (fy + 0.5f) - 0.5f, 0.0f, static_cast<float>(sch - 1U));
        const uint32_t cy0 = static_cast<uint32_t>(cfy);
        const uint32_t cy1 = std::min(cy0 + 1U, sch - 1U);
        const float cty = cfy - static_cast<float>(cy0);
        for (uint32_t ox = 0; ox < spec.out_w; ++ox) {
            const float fx = std::clamp(
                u.crop_scale[0] + (static_cast<float>(ox) + 0.5f) * u.crop_scale[2] - 0.5f, 0.0f,
                static_cast<float>(sw - 1U));
            const uint32_t x0 = static_cast<uint32_t>(fx);
            const uint32_t x1 = std::min(x0 + 1U, sw - 1U);
            const float tx = fx - static_cast<float>(x0);
            const float ys0 = sampleY(x0, y0) * (1.0f - tx) + sampleY(x1, y0) * tx;
            const float ys1 = sampleY(x0, y1) * (1.0f - tx) + sampleY(x1, y1) * tx;
            const float ys = ys0 * (1.0f - ty) + ys1 * ty;

            const float cfx =
                std::clamp(0.5f * (fx + 0.5f) - 0.5f, 0.0f, static_cast<float>(scw - 1U));
            const uint32_t cx0 = static_cast<uint32_t>(cfx);
            const uint32_t cx1 = std::min(cx0 + 1U, scw - 1U);
            const float ctx = cfx - static_cast<float>(cx0);
            float u00 = 0.0f, v00 = 0.0f, u10 = 0.0f, v10 = 0.0f;
            float u01 = 0.0f, v01 = 0.0f, u11 = 0.0f, v11 = 0.0f;
            sampleUv(cx0, cy0, &u00, &v00);
            sampleUv(cx1, cy0, &u10, &v10);
            sampleUv(cx0, cy1, &u01, &v01);
            sampleUv(cx1, cy1, &u11, &v11);
            const float us = (u00 * (1.0f - ctx) + u10 * ctx) * (1.0f - cty) +
                             (u01 * (1.0f - ctx) + u11 * ctx) * cty;
            const float vs = (v00 * (1.0f - ctx) + v10 * ctx) * (1.0f - cty) +
                             (v01 * (1.0f - ctx) + v11 * ctx) * cty;
            const float yd = u.y_conv[0] * ys + u.y_conv[1] * us + u.y_conv[2] * vs + u.y_conv[3];
            const float ud = u.u_conv[0] * ys + u.u_conv[1] * us + u.u_conv[2] * vs + u.u_conv[3];
            const float vd = u.v_conv[0] * ys + u.v_conv[1] * us + u.v_conv[2] * vs + u.v_conv[3];
            const size_t idx = static_cast<size_t>(oy) * spec.out_w + ox;
            dst.y_plane[idx] =
                static_cast<uint8_t>(std::clamp(yd, u.clamps[0], u.clamps[1]) + 0.5f);
            tmp_u[idx] = ud;
            tmp_v[idx] = vd;
        }
    }
    for (uint32_t cy = 0; cy < spec.out_h / 2U; ++cy) {
        const size_t r0 = static_cast<size_t>(cy * 2U) * spec.out_w;
        const size_t r1 = r0 + spec.out_w;
        uint8_t* dst_row = dst.uv_plane.data() + static_cast<size_t>(cy) * spec.out_w;
        for (uint32_t cx = 0; cx < spec.out_w / 2U; ++cx) {
            const size_t x0 = static_cast<size_t>(cx) * 2U;
            const float ua = 0.25f * (tmp_u[r0 + x0] + tmp_u[r0 + x0 + 1U] + tmp_u[r1 + x0] +
                                      tmp_u[r1 + x0 + 1U]) +
                             128.0f;
            const float va = 0.25f * (tmp_v[r0 + x0] + tmp_v[r0 + x0 + 1U] + tmp_v[r1 + x0] +
                                      tmp_v[r1 + x0 + 1U]) +
                             128.0f;
            dst_row[x0] = static_cast<uint8_t>(std::clamp(ua, u.clamps[2], u.clamps[3]) + 0.5f);
            dst_row[x0 + 1U] =
                static_cast<uint8_t>(std::clamp(va, u.clamps[2], u.clamps[3]) + 0.5f);
        }
    }
    return Status::Ok();
}

enum class BufferAccess {
    Upload,
    Readback,
    DeviceOnly,
};

struct GpuBuffer {
    VkBufferHandle buffer = 0;
    VkDeviceMemoryHandle memory = 0;
    uint64_t size = 0;
    uint32_t usage = 0;
    uint32_t mem_props = 0;
    BufferAccess access = BufferAccess::DeviceOnly;
    void* mapped = nullptr;

    bool isCoherent() const {
        return (mem_props & kVkMemoryPropertyHostCoherentBit) != 0U;
    }
};

struct AeStats {
    float ae_gain = 1.0f;
    float backlit_k = 0.0f;
};

inline float finiteOr(float v, float fallback) {
    return std::isfinite(v) ? v : fallback;
}

inline float smoothstepf(float edge0, float edge1, float x) {
    if (!std::isfinite(x)) {
        return 0.0f;
    }
    if (edge1 <= edge0) {
        return x >= edge1 ? 1.0f : 0.0f;
    }
    float t = std::clamp((x - edge0) / (edge1 - edge0), 0.0f, 1.0f);
    return t * t * (3.0f - 2.0f * t);
}

inline float srgbOetfScalar(float lin) {
    float c = std::clamp(lin, 0.0f, 1.0f);
    if (c <= 0.0031308f) {
        return 12.92f * c;
    }
    return 1.055f * std::pow(c, 1.0f / 2.4f) - 0.055f;
}

inline float srgbEotfScalar(float enc) {
    float c = std::clamp(enc, 0.0f, 1.0f);
    if (c <= 0.04045f) {
        return c / 12.92f;
    }
    return std::pow((c + 0.055f) / 1.055f, 2.4f);
}

inline float despillLumaLo(float despill_thresh) {
    return std::max(despill_thresh - 0.13f, 0.10f);
}

inline float despillLinearGate(float despill_thresh) {
    return std::max(srgbEotfScalar(despillLumaLo(despill_thresh)) - 1e-4f, 0.0f);
}

inline void sampleLscQuad(const LscTable& lsc, float norm_x, float norm_y,
                          std::array<float, 4>* out_gains) {
    if (!lsc.valid()) {
        out_gains->fill(1.0f);
        return;
    }
    float nx = std::isfinite(norm_x) ? norm_x : 0.0f;
    float ny = std::isfinite(norm_y) ? norm_y : 0.0f;
    float fx = std::clamp(nx, 0.0f, 1.0f) * static_cast<float>(lsc.grid_w - 1U);
    float fy = std::clamp(ny, 0.0f, 1.0f) * static_cast<float>(lsc.grid_h - 1U);
    uint32_t x0 = static_cast<uint32_t>(fx);
    uint32_t y0 = static_cast<uint32_t>(fy);
    uint32_t x1 = std::min(x0 + 1U, lsc.grid_w - 1U);
    uint32_t y1 = std::min(y0 + 1U, lsc.grid_h - 1U);
    float tx = fx - static_cast<float>(x0);
    float ty = fy - static_cast<float>(y0);
    const float* g = lsc.gains.data();
    const size_t o00 = (static_cast<size_t>(y0) * lsc.grid_w + x0) * 4U;
    const size_t o10 = (static_cast<size_t>(y0) * lsc.grid_w + x1) * 4U;
    const size_t o01 = (static_cast<size_t>(y1) * lsc.grid_w + x0) * 4U;
    const size_t o11 = (static_cast<size_t>(y1) * lsc.grid_w + x1) * 4U;
    for (uint32_t c = 0; c < 4U; ++c) {
        float top = g[o00 + c] * (1.0f - tx) + g[o10 + c] * tx;
        float bot = g[o01 + c] * (1.0f - tx) + g[o11 + c] * tx;
        (*out_gains)[c] = std::clamp(top * (1.0f - ty) + bot * ty, 1.0f, lsc.max_gain_clamp);
    }
}

inline void applyCcmSatDespillPixel(float r_in, float g_in, float b_in, float sat_m,
                                    const Matrix3x3& ccm, float eff_sat, bool enable_despill,
                                    float despill_thresh, float despill_gate, float* out_r,
                                    float* out_g, float* out_b) {
    if (enable_despill) {
        const float min_rb = std::min(r_in, b_in);
        if (min_rb > g_in && min_rb > 0.95f) {
            const float rec = smoothstepf(0.95f, 1.35f, min_rb);
            const float tgt = std::max(g_in, min_rb);
            r_in = r_in * (1.0f - rec) + tgt * rec;
            g_in = g_in * (1.0f - rec) + tgt * rec;
            b_in = b_in * (1.0f - rec) + tgt * rec;
        }
    }
    float cx = ccm.m[0] * r_in + ccm.m[1] * g_in + ccm.m[2] * b_in;
    float cy = ccm.m[3] * r_in + ccm.m[4] * g_in + ccm.m[5] * b_in;
    float cz = ccm.m[6] * r_in + ccm.m[7] * g_in + ccm.m[8] * b_in;

    float y_lin = 0.2126f * cx + 0.7152f * cy + 0.0722f * cz;
    if (y_lin <= 0.0f) {
        cx = 0.0f;
        cy = 0.0f;
        cz = 0.0f;
        y_lin = 0.0f;
    } else {
        float c_min_s = std::min({cx, cy, cz});
        if (c_min_s < 0.0f) {
            float t_clip = y_lin / (y_lin - c_min_s);
            cx = std::max(0.0f, y_lin + (cx - y_lin) * t_clip);
            cy = std::max(0.0f, y_lin + (cy - y_lin) * t_clip);
            cz = std::max(0.0f, y_lin + (cz - y_lin) * t_clip);
        }
    }
    float ro = std::max(0.0f, y_lin + (cx - y_lin) * eff_sat);
    float go = std::max(0.0f, y_lin + (cy - y_lin) * eff_sat);
    float bo = std::max(0.0f, y_lin + (cz - y_lin) * eff_sat);

    float c_max = std::max({ro, go, bo});
    float c_min = std::min({ro, go, bo});
    float c_mid = std::max(std::min(ro, go), std::min(std::max(ro, go), bo));
    float hi_sh = smoothstepf(0.92f, 1.38f, c_max) *
                  std::max(smoothstepf(0.45f, 0.85f, c_min),
                           smoothstepf(1.00f, 1.38f, c_mid));
    float sm = std::max(sat_m, hi_sh);
    if (sm > 0.0f) {
        float neutral = std::max({y_lin, go, c_min});
        ro = ro * (1.0f - sm) + neutral * sm;
        go = go * (1.0f - sm) + neutral * sm;
        bo = bo * (1.0f - sm) + neutral * sm;
    }

    if (enable_despill) {
        float y_post = 0.2126f * ro + 0.7152f * go + 0.0722f * bo;
        float min_rb_post = std::min(ro, bo);
        float mag_excess = min_rb_post - go;
        if (mag_excess > 0.0f && y_post > despill_gate) {
            float srgb_l = srgbOetfScalar(std::clamp(y_post, 0.0f, 1.0f));
            const float luma_lo = despillLumaLo(despill_thresh);
            if (srgb_l <= luma_lo) {
                *out_r = ro;
                *out_g = go;
                *out_b = bo;
                return;
            }
            float sr = srgbOetfScalar(std::clamp(ro, 0.0f, 1.0f));
            float sg = srgbOetfScalar(std::clamp(go, 0.0f, 1.0f));
            float sb = srgbOetfScalar(std::clamp(bo, 0.0f, 1.0f));
            float smax = std::max({sr, sg, sb, 1e-4f});
            float smin = std::min({sr, sg, sb});
            float srgb_chroma = (smax - smin) / smax;
            float luma_w = smoothstepf(luma_lo, despill_thresh, srgb_l);
            float clip_mag = smoothstepf(0.95f, 1.30f, min_rb_post);
            float rb_asym = std::abs(sr - sb) / std::max(std::min(sr, sb) - sg, 1e-4f);
            float led_w = std::max(
                std::max(1.0f - smoothstepf(0.10f, 0.34f, rb_asym), clip_mag),
                std::clamp(sat_m, 0.0f, 1.0f));
            float neutral_w = std::max(1.0f - smoothstepf(0.22f, 0.38f, srgb_chroma), clip_mag);
            float w = luma_w * neutral_w * led_w * 0.92f;
            ro = ro * (1.0f - w) + y_post * w;
            go = go * (1.0f - w) + y_post * w;
            bo = bo * (1.0f - w) + y_post * w;
        }
    }
    *out_r = ro;
    *out_g = go;
    *out_b = bo;
}

AeStats applyPreviewAeSeed(AeStats ae, const LinearIspConfig& cfg) {
    if (!cfg.enable_ltm || !cfg.enable_auto_exposure) {
        return ae;
    }
    const float seed = finiteOr(cfg.ae_gain_seed, 0.0f);
    if (seed <= 0.1f) {
        return ae;
    }
    const float lo = std::max(seed * 0.82f, 0.85f);
    const float hi = std::min(seed * 1.18f, 1.95f);
    ae.ae_gain = std::clamp(ae.ae_gain, std::min(lo, hi), std::max(lo, hi));
    const float seed_bk = std::clamp(finiteOr(cfg.video_backlit_k, 0.0f), 0.0f, 0.88f);
    ae.backlit_k = std::clamp(0.5f * ae.backlit_k + 0.5f * seed_bk, 0.0f, 0.88f);
    return ae;
}

AeStats computeAeStatsFromHist(const std::array<uint64_t, 512>& hist, uint64_t total) {
    AeStats res;
    if (total == 0ULL) {
        return res;
    }
    auto histPct = [&](double frac) -> float {
        uint64_t target = static_cast<uint64_t>(frac * static_cast<double>(total));
        uint64_t acc = 0;
        for (size_t b = 0; b < 512U; ++b) {
            acc += hist[b];
            if (acc >= target) {
                return (static_cast<float>(b) + 0.5f) * (2.5f / 511.0f);
            }
        }
        return 2.5f;
    };
    float p50 = histPct(0.50);
    float p95 = histPct(0.95);
    float p98 = histPct(0.98);
    if (p50 <= 0.005f) {
        return res;
    }
    float gain_mid = 0.175f / std::max(p50, 0.025f);
    float gain_hi = 1.25f / std::max(p98, 0.25f);
    res.ae_gain = std::clamp(std::min(gain_mid, std::max(gain_hi, 1.0f)), 0.85f, 1.95f);
    float eff_p50 = p50 * res.ae_gain;
    float eff_p95 = p95 * res.ae_gain;
    float backlit_hi = smoothstepf(0.60f, 0.92f, eff_p95);
    float backlit_lo = 1.0f - smoothstepf(0.055f, 0.115f, eff_p50);
    res.backlit_k = backlit_hi * backlit_lo * 0.88f;
    return res;
}

AeStats computeGlobalAeStatsFromRaw(const RawImage& raw, const LinearIspConfig& cfg,
                                    const Matrix3x3& ccm, float eff_sat, const LscTable& lsc,
                                    bool do_lsc, TileWorkerPool* pool,
                                    bool fast_video_step = false,
                                    const uint16_t* pixels_override = nullptr) {
    if (!cfg.enable_ltm || !cfg.enable_auto_exposure) {
        return {};
    }
    const uint16_t* pixel_base =
        pixels_override ? pixels_override : (raw.pixels.empty() ? nullptr : raw.pixels.data());
    const bool packed_mtk = (!pixel_base && raw.hasPackedMtkRaw10());
    if (!pixel_base && !packed_mtk) {
        return {};
    }
    RawImage::ScopedCpuReadSync cpu_sync(packed_mtk ? &raw : nullptr);
    const uint32_t w = raw.width;
    const uint32_t h = raw.height;
    const uint32_t full_w = raw.sensor_full_width >= w ? raw.sensor_full_width : w;
    const uint32_t full_h = raw.sensor_full_height >= h ? raw.sensor_full_height : h;
    const float inv_full_w = full_w > 1U ? 1.0f / static_cast<float>(full_w - 1U) : 0.0f;
    const float inv_full_h = full_h > 1U ? 1.0f / static_cast<float>(full_h - 1U) : 0.0f;
    const float ev_scale =
        std::isfinite(cfg.exposure_ev_offset)
            ? std::pow(2.0f, std::clamp(cfg.exposure_ev_offset, -12.0f, 12.0f))
            : 1.0f;
    const float wl = std::max(raw.white_level, 1.0f);
    const float sat_lo = std::clamp(cfg.highlight_sat_threshold, 0.70f, 0.92f);
    const float sat_hi = std::max(std::min(sat_lo + 0.08f, 0.96f), sat_lo + 0.02f);
    const float despill_thresh = std::max(cfg.highlight_despill_luma, 0.101f);
    const float despill_gate = despillLinearGate(despill_thresh);
    const uint32_t unit = raw.is_quad_bayer ? 4U : 2U;
    const uint64_t npix = static_cast<uint64_t>(w) * h;
    uint32_t step = unit;
    if (npix > 512ULL * 512ULL) {
        if (fast_video_step) {
            step = 32U;
        } else {
            step = (npix > 4194304ULL) ? 8U : 4U;
        }
        step = std::max(step, unit);
    }
    const uint32_t nrows = (h >= unit) ? ((h - unit) / step + 1U) : 0U;
    if (nrows == 0U || w < unit) {
        return {};
    }

    struct LocalHist {
        std::array<uint64_t, 512> bins{};
        uint64_t count = 0;
    };
    const uint32_t nthreads = pool ? pool->threadCount() : 1U;
    std::vector<LocalHist> local_hists(nthreads);
    constexpr float kBinScale = 511.0f / 2.5f;
    const uint32_t qstride = raw.is_quad_bayer ? 2U : 1U;
    const std::array<uint8_t, 4> quad_ch = {
        cfaChannelAt(raw.cfa, 0U, 0U),
        cfaChannelAt(raw.cfa, 1U, 0U),
        cfaChannelAt(raw.cfa, 0U, 1U),
        cfaChannelAt(raw.cfa, 1U, 1U),
    };
    std::array<float, 4> bl_arr{};
    std::array<float, 4> inv_denom{};
    for (uint32_t c = 0; c < 4U; ++c) {
        bl_arr[c] = raw.black_level[c];
        inv_denom[c] = 1.0f / std::max(wl - bl_arr[c], 1.0f);
    }
    const float inv_wl = 1.0f / wl;

    auto processRows = [&](uint32_t r0, uint32_t r1, uint32_t wid) {
        auto& lh = local_hists[wid];
        for (uint32_t ri = r0; ri < r1; ++ri) {
            uint32_t y = ri * step;
            float ny =
                std::clamp(static_cast<float>(raw.sensor_crop_y + y) * inv_full_h, 0.0f, 1.0f);
            const uint16_t* row0 = pixel_base ? (pixel_base + static_cast<size_t>(y) * w) : nullptr;
            const uint16_t* row1 =
                pixel_base ? (pixel_base + static_cast<size_t>(y + qstride) * w) : nullptr;
            for (uint32_t x = 0; x + unit <= w; x += step) {
                float nx =
                    std::clamp(static_cast<float>(raw.sensor_crop_x + x) * inv_full_w, 0.0f, 1.0f);
                std::array<float, 4> lsc_gains = {1.0f, 1.0f, 1.0f, 1.0f};
                if (do_lsc) {
                    sampleLscQuad(lsc, nx, ny, &lsc_gains);
                }
                const uint16_t pv00 = row0 ? row0[x] : raw.samplePixel(x, y);
                const uint16_t pv10 = row0 ? row0[x + qstride] : raw.samplePixel(x + qstride, y);
                const uint16_t pv01 = row1 ? row1[x] : raw.samplePixel(x, y + qstride);
                const uint16_t pv11 =
                    row1 ? row1[x + qstride] : raw.samplePixel(x + qstride, y + qstride);
                const uint16_t max_q = std::max(std::max(pv00, pv10), std::max(pv01, pv11));
                float cv[4];
                cv[quad_ch[0]] = (static_cast<float>(pv00) - bl_arr[quad_ch[0]]) *
                                 inv_denom[quad_ch[0]] * lsc_gains[quad_ch[0]];
                cv[quad_ch[1]] = (static_cast<float>(pv10) - bl_arr[quad_ch[1]]) *
                                 inv_denom[quad_ch[1]] * lsc_gains[quad_ch[1]];
                cv[quad_ch[2]] = (static_cast<float>(pv01) - bl_arr[quad_ch[2]]) *
                                 inv_denom[quad_ch[2]] * lsc_gains[quad_ch[2]];
                cv[quad_ch[3]] = (static_cast<float>(pv11) - bl_arr[quad_ch[3]]) *
                                 inv_denom[quad_ch[3]] * lsc_gains[quad_ch[3]];
                const float cr = std::clamp(cv[0] * cfg.wb_gains[0] * ev_scale, -0.25f, 3.0f);
                const float cg =
                    std::clamp(0.5f * (cv[1] + cv[2]) * cfg.wb_gains[1] * ev_scale, -0.25f, 3.0f);
                const float cb = std::clamp(cv[3] * cfg.wb_gains[2] * ev_scale, -0.25f, 3.0f);
                float sm = smoothstepf(sat_lo, sat_hi, static_cast<float>(max_q) * inv_wl);
                float ro = 0.0f;
                float go = 0.0f;
                float bo = 0.0f;
                applyCcmSatDespillPixel(cr, cg, cb, sm, ccm, eff_sat,
                                        cfg.enable_highlight_magenta_despill, despill_thresh,
                                        despill_gate, &ro, &go, &bo);
                float l = std::max(1e-6f, 0.2126f * ro + 0.7152f * go + 0.0722f * bo);
                size_t bin = static_cast<size_t>(std::clamp(l * kBinScale, 0.0f, 511.0f));
                lh.bins[bin]++;
                lh.count++;
            }
        }
    };
    if (pool) {
        pool->parallelFor(0U, nrows, 16U, processRows);
    } else {
        processRows(0U, nrows, 0U);
    }

    std::array<uint64_t, 512> hist{};
    uint64_t count = 0;
    for (const auto& lh : local_hists) {
        for (size_t b = 0; b < 512U; ++b) {
            hist[b] += lh.bins[b];
        }
        count += lh.count;
    }
    return computeAeStatsFromHist(hist, count);
}

void convertRgbaU8ToRgbU8Rows(const uint8_t* src_rgba8, uint32_t w, uint32_t core_row_off,
                              uint32_t core_h, uint8_t* dst_rgb, uint32_t dst_row_off,
                              TileWorkerPool& pool) {
    pool.parallelFor(0U, core_h, 32U, [&](uint32_t ry0, uint32_t ry1, uint32_t) {
        for (uint32_t r = ry0; r < ry1; ++r) {
            const uint8_t* srow = src_rgba8 + static_cast<size_t>(core_row_off + r) * w * 4U;
            uint8_t* drow = dst_rgb + static_cast<size_t>(dst_row_off + r) * w * 3U;
            uint32_t x = 0;
#if defined(__aarch64__)
            for (; x + 16U <= w; x += 16U) {
                uint8x16x4_t p = vld4q_u8(srow + x * 4U);
                uint8x16x3_t out;
                out.val[0] = p.val[0];
                out.val[1] = p.val[1];
                out.val[2] = p.val[2];
                vst3q_u8(drow + x * 3U, out);
            }
#endif
            for (; x < w; ++x) {
                drow[x * 3U + 0U] = srow[x * 4U + 0U];
                drow[x * 3U + 1U] = srow[x * 4U + 1U];
                drow[x * 3U + 2U] = srow[x * 4U + 2U];
            }
        }
    });
}

void convertRgbU8ToRgbaU8Rows(const uint8_t* src_rgb, uint32_t w, uint32_t h, uint8_t* dst_rgba8,
                              TileWorkerPool& pool) {
    auto runRows = [&](uint32_t ry0, uint32_t ry1, uint32_t) {
#if defined(__aarch64__)
        const uint8x16_t v_alpha = vdupq_n_u8(255U);
#endif
        for (uint32_t r = ry0; r < ry1; ++r) {
            const uint8_t* srow = src_rgb + static_cast<size_t>(r) * w * 3U;
            uint8_t* drow = dst_rgba8 + static_cast<size_t>(r) * w * 4U;
            uint32_t x = 0U;
#if defined(__aarch64__)
            for (; x + 16U <= w; x += 16U) {
                uint8x16x3_t p = vld3q_u8(srow + x * 3U);
                uint8x16x4_t out;
                out.val[0] = p.val[0];
                out.val[1] = p.val[1];
                out.val[2] = p.val[2];
                out.val[3] = v_alpha;
                vst4q_u8(drow + x * 4U, out);
            }
#endif
            for (; x < w; ++x) {
                drow[x * 4U + 0U] = srow[x * 3U + 0U];
                drow[x * 4U + 1U] = srow[x * 3U + 1U];
                drow[x * 4U + 2U] = srow[x * 3U + 2U];
                drow[x * 4U + 3U] = 255U;
            }
        }
    };
    if (h >= 64U) {
        pool.parallelFor(0U, h, 32U, runRows);
    } else {
        runRows(0U, h, 0U);
    }
}

void buildScaledHomographiesInto(const RollingShutterMesh& eis_mesh, uint32_t out_w,
                                 uint32_t out_h, uint32_t* out_num_slices,
                                 std::vector<float>* out_buf) {
    if (eis_mesh.homographies.empty()) {
        *out_num_slices = 1U;
        out_buf->assign({1.0f, 0.0f, 0.0f, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f, 0.0f, 0.0f, 1.0f, 0.0f});
        return;
    }
    const uint32_t n = static_cast<uint32_t>(eis_mesh.homographies.size());
    *out_num_slices = n;
    const float kx = (eis_mesh.width > 0U && out_w > 0U)
                         ? static_cast<float>(eis_mesh.width) / static_cast<float>(out_w)
                         : 1.0f;
    const float ky = (eis_mesh.height > 0U && out_h > 0U)
                         ? static_cast<float>(eis_mesh.height) / static_cast<float>(out_h)
                         : 1.0f;
    const float inv_kx = 1.0f / std::max(kx, 1e-6f);
    const float inv_ky = 1.0f / std::max(ky, 1e-6f);
    out_buf->assign(static_cast<size_t>(n) * 12U, 0.0f);
    std::vector<float>& buf = *out_buf;
    for (uint32_t s = 0; s < n; ++s) {
        const auto& m = eis_mesh.homographies[s].m;
        float* dst = buf.data() + static_cast<size_t>(s) * 12U;
        dst[0] = m[0];
        dst[1] = m[1] * ky * inv_kx;
        dst[2] = m[2] * inv_kx;
        dst[3] = 0.0f;
        dst[4] = m[3] * kx * inv_ky;
        dst[5] = m[4];
        dst[6] = m[5] * inv_ky;
        dst[7] = 0.0f;
        dst[8] = m[6] * kx;
        dst[9] = m[7] * ky;
        dst[10] = m[8];
        dst[11] = 0.0f;
    }
}

std::vector<float> buildScaledHomographies(const RollingShutterMesh& eis_mesh, uint32_t out_w,
                                           uint32_t out_h, uint32_t* out_num_slices) {
    std::vector<float> buf;
    buildScaledHomographiesInto(eis_mesh, out_w, out_h, out_num_slices, &buf);
    return buf;
}

float sampleRawSubplaneBilinear(const RawImage& raw, uint32_t qw, uint32_t qh, float bl,
                                float inv_span, float fx, float fy) {
    float cx = std::clamp(fx, 0.0f, static_cast<float>(qw - 1U));
    float cy = std::clamp(fy, 0.0f, static_cast<float>(qh - 1U));
    uint32_t x0 = static_cast<uint32_t>(cx);
    uint32_t y0 = static_cast<uint32_t>(cy);
    uint32_t x1 = std::min(x0 + 1U, qw - 1U);
    uint32_t y1 = std::min(y0 + 1U, qh - 1U);
    float tx = cx - static_cast<float>(x0);
    float ty = cy - static_cast<float>(y0);
    const uint32_t w = raw.width;
    const uint16_t* pix = raw.pixels.empty() ? nullptr : raw.pixels.data();
    auto loadCh1 = [&](uint32_t qx, uint32_t qy) -> float {
        const uint16_t v = pix ? pix[static_cast<size_t>(qy * 2U) * w + qx * 2U + 1U]
                               : raw.samplePixel(qx * 2U + 1U, qy * 2U);
        return (static_cast<float>(v) - bl) * inv_span;
    };
    float p00 = loadCh1(x0, y0);
    float p10 = loadCh1(x1, y0);
    float p01 = loadCh1(x0, y1);
    float p11 = loadCh1(x1, y1);
    return (p00 * (1.0f - tx) + p10 * tx) * (1.0f - ty) +
           (p01 * (1.0f - tx) + p11 * tx) * ty;
}

void estimateHdrMergeMetricsSampled(const std::vector<const RawImage*>& burst,
                                    const std::vector<TileMotionField>& fields, uint32_t ref_idx,
                                    uint32_t qw, uint32_t qh, uint32_t grid_w, uint32_t grid_h,
                                    uint32_t stride, float read_noise_c, float shot_noise_c,
                                    float* out_snr_gain_db, float* out_ghost_frac) {
    const size_t nframes = burst.size();
    if (nframes <= 1U || grid_w == 0U || grid_h == 0U) {
        *out_snr_gain_db = 0.0f;
        *out_ghost_frac = 0.0f;
        return;
    }
    const float inv_n = 1.0f / static_cast<float>(nframes);
    const uint32_t step_x = std::max(1U, grid_w / 8U);
    const uint32_t step_y = std::max(1U, grid_h / 8U);
    const uint32_t max_tx = qw > 16U ? (qw - 16U) : 0U;
    const uint32_t max_ty = qh > 16U ? (qh - 16U) : 0U;
    const RawImage& rraw = *burst[ref_idx];
    const uint8_t ch1_cfa = cfaChannelAt(rraw.cfa, 1U, 0U);
    const float rbl = rraw.black_level[ch1_cfa];
    const float rinv = 1.0f / std::max(rraw.white_level - rbl, 1.0f);
    RawImage::ScopedCpuReadSync ref_sync(rraw.pixels.empty() ? &rraw : nullptr);

    double eff_weight_sq_sum = 0.0;
    uint64_t eff_weight_cnt = 0;
    double shrink_sum = 0.0;
    uint64_t shrink_cnt = 0;

    for (uint32_t gy = 0; gy < grid_h; gy += step_y) {
        const uint32_t ty = std::min(gy * stride, max_ty);
        for (uint32_t gx = 0; gx < grid_w; gx += step_x) {
            const uint32_t tx = std::min(gx * stride, max_tx);
            const size_t tidx = static_cast<size_t>(gy) * grid_w + gx;
            float mean_sig = 0.0f;
            float max_sig = 0.0f;
            float ref_patch[64];
            uint32_t pi = 0;
            for (uint32_t r = 0; r < 16U; r += 2U) {
                const uint32_t sy = std::min(ty + r, qh - 1U);
                const uint16_t* row =
                    rraw.pixels.empty()
                        ? nullptr
                        : (rraw.pixels.data() + static_cast<size_t>(sy * 2U) * rraw.width);
                for (uint32_t c = 0; c < 16U; c += 2U) {
                    const uint32_t sx = std::min(tx + c, qw - 1U);
                    const uint16_t rv = row ? row[sx * 2U + 1U]
                                            : rraw.samplePixel(sx * 2U + 1U, sy * 2U);
                    float v = (static_cast<float>(rv) - rbl) * rinv;
                    ref_patch[pi++] = v;
                    mean_sig += v;
                    max_sig = std::max(max_sig, v);
                }
            }
            mean_sig *= (1.0f / 64.0f);
            const float cs2 = std::max(read_noise_c + shot_noise_c * std::max(mean_sig, 0.0f), 1e-7f);
            const float hi_guard = max_sig > 0.94f ? 0.35f : 1.0f;

            double ref_w = static_cast<double>(inv_n);
            double alt_w_sq = 0.0;
            for (size_t i = 0; i < nframes; ++i) {
                if (i == ref_idx) {
                    continue;
                }
                const TileShift& sh = fields[i].shifts[tidx];
                const RawImage& araw = *burst[i];
                RawImage::ScopedCpuReadSync alt_sync(araw.pixels.empty() ? &araw : nullptr);
                const float abl = araw.black_level[cfaChannelAt(araw.cfa, 1U, 0U)];
                const float ainv = 1.0f / std::max(araw.white_level - abl, 1.0f);
                float alt_mean = 0.0f;
                float diff_sq_sum = 0.0f;
                uint32_t k = 0;
                for (uint32_t r = 0; r < 16U; r += 2U) {
                    float fy = static_cast<float>(ty + r) + sh.dy;
                    for (uint32_t c = 0; c < 16U; c += 2U) {
                        float fx = static_cast<float>(tx + c) + sh.dx;
                        float av = sampleRawSubplaneBilinear(araw, qw, qh, abl, ainv, fx, fy);
                        alt_mean += av;
                        float d = av - ref_patch[k++];
                        diff_sq_sum += d * d;
                    }
                }
                alt_mean *= (1.0f / 64.0f);
                float dc_d = (alt_mean - mean_sig) * 16.0f;
                float dc_gate = (cs2 * 4.0f) / (dc_d * dc_d + cs2 * 4.0f);
                float mean_d2 = diff_sq_sum * (1.0f / 64.0f);
                float shrink = mean_d2 / (mean_d2 + cs2);
                float w_alt = (1.0f - shrink) * dc_gate * hi_guard;
                shrink_sum += static_cast<double>(1.0f - w_alt);
                shrink_cnt++;
                ref_w += (1.0 - static_cast<double>(w_alt)) * static_cast<double>(inv_n);
                double aw = static_cast<double>(w_alt) * static_cast<double>(inv_n);
                alt_w_sq += aw * aw;
            }
            eff_weight_sq_sum += ref_w * ref_w + alt_w_sq;
            eff_weight_cnt++;
        }
    }

    *out_ghost_frac =
        shrink_cnt > 0 ? static_cast<float>(shrink_sum / static_cast<double>(shrink_cnt)) : 0.0f;
    if (eff_weight_cnt > 0) {
        double var_ratio = std::max(eff_weight_sq_sum / static_cast<double>(eff_weight_cnt), 1e-4);
        *out_snr_gain_db = static_cast<float>(-10.0 * std::log10(var_ratio));
    } else {
        *out_snr_gain_db = 0.0f;
    }
}

}

struct VulkanIspPipeline::ImportedAhbSlot {
    AHardwareBuffer* ahb = nullptr;
    uint64_t req_bytes = 0;
    uint64_t alloc_size = 0;
    VkBufferHandle buffer = 0;
    VkDeviceMemoryHandle memory = 0;
    void* mapped = nullptr;
    uint32_t mem_props = 0;
    uint64_t stamp = 0;
    bool map_attempted = false;

    bool isCoherent() const {
        return (mem_props & kVkMemoryPropertyHostCoherentBit) != 0U;
    }
};

struct VulkanIspPipeline::ImportedDmabufSlot {
    uint64_t key = 0ULL;
    uint64_t req_bytes = 0ULL;
    uint64_t alloc_size = 0ULL;
    VkBufferHandle buffer = 0;
    VkDeviceMemoryHandle memory = 0;
    uint64_t stamp = 0ULL;
};

struct VulkanIspPipeline::RuntimeHandles {
    std::mutex gpu_mu;
    std::mutex video_mu;
    std::atomic<bool> video_has_dedicated_queue{false};
    std::unique_ptr<TileWorkerPool> worker_pool;
    std::vector<float> scratch_homog;
    std::vector<float> cached_vid_lsc;
    uint64_t cached_vid_lsc_gen = 0ULL;
    float cached_vid_lsc_clamp = -1.0f;
    uint32_t cached_vid_lsc_grid_w = 0U;
    uint32_t cached_vid_lsc_grid_h = 0U;
    void* lib = nullptr;
    VkInstanceHandle instance = nullptr;
    VkPhysicalDeviceHandle phys = nullptr;
    VkDeviceHandle device = nullptr;
    VkQueueHandle queue = nullptr;
    VkQueueHandle video_queue = nullptr;
    uint32_t queue_family = 0;
    uint32_t max_storage_buffer_range = 128U * 1024U * 1024U;
    uint64_t min_ssbo_offset_align = 256ULL;
    uint64_t non_coherent_atom_size = 64ULL;
    float timestamp_period_ns = 0.0f;
    uint64_t timestamp_mask = 0ULL;
    VkPhysicalDeviceMemoryPropertiesRaw mem_props{};

    PfnDestroyInstance destroy_instance = nullptr;
    PfnDestroyDevice destroy_device = nullptr;
    PfnDeviceWaitIdle device_wait_idle = nullptr;
    PfnQueueWaitIdle queue_wait_idle = nullptr;
    PfnGetDeviceQueue get_device_queue = nullptr;
    PfnCreateShaderModule create_shader = nullptr;
    PfnDestroyShaderModule destroy_shader = nullptr;
    PfnCreateDescriptorSetLayout create_ds_layout = nullptr;
    PfnDestroyDescriptorSetLayout destroy_ds_layout = nullptr;
    PfnCreatePipelineLayout create_pipe_layout = nullptr;
    PfnDestroyPipelineLayout destroy_pipe_layout = nullptr;
    PfnCreatePipelineCache create_pipe_cache = nullptr;
    PfnDestroyPipelineCache destroy_pipe_cache = nullptr;
    PfnGetPipelineCacheData get_pipe_cache_data = nullptr;
    PfnCreateComputePipelines create_compute_pipelines = nullptr;
    PfnDestroyPipeline destroy_pipeline = nullptr;
    PfnCreateBuffer create_buffer = nullptr;
    PfnDestroyBuffer destroy_buffer = nullptr;
    PfnGetBufferMemoryRequirements get_buf_mem_req = nullptr;
    PfnAllocateMemory allocate_memory = nullptr;
    PfnFreeMemory free_memory = nullptr;
    PfnBindBufferMemory bind_buffer_memory = nullptr;
    PfnMapMemory map_memory = nullptr;
    PfnUnmapMemory unmap_memory = nullptr;
    PfnFlushMappedMemoryRanges flush_mem = nullptr;
    PfnInvalidateMappedMemoryRanges invalidate_mem = nullptr;
    PfnCreateDescriptorPool create_ds_pool = nullptr;
    PfnDestroyDescriptorPool destroy_ds_pool = nullptr;
    PfnAllocateDescriptorSets alloc_ds = nullptr;
    PfnUpdateDescriptorSets update_ds = nullptr;
    PfnCreateCommandPool create_cmd_pool = nullptr;
    PfnDestroyCommandPool destroy_cmd_pool = nullptr;
    PfnAllocateCommandBuffers alloc_cmd_bufs = nullptr;
    PfnFreeCommandBuffers free_cmd_bufs = nullptr;
    PfnBeginCommandBuffer begin_cmd = nullptr;
    PfnEndCommandBuffer end_cmd = nullptr;
    PfnResetCommandBuffer reset_cmd = nullptr;
    PfnCmdBindPipeline cmd_bind_pipeline = nullptr;
    PfnCmdBindDescriptorSets cmd_bind_ds = nullptr;
    PfnCmdPushConstants cmd_push_constants = nullptr;
    PfnCmdDispatch cmd_dispatch = nullptr;
    PfnCmdPipelineBarrier cmd_barrier = nullptr;
    PfnCreateFence create_fence = nullptr;
    PfnDestroyFence destroy_fence = nullptr;
    PfnWaitForFences wait_fences = nullptr;
    PfnResetFences reset_fences = nullptr;
    PfnQueueSubmit queue_submit = nullptr;
    PfnCreateQueryPool create_query_pool = nullptr;
    PfnDestroyQueryPool destroy_query_pool = nullptr;
    PfnCmdResetQueryPool cmd_reset_query_pool = nullptr;
    PfnCmdWriteTimestamp cmd_write_timestamp = nullptr;
    PfnGetQueryPoolResults get_query_results = nullptr;
    PfnGetAhbProperties get_ahb_props = nullptr;
    PfnGetMemoryFdProperties get_mem_fd_props = nullptr;
    PfnAhbAcquire ahb_acquire = nullptr;
    PfnAhbRelease ahb_release = nullptr;
    PfnAhbDescribe ahb_describe = nullptr;
    void* ahb_lib = nullptr;
    bool ahb_import_supported = false;
    bool ahb_dedicated_only = false;
    bool dmabuf_import_supported = false;
    bool dmabuf_dedicated_only = false;
    std::vector<ImportedAhbSlot> ahb_slots;
    std::vector<ImportedDmabufSlot> dmabuf_slots;
    uint64_t ahb_stamp = 0;
    uint64_t dmabuf_stamp = 0;
    VkBufferHandle bound_vid_input = 0;
    VkBufferHandle bound_vid_out_y = 0;
    uint64_t bound_vid_out_y_off = 0ULL;
    uint64_t bound_vid_out_y_range = 0ULL;
    VkBufferHandle bound_vid_out_uv = 0;
    uint64_t bound_vid_out_uv_off = 0ULL;
    uint64_t bound_vid_out_uv_range = 0ULL;
    VkBufferHandle bound_vid_sec_y = 0;
    uint64_t bound_vid_sec_y_off = 0ULL;
    uint64_t bound_vid_sec_y_range = 0ULL;
    VkBufferHandle bound_vid_sec_uv = 0;
    uint64_t bound_vid_sec_uv_off = 0ULL;
    uint64_t bound_vid_sec_uv_range = 0ULL;
    VkBufferHandle bound_vid_3a_stats = 0;
    VkBufferHandle bound_black_lsc_raw_buf = 0;
    uint64_t bound_black_lsc_raw_off = 0ULL;
    uint64_t bound_black_lsc_raw_range = 0ULL;

    VkCommandPoolHandle cmd_pool = 0;
    VkCommandBufferHandle cmd_buf = nullptr;
    VkFenceHandle fence = 0;
    VkQueryPoolHandle query_pool = 0;
    VkCommandPoolHandle video_cmd_pool = 0;
    VkCommandBufferHandle video_cmd_buf = nullptr;
    VkFenceHandle video_fence = 0;
    VkQueryPoolHandle video_query_pool = 0;
    VkPipelineCacheHandle pipeline_cache = 0;
    std::string pipeline_cache_path;
    std::vector<uint8_t> loaded_pipeline_cache_bytes;

    static std::string resolvePipelineCachePath() {
        if (allowWritableShaderOverride()) {
            if (const char* env_p = std::getenv("MINDONE_VK_CACHE_PATH"); env_p != nullptr) {
                if (env_p[0] == '\0' || std::strcmp(env_p, "0") == 0 ||
                    std::strcmp(env_p, "off") == 0) {
                    return {};
                }
                return std::string(env_p);
            }
        }
#if defined(__ANDROID__)
        return "/data/vendor/camera/mindone/vk_pipe.cache";
#else
        return {};
#endif
    }

    static std::vector<uint8_t> readPipelineCacheFile(const std::string& path) {
        if (path.empty()) {
            return {};
        }
        int flags = O_RDONLY | O_CLOEXEC;
#if defined(O_NOFOLLOW)
        flags |= O_NOFOLLOW;
#endif
        int fd = ::open(path.c_str(), flags);
        if (fd < 0) {
            return {};
        }
        struct stat st{};
        if (::fstat(fd, &st) != 0 || !S_ISREG(st.st_mode) || st.st_size < 16 ||
            static_cast<uint64_t>(st.st_size) > kMaxPipelineCacheBytes) {
            ::close(fd);
            return {};
        }
        std::vector<uint8_t> data(static_cast<size_t>(st.st_size));
        size_t got = 0U;
        while (got < data.size()) {
            ssize_t r = ::read(fd, data.data() + got, data.size() - got);
            if (r < 0) {
                if (errno == EINTR) {
                    continue;
                }
                ::close(fd);
                return {};
            }
            if (r == 0) {
                break;
            }
            got += static_cast<size_t>(r);
        }
        ::close(fd);
        if (got != data.size()) {
            return {};
        }
        return data;
    }

    void persistPipelineCache() {
        if (!device || !pipeline_cache || !get_pipe_cache_data || pipeline_cache_path.empty()) {
            return;
        }
        size_t sz = 0U;
        if (get_pipe_cache_data(device, pipeline_cache, &sz, nullptr) != 0 || sz < 16U ||
            sz > kMaxPipelineCacheBytes) {
            return;
        }
        std::vector<uint8_t> out(sz);
        if (get_pipe_cache_data(device, pipeline_cache, &sz, out.data()) != 0 || sz < 16U ||
            sz > out.size()) {
            return;
        }
        out.resize(sz);
        if (out == loaded_pipeline_cache_bytes) {
            return;
        }
        fs::path target(pipeline_cache_path);
        std::error_code ec;
        if (target.has_parent_path()) {
            fs::create_directories(target.parent_path(), ec);
        }
        static std::atomic<uint64_t> tmp_seq{0U};
        const uint64_t seq = tmp_seq.fetch_add(1U, std::memory_order_relaxed);
        std::string tmp_path = pipeline_cache_path + ".tmp." +
                               std::to_string(static_cast<long>(::getpid())) + "." +
                               std::to_string(seq);
        int flags = O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC;
#if defined(O_NOFOLLOW)
        flags |= O_NOFOLLOW;
#endif
        int fd = ::open(tmp_path.c_str(), flags, 0600);
        if (fd < 0) {
            return;
        }
        size_t written = 0U;
        bool ok = true;
        while (written < out.size()) {
            ssize_t w = ::write(fd, out.data() + written, out.size() - written);
            if (w < 0) {
                if (errno == EINTR) {
                    continue;
                }
                ok = false;
                break;
            }
            written += static_cast<size_t>(w);
        }
        if (ok && ::fsync(fd) != 0) {
            ok = false;
        }
        ::close(fd);
        if (!ok || ::rename(tmp_path.c_str(), pipeline_cache_path.c_str()) != 0) {
            ::unlink(tmp_path.c_str());
            return;
        }
        loaded_pipeline_cache_bytes = std::move(out);
    }

    std::array<VkShaderModuleHandle, 9> shader_modules{};

    VkDescriptorPoolHandle ds_pool = 0;
    VkDescriptorSetLayoutHandle dsl_black_lsc = 0;
    VkDescriptorSetLayoutHandle dsl_demosaic = 0;
    VkDescriptorSetLayoutHandle dsl_ltm_blur = 0;
    VkDescriptorSetLayoutHandle dsl_ccm_tonemap = 0;
    VkDescriptorSetLayoutHandle dsl_rl_deconv = 0;
    VkDescriptorSetLayoutHandle dsl_hdr_merge = 0;
    VkDescriptorSetLayoutHandle dsl_video_eis = 0;
    VkDescriptorSetLayoutHandle dsl_nv12_scale = 0;
    VkDescriptorSetLayoutHandle dsl_bokeh = 0;

    VkPipelineLayoutHandle pl_black_lsc = 0;
    VkPipelineLayoutHandle pl_demosaic = 0;
    VkPipelineLayoutHandle pl_ltm_blur = 0;
    VkPipelineLayoutHandle pl_ccm_tonemap = 0;
    VkPipelineLayoutHandle pl_rl_deconv = 0;
    VkPipelineLayoutHandle pl_hdr_merge = 0;
    VkPipelineLayoutHandle pl_video_eis = 0;
    VkPipelineLayoutHandle pl_nv12_scale = 0;
    VkPipelineLayoutHandle pl_bokeh = 0;

    std::array<VkPipelineHandle, 2> pipe_black_lsc{};
    std::array<VkPipelineHandle, 2> pipe_demosaic{};
    std::array<VkPipelineHandle, 6> pipe_ltm_blur{};
    std::array<VkPipelineHandle, 4> pipe_ccm_tonemap{};
    std::array<VkPipelineHandle, 6> pipe_rl_deconv{};
    std::array<VkPipelineHandle, 8> pipe_hdr_merge{};
    VkPipelineHandle pipe_hdr_merge_unpack_packed = 0;
    std::array<VkPipelineHandle, 4> pipe_video_eis_quad{};
    std::array<VkPipelineHandle, 4> pipe_video_eis_quad_dual{};
    std::array<VkPipelineHandle, 4> pipe_video_eis_ae1{};
    VkPipelineHandle pipe_video_eis_ae2 = 0;
    std::array<VkPipelineHandle, 2> pipe_video_eis_mhc{};
    std::array<VkPipelineHandle, 2> pipe_video_eis_mhc_dual{};
    std::array<VkPipelineHandle, 2> pipe_video_eis_bilin{};
    std::array<VkPipelineHandle, 2> pipe_video_eis_bilin_dual{};
    std::array<VkPipelineHandle, 4> pipe_video_eis_stats3a{};
    VkPipelineHandle pipe_nv12_scale = 0;
    std::array<VkPipelineHandle, 7> pipe_bokeh{};

    VkDescriptorSetHandle ds_black_lsc = 0;
    VkDescriptorSetHandle ds_demosaic = 0;
    VkDescriptorSetHandle ds_ltm_b2t = 0;
    VkDescriptorSetHandle ds_ltm_t2m = 0;
    VkDescriptorSetHandle ds_ltm_m2b = 0;
    VkDescriptorSetHandle ds_ltm_b2f = 0;
    VkDescriptorSetHandle ds_ltm_m2f = 0;
    VkDescriptorSetHandle ds_ltm_f2t = 0;
    VkDescriptorSetHandle ds_ccm_tonemap = 0;
    VkDescriptorSetHandle ds_rl_obs0 = 0;
    VkDescriptorSetHandle ds_rl_obs1 = 0;
    VkDescriptorSetHandle ds_rl_a0 = 0;
    VkDescriptorSetHandle ds_rl_a1 = 0;
    VkDescriptorSetHandle ds_rl_b0 = 0;
    VkDescriptorSetHandle ds_rl_b1 = 0;
    VkDescriptorSetHandle ds_rl_sharp = 0;
    VkDescriptorSetHandle ds_ltm_o2p = 0;
    VkDescriptorSetHandle ds_ltm_p2t = 0;
    VkDescriptorSetHandle ds_ltm_t2f = 0;
    VkDescriptorSetHandle ds_ltm_f2m = 0;
    VkDescriptorSetHandle ds_hdr_merge = 0;
    VkDescriptorSetHandle ds_video_eis = 0;
    VkDescriptorSetHandle ds_nv12_scale = 0;
    VkDescriptorSetHandle ds_bokeh = 0;

    GpuBuffer buf_raw_packed;
    GpuBuffer buf_lsc;
    GpuBuffer buf_plane;
    GpuBuffer buf_sat;
    GpuBuffer buf_cam_rgb;
    GpuBuffer buf_sdr_out;
    GpuBuffer buf_hdr_gain;
    GpuBuffer buf_rl_obs;
    GpuBuffer buf_final_rgba8;
    GpuBuffer buf_ds_sat_rgb;
    GpuBuffer buf_ds_base;
    GpuBuffer buf_ds_fine;
    GpuBuffer buf_ds_mid;
    GpuBuffer buf_ds_tmp;
    GpuBuffer buf_lut;
    GpuBuffer buf_tone_ubo;

    GpuBuffer buf_vid_raw;
    GpuBuffer buf_vid_lsc;
    GpuBuffer buf_vid_homog;
    GpuBuffer buf_vid_y;
    GpuBuffer buf_vid_uv;
    GpuBuffer buf_vid_ubo;
    GpuBuffer buf_vid_ae;
    GpuBuffer buf_vid_3a_stats;
    GpuBuffer buf_vid2_y;
    GpuBuffer buf_vid2_uv;
    GpuBuffer buf_nv12_scale_ubo;

    GpuBuffer buf_hdr_ref;
    GpuBuffer buf_hdr_alt;
    GpuBuffer buf_hdr_shifts;
    GpuBuffer buf_hdr_acc;
    GpuBuffer buf_hdr_raw_in;
    GpuBuffer buf_hdr_raw_out;
    GpuBuffer buf_hdr_pyr_ref;
    GpuBuffer buf_hdr_pyr_alt;
    GpuBuffer buf_hdr_basis;

    GpuBuffer buf_bokeh_img;
    GpuBuffer buf_bokeh_mask;
    GpuBuffer buf_bokeh_a;
    GpuBuffer buf_bokeh_b;

    bool device_funcs_loaded = false;
    std::atomic<bool> compute_ready{false};
    std::atomic<bool> hdr_ready{false};
    std::atomic<bool> video_ready{false};
    std::atomic<bool> nv12_scale_ready{false};
    std::atomic<bool> bokeh_ready{false};
    bool descriptors_dirty = true;
    bool video_descriptors_dirty = true;
    bool nv12_scale_descriptors_dirty = true;
    bool hdr_descriptors_dirty = true;
    bool bokeh_descriptors_dirty = true;
    VkBufferHandle bound_scale_src_y = 0;
    uint64_t bound_scale_src_y_off = 0ULL;
    uint64_t bound_scale_src_y_range = 0ULL;
    VkBufferHandle bound_scale_src_uv = 0;
    uint64_t bound_scale_src_uv_off = 0ULL;
    uint64_t bound_scale_src_uv_range = 0ULL;
    VkBufferHandle bound_scale_dst_y = 0;
    uint64_t bound_scale_dst_y_off = 0ULL;
    uint64_t bound_scale_dst_y_range = 0ULL;
    VkBufferHandle bound_scale_dst_uv = 0;
    uint64_t bound_scale_dst_uv_off = 0ULL;
    uint64_t bound_scale_dst_uv_range = 0ULL;
    bool vid_ae_initialized = false;
    uint32_t ae_frame_counter = 0U;
    float ae_last_ev_scale = 0.0f;
    uint64_t ae_vid_raw_token = 0ULL;
    uint64_t uploaded_vid_raw_token = 0ULL;
    uint64_t uploaded_vid_raw_bytes = 0ULL;
    VkBufferHandle uploaded_vid_raw_buf = 0;

    int32_t findMemoryType(uint32_t type_bits, uint32_t required, uint32_t preferred) const {
        for (uint32_t i = 0; i < mem_props.memoryTypeCount && i < 32U; ++i) {
            if ((type_bits & (1U << i)) != 0U) {
                uint32_t flags = mem_props.memoryTypes[i].propertyFlags;
                if ((flags & (required | preferred)) == (required | preferred)) {
                    return static_cast<int32_t>(i);
                }
            }
        }
        for (uint32_t i = 0; i < mem_props.memoryTypeCount && i < 32U; ++i) {
            if ((type_bits & (1U << i)) != 0U) {
                uint32_t flags = mem_props.memoryTypes[i].propertyFlags;
                if ((flags & required) == required) {
                    return static_cast<int32_t>(i);
                }
            }
        }
        return -1;
    }

    int32_t selectMemoryType(uint32_t type_bits, BufferAccess access) const {
        if (access == BufferAccess::DeviceOnly) {
            for (uint32_t i = 0; i < mem_props.memoryTypeCount && i < 32U; ++i) {
                if ((type_bits & (1U << i)) != 0U) {
                    uint32_t flags = mem_props.memoryTypes[i].propertyFlags;
                    if ((flags & kVkMemoryPropertyDeviceLocalBit) != 0U &&
                        (flags & kVkMemoryPropertyHostVisibleBit) == 0U) {
                        return static_cast<int32_t>(i);
                    }
                }
            }
            int32_t idx = findMemoryType(type_bits, kVkMemoryPropertyDeviceLocalBit, 0U);
            if (idx >= 0) return idx;
            return findMemoryType(type_bits, 0U, 0U);
        }
        if (access == BufferAccess::Readback) {
            int32_t idx = findMemoryType(
                type_bits, kVkMemoryPropertyHostVisibleBit | kVkMemoryPropertyHostCachedBit,
                kVkMemoryPropertyDeviceLocalBit | kVkMemoryPropertyHostCoherentBit);
            if (idx >= 0) return idx;
            idx = findMemoryType(type_bits,
                                 kVkMemoryPropertyHostVisibleBit | kVkMemoryPropertyHostCachedBit,
                                 kVkMemoryPropertyDeviceLocalBit);
            if (idx >= 0) return idx;
            idx = findMemoryType(type_bits,
                                 kVkMemoryPropertyHostVisibleBit | kVkMemoryPropertyHostCoherentBit,
                                 kVkMemoryPropertyDeviceLocalBit);
            if (idx >= 0) return idx;
            return findMemoryType(type_bits, kVkMemoryPropertyHostVisibleBit,
                                  kVkMemoryPropertyDeviceLocalBit);
        }
        int32_t idx = findMemoryType(
            type_bits, kVkMemoryPropertyHostVisibleBit | kVkMemoryPropertyHostCoherentBit,
            kVkMemoryPropertyDeviceLocalBit);
        if (idx >= 0) return idx;
        return findMemoryType(type_bits, kVkMemoryPropertyHostVisibleBit,
                              kVkMemoryPropertyDeviceLocalBit);
    }

    void destroyBuffer(GpuBuffer& gb) {
        if (device) {
            if (gb.mapped && gb.memory && unmap_memory) {
                unmap_memory(device, gb.memory);
            }
            if (gb.buffer && destroy_buffer) {
                destroy_buffer(device, gb.buffer, nullptr);
            }
            if (gb.memory && free_memory) {
                free_memory(device, gb.memory, nullptr);
            }
        }
        gb = {};
    }

    bool ensureBuffer(GpuBuffer& gb, uint64_t min_bytes, uint32_t usage, BufferAccess access,
                      bool* dirty_flag = nullptr) {
        uint64_t req_bytes = std::max<uint64_t>(min_bytes, 16ULL);
        bool access_ok = (gb.access == access) || (access == BufferAccess::DeviceOnly);
        if (gb.buffer != 0 && gb.size >= req_bytes && gb.usage == usage && access_ok) {
            return true;
        }
        destroyBuffer(gb);

        VkBufferCreateInfoRaw bci{};
        bci.sType = kVkStructureTypeBufferCreateInfo;
        bci.size = req_bytes;
        bci.usage = usage;
        bci.sharingMode = kVkSharingModeExclusive;

        VkBufferHandle buf = 0;
        if (create_buffer(device, &bci, nullptr, &buf) != 0 || buf == 0) {
            return false;
        }

        VkMemoryRequirementsRaw mreq{};
        get_buf_mem_req(device, buf, &mreq);
        int32_t mem_idx = selectMemoryType(mreq.memoryTypeBits, access);
        if (mem_idx < 0) {
            destroy_buffer(device, buf, nullptr);
            return false;
        }

        VkMemoryAllocateInfoRaw mai{};
        mai.sType = kVkStructureTypeMemoryAllocateInfo;
        mai.allocationSize = mreq.size;
        mai.memoryTypeIndex = static_cast<uint32_t>(mem_idx);

        VkDeviceMemoryHandle mem = 0;
        if (allocate_memory(device, &mai, nullptr, &mem) != 0 || mem == 0) {
            destroy_buffer(device, buf, nullptr);
            return false;
        }

        if (bind_buffer_memory(device, buf, mem, 0ULL) != 0) {
            free_memory(device, mem, nullptr);
            destroy_buffer(device, buf, nullptr);
            return false;
        }

        void* mapped = nullptr;
        if (access != BufferAccess::DeviceOnly) {
            if (map_memory(device, mem, 0ULL, kVkWholeSize, 0U, &mapped) != 0 || !mapped) {
                free_memory(device, mem, nullptr);
                destroy_buffer(device, buf, nullptr);
                return false;
            }
        }

        gb.buffer = buf;
        gb.memory = mem;
        gb.size = req_bytes;
        gb.usage = usage;
        gb.mem_props = mem_props.memoryTypes[mem_idx].propertyFlags;
        gb.access = access;
        gb.mapped = mapped;
        if (mapped && req_bytes <= 4096ULL) {
            std::memset(mapped, 0, static_cast<size_t>(req_bytes));
            flushBuffer(gb);
        }
        if (dirty_flag) {
            *dirty_flag = true;
        } else {
            descriptors_dirty = true;
        }
        return true;
    }

    TileWorkerPool& workerPool() {
        return TileWorkerPool::shared();
    }

    void parallelMemcpy(void* dst, const void* src, size_t bytes) {
        constexpr size_t kParallelCopyFloor = 256U * 1024U;
        if (bytes == 0U) {
            return;
        }
        if (bytes < kParallelCopyFloor) {
            std::memcpy(dst, src, bytes);
            return;
        }
        TileWorkerPool& pool = workerPool();
        if (pool.threadCount() <= 1U) {
            std::memcpy(dst, src, bytes);
            return;
        }
        const uint32_t chunks = std::min<uint32_t>(
            24U, std::max<uint32_t>(4U, static_cast<uint32_t>(bytes / (256U * 1024U))));
        const size_t chunk = ((bytes + chunks - 1U) / chunks + 63U) & ~static_cast<size_t>(63U);
        auto* out = static_cast<uint8_t*>(dst);
        const auto* in = static_cast<const uint8_t*>(src);
        pool.parallelFor(0U, chunks, 1U, [&](uint32_t l0, uint32_t l1, uint32_t) {
            for (uint32_t l = l0; l < l1; ++l) {
                const size_t off = static_cast<size_t>(l) * chunk;
                if (off >= bytes) {
                    continue;
                }
                std::memcpy(out + off, in + off, std::min(chunk, bytes - off));
            }
        });
    }

    void flushBuffer(const GpuBuffer& gb) const {
        flushBuffer(gb, gb.size);
    }

    void flushBuffer(const GpuBuffer& gb, uint64_t bytes) const {
        if (!gb.memory || !gb.mapped || gb.isCoherent() || !flush_mem) {
            return;
        }
        const uint64_t atom = std::max<uint64_t>(non_coherent_atom_size, 1ULL);
        uint64_t size = kVkWholeSize;
        if (bytes < gb.size) {
            const uint64_t aligned = ((bytes + atom - 1ULL) / atom) * atom;
            size = std::min(aligned, gb.size);
            if (size == 0ULL) {
                return;
            }
            if (size >= gb.size) {
                size = kVkWholeSize;
            }
        }
        VkMappedMemoryRangeRaw range{};
        range.sType = kVkStructureTypeMappedMemoryRange;
        range.memory = gb.memory;
        range.offset = 0ULL;
        range.size = size;
        flush_mem(device, 1U, &range);
    }

    void invalidateBuffer(const GpuBuffer& gb) const {
        if (!gb.memory || !gb.mapped || gb.isCoherent() || !invalidate_mem) {
            return;
        }
        VkMappedMemoryRangeRaw range{};
        range.sType = kVkStructureTypeMappedMemoryRange;
        range.memory = gb.memory;
        range.offset = 0ULL;
        range.size = kVkWholeSize;
        invalidate_mem(device, 1U, &range);
    }

    void loadAhbSymbols() {
        if (ahb_lib) {
            return;
        }
#if defined(__ANDROID__)
        static const std::array<const char*, 2> kAhbLibs = {
            "libnativewindow.so",
            "libandroid.so",
        };
        for (const char* cand : kAhbLibs) {
            void* handle = ::dlopen(cand, RTLD_NOW | RTLD_LOCAL);
            if (!handle) {
                continue;
            }
            auto acquire = reinterpret_cast<PfnAhbAcquire>(::dlsym(handle, "AHardwareBuffer_acquire"));
            auto release = reinterpret_cast<PfnAhbRelease>(::dlsym(handle, "AHardwareBuffer_release"));
            auto describe =
                reinterpret_cast<PfnAhbDescribe>(::dlsym(handle, "AHardwareBuffer_describe"));
            if (!acquire || !release || !describe) {
                ::dlclose(handle);
                continue;
            }
            ahb_lib = handle;
            ahb_acquire = acquire;
            ahb_release = release;
            ahb_describe = describe;
            return;
        }
#endif
    }

    int32_t selectAhbMemoryType(uint32_t type_bits) const {
        int32_t idx = findMemoryType(type_bits, kVkMemoryPropertyHostVisibleBit,
                                     kVkMemoryPropertyHostCoherentBit);
        if (idx >= 0) {
            return idx;
        }
        return findMemoryType(type_bits, 0U, 0U);
    }

    void destroyAhbSlotVulkan(ImportedAhbSlot& slot) {
        if (bound_vid_input != 0 && bound_vid_input == slot.buffer) {
            bound_vid_input = 0;
            video_descriptors_dirty = true;
        }
        if (device) {
            if (slot.mapped && slot.memory && unmap_memory) {
                unmap_memory(device, slot.memory);
            }
            if (slot.buffer && destroy_buffer) {
                destroy_buffer(device, slot.buffer, nullptr);
            }
            if (slot.memory && free_memory) {
                free_memory(device, slot.memory, nullptr);
            }
        }
        slot.mapped = nullptr;
        slot.map_attempted = false;
        slot.buffer = 0;
        slot.memory = 0;
        slot.mem_props = 0U;
    }

    void destroyAhbSlot(ImportedAhbSlot& slot) {
        destroyAhbSlotVulkan(slot);
        if (slot.ahb && ahb_release) {
            ahb_release(slot.ahb);
        }
        slot = {};
    }

    void waitVideoQueueIdle() const {
        if (video_has_dedicated_queue.load(std::memory_order_acquire) && video_queue &&
            queue_wait_idle) {
            queue_wait_idle(video_queue);
        } else if (device && device_wait_idle) {
            device_wait_idle(device);
        }
    }

    void releaseAhbSlots() {
        if (!ahb_slots.empty()) {
            waitVideoQueueIdle();
        }
        for (ImportedAhbSlot& slot : ahb_slots) {
            destroyAhbSlot(slot);
        }
        ahb_slots.clear();
        ahb_slots.reserve(kMaxImportedAhbSlots);
    }

    void destroyDmabufSlot(ImportedDmabufSlot& slot) {
        if (slot.buffer != 0 &&
            (bound_vid_input == slot.buffer || bound_vid_out_y == slot.buffer ||
             bound_vid_out_uv == slot.buffer || bound_vid_sec_y == slot.buffer ||
             bound_vid_sec_uv == slot.buffer)) {
            if (bound_vid_input == slot.buffer) {
                bound_vid_input = 0;
            }
            if (bound_vid_out_y == slot.buffer) {
                bound_vid_out_y = 0;
                bound_vid_out_y_off = 0ULL;
                bound_vid_out_y_range = 0ULL;
            }
            if (bound_vid_out_uv == slot.buffer) {
                bound_vid_out_uv = 0;
                bound_vid_out_uv_off = 0ULL;
                bound_vid_out_uv_range = 0ULL;
            }
            if (bound_vid_sec_y == slot.buffer) {
                bound_vid_sec_y = 0;
                bound_vid_sec_y_off = 0ULL;
                bound_vid_sec_y_range = 0ULL;
            }
            if (bound_vid_sec_uv == slot.buffer) {
                bound_vid_sec_uv = 0;
                bound_vid_sec_uv_off = 0ULL;
                bound_vid_sec_uv_range = 0ULL;
            }
            video_descriptors_dirty = true;
        }
        if (slot.buffer != 0 &&
            (bound_scale_src_y == slot.buffer || bound_scale_src_uv == slot.buffer ||
             bound_scale_dst_y == slot.buffer || bound_scale_dst_uv == slot.buffer)) {
            if (bound_scale_src_y == slot.buffer) {
                bound_scale_src_y = 0;
                bound_scale_src_y_off = 0ULL;
                bound_scale_src_y_range = 0ULL;
            }
            if (bound_scale_src_uv == slot.buffer) {
                bound_scale_src_uv = 0;
                bound_scale_src_uv_off = 0ULL;
                bound_scale_src_uv_range = 0ULL;
            }
            if (bound_scale_dst_y == slot.buffer) {
                bound_scale_dst_y = 0;
                bound_scale_dst_y_off = 0ULL;
                bound_scale_dst_y_range = 0ULL;
            }
            if (bound_scale_dst_uv == slot.buffer) {
                bound_scale_dst_uv = 0;
                bound_scale_dst_uv_off = 0ULL;
                bound_scale_dst_uv_range = 0ULL;
            }
            nv12_scale_descriptors_dirty = true;
        }
        if (device) {
            if (slot.buffer && destroy_buffer) {
                destroy_buffer(device, slot.buffer, nullptr);
            }
            if (slot.memory && free_memory) {
                free_memory(device, slot.memory, nullptr);
            }
        }
        slot = {};
    }

    bool dropDmabufSlot(uint64_t key) {
        if (key == 0ULL) {
            return false;
        }
        for (size_t i = 0; i < dmabuf_slots.size(); ++i) {
            if (dmabuf_slots[i].key == key) {
                waitVideoQueueIdle();
                destroyDmabufSlot(dmabuf_slots[i]);
                dmabuf_slots.erase(dmabuf_slots.begin() + static_cast<ptrdiff_t>(i));
                return true;
            }
        }
        return false;
    }

    void releaseDmabufSlots() {
        if (!dmabuf_slots.empty()) {
            waitVideoQueueIdle();
        }
        for (ImportedDmabufSlot& slot : dmabuf_slots) {
            destroyDmabufSlot(slot);
        }
        dmabuf_slots.clear();
        dmabuf_slots.reserve(kMaxImportedDmabufSlots);
    }

    void evictOldestDmabufSlot(uint64_t protected_key = 0ULL, uint64_t protected_key2 = 0ULL) {
        if (dmabuf_slots.empty()) {
            return;
        }
        size_t oldest = dmabuf_slots.size();
        for (size_t i = 0; i < dmabuf_slots.size(); ++i) {
            if ((protected_key != 0ULL && dmabuf_slots[i].key == protected_key) ||
                (protected_key2 != 0ULL && dmabuf_slots[i].key == protected_key2)) {
                continue;
            }
            if (oldest == dmabuf_slots.size() ||
                dmabuf_slots[i].stamp < dmabuf_slots[oldest].stamp) {
                oldest = i;
            }
        }
        if (oldest >= dmabuf_slots.size()) {
            return;
        }
        waitVideoQueueIdle();
        destroyDmabufSlot(dmabuf_slots[oldest]);
        dmabuf_slots.erase(dmabuf_slots.begin() + static_cast<ptrdiff_t>(oldest));
    }

    ImportedDmabufSlot* importDmabuf(uint64_t key, int dmabuf_fd, uint64_t buf_size,
                                     uint64_t req_bytes, uint64_t protected_key = 0ULL,
                                     uint64_t protected_key2 = 0ULL) {
        if (!dmabuf_import_supported || key == 0ULL || dmabuf_fd < 0 || req_bytes == 0ULL ||
            buf_size < req_bytes || !device || !get_mem_fd_props) {
            return nullptr;
        }
        if (dmabuf_slots.capacity() < kMaxImportedDmabufSlots) {
            dmabuf_slots.reserve(kMaxImportedDmabufSlots);
        }
        ImportedDmabufSlot* existing = nullptr;
        for (ImportedDmabufSlot& slot : dmabuf_slots) {
            if (slot.key != key) {
                continue;
            }
            if (slot.req_bytes == req_bytes) {
                slot.stamp = ++dmabuf_stamp;
                return &slot;
            }
            existing = &slot;
            break;
        }

        VkMemoryFdPropertiesKhrRaw fd_props{};
        fd_props.sType = kVkStructureTypeMemoryFdPropertiesKhr;
        if (get_mem_fd_props(device, kVkExternalMemoryHandleTypeDmabufBitExt, dmabuf_fd,
                             &fd_props) != 0 ||
            fd_props.memoryTypeBits == 0U) {
            return nullptr;
        }

        VkExternalMemoryBufferCreateInfoRaw ext{};
        ext.sType = kVkStructureTypeExternalMemoryBufferCreateInfo;
        ext.handleTypes = kVkExternalMemoryHandleTypeDmabufBitExt;

        VkBufferCreateInfoRaw bci{};
        bci.sType = kVkStructureTypeBufferCreateInfo;
        bci.pNext = &ext;
        bci.size = req_bytes;
        bci.usage = kVkBufferUsageStorageBufferBit;
        bci.sharingMode = kVkSharingModeExclusive;

        VkBufferHandle buf = 0;
        if (create_buffer(device, &bci, nullptr, &buf) != 0 || buf == 0) {
            return nullptr;
        }

        VkMemoryRequirementsRaw mreq{};
        get_buf_mem_req(device, buf, &mreq);
        const uint32_t common_bits = fd_props.memoryTypeBits & mreq.memoryTypeBits;
        const int32_t mem_idx = selectAhbMemoryType(common_bits);
        const uint64_t alloc_size = std::max(mreq.size, req_bytes);
        if (common_bits == 0U || mem_idx < 0 || alloc_size > buf_size) {
            destroy_buffer(device, buf, nullptr);
            return nullptr;
        }

#if defined(F_DUPFD_CLOEXEC)
        int import_fd = ::fcntl(dmabuf_fd, F_DUPFD_CLOEXEC, 0);
#else
        int import_fd = ::dup(dmabuf_fd);
#endif
        if (import_fd < 0) {
            destroy_buffer(device, buf, nullptr);
            return nullptr;
        }

        VkMemoryDedicatedAllocateInfoRaw dedicated{};
        dedicated.sType = kVkStructureTypeMemoryDedicatedAllocateInfo;
        dedicated.buffer = buf;

        VkImportMemoryFdInfoKhrRaw import_info{};
        import_info.sType = kVkStructureTypeImportMemoryFdInfoKhr;
        import_info.pNext = dmabuf_dedicated_only ? static_cast<const void*>(&dedicated) : nullptr;
        import_info.handleType = kVkExternalMemoryHandleTypeDmabufBitExt;
        import_info.fd = import_fd;

        VkMemoryAllocateInfoRaw mai{};
        mai.sType = kVkStructureTypeMemoryAllocateInfo;
        mai.pNext = &import_info;
        mai.allocationSize = alloc_size;
        mai.memoryTypeIndex = static_cast<uint32_t>(mem_idx);

        VkDeviceMemoryHandle mem = 0;
        if (allocate_memory(device, &mai, nullptr, &mem) != 0 || mem == 0) {
            ::close(import_fd);
            destroy_buffer(device, buf, nullptr);
            return nullptr;
        }
        if (bind_buffer_memory(device, buf, mem, 0ULL) != 0) {
            free_memory(device, mem, nullptr);
            destroy_buffer(device, buf, nullptr);
            return nullptr;
        }

        if (existing) {
            waitVideoQueueIdle();
            destroyDmabufSlot(*existing);
            existing->key = key;
            existing->req_bytes = req_bytes;
            existing->alloc_size = alloc_size;
            existing->buffer = buf;
            existing->memory = mem;
            existing->stamp = ++dmabuf_stamp;
            return existing;
        }

        if (dmabuf_slots.size() >= kMaxImportedDmabufSlots) {
            evictOldestDmabufSlot(protected_key, protected_key2);
        }
        ImportedDmabufSlot slot{};
        slot.key = key;
        slot.req_bytes = req_bytes;
        slot.alloc_size = alloc_size;
        slot.buffer = buf;
        slot.memory = mem;
        slot.stamp = ++dmabuf_stamp;
        dmabuf_slots.push_back(slot);
        return &dmabuf_slots.back();
    }

    bool dropAhbSlot(AHardwareBuffer* ahb) {
        bool found = false;
        for (const ImportedAhbSlot& slot : ahb_slots) {
            if (slot.ahb == ahb) {
                found = true;
                break;
            }
        }
        if (!found) {
            return false;
        }
        waitVideoQueueIdle();
        for (size_t i = ahb_slots.size(); i > 0U; --i) {
            const size_t idx = i - 1U;
            if (ahb_slots[idx].ahb != ahb) {
                continue;
            }
            destroyAhbSlot(ahb_slots[idx]);
            ahb_slots.erase(ahb_slots.begin() + static_cast<ptrdiff_t>(idx));
        }
        return true;
    }

    void evictOldestAhbSlot() {
        if (ahb_slots.empty()) {
            return;
        }
        size_t oldest = 0;
        for (size_t i = 1; i < ahb_slots.size(); ++i) {
            if (ahb_slots[i].stamp < ahb_slots[oldest].stamp) {
                oldest = i;
            }
        }
        waitVideoQueueIdle();
        destroyAhbSlot(ahb_slots[oldest]);
        ahb_slots.erase(ahb_slots.begin() + static_cast<ptrdiff_t>(oldest));
    }

    ImportedAhbSlot* importAhb(AHardwareBuffer* ahb, uint64_t req_bytes,
                               bool* out_newly_imported) {
        if (out_newly_imported) {
            *out_newly_imported = false;
        }
        if (!ahb_import_supported || !ahb || req_bytes == 0ULL || !device || !get_ahb_props ||
            !ahb_acquire || !ahb_release || !ahb_describe) {
            return nullptr;
        }
        if (ahb_slots.capacity() < kMaxImportedAhbSlots) {
            ahb_slots.reserve(kMaxImportedAhbSlots);
        }
        ImportedAhbSlot* existing = nullptr;
        for (ImportedAhbSlot& slot : ahb_slots) {
            if (slot.ahb != ahb) {
                continue;
            }
            if (slot.req_bytes == req_bytes) {
                slot.stamp = ++ahb_stamp;
                return &slot;
            }
            existing = &slot;
            break;
        }

        AHardwareBufferDescRaw desc{};
        ahb_describe(ahb, &desc);
        if (desc.format != kAhbFormatBlob || desc.height != 1U || desc.layers != 1U ||
            (desc.usage & kAhbUsageGpuDataBuffer) == 0ULL ||
            static_cast<uint64_t>(desc.width) < req_bytes) {
            return nullptr;
        }

        VkAndroidHardwareBufferPropertiesRaw props{};
        props.sType = kVkStructureTypeAndroidHardwareBufferPropertiesAndroid;
        if (get_ahb_props(device, ahb, &props) != 0 || props.memoryTypeBits == 0U ||
            props.allocationSize < req_bytes) {
            return nullptr;
        }

        VkExternalMemoryBufferCreateInfoRaw ext{};
        ext.sType = kVkStructureTypeExternalMemoryBufferCreateInfo;
        ext.handleTypes = kVkExternalMemoryHandleTypeAndroidHardwareBufferBit;

        VkBufferCreateInfoRaw bci{};
        bci.sType = kVkStructureTypeBufferCreateInfo;
        bci.pNext = &ext;
        bci.size = req_bytes;
        bci.usage = kVkBufferUsageStorageBufferBit;
        bci.sharingMode = kVkSharingModeExclusive;

        VkBufferHandle buf = 0;
        if (create_buffer(device, &bci, nullptr, &buf) != 0 || buf == 0) {
            return nullptr;
        }

        VkMemoryRequirementsRaw mreq{};
        get_buf_mem_req(device, buf, &mreq);
        const uint32_t common_bits = props.memoryTypeBits & mreq.memoryTypeBits;
        const int32_t mem_idx = selectAhbMemoryType(common_bits);
        if (common_bits == 0U || mem_idx < 0 || mreq.size > props.allocationSize) {
            destroy_buffer(device, buf, nullptr);
            return nullptr;
        }

        VkMemoryDedicatedAllocateInfoRaw dedicated{};
        dedicated.sType = kVkStructureTypeMemoryDedicatedAllocateInfo;
        dedicated.buffer = buf;

        VkImportAndroidHardwareBufferInfoRaw import_info{};
        import_info.sType = kVkStructureTypeImportAndroidHardwareBufferInfoAndroid;
        import_info.pNext = ahb_dedicated_only ? static_cast<const void*>(&dedicated) : nullptr;
        import_info.buffer = ahb;

        VkMemoryAllocateInfoRaw mai{};
        mai.sType = kVkStructureTypeMemoryAllocateInfo;
        mai.pNext = &import_info;
        mai.allocationSize = props.allocationSize;
        mai.memoryTypeIndex = static_cast<uint32_t>(mem_idx);

        VkDeviceMemoryHandle mem = 0;
        if (allocate_memory(device, &mai, nullptr, &mem) != 0 || mem == 0) {
            destroy_buffer(device, buf, nullptr);
            return nullptr;
        }
        if (bind_buffer_memory(device, buf, mem, 0ULL) != 0) {
            free_memory(device, mem, nullptr);
            destroy_buffer(device, buf, nullptr);
            return nullptr;
        }

        if (existing) {
            if (device_wait_idle) {
                device_wait_idle(device);
            }
            destroyAhbSlotVulkan(*existing);
            existing->req_bytes = req_bytes;
            existing->alloc_size = props.allocationSize;
            existing->buffer = buf;
            existing->memory = mem;
            existing->mem_props = mem_props.memoryTypes[mem_idx].propertyFlags;
            existing->stamp = ++ahb_stamp;
            if (out_newly_imported) {
                *out_newly_imported = true;
            }
            return existing;
        }

        if (ahb_slots.size() >= kMaxImportedAhbSlots) {
            evictOldestAhbSlot();
        }

        ImportedAhbSlot slot;
        slot.ahb = ahb;
        slot.req_bytes = req_bytes;
        slot.alloc_size = props.allocationSize;
        slot.buffer = buf;
        slot.memory = mem;
        slot.mem_props = mem_props.memoryTypes[mem_idx].propertyFlags;
        slot.stamp = ++ahb_stamp;
        ahb_slots.push_back(slot);
        ahb_acquire(ahb);
        if (out_newly_imported) {
            *out_newly_imported = true;
        }
        return &ahb_slots.back();
    }

    const uint16_t* mapAhbSlotForHostRead(ImportedAhbSlot& slot) {
        if (!slot.mapped && !slot.map_attempted) {
            slot.map_attempted = true;
            if (device && map_memory && slot.memory != 0 &&
                (slot.mem_props & kVkMemoryPropertyHostVisibleBit) != 0U) {
                void* ptr = nullptr;
                if (map_memory(device, slot.memory, 0ULL, kVkWholeSize, 0U, &ptr) != 0) {
                    ptr = nullptr;
                }
                slot.mapped = ptr;
            }
        }
        if (!slot.mapped) {
            return nullptr;
        }
        if (!slot.isCoherent() && invalidate_mem) {
            VkMappedMemoryRangeRaw range{};
            range.sType = kVkStructureTypeMappedMemoryRange;
            range.memory = slot.memory;
            range.offset = 0ULL;
            range.size = kVkWholeSize;
            invalidate_mem(device, 1U, &range);
        }
        return static_cast<const uint16_t*>(slot.mapped);
    }

    void releaseBokehBuffers() {
        destroyBuffer(buf_bokeh_img);
        destroyBuffer(buf_bokeh_mask);
        destroyBuffer(buf_bokeh_a);
        destroyBuffer(buf_bokeh_b);
        bokeh_descriptors_dirty = true;
    }

    void releaseIspBuffers() {
        destroyBuffer(buf_raw_packed);
        destroyBuffer(buf_lsc);
        destroyBuffer(buf_plane);
        destroyBuffer(buf_sat);
        destroyBuffer(buf_cam_rgb);
        destroyBuffer(buf_sdr_out);
        destroyBuffer(buf_hdr_gain);
        destroyBuffer(buf_rl_obs);
        destroyBuffer(buf_final_rgba8);
        destroyBuffer(buf_ds_sat_rgb);
        destroyBuffer(buf_ds_base);
        destroyBuffer(buf_ds_fine);
        destroyBuffer(buf_ds_mid);
        destroyBuffer(buf_ds_tmp);
        destroyBuffer(buf_lut);
        destroyBuffer(buf_tone_ubo);
        releaseBokehBuffers();
        descriptors_dirty = true;
    }

    void releaseVideoBuffers() {
        destroyBuffer(buf_vid_raw);
        destroyBuffer(buf_vid_lsc);
        destroyBuffer(buf_vid_homog);
        destroyBuffer(buf_vid_y);
        destroyBuffer(buf_vid_uv);
        destroyBuffer(buf_vid_ubo);
        destroyBuffer(buf_vid_ae);
        destroyBuffer(buf_vid_3a_stats);
        destroyBuffer(buf_vid2_y);
        destroyBuffer(buf_vid2_uv);
        destroyBuffer(buf_nv12_scale_ubo);
        cached_vid_lsc.clear();
        cached_vid_lsc.shrink_to_fit();
        cached_vid_lsc_gen = 0ULL;
        cached_vid_lsc_grid_w = 0U;
        cached_vid_lsc_grid_h = 0U;
        cached_vid_lsc_clamp = -1.0f;
        bound_vid_input = 0;
        bound_vid_out_y = 0;
        bound_vid_out_y_off = 0ULL;
        bound_vid_out_y_range = 0ULL;
        bound_vid_out_uv = 0;
        bound_vid_out_uv_off = 0ULL;
        bound_vid_out_uv_range = 0ULL;
        bound_vid_sec_y = 0;
        bound_vid_sec_y_off = 0ULL;
        bound_vid_sec_y_range = 0ULL;
        bound_vid_sec_uv = 0;
        bound_vid_sec_uv_off = 0ULL;
        bound_vid_sec_uv_range = 0ULL;
        bound_vid_3a_stats = 0;
        bound_scale_src_y = 0;
        bound_scale_src_y_off = 0ULL;
        bound_scale_src_y_range = 0ULL;
        bound_scale_src_uv = 0;
        bound_scale_src_uv_off = 0ULL;
        bound_scale_src_uv_range = 0ULL;
        bound_scale_dst_y = 0;
        bound_scale_dst_y_off = 0ULL;
        bound_scale_dst_y_range = 0ULL;
        bound_scale_dst_uv = 0;
        bound_scale_dst_uv_off = 0ULL;
        bound_scale_dst_uv_range = 0ULL;
        video_descriptors_dirty = true;
        nv12_scale_descriptors_dirty = true;
        vid_ae_initialized = false;
        ae_frame_counter = 0U;
        ae_last_ev_scale = 0.0f;
        ae_vid_raw_token = 0ULL;
        uploaded_vid_raw_token = 0ULL;
        uploaded_vid_raw_bytes = 0ULL;
        uploaded_vid_raw_buf = 0;
    }

    void releaseHdrBuffers() {
        destroyBuffer(buf_hdr_ref);
        destroyBuffer(buf_hdr_alt);
        destroyBuffer(buf_hdr_shifts);
        destroyBuffer(buf_hdr_acc);
        destroyBuffer(buf_hdr_raw_in);
        destroyBuffer(buf_hdr_raw_out);
        destroyBuffer(buf_hdr_pyr_ref);
        destroyBuffer(buf_hdr_pyr_alt);
        destroyBuffer(buf_hdr_basis);
        hdr_descriptors_dirty = true;
    }

    void releaseBuffers() {
        releaseIspBuffers();
        releaseVideoBuffers();
        releaseHdrBuffers();
        releaseBokehBuffers();
    }

    void releasePipelines() {
        if (device) {
            auto destroyPipe = [&](VkPipelineHandle& p) {
                if (p && destroy_pipeline) {
                    destroy_pipeline(device, p, nullptr);
                }
                p = 0;
            };
            for (auto& p : pipe_black_lsc) destroyPipe(p);
            for (auto& p : pipe_demosaic) destroyPipe(p);
            for (auto& p : pipe_ltm_blur) destroyPipe(p);
            for (auto& p : pipe_ccm_tonemap) destroyPipe(p);
            for (auto& p : pipe_rl_deconv) destroyPipe(p);
            for (auto& p : pipe_hdr_merge) destroyPipe(p);
            destroyPipe(pipe_hdr_merge_unpack_packed);
            for (auto& p : pipe_video_eis_quad) destroyPipe(p);
            for (auto& p : pipe_video_eis_quad_dual) destroyPipe(p);
            for (auto& p : pipe_video_eis_ae1) destroyPipe(p);
            destroyPipe(pipe_video_eis_ae2);
            for (auto& p : pipe_video_eis_mhc) destroyPipe(p);
            for (auto& p : pipe_video_eis_mhc_dual) destroyPipe(p);
            for (auto& p : pipe_video_eis_bilin) destroyPipe(p);
            for (auto& p : pipe_video_eis_bilin_dual) destroyPipe(p);
            for (auto& p : pipe_video_eis_stats3a) destroyPipe(p);
            destroyPipe(pipe_nv12_scale);
            for (auto& p : pipe_bokeh) destroyPipe(p);

            if (pl_black_lsc && destroy_pipe_layout) {
                destroy_pipe_layout(device, pl_black_lsc, nullptr);
            }
            if (pl_demosaic && destroy_pipe_layout) {
                destroy_pipe_layout(device, pl_demosaic, nullptr);
            }
            if (pl_ltm_blur && destroy_pipe_layout) {
                destroy_pipe_layout(device, pl_ltm_blur, nullptr);
            }
            if (pl_ccm_tonemap && destroy_pipe_layout) {
                destroy_pipe_layout(device, pl_ccm_tonemap, nullptr);
            }
            if (pl_rl_deconv && destroy_pipe_layout) {
                destroy_pipe_layout(device, pl_rl_deconv, nullptr);
            }
            if (pl_hdr_merge && destroy_pipe_layout) {
                destroy_pipe_layout(device, pl_hdr_merge, nullptr);
            }
            if (pl_video_eis && destroy_pipe_layout) {
                destroy_pipe_layout(device, pl_video_eis, nullptr);
            }
            if (pl_nv12_scale && destroy_pipe_layout) {
                destroy_pipe_layout(device, pl_nv12_scale, nullptr);
            }
            if (pl_bokeh && destroy_pipe_layout) {
                destroy_pipe_layout(device, pl_bokeh, nullptr);
            }

            if (dsl_black_lsc && destroy_ds_layout) {
                destroy_ds_layout(device, dsl_black_lsc, nullptr);
            }
            if (dsl_demosaic && destroy_ds_layout) {
                destroy_ds_layout(device, dsl_demosaic, nullptr);
            }
            if (dsl_ltm_blur && destroy_ds_layout) {
                destroy_ds_layout(device, dsl_ltm_blur, nullptr);
            }
            if (dsl_ccm_tonemap && destroy_ds_layout) {
                destroy_ds_layout(device, dsl_ccm_tonemap, nullptr);
            }
            if (dsl_rl_deconv && destroy_ds_layout) {
                destroy_ds_layout(device, dsl_rl_deconv, nullptr);
            }
            if (dsl_hdr_merge && destroy_ds_layout) {
                destroy_ds_layout(device, dsl_hdr_merge, nullptr);
            }
            if (dsl_video_eis && destroy_ds_layout) {
                destroy_ds_layout(device, dsl_video_eis, nullptr);
            }
            if (dsl_nv12_scale && destroy_ds_layout) {
                destroy_ds_layout(device, dsl_nv12_scale, nullptr);
            }
            if (dsl_bokeh && destroy_ds_layout) {
                destroy_ds_layout(device, dsl_bokeh, nullptr);
            }

            if (ds_pool && destroy_ds_pool) destroy_ds_pool(device, ds_pool, nullptr);
        }
        pipe_black_lsc.fill(0);
        pipe_demosaic.fill(0);
        pipe_ltm_blur.fill(0);
        pipe_ccm_tonemap.fill(0);
        pipe_rl_deconv.fill(0);
        pipe_hdr_merge.fill(0);
        pipe_hdr_merge_unpack_packed = 0;
        pipe_video_eis_quad.fill(0);
        pipe_video_eis_quad_dual.fill(0);
        pipe_video_eis_ae1.fill(0);
        pipe_video_eis_ae2 = 0;
        pipe_video_eis_mhc.fill(0);
        pipe_video_eis_mhc_dual.fill(0);
        pipe_video_eis_bilin.fill(0);
        pipe_video_eis_bilin_dual.fill(0);
        pipe_video_eis_stats3a.fill(0);
        pipe_nv12_scale = 0;
        pipe_bokeh.fill(0);
        pl_black_lsc = 0;
        pl_demosaic = 0;
        pl_ltm_blur = 0;
        pl_ccm_tonemap = 0;
        pl_rl_deconv = 0;
        pl_hdr_merge = 0;
        pl_video_eis = 0;
        pl_nv12_scale = 0;
        pl_bokeh = 0;
        dsl_black_lsc = 0;
        dsl_demosaic = 0;
        dsl_ltm_blur = 0;
        dsl_ccm_tonemap = 0;
        dsl_rl_deconv = 0;
        dsl_hdr_merge = 0;
        dsl_video_eis = 0;
        dsl_nv12_scale = 0;
        dsl_bokeh = 0;
        ds_pool = 0;
        ds_black_lsc = 0;
        ds_demosaic = 0;
        ds_ltm_b2t = 0;
        ds_ltm_t2m = 0;
        ds_ltm_m2b = 0;
        ds_ltm_b2f = 0;
        ds_ltm_m2f = 0;
        ds_ltm_f2t = 0;
        ds_ltm_o2p = 0;
        ds_ltm_p2t = 0;
        ds_ltm_t2f = 0;
        ds_ltm_f2m = 0;
        ds_ccm_tonemap = 0;
        ds_rl_obs0 = 0;
        ds_rl_obs1 = 0;
        ds_rl_a0 = 0;
        ds_rl_a1 = 0;
        ds_rl_b0 = 0;
        ds_rl_b1 = 0;
        ds_rl_sharp = 0;
        ds_hdr_merge = 0;
        ds_video_eis = 0;
        ds_nv12_scale = 0;
        ds_bokeh = 0;
        bound_vid_input = 0;
        bound_vid_out_y = 0;
        bound_vid_out_y_off = 0ULL;
        bound_vid_out_y_range = 0ULL;
        bound_vid_out_uv = 0;
        bound_vid_out_uv_off = 0ULL;
        bound_vid_out_uv_range = 0ULL;
        bound_vid_sec_y = 0;
        bound_vid_sec_y_off = 0ULL;
        bound_vid_sec_y_range = 0ULL;
        bound_vid_sec_uv = 0;
        bound_vid_sec_uv_off = 0ULL;
        bound_vid_sec_uv_range = 0ULL;
        bound_vid_3a_stats = 0;
        bound_scale_src_y = 0;
        bound_scale_src_y_off = 0ULL;
        bound_scale_src_y_range = 0ULL;
        bound_scale_src_uv = 0;
        bound_scale_src_uv_off = 0ULL;
        bound_scale_src_uv_range = 0ULL;
        bound_scale_dst_y = 0;
        bound_scale_dst_y_off = 0ULL;
        bound_scale_dst_y_range = 0ULL;
        bound_scale_dst_uv = 0;
        bound_scale_dst_uv_off = 0ULL;
        bound_scale_dst_uv_range = 0ULL;
        bound_black_lsc_raw_buf = 0;
        bound_black_lsc_raw_off = 0ULL;
        bound_black_lsc_raw_range = 0ULL;
        compute_ready = false;
        hdr_ready = false;
        video_ready = false;
        nv12_scale_ready = false;
        bokeh_ready = false;
        descriptors_dirty = true;
        video_descriptors_dirty = true;
        nv12_scale_descriptors_dirty = true;
        hdr_descriptors_dirty = true;
        bokeh_descriptors_dirty = true;
    }

    void releaseShaders() {
        if (device && destroy_shader) {
            for (VkShaderModuleHandle& mod : shader_modules) {
                if (mod != 0) {
                    destroy_shader(device, mod, nullptr);
                    mod = 0;
                }
            }
        } else {
            shader_modules.fill(0);
        }
    }

    bool buildComputePipelines() {
        if (device && device_wait_idle) {
            device_wait_idle(device);
        }
        releasePipelines();
        if (!device || !device_funcs_loaded) {
            return false;
        }
        const bool has_isp = shader_modules[0] != 0 && shader_modules[1] != 0 &&
                             shader_modules[2] != 0 && shader_modules[3] != 0 &&
                             shader_modules[4] != 0;
        const bool has_hdr = shader_modules[5] != 0;
        const bool has_video = shader_modules[6] != 0;
        const bool has_nv12_scale = shader_modules[7] != 0;
        const bool has_bokeh = shader_modules[8] != 0;
        if (!has_isp && !has_hdr && !has_video && !has_bokeh) {
            return false;
        }

        auto makeLayout = [&](const std::vector<VkDescriptorSetLayoutBindingRaw>& bindings,
                              uint32_t push_bytes, VkDescriptorSetLayoutHandle* out_dsl,
                              VkPipelineLayoutHandle* out_pl) -> bool {
            VkDescriptorSetLayoutCreateInfoRaw dci{};
            dci.sType = kVkStructureTypeDescriptorSetLayoutCreateInfo;
            dci.bindingCount = static_cast<uint32_t>(bindings.size());
            dci.pBindings = bindings.data();
            if (create_ds_layout(device, &dci, nullptr, out_dsl) != 0 || *out_dsl == 0) {
                return false;
            }
            VkPushConstantRangeRaw pcr{};
            pcr.stageFlags = kVkShaderStageComputeBit;
            pcr.offset = 0U;
            pcr.size = push_bytes;

            VkPipelineLayoutCreateInfoRaw plci{};
            plci.sType = kVkStructureTypePipelineLayoutCreateInfo;
            plci.setLayoutCount = 1U;
            plci.pSetLayouts = out_dsl;
            plci.pushConstantRangeCount = push_bytes > 0U ? 1U : 0U;
            plci.pPushConstantRanges = push_bytes > 0U ? &pcr : nullptr;
            if (create_pipe_layout(device, &plci, nullptr, out_pl) != 0 || *out_pl == 0) {
                if (*out_dsl != 0 && destroy_ds_layout) {
                    destroy_ds_layout(device, *out_dsl, nullptr);
                    *out_dsl = 0;
                }
                return false;
            }
            return true;
        };

        auto makeSpecialized = [&](VkPipelineLayoutHandle pl, VkShaderModuleHandle mod,
                                   const VkSpecializationInfoRaw* spec,
                                   VkPipelineHandle* out_pipe) -> bool {
            VkComputePipelineCreateInfoRaw cpci{};
            cpci.sType = kVkStructureTypeComputePipelineCreateInfo;
            cpci.stage.sType = kVkStructureTypePipelineShaderStageCreateInfo;
            cpci.stage.stage = kVkShaderStageComputeBit;
            cpci.stage.module = mod;
            cpci.stage.pName = "main";
            cpci.stage.pSpecializationInfo = spec;
            cpci.layout = pl;
            cpci.basePipelineHandle = 0;
            cpci.basePipelineIndex = -1;
            return create_compute_pipelines(device, pipeline_cache, 1U, &cpci, nullptr, out_pipe) == 0 &&
                   *out_pipe != 0;
        };

        auto makeSpecializedU32 = [&](VkPipelineLayoutHandle pl, VkShaderModuleHandle mod,
                                      uint32_t mode_val, VkPipelineHandle* out_pipe) -> bool {
            VkSpecializationMapEntryRaw entry{0U, 0U, sizeof(uint32_t)};
            VkSpecializationInfoRaw info{1U, &entry, sizeof(uint32_t), &mode_val};
            return makeSpecialized(pl, mod, &info, out_pipe);
        };

        auto makePipeline = [&](const std::vector<VkDescriptorSetLayoutBindingRaw>& bindings,
                                uint32_t push_bytes, VkShaderModuleHandle mod,
                                VkDescriptorSetLayoutHandle* out_dsl,
                                VkPipelineLayoutHandle* out_pl,
                                VkPipelineHandle* out_pipe) -> bool {
            if (!makeLayout(bindings, push_bytes, out_dsl, out_pl)) {
                return false;
            }
            if (!makeSpecialized(*out_pl, mod, nullptr, out_pipe)) {
                if (*out_pl != 0 && destroy_pipe_layout) {
                    destroy_pipe_layout(device, *out_pl, nullptr);
                    *out_pl = 0;
                }
                if (*out_dsl != 0 && destroy_ds_layout) {
                    destroy_ds_layout(device, *out_dsl, nullptr);
                    *out_dsl = 0;
                }
                return false;
            }
            return true;
        };

        auto ssbo = [](uint32_t b) -> VkDescriptorSetLayoutBindingRaw {
            return {b, kVkDescriptorTypeStorageBuffer, 1U, kVkShaderStageComputeBit, nullptr};
        };
        auto ubo = [](uint32_t b) -> VkDescriptorSetLayoutBindingRaw {
            return {b, kVkDescriptorTypeUniformBuffer, 1U, kVkShaderStageComputeBit, nullptr};
        };

        std::array<VkDescriptorPoolSizeRaw, 2> pool_sizes = {{
            {kVkDescriptorTypeStorageBuffer, 288U},
            {kVkDescriptorTypeUniformBuffer, 24U},
        }};
        VkDescriptorPoolCreateInfoRaw dpci{};
        dpci.sType = kVkStructureTypeDescriptorPoolCreateInfo;
        dpci.maxSets = 56U;
        dpci.poolSizeCount = static_cast<uint32_t>(pool_sizes.size());
        dpci.pPoolSizes = pool_sizes.data();
        if (create_ds_pool(device, &dpci, nullptr, &ds_pool) != 0 || ds_pool == 0) {
            releasePipelines();
            return false;
        }

        if (has_isp) {
            bool isp_ok =
                makeLayout({ssbo(0), ssbo(1), ssbo(2), ssbo(3)}, sizeof(BlackLscPush),
                           &dsl_black_lsc, &pl_black_lsc) &&
                makeSpecializedU32(pl_black_lsc, shader_modules[0], 0U, &pipe_black_lsc[0]) &&
                makeSpecializedU32(pl_black_lsc, shader_modules[0], 1U, &pipe_black_lsc[1]) &&
                makeLayout({ssbo(0), ssbo(1)}, sizeof(DemosaicPush), &dsl_demosaic, &pl_demosaic) &&
                makeSpecializedU32(pl_demosaic, shader_modules[1], 0U, &pipe_demosaic[0]) &&
                makeSpecializedU32(pl_demosaic, shader_modules[1], 1U, &pipe_demosaic[1]) &&
                makeLayout({ssbo(0), ssbo(1), ssbo(2), ssbo(3), ssbo(4), ubo(5)},
                           sizeof(LtmBlurPush), &dsl_ltm_blur, &pl_ltm_blur) &&
                makeSpecializedU32(pl_ltm_blur, shader_modules[2], 0U, &pipe_ltm_blur[0]) &&
                makeSpecializedU32(pl_ltm_blur, shader_modules[2], 1U, &pipe_ltm_blur[1]) &&
                makeSpecializedU32(pl_ltm_blur, shader_modules[2], 2U, &pipe_ltm_blur[2]) &&
                makeSpecializedU32(pl_ltm_blur, shader_modules[2], 4U, &pipe_ltm_blur[4]) &&
                makeSpecializedU32(pl_ltm_blur, shader_modules[2], 5U, &pipe_ltm_blur[5]) &&
                makeLayout({ssbo(0), ssbo(1), ssbo(2), ssbo(3), ssbo(4), ssbo(5), ssbo(6), ubo(7),
                            ssbo(8), ssbo(9), ssbo(10)},
                           sizeof(CcmTonemapPush), &dsl_ccm_tonemap, &pl_ccm_tonemap) &&
                makeSpecializedU32(pl_ccm_tonemap, shader_modules[3], 0U, &pipe_ccm_tonemap[0]) &&
                makeSpecializedU32(pl_ccm_tonemap, shader_modules[3], 1U, &pipe_ccm_tonemap[1]) &&
                makeSpecializedU32(pl_ccm_tonemap, shader_modules[3], 2U, &pipe_ccm_tonemap[2]) &&
                makeSpecializedU32(pl_ccm_tonemap, shader_modules[3], 3U, &pipe_ccm_tonemap[3]) &&
                makeLayout({ssbo(0), ssbo(1), ssbo(2), ssbo(3), ssbo(4), ssbo(5)},
                           sizeof(RlDeconvPush), &dsl_rl_deconv, &pl_rl_deconv) &&
                makeSpecializedU32(pl_rl_deconv, shader_modules[4], 0U, &pipe_rl_deconv[0]) &&
                makeSpecializedU32(pl_rl_deconv, shader_modules[4], 1U, &pipe_rl_deconv[1]) &&
                makeSpecializedU32(pl_rl_deconv, shader_modules[4], 2U, &pipe_rl_deconv[2]) &&
                makeSpecializedU32(pl_rl_deconv, shader_modules[4], 4U, &pipe_rl_deconv[4]) &&
                makeSpecializedU32(pl_rl_deconv, shader_modules[4], 5U, &pipe_rl_deconv[5]);
            if (!isp_ok) {
                releasePipelines();
                return false;
            }
            std::array<VkDescriptorSetLayoutHandle, 20> layouts = {
                dsl_black_lsc, dsl_demosaic,
                dsl_ltm_blur,  dsl_ltm_blur,  dsl_ltm_blur,  dsl_ltm_blur,  dsl_ltm_blur,
                dsl_ltm_blur,  dsl_ltm_blur,  dsl_ltm_blur,  dsl_ltm_blur,  dsl_ltm_blur,
                dsl_ccm_tonemap,
                dsl_rl_deconv, dsl_rl_deconv, dsl_rl_deconv, dsl_rl_deconv, dsl_rl_deconv,
                dsl_rl_deconv, dsl_rl_deconv,
            };
            std::array<VkDescriptorSetHandle, 20> sets{};
            VkDescriptorSetAllocateInfoRaw dsai{};
            dsai.sType = kVkStructureTypeDescriptorSetAllocateInfo;
            dsai.descriptorPool = ds_pool;
            dsai.descriptorSetCount = static_cast<uint32_t>(layouts.size());
            dsai.pSetLayouts = layouts.data();
            if (alloc_ds(device, &dsai, sets.data()) != 0) {
                releasePipelines();
                return false;
            }
            ds_black_lsc = sets[0];
            ds_demosaic = sets[1];
            ds_ltm_b2t = sets[2];
            ds_ltm_t2m = sets[3];
            ds_ltm_m2b = sets[4];
            ds_ltm_b2f = sets[5];
            ds_ltm_m2f = sets[6];
            ds_ltm_f2t = sets[7];
            ds_ltm_o2p = sets[8];
            ds_ltm_p2t = sets[9];
            ds_ltm_t2f = sets[10];
            ds_ltm_f2m = sets[11];
            ds_ccm_tonemap = sets[12];
            ds_rl_obs0 = sets[13];
            ds_rl_obs1 = sets[14];
            ds_rl_a0 = sets[15];
            ds_rl_a1 = sets[16];
            ds_rl_b0 = sets[17];
            ds_rl_b1 = sets[18];
            ds_rl_sharp = sets[19];
            compute_ready = true;
            descriptors_dirty = true;
        }

        if (has_hdr) {
            auto makeHdrSpec = [&](uint32_t mode_val, uint32_t lsz_x, uint32_t lsz_y,
                                   uint32_t packed_mtk, VkPipelineHandle* out_p) -> bool {
                uint32_t vals[4] = {mode_val, lsz_x, lsz_y, packed_mtk};
                VkSpecializationMapEntryRaw entries[4] = {
                    {0U, 0U, sizeof(uint32_t)},
                    {1U, sizeof(uint32_t), sizeof(uint32_t)},
                    {2U, 2U * sizeof(uint32_t), sizeof(uint32_t)},
                    {3U, 3U * sizeof(uint32_t), sizeof(uint32_t)},
                };
                VkSpecializationInfoRaw info{4U, entries, sizeof(vals), vals};
                return makeSpecialized(pl_hdr_merge, shader_modules[5], &info, out_p);
            };
            bool hdr_ok =
                makeLayout({ssbo(0), ssbo(1), ssbo(2), ssbo(3), ssbo(4), ssbo(5), ssbo(6), ubo(7),
                            ssbo(8)},
                           sizeof(HdrMergePush), &dsl_hdr_merge, &pl_hdr_merge) &&
                makeHdrSpec(0U, 32U, 1U, 0U, &pipe_hdr_merge[0]) &&
                makeHdrSpec(1U, 16U, 2U, 0U, &pipe_hdr_merge[1]) &&
                makeHdrSpec(2U, 16U, 16U, 0U, &pipe_hdr_merge[2]) &&
                makeHdrSpec(3U, 16U, 16U, 0U, &pipe_hdr_merge[3]) &&
                makeHdrSpec(3U, 16U, 16U, 1U, &pipe_hdr_merge_unpack_packed) &&
                makeHdrSpec(4U, 16U, 16U, 0U, &pipe_hdr_merge[4]) &&
                makeHdrSpec(5U, 16U, 16U, 0U, &pipe_hdr_merge[5]) &&
                makeHdrSpec(6U, 16U, 16U, 0U, &pipe_hdr_merge[6]) &&
                makeHdrSpec(7U, 16U, 5U, 0U, &pipe_hdr_merge[7]);
            if (hdr_ok) {
                VkDescriptorSetAllocateInfoRaw dsai{};
                dsai.sType = kVkStructureTypeDescriptorSetAllocateInfo;
                dsai.descriptorPool = ds_pool;
                dsai.descriptorSetCount = 1U;
                dsai.pSetLayouts = &dsl_hdr_merge;
                if (alloc_ds(device, &dsai, &ds_hdr_merge) == 0 && ds_hdr_merge != 0) {
                    hdr_ready = true;
                    hdr_descriptors_dirty = true;
                } else {
                    hdr_ok = false;
                }
            }
            if (!hdr_ok) {
                for (auto& p : pipe_hdr_merge) {
                    if (p && destroy_pipeline) destroy_pipeline(device, p, nullptr);
                    p = 0;
                }
                if (pipe_hdr_merge_unpack_packed && destroy_pipeline) {
                    destroy_pipeline(device, pipe_hdr_merge_unpack_packed, nullptr);
                }
                pipe_hdr_merge_unpack_packed = 0;
                if (pl_hdr_merge && destroy_pipe_layout) {
                    destroy_pipe_layout(device, pl_hdr_merge, nullptr);
                }
                if (dsl_hdr_merge && destroy_ds_layout) {
                    destroy_ds_layout(device, dsl_hdr_merge, nullptr);
                }
                pl_hdr_merge = 0;
                dsl_hdr_merge = 0;
            }
        }

        if (has_video) {
            auto makeVidSpec = [&](uint32_t mode_val, uint32_t lsz_x, uint32_t lsz_y,
                                   uint32_t packed_mtk, uint32_t quad_bayer, uint32_t dual_write,
                                   VkPipelineHandle* out_p) -> bool {
                uint32_t vals[6] = {mode_val, lsz_x, lsz_y, packed_mtk, quad_bayer, dual_write};
                VkSpecializationMapEntryRaw entries[6] = {
                    {0U, 0U, sizeof(uint32_t)},
                    {1U, sizeof(uint32_t), sizeof(uint32_t)},
                    {2U, 2U * sizeof(uint32_t), sizeof(uint32_t)},
                    {3U, 3U * sizeof(uint32_t), sizeof(uint32_t)},
                    {4U, 4U * sizeof(uint32_t), sizeof(uint32_t)},
                    {5U, 5U * sizeof(uint32_t), sizeof(uint32_t)},
                };
                VkSpecializationInfoRaw info{6U, entries, sizeof(vals), vals};
                return makeSpecialized(pl_video_eis, shader_modules[6], &info, out_p);
            };
            bool vid_ok =
                makeLayout({ssbo(0), ssbo(1), ssbo(2), ssbo(3), ssbo(4), ubo(5), ssbo(6), ssbo(7),
                            ssbo(8), ssbo(9)},
                           0U, &dsl_video_eis, &pl_video_eis) &&
                makeVidSpec(0U, 16U, 4U, 0U, 0U, 0U, &pipe_video_eis_quad[0]) &&
                makeVidSpec(0U, 16U, 4U, 1U, 0U, 0U, &pipe_video_eis_quad[1]) &&
                makeVidSpec(0U, 16U, 4U, 0U, 1U, 0U, &pipe_video_eis_quad[2]) &&
                makeVidSpec(0U, 16U, 4U, 1U, 1U, 0U, &pipe_video_eis_quad[3]) &&
                makeVidSpec(0U, 16U, 4U, 0U, 0U, 1U, &pipe_video_eis_quad_dual[0]) &&
                makeVidSpec(0U, 16U, 4U, 1U, 0U, 1U, &pipe_video_eis_quad_dual[1]) &&
                makeVidSpec(0U, 16U, 4U, 0U, 1U, 1U, &pipe_video_eis_quad_dual[2]) &&
                makeVidSpec(0U, 16U, 4U, 1U, 1U, 1U, &pipe_video_eis_quad_dual[3]) &&
                makeVidSpec(1U, 16U, 16U, 0U, 0U, 0U, &pipe_video_eis_ae1[0]) &&
                makeVidSpec(1U, 16U, 16U, 1U, 0U, 0U, &pipe_video_eis_ae1[1]) &&
                makeVidSpec(1U, 16U, 16U, 0U, 1U, 0U, &pipe_video_eis_ae1[2]) &&
                makeVidSpec(1U, 16U, 16U, 1U, 1U, 0U, &pipe_video_eis_ae1[3]) &&
                makeVidSpec(2U, 256U, 1U, 0U, 0U, 0U, &pipe_video_eis_ae2) &&
                makeVidSpec(3U, 16U, 16U, 0U, 0U, 0U, &pipe_video_eis_mhc[0]) &&
                makeVidSpec(3U, 16U, 16U, 1U, 0U, 0U, &pipe_video_eis_mhc[1]) &&
                makeVidSpec(3U, 16U, 16U, 0U, 0U, 1U, &pipe_video_eis_mhc_dual[0]) &&
                makeVidSpec(3U, 16U, 16U, 1U, 0U, 1U, &pipe_video_eis_mhc_dual[1]) &&
                makeVidSpec(4U, 16U, 4U, 0U, 0U, 0U, &pipe_video_eis_bilin[0]) &&
                makeVidSpec(4U, 16U, 4U, 1U, 0U, 0U, &pipe_video_eis_bilin[1]) &&
                makeVidSpec(4U, 16U, 4U, 0U, 0U, 1U, &pipe_video_eis_bilin_dual[0]) &&
                makeVidSpec(4U, 16U, 4U, 1U, 0U, 1U, &pipe_video_eis_bilin_dual[1]) &&
                makeVidSpec(5U, 16U, 16U, 0U, 0U, 0U, &pipe_video_eis_stats3a[0]) &&
                makeVidSpec(5U, 16U, 16U, 1U, 0U, 0U, &pipe_video_eis_stats3a[1]) &&
                makeVidSpec(5U, 16U, 16U, 0U, 1U, 0U, &pipe_video_eis_stats3a[2]) &&
                makeVidSpec(5U, 16U, 16U, 1U, 1U, 0U, &pipe_video_eis_stats3a[3]);
            if (vid_ok) {
                VkDescriptorSetAllocateInfoRaw dsai{};
                dsai.sType = kVkStructureTypeDescriptorSetAllocateInfo;
                dsai.descriptorPool = ds_pool;
                dsai.descriptorSetCount = 1U;
                dsai.pSetLayouts = &dsl_video_eis;
                if (alloc_ds(device, &dsai, &ds_video_eis) == 0 && ds_video_eis != 0) {
                    video_ready = true;
                    video_descriptors_dirty = true;
                } else {
                    vid_ok = false;
                }
            }
            if (!vid_ok) {
                for (auto& p : pipe_video_eis_quad) {
                    if (p && destroy_pipeline) destroy_pipeline(device, p, nullptr);
                    p = 0;
                }
                for (auto& p : pipe_video_eis_quad_dual) {
                    if (p && destroy_pipeline) destroy_pipeline(device, p, nullptr);
                    p = 0;
                }
                for (auto& p : pipe_video_eis_ae1) {
                    if (p && destroy_pipeline) destroy_pipeline(device, p, nullptr);
                    p = 0;
                }
                if (pipe_video_eis_ae2 && destroy_pipeline) {
                    destroy_pipeline(device, pipe_video_eis_ae2, nullptr);
                }
                pipe_video_eis_ae2 = 0;
                for (auto& p : pipe_video_eis_mhc) {
                    if (p && destroy_pipeline) destroy_pipeline(device, p, nullptr);
                    p = 0;
                }
                for (auto& p : pipe_video_eis_mhc_dual) {
                    if (p && destroy_pipeline) destroy_pipeline(device, p, nullptr);
                    p = 0;
                }
                for (auto& p : pipe_video_eis_bilin) {
                    if (p && destroy_pipeline) destroy_pipeline(device, p, nullptr);
                    p = 0;
                }
                for (auto& p : pipe_video_eis_bilin_dual) {
                    if (p && destroy_pipeline) destroy_pipeline(device, p, nullptr);
                    p = 0;
                }
                for (auto& p : pipe_video_eis_stats3a) {
                    if (p && destroy_pipeline) destroy_pipeline(device, p, nullptr);
                    p = 0;
                }
                if (pl_video_eis && destroy_pipe_layout) {
                    destroy_pipe_layout(device, pl_video_eis, nullptr);
                }
                if (dsl_video_eis && destroy_ds_layout) {
                    destroy_ds_layout(device, dsl_video_eis, nullptr);
                }
                pl_video_eis = 0;
                dsl_video_eis = 0;
            }
        }

        if (has_nv12_scale) {
            bool sc_ok = makePipeline({ssbo(0), ssbo(1), ssbo(2), ssbo(3), ubo(4)}, 0U,
                                      shader_modules[7], &dsl_nv12_scale, &pl_nv12_scale,
                                      &pipe_nv12_scale);
            if (sc_ok) {
                VkDescriptorSetAllocateInfoRaw dsai{};
                dsai.sType = kVkStructureTypeDescriptorSetAllocateInfo;
                dsai.descriptorPool = ds_pool;
                dsai.descriptorSetCount = 1U;
                dsai.pSetLayouts = &dsl_nv12_scale;
                if (alloc_ds(device, &dsai, &ds_nv12_scale) == 0 && ds_nv12_scale != 0) {
                    nv12_scale_ready = true;
                    nv12_scale_descriptors_dirty = true;
                } else {
                    sc_ok = false;
                }
            }
            if (!sc_ok) {
                if (pipe_nv12_scale && destroy_pipeline) {
                    destroy_pipeline(device, pipe_nv12_scale, nullptr);
                }
                if (pl_nv12_scale && destroy_pipe_layout) {
                    destroy_pipe_layout(device, pl_nv12_scale, nullptr);
                }
                if (dsl_nv12_scale && destroy_ds_layout) {
                    destroy_ds_layout(device, dsl_nv12_scale, nullptr);
                }
                pipe_nv12_scale = 0;
                pl_nv12_scale = 0;
                dsl_nv12_scale = 0;
            }
        }

        if (has_bokeh) {
            bool bk_ok =
                makeLayout({ssbo(0), ssbo(1), ssbo(2), ssbo(3)}, sizeof(PortraitBokehPush),
                           &dsl_bokeh, &pl_bokeh) &&
                makeSpecializedU32(pl_bokeh, shader_modules[8], 0U, &pipe_bokeh[0]) &&
                makeSpecializedU32(pl_bokeh, shader_modules[8], 1U, &pipe_bokeh[1]) &&
                makeSpecializedU32(pl_bokeh, shader_modules[8], 2U, &pipe_bokeh[2]) &&
                makeSpecializedU32(pl_bokeh, shader_modules[8], 3U, &pipe_bokeh[3]) &&
                makeSpecializedU32(pl_bokeh, shader_modules[8], 4U, &pipe_bokeh[4]) &&
                makeSpecializedU32(pl_bokeh, shader_modules[8], 5U, &pipe_bokeh[5]) &&
                makeSpecializedU32(pl_bokeh, shader_modules[8], 6U, &pipe_bokeh[6]);
            if (bk_ok) {
                VkDescriptorSetAllocateInfoRaw dsai{};
                dsai.sType = kVkStructureTypeDescriptorSetAllocateInfo;
                dsai.descriptorPool = ds_pool;
                dsai.descriptorSetCount = 1U;
                dsai.pSetLayouts = &dsl_bokeh;
                if (alloc_ds(device, &dsai, &ds_bokeh) == 0 && ds_bokeh != 0) {
                    bokeh_ready = true;
                    bokeh_descriptors_dirty = true;
                } else {
                    bk_ok = false;
                }
            }
            if (!bk_ok) {
                for (auto& p : pipe_bokeh) {
                    if (p && destroy_pipeline) destroy_pipeline(device, p, nullptr);
                    p = 0;
                }
                if (pl_bokeh && destroy_pipe_layout) {
                    destroy_pipe_layout(device, pl_bokeh, nullptr);
                }
                if (dsl_bokeh && destroy_ds_layout) {
                    destroy_ds_layout(device, dsl_bokeh, nullptr);
                }
                pl_bokeh = 0;
                dsl_bokeh = 0;
            }
        }

        if (!compute_ready && !hdr_ready && !video_ready && !bokeh_ready) {
            releasePipelines();
            return false;
        }
        return true;
    }

    void updateAllDescriptors() {
        if (!descriptors_dirty) {
            return;
        }
        std::array<VkDescriptorBufferInfoRaw, 128> infos{};
        std::array<VkWriteDescriptorSetRaw, 128> writes{};
        uint32_t n = 0;

        auto bind = [&](VkDescriptorSetHandle set, uint32_t binding, const GpuBuffer& gb,
                        uint32_t type) {
            infos[n] = {gb.buffer, 0ULL, kVkWholeSize};
            VkWriteDescriptorSetRaw& w = writes[n];
            w = {};
            w.sType = kVkStructureTypeWriteDescriptorSet;
            w.dstSet = set;
            w.dstBinding = binding;
            w.dstArrayElement = 0U;
            w.descriptorCount = 1U;
            w.descriptorType = type;
            w.pBufferInfo = &infos[n];
            n++;
        };

        auto bindLtm = [&](VkDescriptorSetHandle set, const GpuBuffer& pin, const GpuBuffer& pout,
                           const GpuBuffer& phalf) {
            bind(set, 0U, buf_cam_rgb, kVkDescriptorTypeStorageBuffer);
            bind(set, 1U, buf_sat, kVkDescriptorTypeStorageBuffer);
            bind(set, 2U, pin, kVkDescriptorTypeStorageBuffer);
            bind(set, 3U, pout, kVkDescriptorTypeStorageBuffer);
            bind(set, 4U, phalf, kVkDescriptorTypeStorageBuffer);
            bind(set, 5U, buf_tone_ubo, kVkDescriptorTypeUniformBuffer);
        };

        auto bindRl = [&](VkDescriptorSetHandle set, const GpuBuffer& est_in,
                          const GpuBuffer& est_out, const GpuBuffer& prev_est) {
            bind(set, 0U, buf_sdr_out, kVkDescriptorTypeStorageBuffer);
            bind(set, 1U, est_in, kVkDescriptorTypeStorageBuffer);
            bind(set, 2U, est_out, kVkDescriptorTypeStorageBuffer);
            bind(set, 3U, buf_final_rgba8, kVkDescriptorTypeStorageBuffer);
            bind(set, 4U, prev_est, kVkDescriptorTypeStorageBuffer);
            bind(set, 5U, buf_rl_obs, kVkDescriptorTypeStorageBuffer);
        };

        bind(ds_black_lsc, 0U, buf_raw_packed, kVkDescriptorTypeStorageBuffer);
        bind(ds_black_lsc, 1U, buf_lsc, kVkDescriptorTypeStorageBuffer);
        bind(ds_black_lsc, 2U, buf_plane, kVkDescriptorTypeStorageBuffer);
        bind(ds_black_lsc, 3U, buf_sat, kVkDescriptorTypeStorageBuffer);

        bind(ds_demosaic, 0U, buf_plane, kVkDescriptorTypeStorageBuffer);
        bind(ds_demosaic, 1U, buf_cam_rgb, kVkDescriptorTypeStorageBuffer);

        bindLtm(ds_ltm_b2t, buf_ds_base, buf_ds_tmp, buf_ds_sat_rgb);
        bindLtm(ds_ltm_t2m, buf_ds_tmp, buf_ds_mid, buf_ds_sat_rgb);
        bindLtm(ds_ltm_m2b, buf_ds_mid, buf_ds_base, buf_ds_sat_rgb);
        bindLtm(ds_ltm_b2f, buf_ds_base, buf_ds_fine, buf_ds_sat_rgb);
        bindLtm(ds_ltm_m2f, buf_ds_mid, buf_ds_fine, buf_ds_sat_rgb);
        bindLtm(ds_ltm_f2t, buf_ds_fine, buf_ds_tmp, buf_ds_sat_rgb);
        bindLtm(ds_ltm_o2p, buf_rl_obs, buf_plane, buf_ds_tmp);
        bindLtm(ds_ltm_p2t, buf_plane, buf_ds_tmp, buf_ds_sat_rgb);
        bindLtm(ds_ltm_t2f, buf_ds_tmp, buf_ds_fine, buf_ds_sat_rgb);
        bindLtm(ds_ltm_f2m, buf_ds_fine, buf_ds_mid, buf_ds_sat_rgb);

        bind(ds_ccm_tonemap, 0U, buf_cam_rgb, kVkDescriptorTypeStorageBuffer);
        bind(ds_ccm_tonemap, 1U, buf_sat, kVkDescriptorTypeStorageBuffer);
        bind(ds_ccm_tonemap, 2U, buf_ds_base, kVkDescriptorTypeStorageBuffer);
        bind(ds_ccm_tonemap, 3U, buf_plane, kVkDescriptorTypeStorageBuffer);
        bind(ds_ccm_tonemap, 4U, buf_lut, kVkDescriptorTypeStorageBuffer);
        bind(ds_ccm_tonemap, 5U, buf_sdr_out, kVkDescriptorTypeStorageBuffer);
        bind(ds_ccm_tonemap, 6U, buf_hdr_gain, kVkDescriptorTypeStorageBuffer);
        bind(ds_ccm_tonemap, 7U, buf_tone_ubo, kVkDescriptorTypeUniformBuffer);
        bind(ds_ccm_tonemap, 8U, buf_ds_mid, kVkDescriptorTypeStorageBuffer);
        bind(ds_ccm_tonemap, 9U, buf_rl_obs, kVkDescriptorTypeStorageBuffer);
        bind(ds_ccm_tonemap, 10U, buf_final_rgba8, kVkDescriptorTypeStorageBuffer);

        bindRl(ds_rl_obs0, buf_rl_obs, buf_hdr_gain, buf_rl_obs);
        bindRl(ds_rl_obs1, buf_hdr_gain, buf_plane, buf_rl_obs);
        bindRl(ds_rl_a0, buf_plane, buf_hdr_gain, buf_plane);
        bindRl(ds_rl_a1, buf_hdr_gain, buf_sat, buf_plane);
        bindRl(ds_rl_b0, buf_sat, buf_hdr_gain, buf_sat);
        bindRl(ds_rl_b1, buf_hdr_gain, buf_plane, buf_sat);
        bind(ds_rl_sharp, 0U, buf_final_rgba8, kVkDescriptorTypeStorageBuffer);
        bind(ds_rl_sharp, 1U, buf_rl_obs, kVkDescriptorTypeStorageBuffer);
        bind(ds_rl_sharp, 2U, buf_hdr_gain, kVkDescriptorTypeStorageBuffer);
        bind(ds_rl_sharp, 3U, buf_sdr_out, kVkDescriptorTypeStorageBuffer);
        bind(ds_rl_sharp, 4U, buf_rl_obs, kVkDescriptorTypeStorageBuffer);
        bind(ds_rl_sharp, 5U, buf_rl_obs, kVkDescriptorTypeStorageBuffer);

        update_ds(device, n, writes.data(), 0U, nullptr);
        bound_black_lsc_raw_buf = buf_raw_packed.buffer;
        bound_black_lsc_raw_off = 0ULL;
        bound_black_lsc_raw_range = kVkWholeSize;
        descriptors_dirty = false;
    }

    void bindBlackLscRawInput(VkBufferHandle buf, uint64_t offset, uint64_t range) {
        if (!device || ds_black_lsc == 0 || buf == 0) {
            return;
        }
        if (bound_black_lsc_raw_buf == buf && bound_black_lsc_raw_off == offset &&
            bound_black_lsc_raw_range == range) {
            return;
        }
        VkDescriptorBufferInfoRaw bi{};
        bi.buffer = buf;
        bi.offset = offset;
        bi.range = range;
        VkWriteDescriptorSetRaw w{};
        w.sType = kVkStructureTypeWriteDescriptorSet;
        w.dstSet = ds_black_lsc;
        w.dstBinding = 0U;
        w.dstArrayElement = 0U;
        w.descriptorCount = 1U;
        w.descriptorType = kVkDescriptorTypeStorageBuffer;
        w.pBufferInfo = &bi;
        update_ds(device, 1U, &w, 0U, nullptr);
        bound_black_lsc_raw_buf = buf;
        bound_black_lsc_raw_off = offset;
        bound_black_lsc_raw_range = range;
    }

    void updateVideoDescriptors(VkBufferHandle input_buf, VkBufferHandle out_y_buf,
                                uint64_t out_y_off, uint64_t out_y_range,
                                VkBufferHandle out_uv_buf, uint64_t out_uv_off,
                                uint64_t out_uv_range, VkBufferHandle sec_y_buf,
                                uint64_t sec_y_off, uint64_t sec_y_range,
                                VkBufferHandle sec_uv_buf, uint64_t sec_uv_off,
                                uint64_t sec_uv_range, VkBufferHandle stats_3a_buf) {
        const bool in_changed = (bound_vid_input != input_buf);
        const bool y_changed = (bound_vid_out_y != out_y_buf || bound_vid_out_y_off != out_y_off ||
                                bound_vid_out_y_range != out_y_range);
        const bool uv_changed =
            (bound_vid_out_uv != out_uv_buf || bound_vid_out_uv_off != out_uv_off ||
             bound_vid_out_uv_range != out_uv_range);
        const bool sec_y_changed =
            (bound_vid_sec_y != sec_y_buf || bound_vid_sec_y_off != sec_y_off ||
             bound_vid_sec_y_range != sec_y_range);
        const bool sec_uv_changed =
            (bound_vid_sec_uv != sec_uv_buf || bound_vid_sec_uv_off != sec_uv_off ||
             bound_vid_sec_uv_range != sec_uv_range);
        const bool stats_changed = (bound_vid_3a_stats != stats_3a_buf);
        if (!video_descriptors_dirty && !in_changed && !y_changed && !uv_changed &&
            !sec_y_changed && !sec_uv_changed && !stats_changed) {
            return;
        }
        std::array<VkDescriptorBufferInfoRaw, 10> infos{};
        std::array<VkWriteDescriptorSetRaw, 10> writes{};
        uint32_t write_cnt = 0U;
        auto bindRaw = [&](uint32_t binding, VkBufferHandle handle, uint64_t offset,
                           uint64_t range, uint32_t type) {
            const uint32_t idx = write_cnt++;
            infos[idx] = {handle, offset, range};
            VkWriteDescriptorSetRaw& w = writes[idx];
            w = {};
            w.sType = kVkStructureTypeWriteDescriptorSet;
            w.dstSet = ds_video_eis;
            w.dstBinding = binding;
            w.descriptorCount = 1U;
            w.descriptorType = type;
            w.pBufferInfo = &infos[idx];
        };
        if (video_descriptors_dirty) {
            bindRaw(0U, input_buf, 0ULL, kVkWholeSize, kVkDescriptorTypeStorageBuffer);
            bindRaw(1U, buf_vid_lsc.buffer, 0ULL, kVkWholeSize, kVkDescriptorTypeStorageBuffer);
            bindRaw(2U, buf_vid_homog.buffer, 0ULL, kVkWholeSize, kVkDescriptorTypeStorageBuffer);
            bindRaw(3U, out_y_buf, out_y_off, out_y_range, kVkDescriptorTypeStorageBuffer);
            bindRaw(4U, out_uv_buf, out_uv_off, out_uv_range, kVkDescriptorTypeStorageBuffer);
            bindRaw(5U, buf_vid_ubo.buffer, 0ULL, kVkWholeSize, kVkDescriptorTypeUniformBuffer);
            bindRaw(6U, buf_vid_ae.buffer, 0ULL, kVkWholeSize, kVkDescriptorTypeStorageBuffer);
            bindRaw(7U, sec_y_buf, sec_y_off, sec_y_range, kVkDescriptorTypeStorageBuffer);
            bindRaw(8U, sec_uv_buf, sec_uv_off, sec_uv_range, kVkDescriptorTypeStorageBuffer);
            bindRaw(9U, stats_3a_buf, 0ULL, kVkWholeSize, kVkDescriptorTypeStorageBuffer);
        } else {
            if (in_changed) {
                bindRaw(0U, input_buf, 0ULL, kVkWholeSize, kVkDescriptorTypeStorageBuffer);
            }
            if (y_changed) {
                bindRaw(3U, out_y_buf, out_y_off, out_y_range, kVkDescriptorTypeStorageBuffer);
            }
            if (uv_changed) {
                bindRaw(4U, out_uv_buf, out_uv_off, out_uv_range, kVkDescriptorTypeStorageBuffer);
            }
            if (sec_y_changed) {
                bindRaw(7U, sec_y_buf, sec_y_off, sec_y_range, kVkDescriptorTypeStorageBuffer);
            }
            if (sec_uv_changed) {
                bindRaw(8U, sec_uv_buf, sec_uv_off, sec_uv_range, kVkDescriptorTypeStorageBuffer);
            }
            if (stats_changed) {
                bindRaw(9U, stats_3a_buf, 0ULL, kVkWholeSize, kVkDescriptorTypeStorageBuffer);
            }
        }
        update_ds(device, write_cnt, writes.data(), 0U, nullptr);
        bound_vid_input = input_buf;
        bound_vid_out_y = out_y_buf;
        bound_vid_out_y_off = out_y_off;
        bound_vid_out_y_range = out_y_range;
        bound_vid_out_uv = out_uv_buf;
        bound_vid_out_uv_off = out_uv_off;
        bound_vid_out_uv_range = out_uv_range;
        bound_vid_sec_y = sec_y_buf;
        bound_vid_sec_y_off = sec_y_off;
        bound_vid_sec_y_range = sec_y_range;
        bound_vid_sec_uv = sec_uv_buf;
        bound_vid_sec_uv_off = sec_uv_off;
        bound_vid_sec_uv_range = sec_uv_range;
        bound_vid_3a_stats = stats_3a_buf;
        video_descriptors_dirty = false;
    }

    void updateNv12ScaleDescriptors(VkBufferHandle src_y_buf, uint64_t src_y_off,
                                    uint64_t src_y_range, VkBufferHandle src_uv_buf,
                                    uint64_t src_uv_off, uint64_t src_uv_range,
                                    VkBufferHandle dst_y_buf, uint64_t dst_y_off,
                                    uint64_t dst_y_range, VkBufferHandle dst_uv_buf,
                                    uint64_t dst_uv_off, uint64_t dst_uv_range) {
        const bool sy_ch = (bound_scale_src_y != src_y_buf || bound_scale_src_y_off != src_y_off ||
                            bound_scale_src_y_range != src_y_range);
        const bool suv_ch =
            (bound_scale_src_uv != src_uv_buf || bound_scale_src_uv_off != src_uv_off ||
             bound_scale_src_uv_range != src_uv_range);
        const bool dy_ch = (bound_scale_dst_y != dst_y_buf || bound_scale_dst_y_off != dst_y_off ||
                            bound_scale_dst_y_range != dst_y_range);
        const bool duv_ch =
            (bound_scale_dst_uv != dst_uv_buf || bound_scale_dst_uv_off != dst_uv_off ||
             bound_scale_dst_uv_range != dst_uv_range);
        if (!nv12_scale_descriptors_dirty && !sy_ch && !suv_ch && !dy_ch && !duv_ch) {
            return;
        }
        std::array<VkDescriptorBufferInfoRaw, 5> infos{};
        std::array<VkWriteDescriptorSetRaw, 5> writes{};
        uint32_t wc = 0U;
        auto bindRaw = [&](uint32_t binding, VkBufferHandle handle, uint64_t offset,
                           uint64_t range, uint32_t type) {
            const uint32_t idx = wc++;
            infos[idx] = {handle, offset, range};
            VkWriteDescriptorSetRaw& w = writes[idx];
            w = {};
            w.sType = kVkStructureTypeWriteDescriptorSet;
            w.dstSet = ds_nv12_scale;
            w.dstBinding = binding;
            w.descriptorCount = 1U;
            w.descriptorType = type;
            w.pBufferInfo = &infos[idx];
        };
        if (nv12_scale_descriptors_dirty || sy_ch) {
            bindRaw(0U, src_y_buf, src_y_off, src_y_range, kVkDescriptorTypeStorageBuffer);
        }
        if (nv12_scale_descriptors_dirty || suv_ch) {
            bindRaw(1U, src_uv_buf, src_uv_off, src_uv_range, kVkDescriptorTypeStorageBuffer);
        }
        if (nv12_scale_descriptors_dirty || dy_ch) {
            bindRaw(2U, dst_y_buf, dst_y_off, dst_y_range, kVkDescriptorTypeStorageBuffer);
        }
        if (nv12_scale_descriptors_dirty || duv_ch) {
            bindRaw(3U, dst_uv_buf, dst_uv_off, dst_uv_range, kVkDescriptorTypeStorageBuffer);
        }
        if (nv12_scale_descriptors_dirty) {
            bindRaw(4U, buf_nv12_scale_ubo.buffer, 0ULL, kVkWholeSize,
                    kVkDescriptorTypeUniformBuffer);
        }
        update_ds(device, wc, writes.data(), 0U, nullptr);
        bound_scale_src_y = src_y_buf;
        bound_scale_src_y_off = src_y_off;
        bound_scale_src_y_range = src_y_range;
        bound_scale_src_uv = src_uv_buf;
        bound_scale_src_uv_off = src_uv_off;
        bound_scale_src_uv_range = src_uv_range;
        bound_scale_dst_y = dst_y_buf;
        bound_scale_dst_y_off = dst_y_off;
        bound_scale_dst_y_range = dst_y_range;
        bound_scale_dst_uv = dst_uv_buf;
        bound_scale_dst_uv_off = dst_uv_off;
        bound_scale_dst_uv_range = dst_uv_range;
        nv12_scale_descriptors_dirty = false;
    }

    void updateHdrDescriptors() {
        if (!hdr_descriptors_dirty) {
            return;
        }
        std::array<VkDescriptorBufferInfoRaw, 9> infos{};
        std::array<VkWriteDescriptorSetRaw, 9> writes{};
        auto bind = [&](uint32_t idx, uint32_t binding, const GpuBuffer& gb, uint32_t type) {
            infos[idx] = {gb.buffer, 0ULL, kVkWholeSize};
            VkWriteDescriptorSetRaw& w = writes[idx];
            w = {};
            w.sType = kVkStructureTypeWriteDescriptorSet;
            w.dstSet = ds_hdr_merge;
            w.dstBinding = binding;
            w.descriptorCount = 1U;
            w.descriptorType = type;
            w.pBufferInfo = &infos[idx];
        };
        bind(0U, 0U, buf_hdr_ref, kVkDescriptorTypeStorageBuffer);
        bind(1U, 1U, buf_hdr_alt, kVkDescriptorTypeStorageBuffer);
        bind(2U, 2U, buf_hdr_shifts, kVkDescriptorTypeStorageBuffer);
        bind(3U, 3U, buf_hdr_acc, kVkDescriptorTypeStorageBuffer);
        bind(4U, 4U, buf_hdr_raw_in, kVkDescriptorTypeStorageBuffer);
        bind(5U, 5U, buf_hdr_pyr_ref, kVkDescriptorTypeStorageBuffer);
        bind(6U, 6U, buf_hdr_pyr_alt, kVkDescriptorTypeStorageBuffer);
        bind(7U, 7U, buf_hdr_basis, kVkDescriptorTypeUniformBuffer);
        bind(8U, 8U, buf_hdr_raw_out, kVkDescriptorTypeStorageBuffer);
        update_ds(device, 9U, writes.data(), 0U, nullptr);
        hdr_descriptors_dirty = false;
    }

    void updateBokehDescriptors() {
        if (!bokeh_descriptors_dirty) {
            return;
        }
        std::array<VkDescriptorBufferInfoRaw, 4> infos{};
        std::array<VkWriteDescriptorSetRaw, 4> writes{};
        auto bind = [&](uint32_t idx, const GpuBuffer& gb) {
            infos[idx] = {gb.buffer, 0ULL, kVkWholeSize};
            VkWriteDescriptorSetRaw& w = writes[idx];
            w = {};
            w.sType = kVkStructureTypeWriteDescriptorSet;
            w.dstSet = ds_bokeh;
            w.dstBinding = idx;
            w.descriptorCount = 1U;
            w.descriptorType = kVkDescriptorTypeStorageBuffer;
            w.pBufferInfo = &infos[idx];
        };
        bind(0U, buf_bokeh_img);
        bind(1U, buf_bokeh_mask);
        bind(2U, buf_bokeh_a);
        bind(3U, buf_bokeh_b);
        update_ds(device, 4U, writes.data(), 0U, nullptr);
        bokeh_descriptors_dirty = false;
    }

    template <typename RecordFn>
    bool submitAndWaitOn(VkQueueHandle target_queue, VkCommandBufferHandle target_cb,
                         VkFenceHandle target_fence, bool is_video, RecordFn&& record_fn) {
        if (reset_cmd(target_cb, 0U) != 0) {
            return false;
        }
        VkCommandBufferBeginInfoRaw bi{};
        bi.sType = kVkStructureTypeCommandBufferBeginInfo;
        bi.flags = kVkCommandBufferUsageOneTimeSubmitBit;
        if (begin_cmd(target_cb, &bi) != 0) {
            return false;
        }
        record_fn(target_cb);
        if (end_cmd(target_cb) != 0) {
            return false;
        }
        if (reset_fences(device, 1U, &target_fence) != 0) {
            return false;
        }
        VkSubmitInfoRaw si{};
        si.sType = kVkStructureTypeSubmitInfo;
        si.commandBufferCount = 1U;
        si.pCommandBuffers = &target_cb;
        const int32_t submit_rc = queue_submit(target_queue, 1U, &si, target_fence);
        if (submit_rc != kVkSuccess) {
            if (submit_rc == kVkErrorDeviceLost) {
                compute_ready = false;
                video_ready = false;
                hdr_ready = false;
                bokeh_ready = false;
            }
            return false;
        }
        const int32_t wait_rc = wait_fences(device, 1U, &target_fence, 1U, kVkFenceTimeoutNs);
        if (wait_rc != kVkSuccess) {
            if (wait_rc == kVkErrorDeviceLost || wait_rc == kVkTimeout) {
                compute_ready = false;
                video_ready = false;
                hdr_ready = false;
                bokeh_ready = false;
            } else if (is_video && queue_wait_idle) {
                queue_wait_idle(target_queue);
            } else if (device_wait_idle) {
                device_wait_idle(device);
            }
            return false;
        }
        return true;
    }

    template <typename RecordFn>
    bool submitAndWait(RecordFn&& record_fn) {
        return submitAndWaitOn(queue, cmd_buf, fence, false, std::forward<RecordFn>(record_fn));
    }

    template <typename RecordFn>
    bool submitVideoAndWait(RecordFn&& record_fn) {
        if (video_has_dedicated_queue.load(std::memory_order_acquire) && video_queue &&
            video_cmd_buf && video_fence) {
            return submitAndWaitOn(video_queue, video_cmd_buf, video_fence, true,
                                   std::forward<RecordFn>(record_fn));
        }
        return submitAndWaitOn(queue, cmd_buf, fence, false, std::forward<RecordFn>(record_fn));
    }

    void recordHostReadBarrier(VkCommandBufferHandle cb) const {
        VkMemoryBarrierRaw mb{};
        mb.sType = kVkStructureTypeMemoryBarrier;
        mb.srcAccessMask = kVkAccessShaderWriteBit;
        mb.dstAccessMask = kVkAccessShaderReadBit | kVkAccessHostReadBit;
        cmd_barrier(cb, kVkPipelineStageComputeShaderBit,
                    kVkPipelineStageComputeShaderBit | kVkPipelineStageHostBit, 0U, 1U, &mb, 0U,
                    nullptr, 0U, nullptr);
    }

    void recordComputeBarrier(VkCommandBufferHandle cb) const {
        VkMemoryBarrierRaw mb{};
        mb.sType = kVkStructureTypeMemoryBarrier;
        mb.srcAccessMask = kVkAccessShaderWriteBit;
        mb.dstAccessMask = kVkAccessShaderReadBit | kVkAccessShaderWriteBit;
        cmd_barrier(cb, kVkPipelineStageComputeShaderBit, kVkPipelineStageComputeShaderBit, 0U, 1U,
                    &mb, 0U, nullptr, 0U, nullptr);
    }

    void recordTimestamp(VkCommandBufferHandle cb, uint32_t stage, uint32_t query) const {
        if (query_pool != 0 && cmd_write_timestamp) {
            cmd_write_timestamp(cb, stage, query_pool, query);
        }
    }

    void recordVideoTimestamp(VkCommandBufferHandle cb, uint32_t stage, uint32_t query) const {
        const VkQueryPoolHandle qp =
            video_has_dedicated_queue.load(std::memory_order_acquire) ? video_query_pool : query_pool;
        if (qp != 0 && cmd_write_timestamp) {
            cmd_write_timestamp(cb, stage, qp, query);
        }
    }

    bool readVideoTimestampRangeMs(double* out_ms) const {
        const VkQueryPoolHandle qp =
            video_has_dedicated_queue.load(std::memory_order_acquire) ? video_query_pool : query_pool;
        if (qp == 0 || !get_query_results || timestamp_period_ns <= 0.0f) {
            return false;
        }
        std::array<uint64_t, 2> ts{};
        if (get_query_results(device, qp, 0U, 2U, sizeof(ts), ts.data(), sizeof(uint64_t),
                              kVkQueryResult64Bit | kVkQueryResultWaitBit) != 0) {
            return false;
        }
        uint64_t diff = (ts[1] - ts[0]) & timestamp_mask;
        *out_ms = static_cast<double>(diff) * static_cast<double>(timestamp_period_ns) * 1e-6;
        return true;
    }

    bool readTimestampsMs(std::array<double, 5>* out_ms) const {
        if (query_pool == 0 || !get_query_results || timestamp_period_ns <= 0.0f) {
            return false;
        }
        std::array<uint64_t, 6> ts{};
        if (get_query_results(device, query_pool, 0U, 6U, sizeof(ts), ts.data(), sizeof(uint64_t),
                              kVkQueryResult64Bit | kVkQueryResultWaitBit) != 0) {
            return false;
        }
        const double tick_to_ms = static_cast<double>(timestamp_period_ns) * 1e-6;
        for (size_t i = 0; i < 5U; ++i) {
            uint64_t diff = (ts[i + 1U] - ts[i]) & timestamp_mask;
            (*out_ms)[i] = static_cast<double>(diff) * tick_to_ms;
        }
        return true;
    }

    void releaseAll() {
        if (device && device_wait_idle) {
            device_wait_idle(device);
        }
        if (device && compute_ready) {
            persistPipelineCache();
        }
        releaseAhbSlots();
        releaseDmabufSlots();
        releaseBuffers();
        releasePipelines();
        releaseShaders();
        if (device) {
            if (video_query_pool && destroy_query_pool) {
                destroy_query_pool(device, video_query_pool, nullptr);
            }
            if (video_fence && destroy_fence) {
                destroy_fence(device, video_fence, nullptr);
            }
            if (video_cmd_buf && video_cmd_pool && free_cmd_bufs) {
                free_cmd_bufs(device, video_cmd_pool, 1U, &video_cmd_buf);
            }
            if (video_cmd_pool && destroy_cmd_pool) {
                destroy_cmd_pool(device, video_cmd_pool, nullptr);
            }
            if (pipeline_cache && destroy_pipe_cache) {
                destroy_pipe_cache(device, pipeline_cache, nullptr);
            }
            if (query_pool && destroy_query_pool) {
                destroy_query_pool(device, query_pool, nullptr);
            }
            if (fence && destroy_fence) {
                destroy_fence(device, fence, nullptr);
            }
            if (cmd_buf && cmd_pool && free_cmd_bufs) {
                free_cmd_bufs(device, cmd_pool, 1U, &cmd_buf);
            }
            if (cmd_pool && destroy_cmd_pool) {
                destroy_cmd_pool(device, cmd_pool, nullptr);
            }
            if (destroy_device) {
                destroy_device(device, nullptr);
            }
        }
        video_has_dedicated_queue.store(false, std::memory_order_release);
        video_query_pool = 0;
        video_fence = 0;
        video_cmd_buf = nullptr;
        video_cmd_pool = 0;
        video_queue = nullptr;
        query_pool = 0;
        pipeline_cache = 0;
        pipeline_cache_path.clear();
        loaded_pipeline_cache_bytes.clear();
        fence = 0;
        cmd_buf = nullptr;
        cmd_pool = 0;
        queue = nullptr;
        device = nullptr;
        device_funcs_loaded = false;
        timestamp_period_ns = 0.0f;
        timestamp_mask = 0ULL;
        if (instance && destroy_instance) {
            destroy_instance(instance, nullptr);
            instance = nullptr;
        }
        if (lib) {
            ::dlclose(lib);
            lib = nullptr;
        }
        get_ahb_props = nullptr;
        ahb_acquire = nullptr;
        ahb_release = nullptr;
        ahb_describe = nullptr;
        ahb_import_supported = false;
        ahb_dedicated_only = false;
        if (ahb_lib) {
            ::dlclose(ahb_lib);
            ahb_lib = nullptr;
        }
        phys = nullptr;
    }

    RuntimeHandles() { ahb_slots.reserve(kMaxImportedAhbSlots); }

    ~RuntimeHandles() { releaseAll(); }
};

VulkanIspPipeline::VulkanIspPipeline(VulkanIspConfig cfg)
    : cfg_(std::move(cfg)), rt_(std::make_unique<RuntimeHandles>()) {}

VulkanIspPipeline::~VulkanIspPipeline() {
    shutdown();
}

Status VulkanIspPipeline::loadSpirvFile(const std::string& name, const std::string& path,
                                        SpirvShaderAsset* out_asset) {
    if (!out_asset || path.empty()) {
        return Status::Error(ErrorCode::InvalidArgument, "out_asset is null");
    }
    int flags = O_RDONLY | O_CLOEXEC;
#if defined(O_NOFOLLOW)
    flags |= O_NOFOLLOW;
#endif
    int fd = ::open(path.c_str(), flags);
    if (fd < 0) {
        return Status::Error(ErrorCode::NotFound, "missing SPIR-V shader: " + path);
    }
    struct stat st {};
    if (::fstat(fd, &st) != 0 || !S_ISREG(st.st_mode)) {
        ::close(fd);
        return Status::Error(ErrorCode::UnsupportedFormat, "non-regular SPIR-V shader: " + path);
    }
    if (st.st_size < 20 || (st.st_size % 4) != 0 ||
        static_cast<uint64_t>(st.st_size) > static_cast<uint64_t>(kMaxSpirvFileBytes)) {
        ::close(fd);
        return Status::Error(ErrorCode::UnsupportedFormat, "invalid SPIR-V file size: " + path);
    }
    const size_t total = static_cast<size_t>(st.st_size);
    SpirvShaderAsset asset;
    asset.name = name;
    asset.path = path;
    asset.byte_size = total;
    asset.words.resize(total / 4U);
    uint8_t* dst = reinterpret_cast<uint8_t*>(asset.words.data());
    size_t done = 0;
    while (done < total) {
        ssize_t n = ::read(fd, dst + done, total - done);
        if (n < 0) {
            if (errno == EINTR) {
                continue;
            }
            ::close(fd);
            return Status::Error(ErrorCode::IoError, "failed reading SPIR-V shader: " + path);
        }
        if (n == 0) {
            ::close(fd);
            return Status::Error(ErrorCode::IoError, "truncated SPIR-V shader: " + path);
        }
        done += static_cast<size_t>(n);
    }
    ::close(fd);
    if (asset.words[0] != kSpirvMagic) {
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

#if defined(__ANDROID__)
    static const std::array<const char*, 1> kCandidates = {
        "libvulkan.so",
    };
#else
    static const std::array<const char*, 5> kCandidates = {
        "libvulkan.so.1",
        "libvulkan.so",
        "libvulkan.1.dylib",
        "/usr/local/lib/libvulkan.1.dylib",
        "/opt/homebrew/lib/libvulkan.1.dylib",
    };
#endif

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

    uint32_t req_api = kVkApiVersion11;
    auto enum_instance_version = reinterpret_cast<PfnEnumerateInstanceVersion>(
        get_proc(nullptr, "vkEnumerateInstanceVersion"));
    if (enum_instance_version) {
        uint32_t loader_api = 0U;
        if (enum_instance_version(&loader_api) == 0) {
            if (loader_api >= kVkApiVersion13) {
                req_api = kVkApiVersion13;
            } else if (loader_api >= kVkApiVersion11) {
                req_api = kVkApiVersion11;
            } else {
                req_api = 1U << 22U;
            }
        }
    } else {
        req_api = 1U << 22U;
    }

    VkApplicationInfoRaw app{};
    app.sType = kVkStructureTypeApplicationInfo;
    app.pApplicationName = "mindone_open_camera";
    app.applicationVersion = 1U;
    app.pEngineName = "mindone_isp";
    app.engineVersion = 1U;
    app.apiVersion = req_api;

    VkInstanceCreateInfoRaw ici{};
    ici.sType = kVkStructureTypeInstanceCreateInfo;
    ici.pApplicationInfo = &app;

    if (create_instance(&ici, nullptr, &rt_->instance) != 0 || !rt_->instance) {
        rt_->instance = nullptr;
        if (req_api > kVkApiVersion11) {
            app.apiVersion = kVkApiVersion11;
            if (create_instance(&ici, nullptr, &rt_->instance) != 0 || !rt_->instance) {
                rt_->instance = nullptr;
            }
        }
        if (!rt_->instance) {
            rt_->releaseAll();
            return Status::Ok();
        }
    }

    rt_->destroy_instance =
        reinterpret_cast<PfnDestroyInstance>(get_proc(rt_->instance, "vkDestroyInstance"));
    auto enum_devs = reinterpret_cast<PfnEnumeratePhysicalDevices>(
        get_proc(rt_->instance, "vkEnumeratePhysicalDevices"));
    auto get_props = reinterpret_cast<PfnGetPhysicalDeviceProperties>(
        get_proc(rt_->instance, "vkGetPhysicalDeviceProperties"));
    auto get_mem_props = reinterpret_cast<PfnGetPhysicalDeviceMemoryProperties>(
        get_proc(rt_->instance, "vkGetPhysicalDeviceMemoryProperties"));
    auto get_qfams = reinterpret_cast<PfnGetQueueFamilies>(
        get_proc(rt_->instance, "vkGetPhysicalDeviceQueueFamilyProperties"));
    auto create_dev =
        reinterpret_cast<PfnCreateDevice>(get_proc(rt_->instance, "vkCreateDevice"));
    auto get_dev_proc =
        reinterpret_cast<PfnGetDeviceProcAddr>(get_proc(rt_->instance, "vkGetDeviceProcAddr"));
    auto enum_dev_exts = reinterpret_cast<PfnEnumerateDeviceExtensionProperties>(
        get_proc(rt_->instance, "vkEnumerateDeviceExtensionProperties"));

    if (!rt_->destroy_instance || !enum_devs || !get_props || !get_mem_props || !get_qfams ||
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

    struct DevCandidate {
        VkPhysicalDeviceHandle handle = nullptr;
        uint32_t queue_family = 0;
        uint32_t queue_count = 1;
        uint32_t ts_valid_bits = 0;
        int score = 0;
        VkPhysicalDevicePropertiesRaw props{};
    };
    std::vector<DevCandidate> candidates;
    for (VkPhysicalDeviceHandle cand_dev : devs) {
        uint32_t qcount = 0;
        get_qfams(cand_dev, &qcount, nullptr);
        if (qcount == 0) continue;
        std::vector<VkQueueFamilyPropertiesRaw> qprops(qcount);
        get_qfams(cand_dev, &qcount, qprops.data());
        for (uint32_t qi = 0; qi < qcount; ++qi) {
            if ((qprops[qi].queueFlags & kVkQueueComputeBit) != 0U) {
                DevCandidate dc;
                dc.handle = cand_dev;
                dc.queue_family = qi;
                dc.queue_count = std::max<uint32_t>(1U, qprops[qi].queueCount);
                dc.ts_valid_bits = qprops[qi].timestampValidBits;
                get_props(cand_dev, &dc.props);
                if (dc.props.deviceType == 2U) dc.score = 40;
                else if (dc.props.deviceType == 1U) dc.score = 30;
                else if (dc.props.deviceType == 3U) dc.score = 20;
                else dc.score = 10;
                candidates.push_back(dc);
                break;
            }
        }
    }
    std::stable_sort(candidates.begin(), candidates.end(),
                     [](const DevCandidate& a, const DevCandidate& b) { return a.score > b.score; });

    auto loadDevFn = [&](const char* name) -> PfnVoid {
        PfnVoid fn = nullptr;
        if (get_dev_proc && rt_->device) {
            fn = get_dev_proc(rt_->device, name);
        }
        if (!fn && rt_->instance) {
            fn = get_proc(rt_->instance, name);
        }
        return fn;
    };

    auto deviceHasExtension = [&](VkPhysicalDeviceHandle dev, const char* name) -> bool {
        if (!enum_dev_exts) {
            return false;
        }
        uint32_t ext_count = 0;
        if (enum_dev_exts(dev, nullptr, &ext_count, nullptr) != 0 || ext_count == 0U) {
            return false;
        }
        std::vector<VkExtensionPropertiesRaw> exts(ext_count);
        if (enum_dev_exts(dev, nullptr, &ext_count, exts.data()) != 0) {
            return false;
        }
        for (uint32_t i = 0; i < ext_count && i < exts.size(); ++i) {
            exts[i].extensionName[kVkMaxExtensionNameSize - 1U] = '\0';
            if (std::strcmp(exts[i].extensionName, name) == 0) {
                return true;
            }
        }
        return false;
    };

    for (const auto& cand : candidates) {
        const uint32_t req_queues = std::min<uint32_t>(2U, cand.queue_count);
        const float prios[2] = {0.5f, 1.0f};
        VkDeviceQueueGlobalPriorityCreateInfoKhrRaw gprio{};
        gprio.sType = kVkStructureTypeDeviceQueueGlobalPriorityCreateInfoKhr;
        gprio.globalPriority = kVkQueueGlobalPriorityLowKhr;
        VkDeviceQueueCreateInfoRaw qci{};
        qci.sType = kVkStructureTypeDeviceQueueCreateInfo;
        qci.queueFamilyIndex = cand.queue_family;
        qci.queueCount = req_queues;
        qci.pQueuePriorities = prios;

        std::vector<const char*> wanted_exts;
        bool ahb_wanted = false;
        bool ahb_dedicated_only = false;
        bool dmabuf_wanted = false;
        bool dmabuf_dedicated_only = false;
        bool gprio_wanted = false;
        if (deviceHasExtension(cand.handle, kGlobalPriorityKhrExtensionName)) {
            gprio_wanted = true;
            wanted_exts.push_back(kGlobalPriorityKhrExtensionName);
            qci.pNext = &gprio;
        } else if (deviceHasExtension(cand.handle, kGlobalPriorityExtExtensionName)) {
            gprio_wanted = true;
            wanted_exts.push_back(kGlobalPriorityExtExtensionName);
            qci.pNext = &gprio;
        }
        if (app.apiVersion >= kVkApiVersion11 && cand.props.apiVersion >= kVkApiVersion11) {
            auto get_ext_buf_props =
                reinterpret_cast<PfnGetPhysicalDeviceExternalBufferProperties>(
                    get_proc(rt_->instance, "vkGetPhysicalDeviceExternalBufferProperties"));
            if (get_ext_buf_props) {
                if (deviceHasExtension(cand.handle, kAhbExtensionName) &&
                    deviceHasExtension(cand.handle, kQueueFamilyForeignExtensionName)) {
                    VkPhysicalDeviceExternalBufferInfoRaw ebi{};
                    ebi.sType = kVkStructureTypePhysicalDeviceExternalBufferInfo;
                    ebi.usage = kVkBufferUsageStorageBufferBit;
                    ebi.handleType = kVkExternalMemoryHandleTypeAndroidHardwareBufferBit;
                    VkExternalBufferPropertiesRaw ebp{};
                    ebp.sType = kVkStructureTypeExternalBufferProperties;
                    get_ext_buf_props(cand.handle, &ebi, &ebp);
                    const uint32_t ext_features = ebp.externalMemoryProperties.externalMemoryFeatures;
                    if ((ext_features & kVkExternalMemoryFeatureImportableBit) != 0U) {
                        ahb_wanted = true;
                        ahb_dedicated_only =
                            (ext_features & kVkExternalMemoryFeatureDedicatedOnlyBit) != 0U;
                        wanted_exts.push_back(kAhbExtensionName);
                        wanted_exts.push_back(kQueueFamilyForeignExtensionName);
                    }
                }
                if (deviceHasExtension(cand.handle, kExtMemFdExtensionName) &&
                    deviceHasExtension(cand.handle, kExtMemDmabufExtensionName)) {
                    VkPhysicalDeviceExternalBufferInfoRaw ebi{};
                    ebi.sType = kVkStructureTypePhysicalDeviceExternalBufferInfo;
                    ebi.usage = kVkBufferUsageStorageBufferBit;
                    ebi.handleType = kVkExternalMemoryHandleTypeDmabufBitExt;
                    VkExternalBufferPropertiesRaw ebp{};
                    ebp.sType = kVkStructureTypeExternalBufferProperties;
                    get_ext_buf_props(cand.handle, &ebi, &ebp);
                    const uint32_t ext_features = ebp.externalMemoryProperties.externalMemoryFeatures;
                    if ((ext_features & kVkExternalMemoryFeatureImportableBit) != 0U) {
                        dmabuf_wanted = true;
                        dmabuf_dedicated_only =
                            (ext_features & kVkExternalMemoryFeatureDedicatedOnlyBit) != 0U;
                        wanted_exts.push_back(kExtMemFdExtensionName);
                        wanted_exts.push_back(kExtMemDmabufExtensionName);
                    }
                }
            }
        }

        VkDeviceCreateInfoRaw dci{};
        dci.sType = kVkStructureTypeDeviceCreateInfo;
        dci.queueCreateInfoCount = 1U;
        dci.pQueueCreateInfos = &qci;
        dci.enabledExtensionCount = static_cast<uint32_t>(wanted_exts.size());
        dci.ppEnabledExtensionNames = wanted_exts.empty() ? nullptr : wanted_exts.data();

        bool ahb_ext_enabled = ahb_wanted;
        bool dmabuf_ext_enabled = dmabuf_wanted;
        if (create_dev(cand.handle, &dci, nullptr, &rt_->device) != 0 || !rt_->device) {
            rt_->device = nullptr;
            if (gprio_wanted) {
                qci.pNext = nullptr;
                std::vector<const char*> ext_no_gprio;
                ext_no_gprio.reserve(wanted_exts.size());
                for (const char* ext : wanted_exts) {
                    if (std::strcmp(ext, kGlobalPriorityKhrExtensionName) != 0 &&
                        std::strcmp(ext, kGlobalPriorityExtExtensionName) != 0) {
                        ext_no_gprio.push_back(ext);
                    }
                }
                dci.enabledExtensionCount = static_cast<uint32_t>(ext_no_gprio.size());
                dci.ppEnabledExtensionNames =
                    ext_no_gprio.empty() ? nullptr : ext_no_gprio.data();
                if (create_dev(cand.handle, &dci, nullptr, &rt_->device) != 0 || !rt_->device) {
                    rt_->device = nullptr;
                }
            }
            if (!rt_->device) {
                if (wanted_exts.empty()) {
                    continue;
                }
                qci.pNext = nullptr;
                ahb_ext_enabled = false;
                ahb_dedicated_only = false;
                dmabuf_ext_enabled = false;
                dmabuf_dedicated_only = false;
                dci.enabledExtensionCount = 0U;
                dci.ppEnabledExtensionNames = nullptr;
                if (create_dev(cand.handle, &dci, nullptr, &rt_->device) != 0 || !rt_->device) {
                    rt_->device = nullptr;
                    continue;
                }
            }
        }

        rt_->phys = cand.handle;
        rt_->queue_family = cand.queue_family;
        get_mem_props(cand.handle, &rt_->mem_props);

        const uint8_t* prop_bytes = reinterpret_cast<const uint8_t*>(&cand.props);
        uint32_t max_ssbo = 0;
        uint64_t min_ssbo_align = 0;
        uint32_t ts_compute = 0;
        float ts_period = 0.0f;
        uint64_t atom_sz = 0;
        std::memcpy(&max_ssbo, prop_bytes + 324U, sizeof(uint32_t));
        std::memcpy(&min_ssbo_align, prop_bytes + 624U, sizeof(uint64_t));
        std::memcpy(&ts_compute, prop_bytes + 716U, sizeof(uint32_t));
        std::memcpy(&ts_period, prop_bytes + 720U, sizeof(float));
        std::memcpy(&atom_sz, prop_bytes + 792U, sizeof(uint64_t));
        rt_->max_storage_buffer_range = max_ssbo >= (16U * 1024U * 1024U)
                                            ? max_ssbo
                                            : (128U * 1024U * 1024U);
        rt_->min_ssbo_offset_align = min_ssbo_align > 0ULL ? min_ssbo_align : 256ULL;
        rt_->non_coherent_atom_size = atom_sz > 0ULL ? atom_sz : 64ULL;

        rt_->destroy_device = reinterpret_cast<PfnDestroyDevice>(loadDevFn("vkDestroyDevice"));
        rt_->device_wait_idle = reinterpret_cast<PfnDeviceWaitIdle>(loadDevFn("vkDeviceWaitIdle"));
        rt_->queue_wait_idle = reinterpret_cast<PfnQueueWaitIdle>(loadDevFn("vkQueueWaitIdle"));
        rt_->get_device_queue = reinterpret_cast<PfnGetDeviceQueue>(loadDevFn("vkGetDeviceQueue"));
        rt_->create_shader =
            reinterpret_cast<PfnCreateShaderModule>(loadDevFn("vkCreateShaderModule"));
        rt_->destroy_shader =
            reinterpret_cast<PfnDestroyShaderModule>(loadDevFn("vkDestroyShaderModule"));
        rt_->create_ds_layout = reinterpret_cast<PfnCreateDescriptorSetLayout>(
            loadDevFn("vkCreateDescriptorSetLayout"));
        rt_->destroy_ds_layout = reinterpret_cast<PfnDestroyDescriptorSetLayout>(
            loadDevFn("vkDestroyDescriptorSetLayout"));
        rt_->create_pipe_layout =
            reinterpret_cast<PfnCreatePipelineLayout>(loadDevFn("vkCreatePipelineLayout"));
        rt_->destroy_pipe_layout =
            reinterpret_cast<PfnDestroyPipelineLayout>(loadDevFn("vkDestroyPipelineLayout"));
        rt_->create_pipe_cache =
            reinterpret_cast<PfnCreatePipelineCache>(loadDevFn("vkCreatePipelineCache"));
        rt_->destroy_pipe_cache =
            reinterpret_cast<PfnDestroyPipelineCache>(loadDevFn("vkDestroyPipelineCache"));
        rt_->get_pipe_cache_data =
            reinterpret_cast<PfnGetPipelineCacheData>(loadDevFn("vkGetPipelineCacheData"));
        rt_->create_compute_pipelines =
            reinterpret_cast<PfnCreateComputePipelines>(loadDevFn("vkCreateComputePipelines"));
        rt_->destroy_pipeline =
            reinterpret_cast<PfnDestroyPipeline>(loadDevFn("vkDestroyPipeline"));
        rt_->create_buffer = reinterpret_cast<PfnCreateBuffer>(loadDevFn("vkCreateBuffer"));
        rt_->destroy_buffer = reinterpret_cast<PfnDestroyBuffer>(loadDevFn("vkDestroyBuffer"));
        rt_->get_buf_mem_req = reinterpret_cast<PfnGetBufferMemoryRequirements>(
            loadDevFn("vkGetBufferMemoryRequirements"));
        rt_->allocate_memory =
            reinterpret_cast<PfnAllocateMemory>(loadDevFn("vkAllocateMemory"));
        rt_->free_memory = reinterpret_cast<PfnFreeMemory>(loadDevFn("vkFreeMemory"));
        rt_->bind_buffer_memory =
            reinterpret_cast<PfnBindBufferMemory>(loadDevFn("vkBindBufferMemory"));
        rt_->map_memory = reinterpret_cast<PfnMapMemory>(loadDevFn("vkMapMemory"));
        rt_->unmap_memory = reinterpret_cast<PfnUnmapMemory>(loadDevFn("vkUnmapMemory"));
        rt_->flush_mem =
            reinterpret_cast<PfnFlushMappedMemoryRanges>(loadDevFn("vkFlushMappedMemoryRanges"));
        rt_->invalidate_mem = reinterpret_cast<PfnInvalidateMappedMemoryRanges>(
            loadDevFn("vkInvalidateMappedMemoryRanges"));
        rt_->create_ds_pool =
            reinterpret_cast<PfnCreateDescriptorPool>(loadDevFn("vkCreateDescriptorPool"));
        rt_->destroy_ds_pool =
            reinterpret_cast<PfnDestroyDescriptorPool>(loadDevFn("vkDestroyDescriptorPool"));
        rt_->alloc_ds =
            reinterpret_cast<PfnAllocateDescriptorSets>(loadDevFn("vkAllocateDescriptorSets"));
        rt_->update_ds =
            reinterpret_cast<PfnUpdateDescriptorSets>(loadDevFn("vkUpdateDescriptorSets"));
        rt_->create_cmd_pool =
            reinterpret_cast<PfnCreateCommandPool>(loadDevFn("vkCreateCommandPool"));
        rt_->destroy_cmd_pool =
            reinterpret_cast<PfnDestroyCommandPool>(loadDevFn("vkDestroyCommandPool"));
        rt_->alloc_cmd_bufs =
            reinterpret_cast<PfnAllocateCommandBuffers>(loadDevFn("vkAllocateCommandBuffers"));
        rt_->free_cmd_bufs =
            reinterpret_cast<PfnFreeCommandBuffers>(loadDevFn("vkFreeCommandBuffers"));
        rt_->begin_cmd =
            reinterpret_cast<PfnBeginCommandBuffer>(loadDevFn("vkBeginCommandBuffer"));
        rt_->end_cmd = reinterpret_cast<PfnEndCommandBuffer>(loadDevFn("vkEndCommandBuffer"));
        rt_->reset_cmd =
            reinterpret_cast<PfnResetCommandBuffer>(loadDevFn("vkResetCommandBuffer"));
        rt_->cmd_bind_pipeline =
            reinterpret_cast<PfnCmdBindPipeline>(loadDevFn("vkCmdBindPipeline"));
        rt_->cmd_bind_ds =
            reinterpret_cast<PfnCmdBindDescriptorSets>(loadDevFn("vkCmdBindDescriptorSets"));
        rt_->cmd_push_constants =
            reinterpret_cast<PfnCmdPushConstants>(loadDevFn("vkCmdPushConstants"));
        rt_->cmd_dispatch = reinterpret_cast<PfnCmdDispatch>(loadDevFn("vkCmdDispatch"));
        rt_->cmd_barrier =
            reinterpret_cast<PfnCmdPipelineBarrier>(loadDevFn("vkCmdPipelineBarrier"));
        rt_->create_fence = reinterpret_cast<PfnCreateFence>(loadDevFn("vkCreateFence"));
        rt_->destroy_fence = reinterpret_cast<PfnDestroyFence>(loadDevFn("vkDestroyFence"));
        rt_->wait_fences = reinterpret_cast<PfnWaitForFences>(loadDevFn("vkWaitForFences"));
        rt_->reset_fences = reinterpret_cast<PfnResetFences>(loadDevFn("vkResetFences"));
        rt_->queue_submit = reinterpret_cast<PfnQueueSubmit>(loadDevFn("vkQueueSubmit"));

        rt_->create_query_pool =
            reinterpret_cast<PfnCreateQueryPool>(loadDevFn("vkCreateQueryPool"));
        rt_->destroy_query_pool =
            reinterpret_cast<PfnDestroyQueryPool>(loadDevFn("vkDestroyQueryPool"));
        rt_->cmd_reset_query_pool =
            reinterpret_cast<PfnCmdResetQueryPool>(loadDevFn("vkCmdResetQueryPool"));
        rt_->cmd_write_timestamp =
            reinterpret_cast<PfnCmdWriteTimestamp>(loadDevFn("vkCmdWriteTimestamp"));
        rt_->get_query_results =
            reinterpret_cast<PfnGetQueryPoolResults>(loadDevFn("vkGetQueryPoolResults"));

        if (ahb_ext_enabled) {
            rt_->get_ahb_props = reinterpret_cast<PfnGetAhbProperties>(
                loadDevFn("vkGetAndroidHardwareBufferPropertiesANDROID"));
            if (rt_->get_ahb_props) {
                rt_->loadAhbSymbols();
                rt_->ahb_import_supported = rt_->ahb_acquire != nullptr &&
                                            rt_->ahb_release != nullptr &&
                                            rt_->ahb_describe != nullptr;
                rt_->ahb_dedicated_only = rt_->ahb_import_supported && ahb_dedicated_only;
            }
        }
        if (dmabuf_ext_enabled) {
            rt_->get_mem_fd_props = reinterpret_cast<PfnGetMemoryFdProperties>(
                loadDevFn("vkGetMemoryFdPropertiesKHR"));
            if (rt_->get_mem_fd_props) {
                rt_->dmabuf_import_supported = true;
                rt_->dmabuf_dedicated_only = dmabuf_dedicated_only;
            }
        }

        bool all_ok = rt_->destroy_device && rt_->device_wait_idle && rt_->get_device_queue &&
                      rt_->create_shader && rt_->destroy_shader && rt_->create_ds_layout &&
                      rt_->destroy_ds_layout && rt_->create_pipe_layout &&
                      rt_->destroy_pipe_layout && rt_->create_compute_pipelines &&
                      rt_->destroy_pipeline && rt_->create_buffer && rt_->destroy_buffer &&
                      rt_->get_buf_mem_req && rt_->allocate_memory && rt_->free_memory &&
                      rt_->bind_buffer_memory && rt_->map_memory && rt_->unmap_memory &&
                      rt_->flush_mem && rt_->invalidate_mem && rt_->create_ds_pool &&
                      rt_->destroy_ds_pool && rt_->alloc_ds && rt_->update_ds &&
                      rt_->create_cmd_pool && rt_->destroy_cmd_pool && rt_->alloc_cmd_bufs &&
                      rt_->free_cmd_bufs && rt_->begin_cmd && rt_->end_cmd && rt_->reset_cmd &&
                      rt_->cmd_bind_pipeline && rt_->cmd_bind_ds && rt_->cmd_push_constants &&
                      rt_->cmd_dispatch && rt_->cmd_barrier && rt_->create_fence &&
                      rt_->destroy_fence && rt_->wait_fences && rt_->reset_fences &&
                      rt_->queue_submit;
        if (!all_ok) {
            rt_->releaseAll();
            return Status::Ok();
        }

        rt_->get_device_queue(rt_->device, cand.queue_family, 0U, &rt_->queue);
        if (!rt_->queue) {
            rt_->releaseAll();
            return Status::Ok();
        }

        VkCommandPoolCreateInfoRaw cpci{};
        cpci.sType = kVkStructureTypeCommandPoolCreateInfo;
        cpci.flags = kVkCommandPoolCreateResetCommandBufferBit;
        cpci.queueFamilyIndex = cand.queue_family;
        if (rt_->create_cmd_pool(rt_->device, &cpci, nullptr, &rt_->cmd_pool) != 0 ||
            rt_->cmd_pool == 0) {
            rt_->releaseAll();
            return Status::Ok();
        }

        VkCommandBufferAllocateInfoRaw cbai{};
        cbai.sType = kVkStructureTypeCommandBufferAllocateInfo;
        cbai.commandPool = rt_->cmd_pool;
        cbai.level = kVkCommandBufferLevelPrimary;
        cbai.commandBufferCount = 1U;
        if (rt_->alloc_cmd_bufs(rt_->device, &cbai, &rt_->cmd_buf) != 0 || !rt_->cmd_buf) {
            rt_->releaseAll();
            return Status::Ok();
        }

        VkFenceCreateInfoRaw fci{};
        fci.sType = kVkStructureTypeFenceCreateInfo;
        if (rt_->create_fence(rt_->device, &fci, nullptr, &rt_->fence) != 0 || rt_->fence == 0) {
            rt_->releaseAll();
            return Status::Ok();
        }

        if (rt_->create_pipe_cache && rt_->destroy_pipe_cache) {
            rt_->pipeline_cache_path = RuntimeHandles::resolvePipelineCachePath();
            rt_->loaded_pipeline_cache_bytes =
                RuntimeHandles::readPipelineCacheFile(rt_->pipeline_cache_path);
            VkPipelineCacheCreateInfoRaw pcci{};
            pcci.sType = kVkStructureTypePipelineCacheCreateInfo;
            if (!rt_->loaded_pipeline_cache_bytes.empty()) {
                pcci.initialDataSize = rt_->loaded_pipeline_cache_bytes.size();
                pcci.pInitialData = rt_->loaded_pipeline_cache_bytes.data();
            }
            if (rt_->create_pipe_cache(rt_->device, &pcci, nullptr, &rt_->pipeline_cache) != 0) {
                rt_->loaded_pipeline_cache_bytes.clear();
                pcci.initialDataSize = 0U;
                pcci.pInitialData = nullptr;
                if (rt_->create_pipe_cache(rt_->device, &pcci, nullptr, &rt_->pipeline_cache) !=
                    0) {
                    rt_->pipeline_cache = 0;
                }
            }
        }

        if (rt_->create_query_pool && rt_->destroy_query_pool && rt_->cmd_reset_query_pool &&
            rt_->cmd_write_timestamp && rt_->get_query_results && ts_compute != 0U &&
            cand.ts_valid_bits > 0U && ts_period > 0.0f && std::isfinite(ts_period)) {
            VkQueryPoolCreateInfoRaw qpci{};
            qpci.sType = kVkStructureTypeQueryPoolCreateInfo;
            qpci.queryType = kVkQueryTypeTimestamp;
            qpci.queryCount = 6U;
            if (rt_->create_query_pool(rt_->device, &qpci, nullptr, &rt_->query_pool) == 0 &&
                rt_->query_pool != 0) {
                rt_->timestamp_period_ns = ts_period;
                rt_->timestamp_mask = (cand.ts_valid_bits >= 64U)
                                          ? ~0ULL
                                          : ((1ULL << cand.ts_valid_bits) - 1ULL);
            }
        }

        if (req_queues >= 2U) {
            rt_->get_device_queue(rt_->device, cand.queue_family, 1U, &rt_->video_queue);
            if (rt_->video_queue) {
                VkCommandPoolCreateInfoRaw vcpci{};
                vcpci.sType = kVkStructureTypeCommandPoolCreateInfo;
                vcpci.flags = kVkCommandPoolCreateResetCommandBufferBit;
                vcpci.queueFamilyIndex = cand.queue_family;
                if (rt_->create_cmd_pool(rt_->device, &vcpci, nullptr, &rt_->video_cmd_pool) == 0 &&
                    rt_->video_cmd_pool != 0) {
                    VkCommandBufferAllocateInfoRaw vcbai{};
                    vcbai.sType = kVkStructureTypeCommandBufferAllocateInfo;
                    vcbai.commandPool = rt_->video_cmd_pool;
                    vcbai.level = kVkCommandBufferLevelPrimary;
                    vcbai.commandBufferCount = 1U;
                    VkFenceCreateInfoRaw vfci{};
                    vfci.sType = kVkStructureTypeFenceCreateInfo;
                    if (rt_->alloc_cmd_bufs(rt_->device, &vcbai, &rt_->video_cmd_buf) == 0 &&
                        rt_->video_cmd_buf &&
                        rt_->create_fence(rt_->device, &vfci, nullptr, &rt_->video_fence) == 0 &&
                        rt_->video_fence != 0) {
                        if (rt_->query_pool != 0 && rt_->create_query_pool) {
                            VkQueryPoolCreateInfoRaw vqpci{};
                            vqpci.sType = kVkStructureTypeQueryPoolCreateInfo;
                            vqpci.queryType = kVkQueryTypeTimestamp;
                            vqpci.queryCount = 2U;
                            if (rt_->create_query_pool(rt_->device, &vqpci, nullptr,
                                                       &rt_->video_query_pool) != 0) {
                                rt_->video_query_pool = 0;
                            }
                        }
                        rt_->video_has_dedicated_queue.store(true, std::memory_order_release);
                    }
                }
            }
        }

        rt_->device_funcs_loaded = true;
        info_.device_ready = true;
        info_.using_cpu_fallback = true;
        std::array<char, 256> dev_name{};
        std::memcpy(dev_name.data(), cand.props.deviceName, 255U);
        dev_name[255] = '\0';
        info_.device_name = dev_name.data();
        info_.api_version = cand.props.apiVersion;
        info_.compute_queue_family = cand.queue_family;
        info_.max_storage_buffer_range = rt_->max_storage_buffer_range;
        info_.ahb_import_supported = rt_->ahb_import_supported;
        info_.dmabuf_import_supported = rt_->dmabuf_import_supported;
        return Status::Ok();
    }

    rt_->releaseAll();
    return Status::Ok();
}

Status VulkanIspPipeline::loadAllShaderAssetsLocked() {
    std::scoped_lock<std::mutex, std::mutex> lock(rt_->gpu_mu, rt_->video_mu);
    shaders_.clear();
    if (rt_->device && rt_->device_wait_idle) {
        rt_->device_wait_idle(rt_->device);
    }
    rt_->releasePipelines();
    rt_->releaseShaders();

    const bool writable_ok = allowWritableShaderOverride();
    std::vector<std::string> search_dirs;
    search_dirs.reserve(cfg_.shader_search_dirs.size() + 1U);
    if (writable_ok) {
        if (const char* env_dir = std::getenv("MINDONE_SHADER_DIR"); env_dir && env_dir[0] != '\0') {
            search_dirs.emplace_back(env_dir);
        }
        for (const auto& dir : cfg_.shader_search_dirs) {
            if (!dir.empty() && isWritableDataDir(dir)) {
                search_dirs.push_back(dir);
            }
        }
    }
    for (const auto& dir : cfg_.shader_search_dirs) {
        if (dir.empty() || isWritableDataDir(dir)) continue;
        search_dirs.push_back(dir);
    }
    for (size_t idx = 0; idx < kShaderNames.size(); ++idx) {
        const char* name = kShaderNames[idx];
        std::string filename = std::string(name) + ".spv";
        bool found = false;
        for (const auto& dir : search_dirs) {
            if (dir.empty()) continue;
            fs::path cand = fs::path(dir) / filename;
            std::error_code ec;
            if (!fs::exists(cand, ec) || ec) continue;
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
                        rt_->shader_modules[idx] = mod;
                    }
                }
                shaders_.push_back(std::move(asset));
                found = true;
                break;
            }
        }
        if (!found && cfg_.require_all_shaders) {
            rt_->releaseShaders();
            shaders_.clear();
            info_.loaded_shader_count = 0U;
            info_.using_cpu_fallback = true;
            loaded_shader_count_.store(0U, std::memory_order_release);
            return Status::Error(ErrorCode::NotFound, "required SPIR-V shader missing: " + filename);
        }
    }
    info_.loaded_shader_count = static_cast<uint32_t>(shaders_.size());
    loaded_shader_count_.store(info_.loaded_shader_count, std::memory_order_release);
    if (rt_->device && rt_->device_funcs_loaded && !cfg_.force_cpu_fallback) {
        rt_->buildComputePipelines();
        if (rt_->compute_ready) {
            rt_->persistPipelineCache();
        }
        if (rt_->video_ready) {
            (void)rt_->ensureBuffer(rt_->buf_vid_ubo, sizeof(VideoParamsUbo),
                                    kVkBufferUsageUniformBufferBit, BufferAccess::Upload,
                                    &rt_->video_descriptors_dirty);
            (void)rt_->ensureBuffer(rt_->buf_vid_lsc, 17ULL * 17ULL * 4ULL * sizeof(float),
                                    kVkBufferUsageStorageBufferBit, BufferAccess::Upload,
                                    &rt_->video_descriptors_dirty);
            (void)rt_->ensureBuffer(rt_->buf_vid_homog, 32ULL * 12ULL * sizeof(float),
                                    kVkBufferUsageStorageBufferBit, BufferAccess::Upload,
                                    &rt_->video_descriptors_dirty);
            (void)rt_->ensureBuffer(rt_->buf_vid_ae, 516ULL * sizeof(uint32_t),
                                    kVkBufferUsageStorageBufferBit, BufferAccess::Upload,
                                    &rt_->video_descriptors_dirty);
            (void)rt_->ensureBuffer(rt_->buf_vid_3a_stats, 3840ULL * sizeof(float),
                                    kVkBufferUsageStorageBufferBit, BufferAccess::Readback,
                                    &rt_->video_descriptors_dirty);
        }
        info_.using_cpu_fallback = !rt_->compute_ready;
    } else {
        info_.using_cpu_fallback = true;
    }
    return Status::Ok();
}

Status VulkanIspPipeline::initializeLocked() {
    if (initialized_.load(std::memory_order_acquire)) {
        return Status::Ok();
    }
    Status pst;
    {
        std::scoped_lock<std::mutex, std::mutex> glock(rt_->gpu_mu, rt_->video_mu);
        pst = probeVulkanDevice();
    }
    if (!pst.ok()) {
        return pst;
    }
    Status sst = loadAllShaderAssetsLocked();
    if (!sst.ok()) {
        std::scoped_lock<std::mutex, std::mutex> glock(rt_->gpu_mu, rt_->video_mu);
        rt_->releaseAll();
        info_ = {};
        info_.using_cpu_fallback = true;
        loaded_shader_count_.store(0U, std::memory_order_release);
        return sst;
    }
    initialized_.store(true, std::memory_order_release);
    return Status::Ok();
}

Status VulkanIspPipeline::initialize() {
    if (initialized_.load(std::memory_order_acquire)) {
        return Status::Ok();
    }
    std::lock_guard<std::mutex> lock(state_mu_);
    return initializeLocked();
}

Status VulkanIspPipeline::reloadShaders() {
    std::lock_guard<std::mutex> lock(state_mu_);
    if (!initialized_.load(std::memory_order_acquire)) {
        return initializeLocked();
    }
    return loadAllShaderAssetsLocked();
}

void VulkanIspPipeline::shutdown() {
    std::lock_guard<std::mutex> lock(state_mu_);
    if (rt_) {
        std::scoped_lock<std::mutex, std::mutex> glock(rt_->gpu_mu, rt_->video_mu);
        rt_->releaseAll();
    }
    shaders_.clear();
    info_ = {};
    info_.using_cpu_fallback = true;
    loaded_shader_count_.store(0U, std::memory_order_release);
    hdr_buffers_warm_.store(false, std::memory_order_release);
    hdr_last_used_ns_.store(0ULL, std::memory_order_release);
    bokeh_buffers_warm_.store(false, std::memory_order_release);
    bokeh_last_used_ns_.store(0ULL, std::memory_order_release);
    initialized_.store(false, std::memory_order_release);
}

VulkanDeviceInfo VulkanIspPipeline::deviceInfo() const {
    std::lock_guard<std::mutex> lock(state_mu_);
    return info_;
}

VulkanPassTimings VulkanIspPipeline::lastTimings() const {
    std::lock_guard<std::mutex> lock(timings_mu_);
    return last_timings_;
}

float VulkanIspPipeline::lastVideoAeGain() const {
    return video_ae_gain_.load(std::memory_order_acquire);
}

std::vector<SpirvShaderAsset> VulkanIspPipeline::loadedShaders() const {
    std::lock_guard<std::mutex> lock(state_mu_);
    return shaders_;
}

bool VulkanIspPipeline::processGpu(const RawImage& raw, const SensorProfile& profile,
                                   const LinearIspConfig& cfg, RgbImageF32* out_linear,
                                   RgbImageU8* out_srgb, VulkanPassTimings* out_timings,
                                   const std::atomic<bool>* abort_flag, bool* out_aborted) {
    if (out_aborted) {
        *out_aborted = false;
    }
    if (abort_flag && abort_flag->load(std::memory_order_acquire)) {
        if (out_aborted) {
            *out_aborted = true;
        }
        return false;
    }
    if (cfg_.force_cpu_fallback || !rt_) {
        return false;
    }
    std::lock_guard<std::mutex> lock(rt_->gpu_mu);
    const bool ok = processGpuLocked(raw, profile, cfg, out_linear, out_srgb, out_timings, false,
                                     abort_flag, out_aborted);
    return ok;
}

bool VulkanIspPipeline::processGpuLocked(const RawImage& raw, const SensorProfile& profile,
                                         const LinearIspConfig& cfg, RgbImageF32* out_linear,
                                         RgbImageU8* out_srgb, VulkanPassTimings* out_timings,
                                         bool use_gpu_hdr_out,
                                         const std::atomic<bool>* abort_flag, bool* out_aborted) {
    auto checkAborted = [&]() -> bool {
        if (abort_flag && abort_flag->load(std::memory_order_acquire)) {
            if (out_aborted) {
                *out_aborted = true;
            }
            return true;
        }
        return false;
    };
    if (checkAborted()) {
        return false;
    }
    if (cfg_.force_cpu_fallback || !rt_) {
        return false;
    }
    if (!rt_->compute_ready || cfg.use_custom_tonemap_curve) {
        return false;
    }

    const uint32_t w = raw.width;
    const uint32_t h = raw.height;
    const uint32_t full_w = raw.sensor_full_width >= w ? raw.sensor_full_width : w;
    const uint32_t full_h = raw.sensor_full_height >= h ? raw.sensor_full_height : h;

    const LscTable& lsc = cfg.custom_lsc.valid() ? cfg.custom_lsc : profile.default_lsc;
    const float safe_cct = finiteOr(cfg.cct_kelvin, 5200.0f);
    const float safe_gain = std::max(finiteOr(cfg.analog_gain, 1.0f), 1.0f);
    const float safe_temp = finiteOr(cfg.sensor_temp_c, 35.0f);
    const float safe_sat = finiteOr(cfg.saturation, 1.10f);
    const float safe_cnr = finiteOr(cfg.chroma_nr_strength, 0.45f);
    const float safe_ynr = finiteOr(cfg.luma_nr_strength, 0.80f);
    const float safe_rl_str = finiteOr(cfg.rl_strength, 0.30f);
    const float safe_rl_sigma = finiteOr(cfg.rl_psf_sigma, 0.65f);
    const float safe_rl_damp = finiteOr(cfg.rl_damping, 0.04f);
    const float safe_sharp = finiteOr(cfg.sharpen_amount, 0.16f);
    const float safe_over = finiteOr(cfg.sharpen_overshoot_limit, 0.052f);
    const float safe_cas = finiteOr(cfg.cas_strength, 0.65f);
    const float safe_cor = finiteOr(cfg.cas_coring, 0.005f);
    const float safe_detail = finiteOr(cfg.detail_boost, 0.22f);
    const float safe_lc_fine = finiteOr(cfg.local_contrast_fine, 0.14f);
    const float safe_lc_mid = finiteOr(cfg.local_contrast_mid, 0.10f);
    const float safe_shadow_lift = std::clamp(finiteOr(cfg.shadow_lift, 0.42f), 0.0f, 2.0f);
    const float safe_hi_rolloff = std::clamp(finiteOr(cfg.highlight_rolloff, 0.88f), 0.20f, 4.0f);
    const float safe_despill_luma =
        std::clamp(finiteOr(cfg.highlight_despill_luma, 222.0f / 255.0f), 0.10f, 0.99f);
    const float safe_sat_thresh = finiteOr(cfg.highlight_sat_threshold, 0.84f);
    const float hi_iso_t = smoothstepf(1.20f, 6.0f, std::log2(safe_gain));
    const float chroma_iso_t = smoothstepf(0.85f, 4.0f, std::log2(safe_gain));
    const float eff_lc_fine = std::max(safe_lc_fine, 0.0f) * (1.0f - 0.68f * hi_iso_t);
    const float eff_lc_mid = std::max(safe_lc_mid, 0.0f);
    const bool do_lsc = cfg.enable_lsc && lsc.valid();
    const bool do_ltm = cfg.enable_ltm;
    const bool do_lc = cfg.enable_local_contrast && (eff_lc_fine > 0.0f || eff_lc_mid > 0.0f);
    const bool do_lut = cfg.enable_lut && cfg.lut.valid();
    const bool do_rl = cfg.enable_rl_deconv && safe_rl_str > 0.0f && cfg.rl_iterations > 0U;
    const bool do_cnr = cfg.enable_chroma_nr && safe_cnr > 0.0f;
    const float eff_cnr =
        std::clamp(safe_cnr + (0.96f - safe_cnr) * chroma_iso_t, 0.0f, 0.97f);
    const float eff_wide_cnr =
        do_cnr ? std::clamp(0.96f * smoothstepf(0.05f, 0.60f, chroma_iso_t), 0.0f, 0.96f) : 0.0f;
    const float eff_ynr = (cfg.enable_luma_nr && safe_ynr > 0.0f)
                              ? std::clamp(safe_ynr * hi_iso_t, 0.0f, 0.65f)
                              : 0.0f;
    const bool do_wide_cnr = do_cnr && eff_wide_cnr > 0.01f;
    const bool do_ynr = cfg.enable_luma_nr && eff_ynr > 0.005f;
    const bool do_nr_fine = do_cnr || do_ynr;
    const bool do_sharp =
        cfg.enable_sharpen && (safe_sharp > 0.0f || safe_cas > 0.0f || safe_detail > 0.0f);
    const uint32_t rl_iters = do_rl ? std::clamp(cfg.rl_iterations, 1U, 8U) : 0U;

    const int32_t blur_r = std::clamp(static_cast<int32_t>(std::min(w, h) / 64U), 2, 16);
    const int32_t mid_r = std::clamp(static_cast<int32_t>(std::min(w, h) / 48U), 4, 12);
    const uint32_t raw_halo =
        12U + (do_wide_cnr ? 8U : 0U) +
        (do_ltm ? static_cast<uint32_t>(blur_r) + 3U : 0U) +
        (do_lc ? static_cast<uint32_t>(mid_r) + 4U : 0U) + 4U * rl_iters;
    const uint32_t halo = (raw_halo + 3U) & ~3U;

    const uint64_t ssbo_limit = static_cast<uint64_t>(rt_->max_storage_buffer_range);
    const uint64_t cam_budget =
        std::min<uint64_t>(ssbo_limit / 2ULL, 112ULL * 1024ULL * 1024ULL);
    const uint64_t row_cam_bytes = static_cast<uint64_t>(w) * 8ULL;
    if (row_cam_bytes == 0ULL || cam_budget < row_cam_bytes * 16ULL) {
        return false;
    }

    uint32_t max_ext_h = static_cast<uint32_t>(cam_budget / row_cam_bytes);
    if (static_cast<uint64_t>(w) * h > 4194304ULL && 1024U > 2U * halo + 64U) {
        max_ext_h = std::min<uint32_t>(max_ext_h, 1024U);
    }
    max_ext_h &= ~3U;
    uint32_t strip_core_step = h;
    uint32_t alloc_ext_h = h;
    if (h > max_ext_h) {
        if (max_ext_h <= 2U * halo + 16U) {
            return false;
        }
        strip_core_step = (max_ext_h - 2U * halo) & ~3U;
        if (strip_core_step < 16U) {
            return false;
        }
        alloc_ext_h = max_ext_h;
    }

    const uint32_t ltm_ds = (w >= 256U && alloc_ext_h >= 128U) ? 2U : 1U;
    const uint32_t max_dw = (w + ltm_ds - 1U) / ltm_ds;
    const uint32_t max_dh = (alloc_ext_h + ltm_ds - 1U) / ltm_ds;

    const bool use_packed_mtk =
        !use_gpu_hdr_out && !raw.hasUnpackedRaw16() && raw.hasPackedMtkRaw10();
    const uint32_t src_packed_stride =
        use_packed_mtk
            ? (raw.packed_stride_bytes > 0U ? raw.packed_stride_bytes : (w / 4U) * 5U)
            : 0U;
    const uint32_t gpu_packed_stride = (src_packed_stride + 3U) & ~3U;

    const uint64_t max_strip_npix = static_cast<uint64_t>(w) * alloc_ext_h;
    const uint64_t raw_packed_bytes =
        use_packed_mtk ? (static_cast<uint64_t>(gpu_packed_stride) * alloc_ext_h + 4ULL)
                       : (((max_strip_npix + 1ULL) / 2ULL) * 4ULL);
    const uint64_t float_bytes = max_strip_npix * sizeof(float);
    const uint64_t rgba8_bytes = max_strip_npix * sizeof(uint32_t);
    const uint64_t cam_rgb_bytes = max_strip_npix * 8ULL;
    const uint64_t ds_npix_alloc = static_cast<uint64_t>(max_dw) * max_dh;
    const uint64_t ds_float_bytes = ds_npix_alloc * sizeof(float);
    const uint64_t lsc_bytes =
        do_lsc ? static_cast<uint64_t>(lsc.gains.size()) * sizeof(float) : 16ULL;
    const uint64_t lut_entries =
        do_lut ? static_cast<uint64_t>(cfg.lut.size) * cfg.lut.size * cfg.lut.size : 1ULL;
    const uint64_t lut_bytes = lut_entries * 4ULL * sizeof(float);

    if (cam_rgb_bytes > ssbo_limit) {
        return false;
    }

    const BufferAccess sat_access = out_linear ? BufferAccess::Readback : BufferAccess::DeviceOnly;
    const BufferAccess cam_access = out_linear ? BufferAccess::Readback : BufferAccess::DeviceOnly;
    const bool final_in_rgba8 = (do_rl != do_sharp);
    const bool need_final_rgba8 = do_rl || do_sharp || do_nr_fine;
    const BufferAccess sdr_access =
        (!final_in_rgba8 && out_srgb) ? BufferAccess::Readback : BufferAccess::DeviceOnly;
    const BufferAccess final_rgba8_access =
        (final_in_rgba8 && out_srgb) ? BufferAccess::Readback : BufferAccess::DeviceOnly;

    if (!rt_->ensureBuffer(rt_->buf_raw_packed, raw_packed_bytes, kVkBufferUsageStorageBufferBit,
                           BufferAccess::Upload) ||
        !rt_->ensureBuffer(rt_->buf_lsc, lsc_bytes, kVkBufferUsageStorageBufferBit,
                           BufferAccess::Upload) ||
        !rt_->ensureBuffer(rt_->buf_plane, float_bytes, kVkBufferUsageStorageBufferBit,
                           BufferAccess::DeviceOnly) ||
        !rt_->ensureBuffer(rt_->buf_sat, float_bytes, kVkBufferUsageStorageBufferBit, sat_access) ||
        !rt_->ensureBuffer(rt_->buf_cam_rgb, cam_rgb_bytes, kVkBufferUsageStorageBufferBit,
                           cam_access) ||
        !rt_->ensureBuffer(rt_->buf_sdr_out, rgba8_bytes, kVkBufferUsageStorageBufferBit,
                           sdr_access) ||
        !rt_->ensureBuffer(rt_->buf_hdr_gain, float_bytes, kVkBufferUsageStorageBufferBit,
                           BufferAccess::DeviceOnly) ||
        !rt_->ensureBuffer(rt_->buf_rl_obs, float_bytes, kVkBufferUsageStorageBufferBit,
                           BufferAccess::DeviceOnly) ||
        !rt_->ensureBuffer(rt_->buf_final_rgba8, need_final_rgba8 ? rgba8_bytes : 16ULL,
                           kVkBufferUsageStorageBufferBit, final_rgba8_access) ||
        !rt_->ensureBuffer(rt_->buf_ds_sat_rgb, 16ULL, kVkBufferUsageStorageBufferBit,
                           BufferAccess::DeviceOnly) ||
        !rt_->ensureBuffer(rt_->buf_ds_base, ds_float_bytes, kVkBufferUsageStorageBufferBit,
                           BufferAccess::DeviceOnly) ||
        !rt_->ensureBuffer(rt_->buf_ds_fine, ds_float_bytes, kVkBufferUsageStorageBufferBit,
                           BufferAccess::DeviceOnly) ||
        !rt_->ensureBuffer(rt_->buf_ds_mid, ds_float_bytes, kVkBufferUsageStorageBufferBit,
                           BufferAccess::DeviceOnly) ||
        !rt_->ensureBuffer(rt_->buf_ds_tmp, ds_float_bytes, kVkBufferUsageStorageBufferBit,
                           BufferAccess::DeviceOnly) ||
        !rt_->ensureBuffer(rt_->buf_lut, lut_bytes, kVkBufferUsageStorageBufferBit,
                           BufferAccess::Upload) ||
        !rt_->ensureBuffer(rt_->buf_tone_ubo, sizeof(ToneParamsUbo), kVkBufferUsageUniformBufferBit,
                           BufferAccess::Upload)) {
        rt_->releaseIspBuffers();
        return false;
    }

    rt_->updateAllDescriptors();

    if (do_lsc) {
        std::memcpy(rt_->buf_lsc.mapped, lsc.gains.data(), lsc.gains.size() * sizeof(float));
        rt_->flushBuffer(rt_->buf_lsc, lsc.gains.size() * sizeof(float));
    }
    if (do_lut) {
        float* dst_lut = static_cast<float*>(rt_->buf_lut.mapped);
        const float* src_lut = cfg.lut.table.data();
        for (uint64_t i = 0; i < lut_entries; ++i) {
            dst_lut[i * 4ULL + 0ULL] = src_lut[i * 3ULL + 0ULL];
            dst_lut[i * 4ULL + 1ULL] = src_lut[i * 3ULL + 1ULL];
            dst_lut[i * 4ULL + 2ULL] = src_lut[i * 3ULL + 2ULL];
            dst_lut[i * 4ULL + 3ULL] = 1.0f;
        }
        rt_->flushBuffer(rt_->buf_lut, lut_entries * 4ULL * sizeof(float));
    }

    const Matrix3x3 ccm = cfg.use_custom_ccm ? cfg.custom_ccm : profile.interpolateCcm(safe_cct);
    const float sat_clamped = std::clamp(safe_sat, 0.0f, 2.0f);
    const float iso_desat = 1.0f - 0.14f * smoothstepf(16.0f, 64.0f, safe_gain);
    const float eff_sat = sat_clamped * iso_desat;
    const float ev_scale =
        std::isfinite(cfg.exposure_ev_offset)
            ? std::pow(2.0f, std::clamp(cfg.exposure_ev_offset, -12.0f, 12.0f))
            : 1.0f;
    const float wl = std::max(finiteOr(raw.white_level, 1023.0f), 1.0f);
    const float sat_lo = std::clamp(safe_sat_thresh, 0.70f, 0.94f);
    const float sat_hi = std::min(sat_lo + 0.08f, 0.94f);
    const float despill_thresh = std::max(safe_despill_luma, 0.101f);
    const float despill_gate = despillLinearGate(despill_thresh);
    const float g_clamped = safe_gain;
    const float temp_scale = std::exp(profile.noise_model.temp_dark_current_k *
                                      std::max(safe_temp - 25.0f, 0.0f));
    const float read_var_base = profile.noise_model.read_noise_var_base * temp_scale;
    const float read_var = read_var_base * g_clamped * g_clamped;
    const float shot_k = profile.noise_model.shot_noise_slope * g_clamped;
    const float lc_mid_var = std::max(read_var + shot_k * 0.2025f, 1e-9f);
    const float lc_noise_floor = std::max(std::sqrt(lc_mid_var) * 2.5f, 0.012f);
    const float lc_lim = std::clamp(safe_over * 0.9f, 0.01f, 0.06f);
    const float sharp_iso_scale = 1.0f - 0.78f * hi_iso_t;
    const float rl_eff_damp =
        std::max(safe_rl_damp, 0.0f) * (1.0f + 0.18f * std::max(safe_gain - 1.0f, 0.0f));
    const float rl_lim = std::clamp(safe_over, 0.01f, 0.08f);
    const float rl_strength = std::clamp(safe_rl_str * (1.0f - 0.85f * hi_iso_t), 0.0f, 1.0f);
    const float eff_sharpen = std::max(safe_sharp, 0.0f) * sharp_iso_scale;
    const float eff_cas_strength =
        std::clamp(safe_cas * (1.0f - 0.62f * hi_iso_t), 0.0f, 1.0f);
    const float eff_cas_coring = std::max(safe_cor, 0.0f) + 0.022f * hi_iso_t;
    const float eff_detail = std::max(safe_detail, 0.0f) * sharp_iso_scale;
    const float sig_cy = 0.075f + 0.065f * chroma_iso_t;
    const float sig_cuv_wide = 0.22f + 0.12f * chroma_iso_t;
    const float sig_cuv_fine = 0.18f + 0.10f * chroma_iso_t;
    const float sig_y_nr = 0.011f + 0.028f * hi_iso_t;
    const float nr_rad_gain = do_lsc ? 0.65f : 0.0f;
    const float nr_ynr_rad_gain = do_lsc ? 0.30f : 0.0f;
    const float sharp_lim = std::clamp(safe_over, 0.01f, 0.08f);
    const float rl_inv_2s2 = 0.5f / std::max(safe_rl_sigma * safe_rl_sigma, 0.0625f);
    const float rl_k1 = std::exp(-rl_inv_2s2);
    const float rl_k4 = (rl_k1 * rl_k1) * (rl_k1 * rl_k1);
    const float rl_inv_sum = 1.0f / (1.0f + 2.0f * (rl_k1 + rl_k4));
    const float rl_w0 = rl_inv_sum;
    const float rl_w1 = rl_k1 * rl_inv_sum;
    const float rl_w2 = rl_k4 * rl_inv_sum;

    TileWorkerPool& pool = rt_->workerPool();
    const AeStats ae = applyPreviewAeSeed(
        computeGlobalAeStatsFromRaw(raw, cfg, ccm, eff_sat, lsc, do_lsc, &pool), cfg);

    if (out_linear) {
        out_linear->width = w;
        out_linear->height = h;
        out_linear->rgb.resize(static_cast<size_t>(w) * h * 3U);
    }
    if (out_srgb) {
        out_srgb->width = w;
        out_srgb->height = h;
        out_srgb->rgb.resize(static_cast<size_t>(w) * h * 3U);
    }

    const bool multi_strip = (strip_core_step < h);
    VulkanPassTimings timings{};
    timings.used_gpu_device = true;
    timings.verified_shaders = loaded_shader_count_.load(std::memory_order_acquire);

    auto recordLtmBasePasses = [&](VkCommandBufferHandle cb, uint32_t ext_h, uint32_t ds,
                                   uint32_t dw, uint32_t dh) {
        if (!do_ltm) {
            return;
        }
        const uint32_t dgx = (dw + 15U) / 16U;
        const uint32_t dgy = (dh + 15U) / 16U;
        const int32_t br_ds =
            std::clamp((blur_r + static_cast<int32_t>(ds) - 1) / static_cast<int32_t>(ds), 1, 16);

        LtmBlurPush lp{};
        lp.full_w = w;
        lp.full_h = ext_h;
        lp.ds_w = dw;
        lp.ds_h = dh;
        lp.ds = ds;
        lp.mode = 0U;
        lp.radius = 1;

        auto dispatchLtm = [&](VkDescriptorSetHandle dset, uint32_t mode, int32_t rad, uint32_t ggx,
                               uint32_t ggy) {
            lp.mode = mode;
            lp.radius = rad;
            rt_->cmd_bind_pipeline(cb, kVkPipelineBindPointCompute, rt_->pipe_ltm_blur[mode]);
            rt_->cmd_bind_ds(cb, kVkPipelineBindPointCompute, rt_->pl_ltm_blur, 0U, 1U, &dset, 0U,
                             nullptr);
            rt_->cmd_push_constants(cb, rt_->pl_ltm_blur, kVkShaderStageComputeBit, 0U,
                                    sizeof(LtmBlurPush), &lp);
            rt_->cmd_dispatch(cb, ggx, ggy, 1U);
            rt_->recordComputeBarrier(cb);
        };

        dispatchLtm(rt_->ds_ltm_b2t, 0U, 1, dgx, dgy);
        dispatchLtm(rt_->ds_ltm_t2m, 1U, br_ds, dgx, dgy);
        dispatchLtm(rt_->ds_ltm_m2b, 2U, br_ds, dgx, dgy);
    };

    auto recordLtmLocalContrastPasses = [&](VkCommandBufferHandle cb, uint32_t ext_h, uint32_t gx,
                                            uint32_t gy) {
        if (!do_lc) {
            return;
        }
        const uint32_t mw = (w + 1U) / 2U;
        const uint32_t mh = (ext_h + 1U) / 2U;
        const uint32_t mgx = (mw + 15U) / 16U;
        const uint32_t mgy = (mh + 15U) / 16U;
        const int32_t mr_ds = std::clamp((mid_r + 1) / 2, 1, 16);

        LtmBlurPush lp{};
        lp.full_w = w;
        lp.full_h = ext_h;
        lp.ds_w = mw;
        lp.ds_h = mh;
        lp.ds = 2U;
        lp.mode = 0U;
        lp.radius = 1;

        auto dispatchLtm = [&](VkDescriptorSetHandle dset, uint32_t mode, int32_t rad, uint32_t ggx,
                               uint32_t ggy) {
            lp.mode = mode;
            lp.radius = rad;
            rt_->cmd_bind_pipeline(cb, kVkPipelineBindPointCompute, rt_->pipe_ltm_blur[mode]);
            rt_->cmd_bind_ds(cb, kVkPipelineBindPointCompute, rt_->pl_ltm_blur, 0U, 1U, &dset, 0U,
                             nullptr);
            rt_->cmd_push_constants(cb, rt_->pl_ltm_blur, kVkShaderStageComputeBit, 0U,
                                    sizeof(LtmBlurPush), &lp);
            rt_->cmd_dispatch(cb, ggx, ggy, 1U);
            rt_->recordComputeBarrier(cb);
        };

        dispatchLtm(rt_->ds_ltm_o2p, 4U, 2, gx, gy);
        dispatchLtm(rt_->ds_ltm_t2f, 1U, mr_ds, mgx, mgy);
        dispatchLtm(rt_->ds_ltm_f2m, 2U, mr_ds, mgx, mgy);
    };

    auto recordTonemapPass = [&](VkCommandBufferHandle cb, uint32_t gx, uint32_t gy,
                                 uint32_t pass_mode, uint32_t strip_y_off) {
        CcmTonemapPush tp{};
        tp.pass_mode = pass_mode;
        tp.full_h = h;
        tp.strip_y_off = strip_y_off;
        tp.cnr_strength = (pass_mode == 3U) ? eff_wide_cnr : (do_cnr ? eff_cnr : 0.0f);
        tp.ynr_strength = (pass_mode == 2U && do_ynr) ? eff_ynr : 0.0f;
        tp.sig_cy = sig_cy;
        tp.sig_cuv = (pass_mode == 3U) ? sig_cuv_wide : sig_cuv_fine;
        tp.sig_y = sig_y_nr;
        tp.rad_gain = nr_rad_gain;
        tp.ynr_rad_gain = nr_ynr_rad_gain;
        rt_->cmd_bind_pipeline(cb, kVkPipelineBindPointCompute, rt_->pipe_ccm_tonemap[pass_mode]);
        rt_->cmd_bind_ds(cb, kVkPipelineBindPointCompute, rt_->pl_ccm_tonemap, 0U, 1U,
                         &rt_->ds_ccm_tonemap, 0U, nullptr);
        rt_->cmd_push_constants(cb, rt_->pl_ccm_tonemap, kVkShaderStageComputeBit, 0U,
                                sizeof(CcmTonemapPush), &tp);
        rt_->cmd_dispatch(cb, gx, gy, 1U);
    };

    auto recordRlPasses = [&](VkCommandBufferHandle cb, uint32_t ext_h) {
        if (!do_rl && !do_sharp) {
            return;
        }
        const uint32_t gx = (w + 31U) / 32U;
        const uint32_t gy = (ext_h + 7U) / 8U;

        RlDeconvPush rl_pc{};
        rl_pc.width = w;
        rl_pc.height = ext_h;
        rl_pc.pass_mode = 0U;
        rl_pc.w0 = rl_w0;
        rl_pc.w1 = rl_w1;
        rl_pc.w2 = rl_w2;
        rl_pc.damping = rl_eff_damp;
        rl_pc.strength = rl_strength;
        rl_pc.overshoot_limit = rl_lim;

        if (!do_rl) {
            rl_pc.pass_mode = 5U;
            rl_pc.w0 = eff_cas_strength;
            rl_pc.w1 = eff_cas_coring;
            rl_pc.w2 = eff_detail;
            rl_pc.strength = eff_sharpen;
            rl_pc.overshoot_limit = sharp_lim;
            rt_->cmd_bind_pipeline(cb, kVkPipelineBindPointCompute, rt_->pipe_rl_deconv[5]);
            rt_->cmd_bind_ds(cb, kVkPipelineBindPointCompute, rt_->pl_rl_deconv, 0U, 1U,
                             &rt_->ds_rl_obs0, 0U, nullptr);
            rt_->cmd_push_constants(cb, rt_->pl_rl_deconv, kVkShaderStageComputeBit, 0U,
                                    sizeof(RlDeconvPush), &rl_pc);
            rt_->cmd_dispatch(cb, gx, gy, 1U);
            return;
        }

        bool cur_is_a = true;
        for (uint32_t it = 0; it < rl_iters; ++it) {
            VkDescriptorSetHandle ds0 = 0;
            VkDescriptorSetHandle ds1 = 0;
            if (it == 0U) {
                ds0 = rt_->ds_rl_obs0;
                ds1 = rt_->ds_rl_obs1;
                cur_is_a = true;
            } else {
                ds0 = cur_is_a ? rt_->ds_rl_a0 : rt_->ds_rl_b0;
                ds1 = cur_is_a ? rt_->ds_rl_a1 : rt_->ds_rl_b1;
                cur_is_a = !cur_is_a;
            }
            rl_pc.pass_mode = 0U;
            rt_->cmd_bind_pipeline(cb, kVkPipelineBindPointCompute, rt_->pipe_rl_deconv[0]);
            rt_->cmd_bind_ds(cb, kVkPipelineBindPointCompute, rt_->pl_rl_deconv, 0U, 1U, &ds0, 0U,
                             nullptr);
            rt_->cmd_push_constants(cb, rt_->pl_rl_deconv, kVkShaderStageComputeBit, 0U,
                                    sizeof(RlDeconvPush), &rl_pc);
            rt_->cmd_dispatch(cb, gx, gy, 1U);
            rt_->recordComputeBarrier(cb);

            const bool last_iter = (it + 1U == rl_iters);
            rl_pc.pass_mode = last_iter ? 4U : 1U;
            rt_->cmd_bind_pipeline(cb, kVkPipelineBindPointCompute,
                                   rt_->pipe_rl_deconv[rl_pc.pass_mode]);
            rt_->cmd_bind_ds(cb, kVkPipelineBindPointCompute, rt_->pl_rl_deconv, 0U, 1U, &ds1, 0U,
                             nullptr);
            rt_->cmd_push_constants(cb, rt_->pl_rl_deconv, kVkShaderStageComputeBit, 0U,
                                    sizeof(RlDeconvPush), &rl_pc);
            rt_->cmd_dispatch(cb, gx, gy, 1U);
            if (!last_iter) {
                rt_->recordComputeBarrier(cb);
            }
        }

        if (do_sharp) {
            rt_->recordComputeBarrier(cb);
            rl_pc.pass_mode = 5U;
            rl_pc.w0 = eff_cas_strength;
            rl_pc.w1 = eff_cas_coring;
            rl_pc.w2 = eff_detail;
            rl_pc.strength = eff_sharpen;
            rl_pc.overshoot_limit = sharp_lim;
            rt_->cmd_bind_pipeline(cb, kVkPipelineBindPointCompute, rt_->pipe_rl_deconv[5]);
            rt_->cmd_bind_ds(cb, kVkPipelineBindPointCompute, rt_->pl_rl_deconv, 0U, 1U,
                             &rt_->ds_rl_sharp, 0U, nullptr);
            rt_->cmd_push_constants(cb, rt_->pl_rl_deconv, kVkShaderStageComputeBit, 0U,
                                    sizeof(RlDeconvPush), &rl_pc);
            rt_->cmd_dispatch(cb, gx, gy, 1U);
        }
    };

    const std::array<float, 8> quad_row_fpn = estimateQuadRowFpn8(raw, profile.noise_model, cfg);

    struct RawBindingRestorer {
        RuntimeHandles* rt;
        ~RawBindingRestorer() {
            if (rt && rt->buf_raw_packed.buffer != 0 &&
                rt->bound_black_lsc_raw_buf != rt->buf_raw_packed.buffer) {
                rt->bindBlackLscRawInput(rt->buf_raw_packed.buffer, 0ULL, kVkWholeSize);
            }
        }
    } raw_binding_restorer{rt_.get()};

    for (uint32_t core_y0 = 0; core_y0 < h; core_y0 += strip_core_step) {
        if (checkAborted()) {
            return false;
        }
        const uint32_t core_y1 = std::min(core_y0 + strip_core_step, h);
        const uint32_t ext_y0 =
            (multi_strip && core_y0 > halo) ? ((core_y0 - halo) & ~3U) : 0U;
        const uint32_t ext_y1 = multi_strip ? std::min(core_y1 + halo, h) : h;
        const uint32_t ext_h = ext_y1 - ext_y0;
        const uint32_t core_row_off = core_y0 - ext_y0;
        const uint32_t core_h = core_y1 - core_y0;
        const uint64_t strip_npix = static_cast<uint64_t>(w) * ext_h;
        const uint32_t gx = (w + 15U) / 16U;
        const uint32_t gy = (ext_h + 15U) / 16U;
        const uint32_t ds = ltm_ds;
        const uint32_t dw = (w + ds - 1U) / ds;
        const uint32_t dh = (ext_h + ds - 1U) / ds;

        const uint64_t strip_byte_off = static_cast<uint64_t>(ext_y0) * w * sizeof(uint16_t);
        const uint64_t aligned_strip_bytes = ((strip_npix + 1ULL) / 2ULL) * 4ULL;
        const bool direct_hdr_strip =
            use_gpu_hdr_out && rt_->buf_hdr_raw_out.buffer != 0 &&
            (strip_byte_off % std::max<uint64_t>(rt_->min_ssbo_offset_align, 256ULL)) == 0ULL &&
            ((static_cast<uint64_t>(ext_y0) * w) & 1ULL) == 0ULL &&
            strip_byte_off + aligned_strip_bytes <= rt_->buf_hdr_raw_out.size;
        if (direct_hdr_strip) {
            rt_->bindBlackLscRawInput(rt_->buf_hdr_raw_out.buffer, strip_byte_off,
                                      aligned_strip_bytes);
        } else if (use_packed_mtk) {
            rt_->bindBlackLscRawInput(rt_->buf_raw_packed.buffer, 0ULL, kVkWholeSize);
            RawImage::ScopedCpuReadSync cpu_sync(&raw);
            const uint64_t gpu_strip_bytes = static_cast<uint64_t>(gpu_packed_stride) * ext_h;
            const uint8_t* src_base =
                raw.packedData() + static_cast<size_t>(ext_y0) * src_packed_stride;
            auto* dst_base = static_cast<uint8_t*>(rt_->buf_raw_packed.mapped);
            if (src_packed_stride == gpu_packed_stride) {
                rt_->parallelMemcpy(dst_base, src_base, static_cast<size_t>(gpu_strip_bytes));
            } else {
                for (uint32_t r = 0U; r < ext_h; ++r) {
                    uint8_t* drow = dst_base + static_cast<size_t>(r) * gpu_packed_stride;
                    std::memcpy(drow, src_base + static_cast<size_t>(r) * src_packed_stride,
                                src_packed_stride);
                    if (gpu_packed_stride > src_packed_stride) {
                        std::memset(drow + src_packed_stride, 0,
                                    gpu_packed_stride - src_packed_stride);
                    }
                }
            }
            std::memset(dst_base + gpu_strip_bytes, 0, 4U);
            rt_->flushBuffer(rt_->buf_raw_packed, gpu_strip_bytes + 4ULL);
        } else {
            if (!raw.hasUnpackedRaw16()) {
                return false;
            }
            rt_->bindBlackLscRawInput(rt_->buf_raw_packed.buffer, 0ULL, kVkWholeSize);
            const uint64_t copy_bytes = strip_npix * sizeof(uint16_t);
            rt_->parallelMemcpy(rt_->buf_raw_packed.mapped,
                                raw.pixels.data() + static_cast<size_t>(ext_y0) * w,
                                static_cast<size_t>(copy_bytes));
            if ((strip_npix & 1ULL) != 0ULL) {
                uint8_t* tail = static_cast<uint8_t*>(rt_->buf_raw_packed.mapped) + copy_bytes;
                tail[0] = 0U;
                tail[1] = 0U;
            }
            rt_->flushBuffer(rt_->buf_raw_packed, aligned_strip_bytes);
        }

        BlackLscPush bl_pc{};
        bl_pc.width = w;
        bl_pc.height = ext_h;
        bl_pc.full_w = full_w;
        bl_pc.full_h = full_h;
        bl_pc.crop_x = raw.sensor_crop_x;
        bl_pc.crop_y = raw.sensor_crop_y + ext_y0;
        bl_pc.cfa_pattern = static_cast<uint32_t>(raw.cfa);
        bl_pc.is_quad_bayer = raw.is_quad_bayer ? 1U : 0U;
        bl_pc.lsc_w = do_lsc ? lsc.grid_w : 0U;
        bl_pc.lsc_h = do_lsc ? lsc.grid_h : 0U;
        bl_pc.enable_lsc = do_lsc ? 1U : 0U;
        bl_pc.enable_dpc =
            (cfg.enable_dpc ? 1U : 0U) | (use_packed_mtk ? ((gpu_packed_stride >> 2U) << 1U) : 0U);
        const VkPipelineHandle bl_pipe = rt_->pipe_black_lsc[use_packed_mtk ? 1U : 0U];
        bl_pc.black_level[0] = raw.black_level[0];
        bl_pc.black_level[1] = raw.black_level[1];
        bl_pc.black_level[2] = raw.black_level[2];
        bl_pc.black_level[3] = raw.black_level[3];
        bl_pc.wb_ev[0] = cfg.wb_gains[0];
        bl_pc.wb_ev[1] = cfg.wb_gains[1];
        bl_pc.wb_ev[2] = cfg.wb_gains[2];
        bl_pc.wb_ev[3] = ev_scale;
        bl_pc.white_sat[0] = wl;
        bl_pc.white_sat[1] = sat_lo;
        bl_pc.white_sat[2] = sat_hi;
        bl_pc.white_sat[3] = lsc.max_gain_clamp;
        bl_pc.row_fpn_lo[0] = quad_row_fpn[0];
        bl_pc.row_fpn_lo[1] = quad_row_fpn[1];
        bl_pc.row_fpn_lo[2] = quad_row_fpn[2];
        bl_pc.row_fpn_lo[3] = quad_row_fpn[3];
        bl_pc.row_fpn_hi[0] = quad_row_fpn[4];
        bl_pc.row_fpn_hi[1] = quad_row_fpn[5];
        bl_pc.row_fpn_hi[2] = quad_row_fpn[6];
        bl_pc.row_fpn_hi[3] = quad_row_fpn[7];

        DemosaicPush dm_pc{};
        dm_pc.width = w;
        dm_pc.height = ext_h;
        dm_pc.cfa_pattern = static_cast<uint32_t>(raw.cfa);
        dm_pc.is_quad_bayer = raw.is_quad_bayer ? 1U : 0U;
        dm_pc.analog_gain = safe_gain;
        dm_pc.read_noise_var = read_var_base;
        dm_pc.shot_noise_slope = profile.noise_model.shot_noise_slope;
        dm_pc.quad_snr_low = cfg.quad_snr_low;
        dm_pc.quad_snr_high = cfg.quad_snr_high;
        dm_pc.quad_gain_damp_low = cfg.quad_gain_damp_low;
        dm_pc.quad_gain_damp_high = cfg.quad_gain_damp_high;

        ToneParamsUbo ubo{};
        ubo.ccm_row0[0] = ccm.m[0];
        ubo.ccm_row0[1] = ccm.m[1];
        ubo.ccm_row0[2] = ccm.m[2];
        ubo.ccm_row1[0] = ccm.m[3];
        ubo.ccm_row1[1] = ccm.m[4];
        ubo.ccm_row1[2] = ccm.m[5];
        ubo.ccm_row2[0] = ccm.m[6];
        ubo.ccm_row2[1] = ccm.m[7];
        ubo.ccm_row2[2] = ccm.m[8];
        ubo.color_params[0] = sat_clamped;
        ubo.color_params[1] = iso_desat;
        ubo.color_params[2] = cfg.enable_highlight_magenta_despill ? despill_thresh : 2.0f;
        ubo.color_params[3] = despill_gate;
        ubo.ccm_row0[3] = read_var;
        ubo.ccm_row1[3] = profile.noise_model.shot_noise_slope * g_clamped;
        ubo.ccm_row2[3] = 0.0f;
        ubo.tone_params[0] = safe_shadow_lift;
        ubo.tone_params[1] = safe_hi_rolloff;
        ubo.tone_params[2] = ae.ae_gain;
        ubo.tone_params[3] = ae.backlit_k;
        ubo.contrast_params[0] = do_lc ? eff_lc_fine : 0.0f;
        ubo.contrast_params[1] = do_lc ? eff_lc_mid : 0.0f;
        ubo.contrast_params[2] = lc_noise_floor;
        ubo.contrast_params[3] = do_lc ? lc_lim : 0.0f;
        ubo.dims[0] = w;
        ubo.dims[1] = ext_h;
        ubo.dims[2] = do_ltm ? 1U : 0U;
        ubo.dims[3] = do_lut ? cfg.lut.size : 0U;
        ubo.blur_dims[0] = dw;
        ubo.blur_dims[1] = dh;
        ubo.blur_dims[2] = ds;
        ubo.blur_dims[3] =
            (do_lc ? 1U : 0U) | (do_nr_fine ? 2U : 0U) | (do_wide_cnr ? 16U : 0U);
        std::memcpy(rt_->buf_tone_ubo.mapped, &ubo, sizeof(ToneParamsUbo));
        rt_->flushBuffer(rt_->buf_tone_ubo, sizeof(ToneParamsUbo));

        auto recordPostDemosaicPasses = [&](VkCommandBufferHandle cb) {
            recordLtmBasePasses(cb, ext_h, ds, dw, dh);
            recordTonemapPass(cb, gx, gy, 0U, ext_y0);
            if (do_lc || do_nr_fine || do_rl || do_sharp) {
                rt_->recordComputeBarrier(cb);
            }
            if (do_lc) {
                recordLtmLocalContrastPasses(cb, ext_h, gx, gy);
                recordTonemapPass(cb, gx, gy, 1U, ext_y0);
                if (do_nr_fine || do_rl || do_sharp) {
                    rt_->recordComputeBarrier(cb);
                }
            }
            if (do_wide_cnr) {
                recordTonemapPass(cb, gx, gy, 3U, ext_y0);
                rt_->recordComputeBarrier(cb);
            }
            if (do_nr_fine) {
                recordTonemapPass(cb, gx, gy, 2U, ext_y0);
                if (do_rl || do_sharp) {
                    rt_->recordComputeBarrier(cb);
                }
            }
            if (do_rl || do_sharp) {
                recordRlPasses(cb, ext_h);
            }
        };

        if (out_linear) {
            const bool fuse_all_with_linear = (out_srgb != nullptr) && (!do_rl || rl_iters <= 1U);
            auto ts0 = std::chrono::steady_clock::now();
            if (!rt_->submitAndWait([&](VkCommandBufferHandle cb) {
                    rt_->cmd_bind_pipeline(cb, kVkPipelineBindPointCompute, bl_pipe);
                    rt_->cmd_bind_ds(cb, kVkPipelineBindPointCompute, rt_->pl_black_lsc, 0U, 1U,
                                     &rt_->ds_black_lsc, 0U, nullptr);
                    rt_->cmd_push_constants(cb, rt_->pl_black_lsc, kVkShaderStageComputeBit, 0U,
                                            sizeof(BlackLscPush), &bl_pc);
                    rt_->cmd_dispatch(cb, gx, gy, 1U);
                    rt_->recordComputeBarrier(cb);

                    rt_->cmd_bind_pipeline(cb, kVkPipelineBindPointCompute,
                                           rt_->pipe_demosaic[raw.is_quad_bayer ? 1U : 0U]);
                    rt_->cmd_bind_ds(cb, kVkPipelineBindPointCompute, rt_->pl_demosaic, 0U, 1U,
                                     &rt_->ds_demosaic, 0U, nullptr);
                    rt_->cmd_push_constants(cb, rt_->pl_demosaic, kVkShaderStageComputeBit, 0U,
                                            sizeof(DemosaicPush), &dm_pc);
                    rt_->cmd_dispatch(cb, gx, gy, 1U);
                    if (fuse_all_with_linear) {
                        rt_->recordComputeBarrier(cb);
                        recordPostDemosaicPasses(cb);
                    }
                    rt_->recordHostReadBarrier(cb);
                })) {
                return false;
            }
            auto ts1 = std::chrono::steady_clock::now();
            timings.demosaic_ms += std::chrono::duration<double, std::milli>(ts1 - ts0).count();

            rt_->invalidateBuffer(rt_->buf_cam_rgb);
            rt_->invalidateBuffer(rt_->buf_sat);
            const uint16_t* cam_ptr = static_cast<const uint16_t*>(rt_->buf_cam_rgb.mapped);
            const float* sat_ptr = static_cast<const float*>(rt_->buf_sat.mapped);
            float* lin_dst = out_linear->rgb.data();
            auto halfToFloat = [](uint16_t hval) -> float {
                const uint32_t sign = static_cast<uint32_t>(hval & 0x8000U) << 16U;
                const uint32_t exp = (hval >> 10U) & 0x1FU;
                const uint32_t mant = hval & 0x03FFU;
                uint32_t bits = 0U;
                if (exp == 0U) {
                    if (mant == 0U) {
                        bits = sign;
                    } else {
                        uint32_t m = mant;
                        uint32_t e = 113U;
                        while ((m & 0x0400U) == 0U) {
                            m <<= 1U;
                            --e;
                        }
                        bits = sign | (e << 23U) | ((m & 0x03FFU) << 13U);
                    }
                } else if (exp == 31U) {
                    bits = sign | 0x7F800000U | (mant << 13U);
                } else {
                    bits = sign | ((exp + 112U) << 23U) | (mant << 13U);
                }
                float out = 0.0f;
                std::memcpy(&out, &bits, sizeof(out));
                return out;
            };
            pool.parallelFor(0U, core_h, 32U, [&](uint32_t ry0, uint32_t ry1, uint32_t) {
                for (uint32_t r = ry0; r < ry1; ++r) {
                    const size_t src_row = static_cast<size_t>(core_row_off + r) * w;
                    const size_t dst_row = static_cast<size_t>(core_y0 + r) * w;
                    for (uint32_t x = 0; x < w; ++x) {
                        const size_t si = src_row + x;
                        const size_t di = (dst_row + x) * 3U;
                        float ro = 0.0f;
                        float go = 0.0f;
                        float bo = 0.0f;
                        applyCcmSatDespillPixel(halfToFloat(cam_ptr[si * 4U + 0U]),
                                                halfToFloat(cam_ptr[si * 4U + 1U]),
                                                halfToFloat(cam_ptr[si * 4U + 2U]), sat_ptr[si],
                                                ccm, eff_sat, cfg.enable_highlight_magenta_despill,
                                                despill_thresh, despill_gate, &ro, &go, &bo);
                        lin_dst[di + 0U] = ro;
                        lin_dst[di + 1U] = go;
                        lin_dst[di + 2U] = bo;
                    }
                }
            });

            if (out_srgb && !fuse_all_with_linear) {
                if (checkAborted()) {
                    return false;
                }
                auto ts2 = std::chrono::steady_clock::now();
                if (!rt_->submitAndWait([&](VkCommandBufferHandle cb) {
                        recordPostDemosaicPasses(cb);
                        rt_->recordHostReadBarrier(cb);
                    })) {
                    return false;
                }
                auto ts3 = std::chrono::steady_clock::now();
                timings.ccm_tonemap_ms +=
                    std::chrono::duration<double, std::milli>(ts3 - ts2).count();
            }
        } else {
            auto tg0 = std::chrono::steady_clock::now();
            if (!rt_->submitAndWait([&](VkCommandBufferHandle cb) {
                    rt_->cmd_bind_pipeline(cb, kVkPipelineBindPointCompute, bl_pipe);
                    rt_->cmd_bind_ds(cb, kVkPipelineBindPointCompute, rt_->pl_black_lsc, 0U, 1U,
                                     &rt_->ds_black_lsc, 0U, nullptr);
                    rt_->cmd_push_constants(cb, rt_->pl_black_lsc, kVkShaderStageComputeBit, 0U,
                                            sizeof(BlackLscPush), &bl_pc);
                    rt_->cmd_dispatch(cb, gx, gy, 1U);
                    rt_->recordComputeBarrier(cb);

                    rt_->cmd_bind_pipeline(cb, kVkPipelineBindPointCompute,
                                           rt_->pipe_demosaic[raw.is_quad_bayer ? 1U : 0U]);
                    rt_->cmd_bind_ds(cb, kVkPipelineBindPointCompute, rt_->pl_demosaic, 0U, 1U,
                                     &rt_->ds_demosaic, 0U, nullptr);
                    rt_->cmd_push_constants(cb, rt_->pl_demosaic, kVkShaderStageComputeBit, 0U,
                                            sizeof(DemosaicPush), &dm_pc);
                    rt_->cmd_dispatch(cb, gx, gy, 1U);
                    rt_->recordComputeBarrier(cb);

                    recordPostDemosaicPasses(cb);
                    rt_->recordHostReadBarrier(cb);
                })) {
                return false;
            }
            auto tg1 = std::chrono::steady_clock::now();
            timings.ccm_tonemap_ms += std::chrono::duration<double, std::milli>(tg1 - tg0).count();
        }

        if (out_srgb) {
            auto tr0 = std::chrono::steady_clock::now();
            const GpuBuffer& final_srgb_buf =
                final_in_rgba8 ? rt_->buf_final_rgba8 : rt_->buf_sdr_out;
            rt_->invalidateBuffer(final_srgb_buf);
            convertRgbaU8ToRgbU8Rows(static_cast<const uint8_t*>(final_srgb_buf.mapped), w,
                                     core_row_off, core_h, out_srgb->rgb.data(), core_y0, pool);
            auto tr1 = std::chrono::steady_clock::now();
            timings.readback_ms += std::chrono::duration<double, std::milli>(tr1 - tr0).count();
        }
        timings.strips_dispatched++;
    }

    if (out_timings) {
        *out_timings = timings;
    }
    return true;
}

Status VulkanIspPipeline::process(const RawImage& raw, const SensorProfile& profile,
                                  const LinearIspConfig& cfg, RgbImageF32* out_linear,
                                  RgbImageU8* out_srgb) {
    return processWithAbort(raw, profile, cfg, out_linear, out_srgb, nullptr);
}

Status VulkanIspPipeline::processWithAbort(const RawImage& raw, const SensorProfile& profile,
                                           const LinearIspConfig& cfg, RgbImageF32* out_linear,
                                           RgbImageU8* out_srgb,
                                           const std::atomic<bool>* abort_flag) {
    if (!raw.valid()) {
        return Status::Error(ErrorCode::InvalidArgument, "invalid input RawImage");
    }
    if (abort_flag && abort_flag->load(std::memory_order_acquire)) {
        return Status::Error(ErrorCode::InvalidState, "capture request aborted by flush");
    }
    if (!initialized_.load(std::memory_order_acquire)) {
        Status ist = initialize();
        if (!ist.ok()) {
            return ist;
        }
    }
    auto t0 = std::chrono::steady_clock::now();
    VulkanPassTimings timings{};
    bool aborted = false;
    if (processGpu(raw, profile, cfg, out_linear, out_srgb, &timings, abort_flag, &aborted)) {
        auto t1 = std::chrono::steady_clock::now();
        timings.total_ms = std::chrono::duration<double, std::milli>(t1 - t0).count();
        {
            std::lock_guard<std::mutex> tlock(timings_mu_);
            last_timings_ = timings;
        }
        return Status::Ok();
    }
    if (aborted || (abort_flag && abort_flag->load(std::memory_order_acquire))) {
        return Status::Error(ErrorCode::InvalidState, "capture request aborted by flush");
    }

    RawImage unpacked_holder;
    const RawImage* cpu_raw = &raw;
    if (!raw.hasUnpackedRaw16() && raw.hasPackedMtkRaw10()) {
        unpacked_holder.width = raw.width;
        unpacked_holder.height = raw.height;
        unpacked_holder.sensor_full_width = raw.sensor_full_width;
        unpacked_holder.sensor_full_height = raw.sensor_full_height;
        unpacked_holder.sensor_crop_x = raw.sensor_crop_x;
        unpacked_holder.sensor_crop_y = raw.sensor_crop_y;
        unpacked_holder.bit_depth = raw.bit_depth;
        unpacked_holder.cfa = raw.cfa;
        unpacked_holder.is_quad_bayer = raw.is_quad_bayer;
        unpacked_holder.black_level = raw.black_level;
        unpacked_holder.white_level = raw.white_level;
        const uint32_t stride =
            raw.packed_stride_bytes > 0U ? raw.packed_stride_bytes : (raw.width / 4U) * 5U;
        RawImage::ScopedCpuReadSync cpu_sync(&raw);
        Status ust = unpackMtkRaw10(raw.packedData(), raw.packedSize(), raw.width, raw.height,
                                    stride, &unpacked_holder.pixels);
        if (!ust.ok()) {
            return ust;
        }
        cpu_raw = &unpacked_holder;
    }
    Status st = cpu_fallback_.process(*cpu_raw, profile, cfg, out_linear, out_srgb);
    auto t1 = std::chrono::steady_clock::now();
    VulkanPassTimings cpu_timings{};
    cpu_timings.total_ms = std::chrono::duration<double, std::milli>(t1 - t0).count();
    cpu_timings.used_gpu_device = false;
    cpu_timings.verified_shaders = loaded_shader_count_.load(std::memory_order_acquire);
    {
        std::lock_guard<std::mutex> tlock(timings_mu_);
        last_timings_ = cpu_timings;
    }
    return st;
}

bool VulkanIspPipeline::processVideoFrameGpu(const RawImage& raw, const uint16_t* host_pixels,
                                             AHardwareBuffer* raw_ahb,
                                             const SensorProfile& profile,
                                             const LinearIspConfig& cfg,
                                             const RollingShutterMesh& eis_mesh, uint32_t out_w,
                                             uint32_t out_h, YuvColorStandard standard,
                                             YuvRange range, Nv12Image* out_nv12,
                                             VideoGpuTimings* out_timings, Status* out_error,
                                             uint64_t raw_frame_token,
                                             const DirectYuvWriteFn& direct_sink,
                                             bool allow_full_res_mhc,
                                             const DirectNv12DmabufTarget* direct_out_dmabuf,
                                             const DualVideoOutputSpec* secondary_out,
                                             StatsGrid* out_gpu_3a_stats,
                                             bool gpu_3a_need_sharpness) {
    if (secondary_out && secondary_out->out_zero_copy_dmabuf) {
        *secondary_out->out_zero_copy_dmabuf = false;
    }
    const uint32_t min_raw_dim = raw.is_quad_bayer ? 4U : 2U;
    const uint32_t raw_dim_mask = raw.is_quad_bayer ? 3U : 1U;
    const bool zero_copy = raw_ahb != nullptr;
    const uint32_t packed_stride =
        raw.packed_stride_bytes > 0U ? raw.packed_stride_bytes : (raw.width / 4U) * 5U;
    const bool packed_mtk = !zero_copy && !host_pixels && raw.hasPackedMtkRaw10() &&
                            (packed_stride & 3U) == 0U;
    auto fail = [out_error](ErrorCode code, const char* msg) -> bool {
        if (out_error) {
            *out_error = Status::Error(code, msg);
        }
        return false;
    };
    if (cfg_.force_cpu_fallback || !rt_) {
        return fail(ErrorCode::UnsupportedFormat,
                    "no Vulkan compute device is available for the video ISP path");
    }
    if (cfg.use_custom_tonemap_curve) {
        return fail(ErrorCode::UnsupportedFormat,
                    "custom tonemap curve uses CPU fallback");
    }
    if (raw.width < min_raw_dim || raw.height < min_raw_dim ||
        (raw.width & raw_dim_mask) != 0U || (raw.height & raw_dim_mask) != 0U || out_w < 2U ||
        out_h < 2U || (out_w & 1U) != 0U || (out_h & 1U) != 0U) {
        return fail(ErrorCode::InvalidArgument, "invalid video frame input or output dimensions");
    }
    if (!zero_copy && !host_pixels && !packed_mtk) {
        return fail(ErrorCode::InvalidArgument, "null RAW host plane for the upload video path");
    }
    std::mutex& video_lock_mu =
        rt_->video_has_dedicated_queue.load(std::memory_order_acquire) ? rt_->video_mu
                                                                       : rt_->gpu_mu;
    std::lock_guard<std::mutex> lock(video_lock_mu);
    if (!rt_->video_ready) {
        return fail(ErrorCode::InvalidState,
                    "the video ISP and EIS compute pipeline is not ready on this device");
    }
    if (zero_copy && !rt_->ahb_import_supported) {
        return fail(ErrorCode::UnsupportedFormat,
                    "VK_ANDROID_external_memory_android_hardware_buffer import is not available");
    }

    const uint64_t ssbo_limit = static_cast<uint64_t>(rt_->max_storage_buffer_range);
    const uint64_t max_raw_pixels = std::min<uint64_t>(ssbo_limit / 2ULL, 0x7FFFFFFFULL);
    if (static_cast<uint64_t>(raw.width) > max_raw_pixels / raw.height) {
        return fail(ErrorCode::InvalidArgument,
                    "RAW16 frame exceeds maxStorageBufferRange on this device");
    }
    if (out_w > 0xFFFFFFFCU) {
        return fail(ErrorCode::InvalidArgument,
                    "NV12 output width overflows the 32-bit row stride");
    }
    const uint64_t raw_npix = static_cast<uint64_t>(raw.width) * raw.height;
    const uint64_t packed_copy_bytes =
        packed_mtk ? static_cast<uint64_t>(packed_stride) * raw.height : raw_npix * sizeof(uint16_t);
    const uint64_t raw_packed_bytes =
        packed_mtk ? (((packed_copy_bytes + 3ULL) & ~3ULL) + 4ULL)
                   : (((raw_npix + 1ULL) / 2ULL) * 4ULL);
    const uint64_t stride_u32_64 = (static_cast<uint64_t>(out_w) + 3ULL) / 4ULL;
    const uint64_t row_bytes = stride_u32_64 * 4ULL;
    if (row_bytes == 0ULL || row_bytes > ssbo_limit / out_h) {
        return fail(ErrorCode::InvalidArgument,
                    "NV12 output exceeds maxStorageBufferRange on this device");
    }
    const uint32_t stride_u32 = static_cast<uint32_t>(stride_u32_64);
    const uint64_t y_bytes = row_bytes * out_h;
    const uint64_t uv_bytes = row_bytes * (out_h / 2U);
    if (raw_packed_bytes > ssbo_limit || y_bytes > ssbo_limit || uv_bytes > ssbo_limit) {
        return fail(ErrorCode::InvalidArgument,
                    "video frame buffers exceed maxStorageBufferRange on this device");
    }

    const LscTable& lsc = cfg.custom_lsc.valid() ? cfg.custom_lsc : profile.default_lsc;
    const bool do_lsc = cfg.enable_lsc && lsc.valid();
    const uint64_t lsc_bytes =
        do_lsc ? static_cast<uint64_t>(lsc.gains.size()) * sizeof(float) : 16ULL;

    uint32_t num_slices = 1U;
    buildScaledHomographiesInto(eis_mesh, out_w, out_h, &num_slices, &rt_->scratch_homog);
    const std::vector<float>& homog_vec4 = rt_->scratch_homog;
    const uint64_t homog_bytes = static_cast<uint64_t>(homog_vec4.size()) * sizeof(float);

    ImportedAhbSlot* ahb_slot = nullptr;
    VkBufferHandle in_dmabuf_buf = 0;
    uint64_t in_dmabuf_key = 0ULL;
    if (zero_copy) {
        bool newly_imported = false;
        ahb_slot = rt_->importAhb(raw_ahb, raw_packed_bytes, &newly_imported);
        if (!ahb_slot) {
            return fail(ErrorCode::UnsupportedFormat,
                        "AHardwareBuffer import into a Vulkan storage buffer failed");
        }
    } else if (packed_mtk && raw.hasBorrowedDmabuf() && rt_->dmabuf_import_supported) {
        const uint64_t dmabuf_req_bytes = (packed_copy_bytes + 3ULL) & ~3ULL;
        if (raw.borrowed_dmabuf_size >= dmabuf_req_bytes) {
            if (ImportedDmabufSlot* dmabuf_slot =
                    rt_->importDmabuf(raw.borrowed_dmabuf_key, raw.borrowed_dmabuf_fd,
                                      raw.borrowed_dmabuf_size, dmabuf_req_bytes)) {
                in_dmabuf_buf = dmabuf_slot->buffer;
                in_dmabuf_key = raw.borrowed_dmabuf_key;
            }
        }
    }
    const bool zero_copy_dmabuf = (in_dmabuf_buf != 0);

    VkBufferHandle out_dmabuf_buf = 0;
    uint32_t eff_stride_u32 = stride_u32;
    uint64_t out_y_off = 0ULL;
    uint64_t out_y_range = kVkWholeSize;
    uint64_t out_uv_off = 0ULL;
    uint64_t out_uv_range = kVkWholeSize;
    if (direct_out_dmabuf && direct_out_dmabuf->valid() && rt_->dmabuf_import_supported &&
        (out_w & 3U) == 0U && direct_out_dmabuf->y_stride >= out_w &&
        direct_out_dmabuf->key != in_dmabuf_key &&
        (static_cast<uint64_t>(direct_out_dmabuf->y_offset) % rt_->min_ssbo_offset_align) == 0ULL &&
        (static_cast<uint64_t>(direct_out_dmabuf->uv_offset) % rt_->min_ssbo_offset_align) ==
            0ULL) {
        const uint64_t zc_y_bytes = static_cast<uint64_t>(direct_out_dmabuf->y_stride) * out_h;
        const uint64_t zc_uv_bytes =
            static_cast<uint64_t>(direct_out_dmabuf->uv_stride) * (out_h / 2U);
        const uint64_t zc_y_end = static_cast<uint64_t>(direct_out_dmabuf->y_offset) + zc_y_bytes;
        const uint64_t zc_uv_end =
            static_cast<uint64_t>(direct_out_dmabuf->uv_offset) + zc_uv_bytes;
        const bool non_overlap = (zc_y_end <= direct_out_dmabuf->uv_offset) ||
                                 (zc_uv_end <= direct_out_dmabuf->y_offset);
        const uint64_t zc_req_bytes = std::max(zc_y_end, zc_uv_end);
        if (non_overlap && zc_y_bytes > 0ULL && zc_uv_bytes > 0ULL && zc_y_bytes <= ssbo_limit &&
            zc_uv_bytes <= ssbo_limit && zc_req_bytes <= direct_out_dmabuf->buf_size &&
            zc_req_bytes <= ssbo_limit) {
            if (ImportedDmabufSlot* out_slot = rt_->importDmabuf(
                    direct_out_dmabuf->key, direct_out_dmabuf->dmabuf_fd,
                    direct_out_dmabuf->buf_size, zc_req_bytes, in_dmabuf_key)) {
                out_dmabuf_buf = out_slot->buffer;
                eff_stride_u32 = direct_out_dmabuf->y_stride >> 2U;
                out_y_off = direct_out_dmabuf->y_offset;
                out_y_range = zc_y_bytes;
                out_uv_off = direct_out_dmabuf->uv_offset;
                out_uv_range = zc_uv_bytes;
            }
        }
    }
    const bool zero_copy_out_dmabuf = (out_dmabuf_buf != 0);
    const uint64_t primary_out_key = zero_copy_out_dmabuf ? direct_out_dmabuf->key : 0ULL;

    const bool run_secondary = (secondary_out != nullptr);
    bool fused_dual = false;
    uint32_t sec_w = 0U;
    uint32_t sec_h = 0U;
    uint32_t sec_stride_u32 = 0U;
    uint32_t sec_eff_stride_u32 = 0U;
    uint64_t sec_y_bytes = 0ULL;
    uint64_t sec_uv_bytes = 0ULL;
    VkBufferHandle sec_out_dmabuf_buf = 0;
    uint64_t sec_y_off = 0ULL;
    uint64_t sec_y_range = kVkWholeSize;
    uint64_t sec_uv_off = 0ULL;
    uint64_t sec_uv_range = kVkWholeSize;
    if (run_secondary) {
        sec_w = secondary_out->out_w;
        sec_h = secondary_out->out_h;
        if (!secondary_out->out_nv12 || sec_w < 2U || sec_h < 2U || (sec_w & 1U) != 0U ||
            (sec_h & 1U) != 0U || sec_w > 0xFFFFFFFCU) {
            return fail(ErrorCode::InvalidArgument, "invalid secondary video output dimensions");
        }
        const float eff_roi_w =
            secondary_out->src_w > 0.5f ? secondary_out->src_w : static_cast<float>(out_w);
        const float eff_roi_h =
            secondary_out->src_h > 0.5f ? secondary_out->src_h : static_cast<float>(out_h);
        fused_dual = (sec_w == out_w && sec_h == out_h &&
                      std::fabs(secondary_out->src_x0) < 0.01f &&
                      std::fabs(secondary_out->src_y0) < 0.01f &&
                      std::fabs(eff_roi_w - static_cast<float>(out_w)) < 0.5f &&
                      std::fabs(eff_roi_h - static_cast<float>(out_h)) < 0.5f);
        if (!fused_dual && !rt_->nv12_scale_ready) {
            return fail(ErrorCode::InvalidState,
                        "secondary NV12 scale compute pipeline is not ready on this device");
        }
        const uint64_t sec_stride_u32_64 = (static_cast<uint64_t>(sec_w) + 3ULL) / 4ULL;
        const uint64_t sec_row_bytes = sec_stride_u32_64 * 4ULL;
        if (sec_row_bytes == 0ULL || sec_row_bytes > ssbo_limit / sec_h) {
            return fail(ErrorCode::InvalidArgument,
                        "secondary NV12 output exceeds maxStorageBufferRange on this device");
        }
        sec_stride_u32 = static_cast<uint32_t>(sec_stride_u32_64);
        sec_eff_stride_u32 = sec_stride_u32;
        sec_y_bytes = sec_row_bytes * sec_h;
        sec_uv_bytes = sec_row_bytes * (sec_h / 2U);
        if (sec_y_bytes > ssbo_limit || sec_uv_bytes > ssbo_limit) {
            return fail(ErrorCode::InvalidArgument,
                        "secondary NV12 output exceeds maxStorageBufferRange on this device");
        }
        const DirectNv12DmabufTarget* sec_dmabuf = secondary_out->direct_out_dmabuf;
        if (sec_dmabuf && sec_dmabuf->valid() && rt_->dmabuf_import_supported &&
            (sec_w & 3U) == 0U && sec_dmabuf->y_stride >= sec_w &&
            sec_dmabuf->key != in_dmabuf_key && sec_dmabuf->key != primary_out_key &&
            (static_cast<uint64_t>(sec_dmabuf->y_offset) % rt_->min_ssbo_offset_align) == 0ULL &&
            (static_cast<uint64_t>(sec_dmabuf->uv_offset) % rt_->min_ssbo_offset_align) == 0ULL) {
            const uint64_t s_y_bytes = static_cast<uint64_t>(sec_dmabuf->y_stride) * sec_h;
            const uint64_t s_uv_bytes =
                static_cast<uint64_t>(sec_dmabuf->uv_stride) * (sec_h / 2U);
            const uint64_t s_y_end = static_cast<uint64_t>(sec_dmabuf->y_offset) + s_y_bytes;
            const uint64_t s_uv_end = static_cast<uint64_t>(sec_dmabuf->uv_offset) + s_uv_bytes;
            const bool s_non_overlap =
                (s_y_end <= sec_dmabuf->uv_offset) || (s_uv_end <= sec_dmabuf->y_offset);
            const uint64_t s_req_bytes = std::max(s_y_end, s_uv_end);
            if (s_non_overlap && s_y_bytes > 0ULL && s_uv_bytes > 0ULL && s_y_bytes <= ssbo_limit &&
                s_uv_bytes <= ssbo_limit && s_req_bytes <= sec_dmabuf->buf_size &&
                s_req_bytes <= ssbo_limit) {
                if (ImportedDmabufSlot* sec_slot = rt_->importDmabuf(
                        sec_dmabuf->key, sec_dmabuf->dmabuf_fd, sec_dmabuf->buf_size, s_req_bytes,
                        in_dmabuf_key, primary_out_key)) {
                    sec_out_dmabuf_buf = sec_slot->buffer;
                    sec_eff_stride_u32 = sec_dmabuf->y_stride >> 2U;
                    sec_y_off = sec_dmabuf->y_offset;
                    sec_y_range = s_y_bytes;
                    sec_uv_off = sec_dmabuf->uv_offset;
                    sec_uv_range = s_uv_bytes;
                }
            }
        }
    }
    const bool sec_zero_copy_out_dmabuf = (sec_out_dmabuf_buf != 0);

    const VkBufferHandle prev_lsc_buf = rt_->buf_vid_lsc.buffer;
    const VkBufferHandle prev_ae_buf = rt_->buf_vid_ae.buffer;
    constexpr uint64_t kVideoAeBufBytes = 516ULL * sizeof(uint32_t);
    constexpr uint64_t kVideo3aStatsBytes = 3840ULL * sizeof(float);
    const bool run_secondary_scale = run_secondary && !fused_dual;
    if ((!zero_copy && !zero_copy_dmabuf &&
         !rt_->ensureBuffer(rt_->buf_vid_raw, raw_packed_bytes, kVkBufferUsageStorageBufferBit,
                            BufferAccess::Upload, &rt_->video_descriptors_dirty)) ||
        !rt_->ensureBuffer(rt_->buf_vid_lsc, lsc_bytes, kVkBufferUsageStorageBufferBit,
                           BufferAccess::Upload, &rt_->video_descriptors_dirty) ||
        !rt_->ensureBuffer(rt_->buf_vid_homog, homog_bytes, kVkBufferUsageStorageBufferBit,
                           BufferAccess::Upload, &rt_->video_descriptors_dirty) ||
        (!zero_copy_out_dmabuf &&
         !rt_->ensureBuffer(rt_->buf_vid_y, y_bytes, kVkBufferUsageStorageBufferBit,
                            BufferAccess::Readback, &rt_->video_descriptors_dirty)) ||
        (!zero_copy_out_dmabuf &&
         !rt_->ensureBuffer(rt_->buf_vid_uv, uv_bytes, kVkBufferUsageStorageBufferBit,
                            BufferAccess::Readback, &rt_->video_descriptors_dirty)) ||
        !rt_->ensureBuffer(rt_->buf_vid_ubo, sizeof(VideoParamsUbo), kVkBufferUsageUniformBufferBit,
                           BufferAccess::Upload, &rt_->video_descriptors_dirty) ||
        !rt_->ensureBuffer(rt_->buf_vid_ae, kVideoAeBufBytes, kVkBufferUsageStorageBufferBit,
                           BufferAccess::Upload, &rt_->video_descriptors_dirty) ||
        !rt_->ensureBuffer(rt_->buf_vid_3a_stats, kVideo3aStatsBytes,
                           kVkBufferUsageStorageBufferBit, BufferAccess::Readback,
                           &rt_->video_descriptors_dirty) ||
        (run_secondary && !sec_zero_copy_out_dmabuf &&
         !rt_->ensureBuffer(rt_->buf_vid2_y, sec_y_bytes, kVkBufferUsageStorageBufferBit,
                            BufferAccess::Readback,
                            fused_dual ? &rt_->video_descriptors_dirty
                                       : &rt_->nv12_scale_descriptors_dirty)) ||
        (run_secondary && !sec_zero_copy_out_dmabuf &&
         !rt_->ensureBuffer(rt_->buf_vid2_uv, sec_uv_bytes, kVkBufferUsageStorageBufferBit,
                            BufferAccess::Readback,
                            fused_dual ? &rt_->video_descriptors_dirty
                                       : &rt_->nv12_scale_descriptors_dirty)) ||
        (run_secondary_scale &&
         !rt_->ensureBuffer(rt_->buf_nv12_scale_ubo, sizeof(Nv12ScaleParamsUbo),
                            kVkBufferUsageUniformBufferBit, BufferAccess::Upload,
                            &rt_->nv12_scale_descriptors_dirty))) {
        rt_->releaseVideoBuffers();
        return fail(ErrorCode::UnsupportedFormat,
                    "video ISP storage buffer allocation failed on this device");
    }
    const VkBufferHandle input_buf =
        zero_copy ? ahb_slot->buffer
                  : (zero_copy_dmabuf ? in_dmabuf_buf : rt_->buf_vid_raw.buffer);
    if (input_buf == 0) {
        return fail(ErrorCode::UnsupportedFormat, "video ISP input storage buffer is not bound");
    }
    const VkBufferHandle out_y_buf = zero_copy_out_dmabuf ? out_dmabuf_buf : rt_->buf_vid_y.buffer;
    const VkBufferHandle out_uv_buf =
        zero_copy_out_dmabuf ? out_dmabuf_buf : rt_->buf_vid_uv.buffer;
    if (out_y_buf == 0 || out_uv_buf == 0) {
        return fail(ErrorCode::UnsupportedFormat, "video ISP output storage buffer is not bound");
    }
    VkBufferHandle sec_y_buf = out_y_buf;
    VkBufferHandle sec_uv_buf = out_uv_buf;
    uint64_t bind_sec_y_off = out_y_off;
    uint64_t bind_sec_y_range = out_y_range;
    uint64_t bind_sec_uv_off = out_uv_off;
    uint64_t bind_sec_uv_range = out_uv_range;
    if (run_secondary) {
        sec_y_buf = sec_zero_copy_out_dmabuf ? sec_out_dmabuf_buf : rt_->buf_vid2_y.buffer;
        sec_uv_buf = sec_zero_copy_out_dmabuf ? sec_out_dmabuf_buf : rt_->buf_vid2_uv.buffer;
        if (sec_y_buf == 0 || sec_uv_buf == 0) {
            return fail(ErrorCode::UnsupportedFormat,
                        "secondary NV12 output storage buffer is not bound");
        }
        if (fused_dual) {
            bind_sec_y_off = sec_y_off;
            bind_sec_y_range = sec_y_range;
            bind_sec_uv_off = sec_uv_off;
            bind_sec_uv_range = sec_uv_range;
        }
    }
    rt_->updateVideoDescriptors(input_buf, out_y_buf, out_y_off, out_y_range, out_uv_buf,
                                out_uv_off, out_uv_range, fused_dual ? sec_y_buf : out_y_buf,
                                bind_sec_y_off, bind_sec_y_range,
                                fused_dual ? sec_uv_buf : out_uv_buf, bind_sec_uv_off,
                                bind_sec_uv_range, rt_->buf_vid_3a_stats.buffer);
    if (run_secondary_scale) {
        rt_->updateNv12ScaleDescriptors(out_y_buf, out_y_off, out_y_range, out_uv_buf, out_uv_off,
                                        out_uv_range, sec_y_buf, sec_y_off, sec_y_range, sec_uv_buf,
                                        sec_uv_off, sec_uv_range);
    }

    auto tu0 = std::chrono::steady_clock::now();
    bool reuse_uploaded_raw = false;
    if (!zero_copy && !zero_copy_dmabuf) {
        reuse_uploaded_raw =
            raw_frame_token != 0ULL && raw_frame_token == rt_->uploaded_vid_raw_token &&
            raw_packed_bytes == rt_->uploaded_vid_raw_bytes &&
            rt_->buf_vid_raw.buffer == rt_->uploaded_vid_raw_buf;
        if (!reuse_uploaded_raw) {
            if (packed_mtk) {
                RawImage::ScopedCpuReadSync cpu_sync(&raw);
                rt_->parallelMemcpy(rt_->buf_vid_raw.mapped, raw.packedData(),
                                    static_cast<size_t>(packed_copy_bytes));
                if (raw_packed_bytes > packed_copy_bytes) {
                    std::memset(static_cast<uint8_t*>(rt_->buf_vid_raw.mapped) + packed_copy_bytes,
                                0, static_cast<size_t>(raw_packed_bytes - packed_copy_bytes));
                }
            } else {
                const uint64_t copy_bytes = raw_npix * sizeof(uint16_t);
                rt_->parallelMemcpy(rt_->buf_vid_raw.mapped, host_pixels,
                                    static_cast<size_t>(copy_bytes));
                if ((raw_npix & 1ULL) != 0ULL) {
                    uint8_t* tail = static_cast<uint8_t*>(rt_->buf_vid_raw.mapped) + copy_bytes;
                    tail[0] = 0U;
                    tail[1] = 0U;
                }
            }
            rt_->flushBuffer(rt_->buf_vid_raw, raw_packed_bytes);
            rt_->uploaded_vid_raw_token = raw_frame_token;
            rt_->uploaded_vid_raw_bytes = raw_packed_bytes;
            rt_->uploaded_vid_raw_buf = rt_->buf_vid_raw.buffer;
        }
    } else {
        rt_->uploaded_vid_raw_token = 0ULL;
        rt_->uploaded_vid_raw_bytes = 0ULL;
        rt_->uploaded_vid_raw_buf = 0;
    }

    if (do_lsc) {
        const bool lsc_meta_same = rt_->buf_vid_lsc.buffer == prev_lsc_buf &&
                                   rt_->cached_vid_lsc.size() == lsc.gains.size() &&
                                   rt_->cached_vid_lsc_grid_w == lsc.grid_w &&
                                   rt_->cached_vid_lsc_grid_h == lsc.grid_h &&
                                   rt_->cached_vid_lsc_clamp == lsc.max_gain_clamp;
        const bool lsc_fast_same =
            lsc_meta_same && lsc.generation != 0ULL && rt_->cached_vid_lsc_gen == lsc.generation;
        const bool lsc_changed = !lsc_fast_same &&
                                 (!lsc_meta_same ||
                                  !std::equal(rt_->cached_vid_lsc.begin(),
                                              rt_->cached_vid_lsc.end(), lsc.gains.begin()));
        if (lsc_changed) {
            std::memcpy(rt_->buf_vid_lsc.mapped, lsc.gains.data(),
                        lsc.gains.size() * sizeof(float));
            rt_->flushBuffer(rt_->buf_vid_lsc, lsc.gains.size() * sizeof(float));
            rt_->cached_vid_lsc = lsc.gains;
            rt_->cached_vid_lsc_gen = lsc.generation;
            rt_->cached_vid_lsc_grid_w = lsc.grid_w;
            rt_->cached_vid_lsc_grid_h = lsc.grid_h;
            rt_->cached_vid_lsc_clamp = lsc.max_gain_clamp;
        }
    }
    std::memcpy(rt_->buf_vid_homog.mapped, homog_vec4.data(), static_cast<size_t>(homog_bytes));
    rt_->flushBuffer(rt_->buf_vid_homog, homog_bytes);

    const Matrix3x3 ccm =
        cfg.use_custom_ccm ? cfg.custom_ccm : profile.interpolateCcm(cfg.cct_kelvin);
    const float sat_clamped = std::clamp(cfg.saturation, 0.0f, 2.0f);
    const float iso_desat = 1.0f - 0.14f * smoothstepf(16.0f, 64.0f, cfg.analog_gain);
    const float eff_sat = sat_clamped * iso_desat;
    const float ev_scale =
        std::isfinite(cfg.exposure_ev_offset)
            ? std::pow(2.0f, std::clamp(cfg.exposure_ev_offset, -12.0f, 12.0f))
            : 1.0f;
    const float wl = std::max(raw.white_level, 1.0f);
    const uint32_t full_w = raw.sensor_full_width >= raw.width ? raw.sensor_full_width : raw.width;
    const uint32_t full_h =
        raw.sensor_full_height >= raw.height ? raw.sensor_full_height : raw.height;
    const float inv_full_w = full_w > 1U ? 1.0f / static_cast<float>(full_w - 1U) : 0.0f;
    const float inv_full_h = full_h > 1U ? 1.0f / static_cast<float>(full_h - 1U) : 0.0f;
    const float w_span = std::max(cfg.highlight_rolloff * 2.2f - 0.62f, 0.45f);
    const float alpha = (1.0f - 0.62f) / w_span;
    const float scale_x = static_cast<float>(raw.width) / static_cast<float>(std::max(out_w, 1U));
    const float scale_y = static_cast<float>(raw.height) / static_cast<float>(std::max(out_h, 1U));
    const bool bt709 = (standard == YuvColorStandard::Bt709);
    const bool full_range = (range == YuvRange::Full);
    const float kr = bt709 ? 0.2126f : 0.2990f;
    const float kb = bt709 ? 0.0722f : 0.1140f;
    const float kg = 1.0f - kr - kb;
    const float y_sc = full_range ? 1.0f : (219.0f / 255.0f);
    const float uv_sc = full_range ? 1.0f : (224.0f / 255.0f);
    const float y_off = full_range ? 0.0f : 16.0f;
    const float y_lo = full_range ? 0.0f : 16.0f;
    const float y_hi = full_range ? 255.0f : 235.0f;
    const float uv_lo = full_range ? 0.0f : 16.0f;
    const float uv_hi = full_range ? 255.0f : 240.0f;
    const float u_den = 2.0f * (1.0f - kb);
    const float v_den = 2.0f * (1.0f - kr);

    const uint32_t ae_unit = raw.is_quad_bayer ? 4U : 2U;
    uint32_t ae_step = ae_unit;
    if (raw_npix > 512ULL * 512ULL) {
        ae_step = std::max(32U, ae_unit);
    }
    const uint32_t ae_ncols = (raw.width >= ae_unit) ? ((raw.width - ae_unit) / ae_step + 1U) : 0U;
    const uint32_t ae_nrows =
        (raw.height >= ae_unit) ? ((raw.height - ae_unit) / ae_step + 1U) : 0U;
    const bool do_gpu_ae = cfg.enable_ltm && cfg.enable_auto_exposure &&
                           cfg.enable_video_digital_ae && ae_ncols > 0U && ae_nrows > 0U;
    const float sat_lo = std::clamp(cfg.highlight_sat_threshold, 0.70f, 0.92f);
    const float sat_hi = std::max(std::min(sat_lo + 0.08f, 0.96f), sat_lo + 0.02f);
    const float despill_thresh = std::max(cfg.highlight_despill_luma, 0.101f);
    const float despill_gate = despillLinearGate(despill_thresh);
    const uint32_t mid_s = num_slices / 2U;
    const float* mh = homog_vec4.data() + static_cast<size_t>(mid_s) * 12U;
    const float eff_scale_x = std::hypot(mh[0], mh[1]) * scale_x;
    const float eff_scale_y = std::hypot(mh[4], mh[5]) * scale_y;
    const bool do_full_res_mhc = allow_full_res_mhc && !raw.is_quad_bayer && raw.width >= 8U &&
                                 raw.height >= 8U && std::min(eff_scale_x, eff_scale_y) < 1.35f;
    const bool use_bilin = !do_full_res_mhc && !raw.is_quad_bayer && raw.width >= 8U &&
                           raw.height >= 8U && std::max(eff_scale_x, eff_scale_y) < 1.50f &&
                           rt_->pipe_video_eis_bilin[packed_mtk ? 1U : 0U] != 0;
    const bool use_fast_single_quad = !do_full_res_mhc && !use_bilin && !raw.is_quad_bayer &&
                                      std::min(eff_scale_x, eff_scale_y) >= 2.0f &&
                                      out_w >= 256U && out_h >= 256U;

    const uint32_t spec_idx = (packed_mtk ? 1U : 0U) | (raw.is_quad_bayer ? 2U : 0U);
    const bool want_gpu_3a =
        (out_gpu_3a_stats != nullptr && rt_->pipe_video_eis_stats3a[spec_idx] != 0);
    const uint32_t yuv_flags = (bt709 ? 1U : 0U) | (full_range ? 2U : 0U) |
                               (do_gpu_ae ? 4U : 0U) | (do_full_res_mhc ? 8U : 0U) |
                               (packed_mtk ? 16U : 0U) |
                               ((want_gpu_3a && gpu_3a_need_sharpness) ? 32U : 0U) |
                               (use_fast_single_quad ? 64U : 0U);
    const float safe_ag = std::isfinite(cfg.analog_gain) ? std::clamp(cfg.analog_gain, 1.0f, 64.0f)
                                                         : 1.0f;
    const float read_var = std::max(0.0f, profile.noise_model.variance(0.0f, safe_ag));
    const float shot_slope =
        std::max(0.0f, profile.noise_model.variance(1.0f, safe_ag) - read_var);
    VideoParamsUbo ubo{};
    ubo.ccm_row0[0] = ccm.m[0];
    ubo.ccm_row0[1] = ccm.m[1];
    ubo.ccm_row0[2] = ccm.m[2];
    ubo.ccm_row0[3] = read_var;
    ubo.ccm_row1[0] = ccm.m[3];
    ubo.ccm_row1[1] = ccm.m[4];
    ubo.ccm_row1[2] = ccm.m[5];
    ubo.ccm_row1[3] = shot_slope;
    ubo.ccm_row2[0] = ccm.m[6];
    ubo.ccm_row2[1] = ccm.m[7];
    ubo.ccm_row2[2] = ccm.m[8];
    ubo.black_level[0] = raw.black_level[0];
    ubo.black_level[1] = raw.black_level[1];
    ubo.black_level[2] = raw.black_level[2];
    ubo.black_level[3] = raw.black_level[3];
    ubo.wb_ev[0] = cfg.wb_gains[0];
    ubo.wb_ev[1] = cfg.wb_gains[1];
    ubo.wb_ev[2] = cfg.wb_gains[2];
    ubo.wb_ev[3] = ev_scale;
    ubo.lsc_white[0] = wl;
    ubo.lsc_white[1] = lsc.max_gain_clamp;
    ubo.lsc_white[2] = eff_sat;
    ubo.lsc_white[3] = cfg.shadow_lift;
    ubo.tone_extra[0] = cfg.highlight_rolloff;
    ubo.tone_extra[1] = 1.0f;
    ubo.tone_extra[2] = do_gpu_ae ? 0.0f
                                  : (std::isfinite(cfg.video_backlit_k)
                                         ? std::clamp(cfg.video_backlit_k, 0.0f, 0.35f)
                                         : 0.0f);
    ubo.tone_extra[3] = 0.0f;
    ubo.dims[0] = raw.width;
    ubo.dims[1] = raw.height;
    ubo.dims[2] = out_w;
    ubo.dims[3] = out_h;
    ubo.crop_full[0] = full_w;
    ubo.crop_full[1] = full_h;
    ubo.crop_full[2] = raw.sensor_crop_x;
    ubo.crop_full[3] = raw.sensor_crop_y;
    ubo.meta[0] = num_slices;
    ubo.meta[1] = static_cast<uint32_t>(raw.cfa);
    ubo.meta[2] = do_lsc ? lsc.grid_w : 0U;
    ubo.meta[3] = do_lsc ? lsc.grid_h : 0U;
    ubo.flags[0] = do_lsc ? 1U : 0U;
    ubo.flags[1] = raw.is_quad_bayer ? 1U : 0U;
    ubo.flags[2] = eff_stride_u32;
    ubo.flags[3] = yuv_flags;
    ubo.inv_bl_span[0] = 1.0f / std::max(wl - raw.black_level[0], 1.0f);
    ubo.inv_bl_span[1] = 1.0f / std::max(wl - raw.black_level[1], 1.0f);
    ubo.inv_bl_span[2] = 1.0f / std::max(wl - raw.black_level[2], 1.0f);
    ubo.inv_bl_span[3] = 1.0f / std::max(wl - raw.black_level[3], 1.0f);
    ubo.precomp0[0] = alpha;
    ubo.precomp0[1] = scale_x;
    ubo.precomp0[2] = scale_y;
    ubo.precomp0[3] = 1.0f / w_span;
    ubo.precomp1[0] = inv_full_w;
    ubo.precomp1[1] = inv_full_h;
    ubo.precomp1[2] = y_off;
    ubo.precomp1[3] = y_lo;
    ubo.y_coeff_hi[0] = kr * y_sc;
    ubo.y_coeff_hi[1] = kg * y_sc;
    ubo.y_coeff_hi[2] = kb * y_sc;
    ubo.y_coeff_hi[3] = y_hi;
    ubo.u_coeff_lo[0] = (-kr / u_den) * uv_sc;
    ubo.u_coeff_lo[1] = (-kg / u_den) * uv_sc;
    ubo.u_coeff_lo[2] = 0.5f * uv_sc;
    ubo.u_coeff_lo[3] = uv_lo;
    ubo.v_coeff_hi[0] = 0.5f * uv_sc;
    ubo.v_coeff_hi[1] = (-kg / v_den) * uv_sc;
    ubo.v_coeff_hi[2] = (-kb / v_den) * uv_sc;
    ubo.v_coeff_hi[3] = uv_hi;
    ubo.ae_params[0] = sat_lo;
    ubo.ae_params[1] = sat_hi;
    ubo.ae_params[2] = despill_thresh;
    ubo.ae_params[3] = despill_gate;
    ubo.ae_grid[0] = ae_step;
    ubo.ae_grid[1] = ae_ncols;
    ubo.ae_grid[2] = ae_nrows;
    ubo.ae_grid[3] = (cfg.enable_highlight_magenta_despill ? 1U : 0U) |
                     (packed_mtk ? ((packed_stride >> 2U) << 1U) : 0U);
    if (fused_dual) {
        const bool s709 = (secondary_out->standard == YuvColorStandard::Bt709);
        const bool sfull = (secondary_out->range == YuvRange::Full);
        const float skr = s709 ? 0.2126f : 0.2990f;
        const float skb = s709 ? 0.0722f : 0.1140f;
        const float skg = 1.0f - skr - skb;
        const float sy_sc = sfull ? 1.0f : (219.0f / 255.0f);
        const float suv_sc = sfull ? 1.0f : (224.0f / 255.0f);
        const float sy_off = sfull ? 0.0f : 16.0f;
        const float sy_lo = sfull ? 0.0f : 16.0f;
        const float sy_hi = sfull ? 255.0f : 235.0f;
        const float suv_lo = sfull ? 0.0f : 16.0f;
        const float suv_hi = sfull ? 255.0f : 240.0f;
        const float su_den = 2.0f * (1.0f - skb);
        const float sv_den = 2.0f * (1.0f - skr);
        const uint32_t sec_flags_bits =
            (secondary_out->standard == standard && secondary_out->range == range) ? 1U : 0U;
        ubo.sec_y_coeff_hi[0] = skr * sy_sc;
        ubo.sec_y_coeff_hi[1] = skg * sy_sc;
        ubo.sec_y_coeff_hi[2] = skb * sy_sc;
        ubo.sec_y_coeff_hi[3] = sy_hi;
        ubo.sec_u_coeff_lo[0] = (-skr / su_den) * suv_sc;
        ubo.sec_u_coeff_lo[1] = (-skg / su_den) * suv_sc;
        ubo.sec_u_coeff_lo[2] = 0.5f * suv_sc;
        ubo.sec_u_coeff_lo[3] = suv_lo;
        ubo.sec_v_coeff_hi[0] = 0.5f * suv_sc;
        ubo.sec_v_coeff_hi[1] = (-skg / sv_den) * suv_sc;
        ubo.sec_v_coeff_hi[2] = (-skb / sv_den) * suv_sc;
        ubo.sec_v_coeff_hi[3] = suv_hi;
        ubo.sec_precomp[0] = sy_off;
        ubo.sec_precomp[1] = sy_lo;
        std::memcpy(&ubo.sec_precomp[2], &sec_eff_stride_u32, sizeof(uint32_t));
        std::memcpy(&ubo.sec_precomp[3], &sec_flags_bits, sizeof(uint32_t));
    }

    const uint32_t out_cols_u32 = (out_w + 3U) >> 2U;
    const uint32_t gx = do_full_res_mhc ? ((stride_u32 + 3U) / 4U) : ((out_cols_u32 + 15U) / 16U);
    const uint32_t gy = do_full_res_mhc ? ((out_h + 15U) / 16U) : ((out_h + 7U) / 8U);
    const uint32_t ae_gx = (ae_ncols + 15U) / 16U;
    const uint32_t ae_gy = (ae_nrows + 15U) / 16U;
    bool run_ae_dispatch = false;
    bool same_ae_frame = false;
    if (do_gpu_ae) {
        if (!rt_->vid_ae_initialized || rt_->buf_vid_ae.buffer != prev_ae_buf) {
            std::memset(rt_->buf_vid_ae.mapped, 0, static_cast<size_t>(kVideoAeBufBytes));
            rt_->flushBuffer(rt_->buf_vid_ae, kVideoAeBufBytes);
            rt_->vid_ae_initialized = true;
            rt_->ae_frame_counter = 0U;
            rt_->ae_last_ev_scale = 0.0f;
            rt_->ae_vid_raw_token = 0ULL;
        }
        same_ae_frame =
            raw_frame_token != 0ULL && raw_frame_token == rt_->ae_vid_raw_token;
        if (!same_ae_frame) {
            const bool ev_jumped =
                std::fabs(ev_scale - rt_->ae_last_ev_scale) >
                0.15f * std::max(rt_->ae_last_ev_scale, 0.1f);
            const bool throttled_stream = raw_frame_token != 0ULL;
            run_ae_dispatch = !throttled_stream || rt_->ae_frame_counter == 0U || ev_jumped ||
                              (rt_->ae_frame_counter % 4U) == 0U;
            if (run_ae_dispatch) {
                ubo.tone_extra[3] =
                    (rt_->ae_frame_counter == 0U || ev_jumped) ? 1.0f
                                                               : (throttled_stream ? 0.28f : 0.18f);
            }
        }
    } else {
        rt_->vid_ae_initialized = false;
        rt_->ae_frame_counter = 0U;
        rt_->ae_last_ev_scale = 0.0f;
        rt_->ae_vid_raw_token = 0ULL;
    }
    std::memcpy(rt_->buf_vid_ubo.mapped, &ubo, sizeof(VideoParamsUbo));
    rt_->flushBuffer(rt_->buf_vid_ubo, sizeof(VideoParamsUbo));
    if (run_secondary_scale) {
        const Nv12ScaleParamsUbo sc_ubo = buildNv12ScaleUbo(
            out_w, out_h, eff_stride_u32, eff_stride_u32, standard, range, sec_w, sec_h,
            sec_eff_stride_u32, sec_eff_stride_u32, secondary_out->standard, secondary_out->range,
            secondary_out->src_x0, secondary_out->src_y0, secondary_out->src_w,
            secondary_out->src_h);
        std::memcpy(rt_->buf_nv12_scale_ubo.mapped, &sc_ubo, sizeof(Nv12ScaleParamsUbo));
        rt_->flushBuffer(rt_->buf_nv12_scale_ubo, sizeof(Nv12ScaleParamsUbo));
    }
    auto tu1 = std::chrono::steady_clock::now();
    const VkPipelineHandle main_pipe =
        fused_dual
            ? (do_full_res_mhc
                   ? rt_->pipe_video_eis_mhc_dual[packed_mtk ? 1U : 0U]
                   : (use_bilin ? rt_->pipe_video_eis_bilin_dual[packed_mtk ? 1U : 0U]
                                : rt_->pipe_video_eis_quad_dual[spec_idx]))
            : (do_full_res_mhc
                   ? rt_->pipe_video_eis_mhc[packed_mtk ? 1U : 0U]
                   : (use_bilin ? rt_->pipe_video_eis_bilin[packed_mtk ? 1U : 0U]
                                : rt_->pipe_video_eis_quad[spec_idx]));
    const VkPipelineHandle ae1_pipe = rt_->pipe_video_eis_ae1[spec_idx];
    const uint32_t sec_cols_u32 = (sec_w + 3U) >> 2U;
    const uint32_t sec_gx = run_secondary_scale ? ((sec_cols_u32 + 15U) / 16U) : 0U;
    const uint32_t sec_gy = run_secondary_scale ? ((sec_h + 7U) / 8U) : 0U;
    const bool want_video_timings = (out_timings != nullptr && out_timings->collect_gpu_timestamps);
    const VkQueryPoolHandle vid_qp =
        rt_->video_has_dedicated_queue.load(std::memory_order_acquire) ? rt_->video_query_pool
                                                                       : rt_->query_pool;
    auto tg0 = std::chrono::steady_clock::now();
    if (!rt_->submitVideoAndWait([&](VkCommandBufferHandle cb) {
            if (want_video_timings && vid_qp != 0 && rt_->cmd_reset_query_pool) {
                rt_->cmd_reset_query_pool(cb, vid_qp, 0U, 2U);
                rt_->recordVideoTimestamp(cb, kVkPipelineStageTopOfPipeBit, 0U);
            }
            rt_->cmd_bind_ds(cb, kVkPipelineBindPointCompute, rt_->pl_video_eis, 0U, 1U,
                             &rt_->ds_video_eis, 0U, nullptr);
            if (run_ae_dispatch) {
                rt_->cmd_bind_pipeline(cb, kVkPipelineBindPointCompute, ae1_pipe);
                rt_->cmd_dispatch(cb, ae_gx, ae_gy, 1U);
                rt_->recordComputeBarrier(cb);
                rt_->cmd_bind_pipeline(cb, kVkPipelineBindPointCompute, rt_->pipe_video_eis_ae2);
                rt_->cmd_dispatch(cb, 1U, 1U, 1U);
                rt_->recordComputeBarrier(cb);
            }
            rt_->cmd_bind_pipeline(cb, kVkPipelineBindPointCompute, main_pipe);
            rt_->cmd_dispatch(cb, gx, gy, 1U);
            if (want_gpu_3a) {
                rt_->cmd_bind_pipeline(cb, kVkPipelineBindPointCompute,
                                       rt_->pipe_video_eis_stats3a[spec_idx]);
                rt_->cmd_dispatch(cb, 2U, 2U, 1U);
            }
            if (run_secondary_scale) {
                rt_->recordComputeBarrier(cb);
                rt_->cmd_bind_ds(cb, kVkPipelineBindPointCompute, rt_->pl_nv12_scale, 0U, 1U,
                                 &rt_->ds_nv12_scale, 0U, nullptr);
                rt_->cmd_bind_pipeline(cb, kVkPipelineBindPointCompute, rt_->pipe_nv12_scale);
                rt_->cmd_dispatch(cb, sec_gx, sec_gy, 1U);
            }
            rt_->recordHostReadBarrier(cb);
            if (want_video_timings && vid_qp != 0) {
                rt_->recordVideoTimestamp(cb, kVkPipelineStageBottomOfPipeBit, 1U);
            }
        })) {
        rt_->vid_ae_initialized = false;
        rt_->ae_frame_counter = 0U;
        rt_->ae_last_ev_scale = 0.0f;
        rt_->ae_vid_raw_token = 0ULL;
        return fail(ErrorCode::HardwareError,
                    "video ISP and EIS compute dispatch did not complete on this device");
    }
    if (do_gpu_ae && !same_ae_frame) {
        if (raw_frame_token != 0ULL) {
            rt_->ae_vid_raw_token = raw_frame_token;
            ++rt_->ae_frame_counter;
        }
        if (run_ae_dispatch) {
            rt_->ae_last_ev_scale = ev_scale;
        }
    }
    auto tg1 = std::chrono::steady_clock::now();

    double gpu_kernel_ms = 0.0;
    if (want_video_timings) {
        if (!rt_->readVideoTimestampRangeMs(&gpu_kernel_ms) || gpu_kernel_ms <= 0.0001) {
            gpu_kernel_ms = std::chrono::duration<double, std::milli>(tg1 - tg0).count();
        }
    }

    auto tr0 = std::chrono::steady_clock::now();
    out_nv12->width = out_w;
    out_nv12->height = out_h;
    out_nv12->y_stride = zero_copy_out_dmabuf ? direct_out_dmabuf->y_stride : out_w;
    out_nv12->uv_stride = zero_copy_out_dmabuf ? direct_out_dmabuf->uv_stride : out_w;
    out_nv12->standard = standard;
    out_nv12->range = range;

    if (zero_copy_out_dmabuf) {
        out_nv12->y_plane.clear();
        out_nv12->uv_plane.clear();
    } else {
        rt_->invalidateBuffer(rt_->buf_vid_y);
        rt_->invalidateBuffer(rt_->buf_vid_uv);
        const uint8_t* src_y = static_cast<const uint8_t*>(rt_->buf_vid_y.mapped);
        const uint8_t* src_uv = static_cast<const uint8_t*>(rt_->buf_vid_uv.mapped);
        const size_t src_pitch = static_cast<size_t>(stride_u32) * 4U;
        const bool consumed_direct =
            direct_sink && direct_sink(src_y, src_uv, static_cast<uint32_t>(src_pitch), out_w, out_h);
        if (!consumed_direct) {
            out_nv12->y_plane.resize(static_cast<size_t>(out_w) * out_h);
            out_nv12->uv_plane.resize(static_cast<size_t>(out_w) * (out_h / 2U));
            if (src_pitch == out_w) {
                std::memcpy(out_nv12->y_plane.data(), src_y, out_nv12->y_plane.size());
                std::memcpy(out_nv12->uv_plane.data(), src_uv, out_nv12->uv_plane.size());
            } else {
                for (uint32_t y = 0; y < out_h; ++y) {
                    std::memcpy(out_nv12->y_plane.data() + static_cast<size_t>(y) * out_w,
                                src_y + static_cast<size_t>(y) * src_pitch, out_w);
                }
                for (uint32_t y = 0; y < out_h / 2U; ++y) {
                    std::memcpy(out_nv12->uv_plane.data() + static_cast<size_t>(y) * out_w,
                                src_uv + static_cast<size_t>(y) * src_pitch, out_w);
                }
            }
        } else {
            out_nv12->y_plane.clear();
            out_nv12->uv_plane.clear();
        }
    }
    if (run_secondary) {
        Nv12Image* sec_nv12 = secondary_out->out_nv12;
        sec_nv12->width = sec_w;
        sec_nv12->height = sec_h;
        sec_nv12->y_stride =
            sec_zero_copy_out_dmabuf ? secondary_out->direct_out_dmabuf->y_stride : sec_w;
        sec_nv12->uv_stride =
            sec_zero_copy_out_dmabuf ? secondary_out->direct_out_dmabuf->uv_stride : sec_w;
        sec_nv12->standard = secondary_out->standard;
        sec_nv12->range = secondary_out->range;
        if (secondary_out->out_zero_copy_dmabuf) {
            *secondary_out->out_zero_copy_dmabuf = sec_zero_copy_out_dmabuf;
        }
        if (sec_zero_copy_out_dmabuf) {
            sec_nv12->y_plane.clear();
            sec_nv12->uv_plane.clear();
        } else {
            rt_->invalidateBuffer(rt_->buf_vid2_y);
            rt_->invalidateBuffer(rt_->buf_vid2_uv);
            const uint8_t* src2_y = static_cast<const uint8_t*>(rt_->buf_vid2_y.mapped);
            const uint8_t* src2_uv = static_cast<const uint8_t*>(rt_->buf_vid2_uv.mapped);
            const size_t src2_pitch = static_cast<size_t>(sec_stride_u32) * 4U;
            const bool consumed2 = secondary_out->direct_sink &&
                                   secondary_out->direct_sink(src2_y, src2_uv,
                                                              static_cast<uint32_t>(src2_pitch),
                                                              sec_w, sec_h);
            if (!consumed2) {
                sec_nv12->y_plane.resize(static_cast<size_t>(sec_w) * sec_h);
                sec_nv12->uv_plane.resize(static_cast<size_t>(sec_w) * (sec_h / 2U));
                if (src2_pitch == sec_w) {
                    std::memcpy(sec_nv12->y_plane.data(), src2_y, sec_nv12->y_plane.size());
                    std::memcpy(sec_nv12->uv_plane.data(), src2_uv, sec_nv12->uv_plane.size());
                } else {
                    for (uint32_t y = 0; y < sec_h; ++y) {
                        std::memcpy(sec_nv12->y_plane.data() + static_cast<size_t>(y) * sec_w,
                                    src2_y + static_cast<size_t>(y) * src2_pitch, sec_w);
                    }
                    for (uint32_t y = 0; y < sec_h / 2U; ++y) {
                        std::memcpy(sec_nv12->uv_plane.data() + static_cast<size_t>(y) * sec_w,
                                    src2_uv + static_cast<size_t>(y) * src2_pitch, sec_w);
                    }
                }
            } else {
                sec_nv12->y_plane.clear();
                sec_nv12->uv_plane.clear();
            }
        }
    }
    if (want_gpu_3a) {
        rt_->invalidateBuffer(rt_->buf_vid_3a_stats);
        const auto* stats_ptr = static_cast<const float*>(rt_->buf_vid_3a_stats.mapped);
        const uint32_t cell = raw.is_quad_bayer ? 4U : 2U;
        const uint32_t s_cols = std::min(32U, raw.width / cell);
        const uint32_t s_rows = std::min(24U, raw.height / cell);
        const size_t ncells = static_cast<size_t>(s_cols) * s_rows;
        out_gpu_3a_stats->cols = s_cols;
        out_gpu_3a_stats->rows = s_rows;
        out_gpu_3a_stats->linear_rgb.resize(ncells);
        out_gpu_3a_stats->sharpness.resize(ncells);
        uint32_t clipped_cnt = 0U;
        for (size_t idx = 0U; idx < ncells; ++idx) {
            out_gpu_3a_stats->linear_rgb[idx] = {
                stats_ptr[idx * 4U + 0U],
                stats_ptr[idx * 4U + 1U],
                stats_ptr[idx * 4U + 2U],
            };
            out_gpu_3a_stats->sharpness[idx] = stats_ptr[idx * 4U + 3U];
            if (stats_ptr[3072U + idx] >= 0.5f) {
                ++clipped_cnt;
            }
        }
        out_gpu_3a_stats->highlight_clipped_fraction =
            ncells > 0U ? static_cast<float>(clipped_cnt) / static_cast<float>(ncells) : 0.0f;
    }
    if (do_gpu_ae) {
        rt_->invalidateBuffer(rt_->buf_vid_ae);
        const auto* ae_words = static_cast<const uint32_t*>(rt_->buf_vid_ae.mapped);
        if (ae_words != nullptr && ae_words[2] != 0U) {
            float gpu_ae_gain = 0.0f;
            std::memcpy(&gpu_ae_gain, &ae_words[0], sizeof(gpu_ae_gain));
            if (std::isfinite(gpu_ae_gain)) {
                video_ae_gain_.store(std::clamp(gpu_ae_gain, 0.85f, 1.95f),
                                     std::memory_order_release);
            }
        }
    }
    auto tr1 = std::chrono::steady_clock::now();

    if (out_timings) {
        out_timings->upload_ms = std::chrono::duration<double, std::milli>(tu1 - tu0).count();
        out_timings->gpu_kernel_ms = gpu_kernel_ms;
        out_timings->readback_ms = std::chrono::duration<double, std::milli>(tr1 - tr0).count();
        out_timings->used_gpu_device = true;
        out_timings->zero_copy_ahb = zero_copy;
        out_timings->zero_copy_dmabuf = zero_copy_dmabuf;
        out_timings->zero_copy_out_dmabuf = zero_copy_out_dmabuf;
    }
    return true;
}

Status VulkanIspPipeline::processVideoFrameCpu(const RawImage& raw_in, const SensorProfile& profile,
                                               const LinearIspConfig& cfg,
                                               const RollingShutterMesh& eis_mesh, uint32_t out_w,
                                               uint32_t out_h, YuvColorStandard standard,
                                               YuvRange range, Nv12Image* out_nv12,
                                               bool allow_full_res_mhc) {
    RawImage unpacked_holder;
    const RawImage* raw_ptr = &raw_in;
    if (raw_in.pixels.empty() && raw_in.hasPackedMtkRaw10()) {
        unpacked_holder.width = raw_in.width;
        unpacked_holder.height = raw_in.height;
        unpacked_holder.sensor_full_width = raw_in.sensor_full_width;
        unpacked_holder.sensor_full_height = raw_in.sensor_full_height;
        unpacked_holder.sensor_crop_x = raw_in.sensor_crop_x;
        unpacked_holder.sensor_crop_y = raw_in.sensor_crop_y;
        unpacked_holder.bit_depth = raw_in.bit_depth;
        unpacked_holder.cfa = raw_in.cfa;
        unpacked_holder.is_quad_bayer = raw_in.is_quad_bayer;
        unpacked_holder.black_level = raw_in.black_level;
        unpacked_holder.white_level = raw_in.white_level;
        const uint32_t stride = raw_in.packed_stride_bytes > 0U ? raw_in.packed_stride_bytes
                                                                : (raw_in.width / 4U) * 5U;
        RawImage::ScopedCpuReadSync cpu_sync(&raw_in);
        Status ust = unpackMtkRaw10(raw_in.packedData(), raw_in.packedSize(), raw_in.width,
                                    raw_in.height, stride, &unpacked_holder.pixels);
        if (!ust.ok()) {
            return ust;
        }
        raw_ptr = &unpacked_holder;
    }
    const RawImage& raw = *raw_ptr;
    if (cfg.use_custom_tonemap_curve) {
        RgbImageU8 full_srgb;
        Status st = cpu_fallback_.process(raw, profile, cfg, nullptr, &full_srgb);
        if (!st.ok()) {
            return st;
        }
        RgbImageU8 scaled;
        scaled.width = out_w;
        scaled.height = out_h;
        scaled.rgb.resize(static_cast<size_t>(out_w) * out_h * 3U);
        const float sx =
            out_w > 1U ? static_cast<float>(full_srgb.width - 1U) / static_cast<float>(out_w - 1U)
                       : 0.0f;
        const float sy =
            out_h > 1U ? static_cast<float>(full_srgb.height - 1U) / static_cast<float>(out_h - 1U)
                       : 0.0f;
        for (uint32_t y = 0; y < out_h; ++y) {
            const uint32_t src_y =
                std::min(static_cast<uint32_t>(std::lround(static_cast<float>(y) * sy)),
                         full_srgb.height - 1U);
            for (uint32_t x = 0; x < out_w; ++x) {
                const uint32_t src_x =
                    std::min(static_cast<uint32_t>(std::lround(static_cast<float>(x) * sx)),
                             full_srgb.width - 1U);
                const size_t si = (static_cast<size_t>(src_y) * full_srgb.width + src_x) * 3U;
                const size_t di = (static_cast<size_t>(y) * out_w + x) * 3U;
                scaled.rgb[di + 0U] = full_srgb.rgb[si + 0U];
                scaled.rgb[di + 1U] = full_srgb.rgb[si + 1U];
                scaled.rgb[di + 2U] = full_srgb.rgb[si + 2U];
            }
        }
        return encodeRgbToNv12(scaled, standard, range, out_nv12);
    }
    const LscTable& lsc = cfg.custom_lsc.valid() ? cfg.custom_lsc : profile.default_lsc;
    const bool do_lsc = cfg.enable_lsc && lsc.valid();
    const Matrix3x3 ccm =
        cfg.use_custom_ccm ? cfg.custom_ccm : profile.interpolateCcm(cfg.cct_kelvin);
    const float sat_clamped = std::clamp(cfg.saturation, 0.0f, 2.0f);
    const float iso_desat = 1.0f - 0.14f * smoothstepf(16.0f, 64.0f, cfg.analog_gain);
    const float eff_sat = sat_clamped * iso_desat;
    const float ev_scale =
        std::isfinite(cfg.exposure_ev_offset)
            ? std::pow(2.0f, std::clamp(cfg.exposure_ev_offset, -12.0f, 12.0f))
            : 1.0f;
    const float wl = std::max(raw.white_level, 1.0f);
    const uint32_t full_w = raw.sensor_full_width >= raw.width ? raw.sensor_full_width : raw.width;
    const uint32_t full_h =
        raw.sensor_full_height >= raw.height ? raw.sensor_full_height : raw.height;
    const float inv_full_w = full_w > 1U ? 1.0f / static_cast<float>(full_w - 1U) : 0.0f;
    const float inv_full_h = full_h > 1U ? 1.0f / static_cast<float>(full_h - 1U) : 0.0f;

    std::unique_ptr<TileWorkerPool> owned_pool;
    if (cfg.num_threads > 0U) {
        owned_pool = std::make_unique<TileWorkerPool>(cfg.num_threads);
    }
    TileWorkerPool& pool = owned_pool ? *owned_pool : TileWorkerPool::shared();
    AeStats ae{};
    if (cfg.enable_ltm && cfg.enable_auto_exposure && cfg.enable_video_digital_ae) {
        ae = computeGlobalAeStatsFromRaw(raw, cfg, ccm, eff_sat, lsc, do_lsc, nullptr, true);
        if (std::isfinite(ae.ae_gain)) {
            video_ae_gain_.store(std::clamp(ae.ae_gain, 0.85f, 1.95f), std::memory_order_release);
        }
    } else {
        ae.ae_gain = 1.0f;
        ae.backlit_k = std::isfinite(cfg.video_backlit_k)
                           ? std::clamp(cfg.video_backlit_k, 0.0f, 0.35f)
                           : 0.0f;
    }

    uint32_t num_slices = 1U;
    std::vector<float> homog_vec4 = buildScaledHomographies(eis_mesh, out_w, out_h, &num_slices);

    const float scale_x = static_cast<float>(raw.width) / static_cast<float>(std::max(out_w, 1U));
    const float scale_y = static_cast<float>(raw.height) / static_cast<float>(std::max(out_h, 1U));
    const uint32_t mid_s = num_slices / 2U;
    const float* mh = homog_vec4.data() + static_cast<size_t>(mid_s) * 12U;
    const float eff_scale_x = std::hypot(mh[0], mh[1]) * scale_x;
    const float eff_scale_y = std::hypot(mh[4], mh[5]) * scale_y;
    const bool do_full_res_mhc = allow_full_res_mhc && !raw.is_quad_bayer && raw.width >= 8U &&
                                 raw.height >= 8U && std::min(eff_scale_x, eff_scale_y) < 1.35f;
    const bool use_bilin = !do_full_res_mhc && !raw.is_quad_bayer && raw.width >= 8U &&
                           raw.height >= 8U && std::max(eff_scale_x, eff_scale_y) < 1.50f;
    const uint32_t shift = raw.is_quad_bayer ? 2U : 1U;
    const float inv_step = raw.is_quad_bayer ? 0.25f : 0.5f;
    const float off = raw.is_quad_bayer ? 1.5f : 0.5f;
    const uint32_t max_qx = std::max((raw.width >> shift) - 1U, 1U);
    const uint32_t max_qy = std::max((raw.height >> shift) - 1U, 1U);
    const uint32_t max_px = std::max(raw.width - 1U, 1U);
    const uint32_t max_py = std::max(raw.height - 1U, 1U);
    const uint32_t cfa = static_cast<uint32_t>(raw.cfa);
    const float inv_r = 1.0f / std::max(wl - raw.black_level[0], 1.0f);
    const float inv_g0 = 1.0f / std::max(wl - raw.black_level[1], 1.0f);
    const float inv_g1 = 1.0f / std::max(wl - raw.black_level[2], 1.0f);
    const float inv_b = 1.0f / std::max(wl - raw.black_level[3], 1.0f);
    const float inv_span_arr[4] = {inv_r, inv_g0, inv_g1, inv_b};
    const float ae_gain = ae.ae_gain > 0.1f ? ae.ae_gain : 1.0f;
    const float knee = 0.62f;
    const float w_span = std::max(cfg.highlight_rolloff * 2.2f - knee, 0.45f);
    const float alpha = (1.0f - knee) / w_span;
    const float sat_lo = std::clamp(cfg.highlight_sat_threshold, 0.70f, 0.92f);
    const float sat_hi = std::max(std::min(sat_lo + 0.08f, 0.96f), sat_lo + 0.02f);
    const float despill_thresh = std::max(cfg.highlight_despill_luma, 0.101f);
    const float despill_gate = despillLinearGate(despill_thresh);

    auto reflectIdx = [](int v, int mx) -> uint32_t {
        if (v < 0) {
            v = -v;
        } else if (v > mx) {
            v = 2 * mx - v;
        }
        return static_cast<uint32_t>(std::clamp(v, 0, mx));
    };

    auto loadRawAt = [&](int x, int y) -> float {
        const uint32_t cx = reflectIdx(x, static_cast<int>(max_px));
        const uint32_t cy = reflectIdx(y, static_cast<int>(max_py));
        return static_cast<float>(raw.pixels[static_cast<size_t>(cy) * raw.width + cx]);
    };

    auto loadNormRaw = [&](int x, int y, const std::array<float, 4>& lg) -> float {
        const uint32_t cx = reflectIdx(x, static_cast<int>(max_px));
        const uint32_t cy = reflectIdx(y, static_cast<int>(max_py));
        const uint32_t ch = (((cy & 1U) << 1U) | (cx & 1U)) ^ (cfa & 3U);
        const float pv = static_cast<float>(raw.pixels[static_cast<size_t>(cy) * raw.width + cx]);
        return (pv - raw.black_level[ch]) * inv_span_arr[ch] * lg[ch];
    };

    auto sampleMhc = [&](int px, int py, const std::array<float, 4>& lg,
                         std::array<float, 4>* out_rgba) {
        const uint32_t cx = static_cast<uint32_t>(std::clamp(px, 0, static_cast<int>(max_px)));
        const uint32_t cy = static_cast<uint32_t>(std::clamp(py, 0, static_cast<int>(max_py)));
        const uint32_t ch = (((cy & 1U) << 1U) | (cx & 1U)) ^ (cfa & 3U);
        const float c = loadNormRaw(px, py, lg);
        const float n1 = loadNormRaw(px, py - 1, lg);
        const float s1 = loadNormRaw(px, py + 1, lg);
        const float w1 = loadNormRaw(px - 1, py, lg);
        const float e1 = loadNormRaw(px + 1, py, lg);
        const float n2 = loadNormRaw(px, py - 2, lg);
        const float s2 = loadNormRaw(px, py + 2, lg);
        const float w2 = loadNormRaw(px - 2, py, lg);
        const float e2 = loadNormRaw(px + 2, py, lg);
        const float nw = loadNormRaw(px - 1, py - 1, lg);
        const float ne = loadNormRaw(px + 1, py - 1, lg);
        const float sw = loadNormRaw(px - 1, py + 1, lg);
        const float se = loadNormRaw(px + 1, py + 1, lg);
        const float max_raw = std::max(
            {loadRawAt(px, py), loadRawAt(px - 1, py), loadRawAt(px + 1, py), loadRawAt(px, py - 1),
             loadRawAt(px, py + 1), loadRawAt(px - 1, py - 1), loadRawAt(px + 1, py - 1),
             loadRawAt(px - 1, py + 1), loadRawAt(px + 1, py + 1)});
        const float max_raw5 = std::max(
            max_raw, std::max({loadRawAt(px, py - 2), loadRawAt(px, py + 2), loadRawAt(px - 2, py),
                               loadRawAt(px + 2, py)}));
        const bool use_bilin_hl = (max_raw5 > sat_lo * wl);
        float r = 0.0f;
        float g = 0.0f;
        float b = 0.0f;
        if (ch == 0U || ch == 3U) {
            g = use_bilin_hl
                    ? (n1 + s1 + w1 + e1) * 0.25f
                    : (4.0f * c + 2.0f * (n1 + s1 + w1 + e1) - (n2 + s2 + w2 + e2)) * 0.125f;
            const float opp =
                use_bilin_hl
                    ? (nw + ne + sw + se) * 0.25f
                    : (6.0f * c + 2.0f * (nw + ne + sw + se) - 1.5f * (n2 + s2 + w2 + e2)) * 0.125f;
            if (ch == 0U) {
                r = c;
                b = opp;
            } else {
                b = c;
                r = opp;
            }
        } else {
            g = c;
            const float diag = nw + ne + sw + se;
            const float h_col =
                use_bilin_hl
                    ? (w1 + e1) * 0.5f
                    : (5.0f * c + 4.0f * (w1 + e1) - (diag + w2 + e2) + 0.5f * (n2 + s2)) * 0.125f;
            const float v_col =
                use_bilin_hl
                    ? (n1 + s1) * 0.5f
                    : (5.0f * c + 4.0f * (n1 + s1) - (diag + n2 + s2) + 0.5f * (w2 + e2)) * 0.125f;
            if (ch == 1U) {
                r = h_col;
                b = v_col;
            } else {
                b = h_col;
                r = v_col;
            }
        }
        float cr = std::clamp(r * cfg.wb_gains[0] * ev_scale, -0.25f, 3.0f);
        float cg = std::clamp(g * cfg.wb_gains[1] * ev_scale, -0.25f, 3.0f);
        float cb = std::clamp(b * cfg.wb_gains[2] * ev_scale, -0.25f, 3.0f);
        const float sm_raw = smoothstepf(sat_lo, sat_hi, max_raw / wl);
        if (sm_raw > 0.0f) {
            const float y_c = 0.2126f * cr + 0.7152f * cg + 0.0722f * cb;
            const float neu = std::max(y_c, std::max(cg, std::min(cr, cb)));
            cr = cr * (1.0f - sm_raw) + neu * sm_raw;
            cg = cg * (1.0f - sm_raw) + neu * sm_raw;
            cb = cb * (1.0f - sm_raw) + neu * sm_raw;
        }
        (*out_rgba)[0] = cr;
        (*out_rgba)[1] = cg;
        (*out_rgba)[2] = cb;
        (*out_rgba)[3] = sm_raw;
    };

    auto sampleQuad = [&](uint32_t qx, uint32_t qy, const std::array<float, 4>& lg,
                          std::array<float, 4>* out_rgba) {
        float p00 = 0.0f;
        float p10 = 0.0f;
        float p01 = 0.0f;
        float p11 = 0.0f;
        if (raw.is_quad_bayer) {
            uint32_t bx = std::min(qx * 4U, (raw.width - 4U) & ~3U);
            uint32_t by = std::min(qy * 4U, (raw.height - 4U) & ~3U);
            p00 = static_cast<float>(raw.pixels[static_cast<size_t>(by) * raw.width + bx]);
            p10 = static_cast<float>(raw.pixels[static_cast<size_t>(by) * raw.width + bx + 2U]);
            p01 = static_cast<float>(raw.pixels[static_cast<size_t>(by + 2U) * raw.width + bx]);
            p11 =
                static_cast<float>(raw.pixels[static_cast<size_t>(by + 2U) * raw.width + bx + 2U]);
        } else {
            uint32_t bx = std::min(qx * 2U, (raw.width - 2U) & ~1U);
            uint32_t by = std::min(qy * 2U, (raw.height - 2U) & ~1U);
            const uint16_t* r0 = raw.pixels.data() + static_cast<size_t>(by) * raw.width + bx;
            const uint16_t* r1 = raw.pixels.data() + static_cast<size_t>(by + 1U) * raw.width + bx;
            p00 = static_cast<float>(r0[0]);
            p10 = static_cast<float>(r0[1]);
            p01 = static_cast<float>(r1[0]);
            p11 = static_cast<float>(r1[1]);
        }
        const float max_q = std::max({p00, p10, p01, p11});
        float r_raw = p00;
        float g0_raw = p10;
        float g1_raw = p01;
        float b_raw = p11;
        if (cfa == 1U) {
            r_raw = p10;
            g0_raw = p00;
            g1_raw = p11;
            b_raw = p01;
        } else if (cfa == 2U) {
            r_raw = p01;
            g0_raw = p11;
            g1_raw = p00;
            b_raw = p10;
        } else if (cfa == 3U) {
            r_raw = p11;
            g0_raw = p01;
            g1_raw = p10;
            b_raw = p00;
        }
        float r = (r_raw - raw.black_level[0]) * inv_r * lg[0];
        float g0 = (g0_raw - raw.black_level[1]) * inv_g0 * lg[1];
        float g1 = (g1_raw - raw.black_level[2]) * inv_g1 * lg[2];
        float b = (b_raw - raw.black_level[3]) * inv_b * lg[3];
        float cr = std::clamp(r * cfg.wb_gains[0] * ev_scale, -0.25f, 3.0f);
        float cg = std::clamp(0.5f * (g0 + g1) * cfg.wb_gains[1] * ev_scale, -0.25f, 3.0f);
        float cb = std::clamp(b * cfg.wb_gains[2] * ev_scale, -0.25f, 3.0f);
        const float sm_raw = smoothstepf(sat_lo, sat_hi, max_q / wl);
        if (sm_raw > 0.0f) {
            const float y_c = 0.2126f * cr + 0.7152f * cg + 0.0722f * cb;
            const float neu = std::max(y_c, std::max(cg, std::min(cr, cb)));
            cr = cr * (1.0f - sm_raw) + neu * sm_raw;
            cg = cg * (1.0f - sm_raw) + neu * sm_raw;
            cb = cb * (1.0f - sm_raw) + neu * sm_raw;
        }
        (*out_rgba)[0] = cr;
        (*out_rgba)[1] = cg;
        (*out_rgba)[2] = cb;
        (*out_rgba)[3] = sm_raw;
    };

    auto sampleBilin = [&](float spx, float spy, const std::array<float, 4>& lg,
                           std::array<float, 4>* out_rgba) {
        const int max_xi = static_cast<int>(max_px);
        const int max_yi = static_cast<int>(max_py);
        const int rx = static_cast<int>(cfa & 1U);
        const int ry = static_cast<int>((cfa >> 1U) & 1U);
        const int bx = 1 - rx;
        const int by = 1 - ry;
        const int gp = ((rx + ry) & 1) ^ 1;
        const int max_rx = std::max((max_xi - rx) >> 1, 0);
        const int max_ry = std::max((max_yi - ry) >> 1, 0);
        const int max_bx = std::max((max_xi - bx) >> 1, 0);
        const int max_by = std::max((max_yi - by) >> 1, 0);

        const float sc_r = inv_r * lg[0] * cfg.wb_gains[0] * ev_scale;
        const float sc_g0 = inv_g0 * lg[1] * cfg.wb_gains[1] * ev_scale;
        const float sc_g1 = inv_g1 * lg[2] * cfg.wb_gains[1] * ev_scale;
        const float sc_b = inv_b * lg[3] * cfg.wb_gains[2] * ev_scale;

        const float rfx = std::clamp((spx - static_cast<float>(rx)) * 0.5f, 0.0f,
                                     static_cast<float>(max_rx));
        const float rfy = std::clamp((spy - static_cast<float>(ry)) * 0.5f, 0.0f,
                                     static_cast<float>(max_ry));
        const int rx0 = static_cast<int>(rfx);
        const int ry0 = static_cast<int>(rfy);
        const int rx1 = std::min(rx0 + 1, max_rx);
        const int ry1 = std::min(ry0 + 1, max_ry);
        const float rtx = rfx - static_cast<float>(rx0);
        const float rty = rfy - static_cast<float>(ry0);
        const float r00 = loadRawAt(rx0 * 2 + rx, ry0 * 2 + ry);
        const float r10 = loadRawAt(rx1 * 2 + rx, ry0 * 2 + ry);
        const float r01 = loadRawAt(rx0 * 2 + rx, ry1 * 2 + ry);
        const float r11 = loadRawAt(rx1 * 2 + rx, ry1 * 2 + ry);
        float max_raw = std::max({r00, r10, r01, r11});
        const float r_mix = ((r00 * (1.0f - rtx) + r10 * rtx) * (1.0f - rty) +
                             (r01 * (1.0f - rtx) + r11 * rtx) * rty);
        float cr = (r_mix - raw.black_level[0]) * sc_r;

        const float bfx = std::clamp((spx - static_cast<float>(bx)) * 0.5f, 0.0f,
                                     static_cast<float>(max_bx));
        const float bfy = std::clamp((spy - static_cast<float>(by)) * 0.5f, 0.0f,
                                     static_cast<float>(max_by));
        const int bx0 = static_cast<int>(bfx);
        const int by0 = static_cast<int>(bfy);
        const int bx1 = std::min(bx0 + 1, max_bx);
        const int by1 = std::min(by0 + 1, max_by);
        const float btx = bfx - static_cast<float>(bx0);
        const float bty = bfy - static_cast<float>(by0);
        const float b00 = loadRawAt(bx0 * 2 + bx, by0 * 2 + by);
        const float b10 = loadRawAt(bx1 * 2 + bx, by0 * 2 + by);
        const float b01 = loadRawAt(bx0 * 2 + bx, by1 * 2 + by);
        const float b11 = loadRawAt(bx1 * 2 + bx, by1 * 2 + by);
        max_raw = std::max(max_raw, std::max({b00, b10, b01, b11}));
        const float b_mix = ((b00 * (1.0f - btx) + b10 * btx) * (1.0f - bty) +
                             (b01 * (1.0f - btx) + b11 * btx) * bty);
        float cb = (b_mix - raw.black_level[3]) * sc_b;

        const float px_c = std::clamp(spx, 0.0f, static_cast<float>(max_xi));
        const float py_c = std::clamp(spy, 0.0f, static_cast<float>(max_yi));
        const float du = 0.5f * (px_c + py_c - static_cast<float>(gp));
        const float dv = 0.5f * (px_c - py_c - static_cast<float>(gp));
        const int iu0 = static_cast<int>(std::floor(du));
        const int iv0 = static_cast<int>(std::floor(dv));
        const float fu = du - static_cast<float>(iu0);
        const float fv = dv - static_cast<float>(iv0);
        float cg = 0.0f;
        for (uint32_t gk = 0U; gk < 4U; ++gk) {
            const int iu = iu0 + static_cast<int>(gk & 1U);
            const int iv = iv0 + static_cast<int>((gk >> 1U) & 1U);
            const uint32_t gx_i = reflectIdx(iu + iv + gp, max_xi);
            const uint32_t gy_i = reflectIdx(iu - iv, max_yi);
            const float gv = static_cast<float>(raw.pixels[static_cast<size_t>(gy_i) * raw.width + gx_i]);
            max_raw = std::max(max_raw, gv);
            const bool is_g0 = ((static_cast<int>(gy_i) & 1) == ry);
            const float bl_g = is_g0 ? raw.black_level[1] : raw.black_level[2];
            const float sc_g = is_g0 ? sc_g0 : sc_g1;
            const float gw = (((gk & 1U) != 0U) ? fu : (1.0f - fu)) *
                             (((gk & 2U) != 0U) ? fv : (1.0f - fv));
            cg += (gv - bl_g) * sc_g * gw;
        }
        float sm_raw = 0.0f;
        if (max_raw > sat_lo * wl) {
            cr = std::clamp(cr, -0.25f, 3.0f);
            cg = std::clamp(cg, -0.25f, 3.0f);
            cb = std::clamp(cb, -0.25f, 3.0f);
            sm_raw = smoothstepf(sat_lo, sat_hi, max_raw / wl);
            const float y_c = 0.2126f * cr + 0.7152f * cg + 0.0722f * cb;
            const float neu = std::max(y_c, std::max(cg, std::min(cr, cb)));
            cr = cr * (1.0f - sm_raw) + neu * sm_raw;
            cg = cg * (1.0f - sm_raw) + neu * sm_raw;
            cb = cb * (1.0f - sm_raw) + neu * sm_raw;
        }
        (*out_rgba)[0] = std::clamp(cr, -0.25f, 3.0f);
        (*out_rgba)[1] = std::clamp(cg, -0.25f, 3.0f);
        (*out_rgba)[2] = std::clamp(cb, -0.25f, 3.0f);
        (*out_rgba)[3] = sm_raw;
    };

    RgbImageU8 rgb;
    rgb.width = out_w;
    rgb.height = out_h;
    rgb.rgb.resize(static_cast<size_t>(out_w) * out_h * 3U);

    pool.parallelFor(0U, out_h, 16U, [&](uint32_t y0, uint32_t y1, uint32_t) {
        for (uint32_t oy = y0; oy < y1; ++oy) {
            const uint32_t s =
                std::min((oy * num_slices) / std::max(out_h, 1U), num_slices - 1U);
            const float* hp = homog_vec4.data() + static_cast<size_t>(s) * 12U;
            uint8_t* dst = rgb.rgb.data() + static_cast<size_t>(oy) * out_w * 3U;
            const float fy = static_cast<float>(oy);
            for (uint32_t ox = 0; ox < out_w; ++ox) {
                const float fx = static_cast<float>(ox);
                float den = hp[8] * fx + hp[9] * fy + hp[10];
                float inv_den = std::abs(den) > 1e-6f ? (1.0f / den) : 1.0f;
                float sx = (hp[0] * fx + hp[1] * fy + hp[2]) * inv_den * scale_x;
                float sy = (hp[4] * fx + hp[5] * fy + hp[6]) * inv_den * scale_y;

                std::array<float, 4> lg = {1.0f, 1.0f, 1.0f, 1.0f};
                if (do_lsc) {
                    float nx = std::clamp(
                        (static_cast<float>(raw.sensor_crop_x) + sx) * inv_full_w, 0.0f, 1.0f);
                    float ny = std::clamp(
                        (static_cast<float>(raw.sensor_crop_y) + sy) * inv_full_h, 0.0f, 1.0f);
                    for (uint8_t ch = 0; ch < 4U; ++ch) {
                        lg[ch] = lsc.sample(nx, ny, ch);
                    }
                }

                float cam_r = 0.0f;
                float cam_g = 0.0f;
                float cam_b = 0.0f;
                float sm_raw = 0.0f;
                if (use_bilin) {
                    std::array<float, 4> bc{};
                    sampleBilin(sx, sy, lg, &bc);
                    cam_r = bc[0];
                    cam_g = bc[1];
                    cam_b = bc[2];
                    sm_raw = bc[3];
                } else {
                    std::array<float, 4> c00{};
                    std::array<float, 4> c10{};
                    std::array<float, 4> c01{};
                    std::array<float, 4> c11{};
                    float tx = 0.0f;
                    float ty = 0.0f;
                    if (do_full_res_mhc) {
                        const float pfx = std::clamp(sx, 0.0f, static_cast<float>(max_px));
                        const float pfy = std::clamp(sy, 0.0f, static_cast<float>(max_py));
                        const uint32_t px0 = static_cast<uint32_t>(pfx);
                        const uint32_t py0 = static_cast<uint32_t>(pfy);
                        const uint32_t px1 = std::min(px0 + 1U, max_px);
                        const uint32_t py1 = std::min(py0 + 1U, max_py);
                        tx = pfx - static_cast<float>(px0);
                        ty = pfy - static_cast<float>(py0);
                        sampleMhc(static_cast<int>(px0), static_cast<int>(py0), lg, &c00);
                        sampleMhc(static_cast<int>(px1), static_cast<int>(py0), lg, &c10);
                        sampleMhc(static_cast<int>(px0), static_cast<int>(py1), lg, &c01);
                        sampleMhc(static_cast<int>(px1), static_cast<int>(py1), lg, &c11);
                    } else {
                        const float qfx = std::clamp((sx - off) * inv_step, 0.0f,
                                                     static_cast<float>(max_qx));
                        const float qfy = std::clamp((sy - off) * inv_step, 0.0f,
                                                     static_cast<float>(max_qy));
                        const uint32_t qx0 = static_cast<uint32_t>(qfx);
                        const uint32_t qy0 = static_cast<uint32_t>(qfy);
                        const uint32_t qx1 = std::min(qx0 + 1U, max_qx);
                        const uint32_t qy1 = std::min(qy0 + 1U, max_qy);
                        tx = qfx - static_cast<float>(qx0);
                        ty = qfy - static_cast<float>(qy0);
                        sampleQuad(qx0, qy0, lg, &c00);
                        sampleQuad(qx1, qy0, lg, &c10);
                        sampleQuad(qx0, qy1, lg, &c01);
                        sampleQuad(qx1, qy1, lg, &c11);
                    }
                    cam_r = (c00[0] * (1.0f - tx) + c10[0] * tx) * (1.0f - ty) +
                            (c01[0] * (1.0f - tx) + c11[0] * tx) * ty;
                    cam_g = (c00[1] * (1.0f - tx) + c10[1] * tx) * (1.0f - ty) +
                            (c01[1] * (1.0f - tx) + c11[1] * tx) * ty;
                    cam_b = (c00[2] * (1.0f - tx) + c10[2] * tx) * (1.0f - ty) +
                            (c01[2] * (1.0f - tx) + c11[2] * tx) * ty;
                    sm_raw = (c00[3] * (1.0f - tx) + c10[3] * tx) * (1.0f - ty) +
                             (c01[3] * (1.0f - tx) + c11[3] * tx) * ty;
                }

                if (cfg.enable_highlight_magenta_despill) {
                    const float min_rb = std::min(cam_r, cam_b);
                    if (min_rb > cam_g && min_rb > 0.95f) {
                        const float rec = smoothstepf(0.95f, 1.35f, min_rb);
                        const float tgt = std::max(cam_g, min_rb);
                        cam_r = cam_r * (1.0f - rec) + tgt * rec;
                        cam_g = cam_g * (1.0f - rec) + tgt * rec;
                        cam_b = cam_b * (1.0f - rec) + tgt * rec;
                    }
                }
                float cr = ccm.m[0] * cam_r + ccm.m[1] * cam_g + ccm.m[2] * cam_b;
                float cg = ccm.m[3] * cam_r + ccm.m[4] * cam_g + ccm.m[5] * cam_b;
                float cb = ccm.m[6] * cam_r + ccm.m[7] * cam_g + ccm.m[8] * cam_b;
                float y_lin = 0.2126f * cr + 0.7152f * cg + 0.0722f * cb;
                if (y_lin <= 0.0f) {
                    cr = 0.0f;
                    cg = 0.0f;
                    cb = 0.0f;
                    y_lin = 0.0f;
                } else {
                    float c_min_s = std::min({cr, cg, cb});
                    if (c_min_s < 0.0f) {
                        float t_clip = y_lin / (y_lin - c_min_s);
                        cr = std::max(0.0f, y_lin + (cr - y_lin) * t_clip);
                        cg = std::max(0.0f, y_lin + (cg - y_lin) * t_clip);
                        cb = std::max(0.0f, y_lin + (cb - y_lin) * t_clip);
                    }
                }
                float sr = std::max(0.0f, y_lin + (cr - y_lin) * eff_sat);
                float sg = std::max(0.0f, y_lin + (cg - y_lin) * eff_sat);
                float sb = std::max(0.0f, y_lin + (cb - y_lin) * eff_sat);

                float c_max = std::max({sr, sg, sb});
                float c_min = std::min({sr, sg, sb});
                float c_mid = std::max(std::min(sr, sg), std::min(std::max(sr, sg), sb));
                float hi_sh = smoothstepf(0.92f, 1.38f, c_max) *
                              std::max(smoothstepf(0.45f, 0.85f, c_min),
                                       smoothstepf(1.00f, 1.38f, c_mid));
                float sm = std::max(sm_raw, hi_sh);
                if (sm > 0.0f) {
                    float neu = std::max({y_lin, sg, c_min});
                    sr = sr * (1.0f - sm) + neu * sm;
                    sg = sg * (1.0f - sm) + neu * sm;
                    sb = sb * (1.0f - sm) + neu * sm;
                }
                if (cfg.enable_highlight_magenta_despill) {
                    const float y_post = 0.2126f * sr + 0.7152f * sg + 0.0722f * sb;
                    const float min_rb_post = std::min(sr, sb);
                    if (min_rb_post > sg && y_post > despill_gate) {
                        const float srgb_l = srgbOetfScalar(y_post);
                        const float luma_lo = despillLumaLo(despill_thresh);
                        if (srgb_l > luma_lo) {
                            const float sc_r = srgbOetfScalar(sr);
                            const float sc_g = srgbOetfScalar(sg);
                            const float sc_b = srgbOetfScalar(sb);
                            const float smax = std::max({sc_r, sc_g, sc_b, 1e-4f});
                            const float smin = std::min({sc_r, sc_g, sc_b});
                            const float chroma = (smax - smin) / smax;
                            const float clip_mag = smoothstepf(0.95f, 1.30f, min_rb_post);
                            const float rb_asym = std::abs(sc_r - sc_b) /
                                                  std::max(std::min(sc_r, sc_b) - sc_g, 1e-4f);
                            const float led_w = std::max(
                                std::max(1.0f - smoothstepf(0.10f, 0.34f, rb_asym), clip_mag),
                                std::clamp(sm_raw, 0.0f, 1.0f));
                            const float neutral_w =
                                std::max(1.0f - smoothstepf(0.22f, 0.38f, chroma), clip_mag);
                            const float w = smoothstepf(luma_lo, despill_thresh, srgb_l) *
                                            neutral_w * led_w * 0.92f;
                            sr = sr * (1.0f - w) + y_post * w;
                            sg = sg * (1.0f - w) + y_post * w;
                            sb = sb * (1.0f - w) + y_post * w;
                        }
                    }
                }

                float hdr_y = std::max(0.2126f * sr + 0.7152f * sg + 0.0722f * sb, 1e-6f);
                float ys = hdr_y * ae_gain;
                float sh_boost = 1.0f + cfg.shadow_lift * 0.85f * std::exp(-ys * 7.5f);
                if (ae.backlit_k > 0.0f) {
                    sh_boost +=
                        ae.backlit_k * smoothstepf(0.008f, 0.032f, ys) * std::exp(-ys * 4.0f);
                }
                float xv = ys * sh_boost;
                float mapped = xv;
                if (xv > knee) {
                    float t = (xv - knee) / w_span;
                    mapped = knee + (1.0f - knee) * (t / (t + alpha));
                }
                float out_l = std::clamp(mapped, 0.0f, 1.0f);
                float sc = out_l / hdr_y;
                sr *= sc;
                sg *= sc;
                sb *= sc;
                float mn = std::min({sr, sg, sb});
                float mx = std::max({sr, sg, sb});
                float hi_w = smoothstepf(0.76f, 0.92f, out_l) *
                             std::max(smoothstepf(0.48f, 0.72f, mn),
                                      smoothstepf(1.05f, 1.45f, mx));
                if (hi_w > 0.0f) {
                    sr = sr * (1.0f - hi_w) + out_l * hi_w;
                    sg = sg * (1.0f - hi_w) + out_l * hi_w;
                    sb = sb * (1.0f - hi_w) + out_l * hi_w;
                }
                dst[ox * 3U + 0U] =
                    static_cast<uint8_t>(std::lround(srgbOetfScalar(sr) * 255.0f));
                dst[ox * 3U + 1U] =
                    static_cast<uint8_t>(std::lround(srgbOetfScalar(sg) * 255.0f));
                dst[ox * 3U + 2U] =
                    static_cast<uint8_t>(std::lround(srgbOetfScalar(sb) * 255.0f));
            }
        }
    });

    return encodeRgbToNv12(rgb, standard, range, out_nv12);
}

Status VulkanIspPipeline::processVideoFrame(const RawImage& raw, const SensorProfile& profile,
                                            const LinearIspConfig& cfg,
                                            const RollingShutterMesh& eis_mesh, uint32_t out_w,
                                            uint32_t out_h, Nv12Image* out_nv12,
                                            VideoGpuTimings* out_timings,
                                            YuvColorStandard standard, YuvRange range,
                                            uint64_t raw_frame_token,
                                            const DirectYuvWriteFn& direct_sink,
                                            bool allow_full_res_mhc,
                                            const DirectNv12DmabufTarget* direct_out_dmabuf,
                                            const DualVideoOutputSpec* secondary_out,
                                            StatsGrid* out_gpu_3a_stats,
                                            bool gpu_3a_need_sharpness) {
    const uint32_t min_raw_dim = raw.is_quad_bayer ? 4U : 2U;
    if (!raw.valid() || !out_nv12 || raw.width < min_raw_dim || raw.height < min_raw_dim ||
        out_w < 2U || out_h < 2U || (out_w & 1U) != 0U || (out_h & 1U) != 0U) {
        return Status::Error(ErrorCode::InvalidArgument,
                             "invalid video frame input or output dimensions");
    }
    if (secondary_out &&
        (!secondary_out->out_nv12 || secondary_out->out_w < 2U || secondary_out->out_h < 2U ||
         (secondary_out->out_w & 1U) != 0U || (secondary_out->out_h & 1U) != 0U)) {
        return Status::Error(ErrorCode::InvalidArgument,
                             "invalid secondary video frame output dimensions");
    }
    if (!initialized_.load(std::memory_order_acquire)) {
        Status ist = initialize();
        if (!ist.ok()) {
            return ist;
        }
    }
    auto t0 = std::chrono::steady_clock::now();
    VideoGpuTimings vt{};
    const uint16_t* host_pixels = raw.pixels.empty() ? nullptr : raw.pixels.data();
    if (processVideoFrameGpu(raw, host_pixels, nullptr, profile, cfg, eis_mesh, out_w, out_h,
                             standard, range, out_nv12, &vt, nullptr, raw_frame_token,
                             direct_sink, allow_full_res_mhc, direct_out_dmabuf, secondary_out,
                             out_gpu_3a_stats, gpu_3a_need_sharpness)) {
        if (hdr_buffers_warm_.load(std::memory_order_relaxed) ||
            bokeh_buffers_warm_.load(std::memory_order_relaxed)) {
            reclaimIdleStillBuffers(15000ULL);
        }
        auto t1 = std::chrono::steady_clock::now();
        vt.total_ms = std::chrono::duration<double, std::milli>(t1 - t0).count();
        if (out_timings) {
            *out_timings = vt;
        }
        return Status::Ok();
    }
    Status st = processVideoFrameCpu(raw, profile, cfg, eis_mesh, out_w, out_h, standard, range,
                                     out_nv12, allow_full_res_mhc);
    if (st.ok() && secondary_out) {
        if (secondary_out->out_zero_copy_dmabuf) {
            *secondary_out->out_zero_copy_dmabuf = false;
        }
        st = scaleConvertNv12Cpu(*out_nv12, *secondary_out);
        if (st.ok() && secondary_out->direct_sink && secondary_out->out_nv12->valid()) {
            const uint32_t sec_pitch =
                secondary_out->out_nv12->y_stride >= secondary_out->out_nv12->width
                    ? secondary_out->out_nv12->y_stride
                    : secondary_out->out_nv12->width;
            if (secondary_out->direct_sink(secondary_out->out_nv12->y_plane.data(),
                                           secondary_out->out_nv12->uv_plane.data(), sec_pitch,
                                           secondary_out->out_nv12->width,
                                           secondary_out->out_nv12->height)) {
                secondary_out->out_nv12->y_plane.clear();
                secondary_out->out_nv12->uv_plane.clear();
            }
        }
    }
    if (st.ok() && direct_sink && out_nv12->valid()) {
        const uint32_t pitch =
            out_nv12->y_stride >= out_nv12->width ? out_nv12->y_stride : out_nv12->width;
        if (direct_sink(out_nv12->y_plane.data(), out_nv12->uv_plane.data(), pitch, out_nv12->width,
                        out_nv12->height)) {
            out_nv12->y_plane.clear();
            out_nv12->uv_plane.clear();
        }
    }
    auto t1 = std::chrono::steady_clock::now();
    if (out_timings) {
        *out_timings = {};
        out_timings->total_ms = std::chrono::duration<double, std::milli>(t1 - t0).count();
        out_timings->used_gpu_device = false;
    }
    return st;
}

Status VulkanIspPipeline::processVideoFrameAhb(AHardwareBuffer* raw_ahb, uint32_t raw_width,
                                               uint32_t raw_height, CfaPattern bayer,
                                               uint16_t white_level, const SensorProfile& profile,
                                               const LinearIspConfig& cfg,
                                               const RollingShutterMesh& eis_mesh, uint32_t out_w,
                                               uint32_t out_h, Nv12Image* out_nv12,
                                               VideoGpuTimings* out_timings,
                                               YuvColorStandard standard, YuvRange range) {
    if (out_timings) {
        *out_timings = {};
    }
    if (!raw_ahb) {
        return Status::Error(ErrorCode::InvalidArgument,
                             "null AHardwareBuffer passed as video frame input");
    }
    if (!out_nv12 || raw_width < 4U || raw_height < 4U || (raw_width & 1U) != 0U ||
        (raw_height & 1U) != 0U || static_cast<uint8_t>(bayer) > 3U || white_level == 0U ||
        out_w < 2U || out_h < 2U || (out_w & 1U) != 0U || (out_h & 1U) != 0U) {
        return Status::Error(ErrorCode::InvalidArgument,
                             "invalid AHardwareBuffer video frame input or output dimensions");
    }
    constexpr uint64_t kMaxAhbRawPixels = 0x7FFFFFFFULL;
    if (static_cast<uint64_t>(raw_width) > kMaxAhbRawPixels / raw_height) {
        return Status::Error(ErrorCode::InvalidArgument,
                             "raw dimensions overflow AHB byte size");
    }
    if (out_w > 0xFFFFFFFCU) {
        return Status::Error(ErrorCode::InvalidArgument,
                             "NV12 output width overflows the 32-bit row stride");
    }
    if (!initialized_.load(std::memory_order_acquire)) {
        Status ist = initialize();
        if (!ist.ok()) {
            return ist;
        }
    }
    if (!deviceInfo().ahb_import_supported) {
        return Status::Error(
            ErrorCode::UnsupportedFormat,
            "zero-copy AHardwareBuffer import is unsupported on this Vulkan device");
    }

    RawImage frame_header;
    frame_header.width = raw_width;
    frame_header.height = raw_height;
    frame_header.sensor_full_width = raw_width;
    frame_header.sensor_full_height = raw_height;
    frame_header.sensor_crop_x = 0U;
    frame_header.sensor_crop_y = 0U;
    frame_header.bit_depth = profile.bit_depth;
    frame_header.cfa = bayer;
    frame_header.is_quad_bayer = false;
    frame_header.black_level = profile.black_level;
    frame_header.white_level = static_cast<float>(white_level);

    auto t0 = std::chrono::steady_clock::now();
    VideoGpuTimings vt{};
    Status gst = Status::Error(ErrorCode::UnsupportedFormat,
                               "zero-copy AHardwareBuffer video dispatch failed on this device");
    if (!processVideoFrameGpu(frame_header, nullptr, raw_ahb, profile, cfg, eis_mesh, out_w, out_h,
                              standard, range, out_nv12, &vt, &gst)) {
        if (out_timings) {
            *out_timings = {};
        }
        return gst;
    }
    auto t1 = std::chrono::steady_clock::now();
    vt.total_ms = std::chrono::duration<double, std::milli>(t1 - t0).count();
    if (out_timings) {
        *out_timings = vt;
    }
    return Status::Ok();
}

void VulkanIspPipeline::invalidateImportedBuffer(AHardwareBuffer* raw_ahb) {
    if (!rt_ || !raw_ahb) {
        return;
    }
    std::mutex& video_lock_mu =
        rt_->video_has_dedicated_queue.load(std::memory_order_acquire) ? rt_->video_mu
                                                                       : rt_->gpu_mu;
    std::lock_guard<std::mutex> lock(video_lock_mu);
    rt_->dropAhbSlot(raw_ahb);
}

void VulkanIspPipeline::invalidateImportedDmabuf(uint64_t key) {
    if (!rt_ || key == 0ULL) {
        return;
    }
    std::mutex& video_lock_mu =
        rt_->video_has_dedicated_queue.load(std::memory_order_acquire) ? rt_->video_mu
                                                                       : rt_->gpu_mu;
    std::lock_guard<std::mutex> lock(video_lock_mu);
    rt_->dropDmabufSlot(key);
}

size_t VulkanIspPipeline::preimportDmabufs(const std::vector<PreimportDmabufSpec>& specs) {
    if (cfg_.force_cpu_fallback || !rt_ || specs.empty() ||
        !initialized_.load(std::memory_order_acquire)) {
        return 0U;
    }
    std::mutex& video_lock_mu =
        rt_->video_has_dedicated_queue.load(std::memory_order_acquire) ? rt_->video_mu
                                                                       : rt_->gpu_mu;
    std::lock_guard<std::mutex> lock(video_lock_mu);
    if (!rt_->video_ready || !rt_->dmabuf_import_supported) {
        return 0U;
    }
    size_t imported = 0U;
    for (const auto& s : specs) {
        if (s.key == 0ULL || s.dmabuf_fd < 0 || s.buf_size == 0ULL) {
            continue;
        }
        const uint64_t req = (s.req_bytes > 0ULL && s.req_bytes <= s.buf_size)
                                 ? s.req_bytes
                                 : s.buf_size;
        if (req > rt_->max_storage_buffer_range) {
            continue;
        }
        if (rt_->importDmabuf(s.key, s.dmabuf_fd, s.buf_size, req) != nullptr) {
            ++imported;
        }
    }
    return imported;
}

void VulkanIspPipeline::clearImportedBuffers() {
    if (!rt_) {
        return;
    }
    std::scoped_lock<std::mutex, std::mutex> lock(rt_->gpu_mu, rt_->video_mu);
    rt_->releaseAhbSlots();
}

void VulkanIspPipeline::clearImportedDmabufs() {
    if (!rt_) {
        return;
    }
    std::scoped_lock<std::mutex, std::mutex> lock(rt_->gpu_mu, rt_->video_mu);
    rt_->releaseDmabufSlots();
}

void VulkanIspPipeline::releaseVideoBuffers() {
    if (!rt_) {
        return;
    }
    std::mutex& video_lock_mu =
        rt_->video_has_dedicated_queue.load(std::memory_order_acquire) ? rt_->video_mu
                                                                       : rt_->gpu_mu;
    std::lock_guard<std::mutex> lock(video_lock_mu);
    rt_->releaseVideoBuffers();
}

void VulkanIspPipeline::releaseStillBuffers() {
    if (!rt_) {
        return;
    }
    std::lock_guard<std::mutex> lock(rt_->gpu_mu);
    rt_->releaseIspBuffers();
    rt_->releaseHdrBuffers();
    rt_->releaseBokehBuffers();
    hdr_buffers_warm_.store(false, std::memory_order_release);
    hdr_last_used_ns_.store(0ULL, std::memory_order_release);
    bokeh_buffers_warm_.store(false, std::memory_order_release);
    bokeh_last_used_ns_.store(0ULL, std::memory_order_release);
}

void VulkanIspPipeline::reclaimIdleStillBuffers(uint64_t idle_ms) {
    if (!rt_) {
        return;
    }
    const bool hdr_warm = hdr_buffers_warm_.load(std::memory_order_acquire);
    const bool bokeh_warm = bokeh_buffers_warm_.load(std::memory_order_acquire);
    if (!hdr_warm && !bokeh_warm) {
        return;
    }
    const uint64_t idle_ns = idle_ms * 1000000ULL;
    const uint64_t pre_now_ns = static_cast<uint64_t>(
        std::chrono::duration_cast<std::chrono::nanoseconds>(
            std::chrono::steady_clock::now().time_since_epoch())
            .count());
    auto isExpired = [idle_ns](uint64_t now_val, uint64_t last_val) -> bool {
        if (last_val == 0ULL) {
            return true;
        }
        return now_val >= last_val && (now_val - last_val) >= idle_ns;
    };
    const bool hdr_may_reclaim =
        hdr_warm && isExpired(pre_now_ns, hdr_last_used_ns_.load(std::memory_order_acquire));
    const bool bokeh_may_reclaim =
        bokeh_warm && isExpired(pre_now_ns, bokeh_last_used_ns_.load(std::memory_order_acquire));
    if (!hdr_may_reclaim && !bokeh_may_reclaim) {
        return;
    }
    std::unique_lock<std::mutex> lock(rt_->gpu_mu, std::try_to_lock);
    if (!lock.owns_lock()) {
        return;
    }
    const uint64_t now_ns = static_cast<uint64_t>(
        std::chrono::duration_cast<std::chrono::nanoseconds>(
            std::chrono::steady_clock::now().time_since_epoch())
            .count());
    if (hdr_buffers_warm_.load(std::memory_order_acquire)) {
        const uint64_t recheck_ns = hdr_last_used_ns_.load(std::memory_order_acquire);
        if (isExpired(now_ns, recheck_ns)) {
            rt_->releaseHdrBuffers();
            hdr_buffers_warm_.store(false, std::memory_order_release);
            hdr_last_used_ns_.store(0ULL, std::memory_order_release);
        }
    }
    if (bokeh_buffers_warm_.load(std::memory_order_acquire)) {
        const uint64_t recheck_ns = bokeh_last_used_ns_.load(std::memory_order_acquire);
        if (isExpired(now_ns, recheck_ns)) {
            rt_->releaseBokehBuffers();
            bokeh_buffers_warm_.store(false, std::memory_order_release);
            bokeh_last_used_ns_.store(0ULL, std::memory_order_release);
        }
    }
}

size_t VulkanIspPipeline::importedBufferCount() const {
    if (!rt_) {
        return 0U;
    }
    std::mutex& video_lock_mu =
        rt_->video_has_dedicated_queue.load(std::memory_order_acquire) ? rt_->video_mu
                                                                       : rt_->gpu_mu;
    std::lock_guard<std::mutex> lock(video_lock_mu);
    return rt_->ahb_slots.size();
}

bool VulkanIspPipeline::mergeHdrPlusBurstGpu(const std::vector<const RawImage*>& burst,
                                             const SensorProfile& profile,
                                             const BurstAlignConfig& cfg,
                                             BurstMergeResult* out_result, double* out_merge_ms,
                                             const std::atomic<bool>* abort_flag,
                                             bool* out_aborted) {
    if (out_aborted) {
        *out_aborted = false;
    }
    if (abort_flag && abort_flag->load(std::memory_order_acquire)) {
        if (out_aborted) {
            *out_aborted = true;
        }
        return false;
    }
    if (cfg_.force_cpu_fallback || !rt_) {
        return false;
    }
    std::lock_guard<std::mutex> lock(rt_->gpu_mu);
    return mergeHdrPlusBurstGpuLocked(burst, profile, cfg, out_result, out_merge_ms, true,
                                      abort_flag, out_aborted);
}

bool VulkanIspPipeline::mergeHdrPlusBurstGpuLocked(const std::vector<const RawImage*>& burst,
                                                   const SensorProfile& profile,
                                                   const BurstAlignConfig& cfg,
                                                   BurstMergeResult* out_result,
                                                   double* out_merge_ms, bool readback_raw,
                                                   const std::atomic<bool>* abort_flag,
                                                   bool* out_aborted) {
    auto checkAborted = [&]() -> bool {
        if (abort_flag && abort_flag->load(std::memory_order_acquire)) {
            if (out_aborted) {
                *out_aborted = true;
            }
            return true;
        }
        return false;
    };
    if (checkAborted()) {
        return false;
    }
    if (cfg_.force_cpu_fallback || !rt_ || !out_result || burst.empty() || !burst[0]) {
        return false;
    }
    const RawImage& first = *burst[0];
    const bool all_unpacked_first = first.hasUnpackedRaw16();
    const bool all_packed_first = !all_unpacked_first && first.hasPackedMtkRaw10();
    if ((!all_unpacked_first && !all_packed_first) || (first.width & 1U) != 0U ||
        (first.height & 1U) != 0U || first.is_quad_bayer || first.width < 32U ||
        first.height < 32U) {
        return false;
    }
    uint32_t max_packed_stride = 0U;
    if (all_packed_first) {
        max_packed_stride = first.packed_stride_bytes > 0U ? first.packed_stride_bytes
                                                           : (first.width / 4U) * 5U;
    }
    for (size_t i = 1; i < burst.size(); ++i) {
        if (!burst[i] || burst[i]->width != first.width || burst[i]->height != first.height ||
            burst[i]->is_quad_bayer || burst[i]->cfa != first.cfa ||
            burst[i]->black_level != first.black_level ||
            burst[i]->white_level != first.white_level) {
            return false;
        }
        if (all_unpacked_first) {
            if (!burst[i]->hasUnpackedRaw16()) {
                return false;
            }
        } else {
            if (!burst[i]->hasPackedMtkRaw10()) {
                return false;
            }
            const uint32_t st = burst[i]->packed_stride_bytes > 0U ? burst[i]->packed_stride_bytes
                                                                   : (first.width / 4U) * 5U;
            max_packed_stride = std::max(max_packed_stride, st);
        }
    }
    const bool packed_mode = all_packed_first;

    auto t0 = std::chrono::steady_clock::now();
    if (burst.size() == 1U) {
        if (readback_raw) {
            const RawImage& src = *burst[0];
            if (!src.hasUnpackedRaw16() && src.hasPackedMtkRaw10()) {
                RawImage dst;
                dst.width = src.width;
                dst.height = src.height;
                dst.sensor_full_width = src.sensor_full_width;
                dst.sensor_full_height = src.sensor_full_height;
                dst.sensor_crop_x = src.sensor_crop_x;
                dst.sensor_crop_y = src.sensor_crop_y;
                dst.bit_depth = src.bit_depth;
                dst.cfa = src.cfa;
                dst.is_quad_bayer = src.is_quad_bayer;
                dst.black_level = src.black_level;
                dst.white_level = src.white_level;
                const uint32_t stride =
                    src.packed_stride_bytes > 0U ? src.packed_stride_bytes : (src.width / 4U) * 5U;
                RawImage::ScopedCpuReadSync cpu_sync(&src);
                if (!unpackMtkRaw10(src.packedData(), src.packedSize(), src.width, src.height,
                                    stride, &dst.pixels)
                         .ok()) {
                    return false;
                }
                out_result->merged_raw = std::move(dst);
            } else {
                out_result->merged_raw = src;
            }
        }
        out_result->reference_index = 0U;
        out_result->motion_fields.clear();
        out_result->mean_abs_shift_px = 0.0f;
        out_result->ghost_rejection_fraction = 0.0f;
        out_result->estimated_snr_gain_db = 0.0f;
        if (out_merge_ms) {
            *out_merge_ms = 0.0;
        }
        return true;
    }

    if (!rt_->hdr_ready || (packed_mode && rt_->pipe_hdr_merge_unpack_packed == 0)) {
        return false;
    }

    const uint32_t w = first.width;
    const uint32_t h = first.height;
    const uint32_t qw = w / 2U;
    const uint32_t qh = h / 2U;
    const uint64_t qn = static_cast<uint64_t>(qw) * qh;
    const uint64_t plane_bytes = qn * sizeof(float);
    const uint64_t ssbo_limit = static_cast<uint64_t>(rt_->max_storage_buffer_range);
    const uint32_t gpu_row_bytes = packed_mode ? ((max_packed_stride + 3U) & ~3U) : 0U;
    const uint32_t raw_row_u32 = gpu_row_bytes >> 2U;
    const uint32_t raw_frame_u32 = packed_mode ? (raw_row_u32 * h + 1U) : 0U;
    const uint64_t raw_frame_in_bytes =
        packed_mode ? (static_cast<uint64_t>(raw_frame_u32) * sizeof(uint32_t))
                    : (static_cast<uint64_t>(w) * h * sizeof(uint16_t));
    const uint64_t raw_frame_out_bytes = static_cast<uint64_t>(w) * h * sizeof(uint16_t);
    if (plane_bytes > ssbo_limit / 2ULL || raw_frame_in_bytes * 2ULL > ssbo_limit ||
        raw_frame_out_bytes > ssbo_limit) {
        return false;
    }

    constexpr uint32_t kTile = 16U;
    constexpr uint32_t kStride = 8U;
    const uint32_t grid_w = (qw <= kTile) ? 1U : ((qw - kTile + kStride - 1U) / kStride + 1U);
    const uint32_t grid_h = (qh <= kTile) ? 1U : ((qh - kTile + kStride - 1U) / kStride + 1U);
    const uint64_t ntiles = static_cast<uint64_t>(grid_w) * grid_h;

    uint32_t level_count = 1U;
    std::array<uint32_t, 5> lvl_w{};
    std::array<uint32_t, 5> lvl_h{};
    std::array<uint64_t, 5> lvl_off{};
    lvl_w[0] = qw;
    lvl_h[0] = qh;
    lvl_off[0] = 0ULL;
    uint64_t pyr_floats = 0ULL;
    {
        const uint32_t requested = std::clamp(cfg.pyramid_levels, 1U, 4U);
        for (uint32_t l = 1; l < requested; ++l) {
            if (lvl_w[l - 1U] < 16U || lvl_h[l - 1U] < 16U) {
                break;
            }
            lvl_w[l] = (lvl_w[l - 1U] + 1U) / 2U;
            lvl_h[l] = (lvl_h[l - 1U] + 1U) / 2U;
            lvl_off[l] = pyr_floats;
            pyr_floats += static_cast<uint64_t>(lvl_w[l]) * lvl_h[l];
            level_count = l + 1U;
        }
    }
    const uint64_t pyr_bytes = std::max<uint64_t>(pyr_floats * sizeof(float), 16ULL);

    const size_t nframes_all = burst.size();
    const uint32_t num_alts_total = static_cast<uint32_t>(nframes_all - 1U);
    const uint64_t alt_budget = ssbo_limit / 2ULL;
    uint32_t chunk_alts = num_alts_total;
    if (plane_bytes > 0ULL) {
        chunk_alts = static_cast<uint32_t>(std::max<uint64_t>(alt_budget / plane_bytes, 1ULL));
        chunk_alts = std::min(chunk_alts, num_alts_total);
    }
    if (raw_frame_in_bytes > 0ULL) {
        const uint64_t raw_alts_cap =
            std::max<uint64_t>((ssbo_limit - raw_frame_in_bytes) / raw_frame_in_bytes, 1ULL);
        chunk_alts = static_cast<uint32_t>(
            std::min<uint64_t>(static_cast<uint64_t>(chunk_alts), raw_alts_cap));
    }
    if (chunk_alts == 0U) {
        chunk_alts = 1U;
    }
    if (pyr_bytes > 0ULL && pyr_floats > 0ULL) {
        const uint64_t pyr_budget = std::max<uint64_t>(alt_budget / pyr_bytes, 1ULL);
        chunk_alts = static_cast<uint32_t>(
            std::min<uint64_t>(static_cast<uint64_t>(chunk_alts), pyr_budget));
        if (chunk_alts == 0U) {
            chunk_alts = 1U;
        }
    }
    chunk_alts = std::min(chunk_alts, 15U);
    const uint64_t alt_batch_bytes = plane_bytes * chunk_alts;
    const uint64_t pyr_batch_bytes = pyr_bytes * chunk_alts;
    const uint64_t raw_in_batch_bytes = raw_frame_in_bytes * (1ULL + chunk_alts);
    const uint64_t shift_slot_elems = ntiles * static_cast<uint64_t>(std::max(chunk_alts, 1U));
    const uint64_t shift_total_elems = (level_count > 1U) ? (shift_slot_elems * 2ULL) : shift_slot_elems;
    const uint64_t shift_bytes = shift_total_elems * 2ULL * sizeof(float);

    if (!rt_->ensureBuffer(rt_->buf_hdr_ref, plane_bytes, kVkBufferUsageStorageBufferBit,
                           BufferAccess::DeviceOnly, &rt_->hdr_descriptors_dirty) ||
        !rt_->ensureBuffer(rt_->buf_hdr_alt, alt_batch_bytes, kVkBufferUsageStorageBufferBit,
                           BufferAccess::DeviceOnly, &rt_->hdr_descriptors_dirty) ||
        !rt_->ensureBuffer(rt_->buf_hdr_shifts, shift_bytes, kVkBufferUsageStorageBufferBit,
                           BufferAccess::Readback, &rt_->hdr_descriptors_dirty) ||
        !rt_->ensureBuffer(rt_->buf_hdr_acc, plane_bytes, kVkBufferUsageStorageBufferBit,
                           BufferAccess::DeviceOnly, &rt_->hdr_descriptors_dirty) ||
        !rt_->ensureBuffer(rt_->buf_hdr_raw_in, raw_in_batch_bytes, kVkBufferUsageStorageBufferBit,
                           BufferAccess::Upload, &rt_->hdr_descriptors_dirty) ||
        !rt_->ensureBuffer(rt_->buf_hdr_raw_out, raw_frame_out_bytes, kVkBufferUsageStorageBufferBit,
                           BufferAccess::Readback, &rt_->hdr_descriptors_dirty) ||
        !rt_->ensureBuffer(rt_->buf_hdr_pyr_ref, pyr_bytes, kVkBufferUsageStorageBufferBit,
                           BufferAccess::DeviceOnly, &rt_->hdr_descriptors_dirty) ||
        !rt_->ensureBuffer(rt_->buf_hdr_pyr_alt, pyr_batch_bytes, kVkBufferUsageStorageBufferBit,
                           BufferAccess::DeviceOnly, &rt_->hdr_descriptors_dirty) ||
        !rt_->ensureBuffer(rt_->buf_hdr_basis, sizeof(HdrDctBasisUbo),
                           kVkBufferUsageUniformBufferBit, BufferAccess::Upload,
                           &rt_->hdr_descriptors_dirty)) {
        rt_->releaseHdrBuffers();
        return false;
    }
    rt_->updateHdrDescriptors();

    uint32_t ref_idx = 0U;
    if (cfg.ref_frame_index >= 0 && static_cast<size_t>(cfg.ref_frame_index) < burst.size()) {
        ref_idx = static_cast<uint32_t>(cfg.ref_frame_index);
    } else {
        ref_idx = selectSharpestReferenceFrame(burst, cfg.frame_ev_scales);
    }

    const RawImage& ref_raw = *burst[ref_idx];
    const std::array<uint8_t, 4> cfa_map = {
        cfaChannelAt(ref_raw.cfa, 0U, 0U),
        cfaChannelAt(ref_raw.cfa, 1U, 0U),
        cfaChannelAt(ref_raw.cfa, 0U, 1U),
        cfaChannelAt(ref_raw.cfa, 1U, 1U),
    };
    const float max_dn_f =
        static_cast<float>(std::clamp(static_cast<long>(std::lround(ref_raw.white_level)), 1L, 65535L));
    HdrDctBasisUbo basis{};
    {
        constexpr double kPi = 3.14159265358979323846;
        for (uint32_t i = 0; i < 16U; ++i) {
            basis.hann_win[i] = static_cast<float>(
                0.5 - 0.5 * std::cos(2.0 * kPi * (static_cast<double>(i) + 0.5) / 16.0));
            basis.frame_ev_scale[i] = 1.0f;
        }
        for (uint32_t c = 0; c < 4U; ++c) {
            const float bl = ref_raw.black_level[cfa_map[c]];
            const float sp = std::max(ref_raw.white_level - bl, 1.0f);
            basis.bl_arr[c] = bl;
            basis.span_arr[c] = sp;
            basis.inv_span[c] = 1.0f / sp;
        }
        basis.max_dn_pad[0] = max_dn_f;
        std::memcpy(rt_->buf_hdr_basis.mapped, &basis, sizeof(HdrDctBasisUbo));
        rt_->flushBuffer(rt_->buf_hdr_basis, sizeof(HdrDctBasisUbo));
    }

    const bool has_ev_scales = (cfg.frame_ev_scales.size() == nframes_all);
    const float ref_ev_scale =
        (has_ev_scales && std::isfinite(cfg.frame_ev_scales[ref_idx]) &&
         cfg.frame_ev_scales[ref_idx] > 0.0f)
            ? cfg.frame_ev_scales[ref_idx]
            : 1.0f;
    auto frameRelEvScale = [&](uint32_t burst_idx) -> float {
        if (!has_ev_scales || burst_idx == ref_idx) {
            return 1.0f;
        }
        const float sc = cfg.frame_ev_scales[burst_idx];
        if (!std::isfinite(sc) || sc <= 0.0f) {
            return 1.0f;
        }
        return std::clamp(sc / ref_ev_scale, 0.25f, 4.0f);
    };

    const size_t nframes = burst.size();
    const float wiener_c = std::max(cfg.wiener_c, 0.5f);
    const float v0 = profile.noise_model.variance(0.0f, cfg.analog_gain, cfg.sensor_temp_c);
    const float v1 = profile.noise_model.variance(1.0f, cfg.analog_gain, cfg.sensor_temp_c);
    const float read_noise_c = wiener_c * std::max(v0, 0.0f);
    const float shot_noise_c = wiener_c * std::max(v1 - v0, 0.0f);
    const float inv_n = 1.0f / static_cast<float>(nframes);

    const uint32_t search_rad = static_cast<uint32_t>(std::clamp(cfg.search_radius, 1, 8));

    HdrMergePush pc{};
    pc.width = qw;
    pc.height = qh;
    pc.grid_w = grid_w;
    pc.grid_h = grid_h;
    pc.stride = kStride;
    pc.read_noise_c = read_noise_c;
    pc.shot_noise_c = shot_noise_c;
    pc.inv_nframes = inv_n;
    pc.num_alts = 0U;
    pc.alt_stride = static_cast<uint32_t>(qn);
    pc.pyr_stride = static_cast<uint32_t>(pyr_floats);
    pc.alt_base = 0U;
    pc.search_rad = search_rad;
    pc.parity_x_base = 0U;
    pc.parity_x_step = 1U;
    pc.parity_y_base = 0U;
    pc.parity_y_step = 1U;
    pc.level_count = level_count;
    pc.shift_src_base = 0U;
    pc.shift_dst_base = 0U;
    pc.prev_grid_w = 0U;
    pc.prev_grid_h = 0U;
    pc.raw_row_u32 = raw_row_u32;
    pc.raw_frame_u32 = raw_frame_u32;

    const uint32_t pix_gx = (qw + 15U) / 16U;
    const uint32_t pix_gy = (qh + 15U) / 16U;

    std::array<uint32_t, 5> lvl_gw{};
    std::array<uint32_t, 5> lvl_gh{};
    lvl_gw[0] = grid_w;
    lvl_gh[0] = grid_h;
    for (uint32_t l = 1; l < level_count; ++l) {
        lvl_gw[l] = (lvl_gw[l - 1U] + 1U) / 2U;
        lvl_gh[l] = (lvl_gh[l - 1U] + 1U) / 2U;
    }

    const uint32_t max_tx = (qw > kTile) ? (qw - kTile) : 0U;
    const uint32_t max_ty = (qh > kTile) ? (qh - kTile) : 0U;
    const bool need_cls2_x =
        (grid_w >= 3U) && (std::min((grid_w - 1U) * kStride, max_tx) < (grid_w - 3U) * kStride + kTile);
    const bool need_cls2_y =
        (grid_h >= 3U) && (std::min((grid_h - 1U) * kStride, max_ty) < (grid_h - 3U) * kStride + kTile);

    auto parityBase = [&](uint32_t cls, uint32_t grid) -> uint32_t {
        return (cls == 2U) ? (grid - 1U) : cls;
    };
    auto parityStep = [&](uint32_t cls) -> uint32_t { return (cls == 2U) ? 1U : 2U; };
    auto parityCount = [&](uint32_t cls, uint32_t grid, bool need_cls2) -> uint32_t {
        if (cls == 2U) {
            return need_cls2 ? 1U : 0U;
        }
        return (grid > cls) ? ((grid - cls + 1U) / 2U) : 0U;
    };

    const VkPipelineHandle unpack_pipe =
        packed_mode ? rt_->pipe_hdr_merge_unpack_packed : rt_->pipe_hdr_merge[3];
    auto recordUnpack = [&](VkCommandBufferHandle cb, uint32_t alts, uint32_t ch_or_luma,
                            bool emit_barrier = true) {
        HdrMergePush p = pc;
        p.mode = 3U;
        p.level = ch_or_luma;
        p.num_alts = alts;
        rt_->cmd_bind_pipeline(cb, kVkPipelineBindPointCompute, unpack_pipe);
        rt_->cmd_push_constants(cb, rt_->pl_hdr_merge, kVkShaderStageComputeBit, 0U,
                                sizeof(HdrMergePush), &p);
        rt_->cmd_dispatch(cb, pix_gx, pix_gy, 1U + alts);
        if (emit_barrier) {
            rt_->recordComputeBarrier(cb);
        }
    };

    auto recordRepack = [&](VkCommandBufferHandle cb, uint32_t ch) {
        HdrMergePush p = pc;
        p.mode = 4U;
        p.level = ch;
        rt_->cmd_bind_pipeline(cb, kVkPipelineBindPointCompute, rt_->pipe_hdr_merge[4]);
        rt_->cmd_push_constants(cb, rt_->pl_hdr_merge, kVkShaderStageComputeBit, 0U,
                                sizeof(HdrMergePush), &p);
        rt_->cmd_dispatch(cb, pix_gx, pix_gy, 1U);
        rt_->recordComputeBarrier(cb);
    };

    auto recordAlign = [&](VkCommandBufferHandle cb, uint32_t alts) {
        HdrMergePush p = pc;
        p.num_alts = alts;
        p.alt_base = 0U;

        if (level_count > 1U) {
            rt_->cmd_bind_pipeline(cb, kVkPipelineBindPointCompute, rt_->pipe_hdr_merge[5]);
        }
        for (uint32_t lv = 1; lv < level_count; ++lv) {
            const uint32_t lgx = (lvl_w[lv] + 15U) / 16U;
            const uint32_t lgy = (lvl_h[lv] + 15U) / 16U;
            p.mode = 5U;
            p.level = lv;
            rt_->cmd_push_constants(cb, rt_->pl_hdr_merge, kVkShaderStageComputeBit, 0U,
                                    sizeof(HdrMergePush), &p);
            rt_->cmd_dispatch(cb, lgx, lgy, 1U + alts);
            rt_->recordComputeBarrier(cb);
        }

        const uint32_t slot_stride = static_cast<uint32_t>(shift_slot_elems);
        p.is_ref_frame = 0U;
        for (int32_t lv = static_cast<int32_t>(level_count) - 1; lv >= 0; --lv) {
            const uint32_t ulv = static_cast<uint32_t>(lv);
            const uint32_t pipe_idx = (ulv == 0U) ? 7U : 0U;
            p.mode = pipe_idx;
            p.level = ulv;
            p.grid_w = lvl_gw[ulv];
            p.grid_h = lvl_gh[ulv];
            p.shift_dst_base = (ulv & 1U) ? slot_stride : 0U;
            if (ulv + 1U < level_count) {
                p.shift_src_base = ((ulv + 1U) & 1U) ? slot_stride : 0U;
                p.prev_grid_w = lvl_gw[ulv + 1U];
                p.prev_grid_h = lvl_gh[ulv + 1U];
            } else {
                p.shift_src_base = 0U;
                p.prev_grid_w = 0U;
                p.prev_grid_h = 0U;
            }
            rt_->cmd_bind_pipeline(cb, kVkPipelineBindPointCompute, rt_->pipe_hdr_merge[pipe_idx]);
            for (uint32_t a = 0; a < alts; ++a) {
                p.alt_base = a;
                rt_->cmd_push_constants(cb, rt_->pl_hdr_merge, kVkShaderStageComputeBit, 0U,
                                        sizeof(HdrMergePush), &p);
                rt_->cmd_dispatch(cb, p.grid_w, p.grid_h, 1U);
            }
            rt_->recordComputeBarrier(cb);
        }
    };

    auto recordMergeChunk = [&](VkCommandBufferHandle cb, uint32_t alts, bool include_ref,
                                bool do_spatial) {
        HdrMergePush p = pc;
        p.num_alts = alts;
        p.alt_base = 0U;
        p.is_ref_frame = (include_ref ? 1U : 0U) | (do_spatial ? 4U : 0U);
        p.shift_src_base = 0U;
        p.shift_dst_base = 0U;
        p.mode = 1U;
        rt_->cmd_bind_pipeline(cb, kVkPipelineBindPointCompute, rt_->pipe_hdr_merge[1]);
        for (uint32_t cls_y = 0; cls_y < 3U; ++cls_y) {
            const uint32_t cnt_y = parityCount(cls_y, grid_h, need_cls2_y);
            if (cnt_y == 0U) {
                continue;
            }
            for (uint32_t cls_x = 0; cls_x < 3U; ++cls_x) {
                const uint32_t cnt_x = parityCount(cls_x, grid_w, need_cls2_x);
                if (cnt_x == 0U) {
                    continue;
                }
                p.pass_parity = cls_y * 3U + cls_x;
                p.parity_x_base = parityBase(cls_x, grid_w);
                p.parity_x_step = parityStep(cls_x);
                p.parity_y_base = parityBase(cls_y, grid_h);
                p.parity_y_step = parityStep(cls_y);
                rt_->cmd_push_constants(cb, rt_->pl_hdr_merge, kVkShaderStageComputeBit, 0U,
                                        sizeof(HdrMergePush), &p);
                rt_->cmd_dispatch(cb, cnt_x, cnt_y, 1U);
                rt_->recordComputeBarrier(cb);
            }
        }
    };

    std::vector<uint32_t> alt_order;
    alt_order.reserve(num_alts_total);
    for (size_t i = 0; i < nframes_all; ++i) {
        if (i != ref_idx) {
            alt_order.push_back(static_cast<uint32_t>(i));
        }
    }

    auto uploadChunkEvScales = [&](uint32_t base, uint32_t alts) {
        basis.frame_ev_scale[0] = 1.0f;
        for (uint32_t a = 0; a < alts && (a + 1U) < 16U; ++a) {
            basis.frame_ev_scale[a + 1U] = frameRelEvScale(alt_order[base + a]);
        }
        for (uint32_t i = alts + 1U; i < 16U; ++i) {
            basis.frame_ev_scale[i] = 1.0f;
        }
        std::memcpy(rt_->buf_hdr_basis.mapped, &basis, sizeof(HdrDctBasisUbo));
        rt_->flushBuffer(rt_->buf_hdr_basis, sizeof(HdrDctBasisUbo));
    };

    auto copyRawFrameIn = [&](uint8_t* dst, const RawImage& img) {
        if (!packed_mode) {
            rt_->parallelMemcpy(dst, img.pixels.data(), static_cast<size_t>(raw_frame_in_bytes));
            return;
        }
        RawImage::ScopedCpuReadSync cpu_sync(&img);
        const uint32_t src_stride =
            img.packed_stride_bytes > 0U ? img.packed_stride_bytes : (w / 4U) * 5U;
        const uint8_t* src_base = img.packedData();
        const size_t body_bytes = static_cast<size_t>(gpu_row_bytes) * h;
        if (src_stride == gpu_row_bytes) {
            rt_->parallelMemcpy(dst, src_base, body_bytes);
        } else {
            for (uint32_t r = 0U; r < h; ++r) {
                uint8_t* drow = dst + static_cast<size_t>(r) * gpu_row_bytes;
                std::memcpy(drow, src_base + static_cast<size_t>(r) * src_stride, src_stride);
                if (gpu_row_bytes > src_stride) {
                    std::memset(drow + src_stride, 0, gpu_row_bytes - src_stride);
                }
            }
        }
        std::memset(dst + body_bytes, 0, sizeof(uint32_t));
    };

    std::vector<float> all_shifts(static_cast<size_t>(ntiles) * 2U * num_alts_total, 0.0f);
    copyRawFrameIn(static_cast<uint8_t*>(rt_->buf_hdr_raw_in.mapped), ref_raw);

    const bool single_chunk = (num_alts_total <= chunk_alts);
    if (single_chunk) {
        if (checkAborted()) {
            return false;
        }
        uploadChunkEvScales(0U, num_alts_total);
        for (uint32_t a = 0; a < num_alts_total; ++a) {
            copyRawFrameIn(static_cast<uint8_t*>(rt_->buf_hdr_raw_in.mapped) +
                               static_cast<size_t>(a + 1U) * raw_frame_in_bytes,
                           *burst[alt_order[a]]);
        }
        rt_->flushBuffer(rt_->buf_hdr_raw_in, raw_frame_in_bytes * (1ULL + num_alts_total));

        if (!rt_->submitAndWait([&](VkCommandBufferHandle cb) {
                rt_->cmd_bind_ds(cb, kVkPipelineBindPointCompute, rt_->pl_hdr_merge, 0U, 1U,
                                 &rt_->ds_hdr_merge, 0U, nullptr);
                recordUnpack(cb, num_alts_total, 4U);
                recordAlign(cb, num_alts_total);
                rt_->recordHostReadBarrier(cb);
            })) {
            return false;
        }
        if (checkAborted()) {
            return false;
        }
        if (!rt_->submitAndWait([&](VkCommandBufferHandle cb) {
                rt_->cmd_bind_ds(cb, kVkPipelineBindPointCompute, rt_->pl_hdr_merge, 0U, 1U,
                                 &rt_->ds_hdr_merge, 0U, nullptr);
                for (uint32_t ch = 0; ch < 4U; ++ch) {
                    recordUnpack(cb, num_alts_total, ch, false);
                    HdrMergePush p = pc;
                    p.mode = 2U;
                    p.num_alts = num_alts_total;
                    rt_->cmd_bind_pipeline(cb, kVkPipelineBindPointCompute, rt_->pipe_hdr_merge[2]);
                    rt_->cmd_push_constants(cb, rt_->pl_hdr_merge, kVkShaderStageComputeBit, 0U,
                                            sizeof(HdrMergePush), &p);
                    rt_->cmd_dispatch(cb, pix_gx, pix_gy, 1U);
                    rt_->recordComputeBarrier(cb);
                    recordMergeChunk(cb, num_alts_total, true, cfg.enable_spatial_wiener);
                    recordRepack(cb, ch);
                }
                rt_->recordHostReadBarrier(cb);
            })) {
            return false;
        }
        rt_->invalidateBuffer(rt_->buf_hdr_shifts);
        std::memcpy(all_shifts.data(), rt_->buf_hdr_shifts.mapped,
                    static_cast<size_t>(ntiles) * 2U * num_alts_total * sizeof(float));
    } else {
        rt_->flushBuffer(rt_->buf_hdr_raw_in, raw_frame_in_bytes);
        for (uint32_t base = 0; base < num_alts_total; base += chunk_alts) {
            if (checkAborted()) {
                return false;
            }
            const uint32_t alts = std::min(chunk_alts, num_alts_total - base);
            uploadChunkEvScales(base, alts);
            for (uint32_t a = 0; a < alts; ++a) {
                copyRawFrameIn(static_cast<uint8_t*>(rt_->buf_hdr_raw_in.mapped) +
                                   static_cast<size_t>(a + 1U) * raw_frame_in_bytes,
                               *burst[alt_order[base + a]]);
            }
            rt_->flushBuffer(rt_->buf_hdr_raw_in, raw_frame_in_bytes * (1ULL + alts));
            if (!rt_->submitAndWait([&](VkCommandBufferHandle cb) {
                    rt_->cmd_bind_ds(cb, kVkPipelineBindPointCompute, rt_->pl_hdr_merge, 0U, 1U,
                                     &rt_->ds_hdr_merge, 0U, nullptr);
                    recordUnpack(cb, alts, 4U);
                    recordAlign(cb, alts);
                    rt_->recordHostReadBarrier(cb);
                })) {
                return false;
            }
            rt_->invalidateBuffer(rt_->buf_hdr_shifts);
            std::memcpy(all_shifts.data() + static_cast<size_t>(base) * ntiles * 2U,
                        rt_->buf_hdr_shifts.mapped,
                        static_cast<size_t>(ntiles) * 2U * alts * sizeof(float));
        }

        for (uint32_t ch = 0; ch < 4U; ++ch) {
            bool first_chunk = true;
            for (uint32_t base = 0; base < num_alts_total; base += chunk_alts) {
                if (checkAborted()) {
                    return false;
                }
                const uint32_t alts = std::min(chunk_alts, num_alts_total - base);
                uploadChunkEvScales(base, alts);
                for (uint32_t a = 0; a < alts; ++a) {
                    copyRawFrameIn(static_cast<uint8_t*>(rt_->buf_hdr_raw_in.mapped) +
                                       static_cast<size_t>(a + 1U) * raw_frame_in_bytes,
                                   *burst[alt_order[base + a]]);
                }
                rt_->flushBuffer(rt_->buf_hdr_raw_in, raw_frame_in_bytes * (1ULL + alts));
                std::memcpy(rt_->buf_hdr_shifts.mapped,
                            all_shifts.data() + static_cast<size_t>(base) * ntiles * 2U,
                            static_cast<size_t>(ntiles) * 2U * alts * sizeof(float));
                rt_->flushBuffer(rt_->buf_hdr_shifts,
                                 static_cast<uint64_t>(ntiles) * 2ULL * alts * sizeof(float));
                const bool last_chunk = (base + alts >= num_alts_total);
                const bool clear_first = first_chunk;
                if (!rt_->submitAndWait([&](VkCommandBufferHandle cb) {
                        rt_->cmd_bind_ds(cb, kVkPipelineBindPointCompute, rt_->pl_hdr_merge, 0U, 1U,
                                         &rt_->ds_hdr_merge, 0U, nullptr);
                        recordUnpack(cb, alts, ch, !clear_first);
                        if (clear_first) {
                            HdrMergePush p = pc;
                            p.mode = 2U;
                            p.num_alts = alts;
                            rt_->cmd_bind_pipeline(cb, kVkPipelineBindPointCompute,
                                                   rt_->pipe_hdr_merge[2]);
                            rt_->cmd_push_constants(cb, rt_->pl_hdr_merge, kVkShaderStageComputeBit,
                                                    0U, sizeof(HdrMergePush), &p);
                            rt_->cmd_dispatch(cb, pix_gx, pix_gy, 1U);
                            rt_->recordComputeBarrier(cb);
                        }
                        recordMergeChunk(cb, alts, clear_first, false);
                        if (last_chunk) {
                            if (cfg.enable_spatial_wiener) {
                                HdrMergePush p = pc;
                                p.mode = 6U;
                                rt_->cmd_bind_pipeline(cb, kVkPipelineBindPointCompute,
                                                       rt_->pipe_hdr_merge[6]);
                                rt_->cmd_push_constants(cb, rt_->pl_hdr_merge,
                                                        kVkShaderStageComputeBit, 0U,
                                                        sizeof(HdrMergePush), &p);
                                rt_->cmd_dispatch(cb, pix_gx, pix_gy, 1U);
                                rt_->recordComputeBarrier(cb);
                                recordMergeChunk(cb, 0U, true, true);
                            }
                            recordRepack(cb, ch);
                            if (ch == 3U) {
                                rt_->recordHostReadBarrier(cb);
                            }
                        }
                    })) {
                    return false;
                }
                first_chunk = false;
            }
        }
    }

    std::vector<TileMotionField> fields(nframes_all);
    double shift_sum = 0.0;
    uint64_t shift_cnt = 0;
    for (size_t i = 0; i < nframes_all; ++i) {
        fields[i].grid_w = grid_w;
        fields[i].grid_h = grid_h;
        fields[i].tile_size = kTile;
        fields[i].stride = kStride;
        fields[i].shifts.assign(static_cast<size_t>(ntiles), {});
    }
    for (uint32_t a = 0; a < num_alts_total; ++a) {
        const float* src = all_shifts.data() + static_cast<size_t>(a) * ntiles * 2U;
        auto& dst = fields[alt_order[a]].shifts;
        for (size_t tidx = 0; tidx < static_cast<size_t>(ntiles); ++tidx) {
            const float dx = src[tidx * 2U + 0U];
            const float dy = src[tidx * 2U + 1U];
            dst[tidx] = {dx, dy, 0.0f};
            shift_sum += static_cast<double>(std::hypot(dx, dy) * 2.0f);
            shift_cnt++;
        }
    }

    if (readback_raw) {
        RawImage merged = *burst[ref_idx];
        merged.packed_raw10.clear();
        merged.packed_stride_bytes = 0U;
        merged.packed_is_mtk_raw10 = false;
        merged.releaseBorrowed();
        merged.pixels.resize(static_cast<size_t>(w) * h);
        rt_->invalidateBuffer(rt_->buf_hdr_raw_out);
        rt_->parallelMemcpy(merged.pixels.data(), rt_->buf_hdr_raw_out.mapped,
                            static_cast<size_t>(raw_frame_out_bytes));
        out_result->merged_raw = std::move(merged);
    } else {
        out_result->merged_raw = {};
    }

    float snr_gain_db = 0.0f;
    float ghost_frac = 0.0f;
    estimateHdrMergeMetricsSampled(burst, fields, ref_idx, qw, qh, grid_w, grid_h, kStride,
                                   read_noise_c, shot_noise_c, &snr_gain_db, &ghost_frac);

    out_result->reference_index = ref_idx;
    out_result->motion_fields = std::move(fields);
    out_result->mean_abs_shift_px =
        shift_cnt > 0 ? static_cast<float>(shift_sum / static_cast<double>(shift_cnt)) : 0.0f;
    out_result->ghost_rejection_fraction = ghost_frac;
    out_result->estimated_snr_gain_db = snr_gain_db;

    const uint64_t now_ns = static_cast<uint64_t>(
        std::chrono::duration_cast<std::chrono::nanoseconds>(
            std::chrono::steady_clock::now().time_since_epoch())
            .count());
    hdr_last_used_ns_.store(now_ns, std::memory_order_release);
    hdr_buffers_warm_.store(true, std::memory_order_release);

    auto t1 = std::chrono::steady_clock::now();
    if (out_merge_ms) {
        *out_merge_ms = std::chrono::duration<double, std::milli>(t1 - t0).count();
    }
    return true;
}

Status VulkanIspPipeline::mergeHdrPlusBurstRaw(const std::vector<RawImage>& burst,
                                               const SensorProfile& profile,
                                               const BurstAlignConfig& burst_cfg,
                                               BurstMergeResult* out_merge, bool* out_used_gpu,
                                               const std::atomic<bool>* abort_flag) {
    std::vector<const RawImage*> ptrs;
    ptrs.reserve(burst.size());
    for (const auto& img : burst) {
        ptrs.push_back(&img);
    }
    return mergeHdrPlusBurstRaw(ptrs, profile, burst_cfg, out_merge, out_used_gpu, abort_flag);
}

Status VulkanIspPipeline::mergeHdrPlusBurstRaw(const std::vector<const RawImage*>& burst,
                                               const SensorProfile& profile,
                                               const BurstAlignConfig& burst_cfg,
                                               BurstMergeResult* out_merge, bool* out_used_gpu,
                                               const std::atomic<bool>* abort_flag) {
    if (!out_merge) {
        return Status::Error(ErrorCode::InvalidArgument, "out_merge is null");
    }
    if (out_used_gpu) {
        *out_used_gpu = false;
    }
    if (abort_flag && abort_flag->load(std::memory_order_acquire)) {
        return Status::Error(ErrorCode::InvalidState, "capture request aborted by flush");
    }
    if (!initialized_.load(std::memory_order_acquire)) {
        Status ist = initialize();
        if (!ist.ok()) {
            return ist;
        }
    }
    double hdr_merge_ms = 0.0;
    bool aborted = false;
    if (mergeHdrPlusBurstGpu(burst, profile, burst_cfg, out_merge, &hdr_merge_ms, abort_flag,
                             &aborted)) {
        if (out_used_gpu) {
            *out_used_gpu = true;
        }
        {
            std::lock_guard<std::mutex> tlock(timings_mu_);
            last_timings_.hdr_merge_ms = hdr_merge_ms;
            last_timings_.used_gpu_device = true;
        }
        return Status::Ok();
    }
    if (aborted || (abort_flag && abort_flag->load(std::memory_order_acquire))) {
        return Status::Error(ErrorCode::InvalidState, "capture request aborted by flush");
    }
    auto tm0 = std::chrono::steady_clock::now();
    std::vector<RawImage> unpacked_storage;
    unpacked_storage.reserve(burst.size());
    std::vector<const RawImage*> cpu_burst;
    cpu_burst.reserve(burst.size());
    for (const RawImage* rp : burst) {
        if (rp && !rp->hasUnpackedRaw16() && rp->hasPackedMtkRaw10()) {
            unpacked_storage.emplace_back();
            RawImage& dst = unpacked_storage.back();
            dst.width = rp->width;
            dst.height = rp->height;
            dst.sensor_full_width = rp->sensor_full_width;
            dst.sensor_full_height = rp->sensor_full_height;
            dst.sensor_crop_x = rp->sensor_crop_x;
            dst.sensor_crop_y = rp->sensor_crop_y;
            dst.bit_depth = rp->bit_depth;
            dst.cfa = rp->cfa;
            dst.is_quad_bayer = rp->is_quad_bayer;
            dst.black_level = rp->black_level;
            dst.white_level = rp->white_level;
            const uint32_t stride =
                rp->packed_stride_bytes > 0U ? rp->packed_stride_bytes : (rp->width / 4U) * 5U;
            RawImage::ScopedCpuReadSync cpu_sync(rp);
            Status ust = unpackMtkRaw10(rp->packedData(), rp->packedSize(), rp->width, rp->height,
                                        stride, &dst.pixels);
            if (!ust.ok()) {
                return ust;
            }
            cpu_burst.push_back(&dst);
        } else {
            cpu_burst.push_back(rp);
        }
    }
    Status mst = mergeHdrPlusBurst(cpu_burst, profile, burst_cfg, out_merge);
    auto tm1 = std::chrono::steady_clock::now();
    hdr_merge_ms = std::chrono::duration<double, std::milli>(tm1 - tm0).count();
    {
        std::lock_guard<std::mutex> tlock(timings_mu_);
        last_timings_.hdr_merge_ms = hdr_merge_ms;
    }
    return mst;
}

Status VulkanIspPipeline::processHdrPlusBurst(const std::vector<RawImage>& burst,
                                              const SensorProfile& profile,
                                              const BurstAlignConfig& burst_cfg,
                                              const LinearIspConfig& isp_cfg,
                                              RgbImageF32* out_linear, RgbImageU8* out_srgb,
                                              BurstMergeResult* out_merge,
                                              const std::atomic<bool>* abort_flag) {
    std::vector<const RawImage*> ptrs;
    ptrs.reserve(burst.size());
    for (const auto& img : burst) {
        ptrs.push_back(&img);
    }
    return processHdrPlusBurst(ptrs, profile, burst_cfg, isp_cfg, out_linear, out_srgb, out_merge,
                               abort_flag);
}

Status VulkanIspPipeline::processHdrPlusBurst(const std::vector<const RawImage*>& burst,
                                              const SensorProfile& profile,
                                              const BurstAlignConfig& burst_cfg,
                                              const LinearIspConfig& isp_cfg,
                                              RgbImageF32* out_linear, RgbImageU8* out_srgb,
                                              BurstMergeResult* out_merge,
                                              const std::atomic<bool>* abort_flag) {
    if (abort_flag && abort_flag->load(std::memory_order_acquire)) {
        return Status::Error(ErrorCode::InvalidState, "capture request aborted by flush");
    }
    if (!initialized_.load(std::memory_order_acquire)) {
        Status ist = initialize();
        if (!ist.ok()) {
            return ist;
        }
    }
    auto t0 = std::chrono::steady_clock::now();
    BurstMergeResult merged;
    double hdr_merge_ms = 0.0;
    const bool want_merge_raw = (out_merge != nullptr);
    const bool can_skip_readback =
        !want_merge_raw && (burst.size() > 1U) && burst[0] && ((burst[0]->width & 31U) == 0U);
    auto buildPostCfg = [&](const BurstMergeResult& m) -> LinearIspConfig {
        LinearIspConfig post_cfg = isp_cfg;
        if (burst.size() > 1U && m.estimated_snr_gain_db > 0.5f) {
            const float orig_safe_gain = std::max(finiteOr(isp_cfg.analog_gain, 1.0f), 1.0f);
            const float orig_hi_iso = smoothstepf(0.85f, 4.0f, std::log2(orig_safe_gain));
            const float orig_cnr = finiteOr(isp_cfg.chroma_nr_strength, 0.45f);
            if (isp_cfg.enable_chroma_nr && orig_cnr > 0.0f) {
                post_cfg.chroma_nr_strength =
                    std::clamp(orig_cnr + (0.88f - orig_cnr) * orig_hi_iso, 0.0f, 0.92f);
            }
            const float snr_lin = std::pow(10.0f, m.estimated_snr_gain_db / 20.0f);
            post_cfg.analog_gain = std::max(1.0f, orig_safe_gain / (snr_lin * 1.8f));
        }
        return post_cfg;
    };

    bool gpu_merged = false;
    bool gpu_isp_done = false;
    bool aborted = false;
    VulkanPassTimings isp_timings{};
    if (!cfg_.force_cpu_fallback && rt_) {
        std::lock_guard<std::mutex> glock(rt_->gpu_mu);
        gpu_merged = mergeHdrPlusBurstGpuLocked(burst, profile, burst_cfg, &merged, &hdr_merge_ms,
                                                !can_skip_readback, abort_flag, &aborted);
        if (gpu_merged && !aborted) {
            const LinearIspConfig post_cfg = buildPostCfg(merged);
            const bool use_gpu_hdr_out = (burst.size() > 1U) && (rt_->buf_hdr_raw_out.buffer != 0);
            const RawImage& isp_in =
                merged.merged_raw.valid() ? merged.merged_raw : *burst[merged.reference_index];
            gpu_isp_done = processGpuLocked(isp_in, profile, post_cfg, out_linear, out_srgb,
                                            &isp_timings, use_gpu_hdr_out, abort_flag, &aborted);
            if (!gpu_isp_done && !aborted && !merged.merged_raw.valid() && burst.size() > 1U &&
                rt_->buf_hdr_raw_out.mapped) {
                const RawImage& ref = *burst[merged.reference_index];
                RawImage fallback_raw = ref;
                fallback_raw.packed_raw10.clear();
                fallback_raw.packed_stride_bytes = 0U;
                fallback_raw.packed_is_mtk_raw10 = false;
                fallback_raw.releaseBorrowed();
                const size_t raw_bytes =
                    static_cast<size_t>(ref.width) * ref.height * sizeof(uint16_t);
                fallback_raw.pixels.resize(static_cast<size_t>(ref.width) * ref.height);
                rt_->invalidateBuffer(rt_->buf_hdr_raw_out);
                rt_->parallelMemcpy(fallback_raw.pixels.data(), rt_->buf_hdr_raw_out.mapped,
                                    raw_bytes);
                merged.merged_raw = std::move(fallback_raw);
            }
        }
    }
    if (aborted || (abort_flag && abort_flag->load(std::memory_order_acquire))) {
        return Status::Error(ErrorCode::InvalidState, "capture request aborted by flush");
    }

    Status st = Status::Ok();
    if (gpu_isp_done) {
        auto t1 = std::chrono::steady_clock::now();
        isp_timings.hdr_merge_ms = hdr_merge_ms;
        isp_timings.total_ms = std::chrono::duration<double, std::milli>(t1 - t0).count();
        {
            std::lock_guard<std::mutex> tlock(timings_mu_);
            last_timings_ = isp_timings;
        }
    } else {
        if (!gpu_merged) {
            auto tm0 = std::chrono::steady_clock::now();
            std::vector<RawImage> unpacked_storage;
            unpacked_storage.reserve(burst.size());
            std::vector<const RawImage*> cpu_burst;
            cpu_burst.reserve(burst.size());
            for (const RawImage* rp : burst) {
                if (rp && !rp->hasUnpackedRaw16() && rp->hasPackedMtkRaw10()) {
                    unpacked_storage.emplace_back();
                    RawImage& dst = unpacked_storage.back();
                    dst.width = rp->width;
                    dst.height = rp->height;
                    dst.sensor_full_width = rp->sensor_full_width;
                    dst.sensor_full_height = rp->sensor_full_height;
                    dst.sensor_crop_x = rp->sensor_crop_x;
                    dst.sensor_crop_y = rp->sensor_crop_y;
                    dst.bit_depth = rp->bit_depth;
                    dst.cfa = rp->cfa;
                    dst.is_quad_bayer = rp->is_quad_bayer;
                    dst.black_level = rp->black_level;
                    dst.white_level = rp->white_level;
                    const uint32_t stride = rp->packed_stride_bytes > 0U
                                                ? rp->packed_stride_bytes
                                                : (rp->width / 4U) * 5U;
                    RawImage::ScopedCpuReadSync cpu_sync(rp);
                    Status ust = unpackMtkRaw10(rp->packedData(), rp->packedSize(), rp->width,
                                                rp->height, stride, &dst.pixels);
                    if (!ust.ok()) {
                        return ust;
                    }
                    cpu_burst.push_back(&dst);
                } else {
                    cpu_burst.push_back(rp);
                }
            }
            Status mst = mergeHdrPlusBurst(cpu_burst, profile, burst_cfg, &merged);
            auto tm1 = std::chrono::steady_clock::now();
            hdr_merge_ms = std::chrono::duration<double, std::milli>(tm1 - tm0).count();
            if (!mst.ok()) {
                return mst;
            }
        } else if (!merged.merged_raw.hasUnpackedRaw16() &&
                   merged.merged_raw.hasPackedMtkRaw10()) {
            Status ust = ensureUnpackedRaw16(&merged.merged_raw);
            if (!ust.ok()) {
                return ust;
            }
        }
        const LinearIspConfig post_cfg = buildPostCfg(merged);
        st = cpu_fallback_.process(merged.merged_raw, profile, post_cfg, out_linear, out_srgb);
        auto t1 = std::chrono::steady_clock::now();
        VulkanPassTimings cpu_timings{};
        cpu_timings.hdr_merge_ms = hdr_merge_ms;
        cpu_timings.total_ms = std::chrono::duration<double, std::milli>(t1 - t0).count();
        cpu_timings.used_gpu_device = false;
        cpu_timings.verified_shaders = loaded_shader_count_.load(std::memory_order_acquire);
        {
            std::lock_guard<std::mutex> tlock(timings_mu_);
            last_timings_ = cpu_timings;
        }
    }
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
    if (!initialized_.load(std::memory_order_acquire)) {
        Status ist = initialize();
        if (!ist.ok()) {
            return ist;
        }
    }
    auto t0 = std::chrono::steady_clock::now();
    Status st = developWronskiMfsrBurst(burst, profile, isp_cfg, mfsr_cfg, out_linear, out_srgb,
                                        out_mfsr);
    auto t1 = std::chrono::steady_clock::now();
    VulkanPassTimings mfsr_timings{};
    mfsr_timings.total_ms = std::chrono::duration<double, std::milli>(t1 - t0).count();
    mfsr_timings.used_gpu_device = false;
    mfsr_timings.verified_shaders = loaded_shader_count_.load(std::memory_order_acquire);
    {
        std::lock_guard<std::mutex> tlock(timings_mu_);
        last_timings_ = mfsr_timings;
    }
    return st;
}

bool VulkanIspPipeline::applyPortraitBokehGpu(RgbImageU8* srgb, const std::vector<float>& mask_256,
                                              float strength, const PortraitBokehConfig& eff,
                                              const std::atomic<bool>* abort_flag,
                                              bool* out_aborted) {
    if (out_aborted) {
        *out_aborted = false;
    }
    auto checkAborted = [&]() -> bool {
        if (abort_flag && abort_flag->load(std::memory_order_acquire)) {
            if (out_aborted) {
                *out_aborted = true;
            }
            return true;
        }
        return false;
    };
    if (checkAborted() || cfg_.force_cpu_fallback || !rt_) {
        return false;
    }
    std::lock_guard<std::mutex> lock(rt_->gpu_mu);
    if (!rt_->bokeh_ready) {
        return false;
    }
    constexpr uint32_t kMaskDim = 256U;
    constexpr size_t kMaskPixels = static_cast<size_t>(kMaskDim) * kMaskDim;
    const uint32_t w = srgb->width;
    const uint32_t h = srgb->height;
    const uint64_t ssbo_limit = static_cast<uint64_t>(rt_->max_storage_buffer_range);
    const uint64_t img_bytes = static_cast<uint64_t>(w) * h * 4ULL;
    if (img_bytes == 0ULL || img_bytes > ssbo_limit) {
        return false;
    }

    const float edge_lo = std::clamp(eff.edge_lo, 0.0f, 0.95f);
    const float edge_hi = std::clamp(eff.edge_hi, edge_lo + 0.02f, 1.0f);
    const uint32_t min_dim = std::min(w, h);
    const uint32_t ds = (min_dim >= 960U) ? 4U : ((min_dim >= 192U) ? 2U : 1U);
    const uint32_t bw = std::max(4U, (w + ds - 1U) / ds);
    const uint32_t bh = std::max(4U, (h + ds - 1U) / ds);
    const float blur_frac = std::clamp(eff.blur_radius_fraction, 0.002f, 0.06f);
    const float target_sigma = strength * 0.5f * blur_frac * static_cast<float>(min_dim);
    const uint32_t radius = static_cast<uint32_t>(
        std::clamp(static_cast<int>(std::lround(target_sigma / static_cast<float>(ds))), 1, 24));

    std::vector<float> clean_mask(kMaskPixels);
    for (size_t i = 0; i < kMaskPixels; ++i) {
        clean_mask[i] =
            std::isfinite(mask_256[i]) ? std::clamp(mask_256[i], 0.0f, 1.0f) : 0.0f;
    }
    std::vector<float> tmp_mask(kMaskPixels);
    std::vector<float> dilated_tmp(kMaskPixels);
    std::vector<float> mask_fd(kMaskPixels * 2U);
    for (uint32_t y = 0; y < kMaskDim; ++y) {
        const size_t row = static_cast<size_t>(y) * kMaskDim;
        for (uint32_t x = 0; x < kMaskDim; ++x) {
            const uint32_t xm = (x > 0U) ? (x - 1U) : 0U;
            const uint32_t xp = std::min(x + 1U, kMaskDim - 1U);
            tmp_mask[row + x] =
                0.25f * clean_mask[row + xm] + 0.50f * clean_mask[row + x] +
                0.25f * clean_mask[row + xp];
            dilated_tmp[row + x] =
                std::max({clean_mask[row + xm], clean_mask[row + x], clean_mask[row + xp]});
        }
    }
    for (uint32_t y = 0; y < kMaskDim; ++y) {
        const uint32_t ym = (y > 0U) ? (y - 1U) : 0U;
        const uint32_t yp = std::min(y + 1U, kMaskDim - 1U);
        const size_t r0 = static_cast<size_t>(ym) * kMaskDim;
        const size_t r1 = static_cast<size_t>(y) * kMaskDim;
        const size_t r2 = static_cast<size_t>(yp) * kMaskDim;
        for (uint32_t x = 0; x < kMaskDim; ++x) {
            mask_fd[(r1 + x) * 2U + 0U] =
                0.25f * tmp_mask[r0 + x] + 0.50f * tmp_mask[r1 + x] + 0.25f * tmp_mask[r2 + x];
            mask_fd[(r1 + x) * 2U + 1U] =
                std::max({dilated_tmp[r0 + x], dilated_tmp[r1 + x], dilated_tmp[r2 + x]});
        }
    }

    auto hasValidBgCell = [&](bool use_dil) -> bool {
        const float inv_w = 1.0f / static_cast<float>(w);
        const float inv_h = 1.0f / static_cast<float>(h);
        for (uint32_t by = 0U; by < bh; ++by) {
            const uint32_t sy0 = std::min(by * ds, h - 1U);
            const uint32_t sy1 = std::min(sy0 + ds, h);
            const float fy = std::clamp(
                (0.5f * static_cast<float>(sy0 + sy1) * inv_h) * 256.0f - 0.5f, 0.0f, 255.0f);
            const uint32_t y0 = static_cast<uint32_t>(fy);
            const uint32_t y1 = std::min(y0 + 1U, 255U);
            const float ty = fy - static_cast<float>(y0);
            for (uint32_t bx = 0U; bx < bw; ++bx) {
                const uint32_t sx0 = std::min(bx * ds, w - 1U);
                const uint32_t sx1 = std::min(sx0 + ds, w);
                const float fx = std::clamp(
                    (0.5f * static_cast<float>(sx0 + sx1) * inv_w) * 256.0f - 0.5f, 0.0f, 255.0f);
                const uint32_t x0 = static_cast<uint32_t>(fx);
                const uint32_t x1 = std::min(x0 + 1U, 255U);
                const float tx = fx - static_cast<float>(x0);
                const size_t i00 = (static_cast<size_t>(y0) * kMaskDim + x0) * 2U;
                const size_t i10 = (static_cast<size_t>(y0) * kMaskDim + x1) * 2U;
                const size_t i01 = (static_cast<size_t>(y1) * kMaskDim + x0) * 2U;
                const size_t i11 = (static_cast<size_t>(y1) * kMaskDim + x1) * 2U;
                const float mf =
                    (mask_fd[i00] * (1.0f - tx) + mask_fd[i10] * tx) * (1.0f - ty) +
                    (mask_fd[i01] * (1.0f - tx) + mask_fd[i11] * tx) * ty;
                float mg = mf;
                if (use_dil) {
                    const float md =
                        (mask_fd[i00 + 1U] * (1.0f - tx) + mask_fd[i10 + 1U] * tx) * (1.0f - ty) +
                        (mask_fd[i01 + 1U] * (1.0f - tx) + mask_fd[i11 + 1U] * tx) * ty;
                    mg = std::max(mg, md);
                }
                const float fg_s = smoothstepf(edge_lo, edge_hi, mg);
                if (1.0f - fg_s > 1e-4f) {
                    return true;
                }
            }
        }
        return false;
    };

    uint32_t use_dilation = 1U;
    if (!hasValidBgCell(true)) {
        if (!hasValidBgCell(false)) {
            if (out_aborted) {
                *out_aborted = true;
            }
            return false;
        }
        use_dilation = 0U;
    }

    struct PyrLevel {
        uint32_t w = 0;
        uint32_t h = 0;
        uint32_t off = 0;
    };
    std::vector<PyrLevel> pyr;
    uint32_t cw = bw;
    uint32_t ch = bh;
    uint32_t pyr_elems = 0U;
    while (cw > 1U || ch > 1U) {
        const uint32_t nw = std::max(1U, (cw + 1U) / 2U);
        const uint32_t nh = std::max(1U, (ch + 1U) / 2U);
        pyr.push_back({nw, nh, pyr_elems});
        pyr_elems += nw * nh;
        cw = nw;
        ch = nh;
    }

    const uint64_t b_elems = static_cast<uint64_t>(bw) * bh;
    const uint64_t a_bytes = std::max<uint64_t>(b_elems, pyr_elems) * 16ULL;
    const uint64_t b_bytes = b_elems * 16ULL;
    const uint64_t mask_bytes = mask_fd.size() * sizeof(float);
    if (a_bytes > ssbo_limit || b_bytes > ssbo_limit) {
        return false;
    }

    if (!rt_->ensureBuffer(rt_->buf_bokeh_img, img_bytes, kVkBufferUsageStorageBufferBit,
                           BufferAccess::Readback, &rt_->bokeh_descriptors_dirty) ||
        !rt_->ensureBuffer(rt_->buf_bokeh_mask, mask_bytes, kVkBufferUsageStorageBufferBit,
                           BufferAccess::Upload, &rt_->bokeh_descriptors_dirty) ||
        !rt_->ensureBuffer(rt_->buf_bokeh_a, a_bytes, kVkBufferUsageStorageBufferBit,
                           BufferAccess::DeviceOnly, &rt_->bokeh_descriptors_dirty) ||
        !rt_->ensureBuffer(rt_->buf_bokeh_b, b_bytes, kVkBufferUsageStorageBufferBit,
                           BufferAccess::DeviceOnly, &rt_->bokeh_descriptors_dirty)) {
        rt_->releaseBokehBuffers();
        return false;
    }
    rt_->updateBokehDescriptors();

    if (checkAborted()) {
        return false;
    }

    TileWorkerPool& pool = rt_->workerPool();
    convertRgbU8ToRgbaU8Rows(srgb->rgb.data(), w, h, static_cast<uint8_t*>(rt_->buf_bokeh_img.mapped),
                             pool);
    rt_->flushBuffer(rt_->buf_bokeh_img, img_bytes);
    std::memcpy(rt_->buf_bokeh_mask.mapped, mask_fd.data(), static_cast<size_t>(mask_bytes));
    rt_->flushBuffer(rt_->buf_bokeh_mask, mask_bytes);

    PortraitBokehPush pc{};
    pc.w = w;
    pc.h = h;
    pc.bw = bw;
    pc.bh = bh;
    pc.ds = ds;
    pc.radius = radius;
    pc.use_dilation = use_dilation;
    pc.edge_lo = edge_lo;
    pc.edge_hi = edge_hi;

    const uint32_t bgx = (bw + 15U) / 16U;
    const uint32_t bgy = (bh + 15U) / 16U;
    const uint32_t fgx = (w + 15U) / 16U;
    const uint32_t fgy = (h + 15U) / 16U;

    if (!rt_->submitAndWait([&](VkCommandBufferHandle cb) {
            rt_->cmd_bind_ds(cb, kVkPipelineBindPointCompute, rt_->pl_bokeh, 0U, 1U, &rt_->ds_bokeh,
                             0U, nullptr);
            auto dispatchMode = [&](uint32_t mode, const PortraitBokehPush& p, uint32_t gx,
                                    uint32_t gy) {
                rt_->cmd_bind_pipeline(cb, kVkPipelineBindPointCompute, rt_->pipe_bokeh[mode]);
                rt_->cmd_push_constants(cb, rt_->pl_bokeh, kVkShaderStageComputeBit, 0U,
                                        sizeof(PortraitBokehPush), &p);
                rt_->cmd_dispatch(cb, gx, gy, 1U);
                rt_->recordComputeBarrier(cb);
            };

            dispatchMode(0U, pc, bgx, bgy);
            for (int pass = 0; pass < 3; ++pass) {
                dispatchMode(1U, pc, bgx, bgy);
                dispatchMode(2U, pc, bgx, bgy);
            }
            dispatchMode(3U, pc, bgx, bgy);

            for (size_t k = 0; k < pyr.size(); ++k) {
                PortraitBokehPush pp = pc;
                pp.src_w = (k == 0U) ? bw : pyr[k - 1U].w;
                pp.src_h = (k == 0U) ? bh : pyr[k - 1U].h;
                pp.dst_w = pyr[k].w;
                pp.dst_h = pyr[k].h;
                pp.src_off = (k == 0U) ? 0U : pyr[k - 1U].off;
                pp.dst_off = pyr[k].off;
                pp.src_in_b = (k == 0U) ? 1U : 0U;
                dispatchMode(4U, pp, (pp.dst_w + 15U) / 16U, (pp.dst_h + 15U) / 16U);
            }
            for (size_t k = pyr.size(); k > 0U; --k) {
                PortraitBokehPush pp = pc;
                pp.src_w = pyr[k - 1U].w;
                pp.src_h = pyr[k - 1U].h;
                pp.src_off = pyr[k - 1U].off;
                if (k > 1U) {
                    pp.dst_w = pyr[k - 2U].w;
                    pp.dst_h = pyr[k - 2U].h;
                    pp.dst_off = pyr[k - 2U].off;
                    pp.src_in_b = 0U;
                } else {
                    pp.dst_w = bw;
                    pp.dst_h = bh;
                    pp.dst_off = 0U;
                    pp.src_in_b = 1U;
                }
                dispatchMode(5U, pp, (pp.dst_w + 15U) / 16U, (pp.dst_h + 15U) / 16U);
            }

            rt_->cmd_bind_pipeline(cb, kVkPipelineBindPointCompute, rt_->pipe_bokeh[6]);
            rt_->cmd_push_constants(cb, rt_->pl_bokeh, kVkShaderStageComputeBit, 0U,
                                    sizeof(PortraitBokehPush), &pc);
            rt_->cmd_dispatch(cb, fgx, fgy, 1U);
            rt_->recordHostReadBarrier(cb);
        })) {
        return false;
    }

    rt_->invalidateBuffer(rt_->buf_bokeh_img);
    convertRgbaU8ToRgbU8Rows(static_cast<const uint8_t*>(rt_->buf_bokeh_img.mapped), w, 0U, h,
                             srgb->rgb.data(), 0U, pool);
    const uint64_t now_ns = static_cast<uint64_t>(
        std::chrono::duration_cast<std::chrono::nanoseconds>(
            std::chrono::steady_clock::now().time_since_epoch())
            .count());
    bokeh_last_used_ns_.store(now_ns, std::memory_order_release);
    bokeh_buffers_warm_.store(true, std::memory_order_release);
    return true;
}

bool VulkanIspPipeline::applyPortraitBokeh(RgbImageU8* srgb, const std::vector<float>& mask_256,
                                           float strength, const PortraitBokehConfig* cfg,
                                           const std::atomic<bool>* abort_flag) {
    constexpr size_t kMaskPixels = 256U * 256U;
    if ((abort_flag && abort_flag->load(std::memory_order_acquire)) || !srgb || !srgb->valid() ||
        srgb->width < 8U || srgb->height < 8U || mask_256.size() != kMaskPixels ||
        !std::isfinite(strength)) {
        return false;
    }
    const float str = std::clamp(strength, 0.0f, 1.0f);
    if (str < 0.05f) {
        return false;
    }
    const PortraitBokehConfig eff = cfg ? *cfg : PortraitBokehConfig{};
    const float min_fg = std::clamp(eff.min_fg_ratio, 0.0f, 0.99f);
    const float max_fg = std::clamp(eff.max_fg_ratio, min_fg, 1.0f);
    uint32_t fg_count = 0U;
    for (size_t i = 0; i < kMaskPixels; ++i) {
        const float m = std::isfinite(mask_256[i]) ? std::clamp(mask_256[i], 0.0f, 1.0f) : 0.0f;
        if (m > 0.5f) {
            ++fg_count;
        }
    }
    const float fg_ratio = static_cast<float>(fg_count) / static_cast<float>(kMaskPixels);
    if (fg_ratio < min_fg || fg_ratio > max_fg) {
        return false;
    }

    if (!initialized_.load(std::memory_order_acquire)) {
        (void)initialize();
    }
    bool aborted = false;
    if (applyPortraitBokehGpu(srgb, mask_256, str, eff, abort_flag, &aborted)) {
        return true;
    }
    if (aborted || (abort_flag && abort_flag->load(std::memory_order_acquire))) {
        return false;
    }
    return mindone::cam::applyPortraitBokeh(srgb, mask_256, str, &eff, abort_flag);
}

}
