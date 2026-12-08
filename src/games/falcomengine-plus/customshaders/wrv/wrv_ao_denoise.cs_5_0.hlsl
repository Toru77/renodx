// wrv_ao_denoise.cs_5_0.hlsl - slim WRV AO temporal reprojector.
//
// One thread per trace pixel. Reads this frame's raw macro AO + sky visibility, reprojects the previous frame with the
// game's own motion vectors (CustomTAA_Reproject), validates the history tap by view distance and normal, and writes an
// exponential moving average into a single RGBA16F history texture:
//   rgb = (ao, sky visibility, history length), a = view distance of the centre pixel.
// The matching RG16_SNORM normal history stores the octahedral normal for the next frame's check. The WRV AO chain owns
// these buffers instead of the shared SVGF DenoiseSet: AO is a two-channel multiplier, so it needs no moments, no
// variance estimate and no full-res RGBA16F ping-pong, and the shared chain stays untouched for GTVBAO/GTVBGI/CORTAO.
//
// Inputs: t0 raw AO+sky (trace size), t1 depth, t2 mrtTexture0, t3 motion, t4 history colour, t5 history normal,
// b0 cb_scene, b10 WrvAoDenoise, s0 point, s1 linear. Outputs: u0 history colour, u1 history normal.

#include "../../include/mrt_normal.hlsli"
#include "../../world/shaders/world_rt_denoise.hlsli"
#include "../taa/taa_reproject.hlsli"

Texture2D<float2> g_raw : register(t0);
Texture2D<float4> g_depth : register(t1);
Texture2D<uint4> g_mrt_normal : register(t2);
Texture2D<float4> g_motion : register(t3);
Texture2D<float4> g_history_color : register(t4);
Texture2D<float2> g_history_normal : register(t5);
SamplerState g_samp_point : register(s0);
SamplerState g_samp_linear : register(s1);

RWTexture2D<float4> g_history_color_out : register(u0);
RWTexture2D<float2> g_history_normal_out : register(u1);

cbuffer cb_scene : register(b0)
{
  float4x4 viewInv_g : packoffset(c4);
  float4x4 viewProjInv_g : packoffset(c20);
};

cbuffer WrvAoDenoise : register(b10)
{
  uint4 ao_size;       // x trace_w, y trace_h, z full_w, w full_h
  float4 ao_temporal;  // x history weight, y depth rejection, z normal rejection (cosine), w history length cap
  float4 ao_spatial;   // x depth sigma (percent of distance), y normal power, z filter step, w filter iterations
  uint4 ao_state;      // x history valid (0/1), y trace divisor, z depth inverted, w filter radius scale
};

[numthreads(8, 8, 1)]
void main(uint2 tp : SV_DispatchThreadID)
{
  const uint2 size = uint2(ao_size.x, ao_size.y);
  const uint2 full = uint2(ao_size.z, ao_size.w);
  if (size.x == 0u || size.y == 0u || tp.x >= size.x || tp.y >= size.y) return;
  const uint d = max(ao_state.y, 1u);
  const uint2 pf = min(tp * d + d / 2u, full - 1u);

  const float depth = g_depth.Load(int3(pf, 0)).x;
  const bool sky = (ao_state.z != 0u) ? (depth <= 0.0) : (depth >= 1.0);
  const float3 N = DecodeFalcomMrtNormalAsGame(g_mrt_normal.Load(int3(pf, 0)).xy);
  const bool surface = !sky && dot(N, N) >= 0.5 && all(isfinite(N));
  if (!surface) {
    g_history_color_out[tp] = float4(1.0, 1.0, 0.0, 0.0);
    g_history_normal_out[tp] = float2(0.0, 0.0);
    return;
  }

  const float2 uv = (float2(pf) + 0.5) / float2(full);
  const float4 world_h = mul(float4(uv.x * 2.0 - 1.0, 1.0 - uv.y * 2.0, depth, 1.0), viewProjInv_g);
  const float3 P = world_h.xyz / max(world_h.w, 1e-6);
  const float dist_cur = length(P - float3(viewInv_g._m30, viewInv_g._m31, viewInv_g._m32));
  const float2 raw = saturate(g_raw[tp]);

  float3 blended = float3(raw, 0.0);
  float history_length = 1.0;
  if (ao_state.x != 0u) {
    float motion_px = 0.0;
    float depth_spread = 0.0;
    const float2 hist_uv =
        CustomTAA_Reproject(uv, g_depth, g_samp_point, g_motion, g_samp_linear, float2(1.0, 1.0) / float2(full),
                            float2(1.0, 1.0), motion_px, depth_spread);
    // Trace position of the reprojected representative pixel: (hist_uv * full - 0.5 - d / 2) / d.
    const float2 hp = (hist_uv * float2(full) - 0.5 - (float)(d / 2u)) / (float)d;
    const int2 base = (int2)floor(hp);
    const float2 f = hp - floor(hp);
    float3 accum = 0.0;
    float weight_sum = 0.0;
    float length_sum = 0.0;
    [unroll]
    for (int t = 0; t < 4; ++t) {
      const float w = ((t & 1) == 1 ? f.x : 1.0 - f.x) * ((t >> 1) == 1 ? f.y : 1.0 - f.y);
      const int2 q = base + int2(t & 1, t >> 1);
      if (q.x < 0 || q.y < 0 || q.x >= (int)size.x || q.y >= (int)size.y) continue;
      const float4 hc = g_history_color.Load(int3(q, 0));
      if (hc.z < 0.5) continue;
      if (dot(OctDecode(g_history_normal.Load(int3(q, 0))), N) < ao_temporal.z) continue;
      if (!TemporalDepthAccept(hc.a, dist_cur, ao_temporal.y)) continue;
      accum += w * hc.rgb;
      weight_sum += w;
      length_sum += w * hc.z;
    }
    if (weight_sum > 1e-6) {
      const float3 history = accum / weight_sum;
      history_length = clamp(length_sum / weight_sum + 1.0, 1.0, max(ao_temporal.w, 4.0));
      // A short history converges at 1/len per frame; the user's history weight takes over once the EMA has warmed up.
      const float alpha = max(1.0 - saturate(ao_temporal.x), 1.0 / history_length);
      blended = lerp(history, float3(raw, 0.0), alpha);
    }
  }

  g_history_color_out[tp] = float4(blended.x, blended.y, history_length, dist_cur);
  g_history_normal_out[tp] = OctEncode(N);
}
