/*
 * Copyright (C) 2026
 * SPDX-License-Identifier: MIT
 */
#define RENODX_VULKAN 1
#include "vk_binding.hlsli"

// DEV SR and NR probes share the codec's push layout. The original copy
// supplies alpha without requiring formatless reads from the storage image.
VK_BINDING(0) Texture2D<float4> Original : register(t0);
VK_BINDING(4) RWTexture2D<float4> Output : register(u0);
PUSH_CONSTANTS(Marker) {
  uint2 Origin;
  uint Pattern;
  uint CellSize;
  float Black;
  float White;
};

[numthreads(8, 8, 1)]
void main(uint3 dispatch_id : SV_DispatchThreadID) {
  uint2 local = dispatch_id.xy;
  uint cell = (local.y / CellSize) * 8u + local.x / CellSize;
  float gray = ((Pattern >> cell) & 1u) != 0 ? White : Black;
  uint2 pixel = Origin + local;
  Output[pixel] = float4(gray, gray, gray, Original.Load(int3(pixel, 0)).a);
}
