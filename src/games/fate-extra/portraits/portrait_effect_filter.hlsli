#ifndef FATE_EXTRA_PORTRAIT_EFFECT_FILTER_HLSLI
#define FATE_EXTRA_PORTRAIT_EFFECT_FILTER_HLSLI

#ifndef PORTRAIT_SCALE
#error "PORTRAIT_SCALE must be defined."
#endif

#include "./portrait_common.hlsli"

Texture2D<float4> scanline_texture : register(t2);
Texture2D<float4> glitch_texture : register(t3);
Texture2D<float4> glitch_mask_texture : register(t4);
Texture2D<float4> portrait_texture : register(t5);
Texture2D<float4> hologram_texture : register(t6);

SamplerState scanline_sampler : register(s1);
SamplerState glitch_sampler : register(s2);
SamplerState glitch_mask_sampler : register(s3);
SamplerState portrait_sampler : register(s4);
SamplerState hologram_sampler : register(s5);

cbuffer cb2 : register(b2) {
  float4 cb2[2];
}
cbuffer cb3 : register(b3) {
  float4 cb3[11];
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

  const float time = cb0[146].z;
  const float mip_bias = cb0[147].y;
  const float2 viewport_uv = (game_position - cb0[133].xy) * cb0[134].zw;
  const float2 scroll_slow = float2(0.f, time * 0.03f);

  const float2 scan_uv = viewport_uv * float2(0.2f, 3.f) + scroll_slow;
  const float scan_a = scanline_texture.SampleBias(scanline_sampler, scan_uv, mip_bias).w;
  const float scan_b_scale = clamp(time, -0.003f, 0.015f);
  const float scan_b = scanline_texture.SampleBias(scanline_sampler, scan_uv * scan_b_scale, mip_bias).w;
  const float3 scanline_color = cb3[2].xyz * scan_a + cb3[4].xyz * scan_b;

  const float glitch_a = saturate(
      glitch_texture.SampleBias(glitch_sampler, viewport_uv * float2(0.f, 1.f) + time, mip_bias).x * 3.f - 2.f);
  const float2 block_uv = floor(viewport_uv * float2(10.f, 50.f)) * float2(0.1f, 0.02f) + time * 0.005f;
  const float glitch_b = saturate(glitch_texture.SampleBias(glitch_sampler, block_uv, mip_bias).x * 3.f - 2.f) * cb3[9].y;
  const float2 glitch_c_uv = (viewport_uv + float2(time, 0.f)) * float2(0.2f, 3.f);
  const float glitch_c = saturate(glitch_texture.SampleBias(glitch_sampler, glitch_c_uv, mip_bias).x * 1.3f - 0.3f) * cb3[9].z;
  const float2 mask_uv = (viewport_uv + time * 0.5f) * 2.f;
  const float glitch_mask = saturate(glitch_mask_texture.SampleBias(glitch_mask_sampler, mask_uv, mip_bias).x * 1.5f - 0.5f)
                            * sin(time * 39.4784126f);
  const float glitch_amount = glitch_a * cb3[9].x + glitch_b + glitch_c * glitch_mask;
  const float glitch_gate = max(0.f, sin(time * cb3[9].w * 1.88495576f));

  // Pass smooth v3.xy derivatives so discontinuous glitch blocks do not cause footprint spikes.
  const float2 atlas_uv = glitch_amount * glitch_gate + v3.xy;
  const float4 art = SamplePortraitAtlas(portrait_texture, portrait_sampler, atlas_uv, ddx(v3.xy), ddy(v3.xy));
  const float4 tinted = art * v2;

  const float holo_a = hologram_texture.SampleBias(
      hologram_sampler, viewport_uv * 0.35f + float2(time * 0.02f, 0.f), mip_bias).x;
  const float holo_b = hologram_texture.SampleBias(
      hologram_sampler, viewport_uv * 0.35f + scroll_slow, mip_bias).x;
  const float holo_mask = hologram_texture.SampleBias(
      hologram_sampler, viewport_uv + holo_a * holo_b, mip_bias).w;

  const float luma = dot(tinted.rgb, float3(0.3f, 0.59f, 0.11f));
  const float3 desaturated = lerp(tinted.rgb, luma, 0.75f) + cb3[7].xyz;
  const float3 holo_color = (holo_mask >= 0.454545438f)
                                ? (desaturated + (holo_mask * 1.1f - 0.125f) * 1.25f)
                                : (desaturated + (holo_mask * 1.1f - 0.25f) * 2.f);
  float3 color = lerp(tinted.rgb, holo_color, cb2[1].w);
  color += scanline_color * 0.16f;
  color = lerp(color, cb3[8].xyz, cb3[10].y);
  color = max(0.f, color);
  const float alpha = saturate(tinted.a);

  output = FinalizePortraitOutput(color, alpha, world, primitive_id, v5);
}

#endif
