// WRV debug view.
//
// Renders every M1 debug mode into wrv_debug_tex at the internal render resolution (depth_w x depth_h):
//   Voxel Albedo, Voxel Normal, Cascade ID, Voxel Radiance, Aniso Mip, Raymarch Volume.
// A small top-left compass reads g_wrv_voxel_octants directly (word 0 = this frame, word 1 = cumulative clipmap) and
// paints the eight azimuth sectors, so real behind-camera voxel coverage is visible without any CPU readback.
//
// Inputs: t0 tier, t1 normal, t2 opacity, t3 depth, t4 screen radiance, t5 octant mask, t10..t15 face radiance,
// b0 cb_scene, b11 WrvClipmap, b12 WrvPass (flags.x = debug view, flags.y = depth inverted).

#include "wrv_common.hlsli"

Texture3D<uint> g_wrv_albedo_tier : register(t0);
Texture3D<uint> g_wrv_normal : register(t1);
Texture3D<unorm float> g_wrv_opacity : register(t2);
Texture2D<float> g_depth : register(t3);
Texture2D<float4> g_wrv_radiance : register(t4);
Buffer<uint> g_wrv_octants : register(t5);
RWTexture2D<float4> g_wrv_debug : register(u0);

cbuffer cb_scene : register(b0)
{
  float4x4 viewProjInv_g : packoffset(c20);
};

static const int kCompassSize = 96;
static const int kCompassCenter = 48;
static const int kCompassRadius = 42;

uint WrvDebugCascade(float3 world)
{
  const uint cascade_count = max(1u, wrv_grid_dim.w);
  for (uint cascade = 0u; cascade + 1u < cascade_count; ++cascade) {
    const float3 half_extent = (float3)wrv_grid_dim.xyz * wrv_cascade_voxel_size[cascade].xyz * 0.5;
    const float3 offset = abs(world - wrv_camera_pos.xyz);
    if (all(offset < half_extent * 0.98)) return cascade;
  }
  return cascade_count - 1u;
}

float3 WrvCascadeColor(uint cascade)
{
  switch (cascade) {
    case 0u: return float3(0.15, 0.55, 1.0);
    case 1u: return float3(0.20, 1.0, 0.35);
    case 2u: return float3(1.0, 0.70, 0.15);
    default: return float3(1.0, 0.25, 0.55);
  }
}

float3 WrvAnisoSample(uint cascade, int3 local, float3 direction, uint mip)
{
  const float3 dir = normalize(direction);
  const uint mip_count = WRV_ANISO_MIP_COUNT;
  const uint clamped_mip = min(mip, mip_count - 1u);
  const uint shift = clamped_mip;
  const int3 mip_grid = max(int3(1, 1, 1), int3(wrv_grid_dim.xyz) >> shift);
  const int3 cell = int3(WrvWrapInt(local.x >> shift, (uint)mip_grid.x), WrvWrapInt(local.y >> shift, (uint)mip_grid.y),
                         WrvWrapInt(local.z >> shift, (uint)mip_grid.z));
  const uint stack_z = (uint)cell.z + cascade * (uint)mip_grid.z;
  float3 radiance = 0.0;
  [unroll]
  for (uint face = 0u; face < 6u; ++face) {
    const float weight = WrvFaceWeight(face, dir);
    if (weight > 0.0) {
      radiance += weight * WrvUnpackR11G11B10(g_wrv_face_radiance[face].Load(
          int4(cell.x, cell.y, (int)stack_z, (int)clamped_mip)));
    }
  }
  return radiance;
}

void WrvCompass(uint2 pixel, inout float3 color)
{
  if (pixel.x >= (uint)kCompassSize || pixel.y >= (uint)kCompassSize) return;
  const int2 offset = int2(pixel) - int2(kCompassCenter, kCompassCenter);
  const int distance = abs(offset.x) + abs(offset.y);  // diamond is enough for sector readability
  if (distance < 6) {
    color = float3(1.0, 1.0, 1.0);
    return;
  }
  if (distance > kCompassRadius) return;
  const uint frame_mask = g_wrv_octants[0];
  const uint clipmap_mask = g_wrv_octants[1];
  const float sector_turns = atan2((float)offset.x, (float)-offset.y) * (1.0 / 6.28318530717958647692) + 0.5;
  const uint sector = (uint)(sector_turns * 8.0) % 8u;
  const bool frame_set = (frame_mask & (1u << sector)) != 0u;
  const bool clipmap_set = (clipmap_mask & (1u << sector)) != 0u;
  if (distance < kCompassRadius - 12) {
    color = frame_set ? float3(0.20, 1.0, 0.25) : float3(0.18, 0.18, 0.18);
  } else {
    color = clipmap_set ? float3(0.20, 0.60, 1.0) : float3(0.10, 0.10, 0.10);
  }
}

[numthreads(8, 8, 1)]
void main(uint2 p : SV_DispatchThreadID)
{
  uint width = wrv_internal_depth_w;
  uint height = wrv_internal_depth_h;
  if (width == 0u || height == 0u || p.x >= width || p.y >= height) return;
  const uint view = wrv_pass_flags.x;
  if (view == 0u) {
    g_wrv_debug[p] = float4(0.0, 0.0, 0.0, 1.0);
    return;
  }

  const float depth = g_depth.Load(int3(p, 0)).x;
  const bool sky = (wrv_pass_flags.y != 0u) ? (depth <= 0.0f) : (depth >= 1.0f);
  const float2 uv = (float2(p) + 0.5) / float2(width, height);
  const float4 world_h = mul(float4(uv.x * 2.0f - 1.0f, 1.0f - uv.y * 2.0f, depth, 1.0f), viewProjInv_g);
  const float3 world = sky ? (wrv_camera_pos.xyz + float3(uv.x * 2.0f - 1.0f, 1.0f - uv.y * 2.0f, 1.0)) * 1.0
                           : world_h.xyz / world_h.w;

  const uint cascade = WrvDebugCascade(world);
  const int3 local = WrvWrapLocal(WrvLocalVoxel(world, cascade));
  const uint3 stacked = WrvStacked(local, cascade);
  const uint packed_albedo = g_wrv_albedo_tier[stacked];
  const uint tier = WrvTier(packed_albedo);
  const float3 normal = WrvUnpackNormal24(g_wrv_normal[stacked] & 0x00FFFFFFu);
  const float3 to_world = sky ? float3(0.0, 0.0, 1.0) : normalize(world - wrv_camera_pos.xyz);

  float3 color = 0.0;
  switch (view) {
    case 1u:
      color = WrvUnpackRgb8(WrvPackedAlbedo(packed_albedo)) * (tier != 0u ? 1.0 : 0.05);
      break;
    case 2u:
      color = normal * 0.5 + 0.5;
      if (tier == 0u) color *= 0.1;
      break;
    case 3u:
      color = tier != 0u ? WrvCascadeColor(cascade) : float3(0.02, 0.02, 0.02);
      break;
    case 4u:
      color = WrvDirectionalRadiance(stacked, normal);
      break;
    case 5u: {
      const float distance = length(world - wrv_camera_pos.xyz);
      const uint mip = min((uint)(distance / max(wrv_cascade_voxel_size[cascade].x * 8.0, 1e-3)), WRV_ANISO_MIP_COUNT - 1u);
      color = WrvAnisoSample(cascade, local, normal, mip);
      break;
    }
    default: {
      float3 accumulated = 0.0;
      float transmittance = 1.0;
      const float3 direction = to_world;
      const float march_length = min(length(world - wrv_camera_pos.xyz), 24.0);
      [unroll]
      for (uint step = 0u; step < 32u; ++step) {
        const float travel = march_length * ((float)step + 0.5) / 32.0;
        const int3 probe_local = WrvWrapLocal(WrvLocalVoxel(wrv_camera_pos.xyz + direction * travel, 0u));
        const uint3 probe_stacked = WrvStacked(probe_local, 0u);
        const float occupancy = g_wrv_opacity[probe_stacked];
        if (occupancy > 0.0) {
          accumulated += transmittance * WrvDirectionalRadiance(probe_stacked, -direction);
          transmittance *= (1.0 - occupancy * 0.35);
        }
        if (transmittance < 0.05) break;
      }
      color = accumulated;
      break;
    }
  }

  WrvCompass(p, color);
  g_wrv_debug[p] = float4(max(color, 0.0), 1.0);
}
