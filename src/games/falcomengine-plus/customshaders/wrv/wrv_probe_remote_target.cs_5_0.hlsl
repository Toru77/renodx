// wrv_probe_remote_target.cs_5_0.hlsl - WRV targeted remote probe placement accumulator.
//
// One thread per downsampled pixel (every 8th pixel in x and y) scans the forward trace export (t0) and its reflection
// result (t1) for missed or occluded reflective pixels far enough from the front probe centre (> 8 m). Each qualifying
// pixel decodes its world position through b0 cb_scene viewProjInv_g and adds fixed-point (x * 16, y * 16, z * 16) and a
// count into a 16-byte RWByteAddressBuffer (u0) with InterlockedAdd. The CPU reads the buffer back asynchronously and
// places the targeted remote probe at (sum / count) / 16 + (0, 1.5, 0).
//
// Inputs: t0 g_lod_export (depth24 << 8 | lod8), t1 g_frr_in (forward trace radiance + validity; a < 0.75 or black is a
// miss or hole), b0 cb_scene (viewProjInv_g at c20), b9 WrvProbe (front centre and validity). Output: u0 16-byte
// accumulator: int32 fixed-point sums x, y, z at offsets 0/4/8, uint count at offset 12.
//
// Dispatch: one 8x8 group per 64x64 source block (group count ceil(width / 64), ceil(height / 64)); each thread samples
// p = SV_DispatchThreadID * 8, so a full-resolution dispatch also works with the extra threads exiting on bounds.

#include "wrv_reflection_probe.hlsli"

Texture2D<uint> g_lod_export : register(t0);
Texture2D<float4> g_frr_in : register(t1);
RWByteAddressBuffer g_remote_accum : register(u0);

cbuffer cb_scene : register(b0)
{
  float4x4 viewProjInv_g : packoffset(c20);
};

static const uint kWrvRemoteTargetStride = 8u;
static const float kWrvRemoteTargetMinDistance = 8.0;

[numthreads(8, 8, 1)]
void main(uint2 dispatch : SV_DispatchThreadID)
{
  const uint2 p = dispatch * kWrvRemoteTargetStride;
  uint width = 0u;
  uint height = 0u;
  g_lod_export.GetDimensions(width, height);
  if (width == 0u || height == 0u || p.x >= width || p.y >= height) return;

  const uint packed = g_lod_export.Load(int3(p, 0));
  if (packed == 0u) return;

  const float depth = float(packed >> 8u) * (1.0 / 16777215.0);
  const float2 uv = (float2(p) + 0.5) / float2(width, height);
  const float4 world_h = mul(float4(uv.x * 2.0 - 1.0, 1.0 - uv.y * 2.0, depth, 1.0), viewProjInv_g);
  const float3 position = world_h.xyz / max(world_h.w, 1e-6);
  if (!all(isfinite(position)) || wrv_probe_front_centre.w < 0.5) return;

  const float3 delta = position - wrv_probe_front_centre.xyz;
  const float dist = length(delta);
  const float vert_dist = abs(delta.y);
  const float4 frr = g_frr_in.Load(int3(p, 0));
  const bool is_hole = (frr.a < 0.75f || dot(frr.rgb, float3(1.0, 1.0, 1.0)) < 1e-4f);
  // Qualify any reflective pixel on a different floor (> 4 m vertical separation) or far from the front probe
  // (> 16 m) even if the upstairs front probe returned a wrong-room hit (frr.a == 1.0), plus any hole > 8 m away.
  const bool qualify = (vert_dist > 4.0f && dist > 8.0f) || (dist > 16.0f) || (is_hole && dist > kWrvRemoteTargetMinDistance);
  if (!qualify) return;

  const int3 fixed_position = (int3)(position * 16.0);
  g_remote_accum.InterlockedAdd(0u, asuint(fixed_position.x));
  g_remote_accum.InterlockedAdd(4u, asuint(fixed_position.y));
  g_remote_accum.InterlockedAdd(8u, asuint(fixed_position.z));
  g_remote_accum.InterlockedAdd(12u, 1u);
}
