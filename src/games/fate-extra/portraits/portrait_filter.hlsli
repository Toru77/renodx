#ifndef FATE_EXTRA_PORTRAIT_FILTER_HLSLI
#define FATE_EXTRA_PORTRAIT_FILTER_HLSLI

#ifndef PORTRAIT_SCALE
#error "PORTRAIT_SCALE must be defined."
#endif

// Fate/EXTRA Record: dialogue portrait, with the art texture averaged over the pixel footprint.

struct Primitive {
  float4 data;
};
StructuredBuffer<Primitive> primitive_data : register(t0);
Texture3D<float4> fog_volume : register(t1);
Texture2D<float4> portrait_texture : register(t2);

SamplerState fog_sampler : register(s0);
SamplerState portrait_sampler : register(s1);

cbuffer cb0 : register(b0) {
  float4 cb0[214];
}
cbuffer cb1 : register(b1) {
  float4 cb1[115];
}
cbuffer cb2 : register(b2) {
  float4 cb2[3];
}

float4 SamplePortrait(float2 uv) {
  // Tent filter reaching one output pixel in each direction, averaged in gamma space so thin dark lines keep their weight.
  static const float RADIUS = 1.f;
  float2 size;
  portrait_texture.GetDimensions(size.x, size.y);
  const float2 uv_dx = ddx(uv);
  const float2 uv_dy = ddy(uv);
  const float footprint = max(length(uv_dx * size), length(uv_dy * size));
  const int count = (int)clamp(ceil(footprint * 2.f * RADIUS) + 1.f, 4.f, 8.f);

  float4 sum = 0.f;
  float total = 0.f;
  for (int y = 0; y < count; ++y) {
    for (int x = 0; x < count; ++x) {
      const float2 offset = ((float2(x, y) + 0.5f) / count * 2.f - 1.f) * RADIUS;
      const float2 tent = 1.f - abs(offset) / RADIUS;
      const float weight = tent.x * tent.y;
      const float4 art = portrait_texture.SampleLevel(portrait_sampler, uv + uv_dx * offset.x + uv_dy * offset.y, 0.f);
      sum += float4(pow(max(art.rgb, 0.f), 1.f / 2.2f) * art.a, art.a) * weight;
      total += weight;
    }
  }
  if (sum.a <= 0.f) return 0.f;
  return float4(pow(max(sum.rgb / sum.a, 0.f), 2.2f), sum.a / total);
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
  float4 world = cb0[48] * game_position.x + cb0[49] * game_position.y + cb0[50] * position.z + cb0[51];
  world.xyz = world.xyz / world.w - cb0[74].xyz;

  const float4 art = SamplePortrait(v3.xy);
  float3 color = art.rgb * v2.rgb;
  color += cb2[2].x * (cb2[1].rgb - art.rgb * v2.rgb);
  color = max(0.f, color);
  float alpha = saturate(art.a * v2.a);

  float4 fog = v5;
  if (cb1[114].w > 0.f) {
    const float3 clip = cb0[8].xyw * world.x + cb0[9].xyw * world.y + cb0[10].xyw * world.z + cb0[11].xyw;
    const float depth = log2(clip.z * cb0[213].x + cb0[213].y) * cb0[213].z * cb0[212].z;
    const float4 volume = fog_volume.SampleLevel(
        fog_sampler, float3(clip.xy / clip.z * float2(0.5f, -0.5f) + 0.5f, depth), 0.f);
    fog = float4(v5.rgb * volume.a + volume.rgb, v5.a * volume.a);
  }

  if (cb0[144].x > 0.f) {
    const float3 distance_to_center = abs(world.xyz - primitive_data[primitive_id * 36 + 5].data.xyz);
    if (any(distance_to_center > primitive_data[primitive_id * 36 + 19].data.xyz + 1.f)) {
      const bool stripe = frac(dot(world.xyz, 0.577000022f) * 0.00200000009f) > 0.5f;
      color = stripe ? float3(0.f, 1.f, 1.f) : float3(1.f, 1.f, 0.f);
      alpha = 1.f;
    }
  }

  output = float4((color * fog.a + fog.rgb) * cb0[139].y, alpha);
}

#endif
