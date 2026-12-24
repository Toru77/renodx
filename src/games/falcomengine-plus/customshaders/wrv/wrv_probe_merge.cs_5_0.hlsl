// wrv_probe_merge.cs_5_0.hlsl - Merges the per-frame dynamic character probe into the static reflection probe.
//
// Inputs: t0 static depth, t1 static colour, t2 character depth, t3 character colour.
// Outputs: u0 composite depth, u1 composite colour.

#include "wrv_common.hlsli"
#include "wrv_reflection_probe.hlsli"

Texture2DArray<uint> g_static_depth : register(t0);
Texture2DArray<float4> g_static_colour : register(t1);
Texture2DArray<uint> g_char_depth : register(t2);
Texture2DArray<float4> g_char_colour : register(t3);

RWTexture2DArray<uint> g_out_depth : register(u0);
RWTexture2DArray<float4> g_out_colour : register(u1);

[numthreads(8, 8, 1)]
void main(uint3 tid : SV_DispatchThreadID)
{
  uint out_w = 0u;
  uint out_h = 0u;
  uint out_f = 0u;
  g_out_depth.GetDimensions(out_w, out_h, out_f);
  if (tid.x >= out_w || tid.y >= out_h || tid.z >= out_f) return;

  uint char_w = 0u;
  uint char_h = 0u;
  uint char_f = 0u;
  g_char_depth.GetDimensions(char_w, char_h, char_f);
  const uint2 char_xy = (tid.xy * uint2(char_w, char_h)) / max(uint2(out_w, out_h), uint2(1u, 1u));

  const uint s_word = g_static_depth.Load(int4(tid.xy, tid.z, 0));
  const uint c_word = g_char_depth.Load(int4(char_xy, tid.z, 0));

  if (c_word != kWrvProbeEmpty
      && (s_word == kWrvProbeEmpty || (c_word & ~kWrvProbeSeedFlag) < (s_word & ~kWrvProbeSeedFlag))) {
    g_out_depth[tid] = c_word & ~kWrvProbeSeedFlag;
    g_out_colour[tid] = g_char_colour.Load(int4(char_xy, tid.z, 0));
  } else {
    g_out_depth[tid] = s_word;
    g_out_colour[tid] = g_static_colour.Load(int4(tid.xy, tid.z, 0));
  }
}
