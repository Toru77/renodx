// wrv_hiz.cs_5_0.hlsl - WRV M3.2 depth pyramid for the screen-space reflection march.
//
// Full-resolution depth reduced into kWrvHizLevels (10) levels: level 0 is a copy of the game depth, level 9 covers 512
// source texels. The reduction is MAX when the game's depth is reversed (larger = nearer) and MIN when it is forward, so a
// cell stores its nearest surface under either convention, which is the conservative half-space the hi-z traversal needs.
// Out-of-range taps use that convention's identity (0 for max, 1 for min) so a border cell is never darkened or brightened
// by a texel outside the view.
//
// The pyramid is allocated at WrvHizDims(full), the screen rounded up to whole 512-texel blocks, so every level is an
// exact halving and no odd edge row or column is dropped. The padding holds the identity, which reads as far.
//
// Two dispatches, both at most six UAVs, each group covering one 32x32 tile of its source:
//   stage 0 (refl_ssr_flags.w = 0): the full-resolution depth -> levels 0..5 at u0..u5.
//   stage 1 (refl_ssr_flags.w = 1): level 5 -> levels 6..9 at u0..u3 (u4/u5 unbound and never written).
// Each stage halves its tile in groupshared memory, so every level is a 2x2 reduction of the level above it and no level
// reads a subresource another thread of the same dispatch writes. Every thread reduces a 2x2 block of outputs, so the 8x8
// group covers the whole halved tile instead of one quarter of it. The tile size is a compile-time constant, which keeps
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
  const uint2 padded = WrvHizDims(full);
  // stage 0 reads the full-resolution depth, stage 1 reads level 5, whose extent is a thirty-second of the padded screen.
  const uint2 source_dims = stage == 0u ? full : max(uint2(1u, 1u), padded >> 5u);
  const uint2 origin = group.xy * kWrvHizGroupTile;
  const float identity = refl_flags.y != 0u ? 0.0 : 1.0;

  // Load the tile. Every read is clamped to the source, so a group over the right/bottom edge duplicates its last texel
  // instead of dropping it. Level 0 is the padded depth copy; every other level comes from the reductions below.
  for (uint dy = 0u; dy < kWrvHizGroupStep; ++dy)
  {
    for (uint dx = 0u; dx < kWrvHizGroupStep; ++dx)
    {
      const uint2 local = uint2(thread.x * kWrvHizGroupStep + dx, thread.y * kWrvHizGroupStep + dy);
      const uint2 p = origin + local;
      const float value = all(p < source_dims) ? g_hiz_source.Load(int3(p, 0)) : identity;
      g_tile[local.x][local.y] = value;
      if (stage == 0u && all(p < padded)) g_hiz_level0[p] = value;
    }
  }
  GroupMemoryBarrierWithGroupSync();

  uint size = kWrvHizGroupTile;
  [unroll]
  for (uint level = 0u; level < kWrvHizStageLevels; ++level)
  {
    const uint next = size >> 1u;
    const uint mip = stage == 0u ? level + 1u : level + 6u;
    const uint2 target_dims = max(uint2(1u, 1u), padded >> mip);
    // Each thread reduces a 2x2 block of outputs, so the 8x8 group covers every cell of the halved tile rather than one
    // quarter of it. All four values are read before the barrier that lets the halved tile overwrite its source.
    float reduced[2][2];
    [unroll]
    for (uint ry = 0u; ry < 2u; ++ry)
    {
      [unroll]
      for (uint rx = 0u; rx < 2u; ++rx)
      {
        const uint2 output_xy = uint2(thread.x + rx * 8u, thread.y + ry * 8u);
        reduced[rx][ry] = identity;
        if (all(output_xy < next))
        {
          const float a = g_tile[output_xy.x * 2u][output_xy.y * 2u];
          const float b = g_tile[output_xy.x * 2u + 1u][output_xy.y * 2u];
          const float c = g_tile[output_xy.x * 2u][output_xy.y * 2u + 1u];
          const float d = g_tile[output_xy.x * 2u + 1u][output_xy.y * 2u + 1u];
          reduced[rx][ry] = refl_flags.y != 0u ? max(max(a, b), max(c, d)) : min(min(a, b), min(c, d));
        }
      }
    }
    // Publish the halved tile for the next iteration. Both barriers stay in straight-line flow so the compiler can prove
    // every thread reaches them.
    GroupMemoryBarrierWithGroupSync();
    [unroll]
    for (uint sy = 0u; sy < 2u; ++sy)
    {
      [unroll]
      for (uint sx = 0u; sx < 2u; ++sx)
      {
        const uint2 output_xy = uint2(thread.x + sx * 8u, thread.y + sy * 8u);
        if (all(output_xy < next)) g_tile[output_xy.x][output_xy.y] = reduced[sx][sy];
      }
    }
    GroupMemoryBarrierWithGroupSync();
    size = next;
    if (mip < levels)
    {
      [unroll]
      for (uint wy = 0u; wy < 2u; ++wy)
      {
        [unroll]
        for (uint wx = 0u; wx < 2u; ++wx)
        {
          const uint2 output_xy = uint2(thread.x + wx * 8u, thread.y + wy * 8u);
          const uint2 target = origin / (1u << (level + 1u)) + output_xy;
          if (!all(output_xy < next) || !all(target < target_dims)) continue;
          if (stage == 0u)
          {
            switch (level)
            {
              case 0u: g_hiz_level1[target] = reduced[wx][wy]; break;
              case 1u: g_hiz_level2[target] = reduced[wx][wy]; break;
              case 2u: g_hiz_level3[target] = reduced[wx][wy]; break;
              case 3u: g_hiz_level4[target] = reduced[wx][wy]; break;
              default: g_hiz_level5[target] = reduced[wx][wy]; break;
            }
          }
          else
          {
            switch (level)
            {
              case 0u: g_hiz_level0[target] = reduced[wx][wy]; break;
              case 1u: g_hiz_level1[target] = reduced[wx][wy]; break;
              case 2u: g_hiz_level2[target] = reduced[wx][wy]; break;
              default: g_hiz_level3[target] = reduced[wx][wy]; break;
            }
          }
        }
      }
    }
  }
}
