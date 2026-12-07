// WRV lock-free voxelizer pixel shader.
//
// WrvVoxelizeShadowGS / WrvVoxelizeCameraGS rasterize one dominant-axis triangle per cascade into a square plane whose
// size is max(grid_x, grid_z); this shader turns that 2D footprint into toroidal voxels and writes them without any
// spinlock:
//   u1 g_wrv_albedo_tier : InterlockedCompareExchange, empty cell -> (1 << 24) | grey8   (Tier-1 neutral geometry)
//   u2 g_wrv_normal      : plain store by the thread that claimed the cell
//   u3 g_wrv_voxel_octants: InterlockedOr of the camera-centered azimuth bit at byte 0 (this frame) and byte 4 (clipmap)
// The octant credit is shadow-caster only: camera draws rasterize visible surfaces, not world coverage, so they must not
// inflate the clipmap mask. The claim only succeeds on an empty cell, so a Tier-3 G-buffer voxel is never overwritten by
// geometry behind it and no write introduces a direction or brightness bias. The bound RTV has RenderTargetWriteMask 0
// and only exists so D3D11 never rasterizes into a null render target; the four output-merger slots (RTV target 0 +
// u1..u3) stay inside D3D11's eight-slot limit.
//
// Only Tier-1 and Tier-3 writes exist in M1; Tier-2 mesh albedo is deliberately absent.

#include "wrv_common.hlsli"

RWTexture3D<uint> g_wrv_albedo_tier : register(u1);
RWTexture3D<uint> g_wrv_normal : register(u2);
RWByteAddressBuffer g_wrv_voxel_octants : register(u3);

struct WrvVoxelOutput
{
  float4 position : SV_Position;
  nointerpolation float4 plane : TEXCOORD0;  // x cascade, y axis, z slice, w face sign
  nointerpolation float4 world : TEXCOORD1;  // xyz triangle centroid in world space, w = shadow caster flag
};

void main(WrvVoxelOutput input, out float4 dummy : SV_Target0)
{
  dummy = float4(0.0, 0.0, 0.0, 0.0);

  const uint3 grid = wrv_grid_dim.xyz;
  const uint cascade = (uint)input.plane.x;
  if (cascade >= wrv_grid_dim.w || any(grid == uint3(0, 0, 0))) return;

  const uint plane_size = WrvPlaneSize();
  const int2 pixel = (int2)floor(input.position.xy);
  if (pixel.x < 0 || pixel.y < 0 || pixel.x >= (int)plane_size || pixel.y >= (int)plane_size) return;
  const float2 uv = ((float2)pixel + 0.5) / (float)plane_size;

  const uint axis = (uint)input.plane.y;
  const int slice = (int)input.plane.z;
  int3 window;
  if (axis == 0u) {
    window = int3(slice, (int)(uv.y * (float)grid.y), (int)(uv.x * (float)grid.z));
  } else if (axis == 1u) {
    window = int3((int)(uv.x * (float)grid.x), slice, (int)(uv.y * (float)grid.z));
  } else {
    window = int3((int)(uv.x * (float)grid.x), (int)(uv.y * (float)grid.y), slice);
  }
  if (!WrvWindowInside(window)) return;

  const uint3 stacked = WrvStackedFromWindow(window, cascade);
  const float3 face_normal = float3(axis == 0u ? input.plane.w : 0.0, axis == 1u ? input.plane.w : 0.0,
                                    axis == 2u ? input.plane.w : 0.0);

  uint previous = 0u;
  InterlockedCompareExchange(g_wrv_albedo_tier[stacked], 0u, WrvPackAlbedoTierEmissive(0.5.xxx, 1u, 0.0), previous);
  if (previous == 0u) {
    g_wrv_normal[stacked] = (1u << 24) | WrvPackNormal24(face_normal);
  }

  if (input.world.w > 0.5f) {
    const uint octant = WrvAzimuthOctantBit(input.world.x - wrv_camera_pos.x, input.world.z - wrv_camera_pos.z);
    if (octant != 0u) {
      g_wrv_voxel_octants.InterlockedOr(0u, octant);
      g_wrv_voxel_octants.InterlockedOr(4u, octant);
    }
  }
}
