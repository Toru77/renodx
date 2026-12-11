#pragma once

// Runtime-compiled geometry shaders for the WRV voxelizer.
//
// The game's VS keeps producing SV_Position in whatever clip space its draw uses; both shaders take that as the only
// input and fan a triangle out to the WRV clipmap in voxel space. `[instance(8)]` fans out over the eight possible
// cascades (presets use three or four, Custom up to eight, and instances past cascade_count return immediately). The
// light-view variant reads world position through the identity cb_shadow binding, exactly like CubeFanoutGS
// (extended_shadows_diag.hpp:1009-1033); the camera variant homogeneously unprojects cb_scene.viewProjInv_g without
// dividing by clip_pos.w, exactly like CubeFanoutCameraGS (extended_shadows_diag.hpp:1042-1074), so walls straddling the
// near plane stay exact.
//
// The b11 WrvClipmap layout is duplicated from wrv_common.hlsli because D3DCompile runs on these strings with no include
// path; keep them identical. Only the fields the projection needs are read here.

#include <cstddef>

namespace falcom_wrv {
namespace internal {

inline constexpr const char WRV_VOXELIZE_GS_SOURCE[] = R"hlsl(
cbuffer WrvClipmap : register(b11)
{
  int4 wrv_cascade_origin[8];
  float4 wrv_cascade_voxel_size[8];
  uint4 wrv_grid_dim;
  uint wrv_frame_index;
  uint wrv_lamp_count;
  uint wrv_voxel_octants_mask;
  float wrv_cascade_blend_width;
  float4 wrv_camera_pos;
  uint wrv_internal_depth_w;
  uint wrv_internal_depth_h;
  float2 wrv_sun_shadow;
  float4 wrv_sun_dir;
  float4 wrv_sun_color;
};

cbuffer WrvCameraScene : register(b2)
{
  float4x4 wrv_view_proj_inv : packoffset(c20);
};

struct WrvVoxelInput
{
  float4 position : SV_Position;
};

struct WrvVoxelOutput
{
  float4 position : SV_Position;
  nointerpolation float4 plane : TEXCOORD0;
  nointerpolation float4 world : TEXCOORD1;  // xyz triangle centroid, w = 1 for a shadow caster
};

// Projects one world-space triangle into cascade `cascade`. Returns without emitting when the triangle is degenerate,
// faces a different dominant axis slice, or lies wholly outside the plane after the half-texel bloat. `is_shadow` rides
// along in world.w so the pixel shader only credits octant coverage to shadow casters, never to camera draws.
void EmitCascade(float3 world[3], uint cascade, bool is_shadow, inout TriangleStream<WrvVoxelOutput> stream)
{
  const uint3 grid = wrv_grid_dim.xyz;
  if (cascade >= wrv_grid_dim.w || any(grid == uint3(0, 0, 0))) return;

  const float3 voxel_size = wrv_cascade_voxel_size[cascade].xyz;
  const int3 origin = wrv_cascade_origin[cascade].xyz;
  float3 local[3];
  [unroll]
  for (uint corner = 0u; corner < 3u; ++corner)
  {
    local[corner] = world[corner] / voxel_size - (float3)origin;
  }

  // Only the camera-centered window is represented this frame; geometry outside it is not projected.
  const float3 box_min = min(local[0], min(local[1], local[2]));
  const float3 box_max = max(local[0], max(local[1], local[2]));
  if (box_max.x < 0.0 || box_max.y < 0.0 || box_max.z < 0.0
      || box_min.x > (float)(grid.x - 1u) || box_min.y > (float)(grid.y - 1u) || box_min.z > (float)(grid.z - 1u))
  {
    return;
  }

  const float3 normal = cross(local[1] - local[0], local[2] - local[0]);
  if (dot(normal, normal) < 1e-8)
  {
    return;
  }
  // Dominant axis of the surface normal. Voxels below are painted at one depth slice of this axis.
  const float3 magnitude = abs(normal);
  uint axis = 0u;
  if (magnitude.y > magnitude.x)
  {
    axis = 1u;
  }
  if (magnitude.z > (axis == 0u ? magnitude.x : magnitude.y))
  {
    axis = 2u;
  }
  const float sign = normal[axis] >= 0.0 ? 1.0 : -1.0;
  const float plane_size = (float)max(grid.x, grid.z);

  float2 uv[3];
  [unroll]
  for (uint uv_corner = 0u; uv_corner < 3u; ++uv_corner)
  {
    if (axis == 0u)
    {
      uv[uv_corner] = float2(local[uv_corner].z / (float)grid.z, local[uv_corner].y / (float)grid.y);
    }
    else if (axis == 1u)
    {
      uv[uv_corner] = float2(local[uv_corner].x / (float)grid.x, local[uv_corner].z / (float)grid.z);
    }
    else
    {
      uv[uv_corner] = float2(local[uv_corner].x / (float)grid.x, local[uv_corner].y / (float)grid.y);
    }
  }

  // 0.5-texel conservative bloat: push every corner 0.5 pixels away from the triangle centroid in plane space.
  float2 pixel[3];
  [unroll]
  for (uint pixel_corner = 0u; pixel_corner < 3u; ++pixel_corner)
  {
    pixel[pixel_corner] = uv[pixel_corner] * plane_size;
  }
  const float2 center = (pixel[0] + pixel[1] + pixel[2]) * (1.0 / 3.0);
  float2 minimum = pixel[0];
  float2 maximum = pixel[0];
  [unroll]
  for (uint bloat_corner = 0u; bloat_corner < 3u; ++bloat_corner)
  {
    const float2 offset = pixel[bloat_corner] - center;
    const float length_offset = length(offset);
    if (length_offset > 1e-5)
    {
      pixel[bloat_corner] = center + offset * (1.0 + 0.5 / length_offset);
    }
    minimum = min(minimum, pixel[bloat_corner]);
    maximum = max(maximum, pixel[bloat_corner]);
  }
  if (maximum.x < -1.0 || maximum.y < -1.0 || minimum.x > plane_size + 1.0 || minimum.y > plane_size + 1.0)
  {
    return;
  }

  // Nearest whole voxel along the dominant axis, in unwrapped window space. `local` is camera-centered, so the slice can
  // legitimately be negative or past the grid; wrapping it here would paint the opposite edge of the window. The pixel
  // shader rejects slices that fall outside the window with WrvWindowInside instead.
  const float depth = (local[0][axis] + local[1][axis] + local[2][axis]) * (1.0 / 3.0);
  const int slice = (int)floor(depth + 0.5);

  WrvVoxelOutput output;
  output.plane = float4((float)cascade, (float)axis, (float)slice, sign);
  output.world = float4((world[0] + world[1] + world[2]) * (1.0 / 3.0), is_shadow ? 1.0 : 0.0);
  [unroll]
  for (uint emit_corner = 0u; emit_corner < 3u; ++emit_corner)
  {
    output.position = float4(pixel[emit_corner].x / plane_size * 2.0 - 1.0,
                             1.0 - pixel[emit_corner].y / plane_size * 2.0, 0.0, 1.0);
    stream.Append(output);
  }
  stream.RestartStrip();
}

[instance(8)]
[maxvertexcount(3)]
void WrvVoxelizeShadowGS(triangle WrvVoxelInput input[3], uint instance : SV_GSInstanceID,
                         inout TriangleStream<WrvVoxelOutput> stream)
{
  float3 world[3];
  [unroll]
  for (uint corner = 0u; corner < 3u; ++corner)
  {
    if (abs(input[corner].position.w) <= 1e-4)
    {
      return;
    }
    world[corner] = input[corner].position.xyz / input[corner].position.w;
  }
  EmitCascade(world, instance, true, stream);
}

[instance(8)]
[maxvertexcount(3)]
void WrvVoxelizeCameraGS(triangle WrvVoxelInput input[3], uint instance : SV_GSInstanceID,
                         inout TriangleStream<WrvVoxelOutput> stream)
{
  // Unconditionally initialized: fxc rejects a partially written array before the early returns above.
  float3 world[3] = {float3(0.0, 0.0, 0.0), float3(0.0, 0.0, 0.0), float3(0.0, 0.0, 0.0)};
  [unroll]
  for (uint corner = 0u; corner < 3u; ++corner)
  {
    const float4 clip_pos = input[corner].position;
    if (!all(isfinite(clip_pos)))
    {
      return;
    }
    const float4 world_h = mul(clip_pos, wrv_view_proj_inv);
    if (!all(isfinite(world_h)) || abs(world_h.w) <= 1e-4)
    {
      return;
    }
    world[corner] = world_h.xyz / world_h.w;
  }
  EmitCascade(world, instance, false, stream);
}
)hlsl";

}  // namespace internal
}  // namespace falcom_wrv
