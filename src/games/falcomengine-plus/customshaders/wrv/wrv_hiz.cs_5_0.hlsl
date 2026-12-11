// wrv_hiz.cs_5_0.hlsl - WRV M3.2 depth pyramid for the screen-space reflection march.
//
// Full-resolution depth reduced into kWrvHizLevels (10) levels: level 0 is a copy of the game depth, level 9 covers 512
// source texels. The reduction is MAX when the game's depth is reversed (larger = nearer) and MIN when it is forward, so a
// cell stores its nearest surface under either convention, which is the conservative half-space the hi-z traversal needs.
// Out-of-range taps use that convention's identity (0 for max, 1 for min) so a border cell is never darkened or brightened
// by a texel outside the view.
//
// Two dispatches, both at most six UAVs, each group covering one 32x32 tile of its source:
//   stage 0 (refl_ssr_flags.w = 0): the full-resolution depth -> levels 0..5 at u0..u5.
//   stage 1 (refl_ssr_flags.w = 1): level 5 -> levels 6..9 at u0..u3 (u4/u5 unbound and never written).
// Each stage halves its tile in groupshared memory, so every level is a 2x2 reduction of the level above it and no level
// reads a subresource another thread of the same dispatch writes. The tile size is a compile-time constant, which keeps
// the group barriers in flow the compiler can prove uniform.
//
// Inputs: t0 depth (stage 0) or the level-5 SRV (stage 1), b10 WrvReflection (refl_dims full size, refl_flags.y depth
// inverted, refl_ssr_flags.y level count, refl_ssr_flags.w stage). Outputs: the levels of this stage.

#include "wrv_reflection_common.hlsli"

Texture2D<float> g_hiz_source : register(t0);
RWTexture2D<float> g_hiz_level0 : register(u0);
RWTexture2D<float> g_hiz_level1 : register(u1);
RWTexture2D<float> g_hiz_level2 : register(u2);
RWTexture2D<float> g_hiz_level3 : register(u3);
RWTexture2D<float> g_hiz_level4 : register(u4);
RWTexture2D<float> g_hiz_level5 : register(u5);

groupshared float g_tile[32][32];

static const uint kWrvHizGroupTile = 32u;
static const uint kWrvHizGroupStep = 4u;
static const uint kWrvHizStageLevels = 5u;

[numthreads(8, 8, 1)]
void main(uint3 group : SV_GroupID, uint2 thread : SV_GroupThreadID)
{
  const uint stage = refl_ssr_flags.w;
  const uint levels = max(refl_ssr_flags.y, 1u);
  const uint2 full = max(uint2(refl_dims.z, refl_dims.w), uint2(1u, 1u));
  // stage 0 reads the full-resolution depth, stage 1 reads level 5, whose extent is a thirty-second of the screen.
  const uint2 source_dims = stage == 0u ? full : max(uint2(1u, 1u), uint2(full.x >> 5u, full.y >> 5u));
  const uint2 origin = group.xy * kWrvHizGroupTile;
  const float identity = refl_flags.y != 0u ? 0.0 : 1.0;

  // Load the tile. Every read is clamped to the source, so a group over the right/bottom edge duplicates its last texel
  // instead of dropping it. Level 0 is the depth copy; every other level comes from the reductions below.
  for (uint dy = 0u; dy < kWrvHizGroupStep; ++dy)
  {
    for (uint dx = 0u; dx < kWrvHizGroupStep; ++dx)
    {
      const uint2 local = uint2(thread.x * kWrvHizGroupStep + dx, thread.y * kWrvHizGroupStep + dy);
      const uint2 p = origin + local;
      const float value = all(p < source_dims) ? g_hiz_source.Load(int3(p, 0)) : identity;
      g_tile[local.x][local.y] = value;
      if (stage == 0u && all(p < full)) g_hiz_level0[p] = value;
    }
  }
  GroupMemoryBarrierWithGroupSync();

  uint size = kWrvHizGroupTile;
  [unroll]
  for (uint level = 0u; level < kWrvHizStageLevels; ++level)
  {
    const uint next = size >> 1u;
    const bool active = thread.x < next && thread.y < next;
    const uint mip = stage == 0u ? level + 1u : level + 6u;
    float reduced = identity;
    if (active)
    {
      const float a = g_tile[thread.x * 2u][thread.y * 2u];
      const float b = g_tile[thread.x * 2u + 1u][thread.y * 2u];
      const float c = g_tile[thread.x * 2u][thread.y * 2u + 1u];
      const float d = g_tile[thread.x * 2u + 1u][thread.y * 2u + 1u];
      reduced = refl_flags.y != 0u ? max(max(a, b), max(c, d)) : min(min(a, b), min(c, d));
    }
    // Read every source texel before any output overwrites the halved tile, then publish for the next iteration. Both
    // barriers stay in straight-line flow so the compiler can prove every thread reaches them.
    GroupMemoryBarrierWithGroupSync();
    if (active) g_tile[thread.x][thread.y] = reduced;
    GroupMemoryBarrierWithGroupSync();
    size = next;
    if (active && mip < levels)
    {
      const uint2 target = origin / (1u << (level + 1u)) + uint2(thread.x, thread.y);
      const uint2 target_dims = max(uint2(1u, 1u), uint2(full.x >> mip, full.y >> mip));
      if (all(target < target_dims))
      {
        if (stage == 0u)
        {
          switch (level)
          {
            case 0u: g_hiz_level1[target] = reduced; break;
            case 1u: g_hiz_level2[target] = reduced; break;
            case 2u: g_hiz_level3[target] = reduced; break;
            case 3u: g_hiz_level4[target] = reduced; break;
            default: g_hiz_level5[target] = reduced; break;
          }
        }
        else
        {
          switch (level)
          {
            case 0u: g_hiz_level0[target] = reduced; break;
            case 1u: g_hiz_level1[target] = reduced; break;
            case 2u: g_hiz_level2[target] = reduced; break;
            default: g_hiz_level3[target] = reduced; break;
          }
        }
      }
    }
  }
}
