// wrv_reflection_probe.hlsli - WRV M3.22 reflection probe addressing and encoding, M3.23 probe trace.
//
// One probe is a six-face cube of R32_UINT texels around the camera. A texel holds
// (quantized distance << 12) | octahedral normal (6 + 6 bits): the distance is the radial distance from the probe centre
// quantized over [0, range], the normal is the captured triangle's geometric normal facing the centre. 0xFFFFFFFF is empty,
// and a writer clamps its 20-bit distance one step below the top so a captured surface can never read as empty.
//
// Face order and basis are the standard D3D cube addressing (+X, -X, +Y, -Y, +Z, -Z): u runs left to right and v runs top
// to bottom in the face texel. The runtime GS in wrv_voxelize_gs.hpp carries its own copy of this basis because D3DCompile
// runs on that string with no include path. Keep the two identical.
//
// M3.23 traces it: WrvTraceProbe marches the front cube from a reflecting surface like a screen-space trace, so a reflection
// hit is the captured surface position on or off screen instead of a voxel-precise guess. The b9 WrvProbe block lives here
// because the capture, the seed, the debug views and the trace all read the same rows.

#ifndef WRV_REFLECTION_PROBE_HLSLI
#define WRV_REFLECTION_PROBE_HLSLI

// Mirrored by WrvProbeCb in wrv_types.hpp and read by the capture GS/PS and the seed pass, which only use the first three
// rows. The runtime GS string declares the same three rows in its own copy.
cbuffer WrvProbe : register(b9)
{
  float4 wrv_probe_front_centre;  // xyz cube centre, w = 1 when the front probe is valid
  float4 wrv_probe_back_centre;   // xyz cube centre, w = 1 while the back probe holds a fill
  float4 wrv_probe_params;        // x range (m), y resolution (texels), z target probe (0 front, 1 back), w unused
  float4 wrv_probe_trace;         // x trace steps, y base thickness (m), z texel angle (radians), w unused
};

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

// One probe-space sample for a world point: `surface` is the distance the nearest captured surface sits at in that texel's
// direction, `delta` the point's distance minus it (negative in front of the surface) and `thickness` the shell around the
// surface. The shell is the base thickness plus the texel footprint over the incidence angle, floored at 0.15 so a texel
// seen at a grazing angle cannot grow it without bound; `empty` marks a texel the capture never reached.
void WrvProbeSample(float3 world, float3 centre, uint resolution, float range, float base_thickness, float texel_angle,
                    Texture2DArray<uint> probe, out bool empty, out float surface, out float delta, out float thickness)
{
  surface = 0.0;
  delta = 0.0;
  thickness = 0.0;
  const float3 offset = world - centre;
  const float point_distance = length(offset);
  uint face = 0u;
  uint2 texel = uint2(0u, 0u);
  WrvProbeTexelFromDirection(offset, resolution, face, texel);
  const uint word = probe.Load(int4((int2)texel, (int)face, 0));
  empty = word == kWrvProbeEmpty;
  if (empty) return;
  surface = WrvProbeDistance(word, range);
  delta = point_distance - surface;
  const float incidence = abs(dot(WrvProbeDecodeNormal(word), offset / max(point_distance, 1e-4)));
  thickness = base_thickness + point_distance * texel_angle / max(incidence, 0.15);
}

static const uint kWrvProbeTraceBisections = 6u;

// M3.23 probe trace: marches the front probe's depth cube from the reflecting surface like a screen-space trace. Returns 0
// when there is nothing to trace (no valid front probe or no resolution), 1 for a miss, 2 for a thick hit and 3 for a hit;
// `hit` is the surface position and `march_distance` the travel along the ray where the crossing was found.
uint WrvTraceProbe(float3 position, float3 normal, float3 direction, Texture2DArray<uint> probe, out float3 hit,
                   out float march_distance)
{
  hit = position;
  march_distance = 0.0;
  const uint resolution = (uint)round(wrv_probe_params.y);
  if (wrv_probe_front_centre.w < 0.5 || resolution == 0u) return 0u;
  const float3 centre = wrv_probe_front_centre.xyz;
  const float range = max(wrv_probe_params.x, 1e-3);
  const float base_thickness = max(wrv_probe_trace.y, 0.0);
  const float texel_angle = max(wrv_probe_trace.z, 1e-6);
  const uint steps = clamp((uint)round(wrv_probe_trace.x), 1u, 256u);

  // Clear the reflecting surface by two texels of its own footprint, then grow every step geometrically. The growth is
  // chosen once so the configured step count spans twice the range, which is longer than the cube can hold, so the far
  // half of the cube is reached with large steps instead of the budget running out near the camera.
  const float3 origin = position + normal * max(0.05, 2.0 * texel_angle * length(position - centre));
  const float growth = clamp(pow(2.0 * range / 0.05, 1.0 / (float)steps) - 1.0, 0.02, 0.5);

  // The ray starts on its own surface's texels, where the captured surface is that same surface, so a crossing there is the
  // reflection hitting itself. Nothing counts until the ray has been in front of a surface or in empty space once.
  bool armed = false;
  bool has_candidate = false;
  float3 candidate = 0.0;
  float candidate_distance = 0.0;
  float travel = 0.0;
  [loop]
  for (uint step = 0u; step < steps; ++step) {
    const float previous_travel = travel;
    travel += max(0.05, travel * growth);
    const float3 sample_point = origin + direction * travel;
    if (length(sample_point - centre) > range) break;
    bool empty = false;
    float surface = 0.0;
    float delta = 0.0;
    float thickness = 0.0;
    WrvProbeSample(sample_point, centre, resolution, range, base_thickness, texel_angle, probe, empty, surface, delta,
                   thickness);
    if (empty || delta < -thickness) {
      armed = true;
      continue;
    }
    if (!armed) continue;
    // First sample on or behind a surface after free space: bisect the crossing, then decide whether the ray met the
    // surface or only passed behind an occluder the probe centre can see past.
    float lo = previous_travel;
    float hi = travel;
    [unroll]
    for (uint bisection = 0u; bisection < kWrvProbeTraceBisections; ++bisection) {
      const float mid = 0.5 * (lo + hi);
      bool mid_empty = false;
      float mid_surface = 0.0;
      float mid_delta = 0.0;
      float mid_thickness = 0.0;
      WrvProbeSample(origin + direction * mid, centre, resolution, range, base_thickness, texel_angle, probe, mid_empty,
                     mid_surface, mid_delta, mid_thickness);
      if (!mid_empty && mid_delta > 0.0) {
        hi = mid;
      } else {
        lo = mid;
      }
    }
    const float3 crossing = origin + direction * hi;
    bool crossing_empty = false;
    float crossing_surface = 0.0;
    float crossing_delta = 0.0;
    float crossing_thickness = 0.0;
    WrvProbeSample(crossing, centre, resolution, range, base_thickness, texel_angle, probe, crossing_empty,
                   crossing_surface, crossing_delta, crossing_thickness);
    if (!crossing_empty && abs(crossing_delta) <= crossing_thickness) {
      hit = crossing;
      march_distance = hi;
      return 3u;
    }
    if (!has_candidate && !crossing_empty) {
      // The ray is behind an occluder: what the probe centre sees along that direction is that occluder's own surface.
      candidate = centre + normalize(crossing - centre) * crossing_surface;
      candidate_distance = hi;
      has_candidate = true;
    }
    armed = false;
  }
  if (has_candidate) {
    hit = candidate;
    march_distance = candidate_distance;
    return 2u;
  }
  return 1u;
}

#endif  // WRV_REFLECTION_PROBE_HLSLI
