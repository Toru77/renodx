#pragma once
// Shared by the unified PT passes (world/pt/pt_rt12.hpp). The including file defines PT_COMMON_PASS first.
#ifndef PT_COMMON_PASS
#error "define PT_COMMON_PASS before world_pt_common.hlsli"
#endif
// This software contains source code provided by NVIDIA Corporation.
#define RT12_TLAS_REGISTER t29
#define RT12_DYNAMIC_VERTICES_REGISTER t30
#include "world_rt12_trace.hlsli"
#include "world_rt_shadow_rules.hlsli"
#include "world_rtxdi_surface.hlsli"
#include "world_regir_shared.hlsli"
#include "world_rt_lamps.hlsli"
// SHARC configuration (compile time, identical in the three passes): OpenRemix sharc.glsl:9-19.
#define SHARC_ENABLE_RESPONSIVE_LIGHTING 0
#define SHARC_MATERIAL_DEMODULATION 1
#define SHARC_ENABLE_SH_ENCODING 1
#define SHARC_ENABLE_CACHE_RESAMPLING 1
#define SHARC_SAMPLE_NUM_THRESHOLD 3
#define SHARC_PROPAGATION_DEPTH 3
#define SHARC_RESAMPLING_DEPTH_MIN 2
#include "../sharc/vendor/include/SharcCommon.h"
Texture2D<float> g_pt_depth : register(t31);
Texture2D<uint4> g_pt_normal : register(t32);
Texture2D<uint4> g_pt_scene : register(t33);
StructuredBuffer<LightParam> g_pt_lights : register(t34);
StructuredBuffer<RtxdiLightTableEntry> g_pt_light_table : register(t35);
Texture2D<float4> g_pt_color : register(t36);     // G-buffer albedo (transfer slot color)
Texture2D<uint4> g_pt_mrt1 : register(t37);       // .z & 255: specular scale
Texture2D<uint4> g_pt_mrt2 : register(t38);       // .x: deferred material index
StructuredBuffer<GameDeferredParam> g_pt_deferred : register(t39);
Texture2D<uint4> g_pt_noise : register(t40);
StructuredBuffer<PtReGirHeader> g_pt_regir_header : register(t41);
StructuredBuffer<PtReGirCell> g_pt_regir_cells : register(t42);
RWStructuredBuffer<uint64_t> g_pt_material_keys : register(u4);
globallycoherent RWStructuredBuffer<uint> g_pt_material_values : register(u5);
RWTexture2D<float4> g_pt_diffuse : register(u0);
RWStructuredBuffer<uint64_t> g_pt_sharc_hash : register(u1);
RWStructuredBuffer<SharcAccumulationData> g_pt_sharc_accumulation : register(u2);
RWStructuredBuffer<SharcPackedData> g_pt_sharc_resolved : register(u3);
RWStructuredBuffer<uint> g_pt_counters : register(u6);  // GPU diagnostics: 0 exact G-buffer, 1 cache hit, 2 grey miss (PtHitMaterial), 52 G-buffer rejected (character mismatch), 53 G-buffer rejected (normal), 54 G-buffer rejected (character layer), 67 planar cache hit, 68 steep planar atlas skip, 69 calibration update rejected, 70/71/72 fine/coarse/far material cache hit (A52), 73 emissive reflection hit (A52), 86-89 calibration ratio skips (low samples, disagree, layered) and scalar-only applies (A61 P2a), 96-102 A74 forward glass/character diagnostics (readback in pt_rt12.hpp)
RWTexture2D<float4> g_pt_specular : register(u7);  // traced reflection (rgb), mean hit distance (a)
#ifndef RTXDI_ENABLE_PRESAMPLING
#define RTXDI_ENABLE_PRESAMPLING 0
#endif
#include "../pt/pt_restir_layout.h"
#include "../rtxdi/rtxdi_debug_layout.h"
RWStructuredBuffer<RTXDI_PackedPTReservoir> g_pt_reservoirs : register(u8);
#define RTXDI_PT_RESERVOIR_BUFFER g_pt_reservoirs
Buffer<float2> g_pt_neighbors : register(t43);
#define RTXDI_NEIGHBOR_OFFSETS_BUFFER g_pt_neighbors
Texture2D<float> g_pt_prev_depth : register(t44);
Texture2D<uint4> g_pt_prev_normal : register(t45);
Texture2D<uint4> g_pt_prev_scene : register(t46);
Texture2D<float4> g_pt_prev_color : register(t47);
Texture2D<uint4> g_pt_prev_mrt1 : register(t48);
Texture2D<uint4> g_pt_prev_mrt2 : register(t49);
StructuredBuffer<GameDeferredParam> g_pt_prev_deferred : register(t50);
StructuredBuffer<LightParam> g_pt_prev_lights : register(t51);
StructuredBuffer<RtxdiLightTableEntry> g_pt_prev_light_table : register(t52);
Texture2D<float4> g_pt_motion : register(t53);
StructuredBuffer<uint> g_pt_previous_to_current : register(t54);
StructuredBuffer<uint> g_pt_current_to_previous : register(t55);
RWTexture2D<uint> g_pt_sample_id : register(u9);
RWTexture2D<float2> g_pt_duplication_map : register(u10);
RWTexture2D<float> g_pt_smoothed_duplication : register(u11);
RWTexture2D<float4> g_pt_neighbor_selection_gbuffer : register(u12);
RWByteAddressBuffer g_pt_neighbor_selection : register(u13);
Texture2D<float> g_pt_prev_smoothed_duplication : register(t56);
StructuredBuffer<LightIndexData> g_pt_tiles : register(t57);
// Albedo atlas (bound at PT heap slots 55/56 by A35a): one RGBA8 slice per source texture (size from the bound atlas, A43b), with a 32-byte material entry.
struct AlbedoMaterialGPU {
    uint slice;
    float2 scroll;
    uint swizzle;
    uint bindless_slot;  // A55: heap index of the bindless mirror (0 = none); sampled when g_albedo_mode is 1 (M2)
    float planar;
    uint bindless_meta;  // A55: mip count bits 0..3, top width - 1 bits 4..17, top height - 1 bits 18..31
    uint tint;  // A63: diffuseMapColor0_g, 10 bits per channel over [0, 4] (r bits 0..9), bit 30 set when present; 0 = untinted
};
// A55 M2: bindless albedo region of the PT heap (= bindless_albedo.hpp, rtxdi_contract.cpp static_asserts); samplers u + 4 * v.
static const uint kPtBindlessAlbedoBase = 496u;
static const uint kPtBindlessAlbedoCapacity = 2048u;
static const uint kPtBindlessAlbedoSamplers = 16u;
Texture2DArray<float4> g_albedo_atlas : register(t58);
StructuredBuffer<AlbedoMaterialGPU> g_albedo_materials : register(t59);
RWTexture2D<float4> g_pt_debug_value : register(u14);
RWTexture2D<uint> g_pt_debug_status : register(u15);
RWTexture2D<uint4> g_pt_sun_detail : register(u16);
RWTexture2D<float4> g_pt_sun_visibility : register(u17);
RWTexture2D<float4> g_pt_initial_color : register(u18);
RWStructuredBuffer<uint2> g_pt_learned_albedo : register(u19);  // A42c: uint2(tag, rgb8 | count << 24), g_mat_capacity slots
// A48c / A53 / A61 P2a: one 48-byte entry per albedo material (kPtAtlasCalibStride in pt_rt12.hpp). ratio: x ratio r | g
// (half), y ratio b | lamp_scale (half), z F0 unorm8x3 | roughness8 << 24, w accepted ratio samples8 | reflective << 8 | write
// lock << 31. mean: x mean atlas r | g (half), y mean atlas b | disagreement rate (half, EMA), z spec_scale8 | seen samples8
// << 8, w reflective samples (A62 M1). extra: x shadowColor unorm8x3 | fogIntensity8 << 24, y emissive_unlit | glow_mul << 16
// (half), z scalar samples8 | emissive samples8 << 8 | any emissive seen << 16 | ratio disabled (hysteresis) << 17, w frame of
// the last write (A62 M1). lamp_scale, F0, roughness, spec_scale, reflective and extra are the
// scalar fields: every sample under the lock moves them, whatever the ratio state.
struct PtAtlasCalib {
  uint4 ratio;
  uint4 mean;
  uint4 extra;
};
globallycoherent RWStructuredBuffer<PtAtlasCalib> g_pt_atlas_calib : register(u20);
StructuredBuffer<uint4> g_rt12_dynamic_attributes : register(t60);  // A44a: per character carrier vertex: x octahedral normal snorm16x2, y/z asuint(uv incl. scroll), w bit 0 normal usable, bits 1..12 albedo material + 1 (A44b, 0 = none)
Texture2D<uint> g_pt_forward_lod : register(t61);  // A74 M2: forward-env LOD export (depth24 << 8 | lod8, 0 = none): glass in the water pass, characters in the main pass
RWTexture2D<float4> g_pt_forward_reflection : register(u21);  // A74 M3: character forward reflection (rgb incoming radiance, a > 0 valid)
#define RTXDI_PT_SAMPLE_ID_TEXTURE g_pt_sample_id
#define RTXDI_PT_DUPLICATION_MAP g_pt_duplication_map
#define RTXDI_PT_SMOOTHED_DUPLICATION_MAP g_pt_smoothed_duplication
#define RTXDI_PT_PREV_SMOOTHED_DUPLICATION_MAP g_pt_prev_smoothed_duplication
#define RTXDI_SPATIAL_NEIGHBOR_SELECTION_BUFFER g_pt_neighbor_selection
ConstantBuffer<PtRestirConstants> g_restir : register(b1);
// g_refl_enabled: 1 while PT reflection is on (formerly the reflection sample count; A14.1).
cbuffer PtParams : register(b0) {  // order = params[] in pt_rt12.hpp (56 dwords)
  uint2 g_size; uint g_frame; uint g_samples; uint g_max_bounces; uint g_roulette; uint g_roulette_min_bounce;
  uint g_lamp_count; uint g_sun_casters_only; uint g_dynamic_on; float g_ray_max; float g_env_bias; float g_char_bias;
  float g_lamp_clearance; float g_sky_intensity; uint g_sharc_enabled;
  uint g_sharc_capacity; uint g_sharc_downscale; uint g_sharc_window; uint g_sharc_stale_frames;
  float g_sharc_scene_scale; float3 g_sharc_camera;
  float3 g_sharc_camera_prev; uint g_sharc_mode;
  uint g_mat_enabled; uint g_mat_capacity; uint g_mat_rate; float g_mat_cell_scale;
  uint g_mat_deferred_count; float g_mat_char_roughness; float g_mat_char_f0; uint g_mat_mode;
  float g_sharc_radiance_scale; uint g_refl_enabled; float g_refl_intensity; float g_refl_roughness_scale;
  float g_refl_sample_clamp; uint g_refl_flags;  // output clamp (0 = off); flags: 1 = cap to one, 2 = reflection uses SHARC, 4 = SHARC footprint test, 8 = water bed test, 16 = reflection AO, 32 = sparse reflections enabled,
                                // 256 = disable P1 fog and per-material shadowColor (A/B; 0 = enabled)
  float g_water_roughness; float g_gi_clamp;  // base roughness of water reflections; GI luminance clamp (0 = off)
  uint g_sharc_firefly_clamp_enabled; float g_sharc_firefly_clamp;  // SHARC update clamp on (1) / off (0); limit as a multiple of the cell mean (OpenRemix sharcFireflyClamp)
  uint g_sparse_levels; uint g_sparse_enabled;
  uint g_regir_enabled;
  uint g_learned_albedo;  // A42c: learned albedo memory on (1)
  uint g_atlas_calibration;  // A48c: learned per-material atlas calibration on (1)
  uint g_albedo_mode;  // A55 M2: 0 legacy atlas, 1 bindless mirrors
  float g_bindless_lod_bias;  // A55 M2: mip bias of bindless samples, [-2, 2]
  uint g_forward_flags;  // A74: 1 trace water pixels, 2 trace glass pixels (water pass); 4 forward replay owns character specular (main pass)
  uint g_albedo_pad1; uint g_albedo_pad2;
};
uint PtHash(uint x) { x ^= x >> 16; x *= 0x7feb352du; x ^= x >> 15; x *= 0x846ca68bu; return x ^ (x >> 16); }
bool PtSparseSelected(uint2 pixel) { return uint(asfloat(g_pt_noise.Load(int3((pixel.x + 53u) % 128u, (pixel.y + 91u) % 128u + 128u * (g_frame % 32u), 0)).x) * 256.0) < g_sparse_levels; }
float PtRandom(inout uint s) { s = PtHash(s + 0x9e3779b9u); return float(s >> 8) * (1.0 / 16777216.0); }
static const float kPtForwardCubeMaxLod = 9.0;  // A74: game cube mip = roughness * (mips - 1), 10 mips (A73)
// A74: linear (game mip-pick) roughness of a forward-env LOD export; lod8 is the mip in 1/16 steps.
float PtForwardLodLinearRoughness(uint packed) { return saturate(float(packed & 255u) / (16.0 * kPtForwardCubeMaxLod)); }
// A74 F4.0: 24-bit device depth as the FRR export packs it (ftou truncation; reversed-Z, larger = nearer, 0 = sky).
int PtDepth24(float raw_depth) { return int(uint(saturate(raw_depth) * 16777215.0)); }
// A74 F2: the export belongs to the final surface: its depth24 equals the G-buffer depth (±1 for D24 rounding).
bool PtForwardOwned(uint packed, float raw_depth) {
  return packed != 0u && abs(int(packed >> 8) - PtDepth24(raw_depth)) <= 1;
}
// A74 F4.0: the export lies in front of or at the surface of raw_depth (reversed-Z; ±1 for D24 rounding).
bool PtForwardInFront(uint packed, float raw_depth) {
  return packed != 0u && int(packed >> 8) >= PtDepth24(raw_depth) - 1;
}
static float3 g_pt_sun_color;
static float3 g_pt_sun_dir;
static float3 g_pt_scene_shadow;
static float g_pt_fog_near;
static float g_pt_fog_fade_inv;
static float3 g_pt_fog_color;
static float g_pt_fog_intensity;
static float g_pt_fog_height;
static float g_pt_fog_height_inv;
static float g_pt_fog_exp;
static float3 g_pt_probe[9];
static float4x4 g_pt_view_proj;
static float4x4 g_pt_inv_view_proj;
struct PtMaterial {
  float3 albedo; float roughness; float3 f0; float spec_scale; bool character; bool reflective;
  float lamp_scale;   // game dynamicLightIntensity (DeferredParam byte 76); 1 for characters and misses
  float emissive_unlit;  // A52: game emissive * mrt2 mask, lerps the light toward unlit albedo (lighting :1475-1477)
  float glow_mul;        // A52: game glow added as albedo * glow_mul (lighting :1857-1871)
  float3 normal;         // A52: cached G-buffer shading normal; 0 when the material has none
  float3 shadow_color;   // A61 P1: game shadowColor (DeferredParam head[0].xyz); 0 for characters and non-G-buffer hits
  float fog_intensity;   // A61 P1: game fogIntensity (tail[0].x) times the glow-mask fade; 1 for characters and non-G-buffer hits
  uint cache_level;      // A52: material-cache level of a cache hit (1 fine, 2 coarse, 3 far); 0 otherwise
  uint debug_source;  // 0 exact G-buffer, 1 world cache hit, 2 miss (grey), 5 atlas, 6 learned; bit 3 reflective, bit 4 character;
                      // A53: bits 5..9 PT_REFL_WORLD_SOURCE_* (debug views only)
  uint debug_index;   // exact: pixel.x | pixel.y << 16; cache: hash-grid index; miss: 0
};
// Reconstructs one frame's primary surface at raw_depth without touching the current frame's SHARC/material globals.
bool PtReconstructSurfaceAt(float raw_depth, Texture2D<uint4> normal, Texture2D<uint4> scene, uint2 pixel,
                            out RtxdiSurfaceResult surface) {
  uint4 scene_rows[RTXDI_SURFACE_SCENE_ROW_COUNT];
  [unroll]
  for (uint row = 0u; row < 8u; ++row) {
    scene_rows[row] = scene.Load(int3(row, 0, 0));
  }
  [unroll]
  for (uint row = 0u; row < 4u; ++row) {
    scene_rows[RTXDI_SURFACE_INVERSE_VIEW_PROJECTION_ROW + row] =
        scene.Load(int3(RTXDI_SURFACE_INVERSE_VIEW_PROJECTION_ROW + row, 0, 0));
  }
  scene_rows[RTXDI_SURFACE_SUN_RESERVED_ROW - 1u] = scene.Load(int3(RTXDI_SURFACE_SUN_RESERVED_ROW - 1u, 0, 0));
  scene_rows[RTXDI_SURFACE_SUN_RESERVED_ROW] = scene.Load(int3(RTXDI_SURFACE_SUN_RESERVED_ROW, 0, 0));
  scene_rows[RTXDI_SURFACE_RESOLUTION_SCALING_ROW] = scene.Load(int3(RTXDI_SURFACE_RESOLUTION_SCALING_ROW, 0, 0));
  surface = RtxdiReconstructSurface(raw_depth, normal.Load(int3(pixel, 0)), pixel, g_size, scene_rows);
  return (surface.flags & RTXDI_SURFACE_FLAG_VALID) != 0u;
}
bool PtReconstructSurface(Texture2D<float> depth, Texture2D<uint4> normal, Texture2D<uint4> scene, uint2 pixel,
                          out RtxdiSurfaceResult surface) {
  return PtReconstructSurfaceAt(depth.Load(int3(pixel, 0)), normal, scene, pixel, surface);
}
float3 PtSceneCamera(Texture2D<uint4> scene) {
  return float3(asfloat(scene.Load(int3(RTXDI_SURFACE_INVERSE_VIEW_ROW + 0u, 0, 0)).w),
                asfloat(scene.Load(int3(RTXDI_SURFACE_INVERSE_VIEW_ROW + 1u, 0, 0)).w),
                asfloat(scene.Load(int3(RTXDI_SURFACE_INVERSE_VIEW_ROW + 2u, 0, 0)).w));
}
// A74 F4.0: world position of the forward export at a pixel centre (its own depth24), from the scene's inverse view-projection.
float3 PtForwardExportPosition(int2 pixel, uint packed, float4x4 inv_view_proj) {
  const float2 uv = (float2(pixel) + 0.5) / float2(g_size);
  const float4 world_h = mul(inv_view_proj, float4(uv.x * 2.0 - 1.0, 1.0 - uv.y * 2.0, float(packed >> 8) * (1.0 / 16777215.0), 1.0));
  return world_h.xyz / world_h.w;
}
// A74 F4.0: geometric normal of the forward export surface at pixel from g_pt_forward_lod (t61; call only while it is bound).
// On each axis the in-screen neighbour with an export (!= 0) whose depth24 is closest to the centre's wins (ties: the -1
// side); it must lie within 0.01 m + 2% of the camera distance of the centre, else that axis has no neighbour and the
// result is false. The normal faces the camera.
bool PtForwardDepthNormal(uint2 pixel, uint packed, out float3 normal) {
  normal = 0.0;
  if (packed == 0u) return false;
  float4x4 inv_view_proj;
  [unroll] for (uint row = 0u; row < 4u; ++row) {
    inv_view_proj[row] = asfloat(g_pt_scene.Load(int3(RTXDI_SURFACE_INVERSE_VIEW_PROJECTION_ROW + row, 0, 0)));
  }
  const float3 camera = PtSceneCamera(g_pt_scene);
  const float3 center = PtForwardExportPosition(int2(pixel), packed, inv_view_proj);
  const float reach = 0.01 + 0.02 * length(center - camera);
  float3 axis[2];
  [unroll] for (uint a = 0u; a < 2u; ++a) {
    const int2 step = a == 0u ? int2(1, 0) : int2(0, 1);
    int best_side = 0;
    uint best_packed = 0u;
    uint best_diff = 0xFFFFFFFFu;
    [unroll] for (int side = -1; side <= 1; side += 2) {
      const int2 q = int2(pixel) + step * side;
      if (any(q < 0) || any(q >= int2(g_size))) continue;
      const uint n = g_pt_forward_lod.Load(int3(q, 0));
      if (n == 0u) continue;
      const uint diff = uint(abs(int(n >> 8) - int(packed >> 8)));
      if (diff < best_diff) { best_diff = diff; best_side = side; best_packed = n; }
    }
    if (best_side == 0) return false;
    const float3 delta = PtForwardExportPosition(int2(pixel) + step * best_side, best_packed, inv_view_proj) - center;
    if (!(length(delta) <= reach)) return false;  // also rejects NaN
    axis[a] = delta * float(best_side);  // always the +x / +y screen direction
  }
  const float3 n = cross(axis[0], axis[1]);
  if (!(dot(n, n) > 1e-20)) return false;
  normal = normalize(n);
  if (dot(normal, camera - center) < 0.0) normal = -normal;  // orientation by the camera; handedness does not matter
  return all(isfinite(normal));
}
// Loads the scene rows, the sun and the ambient probe, and reconstructs the pixel's primary surface at raw_depth.
bool PtLoadSurfaceAt(uint2 pixel, float raw_depth, out RtxdiSurfaceResult surface) {
  if (!PtReconstructSurfaceAt(raw_depth, g_pt_normal, g_pt_scene, pixel, surface)) return false;
  g_pt_sun_color = asfloat(g_pt_scene.Load(int3(25, 0, 0)).xyz);
  g_pt_sun_dir = normalize(-asfloat(g_pt_scene.Load(int3(26, 0, 0)).xyz));
  g_pt_scene_shadow = asfloat(g_pt_scene.Load(int3(27, 0, 0)).xyz);
  // A61 P1: the game's fog constants (cb_scene c29.zw near/fade, c30 color/intensity, c31.xy height/range, c32.x exponent).
  const float2 fog_range = asfloat(g_pt_scene.Load(int3(29, 0, 0)).zw);
  const float4 fog_color = asfloat(g_pt_scene.Load(int3(30, 0, 0)));
  const float2 fog_height = asfloat(g_pt_scene.Load(int3(31, 0, 0)).xy);
  g_pt_fog_exp = asfloat(g_pt_scene.Load(int3(32, 0, 0)).x);
  g_pt_fog_near = fog_range.x; g_pt_fog_fade_inv = fog_range.y;
  g_pt_fog_color = fog_color.xyz; g_pt_fog_intensity = fog_color.w;
  g_pt_fog_height = fog_height.x; g_pt_fog_height_inv = fog_height.y;
  if (!all(isfinite(float4(fog_range, fog_height))) || !all(isfinite(fog_color)) || !isfinite(g_pt_fog_exp)) {
    g_pt_fog_intensity = 0.0; g_pt_fog_color = 0.0;
  }
  [unroll]
  for (uint i = 0u; i < 9u; ++i) g_pt_probe[i] = asfloat(g_pt_scene.Load(int3(37 + i, 0, 0)).xyz);
g_pt_view_proj = float4x4(asfloat(g_pt_scene.Load(int3(16, 0, 0))), asfloat(g_pt_scene.Load(int3(17, 0, 0))),
                          asfloat(g_pt_scene.Load(int3(18, 0, 0))), asfloat(g_pt_scene.Load(int3(19, 0, 0))));
g_pt_inv_view_proj = float4x4(asfloat(g_pt_scene.Load(int3(20, 0, 0))), asfloat(g_pt_scene.Load(int3(21, 0, 0))),
                              asfloat(g_pt_scene.Load(int3(22, 0, 0))), asfloat(g_pt_scene.Load(int3(23, 0, 0))));
// cb_scene is column-major: mul(M_registers, v), as world_rtxdi_surface.hlsli:41-47.
  return true;
}
bool PtLoadSurface(uint2 pixel, out RtxdiSurfaceResult surface) {
  return PtLoadSurfaceAt(pixel, g_pt_depth.Load(int3(pixel, 0)), surface);
}
float3 PtSky(float3 dir) {
  const float3 sky = g_pt_probe[0] + g_pt_probe[1] * dir.x + g_pt_probe[2] * dir.y + g_pt_probe[3] * dir.z + g_pt_probe[4] * (dir.z * dir.x)
                   + g_pt_probe[5] * (dir.y * dir.z) + g_pt_probe[6] * (dir.y * dir.x) + g_pt_probe[7] * (3 * dir.z * dir.z - 1)
                   + g_pt_probe[8] * (dir.x * dir.x - dir.y * dir.y);
  return g_sky_intensity * max(sky, 0);
}
// Scales c down to luminance limit, keeping hue (OpenRemix fireflies.glsl:6-12). limit 0 = off.
float3 PtClampLuminance(float3 c, float limit) {
  const float lum = dot(c, float3(0.2126, 0.7152, 0.0722));
  return limit > 0.0 && lum > limit ? c * (limit / lum) : c;
}
void PtCount(uint index) { uint previous; InterlockedAdd(g_pt_counters[index], 1u, previous); }
SharcParameters PtSharcParameters() {
  SharcParameters p;
  p.hashGridParameters.cameraPosition = g_sharc_camera;
  p.hashGridParameters.logarithmBase = 2;
  p.hashGridParameters.sceneScale = g_sharc_scene_scale;
  p.hashGridParameters.levelBias = 0;
  p.hashGridData.capacity = g_sharc_capacity;
  p.hashGridData.hashEntriesBuffer = g_pt_sharc_hash;
  p.radianceScale = g_sharc_radiance_scale;
  p.accumulationBuffer = g_pt_sharc_accumulation;
  p.resolvedBuffer = g_pt_sharc_resolved;
  return p;
}
// A cache cell's position: slightly above the surface (OpenRemix pathtrace.comp:1097-1103). Shared by SHARC and the material cache.
float3 PtCachePosition(float3 position, float3 n) { return position + n * (1e-3 * length(position - g_sharc_camera) + 1e-4); }
// Material-cache key normal: the dominant axis with its sign, so shading-normal noise does not split one face. Cell positions keep the real normal.
float3 PtMaterialKeyNormal(float3 n) {
  const float3 a = abs(n);
  const uint axis = (a.x >= a.y && a.x >= a.z) ? 0u : (a.y >= a.z ? 1u : 2u);
  const float3 codes[6] = {float3(1, 1, 1), float3(-1, 1, 1), float3(1, -1, 1), float3(1, 1, -1), float3(-1, -1, 1), float3(-1, 1, -1)};
  return codes[axis * 2u + (n[axis] < 0.0 ? 1u : 0u)];
}
// A52: the material cache keeps three cell levels in one hash table. The level is part of the key
// (HashGridCommon.h:179-185, LEVEL_BIT_OFFSET), so cells of different levels never collide.
static const uint kPtMaterialFine = 1u;
static const uint kPtMaterialCoarse = 2u;
static const uint kPtMaterialFar = 3u;
// A53: far cells are written beyond 25 m and fine cells only within 80 m (m, camera distance); reads try every level.
static const float kPtMaterialFarWriteDistance = 25.0;
static const float kPtMaterialFineWriteDistance = 80.0;
// Material-cache cells (A42b): the fine level is pinned to 1 (levelBias -32), so every cell is 8 / g_mat_cell_scale wide
// (HashGridCommon.h:144-158: edge = 2^(1 - levelBias) / sceneScale) and keys do not depend on the camera.
// A52: coarse (8x, 0.8 m at the default scale) and far (24x, 2.4 m) cells put the grid camera 2 m above the cell position,
// so GetLevel's 0.5 * log2(d^2) is 1 and uint(1 + level - 0.5) is the level; the edge is exp2(0.5) / sceneScale.
HashGridParameters PtMaterialGrid(uint level, float3 cache_position) {
  HashGridParameters p;
  p.logarithmBase = 2;
  if (level == kPtMaterialFine) {
    p.cameraPosition = float3(0, 0, 0); p.levelBias = -32.0; p.sceneScale = g_mat_cell_scale * exp2(30.0);
    return p;
  }
  const float edge = (level == kPtMaterialCoarse ? 64.0 : 192.0) / g_mat_cell_scale;
  p.cameraPosition = cache_position + float3(0, 2, 0); p.levelBias = float(level) - 0.5; p.sceneScale = exp2(0.5) / edge;
  return p;
}
// A material-cache cell position: a fixed quarter cell above the surface, the same for every camera position.
float3 PtMaterialCachePosition(float3 position, float3 n) { return position + n * (2.0 / g_mat_cell_scale); }
HashGridData PtMaterialData() { HashGridData d; d.capacity = g_mat_capacity; d.hashEntriesBuffer = g_pt_material_keys; return d; }
// The G-buffer material of one pixel (lighting :334, :994-1016; world_rtxdi_reconstruct :155, :166, :177).
PtMaterial PtGBufferMaterialFrom(Texture2D<float4> color, Texture2D<uint4> normal, Texture2D<uint4> mrt1,
                                 Texture2D<uint4> mrt2, StructuredBuffer<GameDeferredParam> deferred,
                                 uint deferred_count, uint2 pixel) {
  PtMaterial m;
  m.albedo = saturate(color.Load(int3(pixel, 0)).rgb);
  const uint4 n_raw = normal.Load(int3(pixel, 0));
  m.character = (n_raw.w & 8u) == 0u;
  m.roughness = g_mat_char_roughness; m.f0 = g_mat_char_f0; m.spec_scale = 1.0; m.reflective = false; m.lamp_scale = 1.0;
  m.emissive_unlit = 0.0; m.glow_mul = 0.0; m.normal = 0.0; m.cache_level = 0u; m.shadow_color = 0.0; m.fog_intensity = 1.0;
  if (!m.character) {
    // A53: the pixel's shading normal, so an on-screen hit shades like the cached normal of an off-screen one.
    m.normal = DecodeFalcomMrtNormalAsGame(n_raw.xy);
    m.spec_scale = (mrt1.Load(int3(pixel, 0)).z & 255u) * (1.0 / 255.0);
    const uint2 material_word = mrt2.Load(int3(pixel, 0)).xy;
    const float mask = float((material_word.y >> 10) & 31u) / 31.0;
    if (material_word.x < deferred_count) {
      const GameDeferredParam d = deferred[material_word.x];
      if (all(isfinite(float4(d.head[0].xyz, d.tail[0].x)))) {
        m.shadow_color = saturate(d.head[0].xyz);
        m.fog_intensity = saturate(d.tail[0].x) * ((n_raw.w & 16u) != 0u ? (1.0 - mask) : 1.0);
      }
      if (all(isfinite(float4(d.head[1].xyz, d.tail[0].z)))) {
        m.roughness = saturate(d.tail[0].z); m.f0 = saturate(d.head[1].xyz);
        m.reflective = (asuint(d.tail[3].z) & 36u) == 4u;
        m.lamp_scale = d.mid.w;  // byte 76, applied to every game lamp sum (lighting_0xCA3D8596 :881, :1442)
      }
      // A52 (lighting_0xCA3D8596 :905-909, :1002, :1475-1477): mask = mrt2.y bits 10..14 / 31; emissive (byte 12) * mask
      // lerps the light toward 1. With flag 16 (:1857-1871) the game adds albedo * glowIntensity (byte 108) * mask times
      // the glowLumThreshold (byte 112) luminance gate; glowShadowFadeRatio needs the pixel's shadow and is left at 1.
      if (all(isfinite(float3(d.head[0].w, d.tail[1].w, d.tail[2].x)))) {
        m.emissive_unlit = saturate(d.head[0].w * mask);
        if ((asuint(d.tail[3].z) & 16u) != 0u) {
          const float threshold = d.tail[2].x;
          const float gate = threshold > 0.0
              ? min(1.0, max(0.0, dot(m.albedo, float3(0.299, 0.587, 0.114)) - threshold) / threshold) : 1.0;
          m.glow_mul = max(d.tail[1].w * mask * gate, 0.0);
        }
      }
    }
  }
  return m;
}
PtMaterial PtGBufferMaterial(uint2 pixel) {
  PtMaterial m = PtGBufferMaterialFrom(g_pt_color, g_pt_normal, g_pt_mrt1, g_pt_mrt2, g_pt_deferred, g_mat_deferred_count, pixel);
  m.debug_source = 0u; m.debug_index = 0u;
  return m;
}
// A52 cache entry (16 bytes): x albedo unorm8x3 | roughness8 << 24; y F0 unorm8x3 | spec_scale8 << 24; z lamp_scale f16 |
// glow_mul f16 << 16; w octahedral shading normal snorm8x2 | emissive_unlit8 << 16 | flags << 24 (bit 24 valid, 25 character,
// 26 reflective, 27..30 age, 31 write lock; world_pt_material_write).
uint4 PtPackMaterial(PtMaterial m, float3 shading_normal) {
  const uint3 albedo8 = uint3(saturate(m.albedo) * 255.0 + 0.5);
  const uint3 f08 = uint3(saturate(m.f0) * 255.0 + 0.5);
  const float3 n = shading_normal / max(abs(shading_normal.x) + abs(shading_normal.y) + abs(shading_normal.z), 1e-6);
  const float2 folded = (1.0 - abs(n.yx)) * float2(n.x >= 0.0 ? 1.0 : -1.0, n.y >= 0.0 ? 1.0 : -1.0);
  const uint2 n8 = uint2(int2(round(clamp(n.z >= 0.0 ? n.xy : folded, -1.0, 1.0) * 127.0)) & 255);
  return uint4(albedo8.r | (albedo8.g << 8) | (albedo8.b << 16) | (uint(saturate(m.roughness) * 255.0 + 0.5) << 24),
               f08.r | (f08.g << 8) | (f08.b << 16) | (uint(saturate(m.spec_scale) * 255.0 + 0.5) << 24),
               f32tof16(clamp(m.lamp_scale, 0.0, 65504.0)) | (f32tof16(clamp(m.glow_mul, 0.0, 65504.0)) << 16),
               n8.x | (n8.y << 8) | (uint(saturate(m.emissive_unlit) * 255.0 + 0.5) << 16)
                | ((1u | (m.character ? 2u : 0u) | (m.reflective ? 4u : 0u)) << 24));
}
PtMaterial PtUnpackMaterial(uint4 v) {
  PtMaterial m;
  m.albedo = float3(v.x & 255u, (v.x >> 8) & 255u, (v.x >> 16) & 255u) * (1.0 / 255.0);
  m.roughness = (v.x >> 24) * (1.0 / 255.0);
  m.f0 = float3(v.y & 255u, (v.y >> 8) & 255u, (v.y >> 16) & 255u) * (1.0 / 255.0);
  m.spec_scale = (v.y >> 24) * (1.0 / 255.0);
  m.lamp_scale = f16tof32(v.z);
  m.glow_mul = f16tof32(v.z >> 16);
  // Octahedral decode as the character carrier normal (world_pt_bridge PtHitSurface).
  float3 n = float3(max(float2(asint(v.w << 24) >> 24, asint(v.w << 16) >> 24) / 127.0, -1.0), 0.0);
  n.z = 1.0 - abs(n.x) - abs(n.y);
  const float fold = saturate(-n.z);
  n.x += n.x >= 0.0 ? -fold : fold;
  n.y += n.y >= 0.0 ? -fold : fold;
  m.normal = normalize(n);
  m.emissive_unlit = ((v.w >> 16) & 255u) * (1.0 / 255.0);
  m.character = ((v.w >> 24) & 2u) != 0u;
  m.reflective = ((v.w >> 24) & 4u) != 0u;
  m.cache_level = 0u; m.shadow_color = 0.0; m.fog_intensity = 1.0;
  m.debug_source = 1u; m.debug_index = 0u;
  return m;
}
uint4 PtReadMaterial(uint index) {
  const uint base = index * 4u;
  return uint4(g_pt_material_values[base], g_pt_material_values[base + 1u], g_pt_material_values[base + 2u], g_pt_material_values[base + 3u]);
}
// The material cache entry at a surface point, keyed exactly as world_pt_material_write fills it. A52: the fine cell, then
// the coarse cell, then the far cell (A53: at every distance; counter 79 counts a miss on all three); m.cache_level reports
// the level (counters 70-72).
bool PtCacheMaterial(float3 position, float3 nh, out PtMaterial m) {
  m = (PtMaterial)0;
  const float3 cache_position = PtMaterialCachePosition(position, nh);
  // A64 M2: a miss on the dominant axis probes the second axis where it is within 0.55 of it (a cell written from a
  // bevelled or sloped face); the level counters count only the probe that hit.
  const float3 a = abs(nh);
  const uint axis = (a.x >= a.y && a.x >= a.z) ? 0u : (a.y >= a.z ? 1u : 2u);
  float3 second_normal = nh;
  second_normal[axis] = 0.0;
  const uint probes = max(abs(second_normal.x), max(abs(second_normal.y), abs(second_normal.z))) > 0.55 * a[axis] ? 2u : 1u;
  for (uint probe = 0u; probe < probes; ++probe) {
    const float3 key_normal = PtMaterialKeyNormal(probe == 0u ? nh : second_normal);
    for (uint level = kPtMaterialFine; level <= kPtMaterialFar; ++level) {
      uint64_t key;
      const uint index = HashGridFindEntry(PtMaterialData(), cache_position, key_normal, PtMaterialGrid(level, cache_position), key);
      if (index == HASH_GRID_INVALID_CACHE_INDEX || ((PtReadMaterial(index).w >> 24) & 1u) == 0u) continue;
      m = PtUnpackMaterial(PtReadMaterial(index));
      m.debug_source = 1u; m.debug_index = index; m.cache_level = level;
      PtCount(69u + level);
      return true;
    }
  }
  PtCount(79u);
  return false;
}
// A44b.3: an atlas coordinate under the game's t0 address code (albedo material swizzle bits 1..2 u, 3..4 v; static
// materials are 0): 0 wrap, 1 mirror, 2 clamp, 3 mirror once.
float PtAtlasAddress(float t, uint mode) {
  if (mode == 1u) return 1.0 - abs(frac(t * 0.5) * 2.0 - 1.0);
  if (mode == 2u) return saturate(t);
  if (mode == 3u) return saturate(abs(t));
  return frac(t);
}
// Albedo from the atlas at a hit. A static mesh: its instance descriptor's header.w carries material + 1 (0 = none), its
// mesh the UVs, or (A43d) a planar material derives them from the hit: u = d/100 * x * sign(N.y), v = d/100 * z, as
// planarMap0Density_g pixel shaders map t0. A44b: a character with captured attributes: its carrier vertices carry material + 1 in w bits 1..12 and the
// UV in y/z with the VS scroll already added, so its material scroll is 0. Bilinear, addressed per axis like the game's sampler (A44b.3); swizzle bit 0 reads (r, r, r).
// material_index: the albedo material index (A48c calibration key), valid when it returns true. layered: the hit's material
// is world-planar (A50 M1) or multi-layer (A51, swizzle bit 5): its atlas slice holds only the base layer. Also set when a
// steep face (|N.y| < 0.5) of a planar one returns false (unsliced = PT_REFL_WORLD_SOURCE_LAYERED_STEEP): the XZ projection
// streaks there; M4: a UV-mapped multi-layer face is sampled at any slope.
// unsliced (A53, debug views): PT_REFL_WORLD_SOURCE_UNSLICED_ALPHA or _NO_UV when a static instance has no atlas material
// for that reason (counters 46, 47), else PT_REFL_WORLD_SOURCE_FALLBACK.
// A55 M2: g_albedo_mode 1 samples the material's bindless mirror instead (counters 80 hits, 82 invalid slot, 83 LOD sum
// x 256), with a mip from hit_dist (the ray distance of the hit, else its camera distance) and the triangle's UV density
// (M4.5b: sqrt(UV area / world area), planar d/100); mode 0 reads the atlas (counter 81).
bool PtAtlasAlbedo(float3 position, float3 nh, uint instance, uint mesh, uint prim, uint vertex, float2 bary, float hit_dist,
                   out float3 albedo, out uint material_index, out bool layered, out uint unsliced) {
  albedo = 0.0;
  material_index = 0u;
  layered = false;
  unsliced = PT_REFL_WORLD_SOURCE_FALLBACK;
  if (instance == 0xFFFFFFFFu || mesh == 0xFFFFFFFFu || prim == 0xFFFFFFFFu) return false;
  uint material1;
  float3 instance_color = 1.0;
  float2 uv = 0.0;
  float uv_per_meter = 0.0;
  if (mesh == DYNAMIC_MESH_MARKER) {
    if (vertex == 0xFFFFFFFFu) return false;
    const uint4 a0 = g_rt12_dynamic_attributes[vertex];
    const uint4 a1 = g_rt12_dynamic_attributes[vertex + 1u];
    const uint4 a2 = g_rt12_dynamic_attributes[vertex + 2u];
    material1 = (a0.w >> 1) & 0xFFFu;
    if (material1 == 0u) return false;
    uv = asfloat(a0.yz) * (1.0 - bary.x - bary.y) + asfloat(a1.yz) * bary.x + asfloat(a2.yz) * bary.y;
    const float2 du1 = asfloat(a1.yz) - asfloat(a0.yz);
    const float2 du2 = asfloat(a2.yz) - asfloat(a0.yz);
    const float3 v0 = g_rt12_dynamic_vertices[vertex].xyz;
    const float world_area = length(cross(g_rt12_dynamic_vertices[vertex + 1u].xyz - v0, g_rt12_dynamic_vertices[vertex + 2u].xyz - v0));
    uv_per_meter = sqrt(abs(du1.x * du2.y - du1.y * du2.x) / max(world_area, 1e-8));
  } else {
    if ((instance & DYNAMIC_INSTANCE_FLAG) != 0u) return false;
    uint instance_count;
    uint instance_stride;
    g_trace_instances.GetDimensions(instance_count, instance_stride);
    if (instance >= instance_count) return false;
    const WorldInstanceGPU descriptor = g_trace_instances[instance];
    if (!isfinite(descriptor.header.w)) return false;
    material1 = (uint)descriptor.header.w;
    // A64 M3: InstanceParam.color.rgb, applied with the material tint before any calibration.
    if (descriptor.bounds_min.w >= 1.0) {
      const uint color = (uint)descriptor.bounds_min.w - 1u;
      instance_color = float3(color & 255u, (color >> 8) & 255u, (color >> 16) & 255u) / 255.0;
    }
    uint mesh_count;
    uint mesh_stride;
    g_trace_meshes.GetDimensions(mesh_count, mesh_stride);
    if (material1 == 0u) {
      // A42b.1: 45 shadow-only, 46 alpha-tested, 47 camera-visible without UVs (incl. UV-skipped-over-cap; see CPU atlas uv over cap); M4: 84 the rest, with UVs but no mapped key.
      PtCount(43u);
      if (((uint)(descriptor.visibility.z + 0.5) & INSTANCE_CAMERA_VISIBLE) == 0u) PtCount(45u);
      else if (descriptor.header.z != 0.0) {
        PtCount(46u);
        unsliced = PT_REFL_WORLD_SOURCE_UNSLICED_ALPHA;
      } else if (mesh < mesh_count && g_trace_meshes[mesh].bbox_min.w == 0.0) {
        PtCount(47u);
        unsliced = PT_REFL_WORLD_SOURCE_UNSLICED_NO_UV;
      } else PtCount(84u);
      return false;
    }
    if (mesh >= mesh_count) return false;
  }
  uint material_count;
  uint material_stride;
  g_albedo_materials.GetDimensions(material_count, material_stride);
  if (material1 > material_count) return false;
  const AlbedoMaterialGPU material = g_albedo_materials[material1 - 1u];
  if (mesh != DYNAMIC_MESH_MARKER) {
    layered = material.planar != 0.0 || (material.swizzle & 32u) != 0u;
    float3 planar_n = nh;
    if (material.planar != 0.0) {
      // M4: planar materials take the mesh's interpolated smooth normal (same math as the bridge) for the steep reject and UV sign.
      const WorldMeshGPU mesh_gpu = g_trace_meshes[mesh];
      if (mesh_gpu.bbox_max.w != 0.0 && prim * 3u + 2u < (uint)mesh_gpu.header.w) {
        const uint index_offset = (uint)mesh_gpu.header.z;
        const uint vertex_offset = (uint)mesh_gpu.header.x;
        const float3 weights = float3(1.0 - bary.x - bary.y, bary.x, bary.y);
        float3 local = 0.0;
        for (uint corner = 0u; corner < 3u; ++corner) {
          const uint packed = asuint(g_trace_vertices[vertex_offset + g_trace_indices[index_offset + prim * 3u + corner]].w);
          const float2 e = max(float2(int2(asint(packed << 16), asint(packed)) >> 16) / 32767.0, -1.0);
          float3 n = float3(e, 1.0 - abs(e.x) - abs(e.y));
          const float fold = saturate(-n.z);
          n.x += n.x >= 0.0 ? -fold : fold;
          n.y += n.y >= 0.0 ? -fold : fold;
          local += weights[corner] * normalize(n);
        }
        const float4 inverse_world[4] = g_trace_instances[instance].inverse_world;
        const float3 smooth = inverse_world[0].xyz * local.x + inverse_world[1].xyz * local.y + inverse_world[2].xyz * local.z;
        const float smooth_length = length(smooth);
        const float3 unit = smooth / max(smooth_length, 1e-4);
        const float facing = dot(unit, nh);
        if (smooth_length > 1e-4 && abs(facing) > 0.1) planar_n = facing >= 0.0 ? unit : -unit;
      }
    }
    if (material.planar != 0.0 && abs(planar_n.y) < 0.5) {
      unsliced = PT_REFL_WORLD_SOURCE_LAYERED_STEEP;
      return false;
    }
    if (material.planar != 0.0) {
      const float facing = planar_n.y >= 0.0 ? 1.0 : -1.0;  // the PS's sign of N.y, never 0
      uv = material.planar * 0.01 * float2(position.x * facing, position.z);   // the sampler's v is 1 - v (below)
      uv_per_meter = abs(material.planar) * 0.01;
    } else {
      const WorldMeshGPU mesh_gpu = g_trace_meshes[mesh];
      const uint index_offset = (uint)mesh_gpu.header.z;
      const uint index_count = (uint)mesh_gpu.header.w;
      if (prim * 3u + 2u >= index_count) return false;
      const uint i0 = g_trace_indices[index_offset + prim * 3u + 0u];
      const uint i1 = g_trace_indices[index_offset + prim * 3u + 1u];
      const uint i2 = g_trace_indices[index_offset + prim * 3u + 2u];
      uv = MeshHitUv(mesh_gpu.bbox_min.w, i0, i1, i2, bary);
      const float2 du1 = MeshHitUv(mesh_gpu.bbox_min.w, i0, i1, i2, float2(1.0, 0.0)) - MeshHitUv(mesh_gpu.bbox_min.w, i0, i1, i2, 0.0);
      const float2 du2 = MeshHitUv(mesh_gpu.bbox_min.w, i0, i1, i2, float2(0.0, 1.0)) - MeshHitUv(mesh_gpu.bbox_min.w, i0, i1, i2, 0.0);
      const uint vertex_offset = (uint)mesh_gpu.header.x;
      const float3 e1 = g_trace_vertices[vertex_offset + i1].xyz - g_trace_vertices[vertex_offset + i0].xyz;
      const float3 e2 = g_trace_vertices[vertex_offset + i2].xyz - g_trace_vertices[vertex_offset + i0].xyz;
      const float4 world[4] = g_trace_instances[instance].world;
      const float3 we1 = float3(dot(world[0].xyz, e1), dot(world[1].xyz, e1), dot(world[2].xyz, e1));
      const float3 we2 = float3(dot(world[0].xyz, e2), dot(world[1].xyz, e2), dot(world[2].xyz, e2));
      uv_per_meter = sqrt(abs(du1.x * du2.y - du1.y * du2.x) / max(length(cross(we1, we2)), 1e-8));
      if ((material.swizzle & 64u) != 0u) {
        // A63 swizzle bit 6: the VS multiplies TEXCOORD0 by the instance world scale (kTraitWorldScaleUv).
        const float world_scale = max(length(float3(world[0].x, world[1].x, world[2].x)),
                                      max(length(float3(world[0].y, world[1].y, world[2].y)),
                                          length(float3(world[0].z, world[1].z, world[2].z))));
        uv *= world_scale;
        uv_per_meter *= world_scale;
      }
    }
  }
  if (!all(isfinite(uv))) return false;
  const float3 tint = ((material.tint & 0x40000000u) != 0u
                          ? float3(material.tint & 1023u, (material.tint >> 10) & 1023u, (material.tint >> 20) & 1023u) * (4.0 / 1023.0)
                          : float3(1.0, 1.0, 1.0)) * instance_color;
  if (g_albedo_mode != 0u) {
    if (material.bindless_slot < kPtBindlessAlbedoBase || material.bindless_slot >= kPtBindlessAlbedoBase + kPtBindlessAlbedoCapacity
        || material.bindless_meta == 0u) {
      PtCount(82u);
      return false;
    }
    const uint mips = material.bindless_meta & 15u;
    const float texture_size = (float)max((material.bindless_meta >> 4) & 0x3FFFu, (material.bindless_meta >> 18) & 0x3FFFu) + 1.0;
    // M4.5b: one pixel spans hit_dist / (0.5 * height * proj_y) metres, proj_y the vertical projection scale (the length of
    // the view-projection's y row); the texture spans uv_per_meter * texture_size texels per metre.
    const float pixel_world_size = hit_dist / (0.5 * (float)max(g_size.y, 1u) * max(length(g_pt_view_proj[1].xyz), 1e-6));
    const float lod = clamp(log2(max(pixel_world_size * uv_per_meter * texture_size, 1e-4)) + g_bindless_lod_bias,
                            0.0, (float)max(mips, 1u) - 1.0);
    const uint sampler_index = ((material.swizzle >> 1) & 3u) + 4u * ((material.swizzle >> 3) & 3u);
    const Texture2D<float4> mirror = ResourceDescriptorHeap[NonUniformResourceIndex(material.bindless_slot)];
    const SamplerState mirror_sampler = SamplerDescriptorHeap[NonUniformResourceIndex(sampler_index)];
    albedo = saturate(mirror.SampleLevel(mirror_sampler, float2(uv.x + material.scroll.x, 1.0 - (uv.y + material.scroll.y)), lod).rgb);
    if ((material.swizzle & 1u) != 0u) albedo = albedo.rrr;  // cb_tex_swizzle bit 0: a single-channel texture
    albedo = saturate(albedo * tint);
    PtCount(80u);
    uint previous;
    InterlockedAdd(g_pt_counters[83u], uint(lod * 256.0 + 0.5), previous);
    material_index = material1 - 1u;
    return true;
  }
  uint atlas_width;
  uint atlas_height;
  uint atlas_slices;
  g_albedo_atlas.GetDimensions(atlas_width, atlas_height, atlas_slices);
  if (atlas_width == 0u || atlas_width != atlas_height || material.slice >= atlas_slices) return false;
  // Bilinear (A43b), addressed per axis like the game's t0 sampler (A44b.3): wrap blends across the seam, the other
  // modes repeat the edge texel.
  const uint address_u = (material.swizzle >> 1) & 3u;
  const uint address_v = (material.swizzle >> 3) & 3u;
  const float2 texel = float2(PtAtlasAddress(uv.x + material.scroll.x, address_u),
                              PtAtlasAddress(1.0 - (uv.y + material.scroll.y), address_v)) * atlas_width - 0.5;
  const float2 origin = floor(texel);
  const float2 f = texel - origin;
  const int last = (int)atlas_width - 1;
  const uint x0 = address_u == 0u ? (uint)((int)origin.x + (int)atlas_width) % atlas_width : (uint)clamp((int)origin.x, 0, last);
  const uint y0 = address_v == 0u ? (uint)((int)origin.y + (int)atlas_width) % atlas_width : (uint)clamp((int)origin.y, 0, last);
  const uint x1 = address_u == 0u ? (x0 + 1u) % atlas_width : (uint)clamp((int)origin.x + 1, 0, last);
  const uint y1 = address_v == 0u ? (y0 + 1u) % atlas_width : (uint)clamp((int)origin.y + 1, 0, last);
  const float3 c00 = g_albedo_atlas.Load(int4(x0, y0, material.slice, 0)).rgb;
  const float3 c10 = g_albedo_atlas.Load(int4(x1, y0, material.slice, 0)).rgb;
  const float3 c01 = g_albedo_atlas.Load(int4(x0, y1, material.slice, 0)).rgb;
  const float3 c11 = g_albedo_atlas.Load(int4(x1, y1, material.slice, 0)).rgb;
  albedo = saturate(lerp(lerp(c00, c10, f.x), lerp(c01, c11, f.x), f.y));
  if ((material.swizzle & 1u) != 0u) albedo = albedo.rrr;  // cb_tex_swizzle bit 0: a single-channel texture
  albedo = saturate(albedo * tint);
  PtCount(81u);
  material_index = material1 - 1u;
  return true;
}
// A42c learned albedo: a character triangle (20-bit id from the TLAS InstanceID, local triangle) or a 25 cm world cell and face
// of a camera-visible static instance without an atlas slice (A52: alpha-tested ones included). uint2(slot, tag); tag 0 = no entry for this hit.
uint2 PtLearnedSlot(uint instance, uint mesh, uint prim, float3 position, float3 nh) {
  if (g_learned_albedo == 0u || instance == 0xFFFFFFFFu || prim == 0xFFFFFFFFu) return uint2(0u, 0u);
  uint tag;
  if (mesh == DYNAMIC_MESH_MARKER) {
    tag = PtHash(((instance & 0xFFFFFu) * 0x9E3779B1u) ^ PtHash(prim));
  } else {
    uint instance_count;
    uint instance_stride;
    g_trace_instances.GetDimensions(instance_count, instance_stride);
    if (instance >= instance_count) return uint2(0u, 0u);
    const WorldInstanceGPU descriptor = g_trace_instances[instance];
    // header.w: albedo material + 1, accepted only on a steep face of a planar (A50 M1) material, which PtAtlasAlbedo skips;
    // header.z: alpha slot + 1, accepted only without an atlas material (A52: unsliced alpha foliage); visibility.w > 0.5:
    // a moving P2b record (G4)
    if (descriptor.header.w != 0.0) {
      uint material_count;
      uint material_stride;
      g_albedo_materials.GetDimensions(material_count, material_stride);
      if (!isfinite(descriptor.header.w) || (uint)descriptor.header.w > material_count) return uint2(0u, 0u);
      const AlbedoMaterialGPU material = g_albedo_materials[(uint)descriptor.header.w - 1u];
      if (material.planar == 0.0 || abs(nh.y) >= 0.5) return uint2(0u, 0u);
    }
    if ((descriptor.header.z != 0.0 && descriptor.header.w != 0.0) || descriptor.visibility.w > 0.5
        || ((uint)(descriptor.visibility.z + 0.5) & INSTANCE_CAMERA_VISIBLE) == 0u) return uint2(0u, 0u);
    const uint3 cell = asuint(int3(floor(position * 4.0)));
    const uint3 face = asuint(PtMaterialKeyNormal(nh));
    tag = PtHash(0x68E31DA4u ^ PtHash(cell.x ^ PtHash(cell.y ^ PtHash(cell.z ^ PtHash(face.x ^ face.y * 3u ^ face.z * 7u)))));
  }
  tag = max(tag, 1u);
  return uint2(PtHash(tag) & (g_mat_capacity - 1u), tag);
}
float3 PtLearnedRgb(uint packed) { return float3(packed & 255u, (packed >> 8) & 255u, (packed >> 16) & 255u) * (1.0 / 255.0); }
// A53: the reflection-world debug source (PT_REFL_WORLD_SOURCE_*) in debug_source bits 5..9, with the reflective and character
// bits; an emissive or glowing material shows as emissive whatever served it.
void PtSetWorldSource(inout PtMaterial m, uint source) {
  const uint shown = (m.emissive_unlit > 0.0 || m.glow_mul > 0.0) ? PT_REFL_WORLD_SOURCE_EMISSIVE : source;
  m.debug_source |= (m.reflective ? 8u : 0u) | (m.character ? 16u : 0u) | (shown << 5);
}
// The material at a bounce hit: the G-buffer at the visible surface, then the albedo atlas, then (static only) the cache, then learned albedo, else grey 0.5.
// allow_gbuffer (A53): false skips the visible-surface lookup, so the reflection-world debug view sees the off-screen material.
// hit_t (M4.5b): the ray distance of the hit, for the bindless mip; 0 or not finite takes the camera distance.
// key_normal (A64 M2): the static hit's smooth vertex normal where usable, else nh; keys the static cache reads like the
// G-buffer shading normal world_pt_material_write keys its writes with.
PtMaterial PtHitMaterial(float3 position, float3 nh, float3 key_normal, uint instance, uint mesh, uint prim, uint vertex,
                         float2 bary, float hit_t, bool allow_gbuffer) {
  PtMaterial m;
  m.albedo = float3(0.5, 0.5, 0.5); m.roughness = 1.0; m.f0 = float3(0.04, 0.04, 0.04); m.spec_scale = 1.0; m.character = false; m.reflective = false;
  m.lamp_scale = 1.0; m.emissive_unlit = 0.0; m.glow_mul = 0.0; m.normal = 0.0; m.cache_level = 0u;
  m.shadow_color = 0.0; m.fog_intensity = 1.0;
  m.debug_source = 2u; m.debug_index = 0u;
  if (g_mat_enabled == 0u) {
    PtSetWorldSource(m, PT_REFL_WORLD_SOURCE_FALLBACK);
    return m;
  }
  const float4 clip = mul(g_pt_view_proj, float4(position, 1.0));
  if (allow_gbuffer && clip.w > 1e-6) {
    const float2 uv = float2(clip.x / clip.w * 0.5 + 0.5, 0.5 - clip.y / clip.w * 0.5);
    if (all(uv >= 0.0) && all(uv < 1.0)) {
      const uint2 pixel = min(uint2(uv * float2(g_size)), g_size - 1u);
      const float depth = g_pt_depth.Load(int3(pixel, 0));
      const float2 center = (float2(pixel) + 0.5) / float2(g_size);
      const float4 world_h = mul(g_pt_inv_view_proj, float4(center.x * 2.0 - 1.0, 1.0 - center.y * 2.0, depth, 1.0));
      const float3 visible = world_h.xyz / world_h.w;
      const float camera_distance = length(position - g_sharc_camera);
      if (depth > 0.0 && depth <= 1.0 && abs(world_h.w) > 1e-8
          && length(visible - position) <= 0.05 + 0.02 * camera_distance) {
        const PtMaterial gb = PtGBufferMaterial(pixel);
        const bool hit_character = mesh == DYNAMIC_MESH_MARKER;
        if (gb.character != hit_character) {
          PtCount(52u);
        } else if (hit_character && !(dot(DecodeFalcomMrtNormalAsGame(g_pt_normal.Load(int3(pixel, 0)).xy), nh) > 0.5)) {
          PtCount(53u);
        } else if (hit_character && abs(dot(visible - position, nh)) > 0.01 + 0.002 * camera_distance) {
          // A44b.3: the visible pixel is another layer of a character (an arm over the torso, bangs over the face): it
          // lies off the hit's tangent plane. The same surface stays within the depth reconstruction error.
          PtCount(54u);
        } else {
          PtCount(0u);
#if defined(PT_WATER_SURFACE)
          // A74 F4.0: the water pass reads SSR-layer depth/mrt0 with the main colour/mrt1/mrt2; on a water or glass pixel
          // the served material (and any learning below) mixes two layers.
          if ((g_pt_normal.Load(int3(pixel, 0)).w & 66u) != 0u) PtCount(102u);
#endif
          m = gb;
          const uint2 learned = PtLearnedSlot(instance, mesh, prim, position, nh);
          if (learned.y != 0u) {
            const uint2 old = g_pt_learned_albedo[learned.x];
            const uint count = old.x == learned.y ? (old.y >> 24) : 0u;
            if (count < 16u || ((g_frame ^ learned.x) & 7u) == 0u) {
              const float3 albedo = count == 0u ? m.albedo : lerp(PtLearnedRgb(old.y), m.albedo, 1.0 / float(min(count + 1u, 16u)));
              const uint3 q = uint3(saturate(albedo) * 255.0 + 0.5);
              g_pt_learned_albedo[learned.x] = uint2(learned.y, q.r | (q.g << 8) | (q.b << 16) | (min(count + 1u, 255u) << 24));
              PtCount(48u);
            }
          }
          // A48c: a static hit with an atlas material learns the G-buffer / atlas albedo ratio and the material fields. The
          // header.w test first keeps PtAtlasAlbedo's unsliced counters (43, 45-47) to atlas-branch lookups.
          uint instance_count;
          uint instance_stride;
          g_trace_instances.GetDimensions(instance_count, instance_stride);
          uint calib_count;
          uint calib_stride;
          g_pt_atlas_calib.GetDimensions(calib_count, calib_stride);
          float3 atlas_texel = 0.0;
          uint material = 0xFFFFFFFFu;
          bool atlas_layered = false;
          uint atlas_unsliced;
          // Nested ifs: HLSL 2018 does not short-circuit &&, and PtAtlasAlbedo must not run for unsliced instances.
          // A66: a character pixel stores forward-lit toon colour, not albedo, so a character hit learns nothing.
          if (g_atlas_calibration != 0u && calib_count != 0u && !hit_character && instance < instance_count
              && isfinite(m.lamp_scale)) {
            if (g_trace_instances[instance].header.w != 0.0) {
              // A50 M1 / A51: planar and multi-layer materials never learn a ratio or fields: the atlas holds only their base
              // layer. M4: they learn only the mean atlas albedo, the reference of the layered detail modulation.
              if (!PtAtlasAlbedo(position, nh, instance, mesh, prim, vertex, bary, camera_distance, atlas_texel, material, atlas_layered,
                                 atlas_unsliced)) material = 0xFFFFFFFFu;
            }
          }
          if (material < calib_count) {
            // A62 M1: at most one write per frame while fewer than 16 ratio samples were seen, then one per 8 frames.
            const uint peek = g_pt_atlas_calib[material].ratio.w;
            const uint peek_last = g_pt_atlas_calib[material].extra.w;
            const uint peek_seen = (g_pt_atlas_calib[material].mean.z >> 8) & 255u;
            if ((peek & 0x80000000u) == 0u && peek_last != g_frame && (peek_seen < 16u || (g_frame - peek_last) >= 8u)) {
              if (max(atlas_texel.r, max(atlas_texel.g, atlas_texel.b)) < 0.04
                  || max(m.albedo.r, max(m.albedo.g, m.albedo.b)) < 0.02) {
                // A53: a dark texel or pixel (another surface or layer, a shadowed crease) is no evidence about the ratio:
                // it is skipped (counter 74), never counted as a disagreement.
                PtCount(74u);
              } else {
                uint previous;
                InterlockedOr(g_pt_atlas_calib[material].ratio.w, 0x80000000u, previous);
                if ((previous & 0x80000000u) == 0u) {
                  DeviceMemoryBarrier();
                  const uint3 old_ratio = g_pt_atlas_calib[material].ratio.xyz;
                  const uint4 old_mean = g_pt_atlas_calib[material].mean;
                  const uint count = previous & 255u;
                  const uint4 old_extra = g_pt_atlas_calib[material].extra;
                  // A62 M1: the cadence is checked again under the lock; a thread that lost the race releases unchanged.
                  const uint locked_seen = (old_mean.z >> 8) & 255u;
                  if (old_extra.w != g_frame && (locked_seen < 16u || (g_frame - old_extra.w) >= 8u)) {
                    const uint scalar_count = old_extra.z & 255u;
                    // A52 / A61 P2a: an emissive or glowing pixel is not a diffuse ratio sample; it learns only the scalar fields.
                    const bool sample_emissive = m.emissive_unlit > 0.0 || m.glow_mul > 0.0;
                    // A52: the first sample seeds the ratio (a tinted G-buffer against raw Tex0 is what calibration learns); a
                    // later sample disagrees when its G-buffer / atlas ratio differs from the running ratio in chromaticity
                    // (0.08) or by more than 2x in luminance. A53: under the lock every ratio sample moves an EMA disagreement
                    // rate; only an agreeing sample updates the ratio and the mean
                    // atlas albedo. A62 M1: the EMAs average up to 128 samples and the ratio statistics freeze after 128 seen
                    // samples; the ratio disables at a rate of 0.30 and re-enables only at 0.15 (hysteresis bit 17 of extra.z).
                    const float3 luma = float3(0.2126, 0.7152, 0.0722);
                    const float3 sample_ratio = clamp(m.albedo / max(atlas_texel, 1.0 / 255.0), 0.25, 4.0);
                    const float3 running_ratio = float3(f16tof32(old_ratio.x), f16tof32(old_ratio.x >> 16), f16tof32(old_ratio.y));
                    const float3 sample_chroma = sample_ratio / (sample_ratio.r + sample_ratio.g + sample_ratio.b);
                    const float3 running_chroma = running_ratio / max(running_ratio.r + running_ratio.g + running_ratio.b, 1e-4);
                    const bool disagrees = !atlas_layered && count != 0u
                        && (any(abs(sample_chroma - running_chroma) > 0.08)
                            || abs(log2(dot(sample_ratio, luma) / max(dot(running_ratio, luma), 1e-4))) > 1.0);
                    uint seen = (old_mean.z >> 8) & 255u;
                    float rate = f16tof32(old_mean.y >> 16);
                    float3 ratio = running_ratio;
                    float3 mean_atlas = float3(f16tof32(old_mean.x), f16tof32(old_mean.x >> 16), f16tof32(old_mean.y));
                    uint ratio_count = count;
                    if (!sample_emissive && seen < 128u) {
                      rate = lerp(rate, disagrees ? 1.0 : 0.0, 1.0 / float(min(seen + 1u, 128u)));
                      seen = min(seen + 1u, 255u);
                      if (disagrees) {
                        PtCount(69u);
                      } else {
                        const float weight = 1.0 / float(min(count + 1u, 128u));
                        if (!atlas_layered) {
                          ratio = lerp(running_ratio, sample_ratio, weight);
                          PtCount(65u);
                        }
                        mean_atlas = lerp(mean_atlas, atlas_texel, weight);
                        ratio_count = min(count + 1u, 255u);
                      }
                    }
                    // A61 P2a: the scalar fields learn from every sample, so a layered or disagreeing material keeps them.
                    const float scalar_weight = 1.0 / float(min(scalar_count + 1u, 128u));
                    const float3 f0 = lerp(float3(old_ratio.z & 255u, (old_ratio.z >> 8) & 255u, (old_ratio.z >> 16) & 255u) / 255.0,
                                           saturate(m.f0), scalar_weight);
                    const float3 fields = lerp(float3(f16tof32(old_ratio.y >> 16), float(old_ratio.z >> 24) / 255.0, float(old_mean.z & 255u) / 255.0),
                                               float3(m.lamp_scale, saturate(m.roughness), saturate(m.spec_scale)), scalar_weight);
                    const float4 shadow_fog = lerp(float4(old_extra.x & 255u, (old_extra.x >> 8) & 255u, (old_extra.x >> 16) & 255u, old_extra.x >> 24) / 255.0,
                                                   float4(saturate(m.shadow_color), saturate(m.fog_intensity)), scalar_weight);
                    const float2 emissive_glow = lerp(float2(f16tof32(old_extra.y), f16tof32(old_extra.y >> 16)),
                                                      float2(saturate(m.emissive_unlit), clamp(m.glow_mul, 0.0, 65504.0)), scalar_weight);
                    const uint3 f08 = uint3(f0 * 255.0 + 0.5);
                    const uint4 shadow_fog8 = uint4(shadow_fog * 255.0 + 0.5);
                    // The emissive count stops with the scalar count at 255, so their fraction stays meaningful.
                    const uint emissive_count = ((old_extra.z >> 8) & 255u) + ((sample_emissive && scalar_count < 255u) ? 1u : 0u);
                    // A62 M1: reflective is the majority of the scalar samples, not the last writer.
                    const uint reflective_count = old_mean.w + ((m.reflective && scalar_count < 255u) ? 1u : 0u);
                    const uint new_scalar_count = min(scalar_count + 1u, 255u);
                    const bool ratio_disabled = (old_extra.z & 0x20000u) != 0u ? rate > 0.15 : rate >= 0.30;
                    g_pt_atlas_calib[material].ratio.xyz = uint3(f32tof16(ratio.r) | (f32tof16(ratio.g) << 16),
                                                                 f32tof16(ratio.b) | (f32tof16(fields.x) << 16),
                                                                 f08.r | (f08.g << 8) | (f08.b << 16) | (uint(fields.y * 255.0 + 0.5) << 24));
                    g_pt_atlas_calib[material].mean = uint4(f32tof16(mean_atlas.r) | (f32tof16(mean_atlas.g) << 16),
                                                            f32tof16(mean_atlas.b) | (f32tof16(rate) << 16),
                                                            uint(fields.z * 255.0 + 0.5) | (seen << 8), reflective_count);
                    g_pt_atlas_calib[material].extra = uint4(
                        shadow_fog8.r | (shadow_fog8.g << 8) | (shadow_fog8.b << 16) | (shadow_fog8.a << 24),
                        f32tof16(emissive_glow.x) | (f32tof16(emissive_glow.y) << 16),
                        new_scalar_count | (emissive_count << 8) | (old_extra.z & 0x10000u)
                            | (sample_emissive ? 0x10000u : 0u) | (ratio_disabled ? 0x20000u : 0u), g_frame);
                    const uint low = ratio_count | (reflective_count * 2u >= new_scalar_count ? 256u : 0u);
                    DeviceMemoryBarrier();
                    // Stores the sample count and releases bit 31: no other thread writes this word while the lock is held.
                    uint ignored;
                    InterlockedExchange(g_pt_atlas_calib[material].ratio.w, low, ignored);
                  } else {
                    uint ignored;
                    InterlockedExchange(g_pt_atlas_calib[material].ratio.w, previous, ignored);
                  }
                }
              }
            }
          }
          m.debug_source = 0u; m.debug_index = pixel.x | (pixel.y << 16);
          PtSetWorldSource(m, PT_REFL_WORLD_SOURCE_GBUFFER);
          return m;
        }
      }
    }
  }
  float3 atlas_albedo;
  uint atlas_material;
  bool atlas_layered;
  uint world_reason;  // A53: why the atlas did not serve the hit (debug views); PT_REFL_WORLD_SOURCE_FALLBACK = no specific reason
  const float lod_distance = isfinite(hit_t) && hit_t > 0.0 ? hit_t : length(position - g_sharc_camera);
  const bool atlas_hit = PtAtlasAlbedo(position, nh, instance, mesh, prim, vertex, bary, lod_distance, atlas_albedo, atlas_material,
                                       atlas_layered, world_reason);
  // A53 / M4: a material's mean atlas albedo, learned from at least 4 on-screen samples, is the reference of the cache tint and
  // of the layered detail modulation below.
  uint calib_count;
  uint calib_stride;
  g_pt_atlas_calib.GetDimensions(calib_count, calib_stride);
  bool mean_known = false;
  float3 ref_atlas = 0.0;
  uint mean_seen = 0u;
  PtAtlasCalib calib = (PtAtlasCalib)0;
  bool ratio_applies = false;
  // A66: a character hit takes no calibration; its atlas albedo is used raw.
  if (atlas_hit && g_atlas_calibration != 0u && mesh != DYNAMIC_MESH_MARKER && atlas_material < calib_count) {
    calib = g_pt_atlas_calib[atlas_material];
    // A62 M1: an entry read while a writer holds the lock may be torn; this hit takes no calibration.
    if ((calib.ratio.w & 0x80000000u) != 0u) calib = (PtAtlasCalib)0;
    const uint ratio_count = calib.ratio.w & 255u;
    if (ratio_count >= 4u) {
      mean_known = true;
      ref_atlas = float3(f16tof32(calib.mean.x), f16tof32(calib.mean.x >> 16), f16tof32(calib.mean.y));
      mean_seen = (calib.mean.z >> 8) & 255u;
    }
    // A61 P2a: why a calibrated material's albedo ratio is not applied (86 few samples, 87 disagreement, 88 layered). A62 M1:
    // 4 samples and the hysteresis bit (disabled at 0.30, re-enabled at 0.15).
    if (atlas_layered) {
      PtCount(88u);
    } else if (ratio_count < 4u) {
      PtCount(86u);
    } else if ((calib.extra.z & 0x20000u) != 0u) {
      PtCount(87u);
    } else {
      ratio_applies = true;
    }
  }
  const float3 calib_ratio = float3(f16tof32(calib.ratio.x), f16tof32(calib.ratio.x >> 16), f16tof32(calib.ratio.y));
  if (mesh == DYNAMIC_MESH_MARKER) {
    // A44b.1: a character hit takes atlas, learned, then the material cache, then grey. Roughness and F0 are the
    // character constants on every path, as PtGBufferMaterialFrom writes them. A66: the atlas albedo is used raw.
    PtCount(42u);
    m.character = true; m.roughness = g_mat_char_roughness; m.f0 = g_mat_char_f0;
    if (atlas_hit) {
      PtCount(41u);
      PtCount(51u);
      m.albedo = atlas_albedo;
      m.debug_source = 5u;
      PtSetWorldSource(m, PT_REFL_WORLD_SOURCE_ATLAS_RAW);
      return m;
    }
  } else {
    if (atlas_hit) {
      PtCount(41u);
      PtMaterial cached;
      // A66: a character cell holds forward-lit toon colour; a static hit never reads it.
      const bool cache_hit = PtCacheMaterial(position, key_normal, cached) && !cached.character;
      // A64 M2: a smooth key normal agrees with its cell's G-buffer normal within 0.70; a face normal keeps 0.90/0.92.
      const bool smooth_key = any(key_normal != nh);
      if (cache_hit) { m = cached; PtCount(44u); }  // roughness, F0 and flags stay from the cache when it has an entry
      uint world_source = PT_REFL_WORLD_SOURCE_LAYERED_CACHE;
      const float3 luma = float3(0.2126, 0.7152, 0.0722);
      if (atlas_layered && cache_hit) {
        // A50 M1 / A51: the atlas holds only the base layer of a planar or multi-layer draw; the cache saw the visible layer.
        // M4: the texel against the mean atlas albedo (luminance, clamped to [0.35, 2.5]) modulates the cached albedo, so
        // the layer keeps the texture's high-frequency detail; dark rock blends in and bright stone does not blow out.
        PtCount(67u);
        if (mean_known) {
          m.albedo = saturate(cached.albedo * clamp(dot(atlas_albedo, luma) / max(dot(ref_atlas, luma), 0.04), 0.35, 2.5));
          PtCount(85u);
        }
      } else {
        m.albedo = atlas_albedo;
        m.debug_source = 5u;
        world_source = PT_REFL_WORLD_SOURCE_ATLAS_RAW;
        // A66: the cache tint applies only where the texel agrees with the raw mean atlas albedo in chromaticity (0.08)
        // and within 2x in luminance, so a multi-colour texture's off-mean texels keep their own colour.
        const float3 raw_ref_atlas = ref_atlas;
        const float3 atlas_chroma = atlas_albedo / max(atlas_albedo.r + atlas_albedo.g + atlas_albedo.b, 1e-4);
        const float3 ref_chroma = raw_ref_atlas / max(raw_ref_atlas.r + raw_ref_atlas.g + raw_ref_atlas.b, 1e-4);
        const bool texel_near_mean = all(abs(atlas_chroma - ref_chroma) <= 0.08)
            && abs(log2(max(dot(atlas_albedo, luma), 1e-4) / max(dot(raw_ref_atlas, luma), 1e-4))) <= 1.0;
        // A48c: a learned material takes its calibrated albedo (never a planar or multi-layer one, A50 M1 / A51) while its
        // disagreement rate is below a quarter (A53 EMA).
        if (ratio_applies) {
          m.albedo = saturate(atlas_albedo * calib_ratio);
          ref_atlas = saturate(ref_atlas * calib_ratio);
          world_source = PT_REFL_WORLD_SOURCE_ATLAS_CALIBRATED;
          PtCount(66u);
        }
        // A53: the cache saw this surface on screen (tints, vertex colours, detail maps). Its albedo against the material's
        // mean atlas albedo is a spatial tint, so the texel keeps its own detail; the tint is clamped to [0.5, 2]. M4: only
        // a confident mean (16 samples), a fine cell whose normal agrees with the hit and a tint within 2x in luminance
        // apply it, so a cell straddling a shadow or material boundary does not print a seam.
        if (cache_hit && mean_known && texel_near_mean && !atlas_layered && mean_seen >= 16u && cached.cache_level == kPtMaterialFine
            && dot(cached.normal, key_normal) > (smooth_key ? 0.7 : 0.9)) {
          const float3 tint = cached.albedo / max(ref_atlas, 0.04);
          if (abs(log2(max(dot(tint, luma), 1e-4))) <= 1.0) {
            m.albedo = saturate(m.albedo * clamp(tint, 0.5, 2.0));
            PtCount(75u);
          }
        } else if (cache_hit && mean_known && texel_near_mean && !atlas_layered && !ratio_applies && mean_seen >= 16u
                   && cached.cache_level != kPtMaterialFine && dot(cached.normal, key_normal) > (smooth_key ? 0.7 : 0.92)) {
          // A63 M4: a disagreeing (vertex-coloured) material keeps a coarser cell's tint, clamped to [0.65, 1.5], so a fine
          // cell's eviction does not pop it to the raw texel.
          const float3 tint = cached.albedo / max(ref_atlas, 0.04);
          if (abs(log2(max(dot(tint, luma), 1e-4))) <= 1.0) {
            m.albedo = saturate(m.albedo * clamp(tint, 0.65, 1.5));
            PtCount(75u);
          }
        }
      }
      // A61 P2a: the scalar fields apply after 4 samples whatever the ratio state. Emission applies only where at least half
      // the samples were emissive, so a mixed atlas does not glow off screen.
      const uint scalar_count = calib.extra.z & 255u;
      if (scalar_count >= 4u) {
        m.shadow_color = float3(calib.extra.x & 255u, (calib.extra.x >> 8) & 255u, (calib.extra.x >> 16) & 255u) / 255.0;
        m.fog_intensity = float(calib.extra.x >> 24) / 255.0;
        // A62 M1: a fine cache cell saw this surface; it keeps its own F0, roughness, spec scale, reflective, lamp and emission.
        if (!(cache_hit && cached.cache_level == kPtMaterialFine)) {
          m.lamp_scale = f16tof32(calib.ratio.y >> 16);
          m.f0 = float3(calib.ratio.z & 255u, (calib.ratio.z >> 8) & 255u, (calib.ratio.z >> 16) & 255u) / 255.0;
          m.roughness = float(calib.ratio.z >> 24) / 255.0;
          m.spec_scale = float(calib.mean.z & 255u) / 255.0;
          m.reflective = (calib.ratio.w & 256u) != 0u;
          const float emissive_unlit = f16tof32(calib.extra.y);
          const float glow_mul = f16tof32(calib.extra.y >> 16);
          const float emissive_fraction = float((calib.extra.z >> 8) & 255u) / float(scalar_count);
          if ((emissive_unlit >= 0.15 || glow_mul >= 0.15) && emissive_fraction >= 0.5) {
            m.emissive_unlit = emissive_unlit;
            m.glow_mul = glow_mul;
          }
        }
        if (!ratio_applies) PtCount(89u);
      }
      PtSetWorldSource(m, world_source);
      return m;
    }
    if (world_reason == PT_REFL_WORLD_SOURCE_LAYERED_STEEP) PtCount(68u);
    PtMaterial cached;
    if (PtCacheMaterial(position, key_normal, cached)) {
      PtCount(1u);
      m = cached;
      PtSetWorldSource(m, world_reason != PT_REFL_WORLD_SOURCE_FALLBACK ? world_reason
                                                                         : PT_REFL_WORLD_SOURCE_CACHE_FINE + cached.cache_level - kPtMaterialFine);
      return m;
    }
  }
  const uint2 learned = PtLearnedSlot(instance, mesh, prim, position, nh);
  if (learned.y != 0u) {
    const uint2 entry = g_pt_learned_albedo[learned.x];
    if (entry.x == learned.y && (entry.y >> 24) != 0u) {
      PtCount(m.character ? 50u : 49u);
      m.albedo = PtLearnedRgb(entry.y);
      m.debug_source = 6u;
      PtSetWorldSource(m, world_reason != PT_REFL_WORLD_SOURCE_FALLBACK ? world_reason : PT_REFL_WORLD_SOURCE_LEARNED);
      return m;
    }
  }
  PtMaterial cached;
  if (m.character && PtCacheMaterial(position, nh, cached)) {
    PtCount(1u);
    m.albedo = cached.albedo; m.debug_source = cached.debug_source; m.debug_index = cached.debug_index;
    PtSetWorldSource(m, PT_REFL_WORLD_SOURCE_CACHE_FINE + cached.cache_level - kPtMaterialFine);
    return m;  // character roughness/F0 kept
  }
  PtCount(2u);
  if (atlas_layered) m.albedo = float3(0.35, 0.35, 0.35);  // A50 M1 / A51: an unseen steep layered face (cliff rock), not its grass
  PtSetWorldSource(m, world_reason);
  return m;
}
// A bounce hit's cache data (OpenRemix pathtrace.comp:1097-1124): placed slightly above the surface, toward the ray.
SharcHitData PtSharcHit(float3 position, float3 nh, float3 dir, float3 albedo) {
  SharcHitData data;
  data.positionWorld = PtCachePosition(position, nh);
  data.normalWorld = nh;
  data.radianceDirectionWorld = -dir;
  data.radianceDirectionWeight = 0;
  data.materialDemodulation = max(albedo, float3(0.05, 0.05, 0.05));
  return data;
}
