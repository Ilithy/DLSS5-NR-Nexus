/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

#include <array>
#include <atomic>
#include <cstdint>
#include <mutex>

#include "source.hpp"

namespace renodx::addons::dlss5::sr {

inline std::atomic_bool enabled{false};
// Zero follows the game. NGX itself numbers Performance from zero.
inline std::atomic_uint32_t quality_mode{0};

inline constexpr bool ValidQualityMode(uint32_t value) noexcept { return value <= 6; }

inline int RequestedQuality() noexcept {
  if (!enabled.load()) return -1;
  const auto mode = quality_mode.load();
  return ValidQualityMode(mode) ? static_cast<int>(mode) - 1 : -1;
}

struct RenderExtent {
  uint32_t width = 0;
  uint32_t height = 0;
  bool operator==(const RenderExtent&) const = default;
};

namespace resolution {
// Nominal DLSS render fractions for providers that ask for a ratio before
// they have an output size. A native NGX query uses the loaded model's answer.
struct Scale {
  uint32_t numerator;
  uint32_t denominator;
};
inline constexpr std::array<Scale, 6> SCALES{{
    {1, 2}, {58, 100}, {2, 3}, {1, 3}, {10, 13}, {1, 1}}};
}  // namespace resolution

inline constexpr float TargetUpscaleRatio(int quality) noexcept {
  if (static_cast<unsigned>(quality) >= resolution::SCALES.size()) return 0.f;
  const auto scale = resolution::SCALES[quality];
  return static_cast<float>(scale.denominator) / static_cast<float>(scale.numerator);
}

inline constexpr RenderExtent TargetRenderSize(int quality, RenderExtent output) noexcept {
  if (!output.width || !output.height || static_cast<unsigned>(quality) >= resolution::SCALES.size()) return {};
  const auto scale = resolution::SCALES[quality];
  const auto dimension = [scale](uint32_t size) {
    return static_cast<uint32_t>((uint64_t{size} * scale.numerator + scale.denominator / 2) / scale.denominator);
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

// Games can cache queries, ask for every menu mode, or ignore a recommendation.
// These records describe only what was returned. The actual dimensions come
// exclusively from the active feature's Create/Evaluate binding.
struct QueryStatus {
  uint64_t size_queries = 0;
  uint64_t ratio_queries = 0;
  int size_quality = -1;
  int ratio_quality = -1;
  RenderExtent output{};
  RenderExtent original{};
  RenderExtent returned{};
  float original_ratio = 0.f;
  float returned_ratio = 0.f;
};

namespace resolution {
inline std::mutex query_mutex;
inline std::array<QueryStatus, static_cast<unsigned>(Source::XESS) + 1> queries{};
}  // namespace resolution

inline void RecordSizeQuery(Source source, int requested, RenderExtent output, RenderExtent original,
                            RenderExtent returned) noexcept {
  std::lock_guard lock(resolution::query_mutex);
  auto& item = resolution::queries[static_cast<unsigned>(source)];
  ++item.size_queries;
  item.size_quality = requested;
  item.output = output;
  item.original = original;
  item.returned = returned;
}

inline void RecordRatioQuery(Source source, int requested, float original, float returned) noexcept {
  std::lock_guard lock(resolution::query_mutex);
  auto& item = resolution::queries[static_cast<unsigned>(source)];
  ++item.ratio_queries;
  item.ratio_quality = requested;
  item.original_ratio = original;
  item.returned_ratio = returned;
}

inline QueryStatus SizeQuerySnapshot(Source source) noexcept {
  std::lock_guard lock(resolution::query_mutex);
  return resolution::queries[static_cast<unsigned>(source)];
}

}  // namespace renodx::addons::dlss5::sr
