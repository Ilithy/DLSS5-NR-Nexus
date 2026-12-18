/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

#include <guiddef.h>

#include <cstdint>

namespace renodx::addons::dlss5::temporal_backend::dlss_mfg {

inline constexpr GUID LIVE_RATE_DXGI{0xd8a26831, 0x1a60, 0x4c25, {0xa2, 0x9f, 0xf7, 0xfc, 0x3a, 0x42, 0xc0, 0x0f}};

struct LiveRateStatus {
  uint32_t delivered = 0;
  uint32_t refused = 0;
  bool operator==(const LiveRateStatus&) const = default;
};

struct LiveRate {
  uint32_t requested = 0;
  LiveRateStatus status{};

  uint32_t Select(uint32_t next, uint32_t startup, uint32_t maximum) noexcept {
    if (next < 2) return (status.delivered != 0 ? status.delivered : startup);
    if (next != requested) {
      requested = next;
      status.refused = 0;
      if (next - 1 > maximum) status.refused = next;
    }
    if (status.refused != 0) return status.delivered;
    return requested;
  }

  void Refuse(uint32_t multiplier) noexcept {
    if (multiplier == requested) status.refused = multiplier;
  }
};

}  // namespace renodx::addons::dlss5::temporal_backend::dlss_mfg
