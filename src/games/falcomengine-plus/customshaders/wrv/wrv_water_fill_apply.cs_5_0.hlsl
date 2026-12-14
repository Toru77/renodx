// wrv_water_fill_apply.cs_5_0.hlsl - WRV M3.24h water probe thick-hit hole fill, apply.
//
// One thread per water layer texel. A water texel whose reflection came from a thick hit (probe result code 2) carries the
// hole weight h, the share of it the miss fallback supplied, and is blended toward the surrounding reflection by h through
// the shared WrvFillTap. The finer pyramid level with coverage around the texel wins; a hole no level covers keeps the
// Miss Fallback. A hole takes only as much confidence as the real reflection around it, so its alpha becomes
// lerp(water.a, coverage, h) rather than staying at the hole texel's own confidence.
//
// Inputs: t0 the whole fill pyramid, t1 water source, s1 linear clamp. Outputs: u0 the water result, written in place.

#include "wrv_refl_fill.hlsli"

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
  const float ssr_weight = saturate(source.x);
  const uint probe_code = (uint)round(saturate(source.w) * 6.0);
  const float hole = (probe_code == 2u) ? saturate(1.0 - ssr_weight) : 0.0;
  if (hole <= 0.0) return;

  const float2 uv = (float2(tp.x, tp.y) + 0.5) / float2(water_w, water_h);
  float3 fill = 0.0;
  float coverage = 0.0;
  if (!WrvFillTap(g_fill, g_linear_sampler, uv, fill, coverage)) return;

  const float4 water = g_water_result[tp];
  g_water_result[tp] = float4(lerp(water.rgb, fill, hole), lerp(water.a, coverage, hole));
}
