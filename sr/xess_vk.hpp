/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

#include <windows.h>
#include <vulkan/vulkan.h>

#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <shared_mutex>
#include <utility>

#include "../../utils/data.hpp"
#include "frame_vk.hpp"
#include "xess_common.hpp"

namespace renodx::addons::dlss5::sr::xess::vk {
namespace internal {
namespace sdk = sr::xess::internal;
using sdk::Configuration;
using sdk::Point;

// Public Intel XeSS-SR Vulkan x64 wire layout. Vulkan supplies a complete
// view description for each resource, not a pointer to an engine texture.
struct Image {
  VkImageView view;
  VkImage image;
  VkImageSubresourceRange range;
  VkFormat format;
  uint32_t width, height;
};
struct Execution {
  Image color, motion, depth, exposure, mask, output;
  float jitter_x, jitter_y, exposure_scale;
  uint32_t reset;
  Point render;
  Point color_base, motion_base, depth_base, mask_base, reserved, output_base;
};
static_assert(sizeof(Image) == 48 && offsetof(Image, format) == 36);
static_assert(sizeof(Execution) == 360 && offsetof(Execution, output) == 240
              && offsetof(Execution, reset) == 300 && offsetof(Execution, output_base) == 352);

inline ModuleHooks<7, 3, DispatchFnVk> hooks;
struct Context {
  HMODULE module;
  RetireFn retire;
  VkInstance instance;
  VkPhysicalDevice physical;
  VkDevice device;
  PFN_vkGetDeviceProcAddr proc;
  sdk::History history;
  bool initialized = false;
  bool active = false;
};
inline utils::data::ParallelFlatHashMap<uintptr_t, Context, std::shared_mutex> contexts;

inline void Destroyed(HMODULE module, uintptr_t key) noexcept {
  RetireFn retire = nullptr;
  contexts.erase_if(key, [&](const auto& pair) {
    if (pair.second.module != module) return false;
    if (pair.second.active) retire = pair.second.retire;
    return true;
  });
  if (retire) retire(Source::XESS, key);
}

template <size_t Index>
int32_t Create(VkInstance instance, VkPhysicalDevice physical, VkDevice device, void** context) noexcept {
  const auto call = hooks.slots[Index].Enter();
  const auto& slot = call.slot;
  const auto original = reinterpret_cast<int32_t (*)(VkInstance, VkPhysicalDevice, VkDevice, void**)>(slot.real[0]);
  if (!original) return sdk::ERROR_UNKNOWN;
  const ProviderCallScope scope;
  const auto result = original(instance, physical, device, context);
  if (!call.ready || scope.nested || result < 0 || !context || !*context || !instance || !physical || !device) return result;
  // XeSS doesn't take a proc table. Use the already loaded Vulkan loader,
  // without calling into a dispatch table obtained from another device.
  const auto loader = GetModuleHandleW(L"vulkan-1.dll");
  const auto proc = loader ? reinterpret_cast<PFN_vkGetDeviceProcAddr>(GetProcAddress(loader, "vkGetDeviceProcAddr")) : nullptr;
  const auto key = reinterpret_cast<uintptr_t>(*context);
  const Context entry{.module = slot.module, .retire = slot.retire, .instance = instance,
                      .physical = physical, .device = device, .proc = proc, .history = {.generation = slot.generation}};
  Context previous{};
  try {
    contexts.lazy_emplace_l(key, [&](auto& pair) { previous = std::exchange(pair.second, entry); },
                            [&](const auto& construct) { construct(key, entry); });
  } catch (...) {
    return result;
  }
  if (previous.active) previous.retire(Source::XESS, key);
  hooks.Count(&ProviderCounters::created);
  return result;
}

template <size_t Index>
int32_t Init(void* context, const Configuration* config) noexcept {
  const auto call = hooks.slots[Index].Enter();
  const auto& slot = call.slot;
  const auto original = reinterpret_cast<int32_t (*)(void*, const Configuration*)>(slot.real[1]);
  if (!original) return sdk::ERROR_UNKNOWN;
  const ProviderCallScope scope;
  const auto result = original(context, config);
  if (!call.ready || scope.nested || result < 0 || !context || !config) return result;
  sdk::History history{.generation = slot.generation};
  sdk::Describe(history, context, *config, slot.optional[6]);
  const auto key = reinterpret_cast<uintptr_t>(context);
  bool retired = false;
  contexts.modify_if(key, [&](auto& pair) {
    auto& entry = pair.second;
    if (entry.history.generation != slot.generation) return;
    retired = std::exchange(entry.active, false);
    entry.history = history;
    entry.initialized = true;
  });
  if (retired) slot.retire(Source::XESS, key);
  return result;
}

inline bool Map(const Execution& input, const sdk::Scales& scales, const sdk::History& history, FrameVk* frame) noexcept {
  const auto flags = history.flags;
  const bool automatic = (flags & sdk::AUTO_EXPOSURE) != 0;
  const bool textured = !automatic && (flags & sdk::EXPOSURE_TEXTURE) != 0;
  const bool masked = (flags & sdk::RESPONSIVE_MASK) != 0;
  const bool low = (flags & sdk::HIGH_RES_MOTION) == 0;
  const auto render = input.render;
  const auto output = history.output;
  if (!render.x || !render.y || render.x > output.x || render.y > output.y) return false;
  const auto bind = [&](const Image& image, Point base, Point extent, ResourceVk& target, bool write = false) {
    if (!image.view || !image.image || image.format == VK_FORMAT_UNDEFINED || !image.range.aspectMask
        || !image.range.levelCount || !image.range.layerCount || (!write && image.image == input.output.image)
        || base.x > image.width || extent.x > image.width - base.x
        || base.y > image.height || extent.y > image.height - base.y) return false;
    target = {.image = image.image, .view = image.view, .format = image.format, .range = image.range,
              .layout = write ? VK_IMAGE_LAYOUT_GENERAL : VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
              .width = image.width, .height = image.height, .x = base.x, .y = base.y};
    return true;
  };
  // The high-resolution XeSS path can omit depth. DLSS cannot reconstruct
  // that missing input, so leave the complete invocation with XeSS.
  if (!bind(input.color, input.color_base, render, frame->color)
      || !bind(input.motion, input.motion_base, low ? render : output, frame->motion)
      || !bind(input.depth, input.depth_base, render, frame->depth)
      || !bind(input.output, input.output_base, output, frame->output, true)
      || (textured && (input.exposure.width != 1 || input.exposure.height != 1
                      || !bind(input.exposure, {}, {1, 1}, frame->exposure)))
      || (masked && !bind(input.mask, input.mask_base, render, frame->bias))) return false;
  frame->render_width = render.x;
  frame->render_height = render.y;
  frame->output_width = output.x;
  frame->output_height = output.y;
  frame->jitter_x = input.jitter_x * scales.jitter_x;
  frame->jitter_y = input.jitter_y * scales.jitter_y;
  frame->mv_scale_x = scales.motion_x;
  frame->mv_scale_y = scales.motion_y;
  frame->exposure_scale = scales.Exposure(flags, input.exposure_scale);
  frame->game_mode = history.game_mode;
  frame->hdr = (flags & sdk::LDR_COLOR) == 0;
  frame->auto_exposure = automatic;
  frame->motion_low_res = low;
  frame->motion_jittered = (flags & sdk::JITTERED_MOTION) != 0;
  frame->depth_inverted = (flags & sdk::INVERTED_DEPTH) != 0;
  frame->dynamic_resolution = history.dynamic_resolution;
  frame->reset = input.reset != 0 || history.last != DispatchResult::SUCCESS;
  return std::isfinite(frame->jitter_x) && std::isfinite(frame->jitter_y)
      && std::isfinite(frame->mv_scale_x) && std::isfinite(frame->mv_scale_y)
      && std::isfinite(frame->exposure_scale) && frame->exposure_scale > 0.f && scales.multiplier > 0.f;
}

template <size_t Index>
int32_t Execute(void* context, VkCommandBuffer commands, const Execution* input) noexcept {
  const auto call = hooks.slots[Index].Enter();
  const auto& slot = call.slot;
  const auto original = reinterpret_cast<int32_t (*)(void*, VkCommandBuffer, const Execution*)>(slot.real[2]);
  if (!original) return sdk::ERROR_UNKNOWN;
  const ProviderCallScope scope;
  if (!call.ready || scope.nested) return original(context, commands, input);
  hooks.Count(&ProviderCounters::calls);
  const auto key = reinterpret_cast<uintptr_t>(context);
  Context entry{};
  if (!context || !input || !commands || !contexts.if_contains(key, [&](const auto& pair) { entry = pair.second; })
      || !entry.initialized || entry.history.generation != slot.generation) {
    hooks.Count(&ProviderCounters::unknown_context);
    hooks.Count(&ProviderCounters::forwarded);
    return original(context, commands, input);
  }
  const auto update = [&](DispatchResult result, bool active) {
    if (entry.history.last == result && entry.active == active) return;
    contexts.modify_if(key, [&](auto& pair) {
      if (pair.second.history.generation != slot.generation) return;
      pair.second.history.last = result;
      pair.second.active = active;
    });
  };
  const auto fallback = [&] {
    hooks.Count(&ProviderCounters::forwarded);
    if (entry.history.last == DispatchResult::BYPASS) return original(context, commands, input);
    auto restart = *input;
    restart.reset = 1;
    const auto result = original(context, commands, &restart);
    if (result < 0) {
      update(DispatchResult::FAILED, true);
    } else {
      // Keep a failed runtime session latched until re-init or Destroy.
      const bool retire = entry.history.last == DispatchResult::SUCCESS;
      update(DispatchResult::BYPASS, !retire);
      if (retire) slot.retire(Source::XESS, key);
    }
    return result;
  };
  if (!slot.enabled()) return fallback();
  sdk::Scales scales;
  if (!scales.Read(context, slot.optional.data(), entry.history.flags, input->render, entry.history.output)) {
    hooks.Count(&ProviderCounters::unknown_context);
    return fallback();
  }
  FrameVk frame{.source = Source::XESS, .context = key, .command_buffer = commands, .device = entry.device,
                .physical_device = entry.physical, .instance = entry.instance, .get_device_proc_addr = entry.proc};
  if (!Map(*input, scales, entry.history, &frame)) {
    hooks.Count(&ProviderCounters::invalid_input);
    return fallback();
  }
  hooks.Count(&ProviderCounters::attempted);
  const auto result = slot.dispatch(frame);
  if (result == DispatchResult::BYPASS) {
    // The runtime may have allocated a session before declining this
    // first frame. Its owner still receives the re-init/Destroy event.
    if (entry.history.last == DispatchResult::BYPASS) update(result, true);
    return fallback();
  }
  update(result, true);
  hooks.Count(result == DispatchResult::SUCCESS ? &ProviderCounters::replaced : &ProviderCounters::failed);
  return result == DispatchResult::SUCCESS ? 0 : sdk::ERROR_UNKNOWN;
}
}  // namespace internal

inline bool Install(HMODULE module, DispatchFnVk dispatch, RetireFn retire, EnabledFn requested) noexcept {
  namespace shared = sr::xess::internal::destruction;
  if (!module || !dispatch || !retire || !GetProcAddress(module, "xessVKCreateContext")
      || !GetProcAddress(module, "xessVKInit") || !GetProcAddress(module, "xessVKExecute")
      || !shared::Install(shared::Backend::VULKAN, module, internal::Destroyed, requested)) return false;
  return internal::hooks.Install(module, dispatch, retire, requested,
      {"xessVKCreateContext", "xessVKInit", "xessVKExecute"}, sr::xess::internal::QUERIES,
      []<size_t Index>() {
        return std::array{reinterpret_cast<void*>(&internal::Create<Index>),
                          reinterpret_cast<void*>(&internal::Init<Index>),
                          reinterpret_cast<void*>(&internal::Execute<Index>)};
      });
}

inline void Sweep() noexcept {
  sr::xess::internal::destruction::hooks.Sweep();
  internal::hooks.Sweep(&internal::contexts, Source::XESS, [](const auto& entry) {
    return std::pair{entry.second.history.generation, entry.second.active ? entry.first : uintptr_t{0}};
  });
}

inline void Uninstall() noexcept {
  internal::hooks.Uninstall();
  namespace shared = sr::xess::internal::destruction;
  shared::Uninstall(shared::Backend::VULKAN);
  internal::contexts.clear();
}
}  // namespace renodx::addons::dlss5::sr::xess::vk
