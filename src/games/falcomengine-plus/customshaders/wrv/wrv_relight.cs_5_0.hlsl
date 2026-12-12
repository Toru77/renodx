// WRV amortized slice relight.
//
// One dispatch per cascade per frame covers wrv_pass_state.z z-slices starting at wrv_pass_state.y (Low: 1/4 of the
// slices each frame; Mid/High: C0 halves, C1..C3 quarters; Custom: the per-cascade Relight Rate row). Every occupied voxel is relit from
//   the game's 9-band SH ambient probe, scaled by the scene shadow colour
// + sun diffuse * coarse voxel shadow ray (toward wrv_sun_dir)
// + the mandatory persistent world-space lamp ring buffer (game attenuation and spot cone)
// + clamped 1-bounce feedback from the previous frame's coarse WRV faces (gain <= 0.70)
// and written as six directional RGBA16F faces carrying un-premultiplied radiance plus the surface's per-face coverage.
// Six UAVs per cascade dispatch stays inside D3D11's eight-slot limit. Tier-2 albedo is absent in M1.
//
// Lamps are culled per 8x8 tile before any voxel is shaded. The tile builds the AABB of its 64 voxel centres and keeps
// every lamp whose sphere reaches that box, so each voxel tests only the lamps that can actually reach its tile instead
// of all 256. A tile with no occupied voxel never touches the lamp table at all.
//
// This pass runs before G-buffer injection on the same frame, so the injector's direct stores always win over a relight
// that read the previous frame's tier words; running it afterwards would clobber fresh Tier-3 voxels for one frame
// every time their slice came around.
//
// wrv_relight_blend.cs_5_0.hlsl compiles this file with WRV_VOXEL_BLEND: instead of overwriting a face when its slice
// comes round, it lerps the new lighting into the texel already in the volume (wrv_trace_state.z carries the weight). The
// empty-voxel clear stays a direct write, so a voxel that lost its surface does not smear stale reflections.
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

// Mirror of kWrvLampCapacity: a tile can keep at most one entry per lamp in the ring buffer.
static const uint kWrvTileLampCapacity = 256u;

// Shared per 8x8 tile: whether any voxel is occupied and the lamp indices whose sphere reaches the tile's voxel-centre
// AABB.
groupshared uint gs_any_occupied;
groupshared uint gs_lamp_count;
groupshared uint gs_lamp_indices[kWrvTileLampCapacity];

// Continuous sun transmittance over the coarse shadow ray. A binary any-hit made a single occupied voxel between two
// sun angles flip the whole voxel between lit and black, which Sora 2nd's sunlit walls showed as 2/4-frame strobing; each
// occluder now removes a fixed fraction of the remaining light, so the term changes smoothly as the ray slides.
static const float kWrvSunOccluderTransmittance = 0.65f;
static const float kWrvSunMinimumTransmittance = 0.05f;

float WrvSunTransmittance(int3 window, uint cascade)
{
  // b11 carries the Custom sun-shadow row; the presets keep 10 steps x 2 voxels.
  const uint shadow_steps = (uint)clamp(wrv_sun_shadow.x, 1.0, 32.0);
  const float shadow_step_voxels = max(wrv_sun_shadow.y, 0.0);
  float visibility = 1.0;
  for (uint step = 1u; step <= shadow_steps; ++step) {
    const int3 offset = (int3)round(wrv_sun_dir.xyz * ((float)step * shadow_step_voxels));
    const int3 probe = window + offset;
    if (!WrvWindowInside(probe)) continue;
    const uint3 stacked = WrvStackedFromWindow(probe, cascade);
    if (WrvTier(g_wrv_albedo_tier[stacked]) != 0u) {
      visibility *= saturate(1.0 - kWrvSunOccluderTransmittance);
      if (visibility < kWrvSunMinimumTransmittance) {
        visibility = 0.0;
        break;
      }
    }
  }
  return visibility;
}

[numthreads(8, 8, 1)]
void main(uint3 dispatch : SV_DispatchThreadID, uint3 gid : SV_GroupID, uint group_index : SV_GroupIndex)
{
  const uint3 grid = wrv_grid_dim.xyz;
  const uint cascade = wrv_pass_state.x;
  const uint cascade_count = wrv_grid_dim.w;
  if (cascade >= cascade_count || any(grid == uint3(0, 0, 0))) return;

  const uint slice_start = wrv_pass_state.y;
  const uint slice_count = wrv_pass_state.z;
  const uint vz = slice_start + dispatch.z;

  const float3 voxel_size = wrv_cascade_voxel_size[cascade].xyz;
  const int3 origin = wrv_cascade_origin[cascade].xyz;

  // fxc requires every barrier in non-varying flow control, so the per-thread grid and slice tests become one flag and
  // out-of-grid threads record an empty voxel instead of returning before the barriers below.
  const bool in_bounds = dispatch.x < grid.x && dispatch.y < grid.y && dispatch.z < slice_count && vz < grid.z;
  const int3 window = int3(dispatch.xy, vz);
  uint3 stacked = uint3(0, 0, 0);
  uint packed_albedo = 0u;
  bool occupied = false;
  if (in_bounds) {
    stacked = WrvStackedFromWindow(window, cascade);
    packed_albedo = g_wrv_albedo_tier[stacked];
    occupied = WrvTier(packed_albedo) != 0u;
  }

  if (group_index == 0u) {
    gs_any_occupied = 0u;
    gs_lamp_count = 0u;
  }
  GroupMemoryBarrierWithGroupSync();
  if (occupied) InterlockedOr(gs_any_occupied, 1u);
  GroupMemoryBarrierWithGroupSync();

  // The tile's voxel centres span one grid cell per axis, so testing the lamp sphere against their AABB is exact: a
  // lamp that cannot reach any centre of this tile cannot light any voxel in it. The block condition is group-uniform,
  // and the barrier below stays outside it so fxc keeps the sync in non-varying flow control.
  if (gs_any_occupied != 0u) {
    const int3 tile_first = int3((int)(gid.x * 8u), (int)(gid.y * 8u), (int)vz);
    const int3 tile_last = min(tile_first + int3(7, 7, 0), int3(grid) - 1);
    const float3 tile_min = ((float3)(origin + tile_first) + 0.5) * voxel_size;
    const float3 tile_max = ((float3)(origin + tile_last) + 0.5) * voxel_size;

    const uint lamp_count = min(wrv_lamp_count, kWrvTileLampCapacity);
    for (uint lamp_index = group_index; lamp_index < lamp_count; lamp_index += 64u) {
      const WrvCachedLamp lamp = g_wrv_lamps[lamp_index];
      const float radius = lamp.pos_radius.w;
      if (radius <= 0.0) continue;
      const float3 offset = lamp.pos_radius.xyz - clamp(lamp.pos_radius.xyz, tile_min, tile_max);
      if (dot(offset, offset) >= radius * radius) continue;
      uint slot;
      InterlockedAdd(gs_lamp_count, 1u, slot);
      gs_lamp_indices[slot] = lamp_index;
    }
  }
  GroupMemoryBarrierWithGroupSync();

  if (!occupied) {
    if (in_bounds) {
      [unroll]
      for (uint empty_face = 0u; empty_face < 6u; ++empty_face) {
        g_wrv_face_out[empty_face][stacked] = float4(0.0, 0.0, 0.0, 0.0);
      }
    }
    return;
  }

  // Tier-1 voxels are neutral 0.5 grey; Tier-3 carries the injected G-buffer albedo. Never exceed the 0.85 albedo cap.
  const float3 albedo = min(WrvUnpackRgb8(WrvPackedAlbedo(packed_albedo)), 0.85.xxx);
  const float3 normal = WrvUnpackNormal24(g_wrv_normal[stacked] & 0x00FFFFFFu);

  const float3 world = ((float3)(origin + window) + 0.5) * voxel_size;

  // 9-band SH ambient identical to wrv_radiance.cs_5_0.hlsl: the same probe the game lights every deferred surface
  // with, so a voxel in shadow keeps its ambient instead of dropping to the sun term alone.
  const float3 probe = max(float3(0.0, 0.0, 0.0),
      lightProbe_g[0].xyz + lightProbe_g[1].xyz * normal.x + lightProbe_g[2].xyz * normal.y + lightProbe_g[3].xyz * normal.z
      + lightProbe_g[4].xyz * (normal.z * normal.x) + lightProbe_g[5].xyz * (normal.y * normal.z)
      + lightProbe_g[6].xyz * (normal.y * normal.x) + lightProbe_g[7].xyz * (3.0 * normal.z * normal.z - 1.0)
      + lightProbe_g[8].xyz * (normal.x * normal.x - normal.y * normal.y));

  const float sun_visibility = dot(normal, wrv_sun_dir.xyz) > 0.0 ? WrvSunTransmittance(window, cascade) : 0.0;
  const float sun_scale = max(wrv_relight_scale.x, 0.0);
  const float3 sun = wrv_sun_color.rgb * (1.0 - min(float3(1.0, 1.0, 1.0), sceneShadowColor_g))
      * (saturate(dot(normal, wrv_sun_dir.xyz)) * sun_visibility) * sun_scale;
  // M2.7b: the game's flat shadow-side fill. Not scaled by NdotL, sun visibility or the sun bounce scale; the sun term
  // above ramps from it, so the two together match the game's lerp(fill, light, visibility).
  const float3 fill = wrv_sun_color.rgb * min(float3(1.0, 1.0, 1.0), sceneShadowColor_g)
      * max(wrv_relight_scale.w, 0.0);

  // Persistent world-space lamp ring buffer: the engine frustum-culls t11 before upload, so lamps behind the camera only
  // exist here. Attenuation, spot cone and translucency mirror the game's own LightParam falloff.
  float3 lamps = 0.0;
  const uint culled_lamp_count = min(gs_lamp_count, kWrvTileLampCapacity);
  for (uint culled_index = 0u; culled_index < culled_lamp_count; ++culled_index) {
    const WrvCachedLamp lamp = g_wrv_lamps[gs_lamp_indices[culled_index]];
    const float radius = lamp.pos_radius.w;
    if (radius <= 0.0) continue;
    const float3 to_lamp = lamp.pos_radius.xyz - world;
    const float dist_sq = dot(to_lamp, to_lamp);
    if (dist_sq >= radius * radius) continue;
    const float distance = sqrt(dist_sq);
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
  lamps *= max(wrv_relight_scale.y, 0.0);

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
  const float emissive = WrvEmissive(packed_albedo) * max(wrv_relight_scale.z, 0.0);
  const float3 light = probe + sun + fill + lamps + saturate(wrv_camera_pos.w) * bounce;
  const float3 lit = light + emissive * (1.0 - light);
  const float3 safe_radiance = WrvClampFp16(albedo * lit);
#ifdef WRV_VOXEL_BLEND
  const float voxel_blend = saturate(asfloat(wrv_trace_state.z));
#endif
  [unroll]
  for (uint face = 0u; face < 6u; ++face) {
    const float face_opacity = WrvFaceOpacity(face, normal);
    float4 face_value =
        face_opacity > 1e-4 ? float4(safe_radiance, face_opacity) : float4(0.0, 0.0, 0.0, 0.0);
#ifdef WRV_VOXEL_BLEND
    // A returning slice used to overwrite the face outright, which a sharp reflection cone saw as a flicker. The blend
    // variant takes a fraction of this slice's lighting; a texel that holds nothing yet is written directly.
    const float4 previous_face = g_wrv_face_out[face][stacked];
    if (previous_face.a > 1e-4f) {
      face_value = lerp(previous_face, face_value, voxel_blend);
    }
#endif
    g_wrv_face_out[face][stacked] = face_value;
  }
}
