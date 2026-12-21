#include "v6_common.hlsli"

VK_BINDING(7) Texture2D<float4> UneditedHdr : register(t5);

[numthreads(16, 16, 1)]
void main(uint3 dispatch_id : SV_DispatchThreadID) {
  const uint2 pixel = dispatch_id.xy;
  if (any(pixel >= Size)) return;
  const float4 current = Original.Load(int3(pixel, 0));
  float3 source = current.rgb;
  [branch]
  if (HdrBrightnessStrength > 0.0) source = UneditedHdr.Load(int3(pixel, 0)).rgb;
  const float3 result = ResolvePixel(pixel, current.rgb, source, HdrBrightnessStrength);
  Output[pixel] = float4(result, current.a);
}
