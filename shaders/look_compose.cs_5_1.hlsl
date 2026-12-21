/*
 * Copyright (C) 2026
 * SPDX-License-Identifier: MIT
 */

#define NR_LOOK_COMPOSE 1
#include "look_common.hlsli"
#include "look_accumulation.hlsli"
#if defined(NR_LOOK_CHAIN_EXIT)
#include "v6_color.hlsli"
#include "hdr_brightness.hlsli"
// look::SetChainHdrBrightness packs the chain-only controls.
#define ChainHdrStrength MaxDarken
#define ChainHdrWhite ColourGain
#define ChainHdrDivisor HueGain
#endif

VK_BINDING(16) Texture2D<float> EstimatedConfidence : register(t6);
VK_BINDING(17) Texture2D<float4> ActualControlMask : register(t7);

#ifdef RENODX_VULKAN
VK_BINDING(18) RWTexture2D<uint> HistoryWriteTags;
VK_BINDING(19) RWTexture2D<uint> HistoryReadTags;
#else
RWByteAddressBuffer ReuseValidity : register(u12);
#endif

#if defined(NR_EDIT_REUSE_CAPTURE)
Texture2D<float> AnchorDepth : register(t5);
RWByteAddressBuffer EditAnchor : register(u11);

cbuffer EditAnchorConstants : register(b1) {
  uint2 AnchorGuideSize;
  float2 AnchorGuideOffset;
};
#endif

static const uint kTileSide = 18u;
static const uint kTileCount = kTileSide * kTileSide;

struct PreparedEdit {
  float3 encoded;
  float3 proxy_linear;
  float3 proxy_encoded;
  float3 delta;
  float3 guide;
  float transport_guide;
  float motion_quality;
  uint guide_valid;
#if defined(NR_LOOK_CHAIN_EXIT)
  float4 original;
  float alpha;
  float edit_strength;
#endif
};

struct PatchTap {
  float3 delta;
  float3 guide;
  uint guide_valid;
};

groupshared PatchTap CurrentTile[kTileCount];
groupshared uint WriteAccepted;

void CachePatchTap(uint index, PreparedEdit sample) {
  CurrentTile[index].delta = sample.delta;
  CurrentTile[index].guide = sample.guide;
  CurrentTile[index].guide_valid = sample.guide_valid;
}

#if defined(NR_LOOK_CHAIN_EXIT)
float3 DecodeChainColor(float3 encoded) {
  float3 decoded = encoded;
  switch (MidRadius) {
    case 0u: decoded = SrgbDecode(encoded); break;
    case 2u: decoded = PQToLinear(encoded); break;
    case 3u: decoded = SrgbDecodeExtended(encoded); break;
    case 4u: decoded = Bt2020ToBt709(PQToLinear(encoded)); break;
  }
  return decoded;
}

float3 EncodeChainColor(float3 linear_color) {
  float3 encoded = linear_color;
  switch (MidRadius) {
    case 0u: encoded = SrgbEncode(linear_color); break;
    case 2u: encoded = LinearToPQ(linear_color); break;
    case 3u: encoded = SrgbEncodeExtended(linear_color); break;
    case 4u: encoded = LinearToPQ(Bt709ToBt2020(linear_color)); break;
  }
  return encoded;
}

PreparedEdit PrepareCurrent(int2 pixel) {
  PreparedEdit result = (PreparedEdit)0;
  const uint2 base = uint2(asuint(Strength), asuint(Brighten));
  result.original = Reference.Load(int3(pixel + int2(base), 0));
  const float4 raw = Neural.Load(int3(pixel, 0));
  result.encoded = raw.rgb;
  result.alpha = raw.a;
  result.motion_quality = 1.0;
  if ((Flags & kFlagEstimatedConfidence) != 0u) {
    uint2 size;
    EstimatedConfidence.GetDimensions(size.x, size.y);
    const uint2 sample = min(uint2((float2(pixel) + 0.5) * float2(size) / float2(NrSize)), size - 1u);
    const float confidence = EstimatedConfidence.Load(int3(sample, 0));
    result.motion_quality = isfinite(confidence) ? smoothstep(0.20, 0.65, confidence) : 0.0;
  }

  const bool hdr = (Flags & kFlagRefLinear) != 0u;
  const float white = hdr ? HdrGuideWhite : 1.0;
  if (all(isfinite(raw.rgb)) && all(isfinite(result.original.rgb))
      && isfinite(white) && white > 0.0) {
    const float3 base_linear = DecodeChainColor(result.original.rgb);
    const float3 raw_linear = DecodeChainColor(raw.rgb);
    const float3 delta = (raw_linear - base_linear) / white;
    if (all(isfinite(delta)) && all(abs(delta) <= 65504.0)) {
      result.proxy_linear = base_linear;
      result.delta = delta;
      result.guide = hdr ? CompressTemporalGuide(base_linear, white) : result.original.rgb;
      const float3 current_guide = hdr ? CompressTemporalGuide(raw_linear, white) : raw.rgb;
      result.guide_valid = all(isfinite(result.guide)) && all(isfinite(current_guide)) ? 1u : 0u;
      const float3 change = abs(current_guide - result.guide);
      result.edit_strength = smoothstep(0.005, 0.020, max(max(change.r, change.g), change.b));
    }
  }
  return result;
}
#else
float3 ShapeCurrentEdit(int2 pixel, Edit edit, float trim) {
  float base = edit.a;
  float detail = 0.0;
  float middle = 0.0;
  float peak = edit.I;
  float trough = edit.I;
  if ((Flags & kFlagBands) != 0u) {
    const BandSplit bands = BandCoefficients(pixel);
    base = bands.narrow.x * edit.I + bands.narrow.y;
    detail = edit.a - base;
    middle = base - (bands.wide.x * edit.I + bands.wide.y);
    peak = bands.peak;
    trough = bands.trough;
  }
  const float3 shaped = ShapeEdit(edit, base, detail, middle, edit.c, peak, trough);
  return SrgbEncode(edit.n * exp2(edit.t * (shaped * (1.0 - trim) - edit.e)));
}

PreparedEdit PrepareCurrent(int2 pixel) {
  PreparedEdit result = (PreparedEdit)0;
  result.proxy_encoded = Proxy.Load(int3(pixel, 0)).rgb;
  const float3 neural_encoded = Neural.Load(int3(pixel, 0)).rgb;
  result.proxy_linear = SrgbDecode(result.proxy_encoded);
  result.motion_quality = 1.0;
  float reveal_trim = 0.0;
  if ((Flags & kFlagEstimatedConfidence) != 0u) {
    uint2 size;
    EstimatedConfidence.GetDimensions(size.x, size.y);
    const uint2 guide_pixel = min(uint2((float2(pixel) + 0.5) * float2(size) / float2(NrSize)), size - 1u);
    const float confidence = EstimatedConfidence.Load(int3(guide_pixel, 0));
    result.motion_quality = smoothstep(0.20, 0.65, confidence);
    // Ordinary confidence is for history. The signed reveal marker keeps its current-frame protection.
    reveal_trim = confidence < 0.0 ? 0.30 : 0.0;
  }
  if ((Flags & kFlagSpatialNeutral) != 0u && reveal_trim == 0.0) {
    result.encoded = neural_encoded;
  } else {
    result.encoded = ShapeCurrentEdit(pixel, DecodeEdit(result.proxy_linear, SrgbDecode(neural_encoded)), reveal_trim);
  }
  result.delta = SrgbDecode(result.encoded) - result.proxy_linear;
  result.guide = result.proxy_encoded;
  result.guide_valid = all(isfinite(result.proxy_encoded)) && all(isfinite(neural_encoded))
      && all(isfinite(result.encoded)) ? 1u : 0u;
  result.transport_guide = 1.0;

  const bool hdr = (Flags & kFlagRefLinear) != 0u;
  const bool make_guide = hdr && (Flags & kFlagTemporal) != 0u;
  const bool transport = (Flags & kFlagTransport) != 0u;
  if (make_guide || transport) {
    const float2 scale = float2(FullSize) / float2(NrSize);
    const float2 footprint_min = float2(pixel) * scale;
    const float2 footprint_max = min(footprint_min + scale, float2(FullSize));
    const int2 first = int2(floor(footprint_min));
    const int2 last = int2(ceil(footprint_max));
    float3 signed_sum = 0.0;
    float3 positive_sum = 0.0;
    float weight = 0.0;
    for (int y = first.y; y < last.y; ++y) {
      for (int x = first.x; x < last.x; ++x) {
        const float2 overlap = min(float2(x + 1, y + 1), footprint_max)
            - max(float2(x, y), footprint_min);
        const float tap_weight = max(overlap.x, 0.0) * max(overlap.y, 0.0);
        if (tap_weight <= 0.0) continue;
        const float3 source = Reference.Load(int3(x, y, 0)).rgb;
        AddTemporalFootprintTap(hdr ? source : SrgbDecode(source), tap_weight, signed_sum, positive_sum);
        weight += tap_weight;
      }
    }
    if (transport) {
      result.transport_guide = log2(max(Luminance(positive_sum / max(weight, 1e-12)), kGuideFloor));
    }
    if (make_guide) {
      result.guide = CompressTemporalGuide(signed_sum / max(weight, 1e-12), HdrGuideWhite);
      if (!all(isfinite(result.guide)) || weight <= 0.0) result.guide_valid = 0u;
    }
  }
  return result;
}

#endif

uint HistoryTagOffset(uint2 tile, bool masked) {
  return AccumulationTileAddress(NrSize, tile, masked ? 16u : 12u);
}

bool ClaimHistoryTile(uint2 tile, bool masked) {
  uint last;
  // Each threadgroup owns its own texels. Submission ordering and the existing
  // UAV/image barriers provide the order between whole dispatches.
#ifdef RENODX_VULKAN
  InterlockedMax(HistoryWriteTags[tile], HistoryWriteVersion, last);
#else
  HistoryOut.InterlockedMax(HistoryTagOffset(tile, masked), HistoryWriteVersion, last);
#endif
  return last < HistoryWriteVersion;
}

bool HistoryTileMatches(uint2 pixel, bool masked) {
  const uint2 tile = pixel / 16u;
#ifdef RENODX_VULKAN
  return HistoryReadTags[tile] == HistoryReadVersion;
#else
  return HistoryIn.Load(HistoryTagOffset(tile, masked)) == HistoryReadVersion;
#endif
}

uint4 ReadTemporalWords(uint2 p, bool masked) {
#ifdef RENODX_VULKAN
  return HistoryIn[p];
#else
  const uint offset = (p.y * NrSize.x + p.x) * (masked ? 16u : 12u);
  uint4 words = uint4(HistoryIn.Load3(offset), 0u);
  if (masked) words.w = HistoryIn.Load(offset + 12u);
  return words;
#endif
}

void WriteTemporalWords(uint2 p, bool masked, uint4 words) {
#ifdef RENODX_VULKAN
  HistoryOut[p] = words;
#else
  const uint offset = (p.y * NrSize.x + p.x) * (masked ? 16u : 12u);
  if (masked) {
    HistoryOut.Store4(offset, words);
  } else {
    HistoryOut.Store3(offset, words.xyz);
  }
#endif
}

float2 ReprojectToHistory(int2 p) {
  const float2 sample_pos = (float2(p) + 0.5) * float2(MotionGrid) / float2(NrSize) + MotionSampleBias;
  float2 previous = -1.0;
  if (all(isfinite(sample_pos)) && all(sample_pos >= 0.0) && all(sample_pos < float2(MotionGrid))) {
    const uint2 texel = MotionBase + uint2(floor(sample_pos));
    const float2 delta = Motion.Load(int3(texel, 0)) * MotionScale + MotionHistoryBias;
    previous = float2(p) + delta;
  }
  return previous;
}

bool InHistory(float2 previous) {
  return all(isfinite(previous)) && all(previous >= 0.0) && all(previous <= float2(NrSize - 1u));
}

struct HistoryTap {
  float3 guide;
  TemporalEdit edit;
  bool valid;
};

HistoryTap ReadTemporalFootprint(float2 coord, bool use_edit, bool masked, uint mask, bool hdr) {
  HistoryTap result = (HistoryTap)0;
  result.valid = true;
  const uint2 base = uint2(floor(coord));
  const float2 f = coord - floor(coord);
  for (uint corner = 0; corner < 4u && result.valid; ++corner) {
    const uint2 corner_offset = uint2(corner & 1u, corner >> 1u);
    const float2 factors = float2(corner_offset.x != 0u ? f.x : 1.0 - f.x,
                                  corner_offset.y != 0u ? f.y : 1.0 - f.y);
    const float w = factors.x * factors.y;
    if (w > 0.0) {
      const uint2 tap = base + corner_offset;
      result.valid = all(tap < NrSize) && HistoryTileMatches(tap, masked);
      if (result.valid) {
        const uint4 words = ReadTemporalWords(tap, masked);
        result.valid = (words.z & kTemporalGuideValid) != 0u && (!masked || words.w == mask);
        result.guide += w * UnpackTemporalGuide(words.z, hdr);
        if (use_edit) {
          const TemporalEdit tap_edit = UnpackTemporalEdit(words.xy);
          result.valid = result.valid && (words.z & kTemporalEditValid) != 0u
              && all(isfinite(tap_edit.amplitude)) && isfinite(tap_edit.support);
          result.edit.amplitude += w * tap_edit.amplitude;
          result.edit.support += w * tap_edit.support;
        }
      }
    }
  }
  return result;
}

struct PatchMatch {
  TemporalEdit previous;
  float3 lower;
  float3 upper;
  float quality;
};

PatchMatch MatchTemporalPatch(int2 pixel, uint tile_center, bool hdr, bool masked, uint center_mask) {
  PatchMatch result = (PatchMatch)0;
  result.lower = CurrentTile[tile_center].delta;
  result.upper = result.lower;
  const float2 center = ReprojectToHistory(pixel);
  const float2 center_motion = center - float2(pixel);
  const float2 discontinuity = 2.0 * float2(NrSize) / float2(FullSize);
  bool valid = InHistory(center);
  float mean_error = 0.0;
  float peak_error = 0.0;
  for (int y = -1; y <= 1 && valid; ++y) {
    for (int x = -1; x <= 1 && valid; ++x) {
      const int2 neighbor = clamp(pixel + int2(x, y), 0, int2(NrSize) - 1);
      const PatchTap here = CurrentTile[int(tile_center) + y * int(kTileSide) + x];
      const bool is_center = x == 0 && y == 0;
      const float2 location = is_center ? center : ReprojectToHistory(neighbor);
      valid = here.guide_valid != 0u && InHistory(location)
          && all(abs(location - float2(neighbor) - center_motion) <= discontinuity);
      if (valid) {
        const uint mask = (masked && !is_center ? PackTemporalMask(ActualControlMask.Load(int3(neighbor, 0))) : center_mask);
        const HistoryTap old = ReadTemporalFootprint(location, is_center, masked, mask, hdr);
        valid = old.valid;
        if (is_center) result.previous = old.edit;
        const float3 error = abs(here.guide - old.guide);
        const float channel_error = max(max(error.x, error.y), error.z);
        mean_error += channel_error;
        peak_error = max(peak_error, channel_error);
        result.lower = min(result.lower, here.delta);
        result.upper = max(result.upper, here.delta);
      }
    }
  }
  result.quality = valid ? TemporalGuideQuality(mean_error / 9.0, peak_error) : 0.0;
  return result;
}

[numthreads(16, 16, 1)]
void main(uint3 dispatch_id : SV_DispatchThreadID, uint3 group_id : SV_GroupID,
          uint3 local_id : SV_GroupThreadID, uint lane : SV_GroupIndex) {
  const bool wants_history = (Flags & kFlagTemporal) != 0u && HistoryWriteVersion != 0u;
  const bool stage_patch = wants_history && HistoryReadVersion != 0u
      && (Flags & (kFlagHistoryValid | kFlagMotion)) == (kFlagHistoryValid | kFlagMotion);
  const bool masked = (Flags & kFlagActualMask) != 0u;
  if (wants_history && lane == 0u) {
    WriteAccepted = ClaimHistoryTile(group_id.xy, masked) ? 1u : 0u;
  }
  const int2 pixel = int2(dispatch_id.xy);
  const uint tile_center = (local_id.y + 1u) * kTileSide + local_id.x + 1u;
  const bool on_grid = all(dispatch_id.xy < NrSize);
  PreparedEdit current = (PreparedEdit)0;
  if (stage_patch || on_grid) {
    current = PrepareCurrent(min(pixel, int2(NrSize) - 1));
  }
  if (stage_patch) {
    CachePatchTap(tile_center, current);
    const int2 group_origin = int2(group_id.xy * 16u) - 1;
    if (lane < 2u * kTileSide) {
      const uint row = lane < kTileSide ? 0u : kTileSide - 1u;
      const uint col = lane % kTileSide;
      const int2 texel = clamp(group_origin + int2(col, row), 0, int2(NrSize) - 1);
      CachePatchTap(row * kTileSide + col, PrepareCurrent(texel));
    } else if (lane < 2u * kTileSide + 32u) {
      const uint edge = lane - 2u * kTileSide;
      const uint row = (edge & 15u) + 1u;
      const uint col = edge < 16u ? 0u : kTileSide - 1u;
      const int2 texel = clamp(group_origin + int2(col, row), 0, int2(NrSize) - 1);
      CachePatchTap(row * kTileSide + col, PrepareCurrent(texel));
    }
  }
  if (wants_history) GroupMemoryBarrierWithGroupSync();
  if (!on_grid) return;

#if defined(NR_EDIT_REUSE_CAPTURE)
  // This remains the raw per-layer anchor, before any Look changes.
  const Edit raw = ReadEdit(pixel);
  const float2 guide_position = (float2(dispatch_id.xy) + 0.5) * float2(AnchorGuideSize)
      / float2(NrSize) + AnchorGuideOffset;
  const bool guide_valid = all(guide_position >= 0.0) && all(guide_position < float2(AnchorGuideSize));
  const uint2 guide_texel = uint2(clamp(floor(guide_position), 0.0, float2(AnchorGuideSize - 1u)));
  const float depth = AnchorDepth.Load(int3(guide_texel, 0));
  const uint3 proxy_exponent = asuint(raw.p) & 0x7f800000u;
  const bool anchor_valid = guide_valid && all(proxy_exponent != 0x7f800000u);
  const uint address = (dispatch_id.y * NrSize.x + dispatch_id.x) * 32u;
  EditAnchor.Store4(address, asuint(float4(raw.e, anchor_valid ? 1.0 : 0.0)));
  EditAnchor.Store4(address + 16u, asuint(float4(raw.p, depth)));
#endif

  float3 encoded = current.encoded;
#if defined(NR_LOOK_CHAIN_EXIT)
  const uint mask = (masked ? PackTemporalMask(ActualControlMask.Load(int3(pixel, 0))) : 0u);
  const bool transport_only = (Flags & kFlagTransportOnly) != 0u;
  bool bypass = masked && (mask & 0xffu) == 0u;
#ifndef RENODX_VULKAN
  if (transport_only) {
    const uint offset = (dispatch_id.y * NrSize.x + dispatch_id.x) * 4u;
    bypass = bypass || ReuseValidity.Load(offset) == 0u;
  }
#endif
  if (bypass) encoded = current.original.rgb;
#endif
  if (wants_history && WriteAccepted != 0u) {
    const bool hdr = (Flags & kFlagRefLinear) != 0u;
    const bool plus = (Flags & kFlagAccumulationPlus) != 0u;
#if !defined(NR_LOOK_CHAIN_EXIT)
    const uint mask = (masked ? PackTemporalMask(ActualControlMask.Load(int3(pixel, 0))) : 0u);
    const bool transport_only = (Flags & kFlagTransportOnly) != 0u;
    bool bypass = masked && (mask & 0xffu) == 0u;
#ifndef RENODX_VULKAN
    if (transport_only) {
      const uint offset = (dispatch_id.y * NrSize.x + dispatch_id.x) * 4u;
      bypass = bypass || ReuseValidity.Load(offset) == 0u;
    }
#endif
#endif
    const bool clear = bypass || (!transport_only && ClearTemporalEdit(false, hdr, current.delta))
        || current.guide_valid == 0u;
    TemporalEdit result = (TemporalEdit)0;
    bool edit_valid = false;
    float quality = 0.0;
    if (!clear) {
      PatchMatch match = (PatchMatch)0;
      match.lower = current.delta;
      match.upper = current.delta;
      if (stage_patch && current.motion_quality > 0.0) {
        match = MatchTemporalPatch(pixel, tile_center, hdr, masked, mask);
        quality = match.quality * current.motion_quality;
      }
      if (transport_only) {
        if (quality > 0.0) {
          result = match.previous;
          edit_valid = true;
        }
      } else {
#if defined(NR_LOOK_CHAIN_EXIT)
        const float edit_strength = current.edit_strength;
#else
        const float3 proxy_change = abs(current.encoded - current.proxy_encoded);
        const float edit_strength = smoothstep(0.005, 0.020, max(max(proxy_change.r, proxy_change.g), proxy_change.b));
#endif
        result = ObserveTemporalEdit(current.delta, edit_strength, match.previous,
            ClipTemporalEdit(match.previous.amplitude, match.lower, match.upper, quality),
            HistoryWeight, quality, quality > 0.0, plus);
        edit_valid = true;
      }
      // An ordinary seed is exactly current Q. Re-encoding it would only add
      // rounding, not stabilization.
    if (edit_valid && (plus || transport_only || quality > 0.0)) {
#if defined(NR_LOOK_CHAIN_EXIT)
      const float3 applied = result.amplitude * result.support;
      const float white = hdr ? HdrGuideWhite : 1.0;
      // Keep Raw exactly when the update applies the same edit. Re-encoding
      // the already quantized Raw is unnecessary and can change its bits.
      if (any(applied != current.delta)) {
        float3 linear_color = current.proxy_linear + applied * white;
        if (hdr && ChainHdrStrength > 0.0) {
          const float divisor = ChainHdrDivisor > 0.0 ? ChainHdrDivisor : max(Proxy.Load(int3(0, 0, 0)).r, 1e-8);
          linear_color = LimitTransportedHdrEdit(current.proxy_linear, linear_color,
                                                 ChainHdrWhite, divisor, ChainHdrStrength);
        }
        const float3 candidate = EncodeChainColor(linear_color);
        bool in_range = false;
        switch ((uint)HaloBright) {
          case 1u: in_range = all(candidate >= 0.0) && all(candidate <= 1.0); break;
          case 2u: in_range = all(candidate >= 0.0) && all(candidate <= float3(65024.0, 65024.0, 64512.0)); break;
          case 3u: in_range = true; break;  // FP32; the finiteness test is the storage limit.
          default: in_range = all(abs(candidate) <= 65504.0); break;
        }
        const bool representable = in_range && all(isfinite(linear_color)) && all(isfinite(candidate));
        if (representable) {
          encoded = candidate;
        } else {
          result = (TemporalEdit)0;
          edit_valid = false;
        }
      }
#else
      encoded = SrgbEncode(current.proxy_linear + result.amplitude * result.support);
#endif
      }
    }
    const uint packed_guide = PackTemporalGuide(current.guide, hdr, current.guide_valid != 0u, edit_valid);
    WriteTemporalWords(dispatch_id.xy, masked, uint4(PackTemporalEdit(result), packed_guide, mask));
  }
#if defined(NR_LOOK_CHAIN_EXIT)
#ifdef RENODX_VULKAN
  // U and R are cropped scratch inputs; only the output uses the game's subrect.
  const uint2 output_base = uint2(asuint(Darken), asuint(MaxBrighten));
#else
  const uint2 output_base = 0u;
#endif
  LookOutput[pixel + int2(output_base)] = float4(encoded, bypass ? current.original.a : current.alpha);
#else
  LookOutput[pixel] = float4(encoded, current.transport_guide);
#endif
}
