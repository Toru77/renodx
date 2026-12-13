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

// wrv_dnsr_temporal.cs_5_0.hlsl - WRV M3.3 reflection denoiser, temporal resolve.
//
// CS 5.0 port of AMD's FFX_DNSR_Reflections_ResolveTemporal (customshaders/SSR/ShaderLibDX_AMD_SSSR, MIT; see
// ffx_denoiser_reflections_resolve_temporal.h and ResolveTemporal.hlsl). History reprojection follows AMD's rule: a
// mirror (guide roughness below 0.05) uses the hit-distance parallax method, where the reflecting surface is extended
// along the camera ray by the reflection's ray length and that fake hit is projected through the previous frame's
// view-projection, and every rough pixel uses the existing CustomTAA_Reproject motion-vector path instead; when the
// motion path is unavailable a rough pixel may still use the hit path. The reprojected history is sampled bilinearly,
// clamped to the weighted mean and standard deviation of a 5x5 Gaussian neighbourhood (sigma 1.5 texels), weighted by
// normal, roughness and roughness
// accumulation, and mixed by Temporal Strength. Temporal Clamp is a multiple of AMD's 2.2-sigma clamp width and Mirror
// Sharpness removes a screen-space mirror's history at roughness 0 in SSR Ray Mirror mode; a probe-sourced pixel (M3.7,
// the trace pass's hand-off weight) accumulates at every roughness, and with SSR Ray Random (M3.10) every SSR-sourced pixel
// keeps its history because the ray itself is a random lobe sample that only the temporal average resolves. M3.24d: on the
// frames after a probe swap a probe-traced pixel takes its reprojected history unclamped and blends from it at the temporal
// rate, so the old probe dissolves into the new one instead of being clamped away in the swap frame.
//
// AMD's WaveReadLaneFirst tile-mask read is a groupshared thread-0 broadcast. The temporal variance mask is the same
// per-pixel bitfield AMD writes, combined with InterlockedOr in groupshared memory and stored for the next frame's
// classify pass (variance-guided extra rays).
//
// Inputs: t0 spatial result (rgb + coverage), t1 guide, t2 depth, t3 mrt0, t4 trace hit distance, t5 history radiance,
// t6 history guide (oct normal, roughness), t7 motion, t8 tile mask, t9 the trace pass's (screen-space weight, probe
// hit), b0 cb_scene view transforms, b1 the previous frame's cb_scene, b10 WrvReflection.
// Outputs: u0 the temporally denoised rgb + coverage in the DNSR history pair's write slot (M3.10: this is next frame's
// history and the blur's input), u1 temporal variance mask, u2 current history guide.

#define WRV_GI_SH_NO_CBUFFER
#include "../../include/mrt_normal.hlsli"
#include "../taa/taa_reproject.hlsli"
#include "wrv_common.hlsli"
#include "wrv_gi_sh_common.hlsli"
#include "wrv_reflection_common.hlsli"

Texture2D<float4> g_dnsr_spatial : register(t0);
Texture2D<float4> g_refl_guide : register(t1);
Texture2D<float4> g_depth : register(t2);
Texture2D<uint4> g_mrt0 : register(t3);
Texture2D<float> g_refl_distance : register(t4);
Texture2D<float4> g_history : register(t5);
Texture2D<float4> g_history_guide : register(t6);
Texture2D<float4> g_motion : register(t7);
Buffer<uint> g_tile_meta : register(t8);
Texture2D<float4> g_refl_source : register(t9);
RWTexture2D<float4> g_dnsr_temporal : register(u0);
RWBuffer<uint> g_variance : register(u1);
RWTexture2D<float4> g_guide_out : register(u2);

SamplerState g_point_sampler : register(s0);
SamplerState g_linear_sampler : register(s1);

cbuffer cb_scene : register(b0)
{
  float4x4 viewInv_g : packoffset(c4);
  float4x4 viewProjInv_g : packoffset(c20);
};

// The previous frame's cb_scene, copied on the GPU by the lighting draw. Same layout as b0, so viewProj_g sits at the
// same c16 and the world -> clip transform needs no extra packing.
cbuffer cb_scene_prev : register(b1)
{
  float4x4 viewProj_prev_g : packoffset(c16);
};

groupshared uint g_tile_mask;
groupshared uint g_temporal_variance[2];

static const float kHistoryNormalSigma = 8.0;
static const float kHistoryRoughnessSigmaMin = 0.001;
static const float kHistoryRoughnessSigmaMax = 0.01;

float Luminance(float3 color)
{
  return max(dot(color, float3(0.299, 0.587, 0.114)), 0.00001);
}

[numthreads(8, 8, 1)]
void main(uint3 group : SV_GroupID, uint3 thread : SV_GroupThreadID)
{
  const uint2 trace_dims = max(uint2(refl_dims.x, refl_dims.y), uint2(1u, 1u));
  const uint2 full = max(uint2(refl_dims.z, refl_dims.w), uint2(1u, 1u));
  const uint divisor = max(refl_flags.z, 1u);
  const uint tiles_x = (trace_dims.x + 7u) >> 3u;
  const uint tile_index = group.y * tiles_x + group.x;
  const uint2 pixel = group.xy * 8u + thread.xy;
  const uint lane = thread.y * 8u + thread.x;

  if (lane == 0u) {
    g_tile_mask = g_tile_meta[tile_index];
    g_temporal_variance[0] = 0u;
    g_temporal_variance[1] = 0u;
  }
  GroupMemoryBarrierWithGroupSync();
  const bool tile_denoiser = g_tile_mask != 0u;

  bool has_temporal_variance = false;
  if (all(pixel < trace_dims) && tile_denoiser) {
    const uint2 pf = min(pixel * divisor + divisor / 2u, full - 1u);
    const float4 guide = g_refl_guide.Load(int3(pf, 0));
    const float depth = g_depth.Load(int3(pf, 0)).x;
    const bool sky = (refl_flags.y != 0u) ? (depth <= 0.0f) : (depth >= 1.0f);
    const float3 normal = DecodeFalcomMrtNormalAsGame(g_mrt0.Load(int3(pf, 0)).xy);
    const float roughness = guide.x;
    const float4 spatial = g_dnsr_spatial.Load(int3(pixel, 0));
    const float ray_length = g_refl_distance.Load(int3(pixel, 0));
    // M3.7: the trace pass's screen-space hand-off weight says where this pixel's result came from. Below 0.99 the probe
    // trace supplied at least part of it, so a mirror there is a traced reflection and accumulates like any other covered
    // pixel.
    const bool trace_sourced = g_refl_source.Load(int3(pixel, 0)).x < 0.99;
    // M3.10: with SSR Ray Random the SSR ray is a roughness-lobe sample, so its history must stay whatever Mirror
    // Sharpness says; only the temporal average resolves it.
    const bool random_ray = (refl_ssr_flags.z & 8u) != 0u;
    const bool denoise = !sky && guide.z > 0.0 && (trace_sourced || roughness > 0.0);

    float3 result = spatial.rgb;
    if (denoise) {
      const float2 uv = (float2(pixel) + 0.5) / float2(trace_dims);
      float2 history_uv = float2(-1.0, -1.0);

      // AMD's reprojection rule: hit-distance parallax for a mirror (roughness below 0.05, where the hit distance is the
      // reflected point the surface should follow) and the motion-vector path for everything else, since a rough hit has
      // no single originating point on the surface. When the motion path is unavailable a rough pixel keeps the hit path.
      if (refl_denoiser.z >= 0.5 && ray_length > 0.0 && refl_flags.w != 0u
          && (roughness < 0.05 || refl_variance.w < 0.5)) {
        const float4 world_h = mul(float4(uv.x * 2.0 - 1.0, 1.0 - uv.y * 2.0, depth, 1.0), viewProjInv_g);
        const float3 position = world_h.xyz / max(world_h.w, 1e-6);
        const float3 camera = float3(viewInv_g._m30, viewInv_g._m31, viewInv_g._m32);
        const float3 hit_world = position + normalize(position - camera) * ray_length;
        const float4 previous_clip = mul(float4(hit_world, 1.0), viewProj_prev_g);
        if (previous_clip.w > 1e-6) {
          history_uv = float2(previous_clip.x, -previous_clip.y) / previous_clip.w * 0.5 + 0.5;
        }
      }

      // Motion-vector fallback through the helper the GI temporal pass already uses.
      if ((any(history_uv < 0.0) || any(history_uv > 1.0)) && refl_variance.w >= 0.5) {
        float motion_pixels = 0.0;
        float depth_spread = 0.0;
        history_uv = CustomTAA_Reproject(uv, g_depth, g_point_sampler, g_motion, g_linear_sampler,
                                         float2(1.0, 1.0) / float2(full), float2(1.0, 1.0), motion_pixels, depth_spread);
      }

      if (refl_flags.w != 0u && all(history_uv > 0.0) && all(history_uv < 1.0)) {
        // Neighbourhood mean and standard deviation from a 5x5 Gaussian of the spatially denoised result. Temporal Clamp
        // is a multiple of AMD's 2.2-sigma clamp width.
        const float gaussian_sigma = 1.5;
        float weight_sum = 0.0;
        float3 color_sum = 0.0;
        float3 color_sum_squared = 0.0;
        [unroll]
        for (int dy = -2; dy <= 2; ++dy) {
          [unroll]
          for (int dx = -2; dx <= 2; ++dx) {
            const float2 offset = float2(dx, dy);
            const float weight = exp(-dot(offset, offset) / (2.0 * gaussian_sigma * gaussian_sigma));
            const int2 coord = clamp(int2(pixel) + int2(dx, dy), int2(0, 0), int2(trace_dims) - 1);
            const float3 value = g_dnsr_spatial.Load(int3(coord, 0)).rgb;
            weight_sum += weight;
            color_sum += value * weight;
            color_sum_squared += value * value * weight;
          }
        }
        const float3 color_mean = color_sum / weight_sum;
        const float3 color_std =
            sqrt(max(color_sum_squared / weight_sum - color_mean * color_mean, 0.0));
        const float clamp_width = 2.2 * max(refl_denoise.y, 0.1);
        const float3 radiance_min = color_mean - color_std * clamp_width;
        const float3 radiance_max = color_mean + color_std * clamp_width;

        // History radiance is sampled bilinearly at the reprojected uv; the guide below stays a nearest load.
        const int2 history_texel = clamp((int2)(history_uv * float2(trace_dims)), int2(0, 0), int2(trace_dims) - 1);
        const float3 history_raw = g_history.SampleLevel(g_linear_sampler, history_uv, 0.0).rgb;
        // AMD's ClipAABB: clip toward the neighbourhood box, never past its mean.
        const float3 aabb_center = color_mean;
        const float3 aabb_extent = 0.5 * (radiance_max - radiance_min) + 0.001;
        const float3 aabb_offset = history_raw - aabb_center;
        const float3 aabb_normalized = abs(aabb_offset / aabb_extent);
        const float aabb_max_unit = max(max(aabb_normalized.x, aabb_normalized.y), aabb_normalized.z);
        const float3 history_clamped =
            aabb_max_unit > 1.0 ? aabb_center + aabb_offset / aabb_max_unit : history_raw;
        // During a probe swap the old probe's reflection dissolves into the new one at the temporal rate instead of being
        // clamped away, which would change every probe-traced reflection in one frame.
        const float swap_transition = trace_sourced ? saturate(refl_denoise.w) : 0.0;
        const float3 history = lerp(history_clamped, history_raw, swap_transition);
        const bool history_finite = all(isfinite(history));
        if (history_finite) {
          const float4 history_guide = g_history_guide.Load(int3(history_texel, 0));
          const float3 history_normal = WrvOctDecode(history_guide.xy);
          const float history_roughness = history_guide.z;
          // Mirror Sharpness keeps a screen-space mirror's history out at roughness 0 in SSR Ray Mirror mode. A
          // trace-sourced pixel is a traced reflection and a Random-mode SSR pixel is a lobe sample, so both keep full
          // history whatever their roughness.
          const float filter = (trace_sourced || random_ray)
              ? 1.0
              : lerp(1.0, saturate(roughness), saturate(refl_denoise.z));
          const float normal_weight = pow(max(dot(normal, history_normal), 0.0), kHistoryNormalSigma);
          const float roughness_weight = 1.0
              - smoothstep(kHistoryRoughnessSigmaMin, kHistoryRoughnessSigmaMax, abs(roughness - history_roughness));
          const float accumulate = trace_sourced ? 1.0 : smoothstep(0.0, 0.00001, roughness);
          const float accumulation =
              saturate(refl_denoise.x) * normal_weight * roughness_weight * accumulate * filter;
          result = lerp(spatial.rgb, history, accumulation);
          has_temporal_variance =
              abs(Luminance(history_raw) - Luminance(result)) / max(max(Luminance(history_raw), Luminance(result)), 0.00001)
              > max(refl_variance.x, 0.0);
        }
      }
    }

    if (!all(isfinite(result))) result = 0.0;
    g_dnsr_temporal[pixel] = float4(WrvClampFp16(result), saturate(spatial.a));
    g_guide_out[pixel] = float4(WrvOctEncode(normal), roughness, 1.0);
  } else if (all(pixel < trace_dims)) {
    const uint2 pf = min(pixel * divisor + divisor / 2u, full - 1u);
    const float3 normal = DecodeFalcomMrtNormalAsGame(g_mrt0.Load(int3(pf, 0)).xy);
    const float roughness = g_refl_guide.Load(int3(pf, 0)).x;
    const float4 spatial = g_dnsr_spatial.Load(int3(pixel, 0));
    g_dnsr_temporal[pixel] = float4(WrvClampFp16(spatial.rgb), saturate(spatial.a));
    g_guide_out[pixel] = float4(WrvOctEncode(normal), roughness, 1.0);
  }

  if (has_temporal_variance
      && all(pixel < trace_dims)) {
    const uint bit = 1u << (((pixel.y & 3u) << 3u) | (pixel.x & 7u));
    InterlockedOr(g_temporal_variance[(pixel.y & 7u) >> 2u], bit);
  }
  GroupMemoryBarrierWithGroupSync();
  if (lane == 0u) {
    const uint base = 2u * (group.y * tiles_x + group.x);
    g_variance[base + 0u] = g_temporal_variance[0];
    g_variance[base + 1u] = g_temporal_variance[1];
  }
}
