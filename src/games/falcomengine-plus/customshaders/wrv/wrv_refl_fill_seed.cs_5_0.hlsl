// wrv_refl_fill_seed.cs_5_0.hlsl - WRV M3.24g probe thick-hit hole fill, level 0.
//
// One thread per trace texel. Level 0 of the fill pyramid holds each texel's contributor weight and its premultiplied
// colour: rgb = trace.rgb * w and a = w. A contributor is a guide-covered, non-sky texel whose reflection did not come from
// a thick hit, w = covered ? 1 - h : 0, where h is the share of the texel the thick hit's miss fallback supplied (probe
// result code 2). The coarser levels of the pyramid average this premultiplied pair, so a hole reads the coverage-weighted
// colour of the valid texels around it instead of an unrelated fallback.
//
// `covered` is recomputed here instead of read from a trace output: an uncovered texel's outputs are all zero, which is
// indistinguishable from a covered texel whose reflection is black, and no output carries the flag. The guide and depth
// test below is the trace's own early-out at the same representative full-resolution pixel.
//
// Inputs: t0 guide, t1 depth, t2 trace, t3 refl source, b10 WrvReflection. Outputs: u0 fill level 0.

#include "wrv_reflection_common.hlsli"

Texture2D<float4> g_refl_guide : register(t0);
Texture2D<float> g_depth : register(t1);
Texture2D<float4> g_refl_trace : register(t2);
Texture2D<float4> g_refl_source : register(t3);

RWTexture2D<float4> g_fill : register(u0);

[numthreads(8, 8, 1)]
void main(uint2 tp : SV_DispatchThreadID)
{
  const uint trace_w = refl_dims.x;
  const uint trace_h = refl_dims.y;
  if (trace_w == 0u || trace_h == 0u || tp.x >= trace_w || tp.y >= trace_h) return;

  const uint divisor = max(refl_flags.z, 1u);
  const uint2 full_dims = max(uint2(refl_dims.z, refl_dims.w), uint2(1u, 1u));
  const uint2 pf = min(tp * divisor + divisor / 2u, full_dims - 1u);
  const float4 guide = g_refl_guide.Load(int3(pf, 0));
  const float depth = g_depth.Load(int3(pf, 0)).x;
  const bool is_sky = (refl_flags.y != 0u) ? (depth <= 0.0f) : (depth >= 1.0f);
  const bool covered = guide.z > 0.0 && !is_sky;

  const float4 source = g_refl_source.Load(int3(tp, 0));
  const float ssr_weight = saturate(source.x);
  const uint probe_code = (uint)round(saturate(source.w) * 6.0);
  const float hole = (probe_code == 2u) ? saturate(1.0 - ssr_weight) : 0.0;
  const float weight = covered ? (1.0 - hole) : 0.0;

  g_fill[tp] = float4(g_refl_trace.Load(int3(tp, 0)).rgb * weight, weight);
}
