// wrv_probe_seed.cs_5_0.hlsl - WRV M3.22 reflection probe seed.
//
// When a fill starts, the previous front probe already holds the scene around the old centre. One thread per front texel
// decodes it to a world point and a surface normal, re-projects that point into the new back probe, and writes the
// distance along the destination texel's centre ray rather than the point's own direction, because every reader treats a
// texel's distance as lying on that centre ray: at a grazing angle a sub-texel direction offset would otherwise become a
// large distance error. The seed keeps the stored normal bits, flipped to face the new centre the way a capture stores
// them. A seed word carries kWrvProbeSeedFlag, so the new fill's own captures replace it in every texel they reach, and
// only the surfaces the new centre cannot see keep their seeded value.
//
// Inputs: t0 the front probe (six faces, 0xFFFFFFFF empty), b9 WrvProbe (both centres, range, resolution).
// Outputs: u0 the back probe, written with InterlockedMin.
//
// The b9 block is declared by wrv_reflection_probe.hlsli.

#include "wrv_reflection_probe.hlsli"

Texture2DArray<uint> g_wrv_probe_front : register(t0);
RWTexture2DArray<uint> g_wrv_probe_back : register(u0);

[numthreads(8, 8, 1)]
void main(uint3 tid : SV_DispatchThreadID)
{
  const uint resolution = (uint)round(wrv_probe_params.y);
  const float range = wrv_probe_params.x;
  if (resolution == 0u || tid.x >= resolution || tid.y >= resolution || tid.z >= kWrvProbeFaceCount) return;

  const uint word = g_wrv_probe_front.Load(int4((int2)tid.xy, (int)tid.z, 0));
  if (word == kWrvProbeEmpty) return;

  const float3 world = wrv_probe_front_centre.xyz
      + WrvProbeDirectionFromTexel(tid.z, tid.xy, resolution) * WrvProbeDistance(word, range);
  const float3 normal = WrvProbeDecodeNormal(word);
  const float3 offset = world - wrv_probe_back_centre.xyz;
  const float distance = length(offset);
  if (!(distance <= range)) return;

  uint face = 0u;
  uint2 destination = uint2(0u, 0u);
  WrvProbeTexelFromDirection(offset, resolution, face, destination);
  const float3 direction = WrvProbeDirectionFromTexel(face, destination, resolution);
  const float incidence = abs(dot(direction, normal));
  if (incidence < 0.15) return;
  // Distance along the centre ray, where the old point's plane intersects it; the shell check keeps that plane
  // extrapolation from running off at the face edges and on curved surfaces.
  const float centre_distance = dot(offset, normal) / dot(direction, normal);
  if (!(centre_distance > 0.0) || !(centre_distance <= range)) return;
  if (!(abs(centre_distance - distance) <= WrvProbeThickness(distance, incidence))) return;

  const float3 facing_normal = dot(normal, direction) > 0.0 ? -normal : normal;
  const uint encoded = WrvProbePack(centre_distance, range, facing_normal) | kWrvProbeSeedFlag;
  InterlockedMin(g_wrv_probe_back[uint3(destination, face)], encoded);
}
