/*
 * Copyright (C) 2026
 * SPDX-License-Identifier: MIT
 */

#ifndef NR_NEXUS_HDR_BRIGHTNESS_HLSLI
#define NR_NEXUS_HDR_BRIGHTNESS_HLSLI

// Work in signed linear RGB, in source units. Both the highlight mask and
// the shadow floor come from the untouched image, never a previous edit.
struct HdrEditRange {
  float weight;
  float lower;
  float upper;
};

HdrEditRange HdrRange(float3 source, float white, float divisor, float strength) {
  const float reference = white > 0.0 ? white : divisor;
  const float peak = max(source.r, max(source.g, source.b));
  const float y = max(Luminance(source), 0.0);
  // Start returning the source sooner if the proxy shoulder compressed it.
  const float shoulder = smoothstep(0.75, 1.5, peak / divisor);
  const float highlights = smoothstep(0.5 - 0.25 * shoulder, 1.0, peak / reference);
  const float shadows = smoothstep(1.0 / 2048.0, 1.0 / 128.0, y / reference);
  const float editable = shadows * (1.0 - highlights);

  // A shared +/- log2(4/3) stop budget in the midtones. Loosening it
  // continuously towards zero strength keeps repeated passes and transported
  // edits on the same bounds. Near black the floor lets partial edits fade.
  const float slack = max(y, reference / 128.0) * ((1.0 - strength) / max(strength, 1e-8));
  HdrEditRange limits;
  limits.weight = lerp(1.0, editable, strength);
  limits.lower = y * (1.0 - 0.25 * editable) - slack;
  limits.upper = y * (1.0 + editable / 3.0) + slack;
  return limits;
}

bool FiniteHdr(float3 rgb) {
  return all((asuint(rgb) & 0x7f800000u) != 0x7f800000u);
}

// Only the new edit spends the remaining range. A neutral pass keeps the
// earlier result, and edits in the opposite direction regain room.
float3 ProtectHdrBrightness(float3 source, float3 current, float3 edited,
                            float white, float divisor, float strength) {
  float3 result = edited;
  if (strength > 0.0 && FiniteHdr(source) && FiniteHdr(current)) {
    const HdrEditRange limits = HdrRange(source, white, divisor, strength);
    const float current_y = Luminance(current);
    const float dy = Luminance(edited) - current_y;
    const float room = max(0.0, dy >= 0.0 ? limits.upper - current_y : current_y - limits.lower);
    const float gain = limits.weight * (room / max(room + limits.weight * abs(dy), 1e-20));
    result = limits.weight > 0.0 && FiniteHdr(edited) ? lerp(current, edited, gain) : source;
  }
  return result;
}

// History already carries a protected edit. Only shorten it if the new
// reference requires it, so a static scene does not lose contrast on reuse.
float3 LimitTransportedHdrEdit(float3 source, float3 edited, float white, float divisor, float strength) {
  float3 result = edited;
  if (strength > 0.0 && FiniteHdr(source)) {
    const HdrEditRange limits = HdrRange(source, white, divisor, strength);
    const float y = Luminance(source);
    const float applied = Luminance(edited);
    const float bounded = clamp(applied, limits.lower, limits.upper);
    if (limits.weight <= 0.0 || !FiniteHdr(edited)) {
      result = source;
    } else if (bounded != applied) {
      result = lerp(source, edited, saturate((bounded - y) / (applied - y)));
    }
  }
  return result;
}

#endif
