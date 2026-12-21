#ifndef FATE_EXTRA_PORTRAIT_COMMON_HLSLI
#define FATE_EXTRA_PORTRAIT_COMMON_HLSLI

struct Primitive {
  float4 data;
};
StructuredBuffer<Primitive> primitive_data : register(t0);
Texture3D<float4> fog_volume : register(t1);

SamplerState fog_sampler : register(s0);

cbuffer cb0 : register(b0) {
  float4 cb0[214];
}
cbuffer cb1 : register(b1) {
  float4 cb1[115];
}

float3 ReconstructPortraitWorld(float2 game_position, float depth) {
  float4 world = cb0[48] * game_position.x + cb0[49] * game_position.y + cb0[50] * depth + cb0[51];
  return world.xyz / world.w - cb0[74].xyz;
}

float4 SamplePortraitAtlas(Texture2D<float4> atlas, SamplerState atlas_sampler, float2 uv, float2 uv_dx, float2 uv_dy) {
  float2 size;
  atlas.GetDimensions(size.x, size.y);
  const float footprint = max(length(uv_dx * size), length(uv_dy * size));
  const int count = (int)clamp(ceil(footprint - 0.25f), 1.f, 4.f);
  float4 result = 0.f;
  if (count == 1) {
    result = atlas.SampleLevel(atlas_sampler, uv, 0.f);
  } else {
    float4 sum = 0.f;
    for (int y = 0; y < count; ++y) {
      for (int x = 0; x < count; ++x) {
        const float2 offset = (float2(x, y) + 0.5f) / count - 0.5f;
        const float4 art = atlas.SampleLevel(atlas_sampler, uv + uv_dx * offset.x + uv_dy * offset.y, 0.f);
        sum += float4(max(art.rgb, 0.f) * art.a, art.a);
      }
    }
    if (sum.a > 0.f) {
      result = float4(sum.rgb / sum.a, sum.a / float(count * count));
    }
  }
  return result;
}

float4 FinalizePortraitOutput(float3 color, float alpha, float3 world, uint primitive_id, float4 vertex_fog) {
  float4 fog = vertex_fog;
  if (cb1[114].w > 0.f) {
    const float3 clip = cb0[8].xyw * world.x + cb0[9].xyw * world.y + cb0[10].xyw * world.z + cb0[11].xyw;
    const float depth = log2(clip.z * cb0[213].x + cb0[213].y) * cb0[213].z * cb0[212].z;
    const float4 volume = fog_volume.SampleLevel(
        fog_sampler, float3(clip.xy / clip.z * float2(0.5f, -0.5f) + 0.5f, depth), 0.f);
    fog = float4(vertex_fog.rgb * volume.a + volume.rgb, vertex_fog.a * volume.a);
  }
  if (cb0[144].x > 0.f) {
    const float3 distance_to_center = abs(world - primitive_data[primitive_id * 36 + 5].data.xyz);
    if (any(distance_to_center > primitive_data[primitive_id * 36 + 19].data.xyz + 1.f)) {
      const bool stripe = frac(dot(world, 0.577000022f) * 0.00200000009f) > 0.5f;
      color = stripe ? float3(0.f, 1.f, 1.f) : float3(1.f, 1.f, 0.f);
      alpha = 1.f;
    }
  }
  return float4((color * fog.a + fog.rgb) * cb0[139].y, alpha);
}

#endif
