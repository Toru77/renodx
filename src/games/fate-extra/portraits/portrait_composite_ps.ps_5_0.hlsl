cbuffer PortraitParameters : register(b0) {
  uint scale;
};

Texture2D<float4> portrait_texture : register(t0);
SamplerState coverage_sampler : register(s0);

void main(float4 position : SV_Position0, out float4 output : SV_Target0) {
  uint2 texture_size;
  portrait_texture.GetDimensions(texture_size.x, texture_size.y);
  const int magnitude = int(scale);
  const int2 block_origin = int2(position.xy) * magnitude;

  float coverage_max = 0.f;
  const float2 inv_size = 1.f / float2(texture_size);
  const int gather_count = (magnitude + 1) >> 1;
  for (int gy = 0; gy < gather_count; ++gy) {
    const int y_offset = min(gy * 2, magnitude - 2);
    for (int gx = 0; gx < gather_count; ++gx) {
      const int x_offset = min(gx * 2, magnitude - 2);
      const int2 gather_pixel = block_origin + int2(x_offset, y_offset);
      // Sample the corner shared by the four texels.
      const float2 uv = (float2(gather_pixel) + 1.f) * inv_size;
      const float4 gathered = portrait_texture.GatherAlpha(coverage_sampler, uv);
      coverage_max = max(coverage_max, max(max(gathered.x, gathered.y), max(gathered.z, gathered.w)));
    }
  }
  if (coverage_max <= 0.f) discard;

  float3 color_sum = 0.f;
  float coverage_sum = 0.f;
  const int2 max_pixel = int2(texture_size) - int2(1, 1);
  for (int y = 0; y < magnitude; ++y) {
    for (int x = 0; x < magnitude; ++x) {
      const int2 pixel = min(block_origin + int2(x, y), max_pixel);
      const float4 source = portrait_texture.Load(int3(pixel, 0));
      if (source.a > 0.f) {
        color_sum += max(source.rgb, 0.f);
        coverage_sum += source.a;
      }
    }
  }
  const float inv_samples = 1.f / float(magnitude * magnitude);
  output = float4(color_sum * inv_samples, coverage_sum * inv_samples);
}
