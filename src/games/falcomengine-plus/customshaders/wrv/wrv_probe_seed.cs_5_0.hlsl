// wrv_probe_seed.cs_5_0.hlsl - WRV M3.22 reflection probe seed.
//
// When a fill starts, the previous front probe already holds the scene around the old centre. One thread per front texel
// decodes it to a world point, re-projects that point into the new back probe, re-encodes the distance from the new centre
// and keeps the stored normal bits, so the new cube starts from everything the old one saw and only the surfaces the old
// centre could not see are left for the capture. Holes are expected: a texel the old cube could not resolve from its own
// centre simply has no sample to carry over.
//
// Inputs: t0 the front probe (six faces, 0xFFFFFFFF empty), b9 WrvProbe (both centres, range, resolution).
// Outputs: u0 the back probe, written with InterlockedMin.

#include "wrv_reflection_probe.hlsli"

Texture2DArray<uint> g_wrv_probe_front : register(t0);
RWTexture2DArray<uint> g_wrv_probe_back : register(u0);

cbuffer WrvProbe : register(b9)
{
  float4 wrv_probe_front_centre;  // xyz cube centre, w = 1 when the front probe is valid
  float4 wrv_probe_back_centre;   // xyz cube centre, w = 1 when the back probe is valid
  float4 wrv_probe_params;        // x range (m), y resolution, z target probe (0 front, 1 back)
};

[numthreads(8, 8, 1)]
void main(uint3 tid : SV_DispatchThreadID)
{
  const uint resolution = (uint)round(wrv_probe_params.y);
  const float range = wrv_probe_params.x;
  if (resolution == 0u || tid.x >= resolution || tid.y >= resolution || tid.z >= kWrvProbeFaceCount) return;

  const uint word = g_wrv_probe_front.Load(int4((int2)tid.xy, (int)tid.z, 0));
  if (word == kWrvProbeEmpty) return;

  const uint2 texel = tid.xy;
  const float3 world = wrv_probe_front_centre.xyz
      + WrvProbeDirectionFromTexel(tid.z, texel, resolution) * WrvProbeDistance(word, range);
  const float3 offset = world - wrv_probe_back_centre.xyz;
  const float distance = length(offset);
  if (!(distance <= range)) return;

  uint face = 0u;
  uint2 destination = uint2(0u, 0u);
  WrvProbeTexelFromDirection(offset, resolution, face, destination);
  const uint encoded =
      (WrvProbeQuantizeDistance(distance, range) << kWrvProbeNormalBits) | (word & kWrvProbeNormalMask);
  InterlockedMin(g_wrv_probe_back[uint3(destination, face)], encoded);
}
