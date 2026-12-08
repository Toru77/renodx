// wrv_gi_dn_downsample.cs_5_0.hlsl - WRV M2.2 progressive 2x2 packed Depth + Normal pyramid.
//
// Builds `dn_pyramid` from the native G-buffer (Full -> mip 0, i.e. 1/2) and then from the previous mip (m - 1 -> m).
// Each texel stores the article's packed depth-normal target: .r = linear view distance / 256, .g = geometry validity,
// .ba = octahedral world normal. Packing depth and normal together is the article's own recommendation (trading ALU
// for texture fetches), and it is what lets the lighting resolution skip 63 of 64 pixels without the temporal aliasing
// the article traces to using the full-resolution buffers as-is.
//
// `Average 2x2` unpacks every valid texel's normal to float3, averages the vectors and renormalises before re-encoding:
// octahedral coordinates are never averaged across the fold seam. `Min Depth` and `Max Depth` copy the winning texel's
// depth and its exact paired normal.
//
// Inputs: t0 depth SRV (R32_FLOAT, read as .x) when flags bit 5 is set, else the packed dn mip m - 1;
//         t1 mrtTexture0 (normal, G-buffer mode only), b0 cb_scene, b10 WrvSh. Output: u0 dn mip m.

#include "../../include/mrt_normal.hlsli"
#include "wrv_common.hlsli"
#include "wrv_gi_sh_common.hlsli"

// G-buffer mode: an R32_FLOAT depth SRV declared as float4 so the packed and native sources share one t0.
Texture2D<float4> g_dn_src : register(t0);
Texture2D<uint4> g_mrt_normal : register(t1);
RWTexture2D<float4> g_dn_out : register(u0);

cbuffer cb_scene : register(b0)
{
  float4x4 viewInv_g : packoffset(c4);
  float4x4 viewProjInv_g : packoffset(c20);
};

[numthreads(8, 8, 1)]
void main(uint2 id : SV_DispatchThreadID)
{
  const uint dst_w = sh_dims.x;
  const uint dst_h = sh_dims.y;
  const uint src_w = sh_dims.z;
  const uint src_h = sh_dims.w;
  if (id.x >= dst_w || id.y >= dst_h) return;

  const bool from_gbuffer = (sh_flags.x & WRV_SH_FLAG_DOWNSAMPLE_FROM_GBUF) != 0u;
  const bool depth_inverted = (sh_flags.x & WRV_SH_FLAG_DEPTH_INVERTED) != 0u;
  const uint mode = (sh_flags.x & WRV_SH_FLAG_DOWNSAMPLE_MASK) >> WRV_SH_FLAG_DOWNSAMPLE_SHIFT;

  float z_sum = 0.0;
  float3 n_sum = 0.0;
  float valid_count = 0.0;
  float3 first_valid_normal = float3(0.0, 0.0, 1.0);
  float min_depth = 1e30;
  float max_depth = -1e30;
  float3 min_normal = float3(0.0, 0.0, 1.0);
  float3 max_normal = float3(0.0, 0.0, 1.0);

  const int2 src0 = int2(id) * 2;
  const int2 src_max = int2(src_w, src_h) - 1;
  [unroll]
  for (int tap = 0; tap < 4; ++tap)
  {
    const int2 q = clamp(src0 + int2(tap & 1, tap >> 1), int2(0, 0), src_max);
    float z_norm;
    float3 normal;
    if (from_gbuffer) {
      const float depth = g_dn_src.Load(int3(q, 0)).x;
      const bool sky = depth_inverted ? (depth <= 0.0) : (depth >= 1.0);
      const float3 decoded = DecodeFalcomMrtNormalAsGame(g_mrt_normal.Load(int3(q, 0)).xy);
      if (sky || dot(decoded, decoded) < 0.5 || !all(isfinite(decoded))) continue;
      const float2 uv = (float2(q) + 0.5) / float2(src_w, src_h);
      const float3 world = WrvShWorldFromDepth(uv, depth, viewProjInv_g);
      z_norm = WrvShLinearDepthNorm(world, float3(viewInv_g._m30, viewInv_g._m31, viewInv_g._m32), sh_upscale.z);
      normal = normalize(decoded);
    } else {
      const float4 dn = g_dn_src.Load(int3(q, 0));
      if (dn.g < 0.5) continue;
      z_norm = dn.r;
      normal = WrvShUnpackNormal(dn);
    }
    if (valid_count < 0.5) first_valid_normal = normal;
    if (z_norm < min_depth) {
      min_depth = z_norm;
      min_normal = normal;
    }
    if (z_norm > max_depth) {
      max_depth = z_norm;
      max_normal = normal;
    }
    z_sum += z_norm;
    n_sum += normal;
    valid_count += 1.0;
  }

  if (valid_count < 0.5) {
    g_dn_out[id] = float4(0.0, 0.0, 0.0, 0.0);
    return;
  }

  float z_out;
  float3 normal_out;
  if (mode == 1u) {
    z_out = min_depth;
    normal_out = min_normal;
  } else if (mode == 2u) {
    z_out = max_depth;
    normal_out = max_normal;
  } else {
    z_out = z_sum / valid_count;
    normal_out = length(n_sum) > 1e-4 ? normalize(n_sum) : first_valid_normal;
  }
  g_dn_out[id] = WrvShPackDepthNormal(z_out, 1.0, normal_out);
}
