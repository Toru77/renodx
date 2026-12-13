// wrv_refl_fill_apply.cs_5_0.hlsl - WRV M3.24g probe thick-hit hole fill, apply.
//
// One thread per trace texel. A texel whose reflection came from a thick hit (probe result code 2) carries the hole weight
// h, the share of it the miss fallback supplied, and is blended toward the surrounding reflection by h. The surrounding
// colour is the finest fill pyramid level whose bilinear tap at the texel's uv has coverage, read from level 1 upward, so
// a hole next to valid texels takes their colour and a hole no level covers keeps the Miss Fallback. Distance and the debug
// source are left alone, so a filled texel still reprojects by its own surface and still shows as a thick hit in the Probe
// Trace view.
//
// Inputs: t0 the whole fill pyramid, t1 refl source, s1 linear clamp. Outputs: u0 the trace, written in place.

Texture2D<float4> g_fill : register(t0);
Texture2D<float4> g_refl_source : register(t1);
RWTexture2D<float4> g_refl_trace : register(u0);

SamplerState g_linear_sampler : register(s1);

[numthreads(8, 8, 1)]
void main(uint2 tp : SV_DispatchThreadID)
{
  uint trace_w = 0u;
  uint trace_h = 0u;
  g_refl_trace.GetDimensions(trace_w, trace_h);
  if (tp.x >= trace_w || tp.y >= trace_h) return;

  const float4 source = g_refl_source.Load(int3(tp, 0));
  const float ssr_weight = saturate(source.x);
  const uint probe_code = (uint)round(saturate(source.w) * 6.0);
  const float hole = (probe_code == 2u) ? saturate(1.0 - ssr_weight) : 0.0;
  if (hole <= 0.0) return;

  uint fill_w = 0u;
  uint fill_h = 0u;
  uint fill_levels = 0u;
  g_fill.GetDimensions(0u, fill_w, fill_h, fill_levels);
  const float2 uv = (float2(tp) + 0.5) / float2(trace_w, trace_h);
  for (uint level = 1u; level < fill_levels; ++level) {
    const float4 tap = g_fill.SampleLevel(g_linear_sampler, uv, (float)level);
    if (tap.a <= 0.01) continue;
    const float4 trace = g_refl_trace[tp];
    g_refl_trace[tp] = float4(lerp(trace.rgb, tap.rgb / tap.a, hole), lerp(trace.a, 1.0, hole));
    return;
  }
}
