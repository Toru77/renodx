// wrv_gi_sh_upsample.cs_5_0.hlsl - WRV M2.2 intermediate progressive SH upsample.
//
// One thread per destination texel of one pyramid step (mip m -> mip m-1), dispatched once per level above the trace
// mip. Reconstructs the three packed Order-1 SH targets with the article's 9-tap Gaussian footprint, edge-stopped by
// the packed depth and by the octahedral normal of the destination texel, so a silhouette keeps its stop and flat
// surfaces still get a smooth, sub-texel-centred spread. The packed targets are filtered directly: the SH packing is
// linear in the coefficients, so filtering the packed texels is identical to filtering the coefficients.
//
// Inputs: t0 packed dn at mip m-1 (destination resolution), t1 packed dn at mip m (source), t2..t4 SH at mip m,
// t5 probe coverage at mip m.
// Outputs: u0..u2 SH at mip m-1 (u2 unused in Luma L1), u3 probe coverage at mip m-1. b10 WrvSh carries dims, packing
// and the upscale weights.

#include "wrv_gi_sh_common.hlsli"

Texture2D<float4> g_dn_high : register(t0);
Texture2D<float4> g_dn_low : register(t1);
Texture2D<float4> g_sh_a_low : register(t2);
Texture2D<float4> g_sh_b_low : register(t3);
Texture2D<float4> g_sh_c_low : register(t4);
Texture2D<float> g_coverage_low : register(t5);

RWTexture2D<float4> g_sh_a_high : register(u0);
RWTexture2D<float4> g_sh_b_high : register(u1);
RWTexture2D<float4> g_sh_c_high : register(u2);
RWTexture2D<float> g_coverage_high : register(u3);

[numthreads(8, 8, 1)]
void main(uint2 px : SV_DispatchThreadID)
{
  const int2 dst_dims = int2(sh_dims.x, sh_dims.y);
  const int2 src_dims = int2(sh_dims.z, sh_dims.w);
  if (px.x >= (uint)dst_dims.x || px.y >= (uint)dst_dims.y) return;

  const bool luma_l1 = (sh_flags.x & WRV_SH_FLAG_LUMA_L1) != 0u;
  const float4 dn_high = g_dn_high.Load(int3(px, 0));
  if (dn_high.g < 0.5) {
    g_sh_a_high[px] = float4(0.0, 0.0, 0.0, 0.0);
    g_sh_b_high[px] = float4(0.0, 0.0, 0.0, 0.0);
    if (!luma_l1) g_sh_c_high[px] = float4(0.0, 0.0, 0.0, 0.0);
    g_coverage_high[px] = 0.0;
    return;
  }

  int2 taps[9];
  float weights[9];
  int best;
  WrvShBuildUpsamplePlan(float2(px), dst_dims, src_dims, dn_high.r, WrvShUnpackNormal(dn_high), g_dn_low,
                         sh_upscale.x, sh_upscale.y, taps, weights, best);
  float4 sum_a = 0.0;
  float4 sum_b = 0.0;
  float4 sum_c = 0.0;
  float sum_coverage = 0.0;
  float weight_sum = 0.0;
  [unroll]
  for (int tap = 0; tap < 9; ++tap) {
    const float weight = weights[tap];
    if (weight <= 1e-6) continue;
    const int3 address = int3(taps[tap], 0);
    sum_a += weight * g_sh_a_low.Load(address);
    sum_b += weight * g_sh_b_low.Load(address);
    if (!luma_l1) sum_c += weight * g_sh_c_low.Load(address);
    sum_coverage += weight * g_coverage_low.Load(address).x;
    weight_sum += weight;
  }
  if (weight_sum > 1e-6) {
    sum_a /= weight_sum;
    sum_b /= weight_sum;
    sum_c /= weight_sum;
    sum_coverage /= weight_sum;
  } else {
    const int3 address = int3(taps[best], 0);
    sum_a = g_sh_a_low.Load(address);
    sum_b = g_sh_b_low.Load(address);
    if (!luma_l1) sum_c = g_sh_c_low.Load(address);
    sum_coverage = g_coverage_low.Load(address).x;
  }
  g_sh_a_high[px] = sum_a;
  g_sh_b_high[px] = luma_l1 ? float4(sum_b.xy, 0.0, 0.0) : sum_b;
  if (!luma_l1) g_sh_c_high[px] = sum_c;
  g_coverage_high[px] = sum_coverage;
}
