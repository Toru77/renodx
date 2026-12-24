// wrv_refl_trace.cs_5_0.hlsl - WRV M3.24 probe reflection trace.
//
// One thread per trace texel (Trace Resolution Full/Half/Quarter of the internal depth size). Reads the reflection guide
// at the texel's representative full-resolution pixel, reconstructs the surface, and hands the probe reflection to the
// shared WrvTraceReflection in wrv_reflection_trace.hlsli, so surfaces and water march one probe trace and take one miss
// fallback. The trace never runs where the screen-space hand-off covers the texel.
//
// M3.2 hand-off: the screen-space trace ran first and wrote a hit confidence per trace texel. This pass resolves that
// confidence and radiance over the 5x5 trace neighbourhood, then turns the result into the hand-off weight (resolved
// coverage x roughness fade x grazing fade x edge fade x Confidence Strength) and takes the screen-space radiance where it
// is confident, tracing the reflection only where the weight is below 0.99. The hit distance and the weight are kept for
// the M3.3 denoiser and the debug views.
//
// Inputs: t0 guide, t1 depth, t2 mrt0, t3 resolved sky (optional), t4 environment cube (optional), t5 front probe colour,
// t6 screen-space result and confidence, t7 screen-space hit distance, t8 the world-space hash cache entries (optional),
// t9 the front reflection probe (optional), b0 cb_scene, b9 WrvProbe, b10 WrvReflection, b11 WrvClipmap, b12 WrvPass.
// s1 linear clamp.
// Outputs: u0 rgb radiance + coverage, u1 hit distance, u2 (screen-space weight, probe hit, cache weight, probe result
// code / 6) for the debug views, u3 (world-cache lookup radiance, lookup weight) for the Reflection Cache debug view.
//
// M3.23: the probe marches the front probe for an exact surface position, on or off screen, and takes the world cache's
// colour there; with no valid front probe the trace takes the miss fallback instead.
// M3.23b: at that hit the probe's colour cube holds the exact lit screen colour of the surface, which replaces the world
// cache's estimate where the screen has seen it, read at the mip chain level the surface's roughness footprint spans.
// M3.24c: where the hit's own texels have no colour, its fill is that same mip chain read upward instead of the voxel
// radiance, so its brightness comes from the screen; only a region no level has seen falls back to the sky or env cube.

#define WRV_GI_SH_NO_CBUFFER
#include "../../include/mrt_normal.hlsli"
#include "wrv_common.hlsli"
#include "wrv_gi_sh_common.hlsli"
#include "wrv_reflection_common.hlsli"
#include "wrv_reflection_trace.hlsli"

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
RWTexture2D<float4> g_refl_trace : register(u0);
RWTexture2D<float> g_refl_trace_distance : register(u1);
RWTexture2D<float4> g_refl_source : register(u2);
RWTexture2D<float4> g_refl_cache_debug : register(u3);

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
    g_refl_trace[tp] = float4(0.0, 0.0, 0.0, 0.0);
    g_refl_trace_distance[tp] = 0.0;
    g_refl_source[tp] = float4(0.0, 0.0, 0.0, 0.0);
    g_refl_cache_debug[tp] = float4(0.0, 0.0, 0.0, 0.0);
    return;
  }

  const float depth = g_depth.Load(int3(pf, 0)).x;
  const bool is_sky = (refl_flags.y != 0u) ? (depth <= 0.0f) : (depth >= 1.0f);
  if (is_sky) {
    g_refl_trace[tp] = float4(0.0, 0.0, 0.0, 0.0);
    g_refl_trace_distance[tp] = 0.0;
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
  // The trace's own hit before the miss fallback: the debug view's hit-versus-fallback split.
  float hit = 0.0;
  float3 cache_radiance = 0.0;
  float cache_weight = 0.0;
  float probe_code = 0.0;
  bool probe_thick = false;
  if (ssr_weight < 0.99) {
    // M3.24b: the probe is the only hit path, shared with water; it also runs the world-cache lookup and the probe colour
    // lerp, so this pass reads those two results instead of repeating them.
    const WrvReflectionResult reflection =
        WrvTraceReflection(position, normal, reflection_dir, guide.x, camera, g_probe_front, g_probe_colour, g_sky,
                           g_env_cube, g_sky_sampler, g_refl_world_cache);
    radiance = reflection.radiance;
    occlusion = reflection.occlusion;
    hit_distance = reflection.hit_distance;
    hit = reflection.hit;
    cache_radiance = reflection.cache_radiance;
    cache_weight = reflection.cache_weight;
    probe_thick = (reflection.probe_result == 2u);
    // M3.23b/M3.24c/M3.24e: 0 when the trace did not run the probe, else the shared colour-aware result / 6. It is the
    // same mapping the Water Source view paints, so the two views cannot disagree.
    probe_code = (float)WrvReflectionSourceCode(reflection.probe_result, reflection.fill_source,
                                                reflection.cache_weight, reflection.probe_colour_weight)
        / 6.0;
  }

  // M3.2: the screen-space hit replaces the share its weight covers; the rest keeps the probe trace (with its own
  // fallback). The resolve's coverage, and so t52.a, is whichever of the two actually supplied the reflection.
  ssr_weight = smoothstep(0.05, 0.95, ssr_weight);
  if (probe_thick && ssr_weight > 0.01) {
    // Do not lerp valid SSR pixels with the probe's thick-hit fallback along the occlusion rim; promote SSR cleanly so
    // darkened fallback cannot leak into wrv_refl_fill_seed.
    radiance = ssr.rgb;
    ssr_weight = 1.0;
    hit_distance = ssr_distance;
  } else {
    radiance = lerp(radiance, ssr.rgb, ssr_weight);
    if (ssr_weight > 0.5) hit_distance = ssr_distance;
  }

  g_refl_trace[tp] = float4(WrvClampFp16(radiance), saturate(max(occlusion, ssr_weight)));
  g_refl_trace_distance[tp] = min(hit_distance, 65000.0);
  g_refl_source[tp] = float4(ssr_weight, hit, cache_weight, probe_code);
  g_refl_cache_debug[tp] = float4(cache_radiance, cache_weight);
}
