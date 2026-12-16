/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

#include <windows.h>
#include <d3d11.h>
#include <wrl/client.h>

#include <array>
#include <atomic>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <shared_mutex>
#include <type_traits>
#include <utility>

#include "../../utils/data.hpp"
#include "../../utils/directx.hpp"
#include "frame_dx11.hpp"
#include "fsr3_abi.hpp"
#include "module_hooks.hpp"
#include "provider_resolution.hpp"

namespace renodx::addons::dlss5::sr::fsr3::dx11 {
namespace internal {

using Key = std::pair<uint64_t, void*>;
using InterfaceFn = int32_t (*)(void*, void*, void*, size_t, uint32_t);
using SdkVersionFn = uint32_t (*)(void*);
using EffectVersionFn = uint32_t (*)();
using DestroyFn = int32_t (*)(void*);
struct Backend {
  uint32_t sdk;
  std::array<std::byte, sizeof(abi::Interface::callbacks)> callbacks;
};
inline ModuleHooks<0, 1, DispatchFnDx11> backends;
inline utils::data::ParallelFlatHashMap<Key, Backend, std::shared_mutex> interfaces;

template <size_t Index>
int32_t GetInterface(void* output, void* device, void* scratch, size_t bytes, uint32_t count) {
  const auto call = backends.slots[Index].Enter();
  const auto original = reinterpret_cast<InterfaceFn>(call.slot.real[0]);
  if (original == nullptr) return abi::BACKEND_ERROR;
  const auto result = original(output, device, scratch, bytes, count);
  if (!call.ready || result != 0 || output == nullptr || device == nullptr) return result;
  // Only the factory result can supply a version callback. Never invoke a
  // callback taken from an engine's arbitrary context descriptor.
  SdkVersionFn version;
  std::memcpy(&version, output, sizeof(version));
  if (!version) return result;
  Backend backend{.sdk = version(output)};
  const auto capture = [&](const auto* table) {
    if (table->device != device) return false;
    std::memcpy(backend.callbacks.data(), &table->callbacks, sizeof(table->callbacks));
    return true;
  };
  if (backend.sdk == abi::SDK_1_0_1) {
    if (!capture(static_cast<const abi::LegacyInterface*>(output))) return result;
  } else if (backend.sdk == abi::SDK_1_1_2 || backend.sdk == abi::SDK_1_1_4) {
    if (!capture(static_cast<const abi::Interface*>(output))) return result;
  } else {
    return result;
  }
  try {
    interfaces.insert_or_assign(Key{call.slot.generation, device}, backend);
    backends.Count(&ProviderCounters::created);
  } catch (...) {
    // The original API succeeded. Leave the untracked backend with FSR.
  }
  return result;
}

struct Context {
  provider_resolution::Factory factory{};
  uintptr_t lifetime = 0;
  ID3D11DeviceContext* immediate = nullptr;
  ID3D11DeviceContext* native = nullptr;
  uint32_t flags = 0;
  uint32_t sdk = 0;
  abi::Extent max_render{}, max_upscale{};
  DispatchResult previous = DispatchResult::BYPASS;
};

inline bool MatchBackend(const auto& request, Context* entry) noexcept {
  // FFX may use non-COM handles. Require the device and the callback table
  // returned by an observed DX11 factory, including across separate DLLs.
  bool matched = false;
  interfaces.for_each([&](const auto& pair) {
    const auto& backend = pair.second;
    if (backend.sdk == entry->sdk && pair.first.second == request.device
        && std::memcmp(backend.callbacks.data(), &request.callbacks, sizeof(request.callbacks)) == 0) {
      entry->factory.generation = pair.first.first;
      matched = true;
    }
  });
  if (!matched) return false;
  Microsoft::WRL::ComPtr<ID3D11DeviceContext> immediate;
  static_cast<ID3D11Device*>(request.device)->GetImmediateContext(&immediate);
  if (!immediate) return false;
  // Borrow only the addresses. Compare before touching a command handle,
  // accepting either face when ReShade wraps this device's immediate context.
  entry->immediate = immediate.Get();
  entry->native = immediate.Get();
  utils::directx::NativeFromReShadeProxy(&entry->native);
  return true;
}

template <typename Request>
bool MapFrame(const Context& entry, const Request& request, FrameDx11* frame) noexcept {
  if (request.commands != entry.immediate && request.commands != entry.native) return false;
  const auto& values = request.values;
  const auto render = values.render;
  // SDK 1.1.x's combined wrapper leaves its internal upscaleSize zero.
  auto output = entry.max_upscale;
  if constexpr (std::is_same_v<Request, abi::UpscalerDispatch>) {
    // These are caller-owned outputs, not optional inputs to DLSS.
    if (request.dilated_depth.resource || request.dilated_motion.resource || request.reconstructed_depth.resource) return false;
    if (values.upscale.width || values.upscale.height) output = values.upscale;
  } else if (entry.sdk == abi::SDK_1_0_1 && (values.upscale.width || values.upscale.height)
             && (values.upscale.width != output.width || values.upscale.height != output.height)) {
    // A static backport need not ignore the same field. Do not guess
    // which rectangle is live when its two declarations disagree.
    return false;
  }
  if (values.flags != 0 || values.reset > 1 || render.width == 0 || render.height == 0
      || render.width > entry.max_render.width || render.height > entry.max_render.height
      || output.width < render.width || output.height < render.height
      || output.width > entry.max_upscale.width || output.height > entry.max_upscale.height
      || !std::isfinite(values.scale_x) || !std::isfinite(values.scale_y)
      || values.scale_x == 0.f || values.scale_y == 0.f
      || !std::isfinite(values.jitter_x) || !std::isfinite(values.jitter_y)
      || !std::isfinite(values.pre_exposure) || values.pre_exposure < 0.f
      || !std::isfinite(values.milliseconds) || values.milliseconds < 0.f) return false;

  *frame = {.source = Source::FFX, .context = entry.lifetime,
            .immediate = static_cast<ID3D11DeviceContext*>(request.commands),
            .render_width = render.width, .render_height = render.height,
            .output_width = output.width, .output_height = output.height,
            .jitter_x = values.jitter_x, .jitter_y = values.jitter_y,
            .mv_scale_x = values.scale_x, .mv_scale_y = values.scale_y,
            .pre_exposure = values.pre_exposure == 0.f ? 1.f : values.pre_exposure,
            .frame_time_ms = values.milliseconds, .hdr = (entry.flags & abi::HDR) != 0,
            .auto_exposure = (entry.flags & abi::AUTO_EXPOSURE) != 0,
            .motion_low_res = (entry.flags & abi::DISPLAY_MOTION) == 0,
            .motion_jittered = (entry.flags & abi::JITTERED_MOTION) != 0,
            .depth_inverted = (entry.flags & abi::INVERTED_DEPTH) != 0,
            .dynamic_resolution = (entry.flags & abi::DYNAMIC_RESOLUTION) != 0,
            .reset = values.reset != 0 || entry.previous != DispatchResult::SUCCESS};
  const auto bind = [](const abi::Image& image, abi::Extent size, ResourceDx11* target) {
    if (!image.resource || image.type != 2 || image.width < size.width || image.height < size.height
        || image.depth != 1 || image.mips == 0) return false;
    *target = {.resource = static_cast<ID3D11Resource*>(image.resource)};
    return true;
  };
  // The runtime validates the actual textures, device, aliases and UAV.
  // Ignore a dummy reactive mask that does not cover the active region.
  bind(request.reactive, render, &frame->bias);
  return bind(request.color, render, &frame->color) && bind(request.depth, render, &frame->depth)
      && bind(request.motion, frame->motion_low_res ? render : output, &frame->motion)
      && bind(request.output, output, &frame->output)
      && (frame->auto_exposure || !request.exposure.resource || bind(request.exposure, {1, 1}, &frame->exposure));
}

// The combined entry calls the public Upscaler internally, possibly in
// another DLL. Each API owns its contexts, but only the outer call may
// select a writer or reset its history.
template <bool Combined>
struct Provider {
  using Creation = std::conditional_t<Combined, void, const void>;
  using Request = std::conditional_t<Combined, abi::Dispatch, abi::UpscalerDispatch>;
  using CreateFn = int32_t (*)(void*, Creation*);
  using DispatchApiFn = int32_t (*)(void*, const Request*);
  static constexpr auto VERSION = Combined ? "ffxFsr3GetEffectVersion" : "ffxFsr3UpscalerGetEffectVersion";
  inline static provider_resolution::LegacyCore<1, DispatchFnDx11> hooks;
  inline static utils::data::ParallelFlatHashMap<Key, Context, std::shared_mutex> contexts;

  static uint32_t Sdk(FARPROC effect_version) noexcept {
    // Called only by an SDK query or Create, never by the module scan.
    if (!effect_version) return abi::SDK_1_0_1;
    switch (reinterpret_cast<EffectVersionFn>(effect_version)()) {
      case abi::EFFECT_3_1_2: return abi::SDK_1_1_2;
      case abi::EFFECT_3_1_4: return abi::SDK_1_1_4;
      default: return 0;
    }
  }

  static bool QueryEnabled(HMODULE module) noexcept {
    const auto core = hooks.Find(module);
    if (!core.module || !core.enabled() || !Sdk(core.optional[0])) return false;
    if (const auto factory = hooks.ActiveFactory(core.generation, contexts)) {
      return provider_resolution::Active(backends, factory->generation);
    }
    return provider_resolution::InitialFactory(module, backends,
        Combined ? L"ffx_fsr3_x64.dll" : L"ffx_fsr3upscaler_x64.dll", L"ffx_backend_dx11_x64.dll");
  }

  static void Remove(const Key& key, RetireFn retire) noexcept {
    uintptr_t lifetime = 0;
    contexts.erase_if(key, [&](const auto& pair) {
      lifetime = pair.second.lifetime;
      return true;
    });
    if (lifetime != 0) retire(Source::FFX, lifetime);
  }

  template <typename Table>
  static bool ReadCreation(const void* input, Context* entry) noexcept {
    using Description = std::conditional_t<Combined, abi::Creation<Table>, abi::UpscalerCreation<Table>>;
    const auto& description = *static_cast<const Description*>(input);
    entry->flags = description.flags;
    if constexpr (Combined) {
      if (!(entry->flags & abi::UPSCALING_ONLY) || (entry->flags & abi::INTERPOLATION_ONLY)) return false;
      if (entry->flags & abi::HDR_UPSCALE_SDR_OUTPUT) entry->flags |= abi::HDR;
    }
    entry->max_render = description.max_render;
    entry->max_upscale = description.max_upscale;
    return MatchBackend(description.upscaling, entry);
  }

  template <size_t Index>
  static int32_t Create(void* context, Creation* description) {
    const auto call = hooks.slots[Index].Enter();
    const auto& slot = call.slot;
    const auto original = reinterpret_cast<CreateFn>(slot.real[0]);
    if (!original) return abi::BACKEND_ERROR;
    const ProviderCallScope scope;
    if (call.ready && !scope.nested) {
      hooks.attempted[Index].store(slot.generation, std::memory_order_release);
      hooks.Count(&ProviderCounters::seen_create);
    }
    const auto result = original(context, description);
    if (!call.ready || scope.nested || result != 0 || !context || !description) return result;
    const Key key{slot.generation, context};
    Remove(key, slot.retire);
    Context entry{.sdk = Sdk(slot.optional[0])};
    const bool supported = entry.sdk && (slot.optional[0] ? ReadCreation<abi::Interface>(description, &entry)
                                                         : ReadCreation<abi::LegacyInterface>(description, &entry));
    // Context-free size queries cannot distinguish a second opaque RHI
    // from the supported context beside it. Retain a zero-lifetime blocker.
    if (supported) entry.lifetime = next_ffx_lifetime.fetch_add(1, std::memory_order_relaxed);
    else entry = {};
    try {
      contexts.insert_or_assign(key, entry);
      if (supported) hooks.Count(&ProviderCounters::created);
    } catch (...) {
      // A successful game-owned creation must stay usable on allocation failure.
    }
    return result;
  }

  template <size_t Index>
  static int32_t Dispatch(void* context, const Request* description) {
    const auto call = hooks.slots[Index].Enter();
    const auto& slot = call.slot;
    const auto original = reinterpret_cast<DispatchApiFn>(slot.real[1]);
    if (!original) return abi::BACKEND_ERROR;
    const ProviderCallScope scope;
    if (!call.ready || scope.nested || !context || !description) return original(context, description);
    hooks.Count(&ProviderCounters::seen_dispatch);
    hooks.Count(&ProviderCounters::calls);
    const auto forward = [&](const Request* input) {
      hooks.Count(&ProviderCounters::forwarded);
      return original(context, input);
    };
    const Key key{slot.generation, context};
    Context entry;
    if (!contexts.if_contains(key, [&](const auto& pair) { entry = pair.second; }) || !entry.lifetime) {
      hooks.Count(&ProviderCounters::unknown_context);
      return forward(description);
    }
    DispatchResult result = DispatchResult::BYPASS;
    if (slot.enabled()) {
      FrameDx11 frame;
      if (MapFrame(entry, *description, &frame)) {
        hooks.Count(&ProviderCounters::attempted);
        result = slot.dispatch(frame);
      } else {
        hooks.Count(&ProviderCounters::invalid_input);
      }
    }
    int32_t status = result == DispatchResult::FAILED ? abi::BACKEND_ERROR : 0;
    if (result == DispatchResult::BYPASS) {
      if (entry.previous == DispatchResult::BYPASS) return forward(description);
      Request local;
      std::memcpy(&local, description, sizeof(local));
      local.values.reset = 1;
      status = forward(&local);
      if (status != 0) return status;
      if (entry.previous == DispatchResult::SUCCESS) slot.retire(Source::FFX, entry.lifetime);
    } else {
      // A failed evaluation may already have touched the destination.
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
  static int32_t Destroy(void* context) {
    const auto call = hooks.slots[Index].Enter();
    const auto original = reinterpret_cast<DestroyFn>(call.slot.real[2]);
    if (!original) return abi::BACKEND_ERROR;
    const ProviderCallScope scope;
    const auto result = original(context);
    if (call.ready && !scope.nested && result == 0 && context) Remove({call.slot.generation, context}, call.slot.retire);
    return result;
  }

  static bool Install(HMODULE module, DispatchFnDx11 dispatch, RetireFn retire, EnabledFn requested) noexcept {
    if (!module) return false;
    if (!GetProcAddress(module, VERSION)) {
      // Static 3.1.2 backports export the constant setter but no version
      // or memory query. SDK 1.0.1 by itself also covers incompatible 3.0.
      if (!GetProcAddress(module, Combined ? "ffxFsr3SetUpscalerConstant" : "ffxFsr3UpscalerSetConstant")
          || !GetProcAddress(module, Combined ? "ffxFsr3ContextDispatchFrameGenerationPrepare"
                                              : "ffxFsr3UpscalerGetSharedResourceDescriptions")
          || GetProcAddress(module, Combined ? "ffxFsr3ContextGetGpuMemoryUsage"
                                            : "ffxFsr3UpscalerContextGetGpuMemoryUsage")) return false;
    }
    return hooks.Install(module, dispatch, retire, requested,
        {Combined ? "ffxFsr3ContextCreate" : "ffxFsr3UpscalerContextCreate",
         Combined ? "ffxFsr3ContextDispatchUpscale" : "ffxFsr3UpscalerContextDispatch",
         Combined ? "ffxFsr3ContextDestroy" : "ffxFsr3UpscalerContextDestroy"},
        {VERSION},
        []<size_t Index>() {
          return std::array{reinterpret_cast<void*>(&Create<Index>),
                            reinterpret_cast<void*>(&Dispatch<Index>),
                            reinterpret_cast<void*>(&Destroy<Index>)};
        });
  }

  static void Sweep() noexcept {
    hooks.Sweep(&contexts, Source::FFX,
        [](const auto& pair) { return std::pair{pair.first.first, pair.second.lifetime}; });
  }

  static void Uninstall() noexcept {
    hooks.Uninstall();
    contexts.clear();
  }
};

}  // namespace internal

inline bool Install(HMODULE module, DispatchFnDx11 dispatch, RetireFn retire, EnabledFn requested,
                    bool* core_installed = nullptr) noexcept {
  const bool factory = internal::backends.Install(module, dispatch, retire, requested, {"ffxGetInterfaceDX11"}, {},
      []<size_t Index>() { return std::array{reinterpret_cast<void*>(&internal::GetInterface<Index>)}; });
  const bool combined = internal::Provider<true>::Install(module, dispatch, retire, requested);
  const bool upscaler = internal::Provider<false>::Install(module, dispatch, retire, requested);
  if (combined) provider_resolution::Install(module, provider_resolution::Kind::FSR3, internal::Provider<true>::QueryEnabled);
  if (upscaler) provider_resolution::Install(module, provider_resolution::Kind::FSR3_UPSCALER, internal::Provider<false>::QueryEnabled);
  if (core_installed) *core_installed = combined || upscaler;
  return factory || combined || upscaler;
}

inline void Sweep() noexcept {
  internal::backends.Sweep(&internal::interfaces, Source::FFX,
      [](const auto& pair) { return std::pair{pair.first.first, uintptr_t{0}}; });
  internal::Provider<true>::Sweep();
  internal::Provider<false>::Sweep();
}

inline void Uninstall() noexcept {
  internal::Provider<true>::Uninstall();
  internal::Provider<false>::Uninstall();
  internal::backends.Uninstall();
  internal::interfaces.clear();
}

}  // namespace renodx::addons::dlss5::sr::fsr3::dx11
