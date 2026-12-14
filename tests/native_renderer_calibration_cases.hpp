/*
 * Copyright (C) 2026
 * SPDX-License-Identifier: MIT
 */
#pragma once

// Included inside native_renderer_source_cases.
inline void CheckCalibration() {
  using native_hdr_pair::Calibrate;
  using native_hdr_pair::ColorSample;
  using native_hdr_pair::Profile;
  std::array<ColorSample, 5> samples{{
      {{.125f, .5f, .25f}, {.125f, .25f, .0625f, .5f}, {}, {}},
      {{.5f, .125f, .75f}, {.125f, .0625f, .1875f, .25f}, {}, {}},
      {{.25f, .375f, .625f}, {.375f, .125f, .5f, .75f}, {}, {}},
      {{.625f, .5f, .25f}, {.25f, .375f, .125f, 1.f}, {}, {}},
      {{.5f, .75f, .375f}, {}, {}, {}},
  }};
  // Independent forward ST 2084 vectors rounded to 10-bit RGB.
  using Codes = std::array<std::array<uint32_t, 3>, 5>;
  const auto verify = [&](Profile expected, const Codes& h, const Codes& b) {
    for (size_t i = 0; i < samples.size(); ++i) {
      samples[i].hudless = h[i];
      samples[i].backbuffer = b[i];
    }
    const auto actual = Calibrate(samples);
    Check(actual.gamma == expected.gamma && actual.bt709 == expected.bt709
              && actual.straight == expected.straight && std::abs(actual.white - expected.white) < 2.f,
          "recover the measured transfer, gamut, diffuse white and alpha convention");
  };
  verify({2.2f, 160.f, 1.f, 0.f},
         {{{327, 409, 306}, {389, 252, 493}, {330, 357, 456}, {445, 419, 313}, {452, 498, 384}}},
         {{{335, 409, 276}, {390, 265, 493}, {369, 286, 464}, {314, 354, 223}, {452, 498, 384}}});
  std::swap(samples[0].backbuffer, samples[1].backbuffer);
  Check(!Calibrate(samples).gamma, "reject a mismatched composite");
  verify({2.4f, 240.f, 0.f, 1.f},
         {{{180, 441, 295}, {441, 180, 539}, {295, 377, 494}, {494, 441, 295}, {441, 539, 377}}},
         {{{180, 377, 213}, {394, 162, 488}, {358, 243, 455}, {295, 377, 180}, {441, 539, 377}}});
  std::swap(samples[0].hudless, samples[1].hudless);
  Check(!Calibrate(samples).gamma, "reject a mismatched scene");
  verify({1.f, 100.f, 1.f, 1.f},
         {{{387, 445, 392}, {426, 345, 482}, {404, 421, 468}, {463, 452, 395}, {464, 488, 431}}},
         {{{369, 418, 354}, {407, 332, 462}, {402, 366, 450}, {397, 420, 340}, {464, 488, 431}}});
  Check(!Calibrate(std::span(samples).last(2)).gamma, "opaque and transparent UI cannot identify alpha blending");
  samples[0].ui[0] = 1.f;
  Check(!Calibrate(samples).gamma, "reject an unrelated UI image");
  const Codes shadow{{{326, 380, 331}, {399, 320, 454}, {286, 300, 340}, {}, {464, 488, 431}}};
  for (size_t i = 0; i < samples.size(); ++i) {
    samples[i].ui = {0.f, 0.f, 0.f, samples[i].ui[3]};
    samples[i].backbuffer = shadow[i];
  }
  Check(!Calibrate(samples).gamma, "black translucent UI fits both alpha conventions");
}
