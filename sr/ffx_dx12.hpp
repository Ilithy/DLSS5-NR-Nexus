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
  ID3D12Resource* image;
  uint32_t type, format, width, height, depth, mips, flags, usage;
  uint32_t state;
};
struct DispatchInfo {
  Header header;
  ID3D12GraphicsCommandList* commands;
  Resource color, depth, motion, exposure, reactive, composition, output;
  Coordinates jitter, motion_scale;
  Dimensions render, upscale;
  bool sharpen;
  float sharpness, time_ms, pre_exposure;
  bool reset;
  float near_plane, far_plane, vertical_fov, meters;
  uint32_t flags;
};

using CreateFn = uint32_t (*)(void**, Header*, const void*);
using DispatchApiFn = uint32_t (*)(void**, const Header*);
using DestroyFn = uint32_t (*)(void**, const void*);
inline constexpr uint64_t CREATE_UPSCALE = 0x10000;
inline constexpr uint64_t DISPATCH_UPSCALE = 0x10001;
inline constexpr uint64_t BACKEND_DX12 = 2;
inline constexpr uint32_t RUNTIME_ERROR = 3;
inline constexpr uint32_t HDR = 1u << 0;
inline constexpr uint32_t DISPLAY_MOTION = 1u << 1;
inline constexpr uint32_t JITTERED_MOTION = 1u << 2;
inline constexpr uint32_t INVERTED_DEPTH = 1u << 3;
inline constexpr uint32_t AUTO_EXPOSURE = 1u << 5;
inline constexpr uint32_t DYNAMIC_RESOLUTION = 1u << 6;
inline constexpr uint32_t NONLINEAR_COLOR = 1u << 8;

struct Context {
  uintptr_t lifetime = 0;
  uintptr_t device = 0;
  uint32_t flags = 0;
  Dimensions max_render{}, max_output{};
  DispatchResult previous = DispatchResult::BYPASS;
};

inline ModuleHooks<> hooks;
using Key = std::pair<uint64_t, void*>;
inline renodx::utils::data::ParallelFlatHashMap<Key, Context, std::shared_mutex> contexts;
inline std::atomic_uintptr_t next_lifetime{1};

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
  if (result != 0 || scope.nested || !call.ready || context == nullptr || *context == nullptr
      || description == nullptr || description->type != CREATE_UPSCALE) {
    return result;
  }
  hooks.Count(&ProviderCounters::created);
  CreateInfo request;
  std::memcpy(&request, description, sizeof(request));
  if ((request.flags & NONLINEAR_COLOR) != 0) return result;
  auto* extension = request.header.next;
  for (size_t i = 0; extension != nullptr && i < 32; ++i, extension = extension->next) {
    if (extension->type != BACKEND_DX12) continue;
    Backend backend;
    std::memcpy(&backend, extension, sizeof(backend));
    auto* device = renodx::utils::directx::NativeIdentity(backend.device);
    if (device == nullptr) return result;
    // FFX has no public query for creation flags. Track creation even
    // while disabled so that a later toggle preserves the motion grid.
    const Context entry{.lifetime = next_lifetime.fetch_add(1, std::memory_order_relaxed),
                        .device = reinterpret_cast<uintptr_t>(device), .flags = request.flags,
                        .max_render = request.max_render, .max_output = request.max_output};
    uintptr_t retired = 0;
    try {
      contexts.lazy_emplace_l(Key{slot.generation, *context}, [&](auto& pair) {
        retired = std::exchange(pair.second, entry).lifetime;
      }, [&](const auto& construct) { construct(Key{slot.generation, *context}, entry); });
    } catch (...) {
      // The game still owns its successful creation and can run FSR.
      return result;
    }
    if (retired != 0) slot.retire(Source::FFX, retired);
    break;
  }
  return result;
}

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
  if (!call.ready || scope.nested || description == nullptr || description->type != DISPATCH_UPSCALE
      || context == nullptr || *context == nullptr) {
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
  // FidelityFX states are not D3D12 bit masks. Preserve the incoming state
  // of each binding even for non-default output and exposure states.
  const auto bind = [](const Resource& input, Dimensions region, ResourceDx12* output) {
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
    *output = {.resource = input.image, .state = state};
    return true;
  };
  const auto render = request.render;
  const auto output = (request.upscale.width == 0 && request.upscale.height == 0 ? entry.max_output : request.upscale);
  // FFX already supplies a signed current-to-previous multiplier in pixels
  // on the selected motion grid. There is no additional UV or Y inversion.
  FrameDx12 frame{.source = Source::FFX, .context = entry.lifetime, .command_list = request.commands,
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
  DispatchResult result = DispatchResult::BYPASS;
  Microsoft::WRL::ComPtr<IUnknown> device;
  if (requested && request.commands != nullptr && request.header.next == nullptr && request.flags == 0
      && render.width != 0 && render.height != 0 && render.width <= entry.max_render.width
      && render.height <= entry.max_render.height && output.width >= render.width && output.height >= render.height
      && output.width <= entry.max_output.width && output.height <= entry.max_output.height
      && std::isfinite(frame.jitter_x) && std::isfinite(frame.jitter_y)
      && std::isfinite(frame.mv_scale_x) && std::isfinite(frame.mv_scale_y)
      && frame.mv_scale_x != 0.f && frame.mv_scale_y != 0.f
      && std::isfinite(frame.pre_exposure) && frame.pre_exposure > 0.f
      && std::isfinite(frame.frame_time_ms) && frame.frame_time_ms >= 0.f
      && bind(request.color, render, &frame.color) && bind(request.depth, render, &frame.depth)
      && bind(request.motion, (frame.motion_low_res ? render : output), &frame.motion)
      && bind(request.output, output, &frame.output)
      && (frame.auto_exposure || request.exposure.image == nullptr || bind(request.exposure, {1, 1}, &frame.exposure))
      && SUCCEEDED(request.commands->GetDevice(IID_PPV_ARGS(&device)))
      && reinterpret_cast<uintptr_t>(renodx::utils::directx::NativeIdentity(device.Get())) == entry.device) {
    // A one-pixel dummy mask does not describe the render area. The FFX
    // composition mask has no equivalent input in DLSS SR.
    bind(request.reactive, render, &frame.bias);
    hooks.Count(&ProviderCounters::attempted);
    result = slot.dispatch(frame);
  } else if (requested) {
    hooks.Count(&ProviderCounters::invalid_input);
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
    if (entry.previous == DispatchResult::SUCCESS) slot.retire(Source::FFX, entry.lifetime);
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
    uintptr_t lifetime = 0;
    contexts.erase_if(Key{slot.generation, handle}, [&](const auto& pair) {
      lifetime = pair.second.lifetime;
      return true;
    });
    if (lifetime != 0) slot.retire(Source::FFX, lifetime);
  }
  return result;
}

}  // namespace internal

inline bool Install(HMODULE module, DispatchFn dispatch, RetireFn retire, EnabledFn requested) noexcept {
  return internal::hooks.Install(module, dispatch, retire, requested,
      {"ffxCreateContext", "ffxDispatch", "ffxDestroyContext"}, {}, []<size_t Index>() {
        return std::array{reinterpret_cast<void*>(&internal::Create<Index>),
                          reinterpret_cast<void*>(&internal::Dispatch<Index>),
                          reinterpret_cast<void*>(&internal::Destroy<Index>)};
      });
}

inline void Sweep() noexcept {
  internal::hooks.Sweep(&internal::contexts, Source::FFX, [](const auto& entry) {
    return std::pair{entry.first.first, entry.second.lifetime};
  });
}

inline void Uninstall() noexcept {
  internal::hooks.Uninstall();
  internal::contexts.clear();
}

}  // namespace renodx::addons::dlss5::sr::ffx
