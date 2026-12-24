#ifndef __DYNCUBE_SPATIAL_HLSLI__
#define __DYNCUBE_SPATIAL_HLSLI__

// Dynamic Cubemap Tier 1 spatial parallax: raymarch the reflected ray against the
// captured world-position cubemap and return the hit direction. Falls back to R
// unchanged on early-out, miss or thickness rejection.
// Single-return flat form: FXC's optimizer overflows its stack when deeper
// control flow is inlined into the large Kai lighting shaders. The early-out
// uses a zero step count so both loops are skipped and R is returned unchanged.
float3 DynCubeSpatialCorrectDir(
    TextureCube<float4> histPosTex, SamplerState pointSampler,
    float3 surfacePosWS, float3 camPosWS, float3 R)
{
  float3 result = R;
  // FXC overflows its optimizer stack on `dynCube_enabled < 0.5f` here;
  // subtracting 0.5f preserves that comparison.
  const bool earlyOut = shader_injection_data.dynCube_enabled - 0.5f < 0.0f
      || shader_injection_data.dynCube_force_vanilla > 0.5f
      || shader_injection_data.dynCube_spatial_parallax < 0.5f
      || shader_injection_data.dynCube_spatial_strength <= 1e-4f;
  const float flip = (shader_injection_data.dynCube_lookup_direction_flip > 0.5f) ? -1.0 : 1.0;
  // Falcom passes R = reflect(+V, N) = -R_physical to DynCubeSampleDynamic, which
  // samples with (1,-1,-1)*R == (-1,1,1)*R_physical. March along physR = -R, look up
  // histPosTex with (-1,1,1)*dirWS, and return -hitDirWS to match DynCubeSampleDynamic.
  const float3 physR = -normalize(R);
  const float3 lookupMul = float3(-1.0, 1.0, 1.0) * flip;
  const int steps = earlyOut ? 0 : clamp((int)round(shader_injection_data.dynCube_spatial_steps), 4, 32);
  const float maxDist = max(shader_injection_data.dynCube_spatial_max_dist, 1.0);
  const float thickness = max(shader_injection_data.dynCube_spatial_thickness, 0.1);
  const float strength = saturate(shader_injection_data.dynCube_spatial_strength);
  const float3 rayOrigin = surfacePosWS + physR * 0.15;

  const float maxThickness = thickness * 1.25;
  bool hitFound = false;
  float lo = 0.0;
  float hi = 0.0;
  float hitDelta = 0.0;
  float3 hitDirWS = physR;
  float tPrev = 0.0;
  for (int i = 0; i < steps && !hitFound; ++i) {
    const float u = ((float)i + 0.5) / (float)steps;
    const float t = maxDist * u * u;
    const float3 Q = rayOrigin + physR * t;
    const float3 toQ = Q - camPosWS;
    const float rayDist = length(toQ);
    const float3 dirWS = toQ / max(rayDist, 1e-5);
    const float4 hp = histPosTex.SampleLevel(pointSampler, lookupMul * dirWS, 0);
    const float3 surfPosWS = hp.xyz * 1000.0;
    const float delta = rayDist - length(surfPosWS - camPosWS);
    hitFound = hp.a > 0.5 && delta > 0.0 && delta < maxThickness;
    lo = hitFound ? tPrev : lo;
    hi = hitFound ? t : hi;
    hitDelta = hitFound ? delta : hitDelta;
    hitDirWS = hitFound ? dirWS : hitDirWS;
    tPrev = t;
  }

  for (int j = 0; j < (hitFound ? 2 : 0); ++j) {
    const float mid = 0.5 * (lo + hi);
    const float3 Qm = rayOrigin + physR * mid;
    const float3 toQm = Qm - camPosWS;
    const float rayDistM = length(toQm);
    const float3 dirWSM = toQm / max(rayDistM, 1e-5);
    const float4 hpM = histPosTex.SampleLevel(pointSampler, lookupMul * dirWSM, 0);
    const float3 surfPosM = hpM.xyz * 1000.0;
    const float deltaM = rayDistM - length(surfPosM - camPosWS);
    const bool hitM = hpM.a > 0.5 && deltaM > 0.0 && deltaM < maxThickness;
    hi = hitM ? mid : hi;
    lo = hitM ? lo : mid;
    hitDelta = hitM ? deltaM : hitDelta;
    hitDirWS = hitM ? dirWSM : hitDirWS;
  }
  if (hitFound) {
    const float thickFade = saturate((maxThickness - hitDelta) / max(maxThickness - thickness * 0.5, 1e-4));
    result = normalize(lerp(R, -hitDirWS, strength * thickFade));
  }
  return result;
}

#endif // __DYNCUBE_SPATIAL_HLSLI__
