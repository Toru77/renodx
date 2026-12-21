// Unreal's DownsampleDepth pass: writes the half resolution depth that occlusion queries test against.
//
// The original farthest-depth filter samples exactly on texel borders, two texels apart, so rounding
// decides which texels it reads, and the rounding changes with the scene texture size. When it rounds
// down the screen, the stored depth is nearer than the surface, and flat ground occludes itself.
// GatherRed always reads the four texels around the border.

Texture2D<float4> depth_texture : register(t0);

SamplerState depth_sampler : register(s0);

cbuffer Globals : register(b0) {
  float4 source_texel_offsets_01;
  float4 source_texel_offsets_23;
  float2 source_max_uv;
  float2 destination_resolution;
  uint filter_mode;  // 0 = point, 1 = farthest, 2 = near and far checkerboard
};

cbuffer View : register(b1) {
  float4 view_padding[134];
  float4 view_size_and_inv_size;
  float4 view_padding_135;
  float4 buffer_size_and_inv_size;
};

void main(
    noperspective float2 uv : TEXCOORD0,
    out float4 output_color : SV_Target0,
    out float output_depth : SV_Depth) {
  output_color = 0.f;

  if (filter_mode == 0u) {
    output_depth = depth_texture.Sample(depth_sampler, min(uv + source_texel_offsets_01.xy, source_max_uv)).x;
    return;
  }

  // Depth is reversed: the smallest value is the farthest.
  if (filter_mode == 1u) {
    const float4 depths = depth_texture.GatherRed(depth_sampler, min(uv, source_max_uv));
    output_depth = min(min(depths.x, depths.y), min(depths.z, depths.w));
    return;
  }

  const float2 quarter = source_texel_offsets_23.zw * 0.25f;
  const float depth_0 = depth_texture.Sample(depth_sampler, min(uv + float2(-quarter.x, -quarter.y), source_max_uv)).x;
  const float depth_1 = depth_texture.Sample(depth_sampler, min(uv + float2(-quarter.x, quarter.y), source_max_uv)).x;
  const float depth_2 = depth_texture.Sample(depth_sampler, min(uv + float2(quarter.x, -quarter.y), source_max_uv)).x;
  const float depth_3 = depth_texture.Sample(depth_sampler, min(uv + float2(quarter.x, quarter.y), source_max_uv)).x;
  const uint2 pixel = uint2(uv * float2(uint2(destination_resolution * buffer_size_and_inv_size.xy * view_size_and_inv_size.zw)));
  const uint2 parity = pixel % 2u;
  const bool use_nearest = (parity.y != 0u ? 1u - parity.x : parity.x) != 0u;
  output_depth = (use_nearest
                      ? max(max(depth_0, depth_1), max(depth_2, depth_3))
                      : min(min(depth_0, depth_1), min(depth_2, depth_3)));
}
