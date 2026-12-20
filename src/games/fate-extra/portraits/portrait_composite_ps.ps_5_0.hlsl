cbuffer PortraitParameters : register(b0) {
  uint scale;
};

Texture2D<float4> portrait_texture : register(t0);

void main(float4 position : SV_Position0, out float4 output : SV_Target0) {
  uint2 texture_size;
  portrait_texture.GetDimensions(texture_size.x, texture_size.y);
  const int magnitude = int(scale);
  const int2 block_origin = int2(position.xy) * magnitude;
  const int start = -(magnitude >> 1);
  const float radius = float(magnitude);
  const float center = radius * 0.5f;

  float3 gamma_sum = 0.f;
  float coverage_sum = 0.f;
  float transmittance_sum = 0.f;
  float total = 0.f;
  for (int y = 0; y < 2 * magnitude; ++y) {
    const float y_distance = float(start + y) + 0.5f - center;
    const float y_weight = max(0.f, 1.f - abs(y_distance) / radius);
    for (int x = 0; x < 2 * magnitude; ++x) {
      const float x_distance = float(start + x) + 0.5f - center;
      const float weight = y_weight * max(0.f, 1.f - abs(x_distance) / radius);
      const int2 pixel = clamp(block_origin + int2(start + x, start + y), int2(0, 0), int2(texture_size) - int2(1, 1));
      const float4 source = portrait_texture.Load(int3(pixel, 0));
      const float coverage = saturate(1.f - source.a);
      if (coverage > 0.f) {
        gamma_sum += pow(max(source.rgb / coverage, 0.f), 1.f / 2.2f) * coverage * weight;
      }
      coverage_sum += coverage * weight;
      transmittance_sum += source.a * weight;
      total += weight;
    }
  }

  const float coverage = coverage_sum / total;
  const float3 straight = gamma_sum / max(coverage_sum, 0.000001f);
  output = float4(coverage > 0.f ? pow(max(straight, 0.f), 2.2f) * coverage : 0.f, transmittance_sum / total);
}
