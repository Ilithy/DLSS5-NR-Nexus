/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

#include <windows.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cstdint>
#include <cstring>
#include <shared_mutex>
#include <utility>

#include "../../utils/data.hpp"
#include "frame_dx11.hpp"
#include "frame_dx12.hpp"
#include "fsr2_abi.hpp"
#include "fsr2_clock.hpp"
#include "fsr2_dx11.hpp"
#include "fsr2_dx12.hpp"
#include "fsr2_vk.hpp"
#include "module_hooks.hpp"
#include "provider_resolution.hpp"

namespace renodx::addons::dlss5::sr::fsr2 {

#if defined(NR_NEXUS_DEV_CONTROL)
struct Diagnostics {
  std::atomic_uint64_t& dx12_interfaces = dx12::backends.counters.created;
  std::atomic_uint64_t compact_contexts{0}, named_contexts{0};
  std::atomic_uint64_t unmatched_backends{0}, unknown_layouts{0};
  std::atomic_bool callbacks_in_module{false};
  std::atomic_uint32_t render_width{0}, render_height{0};
  std::atomic<float> jitter_x{0}, jitter_y{0};
  std::atomic<float> raw_delta{0}, frame_ms{0};
};
inline Diagnostics diagnostics;
#endif

namespace internal {

// The core API and the backend factories may be in different DLLs or
// linked into the executable. Install a single owner of the core exports.
inline provider_resolution::LegacyCore<0, DispatchFn> hooks;
using Key = std::pair<uint64_t, void*>;
struct Context {
  provider_resolution::Factory factory{};
  uintptr_t lifetime = 0;
  uintptr_t device = 0;
  DispatchFnDx11 dispatch11 = nullptr;
  vk::Binding vulkan;
  RetireFn retire = nullptr;
  uint32_t flags = 0;
  abi::Extent maximum{}, display{};
  size_t stride = 0;
  DispatchResult previous = DispatchResult::BYPASS;
  FrameClock clock;

  void Retire() const noexcept {
    if (retire != nullptr) retire(Source::FFX, lifetime);
  }
};
inline utils::data::ParallelFlatHashMap<Key, Context, std::shared_mutex> contexts;

inline bool QueryEnabled(HMODULE module) noexcept {
  const auto core = hooks.Find(module);
  if (!core.module || !core.enabled()) return false;
  if (const auto factory = hooks.ActiveFactory(core.generation, contexts)) {
    switch (factory->api) {
      case provider_resolution::Factory::DX11: return provider_resolution::Active(dx11::internal::backends, factory->generation);
      case provider_resolution::Factory::DX12: return provider_resolution::Active(dx12::backends, factory->generation);
      case provider_resolution::Factory::VK: return provider_resolution::Active(vk::internal::backends, factory->generation);
    }
    return false;
  }
  constexpr auto name = L"ffx_fsr2_api_x64.dll";
  return provider_resolution::InitialFactory(module, dx12::backends, name, L"ffx_fsr2_api_dx12_x64.dll")
      || provider_resolution::InitialFactory(module, dx11::internal::backends, name, L"ffx_fsr2_api_dx11_x64.dll")
      || provider_resolution::InitialFactory(module, vk::internal::backends, name, L"ffx_fsr2_api_vk_x64.dll");
}

template <size_t Index>
int32_t Create(void* context, const void* description) {
  const auto call = hooks.slots[Index].Enter();
  const auto& slot = call.slot;
  const auto original = reinterpret_cast<abi::CreateFn>(slot.real[0]);
  if (original == nullptr) return abi::BACKEND_ERROR;
  const ProviderCallScope scope;
  if (call.ready && !scope.nested) {
    hooks.attempted[Index].store(slot.generation, std::memory_order_release);
    hooks.Count(&ProviderCounters::seen_create);
  }
  const auto result = original(context, description);
  if (!call.ready || scope.nested || result != 0 || context == nullptr || description == nullptr) return result;
  hooks.Count(&ProviderCounters::created);
  abi::Creation request;
  std::memcpy(&request, description, sizeof(request));
  Context entry{.flags = request.flags, .maximum = request.maximum, .display = request.display};
  uint64_t factory = 0;
  if (const auto device = dx12::Lookup(request, &factory); device != 0) {
    entry.factory = {provider_resolution::Factory::DX12, factory};
    entry.device = device;
    entry.retire = slot.retire;
  } else if (vk::Lookup(request, &entry.vulkan, &entry.retire, &factory)) {
    entry.factory = {provider_resolution::Factory::VK, factory};
    entry.device = reinterpret_cast<uintptr_t>(request.device);
  } else {
    // Unrecognized backends may supply opaque handles instead of GPU objects.
    if (dx11::Lookup(request, &entry.device, &entry.dispatch11, &entry.retire, &factory)) {
      entry.factory = {provider_resolution::Factory::DX11, factory};
    }
  }
  entry.lifetime = next_ffx_lifetime.fetch_add(1, std::memory_order_relaxed);
#if defined(NR_NEXUS_DEV_CONTROL)
  hooks.counters.last_create_type.store(request.flags, std::memory_order_relaxed);
  const auto size = static_cast<uint32_t>(detour_guard::ImageIdentity(slot.module));
  diagnostics.callbacks_in_module.store(std::ranges::all_of(request.backend.callbacks, [&](uintptr_t callback) {
    return callback - reinterpret_cast<uintptr_t>(slot.module) < size;
  }), std::memory_order_relaxed);
  if (entry.device == 0) diagnostics.unmatched_backends.fetch_add(1, std::memory_order_relaxed);
#endif
  Context retired;
  try {
    const Key key{slot.generation, context};
    contexts.lazy_emplace_l(key, [&](auto& pair) {
      retired = std::exchange(pair.second, entry);
    }, [&](const auto& construct) { construct(key, entry); });
  } catch (...) {
    return result;
  }
  retired.Retire();
  return result;
}

template <typename Frame>
Frame Describe(const Context& entry, const abi::Parameters& values) noexcept {
  return {.source = Source::FFX, .context = entry.lifetime,
          .render_width = values.render.width, .render_height = values.render.height,
          .output_width = entry.display.width, .output_height = entry.display.height,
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
}

template <size_t Index>
int32_t Dispatch(void* context, const void* description) {
  const auto call = hooks.slots[Index].Enter();
  const auto& slot = call.slot;
  const auto original = reinterpret_cast<abi::DispatchApiFn>(slot.real[1]);
  if (original == nullptr) return abi::BACKEND_ERROR;
  const ProviderCallScope scope;
  if (!call.ready || scope.nested || context == nullptr || description == nullptr) {
    return original(context, description);
  }
  hooks.Count(&ProviderCounters::seen_dispatch);
  hooks.Count(&ProviderCounters::calls);
  const auto forward = [&](const void* input) {
    hooks.Count(&ProviderCounters::forwarded);
    return original(context, input);
  };
  const Key key{slot.generation, context};
  Context entry;
  if (!contexts.if_contains(key, [&](const auto& pair) { entry = pair.second; })) {
    hooks.Count(&ProviderCounters::unknown_context);
    return forward(description);
  }
  if (!entry.device) return forward(description);
  const bool requested = slot.enabled();
  if (!requested && entry.previous == DispatchResult::BYPASS) return forward(description);
  const size_t stride = entry.stride == 0 ? abi::Request::Identify(description) : entry.stride;
#if defined(NR_NEXUS_DEV_CONTROL)
  hooks.counters.last_dispatch_type.store(stride, std::memory_order_relaxed);
  if (stride == 0) diagnostics.unknown_layouts.fetch_add(1, std::memory_order_relaxed);
#endif
  if (stride == 0) {
    hooks.Count(&ProviderCounters::invalid_input);
    return forward(description);
  }
  const abi::Request request{static_cast<const std::byte*>(description), stride};
  auto values = request.Values();
  const auto raw_delta = values.milliseconds;
  values.milliseconds = entry.clock.Observe(raw_delta);
#if defined(NR_NEXUS_DEV_CONTROL)
  diagnostics.raw_delta.store(raw_delta, std::memory_order_relaxed);
  diagnostics.frame_ms.store(values.milliseconds, std::memory_order_relaxed);
  if (entry.stride == 0) {
    (stride == abi::COMPACT ? diagnostics.compact_contexts : diagnostics.named_contexts)
        .fetch_add(1, std::memory_order_relaxed);
  }
  if (abi::Valid(values, entry.maximum, entry.display)) {
    diagnostics.render_width.store(values.render.width, std::memory_order_relaxed);
    diagnostics.render_height.store(values.render.height, std::memory_order_relaxed);
    diagnostics.jitter_x.store(values.jitter_x, std::memory_order_relaxed);
    diagnostics.jitter_y.store(values.jitter_y, std::memory_order_relaxed);
  }
#endif
  DispatchResult result = DispatchResult::BYPASS;
  if (requested) {
    const auto submit = [&](auto frame, auto map, auto evaluate) {
      if (!abi::Valid(values, entry.maximum, entry.display) || !map(request, values, entry.device, &frame)) {
        hooks.Count(&ProviderCounters::invalid_input);
        return DispatchResult::BYPASS;
      }
      hooks.Count(&ProviderCounters::attempted);
      return evaluate(frame);
    };
    if (entry.vulkan.dispatch) {
      auto frame = Describe<FrameVk>(entry, values);
      frame.physical_device = entry.vulkan.physical;
      frame.get_device_proc_addr = entry.vulkan.proc;
      result = submit(frame, vk::MapFrame, entry.vulkan.dispatch);
    } else if (entry.dispatch11) {
      result = submit(Describe<FrameDx11>(entry, values), dx11::MapFrame, entry.dispatch11);
    } else {
      result = submit(Describe<FrameDx12>(entry, values), dx12::MapFrame, slot.dispatch);
    }
  }
  int32_t status = result == DispatchResult::FAILED ? abi::BACKEND_ERROR : 0;
  if (result == DispatchResult::BYPASS) {
    status = entry.previous != DispatchResult::BYPASS ? request.WithReset(forward) : forward(description);
    if (status != 0) return status;
    if (entry.previous == DispatchResult::SUCCESS) entry.Retire();
  } else {
    hooks.Count(result == DispatchResult::SUCCESS ? &ProviderCounters::replaced : &ProviderCounters::failed);
  }
  contexts.modify_if(key, [&](auto& pair) {
    if (pair.second.lifetime != entry.lifetime) return;
    pair.second.previous = result;
    pair.second.stride = stride;
    pair.second.clock = entry.clock;
  });
  return status;
}

template <size_t Index>
int32_t Destroy(void* context) {
  const auto call = hooks.slots[Index].Enter();
  const auto& slot = call.slot;
  const auto original = reinterpret_cast<abi::DestroyFn>(slot.real[2]);
  if (original == nullptr) return abi::BACKEND_ERROR;
  const ProviderCallScope scope;
  const auto result = original(context);
  if (call.ready && !scope.nested && result == 0 && context != nullptr) {
    Context retired;
    contexts.erase_if(Key{slot.generation, context}, [&](const auto& pair) {
      retired = pair.second;
      return true;
    });
    retired.Retire();
  }
  return result;
}

}  // namespace internal

inline bool Install(HMODULE module, DispatchFn dispatch, RetireFn retire, EnabledFn requested,
                    DispatchFnDx11 dispatch11 = nullptr, RetireFn retire11 = nullptr,
                    DispatchFnVk dispatch_vk = nullptr, RetireFn retire_vk = nullptr,
                    bool* core_installed = nullptr, EnabledFn requested11 = nullptr, EnabledFn requested12 = nullptr) noexcept {
  if (core_installed) *core_installed = false;
  if (module == nullptr || GetProcAddress(module, "ffxFsr2GetEffectVersion") != nullptr) return false;
  const bool plain = GetProcAddress(module, "ffxFsr2ContextCreate") != nullptr;
  const bool backend12 = (!requested11 || requested12)
      && dx12::Install(module, dispatch, retire, requested12 ? requested12 : requested);
  const bool backend11 = dispatch11 != nullptr && retire11 != nullptr
      && dx11::Install(module, dispatch11, retire11, requested11 ? requested11 : requested);
  const bool backend_vk = dispatch_vk != nullptr && retire_vk != nullptr
      && vk::Install(module, dispatch_vk, retire_vk, requested);
  const bool core = internal::hooks.Install(module, dispatch, retire, requested,
      {plain ? "ffxFsr2ContextCreate" : "?ffxFsr2ContextCreate@@YAHPEAUFfxFsr2Context@@PEBUFfxFsr2ContextDescription@@@Z",
       plain ? "ffxFsr2ContextDispatch" : "?ffxFsr2ContextDispatch@@YAHPEAUFfxFsr2Context@@PEBUFfxFsr2DispatchDescription@@@Z",
       plain ? "ffxFsr2ContextDestroy" : "?ffxFsr2ContextDestroy@@YAHPEAUFfxFsr2Context@@@Z"}, {},
      []<size_t Index>() {
        return std::array{reinterpret_cast<void*>(&internal::Create<Index>),
                          reinterpret_cast<void*>(&internal::Dispatch<Index>),
                          reinterpret_cast<void*>(&internal::Destroy<Index>)};
      });
  // A factory-only DLL must not take ownership of the game's size queries.
  if (core_installed) *core_installed = core;
  if (core) provider_resolution::Install(module, provider_resolution::Kind::FSR2, internal::QueryEnabled);
  return core || backend12 || backend11 || backend_vk;
}

inline void Sweep() noexcept {
  dx11::Sweep();
  dx12::Sweep();
  vk::Sweep();
  internal::hooks.Sweep(&internal::contexts, Source::FFX,
      [](const auto& entry) {
        return std::pair{entry.first.first, entry.second.retire == nullptr ? uintptr_t{0} : entry.second.lifetime};
      },
      [](const auto& entry) { return entry.second.retire; });
}

inline void Uninstall() noexcept {
  internal::hooks.Uninstall();
  dx11::Uninstall();
  dx12::Uninstall();
  vk::Uninstall();
  internal::contexts.clear();
}

}  // namespace renodx::addons::dlss5::sr::fsr2
