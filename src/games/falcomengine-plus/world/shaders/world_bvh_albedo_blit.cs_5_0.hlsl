// world_bvh_albedo_blit.cs_5_0.hlsl - resamples the colour of one mesh texture into one slice of the albedo
// atlas. A slice holds N x N RGBA8 texels (N = the Material Atlas Resolution preset, read from the atlas). Thread (x, y) box-filters the source footprint of its texel with
// up to 4 x 4 bilinear taps. An alpha-tested source (alpha_weighted_g) weights colour by alpha, so cut-out texels
// do not darken the leaf colour.
cbuffer cb_albedo_blit : register(b0)
{
  uint slice_g : packoffset(c0.x);
  uint alpha_weighted_g : packoffset(c0.y);
};

Texture2D<float4> source_g : register(t0);
SamplerState linear_s : register(s0);
RWTexture2DArray<float4> atlas_g : register(u0);

[numthreads(8, 8, 1)]
void main(uint3 id : SV_DispatchThreadID)
{
  uint size;
  uint size_y;
  uint layers;
  atlas_g.GetDimensions(size, size_y, layers);
  if (id.x >= size || id.y >= size_y || slice_g >= layers) return;
  uint width;
  uint height;
  source_g.GetDimensions(width, height);
  // One bilinear tap averages 2 x 2 source texels; a texel covers (width / size) x (height / size_y) of them.
  const uint2 taps = clamp(uint2((width + 2u * size - 1u) / (2u * size), (height + 2u * size_y - 1u) / (2u * size_y)), 1u, 4u);
  float4 plain = 0.f;
  float3 weighted = 0.f;
  float alpha_sum = 0.f;
  [loop] for (uint ty = 0u; ty < taps.y; ++ty)
  {
    [loop] for (uint tx = 0u; tx < taps.x; ++tx)
    {
      const float2 uv = (float2(id.xy) + (float2(tx, ty) + 0.5f) / float2(taps)) / float2(size, size_y);
      const float4 texel = source_g.SampleLevel(linear_s, uv, 0);
      plain += texel;
      weighted += texel.rgb * texel.a;
      alpha_sum += texel.a;
    }
  }
  plain /= float(taps.x * taps.y);
  const float3 rgb = (alpha_weighted_g != 0u && alpha_sum > 1e-3f) ? weighted / alpha_sum : plain.rgb;
  atlas_g[uint3(id.xy, slice_g)] = float4(rgb, plain.a);
}
