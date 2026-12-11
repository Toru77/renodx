// WRV six-face anisotropic mip chain, one dispatch per face.
//
// A dispatch reads one face's mip 0, builds that face's mip 1 (one thread per mip-1 texel over a 2x2x2 mip-0 footprint)
// and, after a groupshared hand-off, that face's mip 2 (a 2x2x2 mip-1 footprint) which is written straight into the
// quarter-resolution bounce texture the relight pass samples next frame. Handling a single face keeps a dispatch's
// working set at one source face instead of six and removes the old mip-2 CopySubresourceRegion.
//
// The dispatch walks the packed active cascades along z: a group spans four mip-1 texels, so slot (the index into the
// cascade list the backend packed into wrv_pass_clear_min) is constant per group.
//
// Each face texel is un-premultiplied radiance (.rgb) plus directional coverage (.a). The composite is coverage-aware:
// near colour is weighted by its own coverage and far colour by the coverage left over, so a near voxel that faces
// another axis does not erase far colour. The destination keeps un-premultiplied colour and averages true coverage, so
// cones and bounce see real occupancy and the old 1/4 -> 1/16 colour thinning is gone.
//
// Inputs: t0 source face mip 0, b11 WrvClipmap, b12 WrvPass (state.z = active cascade count, state.w = face,
// clear_min = active cascade indices 0..3, clear_extent = active cascade indices 4..7). Outputs: u0 mip 1, u1 mip 2,
// u2 bounce (mip-2 addressing).

#include "wrv_common.hlsli"

Texture3D<float4> g_wrv_mip0_source : register(t0);
RWTexture3D<float4> g_wrv_mip1_dest : register(u0);
RWTexture3D<float4> g_wrv_mip2_dest : register(u1);
RWTexture3D<float4> g_wrv_bounce_dest : register(u2);

groupshared float4 gs_mip1[4][4][4];

// Near/far footprint of one 2x2 lateral lane around a mip texel, taken along the face's own axis so a face never mixes
// two depths in one lane.
inline void WrvFaceLaneOffsets(uint face, uint lane, out uint3 near_offset, out uint3 far_offset)
{
  const uint along_near = (face & 1u) == 0u ? 1u : 0u;
  const uint along_far = (face & 1u) == 0u ? 0u : 1u;
  const uint first_lateral = lane & 1u;
  const uint second_lateral = lane >> 1u;
  switch (face >> 1u) {
    case 0u:
      near_offset = uint3(along_near, first_lateral, second_lateral);
      far_offset = uint3(along_far, first_lateral, second_lateral);
      break;
    case 1u:
      near_offset = uint3(first_lateral, along_near, second_lateral);
      far_offset = uint3(first_lateral, along_far, second_lateral);
      break;
    default:
      near_offset = uint3(first_lateral, second_lateral, along_near);
      far_offset = uint3(first_lateral, second_lateral, along_far);
      break;
  }
}

// The one coverage-aware composite, shared by mip 1 and mip 2: four near/far lanes in, un-premultiplied colour plus
// averaged coverage out. Dividing by accumulated coverage preserves far colour instead of thinning it.
inline float4 WrvCompositeCoverage(float4 near_lanes[4], float4 far_lanes[4])
{
  float3 sum_color = 0.0;
  float sum_alpha = 0.0;
  [unroll]
  for (uint lane = 0u; lane < 4u; ++lane) {
    const float near_alpha = saturate(near_lanes[lane].a);
    const float far_weight = (1.0 - near_alpha) * saturate(far_lanes[lane].a);
    sum_color += near_lanes[lane].rgb * near_alpha + far_lanes[lane].rgb * far_weight;
    sum_alpha += near_alpha + far_weight;
  }
  const float3 out_rgb = sum_alpha > 1e-4 ? WrvClampFp16(sum_color / sum_alpha) : float3(0.0, 0.0, 0.0);
  return float4(out_rgb, saturate(sum_alpha * 0.25));
}

[numthreads(4, 4, 4)]
void main(uint3 dispatch : SV_DispatchThreadID, uint3 gtid : SV_GroupThreadID, uint3 gid : SV_GroupID)
{
  const uint face = wrv_pass_state.w;
  const uint active_count = max(1u, wrv_pass_state.z);

  // Dimensions come from the clipmap grid (per cascade) rather than the view, so the view's mip window and the grid
  // cannot drift apart.
  const uint3 mip0_dim = uint3(max(1u, wrv_grid_dim.x), max(1u, wrv_grid_dim.y), max(1u, wrv_grid_dim.z));
  const uint3 mip1_dim = uint3(max(1u, wrv_grid_dim.x >> 1u), max(1u, wrv_grid_dim.y >> 1u),
                               max(1u, wrv_grid_dim.z >> 1u));
  const uint3 mip2_dim = uint3(max(1u, wrv_grid_dim.x >> 2u), max(1u, wrv_grid_dim.y >> 2u),
                               max(1u, wrv_grid_dim.z >> 2u));

  // A group spans four mip-1 texels along z and every cascade's mip-1 depth is a multiple of four, so the whole group
  // belongs to one slot. Up to eight cascades are packed into clear_min (slots 0..3) and clear_extent (slots 4..7). The
  // explicit ternary keeps the slot mapping static, so the shader never needs a dynamic int4 index.
  const uint slot = (gid.z * 4u) / mip1_dim.z;
  if (slot >= active_count) return;
  const int4 slots_low = wrv_pass_clear_min;
  const int4 slots_high = wrv_pass_clear_extent;
  const uint cascade = slot == 0u ? (uint)slots_low.x
      : slot == 1u ? (uint)slots_low.y
      : slot == 2u ? (uint)slots_low.z
      : slot == 3u ? (uint)slots_low.w
      : slot == 4u ? (uint)slots_high.x
      : slot == 5u ? (uint)slots_high.y
      : slot == 6u ? (uint)slots_high.z
                   : (uint)slots_high.w;
  if (cascade >= max(1u, wrv_grid_dim.w)) return;
  const uint local_z = dispatch.z - slot * mip1_dim.z;
  const bool mip1_in_bounds = dispatch.x < mip1_dim.x && dispatch.y < mip1_dim.y && local_z < mip1_dim.z;

  float4 mip1_texel = float4(0.0, 0.0, 0.0, 0.0);
  if (mip1_in_bounds) {
    const int source_z_offset = (int)cascade * (int)mip0_dim.z;
    const uint3 base = uint3(dispatch.xy, local_z) * 2u;
    float4 near_lanes[4];
    float4 far_lanes[4];
    [unroll]
    for (uint lane = 0u; lane < 4u; ++lane) {
      uint3 near_offset;
      uint3 far_offset;
      WrvFaceLaneOffsets(face, lane, near_offset, far_offset);
      // Toroidal cells can run past the source extent at the wrap edge; the clamp keeps the load in bounds.
      const uint3 near_cell = min(base + near_offset, mip0_dim - 1u);
      const uint3 far_cell = min(base + far_offset, mip0_dim - 1u);
      near_lanes[lane] = g_wrv_mip0_source.Load(
          int4((int)near_cell.x, (int)near_cell.y, (int)near_cell.z + source_z_offset, 0));
      far_lanes[lane] = g_wrv_mip0_source.Load(
          int4((int)far_cell.x, (int)far_cell.y, (int)far_cell.z + source_z_offset, 0));
    }
    mip1_texel = WrvCompositeCoverage(near_lanes, far_lanes);
    g_wrv_mip1_dest[uint3(dispatch.xy, cascade * mip1_dim.z + local_z)] = mip1_texel;
  }
  // Out-of-bounds threads still publish zero, so the mip-2 lanes that read this group never see stale registers.
  gs_mip1[gtid.x][gtid.y][gtid.z] = mip1_texel;
  GroupMemoryBarrierWithGroupSync();

  // Threads 0..7 of the group own its 2x2x2 mip-2 block; the mip-1 depth is even, so no footprint needs clamping here.
  if (gtid.x >= 2u || gtid.y >= 2u || gtid.z >= 2u) return;
  const uint3 mip2_local = uint3(gid.x * 2u + gtid.x, gid.y * 2u + gtid.y,
                                 (gid.z * 4u - slot * mip1_dim.z) / 2u + gtid.z);
  if (any(mip2_local >= mip2_dim)) return;
  const uint3 source_base = gtid * 2u;
  float4 near_lanes[4];
  float4 far_lanes[4];
  [unroll]
  for (uint lane = 0u; lane < 4u; ++lane) {
    uint3 near_offset;
    uint3 far_offset;
    WrvFaceLaneOffsets(face, lane, near_offset, far_offset);
    near_lanes[lane] = gs_mip1[source_base.x + near_offset.x][source_base.y + near_offset.y][source_base.z
                                                                                            + near_offset.z];
    far_lanes[lane] = gs_mip1[source_base.x + far_offset.x][source_base.y + far_offset.y][source_base.z
                                                                                         + far_offset.z];
  }
  const float4 mip2_texel = WrvCompositeCoverage(near_lanes, far_lanes);
  const uint3 mip2_cell = uint3(mip2_local.xy, cascade * mip2_dim.z + mip2_local.z);
  g_wrv_mip2_dest[mip2_cell] = mip2_texel;
  g_wrv_bounce_dest[mip2_cell] = mip2_texel;
}
