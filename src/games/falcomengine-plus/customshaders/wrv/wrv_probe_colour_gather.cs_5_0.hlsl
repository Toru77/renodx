// wrv_probe_colour_gather.cs_5_0.hlsl - WRV M3.23b probe colour carry at a fill swap.
//
// When a fill completes, the new front probe holds the depth that fill captured, but its colour cube only holds what the
// fill's screen writes reached. One thread per back texel carries over what the old front already knew: the back texel's
// surface is looked up in the old front cube and, where that cube saw the same surface, its colour comes across. Surfaces
// the old centre could not see are seeded from the relit voxel clipmap at low confidence so off-screen reflections have
// 360-degree lit colour; the screen pass upgrades them to sharp HDR as soon as they are seen.
//
// Inputs: t0 the front (old) probe depth, t1 the front (old) probe colour, t2 the back probe depth, b9 WrvProbe (the old
// front centre and the fill's back centre), b11 WrvClipmap, t10..t15 the relit face radiance, s0 the face sampler.
// Outputs: u0 the back probe colour cube (the old front's premultiplied colour and its coverage confidence, carried over
// unchanged, or the voxel seed at 0.25 confidence).
//
// The b9 block is declared by wrv_reflection_probe.hlsli and b11 by wrv_common.hlsli.

#include "wrv_common.hlsli"
#include "wrv_reflection_probe.hlsli"

Texture2DArray<uint> g_probe_front_depth : register(t0);
Texture2DArray<float4> g_probe_front_colour : register(t1);
Texture2DArray<uint> g_probe_back_depth : register(t2);

RWTexture2DArray<float4> g_probe_back_colour : register(u0);

SamplerState g_face_sampler : register(s0);

[numthreads(8, 8, 1)]
void main(uint3 tid : SV_DispatchThreadID)
{
  const uint resolution = (uint)round(wrv_probe_params.y);
  if (resolution == 0u || tid.x >= resolution || tid.y >= resolution || tid.z >= kWrvProbeFaceCount) return;
  const uint3 address = uint3(tid.xy, tid.z);
  g_probe_back_colour[address] = float4(0.0, 0.0, 0.0, 0.0);

  const uint word = g_probe_back_depth.Load(int4((int2)tid.xy, (int)tid.z, 0));
  if (word == kWrvProbeEmpty) return;

  const float range = wrv_probe_params.x;
  const float distance = WrvProbeDistance(word, range);
  const float3 direction = WrvProbeDirectionFromTexel(tid.z, tid.xy, resolution);
  const float3 world_pos = wrv_probe_back_centre.xyz + direction * distance;
  const float3 offset = world_pos - wrv_probe_front_centre.xyz;
  uint face = 0u;
  uint2 texel = uint2(0u, 0u);
  WrvProbeTexelFromDirection(offset, resolution, face, texel);
  const uint front_word = g_probe_front_depth.Load(int4((int2)texel, (int)face, 0));
  if (front_word != kWrvProbeEmpty) {
    const float4 stored = g_probe_front_colour.Load(int4((int2)texel, (int)face, 0));
    if (stored.a > 0.0) {
      const float front_distance = length(offset);
      const float incidence = abs(dot(WrvProbeDecodeNormal(front_word), offset / max(front_distance, 1e-4)));
      if (abs(front_distance - WrvProbeDistance(front_word, range)) <= WrvProbeThickness(front_distance, incidence)) {
        g_probe_back_colour[address] = stored;
        return;
      }
    }
  }

  // M4.2i: unseen probe texels take the relit voxel clipmap's radiance at low confidence so off-screen reflections have
  // 360-degree lit colour; the screen pass upgrades them to sharp screen HDR as soon as they are seen.
  uint cascade = 0u;
  bool in_bounds = false;
  const float4 voxel = WrvSampleAnisoFaces(world_pos, -direction, max(wrv_cascade_voxel_size[0].x * 2.0, 0.38), 1.0,
                                           g_face_sampler, cascade, in_bounds);
  if (in_bounds && voxel.a > 0.05) {
    g_probe_back_colour[address] = float4(WrvClampFp16(voxel.rgb) * 0.25, 0.25);
  }
}
