// Copyright (C) 2026
// SPDX-License-Identifier: MIT

#include "codec_math.hlsli"
#include "hdr_brightness.hlsli"
#include "look_accumulation.hlsli"

Texture2D<float4> Proxy : register(t0);
Texture2D<float4> NeuralOrScale : register(t1);
Texture2D<float2> Motion : register(t2);
Texture2D<float> Depth : register(t3);
Texture2D<float4> Original : register(t4);
RWTexture2D<float4> Target : register(u0);
// 32 bytes/pixel: float4(log2 edit RGB, valid guide), float4(linear P RGB, depth).
RWByteAddressBuffer Anchor : register(u1);
RWByteAddressBuffer PreviousMotion : register(u2);  // float2 render-pixel displacement
RWByteAddressBuffer Validity : register(u3);        // uint 0 invalid, 1 valid
RWTexture2D<float2> ComposedMotion : register(u4);
RWByteAddressBuffer History0 : register(u5);
RWByteAddressBuffer History1 : register(u6);
RWByteAddressBuffer History2 : register(u7);
RWByteAddressBuffer History3 : register(u8);

cbuffer ReuseConstants : register(b0) {
  uint2 Size;
  uint2 MotionSize;
  float2 MotionScale;
  uint Phase;
  uint ColorUsesGuideRaster;
  float2 RasterOffset;
  float2 PreviousMotionOffset;
  uint2 OutputSize;
  float2 AnchorRasterDelta;
  uint ColorDomain;
  uint HistoryVersion0;
  uint HistoryVersion1;
  uint HistoryVersion2;
  uint HistoryVersion3;
  uint SelectionIntersection;  // History3: 1 initializes the output grid, 2 only clears invalid pixels.
  float HdrBrightnessStrength;
  float HdrWhite;
  float FrameDivisor;
};

// Matches edit_reuse::ColorDomain.
static const uint kLinearTerminal = 1u;
static const uint kLayerProxy = 2u;
static const float kEditFloor = 1.0 / 1024.0;
static const float kReferenceFullConfidence = exp2(-0.125);  // max channel difference, in stops
static const float kReferenceZeroConfidence = exp2(-0.375);

void InvalidateAccumulationPixel(RWByteAddressBuffer history, uint expected, uint2 pixel) {
  const uint owner_address = AccumulationTileAddress(Size, pixel / 16u, 12u);
  [branch] if (expected == 0u) return;
  if (history.Load(owner_address) == expected) {
    uint old;
    history.InterlockedAnd((pixel.y * Size.x + pixel.x) * 12u + 8u, ~kTemporalEditValid, old);
  }
}

[numthreads(8, 8, 1)]
void main(uint3 dispatch_id : SV_DispatchThreadID) {
  const uint2 pixel = dispatch_id.xy;
  if (Phase == 2u || Phase == 3u) {
    if (any(pixel >= MotionSize)) return;
    const uint address = (pixel.y * MotionSize.x + pixel.x) * 8u;
    const float2 d1 = Motion.Load(int3(pixel, 0)) * MotionScale;
    if (Phase == 3u) {
      PreviousMotion.Store2(address, asuint(d1));
      return;
    }
    const float2 previous = float2(pixel) + d1 + PreviousMotionOffset - RasterOffset;
    float2 d2 = 0.0;
    if (all(isfinite(previous)) && all(previous >= 0.0) && all(previous <= float2(MotionSize - 1u))) {
      const uint2 lo = uint2(floor(previous));
      const uint2 hi = min(lo + 1u, MotionSize - 1u);
      const float2 f = frac(previous);
      const float2 a = asfloat(PreviousMotion.Load2((lo.y * MotionSize.x + lo.x) * 8u));
      const float2 b = asfloat(PreviousMotion.Load2((lo.y * MotionSize.x + hi.x) * 8u));
      const float2 c = asfloat(PreviousMotion.Load2((hi.y * MotionSize.x + lo.x) * 8u));
      const float2 d = asfloat(PreviousMotion.Load2((hi.y * MotionSize.x + hi.x) * 8u));
      d2 = lerp(lerp(a, b, f.x), lerp(c, d, f.x), f.y);
    }
    const float2 composed = (d1 + d2) / MotionScale;
    ComposedMotion[pixel] = all(isfinite(composed)) ? composed : 0.0;
    return;
  }
  if (Phase == 4u) {
    if (any(pixel >= OutputSize)) return;
    bool valid;
    if (all(Size == OutputSize)) {
      valid = Validity.Load((pixel.y * Size.x + pixel.x) * 4u) != 0u;
    } else {
      // Match v6 Resolve's decoded-linear bilinear footprint, including its
      // clamped base coordinate and zero-weight edge taps.
      const float2 pos = ((float2(pixel) + 0.5) * float2(Size)) / float2(OutputSize) - 0.5;
      const int2 max_coord = int2(Size) - int2(1, 1);
      const int2 b0 = clamp(int2(floor(pos)), int2(0, 0), max_coord);
      const int2 b1 = min(b0 + int2(1, 1), max_coord);
      const float2 f = saturate(pos - float2(b0));
      const int2 taps[4] = {b0, int2(b1.x, b0.y), int2(b0.x, b1.y), b1};
      const float weights[4] = {(1.0 - f.x) * (1.0 - f.y), f.x * (1.0 - f.y), (1.0 - f.x) * f.y, f.x * f.y};
      valid = true;
      for (uint tap = 0u; tap < 4u; ++tap) {
        if (weights[tap] <= 0.0) continue;
        valid = valid && Validity.Load((uint(taps[tap].y) * Size.x + uint(taps[tap].x)) * 4u) != 0u;
      }
    }
    if (SelectionIntersection != 0u && (SelectionIntersection == 1u || !valid)) {
      History3.Store((pixel.y * OutputSize.x + pixel.x) * 4u, valid ? 1u : 0u);
    }
    if (!valid) {
      Target[pixel] = Original.Load(int3(pixel, 0));
      // Each existing layer selection can force the group to original. Clear
      // the same pixel in every candidate, so a later refresh cannot restore
      // an edit that the group actually declined. Old list replays own no
      // bytes in a newer candidate.
      if (SelectionIntersection == 0u) {
        InvalidateAccumulationPixel(History0, HistoryVersion0, pixel);
        InvalidateAccumulationPixel(History1, HistoryVersion1, pixel);
        InvalidateAccumulationPixel(History2, HistoryVersion2, pixel);
        InvalidateAccumulationPixel(History3, HistoryVersion3, pixel);
      }
    }
    return;
  }
  // APPLY reads current Motion. It does not consume PreviousMotion until the next frame.
  if (Phase == 6u && all(pixel < MotionSize)) {
    const uint address = (pixel.y * MotionSize.x + pixel.x) * 8u;
    PreviousMotion.Store2(address, asuint(Motion.Load(int3(pixel, 0)) * MotionScale));
  }
  if (any(pixel >= Size)) return;
  const uint index = pixel.y * Size.x + pixel.x;
  const float2 guide_offset = (ColorUsesGuideRaster != 0u ? 0.0 : RasterOffset);
  const float2 guide_position = (float2(pixel) + 0.5) * float2(MotionSize) / float2(Size) + guide_offset;
  const bool guide_valid = all(guide_position >= 0.0) && all(guide_position < float2(MotionSize));
  const uint2 guide = uint2(clamp(floor(guide_position), 0.0, float2(MotionSize - 1u)));
  const float depth = Depth.Load(int3(guide, 0));
  const float4 encoded = Proxy.Load(int3(pixel, 0));
  const bool linear_color = ColorDomain == kLinearTerminal;
  const float3 reference = (linear_color ? encoded.rgb : SrgbDecode(encoded.rgb));
  if (Phase == 0u) {
    const float3 result = NeuralOrScale.Load(int3(pixel, 0)).rgb;
    const float3 neural = (linear_color ? result : SrgbDecode(result));
    const float3 log_reference = log2(max(reference, kEditFloor));
    const float3 edit = log2(max(neural, kEditFloor)) - log_reference;
    const uint3 reference_exponent = asuint(reference) & 0x7f800000u;
    const bool valid = guide_valid && all(reference_exponent != 0x7f800000u)
        && (!linear_color || (all(reference >= kEditFloor) && all(isfinite(neural)) && all(neural >= 0.0)));
    Anchor.Store4(index * 32u, asuint(float4(edit, valid ? 1.0 : 0.0)));
    Anchor.Store4(index * 32u + 16u, asuint(float4(reference, depth)));
    return;
  }
  const float2 d = (Motion.Load(int3(guide, 0)) * MotionScale + AnchorRasterDelta) * float2(Size) / float2(MotionSize);
  const float2 previous = float2(pixel) + d;
  bool valid = guide_valid && all(isfinite(previous)) && all(previous >= 0.0) && all(previous <= float2(Size - 1u))
      && isfinite(depth) && all(isfinite(reference)) && all(reference >= kEditFloor);
  float3 edit = 0.0;
  if (valid) {
    const uint2 lo = uint2(floor(previous));
    const uint2 hi = min(lo + 1u, Size - 1u);
    const uint2 taps[4] = {lo, uint2(hi.x, lo.y), uint2(lo.x, hi.y), hi};
    const float2 f = frac(previous);
    const float weights[4] = {(1.0 - f.x) * (1.0 - f.y), f.x * (1.0 - f.y), (1.0 - f.x) * f.y, f.x * f.y};
    float3 warped_reference = 0.0;
    for (uint tap = 0u; tap < 4u; ++tap) {
      if (weights[tap] <= 0.0) continue;
      const uint address = (taps[tap].y * Size.x + taps[tap].x) * 32u;
      const float4 cached_edit = asfloat(Anchor.Load4(address));
      const float4 cached = asfloat(Anchor.Load4(address + 16u));
      valid = valid && cached_edit.a > 0.5 && all(isfinite(cached)) && all(isfinite(cached_edit))
          && abs(depth - cached.a) <= 0.01 + 0.02 * abs(depth);
      edit += weights[tap] * cached_edit.rgb;
      warped_reference += weights[tap] * cached.rgb;
    }
    // Match the same bilinear footprint used for the edit. Testing each tap
    // against the current pixel rejects correctly warped high-contrast detail.
    const float3 comparison = max(warped_reference, kEditFloor);
    const float3 match = min(reference, comparison) / max(reference, comparison);
    const float weakest_channel = min(match.r, min(match.g, match.b));
    // A small color mismatch should fade the edit instead of punching a
    // hole. Large changes still select the exact current color below.
    const float confidence = smoothstep(kReferenceZeroConfidence, kReferenceFullConfidence, weakest_channel);
    valid = valid && confidence > 0.0;
    edit *= confidence;
  }
  // A neutral layer passes its current proxy through exactly. Only a failed
  // reprojection may discard the other layers' valid edits at final resolve.
  // Single and final-color anchors retain exact original selection for zero edits.
  const bool has_edit = any(abs(edit) > 1e-6);
  const float3 applied = reference * exp2(edit);
  valid = valid && (has_edit || ColorDomain == kLayerProxy)
      && (!linear_color || (all(isfinite(applied)) && all(applied <= 65504.0)));
  float3 neural = (valid && has_edit ? (linear_color ? applied : SrgbEncode(applied)) : encoded.rgb);
  // Terminal reuse skips resolve and commit. The anchor was already protected
  // on capture, so only constrain edits outside the current source's bounds.
  if (linear_color && valid && has_edit && HdrBrightnessStrength > 0.0) {
    const float divisor = FrameDivisor > 0.0 ? FrameDivisor : max(NeuralOrScale.Load(int3(0, 0, 0)).r, 1e-8);
    neural = LimitTransportedHdrEdit(reference, applied, HdrWhite, divisor, HdrBrightnessStrength);
  }
  Target[pixel] = float4(neural, encoded.a);
  Validity.Store(index * 4u, valid ? 1u : 0u);
}
