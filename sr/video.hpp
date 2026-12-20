/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <mutex>
#include <shared_mutex>

namespace renodx::addons::dlss5::sr::video {

enum class Mode : uint32_t { OFF, FIT, ENHANCE };
inline constexpr uint32_t DEFAULT_STRENGTH = 50u;
inline std::atomic_uint32_t mode{0}, quality{2}, strength{DEFAULT_STRENGTH}, passes_before{0};
inline std::atomic_uint32_t vulkan_input_percent{100};

inline bool Requested() noexcept {
  return mode.load(std::memory_order_relaxed) != static_cast<uint32_t>(Mode::OFF);
}

inline uint32_t RequestedVulkanInputPercent() noexcept {
  if (mode.load(std::memory_order_relaxed) != static_cast<uint32_t>(Mode::FIT)) return 100u;
  const auto percent = vulkan_input_percent.load(std::memory_order_relaxed);
  return percent >= 25u && percent <= 100u ? percent : 100u;
}

// The standard SR family avoids reinforcing game dithering and film grain.
// At native resolution the same four quality choices select Deblur.
inline constexpr uint32_t QualityLevel(bool upscale, uint32_t level) noexcept {
  return (upscale ? 1u : 12u) + std::clamp(level, 1u, 4u) - 1u;
}

enum class State : uint8_t { NOT_ATTACHED, PREPARING, ACTIVE, UNAVAILABLE, UNSUPPORTED, FAILED, BUSY, OFF };

struct Observation {
  State state = State::NOT_ATTACHED;
  Mode mode = Mode::OFF;
  uint32_t input_width = 0, input_height = 0, output_width = 0, output_height = 0;
  uint32_t level = 0, sdk_result = 0;
  uint32_t before = 0, after = 0;
  const char* nr_motion = "none";
  uint32_t guide_width = 0, guide_height = 0;
  bool flow_deferred = false;
  uint64_t accepted = 0;
};

struct OutputStatus {
  std::shared_mutex mutex;
  const void* owner = nullptr;
  Observation latest;
};
inline OutputStatus output;

inline Observation Snapshot() {
  std::shared_lock lock(output.mutex);
  return output.latest;
}

}  // namespace renodx::addons::dlss5::sr::video
