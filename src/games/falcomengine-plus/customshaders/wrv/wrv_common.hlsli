// WRV common HLSL: the b11/b12 constant layout, toroidal voxel addressing, the packed R11G11B10 radiance encoding,
// the 8-bit octant helper and the 6-face directional lookup shared by every WRV pass.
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
  int4 wrv_cascade_origin[4];       // c0..c3: integer voxel origin per cascade
  float4 wrv_cascade_voxel_size[4]; // c4..c7: meters per voxel
  uint4 wrv_grid_dim;               // c8: xyz cell counts, w cascade_count
  uint wrv_frame_index;             // c9
  uint wrv_lamp_count;
  uint wrv_voxel_octants_mask;
  uint wrv_frame_state_pad;
  float4 wrv_camera_pos;            // c10: xyz camera, w bounce_gain
  uint wrv_internal_depth_w;        // c11
  uint wrv_internal_depth_h;
  uint2 wrv_internal_depth_pad;
  float4 wrv_sun_dir;               // c12: xyz direction toward the sun
  float4 wrv_sun_color;             // c13: rgb sun colour
};

cbuffer WrvPass : register(b12)
{
  uint4 wrv_pass_state;       // x cascade, y slice_start, z slice_count, w face
  int4 wrv_pass_clear_min;    // xyz unwrapped local voxel min
  int4 wrv_pass_clear_extent; // xyz voxels to clear
  uint4 wrv_pass_flags;       // x debug_view, y depth_inverted, z mip_level, w plane_size
};

// Previous-frame face radiance, one stacked Texture3D per face: +X, -X, +Y, -Y, +Z, -Z. Bound t10..t15 by the passes
// that use the directional lookup; every other WRV pass leaves the array unused and the compiler strips it.
Texture3D<uint> g_wrv_face_radiance[6] : register(t10);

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

// R11G11B10_FLOAT split, canonical DXGI_FORMAT_R11G11B10_FLOAT layout: every channel is an unsigned float with a 5-bit
// exponent biased by 15 (0 = zero, 31 = inf/NaN) and no sign bit.
//   R = mantissa6 | (exponent5 << 6)            bits 0..10
//   G = (mantissa6 << 11) | (exponent5 << 17)   bits 11..21
//   B = (mantissa5 << 22) | (exponent5 << 27)   bits 22..31
// exponent = floor(log2(value)); the mantissa is 6 bits for R/G and 5 bits for B.
// Round-trip reference: 0.5 -> 0.5, 1.0 -> 1.0, 10.0 -> 10.0 (see WrvPackR11G11B10 test values below).
inline uint WrvEncodeFloatPart(float value, uint mantissa_bits)
{
  if (!(value > 0.0f) || !isfinite(value)) return 0u;
  int frexp_exponent = 0;
  // frexp returns value = m * 2^e with m in [0.5, 1), so floor(log2(value)) is e - 1 and m * 2 is in [1, 2).
  const float frexp_mantissa = frexp(value, frexp_exponent);
  const int exponent = frexp_exponent - 1;
  // Underflow to zero and saturate to the largest finite field instead of moving into exponent 0 (zero) or 31 (inf).
  if (exponent < -14) return 0u;
  const uint mantissa_max = 1u << mantissa_bits;
  uint field = (uint)(exponent + 15);
  uint bits = (uint)round((frexp_mantissa * 2.0f - 1.0f) * (float)mantissa_max);
  if (bits >= mantissa_max) {
    bits = 0u;
    field += 1u;
  }
  if (field >= 31u) {
    field = 30u;
    bits = mantissa_max - 1u;
  }
  return (field << mantissa_bits) | bits;
}

inline float WrvDecodeFloatPart(uint bits, uint mantissa_bits)
{
  const uint field = bits >> mantissa_bits;
  if (field == 0u) return 0.0f;
  const uint mantissa = bits & ((1u << mantissa_bits) - 1u);
  return ldexp(1.0f + (float)mantissa * (1.0f / (float)(1u << mantissa_bits)), (int)field - 15);
}

inline uint WrvPackR11G11B10(float3 color)
{
  return WrvEncodeFloatPart(color.r, 6u) | (WrvEncodeFloatPart(color.g, 6u) << 11u)
       | (WrvEncodeFloatPart(color.b, 5u) << 22u);
}

inline float3 WrvUnpackR11G11B10(uint packed)
{
  return float3(WrvDecodeFloatPart(packed & 0x7FFu, 6u), WrvDecodeFloatPart((packed >> 11u) & 0x7FFu, 6u),
                WrvDecodeFloatPart(packed >> 22u, 5u));
}

// Weight of one directional face for a direction; the six weights sum to one for a unit direction.
inline float WrvFaceWeight(uint face, float3 direction)
{
  const uint axis = face >> 1u;
  const float sign = (face & 1u) == 0u ? 1.0 : -1.0;
  const float weight = max(0.0, direction[axis] * sign);
  return weight * weight;
}

// Directional lookup weighted by dir^2 over the six stacked face textures bound at t10..t15.
inline float3 WrvDirectionalRadiance(uint3 stacked, float3 direction)
{
  const float3 dir = normalize(direction);
  float3 radiance = 0.0;
  [unroll]
  for (uint face = 0u; face < 6u; ++face) {
    const float weight = WrvFaceWeight(face, dir);
    if (weight > 0.0) {
      radiance += weight * WrvUnpackR11G11B10(g_wrv_face_radiance[face].Load(
          int4((int)stacked.x, (int)stacked.y, (int)stacked.z, 0)));
    }
  }
  return radiance;
}

#endif  // WRV_COMMON_HLSLI
