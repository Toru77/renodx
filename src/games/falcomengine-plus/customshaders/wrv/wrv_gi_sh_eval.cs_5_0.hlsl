// wrv_gi_sh_eval.cs_5_0.hlsl - WRV M2.2 fused final 1/2 -> Full upsample and Order-1 SH evaluation.
//
// One thread per internal-depth pixel. Runs the same 9-tap depth-and-normal-aware upsample as the intermediate steps,
// but reads the destination's depth and normal straight from the native G-buffer instead of a packed target (so no
// full-resolution depth-normal or SH target is ever allocated), and then evaluates the reconstructed Order-1 SH
// environment against that exact full-resolution shading normal. That evaluation is what restores normal-mapped surface
// detail at 1/4..1/16, and fusing it here saves two full-resolution targets and one screen-sized bandwidth pass.
//
// Inputs: t0 depth, t1 mrtTexture0, t2 packed dn mip 0, t3..t5 SH mip 0, t6 probe coverage mip 0, b0 cb_scene,
// b10 WrvSh.
// Output: u0 RGBA16F full-resolution diffuse GI in .rgb and the probe coverage in .a, bound to the lighting draw's t51.

#include "../../include/mrt_normal.hlsli"
#include "wrv_common.hlsli"
#include "wrv_gi_sh_common.hlsli"

Texture2D<float4> g_depth : register(t0);
Texture2D<uint4> g_mrt_normal : register(t1);
Texture2D<float4> g_dn_low : register(t2);
Texture2D<float4> g_sh_a_low : register(t3);
Texture2D<float4> g_sh_b_low : register(t4);
Texture2D<float4> g_sh_c_low : register(t5);
Texture2D<float> g_coverage_low : register(t6);

RWTexture2D<float4> g_gi_out : register(u0);

cbuffer cb_scene : register(b0)
{
  float4x4 viewInv_g : packoffset(c4);
  float4x4 viewProjInv_g : packoffset(c20);
};

[numthreads(8, 8, 1)]
void main(uint2 px : SV_DispatchThreadID)
{
  const int2 dst_dims = int2(sh_dims.x, sh_dims.y);
  const int2 src_dims = int2(sh_dims.z, sh_dims.w);
  if (px.x >= (uint)dst_dims.x || px.y >= (uint)dst_dims.y) return;

  const bool depth_inverted = (sh_flags.x & WRV_SH_FLAG_DEPTH_INVERTED) != 0u;
  const float depth = g_depth.Load(int3(px, 0)).x;
  const bool sky = depth_inverted ? (depth <= 0.0) : (depth >= 1.0);
  const float3 decoded = DecodeFalcomMrtNormalAsGame(g_mrt_normal.Load(int3(px, 0)).xy);
  if (sky || dot(decoded, decoded) < 0.5 || !all(isfinite(decoded))) {
    g_gi_out[px] = float4(0.0, 0.0, 0.0, 0.0);
    return;
  }
  const float3 normal = normalize(decoded);

  const float2 uv = (float2(px) + 0.5) / float2(dst_dims);
  const float3 world = WrvShWorldFromDepth(uv, depth, viewProjInv_g);
  const float depth_high =
      WrvShLinearDepthNorm(world, float3(viewInv_g._m30, viewInv_g._m31, viewInv_g._m32), sh_upscale.z);

  int2 taps[9];
  float weights[9];
  int best;
  WrvShBuildUpsamplePlan(float2(px), dst_dims, src_dims, depth_high, normal, g_dn_low, sh_upscale.x, sh_upscale.y,
                         taps, weights, best);

  const bool luma_l1 = (sh_flags.x & WRV_SH_FLAG_LUMA_L1) != 0u;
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
  float3 gi;
  if (luma_l1) {
    float3 l0_rgb;
    float3 l1_luma;
    WrvShUnpackLumaL1(sum_a, sum_b.xy, l0_rgb, l1_luma);
    const float l0_luma = max(WrvShLuma(l0_rgb), 1e-5);
    const float total_luma = max(0.0, l0_luma * WrvShBasis0() + dot(l1_luma, normal) * kShY1);
    gi = max(0.0, l0_rgb * (total_luma / l0_luma));
  } else {
    WrvShL1 sh;
    WrvShUnpackColorL1(sum_a, sum_b, sum_c, sh);
    gi = max(0.0, sh.l0 * WrvShBasis0() + sh.l1y * WrvShBasis1(normal) + sh.l1z * WrvShBasis2(normal)
                    + sh.l1x * WrvShBasis3(normal));
  }
  g_gi_out[px] = float4(gi, saturate(sum_coverage));
}
