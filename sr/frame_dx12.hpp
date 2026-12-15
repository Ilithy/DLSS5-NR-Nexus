/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

#include <d3d12.h>

#include <atomic>
#include <cstdint>

#include "source.hpp"

namespace renodx::addons::dlss5::sr {

// The standalone FSR2 and FidelityFX APIs can coexist in one game. Both
// address streams by (Source::FFX, context), including after address reuse.
inline std::atomic_uintptr_t next_ffx_lifetime{1};

// Map nominal input sizes to NGX PerfQuality. The SDK-independent provider
// adapters use these values too. The runtime checks them against the SDK.
inline constexpr int QualityFromDimensions(uint32_t render_width, uint32_t render_height,
                                           uint32_t output_width, uint32_t output_height) noexcept {
  if (render_width == 0 || render_height == 0 || render_width > output_width || render_height > output_height) {
    return -1;
  }
  if (render_width == output_width && render_height == output_height) return 5;  // DLAA
  const auto ratio = static_cast<float>(render_width) / static_cast<float>(output_width);
  if (ratio >= 0.625f) return 2;  // Quality
  if (ratio >= 0.54f) return 1;   // Balanced
  if (ratio >= 0.42f) return 0;   // Performance
  return 3;                      // Ultra Performance
}

// Resources are borrowed for this call. The caller expects each incoming
// state back and reads the specified rectangle of output after the call.
struct ResourceDx12 {
  ID3D12Resource* resource = nullptr;
  D3D12_RESOURCE_STATES state = D3D12_RESOURCE_STATE_COMMON;
  uint32_t x = 0;
  uint32_t y = 0;
};

struct FrameDx12 {
  Source source = Source::NATIVE;
  uintptr_t context = 0;
  ID3D12GraphicsCommandList* command_list = nullptr;
  ResourceDx12 color;
  ResourceDx12 motion;
  ResourceDx12 depth;
  ResourceDx12 exposure;
  ResourceDx12 bias;
  ResourceDx12 output;
  uint32_t render_width = 0;
  uint32_t render_height = 0;
  uint32_t output_width = 0;
  uint32_t output_height = 0;
  // Jitter in render pixels. Signed motion multipliers convert the game's
  // vectors to current-to-previous pixel offsets on the motion grid.
  float jitter_x = 0.f;
  float jitter_y = 0.f;
  float mv_scale_x = 1.f;
  float mv_scale_y = 1.f;
  float pre_exposure = 1.f;
  float exposure_scale = 1.f;
  float frame_time_ms = 0.f;
  int quality = -1;  // NGX PerfQuality, or infer from the render/output ratio.
  bool hdr = false;
  bool auto_exposure = false;
  bool motion_low_res = true;
  bool motion_jittered = false;
  bool depth_inverted = false;
  bool dynamic_resolution = false;
  bool reset = false;
};

// Only BYPASS permits a dispatch of the game's original upscaler. A failed
// NGX evaluation can already have recorded writes to the output.
enum class DispatchResult : uint8_t { BYPASS, SUCCESS, FAILED };
using DispatchFn = DispatchResult (*)(const FrameDx12&) noexcept;
using RetireFn = void (*)(Source, uintptr_t) noexcept;
using EnabledFn = bool (*)() noexcept;

}  // namespace renodx::addons::dlss5::sr
