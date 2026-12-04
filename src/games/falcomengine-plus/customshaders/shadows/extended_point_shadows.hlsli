#ifndef SRC_GAMES_FALCOMENGINE_PLUS_SHADOWS_EXTENDED_POINT_SHADOWS_HLSLI_
#define SRC_GAMES_FALCOMENGINE_PLUS_SHADOWS_EXTENDED_POINT_SHADOWS_HLSLI_

// Extended Shadows M2: point-light visibility from the raster cube shadow maps (extended_shadows_diag.hpp).
// The lighting shader declares the cube resources at its own registers (LIGHTING_CUBE_LIGHTS_REGISTER and
// LIGHTING_CUBE_DEPTH_REGISTER) and passes them in; nothing here declares a register.

#include "../../shared.h"

// Mirrors CubeLightConstants (cbuffer CubeLights in CUBE_SHADER_SOURCE), 272 bytes.
struct FalcomCubeShadowLights
{
  float4 position_radius[8];  // xyz light position, w far plane (the radius at assignment); w = 0: slot inactive
  float4 depth[8];            // x A, y B (stored depth = A + B / major-axis distance), z near plane, w match distance squared
  uint4 preview;              // panel preview selector; not read here
};

// Point Shadow Debug View 2: colours of light slots 0..7.
static const float3 kFalcomCubeSlotColors[8] = {
  float3(1.0, 0.0, 0.0), float3(0.0, 1.0, 0.0), float3(0.0, 0.0, 1.0), float3(1.0, 1.0, 0.0),
  float3(1.0, 0.0, 1.0), float3(0.0, 1.0, 1.0), float3(1.0, 0.5, 0.0), float3(1.0, 1.0, 1.0)
};

// Mirrors FaceCoordinates in CUBE_SHADER_SOURCE: D3D cube-map (sc, tc, ma) of a direction from the light for faces
// +X, -X, +Y, -Y, +Z, -Z. The fan-out shader rasterizes clip (sc, -tc, A * ma + B, ma) into slice slot * 6 + face over a
// full-face viewport, so a texel's uv is (0.5 + 0.5 * sc / ma, 0.5 + 0.5 * tc / ma). Change both together.
float3 FalcomCubeFaceCoordinates(float3 direction, uint face)
{
  switch (face)
  {
    case 0u: return float3(-direction.z, -direction.y, direction.x);
    case 1u: return float3(direction.z, -direction.y, -direction.x);
    case 2u: return float3(direction.x, direction.z, direction.y);
    case 3u: return float3(direction.x, -direction.z, -direction.y);
    case 4u: return float3(direction.x, -direction.y, direction.z);
    default: return float3(-direction.x, -direction.y, -direction.z);
  }
}

// Visibility (1 = lit) of the point light at lightPos at a receiver, when that light owns a cube slot.
// Lights are matched to slots by position within the host's own keep distance (depth.w), not by record index: the
// slots come from a lamp-buffer readback every few frames and the record order can change in between.
// Returns 1 when nothing is bound or the light has no slot; a receiver outside the slot's near/far range is lit.
// debugAccum (start at float4(0, 0, 0, 1)): rgb sums the colours of the matched slots, a keeps the lowest visibility.
float FalcomExtPointShadow(float3 lightPos, float3 worldPos, float3 normal, FalcomCubeShadowLights lights,
                           Texture2DArray<float> cubeDepth, SamplerState gatherSampler, inout float4 debugAccum)
{
  if (shader_injection_data.ext_point_shadow_bound < 0.5f) return 1.0;
  int slot = -1;
  [unroll]
  for (int index = 7; index >= 0; --index)
  {
    const float3 offset = lights.position_radius[index].xyz - lightPos;
    if (lights.position_radius[index].w > 0.0 && dot(offset, offset) <= lights.depth[index].w) slot = index;
  }
  if (slot < 0) return 1.0;

  const float4 light = lights.position_radius[slot];
  const float4 depth = lights.depth[slot];
  uint width, height, slices;
  cubeDepth.GetDimensions(width, height, slices);
  const float resolution = (float)width;
  const float3 fromLight = worldPos - light.xyz;
  // A face covers [-major, major] over `resolution` texels, so one texel spans 2 * major / resolution world units here.
  const float texelWorld = 2.0 * max(abs(fromLight.x), max(abs(fromLight.y), abs(fromLight.z))) / resolution;
  const float softness = max(shader_injection_data.ext_point_shadow_softness, 0.0);
  const float biasTexels = max(shader_injection_data.ext_point_shadow_bias, 0.0);
  // The normal offset grows with the filter spacing so the outer taps also clear the receiver's own surface.
  const float3 direction = fromLight + normal * (texelWorld * biasTexels * (1.0 + softness));
  const float3 absDirection = abs(direction);
  uint face;
  if (absDirection.x >= absDirection.y && absDirection.x >= absDirection.z)
  {
    face = direction.x >= 0.0 ? 0u : 1u;
  }
  else if (absDirection.y >= absDirection.z)
  {
    face = direction.y >= 0.0 ? 2u : 3u;
  }
  else
  {
    face = direction.z >= 0.0 ? 4u : 5u;
  }
  const float3 faceCoordinates = FalcomCubeFaceCoordinates(direction, face);
  const float major = faceCoordinates.z;

  float visibility = 1.0;
  if (major > depth.z && major < light.w)
  {
    // The receiver's depth in the fan-out encoding, moved one bias step toward the light.
    const float receiverDepth = depth.x + depth.y / max(major - texelWorld * biasTexels, depth.z);
    const float2 texelPosition = (faceCoordinates.xy / major * 0.5 + 0.5) * resolution - 0.5;
    const float slice = (float)((uint)slot * 6u + face);
    const int radius = softness > 0.0 ? 1 : 0;
    float lit = 0.0;
    [loop]
    for (int y = -radius; y <= radius; ++y)
    {
      [loop]
      for (int x = -radius; x <= radius; ++x)
      {
        // Clamped so the 2x2 footprint stays on this face: texels of the neighbouring faces are not adjacent in the array.
        const float2 tap = clamp(texelPosition + float2(x, y) * softness, 0.0, resolution - 1.001);
        const float4 texels = cubeDepth.GatherRed(gatherSampler, float3((floor(tap) + 1.0) / resolution, slice));
        // LESS_EQUAL: a stored depth at or behind the receiver lets the light through.
        const float4 passes = step(receiverDepth, texels);
        const float2 weight = frac(tap);
        // Gather order: w (left, top), z (right, top), x (left, bottom), y (right, bottom).
        lit += lerp(lerp(passes.w, passes.z, weight.x), lerp(passes.x, passes.y, weight.x), weight.y);
      }
    }
    const float tapCount = (float)((2 * radius + 1) * (2 * radius + 1));
    visibility = lerp(1.0, lit / tapCount, saturate(shader_injection_data.ext_point_shadow_strength));
  }
  debugAccum.rgb += kFalcomCubeSlotColors[slot] * 0.5;
  debugAccum.a = min(debugAccum.a, visibility);
  return visibility;
}

// Point Shadow Debug View colour from the term FalcomExtPointShadow accumulated (1 = Shadow Mask, 2 = Light Slots).
float3 FalcomExtPointShadowDebugColor(float4 debugAccum)
{
  if (shader_injection_data.ext_point_shadow_debug < 1.5f)
  {
    return any(debugAccum.rgb > 0.0) ? debugAccum.aaa : float3(0.02, 0.03, 0.10);
  }
  return saturate(debugAccum.rgb);
}

#endif  // SRC_GAMES_FALCOMENGINE_PLUS_SHADOWS_EXTENDED_POINT_SHADOWS_HLSLI_
