/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

#include <chrono>
#include <cmath>
#include <cstdint>

namespace renodx::addons::dlss5::sr::fsr2 {

// Standalone FSR2 specifies milliseconds. Some integrations submit
// seconds in the same ABI. Compare against dispatch intervals on this
// context only, leaving the original descriptor untouched.
struct FrameClock {
  using Clock = std::chrono::steady_clock;
  enum class Unit : uint8_t { UNKNOWN, MILLISECONDS, SECONDS };
  Unit unit = Unit::UNKNOWN;

  float Observe(float raw, Clock::time_point now = Clock::now()) noexcept {
    if (!std::isfinite(raw) || raw <= 0.f) {
      *this = {};
      return raw;  // Preserve zero and let the caller reject bad input.
    }
    const double elapsed = std::chrono::duration<double, std::milli>(now - last).count();
    last = now;
    // Dispatch can lag the game tick by a frame. Allow a factor of two
    // for scheduling jitter, but discard pauses beyond FSR2's 1s clamp.
    Unit sample = Unit::UNKNOWN;
    if (started && elapsed > 0.0 && elapsed <= 1000.0) {
      const double ratio = elapsed / raw;
      if (ratio >= 0.5 && ratio <= 2.0) sample = Unit::MILLISECONDS;
      if (ratio >= 500.0 && ratio <= 2000.0 && raw <= 1.f) sample = Unit::SECONDS;
    }
    started = true;
    if (sample != candidate || sample == Unit::UNKNOWN) {
      unit = Unit::UNKNOWN;
      candidate = sample;
      intervals = 0;
    }
    if (candidate != Unit::UNKNOWN && intervals < 3 && ++intervals == 3) unit = candidate;
    return unit == Unit::SECONDS ? raw * 1000.f : raw;
  }

 private:
  Clock::time_point last{};
  Unit candidate = Unit::UNKNOWN;
  uint8_t intervals = 0;
  bool started = false;
};

}  // namespace renodx::addons::dlss5::sr::fsr2
