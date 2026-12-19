/*
 * Copyright (C) 2026
 * SPDX-License-Identifier: MIT
 */

#pragma once

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdint>

namespace renodx::addons::dlss5::look {

enum class AccumulationMode : uint32_t {
  OFF = 0,
  OPTICAL_FLOW = 1,
  OPTICAL_FLOW_PLUS = 2,
  AUTO = 3,  // Persisted choice; resolved before recording any Look work.
};

inline constexpr auto kAccumulationDefaultMode = AccumulationMode::OFF;

constexpr AccumulationMode ResolveAccumulationMode(AccumulationMode choice) {
  // Recording still requires usable motion proven for the current source frame.
  return choice == AccumulationMode::AUTO ? AccumulationMode::OPTICAL_FLOW : choice;
}

#if defined(NR_NEXUS_CHAIN_EXIT_DEFAULT)
inline std::atomic<bool> chain_exit_experiment{true};
#else
inline std::atomic<bool> chain_exit_experiment{false};
#endif

constexpr float kAccumulationDefaultMs = 80.f;
constexpr float kAccumulationMinMs = 10.f;
constexpr float kAccumulationMaxMs = 250.f;
constexpr uint32_t kAccumulationHistoryBytes = 12;  // two FP16 pairs + RGB10/validity
constexpr uint32_t kAccumulationMaskedHistoryBytes = kAccumulationHistoryBytes + sizeof(uint32_t);
constexpr float kAccumulationMaxGapSeconds = 0.25f;
constexpr uint32_t kAccumulationTileSide = 16;

constexpr uint32_t AccumulationTiles(uint32_t extent) {
  return extent / kAccumulationTileSide + (extent % kAccumulationTileSide != 0 ? 1u : 0u);
}

constexpr uint64_t AccumulationHistoryHalfBytes(uint32_t w, uint32_t h, bool active_mask) {
  if (w == 0 || h == 0) return 0;
  const uint64_t texels = uint64_t{w} * h;
  const uint64_t rows = uint64_t{AccumulationTiles(w)} * AccumulationTiles(h);
  const uint64_t stride = (active_mask ? kAccumulationMaskedHistoryBytes : kAccumulationHistoryBytes);
  // DXBC raw offsets are 32-bit. Do not create a buffer whose address the shader cannot express.
  if (texels > UINT32_MAX / stride || rows > (UINT32_MAX - texels * stride) / sizeof(uint32_t)) return 0;
  return texels * stride + rows * sizeof(uint32_t);
}

inline float AccumulationWeight(float elapsed_seconds, float response_ms) {
  if (!std::isfinite(elapsed_seconds) || elapsed_seconds <= 0.f
      || elapsed_seconds > kAccumulationMaxGapSeconds) {
    return 0.f;
  }
  const float time_ms = (std::isfinite(response_ms)
                             ? std::clamp(response_ms, kAccumulationMinMs, kAccumulationMaxMs)
                             : kAccumulationDefaultMs);
  return std::exp(-elapsed_seconds * 1000.f / time_ms);
}

}  // namespace renodx::addons::dlss5::look
