// wrv_forward_filter.cs_5_0.hlsl - WRV M4.2f edge-aware bilateral filter for forward reflections.
//
// One thread per full-resolution internal pixel. Smooths the raw wrv_forward_trace output (probe texel staircases on
// glass, residual noise on characters) with a 5x5 bilateral kernel that rejects empty exports, depth discontinuities
// and, on opaque characters, normal discontinuities. Stride is 2 on glass so the kernel spans a wider probe footprint
// while staying edge-aware, and 1 on opaque characters.
//
// Inputs: t0 raw forward trace output, t1 u7 export, t2 internal depth, t3 mrt0 normal. Output: u0 RGBA16F filtered
// reflected radiance + validity. b10 WrvReflection (refl_dims), b12 WrvPass (wrv_pass_flags.y: 0 glass, 1 opaque).

#include "../../include/mrt_normal.hlsli"
#include "wrv_common.hlsli"
#include "wrv_reflection_common.hlsli"

Texture2D<float4> g_frr_in : register(t0);
Texture2D<uint> g_lod_export : register(t1);
Texture2D<float4> g_depth : register(t2);
Texture2D<uint4> g_mrt0 : register(t3);
RWTexture2D<float4> g_frr_out : register(u0);

[numthreads(8, 8, 1)]
void main(uint2 p : SV_DispatchThreadID)
{
  const uint2 size = uint2(refl_dims.z, refl_dims.w);
  if (p.x >= size.x || p.y >= size.y) return;
  const uint packed = g_lod_export.Load(int3(p, 0));
  if (packed == 0u)
  {
    g_frr_out[p] = float4(0.0, 0.0, 0.0, 0.0);
    return;
  }
  const bool opaque = wrv_pass_flags.y != 0u;
  const int2 ip = int2(p);
  const int2 limit = int2(size) - 1;
  const float4 centre_sample = g_frr_in.Load(int3(p, 0));
  const bool centre_hole = centre_sample.a < 0.75;
  const float3 centre_rgb = centre_sample.rgb;
  const float opaque_depth = g_depth.Load(int3(p, 0)).x;
  const float centre_depth = opaque ? opaque_depth : float(packed >> 8u) * (1.0 / 16777215.0);
  const bool use_normal = opaque || abs(centre_depth - opaque_depth) <= 2e-4;
  const float3 centre_normal = use_normal ? DecodeFalcomMrtNormalAsGame(g_mrt0.Load(int3(p, 0)).xy) : float3(0.0, 0.0, 0.0);

  float3 sum = 0.0;
  float weight_sum = 0.0;
  if (centre_hole)
  {
    for (uint search = 0u; search < 3u; ++search)
    {
      if (search > 0u && weight_sum > 1e-4) break;
      const int stride =
          search == 0u ? (opaque ? 2 : 4) : (search == 1u ? (opaque ? 4 : 10) : (opaque ? 6 : 16));
      [unroll]
      for (int dy = -2; dy <= 2; ++dy)
      {
        [unroll]
        for (int dx = -2; dx <= 2; ++dx)
        {
          if (dx == 0 && dy == 0) continue;
          const int2 q = ip + int2(dx, dy) * stride;
          if (q.x < 0 || q.y < 0 || q.x > limit.x || q.y > limit.y) continue;
          const uint neighbour_packed = g_lod_export.Load(int3(q, 0));
          if (neighbour_packed == 0u) continue;
          const float4 neighbour_sample = g_frr_in.Load(int3(q, 0));
          if (neighbour_sample.a < 0.75) continue;
          const float neighbour_depth =
              opaque ? g_depth.Load(int3(q, 0)).x : float(neighbour_packed >> 8u) * (1.0 / 16777215.0);
          const float relative_depth = abs(neighbour_depth - centre_depth) / max(centre_depth, 1e-4);
          if (relative_depth > 0.03) continue;
          const float radius2 = float(dx * dx + dy * dy);
          float weight = exp(-radius2 / (2.0 * 2.25));
          weight *= exp(-0.5 * (relative_depth / 0.01) * (relative_depth / 0.01));
          if (opaque)
          {
            const float3 neighbour_normal = DecodeFalcomMrtNormalAsGame(g_mrt0.Load(int3(q, 0)).xy);
            weight *= pow(saturate(dot(centre_normal, neighbour_normal)), 8.0);
          }
          if (weight < 1e-4) continue;
          sum += weight * neighbour_sample.rgb;
          weight_sum += weight;
        }
      }
    }
    if (weight_sum > 1e-4)
    {
      g_frr_out[p] = float4(WrvClampFp16(sum / weight_sum), 1.0);
    }
    else
    {
      g_frr_out[p] = float4(WrvClampFp16(centre_rgb), 1.0);
    }
    return;
  }

  const float blur_blend = saturate(wrv_ao_params.z);
  if (blur_blend <= 1e-4)
  {
    g_frr_out[p] = float4(WrvClampFp16(centre_rgb), 1.0);
    return;
  }

  const int stride = opaque ? 1 : 2;
  [unroll]
  for (int dy = -2; dy <= 2; ++dy)
  {
    [unroll]
    for (int dx = -2; dx <= 2; ++dx)
    {
      if (dx == 0 && dy == 0)
      {
        sum += centre_rgb;
        weight_sum += 1.0;
        continue;
      }
      const int2 q = ip + int2(dx, dy) * stride;
      if (q.x < 0 || q.y < 0 || q.x > limit.x || q.y > limit.y) continue;
      const uint neighbour_packed = g_lod_export.Load(int3(q, 0));
      if (neighbour_packed == 0u) continue;
      const float4 neighbour_sample = g_frr_in.Load(int3(q, 0));
      if (neighbour_sample.a < 0.75) continue;
      const float neighbour_depth =
          opaque ? g_depth.Load(int3(q, 0)).x : float(neighbour_packed >> 8u) * (1.0 / 16777215.0);
      const float relative_depth = abs(neighbour_depth - centre_depth) / max(centre_depth, 1e-4);
      const float radius2 = float(dx * dx + dy * dy);
      float weight = exp(-radius2 / (2.0 * 2.25));
      weight *= exp(-0.5 * (relative_depth / 0.01) * (relative_depth / 0.01));
      if (use_normal)
      {
        const float3 neighbour_normal = DecodeFalcomMrtNormalAsGame(g_mrt0.Load(int3(q, 0)).xy);
        weight *= pow(saturate(dot(centre_normal, neighbour_normal)), 8.0);
      }
      if (weight < 1e-4) continue;
      sum += weight * neighbour_sample.rgb;
      weight_sum += weight;
    }
  }
  const float3 filtered = weight_sum > 1e-4 ? (sum / weight_sum) : centre_rgb;
  g_frr_out[p] = float4(WrvClampFp16(lerp(centre_rgb, filtered, blur_blend)), 1.0);
}
