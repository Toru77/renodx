// ---- Created with 3Dmigoto v1.4.1 on Thu Aug 20 07:13:29 2026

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
    float volumeFogIntensity;      // Offset:  132
    uint flag;                     // Offset:  136
    float reserve;                 // Offset:  140
};

#include "../../../world/shaders/world_rt_lamps.hlsli"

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
  float fogExp_g : packoffset(c32);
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
  float2 cloudShadowOffset_g : packoffset(c74);
  float cloudShadowScale_g : packoffset(c74.z);
  float4x4 prevViewProj_g : packoffset(c75);
  float2 jitterDiff_g : packoffset(c79);
  float4 shadowBlurRadius_g : packoffset(c80);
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

cbuffer cb_volume_fog : register(b7)
{
  float volumeLightBrightness_g : packoffset(c0);
  float volumeDensity_g : packoffset(c0.y);
  float volumeCameraFarOverMaxFar_g : packoffset(c0.z);
  float volumeCameraFarClip_g : packoffset(c0.w);
  float volumeNearOverFarClip_g : packoffset(c1);
  float volumeNearDistance_g : packoffset(c1.y);
  float volumeFarDistance_g : packoffset(c1.z);
  uint volumeShapeCount_g : packoffset(c1.w);
  float4 volumeColor_g : packoffset(c2);
  float2 voulumeLightTileSizeInv_g : packoffset(c3);
  float combineAlpha_g : packoffset(c3.z);
  float temporalRatioMax_g : packoffset(c3.w);
  float2 prevScaling_g : packoffset(c4);
  float2 prevUVClamp_g : packoffset(c4.z);
  float volumeNearFadeInv_g : packoffset(c5);
  float volumeNearFadeValue_g : packoffset(c5.y);
  float temporalRatioMin_g : packoffset(c5.z);
  float densityScale_g : packoffset(c5.w);
}

cbuffer cb_deferred : register(b4)
{
  float2 shadowUVClamp_g : packoffset(c0);
  float3 mapAOColor_g : packoffset(c1);
  float mapAOIntensity_g : packoffset(c1.w);
  float3 shadowEdgeColor_g : packoffset(c2);
  float shadowEdgeSharpness_g : packoffset(c2.w);
}

SamplerState samPoint_s : register(s0);
SamplerState samLinear_s : register(s1);
SamplerState SmplLinearWrap_s : register(s11);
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
Texture2D<float4> shadowTexture : register(t7);
Texture2D<float4> outlinePrepareTexture : register(t8);
StructuredBuffer<LightParam> dynamicLights_g : register(t11);
StructuredBuffer<LightIndexData> lightIndices_g : register(t12);
Texture2D<float4> rtxdiDebugValue_g : register(t44);
Texture2D<uint> rtxdiDebugStatus_g : register(t45);
// t46: PT final-shading debug words (A6): Selected Light tuple, sun visibility word, sun detail.
Texture2D<uint4> rtxdiSunDetail_g : register(t46);
StructuredBuffer<float4x4> spotShadowMatrices_g : register(t14);
TextureCube<float4> texEnvMap_g : register(t17);
TextureCube<float4> dynCubeHistPosTex : register(t29);  // dynamic cube history world pos (.a = capture validity)
TextureCubeArray<float4> dynCubeProbeColorArray : register(t54);  // multi-probe captured colours (4 cubes / 24 slices)
TextureCubeArray<float4> dynCubeProbePosArray : register(t55);    // multi-probe captured world positions
StructuredBuffer<float4> dynCubeProbeOrigins : register(t56);     // xyz = probe origin WS, w = valid
TextureCube<float4> dynCubeVanillaTex : register(t30);  // game's vanilla cubemap (fallback layer)
Texture2D<float4> dynCubeSSRTex : register(t31);        // blurred SSR result (rgb=color, a=confidence)
Texture2D<float4> dynCubeSSRRawTex : register(t32);     // raw SSR result (debug 12)
  Texture2DArray<float4> spotShadowMaps : register(t18);
Texture3D<float4> atmosphereInscatterLUT : register(t19);
Texture3D<float4> atmosphereExtinctionLUT : register(t20);
Texture2D<float4> texMirror_g : register(t21);
Texture2D<float4> texSSRMap_g : register(t24);
Texture2D<float4> ssrMarchTex : register(t28);  // captured vanilla ssr1 result (replacement debug view 2)
  Texture3D<float4> volumeFogTexture_g : register(t26);
Texture2D<float4> texCloudShadow : register(t27);
Texture2D<float4> contactShadowTex : register(t34);     // Contact Shadows term + diagnostics (rgba8_unorm)
// t35 carries the IS-FAST volume for the local-light contact march. It cannot
// reuse t24: on Sora 2nd that is texSSRMap_g, which the game samples.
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
// WRV M3.1: t52 is the resolved specular reflection (rgb radiance, a coverage). Bound while wrv_spec_bound, except
// while path-traced reflections are active (pt_refl_override), which replace this site instead.
Texture2D<float4> wrvSpecTex : register(t52);
// t47 is the path-traced diffuse GI (rgba16f, depth size; world/pt): rgb irradiance, a = valid. Bound while pt_gi_bound.
Texture2D<float4> ptGiTexture : register(t47);
// t42 is the PT world-traced sun visibility for game-lit pixels: rgb = foliage tint, a = RT visibility (negative = unknown).
// Bound while pt_sun_vis_bound.
Texture2D<float4> ptSunVisibility_g : register(t42);
// t48 is the path-traced reflection (rgba16f, depth size; world/pt M4): rgb reflection, a = hit distance (0 = none).
// Bound while pt_refl_bound.
Texture2D<float4> ptReflTexture : register(t48);
#include "../../../shared.h"
#define RTXDI_DEBUG_BRIGHTNESS (shader_injection_data.rtxdi_debug_brightness)
#include "../../../world/shaders/world_rtxdi_debug.hlsli"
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
#include "../../../reference/rendering.hlsl"

// 3Dmigoto declarations
#define cmp -

float3 RtxdiDebugPixel(uint2 pixel, uint consumer_decision)
{
  const uint view = (uint)shader_injection_data.rtxdi_debug_view;
  if (view == RTXDI_DEBUG_VIEW_OFF) return 0.0;

  const bool pt_view = view >= PT_DEBUG_VIEW_SHARC && view <= PT_DEBUG_VIEW_FORWARD_REFLECTION;
  uint status_width, status_height;
  uint status_word = RTXDI_N1_STATUS_INVALID;
  bool status_bound = false;
  const bool needs_status = view == RTXDI_DEBUG_VIEW_LOCAL_STATUS || view == RTXDI_DEBUG_VIEW_RECEIVER_CLASS
                            || view == RTXDI_DEBUG_VIEW_RAW_DIFFUSE || view == RTXDI_DEBUG_VIEW_FILTERED_DIFFUSE
                            || view == RTXDI_DEBUG_VIEW_DISTANCE_VALIDITY
                            || view == RTXDI_DEBUG_VIEW_DISTANCE_MAGNITUDE || pt_view;
  if (needs_status && shader_injection_data.rtxdi_debug_bound > 0.5f) {
    rtxdiDebugStatus_g.GetDimensions(status_width, status_height);
    status_bound = pixel.x < status_width && pixel.y < status_height;
    if (status_bound) status_word = rtxdiDebugStatus_g.Load(int3(pixel, 0));
  }

  uint value_width, value_height;
  float4 value = 0.0;
  bool value_bound = false;
  const bool needs_value = view == RTXDI_DEBUG_VIEW_RAW_DIFFUSE || view == RTXDI_DEBUG_VIEW_DISTANCE_VALIDITY
                           || view == RTXDI_DEBUG_VIEW_DISTANCE_MAGNITUDE || pt_view;
  if (needs_value && shader_injection_data.rtxdi_debug_bound > 0.5f) {
    rtxdiDebugValue_g.GetDimensions(value_width, value_height);
    value_bound = pixel.x < value_width && pixel.y < value_height;
    if (value_bound) value = rtxdiDebugValue_g.Load(int3(pixel, 0));
  }

  // A18 PT views: SHARC shows cached radiance where the cache answered, Material the hit albedo where it was found,
  // ReSTIR a heat ramp of the selected channel, Raw and Final the written radiance.
  if (pt_view) {
    if (!status_bound || !value_bound) return RtxdiDebugUnavailable(pixel);
    if (view == PT_DEBUG_VIEW_SHARC && status_word != 1u) return PtDebugStatusColor(view, status_word);
    if (view == PT_DEBUG_VIEW_MATERIAL) {
      // A21: world_pt_initial writes display colours with status 0, or status 4 where the pixel has no surface.
      if (status_word == 4u) return PtDebugStatusColor(view, status_word);
      return value.rgb * RtxdiDebugScale();
    }
    if (view == PT_DEBUG_VIEW_FORWARD_REFLECTION) {
      // A74 M3.2: forward pass status 4 = no character export, 2 = exported without a character surface, 0 = traced.
      // F4.0: alpha 0 = display colour (hit source/albedo channels), shown at 1.0x.
      if (status_word == 4u) return float3(0.08, 0.08, 0.08);
      if (status_word == 2u) return float3(1.0, 0.0, 1.0);
      return value.a > 0.5 ? value.rgb * RtxdiDebugScale() : value.rgb;
    }
    if (view == PT_DEBUG_VIEW_REFLECTION_WORLD) {
      // A53: final shading writes display colours; alpha 1 marks the difference channel for the debug brightness, alpha 0
      // the false-colour palette and (M4) the albedo channels 0 and 4, shown at 1.0x; status 4 has no traced value, status 1
      // is sky.
      if (status_word == 4u) return float3(0.08, 0.08, 0.08);
      if (status_word == 1u) return float3(0.1, 0.25, 1.0);
      return value.a > 0.5 ? value.rgb * RtxdiDebugScale() : value.rgb;
    }
    if (view == PT_DEBUG_VIEW_AO) {
      if (status_word == 4u) return float3(0.08, 0.08, 0.08);
      return saturate(value.r).xxx * RtxdiDebugScale();
    }
    if (view == PT_DEBUG_VIEW_RESTIR) {
      if (!isfinite(value.r) || value.r < 0.0) return float3(1.0, 0.0, 1.0) * RtxdiDebugScale();
      // A20.3: the final pass writes the selected channel id into value.g.
      const uint channel = (uint)round(value.g);
      if (channel == PT_DEBUG_CHANNEL_PATH_LENGTH || channel == PT_DEBUG_CHANNEL_RC_LENGTH
          || channel == PT_DEBUG_CHANNEL_INITIAL_VS_REUSED) {
        const float3 palette[8] = {float3(0.0, 0.0, 0.0), float3(0.0, 0.25, 1.0), float3(0.0, 1.0, 0.0),
                                   float3(1.0, 1.0, 0.0), float3(1.0, 0.5, 0.0), float3(1.0, 0.0, 0.0),
                                   float3(1.0, 0.0, 1.0), float3(1.0, 1.0, 1.0)};
        return palette[min((uint)round(value.r), 7u)] * RtxdiDebugScale();
      }
      if (channel == PT_DEBUG_CHANNEL_M || channel == PT_DEBUG_CHANNEL_AGE) {
        const float heat = value.r / (value.r + 8.0);
        return (heat < 0.5 ? lerp(float3(0.0, 0.0, 1.0), float3(0.0, 1.0, 0.0), heat * 2.0)
                           : lerp(float3(0.0, 1.0, 0.0), float3(1.0, 0.0, 0.0), heat * 2.0 - 1.0)) * RtxdiDebugScale();
      }
      return RtxdiDebugRadiance(value.rrr);
    }
    // A21: Final Diffuse and Final Specular are shown linearly; Raw keeps the log mapping.
    if (view == PT_DEBUG_VIEW_FINAL_DIFFUSE || view == PT_DEBUG_VIEW_FINAL_SPECULAR) {
      return saturate(value.rgb) * RtxdiDebugScale();
    }
    return RtxdiDebugRadiance(value.rgb);
  }

  uint tuple_width, tuple_height;
  uint4 tuple = 0u;
  bool tuple_bound = false;
  if (view == RTXDI_DEBUG_VIEW_SELECTED_LIGHT && shader_injection_data.rtxdi_sun_detail_bound > 0.5f) {
    rtxdiSunDetail_g.GetDimensions(tuple_width, tuple_height);
    tuple_bound = pixel.x < tuple_width && pixel.y < tuple_height;
    if (tuple_bound) tuple = rtxdiSunDetail_g.Load(int3(pixel, 0));
  }


  uint sun_width, sun_height;
  uint sun_status = RTXDI_SUN_STATUS_UNKNOWN;
  bool sun_bound = false;
  if (view == RTXDI_DEBUG_VIEW_SUN_VISIBILITY
      && (uint)shader_injection_data.rtxdi_sun_detail_view == RTXDI_SUN_DETAIL_STATUS
      && shader_injection_data.rtxdi_sun_detail_bound > 0.5f) {
    rtxdiSunDetail_g.GetDimensions(sun_width, sun_height);
    sun_bound = pixel.x < sun_width && pixel.y < sun_height;
    if (sun_bound) sun_status = rtxdiSunDetail_g.Load(int3(pixel, 0)).x;
  }

  const uint sun_detail_view = (uint)shader_injection_data.rtxdi_sun_detail_view;
  if (view == RTXDI_DEBUG_VIEW_SUN_VISIBILITY && sun_detail_view != RTXDI_SUN_DETAIL_STATUS) {
    if (shader_injection_data.rtxdi_sun_detail_bound <= 0.5f) return RtxdiDebugUnavailable(pixel);
    uint detail_width, detail_height;
    rtxdiSunDetail_g.GetDimensions(detail_width, detail_height);
    if (pixel.x >= detail_width || pixel.y >= detail_height) return RtxdiDebugUnavailable(pixel);
    return RtxdiDebugSunDetailColor(rtxdiSunDetail_g.Load(int3(pixel, 0)), sun_detail_view);
  }

  return RtxdiDebugValueColor(view, pixel, status_bound, status_word,
                              value_bound && shader_injection_data.rtxdi_debug_distance_bound <= 0.5f,
                              value.rgb, tuple_bound, tuple, false, float4(0, 0, 0, 0),
                              value_bound && shader_injection_data.rtxdi_debug_distance_bound > 0.5f,
                              value, sun_bound, sun_status, consumer_decision);
}

// Path Tracing Shading ramp bands: b > 0.5 quantizes the game sun ramp to b steps, otherwise it is unchanged (A24b).
float Band(float x, float b)
{
  return b > 0.5f ? floor(x * b + 0.5f) / b : x;
}


void main(
  float4 v0 : SV_Position0,
  float4 v1 : TEXCOORD0,
  out float4 o0 : SV_Target0,
  out uint4 o1 : SV_Target1,
  out uint2 o2 : SV_Target2)
{
  float4 r0,r1,r2,r3,r4,r5,r6,r7,r8,r9,r10,r11,r12,r13,r14,r15,r16,r17,r18,r19,r20,r21,r22,r23,r24,r25;
  uint4 bitmask, uiDest;
  float4 fDest;
  uint width, height, num_levels;
  uint rtxdi_debug_consumer = RTXDI_DEBUG_CONSUMER_FALLBACK;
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

  r4.z = depthTexture.SampleLevel(samPoint_s, v1.xy, 0).x;
  const float extCharCenterDepth = r4.z;
  r5.xyz = ssaoTexture.SampleLevel(samLinear_s, v1.xy, 0).xyz;
  // Sample AO: always read vanilla SSAO first, then conditionally
  // replace only the .x channel with GTVBAO (kai-vanillaplus pattern).
  float3 ssao_sample = r5.xyz;
  bool GTVBAO_bound = shader_injection_data.gtvbao_dedicated_bound > 0.5f;

  float3 ao_sample = ssao_sample;
  if (GTVBAO_bound) {
    uint width, height;
    gtvbaoTexture.GetDimensions(width, height);
    uint2 texel = uint2(saturate(v1.xy) * float2(width, height));
    uint4 GTVBAO_raw = gtvbaoTexture.Load(int3(texel, 0));
    float GTVBAO_ao = float(GTVBAO_raw.x) / 255.0;

    const int fix = (int)shader_injection_data.gtvbao_fix_experimental;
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
  r5.xyz = ao_sample;

  // ── Cached VBGI: sample & process once, reused at all sites (Kai-style optimization) ──
  float3 cachedVBGI = float3(0, 0, 0);
  float cachedVBGILuma = 0;
  if (shader_injection_data.gtvbao_vbgi_bound > 0.5f) {
    cachedVBGI = vbgiTexture.SampleLevel(samPoint_s, v1.xy, 0).rgb * r0.xyz * shader_injection_data.vbgi_intensity;
    cachedVBGILuma = dot(cachedVBGI, float3(0.333, 0.333, 0.333));
  }

// Path-traced diffuse GI (world/pt): t47 rgb = irradiance, a = valid. Where valid it replaces the AO (r5.x) and,
// through cachedVBGI = 0, the VBGI bounce at later sites.
bool ptGiValid = false;
float ptAo = 1.0;
float3 ptGiIrradiance = float3(0, 0, 0);
float3 cachedPtGi = float3(0, 0, 0);
if (shader_injection_data.pt_gi_bound > 0.5f) {
  const float4 ptSample = ptGiTexture.SampleLevel(samPoint_s, v1.xy, 0);
  if (ptSample.a > 0.5f) {
    ptGiValid = true;
    ptAo = saturate(ptSample.a - 1.0);
    ptGiIrradiance = ptSample.rgb * shader_injection_data.pt_intensity;
    cachedPtGi = ptGiIrradiance * r0.xyz;
    // A33: mrt0.w bit 15 = the mod's foliage marker (games/sora2nd/foliage/*: o1.w |= 0x8000).
    r5.x = lerp(1.0, ptAo, saturate(((uint)r1.z & 0x8000u) != 0u
        ? shader_injection_data.pt_foliage_ao_strength : shader_injection_data.pt_ao_strength));
    cachedVBGI = float3(0, 0, 0);
    cachedVBGILuma = 0;
  }
}

  // Reduce AO where indirect light exists
  if (shader_injection_data.vbgi_reduce_ao > 0.5f && shader_injection_data.gtvbao_vbgi_bound > 0.5f) {
    r5.x = lerp(r5.x, 1.0, saturate(cachedVBGILuma * shader_injection_data.vbgi_reduce_ao_strength));
  }

  // —— GTVBAO Debug View ——
  // Scaled for HDR: raw 0-1 AO values would be blinding without scaling.
  // CORTAO Ambient Only (M6c), declared here for the M6d AO Target view: non-character pixels (mrtTexture0.w bit 3 set,
  // the csIsCharacter test), CORTAO filling t22, no path-traced GI.
  const bool cortaoAmbientOnly = shader_injection_data.cortao_ambient_only > 0.5f && shader_injection_data.gtvbao_dedicated_bound > 0.5f
                                 && (cortaoMrtFlags & 8u) != 0u && !ptGiValid;
  // CORTAO M9: character AO with the Ambient AO Strength, 1 - saturate((1 - ao) * s), before Char Mask. CORTAO in t22 only,
  // character pixels only, not path-traced GI pixels; skipped at 1.0 so the default is bit-identical. Also read by debug mode 41.
  const bool cortaoCharScale = shader_injection_data.cortao_ambient_only > 0.5f && shader_injection_data.gtvbao_dedicated_bound > 0.5f
                               && (cortaoMrtFlags & 8u) == 0u && !ptGiValid && shader_injection_data.cortao_ambient_strength != 1.0f;
  const float cortaoCharAo = cortaoCharScale ? 1.0 - saturate((1.0 - r5.x) * shader_injection_data.cortao_ambient_strength) : r5.x;
  if (shader_injection_data.gtvbao_debug_view > 0.5f) {
    int mode = (int)shader_injection_data.gtvbao_debug_view;
    float hdr_scale = 0.3;
    if (mode == 1) {
      // AO Only: gray for visibility
      o0.rgb = float3(ao_sample.x * hdr_scale, ao_sample.x * hdr_scale, ao_sample.x * hdr_scale);
      o0.a = 1.0; o1.xyzw = r2.xyzw; o2.xy = r3.xy;
      if (shader_injection_data.rtxdi_debug_view > 0.5f) o0.rgb = RtxdiDebugPixel((uint2)v0.xy, rtxdi_debug_consumer);
      return;
    }
    if (mode == 2) {
      // GTVBAO Raw: uint4.x decoded directly
      uint width, height;
      gtvbaoTexture.GetDimensions(width, height);
      uint2 texel = uint2(saturate(v1.xy) * float2(width, height));
      uint4 raw = gtvbaoTexture.Load(int3(texel, 0));
      float raw_ao = float(raw.x) / 255.0;
      o0.rgb = float3(raw_ao, raw_ao, raw_ao) * hdr_scale;
      o0.a = 1.0; o1.xyzw = r2.xyzw; o2.xy = r3.xy;
      if (shader_injection_data.rtxdi_debug_view > 0.5f) o0.rgb = RtxdiDebugPixel((uint2)v0.xy, rtxdi_debug_consumer);
      return;
    }
    if (mode == 40) {
      // CORTAO AO Target (M6d): the applied AO value r5.x coloured by where it is applied. Green = ambient term only
      // (Ambient Only), grey = whole lit colour (game path), blue = character path, red = path-traced GI pixels (PT AO).
      float3 aoTarget = r5.xxx;
      if (cortaoAmbientOnly) aoTarget = float3(0.0, r5.x, 0.0);
      else if ((cortaoMrtFlags & 8u) == 0u) aoTarget = float3(0.0, 0.0, 1.0);
      else if (ptGiValid) aoTarget = float3(r5.x, 0.0, 0.0);
      o0.rgb = aoTarget * hdr_scale;
      o0.a = 1.0; o1.xyzw = r2.xyzw; o2.xy = r3.xy;
      if (shader_injection_data.rtxdi_debug_view > 0.5f) o0.rgb = RtxdiDebugPixel((uint2)v0.xy, rtxdi_debug_consumer);
      return;
    }
    if ((mode == 41 || mode == 42 || mode == 43 || mode == 44) && (cortaoMrtFlags & 8u) == 0u) {
      // CORTAO Ambient AO (M6f/M9): characters never reach the environment ambient add. Mode 41 shows the character AO value
      // with the Ambient AO Strength (before Char Mask); modes 42 and 43 stay black (no such term on characters).
      o0.rgb = (mode == 41 || mode == 44) ? saturate(cortaoCharAo).xxx * 0.3 : float3(0.0, 0.0, 0.0);
      o0.a = 1.0; o1.xyzw = r2.xyzw; o2.xy = r3.xy;
      if (shader_injection_data.rtxdi_debug_view > 0.5f) o0.rgb = RtxdiDebugPixel((uint2)v0.xy, rtxdi_debug_consumer);
      return;
    }
    if (mode >= 22 && mode <= 38) {
      // GTVBAO compute debug views: the compute pass wrote them into the debug UAV, pushed to t23.
      // Magenta when that push did not happen this frame.
      if (shader_injection_data.gtvbao_mrt_normal_debug < 0.5f) {
        o0.rgb = float3(1.0, 0.0, 1.0);
      } else {
        o0.rgb = vbgiTexture.SampleLevel(samLinear_s, v1.xy, 0).rgb * hdr_scale;
      }
      o0.a = 1.0; o1.xyzw = r2.xyzw; o2.xy = r3.xy;
      if (shader_injection_data.rtxdi_debug_view > 0.5f) o0.rgb = RtxdiDebugPixel((uint2)v0.xy, rtxdi_debug_consumer);
      return;
    }
  }
  // A20.1 D3: the PT views do not report a consumer decision, so they leave early like the GTVBAO views.
  if (shader_injection_data.rtxdi_debug_view >= PT_DEBUG_VIEW_SHARC - 0.5f) {
    o0.rgb = RtxdiDebugPixel((uint2)v0.xy, rtxdi_debug_consumer);
    o0.a = 1.0; o1.xyzw = r2.xyzw; o2.xy = r3.xy;
    return;
  }
  r4.xy = v1.zw * float2(2,-2) + float2(-1,1);
  r4.w = 1;
  r6.x = dot(r4.xyzw, viewProjInv_g._m00_m10_m20_m30);
  r6.y = dot(r4.xyzw, viewProjInv_g._m01_m11_m21_m31);
  r6.z = dot(r4.xyzw, viewProjInv_g._m02_m12_m22_m32);
  r6.w = dot(r4.xyzw, viewProjInv_g._m03_m13_m23_m33);
  r4.xyzw = r6.xyzw / r6.wwww;
  r1.w = dot(view_g._m02_m12_m22_m32, r4.xyzw);
  r6.xy = invVPSize_g.xy * v0.xy;
  r3.z = -r1.w / volumeCameraFarClip_g;
  r7.xy = resolutionScaling_g.xy * r6.xy;
  r3.z = r3.z * volumeCameraFarOverMaxFar_g + -volumeNearOverFarClip_g;
  r3.w = -volumeNearOverFarClip_g + 1;
  r7.z = r3.z / r3.w;
  // Sample the volume: vanilla trilinear or improved tricubic haze AA
  {
    float3 uvw = r7.xyz;
    uint volW, volH, volD;
    volumeFogTexture_g.GetDimensions(volW, volH, volD);
    float3 volSize = float3((float)volW, (float)volH, (float)volD);

    float4 volSample;
    if (shader_injection_data.volfog_haze_aa_mode > 0.5) {
      volSample = renodx::rendering::SampleTricubicBSpline(volumeFogTexture_g, SmplLinearClamp_s, uvw, volSize);
    } else {
      volSample = volumeFogTexture_g.SampleLevel(SmplLinearClamp_s, uvw, 0);
    }
    r7.xyzw = volSample.xyzw;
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
  r3.z = (int)r1.z & 8;
  csIsCharacter = (r3.z == 0) ? 1.0 : 0.0;
  if (r3.z == 0) {
    if (ptGiValid) r5.x = ptAo;
    if (cortaoCharScale) r5.x = cortaoCharAo;  // CORTAO M9: the game character AO tint and the Char Mask multiply both read r5.x
    const float charCsm = shadowTexture.SampleLevel(samLinear_s, min(shadowUVClamp_g.xy, v1.xy), 0).x;
    // Extended Shadows M4.1: the forward character pass lit colorTexture (r0) with every point light at full strength;
    // scale it by the shadowed share of its lamp term (FalcomExtCharPointShadow), before r0 feeds the AO tint below.
    // Character shading pixels only (flag bit 0), and not where path-traced direct light replaces the game's lamps.
    if (((uint)r1.z & 1u) != 0u && !(shader_injection_data.pt_direct_bound > 0.5f && ptGiValid)
        && shader_injection_data.ext_point_shadow_bound > 0.5f
        && shader_injection_data.ext_char_point_shadow > 0.5f) {
      const float2 extCharDepthStep = invVPSize_g * resolutionScaling_g;
      const float4 extCharNeighborDepths = float4(
          depthTexture.SampleLevel(samPoint_s, v1.xy + float2(-extCharDepthStep.x, 0.0), 0).x,
          depthTexture.SampleLevel(samPoint_s, v1.xy + float2( extCharDepthStep.x, 0.0), 0).x,
          depthTexture.SampleLevel(samPoint_s, v1.xy + float2(0.0, -extCharDepthStep.y), 0).x,
          depthTexture.SampleLevel(samPoint_s, v1.xy + float2(0.0,  extCharDepthStep.y), 0).x);
      r0.xyz *= FalcomExtCharPointShadow(dynamicLights_g, lightIndices_g, v0.xy, lightTileSizeInv_g, r1.w, r4.xyz, (uint2)r1.xy,
                                         lerp(chrShadowColor_g, lightColor_g, charCsm * 0.75 + 0.25),
                                         max(lightProbe_g[0].xyz, 0.0), extCharCenterDepth, extCharNeighborDepths,
                                         v1.zw, invVPSize_g, extCubeRecordSlot_g, extCubeLights_g, extCubeDepth_g,
                                         samPoint_s, extCubeCmpSampler_g, extPointShadowDebug);
    }
    r8.yz = (uint2)r3.xx >> int2(5,10);
    r8.x = r3.x;
    r8.xyz = (int3)r8.xyz & int3(31,31,31);
    r8.xyz = (uint3)r8.xyz;
    r9.x = 0.0322580636;
    r9.yz = r0.yz;
    r8.xyz = r9.xyz * r8.xyz;
    r3.zw = (int2)r1.zz & int2(1,64);
    // Bit 0 set: character shading; applies the PT AO only (A32).
    const bool csCharacterShading = r3.z != 0;
    if (r3.z != 0) {
      r9.x = r0.x;
      r9.yz = float2(0.0322580636,0.0322580636);
      r10.xyz = r9.xyz * r8.xyz;
      if (shader_injection_data.pt_direct_bound > 0.5f && ptGiValid) {
        r10.xyz *= shader_injection_data.pt_char_fill;
      }
      // This was ao.y * ao.z: the character AO gated by the ssao pass's .z channel.
      // That product is the ENGINE's own screen-space character shadow, not the
      // retired SSS raymarch -- the EnvSSS raymarch is gone from every game, but this
      // line is the only consumer of the vanilla char-shadow channel and is what
      // makes "Character Shadowing -> Mode" do anything.
      //
      // ao.z is 1.0 for environment pixels (the ssao pass writes r4.z = 1 there), so
      // the gate is self-masking. This branch is already inside `r3.z == 0`, which
      // is the character path, so no extra mask test is needed.
      r3.z = r5.y;
      if (shader_injection_data.char_shadow_mode >= 0.5f) {
        r3.z = r3.z * saturate(r5.z);
      }
      float charSunVis = 1.0f;
      if (shader_injection_data.pt_sun_vis_bound > 0.5f) {
        const float4 v = ptSunVisibility_g.Load(int3(v0.xy, 0));
        charSunVis = (v.a >= 0.0f) ? v.a : charCsm;
      }
      r3.z *= charSunVis;
      // Character sun toon share: the game sun is lerp(shadow, lit, V); the physical share comes from t48 (A24b).
      if (shader_injection_data.pt_direct_bound > 0.5f && ptGiValid) {
        r3.z = Band(r3.z, shader_injection_data.pt_sun_bands) * shader_injection_data.pt_char_sun_toon
            * shader_injection_data.pt_sun_intensity;
      }
      r5.yzw = -r9.xyz * r8.xyz + r0.xyz;
      const float castS = saturate(shader_injection_data.pt_char_cast_shadow);
      const float3 castFill = castS > 0.0f ? min(r10.xyz, r0.xyz * (1.0f - castS)) : r10.xyz;
      r9.xyz = r3.zzz * r5.yzw + lerp(castFill, r10.xyz, charSunVis);
      // A32: PT AO on character shading, tinted like the game's own AO; PT GI is added later and is not darkened again.
      if (ptGiValid) r9.xyz = lerp(r9.xyz, r9.xyz * mapAOColor_g.xyz, (1.0 - r5.x) * mapAOIntensity_g);
      r3.z = (int)r1.z & 4;
      float outlineScale = saturate(shader_injection_data.character_outline_thickness);
      if (r3.z == 0 && outlineScale > 0.0f) {
        r5.yz = outlinePrepareTexture.SampleLevel(samLinear_s, v1.xy, 0).xy;
        r10.x = r5.y;
        r10.yw = float2(1,1);
        r3.z = dot(projInv_g._m22_m32, r10.xy);
        r5.y = dot(projInv_g._m23_m33, r10.xy);
        r3.z = r3.z / r5.y;
        r11.xyzw = -fadeBeginDistance_g.xyzw + -r3.zzzz;
        r11.xyzw = saturate(fadeRangeInv_g.xyzw * r11.xyzw);
r12.xy = float2(maxThickness_g, depthThresholdNear_g);
    r12.z = densityByDepthDiffNear_g;
        r13.x = 1 + -r12.x;
        r13.y = depthThresholdFar_g + -r12.y;
        r13.z = densityByDepthDiffFar_g + -r12.z;
        r8.yzw = r11.yzw * r13.xyz + r12.xyz;
        r6.w = 0.5 * r8.y;
        r6.w = max(1, r6.w);
        // Scale both sampling radii after the original minimum-radius clamp.
        r8.y *= outlineScale;
        r6.w *= outlineScale;
        r5.yw = offsetsAndWeights[0].xy * r8.yy + v1.xy;
        r5.yw = min(uvClamp_g.xy, r5.yw);
        r10.xy = offsetsAndWeights[0].xy * r6.ww + v1.xy;
        r10.xy = min(uvClamp_g.xy, r10.xy);
        r10.z = outlinePrepareTexture.SampleLevel(samLinear_s, r5.yw, 0).x;
        r5.y = outlinePrepareTexture.SampleLevel(samLinear_s, r10.xy, 0).y;
        r5.w = dot(projInv_g._m22_m32, r10.zw);
        r10.x = dot(projInv_g._m23_m33, r10.zw);
        r5.w = r5.w / r10.x;
        r10.x = cmp(r5.y < 0);
        r5.w = -r5.w + r3.z;
        r10.y = cmp(r5.w >= 0);
        r10.z = cmp(r5.w >= r8.z);
        r12.x = r10.z ? 1.000000 : 0;
        r5.y = r5.z + -r5.y;
        r10.z = cmp(abs(r5.y) >= 0.0299999993);
        r10.yz = r10.yz ? float2(1,1) : 0;
        r12.y = r10.y * r10.z + r12.x;
        r10.z = abs(r5.w);
        r10.w = r10.y * abs(r5.y) + r10.z;
        r5.yw = offsetsAndWeights[1].xy * r8.yy + v1.xy;
        r5.yw = min(uvClamp_g.xy, r5.yw);
        r11.yz = offsetsAndWeights[1].xy * r6.ww + v1.xy;
        r11.yz = min(uvClamp_g.xy, r11.yz);
        r13.x = outlinePrepareTexture.SampleLevel(samLinear_s, r5.yw, 0).x;
        r5.y = outlinePrepareTexture.SampleLevel(samLinear_s, r11.yz, 0).y;
        r13.yw = float2(1,1);
        r5.w = dot(projInv_g._m22_m32, r13.xy);
        r10.y = dot(projInv_g._m23_m33, r13.xy);
        r5.w = r5.w / r10.y;
        r10.y = cmp(r5.y < 0);
        r10.x = (int)r10.x | (int)r10.y;
        r5.w = -r5.w + r3.z;
        r10.y = cmp(r5.w >= 0);
        r10.y = r10.y ? 1.000000 : 0;
        r11.y = cmp(r5.w >= r8.z);
        r13.x = r11.y ? 1.000000 : 0;
        r5.y = r5.z + -r5.y;
        r11.y = cmp(abs(r5.y) >= 0.0299999993);
        r11.y = r11.y ? 1.000000 : 0;
        r13.y = r10.y * r11.y + r13.x;
        r11.yz = offsetsAndWeights[1].zz * r13.xy;
        r11.yz = r12.xy * offsetsAndWeights[0].zz + r11.yz;
        r12.z = abs(r5.w);
        r12.w = r10.y * abs(r5.y) + r12.z;
        r5.yw = max(r12.zw, r10.zw);
        r10.yz = offsetsAndWeights[2].xy * r8.yy + v1.xy;
        r10.yz = min(uvClamp_g.xy, r10.yz);
        r12.xy = offsetsAndWeights[2].xy * r6.ww + v1.xy;
        r12.xy = min(uvClamp_g.xy, r12.xy);
        r13.z = outlinePrepareTexture.SampleLevel(samLinear_s, r10.yz, 0).x;
        r10.y = outlinePrepareTexture.SampleLevel(samLinear_s, r12.xy, 0).y;
        r10.z = dot(projInv_g._m22_m32, r13.zw);
        r10.w = dot(projInv_g._m23_m33, r13.zw);
        r10.z = r10.z / r10.w;
        r10.w = cmp(r10.y < 0);
        r10.x = (int)r10.x | (int)r10.w;
        r10.z = -r10.z + r3.z;
        r10.w = cmp(r10.z >= 0);
        r10.w = r10.w ? 1.000000 : 0;
        r11.w = cmp(r10.z >= r8.z);
        r12.x = r11.w ? 1.000000 : 0;
        r10.y = -r10.y + r5.z;
        r11.w = cmp(abs(r10.y) >= 0.0299999993);
        r11.w = r11.w ? 1.000000 : 0;
        r12.y = r10.w * r11.w + r12.x;
        r11.yz = r12.xy * offsetsAndWeights[2].zz + r11.yz;
        r12.z = abs(r10.z);
        r12.w = r10.w * abs(r10.y) + r12.z;
        r5.yw = max(r12.zw, r5.yw);
        r10.yz = offsetsAndWeights[3].xy * r8.yy + v1.xy;
        r10.yz = min(uvClamp_g.xy, r10.yz);
        r12.xy = offsetsAndWeights[3].xy * r6.ww + v1.xy;
        r12.xy = min(uvClamp_g.xy, r12.xy);
        r13.x = outlinePrepareTexture.SampleLevel(samLinear_s, r10.yz, 0).x;
        r10.y = outlinePrepareTexture.SampleLevel(samLinear_s, r12.xy, 0).y;
        r13.yw = float2(1,1);
        r10.z = dot(projInv_g._m22_m32, r13.xy);
        r10.w = dot(projInv_g._m23_m33, r13.xy);
        r10.z = r10.z / r10.w;
        r10.w = cmp(r10.y < 0);
        r10.x = (int)r10.x | (int)r10.w;
        r10.z = -r10.z + r3.z;
        r10.w = cmp(r10.z >= 0);
        r10.w = r10.w ? 1.000000 : 0;
        r11.w = cmp(r10.z >= r8.z);
        r12.x = r11.w ? 1.000000 : 0;
        r10.y = -r10.y + r5.z;
        r11.w = cmp(abs(r10.y) >= 0.0299999993);
        r11.w = r11.w ? 1.000000 : 0;
        r12.y = r10.w * r11.w + r12.x;
        r11.yz = r12.xy * offsetsAndWeights[3].zz + r11.yz;
        r12.z = abs(r10.z);
        r12.w = r10.w * abs(r10.y) + r12.z;
        r5.yw = max(r12.zw, r5.yw);
        r10.yz = offsetsAndWeights[4].xy * r8.yy + v1.xy;
        r10.yz = min(uvClamp_g.xy, r10.yz);
        r12.xy = offsetsAndWeights[4].xy * r6.ww + v1.xy;
        r12.xy = min(uvClamp_g.xy, r12.xy);
        r13.z = outlinePrepareTexture.SampleLevel(samLinear_s, r10.yz, 0).x;
        r10.y = outlinePrepareTexture.SampleLevel(samLinear_s, r12.xy, 0).y;
        r10.z = dot(projInv_g._m22_m32, r13.zw);
        r10.w = dot(projInv_g._m23_m33, r13.zw);
        r10.z = r10.z / r10.w;
        r10.w = cmp(r10.y < 0);
        r10.x = (int)r10.x | (int)r10.w;
        r10.z = -r10.z + r3.z;
        r10.w = cmp(r10.z >= 0);
        r10.w = r10.w ? 1.000000 : 0;
        r11.w = cmp(r10.z >= r8.z);
        r12.x = r11.w ? 1.000000 : 0;
        r10.y = -r10.y + r5.z;
        r11.w = cmp(abs(r10.y) >= 0.0299999993);
        r11.w = r11.w ? 1.000000 : 0;
        r12.y = r10.w * r11.w + r12.x;
        r11.yz = r12.xy * offsetsAndWeights[4].zz + r11.yz;
        r12.z = abs(r10.z);
        r12.w = r10.w * abs(r10.y) + r12.z;
        r5.yw = max(r12.zw, r5.yw);
        r10.yz = offsetsAndWeights[5].xy * r8.yy + v1.xy;
        r10.yz = min(uvClamp_g.xy, r10.yz);
        r12.xy = offsetsAndWeights[5].xy * r6.ww + v1.xy;
        r12.xy = min(uvClamp_g.xy, r12.xy);
        r13.x = outlinePrepareTexture.SampleLevel(samLinear_s, r10.yz, 0).x;
        r10.y = outlinePrepareTexture.SampleLevel(samLinear_s, r12.xy, 0).y;
        r13.yw = float2(1,1);
        r10.z = dot(projInv_g._m22_m32, r13.xy);
        r10.w = dot(projInv_g._m23_m33, r13.xy);
        r10.z = r10.z / r10.w;
        r10.w = cmp(r10.y < 0);
        r10.x = (int)r10.x | (int)r10.w;
        r10.z = -r10.z + r3.z;
        r10.w = cmp(r10.z >= 0);
        r10.w = r10.w ? 1.000000 : 0;
        r11.w = cmp(r10.z >= r8.z);
        r12.x = r11.w ? 1.000000 : 0;
        r10.y = -r10.y + r5.z;
        r11.w = cmp(abs(r10.y) >= 0.0299999993);
        r11.w = r11.w ? 1.000000 : 0;
        r12.y = r10.w * r11.w + r12.x;
        r11.yz = r12.xy * offsetsAndWeights[5].zz + r11.yz;
        r12.z = abs(r10.z);
        r12.w = r10.w * abs(r10.y) + r12.z;
        r5.yw = max(r12.zw, r5.yw);
        r10.yz = offsetsAndWeights[6].xy * r8.yy + v1.xy;
        r10.yz = min(uvClamp_g.xy, r10.yz);
        r12.xy = offsetsAndWeights[6].xy * r6.ww + v1.xy;
        r12.xy = min(uvClamp_g.xy, r12.xy);
        r13.z = outlinePrepareTexture.SampleLevel(samLinear_s, r10.yz, 0).x;
        r10.y = outlinePrepareTexture.SampleLevel(samLinear_s, r12.xy, 0).y;
        r10.z = dot(projInv_g._m22_m32, r13.zw);
        r10.w = dot(projInv_g._m23_m33, r13.zw);
        r10.z = r10.z / r10.w;
        r10.w = cmp(r10.y < 0);
        r10.x = (int)r10.x | (int)r10.w;
        r10.z = -r10.z + r3.z;
        r10.w = cmp(r10.z >= 0);
        r10.w = r10.w ? 1.000000 : 0;
        r11.w = cmp(r10.z >= r8.z);
        r12.x = r11.w ? 1.000000 : 0;
        r10.y = -r10.y + r5.z;
        r11.w = cmp(abs(r10.y) >= 0.0299999993);
        r11.w = r11.w ? 1.000000 : 0;
        r12.y = r10.w * r11.w + r12.x;
        r11.yz = r12.xy * offsetsAndWeights[6].zz + r11.yz;
        r12.z = abs(r10.z);
        r12.w = r10.w * abs(r10.y) + r12.z;
        r5.yw = max(r12.zw, r5.yw);
        r10.yz = offsetsAndWeights[7].xy * r8.yy + v1.xy;
        r10.yz = min(uvClamp_g.xy, r10.yz);
        r12.xy = offsetsAndWeights[7].xy * r6.ww + v1.xy;
        r12.xy = min(uvClamp_g.xy, r12.xy);
        r10.y = outlinePrepareTexture.SampleLevel(samLinear_s, r10.yz, 0).x;
        r6.w = outlinePrepareTexture.SampleLevel(samLinear_s, r12.xy, 0).y;
        r10.z = 1;
        r8.y = dot(projInv_g._m22_m32, r10.yz);
        r10.y = dot(projInv_g._m23_m33, r10.yz);
        r8.y = r8.y / r10.y;
        r10.y = cmp(r6.w < 0);
        r10.x = (int)r10.x | (int)r10.y;
        r3.z = -r8.y + r3.z;
        r8.y = cmp(r3.z >= 0);
        r8.y = r8.y ? 1.000000 : 0;
        r8.z = cmp(r3.z >= r8.z);
        r12.x = r8.z ? 1.000000 : 0;
        r5.z = -r6.w + r5.z;
        r6.w = cmp(abs(r5.z) >= 0.0299999993);
        r6.w = r6.w ? 1.000000 : 0;
        r12.y = r8.y * r6.w + r12.x;
        r12.xy = r12.xy * offsetsAndWeights[7].zz + r11.yz;
        r10.z = abs(r3.z);
        r10.w = r8.y * abs(r5.z) + r10.z;
        r12.zw = max(r10.zw, r5.yw);
        r5.yz = r10.xx ? r12.xz : r12.yw;
        r10.yw = (uint2)r2.zw >> int2(4,4);
        r10.xz = r2.zw;
        r10.xyzw = (int4)r10.xyzw & int4(15,15,15,15);
        r10.xyzw = (uint4)r10.xyzw;
        r9.w = 0.0666666701;
        r12.xyzw = r10.xyzw * r9.xyzw;
        r3.z = cmp(0 < r10.w);
        r5.z = min(r5.z, r8.w);
        r5.z = r5.z / r8.w;
        r5.z = log2(r5.z);
        r5.z = 1.25 * r5.z;
        r5.z = exp2(r5.z);
        r5.y = r5.y * r5.y;
        r5.y = r5.y * r12.w;
        r5.y = density_g * r5.y;
        r5.y = r5.y * shader_injection_data.char_outline_intensity;
        r5.y = min(1, r5.y);
        r5.y = r5.y * r5.z;
        r5.z = 1 + -r11.x;
        r5.y = r5.y * r5.z;
        r8.yzw = r12.xyz * float3(0.0666666701,0.0666666701,0.0666666701) + -r9.xyz;
        r5.yzw = r5.yyy * r8.yzw + r9.xyz;
        r9.xyz = r3.zzz ? r5.yzw : r9.xyz;
      }
    } else {
      r3.z = 1 + -r5.x;
      r3.z = r8.x * r3.z;
      r5.yzw = r0.xyz * mapAOColor_g.xyz + -r0.xyz;
      r9.xyz = r3.zzz * r5.yzw + r0.xyz;
    }
    // M2.7c: remove the estimated probe ambient from the game colour before the fog blend, so only the bounce is added
    // below; path-traced pixels already take their ambient from the traced world.
    if (shader_injection_data.wrv_gi_bound > 0.5f && all(resolutionScaling_g == float2(1.0, 1.0))
        && shader_injection_data.wrv_char_ambient_replace > 0.0f && (cortaoMrtFlags & 1u) != 0u && !ptGiValid) {
      const float4 wrvCharGi = wrvGiTex.SampleLevel(samPoint_s, v1.xy, 0);
      r9.xyz *= WrvCharacterAmbientKeep(lightProbe_g[0].xyz,
                                        lerp(chrShadowColor_g, lightColor_g, charCsm * 0.75 + 0.25), wrvCharGi.a);
    }
    // WRV M2.7d character AO: this path returns before the environment AO hook at the sun composite, so the t53
    // macro/detail term is applied to the game colour here, before the fog blend and the bounce, independently of GI.
    // Both outputs of the r3.w select below (r9.xyz and r5.yzw) start from r9.xyz, so one write covers them.
    if (shader_injection_data.wrv_char_ao > 0.5f && shader_injection_data.wrv_ao_bound > 0.5f
        && shader_injection_data.wrv_debug_bound < 0.5f && !ptGiValid && wrvDebugAvailable) {
      r9.xyz *= saturate(wrvDebugTex.SampleLevel(samPoint_s, v1.xy, 0).r);
    }
    r5.yzw = r9.xyz * r7.www + r7.xyz;
    r5.yzw = r5.yzw + -r9.xyz;
    r5.yzw = combineAlpha_g * r5.yzw + r9.xyz;
    float3 charColor = r3.www ? r9.xyz : r5.yzw;
    if (shader_injection_data.pt_direct_bound > 0.5f && ptGiValid) {
      // PT direct: the game lamp response and the physical specular are carried by the reflection channel (A23b).
      charColor += ptReflTexture.SampleLevel(samPoint_s, v1.xy, 0).rgb;
    }
    if (shader_injection_data.char_gtvbao_mode > 0.5f
        && shader_injection_data.gtvbao_dedicated_bound > 0.5f) {
      // GTVBAO on characters — apply bitmask AO to character pixels
      float gtvbaoCharMask = saturate(shader_injection_data.char_gtvbao_mask_strength);
      float gtvbaoAO = lerp(r5.x, 1.0, gtvbaoCharMask);
      charColor *= gtvbaoAO;
    }
    // Probe ambient debug — show lightProbe_g[0] DC term (indoor/outdoor signal)
    if (shader_injection_data.vbgi_cascade_debug > 0.5f) {
      float3 probeAmbient = lightProbe_g[0].xyz;
      o0.xyz = probeAmbient * 0.5;
      o0.w = r0.w;
      o1.xyzw = r2.xyzw;
      o2.xy = r3.xy;
      if (shader_injection_data.rtxdi_debug_view > 0.5f) o0.rgb = RtxdiDebugPixel((uint2)v0.xy, rtxdi_debug_consumer);
      return;
    }
    // Early return BEFORE the sun composite at 1177, and charColor is built from
    // the character/SSGI/GI terms with no isolable sun contribution. Contact is
    // therefore not applied here: attaching it to the final colour instead is the
    // bug that put contact shadows in interiors.
    // WRV M2 character GI: forward characters receive the same bounce through their albedo, attenuated by the
    // volumetric transmittance this path already applies.
    if (shader_injection_data.wrv_gi_bound > 0.5f && all(resolutionScaling_g == float2(1.0, 1.0))) {
      charColor += wrvGiTex.SampleLevel(samPoint_s, v1.xy, 0).rgb * r0.xyz
                 * max(shader_injection_data.wrv_char_gi_strength, 0.0) * saturate(r7.w)
                 * shader_injection_data.wrv_gi_intensity;
    }
    o0.xyz = FalcomApplyShadowTerms(charColor, v1.xy, csIsCharacter > 0.5, samPoint_s, contactShadowTex);
    if (ptGiValid) {
      o0.xyz += cachedPtGi * (csCharacterShading ? saturate(shader_injection_data.pt_char_intensity) : 1.0);
    }
    // VBGI (M7.5): added after the shadow terms; Character Mask Strength scales it on this path.
    if (shader_injection_data.gtvbao_vbgi_bound > 0.5f) {
      o0.xyz += cachedVBGI * (1.0 - saturate(shader_injection_data.char_gtvbgi_mask_strength));
    }
    o0.w = r0.w;
    o1.xyzw = r2.xyzw;
    o2.xy = r3.xy;
    if (shader_injection_data.ext_point_shadow_debug > 0.5f) o0.rgb = FalcomExtPointShadowDebugColor(extPointShadowDebug);
    if (shader_injection_data.rtxdi_debug_view > 0.5f) o0.rgb = RtxdiDebugPixel((uint2)v0.xy, rtxdi_debug_consumer);
    return;
  }
  r3.zw = r4.xz * cloudShadowScale_g + cloudShadowOffset_g.xy;
  r3.zw = texCloudShadow.SampleLevel(SmplLinearWrap_s, r3.zw, 0).xw;
  r0.w = -1 + r3.z;
  r0.w = r3.w * r0.w + 1;
  r3.zw = min(shadowUVClamp_g.xy, v1.xy);
  r3.z = shadowTexture.SampleLevel(samLinear_s, r3.zw, 0).x;
  float4 ptSunVisibility = float4(1, 1, 1, -1);
  if (shader_injection_data.pt_sun_vis_bound > 0.5f) {
    ptSunVisibility = ptSunVisibility_g.Load(int3(v0.xy, 0));
  }
  if (shader_injection_data.pt_sun_vis_bound > 0.5f && ptSunVisibility.a >= 0.0f) {
    r3.z = ptSunVisibility.a;
  }
  r3.w = min(r3.z, r0.w);
  r1.xy = (uint2)r1.xy;
  r8.zw = r1.xy * float2(3.05180438e-05,3.05180438e-05) + float2(-1,-1);
  r1.x = 3.14159274 * r8.z;
  sincos(r1.x, r1.x, r9.x);
  r1.y = r8.w * r8.w;
  r5.y = -r8.w * r8.w + 1;
  r5.y = sqrt(r5.y);
  r8.x = r9.x * r5.y;
  r8.y = r5.y * r1.x;
  r2.xyzw = (uint4)r2.xyzw;
  r9.xyzw = float4(0.00392156886,0.00392156886,0.00392156886,0.00392156886) * r2.wxyz;
  r2.yz = (uint2)r3.yy >> int2(5,10);
  r2.x = r3.y;
  r2.xyz = (int3)r2.xyz & int3(31,31,31);
  r2.xyz = (uint3)r2.xyz;
  r5.yzw = float3(0.0322580636,0.0322580636,0.0322580636) * r2.xyz;
  r1.x = min(0x00004e1f, (uint)r3.x);
  r10.x = deferredParams_g[r1.x].shadowColor.x;
  r10.y = deferredParams_g[r1.x].shadowColor.y;
  r10.z = deferredParams_g[r1.x].shadowColor.z;
  r10.w = deferredParams_g[r1.x].emissive;
  r11.x = deferredParams_g[r1.x].specularColor.x;
  r11.y = deferredParams_g[r1.x].specularColor.y;
  r11.z = deferredParams_g[r1.x].specularColor.z;
  r11.w = deferredParams_g[r1.x].rimLightPower;
  r12.x = deferredParams_g[r1.x].rimLightColor.x;
  r12.y = deferredParams_g[r1.x].rimLightColor.y;
  r12.z = deferredParams_g[r1.x].rimLightColor.z;
  r12.w = deferredParams_g[r1.x].rimIntensity;
  r13.x = deferredParams_g[r1.x].fresnels.x;
  r13.y = deferredParams_g[r1.x].fresnels.y;
  r13.z = deferredParams_g[r1.x].fresnels.z;
  r14.x = deferredParams_g[r1.x].specularGlossinesses.x;
  r14.y = deferredParams_g[r1.x].specularGlossinesses.y;
  r14.z = deferredParams_g[r1.x].specularGlossinesses.z;
  r14.w = deferredParams_g[r1.x].dynamicLightIntensity;
  r15.x = deferredParams_g[r1.x].materialFogIntensity;
  r15.y = deferredParams_g[r1.x].metalness;
  r15.z = deferredParams_g[r1.x].roughness;
  r15.w = deferredParams_g[r1.x].cryRefractionIndex;
  r16.x = deferredParams_g[r1.x].cryFresnel;
  r16.y = deferredParams_g[r1.x].cryBrightness;
  r16.z = deferredParams_g[r1.x].cryBrightnessPower;
  r16.w = deferredParams_g[r1.x].glowIntensity;
  r17.x = deferredParams_g[r1.x].glowLumThreshold;
  r17.y = deferredParams_g[r1.x].glowShadowFadeRatio;
  r17.z = deferredParams_g[r1.x].ssaoIntensity;
  r18.x = deferredParams_g[r1.x].ssrDistance;
  r18.y = deferredParams_g[r1.x].volumeFogIntensity;
  r18.z = deferredParams_g[r1.x].flag;
  r13.w = r14.x;
  r19.xz = r13.yz;
  r19.yw = r14.yz;
  r2.xy = r19.xy + -r13.xw;
  r2.xy = r5.yy * r2.xy + r13.xw;
  r3.xy = r19.zw + -r2.xy;
  r2.xy = r5.zz * r3.xy + r2.xy;
  r3.xy = lightTileSizeInv_g.xy * v0.xy;
  r3.xy = (uint2)r3.xy;
  r1.x = (uint)r3.y << 5;
  r3.y = (int)r3.x + (int)r1.x;
  r3.y = lightIndices_g[r3.y].tileDepthInv;
  r3.y = r3.y * -r1.w;
  r3.y = min(7, r3.y);
  r3.y = max(0, r3.y);
  r3.y = (uint)r3.y;
  r1.x = mad((int)r3.y, 576, (int)r1.x);
  r1.x = (int)r3.x + (int)r1.x;
  r1.x = min(4607, (uint)r1.x);
  // CORTAO bent-normal ambient (M5): the L2 SH probe ambient below is evaluated with the CORTAO bent normal
  // (t25: x occlusion, yzw view-space bent normal) on environment pixels; the surface normal is restored after it.
  const float3 cortaoSurfaceN = r8.xyw;
  if (shader_injection_data.cortao_bent_bound > 0.5f && shader_injection_data.cortao_bent_ambient_strength > 0.0f && csIsCharacter < 0.5 && (cortaoMrtFlags & 0x8000u) == 0u) {
    uint cortaoBentW, cortaoBentH;
    cortaoBentTexture.GetDimensions(cortaoBentW, cortaoBentH);
    const uint2 cortaoBentTexel = min(uint2(saturate(v1.xy) * float2(cortaoBentW, cortaoBentH)), uint2(cortaoBentW, cortaoBentH) - 1u);
    const float3 cortaoBentWorld = FalcomSafeNormalize3(mul(cortaoBentTexture.Load(int3(cortaoBentTexel, 0)).yzw, (float3x3)viewInv_g), cortaoSurfaceN);
    r8.xyw = FalcomSafeNormalize3(lerp(cortaoSurfaceN, cortaoBentWorld, saturate(shader_injection_data.cortao_bent_ambient_strength)), cortaoSurfaceN);
    r1.y = r8.w * r8.w;
  }
  r13.xyz = lightProbe_g[1].xyz * r8.xxx + lightProbe_g[0].xyz;
  r13.xyz = lightProbe_g[2].xyz * r8.yyy + r13.xyz;
  r13.xyz = lightProbe_g[3].xyz * r8.www + r13.xyz;
  r14.xyz = lightProbe_g[4].xyz * r8.www;
  r13.xyz = r14.xyz * r8.xxx + r13.xyz;
  r14.xyz = lightProbe_g[5].xyz * r8.yyy;
  r13.xyz = r14.xyz * r8.www + r13.xyz;
  r14.xyz = lightProbe_g[6].xyz * r8.yyy;
  r13.xyz = r14.xyz * r8.xxx + r13.xyz;
  r1.y = r1.y * 3 + -1;
  r13.xyz = lightProbe_g[7].xyz * r1.yyy + r13.xyz;
  r1.y = r8.y * r8.y;
  r1.y = r8.x * r8.x + -r1.y;
  r13.xyz = lightProbe_g[8].xyz * r1.yyy + r13.xyz;
  r8.xyw = cortaoSurfaceN;  // CORTAO M5: restore the surface normal for every non-SH term
  r13.xyz = max(float3(0,0,0), r13.xyz);
  float wrvFillKeep = 1.0;
  // WRV M2 diffuse GI: replace part of the SH probe with the world-traced bounce inside the clipmap reach, then fade
  // back to the probe so distant surfaces keep their ambient. PT GI keeps precedence, and dynamic resolution leaves the
  // probe untouched because the SVGF output is neutral then. The replaced share is the part of the hemisphere the GI
  // trace itself hit, so it no longer depends on the AO aperture or quality.
  if (shader_injection_data.wrv_gi_bound > 0.5f && !ptGiValid
      && all(resolutionScaling_g == float2(1.0, 1.0))) {
    uint wrvW, wrvH;
    wrvGiTex.GetDimensions(wrvW, wrvH);
    if (wrvW > 0u && wrvH > 0u) {
      const float4 wrvGiSample = wrvGiTex.Load(int3(min((uint2)v0.xy, uint2(wrvW, wrvH) - 1u), 0));
      const float3 wrvGi = wrvGiSample.rgb * shader_injection_data.wrv_gi_intensity;
      const float3 wrvCamPos = float3(viewInv_g._m30, viewInv_g._m31, viewInv_g._m32);
      const float2 wrvDeltaXZ = r4.xz - wrvCamPos.xz;
      const float wrvDeltaY = abs(r4.y - wrvCamPos.y);
      const float wrvReach = max(shader_injection_data.wrv_max_reach_m, 1e-3);
      const float wrvDistNorm = max(length(wrvDeltaXZ) / wrvReach, wrvDeltaY / (wrvReach * 0.43));
      const float wrvFade = 1.0 - smoothstep(0.45, 0.95, wrvDistNorm);
      wrvFillKeep = 1.0 - saturate(shader_injection_data.wrv_fill_replace * saturate(wrvGiSample.a) * wrvFade);
      const float wrvReplace = shader_injection_data.wrv_probe_replace * saturate(wrvGiSample.a);
      r13.xyz = r13.xyz * lerp(1.0, 1.0 - wrvReplace, wrvFade) + wrvGi * wrvFade;
    }
  }
  if (ptGiValid) r13.xyz = ptGiIrradiance;  // path-traced GI replaces the probe ambient
  r14.x = viewInv_g._m30 + -r4.x;
  r14.y = viewInv_g._m31 + -r4.y;
  r14.z = viewInv_g._m32 + -r4.z;
  r1.y = dot(r14.xyz, r14.xyz);
  r1.y = rsqrt(r1.y);
  r19.xyz = r14.xyz * r1.yyy;
  r10.xyz = sceneShadowColor_g.xyz * wrvFillKeep + r10.xyz;
  r10.xyz = min(float3(1,1,1), r10.xyz);
  if (shader_injection_data.pt_direct_bound > 0.5f && ptGiValid) {
    r10.xyz *= shader_injection_data.pt_sun_fill;
  }
  r3.x = r10.w * r5.w;
  r3.y = dot(r8.xyw, r19.xyz);
  r20.xyzw = (int4)r18.zzzz & int4(1,2,4,16);
  r3.w = r20.x ? r3.w : 1;
  r21.xyz = r14.xyz * r1.yyy + -lightDirection_g.xyz;
  r5.y = dot(r21.xyz, r21.xyz);
  r5.y = rsqrt(r5.y);
  r21.xyz = r21.xyz * r5.yyy;
  r5.y = lightSpecularGlossiness_g * r2.y;
  r5.z = saturate(dot(r21.xyz, r8.xyw));
  r5.y = max(0.00100000005, r5.y);
  float brdf_gloss_sun = r5.y;
  r5.z = log2(r5.z);
  r5.y = r5.y * r5.z;
  r5.y = exp2(r5.y);
  // ── BRDF shared inputs ──
  float brdf_NdotV = saturate(dot(r8.xyw, r19.xyz));
  float brdf_roughness_src = r15.z;
  float brdf_roughness = clamp(brdf_roughness_src,
      shader_injection_data.brdf_roughness_min,
      shader_injection_data.brdf_roughness_max);
  // deferredParams_g.specularColor (r11.xyz); r9.xyz holds packed MRT1 bytes here.
  float3 brdf_F0 = r11.xyz;
  float3 brdf_V = r19.xyz;
  bool brdf_use_ggx = shader_injection_data.brdf_multiscatter_specular_enabled > 0.5f;
  bool brdf_use_hammon = shader_injection_data.brdf_hammon_diffuse_enabled > 0.5f;
  float brdf_diffuse_str = shader_injection_data.brdf_diffuse_strength;
  float brdf_specular_str = shader_injection_data.brdf_specular_strength;
  float brdf_specular_peak = shader_injection_data.brdf_specular_peak_clamp;
  // ── BRDF Sun GGX ──
  float brdf_blinn_sun = r5.y;
  float brdf_NdotH_sun = saturate(dot(r21.xyz, r8.xyw));
  float brdf_NdotL_sun = saturate(dot(r8.xyw, -lightDirection_g.xyz));
  float brdf_VdotH_sun = saturate(dot(r19.xyz, r21.xyz));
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
    r5.y = lerp(brdf_blinn_sun,
                SoftClampSpecular(brdf_ggx_sun.x * brdf_NdotL_sun, brdf_specular_peak),
                brdf_specular_str);
  } else {
    r5.y = brdf_blinn_sun;
  }
  r5.y = r5.y * r3.w;
  r5.y = lightSpecularIntensity_g * r5.y;
  r5.y = r20.y ? r5.y : 0;
  r11.xyz = r5.yyy * r11.xyz;
  r11.xyz = lightColor_g.xyz * r11.xyz;
  if (shader_injection_data.pt_direct_bound > 0.5f && ptGiValid) {
    r11.xyz *= shader_injection_data.pt_sun_specular;
  }
  const bool dynCubeOn = shader_injection_data.dynCube_enabled > 0.5f && shader_injection_data.pt_refl_override < 0.5f;
  // SSR -> Dynamic -> Vanilla reflection source resolution.
  bool dynCubeNewSSRActive = dynCubeOn
      && shader_injection_data.dynCube_force_vanilla < 0.5f
      && shader_injection_data.dynCube_ssr_enabled > 0.5f;
  bool dynCubeForceDynamicActive = dynCubeOn
      && shader_injection_data.dynCube_force_vanilla < 0.5f
      && shader_injection_data.dynCube_force_dynamic > 0.5f;
  bool dynCubeForceSSRActive = dynCubeOn
      && shader_injection_data.dynCube_force_vanilla < 0.5f
      && shader_injection_data.dynCube_force_ssr > 0.5f;
  bool dynCubeReflResolveActive = dynCubeOn
    && shader_injection_data.dynCube_force_vanilla < 0.5f;
  float3 dynCubeReflDir = float3(0, 0, 0);
   float dynCubeVanillaMipFactor = 0.0;
   bool dynCubeReflActive = false;
  bool dynCubeProbeHitA = false;
   int dynCubeReflSrc = 1;
  // CORTAO Specular Occlusion (M7): cone-cone factor for raw cubemap samples before SSR/resolve/PT.
  const bool cortaoSpecOcc = cortaoAmbientOnly && shader_injection_data.cortao_specular_occlusion > 0.5f && (cortaoMrtFlags & 0x8000u) == 0u;
  const float3 cortaoSoAxis = (cortaoSpecOcc && shader_injection_data.cortao_bent_bound > 0.5f) ? FalcomCortaoBentWorld(cortaoBentTexture, v1.xy, (float3x3)viewInv_g, r8.xyw) : r8.xyw;
  float cortaoSoFactor = 1.0;
  if (r20.z != 0) {
    r5.yz = r15.yz * r9.yz;
    dynCubeVanillaMipFactor = r5.z;
    r6.w = (int)r18.z & 32;
    if (r6.w != 0) {
      r21.y = resolutionScaling_g.y + -v1.y;
      r21.x = v1.x;
      r21.xyz = texMirror_g.SampleLevel(SmplLinearClamp_s, r21.xy, 0).xyz;
    } else {
      r8.z = r3.y + r3.y;
      r22.xyz = r8.xyw * -r8.zzz + r19.xyz;
       float3 dynCubeSampleColA;
       float3 dynCubeSampleFinalA;
       uint dynCubeNumLevelsA;
       float dynCubeUnusedMipA;
       bool dynCubeLiveHitA = false;
       DynCubeSampleDynamic(
           texEnvMap_g, SmplCube_s,
           DynCubeSpatialCorrectDir(dynCubeHistPosTex, samPoint_s, r4.xyz, float3(viewInv_g._m30, viewInv_g._m31, viewInv_g._m32), r22.xyz, dynCubeLiveHitA), r5.z,
           dynCubeSampleColA, dynCubeSampleFinalA,
           dynCubeNumLevelsA, dynCubeUnusedMipA);
       DynCubeSpatialResolveMultiProbe(
           dynCubeProbeColorArray, dynCubeProbePosArray, dynCubeProbeOrigins,
           SmplCube_s, samPoint_s, r4.xyz, r22.xyz, dynCubeUnusedMipA, dynCubeSampleColA, dynCubeLiveHitA, dynCubeProbeHitA);
      if (cortaoSpecOcc) {
        // CORTAO Specular Occlusion (M7): factor the raw cubemap sample before the SSR blend.
        cortaoSoFactor = FalcomCortaoSpecularOcclusion(r5.x, cortaoSoAxis, FalcomSafeNormalize3(r22.xyz, cortaoSoAxis), saturate(r5.z));  // M10: effective roughness (material x G-buffer), as the mip
        if (shader_injection_data.cortao_specular_strength != 1.0f) cortaoSoFactor = saturate(lerp(1.0, cortaoSoFactor, shader_injection_data.cortao_specular_strength));  // CORTAO M8
        dynCubeSampleColA *= cortaoSoFactor;
      }
      r21.xyz = dynCubeSampleColA;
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
      r21.xyz = WrvSpecularReflection(r21.xyz, v1.xy, wrvSpecTex);
      // ── Existing vanilla/custom SSR eligibility + blend (kept when no new SSR/force path) ──
      r8.z = (int)r1.z & 2;
      bool ssrVanillaElig = (r8.z != 0) && shader_injection_data.pt_refl_override < 0.5f;
      if (ssrVanillaElig) {
        r20.xz = resolutionScaling_g.xy * v1.zw;
        r22.xyzw = texSSRMap_g.SampleLevel(SmplLinearClamp_s, r20.xz, 0).xyzw;
      } else {
        r22.xyzw = float4(0, 0, 0, 0);   // no SSR contribution on this pixel
      }
      r22.w = r22.w * WrvGameSsrWeight(v1.xy, wrvSpecTex);
      // Environment-vs-SSR replacement blend (AMD SSSR fallback model):
      // α=0 → cubemap unchanged · α=1 → SSR replaces · intermediate blends.
      r22.xyz = r22.xyz + -r21.xyz;
      r21.xyz = r22.www * r22.xyz + r21.xyz;
    } else {
      // ── SSR > Dynamic > Vanilla resolution (shared implementation, see dyncube_resolve.hlsli) ──
      if (dynCubeReflActive) {
        float2 dynCubeSsrUV = resolutionScaling_g.xy * v1.zw;
        float3 dynCubeResolvedA = r21.xyz;
        float dynCubeUnusedVanillaWA;
        DynCubeResolveSSR(
            dynCubeSSRTex, SmplLinearClamp_s,
            dynCubeVanillaTex, SmplCube_s,
            dynCubeHistPosTex, samPoint_s,
            dynCubeSsrUV, dynCubeReflDir, dynCubeVanillaMipFactor,
            dynCubeReflActive, dynCubeForceDynamicActive, dynCubeForceSSRActive, dynCubeNewSSRActive, true,
            dynCubeResolvedA, dynCubeReflSrc, dynCubeUnusedVanillaWA, dynCubeProbeHitA);
        r21.xyz = dynCubeResolvedA;
      }
      // WRV M3.1: DynCube branch keeps the post-resolve placement; M3.5 owns the DynCube + WRV interaction.
      r21.xyz = WrvSpecularReflection(r21.xyz, v1.xy, wrvSpecTex);
    }
    if (shader_injection_data.pt_refl_bound > 0.5f && r6.w == 0) {
      const float4 ptRefl = ptReflTexture.SampleLevel(samPoint_s, v1.xy, 0);
      if (ptRefl.a > 0.0) r21.xyz = ptRefl.rgb;
    }
    r8.z = cmp(0 < r2.x);
    r9.y = 1 + -abs(r3.y);
    r9.y = max(0, r9.y);
    r9.y = log2(r9.y);
    r2.x = r9.y * r2.x;
    r2.x = exp2(r2.x);
    r2.x = r8.z ? r2.x : 1;
    r8.z = r5.y * r2.x;
    r22.xyz = r0.xyz * r21.xyz + -r0.xyz;
    r22.xyz = r8.zzz * r22.xyz + r0.xyz;
    r8.z = WrvGameReflectionLuminance(r21.xyz);
    r5.z = r5.z * -9 + 10;
    r8.z = log2(r8.z);
    r5.z = r8.z * r5.z;
    r5.z = exp2(r5.z);
    r8.z = 1 + -r5.z;
    r5.y = r5.y * r8.z + r5.z;
    r21.xyz = r21.xyz * r5.yyy;
    r21.xyz = r21.xyz * r2.xxx;
    r2.x = -r9.z * r15.z + 1;
    r21.xyz = r21.xyz * r2.xxx + r11.xyz;
    r11.xyz = r6.www ? r11.xyz : r21.xyz;
  } else {
    r2.x = (int)r18.z & 8;
    if (r2.x != 0) {
      r2.x = r3.y + r3.y;
      r21.xyz = r8.xyw * -r2.xxx + r19.xyz;
      // Dynamic-cubemap lookup chain — shared implementation, see dyncube_sample.hlsli.
      // r2.x is the Sora roughness factor here; it is reloaded with the sample mip
      // afterwards because the transmission tap below rescales it onto the vanilla chain.
      // r21.xyz is the pre-parallax world ray.
      // Sora refraction (game-specific transmission physics) stays inline, unchanged.
      r2.x = 1 / r15.w;
      r5.y = dot(-r19.xyz, r8.xyw);
      r5.z = r2.x * r2.x;
      r6.w = -r5.y * r5.y + 1;
      r5.z = -r5.z * r6.w + 1;
      r6.w = sqrt(r5.z);
      r5.y = r2.x * r5.y + r6.w;
      r5.z = cmp(r5.z >= 0);
      r23.xyz = r5.yyy * r8.xyw;
      r19.xyz = r2.xxx * -r19.xyz + -r23.xyz;
      r19.xyz = r5.zzz ? r19.xyz : 0;
      r2.x = r15.z * r9.z;
      dynCubeVanillaMipFactor = r2.x;
       float3 dynCubeSampleColB;
       float3 dynCubeSampleFinalB;
       uint dynCubeNumLevelsB;
       float dynCubeSampleMipB;
       bool dynCubeLiveHitB = false;
       bool dynCubeProbeHitB = false;
       DynCubeSampleDynamic(
           texEnvMap_g, SmplCube_s,
           DynCubeSpatialCorrectDir(dynCubeHistPosTex, samPoint_s, r4.xyz, float3(viewInv_g._m30, viewInv_g._m31, viewInv_g._m32), r21.xyz, dynCubeLiveHitB), r2.x,
           dynCubeSampleColB, dynCubeSampleFinalB,
           dynCubeNumLevelsB, dynCubeSampleMipB);
       DynCubeSpatialResolveMultiProbe(
           dynCubeProbeColorArray, dynCubeProbePosArray, dynCubeProbeOrigins,
           SmplCube_s, samPoint_s, r4.xyz, r21.xyz, dynCubeSampleMipB, dynCubeSampleColB, dynCubeLiveHitB, dynCubeProbeHitB);
      if (cortaoSpecOcc) {
        // CORTAO Specular Occlusion (M7): factor the raw cubemap sample before SSR/resolve.
        cortaoSoFactor = FalcomCortaoSpecularOcclusion(r5.x, cortaoSoAxis, FalcomSafeNormalize3(r21.xyz, cortaoSoAxis), saturate(r2.x));  // M10: effective roughness (material x G-buffer), as the mip
        if (shader_injection_data.cortao_specular_strength != 1.0f) cortaoSoFactor = saturate(lerp(1.0, cortaoSoFactor, shader_injection_data.cortao_specular_strength));  // CORTAO M8
        dynCubeSampleColB *= cortaoSoFactor;
      }
      r21.xyz = dynCubeSampleColB;
      r2.x = dynCubeSampleMipB;
      num_levels = dynCubeNumLevelsB;
      // Record the final sampled direction (including lookup flip and any spatial
      // reprojection) so validity and vanilla fallback test the texel actually
      // displayed, not its antipode.
      dynCubeReflDir = dynCubeSampleFinalB;
      dynCubeReflActive = true;
      if (!dynCubeReflResolveActive) {
        // WRV M3.1: replace the cube/planar sample here, then M3.2: the t24 blend below only contributes where t52 has no
        // coverage.
        r21.xyz = WrvSpecularReflection(r21.xyz, v1.xy, wrvSpecTex);
        // ── Existing vanilla/custom SSR eligibility + blend (site 2, kept when no new SSR/force path) ──
        r5.y = (int)r1.z & 2;
        bool ssrVanillaElig2 = (r5.y != 0) && shader_injection_data.pt_refl_override < 0.5f;
        if (ssrVanillaElig2) {
          r5.yz = resolutionScaling_g.xy * v1.zw;
          r23.xyzw = texSSRMap_g.SampleLevel(SmplLinearClamp_s, r5.yz, 0).xyzw;
        } else {
          r23.xyzw = float4(0, 0, 0, 0);
        }
        r23.w = r23.w * WrvGameSsrWeight(v1.xy, wrvSpecTex);
        // Environment-vs-SSR replacement blend (site 2).
        r23.xyz = r23.xyz + -r21.xyz;
        r21.xyz = r23.www * r23.xyz + r21.xyz;
      } else {
        // ── SSR > Dynamic > Vanilla resolution (site 2; shared implementation, see dyncube_resolve.hlsli) ──
        if (dynCubeReflActive) {
          float2 dynCubeSsrUV2 = resolutionScaling_g.xy * v1.zw;
          float3 dynCubeResolvedB = r21.xyz;
          float dynCubeUnusedVanillaWB;
          DynCubeResolveSSR(
              dynCubeSSRTex, SmplLinearClamp_s,
              dynCubeVanillaTex, SmplCube_s,
              dynCubeHistPosTex, samPoint_s,
              dynCubeSsrUV2, dynCubeReflDir, dynCubeVanillaMipFactor,
            dynCubeReflActive, dynCubeForceDynamicActive, dynCubeForceSSRActive, dynCubeNewSSRActive, true,
            dynCubeResolvedB, dynCubeReflSrc, dynCubeUnusedVanillaWB, dynCubeProbeHitB);
          r21.xyz = dynCubeResolvedB;
        }
        // WRV M3.1: DynCube branch keeps the post-resolve placement; M3.5 owns the DynCube + WRV interaction.
        r21.xyz = WrvSpecularReflection(r21.xyz, v1.xy, wrvSpecTex);
      }
      if (shader_injection_data.pt_refl_bound > 0.5f) {
        const float4 ptRefl = ptReflTexture.SampleLevel(samPoint_s, v1.xy, 0);
        if (ptRefl.a > 0.0) r21.xyz = ptRefl.rgb;
      }
      // Transmission/refraction tap (game-original): r19 is the refracted direction,
      // not the reflection vector, so it keeps the vanilla cubemap source with the
      // game's roughness LOD rescaled onto the vanilla mip chain. Never the dynamic
      // cube, never parallax-corrected, never dynCube_blur. When DynCube is off,
      // t17 is already vanilla, so the original sample is kept as-is.
      if (shader_injection_data.dynCube_enabled > 0.5f && shader_injection_data.pt_refl_override < 0.5f) {
        uint vanW, vanH, vanL;
        dynCubeVanillaTex.GetDimensions(0, vanW, vanH, vanL);
        float transMip = (vanL > 1u && num_levels > 1u)
            ? r2.x * (float)(vanL - 1) / (float)(num_levels - 1) : 0.0;
        r19.xyz = dynCubeVanillaTex.SampleLevel(SmplCube_s, r19.xyz, transMip).xyz;
      } else {
        r19.xyz = texEnvMap_g.SampleLevel(SmplCube_s, r19.xyz, r2.x).xyz;
      }
      r19.xyz = float3(1.0, 1.0, 1.0);  // TEST A TEMP DIAGNOSTIC: flatten transmission image, keep its energy scale
      r2.x = cmp(0 < r16.x);
      r5.y = 1 + -abs(r3.y);
      r5.y = max(0, r5.y);
      r5.y = log2(r5.y);
      r5.y = r16.x * r5.y;
      r5.y = exp2(r5.y);
      r2.x = r2.x ? r5.y : 1;
      r23.xyz = r0.xyz * r21.xyz + -r0.xyz;
      r23.xyz = r2.xxx * r23.xyz + r0.xyz;
      r2.w = -r2.w * 0.00392156886 + 1;
      r9.x = r2.x * r2.w + r9.x;
      r2.w = abs(r3.y) * r16.y;
      r2.w = log2(r2.w);
      r2.w = r16.z * r2.w;
      r2.w = exp2(r2.w);
      r16.xyz = r9.xxx * r21.xyz;
      r16.xyz = r16.xyz * r2.xxx;
      r2.x = -r9.z * r15.z + 1;
      r11.xyz = r16.xyz * r2.xxx + r11.xyz;
      r15.yzw = r2.www * r19.xyz;
      r22.xyz = r23.xyz * r15.yzw;
    } else {
      r22.xyz = r0.xyz;
    }
  }
  r2.x = r9.x * r3.w;
  if (shader_injection_data.pt_direct_bound > 0.5f && ptGiValid) {
    // Environment sun toon share; the physical share comes from t47 (A24b).
    r2.x = Band(r9.x * r3.w, shader_injection_data.pt_sun_bands) * shader_injection_data.pt_sun_toon
        * shader_injection_data.pt_sun_intensity;
  }
  // CORTAO Occlude Shadow Fill (M6e): the game's AO formula on the shadow-side fill (r10 = sceneShadowColor_g term)
  // before the sun ramp, so only the shadow side is occluded.
  // CORTAO M8: the fill AO weight, scaled by Shadow Fill AO Strength when it is not 1.
  float cortaoFillK = (1.0 - r5.x) * r17.z * mapAOIntensity_g;
  if (shader_injection_data.cortao_shadow_fill_strength != 1.0f)
    cortaoFillK = saturate(cortaoFillK * shader_injection_data.cortao_shadow_fill_strength);
  if (cortaoAmbientOnly && shader_injection_data.cortao_shadow_fill > 0.5f)
    r10.xyz = (r10.xyz * mapAOColor_g.xyz - r10.xyz) * cortaoFillK + r10.xyz;
  r15.yzw = float3(1,1,1) + -r10.xyz;
  r10.xyz = r2.xxx * r15.yzw + r10.xyz;
  r2.x = log2(r3.z);
  r2.x = shadowEdgeSharpness_g * r2.x;
  r2.x = exp2(r2.x);
  if (shader_injection_data.shadow_edge_tint > 1.5f) {
    // Improved: vibrancy boost in penumbra region
    float penumbra = 1.0f - 2.0f * abs(r3.z - 0.5f);
    penumbra = saturate(penumbra / shader_injection_data.shadow_penumbra_detection);

    // Vibrancy source: colorTexture (r0.xyz) — has full scene color.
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

    // Blend vibrancy color onto the shadow-edge-processed r10.xyz
    float strength = shader_injection_data.shadow_penumbra_color_strength * penumbra;
    float3 finalColor = lerp(r10.xyz, tintColor, strength);

    // Debug views — replace output and return early
    // o1/o2 semantics differ in Sora 2nd (glow mask / SSR distance) — approximated.
    static const float kDebugHdrScale = 0.05;
    int debugMode = (int)shader_injection_data.shadow_penumbra_debug_view;
    if (debugMode == 1) {
      o0.rgb = float3(penumbra, penumbra, penumbra) * kDebugHdrScale;
      o0.a = 1.0; o1.xyzw = uint4(0, 255 * saturate(0.1 * r16.w), 0, 0); o2.x = 0; o2.y = min(0xffff, (uint)(65.535 * r18.x));
      if (shader_injection_data.rtxdi_debug_view > 0.5f) o0.rgb = RtxdiDebugPixel((uint2)v0.xy, rtxdi_debug_consumer);
      return;
    }
    if (debugMode == 2) {
      o0.rgb = tintColor * kDebugHdrScale;
      o0.a = 1.0; o1.xyzw = uint4(0, 255 * saturate(0.1 * r16.w), 0, 0); o2.x = 0; o2.y = min(0xffff, (uint)(65.535 * r18.x));
      if (shader_injection_data.rtxdi_debug_view > 0.5f) o0.rgb = RtxdiDebugPixel((uint2)v0.xy, rtxdi_debug_consumer);
      return;
    }
    if (debugMode == 3) {
      o0.rgb = finalColor * kDebugHdrScale;
      o0.a = 1.0; o1.xyzw = uint4(0, 255 * saturate(0.1 * r16.w), 0, 0); o2.x = 0; o2.y = min(0xffff, (uint)(65.535 * r18.x));
      if (shader_injection_data.rtxdi_debug_view > 0.5f) o0.rgb = RtxdiDebugPixel((uint2)v0.xy, rtxdi_debug_consumer);
      return;
    }
    if (debugMode == 4) {
      // Sun color (lightColor_g from cb_scene c25) applied uniformly
      o0.rgb = lightColor_g.xyz * kDebugHdrScale;
      o0.a = 1.0; o1.xyzw = uint4(0, 255 * saturate(0.1 * r16.w), 0, 0); o2.x = 0; o2.y = min(0xffff, (uint)(65.535 * r18.x));
      if (shader_injection_data.rtxdi_debug_view > 0.5f) o0.rgb = RtxdiDebugPixel((uint2)v0.xy, rtxdi_debug_consumer);
      return;
    }

    r15.yzw = finalColor;
  } else if (shader_injection_data.shadow_edge_tint > 0.5f) {
    r15.yzw = shadowEdgeColor_g.xyz * r0.www;
    r16.xyz = -shadowEdgeColor_g.xyz * r0.www + r10.xyz;
    r15.yzw = r3.zzz * r16.xyz + r15.yzw;
  } else {
    r15.yzw = r10.xyz;
  }
  r0.w = r2.x * r9.x;
  r9.xyz = r15.yzw + -r10.xyz;
  r9.xyz = r0.www * r9.xyz + r10.xyz;
  if (shader_injection_data.pt_sun_vis_bound > 0.5f && ptSunVisibility.a >= 0.0f) {
    r9.xyz *= ptSunVisibility.rgb;
  }
  // Sun contact shadows apply HERE, to the sun diffuse and before r13.xyz (ambient)
  // is added, gated on real sun visibility. See FalcomApplyContactToSun: scaling the
  // final colour darkened interiors, and scaling the sun term alone still darkened
  // them wherever the CSM reports "lit" -- which indoors is most surfaces, because
  // the cascade clamps past its last split instead of falling off. r3.z is the CSM
  // visibility (shadowTexture sample, line 741) and is unwritten through here.
  // shadowSplitDistance_g.z is the inferred outermost split: unlike Kai, this shader
  // declares the global but never reads it, so the component order is unconfirmed.
  if (brdf_use_hammon) {
    r9.xyz *= lerp(float3(1,1,1),
        HammonDiffuseCorrection(brdf_NdotL_sun, brdf_NdotV, brdf_NdotH_sun, brdf_VdotH_sun, brdf_roughness),
        brdf_diffuse_str);
  }
  // CORTAO Ambient Only (M6c): the game's AO formula on the ambient term (r13) instead of the final colour.
  // WRV M2 macro AO: t53 carries denoised AO (r) and sky visibility (g) while wrv_ao_bound is set and no debug view owns
  // t53. Hybrid Macro only lowers the existing AO (min, never a second multiply); Unified replaces it. PT rays keep
  // their own AO. M2.7d: environment only; the character path takes its own amounts through wrv_char_ao below.
  if (shader_injection_data.wrv_ao_bound > 0.5f && shader_injection_data.wrv_debug_bound < 0.5f
      && shader_injection_data.wrv_ao_mode > 0.5f && !ptGiValid && (cortaoMrtFlags & 8u) != 0u && wrvDebugAvailable) {
    const float2 wrvAoSky = wrvDebugTex.SampleLevel(samPoint_s, v1.xy, 0).rg;
    float wrvAo = pow(saturate(wrvAoSky.x), shader_injection_data.wrv_ao_strength);
    wrvAo *= lerp(1.0, saturate(wrvAoSky.y), saturate(shader_injection_data.wrv_ao_sky_weight) * 0.5);
    // WRV Foliage Exclusion at the full-resolution composite: a marked leaf texel keeps Foliage AO Value of the world
    // term, so AO cannot halo or shimmer on alpha-tested foliage. The host writes 1.0 while the toggle is Off.
    if ((cortaoMrtFlags & 0x8000u) != 0u) {
      wrvAo = lerp(1.0, wrvAo, saturate(shader_injection_data.wrv_ao_foliage_value));
    }
    if (shader_injection_data.wrv_ao_mode > 1.5f) {
      r5.x = wrvAo;
    } else {
      r5.x = min(r5.x, wrvAo);
    }
  }
  const float3 cortaoAmbientIn = r13.xyz;
  // CORTAO M8: the ambient AO weight, scaled by Ambient AO Strength when it is not 1.
  float cortaoAmbientK = (1.0 - r5.x) * r17.z * mapAOIntensity_g;
  if (shader_injection_data.cortao_ambient_strength != 1.0f)
    cortaoAmbientK = saturate(cortaoAmbientK * shader_injection_data.cortao_ambient_strength);
  if (cortaoAmbientOnly) r13.xyz = (r13.xyz * mapAOColor_g.xyz - r13.xyz) * cortaoAmbientK + r13.xyz;
  if ((int)shader_injection_data.gtvbao_debug_view == 44) {
    // CORTAO Combined AO: strongest darkening from ambient, shadow fill and specular occlusion, grey like Final AO.
    const float3 cortaoCombinedAmb = cortaoAmbientOnly ? (mapAOColor_g.xyz - 1.0) * cortaoAmbientK + 1.0 : float3(1.0, 1.0, 1.0);
    const float3 cortaoCombinedFill = (cortaoAmbientOnly && shader_injection_data.cortao_shadow_fill > 0.5f)
        ? (mapAOColor_g.xyz - 1.0) * cortaoFillK + 1.0 : float3(1.0, 1.0, 1.0);
    const float cortaoCombinedL = min(saturate(dot(cortaoCombinedAmb, float3(0.298999995, 0.587000012, 0.114))), saturate(dot(cortaoCombinedFill, float3(0.298999995, 0.587000012, 0.114))));
    o0.rgb = saturate(min(cortaoCombinedL, cortaoSoFactor)).xxx * 0.3;
    o0.a = 1.0; o1.xyzw = uint4(0, 255 * saturate(0.1 * r16.w), 0, 0); o2.x = 0; o2.y = min(0xffff, (uint)(65.535 * r18.x));
    if (shader_injection_data.rtxdi_debug_view > 0.5f) o0.rgb = RtxdiDebugPixel((uint2)v0.xy, rtxdi_debug_consumer);
    return;
  }
  if ((int)shader_injection_data.gtvbao_debug_view == 43) {
    // CORTAO Shadow Fill AO (M8): the multiplier applied to the shadow-side fill, grey like Final AO. Neutral when
    // Occlude Shadow Fill is off, so the view shows no AO there.
    const float3 cortaoFillMul = (cortaoAmbientOnly && shader_injection_data.cortao_shadow_fill > 0.5f)
        ? (mapAOColor_g.xyz - 1.0) * cortaoFillK + 1.0 : float3(1.0, 1.0, 1.0);
    o0.rgb = saturate(dot(cortaoFillMul, float3(0.298999995, 0.587000012, 0.114))).xxx * 0.3;
    o0.a = 1.0; o1.xyzw = uint4(0, 255 * saturate(0.1 * r16.w), 0, 0); o2.x = 0; o2.y = min(0xffff, (uint)(65.535 * r18.x));
    if (shader_injection_data.rtxdi_debug_view > 0.5f) o0.rgb = RtxdiDebugPixel((uint2)v0.xy, rtxdi_debug_consumer);
    return;
  }
  if ((int)shader_injection_data.gtvbao_debug_view == 42) {
    // CORTAO Specular Occlusion (M7): the factor applied to the raw cubemap sample, grey like Final AO.
    o0.rgb = saturate(cortaoSoFactor).xxx * 0.3;
    o0.a = 1.0; o1.xyzw = uint4(0, 255 * saturate(0.1 * r16.w), 0, 0); o2.x = 0; o2.y = min(0xffff, (uint)(65.535 * r18.x));
    if (shader_injection_data.rtxdi_debug_view > 0.5f) o0.rgb = RtxdiDebugPixel((uint2)v0.xy, rtxdi_debug_consumer);
    return;
  }
  if ((int)shader_injection_data.gtvbao_debug_view == 41) {
    // CORTAO Ambient AO (M6f): the multiplier M6c applies to the probe ambient r13, (tint - 1) * k + 1 with the game's
    // AO strength and tint, shown as luminance like Final AO. Neutral where Ambient Only does not apply (incl. PT GI).
    const float3 cortaoAmbientMul = cortaoAmbientOnly
        ? (mapAOColor_g.xyz - 1.0) * cortaoAmbientK + 1.0 : float3(1.0, 1.0, 1.0);
    o0.rgb = saturate(dot(cortaoAmbientMul, float3(0.298999995, 0.587000012, 0.114))).xxx * 0.3;
    o0.a = 1.0; o1.xyzw = uint4(0, 255 * saturate(0.1 * r16.w), 0, 0); o2.x = 0; o2.y = min(0xffff, (uint)(65.535 * r18.x));
    if (shader_injection_data.rtxdi_debug_view > 0.5f) o0.rgb = RtxdiDebugPixel((uint2)v0.xy, rtxdi_debug_consumer);
    return;
  }
  r9.xyz = FalcomApplyContactToSun(
      r9.xyz * lightColor_g.xyz, csIsCharacter > 0.5,
      contactShadowTex.SampleLevel(samPoint_s, v1.xy, 0),
      r3.z, shadowSplitDistance_g.z, csDepthTex, samPoint_s, v1.xy) + r13.xyz;
  r13.xyz = cortaoAmbientIn;  // CORTAO M6c: restore the ambient register
  r0.w = min(1, r3.x);
  r10.xyz = float3(1,1,1) + -r9.xyz;
  r9.xyz = r0.www * r10.xyz + r9.xyz;
  r0.w = 1 + -abs(r3.y);
  r0.w = max(0, r0.w);
  r0.w = r0.w * r12.w;
  r0.w = log2(r0.w);
  r0.w = r11.w * r0.w;
  r0.w = exp2(r0.w);
  r0.w = min(1, r0.w);
  r3.xyz = r12.xyz * r0.www + r11.xyz;
  // -- Local contact shadows (customshaders/shadows/contact_local.cs_5_0.hlsl): x point, z spot share of the lamp light the march
  // blocks; 0 = the game's behaviour. The material path (r20.y) picks Point/Spot or Env Point/Env Spot.
  float2 csLocalShare = float2(0, 0);
  if (shader_injection_data.cs_contact_local_bound > 0.5f) {
    csLocalShare = csLocalContactTex.SampleLevel(samPoint_s, v1.xy, 0).xz;
  }
  const float csLocalStrength = saturate(shader_injection_data.cs_contact_local_strength);
  const bool csLocalPointOn = (r20.y != 0 ? shader_injection_data.cs_contact_local_point
                                          : shader_injection_data.cs_contact_local_env_point) > 0.5f;
  const bool csLocalSpotOn = (r20.y != 0 ? shader_injection_data.cs_contact_local_spot
                                         : shader_injection_data.cs_contact_local_env_spot) > 0.5f;
  const float csLocalPointVis = csLocalPointOn ? 1.0 - csLocalShare.x * csLocalStrength : 1.0;
  const float csLocalSpotVis = csLocalSpotOn ? 1.0 - csLocalShare.y * csLocalStrength : 1.0;
  uint pt_point_loop_count = min(lightIndices_g[r1.x].pointLightCount, 63u);
  uint pt_spot_loop_count = min(lightIndices_g[r1.x].spotLightCount, 63u);
  if (shader_injection_data.pt_direct_bound > 0.5f && ptGiValid) {
    pt_point_loop_count = 0u;
    pt_spot_loop_count = 0u;
  }
  const bool extPointDebug = shader_injection_data.ext_point_shadow_debug >= 0.5f;
  const bool extPointBound = shader_injection_data.ext_point_shadow_bound >= 0.5f;
  const float extPointCameraDist = extPointBound ? length(r4.xyz - FalcomCameraWorldPosition()) : 0.0;
  const float extPointDistanceFade = extPointBound ? FalcomCubeDistanceFade(extPointCameraDist) : 0.0;
  const bool extPointActive =
      extPointBound && ((extPointDistanceFade > 0.0 && shader_injection_data.ext_point_shadow_strength > 0.0) || extPointDebug);
  if (r20.y != 0) {
    r0.w = pt_point_loop_count;
    r10.xyz = float3(0,0,0);
    r11.xyz = float3(0,0,0);
    r2.x = 0;
    while (true) {
      r2.w = cmp((uint)r2.x >= (uint)r0.w);
      if (r2.w != 0) break;
      r2.w = lightIndices_g[r1.x].pointLightIndices[r2.x];
      r12.x = dynamicLights_g[r2.w].pos.x;
      r12.y = dynamicLights_g[r2.w].pos.y;
      r12.z = dynamicLights_g[r2.w].pos.z;
      r12.xyz = r12.xyz + -r4.xyz;
      r5.y = dot(r12.xyz, r12.xyz);
      r5.z = sqrt(r5.y);
      r6.w = dynamicLights_g[r2.w].radiusInv;
      r5.z = r6.w * r5.z;
      r6.w = dynamicLights_g[r2.w].attenuation;
      r5.z = log2(abs(r5.z));
      r5.z = r6.w * r5.z;
      r5.z = exp2(r5.z);
      r5.z = 1 + -r5.z;
      r5.z = max(0, r5.z);
      r6.w = cmp(0 < r5.z);
      if (r6.w != 0) {
        r5.y = rsqrt(r5.y);
        r12.xyz = r12.xyz * r5.yyy;
        r5.y = dynamicLights_g[r2.w].translucency;
        r6.w = dot(r12.xyz, r8.xyw);
        r5.y = max(r6.w, r5.y);
        r5.y = r5.z * r5.y;
        float brdf_rawDistAtten_pt = r5.z;
        r13.x = dynamicLights_g[r2.w].color.x;
        r13.y = dynamicLights_g[r2.w].color.y;
        r13.z = dynamicLights_g[r2.w].color.z;
        // Extended Shadows cube shadow: it takes over this lamp's local contact term where it covers the lamp (M5.6b).
        // Zero diffuse attenuation or zero lamp colour leaves this lamp no diffuse and no specular light: skip the cube
        // filter for it, except in the Debug View that shows every matched slot.
        float extPointCoverage = 0.0;
        float extPointVis = 1.0;
        if (extPointActive && ((r5.y != 0.0 && any(r13.xyz != 0.0)) || shader_injection_data.ext_point_shadow_debug >= 0.5f)) {
          extPointVis = FalcomExtPointShadow(dynamicLights_g[r2.w].pos, r4.xyz, cortaoSurfaceN, (uint)(int)r2.w,
                                             extCubeRecordSlot_g, extPointRotation, extPointCameraDist, extPointDistanceFade,
                                             extCubeLights_g, extCubeDepth_g, samPoint_s, extCubeCmpSampler_g,
                                             extPointShadowDebug, extPointCoverage);
        }
        r13.xyz *= lerp(csLocalPointVis, 1.0, extPointCoverage) * extPointVis;
        // ── BRDF Point Light ──
        float brdf_rawNdotL_pt = r6.w;
        float3 brdf_H_pt = normalize(brdf_V + r12.xyz);
        float brdf_NdotH_pt = saturate(dot(brdf_H_pt, r8.xyw));
        float brdf_VdotH_pt = saturate(dot(brdf_V, brdf_H_pt));
        float3 brdf_vanilla_diffuse_pt = r13.xyz * r5.yyy;
        if (brdf_use_hammon) {
          brdf_vanilla_diffuse_pt *= lerp(float3(1,1,1),
              HammonDiffuseCorrection(saturate(brdf_rawNdotL_pt), brdf_NdotV, brdf_NdotH_pt, brdf_VdotH_pt, brdf_roughness),
              brdf_diffuse_str);
        }
        r11.xyz = brdf_vanilla_diffuse_pt + r11.xyz;
        r12.xyz = r14.xyz * r1.yyy + r12.xyz;
        r5.z = dot(r12.xyz, r12.xyz);
        r5.z = rsqrt(r5.z);
        r12.xyz = r12.xyz * r5.zzz;
        r15.y = dynamicLights_g[r2.w].specularIntensity;
        r15.z = dynamicLights_g[r2.w].specularGlossiness;
        r2.w = r15.z * r2.y;
        r5.z = saturate(dot(r12.xyz, r8.xyw));
        r2.w = max(0.00100000005, r2.w);
        float brdf_gloss_pt = r2.w;
        r5.z = log2(r5.z);
        r2.w = r5.z * r2.w;
        r2.w = exp2(r2.w);
        float3 brdf_spec_pt = r2.w * r5.y;
        if (brdf_use_ggx) {
          float brdf_NdotL_pt = saturate(brdf_rawNdotL_pt);
          float brdf_rough_pt = clamp(min(brdf_roughness, pow(2.0f / (brdf_gloss_pt + 2.0f), 0.25f)), 0.08f, 1.0f);
          float3 brdf_ggx_spec_pt = GGX_Specular(brdf_NdotH_pt, brdf_NdotV, brdf_NdotL_pt, brdf_VdotH_pt, brdf_rough_pt, brdf_F0);
          brdf_ggx_spec_pt *= MultiScatterCompensation(brdf_NdotV, brdf_NdotL_pt, brdf_rough_pt, brdf_F0);
          brdf_spec_pt = lerp(brdf_spec_pt,
                              SoftClampSpecular(brdf_ggx_spec_pt * (brdf_rawDistAtten_pt * brdf_NdotL_pt), brdf_specular_peak),
                              brdf_specular_str);
        }
        r12.xyz = r13.xyz * brdf_spec_pt;
        r10.xyz = r12.xyz * r15.yyy + r10.xyz;
      }
      r2.x = (int)r2.x + 1;
    }
    r11.xyz = r11.xyz * r14.www + r9.xyz;
    r0.w = pt_spot_loop_count;
    r12.yw = localShadowResolutionInv_g * float2(1.25,-1.25);
    r12.xz = float2(0,0);
    r13.xyz = r10.xyz;
    r15.yzw = float3(0,0,0);
    r2.x = 0;
    while (true) {
      r2.w = cmp((uint)r2.x >= (uint)r0.w);
      if (r2.w != 0) break;
      r2.w = lightIndices_g[r1.x].spotLightIndices[r2.x];
      r16.x = dynamicLights_g[r2.w].pos.x;
      r16.y = dynamicLights_g[r2.w].pos.y;
      r16.z = dynamicLights_g[r2.w].pos.z;
      r16.xyz = r16.xyz + -r4.xyz;
      r5.y = dot(r16.xyz, r16.xyz);
      r5.z = rsqrt(r5.y);
      r16.xyz = r16.xyz * r5.zzz;
      r19.x = dynamicLights_g[r2.w].vec.x;
      r19.y = dynamicLights_g[r2.w].vec.y;
      r19.z = dynamicLights_g[r2.w].vec.z;
      r19.w = dynamicLights_g[r2.w].spotAngleInv;
      r5.z = dot(r16.xyz, r19.xyz);
      r5.z = max(0, r5.z);
      r5.z = 1 + -r5.z;
      r5.z = r5.z * r19.w;
      r6.w = dynamicLights_g[r2.w].attenuationAngle;
      r5.z = log2(r5.z);
      r5.z = r6.w * r5.z;
      r5.z = exp2(r5.z);
      r5.z = 1 + -r5.z;
      r5.z = max(0, r5.z);
      r6.w = cmp(0 < r5.z);
      if (r6.w != 0) {
        r5.y = sqrt(r5.y);
        r6.w = dynamicLights_g[r2.w].radiusInv;
        r5.y = r6.w * r5.y;
        r6.w = dynamicLights_g[r2.w].attenuation;
        r5.y = log2(abs(r5.y));
        r5.y = r6.w * r5.y;
        r5.y = exp2(r5.y);
        r5.y = 1 + -r5.y;
        r5.y = max(0, r5.y);
        r5.y = r5.z * r5.y;
        r5.z = cmp(0 < r5.y);
        if (r5.z != 0) {
          r19.x = dynamicLights_g[r2.w].translucency;
          r19.y = dynamicLights_g[r2.w].shadowmapIndex;
          r5.z = cmp((int)r19.y != -1);
          if (r5.z != 0) {
            r21.xyzw = spotShadowMatrices_g[r19.y]._m00_m10_m20_m30;
            r23.xyzw = spotShadowMatrices_g[r19.y]._m01_m11_m21_m31;
            r24.xyzw = spotShadowMatrices_g[r19.y]._m02_m12_m22_m32;
            r25.xyzw = spotShadowMatrices_g[r19.y]._m03_m13_m23_m33;
            r20.x = dot(r4.xyzw, r21.xyzw);
            r20.y = dot(r4.xyzw, r23.xyzw);
            r20.z = dot(r4.xyzw, r24.xyzw);
            r5.z = dot(r4.xyzw, r25.xyzw);
            r21.xyz = r20.xyz / r5.zzz;
            r21.w = (uint)r19.y;
            r5.z = spotShadowMaps.SampleCmpLevelZero(SmplShadow_s, r21.xyw, r21.z).x;
            r20.xy = r21.xy + r12.yx;
            r20.z = r21.w;
            r6.w = spotShadowMaps.SampleCmpLevelZero(SmplShadow_s, r20.xyz, r21.z).x;
            r6.w = 0.200000003 * r6.w;
            r5.z = r5.z * 0.200000003 + r6.w;
            r20.xy = r21.xy + r12.wz;
            r6.w = spotShadowMaps.SampleCmpLevelZero(SmplShadow_s, r20.xyz, r21.z).x;
            r5.z = r6.w * 0.200000003 + r5.z;
            r20.xy = r21.xy + r12.xy;
            r6.w = spotShadowMaps.SampleCmpLevelZero(SmplShadow_s, r20.xyz, r21.z).x;
            r5.z = r6.w * 0.200000003 + r5.z;
            r20.xy = r21.xy + r12.zw;
            r6.w = spotShadowMaps.SampleCmpLevelZero(SmplShadow_s, r20.xyz, r21.z).x;
            r5.z = r6.w * 0.200000003 + r5.z;
            r5.y = r5.y * r5.z;
          }
          r5.z = dot(r16.xyz, r8.xyw);
          float brdf_rawNdotL_sp = r5.z;
          float brdf_specAtten_sp = r5.y;
          r5.z = max(r19.x, r5.z);
          r5.y = r5.y * r5.z;
          r19.x = dynamicLights_g[r2.w].color.x;
          r19.y = dynamicLights_g[r2.w].color.y;
          r19.z = dynamicLights_g[r2.w].color.z;
          r19.xyz *= csLocalSpotVis;
          // ── BRDF Spot Light ──
          float3 brdf_H_sp = normalize(brdf_V + r16.xyz);
          float brdf_NdotH_sp = saturate(dot(brdf_H_sp, r8.xyw));
          float brdf_VdotH_sp = saturate(dot(brdf_V, brdf_H_sp));
          float3 brdf_vanilla_diffuse_sp = r19.xyz * r5.yyy;
          if (brdf_use_hammon) {
            brdf_vanilla_diffuse_sp *= lerp(float3(1,1,1),
                HammonDiffuseCorrection(saturate(brdf_rawNdotL_sp), brdf_NdotV, brdf_NdotH_sp, brdf_VdotH_sp, brdf_roughness),
                brdf_diffuse_str);
          }
          r15.yzw = brdf_vanilla_diffuse_sp + r15.yzw;
          r16.xyz = r14.xyz * r1.yyy + r16.xyz;
          r5.z = dot(r16.xyz, r16.xyz);
          r5.z = rsqrt(r5.z);
          r16.xyz = r16.xyz * r5.zzz;
          r20.x = dynamicLights_g[r2.w].specularIntensity;
          r20.y = dynamicLights_g[r2.w].specularGlossiness;
          r2.w = r20.y * r2.y;
          r5.z = saturate(dot(r16.xyz, r8.xyw));
          r2.w = max(0.00100000005, r2.w);
          float brdf_gloss_sp = r2.w;
          r5.z = log2(r5.z);
          r2.w = r5.z * r2.w;
          r2.w = exp2(r2.w);
          float3 brdf_spec_sp = r2.w * r5.y;
          if (brdf_use_ggx) {
            float brdf_NdotL_sp = saturate(brdf_rawNdotL_sp);
            float brdf_rough_sp = clamp(min(brdf_roughness, pow(2.0f / (brdf_gloss_sp + 2.0f), 0.25f)), 0.08f, 1.0f);
            float3 brdf_ggx_spec_sp = GGX_Specular(brdf_NdotH_sp, brdf_NdotV, brdf_NdotL_sp, brdf_VdotH_sp, brdf_rough_sp, brdf_F0);
            brdf_ggx_spec_sp *= MultiScatterCompensation(brdf_NdotV, brdf_NdotL_sp, brdf_rough_sp, brdf_F0);
            brdf_spec_sp = lerp(brdf_spec_sp,
                                SoftClampSpecular(brdf_ggx_spec_sp * (brdf_specAtten_sp * brdf_NdotL_sp), brdf_specular_peak),
                                brdf_specular_str);
          }
          r16.xyz = r19.xyz * brdf_spec_sp;
          r13.xyz = r16.xyz * r20.xxx + r13.xyz;
        }
      }
      r2.x = (int)r2.x + 1;
    }
    r2.xyw = r15.yzw * r14.www + r11.xyz;
    r3.xyz = r13.xyz * r14.www + r3.xyz;
  } else {
    r0.w = pt_point_loop_count;
    r10.xyzw = float4(0,0,0,0);
    while (true) {
      r1.y = cmp((uint)r10.w >= (uint)r0.w);
      if (r1.y != 0) break;
      r1.y = lightIndices_g[r1.x].pointLightIndices[r10.w];
      r11.x = dynamicLights_g[r1.y].pos.x;
      r11.y = dynamicLights_g[r1.y].pos.y;
      r11.z = dynamicLights_g[r1.y].pos.z;
      r11.xyz = r11.xyz + -r4.xyz;
      r5.y = dot(r11.xyz, r11.xyz);
      r5.z = sqrt(r5.y);
      r6.w = dynamicLights_g[r1.y].radiusInv;
      r5.z = r6.w * r5.z;
      r6.w = dynamicLights_g[r1.y].attenuation;
      r5.z = log2(abs(r5.z));
      r5.z = r6.w * r5.z;
      r5.z = exp2(r5.z);
      r5.z = 1 + -r5.z;
      r5.z = max(0, r5.z);
      r6.w = cmp(0 < r5.z);
      if (r6.w != 0) {
        r6.w = dynamicLights_g[r1.y].translucency;
        r5.y = rsqrt(r5.y);
        r11.xyz = r11.xyz * r5.yyy;
        r5.y = dot(r11.xyz, r8.xyw);
        float brdf_rawNdotL_pt_env = r5.y;
        r5.y = max(r6.w, r5.y);
        float3 brdf_H_pt_env = normalize(brdf_V + r11.xyz);
        float brdf_NdotH_pt_env = saturate(dot(brdf_H_pt_env, r8.xyw));
        float brdf_VdotH_pt_env = saturate(dot(brdf_V, brdf_H_pt_env));
        r11.x = dynamicLights_g[r1.y].color.x;
        r11.y = dynamicLights_g[r1.y].color.y;
        r11.z = dynamicLights_g[r1.y].color.z;
        // Extended Shadows cube shadow: it takes over this lamp's local contact term where it covers the lamp (M5.6b).
        // Zero diffuse attenuation or zero lamp colour leaves this lamp no diffuse and no specular light: skip the cube
        // filter for it, except in the Debug View that shows every matched slot.
        float extPointCoverage = 0.0;
        float extPointVis = 1.0;
        if (extPointActive && ((r5.y != 0.0 && any(r11.xyz != 0.0)) || shader_injection_data.ext_point_shadow_debug >= 0.5f)) {
          extPointVis = FalcomExtPointShadow(dynamicLights_g[r1.y].pos, r4.xyz, cortaoSurfaceN, (uint)(int)r1.y,
                                             extCubeRecordSlot_g, extPointRotation, extPointCameraDist, extPointDistanceFade,
                                             extCubeLights_g, extCubeDepth_g, samPoint_s, extCubeCmpSampler_g,
                                             extPointShadowDebug, extPointCoverage);
        }
        r11.xyz *= lerp(csLocalPointVis, 1.0, extPointCoverage) * extPointVis;
        r11.xyz = r11.xyz * r5.zzz;
        float3 brdf_vanilla_diffuse_pt_env = r11.xyz * r5.yyy;
        if (brdf_use_hammon) {
          brdf_vanilla_diffuse_pt_env *= lerp(float3(1,1,1),
              HammonDiffuseCorrection(saturate(brdf_rawNdotL_pt_env), brdf_NdotV, brdf_NdotH_pt_env, brdf_VdotH_pt_env, brdf_roughness),
              brdf_diffuse_str);
        }
        r10.xyz = brdf_vanilla_diffuse_pt_env + r10.xyz;
      }
      r10.w = (int)r10.w + 1;
    }
    r9.xyz = r10.xyz * r14.www + r9.xyz;
    r0.w = pt_spot_loop_count;
    r10.yw = localShadowResolutionInv_g * float2(1.25,-1.25);
    r10.xz = float2(0,0);
    r11.xyzw = float4(0,0,0,0);
    while (true) {
      r1.y = cmp((uint)r11.w >= (uint)r0.w);
      if (r1.y != 0) break;
      r1.y = lightIndices_g[r1.x].spotLightIndices[r11.w];
      r12.x = dynamicLights_g[r1.y].pos.x;
      r12.y = dynamicLights_g[r1.y].pos.y;
      r12.z = dynamicLights_g[r1.y].pos.z;
      r12.xyz = r12.xyz + -r4.xyz;
      r5.y = dot(r12.xyz, r12.xyz);
      r5.z = rsqrt(r5.y);
      r12.xyz = r12.xyz * r5.zzz;
      r13.x = dynamicLights_g[r1.y].vec.x;
      r13.y = dynamicLights_g[r1.y].vec.y;
      r13.z = dynamicLights_g[r1.y].vec.z;
      r13.w = dynamicLights_g[r1.y].spotAngleInv;
      r5.z = dot(r12.xyz, r13.xyz);
      r5.z = max(0, r5.z);
      r5.z = 1 + -r5.z;
      r5.z = r5.z * r13.w;
      r6.w = dynamicLights_g[r1.y].attenuationAngle;
      r5.z = log2(r5.z);
      r5.z = r6.w * r5.z;
      r5.z = exp2(r5.z);
      r5.z = 1 + -r5.z;
      r5.z = max(0, r5.z);
      r6.w = cmp(0 < r5.z);
      if (r6.w != 0) {
        r5.y = sqrt(r5.y);
        r6.w = dynamicLights_g[r1.y].radiusInv;
        r5.y = r6.w * r5.y;
        r6.w = dynamicLights_g[r1.y].attenuation;
        r5.y = log2(abs(r5.y));
        r5.y = r6.w * r5.y;
        r5.y = exp2(r5.y);
        r5.y = 1 + -r5.y;
        r5.y = max(0, r5.y);
        r5.y = r5.z * r5.y;
        r5.z = cmp(0 < r5.y);
        if (r5.z != 0) {
          r13.x = dynamicLights_g[r1.y].translucency;
          r13.y = dynamicLights_g[r1.y].shadowmapIndex;
          r5.z = cmp((int)r13.y != -1);
          if (r5.z != 0) {
            r19.xyzw = spotShadowMatrices_g[r13.y]._m00_m10_m20_m30;
            r21.xyzw = spotShadowMatrices_g[r13.y]._m01_m11_m21_m31;
            r23.xyzw = spotShadowMatrices_g[r13.y]._m02_m12_m22_m32;
            r24.xyzw = spotShadowMatrices_g[r13.y]._m03_m13_m23_m33;
            r14.x = dot(r4.xyzw, r19.xyzw);
            r14.y = dot(r4.xyzw, r21.xyzw);
            r14.z = dot(r4.xyzw, r23.xyzw);
            r5.z = dot(r4.xyzw, r24.xyzw);
            r19.xyz = r14.xyz / r5.zzz;
            r19.w = (uint)r13.y;
            r5.z = spotShadowMaps.SampleCmpLevelZero(SmplShadow_s, r19.xyw, r19.z).x;
            r14.xy = r19.xy + r10.yx;
            r14.z = r19.w;
            r6.w = spotShadowMaps.SampleCmpLevelZero(SmplShadow_s, r14.xyz, r19.z).x;
            r6.w = 0.200000003 * r6.w;
            r5.z = r5.z * 0.200000003 + r6.w;
            r14.xy = r19.xy + r10.wz;
            r6.w = spotShadowMaps.SampleCmpLevelZero(SmplShadow_s, r14.xyz, r19.z).x;
            r5.z = r6.w * 0.200000003 + r5.z;
            r14.xy = r19.xy + r10.xy;
            r6.w = spotShadowMaps.SampleCmpLevelZero(SmplShadow_s, r14.xyz, r19.z).x;
            r5.z = r6.w * 0.200000003 + r5.z;
            r14.xy = r19.xy + r10.zw;
            r6.w = spotShadowMaps.SampleCmpLevelZero(SmplShadow_s, r14.xyz, r19.z).x;
            r5.z = r6.w * 0.200000003 + r5.z;
            r5.y = r5.y * r5.z;
          }
          r5.z = dot(r12.xyz, r8.xyw);
          float brdf_rawNdotL_sp_env = r5.z;
          r5.z = max(r13.x, r5.z);
          float3 brdf_H_sp_env = normalize(brdf_V + r12.xyz);
          float brdf_NdotH_sp_env = saturate(dot(brdf_H_sp_env, r8.xyw));
          float brdf_VdotH_sp_env = saturate(dot(brdf_V, brdf_H_sp_env));
          r12.x = dynamicLights_g[r1.y].color.x;
          r12.y = dynamicLights_g[r1.y].color.y;
          r12.z = dynamicLights_g[r1.y].color.z;
          r12.xyz *= csLocalSpotVis;
          r12.xyz = r12.xyz * r5.yyy;
          float3 brdf_vanilla_diffuse_sp_env = r12.xyz * r5.zzz;
          if (brdf_use_hammon) {
            brdf_vanilla_diffuse_sp_env *= lerp(float3(1,1,1),
                HammonDiffuseCorrection(saturate(brdf_rawNdotL_sp_env), brdf_NdotV, brdf_NdotH_sp_env, brdf_VdotH_sp_env, brdf_roughness),
                brdf_diffuse_str);
          }
          r11.xyz = brdf_vanilla_diffuse_sp_env + r11.xyz;
        }
      }
      r11.w = (int)r11.w + 1;
    }
    r2.xyw = r11.xyz * r14.www + r9.xyz;
  }
  r3.xyz = r3.xyz * r9.www;
  r8.xyz = r22.xyz * r2.xyw + r3.xyz;
  r0.w = cmp(0 < r17.x);
  r1.x = dot(r0.xyz, float3(0.298999995,0.587000012,0.114));
  r1.x = r1.x + -r17.x;
  r1.x = max(0, r1.x);
  r1.x = r1.x / r17.x;
  r1.x = min(1, r1.x);
  r0.w = r0.w ? r1.x : 1;
  r1.x = r16.w * r5.w;
  r0.w = r1.x * r0.w;
  r1.x = -1 + r3.w;
  r1.x = r17.y * r1.x + 1;
  r3.w = r1.x * r0.w;
  r3.xyz = r0.xyz * r3.www + r8.xyz;
  r8.w = 0;
  r0.xyzw = r20.wwww ? r3.xyzw : r8.xyzw;
  r1.x = 1 + -r5.x;
  r1.x = r17.z * r1.x;
  r1.x = mapAOIntensity_g * r1.x;
  if (cortaoAmbientOnly) r1.x = 0.0;  // CORTAO M6c: AO already applied to the ambient term
  r2.xyw = r0.xyz * mapAOColor_g.xyz + -r0.xyz;
  r0.xyz = r1.xxx * r2.xyw + r0.xyz;
  r1.x = -fogNearDistance_g + -r1.w;
  r1.x = saturate(fogFadeRangeInv_g * r1.x);
  r1.x = 1 + -r1.x;
  r1.x = log2(r1.x);
  r1.x = fogExp_g * r1.x;
  r1.x = exp2(r1.x);
  r1.x = 1 + -r1.x;
  r1.y = -fogHeight_g + r4.y;
  r1.y = saturate(fogHeightRangeInv_g * r1.y);
  r1.x = r1.x * r1.y;
  r1.x = fogIntensity_g * r1.x;
  r1.y = (int)r1.z & 16;
  r2.x = -r2.z * 0.0322580636 + 1;
  r1.z = 1 + -r2.x;
  r2.y = r18.y * r1.z + r2.x;
  r18.w = 1;
  r1.yz = r1.yy ? r2.xy : r18.wy;
  r1.x = r1.x * r15.x;
  r1.x = r1.x * r1.y;
  const float giFogKeep = 1.0 - r1.x;
  r2.xyz = fogColor_g.xyz + -r0.xyz;
  r0.xyz = r1.xxx * r2.xyz + r0.xyz;
  r1.x = -r1.w / skyLutCameraFarClip_g;
  r1.x = -skyLutNearOverFarClip_g + r1.x;
  r1.y = -skyLutNearOverFarClip_g + 1;
  r6.z = r1.x / r1.y;
  r1.xyw = atmosphereInscatterLUT.SampleLevel(samLinear_s, r6.xyz, 0).xyz;
  r2.xyz = atmosphereExtinctionLUT.SampleLevel(samLinear_s, r6.xyz, 0).xyz;
  r0.xyz = r0.xyz * r2.xyz + r1.xyw;
  r1.xyw = r0.xyz * r7.www + r7.xyz;
  r1.z = combineAlpha_g * r1.z;
  r1.xyw = r1.xyw + -r0.xyz;
  o0.xyz = FalcomApplyShadowTerms(r1.zzz * r1.xyw + r0.xyz, v1.xy,
                                  csIsCharacter > 0.5, samPoint_s,
                                  contactShadowTex);
  // Probe ambient debug — character pixel path
  if (shader_injection_data.vbgi_cascade_debug > 0.5f) {
    float3 probeAmbient = lightProbe_g[0].xyz;
    o0.xyz = probeAmbient * 0.5;
    o0.w = 1;
    o1.xyzw = (uint4)(float4(0, 255, 0, 0) * saturate(0.1 * r0.w));  // native o1
    o2.y = min(0x0000ffff, (uint)(65.535 * r18.x));                  // native o2.y
    o2.x = 0;
      if (shader_injection_data.rtxdi_debug_view > 0.5f) o0.rgb = RtxdiDebugPixel((uint2)v0.xy, rtxdi_debug_consumer);
      return;
  }
  if (shader_injection_data.gtvbao_vbgi_bound > 0.5f) {
    o0.xyz += cachedVBGI * giFogKeep * r2.xyz * (1.0 - r1.z + r1.z * r7.w);
  }
  // SSR replacement debug views (read-only overrides, evaluated first).
  // Visualize SSR chain stages fullscreen on lit surfaces: 1 = ssr1 input scene
  // color, 2 = ssr1 march result, 3 = lighting SSR texture. Value 4 (lighting
  // color) and 0 mean no override here: fall through to the normal output and
  // the existing debug views below. For judging what each stage sees.
  float ssrReplacementDbg = shader_injection_data.dynCube_ssr_replacement_debug;
  if (ssrReplacementDbg > 0.5f && ssrReplacementDbg < 3.5f) {
    if (ssrReplacementDbg < 1.5f) {
      o0.xyz = colorTexture.SampleLevel(samPoint_s, v1.xy, 0).xyz;  // ssr1 input
    } else if (ssrReplacementDbg < 2.5f) {
      o0.xyz = ssrMarchTex.SampleLevel(SmplLinearClamp_s, v1.xy, 0).rgb;  // ssr1 march result
    } else {
      o0.xyz = texSSRMap_g.SampleLevel(SmplLinearClamp_s, v1.xy, 0).rgb;  // lighting SSR texture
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
  r0.y = saturate(0.100000001 * r0.w);
  r0.xzw = float3(255,255,255);
  r0.xyzw = float4(0,255,0,0) * r0.xyzw;
  o1.xyzw = (uint4)r0.xyzw;
  r0.x = 65.5350037 * r18.x;
  r0.x = (uint)r0.x;
  o2.y = min(0x0000ffff, (uint)r0.x);
  o0.w = 1;
  o2.x = 0;
  if (shader_injection_data.ext_point_shadow_debug > 0.5f) o0.rgb = FalcomExtPointShadowDebugColor(extPointShadowDebug);
  if (shader_injection_data.rtxdi_debug_view > 0.5f) o0.rgb = RtxdiDebugPixel((uint2)v0.xy, rtxdi_debug_consumer);
  return;
}
