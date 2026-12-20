// Copyright (C) 2026. SPDX-License-Identifier: MIT
#include "v6_color.hlsli"

Texture2D<float4> Source : register(t0);
Texture2D<float4> Scene : register(t1);
RWTexture2D<float4> Target : register(u0);
SamplerState LinearClamp : register(s0);

cbuffer Video : register(b0) {
  uint Operation;
};

// scRGB is linear BT.709/D65 at 80 nits per unit. Transform before
// restricting the PQ proxy to its representable BT.2020 gamut.
static const float PQ_PEAK = 10000.0 / 80.0;
static const float PQ_WHITE = 0.580689;

float4 FiniteScene(float4 value) {
  return (asuint(value) & 0x7f800000u) == 0x7f800000u ? 0.0 : value;
}

float Peak(float3 value) {
  return max(value.r, max(value.g, value.b));
}

// Model sharpening in PQ can turn a small code overshoot into a very
// bright flash. Keep the local source peak above HDR reference white
// (BT.2408, 203 nits), scaling all channels together in linear BT.2020.
// Work in the source's own domain until a correction is needed.
float LocalPeak(float2 uv, int2 size, bool same, bool sc_rgb) {
  const int2 start = int2(floor(uv * size - (same ? 1.0 : 0.5)));
  const int taps = same ? 3 : 2;
  float limit = sc_rgb ? 203.0 / 10000.0 : PQ_WHITE;
  [loop]
  for (int y = 0; y < taps; ++y) {
    [loop]
    for (int x = 0; x < taps; ++x) {
      const int2 pos = clamp(start + int2(x, y), 0, size - 1);
      const float4 sample_color = Scene.Load(int3(pos, 0));
      const float3 color = sc_rgb ? Bt709ToBt2020(FiniteScene(sample_color).rgb) / PQ_PEAK : sample_color.rgb;
      limit = max(limit, Peak(color));
    }
  }
  return limit;
}

[RootSignature("RootConstants(num32BitConstants=1, b0),"
               "DescriptorTable(SRV(t0, numDescriptors=2), UAV(u0)),"
               "StaticSampler(s0, filter=FILTER_MIN_MAG_LINEAR_MIP_POINT,"
               "addressU=TEXTURE_ADDRESS_CLAMP, addressV=TEXTURE_ADDRESS_CLAMP)")]
[numthreads(8, 8, 1)]
void main(uint3 id : SV_DispatchThreadID) {
  uint2 size;
  Target.GetDimensions(size.x, size.y);
  if (any(id.xy >= size)) return;
  const float2 uv = (float2(id.xy) + 0.5) / float2(size);
  if (Operation == 0) {
    Target[id.xy] = Source.SampleLevel(LinearClamp, uv, 0);
  } else if (Operation == 1) {
    const float4 scene = FiniteScene(Source.Load(int3(id.xy, 0)));
    Target[id.xy] = float4(LinearToPQ(Bt709ToBt2020(scene.rgb) / PQ_PEAK), 1.0);
  } else {
    // Carry the unrepresentable part of scRGB around the model. Preserve
    // original alpha independently of the two-bit alpha in the PQ proxy.
    uint2 source_size;
    Scene.GetDimensions(source_size.x, source_size.y);
    const bool same = all(source_size == size);
    const float4 scene = FiniteScene(same
        ? Scene.Load(int3(id.xy, 0)) : Scene.SampleLevel(LinearClamp, uv, 0));
    const float3 signal = Source.Load(int3(id.xy, 0)).rgb;
    const bool sc_rgb = Operation == 2;
    float3 color = sc_rgb ? PQToLinear(signal) : signal;
    [branch]
    if (Peak(signal) > PQ_WHITE) {
      const float limit = LocalPeak(uv, int2(source_size), same, sc_rgb);
      [branch]
      if (Peak(color) > limit) {
        const float3 light = sc_rgb ? color : PQToLinear(color);
        const float ceiling = sc_rgb ? limit : PQToLinear(limit.xxx).r;
        const float3 limited = light * (ceiling / Peak(light));
        color = sc_rgb ? limited : LinearToPQ(limited);
      }
    }
    if (!sc_rgb) {
      Target[id.xy] = float4(color, scene.a);
      return;
    }
    const float3 original = Bt709ToBt2020(scene.rgb);
    const float3 residual = original - clamp(original, 0.0, PQ_PEAK);
    Target[id.xy] = float4(clamp(Bt2020ToBt709(color * PQ_PEAK + residual), -65504.0, 65504.0), scene.a);
  }
}
