// wrv_gi_sh_temporal.cs_5_0.hlsl - WRV M2.5 Order-1 SH temporal reprojector.
//
// One thread per SH trace texel. Reads this frame's SH trace, reprojects the previous frame with the game's own motion
// vectors (CustomTAA_Reproject), validates every history tap by view distance and normal, and writes an exponential
// moving average of every SH coefficient into a ping-pong history target. The guide target carries the surface the taps
// are tested against next frame: distance in metres, history length and the octahedral normal.
//
// Modeled on wrv_ao_denoise.cs_5_0.hlsl: the same 4-tap validated history and the same
// alpha = max(1 - history weight, 1 / length) EMA. Invalid surfaces write zero SH and zero length; non-finite values are
// dropped so one bad tap cannot persist through the EMA.
//
// Inputs: t0..t2 current SHA/SHB/SHC (trace mip), t3 packed dn (trace mip), t4 motion, t5..t7 history SHA/SHB/SHC,
// t8 history guide (distance, length, octahedral normal), t9 game depth, t10 current probe coverage, t11 history probe
// coverage, b10 WrvGiShTemporal, s0 point, s1 linear.
// Motion and the depth tap are read at full resolution: the trace texel only selects the representative pixel, so the
// reprojection must not shrink the game's full-resolution texel size by the trace divisor.
// Outputs: u0..u2 history SHA/SHB/SHC (SHC unused by Luma L1), u3 history guide, u4 history probe coverage.

#define WRV_GI_SH_NO_CBUFFER
#include "../../world/shaders/world_rt_denoise.hlsli"
#include "../taa/taa_reproject.hlsli"
#include "wrv_gi_sh_common.hlsli"

Texture2D<float4> g_sh_a : register(t0);
Texture2D<float4> g_sh_b : register(t1);
Texture2D<float4> g_sh_c : register(t2);
Texture2D<float4> g_dn : register(t3);
Texture2D<float4> g_motion : register(t4);
Texture2D<float4> g_history_a : register(t5);
Texture2D<float4> g_history_b : register(t6);
Texture2D<float4> g_history_c : register(t7);
Texture2D<float4> g_history_guide : register(t8);
Texture2D<float4> g_depth : register(t9);
Texture2D<float> g_coverage : register(t10);
Texture2D<float> g_history_coverage : register(t11);

SamplerState g_samp_point : register(s0);
SamplerState g_samp_linear : register(s1);

RWTexture2D<float4> g_history_a_out : register(u0);
RWTexture2D<float4> g_history_b_out : register(u1);
RWTexture2D<float4> g_history_c_out : register(u2);
RWTexture2D<float4> g_history_guide_out : register(u3);
RWTexture2D<float> g_history_coverage_out : register(u4);

cbuffer WrvGiShTemporal : register(b10)
{
  uint4 sh_temporal_dims;     // x trace_w, y trace_h, z full_w, w full_h
  float4 sh_temporal_params;  // x history weight, y depth rejection, z normal rejection, w history length cap
  uint4 sh_temporal_state;    // x history valid, y Luma L1 packing, z trace divisor, w unused
  float4 sh_temporal_misc;    // x dn .r distance scale (256), y/z/w unused
};

[numthreads(8, 8, 1)]
void main(uint2 tp : SV_DispatchThreadID)
{
  const uint2 size = uint2(sh_temporal_dims.x, sh_temporal_dims.y);
  const uint2 full = uint2(sh_temporal_dims.z, sh_temporal_dims.w);
  if (size.x == 0u || size.y == 0u || full.x == 0u || full.y == 0u || tp.x >= size.x || tp.y >= size.y) return;
  const uint d = max(sh_temporal_state.z, 1u);
  const uint2 pf = min(tp * d + d / 2u, full - 1u);
  const bool luma_l1 = sh_temporal_state.y != 0u;

  const float4 dn = g_dn.Load(int3(tp, 0));
  const bool surface = dn.g >= 0.5;
  const float4 current_a = g_sh_a.Load(int3(tp, 0));
  const float4 current_b = g_sh_b.Load(int3(tp, 0));
  const float4 current_c = luma_l1 ? float4(0.0, 0.0, 0.0, 0.0) : g_sh_c.Load(int3(tp, 0));
  const bool current_finite = all(isfinite(current_a)) && all(isfinite(current_b))
      && (luma_l1 || all(isfinite(current_c)));
  if (!surface || !current_finite) {
    g_history_a_out[tp] = float4(0.0, 0.0, 0.0, 0.0);
    g_history_b_out[tp] = float4(0.0, 0.0, 0.0, 0.0);
    if (!luma_l1) g_history_c_out[tp] = float4(0.0, 0.0, 0.0, 0.0);
    g_history_guide_out[tp] = float4(0.0, 0.0, 0.0, 0.0);
    g_history_coverage_out[tp] = 0.0;
    return;
  }

  const float3 N = WrvOctDecode(dn.ba);
  const float dist_cur = dn.r * sh_temporal_misc.x;
  const float current_coverage = g_coverage.Load(int3(tp, 0)).x;
  float4 out_a = current_a;
  float4 out_b = current_b;
  float4 out_c = current_c;
  float out_coverage = current_coverage;
  float history_length = 1.0;

  if (sh_temporal_state.x != 0u) {
    const float2 uv = (float2(pf) + 0.5) / float2(full);
    float motion_px = 0.0;
    float depth_spread = 0.0;
    const float2 hist_uv = CustomTAA_Reproject(uv, g_depth, g_samp_point, g_motion, g_samp_linear,
                                               float2(1.0, 1.0) / float2(full), float2(1.0, 1.0), motion_px,
                                               depth_spread);
    // Trace position of the reprojected representative pixel: (hist_uv * full - 0.5 - d / 2) / d.
    const float2 hp = (hist_uv * float2(full) - 0.5 - (float)(d / 2u)) / (float)d;
    const int2 base = (int2)floor(hp);
    const float2 fraction = hp - floor(hp);
    float4 accum_a = 0.0;
    float4 accum_b = 0.0;
    float4 accum_c = 0.0;
    float accum_coverage = 0.0;
    float weight_sum = 0.0;
    float length_sum = 0.0;
    [unroll]
    for (int tap = 0; tap < 4; ++tap) {
      const float weight = ((tap & 1) == 1 ? fraction.x : 1.0 - fraction.x)
          * ((tap >> 1) == 1 ? fraction.y : 1.0 - fraction.y);
      const int2 q = base + int2(tap & 1, tap >> 1);
      if (q.x < 0 || q.y < 0 || q.x >= (int)size.x || q.y >= (int)size.y) continue;
      const float4 guide = g_history_guide.Load(int3(q, 0));
      if (guide.g < 0.5) continue;
      if (dot(WrvOctDecode(guide.ba), N) < sh_temporal_params.z) continue;
      if (!TemporalDepthAccept(guide.r, dist_cur, sh_temporal_params.y)) continue;
      const float4 history_a = g_history_a.Load(int3(q, 0));
      const float4 history_b = g_history_b.Load(int3(q, 0));
      const float4 history_c = luma_l1 ? float4(0.0, 0.0, 0.0, 0.0) : g_history_c.Load(int3(q, 0));
      const float history_coverage = g_history_coverage.Load(int3(q, 0)).x;
      if (!all(isfinite(history_a)) || !all(isfinite(history_b)) || (!luma_l1 && !all(isfinite(history_c)))
          || !isfinite(history_coverage)) {
        continue;
      }
      accum_a += weight * history_a;
      accum_b += weight * history_b;
      accum_c += weight * history_c;
      accum_coverage += weight * history_coverage;
      weight_sum += weight;
      length_sum += weight * guide.g;
    }
    if (weight_sum > 1e-6) {
      const float4 history_a = accum_a / weight_sum;
      const float4 history_b = accum_b / weight_sum;
      const float4 history_c = accum_c / weight_sum;
      const float history_coverage = accum_coverage / weight_sum;
      history_length = clamp(length_sum / weight_sum + 1.0, 1.0, max(sh_temporal_params.w, 4.0));
      // A short history converges at 1/len per frame; the user's history weight takes over once the EMA has warmed up.
      const float alpha = max(1.0 - saturate(sh_temporal_params.x), 1.0 / history_length);
      out_a = lerp(history_a, current_a, alpha);
      out_b = lerp(history_b, current_b, alpha);
      if (!luma_l1) out_c = lerp(history_c, current_c, alpha);
      out_coverage = lerp(history_coverage, current_coverage, alpha);
    }
  }

  if (!all(isfinite(out_a)) || !all(isfinite(out_b)) || (!luma_l1 && !all(isfinite(out_c)))
      || !isfinite(out_coverage)) {
    history_length = 0.0;
    out_a = 0.0;
    out_b = 0.0;
    out_c = 0.0;
    out_coverage = 0.0;
  }
  g_history_a_out[tp] = out_a;
  g_history_b_out[tp] = out_b;
  if (!luma_l1) g_history_c_out[tp] = out_c;
  g_history_guide_out[tp] = float4(dist_cur, history_length, WrvOctEncode(N));
  g_history_coverage_out[tp] = out_coverage;
}
