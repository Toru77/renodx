// wrv_spec_cone.cs_5_0.hlsl - WRV M3.1/M3.2 specular cone trace.
//
// One thread per trace texel (Trace Resolution Full/Half/Quarter of the internal depth size). Reads the reflection guide
// at the texel's representative full-resolution pixel, reconstructs the surface, and marches a cone of the
// Falcom-matched half-angle through the six-face anisotropic clipmap with the shared WrvSampleAnisoFaces. The march, its
// stop rules and the Miss Fallback are the shared WrvTraceSpecularCone in wrv_reflection_trace.hlsli, so the M3.4 water
// trace marches the same cone.
//
// M3.2 hand-off: the screen-space trace ran first and wrote a hit confidence per trace texel. This pass resolves that
// confidence and radiance over the 5x5 trace neighbourhood, then turns the result into the hand-off weight (resolved
// coverage x roughness fade x grazing fade x edge fade x Confidence Strength) and takes the screen-space radiance where it
// is confident, tracing the cone only where the weight is below 0.99. The hit distance and the weight are kept for the
// M3.3 denoiser and the debug views.
//
// Inputs: t0 guide, t1 depth, t2 mrt0, t3 resolved sky (optional), t4 environment cube (optional), t5 front probe colour,
// t6 screen-space result and confidence, t7 screen-space hit distance, t8 the world-space hash cache entries (optional),
// t9 the front reflection probe (optional), t10..t15 face radiance, b0 cb_scene, b9 WrvProbe, b10 WrvReflection,
// b11 WrvClipmap, b12 WrvPass. s0 face sampler, s1 linear clamp.
// Outputs: u0 rgb radiance + coverage, u1 hit distance, u2 (screen-space weight, cone occlusion, cache weight, probe result
// code / 6) for the debug views, u3 (world-cache lookup radiance, lookup weight) for the Reflection Cache debug view.
//
// M3.23: Reflection Hit = Probe marches the front probe for an exact surface position, on or off screen, and takes the
// world cache's colour there with the voxel radiance as fill; it falls back to the voxel ray while no probe is ready.
// M3.23b: at that hit the probe's colour cube holds the exact lit screen colour of the surface, which replaces the world
// cache's estimate where the screen has seen it, read at the mip chain level the surface's roughness footprint spans.

#define WRV_GI_SH_NO_CBUFFER
#include "../../include/mrt_normal.hlsli"
#include "wrv_common.hlsli"
#include "wrv_gi_sh_common.hlsli"
#include "wrv_reflection_common.hlsli"
#include "wrv_reflection_trace.hlsli"
#include "wrv_reflection_probe.hlsli"

Texture2D<float4> g_refl_guide : register(t0);
Texture2D<float> g_depth : register(t1);
Texture2D<uint4> g_mrt0 : register(t2);
Texture2D<float4> g_sky : register(t3);
TextureCube<float4> g_env_cube : register(t4);
Texture2DArray<float4> g_probe_colour : register(t5);
Texture2D<float4> g_ssr_result : register(t6);
Texture2D<float> g_ssr_distance : register(t7);
StructuredBuffer<uint4> g_refl_world_cache : register(t8);
Texture2DArray<uint> g_probe_front : register(t9);
RWTexture2D<float4> g_refl_cone : register(u0);
RWTexture2D<float> g_refl_cone_distance : register(u1);
RWTexture2D<float4> g_refl_source : register(u2);
RWTexture2D<float4> g_refl_cache_debug : register(u3);

SamplerState g_face_sampler : register(s0);
SamplerState g_sky_sampler : register(s1);

cbuffer cb_scene : register(b0)
{
  float4x4 viewInv_g : packoffset(c4);
  float4x4 projInv_g : packoffset(c12);
  float4x4 viewProjInv_g : packoffset(c20);
};

[numthreads(8, 8, 1)]
void main(uint2 tp : SV_DispatchThreadID)
{
  const uint trace_w = refl_dims.x;
  const uint trace_h = refl_dims.y;
  const uint full_w = refl_dims.z;
  const uint full_h = refl_dims.w;
  if (trace_w == 0u || trace_h == 0u || tp.x >= trace_w || tp.y >= trace_h) return;

  const uint divisor = max(refl_flags.z, 1u);
  const uint2 pf = min(tp * divisor + divisor / 2u, max(uint2(full_w, full_h), uint2(1u, 1u)) - 1u);
  const float2 uv = (float2(pf) + 0.5) / float2(full_w, full_h);
  const float4 guide = g_refl_guide.Load(int3(pf, 0));
  if (guide.z <= 0.0) {
    g_refl_cone[tp] = float4(0.0, 0.0, 0.0, 0.0);
    g_refl_cone_distance[tp] = 0.0;
    g_refl_source[tp] = float4(0.0, 0.0, 0.0, 0.0);
    g_refl_cache_debug[tp] = float4(0.0, 0.0, 0.0, 0.0);
    return;
  }

  const float depth = g_depth.Load(int3(pf, 0)).x;
  const bool is_sky = (refl_flags.y != 0u) ? (depth <= 0.0f) : (depth >= 1.0f);
  if (is_sky) {
    g_refl_cone[tp] = float4(0.0, 0.0, 0.0, 0.0);
    g_refl_cone_distance[tp] = 0.0;
    g_refl_source[tp] = float4(0.0, 0.0, 0.0, 0.0);
    g_refl_cache_debug[tp] = float4(0.0, 0.0, 0.0, 0.0);
    return;
  }

  const float4 world_h = mul(float4(uv.x * 2.0 - 1.0, 1.0 - uv.y * 2.0, depth, 1.0), viewProjInv_g);
  const float3 position = world_h.xyz / max(world_h.w, 1e-6);
  const float3 normal = DecodeFalcomMrtNormalAsGame(g_mrt0.Load(int3(pf, 0)).xy);
  const float3 camera = float3(viewInv_g._m30, viewInv_g._m31, viewInv_g._m32);
  const float3 view_dir = normalize(position - camera);
  const float3 reflection_dir = reflect(view_dir, normal);

  // M3.8: resolve the screen-space result over the trace neighbourhood before the hand-off, so the weight blends a smooth
  // coverage instead of one ray's hit or miss. M3.12 widens it to 5x5 with a Gaussian spatial weight, so a confident patch
  // of screen-space hits fades out over more texels and its edges stop showing. A neighbour's weight is its SSR confidence
  // times a normal match, a relative view-depth match (rejected beyond 5%) and that spatial weight; the coverage is the
  // weighted sum over the confidence-free weights.
  float4 ssr = float4(0.0, 0.0, 0.0, 0.0);
  float ssr_distance = 0.0;
  float ssr_weight = 0.0;
  if (refl_ssr.x != 0u) {
    const uint2 full_dims = max(uint2(full_w, full_h), uint2(1u, 1u));
    const float centre_view_depth = -WrvSsrScreenToView(float3(uv, depth), projInv_g).z;
    const float gaussian_sigma = 1.5;
    float3 ssr_sum = 0.0;
    float weight_sum = 0.0;
    float geometry_sum = 0.0;
    float best_weight = 0.0;
    float best_distance = 0.0;
    [unroll]
    for (int dy = -2; dy <= 2; ++dy) {
      [unroll]
      for (int dx = -2; dx <= 2; ++dx) {
        const float2 offset = float2(dx, dy);
        const float spatial_weight = exp(-dot(offset, offset) / (2.0 * gaussian_sigma * gaussian_sigma));
        const uint2 coord = (uint2)clamp(int2(tp) + int2(dx, dy), int2(0, 0), int2(trace_w, trace_h) - 1);
        const uint2 neighbour_pf = min(coord * divisor + divisor / 2u, full_dims - 1u);
        const float4 neighbour_result = g_ssr_result.Load(int3(coord, 0));
        const float3 neighbour_normal = DecodeFalcomMrtNormalAsGame(g_mrt0.Load(int3(neighbour_pf, 0)).xy);
        const float3 neighbour_view = WrvSsrScreenToView(
            float3((float2(neighbour_pf) + 0.5) / float2(full_dims), g_depth.Load(int3(neighbour_pf, 0)).x),
            projInv_g);
        const float relative_depth = abs(-neighbour_view.z - centre_view_depth) / max(centre_view_depth, 1e-4);
        const float depth_weight = saturate(1.0 - relative_depth / 0.05);
        const float normal_weight = pow(saturate(dot(normal, neighbour_normal)), 16.0);
        const float geometry_weight = depth_weight * normal_weight * spatial_weight;
        const float weight = saturate(neighbour_result.a) * geometry_weight;
        ssr_sum += neighbour_result.rgb * weight;
        weight_sum += weight;
        geometry_sum += geometry_weight;
        if (weight > best_weight) {
          best_weight = weight;
          best_distance = g_ssr_distance.Load(int3(coord, 0));
        }
      }
    }
    const float4 centre_result = g_ssr_result.Load(int3(tp, 0));
    ssr = float4(weight_sum > 0.0 ? ssr_sum / weight_sum : centre_result.rgb,
                 geometry_sum > 0.0 ? saturate(weight_sum / geometry_sum) : 0.0);
    ssr_distance = centre_result.a > 0.0 ? g_ssr_distance.Load(int3(tp, 0)) : best_distance;
    ssr_weight = WrvSsrHandoffWeight(uv, normal, view_dir, guide.x, ssr.a);
  }

  float3 radiance = 0.0;
  float occlusion = 0.0;
  float hit_distance = 0.0;
  // The cone's own opacity before the miss fallback: the debug view's cone-versus-fallback split.
  float cone_hit = 0.0;
  // M3.15: the cone's own hit point clear of the reflecting surface, with w = 1 when it exists and 0 when the cone
  // never left that surface.
  float4 cache_point = 0.0;
  // M3.23/M3.23b: the probe's own result (0 unavailable, 1 miss, 2 thick hit, 3 hit) and the position it hit, so the
  // colour lookup runs on the same point after the world-cache lerp below.
  uint probe_result = 0u;
  float3 probe_hit = 0.0;
  if (ssr_weight < 0.99) {
    const uint hit_mode = (uint)round(refl_cache.w);
    if (hit_mode == 2u) {
      float probe_distance = 0.0;
      probe_result = WrvTraceProbe(position, normal, reflection_dir, g_probe_front, probe_hit, probe_distance);
      if (probe_result >= 2u) {
        // Hit or thick hit: the exact position names the surface, so the voxel face there is only the fill the world cache
        // refines below, and the march distance is the hit distance the denoiser reprojects with.
        uint cascade = 0u;
        bool in_bounds = false;
        const float footprint = max(wrv_cascade_voxel_size[0].x,
                                    2.0 * tan(WrvReflectionRoughnessHalfAngle(guide.x)) * probe_distance);
        radiance = WrvSampleAnisoFaces(probe_hit, reflection_dir, footprint, 1.0, g_face_sampler, cascade, in_bounds).rgb;
        occlusion = 1.0;
        hit_distance = probe_distance;
        cone_hit = 1.0;
        cache_point = float4(probe_hit, 1.0);
      } else if (probe_result == 1u) {
        WrvReflectionMissFallback(reflection_dir, guide.x, g_sky, g_env_cube, g_sky_sampler, radiance, occlusion);
      } else {
        // No valid front probe yet: the voxel ray keeps reflections alive until one is ready.
        WrvTraceReflectionRay(position, normal, reflection_dir, guide.x, g_face_sampler, g_sky, g_env_cube,
                              g_sky_sampler, radiance, occlusion, hit_distance, cone_hit, cache_point);
      }
    } else if (hit_mode == 1u) {
      WrvTraceReflectionRay(position, normal, reflection_dir, guide.x, g_face_sampler, g_sky, g_env_cube,
                            g_sky_sampler, radiance, occlusion, hit_distance, cone_hit, cache_point);
    } else {
      WrvTraceSpecularCone(position, normal, reflection_dir, guide.x, g_face_sampler, g_sky, g_env_cube,
                           g_sky_sampler, radiance, occlusion, hit_distance, cone_hit, cache_point);
    }
  }

  // M3.21: the ray or cone still decides where the reflection hits; the world-space hash cache supplies the lit colour
  // stored at that world position instead of the voxel grid, so the SSR -> cone switch keeps screen-detail colour off
  // screen. The lookup takes the roughness-only angle for its footprint, and reports the sampled colour for the
  // Reflection Cache debug view. M3.23's probe hit only supplies the position, so it runs this same lookup once.
  float3 cache_radiance = 0.0;
  float cache_weight = 0.0;
  if (WrvWorldCacheLookup(position, cache_point, reflection_dir, WrvReflectionRoughnessHalfAngle(guide.x), camera,
                         g_refl_world_cache, refl_world_cache.x, refl_world_cache.y, cache_radiance, cache_weight)) {
    radiance = lerp(radiance, cache_radiance, cache_weight);
  }

  // M3.23b: at a probe hit the probe's colour cube holds the exact screen colour of the surface the trace hit, so it
  // replaces the world cache's cell-coloured estimate wherever the screen has seen that surface. It runs on this pass's
  // single cache-point lookup, never twice. M3.24a: the cube's mip chain is read at the LOD the surface's roughness
  // footprint spans over the probe march distance (hit_distance for these results), the same footprint a Mirror SSR ray
  // takes from the scene copy, so the SSR -> probe switch keeps its blur.
  float probe_colour_weight = 0.0;
  if (probe_result >= 2u && wrv_probe_trace.w >= 0.5f) {
    const float half_angle = guide.x > 0.0 ? WrvReflectionHalfAngle(guide.x) : 0.0;
    const float footprint_texels = 2.0 * tan(half_angle) * hit_distance
        / max(length(probe_hit - wrv_probe_front_centre.xyz) * wrv_probe_trace.z, 1e-6);
    uint colour_w = 0u;
    uint colour_h = 0u;
    uint colour_faces = 0u;
    uint colour_levels = 1u;
    g_probe_colour.GetDimensions(0u, colour_w, colour_h, colour_faces, colour_levels);
    const float lod = clamp(log2(max(footprint_texels, 1.0)) * max(wrv_probe_params.w, 0.0), 0.0,
                            (float)max(colour_levels, 1u) - 1.0);
    float3 probe_colour = 0.0;
    if (WrvProbeColour(probe_hit, g_probe_front, g_probe_colour, g_sky_sampler, lod, probe_colour,
                       probe_colour_weight)) {
      radiance = lerp(radiance, probe_colour, saturate(probe_colour_weight));
    }
  }

  // M3.2: the screen-space hit replaces the share its weight covers; the rest keeps the cone (with its own fallback). The
  // resolve's coverage, and so t52.a, is whichever of the two actually supplied the reflection.
  radiance = lerp(radiance, ssr.rgb, ssr_weight);
  if (ssr_weight > 0.5) hit_distance = ssr_distance;

  // M3.23b: 0 when probe mode did not run the probe, else the colour-aware result / 6: 1 miss, 2 thick hit, 3 hit coloured
  // by the voxel fill, 4 by the world cache, 5 by the probe colour (which wins when it covers at least half the hit).
  float probe_code = 0.0;
  if (probe_result == 2u) {
    probe_code = 2.0 / 6.0;
  } else if (probe_result == 1u) {
    probe_code = 1.0 / 6.0;
  } else if (probe_result == 3u) {
    const uint colour_code = probe_colour_weight >= 0.5 ? 5u : (cache_weight >= 0.5 ? 4u : 3u);
    probe_code = (float)colour_code / 6.0;
  }

  g_refl_cone[tp] = float4(WrvClampFp16(radiance), saturate(max(occlusion, ssr_weight)));
  g_refl_cone_distance[tp] = min(hit_distance, 65000.0);
  g_refl_source[tp] = float4(ssr_weight, cone_hit, cache_weight, probe_code);
  g_refl_cache_debug[tp] = float4(cache_radiance, cache_weight);
}
