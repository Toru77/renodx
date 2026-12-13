// WRV consumer maths shared by the lighting shaders: macro AO and diffuse GI (Kai's two screen-space passes and the Sora
// passes) and the M3.1 specular reflection replacement (all five). Included after shared.h and the scene cbuffer
// (shader_injection_data, viewInv_g, resolutionScaling_g, samPoint_s).
#ifndef WRV_LIGHTING_HLSLI
#define WRV_LIGHTING_HLSLI

// Macro AO factor from t53: r is the denoised world AO and g the sky visibility. Foliage Exclusion keeps marked leaf
// pixels at Foliage AO Value of the world term (the host writes 1 while it is Off). Hybrid lowers the game's term with
// min and Unified replaces it; the callers differ only in which channels they write.
float WrvMacroAoFactor(float2 ao_sky, bool is_foliage_pixel) {
  float ao = pow(saturate(ao_sky.x), shader_injection_data.wrv_ao_strength);
  ao *= lerp(1.0, saturate(ao_sky.y), saturate(shader_injection_data.wrv_ao_sky_weight) * 0.5);
  if (is_foliage_pixel) {
    ao = lerp(1.0, ao, saturate(shader_injection_data.wrv_ao_foliage_value));
  }
  return ao;
}

// Diffuse GI: replaces part of the SH probe ambient with the world-traced bounce inside the clipmap reach, then fades
// back to the probe so distant surfaces keep their ambient. Returns the share of the scene shadow fill that survives,
// because the bounce already carries the shadow-side term. Dynamic resolution leaves the probe untouched since the SVGF
// output is neutral then. The replaced share is what the GI trace itself hit, so it no longer follows the AO aperture.
float WrvDiffuseGi(inout float3 ambient, float3 world_pos, float2 pixel, Texture2D<float4> gi_tex) {
  if (shader_injection_data.wrv_gi_bound < 0.5f || any(resolutionScaling_g != float2(1.0, 1.0))) return 1.0;
  uint width, height;
  gi_tex.GetDimensions(width, height);
  if (width == 0u || height == 0u) return 1.0;
  const float4 giSample = gi_tex.Load(int3(min((uint2)pixel, uint2(width, height) - 1u), 0));
  const float3 gi = giSample.rgb * shader_injection_data.wrv_gi_intensity;
  const float3 camPos = float3(viewInv_g._m30, viewInv_g._m31, viewInv_g._m32);
  const float2 deltaXZ = world_pos.xz - camPos.xz;
  const float deltaY = abs(world_pos.y - camPos.y);
  const float reach = max(shader_injection_data.wrv_max_reach_m, 1e-3);
  const float distNorm = max(length(deltaXZ) / reach, deltaY / (reach * 0.43));
  const float fade = 1.0 - smoothstep(0.45, 0.95, distNorm);
  const float coverage = saturate(giSample.a);
  ambient = ambient * lerp(1.0, 1.0 - shader_injection_data.wrv_probe_replace * coverage, fade) + gi * fade;
  return 1.0 - saturate(shader_injection_data.wrv_fill_replace * coverage * fade);
}

// M3.1 specular reflections: replace the value the game's cube/DynCube path produced with the traced result where the
// guide has coverage, before the game's own post-sample shaping. The bound flag keeps Off bit-identical; the game's own
// CORTAO specular occlusion and post-sample shaping still run on the game sample the coverage leaves in place.
float3 WrvSpecularReflection(float3 game_sample, float2 uv, Texture2D<float4> spec_tex) {
  if (shader_injection_data.wrv_spec_bound < 0.5f) return game_sample;
  const float4 spec = spec_tex.SampleLevel(samPoint_s, uv, 0);
  return lerp(game_sample, spec.rgb * shader_injection_data.wrv_refl_intensity, saturate(spec.a));
}

// M3.14: the game scales every reflection sample by lerp(L^p, 1, k) with p = 10 - 9 * gloss, which was built for SDR
// environment cubes where L <= 1. WRV reflections are HDR (SSR and the M3.13 world cache carry scene colour), so L is
// clamped at 1 while they are bound; otherwise the weight runs away and breaks the game's auto exposure. With WRV
// unbound the dot is returned unchanged, keeping vanilla and DynCube-only paths bit-identical.
float WrvGameReflectionLuminance(float3 reflection) {
  const float luminance = dot(reflection, float3(0.298999995, 0.587000012, 0.114));
  return shader_injection_data.wrv_spec_bound >= 0.5f ? min(luminance, 1.0) : luminance;
}

// M3.2: WRV traces its own screen-space reflections, so the game's SSR layer must not be added on top of them. Returns the
// share of the game's SSR blend that survives at this pixel: 1 while wrv_spec_bound is 1 (WRV's screen-space pass is off,
// so the probe trace is the only source), and otherwise the part of the pixel t52 does not cover, so a WRV miss still shows
// the game's SSR.
float WrvGameSsrWeight(float2 uv, Texture2D<float4> spec_tex) {
  if (shader_injection_data.wrv_spec_bound < 1.5f) return 1.0f;
  return 1.0f - saturate(spec_tex.SampleLevel(samPoint_s, uv, 0).a);
}

#endif
