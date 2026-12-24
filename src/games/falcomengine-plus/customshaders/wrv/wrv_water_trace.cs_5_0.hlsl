// wrv_water_trace.cs_5_0.hlsl - WRV M3.4/M3.7 water reflections.
//
// One thread per pixel of a game water SSR draw's own depth/mrt layer, which Kai renders smaller than the screen. Water
// pixels (the game's own mask) reconstruct position and normal from that layer, derive their roughness from the Water
// Roughness setting (Mirror, the game's own water roughness term, or the custom value), and trace one screen-space ray
// through the depth pyramid exactly like the M3.2 lighting pass (shared WrvSsr* helpers), then hand the uncovered part to
// the shared probe reflection and its miss fallback (WrvTraceReflection). The result is the M3.1 t52 contract at the
// layer's resolution: rgb = reflected radiance times Water Reflection Intensity, a = Water Confidence scaled by the share
// of the reflection that came from screen-space or exact probe data, so misses keep the game's own water. A screen-space
// hit on another water pixel counts as a miss (the path
// tracer's PtWaterSelfHit rule): the pyramid is built from the water surface's own depth, so such a hit returns last
// frame's water colour. Water misses take the probe trace, then the remembered sky where the capture covers that
// direction, then the environment cube the lighting draw cached; the cube is never ahead of the sky.
//
// SSR Ray Mirror (the default) uses the exact reflection of the view direction about the normal for every water pixel,
// and a zero water roughness is always a mirror whatever that setting says; a non-zero roughness then blurs the hit
// through the scene copy's mip chain (SSR Roughness Blur). Random samples the roughness lobe with the VNDF. This pass
// keeps no history: water is a mirror or nearly so, so the mirror ray is deterministic and the probe trace supplies the
// rest; the M3.24m Game Style temporal blend runs in wrv_water_temporal. With Water Insert Direct the game's own water
// SSR temporal lerp is skipped for these pixels, and the downstream TAA/upscaler sees the same steady signal Sora 2nd's
// path-traced water already provides; Game Pipeline (M3.24o) feeds the result through that temporal lerp with our noise
// jitter.
//
// Inputs: t0 water SSR layer depth, t1 water SSR layer mrt0 (normal + water mask), t2 Sora 1st water roughness source
// (mrt2.y; Kai's mrt1.x is ssrRayDistance_g, Sora 2nd has none), t3 depth pyramid, t4 scene colour (or Kai's own water
// SSR colour texture, M3.24n),
// t5 motion, t6 Kai's reissued Pass-1 wave normal (M3.24p, optional; refl_cache.w is the blend strength), t7 resolved
// sky, t8 the lighting draw's environment cube (optional, last miss fallback), t9 IS-FAST noise,
// t16 the world-space hash cache entries (optional), t17 the front reflection probe's depth cube, t18 its colour cube,
// b0 cb_scene, b9 WrvProbe, b10 WrvReflection (refl_trace.x occluded hits mode, refl_trace.y water occluded fill mode
// 0/1/2, refl_trace.z intensity, refl_trace.w roughness mode, refl_fallback.z custom roughness, refl_apply.w confidence,
// refl_ssr_flags.z bit1 IS-FAST/bits 2 current frame/bit 3 ray mode random/bit 4 water edge fade/bit 5 water Game
// Pipeline jitter), b11 WrvClipmap, b12
// WrvPass (flags.x = the selected debug view, which the Water Source and Water SSR Reject views read). s1 linear, s2
// point.
// Outputs: u0 rgb radiance + coverage, or the Water Source / Water SSR Reject debug colour with alpha 1; u1 water source
// (M3.24h/M3.24m, RGBA8: x = ssr_weight, y = covered, z = hole, w = probe_code / 6) for the water hole fill, zero where
// u0 is zero or debug.

#define WRV_GI_SH_NO_CBUFFER
#include "../../include/mrt_normal.hlsli"
#include "wrv_common.hlsli"
#include "wrv_gi_sh_common.hlsli"
#include "wrv_reflection_common.hlsli"
#include "wrv_reflection_trace.hlsli"

Texture2D<float4> g_water_depth : register(t0);
Texture2D<uint4> g_water_mrt0 : register(t1);
Texture2D<uint4> g_water_mrt1 : register(t2);
Texture2D<float> g_hiz : register(t3);
Texture2D<float4> g_scene : register(t4);
Texture2D<float4> g_motion : register(t5);
Texture2D<float4> g_water_wave_normal : register(t6);
Texture2D<float4> g_sky : register(t7);
TextureCube<float4> g_env_cube : register(t8);
Texture3D<float2> g_isfast_noise : register(t9);
StructuredBuffer<uint4> g_refl_world_cache : register(t16);
Texture2DArray<uint> g_probe_front : register(t17);
Texture2DArray<float4> g_probe_colour : register(t18);
RWTexture2D<float4> g_water_result : register(u0);
RWTexture2D<float4> g_water_source : register(u1);

SamplerState g_linear_sampler : register(s1);
SamplerState g_point_sampler : register(s2);

// M3.24e: the Water Source debug view index, matching WrvDebugView. b12 flags.x carries the selected view.
static const uint kWrvViewWaterSource = 23u;
// M3.24k: the Water SSR Reject debug view index, matching WrvDebugView.
static const uint kWrvViewWaterSsrReject = 24u;

// M3.24k Water SSR Reject palette: the reject code WrvSsrTraceHit and the water-on-water rule report. M3.24l shades
// code 6 by the miss distance so the view shows how far behind the surface the hit sat.
float3 WrvWaterSsrRejectColour(uint reject, float miss_distance)
{
  switch (reject)
  {
    case 1u: return float3(1.0, 1.0, 1.0);
    case 2u: return float3(1.0, 0.0, 1.0);
    case 3u: return float3(0.3, 0.6, 1.0);
    case 4u: return float3(1.0, 1.0, 0.15);
    case 5u: return float3(0.55, 0.35, 0.15);
    case 6u:
      return miss_distance < 0.25 ? float3(1.0, 0.15, 0.1)
          : (miss_distance < 1.0 ? float3(0.6, 0.08, 0.05) : float3(0.3, 0.04, 0.02));
    case 7u: return float3(1.0, 0.55, 0.1);
    case 8u: return float3(0.15, 1.0, 0.15);
    case 9u: return float3(0.1, 0.9, 1.0);
    default: return float3(0.0, 0.0, 0.0);
  }
}

cbuffer cb_scene : register(b0)
{
  float4x4 view_g : packoffset(c0);
  float4x4 viewInv_g : packoffset(c4);
  float4x4 proj_g : packoffset(c8);
  float4x4 projInv_g : packoffset(c12);
  float4x4 viewProjInv_g : packoffset(c20);
  float2 resolutionScaling_g : packoffset(c49);
};

[numthreads(8, 8, 1)]
void main(uint2 p : SV_DispatchThreadID)
{
  const uint full_w = refl_dims.z;
  const uint full_h = refl_dims.w;
  if (full_w == 0u || full_h == 0u || p.x >= full_w || p.y >= full_h) return;
  g_water_result[p] = float4(0.0, 0.0, 0.0, 0.0);
  g_water_source[p] = float4(0.0, 0.0, 0.0, 0.0);

  const float2 uv = (float2(p) + 0.5) / float2(full_w, full_h);
  uint2 mrt_dims = uint2(0u, 0u);
  g_water_mrt0.GetDimensions(mrt_dims.x, mrt_dims.y);
  mrt_dims = max(mrt_dims, uint2(1u, 1u));
  const uint2 mrt_px = min((uint2)(uv * float2(mrt_dims)), mrt_dims - 1u);
  const uint4 mrt0 = g_water_mrt0.Load(int3(mrt_px, 0));
  // Kai keeps the water bit in mrt0.z (bits 8..), both Sora games in mrt0.w; the vanilla SSR decode is verbatim.
  const bool kai = refl_flags.x > 1.5;
  const bool is_water = kai ? (((mrt0.z >> 8u) & 2u) != 0u) : ((mrt0.w & 2u) != 0u);
  if (!is_water) return;

  const float depth = g_water_depth.Load(int3(p, 0)).x;
  const bool is_sky = (refl_flags.y != 0u) ? (depth <= 0.0f) : (depth >= 1.0f);
  if (is_sky) return;

  // Water Roughness: 0 Mirror, 1 the game's own term, 2 the custom slider.
  const uint roughness_mode = (uint)refl_trace.w;
  float water_roughness = 0.0;
  if (roughness_mode == 2u) {
    water_roughness = saturate(refl_fallback.z);
  } else if (roughness_mode == 1u && refl_flags.x < 0.5) {
    uint2 mrt1_dims = uint2(0u, 0u);
    g_water_mrt1.GetDimensions(mrt1_dims.x, mrt1_dims.y);
    mrt1_dims = max(mrt1_dims, uint2(1u, 1u));
    const uint4 mrt1 = g_water_mrt1.Load(int3(min((uint2)(uv * float2(mrt1_dims)), mrt1_dims - 1u), 0));
    // M3.24s: Sora 1st packs the 16-bit water roughness in mrt2.y; Kai's mrt1.x is ssrRayDistance_g (march distance in
    // meters) and Sora 2nd's water is a mirror, so both stay 0.0 in Game mode.
    water_roughness = saturate((float)mrt1.y * (1.0 / 65535.0));
  }

  const float4 world_h = mul(float4(uv.x * 2.0 - 1.0, 1.0 - uv.y * 2.0, depth, 1.0), viewProjInv_g);
  const float3 position = world_h.xyz / max(world_h.w, 1e-6);
  float3 normal = DecodeFalcomMrtNormalAsGame(mrt0.xy);
  // M3.24p: blend Kai's procedural pass-1 water wave normal into the flat G-buffer normal so the reflection bends with
  // the game water's waves. The reissue clears alpha to 0 where no wave pixel was drawn, so only live texels apply.
  if (refl_cache.w > 0.0) {
    const float4 wave_n = g_water_wave_normal.Load(int3(p, 0));
    if (wave_n.w > 0.5 && dot(wave_n.xyz, wave_n.xyz) > 1e-6) {
      normal = normalize(lerp(normal, normalize(wave_n.xyz), saturate(refl_cache.w)));
    }
  }
  const float3 camera = float3(viewInv_g._m30, viewInv_g._m31, viewInv_g._m32);
  const float3 view_dir = normalize(position - camera);
  const float3 reflection_dir = reflect(view_dir, normal);

  // SSR Ray Mirror (the default) traces the exact reflection every frame; SSR Ray Random samples the water's roughness
  // lobe and needs the temporal average the opposite setting provides. A mirror depends on neither, so it never jitters.
  const bool is_mirror = water_roughness <= 0.0;
  const bool mirror_ray = is_mirror || (refl_ssr_flags.z & 8u) == 0u;
  const uint frame = refl_ssr_flags.z >> 8u;
  const uint fill_mode = (uint)refl_trace.y;
  // M3.24m/M3.24o: Game Style and water Game Pipeline (bit 32) both jitter the ray start each frame.
  const bool jitter_origin = fill_mode == 2u || (refl_ssr_flags.z & 32u) != 0u;
  float2 random = 0.0;
  if (!mirror_ray || jitter_origin) {
    if ((refl_ssr_flags.z & 2u) != 0u) {
      const float2 noise = g_isfast_noise.Load(int4(int2(p & 127u), int(frame) & 31, 0)).rg;
      const float rotation = (float)(frame & 255u);
      random = float2(frac(noise.x + rotation * kWrvSsrGoldenRatio), frac(noise.y + rotation * 2.41421356237));
    } else {
      random = frac(float2(0.7548776662, 0.5698402910) * float2(p) + (float)frame * 0.5);
    }
  }

  float4 ssr = float4(0.0, 0.0, 0.0, 0.0);
  float ssr_weight = 0.0;
  uint ssr_reject = 0u;
  float ssr_miss_distance = 0.0;
  bool ssr_continued = false;
  bool ssr_occluded = false;
  if (refl_ssr.x != 0u) {
    const float alpha = saturate(WrvReflectionAlphaFromAngle(WrvReflectionHalfAngle(water_roughness),
                                                             WrvReflectionHalfAngle(1.0)));
    float3 screen_origin = float3(uv, depth);
    const float3 view_position = WrvSsrScreenToView(screen_origin, projInv_g);
    const float3 view_normal = mul(float4(normal, 0.0), view_g).xyz;
    const float3 view_normal_n = normalize(view_normal);
    const float3 view_direction = normalize(view_position);
    const float3 view_reflection = mirror_ray
        ? reflect(view_direction, view_normal_n)
        : WrvSsrSampleReflectionVector(view_direction, view_normal_n, alpha, random);
    // M3.24s: vanilla SSRultra clears adjacent wave crests with this Fresnel grazing bias before marching, so
    // tessellated lake rays clear the trough they start in instead of clipping into the next crest.
    float3 march_view_origin = view_position;
    if (kai) {
      const float grazing = 1.0 - abs(dot(-view_direction, view_normal_n));
      const float grazing2 = grazing * grazing;
      const float grazing4 = grazing2 * grazing2;
      const float bias_m = 0.02 * abs(view_position.z) * (grazing4 * grazing4);
      if (bias_m > 1e-4) {
        const float3 biased_view = view_position + view_reflection * bias_m;
        const float4 biased_clip = mul(float4(biased_view, 1.0), proj_g);
        if (biased_clip.w > 1e-5) {
          const float3 biased_ndc = biased_clip.xyz / biased_clip.w;
          const float3 biased_screen =
              float3(biased_ndc.x * 0.5 + 0.5, 0.5 - biased_ndc.y * 0.5, biased_ndc.z);
          if (all(biased_screen.xy >= 0.0) && all(biased_screen.xy <= 1.0)) {
            march_view_origin = biased_view;
            screen_origin = biased_screen;
          }
        }
      }
    }
    const float3 screen_direction = WrvSsrProjectDirection(march_view_origin, view_reflection, screen_origin, proj_g);
    // M3.24m: Game Style moves the ray start along the ray by a random fraction of one mip-0 texel each frame, so the
    // occluder edge the ray stops at changes per frame. M3.24o: water Game Pipeline jitters the same way.
    if (jitter_origin) {
      const float texel_span = max(abs(screen_direction.x) * (float)full_w, abs(screen_direction.y) * (float)full_h);
      const float t_texel = texel_span > 1e-6 ? 1.0 / texel_span : 0.0;
      screen_origin += screen_direction * (random.x * t_texel);
    }
    const uint most_detailed_mip = mirror_ray ? 0u : min(refl_ssr.w, 4u);
    const uint max_intersections = clamp(refl_ssr_flags.x, 8u, 256u);
    const uint2 full = uint2(full_w, full_h);
    bool exhausted = false;
    bool continued = false;
    float3 hit = WrvSsrMarch(g_hiz, screen_origin, screen_direction, mirror_ray, full, most_detailed_mip,
                             max_intersections, projInv_g, exhausted, continued);
    // M3.24s: tessellated lake water raises wave crests above the trough; a Hi-Z march starting one mip-0 texel from
    // the trough can clip a neighbouring crest. Walk past it and trace the rest of the ray once from where it emerges.
    if (!exhausted && all(hit.xy >= 0.0) && all(hit.xy <= 1.0)) {
      const uint4 crest_mrt0 =
          g_water_mrt0.Load(int3(min((uint2)(hit.xy * float2(mrt_dims)), mrt_dims - 1u), 0));
      const bool crest_is_water = kai ? (((crest_mrt0.z >> 8u) & 2u) != 0u) : ((crest_mrt0.w & 2u) != 0u);
      if (crest_is_water) {
        const bool inverted = refl_flags.y != 0u;
        const float texel_span = max(abs(screen_direction.x) * (float)full_w,
                                     abs(screen_direction.y) * (float)full_h);
        const float t_texel = texel_span > 1e-6 ? 1.0 / texel_span : 0.0;
        float3 walk = hit;
        bool emerged = false;
        [loop]
        for (uint step = 0u; step < 64u; ++step) {
          walk += screen_direction * t_texel;
          if (!all(walk.xy >= 0.0) || !all(walk.xy <= 1.0)) break;
          const float walk_z = WrvSsrLoadDepth(g_hiz, full, float2(full) * walk.xy, 0u);
          const bool above_surface = inverted ? (walk_z < walk.z) : (walk_z > walk.z);
          if (above_surface) {
            emerged = true;
            break;
          }
        }
        if (emerged) {
          bool second_continued = false;
          hit = WrvSsrMarch(g_hiz, walk, screen_direction, mirror_ray, full, most_detailed_mip, max_intersections,
                            projInv_g, exhausted, second_continued);
          continued = continued || second_continued;
        }
      }
    }
    // M3.12: a Mirror ray has no lobe sample, so its water roughness becomes the footprint the hit is fetched with.
    const float footprint_half_angle =
        (mirror_ray && water_roughness > 0.0) ? WrvReflectionHalfAngle(water_roughness) : 0.0;
    // M3.24n: the game's SSR samples its colour texture at resolutionScaling_g * hit uv; Kai applies the same scale to
    // the water SSR colour texture (1 in Kai here), while surfaces and Sora keep the unscaled sample.
    const float2 colour_uv_scale = kai ? resolutionScaling_g : float2(1.0, 1.0);
    WrvSsrHit trace = WrvSsrTraceHit(g_hiz, g_water_mrt0, g_scene, g_water_depth, g_motion, g_point_sampler,
                                     g_linear_sampler, screen_origin, uv, hit, screen_direction, full, mrt_dims,
                                     projInv_g, viewProjInv_g, footprint_half_angle, exhausted, fill_mode == 2u,
                                     colour_uv_scale);
    trace.continued = continued && trace.reject == 0u;
    // M3.7: the pyramid contains the water surface itself, so a hit on another water pixel returns last frame's water
    // colour instead of a reflection. The path tracer treats that hit as a miss (PtWaterSelfHit), and water follows it so
    // the probe trace and the miss fallback take the pixel.
    float hit_confidence = trace.confidence;
    ssr_reject = trace.reject;
    ssr_miss_distance = trace.miss_distance;
    ssr_continued = trace.continued;
    ssr_occluded = trace.occluded_hit;
    if (hit_confidence > 0.0) {
      const uint4 hit_mrt0 = g_water_mrt0.Load(int3(min((uint2)(hit.xy * float2(mrt_dims)), mrt_dims - 1u), 0));
      const bool hit_is_water = kai ? (((hit_mrt0.z >> 8u) & 2u) != 0u) : ((hit_mrt0.w & 2u) != 0u);
      if (hit_is_water) {
        hit_confidence = 0.0;
        ssr_reject = 9u;
        ssr_continued = false;
        ssr_occluded = false;
      }
    }
    // M3.24n: fade water hits toward the screen edge with the game's SSR formula so the game's own rippled water shows
    // through there.
    if ((refl_ssr_flags.z & 16u) != 0u && hit_confidence > 0.0) {
      hit_confidence *= saturate(1.0 - pow(2.0 * length(hit.xy - 0.5), 3.0));
    }
    ssr = float4(trace.radiance, hit_confidence);
    ssr_weight = WrvSsrHandoffWeight(uv, normal, view_dir, water_roughness, hit_confidence);
  }

  float3 radiance = 0.0;
  float probe_real = 0.0;
  bool probe_thick = false;
  // M3.24e: the Water Source view paints which source this pixel's reflection took, so the game's later water composite
  // (which overdraws every other debug view on water) shows it. The probe trace runs as normal to supply the code.
  uint source_code = 0u;
  if (ssr_weight < 0.99) {
    // M3.24b: the same probe trace the surface pass runs, with water's own roughness and reflection direction. It applies
    // the world-cache colour itself, so this pass never repeats the lookup.
    const WrvReflectionResult reflection =
        WrvTraceReflection(position, normal, reflection_dir, water_roughness, camera, g_probe_front, g_probe_colour,
                           g_sky, g_env_cube, g_linear_sampler, g_refl_world_cache);
    source_code = WrvReflectionSourceCode(reflection.probe_result, reflection.fill_source, reflection.cache_weight,
                                         reflection.probe_colour_weight);
    radiance = reflection.radiance;
    probe_thick = reflection.probe_result == 2u && reflection_dir.y <= 0.05;
    if (reflection.probe_result == 3u) {
      probe_real = saturate(max(max(reflection.cache_weight, reflection.probe_colour_weight),
                                reflection.fill_source == 1u ? 1.0 : 0.0));
    } else if (reflection.probe_result == 2u && (reflection.fill_source == 1u || reflection_dir.y > 0.05)) {
      probe_real = 1.0;
    } else if (reflection.probe_result == 1u && reflection_dir.y > 0.0) {
      probe_real = 1.0;
    }
    // With no environment cube cached yet the cb is Sky-only, and the trace fills the sky in proportion to its confidence.
    // Where the capture has not seen that direction the miss would stay black, so water takes the raw sky value there
    // instead.
    if ((uint)refl_miss.x == 2u) {
      float3 sky_value = 0.0;
      float sky_confidence = 0.0;
      WrvSampleRememberedSky(reflection_dir, g_sky, g_linear_sampler, sky_value, sky_confidence);
      if (sky_confidence <= 0.0) {
        radiance += (1.0 - reflection.occlusion) * sky_value * max(refl_miss.y, 0.0);
      }
    }
  }
  radiance = lerp(radiance, ssr.rgb, ssr_weight);

  if (wrv_pass_flags.x == kWrvViewWaterSource) {
    const float3 source_colour =
        ssr_weight >= 0.5 ? float3(0.5, 0.5, 0.5) : WrvReflectionSourceColour(source_code);
    g_water_source[p] = float4(0.0, 0.0, 0.0, 0.0);
    g_water_result[p] = float4(source_colour, 1.0);
    return;
  }

  // M3.24k: the Water SSR Reject view paints why the screen-space ray was accepted or rejected, in the same water-pixel
  // slot so the game's composite shows it. M3.24l: purple marks a hit found after a Continue restart; M3.24m: pink marks
  // an accepted occluded hit in Game Style.
  if (wrv_pass_flags.x == kWrvViewWaterSsrReject) {
    float3 reject_colour = float3(0.0, 0.0, 0.0);
    if (refl_ssr.x != 0u) {
      if (ssr_reject != 0u) {
        reject_colour = WrvWaterSsrRejectColour(ssr_reject, ssr_miss_distance);
      } else if (ssr_occluded) {
        reject_colour = float3(1.0, 0.4, 0.7);
      } else if (ssr_continued) {
        reject_colour = float3(0.7, 0.3, 1.0);
      } else {
        reject_colour = ssr_weight >= 0.5 ? float3(0.5, 0.5, 0.5) : float3(0.2, 0.2, 0.2);
      }
    }
    g_water_source[p] = float4(0.0, 0.0, 0.0, 0.0);
    g_water_result[p] = float4(reject_colour, 1.0);
    return;
  }

  // M3.24j/M3.24t: confidence is written only in proportion to the reflection that came from screen-space hits or real
  // probe data (probe result 3 coloured by a seen world-cache or probe-colour lookup, not coarse mip-fill or the miss
  // fallback), so a miss, mip-fill or fallback keeps the game's own water.
  const float real = saturate(ssr_weight + (1.0 - ssr_weight) * probe_real);
  // M3.24h/M3.24m: layout matches refl_source where the water hole fill reads it; covered is 1 on every traced water
  // pixel that is not sky, and z is the share the hole fill should replace. Off and Game Style only set it for a thick
  // probe hit (today's behaviour); Neighbour Fill also sets it for SSR thickness rejects (codes 6/7).
  const bool thickness_reject = ssr_reject == 6u || ssr_reject == 7u;
  const float hole = (probe_thick || (fill_mode == 1u && thickness_reject)) ? saturate(1.0 - real) : 0.0;
  g_water_source[p] = float4(ssr_weight, 1.0, hole, (float)source_code / 6.0);
  g_water_result[p] = float4(WrvClampFp16(radiance * max(refl_trace.z, 0.0)), saturate(refl_apply.w) * real);
}
