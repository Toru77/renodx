// wrv_sssr_classify.cs_5_0.hlsl - WRV M3.2/M3.3 screen-space ray list.
//
// CS 5.0 port of AMD's FFX_DNSR_Reflections_ClassifyTiles (customshaders/SSR/ShaderLibDX_AMD_SSSR, MIT; see
// ffx_denoiser_reflections_classify_tiles.h). One thread per trace texel decides whether the pixel needs a ray, packs its
// coordinates with the quad-neighbour copy flags, and appends the group's rays to the flat ray list. The wave intrinsics
// are replaced by a 64-lane groupshared prefix sum plus one InterlockedAdd per group; the quad-neighbour `require_copy`
// flags are re-derived from the neighbours' own guide texels and variance bits instead of QuadReadAcross.
//
// M3.3: the tile metadata mask AMD's denoiser reads is written here (u2), and Variance-Guided Rays reads the previous
// frame's temporal variance mask (t1) so a pixel that would only have received a copied ray shoots its own when its
// tile was noisy. The variance mask is written by wrv_dnsr_temporal; both flags come from WrvReflection. M3.7: the tile
// mask marks every pixel the guide covers, not only the glossy SSR ones, so mirrors and probe-only pixels are denoised too.
//
// Rays per Quad keeps at most one ray per source pixel and lets that ray fill the rest of its 2x2 quad: 4 keeps every
// pixel, 2 keeps the diagonal, 1 keeps the upper-left pixel. Mirror pixels never take a copy, and a pixel whose guide
// coverage is 0 never shoots a ray, so only reflective pixels cost anything.
//
// Inputs: t0 reflection guide, t1 previous temporal variance mask, b10 WrvReflection. Outputs: u0 ray list, u1 ray
// counter (x appends, y untouched), u2 tile metadata mask.

#include "wrv_reflection_common.hlsli"

Texture2D<float4> g_refl_guide : register(t0);
Buffer<uint> g_variance_mask : register(t1);
RWBuffer<uint> g_ray_list : register(u0);
globallycoherent RWBuffer<uint> g_ray_counter : register(u1);
RWBuffer<uint> g_tile_meta : register(u2);

groupshared uint g_scan[64];
groupshared uint g_group_base;
groupshared uint g_tile_needs_denoiser;

static const uint kWrvSsrMaxRaysPerQuad = 4u;

// Mirrors FFX_DNSR_Reflections_IsBaseRay: the pixel that keeps its ray for the chosen Rays per Quad.
bool WrvSsrIsBaseRay(uint2 id, uint samples_per_quad)
{
  switch (samples_per_quad)
  {
    case 1u: return ((id.x & 1u) | (id.y & 1u)) == 0u;
    case 2u: return (id.x & 1u) == (id.y & 1u);
    default: return true;
  }
}

// Mirrors FFX_DNSR_Reflections_GetTemporalVarianceIndex / GetBitMaskFromPixelPosition.
bool WrvSsrVarianceBit(uint2 coord)
{
  if (refl_variance.y < 0.5 || refl_variance.z < 0.5) return false;
  const uint2 dims = max(uint2(refl_dims.x, refl_dims.y), uint2(1u, 1u));
  const uint tiles_x = (dims.x + 7u) >> 3u;
  const uint index = 2u * ((coord.y >> 3u) * tiles_x + (coord.x >> 3u)) + ((coord.y & 7u) >> 2u);
  const uint bit = 1u << (((coord.y & 3u) << 3u) | (coord.x & 7u));
  return (g_variance_mask[index] & bit) != 0u;
}

// The quad neighbour's own verdict: it wants the denoiser (glossy, not mirror) but shoots no base ray and has no
// variance-guided ray of its own, so it needs this ray's result copied to it.
bool WrvSsrNeedsCopy(uint2 coord, uint2 trace_dims, uint samples_per_quad)
{
  if (any(coord >= trace_dims)) return false;
  const uint divisor = max(refl_flags.z, 1u);
  const uint2 full = max(uint2(refl_dims.z, refl_dims.w), uint2(1u, 1u));
  const uint2 pf = min(coord * divisor + divisor / 2u, full - 1u);
  const float4 guide = g_refl_guide.Load(int3(pf, 0));
  const bool glossy = guide.z > 0.0 && guide.x < saturate(refl_ssr_fade.x) && guide.x > 0.0;
  return glossy && !WrvSsrIsBaseRay(coord, samples_per_quad) && !WrvSsrVarianceBit(coord);
}

[numthreads(8, 8, 1)]
void main(uint3 group : SV_GroupID, uint2 thread : SV_GroupThreadID)
{
  const uint2 trace_dims = max(uint2(refl_dims.x, refl_dims.y), uint2(1u, 1u));
  const uint tiles_x = (trace_dims.x + 7u) >> 3u;
  const uint2 pixel = group.xy * 8u + thread;
  const uint lane = thread.y * 8u + thread.x;
  const uint samples_per_quad = clamp(refl_ssr.z, 1u, kWrvSsrMaxRaysPerQuad);

  uint keep = 0u;
  bool needs_denoiser = false;
  bool copy_horizontal = false;
  bool copy_vertical = false;
  bool copy_diagonal = false;
  if (all(pixel < trace_dims))
  {
    const uint divisor = max(refl_flags.z, 1u);
    const uint2 full = max(uint2(refl_dims.z, refl_dims.w), uint2(1u, 1u));
    const uint2 pf = min(pixel * divisor + divisor / 2u, full - 1u);
    const float4 guide = g_refl_guide.Load(int3(pf, 0));
    const bool glossy = guide.z > 0.0 && guide.x < saturate(refl_ssr_fade.x);
    const bool mirror = guide.x <= 0.0;
    // M3.7: any covered pixel is denoised. Ray selection below keeps its glossy/mirror rules unchanged.
    needs_denoiser = guide.z > 0.0;
    const bool base_ray = WrvSsrIsBaseRay(pixel, samples_per_quad);
    const bool variance_ray = needs_denoiser && !base_ray && WrvSsrVarianceBit(pixel);
    // Mirrors keep their ray at every kept pixel; glossy pixels keep at most one per quad unless variance-guided.
    keep = glossy && (mirror || base_ray || variance_ray) ? 1u : 0u;
    if (samples_per_quad < 4u && base_ray)
    {
      copy_horizontal = WrvSsrNeedsCopy(uint2(pixel.x ^ 1u, pixel.y), trace_dims, samples_per_quad);
      if (samples_per_quad == 1u)
      {
        copy_vertical = WrvSsrNeedsCopy(uint2(pixel.x, pixel.y ^ 1u), trace_dims, samples_per_quad);
        copy_diagonal = WrvSsrNeedsCopy(uint2(pixel.x ^ 1u, pixel.y ^ 1u), trace_dims, samples_per_quad);
      }
    }
  }

  g_scan[lane] = keep;
  if (lane == 0u)
  {
    g_group_base = 0u;
    g_tile_needs_denoiser = 0u;
  }
  GroupMemoryBarrierWithGroupSync();
  if (needs_denoiser) InterlockedOr(g_tile_needs_denoiser, 1u);
  GroupMemoryBarrierWithGroupSync();
  // The tile mask is only consumed while DNSR runs; writing an unbound UAV when it is not would be wasted work.
  if (lane == 0u && refl_denoiser.x >= 0.5 && refl_denoiser.x < 1.5) {
    g_tile_meta[group.y * tiles_x + group.x] = g_tile_needs_denoiser;
  }

  // Hillis-Steele inclusive scan over the 64 lanes: one barrier on each side of every doubling step.
  for (uint offset = 1u; offset < 64u; offset <<= 1u)
  {
    const uint add = lane >= offset ? g_scan[lane - offset] : 0u;
    GroupMemoryBarrierWithGroupSync();
    g_scan[lane] += add;
    GroupMemoryBarrierWithGroupSync();
  }
  const uint local_index = lane == 0u ? 0u : g_scan[lane - 1u];
  const uint group_rays = g_scan[63];
  if (lane == 0u && group_rays > 0u)
  {
    uint base_index = 0u;
    InterlockedAdd(g_ray_counter[0], group_rays, base_index);
    g_group_base = base_index;
  }
  GroupMemoryBarrierWithGroupSync();
  if (keep != 0u)
  {
    g_ray_list[g_group_base + local_index] = ((copy_diagonal ? 1u : 0u) << 31)
        | ((copy_vertical ? 1u : 0u) << 30) | ((copy_horizontal ? 1u : 0u) << 29)
        | ((pixel.y & 0x3FFFu) << 15) | (pixel.x & 0x7FFFu);
  }
}
