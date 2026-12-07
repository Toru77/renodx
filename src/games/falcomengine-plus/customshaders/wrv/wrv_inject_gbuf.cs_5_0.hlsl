// WRV Tier-3 G-buffer injection.
//
// One thread per internal-resolution G-buffer pixel (depth_w x depth_h). The world position is reconstructed through
// cb_scene.viewProjInv_g with the game's depth polarity, the normal from mrt0 and the albedo from colorTexture. Each live
// pixel is injected as the highest-priority source into every toroidal cascade:
//   u0 g_wrv_albedo_tier : InterlockedMax (3 << 24) | albedo8
//   u1 g_wrv_normal      : InterlockedMax (3 << 24) | encoded normal
//   u2..u7 g_wrv_faces   : this frame's screen radiance, directionally weighted by the surface normal
// The octant mask (u3 of the voxelizer) is deliberately not touched here: it proves off-screen voxel coverage and must
// not be contaminated by the visible G-buffer. Tier-1 neutral geometry and this Tier-3 path are the only sources in M1.

#include "../../include/mrt_normal.hlsli"
#include "wrv_common.hlsli"

Texture2D<float> g_depth : register(t0);
Texture2D<uint4> g_mrt0 : register(t1);
Texture2D<float4> g_color : register(t2);
Texture2D<float4> g_wrv_radiance : register(t3);

RWTexture3D<uint> g_wrv_albedo_tier : register(u0);
RWTexture3D<uint> g_wrv_normal : register(u1);
RWTexture3D<uint> g_wrv_faces[6] : register(u2);

cbuffer cb_scene : register(b0)
{
  float4x4 viewProjInv_g : packoffset(c20);
};

[numthreads(8, 8, 1)]
void main(uint2 p : SV_DispatchThreadID)
{
  const uint internal_w = wrv_internal_depth_w;
  const uint internal_h = wrv_internal_depth_h;
  if (internal_w == 0u || internal_h == 0u || p.x >= internal_w || p.y >= internal_h) return;
  if (wrv_grid_dim.w == 0u) return;

  const float depth = g_depth.Load(int3(p, 0)).x;
  const bool sky = (wrv_pass_flags.y != 0u) ? (depth <= 0.0f) : (depth >= 1.0f);
  if (sky) return;

  const float2 uv = (float2(p) + 0.5) / float2(internal_w, internal_h);
  const uint4 mrt0 = g_mrt0.Load(int3(p, 0));
  const float3 n = DecodeFalcomMrtNormalAsGame(mrt0.xy);
  const float3 albedo = g_color.Load(int3(p, 0)).rgb;

  const float4 world_h = mul(float4(uv.x * 2.0f - 1.0f, 1.0f - uv.y * 2.0f, depth, 1.0f), viewProjInv_g);
  if (abs(world_h.w) <= 1e-6) return;
  const float3 world = world_h.xyz / world_h.w;

  uint rw, rh;
  g_wrv_radiance.GetDimensions(rw, rh);
  const float3 radiance = g_wrv_radiance.Load(int3(min(int2(uv * float2(rw, rh)), int2(rw, rh) - 1), 0)).rgb;

  const uint packed_albedo = (3u << 24) | WrvPackRgb8(albedo);
  const uint packed_normal = (3u << 24) | WrvPackNormal24(n);

  const uint cascade_count = wrv_grid_dim.w;
  for (uint cascade = 0u; cascade < cascade_count; ++cascade) {
    const int3 window = WrvWindowVoxel(world, cascade);
    if (!WrvWindowInside(window)) continue;
    const uint3 stacked = WrvStackedFromWindow(window, cascade);
    InterlockedMax(g_wrv_albedo_tier[stacked], packed_albedo);
    InterlockedMax(g_wrv_normal[stacked], packed_normal);
    [unroll]
    for (uint face = 0u; face < 6u; ++face) {
      g_wrv_faces[face][stacked] = WrvPackR11G11B10(radiance * WrvFaceWeight(face, n));
    }
  }
}
