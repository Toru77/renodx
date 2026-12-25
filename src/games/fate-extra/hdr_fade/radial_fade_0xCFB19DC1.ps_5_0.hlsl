#include "./hdr_fade_common.hlsli"

Texture2D<float4> t0 : register(t0);

SamplerState s0_s : register(s0);

cbuffer cb0 : register(b0) {
  float4 cb0[46];
}

cbuffer cb1 : register(b1) {
  float4 cb1[1];
}

cbuffer cb2 : register(b2) {
  float4 cb2[6];
}

void main(
    linear noperspective float4 v0 : SV_POSITION0,
    out float4 o0 : SV_Target0) {
  const float offsets[11] = {
    -0.0799999982f, -0.0500000007f, -0.0299999993f, -0.0199999996f,
    -0.00999999978f, 0.0f, 0.00999999978f, 0.0199999996f,
    0.0299999993f, 0.0500000007f, 0.0799999982f
  };
  float4 r0, r1, r2, r3, r4;

  r0.xy = float2(asuint(cb0[44].xy));
  r0.xy = v0.xy + -r0.xy;
  r0.zw = cb0[45].zw * r0.xy;
  r1.xy = r0.zw * cb0[5].xy + cb0[4].xy;
  r1.xy = max(cb0[6].xy, r1.xy);
  r1.xy = min(cb0[6].zw, r1.xy);
  r1.xyz = t0.Sample(s0_s, r1.xy).xyz;
  r2.xy = -r0.xy * cb0[45].zw + cb2[3].xy;
  r3.xyz = float3(0.0f, 0.0f, 0.0f);
  [loop] for (int i = 0; i < 11; ++i) {
    r2.zw = offsets[i] * r2.xy;
    r2.zw = saturate(r2.zw * cb1[0].zz + r0.zw);
    r2.zw = r2.zw * cb0[5].xy + cb0[4].xy;
    r4.xyz = t0.Sample(s0_s, r2.zw).xyz;
    r3.xyz = r4.xyz + r3.xyz;
  }
  r0.xy = r0.xy * cb0[45].zw + -cb2[3].xy;
  r0.x = dot(r0.xy, r0.xy);
  r0.x = sqrt(r0.x);
  r0.y = 0.100000001f * cb1[0].x;
  r0.x = r0.x / r0.y;
  r0.x = 1.0f + -r0.x;
  r0.y = cb1[0].y * r0.x;
  r0.y = r0.y * r0.y;
  r0.y = 1.44269514f * r0.y;
  r0.y = exp2(r0.y);
  r0.y = 1.0f / r0.y;
  const bool non_zero = 9.99999975e-06f < abs(r0.x);
  const float blend_weight = non_zero ? (r0.x >= 0.0f ? r0.y : 1.0f) : 1.0f;
  r0.yzw = r3.xyz * float3(0.0909090936f, 0.0909090936f, 0.0909090936f) + -r1.xyz;
  r0.xyz = blend_weight * r0.yzw + r1.xyz;
  o0.xyz = BlendPqWithSdrFade(r0.xyz, cb2[4].xyz, cb2[5].x);
  o0.w = 1.0f;
}
