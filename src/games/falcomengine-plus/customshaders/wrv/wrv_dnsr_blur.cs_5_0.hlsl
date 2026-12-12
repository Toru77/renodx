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

// wrv_dnsr_blur.cs_5_0.hlsl - WRV M3.3 reflection denoiser, final blur.
//
// CS 5.0 port of AMD's FFX_DNSR_Reflections_Blur (customshaders/SSR/ShaderLibDX_AMD_SSSR, MIT; see
// ffx_denoiser_reflections_blur.h and BlurReflections.hlsl). One 8x8 group per screen tile stages a 12x12 region in
// groupshared memory and applies AMD's 5x5 Gaussian with a roughness edge stop and Karis brightness (firefly rejection).
// Mirror Sharpness blends back to the center texel as roughness approaches 0. Non-denoised pixels copy the temporal result
// so the resolve always reads a complete trace-resolution image. AMD's WaveReadLaneFirst tile-mask read is a groupshared
// thread-0 broadcast.
//
// Inputs: t0 temporal result (rgb + coverage), t1 reflection guide, t2 tile mask, b10 WrvReflection.
// Outputs: u0 blurred rgb + coverage.

#define WRV_GI_SH_NO_CBUFFER
#include "../../include/mrt_normal.hlsli"
#include "wrv_common.hlsli"
#include "wrv_reflection_common.hlsli"

Texture2D<float4> g_dnsr_temporal : register(t0);
Texture2D<float4> g_refl_guide : register(t1);
Buffer<uint> g_tile_meta : register(t2);
RWTexture2D<float4> g_dnsr_blur : register(u0);

groupshared float3 g_radiance[12][12];
groupshared float g_roughness[12][12];
groupshared uint g_tile_mask;

static const float kBlurRoughnessSigmaMin = 0.001;
static const float kBlurRoughnessSigmaMax = 0.01;

void LoadTraceTexel(int2 coord, out float3 radiance, out float roughness)
{
  const uint2 trace_dims = max(uint2(refl_dims.x, refl_dims.y), uint2(1u, 1u));
  const uint2 full = max(uint2(refl_dims.z, refl_dims.w), uint2(1u, 1u));
  const uint divisor = max(refl_flags.z, 1u);
  coord = clamp(coord, int2(0, 0), int2(trace_dims) - 1);
  const uint2 pf = min(uint2(coord) * divisor + divisor / 2u, full - 1u);
  radiance = g_dnsr_temporal.Load(int3(coord, 0)).rgb;
  roughness = g_refl_guide.Load(int3(pf, 0)).x;
}

[numthreads(8, 8, 1)]
void main(uint3 group : SV_GroupID, uint3 thread : SV_GroupThreadID)
{
  const uint2 trace_dims = max(uint2(refl_dims.x, refl_dims.y), uint2(1u, 1u));
  const uint tiles_x = (trace_dims.x + 7u) >> 3u;
  const uint tile_index = group.y * tiles_x + group.x;
  const uint lane = thread.y * 8u + thread.x;
  const uint2 pixel = group.xy * 8u + thread.xy;

  if (lane == 0u) g_tile_mask = g_tile_meta[tile_index];
  GroupMemoryBarrierWithGroupSync();
  if (g_tile_mask == 0u) {
    if (all(pixel < trace_dims)) g_dnsr_blur[pixel] = g_dnsr_temporal.Load(int3(pixel, 0));
    return;
  }

  // AMD's 12x12 staging: every thread owns one texel and three threads per row fill the right and bottom bands.
  const int2 dispatch = int2(group.xy * 8u + thread.xy);
  const int2 group_thread = int2(thread.xy);
  int2 offset_0 = int2(0, 0);
  if (group_thread.x < 4) {
    offset_0 = int2(8, 0);
  } else if (group_thread.y >= 4) {
    offset_0 = int2(4, 4);
  } else {
    offset_0 = -group_thread;
  }
  const int2 offset_1 = group_thread.y < 4 ? int2(0, 8) : -group_thread;

  const int2 base = dispatch - 2;
  {
    float3 radiance;
    float roughness;
    LoadTraceTexel(base, radiance, roughness);
    g_radiance[group_thread.x][group_thread.y] = radiance;
    g_roughness[group_thread.x][group_thread.y] = roughness;
  }
  {
    float3 radiance;
    float roughness;
    LoadTraceTexel(base + offset_0, radiance, roughness);
    if (group_thread.x < 4 || group_thread.y >= 4) {
      const int2 index = group_thread + offset_0;
      g_radiance[index.x][index.y] = radiance;
      g_roughness[index.x][index.y] = roughness;
    }
  }
  {
    float3 radiance;
    float roughness;
    LoadTraceTexel(base + offset_1, radiance, roughness);
    if (group_thread.y < 4) {
      const int2 index = group_thread + offset_1;
      g_radiance[index.x][index.y] = radiance;
      g_roughness[index.x][index.y] = roughness;
    }
  }
  GroupMemoryBarrierWithGroupSync();

  if (any(pixel >= trace_dims)) return;

  const int2 center = group_thread + 2;
  const float3 center_radiance = g_radiance[center.x][center.y];
  const float center_roughness = g_roughness[center.x][center.y];
  const float4 temporal = g_dnsr_temporal.Load(int3(pixel, 0));
  if (center_roughness <= 0.0) {
    g_dnsr_blur[pixel] = float4(WrvClampFp16(center_radiance), saturate(temporal.a));
    return;
  }

  float3 sum = 0.0;
  float total_weight = 0.0;
  [unroll]
  for (int dy = -2; dy <= 2; ++dy) {
    [unroll]
    for (int dx = -2; dx <= 2; ++dx) {
      const int2 index = center + int2(dx, dy);
      const float roughness = g_roughness[index.x][index.y];
      const float gaussian_x = dx == 0 ? 6.0 : (abs(dx) == 1 ? 4.0 : 1.0);
      const float gaussian_y = dy == 0 ? 6.0 : (abs(dy) == 1 ? 4.0 : 1.0);
      const float weight = (gaussian_x * gaussian_y / 256.0)
          * (1.0 - smoothstep(kBlurRoughnessSigmaMin, kBlurRoughnessSigmaMax, abs(center_roughness - roughness)))
          * WrvKarisWeight(g_radiance[index.x][index.y]);
      sum += weight * g_radiance[index.x][index.y];
      total_weight += weight;
    }
  }

  const float3 blurred = sum / max(total_weight, 0.0001);
  const float filter = lerp(1.0, saturate(center_roughness), saturate(refl_denoise.z));
  const float3 result = lerp(center_radiance, blurred, filter);
  g_dnsr_blur[pixel] = float4(WrvClampFp16(result), saturate(temporal.a));
}
