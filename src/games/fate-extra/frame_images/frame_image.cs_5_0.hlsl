#include "../../../shaders/color.hlsl"

cbuffer FrameImageParameters : register(b0) {
  uint color_space_mode;
};

Texture2D<float4> source_texture : register(t0);
RWTexture2D<float4> output_texture : register(u0);

static const float SDR_WHITE_NITS = 203.f;
static const float SCRGB_WHITE_NITS = 80.f;

float3 ToNits(float3 color) {
  if (color_space_mode == 1u) {
    return color * SCRGB_WHITE_NITS;
  }
  if (color_space_mode == 2u) {
    return renodx::color::bt709::from::BT2020(renodx::color::pq::DecodeSafe(max(color, 0.f), 1.f));
  }
  return renodx::color::srgb::DecodeSafe(max(color, 0.f)) * SDR_WHITE_NITS;
}

float3 SoftCompress(float3 color) {
  color /= SDR_WHITE_NITS;
  const float knee = 0.8f;
  const float3 over = max(color - knee, 0.f);
  return min(color, knee) + (1.f - knee) * over / (over + (1.f - knee));
}

[numthreads(8, 8, 1)]
void main(uint3 dispatch_id : SV_DispatchThreadID) {
  uint2 output_size;
  output_texture.GetDimensions(output_size.x, output_size.y);
  if (any(dispatch_id.xy >= output_size)) return;

  uint2 source_size;
  source_texture.GetDimensions(source_size.x, source_size.y);
  const uint x0 = dispatch_id.x * source_size.x / output_size.x;
  const uint x1 = max(x0 + 1u, (dispatch_id.x + 1u) * source_size.x / output_size.x);
  const uint y0 = dispatch_id.y * source_size.y / output_size.y;
  const uint y1 = max(y0 + 1u, (dispatch_id.y + 1u) * source_size.y / output_size.y);

  float3 total = 0.f;
  uint samples = 0u;
  for (uint y = y0; y < y1; ++y) {
    for (uint x = x0; x < x1; ++x) {
      total += ToNits(source_texture.Load(int3(x, y, 0)).rgb);
      ++samples;
    }
  }
  const float3 color = SoftCompress(total / max(samples, 1u));
  output_texture[dispatch_id.xy] = float4(renodx::color::srgb::EncodeSafe(max(color, 0.f)), 1.f);
}
