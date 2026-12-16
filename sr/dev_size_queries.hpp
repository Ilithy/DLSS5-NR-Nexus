/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

#if defined(NR_NEXUS_DEV_CONTROL)

#include <windows.h>

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <mutex>

#include "module_hooks.hpp"
#include "render_size.hpp"

namespace renodx::addons::dlss5::sr::provider_resolution::dev {

struct Sample {
  uint64_t type = 0, seen_create = 0, calls = 0;
  uint32_t mode = 0, thread = 0, status = 0;
  uint32_t basis_points = 0;
  bool executable = false;
  float original_ratio = 0.f, returned_ratio = 0.f;
  RenderExtent output{}, original{}, returned{};
};

struct Trace {
  size_t count = 0;
  std::array<Sample, 16> samples{};
  std::array<uint64_t, 5> ratio_modes{}, size_modes{};
};

namespace detail {
inline std::atomic<const ProviderCounters*> counters{nullptr};
inline std::array<std::atomic_uint64_t, 5> ratios{}, sizes{};
inline std::atomic_size_t count{0};
inline std::mutex mutex;
inline std::array<Sample, 16> samples{};
}  // namespace detail

inline void Observe(const ProviderCounters* counters) noexcept {
  detail::counters.store(counters, std::memory_order_release);
}

// Only the first outer successful calls need full receipts. A failed SDK
// query does not establish a readable output or even a complete descriptor.
template <typename Query>
struct Capture {
  const Query& args;
  Sample sample{};
  bool recording = false;

  Capture(bool outer, HMODULE module, const Query& query, uint32_t basis_points, uint32_t status) noexcept : args(query) {
    if (!outer) return;
    constexpr bool ratio = requires { query.ratio; };
    auto& modes = ratio ? detail::ratios : detail::sizes;
    if (query.mode < modes.size()) modes[query.mode].fetch_add(1, std::memory_order_relaxed);
    if (detail::count.load(std::memory_order_relaxed) >= detail::samples.size()) return;
    recording = true;
    sample.type = query.header.type;
    sample.mode = query.mode;
    sample.basis_points = basis_points;
    sample.status = status;
    sample.thread = GetCurrentThreadId();
    sample.executable = module == GetModuleHandleW(nullptr);
    if (const auto* observed = detail::counters.load(std::memory_order_acquire)) {
      sample.seen_create = observed->seen_create.load(std::memory_order_relaxed);
      sample.calls = observed->calls.load(std::memory_order_relaxed);
    }
    if constexpr (ratio) {
      if (query.ratio) sample.original_ratio = *query.ratio;
    } else {
      sample.output = query.display;
      sample.original = {query.width ? *query.width : 0, query.height ? *query.height : 0};
    }
  }

  ~Capture() {
    if (!recording) return;
    if constexpr (requires { args.ratio; }) {
      if (args.ratio) sample.returned_ratio = *args.ratio;
    } else {
      sample.returned = {args.width ? *args.width : 0, args.height ? *args.height : 0};
    }
    const std::lock_guard lock(detail::mutex);
    const auto index = detail::count.load(std::memory_order_relaxed);
    if (index < detail::samples.size()) {
      detail::samples[index] = sample;
      detail::count.store(index + 1, std::memory_order_relaxed);
    }
  }
};

inline Trace Snapshot() noexcept {
  const std::lock_guard lock(detail::mutex);
  Trace trace{.count = detail::count.load(std::memory_order_relaxed), .samples = detail::samples};
  for (size_t i = 0; i < trace.ratio_modes.size(); ++i) {
    trace.ratio_modes[i] = detail::ratios[i].load(std::memory_order_relaxed);
    trace.size_modes[i] = detail::sizes[i].load(std::memory_order_relaxed);
  }
  return trace;
}

}  // namespace renodx::addons::dlss5::sr::provider_resolution::dev

#endif  // NR_NEXUS_DEV_CONTROL
