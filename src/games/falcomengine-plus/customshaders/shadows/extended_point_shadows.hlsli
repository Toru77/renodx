#ifndef SRC_GAMES_FALCOMENGINE_PLUS_SHADOWS_EXTENDED_POINT_SHADOWS_HLSLI_
#define SRC_GAMES_FALCOMENGINE_PLUS_SHADOWS_EXTENDED_POINT_SHADOWS_HLSLI_

// Extended Shadows M2: point-light visibility from the raster cube shadow maps (extended_shadows_diag.hpp).
// The lighting shader declares the cube resources at its own registers (LIGHTING_CUBE_LIGHTS_REGISTER and
// LIGHTING_CUBE_DEPTH_REGISTER) and passes them in; nothing here declares a register.

#include "../../shared.h"

// Mirrors CubeLightConstants (cbuffer CubeLights in CUBE_SHADER_SOURCE), 288 bytes.
struct FalcomCubeShadowLights
{
  float4 position_radius[8];  // xyz light position, w far plane (the radius at assignment); w = 0: slot inactive
  float4 depth[8];            // x A, y B (stored depth = A + B / major-axis distance), z near plane, w match distance squared
  uint4 preview;              // panel preview selector; not read here
  float4 clearance;           // x Light Clearance (world units), y its square: receivers inside it are lit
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

// Cube face (0..5 = +X, -X, +Y, -Y, +Z, -Z) a direction from the light falls on: its major axis, as D3D cube addressing.
uint FalcomCubeMajorFace(float3 direction)
{
  const float3 absDirection = abs(direction);
  if (absDirection.x >= absDirection.y && absDirection.x >= absDirection.z) return direction.x >= 0.0 ? 0u : 1u;
  if (absDirection.y >= absDirection.z) return direction.y >= 0.0 ? 2u : 3u;
  return direction.z >= 0.0 ? 4u : 5u;
}

// Golden angle in radians: consecutive taps of a Vogel disk turn by it.
static const float kFalcomCubeGoldenAngle = 2.39996323;

// One filter tap on a cube slot: tap `tap` of `tapCount` on a Vogel disk of `radius` texels around texelPosition on face
// `face`, turned by `angle`. x = bilinear lit fraction of its 2x2 texels, y = summed light distance of the texels that
// block, z = how many of the four block. The receiver depth gets one more texel of bias per texel of offset (a 45-degree
// receiver slope), so wide taps do not shadow the receiver's own surface. With Cross-Face Filtering the tap moves across
// the face's plane in world units and is re-projected onto the face its direction then falls on; inside a face this is
// the same texel as the face-space offset.
float3 FalcomCubeShadowTap(Texture2DArray<float> cubeDepth, SamplerState gatherSampler, float3 direction, uint face,
                           float2 texelPosition, uint tap, uint tapCount, float angle, float radius, uint slot,
                           float resolution, float major, float texelWorld, float biasTexels, float4 depth)
{
  const float spiral = (float)tap * kFalcomCubeGoldenAngle + angle;
  const float2 offset = sqrt(((float)tap + 0.5) / (float)tapCount) * radius * float2(cos(spiral), sin(spiral));
  uint tapFace = face;
  float tapMajor = major;
  float2 tapPosition = texelPosition + offset;
  if (shader_injection_data.ext_point_shadow_cross_face >= 0.5f)
  {
    // One texel spans 2 * major / resolution world units on this face. FalcomCubeFaceCoordinates is a signed axis
    // permutation, so its transpose maps the face-space offset back to a world offset.
    const float3 faceOffset = float3(offset * (2.0 * major / resolution), 0.0);
    const float3 tapDirection = direction + float3(dot(FalcomCubeFaceCoordinates(float3(1.0, 0.0, 0.0), face), faceOffset),
                                                   dot(FalcomCubeFaceCoordinates(float3(0.0, 1.0, 0.0), face), faceOffset),
                                                   dot(FalcomCubeFaceCoordinates(float3(0.0, 0.0, 1.0), face), faceOffset));
    tapFace = FalcomCubeMajorFace(tapDirection);
    const float3 tapCoordinates = FalcomCubeFaceCoordinates(tapDirection, tapFace);
    tapMajor = tapCoordinates.z;
    tapPosition = (tapCoordinates.xy / tapMajor * 0.5 + 0.5) * resolution - 0.5;
  }
  // Clamped so the 2x2 footprint stays on the tap's face: texels of the neighbouring faces are not adjacent in the array.
  const float2 position = clamp(tapPosition, 0.0, resolution - 1.001);
  const float4 texels = cubeDepth.GatherRed(gatherSampler, float3((floor(position) + 1.0) / resolution, (float)(slot * 6u + tapFace)));
  const float receiverDepth = depth.x + depth.y / max(tapMajor - texelWorld * biasTexels * (1.0 + length(offset)), depth.z);
  // LESS_EQUAL: a stored depth at or behind the receiver lets the light through.
  const float4 passes = step(receiverDepth, texels);
  const float2 weight = frac(position);
  // Gather order: w (left, top), z (right, top), x (left, bottom), y (right, bottom).
  const float lit = lerp(lerp(passes.w, passes.z, weight.x), lerp(passes.x, passes.y, weight.x), weight.y);
  const float4 blocks = 1.0 - passes;
  // Stored depth = A + B / distance, so a blocking texel lies B / (stored - A) from the light (stored <= 1 < A).
  const float4 blockerDistance = depth.y / min(texels - depth.x, -1e-6);
  return float3(lit, dot(blocks, blockerDistance), dot(blocks, float4(1.0, 1.0, 1.0, 1.0)));
}

// Visibility (1 = lit) of the point light at lightPos at a receiver, when that light owns a cube slot.
// Lights are matched to slots by position within the host's own keep distance (depth.w), not by record index: the
// slots come from a lamp-buffer readback every few frames and the record order can change in between.
// Returns 1 when nothing is bound or the light has no slot; a receiver outside the slot's near/far range is lit.
// rotation in [0, 1) turns the filter disk per pixel (IS-FAST noise; 0.5 when none is bound). Softness Mode Fixed Radius
// filters over Blur Radius at the receiver; Contact Hardening (PCSS-lite) searches for blockers over Light Size at the
// receiver, filters over the penumbra their mean distance gives, and is lit when it finds none.
// debugAccum (start at float4(0, 0, 0, 1)): rgb sums the colours of the matched slots, a keeps the lowest visibility.
float FalcomExtPointShadow(float3 lightPos, float3 worldPos, float3 normal, float rotation, FalcomCubeShadowLights lights,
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
  const float biasTexels = max(shader_injection_data.ext_point_shadow_bias, 0.0);
  // The normal offset lifts the receiver one bias step off its own surface; each filter tap adds its own depth bias.
  const float3 direction = fromLight + normal * (texelWorld * biasTexels);
  const uint face = FalcomCubeMajorFace(direction);
  const float3 faceCoordinates = FalcomCubeFaceCoordinates(direction, face);
  const float major = faceCoordinates.z;

  float visibility = 1.0;
  // A receiver inside the Light Clearance sphere is part of the fixture and stays lit.
  if (major > depth.z && major < light.w && dot(fromLight, fromLight) > lights.clearance.y)
  {
    const float2 texelPosition = (faceCoordinates.xy / major * 0.5 + 0.5) * resolution - 0.5;
    // Filter radii stop at 1/32 of a face edge.
    const float maxRadius = resolution / 32.0;
    const uint sampleCount = (uint)clamp(floor(shader_injection_data.ext_point_shadow_sample_count + 0.5), 4.0, 32.0);
    const float angle = rotation * 6.28318531;
    bool blocked = true;
    float radius = min(max(shader_injection_data.ext_point_shadow_blur_radius, 0.0) / texelWorld, maxRadius);
    if (shader_injection_data.ext_point_shadow_soft_mode >= 0.5f)
    {
      // The search covers Light Size at the receiver: the reach of casters in the receiver-side half of the light path,
      // whose narrow penumbrae are what contact hardening is about.
      const float lightSize = max(shader_injection_data.ext_point_shadow_light_size, 0.0);
      const float searchRadius = min(lightSize / texelWorld, maxRadius);
      const bool searchWide = searchRadius >= 0.5;
      const uint searchCount = searchWide ? max(sampleCount / 2u, 4u) : 1u;
      float2 blockers = float2(0.0, 0.0);
      [loop]
      for (uint tap = 0u; tap < searchCount; ++tap)
      {
        blockers += FalcomCubeShadowTap(cubeDepth, gatherSampler, direction, face, texelPosition, tap, searchCount, angle,
                                        (searchWide ? searchRadius : 0.0), (uint)slot, resolution, major, texelWorld,
                                        biasTexels, depth).yz;
      }
      blocked = blockers.y > 0.0;
      // Similar triangles: a light of radius lightSize behind a blocker at distance d gives a penumbra of
      // lightSize * (receiver - d) / d at the receiver.
      const float blockerDistance = blockers.x / max(blockers.y, 1.0);
      radius = min(lightSize * max(major - blockerDistance, 0.0) / max(blockerDistance, depth.z) / texelWorld, maxRadius);
    }
    if (blocked)
    {
      // Under half a texel the filter is one bilinear tap: the hard edge of Blur Radius 0 or Light Size 0.
      const float filterRadius = (radius < 0.5 ? 0.0 : radius);
      const uint filterCount = (filterRadius > 0.0 ? sampleCount : 1u);
      float lit = 0.0;
      [loop]
      for (uint tap = 0u; tap < filterCount; ++tap)
      {
        lit += FalcomCubeShadowTap(cubeDepth, gatherSampler, direction, face, texelPosition, tap, filterCount, angle, filterRadius,
                                   (uint)slot, resolution, major, texelWorld, biasTexels, depth).x;
      }
      visibility = lerp(1.0, lit / (float)filterCount, saturate(shader_injection_data.ext_point_shadow_strength));
    }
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
