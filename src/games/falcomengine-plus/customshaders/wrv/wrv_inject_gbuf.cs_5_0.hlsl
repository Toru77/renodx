// WRV Tier-3 G-buffer injection.
//
// One thread per radiance texel (half the internal depth resolution, the same grid wrv_radiance.cs_5_0.hlsl writes).
// Each thread maps its texel to the centre of its 2x2 full-resolution block and injects that surface into every toroidal
// cascade that contains it:
//   u0 g_wrv_albedo_tier : WrvPackAlbedoTierEmissive(albedo, 3, radiance.a)
//   u1 g_wrv_normal      : (3 << 24) | encoded normal
//   u2..u7 g_wrv_faces   : this frame's screen radiance with the surface's per-face coverage
// Both tier words are plain stores: a Tier-3 voxel is the freshest visible surface. Writing the face coverage here makes
// a fresh Tier-3 voxel fully opaque on frame 0 instead of waiting for relight to reach its slice. The octant mask (u3 of
// the voxelizer) is deliberately not touched here: it proves off-screen voxel coverage and must not be contaminated by
// the visible G-buffer.
//
// M3.10: a voxel covers many radiance texels, so without a winner every visible voxel is a last-writer-wins race whose
// writer, radiance, normal and face coverage change every frame. wrv_inject_key.cs_5_0.hlsl runs first (WRV_INJECT_KEY)
// and InterlockedMins one key per covered voxel; this pass then writes a voxel only where the stored key is its own, so
// exactly one near-centre texel owns it. wrv_pass_flags.x is that key test's gate: when the key pass or its volume is
// unavailable the flag is 0, the voxels are not read and inject keeps working.
//
// wrv_inject_gbuf_blend.cs_5_0.hlsl compiles this file with WRV_VOXEL_BLEND: the direct face store lerps into the texel
// already in the volume (wrv_trace_state.z carries the weight) for a voxel that was Tier 3 before this write.
//
// Dynamic character pixels are excluded. They are lit by the game's toon path with their own ambient and rim terms, so
// injecting them leaves character-shaped ghosts in the volume after the character moves away.
//
// Inputs: t0 depth, t1 mrt0, t2 colorTexture, t3 g_wrv_radiance, t4 the inject key volume, b0 cb_scene, b11 WrvClipmap,
// b12 WrvPass (flags.x inject key gate, flags.y = depth inverted, flags.z = profile: 0 Sora 1st, 1 Sora 2nd, 2 Kai).

#include "../../include/mrt_normal.hlsli"
#include "wrv_common.hlsli"

Texture2D<float> g_depth : register(t0);
Texture2D<uint4> g_mrt0 : register(t1);
Texture2D<float4> g_color : register(t2);
Texture2D<float4> g_wrv_radiance : register(t3);

#ifdef WRV_INJECT_KEY
// The key pass has no radiance writer: u0 is the R32_UINT key volume it builds, so u1..u7 are not declared.
RWTexture3D<uint> g_inject_key : register(u0);
#else
RWTexture3D<uint> g_wrv_albedo_tier : register(u0);
RWTexture3D<uint> g_wrv_normal : register(u1);
RWTexture3D<float4> g_wrv_faces[6] : register(u2);
Texture3D<uint> g_inject_key : register(t4);
#endif

cbuffer cb_scene : register(b0)
{
  float4x4 viewProjInv_g : packoffset(c20);
};

// M3.10: picks the winner among the radiance texels covering one cascade's voxel. `d` is this texel's distance from the
// voxel centre in voxel units, so the smallest key is the texel nearest the centre; the texel index breaks ties, which
// makes the winner deterministic for a given camera and surface.
uint WrvInjectKey(float3 world, uint cascade, uint2 p)
{
  const float3 voxel_size = wrv_cascade_voxel_size[cascade].xyz;
  const float3 centre = (floor(world / voxel_size) + 0.5) * voxel_size;
  const float d = saturate(length((world - centre) / voxel_size) / 0.8660254);
  return ((uint)(d * 1048575.0) << 12) | ((p.x * 7u + p.y * 13u) & 0xFFFu);
}

[numthreads(8, 8, 1)]
void main(uint2 p : SV_DispatchThreadID)
{
  uint radiance_w = 0u;
  uint radiance_h = 0u;
  g_wrv_radiance.GetDimensions(radiance_w, radiance_h);
  if (radiance_w == 0u || radiance_h == 0u || p.x >= radiance_w || p.y >= radiance_h) return;
  const uint internal_w = wrv_internal_depth_w;
  const uint internal_h = wrv_internal_depth_h;
  if (internal_w == 0u || internal_h == 0u) return;
  if (wrv_grid_dim.w == 0u) return;

  const int2 pf = min(int2(p) * 2 + 1, int2(internal_w, internal_h) - 1);
  const float depth = g_depth.Load(int3(pf, 0)).x;
  const bool sky = (wrv_pass_flags.y != 0u) ? (depth <= 0.0f) : (depth >= 1.0f);
  if (sky) return;

  const uint4 mrt0 = g_mrt0.Load(int3(pf, 0));
  // Kai marks dynamic characters in mrt0.z bit 8; Sora keeps the rigid flag in mrt0.w (bit 3 set, bit 0 clear) and the
  // skin/cloth material bits at bits 0 and 6. Both are the same tests the lighting shaders use.
  const bool dynamic_character = wrv_pass_flags.z >= 2u
      ? (mrt0.z & 0x100u) != 0u
      : ((mrt0.w & 8u) == 0u || (mrt0.w & 1u) != 0u || (mrt0.w & 64u) != 0u);
  if (dynamic_character) return;
  // WRV Foliage Exclusion: the same marked leaf texels the AO receiver test skips must not become volume surfaces either,
  // otherwise a wind-animated leaf keeps a stale Tier-3 voxel that AO and bounce read as an occluder.
  if (wrv_pass_flags.w != 0u && FalcomFoliageMarkedTexel(mrt0, wrv_pass_flags.z >= 2u)) return;

  const float2 uv = (float2(pf) + 0.5) / float2(internal_w, internal_h);
  const float3 n = DecodeFalcomMrtNormalAsGame(mrt0.xy);
  const float3 albedo = g_color.Load(int3(pf, 0)).rgb;

  const float4 world_h = mul(float4(uv.x * 2.0f - 1.0f, 1.0f - uv.y * 2.0f, depth, 1.0f), viewProjInv_g);
  if (abs(world_h.w) <= 1e-6) return;
  const float3 world = world_h.xyz / world_h.w;

  const float4 rad_e = g_wrv_radiance.Load(int3(p, 0));

  const uint packed_albedo = WrvPackAlbedoTierEmissive(albedo, 3u, rad_e.a);
  const uint packed_normal = (3u << 24) | WrvPackNormal24(n);

#ifdef WRV_VOXEL_BLEND
  const float voxel_blend = saturate(asfloat(wrv_trace_state.z));
#endif
  const uint cascade_count = wrv_grid_dim.w;
  for (uint cascade = 0u; cascade < cascade_count; ++cascade) {
    const int3 window = WrvWindowVoxel(world, cascade);
    if (!WrvWindowInside(window)) continue;
    const uint3 stacked = WrvStackedFromWindow(window, cascade);
    const uint key = WrvInjectKey(world, cascade, p);
#ifdef WRV_INJECT_KEY
    InterlockedMin(g_inject_key[stacked], key);
#else
    // Only the texel whose key won this voxel writes it, so the face value no longer depends on the last writer.
    if (wrv_pass_flags.x != 0u && g_inject_key[stacked] != key) continue;
#ifdef WRV_VOXEL_BLEND
    const uint previous_tier = WrvTier(g_wrv_albedo_tier[stacked]);
#endif
    g_wrv_albedo_tier[stacked] = packed_albedo;
    g_wrv_normal[stacked] = packed_normal;
    [unroll]
    for (uint face = 0u; face < 6u; ++face) {
      const float face_opacity = WrvFaceOpacity(face, n);
      float4 face_value = face_opacity > 1e-4
          ? float4(WrvClampFp16(rad_e.rgb), face_opacity)
          : float4(0.0, 0.0, 0.0, 0.0);
#ifdef WRV_VOXEL_BLEND
      // A voxel that was already Tier 3 takes a fraction of this write, so a changing winner cannot pop the volume.
      if (previous_tier == 3u) {
        const float4 previous_face = g_wrv_faces[face][stacked];
        if (previous_face.a > 1e-4f) {
          face_value = lerp(previous_face, face_value, voxel_blend);
        }
      }
#endif
      g_wrv_faces[face][stacked] = face_value;
    }
#endif
  }
}
