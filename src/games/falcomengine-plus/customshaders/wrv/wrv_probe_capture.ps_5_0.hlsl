// wrv_probe_capture.ps_5_0.hlsl - WRV reflection probe direct lit + depth capture.
//
// WrvProbeShadowGS / WrvProbeCameraGS / WrvProbeCameraUvGS rasterize one face of the target probe per instance into the
// matching array slice of the RGBA16F colour cube and D24_UNORM_S8_UINT depth cube. Each pixel outputs direct sun +
// room-matched cb_scene SH ambient (falling back to hemisphere ambient when cb_scene is unavailable) at alpha 0.5
// premultiplied so screen-lit refinement can blend toward alpha 1.0, and records the nearest surface's radial distance
// and normal into g_wrv_probe via InterlockedMin so the depth/normal cube stays synchronized with the colour cube.
//
// Inputs: the GS attributes (face, world position, normal, uv, has_uv), t0/s0 the draw's albedo texture and sampler,
// u1 the target probe's six R32_UINT faces, b0 cb_scene (sceneShadowColor_g, lightProbe_g, mapColor_g), b9 WrvProbe
// (range, resolution, target), b11 WrvClipmap (sun dir/color).

#include "wrv_common.hlsli"
#include "wrv_reflection_probe.hlsli"

Texture2D<float4> g_albedo : register(t0);
Texture2D<float4> g_albedo_overlay : register(t1);
SamplerState g_albedo_sampler : register(s0);
StructuredBuffer<WrvCachedLamp> g_wrv_lamps : register(t3);

// The UAV sits at u1: a pixel shader's u0 shares the register namespace with its render-target output.
RWTexture2DArray<uint> g_wrv_probe : register(u1);

cbuffer cb_scene_probe : register(b0)
{
  float3 sceneShadowColor_g : packoffset(c27);
  float fogNearDistance_g : packoffset(c29.z);
  float fogFadeRangeInv_g : packoffset(c29.w);
  float3 fogColor_g : packoffset(c30);
  float fogIntensity_g : packoffset(c30.w);
  float fogHeight_g : packoffset(c31);
  float fogHeightRangeInv_g : packoffset(c31.y);
  float fogExp_g : packoffset(c32);
  float4 lightProbe_g[9] : packoffset(c37);
  float4 mapColor_g : packoffset(c47);
};

struct WrvProbeOutput
{
  float4 position : SV_Position;
  nointerpolation uint face : TEXCOORD0;
  float3 world : TEXCOORD1;
  float3 normal : TEXCOORD2;
  float4 uv : TEXCOORD3;
  nointerpolation float has_uv : TEXCOORD4;
  uint rt_index : SV_RenderTargetArrayIndex;
};

float4 main(WrvProbeOutput input) : SV_Target0
{
  const uint resolution = (uint)round(wrv_probe_params.y);
  const float range = wrv_probe_params.x;
  const int2 pixel = (int2)floor(input.position.xy);
  if (resolution == 0u || pixel.x < 0 || pixel.y < 0 || pixel.x >= (int)resolution || pixel.y >= (int)resolution) {
    discard;
  }
  if (input.face >= kWrvProbeFaceCount) discard;

  const float4 centre = wrv_probe_params.z >= 0.5 ? wrv_probe_back_centre : wrv_probe_front_centre;
  const float distance = length(input.world - centre.xyz);
  if (!(distance <= range)) discard;
  // Keep untextured shadow-pass captures to near/mid range (<= 64 m) for behind-camera rooms and walls so distant
  // shadow-only proxy boxes (e.g. far islands/landmarks) do not create ghost rectangles in open sky.
  if (input.has_uv < 0.5 && distance > 64.0) discard;

  const float2 sample_uv0 = float2(input.uv.x, 1.0 - input.uv.y);
  const float2 uv0_dx = ddx(sample_uv0);
  const float2 uv0_dy = ddy(sample_uv0);
  const float2 sample_uv1 = float2(input.uv.z, 1.0 - input.uv.w);
  const float2 uv1_dx = ddx(sample_uv1);
  const float2 uv1_dy = ddy(sample_uv1);
  float3 albedo = float3(0.45, 0.45, 0.45);
  if (input.has_uv > 0.5) {
    const float4 tex = g_albedo.SampleGrad(g_albedo_sampler, sample_uv0, uv0_dx, uv0_dy);
    // Falcom opaque diffuse textures pack material masks/roughness in t0.a (often 0 on matte
    // banners and walls), so do not alpha-discard here. t0 is UNORM sRGB-encoded.
    albedo = all(isfinite(tex.rgb)) ? pow(max(tex.rgb, 0.0), 2.2) : albedo;
    uint w1 = 0u;
    uint h1 = 0u;
    g_albedo_overlay.GetDimensions(w1, h1);
    if (w1 > 0u && h1 > 0u) {
      const float4 tex1 = g_albedo_overlay.SampleGrad(g_albedo_sampler, sample_uv1, uv1_dx, uv1_dy);
      if (all(isfinite(tex1))) {
        albedo = lerp(albedo, pow(max(tex1.rgb, 0.0), 2.2), saturate(tex1.a));
      }
    }
  }

  const float3 normal = normalize(input.normal);
  const float3 sh_raw = lightProbe_g[0].xyz + lightProbe_g[1].xyz * normal.x
      + lightProbe_g[2].xyz * normal.y + lightProbe_g[3].xyz * normal.z
      + lightProbe_g[4].xyz * (normal.z * normal.x) + lightProbe_g[5].xyz * (normal.y * normal.z)
      + lightProbe_g[6].xyz * (normal.y * normal.x) + lightProbe_g[7].xyz * (3.0 * normal.z * normal.z - 1.0)
      + lightProbe_g[8].xyz * (normal.x * normal.x - normal.y * normal.y);
  const bool sh_valid = all(isfinite(sh_raw))
      && dot(max(lightProbe_g[0].xyz, 0.0), float3(1.0, 1.0, 1.0)) > 1e-4;
  const float3 sun_color = all(isfinite(wrv_sun_color.rgb)) ? max(wrv_sun_color.rgb, 0.0) : float3(0.0, 0.0, 0.0);
  const float3 shadow_fill = all(isfinite(sceneShadowColor_g)) ? max(sceneShadowColor_g, 0.0) : float3(0.0, 0.0, 0.0);
  const float3 shadow_tint = min(float3(1.0, 1.0, 1.0), shadow_fill);
  const float fill_scale = isfinite(wrv_relight_scale.w) ? max(wrv_relight_scale.w, 0.0) : 1.0;
  const float3 shadow_side_fill = sun_color * shadow_tint * fill_scale;
  const float3 hemi_fallback = lerp(float3(0.14, 0.13, 0.12), float3(0.36, 0.40, 0.48), normal.y * 0.5 + 0.5);
  const float3 ambient = sh_valid ? max(max(sh_raw, 0.0) + shadow_side_fill, hemi_fallback * 0.75) : hemi_fallback;

  const float sun_len_sq = dot(wrv_sun_dir.xyz, wrv_sun_dir.xyz);
  const float ndl = sun_len_sq > 1e-6 ? saturate(dot(normal, wrv_sun_dir.xyz * rsqrt(sun_len_sq))) : 0.0;
  const float3 direct_sun = sun_color * (1.0 - shadow_tint) * ndl * (sh_valid ? 0.35 : 1.0);
  float3 lamps = 0.0;
  const float lamp_scale = isfinite(wrv_relight_scale.y) ? max(wrv_relight_scale.y, 0.0) : 0.0;
  const uint lamp_count = min(wrv_lamp_count, 256u);
  if (lamp_scale > 0.0 && lamp_count > 0u) {
    for (uint i = 0u; i < lamp_count; ++i) {
      const WrvCachedLamp lamp = g_wrv_lamps[i];
      const float radius = lamp.pos_radius.w;
      if (!isfinite(radius) || radius <= 0.0) continue;
      const float3 to_lamp = lamp.pos_radius.xyz - input.world;
      const float dist_sq = dot(to_lamp, to_lamp);
      if (!isfinite(dist_sq) || dist_sq >= radius * radius) continue;
      const float distance_to_lamp = sqrt(dist_sq);
      const float3 lamp_dir = to_lamp / max(distance_to_lamp, 1e-5);
      const float radius_inv = (isfinite(lamp.params.y) && lamp.params.y > 0.0) ? lamp.params.y : rcp(max(radius, 1e-5));
      const float attenuation = max(0.0, 1.0 - pow(abs(distance_to_lamp * radius_inv), max(lamp.color_attenuation.w, 1e-4)));
      float cone = 1.0;
      if (isfinite(lamp.spot_dir_angle.w) && lamp.spot_dir_angle.w > 0.0) {
        const float off_axis = 1.0 - max(0.0, dot(lamp_dir, lamp.spot_dir_angle.xyz));
        cone = max(0.0, 1.0 - pow(max(0.0, off_axis * lamp.spot_dir_angle.w), max(lamp.params.x, 1e-4)));
      }
      const float3 contrib = lamp.color_attenuation.rgb * (attenuation * cone) * max(lamp.params.z, dot(normal, lamp_dir));
      if (all(isfinite(contrib))) {
        lamps += contrib;
      }
    }
    lamps *= lamp_scale;
  }

  const float3 map_tint = (all(isfinite(mapColor_g.rgb)) && any(mapColor_g.rgb > 0.0))
      ? clamp(mapColor_g.rgb, 0.0, 2.0)
      : float3(1.0, 1.0, 1.0);
  const float brightness = clamp(isfinite(wrv_probe_back_centre.w) ? wrv_probe_back_centre.w : 1.0, 0.25, 3.0);
  float3 lit = max(albedo * (direct_sun + ambient + lamps) * map_tint * brightness, 0.0);
  if (isfinite(fogNearDistance_g) && isfinite(fogFadeRangeInv_g) && fogFadeRangeInv_g > 0.0
      && isfinite(fogIntensity_g) && fogIntensity_g > 0.0 && all(isfinite(fogColor_g))) {
    const float fog_dist = saturate((distance - fogNearDistance_g) * fogFadeRangeInv_g);
    const float fog_exp = (isfinite(fogExp_g) && fogExp_g > 0.0) ? fogExp_g : 1.0;
    float fog_factor = 1.0 - pow(max(1.0 - fog_dist, 1e-6), fog_exp);
    if (isfinite(fogHeightRangeInv_g) && abs(fogHeightRangeInv_g) > 1e-6) {
      fog_factor *= 1.0 - saturate((input.world.y - fogHeight_g) * fogHeightRangeInv_g);
    }
    fog_factor = saturate(fog_factor * fogIntensity_g);
    lit = lerp(lit, max(fogColor_g, 0.0), fog_factor);
  }
  lit = WrvClampFp16(lit);

  InterlockedMin(g_wrv_probe[uint3((uint2)pixel, input.face)], WrvProbePack(distance, range, normal));
  if (input.has_uv > 0.5) {
    return float4(lit * 0.5, 0.5);
  }
  return float4(lit * 0.25, 0.25);
}
