// ---- Created with 3Dmigoto v1.4.1 on Sun Mar 22 00:32:12 2026

struct DeferredParam
{
    float3 shadowColor;            // Offset:    0
    float emissive;                // Offset:   12
    float3 specularColor;          // Offset:   16
    float rimLightPower;           // Offset:   28
    float3 rimLightColor;          // Offset:   32
    float rimIntensity;            // Offset:   44
    float3 fresnels;               // Offset:   48
    float specularShadowFadeRatio; // Offset:   60
    float3 specularGlossinesses;   // Offset:   64
    float dynamicLightIntensity;   // Offset:   76
    float materialFogIntensity;    // Offset:   80
    float metalness;               // Offset:   84
    float roughness;               // Offset:   88
    float cryRefractionIndex;      // Offset:   92
    float cryFresnel;              // Offset:   96
    float cryBrightness;           // Offset:  100
    float cryBrightnessPower;      // Offset:  104
    float glowIntensity;           // Offset:  108
    float glowLumThreshold;        // Offset:  112
    float glowShadowFadeRatio;     // Offset:  116
    float ssaoIntensity;           // Offset:  120
    float translucency;            // Offset:  124
    float ssrDistance;             // Offset:  128
    uint flag;                     // Offset:  132
    float2 reserve;                // Offset:  136
};

struct OutlineShapeParam
{
    float4x4 mtx;                  // Offset:    0
    float4 color;                  // Offset:   64
    uint type;                     // Offset:   80
    float radius;                  // Offset:   84
    float2 gradation_size;         // Offset:   88
    float gradation_sharpness;     // Offset:   96
    float height_base;             // Offset:  100
    float height_width;            // Offset:  104
    float height_gradation_width;  // Offset:  108
    float fan_angle;               // Offset:  112
    float pad[3];                  // Offset:  116
};

struct LightParam
{
    float3 pos;                    // Offset:    0
    float radius;                  // Offset:   12
    float3 color;                  // Offset:   16
    float radiusInv;               // Offset:   28
    float3 charaColor;             // Offset:   32
    float attenuation;             // Offset:   44
    float3 vec;                    // Offset:   48
    float spotAngleInv;            // Offset:   60
    float attenuationAngle;        // Offset:   64
    float specularIntensity;       // Offset:   68
    float specularGlossiness;      // Offset:   72
    float scatterAnisotropy;       // Offset:   76
    float3 scatterColor;           // Offset:   80
    float scatterDensity;          // Offset:   92
    float translucency;            // Offset:   96
    int shadowmapIndex;            // Offset:  100
    float scatterOffset;           // Offset:  104
    float userParam;               // Offset:  108
};

struct LightIndexData
{
    int pointLightIndices[63];     // Offset:    0
    uint pointLightCount;          // Offset:  252
    int spotLightIndices[63];      // Offset:  256
    uint spotLightCount;           // Offset:  508
    int lightProbeIndices[14];     // Offset:  512
    uint lightProbeCount;          // Offset:  568
    float tileDepthInv;            // Offset:  572
};

cbuffer cb_scene : register(b0)
{
  float4x4 view_g : packoffset(c0);
  float4x4 viewInv_g : packoffset(c4);
  float4x4 proj_g : packoffset(c8);
  float4x4 projInv_g : packoffset(c12);
  float4x4 viewProj_g : packoffset(c16);
  float4x4 viewProjInv_g : packoffset(c20);
  float2 vpSize_g : packoffset(c24);
  float2 invVPSize_g : packoffset(c24.z);
  float3 lightColor_g : packoffset(c25);
  float disableMapObjNearFade_g : packoffset(c25.w);
  float3 lightDirection_g : packoffset(c26);
  float gameTime_g : packoffset(c26.w);
  float3 sceneShadowColor_g : packoffset(c27);
  int shadowmapCascadeCount_g : packoffset(c27.w);
  float3 windDirection_g : packoffset(c28);
  float sceneTime_g : packoffset(c28.w);
  float2 lightTileSizeInv_g : packoffset(c29);
  float fogNearDistance_g : packoffset(c29.z);
  float fogFadeRangeInv_g : packoffset(c29.w);
  float3 fogColor_g : packoffset(c30);
  float fogIntensity_g : packoffset(c30.w);
  float fogHeight_g : packoffset(c31);
  float fogHeightRangeInv_g : packoffset(c31.y);
  float windWaveTime_g : packoffset(c31.z);
  float windWaveFrequency_g : packoffset(c31.w);
  uint localLightProbeCount_g : packoffset(c32);
  float lightSpecularGlossiness_g : packoffset(c32.y);
  float lightSpecularIntensity_g : packoffset(c32.z);
  float localShadowResolutionInv_g : packoffset(c32.w);
  float4x4 ditherMtx_g : packoffset(c33);
  float4 lightProbe_g[9] : packoffset(c37);
  float3 chrLightDir_g : packoffset(c46);
  float windForce_g : packoffset(c46.w);
  float4 mapColor_g : packoffset(c47);
  float4 clipPlane_g : packoffset(c48);
  float2 resolutionScaling_g : packoffset(c49);
  float2 invShadowSize_g : packoffset(c49.z);
  float3 chrShadowColor_g : packoffset(c50);
  float shadowFadeNear_g : packoffset(c50.w);
  float4 frustumPlanes_g[6] : packoffset(c51);
  float3 shadowSplitDistance_g : packoffset(c57);
  float shadowFadeRangeInv_g : packoffset(c57.w);
  float4x4 shadowMtx_g[4] : packoffset(c58);
  float4x4 prevViewProj_g : packoffset(c74);
  float2 jitterDiff_g : packoffset(c78);
}

cbuffer cb_local : register(b2)
{
  float4 fadeBeginDistance_g : packoffset(c0);
  float4 fadeRangeInv_g : packoffset(c1);
  float density_g : packoffset(c2);
  float maxThickness_g : packoffset(c2.y);
  float depthThresholdNear_g : packoffset(c2.z);
  float depthThresholdFar_g : packoffset(c2.w);
  float densityByDepthDiffNear_g : packoffset(c3);
  float densityByDepthDiffFar_g : packoffset(c3.y);
  float2 uvClamp_g : packoffset(c3.z);
  float4 offsetsAndWeights[8] : packoffset(c4);
}

cbuffer cb_post_sky : register(b6)
{
  float3 incomingLight_g : packoffset(c0);
  float3 scatteringR_g : packoffset(c1);
  float3 scatteringM_g : packoffset(c2);
  float3 extinctionR_g : packoffset(c3);
  float3 extinctionM_g : packoffset(c4);
  float3 densityScaleHeight_g : packoffset(c5);
  float skyHorizonBottomLimit_g : packoffset(c5.w);
  float3 sunDirection_g : packoffset(c6);
  float skyHorizonTopLimit_g : packoffset(c6.w);
  float mieG_g : packoffset(c7);
  float distanceScale_g : packoffset(c7.y);
  float planetRadius_g : packoffset(c7.z);
  float atmosphereHeight_g : packoffset(c7.w);
  float sunIntensity_g : packoffset(c8);
  float skyLutNearOverFarClip_g : packoffset(c8.y);
  float skyLutCameraFarClip_g : packoffset(c8.z);
  float skyBrightness_g : packoffset(c8.w);
}

cbuffer cb_deferred : register(b4)
{
  uint outlineShapeCount_g : packoffset(c0);
  float2 shadowUVClamp_g : packoffset(c0.z);
  float4 outlineShapeMaskUVParam_g : packoffset(c1);
  float3 mapAOColor_g : packoffset(c2);
  float mapAOIntensity_g : packoffset(c2.w);
  float3 shadowEdgeColor_g : packoffset(c3);
  float shadowEdgeSharpness_g : packoffset(c3.w);
}

SamplerState samPoint_s : register(s0);
SamplerState samLinear_s : register(s1);
SamplerState SmplCube_s : register(s14);
SamplerState SmplLinearClamp_s : register(s15);
SamplerComparisonState SmplShadow_s : register(s13);
Texture2D<float4> colorTexture : register(t0);
Texture2D<uint4> mrtTexture0 : register(t1);
Texture2D<uint4> mrtTexture1 : register(t2);
Texture2D<uint2> mrtTexture2 : register(t3);
Texture2D<float4> depthTexture : register(t4);
Texture2D<float4> ssaoTexture : register(t5);
Texture2D<uint4> gtvbaoTexture : register(t22);  // GTVBAO AO (r32_uint, packed 0-255)
Texture2D<float4> vbgiTexture : register(t23);   // VBGI indirect diffuse (R16G16B16A16)
Texture2D<float4> cortaoBentTexture : register(t25);  // CORTAO bent normals (R8G8B8A8_SNORM: x occlusion, yzw view-space bent normal), M5
StructuredBuffer<DeferredParam> deferredParams_g : register(t6);
StructuredBuffer<OutlineShapeParam> outlineShapes_g : register(t7);
Texture2D<float4> outlineShapeMask : register(t8);
Texture2D<float4> shadowTexture : register(t9);
Texture2D<float4> outlinePrepareTexture : register(t10);
StructuredBuffer<LightParam> dynamicLights_g : register(t11);
StructuredBuffer<LightIndexData> lightIndices_g : register(t12);
StructuredBuffer<float4x4> spotShadowMatrices_g : register(t14);
TextureCube<float4> texEnvMap_g : register(t17);
Texture2DArray<float4> spotShadowMaps : register(t18);
Texture3D<float4> atmosphereInscatterLUT : register(t19);
Texture3D<float4> atmosphereExtinctionLUT : register(t20);
Texture2D<float4> texMirror_g : register(t21);
Texture2D<float4> texSSRMap_g : register(t24);
TextureCube<float4> dynCubeHistPosTex : register(t29);  // dynamic cube history world pos (.a = capture validity)
TextureCubeArray<float4> dynCubeProbeColorArray : register(t54);  // multi-probe captured colours (4 cubes / 24 slices)
TextureCubeArray<float4> dynCubeProbePosArray : register(t55);    // multi-probe captured world positions
StructuredBuffer<float4> dynCubeProbeOrigins : register(t56);     // xyz = probe origin WS, w = valid
TextureCube<float4> dynCubeVanillaTex : register(t30);  // game's vanilla cubemap (fallback layer)
Texture2D<float4> dynCubeSSRTex : register(t31);        // blurred SSR result (rgb=color, a=confidence)
Texture2D<float4> dynCubeSSRRawTex : register(t32);     // raw SSR result (debug 12)
Texture2D<float4> contactShadowTex : register(t34);     // Contact Shadows term + diagnostics (rgba8_unorm)
// t35 carries the IS-FAST volume for the local-light contact march. It cannot
// reuse t24: on Sora 1st that is texSSRMap_g, which the game samples.
Texture3D<float2> csIsfastNoise : register(t35);
// t36 is the scene depth for the local-light march. The game binds its own depth
// at t4; the shadow path takes its own binding to the same resource so the
// element type can be fixed in the shared helper (see shadows_common.hlsli).
Texture2D<float4> csDepthTex : register(t36);
// t40 is the local contact term (customshaders/shadows/contact_local.cs_5_0.hlsl; depth size): x point, z spot share of the lamp
// light the march blocks. Bound by DeployShadows while cs_contact_local_bound is set.
Texture2D<float4> csLocalContactTex : register(t40);
// WRV M1: t51..t53 are verified unbound by the game's lighting draw; the add-on binds a debug image here while
// WRV Debug View is active. Off leaves this view unbound and wrv_debug_bound at 0.
Texture2D<float4> wrvDebugTex : register(t53);
// WRV M2: t51 is the fused diffuse GI (rgba16_float, depth size): .rgb is the GI and .a the share of the hemisphere the
// GI trace hit. Bound while wrv_gi_bound.
Texture2D<float4> wrvGiTex : register(t51);
// WRV M3.1: t52 is the resolved specular reflection (rgb radiance, a coverage). Bound while wrv_spec_bound.
Texture2D<float4> wrvSpecTex : register(t52);

#include "../../../shared.h"
#include "../../../customshaders/shadows/shadows_common.hlsli"
#include "../../../customshaders/shadows/extended_point_shadows.hlsli"
#include "../../../customshaders/wrv/wrv_character.hlsli"
#include "../../../customshaders/wrv/wrv_lighting.hlsli"
// b9 / t41 / t43: Extended Shadows cube shadows for the point-light loops (extended_shadows_diag.hpp OnLightingDraw),
// bound while ext_point_shadow_bound is set: CubeLightConstants, the merged static + dynamic D16 cube depth array
// (slice = light slot * 6 + face, dynamic layer offset by the Local Light Budget * 6) and the per-frame t11 record index
// -> cube slot table (0 = not built: fall back to the position scan).
cbuffer cb_ext_cube_lights : register(b9)
{
  FalcomCubeShadowLights extCubeLights_g : packoffset(c0);
}
Texture2DArray<float> extCubeDepth_g : register(t41);
Buffer<int> extCubeRecordSlot_g : register(t43);
SamplerComparisonState extCubeCmpSampler_g : register(s10);
#include "../../../customshaders/cortao/cortao_specular_occlusion.hlsli"
#include "../../../customshaders/dyncube/dyncube_sample.hlsli"
#include "../../../customshaders/dyncube/dyncube_spatial.hlsli"
#include "../../../customshaders/dyncube/dyncube_resolve.hlsli"
#include "../../../reference/brdf.hlsli"


// 3Dmigoto declarations
#define cmp -


void main(
  float4 v0 : SV_Position0,
  float4 v1 : TEXCOORD0,
  out float4 o0 : SV_Target0,
  out uint4 o1 : SV_Target1,
  out uint2 o2 : SV_Target2)
{
  float4 r0,r1,r2,r3,r4,r5,r6,r7,r8,r9,r10,r11,r12,r13,r14,r15,r16,r17,r18,r19,r20,r21;
  uint4 bitmask, uiDest;
  float4 fDest;
  uint width, height, num_levels;
  // Captured here because the flag word in r1.z is consumed and overwritten long
  // before either output site, and the environment/character split needs it.
  // Sora reads "bit 3 CLEAR" as the character flag (inverted vs Kai's bit 8).
  float csIsCharacter = 0.0;

  r0.xyzw = colorTexture.SampleLevel(samPoint_s, v1.xy, 0).xyzw;
  mrtTexture0.GetDimensions(0, fDest.x, fDest.y, fDest.z);
  r1.xy = fDest.xy;
  r1.xy = v1.xy * r1.xy;
  r1.xy = (int2)r1.xy;
  r1.zw = float2(0,0);
  r1.xyz = mrtTexture0.Load(r1.xyz).xyw;
  const uint cortaoMrtFlags = (uint)r1.z;  // CORTAO M5: mrtTexture0.w flag word (bit 15 = the mod's foliage marker)
  mrtTexture1.GetDimensions(0, fDest.x, fDest.y, fDest.z);
  r2.xy = fDest.xy;
  r2.xy = v1.xy * r2.xy;
  r2.xy = (int2)r2.xy;
  r2.zw = float2(0,0);
  r2.xyzw = mrtTexture1.Load(r2.xyz).xyzw;
  mrtTexture2.GetDimensions(0, fDest.x, fDest.y, fDest.z);
  r3.xy = fDest.xy;
  r3.xy = v1.xy * r3.xy;
  r3.xy = (int2)r3.xy;
  r3.zw = float2(0,0);
  r3.xy = mrtTexture2.Load(r3.xyz).xy;

  // A missing t53 (nothing bound, or a failed debug-target allocation) must read as neutral, never as a black frame.
  uint wrvDebugWidth, wrvDebugHeight;
  wrvDebugTex.GetDimensions(wrvDebugWidth, wrvDebugHeight);
  const bool wrvDebugAvailable = wrvDebugWidth > 0u && wrvDebugHeight > 0u;
  // WRV M1 debug view: replace the lighting output with the WRV image while the add-on has t53 bound.
  if (shader_injection_data.wrv_debug_bound > 0.5 && wrvDebugAvailable) {
    o0 = float4(wrvDebugTex.SampleLevel(samPoint_s, v1.xy, 0).rgb, 1.0);
    o1 = (uint4)r2;
    o2 = (uint2)r3.xy;
    return;
  }

  // Sample AO: always read vanilla SSAO first, then conditionally
  // replace only the .x channel with GTVBAO (kai-vanillaplus pattern).
  float3 ssao_sample = ssaoTexture.SampleLevel(samLinear_s, v1.xy, 0).xyz;
  bool GTVBAO_bound = shader_injection_data.gtvbao_dedicated_bound > 0.5f;

  float3 ao_sample = ssao_sample;
  if (GTVBAO_bound) {
    uint width, height;
    gtvbaoTexture.GetDimensions(width, height);
    uint2 texel = uint2(saturate(v1.xy) * float2(width, height));
    uint4 GTVBAO_raw = gtvbaoTexture.Load(int3(texel, 0));
    float GTVBAO_ao = float(GTVBAO_raw.x) / 255.0;

    int fix = (int)shader_injection_data.gtvbao_fix_experimental;
    if (fix == 1) {
      ao_sample.x = 1.0;  // Neutral: test if veil is from AO value
    } else if (fix == 2) {
      ao_sample.x = float(GTVBAO_raw.x) / 255.0;  // Full uint, no 0xFF mask
    } else if (fix == 3) {
      ao_sample.x = 1.0 - GTVBAO_ao;  // Inverted encoding
    } else if (fix == 4) {
      ao_sample = float3(GTVBAO_ao, GTVBAO_ao, GTVBAO_ao);  // All channels GTVBAO
    } else {
      ao_sample.x = GTVBAO_ao;  // Default current
    }
  }
  r4.xyz = ao_sample;

  // ── Cached VBGI: sample & process once, reused at all sites (Kai-style optimization) ──
  float3 cachedVBGI = float3(0, 0, 0);
  float cachedVBGILuma = 0;
  if (shader_injection_data.gtvbao_vbgi_bound > 0.5f) {
    cachedVBGI = vbgiTexture.SampleLevel(samPoint_s, v1.xy, 0).rgb * r0.xyz * shader_injection_data.vbgi_intensity;
    cachedVBGILuma = dot(cachedVBGI, float3(0.333, 0.333, 0.333));
  }

  // Reduce AO where indirect light exists
  if (shader_injection_data.vbgi_reduce_ao > 0.5f && shader_injection_data.gtvbao_vbgi_bound > 0.5f) {
    r4.x = lerp(r4.x, 1.0, saturate(cachedVBGILuma * shader_injection_data.vbgi_reduce_ao_strength));
  }

  // —— GTVBAO Debug View ——
  // Scaled for HDR: raw 0-1 AO values would be blinding without scaling.
  // CORTAO Ambient Only (M6c), declared here for the M6d AO Target view: non-character pixels (mrtTexture0.w bit 3 set,
  // the csIsCharacter test) and CORTAO filling t22.
  const bool cortaoAmbientOnly = shader_injection_data.cortao_ambient_only > 0.5f && shader_injection_data.gtvbao_dedicated_bound > 0.5f
                                 && (cortaoMrtFlags & 8u) != 0u;
  // CORTAO M9: character AO with the Ambient AO Strength, 1 - saturate((1 - ao) * s), before Char Mask. CORTAO in t22 only,
  // character pixels only; skipped at 1.0 so the default is bit-identical. Also read by debug mode 41.
  const bool cortaoCharScale = shader_injection_data.cortao_ambient_only > 0.5f && shader_injection_data.gtvbao_dedicated_bound > 0.5f
                               && (cortaoMrtFlags & 8u) == 0u && shader_injection_data.cortao_ambient_strength != 1.0f;
  const float cortaoCharAo = cortaoCharScale ? 1.0 - saturate((1.0 - r4.x) * shader_injection_data.cortao_ambient_strength) : r4.x;
  if (shader_injection_data.gtvbao_debug_view > 0.5f) {
    int mode = (int)shader_injection_data.gtvbao_debug_view;
    float hdr_scale = 0.3;
    if (mode == 1) {
      // AO Only: gray for visibility
      o0.rgb = float3(ao_sample.x * hdr_scale, ao_sample.x * hdr_scale, ao_sample.x * hdr_scale);
      o0.a = 1.0; o1.xyzw = r2.xyzw; o2.xy = r3.xy; return;
    }
    if (mode == 40) {
      // CORTAO AO Target (M6d): the applied AO value r4.x coloured by where it is applied. Green = ambient term only
      // (Ambient Only), grey = whole lit colour (game path), blue = character path.
      float3 aoTarget = r4.xxx;
      if (cortaoAmbientOnly) aoTarget = float3(0.0, r4.x, 0.0);
      else if ((cortaoMrtFlags & 8u) == 0u) aoTarget = float3(0.0, 0.0, 1.0);
      o0.rgb = aoTarget * hdr_scale;
      o0.a = 1.0; o1.xyzw = r2.xyzw; o2.xy = r3.xy; return;
    }
    if ((mode == 41 || mode == 42 || mode == 43 || mode == 44) && (cortaoMrtFlags & 8u) == 0u) {
      // CORTAO Ambient AO (M6f/M9): characters never reach the environment ambient add. Mode 41 shows the character AO value
      // with the Ambient AO Strength (before Char Mask); modes 42 and 43 stay black (no such term on characters).
      o0.rgb = (mode == 41 || mode == 44) ? saturate(cortaoCharAo).xxx * 0.3 : float3(0.0, 0.0, 0.0);
      o0.a = 1.0; o1.xyzw = r2.xyzw; o2.xy = r3.xy; return;
    }
    if (mode >= 22 && mode <= 38) {
      // GTVBAO compute debug views: the compute pass wrote them into the debug UAV, pushed to t23.
      // Magenta when that push did not happen this frame.
      if (shader_injection_data.gtvbao_mrt_normal_debug < 0.5f) {
        o0.rgb = float3(1.0, 0.0, 1.0);
      } else {
        o0.rgb = vbgiTexture.SampleLevel(samLinear_s, v1.xy, 0).rgb * hdr_scale;
      }
      o0.a = 1.0; o1.xyzw = r2.xyzw; o2.xy = r3.xy; return;
    }
  }
  // Extended Shadows: per-pixel turn of the point-shadow filter disk, from the IS-FAST volume at t35 that the host pushes
  // with cs_noise_frame while ext_point_shadow_bound is set; 0.5 (a fixed disk) when the volume is unavailable.
  const float extPointRotation =
      (shader_injection_data.ext_point_shadow_bound > 0.5f && shader_injection_data.cs_noise_frame >= 0.0f)
          ? FalcomSampleISFAST(csIsfastNoise, samPoint_s, uint2(v0.xy), (uint)shader_injection_data.cs_noise_frame,
                               128.0, 32.0,
                               shader_injection_data.shadow_isfast_spatial_scale,
                               shader_injection_data.shadow_isfast_temporal_speed,
                               shader_injection_data.shadow_isfast_seed_offset,
                               shader_injection_data.shadow_isfast_texture_loaded)
          : 0.5;
  // Extended Shadows: Point Shadow Debug View term (FalcomExtPointShadow).
  float4 extPointShadowDebug = float4(0, 0, 0, 1);
  bool is_character_pixel = (((uint)r1.z & 8u) == 0u);
  csIsCharacter = is_character_pixel ? 1.0 : 0.0;
  if (cortaoCharScale) r4.x = cortaoCharAo;  // CORTAO M9: the game character AO tint and the Char Mask multiply both read r4.x
  // WRV M2 macro AO: t53 carries denoised AO (r) and sky visibility (g) while wrv_ao_bound is set and no debug view owns
  // t53. Hybrid Macro only lowers the existing AO (min, never a second multiply); Unified replaces it. M2.7d: environment
  // only; characters take their own macro and micro amounts through wrv_char_ao on the character path below.
  if (shader_injection_data.wrv_ao_bound > 0.5f && shader_injection_data.wrv_debug_bound < 0.5f
      && shader_injection_data.wrv_ao_mode > 0.5f && (cortaoMrtFlags & 8u) != 0u && wrvDebugAvailable) {
    const float2 wrvAoSky = wrvDebugTex.SampleLevel(samPoint_s, v1.xy, 0).rg;
    float wrvAo = pow(saturate(wrvAoSky.x), shader_injection_data.wrv_ao_strength);
    wrvAo *= lerp(1.0, saturate(wrvAoSky.y), saturate(shader_injection_data.wrv_ao_sky_weight) * 0.5);
    if ((cortaoMrtFlags & 0x8000u) != 0u) {
      wrvAo = lerp(1.0, wrvAo, saturate(shader_injection_data.wrv_ao_foliage_value));
    }
    if (shader_injection_data.wrv_ao_mode > 1.5f) {
      r4.x = wrvAo;
    } else {
      r4.x = min(r4.x, wrvAo);
    }
  }
  uint2 mrt0_xy_raw = (uint2)r1.xy;
  r1.w = (int)r1.z & 8;
  if (r1.w == 0) {
    // Extended Shadows M4.2: as Sora 2nd M4.1 (lighting_0xCA3D8596), before r0 feeds the AO tint below. This shader reads
    // depth only after the character branch, so the world position is reconstructed here the same way; the bound and
    // toggle checks skip that work while Character Point Shadows cannot apply.
    if (((uint)r1.z & 1u) != 0u && shader_injection_data.ext_point_shadow_bound > 0.5f
        && shader_injection_data.ext_char_point_shadow > 0.5f) {
      const float extCharCenterDepth = depthTexture.SampleLevel(samPoint_s, v1.xy, 0).x;
      const float4 extCharClip = float4(v1.zw * float2(2, -2) + float2(-1, 1), extCharCenterDepth, 1);
      const float4 extCharWorld = float4(dot(extCharClip, viewProjInv_g._m00_m10_m20_m30), dot(extCharClip, viewProjInv_g._m01_m11_m21_m31),
                                         dot(extCharClip, viewProjInv_g._m02_m12_m22_m32), dot(extCharClip, viewProjInv_g._m03_m13_m23_m33));
      const float4 extCharPosition = extCharWorld / extCharWorld.w;
      const float2 extCharDepthStep = invVPSize_g * resolutionScaling_g;
      const float4 extCharNeighborDepths = float4(
          depthTexture.SampleLevel(samPoint_s, v1.xy + float2(-extCharDepthStep.x, 0.0), 0).x,
          depthTexture.SampleLevel(samPoint_s, v1.xy + float2( extCharDepthStep.x, 0.0), 0).x,
          depthTexture.SampleLevel(samPoint_s, v1.xy + float2(0.0, -extCharDepthStep.y), 0).x,
          depthTexture.SampleLevel(samPoint_s, v1.xy + float2(0.0,  extCharDepthStep.y), 0).x);
      r0.xyz *= FalcomExtCharPointShadow(dynamicLights_g, lightIndices_g, v0.xy, lightTileSizeInv_g,
                                         dot(view_g._m02_m12_m22_m32, extCharPosition), extCharPosition.xyz, mrt0_xy_raw,
                                         lerp(chrShadowColor_g, lightColor_g,
                                              shadowTexture.SampleLevel(samLinear_s, min(shadowUVClamp_g.xy, v1.xy), 0).x * 0.75 + 0.25),
                                         max(lightProbe_g[0].xyz, 0.0), extCharCenterDepth, extCharNeighborDepths,
                                         v1.zw, invVPSize_g, extCubeRecordSlot_g, extCubeLights_g, extCubeDepth_g,
                                         samPoint_s, extCubeCmpSampler_g, extPointShadowDebug);
    }
    r5.yz = (uint2)r3.xx >> int2(5,10);
    r5.x = r3.x;
    r5.xyz = (int3)r5.xyz & int3(31,31,31);
    r5.xyz = (uint3)r5.xyz;
    r6.x = 0.0322580636;
    r6.yz = r0.yz;
    r5.xyz = r6.xyz * r5.xyz;
    r1.w = (int)r1.z & 1;
    if (r1.w != 0) {
      r6.x = r0.x;
      r6.yz = float2(0.0322580636,0.0322580636);
      r7.xyz = r6.xyz * r5.xyz;
      // Vanilla used ao.y * ao.z here: ssao.z is the ENGINE's own screen-space
      // character shadow, and it is exactly what "Character Shadowing -> Mode"
      // drives. With the engine mode off, the Contact Shadow compute
      // pass owns character shadowing, so only the AO term is kept. Folding it
      // into this weight (as vanilla did) cannot darken the AO itself or
      // double-count against the GTVBAO character mask.
      r1.w = r4.y;
      if (shader_injection_data.char_shadow_mode >= 0.5f) {
        r1.w *= saturate(r4.z);
      }
      r4.yzw = -r6.xyz * r5.xyz + r0.xyz;
      r6.xyz = r1.www * r4.yzw + r7.xyz;
      r1.w = (int)r1.z & 4;
      float outlineScale = saturate(shader_injection_data.character_outline_thickness);
      if (r1.w == 0 && outlineScale > 0.0f) {
        r3.zw = outlinePrepareTexture.SampleLevel(samPoint_s, v1.xy, 0).xy;
        r7.x = r3.z;
        r7.yw = float2(1,1);
        r1.w = dot(projInv_g._m22_m32, r7.xy);
        r3.z = dot(projInv_g._m23_m33, r7.xy);
        r1.w = r1.w / r3.z;
        r8.xyzw = -fadeBeginDistance_g.xyzw + -r1.wwww;
        r8.xyzw = saturate(fadeRangeInv_g.xyzw * r8.xyzw);
        r9.xy = maxThickness_g;
        r9.z = densityByDepthDiffNear_g;
        r10.x = 1 + -r9.x;
        r10.y = depthThresholdFar_g + -r9.y;
        r10.z = densityByDepthDiffFar_g + -r9.z;
        r4.yzw = r8.yzw * r10.xyz + r9.xyz;
        r4.y *= outlineScale; // Scale all eight outline sample offsets.
        r5.yz = offsetsAndWeights[0].xy * r4.yy + v1.xy;
        r5.yz = min(uvClamp_g.xy, r5.yz);
        r7.xz = outlinePrepareTexture.SampleLevel(samLinear_s, r5.yz, 0).yx;
        r3.z = dot(projInv_g._m22_m32, r7.zw);
        r5.y = dot(projInv_g._m23_m33, r7.zw);
        r3.z = r3.z / r5.y;
        r5.y = cmp(r7.x < 0);
        r3.z = -r3.z + r1.w;
        r5.z = cmp(r3.z >= 0);
        r5.z = r5.z ? 1.000000 : 0;
        r5.w = cmp(r3.z >= r4.z);
        r9.x = r5.w ? 1.000000 : 0;
        r5.w = -r7.x + r3.w;
        r7.x = cmp(abs(r5.w) >= 0.0299999993);
        r7.x = r7.x ? 1.000000 : 0;
        r9.y = r5.z * r7.x + r9.x;
        r7.z = abs(r3.z);
        r7.w = r5.z * abs(r5.w) + r7.z;
        r5.zw = offsetsAndWeights[1].xy * r4.yy + v1.xy;
        r5.zw = min(uvClamp_g.xy, r5.zw);
        r5.zw = outlinePrepareTexture.SampleLevel(samLinear_s, r5.zw, 0).xy;
        r10.x = r5.z;
        r10.yw = float2(1,1);
        r3.z = dot(projInv_g._m22_m32, r10.xy);
        r5.z = dot(projInv_g._m23_m33, r10.xy);
        r3.z = r3.z / r5.z;
        r5.z = cmp(r5.w < 0);
        r5.y = (int)r5.y | (int)r5.z;
        r3.z = -r3.z + r1.w;
        r5.z = cmp(r3.z >= 0);
        r5.z = r5.z ? 1.000000 : 0;
        r7.x = cmp(r3.z >= r4.z);
        r7.x = r7.x ? 1.000000 : 0;
        r5.w = -r5.w + r3.w;
        r8.y = cmp(abs(r5.w) >= 0.0299999993);
        r8.y = r8.y ? 1.000000 : 0;
        r7.y = r5.z * r8.y + r7.x;
        r7.xy = offsetsAndWeights[1].zz * r7.xy;
        r7.xy = r9.xy * offsetsAndWeights[0].zz + r7.xy;
        r8.z = abs(r3.z);
        r8.w = r5.z * abs(r5.w) + r8.z;
        r5.zw = max(r8.zw, r7.zw);
        r7.zw = offsetsAndWeights[2].xy * r4.yy + v1.xy;
        r7.zw = min(uvClamp_g.xy, r7.zw);
        r10.xz = outlinePrepareTexture.SampleLevel(samLinear_s, r7.zw, 0).yx;
        r3.z = dot(projInv_g._m22_m32, r10.zw);
        r7.z = dot(projInv_g._m23_m33, r10.zw);
        r3.z = r3.z / r7.z;
        r7.z = cmp(r10.x < 0);
        r5.y = (int)r5.y | (int)r7.z;
        r3.z = -r3.z + r1.w;
        r7.z = cmp(r3.z >= 0);
        r7.z = r7.z ? 1.000000 : 0;
        r7.w = cmp(r3.z >= r4.z);
        r9.x = r7.w ? 1.000000 : 0;
        r7.w = -r10.x + r3.w;
        r8.y = cmp(abs(r7.w) >= 0.0299999993);
        r8.y = r8.y ? 1.000000 : 0;
        r9.y = r7.z * r8.y + r9.x;
        r7.xy = r9.xy * offsetsAndWeights[2].zz + r7.xy;
        r8.z = abs(r3.z);
        r8.w = r7.z * abs(r7.w) + r8.z;
        r5.zw = max(r8.zw, r5.zw);
        r7.zw = offsetsAndWeights[3].xy * r4.yy + v1.xy;
        r7.zw = min(uvClamp_g.xy, r7.zw);
        r7.zw = outlinePrepareTexture.SampleLevel(samLinear_s, r7.zw, 0).xy;
        r9.x = r7.z;
        r9.yw = float2(1,1);
        r3.z = dot(projInv_g._m22_m32, r9.xy);
        r7.z = dot(projInv_g._m23_m33, r9.xy);
        r3.z = r3.z / r7.z;
        r7.z = cmp(r7.w < 0);
        r5.y = (int)r5.y | (int)r7.z;
        r3.z = -r3.z + r1.w;
        r7.z = cmp(r3.z >= 0);
        r7.z = r7.z ? 1.000000 : 0;
        r8.y = cmp(r3.z >= r4.z);
        r10.x = r8.y ? 1.000000 : 0;
        r7.w = -r7.w + r3.w;
        r8.y = cmp(abs(r7.w) >= 0.0299999993);
        r8.y = r8.y ? 1.000000 : 0;
        r10.y = r7.z * r8.y + r10.x;
        r7.xy = r10.xy * offsetsAndWeights[3].zz + r7.xy;
        r8.z = abs(r3.z);
        r8.w = r7.z * abs(r7.w) + r8.z;
        r5.zw = max(r8.zw, r5.zw);
        r7.zw = offsetsAndWeights[4].xy * r4.yy + v1.xy;
        r7.zw = min(uvClamp_g.xy, r7.zw);
        r9.xz = outlinePrepareTexture.SampleLevel(samLinear_s, r7.zw, 0).yx;
        r3.z = dot(projInv_g._m22_m32, r9.zw);
        r7.z = dot(projInv_g._m23_m33, r9.zw);
        r3.z = r3.z / r7.z;
        r7.z = cmp(r9.x < 0);
        r5.y = (int)r5.y | (int)r7.z;
        r3.z = -r3.z + r1.w;
        r7.z = cmp(r3.z >= 0);
        r7.z = r7.z ? 1.000000 : 0;
        r7.w = cmp(r3.z >= r4.z);
        r10.x = r7.w ? 1.000000 : 0;
        r7.w = -r9.x + r3.w;
        r8.y = cmp(abs(r7.w) >= 0.0299999993);
        r8.y = r8.y ? 1.000000 : 0;
        r10.y = r7.z * r8.y + r10.x;
        r7.xy = r10.xy * offsetsAndWeights[4].zz + r7.xy;
        r8.z = abs(r3.z);
        r8.w = r7.z * abs(r7.w) + r8.z;
        r5.zw = max(r8.zw, r5.zw);
        r7.zw = offsetsAndWeights[5].xy * r4.yy + v1.xy;
        r7.zw = min(uvClamp_g.xy, r7.zw);
        r7.zw = outlinePrepareTexture.SampleLevel(samLinear_s, r7.zw, 0).xy;
        r9.x = r7.z;
        r9.yw = float2(1,1);
        r3.z = dot(projInv_g._m22_m32, r9.xy);
        r7.z = dot(projInv_g._m23_m33, r9.xy);
        r3.z = r3.z / r7.z;
        r7.z = cmp(r7.w < 0);
        r5.y = (int)r5.y | (int)r7.z;
        r3.z = -r3.z + r1.w;
        r7.z = cmp(r3.z >= 0);
        r7.z = r7.z ? 1.000000 : 0;
        r8.y = cmp(r3.z >= r4.z);
        r10.x = r8.y ? 1.000000 : 0;
        r7.w = -r7.w + r3.w;
        r8.y = cmp(abs(r7.w) >= 0.0299999993);
        r8.y = r8.y ? 1.000000 : 0;
        r10.y = r7.z * r8.y + r10.x;
        r7.xy = r10.xy * offsetsAndWeights[5].zz + r7.xy;
        r8.z = abs(r3.z);
        r8.w = r7.z * abs(r7.w) + r8.z;
        r5.zw = max(r8.zw, r5.zw);
        r7.zw = offsetsAndWeights[6].xy * r4.yy + v1.xy;
        r7.zw = min(uvClamp_g.xy, r7.zw);
        r9.xz = outlinePrepareTexture.SampleLevel(samLinear_s, r7.zw, 0).yx;
        r3.z = dot(projInv_g._m22_m32, r9.zw);
        r7.z = dot(projInv_g._m23_m33, r9.zw);
        r3.z = r3.z / r7.z;
        r7.z = cmp(r9.x < 0);
        r5.y = (int)r5.y | (int)r7.z;
        r3.z = -r3.z + r1.w;
        r7.z = cmp(r3.z >= 0);
        r7.z = r7.z ? 1.000000 : 0;
        r7.w = cmp(r3.z >= r4.z);
        r10.x = r7.w ? 1.000000 : 0;
        r7.w = -r9.x + r3.w;
        r8.y = cmp(abs(r7.w) >= 0.0299999993);
        r8.y = r8.y ? 1.000000 : 0;
        r10.y = r7.z * r8.y + r10.x;
        r7.xy = r10.xy * offsetsAndWeights[6].zz + r7.xy;
        r8.z = abs(r3.z);
        r8.w = r7.z * abs(r7.w) + r8.z;
        r5.zw = max(r8.zw, r5.zw);
        r7.zw = offsetsAndWeights[7].xy * r4.yy + v1.xy;
        r7.zw = min(uvClamp_g.xy, r7.zw);
        r7.zw = outlinePrepareTexture.SampleLevel(samLinear_s, r7.zw, 0).xy;
        r9.x = r7.z;
        r9.y = 1;
        r3.z = dot(projInv_g._m22_m32, r9.xy);
        r4.y = dot(projInv_g._m23_m33, r9.xy);
        r3.z = r3.z / r4.y;
        r4.y = cmp(r7.w < 0);
        r4.y = (int)r5.y | (int)r4.y;
        r1.w = -r3.z + r1.w;
        r3.z = cmp(r1.w >= 0);
        r3.z = r3.z ? 1.000000 : 0;
        r4.z = cmp(r1.w >= r4.z);
        r9.x = r4.z ? 1.000000 : 0;
        r3.w = -r7.w + r3.w;
        r4.z = cmp(abs(r3.w) >= 0.0299999993);
        r4.z = r4.z ? 1.000000 : 0;
        r9.y = r3.z * r4.z + r9.x;
        r7.xy = r9.xy * offsetsAndWeights[7].zz + r7.xy;
        r8.z = abs(r1.w);
        r8.w = r3.z * abs(r3.w) + r8.z;
        r7.zw = max(r8.zw, r5.zw);
        r3.zw = r4.yy ? r7.xz : r7.yw;
        r7.yw = (uint2)r2.zw >> int2(4,4);
        r7.xz = r2.zw;
        r7.xyzw = (int4)r7.xyzw & int4(15,15,15,15);
        r7.xyzw = (uint4)r7.xyzw;
        r6.w = 0.0666666701;
        r9.xyzw = r7.xyzw * r6.xyzw;
        r1.w = cmp(0 < r7.w);
        r3.w = min(r3.w, r4.w);
        r3.w = r3.w / r4.w;
        r3.w = log2(r3.w);
        r3.w = 1.25 * r3.w;
        r3.w = exp2(r3.w);
        r3.z = r3.z * r3.z;
        r3.z = r3.z * r9.w;
        r3.z = density_g * r3.z;
        r3.z = r3.z * shader_injection_data.char_outline_intensity;
        r3.z = min(1, r3.z);
        r3.z = r3.z * r3.w;
        r3.w = 1 + -r8.x;
        r3.z = r3.z * r3.w;
        r4.yzw = r9.xyz * float3(0.0666666701,0.0666666701,0.0666666701) + -r6.xyz;
        r4.yzw = r3.zzz * r4.yzw + r6.xyz;
        r6.xyz = r1.www ? r4.yzw : r6.xyz;
      }
    } else {
      r1.w = 1 + -r4.x;
      r1.w = r5.x * r1.w;
      r4.yzw = r0.xyz * mapAOColor_g.xyz + -r0.xyz;
      r6.xyz = r1.www * r4.yzw + r0.xyz;
    }
    // The SSAO pass writes the ENGINE's own screen-space character shadow into the
    // AO target's .z channel (games/sora1st/ssao r4.z, which survives into o0.z on both the
    // GTVBAO early-out and the temporal blend). It is consumed by the character AO
    // weight above when "Character Shadowing -> Mode" selects the engine path; the
    // retired SSS raymarch that used to drive it is gone from every game.
    // GTVBAO on characters — apply bitmask AO to character pixels
    if (is_character_pixel && shader_injection_data.char_gtvbao_mode > 0.5f
        && shader_injection_data.gtvbao_dedicated_bound > 0.5f) {
      float gtvbaoCharMask = saturate(shader_injection_data.char_gtvbao_mask_strength);
      float gtvbaoAO = lerp(r4.x, 1.0, gtvbaoCharMask);
      r6.xyz *= gtvbaoAO;
    }

    // Probe ambient debug — show lightProbe_g[0] DC term (indoor/outdoor signal)
    if (shader_injection_data.vbgi_cascade_debug > 0.5f) {
      float3 probeAmbient = lightProbe_g[0].xyz;
      r6.xyz = probeAmbient * 0.5;
      r6.w = r0.w;
      o0.xyzw = r6.xyzw;
      o1.xyzw = r2.xyzw;
      o2.xy = r3.xy;
      return;
    }

    r6.w = r0.w;
    // WRV M2.7d character AO: this path returns before the environment AO hook above, so the t53 macro/detail term is
    // applied to the game colour here, before the WRV bounce is added and independently of it.
    if (shader_injection_data.wrv_char_ao > 0.5f && shader_injection_data.wrv_ao_bound > 0.5f
        && shader_injection_data.wrv_debug_bound < 0.5f && wrvDebugAvailable) {
      r6.xyz *= saturate(wrvDebugTex.SampleLevel(samPoint_s, v1.xy, 0).r);
    }
    // Early return BEFORE the sun composite at 1152, and r6.xyz is built from the
    // character/SSGI/GI terms with no isolable sun contribution. Contact is
    // therefore not applied here: attaching it to the final colour instead is the
    // bug that put contact shadows in interiors.
    // WRV M2 character GI: forward characters receive the bounce through their albedo. This path returns before any fog
    // term is computed and the game itself leaves these characters unfogged here, so no transmittance is folded in.
    if (shader_injection_data.wrv_gi_bound > 0.5f && all(resolutionScaling_g == float2(1.0, 1.0))) {
      const float4 wrvCharGi = wrvGiTex.SampleLevel(samPoint_s, v1.xy, 0);
      // M2.7c: remove the estimated probe ambient from the game colour first, so the bounce is added on top of it only.
      if (shader_injection_data.wrv_char_ambient_replace > 0.0f && (cortaoMrtFlags & 1u) != 0u) {
        r6.xyz *= WrvCharacterAmbientKeep(lightProbe_g[0].xyz,
                                          lerp(chrShadowColor_g, lightColor_g,
                                               shadowTexture.SampleLevel(samLinear_s, min(shadowUVClamp_g.xy, v1.xy), 0).x
                                                       * 0.75 + 0.25),
                                          wrvCharGi.a);
      }
      r6.xyz += wrvCharGi.rgb * r0.xyz * max(shader_injection_data.wrv_char_gi_strength, 0.0)
              * shader_injection_data.wrv_gi_intensity;
    }
    o0.xyz = FalcomApplyShadowTerms(r6.xyz, v1.xy, csIsCharacter > 0.5, samPoint_s,
                                    contactShadowTex);
    // VBGI (M7.5): added after the shadow terms; Character Mask Strength scales it on this (character) path.
    if (shader_injection_data.gtvbao_vbgi_bound > 0.5f) {
      o0.xyz += cachedVBGI * (1.0 - saturate(shader_injection_data.char_gtvbgi_mask_strength));
    }
    if (shader_injection_data.ext_point_shadow_debug > 0.5f) o0.rgb = FalcomExtPointShadowDebugColor(extPointShadowDebug);
    o0.w = r6.w;
    o1.xyzw = r2.xyzw;
    o2.xy = r3.xy;
    return;
  }
  r5.z = depthTexture.SampleLevel(samPoint_s, v1.xy, 0).x;
  r5.xy = v1.zw * float2(2,-2) + float2(-1,1);
  r5.w = 1;
  r6.x = dot(r5.xyzw, viewProjInv_g._m00_m10_m20_m30);
  r6.y = dot(r5.xyzw, viewProjInv_g._m01_m11_m21_m31);
  r6.z = dot(r5.xyzw, viewProjInv_g._m02_m12_m22_m32);
  r6.w = dot(r5.xyzw, viewProjInv_g._m03_m13_m23_m33);
  r5.xyzw = r6.xyzw / r6.wwww;
  r3.zw = min(shadowUVClamp_g.xy, v1.xy);
  r0.w = shadowTexture.SampleLevel(samLinear_s, r3.zw, 0).x;
  r1.xy = (uint2)r1.xy;
  r6.zw = r1.xy * float2(3.05180438e-05,3.05180438e-05) + float2(-1,-1);
  r1.x = 3.14159274 * r6.z;
  sincos(r1.x, r1.x, r7.x);
  r1.y = r6.w * r6.w;
  r1.w = -r6.w * r6.w + 1;
  r1.w = sqrt(r1.w);
  r6.x = r7.x * r1.w;
  r6.y = r1.x * r1.w;
  r2.xyzw = (uint4)r2.xyzw;
  r7.xyzw = float4(0.00392156886,0.00392156886,0.00392156886,0.00392156886) * r2.wxyz;
  r2.yz = (uint2)r3.yy >> int2(5,10);
  r2.x = r3.y;
  r2.xyz = (int3)r2.xyz & int3(31,31,31);
  r2.xyz = (uint3)r2.xyz;
  r3.yzw = float3(0.0322580636,0.0322580636,0.0322580636) * r2.xyz;
  r1.x = min(0x00004e1f, (uint)r3.x);
  r8.x = deferredParams_g[r1.x].shadowColor.x;
  r8.y = deferredParams_g[r1.x].shadowColor.y;
  r8.z = deferredParams_g[r1.x].shadowColor.z;
  r8.w = deferredParams_g[r1.x].emissive;
  r9.x = deferredParams_g[r1.x].specularColor.x;
  r9.y = deferredParams_g[r1.x].specularColor.y;
  r9.z = deferredParams_g[r1.x].specularColor.z;
  r9.w = deferredParams_g[r1.x].rimLightPower;
  r10.x = deferredParams_g[r1.x].rimLightColor.x;
  r10.y = deferredParams_g[r1.x].rimLightColor.y;
  r10.z = deferredParams_g[r1.x].rimLightColor.z;
  r10.w = deferredParams_g[r1.x].rimIntensity;
  r11.x = deferredParams_g[r1.x].fresnels.x;
  r11.y = deferredParams_g[r1.x].fresnels.y;
  r11.z = deferredParams_g[r1.x].fresnels.z;
  r12.x = deferredParams_g[r1.x].specularGlossinesses.x;
  r12.y = deferredParams_g[r1.x].specularGlossinesses.y;
  r12.z = deferredParams_g[r1.x].specularGlossinesses.z;
  r12.w = deferredParams_g[r1.x].dynamicLightIntensity;
  r13.x = deferredParams_g[r1.x].materialFogIntensity;
  r13.y = deferredParams_g[r1.x].metalness;
  r13.z = deferredParams_g[r1.x].roughness;
  r13.w = deferredParams_g[r1.x].cryRefractionIndex;
  r14.x = deferredParams_g[r1.x].cryFresnel;
  r14.y = deferredParams_g[r1.x].cryBrightness;
  r14.z = deferredParams_g[r1.x].cryBrightnessPower;
  r14.w = deferredParams_g[r1.x].glowIntensity;
  r4.y = deferredParams_g[r1.x].glowLumThreshold;
  r4.z = deferredParams_g[r1.x].glowShadowFadeRatio;
  r4.w = deferredParams_g[r1.x].ssaoIntensity;
  r1.w = deferredParams_g[r1.x].flag;
  r1.x = deferredParams_g[r1.x].ssrDistance;
  r11.w = r12.x;
  r15.xz = r11.yz;
  r15.yw = r12.yz;
  r2.xy = r15.xy + -r11.xw;
  r2.xy = r3.yy * r2.xy + r11.xw;
  r3.xy = r15.zw + -r2.xy;
  r2.xy = r3.zz * r3.xy + r2.xy;
  r3.x = dot(view_g._m02_m12_m22_m32, r5.xyzw);
  r3.yz = lightTileSizeInv_g.xy * v0.xy;
  r3.yz = (uint2)r3.yz;
  r3.z = (uint)r3.z << 5;
  r6.z = (int)r3.y + (int)r3.z;
  r6.z = lightIndices_g[r6.z].tileDepthInv;
  r6.z = r6.z * -r3.x;
  r6.z = min(7, r6.z);
  r6.z = max(0, r6.z);
  r6.z = (uint)r6.z;
  r3.z = mad((int)r6.z, 576, (int)r3.z);
  r3.y = (int)r3.y + (int)r3.z;
  r3.y = min(4607, (uint)r3.y);
  // CORTAO bent-normal ambient (M5): the L2 SH probe ambient below is evaluated with the CORTAO bent normal
  // (t25: x occlusion, yzw view-space bent normal) on environment pixels; the surface normal is restored after it.
  const float3 cortaoSurfaceN = r6.xyw;
  if (shader_injection_data.cortao_bent_bound > 0.5f && shader_injection_data.cortao_bent_ambient_strength > 0.0f && csIsCharacter < 0.5 && (cortaoMrtFlags & 0x8000u) == 0u) {
    uint cortaoBentW, cortaoBentH;
    cortaoBentTexture.GetDimensions(cortaoBentW, cortaoBentH);
    const uint2 cortaoBentTexel = min(uint2(saturate(v1.xy) * float2(cortaoBentW, cortaoBentH)), uint2(cortaoBentW, cortaoBentH) - 1u);
    const float3 cortaoBentWorld = FalcomSafeNormalize3(mul(cortaoBentTexture.Load(int3(cortaoBentTexel, 0)).yzw, (float3x3)viewInv_g), cortaoSurfaceN);
    r6.xyw = FalcomSafeNormalize3(lerp(cortaoSurfaceN, cortaoBentWorld, saturate(shader_injection_data.cortao_bent_ambient_strength)), cortaoSurfaceN);
    r1.y = r6.w * r6.w;
  }
  r11.xyz = lightProbe_g[1].xyz * r6.xxx + lightProbe_g[0].xyz;
  r11.xyz = lightProbe_g[2].xyz * r6.yyy + r11.xyz;
  r11.xyz = lightProbe_g[3].xyz * r6.www + r11.xyz;
  r12.xyz = lightProbe_g[4].xyz * r6.www;
  r11.xyz = r12.xyz * r6.xxx + r11.xyz;
  r12.xyz = lightProbe_g[5].xyz * r6.yyy;
  r11.xyz = r12.xyz * r6.www + r11.xyz;
  r12.xyz = lightProbe_g[6].xyz * r6.yyy;
  r11.xyz = r12.xyz * r6.xxx + r11.xyz;
  r1.y = r1.y * 3 + -1;
  r11.xyz = lightProbe_g[7].xyz * r1.yyy + r11.xyz;
  r1.y = r6.y * r6.y;
  r1.y = r6.x * r6.x + -r1.y;
  r11.xyz = lightProbe_g[8].xyz * r1.yyy + r11.xyz;
  r6.xyw = cortaoSurfaceN;  // CORTAO M5: restore the surface normal for every non-SH term
  r11.xyz = max(float3(0,0,0), r11.xyz);
  float wrvFillKeep = 1.0;
  // WRV M2 diffuse GI: replace part of the SH probe with the world-traced bounce inside the clipmap reach, then fade
  // back to the probe so distant surfaces keep their ambient. Dynamic resolution leaves the probe untouched because the
  // SVGF output is neutral then. The replaced share is what the GI trace itself hit, so it no longer follows the AO
  // aperture.
  if (shader_injection_data.wrv_gi_bound > 0.5f && all(resolutionScaling_g == float2(1.0, 1.0))) {
    uint wrvW, wrvH;
    wrvGiTex.GetDimensions(wrvW, wrvH);
    if (wrvW > 0u && wrvH > 0u) {
      const float4 wrvGiSample = wrvGiTex.Load(int3(min((uint2)v0.xy, uint2(wrvW, wrvH) - 1u), 0));
      const float3 wrvGi = wrvGiSample.rgb * shader_injection_data.wrv_gi_intensity;
      const float3 wrvCamPos = float3(viewInv_g._m30, viewInv_g._m31, viewInv_g._m32);
      const float2 wrvDeltaXZ = r5.xz - wrvCamPos.xz;
      const float wrvDeltaY = abs(r5.y - wrvCamPos.y);
      const float wrvReach = max(shader_injection_data.wrv_max_reach_m, 1e-3);
      const float wrvDistNorm = max(length(wrvDeltaXZ) / wrvReach, wrvDeltaY / (wrvReach * 0.43));
      const float wrvFade = 1.0 - smoothstep(0.45, 0.95, wrvDistNorm);
      wrvFillKeep = 1.0 - saturate(shader_injection_data.wrv_fill_replace * saturate(wrvGiSample.a) * wrvFade);
      const float wrvReplace = shader_injection_data.wrv_probe_replace * saturate(wrvGiSample.a);
      r11.xyz = r11.xyz * lerp(1.0, 1.0 - wrvReplace, wrvFade) + wrvGi * wrvFade;
    }
  }
  r12.x = viewInv_g._m30 + -r5.x;
  r12.y = viewInv_g._m31 + -r5.y;
  r12.z = viewInv_g._m32 + -r5.z;
  r1.y = dot(r12.xyz, r12.xyz);
  r1.y = rsqrt(r1.y);
  r15.xyz = r12.xyz * r1.yyy;
  r8.xyz = sceneShadowColor_g.xyz * wrvFillKeep + r8.xyz;
  r8.xyz = min(float3(1,1,1), r8.xyz);
  r3.z = r8.w * r3.w;
  r6.z = dot(r6.xyw, r15.xyz);
  r16.xyzw = (int4)r1.wwww & int4(1,2,4,16);
  // ── BRDF shared inputs ──
  float brdf_NdotV = saturate(r6.z);
  float brdf_roughness_src = r13.z;
  float brdf_roughness = clamp(brdf_roughness_src,
      shader_injection_data.brdf_roughness_min,
      shader_injection_data.brdf_roughness_max);
  float3 brdf_F0 = r9.xyz;
  float3 brdf_V = r15.xyz;
  bool brdf_use_hammon = shader_injection_data.brdf_hammon_diffuse_enabled > 0.5f;
  bool brdf_use_ggx = shader_injection_data.brdf_multiscatter_specular_enabled > 0.5f;
  float brdf_diffuse_str = shader_injection_data.brdf_diffuse_strength;
  float brdf_specular_str = shader_injection_data.brdf_specular_strength;
  float brdf_specular_peak = shader_injection_data.brdf_specular_peak_clamp;
  r0.w = r16.x ? r0.w : 1.0f;
  r17.xyz = r12.xyz * r1.yyy + -lightDirection_g.xyz;
  r8.w = dot(r17.xyz, r17.xyz);
  r8.w = rsqrt(r8.w);
  r17.xyz = r17.xyz * r8.www;
  r8.w = lightSpecularGlossiness_g * r2.y;
  r11.w = saturate(dot(r17.xyz, r6.xyw));
  r8.w = max(0.00100000005, r8.w);
  // ── BRDF Sun GGX ──
  float brdf_blinn_sun = exp2(log2(max(r11.w, 0.0001f)) * r8.w);
  float brdf_NdotH_sun = r11.w;
  float brdf_NdotL_sun = saturate(dot(r6.xyw, -lightDirection_g.xyz));
  float brdf_VdotH_sun = saturate(dot(r15.xyz, r17.xyz));
  float brdf_gloss_sun = r8.w;
  if (brdf_use_ggx) {
    // Match the GGX lobe to the authored sun Blinn exponent, like the local
    // lights, so the highlight keeps the authored width instead of the clamped
    // material roughness. Fresnel is applied once by the specularColor multiply
    // below; MSC still takes brdf_F0 for the energy fit.
    float brdf_rough_sun = clamp(min(brdf_roughness, pow(2.0f / (brdf_gloss_sun + 2.0f), 0.25f)), 0.08f, 1.0f);
    float3 brdf_ggx_sun = GGX_Specular(brdf_NdotH_sun, brdf_NdotV, brdf_NdotL_sun,
                                       brdf_VdotH_sun, brdf_rough_sun, float3(1.0f, 1.0f, 1.0f));
    brdf_ggx_sun *= MultiScatterCompensation(brdf_NdotV, brdf_NdotL_sun,
                                             brdf_rough_sun, brdf_F0);
    r8.w = lerp(brdf_blinn_sun,
                SoftClampSpecular(brdf_ggx_sun.x * brdf_NdotL_sun, brdf_specular_peak),
                brdf_specular_str);
  } else {
    r8.w = brdf_blinn_sun;
  }
  r8.w = r8.w * r0.w;
  r8.w = lightSpecularIntensity_g * r8.w;
  r8.w = r16.y ? r8.w : 0;
  r9.xyz = r8.www * r9.xyz;
  r9.xyz = lightColor_g.xyz * r9.xyz;
  // SSR -> Dynamic -> Vanilla reflection source resolution.
  bool dynCubeNewSSRActive = shader_injection_data.dynCube_enabled > 0.5f
      && shader_injection_data.dynCube_force_vanilla < 0.5f
      && shader_injection_data.dynCube_ssr_enabled > 0.5f;
  bool dynCubeForceDynamicActive = shader_injection_data.dynCube_enabled > 0.5f
      && shader_injection_data.dynCube_force_vanilla < 0.5f
      && shader_injection_data.dynCube_force_dynamic > 0.5f;
  bool dynCubeForceSSRActive = shader_injection_data.dynCube_enabled > 0.5f
      && shader_injection_data.dynCube_force_vanilla < 0.5f
      && shader_injection_data.dynCube_force_ssr > 0.5f;
  bool dynCubeReflResolveActive = shader_injection_data.dynCube_enabled > 0.5f
    && shader_injection_data.dynCube_force_vanilla < 0.5f;
  float3 dynCubeReflDir = float3(0, 0, 0);
   float dynCubeVanillaMipFactor = 0.0;
   bool dynCubeReflActive = false;
  bool dynCubeProbeHitA = false;
   int dynCubeReflSrc = 1;
  // CORTAO Specular Occlusion (M7): cone-cone factor for raw cubemap samples before SSR/resolve/PT.
  const bool cortaoSpecOcc = cortaoAmbientOnly && shader_injection_data.cortao_specular_occlusion > 0.5f && (cortaoMrtFlags & 0x8000u) == 0u;
  const float3 cortaoSoAxis = (cortaoSpecOcc && shader_injection_data.cortao_bent_bound > 0.5f) ? FalcomCortaoBentWorld(cortaoBentTexture, v1.xy, (float3x3)viewInv_g, r6.xyw) : r6.xyw;
  float cortaoSoFactor = 1.0;
  if (r16.z != 0) {
    r16.xz = r13.yz * r7.yz;
    r7.y = (int)r1.w & 32;
    if (r7.y != 0) {
      r17.y = resolutionScaling_g.y + -v1.y;
      r17.x = v1.x;
      r17.xyz = texMirror_g.SampleLevel(SmplLinearClamp_s, r17.xy, 0).xyz;
    } else {
      r8.w = r6.z + r6.z;
      r18.xyz = r6.xyw * -r8.www + r15.xyz;
      dynCubeVanillaMipFactor = r16.z;
       float3 dynCubeSampleColA;
       float3 dynCubeSampleFinalA;
       uint dynCubeNumLevelsA;
       float dynCubeUnusedMipA;
       bool dynCubeLiveHitA = false;
       DynCubeSampleDynamic(
           texEnvMap_g, SmplCube_s,
           DynCubeSpatialCorrectDir(dynCubeHistPosTex, samPoint_s, r5.xyz, float3(viewInv_g._m30, viewInv_g._m31, viewInv_g._m32), r18.xyz, dynCubeLiveHitA), r16.z,
           dynCubeSampleColA, dynCubeSampleFinalA,
           dynCubeNumLevelsA, dynCubeUnusedMipA);
       DynCubeSpatialResolveMultiProbe(
           dynCubeProbeColorArray, dynCubeProbePosArray, dynCubeProbeOrigins,
           SmplCube_s, samPoint_s, r5.xyz, r18.xyz, dynCubeUnusedMipA, dynCubeSampleColA, dynCubeLiveHitA, dynCubeProbeHitA);
      if (cortaoSpecOcc) {
        // CORTAO Specular Occlusion (M7): factor the raw cubemap sample before the SSR blend.
        cortaoSoFactor = FalcomCortaoSpecularOcclusion(r4.x, cortaoSoAxis, FalcomSafeNormalize3(r18.xyz, cortaoSoAxis), saturate(r16.z));  // M10: effective roughness (material x G-buffer), as the mip
        if (shader_injection_data.cortao_specular_strength != 1.0f) cortaoSoFactor = saturate(lerp(1.0, cortaoSoFactor, shader_injection_data.cortao_specular_strength));  // CORTAO M8
        dynCubeSampleColA *= cortaoSoFactor;
      }
      r17.xyz = dynCubeSampleColA;
      num_levels = dynCubeNumLevelsA;
      // Record the final sampled direction (including lookup flip and any spatial
      // reprojection) so validity and vanilla fallback test the texel actually
      // displayed, not its antipode.
      dynCubeReflDir = dynCubeSampleFinalA;
      dynCubeReflActive = true;
    }
    if (!dynCubeReflResolveActive) {
      // WRV M3.1: replace the cube/planar sample here, then M3.2: WRV's own screen-space trace replaces the game's SSR
      // layer, so the t24 blend below only contributes where t52 has no coverage.
      r17.xyz = WrvSpecularReflection(r17.xyz, v1.xy, wrvSpecTex);
      // ── Existing vanilla SSR eligibility + blend (kept when no new SSR/force path) ──
      r8.w = (int)r1.z & 2;
      bool ssrVanillaElig = (r8.w != 0);
      if (ssrVanillaElig) {
        r18.xy = resolutionScaling_g.xy * v1.zw;
        r18.xyzw = texSSRMap_g.SampleLevel(SmplLinearClamp_s, r18.xy, 0).xyzw;
      } else {
        r18.xyzw = float4(0, 0, 0, 0);   // no SSR contribution on this pixel
      }
      r18.w = r18.w * WrvGameSsrWeight(v1.xy, wrvSpecTex);
      // Environment-vs-SSR replacement blend (AMD SSSR fallback model):
      // α=0 → cubemap unchanged · α=1 → SSR replaces · intermediate blends.
      r18.xyz = r18.xyz + -r17.xyz;
      r17.xyz = r18.www * r18.xyz + r17.xyz;
    } else {
      // ── SSR > Dynamic > Vanilla resolution (shared implementation, see dyncube_resolve.hlsli) ──
      // SSR source selection: custom march while its toggle runs, else the game
      // SSR buffer (composite-enriched when SSR Replacement serves, vanilla
      // otherwise) so game SSR stays visible with custom SSR off.
      if (dynCubeReflActive && dynCubeNewSSRActive) {
        float2 dynCubeSsrUV = resolutionScaling_g.xy * v1.zw;
        float3 dynCubeResolvedA = r17.xyz;
        float dynCubeUnusedVanillaWA;
        DynCubeResolveSSR(
            dynCubeSSRTex, SmplLinearClamp_s,
            dynCubeVanillaTex, SmplCube_s,
            dynCubeHistPosTex, samPoint_s,
            dynCubeSsrUV, dynCubeReflDir, dynCubeVanillaMipFactor,
            dynCubeReflActive, dynCubeForceDynamicActive, dynCubeForceSSRActive, dynCubeNewSSRActive, true,
            dynCubeResolvedA, dynCubeReflSrc, dynCubeUnusedVanillaWA, dynCubeProbeHitA);
        r17.xyz = dynCubeResolvedA;
      } else if (dynCubeReflActive) {
        float2 dynCubeGameSsrUV = resolutionScaling_g.xy * v1.zw;
        float3 dynCubeResolvedAGame = r17.xyz;
        float dynCubeUnusedVanillaWAGame;
        DynCubeResolveSSR(
            texSSRMap_g, SmplLinearClamp_s,
            dynCubeVanillaTex, SmplCube_s,
            dynCubeHistPosTex, samPoint_s,
            dynCubeGameSsrUV, dynCubeReflDir, dynCubeVanillaMipFactor,
            dynCubeReflActive, dynCubeForceDynamicActive, dynCubeForceSSRActive, dynCubeReflResolveActive, true,
            dynCubeResolvedAGame, dynCubeReflSrc, dynCubeUnusedVanillaWAGame, dynCubeProbeHitA);
        r17.xyz = dynCubeResolvedAGame;
      }
      // WRV M3.1: DynCube branch keeps the post-resolve placement; M3.5 owns the DynCube + WRV interaction.
      r17.xyz = WrvSpecularReflection(r17.xyz, v1.xy, wrvSpecTex);
    }
    r8.w = cmp(0 < r2.x);
    r11.w = 1 + -abs(r6.z);
    r11.w = max(0, r11.w);
    r11.w = log2(r11.w);
    r2.x = r11.w * r2.x;
    r2.x = exp2(r2.x);
    r2.x = r8.w ? r2.x : 1;
    r8.w = r16.x * r2.x;
    r18.xyz = r0.xyz * r17.xyz + -r0.xyz;
    r18.xyz = r8.www * r18.xyz + r0.xyz;
    r8.w = WrvGameReflectionLuminance(r17.xyz);
    r11.w = r16.z * -9 + 10;
    r8.w = log2(r8.w);
    r8.w = r11.w * r8.w;
    r8.w = exp2(r8.w);
    r11.w = 1 + -r8.w;
    r8.w = r16.x * r11.w + r8.w;
    r17.xyz = r17.xyz * r8.www;
    r17.xyz = r17.xyz * r2.xxx;
    r2.x = -r7.z * r13.z + 1;
    r17.xyz = r17.xyz * r2.xxx + r9.xyz;
    r9.xyz = r7.yyy ? r9.xyz : r17.xyz;
  } else {
    r1.w = (int)r1.w & 8;
    if (r1.w != 0) {
      r1.w = r6.z + r6.z;
      r17.xyz = r6.xyw * -r1.www + r15.xyz;
      r1.w = 1 / r13.w;
      r2.x = dot(-r15.xyz, r6.xyw);
      r7.y = r1.w * r1.w;
      r8.w = -r2.x * r2.x + 1;
      r7.y = -r7.y * r8.w + 1;
      r8.w = sqrt(r7.y);
      r2.x = r1.w * r2.x + r8.w;
      r7.y = cmp(r7.y >= 0);
      r19.xyz = r2.xxx * r6.xyw;
      r15.xyz = r1.www * -r15.xyz + -r19.xyz;
      r15.xyz = r7.yyy ? r15.xyz : 0;
      r1.w = r13.z * r7.z;
      dynCubeVanillaMipFactor = r1.w;
       float3 dynCubeSampleColB;
       float3 dynCubeSampleFinalB;
       uint dynCubeNumLevelsB;
       float dynCubeSampleMipB;
       bool dynCubeLiveHitB = false;
       bool dynCubeProbeHitB = false;
       DynCubeSampleDynamic(
           texEnvMap_g, SmplCube_s,
           DynCubeSpatialCorrectDir(dynCubeHistPosTex, samPoint_s, r5.xyz, float3(viewInv_g._m30, viewInv_g._m31, viewInv_g._m32), r17.xyz, dynCubeLiveHitB), r1.w,
           dynCubeSampleColB, dynCubeSampleFinalB,
           dynCubeNumLevelsB, dynCubeSampleMipB);
       DynCubeSpatialResolveMultiProbe(
           dynCubeProbeColorArray, dynCubeProbePosArray, dynCubeProbeOrigins,
           SmplCube_s, samPoint_s, r5.xyz, r17.xyz, dynCubeSampleMipB, dynCubeSampleColB, dynCubeLiveHitB, dynCubeProbeHitB);
      if (cortaoSpecOcc) {
        // CORTAO Specular Occlusion (M7): factor the raw cubemap sample before SSR/resolve.
        cortaoSoFactor = FalcomCortaoSpecularOcclusion(r4.x, cortaoSoAxis, FalcomSafeNormalize3(r17.xyz, cortaoSoAxis), saturate(r1.w));  // M10: effective roughness (material x G-buffer), as the mip
        if (shader_injection_data.cortao_specular_strength != 1.0f) cortaoSoFactor = saturate(lerp(1.0, cortaoSoFactor, shader_injection_data.cortao_specular_strength));  // CORTAO M8
        dynCubeSampleColB *= cortaoSoFactor;
      }
      r17.xyz = dynCubeSampleColB;
      r1.w = dynCubeSampleMipB;
      num_levels = dynCubeNumLevelsB;
      // Record the final sampled direction (including lookup flip and any spatial
      // reprojection) so validity and vanilla fallback test the texel actually
      // displayed, not its antipode.
      dynCubeReflDir = dynCubeSampleFinalB;
      dynCubeReflActive = true;
      if (!dynCubeReflResolveActive) {
        // WRV M3.1: replace the cube/planar sample here, then M3.2: the t24 blend below only contributes where t52 has no
        // coverage.
        r17.xyz = WrvSpecularReflection(r17.xyz, v1.xy, wrvSpecTex);
        // ── Existing vanilla SSR eligibility + blend (site 2, kept when no new SSR/force path) ──
        r2.x = (int)r1.z & 2;
        bool ssrVanillaElig2 = (r2.x != 0);
        if (ssrVanillaElig2) {
          r13.yw = resolutionScaling_g.xy * v1.zw;
          r19.xyzw = texSSRMap_g.SampleLevel(SmplLinearClamp_s, r13.yw, 0).xyzw;
        } else {
          r19.xyzw = float4(0, 0, 0, 0);
        }
        r19.w = r19.w * WrvGameSsrWeight(v1.xy, wrvSpecTex);
        // Environment-vs-SSR replacement blend (site 2).
        r19.xyz = r19.xyz + -r17.xyz;
        r17.xyz = r19.www * r19.xyz + r17.xyz;
      } else {
        // ── SSR > Dynamic > Vanilla resolution (site 2; shared implementation, see dyncube_resolve.hlsli) ──
        // Same source selection as site A: custom march while its toggle runs,
        // else the game SSR buffer.
        if (dynCubeReflActive && dynCubeNewSSRActive) {
          float2 dynCubeSsrUV2 = resolutionScaling_g.xy * v1.zw;
          float3 dynCubeResolvedB = r17.xyz;
          float dynCubeUnusedVanillaWB;
          DynCubeResolveSSR(
              dynCubeSSRTex, SmplLinearClamp_s,
              dynCubeVanillaTex, SmplCube_s,
              dynCubeHistPosTex, samPoint_s,
              dynCubeSsrUV2, dynCubeReflDir, dynCubeVanillaMipFactor,
            dynCubeReflActive, dynCubeForceDynamicActive, dynCubeForceSSRActive, dynCubeNewSSRActive, true,
            dynCubeResolvedB, dynCubeReflSrc, dynCubeUnusedVanillaWB, dynCubeProbeHitB);
          r17.xyz = dynCubeResolvedB;
        } else if (dynCubeReflActive) {
          float2 dynCubeGameSsrUV2 = resolutionScaling_g.xy * v1.zw;
          float3 dynCubeResolvedBGame = r17.xyz;
          float dynCubeUnusedVanillaWBGame;
          DynCubeResolveSSR(
              texSSRMap_g, SmplLinearClamp_s,
              dynCubeVanillaTex, SmplCube_s,
              dynCubeHistPosTex, samPoint_s,
              dynCubeGameSsrUV2, dynCubeReflDir, dynCubeVanillaMipFactor,
            dynCubeReflActive, dynCubeForceDynamicActive, dynCubeForceSSRActive, dynCubeReflResolveActive, true,
            dynCubeResolvedBGame, dynCubeReflSrc, dynCubeUnusedVanillaWBGame, dynCubeProbeHitB);
          r17.xyz = dynCubeResolvedBGame;
        }
        // WRV M3.1: DynCube branch keeps the post-resolve placement; M3.5 owns the DynCube + WRV interaction.
        r17.xyz = WrvSpecularReflection(r17.xyz, v1.xy, wrvSpecTex);
      }
      // Transmission/refraction tap (game-original): r15 is the refracted direction,
      // not the reflection vector, so it keeps the vanilla cubemap source with the
      // game's roughness LOD rescaled onto the vanilla mip chain. Never the dynamic
      // cube, never parallax-corrected, never dynCube_blur. When DynCube is off,
      // t17 is already vanilla, so the original sample is kept as-is.
      if (shader_injection_data.dynCube_enabled > 0.5f) {
        uint vanW, vanH, vanL;
        dynCubeVanillaTex.GetDimensions(0, vanW, vanH, vanL);
        float transMip = (vanL > 1u && num_levels > 1u)
            ? r1.w * (float)(vanL - 1) / (float)(num_levels - 1) : 0.0;
        r15.xyz = dynCubeVanillaTex.SampleLevel(SmplCube_s, r15.xyz, transMip).xyz;
      } else {
        r15.xyz = texEnvMap_g.SampleLevel(SmplCube_s, r15.xyz, r1.w).xyz;
      }
      r1.w = cmp(0 < r14.x);
      r2.x = 1 + -abs(r6.z);
      r2.x = max(0, r2.x);
      r2.x = log2(r2.x);
      r2.x = r14.x * r2.x;
      r2.x = exp2(r2.x);
      r1.w = r1.w ? r2.x : 1;
      r19.xyz = r0.xyz * r17.xyz + -r0.xyz;
      r19.xyz = r1.www * r19.xyz + r0.xyz;
      r2.x = -r2.w * 0.00392156886 + 1;
      r7.x = r1.w * r2.x + r7.x;
      r2.x = abs(r6.z) * r14.y;
      r2.x = log2(r2.x);
      r2.x = r14.z * r2.x;
      r2.x = exp2(r2.x);
      r14.xyz = r7.xxx * r17.xyz;
      r14.xyz = r14.xyz * r1.www;
      r1.w = -r7.z * r13.z + 1;
      r9.xyz = r14.xyz * r1.www + r9.xyz;
      r13.yzw = r2.xxx * r15.xyz;
      r18.xyz = r19.xyz * r13.yzw;
    } else {
      r18.xyz = r0.xyz;
    }
  }
  r1.w = r7.x * r0.w;
  // CORTAO Occlude Shadow Fill (M6e): the game's AO formula on the shadow-side fill (r8 = sceneShadowColor_g term)
  // before the sun ramp, so only the shadow side is occluded.
  // CORTAO M8: the fill AO weight, scaled by Shadow Fill AO Strength when it is not 1.
  float cortaoFillK = (1.0 - r4.x) * r4.w * mapAOIntensity_g;
  if (shader_injection_data.cortao_shadow_fill_strength != 1.0f)
    cortaoFillK = saturate(cortaoFillK * shader_injection_data.cortao_shadow_fill_strength);
  if (cortaoAmbientOnly && shader_injection_data.cortao_shadow_fill > 0.5f)
    r8.xyz = (r8.xyz * mapAOColor_g.xyz - r8.xyz) * cortaoFillK + r8.xyz;
  r13.yzw = float3(1,1,1) + -r8.xyz;
  r8.xyz = r1.www * r13.yzw + r8.xyz;
  r1.w = log2(r0.w);
  r1.w = shadowEdgeSharpness_g * r1.w;
  r1.w = exp2(r1.w);
  if (shader_injection_data.shadow_edge_tint > 1.5f) {
    // Improved (PCSS-only): vibrancy boost in penumbra region
    float penumbra = 1.0f - 2.0f * abs(r0.w - 0.5f);
    penumbra = saturate(penumbra / shader_injection_data.shadow_penumbra_detection);

    // Vibrancy source: colorTexture (r0.xyz) — has full scene color.
    // r8.xyz is NOT usable here because line 806 blends it toward white:
    //   r8 = lerp(r8, 1, r1.w)  which washes out all color in lit areas.
    float3 surfaceColor = r0.xyz;
    float luma = dot(surfaceColor, float3(0.333f, 0.333f, 0.333f));
    float maxC = max(surfaceColor.x, max(surfaceColor.y, surfaceColor.z));
    float vibrance = shader_injection_data.shadow_penumbra_vibrance;
    float3 surfaceVibrancy;
    if (vibrance <= 1.0f) {
      surfaceVibrancy = luma + vibrance * (surfaceColor - luma);
    } else {
      float vibranceFactor = 1.0f + (vibrance - 1.0f) * (1.0f - maxC);
      surfaceVibrancy = luma + vibranceFactor * (surfaceColor - luma);
    }
    surfaceVibrancy = saturate(surfaceVibrancy);

    // Vibrancy-adjusted Falcom shadowEdgeColor
    float edgeLuma = dot(shadowEdgeColor_g.xyz, float3(0.333f, 0.333f, 0.333f));
    float edgeMaxC = max(shadowEdgeColor_g.x, max(shadowEdgeColor_g.y, shadowEdgeColor_g.z));
    float edgeVibrance = shader_injection_data.shadow_penumbra_edge_vibrance;
    float3 edgeVibrancy;
    if (edgeVibrance <= 1.0f) {
      edgeVibrancy = edgeLuma + edgeVibrance * (shadowEdgeColor_g.xyz - edgeLuma);
    } else {
      float edgeFactor = 1.0f + (edgeVibrance - 1.0f) * (1.0f - edgeMaxC);
      edgeVibrancy = edgeLuma + edgeFactor * (shadowEdgeColor_g.xyz - edgeLuma);
    }
    edgeVibrancy = saturate(edgeVibrancy);

    // Vibrancy-adjusted lightColor (sun color)
    float lightLuma = dot(lightColor_g.xyz, float3(0.333f, 0.333f, 0.333f));
    float lightMaxC = max(lightColor_g.x, max(lightColor_g.y, lightColor_g.z));
    float lightSaturation = shader_injection_data.shadow_penumbra_lightcolor_saturation;
    float3 lightVibrancy;
    if (lightSaturation <= 1.0f) {
      lightVibrancy = lightLuma + lightSaturation * (lightColor_g.xyz - lightLuma);
    } else {
      float lightFactor = 1.0f + (lightSaturation - 1.0f) * (1.0f - lightMaxC);
      lightVibrancy = lightLuma + lightFactor * (lightColor_g.xyz - lightLuma);
    }
    lightVibrancy = saturate(lightVibrancy);

    // Blend between surface vibrancy and Falcom edge vibrancy
    float3 tintColor = lerp(surfaceVibrancy, edgeVibrancy, shader_injection_data.shadow_penumbra_falcom_blend);

    // Blend toward lightColor vibrancy
    tintColor = lerp(tintColor, lightVibrancy, shader_injection_data.shadow_penumbra_lightcolor_blend);

    // Apply brightness
    tintColor *= shader_injection_data.shadow_penumbra_color_brightness;
    tintColor = saturate(tintColor);

    // Blend vibrancy color onto the shadow-edge-processed r8.xyz
    float strength = shader_injection_data.shadow_penumbra_color_strength * penumbra;
    float3 finalColor = lerp(r8.xyz, tintColor, strength);

    // Debug views — replace output and return early
    static const float kDebugHdrScale = 0.05;
    int debugMode = (int)shader_injection_data.shadow_penumbra_debug_view;
    if (debugMode == 1) {
      o0.rgb = float3(penumbra, penumbra, penumbra) * kDebugHdrScale;
      o0.a = 1.0; o1.xyzw = r2.xyzw; o2.xy = r3.xy; return;
    }
    if (debugMode == 2) {
      o0.rgb = tintColor * kDebugHdrScale;
      o0.a = 1.0; o1.xyzw = r2.xyzw; o2.xy = r3.xy; return;
    }
    if (debugMode == 3) {
      o0.rgb = finalColor * kDebugHdrScale;
      o0.a = 1.0; o1.xyzw = r2.xyzw; o2.xy = r3.xy; return;
    }
    if (debugMode == 4) {
      // Sun color (lightColor_g from cb_scene c25) applied uniformly
      o0.rgb = lightColor_g.xyz * kDebugHdrScale;
      o0.a = 1.0; o1.xyzw = r2.xyzw; o2.xy = r3.xy; return;
    }

    r13.yzw = finalColor;
  } else if (shader_injection_data.shadow_edge_tint > 0.5f) {
    r13.yzw = -shadowEdgeColor_g.xyz + r8.xyz;
    r13.yzw = r0.www * r13.yzw + shadowEdgeColor_g.xyz;
  } else {
    r13.yzw = r8.xyz;
  }
  r1.w = r1.w * r7.x;
  r7.xyz = r13.yzw + -r8.xyz;
  r7.xyz = r1.www * r7.xyz + r8.xyz;
  // Sun contact shadows apply HERE, to the sun diffuse and before r11.xyz (ambient)
  // is added, gated on real sun visibility. See FalcomApplyContactToSun for why the
  // gate is required rather than assuming the sun term is already ~0 indoors.
  // r0.w is the CSM visibility (shadowTexture sample, line 696) and is unwritten
  // through here. shadowSplitDistance_g.z is the inferred outermost split.
  if (brdf_use_hammon) {
    r7.xyz *= lerp(float3(1,1,1),
        HammonDiffuseCorrection(brdf_NdotL_sun, brdf_NdotV, brdf_NdotH_sun, brdf_VdotH_sun, brdf_roughness),
        brdf_diffuse_str);
  }
  // CORTAO Ambient Only (M6c): the game's AO formula on the ambient term (r11) instead of the final colour.
  const float3 cortaoAmbientIn = r11.xyz;
  // CORTAO M8: the ambient AO weight, scaled by Ambient AO Strength when it is not 1.
  float cortaoAmbientK = (1.0 - r4.x) * r4.w * mapAOIntensity_g;
  if (shader_injection_data.cortao_ambient_strength != 1.0f)
    cortaoAmbientK = saturate(cortaoAmbientK * shader_injection_data.cortao_ambient_strength);
  if (cortaoAmbientOnly) r11.xyz = (r11.xyz * mapAOColor_g.xyz - r11.xyz) * cortaoAmbientK + r11.xyz;
  if ((int)shader_injection_data.gtvbao_debug_view == 44) {
    // CORTAO Combined AO: strongest darkening from ambient, shadow fill and specular occlusion, grey like Final AO.
    const float3 cortaoCombinedAmb = cortaoAmbientOnly ? (mapAOColor_g.xyz - 1.0) * cortaoAmbientK + 1.0 : float3(1.0, 1.0, 1.0);
    const float3 cortaoCombinedFill = (cortaoAmbientOnly && shader_injection_data.cortao_shadow_fill > 0.5f)
        ? (mapAOColor_g.xyz - 1.0) * cortaoFillK + 1.0 : float3(1.0, 1.0, 1.0);
    const float cortaoCombinedL = min(saturate(dot(cortaoCombinedAmb, float3(0.298999995, 0.587000012, 0.114))), saturate(dot(cortaoCombinedFill, float3(0.298999995, 0.587000012, 0.114))));
    o0.rgb = saturate(min(cortaoCombinedL, cortaoSoFactor)).xxx * 0.3;
    o0.a = 1.0; o1.xyzw = r2.xyzw; o2.xy = r3.xy; return;
  }
  if ((int)shader_injection_data.gtvbao_debug_view == 43) {
    // CORTAO Shadow Fill AO (M8): the multiplier applied to the shadow-side fill, grey like Final AO. Neutral when
    // Occlude Shadow Fill is off, so the view shows no AO there.
    const float3 cortaoFillMul = (cortaoAmbientOnly && shader_injection_data.cortao_shadow_fill > 0.5f)
        ? (mapAOColor_g.xyz - 1.0) * cortaoFillK + 1.0 : float3(1.0, 1.0, 1.0);
    o0.rgb = saturate(dot(cortaoFillMul, float3(0.298999995, 0.587000012, 0.114))).xxx * 0.3;
    o0.a = 1.0; o1.xyzw = r2.xyzw; o2.xy = r3.xy; return;
  }
  if ((int)shader_injection_data.gtvbao_debug_view == 42) {
    // CORTAO Specular Occlusion (M7): the factor applied to the raw cubemap sample, grey like Final AO.
    o0.rgb = saturate(cortaoSoFactor).xxx * 0.3;
    o0.a = 1.0; o1.xyzw = r2.xyzw; o2.xy = r3.xy; return;
  }
  if ((int)shader_injection_data.gtvbao_debug_view == 41) {
    // CORTAO Ambient AO (M6f): the multiplier M6c applies to the probe ambient r11, (tint - 1) * k + 1 with the game's
    // AO strength and tint, shown as luminance like Final AO. Neutral where Ambient Only does not apply.
    const float3 cortaoAmbientMul = cortaoAmbientOnly
        ? (mapAOColor_g.xyz - 1.0) * cortaoAmbientK + 1.0 : float3(1.0, 1.0, 1.0);
    o0.rgb = saturate(dot(cortaoAmbientMul, float3(0.298999995, 0.587000012, 0.114))).xxx * 0.3;
    o0.a = 1.0; o1.xyzw = r2.xyzw; o2.xy = r3.xy; return;
  }
  r7.xyz = FalcomApplyContactToSun(
      r7.xyz * lightColor_g.xyz, is_character_pixel,
      contactShadowTex.SampleLevel(samPoint_s, v1.xy, 0),
      r0.w, shadowSplitDistance_g.z, csDepthTex, samPoint_s, v1.xy) + r11.xyz;
  r11.xyz = cortaoAmbientIn;  // CORTAO M6c: restore the ambient register
  r1.w = min(1, r3.z);
  r8.xyz = float3(1,1,1) + -r7.xyz;
  r7.xyz = r1.www * r8.xyz + r7.xyz;
  r1.w = 1 + -abs(r6.z);
  r1.w = max(0, r1.w);
  r1.w = r1.w * r10.w;
  r1.w = log2(r1.w);
  r1.w = r9.w * r1.w;
  r1.w = exp2(r1.w);
  r1.w = min(1, r1.w);
  r8.xyz = r10.xyz * r1.www + r9.xyz;
  // -- Local contact shadows (customshaders/shadows/contact_local.cs_5_0.hlsl): x point, z spot share of the lamp light the march
  // blocks; 0 = the game's behaviour. The material path (r16.y) picks Point/Spot or Env Point/Env Spot.
  float2 csLocalShare = float2(0, 0);
  if (shader_injection_data.cs_contact_local_bound > 0.5f) {
    csLocalShare = csLocalContactTex.SampleLevel(samPoint_s, v1.xy, 0).xz;
  }
  const float csLocalStrength = saturate(shader_injection_data.cs_contact_local_strength);
  const bool csLocalPointOn = (r16.y != 0 ? shader_injection_data.cs_contact_local_point
                                          : shader_injection_data.cs_contact_local_env_point) > 0.5f;
  const bool csLocalSpotOn = (r16.y != 0 ? shader_injection_data.cs_contact_local_spot
                                         : shader_injection_data.cs_contact_local_env_spot) > 0.5f;
  const float csLocalPointVis = csLocalPointOn ? 1.0 - csLocalShare.x * csLocalStrength : 1.0;
  const float csLocalSpotVis = csLocalSpotOn ? 1.0 - csLocalShare.y * csLocalStrength : 1.0;
  const bool extPointDebug = shader_injection_data.ext_point_shadow_debug >= 0.5f;
  const bool extPointBound = shader_injection_data.ext_point_shadow_bound >= 0.5f;
  const float extPointCameraDist = extPointBound ? length(r5.xyz - FalcomCameraWorldPosition()) : 0.0;
  const float extPointDistanceFade = extPointBound ? FalcomCubeDistanceFade(extPointCameraDist) : 0.0;
  const bool extPointActive =
      extPointBound && ((extPointDistanceFade > 0.0 && shader_injection_data.ext_point_shadow_strength > 0.0) || extPointDebug);
  if (r16.y != 0) {
    r1.w = lightIndices_g[r3.y].pointLightCount;
    r1.w = min(63, (uint)r1.w);
    r9.xyz = float3(0,0,0);
    r10.xyz = float3(0,0,0);
    r2.x = 0;
    while (true) {
      r2.w = cmp((uint)r2.x >= (uint)r1.w);
      if (r2.w != 0) break;
      r2.w = lightIndices_g[r3.y].pointLightIndices[r2.x];
      r11.x = dynamicLights_g[r2.w].pos.x;
      r11.y = dynamicLights_g[r2.w].pos.y;
      r11.z = dynamicLights_g[r2.w].pos.z;
      r11.xyz = r11.xyz + -r5.xyz;
      r3.z = dot(r11.xyz, r11.xyz);
      r6.z = sqrt(r3.z);
      r8.w = dynamicLights_g[r2.w].radiusInv;
      r6.z = r8.w * r6.z;
      r8.w = dynamicLights_g[r2.w].attenuation;
      r6.z = log2(abs(r6.z));
      r6.z = r8.w * r6.z;
      r6.z = exp2(r6.z);
      r6.z = 1 + -r6.z;
      r6.z = max(0, r6.z);
      r8.w = cmp(0 < r6.z);
      if (r8.w != 0) {
        float brdf_rawDistAtten_pt = r6.z;
        r3.z = rsqrt(r3.z);
        r11.xyz = r11.xyz * r3.zzz;
        float brdf_translucency_pt = dynamicLights_g[r2.w].translucency;
        float brdf_rawNdotL_pt = dot(r11.xyz, r6.xyw);
        // Compute H early for BRDF
        float3 brdf_H_pt = normalize(brdf_V + r11.xyz);
        float brdf_NdotH_pt = saturate(dot(brdf_H_pt, r6.xyw));
        float brdf_VdotH_pt = saturate(dot(brdf_V, brdf_H_pt));
        float brdf_combinedAtten_pt = brdf_rawDistAtten_pt * max(brdf_rawNdotL_pt, brdf_translucency_pt);
        r13.y = dynamicLights_g[r2.w].color.x;
        r13.z = dynamicLights_g[r2.w].color.y;
        r13.w = dynamicLights_g[r2.w].color.z;
        // Extended Shadows cube shadow: it takes over this lamp's local contact term where it covers the lamp (M5.6b).
        // Zero diffuse attenuation or zero lamp colour leaves this lamp no diffuse and no specular light: skip the cube
        // filter for it, except in the Debug View that shows every matched slot.
        float extPointCoverage = 0.0;
        float extPointVis = 1.0;
        if (extPointActive && ((brdf_combinedAtten_pt != 0.0 && any(r13.yzw != 0.0)) || shader_injection_data.ext_point_shadow_debug >= 0.5f)) {
          extPointVis = FalcomExtPointShadow(dynamicLights_g[r2.w].pos, r5.xyz, cortaoSurfaceN, (uint)(int)r2.w,
                                             extCubeRecordSlot_g, extPointRotation, extPointCameraDist, extPointDistanceFade,
                                             extCubeLights_g, extCubeDepth_g, samPoint_s, extCubeCmpSampler_g,
                                             extPointShadowDebug, extPointCoverage);
        }
        r13.yzw *= lerp(csLocalPointVis, 1.0, extPointCoverage) * extPointVis;
        // ── BRDF Diffuse (Hammon) ──
        float3 brdf_vanilla_diffuse_pt = r13.yzw * brdf_combinedAtten_pt;
        if (brdf_use_hammon) {
          brdf_vanilla_diffuse_pt *= lerp(float3(1,1,1),
              HammonDiffuseCorrection(saturate(brdf_rawNdotL_pt), brdf_NdotV, brdf_NdotH_pt, brdf_VdotH_pt, brdf_roughness),
              brdf_diffuse_str);
        }
        r10.xyz = brdf_vanilla_diffuse_pt + r10.xyz;
        // ── Specular ──
        r14.x = dynamicLights_g[r2.w].specularIntensity;
        r14.y = dynamicLights_g[r2.w].specularGlossiness;
        float brdf_gloss_pt = r14.y * r2.y;
        float brdf_blinn_pt = exp2(log2(max(brdf_NdotH_pt, 0.0001f)) * max(brdf_gloss_pt, 0.001f));
        float3 brdf_spec_pt = brdf_blinn_pt * brdf_combinedAtten_pt;
        if (brdf_use_ggx) {
          float brdf_NdotL_pt = saturate(brdf_rawNdotL_pt);
          // Match the GGX lobe to the authored Blinn exponent; Kulla-Conty
          // multi-scatter compensation restores the energy the single-scatter
          // lobe loses.  The GGX half uses the physical NdotL attenuation (no
          // translucency wrap).
          float brdf_gloss_pt_safe = max(brdf_gloss_pt, 0.001f);
          float brdf_rough_pt = clamp(min(brdf_roughness, pow(2.0f / (brdf_gloss_pt_safe + 2.0f), 0.25f)), 0.08f, 1.0f);
          float3 brdf_ggx_spec_pt = GGX_Specular(brdf_NdotH_pt, brdf_NdotV, brdf_NdotL_pt, brdf_VdotH_pt, brdf_rough_pt, brdf_F0);
          brdf_ggx_spec_pt *= MultiScatterCompensation(brdf_NdotV, brdf_NdotL_pt, brdf_rough_pt, brdf_F0);
          brdf_spec_pt = lerp(brdf_spec_pt,
                              SoftClampSpecular(brdf_ggx_spec_pt * (brdf_rawDistAtten_pt * brdf_NdotL_pt), brdf_specular_peak),
                              brdf_specular_str);
        }
        r9.xyz = r13.yzw * brdf_spec_pt * r14.x + r9.xyz;
      }
      r2.x = (int)r2.x + 1;
    }
    r10.xyz = r10.xyz * r12.www + r7.xyz;
    r1.w = lightIndices_g[r3.y].spotLightCount;
    r1.w = min(63, (uint)r1.w);
    r11.yw = localShadowResolutionInv_g * float2(1.25,-1.25);
    r11.xz = float2(0,0);
    r13.yzw = r9.xyz;
    r14.xyz = float3(0,0,0);
    r2.x = 0;
    while (true) {
      r2.w = cmp((uint)r2.x >= (uint)r1.w);
      if (r2.w != 0) break;
      r2.w = lightIndices_g[r3.y].spotLightIndices[r2.x];
      r15.x = dynamicLights_g[r2.w].pos.x;
      r15.y = dynamicLights_g[r2.w].pos.y;
      r15.z = dynamicLights_g[r2.w].pos.z;
      r15.xyz = r15.xyz + -r5.xyz;
      r3.z = dot(r15.xyz, r15.xyz);
      r6.z = rsqrt(r3.z);
      r15.xyz = r15.xyz * r6.zzz;
      r17.x = dynamicLights_g[r2.w].vec.x;
      r17.y = dynamicLights_g[r2.w].vec.y;
      r17.z = dynamicLights_g[r2.w].vec.z;
      r17.w = dynamicLights_g[r2.w].spotAngleInv;
      r6.z = dot(r15.xyz, r17.xyz);
      r6.z = max(0, r6.z);
      r6.z = 1 + -r6.z;
      r6.z = r6.z * r17.w;
      r8.w = dynamicLights_g[r2.w].attenuationAngle;
      r6.z = log2(r6.z);
      r6.z = r8.w * r6.z;
      r6.z = exp2(r6.z);
      r6.z = 1 + -r6.z;
      r6.z = max(0, r6.z);
      r8.w = cmp(0 < r6.z);
      if (r8.w != 0) {
        r3.z = sqrt(r3.z);
        r8.w = dynamicLights_g[r2.w].radiusInv;
        r3.z = r8.w * r3.z;
        r8.w = dynamicLights_g[r2.w].attenuation;
        r3.z = log2(abs(r3.z));
        r3.z = r8.w * r3.z;
        r3.z = exp2(r3.z);
        r3.z = 1 + -r3.z;
        r3.z = max(0, r3.z);
        r3.z = r6.z * r3.z;
        r6.z = cmp(0 < r3.z);
        if (r6.z != 0) {
          r16.x = dynamicLights_g[r2.w].translucency;
          r16.y = dynamicLights_g[r2.w].shadowmapIndex;
          r6.z = cmp((int)r16.y != -1);
          if (r6.z != 0) {
            r17.xyzw = spotShadowMatrices_g[r16.y]._m00_m10_m20_m30;
            r19.xyzw = spotShadowMatrices_g[r16.y]._m01_m11_m21_m31;
            r20.xyzw = spotShadowMatrices_g[r16.y]._m02_m12_m22_m32;
            r21.xyzw = spotShadowMatrices_g[r16.y]._m03_m13_m23_m33;
            r17.x = dot(r5.xyzw, r17.xyzw);
            r17.y = dot(r5.xyzw, r19.xyzw);
            r17.z = dot(r5.xyzw, r20.xyzw);
            r6.z = dot(r5.xyzw, r21.xyzw);
            r17.xyz = r17.xyz / r6.zzz;
            r17.w = (uint)r16.y;
            r6.z = spotShadowMaps.SampleCmpLevelZero(SmplShadow_s, r17.xyw, r17.z).x;
            r19.xy = r17.xy + r11.yx;
            r19.z = r17.w;
            r8.w = spotShadowMaps.SampleCmpLevelZero(SmplShadow_s, r19.xyz, r17.z).x;
            r8.w = 0.200000003 * r8.w;
            r6.z = r6.z * 0.200000003 + r8.w;
            r19.xy = r17.xy + r11.wz;
            r8.w = spotShadowMaps.SampleCmpLevelZero(SmplShadow_s, r19.xyz, r17.z).x;
            r6.z = r8.w * 0.200000003 + r6.z;
            r19.xy = r17.xy + r11.xy;
            r8.w = spotShadowMaps.SampleCmpLevelZero(SmplShadow_s, r19.xyz, r17.z).x;
            r6.z = r8.w * 0.200000003 + r6.z;
            r19.xy = r17.xy + r11.zw;
            r8.w = spotShadowMaps.SampleCmpLevelZero(SmplShadow_s, r19.xyz, r17.z).x;
            r6.z = r8.w * 0.200000003 + r6.z;
            r3.z = r6.z * r3.z;
          }
          // ── BRDF Spot Light ──
          float brdf_shadowAtten_sp = r3.z;  // shadow * rawAtten (before NdotL)
          float brdf_rawNdotL_sp = dot(r15.xyz, r6.xyw);
          float brdf_NdotL_sp = max(brdf_rawNdotL_sp, r16.x);
          float brdf_combinedAtten_sp = brdf_NdotL_sp * brdf_shadowAtten_sp;
          float3 brdf_H_sp = normalize(brdf_V + r15.xyz);  // V + L (r15.xyz = L at this point)
          float brdf_NdotH_sp = saturate(dot(brdf_H_sp, r6.xyw));
          float brdf_VdotH_sp = saturate(dot(brdf_V, brdf_H_sp));
          r16.x = dynamicLights_g[r2.w].color.x;
          r16.y = dynamicLights_g[r2.w].color.y;
        r16.z = dynamicLights_g[r2.w].color.z;
        r16.xyz *= csLocalSpotVis;
          // ── BRDF Diffuse (Hammon) ──
          float3 brdf_vanilla_diffuse_sp = r16.xyz * brdf_combinedAtten_sp;
          if (brdf_use_hammon) {
            brdf_vanilla_diffuse_sp *= lerp(float3(1,1,1),
                HammonDiffuseCorrection(saturate(brdf_rawNdotL_sp), brdf_NdotV, brdf_NdotH_sp, brdf_VdotH_sp, brdf_roughness),
                brdf_diffuse_str);
          }
          r14.xyz = brdf_vanilla_diffuse_sp + r14.xyz;
          // ── Specular ──
          r17.x = dynamicLights_g[r2.w].specularIntensity;
          r17.y = dynamicLights_g[r2.w].specularGlossiness;
          float brdf_gloss_sp = r17.y * r2.y;
          float brdf_blinn_sp = exp2(log2(max(brdf_NdotH_sp, 0.0001f)) * max(brdf_gloss_sp, 0.001f));
          float3 brdf_spec_sp = brdf_blinn_sp * brdf_combinedAtten_sp;
          if (brdf_use_ggx) {
            float brdf_NdotL_sp = saturate(brdf_rawNdotL_sp);
            float brdf_gloss_sp_safe = max(brdf_gloss_sp, 0.001f);
            float brdf_rough_sp = clamp(min(brdf_roughness, pow(2.0f / (brdf_gloss_sp_safe + 2.0f), 0.25f)), 0.08f, 1.0f);
            float3 brdf_ggx_spec_sp = GGX_Specular(brdf_NdotH_sp, brdf_NdotV, brdf_NdotL_sp, brdf_VdotH_sp, brdf_rough_sp, brdf_F0);
            brdf_ggx_spec_sp *= MultiScatterCompensation(brdf_NdotV, brdf_NdotL_sp, brdf_rough_sp, brdf_F0);
            brdf_spec_sp = lerp(brdf_spec_sp,
                                SoftClampSpecular(brdf_ggx_spec_sp * (brdf_shadowAtten_sp * brdf_NdotL_sp), brdf_specular_peak),
                                brdf_specular_str);
          }
          r13.yzw = r16.xyz * brdf_spec_sp * r17.x + r13.yzw;
        }
      }
      r2.x = (int)r2.x + 1;
    }
    r2.xyw = r14.xyz * r12.www + r10.xyz;
    r8.xyz = r13.yzw * r12.www + r8.xyz;
  } else {
    r1.y = lightIndices_g[r3.y].pointLightCount;
    r1.y = min(63, (uint)r1.y);
    r9.xyzw = float4(0,0,0,0);
    while (true) {
      r1.w = cmp((uint)r9.w >= (uint)r1.y);
      if (r1.w != 0) break;
      r1.w = lightIndices_g[r3.y].pointLightIndices[r9.w];
      r10.x = dynamicLights_g[r1.w].pos.x;
      r10.y = dynamicLights_g[r1.w].pos.y;
      r10.z = dynamicLights_g[r1.w].pos.z;
      r10.xyz = r10.xyz + -r5.xyz;
      r3.z = dot(r10.xyz, r10.xyz);
      r6.z = sqrt(r3.z);
      r8.w = dynamicLights_g[r1.w].radiusInv;
      r6.z = r8.w * r6.z;
      r8.w = dynamicLights_g[r1.w].attenuation;
      r6.z = log2(abs(r6.z));
      r6.z = r8.w * r6.z;
      r6.z = exp2(r6.z);
      r6.z = 1 + -r6.z;
      r6.z = max(0, r6.z);
      r8.w = cmp(0 < r6.z);
      if (r8.w != 0) {
        float brdf_rawDistAtten_env = r6.z;
        float brdf_translucency_env = dynamicLights_g[r1.w].translucency;
        r3.z = rsqrt(r3.z);
        r10.xyz = r10.xyz * r3.zzz;
        float brdf_rawNdotL_env = dot(r10.xyz, r6.xyw);
        float brdf_maxNdotL_env = max(brdf_rawNdotL_env, brdf_translucency_env);
        float brdf_combinedAtten_env = brdf_rawDistAtten_env * brdf_maxNdotL_env;
        // Compute H early for Hammon
        float3 brdf_H_env = normalize(brdf_V + r10.xyz);  // V + L
        float brdf_NdotH_env = saturate(dot(brdf_H_env, r6.xyw));
        float brdf_VdotH_env = saturate(dot(brdf_V, brdf_H_env));
        r10.x = dynamicLights_g[r1.w].color.x;
        r10.y = dynamicLights_g[r1.w].color.y;
        r10.z = dynamicLights_g[r1.w].color.z;
        // Env path (diffuse only), point light. This loop and the spot loop below
        // were the two the local march missed: the spec branch above has them and
        // this branch did not, so an env-lit surface got no contact shadow from
        // its local lights at all. r10.xyz holds the colour, r11.xyz still holds
        // the normalised light vector but brdf_rawNdotL_env has already consumed
        // it by now, and r1.w is the light index.
        // Extended Shadows cube shadow: it takes over this lamp's local contact term where it covers the lamp (M5.6b).
        // Zero diffuse attenuation or zero lamp colour leaves this lamp no diffuse and no specular light: skip the cube
        // filter for it, except in the Debug View that shows every matched slot.
        float extPointCoverage = 0.0;
        float extPointVis = 1.0;
        if (extPointActive && ((brdf_combinedAtten_env != 0.0 && any(r10.xyz != 0.0)) || shader_injection_data.ext_point_shadow_debug >= 0.5f)) {
          extPointVis = FalcomExtPointShadow(dynamicLights_g[r1.w].pos, r5.xyz, cortaoSurfaceN, (uint)(int)r1.w,
                                             extCubeRecordSlot_g, extPointRotation, extPointCameraDist, extPointDistanceFade,
                                             extCubeLights_g, extCubeDepth_g, samPoint_s, extCubeCmpSampler_g,
                                             extPointShadowDebug, extPointCoverage);
        }
        r10.xyz *= lerp(csLocalPointVis, 1.0, extPointCoverage) * extPointVis;
        // ── BRDF Diffuse (Hammon) ──
        float3 brdf_vanilla_diffuse_env = r10.xyz * brdf_combinedAtten_env;
        if (brdf_use_hammon) {
          brdf_vanilla_diffuse_env *= lerp(float3(1,1,1),
              HammonDiffuseCorrection(saturate(brdf_rawNdotL_env), brdf_NdotV, brdf_NdotH_env, brdf_VdotH_env, brdf_roughness),
              brdf_diffuse_str);
        }
        r9.xyz = brdf_vanilla_diffuse_env + r9.xyz;
      }
      r9.w = (int)r9.w + 1;
    }
    r7.xyz = r9.xyz * r12.www + r7.xyz;
    r1.y = lightIndices_g[r3.y].spotLightCount;
    r1.y = min(63, (uint)r1.y);
    r9.yw = localShadowResolutionInv_g * float2(1.25,-1.25);
    r9.xz = float2(0,0);
    r10.xyzw = float4(0,0,0,0);
    while (true) {
      r1.w = cmp((uint)r10.w >= (uint)r1.y);
      if (r1.w != 0) break;
      r1.w = lightIndices_g[r3.y].spotLightIndices[r10.w];
      r11.x = dynamicLights_g[r1.w].pos.x;
      r11.y = dynamicLights_g[r1.w].pos.y;
      r11.z = dynamicLights_g[r1.w].pos.z;
      r11.xyz = r11.xyz + -r5.xyz;
      r3.z = dot(r11.xyz, r11.xyz);
      r6.z = rsqrt(r3.z);
      r11.xyz = r11.xyz * r6.zzz;
      r15.x = dynamicLights_g[r1.w].vec.x;
      r15.y = dynamicLights_g[r1.w].vec.y;
      r15.z = dynamicLights_g[r1.w].vec.z;
      r15.w = dynamicLights_g[r1.w].spotAngleInv;
      r6.z = dot(r11.xyz, r15.xyz);
      r6.z = max(0, r6.z);
      r6.z = 1 + -r6.z;
      r6.z = r6.z * r15.w;
      r8.w = dynamicLights_g[r1.w].attenuationAngle;
      r6.z = log2(r6.z);
      r6.z = r8.w * r6.z;
      r6.z = exp2(r6.z);
      r6.z = 1 + -r6.z;
      r6.z = max(0, r6.z);
      r8.w = cmp(0 < r6.z);
      if (r8.w != 0) {
        r3.z = sqrt(r3.z);
        r8.w = dynamicLights_g[r1.w].radiusInv;
        r3.z = r8.w * r3.z;
        r8.w = dynamicLights_g[r1.w].attenuation;
        r3.z = log2(abs(r3.z));
        r3.z = r8.w * r3.z;
        r3.z = exp2(r3.z);
        r3.z = 1 + -r3.z;
        r3.z = max(0, r3.z);
        r3.z = r6.z * r3.z;
        r6.z = cmp(0 < r3.z);
        if (r6.z != 0) {
          r12.x = dynamicLights_g[r1.w].translucency;
          r12.y = dynamicLights_g[r1.w].shadowmapIndex;
          r6.z = cmp((int)r12.y != -1);
          if (r6.z != 0) {
            r15.xyzw = spotShadowMatrices_g[r12.y]._m00_m10_m20_m30;
            r17.xyzw = spotShadowMatrices_g[r12.y]._m01_m11_m21_m31;
            r19.xyzw = spotShadowMatrices_g[r12.y]._m02_m12_m22_m32;
            r20.xyzw = spotShadowMatrices_g[r12.y]._m03_m13_m23_m33;
            r14.x = dot(r5.xyzw, r15.xyzw);
            r14.y = dot(r5.xyzw, r17.xyzw);
            r14.z = dot(r5.xyzw, r19.xyzw);
            r6.z = dot(r5.xyzw, r20.xyzw);
            r15.xyz = r14.xyz / r6.zzz;
            r15.w = (uint)r12.y;
            r6.z = spotShadowMaps.SampleCmpLevelZero(SmplShadow_s, r15.xyw, r15.z).x;
            r14.xy = r15.xy + r9.yx;
            r14.z = r15.w;
            r8.w = spotShadowMaps.SampleCmpLevelZero(SmplShadow_s, r14.xyz, r15.z).x;
            r8.w = 0.200000003 * r8.w;
            r6.z = r6.z * 0.200000003 + r8.w;
            r14.xy = r15.xy + r9.wz;
            r8.w = spotShadowMaps.SampleCmpLevelZero(SmplShadow_s, r14.xyz, r15.z).x;
            r6.z = r8.w * 0.200000003 + r6.z;
            r14.xy = r15.xy + r9.xy;
            r8.w = spotShadowMaps.SampleCmpLevelZero(SmplShadow_s, r14.xyz, r15.z).x;
            r6.z = r8.w * 0.200000003 + r6.z;
            r14.xy = r15.xy + r9.zw;
            r8.w = spotShadowMaps.SampleCmpLevelZero(SmplShadow_s, r14.xyz, r15.z).x;
            r6.z = r8.w * 0.200000003 + r6.z;
            r3.z = r6.z * r3.z;
          }
          // ── BRDF Spot Light (env path, diffuse only) ──
          float brdf_shadowAtten_env_sp = r3.z;
          float brdf_rawNdotL_env_sp = dot(r11.xyz, r6.xyw);
          float brdf_maxNdotL_env_sp = max(brdf_rawNdotL_env_sp, r12.x);
          float brdf_combinedAtten_env_sp = brdf_maxNdotL_env_sp * brdf_shadowAtten_env_sp;
          float3 brdf_H_env_sp = normalize(brdf_V + r11.xyz);
          float brdf_NdotH_env_sp = saturate(dot(brdf_H_env_sp, r6.xyw));
          float brdf_VdotH_env_sp = saturate(dot(brdf_V, brdf_H_env_sp));
          r11.x = dynamicLights_g[r1.w].color.x;
          r11.y = dynamicLights_g[r1.w].color.y;
          r11.z = dynamicLights_g[r1.w].color.z;
          // Env path (diffuse only), spot light -- the second half of the pair the
          // local march missed. brdf_rawNdotL_env_sp has already consumed r11.xyz
          // as the light vector, so the colour that overwrote it is free to be
          // scaled here, and the spot shadow map if shadowmapIndex != -1 has
          // already been folded into r3.z.
          r11.xyz *= csLocalSpotVis;
          // ── BRDF Diffuse (Hammon) ──
          float3 brdf_vanilla_diffuse_env_sp = r11.xyz * brdf_combinedAtten_env_sp;
          if (brdf_use_hammon) {
            brdf_vanilla_diffuse_env_sp *= lerp(float3(1,1,1),
                HammonDiffuseCorrection(saturate(brdf_rawNdotL_env_sp), brdf_NdotV, brdf_NdotH_env_sp, brdf_VdotH_env_sp, brdf_roughness),
                brdf_diffuse_str);
          }
          r10.xyz = brdf_vanilla_diffuse_env_sp + r10.xyz;
        }
      }
      r10.w = (int)r10.w + 1;
    }
    r2.xyw = r10.xyz * r12.www + r7.xyz;
  }
  r6.xyz = r8.xyz * r7.www;
  r2.xyw = r18.xyz * r2.xyw + r6.xyz;
  r1.y = cmp(0 < r4.y);
  r0.x = dot(r0.xyz, float3(0.298999995,0.587000012,0.114));
  r0.x = r0.x + -r4.y;
  r0.x = max(0, r0.x);
  r0.x = r0.x / r4.y;
  r0.x = min(1, r0.x);
  r0.x = r1.y ? r0.x : 1;
  r0.y = r14.w * r3.w;
  r0.x = r0.y * r0.x;
  r0.y = -1 + r0.w;
  r0.y = r4.z * r0.y + 1;
  r0.x = r0.x * r0.y;
  r0.y = 1 + -r4.x;
  r0.y = r4.w * r0.y;
  r0.y = mapAOIntensity_g * r0.y;
  if (cortaoAmbientOnly) r0.y = 0.0;  // CORTAO M6c: AO already applied to the ambient term
  r3.yzw = r2.xyw * mapAOColor_g.xyz + -r2.xyw;
  r0.yzw = r0.yyy * r3.yzw + r2.xyw;
  r1.y = -fogNearDistance_g + -r3.x;
  r1.y = saturate(fogFadeRangeInv_g * r1.y);
  r1.w = -fogHeight_g + r5.y;
  r1.w = saturate(fogHeightRangeInv_g * r1.w);
  r1.y = r1.y * r1.w;
  r1.y = fogIntensity_g * r1.y;
  r1.z = (int)r1.z & 16;
  r1.w = -r2.z * 0.0322580636 + 1;
  r1.z = r1.z ? r1.w : 1;
  r1.y = r1.y * r13.x;
  r1.y = r1.y * r1.z;
  const float vbgiFogKeep = 1.0 - r1.y;
  r2.xyz = fogColor_g.xyz + -r0.yzw;
  r0.yzw = r1.yyy * r2.xyz + r0.yzw;
  r1.y = -r3.x / skyLutCameraFarClip_g;
  r2.xy = invVPSize_g.xy * v0.xy;
  r1.y = -skyLutNearOverFarClip_g + r1.y;
  r1.z = -skyLutNearOverFarClip_g + 1;
  r2.z = r1.y / r1.z;
  r1.yzw = atmosphereInscatterLUT.SampleLevel(samLinear_s, r2.xyz, 0).xyz;
  r2.xyz = atmosphereExtinctionLUT.SampleLevel(samLinear_s, r2.xyz, 0).xyz;
  const float3 vbgiTransmittance = vbgiFogKeep * r2.xyz;
  r0.yzw = r0.yzw * r2.xyz + r1.yzw;
  if (outlineShapeCount_g != 0) {
    r1.yz = -outlineShapeMaskUVParam_g.xy + r5.xz;
    r1.yz = outlineShapeMaskUVParam_g.zw * r1.yz;
    r2.xy = cmp(r1.yz >= float2(0,0));
    r1.w = r2.y ? r2.x : 0;
    r2.xy = cmp(float2(1,1) >= r1.yz);
    r2.x = r2.y ? r2.x : 0;
    r1.w = r2.x ? r1.w : 0;
    if (r1.w != 0) {
      r1.y = outlineShapeMask.SampleLevel(samLinear_s, r1.yz, 0).x;
    } else {
      r1.y = 1;
    }
    r5.w = 1;
    r2.xyz = r0.yzw;
    r1.z = 0;
    while (true) {
      r1.w = cmp((uint)r1.z >= outlineShapeCount_g);
      if (r1.w != 0) break;
      r3.x = outlineShapes_g[r1.z].gradation_sharpness;
      r3.y = outlineShapes_g[r1.z].height_base;
      r3.z = outlineShapes_g[r1.z].height_width;
      r3.w = outlineShapes_g[r1.z].height_gradation_width;
      r1.w = r5.y + -r3.y;
      r2.w = cmp(r3.z >= abs(r1.w));
      if (r2.w != 0) {
        r4.x = outlineShapes_g[r1.z].mtx._m00;
        r4.y = outlineShapes_g[r1.z].mtx._m10;
        r4.z = outlineShapes_g[r1.z].mtx._m20;
        r4.w = outlineShapes_g[r1.z].mtx._m30;
        r6.x = outlineShapes_g[r1.z].mtx._m02;
        r6.y = outlineShapes_g[r1.z].mtx._m32;
        r6.z = outlineShapes_g[r1.z].mtx._m12;
        r6.w = outlineShapes_g[r1.z].mtx._m22;
        r7.x = outlineShapes_g[r1.z].color.x;
        r7.y = outlineShapes_g[r1.z].color.y;
        r7.z = outlineShapes_g[r1.z].color.z;
        r7.w = outlineShapes_g[r1.z].color.w;
        r8.x = outlineShapes_g[r1.z].type;
        r8.y = outlineShapes_g[r1.z].radius;
        r8.z = outlineShapes_g[r1.z].gradation_size.x;
        r8.w = outlineShapes_g[r1.z].gradation_size.y;
        r2.w = abs(r1.w) + r3.w;
        r2.w = cmp(r3.z < r2.w);
        r1.w = r3.z + -abs(r1.w);
        r1.w = r1.w / r3.w;
        r1.w = log2(r1.w);
        r1.w = 0.25 * r1.w;
        r1.w = exp2(r1.w);
        r1.w = r2.w ? r1.w : 1;
        if (r8.x == 0) {
          r6.x = r4.w;
          r3.yz = -r6.xy + r5.xz;
          r2.w = dot(r3.yz, r3.yz);
          r2.w = sqrt(r2.w);
          r3.y = cmp(r8.y < r2.w);
          r3.z = r8.y + -r8.z;
          r3.w = cmp(r2.w >= r3.z);
          r9.x = ~(int)r3.w;
          r2.w = -r3.z + r2.w;
          r2.w = r2.w / r8.z;
          r2.w = r3.w ? r2.w : 0;
          r2.w = r3.y ? 0 : r2.w;
          r3.y = (int)r3.y | (int)r9.x;
        } else {
          r3.z = cmp((int)r8.x == 1);
          if (r3.z != 0) {
            r3.z = outlineShapes_g[r1.z].fan_angle;
            r6.xz = r4.wz;
            r9.xy = -r6.xy + r5.xz;
            r3.w = dot(r9.xy, r9.xy);
            r9.z = sqrt(r3.w);
            r9.w = cmp(r8.y < r9.z);
            r8.y = r8.y + -r8.z;
            r3.w = rsqrt(r3.w);
            r9.xy = r9.xy * r3.ww;
            r3.w = dot(r6.zw, r9.xy);
            r9.x = 1 + -abs(r3.w);
            r9.x = sqrt(r9.x);
            r9.y = abs(r3.w) * -0.0187292993 + 0.0742610022;
            r9.y = r9.y * abs(r3.w) + -0.212114394;
            r9.y = r9.y * abs(r3.w) + 1.57072878;
            r10.x = r9.y * r9.x;
            r10.x = r10.x * -2 + 3.14159274;
            r3.w = cmp(r3.w < -r3.w);
            r3.w = r3.w ? r10.x : 0;
            r3.w = r9.y * r9.x + r3.w;
            r9.x = cmp(r3.z >= r3.w);
            r9.y = ~(int)r9.x;
            r10.x = 6.28318548 * r9.z;
            r3.zw = r10.xx * r3.zw;
            r3.w = 0.159154937 * r3.w;
            r3.z = r3.z * 0.159154937 + -r3.w;
            r3.z = r3.z / r8.z;
            r3.z = min(1, r3.z);
            r3.z = 1 + -r3.z;
            r3.w = r9.z + -r8.y;
            r3.w = r3.w / r8.z;
            r3.w = min(1, r3.w);
            r3.z = max(r3.z, r3.w);
            r3.z = r9.x ? r3.z : 0;
            r2.w = r9.w ? 0 : r3.z;
            r3.y = (int)r9.w | (int)r9.y;
          } else {
            r3.z = cmp((int)r8.x == 2);
            r4.x = dot(r5.xyzw, r4.xyzw);
            r4.y = dot(r5.xwyz, r6.xyzw);
            r4.zw = cmp(r4.xy < float2(0.5,0.5));
            r3.w = r4.w ? r4.z : 0;
            r4.zw = cmp(float2(-0.5,-0.5) < r4.xy);
            r4.z = r4.w ? r4.z : 0;
            r3.w = r4.z ? r3.w : 0;
            r4.zw = float2(0.5,0.5) + -r8.zw;
            r6.xy = cmp(abs(r4.xy) < r4.zw);
            r6.x = r6.y ? r6.x : 0;
            r4.xy = abs(r4.xy) + -r4.zw;
            r4.xy = r4.xy / r8.zw;
            r4.x = max(r4.x, r4.y);
            r4.x = r6.x ? 0 : r4.x;
            r4.x = r3.w ? r4.x : 0;
            r3.w = r3.w ? r6.x : -1;
            r2.w = r3.z ? r4.x : 0;
            r3.y = r3.z ? r3.w : 0;
          }
        }
        r2.w = log2(r2.w);
        r2.w = r3.x * r2.w;
        r2.w = exp2(r2.w);
        r2.w = r7.w * r2.w;
        r2.w = r2.w * r1.y;
        r1.w = r2.w * r1.w;
        r3.xzw = r7.xyz + -r2.xyz;
        r3.xzw = r1.www * r3.xzw + r2.xyz;
        r2.xyz = r3.yyy ? r2.xyz : r3.xzw;
      }
      r1.z = (int)r1.z + 1;
    }
    r0.yzw = r2.xyz;
  }
  r0.x = saturate(0.100000001 * r0.x);
  r2.y = r16.w ? r0.x : 0;
  r2.xzw = float3(255,255,255);
  r2.xyzw = float4(0,255,0,0) * r2.xyzw;
  o1.xyzw = (uint4)r2.xyzw;
  r0.x = 65.5350037 * r1.x;
  r0.x = (uint)r0.x;
  o2.y = min(0x0000ffff, (uint)r0.x);
  o0.xyz = FalcomApplyShadowTerms(r0.yzw, v1.xy, csIsCharacter > 0.5, samPoint_s,
                                  contactShadowTex);

  // Probe ambient debug — character pixel path
  if (shader_injection_data.vbgi_cascade_debug > 0.5f) {
    float3 probeAmbient = lightProbe_g[0].xyz;
    o0.xyz = probeAmbient * 0.5;
    o0.w = 1;
    o1.xyzw = r2.xyzw;
    o2.xy = r3.xy;
    o2.x = 0;
    return;
  }

  if (shader_injection_data.gtvbao_vbgi_bound > 0.5f) {
    o0.xyz += cachedVBGI * vbgiTransmittance;
  }
  // SSR replacement debug views (read-only overrides, evaluated first).
  // Visualize SSR chain stages fullscreen on lit surfaces: 1 = scene color,
  // 2 = fused SSR output (march + temporal), 3 = lighting SSR texture. Value 4
  // (lighting color) and 0 mean no override here: fall through to the normal
  // output and the existing debug views below. For judging what each stage sees.
  // (Single-pass game: stages 2 and 3 both read the fused SSR buffer.)
  float ssrReplacementDbg = shader_injection_data.dynCube_ssr_replacement_debug;
  if (ssrReplacementDbg > 0.5f && ssrReplacementDbg < 3.5f) {
    if (ssrReplacementDbg < 1.5f) {
      o0.xyz = colorTexture.SampleLevel(samPoint_s, v1.xy, 0).xyz;  // scene color
    } else {
      o0.xyz = texSSRMap_g.SampleLevel(SmplLinearClamp_s, v1.xy, 0).rgb;  // fused SSR output
    }
  } else if (ssrReplacementDbg < 0.5f && dynCubeNewSSRActive && (shader_injection_data.dynCube_debug == 9.f
      || shader_injection_data.dynCube_debug == 10.f
      || shader_injection_data.dynCube_debug == 12.f || shader_injection_data.dynCube_debug == 13.f)) {
    float2 ssrUV = resolutionScaling_g.xy * v1.zw;
    float4 ssrTap = dynCubeSSRTex.SampleLevel(SmplLinearClamp_s, ssrUV, 0);  // blurred
    if (shader_injection_data.dynCube_debug == 9.f) {
      o0.xyz = ssrTap.rgb;   // SSR Result (blurred)
    } else if (shader_injection_data.dynCube_debug == 10.f) {
      o0.xyz = float3(ssrTap.a, ssrTap.a, ssrTap.a);  // SSR Confidence
    } else if (shader_injection_data.dynCube_debug == 12.f) {
      o0.xyz = dynCubeSSRRawTex.SampleLevel(SmplLinearClamp_s, ssrUV, 0).rgb;  // SSR Raw
    } else {
      float minEdge = min(min(ssrUV.x, 1.0 - ssrUV.x), min(ssrUV.y, 1.0 - ssrUV.y));
      float edgeConf = smoothstep(0.0, max(shader_injection_data.dynCube_ssr_edge_fade * 0.25, 1e-4), minEdge);
      o0.xyz = float3(edgeConf, edgeConf, edgeConf);  // SSR Edge Fade
    }
  } else if (ssrReplacementDbg < 0.5f && dynCubeReflResolveActive && shader_injection_data.dynCube_debug == 11.f) {
    // Reflection Source: RED=SSR, GREEN=Dynamic, BLUE=Vanilla.
    o0.xyz = !dynCubeReflActive ? float3(0, 0, 0)
           : (dynCubeReflSrc == 0) ? float3(1, 0, 0)
           : (dynCubeReflSrc == 1) ? float3(0, 1, 0)
                                   : float3(0, 0, 1);
  }
  if (shader_injection_data.ext_point_shadow_debug > 0.5f) o0.rgb = FalcomExtPointShadowDebugColor(extPointShadowDebug);
  o0.w = 1;
  o2.x = 0;
  return;
}