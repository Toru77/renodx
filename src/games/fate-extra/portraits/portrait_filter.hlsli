#ifndef FATE_EXTRA_PORTRAIT_FILTER_HLSLI
#define FATE_EXTRA_PORTRAIT_FILTER_HLSLI

#ifndef PORTRAIT_SCALE
#error "PORTRAIT_SCALE must be defined."
#endif

#include "./portrait_common.hlsli"

// Fate/EXTRA Record: dialogue portrait, with the art texture averaged over the pixel footprint.

Texture2D<float4> portrait_texture : register(t2);
SamplerState portrait_sampler : register(s1);

cbuffer cb2 : register(b2) {
  float4 cb2[3];
}

void main(
    float4 v0 : TEXCOORD10,
    float4 v1 : TEXCOORD11,
    float4 v2 : COLOR0,
    float4 v3 : TEXCOORD0,
    nointerpolation uint primitive_id : PRIMITIVE_ID0,
    float4 v5 : TEXCOORD7,
    linear noperspective float4 position : SV_Position0,
    bool is_front_face : SV_IsFrontFace0,
    out float4 output : SV_Target0) {
  const float2 game_position = position.xy / float(PORTRAIT_SCALE);
  const float3 world = ReconstructPortraitWorld(game_position, position.z);
  const float4 art = SamplePortraitAtlas(portrait_texture, portrait_sampler, v3.xy, ddx(v3.xy), ddy(v3.xy));
  float3 color = art.rgb * v2.rgb;
  color += cb2[2].x * (cb2[1].rgb - color);
  color = max(0.f, color);
  const float alpha = saturate(art.a * v2.a);
  output = FinalizePortraitOutput(color, alpha, world, primitive_id, v5);
}

#endif
