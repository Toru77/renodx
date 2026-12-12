// WRV M3.1/M3.2/M3.3 reflection maths shared by the reflection guide, the specular cone, the screen-space trace, the
// denoiser and the resolve.
//
// The games express gloss as an environment-cube mip fraction r = saturate(roughness * pixel scale). A face of N texels
// covers 90 degrees, so mip m blurs by (pi/2) * 2^m / N. Mapping r' onto that mip and taking half of it makes the WRV
// cone blur equal the game's cube blur at Roughness Scale 1, Curve 1 and Mirror Threshold 0.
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
  float4 refl_cone;    // x max steps, y step scale, z start offset (voxels), w opacity cutoff
  float4 refl_miss;    // x miss fallback, y strength, z env cube face texels, w env cube mip count
  float4 refl_denoise; // x temporal strength, y clamp sigma, z mirror sharpness, w leak bias
  float4 refl_rough;   // x roughness scale, y roughness curve, z mirror threshold, w aperture scale
  float4 refl_trace;   // x min aperture (radians), y max distance (m), z water intensity, w water roughness mode
  float4 refl_apply;   // x surfaces, y crystal, z planar mirrors, w water confidence
  float4 refl_fallback; // x rough fallback start, y rough fallback width, z water custom roughness, w cone step growth
  uint4 refl_ssr;      // x enable, y colour source (0 previous frame, 1 WRV radiance), z rays per quad, w most detailed mip
  float4 refl_ssr_fade; // x roughness cutoff, y roughness fade width, z grazing fade start, w grazing fade end
  float4 refl_ssr_hit; // x edge fade, y confidence strength, z depth thickness (m), w max ray length (m)
  uint4 refl_ssr_flags; // x max intersections, y hi-z levels, z bits 0 valid/1 IS-FAST/3 random ray, w hi-z stage
  float4 refl_denoiser; // x mode (0 Simple, 1 DNSR, 2 Off), y spatial radius, z hit-distance reprojection, w SSR
                        // roughness blur
  float4 refl_variance; // x threshold, y variance-guided rays enabled, z previous variance mask valid, w motion bound
  float4 refl_cache;    // x world cache bound, y strength, z tolerance, w hit mode (0 cone, 1 voxel ray)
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

// Falcom-matched cone half-angle: half a mip-texel footprint at the mip the game would sample.
float WrvFalcomConeHalfAngle(float tuned_roughness, float face_texels, float mip_count, float min_angle,
                             float max_angle)
{
  const float mip = saturate(tuned_roughness) * max(mip_count - 1.0, 0.0);
  const float texel_angle = 0.5 * WRV_REFLECTION_PI * 0.5 * exp2(mip) / max(face_texels, 1.0);
  return clamp(texel_angle, min_angle, max_angle);
}

// GGX alpha for the SSSR sampler so a screen-space ray and the cone describe the same lobe; theta_ref is the angle the
// 1.0 alpha reference corresponds to. Shared with M3.2 so cone and SSR can never disagree.
float WrvConeAlphaFromAngle(float half_angle, float reference_half_angle)
{
  return tan(max(half_angle, 0.0)) / max(tan(max(reference_half_angle, 1e-4)), 1e-4);
}

// The roughness-only cone half-angle: the Falcom-matched mip angle scaled by Cone Aperture Scale, with no Cone Min
// Aperture floor. The min aperture exists to hide voxel noise, but the world cache stores screen-detail colour and that
// floor would blur it by about 6x at 15 m, so the cache's colour lod reads this one.
float WrvReflectionRoughnessHalfAngle(float tuned_roughness)
{
  return min(
      max(WrvFalcomConeHalfAngle(tuned_roughness, max(refl_miss.z, 1.0), max(refl_miss.w, 1.0), 0.0,
                                 WRV_REFLECTION_PI * 0.5)
              * max(refl_rough.w, 0.01),
          0.0),
      WRV_REFLECTION_PI * 0.5);
}

// The effective cone half-angle for one guide roughness: the roughness-only angle floored by Cone Min Aperture. The cone
// march and the M3.2 screen-space ray both read this one expression, so their blur cannot diverge. `1.0` as the tuned
// roughness is the widest the game's own cube can blur, i.e. alpha 1.
float WrvReflectionHalfAngle(float tuned_roughness)
{
  return min(max(WrvReflectionRoughnessHalfAngle(tuned_roughness), refl_trace.x), WRV_REFLECTION_PI * 0.5);
}

// Karis weight: a brightness-weighted tap weight that keeps a single bright texel from dominating a wide filter, which is
// what a noisy trace and a rough surface produce. The DNSR spatial/blur passes and the Simple resolve all use this one
// expression so their firefly rejection cannot diverge.
float WrvKarisWeight(float3 radiance)
{
  return 1.0 / (1.0 + max(dot(max(radiance, 0.0), float3(0.2126, 0.7152, 0.0722)), 0.0));
}

// Standard D3D TextureCube texel -> direction mapping for the reflection world cache, face order +X, -X, +Y, -Y, +Z, -Z.
// `uv` is the texel centre in 0..1 on that face. A cube lookup of the returned direction therefore lands on the texel the
// capture wrote for it, so the cache only needs this forward mapping (TextureCube performs the inverse).
float3 WrvCubeTexelDirection(uint face, float2 uv)
{
  const float u = uv.x * 2.0 - 1.0;
  const float v = uv.y * 2.0 - 1.0;
  float3 direction;
  if (face == 0u) {
    direction = float3(1.0, -v, -u);
  } else if (face == 1u) {
    direction = float3(-1.0, -v, u);
  } else if (face == 2u) {
    direction = float3(u, 1.0, v);
  } else if (face == 3u) {
    direction = float3(u, -1.0, -v);
  } else if (face == 4u) {
    direction = float3(u, -v, 1.0);
  } else {
    direction = float3(-u, -v, -1.0);
  }
  return normalize(direction);
}

// The exact inverse of WrvCubeTexelDirection: the major axis selects the face and the same u/v conventions give the face's
// texel, clamped to `size - 1`. A texel centre reconstructed from its WrvCubeTexelDirection direction lands on that texel
// again, so the world-cache reprojection moves a cached position to the texel the capture would have written for it. `dir`
// must be a finite nonzero direction: its largest component is then at least 1/sqrt(3), so no division is unbounded.
void WrvCubeDirectionToTexel(float3 dir, uint size, out uint face, out uint2 texel)
{
  const float3 magnitude = abs(dir);
  float u = 0.0;
  float v = 0.0;
  if (magnitude.x >= magnitude.y && magnitude.x >= magnitude.z) {
    face = dir.x >= 0.0 ? 0u : 1u;
    u = -dir.z / dir.x;
    v = -dir.y / dir.x * sign(dir.x);
  } else if (magnitude.y >= magnitude.z) {
    face = dir.y >= 0.0 ? 2u : 3u;
    u = dir.x / dir.y * sign(dir.y);
    v = dir.z / dir.y;
  } else {
    face = dir.z >= 0.0 ? 4u : 5u;
    u = dir.x / dir.z;
    v = -dir.y / dir.z * sign(dir.z);
  }
  const uint2 last_texel = size > 0u ? uint2(size - 1u, size - 1u) : uint2(0u, 0u);
  texel = min((uint2)floor((float2(u, v) * 0.5 + 0.5) * (float)size), last_texel);
}

#endif  // WRV_REFLECTION_COMMON_HLSLI
