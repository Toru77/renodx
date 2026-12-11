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

cbuffer cb_ssgi : register(b2)
{
  int2 textureSize_g : packoffset(c0);
  float2 prevResolutionScaling_g : packoffset(c0.z);
  int rayCount_g : packoffset(c1);
  int raySteps_g : packoffset(c1.y);
  float invRaySteps_g : packoffset(c1.z);
  float rayLengthMin_g : packoffset(c1.w);
  float rayLengthMax_g : packoffset(c2);
  float rayHitValidRatioInv_g : packoffset(c2.y);
  float darkCutOff_g : packoffset(c2.z);
}

SamplerState samPoint_s : register(s0);
SamplerState samLinear_s : register(s1);
Texture2D<float4> colorTexture : register(t0);
Texture2D<float4> depthTexture : register(t1);
Texture2D<uint4> mrtTexture0 : register(t2);
Texture2D<float4> prevTexture : register(t3);

// WRV M2.7a: with "Kai SSGI" Off under WRV Diffuse GI the host bypasses this draw and clears its target, so the early
// out in main is only the safety net for a draw that still reaches the GPU. It zeroes every output (alpha included)
// because the lighting reads this result at t9 as lerp(ambient, ssgi.rgb, ssgi.a).
#include "../../../shared.h"


// 3Dmigoto declarations
#define cmp -


void main(
  float4 v0 : SV_Position0,
  float4 v1 : TEXCOORD0,
  out float4 o0 : SV_Target0)
{
  if (shader_injection_data.wrv_kai_ssgi_off > 0.5) {
    o0 = float4(0, 0, 0, 0);
    return;
  }
  const float4 icb[] = { { 1.000000, 0, 0, 0},
                              { 0, 1.000000, 0, 0},
                              { 0, 0, 1.000000, 0},
                              { 0, 0, 0, 1.000000} };
  float4 r0,r1,r2,r3,r4,r5,r6,r7,r8,r9,r10,r11,r12,r13,r14,r15,r16,r17;
  uint4 bitmask, uiDest;
  float4 fDest;

  mrtTexture0.GetDimensions(0, fDest.x, fDest.y, fDest.z);
  r0.xy = fDest.xy;
  r0.zw = v1.xy * r0.xy;
  r1.xy = (int2)r0.zw;
  r1.zw = float2(0,0);
  r0.zw = mrtTexture0.Load(r1.xyz).xy;
  r1.z = depthTexture.SampleLevel(samPoint_s, v1.xy, 0).x;
  r1.xy = v1.zw * float2(2,-2) + float2(-1,1);
  r1.w = 1;
  r2.x = dot(r1.xyzw, projInv_g._m00_m10_m20_m30);
  r2.y = dot(r1.xyzw, projInv_g._m01_m11_m21_m31);
  r2.z = dot(r1.xyzw, projInv_g._m02_m12_m22_m32);
  r2.w = dot(r1.xyzw, projInv_g._m03_m13_m23_m33);
  r2.xyz = r2.xyz / r2.www;
  r0.zw = (uint2)r0.zw;
  r3.zw = r0.zw * float2(3.05180438e-05,3.05180438e-05) + float2(-1,-1);
  r0.z = 3.14159274 * r3.z;
  sincos(r0.z, r4.x, r5.x);
  r0.z = -r3.w * r3.w + 1;
  r0.z = sqrt(r0.z);
  r3.x = r5.x * r0.z;
  r3.y = r4.x * r0.z;
  r4.x = dot(r3.xyw, view_g._m00_m10_m20);
  r4.y = dot(r3.xyw, view_g._m01_m11_m21);
  r4.z = dot(r3.xyw, view_g._m02_m12_m22);
  r0.zw = (int2)textureSize_g.xy;
  r0.zw = v1.xy * r0.zw;
  r0.zw = float2(0.25,0.25) * r0.zw;
  r3.xy = cmp(r0.zw >= -r0.zw);
  r0.zw = frac(abs(r0.zw));
  r0.zw = r3.xy ? r0.zw : -r0.zw;
  r0.zw = float2(4,4) * r0.zw;
  r0.zw = (int2)r0.zw;
  r3.x = dot(ditherMtx_g._m00_m10_m20_m30, icb[r0.z+0].xyzw);
  r3.y = dot(ditherMtx_g._m01_m11_m21_m31, icb[r0.z+0].xyzw);
  r3.z = dot(ditherMtx_g._m02_m12_m22_m32, icb[r0.z+0].xyzw);
  r3.w = dot(ditherMtx_g._m03_m13_m23_m33, icb[r0.z+0].xyzw);
  r0.z = dot(r3.xyzw, icb[r0.w+0].xyzw);
  r3.xy = sceneTime_g * v1.xy;
  r0.w = dot(r3.xy, float2(12.9898005,78.2330017));
  r0.w = sin(r0.w);
  r0.w = 43758.5469 * r0.w;
  r0.w = frac(r0.w);
  r0.z = r0.z + r0.w;
  r0.w = rayLengthMax_g + -rayLengthMin_g;
  r3.y = v1.x;
  r3.z = -v1.x;
  r5.xy = v1.xy;
  r6.x = -view_g._m10;
  r6.y = -view_g._m11;
  r6.z = -view_g._m12;
  r7.w = 1;
  r8.zw = float2(0,0);
  r9.w = -1;
  r10.w = 1;
  r11.xyzw = float4(0,0,0,0);
  r2.w = r0.z;
  r3.w = 0;
  r4.w = 0;
  r5.w = 0;
  while (true) {
    r6.w = cmp((int)r5.w >= rayCount_g);
    if (r6.w != 0) break;
    r3.x = v1.y + r2.w;
    r6.w = dot(float2(78.2330017,12.9898005), r3.xy);
    r6.w = sin(r6.w);
    r6.w = 43758.5469 * r6.w;
    r6.w = frac(r6.w);
    r12.z = r6.w * 2 + -1;
    r3.x = dot(float2(78.2330017,12.9898005), r3.xz);
    r3.x = sin(r3.x);
    r3.x = 43758.5469 * r3.x;
    r3.x = frac(r3.x);
    r3.x = 6.28318548 * r3.x;
    sincos(r3.x, r3.x, r13.x);
    r6.w = -r12.z * r12.z + 1;
    r6.w = sqrt(r6.w);
    r13.y = r3.x;
    r12.xy = r13.xy * r6.ww;
    r5.z = 1 + r2.w;
    r13.xyz = r5.xyz + r2.xyz;
    r3.x = dot(r13.xyz, float3(12.9898005,78.2330017,56.7869987));
    r3.x = sin(r3.x);
    r3.x = 43758.5469 * r3.x;
    r3.x = frac(r3.x);
    r3.x = r3.x * r0.w + rayLengthMin_g;
    r6.w = dot(-r4.xyz, r12.xyz);
    r6.w = cmp(r6.w < 0);
    r12.xyz = r6.www ? r12.xyz : -r12.xyz;
    r6.w = dot(r12.xyz, r12.xyz);
    r6.w = rsqrt(r6.w);
    r13.xyz = r12.xyz * r6.www;
    r3.x = invRaySteps_g * r3.x;
    r14.xyz = r13.xyz * r3.xxx;
    r12.xyz = r12.xyz + r2.xyz;
    r6.w = dot(r12.xyz, float3(12.9898005,78.2330017,56.7869987));
    r6.w = sin(r6.w);
    r6.w = 43758.5469 * r6.w;
    r6.w = frac(r6.w);
    r6.w = r6.w * 0.5 + 0.25;
    r12.xyz = r14.xyz * r6.www + r2.xyz;
    r6.w = dot(r6.xyz, r13.xyz);
    r6.w = cmp(r6.w < 0);
    r7.xyz = r12.xyz;
    r15.xy = float2(0,0);
    r12.w = 0;
    r16.xyz = float3(0,0,0);
    r13.w = 0;
    while (true) {
      r14.w = cmp((int)r13.w >= raySteps_g);
      if (r14.w != 0) break;
      r17.x = dot(r7.xyzw, proj_g._m00_m10_m20_m30);
      r17.y = dot(r7.xyzw, proj_g._m01_m11_m21_m31);
      r17.z = dot(r7.xyzw, proj_g._m02_m12_m22_m32);
      r14.w = dot(r7.xyzw, proj_g._m03_m13_m23_m33);
      r17.xyz = r17.xyz / r14.www;
      r15.zw = float2(0.5,0.5) * r17.xy;
      r9.xy = r17.xy * float2(0.5,0.5) + float2(0.5,0.5);
      r14.w = max(abs(r15.z), abs(r15.w));
      r14.w = cmp(0.5 < r14.w);
      if (r14.w != 0) {
        r15.xy = r9.xy;
        break;
      }
      r14.w = 1 + -r9.y;
      r9.z = 1 + -r9.y;
      r15.zw = resolutionScaling_g.xy * r9.xz;
      r9.y = depthTexture.SampleLevel(samLinear_s, r15.zw, 0).x;
      r15.z = cmp(r17.z < r9.y);
      if (r15.z != 0) {
        r15.xy = r9.xz;
        r12.w = -1;
        break;
      }
      r9.y = cmp(0 >= r9.y);
      r9.y = r6.w ? r9.y : 0;
      r16.xyz = r9.yyy ? r9.xzw : r16.xyz;
      r7.xyz = r13.xyz * r3.xxx + r7.xyz;
      r15.y = r14.w;
      r13.w = (int)r13.w + 1;
      r15.x = r9.x;
      r12.w = 0;
    }
    r6.w = (int)r12.w | (int)r16.z;
    if (r6.w != 0) {
      if (r12.w != 0) {
        r9.xyz = -r13.xyz * r3.xxx + r7.xyz;
        r12.xyz = float3(0.25,0.25,0.25) * r14.xyz;
        r10.xyz = r9.xyz;
        r16.xy = r15.xy;
        r3.x = 2;
        r6.w = 2;
        r13.w = 0;
        while (true) {
          r14.x = cmp((int)r13.w >= 4);
          if (r14.x != 0) break;
          r10.xyz = r12.xyz * r6.www + r10.xyz;
          r14.x = dot(r10.xyzw, proj_g._m00_m10_m20_m30);
          r14.y = dot(r10.xyzw, proj_g._m01_m11_m21_m31);
          r14.z = dot(r10.xyzw, proj_g._m02_m12_m22_m32);
          r14.w = dot(r10.xyzw, proj_g._m03_m13_m23_m33);
          r14.xyz = r14.xyz / r14.www;
          r16.xz = r14.xy * float2(0.5,0.5) + float2(0.5,0.5);
          r3.x = 0.5 * r3.x;
          r16.y = 1 + -r16.z;
          r14.xy = resolutionScaling_g.xy * r16.xy;
          r14.x = depthTexture.SampleLevel(samLinear_s, r14.xy, 0).x;
          r14.x = cmp(r14.z < r14.x);
          r6.w = r14.x ? -r3.x : r3.x;
          r13.w = (int)r13.w + 1;
        }
      }
      r3.x = dot(r13.xyz, r4.xyz);
      r3.x = max(0, r3.x);
      if (r12.w != 0) {
        r9.xy = resolutionScaling_g.xy * r16.xy;
        r9.xy = r9.xy * r0.xy;
        r8.xy = (int2)r9.xy;
        r8.xy = mrtTexture0.Load(r8.xyz).xy;
        r8.xy = (uint2)r8.xy;
        r14.zw = r8.xy * float2(3.05180438e-05,3.05180438e-05) + float2(-1,-1);
        r6.w = 3.14159274 * r14.z;
        sincos(r6.w, r8.x, r9.x);
        r6.w = -r14.w * r14.w + 1;
        r6.w = sqrt(r6.w);
        r14.x = r9.x * r6.w;
        r14.y = r8.x * r6.w;
        r9.x = dot(r14.xyw, view_g._m00_m10_m20);
        r9.y = dot(r14.xyw, view_g._m01_m11_m21);
        r9.z = dot(r14.xyw, view_g._m02_m12_m22);
        r6.w = dot(r9.xyz, -r13.xyz);
        r6.w = cmp(0 >= r6.w);
        if (r6.w != 0) {
          r6.w = (int)r5.w + 1;
          r2.w = r5.z;
          r5.w = r6.w;
          continue;
        }
        r6.w = 1;
      } else {
        r3.x = 0.100000001 * r3.x;
        r6.w = 0.100000001;
      }
      r8.xy = resolutionScaling_g.xy * r16.xy;
      r13.xyzw = colorTexture.SampleLevel(samLinear_s, r8.xy, 0).xyzw;
      r8.x = max(r13.y, r13.z);
      r8.x = max(r13.x, r8.x);
      r8.x = cmp(r8.x < darkCutOff_g);
      if (r8.x != 0) {
        r8.x = (int)r5.w + 1;
        r2.w = r5.z;
        r5.w = r8.x;
        continue;
      }
      r8.x = cmp(1 < r13.w);
      r13.w = r8.x ? r13.w : r6.w;
      r6.w = dot(r13.xyz, float3(0.298999995,0.587000012,0.114));
      r8.x = r6.w * r3.x;
      r11.xyzw = r13.xyzw * r8.xxxx + r11.xyzw;
      r3.w = r3.x * r6.w + r3.w;
      r4.w = 1 + r4.w;
    }
    r5.w = (int)r5.w + 1;
    r2.w = r5.z;
  }
  r0.x = cmp(r3.w == 0.000000);
  r0.x = r0.x ? 1.000000 : 0;
  r0.x = r3.w + r0.x;
  r0.xyzw = r11.xyzw / r0.xxxx;
  r2.x = rayCount_g;
  r2.x = r4.w / r2.x;
  r2.x = r2.x * r0.w;
  r2.x = rayHitValidRatioInv_g * r2.x;
  r0.w = min(1, r2.x);
  r2.x = dot(r1.xyzw, viewProjInv_g._m00_m10_m20_m30);
  r2.y = dot(r1.xyzw, viewProjInv_g._m01_m11_m21_m31);
  r2.z = dot(r1.xyzw, viewProjInv_g._m02_m12_m22_m32);
  r2.w = dot(r1.xyzw, viewProjInv_g._m03_m13_m23_m33);
  r2.xyzw = r2.xyzw / r2.wwww;
  r3.x = dot(r2.xyzw, prevViewProj_g._m00_m10_m20_m30);
  r3.y = dot(r2.xyzw, prevViewProj_g._m01_m11_m21_m31);
  r3.z = dot(r2.xyzw, prevViewProj_g._m03_m13_m23_m33);
  r3.xy = r3.xy / r3.zz;
  r3.xy = r3.xy * float2(0.5,0.5) + float2(0.5,0.5);
  r4.x = dot(r1.xyzw, prevViewProjInv_g._m00_m10_m20_m30);
  r4.y = dot(r1.xyzw, prevViewProjInv_g._m01_m11_m21_m31);
  r4.z = dot(r1.xyzw, prevViewProjInv_g._m02_m12_m22_m32);
  r4.w = dot(r1.xyzw, prevViewProjInv_g._m03_m13_m23_m33);
  r1.xyzw = r4.xyzw / r4.wwww;
  r4.x = dot(r1.xyzw, viewProj_g._m00_m10_m20_m30);
  r4.y = dot(r1.xyzw, viewProj_g._m01_m11_m21_m31);
  r1.x = dot(r1.xyzw, viewProj_g._m03_m13_m23_m33);
  r5.x = dot(r2.xyzw, viewProj_g._m00_m10_m20_m30);
  r5.y = dot(r2.xyzw, viewProj_g._m01_m11_m21_m31);
  r1.y = dot(r2.xyzw, viewProj_g._m03_m13_m23_m33);
  r1.yz = r5.xy / r1.yy;
  r1.xw = r4.xy / r1.xx;
  r1.xy = r1.yz + -r1.xw;
  r1.x = dot(r1.xy, r1.xy);
  r1.x = sqrt(r1.x);
  r1.x = 8 * r1.x;
  r1.x = min(1, r1.x);
  r1.x = r1.x * 0.125 + 0.075000003;
  r3.z = 1 + -r3.y;
  r1.yz = resolutionScaling_g.xy * r3.xz;
  r1.yz = prevResolutionScaling_g.xy * r1.yz;
  r2.xyzw = prevTexture.SampleLevel(samLinear_s, r1.yz, 0).xyzw;
  r0.xyzw = -r2.xyzw + r0.xyzw;
  r0.xyzw = r1.xxxx * r0.xyzw + r2.xyzw;
  o0.xyzw = min(float4(10,10,10,1), r0.xyzw);
  return;
}