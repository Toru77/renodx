// WRV amortized slice relight.
//
// One dispatch per cascade per frame covers wrv_pass_state.z z-slices starting at wrv_pass_state.y (Low: 1/4 of the
// slices each frame; Mid/High: C0 halves, C1..C3 quarters). Every occupied voxel is relit from
//   the game's 9-band SH ambient probe, scaled by the scene shadow colour
// + sun diffuse * coarse voxel shadow ray (toward wrv_sun_dir)
// + the mandatory persistent world-space lamp ring buffer (game attenuation and spot cone)
// + clamped 1-bounce feedback from the previous frame's coarse WRV faces (gain <= 0.70)
// and written as six directional RGBA16F faces carrying un-premultiplied radiance plus the surface's per-face coverage.
// Six UAVs per cascade dispatch stays inside D3D11's eight-slot limit. Tier-2 albedo is absent in M1.
//
// This pass runs before G-buffer injection on the same frame, so the injector's direct stores always win over a relight
// that read the previous frame's tier words; running it afterwards would clobber fresh Tier-3 voxels for one frame
// every time their slice came around.
//
// Inputs: t0 tier, t1 normal, t3 cached lamps, t10..t15 previous face radiance, b0 cb_scene, b11 WrvClipmap,
// b12 WrvPass.

#include "wrv_common.hlsli"

Texture3D<uint> g_wrv_albedo_tier : register(t0);
Texture3D<uint> g_wrv_normal : register(t1);
StructuredBuffer<WrvCachedLamp> g_wrv_lamps : register(t3);

RWTexture3D<float4> g_wrv_face_out[6] : register(u0);

cbuffer cb_scene : register(b0)
{
  float3 sceneShadowColor_g : packoffset(c27);
  float4 lightProbe_g[9] : packoffset(c37);
};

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
      g_wrv_face_out[empty_face][stacked] = float4(0.0, 0.0, 0.0, 0.0);
    }
    return;
  }

  // Tier-1 voxels are neutral 0.5 grey; Tier-3 carries the injected G-buffer albedo. Never exceed the 0.85 albedo cap.
  const float3 albedo = min(WrvUnpackRgb8(WrvPackedAlbedo(packed_albedo)), 0.85.xxx);
  const float3 normal = WrvUnpackNormal24(g_wrv_normal[stacked] & 0x00FFFFFFu);

  const float3 voxel_size = wrv_cascade_voxel_size[cascade].xyz;
  const int3 window = int3(dispatch.xy, vz);
  const int3 origin = wrv_cascade_origin[cascade].xyz;
  const float3 world = ((float3)(origin + window) + 0.5) * voxel_size;

  // 9-band SH ambient identical to wrv_radiance.cs_5_0.hlsl: the same probe the game lights every deferred surface
  // with, so a voxel in shadow keeps its ambient instead of dropping to the sun term alone.
  const float3 probe = max(float3(0.0, 0.0, 0.0),
      lightProbe_g[0].xyz + lightProbe_g[1].xyz * normal.x + lightProbe_g[2].xyz * normal.y + lightProbe_g[3].xyz * normal.z
      + lightProbe_g[4].xyz * (normal.z * normal.x) + lightProbe_g[5].xyz * (normal.y * normal.z)
      + lightProbe_g[6].xyz * (normal.y * normal.x) + lightProbe_g[7].xyz * (3.0 * normal.z * normal.z - 1.0)
      + lightProbe_g[8].xyz * (normal.x * normal.x - normal.y * normal.y));

  const float sun_visibility = dot(normal, wrv_sun_dir.xyz) > 0.0 ? (WrvSunVisible(window, cascade) ? 1.0 : 0.0) : 0.0;
  const float3 sun = wrv_sun_color.rgb * (1.0 - min(float3(1.0, 1.0, 1.0), sceneShadowColor_g))
      * (saturate(dot(normal, wrv_sun_dir.xyz)) * sun_visibility);

  // Persistent world-space lamp ring buffer: the engine frustum-culls t11 before upload, so lamps behind the camera only
  // exist here. Attenuation, spot cone and translucency mirror the game's own LightParam falloff.
  float3 lamps = 0.0;
  const uint lamp_count = min(wrv_lamp_count, 256u);
  for (uint lamp_index = 0u; lamp_index < lamp_count; ++lamp_index) {
    const WrvCachedLamp lamp = g_wrv_lamps[lamp_index];
    const float radius = lamp.pos_radius.w;
    if (radius <= 0.0) continue;
    const float3 to_lamp = lamp.pos_radius.xyz - world;
    const float distance = length(to_lamp);
    if (distance >= radius) continue;
    const float3 lamp_dir = to_lamp / max(distance, 1e-5);
    const float radius_inv = lamp.params.y > 0.0 ? lamp.params.y : rcp(max(radius, 1e-5));
    const float attenuation = max(0.0, 1.0 - pow(abs(distance * radius_inv), max(lamp.color_attenuation.w, 1e-4)));
    float cone = 1.0;
    if (lamp.spot_dir_angle.w > 0.0) {
      const float off_axis = 1.0 - max(0.0, dot(lamp_dir, lamp.spot_dir_angle.xyz));
      cone = max(0.0, 1.0 - pow(max(0.0, off_axis * lamp.spot_dir_angle.w), max(lamp.params.x, 1e-4)));
    }
    lamps += lamp.color_attenuation.rgb * (attenuation * cone) * max(lamp.params.z, dot(normal, lamp_dir));
  }

  // Clamped 1-bounce feedback from the previous frame's mip-2 face copy (one texel per WRV_ANISO_MIP_DIVISOR voxels).
  // The coarse copy carries un-premultiplied colour plus coverage, so the bounce term is attenuated by that coverage.
  const int3 coarse_grid = int3(max(1u, grid.x >> WRV_ANISO_MIP_DIVISOR_LOG), max(1u, grid.y >> WRV_ANISO_MIP_DIVISOR_LOG),
                               max(1u, grid.z >> WRV_ANISO_MIP_DIVISOR_LOG));
  const int3 local = int3(WrvWrapInt(origin.x + window.x, grid.x), WrvWrapInt(origin.y + window.y, grid.y),
                          WrvWrapInt(origin.z + window.z, grid.z));
  const uint3 coarse_stacked = uint3((uint)(local.x >> WRV_ANISO_MIP_DIVISOR_LOG),
                                     (uint)(local.y >> WRV_ANISO_MIP_DIVISOR_LOG),
                                     (uint)(local.z >> WRV_ANISO_MIP_DIVISOR_LOG) + cascade * (uint)coarse_grid.z);
  const float4 bounce_sample = WrvDirectionalSample(coarse_stacked, normal, 0u);
  const float3 bounce = bounce_sample.rgb * bounce_sample.a;

  // Emissive is packed into the voxel word, so a lamp-lit sign or glow keeps its own light after relight.
  const float emissive = WrvEmissive(packed_albedo);
  const float3 light = probe + sun + lamps + saturate(wrv_camera_pos.w) * bounce;
  const float3 lit = light + emissive * (1.0 - light);
  const float3 safe_radiance = WrvClampFp16(albedo * lit);
  [unroll]
  for (uint face = 0u; face < 6u; ++face) {
    const float face_opacity = WrvFaceOpacity(face, normal);
    g_wrv_face_out[face][stacked] =
        face_opacity > 1e-4 ? float4(safe_radiance, face_opacity) : float4(0.0, 0.0, 0.0, 0.0);
  }
}
