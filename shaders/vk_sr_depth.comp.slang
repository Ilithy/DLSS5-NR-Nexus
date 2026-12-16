/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#define RENODX_VULKAN 1
#include "vk_binding.hlsli"

// Read the same depth aspect as the SR dispatch, leaving the game's
// combined depth/stencil image and its attachment layout untouched.
VK_BINDING(0) Texture2D<float> SourceDepth : register(t0);
VK_BINDING(1) RWStructuredBuffer<float> Snapshot : register(u0);
PUSH_CONSTANTS(DepthSnapshot) {
  uint2 Origin;
  uint2 Size;
  uint RowStride;
};

[numthreads(16, 16, 1)]
void main(uint3 id : SV_DispatchThreadID) {
  if (any(id.xy >= Size)) return;
  Snapshot[id.y * RowStride + id.x] = SourceDepth.Load(int3(id.xy + Origin, 0));
}
