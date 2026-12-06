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
  float4 clearance;                                // x Light Clearance (world units), y its square: receivers inside it are lit; z match distance squared; w character dynamic shadow mode (< 0: skip dynamic layer; > 0: dynamic-only self-clearance floor; 0: same clearance as static)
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

// Golden angle in radians: consecutive taps of a Vogel disk turn by it. Turned by one recurrence per tap instead of a
// sincos per tap (M5.10 P4b); cos(2.39996323) and sin(2.39996323).
static const float kFalcomCubeGoldenCos = -0.73736888;
static const float kFalcomCubeGoldenSin = 0.67549029;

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
  bool sampleDynamic;
  float dynamicSelfClearance;
  float4 depth;
  bool nearFaceEdge;
  bool contactFixEnabled;
};

// One blocker-search tap on a cube slot at `offset` texels from ctx.texelPosition on ctx.face (tapDist is its length).
// x = summed light distance of the 2x2 texels that block, y = how many of the four block. A tap that leans toward the
// light's side of the receiver's tangent plane compares against the depth where its ray meets that plane, bounded by
// kFalcomCubeMaxPlaneSlope and faded to 0 as the surface approaches edge-on, so wide taps do not shadow the receiver's own
// surface without pulling in front of real blockers; the `biasStep * (1 + max(tapDist, biasOffsetFloor))` margin (floor in
// texels, 0 without Bias Floor) still covers normal-mapped detail. selfClearance (world units, 0 for environment receivers)
// also moves the compared point toward the light, so blockers that close to the receiver (its own limb) do not shadow it.
// nearFaceEdge re-projects the tap onto the face its direction then falls on; inside a face this is the same texel as the
// face-space offset.
float2 FalcomCubeBlockerTapOffset(Texture2DArray<float> cubeDepth, SamplerState gatherSampler, FalcomCubeTapContext ctx,
                                 float2 offset, float tapDist)
{
  uint tapFace = ctx.face;
  float tapMajor = ctx.major;
  float2 tapPosition = ctx.texelPosition + offset;
  if (ctx.nearFaceEdge)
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
  // The merged array holds the static layer first and the dynamic layer at slice + light budget * 6; the deeper of the two
  // occludes.
  const float4 staticTexels = cubeDepth.GatherRed(gatherSampler, float3(gatherUv, (float)staticSlice));
  const float maxPullback = tapDist * ctx.pullbackPerTexel;
  const float tapFacing = ctx.facing + dot(offset, ctx.normalFaceStep);
  const float planeScale =
      ctx.facing < 0.0
          ? max(ctx.facing / min(tapFacing, ctx.facing), 1.0 - maxPullback / max(tapMajor, 1e-6))
          : 1.0;
  const float baseDist = planeScale * tapMajor - ctx.biasStep * (1.0 + max(tapDist, ctx.biasOffsetFloor));
  const float receiverDepthStatic = ctx.depth.x + ctx.depth.y / max(baseDist - ctx.selfClearance, ctx.depth.z);
  // LESS_EQUAL: a stored depth at or behind the receiver lets the light through.
  // Stored depth = A + B / distance, so a blocking texel lies B / (stored - A) from the light (stored <= 1 < A). With
  // Contact Hardening Fix on, that distance is scaled by major / (planeScale * tapMajor): the blocker keeps its fraction of
  // the way to the point this tap compares against, on the receiver's axis, so the similar-triangles penumbra is exact for
  // taps leaning toward the light and for cross-face taps (the scale is 1 for the centre tap and wherever the bounded
  // pullback keeps planeScale at 1).
  const float blockerScale = (ctx.contactFixEnabled ? ctx.major / max(planeScale * tapMajor, ctx.depth.z) : 1.0);
  if (!ctx.sampleDynamic)
  {
    const float4 blocks = 1.0 - step(receiverDepthStatic, staticTexels);
    const float4 blockerDistance = ctx.depth.y / min(staticTexels - ctx.depth.x, -1e-6) * blockerScale;
    return float2(dot(blocks, blockerDistance), dot(blocks, float4(1.0, 1.0, 1.0, 1.0)));
  }
  const float4 dynamicTexels =
      cubeDepth.GatherRed(gatherSampler, float3(gatherUv, (float)(staticSlice + ctx.dynamicSliceOffset)));
  if (ctx.dynamicSelfClearance <= ctx.selfClearance)
  {
    const float4 texels = min(staticTexels, dynamicTexels);
    const float4 blocks = 1.0 - step(receiverDepthStatic, texels);
    const float4 blockerDistance = ctx.depth.y / min(texels - ctx.depth.x, -1e-6) * blockerScale;
    return float2(dot(blocks, blockerDistance), dot(blocks, float4(1.0, 1.0, 1.0, 1.0)));
  }
  const float receiverDepthDyn = ctx.depth.x + ctx.depth.y / max(baseDist - ctx.dynamicSelfClearance, ctx.depth.z);
  const float4 blocksStatic = 1.0 - step(receiverDepthStatic, staticTexels);
  const float4 blocksDyn = 1.0 - step(receiverDepthDyn, dynamicTexels);
  const float4 blocks = max(blocksStatic, blocksDyn);
  const float4 effTexels = min(blocksStatic > 0.5 ? staticTexels : 1.0,
                               blocksDyn > 0.5 ? dynamicTexels : 1.0);
  const float4 blockerDistance = ctx.depth.y / min(effTexels - ctx.depth.x, -1e-6) * blockerScale;
  return float2(dot(blocks, blockerDistance), dot(blocks, float4(1.0, 1.0, 1.0, 1.0)));
}

// One PCF filter tap on a cube slot at `offset` texels from ctx.texelPosition on ctx.face (tapDist is its length): the
// hardware-bilinear lit fraction (1 = lit) of its 2x2 texels. Hardware SampleCmpLevelZero evaluates the same depth test
// and bilinear weights as the manual GatherRed path, with the sample at the texel center.
float FalcomCubeFilterTapOffset(Texture2DArray<float> cubeDepth, SamplerComparisonState cmpSampler,
                                FalcomCubeTapContext ctx, float2 offset, float tapDist)
{
  uint tapFace = ctx.face;
  float tapMajor = ctx.major;
  float2 tapPosition = ctx.texelPosition + offset;
  if (ctx.nearFaceEdge)
  {
    const float3 tapDirection = ctx.direction + ctx.faceStepU * offset.x + ctx.faceStepV * offset.y;
    tapFace = FalcomCubeMajorFace(tapDirection);
    const float3 tapCoordinates = FalcomCubeFaceCoordinates(tapDirection, tapFace);
    tapMajor = tapCoordinates.z;
    tapPosition = (tapCoordinates.xy / tapMajor * 0.5 + 0.5) * ctx.resolution - 0.5;
  }
  // Hardware SampleCmpLevelZero expects texel-center UV: (position + 0.5) * invResolution matches GatherRed's
  // (floor(position) + 1.0) * invResolution + frac(position) weights with zero shift.
  const float2 sampleUv = (clamp(tapPosition, 0.0, ctx.maxTexelCoord) + 0.5) * ctx.invResolution;
  const float maxPullback = tapDist * ctx.pullbackPerTexel;
  const float tapFacing = ctx.facing + dot(offset, ctx.normalFaceStep);
  const float planeScale =
      ctx.facing < 0.0
          ? max(ctx.facing / min(tapFacing, ctx.facing), 1.0 - maxPullback / max(tapMajor, 1e-6))
          : 1.0;
  const float baseDist = planeScale * tapMajor - ctx.biasStep * (1.0 + max(tapDist, ctx.biasOffsetFloor));
  const float receiverDepthStatic = ctx.depth.x + ctx.depth.y / max(baseDist - ctx.selfClearance, ctx.depth.z);
  const uint staticSlice = ctx.slotBaseSlice + tapFace;
  const float litStatic = cubeDepth.SampleCmpLevelZero(cmpSampler, float3(sampleUv, (float)staticSlice), receiverDepthStatic);
  if (!ctx.sampleDynamic || litStatic <= 0.0)
  {
    return litStatic;
  }
  const float receiverDepthDyn =
      (ctx.dynamicSelfClearance > ctx.selfClearance)
          ? (ctx.depth.x + ctx.depth.y / max(baseDist - ctx.dynamicSelfClearance, ctx.depth.z))
          : receiverDepthStatic;
  const float litDynamic = cubeDepth.SampleCmpLevelZero(
      cmpSampler, float3(sampleUv, (float)(staticSlice + ctx.dynamicSliceOffset)), receiverDepthDyn);
  return min(litStatic, litDynamic);
}

// The cube slot of the point light at lightPos (slot = -1 when nothing is bound or the light has no slot) and its shadow
// fade at worldPos: the slot's fade-in (lights.fade) times the receiver distance fade from Point Shadow Full-Strength
// Distance to Cut-Off Distance, radial from the camera so turning the camera changes nothing. 0 without a slot.
// recordSlot (t43) maps the lamp's t11 record index to its slot in O(1); 0 means the host did not build the table and the
// fallback matches the lamp to slots by position within the host's own keep distance (clearance.z).
// Beyond Cut-Off Distance the fade is 0 for every slot, so the lookup is skipped (slot = -1) unless Point Shadow Debug
// View is on, which shows the slots that reach a surface at any distance.
float FalcomCubeDistanceFade(float cameraDist)
{
  const float fadeStart = shader_injection_data.ext_point_shadow_fade_start;
  return 1.0 - smoothstep(fadeStart, max(shader_injection_data.ext_point_shadow_fade_end, fadeStart + 0.001),
                          cameraDist);
}

float FalcomCubeSlotFade(float3 lightPos, float distanceFade, uint recordIndex, Buffer<int> recordSlot,
                         FalcomCubeShadowLights lights, out int slot)
{
  slot = -1;
  if (shader_injection_data.ext_point_shadow_bound < 0.5f) return 0.0;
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

// Environment receivers: the cube tap filter at the environment Shadow Strength, Shadow Bias, Blur Radius and Light Size,
// with no Cel Edge and no self-clearance. coverage (FalcomExtPointShadowCoverage) is how much of this lamp's local contact
// term the cube takes over. Returns 1 when nothing is bound or the light has no slot; a receiver outside the slot's near/far
// range is lit. rotation in [0, 1) turns the filter disk per pixel (IS-FAST noise; 0.5 when none is bound). Softness Mode
// Fixed Radius filters over Blur Radius at the receiver; Contact Hardening (PCSS-lite) searches for blockers over Light Size
// at the receiver and filters over the penumbra their mean distance gives; Contact Hardening Fix floors it with Blur Radius:
// 1 (Bias Floor) in every tap's depth-bias margin, 2 (Radius Floor) in the filter radius once blockers are found.
// debugAccum (start at float4(0, 0, 0, 1)): rgb sums the colours of the matched slots, a keeps the lowest visibility.
// The shadow is scaled by FalcomCubeSlotFade (0 without a slot); a fully faded shadow skips the filter.
float FalcomExtPointShadow(float3 lightPos, float3 worldPos, float3 normal, uint recordIndex, Buffer<int> recordSlot,
                           float rotation, float cameraDist, float distanceFade, FalcomCubeShadowLights lights,
                           Texture2DArray<float> cubeDepth, SamplerState gatherSampler,
                           SamplerComparisonState cmpSampler, inout float4 debugAccum, out float coverage)
{
  if (shader_injection_data.ext_point_shadow_strength <= 0.0 && shader_injection_data.ext_point_shadow_debug < 0.5f)
  {
    coverage = 0.0;
    return 1.0;
  }
  int slot;
  const float shadowFade = FalcomCubeSlotFade(lightPos, distanceFade, recordIndex, recordSlot, lights, slot);
  coverage = FalcomExtPointShadowCoverage(shadowFade);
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
  const float biasTexels = max(shader_injection_data.ext_point_shadow_bias, 0.0);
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
    ctx.selfClearance = 0.0;
    ctx.sampleDynamic = true;
    ctx.dynamicSelfClearance = 0.0;
    ctx.depth = depth;
    const bool crossFace = shader_injection_data.ext_point_shadow_cross_face >= 0.5f;
    ctx.nearFaceEdge = false;
    ctx.contactFixEnabled = shader_injection_data.ext_point_shadow_contact_fix >= 0.5f;
    // Filter radii stop at 1/32 of a face edge.
    const float maxRadius = resolution / 32.0;
    // Distance LOD: fewer taps far from the camera, where one texel spans more screen pixels.
    const bool farLod = cameraDist > 35.0;
    const uint baseSampleCount = (uint)clamp(floor(shader_injection_data.ext_point_shadow_sample_count + 0.5), 4.0, 32.0);
    const uint sampleCount = farLod ? min(baseSampleCount, 4u)
                                    : (cameraDist > 15.0 ? min(baseSampleCount, 6u) : baseSampleCount);
    float sinAngle, cosAngle;
    sincos(rotation * 6.28318531, sinAngle, cosAngle);
    const float2 initRot = float2(cosAngle, sinAngle);
    bool blocked = true;
    bool deepUmbra = false;
    const float fixedRadius = min(max(shader_injection_data.ext_point_shadow_blur_radius, 0.0) / texelWorld, maxRadius);
    float radius = fixedRadius;
    if (shader_injection_data.ext_point_shadow_soft_mode >= 0.5f)
    {
      // Bias Floor biases every tap as if it lay at least the Fixed Radius from the centre: grazing receivers find no
      // blockers in their own surface, and contacts stay sharp.
      const float contactFix = shader_injection_data.ext_point_shadow_contact_fix;
      ctx.biasOffsetFloor = (contactFix >= 0.5f && contactFix < 1.5f ? fixedRadius : 0.0);
      const float lightSize = max(shader_injection_data.ext_point_shadow_light_size, 0.0);
      if (farLod)
      {
        // No blocker search beyond 35 m: floor the penumbra at a typical mid-range width so a default Blur Radius of 0
        // does not pop from soft PCSS to a hard 1-tap edge.
        radius = max(fixedRadius, min((0.5 * lightSize) / texelWorld, maxRadius));
      }
      else
      {
        // The search covers Light Size at the receiver: the reach of casters in the receiver-side half of the light path,
        // whose narrow penumbrae are what contact hardening is about.
        const float searchRadius = min(lightSize / texelWorld, maxRadius);
        const bool searchWide = searchRadius >= 0.5;
        const uint searchCount = searchWide ? max(sampleCount / 2u, 4u) : 1u;
        // M5.10 P4a: only a tap that can leave the face is re-projected; the recurrence turns each tap by the golden angle.
        const float searchExtent = (searchWide ? searchRadius : 0.0);
        ctx.nearFaceEdge = crossFace && searchExtent > 0.0
                           && (any(ctx.texelPosition < searchExtent) || any(ctx.texelPosition > (resolution - 1.0 - searchExtent)));
        float2 blockers = float2(0.0, 0.0);
        float2 rot = initRot;
        [loop]
        for (uint tap = 0u; tap < searchCount; ++tap)
        {
          const float tapDist = sqrt(((float)tap + 0.5) / (float)searchCount) * searchExtent;
          blockers += FalcomCubeBlockerTapOffset(cubeDepth, gatherSampler, ctx, tapDist * rot, tapDist);
          rot = float2(rot.x * kFalcomCubeGoldenCos - rot.y * kFalcomCubeGoldenSin,
                       rot.x * kFalcomCubeGoldenSin + rot.y * kFalcomCubeGoldenCos);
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
        // Every texel of every blocker tap is occluded and the filter disk lies inside the search disk: treat as deep umbra.
        const float filterRadiusCheck = (radius < 0.5 ? 0.0 : radius);
        deepUmbra = (blockers.y >= (float)(searchCount * 4u) && filterRadiusCheck <= searchExtent);
      }
    }
    if (blocked)
    {
      float litFraction = 0.0;
      if (!deepUmbra)
      {
        // Under half a texel the filter is one bilinear tap: the hard edge of Blur Radius 0 or Light Size 0.
        const float filterRadius = (radius < 0.5 ? 0.0 : radius);
        const uint filterCount = (filterRadius > 0.0 ? sampleCount : 1u);
        float lit = 0.0;
        ctx.nearFaceEdge = crossFace && filterRadius > 0.0
                           && (any(ctx.texelPosition < filterRadius) || any(ctx.texelPosition > (resolution - 1.0 - filterRadius)));
        float2 rot = initRot;
        [loop]
        for (uint tap = 0u; tap < filterCount; ++tap)
        {
          const float tapDist = sqrt(((float)tap + 0.5) / (float)filterCount) * filterRadius;
          lit += FalcomCubeFilterTapOffset(cubeDepth, cmpSampler, ctx, tapDist * rot, tapDist);
          rot = float2(rot.x * kFalcomCubeGoldenCos - rot.y * kFalcomCubeGoldenSin,
                       rot.x * kFalcomCubeGoldenSin + rot.y * kFalcomCubeGoldenCos);
        }
        litFraction = lit / (float)filterCount;
      }
      visibility = lerp(1.0, litFraction, saturate(shader_injection_data.ext_point_shadow_strength) * shadowFade);
    }
  }
  debugAccum.rgb += kFalcomCubeSlotColors[(uint)slot & 7u] * 0.5;
  debugAccum.a = min(debugAccum.a, visibility);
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
// M5.10d: the cube lookup uses a reconstructed geometric normal (so normal-mapped detail cannot shadow itself), while the
// character's form shading uses the G-buffer normal (Character Form Shading): a noise-free 5-tap blocker search and 3x3
// Gaussian filter replace the environment Vogel disk, and back-hemisphere pixels skip the cube reads entirely. The SH
// ambient floor is added outside the game's clamps so a fully shadowed character keeps scene ambient.
float3 FalcomExtCharPointShadow(StructuredBuffer<LightParam> lamps, StructuredBuffer<LightIndexData> cells, float2 pixel,
                                float2 tileSizeInv, float viewZ, float3 worldPos, uint2 normalBits, float3 sunTerm,
                                float3 ambientLight, float centerDepth, float4 neighborDepths, float2 viewportUv,
                                float2 invVpSize, Buffer<int> recordSlot, FalcomCubeShadowLights lights,
                                Texture2DArray<float> cubeDepth, SamplerState gatherSampler, SamplerComparisonState cmpSampler,
                                inout float4 debugAccum, bool kaiLampMix = false)
{
  if (shader_injection_data.ext_point_shadow_bound < 0.5f || shader_injection_data.ext_char_point_shadow < 0.5f) return 1.0;
  const bool debugOn = shader_injection_data.ext_point_shadow_debug >= 0.5f;
  const float charStrength = shader_injection_data.ext_char_point_shadow_strength;
  if (charStrength <= 0.0 && !debugOn) return 1.0;
  if (lights.preview.w == 0u) return 1.0;
  const float3 toCam = FalcomCameraWorldPosition() - worldPos;
  const float camDist = length(toCam);
  const float distanceFade = FalcomCubeDistanceFade(camDist);
  if (distanceFade <= 0.0 && !debugOn) return 1.0;
  // The game's light cell, indexed as the forward shaders do: 32 tiles per row, 8 depth slices of 576 cells.
  const uint2 tile = (uint2)(tileSizeInv * pixel);
  const uint row = tile.y << 5;
  const uint slice = (uint)clamp(cells[tile.x + row].tileDepthInv * -viewZ, 0.0, 7.0);
  const uint cell = min(slice * 576u + row + tile.x, 4607u);
  const uint pointCount = min(cells[cell].pointLightCount, 63u);
  if (pointCount == 0u) return 1.0;
  bool normalsDecoded = false;
  float3 mrtNormal = 0.0;
  float3 geoN = 0.0;
  const float biasTexels = max(shader_injection_data.ext_char_point_shadow_bias, 0.0);
  const float blurRadius = max(shader_injection_data.ext_char_point_shadow_blur_radius, 0.0);
  const float lightSize = max(shader_injection_data.ext_char_point_shadow_light_size, 0.0);
  const float2 celEdge = float2(shader_injection_data.ext_char_point_shadow_cel_threshold,
                                shader_injection_data.ext_char_point_shadow_cel_softness);
  const float selfClearance = max(shader_injection_data.ext_char_point_shadow_self_clearance, 0.0);
  const float formWrap = max(shader_injection_data.ext_char_point_shadow_terminator_fade, 0.0);
  const bool softMode = shader_injection_data.ext_point_shadow_soft_mode >= 0.5f;
  const float contactFix = shader_injection_data.ext_point_shadow_contact_fix;
  const bool crossFace = shader_injection_data.ext_point_shadow_cross_face >= 0.5f;
  const float resolution = (float)lights.preview.y;
  float3 points = 0.0;
  float3 shadowedPoints = 0.0;
  [loop]
  for (uint entry = 0u; entry < pointCount; ++entry)
  {
    const LightParam lamp = lamps[cells[cell].pointLightIndices[entry]];
    const float3 toLamp = lamp.pos - worldPos;
    const float dist = length(toLamp);
    const float falloff = max(0.0, 1.0 - pow(abs(dist * lamp.radiusInv), lamp.attenuation));
    if (falloff <= 0.0) continue;
    int slot;
    const float shadowFade = FalcomCubeSlotFade(lamp.pos, distanceFade, (uint)cells[cell].pointLightIndices[entry],
                                                recordSlot, lights, slot);
    float visibility = 1.0;
    if (slot >= 0)
    {
      debugAccum.rgb += kFalcomCubeSlotColors[(uint)slot & 7u] * 0.5;
      if (charStrength > 0.0 && lights.preview.y > 0u && shadowFade > 0.0)
      {
        if (!normalsDecoded)
        {
          // G-buffer normal bits: x = (azimuth / pi + 1) * 32767.5, y = (z + 1) * 32767.5, as the lighting shaders decode them.
          const float2 encoded = (float2)normalBits * 3.05180438e-05 - 1.0;
          float sinAzimuth;
          float cosAzimuth;
          sincos(3.14159274 * encoded.x, sinAzimuth, cosAzimuth);
          const float sinPolar = sqrt(saturate(1.0 - encoded.y * encoded.y));
          mrtNormal = float3(cosAzimuth * sinPolar, sinAzimuth * sinPolar, encoded.y);
          // The smaller-delta neighbour on each axis feeds the geometric normal, so a normal map does not bend the cube lookup;
          // sky neighbours, a degenerate homogeneous W and depths that jump (silhouettes, edges) fall back to the G-buffer normal.
          geoN = mrtNormal;
          {
            const bool useRight = abs(neighborDepths.y - centerDepth) < abs(neighborDepths.x - centerDepth);
            const bool useDown = abs(neighborDepths.w - centerDepth) < abs(neighborDepths.z - centerDepth);
            const float depthX = (useRight ? neighborDepths.y : neighborDepths.x);
            const float depthY = (useDown ? neighborDepths.w : neighborDepths.z);
            const float2 signUv = float2((useRight ? 1.0 : -1.0), (useDown ? 1.0 : -1.0));
            if (depthX > 0.0 && depthY > 0.0)
            {
              const float4 clipX = float4((viewportUv + float2(signUv.x * invVpSize.x, 0.0)) * float2(2.0, -2.0) + float2(-1.0, 1.0),
                                          depthX, 1.0);
              const float4 clipY = float4((viewportUv + float2(0.0, signUv.y * invVpSize.y)) * float2(2.0, -2.0) + float2(-1.0, 1.0),
                                          depthY, 1.0);
              const float4 worldX = mul(clipX, viewProjInv_g);
              const float4 worldY = mul(clipY, viewProjInv_g);
              if (abs(worldX.w) > 1e-6 && abs(worldY.w) > 1e-6)
              {
                const float3 dPx = (worldX.xyz / worldX.w - worldPos) * signUv.x;
                const float3 dPy = (worldY.xyz / worldY.w - worldPos) * signUv.y;
                // World-space span of one screen pixel at camDist (proj_g[1][1] = cot(fovY / 2) in all 4 lighting shaders).
                const float pxWorld = camDist * max(invVpSize.x, invVpSize.y) * 2.0 / max(abs(proj_g[1][1]), 0.5);
                const float maxStep = clamp(pxWorld * 4.0, 0.004, 0.05);
                if (dot(dPx, dPx) <= maxStep * maxStep && dot(dPy, dPy) <= maxStep * maxStep)
                {
                  const float3 rawGeoN = cross(dPx, dPy);
                  if (dot(rawGeoN, rawGeoN) > 1e-12)
                  {
                    float3 candidateGeoN = normalize(rawGeoN);
                    if (dot(candidateGeoN, toCam) < 0.0) candidateGeoN = -candidateGeoN;
                    // Reject depth-discontinuity tilts that disagree with the G-buffer normal by more than 60 degrees.
                    if (dot(candidateGeoN, mrtNormal) >= 0.5)
                    {
                      geoN = candidateGeoN;
                    }
                  }
                }
              }
            }
          }
          normalsDecoded = true;
        }
        const float4 light = lights.position_radius[slot];
        const float4 depth = lights.depth[slot];
        const float invResolution = 1.0 / resolution;
        const float3 fromLight = worldPos - light.xyz;
        const float texelWorld = 2.0 * max(abs(fromLight.x), max(abs(fromLight.y), abs(fromLight.z))) / resolution;
        const float3 direction = fromLight + geoN * (texelWorld * biasTexels);
        const uint face = FalcomCubeMajorFace(direction);
        const float3 faceCoordinates = FalcomCubeFaceCoordinates(direction, face);
        const float major = faceCoordinates.z;
        if (major > depth.z && major < light.w && dot(fromLight, fromLight) > lights.clearance.y)
        {
          const float mrtNL = dot(toLamp / max(dist, 1e-6), mrtNormal);
          const float formVis = (formWrap > 0.0 ? smoothstep(0.0, formWrap, mrtNL) : 1.0);
          float litFraction = formVis;
          // Back hemisphere: formVis is exactly 0 there, so the combined fraction is 0 without any cube fetch.
          if (formWrap > 0.0 && mrtNL <= 0.0)
          {
            litFraction = 0.0;
          }
          else
          {
            FalcomCubeTapContext ctx;
            ctx.direction = direction;
            const float faceTexelWorld = 2.0 * major * invResolution;
            ctx.faceStepU = kFalcomCubeFaceU[face] * faceTexelWorld;
            ctx.faceStepV = kFalcomCubeFaceV[face] * faceTexelWorld;
            ctx.texelPosition = (faceCoordinates.xy / major * 0.5 + 0.5) * resolution - 0.5;
            ctx.normalFaceStep = float2(dot(geoN, ctx.faceStepU), dot(geoN, ctx.faceStepV));
            ctx.face = face;
            ctx.slotBaseSlice = (uint)slot * 6u;
            ctx.dynamicSliceOffset = lights.preview.z * 6u;
            ctx.resolution = resolution;
            ctx.invResolution = invResolution;
            ctx.maxTexelCoord = resolution - 1.001;
            ctx.major = major;
            ctx.facing = dot(geoN, direction);
            const float elev = -ctx.facing / max(length(direction), 1e-6);
            ctx.pullbackPerTexel = faceTexelWorld * kFalcomCubeMaxPlaneSlope * saturate(kFalcomCubeMaxPlaneSlope * elev);
            ctx.biasStep = texelWorld * biasTexels;
            ctx.biasOffsetFloor = 0.0;
            ctx.selfClearance = selfClearance;
            const float dynClearanceParam = lights.clearance.w;
            ctx.sampleDynamic = (dynClearanceParam >= -0.5);
            ctx.dynamicSelfClearance = max(selfClearance, max(dynClearanceParam, 0.0));
            ctx.depth = depth;
            ctx.nearFaceEdge = false;
            ctx.contactFixEnabled = contactFix >= 0.5f;
            // Filter radii stop at 1/32 of a face edge.
            const float maxRadius = resolution / 32.0;
            const float fixedRadius = min(blurRadius / texelWorld, maxRadius);
            bool blocked = true;
            bool deepUmbra = false;
            float radius = fixedRadius;
            if (softMode)
            {
              // Bias Floor biases every tap as if it lay at least the Fixed Radius from the centre, as for environment
              // receivers.
              ctx.biasOffsetFloor = (contactFix >= 0.5f && contactFix < 1.5f ? fixedRadius : 0.0);
              // Noise-free 5-tap search (centre plus four diagonals), so the penumbra is stable frame to frame.
              const float searchRadius = min(lightSize / texelWorld, maxRadius);
              const float s = min(searchRadius * 0.7, 3.0);
              ctx.nearFaceEdge = crossFace && s >= 0.5
                                 && (any(ctx.texelPosition < s) || any(ctx.texelPosition > (resolution - 1.0 - s)));
              float2 blockers = FalcomCubeBlockerTapOffset(cubeDepth, gatherSampler, ctx, float2(0.0, 0.0), 0.0);
              if (s >= 0.5)
              {
                const float diagonal = s * 1.41421356;
                blockers += FalcomCubeBlockerTapOffset(cubeDepth, gatherSampler, ctx, float2(s, s), diagonal);
                blockers += FalcomCubeBlockerTapOffset(cubeDepth, gatherSampler, ctx, float2(-s, s), diagonal);
                blockers += FalcomCubeBlockerTapOffset(cubeDepth, gatherSampler, ctx, float2(s, -s), diagonal);
                blockers += FalcomCubeBlockerTapOffset(cubeDepth, gatherSampler, ctx, float2(-s, -s), diagonal);
              }
              blocked = blockers.y > 0.0;
              const float blockerDistance = blockers.x / max(blockers.y, 1.0);
              radius = min(lightSize * max(major - blockerDistance, 0.0) / max(blockerDistance, depth.z) / texelWorld, maxRadius);
              if (contactFix >= 1.5f)
              {
                radius = max(radius, fixedRadius);
              }
              // Every texel of the 5-tap blocker search is occluded and the 3x3 filter fits inside it: treat as deep umbra.
              const float searchTexels = (s >= 0.5 ? 20.0 : 4.0);
              const float searchExtent = (s >= 0.5 ? s : 0.0);
              const float filterExtent = (radius < 0.5 ? 0.0 : clamp(radius * 0.5, 0.5, 1.35));
              deepUmbra = (blockers.y >= searchTexels && filterExtent <= searchExtent);
            }
            if (blocked)
            {
              float cubeLitFraction = 1.0;
              if (!deepUmbra)
              {
                if (radius < 0.5)
                {
                  ctx.nearFaceEdge = false;
                  cubeLitFraction = FalcomCubeFilterTapOffset(cubeDepth, cmpSampler, ctx, float2(0.0, 0.0), 0.0);
                }
                else
                {
                  // 3x3 Gaussian ([1,2,1] x [1,2,1] / 16): no Vogel dither, so character shadows do not sparkle.
                  const float step = clamp(radius * 0.5, 0.5, 1.35);
                  ctx.nearFaceEdge = crossFace
                                     && (any(ctx.texelPosition < step) || any(ctx.texelPosition > (resolution - 1.0 - step)));
                  float litSum = 0.0;
                  [unroll]
                  for (int iy = -1; iy <= 1; ++iy)
                  {
                    [unroll]
                    for (int ix = -1; ix <= 1; ++ix)
                    {
                      const float2 offset = float2(ix, iy) * step;
                      const float weight = (ix == 0 ? 2.0 : 1.0) * (iy == 0 ? 2.0 : 1.0);
                      litSum += weight * FalcomCubeFilterTapOffset(cubeDepth, cmpSampler, ctx, offset, length(offset));
                    }
                  }
                  cubeLitFraction = litSum * 0.0625;
                }
              }
              else
              {
                cubeLitFraction = 0.0;
              }
              litFraction = min(cubeLitFraction, formVis);
            }
          }
          if (celEdge.y < 1.0)
          {
            const float celThreshold = saturate(celEdge.x);
            const float celHalfWidth = max(celEdge.y, 0.01) * 0.5;
            litFraction = smoothstep(max(celThreshold - celHalfWidth, 0.0), min(celThreshold + celHalfWidth, 1.0), litFraction);
          }
          visibility = lerp(1.0, litFraction, saturate(charStrength) * shadowFade);
        }
      }
    }
    points += lamp.charaColor * falloff;
    shadowedPoints += lamp.charaColor * (falloff * visibility);
  }
  // Nothing shadowed: leave debugAccum.a at 1 so Shadow Mask stays white where slots cover the pixel.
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
  // The scene SH ambient is where the game's own clamp stops; adding it outside the min keeps a fully shadowed character
  // lifted by ambient instead of crushed to black.
  const float3 ambientFloor = max(ambientLight, 0.0);
  float factor;
  if (kaiLampMix) {
    const float3 lampLight = min(0.8 * (spots + points), 1.1);
    const float3 shadowedLampLight = min(0.8 * (spots + shadowedPoints), 1.1);
    factor = dot(min(max(shadowedLampLight, sunTerm), 1.1) + ambientFloor, luma)
             / max(dot(min(max(lampLight, sunTerm), 1.1) + ambientFloor, luma), 1e-4);
    // Lamp Shadow Over Sun: each lamp removes its additive share of sun + lamps, so a faint lamp barely darkens a sunlit
    // character; never lighter than the game's mix.
    if (shader_injection_data.ext_char_point_shadow_kai_lamp_share >= 0.5f) {
      factor = min(factor, dot(sunTerm + shadowedLampLight + ambientFloor, luma)
                              / max(dot(sunTerm + lampLight + ambientFloor, luma), 1e-4));
    }
  } else {
    const float3 others = sunTerm + spots;
    factor = dot(min(others + shadowedPoints, 1.0) + ambientFloor, luma)
             / max(dot(min(others + points, 1.0) + ambientFloor, luma), 1e-4);
  }
  factor = saturate(factor);
  debugAccum.a = min(debugAccum.a, factor);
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
