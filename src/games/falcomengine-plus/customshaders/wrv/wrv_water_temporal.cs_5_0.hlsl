// wrv_water_temporal.cs_5_0.hlsl - WRV M3.24m Game Style water temporal blend and M3.24r edge feather.
//
// One thread per water-layer texel. M3.24r optionally feathers the reflection's alpha boundary with a 5x5 Gaussian over
// water source texels only, keeping interior RGB sharp and dilating RGB into alpha-zero taps by alpha weight. Game Style
// accepts occluded water screen-space hits like the game's SSR and needs the temporal blend that hides its per-frame
// jitter, so this pass reprojects the previous water output with the game's motion vectors (CustomTAA_Reproject),
// validates it by the previous linear depth (within 10 % of this texel's), clamps the history rgba to the 3x3 min/max of
// the current water result around the texel, and lerps from the current result to the clamped history by the water
// temporal strength. Non-water and sky texels write zero colour and depth so they never feed history.
//
// Inputs: t0 current water result, t1 previous water output, t2 water layer depth, t3 previous linear depth, t4 motion,
// t5 water source (y = covered), b0 cb_scene (projInv_g), b10 WrvReflection (refl_fallback.w strength, refl_flags.w
// history valid, refl_flags.y depth inverted, refl_rough.w feather radius), s0 point, s1 linear. Outputs: u0 water
// output (rgba16f), u1 this frame's linear depth (R32F).

#include "../taa/taa_reproject.hlsli"
#include "wrv_reflection_common.hlsli"

Texture2D<float4> g_water_current : register(t0);
Texture2D<float4> g_water_history : register(t1);
Texture2D<float4> g_water_depth : register(t2);
Texture2D<float> g_water_linear_depth : register(t3);
Texture2D<float4> g_motion : register(t4);
Texture2D<float4> g_water_source : register(t5);
RWTexture2D<float4> g_water_output : register(u0);
RWTexture2D<float> g_linear_depth_out : register(u1);

SamplerState g_point_sampler : register(s0);
SamplerState g_linear_sampler : register(s1);

cbuffer cb_scene : register(b0)
{
  float4x4 projInv_g : packoffset(c12);
};

static const float kWrvWaterHistoryDepthTolerance = 0.1;

[numthreads(8, 8, 1)]
void main(uint2 tp : SV_DispatchThreadID)
{
  const uint2 dims = uint2(refl_dims.z, refl_dims.w);
  if (tp.x >= dims.x || tp.y >= dims.y) return;

  const float4 source = g_water_source.Load(int3(tp, 0));
  const float depth = g_water_depth.Load(int3(tp, 0)).x;
  const bool sky = (refl_flags.y != 0u) ? (depth <= 0.0f) : (depth >= 1.0f);
  if (source.y <= 0.5 || sky) {
    g_water_output[tp] = float4(0.0, 0.0, 0.0, 0.0);
    g_linear_depth_out[tp] = 0.0;
    return;
  }

  const float2 uv = (float2(tp) + 0.5) / float2(dims);
  const float4 view_h = mul(float4(uv.x * 2.0 - 1.0, 1.0 - uv.y * 2.0, depth, 1.0), projInv_g);
  const float linear_depth = abs(view_h.z / max(view_h.w, 1e-6));

  float4 current = g_water_current.Load(int3(tp, 0));
  const float feather = clamp(refl_rough.w, 0.0, 8.0);
  if (feather > 0.0) {
    const float step_px = feather * 0.5;
    float w_sum = 0.0;
    float a_sum = 0.0;
    float3 rgb_sum = float3(0.0, 0.0, 0.0);
    [unroll]
    for (int dy = -2; dy <= 2; ++dy) {
      [unroll]
      for (int dx = -2; dx <= 2; ++dx) {
        const int2 sample_coord =
            clamp(int2(round(float2(tp) + float2(dx, dy) * step_px)), int2(0, 0), int2(dims) - 1);
        if (g_water_source.Load(int3(sample_coord, 0)).y <= 0.5) continue;
        const float w = exp(-0.5 * dot(float2(dx, dy), float2(dx, dy)) / 1.44);
        const float4 tap = g_water_current.Load(int3(sample_coord, 0));
        w_sum += w;
        a_sum += w * tap.a;
        rgb_sum += w * tap.a * tap.rgb;
      }
    }
    const float feathered_a = (w_sum > 1e-5) ? saturate(a_sum / w_sum) : current.a;
    const float3 feathered_rgb = (current.a > 0.0) ? current.rgb
                                                    : ((a_sum > 1e-5) ? (rgb_sum / a_sum) : float3(0.0, 0.0, 0.0));
    current = float4(feathered_rgb, feathered_a);
  }
  float4 output = current;
  if (refl_flags.w != 0u) {
    uint motion_w = 0u;
    uint motion_h = 0u;
    g_motion.GetDimensions(motion_w, motion_h);
    const float2 motion_texel_size = (motion_w != 0u && motion_h != 0u)
        ? 1.0 / float2(motion_w, motion_h)
        : 1.0 / float2(dims);
    float motion_pixels = 0.0;
    float depth_spread = 0.0;
    const float2 history_uv = CustomTAA_Reproject(uv, g_water_depth, g_point_sampler, g_motion, g_linear_sampler,
                                                  motion_texel_size, float2(1.0, 1.0), motion_pixels, depth_spread);
    if (all(history_uv >= 0.0) && all(history_uv <= 1.0)) {
      const float previous_depth = g_water_linear_depth.SampleLevel(g_point_sampler, history_uv, 0.0);
      if (abs(previous_depth - linear_depth) <= kWrvWaterHistoryDepthTolerance * max(linear_depth, 1e-4)) {
        float4 minimum = current;
        float4 maximum = current;
        [unroll]
        for (int dy = -1; dy <= 1; ++dy) {
          [unroll]
          for (int dx = -1; dx <= 1; ++dx) {
            const int2 coord = clamp(int2(tp) + int2(dx, dy), int2(0, 0), int2(dims) - 1);
            const float4 value = g_water_current.Load(int3(coord, 0));
            minimum = min(minimum, value);
            maximum = max(maximum, value);
          }
        }
        const float4 history = clamp(g_water_history.SampleLevel(g_linear_sampler, history_uv, 0.0), minimum, maximum);
        output = lerp(current, history, saturate(refl_fallback.w));
      }
    }
  }
  g_water_output[tp] = output;
  g_linear_depth_out[tp] = linear_depth;
}
