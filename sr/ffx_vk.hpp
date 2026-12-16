/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

#include <cstddef>
#include <cstdint>

#include "frame_vk.hpp"

namespace renodx::addons::dlss5::sr::ffx::internal {

// Both backends share the public FFX exports and the same Detours slot.
struct Dispatchers {
  DispatchFn dx12;
  DispatchFnVk vk;
  RetireFn retire_vk;

  Dispatchers(DispatchFn dispatch, DispatchFnVk dispatch_vk = nullptr, RetireFn release_vk = nullptr) noexcept
      : dx12(dispatch), vk(dispatch_vk), retire_vk(release_vk) {}
  bool operator==(std::nullptr_t) const noexcept { return dx12 == nullptr; }
  DispatchResult operator()(const FrameDx12& frame) const noexcept { return dx12(frame); }
  DispatchResult operator()(const FrameVk& frame) const noexcept { return vk(frame); }
};

// Payload following ffxCreateBackendVKDesc::header. FFX does not expose
// the instance, and its device proc resolver may be null.
struct DevicesVk {
  VkDevice device;
  VkPhysicalDevice physical_device;
  PFN_vkGetDeviceProcAddr get_device_proc_addr;
};

inline constexpr uint32_t USAGE_UAV = 1u << 1;
inline constexpr uint32_t USAGE_DEPTH = 1u << 2;
inline constexpr uint32_t USAGE_STENCIL = 1u << 5;

inline VkFormat ImageFormat(uint32_t format, uint32_t usage) noexcept {
  // The FFX surface format alone cannot distinguish a sampled R32 texture
  // from D32 or D32S8. The Vulkan import helper preserves both usage bits.
  const bool stencil = (usage & USAGE_STENCIL) != 0;
  if ((usage & USAGE_DEPTH) != 0) {
    switch (format) {
      case 8: return stencil ? VK_FORMAT_D24_UNORM_S8_UINT : VK_FORMAT_X8_D24_UNORM_PACK32;
      case 23: return stencil ? VK_FORMAT_D16_UNORM_S8_UINT : VK_FORMAT_D16_UNORM;
      case 28: return stencil ? VK_FORMAT_D32_SFLOAT_S8_UINT : VK_FORMAT_D32_SFLOAT;
      default: return VK_FORMAT_UNDEFINED;
    }
  }
  if (stencil) return VK_FORMAT_UNDEFINED;
  switch (format) {
    case 3: return VK_FORMAT_R32G32B32A32_SFLOAT;
    case 4: return VK_FORMAT_R16G16B16A16_SFLOAT;
    case 6: return VK_FORMAT_R32G32_SFLOAT;
    case 10: return VK_FORMAT_R8G8B8A8_UNORM;
    case 11: return VK_FORMAT_R8G8B8A8_SNORM;
    case 12: return VK_FORMAT_R8G8B8A8_SRGB;
    case 14: return VK_FORMAT_B8G8R8A8_UNORM;
    case 15: return VK_FORMAT_B8G8R8A8_SRGB;
    case 16: return VK_FORMAT_B10G11R11_UFLOAT_PACK32;
    case 17: return VK_FORMAT_A2B10G10R10_UNORM_PACK32;
    case 18: return VK_FORMAT_R16G16_SFLOAT;
    case 21: return VK_FORMAT_R16_SFLOAT;
    case 23: return VK_FORMAT_R16_UNORM;
    case 24: return VK_FORMAT_R16_SNORM;
    case 25: return VK_FORMAT_R8_UNORM;
    case 26: return VK_FORMAT_R8G8_UNORM;
    case 28: return VK_FORMAT_R32_SFLOAT;
    default: return VK_FORMAT_UNDEFINED;
  }
}

inline VkImageLayout ImageLayout(uint32_t state) noexcept {
  // Match the incoming layout used by the FFX Vulkan backend. In particular
  // GENERIC_READ (COPY_SRC | COMPUTE_READ) uses GENERAL.
  switch (state) {
    case 1:
    case 2:
    case 20: return VK_IMAGE_LAYOUT_GENERAL;
    case 4:
    case 8:
    case 12: return VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    case 16: return VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
    case 32: return VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
    case 128: return VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;
    case 256: return VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
    case 512: return VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;
    default: return VK_IMAGE_LAYOUT_UNDEFINED;
  }
}

inline bool Bind(const auto& input, const auto& region, ResourceVk* output) noexcept {
  // A 2D import holds the VkImage itself, the layer count in depth, and
  // no view, offset or selected mip. A mip count of zero denotes a full
  // chain, whose base level is still the one sampled by the upscaler.
  constexpr uint32_t supported_usage = 1u | USAGE_UAV | USAGE_DEPTH | USAGE_STENCIL;
  constexpr uint32_t aliasable = 1u;
  if (input.image == nullptr || input.type != 2 || input.depth != 1
      || input.width < region.width || input.height < region.height
      || (input.flags & ~aliasable) != 0 || (input.usage & ~supported_usage) != 0) {
    return false;
  }
  const auto format = ImageFormat(input.format, input.usage);
  const auto layout = ImageLayout(input.state);
  const bool depth = (input.usage & USAGE_DEPTH) != 0;
  if (format == VK_FORMAT_UNDEFINED || layout == VK_IMAGE_LAYOUT_UNDEFINED
      || (depth && layout == VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL)
      || (!depth && layout == VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL)) {
    return false;
  }
  *output = {.image = reinterpret_cast<VkImage>(input.image), .format = format,
             .range = {.aspectMask = static_cast<VkImageAspectFlags>(depth ? VK_IMAGE_ASPECT_DEPTH_BIT : VK_IMAGE_ASPECT_COLOR_BIT),
                       .levelCount = 1, .layerCount = 1},
             .layout = layout, .width = input.width, .height = input.height};
  return true;
}

}  // namespace renodx::addons::dlss5::sr::ffx::internal
