// wrv_reflection_probe.hlsli - WRV M3.22 reflection probe addressing and encoding.
//
// One probe is a six-face cube of R32_UINT texels around the camera. A texel holds
// (quantized distance << 12) | octahedral normal (6 + 6 bits): the distance is the radial distance from the probe centre
// quantized over [0, range], the normal is the captured triangle's geometric normal facing the centre. 0xFFFFFFFF is empty,
// and a writer clamps its 20-bit distance one step below the top so a captured surface can never read as empty.
//
// Face order and basis are the standard D3D cube addressing (+X, -X, +Y, -Y, +Z, -Z): u runs left to right and v runs top
// to bottom in the face texel. The runtime GS in wrv_voxelize_gs.hpp carries its own copy of this basis because D3DCompile
// runs on that string with no include path. Keep the two identical.

#ifndef WRV_REFLECTION_PROBE_HLSLI
#define WRV_REFLECTION_PROBE_HLSLI

static const uint kWrvProbeEmpty = 0xFFFFFFFFu;
static const uint kWrvProbeFaceCount = 6u;
// 20 distance bits above 12 normal bits (6 octahedral u, 6 octahedral v).
static const uint kWrvProbeNormalBits = 12u;
static const uint kWrvProbeNormalMask = (1u << kWrvProbeNormalBits) - 1u;
static const uint kWrvProbeDistanceMax = (1u << (32u - kWrvProbeNormalBits)) - 1u;

// Cube face basis: forward[f] is the face axis, u[f] grows to the right and v[f] grows downward in that face's texels.
static const float3 kWrvProbeFaceForward[6] = {
    float3(1.0, 0.0, 0.0), float3(-1.0, 0.0, 0.0), float3(0.0, 1.0, 0.0),
    float3(0.0, -1.0, 0.0), float3(0.0, 0.0, 1.0), float3(0.0, 0.0, -1.0)};
static const float3 kWrvProbeFaceU[6] = {
    float3(0.0, 0.0, -1.0), float3(0.0, 0.0, 1.0), float3(1.0, 0.0, 0.0),
    float3(1.0, 0.0, 0.0), float3(1.0, 0.0, 0.0), float3(-1.0, 0.0, 0.0)};
static const float3 kWrvProbeFaceV[6] = {
    float3(0.0, -1.0, 0.0), float3(0.0, -1.0, 0.0), float3(0.0, 0.0, 1.0),
    float3(0.0, 0.0, -1.0), float3(0.0, -1.0, 0.0), float3(0.0, -1.0, 0.0)};

// Octahedral fold of a unit direction into 6 + 6 bits.
uint2 WrvProbeEncodeNormal(float3 normal)
{
  const float3 direction = normalize(normal);
  float2 octahedral = direction.xy / max(abs(direction.x) + abs(direction.y) + abs(direction.z), 1e-6);
  if (direction.z < 0.0) {
    octahedral = (1.0 - abs(octahedral.yx))
        * float2(octahedral.x >= 0.0 ? 1.0 : -1.0, octahedral.y >= 0.0 ? 1.0 : -1.0);
  }
  return (uint2)round(saturate(octahedral * 0.5 + 0.5) * 63.0);
}

float3 WrvProbeDecodeNormal(uint packed)
{
  // The cast form (float2)(...) takes one expression and silently drops the first argument of a comma list, so the
  // octahedral pair is built with the constructor instead.
  const float2 octahedral = float2((packed >> 6u) & 63u, packed & 63u) * (2.0 / 63.0) - 1.0;
  float3 direction = float3(octahedral, 1.0 - abs(octahedral.x) - abs(octahedral.y));
  if (direction.z < 0.0) {
    direction.xy = (1.0 - abs(direction.yx))
        * float2(direction.x >= 0.0 ? 1.0 : -1.0, direction.y >= 0.0 ? 1.0 : -1.0);
  }
  return normalize(direction);
}

// Radial distance to the 20 stored bits. The top value stays reserved for the empty sentinel, so a captured surface at the
// very edge of the range quantizes one step short of it.
uint WrvProbeQuantizeDistance(float distance, float range)
{
  const float normalised = saturate(distance / max(range, 1e-4));
  return min((uint)round(normalised * (float)kWrvProbeDistanceMax), kWrvProbeDistanceMax - 1u);
}

float WrvProbeDistance(uint word, float range)
{
  return (float)(word >> kWrvProbeNormalBits) * (range / (float)kWrvProbeDistanceMax);
}

uint WrvProbePack(float distance, float range, float3 normal)
{
  const uint2 octahedral = WrvProbeEncodeNormal(normal);
  return (WrvProbeQuantizeDistance(distance, range) << kWrvProbeNormalBits)
      | (octahedral.x << 6u) | octahedral.y;
}

// Face and texel a direction from the probe centre selects. The major axis picks the face and the two other components are
// divided by it, so the face texel is a plain perspective footprint of the direction.
void WrvProbeTexelFromDirection(float3 direction, uint resolution, out uint face, out uint2 texel)
{
  const float3 magnitude = abs(direction);
  if (magnitude.x >= magnitude.y && magnitude.x >= magnitude.z) {
    face = direction.x >= 0.0 ? 0u : 1u;
  } else if (magnitude.y >= magnitude.z) {
    face = direction.y >= 0.0 ? 2u : 3u;
  } else {
    face = direction.z >= 0.0 ? 4u : 5u;
  }
  const float inverse = 1.0 / max(dot(direction, kWrvProbeFaceForward[face]), 1e-6);
  const float2 plane = float2(dot(direction, kWrvProbeFaceU[face]), dot(direction, kWrvProbeFaceV[face])) * inverse;
  const int2 pixel = (int2)floor((plane * 0.5 + 0.5) * (float)resolution);
  texel = (uint2)clamp(pixel, int2(0, 0), int2((int)resolution - 1, (int)resolution - 1));
}

// Direction through the centre of one face texel: the inverse of WrvProbeTexelFromDirection.
float3 WrvProbeDirectionFromTexel(uint face, uint2 texel, uint resolution)
{
  const float2 plane = ((float2)texel + 0.5) * (2.0 / (float)resolution) - 1.0;
  return normalize(kWrvProbeFaceForward[face] + plane.x * kWrvProbeFaceU[face] + plane.y * kWrvProbeFaceV[face]);
}

#endif  // WRV_REFLECTION_PROBE_HLSLI
