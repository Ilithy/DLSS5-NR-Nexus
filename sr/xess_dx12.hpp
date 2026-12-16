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
#include "xess_common.hpp"

namespace renodx::addons::dlss5::sr::xess {
namespace internal {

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

static_assert(sizeof(Execution) == 136 && offsetof(Execution, output) == 40
              && offsetof(Execution, reset) == 60 && offsetof(Execution, output_base) == 112);

inline ModuleHooks<8, 2> hooks;
struct Entry : History {
  HMODULE module = nullptr;
  RetireFn retire = nullptr;
};
inline utils::data::ParallelFlatHashMap<uintptr_t, Entry, std::shared_mutex> history;

inline void Destroyed(HMODULE module, uintptr_t context) noexcept {
  RetireFn retire = nullptr;
  history.erase_if(context, [&](const auto& entry) {
    if (entry.second.module != module) return false;
    retire = entry.second.retire;
    return true;
  });
  if (retire) retire(Source::XESS, context);
}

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
  Entry previous;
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
  const auto get_config = reinterpret_cast<int32_t (*)(void*, Configuration*)>(slot.optional[0]);
  Configuration config{.output = previous.output, .flags = previous.flags};
  Scales scales;
  if ((!tracked && (!get_config || get_config(context, &config) != 0))
      || !scales.Read(context, slot.optional.data() + 1, config.flags, input->render, config.output)) {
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
      || !std::isfinite(scales.multiplier) || scales.multiplier <= 0.f) {
    hooks.Count(&ProviderCounters::invalid_input);
    return fallback();
  }
  const bool low_res = (config.flags & HIGH_RES_MOTION) == 0;
  if (!tracked) {
    previous.generation = slot.generation;
    previous.module = slot.module;
    previous.retire = slot.retire;
    Describe(previous, context, config, slot.optional[7]);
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
      .jitter_x = input->jitter_x * scales.jitter_x,
      .jitter_y = input->jitter_y * scales.jitter_y,
      .mv_scale_x = scales.motion_x,
      .mv_scale_y = scales.motion_y,
      .exposure_scale = scales.Exposure(config.flags, input->exposure_scale),
      .game_mode = previous.game_mode,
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
  if (!module || !dispatch || !retire || !GetProcAddress(module, "xessD3D12Init")
      || !GetProcAddress(module, "xessD3D12Execute")
      || !internal::destruction::Install(internal::destruction::Backend::DX12, module, internal::Destroyed, requested)) return false;
  constexpr auto queries = [] {
    std::array<const char*, 8> names{"xessD3D12GetInitParams"};
    for (size_t i = 0; i < internal::QUERIES.size(); ++i) names[i + 1] = internal::QUERIES[i];
    return names;
  }();
  return internal::hooks.Install(module, dispatch, retire, requested, {"xessD3D12Execute", "xessD3D12Init"}, queries,
      []<size_t Index>() {
        return std::array{reinterpret_cast<void*>(&internal::Execute<Index>),
                          reinterpret_cast<void*>(&internal::Init<Index>)};
      });
}

inline void Sweep() noexcept {
  internal::destruction::hooks.Sweep();
  internal::hooks.Sweep(&internal::history, Source::XESS, [](const auto& entry) {
    return std::pair{entry.second.generation, entry.first};
  });
}

inline void Uninstall() noexcept {
  internal::hooks.Uninstall();
  internal::destruction::Uninstall(internal::destruction::Backend::DX12);
  internal::history.clear();
}

}  // namespace renodx::addons::dlss5::sr::xess
