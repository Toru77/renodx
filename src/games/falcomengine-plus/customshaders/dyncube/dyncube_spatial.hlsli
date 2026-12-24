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
    float3 surfacePosWS, float3 camPosWS, float3 R, out bool outHit)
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
  const float3 rayOrigin = surfacePosWS + physR * 0.25;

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
  outHit = hitFound;
  return result;
}

// Dynamic Cubemap Tier 2: multi-probe spatial ring. Re-traces the reflected ray
// against up to four world-anchored probe snapshots, preferring the probes
// nearest the shaded surface. Hits blend their probe colour into dynCol; misses
// leave it unchanged. Flat zero-iteration early-out avoids FXC optimizer stack
// overflow in the large Kai lighting shaders.
void DynCubeSpatialResolveMultiProbe(
    TextureCubeArray<float4> probeColorArray,
    TextureCubeArray<float4> probePosArray,
    StructuredBuffer<float4> probeOrigins,
    SamplerState cubeSampler, SamplerState pointSampler,
    float3 surfacePosWS, float3 R, float sampleMip,
    inout float3 dynCol, bool liveHit, out bool outProbeHit)
{
  outProbeHit = false;
  const bool earlyOut = liveHit
      || shader_injection_data.dynCube_enabled - 0.5f < 0.0f
      || shader_injection_data.dynCube_force_vanilla > 0.5f
      || shader_injection_data.dynCube_spatial_parallax < 0.5f
      || shader_injection_data.dynCube_multiprobe_enabled < 0.5f
      || shader_injection_data.dynCube_multiprobe_blend <= 1e-4f;
  const float flip = (shader_injection_data.dynCube_lookup_direction_flip > 0.5f) ? -1.0 : 1.0;
  const float3 physR = -normalize(R);
  const float3 lookupMul = float3(-1.0, 1.0, 1.0) * flip;
  const int probeSlots = earlyOut ? 0 : 4;
  const int maxProbes = earlyOut ? 0 : clamp((int)round(shader_injection_data.dynCube_multiprobe_count), 1, 4);
  const int steps = earlyOut ? 0 : clamp((int)round(shader_injection_data.dynCube_spatial_steps), 4, 32);
  const float maxDist = max(shader_injection_data.dynCube_spatial_max_dist, 1.0);
  const float thickness = max(shader_injection_data.dynCube_spatial_thickness, 0.1);
  const float maxThickness = thickness * 1.25;
  const float blend = saturate(shader_injection_data.dynCube_multiprobe_blend);

  bool anyHit = false;
  float bestProbeDist = 1e20;
  int bestProbe = 0;
  float bestThickFade = 0.0;
  float3 bestHitDirWS = physR;

  for (int p = 0; p < probeSlots; ++p) {
    const float4 origin = probeOrigins.Load(p);
    const float3 originPos = origin.xyz;
    const float probeDist = length(surfacePosWS - originPos);
    int rank = 0;
    for (int q = 0; q < 4; ++q) {
      const float4 other = probeOrigins.Load(q);
      const float otherDist = length(surfacePosWS - other.xyz);
      const bool closer = other.w > 0.5f
          && (otherDist < probeDist || (otherDist == probeDist && q < p));
      rank += (closer ? 1 : 0);
    }
    const bool checked = origin.w > 0.5f && rank < maxProbes;
    bool hitFound = false;
    float lo = 0.0;
    float hi = 0.0;
    float hitDelta = 0.0;
    float3 hitDirWS = physR;
    float tPrev = 0.0;
    for (int i = 0; i < (checked ? steps : 0) && !hitFound; ++i) {
      const float u = ((float)i + 0.5) / (float)steps;
      const float t = maxDist * u * u;
      const float3 Q = surfacePosWS + physR * (0.25 + t);
      const float3 toQ = Q - originPos;
      const float rayDist = length(toQ);
      const float3 dirWS = toQ / max(rayDist, 1e-5);
      const float4 hp = probePosArray.SampleLevel(pointSampler, float4(lookupMul * dirWS, (float)p), 0);
      const float3 surfPosWS = hp.xyz * 1000.0;
      const float delta = rayDist - length(surfPosWS - originPos);
      hitFound = hp.a > 0.5 && delta > 0.0 && delta < maxThickness;
      lo = hitFound ? tPrev : lo;
      hi = hitFound ? t : hi;
      hitDelta = hitFound ? delta : hitDelta;
      hitDirWS = hitFound ? dirWS : hitDirWS;
      tPrev = t;
    }
    for (int j = 0; j < (hitFound ? 2 : 0); ++j) {
      const float mid = 0.5 * (lo + hi);
      const float3 Qm = surfacePosWS + physR * (0.25 + mid);
      const float3 toQm = Qm - originPos;
      const float rayDistM = length(toQm);
      const float3 dirWSM = toQm / max(rayDistM, 1e-5);
      const float4 hpM = probePosArray.SampleLevel(pointSampler, float4(lookupMul * dirWSM, (float)p), 0);
      const float3 surfPosM = hpM.xyz * 1000.0;
      const float deltaM = rayDistM - length(surfPosM - originPos);
      const bool hitM = hpM.a > 0.5 && deltaM > 0.0 && deltaM < maxThickness;
      hi = hitM ? mid : hi;
      lo = hitM ? lo : mid;
      hitDelta = hitM ? deltaM : hitDelta;
      hitDirWS = hitM ? dirWSM : hitDirWS;
    }
    if (hitFound && probeDist < bestProbeDist) {
      anyHit = true;
      bestProbeDist = probeDist;
      bestProbe = p;
      bestThickFade = saturate((maxThickness - hitDelta) / max(maxThickness - thickness * 0.5, 1e-4));
      bestHitDirWS = hitDirWS;
    }
  }
  if (anyHit) {
    float3 probeCol = probeColorArray.SampleLevel(cubeSampler, float4(lookupMul * bestHitDirWS, (float)bestProbe), sampleMip).rgb;
    if (shader_injection_data.dynCube_debug != 4.f) {
      const float hdrLum = dot(max(probeCol, 0.0), float3(0.2126, 0.7152, 0.0722));
      if (isfinite(hdrLum) && hdrLum > 1.0) {
        const float hdrKnee = 1.0;
        const float hdrRange = 1.0;
        const float hdrExcess = hdrLum - hdrKnee;
        const float compressedLum = hdrKnee + hdrExcess / (1.0 + hdrExcess / hdrRange);
        probeCol *= compressedLum / hdrLum;
      }
      probeCol *= clamp(shader_injection_data.dynCube_capture_boost, 0.0, 8.0);
    }
    dynCol = lerp(dynCol, probeCol, blend * bestThickFade);
  }
  outProbeHit = anyHit;
}

#endif // __DYNCUBE_SPATIAL_HLSLI__
