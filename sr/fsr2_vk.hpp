/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

#include <windows.h>

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstring>
#include <shared_mutex>
#include <utility>

#include "../../utils/data.hpp"
#include "frame_vk.hpp"
#include "fsr2_abi.hpp"
#include "module_hooks.hpp"

namespace renodx::addons::dlss5::sr::fsr2::vk {

// Standalone FidelityFX-FSR2 v2.0.1 through v2.2.1, vk/ffx_fsr2_vk.h.
// The factory identifies a physical device and the backend's scratch
// allocation. ffxFsr2ContextCreate supplies the logical device separately.
struct Binding {
  VkPhysicalDevice physical = VK_NULL_HANDLE;
  PFN_vkGetDeviceProcAddr proc = nullptr;
  DispatchFnVk dispatch = nullptr;
};

namespace internal {

using InterfaceFn = int32_t (*)(abi::Interface*, void*, size_t, VkPhysicalDevice, PFN_vkGetDeviceProcAddr);
inline ModuleHooks<0, 1, DispatchFnVk> backends;
struct Backend {
  std::array<uintptr_t, 12> callbacks;
  size_t bytes;
  Binding binding;
  RetireFn retire;
};
using Key = std::pair<uint64_t, void*>;
inline utils::data::ParallelFlatHashMap<Key, Backend, std::shared_mutex> interfaces;

template <size_t Index>
int32_t GetInterface(abi::Interface* output, void* scratch, size_t bytes,
                     VkPhysicalDevice physical, PFN_vkGetDeviceProcAddr proc) {
  const auto call = backends.slots[Index].Enter();
  const auto original = reinterpret_cast<InterfaceFn>(call.slot.real[0]);
  if (original == nullptr) return abi::BACKEND_ERROR;
  const auto result = original(output, scratch, bytes, physical, proc);
  if (!call.ready || scratch == nullptr) return result;
  const Key key{call.slot.generation, scratch};
  interfaces.erase(key);
  if (result != 0 || output == nullptr || physical == VK_NULL_HANDLE || !bytes) return result;
  abi::Interface table;
  std::memcpy(&table, output, sizeof(table));
  if (table.scratch != scratch || table.bytes != bytes
      || std::ranges::find(table.callbacks, 0u) != table.callbacks.end()) {
    return result;
  }
  backends.Count(&ProviderCounters::created);
  try {
    interfaces.insert_or_assign(key, Backend{table.callbacks, bytes, {physical, proc, call.slot.dispatch}, call.slot.retire});
  } catch (...) {
    // The original interface remains usable without translation.
  }
  return result;
}

}  // namespace internal

inline bool Lookup(const abi::Creation& request, Binding* binding, RetireFn* retire, uint64_t* generation = nullptr) noexcept {
  if (request.device == nullptr || request.backend.scratch == nullptr) return false;
  bool matched = false;
  internal::interfaces.for_each([&](const auto& pair) {
    const auto& backend = pair.second;
    if (pair.first.second != request.backend.scratch || backend.bytes != request.backend.bytes
        || backend.callbacks != request.backend.callbacks) return;
    *binding = backend.binding;
    *retire = backend.retire;
    if (generation) *generation = pair.first.first;
    matched = true;
  });
  return matched;
}

inline bool MapFrame(const abi::Request& request, const abi::Parameters& values,
                     uintptr_t device, FrameVk* frame) noexcept {
  std::memcpy(&frame->command_buffer, request.bytes, sizeof(frame->command_buffer));
  frame->device = reinterpret_cast<VkDevice>(device);
  if (!frame->command_buffer || !frame->device || !frame->physical_device) return false;
  // The standalone backend leaves sampled images in COMPUTE_READ and the
  // output in UNORDERED_ACCESS. Only accept matching incoming layouts so
  // the common runtime restores exactly those final states.
  const auto bind = [&](size_t index, abi::Extent extent, ResourceVk* target, bool optional = false) {
    const auto image = request.Read(index);
    if (image.resource == nullptr) return optional;
    const bool output = index == 6;
    if (!image.mapping || image.type != 2 || image.depth != 1 || image.mips != 1 || image.flags != 0
        || image.width < extent.width || image.height < extent.height || image.state != (output ? 1u : 2u)
        || image.is_depth > 1 || (image.is_depth && index != 1)) {
      return false;
    }
    // ffxGetTextureResourceVK stores VkImageView in descriptorData. The
    // surface enum loses the exact depth format. DispatchVk checks ownership,
    // the view's image and range, and resolves its real VkFormat.
    *target = {.image = reinterpret_cast<VkImage>(image.resource),
               .view = reinterpret_cast<VkImageView>(image.mapping),
               .range = {.aspectMask = static_cast<VkImageAspectFlags>(image.is_depth ? VK_IMAGE_ASPECT_DEPTH_BIT : VK_IMAGE_ASPECT_COLOR_BIT),
                         .levelCount = 1, .layerCount = 1},
               .layout = output ? VK_IMAGE_LAYOUT_GENERAL : VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
               .width = image.width, .height = image.height};
    return true;
  };
  const abi::Extent display{frame->output_width, frame->output_height};
  return bind(0, values.render, &frame->color) && bind(1, values.render, &frame->depth)
      && bind(2, frame->motion_low_res ? values.render : display, &frame->motion)
      && bind(6, display, &frame->output)
      && (frame->auto_exposure || bind(3, {1, 1}, &frame->exposure, true))
      && bind(4, values.render, &frame->bias, true);
}

inline bool Install(HMODULE module, DispatchFnVk dispatch, RetireFn retire, EnabledFn requested) noexcept {
  // FidelityFX SDK's ffxGetInterfaceVK has a different signature and table.
  return internal::backends.Install(module, dispatch, retire, requested, {"ffxFsr2GetInterfaceVK"}, {},
      []<size_t Index>() { return std::array{reinterpret_cast<void*>(&internal::GetInterface<Index>)}; });
}

inline void Sweep() noexcept {
  internal::backends.Sweep(&internal::interfaces, Source::FFX,
      [](const auto& entry) { return std::pair{entry.first.first, uintptr_t{0}}; });
}

inline void Uninstall() noexcept {
  internal::backends.Uninstall();
  internal::interfaces.clear();
}

}  // namespace renodx::addons::dlss5::sr::fsr2::vk
