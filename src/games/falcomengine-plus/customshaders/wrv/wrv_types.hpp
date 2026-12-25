#pragma once

// Shared WRV state: tiers, ambient-occlusion composition modes, debug views,
// per-pass GPU timings, the M0 runtime census and the in-memory debug log ring.
//
// The ring buffer is the only WRV log. It is fixed size and lives in this
// process only; nothing here may call renodx::utils::log or reshade::log.

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <format>
#include <shared_mutex>
#include <string>
#include <string_view>

namespace falcom_wrv {

enum class WrvTier : uint8_t {
  Off = 0,
  Low = 1,
  Mid = 2,
  High = 3,
  Custom = 4,
};

// Supported executables. The backend and wrv_radiance select depth/material/shadow inputs by profile; Unsupported fails
// loudly instead of silently leaving the tier at Off.
enum class WrvGameProfile : uint8_t {
  Unsupported = 0,
  Sora1st = 1,
  Sora2nd = 2,
  Kai = 3,
};

enum class WrvAoMode : uint8_t {
  Off = 0,
  HybridMacro = 1,
  Unified = 2,
};

enum class WrvDebugView : uint8_t {
  OFF = 0,
  VOXEL_ALBEDO = 1,
  VOXEL_NORMAL = 2,
  CASCADE_ID = 3,
  VOXEL_RADIANCE = 4,
  ANISO_MIP = 5,
  RAYMARCH_VOLUME = 6,
  DIFFUSE_GI_RAW = 7,
  DIFFUSE_GI_DENOISED = 8,
  AO_DENOISED = 9,
  SKY_VISIBILITY = 10,
  SKY_LIGHT = 11,
  REFLECTION_GUIDE = 12,
  REFLECTION_TRACE_RAW = 13,
  REFLECTION_FINAL = 14,
  SSR_CONFIDENCE = 15,
  REFLECTION_SOURCE = 16,
  WATER_REFLECTION = 17,
  REFLECTION_CACHE = 18,
  PROBE_COVERAGE = 19,
  PROBE_PANORAMA = 20,
  PROBE_TRACE = 21,
  PROBE_COLOUR = 22,
  // M3.24e: painted by the water trace into its own output, so the game's later water composite shows it.
  WATER_SOURCE = 23,
  // M3.24k: paints why the water screen-space ray was accepted or rejected, in the same water-pixel output.
  WATER_SSR_REJECT = 24,
  // M4.2d: inspects the traced forward opaque character (frr_char) and glass (frr_glass) reflection targets.
  FORWARD_REFLECTION = 25,
  COUNT = 26,
};

// M1 clipmap shape. Low: 3 cascades, Mid/High: 4, all with the same integer grid per cascade. Custom stores up to eight
// cascades in the same shared grid; the per-cascade values live in WrvCustomVolume below.
inline constexpr uint32_t kMaxWrvCascades = 8u;
// Six directional faces per voxel: +X, -X, +Y, -Y, +Z, -Z.
inline constexpr uint32_t kWrvFaceCount = 6u;
// A voxel radiance texture carries mip 0 plus mip_count - 1 downsampled levels.
inline constexpr uint32_t kWrvAnisoMipCount = 3u;
inline constexpr uint32_t kWrvAnisoMipDivisor = 4u;  // mip 2 is 1/4 along each axis
// M2.2 SH pyramid depth: log2(16) mips starting at 1/2 resolution (1/2, 1/4, 1/8, 1/16).
inline constexpr uint32_t kWrvShMaxLevels = 4u;
// Explicit per-level SRV/UAV slots a WRV pyramid allocates. The SH chain uses kWrvShMaxLevels of them and the M3.2
// depth pyramid uses kWrvHizLevels, so one texture type and one creation helper serve both.
inline constexpr uint32_t kWrvPyramidMaxLevels = 10u;
// M3.2 depth pyramid: full-resolution level 0 plus nine halvings, i.e. 512-texel cells at the coarsest level. The
// traversal clamps to this count, so a ray never leaves the chain.
inline constexpr uint32_t kWrvHizLevels = 10u;
inline constexpr uint32_t kWrvDummyRtvSize = 128u;
// Persistent world-space lamp cache: capacity, TTL, and the camera-jump thresholds that force a burst refresh or a wipe.
inline constexpr uint32_t kWrvLampCapacity = 256u;
inline constexpr uint64_t kWrvLampTtlMs = 30000u;
// Two same-kind samples this close are one moving fixture, not two lamps: the 1 cm key separates distinct fixtures, this
// radius folds a mover's successive keys back into a single slot. The eviction reach is derived per tier in wrv_backend.hpp.
inline constexpr float kWrvLampMergeMeters = 0.05f;
inline constexpr float kWrvLampBurstMeters = 4.f;
inline constexpr float kWrvLampWipeMeters = 12.f;
inline constexpr uint64_t kWrvLampSampleIntervalFrames = 8u;
inline constexpr uint32_t kWrvLampBurstFrames = 8u;

// b11 WrvClipmap, mirrored by wrv_common.hlsli. cascade_origin is an integer voxel origin per cascade; world meters are
// cascade_origin * cascade_voxel_size. Every row below is one 16-byte constant register.
struct alignas(16) WrvClipmapCb {
  int32_t cascade_origin[kMaxWrvCascades][4];
  float cascade_voxel_size[kMaxWrvCascades][4];
  uint32_t grid_dim[4];           // x grid_x, y grid_y, z grid_z, w cascade_count
  uint32_t frame_index;           // c9.x
  uint32_t lamp_count;            // c9.y
  uint32_t voxel_octants_mask;    // c9.z (informational; the GPU mask is authoritative)
  float cascade_blend_width;      // c9.w: cascade blend shell in voxels
  float camera_pos[4];            // c10.xyz, c10.w = bounce_gain
  uint32_t internal_depth_w;      // c11.x
  uint32_t internal_depth_h;      // c11.y
  float sun_shadow[2];            // c11.zw: x sun shadow steps, y step in voxels
  float sun_dir[4];               // c12.xyz = direction toward the sun
  float sun_color[4];             // c13.rgb
  float relight_scale[4];         // c14: x sun, y lamp, z emissive bounce scale, w shadow fill scale
};
static_assert(sizeof(WrvClipmapCb) == 368u, "WrvClipmapCb mirrors cbuffer WrvClipmap at b11");

// b12 WrvPass, shared by every compute pass. The first four rows are the generic pass selectors; the tail carries the
// AO cone-pass tuning and is unused by the other passes. Per-pass meaning of flags: mips uses flags.z as the mip level
// and flags.w as the plane size, inject uses flags.z as the profile index, flags.w as the foliage-exclusion gate and
// flags.x as the inject-key test gate, the cone pass uses flags.y for depth polarity through wrv_trace_state.
struct alignas(16) WrvPassCb {
  uint32_t state[4];       // x cascade, y slice_start, z slice_count, w face; floor probe: x mode, y floor slot
  int32_t clear_min[4];    // xyz camera-window voxel min
  int32_t clear_extent[4]; // xyz count of voxels to clear
  uint32_t flags[4];       // x debug_view, y depth_inverted, z mip_level/profile, w plane_size/foliage gate
  uint32_t trace_state[4]; // x trace divisor, y foliage exclusion (0/1), z float bits of the voxel temporal blend weight,
                           // w world cache write bit 0 mrt0 available
  float ao_params[4];      // x radius (m), y falloff power, z foliage value, w cone aperture scale; floor probe: camera xyz
  float micro_params[4];   // x detail strength, y detail radius (m), z detail slices, w detail steps per side
};
static_assert(sizeof(WrvPassCb) == 112u, "WrvPassCb mirrors cbuffer WrvPass at b12");

// b10 WrvCone: the AO cone pass (wrv_diffuse_ao.cs_5_0.hlsl). Three 16-byte rows.
struct alignas(16) WrvConeCb {
  uint32_t dims[4];   // x trace_w, y trace_h, z/w character macro/micro AO (floats through bit_cast)
  float lists[4];     // x AO cone count, y AO max steps, z normal bias (voxels), w game profile index
  uint32_t flags[4];  // x depth_inverted, y AO IS-FAST noise (0/1), z write_ao, w frame_index
};
static_assert(sizeof(WrvConeCb) == 48u, "WrvConeCb mirrors the AO cbuffer WrvCone at b10");

// b10 WrvAoDenoise: the slim WRV AO chain (wrv_ao_denoise.cs_5_0.hlsl, wrv_ao_filter.cs_5_0.hlsl). Four 16-byte rows.
struct alignas(16) WrvAoDenoiseCb {
  uint32_t size[4];     // x trace_w, y trace_h, z full_w, w full_h
  float temporal[4];    // x history weight, y depth rejection, z normal rejection, w history length cap
  float spatial[4];     // x depth sigma (percent of distance), y normal power, z filter step, w filter iterations
  uint32_t state[4];    // x history valid (0/1), y trace divisor, z depth inverted, w filter radius scale
};
static_assert(sizeof(WrvAoDenoiseCb) == 64u, "WrvAoDenoiseCb mirrors cbuffer WrvAoDenoise at b10");

// b10 WrvSh: the M2.2 Order-1 SH downscaling chain (wrv_gi_dn_downsample, wrv_gi_sh_trace, wrv_gi_sh_upsample,
// wrv_gi_sh_eval). Four 16-byte rows; the dims row is always (dst_w, dst_h, src_w, src_h) so the same buffer serves the
// downsample, the trace, the progressive upsample and the fused final evaluation.
struct alignas(16) WrvShCb {
  uint32_t dims[4];       // x dst_w, y dst_h, z src_w, w src_h
  uint32_t flags[4];      // x flag bits (see kWrvShFlag*), y cone count, z step count, w frame index (IS-FAST)
  float trace[4];         // x cone tan_half, y max march distance (m), z origin normal bias (voxels), w deringing
  float upscale[4];       // x normal power, y depth epsilon, z 1/256 depth normalisation, w sky fallback strength
  float sky[4];           // x strength, y replace, z saturation, w occlusion power
};
static_assert(sizeof(WrvShCb) == 80u, "WrvShCb mirrors cbuffer WrvSh at b10");

// b10 WrvGiShTemporal: the SH temporal reprojector (wrv_gi_sh_temporal.cs_5_0.hlsl). Four 16-byte rows.
struct alignas(16) WrvGiShTemporalCb {
  uint32_t size[4];       // x trace_w, y trace_h, z full_w, w full_h
  float temporal[4];      // x history weight, y depth rejection, z normal rejection, w history length cap
  uint32_t state[4];      // x history valid (0/1), y Luma L1 packing (0/1), z trace divisor, w unused
  float misc[4];          // x dn .r distance scale (256), y/z/w unused
};
static_assert(sizeof(WrvGiShTemporalCb) == 64u, "WrvGiShTemporalCb mirrors cbuffer WrvGiShTemporal at b10");

// b10 WrvReflection: the M3.1 guide and resolve, the M3.2 screen-space trace, the M3.24 probe trace and the M3.3
// denoiser. Mirrored by wrv_reflection_common.hlsli. The previous view-projection is not part of this block: the DNSR
// temporal pass reads it from b1, the WRV copy of the previous frame's cb_scene.
struct alignas(16) WrvReflectionCb {
  uint32_t dims[4];       // x trace_w, y trace_h, z full_w, w full_h
  uint32_t flags[4];      // x profile, y depth inverted, z trace divisor, w history valid
  float miss[4];          // x miss fallback, y strength, z env cube face texels, w env cube mip count
  float denoise[4];       // x temporal strength, y clamp sigma, z mirror sharpness, w probe swap transition
  float roughness[4];     // x roughness scale, y roughness curve, z mirror threshold, w water edge feather radius in
                          // texels (0 off)
  float trace[4];         // x SSR occluded hits (0 reject, 1 continue), y water occluded fill (0 off, 1 neighbour,
                          // 2 game style), z water intensity, w water roughness mode
  float apply[4];         // x surfaces, y crystal, z planar mirrors, w water confidence
  float fallback[4];      // x rough fallback start, y rough fallback width, z water custom roughness, w water temporal
                          // strength
  uint32_t ssr[4];        // x enable, y colour source, z rays per quad, w most detailed mip
  float ssr_fade[4];      // x roughness cutoff, y roughness fade width, z grazing fade start, w grazing fade end
  float ssr_hit[4];       // x edge fade, y confidence strength, z depth thickness (m), w max ray length (m)
  uint32_t ssr_flags[4];  // x max intersections, y hi-z levels, z bits 0 valid/1 IS-FAST/2 current frame/3 random ray/
                          // 4 Kai water edge fade/5 Kai water Game Pipeline jitter, bits 8..31 frame, w hi-z stage
  float denoiser[4];      // x mode (0 Simple, 1 DNSR, 2 Off), y spatial radius, z hit-distance reprojection, w SSR
                          // roughness blur
  float variance[4];      // x threshold, y variance-guided rays enabled, z previous variance mask valid, w unused
  float cache[4];         // x world cache bound, y strength, z tolerance, w water wave strength (0 unbound/off)
  uint32_t world_cache[4]; // x entry count, y frame index (compared against each entry's last-write frame)
};
static_assert(sizeof(WrvReflectionCb) == 256u, "WrvReflectionCb mirrors cbuffer WrvReflection at b10");

// b9 WrvProbe: the M3.22 reflection probe capture and the M3.23 probe trace. front/back carry each cube's centre and, in
// w, whether that probe holds usable data (a completed front, or the back fill in progress). params carries the capture
// range in meters, the face resolution, the probe the capture writes to (0 front, 1 back) and the probe roughness blur
// that scales the colour lookup's mip LOD; trace carries the probe trace's step count and base thickness plus the texel
// angle one face texel covers, which the trace adds to the thickness, and whether the probe colour cube holds usable colour
// (M3.23b).
// Mirrored by wrv_reflection_probe.hlsli and by the runtime GS source string.
struct alignas(16) WrvProbeCb {
  float front_centre[4];      // xyz, w = 1 when the front probe is valid
  float back_centre[4];       // xyz, w = direct-lit probe capture brightness scale [0.25..3.0]
  float params[4];            // x range (m), y resolution (texels), z target probe (0 front, 1 back), w probe
                              // roughness blur (mip LOD scale)
  float trace[4];             // x trace steps, y base thickness (m), z texel angle (radians), w 1 = probe colour on
  float extra_centres[4][4];  // xyz centre, w = 1 when that remote probe slot is valid
  uint32_t multi[4];          // x extra probe count, y slice stride (faces), z reserved remote slot (0 none),
                              // w flags bit 0 remote enabled, bit 1 remote fill active
};
static_assert(sizeof(WrvProbeCb) == 144u, "WrvProbeCb mirrors cbuffer WrvProbe at b9");

// WrvShCb.flags.x bits. Mirrored by wrv_gi_sh_common.hlsli.
inline constexpr uint32_t kWrvShFlagLumaL1 = 1u << 0u;
inline constexpr uint32_t kWrvShFlagDownsampleMask = 0x6u;      // bits 1..2: 0 average, 1 min depth, 2 max depth
inline constexpr uint32_t kWrvShFlagDownsampleShift = 1u;
inline constexpr uint32_t kWrvShFlagPaperRaw = 1u << 3u;        // skip the A1 = 2/3 cosine convolution
inline constexpr uint32_t kWrvShFlagDepthInverted = 1u << 4u;
inline constexpr uint32_t kWrvShFlagDownsampleFromGbuf = 1u << 5u;
inline constexpr uint32_t kWrvShFlagIsFastNoise = 1u << 6u;     // per-texel IS-FAST rotation/seed
inline constexpr uint32_t kWrvShFlagSkyOpenView = 1u << 7u;     // trace writes the sky openness for that debug view

// StructuredBuffer<WrvCachedLamp>: the persistent world-space lamp table, independent of the game's per-frame frustum
// culling. The layout is the game's LightParam reduced to the fields relight needs; see wrv_common.hlsli for the GPU
// mirror. flags bit 0 is is_spot.
struct alignas(16) WrvCachedLamp {
  float pos_radius[4];          // xyz world position, w radius
  float color_attenuation[4];   // rgb colour, w attenuation exponent
  float spot_dir_angle[4];      // xyz spot direction, w inverse spot angle (0 = omnidirectional)
  float params[4];              // x attenuation_angle, y radius_inv, z translucency, w flags
};
static_assert(sizeof(WrvCachedLamp) == 64u, "WrvCachedLamp must match the relight StructuredBuffer stride");

// Settings bindings owned by the WRV tab. A capture never writes these: it stages a debug view through the override
// atomics below so clearing them restores the user's exact settings on completion, cancel, error or device loss.
inline float g_quality = 0.f;
inline float g_debug_view = 0.f;
// M2 diffuse GI and macro AO. GI is on by default once a tier runs; AO mode Hybrid Macro keeps CORTAO/GTVBAO intact and
// only lowers their result where the world is more occluded (never multiplies two AO terms together).
inline float g_multi_bounce_gain = 0.75f;
// M3.9: how much of each inject/relight write a voxel face takes. 1.00 is the old direct write and keeps the base shaders.
inline float g_voxel_blend = 0.5f;
inline float g_sun_bounce_scale = 1.f;
inline float g_lamp_bounce_scale = 1.f;
inline float g_emissive_bounce_scale = 1.f;
inline float g_cone_normal_bias = 1.f;
inline float g_gi_enabled = 1.f;
// M2.7a: 0 = Off skips the game's own SSGI chain (Kai only), 1 = On leaves it untouched. Independent of WRV GI.
inline float g_kai_ssgi = 1.f;
inline float g_gi_quality = 2.f;
inline float g_gi_sh_resolution = 2.f;   // 0 = 1/2, 1 = 1/4, 2 = 1/8, 3 = 1/16 (see WrvGiDivisor)
inline float g_gi_temporal = 1.f;
inline float g_gi_sh_isfast = 1.f;
inline float g_gi_intensity = 1.f;
inline float g_probe_replace = 0.75f;
// M2.7b shadow fill: the game's flat shadow-side fill that the voxel bounce was missing, and how much of the on-screen
// fill the GI replaces. All three are host-resolved so WRV off or Shadow Fill off leaves every pixel unchanged.
inline float g_shadow_fill = 1.f;
inline float g_shadow_fill_strength = 1.f;
inline float g_shadow_fill_replace = 0.8f;
// M2.8b sky lighting: the upward half of each GI cone adds the sky remembered from the screen, blended from the game's
// environment cube until the sky has been seen in that direction, and attenuated by the cone's occlusion.
inline float g_sky_light = 1.f;
inline float g_sky_light_strength = 1.f;
inline float g_sky_light_saturation = 1.f;
inline float g_sky_light_replace = 0.5f;
inline float g_sky_fallback = 1.f;
inline float g_sky_fallback_strength = 1.f;
inline float g_sky_occlusion = 2.f;
// M3.1 WRV specular reflections. Defaults are the Falcom-matched mapping (Scale 1, Curve 1, Threshold 0); the reflection
// blurs exactly like the game's environment cube until the user changes them.
inline float g_reflections = 0.f;
inline float g_refl_intensity = 1.f;
inline float g_refl_roughness_scale = 1.f;
inline float g_refl_roughness_curve = 1.f;
inline float g_refl_mirror_threshold = 0.f;
inline float g_refl_fallback_start = 0.85f;
inline float g_refl_fallback_width = 0.10f;
inline float g_refl_apply_surfaces = 1.f;
inline float g_refl_apply_crystal = 1.f;
inline float g_refl_apply_planar = 0.f;
// M4.1/M4.2c forward t17 reflections: 0 = Off, 1 = Glass Only, 2 = Characters Only, 3 = Glass + Characters (Low keeps
// only the glass bit).
inline float g_refl_forward = 3.f;
// M4.2c forward reflection tuning: intensity, roughness scale, SSR toggle and per-list replay draw cap.
inline float g_refl_forward_intensity = 1.f;
inline float g_refl_forward_roughness = 1.f;
// M4.2h: dedicated forward glass opacity/intensity and roughness controls; intensity/roughness above are for characters.
inline float g_refl_forward_glass_opacity = 1.f;
inline float g_refl_forward_glass_roughness = 1.f;
inline float g_refl_forward_blur = 0.35f;
inline float g_refl_forward_temporal = 0.80f;
inline float g_refl_forward_sky_miss = 0.25f;
inline float g_refl_forward_ssr = 1.f;
inline float g_refl_forward_max_draws = 64.f;
// M4.2e/M4.2f half-res forward trace: one representative pixel per 2x2 block, written to all non-zero pixels of the
// full-resolution forward reflection targets. Off traces full-res and runs the forward bilateral filter.
inline float g_refl_forward_half_res = 0.f;
// 0 Sky + Env cube, 1 Env cube only, 2 Sky only, 3 Black.
inline float g_refl_miss_fallback = 0.f;
inline float g_refl_miss_strength = 1.f;
// 0 Full, 1 Half, 2 Quarter.
inline float g_refl_trace_resolution = 1.f;
inline float g_refl_temporal_strength = 0.95f;
inline float g_refl_temporal_clamp = 1.f;
inline float g_refl_mirror_sharpness = 1.f;
// M3.3 AMD reflection denoiser (DNSR). 0 Simple, 1 DNSR, 2 Off.
inline float g_refl_denoiser = 1.f;
inline float g_refl_hit_reprojection = 1.f;
inline float g_refl_spatial_radius = 1.f;
inline float g_refl_blur_pass = 1.f;
// M3.2 screen-space trace layered over the probe trace. Defaults are the plan's SSR table.
inline float g_refl_ssr = 1.f;
inline float g_refl_ssr_colour_source = 0.f;  // 0 Previous frame, 1 WRV radiance
inline float g_refl_ssr_max_intersections = 128.f;
inline float g_refl_ssr_most_detailed_mip = 0.f;
inline float g_refl_ssr_depth_thickness = 0.15f;
// M3.24l: a screen-space ray that passes behind a foreground surface either leaves a hole for the probe trace (Reject)
// or continues behind it to the next surface (Continue).
inline float g_refl_ssr_occluded_hits = 1.f;        // 0 Reject, 1 Continue
inline float g_refl_ssr_max_ray_length = 50.f;
inline float g_refl_ssr_roughness_cutoff = 0.55f;
inline float g_refl_ssr_roughness_fade = 0.20f;
inline float g_refl_ssr_rays_per_quad = 2.f;
// M3.10: 0 Mirror traces the exact reflection every frame, 1 Random samples the roughness lobe.
inline float g_refl_ssr_ray_mode = 0.f;
// M3.12: Mirror rays apply the surface roughness as the scene-copy mip their hit is fetched from; 1 matches the probe at
// equal Probe Roughness Blur.
inline float g_refl_ssr_roughness_blur = 1.f;
inline float g_refl_ssr_variance_guided = 1.f;
inline float g_refl_ssr_variance_threshold = 0.002f;
inline float g_refl_ssr_edge_fade = 0.10f;
inline float g_refl_ssr_grazing_start = 1.00f;
inline float g_refl_ssr_grazing_end = 1.00f;
inline float g_refl_ssr_confidence_strength = 1.f;
// M3.21 world cache: the world-space hash table of lit screen colours that the reflection takes at its own hit position,
// so a surface seen from anywhere keeps its colour with no reprojection. Size is a 1M/4M/8M entry index.
inline float g_refl_cache = 1.f;
inline float g_refl_cache_size = 1.f;
inline float g_refl_cache_strength = 1.f;
inline float g_refl_cache_tolerance = 1.f;
inline float g_refl_cache_response = 0.5f;
// M3.4 water reflections: the water SSR draws run the same trace with their own layer's depth/normals. Mirror forces a
// perfect mirror, Game takes the game's own water roughness term, Custom uses the slider.
inline float g_refl_apply_water = 1.f;
inline float g_refl_water_intensity = 1.f;
inline float g_refl_water_roughness = 1.f;  // 0 Mirror, 1 Game, 2 Custom
inline float g_refl_water_roughness_value = 0.1f;
inline float g_refl_water_confidence = 1.f;
// M3.24m: what is left after SSR and the probe either stays the game's water (0 Off), is filled from the surrounding
// reflection (1 Neighbour Fill), or accepts occluded hits and blends temporally like the game's SSR (2 Game Style).
inline float g_refl_water_occluded_fill = 1.f;
inline float g_refl_water_temporal = 0.85f;
// M3.24n Kai water mix: 0 Scene Copy, 1 the game's own SSR colour texture (current frame, before water and haze); edge
// fade fades water hits toward the screen edge like the game's SSR. M3.24o Water Insert: 0 Direct writes the WRV water
// reflection as is, 1 Game Pipeline feeds it through the game's own SSR blending with last frame.
inline float g_refl_water_colour_source = 1.f;
inline float g_refl_water_edge_fade = 1.f;
inline float g_refl_water_insert = 1.f;
// M3.24p: blends Kai's procedural water wave normal into the WRV water reflection trace (0 flat, 1 full game waves).
inline float g_refl_water_wave_strength = 1.f;
// M3.24r water reflection silhouette alpha feather radius in half-res water texels (0 off).
inline float g_refl_water_edge_feather = 3.f;
// M3.22 reflection probe: a camera-anchored depth cube of the static scene, captured by replaying the game's draws through
// the voxelizer's geometry shader. Range is the cube's radius in meters; reanchor is how far the camera may travel from the
// front probe's centre before a new cube is filled. Resolution is a 256/512/1024 texel index. M3.23 traces it for
// reflection hits: steps is the march length and thickness the base shell around each captured surface.
inline float g_refl_probe = 1.f;
inline float g_refl_probe_resolution = 1.f;
inline float g_refl_probe_range = 64.f;
inline float g_refl_probe_reanchor = 3.f;
inline float g_refl_probe_budget = 128.f;
inline float g_refl_probe_refresh_interval = 0.f;
inline float g_refl_probe_rotate_angle = 0.f;
inline float g_refl_probe_brightness = 1.f;
inline float g_refl_probe_steps = 48.f;
inline float g_refl_probe_thickness = 0.10f;
inline float g_refl_probe_colour = 1.f;
// M3.24a: how far a probe-coloured reflection blurs by the surface roughness and hit distance, as SSR Roughness Blur does
// for a screen-space hit. 0 keeps the colour cube's sharpest mip; 1 matches SSR Roughness Blur at equal values.
inline float g_refl_probe_blur = 1.f;
// M3.24g: fills a thick probe hit (space the probe cannot see) from the reflection texels around it through a pull-push
// pyramid instead of the Miss Fallback. Off restores the fallback.
inline float g_refl_probe_hole_fill = 1.f;
// M3.24h: how many metres above the measured reflecting floor or water under the camera the probe centre sits; 0 keeps
// it at camera height. Positive values are clamped to at least 0.25 m so the probe never sinks to the floor.
inline float g_refl_probe_height = 1.f;
inline float g_refl_probe_global_t17 = 0.f;
inline float g_refl_probe_global_t17_strength = 1.f;
// WRV Phase-1 upgrades: static mesh cache for probe/voxel replay, unculled src-instance capture for the instance cull
// pass, and multi-probe slots with an optional targeted remote probe.
inline float g_wrv_static_mesh_cache = 1.f;
inline float g_wrv_static_mesh_cache_max = 512.f;
inline float g_wrv_unculled_instance_capture = 1.f;
inline float g_wrv_multi_probe_count = 3.f;
inline float g_wrv_multi_probe_spacing = 10.f;
inline float g_wrv_multi_probe_remote = 1.f;
inline float g_char_gi_strength = 0.75f;
// M2.7c character ambient replace: the estimated probe-ambient share a character colour loses before the bounce is added,
// so characters only add the world's bounce and match the world around them. Host-resolved, so off means unchanged.
inline float g_char_ambient_replace = 1.f;
inline float g_char_ambient_replace_strength = 0.6f;
inline float g_gi_cone_aperture_scale = 1.f;
inline float g_gi_max_distance = 1.f;
// M2.2 Matos Order-1 SH pipeline controls, all consumed by the wrv_gi_* shaders through WrvShCb.
inline float g_gi_sh_packing = 0.f;              // 0 = Color L1 (3 RT), 1 = Luma L1 (2 RT)
inline float g_gi_downsample_mode = 0.f;         // 0 = Average 2x2, 1 = Min Depth, 2 = Max Depth
inline float g_gi_upscale_normal_power = 10.f;   // paper standard; 4.0 selects the paper's 4-multiply path
inline float g_gi_upscale_depth_epsilon = 0.0001f;
inline float g_gi_sh_deringing = 1.f;
inline float g_gi_sh_calibration = 0.f;          // 0 = Irradiance (A1 = 2/3), 1 = Paper Raw (A1 = 1)
// SH temporal controls. The SH temporal reprojector replaces GI SVGF; these four keys keep their M2 names.
inline float g_gi_svgf_history = 0.94f;
inline float g_gi_svgf_history_length = 64.f;
inline float g_gi_svgf_depth_reject = 0.2f;
inline float g_gi_svgf_normal_reject = -1.f;
inline float g_ao_mode = static_cast<float>(WrvAoMode::Unified);
inline float g_ao_quality = 2.f;
inline float g_ao_resolution = 0.f;   // 0 = 1/2, 1 = Full (see WrvAoDivisor)
inline float g_ao_strength = 1.f;
inline float g_ao_radius = 1.f;
inline float g_ao_detail = 0.5f;
inline float g_ao_detail_radius = 1.f;
inline float g_ao_falloff_power = 2.f;
inline float g_ao_cone_aperture_scale = 1.f;
inline float g_ao_isfast = 1.f;
inline float g_ao_exclude_foliage = 1.f;
inline float g_ao_foliage_value = 0.f;
inline float g_ao_sky_weight = 0.20f;
// M2.7d character AO: the macro and detail occlusion characters receive, each with its own toggle and strength. The host
// resolves both into the AO pass, so characters keep only the game's own AO while this is off.
inline float g_char_ao = 1.f;
inline float g_char_macro_ao = 1.f;
inline float g_char_macro_ao_strength = 0.5f;
inline float g_char_micro_ao = 1.f;
inline float g_char_micro_ao_strength = 0.5f;
inline float g_ao_denoise_spatial_enabled = 1.f;
inline float g_ao_svgf_history = 0.90f;
inline float g_ao_svgf_iterations = 1.f;
inline float g_ao_denoise_depth_sigma = 3.f;
inline float g_ao_denoise_normal_power = 16.f;
inline float g_ao_denoise_history_length = 32.f;
inline float g_ao_denoise_depth_reject = 0.15f;
inline float g_ao_denoise_normal_reject = -1.f;
inline std::atomic<int32_t> g_capture_override_view{-1};
inline std::atomic<bool> g_capture_keep_tier_alive{false};

// M2.9a Custom volume. The staged copy is bound to the "WRV Volume" settings rows; Apply copies it into the applied copy
// and bumps the generation, which is the only thing that makes the backend rebuild the volume. Presets never read either
// copy: ConfigureTier and the host-side budgets keep using their own constants.
struct WrvCustomVolume {
  float cascade_count = 4.f;
  float grid_x = 64.f;
  float grid_y = 32.f;
  float grid_z = 64.f;
  // Cascades 0..3 seed Mid. Cascades 4..7 continue the doubling so an eight-cascade apply is valid without editing every
  // row first.
  std::array<float, kMaxWrvCascades> voxel_size = {0.25f, 0.50f, 1.00f, 2.00f, 3.00f, 4.00f, 6.00f, 8.00f};
  // 0 every frame, 1 1/2, 2 1/4, 3 1/8; cascade 0 halves and the rest quarter, like Mid/High.
  std::array<float, kMaxWrvCascades> relight_rate = {1.f, 2.f, 2.f, 2.f, 2.f, 2.f, 2.f, 2.f};
  // 0 every frame, 1 round-robin; cascade 0 every frame and the rest round-robin, like today.
  std::array<float, kMaxWrvCascades> mip_refresh = {0.f, 1.f, 1.f, 1.f, 1.f, 1.f, 1.f, 1.f};
  float recenter_threshold = 5.f;
  float blend_width = 4.f;
  float teleport_meters = 12.f;
  float steady_draws = 16.f;
  float steady_indirect = 8.f;
  float steady_triangles = 100000.f;
  float burst_draws = 32.f;
  float burst_indirect = 16.f;
  float burst_triangles = 200000.f;
  float wave_frames = 120.f;
  float sun_shadow_steps = 10.f;
  float sun_shadow_step_voxels = 2.f;
  float bounce_gain = 0.70f;
};
inline WrvCustomVolume g_custom_staged;
inline WrvCustomVolume g_custom_applied;
inline uint32_t g_custom_applied_generation = 1u;
inline std::string g_custom_apply_status = "Custom volume not applied.";
inline constexpr uint64_t kWrvCustomVramCapBytes = 2ull * 1024ull * 1024ull * 1024ull;

// Resolved Custom shape: the values the backend would allocate, the per-cascade coverage the panel prints, and the first
// reason the shape cannot be applied. EvaluateCustomVolume does not allocate anything.
struct WrvCustomEvaluation {
  bool valid = true;
  std::string reason;
  uint32_t cascade_count = 0u;
  uint32_t grid[3] = {};
  std::array<float, kMaxWrvCascades> voxel_size = {};
  std::array<float, kMaxWrvCascades> coverage[3] = {};
  uint64_t total_voxels = 0u;
  uint64_t vram_bytes = 0u;
  float gi_reach_m = 0.f;
  float lamp_reach_m = 0.f;
};

inline WrvCustomEvaluation EvaluateCustomVolume(const WrvCustomVolume& volume) {
  WrvCustomEvaluation evaluation;
  evaluation.cascade_count = static_cast<uint32_t>(
      std::clamp(std::lround(volume.cascade_count), 1L, static_cast<long>(kMaxWrvCascades)));
  const auto snap16 = [](float value, int minimum, int maximum) {
    const int snapped = static_cast<int>(std::lround(value / 16.f)) * 16;
    return static_cast<uint32_t>(std::clamp(snapped, minimum, maximum));
  };
  evaluation.grid[0] = snap16(volume.grid_x, 16, 256);
  evaluation.grid[1] = snap16(volume.grid_y, 16, 128);
  evaluation.grid[2] = snap16(volume.grid_z, 16, 256);
  for (uint32_t cascade = 0u; cascade < kMaxWrvCascades; ++cascade) {
    evaluation.voxel_size[cascade] = std::clamp(volume.voxel_size[cascade], 0.05f, 32.0f);
  }
  for (uint32_t cascade = 0u; cascade < evaluation.cascade_count; ++cascade) {
    for (uint32_t axis = 0u; axis < 3u; ++axis) {
      evaluation.coverage[axis][cascade] = static_cast<float>(evaluation.grid[axis]) * evaluation.voxel_size[cascade];
    }
  }
  evaluation.total_voxels = static_cast<uint64_t>(evaluation.grid[0]) * evaluation.grid[1] * evaluation.grid[2]
      * evaluation.cascade_count;
  // Same footprint CreateWorldResources allocates: tier + normal, six RGBA16F faces with three mips, and the quarter-res
  // six-face bounce copy. The dummy RTV is constant and folded in so the estimate tracks the reported VRAM.
  const uint64_t depth = static_cast<uint64_t>(evaluation.grid[2]) * evaluation.cascade_count;
  evaluation.vram_bytes = static_cast<uint64_t>(evaluation.grid[0]) * evaluation.grid[1] * depth * 4u * 2u;
  for (uint32_t mip = 0u; mip < kWrvAnisoMipCount; ++mip) {
    evaluation.vram_bytes += std::max(1u, evaluation.grid[0] >> mip) * static_cast<uint64_t>(std::max(1u, evaluation.grid[1] >> mip))
        * std::max<uint64_t>(1u, depth >> mip) * 8u * kWrvFaceCount;
  }
  evaluation.vram_bytes += std::max(1u, evaluation.grid[0] / kWrvAnisoMipDivisor)
      * static_cast<uint64_t>(std::max(1u, evaluation.grid[1] / kWrvAnisoMipDivisor))
      * (std::max(1u, evaluation.grid[2] / kWrvAnisoMipDivisor) * evaluation.cascade_count) * 8u * kWrvFaceCount;
  evaluation.vram_bytes += static_cast<uint64_t>(kWrvDummyRtvSize) * kWrvDummyRtvSize;
  const float far_voxel = evaluation.voxel_size[evaluation.cascade_count - 1u];
  const float horizontal_reach =
      std::max(1.f, 0.5f * static_cast<float>(std::min(evaluation.grid[0], evaluation.grid[2])) - 4.f) * far_voxel;
  const float vertical_reach = std::max(1.f, 0.5f * static_cast<float>(evaluation.grid[1]) - 4.f) * far_voxel;
  evaluation.gi_reach_m = std::min(horizontal_reach, vertical_reach / 0.43f);
  evaluation.lamp_reach_m = std::sqrt(static_cast<float>(evaluation.grid[0]) * evaluation.grid[0]
                                      + static_cast<float>(evaluation.grid[1]) * evaluation.grid[1]
                                      + static_cast<float>(evaluation.grid[2]) * evaluation.grid[2])
      * 0.5f * far_voxel;
  if (evaluation.grid[2] * evaluation.cascade_count > 2048u) {
    evaluation.valid = false;
    evaluation.reason = "Grid Depth x Cascade Count exceeds the 2048-slice 3D texture limit";
  } else {
    for (uint32_t cascade = 1u; cascade < evaluation.cascade_count; ++cascade) {
      if (evaluation.voxel_size[cascade] <= evaluation.voxel_size[cascade - 1u]) {
        evaluation.valid = false;
        evaluation.reason = std::format("Cascade {} must have a larger voxel size than cascade {}",
                                        cascade + 1u, cascade);
        break;
      }
    }
  }
  if (evaluation.valid && evaluation.vram_bytes > kWrvCustomVramCapBytes) {
    evaluation.valid = false;
    evaluation.reason = "Estimated VRAM exceeds the 2 GB cap";
  }
  return evaluation;
}

// Apply is the only path that changes the applied volume. It refuses an invalid staged shape and leaves the previous
// applied volume untouched, so the panel can print the reason without the backend seeing a half-valid shape.
inline bool ApplyCustomVolume() {
  const WrvCustomEvaluation evaluation = EvaluateCustomVolume(g_custom_staged);
  if (!evaluation.valid) {
    g_custom_apply_status = std::format("Refused: {}", evaluation.reason);
    return false;
  }
  g_custom_applied = g_custom_staged;
  g_custom_applied_generation += 1u;
  g_custom_apply_status = "Applied; the volume rebuilds on the next lighting draw.";
  return true;
}


inline constexpr std::array<const char*, static_cast<size_t>(WrvDebugView::COUNT)> kWrvDebugViewLabels = {
    "Off", "Voxel Albedo", "Voxel Normal", "Cascade ID", "Voxel Radiance", "Aniso Mip", "Raymarch Volume",
    "Diffuse GI Raw", "Diffuse GI", "AO Denoised", "Sky Visibility", "Sky Light", "Reflection Guide",
    "Reflection Trace Raw", "Reflection Final", "SSR Confidence", "Reflection Source", "Water Reflection",
    "Reflection Cache", "Probe Coverage", "Probe Panorama", "Probe Trace", "Probe Colour", "Water Source",
    "Water SSR Reject", "Forward Reflection"};

inline uint32_t RequestedQualityTier() {
  const int tier = static_cast<int>(std::lround(std::isfinite(g_quality) ? g_quality : 0.f));
  return static_cast<uint32_t>(std::clamp(tier, 0, static_cast<int>(WrvTier::Custom)));
}

inline uint32_t RequestedDebugView() {
  const int32_t override_view = g_capture_override_view.load(std::memory_order_relaxed);
  if (override_view >= 0) {
    return static_cast<uint32_t>(std::clamp(override_view, 0, static_cast<int32_t>(WrvDebugView::COUNT) - 1));
  }
  const int view = static_cast<int>(std::lround(std::isfinite(g_debug_view) ? g_debug_view : 0.f));
  return static_cast<uint32_t>(std::clamp(view, 0, static_cast<int>(WrvDebugView::COUNT) - 1));
}

// A debug view implies Mid so selecting a view with Quality Off renders immediately; returning the view to Off with
// Quality still Off releases every WRV resource again. Backend support is enforced in wrv_backend.hpp. The capture
// keeps the tier alive only while its own override is staging a view.
inline uint32_t EffectiveTier() {
  const uint32_t tier = RequestedQualityTier();
  if (tier != 0u) return tier;
  if (RequestedDebugView() != 0u || g_capture_keep_tier_alive.load(std::memory_order_relaxed)) {
    return static_cast<uint32_t>(WrvTier::Mid);
  }
  return 0u;
}

inline WrvAoMode RequestedAoMode() {
  const int mode = static_cast<int>(std::lround(std::isfinite(g_ao_mode) ? g_ao_mode : 0.f));
  return static_cast<WrvAoMode>(std::clamp(mode, 0, static_cast<int>(WrvAoMode::Unified)));
}

// Cone quality: 0 = Low, 1 = Mid, 2 = High. The previous M2 build clamped to [1, 3], which made High unreachable and
// shifted every preset one tier; both the GI and AO quality rows use this clamp.
inline uint32_t RequestedQuality(float value) {
  const int quality = static_cast<int>(std::lround(std::isfinite(value) ? value : 1.f));
  return static_cast<uint32_t>(std::clamp(quality, 0, 2));
}

// Resolution rows keep the label index the widget writes:
//   WrvGiShResolution: 0 = 1/2 (Slow), 1 = 1/4, 2 = 1/8, 3 = 1/16  (default 2)
//   WrvAoResolution:   0 = 1/2 (Half), 1 = Full                    (default 0)
// Every GI row runs the M2.2 Order-1 SH pyramid; the divisor is 2 << index, so one level at 1/2.
inline uint32_t WrvGiDivisor() {
  const int index = static_cast<int>(std::lround(std::isfinite(g_gi_sh_resolution) ? g_gi_sh_resolution : 1.f));
  return 2u << static_cast<uint32_t>(std::clamp(index, 0, static_cast<int>(kWrvShMaxLevels) - 1));
}
inline uint32_t WrvAoDivisor() { return g_ao_resolution >= 0.5f ? 1u : 2u; }

// A consumer is active only while a tier runs, so Off stays bit-identical and allocates nothing.
inline bool GiActive() {
  return EffectiveTier() != 0u && g_gi_enabled >= 0.5f;
}

inline bool AoActive() {
  return EffectiveTier() != 0u && RequestedAoMode() != WrvAoMode::Off;
}

// M3.1: the reflection chain is a consumer like GI/AO, so Off allocates nothing and changes no pixel.
inline bool ReflectionsActive() {
  return EffectiveTier() != 0u && g_reflections >= 0.5f;
}

// M4.1: WRV is active while a tier runs; forward consumers also check Sora 2nd PT precedence.
inline bool WrvActive() {
  return EffectiveTier() != 0u;
}

// M4.1/M4.2c forward t17 mode resolved against the active tier: Low masks off the Characters bit (3 -> 1, 2 -> 0).
inline uint32_t WrvForwardMode() {
  if (!WrvActive()) return 0u;
  const int mode = static_cast<int>(std::lround(std::isfinite(g_refl_forward) ? g_refl_forward : 0.f));
  const uint32_t clamped = static_cast<uint32_t>(std::clamp(mode, 0, 3));
  return EffectiveTier() == static_cast<uint32_t>(WrvTier::Low) ? (clamped & 1u) : clamped;
}
inline bool WrvForwardGlassOn() { return (WrvForwardMode() & 1u) != 0u; }
inline bool WrvForwardCharactersOn() { return (WrvForwardMode() & 2u) != 0u; }

// M3.5: WRV owns every deferred cube class only while both Apply-to toggles are on. Then the lighting shaders read the
// game's vanilla cube branch and nothing samples the DynCube SSR image, so the host can leave that chain out. The cube
// itself keeps running for the forward t17 consumers (glass, characters), which WRV does not replace.
inline bool DynCubeSitesOwned() {
  return ReflectionsActive() && g_refl_apply_surfaces >= 0.5f && g_refl_apply_crystal >= 0.5f;
}

// Trace Resolution row: 0 Full, 1 Half (default), 2 Quarter.
inline uint32_t WrvReflectionDivisor() {
  const int index = static_cast<int>(std::lround(std::isfinite(g_refl_trace_resolution) ? g_refl_trace_resolution : 1.f));
  return 1u << static_cast<uint32_t>(std::clamp(index, 0, 2));
}

// Reflection Probe Resolution row: 0 = 256, 1 = 512, 2 = 1024 texels per face.
inline uint32_t WrvProbeResolution() {
  const int index = static_cast<int>(std::lround(std::isfinite(g_refl_probe_resolution) ? g_refl_probe_resolution : 1.f));
  return 256u << static_cast<uint32_t>(std::clamp(index, 0, 2));
}

// Multi-probe extra slots: 0..4 remote history slots beyond the front cube.
inline uint32_t WrvMultiProbeExtraSlots() {
  const float value = std::isfinite(g_wrv_multi_probe_count) ? g_wrv_multi_probe_count : 0.f;
  return static_cast<uint32_t>(std::clamp<int>(static_cast<int>(std::lround(value)), 0, 4));
}

enum class WrvReasonCode : uint8_t {
  NONE = 0,
  DEBUG_LOG_OFF,
  DEVICE_NOT_D3D11,
  NO_LIGHTING_DRAW,
  NO_WATER_SSR_DRAW,
  NO_SHADOW_DRAWS,
  NO_FORWARD_T17_DRAWS,
  KAI_SSGI_PRODUCER_UNKNOWN,
  LAMP_READBACK_UNAVAILABLE,
  SHADOW_AZIMUTH_UNAVAILABLE,
  LIGHTING_DEPTH_REGISTER_UNKNOWN,
  BACKEND_UNSUPPORTED_GAME,
  BACKEND_INIT_FAILED,
  LIGHTING_INPUTS_INCOMPLETE,
  CUSTOM_VOLUME_INVALID,
  COUNT,
};

inline const char* WrvReasonName(WrvReasonCode code) {
  switch (code) {
    case WrvReasonCode::NONE: return "none";
    case WrvReasonCode::DEBUG_LOG_OFF: return "debug log is off";
    case WrvReasonCode::DEVICE_NOT_D3D11: return "device is not D3D11";
    case WrvReasonCode::NO_LIGHTING_DRAW: return "no lighting draw observed";
    case WrvReasonCode::NO_WATER_SSR_DRAW: return "no water SSR draw observed";
    case WrvReasonCode::NO_SHADOW_DRAWS: return "no shadow-candidate draws observed";
    case WrvReasonCode::NO_FORWARD_T17_DRAWS: return "no forward t17 draws observed";
    case WrvReasonCode::KAI_SSGI_PRODUCER_UNKNOWN: return "Kai t9 producer not identified";
    case WrvReasonCode::LAMP_READBACK_UNAVAILABLE: return "t11 lamp readback unavailable";
    case WrvReasonCode::SHADOW_AZIMUTH_UNAVAILABLE: return "no shadow frustum sampled (cb_shadow.shadowViewProj_g)";
    case WrvReasonCode::LIGHTING_DEPTH_REGISTER_UNKNOWN: return "lighting depth SRV register not supplied";
    case WrvReasonCode::BACKEND_UNSUPPORTED_GAME: return "executable is not a supported WRV game";
    case WrvReasonCode::BACKEND_INIT_FAILED: return "WRV backend resource creation failed";
    case WrvReasonCode::LIGHTING_INPUTS_INCOMPLETE: return "lighting draw is missing a required input SRV";
    case WrvReasonCode::CUSTOM_VOLUME_INVALID: return "custom WRV volume is invalid";
    case WrvReasonCode::COUNT: break;
  }
  return "unknown";
}

// 256 fixed lines, shared between the render thread and the overlay.
struct WrvLogRing {
  mutable std::shared_mutex mutex;
  std::array<std::string, 256> lines = {};
  size_t next = 0u;
  size_t count = 0u;
  std::atomic<bool> enabled{false};

  void Push(uint64_t frame, std::string_view tag, std::string_view msg) {
    if (!enabled.load(std::memory_order_relaxed)) return;
    const std::string line = std::format("#{} [{}] {}", frame, tag, msg);
    const std::unique_lock lock(mutex);
    lines[next] = line;
    next = (next + 1u) % lines.size();
    if (count < lines.size()) {
      count += 1u;
    }
  }
};

// The single WRV log ring, shared by the backend, the capture worker and the overlay. Declared here so every WRV header
// that needs to report a failure includes the same instance.
inline WrvLogRing g_log_ring;

// Latest debug-view capture state, published with the runtime stats and the census so the overlay, the clipboard report
// and the log show the same phase, counts and failure reason.
struct WrvCaptureSummary {
  std::string phase = "idle";
  uint32_t view_index = 0u;
  uint32_t enqueued = 0u;
  uint32_t saved = 0u;
  uint32_t failed = 0u;
  std::string error = {};
};

// M2.10 WRV profiler: every GPU cost the profiler times is one row. The order is the report/window order; the relight
// rows are one per cascade and the mip rows are one per face. kWrvGpuComputeRows is the row count the WRV compute total
// sums (everything before the two consumer draws); the consumer rows are game draws that read WRV output.
enum class WrvGpuRow : uint32_t {
  CLIPMAP_CLEAR = 0,
  VOXELIZE_CAMERA,
  VOXELIZE_SHADOW,
  RADIANCE,
  INJECT_GBUFFER,
  RELIGHT_C0,
  RELIGHT_C7 = RELIGHT_C0 + kMaxWrvCascades - 1u,
  ANISO_MIP_POS_X,
  ANISO_MIP_NEG_X,
  ANISO_MIP_POS_Y,
  ANISO_MIP_NEG_Y,
  ANISO_MIP_POS_Z,
  ANISO_MIP_NEG_Z,
  DIFFUSE_AO,
  AO_TEMPORAL,
  AO_SPATIAL,
  AO_UPSAMPLE,
  GI_DOWNSAMPLE,
  GI_SH_TRACE,
  GI_SH_TEMPORAL,
  GI_SH_HISTORY_COPY,
  GI_SH_UPSAMPLE,
  GI_SH_FINAL,
  SKY_CAPTURE,
  SKY_RESOLVE,
  REFL_GUIDE,
  REFL_TRACE,
  REFL_RESOLVE,
  HIZ,
  SSSR_CLASSIFY,
  SSSR_INTERSECT,
  DNSR_SPATIAL,
  DNSR_TEMPORAL,
  DNSR_BLUR,
  DEBUG_VIEW,
  COPY_SCENE_CB,
  REFL_SCENE_COPY,
  COPY_LAMP_READBACK,
  COPY_OCTANT_READBACK,
  WATER_TRACE,
  REFL_CACHE,
  REFL_PROBE_CAPTURE,
  REFL_PROBE_CACHE_REPLAY,
  REFL_PROBE_SEED,
  REFL_PROBE_COLOUR,
  REFL_PROBE_GATHER,
  REFL_PROBE_MIPS,
  REFL_HOLE_FILL,
  REFL_PROBE_FLOOR,
  WATER_HOLE_FILL,
  WATER_TEMPORAL,
  FORWARD_TRACE,
  FORWARD_REPLAY,
  GAME_LIGHTING_DRAW,
  KAI_REFLECTIVE_DRAW,
  COUNT,
};
inline constexpr uint32_t kWrvGpuRowCount = static_cast<uint32_t>(WrvGpuRow::COUNT);
inline constexpr uint32_t kWrvGpuComputeRows = static_cast<uint32_t>(WrvGpuRow::COPY_OCTANT_READBACK) + 1u;

// M2.10 CPU rows, microseconds from the M2.4 spike recorder's steady_clock scopes. CPU total is summed, not a row.
enum class WrvCpuRow : uint32_t {
  DRAW_OBSERVATION = 0,
  STATIC_REISSUE,
  LIGHTING_SETUP,
  SKY_CAPTURE_HOST,
  CLIPMAP_ORIGIN,
  CONSTANT_UPLOADS,
  LAMP_POLL,
  PRESENT_WORK,
  COUNT,
};
inline constexpr uint32_t kWrvCpuRowCount = static_cast<uint32_t>(WrvCpuRow::COUNT);

// M2.10 profiler counters and memory rows. The relight slices are kept per cascade so the report can print the same
// progression the backend uses.
struct WrvProfilerCounters {
  double draws_observed = 0.0;
  double reissue_direct = 0.0;
  double reissue_indirect = 0.0;
  double reissue_triangles = 0.0;
  double wave_active = 0.0;
  double origin_steps = 0.0;
  double relight_slices = 0.0;
  std::array<double, kMaxWrvCascades> relight_slices_per_cascade = {};
  double lamps_uploaded = 0.0;
  double octants_occupied = 0.0;
  double mips_refreshed = 0.0;
};

inline constexpr uint32_t kWrvProfilerMemoryRows = 11u;
inline constexpr std::array<const char*, kWrvProfilerMemoryRows> kWrvProfilerMemoryLabels = {
    "Voxel volume", "Aniso mips", "Bounce copy", "AO chain", "SH chain", "Sky targets", "Raw targets", "Reflections",
    "Refl cache", "Refl probe", "Total"};

struct WrvProfilerRowStat {
  const char* name = "";
  double last = 0.0;
  double avg = 0.0;
  double min = 0.0;
  double max = 0.0;
  double peak30s = 0.0;
  double percent_of_wrv = 0.0;
  double calls_per_frame = 0.0;
  bool active = false;
};

struct WrvProfilerWorstRow {
  const char* name = "";
  double ms = 0.0;
};

struct WrvProfilerWorstFrame {
  bool valid = false;
  uint64_t frame = 0u;
  double age_seconds = 0.0;
  double interval_ms = 0.0;
  double wrv_gpu_ms = 0.0;
  double cpu_ms = 0.0;
  uint64_t reissue_direct = 0u;
  uint64_t reissue_indirect = 0u;
  uint64_t reissue_triangles = 0u;
  bool wave_active = false;
  bool origin_stepped = false;
  std::array<WrvProfilerWorstRow, 3> top = {};
};

// M2.10 published once per polled frame; the overlay and the clipboard report read this copy.
struct WrvProfilerSnapshot {
  bool measuring = false;
  bool profiler_on = false;
  bool debug_log_on = false;
  bool paused = false;
  uint64_t version = 0u;
  uint32_t window_frames = 120u;
  uint32_t frames_sampled = 0u;
  uint64_t overflow_frames = 0u;
  uint64_t disjoint_frames = 0u;
  double profiler_on_seconds = 0.0;
  uint32_t tier = 0u;
  uint32_t cascade_count = 0u;
  uint32_t grid[3] = {};
  std::array<float, kMaxWrvCascades> voxel_size = {};
  uint32_t internal_w = 0u;
  uint32_t internal_h = 0u;
  double frame_time_last = 0.0;
  double frame_time_avg = 0.0;
  double frame_time_peak30s = 0.0;
  uint32_t frames_over_2x_30s = 0u;
  double frame_gpu_ms = 0.0;
  double wrv_compute_ms = 0.0;
  double wrv_with_consumers_ms = 0.0;
  double wrv_percent_of_frame = 0.0;
  std::array<WrvProfilerRowStat, kWrvGpuRowCount> gpu = {};
  std::array<WrvProfilerRowStat, kWrvCpuRowCount> cpu = {};
  WrvProfilerCounters counters = {};
  std::array<double, kWrvProfilerMemoryRows> memory_mb = {};
  uint32_t worst_count = 0u;
  std::array<WrvProfilerWorstFrame, 5> worst = {};
};
inline WrvProfilerSnapshot g_profiler_snapshot;

// M2.4 spike recorder: one flagged frame. CPU times are microseconds from steady_clock; interval_ms and average_ms are
// the present-to-present interval of that frame and the EMA it was compared against.
struct WrvSpikeFrame {
  uint64_t frame = 0u;
  double interval_ms = 0.0;
  double average_ms = 0.0;
  double observe_us = 0.0;
  double reissue_us = 0.0;
  double lighting_us = 0.0;
  double present_us = 0.0;
  double lamp_poll_us = 0.0;
  // M2.10 profiler CPU rows: the sky capture host work, the clipmap origin update and the constant-buffer uploads.
  double sky_capture_us = 0.0;
  double clipmap_us = 0.0;
  double constant_uploads_us = 0.0;
  uint32_t reissues_direct = 0u;
  uint32_t reissues_indirect = 0u;
  uint64_t reissue_triangles = 0u;
  bool wave_active = false;
  bool origin_stepped = false;
  bool lamp_polled = false;
};

// Published with the runtime stats: the present-interval average the recorder compared against, its totals, the last
// 32 present intervals (oldest first) and the ring of flagged frames (oldest first).
struct WrvSpikeStats {
  double average_ms = 0.0;
  uint64_t spike_count = 0u;
  uint64_t spike_cpu_over_2ms = 0u;
  uint32_t count = 0u;
  std::array<WrvSpikeFrame, 8> frames = {};
  std::array<float, 32> recent_ms = {};
  uint32_t recent_count = 0u;
};

// M2.5 lamp check: one unreferenced or duplicate record listed in the report.
struct WrvLampCheckEntry {
  int32_t index = -1;
  uint32_t referenced = 0u;
  uint32_t in_view = 0u;
  float distance = 0.f;
  float radius = 0.f;
  int32_t duplicate_of = -1;
};

// M2.5 lamp check result. `state=unavailable` carries the reason the readback could not be verified (missing t11/t12,
// unexpected StructureByteStride, or a buffer over 16 MB); the lit cache is never changed by this diagnostic.
struct WrvLampCheck {
  bool available = false;
  std::string unavailable_reason = "not polled";
  uint64_t frame = 0u;
  uint32_t lit = 0u;
  uint32_t referenced = 0u;
  uint32_t unreferenced_inside = 0u;
  uint32_t unreferenced_outside = 0u;
  uint32_t duplicates = 0u;
  uint32_t duplicates_unreferenced = 0u;
  int32_t highest_lit = -1;
  int32_t highest_referenced = -1;
  uint32_t line_count = 0u;
  std::array<WrvLampCheckEntry, 16> lines = {};
};

// WRV M1 runtime snapshot, published once per present under its own lock.
struct WrvRuntimeStats {
  mutable std::shared_mutex mutex;
  uint32_t tier = 0u;
  uint32_t debug_view = 0u;
  uint32_t internal_depth_w = 0u;
  uint32_t internal_depth_h = 0u;
  uint32_t cascade_count = 0u;
  uint32_t grid[3] = {};
  std::array<float, kMaxWrvCascades> voxel_size = {};
  float max_reach_m = 0.f;
  float lamp_reach_m = 0.f;
  uint64_t volume_bytes = 0u;
  uint64_t wrv_vram_bytes = 0u;
  uint32_t voxel_octants_frame = 0u;
  uint32_t voxel_octants_clipmap = 0u;
  // M3.9: the voxel temporal blend weight, whether the device has D3D11 typed UAV loads and whether the blend variants
  // ran for the last presented frame.
  float voxel_blend = 1.f;
  bool voxel_blend_typed_load = false;
  bool voxel_blend_active = false;
  // M3.10: the deterministic inject key pass and its R32 volume are available, so inject tests the key.
  bool inject_key = false;
  uint64_t static_reissue_direct = 0u;
  uint64_t static_reissue_indirect = 0u;
  uint64_t static_cache_hits = 0u;
  uint64_t static_shadow_dedup_hits = 0u;
  uint32_t lamp_cache_active = 0u;
  // Distinct fixtures the persistent cache holds; active <= map, and a saturated map is the eviction warning.
  uint32_t lamp_cache_map = 0u;
  // M2.4 lamp diagnostic: the last 16 polls' lit and record counts, oldest first. A count that flips while the camera
  // stands still is a poll reading the engine's table mid-update or a stale staging copy, not a cache eviction.
  std::array<uint32_t, 16> lamp_lit_last16 = {};
  std::array<uint32_t, 16> lamp_record_last16 = {};
  // Per-frame counters, published next to the cumulative totals above.
  uint32_t frame_reissue_direct = 0u;
  uint32_t frame_reissue_indirect = 0u;
  uint32_t frame_cache_hits = 0u;
  uint32_t frame_shadow_dedup_hits = 0u;
  uint64_t frame_reissue_triangles = 0u;
  uint32_t frame_oversized_reissues = 0u;
  bool recapture_pending = false;
  // True when a debug view is active while WRV Quality is Off.
  bool tier_implied_by_debug = false;
  // M2.3: whether the views the lighting shader could read matched the flags it was given this frame. 0 = the passes did
  // not run, 1 = match, 2 = mismatch.
  uint32_t lighting_bind_state = 0u;
  uint32_t lighting_t51_actual = 0u;
  uint32_t lighting_t51_expected = 0u;
  uint32_t lighting_t53_actual = 0u;
  uint32_t lighting_t53_expected = 0u;
  // M2.3: first temporal input that blocked reprojection this frame; 0 = none, 1 = no motion, 2 = guard, 3 = frame 0.
  uint32_t temporal_block = 0u;
  // M2 live ambient-occlusion composition mode, published so the report shows what the lighting shaders apply.
  uint32_t ao_mode = 0u;
  // M2.1: resolution divisors actually used this frame (1 or 2) and whether each temporal chain reprojects.
  uint32_t gi_divisor = 2u;
  uint32_t ao_divisor = 2u;
  bool gi_temporal_active = false;
  bool ao_temporal_active = false;
  bool foliage_exclusion = false;
  // M2.6 foliage caster learning: distinct foliage and ambiguous draw identities held, and the camera/shadow captures
  // the exclusion skipped this frame.
  uint32_t foliage_pairs = 0u;
  uint32_t foliage_ambiguous = 0u;
  uint32_t foliage_skipped_camera = 0u;
  uint32_t foliage_skipped_shadow = 0u;
  // M2.2: true while the Order-1 SH chain is the active GI pipeline.
  bool gi_sh_active = false;
  // M2.8b sky lighting: whether the sky capture ran this frame, the reason it did not, and how many times its ping-pong
  // captures were cleared (allocation, feature off, loading gap).
  bool sky_light_active = false;
  bool sky_captured = false;
  std::string sky_skip_reason = "not run";
  uint32_t sky_resets = 0u;
  // M3.1 reflections: whether the guide/trace/resolve chain ran and t52 was bound, its trace divisor, and the environment
  // cube shape the Falcom half-angle was built from.
  bool reflections_active = false;
  bool reflections_bound = false;
  bool reflections_temporal_active = false;
  uint32_t refl_divisor = 1u;
  uint32_t refl_env_face = 0u;
  uint32_t refl_env_levels = 0u;
  uint64_t refl_bytes = 0u;
  // M3.2: whether the screen-space trace ran for the last presented frame and how many rays it dispatched.
  bool refl_ssr_active = false;
  uint32_t refl_ray_count = 0u;
  // M3.8: every tonemap draw's PS t0 in the last presented frame and which call the shared scene gate accepted. M3.12:
  // and the mip count of the scene copy the SSR hit reads.
  uint32_t scene_call_count = 0u;
  std::array<uint32_t, 4> scene_call_width = {};
  std::array<uint32_t, 4> scene_call_height = {};
  std::array<uint32_t, 4> scene_call_format = {};
  std::array<bool, 4> scene_call_accepted = {};
  uint32_t scene_copy_mips = 0u;
  // M3.4: whether the water trace ran at a water SSR draw this frame, whether t52 carried it, which game hook ran it and
  // why it did not bind ("none", "ok" or the first failure's cause).
  bool reflections_water_active = false;
  bool reflections_water_bound = false;
  bool refl_water_history_valid = false;
  std::string refl_water_hook = "none";
  std::string refl_water_reason = "none";
  // M3.24p: how many Kai forward water Pass-1 draws were reissued for the wave normal this frame. M3.24q: why none
  // were reissued ("none", "ok", "no_ps", "rtv#_dsv#", "size_WxH_fmt#").
  uint32_t water_wave_draws = 0u;
  std::string water_wave_reason = "none";
  // M3.21: the reflection world cache, its entry count, whether it captured this frame, why it did not and its footprint.
  bool refl_cache_on = false;
  uint32_t refl_cache_entries = 0u;
  bool refl_cache_captured = false;
  std::string refl_cache_reason = "not run";
  uint64_t refl_cache_bytes = 0u;
  // M3.22 reflection probe: whether it runs and why not, its shape, front centre and fill state, its frame and cumulative
  // capture counters and its footprint.
  bool refl_probe_active = false;
  std::string refl_probe_reason = "off";
  uint32_t refl_probe_resolution = 0u;
  float refl_probe_range = 0.f;
  std::array<float, 3> refl_probe_centre = {};
  std::string refl_probe_state = "empty";
  uint32_t refl_probe_generation = 0u;
  uint32_t refl_probe_fill_frames = 0u;
  uint32_t refl_probe_frame_captures = 0u;
  uint32_t refl_probe_frame_deferred = 0u;
  uint64_t refl_probe_frame_triangles = 0u;
  uint64_t refl_probe_total_captures = 0u;
  uint32_t refl_probe_swaps = 0u;
  uint64_t refl_probe_bytes = 0u;
  // M3.23b: whether the probe's colour cube exists and why the screen-to-probe write did or did not run this frame.
  bool refl_probe_colour = false;
  std::string refl_probe_colour_reason = "off";
  // M3.24h: the measured reflecting floor height the probe anchors above and the last readback's contributing counts.
  float refl_probe_floor_y = 0.f;
  bool refl_probe_floor_valid = false;
  uint32_t refl_probe_floor_surface_count = 0u;
  uint32_t refl_probe_floor_water_count = 0u;
  // Phase-1 WRV upgrades: static mesh cache, unculled instance capture and multi-probe slots.
  uint32_t static_mesh_cache_entries = 0u;
  uint64_t static_mesh_cache_hits = 0u;
  uint64_t static_mesh_cache_replayed_probe = 0u;
  uint64_t static_mesh_cache_replayed_voxel = 0u;
  uint64_t static_mesh_cache_vram_mb = 0u;
  uint32_t instance_cull_detected = 0u;
  uint64_t instance_cull_dispatches = 0u;
  uint32_t instance_cull_src_instances = 0u;
  uint64_t instance_cull_vram_mb = 0u;
  uint32_t multi_probe_slots = 0u;
  uint32_t multi_probe_active_slots = 0u;
  bool multi_probe_remote_active = false;
  std::array<float, 3> multi_probe_remote_centre = {};
  // M4.1 forward t17 reflections: resolved mode, per-frame export/trace/replay counters and allocated bytes.
  uint32_t forward_mode = 0u;
  uint32_t forward_glass_exports = 0u;
  uint32_t forward_opaque_exports = 0u;
  uint32_t forward_glass_traced = 0u;
  uint32_t forward_char_replayed = 0u;
  bool forward_rtv0_match = false;
  uint32_t forward_dyn_vox_draws = 0u;
  uint32_t forward_tier2_albedo_hits = 0u;
  uint64_t forward_bytes = 0u;
  uint32_t forward_patched = 0u;
  uint32_t forward_total = 0u;
  std::string forward_reason = "none";
  std::string forward_glass_reason = "none";
  const char* forward_glass_flush_source = "none";
  uint32_t forward_glass_flush_ps = 0u;
  uint32_t forward_create_calls = 0u;
  // M2.5: the WRV IS-FAST toggles and whether the shared noise volume was bound this frame.
  bool ao_isfast = false;
  bool gi_sh_isfast = false;
  bool isfast_noise_bound = false;
  // The slim AO chain and the SH chain report their own footprints. Every GI row is SH now: it owns the depth-normal
  // pyramid, the SH pyramid and the temporal history, and holds no SVGF or raw GI target at all.
  uint64_t ao_denoise_bytes = 0u;
  uint64_t raw_bytes = 0u;   // raw AO cone target
  uint64_t sh_pyramid_bytes = 0u;
  WrvReasonCode backend_reason = WrvReasonCode::NONE;
  std::string backend_status = "off";
  WrvCaptureSummary capture = {};
  // M2.4 spike recorder, always on while a tier is active.
  WrvSpikeStats spikes = {};
  // M2.5 lamp check, refreshed every 120 frames while the debug log is on.
  WrvLampCheck lamp_check = {};
};
inline WrvRuntimeStats g_runtime_stats;

// Runtime facts M1-M5 need, gathered passively by wrv_report.hpp.
struct WrvM0Census {
  std::string game_name;
  std::string addon_build_stamp = std::string(__DATE__ " " __TIME__);
  uint32_t device_api = 0u;
  std::string adapter_desc;
  uint32_t swapchain_w = 0u;
  uint32_t swapchain_h = 0u;
  uint32_t swapchain_fmt = 0u;
  uint32_t depth_w = 0u;
  uint32_t depth_h = 0u;
  uint32_t depth_fmt = 0u;
  bool depth_inverted = false;
  uint32_t lighting_ps_hash = 0u;
  uint32_t water_ssr_ps_hash = 0u;
  // Bit 0 = t51, bit 1 = t52, bit 2 = t53 were unbound at the lighting draw.
  uint32_t free_srv_slots_verified = 0u;
  uint64_t kai_ssgi_t9_res_handle = 0u;
  uint32_t kai_ssgi_producer_hash = 0u;
  float kai_ssgi_producer_gpu_ms = 0.f;
  uint64_t shadow_draw_count = 0u;
  uint64_t gbuffer_draw_count = 0u;
  float vb_ib_overlap_ratio = 0.f;
  uint32_t shadow_azimuth_coverage_8octants = 0u;
  // Defect 5: the sun and lamp masks are informational only; shadow_octants comes from the shadow frustum alone.
  uint32_t sun_azimuth_mask = 0u;
  uint32_t lamp_azimuth_mask = 0u;
  // Frame of the shadow frustum sample behind shadow_octants; 0 means none was ever measured.
  uint64_t shadow_octants_sample_frame = 0u;
  // Distinct shadow DSV/viewport groups seen this frame and the first group's shape.
  uint32_t shadow_dsv_groups = 0u;
  uint32_t shadow_dsv_width = 0u;
  uint32_t shadow_dsv_height = 0u;
  uint32_t shadow_dsv_array_size = 0u;
  // Shadow texture ArraySize vs the bound DSV view's Texture2DArray.ArraySize are different facts.
  uint32_t shadow_tex_array_size = 0u;
  // Defect 1: draws whose geometry key is unavailable (indirect) and therefore excluded from the overlap ratio.
  uint64_t shadow_indirect_draws = 0u;
  uint64_t gbuffer_indirect_draws = 0u;
  uint64_t lamp_total_count = 0u;
  uint64_t lamp_off_frustum_count = 0u;
  uint64_t lamps_behind_cam = 0u;
  // Defect 2: 2-pass glass structure around the water SSR draw.
  uint64_t pre_water_glass_draws = 0u;
  uint64_t post_water_glass_draws = 0u;
  uint32_t fwd_t17_glass_rt0_variants = 0u;
  uint64_t fwd_t17_glass_draws = 0u;
  uint64_t fwd_t17_opaque_draws = 0u;
  uint32_t fwd_t17_glass_pass_count = 0u;
  uint32_t fwd_t17_rt0_fmt = 0u;
  uint32_t fwd_t17_max_rtvs = 0u;
  uint32_t fwd_t17_computed_o1w_shaders = 0u;
  // Defect 3: Kai t9 producer command, timing ring and target.
  uint64_t kai_ssgi_producer_draws = 0u;
  uint32_t kai_ssgi_producer_rtv_count = 0u;
  bool kai_ssgi_producer_before_lighting = false;
  uint32_t kai_ssgi_producer_samples = 0u;
  uint32_t kai_ssgi_producer_close_hash = 0u;
  const char* kai_ssgi_producer_close = "none";
  uint32_t kai_ssgi_t9_width = 0u;
  uint32_t kai_ssgi_t9_height = 0u;
  uint32_t kai_ssgi_t9_format = 0u;
  // Defect 4: cb_scene.resolutionScaling_g (c49), read past the old 512-byte cap.
  float resolution_scaling_g = 0.f;
  float resolution_scaling_g_y = 0.f;
  // WRV M1 runtime facts. Screen-space WRV resources size from internal_depth_w/h, never from the swapchain.
  uint32_t internal_depth_w = 0u;
  uint32_t internal_depth_h = 0u;
  uint32_t wrv_cascade_count = 0u;
  uint32_t wrv_grid[3] = {};
  std::array<float, kMaxWrvCascades> wrv_voxel_size = {};
  float wrv_max_reach_m = 0.f;
  float wrv_lamp_reach_m = 0.f;
  uint64_t wrv_volume_bytes = 0u;
  uint64_t wrv_vram_bytes = 0u;
  uint64_t wrv_raw_bytes = 0u;  // raw AO cone target
  uint64_t wrv_ao_denoise_bytes = 0u;  // M2.1 slim AO chain
  uint64_t wrv_sh_pyramid_bytes = 0u;  // M2.2 Order-1 SH pyramid plus temporal history
  uint32_t wrv_gi_divisor = 2u;
  uint32_t wrv_ao_divisor = 2u;
  bool wrv_gi_temporal_active = false;
  bool wrv_ao_temporal_active = false;
  bool wrv_gi_sh_active = false;
  bool wrv_foliage_exclusion = false;
  // M2.8b sky lighting capture state, published once per present.
  bool wrv_sky_light_active = false;
  bool wrv_sky_captured = false;
  std::string wrv_sky_skip_reason = "not run";
  uint32_t wrv_sky_resets = 0u;
  // M3.1 reflections, published once per present.
  bool wrv_refl_active = false;
  bool wrv_refl_bound = false;
  bool wrv_refl_temporal_active = false;
  uint32_t wrv_refl_divisor = 1u;
  uint32_t wrv_refl_env_face = 0u;
  uint32_t wrv_refl_env_levels = 0u;
  uint64_t wrv_refl_bytes = 0u;
  bool wrv_refl_ssr_active = false;
  uint32_t wrv_refl_ray_count = 0u;
  // M3.8: every tonemap draw's PS t0 in the last presented frame and which call the shared scene gate accepted. M3.12:
  // and the mip count of the scene copy the SSR hit reads.
  uint32_t wrv_scene_call_count = 0u;
  std::array<uint32_t, 4> wrv_scene_call_width = {};
  std::array<uint32_t, 4> wrv_scene_call_height = {};
  std::array<uint32_t, 4> wrv_scene_call_format = {};
  std::array<bool, 4> wrv_scene_call_accepted = {};
  uint32_t wrv_scene_copy_mips = 0u;
  // M3.4 water reflections, published once per present.
  bool wrv_refl_water_active = false;
  bool wrv_refl_water_bound = false;
  bool wrv_refl_water_history_valid = false;
  std::string wrv_refl_water_hook = "none";
  std::string wrv_refl_water_reason = "none";
  uint32_t wrv_water_wave_draws = 0u;
  std::string wrv_water_wave_reason = "none";
  // M3.21 reflection world cache, published once per present.
  bool wrv_refl_cache_on = false;
  uint32_t wrv_refl_cache_entries = 0u;
  bool wrv_refl_cache_captured = false;
  std::string wrv_refl_cache_reason = "not run";
  uint64_t wrv_refl_cache_bytes = 0u;
  // M3.22 reflection probe, published once per present.
  bool wrv_refl_probe_active = false;
  std::string wrv_refl_probe_reason = "off";
  uint32_t wrv_refl_probe_resolution = 0u;
  float wrv_refl_probe_range = 0.f;
  std::array<float, 3> wrv_refl_probe_centre = {};
  std::string wrv_refl_probe_state = "empty";
  uint32_t wrv_refl_probe_generation = 0u;
  uint32_t wrv_refl_probe_fill_frames = 0u;
  uint32_t wrv_refl_probe_frame_captures = 0u;
  uint32_t wrv_refl_probe_frame_deferred = 0u;
  uint64_t wrv_refl_probe_frame_triangles = 0u;
  uint64_t wrv_refl_probe_total_captures = 0u;
  uint32_t wrv_refl_probe_swaps = 0u;
  uint64_t wrv_refl_probe_bytes = 0u;
  // M3.23b: whether the probe's colour cube exists and why the screen-to-probe write did or did not run this frame.
  bool wrv_refl_probe_colour = false;
  std::string wrv_refl_probe_colour_reason = "off";
  // M3.24h: the measured reflecting floor height the probe anchors above and the last readback's contributing counts.
  float wrv_refl_probe_floor_y = 0.f;
  bool wrv_refl_probe_floor_valid = false;
  uint32_t wrv_refl_probe_floor_surface_count = 0u;
  uint32_t wrv_refl_probe_floor_water_count = 0u;
  // Phase-1 WRV upgrades, published once per present.
  uint32_t wrv_static_mesh_cache_entries = 0u;
  uint64_t wrv_static_mesh_cache_hits = 0u;
  uint64_t wrv_static_mesh_cache_replayed_probe = 0u;
  uint64_t wrv_static_mesh_cache_replayed_voxel = 0u;
  uint64_t wrv_static_mesh_cache_vram_mb = 0u;
  uint32_t wrv_instance_cull_detected = 0u;
  uint64_t wrv_instance_cull_dispatches = 0u;
  uint32_t wrv_instance_cull_src_instances = 0u;
  uint64_t wrv_instance_cull_vram_mb = 0u;
  uint32_t wrv_multi_probe_slots = 0u;
  uint32_t wrv_multi_probe_active_slots = 0u;
  bool wrv_multi_probe_remote_active = false;
  std::array<float, 3> wrv_multi_probe_remote_centre = {};
  // M4.1 forward t17 reflections, published once per present.
  uint32_t wrv_forward_mode = 0u;
  uint32_t wrv_forward_glass_exports = 0u;
  uint32_t wrv_forward_opaque_exports = 0u;
  uint32_t wrv_forward_glass_traced = 0u;
  uint32_t wrv_forward_char_replayed = 0u;
  bool wrv_forward_rtv0_match = false;
  uint32_t wrv_forward_dyn_vox_draws = 0u;
  uint32_t wrv_forward_tier2_albedo_hits = 0u;
  uint64_t wrv_forward_bytes = 0u;
  uint32_t wrv_forward_patched = 0u;
  uint32_t wrv_forward_total = 0u;
  std::string wrv_forward_reason = "none";
  std::string wrv_forward_glass_reason = "none";
  const char* wrv_forward_glass_flush_source = "none";
  uint32_t wrv_forward_glass_flush_ps = 0u;
  uint32_t wrv_forward_create_calls = 0u;
  // M2.6 foliage caster learning, published once per present.
  uint32_t wrv_foliage_pairs = 0u;
  uint32_t wrv_foliage_ambiguous = 0u;
  uint32_t wrv_foliage_skipped_camera = 0u;
  uint32_t wrv_foliage_skipped_shadow = 0u;
  bool wrv_ao_isfast = false;
  bool wrv_gi_sh_isfast = false;
  bool wrv_isfast_noise_bound = false;
  WrvLampCheck lamp_check = {};
  // M2.3: t51/t53 verification at the lighting draw, and the first temporal input that blocked reprojection.
  uint32_t wrv_lighting_bind_state = 0u;
  uint32_t wrv_lighting_t51_actual = 0u;
  uint32_t wrv_lighting_t51_expected = 0u;
  uint32_t wrv_lighting_t53_actual = 0u;
  uint32_t wrv_lighting_t53_expected = 0u;
  uint32_t wrv_temporal_block = 0u;
  uint32_t voxel_octants_frame = 0u;
  uint32_t voxel_octants_clipmap = 0u;
  // M3.9: the voxel temporal blend weight, whether the device has D3D11 typed UAV loads and whether the blend variants
  // ran for the last presented frame.
  float wrv_voxel_blend = 1.f;
  bool wrv_voxel_blend_typed_load = false;
  bool wrv_voxel_blend_active = false;
  bool wrv_inject_key = false;
  uint64_t static_reissue_direct = 0u;
  uint64_t static_reissue_indirect = 0u;
  uint64_t static_cache_hits = 0u;
  uint64_t static_shadow_dedup_hits = 0u;
  uint32_t lamp_cache_active = 0u;
  uint32_t lamp_cache_map = 0u;
  std::array<uint32_t, 16> lamp_lit_last16 = {};
  std::array<uint32_t, 16> lamp_record_last16 = {};
  WrvSpikeStats spikes = {};
  uint32_t frame_reissue_direct = 0u;
  uint32_t frame_reissue_indirect = 0u;
  uint32_t frame_cache_hits = 0u;
  uint32_t frame_shadow_dedup_hits = 0u;
  uint64_t frame_reissue_triangles = 0u;
  uint32_t frame_oversized_reissues = 0u;
  bool recapture_pending = false;
  bool tier_implied_by_debug = false;
  WrvReasonCode backend_reason = WrvReasonCode::NONE;
  std::string backend_status = "off";
  WrvCaptureSummary capture = {};
  std::array<const char*, 10> reason_codes = {"none", "none", "none", "none", "none",
                                              "none", "none", "none", "none", "none"};
};

// Published once per present for the overlay and the clipboard report.
struct WrvDiagSnapshot {
  mutable std::shared_mutex mutex;
  uint64_t version = 0u;
  uint64_t frame = 0u;
  WrvTier tier = WrvTier::Off;
  WrvAoMode ao_mode = WrvAoMode::Off;
  WrvDebugView debug_view = WrvDebugView::OFF;
  uint64_t draws_observed = 0u;
  uint64_t lighting_draws = 0u;
  uint64_t water_ssr_draws = 0u;
  uint64_t shadow_draws = 0u;
  uint64_t gbuffer_draws = 0u;
  uint64_t forward_t17_draws = 0u;
  // M0's whole-frame GPU total, published separately from the profiler's per-row WRV totals.
  float frame_gpu_ms = 0.f;
  WrvM0Census census = {};
};

}  // namespace falcom_wrv
