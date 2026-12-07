// WRV toroidal slab clear.
//
// Runs only when a snapped cascade origin steps by four or more voxels. It clears just the newly exposed slabs, not the
// whole clipmap, so scrolling costs a few dispatches and no full-volume wipe. Two modes share this entry point because
// nine UAVs would exceed D3D11's eight-slot limit: mode 0 clears u0/u1 (tier + normal), mode 1 clears u0..u5 (six faces)
// plus u6 (opacity). Mode 0 binds mode-1's face slots 0/1 to the tier and normal textures, so seven UAV slots is the
// maximum any dispatch uses and the shader stays inside the feature-level 11_0 limit. Bound slots outside the mode are
// left null and the branch never touches them.
//
// Inputs: b11 WrvClipmap, b12 WrvPass (state.x = cascade, state.w = mode, clear_min/clear_extent in local voxels).

#include "wrv_common.hlsli"

// Mode 0: [0] tier albedo, [1] face normal. Mode 1: the six directional faces. Both are R32_UINT, so one declaration
// serves both modes and each dispatch binds the resources it needs at slots 0..5.
RWTexture3D<uint> g_wrv_faces[6] : register(u0);
RWTexture3D<unorm float> g_wrv_opacity : register(u6);

[numthreads(8, 8, 4)]
void main(uint3 dispatch : SV_DispatchThreadID)
{
  const int3 extent = wrv_pass_clear_extent.xyz;
  if (any(dispatch >= (uint3)extent)) return;
  const uint mode = wrv_pass_state.w;
  const int3 window = wrv_pass_clear_min.xyz + (int3)dispatch;
  if (!WrvWindowInside(window)) return;
  const uint3 stacked = WrvStackedFromWindow(window, wrv_pass_state.x);

  if (mode == 0u) {
    g_wrv_faces[0][stacked] = 0u;
    g_wrv_faces[1][stacked] = 0u;
  } else {
    [unroll]
    for (uint face = 0u; face < 6u; ++face) {
      g_wrv_faces[face][stacked] = 0u;
    }
    g_wrv_opacity[stacked] = 0.0f;
  }
}
