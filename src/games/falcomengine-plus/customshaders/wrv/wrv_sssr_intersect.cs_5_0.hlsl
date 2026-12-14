// wrv_sssr_intersect.cs_5_0.hlsl - WRV M3.2 screen-space ray march.
//
// One thread per ray from the classify pass's list. The ray direction is a GGX VNDF sample whose alpha comes from the same
// Falcom half-angle the probe footprint reads (wrv_reflection_common.hlsli), so the screen-space lobe and the probe trace
// describe the same blur; SSR Ray Mirror (the default) traces the exact reflection of the view direction about the normal
// for every pixel instead, which is stable without temporal samples, and applies the surface roughness to the hit as the
// scene-copy mip it is fetched from (SSR Roughness Blur), while SSR Ray Random samples the lobe with the VNDF. The march,
// hit validation and colour fetch are the shared WrvSsr* helpers in wrv_reflection_trace.hlsli: the same code the M3.4
// water trace calls.
//
// Colour source: "Previous frame" samples the lit HDR scene the add-on copied at the tonemap, reprojected through the
// game's motion vectors with CustomTAA_Reproject (the helper the GI temporal pass already uses), so hits carry the exact
// game look, fog and forward objects. "WRV radiance" samples the current frame's half-resolution sender radiance, which
// has no lag and no specular. A miss writes zero confidence, so the probe trace takes over there.
//
// AMD's wave-occupancy early-out is dropped because it needs subgroup intrinsics; a ray always spends its intersection
// budget. The VNDF sample uses IS-FAST blue noise, or an R2 sequence when the noise volume is not bound.
//
// Inputs: t0 scene colour, t1 depth pyramid, t2 mrt0, t3 reflection guide, t4 ray list, t5 motion, t7 IS-FAST noise,
// t8 ray counter, b0 cb_scene, b10 WrvReflection (refl_ssr_flags.z bit0 previous-frame colour valid, bit1 IS-FAST bound,
// bit3 ray mode random, bits 8..31 frame). s0 point, s1 linear.
// Outputs: u0 rgb radiance + hit confidence, u1 world hit distance.

#define WRV_GI_SH_NO_CBUFFER
#include "../../include/mrt_normal.hlsli"
#include "wrv_common.hlsli"
#include "wrv_reflection_common.hlsli"
#include "wrv_reflection_trace.hlsli"

Texture2D<float4> g_scene : register(t0);
Texture2D<float> g_hiz : register(t1);
Texture2D<uint4> g_mrt0 : register(t2);
Texture2D<float4> g_refl_guide : register(t3);
Buffer<uint> g_ray_list : register(t4);
Texture2D<float4> g_motion : register(t5);
Texture2D<float4> g_depth : register(t6);
Texture3D<float2> g_isfast_noise : register(t7);
Buffer<uint> g_ray_counter : register(t8);
RWTexture2D<float4> g_ssr_result : register(u0);
RWTexture2D<float> g_ssr_distance : register(u1);

SamplerState g_point_sampler : register(s0);
SamplerState g_linear_sampler : register(s1);

cbuffer cb_scene : register(b0)
{
  float4x4 view_g : packoffset(c0);
  float4x4 proj_g : packoffset(c8);
  float4x4 projInv_g : packoffset(c12);
  float4x4 viewProjInv_g : packoffset(c20);
};

void WrvSsrStore(uint2 coord, uint2 trace_dims, float3 radiance, float confidence, float distance)
{
  if (any(coord >= trace_dims)) return;
  g_ssr_result[coord] = float4(WrvClampFp16(radiance), saturate(confidence));
  g_ssr_distance[coord] = min(distance, 65000.0);
}

[numthreads(8, 8, 1)]
void main(uint3 group : SV_GroupID, uint3 thread : SV_GroupThreadID)
{
  const uint ray_index = group.x * 64u + thread.y * 8u + thread.x;
  if (ray_index >= g_ray_counter[1]) return;

  const uint2 trace_dims = max(uint2(refl_dims.x, refl_dims.y), uint2(1u, 1u));
  const uint2 full = max(uint2(refl_dims.z, refl_dims.w), uint2(1u, 1u));
  const uint divisor = max(refl_flags.z, 1u);

  const uint packed = g_ray_list[ray_index];
  const uint2 coords = uint2(packed & 0x7FFFu, (packed >> 15u) & 0x3FFFu);
  if (any(coords >= trace_dims)) return;

  const uint2 pf = min(coords * divisor + divisor / 2u, full - 1u);
  const float2 uv = (float2(pf) + 0.5) / float2(full);
  const float4 guide = g_refl_guide.Load(int3(pf, 0));
  const float depth = g_hiz.Load(int3(pf, 0));
  const bool sky = (refl_flags.y != 0u) ? (depth <= 0.0) : (depth >= 1.0);
  if (sky || guide.z <= 0.0)
  {
    WrvSsrStore(coords, trace_dims, 0.0, 0.0, 0.0);
    return;
  }

  // One VNDF sample of the same lobe the probe footprint uses; alpha 1 is the widest the game's cube blurs. With SSR Ray
  // Mirror (the default) every pixel takes the exact reflection of the view direction about the normal instead, as the
  // game's water and the path-traced water do, so it never jitters; SSR Ray Random samples the lobe and needs Temporal
  // Strength.
  const bool is_mirror = guide.x <= 0.0;
  const bool mirror_ray = is_mirror || (refl_ssr_flags.z & 8u) == 0u;
  const float alpha =
      saturate(WrvReflectionAlphaFromAngle(WrvReflectionHalfAngle(guide.x), WrvReflectionHalfAngle(1.0)));
  float2 random = 0.0;
  if (!mirror_ray)
  {
    if ((refl_ssr_flags.z & 2u) != 0u)
    {
      const uint frame = refl_ssr_flags.z >> 8u;
      const float2 noise = g_isfast_noise.Load(int4(int2(coords & 127u), int(frame) & 31, 0)).rg;
      const float rotation = (float)(frame & 255u);
      random = float2(frac(noise.x + rotation * kWrvSsrGoldenRatio), frac(noise.y + rotation * 2.41421356237));
    }
    else
    {
      random = frac(float2(0.7548776662, 0.5698402910) * float2(coords) + (float)(refl_ssr_flags.z >> 8u) * 0.5);
    }
  }

  const float3 screen_origin = float3(uv, depth);
  const float3 view_position = WrvSsrScreenToView(screen_origin, projInv_g);
  const float3 world_normal = DecodeFalcomMrtNormalAsGame(g_mrt0.Load(int3(pf, 0)).xy);
  const float3 view_normal = normalize(mul(float4(world_normal, 0.0), view_g).xyz);
  const float3 view_direction = normalize(view_position);
  const float3 view_reflection = mirror_ray
      ? reflect(view_direction, view_normal)
      : WrvSsrSampleReflectionVector(view_direction, view_normal, alpha, random);
  const float3 screen_direction = WrvSsrProjectDirection(view_position, view_reflection, screen_origin, proj_g);

  const uint most_detailed_mip = mirror_ray ? 0u : min(refl_ssr.w, 4u);
  const uint max_intersections = clamp(refl_ssr_flags.x, 8u, 256u);
  bool exhausted = false;
  bool continued = false;
  const float3 hit = WrvSsrMarch(g_hiz, screen_origin, screen_direction, mirror_ray, full, most_detailed_mip,
                                 max_intersections, projInv_g, exhausted, continued);
  // M3.12: a Mirror ray has no lobe sample, so its roughness becomes the footprint the hit's colour is fetched with.
  const float footprint_half_angle = (mirror_ray && guide.x > 0.0) ? WrvReflectionHalfAngle(guide.x) : 0.0;
  WrvSsrHit trace = WrvSsrTraceHit(g_hiz, g_mrt0, g_scene, g_depth, g_motion, g_point_sampler, g_linear_sampler,
                                   screen_origin, uv, hit, screen_direction, full, full, projInv_g, viewProjInv_g,
                                   footprint_half_angle, exhausted, false, float2(1.0, 1.0));
  trace.continued = continued && trace.reject == 0u;
  WrvSsrStore(coords, trace_dims, trace.radiance, trace.confidence, trace.distance);
  // Rays per Quad < 4 fills the rest of the quad with this ray, so the resolve sees no holes at trace resolution.
  if ((packed & (1u << 29u)) != 0u)
    WrvSsrStore(uint2(coords.x ^ 1u, coords.y), trace_dims, trace.radiance, trace.confidence, trace.distance);
  if ((packed & (1u << 30u)) != 0u)
    WrvSsrStore(uint2(coords.x, coords.y ^ 1u), trace_dims, trace.radiance, trace.confidence, trace.distance);
  if ((packed & (1u << 31u)) != 0u)
    WrvSsrStore(uint2(coords.x ^ 1u, coords.y ^ 1u), trace_dims, trace.radiance, trace.confidence, trace.distance);
}
