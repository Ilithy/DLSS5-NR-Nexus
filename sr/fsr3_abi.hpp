/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>

namespace renodx::addons::dlss5::sr::fsr3::abi {

// FSR 3.1.2 also shipped against the smaller SDK 1.0.1 DX11 interface.
// The creation descriptors differ, but the two dispatch layouts match
// SDK 1.1.2 and 1.1.4. None of these use the newer ffxDispatch headers.
inline constexpr uint32_t SDK_1_0_1 = (1u << 22) | 1u;
inline constexpr uint32_t SDK_1_1_2 = (1u << 22) | (1u << 12) | 2u;
inline constexpr uint32_t SDK_1_1_4 = (1u << 22) | (1u << 12) | 4u;
inline constexpr uint32_t EFFECT_3_1_2 = (3u << 22) | (1u << 12) | 2u;
inline constexpr uint32_t EFFECT_3_1_4 = (3u << 22) | (1u << 12) | 4u;
inline constexpr int32_t BACKEND_ERROR = static_cast<int32_t>(0x8000000du);
inline constexpr uint32_t HDR = 1u << 0;
inline constexpr uint32_t DISPLAY_MOTION = 1u << 1;
inline constexpr uint32_t JITTERED_MOTION = 1u << 2;
inline constexpr uint32_t INVERTED_DEPTH = 1u << 3;
inline constexpr uint32_t AUTO_EXPOSURE = 1u << 5;
inline constexpr uint32_t DYNAMIC_RESOLUTION = 1u << 6;
inline constexpr uint32_t UPSCALING_ONLY = 1u << 9;
inline constexpr uint32_t HDR_UPSCALE_SDR_OUTPUT = 1u << 10;
inline constexpr uint32_t INTERPOLATION_ONLY = 1u << 13;

struct Extent {
  uint32_t width, height;
};
template <size_t Count>
struct Backend {
  std::array<uintptr_t, Count> callbacks;
  void* scratch;
  size_t bytes;
  void* device;
};
using Interface = Backend<26>;
using LegacyInterface = Backend<16>;

template <typename Table>
struct Creation {
  uint32_t flags;
  Extent max_render, max_upscale, display;
  Table shared, upscaling, interpolation;
  void* message;
  uint32_t back_buffer_format;
};
template <typename Table>
struct UpscalerCreation {
  uint32_t flags;
  Extent max_render, max_upscale;
  void* message;
  Table upscaling;
};
static_assert(sizeof(Interface) == 232 && offsetof(Interface, device) == 224);
static_assert(sizeof(Creation<Interface>) == 744 && offsetof(Creation<Interface>, upscaling) == 264);
static_assert(sizeof(UpscalerCreation<Interface>) == 264 && offsetof(UpscalerCreation<Interface>, upscaling) == 32);
static_assert(sizeof(LegacyInterface) == 152 && offsetof(LegacyInterface, device) == 144);
static_assert(sizeof(Creation<LegacyInterface>) == 504 && offsetof(Creation<LegacyInterface>, upscaling) == 184);
static_assert(sizeof(UpscalerCreation<LegacyInterface>) == 184 && offsetof(UpscalerCreation<LegacyInterface>, upscaling) == 32);

struct Image {
  void* resource;
  uint32_t type, format, width, height, depth, mips, flags, usage, state;
  wchar_t name[64];
};
struct Parameters {
  float jitter_x, jitter_y, scale_x, scale_y;
  Extent render, upscale;
  uint8_t sharpen;
  float sharpness, milliseconds, pre_exposure;
  uint8_t reset;
  float near_z, far_z, vertical_fov, meters;
  uint32_t flags;
};
struct Dispatch {
  void* commands;
  Image color, depth, motion, exposure, reactive, transparency, output;
  Parameters values;
  uint64_t frame_id;
};
struct UpscalerDispatch {
  void* commands;
  Image color, depth, motion, exposure, reactive, transparency;
  Image dilated_depth, dilated_motion, reconstructed_depth, output;
  Parameters values;
};
static_assert(sizeof(Image) == 176 && offsetof(Image, state) == 40);
static_assert(sizeof(Parameters) == 72 && offsetof(Parameters, reset) == 48);
static_assert(sizeof(Dispatch) == 1320 && offsetof(Dispatch, values) == 1240);
static_assert(sizeof(UpscalerDispatch) == 1840 && offsetof(UpscalerDispatch, values) == 1768);

}  // namespace renodx::addons::dlss5::sr::fsr3::abi
