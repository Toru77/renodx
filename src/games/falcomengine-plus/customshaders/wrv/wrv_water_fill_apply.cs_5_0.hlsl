// wrv_water_fill_apply.cs_5_0.hlsl - WRV M3.24h/M3.24m water hole fill, apply.
//
// One thread per water layer texel. A water texel whose reflection carries a hole weight h = source.z (a thick probe hit,
// and in Neighbour Fill an SSR thickness reject) is blended toward the surrounding reflection by h through the shared
// WrvFillTap. The finer pyramid level with coverage around the texel wins; a hole no level covers keeps the trace result.
// In Neighbour Fill (refl_trace.y mode 1) a filled hole takes the configured water confidence, lerp(water.a,
// refl_apply.w, h); other modes keep lerp(water.a, coverage, h), only as much confidence as the real reflection around it.
//
// Inputs: t0 the whole fill pyramid, t1 water source, b10 WrvReflection, s1 linear clamp. Outputs: u0 the water result,
// written in place.

#include "wrv_refl_fill.hlsli"
#include "wrv_reflection_common.hlsli"

Texture2D<float4> g_fill : register(t0);
Texture2D<float4> g_water_source : register(t1);
RWTexture2D<float4> g_water_result : register(u0);

SamplerState g_linear_sampler : register(s1);

[numthreads(8, 8, 1)]
void main(uint2 tp : SV_DispatchThreadID)
{
  uint water_w = 0u;
  uint water_h = 0u;
  g_water_result.GetDimensions(water_w, water_h);
  if (tp.x >= water_w || tp.y >= water_h) return;

  const float4 source = g_water_source.Load(int3(tp, 0));
  const float hole = saturate(source.z);
  if (hole <= 0.0) return;

  const float2 uv = (float2(tp.x, tp.y) + 0.5) / float2(water_w, water_h);
  float3 fill = 0.0;
  float coverage = 0.0;
  if (!WrvFillTap(g_fill, g_linear_sampler, uv, fill, coverage)) return;

  const float fill_confidence = (uint)refl_trace.y == 1u ? refl_apply.w : coverage;
  const float4 water = g_water_result[tp];
  g_water_result[tp] = float4(lerp(water.rgb, fill, hole), lerp(water.a, fill_confidence, hole));
}
