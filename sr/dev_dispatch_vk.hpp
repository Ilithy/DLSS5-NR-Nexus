/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

#if defined(NR_NEXUS_DEV_CONTROL)

#include <array>
#include <mutex>

#include "frame_vk.hpp"

namespace renodx::addons::dlss5::sr::vk_runtime::dev {

// One record per rejection site. Preserve the first failing SDK call even
// when a latched session subsequently declines every frame in Select().
struct Rejection {
  const char* reason = nullptr;
  Source source{};
  uint64_t count = 0;
  uint32_t width = 0, height = 0, output_width = 0, output_height = 0;
  uint32_t sdk = 0;
  uint32_t aspects = 0, view_aspects = 0;
  int input = -1, format = 0, actual_format = 0, layout = 0, tracked_layout = -1;
};

struct Diagnostics {
  std::array<Rejection, 32> sites{};
  size_t count = 0;
  Rejection last{};
};

inline std::mutex mutex;
inline Diagnostics diagnostics;

inline void Rejected(const FrameVk& frame, Rejection sample) noexcept {
  sample.source = frame.source;
  sample.width = frame.render_width;
  sample.height = frame.render_height;
  sample.output_width = frame.output_width;
  sample.output_height = frame.output_height;
  std::unique_lock guard(mutex, std::try_to_lock);
  if (!guard.owns_lock()) return;
  for (size_t i = 0; i < diagnostics.count; ++i) {
    auto& site = diagnostics.sites[i];
    if (site.reason == sample.reason && site.source == sample.source && site.input == sample.input) {
      sample.count = ++site.count;
      diagnostics.last = sample;
      return;
    }
  }
  sample.count = 1;
  diagnostics.last = sample;
  if (diagnostics.count < diagnostics.sites.size()) diagnostics.sites[diagnostics.count++] = sample;
}

inline Diagnostics Snapshot() {
  std::lock_guard guard(mutex);
  return diagnostics;
}

}  // namespace renodx::addons::dlss5::sr::vk_runtime::dev

#endif
