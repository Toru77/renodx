// wrv_ao_upsample.cs_5_0.hlsl - WRV macro AO + sky visibility 9-tap bilateral upsample.
//
// One thread per full-resolution pixel, dispatched only while WrvAoResolution is 1/2. Reconstructs the trace-size AO pair
// to the internal depth size with a 3x3 Gaussian footprint (1,2,1; 2,4,2; 1,2,1) edge-stopped by the per-tap view
// distance and by pow(dot(N_full, N_low), normal power), so an occluder edge stays sharp instead of smearing across it.
// Sky, invalid surfaces and a footprint without a valid tap write the neutral (1, 1) pair, which leaves the game's own
// occlusion untouched there.
//
// Inputs: t0 depth, t1 mrtTexture0, t2 AO+sky (trace size), t3 AO history guide (view distance in .a, history length in
// .z, sky visibility in .g), t4 AO normal history (octahedral), b0 cb_scene, b10 WrvAoDenoise. Output: u0 AO+sky.

#include "../../include/mrt_normal.hlsli"
#include "../../world/shaders/world_rt_denoise.hlsli"

Texture2D<float4> g_depth : register(t0);
Texture2D<uint4> g_mrt_normal : register(t1);
Texture2D<float2> g_in : register(t2);
Texture2D<float4> g_guide : register(t3);
Texture2D<float2> g_normal : register(t4);

RWTexture2D<float2> g_out : register(u0);

cbuffer cb_scene : register(b0)
{
  float4x4 viewInv_g : packoffset(c4);
  float4x4 viewProjInv_g : packoffset(c20);
};

cbuffer WrvAoDenoise : register(b10)
{
  uint4 ao_size;       // x trace_w, y trace_h, z full_w, w full_h
  float4 ao_temporal;  // x history weight, y depth rejection, z normal rejection (cosine), w history length cap
  float4 ao_spatial;   // x depth sigma (percent of distance), y normal power, z filter step, w filter iterations
  uint4 ao_state;      // x history valid (0/1), y trace divisor, z depth inverted, w filter radius scale
};

static const float kWrvAoPlaneRelativeSigma = 0.02;
static const float kWrvAoNormalEdgePowerFallback = 16.0;

[numthreads(8, 8, 1)]
void main(uint2 px : SV_DispatchThreadID)
{
  const uint2 full = uint2(ao_size.z, ao_size.w);
  const int2 trace_size = int2(ao_size.x, ao_size.y);
  if (full.x == 0u || full.y == 0u || px.x >= full.x || px.y >= full.y) return;
  const uint d = max(ao_state.y, 1u);

  const float depth = g_depth.Load(int3(px, 0)).x;
  const bool sky = (ao_state.z != 0u) ? (depth <= 0.0) : (depth >= 1.0);
  const float3 N = DecodeFalcomMrtNormalAsGame(g_mrt_normal.Load(int3(px, 0)).xy);
  if (sky || dot(N, N) < 0.5 || !all(isfinite(N))) {
    g_out[px] = float2(1.0, 1.0);
    return;
  }

  const float2 uv = (float2(px) + 0.5) / float2(full);
  const float4 world_h = mul(float4(uv.x * 2.0 - 1.0, 1.0 - uv.y * 2.0, depth, 1.0), viewProjInv_g);
  const float3 P = world_h.xyz / max(world_h.w, 1e-6);
  const float full_dist = max(length(P - float3(viewInv_g._m30, viewInv_g._m31, viewInv_g._m32)), 1e-4);
  const float normal_power = ao_spatial.y > 0.0 ? ao_spatial.y : kWrvAoNormalEdgePowerFallback;

  // Trace position of the full pixel: the low grid is offset by half a trace texel and scaled by the divisor.
  const float2 lp = (float2(px) - (float)(d / 2u)) / (float)d;
  const int2 base = (int2)floor(lp + 0.5);

  float2 sum = 0.0;
  float weight_sum = 0.0;
  float2 best = float2(1.0, 1.0);
  float best_weight = -1.0;
  [unroll]
  for (int y = 0; y < 3; ++y) {
    [unroll]
    for (int x = 0; x < 3; ++x) {
      const int2 q = clamp(base + int2(x - 1, y - 1), int2(0, 0), trace_size - 1);
      const float4 guide = g_guide.Load(int3(q, 0));
      if (guide.z < 0.5) continue;
      // Continuous sub-texel Gaussian: the tap distance is measured from the real sample position, not from a fixed mask,
      // so the footprint is centred on the pixel instead of biased toward the top-left neighbour.
      const float2 delta = float2(q) - lp;
      const float gaussian = exp(-0.5 * dot(delta, delta));
      const float relative = (guide.a - full_dist) / (full_dist * kWrvAoPlaneRelativeSigma);
      const float3 tap_normal = OctDecode(g_normal.Load(int3(q, 0)));
      const float weight = gaussian * exp(-0.5 * relative * relative)
                           * pow(saturate(dot(N, tap_normal)), normal_power);
      if (weight > best_weight) {
        best_weight = weight;
        best = g_in.Load(int3(q, 0));
      }
      if (weight < 1e-4) continue;
      sum += weight * g_in.Load(int3(q, 0));
      weight_sum += weight;
    }
  }
  const float2 result = weight_sum > 1e-6 ? sum / weight_sum : best;
  g_out[px] = saturate(result);
}
