/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

#ifndef VK_NO_PROTOTYPES
#define VK_NO_PROTOTYPES
#endif
#ifndef VK_USE_PLATFORM_WIN32_KHR
#define VK_USE_PLATFORM_WIN32_KHR
#endif
#include <vulkan/vulkan.h>

#include <cstdint>

#include "frame_dx12.hpp"

namespace renodx::addons::dlss5::sr {

// Borrowed during dispatch. FFX can supply just the image. Any view created
// for NGX must survive recording, submission and GPU completion.
struct ResourceVk {
  VkImage image = VK_NULL_HANDLE;
  VkImageView view = VK_NULL_HANDLE;
  VkFormat format = VK_FORMAT_UNDEFINED;
  VkImageSubresourceRange range{};
  VkImageLayout layout = VK_IMAGE_LAYOUT_UNDEFINED;
  uint32_t width = 0;
  uint32_t height = 0;
  uint32_t x = 0;
  uint32_t y = 0;
};

struct FrameVk {
  Source source = Source::NATIVE;
  uintptr_t context = 0;
  VkCommandBuffer command_buffer = VK_NULL_HANDLE;
  VkDevice device = VK_NULL_HANDLE;
  VkPhysicalDevice physical_device = VK_NULL_HANDLE;
  VkInstance instance = VK_NULL_HANDLE;
  PFN_vkGetDeviceProcAddr get_device_proc_addr = nullptr;
  ResourceVk color;
  ResourceVk motion;
  ResourceVk depth;
  ResourceVk exposure;
  ResourceVk bias;
  ResourceVk output;
  uint32_t render_width = 0;
  uint32_t render_height = 0;
  uint32_t output_width = 0;
  uint32_t output_height = 0;
  // Jitter in render pixels. Signed motion multipliers convert the game's
  // vectors to current-to-previous pixel offsets on the motion grid.
  float jitter_x = 0.f;
  float jitter_y = 0.f;
  float mv_scale_x = 1.f;
  float mv_scale_y = 1.f;
  float pre_exposure = 1.f;
  float exposure_scale = 1.f;
  float frame_time_ms = 0.f;
  int quality = -1;  // NGX PerfQuality, or infer from the render/output ratio.
  bool hdr = false;
  bool auto_exposure = false;
  bool motion_low_res = true;
  bool motion_jittered = false;
  bool depth_inverted = false;
  bool dynamic_resolution = false;
  bool reset = false;
};

using DispatchFnVk = DispatchResult (*)(const FrameVk&) noexcept;

}  // namespace renodx::addons::dlss5::sr
