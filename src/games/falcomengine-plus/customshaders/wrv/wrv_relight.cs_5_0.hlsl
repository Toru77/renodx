// WRV amortized slice relight.
//
// One dispatch per cascade per frame covers wrv_pass_state.z z-slices starting at wrv_pass_state.y (Low: 1/4 of the
// slices each frame; Mid/High: C0 halves, C1..C3 quarters). Every occupied voxel is relit from
//   sun diffuse * coarse voxel shadow ray (toward wrv_sun_dir)
// + the mandatory persistent world-space lamp ring buffer (attenuated by radius and world normal)
// + clamped 1-bounce feedback from the previous frame's coarse WRV faces (gain <= 0.70)
// and written as six directional R11G11B10 faces (packed into R32_UINT) plus one R8_UNORM opacity voxel. Seven UAVs per
// cascade dispatch stays inside D3D11's eight-slot limit. Tier-2 albedo is absent in M1.

#include "wrv_common.hlsli"

Texture3D<uint> g_wrv_albedo_tier : register(t0);
Texture3D<uint> g_wrv_normal : register(t1);
// t2 is unused: the pass writes opacity mip 0 (u6), so it cannot also read the whole opacity chain at t2.
StructuredBuffer<WrvCachedLamp> g_wrv_lamps : register(t3);

RWTexture3D<uint> g_wrv_face_out[6] : register(u0);
RWTexture3D<unorm float> g_wrv_opacity_out : register(u6);

static const uint kShadowSteps = 10u;
static const float kShadowStepVoxels = 2.0f;

bool WrvSunVisible(int3 window, uint cascade)
{
  bool visible = true;
  [unroll]
  for (uint step = 1u; step <= kShadowSteps; ++step) {
    const int3 offset = (int3)round(wrv_sun_dir.xyz * ((float)step * kShadowStepVoxels));
    const int3 probe = window + offset;
    if (!WrvWindowInside(probe)) continue;
    const uint3 stacked = WrvStackedFromWindow(probe, cascade);
    if (WrvTier(g_wrv_albedo_tier[stacked]) != 0u) {
      visible = false;
    }
  }
  return visible;
}

[numthreads(8, 8, 1)]
void main(uint3 dispatch : SV_DispatchThreadID)
{
  const uint3 grid = wrv_grid_dim.xyz;
  const uint cascade = wrv_pass_state.x;
  const uint cascade_count = wrv_grid_dim.w;
  if (cascade >= cascade_count || any(grid == uint3(0, 0, 0))) return;

  const uint slice_start = wrv_pass_state.y;
  const uint slice_count = wrv_pass_state.z;
  if (dispatch.z >= slice_count) return;
  const uint vz = slice_start + dispatch.z;
  if (vz >= grid.z) return;
  if (dispatch.x >= grid.x || dispatch.y >= grid.y) return;

  const uint3 stacked = WrvStackedFromWindow(int3(dispatch.xy, vz), cascade);
  const uint packed_albedo = g_wrv_albedo_tier[stacked];
  if (WrvTier(packed_albedo) == 0u) {
    [unroll]
    for (uint empty_face = 0u; empty_face < 6u; ++empty_face) {
      g_wrv_face_out[empty_face][stacked] = 0u;
    }
    g_wrv_opacity_out[stacked] = 0.0f;
    return;
  }

  // Tier-1 voxels are neutral 0.5 grey; Tier-3 carries the injected G-buffer albedo. Never exceed the 0.85 albedo cap.
  const float3 albedo = min(WrvUnpackRgb8(WrvPackedAlbedo(packed_albedo)), 0.85.xxx);
  const float3 normal = WrvUnpackNormal24(g_wrv_normal[stacked] & 0x00FFFFFFu);

  const float3 voxel_size = wrv_cascade_voxel_size[cascade].xyz;
  const int3 window = int3(dispatch.xy, vz);
  const int3 origin = wrv_cascade_origin[cascade].xyz;
  const float3 world = ((float3)(origin + window) + 0.5) * voxel_size;

  const float sun_visibility = dot(normal, wrv_sun_dir.xyz) > 0.0 ? (WrvSunVisible(window, cascade) ? 1.0 : 0.0) : 0.0;
  const float3 sun = wrv_sun_color.rgb * (saturate(dot(normal, wrv_sun_dir.xyz)) * sun_visibility);

  // Persistent world-space lamp ring buffer: the engine frustum-culls t11 before upload, so lamps behind the camera only
  // exist here. Attenuation follows the game's radial falloff (1 - d / radius)^2 and the world normal.
  float3 lamps = 0.0;
  const uint lamp_count = min(wrv_lamp_count, 256u);
  for (uint lamp_index = 0u; lamp_index < lamp_count; ++lamp_index) {
    const WrvCachedLamp lamp = g_wrv_lamps[lamp_index];
    const float radius = lamp.pos.w;
    if (radius <= 0.0) continue;
    const float3 to_lamp = lamp.pos.xyz - world;
    const float distance = length(to_lamp);
    if (distance >= radius) continue;
    const float falloff = 1.0 - distance / radius;
    lamps += lamp.color.rgb * (falloff * falloff) * max(0.0, dot(normal, to_lamp / max(distance, 1e-5)));
  }

  // Clamped 1-bounce feedback from the previous frame's mip-2 face copy (one texel per WRV_ANISO_MIP_DIVISOR voxels).
  const int3 coarse_grid = int3(max(1u, grid.x >> 2u), max(1u, grid.y >> 2u), max(1u, grid.z >> 2u));
  const int3 coarse = int3(WrvWrapInt((origin.x + window.x) >> 2, (uint)coarse_grid.x),
                           WrvWrapInt((origin.y + window.y) >> 2, (uint)coarse_grid.y),
                           WrvWrapInt((origin.z + window.z) >> 2, (uint)coarse_grid.z));
  const uint3 coarse_stacked = uint3((uint)coarse.x, (uint)coarse.y,
                                     (uint)(coarse.z + (int)cascade * (int)coarse_grid.z));
  const float3 bounce = WrvDirectionalRadiance(coarse_stacked, normal);

  const float3 radiance = albedo * (sun + lamps + saturate(wrv_camera_pos.w) * bounce);
  [unroll]
  for (uint face = 0u; face < 6u; ++face) {
    g_wrv_face_out[face][stacked] = WrvPackR11G11B10(radiance * WrvFaceWeight(face, normal));
  }
  g_wrv_opacity_out[stacked] = 1.0f;
}
