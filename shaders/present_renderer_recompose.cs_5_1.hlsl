/*
 * Copyright (C) 2026
 * SPDX-License-Identifier: MIT
 */

#include "v6_color.hlsli"

Texture2D<float4> original_back : register(t0);
Texture2D<float4> original_hudless : register(t1);
Texture2D<float4> edited_hudless : register(t2);
Texture2D<float4> scene : register(t3);
Texture2D<float4> ui_layer : register(t4);
RWTexture2D<float4> composed_back : register(u0);

cbuffer ColorConstants : register(b0) {
  uint2 size;
  uint2 padding;
  float gamma;
  float white;
  float bt709;
  float straight;
};

float3 SignedPower(float3 color, float power) {
  return sign(color) * pow(abs(color), power);
}

float3 DisplayLinear(float3 pq) {
  const float3 light = PQToLinear(pq) * (10000.f / white);
  return bt709 ? Bt2020ToBt709(light) : light;
}

float3 DisplayCode(float3 value) {
  const float3 light = SignedPower(value, gamma);
  return LinearToPQ((bt709 ? Bt709ToBt2020(light) : light) * (white / 10000.f));
}

[numthreads(16, 16, 1)]
void main(uint3 id : SV_DispatchThreadID) {
  if (any(id.xy >= size)) return;
  const int3 coord = int3(id.xy, 0);
  const float4 back = original_back.Load(coord);
  const float3 original = original_hudless.Load(coord).rgb;
  const float3 edited = edited_hudless.Load(coord).rgb;
  const float4 ui = ui_layer.Load(coord);
  if (ui.a >= 1.f || all(original == edited)) {
    composed_back[id.xy] = back;
    return;
  }
  if (ui.a == 0.f && (straight || all(ui.rgb == 0.f))) {
    composed_back[id.xy] = float4(all(original == back.rgb) ? edited : back.rgb, back.a);
    return;
  }

  // Preserve the FP16 scene's sub-code precision, including signed light
  // lost at the PQ boundary. Transfer only the change made by NR.
  const float3 before = scene.Load(coord).rgb;
  const float3 delta = DisplayLinear(edited) - DisplayLinear(original);
  float3 after = SignedPower(SignedPower(before, gamma) + delta, 1.f / gamma);
  // The sub-code residual can push an in-gamut edit below black. Prefer
  // the nonnegative reconstruction only if it reproduces all three H codes.
  [branch] if (all(before >= 0.f) && any(after < 0.f)) {
    const float3 positive = max(after, 0.f);
    if (all(abs(DisplayCode(positive) - edited) < .5f / 1023.f)) after = positive;
  }
  const float3 overlay = straight ? ui.rgb * ui.a : ui.rgb;
  const float transmission = 1.f - ui.a;
  // A compositor may clamp scene highlights under UI. Measure how much
  // of the out-of-range light survived in this particular backbuffer.
  const float3 overflow = transmission * (before - saturate(before));
  const float3 base = overlay + transmission * saturate(before);
  const float3 observed = SignedPower(DisplayLinear(back.rgb), 1.f / gamma);
  const float norm = dot(overflow, overflow);
  const float keep = norm > 0.f ? saturate(dot(overflow, observed - base) / norm) : 1.f;
  const float3 predicted = base + keep * overflow;
  // Reject a local mismatch even if the sampled rows fit. Two rounded
  // 10-bit conversions can differ by one code each.
  if (any(!isfinite(before)) || any(abs(DisplayCode(predicted) - back.rgb) > 2.f / 1023.f)) {
    composed_back[id.xy] = back;
    return;
  }
  const float3 mixed = overlay + transmission * lerp(saturate(after), after, keep);
  composed_back[id.xy] = float4(DisplayCode(f16tof32(f32tof16(mixed))), back.a);
}
