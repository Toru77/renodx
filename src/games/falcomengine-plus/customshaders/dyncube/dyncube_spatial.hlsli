#ifndef __DYNCUBE_SPATIAL_HLSLI__
#define __DYNCUBE_SPATIAL_HLSLI__

// Dynamic Cubemap spatial parallax: Box-Projected Cubemap Environment Mapping
// (BPCEM) using the persistent world-space AABB (dyncube_worldbox_bounds, t54)
// and the exact capture camera origin (dyncube_cam[readSet], t55).
// Loop-free single-return form so FXC compiles cleanly inside the large Kai
// lighting shaders without optimizer stack overflow.
float3 DynCubeSpatialCorrectDir(
    StructuredBuffer<float4> worldBoxBounds,
    Texture2D<float4> captureCamTex,
    float3 surfacePosWS, float3 fallbackCamPosWS, float3 R)
{
  float3 result = R;
  // FXC overflows its optimizer stack on `dynCube_enabled < 0.5f` here;
  // subtracting 0.5f preserves that comparison.
  const bool earlyOut = shader_injection_data.dynCube_enabled - 0.5f < 0.0f
      || shader_injection_data.dynCube_force_vanilla > 0.5f
      || shader_injection_data.dynCube_spatial_parallax < 0.5f
      || shader_injection_data.dynCube_spatial_strength <= 1e-4f;
  if (!earlyOut) {
    const float4 bMin = worldBoxBounds[0];
    const float4 bMax = worldBoxBounds[1];
    const bool boxValid = bMin.w > 0.5f
        && all(isfinite(bMin.xyz))
        && all(isfinite(bMax.xyz))
        && all(bMax.xyz > bMin.xyz);
    if (boxValid) {
      const float4 camCap = captureCamTex.Load(int3(0, 0, 0));
      const float3 probeOrigin = (camCap.w > 0.5f && all(isfinite(camCap.xyz)))
          ? camCap.xyz
          : fallbackCamPosWS;
      // Falcom passes R = reflect(+V, N) = -R_physical to DynCubeSampleDynamic.
      const float3 physR = -normalize(R);
      const float3 safeR = float3(
          abs(physR.x) < 1e-5 ? ((physR.x >= 0.0) ? 1e-5 : -1e-5) : physR.x,
          abs(physR.y) < 1e-5 ? ((physR.y >= 0.0) ? 1e-5 : -1e-5) : physR.y,
          abs(physR.z) < 1e-5 ? ((physR.z >= 0.0) ? 1e-5 : -1e-5) : physR.z);
      const float3 invR = 1.0 / safeR;
      const float3 t1 = (bMax.xyz - surfacePosWS) * invR;
      const float3 t2 = (bMin.xyz - surfacePosWS) * invR;
      const float3 tFar = max(t1, t2);
      const float tHit = min(min(tFar.x, tFar.y), tFar.z);
      const float3 boxHalf = 0.5 * (bMax.xyz - bMin.xyz);
      const float fadeMargin = clamp(min(min(boxHalf.x, boxHalf.y), boxHalf.z) * 0.25, 0.5, 4.0);
      const float3 insideDist = min(surfacePosWS - bMin.xyz, bMax.xyz - surfacePosWS);
      const float minInside = min(min(insideDist.x, insideDist.y), insideDist.z);
      const float edgeFade = saturate(minInside / fadeMargin);
      if (edgeFade > 0.0) {
        const float3 hitPosWS = surfacePosWS + physR * tHit;
        const float3 toHit = hitPosWS - probeOrigin;
        const float hitLen = length(toHit);
        if (hitLen > 1e-5) {
          const float3 hitDirWS = toHit / hitLen;
          result = normalize(lerp(R, -hitDirWS, saturate(shader_injection_data.dynCube_spatial_strength) * edgeFade));
        }
      }
    }
  }
  return result;
}

#endif // __DYNCUBE_SPATIAL_HLSLI__
