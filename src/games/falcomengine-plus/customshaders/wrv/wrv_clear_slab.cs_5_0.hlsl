// WRV toroidal slab clear.
//
// Runs only when a snapped cascade origin steps by four or more voxels. It clears just the newly exposed slabs, not the
// whole clipmap, so scrolling costs a few dispatches and no full-volume wipe. One dispatch clears every world texture a
// moved axis exposes: u0 tier albedo, u1 normal and u2..u7 the six RGBA16F faces. That is exactly D3D11's eight UAV slots,
// so a single pass replaces the old two-mode branch.
//
// Inputs: b11 WrvClipmap, b12 WrvPass (state.x = cascade, clear_min/clear_extent in local voxels).

#include "wrv_common.hlsli"

RWTexture3D<uint> g_wrv_albedo_tier : register(u0);
RWTexture3D<uint> g_wrv_normal : register(u1);
RWTexture3D<float4> g_wrv_faces[6] : register(u2);

[numthreads(8, 8, 4)]
void main(uint3 dispatch : SV_DispatchThreadID)
{
  const int3 extent = wrv_pass_clear_extent.xyz;
  if (any(dispatch >= (uint3)extent)) return;
  const int3 window = wrv_pass_clear_min.xyz + (int3)dispatch;
  if (!WrvWindowInside(window)) return;
  const uint3 stacked = WrvStackedFromWindow(window, wrv_pass_state.x);

  g_wrv_albedo_tier[stacked] = 0u;
  g_wrv_normal[stacked] = 0u;
  [unroll]
  for (uint face = 0u; face < 6u; ++face) {
    g_wrv_faces[face][stacked] = float4(0.0, 0.0, 0.0, 0.0);
  }
}
