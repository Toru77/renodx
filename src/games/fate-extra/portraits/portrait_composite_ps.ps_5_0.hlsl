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
  const int start = -(magnitude >> 1);

  float coverage_max = 0.f;
  const float2 inv_size = 1.f / float2(texture_size);
  for (int gy = 0; gy < magnitude; ++gy) {
    for (int gx = 0; gx < magnitude; ++gx) {
      const int2 gather_pixel = block_origin + int2(start + gx * 2, start + gy * 2);
      // Sample the corner shared by the four texels.
      const float2 uv = (float2(gather_pixel) + 1.f) * inv_size;
      const float4 gathered = portrait_texture.GatherAlpha(coverage_sampler, uv);
      coverage_max = max(coverage_max, max(max(gathered.x, gathered.y), max(gathered.z, gathered.w)));
    }
  }
  if (coverage_max <= 0.f) discard;

  const float radius = float(magnitude);
  const float center = radius * 0.5f;
  float3 color_sum = 0.f;
  float coverage_sum = 0.f;
  float total = 0.f;
  for (int y = 0; y < 2 * magnitude; ++y) {
    const float y_distance = float(start + y) + 0.5f - center;
    const float y_weight = max(0.f, 1.f - abs(y_distance) / radius);
    for (int x = 0; x < 2 * magnitude; ++x) {
      const float x_distance = float(start + x) + 0.5f - center;
      const float weight = y_weight * max(0.f, 1.f - abs(x_distance) / radius);
      const int2 pixel = clamp(block_origin + int2(start + x, start + y), int2(0, 0), int2(texture_size) - int2(1, 1));
      const float4 source = portrait_texture.Load(int3(pixel, 0));
      const float coverage = source.a;
      if (coverage > 0.f) {
        color_sum += sqrt(max(source.rgb / coverage, 0.f)) * coverage * weight;
      }
      coverage_sum += coverage * weight;
      total += weight;
    }
  }

  const float coverage = coverage_sum / total;
  const float3 straight = max(color_sum / max(coverage_sum, 0.000001f), 0.f);
  output = float4(coverage > 0.f ? straight * straight * coverage : 0.f, coverage);
}
