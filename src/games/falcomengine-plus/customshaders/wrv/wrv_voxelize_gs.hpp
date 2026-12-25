#pragma once

// Runtime-compiled geometry shaders for the WRV voxelizer and the M3.22 reflection probe.
//
// The game's VS keeps producing SV_Position in whatever clip space its draw uses; every shader here takes that as the only
// input and derives the world triangle from it. The light-view variant reads world position through the identity
// cb_shadow binding, exactly like CubeFanoutGS (extended_shadows_diag.hpp:1009-1033); the camera variant homogeneously
// unprojects cb_scene.viewProjInv_g without dividing by clip_pos.w, exactly like CubeFanoutCameraGS
// (extended_shadows_diag.hpp:1042-1074), so walls straddling the near plane stay exact. Both derivations are shared by the
// voxel GS entry points and the probe GS entry points.
//
// The voxelizer fans a triangle out to the WRV clipmap in voxel space: `[instance(8)]` covers the eight possible cascades
// (presets use six to eight, Custom one to eight, and instances past cascade_count return immediately).
//
// The probe entry points (`[instance(6)]`, one instance per cube face) transform the world triangle into the target probe's
// face basis and emit a perspective clip position whose w is the distance along the face axis. Hardware clipping then
// rejects the part behind the face and clips the sides, so the face texel grid is exactly the direction that points at it.
//
// The b11 WrvClipmap and b9 WrvProbe layouts are duplicated from wrv_common.hlsli and wrv_types.hpp because D3DCompile
// runs on these strings with no include path; keep them identical. The probe face basis is duplicated from
// wrv_reflection_probe.hlsli for the same reason.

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

cbuffer WrvProbe : register(b9)
{
  float4 wrv_probe_front_centre;
  float4 wrv_probe_back_centre;
  float4 wrv_probe_params;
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

// Shadow draw: SV_Position already is world position through the identity cb_shadow, so the corners are divided by w.
bool WrvShadowWorldTriangle(float4 clip[3], inout float3 world[3])
{
  [unroll]
  for (uint corner = 0u; corner < 3u; ++corner)
  {
    if (abs(clip[corner].w) <= 1e-4) return false;
    world[corner] = clip[corner].xyz / clip[corner].w;
  }
  return true;
}

// Camera draw: homogeneous unprojection, no division by clip_pos.w (a wall straddling the near plane stays exact).
bool WrvCameraWorldTriangle(float4 clip[3], inout float3 world[3])
{
  [unroll]
  for (uint corner = 0u; corner < 3u; ++corner)
  {
    if (!all(isfinite(clip[corner]))) return false;
    const float4 world_h = mul(clip[corner], wrv_view_proj_inv);
    if (!all(isfinite(world_h)) || abs(world_h.w) <= 1e-4) return false;
    world[corner] = world_h.xyz / world_h.w;
  }
  return true;
}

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
  float4 clip[3] = {input[0].position, input[1].position, input[2].position};
  float3 world[3] = {float3(0.0, 0.0, 0.0), float3(0.0, 0.0, 0.0), float3(0.0, 0.0, 0.0)};
  if (!WrvShadowWorldTriangle(clip, world)) return;
  EmitCascade(world, instance, true, stream);
}

[instance(8)]
[maxvertexcount(3)]
void WrvVoxelizeCameraGS(triangle WrvVoxelInput input[3], uint instance : SV_GSInstanceID,
                         inout TriangleStream<WrvVoxelOutput> stream)
{
  // Unconditionally initialized: fxc rejects a partially written array before the early returns above.
  float4 clip[3] = {input[0].position, input[1].position, input[2].position};
  float3 world[3] = {float3(0.0, 0.0, 0.0), float3(0.0, 0.0, 0.0), float3(0.0, 0.0, 0.0)};
  if (!WrvCameraWorldTriangle(clip, world)) return;
  EmitCascade(world, instance, false, stream);
}

struct WrvProbeUvInput
{
  float4 position : SV_Position;
  float2 uv : TEXCOORD0;
};

struct WrvProbeOutput
{
  float4 position : SV_Position;
  nointerpolation uint face : TEXCOORD0;
  float3 world : TEXCOORD1;
  float3 normal : TEXCOORD2;
  float4 uv : TEXCOORD3;
  nointerpolation float has_uv : TEXCOORD4;
  uint rt_index : SV_RenderTargetArrayIndex;
};

// Probe cube face basis, identical to wrv_reflection_probe.hlsli: forward is the face axis, u grows to the right and v
// grows downward in that face's texels.
static const float3 kWrvProbeFaceForward[6] = {
    float3(1.0, 0.0, 0.0), float3(-1.0, 0.0, 0.0), float3(0.0, 1.0, 0.0),
    float3(0.0, -1.0, 0.0), float3(0.0, 0.0, 1.0), float3(0.0, 0.0, -1.0)};
static const float3 kWrvProbeFaceU[6] = {
    float3(0.0, 0.0, -1.0), float3(0.0, 0.0, 1.0), float3(1.0, 0.0, 0.0),
    float3(1.0, 0.0, 0.0), float3(1.0, 0.0, 0.0), float3(-1.0, 0.0, 0.0)};
static const float3 kWrvProbeFaceV[6] = {
    float3(0.0, -1.0, 0.0), float3(0.0, -1.0, 0.0), float3(0.0, 0.0, 1.0),
    float3(0.0, 0.0, -1.0), float3(0.0, -1.0, 0.0), float3(0.0, -1.0, 0.0)};

// Projects one world-space triangle onto probe face `face`. Everything past the capture range is skipped, as is a triangle
// wholly outside one face plane, so the replay never rasterizes geometry the face cannot hold.
void EmitProbeFace(float3 world[3], float4 uv[3], bool has_uv, uint face, inout TriangleStream<WrvProbeOutput> stream)
{
  if (face >= 6u) return;
  const float4 centre = wrv_probe_params.z >= 0.5 ? wrv_probe_back_centre : wrv_probe_front_centre;
  const float range = wrv_probe_params.x;
  // A triangle whose corners all lie far away can still pass within range of the centre, so the cull measures the distance
  // to its bounding box instead of to its corners.
  const float3 box_min = min(min(world[0], world[1]), world[2]);
  const float3 box_max = max(max(world[0], world[1]), world[2]);
  const float3 to_box = max(box_min - centre.xyz, 0.0) + max(centre.xyz - box_max, 0.0);
  if (dot(to_box, to_box) > range * range) return;

  float3 normal = cross(world[1] - world[0], world[2] - world[0]);
  if (dot(normal, normal) < 1e-12) return;
  normal = normalize(normal);
  // The stored normal always faces the probe centre so a reader can shade it against its own view direction.
  if (dot(normal, centre.xyz - (world[0] + world[1] + world[2]) * (1.0 / 3.0)) < 0.0)
  {
    normal = -normal;
  }

  const float near_plane = 0.05;
  const float far_plane = max(range, near_plane + 0.1);
  const float depth_scale = far_plane / (far_plane - near_plane);

  float4 clip[3];
  [unroll]
  for (uint corner = 0u; corner < 3u; ++corner)
  {
    const float3 offset = world[corner] - centre.xyz;
    const float depth = dot(offset, kWrvProbeFaceForward[face]);
    // Push non-UV shadow-pass draws slightly farther in clip Z so camera-pass
    // textured draws win cleanly with zero Z-fighting.
    const float z = (depth - near_plane) * depth_scale + (has_uv ? 0.0 : 0.002 * max(depth, 0.0));
    clip[corner] = float4(dot(offset, kWrvProbeFaceU[face]), -dot(offset, kWrvProbeFaceV[face]), z, depth);
  }
  if (clip[0].w <= 0.0 && clip[1].w <= 0.0 && clip[2].w <= 0.0) return;
  // Homogeneous side planes: all three corners outside one of them means the whole face of the triangle is clipped away.
  if ((clip[0].x > clip[0].w && clip[1].x > clip[1].w && clip[2].x > clip[2].w)
      || (-clip[0].x > clip[0].w && -clip[1].x > clip[1].w && -clip[2].x > clip[2].w)
      || (clip[0].y > clip[0].w && clip[1].y > clip[1].w && clip[2].y > clip[2].w)
      || (-clip[0].y > clip[0].w && -clip[1].y > clip[1].w && -clip[2].y > clip[2].w))
  {
    return;
  }

  WrvProbeOutput output;
  output.face = face;
  output.normal = normal;
  output.has_uv = has_uv ? 1.0 : 0.0;
  output.rt_index = face;
  [unroll]
  for (uint emit_corner = 0u; emit_corner < 3u; ++emit_corner)
  {
    output.position = clip[emit_corner];
    output.world = world[emit_corner];
    output.uv = uv[emit_corner];
    stream.Append(output);
  }
  stream.RestartStrip();
}

[instance(6)]
[maxvertexcount(3)]
void WrvProbeShadowGS(triangle WrvVoxelInput input[3], uint instance : SV_GSInstanceID,
                      inout TriangleStream<WrvProbeOutput> stream)
{
  float4 clip[3] = {input[0].position, input[1].position, input[2].position};
  float3 world[3] = {float3(0.0, 0.0, 0.0), float3(0.0, 0.0, 0.0), float3(0.0, 0.0, 0.0)};
  float4 uv[3] = {float4(0.0, 0.0, 0.0, 0.0), float4(0.0, 0.0, 0.0, 0.0), float4(0.0, 0.0, 0.0, 0.0)};
  if (!WrvShadowWorldTriangle(clip, world)) return;
  EmitProbeFace(world, uv, false, instance, stream);
}

[instance(6)]
[maxvertexcount(3)]
void WrvProbeCameraGS(triangle WrvVoxelInput input[3], uint instance : SV_GSInstanceID,
                      inout TriangleStream<WrvProbeOutput> stream)
{
  float4 clip[3] = {input[0].position, input[1].position, input[2].position};
  float3 world[3] = {float3(0.0, 0.0, 0.0), float3(0.0, 0.0, 0.0), float3(0.0, 0.0, 0.0)};
  float4 uv[3] = {float4(0.0, 0.0, 0.0, 0.0), float4(0.0, 0.0, 0.0, 0.0), float4(0.0, 0.0, 0.0, 0.0)};
  if (!WrvCameraWorldTriangle(clip, world)) return;
  EmitProbeFace(world, uv, false, instance, stream);
}

// D3D11 VS->GS linkage matches by output register index (v0, v1, ...), not semantic name.
// Provide one UV GS per TEXCOORD0 register slot (v1..v6) so every Falcom rigid VS maps
// its real UV register without reading NORMAL/COLOR/TANGENT by mistake.
// Each variant folds its padding inputs multiplied by a runtime zero from b9 (range < 1e30)
// into uv so D3DCompile cannot strip them and compact uv back to v1.
struct WrvProbeUvReg1Input { float4 position : SV_Position; float4 uv : TEXCOORD0; };
struct WrvProbeUvReg2Input { float4 position : SV_Position; float4 p1 : PAD0; float4 uv : TEXCOORD0; };
struct WrvProbeUvReg3Input { float4 position : SV_Position; float4 p1 : PAD0; float4 p2 : PAD1; float4 uv : TEXCOORD0; };
struct WrvProbeUvReg4Input { float4 position : SV_Position; float4 p1 : PAD0; float4 p2 : PAD1; float4 p3 : PAD2; float4 uv : TEXCOORD0; };
struct WrvProbeUvReg5Input { float4 position : SV_Position; float4 p1 : PAD0; float4 p2 : PAD1; float4 p3 : PAD2; float4 p4 : PAD3; float4 uv : TEXCOORD0; };
struct WrvProbeUvReg6Input { float4 position : SV_Position; float4 p1 : PAD0; float4 p2 : PAD1; float4 p3 : PAD2; float4 p4 : PAD3; float4 p5 : PAD4; float4 uv : TEXCOORD0; };

#define WRV_PROBE_CAMERA_UV_GS(NAME, INPUT_TYPE, UV_EXPR) \
[instance(6)] \
[maxvertexcount(3)] \
void NAME(triangle INPUT_TYPE input[3], uint instance : SV_GSInstanceID, \
          inout TriangleStream<WrvProbeOutput> stream) \
{ \
  const float zero = step(1e30, wrv_probe_params.x); \
  float4 clip[3] = {input[0].position, input[1].position, input[2].position}; \
  float3 world[3] = {float3(0.0, 0.0, 0.0), float3(0.0, 0.0, 0.0), float3(0.0, 0.0, 0.0)}; \
  float4 uv[3] = {UV_EXPR(0), UV_EXPR(1), UV_EXPR(2)}; \
  if (!WrvCameraWorldTriangle(clip, world)) return; \
  EmitProbeFace(world, uv, true, instance, stream); \
}

#define WRV_PROBE_UV1(c) (input[c].uv)
#define WRV_PROBE_UV2(c) (input[c].uv + input[c].p1 * zero)
#define WRV_PROBE_UV3(c) (input[c].uv + (input[c].p1 + input[c].p2) * zero)
#define WRV_PROBE_UV4(c) (input[c].uv + (input[c].p1 + input[c].p2 + input[c].p3) * zero)
#define WRV_PROBE_UV5(c) (input[c].uv + (input[c].p1 + input[c].p2 + input[c].p3 + input[c].p4) * zero)
#define WRV_PROBE_UV6(c) (input[c].uv + (input[c].p1 + input[c].p2 + input[c].p3 + input[c].p4 + input[c].p5) * zero)

WRV_PROBE_CAMERA_UV_GS(WrvProbeCameraUvReg1GS, WrvProbeUvReg1Input, WRV_PROBE_UV1)
WRV_PROBE_CAMERA_UV_GS(WrvProbeCameraUvReg2GS, WrvProbeUvReg2Input, WRV_PROBE_UV2)
WRV_PROBE_CAMERA_UV_GS(WrvProbeCameraUvReg3GS, WrvProbeUvReg3Input, WRV_PROBE_UV3)
WRV_PROBE_CAMERA_UV_GS(WrvProbeCameraUvReg4GS, WrvProbeUvReg4Input, WRV_PROBE_UV4)
WRV_PROBE_CAMERA_UV_GS(WrvProbeCameraUvReg5GS, WrvProbeUvReg5Input, WRV_PROBE_UV5)
WRV_PROBE_CAMERA_UV_GS(WrvProbeCameraUvReg6GS, WrvProbeUvReg6Input, WRV_PROBE_UV6)
)hlsl";

}  // namespace internal
}  // namespace falcom_wrv
