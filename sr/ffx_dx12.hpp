/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

#include <windows.h>
#include <d3d12.h>
#include <wrl/client.h>

#include <array>
#include <atomic>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <shared_mutex>
#include <utility>

#include "../../utils/data.hpp"
#include "../../utils/directx.hpp"
#if __has_include(<vulkan/vulkan.h>)
#include "ffx_vk.hpp"
#endif
#include "frame_dx12.hpp"
#include "module_hooks.hpp"

namespace renodx::addons::dlss5::sr::ffx {
namespace internal {

// The public FidelityFX headers declare dllexport. Keep the add-on's own
// exports unchanged and check the wire layout against those headers in tests.
struct Header {
  uint64_t type;
  Header* next;
};
struct Dimensions {
  uint32_t width, height;
};
struct Coordinates {
  float x, y;
};
struct Backend {
  Header header;
  ID3D12Device* device;
};
struct CreateInfo {
  Header header;
  uint32_t flags;
  Dimensions max_render, max_output;
  void (*message)(uint32_t, const wchar_t*);
};
struct Resource {
  void* image;
  uint32_t type, format, width, height, depth, mips, flags, usage;
  uint32_t state;
};
struct DispatchInfo {
  Header header;
  void* commands;
  Resource color, depth, motion, exposure, reactive, composition, output;
  Coordinates jitter, motion_scale;
  Dimensions render, upscale;
  bool sharpen;
  float sharpness, time_ms, pre_exposure;
  bool reset;
  float near_plane, far_plane, vertical_fov, meters;
  uint32_t flags;
};

struct FrameCallbacks {
  void (*created)(HMODULE, uint64_t, void*, const Header*);
  bool (*prepare)(uint64_t, void*, const Header*);
  void (*destroyed)(uint64_t, void*);
};
inline std::atomic<const FrameCallbacks*> frame_callbacks = nullptr;

using CreateFn = uint32_t (*)(void**, Header*, const void*);
using DispatchApiFn = uint32_t (*)(void**, const Header*);
using DestroyFn = uint32_t (*)(void**, const void*);
inline constexpr uint64_t CREATE_UPSCALE = 0x10000;
inline constexpr uint64_t DISPATCH_UPSCALE = 0x10001;
inline constexpr uint64_t BACKEND_DX12 = 2;
inline constexpr uint64_t BACKEND_VK = 3;
// SDK 2.4 adds the API ID to Vulkan backend headers. The payload is
// unchanged. Other backend IDs need their own device contract.
inline constexpr uint64_t BACKEND_VK_2_4 = 0x01000003;
inline constexpr uint32_t RUNTIME_ERROR = 3;
inline constexpr uint32_t HDR = 1u << 0;
inline constexpr uint32_t DISPLAY_MOTION = 1u << 1;
inline constexpr uint32_t JITTERED_MOTION = 1u << 2;
inline constexpr uint32_t INVERTED_DEPTH = 1u << 3;
inline constexpr uint32_t AUTO_EXPOSURE = 1u << 5;
inline constexpr uint32_t DYNAMIC_RESOLUTION = 1u << 6;
inline constexpr uint32_t NONLINEAR_COLOR = 1u << 8;
inline constexpr uint32_t DEBUG_VISUALIZATION = 1u << 9;

struct Context {
  uintptr_t lifetime = 0;
  uintptr_t device = 0;
#if __has_include(<vulkan/vulkan.h>)
  DevicesVk vk{};
#endif
  RetireFn retire = nullptr;
  uint32_t flags = 0;
  Dimensions max_render{}, max_output{};
  DispatchResult previous = DispatchResult::BYPASS;

  void Retire() const noexcept {
    if (retire != nullptr) retire(Source::FFX, lifetime);
  }
};

#if !__has_include(<vulkan/vulkan.h>)
using Dispatchers = DispatchFn;
#endif
inline ModuleHooks<0, 3, Dispatchers> hooks;
using Key = std::pair<uint64_t, void*>;
inline renodx::utils::data::ParallelFlatHashMap<Key, Context, std::shared_mutex> contexts;

inline void Forget(const Key& key) {
  Context retired;
  contexts.erase_if(key, [&](const auto& pair) {
    retired = pair.second;
    return true;
  });
  retired.Retire();
}

inline bool IdentifyBackend(const auto& slot, const Header* extension, Context* entry) noexcept {
  const Header* selected = nullptr;
  for (size_t i = 0; extension != nullptr && i < 32; ++i, extension = extension->next) {
    if (extension->type != BACKEND_DX12 && extension->type != BACKEND_VK && extension->type != BACKEND_VK_2_4) continue;
    if (selected != nullptr) return false;
    selected = extension;
  }
  if (extension != nullptr || selected == nullptr) return false;
  if (selected->type == BACKEND_DX12) {
    Backend backend;
    std::memcpy(&backend, selected, sizeof(backend));
    entry->device = reinterpret_cast<uintptr_t>(renodx::utils::directx::NativeIdentity(backend.device));
    entry->retire = slot.retire;
    return entry->device != 0;
  }
#if __has_include(<vulkan/vulkan.h>)
  if (slot.dispatch.vk != nullptr && slot.dispatch.retire_vk != nullptr) {
    std::memcpy(&entry->vk, selected + 1, sizeof(entry->vk));
    entry->retire = slot.dispatch.retire_vk;
    return entry->vk.device != VK_NULL_HANDLE && entry->vk.physical_device != VK_NULL_HANDLE;
  }
#endif
  return false;
}

template <size_t Index>
uint32_t Create(void** context, Header* description, const void* allocator) {
  const auto call = hooks.slots[Index].Enter();
  const auto& slot = call.slot;
  const auto original = reinterpret_cast<CreateFn>(slot.real[0]);
  if (original == nullptr) return RUNTIME_ERROR;
  const ProviderCallScope scope;
#if defined(NR_NEXUS_DEV_CONTROL)
  if (call.ready && !scope.nested && description != nullptr) {
    hooks.Count(&ProviderCounters::seen_create);
    hooks.counters.last_create_type.store(description->type, std::memory_order_relaxed);
  }
#endif
  const auto result = original(context, description, allocator);
  if (result != 0 || scope.nested || !call.ready || !context || !*context || !description) return result;
  if (description->type != CREATE_UPSCALE) {
    if (const auto* fg = frame_callbacks.load()) fg->created(slot.module, slot.generation, *context, description);
    return result;
  }
  hooks.Count(&ProviderCounters::created);
  CreateInfo request;
  std::memcpy(&request, description, sizeof(request));
  const Key key{slot.generation, *context};
  Context entry{.flags = request.flags, .max_render = request.max_render, .max_output = request.max_output};
  if ((request.flags & (NONLINEAR_COLOR | DEBUG_VISUALIZATION)) != 0 || !IdentifyBackend(slot, request.header.next, &entry)) {
    Forget(key);
    return result;
  }
  // FFX has no public query for creation flags. Track creation even
  // while disabled so that a later toggle preserves the motion grid.
  entry.lifetime = next_ffx_lifetime.fetch_add(1, std::memory_order_relaxed);
  Context retired;
  try {
    contexts.lazy_emplace_l(key, [&](auto& pair) {
      retired = std::exchange(pair.second, entry);
    }, [&](const auto& construct) { construct(key, entry); });
  } catch (...) {
    // The game still owns its successful creation and can run FSR.
    return result;
  }
  retired.Retire();
  return result;
}

// FidelityFX states are not D3D12 bit masks. Preserve the incoming state
// of each binding even for non-default output and exposure states.
inline bool Bind(const Resource& input, Dimensions region, ResourceDx12* output) noexcept {
  if (input.image == nullptr || input.type != 2 || input.width < region.width || input.height < region.height) {
    return false;
  }
  D3D12_RESOURCE_STATES state;
  switch (input.state) {
    case 1:  // COMMON
    case 128:  // PRESENT
      state = D3D12_RESOURCE_STATE_COMMON;
      break;
    case 2: state = D3D12_RESOURCE_STATE_UNORDERED_ACCESS; break;
    case 4: state = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE; break;
    case 8: state = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE; break;
    case 12: state = D3D12_RESOURCE_STATE_ALL_SHADER_RESOURCE; break;
    case 16: state = D3D12_RESOURCE_STATE_COPY_SOURCE; break;
    case 20: state = D3D12_RESOURCE_STATE_GENERIC_READ; break;
    case 32: state = D3D12_RESOURCE_STATE_COPY_DEST; break;
    case 256: state = D3D12_RESOURCE_STATE_RENDER_TARGET; break;
    default: return false;
  }
  *output = {.resource = static_cast<ID3D12Resource*>(input.image), .state = state};
  return true;
}

template <typename Frame>
bool Describe(const Context& entry, const DispatchInfo& request, Frame* frame) noexcept {
  const auto render = request.render;
  const auto output = (request.upscale.width == 0 && request.upscale.height == 0 ? entry.max_output : request.upscale);
  // FFX already supplies a signed current-to-previous multiplier in pixels
  // on the selected motion grid. There is no additional UV or Y inversion.
  *frame = {.source = Source::FFX, .context = entry.lifetime,
            .render_width = render.width, .render_height = render.height,
            .output_width = output.width, .output_height = output.height,
            .jitter_x = request.jitter.x, .jitter_y = request.jitter.y,
            .mv_scale_x = request.motion_scale.x, .mv_scale_y = request.motion_scale.y,
            .pre_exposure = (request.pre_exposure == 0.f ? 1.f : request.pre_exposure),
            .frame_time_ms = request.time_ms, .hdr = (entry.flags & HDR) != 0,
            .auto_exposure = (entry.flags & AUTO_EXPOSURE) != 0,
            .motion_low_res = (entry.flags & DISPLAY_MOTION) == 0,
            .motion_jittered = (entry.flags & JITTERED_MOTION) != 0,
            .depth_inverted = (entry.flags & INVERTED_DEPTH) != 0,
            .dynamic_resolution = (entry.flags & DYNAMIC_RESOLUTION) != 0,
            .reset = request.reset || entry.previous != DispatchResult::SUCCESS};
  const bool valid = request.commands != nullptr && request.header.next == nullptr && request.flags == 0
      && render.width != 0 && render.height != 0 && render.width <= entry.max_render.width
      && render.height <= entry.max_render.height && output.width >= render.width && output.height >= render.height
      && output.width <= entry.max_output.width && output.height <= entry.max_output.height
      && std::isfinite(frame->jitter_x) && std::isfinite(frame->jitter_y)
      && std::isfinite(frame->mv_scale_x) && std::isfinite(frame->mv_scale_y)
      && frame->mv_scale_x != 0.f && frame->mv_scale_y != 0.f
      && std::isfinite(frame->pre_exposure) && frame->pre_exposure > 0.f
      && std::isfinite(frame->frame_time_ms) && frame->frame_time_ms >= 0.f
      && Bind(request.color, render, &frame->color) && Bind(request.depth, render, &frame->depth)
      && Bind(request.motion, (frame->motion_low_res ? render : output), &frame->motion)
      && Bind(request.output, output, &frame->output)
      && (frame->auto_exposure || request.exposure.image == nullptr || Bind(request.exposure, Dimensions{1, 1}, &frame->exposure));
  if (!valid) return false;
  // A one-pixel dummy mask does not describe the render area. The FFX
  // composition mask has no equivalent input in DLSS SR.
  Bind(request.reactive, render, &frame->bias);
  return true;
}

inline bool MapFrame(const Context& entry, const DispatchInfo& request, FrameDx12* frame) noexcept {
  if (!Describe(entry, request, frame)) return false;
  frame->command_list = static_cast<ID3D12GraphicsCommandList*>(request.commands);
  Microsoft::WRL::ComPtr<IUnknown> device;
  return SUCCEEDED(frame->command_list->GetDevice(IID_PPV_ARGS(&device)))
      && reinterpret_cast<uintptr_t>(renodx::utils::directx::NativeIdentity(device.Get())) == entry.device;
}

#if __has_include(<vulkan/vulkan.h>)
inline bool MapFrame(const Context& entry, const DispatchInfo& request, FrameVk* frame) noexcept {
  if ((request.output.usage & USAGE_UAV) == 0 || !Describe(entry, request, frame)) return false;
  frame->command_buffer = static_cast<VkCommandBuffer>(request.commands);
  frame->device = entry.vk.device;
  frame->physical_device = entry.vk.physical_device;
  frame->get_device_proc_addr = entry.vk.get_device_proc_addr;
  return true;
}
#endif

template <size_t Index>
uint32_t Dispatch(void** context, const Header* description) {
  const auto call = hooks.slots[Index].Enter();
  const auto& slot = call.slot;
  const auto original = reinterpret_cast<DispatchApiFn>(slot.real[1]);
  if (original == nullptr) return RUNTIME_ERROR;
  const ProviderCallScope scope;
#if defined(NR_NEXUS_DEV_CONTROL)
  if (call.ready && !scope.nested && description != nullptr) {
    hooks.Count(&ProviderCounters::seen_dispatch);
    hooks.counters.last_dispatch_type.store(description->type, std::memory_order_relaxed);
  }
#endif
  if (!call.ready || scope.nested || !description || !context || !*context) return original(context, description);
  if (description->type != DISPATCH_UPSCALE) {
    if (const auto* fg = frame_callbacks.load(); fg && fg->prepare(slot.generation, *context, description)) return 0;
    return original(context, description);
  }
  hooks.Count(&ProviderCounters::calls);
  const auto forward = [&](const Header* input) {
    hooks.Count(&ProviderCounters::forwarded);
    return original(context, input);
  };
  const Key key{slot.generation, *context};
  Context entry;
  if (!contexts.if_contains(key, [&](const auto& pair) { entry = pair.second; })) {
    hooks.Count(&ProviderCounters::unknown_context);
    return forward(description);
  }
  const bool requested = slot.enabled();
  if (!requested && entry.previous == DispatchResult::BYPASS) return forward(description);

  DispatchInfo request;
  std::memcpy(&request, description, sizeof(request));
  DispatchResult result = DispatchResult::BYPASS;
  if (requested) {
    const auto evaluate = [&](auto frame) {
      if (!MapFrame(entry, request, &frame)) {
        hooks.Count(&ProviderCounters::invalid_input);
        return;
      }
      hooks.Count(&ProviderCounters::attempted);
      result = slot.dispatch(frame);
    };
#if __has_include(<vulkan/vulkan.h>)
    if (entry.vk.device != VK_NULL_HANDLE) {
      evaluate(FrameVk{});
    } else
#endif
    {
      evaluate(FrameDx12{});
    }
  }
  uint32_t status = (result == DispatchResult::FAILED ? RUNTIME_ERROR : 0);
  if (result == DispatchResult::BYPASS) {
    if (entry.previous == DispatchResult::BYPASS) return forward(description);
    // FSR did not see the intervening frames. Reset its history on the
    // first return, without changing caller-owned descriptor storage.
    request.reset = true;
    status = forward(&request.header);
    if (status != 0) return status;
    // An NGX failure is latched by the runtime until teardown or a settings
    // change. The reset above repairs FSR history without clearing that latch.
    if (entry.previous == DispatchResult::SUCCESS) entry.Retire();
  } else {
    hooks.Count(result == DispatchResult::SUCCESS ? &ProviderCounters::replaced : &ProviderCounters::failed);
  }
  if (entry.previous != result) {
    contexts.modify_if(key, [&](auto& pair) {
      if (pair.second.lifetime == entry.lifetime) pair.second.previous = result;
    });
  }
  return status;
}

template <size_t Index>
uint32_t Destroy(void** context, const void* allocator) {
  const auto call = hooks.slots[Index].Enter();
  const auto& slot = call.slot;
  const auto original = reinterpret_cast<DestroyFn>(slot.real[2]);
  if (original == nullptr) return RUNTIME_ERROR;
  const ProviderCallScope scope;
  const auto handle = (context != nullptr ? *context : nullptr);
  const auto result = original(context, allocator);
  if (result == 0 && call.ready && !scope.nested && handle != nullptr) {
    if (const auto* fg = frame_callbacks.load()) fg->destroyed(slot.generation, handle);
    Forget(Key{slot.generation, handle});
  }
  return result;
}

}  // namespace internal

inline bool Install(HMODULE module, internal::Dispatchers dispatch, RetireFn retire, EnabledFn requested) noexcept {
  return internal::hooks.Install(module, dispatch, retire, requested,
      {"ffxCreateContext", "ffxDispatch", "ffxDestroyContext"}, {}, []<size_t Index>() {
        return std::array{reinterpret_cast<void*>(&internal::Create<Index>),
                          reinterpret_cast<void*>(&internal::Dispatch<Index>),
                          reinterpret_cast<void*>(&internal::Destroy<Index>)};
      });
}

#if __has_include(<vulkan/vulkan.h>)
inline bool Install(HMODULE module, DispatchFn dispatch, RetireFn retire, EnabledFn requested,
                    DispatchFnVk dispatch_vk, RetireFn retire_vk) noexcept {
  return Install(module, internal::Dispatchers{dispatch, dispatch_vk, retire_vk}, retire, requested);
}
#endif

inline void Sweep() noexcept {
  internal::hooks.Sweep(&internal::contexts, Source::FFX, [](const auto& entry) {
    return std::pair{entry.first.first, entry.second.lifetime};
  }, [](const auto& entry) { return entry.second.retire; });
}

inline void Uninstall() noexcept {
  internal::hooks.Uninstall();
  internal::contexts.clear();
}

}  // namespace renodx::addons::dlss5::sr::ffx
