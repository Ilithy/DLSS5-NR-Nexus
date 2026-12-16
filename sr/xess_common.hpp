/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

#include <array>
#include <atomic>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <mutex>

#include "module_hooks.hpp"
#include "render_size.hpp"

namespace renodx::addons::dlss5::sr::xess::internal {

// Intel XeSS-SR x64 ABI. Both backends share the scalar prefix and
// reserve five 64-bit slots for their own heaps, offsets and cache.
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

static_assert(sizeof(Configuration) == 64 && offsetof(Configuration, flags) == 12);

constexpr uint32_t HIGH_RES_MOTION = 1u << 0;
constexpr uint32_t INVERTED_DEPTH = 1u << 1;
constexpr uint32_t EXPOSURE_TEXTURE = 1u << 2;
constexpr uint32_t RESPONSIVE_MASK = 1u << 3;
constexpr uint32_t NDC_VELOCITY = 1u << 4;
constexpr uint32_t LDR_COLOR = 1u << 6;
constexpr uint32_t JITTERED_MOTION = 1u << 7;
constexpr uint32_t AUTO_EXPOSURE = 1u << 8;
constexpr int32_t ERROR_UNKNOWN = -1000;

// No borrowed textures survive Execute. History belongs to the algorithm
// which wrote the preceding frame, including when switching back to XeSS.
struct History {
  uint64_t generation = 0;
  DispatchResult last = DispatchResult::BYPASS;
  Point output{};
  uint32_t flags = 0;
  GameMode game_mode = GameMode::UNKNOWN;
  bool dynamic_resolution = true;
};

inline constexpr std::array<const char*, 7> QUERIES{
    "xessGetJitterScale", "xessGetVelocityScale", "xessGetExposureMultiplier",
    "xessSetJitterScale", "xessSetVelocityScale", "xessSetExposureMultiplier", "xessGetOptimalInputResolution"};

struct Scales {
  float jitter_x = 1.f, jitter_y = 1.f;
  float motion_x = 1.f, motion_y = 1.f;
  float multiplier = 1.f;

  // Setters may change after init. A missing getter is safe only if
  // there is also no setter through which the default could change.
  bool Read(void* context, const FARPROC* api, uint32_t flags, Point render, Point output) noexcept {
    using Pair = int32_t (*)(void*, float*, float*);
    const auto jitter = reinterpret_cast<Pair>(api[0]);
    const auto velocity = reinterpret_cast<Pair>(api[1]);
    const auto exposure = reinterpret_cast<int32_t (*)(void*, float*)>(api[2]);
    if ((!jitter && api[3]) || (jitter && jitter(context, &jitter_x, &jitter_y) != 0)
        || (!velocity && api[4]) || (velocity && velocity(context, &motion_x, &motion_y) != 0)
        || (!exposure && api[5]) || (exposure && exposure(context, &multiplier) != 0)) return false;
    // XeSS-SR uses current-to-previous vectors. Convert NDC to signed
    // pixel offsets on the actual motion grid, not the nominal ratio.
    if ((flags & NDC_VELOCITY) != 0) {
      const auto grid = (flags & HIGH_RES_MOTION) ? output : render;
      motion_x *= static_cast<float>(grid.x) * 0.5f;
      motion_y *= static_cast<float>(grid.y) * -0.5f;
    }
    return true;
  }

  float Exposure(uint32_t flags, float scalar) const noexcept {
    return multiplier * ((flags & (AUTO_EXPOSURE | EXPOSURE_TEXTURE)) || scalar == 0.f ? 1.f : scalar);
  }
};

inline void Describe(History& state, void* context, const Configuration& config, FARPROC query) noexcept {
  state.output = config.output;
  state.flags = config.flags;
  state.game_mode = GameModeFor(Source::XESS, config.quality);
  using GetOptimal = int32_t (*)(void*, const Point*, uint32_t, Point*, Point*, Point*);
  const auto get_optimal = reinterpret_cast<GetOptimal>(query);
  // Query only the SDK's dynamic bounds. Its recommendation need not be
  // the render area that the application eventually submits.
  Point nominal{}, minimum{}, maximum{};
  if (get_optimal && get_optimal(context, &config.output, config.quality, &nominal, &minimum, &maximum) == 0
      && minimum.x && minimum.y && minimum.x <= maximum.x && minimum.y <= maximum.y) {
    state.dynamic_resolution = minimum.x != maximum.x || minimum.y != maximum.y;
  }
}

// A single libxess can contain both backends, but exports just one
// xessDestroyContext. Each listener owns its own context and retirement.
namespace destruction {
enum class Backend : size_t { DX12, VULKAN };
using Listener = void (*)(HMODULE, uintptr_t) noexcept;
inline ModuleHooks<0, 1, std::nullptr_t> hooks;
inline std::mutex registration;
inline std::array<std::atomic<Listener>, 2> listeners{};

template <size_t Index>
int32_t Destroy(void* context) noexcept {
  const auto call = hooks.slots[Index].Enter();
  const auto original = reinterpret_cast<int32_t (*)(void*)>(call.slot.real[0]);
  if (!original) return ERROR_UNKNOWN;
  const ProviderCallScope scope;
  const auto key = reinterpret_cast<uintptr_t>(context);
  const auto result = original(context);
  if (call.ready && !scope.nested && result >= 0 && key) {
    for (auto& listener : listeners) {
      if (const auto notify = listener.load(std::memory_order_acquire)) notify(call.slot.module, key);
    }
  }
  return result;
}

inline bool Install(Backend backend, HMODULE module, Listener listener, EnabledFn requested) noexcept {
  const std::unique_lock lock(registration);
  if (!hooks.Install(module, nullptr, nullptr, requested, {"xessDestroyContext"}, {},
      []<size_t Index>() { return std::array{reinterpret_cast<void*>(&Destroy<Index>)}; })) return false;
  listeners[static_cast<size_t>(backend)].store(listener, std::memory_order_release);
  return true;
}

inline void Uninstall(Backend backend) noexcept {
  const std::unique_lock lock(registration);
  listeners[static_cast<size_t>(backend)].store(nullptr, std::memory_order_release);
  if (!listeners[0].load() && !listeners[1].load()) hooks.Uninstall();
}
}  // namespace destruction

using destruction::Destroy;

}  // namespace renodx::addons::dlss5::sr::xess::internal
