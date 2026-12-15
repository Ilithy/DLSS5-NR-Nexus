/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

#include <windows.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cstdint>
#include <cstring>
#include <memory>
#include <shared_mutex>
#include <utility>

#include "../../utils/data.hpp"
#include "frame_dx11.hpp"
#include "frame_dx12.hpp"
#include "fsr2_abi.hpp"
#include "fsr2_clock.hpp"
#include "fsr2_dx11.hpp"
#include "fsr2_dx12.hpp"
#include "module_hooks.hpp"

namespace renodx::addons::dlss5::sr::fsr2 {

// The CPU builds a new graph before the immediate context runs it. A
// replacement can claim one published graph only until the next recording
// begins. A skipped native history needs one successful cold recording,
// even if SR was just disabled or the new graph has a different layout.
struct GraphHistory {
  bool BeginRecording() noexcept {
    return current.exchange(0, std::memory_order_acq_rel) == REPLACED;
  }
  void RetryReset() noexcept {
    current.store(REPLACED, std::memory_order_release);
  }
  void Invalidate() noexcept {
    auto observed = current.load(std::memory_order_acquire);
    if (observed && observed != REPLACED) current.compare_exchange_strong(observed, 0, std::memory_order_acq_rel);
  }
  void Publish(uint64_t sequence) noexcept {
    current.store(sequence, std::memory_order_release);
  }
  bool Replace(uint64_t sequence) noexcept {
    return sequence && current.compare_exchange_strong(sequence, REPLACED, std::memory_order_acq_rel);
  }
  void CancelReplacement() noexcept {
    uint64_t expected = REPLACED;
    current.compare_exchange_strong(expected, 0, std::memory_order_acq_rel);
  }

 private:
  static constexpr uint64_t REPLACED = UINT64_MAX;
  std::atomic_uint64_t current{0};
};

// A successful opaque-backend dispatch describes a graph, not a GPU
// submission. Consumers must match an execution and its resources separately.
// Context is a creation lifetime, including when the game reuses an address.
struct Snapshot {
  uintptr_t context;
  uint64_t sequence;
  uint32_t flags;
  size_t stride;
  abi::Extent maximum, display;
  abi::Parameters values;
  abi::Extent color, depth, motion, output;
  std::weak_ptr<GraphHistory> history;
};
using Observer = void (*)(const Snapshot&) noexcept;
namespace internal {
inline std::atomic<Observer> observer{nullptr};
inline std::atomic_uint64_t sequence{0};
}  // namespace internal

inline void SetObserver(Observer callback) noexcept {
  internal::observer.store(callback, std::memory_order_release);
}

#if defined(NR_NEXUS_DEV_CONTROL)
struct Diagnostics {
  std::atomic_uint64_t& dx12_interfaces = dx12::backends.counters.created;
  std::atomic_uint64_t compact_contexts{0}, named_contexts{0};
  std::atomic_uint64_t unmatched_backends{0}, unknown_layouts{0};
  std::atomic_bool callbacks_in_module{false};
  std::atomic_uint32_t render_width{0}, render_height{0};
  std::atomic<float> jitter_x{0}, jitter_y{0};
  std::atomic<float> raw_delta{0}, frame_ms{0};
  std::atomic_uint64_t graph_resets{0};
};
inline Diagnostics diagnostics;
#endif

namespace internal {

// The core API and the backend factories may be in different DLLs or
// linked into the executable. Install a single owner of the core exports.
inline ModuleHooks<> hooks;
using Key = std::pair<uint64_t, void*>;
struct Context {
  uintptr_t lifetime = 0;
  uintptr_t device = 0;
  DispatchFnDx11 dispatch11 = nullptr;
  RetireFn retire = nullptr;
  uint32_t flags = 0;
  abi::Extent maximum{}, display{};
  size_t stride = 0;
  DispatchResult previous = DispatchResult::BYPASS;
  FrameClock clock;
  std::shared_ptr<GraphHistory> history;

  void Retire() const noexcept {
    if (retire != nullptr) retire(Source::FFX, lifetime);
  }
};
inline utils::data::ParallelFlatHashMap<Key, Context, std::shared_mutex> contexts;

template <size_t Index>
int32_t Create(void* context, const void* description) {
  const auto call = hooks.slots[Index].Enter();
  const auto& slot = call.slot;
  const auto original = reinterpret_cast<abi::CreateFn>(slot.real[0]);
  if (original == nullptr) return abi::BACKEND_ERROR;
  const ProviderCallScope scope;
  if (call.ready && !scope.nested) hooks.Count(&ProviderCounters::seen_create);
  const auto result = original(context, description);
  if (!call.ready || scope.nested || result != 0 || context == nullptr || description == nullptr) return result;
  hooks.Count(&ProviderCounters::created);
  abi::Creation request;
  std::memcpy(&request, description, sizeof(request));
  Context entry{.flags = request.flags, .maximum = request.maximum, .display = request.display};
  if (const auto device = dx12::Lookup(request); device != 0) {
    entry.device = device;
    entry.retire = slot.retire;
  } else if (!dx11::Lookup(request, &entry.device, &entry.dispatch11, &entry.retire)) {
    // Unreal's RHI fallback uses graph handles, including on DX12. The
    // descriptor can supply scalar diagnostics, never a COM object.
    entry.device = 0;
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
    if (!entry.device) entry.history = std::make_shared<GraphHistory>();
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

inline bool ReadSnapshot(const Context& entry, const abi::Request& request, const abi::Parameters& values,
                         Snapshot* snapshot) noexcept {
  if (!abi::Valid(values, entry.maximum, entry.display) || values.sharpen > 1
      || (values.sharpen != 0 && (!std::isfinite(values.sharpness) || values.sharpness < 0.f || values.sharpness > 1.f))
      || entry.maximum.width > 16384 || entry.maximum.height > 16384) return false;
  *snapshot = {.context = entry.lifetime, .flags = entry.flags, .stride = request.stride,
               .maximum = entry.maximum, .display = entry.display, .values = values, .history = entry.history};
  const auto read = [&](size_t index, abi::Extent region, abi::Extent* extent) {
    const auto metadata = request.Describe(index);
    if (!metadata.Texture2D() || metadata.width < region.width || metadata.height < region.height) return false;
    *extent = {metadata.width, metadata.height};
    return true;
  };
  const bool high = (entry.flags & abi::DISPLAY_MOTION) != 0;
  return read(0, values.render, &snapshot->color) && read(1, values.render, &snapshot->depth)
      && read(2, high ? entry.display : values.render, &snapshot->motion) && read(6, entry.display, &snapshot->output);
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
  const bool requested = slot.enabled();
  const auto observe = entry.device == 0 ? observer.load(std::memory_order_acquire) : nullptr;
  if (!requested && observe == nullptr && entry.previous == DispatchResult::BYPASS) return forward(description);
  const size_t stride = entry.device == 0 || entry.stride == 0 ? abi::Request::Identify(description) : entry.stride;
#if defined(NR_NEXUS_DEV_CONTROL)
  hooks.counters.last_dispatch_type.store(stride, std::memory_order_relaxed);
  if (stride == 0) diagnostics.unknown_layouts.fetch_add(1, std::memory_order_relaxed);
#endif
  if (stride == 0) {
    hooks.Count(&ProviderCounters::invalid_input);
    if (entry.history) entry.history->Invalidate();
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
  if (requested && entry.device != 0) {
    const auto submit = [&](auto frame, auto map, auto evaluate) {
      if (!abi::Valid(values, entry.maximum, entry.display) || !map(request, values, entry.device, &frame)) {
        hooks.Count(&ProviderCounters::invalid_input);
        return DispatchResult::BYPASS;
      }
      hooks.Count(&ProviderCounters::attempted);
      return evaluate(frame);
    };
    result = entry.dispatch11 == nullptr
        ? submit(Describe<FrameDx12>(entry, values), dx12::MapFrame, slot.dispatch)
        : submit(Describe<FrameDx11>(entry, values), dx11::MapFrame, entry.dispatch11);
  }
  int32_t status = result == DispatchResult::FAILED ? abi::BACKEND_ERROR : 0;
  if (result == DispatchResult::BYPASS) {
    Snapshot snapshot;
    const bool publish = observe != nullptr && ReadSnapshot(entry, request, values, &snapshot);
    // A graph can have been recorded successfully but replaced later on the
    // immediate context. Its private history was then never produced. Keep
    // the original reset bit above for DLSS and cold-start the fallback.
    const bool displaced = entry.history && entry.history->BeginRecording();
    const bool restart = entry.previous != DispatchResult::BYPASS || displaced;
#if defined(NR_NEXUS_DEV_CONTROL)
    if (displaced) ++diagnostics.graph_resets;
#endif
    status = restart ? request.WithReset(forward) : forward(description);
    if (status != 0) {
      if (displaced) entry.history->RetryReset();
      return status;
    }
    if (publish) {
      snapshot.sequence = sequence.fetch_add(1, std::memory_order_relaxed) + 1;
      entry.history->Publish(snapshot.sequence);
      observe(snapshot);
    }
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
                    DispatchFnDx11 dispatch11 = nullptr, RetireFn retire11 = nullptr) noexcept {
  if (module == nullptr || GetProcAddress(module, "ffxFsr2GetEffectVersion") != nullptr) return false;
  const bool plain = GetProcAddress(module, "ffxFsr2ContextCreate") != nullptr;
  const bool backend12 = dx12::Install(module, dispatch, retire, requested);
  const bool backend11 = dispatch11 != nullptr && retire11 != nullptr
      && dx11::Install(module, dispatch11, retire11, requested);
  const bool core = internal::hooks.Install(module, dispatch, retire, requested,
      {plain ? "ffxFsr2ContextCreate" : "?ffxFsr2ContextCreate@@YAHPEAUFfxFsr2Context@@PEBUFfxFsr2ContextDescription@@@Z",
       plain ? "ffxFsr2ContextDispatch" : "?ffxFsr2ContextDispatch@@YAHPEAUFfxFsr2Context@@PEBUFfxFsr2DispatchDescription@@@Z",
       plain ? "ffxFsr2ContextDestroy" : "?ffxFsr2ContextDestroy@@YAHPEAUFfxFsr2Context@@@Z"}, {},
      []<size_t Index>() {
        return std::array{reinterpret_cast<void*>(&internal::Create<Index>),
                          reinterpret_cast<void*>(&internal::Dispatch<Index>),
                          reinterpret_cast<void*>(&internal::Destroy<Index>)};
      });
  return core || backend12 || backend11;
}

inline void Sweep() noexcept {
  dx11::Sweep();
  dx12::Sweep();
  internal::hooks.Sweep(&internal::contexts, Source::FFX,
      [](const auto& entry) {
        return std::pair{entry.first.first, entry.second.retire == nullptr ? uintptr_t{0} : entry.second.lifetime};
      },
      [](const auto& entry) { return entry.second.retire; });
}

inline void Uninstall() noexcept {
  SetObserver(nullptr);
  internal::hooks.Uninstall();
  dx11::Uninstall();
  dx12::Uninstall();
  internal::contexts.clear();
}

}  // namespace renodx::addons::dlss5::sr::fsr2
