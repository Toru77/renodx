// wrv_reflection_trace.hlsli - WRV M3.2/M3.4/M3.24 screen-space ray and probe reflection shared by the lighting reflection
// chain (wrv_sssr_intersect, wrv_refl_trace) and the water trace (wrv_water_trace).
//
// The screen-space march is a CS 5.0 port of AMD's Intersect (customshaders/SSR/ShaderLibDX_AMD_SSSR, MIT; see
// Intersect.hlsl, ffx_sssr.h and Common.hlsl for CreateTBN/SampleGGXVNDF/ProjectDirection). The ray is a GGX VNDF sample
// whose alpha comes from the same Falcom half-angle the probe footprint reads (wrv_reflection_common.hlsli), then walked
// through the two-pass depth pyramid (wrv_hiz) in screen UV space with AMD's hierarchical advance. The hit is validated
// against the hit pixel's own depth and normal plus a confidence from SSR Depth Thickness, and its colour is the lit HDR
// scene reprojected through the game's motion vectors (CustomTAA_Reproject) or the half-resolution WRV sender radiance,
// sampled at the mip that spans the surface footprint at the hit when the ray had no lobe sample (M3.12).
//
// M3.24b makes the reflection probe the only hit path, shared by surfaces and water so their blur and misses cannot
// diverge: WrvTraceReflection marches the front probe for the exact surface position on or off screen, fills an exact hit
// from the probe colour cube's mip chain where the screen has seen the surfaces around it (M3.24c) and from the miss
// fallback where it has not, then recolours it from the world-space hash cache (M3.21) and the probe's colour cube
// (M3.23b, blurred by M3.24a's mip chain). A miss, an unavailable probe or a thick hit takes the miss fallback.
//
// Requires wrv_common.hlsli (the clipmap constants the world-cache lookup reads) and wrv_reflection_common.hlsli (b10 and
// the Falcom angle mapping). The scene matrices are parameters because each caller declares its own cb_scene subset.

#ifndef WRV_REFLECTION_TRACE_HLSLI
#define WRV_REFLECTION_TRACE_HLSLI

#include "wrv_gi_sh_common.hlsli"  // WrvHemiOctEncode for the miss fallback's remembered sky
#include "wrv_reflection_probe.hlsli"
#include "wrv_world_cache.hlsli"
#include "../taa/taa_reproject.hlsli"

static const float kWrvSsrFloatMax = 3.402823466e+38;
static const float kWrvSsrGoldenRatio = 1.61803398875;
// M3.24l back-face tolerance: silhouette texels face sideways, so only clearly away-facing hits are rejected.
static const float kWrvSsrBackFaceTolerance = 0.2;
// M3.24l step thickness: allow this many mip-0 texel view-depth steps per ray step before a hit is an occluder.
static const float kWrvSsrStepThickness = 1.5;

struct WrvSsrHit {
  float3 radiance;
  float confidence;
  float distance;
  uint reject;          // 0 accepted; 1 off-screen, 2 self-hit, 3 sky, 4 back-face, 5 max ray length,
                        // 6/7 thickness converged/out of steps, 8 history reprojection off-screen; 9 is added by water
  float miss_distance;  // M3.24l: thickness distance of a thickness reject (6/7), 0 otherwise
  bool continued;       // M3.24l: the accepted hit was found after at least one Continue restart
  bool occluded_hit;    // M3.24m: Game Style accepted a converged thickness reject (code 6) like the game's SSR
};

// The pyramid is allocated at WrvHizDims(full), so coarse levels are indexed by their padded size while the uv space the
// march maps cells in stays the real screen: texel i of level m covers source texels i * 2^m in both layouts.
float WrvSsrLoadDepth(Texture2D<float> hiz, uint2 full, float2 position, uint mip) {
  const uint2 dims = max(uint2(1u, 1u), WrvHizDims(full) >> mip);
  return hiz.Load(int3(min((uint2)max(position, 0.0), dims - 1u), mip));
}

float3 WrvSsrScreenToView(float3 screen_space, float4x4 proj_inv) {
  const float4 view_h = mul(float4(screen_space.x * 2.0 - 1.0, 1.0 - screen_space.y * 2.0, screen_space.z, 1.0),
                            proj_inv);
  return view_h.xyz / max(view_h.w, 1e-6);
}

float3 WrvSsrScreenToWorld(float3 screen_space, float4x4 view_proj_inv) {
  const float4 world_h = mul(float4(screen_space.x * 2.0 - 1.0, 1.0 - screen_space.y * 2.0, screen_space.z, 1.0),
                             view_proj_inv);
  return world_h.xyz / max(world_h.w, 1e-6);
}

// M3.24l step-aware thickness: the view-space gap between the ray at `hit` and the hi-z mip-0 surface there, and the
// thickness the hit may sit behind (SSR Depth Thickness, or 1.5 mip-0 texel steps of the ray). Hit validation and the
// Continue walk both call this one function, so their thickness tests can never disagree.
void WrvSsrThickness(float3 hit, float surface_z, float3 direction, uint2 full, float4x4 proj_inv, out float distance,
                     out float allowed) {
  const float3 view_hit = WrvSsrScreenToView(hit, proj_inv);
  const float3 view_surface = WrvSsrScreenToView(float3(hit.xy, surface_z), proj_inv);
  distance = length(view_surface - view_hit);
  const float texel_span = max(abs(direction.x) * (float)full.x, abs(direction.y) * (float)full.y);
  const float t_texel = texel_span > 1e-6 ? 1.0 / texel_span : 0.0;
  const float step = length(WrvSsrScreenToView(hit - direction * t_texel, proj_inv) - view_hit);
  allowed = max(refl_ssr_hit.z, kWrvSsrStepThickness * step);
}

// AMD's ProjectPosition/ProjectDirection: origin and direction in the same space, mat must reach clip space.
float3 WrvSsrProjectDirection(float3 origin, float3 direction, float3 screen_origin, float4x4 proj) {
  float4 projected = mul(float4(origin + direction, 1.0), proj);
  projected.xyz /= projected.w;
  projected.xy = 0.5 * projected.xy + 0.5;
  projected.y = 1.0 - projected.y;
  return projected.xyz - screen_origin;
}

// http://jcgt.org/published/0007/04/01/paper.pdf by Eric Heitz; AMD's SampleGGXVNDF transcription.
float3 WrvSsrSampleGgxVndf(float3 ve, float alpha_x, float alpha_y, float u1, float u2) {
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
float3 WrvSsrSampleReflectionVector(float3 view_direction, float3 normal, float alpha, float2 random) {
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

// AMD's FFX_SSSR_HierarchicalRaymarch with the depth direction taken from the game. `exhausted` is true when the loop
// ended because it reached max_intersections rather than the mip-0 break or a mip underflow; `iterations` is the number
// of loop steps it used, for the Continue budget.
float3 WrvSsrHierarchicalRaymarch(Texture2D<float> hiz, float3 origin, float3 direction, bool is_mirror, uint2 full,
                                  uint most_detailed_mip, uint max_intersections, out bool exhausted,
                                  out uint iterations) {
  exhausted = true;
  iterations = 0u;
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
  for (uint step = 0u; step < max_intersections && current_mip >= most_detailed_mip; ++step) {
    iterations = step + 1u;
    const float2 cell = mip_resolution * position.xy;
    const float surface_z = WrvSsrLoadDepth(hiz, full, cell, current_mip);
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
    if (skipped_tile) {
      ++current_mip;
      mip_resolution *= 0.5;
    } else {
      if (current_mip == 0u) {
        exhausted = false;
        break;
      }
      --current_mip;
      mip_resolution *= 2.0;
    }
  }
  if (current_mip < most_detailed_mip) exhausted = false;
  return position;
}

// M3.24l Continue: in Continue mode a ray that converges on a thickened hit walks forward in mip-0 texels until the
// mip-0 surface is behind the ray again, then restarts the hierarchical march from there with the remaining intersection
// budget, at most twice. If the walk never emerges or leaves the screen the hit is kept so it stays a thickness reject.
// Surfaces and water share this wrapper so both march and continue identically.
float3 WrvSsrMarch(Texture2D<float> hiz, float3 origin, float3 direction, bool is_mirror, uint2 full,
                   uint most_detailed_mip, uint max_intersections, float4x4 proj_inv, out bool exhausted,
                   out bool continued) {
  continued = false;
  uint iterations = 0u;
  float3 hit = WrvSsrHierarchicalRaymarch(hiz, origin, direction, is_mirror, full, most_detailed_mip,
                                          max_intersections, exhausted, iterations);
  if (refl_trace.x < 0.5) return hit;
  const bool inverted = refl_flags.y != 0u;
  const float texel_span = max(abs(direction.x) * (float)full.x, abs(direction.y) * (float)full.y);
  const float t_texel = texel_span > 1e-6 ? 1.0 / texel_span : 0.0;
  uint used = iterations;
  [loop]
  for (uint restart = 0u; restart < 2u; ++restart) {
    if (exhausted) break;
    if (!all(hit.xy >= 0.0) || !all(hit.xy <= 1.0)) break;
    const float surface_z = hiz.Load(int3(min((uint2)(float2(full) * hit.xy), full - 1u), 0));
    const bool hit_sky = inverted ? (surface_z <= 0.0) : (surface_z >= 1.0);
    if (hit_sky) break;
    float thickness_distance = 0.0;
    float thickness_allowed = 0.0;
    WrvSsrThickness(hit, surface_z, direction, full, proj_inv, thickness_distance, thickness_allowed);
    if (thickness_distance < thickness_allowed) break;
    bool emerged = false;
    float3 walk = hit;
    [loop]
    for (uint step = 0u; step < 64u; ++step) {
      walk += direction * t_texel;
      if (!all(walk.xy >= 0.0) || !all(walk.xy <= 1.0)) break;
      const float walk_z = WrvSsrLoadDepth(hiz, full, float2(full) * walk.xy, 0u);
      const bool above_surface = inverted ? (walk_z < walk.z) : (walk_z > walk.z);
      if (above_surface) {
        emerged = true;
        break;
      }
    }
    if (!emerged) break;
    uint restart_iterations = 0u;
    hit = WrvSsrHierarchicalRaymarch(hiz, walk, direction, is_mirror, full, most_detailed_mip,
                                     used < max_intersections ? max(max_intersections - used, 8u) : 8u,
                                     exhausted, restart_iterations);
    used += restart_iterations;
    continued = true;
  }
  return hit;
}

// AMD's FFX_SSSR_ValidateHit (frustum, self-hit, background, backface, thickness) and the hit's colour fetch. A miss
// writes zero confidence so the probe trace takes over there, and `reject` records the first failing test for the Water
// SSR Reject view (M3.24k); a thickness reject also records its view-space gap in `miss_distance`. M3.24l: the thickness
// test allows both SSR Depth Thickness and 1.5 mip-0 texel steps of the ray, and the back-face test tolerates sideways
// silhouette normals. M3.12: a non-zero `footprint_half_angle` (a Mirror ray with roughness) fetches the colour from
// the scene-copy mip whose texels span that footprint at the hit, so the screen-space reflection blurs by the surface's
// roughness instead of staying razor sharp. M3.24m: `accept_occluded` (water Game Style) accepts a converged thickness
// reject (code 6, after Continue) with full confidence like the game's own SSR; code 7 (out of steps) stays rejected.
// M3.24n: `colour_uv_scale` maps the current-frame colour sample the way the game's SSR samples its own colour texture
// (Kai water passes resolutionScaling_g there; surfaces pass 1, which keeps the sample unchanged).
WrvSsrHit WrvSsrTraceHit(Texture2D<float> hiz, Texture2D<uint4> mrt0, Texture2D<float4> scene,
                         Texture2D<float4> depth, Texture2D<float4> motion, SamplerState point_sampler,
                         SamplerState linear_sampler, float3 screen_origin, float2 uv, float3 hit, float3 direction,
                         uint2 full, uint2 mrt_dims, float4x4 proj_inv, float4x4 view_proj_inv,
                         float footprint_half_angle, bool exhausted, bool accept_occluded, float2 colour_uv_scale) {
  WrvSsrHit result;
  result.radiance = 0.0;
  result.confidence = 0.0;
  result.distance = 0.0;
  result.reject = 0u;
  result.miss_distance = 0.0;
  result.continued = false;
  result.occluded_hit = false;
  if (!all(hit.xy >= 0.0) || !all(hit.xy <= 1.0)) {
    result.reject = 1u;
    return result;
  }

  const bool self_hit = all(abs(hit.xy - uv) < 2.0 / float2(full));
  const uint2 hit_texel = min((uint2)(float2(full) * hit.xy), full - 1u);
  const uint2 mrt_texel = min((uint2)(float2(mrt_dims) * hit.xy), max(mrt_dims, uint2(1u, 1u)) - 1u);
  const float surface_z = hiz.Load(int3(hit_texel, 0));
  const bool hit_sky = (refl_flags.y != 0u) ? (surface_z <= 0.0) : (surface_z >= 1.0);
  const float3 world_origin = WrvSsrScreenToWorld(screen_origin, view_proj_inv);
  const float3 world_hit = WrvSsrScreenToWorld(hit, view_proj_inv);
  const float3 world_ray = world_hit - world_origin;
  const float world_length = length(world_ray);
  const float3 hit_normal = DecodeFalcomMrtNormalAsGame(mrt0.Load(int3(mrt_texel, 0)).xy);
  const bool back_face = dot(hit_normal, normalize(world_ray)) > kWrvSsrBackFaceTolerance;
  const float3 view_hit = WrvSsrScreenToView(hit, proj_inv);
  uint reject = 0u;
  if (self_hit) reject = 2u;
  else if (hit_sky) reject = 3u;
  else if (back_face) reject = 4u;
  else if (world_length > max(refl_ssr_hit.w, 1.0)) reject = 5u;
  float confidence = 0.0;
  if (reject == 0u) {
    float thickness_distance = 0.0;
    float thickness_allowed = 0.0;
    WrvSsrThickness(hit, surface_z, direction, full, proj_inv, thickness_distance, thickness_allowed);
    float thickness_confidence = 1.0 - smoothstep(0.0, max(thickness_allowed, 0.01), thickness_distance);
    thickness_confidence *= thickness_confidence;
    if (thickness_confidence > 0.0) {
      confidence = thickness_confidence;
    } else if (!exhausted && accept_occluded) {
      confidence = 1.0;
      result.occluded_hit = true;
    } else {
      reject = exhausted ? 7u : 6u;
      result.miss_distance = thickness_distance;
    }
  }

  float3 radiance = 0.0;
  if (confidence > 0.0) {
    // M3.12 screen-space footprint sampling: the footprint at the hit (world span over the view frustum's size there)
    // picks the scene-copy mip. The radiance texture has a single level, so it stays on 0 there.
    float lod = 0.0;
    if (footprint_half_angle > 0.0) {
      const float3 view_top = WrvSsrScreenToView(float3(0.5, 0.0, hit.z), proj_inv);
      const float tan_half_fov = abs(view_top.y / view_top.z);
      uint scene_w = 0u;
      uint scene_h = 0u;
      uint scene_levels = 0u;
      scene.GetDimensions(0, scene_w, scene_h, scene_levels);
      const float footprint_px =
          (2.0 * tan(footprint_half_angle) * world_length) / (2.0 * tan_half_fov * abs(view_hit.z)) * (float)scene_h;
      lod = clamp(log2(max(footprint_px, 1.0)) * max(refl_denoiser.w, 0.0), 0.0, (float)max(scene_levels, 1u) - 1.0);
    }
    if ((refl_ssr_flags.z & 4u) != 0u) {
      // Current frame, no history: WRV radiance or the game's own SSR colour texture (M3.24n).
      radiance = max(scene.SampleLevel(linear_sampler, hit.xy * colour_uv_scale, lod).rgb, 0.0);
    } else {
      // Previous frame: reproject the hit through the game's motion vectors, exactly as the GI temporal pass does. Motion
      // vectors are in the motion texture's own texels, which is the full screen while a water layer can be smaller, so
      // the motion offset is converted with its size rather than with `full` (the two agree for every lighting draw).
      uint motion_w = 0u;
      uint motion_h = 0u;
      motion.GetDimensions(motion_w, motion_h);
      const float2 motion_texel_size = (motion_w != 0u && motion_h != 0u)
          ? 1.0 / float2(motion_w, motion_h)
          : 1.0 / float2(full);
      float motion_pixels = 0.0;
      float depth_spread = 0.0;
      const float2 history_uv = CustomTAA_Reproject(hit.xy, depth, point_sampler, motion, linear_sampler,
                                                    motion_texel_size, float2(1.0, 1.0), motion_pixels, depth_spread);
      if (all(history_uv >= 0.0) && all(history_uv <= 1.0)) {
        const float edge_keep = 1.0 - smoothstep(0.05, 0.25, depth_spread);
        const float sample_lod = lod * edge_keep;
        radiance = max(scene.SampleLevel(linear_sampler, history_uv, sample_lod).rgb, 0.0);
        confidence *= edge_keep;
        if (confidence <= 1e-4) {
          confidence = 0.0;
          reject = 8u;
          result.occluded_hit = false;
        }
      } else {
        confidence = 0.0;
        reject = 8u;
        result.occluded_hit = false;
      }
    }
  }

  result.radiance = radiance;
  result.confidence = confidence;
  result.distance = confidence > 0.0 ? world_length : 0.0;
  result.reject = reject;
  return result;
}

// M3.2 hand-off weight: the screen-space hit confidence faded out as the surface gets rough, as it turns to face the
// camera and toward the screen border, then scaled by Confidence Strength. 1 means the screen-space hit fully replaces
// this texel's probe trace.
float WrvSsrHandoffWeight(float2 uv, float3 normal, float3 view_dir, float roughness, float confidence) {
  const float grazing = 1.0 - smoothstep(refl_ssr_fade.z, max(refl_ssr_fade.w, refl_ssr_fade.z + 1e-3),
                                         saturate(dot(normal, -view_dir)));
  const float roughness_fade =
      1.0 - smoothstep(refl_ssr_fade.x, refl_ssr_fade.x + max(refl_ssr_fade.y, 1e-3), roughness);
  const float2 border_width =
      max(refl_ssr_hit.x * float2((float)refl_dims.w / (float)max(refl_dims.z, 1u), 1.0), 1e-5);
  const float2 border = smoothstep(0.0, border_width, uv) * (1.0 - smoothstep(1.0 - border_width, 1.0, uv));
  return saturate(saturate(confidence) * roughness_fade * grazing * border.x * border.y
                  * max(refl_ssr_hit.y, 0.0));
}

// The remembered sky in one direction. The hemi-oct projection covers only the upper hemisphere, so a downward
// reflection is clamped to the horizon, and confidence is 0 where the capture has not seen that direction yet.
void WrvSampleRememberedSky(float3 direction, Texture2D<float4> sky, SamplerState sky_sampler, out float3 value,
                            out float confidence) {
  value = 0.0;
  confidence = 0.0;
  uint sky_w = 0u;
  uint sky_h = 0u;
  sky.GetDimensions(sky_w, sky_h);
  if (sky_w == 0u || sky_h == 0u) return;
  float3 sky_dir = float3(direction.x, max(direction.y, 0.0), direction.z);
  const float sky_length = length(sky_dir);
  sky_dir = sky_length > 1e-6 ? sky_dir / sky_length : float3(0.0, 1.0, 0.0);
  const float4 sampled = sky.SampleLevel(sky_sampler, saturate(WrvHemiOctEncode(sky_dir) * 0.5 + 0.5), 0.0);
  if (!all(isfinite(sampled.rgb))) return;
  value = max(sampled.rgb, 0.0);
  confidence = saturate(sampled.a);
}

// M3.1 miss fallback, shared by surfaces and water so their misses cannot diverge: the remaining transmittance takes the
// mode's fallback. Mode 0 Sky + Env cube, 1 Env cube only, 2 Sky only, 3 Black.
void WrvReflectionMissFallback(float3 direction, float tuned_roughness, Texture2D<float4> sky,
                               TextureCube<float4> env_cube, SamplerState sky_sampler, inout float3 radiance,
                               inout float occlusion) {
  const uint mode = (uint)refl_miss.x;
  const float miss_strength = max(refl_miss.y, 0.0);
  const float remain = 1.0 - occlusion;
  if (remain <= 1e-3 || mode == 3u) return;
  const float env_levels = max(refl_miss.w, 1.0);
  float3 env = 0.0;
  float env_weight = 0.0;
  if ((mode == 0u || mode == 1u) && refl_miss.z > 0.0 && refl_miss.w > 0.0) {
    const float env_mip = saturate(tuned_roughness) * max(env_levels - 1.0, 0.0);
    const float3 sampled = env_cube.SampleLevel(sky_sampler, float3(-1.0, 1.0, 1.0) * direction, env_mip).rgb;
    if (all(isfinite(sampled))) {
      env = max(sampled, 0.0);
      env_weight = dot(env, float3(1.0, 1.0, 1.0)) > 1e-4 ? 1.0 : 0.0;
    }
  }
  float3 sky_value = 0.0;
  float sky_confidence = 0.0;
  if (mode == 0u || mode == 2u) {
    WrvSampleRememberedSky(direction, sky, sky_sampler, sky_value, sky_confidence);
  }
  float3 fallback = 0.0;
  float fallback_weight = 0.0;
  if (mode == 0u) {
    if (env_weight > 0.0) {
      fallback = env;
      fallback_weight = 1.0;
    } else if (sky_confidence > 0.0) {
      fallback = sky_value * sky_confidence;
      fallback_weight = 1.0;
    }
  } else if (mode == 1u) {
    fallback = env;
    fallback_weight = env_weight;
  } else {
    fallback = sky_value * sky_confidence;
    fallback_weight = sky_confidence > 0.0 ? 1.0 : 0.0;
  }
  radiance += remain * fallback * miss_strength;
  occlusion = saturate(occlusion + remain * fallback_weight * saturate(miss_strength));
}

// M3.21 world cache lookup: the reflection probe decides where the reflected ray hits and hands over a hit point clear of
// the reflecting surface, and the world-space hash table of lit screen colours (wrv_world_cache.hlsli) supplies the colour
// stored at that position. The hit is only voxel-precise, so the search walks the fine cells along `dir` over a window set
// by the Tolerance setting and lets the first filled cell that is still fresh name the surface point; the 8 cells around
// that point are then filtered trilinearly, each by its own trilinear weight, and a footprint wider than two fine cells
// blends that fine sample into the level + 3 sample a rough reflection actually spans. `roughness_half_angle` is the
// unfloored, roughness-only angle, so the minimum aperture cannot blur the cached screen detail, and a hit within two base
// cells of the reflecting point itself is rejected because it is that point's own surface. `entry_count` and `frame` come
// from the reflection constants, so an entry the write pass stopped refreshing ages out instead of colouring forever.
bool WrvWorldCacheLookup(float3 origin, float4 hit, float3 dir, float roughness_half_angle, float3 camera,
                         StructuredBuffer<uint4> entries, uint entry_count, uint frame, out float3 radiance,
                         out float weight) {
  radiance = 0.0;
  weight = 0.0;
  if (refl_cache.x < 0.5 || entry_count < 2u) return false;
  if (hit.w < 0.5) return false;
  const float hit_distance = length(hit.xyz - origin);
  // A hit inside two base cells of the reflecting point is that point's own surface, so it cannot colour itself.
  if (!(hit_distance > 2.0 * kWrvWCacheCell)) return false;

  const uint level = WrvWCacheLevel(hit.xyz, camera);
  const float cell = WrvWCacheCellSize(level);
  const float window = 1.5 * max(wrv_cascade_voxel_size[0].x, 1e-4) * max(refl_cache.z, 0.25);
  const uint steps = clamp((uint)ceil(2.0 * window / max(cell, 1e-6)), 1u, 32u);
  const uint mask = entry_count - 1u;
  float3 surface = 0.0;
  bool found = false;
  [loop]
  for (uint step = 0u; step < steps && !found; ++step) {
    const float3 probe = hit.xyz + dir * (-window + 2.0 * window * ((float)step + 0.5) / (float)steps);
    const uint2 hash = WrvWCacheHash((int3)floor(probe / cell), level);
    uint slot = hash.x & mask;
    [loop]
    for (uint probe_slot = 0u; probe_slot < 8u; ++probe_slot) {
      const uint4 entry = entries[slot];
      if (entry.x == hash.y) {
        // A key that matches but has gone stale is a cell the write pass stopped seeing, so it is not the surface.
        if (WrvWCacheEntryFresh(entry, frame)) {
          surface = probe;
          found = true;
        }
        break;
      }
      if (entry.x == 0u) break;
      slot = (slot + 1u) & mask;
    }
  }
  if (!found) return false;

  float3 fine_radiance = 0.0;
  float fine_weight = 0.0;
  WrvWCacheTrilinear(entries, entry_count, frame, surface, level, fine_radiance, fine_weight);
  // The reflection's footprint at the hit is how much world space it blurs over; past two fine cells that is the coarse
  // level's job, and three levels of footprint reaches it completely.
  const float footprint = 2.0 * tan(max(roughness_half_angle, 0.0)) * hit_distance;
  float3 colour = fine_radiance;
  float filtered_weight = fine_weight;
  if (footprint > 2.0 * cell) {
    float3 coarse_radiance = 0.0;
    float coarse_weight = 0.0;
    WrvWCacheTrilinear(entries, entry_count, frame, surface, level + 3u, coarse_radiance, coarse_weight);
    const float blend = saturate(log2(max(footprint / (2.0 * cell), 1.0)) / 3.0);
    colour = lerp(fine_radiance, coarse_radiance, blend);
    filtered_weight = lerp(fine_weight, coarse_weight, blend);
  }
  // Below ten percent coverage the trilinear neighbourhood is mostly unseen texels, so there is no surface colour.
  if (filtered_weight < 0.1) return false;
  radiance = max(colour, 0.0);
  weight = filtered_weight * max(refl_cache.y, 0.0);
  return weight > 0.0;
}

// The reflection trace's outputs, so the surface pass can keep writing the same debug views: `hit` is 1 only at an exact
// hit and 0 at a thick hit or a miss, `probe_result` is WrvTraceProbe's code (0 unavailable, 1 miss, 2 thick hit, 3 hit),
// `fill_source` is where the hit's colour came from before the cache and probe colour lookups (0 none or miss, 1 the
// colour cube's mip fill, 2 the miss fallback), and the cache and probe colour fields describe which of the two later
// lookups coloured the hit.
struct WrvReflectionResult {
  float3 radiance;
  float occlusion;
  float hit_distance;
  float hit;
  uint probe_result;
  uint fill_source;
  float3 cache_radiance;
  float cache_weight;
  float probe_colour_weight;
};

// M3.24b probe reflection, the only hit path for surfaces and water: WrvTraceProbe marches the front probe for the exact
// surface position on or off screen, so an exact hit is filled from the probe colour cube's mip chain at the LOD its
// roughness footprint spans (M3.24c), or from the M3.1 miss fallback where no level of that chain has coverage. A thick
// hit takes the miss path too (M3.24f): the probe could not see that space, so the candidate is the surface of an occluder
// between the probe and the ray, and colouring it would paint that occluder's silhouette onto the reflection. A miss or an
// unavailable probe takes the fallback as well. The world-space cache then recolours the hit position, and M3.23b's probe
// colour lookup replaces that estimate with the screen's own colour at the same LOD. Both callers read this one
// expression, so the surface and water blur cannot diverge.
WrvReflectionResult WrvTraceReflection(float3 position, float3 normal, float3 reflection_dir, float tuned_roughness,
                                       float3 camera, Texture2DArray<uint> probe_front,
                                       Texture2DArray<float4> probe_colour, Texture2D<float4> sky,
                                       TextureCube<float4> env_cube, SamplerState sky_sampler,
                                       StructuredBuffer<uint4> cache_entries) {
  WrvReflectionResult result;
  result.radiance = 0.0;
  result.occlusion = 0.0;
  result.hit_distance = 0.0;
  result.hit = 0.0;
  result.probe_result = 0u;
  result.fill_source = 0u;
  result.cache_radiance = 0.0;
  result.cache_weight = 0.0;
  result.probe_colour_weight = 0.0;

  float3 probe_hit = 0.0;
  float probe_distance = 0.0;
  float probe_lod = 0.0;
  float3 hit_probe_centre = wrv_probe_front_centre.xyz;
  uint hit_probe_slice = 0u;
  if (wrv_probe_multi.x == 0u) {
    result.probe_result = WrvTraceProbe(position, normal, reflection_dir, probe_front, probe_hit, probe_distance);
  } else {
    // Floor-aware multi-probe ranking: penalize vertical separation across floors/ceilings so a lower-corridor probe
    // on the same Y level beats an upstairs camera/history probe. Keep a slight 0.95 bias for Probe 0 when roughly tied.
    uint best_slice_0 = 0u;
    uint best_slice_1 = 0u;
    uint best_slice_2 = 0u;
    float3 best_centre_0 = 0.0;
    float3 best_centre_1 = 0.0;
    float3 best_centre_2 = 0.0;
    float best_score_0 = kWrvSsrFloatMax;
    float best_score_1 = kWrvSsrFloatMax;
    float best_score_2 = kWrvSsrFloatMax;
    if (wrv_probe_front_centre.w >= 0.5) {
      const float3 d = position - wrv_probe_front_centre.xyz;
      // On the same floor (|dy| <= 3.5 m), always try the live front probe first so stale history probes never cut a
      // Voronoi seam across the room; history/remote probes still act as fallback on miss/thick-hit and take priority
      // on different floors (|dy| > 3.5 m).
      best_score_0 = (abs(d.y) <= 3.5) ? -1.0 : ((length(d.xz) + abs(d.y) * 4.0) * 0.95);
      best_centre_0 = wrv_probe_front_centre.xyz;
      best_slice_0 = 0u;
    }
    const uint extra_count = min(wrv_probe_multi.x, 4u);
    [loop]
    for (uint k = 1u; k <= extra_count; ++k) {
      const float4 extra = wrv_probe_extra_centres[k - 1u];
      if (extra.w < 0.5) continue;
      const float3 d = position - extra.xyz;
      const float score = length(d.xz) + abs(d.y) * 4.0;
      const uint slice = k * 6u;
      if (score < best_score_0) {
        best_score_2 = best_score_1;
        best_centre_2 = best_centre_1;
        best_slice_2 = best_slice_1;
        best_score_1 = best_score_0;
        best_centre_1 = best_centre_0;
        best_slice_1 = best_slice_0;
        best_score_0 = score;
        best_centre_0 = extra.xyz;
        best_slice_0 = slice;
      } else if (score < best_score_1) {
        best_score_2 = best_score_1;
        best_centre_2 = best_centre_1;
        best_slice_2 = best_slice_1;
        best_score_1 = score;
        best_centre_1 = extra.xyz;
        best_slice_1 = slice;
      } else if (score < best_score_2) {
        best_score_2 = score;
        best_centre_2 = extra.xyz;
        best_slice_2 = slice;
      }
    }
    [loop]
    for (uint candidate = 0u; candidate < 3u; ++candidate) {
      const float candidate_score = candidate == 0u ? best_score_0
          : (candidate == 1u ? best_score_1 : best_score_2);
      if (candidate_score >= kWrvSsrFloatMax) break;
      const float3 candidate_centre = candidate == 0u ? best_centre_0
          : (candidate == 1u ? best_centre_1 : best_centre_2);
      const uint candidate_slice = candidate == 0u ? best_slice_0
          : (candidate == 1u ? best_slice_1 : best_slice_2);
      float3 candidate_hit = 0.0;
      float candidate_distance = 0.0;
      const uint candidate_result = WrvTraceProbeAt(position, normal, reflection_dir, probe_front, candidate_centre,
                                                    candidate_slice, candidate_hit, candidate_distance);
      if (candidate == 0u) {
        result.probe_result = candidate_result;
        probe_hit = candidate_hit;
        probe_distance = candidate_distance;
        hit_probe_centre = candidate_centre;
        hit_probe_slice = candidate_slice;
      }
      if (candidate_result == 3u) {
        result.probe_result = 3u;
        probe_hit = candidate_hit;
        probe_distance = candidate_distance;
        hit_probe_centre = candidate_centre;
        hit_probe_slice = candidate_slice;
        break;
      }
    }
  }
  if (result.probe_result == 3u) {
    // Exact hit: the exact position names the surface, the march distance is the hit distance the denoiser reprojects
    // with, and the colour is the probe's colour at the footprint this surface's roughness spans. That LOD is the same one
    // the exact probe colour lookup below takes, so it is computed once here.
    const bool probe_colour_on = wrv_probe_trace.w >= 0.5f;
    if (probe_colour_on) {
      const float half_angle = tuned_roughness > 0.0 ? WrvReflectionHalfAngle(tuned_roughness) : 0.0;
      const float footprint_texels = 2.0 * tan(half_angle) * probe_distance
          / max(length(probe_hit - hit_probe_centre) * wrv_probe_trace.z, 1e-6);
      uint colour_w = 0u;
      uint colour_h = 0u;
      uint colour_faces = 0u;
      uint colour_levels = 1u;
      probe_colour.GetDimensions(0u, colour_w, colour_h, colour_faces, colour_levels);
      probe_lod = clamp(log2(max(footprint_texels, 1.0)) * max(wrv_probe_params.w, 0.0), 0.0,
                        min((float)max(colour_levels, 1u) - 1.0, 3.0));
    }
    result.hit_distance = probe_distance;
    result.hit = 1.0;
    float3 fill = 0.0;
    if (probe_colour_on
        && WrvProbeColourFillAt(probe_hit, probe_colour, sky_sampler, probe_lod, hit_probe_centre, hit_probe_slice,
                                fill)) {
      result.radiance = fill;
      result.occlusion = 1.0;
      result.fill_source = 1u;
    } else {
      WrvReflectionMissFallback(reflection_dir, tuned_roughness, sky, env_cube, sky_sampler, result.radiance,
                                result.occlusion);
      result.fill_source = 2u;
    }
  } else if (result.probe_result == 2u && wrv_probe_trace.w >= 0.5f && reflection_dir.y <= 0.05) {
    // Thick-hit occlusion nook: sample the probe colour cube along the reflection direction at a coarse mip before
    // falling back to sky (which is near-black indoors). Keep probe_result == 2u so hole-fill still runs cleanly.
    float3 fill = 0.0;
    const float3 dir_point = hit_probe_centre + reflection_dir * max(wrv_probe_params.x * 0.5, 1.0);
    if (WrvProbeColourFillAt(dir_point, probe_colour, sky_sampler, max(probe_lod, 2.0), hit_probe_centre,
                             hit_probe_slice, fill)) {
      result.radiance = fill;
      result.occlusion = 1.0;
      result.fill_source = 1u;
    } else {
      WrvReflectionMissFallback(reflection_dir, tuned_roughness, sky, env_cube, sky_sampler, result.radiance,
                                result.occlusion);
    }
  } else {
    // Miss, thick hit (with probe colour off) or unavailable probe: a thick hit means the probe cannot see that space,
    // so its candidate surface is an occluder's and the reflection shows no hit, no hit distance and no hit point to
    // recolour.
    WrvReflectionMissFallback(reflection_dir, tuned_roughness, sky, env_cube, sky_sampler, result.radiance,
                              result.occlusion);
  }

  // M3.21: the probe still decides where the reflection hits; the world-space hash cache supplies the lit colour stored
  // at that world position instead of the voxel grid. The lookup takes the roughness-only angle for its footprint.
  const float4 cache_point = result.hit > 0.0 ? float4(probe_hit, 1.0) : 0.0;
  if (WrvWorldCacheLookup(position, cache_point, reflection_dir, WrvReflectionRoughnessHalfAngle(tuned_roughness),
                          camera, cache_entries, refl_world_cache.x, refl_world_cache.y, result.cache_radiance,
                          result.cache_weight)) {
    result.radiance = lerp(result.radiance, result.cache_radiance, result.cache_weight);
  }

  // M3.23b: at an exact probe hit the probe's colour cube holds the exact screen colour of the surface the trace hit, so it
  // replaces the world cache's cell-coloured estimate wherever the screen has seen that surface. M3.24a: the cube's mip
  // chain is read at the LOD the surface's roughness footprint spans over the probe march distance, the same footprint a
  // Mirror SSR ray takes from the scene copy, so the SSR -> probe switch keeps its blur.
  if (result.probe_result == 3u && wrv_probe_trace.w >= 0.5f) {
    float3 probe_value = 0.0;
    if (WrvProbeColourAt(probe_hit, probe_front, probe_colour, sky_sampler, probe_lod, hit_probe_centre, hit_probe_slice,
                         probe_value, result.probe_colour_weight)) {
      result.radiance = probe_value;
      result.probe_colour_weight = 1.0;
    }
  }
  return result;
}

#endif  // WRV_REFLECTION_TRACE_HLSLI
