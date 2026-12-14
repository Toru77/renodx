// WRV common HLSL: the b11/b12 constant layout, toroidal voxel addressing, the RGBA16F face radiance layout with its
// per-face coverage, the 8-bit octant helper and the 6-face directional lookup shared by every WRV pass.
//
// CPU mirrors of both cbuffers live in wrv_types.hpp (WrvClipmapCb / WrvPassCb); keep them in lockstep.
// Voxel storage is a Z-stacked RWTexture3D<uint> with tier in bits 24..25, emissive in bits 26..31 and colour in bits
// 0..23: the voxelizer claims an empty cell with InterlockedCompareExchange so the first writer (Tier-1 neutral geometry
// or Tier-3 G-buffer injection) owns it outright, and no tier can erase a brighter neighbour.

#ifndef WRV_COMMON_HLSLI
#define WRV_COMMON_HLSLI

// Kept in lockstep with wrv_types.hpp (kWrvAnisoMipCount / kWrvAnisoMipDivisor).
static const uint WRV_ANISO_MIP_COUNT = 3u;
static const uint WRV_ANISO_MIP_DIVISOR = 4u;
// log2(WRV_ANISO_MIP_DIVISOR): the coarse bounce copy is mip 2, so a local voxel shifts by this to reach it.
static const uint WRV_ANISO_MIP_DIVISOR_LOG = 2u;

// The game's DeferredParam (144 bytes), shared by the sender radiance and the reflection guide. Named fields are the
// ones those passes read: roughness and flag sit in the last row, emissive in head[0].w and dynamicLightIntensity in
// mid.w (byte 76).
struct WrvDeferredParam
{
  float4 head[4];
  float4 mid;
  float4 tail[4];
};

// Mirrors WrvCachedLamp in wrv_types.hpp (64 bytes). The lamp is the game's LightParam reduced to what relight needs:
// pos_radius.xyz/r, color_attenuation.rgb/attenuation, spot_dir_angle.xyz/spot_angle_inv, params.attenuation_angle,
// params.radius_inv, params.translucency, params.flags (bit 0 = is_spot).
struct WrvCachedLamp
{
  float4 pos_radius;
  float4 color_attenuation;
  float4 spot_dir_angle;
  float4 params;
};

cbuffer WrvClipmap : register(b11)
{
  int4 wrv_cascade_origin[8];       // c0..c7: integer voxel origin per cascade
  float4 wrv_cascade_voxel_size[8]; // c8..c15: meters per voxel
  uint4 wrv_grid_dim;               // c16: xyz cell counts, w cascade_count
  uint wrv_frame_index;             // c17
  uint wrv_lamp_count;
  uint wrv_voxel_octants_mask;
  float wrv_cascade_blend_width;    // c17.w: cascade blend shell in voxels
  float4 wrv_camera_pos;            // c18: xyz camera, w bounce_gain
  uint wrv_internal_depth_w;        // c19
  uint wrv_internal_depth_h;
  float2 wrv_sun_shadow;            // c19.zw: x steps, y step in voxels
  float4 wrv_sun_dir;               // c20: xyz direction toward the sun
  float4 wrv_sun_color;             // c21: rgb sun colour
  float4 wrv_relight_scale;         // c22: x sun, y lamp, z emissive bounce scale, w shadow fill scale
};

cbuffer WrvPass : register(b12)
{
  uint4 wrv_pass_state;       // x cascade, y slice_start, z slice_count, w face; floor probe: x mode, y floor slot
  int4 wrv_pass_clear_min;    // xyz unwrapped local voxel min
  int4 wrv_pass_clear_extent; // xyz voxels to clear
  uint4 wrv_pass_flags;       // x debug_view/key gate, y depth_inverted, z mip_level/profile, w plane_size/foliage gate
  uint4 wrv_trace_state;      // cone pass: x trace divisor, y foliage exclusion (0/1); inject/relight blend: z weight
                              // (float bits); world cache write: z response (float bits), w bit 0 mrt0 available
  float4 wrv_ao_params;       // cone pass: x radius (m), y falloff power, z foliage value, w cone aperture scale;
                              // floor probe: xyz camera position
  float4 wrv_micro_params;    // cone pass: x detail strength, y detail radius (m), z detail slices, w steps per side
};

// Previous-frame face radiance, one stacked Texture3D per face: +X, -X, +Y, -Y, +Z, -Z. Each texel is un-premultiplied
// radiance in .rgb and the face's directional coverage in .a, so a lookup can weight colour by coverage without thinning
// it. Bound t10..t15 by the passes that use the directional lookup; every other WRV pass leaves the array unused and the
// compiler strips it.
Texture3D<float4> g_wrv_face_radiance[6] : register(t10);

inline uint WrvGridX() { return wrv_grid_dim.x; }
inline uint WrvGridY() { return wrv_grid_dim.y; }
inline uint WrvGridZ() { return wrv_grid_dim.z; }
inline uint WrvPlaneSize() { return max(wrv_grid_dim.x, wrv_grid_dim.z); }

// Positive modulo: HLSL % keeps the sign of the dividend.
inline int WrvWrapInt(int value, uint count)
{
  const int n = (int)count;
  int r = (int)fmod((float)value, (float)n);
  return r < 0 ? r + n : r;
}

// World meters to the toroidal storage cell for one cascade. Storage is world-anchored modulo the grid, so the same
// world voxel always lives at the same address no matter how the camera-centered window slides; only the newly exposed
// window band shares its cells with the band that just left, which is what the slab clear resets.
inline int3 WrvLocalVoxel(float3 world, uint cascade)
{
  const int3 world_voxel = (int3)floor(world / wrv_cascade_voxel_size[cascade].xyz);
  return int3(WrvWrapInt(world_voxel.x, wrv_grid_dim.x), WrvWrapInt(world_voxel.y, wrv_grid_dim.y),
              WrvWrapInt(world_voxel.z, wrv_grid_dim.z));
}

// Camera-centered window coordinates: the only coordinate space in which the clipmap has a front and a back. The window
// starts at cascade_origin and spans grid voxels; a world voxel outside it is not represented this frame.
inline int3 WrvWindowVoxel(float3 world, uint cascade)
{
  return (int3)floor(world / wrv_cascade_voxel_size[cascade].xyz) - wrv_cascade_origin[cascade].xyz;
}

inline bool WrvWindowInside(int3 window)
{
  return all(window >= int3(0, 0, 0))
      && window.x < (int)wrv_grid_dim.x && window.y < (int)wrv_grid_dim.y && window.z < (int)wrv_grid_dim.z;
}

// First cascade whose camera-centered window contains the world position. Cascades are ordered smallest to largest, so
// the returned index is the finest representation of that point; false means no cascade covers it at all.
inline bool WrvSelectCascade(float3 world, out uint cascade, out int3 window)
{
  const uint cascade_count = max(1u, wrv_grid_dim.w);
  for (uint index = 0u; index < cascade_count; ++index) {
    const int3 candidate = WrvWindowVoxel(world, index);
    if (!WrvWindowInside(candidate)) continue;
    cascade = index;
    window = candidate;
    return true;
  }
  cascade = 0u;
  window = int3(0, 0, 0);
  return false;
}

inline int3 WrvWrapLocal(int3 local)
{
  return int3(WrvWrapInt(local.x, wrv_grid_dim.x), WrvWrapInt(local.y, wrv_grid_dim.y),
              WrvWrapInt(local.z, wrv_grid_dim.z));
}

// Z-stacked storage address: cascade c occupies z in [c * grid_z, (c + 1) * grid_z).
inline uint3 WrvStacked(int3 local, uint cascade)
{
  return uint3(local.x, local.y, local.z + (int)cascade * (int)wrv_grid_dim.z);
}

// Window coordinate to storage address. Adding the cascade origin is exact because origins are snapped to multiples of
// four voxels and every mip level divides by two.
inline uint3 WrvStackedFromWindow(int3 window, uint cascade)
{
  const int3 origin = wrv_cascade_origin[cascade].xyz;
  return WrvStacked(int3(WrvWrapInt(origin.x + window.x, wrv_grid_dim.x),
                         WrvWrapInt(origin.y + window.y, wrv_grid_dim.y),
                         WrvWrapInt(origin.z + window.z, wrv_grid_dim.z)),
                    cascade);
}

inline bool WrvLocalInside(int3 local)
{
  return all(local >= int3(0, 0, 0))
      && local.x < (int)wrv_grid_dim.x && local.y < (int)wrv_grid_dim.y && local.z < (int)wrv_grid_dim.z;
}

// Horizontal octant around the camera, 45 degrees per sector. Matches internal::AzimuthOctantBit in wrv_report.hpp.
inline uint WrvAzimuthOctantBit(float x, float z)
{
  if (!isfinite(x) || !isfinite(z)) return 0u;
  const float turns = atan2(x, z) * (1.0 / 6.28318530717958647692) + 0.5;
  return 1u << ((uint)(turns * 8.0) % 8u);
}

inline uint WrvPackRgb8(float3 color)
{
  const uint3 value = (uint3)round(saturate(color) * 255.0);
  return (value.x << 16) | (value.y << 8) | value.z;
}

inline float3 WrvUnpackRgb8(uint packed)
{
  return float3((packed >> 16) & 255u, (packed >> 8) & 255u, packed & 255u) * (1.0 / 255.0);
}

// Unit normal as three signed bytes (n * 0.5 + 0.5).
inline uint WrvPackNormal24(float3 normal)
{
  const uint3 value = (uint3)round(saturate(normalize(normal) * 0.5 + 0.5) * 255.0);
  return (value.x << 16) | (value.y << 8) | value.z;
}

inline float3 WrvUnpackNormal24(uint packed)
{
  return normalize(WrvUnpackRgb8(packed) * 2.0 - 1.0);
}

inline uint WrvTier(uint packed) { return (packed >> 24u) & 3u; }
inline uint WrvPackedAlbedo(uint packed) { return packed & 0x00FFFFFFu; }

// Bits 24..25 select the source tier (0 empty, 1 Tier-1 neutral geometry, 3 Tier-3 G-buffer injection) and bits 26..31
// carry the material's emissive factor as 0..63. Only the claim path may write the whole word.
inline uint WrvPackAlbedoTierEmissive(float3 color, uint tier, float emissive)
{
  return ((uint)round(saturate(emissive) * 63.0) << 26u) | ((tier & 3u) << 24u) | WrvPackRgb8(color);
}

inline float WrvEmissive(uint packed) { return (float)((packed >> 26u) & 63u) * (1.0 / 63.0); }

// Weight of one directional face for a direction; the six weights sum to one for a unit direction.
inline float WrvFaceWeight(uint face, float3 direction)
{
  const uint axis = face >> 1u;
  const float sign = (face & 1u) == 0u ? 1.0 : -1.0;
  const float weight = max(0.0, direction[axis] * sign);
  return weight * weight;
}

// How much of the surface's own directional energy faces `face`: a surface only emits along the hemisphere its normal
// points at, so the -X face of a +X wall carries no coverage even though its radiance is valid.
inline float WrvFaceOpacity(uint face, float3 normal)
{
  const float sign = (face & 1u) == 0u ? 1.0 : -1.0;
  return max(0.0, normal[face >> 1u] * sign);
}

// RGBA16F has no inf/NaN representation for the writer's purposes; a non-finite component becomes zero and the rest is
// clamped to the format's finite range so a broken lamp or emissive value cannot poison the whole mip chain.
inline float3 WrvClampFp16(float3 color)
{
  const float3 finite = float3(isfinite(color.x) ? color.x : 0.0, isfinite(color.y) ? color.y : 0.0,
                               isfinite(color.z) ? color.z : 0.0);
  return clamp(finite, 0.0, 65000.0.xxx);
}

// Directional lookup weighted by dir^2 over the six stacked face textures bound at t10..t15. Colour is coverage-normalised
// so a face that only partly faces the query direction keeps its full radiance, and .a returns the projected coverage the
// caller needs for cone and bounce attenuation.
inline float4 WrvDirectionalSample(uint3 stacked, float3 dir, uint mip)
{
  const float3 direction = normalize(dir);
  const int4 address = int4((int)stacked.x, (int)stacked.y, (int)stacked.z, (int)mip);
  float3 numerator = 0.0;
  float denominator = 0.0;
  [unroll]
  for (uint face = 0u; face < 6u; ++face) {
    const float weight = WrvFaceWeight(face, direction);
    const float4 sample = g_wrv_face_radiance[face].Load(address);
    const float coverage = saturate(sample.a);
    numerator += weight * coverage * sample.rgb;
    denominator += weight * coverage;
  }
  return float4(denominator > 1e-4 ? numerator / denominator : float3(0.0, 0.0, 0.0), saturate(denominator));
}

inline float3 WrvDirectionalRadiance(uint3 stacked, float3 dir)
{
  return WrvDirectionalSample(stacked, dir, 0u).rgb;
}

// ---------------------------------------------------------------- M2.1 anisotropic trilinear cone lookup

// Positive wrap of a continuous coordinate into [0, extent): toroidal storage has no border on any axis.
inline float WrvWrapFloat(float value, float extent)
{
  return value - floor(value / extent) * extent;
}

// One face at one mip, hardware-bilinear in XY and exact in Z: the sample sits on a slice centre, so the volume filter's
// Z weight is zero and the toroidal Z blend stays manual. AddressW = CLAMP keeps that centre sample from bleeding into a
// neighbouring cascade's stack slice; AddressU/V = WRAP interpolates across the toroidal seam correctly.
inline float4 WrvSampleFaceXY(uint face, float3 uvw, float mip_level, SamplerState samp)
{
  switch (face) {
    case 0u: return g_wrv_face_radiance[0].SampleLevel(samp, uvw, mip_level);
    case 1u: return g_wrv_face_radiance[1].SampleLevel(samp, uvw, mip_level);
    case 2u: return g_wrv_face_radiance[2].SampleLevel(samp, uvw, mip_level);
    case 3u: return g_wrv_face_radiance[3].SampleLevel(samp, uvw, mip_level);
    case 4u: return g_wrv_face_radiance[4].SampleLevel(samp, uvw, mip_level);
    default: return g_wrv_face_radiance[5].SampleLevel(samp, uvw, mip_level);
  }
}

// Six-face directional lookup at one mip: hardware bilinear in XY, manual toroidal two-slice Z lerp, weighted by dir^2.
// Colour is coverage normalised so a face that only partly faces the query keeps its full radiance; .a is the projected
// coverage the cone march needs for its per-step opacity.
inline float4 WrvDirectionalFacesTrilinear(float3 world_pos, uint cascade, float3 direction, uint mip, SamplerState samp)
{
  const uint clamped_mip = min(mip, WRV_ANISO_MIP_COUNT - 1u);
  const int3 mip_grid = max(int3(1, 1, 1), int3(wrv_grid_dim.xyz) >> clamped_mip);
  const uint mip_scale = 1u << clamped_mip;
  const float3 grid = (float3)wrv_grid_dim.xyz;
  // Continuous world position in mip-0 voxels, wrapped into the toroidal domain. The stored volume is world anchored modulo
  // the grid with no camera-origin subtraction, so the wrap has to use the same world coordinate.
  const float3 world_voxels = world_pos / max(wrv_cascade_voxel_size[cascade].xyz, 1e-4.xxx);
  const float3 wrapped = float3(WrvWrapFloat(world_voxels.x, grid.x), WrvWrapFloat(world_voxels.y, grid.y),
                                WrvWrapFloat(world_voxels.z, grid.z));
  const float3 q = wrapped / (float)mip_scale;
  // Positive modulo with unsigned arithmetic: every wrapped axis is already in [0, grid), so the mip-0 and mip-1 slices
  // wrap toroidally without a sign fixup. Z is shifted by the half-texel that puts the manual blend on the between-slice
  // position the hardware-bilinear XY sampling uses.
  const uint mip_z = (uint)max(mip_grid.z, 1);
  const float zf = WrvWrapFloat(q.z - 0.5, (float)mip_z);
  const uint z0 = (uint)floor(zf) % mip_z;
  const uint z1 = (z0 + 1u) % mip_z;
  const float fz = zf - floor(zf);
  const float2 uv2 = float2(q.x / (float)mip_grid.x, q.y / (float)mip_grid.y);
  // Per-cascade mip Z extent times the cascade count is the texture's mip depth (grid sizes are powers of two and every
  // cascade keeps the same per-cascade slice count).
  const float total_z = (float)(mip_z * max(1u, wrv_grid_dim.w));
  const float3 uv0 = float3(uv2, ((float)(z0 + cascade * mip_z) + 0.5) / total_z);
  const float3 uv1 = float3(uv2, ((float)(z1 + cascade * mip_z) + 0.5) / total_z);
  float3 numerator = 0.0;
  float denominator = 0.0;
  [unroll]
  for (uint axis = 0u; axis < 3u; ++axis) {
    const float weight = direction[axis] * direction[axis];
    if (weight <= 1e-8) continue;
    // A cone travelling +D sees the face whose stored radiance points the other way.
    const uint face = axis * 2u + (direction[axis] >= 0.0 ? 1u : 0u);
    const float4 sample = lerp(WrvSampleFaceXY(face, uv0, (float)clamped_mip, samp),
                               WrvSampleFaceXY(face, uv1, (float)clamped_mip, samp), fz);
    const float coverage = saturate(sample.a);
    numerator += weight * coverage * sample.rgb;
    denominator += weight * coverage;
  }
  return float4(denominator > 1e-4 ? numerator / denominator : float3(0.0, 0.0, 0.0), saturate(denominator));
}

// Anisotropic mip interpolation for one cascade: the footprint-selected mip and, when the fractional LOD is more than
// 0.05, the next one, blended linearly. Below that fraction the second mip costs four extra samples for a sub-5% change.
// `mip_blend` 0 replaces the pair with the single rounded footprint mip, which halves the face samples of a cone step.
inline float4 WrvSampleAnisoCascade(float3 world_pos, uint cascade, float3 direction, float lod, float mip_blend,
                                    SamplerState samp)
{
  if (mip_blend <= 0.0) {
    return WrvDirectionalFacesTrilinear(world_pos, cascade, direction, (uint)round(lod), samp);
  }
  const uint mip0 = (uint)floor(lod);
  const uint mip1 = min(mip0 + 1u, WRV_ANISO_MIP_COUNT - 1u);
  const float blend = frac(lod);
  const float4 sample = WrvDirectionalFacesTrilinear(world_pos, cascade, direction, mip0, samp);
  if (blend <= 0.05 || mip1 == mip0) return sample;
  return lerp(sample, WrvDirectionalFacesTrilinear(world_pos, cascade, direction, mip1, samp), blend);
}

// Distance from a window position to its cascade's array border, in voxels. The sampler blends toward the next coarser
// cascade over the outer 2..4 voxel shell, so both the resolved and the fallback path report this value.
inline float WrvWindowBorderVoxels(int3 candidate, int3 grid_max)
{
  return (float)min(min(candidate.x, min(candidate.y, candidate.z)),
                    min(grid_max.x - 1 - candidate.x,
                        min(grid_max.y - 1 - candidate.y, grid_max.z - 1 - candidate.z)));
}

// Finest cascade whose 2-voxel interior margin contains the point and whose resolution still resolves the cone
// footprint (voxel_size * 4 >= cone_diameter). Window containment is tracked independently of that resolution test: the
// last (coarsest) containing cascade is kept, so a cone wider than every cascade can resolve still marches inside the
// coarsest window instead of stopping a few metres out. `inside` is false only when the point is outside every window.
inline uint WrvSelectConeCascade(float3 world, float cone_diameter, out int3 window, out float border_voxels,
                                 out bool inside)
{
  const uint cascade_count = max(1u, wrv_grid_dim.w);
  const int3 grid_max = int3(wrv_grid_dim.xyz);
  const int3 interior_min = int3(2, 2, 2);
  const int3 interior_max = grid_max - 3;
  uint any_index = 0u;
  int3 any_window = int3(0, 0, 0);
  bool any_found = false;
  for (uint index = 0u; index < cascade_count; ++index) {
    const int3 candidate = WrvWindowVoxel(world, index);
    // Storage is wrapped; the window is not. A point outside the window has no voxel this frame even if it wraps into
    // the array, so only the window test decides containment.
    if (!WrvWindowInside(candidate)) continue;
    any_index = index;
    any_window = candidate;
    any_found = true;
    if (wrv_cascade_voxel_size[index].x * 4.0 < cone_diameter) continue;
    if (all(candidate >= interior_min) && all(candidate <= interior_max)) {
      window = candidate;
      border_voxels = WrvWindowBorderVoxels(candidate, grid_max);
      inside = true;
      return index;
    }
  }
  // Nothing resolves the footprint, but the point is still inside a cascade window; return the coarsest containing
  // cascade and keep marching instead of breaking the cone.
  inside = any_found;
  window = any_found ? any_window : int3(0, 0, 0);
  border_voxels = any_found ? WrvWindowBorderVoxels(any_window, grid_max) : 0.0;
  return any_index;
}

// Anisotropic six-face lookup for the WRV cone march. `world_pos` is the point along the cone, `ray_dir` the cone
// direction, `cone_diameter` its footprint in meters and `linear_clamp` the maximum cross-cascade blend (1 = the full
// 2..4 voxel shell fade, 0 = a hard cascade switch). `mip_blend` is the same switch for the mip pair: 1 samples the two
// footprint mips and lerps them, 0 takes the single rounded mip. Returns un-premultiplied radiance in .rgb and
// direction-weighted coverage in .a; `in_bounds` is false once the point has left every cascade. `out_cascade` is the
// cascade the finest sample was taken from, so the caller does not re-run the selection for its step size. The six faces
// are the t10..t15 globals, sampled with `samp` (linear XY, point Z, wrap XY, clamp Z).
inline float4 WrvSampleAnisoFaces(float3 world_pos, float3 ray_dir, float cone_diameter, float linear_clamp,
                                  SamplerState samp, out uint out_cascade, out bool in_bounds,
                                  float mip_blend = 1.0)
{
  out_cascade = 0u;
  in_bounds = false;
  const float3 direction = normalize(ray_dir);
  int3 window = int3(0, 0, 0);
  float border_voxels = 0.0;
  bool inside = false;
  const uint cascade = WrvSelectConeCascade(world_pos, cone_diameter, window, border_voxels, inside);
  if (!inside) return float4(0.0, 0.0, 0.0, 0.0);
  in_bounds = true;
  out_cascade = cascade;
  const float voxel = max(wrv_cascade_voxel_size[cascade].x, 1e-4);
  const float lod =
      clamp(log2(max(cone_diameter / voxel, 1.0)), 0.0, (float)(WRV_ANISO_MIP_COUNT - 1u));
  float4 sample = WrvSampleAnisoCascade(world_pos, cascade, direction, lod, mip_blend, samp);
  // A cone leaving the fine cascade's interior fades into the next coarser one over the outer shell, so an orbit does
  // not pop where the finest resolving cascade changes. The shell width is a Custom setting; 4 voxels keeps today's
  // (4 - border) * 0.5 ramp exactly.
  const float blend_width = clamp(wrv_cascade_blend_width, 1.0, 8.0);
  const float blend = min(saturate((blend_width - border_voxels) * (2.0 / blend_width)), saturate(linear_clamp));
  const uint coarser = cascade + 1u;
  if (blend > 0.0 && coarser < max(1u, wrv_grid_dim.w)) {
    const float coarser_voxel = max(wrv_cascade_voxel_size[coarser].x, 1e-4);
    const float coarser_lod = clamp(log2(max(cone_diameter / coarser_voxel, 1.0)), 0.0,
                                    (float)(WRV_ANISO_MIP_COUNT - 1u));
    sample = lerp(sample, WrvSampleAnisoCascade(world_pos, coarser, direction, coarser_lod, mip_blend, samp), blend);
  }
  return sample;
}

#endif  // WRV_COMMON_HLSLI
