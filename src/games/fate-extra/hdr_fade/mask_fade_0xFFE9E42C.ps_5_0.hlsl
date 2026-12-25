#include "./hdr_fade_common.hlsli"

Texture2D<float4> t0 : register(t0);
Texture2D<float4> t1 : register(t1);

SamplerState s0_s : register(s0);
SamplerState s1_s : register(s1);

cbuffer cb0 : register(b0) {
  float4 cb0[46];
}

cbuffer cb1 : register(b1) {
  float4 cb1[1];
}

cbuffer cb2 : register(b2) {
  float4 cb2[5];
}

void main(
    linear noperspective float4 v0 : SV_POSITION0,
    float4 v1 : TEXCOORD0,
    out float4 o0 : SV_Target0) {
  float4 r0;

  r0.xy = float2(asuint(cb0[44].xy));
  r0.xy = v0.xy + -r0.xy;
  r0.xy = cb0[45].zw * r0.xy;
  r0.zw = r0.xy * cb0[5].xy + cb0[4].xy;
  const float mask = cb1[0].x * t0.Sample(s0_s, r0.xy).w;
  const float3 scene = t1.Sample(s1_s, r0.zw).xyz;

  if (mask >= 1.0f && cb2[4].x <= 0.0f) {
    o0.xyz = max(0.0f, scene);
  } else {
    const float3 scene_nits = renodx::color::pq::DecodeSafe(max(scene, 0.0f), 1.0f);
    const float3 mask_fade_nits = SdrFadeColorToNits(cb2[2].xyz);
    float3 blended_nits = lerp(mask_fade_nits, scene_nits, saturate(mask));
    if (cb2[4].x > 0.0f) {
      const float3 overlay_fade_nits = SdrFadeColorToNits(cb2[3].xyz);
      blended_nits = lerp(blended_nits, overlay_fade_nits, saturate(cb2[4].x));
    }
    o0.xyz = renodx::color::pq::EncodeSafe(blended_nits, 1.0f);
  }
  o0.w = 1.0f;
}
