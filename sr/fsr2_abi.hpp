/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>

namespace renodx::addons::dlss5::sr::fsr2::abi {

// Public standalone FSR2 x64 ABI (GPUOpen-Effects/FidelityFX-FSR2,
// v2.0.1 through v2.2.1). The later FidelityFX SDK uses a different
// backend interface despite retaining the three context export names.
struct Extent {
  uint32_t width, height;
};
struct Interface {
  std::array<uintptr_t, 12> callbacks;
  void* scratch;
  size_t bytes;
};
struct Creation {
  uint32_t flags;
  Extent maximum, display;
  Interface backend;
  void* device;
};
static_assert(offsetof(Creation, backend) == 24 && offsetof(Creation, device) == 136);

struct Image {
  void* resource;
  uint32_t type, format, width, height, depth, mips, flags, state;
  uint8_t is_depth;
  uint64_t mapping;
};
struct Metadata {
  uint32_t type, format, width, height, depth, mips;

  bool Texture2D() const noexcept {
    return type == 2 && width != 0 && height != 0 && width <= 16384 && height <= 16384
        && depth == 1 && mips > 0 && mips <= 15;
  }
};
struct Parameters {
  float jitter_x, jitter_y, scale_x, scale_y;
  Extent render;
  uint8_t sharpen;
  float sharpness, milliseconds, pre_exposure;
  uint8_t reset;
  float near_z, far_z, vertical_fov;
};
static_assert(sizeof(Image) == 56 && offsetof(Image, state) == 36 && offsetof(Image, mapping) == 48);
static_assert(sizeof(Parameters) == 56 && offsetof(Parameters, reset) == 40);

inline constexpr size_t COMPACT = sizeof(Image);
inline constexpr size_t NAMED = COMPACT + 64 * sizeof(wchar_t);
inline constexpr size_t IMAGE_COUNT = 7;
inline constexpr size_t MINIMUM_DISPATCH = sizeof(void*) + IMAGE_COUNT * COMPACT + sizeof(Parameters);
static_assert(MINIMUM_DISPATCH == 456 && NAMED == 184);

struct Request {
  const std::byte* bytes;
  size_t stride;

  // Graph backends can store arbitrary engine handles. Keep the metadata
  // path independent of both the resource and the command-list fields.
  Metadata Describe(size_t index) const noexcept {
    Metadata info;
    const auto offset = sizeof(void*) + index * stride + stride - sizeof(Image) + offsetof(Image, type);
    std::memcpy(&info, bytes + offset, sizeof(info));
    return info;
  }

  // 2.0 release omits the debug name after the texture pointer. Later
  // releases keep it. Never interpret the name as a pointer or a string.
  Image Read(size_t index) const noexcept {
    Image image;
    const auto* input = bytes + sizeof(void*) + index * stride;
    std::memcpy(&image.resource, input, sizeof(void*));
    constexpr auto fields = sizeof(Image) - offsetof(Image, type);
    std::memcpy(reinterpret_cast<std::byte*>(&image) + offsetof(Image, type), input + stride - fields, fields);
    return image;
  }

  // Test both possible color/depth pairs inside the *shortest* descriptor.
  // The backend owns the actual handles. No resource access occurs here.
  static size_t Identify(const void* input) noexcept {
    static_assert(sizeof(void*) + 2 * NAMED <= MINIMUM_DISPATCH);
    const auto matches = [&](size_t size) {
      const Request candidate{static_cast<const std::byte*>(input), size};
      return candidate.Describe(0).Texture2D() && candidate.Describe(1).Texture2D();
    };
    const bool compact = matches(COMPACT);
    const bool named = matches(NAMED);
    return compact == named ? 0 : (compact ? COMPACT : NAMED);
  }

  size_t ParameterOffset() const noexcept { return sizeof(void*) + IMAGE_COUNT * stride; }

  Parameters Values() const noexcept {
    Parameters values;
    std::memcpy(&values, bytes + ParameterOffset(), sizeof(values));
    return values;
  }

  template <typename Forward>
  int32_t WithReset(Forward forward) const {
    // 2.1 and 2.2 have identical public signatures. Only copy through
    // vertical FOV. On the first frame returning to FSR, 2.2's optional
    // meter conversion and automatic reactive pass take the SDK defaults.
    // Neither write into a const game descriptor nor read a 2.1 tail.
    constexpr size_t MAX_PREFIX = sizeof(void*) + IMAGE_COUNT * NAMED + sizeof(Parameters);
    constexpr size_t OPTIONAL_TAIL = 8 + NAMED + 4 * sizeof(float);
    alignas(8) std::array<std::byte, MAX_PREFIX + OPTIONAL_TAIL> local{};
    std::memcpy(local.data(), bytes, ParameterOffset() + sizeof(Parameters));
    local[ParameterOffset() + offsetof(Parameters, reset)] = std::byte{1};
    return forward(local.data());
  }
};

inline bool Valid(const Parameters& values, Extent maximum, Extent display) noexcept {
  return values.render.width != 0 && values.render.height != 0
      && values.render.width <= maximum.width && values.render.height <= maximum.height
      && values.render.width <= display.width && values.render.height <= display.height
      && std::isfinite(values.scale_x) && std::isfinite(values.scale_y)
      && values.scale_x != 0.f && values.scale_y != 0.f
      && std::isfinite(values.jitter_x) && std::isfinite(values.jitter_y)
      && std::isfinite(values.pre_exposure) && values.pre_exposure >= 0.f
      && std::isfinite(values.milliseconds) && values.milliseconds >= 0.f && values.reset <= 1;
}

inline constexpr uint32_t HDR = 1u << 0;
inline constexpr uint32_t DISPLAY_MOTION = 1u << 1;
inline constexpr uint32_t JITTERED_MOTION = 1u << 2;
inline constexpr uint32_t INVERTED_DEPTH = 1u << 3;
inline constexpr uint32_t AUTO_EXPOSURE = 1u << 5;
inline constexpr uint32_t DYNAMIC_RESOLUTION = 1u << 6;
inline constexpr int32_t BACKEND_ERROR = static_cast<int32_t>(0x8000000du);
using CreateFn = int32_t (*)(void*, const void*);
using DispatchApiFn = int32_t (*)(void*, const void*);
using DestroyFn = int32_t (*)(void*);

}  // namespace renodx::addons::dlss5::sr::fsr2::abi
