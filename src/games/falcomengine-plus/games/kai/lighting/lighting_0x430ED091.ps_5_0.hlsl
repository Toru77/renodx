// Fixed by Gemini for DLS_0x430ED091.ps_5_0
// Based on assembly reconstruction

#ifndef OPT_FEAT_DEBUG_VIEWS
#define OPT_FEAT_DEBUG_VIEWS 1
#endif
#ifndef OPT_FEAT_WRV
#define OPT_FEAT_WRV 1
#endif
#ifndef OPT_FEAT_DYNCUBE
#define OPT_FEAT_DYNCUBE 1
#endif
#ifndef OPT_FEAT_VBGI
#define OPT_FEAT_VBGI 1
#endif
#ifndef OPT_FEAT_EXT_POINT_SHADOWS
#define OPT_FEAT_EXT_POINT_SHADOWS 1
#endif
#ifndef OPT_FEAT_CONTACT_SHADOWS
#define OPT_FEAT_CONTACT_SHADOWS 1
#endif
#ifndef OPT_FEAT_CORTAO_GTVBAO
#define OPT_FEAT_CORTAO_GTVBAO 1
#endif
#ifndef OPT_FEAT_CUSTOM_BRDF
#define OPT_FEAT_CUSTOM_BRDF 1
#endif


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
    float2 reserve;                // Offset:  132
    uint flag;                     // Offset:  140
};

struct OutlineShapeParam
{
    float4x4 mtx;                  // Offset:    0
    float4 color;                  // Offset:   64
    float2 gradation_size;         // Offset:   80
    float gradation_sharpness;     // Offset:   88
    uint type;                     // Offset:   92
    float radius;                  // Offset:   96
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
    float userParams[2];           // Offset:  104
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

struct LightProbeParam
{
    float4 pos;                    // Offset:    0
    float radius;                  // Offset:   16
    float radiusInv;               // Offset:   20
    float attenuation;             // Offset:   24
    float intensity;               // Offset:   28
    float4 sh[9];                  // Offset:   32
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
  float ldotvXZ_g : packoffset(c25.w);
  float3 lightDirection_g : packoffset(c26);
  float gameTime_g : packoffset(c26.w);
  float3 sceneShadowColor_g : packoffset(c27);
  float chrLightIntensity_g : packoffset(c27.w);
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
  float disableMapObjNearFade_g : packoffset(c32.w);
  float4x4 ditherMtx_g : packoffset(c33);
  float4 lightProbe_g[9] : packoffset(c37);
  float3 chrLightDir_g : packoffset(c46);
  float windForce_g : packoffset(c46.w);
  float4 mapColor_g : packoffset(c47);
  float4 clipPlane_g : packoffset(c48);
  float2 resolutionScaling_g : packoffset(c49);
  float2 shadowSplitDistance_g : packoffset(c49.z);
  float4x4 shadowMtx_g[3] : packoffset(c50);
  float shadowFadeNear_g : packoffset(c62);
  float shadowFadeRangeInv_g : packoffset(c62.y);
  float2 invShadowSize_g : packoffset(c62.z);
  float4 frustumPlanes_g[6] : packoffset(c63);
  float4x4 prevView_g : packoffset(c69);
  float4x4 prevViewInv_g : packoffset(c73);
  float4x4 prevProj_g : packoffset(c77);
  float4x4 prevProjInv_g : packoffset(c81);
  float4x4 prevViewProj_g : packoffset(c85);
  float4x4 prevViewProjInv_g : packoffset(c89);
  float2 motionJitterOffset_g : packoffset(c93);
  float2 curJitterOffset_g : packoffset(c93.z);
  float prevSceneTime_g : packoffset(c94);
  uint enableMotionVectors_g : packoffset(c94.y);
  float prevWindWaveTime_g : packoffset(c94.z);
  float padding : packoffset(c94.w);
}

cbuffer cb_local : register(b2)
{
  float fadeRangeInv_g : packoffset(c0);
  float density_g : packoffset(c0.y);
  float4 offsetsAndWeights[8] : packoffset(c1);
}

cbuffer cb_post_sky : register(b6)
{
  float3 incomingLight_g : packoffset(c0);
  uint isEnableSky_g : packoffset(c0.w);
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
  float cloudCoverage_g : packoffset(c9);
  float cloudThickness_g : packoffset(c9.y);
  uint cloudRaySteps_g : packoffset(c9.z);
  float cloudLightIntensity_g : packoffset(c9.w);
  float cloudDistance_g : packoffset(c10);
  float cloudFadeRangeInv_g : packoffset(c10.y);
  float cloudHeight_g : packoffset(c10.z);
  float cloudScale_g : packoffset(c10.w);
  float3 cloudColor_g : packoffset(c11);
}

cbuffer cb_deferred : register(b4)
{
  float3 mapAOColor_g : packoffset(c0);
  uint outlineShapeCount_g : packoffset(c0.w);
  float4 outlineShapeMaskUVParam_g : packoffset(c1);
  float ssgiShadowRatio_g : packoffset(c2);
}

SamplerState samPoint_s : register(s0);
SamplerState samLinear_s : register(s1);
SamplerState SmplMirror_s : register(s12);
SamplerState SmplCube_s : register(s14);
SamplerState SmplLinearClamp_s : register(s15);
SamplerComparisonState SmplShadow_s : register(s13);

Texture2D<float4> colorTexture : register(t0);
Texture2D<uint4> mrtTexture0 : register(t1);
Texture2D<uint4> mrtTexture1 : register(t2);
Texture2D<float> depthTexture : register(t3);
Texture2D<float4> ssaoTexture : register(t4);
StructuredBuffer<DeferredParam> deferredParams_g : register(t5);
StructuredBuffer<OutlineShapeParam> outlineShapes_g : register(t6);
Texture2D<float4> outlineShapeMask : register(t7);
Texture2D<float4> cloudsTexture : register(t8);
Texture2D<float4> ssgiTexture : register(t9);
Texture2D<uint4> charMaskTexture : register(t10);
StructuredBuffer<LightParam> dynamicLights_g : register(t11);
StructuredBuffer<LightIndexData> lightIndices_g : register(t12);
StructuredBuffer<LightProbeParam> localLightProbes_g : register(t13);
StructuredBuffer<float4x4> spotShadowMatrices_g : register(t14);
// t15 was the char pass's dedicated SSS shadow texture. The raymarch that
// produced it is gone; the slot is left declared-but-unused so the registers
// below keep the numbers the game binds them at.
Texture2D<float4> sssShadowTexture_unused : register(t15);
Texture2DArray<float4> shadowMaps : register(t16);
TextureCube<float4> texEnvMap_g : register(t17);
Texture2DArray<float4> spotShadowMaps : register(t18);
Texture3D<float4> atmosphereInscatterLUT : register(t19);
Texture3D<float4> atmosphereExtinctionLUT : register(t20);
Texture2D<float4> texMirror_g : register(t21);
Texture2D<uint> gtvbaoTexture : register(t22);
Texture2D<float4> gtvbaoVBGITexture : register(t23);
Texture2D<float4> cortaoBentTexture : register(t25);  // CORTAO bent normals (R8G8B8A8_SNORM: x occlusion, yzw view-space bent normal), M5
Texture3D<float2> isfast_noise : register(t24);
// Shared Dynamic Cubemap + SSR bindings (same slots as Sora 2nd; pushed unconditionally by the addon).
TextureCube<float4> dynCubeHistPosTex : register(t29);   // temporal history world pos (a = validity)
TextureCubeArray<float4> dynCubeProbeColorArray : register(t54);  // multi-probe captured colours (4 cubes / 24 slices)
TextureCubeArray<float4> dynCubeProbePosArray : register(t55);    // multi-probe captured world positions
StructuredBuffer<float4> dynCubeProbeOrigins : register(t56);     // xyz = probe origin WS, w = valid
TextureCube<float4> dynCubeVanillaTex : register(t30);   // vanilla reflection fallback
Texture2D<float4> dynCubeSSRTex : register(t31);         // blurred SSR (rgb = color, a = confidence)
Texture2D<float4> dynCubeSSRRawTex : register(t32);      // raw SSR result (debug views)
Texture2D<float4> contactShadowTex : register(t34);      // Contact Shadows term + diagnostics (rgba8_unorm)
// t35 carries the IS-FAST volume for the local-light contact march, so the
// march can jitter independently of the compute pass's own sample.
Texture3D<float2> csIsfastNoise : register(t35);
// t36 is the scene depth for the local-light march. The game binds its own depth
// at t3 and as Texture2D<float>; the shadow path takes its own binding to the
// same resource so the element type can be fixed in the shared helper (see
// shadows_common.hlsli).
Texture2D<float4> csDepthTex : register(t36);
// WRV M1: t51..t53 are verified unbound by the game's lighting draw; the add-on binds a debug image here while
// WRV Debug View is active. Off leaves this view unbound and wrv_debug_bound at 0.
Texture2D<float4> wrvDebugTex : register(t53);
// WRV M2: t51 is the fused diffuse GI (rgba16_float, depth size): .rgb is the GI and .a the share of the hemisphere the
// GI trace hit. Bound while wrv_gi_bound.
Texture2D<float4> wrvGiTex : register(t51);
// WRV M3.1: t52 is the resolved specular reflection (rgb radiance, a coverage). Bound while wrv_spec_bound.
Texture2D<float4> wrvSpecTex : register(t52);
// t40 is the local contact term (customshaders/shadows/contact_local.cs_5_0.hlsl; depth size): x point, z spot share of the lamp
// light the march blocks. Bound by DeployShadows while cs_contact_local_bound is set.
Texture2D<float4> csLocalContactTex : register(t40);

#include "../../../shared.h"
#include "../../../customshaders/shadows/shadows_common.hlsli"
#if OPT_FEAT_EXT_POINT_SHADOWS
#include "../../../customshaders/shadows/extended_point_shadows.hlsli"
#endif
#if OPT_FEAT_WRV
#include "../../../customshaders/wrv/wrv_character.hlsli"
#include "../../../customshaders/wrv/wrv_lighting.hlsli"
#endif
#if OPT_FEAT_EXT_POINT_SHADOWS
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
#endif
#if OPT_FEAT_CORTAO_GTVBAO
#include "../../../customshaders/cortao/cortao_specular_occlusion.hlsli"
#endif
#include "../../../reference/rendering.hlsl"
#if OPT_FEAT_CUSTOM_BRDF
#include "../../../reference/brdf.hlsli"
#endif
#if OPT_FEAT_DYNCUBE
#include "../../../customshaders/dyncube/dyncube_sample.hlsli"
#include "../../../customshaders/dyncube/dyncube_spatial.hlsli"
#include "../../../customshaders/dyncube/dyncube_resolve.hlsli"
#endif
// 3Dmigoto declarations
#define cmp -

#if OPT_FEAT_CORTAO_GTVBAO
float3 DecodeGTVBAOBentNormal(float2 packed_xy) {
  float2 bent_xy = packed_xy * 2.0 + float2(-1.0, -1.0);
  float bent_z = sqrt(saturate(1.0 - dot(bent_xy, bent_xy)));
  float3 bent = float3(bent_xy, bent_z);
  float len2 = dot(bent, bent);
  return len2 > 1e-5 ? bent * rsqrt(len2) : float3(0.0, 0.0, 1.0);
}

float3 GetMainLightDirectionViewToLight() {
  float3 light_dir_view;
  light_dir_view.x = dot(lightDirection_g.xyz, view_g._m00_m10_m20);
  light_dir_view.y = dot(lightDirection_g.xyz, view_g._m01_m11_m21);
  light_dir_view.z = dot(lightDirection_g.xyz, view_g._m02_m12_m22);
  float len2 = dot(light_dir_view, light_dir_view);
  if (len2 <= 1e-5) return float3(0.0, 0.0, -1.0);
  // lightDirection_g points from the light to the scene; invert to get direction TO light.
  return -light_dir_view * rsqrt(len2);
}

float ApplyGTVBAOBentVisibility(float ao_visibility, float2 bent_payload_xy) {
  float3 bent_normal = DecodeGTVBAOBentNormal(bent_payload_xy);
  float3 light_dir_to_light = GetMainLightDirectionViewToLight();

  float diffuse_strength = saturate(shader_injection_data.gtvbao_bent_diffuse_strength);
  float diffuse_softness = clamp(shader_injection_data.gtvbao_bent_diffuse_softness, 0.02, 0.35);
  float spec_strength = saturate(shader_injection_data.gtvbao_bent_specular_strength);
  float spec_proxy_roughness = saturate(shader_injection_data.gtvbao_bent_specular_proxy_roughness);
  float max_darkening = saturate(shader_injection_data.gtvbao_bent_max_darkening);

  float ao_clamped = saturate(ao_visibility);
  float cos_cone = 1.0 - ao_clamped;
  float cos_light = clamp(dot(bent_normal, light_dir_to_light), -1.0, 1.0);

  // Directional diffuse visibility (cosine-space cone test).
  float diffuse_vis = smoothstep(cos_cone - diffuse_softness, cos_cone + diffuse_softness, cos_light);
  // Conservative specular proxy visibility (reflection-aware path intentionally not used).
  float spec_threshold = lerp(cos_cone, -1.0, saturate(spec_proxy_roughness * spec_proxy_roughness));
  float spec_vis = smoothstep(spec_threshold - 0.1, spec_threshold + 0.1, cos_light);

  float bent_vis = lerp(1.0, diffuse_vis, diffuse_strength) * lerp(1.0, spec_vis, spec_strength);
  float bent_cap = lerp(1.0 - max_darkening, 1.0, saturate(bent_vis));
  return saturate(ao_visibility * bent_cap);
}
#if OPT_FEAT_DEBUG_VIEWS

uint2 GTVBAODebugPixelCoord(float2 uv, uint width, uint height) {
  width = max(width, 1u);
  height = max(height, 1u);
  float2 pixel_f = saturate(uv) * float2((float)width, (float)height);
  return min((uint2)pixel_f, uint2(width - 1u, height - 1u));
}

float4 GTVBAODebugLoad4(Texture2D<float4> texture_obj, float2 uv) {
  uint width, height;
  texture_obj.GetDimensions(width, height);
  uint2 pixel = GTVBAODebugPixelCoord(uv, width, height);
  return texture_obj.Load(int3(pixel, 0));
}

float GTVBAODebugLoad1(Texture2D<float> texture_obj, float2 uv) {
  uint width, height;
  texture_obj.GetDimensions(width, height);
  uint2 pixel = GTVBAODebugPixelCoord(uv, width, height);
  return texture_obj.Load(int3(pixel, 0));
}
#endif
#endif

float2 ISFASTShadowSampleOffset(
    float sample_index,
    float sample_count,
    float jitter_angle,
    float radius_scale,
    bool use_cosine_warp) {
  float sample_radius = sqrt(sample_index + 0.5) * radius_scale;
  float sample_angle = sample_index * 2.4000001 + jitter_angle;
  float sample_sin;
  float sample_cos;
  sincos(sample_angle, sample_sin, sample_cos);
  return float2(sample_cos, sample_sin) * sample_radius;
}

void main(
  float4 v0 : SV_Position0,
  float4 v1 : TEXCOORD0,
  out float4 o0 : SV_Target0,
  out uint4 o1 : SV_Target1)
{
  // Define registers used in assembly
  float4 r0,r1,r2,r3,r4,r5,r6,r7,r8,r9,r10,r11,r12,r13,r14,r15,r16,r17,r18,r19,r20,r21,r22,r23,r24,r25;
  uint4 bitmask, uiDest;
  float4 fDest;
  r21 = float4(0, 0, 0, 0);
  bool exp_fog_color_correction_enabled = shader_injection_data.fog_color_correction_enabled >= 0.5;
  float exp_fog_hue = clamp(shader_injection_data.fog_hue, 0.0, 2.0);
  float exp_fog_chrominance = clamp(shader_injection_data.fog_chrominance, 0.0, 2.0);
  float exp_fog_avg_brightness = clamp(shader_injection_data.fog_avg_brightness, 0.0, 2.0);
  float exp_fog_min_brightness = clamp(shader_injection_data.fog_min_brightness, -0.5, 1.0);
  float exp_fog_min_chroma_change = clamp(shader_injection_data.fog_min_chroma_change, 0.0, 4.0);
  float exp_fog_max_chroma_change = clamp(shader_injection_data.fog_max_chroma_change, 0.0, 8.0);
  exp_fog_max_chroma_change = max(exp_fog_max_chroma_change, exp_fog_min_chroma_change);
  float exp_fog_lightness_strength = clamp(shader_injection_data.fog_lightness_strength, 0.0, 2.0);
  float exp_fog_color_correction_strength = saturate(shader_injection_data.fog_color_correction_strength);

  r0.xyz = colorTexture.SampleLevel(samPoint_s, v1.xy, 0).xyz;
  mrtTexture1.GetDimensions(0, fDest.x, fDest.y, fDest.z);
  r1.xy = fDest.xy;
  r1.xy = v1.xy * r1.xy;
  r1.xy = (int2)r1.xy;
  r1.zw = float2(0,0);
  r1.xyzw = mrtTexture1.Load(r1.xyz).xyzw;

  // A missing t53 (nothing bound, or a failed debug-target allocation) must read as neutral, never as a black frame.
#if OPT_FEAT_WRV || OPT_FEAT_DEBUG_VIEWS
  uint wrvDebugWidth, wrvDebugHeight;
  wrvDebugTex.GetDimensions(wrvDebugWidth, wrvDebugHeight);
  const bool wrvDebugAvailable = wrvDebugWidth > 0u && wrvDebugHeight > 0u;
#endif
#if OPT_FEAT_DEBUG_VIEWS
  // WRV M1 debug view: replace the lighting output with the WRV image while the add-on has t53 bound.
  if (shader_injection_data.wrv_debug_bound > 0.5 && wrvDebugAvailable) {
    o0 = float4(wrvDebugTex.SampleLevel(samPoint_s, v1.xy, 0).rgb, 1.0);
    o1 = (uint4)r1;
    return;
  }
#endif

  r2.z = depthTexture.SampleLevel(samPoint_s, v1.xy, 0).x;
  r0.w = cmp(0 >= r2.z);
  if (r0.w != 0) {
    r3.xyzw = cloudsTexture.SampleLevel(samLinear_s, v1.xy, 0).xyzw;
    r3.xyz = r3.xyz + -r0.xyz;
    r3.xyz = r3.www * r3.xyz + r0.xyz;
    o0.xyz = skyBrightness_g * r3.xyz;
    o0.w = 1;
    o1.xyzw = r1.xyzw;
    return;
  }
  mrtTexture0.GetDimensions(0, fDest.x, fDest.y, fDest.z);
  r3.xy = fDest.xy;
  r3.xy = v1.xy * r3.xy;
  r3.xy = (int2)r3.xy;
  r3.zw = float2(0,0);
  uint4 mrt0_raw = mrtTexture0.Load(r3.xyz);
  const uint kFoliageMarkerBit = 0x8000u;
  uint mrt0z_marked = mrt0_raw.z;
  uint mrt0z_raw = mrt0z_marked & ~kFoliageMarkerBit;
#if OPT_FEAT_CORTAO_GTVBAO || OPT_FEAT_WRV || OPT_FEAT_DEBUG_VIEWS
  const uint GTVBAO_foliage_mask_method_ui =
      (uint)round(clamp(shader_injection_data.gtvbao_foliage_mask_method, 0.0, 2.0));
  uint4 foliage_mask_t10_raw = mrt0_raw;
  bool foliage_mask_t10_available = false;
  charMaskTexture.GetDimensions(0, fDest.x, fDest.y, fDest.z);
  if (fDest.x > 0.0 && fDest.y > 0.0) {
    const uint2 foliage_mask_size = (uint2)fDest.xy;
    const uint2 foliage_mask_coord = min((uint2)(v1.xy * fDest.xy), foliage_mask_size - uint2(1u, 1u));
    foliage_mask_t10_raw = charMaskTexture.Load(int3(foliage_mask_coord, 0));
    foliage_mask_t10_available = true;
  }
  // The G-buffer writes the marker only on foliage; an unmarked 2303/3327 is ordinary world geometry.
  const bool is_foliage_pixel_t1_sss =
      ((mrt0z_marked & kFoliageMarkerBit) != 0u) && ((mrt0z_raw == 2303u) || (mrt0z_raw == 3327u));
  const bool is_foliage_pixel_t1_broad = (mrt0z_marked & kFoliageMarkerBit) != 0u;

  const uint foliage_t10_z_marked = foliage_mask_t10_raw.z;
  const uint foliage_t10_z_raw = foliage_t10_z_marked & ~kFoliageMarkerBit;
  const bool is_foliage_pixel_t10_strict =
      ((foliage_t10_z_marked & kFoliageMarkerBit) != 0u)
      && ((foliage_t10_z_raw == 2303u) || (foliage_t10_z_raw == 3327u));
#endif
  r3.xy = mrt0_raw.xy;
  r3.z = mrt0z_raw;
  const bool is_character_pixel = ((mrt0z_raw >> 8u) & 1u) != 0u;
#if OPT_FEAT_CORTAO_GTVBAO || OPT_FEAT_WRV || OPT_FEAT_DEBUG_VIEWS
  // Method 0: SSS parity strict (t1), 1: legacy broad (t1), 2: strict t10.
  bool is_foliage_pixel = is_foliage_pixel_t1_sss;
  if (GTVBAO_foliage_mask_method_ui == 1u) {
    is_foliage_pixel = is_foliage_pixel_t1_broad;
  } else if (GTVBAO_foliage_mask_method_ui == 2u) {
    is_foliage_pixel = foliage_mask_t10_available && is_foliage_pixel_t10_strict;
  }
  const bool is_environment_pixel = !is_character_pixel && !is_foliage_pixel;
#endif
  float3 ssao_sample = ssaoTexture.SampleLevel(samLinear_s, v1.xy, 0).xyz;
#if OPT_FEAT_CORTAO_GTVBAO
  const bool GTVBAO_bound = shader_injection_data.gtvbao_dedicated_bound >= 0.5;
  const bool GTVBAO_force_neutral_x = shader_injection_data.gtvbao_force_neutral_x >= 0.5;
  const bool GTVBAO_bent_normals_enabled = shader_injection_data.gtvbao_bent_normals >= 0.5;
  const bool GTVBAO_debug_blackout = shader_injection_data.gtvbao_debug_blackout >= 0.5;
  const bool GTVBAO_ao_active_for_draw = shader_injection_data.gtvbao_ao_active_for_draw >= 0.5;
  const float GTVBAO_foliage_blend = saturate(shader_injection_data.gtvbao_foliage_ao_blend);
  float3 GTVBAO_sample = ssao_sample;
  if (GTVBAO_bound) {
    uint xw, xh;
    gtvbaoTexture.GetDimensions(xw, xh);
    uint xpacked = gtvbaoTexture.Load(int3(uint2(v1.xy * float2(xw, xh)), 0));
    GTVBAO_sample = float3(float(xpacked) / 255.0, 0.0, 0.0);
  }
  // CORTAO M9: character AO with the Ambient AO Strength, 1 - saturate((1 - ao) * s), before Char Mask. CORTAO in t22 only;
  // equals GTVBAO_sample.x otherwise (and at strength 1.0), so the default is bit-identical. Also read by debug mode 41.
  const float cortaoCharAo = (GTVBAO_bound && shader_injection_data.cortao_ambient_only > 0.5f && shader_injection_data.cortao_ambient_strength != 1.0f)
      ? 1.0 - saturate((1.0 - GTVBAO_sample.x) * shader_injection_data.cortao_ambient_strength) : GTVBAO_sample.x;
#endif
#if OPT_FEAT_CORTAO_GTVBAO
  float3 ao_sample = ssao_sample;
  if (GTVBAO_bound) {
    // GTVBAO policy: replace AO.X only. Preserve legacy AO.YZ for SSS/material compatibility.
    ao_sample.x = GTVBAO_sample.x;
    // Character GTVBAO control (Sora parity)
    if (is_character_pixel) {
      if (shader_injection_data.char_gtvbao_mode < 0.5f) {
        ao_sample.x = ssao_sample.x;  // Off: use vanilla SSAO for characters
      } else {
        float charMask = saturate(shader_injection_data.char_gtvbao_mask_strength);
        ao_sample.x = lerp(cortaoCharAo, ssao_sample.x, charMask);  // CORTAO M9
        // Kai character shading reads AO .y (engine character AO), not .x: apply GTVBAO there too (Sora parity: mask 1 = none).
        ao_sample.y *= lerp(cortaoCharAo, 1.0, charMask);  // CORTAO M9
      }
    }
    if (GTVBAO_bent_normals_enabled && is_environment_pixel) {
      ao_sample.x = ApplyGTVBAOBentVisibility(ao_sample.x, GTVBAO_sample.yz);
    }
  } else if (GTVBAO_force_neutral_x) {
    ao_sample.x = 1.0;
  }
#else
  float3 ao_sample = ssao_sample;
#endif
  // The character pass writes the ENGINE's own screen-space character shadow into
  // the AO target's .z channel (games/kai/charlighting/char_0x445A1838: o0.z == r2.y).
  // This is the only consumer of that channel, and it is what makes the "Vanilla
  // Character Shadowing" setting do anything -- deleting it as part of the SSS
  // removal left the toggle wired to a value nothing read.
  //
  // It is deliberately NOT the retired SSS raymarch: that one was driven by the
  // EnvSSS settings and wrote here only when those were on. This is the vanilla
  // march, gated by char_shadow_mode alone. sss_dedicated_bound is gone, so there
  // is no second source to select between and no t15 read.
  float char_shadow_sample = 1.0;
  if (shader_injection_data.char_shadow_mode >= 0.5f) {
    char_shadow_sample = saturate(ssao_sample.z);
  }
#if OPT_FEAT_CORTAO_GTVBAO
  if (GTVBAO_ao_active_for_draw && is_foliage_pixel) {
    ao_sample.x = lerp(1.0, ao_sample.x, GTVBAO_foliage_blend);
  }
#endif
  // Character pixels carry the engine shadow in .z, so the AO the lighting stage
  // reads has to be gated by it too. Environment pixels write 1.0 there and are
  // unaffected, which is why this needs no is_character_pixel test.
  ao_sample.y = ao_sample.y * char_shadow_sample;
  r4.xyz = ao_sample;
#if OPT_FEAT_WRV
  // WRV M2 macro AO: t53 carries denoised AO (r) and sky visibility (g) while wrv_ao_bound is set and no debug view owns
  // t53. Hybrid Macro only lowers the existing AO (min, never a second multiply); Unified replaces it. Environment only
  // (M2.7d): characters take their own macro and micro amounts through wrv_char_ao instead of the .y half-strength write.
  if (shader_injection_data.wrv_ao_bound > 0.5f && shader_injection_data.wrv_debug_bound < 0.5f
      && shader_injection_data.wrv_ao_mode > 0.5f && wrvDebugAvailable) {
    if (is_character_pixel) {
      // M2.7d: a character pixel that stays on this main path (mrt0.z bit 11, the same word the early-return test uses)
      // takes the character term through r4.x, which the character AO tint and the character GI gate read.
      if (shader_injection_data.wrv_char_ao > 0.5f && ((mrt0z_raw >> 8u) & 8u) != 0u) {
        r4.x = min(r4.x, saturate(wrvDebugTex.SampleLevel(samPoint_s, v1.xy, 0).r));
      }
    } else {
      const float2 wrvAoSky = wrvDebugTex.SampleLevel(samPoint_s, v1.xy, 0).rg;
      const float wrvAo = WrvMacroAoFactor(wrvAoSky, is_foliage_pixel);
      if (shader_injection_data.wrv_ao_mode > 1.5f) {
        r4.x = wrvAo;
        r4.y = lerp(1.0, wrvAo, 0.5);
      } else {
        r4.x = min(r4.x, wrvAo);
        r4.y = lerp(r4.y, min(r4.y, wrvAo), 0.5);
      }
    }
  }
#endif
  // CORTAO Ambient Only (M6c), declared here for the M6d AO Target view.
#if OPT_FEAT_CORTAO_GTVBAO
  const bool cortaoAmbientOnly = shader_injection_data.cortao_ambient_only > 0.5f && shader_injection_data.gtvbao_dedicated_bound > 0.5f
                                 && !is_character_pixel;
#endif
#if OPT_FEAT_DEBUG_VIEWS && OPT_FEAT_CORTAO_GTVBAO
  uint GTVBAO_debug_mode_ui = (uint)round(max(shader_injection_data.gtvbao_debug_mode, 0.0));
  const bool run_GTVBAO_debug = !GTVBAO_force_neutral_x
      && GTVBAO_debug_mode_ui > 0u
      && (GTVBAO_bound || GTVBAO_debug_mode_ui >= 10u || GTVBAO_debug_blackout)
      && ((GTVBAO_debug_mode_ui != 41u && GTVBAO_debug_mode_ui != 42u && GTVBAO_debug_mode_ui != 43u && GTVBAO_debug_mode_ui != 44u) || is_character_pixel);  // CORTAO M7/M8: Specular Occlusion and Shadow Fill AO pixels also continue to the ambient add
  if (run_GTVBAO_debug) {
    if (GTVBAO_debug_blackout && GTVBAO_debug_mode_ui <= 9u) {
      o0 = float4(0.0, 0.0, 0.0, 1.0);
      o1 = r1;
      return;
    }
    // Characters are not masked out for the MRT normal diagnostics: the whole
    // question is whether a given pixel has a G-buffer normal at all, and
    // characters are forward-shaded so they typically never get one. Blacking
    // them out here would hide exactly the case worth inspecting.
    if (is_character_pixel && (GTVBAO_debug_mode_ui == 41u || GTVBAO_debug_mode_ui == 44u)) {
      // CORTAO Ambient AO (M9): characters show the character AO value with the Ambient AO Strength (before Char Mask).
      o0 = float4(saturate(cortaoCharAo).xxx, 1.0);
      o1 = r1;
      return;
    }
    if (is_character_pixel && GTVBAO_debug_mode_ui != 1u && !(GTVBAO_debug_mode_ui >= 22u && GTVBAO_debug_mode_ui <= 38u)) {
      o0 = float4(0.0, 0.0, 0.0, 1.0);
      o1 = r1;
      return;
    }
    float3 ssao_debug_sample = ssao_sample;
    float3 GTVBAO_debug_source = GTVBAO_sample;
    float depth_raw = saturate(r2.z);
    if (GTVBAO_debug_mode_ui <= 9u) {
      ssao_debug_sample = GTVBAODebugLoad4(ssaoTexture, v1.xy).xyz;
      GTVBAO_debug_source = GTVBAO_bound ? GTVBAO_sample : ssao_debug_sample;
      depth_raw = saturate(GTVBAODebugLoad1(depthTexture, v1.xy));
    }

    const bool GTVBAO_effective_character_masked = GTVBAO_bound && !is_character_pixel;
    float3 GTVBAO_debug_sample = GTVBAO_effective_character_masked ? GTVBAO_debug_source : ssao_debug_sample;
    if (GTVBAO_ao_active_for_draw && is_foliage_pixel) {
      GTVBAO_debug_sample.x = lerp(1.0, GTVBAO_debug_sample.x, GTVBAO_foliage_blend);
    }
    float3 ao_debug_sample = is_character_pixel ? ssao_debug_sample : ao_sample;
    float GTVBAO_ao = saturate(GTVBAO_debug_sample.x);
    float vanilla_ao = saturate(ssao_debug_sample.x);
    float ao_delta = GTVBAO_ao - vanilla_ao;
    float ao_delta_mag = saturate(abs(ao_delta) * 8.0);
    float3 ao_delta_color = (ao_delta >= 0.0)
        ? float3(ao_delta_mag, ao_delta_mag * 0.2, 0.0)
        : float3(0.0, ao_delta_mag * 0.3, ao_delta_mag);
    float depth_edge = saturate(length(float2(ddx(depth_raw), ddy(depth_raw))) * 800.0);
    uint2 mrt_packed_xy = (uint2)r3.xy;
    float2 mrt_encoded = mrt_packed_xy * float2(3.05180438e-05, 3.05180438e-05) + float2(-1.0, -1.0);
    float mrt_angle = 3.14159274 * mrt_encoded.x;
    float mrt_sin;
    float mrt_cos;
    sincos(mrt_angle, mrt_sin, mrt_cos);
    float mrt_ring = sqrt(saturate(1.0 - mrt_encoded.y * mrt_encoded.y));
    float3 mrt_normal_as_is = float3(mrt_cos * mrt_ring, mrt_sin * mrt_ring, mrt_encoded.y);
    float mrt_as_is_len2 = max(dot(mrt_normal_as_is, mrt_normal_as_is), 1e-5);
    mrt_normal_as_is *= rsqrt(mrt_as_is_len2);
    float3 mrt_normal_view = mul((float3x3)view_g, mrt_normal_as_is);
    float mrt_view_len2 = max(dot(mrt_normal_view, mrt_normal_view), 1e-5);
    mrt_normal_view *= rsqrt(mrt_view_len2);
    const bool mrt_use_transform = shader_injection_data.gtvbao_normal_input_mode >= 0.5;
    float3 selected_mrt_normal = mrt_use_transform ? mrt_normal_view : mrt_normal_as_is;
    float selected_normal_length = sqrt(max(dot(selected_mrt_normal, selected_mrt_normal), 0.0));
    float reconstructed_z = sqrt(saturate(1.0 - dot(mrt_normal_as_is.xy, mrt_normal_as_is.xy)));
    const bool mrt_source_valid = shader_injection_data.gtvbao_mrt_normal_valid >= 0.5;
    bool env_pixel = is_environment_pixel;

    float3 debug_color = GTVBAO_ao.xxx;
    if (GTVBAO_debug_mode_ui == 1u) {
      debug_color = is_character_pixel ? saturate(ao_sample.y).xxx : GTVBAO_ao.xxx;
    } else if (GTVBAO_debug_mode_ui == 2u) {
      debug_color = vanilla_ao.xxx;
    } else if (GTVBAO_debug_mode_ui == 3u) {
      debug_color = ao_delta_color;
    } else if (GTVBAO_debug_mode_ui == 4u) {
      debug_color = saturate(GTVBAO_debug_sample);
    } else if (GTVBAO_debug_mode_ui == 5u) {
      debug_color = float3(0.0, saturate(ssao_debug_sample.y), saturate(ssao_debug_sample.z));
    } else if (GTVBAO_debug_mode_ui == 6u) {
      debug_color = depth_raw.xxx;
    } else if (GTVBAO_debug_mode_ui == 7u) {
      debug_color = depth_edge.xxx;
    } else if (GTVBAO_debug_mode_ui == 8u) {
      // Was the SSS shadow channel. Now shows the Contact Shadow term, which is
      // what replaced it: white = lit, black = occluded, and it is the view to
      // check first when the light direction or the ray reach looks wrong.
      debug_color = (shader_injection_data.cs_contact_dedicated_bound >= 0.5)
          ? contactShadowTex.SampleLevel(samPoint_s, v1.xy, 0).xxx
          : float3(1.0, 1.0, 1.0);
    } else if (GTVBAO_debug_mode_ui == 9u) {
      debug_color = float3(0.0, saturate(ao_sample.y), saturate(ao_sample.z));
    } else if (GTVBAO_debug_mode_ui == 10u) {
      debug_color = float3(mrt_normal_as_is.x * 0.5 + 0.5, mrt_normal_as_is.y * 0.5 + 0.5, 0.5);
    } else if (GTVBAO_debug_mode_ui == 11u) {
      debug_color = float3(mrt_normal_as_is.z * 0.5 + 0.5, reconstructed_z, 0.0);
    } else if (GTVBAO_debug_mode_ui == 12u) {
      debug_color = saturate(selected_mrt_normal * 0.5 + 0.5);
    } else if (GTVBAO_debug_mode_ui == 13u) {
      debug_color = saturate(selected_normal_length).xxx;
    } else if (GTVBAO_debug_mode_ui == 14u) {
      if (!GTVBAO_bound || !mrt_source_valid) {
        debug_color = float3(0.0, 0.0, 1.0);
      } else if (mrt_use_transform) {
        debug_color = float3(0.0, 1.0, 0.0);
      } else {
        debug_color = float3(1.0, 0.0, 0.0);
      }
    } else if (GTVBAO_debug_mode_ui == 15u) {
      debug_color = float3(
          is_character_pixel ? 1.0 : 0.0,
          is_foliage_pixel ? 1.0 : 0.0,
          env_pixel ? 1.0 : 0.0);
    } else if (GTVBAO_debug_mode_ui == 16u) {
      if (!GTVBAO_bound) {
        debug_color = float3(0.0, 0.0, 1.0);
      } else if (mrt_source_valid) {
        debug_color = float3(1.0, 1.0, 1.0);
      } else {
        debug_color = float3(0.0, 1.0, 1.0);
      }
    } else if (GTVBAO_debug_mode_ui == 17u) {
      debug_color = float3(GTVBAO_ao, vanilla_ao, ao_delta_mag);
    } else if (GTVBAO_debug_mode_ui == 18u) {
      debug_color = saturate(ao_debug_sample);
    } else if (GTVBAO_debug_mode_ui == 19u) {
      float ao_effective = saturate(max(ao_debug_sample.x, ao_debug_sample.y));
      debug_color = ao_effective.xxx;
    } else if (GTVBAO_debug_mode_ui == 20u) {
      const bool foliage_gate_active = GTVBAO_ao_active_for_draw && is_foliage_pixel;
      if (!GTVBAO_ao_active_for_draw) {
        debug_color = float3(0.0, 0.0, 1.0);
      } else if (foliage_gate_active) {
        debug_color = float3(0.0, 1.0, 0.0);
      } else if (is_foliage_pixel) {
        debug_color = float3(1.0, 1.0, 0.0);
      } else {
        debug_color = float3(0.2, 0.0, 0.0);
      }
    } else if (GTVBAO_debug_mode_ui == 21u) {
      // RGB method compare:
      //   R = legacy broad (t1), G = SSS parity strict (t1), B = strict t10 (0.5 if unavailable)
      float t10_debug = foliage_mask_t10_available ? (is_foliage_pixel_t10_strict ? 1.0 : 0.0) : 0.5;
      debug_color = float3(
          is_foliage_pixel_t1_broad ? 1.0 : 0.0,
          is_foliage_pixel_t1_sss ? 1.0 : 0.0,
          t10_debug);
    } else if (GTVBAO_debug_mode_ui == 40u) {
      // CORTAO AO Target (M6d): green = ambient term only (Ambient Only), grey = whole lit colour (game path).
      // Character pixels are blacked out above: their AO path is unchanged.
      debug_color = cortaoAmbientOnly ? float3(0.0, r4.x, 0.0) : r4.xxx;
    } else if (GTVBAO_debug_mode_ui >= 22u && GTVBAO_debug_mode_ui <= 38u) {
      // ── MRT normal / horizon diagnostics (22-29) ──
      // The compute pass wrote these into its debug UAV, which the host pushed
      // to t23 (see the debug_replace branch of the t23 push). Reading them
      // here instead of recomputing means the picture is the ground truth:
      // same mrtNormalTexture binding, same DecodeFalcomMrtNormal, same
      // TransformNormalToView the AO actually used. Recomputing here with this
      // shader's own transform is what made the earlier 10-21 views useless
      // for diagnosing the GTVBAO path.
      //   22 = raw packed MRT0 .xy   (black => G-buffer never wrote it)
      //   23 = decoded world normal  (black => zeroed/cleared texel)
      //   24 = view normal in GTVBAO space
      //   25 = R=NdotV  G=MRT normal used  B=foliage
      //   26-29 = horizon terms (see GTVBAO.hlsli)
      //
      // If the host did not push the debug texture this frame, t23 still holds
      // whatever was there before and the view would silently show stale
      // content -- which is exactly how the first attempt looked (uniform
      // white / uniform blue). Flag it magenta so that failure is loud.
      if (shader_injection_data.gtvbao_mrt_normal_debug < 0.5) {
        debug_color = float3(1.0, 0.0, 1.0);
      } else {
        debug_color = gtvbaoVBGITexture.SampleLevel(samLinear_s, v1.zw, 0).xyz;
      }
    }

    o0 = float4(debug_color, 1.0);
    o1 = r1;
    return;
  }
#endif
  r0.w = (uint)r3.z >> 8;
  // mrt0z_raw/is_foliage_pixel are decoded above and reused below.
#if OPT_FEAT_DEBUG_VIEWS
  float3 foliage_debug_ssao = ssao_sample;            // debug: full ssaoTexture sample
  float foliage_debug_mrt0z = r3.z;                   // debug: raw mrtTexture0.z value
#endif
  r3.xy = (uint2)r3.xy;
  r5.zw = r3.xy * float2(3.05180438e-05,3.05180438e-05) + float2(-1,-1);
  r3.x = 3.14159274 * r5.z;
  sincos(r3.x, r3.x, r6.x);
  r3.y = r5.w * r5.w;
  r3.w = -r5.w * r5.w + 1;
  r3.w = sqrt(r3.w);
  r5.x = r6.x * r3.w;
  r5.y = r3.x * r3.w;
#if OPT_FEAT_VBGI
  // ── GTVBGI (M7.7): denoised GI (t23, depth size) x the G-buffer colour x Intensity, as the Sora lighting shaders. ──
  r24.xyzw = float4(0, 0, 0, 0);
  if (shader_injection_data.gtvbao_vbgi_bound >= 0.5) {
    r24.xyz = gtvbaoVBGITexture.SampleLevel(samPoint_s, v1.xy, 0).rgb * r0.xyz * shader_injection_data.vbgi_intensity;
    r24.w = saturate(dot(r24.xyz, float3(0.333, 0.333, 0.333)));
  }
  // Character pixels: plain add scaled by GTVBGI Character Mask Strength; the Character SSGI composite keeps the Falcom SSGI.
  const float vbgi_char_mask = 1.0 - saturate(shader_injection_data.char_gtvbgi_mask_strength);
  const float vbgi_plain_scale = is_character_pixel ? vbgi_char_mask : 1.0;
#endif
#if OPT_FEAT_EXT_POINT_SHADOWS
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
#endif
  r3.x = (int)r0.w & 8;
  if (r3.x == 0) {
#if OPT_FEAT_EXT_POINT_SHADOWS
    if (is_character_pixel && shader_injection_data.ext_point_shadow_bound > 0.5f
        && shader_injection_data.ext_char_point_shadow > 0.5f) {
      const float4 extCharClip = float4(v1.zw * float2(2, -2) + float2(-1, 1), r2.z, 1);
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
                                         dot(view_g._m02_m12_m22_m32, extCharPosition), extCharPosition.xyz, mrt0_raw.xy,
                                         chrLightIntensity_g * lightColor_g, max(lightProbe_g[0].xyz, 0.0), r2.z,
                                         extCharNeighborDepths, v1.zw, invVPSize_g, extCubeRecordSlot_g,
                                         extCubeLights_g, extCubeDepth_g, samPoint_s, extCubeCmpSampler_g, extPointShadowDebug, true);
    }
#endif
    r6.y = (uint)r1.y >> 8;
    r6.x = r1.y;
    r3.xw = (int2)r6.xy & int2(255,255);
    r3.xw = (uint2)r3.xw;
    r6.x = 0.00392156886;
    r6.y = r0.y;
    r6.xy = r6.xy * r3.xw;
    if (1 == 0) r3.x = 0; else if (1+8 < 32) {     r3.x = (uint)r3.z << (32-(1 + 8));
    r3.x = (uint)r3.x >> (32-1);    } else r3.x = (uint)r3.z >> 8;
    if (r3.x != 0) {
      r3.x = (int)r1.z & 255;
      r3.x = (uint)r3.x;
      r6.z = r3.x * r0.z;
      r7.x = r0.x;
      r7.yz = float2(0.00392156886,0.00392156886);
      r8.xyz = r7.xyz * r6.xyz;
      // Was r4.y * sss_shadow_sample. r4.y is the AO .y channel, already gated by
      // the engine character shadow at the ao_sample site, so this is the same
      // product and must not multiply by the shadow a second time.
      r3.x = r4.y;
      r4.yzw = -r7.xyz * r6.xyz + r0.xyz;
      r4.yzw = r3.xxx * r4.yzw + r8.xyz;
      r3.x = (int)r0.w & 4;
      if (r3.x == 0) {
        r2.xy = v1.xy * float2(2,-2) + float2(-1,1);
        r2.w = 1;
        r3.x = dot(r2.xyzw, projInv_g._m02_m12_m22_m32);
        r3.w = dot(r2.xyzw, projInv_g._m03_m13_m23_m33);
        r3.x = r3.x / r3.w;
        r3.w = saturate(-0.5 * r3.x);
        r3.w = r3.w * 0.00899999961 + 0.00100000005;
        r6.yz = offsetsAndWeights[0].xy + v1.xy;
        r7.z = depthTexture.SampleLevel(samLinear_s, r6.yz, 0).x;
        r7.xy = r6.yz * float2(2,-2) + float2(-1,1);
        r7.w = 1;
        r5.z = dot(r7.xyzw, projInv_g._m02_m12_m22_m32);
        r6.y = dot(r7.xyzw, projInv_g._m03_m13_m23_m33);
        r5.z = r5.z / r6.y;
        r5.z = -r5.z + r3.x;
        r5.z = cmp(r5.z >= r3.w);
        r5.z = r5.z ? 1.000000 : 0;
        r6.yz = offsetsAndWeights[1].xy + v1.xy;
        r7.z = depthTexture.SampleLevel(samLinear_s, r6.yz, 0).x;
        r7.xy = r6.yz * float2(2,-2) + float2(-1,1);
        r7.w = 1;
        r6.y = dot(r7.xyzw, projInv_g._m02_m12_m22_m32);
        r6.z = dot(r7.xyzw, projInv_g._m03_m13_m23_m33);
        r6.y = r6.y / r6.z;
        r6.y = -r6.y + r3.x;
        r6.y = cmp(r6.y >= r3.w);
        r6.y = r6.y ? 1.000000 : 0;
        r6.y = offsetsAndWeights[1].z * r6.y;
        r5.z = r5.z * offsetsAndWeights[0].z + r6.y;
        r6.yz = offsetsAndWeights[2].xy + v1.xy;
        r7.z = depthTexture.SampleLevel(samLinear_s, r6.yz, 0).x;
        r7.xy = r6.yz * float2(2,-2) + float2(-1,1);
        r7.w = 1;
        r6.y = dot(r7.xyzw, projInv_g._m02_m12_m22_m32);
        r6.z = dot(r7.xyzw, projInv_g._m03_m13_m23_m33);
        r6.y = r6.y / r6.z;
        r6.y = -r6.y + r3.x;
        r6.y = cmp(r6.y >= r3.w);
        r6.y = r6.y ? 1.000000 : 0;
        r5.z = r6.y * offsetsAndWeights[2].z + r5.z;
        r6.yz = offsetsAndWeights[3].xy + v1.xy;
        r7.z = depthTexture.SampleLevel(samLinear_s, r6.yz, 0).x;
        r7.xy = r6.yz * float2(2,-2) + float2(-1,1);
        r7.w = 1;
        r6.y = dot(r7.xyzw, projInv_g._m02_m12_m22_m32);
        r6.z = dot(r7.xyzw, projInv_g._m03_m13_m23_m33);
        r6.y = r6.y / r6.z;
        r6.y = -r6.y + r3.x;
        r6.y = cmp(r6.y >= r3.w);
        r6.y = r6.y ? 1.000000 : 0;
        r5.z = r6.y * offsetsAndWeights[3].z + r5.z;
        r6.yz = offsetsAndWeights[4].xy + v1.xy;
        r7.z = depthTexture.SampleLevel(samLinear_s, r6.yz, 0).x;
        r7.xy = r6.yz * float2(2,-2) + float2(-1,1);
        r7.w = 1;
        r6.y = dot(r7.xyzw, projInv_g._m02_m12_m22_m32);
        r6.z = dot(r7.xyzw, projInv_g._m03_m13_m23_m33);
        r6.y = r6.y / r6.z;
        r6.y = -r6.y + r3.x;
        r6.y = cmp(r6.y >= r3.w);
        r6.y = r6.y ? 1.000000 : 0;
        r5.z = r6.y * offsetsAndWeights[4].z + r5.z;
        r6.yz = offsetsAndWeights[5].xy + v1.xy;
        r7.z = depthTexture.SampleLevel(samLinear_s, r6.yz, 0).x;
        r7.xy = r6.yz * float2(2,-2) + float2(-1,1);
        r7.w = 1;
        r6.y = dot(r7.xyzw, projInv_g._m02_m12_m22_m32);
        r6.z = dot(r7.xyzw, projInv_g._m03_m13_m23_m33);
        r6.y = r6.y / r6.z;
        r6.y = -r6.y + r3.x;
        r6.y = cmp(r6.y >= r3.w);
        r6.y = r6.y ? 1.000000 : 0;
        r5.z = r6.y * offsetsAndWeights[5].z + r5.z;
        r6.yz = offsetsAndWeights[6].xy + v1.xy;
        r7.z = depthTexture.SampleLevel(samLinear_s, r6.yz, 0).x;
        r7.xy = r6.yz * float2(2,-2) + float2(-1,1);
        r7.w = 1;
        r6.y = dot(r7.xyzw, projInv_g._m02_m12_m22_m32);
        r6.z = dot(r7.xyzw, projInv_g._m03_m13_m23_m33);
        r6.y = r6.y / r6.z;
        r6.y = -r6.y + r3.x;
        r6.y = cmp(r6.y >= r3.w);
        r6.y = r6.y ? 1.000000 : 0;
        r5.z = r6.y * offsetsAndWeights[6].z + r5.z;
        r6.yz = offsetsAndWeights[7].xy + v1.xy;
        r7.z = depthTexture.SampleLevel(samLinear_s, r6.yz, 0).x;
        r7.xy = r6.yz * float2(2,-2) + float2(-1,1);
        r7.w = 1;
        r6.y = dot(r7.xyzw, projInv_g._m02_m12_m22_m32);
        r6.z = dot(r7.xyzw, projInv_g._m03_m13_m23_m33);
        r6.y = r6.y / r6.z;
        r6.y = -r6.y + r3.x;
        r3.w = cmp(r6.y >= r3.w);
        r3.w = r3.w ? 1.000000 : 0;
        r3.w = r3.w * offsetsAndWeights[7].z + r5.z;
        r7.yzw = (uint3)r1.xxx >> int3(4,8,12);
        r7.x = r1.x;
        r7.xyzw = (int4)r7.xyzw & int4(15,15,15,15);
        r7.xyzw = (uint4)r7.xyzw;
        r5.z = 0.0666666701 * r7.w;
        r6.y = cmp(0 < r7.w);
        r3.w = r3.w * r3.w;
        r3.w = r3.w * r5.z;
        r3.w = density_g * r3.w;
        r3.x = fadeRangeInv_g * -r3.x;
        r3.xw = min(float2(1,1), r3.xw);
        r3.x = 1 + -r3.x;
        r3.x = r3.w * r3.x;
        r8.x = dot(lightDirection_g.xyz, view_g._m00_m10_m20);
        r8.y = dot(lightDirection_g.xyz, view_g._m01_m11_m21);
        r3.w = dot(r8.xy, r8.xy);
        r3.w = rsqrt(r3.w);
        r6.zw = r8.xy * r3.ww;
        r8.x = dot(r5.xyw, view_g._m00_m10_m20);
        r8.y = dot(r5.xyw, view_g._m01_m11_m21);
        r8.z = dot(r5.xyw, view_g._m02_m12_m22);
        r3.w = dot(r8.xyz, r8.xyz);
        r3.w = rsqrt(r3.w);
        r8.xy = r8.xy * r3.ww;
        r3.w = dot(r8.xy, r6.zw);
        r3.w = r3.w * 0.5 + 0.5;
        r3.w = log2(abs(r3.w));
        r3.w = 0.400000006 * r3.w;
        r3.w = exp2(r3.w);
        r3.x = r3.x * r3.w;
        r7.xyz = r7.xyz * float3(0.0666666701,0.0666666701,0.0666666701) + -r4.yzw;
        r7.xyz = r3.xxx * r7.xyz + r4.yzw;
        r4.yzw = r6.yyy ? r7.xyz : r4.yzw;
      }
    } else {
      r3.x = 1 + -r4.x;
      r3.x = r6.x * r3.x;
      r6.xyz = r0.xyz * mapAOColor_g.xyz + -r0.xyz;
      r4.yzw = r3.xxx * r6.xyz + r0.xyz;
    }

#if OPT_FEAT_VBGI
    // --- In-Shader Character SSGI Composite (early-return path) ---
    // Characters (bit 8 set) exit here and never reach the main composite block,
    // so we must apply SSGI and debug views before this early return.
    {
      bool er_is_char = ((mrt0z_raw >> 8u) & 1u) != 0u;
      bool er_gi_on = shader_injection_data.char_gi_enabled >= 0.5;
#if OPT_FEAT_DEBUG_VIEWS
      uint er_dbg = (uint)(max(shader_injection_data.char_gi_debug_mode, 0.0) + 0.5);
#endif

      if (er_gi_on && er_is_char) {
        // Sample & process SSGI (not yet sampled in early-return path)
        float4 er_ssgi = ssgiTexture.SampleLevel(samLinear_s, v1.zw, 0);

        static const float3 ER_LUMA = float3(0.299, 0.587, 0.114);
        float er_ao = saturate(r4.x);
        float er_ao_f = lerp(1.0, er_ao, saturate(shader_injection_data.char_gi_ao_influence));
        float er_rej = pow(saturate(er_ao_f), max(shader_injection_data.char_gi_reject_strength, 0.0));
        float er_sl = dot(r4.yzw, ER_LUMA);
        float er_sp = max(shader_injection_data.char_gi_shadow_power, 0.1);
        float er_sr = pow(saturate(1.0 - er_sl), er_sp);
        float er_bb = max(shader_injection_data.char_gi_bright_boost, 0.0);
        float er_bbs = max(er_bb - 1.0, 0.0);
        float er_bm = saturate(1.0 - er_sr);
        float er_sm = saturate(er_sr + er_bm * er_bbs);
        float er_df = lerp(1.0, max(shader_injection_data.char_gi_dark_boost, 0.0), er_sr);
        float3 er_gc = max(er_ssgi.rgb, 0.0);
        float er_gl = dot(er_gc, ER_LUMA);
        float3 er_gf = (er_gc - er_gl.xxx) * max(shader_injection_data.char_gi_chroma_strength, 0.0)
                      + (er_gl * max(shader_injection_data.char_gi_luma_strength, 0.0)).xxx;
        float er_gw = saturate(er_ssgi.a * max(shader_injection_data.char_gi_alpha_scale, 0.0))
                    * er_sm * er_df * er_rej;
        float er_hp = max(shader_injection_data.char_gi_headroom_power, 0.1);
        float3 er_hr = max(pow(saturate(1.0 - r4.yzw), er_hp), saturate(er_bbs * 0.35).xxx);
        float er_str = max(shader_injection_data.char_gi_strength, 0.0);
        float er_ma = max(shader_injection_data.char_gi_max_add, 0.0);
        float3 er_contrib = er_gf * (er_gw * er_str * er_hr);
        er_contrib = min(er_contrib, (er_ma * (1.0 + er_bbs * er_bm) * sqrt(max(er_rej, 0.0))).xxx);
        float er_plc = max(shader_injection_data.char_gi_peak_luma_cap, 0.0);
        if (er_plc > 0.0) {
          float er_cl = dot(max(er_contrib, 0.0), ER_LUMA);
          er_contrib *= min(1.0, er_plc / max(er_cl, 1e-6));
        }
        r4.yzw = r4.yzw + er_contrib;

#if OPT_FEAT_DEBUG_VIEWS
        // Debug views
        if (er_dbg != 0u) {
          float er_ds = max(shader_injection_data.char_gi_debug_scale, 0.001);
          float3 er_dc = r4.yzw;
          if (er_dbg == 1u) er_dc = float3(1.0, 0.2, 0.2);
          else if (er_dbg == 2u) er_dc = er_gc * er_ds;
          else if (er_dbg == 3u) er_dc = er_ssgi.aaa * er_ds;
          else if (er_dbg == 4u) er_dc = er_gf * er_ds;
          else if (er_dbg == 5u) er_dc = er_gw.xxx * er_ds;
          else if (er_dbg == 6u) er_dc = abs(er_contrib) * er_ds;
          else if (er_dbg == 7u) er_dc = r4.yzw;
          r4.yzw = saturate(er_dc);
        }
      } else if (er_gi_on && er_dbg != 0u) {
        // Non-character in early-return: handle debug blackout / grey
        bool er_co = shader_injection_data.char_gi_debug_chars_only >= 0.5;
        if (er_co) r4.yzw = float3(0, 0, 0);
        else if (er_dbg == 1u) r4.yzw = float3(0.1, 0.1, 0.1);
      }
#else
      }
#endif
    }
#endif
    // --- End early-return Character SSGI Composite ---

    // This early return happens BEFORE the sun composite at 1776, and it builds its
    // colour from the character/SSGI terms with no isolable sun contribution. So
    // contact shadows are NOT applied here -- there is no sun term to attach them
    // to, and applying them to the final colour instead is exactly the bug that put
    // contact shadows in interiors.
#if OPT_FEAT_WRV
    // WRV M2.7d character AO: this path returns before the environment AO hook above, so the t53 macro/detail term is
    // applied to the game colour here, before the WRV bounce is added and independently of it.
    if (is_character_pixel && shader_injection_data.wrv_char_ao > 0.5f
        && shader_injection_data.wrv_ao_bound > 0.5f && shader_injection_data.wrv_debug_bound < 0.5f
        && wrvDebugAvailable) {
      r4.yzw *= saturate(wrvDebugTex.SampleLevel(samPoint_s, v1.xy, 0).r);
    }
#endif
#if OPT_FEAT_WRV
    // WRV M2 character GI: this path returns before the SH ambient hook below, so the bounce is added here through the
    // character albedo. The game leaves these characters unfogged on this path, so no transmittance is folded in.
    if (shader_injection_data.wrv_gi_bound > 0.5f && all(resolutionScaling_g == float2(1.0, 1.0))) {
      const float4 wrvCharGi = wrvGiTex.SampleLevel(samPoint_s, v1.xy, 0);
      // M2.7c: remove the estimated probe ambient from the game colour first, so the bounce is added on top of it only.
      if (shader_injection_data.wrv_char_ambient_replace > 0.0f && is_character_pixel) {
        r4.yzw *= WrvCharacterAmbientKeep(lightProbe_g[0].xyz, chrLightIntensity_g * lightColor_g, wrvCharGi.a);
      }
      r4.yzw += wrvCharGi.rgb * r0.xyz * max(shader_injection_data.wrv_char_gi_strength, 0.0)
              * shader_injection_data.wrv_gi_intensity;
    }
#endif
    o0.xyz = FalcomApplyShadowTerms(r4.yzw, v1.xy, is_character_pixel, samPoint_s,
                                    contactShadowTex);
#if OPT_FEAT_VBGI
    // GTVBGI (M7.7): added after the shadow terms like the Sora composite; no fog on this path.
    o0.xyz += r24.xyz * vbgi_plain_scale;
#endif
#if OPT_FEAT_EXT_POINT_SHADOWS
    if (shader_injection_data.ext_point_shadow_debug > 0.5f) o0.rgb = FalcomExtPointShadowDebugColor(extPointShadowDebug);
#endif
    o0.w = 1;
    o1.xyzw = r1.xyzw;
    return;
  }
  r3.x = (int)r3.z & 255;
  r3.x = (uint)r3.x;
  r3.z = 0.00392156886 * r3.x;
  r6.xyw = (uint3)r1.yzw >> int3(8,8,8);
  r6.z = r1.y;
  r4.yz = (int2)r6.zx & int2(255,255);
  r4.yz = (uint2)r4.yz;
  r4.yz = float2(0.00392156886,0.00392156886) * r4.yz;
  r6.xz = r1.zw;
  r6.xyzw = (int4)r6.xyzw & int4(255,255,255,255);
  r6.xyzw = (uint4)r6.xyzw;
  r7.xyzw = float4(0.00392156886,0.00392156886,0.00392156886,0.00392156886) * r6.yxzw;
  r1.x = min(0x00004e1f, (uint)r1.x);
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
  r1.y = deferredParams_g[r1.x].glowLumThreshold;
  r1.z = deferredParams_g[r1.x].glowShadowFadeRatio;
  r1.w = deferredParams_g[r1.x].ssaoIntensity;
  r3.w = deferredParams_g[r1.x].ssrDistance;
  r1.x = deferredParams_g[r1.x].flag;
  // ── BRDF shared inputs (static) ──
#if OPT_FEAT_CUSTOM_BRDF
  float3 brdf_F0 = r9.xyz;
#endif
  float3 brdf_N = r5.xyw;
#if OPT_FEAT_CUSTOM_BRDF
  float brdf_roughness = clamp(r13.z, shader_injection_data.brdf_roughness_min, shader_injection_data.brdf_roughness_max);
  bool brdf_use_ggx = shader_injection_data.brdf_multiscatter_specular_enabled > 0.5f;
  bool brdf_use_hammon = shader_injection_data.brdf_hammon_diffuse_enabled > 0.5f;
  float brdf_diffuse_str = shader_injection_data.brdf_diffuse_strength;
  float brdf_specular_str = shader_injection_data.brdf_specular_strength;
  float brdf_specular_peak = shader_injection_data.brdf_specular_peak_clamp;
#endif
  r11.w = r12.x;
  r15.xz = r11.yz;
  r15.yw = r12.yz;
  r6.xz = r15.xy + -r11.xw;
  r6.xz = r7.zz * r6.xz + r11.xw;
  r11.xy = r15.zw + -r6.xz;
  r6.xz = r7.ww * r11.xy + r6.xz;
  r2.xy = v1.zw * float2(2,-2) + float2(-1,1);
  r2.w = 1;
  r11.x = dot(r2.xyzw, viewProjInv_g._m00_m10_m20_m30);
  r11.y = dot(r2.xyzw, viewProjInv_g._m01_m11_m21_m31);
  r11.z = dot(r2.xyzw, viewProjInv_g._m02_m12_m22_m32);
  r11.w = dot(r2.xyzw, viewProjInv_g._m03_m13_m23_m33);
  r2.xyzw = r11.xyzw / r11.wwww;
  // ── BRDF view-dependent inputs (r2 = world position now valid) ──
  float3 brdf_V = normalize(float3(viewInv_g._m30 - r2.x, viewInv_g._m31 - r2.y, viewInv_g._m32 - r2.z));
#if OPT_FEAT_CUSTOM_BRDF
  float brdf_NdotV = saturate(dot(brdf_N, brdf_V));
#endif
  r4.w = dot(view_g._m02_m12_m22_m32, r2.xyzw);
  r7.zw = lightTileSizeInv_g.xy * v0.xy;
  r7.zw = (uint2)r7.zw;
  r5.z = (uint)r7.w << 5;
  r6.w = (int)r7.z + (int)r5.z;
  r6.w = lightIndices_g[r6.w].tileDepthInv;
  r6.w = r6.w * -r4.w;
  r6.w = min(7, r6.w);
  r6.w = max(0, r6.w);
  r6.w = (uint)r6.w;
  r5.z = mad((int)r6.w, 576, (int)r5.z);
  r5.z = (int)r7.z + (int)r5.z;
  r5.z = min(4607, (uint)r5.z);
  r6.w = lightIndices_g[r5.z].lightProbeCount;
  r6.w = min(14, (uint)r6.w);
  // CORTAO bent-normal ambient (M5): the L2 SH probe ambient below is evaluated with the CORTAO bent normal
  // (t25: x occlusion, yzw view-space bent normal) on environment pixels; the surface normal is restored after it.
  const float3 cortaoSurfaceN = r5.xyw;
#if OPT_FEAT_CORTAO_GTVBAO
  if (shader_injection_data.cortao_bent_bound > 0.5f && shader_injection_data.cortao_bent_ambient_strength > 0.0f && is_environment_pixel) {
    uint cortaoBentW, cortaoBentH;
    cortaoBentTexture.GetDimensions(cortaoBentW, cortaoBentH);
    const uint2 cortaoBentTexel = min(uint2(saturate(v1.xy) * float2(cortaoBentW, cortaoBentH)), uint2(cortaoBentW, cortaoBentH) - 1u);
    const float3 cortaoBentWorld = FalcomSafeNormalize3(mul(cortaoBentTexture.Load(int3(cortaoBentTexel, 0)).yzw, (float3x3)viewInv_g), cortaoSurfaceN);
    r5.xyw = FalcomSafeNormalize3(lerp(cortaoSurfaceN, cortaoBentWorld, saturate(shader_injection_data.cortao_bent_ambient_strength)), cortaoSurfaceN);
    r3.y = r5.w * r5.w;
  }
#endif
  r3.y = r3.y * 3 + -1;
  r7.z = r5.y * r5.y;
  r7.z = r5.x * r5.x + -r7.z;
  r11.xyz = float3(0,0,0);
  r15.w = 0;
  r7.w = 0;
  while (true) {
    r11.w = cmp((uint)r7.w >= (uint)r6.w);
    if (r11.w != 0) break;
    
    // Fixed dynamic lookup:
    int probeIdx = lightIndices_g[r5.z].lightProbeIndices[r7.w];
    
    r12.x = localLightProbes_g[probeIdx].pos.x;
    r12.y = localLightProbes_g[probeIdx].pos.y;
    r12.z = localLightProbes_g[probeIdx].pos.z;
    r12.xyz = r12.xyz + -r2.xyz;
    r12.x = dot(r12.xyz, r12.xyz);
    r12.x = sqrt(r12.x);
    r16.x = localLightProbes_g[probeIdx].radiusInv;
    r16.y = localLightProbes_g[probeIdx].attenuation;
    r16.z = localLightProbes_g[probeIdx].intensity;
    r12.x = r16.x * r12.x;
    r12.x = log2(abs(r12.x));
    r12.x = r16.y * r12.x;
    r12.x = exp2(r12.x);
    r12.x = 1 + -r12.x;
    r12.x = max(0, r12.x);
    r12.y = r12.x * r16.z;
    r12.z = cmp(0 >= r12.y);
    if (r12.z != 0) {
      r12.z = (int)r7.w + 1;
      r7.w = r12.z;
      continue;
    }
    r16.x = localLightProbes_g[probeIdx].sh[0].x;
    r16.y = localLightProbes_g[probeIdx].sh[0].y;
    r16.w = localLightProbes_g[probeIdx].sh[0].z;
    r17.x = localLightProbes_g[probeIdx].sh[1].x;
    r17.y = localLightProbes_g[probeIdx].sh[1].y;
    r17.z = localLightProbes_g[probeIdx].sh[1].z;
    r16.xyw = r17.xyz * r5.xxx + r16.xyw;
    r17.x = localLightProbes_g[probeIdx].sh[2].x;
    r17.y = localLightProbes_g[probeIdx].sh[2].y;
    r17.z = localLightProbes_g[probeIdx].sh[2].z;
    r16.xyw = r17.xyz * r5.yyy + r16.xyw;
    r17.x = localLightProbes_g[probeIdx].sh[3].x;
    r17.y = localLightProbes_g[probeIdx].sh[3].y;
    r17.z = localLightProbes_g[probeIdx].sh[3].z;
    r16.xyw = r17.xyz * r5.www + r16.xyw;
    r17.x = localLightProbes_g[probeIdx].sh[4].x;
    r17.y = localLightProbes_g[probeIdx].sh[4].y;
    r17.z = localLightProbes_g[probeIdx].sh[4].z;
    r17.xyz = r17.xyz * r5.www;
    r16.xyw = r17.xyz * r5.xxx + r16.xyw;
    r17.x = localLightProbes_g[probeIdx].sh[5].x;
    r17.y = localLightProbes_g[probeIdx].sh[5].y;
    r17.z = localLightProbes_g[probeIdx].sh[5].z;
    r17.xyz = r17.xyz * r5.yyy;
    r16.xyw = r17.xyz * r5.www + r16.xyw;
    r17.x = localLightProbes_g[probeIdx].sh[6].x;
    r17.y = localLightProbes_g[probeIdx].sh[6].y;
    r17.z = localLightProbes_g[probeIdx].sh[6].z;
    r17.xyz = r17.xyz * r5.yyy;
    r16.xyw = r17.xyz * r5.xxx + r16.xyw;
    r17.x = localLightProbes_g[probeIdx].sh[7].x;
    r17.y = localLightProbes_g[probeIdx].sh[7].y;
    r17.z = localLightProbes_g[probeIdx].sh[7].z;
    r16.xyw = r17.xyz * r3.yyy + r16.xyw;
    r17.x = localLightProbes_g[probeIdx].sh[8].x;
    r17.y = localLightProbes_g[probeIdx].sh[8].y;
    r17.z = localLightProbes_g[probeIdx].sh[8].z;
    r16.xyw = r17.xyz * r7.zzz + r16.xyw;
    r11.xyz = r16.xyw * r12.yyy + r11.xyz;
    r15.w = r12.x * r16.z + r15.w;
    r7.w = (int)r7.w + 1;
  }
  r6.w = cmp(r15.w == 0.000000);
  r6.w = r6.w ? 1.000000 : 0;
  r6.w = r15.w + r6.w;
  r11.xyz = r11.xyz / r6.www;
  r15.w = saturate(r15.w);
  r6.w = 1 + -r15.w;
  r15.xyz = r15.www * r11.xyz;
  r11.xyzw = max(float4(0,0,0,0), r15.xyzw);
  r7.w = cmp(0 < r6.w);
  r12.xyz = lightProbe_g[1].xyz * r5.xxx + lightProbe_g[0].xyz;
  r12.xyz = lightProbe_g[2].xyz * r5.yyy + r12.xyz;
  r12.xyz = lightProbe_g[3].xyz * r5.www + r12.xyz;
  r15.xyz = lightProbe_g[4].xyz * r5.www;
  r12.xyz = r15.xyz * r5.xxx + r12.xyz;
  r15.xyz = lightProbe_g[5].xyz * r5.yyy;
  r12.xyz = r15.xyz * r5.www + r12.xyz;
  r15.xyz = lightProbe_g[6].xyz * r5.yyy;
  r12.xyz = r15.xyz * r5.xxx + r12.xyz;
  r12.xyz = lightProbe_g[7].xyz * r3.yyy + r12.xyz;
  r12.xyz = lightProbe_g[8].xyz * r7.zzz + r12.xyz;
#if OPT_FEAT_CORTAO_GTVBAO
  r5.xyw = cortaoSurfaceN;  // CORTAO M5: restore the surface normal for every non-SH term
#endif
  r12.xyz = r12.xyz * r6.www;
  r12.xyz = r7.www ? r12.xyz : 0;
  r12.xyz = max(float3(0,0,0), r12.xyz);
  r12.xyz = r12.xyz + r11.xyz;
#if OPT_FEAT_WRV
  // WRV M2 diffuse GI (shared with the reflective-surface pass, see customshaders/wrv/wrv_lighting.hlsli): the bounce
  // replaces part of the SH probe inside the clipmap reach, and its return value is the share the scene shadow fill keeps.
  const float wrvFillKeep = WrvDiffuseGi(r12.xyz, r2.xyz, v0.xy, wrvGiTex);
#endif
  // Always sample Falcom SSGI as base; GTVBAO VBGI is sampled earlier (r24) and applied directly at end.
  r15.xyzw = ssgiTexture.SampleLevel(samLinear_s, v1.zw, 0).xyzw;
  // Save Falcom SSGI for consume feature (before it may be zeroed for GTVBAO_only)
#if OPT_FEAT_VBGI
  float4 falcomSSGI = r15;
  // Kai: optionally consume Falcom SSGI to modulate GTVBAO VBGI (sampled earlier into r24)
  if (shader_injection_data.gtvbao_vbgi_bound >= 0.5
      && shader_injection_data.vbgi_kai_consume_falcom >= 0.5) {
    r24.xyz *= lerp(1.0, falcomSSGI.xyz, shader_injection_data.vbgi_kai_falcom_blend);
    r24.w = saturate(dot(r24.xyz, float3(0.333, 0.333, 0.333)));
  }
  // Kai: optionally suppress Falcom SSGI output (GTVBAO VBGI only)
  if (shader_injection_data.vbgi_kai_gtvbao_only >= 0.5) {
    r15.xyzw = float4(0, 0, 0, 0);
  }
#endif
#if OPT_FEAT_CONTACT_SHADOWS
  bool shadow_use_jitter = shader_injection_data.shadow_pcss_jitter_enabled >= 0.5;
  float shadow_jitter_amount = saturate(shader_injection_data.shadow_isfast_jitter_amount);
  float shadow_jitter_speed = max(shader_injection_data.shadow_isfast_jitter_speed, 0.0);
  float2 shadow_jitter_pixel = floor(v0.xy);
  uint shadow_jitter_frame = (uint)max(sceneTime_g * shadow_jitter_speed, 0.0);
  float shadow_jitter_phase_temporal =
      renodx::rendering::InterleavedGradientNoiseTemporal(
          shadow_jitter_pixel, shadow_jitter_frame);
  float shadow_jitter_phase_static =
      renodx::rendering::InterleavedGradientNoise(shadow_jitter_pixel);
  float shadow_jitter_phase = lerp(
      shadow_jitter_phase_static,
      shadow_jitter_phase_temporal,
      shadow_jitter_amount);
  float shadow_jitter_angle_temporal = 6.28318548 * shadow_jitter_phase;
  float shadow_jitter_angle_static = 6.28318548 * shadow_jitter_phase_static;
  // ── IS-FAST jitter override: sample blue-noise via game's samPoint_s + manual wrap ──
  float shadow_jitter_angle_isfast = shadow_jitter_angle_temporal;
  if (shader_injection_data.shadow_isfast_enabled > 0.5
      && shader_injection_data.shadow_isfast_texture_loaded > 0.5) {
    uint isfastW, isfastH, isfastD;
    isfast_noise.GetDimensions(isfastW, isfastH, isfastD);
    if (isfastW > 0 && isfastD > 0) {
      uint isfastFrame = (uint)max(sceneTime_g * 60.0, 0.0) % 64u;
      // Manual wrap with frac() — samPoint_s is point-clamp, not point-wrap.
      float3 uvw = float3(
          frac((shadow_jitter_pixel + 0.5) / (float)isfastW),
          ((float)(isfastFrame % isfastD) + 0.5) / (float)isfastD);
      float2 isfastSample = isfast_noise.SampleLevel(samPoint_s, uvw, 0);
      shadow_jitter_angle_isfast = isfastSample.x * 6.28318548;
    }
  }
#else
  const bool shadow_use_jitter = shader_injection_data.shadow_pcss_jitter_enabled >= 0.5;
  const float shadow_jitter_angle_static =
      6.28318548 * renodx::rendering::InterleavedGradientNoise(floor(v0.xy));
#endif
  int pcss_sample_count = 32;
  int pcss_sample_count_minus_one = max(pcss_sample_count - 1, 0);
  float pcss_sample_inv = rcp((float)pcss_sample_count);
  float pcss_blocker_radius_scale = rsqrt((float)max(pcss_sample_count_minus_one, 1));
  float pcss_filter_radius_scale = rsqrt((float)pcss_sample_count);

#if OPT_FEAT_VBGI
  // Save SSGI and character mask for in-shader character GI composite
  float4 chargi_ssgi_saved = r15;
  // Use mrt0z_raw from mrtTexture0 (t1) which already has the character bit
  bool chargi_is_character = ((mrt0z_raw >> 8u) & 1u) != 0u;
  // Was max(r4.x, r4.y * sss_shadow_sample). r4.y is the AO's .y channel, already
  // gated by the engine character shadow above, so the multiply the original did
  // with the shadow sample is now baked into r4.y and must not be repeated here.
  float chargi_ao_raw = saturate(max(r4.x, r4.y));
  float chargi_depth_center = max(r2.z, 1e-6);
#endif

  r16.x = viewInv_g._m30;
  r16.y = viewInv_g._m31;
  r16.z = viewInv_g._m32;
  r17.xyz = r16.xyz + -r2.xyz;
  r3.y = dot(r17.xyz, r17.xyz);
  r3.y = rsqrt(r3.y);
  r18.xyz = r17.xyz * r3.yyy;
  r6.w = r8.w * r3.z;
  r7.z = dot(r5.xyw, r18.xyz);
  r19.xyzw = (int4)r1.xxxx & int4(1,2,4,16);
  if (r19.x != 0) {
    r16.xyz = -r16.xyz + r2.xyz;
    r7.w = dot(r16.xyz, r16.xyz);
    r7.w = sqrt(r7.w);
    r8.w = shadowSplitDistance_g.y + -5;
    r8.w = cmp(r8.w < r7.w);
    if (r8.w != 0) {
      r16.x = dot(r2.xyzw, shadowMtx_g[2]._m00_m10_m20_m30);
      r16.y = dot(r2.xyzw, shadowMtx_g[2]._m01_m11_m21_m31);
      r16.z = dot(r2.xyzw, shadowMtx_g[2]._m02_m12_m22_m32);
      r8.w = dot(r2.xyzw, shadowMtx_g[2]._m03_m13_m23_m33);
      r16.xyz = r16.xyz / r8.www;
      r20.xy = cmp(r16.xy < float2(0,0));
      r20.zw = cmp(float2(1,1) < r16.xy);
      r8.w = (int)r20.z | (int)r20.x;
      r8.w = (int)r20.y | (int)r8.w;
      r8.w = (int)r20.w | (int)r8.w;
      if (r8.w != 0) {
        r8.w = 1;
      } else {
        r17.w = 30 / shadowSplitDistance_g.y;
        r20.xy = float2(0.00124999997,0.000624999986) * r17.ww;
        r17.w = -6 + r16.z;
        r20.zw = r20.xy * r17.ww;
        r20.zw = r20.zw / r16.zz;
        r16.w = 2;
        r21.y = shadowMaps.SampleLevel(SmplMirror_s, r16.xyw, 0).x;
        r16.w = cmp(r21.y < r16.z);
        r21.x = 1;
        r21.xy = r16.ww ? r21.xy : 0;
#if OPT_FEAT_CONTACT_SHADOWS
        r16.w = shadow_use_jitter
                    ? shadow_jitter_angle_isfast
                    : shadow_jitter_angle_static;
#else
        r16.w = shadow_jitter_angle_static;
#endif
        // Cascade 2 blocker search (matches original disassembly layer selection).
        r22.z = 2;
        r21.zw = r21.xy;
        r17.w = 0;
        while (true) {
          r18.w = cmp((int)r17.w >= pcss_sample_count_minus_one);
          if (r18.w != 0) break;
          r18.w = (int)r17.w;
          float2 blocker_offset = ISFASTShadowSampleOffset(
              r18.w,
              (float)max(pcss_sample_count_minus_one, 1),
              r16.w,
              pcss_blocker_radius_scale,
              false);
          r22.xy = blocker_offset * r20.zw + r16.xy;
          r18.w = shadowMaps.SampleLevel(SmplMirror_s, r22.xyz, 0).x;
          r19.x = cmp(r18.w < r16.z);
          r22.y = r21.w + r18.w;
          r22.x = 1 + r21.z;
          r21.zw = r19.xx ? r22.xy : r21.zw;
          r17.w = (int)r17.w + 1;
        }
        r17.w = cmp(r21.z >= 1);
        if (r17.w != 0) {
          r17.w = r21.w / r21.z;
          r17.w = -r17.w + r16.z;
          r17.w = min(0.0500000007, r17.w);
		  // add base softness
          r17.w = (60.0 * r17.w) + shader_injection_data.shadow_base_softness;
          r20.xy = r17.ww * r20.xy;
          
          // Fixed GetDimensions
          float3 dims; float numMips;
          shadowMaps.GetDimensions(0, dims.x, dims.y, dims.z, numMips);
          r20.zw = float2(dims.x, dims.y);
          
          r20.zw = float2(1,1) / r20.zw;
          r20.xy = max(r20.zw, r20.xy);
          r21.z = 2;
          r17.w = 0;
          r18.w = 0;
          while (true) {
            r19.x = cmp((int)r18.w >= pcss_sample_count);
            if (r19.x != 0) break;
            r19.x = (int)r18.w;
            float2 filter_offset = ISFASTShadowSampleOffset(
                r19.x,
                (float)pcss_sample_count,
                r16.w,
                pcss_filter_radius_scale,
                false);
            r21.xy = filter_offset * r20.xy + r16.xy;
            r19.x = shadowMaps.SampleCmpLevelZero(SmplShadow_s, r21.xyz, r16.z).x;
            r17.w = r19.x + r17.w;
            r18.w = (int)r18.w + 1;
          }
          r8.w = pcss_sample_inv * r17.w;
        } else {
          r8.w = 1;
        }
      }
      r16.x = cmp(r7.w < shadowSplitDistance_g.y);
      if (r16.x != 0) {
        r16.x = dot(r2.xyzw, shadowMtx_g[1]._m00_m10_m20_m30);
        r16.y = dot(r2.xyzw, shadowMtx_g[1]._m01_m11_m21_m31);
        r16.z = dot(r2.xyzw, shadowMtx_g[1]._m02_m12_m22_m32);
        r16.w = dot(r2.xyzw, shadowMtx_g[1]._m03_m13_m23_m33);
        r16.xyz = r16.xyz / r16.www;
        r17.w = 30 / shadowSplitDistance_g.y;
        r20.xy = float2(0.00124999997,0.000624999986) * r17.ww;
        r17.w = -6 + r16.z;
        r20.zw = r20.xy * r17.ww;
        r20.zw = r20.zw / r16.zz;
        r16.w = 1;
        r21.y = shadowMaps.SampleLevel(SmplMirror_s, r16.xyw, 0).x;
        r16.w = cmp(r21.y < r16.z);
        r21.x = 1;
        r21.xy = r16.ww ? r21.xy : 0;
#if OPT_FEAT_CONTACT_SHADOWS
        r16.w = shadow_use_jitter
                    ? shadow_jitter_angle_isfast
                    : shadow_jitter_angle_static;
#else
        r16.w = shadow_jitter_angle_static;
#endif
      r22.z = r20.w;
      r23.xy = r21.zw;
      r17.w = 0;
        while (true) {
          r18.w = cmp((int)r17.w >= pcss_sample_count_minus_one);
          if (r18.w != 0) break;
          r18.w = (int)r17.w;
          float2 blocker_offset = ISFASTShadowSampleOffset(
              r18.w,
              (float)max(pcss_sample_count_minus_one, 1),
              r16.w,
              pcss_blocker_radius_scale,
              false);
          r22.xy = blocker_offset * r20.zw + r16.xy;
          r18.w = shadowMaps.SampleLevel(SmplMirror_s, r22.xyz, 0).x;
          r19.x = cmp(r18.w < r16.z);
          r22.y = r21.w + r18.w;
          r22.x = 1 + r21.z;
          r21.zw = r19.xx ? r22.xy : r21.zw;
          r17.w = (int)r17.w + 1;
        }
        r17.w = cmp(r21.z >= 1);
        if (r17.w != 0) {
          r17.w = r21.w / r21.z;
          r17.w = -r17.w + r16.z;
          r17.w = min(0.0500000007, r17.w);
		  // add base softness
          r17.w = (60.0 * r17.w) + shader_injection_data.shadow_base_softness;
          r20.xy = r17.ww * r20.xy;
          
          // Fixed GetDimensions
          float3 dims; float numMips;
          shadowMaps.GetDimensions(0, dims.x, dims.y, dims.z, numMips);
          r20.zw = float2(dims.x, dims.y);
          
          r20.zw = float2(1,1) / r20.zw;
          r20.xy = max(r20.zw, r20.xy);
          r21.z = 1;
          r17.w = 0;
          r18.w = 0;
          while (true) {
            r19.x = cmp((int)r18.w >= pcss_sample_count);
            if (r19.x != 0) break;
            r19.x = (int)r18.w;
            float2 filter_offset = ISFASTShadowSampleOffset(
                r19.x,
                (float)pcss_sample_count,
                r16.w,
                pcss_filter_radius_scale,
                false);
            r21.xy = filter_offset * r20.xy + r16.xy;
            r19.x = shadowMaps.SampleCmpLevelZero(SmplShadow_s, r21.xyz, r16.z).x;
            r17.w = r19.x + r17.w;
            r18.w = (int)r18.w + 1;
          }
          r16.x = pcss_sample_inv * r17.w;
        } else {
          r16.x = 1;
        }
        r16.y = shadowSplitDistance_g.y + -r7.w;
        r16.y = 0.200000003 * r16.y;
        r16.x = r16.x + -r8.w;
        r8.w = r16.y * r16.x + r8.w;
      }
      r16.x = -shadowFadeNear_g + r7.w;
      r16.x = saturate(shadowFadeRangeInv_g * r16.x);
      r16.y = 1 + -r8.w;
      r8.w = r16.x * r16.y + r8.w;
    } else {
      r16.x = cmp(r7.w < shadowSplitDistance_g.x);
      r20.xw = r16.xx ? float2(0,0) : float2(4,1);
      r21.x = dot(r2.xyzw, shadowMtx_g[r20.x/4]._m00_m10_m20_m30);
      r21.y = dot(r2.xyzw, shadowMtx_g[r20.x/4]._m01_m11_m21_m31);
      r21.z = dot(r2.xyzw, shadowMtx_g[r20.x/4]._m02_m12_m22_m32);
      r16.y = dot(r2.xyzw, shadowMtx_g[r20.x/4]._m03_m13_m23_m33);
      r20.xyz = r21.xyz / r16.yyy;
      r16.y = 30 / shadowSplitDistance_g.x;
      r16.yz = float2(0.00124999997,0.000624999986) * r16.yy;
      r16.w = -6 + r20.z;
      r21.xy = r16.yz * r16.ww;
      r21.xy = r21.xy / r20.zz;
      r21.w = shadowMaps.SampleLevel(SmplMirror_s, r20.xyw, 0).x;
      r16.w = cmp(r21.w < r20.z);
      r21.z = 1;
      r21.zw = r16.ww ? r21.zw : 0;
#if OPT_FEAT_CONTACT_SHADOWS
      r16.w = shadow_use_jitter
                  ? shadow_jitter_angle_isfast
                  : shadow_jitter_angle_static;
#else
      r16.w = shadow_jitter_angle_static;
#endif
      r22.z = r20.w;
      r17.w = 0;
      r18.w = 0;
      while (true) {
        r18.w = cmp((int)r17.w >= pcss_sample_count_minus_one);
        if (r18.w != 0) break;
        r18.w = (int)r17.w;
        float2 blocker_offset = ISFASTShadowSampleOffset(
            r18.w,
            (float)max(pcss_sample_count_minus_one, 1),
            r16.w,
            pcss_blocker_radius_scale,
            false);
        r22.xy = blocker_offset * r21.xy + r20.xy;
        r18.w = shadowMaps.SampleLevel(SmplMirror_s, r22.xyz, 0).x;
        r19.x = cmp(r18.w < r20.z);
        r22.y = r23.y + r18.w;
        r22.x = 1 + r23.x;
        r23.xy = r19.xx ? r22.xy : r23.xy;
        r17.w = (int)r17.w + 1;
      }
      r16.w = cmp(r23.x >= 1);
      if (r16.w != 0) {
        r16.w = r23.y / r23.x;
        r16.w = r20.z + -r16.w;
        r16.w = min(0.0500000007, r16.w);
		// add base softness
        r16.w = (60.0 * r16.w) + shader_injection_data.shadow_base_softness;
        r21.xy = r16.ww * r16.yz;
        
        // Fixed GetDimensions
        float3 dims; float numMips;
        shadowMaps.GetDimensions(0, dims.x, dims.y, dims.z, numMips);
        r21.zw = float2(dims.x, dims.y);
        
        r21.zw = float2(1,1) / r21.zw;
        r21.xy = max(r21.zw, r21.xy);
#if OPT_FEAT_CONTACT_SHADOWS
        r16.w = shadow_use_jitter
                    ? shadow_jitter_angle_isfast
                    : shadow_jitter_angle_static;
#else
        r16.w = shadow_jitter_angle_static;
#endif
        r22.z = r20.w;
        r17.w = 0;
        r18.w = 0;
        while (true) {
            r19.x = cmp((int)r18.w >= pcss_sample_count);
          if (r19.x != 0) break;
          r19.x = (int)r18.w;
          float2 filter_offset = ISFASTShadowSampleOffset(
              r19.x,
              (float)pcss_sample_count,
              r16.w,
              pcss_filter_radius_scale,
              false);
          r22.xy = filter_offset * r21.xy + r20.xy;
          r19.x = shadowMaps.SampleCmpLevelZero(SmplShadow_s, r22.xyz, r20.z).x;
          r17.w = r19.x + r17.w;
          r18.w = (int)r18.w + 1;
        }
        r8.w = pcss_sample_inv * r17.w;
      } else {
        r8.w = 1;
      }
      r16.w = shadowSplitDistance_g.x + -5;
      r16.w = cmp(r16.w < r7.w);
      r16.x = r16.w ? r16.x : 0;
      if (r16.x != 0) {
        r20.x = dot(r2.xyzw, shadowMtx_g[1]._m00_m10_m20_m30);
        r20.y = dot(r2.xyzw, shadowMtx_g[1]._m01_m11_m21_m31);
        r20.z = dot(r2.xyzw, shadowMtx_g[1]._m02_m12_m22_m32);
        r16.x = dot(r2.xyzw, shadowMtx_g[1]._m03_m13_m23_m33);
        r20.xyz = r20.xyz / r16.xxx;
        r16.x = -6 + r20.z;
        r16.xw = r16.yz * r16.xx;
        r16.xw = r16.xw / r20.zz;
        r20.w = 1;
        r21.y = shadowMaps.SampleLevel(SmplMirror_s, r20.xyw, 0).x;
        r17.w = cmp(r21.y < r20.z);
        r21.x = 1;
        r21.xy = r17.ww ? r21.xy : 0;
#if OPT_FEAT_CONTACT_SHADOWS
        r17.w = shadow_use_jitter ? shadow_jitter_angle_isfast : 0;
#else
        r17.w = shadow_use_jitter ? shadow_jitter_angle_static : 0;
#endif
        r22.z = 1;
        r21.zw = r21.xy;
        r18.w = 0;
        while (true) {
          r19.x = cmp((int)r18.w >= pcss_sample_count_minus_one);
          if (r19.x != 0) break;
          r19.x = (int)r18.w;
          float2 blocker_offset = ISFASTShadowSampleOffset(
              r19.x,
              (float)max(pcss_sample_count_minus_one, 1),
              r17.w,
              pcss_blocker_radius_scale,
              false);
          r22.xy = blocker_offset * r16.xw + r20.xy;
          r19.x = shadowMaps.SampleLevel(SmplMirror_s, r22.xyz, 0).x;
          r20.w = cmp(r19.x < r20.z);
          r22.y = r21.w + r19.x;
          r22.x = 1 + r21.z;
          r21.zw = r20.ww ? r22.xy : r21.zw;
          r18.w = (int)r18.w + 1;
        }
        r16.x = cmp(r21.z >= 1);
        if (r16.x != 0) {
          r16.x = r21.w / r21.z;
          r16.x = r20.z + -r16.x;
          r16.x = min(0.0500000007, r16.x);
		  // add base softness
          r16.x = (60.0 * r16.x) + shader_injection_data.shadow_base_softness;
          r16.xy = r16.xx * r16.yz;
          
          // Fixed GetDimensions
          float3 dims; float numMips;
          shadowMaps.GetDimensions(0, dims.x, dims.y, dims.z, numMips);
          r16.zw = float2(dims.x, dims.y);
          
          r16.zw = float2(1,1) / r16.zw;
          r16.xy = max(r16.zw, r16.xy);
          r21.z = 1;
          r16.zw = float2(0,0);
          while (true) {
            r18.w = cmp((int)r16.w >= pcss_sample_count);
            if (r18.w != 0) break;
            r18.w = (int)r16.w;
            float2 filter_offset = ISFASTShadowSampleOffset(
                r18.w,
                (float)pcss_sample_count,
                r17.w,
                pcss_filter_radius_scale,
                false);
            r21.xy = filter_offset * r16.xy + r20.xy;
            r18.w = shadowMaps.SampleCmpLevelZero(SmplShadow_s, r21.xyz, r20.z).x;
            r16.z = r18.w + r16.z;
            r16.w = (int)r16.w + 1;
          }
          r16.x = pcss_sample_inv * r16.z;
        } else {
          r16.x = 1;
        }
        r7.w = shadowSplitDistance_g.x + -r7.w;
        r7.w = 0.200000003 * r7.w;
        r16.y = -r16.x + r8.w;
        r8.w = r7.w * r16.y + r16.x;
      }
    }
  } else {
    r8.w = 1;
  }
  r16.xyz = r17.xyz * r3.yyy + -lightDirection_g.xyz;
  r7.w = dot(r16.xyz, r16.xyz);
  r7.w = rsqrt(r7.w);
  r16.xyz = r16.xyz * r7.www;
#if OPT_FEAT_CUSTOM_BRDF
  float brdf_NdotL_sun = saturate(dot(brdf_N, -lightDirection_g.xyz));
#endif
  r7.w = lightSpecularGlossiness_g * r6.z;
  float brdf_NdotH_sun = saturate(dot(r16.xyz, r5.xyw));
  r7.w = max(0.00100000005, r7.w);
  float brdf_gloss_sun = r7.w;
  r16.x = log2(brdf_NdotH_sun);
  float brdf_blinn_sun = exp2(r16.x * r7.w);
#if OPT_FEAT_CUSTOM_BRDF
  float brdf_VdotH_sun = saturate(dot(brdf_V, r16.xyz));
  if (brdf_use_ggx) {
    // Match the GGX lobe to the authored sun Blinn exponent, like the local
    // lights, so the highlight keeps the authored width instead of the clamped
    // material roughness. Fresnel is applied once by the specularColor multiply
    // below; MSC still takes brdf_F0 for the energy fit.
    float brdf_rough_sun = clamp(min(brdf_roughness, pow(2.0f / (brdf_gloss_sun + 2.0f), 0.25f)), 0.08f, 1.0f);
    float3 brdf_ggx_sun = GGX_Specular(brdf_NdotH_sun, brdf_NdotV, brdf_NdotL_sun, brdf_VdotH_sun, brdf_rough_sun, float3(1.0f, 1.0f, 1.0f));
    brdf_ggx_sun *= MultiScatterCompensation(brdf_NdotV, brdf_NdotL_sun, brdf_rough_sun, brdf_F0);
    r7.w = lerp(brdf_blinn_sun,
                SoftClampSpecular(brdf_ggx_sun.x * brdf_NdotL_sun, brdf_specular_peak),
                brdf_specular_str);
  } else {
    r7.w = brdf_blinn_sun;
  }
#else
  r7.w = brdf_blinn_sun;
#endif
  r7.w = r7.w * r8.w;
  r7.w = lightSpecularIntensity_g * r7.w;
  r7.w = r19.y ? r7.w : 0;
  r9.xyz = r7.www * r9.xyz;
  r9.xyz = lightColor_g.xyz * r9.xyz;
  // SSR -> Dynamic -> Vanilla reflection source resolution (shared DynCube system).
  // Same enable/force semantics as Sora 2nd; Kai supplies its own P/R/roughness below.
#if OPT_FEAT_DYNCUBE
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
   int dynCubeReflSrc = 1;
#endif
  // CORTAO Specular Occlusion (M7): cone-cone factor for raw cubemap samples before SSR/resolve/PT.
#if OPT_FEAT_CORTAO_GTVBAO
  const bool cortaoSpecOcc = cortaoAmbientOnly && shader_injection_data.cortao_specular_occlusion > 0.5f && !is_foliage_pixel;
  const float3 cortaoSoAxis = (cortaoSpecOcc && shader_injection_data.cortao_bent_bound > 0.5f) ? FalcomCortaoBentWorld(cortaoBentTexture, v1.xy, (float3x3)viewInv_g, r5.xyw) : r5.xyw;
  float cortaoSoFactor = 1.0;
#endif
  if (r19.z != 0) {
    r16.xy = r13.yz * r4.yz;
    r4.y = (int)r1.x & 32;
    if (r4.y != 0) {
      r20.y = resolutionScaling_g.y + -v1.y;
      r20.x = v1.x;
      r20.xyz = texMirror_g.SampleLevel(SmplLinearClamp_s, r20.xy, 0).xyz;
    } else {
      r7.w = r7.z + r7.z;
      r21.xyz = r5.xyw * -r7.www + r18.xyz;
      float3 exp_probe_dir_ws = normalize(r21.xyz);
      
#if OPT_FEAT_DYNCUBE
      // Dynamic Cubemap + SSR (shared implementation, see dyncube_sample/resolve.hlsli).
      // DynCube OFF / force-vanilla runs the original vanilla path verbatim below, so the
      // disabled behavior is bit-identical. kaiRoughBoostA carries Kai's native
      // roughness mapping into both the dynamic sample and the vanilla fallback.
      float kaiRoughBoostA = r16.y;
      dynCubeVanillaMipFactor = kaiRoughBoostA;
       float3 kaiSampleColA = float3(0, 0, 0);
       float3 kaiSampleFinalA = float3(0, 0, 0);
       uint kaiNumLevelsA = 0;
       float kaiUnusedMipA = 0.0;
      if (!dynCubeReflResolveActive) {
      // Fixed GetDimensions
      uint w, h, levels;
      texEnvMap_g.GetDimensions(0, w, h, levels);
      r7.w = levels;

      float exp_env_mip = r16.y * max(r7.w - 1.0, 0.0);
      r21.xyz = float3(1,-1,-1) * exp_probe_dir_ws;
      r7.w = exp_env_mip;
      }
      if (!dynCubeReflResolveActive) {
      // cube (vanilla path, verbatim)
      r20.xyz = texEnvMap_g.SampleLevel(
          SmplCube_s,
          r21.xyz,
          r7.w).xyz;
      // CORTAO Specular Occlusion (M7): factor the raw cubemap sample on the vanilla path before SSR.
#if OPT_FEAT_CORTAO_GTVBAO
      if (cortaoSpecOcc) {
        cortaoSoFactor = FalcomCortaoSpecularOcclusion(r4.x, cortaoSoAxis, exp_probe_dir_ws, saturate(r16.y));  // M10: effective roughness (material x G-buffer), as the mip
        if (shader_injection_data.cortao_specular_strength != 1.0f) cortaoSoFactor = saturate(lerp(1.0, cortaoSoFactor, shader_injection_data.cortao_specular_strength));  // CORTAO M8
        r20.xyz *= cortaoSoFactor;
      }
#endif
      } else {
         bool kaiLiveHitA = false;
         bool kaiProbeHitA = false;
         DynCubeSampleDynamic(
             texEnvMap_g, SmplCube_s,
             DynCubeSpatialCorrectDir(dynCubeHistPosTex, samPoint_s, r2.xyz, float3(viewInv_g._m30, viewInv_g._m31, viewInv_g._m32), exp_probe_dir_ws, kaiLiveHitA), kaiRoughBoostA,
             kaiSampleColA, kaiSampleFinalA,
             kaiNumLevelsA, kaiUnusedMipA);
         DynCubeSpatialResolveMultiProbe(
             dynCubeProbeColorArray, dynCubeProbePosArray, dynCubeProbeOrigins,
             SmplCube_s, samPoint_s, r2.xyz, exp_probe_dir_ws, kaiUnusedMipA, kaiSampleColA, kaiLiveHitA, kaiProbeHitA);
        // CORTAO Specular Occlusion (M7): factor the raw dynamic-cubemap sample before resolve/PT.
#if OPT_FEAT_CORTAO_GTVBAO
        if (cortaoSpecOcc) {
          cortaoSoFactor = FalcomCortaoSpecularOcclusion(r4.x, cortaoSoAxis, exp_probe_dir_ws, saturate(r16.y));  // M10: effective roughness (material x G-buffer), as the mip
          if (shader_injection_data.cortao_specular_strength != 1.0f) cortaoSoFactor = saturate(lerp(1.0, cortaoSoFactor, shader_injection_data.cortao_specular_strength));  // CORTAO M8
          kaiSampleColA *= cortaoSoFactor;
        }
#endif
        r20.xyz = kaiSampleColA;
        // Record the final sampled direction so validity and vanilla fallback test
        // the texel actually displayed, not its antipode.
        dynCubeReflDir = kaiSampleFinalA;
        dynCubeReflActive = true;
        // ── SSR > Dynamic > Vanilla resolution (shared, see dyncube_resolve.hlsli) ──
        float3 kaiResolvedA = r20.xyz;
        float kaiUnusedVanillaW;
        DynCubeResolveSSR(
            dynCubeSSRTex, SmplLinearClamp_s,
            dynCubeVanillaTex, SmplCube_s,
            dynCubeHistPosTex, samPoint_s,
            v1.xy, dynCubeReflDir, dynCubeVanillaMipFactor,
            dynCubeReflActive, dynCubeForceDynamicActive, dynCubeForceSSRActive, dynCubeNewSSRActive, true,
            kaiResolvedA, dynCubeReflSrc, kaiUnusedVanillaW, kaiProbeHitA);
        r20.xyz = kaiResolvedA;
      }
#else
      // Fixed GetDimensions
      uint w, h, levels;
      texEnvMap_g.GetDimensions(0, w, h, levels);
      r7.w = levels;

      float exp_env_mip = r16.y * max(r7.w - 1.0, 0.0);
      r21.xyz = float3(1,-1,-1) * exp_probe_dir_ws;
      r7.w = exp_env_mip;
      // cube (vanilla path, verbatim)
      r20.xyz = texEnvMap_g.SampleLevel(
          SmplCube_s,
          r21.xyz,
          r7.w).xyz;
#if OPT_FEAT_CORTAO_GTVBAO
      // CORTAO Specular Occlusion (M7): factor the raw cubemap sample on the vanilla path before SSR.
      if (cortaoSpecOcc) {
        cortaoSoFactor = FalcomCortaoSpecularOcclusion(r4.x, cortaoSoAxis, exp_probe_dir_ws, saturate(r16.y));  // M10: effective roughness (material x G-buffer), as the mip
        if (shader_injection_data.cortao_specular_strength != 1.0f) cortaoSoFactor = saturate(lerp(1.0, cortaoSoFactor, shader_injection_data.cortao_specular_strength));  // CORTAO M8
        r20.xyz *= cortaoSoFactor;
      }
#endif
#endif
    }
    // WRV M3.1: replace the cube/planar sample before the game's own post-sample shaping. Planar mirrors only carry
    // coverage while Override Planar Mirrors is on, so the guide already zeroes them otherwise.
#if OPT_FEAT_WRV
    r20.xyz = WrvSpecularReflection(r20.xyz, v1.xy, wrvSpecTex);
#endif
    r7.w = cmp(0 < r6.x);
    r13.y = 1 + -abs(r7.z);
    r13.y = max(0, r13.y);
    r13.y = log2(r13.y);
    r6.x = r13.y * r6.x;
    r6.x = exp2(r6.x);
    r6.x = r7.w ? r6.x : 1;
    r7.w = r16.x * r6.x;
    r21.xyz = r0.xyz * r20.xyz + -r0.xyz;
    r21.xyz = r7.www * r21.xyz + r0.xyz;
#if OPT_FEAT_WRV
    r7.w = WrvGameReflectionLuminance(r20.xyz);
#else
    r7.w = dot(r20.xyz, float3(0.298999995, 0.587000012, 0.114));
#endif
    r13.y = r16.y * -9 + 10;
    r7.w = log2(r7.w);
    r7.w = r13.y * r7.w;
    r7.w = exp2(r7.w);
    r13.y = 1 + -r7.w;
    r7.w = r16.x * r13.y + r7.w;
    r16.xyz = r20.xyz * r7.www;
    r16.xyz = r16.xyz * r6.xxx;
    r6.x = -r4.z * r13.z + 1;
    r16.xyz = r16.xyz * r6.xxx + r9.xyz;
    r9.xyz = r4.yyy ? r9.xyz : r16.xyz;
  } else {
    r4.y = (int)r1.x & 8;
    if (r4.y != 0) {
      r4.y = r7.z + r7.z;
      r16.xyz = r5.xyw * -r4.yyy + r18.xyz;
      r4.y = 1 / r13.w;
      r6.x = dot(-r18.xyz, r5.xyw);
      r7.w = r4.y * r4.y;
      r13.y = -r6.x * r6.x + 1;
      r7.w = -r7.w * r13.y + 1;
      r13.y = sqrt(r7.w);
      r6.x = r4.y * r6.x + r13.y;
      r7.w = cmp(r7.w >= 0);
      r20.xyz = r6.xxx * r5.xyw;
      r18.xyz = r4.yyy * -r18.xyz + -r20.xyz;
      r18.xyz = r7.www ? r18.xyz : 0;
      r4.y = r13.z * r4.z;
      
      // Fixed GetDimensions
      uint w, h, levels;
      texEnvMap_g.GetDimensions(0, w, h, levels);
      r6.x = levels;
      
      r16.xyz = float3(1,-1,-1) * r16.xyz;
      r6.x = (int)r6.x + -1;
      r6.x = (uint)r6.x;
      r4.y = r6.x * r4.y;
#if OPT_FEAT_CORTAO_GTVBAO
      const float3 cortaoSoReflB = float3(1,-1,-1) * r16.xyz;
#endif
      r16.xyz = texEnvMap_g.SampleLevel(SmplCube_s, r16.xyz, r4.y).xyz;
#if OPT_FEAT_CORTAO_GTVBAO
      if (cortaoSpecOcc) {
        // CORTAO Specular Occlusion (M7): factor the raw cubemap sample before SSR/resolve.
        cortaoSoFactor = FalcomCortaoSpecularOcclusion(r4.x, cortaoSoAxis, FalcomSafeNormalize3(cortaoSoReflB, cortaoSoAxis), saturate(r13.z * r4.z));  // M10: effective roughness; r4.y is a mip level here
        if (shader_injection_data.cortao_specular_strength != 1.0f) cortaoSoFactor = saturate(lerp(1.0, cortaoSoFactor, shader_injection_data.cortao_specular_strength));  // CORTAO M8
        r16.xyz *= cortaoSoFactor;
      }
#endif
      // WRV M3.1: only the reflection tap changes; r18 below is the crystal refraction and keeps the game's cube.
#if OPT_FEAT_WRV
      r16.xyz = WrvSpecularReflection(r16.xyz, v1.xy, wrvSpecTex);
#endif
      r18.xyz = texEnvMap_g.SampleLevel(SmplCube_s, r18.xyz, r4.y).xyz;
      r4.y = cmp(0 < r14.x);
      r6.x = 1 + -abs(r7.z);
      r6.x = max(0, r6.x);
      r6.x = log2(r6.x);
      r6.x = r14.x * r6.x;
      r6.x = exp2(r6.x);
      r4.y = r4.y ? r6.x : 1;
      r20.xyz = r0.xyz * r16.xyz + -r0.xyz;
      r20.xyz = r4.yyy * r20.xyz + r0.xyz;
      r6.x = -r6.y * 0.00392156886 + 1;
      r7.x = r4.y * r6.x + r7.x;
      r6.x = abs(r7.z) * r14.y;
      r6.x = log2(r6.x);
      r6.x = r14.z * r6.x;
      r6.x = exp2(r6.x);
      r14.xyz = r7.xxx * r16.xyz;
      r14.xyz = r14.xyz * r4.yyy;
      r4.y = -r4.z * r13.z + 1;
      r9.xyz = r14.xyz * r4.yyy + r9.xyz;
      r13.yzw = r6.xxx * r18.xyz;
      r21.xyz = r20.xyz * r13.yzw;
    } else {
      r21.xyz = r0.xyz;
    }
  }
  r4.y = ssgiShadowRatio_g * r15.w;
  r13.yzw = sceneShadowColor_g.xyz * r15.xyz + -sceneShadowColor_g.xyz;
  r13.yzw = r4.yyy * r13.yzw + sceneShadowColor_g.xyz;
#if OPT_FEAT_WRV
  r13.yzw *= wrvFillKeep;
#endif
  // CORTAO Occlude Shadow Fill (M6e): the Kai AO tint and weight on the shadow-side fill (r13.yzw = sceneShadowColor_g term)
  // before it joins the sun ramp, so only the shadow side is occluded.
  // CORTAO M8: the fill AO weight, scaled by Shadow Fill AO Strength when it is not 1.
#if OPT_FEAT_CORTAO_GTVBAO
  float cortaoFillK = 1.0 - r4.x;
  if (shader_injection_data.cortao_shadow_fill_strength != 1.0f)
    cortaoFillK = saturate(cortaoFillK * shader_injection_data.cortao_shadow_fill_strength);
  if (cortaoAmbientOnly && shader_injection_data.cortao_shadow_fill > 0.5f) {
    const float3 cortaoFillTint = r15.www * (min(float3(1, 1, 1), r15.xyz) - mapAOColor_g.xyz) + mapAOColor_g.xyz;
    r13.yzw = cortaoFillK * (r13.yzw * cortaoFillTint - r13.yzw) + r13.yzw;
  }
#endif
  r8.xyz = r13.yzw + r8.xyz;
  r8.xyz = min(float3(1,1,1), r8.xyz);
  r13.yzw = r15.xyz + -r12.xyz;
  r12.xyz = r15.www * r13.yzw + r12.xyz;
  r13.yzw = float3(1,1,1) + -r8.xyz;
  r11.xyz = r13.yzw * r11.xyz;
  r8.xyz = r11.www * r11.xyz + r8.xyz;
  r4.y = r7.x * r8.w;
  r11.xyz = float3(1,1,1) + -r8.xyz;
  r8.xyz = r4.yyy * r11.xyz + r8.xyz;
  // ── Colored Shadow Penumbra (Kai — Improved mode only, no Falcom fallback) ──
  if (shader_injection_data.shadow_edge_tint_kai >= 1.0f) {
    float penumbra = 1.0f - 2.0f * abs(r8.w - 0.5f);
    penumbra = saturate(penumbra / shader_injection_data.shadow_penumbra_detection);

    // Vibrancy from surface color (r0.xyz = colorTexture)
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

    // Kai's lightColor_g is a subtle multiplier (near-zero values), not a bright sun color.
    // Blending toward lightVibrancy would mix near-black, and the subsequent
    // *lightColor_g below zeroes out any tint. Use surface vibrance only.
    float3 tintColor = surfaceVibrancy;

    // Apply brightness
    tintColor *= shader_injection_data.shadow_penumbra_color_brightness;
    tintColor = saturate(tintColor);

    // Blend vibrancy color onto the shadow-applied r8.xyz
    float strength = shader_injection_data.shadow_penumbra_color_strength * penumbra;
    r8.xyz = lerp(r8.xyz, tintColor, strength);

    // Debug views
    static const float kDebugHdrScale = 0.05;
    int debugMode = (int)shader_injection_data.shadow_penumbra_debug_view;
    if (debugMode == 1) {
      o0.rgb = float3(penumbra, penumbra, penumbra) * kDebugHdrScale;
      o0.a = 1.0; o1.xyzw = r1.xyzw; return;
    }
    if (debugMode == 2) {
      o0.rgb = tintColor * kDebugHdrScale;
      o0.a = 1.0; o1.xyzw = r1.xyzw; return;
    }
    if (debugMode == 3) {
      o0.rgb = r8.xyz * kDebugHdrScale;
      o0.a = 1.0; o1.xyzw = r1.xyzw; return;
    }
    if (debugMode == 4) {
      o0.rgb = lightColor_g.xyz * 10.0;  // boost for visibility (Kai's sun color is dim)
      o0.a = 1.0; o1.xyzw = r1.xyzw; return;
    }
  }
  // Sun contact shadows apply HERE, to the sun diffuse and before r12.xyz (ambient)
  // is added, gated on real sun visibility. The previous version relied on the CSM
  // having already driven this term to ~0 indoors; it has not, because past the last
  // cascade split the engine clamps rather than falls off and then treats the pixel
  // as lit, so interior surfaces kept a full sun term and contact darkened them.
  // r8.w is the cascade-resolved visibility (shadowMaps.SampleCmpLevelZero at 1146),
  // unwritten through here. shadowSplitDistance_g.y is the outermost split, the same
  // one this shader's own cascade select compares radial distance against at 1284.
#if OPT_FEAT_CUSTOM_BRDF
  if (brdf_use_hammon) {
    r8.xyz *= lerp(float3(1,1,1),
        HammonDiffuseCorrection(brdf_NdotL_sun, brdf_NdotV, brdf_NdotH_sun, brdf_VdotH_sun, brdf_roughness),
        brdf_diffuse_str);
  }
#endif
  // CORTAO Ambient Only (M6c): the game's AO tint and weight on the ambient term (r12: probes + SSGI) instead of the final colour.
#if OPT_FEAT_CORTAO_GTVBAO
  const float3 cortaoAmbientIn = r12.xyz;
  // CORTAO M8: the ambient AO weight, scaled by Ambient AO Strength when it is not 1.
  float cortaoAmbientK = 1.0 - r4.x;
  if (shader_injection_data.cortao_ambient_strength != 1.0f)
    cortaoAmbientK = saturate(cortaoAmbientK * shader_injection_data.cortao_ambient_strength);
  if (cortaoAmbientOnly) {
    const float3 cortaoAoTint = r15.www * (min(float3(1, 1, 1), r15.xyz) - mapAOColor_g.xyz) + mapAOColor_g.xyz;
    r12.xyz = cortaoAmbientK * (r12.xyz * cortaoAoTint - r12.xyz) + r12.xyz;
  }
#endif
#if OPT_FEAT_DEBUG_VIEWS && OPT_FEAT_CORTAO_GTVBAO
  if (GTVBAO_debug_mode_ui == 44u) {
    // CORTAO Combined AO: strongest darkening from ambient, shadow fill and specular occlusion, grey like Final AO.
    const float3 cortaoCombinedTint = r15.www * (min(float3(1, 1, 1), r15.xyz) - mapAOColor_g.xyz) + mapAOColor_g.xyz;
    const float3 cortaoCombinedAmb = cortaoAmbientOnly ? (cortaoCombinedTint - 1.0) * cortaoAmbientK + 1.0 : float3(1.0, 1.0, 1.0);
    const float3 cortaoCombinedFill = (cortaoAmbientOnly && shader_injection_data.cortao_shadow_fill > 0.5f)
        ? (cortaoCombinedTint - 1.0) * cortaoFillK + 1.0 : float3(1.0, 1.0, 1.0);
    const float cortaoCombinedL = min(saturate(dot(cortaoCombinedAmb, float3(0.298999995, 0.587000012, 0.114))), saturate(dot(cortaoCombinedFill, float3(0.298999995, 0.587000012, 0.114))));
    o0.rgb = saturate(min(cortaoCombinedL, cortaoSoFactor)).xxx;
    o0.a = 1.0; o1.xyzw = r1.xyzw; return;
  }
  if (GTVBAO_debug_mode_ui == 43u) {
    // CORTAO Shadow Fill AO (M8): the multiplier applied to the shadow-side fill, grey like Final AO. Neutral when
    // Occlude Shadow Fill is off, so the view shows no AO there.
    const float3 cortaoFillDbgTint = r15.www * (min(float3(1, 1, 1), r15.xyz) - mapAOColor_g.xyz) + mapAOColor_g.xyz;
    const float3 cortaoFillMul = (cortaoAmbientOnly && shader_injection_data.cortao_shadow_fill > 0.5f)
        ? (cortaoFillDbgTint - 1.0) * cortaoFillK + 1.0 : float3(1.0, 1.0, 1.0);
    o0.rgb = saturate(dot(cortaoFillMul, float3(0.298999995, 0.587000012, 0.114))).xxx;
    o0.a = 1.0; o1.xyzw = r1.xyzw; return;
  }
  if (GTVBAO_debug_mode_ui == 42u) {
    // CORTAO Specular Occlusion (M7): the factor applied to the raw cubemap sample, grey like Final AO.
    o0.rgb = saturate(cortaoSoFactor).xxx;
    o0.a = 1.0; o1.xyzw = r1.xyzw; return;
  }
  if (GTVBAO_debug_mode_ui == 41u) {
    // CORTAO Ambient AO (M6f): the multiplier M6c applies to the ambient r12, (tint - 1) * (1 - ao) + 1 with the Kai
    // AO tint (SSGI-weighted mapAOColor_g, same expression as the M6c block), shown as luminance like Final AO.
    const float3 cortaoDbgTint = r15.www * (min(float3(1, 1, 1), r15.xyz) - mapAOColor_g.xyz) + mapAOColor_g.xyz;
    const float3 cortaoAmbientMul = cortaoAmbientOnly ? (cortaoDbgTint - 1.0) * cortaoAmbientK + 1.0 : float3(1.0, 1.0, 1.0);
    o0.rgb = saturate(dot(cortaoAmbientMul, float3(0.298999995, 0.587000012, 0.114))).xxx;
    o0.a = 1.0; o1.xyzw = r1.xyzw; return;
  }
#endif
  r8.xyz = FalcomApplyContactToSun(
      r8.xyz * lightColor_g.xyz, is_character_pixel,
      contactShadowTex.SampleLevel(samPoint_s, v1.xy, 0),
      r8.w, shadowSplitDistance_g.y, csDepthTex, samPoint_s, v1.xy) + r12.xyz;
#if OPT_FEAT_CORTAO_GTVBAO
  r12.xyz = cortaoAmbientIn;  // CORTAO M6c: restore the ambient register
#endif
  r4.y = min(1, r6.w);
  r6.xyw = float3(1,1,1) + -r8.xyz;
  r6.xyw = r4.yyy * r6.xyw + r8.xyz;
  r4.y = 1 + -abs(r7.z);
  r4.y = max(0, r4.y);
  r4.y = r4.y * r10.w;
  r4.y = log2(r4.y);
  r4.y = r9.w * r4.y;
  r4.y = exp2(r4.y);
  r4.y = min(1, r4.y);
  r7.xzw = r10.xyz * r4.yyy + r9.xyz;
#if OPT_FEAT_CONTACT_SHADOWS
  // -- Local contact shadows (customshaders/shadows/contact_local.cs_5_0.hlsl): x point, z spot share of the lamp light the march
  // blocks; 0 = the game's behaviour. The material path (r19.y) picks Point/Spot or Env Point/Env Spot.
  float2 csLocalShare = float2(0, 0);
  if (shader_injection_data.cs_contact_local_bound > 0.5f) {
    csLocalShare = csLocalContactTex.SampleLevel(samPoint_s, v1.xy, 0).xz;
  }
  const float csLocalStrength = saturate(shader_injection_data.cs_contact_local_strength);
  const bool csLocalPointOn = (r19.y != 0 ? shader_injection_data.cs_contact_local_point
                                          : shader_injection_data.cs_contact_local_env_point) > 0.5f;
  const bool csLocalSpotOn = (r19.y != 0 ? shader_injection_data.cs_contact_local_spot
                                         : shader_injection_data.cs_contact_local_env_spot) > 0.5f;
  const float csLocalPointVis = csLocalPointOn ? 1.0 - csLocalShare.x * csLocalStrength : 1.0;
  const float csLocalSpotVis = csLocalSpotOn ? 1.0 - csLocalShare.y * csLocalStrength : 1.0;
#else
  const float csLocalPointVis = 1.0;
  const float csLocalSpotVis = 1.0;
#endif
#if OPT_FEAT_EXT_POINT_SHADOWS
  const bool extPointDebug = shader_injection_data.ext_point_shadow_debug >= 0.5f;
  const bool extPointBound = shader_injection_data.ext_point_shadow_bound >= 0.5f;
  const float extPointCameraDist = extPointBound ? length(r2.xyz - FalcomCameraWorldPosition()) : 0.0;
  const float extPointDistanceFade = extPointBound ? FalcomCubeDistanceFade(extPointCameraDist) : 0.0;
  const bool extPointActive =
      extPointBound && ((extPointDistanceFade > 0.0 && shader_injection_data.ext_point_shadow_strength > 0.0) || extPointDebug);
#endif
  if (r19.y != 0) {
    r4.y = lightIndices_g[r5.z].pointLightCount;
    r4.y = min(63, (uint)r4.y);
    r8.xyz = float3(0,0,0);
    r9.xyz = float3(0,0,0);
    r4.z = 0;
    while (true) {
      r9.w = cmp((uint)r4.z >= (uint)r4.y);
      if (r9.w != 0) break;
      
      // Fixed dynamic lookup:
      int lightIdx = lightIndices_g[r5.z].pointLightIndices[r4.z];
      
      r10.x = dynamicLights_g[lightIdx].pos.x;
      r10.y = dynamicLights_g[lightIdx].pos.y;
      r10.z = dynamicLights_g[lightIdx].pos.z;
      r10.xyz = r10.xyz + -r2.xyz;
      r10.w = dot(r10.xyz, r10.xyz);
      r11.x = sqrt(r10.w);
      r11.y = dynamicLights_g[lightIdx].radiusInv;
      r11.x = r11.x * r11.y;
      r11.y = dynamicLights_g[lightIdx].attenuation;
      r11.x = log2(abs(r11.x));
      r11.x = r11.y * r11.x;
      r11.x = exp2(r11.x);
      r11.x = 1 + -r11.x;
      r11.x = max(0, r11.x);
      r11.y = cmp(0 < r11.x);
      if (r11.y != 0) {
        r10.w = rsqrt(r10.w);
        r10.xyz = r10.xyz * r10.www;
        r10.w = dynamicLights_g[lightIdx].translucency;
        r11.y = dot(r10.xyz, r5.xyw);
        r10.w = max(r11.y, r10.w);
        r10.w = r11.x * r10.w;
        float brdf_rawDistAtten_pt = r11.x;
        r11.x = dynamicLights_g[lightIdx].color.x;
        r11.y = dynamicLights_g[lightIdx].color.y;
        r11.z = dynamicLights_g[lightIdx].color.z;
        // Extended Shadows cube shadow: it takes over this lamp's local contact term where it covers the lamp (M5.6b).
        // Zero diffuse attenuation or zero lamp colour leaves this lamp no diffuse and no specular light: skip the cube
        // filter for it, except in the Debug View that shows every matched slot.
#if OPT_FEAT_EXT_POINT_SHADOWS
        float extPointCoverage = 0.0;
        float extPointVis = 1.0;
        if (extPointActive && ((r10.w != 0.0 && any(r11.xyz != 0.0)) || shader_injection_data.ext_point_shadow_debug >= 0.5f)) {
          extPointVis = FalcomExtPointShadow(dynamicLights_g[lightIdx].pos, r2.xyz, cortaoSurfaceN, (uint)lightIdx,
                                             extCubeRecordSlot_g, extPointRotation, extPointCameraDist, extPointDistanceFade,
                                             extCubeLights_g, extCubeDepth_g, samPoint_s, extCubeCmpSampler_g,
                                             extPointShadowDebug, extPointCoverage);
        }
#else
        const float extPointCoverage = 0.0;
        const float extPointVis = 1.0;
#endif
        r11.xyz *= lerp(csLocalPointVis, 1.0, extPointCoverage) * extPointVis;
        // Save light direction before H computation for NdotL
        float3 brdf_pt_L = r10.xyz;
#if OPT_FEAT_CUSTOM_BRDF
        float brdf_NdotL_pt = saturate(dot(brdf_N, brdf_pt_L));
#endif
        float3 brdf_H_pt = normalize(brdf_V + brdf_pt_L);
        float brdf_NdotH_pt = saturate(dot(brdf_H_pt, brdf_N));
#if OPT_FEAT_CUSTOM_BRDF
        float brdf_VdotH_pt = saturate(dot(brdf_V, brdf_H_pt));
#endif
        float3 brdf_vanilla_diffuse_pt = r11.xyz * r10.www;
#if OPT_FEAT_CUSTOM_BRDF
        if (brdf_use_hammon) {
          brdf_vanilla_diffuse_pt *= lerp(float3(1,1,1),
              HammonDiffuseCorrection(brdf_NdotL_pt, brdf_NdotV, brdf_NdotH_pt, brdf_VdotH_pt, brdf_roughness),
              brdf_diffuse_str);
        }
#endif
        r9.xyz = brdf_vanilla_diffuse_pt + r9.xyz;
        r12.x = dynamicLights_g[lightIdx].specularIntensity;
        r12.y = dynamicLights_g[lightIdx].specularGlossiness;
        float brdf_gloss_pt = max(r12.y * r6.z, 0.001f);
        float brdf_blinn_pt = exp2(log2(brdf_NdotH_pt) * brdf_gloss_pt);
        float3 brdf_spec_pt = brdf_blinn_pt * r10.www;
#if OPT_FEAT_CUSTOM_BRDF
        if (brdf_use_ggx) {
          float brdf_rough_pt = clamp(min(brdf_roughness, pow(2.0f / (brdf_gloss_pt + 2.0f), 0.25f)), 0.08f, 1.0f);
          float3 brdf_ggx_pt = GGX_Specular(brdf_NdotH_pt, brdf_NdotV, brdf_NdotL_pt, brdf_VdotH_pt, brdf_rough_pt, brdf_F0);
          brdf_ggx_pt *= MultiScatterCompensation(brdf_NdotV, brdf_NdotL_pt, brdf_rough_pt, brdf_F0);
          brdf_spec_pt = lerp(brdf_spec_pt,
                              SoftClampSpecular(brdf_ggx_pt * (brdf_rawDistAtten_pt * brdf_NdotL_pt), brdf_specular_peak),
                              brdf_specular_str);
        }
#endif
        r10.xyz = r11.xyz * brdf_spec_pt;
        r8.xyz = r10.xyz * r12.xxx + r8.xyz;
      }
      r4.z = (int)r4.z + 1;
    }
    r9.xyz = r9.xyz * r12.www + r6.xyw;
    r4.y = lightIndices_g[r5.z].spotLightCount;
    r4.y = min(63, (uint)r4.y);
    r10.xyz = r8.xyz;
    r11.xyz = float3(0,0,0);
    r4.z = 0;
    while (true) {
      r9.w = cmp((uint)r4.z >= (uint)r4.y);
      if (r9.w != 0) break;
      
      // Fixed dynamic lookup:
      int lightIdx = lightIndices_g[r5.z].spotLightIndices[r4.z];
      
      r12.x = dynamicLights_g[lightIdx].pos.x;
      r12.y = dynamicLights_g[lightIdx].pos.y;
      r12.z = dynamicLights_g[lightIdx].pos.z;
      r12.xyz = r12.xyz + -r2.xyz;
      r10.w = dot(r12.xyz, r12.xyz);
      r11.w = rsqrt(r10.w);
      r12.xyz = r12.xyz * r11.www;
      r16.x = dynamicLights_g[lightIdx].vec.x;
      r16.y = dynamicLights_g[lightIdx].vec.y;
      r16.z = dynamicLights_g[lightIdx].vec.z;
      r16.w = dynamicLights_g[lightIdx].spotAngleInv;
      r11.w = dot(r12.xyz, r16.xyz);
      r11.w = max(0, r11.w);
      r11.w = 1 + -r11.w;
      r11.w = r11.w * r16.w;
      r13.y = dynamicLights_g[lightIdx].attenuationAngle;
      r11.w = log2(r11.w);
      r11.w = r13.y * r11.w;
      r11.w = exp2(r11.w);
      r11.w = 1 + -r11.w;
      r11.w = max(0, r11.w);
      r13.y = cmp(0 < r11.w);
      if (r13.y != 0) {
        r10.w = sqrt(r10.w);
        r13.y = dynamicLights_g[lightIdx].radiusInv;
        r10.w = r13.y * r10.w;
        r13.y = dynamicLights_g[lightIdx].attenuation;
        r10.w = log2(abs(r10.w));
        r10.w = r13.y * r10.w;
        r10.w = exp2(r10.w);
        r10.w = 1 + -r10.w;
        r10.w = max(0, r10.w);
        r10.w = r11.w * r10.w;
        r11.w = cmp(0 < r10.w);
        if (r11.w != 0) {
          r13.y = dynamicLights_g[lightIdx].translucency;
          r13.z = dynamicLights_g[lightIdx].shadowmapIndex;
          r11.w = cmp((int)r13.z != -1);
          if (r11.w != 0) {
            r16.xyzw = spotShadowMatrices_g[r13.z]._m00_m10_m20_m30;
            r18.xyzw = spotShadowMatrices_g[r13.z]._m01_m11_m21_m31;
            r20.xyzw = spotShadowMatrices_g[r13.z]._m02_m12_m22_m32;
            r22.xyzw = spotShadowMatrices_g[r13.z]._m03_m13_m23_m33;
            r14.x = dot(r2.xyzw, r16.xyzw);
            r14.y = dot(r2.xyzw, r18.xyzw);
            r14.z = dot(r2.xyzw, r20.xyzw);
            r11.w = dot(r2.xyzw, r22.xyzw);
            r16.xyz = r14.xyz / r11.www;
            r16.w = (uint)r13.z;
            r11.w = spotShadowMaps.SampleCmpLevelZero(SmplShadow_s, r16.xyw, r16.z).x;
            r14.xyz = float3(0.00244140625,0,0) + r16.xyw;
            r13.z = spotShadowMaps.SampleCmpLevelZero(SmplShadow_s, r14.xyz, r16.z).x;
            r13.z = 0.200000003 * r13.z;
            r11.w = r11.w * 0.200000003 + r13.z;
            r14.xyz = float3(-0.00244140625,0,0) + r16.xyw;
            r13.z = spotShadowMaps.SampleCmpLevelZero(SmplShadow_s, r14.xyz, r16.z).x;
            r11.w = r13.z * 0.200000003 + r11.w;
            r14.xyz = float3(0,0.00244140625,0) + r16.xyw;
            r13.z = spotShadowMaps.SampleCmpLevelZero(SmplShadow_s, r14.xyz, r16.z).x;
            r11.w = r13.z * 0.200000003 + r11.w;
            r14.xyz = float3(0,-0.00244140625,0) + r16.xyw;
            r13.z = spotShadowMaps.SampleCmpLevelZero(SmplShadow_s, r14.xyz, r16.z).x;
            r11.w = r13.z * 0.200000003 + r11.w;
            r10.w = r11.w * r10.w;
          }
          r11.w = dot(r12.xyz, r5.xyw);
        r11.w = max(r13.y, r11.w);
        float brdf_specAtten_sp = r10.w;
        r10.w = r11.w * r10.w;
        r13.y = dynamicLights_g[lightIdx].color.x;
          r13.z = dynamicLights_g[lightIdx].color.y;
          r13.w = dynamicLights_g[lightIdx].color.z;
          r13.yzw *= csLocalSpotVis;
          // Save light direction before H computation for NdotL
          float3 brdf_sp_L = r12.xyz;
#if OPT_FEAT_CUSTOM_BRDF
          float brdf_NdotL_sp = saturate(dot(brdf_N, brdf_sp_L));
#endif
          float3 brdf_H_sp = normalize(brdf_V + brdf_sp_L);
          float brdf_NdotH_sp = saturate(dot(brdf_H_sp, brdf_N));
#if OPT_FEAT_CUSTOM_BRDF
          float brdf_VdotH_sp = saturate(dot(brdf_V, brdf_H_sp));
#endif
          float3 brdf_vanilla_diffuse_sp = r13.yzw * r10.www;
#if OPT_FEAT_CUSTOM_BRDF
          if (brdf_use_hammon) {
            brdf_vanilla_diffuse_sp *= lerp(float3(1,1,1),
                HammonDiffuseCorrection(brdf_NdotL_sp, brdf_NdotV, brdf_NdotH_sp, brdf_VdotH_sp, brdf_roughness),
                brdf_diffuse_str);
          }
#endif
          r11.xyz = brdf_vanilla_diffuse_sp + r11.xyz;
          r14.x = dynamicLights_g[lightIdx].specularIntensity;
          r14.y = dynamicLights_g[lightIdx].specularGlossiness;
          float brdf_gloss_sp = max(r14.y * r6.z, 0.001f);
          float brdf_blinn_sp = exp2(log2(brdf_NdotH_sp) * brdf_gloss_sp);
          float3 brdf_spec_sp = brdf_blinn_sp * r10.www;
#if OPT_FEAT_CUSTOM_BRDF
          if (brdf_use_ggx) {
            float brdf_rough_sp = clamp(min(brdf_roughness, pow(2.0f / (brdf_gloss_sp + 2.0f), 0.25f)), 0.08f, 1.0f);
            float3 brdf_ggx_sp = GGX_Specular(brdf_NdotH_sp, brdf_NdotV, brdf_NdotL_sp, brdf_VdotH_sp, brdf_rough_sp, brdf_F0);
            brdf_ggx_sp *= MultiScatterCompensation(brdf_NdotV, brdf_NdotL_sp, brdf_rough_sp, brdf_F0);
            brdf_spec_sp = lerp(brdf_spec_sp,
                                SoftClampSpecular(brdf_ggx_sp * (brdf_specAtten_sp * brdf_NdotL_sp), brdf_specular_peak),
                                brdf_specular_str);
          }
#endif
          r12.xyz = r13.yzw * brdf_spec_sp;
          r10.xyz = r12.xyz * r14.xxx + r10.xyz;
        }
      }
      r4.z = (int)r4.z + 1;
    }
    r8.xyz = r11.xyz * r12.www + r9.xyz;
    r7.xzw = r10.xyz * r12.www + r7.xzw;
  } else {
    r3.y = lightIndices_g[r5.z].pointLightCount;
    r3.y = min(63, (uint)r3.y);
    r9.xyzw = float4(0,0,0,0);
    while (true) {
      r4.y = cmp((uint)r9.w >= (uint)r3.y);
      if (r4.y != 0) break;
      
      // Fixed dynamic lookup:
      int lightIdx = lightIndices_g[r5.z].pointLightIndices[r9.w];
      
      r10.x = dynamicLights_g[lightIdx].pos.x;
      r10.y = dynamicLights_g[lightIdx].pos.y;
      r10.z = dynamicLights_g[lightIdx].pos.z;
      r10.xyz = r10.xyz + -r2.xyz;
      r4.z = dot(r10.xyz, r10.xyz);
      r6.z = sqrt(r4.z);
      r10.w = dynamicLights_g[lightIdx].radiusInv;
      r6.z = r10.w * r6.z;
      r10.w = dynamicLights_g[lightIdx].attenuation;
      r6.z = log2(abs(r6.z));
      r6.z = r10.w * r6.z;
      r6.z = exp2(r6.z);
      r6.z = 1 + -r6.z;
      r6.z = max(0, r6.z);
      r10.w = cmp(0 < r6.z);
      if (r10.w != 0) {
        r10.w = dynamicLights_g[lightIdx].translucency;
        r4.z = rsqrt(r4.z);
        r10.xyz = r10.xyz * r4.zzz;
        r4.z = dot(r10.xyz, r5.xyw);
#if OPT_FEAT_CUSTOM_BRDF
        float brdf_rawNdotL_pt_env = r4.z;
#endif
        r4.z = max(r10.w, r4.z);
#if OPT_FEAT_CUSTOM_BRDF
        float3 brdf_H_pt_env = normalize(brdf_V + r10.xyz);
        float brdf_NdotH_pt_env = saturate(dot(brdf_H_pt_env, brdf_N));
        float brdf_VdotH_pt_env = saturate(dot(brdf_V, brdf_H_pt_env));
#endif
        r10.x = dynamicLights_g[lightIdx].color.x;
        r10.y = dynamicLights_g[lightIdx].color.y;
        r10.z = dynamicLights_g[lightIdx].color.z;
        // Extended Shadows cube shadow: it takes over this lamp's local contact term where it covers the lamp (M5.6b).
        // Zero diffuse attenuation or zero lamp colour leaves this lamp no diffuse and no specular light: skip the cube
        // filter for it, except in the Debug View that shows every matched slot.
#if OPT_FEAT_EXT_POINT_SHADOWS
        float extPointCoverage = 0.0;
        float extPointVis = 1.0;
        if (extPointActive && ((r4.z != 0.0 && any(r10.xyz != 0.0)) || shader_injection_data.ext_point_shadow_debug >= 0.5f)) {
          extPointVis = FalcomExtPointShadow(dynamicLights_g[lightIdx].pos, r2.xyz, cortaoSurfaceN, (uint)lightIdx,
                                             extCubeRecordSlot_g, extPointRotation, extPointCameraDist, extPointDistanceFade,
                                             extCubeLights_g, extCubeDepth_g, samPoint_s, extCubeCmpSampler_g,
                                             extPointShadowDebug, extPointCoverage);
        }
#else
        const float extPointCoverage = 0.0;
        const float extPointVis = 1.0;
#endif
        r10.xyz *= lerp(csLocalPointVis, 1.0, extPointCoverage) * extPointVis;
        r10.xyz = r10.xyz * r6.zzz;
        float3 brdf_vanilla_diffuse_pt_env = r10.xyz * r4.zzz;
#if OPT_FEAT_CUSTOM_BRDF
        if (brdf_use_hammon) {
          brdf_vanilla_diffuse_pt_env *= lerp(float3(1,1,1),
              HammonDiffuseCorrection(saturate(brdf_rawNdotL_pt_env), brdf_NdotV, brdf_NdotH_pt_env, brdf_VdotH_pt_env, brdf_roughness),
              brdf_diffuse_str);
        }
#endif
        r9.xyz = brdf_vanilla_diffuse_pt_env + r9.xyz;
      }
      r9.w = (int)r9.w + 1;
    }
    r6.xyz = r9.xyz * r12.www + r6.xyw;
    r3.y = lightIndices_g[r5.z].spotLightCount;
    r3.y = min(63, (uint)r3.y);
    r9.xyzw = float4(0,0,0,0);
    while (true) {
      r4.y = cmp((uint)r9.w >= (uint)r3.y);
      if (r4.y != 0) break;
      
      // Fixed dynamic lookup:
      int lightIdx = lightIndices_g[r5.z].spotLightIndices[r9.w];
      
      r10.x = dynamicLights_g[lightIdx].pos.x;
      r10.y = dynamicLights_g[lightIdx].pos.y;
      r10.z = dynamicLights_g[lightIdx].pos.z;
      r10.xyz = r10.xyz + -r2.xyz;
      r4.z = dot(r10.xyz, r10.xyz);
      r6.w = rsqrt(r4.z);
      r10.xyz = r10.xyz * r6.www;
      r11.x = dynamicLights_g[lightIdx].vec.x;
      r11.y = dynamicLights_g[lightIdx].vec.y;
      r11.z = dynamicLights_g[lightIdx].vec.z;
      r11.w = dynamicLights_g[lightIdx].spotAngleInv;
      r6.w = dot(r10.xyz, r11.xyz);
      r6.w = max(0, r6.w);
      r6.w = 1 + -r6.w;
      r6.w = r6.w * r11.w;
      r10.w = dynamicLights_g[lightIdx].attenuationAngle;
      r6.w = log2(r6.w);
      r6.w = r10.w * r6.w;
      r6.w = exp2(r6.w);
      r6.w = 1 + -r6.w;
      r6.w = max(0, r6.w);
      r10.w = cmp(0 < r6.w);
      if (r10.w != 0) {
        r4.z = sqrt(r4.z);
        r10.w = dynamicLights_g[lightIdx].radiusInv;
        r4.z = r10.w * r4.z;
        r10.w = dynamicLights_g[lightIdx].attenuation;
        r4.z = log2(abs(r4.z));
        r4.z = r10.w * r4.z;
        r4.z = exp2(r4.z);
        r4.z = 1 + -r4.z;
        r4.z = max(0, r4.z);
        r4.z = r6.w * r4.z;
        r6.w = cmp(0 < r4.z);
        if (r6.w != 0) {
          r11.x = dynamicLights_g[lightIdx].translucency;
          r11.y = dynamicLights_g[lightIdx].shadowmapIndex;
          r6.w = cmp((int)r11.y != -1);
          if (r6.w != 0) {
            r16.xyzw = spotShadowMatrices_g[r11.y]._m00_m10_m20_m30;
            r17.xyzw = spotShadowMatrices_g[r11.y]._m01_m11_m21_m31;
            r18.xyzw = spotShadowMatrices_g[r11.y]._m02_m12_m22_m32;
            r20.xyzw = spotShadowMatrices_g[r11.y]._m03_m13_m23_m33;
            r12.x = dot(r2.xyzw, r16.xyzw);
            r12.y = dot(r2.xyzw, r17.xyzw);
            r12.z = dot(r2.xyzw, r18.xyzw);
            r6.w = dot(r2.xyzw, r20.xyzw);
            r16.xyz = r12.xyz / r6.www;
            r16.w = (uint)r11.y;
            r6.w = spotShadowMaps.SampleCmpLevelZero(SmplShadow_s, r16.xyw, r16.z).x;
            r11.yzw = float3(0.00244140625,0,0) + r16.xyw;
            r10.w = spotShadowMaps.SampleCmpLevelZero(SmplShadow_s, r11.yzw, r16.z).x;
            r10.w = 0.200000003 * r10.w;
            r6.w = r6.w * 0.200000003 + r10.w;
            r11.yzw = float3(-0.00244140625,0,0) + r16.xyw;
            r10.w = spotShadowMaps.SampleCmpLevelZero(SmplShadow_s, r11.yzw, r16.z).x;
            r6.w = r10.w * 0.200000003 + r6.w;
            r11.yzw = float3(0,0.00244140625,0) + r16.xyw;
            r10.w = spotShadowMaps.SampleCmpLevelZero(SmplShadow_s, r11.yzw, r16.z).x;
            r6.w = r10.w * 0.200000003 + r6.w;
            r11.yzw = float3(0,-0.00244140625,0) + r16.xyw;
            r10.w = spotShadowMaps.SampleCmpLevelZero(SmplShadow_s, r11.yzw, r16.z).x;
            r6.w = r10.w * 0.200000003 + r6.w;
            r4.z = r6.w * r4.z;
          }
          r6.w = dot(r10.xyz, r5.xyw);
#if OPT_FEAT_CUSTOM_BRDF
          float brdf_rawNdotL_sp_env = r6.w;
#endif
          r6.w = max(r11.x, r6.w);
#if OPT_FEAT_CUSTOM_BRDF
          float3 brdf_H_sp_env = normalize(brdf_V + r10.xyz);
          float brdf_NdotH_sp_env = saturate(dot(brdf_H_sp_env, brdf_N));
          float brdf_VdotH_sp_env = saturate(dot(brdf_V, brdf_H_sp_env));
#endif
          r10.x = dynamicLights_g[lightIdx].color.x;
          r10.y = dynamicLights_g[lightIdx].color.y;
          r10.z = dynamicLights_g[lightIdx].color.z;
          r10.xyz *= csLocalSpotVis;
          r10.xyz = r10.xyz * r4.zzz;
          float3 brdf_vanilla_diffuse_sp_env = r10.xyz * r6.www;
#if OPT_FEAT_CUSTOM_BRDF
          if (brdf_use_hammon) {
            brdf_vanilla_diffuse_sp_env *= lerp(float3(1,1,1),
                HammonDiffuseCorrection(saturate(brdf_rawNdotL_sp_env), brdf_NdotV, brdf_NdotH_sp_env, brdf_VdotH_sp_env, brdf_roughness),
                brdf_diffuse_str);
          }
#endif
          r9.xyz = brdf_vanilla_diffuse_sp_env + r9.xyz;
        }
      }
      r9.w = (int)r9.w + 1;
    }
    r8.xyz = r9.xyz * r12.www + r6.xyz;
  }
  r5.xyz = r7.xzw * r7.yyy;
  // ── Character dynamic light suppression ──
  if (is_character_pixel && shader_injection_data.character_light_strength > 0.001f) {
    r8.xyz *= (1.0 - shader_injection_data.character_light_strength);
  }
  r5.xyz = r21.xyz * r8.xyz + r5.xyz;
  r3.y = cmp(0 < r1.y);
  r0.x = dot(r0.xyz, float3(0.298999995,0.587000012,0.114));
  r0.x = r0.x + -r1.y;
  r0.x = max(0, r0.x);
  r0.x = r0.x / r1.y;
  r0.x = min(1, r0.x);
  r0.x = r3.y ? r0.x : 1;
  r0.y = r14.w * r3.z;
  r0.x = r0.y * r0.x;
  r0.y = -1 + r8.w;
  r0.y = r1.z * r0.y + 1;
  r0.x = r0.x * r0.y;
  r6.xyz = min(float3(1,1,1), r15.xyz);
  r6.xyz = -mapAOColor_g.xyz + r6.xyz;
  r6.xyz = r15.www * r6.xyz + mapAOColor_g.xyz;
  r0.y = 1 + -r4.x;
#if OPT_FEAT_CORTAO_GTVBAO
  if (cortaoAmbientOnly) r0.y = 0.0;  // CORTAO M6c: AO already applied to the ambient term
#endif
  r4.xyz = r5.xyz * r6.xyz + -r5.xyz;
  r4.xyz = r0.yyy * r4.xyz + r5.xyz;
  // The old Env SSS block that used to sit here multiplied r4.xyz by the
  // raymarched shadow from ssaoTexture.z. That is now the Contact Shadow
  // compute term, applied with the environment/character split at the output
  // site below -- once, for every game, instead of per game and per pixel here.

  r0.y = -fogNearDistance_g + -r4.w;
  r0.y = saturate(fogFadeRangeInv_g * r0.y);
  r0.z = -fogHeight_g + r2.y;
  r0.z = saturate(fogHeightRangeInv_g * r0.z);
  r0.y = r0.y * r0.z;
  r0.z = fogIntensity_g * r0.y;
  r0.w = (int)r0.w & 16;
  r1.y = -r3.x * 0.00392156886 + 1;
  r0.w = r0.w ? r1.y : 1;
  r0.z = r0.z * r13.x;
  r0.z = r0.z * r0.w;
  const float kaiFogKeep = 1.0 - r0.z;
  r3.xyz = fogColor_g.xyz + -r4.xyz;
  r3.xyz = r0.zzz * r3.xyz + r4.xyz;
  if (exp_fog_color_correction_enabled) {
    float3 exp_fog_fade = r0.zzz * (fogColor_g.xyz - r4.xyz);
    float exp_fog_hdr_norm = max(max(r4.x, max(r4.y, r4.z)), 1.0);
    r3.xyz = renodx::rendering::FogColorCorrection(
        r4.xyz / exp_fog_hdr_norm,
        exp_fog_fade / exp_fog_hdr_norm,
        exp_fog_hue,
        exp_fog_chrominance,
        exp_fog_avg_brightness,
        exp_fog_min_brightness,
          exp_fog_min_chroma_change,
          exp_fog_max_chroma_change,
          exp_fog_lightness_strength,
        exp_fog_color_correction_strength) * exp_fog_hdr_norm;
  }
  float3 kaiExtinction = float3(1, 1, 1);
  r0.z = (int)r1.x & 64;
  r0.z = cmp((int)r0.z == 0);
  r0.w = cmp(0 != isEnableSky_g);
  r0.z = r0.w ? r0.z : 0;
  if (r0.z != 0) {
    r0.z = -r4.w / skyLutCameraFarClip_g;
    r1.xy = invVPSize_g.xy * v0.xy;
    r0.z = -skyLutNearOverFarClip_g + r0.z;
    r0.w = -skyLutNearOverFarClip_g + 1;
    r1.z = r0.z / r0.w;
    r4.xyz = atmosphereInscatterLUT.SampleLevel(samLinear_s, r1.xyz, 0).xyz;
    r1.xyz = atmosphereExtinctionLUT.SampleLevel(samLinear_s, r1.xyz, 0).xyz;
    kaiExtinction = r1.xyz;
    r3.xyz = r3.xyz * r1.xyz + r4.xyz;
  }
  if (outlineShapeCount_g != 0) {
    r0.zw = -outlineShapeMaskUVParam_g.xy + r2.xz;
    r0.zw = outlineShapeMaskUVParam_g.zw * r0.zw;
    r1.xy = cmp(r0.zw >= float2(0,0));
    r1.x = r1.y ? r1.x : 0;
    r1.yz = cmp(float2(1,1) >= r0.zw);
    r1.y = r1.z ? r1.y : 0;
    r1.x = r1.y ? r1.x : 0;
    if (r1.x != 0) {
      r0.z = outlineShapeMask.SampleLevel(samLinear_s, r0.zw, 0).x;
    } else {
      r0.z = 1;
    }
    r2.w = 1;
    r1.xyz = r3.xyz;
    r0.w = 0;
    while (true) {
      r4.x = cmp((uint)r0.w >= outlineShapeCount_g);
      if (r4.x != 0) break;
      r4.x = outlineShapes_g[r0.w].radius;
      r4.y = outlineShapes_g[r0.w].height_base;
      r4.z = outlineShapes_g[r0.w].height_width;
      r4.w = outlineShapes_g[r0.w].height_gradation_width;
      r4.y = -r4.y + r2.y;
      r5.x = cmp(r4.z >= abs(r4.y));
      if (r5.x != 0) {
        r5.x = outlineShapes_g[r0.w].mtx._m00;
        r5.y = outlineShapes_g[r0.w].mtx._m10;
        r5.z = outlineShapes_g[r0.w].mtx._m20;
        r5.w = outlineShapes_g[r0.w].mtx._m30;
        r6.x = outlineShapes_g[r0.w].mtx._m02;
        r6.y = outlineShapes_g[r0.w].mtx._m32;
        r6.z = outlineShapes_g[r0.w].mtx._m12;
        r6.w = outlineShapes_g[r0.w].mtx._m22;
        r7.x = outlineShapes_g[r0.w].color.x;
        r7.y = outlineShapes_g[r0.w].color.y;
        r7.z = outlineShapes_g[r0.w].color.z;
        r7.w = outlineShapes_g[r0.w].color.w;
        r8.x = outlineShapes_g[r0.w].gradation_size.x;
        r8.y = outlineShapes_g[r0.w].gradation_size.y;
        r8.z = outlineShapes_g[r0.w].gradation_sharpness;
        r8.w = outlineShapes_g[r0.w].type;
        r9.x = abs(r4.y) + r4.w;
        r9.x = cmp(r4.z < r9.x);
        r4.y = r4.z + -abs(r4.y);
        r4.y = r4.y / r4.w;
        r4.y = r9.x ? r4.y : 1;
        if (r8.w == 0) {
          r6.x = r5.w;
          r4.zw = -r6.xy + r2.xz;
          r4.z = dot(r4.zw, r4.zw);
          r4.z = sqrt(r4.z);
          r4.w = cmp(r4.x < r4.z);
          r9.x = -r8.x + r4.x;
          r9.y = cmp(r4.z >= r9.x);
          r9.z = ~(int)r9.y;
          r4.z = -r9.x + r4.z;
          r4.z = r4.z / r8.x;
          r4.z = r9.y ? r4.z : 0;
          r4.z = r4.w ? 0 : r4.z;
          r4.w = (int)r4.w | (int)r9.z;
        } else {
          r9.x = cmp((int)r8.w == 1);
          if (r9.x != 0) {
            r9.x = outlineShapes_g[r0.w].fan_angle;
            r6.xz = r5.wz;
            r9.yz = -r6.xy + r2.xz;
            r9.w = dot(r9.yz, r9.yz);
            r10.x = sqrt(r9.w);
            r10.y = cmp(r4.x < r10.x);
            r4.x = -r8.x + r4.x;
            r9.w = rsqrt(r9.w);
            r9.yz = r9.yz * r9.ww;
            r9.y = dot(r6.zw, r9.yz);
            r9.z = 1 + -abs(r9.y);
            r9.z = sqrt(r9.z);
            r9.w = abs(r9.y) * -0.0187292993 + 0.0742610022;
            r9.w = r9.w * abs(r9.y) + -0.212114394;
            r9.w = r9.w * abs(r9.y) + 1.57072878;
            r10.z = r9.w * r9.z;
            r10.z = r10.z * -2 + 3.14159274;
            r9.y = cmp(r9.y < -r9.y);
            r9.y = r9.y ? r10.z : 0;
            r9.y = r9.w * r9.z + r9.y;
            r9.z = cmp(r9.x >= r9.y);
            r9.w = ~(int)r9.z;
            r10.z = 6.28318548 * r10.x;
            r9.xy = r10.zz * r9.xy;
            r9.y = 0.159154937 * r9.y;
            r9.x = r9.x * 0.159154937 + -r9.y;
            r9.x = r9.x / r8.x;
            r9.x = min(1, r9.x);
            r9.x = 1 + -r9.x;
            r4.x = r10.x + -r4.x;
            r4.x = r4.x / r8.x;
            r4.x = min(1, r4.x);
            r4.x = max(r9.x, r4.x);
            r4.x = r9.z ? r4.x : 0;
            r4.z = r10.y ? 0 : r4.x;
            r4.w = (int)r10.y | (int)r9.w;
          } else {
            r4.x = cmp((int)r8.w == 2);
            r5.x = dot(r2.xyzw, r5.xyzw);
            r5.y = dot(r2.xwyz, r6.xyzw);
            r5.zw = cmp(r5.xy < float2(0.5,0.5));
            r5.z = r5.w ? r5.z : 0;
            r6.xy = cmp(float2(-0.5,-0.5) < r5.xy);
            r5.w = r6.y ? r6.x : 0;
            r5.z = r5.w ? r5.z : 0;
            r6.xy = float2(0.5,0.5) + -r8.xy;
            r6.zw = cmp(abs(r5.xy) < r6.xy);
            r5.w = r6.w ? r6.z : 0;
            r5.xy = -r6.xy + abs(r5.xy);
            r5.xy = r5.xy / r8.xy;
            r5.x = max(r5.x, r5.y);
            r5.x = r5.w ? 0 : r5.x;
            r5.x = r5.z ? r5.x : 0;
            r5.y = r5.z ? r5.w : -1;
            r4.zw = r4.xx ? r5.xy : 0;
          }
        }
        r4.x = log2(r4.z);
        r4.x = r8.z * r4.x;
        r4.x = exp2(r4.x);
        r4.x = r4.x * r7.w;
        r4.x = r4.x * r0.z;
        r7.w = r4.x * r4.y;
        r4.xyzw = r4.wwww ? float4(0,0,0,0) : r7.xyzw;
      } else {
        r4.xyzw = float4(0,0,0,0);
      }
      r4.xyz = r4.xyz + -r1.xyz;
      r1.xyz = r4.www * r4.xyz + r1.xyz;
      r0.w = (int)r0.w + 1;
    }
    r3.xyz = r1.xyz;
  }
  r0.y = -r0.y * fogIntensity_g + 1;
  r0.y = r1.w * r0.y;
  r0.z = 65.5350037 * r3.w;
  r0.z = (uint)r0.z;
  o1.x = min(0x0000ffff, (uint)r0.z);
  r0.y = 255 * r0.y;
  r0.y = (uint)r0.y;
  r0.y = min(255, (uint)r0.y);
  o1.y = mad((int)r0.y, 256, (int)r0.y);
  r0.x = saturate(0.100000001 * r0.x);
  r0.x = 255 * r0.x;
  r0.x = (uint)r0.x;
  o1.w = r19.w ? r0.x : 0;

#if OPT_FEAT_VBGI
  // --- In-Shader Character SSGI Composite ---
  if (shader_injection_data.char_gi_enabled >= 0.5) {
    static const float3 CHARGI_LUMA = float3(0.299, 0.587, 0.114);
    float chargi_char_mask = chargi_is_character ? 1.0 : 0.0;

    // Sanitize saved SSGI
    uint4 cg_bits = asuint(chargi_ssgi_saved);
    bool4 cg_nan = ((cg_bits & 0x7F800000u) == 0x7F800000u) & ((cg_bits & 0x007FFFFFu) != 0u);
    bool4 cg_inf = ((cg_bits & 0x7FFFFFFFu) == 0x7F800000u);
    if (any(cg_nan) || any(cg_inf)) chargi_ssgi_saved = float4(0, 0, 0, 0);

    // AO factor
    float cg_ao_influence = saturate(shader_injection_data.char_gi_ao_influence);
    float cg_ao_factor = lerp(1.0, chargi_ao_raw, cg_ao_influence);

    // Reject factor (simplified: AO-only for in-shader since we don't have neighbor depth/normal cheaply)
    float cg_reject_strength = max(shader_injection_data.char_gi_reject_strength, 0.0);
    float cg_reject_factor = pow(saturate(cg_ao_factor), cg_reject_strength);

    // Shadow/brightness masking
    float cg_source_luma = dot(r3.xyz, CHARGI_LUMA);
    float cg_shadow_power = max(shader_injection_data.char_gi_shadow_power, 0.1);
    float cg_shadow_raw = pow(saturate(1.0 - cg_source_luma), cg_shadow_power);
    float cg_bright_boost = max(shader_injection_data.char_gi_bright_boost, 0.0);
    float cg_bright_boost_scale = max(cg_bright_boost - 1.0, 0.0);
    float cg_bright_mask = saturate(1.0 - cg_shadow_raw);
    float cg_shadow_mask = saturate(cg_shadow_raw + cg_bright_mask * cg_bright_boost_scale);
    float cg_dark_boost = max(shader_injection_data.char_gi_dark_boost, 0.0);
    float cg_dark_factor = lerp(1.0, cg_dark_boost, cg_shadow_raw);

    // GI color decomposition
    float3 cg_gi_color = max(chargi_ssgi_saved.rgb, 0.0);
    float cg_gi_luma = dot(cg_gi_color, CHARGI_LUMA);
    float3 cg_gi_chroma = cg_gi_color - cg_gi_luma.xxx;
    float cg_chroma_strength = max(shader_injection_data.char_gi_chroma_strength, 0.0);
    float cg_luma_strength = max(shader_injection_data.char_gi_luma_strength, 0.0);
    float3 cg_gi_filtered = cg_gi_chroma * cg_chroma_strength + (cg_gi_luma * cg_luma_strength).xxx;

    // Weight
    float cg_alpha_scale = max(shader_injection_data.char_gi_alpha_scale, 0.0);
    float cg_gi_weight = saturate(chargi_ssgi_saved.a * cg_alpha_scale) * cg_shadow_mask * cg_dark_factor;
    cg_gi_weight *= cg_reject_factor;

    // Headroom
    float cg_headroom_power = max(shader_injection_data.char_gi_headroom_power, 0.1);
    float3 cg_headroom = pow(saturate(1.0 - r3.xyz), cg_headroom_power);
    float cg_bright_headroom_floor = saturate(cg_bright_boost_scale * 0.35);
    float3 cg_headroom_adjusted = max(cg_headroom, cg_bright_headroom_floor.xxx);

    // Final contribution
    float cg_strength = max(shader_injection_data.char_gi_strength, 0.0);
    float cg_max_add = max(shader_injection_data.char_gi_max_add, 0.0);
    float cg_max_add_boost = 1.0 + cg_bright_boost_scale * cg_bright_mask;
    float3 cg_final_gain = cg_gi_weight * cg_strength * cg_headroom_adjusted;
    float3 cg_gi_contrib = cg_gi_filtered * cg_final_gain;
    float cg_cap_scale = sqrt(max(cg_reject_factor, 0.0));
    float cg_gi_cap = cg_max_add * cg_max_add_boost * cg_cap_scale;
    cg_gi_contrib = min(cg_gi_contrib, cg_gi_cap.xxx);
    float cg_peak_luma_cap = max(shader_injection_data.char_gi_peak_luma_cap, 0.0);
    if (cg_peak_luma_cap > 0.0) {
      float cg_contrib_luma = dot(max(cg_gi_contrib, 0.0), CHARGI_LUMA);
      float cg_luma_scale = min(1.0, cg_peak_luma_cap / max(cg_contrib_luma, 1e-6));
      cg_gi_contrib *= cg_luma_scale;
    }
    cg_gi_contrib *= chargi_char_mask;
    r3.xyz = r3.xyz + cg_gi_contrib;

#if OPT_FEAT_DEBUG_VIEWS
    // Debug views
    uint cg_debug_mode = (uint)(max(shader_injection_data.char_gi_debug_mode, 0.0) + 0.5);
    if (cg_debug_mode != 0u) {
      float cg_debug_scale = max(shader_injection_data.char_gi_debug_scale, 0.001);
      bool cg_debug_chars_only = shader_injection_data.char_gi_debug_chars_only >= 0.5;
      float3 cg_debug_color = r3.xyz;

      if (cg_debug_mode == 1u) {
        cg_debug_color = (chargi_char_mask > 0.5) ? float3(1.0, 0.2, 0.2) : float3(0.1, 0.1, 0.1);
      } else if (cg_debug_mode == 2u) {
        cg_debug_color = cg_gi_color * cg_debug_scale;
      } else if (cg_debug_mode == 3u) {
        cg_debug_color = chargi_ssgi_saved.aaa * cg_debug_scale;
      } else if (cg_debug_mode == 4u) {
        cg_debug_color = cg_gi_filtered * cg_debug_scale;
      } else if (cg_debug_mode == 5u) {
        cg_debug_color = cg_gi_weight.xxx * cg_debug_scale;
      } else if (cg_debug_mode == 6u) {
        cg_debug_color = abs(cg_gi_contrib) * cg_debug_scale;
      } else if (cg_debug_mode == 7u) {
        cg_debug_color = r3.xyz;
      } else if (cg_debug_mode == 8u) {
        float cg_cl = dot(abs(cg_gi_contrib), CHARGI_LUMA) * cg_debug_scale;
        cg_debug_color = cg_cl.xxx;
      } else if (cg_debug_mode == 9u) {
        cg_debug_color = cg_headroom_adjusted * cg_debug_scale;
      } else if (cg_debug_mode == 10u) {
        float cg_gl = dot(cg_final_gain, CHARGI_LUMA) * cg_debug_scale;
        cg_debug_color = cg_gl.xxx;
      } else if (cg_debug_mode == 11u) {
        cg_debug_color = cg_shadow_mask.xxx * cg_debug_scale;
      } else if (cg_debug_mode == 12u) {
        cg_debug_color = float3(0, 0, 0);  // No depth reject in in-shader mode
      } else if (cg_debug_mode == 13u) {
        cg_debug_color = float3(0, 0, 0);  // No normal reject in in-shader mode
      } else if (cg_debug_mode == 14u) {
        cg_debug_color = cg_ao_factor.xxx * cg_debug_scale;
      } else if (cg_debug_mode == 15u) {
        cg_debug_color = cg_reject_factor.xxx * cg_debug_scale;
      }

      if (cg_debug_chars_only && chargi_char_mask < 0.5) {
        cg_debug_color = float3(0, 0, 0);
      }

      r3.xyz = saturate(cg_debug_color);
    }
#endif
  }
  // --- End In-Shader Character SSGI Composite ---
#endif

#if OPT_FEAT_DEBUG_VIEWS
  // --- Foliage Debug Visualization ---
  int foliage_dbg = (int)shader_injection_data.foliage_debug_mode;
  if (foliage_dbg == 1) {
    // Foliage mask: green = foliage, dimmed scene = not foliage
    r3.xyz = is_foliage_pixel ? float3(0, 1, 0) : r3.xyz * 0.3;
  } else if (foliage_dbg == 2) {
    // Contact Shadow term from the compute pass (grayscale on foliage)
    r3.xyz = is_foliage_pixel
        ? ((shader_injection_data.cs_contact_dedicated_bound >= 0.5)
               ? contactShadowTex.SampleLevel(samPoint_s, v1.xy, 0).xxx : r3.xyz)
        : r3.xyz * 0.3;
  } else if (foliage_dbg == 3) {
    // Full ssaoTexture RGB on foliage pixels
    r3.xyz = is_foliage_pixel ? foliage_debug_ssao : r3.xyz * 0.3;
  } else if (foliage_dbg == 4) {
    // Raw mrtTexture0.z with foliage color-coded: green channel = foliage, red channel = non-foliage
    float mrt_val = foliage_debug_mrt0z / 4096.0;
    bool raw_bit9 = (((uint)foliage_debug_mrt0z >> 9u) & 1u) != 0u;
    r3.xyz = raw_bit9 ? float3(0, mrt_val, 0) : float3(mrt_val, 0, 0);
  } else if (foliage_dbg == 5) {
    // Bit 9 isolation from raw MRT (white = bit set, black = not)
    bool raw_bit9 = (((uint)foliage_debug_mrt0z >> 9u) & 1u) != 0u;
    r3.xyz = raw_bit9 ? float3(1, 1, 1) : float3(0, 0, 0);
  } else if (foliage_dbg == 6) {
    // Vanilla foliage detection: green=2303, cyan=3327, blue=mod 2815/3839, red=other
    uint raw_z = (uint)foliage_debug_mrt0z;
    if (raw_z == 2815u || raw_z == 3839u) {
      r3.xyz = float3(0, 0, 1);  // blue = our modified values (replacement active)
    } else if (raw_z == 2303u) {
      r3.xyz = float3(0, 1, 0);  // green = vanilla foliage variant A
    } else if (raw_z == 3327u) {
      r3.xyz = float3(0, 1, 1);  // cyan = vanilla foliage variant B
    } else {
      r3.xyz = float3(raw_z / 4096.0, 0, 0);  // red = everything else
    }
  } else if (foliage_dbg == 7) {
    // Show raw uint value encoded as color: R = low byte, G = high byte
    uint raw_z = (uint)foliage_debug_mrt0z;
    r3.xyz = float3((raw_z & 0xFFu) / 255.0, ((raw_z >> 8u) & 0xFFu) / 255.0, ((raw_z >> 16u) & 0xFFu) / 255.0);
  }
  // --- End Foliage Debug ---
#endif
#if OPT_FEAT_DEBUG_VIEWS
  // ── SSGI Debug Views: replace scene with debug texture ──
  // gtvbao_upscale_debug also triggers (t23 then carries upscale diagnostics).
  if (shader_injection_data.vbgi_debug_view > 0.5
      || shader_injection_data.gtvbao_upscale_debug > 0.5) {
    int dbgMode = (int)shader_injection_data.vbgi_debug_view;
    if (dbgMode == 7) {
      o0.xyz = r15.xyz;  // Final GI (combined Falcom + GTVBAO with all processing)
    } else {
      o0.xyz = gtvbaoVBGITexture.SampleLevel(samLinear_s, v1.zw, 0).xyz;
    }
    o0.w = 1;
    o1.z = r0.y;
    return;
  }
#endif
#if OPT_FEAT_DEBUG_VIEWS && OPT_FEAT_DYNCUBE
  // ── DynCube/SSR debug views (read-only overrides, same modes as Sora 2nd) ──
  if (dynCubeNewSSRActive && (shader_injection_data.dynCube_debug == 9.f
      || shader_injection_data.dynCube_debug == 10.f
      || shader_injection_data.dynCube_debug == 12.f || shader_injection_data.dynCube_debug == 13.f)) {
    float4 kaiSsrTap = dynCubeSSRTex.SampleLevel(SmplLinearClamp_s, v1.xy, 0);  // blurred
    if (shader_injection_data.dynCube_debug == 9.f) {
      o0.xyz = kaiSsrTap.rgb;   // SSR Result (blurred)
    } else if (shader_injection_data.dynCube_debug == 10.f) {
      o0.xyz = float3(kaiSsrTap.a, kaiSsrTap.a, kaiSsrTap.a);  // SSR Confidence
    } else if (shader_injection_data.dynCube_debug == 12.f) {
      o0.xyz = dynCubeSSRRawTex.SampleLevel(SmplLinearClamp_s, v1.xy, 0).rgb;  // SSR Raw
    } else {
      float kaiMinEdge = min(min(v1.x, 1.0 - v1.x), min(v1.y, 1.0 - v1.y));
      float kaiEdgeConf = smoothstep(0.0, max(shader_injection_data.dynCube_ssr_edge_fade * 0.25, 1e-4), kaiMinEdge);
      o0.xyz = float3(kaiEdgeConf, kaiEdgeConf, kaiEdgeConf);  // SSR Edge Fade
    }
    o0.w = 1;
    o1.z = r0.y;
    return;
  } else if (dynCubeReflResolveActive && shader_injection_data.dynCube_debug == 11.f) {
    // Reflection Source: RED=SSR, GREEN=Dynamic, BLUE=Vanilla.
    o0.xyz = !dynCubeReflActive ? float3(0, 0, 0)
           : (dynCubeReflSrc == 0) ? float3(1, 0, 0)
           : (dynCubeReflSrc == 1) ? float3(0, 1, 0)
                                   : float3(0, 0, 1);
    o0.w = 1;
    o1.z = r0.y;
    return;
  }
#endif
  o0.xyz = FalcomApplyShadowTerms(r3.xyz, v1.xy, is_character_pixel, samPoint_s,
                                  contactShadowTex);
  // GTVBGI (M7.7): after the shadow terms, attenuated by the fog and haze transmittance.
#if OPT_FEAT_VBGI
  o0.xyz += r24.xyz * vbgi_plain_scale * kaiFogKeep * kaiExtinction;
#endif
#if OPT_FEAT_EXT_POINT_SHADOWS
  if (shader_injection_data.ext_point_shadow_debug > 0.5f) o0.rgb = FalcomExtPointShadowDebugColor(extPointShadowDebug);
#endif
  o0.w = 1;
  o1.z = r0.y;
  return;
}

