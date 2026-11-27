#ifndef FALCOM_WORLD_PT_RESTIR_LAYOUT_H_
#define FALCOM_WORLD_PT_RESTIR_LAYOUT_H_

#ifdef __cplusplus
#include <cstddef>
#include <cstdint>
#endif

#include <Rtxdi/PT/ReSTIRPTParameters.h>
#include <Rtxdi/DI/ReSTIRDIParameters.h>
#include <Rtxdi/RtxdiParameters.h>

// No arrays: HLSL cbuffer packing puts each array element in its own 16-byte register, which breaks the C++ mirror.
struct PtRestirConstants {
  RTXDI_RuntimeParameters runtime;
  RTXDI_LightBufferParameters light_buffer;
  RTXDI_DIInitialSamplingParameters nee;
  RTXDI_PTParameters restir;
  uint32_t prev_light_count;
  uint32_t history_valid;
  uint32_t prev_deferred_count;
  uint32_t stable_light_remap;
  // Unified PT direct-light settings (M6). All scalars keep identical C++/HLSL packing; the two padding floats
  // align retired_sun_pad3 to a 16-byte register in both languages (HLSL would insert that padding implicitly).
  float sun_angular_radius;
  float lamp_radius;
  uint32_t isfast_light_jitter;
  float local_normal_bias, local_char_normal_bias, local_clearance;
  float sun_normal_bias, sun_char_normal_bias, sun_max_distance;
  uint32_t sun_casters_only;
  float local_clamp;
  uint32_t local_clamp_enabled;
  float char_lamp_intensity;
  float local_char_self_softening, sun_char_self_softening;
  float retired_sun_pad0, retired_sun_pad1, retired_sun_pad2;
  float foliage_tint_padding0, foliage_tint_padding1;
#ifdef __cplusplus
  float retired_sun_pad3[3];
#else
  float3 retired_sun_pad3;
#endif
  float sun_darkening, sun_char_darkening;
  float pt_intensity, pt_char_intensity;
  uint32_t direct_enabled, tile_count, debug_view, sun_detail_view;
  float direct_clamp;
  // Prepared-scene coverage AABB for the shading-time sun ray (rt12_rtxdi_transfer.hpp:1996-2000).
#ifdef __cplusplus
  float coverage_min[3];
#else
  float3 coverage_min;
#endif
  float coverage_size;
  uint32_t coverage_valid;
  float lamp_toon;
  uint32_t game_sun_shadows, gi_clamp_per_bounce;
  uint32_t sharc_min_bounce, resampling_none, debug_channel, char_interior_sun_gate;
  float lamp_wrap_scale, lamp_intensity;
  uint32_t lamp_material_scale, lamp_bands;
  float sun_toon, char_sun_toon, char_lamp_toon, sun_intensity;
  float char_terminator_fade;
  uint32_t sun_bands;
  float terminator_padding1, terminator_padding2;
  uint32_t ao_rays;
  float ao_radius, char_self_ao_strength, char_self_ao_gap;
  float char_self_ao_radius;
  uint32_t refl_nee_samples;
  float refl_ao_radius, sun_fill_scale;
};

#ifdef __cplusplus
static_assert(sizeof(PtRestirConstants) % 16 == 0);
static_assert(offsetof(PtRestirConstants, sun_angular_radius) % 16 == 0);
static_assert(offsetof(PtRestirConstants, retired_sun_pad3) % 16 == 0);
static_assert(offsetof(PtRestirConstants, coverage_min) % 16 == 0);
inline constexpr uint32_t kPtRestirConstantsBytes = (sizeof(PtRestirConstants) + 255u) & ~255u;
#endif

#endif  // FALCOM_WORLD_PT_RESTIR_LAYOUT_H_
