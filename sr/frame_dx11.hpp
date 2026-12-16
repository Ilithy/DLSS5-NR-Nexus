/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

#include <d3d11.h>

#include <cstdint>

#include "frame_dx12.hpp"

namespace renodx::addons::dlss5::sr {

// A game-owned texture and the top-left pixel of its active region.
struct ResourceDx11 {
  ID3D11Resource* resource = nullptr;
  uint32_t x = 0, y = 0;
};

struct FrameDx11 {
  Source source = Source::NATIVE;
  uintptr_t context = 0;
  ID3D11DeviceContext* immediate = nullptr;
  ResourceDx11 color, motion, depth, exposure, bias, output;
  uint32_t render_width = 0, render_height = 0;
  uint32_t output_width = 0, output_height = 0;
  // Pixel jitter, signed motion-to-pixel multipliers on the vector grid.
  float jitter_x = 0.f, jitter_y = 0.f;
  float mv_scale_x = 1.f, mv_scale_y = 1.f;
  float pre_exposure = 1.f, exposure_scale = 1.f;
  float frame_time_ms = 0.f;
  GameMode game_mode = GameMode::UNKNOWN;
  bool hdr = false;
  bool auto_exposure = false;
  bool motion_low_res = true;
  bool motion_jittered = false;
  bool depth_inverted = false;
  bool dynamic_resolution = false;
  bool reset = false;
};

using DispatchFnDx11 = DispatchResult (*)(const FrameDx11&) noexcept;

}  // namespace renodx::addons::dlss5::sr
