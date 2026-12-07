// WRV six-face anisotropic mip chain.
//
// One dispatch per face per mip level. The destination is face mip n (2x2x2 smaller than the source face mip n - 1);
// source reads and destination writes wrap toroidally. Radiance is composited front-to-back along the face axis,
// c_front + (1 - a_front) * c_back, so e.g. a wall in front of distant geometry stays opaque and the mip chain cannot
// leak opposite-side sunlight through an interior wall. Opacity is downsampled once, on face 0, because all six faces
// share the same occupancy.
//
// Inputs: t0 source face mip (n - 1, bound as a single-mip SRV), t1 source opacity mip (n - 1, single-mip SRV),
// b11 WrvClipmap, b12 WrvPass (state.w = face, flags.z = destination mip level).

#include "wrv_common.hlsli"

Texture3D<uint> g_wrv_mip_source : register(t0);
Texture3D<unorm float> g_wrv_opacity_mip_source : register(t1);
RWTexture3D<uint> g_wrv_mip_dest : register(u0);
RWTexture3D<unorm float> g_wrv_opacity_mip_dest : register(u1);

[numthreads(4, 4, 4)]
void main(uint3 dispatch : SV_DispatchThreadID)
{
  const uint mip = wrv_pass_flags.z;
  if (mip == 0u) return;
  const uint face = wrv_pass_state.w;
  const uint cascade = wrv_pass_state.x;
  if (face >= 6u) return;
  const uint axis = face >> 1u;
  const bool positive = (face & 1u) == 0u;

  // The bound sources hold exactly mip n - 1, so loads use mip 0. Dimensions come from the clipmap grid (per cascade)
  // rather than the view, so the view's mip window and the grid cannot drift apart.
  const uint3 dest_dim = uint3(max(1u, wrv_grid_dim.x >> mip), max(1u, wrv_grid_dim.y >> mip),
                               max(1u, wrv_grid_dim.z >> mip));
  if (any(dispatch >= dest_dim)) return;
  const uint3 source_dim = uint3(max(1u, wrv_grid_dim.x >> (mip - 1u)), max(1u, wrv_grid_dim.y >> (mip - 1u)),
                                 max(1u, wrv_grid_dim.z >> (mip - 1u)));

  const uint source_cascade_z = max(1u, wrv_grid_dim.z >> (mip - 1u));
  const int source_z_offset = (int)cascade * (int)source_cascade_z;

  const uint3 base = dispatch * 2u;
  const uint span_x = axis == 0u ? 1u : 2u;
  const uint span_y = axis == 1u ? 1u : 2u;
  const uint span_z = axis == 2u ? 1u : 2u;

  float3 color = 0.0;
  float alpha = 0.0;
  for (uint offset_z = 0u; offset_z < span_z; ++offset_z) {
    for (uint offset_y = 0u; offset_y < span_y; ++offset_y) {
      for (uint offset_x = 0u; offset_x < span_x; ++offset_x) {
        uint3 front = base;
        front.x = axis == 0u ? base.x : min(base.x + offset_x, source_dim.x - 1u);
        front.y = axis == 1u ? base.y : min(base.y + offset_y, source_dim.y - 1u);
        front.z = axis == 2u ? base.z : min(base.z + offset_z, source_dim.z - 1u);
        uint3 back = front;
        if (axis == 0u) {
          back.x = min(front.x + 1u, source_dim.x - 1u);
        } else if (axis == 1u) {
          back.y = min(front.y + 1u, source_dim.y - 1u);
        } else {
          back.z = min(front.z + 1u, source_dim.z - 1u);
        }
        front.z += (uint)source_z_offset;
        back.z += (uint)source_z_offset;
        const uint3 near_cell = positive ? back : front;
        const uint3 far_cell = positive ? front : back;

        const float3 near_color = WrvUnpackR11G11B10(g_wrv_mip_source.Load(int4(near_cell, 0)));
        const float near_alpha = g_wrv_opacity_mip_source.Load(int4(near_cell, 0));
        const float3 far_color = WrvUnpackR11G11B10(g_wrv_mip_source.Load(int4(far_cell, 0)));
        const float far_alpha = g_wrv_opacity_mip_source.Load(int4(far_cell, 0));

        const float3 pair_color = near_color + (1.0 - near_alpha) * far_color;
        const float pair_alpha = near_alpha + (1.0 - near_alpha) * far_alpha;
        color = pair_color + (1.0 - pair_alpha) * color;
        alpha = pair_alpha + (1.0 - pair_alpha) * alpha;
      }
    }
  }

  const uint cascade_z = max(1u, wrv_grid_dim.z >> mip);
  const uint3 dest_cell = uint3(dispatch.xy, dispatch.z + wrv_pass_state.x * cascade_z);
  g_wrv_mip_dest[dest_cell] = WrvPackR11G11B10(color);
  if (face == 0u) {
    g_wrv_opacity_mip_dest[dest_cell] = saturate(alpha);
  }
}
