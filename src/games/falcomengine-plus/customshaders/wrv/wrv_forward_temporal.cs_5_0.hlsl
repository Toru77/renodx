// wrv_forward_temporal.cs_5_0.hlsl - WRV M4.2i temporal reprojection for forward reflections.
//
// One thread per internal-resolution pixel. Reprojects the previous frame's forward reflection through the game's motion
// vectors (CustomTAA_Reproject), validates it by the previous linear depth (within 10 % of this texel's) and the history
// validity flag, clamps it to the 3x3 min/max of valid current-reflection neighbours, and blends the current filtered
// reflection toward the clamped history. Empty export pixels write zero colour and depth so they never feed history.
//
// Inputs: t0 current forward reflection, t1 previous forward reflection, t2 u7 export, t3 internal depth, t4 previous
// linear depth, t5 motion, b0 cb_scene (projInv_g), b10 WrvReflection (refl_dims, refl_flags.y inverted), b12 WrvPass
// (wrv_pass_flags.y opaque, wrv_pass_flags.z history valid), s0 point, s1 linear. Outputs: u0 blended forward reflection
// (RGBA16F), u1 this frame's linear depth (R32F).

#include "../taa/taa_reproject.hlsli"
#include "wrv_common.hlsli"
#include "wrv_reflection_common.hlsli"

Texture2D<float4> g_frr_current : register(t0);
Texture2D<float4> g_frr_history : register(t1);
Texture2D<uint> g_lod_export : register(t2);
Texture2D<float4> g_depth : register(t3);
Texture2D<float> g_depth_history : register(t4);
Texture2D<float4> g_motion : register(t5);
RWTexture2D<float4> g_frr_out : register(u0);
RWTexture2D<float> g_linear_depth_out : register(u1);

SamplerState g_point_sampler : register(s0);
SamplerState g_linear_sampler : register(s1);

cbuffer cb_scene : register(b0)
{
  float4x4 projInv_g : packoffset(c12);
};

static const float kWrvForwardHistoryDepthTolerance = 0.1;

[numthreads(8, 8, 1)]
void main(uint2 p : SV_DispatchThreadID)
{
  const uint2 dims = uint2(refl_dims.z, refl_dims.w);
  if (p.x >= dims.x || p.y >= dims.y) return;

  const uint packed = g_lod_export.Load(int3(p, 0));
  if (packed == 0u)
  {
    g_frr_out[p] = float4(0.0, 0.0, 0.0, 0.0);
    g_linear_depth_out[p] = 0.0;
    return;
  }

  const bool opaque = wrv_pass_flags.y != 0u;
  const float2 uv = (float2(p) + 0.5) / float2(dims);
  const float depth = opaque ? g_depth.Load(int3(p, 0)).x : float(packed >> 8u) * (1.0 / 16777215.0);
  const float4 view_h = mul(float4(uv.x * 2.0 - 1.0, 1.0 - uv.y * 2.0, depth, 1.0), projInv_g);
  const float linear_depth = abs(view_h.z / max(view_h.w, 1e-6));

  const float4 current = g_frr_current.Load(int3(p, 0));
  float3 blended = current.rgb;
  if (wrv_pass_flags.z != 0u)
  {
    uint motion_w = 0u;
    uint motion_h = 0u;
    g_motion.GetDimensions(motion_w, motion_h);
    const float2 motion_texel_size = (motion_w != 0u && motion_h != 0u)
        ? 1.0 / float2(motion_w, motion_h)
        : 1.0 / float2(dims);
    float motion_pixels = 0.0;
    float depth_spread = 0.0;
    const float2 history_uv = CustomTAA_Reproject(uv, g_depth, g_point_sampler, g_motion, g_linear_sampler,
                                                  motion_texel_size, float2(1.0, 1.0), motion_pixels, depth_spread);
    if (all(history_uv >= 0.0) && all(history_uv <= 1.0))
    {
      const float previous_depth = g_depth_history.SampleLevel(g_point_sampler, history_uv, 0.0);
      const float4 history = g_frr_history.SampleLevel(g_linear_sampler, history_uv, 0.0);
      if (abs(previous_depth - linear_depth) <= kWrvForwardHistoryDepthTolerance * max(linear_depth, 1e-4)
          && history.a > 0.5)
      {
        float3 minimum = current.rgb;
        float3 maximum = current.rgb;
        [unroll]
        for (int dy = -1; dy <= 1; ++dy)
        {
          [unroll]
          for (int dx = -1; dx <= 1; ++dx)
          {
            const int2 coord = clamp(int2(p) + int2(dx, dy), int2(0, 0), int2(dims) - 1);
            if (g_lod_export.Load(int3(coord, 0)) == 0u) continue;
            const float3 value = g_frr_current.Load(int3(coord, 0)).rgb;
            minimum = min(minimum, value);
            maximum = max(maximum, value);
          }
        }
        const float3 clamped_history = clamp(history.rgb, minimum, maximum);
        blended = lerp(current.rgb, clamped_history, clamp(wrv_micro_params.x, 0.0, 0.95));
      }
    }
  }
  g_frr_out[p] = float4(WrvClampFp16(blended), 1.0);
  g_linear_depth_out[p] = linear_depth;
}
