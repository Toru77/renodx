// wrv_ao_filter.cs_5_0.hlsl - slim WRV AO 3x3 cross-bilateral a-trous filter.
//
// One thread per trace pixel. A 3x3 cross at the configured a-trous step, edge-stopped by the reprojected view distance
// and the normal, removing the residual cone noise from the temporal result without touching geometric edges. The
// ping-pong pair is R16G16_FLOAT and the guide is this frame's AO history, whose .a carries the per-pixel view distance
// and whose .b proves the pixel has history, so no extra depth unprojection is needed per tap.
//
// Inputs: t0 input AO+sky (trace size), t1 AO history guide, t2 AO normal history, b10 WrvAoDenoise. Output: u0.

#include "../../world/shaders/world_rt_denoise.hlsli"

Texture2D<float2> g_in : register(t0);
Texture2D<float4> g_guide : register(t1);
Texture2D<float2> g_normal : register(t2);

RWTexture2D<float2> g_out : register(u0);

cbuffer WrvAoDenoise : register(b10)
{
  uint4 ao_size;       // x trace_w, y trace_h, z full_w, w full_h
  float4 ao_temporal;  // x history weight, y depth rejection, z normal rejection (cosine), w history length cap
  float4 ao_spatial;   // x depth sigma (percent of distance), y normal power, z filter step, w filter iterations
  uint4 ao_state;      // x history valid (0/1), y trace divisor, z depth inverted, w filter radius scale
};

[numthreads(8, 8, 1)]
void main(uint2 tp : SV_DispatchThreadID)
{
  const int2 size = int2(ao_size.x, ao_size.y);
  if (size.x <= 0 || size.y <= 0 || tp.x >= (uint)size.x || tp.y >= (uint)size.y) return;

  const float4 centre = g_guide.Load(int3(tp, 0));
  float2 fallback = g_in.Load(int3(tp, 0));
  if (centre.z < 0.5) {
    g_out[tp] = fallback;
    return;
  }
  const float3 centre_normal = OctDecode(g_normal.Load(int3(tp, 0)));
  const float centre_dist = max(centre.a, 1e-4);
  const float depth_sigma = max(ao_spatial.x, 1e-3) * 0.01;
  const float normal_power = max(ao_spatial.y, 0.0);
  const int step = max((int)max(ao_spatial.z, 1.0), 1);
  const int2 p = int2(tp);

  float2 sum = 0.0;
  float weight_sum = 0.0;
  [unroll]
  for (int dy = -1; dy <= 1; ++dy) {
    [unroll]
    for (int dx = -1; dx <= 1; ++dx) {
      const int2 q = clamp(p + int2(dx, dy) * step, int2(0, 0), size - 1);
      float weight = 1.0;
      if (dx != 0 || dy != 0) {
        const float4 guide = g_guide.Load(int3(q, 0));
        if (guide.z < 0.5) continue;
        const float relative = (guide.a - centre_dist) / (centre_dist * depth_sigma);
        weight = exp(-0.5 * relative * relative);
        if (weight < 1e-4) continue;
        const float3 tap_normal = OctDecode(g_normal.Load(int3(q, 0)));
        weight *= pow(saturate(dot(centre_normal, tap_normal)), normal_power);
        if (weight < 1e-4) continue;
      }
      sum += weight * g_in.Load(int3(q, 0));
      weight_sum += weight;
    }
  }
  g_out[tp] = weight_sum > 1e-6 ? sum / weight_sum : fallback;
}
