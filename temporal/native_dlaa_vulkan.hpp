/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

#include <windows.h>

#include <vulkan/vulkan.h>

// NGX's Vulkan header requires the platform and Vulkan declarations above.
#include <nvsdk_ngx_vk.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <limits>
#include <list>
#include <memory>
#include <new>
#include <string>
#include <utility>
#include <vector>

#include "../brand.h"
#include "../direct_call.hpp"
#include "../sr/ngx_report.hpp"

namespace renodx::addons::dlss5::native_dlaa {

enum class ResultVk : uint8_t { READY,
                                REPEATED,
                                BUSY,
                                UNSUPPORTED,
                                INVALID_INPUT,
                                FAILED };
enum class OwnershipVk : uint8_t { BORROW_INITIALIZED_DEVICE,
                                   INITIALIZE_OWNED_DEVICE };
enum class EstimatedMotionVk : uint8_t { NONE,
                                         AMD,
                                         NVOF };

struct StatusVk {
  ResultVk result = ResultVk::FAILED;
  NVSDK_NGX_Result sdk = NVSDK_NGX_Result_Fail;
  VkResult native = VK_SUCCESS;
  const char* reason = nullptr;
};

// The SDK initializer is not Core's private Init_ProjectID ABI.
struct ApiVk {
  decltype(&NVSDK_NGX_VULKAN_Init_with_ProjectID) initialize = nullptr;
  decltype(&NVSDK_NGX_VULKAN_GetCapabilityParameters) capabilities = nullptr;
  decltype(&NVSDK_NGX_VULKAN_AllocateParameters) allocate = nullptr;
  decltype(&NVSDK_NGX_VULKAN_DestroyParameters) destroy_parameters = nullptr;
  decltype(&NVSDK_NGX_VULKAN_GetScratchBufferSize) scratch_size = nullptr;
  decltype(&NVSDK_NGX_VULKAN_CreateFeature1) create = nullptr;
  decltype(&NVSDK_NGX_VULKAN_EvaluateFeature) evaluate = nullptr;
  decltype(&NVSDK_NGX_VULKAN_ReleaseFeature) release = nullptr;
  decltype(&NVSDK_NGX_VULKAN_Shutdown1) shutdown_device = nullptr;
  decltype(&NVSDK_NGX_VULKAN_GetFeatureInstanceExtensionRequirements) instance_extensions = nullptr;
  decltype(&NVSDK_NGX_VULKAN_GetFeatureDeviceExtensionRequirements) device_extensions = nullptr;

  static ApiVk Sdk() noexcept {
    return {.initialize = &NVSDK_NGX_VULKAN_Init_with_ProjectID,
            .capabilities = &NVSDK_NGX_VULKAN_GetCapabilityParameters,
            .allocate = &NVSDK_NGX_VULKAN_AllocateParameters,
            .destroy_parameters = &NVSDK_NGX_VULKAN_DestroyParameters,
            .scratch_size = &NVSDK_NGX_VULKAN_GetScratchBufferSize,
            .create = &NVSDK_NGX_VULKAN_CreateFeature1,
            .evaluate = &NVSDK_NGX_VULKAN_EvaluateFeature,
            .release = &NVSDK_NGX_VULKAN_ReleaseFeature,
            .shutdown_device = &NVSDK_NGX_VULKAN_Shutdown1,
            .instance_extensions = &NVSDK_NGX_VULKAN_GetFeatureInstanceExtensionRequirements,
            .device_extensions = &NVSDK_NGX_VULKAN_GetFeatureDeviceExtensionRequirements};
  }

  // The coordinator proves this exact device has a live session and keeps the
  // official Core image mapped. A loaded DLL alone is not a borrowed session.
  static ApiVk BorrowedCore(HMODULE core) noexcept {
    if (core == nullptr) return {};
    const auto find = [core](const char* name) { return GetProcAddress(core, name); };
    return {.capabilities = reinterpret_cast<decltype(capabilities)>(find("NVSDK_NGX_VULKAN_GetCapabilityParameters")),
            .allocate = reinterpret_cast<decltype(allocate)>(find("NVSDK_NGX_VULKAN_AllocateParameters")),
            .destroy_parameters = reinterpret_cast<decltype(destroy_parameters)>(find("NVSDK_NGX_VULKAN_DestroyParameters")),
            .scratch_size = reinterpret_cast<decltype(scratch_size)>(find("NVSDK_NGX_VULKAN_GetScratchBufferSize")),
            .create = reinterpret_cast<decltype(create)>(find("NVSDK_NGX_VULKAN_CreateFeature1")),
            .evaluate = reinterpret_cast<decltype(evaluate)>(find("NVSDK_NGX_VULKAN_EvaluateFeature")),
            .release = reinterpret_cast<decltype(release)>(find("NVSDK_NGX_VULKAN_ReleaseFeature"))};
  }

  explicit operator bool() const noexcept {
    return capabilities != nullptr && allocate != nullptr && destroy_parameters != nullptr
           && scratch_size != nullptr && create != nullptr && evaluate != nullptr && release != nullptr;
  }
};

inline constexpr const char* PROJECT_ID_VK = "95f9bf23-1056-4aac-b5a7-da6e2644abf1";

// Query before the actual Vulkan instance/device is created. These are Feature1
// requirements; Feature18's existing lists are not a substitute. Own the strings
// because the SDK's returned array belongs to its loader.
inline StatusVk QueryExtensionsVk(const ApiVk& api, const wchar_t* application_data,
                                  VkInstance instance, VkPhysicalDevice physical,
                                  std::vector<std::string>* output,
                                  const NVSDK_NGX_FeatureCommonInfo* feature_info = nullptr) {
  if (output == nullptr || application_data == nullptr
      || (physical == VK_NULL_HANDLE ? api.instance_extensions == nullptr
                                     : api.device_extensions == nullptr || instance == VK_NULL_HANDLE)) {
    return {.result = ResultVk::INVALID_INPUT, .reason = "invalid_feature1_extension_query"};
  }
  const ngx_serial::PresentTurn turn(true);
  if (!turn.owns()) return {.result = ResultVk::BUSY, .reason = "ngx_busy"};
  const DirectCallScope direct;
  NVSDK_NGX_FeatureDiscoveryInfo discovery{};
  discovery.SDKVersion = NVSDK_NGX_Version_API;
  discovery.FeatureID = NVSDK_NGX_Feature_SuperSampling;
  discovery.Identifier.IdentifierType = NVSDK_NGX_Application_Identifier_Type_Project_Id;
  discovery.Identifier.v.ProjectDesc = {PROJECT_ID_VK, NVSDK_NGX_ENGINE_TYPE_CUSTOM, NR_NEXUS_NAME};
  discovery.ApplicationDataPath = application_data;
  discovery.FeatureInfo = feature_info;
  uint32_t count = 0;
  VkExtensionProperties* properties = nullptr;
  const auto result = (physical == VK_NULL_HANDLE
                           ? api.instance_extensions(&discovery, &count, &properties)
                           : api.device_extensions(instance, physical, &discovery, &count, &properties));
  if (NVSDK_NGX_FAILED(result) || (count != 0 && properties == nullptr)) {
    return {.result = ResultVk::UNSUPPORTED, .sdk = result, .reason = "feature1_extension_query_failed"};
  }
  std::vector<std::string> extensions;
  extensions.reserve(count);
  for (uint32_t index = 0; index < count; ++index) {
    const auto* begin = properties[index].extensionName;
    const auto* end = std::find(begin, begin + VK_MAX_EXTENSION_NAME_SIZE, '\0');
    if (end == begin || end == begin + VK_MAX_EXTENSION_NAME_SIZE) {
      return {.result = ResultVk::UNSUPPORTED, .sdk = result, .reason = "invalid_feature1_extension_name"};
    }
    extensions.emplace_back(begin, end);
  }
  *output = std::move(extensions);
  return {.result = ResultVk::READY, .sdk = result};
}

struct InitializeVk {
  VkInstance instance = VK_NULL_HANDLE;
  VkPhysicalDevice physical = VK_NULL_HANDLE;
  VkDevice device = VK_NULL_HANDLE;
  VkQueue queue = VK_NULL_HANDLE;
  PFN_vkGetInstanceProcAddr instance_proc = nullptr;
  PFN_vkGetDeviceProcAddr device_proc = nullptr;
  const wchar_t* application_data = nullptr;
  const NVSDK_NGX_FeatureCommonInfo* feature_info = nullptr;
  OwnershipVk ownership = OwnershipVk::BORROW_INITIALIZED_DEVICE;
  // Holds the exact instance/device/Core session; no Vulkan object is ref-counted.
  std::shared_ptr<void> lifetime;
};

struct RuntimeVk {
  ApiVk api;
  InitializeVk device;
  PFN_vkGetFenceStatus fence_status = nullptr;
  uint32_t outputs = 0;
  bool initialized_here = false;
  sr::RuntimeIdentity identity;
  // A replayable recording can outlive the SDK session on this VkDevice.
  // Test the token while holding the same NGX turn as the game's Init/Shutdown.
  std::shared_ptr<std::atomic_bool> session_current;

  bool Current() const noexcept {
    return !session_current || session_current->load(std::memory_order_acquire);
  }

  static StatusVk Create(const ApiVk& api, const InitializeVk& input, RuntimeVk** output) {
    if (output == nullptr || *output != nullptr || !api || input.instance == VK_NULL_HANDLE
        || input.physical == VK_NULL_HANDLE || input.device == VK_NULL_HANDLE || input.queue == VK_NULL_HANDLE
        || input.instance_proc == nullptr || input.device_proc == nullptr || input.lifetime == nullptr
        || (input.ownership == OwnershipVk::INITIALIZE_OWNED_DEVICE
            && (api.initialize == nullptr || api.shutdown_device == nullptr || input.application_data == nullptr))) {
      return {.result = ResultVk::INVALID_INPUT, .reason = "invalid_vulkan_session"};
    }
    const auto fence_status = reinterpret_cast<PFN_vkGetFenceStatus>(input.device_proc(input.device, "vkGetFenceStatus"));
    if (fence_status == nullptr) return {.result = ResultVk::INVALID_INPUT, .reason = "missing_vulkan_fence_status"};
    const ngx_serial::PresentTurn turn(true);
    if (!turn.owns()) return {.result = ResultVk::BUSY, .reason = "ngx_busy"};
    const DirectCallScope direct;
    auto runtime = std::unique_ptr<RuntimeVk>(new (std::nothrow) RuntimeVk{.api = api, .device = input, .fence_status = fence_status});
    if (runtime == nullptr) return {.reason = "runtime_allocation_failed"};
    sr::NgxLoadReport load;
    auto result = NVSDK_NGX_Result_Success;
    if (input.ownership == OwnershipVk::INITIALIZE_OWNED_DEVICE) {
      result = api.initialize(PROJECT_ID_VK, NVSDK_NGX_ENGINE_TYPE_CUSTOM, NR_NEXUS_NAME, input.application_data,
                              input.instance, input.physical, input.device, input.instance_proc, input.device_proc,
                              input.feature_info, NVSDK_NGX_Version_API);
      runtime->initialized_here = NVSDK_NGX_SUCCEED(result);
    }
    NVSDK_NGX_Parameter* capability = nullptr;
    int available = 0;
    if (NVSDK_NGX_SUCCEED(result)) {
      result = api.capabilities(&capability);
    }
    if (NVSDK_NGX_SUCCEED(result) && capability != nullptr) {
      result = capability->Get(NVSDK_NGX_Parameter_SuperSampling_Available, &available);
      runtime->identity = sr::ResolveRuntime(capability, load.runtime);
    }
    if (capability != nullptr) {
      api.destroy_parameters(capability);
    }
    if (NVSDK_NGX_FAILED(result) || available == 0) {
      if (runtime->initialized_here) {
        api.shutdown_device(input.device);
      }
      return {.result = ResultVk::UNSUPPORTED, .sdk = result, .reason = "official_vulkan_sr_unavailable"};
    }
    // All path/feature-info pointers have served their synchronous SDK call.
    runtime->device.application_data = nullptr;
    runtime->device.feature_info = nullptr;
    *output = runtime.release();
    return {.result = ResultVk::READY, .sdk = result};
  }

  static StatusVk Destroy(RuntimeVk** value) {
    if (value == nullptr || *value == nullptr) return {.result = ResultVk::READY, .sdk = NVSDK_NGX_Result_Success};
    auto* runtime = *value;
    if (runtime->outputs != 0) return {.result = ResultVk::BUSY, .reason = "vulkan_outputs_still_owned"};
    const ngx_serial::PresentTurn turn(true);
    if (!turn.owns()) return {.result = ResultVk::BUSY, .reason = "ngx_busy"};
    const DirectCallScope direct;
    const auto result = (runtime->initialized_here && runtime->Current()
                             ? runtime->api.shutdown_device(runtime->device.device)
                             : NVSDK_NGX_Result_Success);
    if (NVSDK_NGX_FAILED(result)) return {.sdk = result, .reason = "vulkan_session_shutdown_failed"};
    delete runtime;
    *value = nullptr;
    return {.result = ResultVk::READY, .sdk = result};
  }
};

struct ScratchVk {
  RuntimeVk* runtime = nullptr;
  VkBuffer buffer = VK_NULL_HANDLE;
  VkDeviceMemory memory = VK_NULL_HANDLE;
  NVSDK_NGX_Resource_VK resource{};
  PFN_vkDestroyBuffer destroy_buffer = nullptr;
  PFN_vkFreeMemory free_memory = nullptr;

  ~ScratchVk() {
    if (buffer != VK_NULL_HANDLE) {
      destroy_buffer(runtime->device.device, buffer, nullptr);
    }
    if (memory != VK_NULL_HANDLE) {
      free_memory(runtime->device.device, memory, nullptr);
    }
  }

  StatusVk Initialize(RuntimeVk* owner, size_t bytes) {
    if (bytes == 0) return {.result = ResultVk::READY, .sdk = NVSDK_NGX_Result_Success};
    if (owner == nullptr || bytes > std::numeric_limits<uint32_t>::max()) {
      return {.result = ResultVk::UNSUPPORTED, .reason = "vulkan_scratch_resource_size_not_representable"};
    }
    runtime = owner;
    const auto get = [&](const char* name) { return owner->device.device_proc(owner->device.device, name); };
    const auto create_buffer = reinterpret_cast<PFN_vkCreateBuffer>(get("vkCreateBuffer"));
    const auto requirements = reinterpret_cast<PFN_vkGetBufferMemoryRequirements>(get("vkGetBufferMemoryRequirements"));
    const auto allocate = reinterpret_cast<PFN_vkAllocateMemory>(get("vkAllocateMemory"));
    const auto bind = reinterpret_cast<PFN_vkBindBufferMemory>(get("vkBindBufferMemory"));
    destroy_buffer = reinterpret_cast<PFN_vkDestroyBuffer>(get("vkDestroyBuffer"));
    free_memory = reinterpret_cast<PFN_vkFreeMemory>(get("vkFreeMemory"));
    const auto properties = reinterpret_cast<PFN_vkGetPhysicalDeviceMemoryProperties>(
        owner->device.instance_proc(owner->device.instance, "vkGetPhysicalDeviceMemoryProperties"));
    if (!create_buffer || !requirements || !allocate || !bind || !destroy_buffer || !free_memory || !properties) {
      return {.result = ResultVk::UNSUPPORTED, .reason = "vulkan_scratch_dispatch_unavailable"};
    }
    const VkBufferCreateInfo info{.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO,
                                  .size = bytes,
                                  .usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT,
                                  .sharingMode = VK_SHARING_MODE_EXCLUSIVE};
    auto result = create_buffer(owner->device.device, &info, nullptr, &buffer);
    if (result != VK_SUCCESS) return {.native = result, .reason = "vulkan_scratch_buffer_failed"};
    VkMemoryRequirements required{};
    requirements(owner->device.device, buffer, &required);
    VkPhysicalDeviceMemoryProperties supported{};
    properties(owner->device.physical, &supported);
    uint32_t selected = UINT32_MAX;
    for (uint32_t index = 0; index < supported.memoryTypeCount; ++index) {
      if ((required.memoryTypeBits & (1u << index)) == 0) continue;
      if (selected == UINT32_MAX) {
        selected = index;
      }
      if ((supported.memoryTypes[index].propertyFlags & VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT) != 0) {
        selected = index;
        break;
      }
    }
    if (selected == UINT32_MAX) return {.result = ResultVk::UNSUPPORTED, .reason = "vulkan_scratch_memory_type_missing"};
    const VkMemoryAllocateInfo allocation{.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,
                                          .allocationSize = required.size,
                                          .memoryTypeIndex = selected};
    result = allocate(owner->device.device, &allocation, nullptr, &memory);
    if (result == VK_SUCCESS) {
      result = bind(owner->device.device, buffer, memory, 0);
    }
    if (result != VK_SUCCESS) return {.native = result, .reason = "vulkan_scratch_memory_failed"};
    resource.Type = NVSDK_NGX_RESOURCE_VK_TYPE_VK_BUFFER;
    resource.Resource.BufferInfo.Buffer = buffer;
    resource.Resource.BufferInfo.SizeInBytes = static_cast<uint32_t>(bytes);
    resource.ReadWrite = true;
    return {.result = ResultVk::READY, .sdk = NVSDK_NGX_Result_Success};
  }
};

struct ConfigurationVk {
  uint32_t width = 0, height = 0;
  bool hdr = true;
  bool depth_inverted = true;
  bool motion_low_resolution = false;
  bool motion_includes_jitter = false;
  bool auto_exposure = true;
};

// Image provenance and allocation metadata come from the owning Vulkan device,
// not a reinterpretation of a resource from another API/device.

struct ImageVk {
  VkDevice device = VK_NULL_HANDLE;
  VkImage image = VK_NULL_HANDLE;
  VkImageView view = VK_NULL_HANDLE;
  VkFormat format = VK_FORMAT_UNDEFINED;
  VkExtent2D extent{};
  VkImageSubresourceRange range{.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT, .levelCount = 1, .layerCount = 1};
  VkImageLayout layout = VK_IMAGE_LAYOUT_UNDEFINED;
  VkImageUsageFlags usage = 0;
  VkSampleCountFlagBits samples = VK_SAMPLE_COUNT_1_BIT;
};

struct FrameVk {
  VkDevice device = VK_NULL_HANDLE;
  VkQueue queue = VK_NULL_HANDLE;
  VkCommandBuffer commands = VK_NULL_HANDLE;
  ImageVk color, motion, depth, output;
  ImageVk exposure, bias_current_color;
  uint64_t generation = 0, sequence = 0, recording = 0;
  uint32_t color_x = 0, color_y = 0, motion_x = 0, motion_y = 0;
  uint32_t depth_x = 0, depth_y = 0, output_x = 0, output_y = 0;
  float motion_scale_x = 1.f, motion_scale_y = 1.f;
  float jitter_x = 0.f, jitter_y = 0.f;
  float pre_exposure = 1.f, exposure_scale = 1.f, delta_ms = 0.f;
  bool reset = false;
  EstimatedMotionVk estimated_motion = EstimatedMotionVk::NONE;
  // Owns resources, command pool and source slot through the final consumer.
  std::shared_ptr<void> lifetime;
};

// A context is serially owned by one output. All its recordings execute once
// on this runtime's real queue. The owner retains original wait/signal duties:
// Record neither submits nor consumes the application's binary semaphores.
struct ContextVk {
  RuntimeVk* runtime = nullptr;
  ConfigurationVk configuration;
  NVSDK_NGX_Parameter* parameters = nullptr;
  NVSDK_NGX_Handle* feature = nullptr;
  ScratchVk scratch;
  struct Use {
    uint64_t recording = 0, generation = 0, sequence = 0;
    std::array<NVSDK_NGX_Resource_VK, 6> resources{};
    std::shared_ptr<void> lifetime;
    std::shared_ptr<void> fence_lifetime;
    VkFence fence = VK_NULL_HANDLE;
    bool evaluated = false, submitted = false;
  };
  std::list<Use> uses;
  uint64_t generation = 0, sequence = 0, pending = 0;
  bool reset_pending = true, pending_created = false;

  static StatusVk Create(RuntimeVk* runtime, const ConfigurationVk& config, ContextVk** output) {
    return CreateConfigured(runtime, config, output, [](NVSDK_NGX_Parameter*) {});
  }

  // Size scratch after setting the actual output dimensions, preset and quality.
  template <typename Configure>
  static StatusVk CreateConfigured(RuntimeVk* runtime, const ConfigurationVk& config, ContextVk** output,
                                   Configure configure) {
    if (runtime == nullptr || output == nullptr || *output != nullptr || config.width == 0 || config.height == 0) {
      return {.result = ResultVk::INVALID_INPUT, .reason = "invalid_vulkan_dlaa_configuration"};
    }
    const ngx_serial::PresentTurn turn(true);
    if (!turn.owns()) return {.result = ResultVk::BUSY, .reason = "ngx_busy"};
    const DirectCallScope direct;
    auto context = std::unique_ptr<ContextVk>(new (std::nothrow) ContextVk{.runtime = runtime, .configuration = config});
    if (context == nullptr) return {.reason = "context_allocation_failed"};
    auto result = runtime->api.allocate(&context->parameters);
    if (NVSDK_NGX_FAILED(result) || context->parameters == nullptr) {
      if (context->parameters != nullptr) {
        runtime->api.destroy_parameters(context->parameters);
      }
      return {.sdk = result, .reason = "vulkan_parameter_allocation_failed"};
    }
    auto* params = context->parameters;
    params->Set(NVSDK_NGX_Parameter_Width, config.width);
    params->Set(NVSDK_NGX_Parameter_Height, config.height);
    params->Set(NVSDK_NGX_Parameter_OutWidth, config.width);
    params->Set(NVSDK_NGX_Parameter_OutHeight, config.height);
    params->Set(NVSDK_NGX_Parameter_PerfQualityValue, int(NVSDK_NGX_PerfQuality_Value_DLAA));
    params->Set(NVSDK_NGX_Parameter_CreationNodeMask, 1u);
    params->Set(NVSDK_NGX_Parameter_VisibilityNodeMask, 1u);
    params->Set(NVSDK_NGX_Parameter_DLSS_Enable_Output_Subrects, 1);
    int flags = 0;
    if (config.hdr) {
      flags |= NVSDK_NGX_DLSS_Feature_Flags_IsHDR;
    }
    if (config.depth_inverted) {
      flags |= NVSDK_NGX_DLSS_Feature_Flags_DepthInverted;
    }
    if (config.motion_low_resolution) {
      flags |= NVSDK_NGX_DLSS_Feature_Flags_MVLowRes;
    }
    if (config.motion_includes_jitter) {
      flags |= NVSDK_NGX_DLSS_Feature_Flags_MVJittered;
    }
    if (config.auto_exposure) {
      flags |= NVSDK_NGX_DLSS_Feature_Flags_AutoExposure;
    }
    params->Set(NVSDK_NGX_Parameter_DLSS_Feature_Create_Flags, flags);
    configure(params);
    size_t scratch_bytes = 0;
    result = runtime->api.scratch_size(NVSDK_NGX_Feature_SuperSampling, params, &scratch_bytes);
    if (NVSDK_NGX_FAILED(result)) {
      runtime->api.destroy_parameters(params);
      return {.sdk = result, .reason = "vulkan_scratch_query_failed"};
    }
    const auto scratch = context->scratch.Initialize(runtime, scratch_bytes);
    if (scratch.result != ResultVk::READY) {
      runtime->api.destroy_parameters(params);
      return scratch;
    }
    params->Set(NVSDK_NGX_Parameter_Scratch,
                (scratch_bytes != 0 ? static_cast<void*>(&context->scratch.resource) : nullptr));
    params->Set(NVSDK_NGX_Parameter_Scratch_SizeInBytes, static_cast<unsigned long long>(scratch_bytes));
    ++runtime->outputs;
    *output = context.release();
    return {.result = ResultVk::READY, .sdk = result};
  }

  // Cold feature creation may be recorded by the output's worker before the
  // first live source. Submit on the same real queue, then Commit its final
  // completion. This does not Evaluate or advance any source history.
  StatusVk Prepare(VkCommandBuffer commands, uint64_t recording, std::shared_ptr<void> lifetime) {
    if (pending != 0) return {.result = ResultVk::BUSY, .reason = "unresolved_vulkan_recording"};
    if (commands == VK_NULL_HANDLE || recording == 0 || lifetime == nullptr
        || std::any_of(uses.begin(), uses.end(), [&](const Use& use) { return use.recording == recording; })) {
      return {.result = ResultVk::INVALID_INPUT, .reason = "invalid_vulkan_prepare_recording"};
    }
    if (feature != nullptr) return {.result = ResultVk::REPEATED, .sdk = NVSDK_NGX_Result_Success, .reason = "vulkan_feature_already_created"};
    const ngx_serial::PresentTurn turn(true);
    if (!turn.owns()) return {.result = ResultVk::BUSY, .reason = "ngx_busy"};
    const DirectCallScope direct;
    uses.push_back({.recording = recording, .lifetime = std::move(lifetime)});
    pending = recording;
    pending_created = true;
    const auto result = runtime->api.create(runtime->device.device, commands,
                                            NVSDK_NGX_Feature_SuperSampling, parameters, &feature);
    if (NVSDK_NGX_FAILED(result) || feature == nullptr) {
      reset_pending = true;
      return {.sdk = result, .reason = "vulkan_prepare_feature_failed"};
    }
    return {.result = ResultVk::READY, .sdk = result};
  }

  StatusVk Record(const FrameVk& frame) {
    if (pending != 0) return {.result = ResultVk::BUSY, .reason = "unresolved_vulkan_recording"};
    if (frame.device != runtime->device.device || frame.queue != runtime->device.queue
        || frame.commands == VK_NULL_HANDLE || frame.lifetime == nullptr || frame.generation == 0
        || frame.sequence == 0 || frame.recording == 0
        || (frame.estimated_motion != EstimatedMotionVk::AMD && frame.estimated_motion != EstimatedMotionVk::NVOF)
        || !std::isfinite(frame.motion_scale_x) || !std::isfinite(frame.motion_scale_y)
        || frame.motion_scale_x == 0.f || frame.motion_scale_y == 0.f
        || !std::isfinite(frame.jitter_x) || !std::isfinite(frame.jitter_y)
        || !std::isfinite(frame.pre_exposure) || frame.pre_exposure <= 0.f
        || !std::isfinite(frame.exposure_scale) || frame.exposure_scale <= 0.f
        || !std::isfinite(frame.delta_ms) || frame.delta_ms < 0.f) {
      return {.result = ResultVk::INVALID_INPUT, .reason = "invalid_vulkan_dlaa_frame"};
    }
    if (frame.generation == generation && frame.sequence == sequence) {
      return {.result = ResultVk::REPEATED, .sdk = NVSDK_NGX_Result_Success, .reason = "same_source_frame"};
    }
    if (frame.generation == generation && frame.sequence < sequence) {
      return {.result = ResultVk::INVALID_INPUT, .reason = "old_source_frame"};
    }
    if (std::any_of(uses.begin(), uses.end(), [&](const Use& use) { return use.recording == frame.recording; })) {
      return {.result = ResultVk::INVALID_INPUT, .reason = "recording_identity_reused"};
    }
    const auto fits = [&](const ImageVk& image, uint32_t x, uint32_t y, bool allow_low_resolution, bool write) {
      if (image.device != runtime->device.device || image.image == VK_NULL_HANDLE || image.view == VK_NULL_HANDLE
          || image.format == VK_FORMAT_UNDEFINED || image.samples != VK_SAMPLE_COUNT_1_BIT
          || image.range.levelCount != 1 || image.range.layerCount != 1
          || image.range.baseMipLevel != 0 || image.range.baseArrayLayer != 0
          || image.extent.width <= x || image.extent.height <= y) return false;
      if (!allow_low_resolution && (uint64_t(x) + configuration.width > image.extent.width || uint64_t(y) + configuration.height > image.extent.height)) return false;
      if (write) return image.layout == VK_IMAGE_LAYOUT_GENERAL && (image.usage & VK_IMAGE_USAGE_STORAGE_BIT) != 0;
      return (image.layout == VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL || image.layout == VK_IMAGE_LAYOUT_GENERAL)
             && (image.usage & VK_IMAGE_USAGE_SAMPLED_BIT) != 0;
    };
    if (!fits(frame.color, frame.color_x, frame.color_y, false, false)
        || !fits(frame.output, frame.output_x, frame.output_y, false, true)
        || !fits(frame.depth, frame.depth_x, frame.depth_y, false, false)
        || !fits(frame.motion, frame.motion_x, frame.motion_y, configuration.motion_low_resolution, false)
        || frame.output.image == frame.color.image
        || (frame.exposure.image != VK_NULL_HANDLE && !fits(frame.exposure, 0, 0, true, false))
        || (frame.bias_current_color.image != VK_NULL_HANDLE && !fits(frame.bias_current_color, 0, 0, false, false))) {
      return {.result = ResultVk::INVALID_INPUT, .reason = "vulkan_resource_or_region_mismatch"};
    }
    const ngx_serial::PresentTurn turn(true);
    if (!turn.owns()) return {.result = ResultVk::BUSY, .reason = "ngx_busy"};
    const DirectCallScope direct;
    uses.push_back({.recording = frame.recording, .generation = frame.generation, .sequence = frame.sequence, .lifetime = frame.lifetime});
    auto& use = uses.back();
    pending = frame.recording;
    pending_created = feature == nullptr;
    auto result = NVSDK_NGX_Result_Success;
    if (feature == nullptr) {
      result = runtime->api.create(frame.device, frame.commands, NVSDK_NGX_Feature_SuperSampling, parameters, &feature);
    }
    if (NVSDK_NGX_FAILED(result) || feature == nullptr) {
      reset_pending = true;
      return {.sdk = result, .reason = "vulkan_create_feature_failed"};
    }
    BindEvaluation(frame, use, configuration.width, configuration.height,
                   reset_pending || frame.reset || frame.generation != generation || frame.sequence != sequence + 1);
    result = runtime->api.evaluate(frame.commands, feature, parameters, nullptr);
    use.evaluated = NVSDK_NGX_SUCCEED(result);
    reset_pending = !use.evaluated;
    return {.result = (use.evaluated ? ResultVk::READY : ResultVk::FAILED), .sdk = result, .reason = (use.evaluated ? nullptr : "vulkan_evaluate_feature_failed")};
  }

  void BindEvaluation(const FrameVk& frame, Use& use, uint32_t render_width, uint32_t render_height, bool reset) {
    const std::array<const ImageVk*, 6> images{&frame.color, &frame.output, &frame.depth,
                                               &frame.motion, &frame.exposure, &frame.bias_current_color};
    for (size_t index = 0; index < images.size(); ++index) {
      const auto& image = *images[index];
      auto& resource = use.resources[index];
      resource.Type = NVSDK_NGX_RESOURCE_VK_TYPE_VK_IMAGEVIEW;
      resource.Resource.ImageViewInfo.ImageView = image.view;
      resource.Resource.ImageViewInfo.Image = image.image;
      resource.Resource.ImageViewInfo.SubresourceRange = image.range;
      resource.Resource.ImageViewInfo.Width = image.extent.width;
      resource.Resource.ImageViewInfo.Height = image.extent.height;
      resource.Resource.ImageViewInfo.Format = image.format;
      resource.ReadWrite = index == 1;
    }
    parameters->Set(NVSDK_NGX_Parameter_Color, static_cast<void*>(&use.resources[0]));
    parameters->Set(NVSDK_NGX_Parameter_Output, static_cast<void*>(&use.resources[1]));
    parameters->Set(NVSDK_NGX_Parameter_Depth, static_cast<void*>(&use.resources[2]));
    parameters->Set(NVSDK_NGX_Parameter_MotionVectors, static_cast<void*>(&use.resources[3]));
    parameters->Set(NVSDK_NGX_Parameter_ExposureTexture,
                    (frame.exposure.image != VK_NULL_HANDLE ? static_cast<void*>(&use.resources[4]) : nullptr));
    parameters->Set(NVSDK_NGX_Parameter_DLSS_Input_Bias_Current_Color_Mask,
                    (frame.bias_current_color.image != VK_NULL_HANDLE ? static_cast<void*>(&use.resources[5]) : nullptr));
    parameters->Set(NVSDK_NGX_Parameter_MV_Scale_X, frame.motion_scale_x);
    parameters->Set(NVSDK_NGX_Parameter_MV_Scale_Y, frame.motion_scale_y);
    parameters->Set(NVSDK_NGX_Parameter_Jitter_Offset_X, frame.jitter_x);
    parameters->Set(NVSDK_NGX_Parameter_Jitter_Offset_Y, frame.jitter_y);
    parameters->Set(NVSDK_NGX_Parameter_Sharpness, 0.f);
    parameters->Set(NVSDK_NGX_Parameter_Reset, int(reset));
    parameters->Set(NVSDK_NGX_Parameter_FrameTimeDeltaInMsec, frame.delta_ms);
    parameters->Set(NVSDK_NGX_Parameter_DLSS_Pre_Exposure, frame.pre_exposure);
    parameters->Set(NVSDK_NGX_Parameter_DLSS_Exposure_Scale, frame.exposure_scale);
    parameters->Set(NVSDK_NGX_Parameter_DLSS_Input_Color_Subrect_Base_X, frame.color_x);
    parameters->Set(NVSDK_NGX_Parameter_DLSS_Input_Color_Subrect_Base_Y, frame.color_y);
    parameters->Set(NVSDK_NGX_Parameter_DLSS_Input_Depth_Subrect_Base_X, frame.depth_x);
    parameters->Set(NVSDK_NGX_Parameter_DLSS_Input_Depth_Subrect_Base_Y, frame.depth_y);
    parameters->Set(NVSDK_NGX_Parameter_DLSS_Input_MV_SubrectBase_X, frame.motion_x);
    parameters->Set(NVSDK_NGX_Parameter_DLSS_Input_MV_SubrectBase_Y, frame.motion_y);
    parameters->Set(NVSDK_NGX_Parameter_DLSS_Output_Subrect_Base_X, frame.output_x);
    parameters->Set(NVSDK_NGX_Parameter_DLSS_Output_Subrect_Base_Y, frame.output_y);
    parameters->Set(NVSDK_NGX_Parameter_DLSS_Render_Subrect_Dimensions_Width, render_width);
    parameters->Set(NVSDK_NGX_Parameter_DLSS_Render_Subrect_Dimensions_Height, render_height);
  }

  // Submit once, then commit its actual unsignaled-to-signaled completion.
  // The fence/command pool cannot be reset or recycled while this lease exists.
  bool Commit(uint64_t recording, VkDevice device, VkFence fence, std::shared_ptr<void> completion_lifetime) {
    if (recording == 0 || recording != pending || device != runtime->device.device
        || fence == VK_NULL_HANDLE || completion_lifetime == nullptr) return false;
    const auto found = std::find_if(uses.begin(), uses.end(), [&](const Use& use) { return use.recording == recording; });
    if (found == uses.end() || found->submitted) return false;
    found->fence = fence;
    found->fence_lifetime = std::move(completion_lifetime);
    found->submitted = true;
    if (found->evaluated) {
      generation = found->generation;
      sequence = found->sequence;
    } else {
      reset_pending = true;
    }
    pending = 0;
    pending_created = false;
    return true;
  }

  // Only after vkResetCommandBuffer/pool or freeing this unsubmitted recording.
  StatusVk Discard(uint64_t recording) {
    if (recording == 0 || recording != pending) return {.result = ResultVk::INVALID_INPUT, .reason = "no_pending_vulkan_recording"};
    const ngx_serial::PresentTurn turn(true);
    if (!turn.owns()) return {.result = ResultVk::BUSY, .reason = "ngx_busy"};
    const DirectCallScope direct;
    if (pending_created && feature != nullptr) {
      const auto result = runtime->api.release(feature);
      if (NVSDK_NGX_FAILED(result)) return {.sdk = result, .reason = "unsubmitted_vulkan_feature_release_failed"};
      feature = nullptr;
    }
    std::erase_if(uses, [&](const Use& use) { return use.recording == recording; });
    pending = 0;
    pending_created = false;
    reset_pending = true;
    return {.result = ResultVk::READY, .sdk = NVSDK_NGX_Result_Success};
  }

  StatusVk Collect() {
    for (auto use = uses.begin(); use != uses.end();) {
      if (!use->submitted) {
        ++use;
        continue;
      }
      const auto result = runtime->fence_status(runtime->device.device, use->fence);
      if (result == VK_SUCCESS) {
        use = uses.erase(use);
      } else if (result == VK_NOT_READY) {
        ++use;
      } else {
        return {.native = result, .reason = "vulkan_completion_query_failed"};
      }
    }
    return {.result = ResultVk::READY, .sdk = NVSDK_NGX_Result_Success};
  }

  void Reset() noexcept { reset_pending = true; }

  NVSDK_NGX_Result ReleaseParameters() {
    if (parameters == nullptr || !runtime->Current()) return NVSDK_NGX_Result_Success;
    const DirectCallScope direct;
    const auto result = runtime->api.destroy_parameters(parameters);
    if (NVSDK_NGX_SUCCEED(result)) parameters = nullptr;
    return result;
  }

  static StatusVk Destroy(ContextVk** value) {
    if (value == nullptr || *value == nullptr) return {.result = ResultVk::READY, .sdk = NVSDK_NGX_Result_Success};
    auto* context = *value;
    const auto collected = context->Collect();
    if (collected.result != ResultVk::READY) return collected;
    if (context->pending != 0 || !context->uses.empty()) {
      return {.result = ResultVk::BUSY, .reason = "vulkan_recording_or_gpu_still_owned"};
    }
    const ngx_serial::PresentTurn turn(true);
    if (!turn.owns()) return {.result = ResultVk::BUSY, .reason = "ngx_busy"};
    return Release(value, false);
  }

  // Called under the NGX turn after the owner has retired all recordings.
  // A device about to be destroyed gives us exactly one last opportunity
  // to release the SDK objects and free our Vulkan scratch allocation.
  static StatusVk Release(ContextVk** value, bool destroying_device) {
    auto* context = *value;
    const DirectCallScope direct;
    auto feature_result = NVSDK_NGX_Result_Success;
    if (context->feature != nullptr && context->runtime->Current()) {
      feature_result = context->runtime->api.release(context->feature);
      if (NVSDK_NGX_FAILED(feature_result) && !destroying_device) {
        return {.sdk = feature_result, .reason = "vulkan_feature_release_failed"};
      }
      context->feature = nullptr;
    }
    const auto result = context->ReleaseParameters();
    if (NVSDK_NGX_FAILED(result) && !destroying_device) return {.sdk = result, .reason = "vulkan_parameter_release_failed"};
    --context->runtime->outputs;
    delete context;
    *value = nullptr;
    if (NVSDK_NGX_FAILED(feature_result)) {
      return {.sdk = feature_result, .reason = NVSDK_NGX_FAILED(result) ? "vulkan_feature_and_parameter_release_failed"
                                                                        : "vulkan_feature_release_failed"};
    }
    if (NVSDK_NGX_FAILED(result)) return {.sdk = result, .reason = "vulkan_parameter_release_failed"};
    return {.result = ResultVk::READY, .sdk = result};
  }
};

}  // namespace renodx::addons::dlss5::native_dlaa
