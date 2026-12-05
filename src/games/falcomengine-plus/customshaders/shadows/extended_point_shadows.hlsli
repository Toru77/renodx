#ifndef SRC_GAMES_FALCOMENGINE_PLUS_SHADOWS_EXTENDED_POINT_SHADOWS_HLSLI_
#define SRC_GAMES_FALCOMENGINE_PLUS_SHADOWS_EXTENDED_POINT_SHADOWS_HLSLI_

// Extended Shadows M2: point-light visibility from the raster cube shadow maps (extended_shadows_diag.hpp).
// The lighting shader declares the cube resources at its own registers (LIGHTING_CUBE_LIGHTS_REGISTER and
// LIGHTING_CUBE_DEPTH_REGISTER) and passes them in; nothing here declares a register.

#include "../../shared.h"
#include "shadows_common.hlsli"

// Light records in CubeLightConstants: MAX_CUBE_LIGHTS in extended_shadows_diag.hpp (static_assert there).
#define FALCOM_CUBE_MAX_LIGHTS 64u

// Mirrors CubeLightConstants (cbuffer CubeLights in CUBE_SHADER_SOURCE), 2336 bytes.
struct FalcomCubeShadowLights
{
  float4 position_radius[FALCOM_CUBE_MAX_LIGHTS];  // xyz light position, w far plane (the radius at assignment); w = 0: slot inactive
  float4 depth[FALCOM_CUBE_MAX_LIGHTS];            // x A, y B (stored depth = A + B / major-axis distance), z near plane, w unused
  uint4 preview;                                   // x panel preview slot, y resolution, z Local Light Budget, w highest active slot + 1 (slots searched)
  float4 clearance;                                // x Light Clearance (world units), y its square: receivers inside it are lit; z match distance squared
  float4 fade[FALCOM_CUBE_MAX_LIGHTS / 4u];        // fade-in of slot n's shadow [0, 1] is fade[n >> 2][n & 3] (M5.5)
};

// Point Shadow Debug View 2: colours of light slots 0..7, repeating every 8 slots.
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

// Transpose of FalcomCubeFaceCoordinates's (sc, tc) rows: world-space +U and +V unit axes of each cube face.
static const float3 kFalcomCubeFaceU[6] = {
  float3( 0.0,  0.0, -1.0),
  float3( 0.0,  0.0,  1.0),
  float3( 1.0,  0.0,  0.0),
  float3( 1.0,  0.0,  0.0),
  float3( 1.0,  0.0,  0.0),
  float3(-1.0,  0.0,  0.0)
};
static const float3 kFalcomCubeFaceV[6] = {
  float3( 0.0, -1.0,  0.0),
  float3( 0.0, -1.0,  0.0),
  float3( 0.0,  0.0,  1.0),
  float3( 0.0,  0.0, -1.0),
  float3( 0.0, -1.0,  0.0),
  float3( 0.0, -1.0,  0.0)
};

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

// Maximum receiver-plane slope (cot alpha) for grazing-angle bias pullback; fades smoothly to 0 as alpha -> 0 so
// grazing shadowed surfaces cannot pull receiverDepth in front of real blockers and leak light.
static const float kFalcomCubeMaxPlaneSlope = 8.0;

// Per-pixel invariants of the cube tap filter, hoisted out of the 4-32 tap loops (M5.9b): the face's world-space axes, the
// terms of the tap's ray-plane test, the depth constants and the toggle state.
struct FalcomCubeTapContext
{
  float3 direction;
  float3 faceStepU;
  float3 faceStepV;
  float2 texelPosition;
  float2 normalFaceStep;
  uint face;
  uint slotBaseSlice;
  uint dynamicSliceOffset;
  float resolution;
  float invResolution;
  float maxTexelCoord;
  float major;
  float facing;
  float pullbackPerTexel;
  float biasStep;
  float biasOffsetFloor;
  float selfClearance;
  float4 depth;
  bool crossFace;
  bool contactFixEnabled;
};

// One filter tap on a cube slot: tap `tap` of `tapCount` on a Vogel disk of `radius` texels around ctx.texelPosition on
// ctx.face, turned by `angle`. x = bilinear lit fraction of its 2x2 texels, y = summed light distance of the texels that
// block, z = how many of the four block. A tap that leans toward the light's side of the receiver's tangent plane compares
// against the depth where its ray meets that plane, bounded by kFalcomCubeMaxPlaneSlope and faded to 0 as the surface
// approaches edge-on, so wide taps do not shadow the receiver's own surface without pulling in front of real blockers;
// the `(1 + max(tapDist, biasOffsetFloor))` bias margin (floor in texels, 0 without Bias Floor) still covers normal-mapped
// detail. selfClearance (world units, 0 for environment receivers) also moves the compared point toward the light, so
// blockers that close to the receiver (its own limb) do not shadow it. With Cross-Face Filtering the tap moves across the
// face's plane in world units and is re-projected onto the face its direction then falls on; inside a face this is the
// same texel as the face-space offset.
float3 FalcomCubeShadowTap(Texture2DArray<float> cubeDepth, SamplerState gatherSampler, FalcomCubeTapContext ctx, uint tap,
                           uint tapCount, float angle, float radius)
{
  const float spiral = (float)tap * kFalcomCubeGoldenAngle + angle;
  float sinSpiral, cosSpiral;
  sincos(spiral, sinSpiral, cosSpiral);
  const float tapDist = sqrt(((float)tap + 0.5) / (float)tapCount) * radius;
  const float2 offset = tapDist * float2(cosSpiral, sinSpiral);
  uint tapFace = ctx.face;
  float tapMajor = ctx.major;
  float2 tapPosition = ctx.texelPosition + offset;
  if (ctx.crossFace)
  {
    const float3 tapDirection = ctx.direction + ctx.faceStepU * offset.x + ctx.faceStepV * offset.y;
    tapFace = FalcomCubeMajorFace(tapDirection);
    const float3 tapCoordinates = FalcomCubeFaceCoordinates(tapDirection, tapFace);
    tapMajor = tapCoordinates.z;
    tapPosition = (tapCoordinates.xy / tapMajor * 0.5 + 0.5) * ctx.resolution - 0.5;
  }
  // Clamped so the 2x2 footprint stays on the tap's face: texels of the neighbouring faces are not adjacent in the array.
  const float2 position = clamp(tapPosition, 0.0, ctx.maxTexelCoord);
  const float2 gatherUv = (floor(position) + 1.0) * ctx.invResolution;
  const uint staticSlice = ctx.slotBaseSlice + tapFace;
  // M5.9c: the merged array holds the static layer first and the dynamic layer at slice + light budget * 6; the deeper of
  // the two occludes.
  const float4 texels = min(
      cubeDepth.GatherRed(gatherSampler, float3(gatherUv, (float)staticSlice)),
      cubeDepth.GatherRed(gatherSampler, float3(gatherUv, (float)(staticSlice + ctx.dynamicSliceOffset))));
  // The tap's ray meets the receiver plane at s = facing / dot(normal, tapDirection) times the tap's own depth. Only taps
  // leaning toward the light's side of the plane (s < 1) take it: s > 1 raises the stored-depth test and would shadow, so
  // taps parallel to or away from the plane keep their own depth. Bound the pullback to at most
  // kFalcomCubeMaxPlaneSlope * |faceOffset| and fade that bound smoothly to 0 as sin(alpha) -> 0 so grazing shadowed
  // surfaces (such as curved character limbs) never pull receiverDepth in front of real blockers and meet the back side
  // (planeScale = 1) continuously.
  const float maxPullback = tapDist * ctx.pullbackPerTexel;
  const float tapFacing = ctx.facing + dot(offset, ctx.normalFaceStep);
  const float planeScale =
      ctx.facing < 0.0
          ? max(ctx.facing / min(tapFacing, ctx.facing), 1.0 - maxPullback / max(tapMajor, 1e-6))
          : 1.0;
  const float receiverDepth = ctx.depth.x + ctx.depth.y / max(planeScale * tapMajor
                                                              - ctx.biasStep * (1.0 + max(tapDist, ctx.biasOffsetFloor))
                                                              - ctx.selfClearance, ctx.depth.z);
  // LESS_EQUAL: a stored depth at or behind the receiver lets the light through.
  const float4 passes = step(receiverDepth, texels);
  const float2 weight = frac(position);
  // Gather order: w (left, top), z (right, top), x (left, bottom), y (right, bottom).
  const float lit = lerp(lerp(passes.w, passes.z, weight.x), lerp(passes.x, passes.y, weight.x), weight.y);
  const float4 blocks = 1.0 - passes;
  // Stored depth = A + B / distance, so a blocking texel lies B / (stored - A) from the light (stored <= 1 < A). With
  // Contact Hardening Fix on, that distance is scaled by major / (planeScale * tapMajor): the blocker keeps its fraction of
  // the way to the point this tap compares against, on the receiver's axis, so the similar-triangles penumbra is exact for
  // taps leaning toward the light and for cross-face taps (the scale is 1 for the centre tap and wherever the bounded
  // pullback keeps planeScale at 1).
  const float blockerScale = (ctx.contactFixEnabled ? ctx.major / max(planeScale * tapMajor, ctx.depth.z) : 1.0);
  const float4 blockerDistance = ctx.depth.y / min(texels - ctx.depth.x, -1e-6) * blockerScale;
  return float3(lit, dot(blocks, blockerDistance), dot(blocks, float4(1.0, 1.0, 1.0, 1.0)));
}

// The cube slot of the point light at lightPos (slot = -1 when nothing is bound or the light has no slot) and its shadow
// fade at worldPos: the slot's fade-in (lights.fade) times the receiver distance fade from Point Shadow Full-Strength
// Distance to Cut-Off Distance, radial from the camera so turning the camera changes nothing. 0 without a slot.
// recordSlot (t43) maps the lamp's t11 record index to its slot in O(1); 0 means the host did not build the table and the
// fallback matches the lamp to slots by position within the host's own keep distance (clearance.z).
// Beyond Cut-Off Distance the fade is 0 for every slot, so the lookup is skipped (slot = -1) unless Point Shadow Debug
// View is on, which shows the slots that reach a surface at any distance.
float FalcomCubeSlotFade(float3 lightPos, float3 worldPos, uint recordIndex, Buffer<int> recordSlot,
                         FalcomCubeShadowLights lights, out int slot)
{
  slot = -1;
  if (shader_injection_data.ext_point_shadow_bound < 0.5f) return 0.0;
  const float fadeStart = shader_injection_data.ext_point_shadow_fade_start;
  const float distanceFade = 1.0 - smoothstep(fadeStart, max(shader_injection_data.ext_point_shadow_fade_end, fadeStart + 0.001),
                                              length(worldPos - FalcomCameraWorldPosition()));
  if (distanceFade <= 0.0 && shader_injection_data.ext_point_shadow_debug < 0.5f) return 0.0;
  // O(1) lookup from CubeRecordSlotCS (t43): 0 = unbound/OOB (fall back to the position scan), -1 = miss, 1..64 = slot + 1.
  const int encoded = recordSlot.Load(recordIndex);
  if (encoded > 0)
  {
    slot = encoded - 1;
  }
  else if (encoded == 0)
  {
    const uint slotCount = min(lights.preview.w, FALCOM_CUBE_MAX_LIGHTS);
    [loop]
    for (uint index = 0u; index < slotCount; ++index)
    {
      const float4 light = lights.position_radius[index];
      const float3 offset = light.xyz - lightPos;
      if (light.w > 0.0 && dot(offset, offset) <= lights.clearance.z)
      {
        slot = (int)index;
        break;
      }
    }
  }
  if (slot < 0) return 0.0;
  return lights.fade[(uint)slot >> 2u][(uint)slot & 3u] * distanceFade;
}

// The share of a point lamp's local contact term the environment cube shadow takes over (M5.6b): its shadow fade at the
// environment Shadow Strength. FalcomExtPointShadow and contact_local.cs_5_0.hlsl must agree on it.
float FalcomExtPointShadowCoverage(float shadowFade)
{
  return shadowFade * saturate(shader_injection_data.ext_point_shadow_strength);
}

// Visibility (1 = lit) of the point light at lightPos at a receiver, when that light owns a cube slot.
// Returns 1 when nothing is bound or the light has no slot; a receiver outside the slot's near/far range is lit.
// rotation in [0, 1) turns the filter disk per pixel (IS-FAST noise; 0.5 when none is bound). Softness Mode Fixed Radius
// filters over Blur Radius at the receiver; Contact Hardening (PCSS-lite) searches for blockers over Light Size at the
// receiver, filters over the penumbra their mean distance gives, and is lit when it finds none. Contact Hardening Fix
// floors Contact Hardening with Blur Radius: 1 (Bias Floor) in every tap's depth-bias margin, 2 (Radius Floor) in the
// filter radius once blockers are found.
// debugAccum (start at float4(0, 0, 0, 1)): rgb sums the colours of the matched slots, a keeps the lowest visibility.
// shadowStrength, shadowBiasTexels, shadowBlurRadius and shadowLightSize are the Shadow Strength, Shadow Bias, Blur Radius
// and Light Size of the receiver's surface class: FalcomExtPointShadow passes the environment settings,
// FalcomExtCharPointShadow the character settings. selfClearance is the Character Self-Shadow Clearance (FalcomExtPointShadow
// passes 0). celEdge (x threshold, y softness) is the character Cel Edge;
// FalcomExtPointShadow passes float2(0.5, 1.0), which keeps the filter's own edge.
// The shadow is scaled by FalcomCubeSlotFade, returned in shadowFade (0 without a slot); a fully faded shadow skips the filter.
float FalcomCubePointShadow(float3 lightPos, float3 worldPos, float3 normal, uint recordIndex, Buffer<int> recordSlot,
                            float rotation, FalcomCubeShadowLights lights, Texture2DArray<float> cubeDepth,
                            SamplerState gatherSampler, float shadowStrength, float shadowBiasTexels, float shadowBlurRadius,
                            float shadowLightSize, float2 celEdge, float selfClearance, inout float4 debugAccum,
                            out float shadowFade)
{
  int slot;
  shadowFade = FalcomCubeSlotFade(lightPos, worldPos, recordIndex, recordSlot, lights, slot);
  if (slot < 0) return 1.0;

  const float4 light = lights.position_radius[slot];
  const float4 depth = lights.depth[slot];
  // preview.y is the applied Cube Resolution: one upload replaces a GetDimensions on the cube texture (M5.9b).
  if (lights.preview.y == 0u) return 1.0;
  const float resolution = (float)lights.preview.y;
  const float invResolution = 1.0 / resolution;
  const float3 fromLight = worldPos - light.xyz;
  // A face covers [-major, major] over `resolution` texels, so one texel spans 2 * major / resolution world units here.
  const float texelWorld = 2.0 * max(abs(fromLight.x), max(abs(fromLight.y), abs(fromLight.z))) / resolution;
  const float biasTexels = max(shadowBiasTexels, 0.0);
  // The normal offset lifts the receiver one bias step off its own surface; each filter tap adds its own depth bias.
  const float3 direction = fromLight + normal * (texelWorld * biasTexels);
  const uint face = FalcomCubeMajorFace(direction);
  const float3 faceCoordinates = FalcomCubeFaceCoordinates(direction, face);
  const float major = faceCoordinates.z;
  float visibility = 1.0;
  // A receiver inside the Light Clearance sphere is part of the fixture and stays lit.
  if (shadowFade > 0.0 && major > depth.z && major < light.w && dot(fromLight, fromLight) > lights.clearance.y)
  {
    FalcomCubeTapContext ctx;
    ctx.direction = direction;
    const float faceTexelWorld = 2.0 * major * invResolution;
    ctx.faceStepU = kFalcomCubeFaceU[face] * faceTexelWorld;
    ctx.faceStepV = kFalcomCubeFaceV[face] * faceTexelWorld;
    ctx.texelPosition = (faceCoordinates.xy / major * 0.5 + 0.5) * resolution - 0.5;
    ctx.normalFaceStep = float2(dot(normal, ctx.faceStepU), dot(normal, ctx.faceStepV));
    ctx.face = face;
    ctx.slotBaseSlice = (uint)slot * 6u;
    ctx.dynamicSliceOffset = lights.preview.z * 6u;
    ctx.resolution = resolution;
    ctx.invResolution = invResolution;
    ctx.maxTexelCoord = resolution - 1.001;
    ctx.major = major;
    ctx.facing = dot(normal, direction);
    const float elev = -ctx.facing / max(length(direction), 1e-6);
    ctx.pullbackPerTexel = faceTexelWorld * kFalcomCubeMaxPlaneSlope * saturate(kFalcomCubeMaxPlaneSlope * elev);
    ctx.biasStep = texelWorld * biasTexels;
    ctx.biasOffsetFloor = 0.0;
    ctx.selfClearance = selfClearance;
    ctx.depth = depth;
    ctx.crossFace = shader_injection_data.ext_point_shadow_cross_face >= 0.5f;
    ctx.contactFixEnabled = shader_injection_data.ext_point_shadow_contact_fix >= 0.5f;
    // Filter radii stop at 1/32 of a face edge.
    const float maxRadius = resolution / 32.0;
    const uint sampleCount = (uint)clamp(floor(shader_injection_data.ext_point_shadow_sample_count + 0.5), 4.0, 32.0);
    const float angle = rotation * 6.28318531;
    bool blocked = true;
    const float fixedRadius = min(max(shadowBlurRadius, 0.0) / texelWorld, maxRadius);
    float radius = fixedRadius;
    if (shader_injection_data.ext_point_shadow_soft_mode >= 0.5f)
    {
      // Bias Floor biases every tap as if it lay at least the Fixed Radius from the centre: grazing receivers find no
      // blockers in their own surface, and contacts stay sharp.
      const float contactFix = shader_injection_data.ext_point_shadow_contact_fix;
      ctx.biasOffsetFloor = (contactFix >= 0.5f && contactFix < 1.5f ? fixedRadius : 0.0);
      // The search covers Light Size at the receiver: the reach of casters in the receiver-side half of the light path,
      // whose narrow penumbrae are what contact hardening is about.
      const float lightSize = max(shadowLightSize, 0.0);
      const float searchRadius = min(lightSize / texelWorld, maxRadius);
      const bool searchWide = searchRadius >= 0.5;
      const uint searchCount = searchWide ? max(sampleCount / 2u, 4u) : 1u;
      float2 blockers = float2(0.0, 0.0);
      [loop]
      for (uint tap = 0u; tap < searchCount; ++tap)
      {
        blockers += FalcomCubeShadowTap(cubeDepth, gatherSampler, ctx, tap, searchCount, angle,
                                        (searchWide ? searchRadius : 0.0)).yz;
      }
      blocked = blockers.y > 0.0;
      // Similar triangles: a light of radius lightSize behind a blocker at distance d gives a penumbra of
      // lightSize * (receiver - d) / d at the receiver.
      const float blockerDistance = blockers.x / max(blockers.y, 1.0);
      radius = min(lightSize * max(major - blockerDistance, 0.0) / max(blockerDistance, depth.z) / texelWorld, maxRadius);
      // Radius Floor: blocked receivers are filtered over at least the Fixed Radius.
      if (contactFix >= 1.5f)
      {
        radius = max(radius, fixedRadius);
      }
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
        lit += FalcomCubeShadowTap(cubeDepth, gatherSampler, ctx, tap, filterCount, angle, filterRadius).x;
      }
      // Cel Edge: the lit fraction through a smoothstep of width celEdge.y around celEdge.x, clamped to [0, 1] so a fully
      // lit receiver stays lit and a fully blocked one stays blocked.
      float litFraction = lit / (float)filterCount;
      if (celEdge.y < 1.0)
      {
        const float celThreshold = saturate(celEdge.x);
        const float celHalfWidth = max(celEdge.y, 0.01) * 0.5;
        litFraction = smoothstep(max(celThreshold - celHalfWidth, 0.0), min(celThreshold + celHalfWidth, 1.0), litFraction);
      }
      visibility = lerp(1.0, litFraction, saturate(shadowStrength) * shadowFade);
    }
  }
  debugAccum.rgb += kFalcomCubeSlotColors[(uint)slot & 7u] * 0.5;
  debugAccum.a = min(debugAccum.a, visibility);
  return visibility;
}

// Environment receivers: FalcomCubePointShadow with the environment Shadow Strength, Shadow Bias, Blur Radius and Light Size.
// coverage (FalcomExtPointShadowCoverage) is how much of this lamp's local contact term the cube takes over.
float FalcomExtPointShadow(float3 lightPos, float3 worldPos, float3 normal, uint recordIndex, Buffer<int> recordSlot,
                           float rotation, FalcomCubeShadowLights lights, Texture2DArray<float> cubeDepth,
                           SamplerState gatherSampler, inout float4 debugAccum, out float coverage)
{
  float shadowFade;
  const float visibility = FalcomCubePointShadow(lightPos, worldPos, normal, recordIndex, recordSlot, rotation, lights,
                                                 cubeDepth, gatherSampler, shader_injection_data.ext_point_shadow_strength,
                                                 shader_injection_data.ext_point_shadow_bias,
                                                 shader_injection_data.ext_point_shadow_blur_radius,
                                                 shader_injection_data.ext_point_shadow_light_size, float2(0.5, 1.0), 0.0,
                                                 debugAccum, shadowFade);
  coverage = FalcomExtPointShadowCoverage(shadowFade);
  return visibility;
}

// Character Shadow Warmth target: a warm tint with BT.709 luminance 1.0 (0.2126 * 1.24 + 0.7152 * 0.957 + 0.0722 * 0.72).
static const float3 kFalcomCharShadowWarmTint = float3(1.24, 0.957, 0.72);

// Extended Shadows M4: factor for a forward-lit character pixel's colour (colorTexture). The forward character
// shaders (verified live: Sora 2nd 0x65816CC6 body and 0x9DC08C52 hair; Sora 1st body permutations such as 0x36157578
// and 0x5E55260D, and hair 0x52EB2866 and 0xA1C35929) add every point light in the pixel's t11/t12 cell as
// charaColor * falloff (no N.L, no shadow) into L = min(c, sun + points + spots), c = 1.0 or 1.1 by permutation and 1.0
// on hair (Sora 1st hair takes the unshadowed lightColor_g as its sun term); the toon ramp and
// specular scale with L, while rim, SH ambient, emissive and fog do not. The factor is
// min(1, others + shadowed points) / min(1, others + points), others = sunTerm + spots (unshadowed), so light the game
// already clamps is not removed; 1.0 is the lighter of the two clamps. The including shader declares LightParam and
// LightIndexData (the game's t11/t12 layouts). Returns 1 when nothing is bound or Character Point Shadows is off.
// Kai character lighting (verified live on Kai character PS 0x9251B251) instead sums min(max(0.8 * (spots + points), sunTerm), 1.1),
// so kaiLampMix selects that term; there a lamp shadow shows only where the lamps beat sunTerm, unless Character Lamp Shadow
// Over Sun is on.
// M5.5: the factor is one BT.709 luminance ratio of those terms for all three channels, so a shadow never shifts the hue
// of warm-lit skin. Character Shadow Warmth tints it by kFalcomCharShadowWarmTint (luminance 1) in proportion to
// warmth * (1 - factor); for warmth <= 1 every channel stays in (0, 1], so it never brightens or goes negative.
float3 FalcomExtCharPointShadow(StructuredBuffer<LightParam> lamps, StructuredBuffer<LightIndexData> cells, float2 pixel,
                                float2 tileSizeInv, float viewZ, float3 worldPos, uint2 normalBits, float3 sunTerm,
                                float rotation, Buffer<int> recordSlot, FalcomCubeShadowLights lights,
                                Texture2DArray<float> cubeDepth, SamplerState gatherSampler, inout float4 debugAccum,
                                bool kaiLampMix = false)
{
  if (shader_injection_data.ext_point_shadow_bound < 0.5f || shader_injection_data.ext_char_point_shadow < 0.5f) return 1.0;
  // The game's light cell, indexed as the forward shaders do: 32 tiles per row, 8 depth slices of 576 cells.
  const uint2 tile = (uint2)(tileSizeInv * pixel);
  const uint row = tile.y << 5;
  const uint slice = (uint)clamp(cells[tile.x + row].tileDepthInv * -viewZ, 0.0, 7.0);
  const uint cell = min(slice * 576u + row + tile.x, 4607u);
  // G-buffer normal bits: x = (azimuth / pi + 1) * 32767.5, y = (z + 1) * 32767.5, as the lighting shaders decode them.
  const float2 encoded = (float2)normalBits * 3.05180438e-05 - 1.0;
  float sinAzimuth;
  float cosAzimuth;
  sincos(3.14159274 * encoded.x, sinAzimuth, cosAzimuth);
  const float sinPolar = sqrt(saturate(1.0 - encoded.y * encoded.y));
  const float3 normal = float3(cosAzimuth * sinPolar, sinAzimuth * sinPolar, encoded.y);
  const float terminatorFade = max(shader_injection_data.ext_char_point_shadow_terminator_fade, 0.0);
  float3 points = 0.0;
  float3 shadowedPoints = 0.0;
  const uint pointCount = min(cells[cell].pointLightCount, 63u);
  [loop]
  for (uint entry = 0u; entry < pointCount; ++entry)
  {
    const LightParam lamp = lamps[cells[cell].pointLightIndices[entry]];
    const float3 toLamp = lamp.pos - worldPos;
    const float falloff = max(0.0, 1.0 - pow(abs(length(toLamp) * lamp.radiusInv), lamp.attenuation));
    if (falloff <= 0.0) continue;
    float lampShadowFade;
    float visibility = FalcomCubePointShadow(lamp.pos, worldPos, normal, (uint)cells[cell].pointLightIndices[entry], recordSlot,
                                             rotation, lights, cubeDepth, gatherSampler,
                                             shader_injection_data.ext_char_point_shadow_strength,
                                             shader_injection_data.ext_char_point_shadow_bias,
                                             shader_injection_data.ext_char_point_shadow_blur_radius,
                                             shader_injection_data.ext_char_point_shadow_light_size,
                                             float2(shader_injection_data.ext_char_point_shadow_cel_threshold,
                                                    shader_injection_data.ext_char_point_shadow_cel_softness),
                                             max(shader_injection_data.ext_char_point_shadow_self_clearance, 0.0), debugAccum,
                                             lampShadowFade);
    // Terminator Fade: with no N.L in the game's character lighting, the side facing away from a lamp keeps its light and
    // the cube there only shows the character's own body; the shadow fades in from N.L = 0 to N.L = terminatorFade.
    if (terminatorFade > 0.0)
    {
      visibility = lerp(1.0, visibility, saturate(dot(normalize(toLamp), normal) / terminatorFade));
    }
    points += lamp.charaColor * falloff;
    shadowedPoints += lamp.charaColor * (falloff * visibility);
  }
  if (all(shadowedPoints >= points)) return 1.0;
  float3 spots = 0.0;
  const uint spotCount = min(cells[cell].spotLightCount, 63u);
  [loop]
  for (uint spotEntry = 0u; spotEntry < spotCount; ++spotEntry)
  {
    const LightParam lamp = lamps[cells[cell].spotLightIndices[spotEntry]];
    const float3 toLamp = lamp.pos - worldPos;
    const float distance = max(length(toLamp), 1e-4);
    const float falloff = max(0.0, 1.0 - pow(abs(distance * lamp.radiusInv), lamp.attenuation));
    const float cone = max(0.0, 1.0 - pow(abs((1.0 - max(0.0, dot(toLamp / distance, lamp.vec))) * lamp.spotAngleInv),
                                          lamp.attenuationAngle));
    spots += lamp.charaColor * (falloff * cone);
  }
  const float3 luma = float3(0.2126, 0.7152, 0.0722);
  float factor;
  if (kaiLampMix) {
    const float3 lampLight = min(0.8 * (spots + points), 1.1);
    const float3 shadowedLampLight = min(0.8 * (spots + shadowedPoints), 1.1);
    factor = dot(min(max(shadowedLampLight, sunTerm), 1.1), luma) / max(dot(min(max(lampLight, sunTerm), 1.1), luma), 1e-4);
    // Lamp Shadow Over Sun: each lamp removes its additive share of sun + lamps, so a faint lamp barely darkens a sunlit
    // character; never lighter than the game's mix.
    if (shader_injection_data.ext_char_point_shadow_kai_lamp_share >= 0.5f) {
      factor = min(factor, dot(sunTerm + shadowedLampLight, luma) / max(dot(sunTerm + lampLight, luma), 1e-4));
    }
  } else {
    const float3 others = sunTerm + spots;
    factor = dot(min(others + shadowedPoints, 1.0), luma) / max(dot(min(others + points, 1.0), luma), 1e-4);
  }
  factor = saturate(factor);
  return factor * lerp(1.0, kFalcomCharShadowWarmTint, saturate(shader_injection_data.ext_char_point_shadow_warmth) * (1.0 - factor));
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
