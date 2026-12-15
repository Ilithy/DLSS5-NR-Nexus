/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

#include <d3d11.h>

#include <atomic>
#include <cstdint>
#include <type_traits>

#include <include/reshade.hpp>

namespace renodx::addons::dlss5::sr::ordered_compute_events_dx11 {

enum class Reason : uint8_t {
  DRAW, INDIRECT, COPY, CLEAR_UAV_UINT, CLEAR_UAV_FLOAT, CLEAR_TARGET, CLEAR_DEPTH,
  RESOLVE, MIPMAPS, UPDATE_TEXTURE, UPDATE_BUFFER, EXECUTE_SECONDARY, FLUSH, PRESENT, FINISH_PRESENT,
  DESTROY_SWAPCHAIN, DESTROY_CONTEXT, DESTROY_DEVICE, UNREGISTER,
};

inline constexpr const char* ReasonName(Reason reason) noexcept {
  switch (reason) {
    case Reason::DRAW: return "draw";
    case Reason::INDIRECT: return "indirect";
    case Reason::COPY: return "copy";
    case Reason::CLEAR_UAV_UINT: return "clear-uav-uint";
    case Reason::CLEAR_UAV_FLOAT: return "clear-uav-float";
    case Reason::CLEAR_TARGET: return "clear-target";
    case Reason::CLEAR_DEPTH: return "clear-depth";
    case Reason::RESOLVE: return "resolve";
    case Reason::MIPMAPS: return "mipmaps";
    case Reason::UPDATE_TEXTURE: return "update-texture";
    case Reason::UPDATE_BUFFER: return "update-buffer";
    case Reason::EXECUTE_SECONDARY: return "execute-secondary";
    case Reason::FLUSH: return "flush";
    case Reason::PRESENT: return "present";
    case Reason::FINISH_PRESENT: return "finish-present";
    case Reason::DESTROY_SWAPCHAIN: return "destroy-swapchain";
    case Reason::DESTROY_CONTEXT: return "destroy-context";
    case Reason::DESTROY_DEVICE: return "destroy-device";
    case Reason::UNREGISTER: return "unregister";
  }
  return "unknown";
}

using BarrierFn = void (*)(ID3D11DeviceContext*, Reason) noexcept;

namespace internal {
inline std::atomic<BarrierFn> barrier{nullptr};
inline std::atomic<reshade::api::device*> owner{nullptr};
inline std::atomic<ID3D11DeviceContext*> pending{nullptr};
inline thread_local unsigned bypass_depth = 0;
}  // namespace internal

inline bool Bypassed() noexcept { return internal::bypass_depth != 0; }

struct ScopedBypass {
  ScopedBypass() noexcept { ++internal::bypass_depth; }
  ~ScopedBypass() { --internal::bypass_depth; }
  ScopedBypass(const ScopedBypass&) = delete;
  ScopedBypass& operator=(const ScopedBypass&) = delete;
};

// The adapter owns the recording, including the immediate context's lifetime.
// Reserve the device before publishing the native pointer. A second producer
// must leave its first dispatch alone if this slot is already in use.
inline bool Arm(reshade::api::command_list* commands, ID3D11DeviceContext* native) noexcept {
  if (Bypassed() || !commands || !native || !internal::barrier.load(std::memory_order_acquire)) return false;
  auto* device = commands->get_device();
  if (!device || device->get_api() != reshade::api::device_api::d3d11
      || commands->get_native() != reinterpret_cast<uintptr_t>(native)
      || native->GetType() != D3D11_DEVICE_CONTEXT_IMMEDIATE) return false;
  reshade::api::device* expected = nullptr;
  if (!internal::owner.compare_exchange_strong(expected, device, std::memory_order_acq_rel)) return false;
  internal::pending.store(native, std::memory_order_release);
  return true;
}

inline void Disarm(ID3D11DeviceContext* native) noexcept {
  if (native && internal::pending.compare_exchange_strong(native, nullptr, std::memory_order_acq_rel)) {
    internal::owner.store(nullptr, std::memory_order_release);
  }
}

namespace internal {
namespace api = reshade::api;

// In DX11 the queue and its immediate command list expose the same native
// context. A deferred list is relevant only when executed on that context.
inline bool Matches(api::command_list* commands, ID3D11DeviceContext* native) noexcept {
  return commands && commands->get_native() == reinterpret_cast<uintptr_t>(native)
      && commands->get_device() == owner.load(std::memory_order_acquire);
}
inline bool Matches(api::command_queue* queue, ID3D11DeviceContext* native) noexcept {
  return queue && queue->get_native() == reinterpret_cast<uintptr_t>(native)
      && queue->get_device() == owner.load(std::memory_order_acquire);
}
inline bool Matches(api::device* device, ID3D11DeviceContext*) noexcept {
  return device && device == owner.load(std::memory_order_acquire);
}
inline bool Matches(api::swapchain* chain, ID3D11DeviceContext* native) noexcept {
  return chain && Matches(chain->get_device(), native);
}

// D3D11 constant buffers cannot double as SRVs/UAVs. The adapter has
// already frozen their contents, so later writes need no replay.
inline bool UpdatesConstants(api::device* device, const void*, api::resource target, uint64_t, uint64_t) noexcept {
  return target.handle && (device->get_resource_desc(target).usage & api::resource_usage::constant_buffer)
      != api::resource_usage::undefined;
}

template <Reason reason, typename Signature>
struct Observer;

// Use each event's exact ABI. The original operation must still execute
// after the synchronous callback has replayed the pending prefix.
template <Reason reason, typename Result, typename Source, typename... Args>
struct Observer<reason, Result (*)(Source*, Args...)> {
  static Result Before(Source* source, Args... args) noexcept {
    auto* native = pending.load(std::memory_order_acquire);
    if (native && !Bypassed() && Matches(source, native) && pending.load(std::memory_order_acquire) == native) {
      if constexpr (reason == Reason::UPDATE_BUFFER) {
        if (UpdatesConstants(source, args...)) return false;
      }
      if (const auto notify = barrier.load(std::memory_order_acquire)) {
        const ScopedBypass bypass;
        notify(native, reason);
      }
    }
    if constexpr (std::is_same_v<Result, bool>) return false;
  }
};

// D3D11 UpdateSubresource on the immediate context reports a device event.
// Map callbacks are too late to replay against a mapped resource and do
// not expose the context.
template <bool install, reshade::addon_event event, Reason reason>
inline void Observe() {
  using Callback = Observer<reason, typename reshade::addon_event_traits<event>::decl>;
  if constexpr (install) {
    reshade::register_event<event>(&Callback::Before);
  } else {
    reshade::unregister_event<event>(&Callback::Before);
  }
}

template <bool install>
inline void Events() {
  using Event = reshade::addon_event;
  Observe<install, Event::draw, Reason::DRAW>();
  Observe<install, Event::draw_indexed, Reason::DRAW>();
  Observe<install, Event::draw_or_dispatch_indirect, Reason::INDIRECT>();
  Observe<install, Event::copy_resource, Reason::COPY>();
  Observe<install, Event::copy_buffer_region, Reason::COPY>();
  Observe<install, Event::copy_texture_region, Reason::COPY>();
  Observe<install, Event::clear_unordered_access_view_uint, Reason::CLEAR_UAV_UINT>();
  Observe<install, Event::clear_unordered_access_view_float, Reason::CLEAR_UAV_FLOAT>();
  Observe<install, Event::clear_render_target_view, Reason::CLEAR_TARGET>();
  Observe<install, Event::clear_depth_stencil_view, Reason::CLEAR_DEPTH>();
  Observe<install, Event::resolve_texture_region, Reason::RESOLVE>();
  Observe<install, Event::generate_mipmaps, Reason::MIPMAPS>();
  Observe<install, Event::update_texture_region, Reason::UPDATE_TEXTURE>();
  Observe<install, Event::update_buffer_region, Reason::UPDATE_BUFFER>();
  Observe<install, Event::execute_secondary_command_list, Reason::EXECUTE_SECONDARY>();
  Observe<install, Event::execute_command_list, Reason::FLUSH>();
  Observe<install, Event::present, Reason::PRESENT>();
  Observe<install, Event::finish_present, Reason::FINISH_PRESENT>();
  Observe<install, Event::destroy_swapchain, Reason::DESTROY_SWAPCHAIN>();
  Observe<install, Event::destroy_command_queue, Reason::DESTROY_CONTEXT>();
  Observe<install, Event::destroy_command_list, Reason::DESTROY_CONTEXT>();
  Observe<install, Event::destroy_device, Reason::DESTROY_DEVICE>();
}
}  // namespace internal

inline void Register(BarrierFn callback) {
  if (callback && !internal::barrier.exchange(callback, std::memory_order_acq_rel)) internal::Events<true>();
}

// Explicit live removal only. Process detach must not run a GPU callback.
inline void Unregister() {
  const auto callback = internal::barrier.exchange(nullptr, std::memory_order_acq_rel);
  if (!callback) return;
  if (auto* native = internal::pending.load(std::memory_order_acquire)) {
    const ScopedBypass bypass;
    callback(native, Reason::UNREGISTER);
    Disarm(native);
  }
  internal::Events<false>();
}

}  // namespace renodx::addons::dlss5::sr::ordered_compute_events_dx11
