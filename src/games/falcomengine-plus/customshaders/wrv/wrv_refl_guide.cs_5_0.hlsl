// wrv_refl_guide.cs_5_0.hlsl - WRV M3.1 reflection guide.
//
// One thread per full-resolution internal pixel. Decodes each game's G-buffer exactly as its lighting shader does,
// including that game's deferred-flag offset, and writes R8G8B8A8_UNORM: x = tuned roughness, y = site / 255 (0 none,
// 1 Path A cube, 2 crystal, 3 planar, 4 water), z = coverage after the Apply-to toggles and the rough fallback fade, w =
// the game's untouched mip fraction. Every later reflection pass reads only this guide, so the material flags are
// decoded in one place.
//
// Inputs: t0 mrt0, t1 mrt1, t2 mrt2 (Sora only), t3 depth, t4 deferredParams_g, b10 WrvReflection, b11 WrvClipmap,
// b12 WrvPass (flags.y = depth inverted). Output: u0 guide.

#include "wrv_common.hlsli"
#include "wrv_reflection_common.hlsli"

Texture2D<uint4> g_mrt0 : register(t0);
Texture2D<uint4> g_mrt1 : register(t1);
Texture2D<uint2> g_mrt2 : register(t2);
Texture2D<float4> g_depth : register(t3);
StructuredBuffer<WrvDeferredParam> g_deferred : register(t4);
RWTexture2D<float4> g_refl_guide : register(u0);

[numthreads(8, 8, 1)]
void main(uint2 p : SV_DispatchThreadID)
{
  if (p.x >= wrv_internal_depth_w || p.y >= wrv_internal_depth_h) return;

  const float depth = g_depth.Load(int3(p, 0)).x;
  const bool sky = (wrv_pass_flags.y != 0u) ? (depth <= 0.0f) : (depth >= 1.0f);
  if (sky) {
    g_refl_guide[p] = float4(0.0, 0.0, 0.0, 0.0);
    return;
  }

  const uint4 mrt0 = g_mrt0.Load(int3(p, 0));
  const uint4 mrt1 = g_mrt1.Load(int3(p, 0));
  const bool is_kai = refl_flags.x > 1.5f;
  uint material_index;
  uint flag;
  float pixel_scale;
  bool character;
  if (is_kai) {
    // games/kai/lighting/lighting_0x430ED091: material is mrt1.x (line 1044), the roughness scale is
    // ((mrt1.y >> 8) & 255) / 255 (r4.z, lines 1036-1039), and the character bit is mrt0.z bit 8 (line 442).
    material_index = min(0x4E1Fu, mrt1.x);
    pixel_scale = (float)((mrt1.y >> 8u) & 255u) / 255.0f;
    character = ((mrt0.z >> 8u) & 1u) != 0u;
  } else {
    // Sora 1st/2nd: material is mrt2.x (lines 780/1012), the roughness scale is mrt1.g / 255 (r7.z at 962 and 1078 on
    // Sora 1st, r9.z at 1207 and 1317 on Sora 2nd), and bit 3 CLEAR is the character flag (lines 419-420 / 599-600).
    const uint2 mrt2 = g_mrt2.Load(int3(p, 0));
    material_index = min(0x4E1Fu, mrt2.x);
    pixel_scale = (float)(mrt1.y & 255u) / 255.0f;
    character = (mrt0.w & 8u) == 0u;
  }

  const WrvDeferredParam material = g_deferred[material_index];
  const float roughness = material.tail[0].z;
  // The deferred flag is a uint that sits at a different offset inside the material's last row per game, so each is read
  // back from that float component by bit pattern: byte 140 on Kai, 136 on Sora 2nd, 132 on Sora 1st.
  switch (refl_flags.x) {
    case 2u:
      flag = asuint(material.tail[3].w);
      break;
    case 1u:
      flag = asuint(material.tail[3].z);
      break;
    default:
      flag = asuint(material.tail[3].y);
      break;
  }

  const float mip_fraction = WrvFalcomMipFraction(roughness, pixel_scale);
  const float tuned_roughness = WrvFalcomTunedRoughness(
      mip_fraction, refl_rough.x, refl_rough.y, refl_rough.z);

  // Path A, flag & 4: the planar mirror (flag & 32) or the environment cube. Path B, !(flag & 4) && (flag & 8):
  // crystal. Character pixels never take either path.
  float site = 0.0;
  float apply = 0.0;
  if (!character) {
    if ((flag & 4u) != 0u) {
      if ((flag & 32u) != 0u) {
        site = 3.0;
        apply = refl_apply.z;
      } else {
        site = 1.0;
        apply = refl_apply.x;
      }
    } else if ((flag & 8u) != 0u) {
      site = 2.0;
      apply = refl_apply.y;
    }
  }

  const float fallback_start = saturate(refl_fallback.x);
  const float fallback_width = max(refl_fallback.y, 0.001);
  const float fallback_fade = 1.0 - smoothstep(fallback_start, fallback_start + fallback_width, tuned_roughness);
  const float coverage = saturate(apply) * fallback_fade;

  g_refl_guide[p] = float4(tuned_roughness, site / 255.0, coverage, mip_fraction);
}
