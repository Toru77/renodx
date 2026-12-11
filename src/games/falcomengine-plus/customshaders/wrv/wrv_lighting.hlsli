// WRV M2 consumer maths shared by Kai's two screen-space lighting passes: the main deferred pass
// (games/kai/lighting/lighting_0x430ED091) and the reflective-surface pass that relights the pixels the main pass leaves
// alone (games/kai/lighting/lighting2_0xDC173E86). Both read the add-on's t53 macro AO and t51 diffuse GI.
// Included after shared.h and the scene cbuffer (shader_injection_data, viewInv_g, resolutionScaling_g).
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

#endif
