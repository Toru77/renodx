// falcomengine-plus Engine Fix C: depth + spherical-normal bilateral upsample of the half-res shadow mask.
// One thread per full-res pixel reconstructs the half-res texel coverage, weights four neighbouring mask texels by
// bilinear footprint, linear view depth and world-normal agreement, and falls back to the nearest-depth tap.

#include "../../include/mrt_normal.hlsli"

cbuffer cb_scene : register(b0)
{
  float4x4 projInv_g : packoffset(c12);
  float2 invVPSize_g : packoffset(c24.z);
  float2 resolutionScaling_g : packoffset(c49);
};

cbuffer cb_opt_mask : register(b1)
{
  uint2 full_size : packoffset(c0);
  uint2 half_size : packoffset(c0.z);
};

Texture2D<float> halfMaskTex : register(t0);
Texture2D<float> depthTexture : register(t1);
Texture2D<uint4> mrtTexture0 : register(t2);

SamplerState samPoint_s : register(s0);

RWTexture2D<unorm float> fullMaskOut : register(u0);

float ViewDepthFromDevice(float2 uv_vp, float device_depth)
{
  const float4 clip = float4(uv_vp * float2(2.0, -2.0) + float2(-1.0, 1.0), device_depth, 1.0);
  const float4 view_h = float4(
      dot(clip, projInv_g._m00_m10_m20_m30),
      dot(clip, projInv_g._m01_m11_m21_m31),
      dot(clip, projInv_g._m02_m12_m22_m32),
      dot(clip, projInv_g._m03_m13_m23_m33));
  const float w = (abs(view_h.w) > 1e-6) ? view_h.w : 1.0;
  return abs(view_h.z / w);
}

float3 LoadWorldNormal(uint2 texel)
{
  return DecodeFalcomMrtNormalAsGame(mrtTexture0.Load(int3(texel, 0)).xy);
}

[numthreads(8, 8, 1)]
void main(uint3 dtid : SV_DispatchThreadID)
{
  const uint2 px = dtid.xy;
  if (px.x >= full_size.x || px.y >= full_size.y) return;
  if (half_size.x == 0u || half_size.y == 0u) {
    fullMaskOut[px] = 1.0;
    return;
  }

  const float2 base_uv_vp = (float2(px) + 0.5) * invVPSize_g;
  const float2 base_uv_tex = base_uv_vp * resolutionScaling_g;
  const float d0 = depthTexture.SampleLevel(samPoint_s, base_uv_tex, 0).x;
  if (d0 <= 0.0) {
    fullMaskOut[px] = 1.0;
    return;
  }

  const float z0 = ViewDepthFromDevice(base_uv_vp, d0);
  uint mrt_w, mrt_h;
  mrtTexture0.GetDimensions(mrt_w, mrt_h);
  if (mrt_w == 0u || mrt_h == 0u) {
    fullMaskOut[px] = 1.0;
    return;
  }
  const uint2 center_mrt = min((uint2)(base_uv_tex * float2(mrt_w, mrt_h)), uint2(mrt_w - 1u, mrt_h - 1u));
  const float3 n0 = LoadWorldNormal(center_mrt);

  const float2 hpos = float2(px) * 0.5;
  const int2 hbase = int2(floor(hpos));
  const float2 hfrac = hpos - float2(hbase);
  const float depth_sigma = max(0.05 * abs(z0), 0.02);
  const int2 half_limit = int2(half_size) - 1;

  float sum_val = 0.0;
  float sum_w = 0.0;
  float best_val = 1.0;
  float best_dz = 1.0e30;
  [unroll]
  for (int oy = 0; oy < 2; ++oy) {
    [unroll]
    for (int ox = 0; ox < 2; ++ox) {
      const float bilinear =
          ((ox == 0 ? (1.0 - hfrac.x) : hfrac.x) * (oy == 0 ? (1.0 - hfrac.y) : hfrac.y));
      const int2 q = clamp(hbase + int2(ox, oy), int2(0, 0), half_limit);
      const float hval = halfMaskTex.Load(int3(q, 0)).x;

      const uint2 tap_full = min((uint2)q * 2u, full_size - 1u);
      const float2 tap_uv_vp = (float2(tap_full) + 0.5) * invVPSize_g;
      const float2 tap_uv_tex = tap_uv_vp * resolutionScaling_g;
      const float tap_depth = depthTexture.SampleLevel(samPoint_s, tap_uv_tex, 0).x;
      const float tap_z = (tap_depth > 0.0) ? ViewDepthFromDevice(tap_uv_vp, tap_depth) : 1.0e9;
      const uint2 tap_mrt =
          min((uint2)(tap_uv_tex * float2(mrt_w, mrt_h)), uint2(mrt_w - 1u, mrt_h - 1u));
      const float3 tap_n = LoadWorldNormal(tap_mrt);

      const float dz = abs(tap_z - z0);
      const float depth_w = (tap_depth > 0.0) ? exp(-dz / depth_sigma) : 0.0;
      const float normal_w = pow(saturate(dot(tap_n, n0)), 8.0);
      const float weight = bilinear * depth_w * normal_w;
      if (dz < best_dz) {
        best_dz = dz;
        best_val = hval;
      }
      sum_val += weight * hval;
      sum_w += weight;
    }
  }

  const float value = (sum_w > 1e-4) ? (sum_val / sum_w) : best_val;
  fullMaskOut[px] = saturate(value);
}
