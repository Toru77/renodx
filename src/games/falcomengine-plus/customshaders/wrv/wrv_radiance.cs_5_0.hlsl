// WRV sender radiance at half the internal render resolution.
//
// Clean WRV-owned descendant of customshaders/gtvbao/vbgi_radiance.cs_5_0.hlsl with VBGI_FAR_FEEDBACK stripped: the
// sender radiance is albedo * (game SH probe + tiled lamps + game sun + clamped WRV bounce). The bounce term reads the
// previous frame's coarse six-face WRV radiance (the aniso mip-2 copy), so no screen-space history is involved. The
// output is sized max(1, depth_w / 2) x max(1, depth_h / 2) by the backend and never by the swapchain.
//
// Inputs: t0 colorTexture, t1 mrtTexture0, t2 mrtTexture1, t3 mrtTexture2 (Sora only), t4 depthTexture,
// t5 deferredParams_g, t6 shadowTexture (Sora only), t7 dynamicLights_g, t8 lightIndices_g, t9 Kai shadowMaps,
// t10..t15 previous WRV face radiance, b0 cb_scene, b11 WrvClipmap, b12 WrvPass, b13 WrvRadianceParams.
// The backend maps every game's lighting registers onto this fixed layout and passes the executable in c3.

#pragma warning(disable : 3571)  // pow(negative) in the shared game-lamp falloff; the caller's radius is positive.

#include "../../include/mrt_normal.hlsli"
#include "../../world/shaders/world_rt_lamps.hlsli"
#include "wrv_common.hlsli"

// The game's DeferredParam (144 bytes): emissive is head[0].w (byte 12), dynamicLightIntensity is mid.w (byte 76).
struct WrvDeferredParam
{
  float4 head[4];
  float4 mid;
  float4 tail[4];
};

Texture2D<float4> g_color : register(t0);
Texture2D<uint4> g_mrt0 : register(t1);
Texture2D<uint4> g_mrt1 : register(t2);
Texture2D<uint2> g_mrt2 : register(t3);
Texture2D<float4> g_depth : register(t4);
StructuredBuffer<WrvDeferredParam> g_deferred : register(t5);
Texture2D<float4> g_shadow : register(t6);
StructuredBuffer<LightParam> g_lamps : register(t7);
StructuredBuffer<LightIndexData> g_lamp_tiles : register(t8);
Texture2DArray<float4> g_csm : register(t9);
SamplerState g_samp_point : register(s0);
RWTexture2D<float4> g_wrv_radiance : register(u0);

cbuffer cb_scene : register(b0)
{
  float4x4 view_g : packoffset(c0);
  float4x4 viewProjInv_g : packoffset(c20);
  float3 lightColor_g : packoffset(c25);
  float3 sceneShadowColor_g : packoffset(c27);
  float2 lightTileSizeInv_g : packoffset(c29);
  float4 lightProbe_g[9] : packoffset(c37);
  float4x4 viewInv_g : packoffset(c4);
  float3 lightDirection_g : packoffset(c26);
  float2 kai_shadowSplit : packoffset(c49.z);
  float4x4 kai_shadowMtx[3] : packoffset(c50);
  float kai_shadowFadeNear : packoffset(c62);
  float kai_shadowFadeRangeInv : packoffset(c62.y);
};

// Backend-owned pass constants (layout is local to this shader; see WrvRadianceParams in wrv_backend.hpp).
cbuffer WrvRadianceParams : register(b13)
{
  float wrv_radiance_divisor;   // c0: 2 for half internal resolution
  float wrv_radiance_feedback;  // c1: 1-bounce gain (presets 0.70, Custom 0..1)
  float wrv_radiance_clamp;     // c2: sender radiance upper bound
  float wrv_radiance_profile;   // c3: 0 = Sora 1st, 1 = Sora 2nd, 2 = Kai
};

static const float kWrvKaiPenumbra = 2.0f;

float WrvKaiCascadeVis(uint cascade, float3 P, float split_ref, float jitter)
{
  const float4 P4 = float4(P, 1.0f);
  float4 h;
  h.x = dot(P4, kai_shadowMtx[cascade]._m00_m10_m20_m30);
  h.y = dot(P4, kai_shadowMtx[cascade]._m01_m11_m21_m31);
  h.z = dot(P4, kai_shadowMtx[cascade]._m02_m12_m22_m32);
  h.w = dot(P4, kai_shadowMtx[cascade]._m03_m13_m23_m33);
  const float3 s = h.xyz / h.w;
  if (any(s.xy < 0.0f) || any(s.xy > 1.0f)) return 1.0f;
  uint sw, sh, sl;
  g_csm.GetDimensions(sw, sh, sl);
  const float2 radius = max(1.0f / float2(sw, sh), float2(0.00125f, 0.000625f) * (30.0f / split_ref) * kWrvKaiPenumbra);
  float lit = 0.0f;
  [unroll]
  for (uint i = 0u; i < 8u; ++i) {
    float sn, cs;
    sincos((float)i * 2.4000001f + jitter, sn, cs);
    const float2 uv = s.xy + float2(cs, sn) * sqrt(((float)i + 0.5f) * 0.125f) * radius;
    lit += (s.z <= g_csm.SampleLevel(g_samp_point, float3(uv, (float)cascade), 0).x) ? 1.0f : 0.0f;
  }
  return lit * 0.125f;
}

// Kai's cascade selection (games/kai/lighting/lighting_0x430ED091.ps_5_0.hlsl): radial distance, 5-unit blend regions,
// distance fade.
float WrvKaiSunVisibility(float3 P, float jitter)
{
  const float dist = length(P - float3(viewInv_g._m30, viewInv_g._m31, viewInv_g._m32));
  float v;
  if (dist > kai_shadowSplit.y - 5.0f) {
    v = WrvKaiCascadeVis(2u, P, kai_shadowSplit.y, jitter);
    if (dist < kai_shadowSplit.y) v = lerp(v, WrvKaiCascadeVis(1u, P, kai_shadowSplit.y, jitter), 0.2f * (kai_shadowSplit.y - dist));
    v = lerp(v, 1.0f, saturate(kai_shadowFadeRangeInv * (dist - kai_shadowFadeNear)));
  } else {
    const bool near_c = dist < kai_shadowSplit.x;
    v = WrvKaiCascadeVis(near_c ? 0u : 1u, P, kai_shadowSplit.x, jitter);
    if (near_c && dist > kai_shadowSplit.x - 5.0f) v = lerp(WrvKaiCascadeVis(1u, P, kai_shadowSplit.x, jitter), v, 0.2f * (kai_shadowSplit.x - dist));
  }
  return v;
}

uint2 WrvRadianceTexel(float2 uv, uint2 size)
{
  return min(uint2(uv * float2(size)), size - 1u);
}

// Coarse WRV face lookup: the previous frame's bounce copy is mip 2, one texel per WRV_ANISO_MIP_DIVISOR voxels. The
// enclosing cascade is selected from the clipmap's own window, so the bounce never aliases the same address across
// cascades and never reads cascade 0 for a point only a larger cascade still covers.
float3 WrvCoarseBounce(float3 P, float3 n)
{
  if (wrv_radiance_feedback <= 0.0) return 0.0;
  uint cascade;
  int3 window;
  if (!WrvSelectCascade(P, cascade, window)) return 0.0;
  const int3 origin = wrv_cascade_origin[cascade].xyz;
  const int3 coarse_grid = int3(max(1u, wrv_grid_dim.x >> WRV_ANISO_MIP_DIVISOR_LOG),
                               max(1u, wrv_grid_dim.y >> WRV_ANISO_MIP_DIVISOR_LOG),
                               max(1u, wrv_grid_dim.z >> WRV_ANISO_MIP_DIVISOR_LOG));
  const int3 local = int3(WrvWrapInt(origin.x + window.x, wrv_grid_dim.x),
                          WrvWrapInt(origin.y + window.y, wrv_grid_dim.y),
                          WrvWrapInt(origin.z + window.z, wrv_grid_dim.z));
  const uint3 coarse = uint3((uint)(local.x >> WRV_ANISO_MIP_DIVISOR_LOG), (uint)(local.y >> WRV_ANISO_MIP_DIVISOR_LOG),
                             (uint)(local.z >> WRV_ANISO_MIP_DIVISOR_LOG) + cascade * (uint)coarse_grid.z);
  return WrvDirectionalRadiance(coarse, n);
}

[numthreads(8, 8, 1)]
void main(uint2 p : SV_DispatchThreadID)
{
  uint ow, oh;
  g_wrv_radiance.GetDimensions(ow, oh);
  if (p.x >= ow || p.y >= oh) return;

  uint dw, dh;
  g_depth.GetDimensions(dw, dh);
  const uint divisor = (uint)max(wrv_radiance_divisor, 1.0);
  const int2 pf = min(int2(p) * (int)divisor + (int)(divisor / 2u), int2(dw, dh) - 1);
  const float2 uv = (float2(pf) + 0.5f) / float2(dw, dh);

  const float depth = g_depth.Load(int3(pf, 0)).x;
  const bool sky = (wrv_pass_flags.y != 0u) ? (depth <= 0.0f) : (depth >= 1.0f);
  if (sky) {
    // Zero alpha marks a sky texel: the injector turns it into no occupancy, never into a black surface with emissive.
    g_wrv_radiance[p] = float4(0.0f, 0.0f, 0.0f, 0.0f);
    return;
  }

  uint cw, ch;
  g_color.GetDimensions(cw, ch);
  const float3 albedo = g_color.Load(int3(WrvRadianceTexel(uv, uint2(cw, ch)), 0)).rgb;

  uint m0w, m0h;
  g_mrt0.GetDimensions(m0w, m0h);
  const uint4 mrt0 = g_mrt0.Load(int3(WrvRadianceTexel(uv, uint2(m0w, m0h)), 0));
  const float3 n = DecodeFalcomMrtNormalAsGame(mrt0.xy);

  const float4 world_h = mul(float4(uv.x * 2.0f - 1.0f, 1.0f - uv.y * 2.0f, depth, 1.0f), viewProjInv_g);
  const float3 P = world_h.xyz / world_h.w;
  const float view_z = dot(view_g._m02_m12_m22_m32, float4(P, 1.0f));

  const float3 probe = max(float3(0.0f, 0.0f, 0.0f),
      lightProbe_g[0].xyz + lightProbe_g[1].xyz * n.x + lightProbe_g[2].xyz * n.y + lightProbe_g[3].xyz * n.z
      + lightProbe_g[4].xyz * (n.z * n.x) + lightProbe_g[5].xyz * (n.y * n.z) + lightProbe_g[6].xyz * (n.y * n.x)
      + lightProbe_g[7].xyz * (3.0f * n.z * n.z - 1.0f) + lightProbe_g[8].xyz * (n.x * n.x - n.y * n.y));

  uint m1w, m1h;
  g_mrt1.GetDimensions(m1w, m1h);
  const uint4 mrt1 = g_mrt1.Load(int3(WrvRadianceTexel(uv, uint2(m1w, m1h)), 0));
  // Game-specific G-buffer decode, mirrored from vbgi_radiance.cs_5_0.hlsl. Sora: sun byte in mrt1.w, screen shadow mask,
  // material and emissive bits in mrt2. Kai: material in mrt1.x, emissive factor in mrt0.z, cascaded shadow maps.
  const bool is_kai = wrv_radiance_profile > 1.5f;
  float3 sun;
  uint mat_index;
  float emissive_f;
  if (is_kai) {
    const float jitter = 6.28318548f * frac(52.9829189f * frac(dot(float2(pf), float2(0.06711056f, 0.00583715f))));
    sun = lightColor_g * (1.0f - min(float3(1.0f, 1.0f, 1.0f), sceneShadowColor_g))
        * (saturate(dot(n, -lightDirection_g)) * WrvKaiSunVisibility(P, jitter));
    mat_index = mrt1.x;
    emissive_f = (float)(mrt0.z & 255u) / 255.0f;
  } else {
    const float k = (float)mrt1.w / 255.0f;
    uint sw, sh;
    g_shadow.GetDimensions(sw, sh);
    // 5-tap clamped cross average: a single texel makes the sun term step between neighbouring voxels as the shadow map
    // scrolls, which reads as flicker on Sora 2nd's sunlit walls.
    const uint2 sp = WrvRadianceTexel(uv, uint2(sw, sh));
    float shadow = 0.0f;
    [unroll]
    for (int dy = -1; dy <= 1; ++dy) {
      [unroll]
      for (int dx = -1; dx <= 1; ++dx) {
        if (abs(dx) + abs(dy) > 1) continue;
        const int2 q = clamp(int2(sp) + int2(dx, dy), int2(0, 0), int2(sw, sh) - 1);
        shadow += g_shadow.Load(int3(q, 0)).x;
      }
    }
    shadow *= 0.2f;
    sun = lightColor_g * (1.0f - min(float3(1.0f, 1.0f, 1.0f), sceneShadowColor_g)) * (k * shadow);
    uint m2w, m2h;
    g_mrt2.GetDimensions(m2w, m2h);
    const uint2 mrt2 = g_mrt2.Load(int3(WrvRadianceTexel(uv, uint2(m2w, m2h)), 0));
    mat_index = mrt2.x;
    emissive_f = (float)((mrt2.y >> 10u) & 31u) / 31.0f;
  }
  sun *= max(wrv_relight_scale.x, 0.0f);
  // M2.7b: the game's flat shadow-side fill. Not scaled by NdotL, sun visibility or the sun bounce scale; the sun term
  // above ramps from it, so the two together match the game's lerp(fill, light, visibility).
  const float3 fill = lightColor_g * min(float3(1.0f, 1.0f, 1.0f), sceneShadowColor_g)
      * max(wrv_relight_scale.w, 0.0f);
  const WrvDeferredParam mat = g_deferred[min(0x4E1Fu, mat_index)];
  const float e = min(1.0f, mat.head[0].w * emissive_f);

  const uint2 tile = (uint2)(lightTileSizeInv_g * (float2(pf) + 0.5f));
  const uint row = tile.y << 5;
  const uint slice = (uint)clamp(g_lamp_tiles[tile.x + row].tileDepthInv * -view_z, 0.0f, 7.0f);
  const uint cell = min(4607u, slice * 576u + row + tile.x);
  const LightIndexData lamp_cell = g_lamp_tiles[cell];
  float3 lamps = float3(0.0f, 0.0f, 0.0f);
  const uint point_count = min(63u, lamp_cell.pointLightCount);
  for (uint i = 0u; i < point_count; ++i) {
    const LightParam lamp = g_lamps[(uint)lamp_cell.pointLightIndices[i]];
    if (lamp.radius <= 0.0f) continue;
    const float3 to_lamp = lamp.pos - P;
    const float3 dir = normalize(to_lamp);
    lamps += lamp.color * LampDistanceAttenuation(lamp, to_lamp) * max(lamp.translucency, dot(n, dir));
  }
  const uint spot_count = min(63u, lamp_cell.spotLightCount);
  for (uint j = 0u; j < spot_count; ++j) {
    const LightParam lamp = g_lamps[(uint)lamp_cell.spotLightIndices[j]];
    if (lamp.radius <= 0.0f) continue;
    const float3 to_lamp = lamp.pos - P;
    const float3 dir = normalize(to_lamp);
    lamps += lamp.color * LampDistanceAttenuation(lamp, to_lamp) * LampSpotCone(lamp, dir)
           * max(lamp.translucency, dot(n, dir));
  }
  lamps *= mat.mid.w;
  lamps *= max(wrv_relight_scale.y, 0.0f);

  const float3 bounce = WrvCoarseBounce(P, n);
  const float3 light = probe + lamps + sun + fill + wrv_radiance_feedback * bounce;
  const float emissive_scale = max(wrv_relight_scale.z, 0.0f);
  const float3 lit = light + e * emissive_scale * (1.0f - light);
  // Alpha is the material emissive factor, not coverage: the injector stores it in the voxel's emissive bits.
  g_wrv_radiance[p] = float4(clamp(albedo * lit, 0.0f, wrv_radiance_clamp), e);
}
