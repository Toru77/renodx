// wrv_reflection_probe.hlsli - WRV M3.22 reflection probe addressing and encoding, M3.23 probe trace, M3.23b probe colour.
//
// One probe is a six-face cube of R32_UINT texels around the camera. A texel holds
// (seed flag << 31) | (quantized distance << 12) | octahedral normal (6 + 6 bits): the distance is the radial distance
// from the probe centre quantized over [0, range], the normal is the captured triangle's geometric normal facing the
// centre. 0xFFFFFFFF is empty, and a writer clamps its 19-bit distance one step below the top so a captured surface can
// never read as empty. M3.23c seeds a fill from the previous probe: a seed word sets the top bit, so it sorts above every
// captured word and an InterlockedMin capture always replaces a seed in its texel, while seeds still order by distance
// among themselves. Decoders mask that bit off before shifting the distance out.
//
// Face order and basis are the standard D3D cube addressing (+X, -X, +Y, -Y, +Z, -Z): u runs left to right and v runs top
// to bottom in the face texel. The runtime GS in wrv_voxelize_gs.hpp carries its own copy of this basis because D3DCompile
// runs on that string with no include path. Keep the two identical.
//
// M3.23 traces it: WrvTraceProbe marches the front cube from a reflecting surface like a screen-space trace, so a reflection
// hit is the captured surface position on or off screen instead of a voxel-precise guess. M3.23b gives every probe a colour
// cube of the same shape that holds the lit screen colour of the surface in each texel, so a hit reads the exact colour the
// surface showed rather than a world-cache cell's estimate. M3.24a gives that cube a mip chain: every coarser level is the
// plain 2x2 box average of the level above, so the chain stays premultiplied (rgb 0 and alpha 0 where the screen never saw
// the texel, and rgb colour * alpha where it did, with alpha the coverage confidence the screen pass ramps up over a few
// frames) and a lookup divides by alpha to recover the coverage-weighted colour a roughness footprint covers. M3.24c reads
// that chain upward from a hit's footprint level where the hit's own texels carry no colour, so an unseen hit takes the
// blurred colour of the surfaces around it instead of WRV's voxel radiance. The b9 WrvProbe block lives here because the
// capture, the seed, the colour passes, the debug views and the trace all read the same rows.

#ifndef WRV_REFLECTION_PROBE_HLSLI
#define WRV_REFLECTION_PROBE_HLSLI

// Mirrored by WrvProbeCb in wrv_types.hpp and read by the capture GS/PS and the seed pass, which only use the first four
// rows. The runtime GS string declares the same four rows in its own copy. The extra-centre and multi rows are appended
// after them so every existing 64-byte capture, seed and mip layout stays unchanged.
cbuffer WrvProbe : register(b9)
{
  float4 wrv_probe_front_centre;  // xyz cube centre, w = 1 when the front probe is valid
  float4 wrv_probe_back_centre;   // xyz cube centre, w = direct-lit probe capture brightness scale [0.25..3.0]
  float4 wrv_probe_params;        // x range (m), y resolution (texels), z target probe (0 front, 1 back), w probe
                                  // roughness blur (mip LOD scale)
  float4 wrv_probe_trace;         // x trace steps, y base thickness (m), z texel angle (radians), w 1 = probe colour on
  float4 wrv_probe_extra_centres[4];  // xyz extra probe k (k = 1..4) world centre, w = 1 if valid
  uint4 wrv_probe_multi;              // x extra_probe_count (0..4), y slice_stride (6), z remote_slot (1..4 or 0),
                                      // w flags
};

static const uint kWrvProbeEmpty = 0xFFFFFFFFu;
static const uint kWrvProbeFaceCount = 6u;
// 19 distance bits above 12 normal bits (6 octahedral u, 6 octahedral v), plus the seed flag in the top bit.
static const uint kWrvProbeNormalBits = 12u;
static const uint kWrvProbeNormalMask = (1u << kWrvProbeNormalBits) - 1u;
static const uint kWrvProbeDistanceMax = (1u << 19u) - 1u;
static const uint kWrvProbeSeedFlag = 1u << 31u;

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

// Radial distance to the 19 stored bits. The top value stays reserved for the empty sentinel, so a captured surface at the
// very edge of the range quantizes one step short of it.
uint WrvProbeQuantizeDistance(float distance, float range)
{
  const float normalised = saturate(distance / max(range, 1e-4));
  return min((uint)round(normalised * (float)kWrvProbeDistanceMax), kWrvProbeDistanceMax - 1u);
}

float WrvProbeDistance(uint word, float range)
{
  return (float)((word & ~kWrvProbeSeedFlag) >> kWrvProbeNormalBits) * (range / (float)kWrvProbeDistanceMax);
}

uint WrvProbePack(float distance, float range, float3 normal)
{
  const uint2 octahedral = WrvProbeEncodeNormal(normal);
  return (WrvProbeQuantizeDistance(distance, range) << kWrvProbeNormalBits)
      | (octahedral.x << 6u) | octahedral.y;
}

// Face and the face's plane coordinates in [-1, 1], u to the right and v down. The major axis picks the face and the two
// other components are divided by it, so the plane is a plain perspective footprint of the direction.
void WrvProbePlaneFromDirection(float3 direction, out uint face, out float2 plane)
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
  plane = float2(dot(direction, kWrvProbeFaceU[face]), dot(direction, kWrvProbeFaceV[face])) * inverse;
}

// Face and texel a direction from the probe centre selects. This is the integer address the capture writes and the trace
// and gathers read; WrvProbeColour keeps the continuous coordinate the same plane mapping yields.
void WrvProbeTexelFromDirection(float3 direction, uint resolution, out uint face, out uint2 texel)
{
  float2 plane = 0.0;
  WrvProbePlaneFromDirection(direction, face, plane);
  const int2 pixel = (int2)floor((plane * 0.5 + 0.5) * (float)resolution);
  texel = (uint2)clamp(pixel, int2(0, 0), int2((int)resolution - 1, (int)resolution - 1));
}

// Direction through the centre of one face texel: the inverse of WrvProbeTexelFromDirection.
float3 WrvProbeDirectionFromTexel(uint face, uint2 texel, uint resolution)
{
  const float2 plane = ((float2)texel + 0.5) * (2.0 / (float)resolution) - 1.0;
  return normalize(kWrvProbeFaceForward[face] + plane.x * kWrvProbeFaceU[face] + plane.y * kWrvProbeFaceV[face]);
}

// Shell around a captured surface at `distance`: the base thickness plus the texel footprint over the incidence angle,
// floored at 0.15 so a texel seen at a grazing angle cannot grow it without bound. The trace, the screen-to-colour write and
// the colour lookup all compare a point against a captured surface with this, so they agree about where that surface is.
float WrvProbeThickness(float distance, float incidence)
{
  return max(wrv_probe_trace.y, 0.0) + distance * max(wrv_probe_trace.z, 1e-6) / max(incidence, 0.15);
}

// One probe-space sample for a world point: `surface` is the distance the nearest captured surface sits at in that texel's
// direction, `delta` the point's distance minus it (negative in front of the surface) and `thickness` the shell around the
// surface. `empty` marks a texel the capture never reached. `slice_base` addresses the probe's six faces in a multi-probe
// array, and `centre` selects the probe whose space `world` is measured in.
void WrvProbeSampleAt(float3 world, float3 centre, uint resolution, float range, uint slice_base,
                      Texture2DArray<uint> probe, out bool empty, out float surface, out float delta, out float thickness,
                      out float3 surface_normal)
{
  surface = 0.0;
  delta = 0.0;
  thickness = 0.0;
  surface_normal = float3(0.0, 0.0, 0.0);
  const float3 offset = world - centre;
  const float point_distance = length(offset);
  uint face = 0u;
  uint2 texel = uint2(0u, 0u);
  WrvProbeTexelFromDirection(offset, resolution, face, texel);
  const uint word = probe.Load(int4((int2)texel, (int)(slice_base + face), 0));
  empty = word == kWrvProbeEmpty;
  if (empty) return;
  surface = WrvProbeDistance(word, range);
  delta = point_distance - surface;
  const float3 decoded_normal = WrvProbeDecodeNormal(word);
  surface_normal = decoded_normal;
  const float incidence = abs(dot(decoded_normal, offset / max(point_distance, 1e-4)));
  thickness = WrvProbeThickness(point_distance, incidence);
}

// Front-probe shorthand kept for every existing caller: slice 0 at the camera-anchored centre.
void WrvProbeSample(float3 world, float3 centre, uint resolution, float range, Texture2DArray<uint> probe, out bool empty,
                    out float surface, out float delta, out float thickness, out float3 surface_normal)
{
  WrvProbeSampleAt(world, centre, resolution, range, 0u, probe, empty, surface, delta, thickness, surface_normal);
}

// M3.23b: bilinear colour a probe hit reads from the colour cube that matches the depth cube it hit. The hit's direction
// gives the face and the continuous texel coordinate exactly as the capture and trace address that face; each of the four
// neighbouring texels contributes its bilinear weight only when it holds a surface at the hit's distance (within that
// texel's own shell) and the screen pass has seen it. M3.24d: mip 0 is premultiplied with alpha as a coverage confidence
// that ramps in over a few frames, so `weight` is the summed bilinear weight times the stored alpha and the caller's blend
// toward `value` fades a newly seen texel in as its coverage grows.
// M3.24a: a positive `lod` then samples the colour cube's mip chain at the hit's own plane coordinate and divides by the
// stored alpha, which is the coverage-weighted colour of the roughness footprint SSR would blur to. A coarse texel nothing
// has covered keeps the mip-0 value, so an unseen region never reads as black.
bool WrvProbeColourAt(float3 hit, Texture2DArray<uint> depth, Texture2DArray<float4> colour,
                      SamplerState colour_sampler, float lod, float3 centre, uint slice_base, out float3 value,
                      out float weight)
{
  value = 0.0;
  weight = 0.0;
  const uint resolution = (uint)round(wrv_probe_params.y);
  if (resolution == 0u) return false;
  const float range = max(wrv_probe_params.x, 1e-3);
  const float3 offset = hit - centre;
  const float hit_distance = length(offset);
  uint face = 0u;
  float2 plane = 0.0;
  WrvProbePlaneFromDirection(offset, face, plane);
  // A texel centre sits at its integer index + 0.5, so this continuous coordinate is the address the integer lookup floors
  // to, and the fraction is how far the hit lies toward the next texel.
  const float2 coord = (plane * 0.5 + 0.5) * (float)resolution - 0.5;
  const int2 base = (int2)floor(coord);
  const float2 fraction = coord - (float2)base;
  const uint slice = slice_base + face;
  float3 sum = 0.0;
  float weight_sum = 0.0;
  float coverage_sum = 0.0;
  [unroll]
  for (uint corner = 0u; corner < 4u; ++corner) {
    const int2 neighbour = int2((int)(corner & 1u), (int)(corner >> 1u));
    const float2 axis_weight = lerp(1.0 - fraction, fraction, (float2)neighbour);
    const float bilinear = axis_weight.x * axis_weight.y;
    if (bilinear <= 0.0) continue;
    const int2 texel = clamp(base + neighbour, int2(0, 0), int2((int)resolution - 1, (int)resolution - 1));
    const uint word = depth.Load(int4(texel, (int)slice, 0));
    if (word == kWrvProbeEmpty) continue;
    const float4 stored = colour.Load(int4(texel, (int)slice, 0));
    if (stored.a <= 0.0) continue;
    const float incidence = abs(dot(WrvProbeDecodeNormal(word), offset / max(hit_distance, 1e-4)));
    if (abs(hit_distance - WrvProbeDistance(word, range)) > WrvProbeThickness(hit_distance, incidence)) continue;
    sum += stored.rgb * bilinear;
    weight_sum += bilinear * stored.a;
    coverage_sum += bilinear * saturate(stored.a * 2.0);
  }
  if (weight_sum <= 0.0) return false;
  value = sum / weight_sum;
  weight = saturate(coverage_sum);
  if (lod > 0.0) {
    const float4 filtered = colour.SampleLevel(colour_sampler, float3(plane * 0.5 + 0.5, (float)slice), lod);
    if (filtered.a > 1e-4) value = filtered.rgb / filtered.a;
  }
  return true;
}

// Front-probe shorthand kept for every existing caller: slice 0 at the camera-anchored centre.
bool WrvProbeColour(float3 hit, Texture2DArray<uint> depth, Texture2DArray<float4> colour, SamplerState colour_sampler,
                    float lod, out float3 value, out float weight)
{
  value = 0.0;
  weight = 0.0;
  if (wrv_probe_front_centre.w < 0.5) return false;
  return WrvProbeColourAt(hit, depth, colour, colour_sampler, lod, wrv_probe_front_centre.xyz, 0u, value, weight);
}

// M3.24c: the fill for a probe hit whose surface the colour cube has not seen. It walks the mip chain from the hit's
// footprint level upward and returns the first level with coverage, so an unseen hit takes the blurred colour of the
// nearby surfaces the screen has seen and its brightness comes from the screen instead of WRV's own voxel lighting.
// Every level is the premultiplied box average of the one above, so the stored alpha is the covered share and dividing by
// it recovers that coverage-weighted colour. Returns false when no level holds any coverage.
bool WrvProbeColourFillAt(float3 hit, Texture2DArray<float4> colour, SamplerState colour_sampler, float start_lod,
                          float3 centre, uint slice_base, out float3 value)
{
  value = 0.0;
  const uint resolution = (uint)round(wrv_probe_params.y);
  if (resolution == 0u) return false;
  uint face = 0u;
  float2 plane = 0.0;
  WrvProbePlaneFromDirection(hit - centre, face, plane);
  const uint slice = slice_base + face;
  uint colour_w = 0u;
  uint colour_h = 0u;
  uint colour_faces = 0u;
  uint colour_levels = 1u;
  colour.GetDimensions(0u, colour_w, colour_h, colour_faces, colour_levels);
  [loop]
  for (uint level = max((uint)ceil(start_lod), 1u); level < colour_levels; ++level) {
    const float4 sampled = colour.SampleLevel(colour_sampler, float3(plane * 0.5 + 0.5, (float)slice), (float)level);
    if (sampled.a > 0.01) {
      value = sampled.rgb / sampled.a;
      return true;
    }
  }
  return false;
}

// Front-probe shorthand kept for every existing caller: slice 0 at the camera-anchored centre.
bool WrvProbeColourFill(float3 hit, Texture2DArray<float4> colour, SamplerState colour_sampler, float start_lod,
                        out float3 value)
{
  value = 0.0;
  if (wrv_probe_front_centre.w < 0.5) return false;
  return WrvProbeColourFillAt(hit, colour, colour_sampler, start_lod, wrv_probe_front_centre.xyz, 0u, value);
}

static const uint kWrvProbeTraceBisections = 6u;

// M3.23 probe trace: marches a probe's depth cube from the reflecting surface like a screen-space trace. Returns 0 when
// there is nothing to trace (no resolution, and for the front wrapper no valid front probe), 1 for a miss, 2 for a thick
// hit or a ray the probe cannot see the start of (never armed behind a captured surface, where `hit_position` and
// `hit_distance` stay at their defaults) and 3 for a hit; `hit_position` is the surface position and `hit_distance` the
// travel along the ray where the crossing was found. `centre` and `slice_base` select the probe cube in a multi-probe
// array; the caller checks that probe's validity flag.
uint WrvTraceProbeAt(float3 origin, float3 normal, float3 direction, Texture2DArray<uint> probe, float3 centre,
                     uint slice_base, out float3 hit_position, out float hit_distance)
{
  hit_position = origin;
  hit_distance = 0.0;
  const uint resolution = (uint)round(wrv_probe_params.y);
  if (resolution == 0u) return 0u;
  const float range = max(wrv_probe_params.x, 1e-3);
  const float texel_angle = max(wrv_probe_trace.z, 1e-6);
  const uint steps = clamp((uint)round(wrv_probe_trace.x), 1u, 256u);

  // Clear the reflecting surface by two texels of its own footprint, then grow every step geometrically. The growth is
  // chosen once so the configured step count spans twice the range, which is longer than the cube can hold, so the far
  // half of the cube is reached with large steps instead of the budget running out near the camera.
  const float3 march_origin = origin + normal * max(0.05, 2.0 * texel_angle * length(origin - centre));
  const float self_clear = max(0.5, 4.0 * texel_angle * length(march_origin - centre));
  const float min_step = range > 128.0 ? 0.10 : 0.05;
  const float growth = clamp(pow(1.25 * range / min_step, 1.0 / (float)steps) - 1.0, 0.02, 0.5);

  // The ray starts on its own surface's texels, where the captured surface is that same surface, so a crossing there is the
  // reflection hitting itself. Nothing counts until the ray has been in front of a surface or in empty space once.
  bool armed = false;
  bool blocked = false;
  bool has_candidate = false;
  float3 candidate = 0.0;
  float candidate_distance = 0.0;
  float occluder_surface = 0.0;
  float travel = 0.0;
  [loop]
  for (uint step = 0u; step < steps; ++step) {
    const float previous_travel = travel;
    travel += max(min_step, travel * growth);
    const float3 sample_point = march_origin + direction * travel;
    if (length(sample_point - centre) > range) break;
    bool empty = false;
    float surface = 0.0;
    float delta = 0.0;
    float thickness = 0.0;
    float3 sample_normal = float3(0.0, 0.0, 0.0);
    WrvProbeSampleAt(sample_point, centre, resolution, range, slice_base, probe, empty, surface, delta, thickness,
                     sample_normal);
    if (empty || delta < -thickness) {
      armed = true;
      continue;
    }
    if (!armed) {
      if (travel > self_clear && abs(delta) <= thickness && surface > occluder_surface + thickness) {
        if (dot(direction, sample_normal) < 0.0
            && !(normal.y > 0.8 && direction.y > 0.0
                 && sample_normal.y > 0.85 && dot(direction, sample_normal) > 0.0)) {
          hit_position = sample_point;
          hit_distance = travel;
          return 3u;
        }
        if (delta < 0.0) {
          armed = true;
          continue;
        }
      }
      blocked = true;
      continue;
    }
    if (delta <= 0.0) {
      continue;
    }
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
      float3 mid_normal = float3(0.0, 0.0, 0.0);
      WrvProbeSampleAt(march_origin + direction * mid, centre, resolution, range, slice_base, probe, mid_empty,
                       mid_surface, mid_delta, mid_thickness, mid_normal);
      if (!mid_empty && mid_delta > 0.0) {
        hi = mid;
      } else {
        lo = mid;
      }
    }
    const float3 crossing = march_origin + direction * hi;
    bool crossing_empty = false;
    float crossing_surface = 0.0;
    float crossing_delta = 0.0;
    float crossing_thickness = 0.0;
    float3 crossing_normal = float3(0.0, 0.0, 0.0);
    WrvProbeSampleAt(crossing, centre, resolution, range, slice_base, probe, crossing_empty, crossing_surface,
                     crossing_delta, crossing_thickness, crossing_normal);
    if (!crossing_empty && normal.y > 0.8 && direction.y > 0.0
        && crossing_normal.y > 0.85 && dot(direction, crossing_normal) > 0.0) {
      continue;
    }
    if (!crossing_empty && abs(crossing_delta) <= crossing_thickness) {
      hit_position = crossing;
      hit_distance = hi;
      return 3u;
    }
    if (!has_candidate && !crossing_empty) {
      // The ray is behind an occluder: what the probe centre sees along that direction is that occluder's own surface.
      candidate = centre + normalize(crossing - centre) * crossing_surface;
      candidate_distance = hi;
      has_candidate = true;
    }
    if (!crossing_empty) {
      occluder_surface = max(occluder_surface, crossing_surface);
    }
    armed = false;
  }
  if (has_candidate) {
    hit_position = candidate;
    hit_distance = candidate_distance;
    return 2u;
  }
  if (blocked && !armed) return 2u;
  return 1u;
}

// Front-probe shorthand kept for every existing caller: slice 0 at the camera-anchored centre.
uint WrvTraceProbe(float3 position, float3 normal, float3 direction, Texture2DArray<uint> probe, out float3 hit,
                   out float march_distance)
{
  hit = position;
  march_distance = 0.0;
  if (wrv_probe_front_centre.w < 0.5) return 0u;
  return WrvTraceProbeAt(position, normal, direction, probe, wrv_probe_front_centre.xyz, 0u, hit, march_distance);
}

#endif  // WRV_REFLECTION_PROBE_HLSLI
