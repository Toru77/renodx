// WRV M3.1 reflection maths shared by the reflection guide, the specular cone and the resolve.
//
// The games express gloss as an environment-cube mip fraction r = saturate(roughness * pixel scale). A face of N texels
// covers 90 degrees, so mip m blurs by (pi/2) * 2^m / N. Mapping r' onto that mip and taking half of it makes the WRV
// cone blur equal the game's cube blur at Roughness Scale 1, Curve 1 and Mirror Threshold 0.
//
// CPU mirror of the cbuffer: WrvReflectionCb in wrv_types.hpp. Keep every row in lockstep.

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
  float4 refl_trace;   // x min aperture (radians), y max distance (m)
  float4 refl_apply;   // x surfaces, y crystal, z planar mirrors, w reserved water
  float4 refl_fallback; // x rough fallback start, y rough fallback width
};

static const float WRV_REFLECTION_PI = 3.14159265358979323846;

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

#endif  // WRV_REFLECTION_COMMON_HLSLI
