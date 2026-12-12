// wrv_reflection_trace.hlsli - WRV M3.2/M3.4 screen-space ray and specular cone shared by the lighting reflection chain
// (wrv_sssr_intersect, wrv_spec_cone) and the water trace (wrv_water_trace).
//
// The screen-space march is a CS 5.0 port of AMD's Intersect (customshaders/SSR/ShaderLibDX_AMD_SSSR, MIT; see
// Intersect.hlsl, ffx_sssr.h and Common.hlsl for CreateTBN/SampleGGXVNDF/ProjectDirection). The ray is a GGX VNDF sample
// whose alpha comes from the same Falcom half-angle the cone march reads (wrv_reflection_common.hlsli), then walked
// through the two-pass depth pyramid (wrv_hiz) in screen UV space with AMD's hierarchical advance. The hit is validated
// against the hit pixel's own depth and normal plus a confidence from SSR Depth Thickness, and its colour is the lit HDR
// scene reprojected through the game's motion vectors (CustomTAA_Reproject) or the half-resolution WRV sender radiance,
// sampled at the mip that spans the surface cone's footprint at the hit when the ray had no lobe sample (M3.12).
//
// The cone is the M3.1 specular cone plus the M3.1 miss fallback: the same march and fallback for surfaces and water, so
// their blur and misses cannot diverge. M3.13 adds the world cache lookup that recolours a cone hit from the WRV panoramic
// capture of lit screen pixels when a cached world position matches the hit. M3.20 adds the voxel ray, which returns a
// sharp hit point instead of integrating a cone and shares the miss fallback with it.
//
// Requires wrv_common.hlsli (clipmap constants, aniso face sampling) and wrv_reflection_common.hlsli (b10 and the Falcom
// angle mapping). The scene matrices are parameters because each caller declares its own cb_scene subset.

#ifndef WRV_REFLECTION_TRACE_HLSLI
#define WRV_REFLECTION_TRACE_HLSLI

#include "wrv_gi_sh_common.hlsli"  // WrvHemiOctEncode for the miss fallback's remembered sky
#include "../taa/taa_reproject.hlsli"

static const float kWrvSsrFloatMax = 3.402823466e+38;
static const float kWrvSsrGoldenRatio = 1.61803398875;
static const float kWrvConeMinAlpha = 1e-4;

struct WrvSsrHit {
  float3 radiance;
  float confidence;
  float distance;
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

// AMD's FFX_SSSR_HierarchicalRaymarch with the depth direction taken from the game.
float3 WrvSsrHierarchicalRaymarch(Texture2D<float> hiz, float3 origin, float3 direction, bool is_mirror, uint2 full,
                                  uint most_detailed_mip, uint max_intersections) {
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
      if (current_mip == 0u) break;
      --current_mip;
      mip_resolution *= 2.0;
    }
  }
  return position;
}

// AMD's FFX_SSSR_ValidateHit (frustum, self-hit, background, backface, thickness) and the hit's colour fetch. A miss
// writes zero confidence so the cone takes over there. M3.12: a non-zero `cone_half_angle` (a Mirror ray with roughness)
// fetches the colour from the scene-copy mip whose texels span that cone's footprint at the hit, so the screen-space
// reflection blurs by the surface's roughness instead of staying razor sharp.
WrvSsrHit WrvSsrTraceHit(Texture2D<float> hiz, Texture2D<uint4> mrt0, Texture2D<float4> scene,
                         Texture2D<float4> depth, Texture2D<float4> motion, SamplerState point_sampler,
                         SamplerState linear_sampler, float3 screen_origin, float2 uv, float3 hit, uint2 full,
                         uint2 mrt_dims, float4x4 proj_inv, float4x4 view_proj_inv, float cone_half_angle) {
  WrvSsrHit result;
  result.radiance = 0.0;
  result.confidence = 0.0;
  result.distance = 0.0;
  if (!all(hit.xy >= 0.0) || !all(hit.xy <= 1.0)) return result;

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
  const bool back_face = dot(hit_normal, world_ray) > 0.0;
  const float3 view_hit = WrvSsrScreenToView(hit, proj_inv);
  float confidence = 0.0;
  if (!self_hit && !hit_sky && !back_face && world_length <= max(refl_ssr_hit.w, 1.0)) {
    const float3 view_surface = WrvSsrScreenToView(float3(hit.xy, surface_z), proj_inv);
    const float thickness_distance = length(view_surface - view_hit);
    confidence = 1.0 - smoothstep(0.0, max(refl_ssr_hit.z, 0.01), thickness_distance);
    confidence *= confidence;
  }

  float3 radiance = 0.0;
  if (confidence > 0.0) {
    // M3.12 screen-space cone sampling: the cone's footprint at the hit (world span over the view frustum's size there)
    // picks the scene-copy mip. The radiance texture has a single level, so it stays on 0 there.
    float lod = 0.0;
    if (cone_half_angle > 0.0) {
      const float3 view_top = WrvSsrScreenToView(float3(0.5, 0.0, hit.z), proj_inv);
      const float tan_half_fov = abs(view_top.y / view_top.z);
      uint scene_w = 0u;
      uint scene_h = 0u;
      uint scene_levels = 0u;
      scene.GetDimensions(0, scene_w, scene_h, scene_levels);
      const float footprint_px =
          (2.0 * tan(cone_half_angle) * world_length) / (2.0 * tan_half_fov * abs(view_hit.z)) * (float)scene_h;
      lod = clamp(log2(max(footprint_px, 1.0)) * max(refl_denoiser.w, 0.0), 0.0, (float)max(scene_levels, 1u) - 1.0);
    }
    if ((refl_ssr_flags.z & 4u) != 0u) {
      // WRV radiance: the current frame's half-resolution sender radiance, no history.
      radiance = max(scene.SampleLevel(linear_sampler, hit.xy, lod).rgb, 0.0);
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
        radiance = max(scene.SampleLevel(linear_sampler, history_uv, lod).rgb, 0.0);
      } else {
        confidence = 0.0;
      }
    }
  }

  result.radiance = radiance;
  result.confidence = confidence;
  result.distance = confidence > 0.0 ? world_length : 0.0;
  return result;
}

// M3.2 hand-off weight: the screen-space hit confidence faded out as the surface gets rough, as it turns to face the
// camera and toward the screen border, then scaled by Confidence Strength. 1 means the screen-space hit fully replaces
// this texel's cone.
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

// M3.1 miss fallback, shared by the cone and the M3.20 voxel ray so their misses cannot diverge: the remaining
// transmittance takes the mode's fallback. Mode 0 Sky + Env cube, 1 Env cube only, 2 Sky only, 3 Black.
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
    const float3 sampled = env_cube.SampleLevel(sky_sampler, float3(1.0, -1.0, -1.0) * direction, env_mip).rgb;
    if (all(isfinite(sampled))) {
      env = max(sampled, 0.0);
      env_weight = 1.0;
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
      fallback = lerp(env, sky_value, sky_confidence);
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

// M3.1 specular cone plus the M3.1 miss fallback, shared by the surface cone pass and the water trace. The march starts
// at P + N * Start Offset * C0 voxel, grows the footprint and step with the cone width and the travelled distance, and
// stops at Max Distance or Opacity Cutoff; the remaining transmittance takes the Miss Fallback (remembered sky,
// environment cube at the Falcom-matched mip, both blended by sky confidence, or black). `cache_point` is where the cone
// first reached half coverage clear of the starting surface, with `w = 1` when a sample qualified and `w = 0` when none
// did, so the world cache never matches the reflecting surface itself.
void WrvTraceSpecularCone(float3 position, float3 normal, float3 reflection_dir, float tuned_roughness,
                          SamplerState face_sampler, Texture2D<float4> sky, TextureCube<float4> env_cube,
                          SamplerState sky_sampler, out float3 radiance, out float occlusion, out float hit_distance,
                          out float cone_hit, out float4 cache_point) {
  radiance = 0.0;
  occlusion = 0.0;
  hit_distance = 0.0;
  cone_hit = 0.0;
  cache_point = 0.0;

  const float voxel_c0 = max(wrv_cascade_voxel_size[0].x, 1e-4);
  const float3 origin = position + normal * (max(refl_cone.z, 0.0) * voxel_c0);
  const float half_angle = WrvReflectionHalfAngle(tuned_roughness);
  const float tan_half = max(tan(max(half_angle, 1e-4)), 1e-4);
  const float max_distance = max(refl_trace.y, 1e-3);
  const float step_scale = max(refl_cone.y, 0.01);
  const float growth = max(refl_fallback.w, 0.0);
  const float leak_bias = max(refl_denoise.w, 0.0);
  const uint max_steps = clamp((uint)refl_cone.x, 1u, 256u);
  const float opacity_cutoff = saturate(refl_cone.w);

  // M3.15: `hit_distance` is set by the first touch, which is usually the reflecting surface a voxel or two away. The
  // world cache needs a point beyond it, so it accumulates its own occlusion from samples clear of the start.
  float cache_occlusion = 0.0;
  float cache_distance = 0.0;
  float cache_travel_sum = 0.0;
  float cache_weight_sum = 0.0;

  // A cone narrower than the voxels it samples reads single voxels, which is the noise the playtest reported. The
  // footprint therefore never drops below the voxel size of the cascade the previous sample came from (C0 before the
  // first sample), so a sharp cone widens to the voxel grid it can actually resolve. Cone Step Growth widens it further
  // with distance, which lets a long cone reach the far cascades in the same step budget.
  float footprint_voxel = voxel_c0;
  float travel = max(voxel_c0 * 0.5, 1e-3);
  [loop]
  for (uint step = 0u; step < max_steps; ++step) {
    if (travel > max_distance) break;
    const float footprint = max(max(2.0 * travel * tan_half, travel * growth), footprint_voxel);
    uint cascade = 0u;
    bool in_bounds = false;
    const float3 sample_pos = origin + reflection_dir * travel;
    const float4 sample = WrvSampleAnisoFaces(sample_pos, reflection_dir, footprint, 1.0, face_sampler, cascade,
                                              in_bounds);
    if (!in_bounds) break;
    const float voxel_c = max(wrv_cascade_voxel_size[cascade].x, voxel_c0);
    footprint_voxel = voxel_c;
    const float step_length = max(voxel_c, footprint * 0.75 * step_scale);
    if (sample.a > kWrvConeMinAlpha) {
      const float opacity = saturate(sample.a * leak_bias);
      const float step_alpha =
          1.0 - pow(max(1.0 - opacity, kWrvConeMinAlpha), step_length / max(footprint, voxel_c));
      if (hit_distance <= 0.0) hit_distance = travel;
      radiance += (1.0 - occlusion) * step_alpha * sample.rgb;
      occlusion += (1.0 - occlusion) * step_alpha;
      if (dot(sample_pos - position, normal) >= 1.5 * footprint) {
        const float cache_step_weight = (1.0 - cache_occlusion) * step_alpha;
        cache_travel_sum += cache_step_weight * travel;
        cache_weight_sum += cache_step_weight;
        cache_occlusion += (1.0 - cache_occlusion) * step_alpha;
        if (cache_distance <= 0.0 && cache_occlusion >= 0.5) cache_distance = travel;
      }
    }
    if (occlusion >= opacity_cutoff) break;
    travel += step_length;
  }
  cone_hit = occlusion;
  if (cache_distance <= 0.0 && cache_weight_sum > 1e-6) cache_distance = cache_travel_sum / cache_weight_sum;
  if (cache_distance > 0.0) cache_point = float4(origin + reflection_dir * cache_distance, 1.0);

  WrvReflectionMissFallback(reflection_dir, tuned_roughness, sky, env_cube, sky_sampler, radiance, occlusion);
}

// M3.20 voxel ray: the reflection's hit point only. The march walks the finest cascade containing each sample, skips
// empty space on a coarse mip and descends to mip 0 where the volume is occupied, so a hit is a mip-0 sample at half
// coverage that is clear of the reflecting surface, bisected to the crossing. The colour is the voxel face there,
// blurred only by the roughness footprint, and it does not integrate anything: reflections stay as sharp as the grid
// allows and the world cache or the miss fallback supplies the rest.
// M3.20b: every advance skips to the far boundary of the current texel at the current mip (the volume is world
// anchored, so texel boundaries are multiples of the texel size) instead of a fraction of a texel, and partial mip-0
// coverage is treated as empty rather than crawled through. When the step budget runs out without a hit, the specular
// cone above takes over with the same start, extent, miss fallback and outputs, so an exhausted ray cannot leave a
// black hole; only the Max Distance and outside-every-cascade ends remain misses.
static const uint kWrvReflRaySteps = 128u;
static const uint kWrvReflRayBisections = 4u;
static const float kWrvReflRayEmpty = 0.02;
static const float kWrvReflRayHit = 0.5;

void WrvTraceReflectionRay(float3 position, float3 normal, float3 dir, float tuned_roughness,
                           SamplerState face_sampler, Texture2D<float4> sky, TextureCube<float4> env_cube,
                           SamplerState sky_sampler, out float3 radiance, out float occlusion, out float hit_distance,
                           out float cone_hit, out float4 cache_point) {
  radiance = 0.0;
  occlusion = 0.0;
  hit_distance = 0.0;
  cone_hit = 0.0;
  cache_point = 0.0;

  const float voxel_c0 = max(wrv_cascade_voxel_size[0].x, 1e-4);
  const float3 origin = position + normal * (max(refl_cone.z, 0.0) * voxel_c0);
  const float max_distance = max(refl_trace.y, 1e-3);
  const float tan_half = max(tan(WrvReflectionRoughnessHalfAngle(tuned_roughness)), 1e-4);

  float travel = max(0.5 * voxel_c0, 1e-3);
  float previous_travel = travel;
  uint mip = 2u;
  bool hit = false;
  bool ran_out_of_steps = true;
  float hit_voxel = voxel_c0;
  [loop]
  for (uint step = 0u; step < kWrvReflRaySteps; ++step) {
    if (travel > max_distance) {
      ran_out_of_steps = false;
      break;
    }
    const float3 pos = origin + dir * travel;
    uint cascade = 0u;
    int3 window = int3(0, 0, 0);
    if (!WrvSelectCascade(pos, cascade, window)) {
      ran_out_of_steps = false;
      break;
    }
    const float voxel = max(wrv_cascade_voxel_size[cascade].x, 1e-4);
    const float coverage = WrvSampleAnisoCascade(pos, cascade, dir, (float)mip, 0.0, face_sampler).a;
    // Distance to the far boundary of the current texel at this mip, per axis, then the nearest crossing. The stored
    // volume is world anchored modulo the grid, so a texel of size s spans multiples of s in world space.
    const float texel = voxel * (float)(1u << mip);
    const float3 texel_t =
        ((floor(pos / texel) + (dir > 0.0 ? 1.0 : 0.0)) * texel - pos) / dir;
    float texel_exit = kWrvSsrFloatMax;
    if (abs(dir.x) > 1e-6) texel_exit = min(texel_exit, texel_t.x);
    if (abs(dir.y) > 1e-6) texel_exit = min(texel_exit, texel_t.y);
    if (abs(dir.z) > 1e-6) texel_exit = min(texel_exit, texel_t.z);
    texel_exit = max(texel_exit + 0.01 * voxel, 0.25 * voxel);
    if (mip > 0u && coverage < kWrvReflRayEmpty) {
      // Nothing in this texel: skip it and coarsen so the ray covers the empty space in few steps.
      previous_travel = travel;
      travel += texel_exit;
      mip = min(mip + 1u, 3u);
    } else if (mip > 0u) {
      // Something in this texel: refine without advancing, so the ray cannot step over it.
      mip -= 1u;
    } else if (coverage >= kWrvReflRayHit
        && (dot(pos - position, normal) >= voxel || travel >= 3.0 * voxel)) {
      hit = true;
      hit_voxel = voxel;
      break;
    } else if (coverage >= kWrvReflRayHit) {
      // Occupied at mip 0 but still on the reflecting surface: step a full voxel and test again.
      previous_travel = travel;
      travel += voxel;
    } else {
      // Partial coverage at mip 0 is a surface edge, not a hit: skip the texel and back off to mip 1.
      previous_travel = travel;
      travel += texel_exit;
      mip = 1u;
    }
  }

  if (!hit) {
    if (ran_out_of_steps) {
      // Out of steps is not a miss: the cone shares this start, extent and fallback, so it finishes the ray's job.
      WrvTraceSpecularCone(position, normal, dir, tuned_roughness, face_sampler, sky, env_cube, sky_sampler, radiance,
                           occlusion, hit_distance, cone_hit, cache_point);
      return;
    }
    WrvReflectionMissFallback(dir, tuned_roughness, sky, env_cube, sky_sampler, radiance, occlusion);
    return;
  }

  // The crossing into occupied space lies between the last advance and the mip-0 hit; bisect it so the hit point and
  // its cache position do not snap to a coarse step.
  float crossing_lo = previous_travel;
  float crossing_hi = travel;
  [unroll]
  for (uint bisection = 0u; bisection < kWrvReflRayBisections; ++bisection) {
    const float mid = 0.5 * (crossing_lo + crossing_hi);
    const float3 pos = origin + dir * mid;
    uint cascade = 0u;
    int3 window = int3(0, 0, 0);
    const float coverage = WrvSelectCascade(pos, cascade, window)
        ? WrvSampleAnisoCascade(pos, cascade, dir, 0.0, 0.0, face_sampler).a
        : 0.0;
    if (coverage >= kWrvReflRayHit) {
      crossing_hi = mid;
    } else {
      crossing_lo = mid;
    }
  }

  const float3 hit_pos = origin + dir * crossing_hi;
  const float footprint = max(2.0 * tan_half * crossing_hi, hit_voxel);
  uint hit_cascade = 0u;
  bool hit_in_bounds = false;
  radiance = WrvSampleAnisoFaces(hit_pos, dir, footprint, 1.0, face_sampler, hit_cascade, hit_in_bounds).rgb;
  hit_distance = crossing_hi;
  cache_point = float4(hit_pos, 1.0);
  occlusion = 1.0;
  cone_hit = 1.0;
}

// M3.13 world cache lookup: the cone decides where the reflected ray hits and hands over a hit point clear of the
// reflecting surface, and the cached cube of lit screen pixels with world positions supplies the colour there when a
// cached texel lies within the cone's footprint of the hit. The position cube is point-sampled (texels must not bleed),
// the colour cube trilinearly at the mip whose texels span `cw`, and the tolerance widens the position match to at least
// the cascade-0 voxel the cone resolves. `cone_hit` is the cone's own opacity before the miss fallback: a miss has no
// geometry to colour, and a hit within the tolerance radius of the reflecting point itself is rejected (M3.15). M3.16
// refines the voxel-precise point along `dir` against those cached positions before the position match. M3.17 takes the
// roughness-only angle (no Cone Min Aperture floor) for the colour lod and keeps the floored angle for the match, and
// reports the sampled colour even when the weight is 0, for the Reflection Cache debug view. M3.18 divides the sampled
// colour by its alpha, which is the colour cube's validity, so the mip chains cannot darken a lookup where never-seen
// texels join the footprint.
// Refinement step counts are fixed: the window is only a couple of tolerance widths wide.
static const uint kWrvReflCacheRefineSteps = 8u;
static const uint kWrvReflCacheRefineBisections = 4u;

bool WrvReflCacheLookup(float3 origin, float4 hit, float3 dir, float roughness_half_angle, float cone_hit, float3 camera,
                        TextureCube<float4> colour, TextureCube<float4> position, SamplerState point_sampler,
                        SamplerState linear_sampler, out float3 radiance, out float weight) {
  radiance = 0.0;
  weight = 0.0;
  if (refl_cache.x < 0.5 || cone_hit <= 0.0) return false;
  if (hit.w < 0.5) return false;
  const float hit_distance = length(hit.xyz - origin);
  if (hit_distance <= 1e-6) return false;
  const float3 to_hit = hit.xyz - camera;
  const float length_to_hit = length(to_hit);
  if (length_to_hit <= 1e-6) return false;

  uint position_size = 0u;
  uint position_levels = 0u;
  position.GetDimensions(position_size, position_levels);
  uint colour_size = 0u;
  uint colour_levels = 0u;
  colour.GetDimensions(colour_size, colour_levels);
  // One cache texel covers 2/L of the field of view at the hit, i.e. this much world space; the cone's own width is the
  // footprint the colour is blurred by.
  const float texel_world = length_to_hit * 2.0 / max((float)position_size, 1.0);
  // The colour lod uses the unfloored angle, so the cache keeps its screen detail. The match keeps the floored width: a
  // very rough cone's width is too coarse to prove a cache texel belongs to the same surface, so the tolerance's width
  // term caps at 0.1 of the hit distance as well.
  const float cone_width = 2.0 * tan(max(roughness_half_angle, 0.0)) * hit_distance;
  const float matched_half_angle = min(max(roughness_half_angle, refl_trace.x), WRV_REFLECTION_PI * 0.5);
  const float match_width = 2.0 * tan(max(matched_half_angle, 0.0)) * hit_distance;
  const float tolerance = max(refl_cache.z, 0.01)
      * max(max(min(match_width, 0.1 * hit_distance), 2.0 * texel_world),
            max(wrv_cascade_voxel_size[0].x, 1e-4));
  // A hit inside the match radius of the reflecting point is that point's own surface, so it cannot colour itself.
  if (hit_distance < 2.0 * tolerance) return false;

  // March the cache positions along the reflection direction over the tolerance window and bisect the first
  // front-to-behind crossing, so the direction to the colour cube is not limited by the cone's voxel precision.
  float3 refined_hit = hit.xyz;
  {
    const float window = 2.0 * tolerance;
    bool prev_in_front = false;
    float prev_t = -window;
    float crossing_lo = 0.0;
    float crossing_hi = 0.0;
    bool crossing = false;
    for (uint step = 0u; step < kWrvReflCacheRefineSteps && !crossing; ++step) {
      const float t = -window + 2.0 * window * (float)step / (float)(kWrvReflCacheRefineSteps - 1u);
      const float3 sample_pos = hit.xyz + dir * t;
      const float3 to_sample = sample_pos - camera;
      const float sample_distance = length(to_sample);
      const float4 sample_cached = position.SampleLevel(point_sampler, to_sample / max(sample_distance, 1e-6), 0.0);
      const bool in_front = sample_cached.w > 0.0 && sample_distance < length(sample_cached.xyz - camera);
      if (in_front) {
        prev_in_front = true;
        prev_t = t;
      } else {
        // A valid texel farther than the sample means the ray has passed behind the cached surface; invalid texels are
        // neither and break the in-front run.
        if (prev_in_front && sample_cached.w > 0.0) {
          crossing_lo = prev_t;
          crossing_hi = t;
          crossing = true;
        }
        prev_in_front = false;
      }
    }
    if (crossing) {
      for (uint bisection = 0u; bisection < kWrvReflCacheRefineBisections; ++bisection) {
        const float mid = 0.5 * (crossing_lo + crossing_hi);
        const float3 sample_pos = hit.xyz + dir * mid;
        const float3 to_sample = sample_pos - camera;
        const float sample_distance = length(to_sample);
        const float4 sample_cached = position.SampleLevel(point_sampler, to_sample / max(sample_distance, 1e-6), 0.0);
        if (sample_cached.w > 0.0 && sample_distance < length(sample_cached.xyz - camera)) {
          crossing_lo = mid;
        } else {
          crossing_hi = mid;
        }
      }
      refined_hit = hit.xyz + dir * (0.5 * (crossing_lo + crossing_hi));
    }
  }

  const float3 to_refined = refined_hit - camera;
  const float refined_distance = length(to_refined);
  if (refined_distance <= 1e-6) return false;
  const float3 cube_dir = to_refined / refined_distance;
  const float refined_texel_world = refined_distance * 2.0 / max((float)position_size, 1.0);
  const float4 cached = position.SampleLevel(point_sampler, cube_dir, 0.0);
  const float position_weight =
      cached.w > 0.0 ? 1.0 - smoothstep(tolerance, 2.0 * tolerance, length(cached.xyz - refined_hit)) : 0.0;
  weight = saturate(cached.w * 2.0) * position_weight * max(refl_cache.y, 0.0);

  const float lod = clamp(log2(max(cone_width / max(refined_texel_world, 1e-6), 1.0)), 0.0,
                          (float)max(colour_levels, 1u) - 1.0);
  const float4 sampled = colour.SampleLevel(linear_sampler, cube_dir, lod);
  if (!all(isfinite(sampled))) {
    weight = 0.0;
    return false;
  }
  // M3.18: alpha is the colour cube's validity, so a mip averages never-seen black texels into its rgb. Dividing the sample
  // by its alpha recovers the mean of the valid texels that mip covers; below five percent validity there is no colour.
  if (sampled.a < 0.01) {
    weight = 0.0;
    return false;
  }
  radiance = max(sampled.rgb / sampled.a, 0.0);
  return weight > 0.0;
}

#endif  // WRV_REFLECTION_TRACE_HLSLI
