// WRV six-face anisotropic mip chain.
//
// One dispatch per mip level processes all six faces and every active cascade: dispatch.z is the stacked destination
// slice (slot * destination depth + local z), where slot indexes the cascade list the backend packed into
// wrv_pass_clear_min. Two dispatches build mips 1 and 2 for the active set instead of one dispatch per face and cascade.
//
// Each face texel is un-premultiplied radiance (.rgb) plus directional coverage (.a). The composite is coverage-aware:
// near colour is weighted by its own coverage and far colour by the coverage left over, so a near voxel that faces
// another axis does not erase far colour. The destination keeps un-premultiplied colour and averages true coverage, so
// cones and bounce see real occupancy and the old 1/4 -> 1/16 colour thinning is gone.
//
// Inputs: t0..t5 source face mip (n - 1, one single-mip SRV per face), b11 WrvClipmap, b12 WrvPass
// (flags.z = destination mip level, state.z = active cascade count, clear_min = active cascade indices).

#include "wrv_common.hlsli"

Texture3D<float4> g_wrv_mip_source[6] : register(t0);
RWTexture3D<float4> g_wrv_mip_dest[6] : register(u0);

[numthreads(4, 4, 4)]
void main(uint3 dispatch : SV_DispatchThreadID)
{
  const uint mip = wrv_pass_flags.z;
  if (mip == 0u || mip >= WRV_ANISO_MIP_COUNT) return;

  // Dimensions come from the clipmap grid (per cascade) rather than the view, so the view's mip window and the grid
  // cannot drift apart.
  const uint3 dest_dim = uint3(max(1u, wrv_grid_dim.x >> mip), max(1u, wrv_grid_dim.y >> mip),
                               max(1u, wrv_grid_dim.z >> mip));
  const uint3 source_dim = uint3(max(1u, wrv_grid_dim.x >> (mip - 1u)), max(1u, wrv_grid_dim.y >> (mip - 1u)),
                                 max(1u, wrv_grid_dim.z >> (mip - 1u)));

  // dispatch.z walks the packed active cascades in order. The explicit ternary keeps the slot mapping static, so the
  // shader never needs a dynamic int4 index.
  const uint slot = dispatch.z / dest_dim.z;
  const uint active_count = max(1u, wrv_pass_state.z);
  if (slot >= active_count) return;
  const uint cascade = slot == 0u ? (uint)wrv_pass_clear_min.x
      : slot == 1u ? (uint)wrv_pass_clear_min.y
      : slot == 2u ? (uint)wrv_pass_clear_min.z
                   : (uint)wrv_pass_clear_min.w;
  if (cascade >= max(1u, wrv_grid_dim.w)) return;
  const uint local_z = dispatch.z - slot * dest_dim.z;
  if (dispatch.x >= dest_dim.x || dispatch.y >= dest_dim.y || local_z >= dest_dim.z) return;

  const int source_z_offset = (int)cascade * (int)source_dim.z;
  const uint dest_z = cascade * dest_dim.z + local_z;
  const uint3 base = uint3(dispatch.xy, local_z) * 2u;
  const uint3 dest_cell = uint3(dispatch.xy, dest_z);

  [unroll]
  for (uint face = 0u; face < 6u; ++face) {
    const uint axis = face >> 1u;
    const bool positive = (face & 1u) == 0u;

    float3 sum_color = 0.0;
    float sum_alpha = 0.0;
    [unroll]
    for (uint lane = 0u; lane < 4u; ++lane) {
      const uint first_lateral = lane & 1u;
      const uint second_lateral = lane >> 1u;
      const uint along_axis_near = positive ? 1u : 0u;
      const uint along_axis_far = positive ? 0u : 1u;
      uint3 near_offset;
      uint3 far_offset;
      if (axis == 0u) {
        near_offset = uint3(along_axis_near, first_lateral, second_lateral);
        far_offset = uint3(along_axis_far, first_lateral, second_lateral);
      } else if (axis == 1u) {
        near_offset = uint3(first_lateral, along_axis_near, second_lateral);
        far_offset = uint3(first_lateral, along_axis_far, second_lateral);
      } else {
        near_offset = uint3(first_lateral, second_lateral, along_axis_near);
        far_offset = uint3(first_lateral, second_lateral, along_axis_far);
      }

      // Toroidal cells can run past the source extent at the wrap edge; the clamp keeps the load in bounds.
      const uint3 near_cell = min(base + near_offset, source_dim - 1u);
      const uint3 far_cell = min(base + far_offset, source_dim - 1u);
      const float4 near_sample = g_wrv_mip_source[face].Load(
          int4((int)near_cell.x, (int)near_cell.y, (int)near_cell.z + source_z_offset, 0));
      const float4 far_sample = g_wrv_mip_source[face].Load(
          int4((int)far_cell.x, (int)far_cell.y, (int)far_cell.z + source_z_offset, 0));

      const float near_alpha = saturate(near_sample.a);
      const float far_weight = (1.0 - near_alpha) * saturate(far_sample.a);
      sum_color += near_sample.rgb * near_alpha + far_sample.rgb * far_weight;
      sum_alpha += near_alpha + far_weight;
    }

    // Dividing by accumulated coverage preserves far colour instead of thinning it; the four lanes are the mip's
    // footprint average.
    const float3 out_rgb = sum_alpha > 1e-4 ? WrvClampFp16(sum_color / sum_alpha) : float3(0.0, 0.0, 0.0);
    g_wrv_mip_dest[face][dest_cell] = float4(out_rgb, saturate(sum_alpha * 0.25));
  }
}
