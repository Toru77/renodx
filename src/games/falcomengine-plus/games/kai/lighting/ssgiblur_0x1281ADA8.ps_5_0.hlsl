// ---- Created with 3Dmigoto v1.4.1 on Fri Dec 11 17:11:10 2026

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
  float4 offsetsAndWeights[15] : packoffset(c0);
  float2 uvClamp : packoffset(c15);
  float bias_g : packoffset(c15.z);
  float weightEpsMin_g : packoffset(c15.w);
  float weightEpsMax_g : packoffset(c16);
}

SamplerState samPoint_s : register(s0);
SamplerState samLinear_s : register(s1);
Texture2D<float4> colorTexture : register(t0);
Texture2D<float4> depthTexture : register(t1);

// WRV M2.7a: this hash is a generic depth-aware blur, and the chain it serves shares it with uses outside the Falcom
// SSGI chain. The injected constant is resolved once per frame and cannot tell one use from another, so this shader
// carries no early out; the host bypasses only the calls that fall between the skipped SSGI march and the lighting draw.
#include "../../../shared.h"


// 3Dmigoto declarations
#define cmp -


void main(
  float4 v0 : SV_Position0,
  float4 v1 : TEXCOORD0,
  out float4 o0 : SV_Target0)
{
  float4 r0,r1,r2,r3;
  uint4 bitmask, uiDest;
  float4 fDest;

  r0.x = depthTexture.SampleLevel(samPoint_s, v1.xy, 0).x;
  r0.yw = float2(1,1);
  r1.x = dot(projInv_g._m22_m32, r0.xy);
  r0.x = dot(projInv_g._m23_m33, r0.xy);
  r0.x = r1.x / r0.x;
  r0.y = -10 + -r0.x;
  r0.y = saturate(0.200000003 * r0.y);
  r1.x = 1 + -bias_g;
  r1.x = r0.y * r1.x + bias_g;
  r1.y = weightEpsMax_g + -weightEpsMin_g;
  r0.y = r0.y * r1.y + weightEpsMin_g;
  r2.xyzw = float4(0,0,0,0);
  r1.yz = float2(0,0);
  while (true) {
    r1.w = cmp((uint)r1.z >= 15);
    if (r1.w != 0) break;
    r3.xy = offsetsAndWeights[r1.z].xy + v1.xy;
    r0.z = depthTexture.SampleLevel(samPoint_s, r3.xy, 0).x;
    r1.w = dot(projInv_g._m22_m32, r0.zw);
    r0.z = dot(projInv_g._m23_m33, r0.zw);
    r0.z = r1.w / r0.z;
    r0.z = r0.z + -r0.x;
    r0.z = cmp(abs(r0.z) < r1.x);
    r0.z = r0.z ? 1 : r0.y;
    r1.w = offsetsAndWeights[r1.z].z * r0.z;
    r3.xyzw = colorTexture.SampleLevel(samLinear_s, r3.xy, 0).xyzw;
    r1.y = r0.z * offsetsAndWeights[r1.z].z + r1.y;
    r2.xyzw = r3.xyzw * r1.wwww + r2.xyzw;
    r1.z = (int)r1.z + 1;
  }
  r0.x = cmp(r1.y == 0.000000);
  r0.x = r0.x ? 1.000000 : 0;
  r0.x = r1.y + r0.x;
  o0.xyzw = r2.xyzw / r0.xxxx;
  return;
}