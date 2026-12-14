// wrv_water_fill_seed.cs_5_0.hlsl - WRV M3.24h water probe thick-hit hole fill, level 0.
//
// One thread per water layer texel. Level 0 of the fill pyramid holds each texel's contributor weight and its premultiplied
// colour: rgb = water.rgb * w and a = w. A contributor is a traced water texel that is not sky and whose reflection did not
// come from a thick hit, w = covered ? (1 - h) * water.a : 0, where h is the share of the texel the thick hit's miss
// fallback supplied (probe result code 2) and water.a is its written confidence share (M3.24j). The coarser levels of the
// shared 2D pyramid average this premultiplied pair, so a hole reads the coverage-weighted colour of the valid water texels
// around it instead of an unrelated fallback.
//
// Inputs: t0 water result, t1 water source (x = SSR weight, y = covered, w = probe code / 6). Outputs: u0 fill level 0.

Texture2D<float4> g_water_result : register(t0);
Texture2D<float4> g_water_source : register(t1);

RWTexture2D<float4> g_fill : register(u0);

[numthreads(8, 8, 1)]
void main(uint2 tp : SV_DispatchThreadID)
{
  uint water_w = 0u;
  uint water_h = 0u;
  g_water_result.GetDimensions(water_w, water_h);
  if (tp.x >= water_w || tp.y >= water_h) return;

  const float4 water = g_water_result.Load(int3(tp, 0));
  const float4 source = g_water_source.Load(int3(tp, 0));
  const float ssr_weight = saturate(source.x);
  const uint probe_code = (uint)round(saturate(source.w) * 6.0);
  const float hole = (probe_code == 2u) ? saturate(1.0 - ssr_weight) : 0.0;
  const float weight = source.y > 0.5 ? (1.0 - hole) * water.a : 0.0;

  g_fill[tp] = float4(water.rgb * weight, weight);
}
