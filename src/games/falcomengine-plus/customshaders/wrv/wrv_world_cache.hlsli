// wrv_world_cache.hlsli - WRV M3.21 world-space lit-colour cache.
//
// The M3.13 camera cube is replaced by a hash table of small world cells: the write pass stores each visible pixel's lit
// screen colour at that pixel's world position, and the reflection lookup reads it where the ray's hit lands, so a
// surface seen from anywhere keeps its colour at its fixed world position with no reprojection. Cells are 0.025 m at the
// camera and double with distance, so the near field keeps screen detail and a far wall still spans several cells. A
// sample is written at its fine level L and at L + 3, which a rough reflection's footprint reads. The writer and the
// lookup hash a cell the same way, so they can never disagree about which entry holds it.

#ifndef WRV_WORLD_CACHE_HLSLI
#define WRV_WORLD_CACHE_HLSLI

// Base cell edge in metres at level 0; level L doubles it L times. Level 7 is a 3.2 m cell.
static const float kWrvWCacheCell = 0.025;
// An entry nobody has written for this many frames is free for another cell to take over.
static const uint kWrvWCacheStaleFrames = 1800u;
// Safety cap so two mirror-like surfaces cannot build up through the cache's memory.
static const float kWrvReflCacheMaxValue = 64.0;

// The fine level of a world position: full screen detail at the camera, one level coarser every time the distance
// doubles beyond 4 m.
uint WrvWCacheLevel(float3 world, float3 camera)
{
  const float distance_to_camera = length(world - camera);
  return (uint)clamp(floor(log2(max(distance_to_camera / 4.0, 1.0))), 0.0, 7.0);
}

float WrvWCacheCellSize(uint level)
{
  return kWrvWCacheCell * exp2((float)level);
}

// PCG-style integer mixer: a small change in the cell spreads over all 32 bits.
uint WrvWCacheMix(uint value)
{
  value ^= value >> 16u;
  value *= 0x7feb352du;
  value ^= value >> 15u;
  value *= 0x846ca68bu;
  value ^= value >> 16u;
  return value;
}

// One cell, two hashes from one mix: x picks the slot (& entry_count - 1), y is the fingerprint the entry stores. The
// fingerprint is forced odd so a zero key always means an empty entry.
uint2 WrvWCacheHash(int3 cell, uint level)
{
  const uint seed = (uint)cell.x * 0x9e3779b1u ^ (uint)cell.y * 0x85ebca77u ^ (uint)cell.z * 0xc2b2ae3du
      ^ level * 0x27d4eb2fu;
  return uint2(WrvWCacheMix(seed + 0x165667b1u), WrvWCacheMix(seed + 0x9e3779b9u) | 1u);
}

// Half-float packing of one entry's colour words: y = r | g << 16, z = b. 2^22 entries of four words cost 64 MB.
uint2 WrvWCachePackColor(float3 colour)
{
  const uint3 packed = uint3(f32tof16(colour.r), f32tof16(colour.g), f32tof16(colour.b));
  return uint2(packed.x | (packed.y << 16u), packed.z);
}

float3 WrvWCacheUnpackColor(uint4 entry)
{
  return float3(f16tof32(entry.y & 0xFFFFu), f16tof32(entry.y >> 16u), f16tof32(entry.z));
}

// True when an entry that already carries a fingerprint still describes the scene this frame.
bool WrvWCacheEntryFresh(uint4 entry, uint frame)
{
  return entry.x != 0u && frame >= entry.w && frame - entry.w <= kWrvWCacheStaleFrames;
}

// Kai marks dynamic characters in mrt0.z bit 8; Sora keeps the rigid flag in mrt0.w (bit 3 set, bit 0 clear) and the
// skin/cloth material bits at bits 0 and 6. The same two tests wrv_inject_gbuf uses, so an excluded character is the
// one the rest of WRV excludes.
bool WrvWCacheIsCharacter(uint4 mrt0, uint profile)
{
  return profile >= 2u ? (mrt0.z & 0x100u) != 0u
                       : ((mrt0.w & 8u) == 0u || (mrt0.w & 1u) != 0u || (mrt0.w & 64u) != 0u);
}

// Trilinear sample of the eight cells around `position` at `level`. Cell centres sit at (id + 0.5) * cell. Only entries
// present and fresh in the table count, each weighted by its trilinear weight; `weight` is their summed weight (at most
// 1) and `radiance` the normalized colour of those cells.
void WrvWCacheTrilinear(StructuredBuffer<uint4> entries, uint entry_count, uint frame, float3 position, uint level,
                        out float3 radiance, out float weight)
{
  radiance = 0.0;
  weight = 0.0;
  const float cell = WrvWCacheCellSize(level);
  const float3 grid = position / cell - 0.5;
  const int3 base = (int3)floor(grid);
  const float3 fraction = saturate(grid - (float3)base);
  const uint mask = entry_count - 1u;
  [unroll]
  for (uint corner = 0u; corner < 8u; ++corner) {
    const int3 offset = int3((int)(corner & 1u), (int)((corner >> 1u) & 1u), (int)((corner >> 2u) & 1u));
    const float3 corner_fraction = lerp(1.0 - fraction, fraction, (float3)offset);
    const float corner_weight = corner_fraction.x * corner_fraction.y * corner_fraction.z;
    if (corner_weight <= 0.0) continue;
    const uint2 hash = WrvWCacheHash(base + offset, level);
    uint slot = hash.x & mask;
    [loop]
    for (uint probe = 0u; probe < 8u; ++probe) {
      const uint4 entry = entries[slot];
      if (entry.x == hash.y) {
        if (WrvWCacheEntryFresh(entry, frame)) {
          radiance += WrvWCacheUnpackColor(entry) * corner_weight;
          weight += corner_weight;
        }
        break;
      }
      if (entry.x == 0u) break;
      slot = (slot + 1u) & mask;
    }
  }
  if (weight > 0.0) radiance /= weight;
}

#endif  // WRV_WORLD_CACHE_HLSLI
