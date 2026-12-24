// wrv_probe_to_cube.cs_5_0.hlsl - Converts the active WRV reflection probe colour array + remembered sky into a
// TextureCube-compatible RGBA16F array using Falcom's cubemap X-flip convention.
//
// Inputs: t0 probe colour array, t1 remembered sky, s0 linear clamp sampler, b12 WrvPass (wrv_ao_params.x = strength
// scale, wrv_ao_params.y = sky strength).
// Outputs: u0 global t17 cubemap mip 0 (6 array slices).

#include "wrv_common.hlsli"
#include "wrv_reflection_probe.hlsli"
#define WRV_GI_SH_NO_CBUFFER
#include "wrv_gi_sh_common.hlsli"

Texture2DArray<float4> g_probe_colour : register(t0);
Texture2D<float4> g_sky : register(t1);
SamplerState g_linear_sampler : register(s0);

RWTexture2DArray<float4> g_out_cube : register(u0);

[numthreads(8, 8, 1)]
void main(uint3 tid : SV_DispatchThreadID)
{
  uint w = 0u;
  uint h = 0u;
  uint faces = 0u;
  g_out_cube.GetDimensions(w, h, faces);
  if (tid.x >= w || tid.y >= h || tid.z >= faces) return;

  const float3 cube_dir = WrvProbeDirectionFromTexel(tid.z, tid.xy, w);
  // Falcom's cubemap lookup negates X relative to standard D3D world directions.
  const float3 world_dir = float3(-cube_dir.x, cube_dir.y, cube_dir.z);
  uint src_face = 0u;
  float2 src_plane = 0.0;
  WrvProbePlaneFromDirection(world_dir, src_face, src_plane);

  const float4 sampled = g_probe_colour.SampleLevel(g_linear_sampler, float3(src_plane * 0.5 + 0.5, (float)src_face), 0.0);
  float3 col = 0.0;
  if (sampled.a > 1e-3) {
    col = sampled.rgb / sampled.a;
  } else {
    uint sky_w = 0u;
    uint sky_h = 0u;
    g_sky.GetDimensions(sky_w, sky_h);
    if (sky_w != 0u && sky_h != 0u) {
      float3 sky_dir = float3(world_dir.x, max(world_dir.y, 0.0), world_dir.z);
      const float sky_length = length(sky_dir);
      sky_dir = sky_length > 1e-6 ? sky_dir / sky_length : float3(0.0, 1.0, 0.0);
      const float4 sky_sampled = g_sky.SampleLevel(g_linear_sampler, saturate(WrvHemiOctEncode(sky_dir) * 0.5 + 0.5), 0.0);
      if (all(isfinite(sky_sampled.rgb))) {
        col = max(sky_sampled.rgb, 0.0) * max(wrv_ao_params.y, 0.0);
      }
    }
  }
  g_out_cube[tid] = float4(WrvClampFp16(col * max(wrv_ao_params.x, 0.0)), 1.0);
}
