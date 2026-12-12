// wrv_refl_cache_reproject.cs_5_0.hlsl - WRV M3.18 reflection world-cache reprojection.
//
// The cache stores absolute world positions, so a camera that moves leaves texels holding what it saw from the old centre.
// Projecting those positions into this frame's cube moves the history to the directions the new camera sees them from, so
// the panorama is one consistent view instead of a patchwork of older ones and the capture's refinement follows one depth
// field. One thread per old texel:
//   WRV_REFL_CACHE_REPROJECT_KEY: InterlockedMin this texel's target texel with asuint(distance from the camera), so the
//   nearest surface along each new direction wins when several old texels project onto it.
//   Otherwise: where this texel's target holds its own distance as the key, copy the old colour and position there.
//   A texel no old texel projects onto keeps its own colour and position, which stays valid because every texel stores
//   its absolute world position and the lookup matches on that position.
//
// Inputs: t0 previous colour (Texture2DArray), t1 previous position (Texture2DArray), t2 the key array (resolve only), b0
// cb_scene (viewInv_g c4). The backend clears the key array and the target set before the resolve, so a target texel
// whose old content was invalid and that received no winner stays invalid.
// Outputs: u0 the R32_UINT key array in the key variant; u0 colour, u1 position (Texture2DArray<float4>) otherwise.

#include "wrv_reflection_common.hlsli"

Texture2DArray<float4> g_prev_color : register(t0);
Texture2DArray<float4> g_prev_position : register(t1);

#ifdef WRV_REFL_CACHE_REPROJECT_KEY
// The key pass has no colour or position writer: u0 is the key array it builds, so u1 is not declared.
RWTexture2DArray<uint> g_out_key : register(u0);
#else
Texture2DArray<uint> g_key : register(t2);
RWTexture2DArray<float4> g_out_color : register(u0);
RWTexture2DArray<float4> g_out_position : register(u1);
#endif

cbuffer cb_scene : register(b0)
{
  float4x4 viewInv_g : packoffset(c4);
};

[numthreads(8, 8, 1)]
void main(uint3 tid : SV_DispatchThreadID)
{
  uint size_x = 0u;
  uint size_y = 0u;
  uint slices = 0u;
  g_prev_position.GetDimensions(size_x, size_y, slices);
  const uint face = tid.z;
  if (size_x == 0u || size_y == 0u || tid.x >= size_x || tid.y >= size_y || face >= 6u) return;

  const uint3 coord = uint3(tid.x, tid.y, face);
  const float4 position = g_prev_position.Load(int4((int3)coord, 0));
  if (position.w <= 0.0) return;

#ifndef WRV_REFL_CACHE_REPROJECT_KEY
  // No old texel projected here, so keep this texel's own colour and position instead of leaving the cleared slot.
  if (g_key.Load(int4((int3)coord, 0)).x == 0xFFFFFFFFu)
  {
    g_out_color[coord] = g_prev_color.Load(int4((int3)coord, 0));
    g_out_position[coord] = position;
  }
#endif

  const float3 camera = float3(viewInv_g._m30, viewInv_g._m31, viewInv_g._m32);
  const float3 delta = position.xyz - camera;
  const float distance_from_camera = length(delta);
  if (!(distance_from_camera > 1e-6) || !all(isfinite(delta))) return;

  uint target_face = 0u;
  uint2 target_texel = 0u;
  WrvCubeDirectionToTexel(delta / distance_from_camera, size_x, target_face, target_texel);
  const uint3 target = uint3(target_texel, target_face);

#ifdef WRV_REFL_CACHE_REPROJECT_KEY
  InterlockedMin(g_out_key[target], asuint(distance_from_camera));
#else
  if (asuint(distance_from_camera) != g_key.Load(int4((int3)target, 0)).x) return;
  g_out_color[target] = g_prev_color.Load(int4((int3)coord, 0));
  g_out_position[target] = position;
#endif
}
