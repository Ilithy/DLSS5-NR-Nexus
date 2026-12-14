/*
 * Copyright (C) 2026
 * SPDX-License-Identifier: MIT
 */
#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <span>

namespace native_hdr_pair {

struct ColorSample {
  std::array<float, 3> scene;
  std::array<float, 4> ui;
  std::array<uint32_t, 3> hudless, backbuffer;
};

struct Profile {
  float gamma = 0.f;
  float white = 0.f;
  float bt709 = 0.f;
  float straight = 0.f;
};
static_assert(sizeof(Profile) == 16);

inline Profile Calibrate(std::span<const ColorSample> samples) {
  using Rgb = std::array<float, 3>;
  const auto normalized = [](float v) { return v >= 0.f && v <= 1.f; };
  // Only the common [0,1] range is independent of highlight roll-off and
  // negative clipping. Require two distinct, visible translucent blends.
  const ColorSample* partial = nullptr;
  bool varied = false;
  for (const auto& sample : samples) {
    if (!std::ranges::all_of(sample.ui, normalized)) return {};
    for (size_t i = 0; i < 3; ++i) {
      if (!std::isfinite(sample.scene[i]) || sample.hudless[i] > 1023 || sample.backbuffer[i] > 1023) return {};
    }
    const float alpha = sample.ui[3];
    if (alpha == 0.f && sample.hudless != sample.backbuffer) return {};
    if (alpha > 0.f && alpha < 1.f && sample.hudless != sample.backbuffer
        && std::ranges::all_of(sample.scene, normalized)) {
      if (partial && (partial->hudless != sample.hudless || partial->ui != sample.ui)) varied = true;
      partial = &sample;
    }
  }
  if (!varied) return {};

  // Invert the ST 2084 bins once. One 10-bit code covers rounding at the
  // output (half a code) and the intermediate FP16 blend and PQ arithmetic.
  static const auto nits = [] {
    std::array<float, 1024> table{};
    for (size_t i = 0; i < table.size(); ++i) {
      const double e = std::pow(i / 1023., 32. / 2523.);
      const double v = std::max(e - 3424. / 4096., 0.) / (2413. / 128. - 2392. / 128. * e);
      table[i] = static_cast<float>(10000. * std::pow(v, 16384. / 2610.));
    }
    return table;
  }();
  const auto constrain = [](Rgb rgb, const std::array<uint32_t, 3>& codes, float gamma, bool bt709,
                            float& lower, float& upper) {
    if (gamma != 1.f) {
      for (auto& v : rgb) v = std::pow(v, gamma);
    }
    if (bt709) {
      const auto [r, g, b] = rgb;
      rgb = {.62740390f * r + .32928304f * g + .04331307f * b,
             .06909729f * r + .91954040f * g + .01136232f * b,
             .01639144f * r + .08801331f * g + .89559525f * b};
    }
    for (size_t i = 0; i < 3; ++i) {
      const auto q = codes[i];
      if (rgb[i] == 0.f) {
        if (q > 1) return false;
        continue;
      }
      lower = std::max(lower, nits[q ? q - 1 : 0] / rgb[i]);
      if (q < 1023) upper = std::min(upper, nits[q + 1] / rgb[i]);
      if (lower > upper) return false;
    }
    return true;
  };

  // Each observed channel bounds the same diffuse white in nits. Reject
  // underdetermined transfers even if a UI layer could break the tie.
  Profile profile;
  for (float gamma : {1.f, 2.2f, 2.4f}) {
    for (bool bt709 : {false, true}) {
      float lower = 0.f, upper = 10000.f;
      bool fits = true;
      for (const auto& sample : samples) {
        if (!std::ranges::all_of(sample.scene, normalized)) continue;
        fits = constrain(sample.scene, sample.hudless, gamma, bt709, lower, upper);
        if (!fits) break;
      }
      if (!fits || lower == 0.f || upper == 10000.f) continue;
      if (profile.gamma != 0.f) return {};
      profile = {gamma, (lower + upper) * .5f, static_cast<float>(bt709)};
    }
  }
  if (profile.gamma == 0.f) return {};

  const auto matches = [&](bool straight) {
    float lower = profile.white, upper = profile.white;
    for (const auto& sample : samples) {
      const float alpha = sample.ui[3];
      if (alpha == 0.f || !std::ranges::all_of(sample.scene, normalized)) continue;
      Rgb mixed;
      for (size_t i = 0; i < 3; ++i) {
        mixed[i] = sample.scene[i] * (1.f - alpha) + sample.ui[i] * (straight ? alpha : 1.f);
      }
      if (!constrain(mixed, sample.backbuffer, profile.gamma, profile.bt709 != 0.f, lower, upper)) return false;
    }
    return true;
  };
  const bool straight = matches(true);
  if (straight == matches(false)) return {};
  profile.straight = static_cast<float>(straight);
  return profile;
}

}  // namespace native_hdr_pair
