/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

#include <d3d12.h>

#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <new>
#include <shared_mutex>
#include <utility>

#include "../../utils/data.hpp"
#include "frame_dx12.hpp"
#include "module_hooks.hpp"

namespace renodx::addons::dlss5::sr::xess {
namespace internal {

// Public XeSS-SR x64 ABI (Intel XeSS SDK 1.0.1 through 3.0.2). The game's
// dispatcher retains ownership of the context, queries and all allocations.
struct Point {
  uint32_t x, y;
};

struct alignas(8) Configuration {
  Point output;
  uint32_t quality;
  uint32_t flags;
  uint32_t creation_node_mask;
  uint32_t visible_node_mask;
  std::byte allocation_settings[40];
};

struct Execution {
  ID3D12Resource* color;
  ID3D12Resource* motion;
  ID3D12Resource* depth;
  ID3D12Resource* exposure;
  ID3D12Resource* mask;
  ID3D12Resource* output;
  float jitter_x, jitter_y;
  float exposure_scale;
  uint32_t reset;
  Point render;
  Point color_base, motion_base, depth_base, mask_base, reserved, output_base;
  ID3D12DescriptorHeap* heap;
  uint32_t heap_offset;
};

static_assert(sizeof(Configuration) == 64 && offsetof(Configuration, flags) == 12);
static_assert(sizeof(Execution) == 136 && offsetof(Execution, output) == 40
              && offsetof(Execution, reset) == 60 && offsetof(Execution, output_base) == 112);

constexpr uint32_t HIGH_RES_MOTION = 1u << 0;
constexpr uint32_t INVERTED_DEPTH = 1u << 1;
constexpr uint32_t EXPOSURE_TEXTURE = 1u << 2;
constexpr uint32_t RESPONSIVE_MASK = 1u << 3;
constexpr uint32_t NDC_VELOCITY = 1u << 4;
constexpr uint32_t LDR_COLOR = 1u << 6;
constexpr uint32_t JITTERED_MOTION = 1u << 7;
constexpr uint32_t AUTO_EXPOSURE = 1u << 8;
constexpr int32_t ERROR_UNKNOWN = -1000;

inline ModuleHooks<8> hooks;
// No borrowed textures survive Execute. History belongs to the algorithm
// which wrote the preceding frame, including when switching back to XeSS.
struct History {
  uint64_t generation = 0;
  DispatchResult last = DispatchResult::BYPASS;
  Point output{};
  uint32_t flags = 0;
  int quality = -1;
  bool dynamic_resolution = true;
};
inline utils::data::ParallelFlatHashMap<uintptr_t, History, std::shared_mutex> history;

inline void Retire(uintptr_t context, RetireFn retire) noexcept {
  if (history.erase(context) != 0) {
    retire(Source::XESS, context);
  }
}

template <size_t Index>
int32_t Init(void* context, const Configuration* config) noexcept {
  const auto call = hooks.slots[Index].Enter();
  const auto& slot = call.slot;
  const auto original = reinterpret_cast<int32_t (*)(void*, const Configuration*)>(slot.real[1]);
  if (!original) return ERROR_UNKNOWN;
  const ProviderCallScope scope;
  const auto result = original(context, config);
  if (call.ready && !scope.nested && result >= 0) {
    hooks.Count(&ProviderCounters::created);
    Retire(reinterpret_cast<uintptr_t>(context), slot.retire);
  }
  return result;
}

template <size_t Index>
int32_t Destroy(void* context) noexcept {
  const auto call = hooks.slots[Index].Enter();
  const auto& slot = call.slot;
  const auto original = reinterpret_cast<int32_t (*)(void*)>(slot.real[2]);
  if (!original) return ERROR_UNKNOWN;
  const ProviderCallScope scope;
  const uintptr_t key = reinterpret_cast<uintptr_t>(context);
  const auto result = original(context);
  if (call.ready && !scope.nested && result >= 0) {
    Retire(key, slot.retire);
  }
  return result;
}

template <size_t Index>
int32_t Execute(void* context, ID3D12GraphicsCommandList* commands, const Execution* input) noexcept {
  const auto call = hooks.slots[Index].Enter();
  const auto& slot = call.slot;
  const auto original = reinterpret_cast<int32_t (*)(void*, ID3D12GraphicsCommandList*, const Execution*)>(slot.real[0]);
  if (!original) return ERROR_UNKNOWN;
  const ProviderCallScope scope;
  if (!call.ready || scope.nested) return original(context, commands, input);

  hooks.Count(&ProviderCounters::calls);
  if (!context || !commands || !input) {
    hooks.Count(&ProviderCounters::invalid_input);
    hooks.Count(&ProviderCounters::forwarded);
    return original(context, commands, input);
  }
  const uintptr_t key = reinterpret_cast<uintptr_t>(context);
  History previous;
  bool tracked = history.if_contains(key, [&](const auto& entry) { previous = entry.second; });
  if (tracked && previous.generation != slot.generation) {
    Retire(key, slot.retire);
    previous = {};
    tracked = false;
  }
  const auto fallback = [&] {
    hooks.Count(&ProviderCounters::forwarded);
    if (previous.last == DispatchResult::BYPASS) return original(context, commands, input);
    auto restart = *input;
    restart.reset = 1;
    const auto result = original(context, commands, &restart);
    if (result < 0) {
      history.modify_if(key, [](auto& entry) { entry.second.last = DispatchResult::FAILED; });
    } else if (previous.last == DispatchResult::SUCCESS) {
      Retire(key, slot.retire);
    } else {
      // The runtime remembers a failed evaluation for this feature key.
      // Retiring it on the recovery frame would retry the same failure.
      history.modify_if(key, [](auto& entry) { entry.second.last = DispatchResult::BYPASS; });
    }
    return result;
  };
  if (!slot.enabled()) return fallback();

  // Initialization is fixed until a successful re-init. Scale setters can
  // change at any time, including after the first replacement.
  using GetScale = int32_t (*)(void*, float*, float*);
  const auto get_config = reinterpret_cast<int32_t (*)(void*, Configuration*)>(slot.optional[0]);
  const auto get_jitter = reinterpret_cast<GetScale>(slot.optional[1]);
  const auto get_motion = reinterpret_cast<GetScale>(slot.optional[2]);
  const auto get_exposure = reinterpret_cast<int32_t (*)(void*, float*)>(slot.optional[3]);
  Configuration config{.output = previous.output, .flags = previous.flags};
  float jitter_x = 1.f, jitter_y = 1.f, scale_x = 1.f, scale_y = 1.f, multiplier = 1.f;
  if ((!tracked && (!get_config || get_config(context, &config) != 0))
      || (!get_jitter && slot.optional[4]) || (get_jitter && get_jitter(context, &jitter_x, &jitter_y) != 0)
      || (!get_motion && slot.optional[5]) || (get_motion && get_motion(context, &scale_x, &scale_y) != 0)
      || (!get_exposure && slot.optional[6]) || (get_exposure && get_exposure(context, &multiplier) != 0)) {
    hooks.Count(&ProviderCounters::unknown_context);
    return fallback();
  }
  const bool automatic = (config.flags & AUTO_EXPOSURE) != 0;
  const bool textured = !automatic && (config.flags & EXPOSURE_TEXTURE) != 0;
  const bool masked = (config.flags & RESPONSIVE_MASK) != 0;
  // XeSS accepts dilated full-resolution motion without a depth texture.
  // That invocation lacks the depth required by the DLSS/NR input path.
  if (!input->color || !input->motion || !input->depth || !input->output
      || (textured && !input->exposure) || (masked && !input->mask)
      || !std::isfinite(multiplier) || multiplier <= 0.f) {
    hooks.Count(&ProviderCounters::invalid_input);
    return fallback();
  }
  const bool low_res = (config.flags & HIGH_RES_MOTION) == 0;
  if ((config.flags & NDC_VELOCITY) != 0) {
    const auto grid = (low_res ? input->render : config.output);
    scale_x *= static_cast<float>(grid.x) * 0.5f;
    scale_y *= static_cast<float>(grid.y) * -0.5f;
  }
  if (!tracked) {
    // XeSS supports dynamic input without an opt-in flag. Query the SDK's
    // nominal ratio, which also respects legacy scaling, once per context.
    previous.generation = slot.generation;
    previous.output = config.output;
    previous.flags = config.flags;
    using GetOptimal = int32_t (*)(void*, const Point*, uint32_t, Point*, Point*, Point*);
    const auto get_optimal = reinterpret_cast<GetOptimal>(slot.optional[7]);
    Point nominal{}, minimum{}, maximum{};
    if (get_optimal && get_optimal(context, &config.output, config.quality, &nominal, &minimum, &maximum) == 0) {
      previous.quality = QualityFromDimensions(nominal.x, nominal.y, config.output.x, config.output.y);
      if (previous.quality >= 0) {
        previous.dynamic_resolution = minimum.x != maximum.x || minimum.y != maximum.y;
      }
    }
    try {
      history.try_emplace(key, previous);
    } catch (const std::bad_alloc&) {
      return fallback();
    }
  }
  constexpr auto READ = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
  // XeSS's scalar, texture and automatic exposure are mutually exclusive.
  // The separate context multiplier applies to all three modes.
  hooks.Count(&ProviderCounters::attempted);
  const auto result = slot.dispatch({
      .source = Source::XESS,
      .context = key,
      .command_list = commands,
      .color = {input->color, READ, input->color_base.x, input->color_base.y},
      .motion = {input->motion, READ, input->motion_base.x, input->motion_base.y},
      .depth = {input->depth, READ, input->depth_base.x, input->depth_base.y},
      .exposure = {(textured ? input->exposure : nullptr), READ},
      .bias = {(masked ? input->mask : nullptr), READ, input->mask_base.x, input->mask_base.y},
      .output = {input->output, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, input->output_base.x, input->output_base.y},
      .render_width = input->render.x,
      .render_height = input->render.y,
      .output_width = config.output.x,
      .output_height = config.output.y,
      .jitter_x = input->jitter_x * jitter_x,
      .jitter_y = input->jitter_y * jitter_y,
      .mv_scale_x = scale_x,
      .mv_scale_y = scale_y,
      .exposure_scale = multiplier * (automatic || textured || input->exposure_scale == 0.f ? 1.f : input->exposure_scale),
      .quality = previous.quality,
      .hdr = (config.flags & LDR_COLOR) == 0,
      .auto_exposure = automatic,
      .motion_low_res = low_res,
      .motion_jittered = (config.flags & JITTERED_MOTION) != 0,
      .depth_inverted = (config.flags & INVERTED_DEPTH) != 0,
      .dynamic_resolution = previous.dynamic_resolution,
      .reset = input->reset != 0 || previous.last != DispatchResult::SUCCESS,
  });
  if (result == DispatchResult::BYPASS) return fallback();
  if (previous.last != result) {
    history.modify_if(key, [result](auto& entry) { entry.second.last = result; });
  }
  if (result == DispatchResult::SUCCESS) {
    hooks.Count(&ProviderCounters::replaced);
    return 0;
  }
  hooks.Count(&ProviderCounters::failed);
  return ERROR_UNKNOWN;
}

}  // namespace internal

inline bool Install(HMODULE module, DispatchFn dispatch, RetireFn retire, EnabledFn requested) noexcept {
  return internal::hooks.Install(
      module, dispatch, retire, requested,
      {"xessD3D12Execute", "xessD3D12Init", "xessDestroyContext"},
      {"xessD3D12GetInitParams", "xessGetJitterScale", "xessGetVelocityScale", "xessGetExposureMultiplier",
       "xessSetJitterScale", "xessSetVelocityScale", "xessSetExposureMultiplier", "xessGetOptimalInputResolution"},
      []<size_t Index>() {
        return std::array{reinterpret_cast<void*>(&internal::Execute<Index>),
                          reinterpret_cast<void*>(&internal::Init<Index>),
                          reinterpret_cast<void*>(&internal::Destroy<Index>)};
      });
}

inline void Sweep() noexcept {
  internal::hooks.Sweep(&internal::history, Source::XESS, [](const auto& entry) {
    return std::pair{entry.second.generation, entry.first};
  });
}

inline void Uninstall() noexcept {
  internal::hooks.Uninstall();
  internal::history.clear();
}

}  // namespace renodx::addons::dlss5::sr::xess
