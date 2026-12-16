/*
 * Copyright (C) 2026
 * SPDX-License-Identifier: MIT
 */

#pragma once

#include <atomic>
#include <cstdint>
#include <mutex>

namespace renodx::addons::dlss5::fg::input {

// Stored values are independent of the engine IDs in existing profiles.
enum class Source : uint32_t { NEXUS = 0, DLSS_G = 1, FSR_FG = 2, FSR_30_FG = 3, XESS_FG = 4 };
inline constexpr char kKey[] = "NRFrameGenerationInput";
inline constexpr auto kLastSource = static_cast<uint32_t>(Source::XESS_FG);

// Published only by live SDK adapters, not by the mere presence of a DLL.
inline std::atomic_uint32_t available = 1;
inline void Expose(Source source, bool ready = true) {
  const auto bit = 1u << static_cast<uint32_t>(source);
  if (ready) available.fetch_or(bit, std::memory_order_release);
  else available.fetch_and(~bit, std::memory_order_release);
}

// Only a frontend that actually took the application swap chain may ask the
// corresponding game SDK to yield interpolation. A settings change is a request
// for the next launch, never a transfer between two live swap chains.
struct Lease {
  Source source = Source::NEXUS;
  uintptr_t frontend = 0;
  uintptr_t context = 0;  // Zero is a valid Streamline viewport.
  uint64_t generation = 0;
  explicit operator bool() const { return generation != 0; }
  bool operator==(const Lease&) const = default;
};

class Router {
 public:
  void Configure(Source source) {
    std::lock_guard lock(mutex_);
    selected_.store(source, std::memory_order_release);
    Reset(0);
  }

  Source Selected() const { return selected_.load(std::memory_order_acquire); }

  void Attach(uintptr_t frontend, uintptr_t window = 0) {
    if (Selected() == Source::NEXUS) return;
    std::lock_guard lock(mutex_);
    if (lease_.frontend == 0) {
      window_ = window;
      Reset(frontend);
    }
  }

  void Detach(uintptr_t frontend, bool resize = false) {
    if (Selected() == Source::NEXUS) return;
    std::lock_guard lock(mutex_);
    if (lease_.frontend != frontend) return;
    if (resize) {
      lease_.generation = ++generation_;
    } else {
      Reset(0);
    }
  }

  // SDK calls run unlocked. An old result cannot claim a new swap chain
  // or revive the previous sequence after a viewport/context change.
  Lease Begin(Source source, uintptr_t context, uintptr_t window = 0, uintptr_t native_output = 0) {
    if (Selected() != source || source == Source::NEXUS) return {};
    std::lock_guard lock(mutex_);
    if (lease_.frontend == 0 || lease_.source != source || (claimed_ && lease_.context != context)
        || (window && window != window_) || (native_output && native_output != lease_.frontend)) return {};
    claimed_ = true;
    lease_.context = context;
    return lease_;
  }

  void Complete(const Lease& ticket, bool enabled, bool yielded) {
    if (!ticket) return;
    std::lock_guard lock(mutex_);
    if (ticket != lease_) return;
    if (!yielded || !enabled) {
      Reset(ticket.frontend);
    } else {
      active_ = true;
    }
  }

  void Forget(Source source, uintptr_t context) {
    if (Selected() != source) return;
    std::lock_guard lock(mutex_);
    if (lease_.source == source && lease_.context == context) Reset(lease_.frontend);
  }

  Lease Current() const {
    if (Selected() == Source::NEXUS) return {};
    std::lock_guard lock(mutex_);
    return active_ ? lease_ : Lease{};
  }

 private:
  void Reset(uintptr_t frontend) {
    lease_ = {.source = Selected(), .frontend = frontend, .generation = ++generation_};
    claimed_ = active_ = false;
  }

  mutable std::mutex mutex_;
  std::atomic<Source> selected_{Source::NEXUS};
  Lease lease_;
  uintptr_t window_ = 0;
  uint64_t generation_ = 0;
  bool claimed_ = false;
  bool active_ = false;
};

inline Router route;

}  // namespace renodx::addons::dlss5::fg::input
