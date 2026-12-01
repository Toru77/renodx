#define PT_COMMON_PASS 0
#define SHARC_UPDATE 0
// This software contains source code provided by NVIDIA Corporation.
#include "world_pt_common.hlsli"
#include "world_pt_bridge.hlsli"
#include "../rtxdi/rtxdi_di_layout.h"
#include "../rtxdi/rtxdi_debug_layout.h"
#include <Rtxdi/Utils/RandomSamplerPerPassSeeds.hlsli>

#include <Rtxdi/PT/Decorrelation.hlsli>

float3 PtInvalidPixelGuard(float3 value) {
  if (any(isnan(value)) || any(isinf(value))) return 0.0;
  return max(value, 0.0);
}

#if !defined(PT_WATER_SURFACE)
// A19: final-pass PT views write every pixel while active, so skipped pixels show no stale data.
void PtWriteFinalDebug(uint2 pixel, float4 value, uint status, uint4 word) {
  const uint view = g_restir.debug_view;
  if (view != PT_DEBUG_VIEW_RAW && view != PT_DEBUG_VIEW_RESTIR && view != PT_DEBUG_VIEW_FINAL_DIFFUSE
      && view != PT_DEBUG_VIEW_FINAL_SPECULAR && view != PT_DEBUG_VIEW_REFLECTION_WORLD) return;
  g_pt_debug_value[pixel] = value;
  g_pt_debug_status[pixel] = status;
  g_pt_sun_detail[pixel] = word;
}
#endif
// A53 PT Reflection World palette (PT_REFL_WORLD_SOURCE_* in debug_source bits 5..9).
float3 PtReflWorldSourceColor(uint debug_source) {
  const float3 palette[13] = {float3(1.0, 1.0, 1.0),     // G-buffer: white
                              float3(0.1, 0.9, 0.1),     // atlas calibrated: green
                              float3(0.6, 0.9, 0.1),     // raw atlas: yellow-green
                              float3(1.0, 0.55, 0.0),    // unsliced alpha: orange
                              float3(0.85, 0.25, 0.05),  // unsliced no UV: dark orange-red
                              float3(0.0, 0.6, 0.55),    // layered cache: teal
                              float3(0.65, 0.0, 0.15),   // layered steep reject: crimson
                              float3(0.0, 1.0, 1.0),     // fine cache: cyan
                              float3(0.1, 0.3, 1.0),     // coarse cache: blue
                              float3(0.3, 0.0, 0.6),     // far cache: indigo
                              float3(0.6, 0.3, 1.0),     // learned: violet
                              float3(1.0, 0.0, 1.0),     // emissive: magenta
                              float3(1.0, 0.0, 0.0)};    // neutral fallback: red
  return palette[min((debug_source >> 5) & 31u, PT_REFL_WORLD_SOURCE_FALLBACK)];
}

// A53: the first design A reflection sample of this thread for the PT Reflection World view: 0 not traced, 1 sky, 2 hit.
static uint g_refl_debug_state = 0u;
static uint g_refl_debug_source = 0u;
static float3 g_refl_debug_albedo = 0.0;
// A74 F4.0: PT Forward Reflection channels "Reflection hit source" / "Reflection hit albedo" show the first reflection
// sample of this pixel: its PT Reflection World source colour (a character hit in alternating 4-px black bands) or its raw
// albedo; sky blue on a miss, grey when nothing was traced. Every other channel keeps `traced`.
bool PtForwardDebugPalette() {
  return g_restir.debug_channel == PT_REFL_WORLD_CHANNEL_HIT_SOURCE || g_restir.debug_channel == PT_REFL_WORLD_CHANNEL_HIT_ALBEDO;
}
float3 PtForwardDebugColor(uint2 pixel, float3 traced) {
  if (!PtForwardDebugPalette()) return traced;
  if (g_refl_debug_state == 1u) return float3(0.1, 0.25, 1.0);
  if (g_refl_debug_state != 2u) return float3(0.08, 0.08, 0.08);
  if (g_restir.debug_channel == PT_REFL_WORLD_CHANNEL_HIT_ALBEDO) return g_refl_debug_albedo;
  if ((g_refl_debug_source & 16u) != 0u && (((pixel.x + pixel.y) >> 2) & 1u) != 0u) return 0.0;
  return PtReflWorldSourceColor(g_refl_debug_source);
}

// d = 2 NEE samples carry their light data in the INF radiance marker; the reflected direction is resolved from it.
SplitBrdf PtCalculateDirectLighting(RAB_Surface surface, RTXDI_PTReservoir reservoir, out float3 light_radiance,
                                    out bool sun_sample, out float3 light_direction, out uint direct_light_index) {
  const float3 n = RAB_GetSurfaceNormal(surface);
  const float3 v = RAB_GetSurfaceViewDir(surface);
  float3 l = normalize(reservoir.translatedWorldPosition - RAB_GetSurfaceWorldPos(surface));
  light_radiance = 0.0;
  sun_sample = false;
  direct_light_index = g_lamp_count;
  bool is_delta = false;
  if (RTXDI_ConnectsToNeeLight(reservoir) && reservoir.rcVertexLength == 2u) {
    const RTXDI_SampledLightData data = RTXDI_GetSampledLightData(reservoir);
    const uint light_index = data.lightData & RTXDI_DIReservoir_LightIndexMask;
    const RAB_LightInfo info = RAB_LoadLightInfo(light_index, false);
    if (info.index != RTXDI_LIGHT_TABLE_INVALID_INDEX) {
      const RAB_LightSample sample = RAB_SamplePolymorphicLight(info, surface, asfloat(data.uvData));
      l = normalize(sample.position - surface.worldPos);
      light_radiance = sample.radiance;
      sun_sample = sample.sun;
      direct_light_index = light_index;
    }
  } else if (reservoir.rcVertexLength > 2u) {
    RTXDI_RandomSamplerState replay_rng = RTXDI_GetRngForShading(reservoir);
    RTXDI_BrdfRaySampleProperties props = RTXDI_DefaultBrdfRaySampleProperties();
    RAB_SurfaceImportanceSampleBsdf(surface, replay_rng, l, props);
    is_delta = props.IsDelta();
  } else {
    is_delta = surface.material.roughness < kMinRoughness && dot(l, reflect(-v, n)) > 0.99999;
  }
  light_direction = l;
  return EvaluateBrdfPT(surface, n, v, l, is_delta);
}

// A50 W1: true when a reflection ray hits the visible SSR-time water surface itself: the hit projects onto a water
// pixel whose depth reconstructs within 5 cm + 2% of camera distance of the hit (the PtHitMaterial reprojection rule).
bool PtWaterSelfHit(float3 position) {
  const float4 clip = mul(g_pt_view_proj, float4(position, 1.0));
  if (clip.w <= 1e-6) return false;
  const float2 uv = float2(clip.x / clip.w * 0.5 + 0.5, 0.5 - clip.y / clip.w * 0.5);
  if (any(uv < 0.0) || any(uv >= 1.0)) return false;
  const uint2 pixel = min(uint2(uv * float2(g_size)), g_size - 1u);
  if ((g_pt_normal.Load(int3(pixel, 0)).w & 2u) == 0u) return false;
  const float depth = g_pt_depth.Load(int3(pixel, 0));
  const float2 center = (float2(pixel) + 0.5) / float2(g_size);
  const float4 world_h = mul(g_pt_inv_view_proj, float4(center.x * 2.0 - 1.0, 1.0 - center.y * 2.0, depth, 1.0));
  return depth > 0.0 && depth <= 1.0 && abs(world_h.w) > 1e-8
         && length(world_h.xyz / world_h.w - position) <= 0.05 + 0.02 * length(position - g_sharc_camera);
}

// A64 M1: design A shading of one reflection hit (sun, toon ramp, shadow ray, GI/SHARC, emission, P1 fog), shared by
// PtTraceDesignAReflection and the PT Reflection World Lit channel. prev_alpha is the incoming lobe's GGX alpha.
float3 PtShadeDesignAHit(RAB_Surface hit_surface, float hit_t, float3 dir, float prev_alpha, uint2 pixel, uint sample,
                         inout RTXDI_RandomSamplerState refl_rng, inout WorldTraceCounters refl_counters) {
  const WorldCameraView bounce_view = {true, 1.0, 0u, 0u};
  float3 lit = 0.0;
  // A52: with lamps in the light table the hit keeps its direct lamp term; a SHARC terminal would replace it with the
  // cell's coarse average and hide local lights.
  bool sharc_terminal = false;
  if (g_lamp_count == 0u) {
    sharc_terminal = PtSharcTerminal(hit_surface.worldPos, hit_surface.normal, dir, hit_t, prev_alpha, true,
                                     hit_surface.material.diffuseAlbedo, lit);
  }
  if (!sharc_terminal) {
    float3 lamp_lit = 0.0;
    if ((g_refl_flags & 128u) != 0u) {
      uint refl_lamp_index;
      lamp_lit = hit_surface.material.diffuseAlbedo * PtReflectionLamps(hit_surface, refl_rng, refl_lamp_index);
    } else {
      RTXDI_SampledLightData nee_data;
      float nee_pdf, scatter_pdf;
      RAB_LightSample nee_sample;
      RAB_Surface nee_surface = hit_surface;
      nee_surface.flags |= 64u;
      PtSampleNee(nee_surface, refl_rng, lamp_lit, nee_data, nee_pdf, scatter_pdf, nee_sample, false, true);
    }
    // A48a: deterministic sun with its own shadow ray and game fill + (1 - fill) * x composition.
    // A52: a leaf card without a cached shading normal takes an upward-biased normal and a half-wrapped soft term
    // instead of the toon ramp, so a canopy keeps its volume instead of snapping to full sun or full shadow.
    const float3 sun_normal = hit_surface.softFoliage ? normalize(hit_surface.normal + float3(0.0, 0.5, 0.0))
                                                      : hit_surface.normal;
    const float sun_wrap = hit_surface.softFoliage ? 0.5 : 0.0;
    const float sun_cos = (dot(sun_normal, g_pt_sun_dir) + sun_wrap) / (1.0 + sun_wrap);
    float sun_x = 0.0;
    if (sun_cos > 0.0) {
      const RAB_LightInfo sun_info = RAB_LoadLightInfo(g_lamp_count, false);
      if (sun_info.index != RTXDI_LIGHT_TABLE_INVALID_INDEX) {
        const float2 sun_uv = g_restir.isfast_light_jitter != 0u
            ? asfloat(g_pt_noise.Load(int3(pixel.x % 128u, pixel.y % 128u + 128u * ((g_frame + sample) % 32u), 0)).xy)
            : float2(RTXDI_GetNextRandom(refl_rng), RTXDI_GetNextRandom(refl_rng));
        const RAB_LightSample sun_sample = RAB_SamplePolymorphicLight(sun_info, hit_surface, sun_uv);
        RAB_Surface sun_surface = hit_surface;
        sun_surface.flags |= 4u;
        PtCount(58u);
        const float sun_v = PtLightVisibility(sun_surface, sun_sample.position);
        if (sun_v > 0.0) PtCount(59u);
        float sun_ramp = hit_surface.softFoliage ? saturate(sun_cos) : saturate(sun_cos * 4.0);
        if (g_restir.sun_bands != 0u) {
          sun_ramp = floor(sun_ramp * float(g_restir.sun_bands) + 0.5) / float(g_restir.sun_bands);
        }
        sun_x = lerp(saturate(sun_cos), sun_ramp, g_restir.sun_toon) * sun_v * g_restir.sun_intensity;
      }
    }
    const float3 fill = ((g_refl_flags & 256u) == 0u ? saturate(g_pt_scene_shadow + hit_surface.shadowColor)
                                                      : min(g_pt_scene_shadow, 1.0)) * g_restir.sun_fill_scale;
    lit = hit_surface.material.diffuseAlbedo * g_pt_sun_color * (fill + (1.0 - fill) * sun_x) + lamp_lit;
    if ((g_refl_flags & 64u) != 0u) {
      // A48b B1: one full-length cosine bounce (SHARC if valid, else NEE2 + probe), floored by the authored probe.
      const float2 u2 = float2(RTXDI_GetNextRandom(refl_rng), RTXDI_GetNextRandom(refl_rng));
      float bounce_pdf;
      const float3 dir2 = TangentToWorld(hit_surface, SampleCosHemisphere(u2, bounce_pdf));
      PtCount(60u);
      g_rt12_dynamic_mask = g_dynamic_on != 0u ? RT12_MASK_DYNAMIC : 0u;
      const WorldTraceHit hit2 = TraceWorldRayDxr(hit_surface.worldPos + hit_surface.normal * g_env_bias, dir2,
                                                  1e-3, g_ray_max, false, bounce_view, refl_counters);
      float3 l2 = 0.0;
      if (hit2.prim == 0xFFFFFFFFu) {
        l2 = PtSky(dir2);
      } else {
        const RAB_Surface s2 = PtHitSurface(hit2, dir2);
        float3 cached = 0.0;
        if (g_sharc_enabled != 0u
            && SharcGetCachedRadiance(PtSharcParameters(),
                                      PtSharcHit(s2.worldPos, s2.normal, dir2, s2.material.diffuseAlbedo),
                                      cached, false)
            && all(isfinite(cached))) {
          PtCount(61u);
          l2 = max(cached, 0.0);
        } else {
          PtCount(62u);
          if ((g_refl_flags & 128u) != 0u) {
            float3 sun2 = 0.0;
            const float sun2_cos = dot(s2.normal, g_pt_sun_dir);
            if (sun2_cos > 0.0 && any(g_pt_sun_color > 0.0)) {
              const RAB_LightInfo sun2_info = RAB_LoadLightInfo(g_lamp_count, false);
              if (sun2_info.index != RTXDI_LIGHT_TABLE_INVALID_INDEX) {
                const float2 sun2_uv = float2(RTXDI_GetNextRandom(refl_rng), RTXDI_GetNextRandom(refl_rng));
                const RAB_LightSample sun2_sample = RAB_SamplePolymorphicLight(sun2_info, s2, sun2_uv);
                RAB_Surface sun2_surface = s2;
                sun2_surface.flags |= 4u;
                const float sun2_v = PtLightVisibility(sun2_surface, sun2_sample.position);
                sun2 = max(g_pt_sun_color, 0.0) * (sun2_cos * sun2_v * g_restir.sun_intensity)
                     * g_restir.sun_gi_intensity;
              }
            }
            uint bounce_lamp_index;
            l2 = s2.material.diffuseAlbedo
                 * (PtReflectionLamps(s2, refl_rng, bounce_lamp_index) * g_restir.local_gi_intensity + sun2
                    + PtSky(s2.normal));
          } else {
            RTXDI_SampledLightData nee2_data;
            float nee2_pdf, scatter2_pdf;
            RAB_LightSample nee2_sample;
            float3 nee2 = 0.0;
            PtSampleNee(s2, refl_rng, nee2, nee2_data, nee2_pdf, scatter2_pdf, nee2_sample, true, true);
            l2 = nee2 + s2.material.diffuseAlbedo * PtSky(s2.normal);
          }
        }
      }
      // A51: crevice AO from the GI ray itself: an occluder closer than the AO radius darkens the probe floor only;
      // l2 already carries the bounce's occlusion.
      const float floor_ao = hit2.prim == 0xFFFFFFFFu ? 1.0 : saturate(hit2.t / max(g_restir.refl_ao_radius, 0.05));
      const float3 probe_floor =
          hit_surface.material.diffuseAlbedo * PtSky(hit_surface.normal) * g_restir.refl_gi_floor * floor_ao;
      lit += max(hit_surface.material.diffuseAlbedo * l2, probe_floor);
    } else if ((g_refl_flags & 16u) != 0u) {
      const float2 u2 = float2(RTXDI_GetNextRandom(refl_rng), RTXDI_GetNextRandom(refl_rng));
      float bounce_pdf;
      const float3 dir2 = TangentToWorld(hit_surface, SampleCosHemisphere(u2, bounce_pdf));
      const float radius = g_restir.refl_ao_radius;
      PtCount(55u);
      const WorldTraceHit hit2 = TraceWorldRayDxr(hit_surface.worldPos + hit_surface.normal * g_env_bias, dir2,
                                                  1e-3, radius, false, bounce_view, refl_counters);
      float ao = 1.0;
      if (hit2.prim == 0xFFFFFFFFu) {
        PtCount(57u);
      } else {
        PtCount(56u);
        ao = saturate(hit2.t / radius);
      }
      lit += hit_surface.material.diffuseAlbedo * PtSky(hit_surface.normal) * ao;
    } else {
      lit += hit_surface.material.diffuseAlbedo * PtSky(hit_surface.normal);
    }
  }
  if (hit_surface.emissiveUnlit > 0.0 || hit_surface.glowScale > 0.0) {
    // A52: the game's emission (lighting_0xCA3D8596 :1475-1477 lerps the light toward unlit albedo by emissive,
    // :1857-1871 adds albedo * glow). A SHARC terminal value already holds its cell's emission
    // (world_pt_sharc_update), so it takes the hit's emission only as a floor.
    PtCount(73u);
    const float3 albedo = hit_surface.material.diffuseAlbedo;
    lit = sharc_terminal ? max(lit, albedo * (hit_surface.emissiveUnlit + hit_surface.glowScale))
                         : lerp(lit, albedo, hit_surface.emissiveUnlit) + albedo * hit_surface.glowScale;
  }
  if ((g_refl_flags & 256u) == 0u) {
    // A61 P1: the game's distance and height fog over the reflected leg (hit_t), before the sample clamp.
    const float dist_t = saturate((hit_t - g_pt_fog_near) * g_pt_fog_fade_inv);
    const float dist_fog = dist_t >= 1.0 ? 1.0 : 1.0 - pow(max(1.0 - dist_t, 1e-6), g_pt_fog_exp);
    const float height_fog = saturate((hit_surface.worldPos.y - g_pt_fog_height) * g_pt_fog_height_inv);
    const float fog_factor = saturate(g_pt_fog_intensity * dist_fog * height_fog * hit_surface.fogIntensity);
    lit = lerp(lit, max(g_pt_fog_color, 0.0), fog_factor);
  }
  return lit;
}

// A18 design A reflection (base 22b0badd world_pt_evaluate.hlsli:47-104): g_samples GGX rays shaded with the game sun,
// lamps and the A48b GI bounce. Shared by reflective primaries and the SSR-time water surface (A50 W1). Returns the sum
// of the per-sample clamped radiance; distance_sum is the summed hit distance.
float3 PtTraceDesignAReflection(RAB_Surface surface, uint2 pixel, float sparse_scale, bool water_self_hit,
                                bool exact_mirror, out float distance_sum) {
  const float alpha = max(square(surface.material.roughness), 1e-4);
  const float3 ve = normalize(WorldToTangent(surface, surface.viewDir));
  RTXDI_RandomSamplerState refl_rng = RTXDI_InitRandomSampler(pixel, g_frame, 11u);
  WorldTraceCounters refl_counters;
  const WorldCameraView bounce_view = {true, 1.0, 0u, 0u};
  float3 sum = 0.0;
  distance_sum = 0.0;
  for (uint sample = 0u; sample < g_samples; ++sample) {
    const float2 u = float2(RTXDI_GetNextRandom(refl_rng), RTXDI_GetNextRandom(refl_rng));
    // A50 W1: below the minimum roughness the water reflection is the exact mirror direction; reflective primaries keep
    // the original VNDF sampling so their non-water output is unchanged.
    float3 dir = exact_mirror && surface.material.roughness < kMinRoughness
        ? reflect(-surface.viewDir, surface.normal)
        : reflect(-surface.viewDir, TangentToWorld(surface, normalize(ImportanceSampleGGX_VNDF(u, sqrt(alpha), ve, 1.0))));
    if (dot(dir, surface.normal) <= 0.0) dir = reflect(-surface.viewDir, surface.normal);
    g_rt12_dynamic_mask = g_dynamic_on != 0u ? RT12_MASK_DYNAMIC : 0u;
    const WorldTraceHit hit = TraceWorldRayDxr(surface.worldPos + surface.normal * g_env_bias, dir, 1e-3, g_ray_max,
                                               false, bounce_view, refl_counters);
    // The SSR-time water surface is not in the BVH; a ray that lands on it again takes the sky like a miss.
    if (hit.prim == 0xFFFFFFFFu || (water_self_hit && PtWaterSelfHit(hit.position))) {
      if (sample == 0u) g_refl_debug_state = 1u;
      sum += PtSky(dir) * sparse_scale;
      distance_sum += g_ray_max;
      continue;
    }
    const RAB_Surface hit_surface = PtHitSurface(hit, dir);
    if (sample == 0u) {
      g_refl_debug_state = 2u;
      g_refl_debug_source = hit_surface.material_source;
      g_refl_debug_albedo = hit_surface.material.diffuseAlbedo;
    }
    if (hit.mesh != DYNAMIC_MESH_MARKER) {
      // A53: the normal the hit shades with (PtHitSurface): its pixel's G-buffer normal (76), a cached one (77) or the face (78);
      // A61 P3: its interpolated static vertex normal (90).
      if (g_pt_hit_vertex_normal) {
        PtCount(90u);
      } else if (all(hit_surface.normal == hit_surface.geoNormal)) {
        PtCount(78u);
      } else {
        PtCount((hit_surface.material_source & 7u) == 0u ? 76u : 77u);
      }
    }
    float3 lit = PtShadeDesignAHit(hit_surface, hit.t, dir, alpha, pixel, sample, refl_rng, refl_counters);
    lit *= sparse_scale;
    sum += g_refl_sample_clamp > 0.0 ? min(lit, g_refl_sample_clamp) : lit;
    distance_sum += hit.t;
  }
  return sum;
}

[numthreads(8, 8, 1)]
void main(uint3 id : SV_DispatchThreadID) {
  if (any(id.xy >= g_size)) return;
#if defined(PT_WATER_SURFACE)
  // A74 F3: g_pt_forward_lod (t61) is bound only while bit 2 is set, so it is never loaded from an unbound descriptor.
  const uint glass_lod = (g_forward_flags & 2u) != 0u ? g_pt_forward_lod.Load(int3(id.xy, 0)) : 0u;
  const uint normal_flags = g_pt_normal.Load(int3(id.xy, 0)).w;
  const bool water_pixel = (g_forward_flags & 1u) != 0u && (normal_flags & 2u) != 0u;
  if (glass_lod != 0u) PtCount(91u);
  // A74 F3/F4.0: 97 = export present but the SSR-layer mrt0 lacks the glass flag; 99 = of those, the export is in front of
  // or at the SSR depth (visible glass whose flag a later mrt0 write replaced); the rest lie behind an opaque surface.
  if (glass_lod != 0u && (normal_flags & 64u) == 0u) {
    PtCount(97u);
    if (PtForwardInFront(glass_lod, g_pt_depth.Load(int3(id.xy, 0)))) PtCount(99u);
  }
  // A74 F3: 96 = glass whose SSR-layer depth differs from its export: before F3 those rays started on the surface behind
  // the pane or were skipped as sky, which is the wrong-origin root cause.
  if (!water_pixel && glass_lod != 0u && (normal_flags & 64u) != 0u
      && !PtForwardOwned(glass_lod, g_pt_depth.Load(int3(id.xy, 0)))) PtCount(96u);
  // A74 F4.0: 101 = flagged glass with a depth-derived normal; 100 = of those, the SSR-layer mrt0 normal is more than ~26
  // degrees off it.
  if (!water_pixel && glass_lod != 0u && (normal_flags & 64u) != 0u) {
    float3 depth_normal;
    if (PtForwardDepthNormal(id.xy, glass_lod, depth_normal)) {
      PtCount(101u);
      if (dot(DecodeFalcomMrtNormalAsGame(g_pt_normal.Load(int3(id.xy, 0)).xy), depth_normal) < 0.9) PtCount(100u);
    }
  }
  const RAB_Surface surface = RAB_GetGBufferSurface(id.xy, false);
  if (!RAB_IsSurfaceValid(surface)) {
    g_pt_specular[id.xy] = float4(0, 0, 0, 0);
    return;
  }
  // A50 W1: the water surface traces the design A reflection directly, with no reservoir. Water is a pure mirror (F0 1),
  // so the output is the incoming radiance without demodulation (A18), clamped and capped as for reflective primaries.
  if (water_pixel) {
    PtCount(5u);
    for (uint trace = 0u; trace < g_samples; ++trace) PtCount(6u);
  } else {
    PtCount(92u);  // A74 M2.3/F4.2: glass pixel traced (export in front of or at the SSR depth)
  }
  float distance = 0.0;
  float3 rgb = PtInvalidPixelGuard(PtTraceDesignAReflection(surface, id.xy, 1.0, true, true, distance)
                                   / float(max(g_samples, 1u))) * g_refl_intensity;
  if ((g_refl_flags & 1u) != 0u) rgb = min(rgb, 1.0);
  if (!water_pixel && g_restir.debug_view == PT_DEBUG_VIEW_FORWARD_REFLECTION) rgb = PtForwardDebugColor(id.xy, float3(1.0, 0.0, 1.0));  // A74 M3.2 coverage / F4.0 hit channels
  g_pt_specular[id.xy] = float4(PtInvalidPixelGuard(rgb), max(distance / float(max(g_samples, 1u)), 1e-3));
#elif defined(PT_FORWARD_CHARACTER)
  // A74 M3.1: FRR_char: exported character pixels trace the design A reflection with the exported roughness; the output is
  // incoming radiance (the replayed game shader applies its own metal/Fresnel response), a > 0 valid.
  const bool forward_debug = g_restir.debug_view == PT_DEBUG_VIEW_FORWARD_REFLECTION;
  const uint forward_lod = g_pt_forward_lod.Load(int3(id.xy, 0));
  if (forward_lod == 0u) {
    g_pt_forward_reflection[id.xy] = float4(0, 0, 0, 0);
    if (forward_debug) {
      g_pt_debug_value[id.xy] = float4(0, 0, 0, 0);
      g_pt_debug_status[id.xy] = 4u;
      g_pt_sun_detail[id.xy] = 0u;
    }
    return;
  }
  PtCount(93u);
  RAB_Surface surface = RAB_GetGBufferSurface(id.xy, false);
  if (!RAB_IsSurfaceValid(surface) || (surface.flags & 2u) == 0u) {
    g_pt_forward_reflection[id.xy] = float4(0, 0, 0, 0);
    if (forward_debug) {
      g_pt_debug_value[id.xy] = float4(0, 0, 0, 0);
      g_pt_debug_status[id.xy] = 2u;
      g_pt_sun_detail[id.xy] = 0u;
    }
    return;
  }
  // A74 F2: the export must belong to this final surface; otherwise a stale export of an earlier draw would trace here.
  if (!PtForwardOwned(forward_lod, g_pt_depth.Load(int3(id.xy, 0)))) {
    PtCount(98u);
    g_pt_forward_reflection[id.xy] = float4(0, 0, 0, 0);
    if (forward_debug) {
      g_pt_debug_value[id.xy] = float4(0, 0, 0, 0);
      g_pt_debug_status[id.xy] = 2u;
      g_pt_sun_detail[id.xy] = 0u;
    }
    return;
  }
  PtCount(94u);
  surface.material.roughness = saturate(square(PtForwardLodLinearRoughness(forward_lod)));
  surface.worldPos += surface.normal * g_char_bias;  // the trace adds g_env_bias on top: characters keep their own clearance
  float distance = 0.0;
  float3 rgb = PtInvalidPixelGuard(PtTraceDesignAReflection(surface, id.xy, 1.0, false, false, distance)
                                   / float(max(g_samples, 1u))) * g_refl_intensity;
  if ((g_refl_flags & 1u) != 0u) rgb = min(rgb, 1.0);
  g_pt_forward_reflection[id.xy] = float4(PtInvalidPixelGuard(rgb), max(distance / float(max(g_samples, 1u)), 1e-3));
  if (forward_debug) {
    g_pt_debug_value[id.xy] = float4(PtForwardDebugColor(id.xy, rgb), PtForwardDebugPalette() ? 0.0 : 1.0);
    g_pt_debug_status[id.xy] = 0u;
    g_pt_sun_detail[id.xy] = 0u;
  }
#else
  if (g_sparse_enabled != 0u && g_sparse_levels < 256u && !PtSparseSelected(id.xy)) {
    g_pt_diffuse[id.xy] = float4(0, 0, 0, 2.0);
    const bool character = (RAB_GetGBufferSurface(id.xy, false).flags & 2u) != 0u;
    g_pt_specular[id.xy] = (g_refl_flags & 32u) != 0u && g_refl_enabled != 0u && !character
        ? float4(0, 0, 0, 1e-3) : float4(0, 0, 0, 0);
    g_pt_sun_visibility[id.xy] = float4(1.0, 1.0, 1.0, -1.0);  // unknown: keep the game's CSM result
    PtWriteFinalDebug(id.xy, 0.0, 0u, 0u);
    return;
  }
  const RAB_Surface surface = RAB_GetGBufferSurface(id.xy, false);
  if (!RAB_IsSurfaceValid(surface)) {
    g_pt_diffuse[id.xy] = float4(0, 0, 0, 2.0);
    g_pt_specular[id.xy] = float4(0, 0, 0, 0);
    g_pt_sun_visibility[id.xy] = float4(1.0, 1.0, 1.0, -1.0);  // unknown: keep the game's CSM result
    // M4: PT Reflection World shows a sky pixel as sky (status 1), not as a black surface.
    PtWriteFinalDebug(id.xy, 0.0, g_restir.debug_view == PT_DEBUG_VIEW_REFLECTION_WORLD ? 1u : 0u, 0u);
    return;
  }
  const uint2 reservoir_position = id.xy;
  RTXDI_PTReservoir reservoir = RTXDI_LoadPTReservoir(g_restir.restir.reservoirBuffer, reservoir_position,
                                                       g_restir.restir.bufferIndices.finalShadingInputBufferIndex);
  RTXDI_PTApplyDecorrelation(id.xy, reservoir_position, reservoir, g_restir.restir.decorrelation,
                             g_restir.restir.bufferIndices, g_restir.restir.reservoirBuffer, g_frame);

  float3 light_radiance = 0.0;
  bool sun_sample = false;
  float3 light_direction = 0.0;
  uint direct_light_index = g_lamp_count;
  SplitBrdf brdf =
      PtCalculateDirectLighting(surface, reservoir, light_radiance, sun_sample, light_direction, direct_light_index);
  const bool is_direct = isinf(reservoir.radiance.x) && reservoir.rcVertexLength == 2u;
  // A18.2: reflective pixels continue diffuse-only in the reservoir (flag 16u), so an indirect sample is a diffuse estimate;
  // its specular share is carried by the dedicated reflection rays.
  if ((surface.flags & 16u) != 0u && !is_direct) brdf.specular = 0.0;
  float3 ucw = reservoir.weightSum * reservoir.targetFunction;
  if (g_restir.resampling_none != 0u) ucw = g_pt_initial_color[id.xy].rgb;
  const float3 total = brdf.demodulatedDiffuse * surface.material.diffuseAlbedo + brdf.specular;
  float3 diffuse = brdf.demodulatedDiffuse * ucw / max(total, 1e-8);
  float3 specular = brdf.specular * ucw / max(total, 1e-8);
  const float3 raw_diffuse = diffuse;  // demodulated, before intensity: Raw Diffuse debug source

  const bool character = (surface.flags & 2u) != 0u;
  const bool direct = RTXDI_ConnectsToNeeLight(reservoir) && reservoir.rcVertexLength == 2u;
  uint debug_status_word = RTXDI_N1_STATUS_INVALID;
  uint4 sun_detail_word = uint4(0u, 0u, 0u, 0u);
  uint debug_sun_word = RTXDI_SUN_STATUS_UNKNOWN;
  if (direct) {
    debug_status_word = RTXDI_N1_STATUS_VISIBLE;
    if (sun_sample) {
      const float3 L = normalize(light_direction);
      const float3 C = g_pt_sun_dir;
      const float3 up = abs(C.z) < 0.999 ? float3(0.0, 0.0, 1.0) : float3(1.0, 0.0, 0.0);
      const float3 T = normalize(cross(up, C));
      const float3 B = cross(C, T);
      const float bias = character ? g_restir.sun_char_normal_bias : g_restir.sun_normal_bias;
      const float bias_sign = dot(surface.normal, L) >= 0.0 ? 1.0 : -1.0;
      float3 origin = surface.worldPos + surface.normal * (bias * bias_sign);
      if (character) {
        origin += Rt12SelfSofteningOffset(surface.normal * bias_sign, L - C * dot(L, C), g_restir.sun_char_self_softening);
      }
      float2 wind_u;
      if (g_restir.isfast_light_jitter != 0u) {
        wind_u = asfloat(g_pt_noise.Load(int3((id.xy.x + 64u) % 128u, (id.xy.y + 64u) % 128u + 128u * (g_frame % 32u), 0)).xy);
      } else {
        RTXDI_RandomSamplerState wind_rng = RTXDI_InitRandomSampler(id.xy, g_frame, 7u);
        wind_u = float2(RTXDI_GetNextRandom(wind_rng), RTXDI_GetNextRandom(wind_rng));
      }
      float coverage_end = 0.0;
      bool complete_segment = false;
      float transmittance = 1.0;
      float3 transmitted_tint = 1.0;
      Rt12ShadowResult shadow = (Rt12ShadowResult)0;
      shadow.status = RTXDI_SUN_STATUS_UNKNOWN;
      shadow.reason = RTXDI_SUN_REASON_NONE;
      if (g_restir.coverage_valid != 0u
          && !Rt12ShadowCoverageEnd(origin, L, g_restir.sun_max_distance, g_restir.coverage_min, g_restir.coverage_size,
                                    coverage_end)) {
        // Coverage miss: keep the reservoir contribution (T = 1) and report UNKNOWN (world_rtxdi_sun_visibility.cs_6_5.hlsl:188-201).
        shadow.reason = RTXDI_SUN_REASON_COVERAGE_MISS;
      } else {
        if (g_restir.coverage_valid == 0u) coverage_end = g_restir.sun_max_distance;
        else complete_segment = coverage_end >= g_restir.sun_max_distance;
        shadow = Rt12TraceSunShadow(origin, L, coverage_end, complete_segment, character, true,
            g_restir.sun_casters_only != 0u ? INSTANCE_SHADOW_CASTER : 0u, g_restir.sun_max_distance,
            kRt12SunFoliageTransmission, kRt12SunWindTransmission, kRt12SunWindSoftening,
            float3(1.0, 1.0, 1.0), wind_u, T, B,
            transmittance, transmitted_tint);
      }
      if (transmittance < 1.0) PtCount(32u);
      const float darkening = character ? g_restir.sun_char_darkening : g_restir.sun_darkening;
      diffuse *= lerp(1.0, transmittance, darkening);
      specular *= lerp(1.0, transmittance, darkening);
      debug_status_word = shadow.status == RTXDI_SUN_STATUS_VISIBLE ? RTXDI_N1_STATUS_VISIBLE : RTXDI_N1_STATUS_BLOCKED;
    }
  } else {
    debug_status_word = RTXDI_N1_STATUS_EMPTY;
  }
  if (character) debug_status_word |= RTXDI_N1_STATUS_CHARACTER_BIT;
  if (direct) debug_status_word |= RTXDI_N1_STATUS_KNOWN_BIT;

  // A14 F2: one sun ray for the game's own sun shading, which every pixel keeps (Direct off, or its toon share under
  // Direct, A24b). rgb carries the foliage tint, a carries RT visibility; a < 0 means unknown and keeps the game's CSM.
  float4 game_sun_visibility = float4(1.0, 1.0, 1.0, -1.0);
  if (g_restir.game_sun_shadows != 0u) {
    const RAB_LightInfo sun_info = RAB_LoadLightInfo(g_lamp_count, false);
    if (sun_info.index != RTXDI_LIGHT_TABLE_INVALID_INDEX) {
      float2 sun_uv;
      if (g_restir.isfast_light_jitter != 0u) {
        sun_uv = asfloat(g_pt_noise.Load(int3(id.xy.x % 128u, id.xy.y % 128u + 128u * (g_frame % 32u), 0)).xy);
      } else {
        RTXDI_RandomSamplerState sun_rng = RTXDI_InitRandomSampler(id.xy, g_frame, 9u);
        sun_uv = float2(RTXDI_GetNextRandom(sun_rng), RTXDI_GetNextRandom(sun_rng));
      }
      const RAB_LightSample game_sun = RAB_SamplePolymorphicLight(sun_info, surface, sun_uv);
      const float3 L = normalize(game_sun.position - surface.worldPos);
      const float3 C = g_pt_sun_dir;
      const float3 up = abs(C.z) < 0.999 ? float3(0.0, 0.0, 1.0) : float3(1.0, 0.0, 0.0);
      const float3 T = normalize(cross(up, C));
      const float3 B = cross(C, T);
      const float bias = character ? g_restir.sun_char_normal_bias : g_restir.sun_normal_bias;
      const float bias_sign = dot(surface.normal, L) >= 0.0 ? 1.0 : -1.0;
      float3 origin = surface.worldPos + surface.normal * (bias * bias_sign);
      if (character) {
        origin += Rt12SelfSofteningOffset(surface.normal * bias_sign, L - C * dot(L, C), g_restir.sun_char_self_softening);
      }
      float2 wind_u;
      if (g_restir.isfast_light_jitter != 0u) {
        wind_u = asfloat(g_pt_noise.Load(int3((id.xy.x + 64u) % 128u, (id.xy.y + 64u) % 128u + 128u * (g_frame % 32u), 0)).xy);
      } else {
        RTXDI_RandomSamplerState wind_rng = RTXDI_InitRandomSampler(id.xy, g_frame, 7u);
        wind_u = float2(RTXDI_GetNextRandom(wind_rng), RTXDI_GetNextRandom(wind_rng));
      }
      float coverage_end = 0.0;
      bool complete_segment = false;
      float transmittance = 1.0;
      float3 transmitted_tint = 1.0;
      bool coverage_ok = true;
      // A27: a character under a roof gets the game's uniform key light. The overhead ray is environment-only, so neither
      // the character's own proxy nor the CSM (unreliable past its last cascade) decides indoor shading.
      bool covered = false;
      if (g_restir.char_interior_sun_gate != 0u && character) {
        const float3 up_dir = float3(0.0, 1.0, 0.0);
        float up_end = g_restir.sun_max_distance;
        const bool up_ok = g_restir.coverage_valid == 0u
            || Rt12ShadowCoverageEnd(origin, up_dir, g_restir.sun_max_distance, g_restir.coverage_min, g_restir.coverage_size, up_end);
        if (up_ok) {
          float up_transmittance = 1.0;
          float3 up_tint = 1.0;
          covered = Rt12TraceSunShadow(origin, up_dir, up_end, up_end >= g_restir.sun_max_distance, false, false, 0u,
              g_restir.sun_max_distance, 1.0, 0.0, 0.0, float3(1.0, 1.0, 1.0), wind_u, T, B, up_transmittance, up_tint).status
              == RTXDI_SUN_STATUS_BLOCKED;
        }
      }
      if (g_restir.coverage_valid != 0u) {
        coverage_ok = Rt12ShadowCoverageEnd(origin, L, g_restir.sun_max_distance, g_restir.coverage_min,
                                            g_restir.coverage_size, coverage_end);
      } else {
        coverage_end = g_restir.sun_max_distance;
      }
      if (covered) {
        game_sun_visibility = float4(1.0, 1.0, 1.0, 1.0);
      } else if (coverage_ok) {
        complete_segment = coverage_end >= g_restir.sun_max_distance;
        // A26b: characters first trace against the environment only, so an indoor self-hit cannot darken the face.
        Rt12ShadowResult shadow = Rt12TraceSunShadow(origin, L, coverage_end, complete_segment, character, !character,
            g_restir.sun_casters_only != 0u ? INSTANCE_SHADOW_CASTER : 0u, g_restir.sun_max_distance,
            kRt12SunFoliageTransmission, kRt12SunWindTransmission, kRt12SunWindSoftening,
            float3(1.0, 1.0, 1.0), wind_u, T, B,
            transmittance, transmitted_tint);
        const bool environment_visible = shadow.status == RTXDI_SUN_STATUS_VISIBLE;
        if (character && environment_visible) {
          shadow = Rt12TraceSunShadow(origin, L, coverage_end, complete_segment, character, true,
              g_restir.sun_casters_only != 0u ? INSTANCE_SHADOW_CASTER : 0u, g_restir.sun_max_distance,
              kRt12SunFoliageTransmission, kRt12SunWindTransmission, kRt12SunWindSoftening,
              float3(1.0, 1.0, 1.0), wind_u, T, B,
              transmittance, transmitted_tint);
        }
        sun_detail_word = uint4(shadow.status, shadow.reason, asuint(shadow.distance), shadow.flags);
        debug_sun_word = Rt12SunVisibilityWord(shadow.status, shadow.flags);
        if (!character || environment_visible) {
          if (shadow.status == RTXDI_SUN_STATUS_VISIBLE || shadow.status == RTXDI_SUN_STATUS_BLOCKED) {
            const float darkening = character ? g_restir.sun_char_darkening : g_restir.sun_darkening;
            float visibility = shadow.status == RTXDI_SUN_STATUS_VISIBLE ? transmittance : 0.0;
            if (character && g_restir.char_terminator_fade > 0.0) {
              const float ndl = dot(surface.normal, L);
              visibility = lerp(1.0, visibility, saturate(ndl / g_restir.char_terminator_fade));
            }
            game_sun_visibility = float4(1.0, 1.0, 1.0, lerp(1.0, visibility, darkening));
          }
        } else {
          game_sun_visibility.a = shadow.status == RTXDI_SUN_STATUS_BLOCKED ? -2.0 : -1.0;
        }
      }
    }
  }
  g_pt_sun_visibility[id.xy] = game_sun_visibility;

  const bool pt_direct = g_restir.direct_enabled != 0u;
  const float lamp_toon = character ? g_restir.char_lamp_toon : g_restir.lamp_toon;
  float3 game_lamp = 0.0;
  if (pt_direct && lamp_toon > 0.0) {
    // The game's lamp response over the pixel's tile list with RT visibility (A24a). The estimate is bounded by the
    // unshadowed tile sum, so it is added unclamped. Environment and characters share it.
    RTXDI_RandomSamplerState lamp_rng = RTXDI_InitRandomSampler(id.xy, g_frame, 13u);
    game_lamp = PtGameLamp(surface, lamp_rng);
  }

  // Indicator split of the same estimator: intensity scales the indirect part only, and only while direct is on.
  // Direct light is only the d = 2 primary-NEE sample (A10); first-bounce SHARC and sky paths are indirect.
  if (!is_direct && pt_direct) {
    const float scale = character ? g_restir.pt_char_intensity : g_restir.pt_intensity;
    diffuse *= scale;
    specular *= scale;
  }
  if (is_direct) {
    diffuse = PtClampLuminance(diffuse, g_restir.direct_clamp);
    specular = PtClampLuminance(specular, g_restir.direct_clamp);
  }
  const float3 raw_specular = PtInvalidPixelGuard(specular);
  diffuse = PtInvalidPixelGuard(diffuse);
  specular = PtInvalidPixelGuard(DemodulateSpecular(surface.material.specularF0, specular));

  if (!is_direct && g_restir.gi_clamp_per_bounce == 0u) diffuse = PtClampLuminance(diffuse, g_gi_clamp);
  // Environment game lamps are demodulated like the game's lamp sum, which the lighting shader multiplies by albedo.
  if (!character) diffuse += lamp_toon * game_lamp;
  const float sparse_scale = (g_refl_flags & 32u) != 0u && g_sparse_enabled != 0u && g_sparse_levels < 256u
      ? 256.0 / float(g_sparse_levels) : 1.0;
  g_pt_diffuse[id.xy] = float4(PtInvalidPixelGuard(diffuse * sparse_scale), 1.0 + g_pt_initial_color[id.xy].a);
  if (RTXDI_IsValidPTReservoir(reservoir) && g_sharc_enabled != 0u && reservoir.rcVertexLength == reservoir.pathLength
      && !isinf(reservoir.radiance.x)) PtCount(26u);
  if (character) {
    // Characters consume total specular radiance directly, without demodulation (A2.4 step 10). Indirect samples use
    // the reflection clamp; direct samples were clamped before demodulation. The game lamp estimator adds the character
    // lamps whatever the Reflections setting, which only gates the specular (A22.2).
    const float3 clamped = (is_direct || g_refl_sample_clamp <= 0.0)
        ? raw_specular : min(raw_specular, g_refl_sample_clamp);
    // A74 M4.2: the forward replay supplies this pixel's environment reflection; drop the reservoir's indirect specular.
    // A74 F2: only where the export's depth is this pixel's final surface, so an unreplayed draw keeps its own specular.
    const bool forward_owned = (g_forward_flags & 4u) != 0u
        && PtForwardOwned(g_pt_forward_lod.Load(int3(id.xy, 0)), g_pt_depth.Load(int3(id.xy, 0)));
    if (forward_owned && !is_direct) PtCount(95u);
    const float3 char_spec = (g_refl_enabled != 0u && !(forward_owned && !is_direct)) ? clamped : 0.0;
    g_pt_specular[id.xy] = pt_direct
        ? float4(char_spec + surface.material.diffuseAlbedo * game_lamp * lamp_toon, 1.0)
        : float4(0, 0, 0, 0);
  } else if (g_refl_enabled == 0u) {
    g_pt_specular[id.xy] = float4(0, 0, 0, 0);
  } else if ((surface.flags & 16u) != 0u) {
    // A18 design A: reflective primaries trace their reflection here (base 22b0badd world_pt_evaluate.hlsli:47-104); the
    // reservoir carries their diffuse continuation and direct light only. Output is incoming radiance (no F0 division)
    // plus the clamped, demodulated direct highlight, as the game applies its own Fresnel to t48.
    float distance = 0.0;
    float3 rgb = PtInvalidPixelGuard(PtTraceDesignAReflection(surface, id.xy, sparse_scale, false, false, distance)
                                     / float(max(g_samples, 1u))) * g_refl_intensity;
    if (direct && reservoir.pathLength == 2u) {
      // A19: demodulate by the Fresnel the lobe evaluated (Schlick at v.h), not F0; the game applies its own Fresnel.
      const float3 f = Schlick_Fresnel(surface.material.specularF0,
                                       saturate(dot(surface.viewDir, normalize(light_direction + surface.viewDir))));
      float3 hl = raw_specular / max(f, 1e-4);
      hl = g_refl_sample_clamp > 0.0 ? min(hl, g_refl_sample_clamp) : hl;
      rgb += PtInvalidPixelGuard(hl) * g_refl_intensity;
    }
    if ((g_refl_flags & 1u) != 0u) rgb = min(rgb, 1.0);
    g_pt_specular[id.xy] = float4(PtInvalidPixelGuard(rgb), max(distance / float(max(g_samples, 1u)), 1e-3));
  } else if (direct && reservoir.pathLength == 2u) {
    float3 rgb = specular;
    if ((g_refl_flags & 1u) != 0u) rgb = min(rgb, 1.0);
    g_pt_specular[id.xy] = float4(PtInvalidPixelGuard(rgb), 1.0);
  } else {
    float3 rgb = g_refl_sample_clamp > 0.0 ? min(specular, g_refl_sample_clamp) : specular;
    rgb = rgb * g_refl_intensity * sparse_scale;
    if ((g_refl_flags & 1u) != 0u) rgb = min(rgb, 1.0);
    const float hit_t = length(reservoir.translatedWorldPosition - surface.worldPos);
    g_pt_specular[id.xy] = float4(PtInvalidPixelGuard(rgb), isfinite(hit_t) ? max(hit_t, 1e-3) : 1e-3);
  }
  const uint view = g_restir.debug_view;
  if (view == PT_DEBUG_VIEW_RAW || view == PT_DEBUG_VIEW_RESTIR || view == PT_DEBUG_VIEW_FINAL_DIFFUSE
      || view == PT_DEBUG_VIEW_FINAL_SPECULAR) {
    // A18 final-pass PT views. PT SHARC and PT Material belong to the initial pass, so u14-u16 stay untouched for them.
    const uint path_word = reservoir.pathLength | (reservoir.rcVertexLength << 8u)
                           | ((RTXDI_ConnectsToNeeLight(reservoir) ? 1u : 0u) << 16u);
    float4 debug_value = float4(reservoir.weightSum * reservoir.targetFunction, 1.0);
    uint debug_status = path_word;
    uint4 debug_word = 0u;
    if (view == PT_DEBUG_VIEW_RESTIR) {
      float channel = reservoir.weightSum;
      switch (g_restir.debug_channel) {
        case PT_DEBUG_CHANNEL_M: channel = reservoir.M; break;
        case PT_DEBUG_CHANNEL_AGE: channel = float(reservoir.age); break;
        case PT_DEBUG_CHANNEL_PATH_LENGTH: channel = float(reservoir.pathLength); break;
        case PT_DEBUG_CHANNEL_RC_LENGTH: channel = float(reservoir.rcVertexLength); break;
        case PT_DEBUG_CHANNEL_INITIAL_VS_REUSED: channel = reservoir.age == 0u ? 0.0 : 1.0; break;
        default: break;
      }
      debug_value = float4(channel, float(g_restir.debug_channel), 0.0, 1.0);
      debug_word = uint4(reservoir.randomSeed, reservoir.randomIndex, reservoir.pathLength, reservoir.rcVertexLength);
    } else if (view == PT_DEBUG_VIEW_FINAL_DIFFUSE) {
      // A21: what the lighting shader adds, the demodulated diffuse times this pixel's own albedo.
      debug_value = float4(g_pt_diffuse[id.xy].rgb * surface.material.diffuseAlbedo, 1.0);
      debug_status = 0u;
    } else if (view == PT_DEBUG_VIEW_FINAL_SPECULAR) {
      debug_value = g_pt_specular[id.xy];
      debug_status = 0u;
    }
    PtWriteFinalDebug(id.xy, debug_value, debug_status, debug_word);
  } else if (view == PT_DEBUG_VIEW_REFLECTION_WORLD) {
    // A53 PT Reflection World, written as display colours (alpha 1: the lighting shader applies the debug brightness;
    // status 4: flat; status 1: sky). M4: the albedo channels (0, 4) write alpha 0, shown at 1.0x like the palette. Channels 0-2 trace a primary ray to this pixel's surface and read its material as an off-screen
    // hit would (no G-buffer); channels 3-4 show the first design A reflection sample traced above.
    const uint channel = g_restir.debug_channel;
    float4 debug_value = float4(0.08, 0.08, 0.08, 0.0);
    uint debug_status = 4u;
    uint source = 0u;
    if (channel == PT_REFL_WORLD_CHANNEL_HIT_SOURCE || channel == PT_REFL_WORLD_CHANNEL_HIT_ALBEDO) {
      if (g_refl_debug_state == 1u) {
        debug_value = float4(0.1, 0.25, 1.0, 0.0);  // sky
        debug_status = 0u;
      } else if (g_refl_debug_state == 2u) {
        source = g_refl_debug_source;
        debug_value = channel == PT_REFL_WORLD_CHANNEL_HIT_SOURCE ? float4(PtReflWorldSourceColor(source), 0.0)
                                                                   : float4(g_refl_debug_albedo, 0.0);
        debug_status = 0u;
      }
    } else if (channel == PT_REFL_WORLD_CHANNEL_GBUFFER_ALBEDO) {
      debug_value = float4(surface.material.diffuseAlbedo, 0.0);
      debug_status = 0u;
    } else {
      const float3 camera = PtSceneCamera(g_pt_scene);
      const float3 to_surface = surface.worldPos - camera;
      const float surface_distance = length(to_surface);
      const float3 primary_dir = to_surface / max(surface_distance, 1e-6);
      WorldTraceCounters primary_counters;
      const WorldCameraView primary_view = {true, 1.0, 0u, 0u};
      g_rt12_dynamic_mask = g_dynamic_on != 0u ? RT12_MASK_DYNAMIC : 0u;
      const WorldTraceHit hit = TraceWorldRayDxr(camera, primary_dir, 1e-3, surface_distance * 1.05 + 0.5,
                                                 false, primary_view, primary_counters);
      if (hit.prim != 0xFFFFFFFFu && length(hit.position - surface.worldPos) <= 0.05 + 0.02 * surface_distance) {
        const RAB_Surface world = PtHitSurface(hit.position, hit.normal, hit.vertex, hit.t, primary_dir, hit.instance, hit.mesh,
                                               hit.prim, hit.bary, false);
        source = world.material_source;
        debug_status = 0u;
        if (channel == PT_REFL_WORLD_CHANNEL_ALBEDO) {
          debug_value = float4(world.material.diffuseAlbedo, 0.0);
        } else if (channel == PT_REFL_WORLD_CHANNEL_SOURCE) {
          debug_value = float4(PtReflWorldSourceColor(source), 0.0);
        } else if (channel == PT_REFL_WORLD_CHANNEL_LIT) {
          // A64 M1: the off-screen hit lit exactly as a design A reflection hit, at 1.0x.
          RTXDI_RandomSamplerState lit_rng = RTXDI_InitRandomSampler(id.xy, g_frame, 12u);
          debug_value = float4(PtShadeDesignAHit(world, hit.t, primary_dir, 1e-4, id.xy, 0u, lit_rng, primary_counters), 0.0);
        } else {
          // Switchover difference: off-screen minus G-buffer albedo luminance (R brighter, G darker) and the angle between
          // the two shading normals (B, 1 at 90 degrees).
          const float delta = dot(world.material.diffuseAlbedo - surface.material.diffuseAlbedo, float3(0.2126, 0.7152, 0.0722));
          const float angle = acos(clamp(dot(world.normal, surface.normal), -1.0, 1.0)) * 0.63662;
          debug_value = float4(max(delta, 0.0), max(-delta, 0.0), saturate(angle), 1.0);
        }
      } else if (channel == PT_REFL_WORLD_CHANNEL_LIT) {
        debug_value = float4(PtSky(primary_dir), 0.0);  // a reflection miss takes the sky, never the flat grey
        debug_status = 0u;
      }
    }
    PtWriteFinalDebug(id.xy, debug_value, debug_status, uint4(source, channel, 0u, 0u));
  } else if (view != RTXDI_DEBUG_VIEW_OFF && view <= RTXDI_DEBUG_VIEW_SUN_VISIBILITY) {
    if (view == RTXDI_DEBUG_VIEW_RAW_DIFFUSE) {
      g_pt_debug_value[id.xy] = float4(raw_diffuse, 1.0);
    } else if (view == RTXDI_DEBUG_VIEW_DISTANCE_VALIDITY || view == RTXDI_DEBUG_VIEW_DISTANCE_MAGNITUDE) {
      float rc_distance = length(reservoir.translatedWorldPosition - surface.worldPos);
      uint distance_flags = 0u;
      if (isfinite(rc_distance) && rc_distance > 0.0) {
        distance_flags = 1u | (character ? 2u : 0u);
        if (rc_distance >= 65504.0) {
          distance_flags |= 4u;
          rc_distance = 65504.0;
        }
      }
      g_pt_debug_value[id.xy] = float4(rc_distance, (float)distance_flags, 0.0, 1.0);
    }
    g_pt_debug_status[id.xy] = debug_status_word;
    if (view == RTXDI_DEBUG_VIEW_SELECTED_LIGHT) {
      const RTXDI_SampledLightData debug_data = RTXDI_GetSampledLightData(reservoir);
      const uint debug_index = debug_data.lightData & RTXDI_DIReservoir_LightIndexMask;
      uint debug_type = 0u;
      if (direct && debug_index < g_lamp_count) {
        debug_type = g_pt_light_table[debug_index].type == LAMP_TYPE_SPOT ? RTXDI_DI_LIGHT_TYPE_SPOT
                                                                          : RTXDI_DI_LIGHT_TYPE_POINT;
      }
      g_pt_sun_detail[id.xy] = uint4(debug_index, debug_type,
                                     direct && debug_type != 0u ? RTXDI_DI_STATUS_VISIBLE : RTXDI_DI_STATUS_EMPTY,
                                     asuint(reservoir.weightSum));
    } else if (view == RTXDI_DEBUG_VIEW_SUN_VISIBILITY && g_restir.sun_detail_view == RTXDI_SUN_DETAIL_STATUS) {
      g_pt_sun_detail[id.xy] = uint4(debug_sun_word, 0u, 0u, 0u);
    } else {
      g_pt_sun_detail[id.xy] = sun_detail_word;
    }
  }
#endif
}
