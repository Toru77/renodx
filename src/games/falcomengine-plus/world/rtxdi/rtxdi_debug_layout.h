#ifndef FALCOM_WORLD_RTXDI_DEBUG_LAYOUT_H_
#define FALCOM_WORLD_RTXDI_DEBUG_LAYOUT_H_

#define RTXDI_DEBUG_VIEW_OFF                0u
#define RTXDI_DEBUG_VIEW_LOCAL_STATUS       1u
#define RTXDI_DEBUG_VIEW_RECEIVER_CLASS     2u
#define RTXDI_DEBUG_VIEW_SELECTED_LIGHT     3u
#define RTXDI_DEBUG_VIEW_RAW_DIFFUSE        4u
#define RTXDI_DEBUG_VIEW_FILTERED_DIFFUSE   5u
#define RTXDI_DEBUG_VIEW_DISTANCE_VALIDITY  6u
#define RTXDI_DEBUG_VIEW_DISTANCE_MAGNITUDE 7u
#define RTXDI_DEBUG_VIEW_CONSUMER_SELECTION 8u
#define RTXDI_DEBUG_VIEW_SUN_VISIBILITY     9u
// Unified PT views (A18): SHARC, Material and AO are written by the initial pass, the others by final shading.
#define PT_DEBUG_VIEW_SHARC                 10u
#define PT_DEBUG_VIEW_MATERIAL              11u
#define PT_DEBUG_VIEW_RAW                   12u
#define PT_DEBUG_VIEW_RESTIR                13u
#define PT_DEBUG_VIEW_FINAL_DIFFUSE         14u
#define PT_DEBUG_VIEW_FINAL_SPECULAR        15u
#define PT_DEBUG_VIEW_AO                    16u
// A53: off-screen (atlas / cache / learned) material of the primary surface and of the actual design A reflection hits,
// written by final shading as display colours.
#define PT_DEBUG_VIEW_REFLECTION_WORLD      17u
// A74 M3.2: FRR_char from the forward pass; glass shows magenta from the water pass
#define PT_DEBUG_VIEW_FORWARD_REFLECTION    18u

// PT ReSTIR view channel (PtDebugChannel).
#define PT_DEBUG_CHANNEL_UCW               0u
#define PT_DEBUG_CHANNEL_M                 1u
#define PT_DEBUG_CHANNEL_AGE               2u
#define PT_DEBUG_CHANNEL_PATH_LENGTH       3u
#define PT_DEBUG_CHANNEL_RC_LENGTH         4u
#define PT_DEBUG_CHANNEL_INITIAL_VS_REUSED 5u

// PT Reflection World view channel (PtReflWorldChannel, A53).
#define PT_REFL_WORLD_CHANNEL_ALBEDO      0u  // off-screen material albedo of the primary surface (primary ray, no G-buffer)
#define PT_REFL_WORLD_CHANNEL_SOURCE      1u  // its source, false colour
#define PT_REFL_WORLD_CHANNEL_SWITCH_DIFF 2u  // G-buffer vs off-screen: R off-screen brighter, G darker, B normal angle
#define PT_REFL_WORLD_CHANNEL_HIT_SOURCE  3u  // first design A reflection hit's material source, false colour
#define PT_REFL_WORLD_CHANNEL_HIT_ALBEDO  4u  // first design A reflection hit's albedo
#define PT_REFL_WORLD_CHANNEL_LIT         5u  // channel 0's hit shaded as a design A reflection hit, sky on miss (A64)
#define PT_REFL_WORLD_CHANNEL_GBUFFER_ALBEDO 6u  // this pixel's unlit G-buffer albedo, to compare with channel 0 (A64)

// Reflection-world material source (PtMaterial.debug_source bits 5..9, A53), in palette order.
#define PT_REFL_WORLD_SOURCE_GBUFFER          0u   // white
#define PT_REFL_WORLD_SOURCE_ATLAS_CALIBRATED 1u   // green
#define PT_REFL_WORLD_SOURCE_ATLAS_RAW        2u   // yellow-green
#define PT_REFL_WORLD_SOURCE_UNSLICED_ALPHA   3u   // orange
#define PT_REFL_WORLD_SOURCE_UNSLICED_NO_UV   4u   // dark orange-red
#define PT_REFL_WORLD_SOURCE_LAYERED_CACHE    5u   // teal
#define PT_REFL_WORLD_SOURCE_LAYERED_STEEP    6u   // crimson
#define PT_REFL_WORLD_SOURCE_CACHE_FINE       7u   // cyan
#define PT_REFL_WORLD_SOURCE_CACHE_COARSE     8u   // blue
#define PT_REFL_WORLD_SOURCE_CACHE_FAR        9u   // indigo
#define PT_REFL_WORLD_SOURCE_LEARNED          10u  // violet
#define PT_REFL_WORLD_SOURCE_EMISSIVE         11u  // magenta
#define PT_REFL_WORLD_SOURCE_FALLBACK         12u  // red (neutral grey fallback)

#define RTXDI_SUN_DETAIL_STATUS       0u
#define RTXDI_SUN_DETAIL_REASON       1u
#define RTXDI_SUN_DETAIL_HIT_DISTANCE 2u
#define RTXDI_SUN_DETAIL_LAYERS       3u
#define RTXDI_SUN_DETAIL_BLOCKER      4u

#define RTXDI_DEBUG_CONSUMER_UNAVAILABLE 0u
#define RTXDI_DEBUG_CONSUMER_FILTERED    1u
#define RTXDI_DEBUG_CONSUMER_RAW         2u
#define RTXDI_DEBUG_CONSUMER_BLOCKED     3u
#define RTXDI_DEBUG_CONSUMER_EMPTY       4u
#define RTXDI_DEBUG_CONSUMER_FALLBACK    5u
#define RTXDI_DEBUG_CONSUMER_INVALID     6u

#define RTXDI_DEBUG_REASON_NONE                0u
#define RTXDI_DEBUG_REASON_BACKEND_UNAVAILABLE 1u
#define RTXDI_DEBUG_REASON_NOT_PRODUCED        2u
#define RTXDI_DEBUG_REASON_NO_SDK              3u
#define RTXDI_DEBUG_REASON_RR_SUPPRESSED       4u
#define RTXDI_DEBUG_REASON_WAITING_INPUT       5u
#define RTXDI_DEBUG_REASON_STALE_IDENTITY      6u
#define RTXDI_DEBUG_REASON_INVALID_RESOURCE    7u
#define RTXDI_DEBUG_REASON_BVH_SUPERSEDED      8u
#define RTXDI_DEBUG_REASON_PRODUCER_DISABLED   9u

#ifdef __cplusplus
#include <cstdint>
enum class RtxdiDebugView : uint32_t {
  Off = RTXDI_DEBUG_VIEW_OFF,
  LocalStatus = RTXDI_DEBUG_VIEW_LOCAL_STATUS,
  ReceiverClass = RTXDI_DEBUG_VIEW_RECEIVER_CLASS,
  SelectedLight = RTXDI_DEBUG_VIEW_SELECTED_LIGHT,
  RawDiffuse = RTXDI_DEBUG_VIEW_RAW_DIFFUSE,
  FilteredDiffuse = RTXDI_DEBUG_VIEW_FILTERED_DIFFUSE,
  DistanceValidity = RTXDI_DEBUG_VIEW_DISTANCE_VALIDITY,
  DistanceMagnitude = RTXDI_DEBUG_VIEW_DISTANCE_MAGNITUDE,
  ConsumerSelection = RTXDI_DEBUG_VIEW_CONSUMER_SELECTION,
  SunVisibility = RTXDI_DEBUG_VIEW_SUN_VISIBILITY,
  PtSharc = PT_DEBUG_VIEW_SHARC,
  PtMaterial = PT_DEBUG_VIEW_MATERIAL,
  PtRaw = PT_DEBUG_VIEW_RAW,
  PtRestir = PT_DEBUG_VIEW_RESTIR,
  PtFinalDiffuse = PT_DEBUG_VIEW_FINAL_DIFFUSE,
  PtFinalSpecular = PT_DEBUG_VIEW_FINAL_SPECULAR,
  PtAo = PT_DEBUG_VIEW_AO,
  PtReflectionWorld = PT_DEBUG_VIEW_REFLECTION_WORLD,
  PtForwardReflection = PT_DEBUG_VIEW_FORWARD_REFLECTION,
};

inline constexpr const char* kRtxdiDebugViewNames[] = {
    "Off", "Local status", "Receiver class", "Selected light/type", "Raw diffuse", "Filtered diffuse",
    "Distance validity", "Distance magnitude", "Consumer selection", "Sun visibility", "PT SHARC", "PT Material",
    "PT Raw", "PT ReSTIR", "PT Final Diffuse", "PT Final Specular", "PT AO", "PT Reflection World",
    "PT Forward Reflection"};
static_assert(sizeof(kRtxdiDebugViewNames) / sizeof(kRtxdiDebugViewNames[0]) == PT_DEBUG_VIEW_FORWARD_REFLECTION + 1u);

inline constexpr const char* kPtDebugChannelNames[] = {"UCW", "M", "Age", "Path length", "Rc length",
                                                       "Initial vs reused"};
static_assert(sizeof(kPtDebugChannelNames) / sizeof(kPtDebugChannelNames[0]) == PT_DEBUG_CHANNEL_INITIAL_VS_REUSED + 1u);

inline constexpr const char* kPtReflWorldChannelNames[] = {"Off-screen albedo", "Off-screen source", "Switchover difference",
                                                           "Reflection hit source", "Reflection hit albedo", "Lit off-screen",
                                                           "G-buffer albedo"};
static_assert(sizeof(kPtReflWorldChannelNames) / sizeof(kPtReflWorldChannelNames[0]) == PT_REFL_WORLD_CHANNEL_GBUFFER_ALBEDO + 1u);

enum class RtxdiDebugPresentationOwner : uint32_t {
  Lighting,
  Rtxdi,
  Bvh,
};

constexpr RtxdiDebugPresentationOwner ResolveRtxdiDebugPresentationOwner(uint32_t requested_view, bool bvh_active) {
  if (bvh_active) return RtxdiDebugPresentationOwner::Bvh;
  if (requested_view != RTXDI_DEBUG_VIEW_OFF) return RtxdiDebugPresentationOwner::Rtxdi;
  return RtxdiDebugPresentationOwner::Lighting;
}

constexpr uint32_t ResolveRtxdiDebugEffectiveView(uint32_t requested_view, bool bvh_active) {
  return bvh_active ? RTXDI_DEBUG_VIEW_OFF : requested_view;
}

constexpr bool RtxdiDebugDistanceExportRequested(uint32_t effective_view) {
  return effective_view == RTXDI_DEBUG_VIEW_DISTANCE_VALIDITY
         || effective_view == RTXDI_DEBUG_VIEW_DISTANCE_MAGNITUDE;
}

constexpr bool RtxdiSunDetailExportRequested(uint32_t effective_view, uint32_t detail_view) {
  return effective_view == RTXDI_DEBUG_VIEW_SUN_VISIBILITY
         && (detail_view == RTXDI_SUN_DETAIL_REASON || detail_view == RTXDI_SUN_DETAIL_HIT_DISTANCE
             || detail_view == RTXDI_SUN_DETAIL_LAYERS || detail_view == RTXDI_SUN_DETAIL_BLOCKER);
}
#endif

#endif  // FALCOM_WORLD_RTXDI_DEBUG_LAYOUT_H_
