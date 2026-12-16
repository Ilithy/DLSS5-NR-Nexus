/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <mutex>
#include <shared_mutex>
#include <utility>

#include "source.hpp"

namespace renodx::addons::dlss5::sr {

inline std::atomic_bool enabled{false};

// These are game requests. The renderer may submit a different size, and a
// translated DLSS feature can have a different NGX PerfQualityValue.
enum class GameMode : uint8_t {
  PERFORMANCE,
  BALANCED,
  QUALITY,
  ULTRA_PERFORMANCE,
  ULTRA_QUALITY,
  NATIVE_AA,
  ULTRA_QUALITY_PLUS,
  COUNT,
  UNKNOWN = 255,
};
inline constexpr size_t GAME_MODE_COUNT = static_cast<size_t>(GameMode::COUNT);

inline constexpr GameMode GameModeFor(Source source, uint32_t raw_mode) noexcept {
  using enum GameMode;
  switch (source) {
    case Source::NATIVE:
      return raw_mode <= static_cast<uint32_t>(NATIVE_AA) ? static_cast<GameMode>(raw_mode) : UNKNOWN;
    case Source::FFX: {
      constexpr std::array modes{NATIVE_AA, QUALITY, BALANCED, PERFORMANCE, ULTRA_PERFORMANCE};
      return raw_mode < modes.size() ? modes[raw_mode] : UNKNOWN;
    }
    case Source::XESS: {
      constexpr std::array modes{ULTRA_PERFORMANCE, PERFORMANCE, BALANCED, QUALITY,
                                 ULTRA_QUALITY, ULTRA_QUALITY_PLUS, NATIVE_AA};
      return raw_mode >= 100 && raw_mode - 100 < modes.size() ? modes[raw_mode - 100] : UNKNOWN;
    }
  }
  return UNKNOWN;
}

// Independent preferences in hundredths of a percent per axis. The common
// scale runs from 3:1 (Ultra Performance) to native. Zero keeps the SDK reply.
inline std::array<std::atomic_uint32_t, GAME_MODE_COUNT> game_ratios{};
inline std::atomic_bool unified_ratio{false};
inline std::atomic_uint32_t global_ratio{0};
// A preset can change the active scope and both sets of values together.
// SDK queries must see one complete batch without taking the runtime lock.
inline std::shared_mutex ratio_batch_mutex;

inline constexpr bool ValidRenderRatio(uint32_t value) noexcept {
  return value == 0 || (value >= 3333 && value <= 10000);
}

struct RatioSelection {
  GameMode mode = GameMode::UNKNOWN;
  uint32_t basis_points = 0;
  bool unified = false;
};

inline RatioSelection ResolveRatio(GameMode mode) noexcept {
  const std::shared_lock lock(ratio_batch_mutex);
  if (!enabled.load() || mode >= GameMode::COUNT) return {.mode = mode};
  const bool unified = unified_ratio.load();
  const auto value = (unified ? global_ratio.load() : game_ratios[static_cast<size_t>(mode)].load());
  return {.mode = mode, .basis_points = (ValidRenderRatio(value) ? value : 0), .unified = unified};
}

inline RatioSelection ResolveRatio(Source source, uint32_t raw_mode) noexcept {
  return ResolveRatio(GameModeFor(source, raw_mode));
}

struct RenderExtent {
  uint32_t width = 0;
  uint32_t height = 0;
  bool operator==(const RenderExtent&) const = default;
};

namespace resolution {
// Keep the exact common fractions behind their rounded display values.
inline constexpr std::pair<uint32_t, uint32_t> Fraction(uint32_t basis_points) noexcept {
  switch (basis_points) {
    case 3333: return {1, 3};
    case 6667: return {2, 3};
    case 7692: return {10, 13};
    default: return {basis_points, 10000};
  }
}
}  // namespace resolution

inline constexpr float TargetUpscaleRatio(uint32_t basis_points) noexcept {
  if (!basis_points || !ValidRenderRatio(basis_points)) return 0.f;
  const auto [numerator, denominator] = resolution::Fraction(basis_points);
  return static_cast<float>(denominator) / static_cast<float>(numerator);
}

inline constexpr RenderExtent TargetRenderSize(uint32_t basis_points, RenderExtent output) noexcept {
  if (!output.width || !output.height || !basis_points || !ValidRenderRatio(basis_points)) return {};
  const auto [numerator, denominator] = resolution::Fraction(basis_points);
  const auto dimension = [=](uint32_t size) {
    return static_cast<uint32_t>((uint64_t{size} * numerator + denominator / 2) / denominator);
  };
  const RenderExtent result{dimension(output.width), dimension(output.height)};
  return result.width && result.height ? result : RenderExtent{};
}

inline constexpr bool MatchesRenderSize(RenderExtent actual, RenderExtent target) noexcept {
  // The SDK and the engine can round a fractional result in opposite directions.
  const auto matches = [](uint32_t a, uint32_t b) {
    return a && b && (a > b ? a - b : b - a) <= 1;
  };
  return matches(actual.width, target.width) && matches(actual.height, target.height);
}

// Games can query every menu mode and query their dynamic limits each frame.
// A query describes an answer only, never the currently executing game mode.
struct QueryStatus {
  uint64_t size_queries = 0;
  uint64_t ratio_queries = 0;
  int size_mode = -1;
  int ratio_mode = -1;
  uint32_t size_basis_points = 0;
  uint32_t ratio_basis_points = 0;
  bool size_unified = false;
  bool ratio_unified = false;
  RenderExtent output{}, original{}, returned{}, minimum{}, maximum{};
  float original_ratio = 0.f;
  float returned_ratio = 0.f;
};

namespace resolution {
struct Queries {
  std::shared_mutex mutex;
  QueryStatus latest;
  std::array<QueryStatus, GAME_MODE_COUNT> modes{};
};
inline std::array<Queries, static_cast<unsigned>(Source::XESS) + 1> queries{};
}  // namespace resolution

inline void RecordSizeQuery(Source source, uint32_t raw_mode, RatioSelection selection, RenderExtent output,
                            RenderExtent original, RenderExtent returned, RenderExtent minimum = {},
                            RenderExtent maximum = {}) noexcept {
  if (selection.mode >= GameMode::COUNT) return;
  auto& queries = resolution::queries[static_cast<unsigned>(source)];
  std::unique_lock lock(queries.mutex);
  for (auto* item : {&queries.latest, &queries.modes[static_cast<size_t>(selection.mode)]}) {
    ++item->size_queries;
    item->size_mode = static_cast<int>(raw_mode);
    item->size_basis_points = selection.basis_points;
    item->size_unified = selection.unified;
    item->output = output;
    item->original = original;
    item->returned = returned;
    item->minimum = minimum;
    item->maximum = maximum;
  }
}

inline void RecordRatioQuery(Source source, uint32_t raw_mode, RatioSelection selection,
                             float original, float returned) noexcept {
  if (selection.mode >= GameMode::COUNT) return;
  auto& queries = resolution::queries[static_cast<unsigned>(source)];
  std::unique_lock lock(queries.mutex);
  for (auto* item : {&queries.latest, &queries.modes[static_cast<size_t>(selection.mode)]}) {
    ++item->ratio_queries;
    item->ratio_mode = static_cast<int>(raw_mode);
    item->ratio_basis_points = selection.basis_points;
    item->ratio_unified = selection.unified;
    item->original_ratio = original;
    item->returned_ratio = returned;
  }
}

inline QueryStatus SizeQuerySnapshot(Source source, GameMode mode = GameMode::UNKNOWN) noexcept {
  auto& queries = resolution::queries[static_cast<unsigned>(source)];
  std::shared_lock lock(queries.mutex);
  return mode < GameMode::COUNT ? queries.modes[static_cast<size_t>(mode)] : queries.latest;
}

inline QueryStatus SizeQuerySnapshot(Source source, std::array<QueryStatus, GAME_MODE_COUNT>* modes) noexcept {
  auto& queries = resolution::queries[static_cast<unsigned>(source)];
  std::shared_lock lock(queries.mutex);
  if (modes) {
    *modes = queries.modes;
  }
  return queries.latest;
}

}  // namespace renodx::addons::dlss5::sr
