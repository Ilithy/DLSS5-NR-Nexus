/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

#include <array>
#include <cstdint>

namespace renodx::addons::dlss5::temporal_backend::standalone_xefg_camera {

struct VirtualCamera {
  // Screen-space motion contains the camera motion. With no usable game
  // matrices the view stays fixed, preserving the measured displacement.
  static constexpr std::array<float, 16> VIEW = {1.f, 0.f, 0.f, 0.f,
                                                 0.f, 1.f, 0.f, 0.f,
                                                 0.f, 0.f, 1.f, 0.f,
                                                 0.f, 0.f, 0.f, 1.f};

  static constexpr float NEAR_PLANE = .1f;
  static constexpr float FAR_PLANE = 100000.f;
  static constexpr float VERTICAL_FOCAL_LENGTH = 1.7320508075688772f;  // cot(60° / 2)
  static constexpr float DEPTH_OFFSET = -NEAR_PLANE / (FAR_PLANE - NEAR_PLANE);
  static constexpr float DEPTH_SCALE = NEAR_PLANE * FAR_PLANE / (FAR_PLANE - NEAR_PLANE);
  static constexpr float INVERSE_FAR = 1.f / FAR_PLANE;
  static constexpr float INVERSE_DEPTH_SCALE = (1.f - INVERSE_FAR) / 4.f;

  // Left-handed row-vector projection in the same reverse-Z domain as DepthConstants().
  static std::array<float, 16> Projection(uint32_t width, uint32_t height) {
    if (width == 0 || height == 0) return {};
    const float focal_x = VERTICAL_FOCAL_LENGTH * (static_cast<float>(height) / static_cast<float>(width));
    return {focal_x, 0.f, 0.f, 0.f,
            0.f, VERTICAL_FOCAL_LENGTH, 0.f, 0.f,
            0.f, 0.f, DEPTH_OFFSET, 1.f,
            0.f, 0.f, DEPTH_SCALE, 0.f};
  }

  static constexpr std::array<float, 4> DepthConstants() {
    return {DEPTH_OFFSET, DEPTH_SCALE, INVERSE_FAR, INVERSE_DEPTH_SCALE};
  }
};

}  // namespace renodx::addons::dlss5::temporal_backend::standalone_xefg_camera
