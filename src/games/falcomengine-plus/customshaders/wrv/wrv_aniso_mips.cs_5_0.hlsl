// WRV six-face anisotropic mip chain.
//
// One dispatch per mip level processes all six faces and every cascade: dispatch.z is the stacked destination slice
// (cascade * destination depth + local z), so two dispatches build mips 1 and 2 for the whole volume instead of one
// dispatch per face and cascade. The destination is face mip n (2x2x2 smaller than the source face mip n - 1); source
// reads and destination writes are toroidal.
//
// Radiance is composited front-to-back along the face axis, c_front + (1 - a_front) * c_back, so a wall in front of
// distant geometry stays opaque and the mip chain cannot leak opposite-side sunlight through an interior wall. Every
// face runs the same four lateral lanes and averages them, which makes the chain axis-symmetric: +X and -X see the same
// occupancy and only the depth order of their composite differs. Opacity is the saturate() of the three positive-axis
// averages, so it is one downstream occupancy value shared by all six faces.
//
// Inputs: t0..t5 source face mip (n - 1, one single-mip SRV per face), t6 source opacity mip (n - 1, single-mip SRV),
// b11 WrvClipmap, b12 WrvPass (flags.z = destination mip level).

#include "wrv_common.hlsli"

Texture3D<uint> g_wrv_mip_source[6] : register(t0);
Texture3D<unorm float> g_wrv_opacity_mip_source : register(t6);
RWTexture3D<uint> g_wrv_mip_dest[6] : register(u0);
RWTexture3D<unorm float> g_wrv_opacity_mip_dest : register(u6);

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
  const uint cascade = dispatch.z / dest_dim.z;
  if (cascade >= max(1u, wrv_grid_dim.w)) return;
  const uint local_z = dispatch.z % dest_dim.z;
  if (dispatch.x >= dest_dim.x || dispatch.y >= dest_dim.y) return;

  const int source_z_offset = (int)cascade * (int)source_dim.z;
  const uint dest_z = cascade * dest_dim.z + local_z;
  const uint3 base = uint3(dispatch.xy, local_z) * 2u;

  // One 2x2x2 occupancy cube serves all six faces; corner index bit 0 is x, bit 1 is y and bit 2 is z.
  float alpha_cube[8];
  [unroll]
  for (uint corner = 0u; corner < 8u; ++corner) {
    const uint3 cell = min(base + uint3(corner & 1u, (corner >> 1u) & 1u, (corner >> 2u) & 1u), source_dim - 1u);
    alpha_cube[corner] = g_wrv_opacity_mip_source.Load(int4(cell.x, cell.y, cell.z + (uint)source_z_offset, 0));
  }

  float positive_axis_alpha = 0.0;
  [unroll]
  for (uint face = 0u; face < 6u; ++face) {
    const uint axis = face >> 1u;
    const bool positive = (face & 1u) == 0u;

    float3 color = 0.0;
    float alpha = 0.0;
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

      const float near_alpha = alpha_cube[near_offset.x | (near_offset.y << 1u) | (near_offset.z << 2u)];
      const float far_alpha = alpha_cube[far_offset.x | (far_offset.y << 1u) | (far_offset.z << 2u)];
      const uint3 near_cell = base + near_offset;
      const uint3 far_cell = base + far_offset;
      const float3 near_color = WrvUnpackR11G11B10(g_wrv_mip_source[face].Load(
          int4(near_cell.x, near_cell.y, near_cell.z + (uint)source_z_offset, 0)));
      const float3 far_color = WrvUnpackR11G11B10(g_wrv_mip_source[face].Load(
          int4(far_cell.x, far_cell.y, far_cell.z + (uint)source_z_offset, 0)));

      color += near_color + (1.0 - near_alpha) * far_color;
      alpha += near_alpha + (1.0 - near_alpha) * far_alpha;
    }

    // Summing the four lanes and dividing by four is the mip's footprint average; plus and minus faces therefore differ
    // only in the depth order of the same cells.
    const uint3 dest_cell = uint3(dispatch.xy, dest_z);
    g_wrv_mip_dest[face][dest_cell] = WrvPackR11G11B10(color * 0.25);
    if ((face & 1u) == 0u) positive_axis_alpha += alpha * 0.25;
  }

  g_wrv_opacity_mip_dest[uint3(dispatch.xy, dest_z)] = saturate(positive_axis_alpha / 3.0);
}
