#include "../../../shaders/color.hlsl"

Texture2D<float4> t0 : register(t0);
Texture2D<float4> t1 : register(t1);
Texture2D<float4> t2 : register(t2);

SamplerState s0_s : register(s0);
SamplerState s1_s : register(s1);
SamplerState s2_s : register(s2);

cbuffer cb0 : register(b0) {
  float4 cb0[46];
}

cbuffer cb1 : register(b1) {
  float4 cb1[138];
}

cbuffer cb2 : register(b2) {
  float4 cb2[7];
}

static const float FADE_WHITE_NITS = 100.f;

void main(
    linear noperspective float4 v0 : SV_POSITION0,
    out float4 o0 : SV_Target0) {
  float4 r0, r1, r2, r3;

  r0.xy = float2(asuint(cb0[44].xy));
  r0.xy = v0.xy + -r0.xy;
  r0.xy = cb0[45].zw * r0.xy;
  r0.zw = r0.xy * cb1[134].xy + cb1[133].xy;
  r0.zw = cb1[136].zw * r0.zw;
  r1.xy = r0.xy * cb0[5].xy + cb0[4].xy;
  r1.xyz = t2.Sample(s2_s, r1.xy).xyz;
  if (cb2[5].x >= 0.5f) {
    r2.xy = max(cb1[137].xy, r0.zw);
    r2.xy = min(cb1[137].zw, r2.xy);
    r1.w = t0.SampleLevel(s0_s, r2.xy, 0.0f).x;
    r2.x = r1.w * cb1[69].x + cb1[69].y;
    r1.w = r1.w * cb1[69].z + -cb1[69].w;
    r1.w = 1.0f / r1.w;
    r1.w = r2.x + r1.w;
    r0.xy = r0.xy * float2(2.0f, 2.0f) + float2(-1.0f, -1.0f);
    r0.xy = float2(1.0f, -1.0f) * r0.xy;
    r2.xyzw = cb1[45].xyzw * r0.yyyy;
    r2.xyzw = r0.xxxx * cb1[44].xyzw + r2.xyzw;
    r2.xyzw = r1.wwww * cb1[46].xyzw + r2.xyzw;
    r2.xyzw = cb1[47].xyzw + r2.xyzw;
    r2.xyz = r2.xyz / r2.www;
    r2.xyz = cb1[72].xyz + -r2.xyz;
    r0.x = dot(r2.xyz, r2.xyz);
    r0.x = rsqrt(r0.x);
    r2.xyz = r2.xyz * r0.xxx;
    r0.x = dot(r2.xyz, cb1[22].xyz);
    r0.x = r1.w / r0.x;
    r2.xyz = r2.xyz * r0.xxx + cb1[71].xyz;
  } else {
    r0.x = t0.SampleLevel(s0_s, r0.zw, 0.0f).x;
    r0.x = max(1.00000005e-18f, r0.x);
    r3.xyzw = cb1[49].xyzw * v0.yyyy;
    r3.xyzw = v0.xxxx * cb1[48].xyzw + r3.xyzw;
    r0.xyzw = r0.xxxx * cb1[50].xyzw + r3.xyzw;
    r0.xyzw = cb1[51].xyzw + r0.xyzw;
    r0.xyz = r0.xyz / r0.www;
    r2.xyz = -cb1[74].xyz + r0.xyz;
  }
  r0.xy = cb2[5].yw + r2.xy;
  r2.x = cb2[5].z * r0.x;
  r2.y = cb2[6].x * r0.y;
  r0.x = t1.Sample(s1_s, r2.xy).x;
  r0.y = saturate(cb2[6].y + -r2.z);
  r2.z = saturate(-r2.z);
  r0.y = -r2.z + r0.y;
  r0.x = r0.x * r0.y;
  r0.yzw = r1.xyz * cb2[3].xyz + -r1.xyz;
  r0.xyz = r0.xxx * r0.yzw + r1.xyz;

  if (cb2[6].z <= 0.f) {
    o0.xyz = max(0.f, r0.xyz);
  } else {
    const float3 scene_nits = renodx::color::pq::DecodeSafe(max(r0.xyz, 0.f), 1.f);
    const float3 fade_bt709 = renodx::color::srgb::DecodeSafe(max(cb2[4].xyz, 0.f));
    const float3 fade_nits = renodx::color::bt2020::from::BT709(fade_bt709) * FADE_WHITE_NITS;
    const float3 blended_nits = lerp(scene_nits, fade_nits, saturate(cb2[6].z));
    o0.xyz = renodx::color::pq::EncodeSafe(blended_nits, 1.f);
  }
  o0.w = 1.0f;
}
