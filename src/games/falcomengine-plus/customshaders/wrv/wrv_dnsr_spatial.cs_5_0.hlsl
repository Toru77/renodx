/**********************************************************************
Copyright (c) 2020 Advanced Micro Devices, Inc. All rights reserved.

Permission is hereby granted, free of charge, to any person obtaining a copy
of this software and associated documentation files (the "Software"), to deal
in the Software without restriction, including without limitation the rights
to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
copies of the Software, and to permit persons to whom the Software is
furnished to do so, subject to the following conditions:

The above copyright notice and this permission notice shall be included in
all copies or substantial portions of the Software.

THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT.  IN NO EVENT SHALL THE
AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN
THE SOFTWARE.
********************************************************************/

// wrv_dnsr_spatial.cs_5_0.hlsl - WRV M3.3 reflection denoiser, spatial resolve.
//
// CS 5.0 port of AMD's FFX_DNSR_Reflections_ResolveSpatial (customshaders/SSR/ShaderLibDX_AMD_SSSR, MIT; see
// ffx_denoiser_reflections_resolve_spatial.h and ResolveSpatial.hlsl). One 8x8 group per screen tile. The 16x16 region
// around the group is staged in groupshared memory once, then each glossy pixel takes the mirrored Halton sample set and
// weights every tap by normal agreement, a depth Gaussian and Karis brightness (firefly rejection). AMD's
// WaveReadLaneFirst tile-mask read is a groupshared thread-0 broadcast here; the tile mask itself is written by
// wrv_sssr_classify. Spatial Radius scales the Halton offsets (3 is AMD's exact set), and Mirror Sharpness blends back to
// the center texel as roughness approaches 0.
//
// Inputs: t0 trace result (rgb + coverage), t1 reflection guide, t2 depth, t3 mrt0, t4 tile mask, b10 WrvReflection.
// Outputs: u0 spatially denoised rgb + coverage.

#define WRV_GI_SH_NO_CBUFFER
#include "../../include/mrt_normal.hlsli"
#include "wrv_common.hlsli"
#include "wrv_reflection_common.hlsli"

Texture2D<float4> g_refl_trace : register(t0);
Texture2D<float4> g_refl_guide : register(t1);
Texture2D<float4> g_depth : register(t2);
Texture2D<uint4> g_mrt0 : register(t3);
Buffer<uint> g_tile_meta : register(t4);
RWTexture2D<float4> g_dnsr_spatial : register(u0);

groupshared float3 g_radiance[16][16];
groupshared float3 g_normal[16][16];
groupshared float g_depth_smem[16][16];
groupshared float g_roughness[16][16];
groupshared float g_coverage[16][16];
groupshared uint g_tile_mask;

static const int2 kReuseOffsets[15] = {
    int2(0, 1),   int2(-2, 1), int2(2, -3), int2(-3, 0), int2(1, 2),  int2(-1, -2), int2(3, 0), int2(-3, 3),
    int2(0, -3),  int2(-1, -1), int2(2, 1), int2(-2, -2), int2(1, 0), int2(0, 2),   int2(3, -1),
};

static const float kSpatialDepthSigma = 0.02;
static const float kSpatialNormalSigma = 64.0;

[numthreads(8, 8, 1)]
void main(uint3 group : SV_GroupID, uint3 thread : SV_GroupThreadID)
{
  const uint2 trace_dims = max(uint2(refl_dims.x, refl_dims.y), uint2(1u, 1u));
  const uint2 full = max(uint2(refl_dims.z, refl_dims.w), uint2(1u, 1u));
  const uint divisor = max(refl_flags.z, 1u);
  const uint tiles_x = (trace_dims.x + 7u) >> 3u;
  const uint tile_index = group.y * tiles_x + group.x;

  // AMD's WaveReadLaneFirst: the group covers exactly one tile, so thread 0 reads the tile mask and broadcasts it.
  if (thread.x == 0u && thread.y == 0u) g_tile_mask = g_tile_meta[tile_index];
  GroupMemoryBarrierWithGroupSync();
  if (g_tile_mask == 0u) {
    const uint2 pixel = group.xy * 8u + thread.xy;
    if (all(pixel < trace_dims)) g_dnsr_spatial[pixel] = g_refl_trace.Load(int3(pixel, 0));
    return;
  }

  // Stage the 16x16 region the group's spatial kernel can reach. The source coordinates are clamped so the border tiles
  // duplicate their edge instead of reading outside the trace target.
  const int2 region = int2(group.xy * 8u) - 4;
  [unroll]
  for (uint tap = 0u; tap < 4u; ++tap) {
    const int2 offset = int2(tap & 1u, tap >> 1u) * 8;
    const int2 smem = int2(thread.xy) + offset;
    const int2 coord = clamp(region + int2(thread.xy) + offset, int2(0, 0), int2(trace_dims) - 1);
    const uint2 pf = min(uint2(coord) * divisor + divisor / 2u, full - 1u);
    const float4 trace = g_refl_trace.Load(int3(coord, 0));
    const uint4 mrt0 = g_mrt0.Load(int3(pf, 0));
    g_radiance[smem.x][smem.y] = trace.rgb;
    g_coverage[smem.x][smem.y] = trace.a;
    g_normal[smem.x][smem.y] = DecodeFalcomMrtNormalAsGame(mrt0.xy);
    g_depth_smem[smem.x][smem.y] = g_depth.Load(int3(pf, 0)).x;
    g_roughness[smem.x][smem.y] = g_refl_guide.Load(int3(pf, 0)).x;
  }
  GroupMemoryBarrierWithGroupSync();

  const uint2 pixel = group.xy * 8u + thread.xy;
  if (any(pixel >= trace_dims)) return;

  const int2 center = int2(thread.xy) + 4;
  const float3 center_radiance = g_radiance[center.x][center.y];
  const float center_coverage = g_coverage[center.x][center.y];
  const float center_roughness = g_roughness[center.x][center.y];
  const float3 center_normal = g_normal[center.x][center.y];
  const float center_depth = g_depth_smem[center.x][center.y];

  // Mirrors, non-reflective texels and Spatial Radius 0 copy the trace texel untouched.
  const float spatial_radius = clamp(refl_denoiser.y, 0.0, 3.0);
  if (center_roughness <= 0.0 || center_coverage <= 0.0 || spatial_radius < 0.5) {
    g_dnsr_spatial[pixel] = float4(WrvClampFp16(center_radiance), saturate(center_coverage));
    return;
  }

  const int mirror = 2 * (int)(thread.x & 1u) - 1;
  const float2 offset_scale = float2(spatial_radius / 3.0, spatial_radius / 3.0);
  const float center_weight = WrvKarisWeight(center_radiance);
  float3 accumulated_radiance = center_radiance * center_weight;
  float accumulated_weight = center_weight;
  [unroll]
  for (uint i = 0u; i < 15u; ++i) {
    const int2 offset = (int2)round((float2)kReuseOffsets[i] * offset_scale);
    const int2 index = clamp(center + mirror * offset, int2(0, 0), int2(15, 15));
    const float3 tap_normal = g_normal[index.x][index.y];
    const float tap_depth = g_depth_smem[index.x][index.y];
    const float3 tap_radiance = g_radiance[index.x][index.y];
    const float normal_weight = pow(max(dot(center_normal, tap_normal), 0.0), kSpatialNormalSigma);
    const float a = length(tap_depth - center_depth) / kSpatialDepthSigma;
    const float depth_weight = exp(-0.5 * a * a);
    const float weight = normal_weight * depth_weight * WrvKarisWeight(tap_radiance);
    accumulated_weight += weight;
    accumulated_radiance += weight * tap_radiance;
  }

  const float3 resolved = accumulated_radiance / max(accumulated_weight, 1e-5);
  // Mirror Sharpness removes the spatial filter as roughness approaches 0.
  const float filter = lerp(1.0, saturate(center_roughness), saturate(refl_denoise.z));
  const float3 result = lerp(center_radiance, resolved, filter);
  g_dnsr_spatial[pixel] = float4(WrvClampFp16(result), saturate(center_coverage));
}
