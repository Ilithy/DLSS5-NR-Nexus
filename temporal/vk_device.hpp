/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

#include <vulkan/vulkan.h>
#include <vulkan/vk_layer.h>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <limits>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace renodx::addons::dlss5::temporal::vulkan {

inline VkLayerDeviceLink* NextDeviceLink(const VkDeviceCreateInfo& info) {
  for (auto* node = static_cast<const VkBaseInStructure*>(info.pNext); node != nullptr; node = node->pNext) {
    if (node->sType != VK_STRUCTURE_TYPE_LOADER_DEVICE_CREATE_INFO) continue;
    const auto* layer = reinterpret_cast<const VkLayerDeviceCreateInfo*>(node);
    if (layer->function == VK_LAYER_LINK_INFO) return layer->u.pLayerInfo;
  }
  return nullptr;
}

inline PFN_vkSetDeviceLoaderData DeviceLoaderDataCallback(const VkDeviceCreateInfo& info) {
  for (auto* node = static_cast<const VkBaseInStructure*>(info.pNext); node != nullptr; node = node->pNext) {
    if (node->sType != VK_STRUCTURE_TYPE_LOADER_DEVICE_CREATE_INFO) continue;
    const auto* layer = reinterpret_cast<const VkLayerDeviceCreateInfo*>(node);
    if (layer->function == VK_LOADER_DATA_CALLBACK) return layer->u.pfnSetDeviceLoaderData;
  }
  return nullptr;
}

enum class DlaaDeviceAvailability : uint8_t {
  NOT_REQUESTED,
  DISCOVERY_UNAVAILABLE,
  UNAVAILABLE,
  READY,
};

// Without maintenance5, GDPA can return an unusable newer core address.
constexpr bool AllowsHostTimelineEntry(std::string_view name, bool extension_enabled, bool core_proven = false) {
  if (name == "vkWaitSemaphores" || name == "vkGetSemaphoreCounterValue") return core_proven;
  if (name == "vkWaitSemaphoresKHR" || name == "vkGetSemaphoreCounterValueKHR") return extension_enabled;
  return true;
}

enum class PresentationQueues : uint8_t { NONE, ACQUIRE, PRESENT_AND_ACQUIRE };

struct DeviceCreation {
  VkDeviceCreateInfo info{};
  std::vector<std::string> extensions;
  std::vector<const char*> extension_names;
  std::vector<VkDeviceQueueCreateInfo> queues;
  std::vector<std::vector<float>> priorities;
  uint32_t game_family = UINT32_MAX;
  uint32_t present_index = UINT32_MAX;
  uint32_t acquire_index = UINT32_MAX;
  std::vector<std::string> unavailable;
  VkPhysicalDeviceTimelineSemaphoreFeatures additional_timeline{
      .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_TIMELINE_SEMAPHORE_FEATURES};

  explicit DeviceCreation(const VkDeviceCreateInfo& original) : info(original) {
    extensions.reserve(original.enabledExtensionCount + 16);
    for (uint32_t index = 0; index < original.enabledExtensionCount; ++index) {
      extensions.emplace_back(original.ppEnabledExtensionNames[index]);
    }
    if (original.queueCreateInfoCount != 0) {
      queues.assign(original.pQueueCreateInfos, original.pQueueCreateInfos + original.queueCreateInfoCount);
      priorities.resize(queues.size());
      for (size_t index = 0; index < queues.size(); ++index) {
        priorities[index].assign(queues[index].pQueuePriorities,
            queues[index].pQueuePriorities + queues[index].queueCount);
      }
    }
  }

  bool ExposesExtension(std::string_view name, std::span<const VkExtensionProperties> available) const {
    return std::ranges::any_of(available, [&](const auto& value) {
      return std::string_view(value.extensionName) == name;
    }) || std::ranges::any_of(extensions, [&](const auto& enabled) { return enabled == name; });
  }

  bool UsesMaintenance5() const {
    for (auto* node = static_cast<const VkBaseInStructure*>(info.pNext); node != nullptr; node = node->pNext) {
      if (node->sType == VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_4_FEATURES) {
        return reinterpret_cast<const VkPhysicalDeviceVulkan14Features*>(node)->maintenance5 == VK_TRUE;
      }
      if (node->sType == VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MAINTENANCE_5_FEATURES) {
        return reinterpret_cast<const VkPhysicalDeviceMaintenance5Features*>(node)->maintenance5 == VK_TRUE
            && std::ranges::find(extensions, VK_KHR_MAINTENANCE_5_EXTENSION_NAME) != extensions.end();
      }
    }
    return false;
  }

  bool StorageWritesWithoutFormat() const {
    if (info.pEnabledFeatures != nullptr) return info.pEnabledFeatures->shaderStorageImageWriteWithoutFormat == VK_TRUE;
    for (auto* node = static_cast<const VkBaseInStructure*>(info.pNext); node != nullptr; node = node->pNext) {
      if (node->sType == VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2) {
        return reinterpret_cast<const VkPhysicalDeviceFeatures2*>(node)->features.shaderStorageImageWriteWithoutFormat == VK_TRUE;
      }
    }
    return false;
  }

  // Existing names stay intact. Unsupported plugin requirements are reported
  // separately and do not make a previously valid game device fail creation.
  void AddExtensions(std::span<const std::string> required, std::span<const VkExtensionProperties> available) {
    for (const auto& name : required) {
      if (std::ranges::find(extensions, name) != extensions.end()) continue;
      if (ExposesExtension(name, available)) extensions.push_back(name);
      else unavailable.push_back(name);
    }
    extension_names.clear();
    extension_names.reserve(extensions.size());
    for (const auto& name : extensions) extension_names.push_back(name.c_str());
    info.enabledExtensionCount = static_cast<uint32_t>(extension_names.size());
    info.ppEnabledExtensionNames = extension_names.data();
  }

  // Only append a timeline feature when the engine has not supplied either
  // spelling. Duplicating a feature already covered by Vulkan12Features is
  // invalid, and mutating the engine's shared pNext storage is unnecessary.
  bool UsePresentationTimeline(bool can_append) {
    for (auto* node = static_cast<const VkBaseInStructure*>(info.pNext); node != nullptr; node = node->pNext) {
      if (node->sType == VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES) {
        return reinterpret_cast<const VkPhysicalDeviceVulkan12Features*>(node)->timelineSemaphore == VK_TRUE;
      }
      if (node->sType == VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_TIMELINE_SEMAPHORE_FEATURES) {
        return reinterpret_cast<const VkPhysicalDeviceTimelineSemaphoreFeatures*>(node)->timelineSemaphore == VK_TRUE;
      }
    }
    if (!can_append) return false;
    additional_timeline.pNext = const_cast<void*>(info.pNext);
    additional_timeline.timelineSemaphore = VK_TRUE;
    info.pNext = &additional_timeline;
    return true;
  }

  // DXGI only signals Vulkan acquires. The native SDK also presents from
  // its own thread, so it needs a second queue isolated from the game.
  void ReservePresentationQueues(std::span<const VkQueueFamilyProperties> families,
                                 PresentationQueues reserve = PresentationQueues::PRESENT_AND_ACQUIRE) {
    for (size_t index = 0; index < queues.size(); ++index) {
      auto& queue = queues[index];
      if (queue.queueFamilyIndex >= families.size() || queue.flags != 0) continue;
      const auto& family = families[queue.queueFamilyIndex];
      if ((family.queueFlags & (VK_QUEUE_GRAPHICS_BIT | VK_QUEUE_COMPUTE_BIT))
              != (VK_QUEUE_GRAPHICS_BIT | VK_QUEUE_COMPUTE_BIT)
          || queue.queueCount == 0) continue;
      game_family = queue.queueFamilyIndex;
      if (reserve == PresentationQueues::NONE) break;
      const bool present = reserve == PresentationQueues::PRESENT_AND_ACQUIRE;
      const uint32_t required = (present ? 2u : 1u);
      if (family.queueCount < queue.queueCount + required) continue;
      if (present) {
        present_index = queue.queueCount;
      }
      queue.queueCount += required;
      acquire_index = queue.queueCount - 1;
      priorities[index].resize(queue.queueCount, 1.f);
      break;
    }
    for (size_t index = 0; index < queues.size(); ++index) queues[index].pQueuePriorities = priorities[index].data();
    info.queueCreateInfoCount = static_cast<uint32_t>(queues.size());
    info.pQueueCreateInfos = queues.data();
  }
};

struct DeviceDispatch {
  VkInstance instance = VK_NULL_HANDLE;
  VkPhysicalDevice physical = VK_NULL_HANDLE;
  VkDevice device = VK_NULL_HANDLE;
  PFN_vkGetInstanceProcAddr instance_proc = nullptr;
  PFN_vkGetDeviceProcAddr device_proc = nullptr;
  PFN_vkCreateSwapchainKHR create_swapchain = nullptr;
  PFN_vkDestroySwapchainKHR destroy_swapchain = nullptr;
  PFN_vkGetSwapchainImagesKHR get_images = nullptr;
  PFN_vkAcquireNextImageKHR acquire = nullptr;
  PFN_vkAcquireNextImage2KHR acquire2 = nullptr;
  PFN_vkQueuePresentKHR present = nullptr;
  PFN_vkQueueSubmit submit = nullptr;
  PFN_vkSetHdrMetadataEXT set_hdr = nullptr;
  PFN_vkGetDeviceQueue get_queue = nullptr;
  PFN_vkGetDeviceQueue2 get_queue2 = nullptr;
  PFN_vkDestroyDevice destroy_device = nullptr;
  VkQueue game_queue = VK_NULL_HANDLE;
  VkQueue present_queue = VK_NULL_HANDLE;
  VkQueue acquire_queue = VK_NULL_HANDLE;
  uint32_t queue_family = UINT32_MAX;
  uint32_t present_index = UINT32_MAX;
  uint32_t acquire_index = UINT32_MAX;
  std::vector<std::string> enabled_extensions;
  std::vector<std::string> missing_nr_extensions;
  DlaaDeviceAvailability dlaa = DlaaDeviceAvailability::NOT_REQUESTED;
  VkQueueFlags game_queue_flags = 0;
};

}  // namespace renodx::addons::dlss5::temporal::vulkan
