// WRV M3.1/M3.2/M3.3 reflection maths shared by the reflection guide, the probe trace, the screen-space trace, the
// denoiser and the resolve.
//
// The games express gloss as an environment-cube mip fraction r = saturate(roughness * pixel scale). A face of N texels
// covers 90 degrees, so mip m blurs by (pi/2) * 2^m / N. Mapping r' onto that mip and taking half of it makes the WRV
// blur equal the game's cube blur at Roughness Scale 1, Curve 1 and Mirror Threshold 0.
//
// CPU mirror of the cbuffer: WrvReflectionCb in wrv_types.hpp. Keep every row in lockstep.
//
// The previous frame's view-projection is not part of this block: wrv_dnsr_temporal binds the WRV copy of the previous
// frame's cb_scene at b1 and reads its viewProj_g at c16.

#ifndef WRV_REFLECTION_COMMON_HLSLI
#define WRV_REFLECTION_COMMON_HLSLI

cbuffer WrvReflection : register(b10)
{
  uint4 refl_dims;     // x trace_w, y trace_h, z full_w, w full_h
  uint4 refl_flags;    // x profile, y depth inverted, z trace divisor, w history valid
  float4 refl_miss;    // x miss fallback, y strength, z env cube face texels, w env cube mip count
  float4 refl_denoise; // x temporal strength, y clamp sigma, z mirror sharpness, w probe swap transition (1 on a swap,
                       // fading to 0 over the fade frames)
  float4 refl_rough;   // x roughness scale, y roughness curve, z mirror threshold, w water edge feather radius in
                       // texels (0 off)
  float4 refl_trace;   // x SSR occluded hits (0 reject, 1 continue), y water occluded fill (0 off, 1 neighbour,
                       // 2 game style), z water intensity, w water roughness mode
  float4 refl_apply;   // x surfaces, y crystal, z planar mirrors, w water confidence
  float4 refl_fallback; // x rough fallback start, y rough fallback width, z water custom roughness, w water temporal
                        // strength
  uint4 refl_ssr;      // x enable, y colour source (0 previous frame, 1 WRV radiance), z rays per quad, w most detailed mip
  float4 refl_ssr_fade; // x roughness cutoff, y roughness fade width, z grazing fade start, w grazing fade end
  float4 refl_ssr_hit; // x edge fade, y confidence strength, z depth thickness (m), w max ray length (m)
  uint4 refl_ssr_flags; // x max intersections, y hi-z levels, z bits 0 valid/1 IS-FAST/2 current frame/3 random ray/
                        // 4 Kai water edge fade/5 Kai water Game Pipeline jitter, bits 8..31 frame, w hi-z stage
  float4 refl_denoiser; // x mode (0 Simple, 1 DNSR, 2 Off), y spatial radius, z hit-distance reprojection, w SSR
                        // roughness blur
  float4 refl_variance; // x threshold, y variance-guided rays enabled, z previous variance mask valid, w motion bound
  float4 refl_cache;    // x world cache bound, y strength, z tolerance, w water wave strength (0 unbound/off)
  uint4 refl_world_cache; // x entry count, y frame index (compared against each entry's last-write frame)
};

static const float WRV_REFLECTION_PI = 3.14159265358979323846;

// The screen-space depth pyramid is padded to whole 512-texel blocks per axis, so level 9 (512 source texels) is an exact
// halving and no odd edge row or column falls off a coarse level. The padding holds the reduction identity, which reads
// as far.
uint2 WrvHizDims(uint2 full)
{
  return ((full + 511u) / 512u) * 512u;
}

static const uint WRV_REFLECTION_DENOISER_SIMPLE = 0u;
static const uint WRV_REFLECTION_DENOISER_DNSR = 1u;
static const uint WRV_REFLECTION_DENOISER_OFF = 2u;

// The game's own mip fraction: material roughness times the G-buffer's per-pixel roughness scale.
float WrvFalcomMipFraction(float roughness, float pixel_scale)
{
  return saturate(roughness * pixel_scale);
}

// MirrorCut maps r below the threshold to 0 and rescales the rest onto 0..1, so no surface takes a brightness step.
float WrvFalcomTunedRoughness(float mip_fraction, float roughness_scale, float roughness_curve, float mirror_threshold)
{
  const float shaped = saturate(pow(saturate(mip_fraction), max(roughness_curve, 0.01)) * max(roughness_scale, 0.0));
  const float cut = saturate(mirror_threshold);
  return cut < 1.0 ? saturate((shaped - cut) / (1.0 - cut)) : 0.0;
}

// Falcom-matched reflection half-angle: half a mip-texel footprint at the mip the game would sample.
float WrvFalcomHalfAngle(float tuned_roughness, float face_texels, float mip_count, float min_angle,
                         float max_angle)
{
  const float mip = saturate(tuned_roughness) * max(mip_count - 1.0, 0.0);
  const float texel_angle = 0.5 * WRV_REFLECTION_PI * 0.5 * exp2(mip) / max(face_texels, 1.0);
  return clamp(texel_angle, min_angle, max_angle);
}

// GGX alpha for the SSSR sampler so a screen-space ray and the reflection's footprint describe the same lobe;
// theta_ref is the angle the 1.0 alpha reference corresponds to. Shared with M3.2 so the ray and the footprint angle can
// never disagree.
float WrvReflectionAlphaFromAngle(float half_angle, float reference_half_angle)
{
  return tan(max(half_angle, 0.0)) / max(tan(max(reference_half_angle, 1e-4)), 1e-4);
}

// The roughness-only half-angle: the Falcom-matched mip angle with no minimum-aperture floor. The floor exists to hide
// voxel noise, but the world cache stores screen-detail colour and that floor would blur it by about 6x at 15 m, so the
// cache's colour lod reads this one.
float WrvReflectionRoughnessHalfAngle(float tuned_roughness)
{
  return min(
      max(WrvFalcomHalfAngle(tuned_roughness, max(refl_miss.z, 1.0), max(refl_miss.w, 1.0), 0.0,
                             WRV_REFLECTION_PI * 0.5),
          0.0),
      WRV_REFLECTION_PI * 0.5);
}

// The former Cone Min Aperture default (1.5 degrees in radians), now the fixed floor of the effective half-angle, so the
// SSR ray's blur stays exactly what the default setting produced.
static const float kWrvReflectionMinHalfAngle = 1.5 * WRV_REFLECTION_PI / 180.0;

// The effective half-angle for one guide roughness: the roughness-only angle floored by the former Cone Min Aperture
// default. The screen-space ray's alpha and the probe hit's footprint both read this one expression, so their blur cannot
// diverge. `1.0` as the tuned roughness is the widest the game's own cube can blur, i.e. alpha 1.
float WrvReflectionHalfAngle(float tuned_roughness)
{
  return min(max(WrvReflectionRoughnessHalfAngle(tuned_roughness), kWrvReflectionMinHalfAngle),
             WRV_REFLECTION_PI * 0.5);
}

// Karis weight: a brightness-weighted tap weight that keeps a single bright texel from dominating a wide filter, which is
// what a noisy trace and a rough surface produce. The DNSR spatial/blur passes and the Simple resolve all use this one
// expression so their firefly rejection cannot diverge.
float WrvKarisWeight(float3 radiance)
{
  return 1.0 / (1.0 + max(dot(max(radiance, 0.0), float3(0.2126, 0.7152, 0.0722)), 0.0));
}

// M3.24e: the reflection source code shared by the surface trace, the water trace and the Probe Trace / Water Source
// views. 0 unavailable, 1 miss, 2 thick hit; at an exact hit 5 probe colour, 4 world cache, 3 the colour cube's mip fill,
// 6 the miss fallback. One mapping here keeps the water view and the Probe Trace view from disagreeing.
uint WrvReflectionSourceCode(uint probe_result, uint fill_source, float cache_weight, float probe_colour_weight)
{
  if (probe_result < 2u) return probe_result;
  if (probe_result == 2u) return 2u;
  if (probe_colour_weight >= 0.5) return 5u;
  if (cache_weight >= 0.5) return 4u;
  if (fill_source == 1u) return 3u;
  return 6u;
}

// The Probe Trace / Water Source palette for one source code: green probe colour, cyan world cache, purple mip fill,
// orange miss fallback at a hit, yellow thick hit, blue miss, red unavailable.
float3 WrvReflectionSourceColour(uint code)
{
  switch (code)
  {
    case 5u: return float3(0.15, 1.0, 0.15);
    case 4u: return float3(0.1, 0.9, 1.0);
    case 3u: return float3(0.7, 0.3, 1.0);
    case 6u: return float3(1.0, 0.55, 0.1);
    case 2u: return float3(1.0, 1.0, 0.15);
    case 1u: return float3(0.2, 0.4, 1.0);
    default: return float3(1.0, 0.15, 0.1);
  }
}

#endif  // WRV_REFLECTION_COMMON_HLSLI
