// wrv_sssr_intersect.cs_5_0.hlsl - WRV M3.2 screen-space ray march.
//
// CS 5.0 port of AMD's Intersect (customshaders/SSR/ShaderLibDX_AMD_SSSR, MIT; see Intersect.hlsl, ffx_sssr.h, and
// Common.hlsl for CreateTBN/SampleGGXVNDF/ProjectDirection). One thread per ray from the classify pass's list. The ray
// direction is a GGX VNDF sample whose alpha comes from the same Falcom half-angle the cone march reads
// (wrv_reflection_common.hlsli), so the screen-space lobe and the cone describe the same blur. The ray is walked through
// the two-pass depth pyramid (wrv_hiz) in screen UV space with AMD's hierarchical advance: skip a tile while the ray
// passes in front of it, refine when it does not. The hit is validated against the hit pixel's own depth and normal plus a
// confidence derived from SSR Depth Thickness, then the scene colour is fetched from that pixel.
//
// Colour source: "Previous frame" samples the lit HDR scene the add-on copied at the tonemap, reprojected through the
// game's motion vectors with CustomTAA_Reproject (the helper the GI temporal pass already uses), so hits carry the exact
// game look, fog and forward objects. "WRV radiance" samples the current frame's half-resolution sender radiance, which
// has no lag and no specular. A miss writes zero confidence, so the cone pass takes over there.
//
// AMD's wave-occupancy early-out is dropped because it needs subgroup intrinsics; a ray always spends its intersection
// budget. The VNDF sample uses IS-FAST blue noise, or an R2 sequence when the noise volume is not bound.
//
// Inputs: t0 scene colour, t1 depth pyramid, t2 mrt0, t3 reflection guide, t4 ray list, t5 motion, t7 IS-FAST noise,
// t8 ray counter, b0 cb_scene, b10 WrvReflection (refl_ssr_flags.z bit0 previous-frame colour valid, bit1 IS-FAST bound,
// bits 8..31 frame). s0 point, s1 linear.
// Outputs: u0 rgb radiance + hit confidence, u1 world hit distance.

#define WRV_GI_SH_NO_CBUFFER
#include "../../include/mrt_normal.hlsli"
#include "../taa/taa_reproject.hlsli"
#include "wrv_common.hlsli"
#include "wrv_reflection_common.hlsli"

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

static const float kWrvSsrFloatMax = 3.402823466e+38;
static const float kWrvSsrGoldenRatio = 1.61803398875;

float WrvSsrLoadDepth(uint2 full, float2 position, uint mip)
{
  const uint2 dims = max(uint2(1u, 1u), uint2(full.x >> mip, full.y >> mip));
  return g_hiz.Load(int3(min((uint2)max(position, 0.0), dims - 1u), mip));
}

float3 WrvSsrScreenToView(float3 screen_space)
{
  const float4 view_h = mul(float4(screen_space.x * 2.0 - 1.0, 1.0 - screen_space.y * 2.0, screen_space.z, 1.0),
                            projInv_g);
  return view_h.xyz / max(view_h.w, 1e-6);
}

float3 WrvSsrScreenToWorld(float3 screen_space)
{
  const float4 world_h = mul(float4(screen_space.x * 2.0 - 1.0, 1.0 - screen_space.y * 2.0, screen_space.z, 1.0),
                             viewProjInv_g);
  return world_h.xyz / max(world_h.w, 1e-6);
}

// AMD's ProjectPosition/ProjectDirection: origin and direction in the same space, mat must reach clip space.
float3 WrvSsrProjectDirection(float3 origin, float3 direction, float3 screen_origin)
{
  float4 projected = mul(float4(origin + direction, 1.0), proj_g);
  projected.xyz /= projected.w;
  projected.xy = 0.5 * projected.xy + 0.5;
  projected.y = 1.0 - projected.y;
  return projected.xyz - screen_origin;
}

// http://jcgt.org/published/0007/04/01/paper.pdf by Eric Heitz; AMD's SampleGGXVNDF transcription.
float3 WrvSsrSampleGgxVndf(float3 ve, float alpha_x, float alpha_y, float u1, float u2)
{
  const float3 vh = normalize(float3(alpha_x * ve.x, alpha_y * ve.y, ve.z));
  const float lensq = vh.x * vh.x + vh.y * vh.y;
  const float3 t1 = lensq > 0.0 ? float3(-vh.y, vh.x, 0.0) * rsqrt(lensq) : float3(1.0, 0.0, 0.0);
  const float3 t2 = cross(vh, t1);
  const float r = sqrt(u1);
  const float phi = 6.283185307179586 * u2;
  const float p1 = r * cos(phi);
  float p2 = r * sin(phi);
  const float s = 0.5 * (1.0 + vh.z);
  p2 = (1.0 - s) * sqrt(max(1.0 - p1 * p1, 0.0)) + s * p2;
  const float3 nh = p1 * t1 + p2 * t2 + sqrt(max(0.0, 1.0 - p1 * p1 - p2 * p2)) * vh;
  return normalize(float3(alpha_x * nh.x, alpha_y * nh.y, max(0.0, nh.z)));
}

// AMD's SampleReflectionVector: the GGX lobe around `normal` in a TBN built from it, returning the reflected view ray.
float3 WrvSsrSampleReflectionVector(float3 view_direction, float3 normal, float alpha, float2 random)
{
  const float3 up = abs(normal.z) > 0.0
      ? float3(0.0, -normal.z, normal.y) * rsqrt(max(normal.y * normal.y + normal.z * normal.z, 1e-12))
      : float3(normal.y, -normal.x, 0.0) * rsqrt(max(normal.x * normal.x + normal.y * normal.y, 1e-12));
  const float3 tangent = up;
  const float3 bitangent = cross(normal, up);
  const float3 view_tbn = float3(dot(-view_direction, tangent), dot(-view_direction, bitangent),
                                 dot(-view_direction, normal));
  const float3 sampled = WrvSsrSampleGgxVndf(view_tbn, alpha, alpha, random.x, random.y);
  const float3 reflected_tbn = reflect(-view_tbn, sampled);
  return tangent * reflected_tbn.x + bitangent * reflected_tbn.y + normal * reflected_tbn.z;
}

// AMD's FFX_SSSR_HierarchicalRaymarch with the depth direction taken from the game.
float3 WrvSsrHierarchicalRaymarch(float3 origin, float3 direction, bool is_mirror, uint2 full, uint most_detailed_mip,
                                  uint max_intersections)
{
  const bool inverted = refl_flags.y != 0u;
  const float3 inv_direction = direction != 0.0 ? 1.0 / direction : kWrvSsrFloatMax;
  const float2 screen_size = float2(full);

  uint current_mip = most_detailed_mip;
  float2 mip_resolution = screen_size * exp2(-(float)current_mip);
  // Overshoot into the next texel so a ray never stalls exactly on a boundary.
  float2 uv_offset = 0.005 * exp2((float)most_detailed_mip) / screen_size;
  uv_offset = direction.xy < 0.0 ? -uv_offset : uv_offset;
  const float2 floor_offset = direction.xy < 0.0 ? 0.0 : 1.0;

  // Initial advance: intersect the ray with the half box pointing away from its origin.
  const float2 mip_position = mip_resolution * origin.xy;
  const float2 xy_plane = (floor(mip_position) + floor_offset) / mip_resolution + uv_offset;
  const float2 initial_t = (xy_plane - origin.xy) * inv_direction.xy;
  float current_t = min(initial_t.x, initial_t.y);
  float3 position = origin + current_t * direction;

  [loop]
  for (uint step = 0u; step < max_intersections && current_mip >= most_detailed_mip; ++step)
  {
    const float2 cell = mip_resolution * position.xy;
    const float surface_z = WrvSsrLoadDepth(full, cell, current_mip);
    const float2 boundary_xy = (floor(cell) + floor_offset) / mip_resolution + uv_offset;
    float3 boundary_t = (float3(boundary_xy, surface_z) - origin) * inv_direction;
    // Ignore the cell's z plane when the ray leaves the depth range through it.
    boundary_t.z = inverted ? (direction.z < 0.0 ? boundary_t.z : kWrvSsrFloatMax)
                            : (direction.z > 0.0 ? boundary_t.z : kWrvSsrFloatMax);
    const float t_min = min(min(boundary_t.x, boundary_t.y), boundary_t.z);
    const bool above_surface = inverted ? (surface_z < position.z) : (surface_z > position.z);
    const bool skipped_tile = t_min != boundary_t.z && above_surface;
    if (above_surface) current_t = t_min;
    position = origin + current_t * direction;
    if (skipped_tile)
    {
      ++current_mip;
      mip_resolution *= 0.5;
    }
    else
    {
      if (current_mip == 0u) break;
      --current_mip;
      mip_resolution *= 2.0;
    }
  }
  return position;
}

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

  // One VNDF sample of the same lobe the cone uses; alpha 1 is the widest the game's cube blurs.
  const float alpha = saturate(WrvConeAlphaFromAngle(WrvReflectionHalfAngle(guide.x), WrvReflectionHalfAngle(1.0)));
  const bool is_mirror = guide.x <= 0.0;
  float2 random;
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

  const float3 screen_origin = float3(uv, depth);
  const float3 view_position = WrvSsrScreenToView(screen_origin);
  const float3 world_normal = DecodeFalcomMrtNormalAsGame(g_mrt0.Load(int3(pf, 0)).xy);
  const float3 view_normal = mul(float4(world_normal, 0.0), view_g).xyz;
  const float3 view_direction = normalize(view_position);
  const float3 view_reflection = WrvSsrSampleReflectionVector(view_direction, normalize(view_normal), alpha, random);
  const float3 screen_direction = WrvSsrProjectDirection(view_position, view_reflection, screen_origin);

  const uint most_detailed_mip = is_mirror ? 0u : min(refl_ssr.w, 4u);
  const uint max_intersections = clamp(refl_ssr_flags.x, 8u, 256u);
  const float3 hit = WrvSsrHierarchicalRaymarch(screen_origin, screen_direction, is_mirror, full, most_detailed_mip,
                                               max_intersections);

  // AMD's FFX_SSSR_ValidateHit: frustum, self-hit, background, backface, then the thickness confidence.
  float confidence = 0.0;
  float world_length = 0.0;
  if (all(hit.xy >= 0.0) && all(hit.xy <= 1.0))
  {
    const bool self_hit = all(abs(hit.xy - uv) < 2.0 / float2(full));
    const uint2 hit_texel = min((uint2)(float2(full) * hit.xy), full - 1u);
    const float surface_z = g_hiz.Load(int3(hit_texel, 0));
    const bool hit_sky = (refl_flags.y != 0u) ? (surface_z <= 0.0) : (surface_z >= 1.0);
    const float3 world_origin = WrvSsrScreenToWorld(screen_origin);
    const float3 world_hit = WrvSsrScreenToWorld(hit);
    const float3 world_ray = world_hit - world_origin;
    world_length = length(world_ray);
    const float3 hit_normal = DecodeFalcomMrtNormalAsGame(g_mrt0.Load(int3(hit_texel, 0)).xy);
    const bool back_face = dot(hit_normal, world_ray) > 0.0;
    if (!self_hit && !hit_sky && !back_face && world_length <= max(refl_ssr_hit.w, 1.0))
    {
      const float3 view_surface = WrvSsrScreenToView(float3(hit.xy, surface_z));
      const float3 view_hit = WrvSsrScreenToView(hit);
      const float thickness_distance = length(view_surface - view_hit);
      confidence = 1.0 - smoothstep(0.0, max(refl_ssr_hit.z, 0.01), thickness_distance);
      confidence *= confidence;
    }
  }

  float3 radiance = 0.0;
  if (confidence > 0.0)
  {
    if (refl_ssr_flags.z & 4u)
    {
      // WRV radiance: the current frame's half-resolution sender radiance, no history.
      radiance = max(g_scene.SampleLevel(g_linear_sampler, hit.xy, 0).rgb, 0.0);
    }
    else
    {
      // Previous frame: reproject the hit through the game's motion vectors, exactly as the GI temporal pass does.
      float motion_pixels = 0.0;
      float depth_spread = 0.0;
      const float2 history_uv = CustomTAA_Reproject(hit.xy, g_depth, g_point_sampler, g_motion, g_linear_sampler,
                                                    1.0 / float2(full), float2(1.0, 1.0), motion_pixels, depth_spread);
      if (all(history_uv >= 0.0) && all(history_uv <= 1.0))
      {
        radiance = max(g_scene.SampleLevel(g_linear_sampler, history_uv, 0).rgb, 0.0);
      }
      else
      {
        confidence = 0.0;
      }
    }
  }

  const float hit_distance = confidence > 0.0 ? world_length : 0.0;
  WrvSsrStore(coords, trace_dims, radiance, confidence, hit_distance);
  // Rays per Quad < 4 fills the rest of the quad with this ray, so the resolve sees no holes at trace resolution.
  if ((packed & (1u << 29u)) != 0u)
    WrvSsrStore(uint2(coords.x ^ 1u, coords.y), trace_dims, radiance, confidence, hit_distance);
  if ((packed & (1u << 30u)) != 0u)
    WrvSsrStore(uint2(coords.x, coords.y ^ 1u), trace_dims, radiance, confidence, hit_distance);
  if ((packed & (1u << 31u)) != 0u)
    WrvSsrStore(uint2(coords.x ^ 1u, coords.y ^ 1u), trace_dims, radiance, confidence, hit_distance);
}
