#pragma once

// Extended Shadows M0 (feasibility measurement) and M1 (raster point-light cube shadow maps).
//
// While Enable Diagnostics is on, every draw on the immediate context is observed:
// - shadow-candidate draws (a depth view bound and either a light-view vertex shader or no render target) are grouped
//   by depth view and viewport; each group is one shadow map, cascade or array slice the game renders into;
// - camera-view draws with two or more render targets are counted as the G-buffer pass;
// - at the lighting draw, t11 dynamicLights_g, t12 lightIndices_g and b0 cb_scene are copied to staging buffers every
//   Light Readback interval (1, 2, 4 or 10 frames) and mapped at a later present with D3D11_MAP_FLAG_DO_NOT_WAIT (no stall);
// - runs of consecutive shadow-candidate draws are timed with D3D11 timestamp and pipeline-statistics queries in a
//   TIMING_SLOT_COUNT ring, read with D3D11_ASYNC_GETDATA_DONOTFLUSH (no GPU wait).
// The probe (off by default) re-issues each light-view draw on odd frames with a geometry shader created from that
// draw's own vertex shader by CreateGeometryShaderWithStreamOutput with D3D11_SO_NO_RASTERIZED_STREAM and no
// stream-output buffer bound: the vertex and geometry stages run again, nothing is rasterized or written. Even frames
// are the baseline, so the GPU time difference between the two is the probe's cost.
//
// M1 (Cube Shadow Maps, independent of Enable Diagnostics): every light-view shadow draw is re-issued (once per fan-out
// pass, see M5.3) with cb_shadow bound to an identity matrix, so the game's own vertex shader (skinning, wind, instancing,
// indirect) outputs the world position in SV_Position. CUBE_SHADER_SOURCE's geometry shader culls each triangle against
// every selected light's sphere and emits it to the cube faces it touches (SV_RenderTargetArrayIndex = slot * 6 + face) of
// a D16 cube array; b1 holds the mask of light slots the draw renders into.
// M1.1 / M5.11 / M5.12: casters are classified by the game's target. Draws into non-skinned shadow targets (single maps
// and non-skinned array slices such as Kai's 4096x4096x9 static cache) and opaque rigid camera-view G-buffer draws
// (unprojected via CubeFanoutCameraGS using cb_scene.viewProjInv_g) accumulate with LESS into each light slot's persistent
// static faces, tracked per draw/slot in static_captured_slots under a per-frame slot/triangle budget. A slot's static
// faces are cleared only when it is assigned a light, its light moves, or a promoted dynamic target is purged. Skinned
// array shadow maps (sun cascades, spot shadows) are dynamic: they are re-issued from the elected skinned array view into
// the dynamic layer (distance-tiered to at most 16 slots/frame when >16 lights are visible). The lighting shaders read
// min(static, dynamic) on environment pixels and static-only / dynamic-clearance / full on characters (M5.12).
// M2 (Point Light Shadows; Sora 2nd, and Sora 1st since M2.3): OnLightingDraw binds the merged static + dynamic cube
// depth array at t41 and CubeLightConstants at b9 to the lighting pixel stage; its point-light loops match each lamp to a
// slot by position and filter that slot's faces with customshaders/shadows/extended_point_shadows.hlsli. OnLightingDrawn
// restores the game's bindings after the draw.
// M2.1: Cube Resolution, Local Light Budget (active light slots, at most MAX_CUBE_LIGHTS; the fan-out shader is compiled
// with one GS instance per slot, per pass) and Light Clearance are applied by rebuilding every cube resource once a changed
// value has held for CUBE_SETTINGS_SETTLE_FRAMES presents. M5.11: Light Clearance is folded into the hardware near plane of
// the depth-only cube pass, and the lighting shaders leave receivers inside it lit, so a lamp's own fixture casts nothing.
// Depth is standard D3D cube addressing with a per-light perspective depth: depth = A + B / major_axis_distance,
// A = far / (far - near), B = -far * near / (far - near), far = light radius at assignment, cleared to 1, LESS.
// Cube GPU Timing (off by default) samples one frame in GPU_TIMING_INTERVAL with whole-frame, shadow-span and cube
// maintenance timestamps only; there are no per-draw queries.
// M5.0: M0 diagnostics also run on Kai, whose cb_scene has no shadowmapCascadeCount_g and a float2 shadowSplitDistance_g.
// Cube Shadow Maps (M1 onward) run only where g_cube_supported is set: Sora 1st, Sora 2nd and Kai (M5.1), whose lighting
// shaders declare the cube registers.
// M5.3: Local Light Budget goes up to MAX_CUBE_LIGHTS = 64. gs_5_0 allows 32 GS instances, so the fan-out shader is
// compiled per group of CUBE_FANOUT_PASS_SLOTS slots (CUBE_SLOT_BASE) and a re-issued draw runs a group's pass only when
// its mask has a slot there; above 32 lights the applied Cube Resolution is capped at CUBE_HIGH_BUDGET_MAX_RESOLUTION.
// M5.5: a newly assigned slot's shadow fades in over CUBE_FADE_SECONDS once casters have been drawn into it
// (CubeLightConstants fade), and light selection ranks lights from the camera moved ahead along its view axis by its
// smoothed forward speed (at most CUBE_LOOKAHEAD_MAX_DISTANCE, below half of CUBE_REPLACE_MARGIN).
// M5.8 / M5.12: b1 lists the slots a re-issued draw renders into; the fan-out shader is compiled with 1, 2, 4, 8, 16 or 32 GS
// instances per pass (CUBE_FANOUT_INSTANCE_COUNTS) and a draw runs the smallest one that holds its list, one pass per
// CUBE_FANOUT_PASS_SLOTS listed slots. M5.12 replaces target-level static settling with a bounded per-draw capture cache,
// per-frame static amortization budget, G-buffer rigid static capture, and 16-slot distance-tiered dynamic updates.
// M5.9: with Diagnostics off TileBitmaskCS compresses t12 to one bit per referenced t11 record, so the readback copies
// 512 bytes instead of every tile, and cb_scene is copied as the subrange OnPresent reads; the cube depth array is two
// layers of one texture, the dynamic one cleared per updated slot instead of being copied over the static layer.
//
// Off: draw, lighting and present hooks return after one atomic load. Only OnInitPipeline (one DXBC parse per created
// shader) and OnDestroyPipeline always run, so shaders created before the switch is turned on are known.
// Threading: g_render is touched only by immediate-context draw events, the lighting draw hook (immediate context only)
// and present, which D3D11 serializes. The overlay reads g_published, g_cube_published and g_gpu_timing_published. Lock
// rule (AGENTS.md): no graphics call is made while g_shaders.mutex or a published-state mutex is held.

#include "./capture/capture_budget.hpp"
#include "./capture/capture_demand.hpp"
#include "./capture/capture_draw_observer.hpp"
#include "./capture/capture_scene_lights.hpp"
#include <d3d11.h>
#include <d3d11_1.h>
#include <d3dcompiler.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <bit>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <format>
#include <functional>
#include <iterator>
#include <limits>
#include <memory>
#include <mutex>
#include <numeric>
#include <shared_mutex>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

#include <deps/imgui/imgui.h>
#include <include/reshade.hpp>

#include "../../utils/directx.hpp"
#include "../../utils/hash.hpp"
#include "../../utils/log.hpp"
#include "../../utils/pipeline.hpp"
#include "../../utils/shader.hpp"
#include "./world/contract/dxbc_patch.hpp"
#include "./world/contract/shader_contract.hpp"
#include "./world/game_lights.hpp"

namespace falcom_extended_shadows {

inline constexpr uint32_t MAX_GROUPS = 32u;
inline constexpr uint32_t MAX_RUNS = 64u;
inline constexpr uint32_t TIMING_SLOT_COUNT = 4u;
// Light readback staging ring: a slot is freed at the first present after the GPU copied into it, so at Every Frame up to
// the frame latency (3, plus a frame-generation frame) copies are pending at once. Staging buffers are created on first use.
inline constexpr uint32_t LIGHT_SLOT_COUNT = 6u;
// Light Readback choices (frames between lamp-buffer readbacks); the setting stores the index.
inline constexpr std::array<uint64_t, 4> LIGHT_READBACK_INTERVALS = {1u, 2u, 4u, 10u};
inline constexpr std::array<const char*, 4> LIGHT_READBACK_NAMES = {"Every Frame", "Every 2 Frames", "Every 4 Frames", "Every 10 Frames"};
static_assert(LIGHT_READBACK_INTERVALS[1] == 2u && LIGHT_READBACK_INTERVALS[2] == 4u && LIGHT_READBACK_INTERVALS[3] == 10u,
              "the Light Readback labels spell out these intervals");
// Published on frames where frame_serial % PUBLISH_INTERVAL == 1: odd frames, which are the probe frames.
inline constexpr uint64_t PUBLISH_INTERVAL = 30u;
inline constexpr size_t MAX_DUPLICATE_KEYS = 16384u;
inline constexpr size_t MAX_VERTEX_ROWS = 256u;
inline constexpr size_t SHOWN_VERTEX_ROWS = 16u;
inline constexpr uint32_t MAX_READBACK_BYTES = 8u * 1024u * 1024u;
// M5.9a: compact light readback. TileBitmaskCS turns t12 into one bit per t11 record some tile lists, so with Diagnostics
// off the readback staging copy is COMPACT_BITMASK_BYTES instead of the whole tile buffer.
inline constexpr uint32_t COMPACT_BITMASK_WORDS = 128u;
inline constexpr uint32_t COMPACT_BITMASK_MAX_RECORDS = COMPACT_BITMASK_WORDS * 32u;
inline constexpr uint32_t COMPACT_BITMASK_BYTES = COMPACT_BITMASK_WORDS * sizeof(uint32_t);
inline constexpr const char TILE_BITMASK_SHADER_SOURCE[] = R"hlsl(
struct TileLightIndices
{
  int point_indices[63];
  uint point_count;
  int spot_indices[63];
  uint spot_count;
  int probe_indices[14];
  uint probe_count;
  float tile_depth_inv;
};

StructuredBuffer<TileLightIndices> g_tiles : register(t0);
RWBuffer<uint> g_point_bitmask : register(u0);

groupshared uint s_mask[128];

[numthreads(64, 1, 1)]
void TileBitmaskCS(uint3 dispatch_id : SV_DispatchThreadID, uint group_index : SV_GroupIndex)
{
  s_mask[group_index] = 0u;
  s_mask[group_index + 64u] = 0u;
  GroupMemoryBarrierWithGroupSync();

  uint tile_count = 0u;
  uint tile_stride = 0u;
  g_tiles.GetDimensions(tile_count, tile_stride);
  if (dispatch_id.x < tile_count)
  {
    const uint point_count = min(g_tiles[dispatch_id.x].point_count, 63u);
    [loop]
    for (uint entry = 0u; entry < point_count; ++entry)
    {
      const int light_index = g_tiles[dispatch_id.x].point_indices[entry];
      if (light_index >= 0 && (uint)light_index < 4096u)
      {
        const uint index = (uint)light_index;
        InterlockedOr(s_mask[index >> 5u], 1u << (index & 31u));
      }
    }
  }
  GroupMemoryBarrierWithGroupSync();

  const uint word0 = s_mask[group_index];
  if (word0 != 0u)
  {
    InterlockedOr(g_point_bitmask[group_index], word0);
  }
  const uint word1 = s_mask[group_index + 64u];
  if (word1 != 0u)
  {
    InterlockedOr(g_point_bitmask[group_index + 64u], word1);
  }
}
)hlsl";
static_assert(COMPACT_BITMASK_MAX_RECORDS == 4096u && sizeof(falcom_world::game_lights::LightIndexDataCpu) == 576u,
              "TileBitmaskCS hard-codes the 4096-record bitmask and mirrors LightIndexData");
inline constexpr uint32_t MAX_PROBE_FANOUT = 6u;
inline constexpr float EMA_WEIGHT = 0.05f;
inline constexpr float MOVED_DISTANCE = 0.01f;
inline constexpr std::array<float, 3> NEAR_DISTANCES = {15.f, 30.f, 60.f};
inline constexpr size_t LISTED_LIGHT_COUNT = 4u;
inline constexpr std::array<const char*, 3> SCENE_TAG_NAMES = {"Unspecified", "Interior", "Exterior"};
// Largest Local Light Budget: CubeLightConstants and CUBE_SHADER_SOURCE hold this many light records; slot masks are
// uint64_t. gs_5_0 allows at most 32 GS instances, so a re-issued draw runs one fan-out pass per CUBE_FANOUT_PASS_SLOTS
// slots of its list (CubeSlotListConstants), each with the smallest CUBE_FANOUT_INSTANCE_COUNTS variant that holds them.
inline constexpr uint32_t MAX_CUBE_LIGHTS = 64u;
inline constexpr uint32_t CUBE_FANOUT_PASS_SLOTS = 32u;
inline constexpr uint32_t CUBE_FANOUT_PASS_COUNT = 2u;
inline constexpr std::array<uint32_t, 6> CUBE_FANOUT_INSTANCE_COUNTS = {1u, 2u, 4u, 8u, 16u, 32u};
// Fan-out shader variant pass * CUBE_FANOUT_INSTANCE_COUNTS.size() + size index.
inline constexpr size_t CUBE_FANOUT_VARIANT_COUNT = CUBE_FANOUT_PASS_COUNT * CUBE_FANOUT_INSTANCE_COUNTS.size();
static_assert(MAX_CUBE_LIGHTS >= 1u && MAX_CUBE_LIGHTS <= CUBE_FANOUT_PASS_SLOTS * CUBE_FANOUT_PASS_COUNT
                  && CUBE_FANOUT_PASS_SLOTS == 32u && CUBE_FANOUT_PASS_COUNT == 2u
                  && CUBE_FANOUT_INSTANCE_COUNTS.back() == CUBE_FANOUT_PASS_SLOTS,
              "slot masks are uint64_t, gs_5_0 allows at most 32 GS instances, and the largest variant covers a whole pass");
// Above CUBE_FANOUT_PASS_SLOTS lights the applied Cube Resolution is at most this: 64 lights at 1024 would take 1.5 GiB of D16.
inline constexpr uint32_t CUBE_HIGH_BUDGET_MAX_RESOLUTION = 512u;
inline constexpr uint32_t CUBE_FACE_COUNT = 6u;
// Cube Resolution choices (texels per face edge); the setting stores the index.
inline constexpr std::array<uint32_t, 3> CUBE_RESOLUTIONS = {256u, 512u, 1024u};
// Presents a changed Cube Resolution, Local Light Budget or Light Clearance must hold before the cube is rebuilt.
inline constexpr uint32_t CUBE_SETTINGS_SETTLE_FRAMES = 30u;
inline constexpr uint32_t CUBE_LAYER_STATIC = 0u;
inline constexpr uint32_t CUBE_LAYER_DYNAMIC = 1u;
inline constexpr uint32_t CUBE_LAYER_COUNT = 2u;
// M5.12: Per-draw static capture cache (draw_key -> captured_slot_mask + last_seen_frame).
inline constexpr size_t CUBE_MAX_STATIC_CAPTURE_KEYS = 16384u;
inline constexpr size_t CUBE_STATIC_CAPTURE_PRUNE_TRIGGER = 14336u;
inline constexpr uint64_t CUBE_STATIC_CAPTURE_STALE_FRAMES = 300u;
inline constexpr size_t CUBE_STATIC_SWEEP_BUCKETS_PER_FRAME = 256u;
inline constexpr size_t CUBE_STATIC_PRUNE_BUCKETS_PER_FRAME = 1024u;
inline constexpr size_t CUBE_STATIC_PRUNE_MAX_ERASES_PER_FRAME = 256u;
inline constexpr uint64_t CUBE_STATIC_PRUNE_PRESSURE_STALE_FRAMES = 60u;

// M5.12: Per-frame static amortization budget (keeps static capture stutter-free on area loads / sudden bursts).
inline constexpr uint32_t CUBE_STATIC_MAX_SLOTS_PER_DRAW = 4u;
inline constexpr uint32_t CUBE_STATIC_MAX_SLOT_DRAWS_PER_FRAME = 192u;
inline constexpr uint64_t CUBE_STATIC_MAX_SLOT_TRIS_PER_FRAME = 500000u;
inline constexpr uint64_t CUBE_STATIC_INDIRECT_EST_TRIS_PER_SLOT = 4000u;

inline constexpr float CUBE_SLOT_REFRESH_PARALLAX_COS = 0.50f;  // cos(60 deg)
inline constexpr float CUBE_SLOT_REFRESH_MIN_PARALLAX_DIST = 2.0f;
inline constexpr float CUBE_SLOT_REFRESH_UNPIN_DIST = 3.5f;
inline constexpr float CUBE_SLOT_REFRESH_FRUSTUM_INSIDE_MARGIN = 0.5f;
inline constexpr float CUBE_SLOT_REFRESH_MIN_RADIUS = 10.f;
inline constexpr float CUBE_SLOT_REFRESH_RADIUS_HYSTERESIS_MIN = 0.5f;
inline constexpr float CUBE_SLOT_REFRESH_RADIUS_HYSTERESIS_MAX = 1.5f;
inline constexpr uint64_t CUBE_SLOT_REFRESH_COOLDOWN_FRAMES = 45u;
inline constexpr uint64_t CUBE_SLOT_REFRESH_PENDING_TIMEOUT_FRAMES = 180u;
inline constexpr uint32_t CUBE_SLOT_REFRESH_MIN_VISIBLE_READBACKS = 2u;
inline constexpr uint32_t CUBE_SLOT_MAX_REFRESHES_PER_READBACK = 1u;
inline constexpr uint32_t CUBE_MAX_EVICTIONS_PER_READBACK = 2u;

// M5.12: Distance-tiered dynamic updates (hard cap <= 16 slots/frame; <= 16 visible -> all every frame;
// > 16 visible -> nearest 8 every frame + 8 far slots via round-robin cursor).
inline constexpr uint32_t CUBE_DYNAMIC_MAX_SLOTS_PER_FRAME = 16u;
inline constexpr uint32_t CUBE_DYNAMIC_NEAR_SLOTS = 8u;
inline constexpr uint32_t CUBE_DYNAMIC_FAR_SLOTS = 8u;
static_assert(CUBE_DYNAMIC_NEAR_SLOTS + CUBE_DYNAMIC_FAR_SLOTS == CUBE_DYNAMIC_MAX_SLOTS_PER_FRAME
                  && CUBE_DYNAMIC_MAX_SLOTS_PER_FRAME <= CUBE_FANOUT_PASS_SLOTS,
              "dynamic updates fit in a single fan-out pass (<= 16 slots/frame)");

inline constexpr size_t CUBE_MAX_STATIC_MESH_KEYS = 8192u;
inline constexpr uint32_t CUBE_STALE_RELEASE_READBACKS = 32u;
inline constexpr float CUBE_STALE_RELEASE_GAP = 80.f;
inline constexpr std::array<const char*, 3> CUBE_STATIC_REISSUE_NAMES = {
    "Capture Once", "Auto (Per-Draw Cache)", "Every Frame"};
// M5.12: Character Dynamic Shadows mode packed into CubeLightConstants::clearance.w:
//   0 = Environment Only (-1.0f sentinel: characters sample static layer only, half the fetches)
//   1 = Other Characters Only (0.45f dynamic-only self-clearance floor)
//   2 = Full Self-Shadow (0.0f: dynamic layer uses Character Self-Shadow Clearance as-is)
inline constexpr std::array<const char*, 3> CUBE_CHAR_DYNAMIC_MODE_NAMES = {
    "Environment Only", "Other Characters Only", "Full Self-Shadow"};
inline constexpr float CUBE_CHAR_OTHER_DYNAMIC_CLEARANCE = 0.45f;
inline constexpr size_t CUBE_MAX_TARGETS = 64u;
// Frames covered by CubeTarget::history (one bit per frame).
inline constexpr uint32_t CUBE_CADENCE_FRAMES = 64u;
inline constexpr uint32_t CUBE_PREVIEW_TILE = 256u;
inline constexpr uint32_t CUBE_PREVIEW_WIDTH = CUBE_PREVIEW_TILE * 3u;
inline constexpr uint32_t CUBE_PREVIEW_HEIGHT = CUBE_PREVIEW_TILE * 2u;
// cb_shadow is 80 bytes in every dumped light-view shader: shadowViewProj_g (c0-c3) and shadowAlphaTestEnable_g (c4).
inline constexpr uint32_t CUBE_SHADOW_CB_BYTES = 80u;
// Candidate lights: point lights in screen tiles unshadowed by the game. The game's t11/t12 list only lamps that touch the
// view, so a slot whose light is missing from a readback is retained, static faces and all (M3.6). A light takes a free
// slot at any distance; with the budget full it takes the slot with the largest gap (distance - radius), in view or
// retained, when its own gap is at least CUBE_REPLACE_MARGIN smaller (M5.4).
inline constexpr float CUBE_MATCH_DISTANCE = 0.05f;
// A slot whose light is found within this distance of its old position follows it and is cleared.
inline constexpr float CUBE_MOVE_DISTANCE = 2.f;
// M5.4: replacement hysteresis in world units (see the candidate comment above).
inline constexpr float CUBE_REPLACE_MARGIN = 5.f;
// M5.4: a slot missed in earlier readbacks follows only a light of its own radius (within CUBE_MATCH_DISTANCE); a slot that
// ever followed a moving light is released after this many readbacks without it.
inline constexpr uint32_t CUBE_MOVING_RELEASE_READBACKS = 4u;
// M5.5: a slot's shadow fades in over CUBE_FADE_SECONDS of wall-clock time. It advances at presents after the slot's
// faces were cleared, once a single map has fed the slot or CUBE_FADE_CASTER_WAIT_FRAMES presents after assignment
// (lights with dynamic casters only), so an empty slot never fades in blank. A present advances it by at most
// CUBE_FADE_MAX_STEP_SECONDS.
inline constexpr float CUBE_FADE_SECONDS = 0.4f;
inline constexpr float CUBE_FADE_MAX_STEP_SECONDS = 0.1f;
inline constexpr uint64_t CUBE_FADE_CASTER_WAIT_FRAMES = 4u;
// M5.5: selection lookahead. Camera velocity between readbacks is smoothed with time constant
// CUBE_LOOKAHEAD_SMOOTHING_SECONDS; it resets on the first readback, after a gap over CUBE_LOOKAHEAD_MAX_INTERVAL_SECONDS,
// and on a jump faster than CUBE_LOOKAHEAD_CUT_SPEED units/s (camera cut, teleport); readbacks closer than
// CUBE_LOOKAHEAD_MIN_INTERVAL_SECONDS wait for the next. Its component along the view axis, times CUBE_LOOKAHEAD_SECONDS,
// moves the ranking camera; under CUBE_LOOKAHEAD_MIN_SPEED there is none.
inline constexpr float CUBE_LOOKAHEAD_SECONDS = 0.5f;
inline constexpr float CUBE_LOOKAHEAD_MAX_DISTANCE = 2.f;
inline constexpr float CUBE_LOOKAHEAD_MIN_SPEED = 0.5f;
inline constexpr float CUBE_LOOKAHEAD_CUT_SPEED = 30.f;
inline constexpr float CUBE_LOOKAHEAD_SMOOTHING_SECONDS = 0.25f;
inline constexpr float CUBE_LOOKAHEAD_MIN_INTERVAL_SECONDS = 0.005f;
inline constexpr float CUBE_LOOKAHEAD_MAX_INTERVAL_SECONDS = 0.5f;
// Gap is 1-Lipschitz in the camera position: a lookahead change of at most 2 * max can move two gaps 4 * max apart,
// which must stay under the 2 * CUBE_REPLACE_MARGIN a swap and its reversal need, or reversing direction could thrash.
static_assert(2.f * CUBE_LOOKAHEAD_MAX_DISTANCE < CUBE_REPLACE_MARGIN, "lookahead must stay below half the replacement margin");
// Near plane = max({radius * CUBE_NEAR_RATIO, CUBE_MIN_NEAR, Light Clearance}): casters inside the clearance cube are
// clipped by hardware near-plane clipping during depth-only (PS = nullptr) cube rasterization, and receivers inside the
// clearance sphere stay lit in the lighting shader. A light needs radius > 2 * max(CUBE_MIN_NEAR, Light Clearance).
inline constexpr float CUBE_NEAR_RATIO = 0.02f;
inline constexpr float CUBE_MIN_NEAR = 0.05f;
// M2/M5.1: pixel-stage registers of the cube shadows in the Sora 1st, Sora 2nd and Kai lighting shaders, which declare
// them. No other pixel shader declares t41 or b9, and no other path pushes them.
inline constexpr uint32_t LIGHTING_CUBE_DEPTH_REGISTER = 41u;
inline constexpr uint32_t LIGHTING_CUBE_LIGHTS_REGISTER = 9u;
inline constexpr uint32_t LIGHTING_CUBE_RECORD_SLOT_REGISTER = 43u;
// M5.11 A3: comparison sampler for the hardware SampleCmpLevelZero PCF, verified free in all four lighting shaders.
inline constexpr uint32_t LIGHTING_CUBE_CMP_SAMPLER_REGISTER = 10u;
inline constexpr uint32_t CUBE_RECORD_SLOT_CAPACITY = 4096u;
static_assert(CUBE_RECORD_SLOT_CAPACITY == COMPACT_BITMASK_MAX_RECORDS && (CUBE_RECORD_SLOT_CAPACITY % 64u) == 0u,
              "the record-slot table covers every t11 record and dispatches whole threadgroups");
static_assert(sizeof(falcom_world::game_lights::LightParamCpu) == 112u, "CubeLightRecord in CUBE_SHADER_SOURCE is 112 bytes");
inline constexpr uint64_t GPU_TIMING_INTERVAL = 8u;
inline constexpr uint32_t GPU_TIMING_SLOT_COUNT = 4u;
inline constexpr uint32_t MAX_SHADOW_SPANS = 8u;

static_assert(falcom_world::game_lights::kLightingLightIndicesRegister == falcom_world::game_lights::kLightingLightsRegister + 1u,
              "t11 and t12 are read with one PSGetShaderResources call");

inline float g_diag_enabled = 0.f;
inline float g_probe_enabled = 0.f;
inline float g_probe_fanout = 1.f;
inline float g_probe_group_limit = 0.f;
inline float g_scene_tag = 0.f;
inline float g_cube_enabled = 1.f;
inline float g_cube_gpu_timing_enabled = 0.f;
inline float g_cube_preview_enabled = 0.f;
inline float g_cube_preview_slot = 0.f;
inline float g_cube_apply_enabled = 1.f;
inline float g_cube_resolution = 1.f;
inline float g_cube_light_budget = 64.f;
inline float g_cube_light_clearance = 0.35f;
inline float g_cube_static_reissue = 1.f;
// M5.12 Issue 1: capture opaque rigid environment geometry from the camera G-buffer into the static cube layer.
inline float g_cube_gbuffer_static = 1.f;
// M5.12 Issue 2: Character Dynamic Shadows mode (0 = Environment Only, 1 = Other Characters Only, 2 = Full Self-Shadow).
inline float g_cube_char_dynamic_mode = 1.f;

// Set once at attach by the host: Cube Shadow Maps run only on games whose lighting shaders declare the cube registers.
inline bool g_cube_supported = false;

inline float g_light_readback = 3.f;

// Frames between lamp-buffer readbacks (Light Readback).
inline uint64_t LightReadbackInterval() {
  return LIGHT_READBACK_INTERVALS[std::min(static_cast<size_t>(std::max(g_light_readback, 0.f)), LIGHT_READBACK_INTERVALS.size() - 1u)];
}

// Bytecode and SV_Position output of a light-view vertex shader: what the probe's stream-output shader is created from.
struct ProbeSource {
  std::vector<uint8_t> bytecode;
  std::string position_semantic;
  uint32_t position_semantic_index = 0u;
};

struct VertexShaderInfo {
  uint32_t hash = 0u;
  falcom_world::contract::VsView view = falcom_world::contract::VsView::Other;
  falcom_world::contract::VsClass vs_class = falcom_world::contract::VsClass::Unclassified;
  int32_t shadow_cb_slot = -1;
  bool cube_compatible = false;
  // M5.12 Issue 1: the camera VS binds cb_scene here and can be unprojected by CubeFanoutCameraGS.
  int32_t scene_cb_slot = -1;
  bool camera_cube_compatible = false;
  std::shared_ptr<const ProbeSource> probe_source;
  ID3D11GeometryShader* probe_shader = nullptr;
  HRESULT probe_create_result = S_OK;
  bool probe_create_attempted = false;
};

// cb_scene byte offsets, read by variable name from the first pixel shader that declares t11 dynamicLights_g,
// t12 lightIndices_g and cb_scene with shadowSplitDistance_g and viewInv_g. shadowmapCascadeCount_g is optional (Kai has
// none); shadowSplitDistance_g is float3 on Sora and float2 on Kai.
struct SceneLayout {
  bool known = false;
  bool cascade_count_known = false;
  uint32_t lighting_shader_hash = 0u;
  uint32_t cascade_count_offset = 0u;
  uint32_t split_distance_offset = 0u;
  uint32_t split_distance_count = 0u;
  uint32_t view_inverse_offset = 0u;
  bool view_proj_known = false;
  uint32_t view_proj_offset = 0u;
};

struct ShaderTable {
  std::shared_mutex mutex;
  std::unordered_map<uint64_t, VertexShaderInfo> vertex;
  struct PixelShaderInfo {
    bool alpha_tested = false;
    bool non_static_caster = false;  // forward-lit character/glass/transparent PS (excluded from G-buffer static capture)
  };
  std::unordered_map<uint64_t, PixelShaderInfo> pixel;
  SceneLayout scene_layout;
  std::vector<ID3D11GeometryShader*> retired_probe_shaders;
  uint32_t parse_failures = 0u;
  std::string first_parse_failure;
};

inline ShaderTable g_shaders;

struct GroupStats {
  uint64_t depth_view = 0u;
  float viewport_x = 0.f;
  float viewport_y = 0.f;
  float viewport_width = 0.f;
  float viewport_height = 0.f;
  uint32_t depth_format = 0u;
  uint32_t resource_format = 0u;
  uint32_t width = 0u;
  uint32_t height = 0u;
  uint32_t array_size = 0u;
  uint32_t first_slice = 0u;
  uint32_t slice_count = 1u;
  uint32_t sample_count = 0u;
  uint32_t first_draw = 0u;
  uint32_t last_draw = 0u;
  uint32_t draws = 0u;
  uint32_t indirect_draws = 0u;
  uint32_t light_view_draws = 0u;
  uint32_t camera_view_draws = 0u;
  uint32_t other_view_draws = 0u;
  uint32_t alpha_tested_draws = 0u;
  uint32_t null_pixel_draws = 0u;
  uint32_t skinned_draws = 0u;
  uint32_t render_target_draws = 0u;
  uint64_t triangles = 0u;
  uint64_t light_view_triangles = 0u;
  uint64_t instances = 0u;
  std::vector<uint32_t> vertex_hashes;
  std::vector<uint64_t> shadow_buffers;
  uint32_t probe_draws = 0u;
};

struct VertexRow {
  uint32_t hash = 0u;
  falcom_world::contract::VsClass vs_class = falcom_world::contract::VsClass::Unclassified;
  int32_t shadow_cb_slot = -1;
  bool cube_compatible = false;
  uint32_t draws = 0u;
  uint64_t triangles = 0u;
  uint32_t group_mask = 0u;
  bool has_probe_source = false;
  bool probe_create_attempted = false;
  bool probe_ready = false;
  HRESULT probe_create_result = S_OK;
};

struct GbufferStats {
  uint32_t draws = 0u;
  uint32_t indirect_draws = 0u;
  uint32_t skinned_draws = 0u;
  uint32_t alpha_tested_draws = 0u;
  uint64_t triangles = 0u;
  std::vector<uint32_t> vertex_hashes;
};

struct ProbeStats {
  uint32_t issued = 0u;
  uint32_t skipped_group_filter = 0u;
  uint32_t skipped_no_position = 0u;
  uint32_t skipped_game_geometry_shader = 0u;
  uint32_t skipped_tessellation = 0u;
  uint32_t skipped_stream_output = 0u;
  uint32_t skipped_create_failed = 0u;
  uint32_t skipped_multi_draw_indirect = 0u;
  uint32_t restore_errors = 0u;
};

struct FrameStats {
  bool probe_frame = false;
  uint32_t immediate_draws = 0u;
  uint32_t unclassified_vertex_draws = 0u;
  uint32_t light_view_draws_without_depth = 0u;
  uint32_t non_triangle_draws = 0u;
  uint32_t group_overflow_draws = 0u;
  uint32_t run_overflow_draws = 0u;
  std::vector<GroupStats> groups;
  std::vector<VertexRow> vertex_rows;
  GbufferStats gbuffer;
  ProbeStats probe;
  uint32_t light_view_direct_draws = 0u;
  uint32_t unique_light_meshes = 0u;
  std::array<uint32_t, 5> meshes_by_group_count = {};
  bool duplicate_keys_capped = false;
  double hook_cpu_ms = 0.0;
  double probe_cpu_ms = 0.0;
};

struct ListedLight {
  int32_t index = 0;
  float distance = -1.f;
  float radius = 0.f;
  float color_max = 0.f;
  int32_t shadowmap_index = -1;
  std::array<float, 3> position = {};
};

struct LightStats {
  std::string status = "no readback yet";
  uint64_t frame_serial = 0u;
  uint32_t lighting_shader_hash = 0u;
  uint32_t record_count = 0u;
  uint32_t record_stride = 0u;
  uint32_t tile_count = 0u;
  uint32_t tile_stride = 0u;
  uint32_t lit_records = 0u;
  uint32_t point_lights = 0u;
  uint32_t point_lights_with_shadow = 0u;
  uint32_t spot_lights = 0u;
  uint32_t spot_lights_with_shadow = 0u;
  uint32_t max_points_per_tile = 0u;
  uint32_t max_spots_per_tile = 0u;
  uint32_t nonempty_point_tiles = 0u;
  float average_points_per_nonempty_tile = 0.f;
  std::array<uint32_t, 3> points_within = {};
  uint32_t moved_points = 0u;
  // M5.4: lit records (radius > 0, colour > 0) in no t12 tile, those behind the camera by more than their radius, and the
  // nearest one's distance.
  uint32_t off_tile_lit_records = 0u;
  uint32_t off_tile_behind_camera = 0u;
  float off_tile_nearest = std::numeric_limits<float>::infinity();
  bool scene_valid = false;
  int32_t cascade_count = 0;
  std::array<float, 3> split_distance = {};
  std::array<float, 3> camera_position = {};
  // The view z axis in world space; the camera looks down -z.
  std::array<float, 3> camera_back = {};
  std::vector<ListedLight> nearest;
  std::vector<ListedLight> brightest;
};

struct TimingSeries {
  uint32_t samples = 0u;
  float shadow_ms_ema = 0.f;
  float shadow_ms_peak = 0.f;
  float frame_ms_ema = 0.f;
  std::array<float, MAX_GROUPS> group_ms_ema = {};
  D3D11_QUERY_DATA_PIPELINE_STATISTICS statistics = {};
};

struct TimingStats {
  TimingSeries baseline;
  TimingSeries probe;
  uint32_t busy_frames = 0u;
  uint32_t disjoint_frames = 0u;
  uint32_t cpu_samples = 0u;
  uint32_t probe_cpu_samples = 0u;
  float hook_cpu_ms_ema = 0.f;
  float probe_cpu_ms_ema = 0.f;
  float present_cpu_ms_ema = 0.f;
};

struct Snapshot {
  bool active = false;
  uint64_t frame_serial = 0u;
  bool timing_available = false;
  FrameStats frame;
  LightStats lights;
  TimingStats timing;
  uint64_t deferred_draws = 0u;
  uint64_t deferred_lighting_draws = 0u;
  uint64_t light_readback_busy = 0u;
  uint32_t vertex_shaders = 0u;
  uint32_t light_view_vertex_shaders = 0u;
  uint32_t camera_view_vertex_shaders = 0u;
  uint32_t pixel_shaders = 0u;
  uint32_t alpha_tested_pixel_shaders = 0u;
  uint32_t parse_failures = 0u;
  std::string first_parse_failure;
  SceneLayout scene_layout;
};

struct PublishedState {
  std::shared_mutex mutex;
  Snapshot snapshot;
  uint64_t version = 0u;
};

inline PublishedState g_published;
inline std::atomic_bool g_active{false};
inline std::atomic_bool g_reset_requested{false};
// M5.10 P6: CubePreviewCS runs only while the ReShade overlay is being drawn. OnPresent advances g_present_frame_serial every
// presented frame and DrawTelemetryPanel records the serial it was drawn at; the preview stops CUBE_PREVIEW_IDLE_FRAMES later.
inline constexpr uint64_t CUBE_PREVIEW_IDLE_FRAMES = 4u;
inline std::atomic_uint64_t g_present_frame_serial{1u};
inline std::atomic_uint64_t g_panel_drawn_frame{0u};
inline std::atomic_uint64_t g_deferred_draws{0u};
inline std::atomic_uint64_t g_deferred_lighting_draws{0u};

struct TimingSlot {
  ID3D11Query* disjoint = nullptr;
  ID3D11Query* frame_begin = nullptr;
  ID3D11Query* frame_end = nullptr;
  std::array<ID3D11Query*, MAX_RUNS> run_begin = {};
  std::array<ID3D11Query*, MAX_RUNS> run_end = {};
  std::array<ID3D11Query*, MAX_RUNS> run_statistics = {};
  std::array<uint32_t, MAX_RUNS> run_group = {};
  uint32_t run_count = 0u;
  bool probe_frame = false;
  bool open = false;
  bool pending = false;
};

struct LightSlot {
  ID3D11Buffer* lights = nullptr;
  ID3D11Buffer* tiles = nullptr;
  ID3D11Buffer* scene = nullptr;
  uint32_t lights_bytes = 0u;
  uint32_t tiles_bytes = 0u;
  uint32_t scene_bytes = 0u;
  uint32_t tile_count = 0u;
  bool compact_tiles = false;
  uint32_t light_stride = 0u;
  uint32_t tile_stride = 0u;
  SceneLayout layout;
  uint64_t frame_serial = 0u;
  bool pending = false;
};

// Cube GPU Timing: one sampled frame. A span is a contiguous block of light-view shadow draws with their cube re-issues.
struct GpuTimingSlot {
  ID3D11Query* disjoint = nullptr;
  ID3D11Query* frame_begin = nullptr;
  ID3D11Query* frame_end = nullptr;
  ID3D11Query* maintenance_begin = nullptr;
  ID3D11Query* maintenance_end = nullptr;
  ID3D11Query* lighting_begin = nullptr;
  ID3D11Query* lighting_end = nullptr;
  ID3D11Query* local_contact_begin = nullptr;
  ID3D11Query* local_contact_end = nullptr;
  std::array<ID3D11Query*, MAX_SHADOW_SPANS> span_begin = {};
  std::array<ID3D11Query*, MAX_SHADOW_SPANS> span_end = {};
  uint32_t span_count = 0u;
  // M6.8: the frame this sample covers; its result backfills that frame's hitch record.
  uint64_t frame_serial = 0u;
  bool span_overflow = false;
  bool maintenance_timed = false;
  bool lighting_timed = false;
  bool local_contact_timed = false;
  bool cube_frame = false;
  // M6.3: the Point Light Shadows flag this sample was opened under; a toggle discards the straddling samples.
  bool cube_apply = false;
  bool open = false;
  bool pending = false;
};

struct GpuTimingSeries {
  uint32_t samples = 0u;
  float frame_ms_ema = 0.f;
  float frame_ms_peak = 0.f;
  float shadow_ms_ema = 0.f;
  float shadow_ms_peak = 0.f;
  float maintenance_ms_ema = 0.f;
  float maintenance_ms_peak = 0.f;
  float lighting_ms_ema = 0.f;
  float local_contact_ms_ema = 0.f;
  uint32_t lighting_samples = 0u;
};

struct GpuTimingStats {
  GpuTimingSeries cube_off;
  GpuTimingSeries cube_on;
  uint32_t busy_frames = 0u;
  uint32_t disjoint_frames = 0u;
  uint32_t span_overflow_frames = 0u;
};

struct GpuTimingPublishedState {
  std::shared_mutex mutex;
  bool enabled = false;
  GpuTimingStats stats;
  uint64_t version = 0u;
};

inline constexpr uint32_t CUBE_HITCH_LOG_COUNT = 8u;
inline constexpr uint32_t CUBE_HITCH_WARMUP_FRAMES = 8u;
inline constexpr uint32_t CUBE_HITCH_STATIC_REFILL_MIN_DRAWS = 32u;
inline constexpr uint64_t CUBE_HITCH_STATIC_REFILL_MIN_TRIS = 100000u;
inline constexpr float CUBE_HITCH_ADDON_SHARE_MIN = 0.25f;
inline constexpr float CUBE_HITCH_ADDON_FLOOR_MS = 0.50f;
inline constexpr float CUBE_HITCH_SLV_MS_PER_TRI = 0.8e-6f;
inline constexpr float CUBE_HITCH_GBUF_MS_PER_TRI = 1.2e-6f;
inline constexpr float CUBE_HITCH_MS_PER_SLOT_DRAW = 0.006f;
inline constexpr float CUBE_HITCH_MS_PER_STATIC_CLEAR = 0.01f;

enum CubeHitchReason : uint32_t {
  HITCH_REASON_NONE = 0u,
  HITCH_REASON_REBUILD = 1u << 0u,
  HITCH_REASON_PROMOTED_PURGE = 1u << 1u,
  HITCH_REASON_EVICTION = 1u << 2u,
  HITCH_REASON_SOFT_REFRESH = 1u << 3u,
  HITCH_REASON_STATIC_REFILL = 1u << 4u,
  HITCH_REASON_SWEEP = 1u << 5u,
  HITCH_REASON_PRUNE = 1u << 6u,
  HITCH_REASON_GAME_OR_EXT = 1u << 7u,
};

struct CubeHitchRecord {
  uint64_t frame_serial = 0u;
  float wall_ms = 0.f;
  float present_cpu_ms = 0.f;
  float draw_cpu_ms = 0.f;
  float rebuild_ms = 0.f;
  float map_walk_ms = 0.f;
  uint32_t evictions = 0u;
  uint32_t assignment_changes = 0u;
  uint32_t soft_refreshes = 0u;
  uint32_t static_slot_draws = 0u;
  uint64_t static_light_view_tris = 0u;
  uint64_t gbuffer_static_tris = 0u;
  uint64_t dynamic_slot_tris = 0u;
  uint32_t deferred = 0u;
  uint32_t static_clears = 0u;
  uint32_t dynamic_clears = 0u;
  bool sweep_ran = false;
  bool prune_ran = false;
  bool rebuilt = false;
  bool promoted_purge = false;
  bool gpu_valid = false;
  float gpu_frame_ms = 0.f;
  float gpu_span_ms = 0.f;
  float gpu_maint_ms = 0.f;
  uint32_t reason_mask = HITCH_REASON_NONE;
};

struct CubeHitchFrameScratch {
  double rebuild_ms = 0.0;
  double map_walk_ms = 0.0;
  uint32_t evictions = 0u;
  uint32_t assignment_changes = 0u;
  uint32_t soft_refreshes = 0u;
  uint32_t static_clears = 0u;
  uint32_t dynamic_clears = 0u;
  bool rebuilt = false;
  bool promoted_purge = false;
  bool sweep_ran = false;
  bool prune_ran = false;
};

struct CubeHitchLog {
  std::array<CubeHitchRecord, CUBE_HITCH_LOG_COUNT> records = {};
  uint32_t count = 0u;
  uint64_t frames_observed = 0u;
  uint32_t warmup_remaining = CUBE_HITCH_WARMUP_FRAMES;
  float wall_ms_ema = 0.f;
  uint32_t wall_samples = 0u;
  std::chrono::steady_clock::time_point last_present_end = {};
  bool last_present_valid = false;
  bool publish_pending = false;
};

inline uint32_t ClassifyCubeHitchReason(const CubeHitchRecord& hitch, float baseline_wall_ms, float shadow_ema_ms,
                                        float maintenance_ema_ms) {
  uint32_t reason = HITCH_REASON_NONE;
  if (hitch.rebuilt) {
    reason |= HITCH_REASON_REBUILD;
  }
  if (hitch.promoted_purge) {
    reason |= HITCH_REASON_PROMOTED_PURGE;
  }
  if (hitch.evictions > 0u || hitch.assignment_changes > 0u) {
    reason |= HITCH_REASON_EVICTION;
  }
  if (hitch.soft_refreshes > 0u) {
    reason |= HITCH_REASON_SOFT_REFRESH;
  }
  if (hitch.deferred > 0u || hitch.static_slot_draws >= CUBE_HITCH_STATIC_REFILL_MIN_DRAWS
      || (hitch.static_light_view_tris + hitch.gbuffer_static_tris) >= CUBE_HITCH_STATIC_REFILL_MIN_TRIS) {
    reason |= HITCH_REASON_STATIC_REFILL;
  }
  if (hitch.sweep_ran) {
    reason |= HITCH_REASON_SWEEP;
  }
  if (hitch.prune_ran) {
    reason |= HITCH_REASON_PRUNE;
  }
  if (reason == HITCH_REASON_NONE) return HITCH_REASON_GAME_OR_EXT;
  const float excess_ms = (baseline_wall_ms > 0.f ? std::max(0.f, hitch.wall_ms - baseline_wall_ms) : 0.f);
  const float addon_cpu_ms = hitch.present_cpu_ms + hitch.draw_cpu_ms;
  float addon_gpu_ms = 0.f;
  if (hitch.gpu_valid) {
    if (hitch.gpu_frame_ms > 0.f
        && (hitch.wall_ms - hitch.gpu_frame_ms) > excess_ms * (1.f - CUBE_HITCH_ADDON_SHARE_MIN)) {
      addon_gpu_ms = 0.f;
    } else {
      addon_gpu_ms = std::max(0.f, hitch.gpu_span_ms - shadow_ema_ms)
                     + std::max(0.f, hitch.gpu_maint_ms - maintenance_ema_ms)
                     + static_cast<float>(hitch.gbuffer_static_tris) * CUBE_HITCH_GBUF_MS_PER_TRI
                     + static_cast<float>(hitch.static_slot_draws) * CUBE_HITCH_MS_PER_SLOT_DRAW;
    }
  } else {
    addon_gpu_ms = static_cast<float>(hitch.static_light_view_tris) * CUBE_HITCH_SLV_MS_PER_TRI
                   + static_cast<float>(hitch.gbuffer_static_tris) * CUBE_HITCH_GBUF_MS_PER_TRI
                   + static_cast<float>(hitch.static_slot_draws) * CUBE_HITCH_MS_PER_SLOT_DRAW
                   + static_cast<float>(hitch.static_clears) * CUBE_HITCH_MS_PER_STATIC_CLEAR;
  }
  const float threshold_ms = std::max(CUBE_HITCH_ADDON_FLOOR_MS, excess_ms * CUBE_HITCH_ADDON_SHARE_MIN);
  if (addon_cpu_ms + addon_gpu_ms < threshold_ms) return HITCH_REASON_GAME_OR_EXT;
  return reason;
}

struct RenderState {
  uint64_t frame_serial = 0u;
  bool diagnostics = false;
  FrameStats frame;
  std::unordered_map<uint64_t, uint32_t> mesh_group_masks;
  std::array<TimingSlot, TIMING_SLOT_COUNT> timing_slots = {};
  uint32_t timing_slot = 0u;
  bool timing_created = false;
  bool timing_failed = false;
  bool run_open = false;
  uint32_t run_group = 0u;
  std::array<LightSlot, LIGHT_SLOT_COUNT> light_slots = {};
  bool lights_captured_this_frame = false;
  uint64_t light_readback_busy = 0u;
  // M5.9a: TileBitmaskCS and its 512-byte typed uint bitmask (see EnsureTileBitmaskResources).
  ID3D11ComputeShader* tile_bitmask_shader = nullptr;
  ID3D11Buffer* tile_bitmask_buffer = nullptr;
  ID3D11UnorderedAccessView* tile_bitmask_uav = nullptr;
  bool tile_bitmask_attempted = false;
  bool tile_bitmask_failed = false;
  std::vector<std::array<float, 3>> previous_light_positions;
  LightStats lights;
  TimingStats timing;
  std::array<GpuTimingSlot, GPU_TIMING_SLOT_COUNT> gpu_timing_slots = {};
  uint32_t gpu_timing_slot = 0u;
  bool gpu_timing_created = false;
  bool gpu_timing_failed = false;
  bool span_open = false;
  bool lighting_timing_open = false;
  bool local_contact_timing_open = false;
  GpuTimingStats gpu_timing;
  // M6.3: the Point Light Shadows flag the last present observed, so a toggle resets Cube on and publishes at once.
  bool gpu_timing_cube_apply_initialized = false;
  bool gpu_timing_last_cube_apply = false;
  // M5.10 P6: set while the published snapshot holds data, so turning the panel off clears it once instead of every frame.
  bool published_diag_active = false;
  bool published_gpu_timing_enabled = false;
  CubeHitchLog hitch_log;
  CubeHitchFrameScratch hitch_frame;
};

inline RenderState g_render;
inline GpuTimingPublishedState g_gpu_timing_published;

static_assert(MAX_CUBE_LIGHTS == 64u && CUBE_PREVIEW_TILE == 256u,
              "CUBE_SHADER_SOURCE and FALCOM_CUBE_MAX_LIGHTS hard-code 64 light records and 256-texel preview tiles");

// b0 of both cube shaders: per light (xyz position, radius = far plane; w = 0: inactive) and (A, B, near, unused); preview
// (slot, resolution, Local Light Budget, highest active slot + 1: the lighting shaders search slots below it); clearance
// (Light Clearance, its square, match distance squared, character dynamic shadow mode: < 0 skips the dynamic layer for
// characters, > 0 is the dynamic-only self-clearance floor in world units, 0 is the full dynamic self-shadow); fade (M5.5:
// each slot's shadow fade-in, read only by the lighting shaders). M2 binds the same buffer at
// LIGHTING_CUBE_LIGHTS_REGISTER;
// extended_point_shadows.hlsli mirrors it as FalcomCubeShadowLights, and its FalcomCubeFaceCoordinates mirrors
// FaceCoordinates below.
// b1 of the fan-out shader is g_cube.slot_list_constants (CubeSlotListConstants), rewritten when a re-issued draw's slot
// mask changes: the number of slots the draw renders into and those slots in ascending order; pass p reads list entries
// p * CUBE_FANOUT_PASS_SLOTS onward.
struct CubeLightConstants {
  std::array<std::array<float, 4>, MAX_CUBE_LIGHTS> position_radius = {};
  std::array<std::array<float, 4>, MAX_CUBE_LIGHTS> depth = {};
  std::array<uint32_t, 4> preview = {};
  std::array<float, 4> clearance = {};
  std::array<float, MAX_CUBE_LIGHTS> fade = {};
};
static_assert(sizeof(CubeLightConstants) == 2336u, "CubeLightConstants mirrors cbuffer CubeLights");

struct CubeSlotListConstants {
  // x = listed slot count.
  std::array<uint32_t, 4> count = {};
  std::array<uint32_t, MAX_CUBE_LIGHTS> slots = {};
};
static_assert(sizeof(CubeSlotListConstants) == 272u, "CubeSlotListConstants mirrors cbuffer CubeSlotList");

inline constexpr const char CUBE_SHADER_SOURCE[] = R"hlsl(
cbuffer CubeLights : register(b0)
{
  float4 g_light_position_radius[64];
  float4 g_light_depth[64];
  uint4 g_preview;
  float4 g_clearance;
  float4 g_light_fade[16];
};

cbuffer CubeSlotList : register(b1)
{
  uint4 g_slot_count;     // x = listed slots
  uint4 g_slot_list[16];  // list entry n is g_slot_list[n >> 2][n & 3]
};

// M5.12: cb_scene slice for CubeFanoutCameraGS only (CubeFanoutGS does not bind or depend on b2).
cbuffer CubeCameraScene : register(b2)
{
  float4x4 g_view_proj_inv : packoffset(c20);
};

struct FanoutInput
{
  float4 position : SV_Position;
};

struct FanoutOutput
{
  float4 position : SV_Position;
  uint slice : SV_RenderTargetArrayIndex;
};

// D3D cube-map face addressing of a direction from the light: (sc, tc, ma) for faces +X, -X, +Y, -Y, +Z, -Z.
float3 FaceCoordinates(float3 direction, uint face)
{
  switch (face)
  {
    case 0u: return float3(-direction.z, -direction.y, direction.x);
    case 1u: return float3(direction.z, -direction.y, -direction.x);
    case 2u: return float3(direction.x, direction.z, direction.y);
    case 3u: return float3(direction.x, -direction.z, -direction.y);
    case 4u: return float3(direction.x, -direction.y, direction.z);
    default: return float3(-direction.x, -direction.y, -direction.z);
  }
}

// Shared triangle-vs-cube-slot culling and 6-face emission of CubeFanoutGS and CubeFanoutCameraGS: world_pos are the
// triangle's world-space corners, slot and light the cube slot's light record. Light Clearance is depth.z (the hardware
// near plane): a triangle whose AABB lies wholly inside [-depth.z, depth.z]^3 is behind every cube face's near plane.
void EmitWorldTriangleToSlot(float3 world_pos[3], uint slot, float4 light, inout TriangleStream<FanoutOutput> stream)
{
  float3 direction[3];
  [unroll]
  for (uint corner = 0u; corner < 3u; ++corner)
  {
    direction[corner] = world_pos[corner] - light.xyz;
  }
  const float radius_squared = light.w * light.w;
  const float3 box_min = min(direction[0], min(direction[1], direction[2]));
  const float3 box_max = max(direction[0], max(direction[1], direction[2]));
  const float3 closest = clamp(float3(0.0, 0.0, 0.0), box_min, box_max);
  if (dot(closest, closest) > radius_squared)
  {
    return;
  }
  const float3 normal = cross(direction[1] - direction[0], direction[2] - direction[0]);
  const float plane_distance = dot(normal, direction[0]);
  if (plane_distance * plane_distance > radius_squared * dot(normal, normal))
  {
    return;
  }
  const float4 depth = g_light_depth[slot];
  if (all(box_min >= -depth.z) && all(box_max <= depth.z))
  {
    return;
  }
  [unroll]
  for (uint face = 0u; face < 6u; ++face)
  {
    const float face_w_max = (face == 0u ? box_max.x :
                              face == 1u ? -box_min.x :
                              face == 2u ? box_max.y :
                              face == 3u ? -box_min.y :
                              face == 4u ? box_max.z : -box_min.z);
    if (face_w_max <= depth.z)
    {
      continue;
    }
    const float2 face_u = (face < 2u ? float2(box_min.z, box_max.z) : float2(box_min.x, box_max.x));
    const float2 face_v = ((face == 2u || face == 3u) ? float2(box_min.z, box_max.z) : float2(box_min.y, box_max.y));
    if (face_u.x > face_w_max || face_u.y < -face_w_max || face_v.x > face_w_max || face_v.y < -face_w_max)
    {
      continue;
    }
    float4 clip[3];
    [unroll]
    for (uint clip_corner = 0u; clip_corner < 3u; ++clip_corner)
    {
      const float3 face_coordinates = FaceCoordinates(direction[clip_corner], face);
      clip[clip_corner] = float4(face_coordinates.x, -face_coordinates.y, depth.x * face_coordinates.z + depth.y, face_coordinates.z);
    }
    const float3 x = float3(clip[0].x, clip[1].x, clip[2].x);
    const float3 y = float3(clip[0].y, clip[1].y, clip[2].y);
    const float3 w = float3(clip[0].w, clip[1].w, clip[2].w);
    if (all(x > w) || all(x < -w) || all(y > w) || all(y < -w) || all(w <= depth.z))
    {
      continue;
    }
    [unroll]
    for (uint output_corner = 0u; output_corner < 3u; ++output_corner)
    {
      FanoutOutput output;
      output.position = clip[output_corner];
      output.slice = slot * 6u + face;
      stream.Append(output);
    }
    stream.RestartStrip();
  }
}

// One pass per 32 listed slots: CUBE_LIST_BASE is the pass's first list entry and CUBE_INSTANCE_COUNT (1, 2, 4, 8, 16 or 32)
// its GS instance count; instances past the end of the list do nothing.
[instance(CUBE_INSTANCE_COUNT)]
[maxvertexcount(18)]
void CubeFanoutGS(triangle FanoutInput input[3], uint instance : SV_GSInstanceID, inout TriangleStream<FanoutOutput> stream)
{
  const uint entry = CUBE_LIST_BASE + instance;
  if (entry >= g_slot_count.x)
  {
    return;
  }
  const uint slot = g_slot_list[entry >> 2u][entry & 3u];
  const float4 light = g_light_position_radius[slot];
  if (light.w <= 0.0)
  {
    return;
  }
  float3 world_pos[3];
  [unroll]
  for (uint corner = 0u; corner < 3u; ++corner)
  {
    if (abs(input[corner].position.w) <= 1e-4)
    {
      return;
    }
    world_pos[corner] = input[corner].position.xyz / input[corner].position.w;
  }
  EmitWorldTriangleToSlot(world_pos, slot, light, stream);
}

// M5.12: G-buffer opaque rigid static capture. Game VS outputs homogeneous clip space
// SV_Position = mul(float4(worldPos, 1.0), viewProj_g). Unprojecting homogeneously with
// mul(clipPos, g_view_proj_inv) recovers float4(worldPos, 1.0) directly without dividing
// by clipPos.w, so large walls/floors straddling the camera near plane (clipPos.w <= 1e-4)
// remain exact while degenerate/culled (0,0,0,0) vertices fail abs(worldH.w) <= 1e-4 cleanly.
[instance(CUBE_INSTANCE_COUNT)]
[maxvertexcount(18)]
void CubeFanoutCameraGS(triangle FanoutInput input[3], uint instance : SV_GSInstanceID,
                        inout TriangleStream<FanoutOutput> stream)
{
  const uint entry = CUBE_LIST_BASE + instance;
  if (entry >= g_slot_count.x)
  {
    return;
  }
  const uint slot = g_slot_list[entry >> 2u][entry & 3u];
  const float4 light = g_light_position_radius[slot];
  if (light.w <= 0.0)
  {
    return;
  }
  // Unconditionally initialized: fxc X4580 otherwise rejects the early returns above the shared emit call.
  float3 world_pos[3] = {float3(0.0, 0.0, 0.0), float3(0.0, 0.0, 0.0), float3(0.0, 0.0, 0.0)};
  [unroll]
  for (uint corner = 0u; corner < 3u; ++corner)
  {
    const float4 clip_pos = input[corner].position;
    if (!all(isfinite(clip_pos)))
    {
      return;
    }
    const float4 world_h = mul(clip_pos, g_view_proj_inv);
    if (!all(isfinite(world_h)) || abs(world_h.w) <= 1e-4)
    {
      return;
    }
    world_pos[corner] = world_h.xyz / world_h.w;
  }
  EmitWorldTriangleToSlot(world_pos, slot, light, stream);
}

Texture2DArray<float> g_cube_depth : register(t0);
RWTexture2D<unorm float4> g_preview_target : register(u0);

[numthreads(8, 8, 1)]
void CubePreviewCS(uint3 thread_id : SV_DispatchThreadID)
{
  const uint tile_size = 256u;
  if (thread_id.x >= tile_size * 3u || thread_id.y >= tile_size * 2u)
  {
    return;
  }
  const uint face = (thread_id.y / tile_size) * 3u + thread_id.x / tile_size;
  const uint2 tile_texel = thread_id.xy % tile_size;
  const uint slot = min(g_preview.x, 63u);
  const float4 light = g_light_position_radius[slot];
  float3 color = float3(0.25, 0.0, 0.0);
  if (light.w > 0.0)
  {
    const uint2 cube_texel = (tile_texel * g_preview.y) / tile_size;
    const uint static_slice = slot * 6u + face;
    const uint dynamic_slice = static_slice + g_preview.z * 6u;
    const float depth = min(g_cube_depth.Load(int4(cube_texel, static_slice, 0)),
                            g_cube_depth.Load(int4(cube_texel, dynamic_slice, 0)));
    color = float3(0.02, 0.03, 0.10);
    if (depth < 1.0)
    {
      const float distance = g_light_depth[slot].y / (depth - g_light_depth[slot].x);
      const float brightness = 1.0 - 0.85 * saturate(distance / light.w);
      color = float3(brightness, brightness, brightness);
    }
  }
  if (tile_texel.x == 0u || tile_texel.y == 0u)
  {
    color = float3(0.9, 0.8, 0.1);
  }
  g_preview_target[thread_id.xy] = float4(color, 1.0);
}

// M5.11a: one table entry per t11 record: 0 = table not populated/OOB, -1 = no cube slot, 1..64 = slot + 1.
// The lighting and contact_local shaders read it at t43 and fall back to the position scan on 0.
struct CubeLightRecord
{
  float3 pos;
  float radius;
  float4 tail[6];
};

StructuredBuffer<CubeLightRecord> g_record_lights : register(t1);
RWBuffer<int> g_record_slot : register(u1);

[numthreads(64, 1, 1)]
void CubeRecordSlotCS(uint3 dispatch_id : SV_DispatchThreadID)
{
  const uint idx = dispatch_id.x;
  if (idx >= 4096u)
  {
    return;
  }
  uint record_count = 0u;
  uint record_stride = 0u;
  g_record_lights.GetDimensions(record_count, record_stride);
  if (idx >= record_count)
  {
    g_record_slot[idx] = 0;
    return;
  }
  const float3 lamp_pos = g_record_lights[idx].pos;
  const uint slot_count = min(g_preview.w, 64u);
  int encoded = -1;
  [loop]
  for (uint slot = 0u; slot < slot_count; ++slot)
  {
    const float4 light = g_light_position_radius[slot];
    const float3 offset = light.xyz - lamp_pos;
    if (light.w > 0.0 && dot(offset, offset) <= g_clearance.z)
    {
      encoded = (int)slot + 1;
      break;
    }
  }
  g_record_slot[idx] = encoded;
}
)hlsl";

// M5.12: per-draw static capture cache entry: the slots CUBE_LAYER_STATIC already holds this draw's geometry in, the
// frame it was last issued (for bounded pruning), and the rigid mesh key to refresh the dynamic-pass dedup map on a hit.
struct StaticCaptureEntry {
  uint64_t captured_mask = 0u;
  uint64_t last_seen_frame = 0u;
  uint64_t mesh_key = 0u;
  bool gbuffer = false;
};

struct CubeSlot {
  bool active = false;
  int32_t record_index = -1;
  std::array<float, 3> position = {};
  float radius = 0.f;
  float near_distance = 0.f;
  float distance = 0.f;
  uint64_t assigned_frame = 0u;
  uint32_t missed_readbacks = 0u;
  // Set when the slot followed its light to a new position (M5.4).
  bool moving = false;
  bool clear_pending = false;
  // M5.5: shadow fade-in [0, 1]; a follow to a moving light keeps it.
  float fade = 0.f;
  // M5.12: static draws (light-view static or G-buffer static) issued into this slot since it was assigned, moved or cleared.
  uint32_t static_draws_captured = 0u;
  bool static_capture_pose_valid = false;
  std::array<float, 3> static_capture_cam_pos = {};
  uint8_t static_capture_frustum_state = 0u;  // 0 outside, 1 intersecting, 2 inside
  bool static_capture_inside_radius = false;
  uint64_t last_refresh_frame = 0u;
  bool gbuffer_refresh_pending = false;
  uint32_t visible_readbacks = 0u;
};

// A depth view the game renders light-view draws into. array_size is the texture's: 1 = single (static) map, more = array
// slice (static or dynamic, see the classification in ObserveDraw). history bit n is set when the view was drawn n frames ago.
struct CubeTarget {
  uint64_t view = 0u;
  uint64_t resource = 0u;
  uint32_t width = 0u;
  uint32_t height = 0u;
  uint32_t first_slice = 0u;
  uint32_t array_size = 1u;
  bool ever_skinned = false;
  uint32_t frame_draws = 0u;
  uint32_t drawn_frames = 0u;
  uint32_t last_draws = 0u;
  uint64_t last_drawn_frame = 0u;
  uint64_t history = 0u;
};

struct CubeFrameStats {
  uint32_t light_view_draws = 0u;
  uint32_t static_reissued = 0u;
  uint32_t static_settled = 0u;
  uint32_t dynamic_reissued = 0u;
  uint32_t dynamic_deduplicated = 0u;
  // Rigid direct draws skipped because every visible slot already captured that mesh from a static target.
  uint32_t dynamic_static_deduplicated = 0u;
  // Re-issued draws that also ran fan-out pass 1 (draws into more than CUBE_FANOUT_PASS_SLOTS slots).
  uint32_t upper_pass_reissued = 0u;
  uint64_t dynamic_source_view = 0u;
  uint64_t dynamic_source_resource = 0u;
  uint32_t static_cache_hits = 0u;        // static draws fully satisfied by static_captured_slots
  uint32_t static_budget_deferred = 0u;   // static draws with slots deferred to a later frame by per-frame budget
  uint32_t static_cache_overflow = 0u;    // draws hitting hard cap on static_captured_slots before OnPresent prune
  uint32_t static_slot_draws_used = 0u;   // total popcount(issued_mask) static fan-out units this frame
  uint64_t static_slot_tris_used = 0u;    // total static triangles * slots this frame
  uint64_t static_light_view_slot_tris = 0u;
  uint64_t gbuffer_static_slot_tris = 0u;
  uint64_t dynamic_slot_tris = 0u;
  uint32_t gbuffer_static_reissued = 0u;  // G-buffer draws captured into static layer
  uint32_t gbuffer_static_cache_hits = 0u;
  uint32_t gbuffer_static_skipped_dynamic_x3 = 0u;
  uint32_t gbuffer_static_skipped_depth_blend = 0u;
  uint32_t gbuffer_static_skipped_no_scene_cb = 0u;
  uint32_t dynamic_updated_slots = 0u;    // popcount(g_cube.dynamic_update_mask) for this frame
  uint32_t dynamic_deferred_slots = 0u;   // popcount(visible_slot_mask & ~dynamic_update_mask)
  uint32_t untracked_targets = 0u;
  uint32_t skipped_incompatible_vs = 0u;
  uint32_t skipped_alpha_tested = 0u;
  uint32_t skipped_no_lights = 0u;
  uint32_t skipped_multi_draw_indirect = 0u;
  uint32_t skipped_topology = 0u;
  uint32_t skipped_game_geometry_shader = 0u;
  uint32_t skipped_tessellation = 0u;
  uint32_t skipped_stream_output = 0u;
  uint32_t skipped_class_instances = 0u;
  uint32_t skipped_nonrigid_static_target = 0u;
  uint32_t skipped_mask_upload = 0u;
  uint32_t lighting_binds = 0u;
  double cpu_ms = 0.0;
};

struct CubeTimingStats {
  uint32_t cpu_samples = 0u;
  float cpu_ms_ema = 0.f;
};

// Cube Resolution (texels), Local Light Budget (slots) and Light Clearance (world units) of one cube build.
struct CubeSettings {
  uint32_t resolution = 0u;
  uint32_t light_budget = 0u;
  float light_clearance = 0.f;
  bool operator==(const CubeSettings&) const = default;
};

// Render-thread state (immediate-context draw hooks and present only), like g_render.
struct CubeState {
  bool created = false;
  bool create_failed = false;
  // Settings the resources were built with; also recorded after a failed build, so it is retried only after a change.
  CubeSettings applied;
  // A changed setting and the presents it has held for.
  CubeSettings pending;
  uint32_t pending_frames = 0u;
  std::string status = "off";
  ID3D11DeviceContext1* context1 = nullptr;
  // Fan-out variants (CUBE_FANOUT_VARIANT_COUNT); only those a draw can select under the applied budget are created.
  std::array<ID3D11GeometryShader*, CUBE_FANOUT_VARIANT_COUNT> fanout_shaders = {};
  // M5.12: G-buffer camera fan-out variants (CUBE_FANOUT_INSTANCE_COUNTS.size()), CUBE_LIST_BASE = 0.
  std::array<ID3D11GeometryShader*, CUBE_FANOUT_INSTANCE_COUNTS.size()> camera_fanout_shaders = {};
  ID3D11ComputeShader* preview_shader = nullptr;
  // One merged depth array: CUBE_LAYER_STATIC holds the persistent static casters, CUBE_LAYER_DYNAMIC is cleared every
  // frame and holds the dynamic (array-target) casters; both are read as min(static, dynamic).
  ID3D11Texture2D* depth_texture = nullptr;
  std::array<ID3D11DepthStencilView*, CUBE_LAYER_COUNT> depth_views = {};
  // Six-slice views of the static layer: clearing one slot never touches another slot's faces.
  std::array<ID3D11DepthStencilView*, MAX_CUBE_LIGHTS> static_slot_views = {};
  // M5.12: six-slice views of the dynamic layer: only the slots updated this frame are cleared.
  std::array<ID3D11DepthStencilView*, MAX_CUBE_LIGHTS> dynamic_slot_views = {};
  ID3D11ShaderResourceView* depth_srv = nullptr;
  ID3D11Texture2D* preview_texture = nullptr;
  ID3D11UnorderedAccessView* preview_target = nullptr;
  ID3D11ShaderResourceView* preview_view = nullptr;
  // M5.9d: per-frame t11 record index -> cube slot table (CubeRecordSlotCS). Without it the shaders read a null Buffer<int>
  // (0) and fall back to the position scan in FalcomCubeSlotFade.
  ID3D11ComputeShader* record_slot_shader = nullptr;
  ID3D11Buffer* record_slot_buffer = nullptr;
  ID3D11UnorderedAccessView* record_slot_uav = nullptr;
  ID3D11ShaderResourceView* record_slot_srv = nullptr;
  bool record_slot_valid = false;
  ID3D11SamplerState* cmp_sampler = nullptr;
  ID3D11Buffer* light_constants = nullptr;
  ID3D11Buffer* slot_list_constants = nullptr;
  // The slot mask whose list slot_list_constants holds; 0 = nothing uploaded yet (a re-issued draw always has a non-zero mask).
  uint64_t uploaded_slot_mask = 0u;
  ID3D11Buffer* identity_shadow_constants = nullptr;
  std::array<ID3D11Buffer*, 16> unculled_indirect_args_ring = {};
  uint32_t unculled_indirect_args_next = 0u;
  ID3D11RasterizerState* rasterizer = nullptr;
  ID3D11DepthStencilState* depth_state = nullptr;
  std::array<CubeSlot, MAX_CUBE_LIGHTS> slots = {};
  uint32_t active_slots = 0u;
  // Bit n set when slots[n] is active: the mask of re-issued dynamic (array-target) draws.
  uint64_t active_slot_mask = 0u;
  // Subset of active_slot_mask that was seen in the latest readback: retained out-of-view slots keep their static faces but
  // receive no dynamic draws and no settled static refreshes (M5.10 P2).
  uint64_t visible_slot_mask = 0u;
  // M5.12: the previous readback's visible set; slots that left it get their dynamic faces cleared once.
  uint64_t prev_visible_slot_mask = 0u;
  // M5.12: slots whose dynamic faces are (re)drawn this frame (<= CUBE_DYNAMIC_MAX_SLOTS_PER_FRAME), and slots to clear
  // once at the next present (assigned, moved, evicted, released, clear_pending, or left the visible set).
  uint64_t dynamic_update_mask = 0u;
  uint64_t dynamic_clear_pending_mask = 0u;
  uint32_t dynamic_rr_cursor = 0u;
  bool slots_changed = false;
  uint32_t assignment_changes = 0u;
  uint32_t slot_clears = 0u;
  uint32_t evictions = 0u;
  uint32_t releases = 0u;
  uint32_t stale_releases = 0u;
  std::chrono::steady_clock::time_point rate_epoch_time = {};
  bool rate_epoch_initialized = false;
  uint32_t rate_epoch_slot_clears = 0u;
  uint32_t rate_epoch_evictions = 0u;
  uint32_t rate_epoch_static_slot_refreshes = 0u;
  uint32_t uploaded_preview_slot = 0u;
  uint32_t uploaded_char_dynamic_mode = UINT32_MAX;
  // M5.5: present time of the last fade-in step.
  std::chrono::steady_clock::time_point fade_time = {};
  // M5.5: selection lookahead (CUBE_LOOKAHEAD_*): the camera at the last velocity sample and the smoothed velocity.
  bool lookahead_camera_tracked = false;
  std::array<float, 3> lookahead_camera_position = {};
  std::chrono::steady_clock::time_point lookahead_camera_time = {};
  std::array<float, 3> lookahead_velocity = {};
  // Signed lookahead along the view axis of the last selection, in world units.
  float lookahead = 0.f;
  // M5.11 A2 / M5.12: rigid direct meshes seen on static light-view targets (mesh_key -> slots already captured from
  // CUBE_LAYER_STATIC), double-buffered every CUBE_CADENCE_FRAMES presents so settled static targets stay deduplicated on
  // the dynamic pass without unbounded growth.
  std::unordered_map<uint64_t, uint64_t> static_mesh_current;
  std::unordered_map<uint64_t, uint64_t> static_mesh_previous;
  uint64_t static_mesh_epoch_frame = 0u;
  // M5.12 Issue 1: geometry-only keys of moving rigid props drawn on the dynamic x3 pass, double-buffered every 8 frames so a
  // moving prop stays excluded from the G-buffer static capture while one that disappears ages out quickly.
  std::unordered_map<uint64_t, uint8_t> dynamic_rigid_geom_current;
  std::unordered_map<uint64_t, uint8_t> dynamic_rigid_geom_previous;
  uint64_t dynamic_rigid_geom_epoch_frame = 0u;
  // M5.12: per-draw static capture cache, the same-frame direct-draw occurrence counter, the static budget's slot priority
  // table, and the per-slot G-buffer static refresh state.
  std::unordered_map<uint64_t, StaticCaptureEntry> static_captured_slots;
  std::unordered_map<uint64_t, uint32_t> frame_draw_occurrence;
  std::array<uint32_t, MAX_CUBE_LIGHTS> static_slot_priority = {};
  uint32_t static_slot_priority_count = 0u;
  uint32_t static_slot_refreshes = 0u;
  size_t static_capture_sweep_bucket = 0u;
  std::vector<CubeTarget> targets;
  CubeFrameStats frame;
  CubeTimingStats timing;
  // From OnLightingDraw to OnLightingDrawn: the game's pixel-stage bindings the cube shadows replaced (held references).
  bool lighting_bound = false;
  ID3D11ShaderResourceView* lighting_saved_view = nullptr;
  ID3D11ShaderResourceView* lighting_saved_record_slot_view = nullptr;
  ID3D11SamplerState* lighting_saved_cmp_sampler = nullptr;
  ID3D11Buffer* lighting_saved_constants = nullptr;
  UINT lighting_saved_first_constant = 0u;
  UINT lighting_saved_constant_count = 0u;
};

inline CubeState g_cube;

struct CubeSnapshot {
  bool enabled = false;
  std::string status;
  CubeSettings settings;
  CubeFrameStats frame;
  CubeTimingStats timing;
  std::array<CubeSlot, MAX_CUBE_LIGHTS> slots = {};
  uint32_t active_slots = 0u;
  uint32_t assignment_changes = 0u;
  uint32_t slot_clears = 0u;
  uint32_t evictions = 0u;
  float slot_clears_per_sec = 0.f;
  float evictions_per_sec = 0.f;
  uint32_t releases = 0u;
  uint32_t stale_releases = 0u;
  std::vector<CubeTarget> targets;
  uint64_t preview_view = 0u;
  uint32_t preview_slot = 0u;
  float lookahead = 0.f;
  size_t static_cache_entries = 0u;
  uint32_t static_slot_refreshes = 0u;
  float static_slot_refreshes_per_sec = 0.f;
  std::array<CubeHitchRecord, CUBE_HITCH_LOG_COUNT> hitches = {};
  uint32_t hitch_count = 0u;
  uint64_t hitch_frames_observed = 0u;
};

struct CubePublishedState {
  std::shared_mutex mutex;
  CubeSnapshot snapshot;
  uint64_t version = 0u;
};

inline CubePublishedState g_cube_published;

// Releases every cube resource and clears the M1 state. The published snapshot (and its preview view handle) is cleared
// first, so the overlay never draws a released view.
inline void ReleaseCubeResources() {
  {
    std::unique_lock lock(g_cube_published.mutex);
    g_cube_published.snapshot = CubeSnapshot{};
    g_cube_published.version += 1u;
  }
  const auto release = [](IUnknown* object) {
    if (object != nullptr) {
      object->Release();
    }
  };
  release(g_cube.context1);
  for (auto* fanout_shader : g_cube.fanout_shaders) {
    release(fanout_shader);
  }
  for (auto* camera_fanout_shader : g_cube.camera_fanout_shaders) {
    release(camera_fanout_shader);
  }
  release(g_cube.preview_shader);
  for (auto* depth_view : g_cube.depth_views) {
    release(depth_view);
  }
  release(g_cube.depth_texture);
  for (auto* slot_view : g_cube.static_slot_views) {
    release(slot_view);
  }
  for (auto* slot_view : g_cube.dynamic_slot_views) {
    release(slot_view);
  }
  release(g_cube.depth_srv);
  release(g_cube.preview_view);
  release(g_cube.preview_target);
  release(g_cube.preview_texture);
  release(g_cube.record_slot_shader);
  release(g_cube.record_slot_srv);
  release(g_cube.record_slot_uav);
  release(g_cube.record_slot_buffer);
  release(g_cube.cmp_sampler);
  release(g_cube.light_constants);
  release(g_cube.slot_list_constants);
  release(g_cube.identity_shadow_constants);
  for (auto*& args_buf : g_cube.unculled_indirect_args_ring) {
    release(args_buf);
    args_buf = nullptr;
  }
  g_cube.unculled_indirect_args_next = 0u;
  release(g_cube.rasterizer);
  release(g_cube.depth_state);
  release(g_cube.lighting_saved_view);
  release(g_cube.lighting_saved_record_slot_view);
  release(g_cube.lighting_saved_cmp_sampler);
  release(g_cube.lighting_saved_constants);
  g_cube = CubeState{};
}

// Adds the time spent in a diagnostics draw hook to the frame's CPU overhead.
struct HookTimer {
  std::chrono::steady_clock::time_point start = std::chrono::steady_clock::now();
  ~HookTimer() {
    g_render.frame.hook_cpu_ms += std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
  }
};

// Closes the open shadow-candidate run: the next draw is not part of it, or the frame ends.
inline void EndRun(ID3D11DeviceContext* context) {
  if (!g_render.run_open) return;
  g_render.run_open = false;
  auto& slot = g_render.timing_slots[g_render.timing_slot];
  const uint32_t run = slot.run_count - 1u;
  context->End(slot.run_statistics[run]);
  context->End(slot.run_end[run]);
}

// Releases every query, staging buffer, probe shader and cube resource and clears the render-thread state.
inline void ReleaseResources() {
  ReleaseCubeResources();
  {
    std::unique_lock lock(g_gpu_timing_published.mutex);
    g_gpu_timing_published.enabled = false;
    g_gpu_timing_published.stats = GpuTimingStats{};
    g_gpu_timing_published.version += 1u;
  }
  const auto release = [](IUnknown* object) {
    if (object != nullptr) {
      object->Release();
    }
  };
  for (auto& slot : g_render.timing_slots) {
    release(slot.disjoint);
    release(slot.frame_begin);
    release(slot.frame_end);
    for (uint32_t run = 0u; run < MAX_RUNS; ++run) {
      release(slot.run_begin[run]);
      release(slot.run_end[run]);
      release(slot.run_statistics[run]);
    }
  }
  for (auto& slot : g_render.gpu_timing_slots) {
    release(slot.disjoint);
    release(slot.frame_begin);
    release(slot.frame_end);
    release(slot.maintenance_begin);
    release(slot.maintenance_end);
    release(slot.lighting_begin);
    release(slot.lighting_end);
    release(slot.local_contact_begin);
    release(slot.local_contact_end);
    for (uint32_t span = 0u; span < MAX_SHADOW_SPANS; ++span) {
      release(slot.span_begin[span]);
      release(slot.span_end[span]);
    }
  }
  for (auto& slot : g_render.light_slots) {
    release(slot.lights);
    release(slot.tiles);
    release(slot.scene);
  }
  release(g_render.tile_bitmask_uav);
  release(g_render.tile_bitmask_buffer);
  release(g_render.tile_bitmask_shader);
  g_render = RenderState{};
  std::vector<ID3D11GeometryShader*> probe_shaders;
  {
    std::unique_lock lock(g_shaders.mutex);
    probe_shaders.swap(g_shaders.retired_probe_shaders);
    for (auto& [pipeline, vertex] : g_shaders.vertex) {
      if (vertex.probe_shader != nullptr) {
        probe_shaders.push_back(vertex.probe_shader);
      }
      vertex.probe_shader = nullptr;
      vertex.probe_create_result = S_OK;
      vertex.probe_create_attempted = false;
    }
  }
  for (auto* shader : probe_shaders) {
    shader->Release();
  }
}

// M5.12 Issue 1: Kai's G-buffer flag word is o1.z (Sora's is o1.w, read by dxbc::GBufferFlagLiteral): exactly one mov of a
// 32-bit immediate into o1.z, -1 otherwise. Bit 8 (0x100) marks a forward-lit character.
inline int32_t KaiGBufferFlagLiteral(const uint8_t* data, size_t size) {
  namespace dxbc = falcom_world::dxbc;
  dxbc::internal::Span program;
  if (!dxbc::internal::ProgramChunk(data, size, &program)) return -1;
  const dxbc::Program decoded = dxbc::Decode(program);
  if (!decoded.valid) return -1;
  const dxbc::Instruction* writer = nullptr;
  size_t writers = 0u;
  for (const dxbc::Instruction& instruction : decoded.instructions) {
    if (instruction.declaration || instruction.operands.empty()) continue;
    const dxbc::Operand& dst = instruction.operands[0];
    // Output o1, write-mask mode ((token >> 2) & 3 == 0), .z lane bit (mask bit 2 = 4u).
    if (dst.Type() != dxbc::OPERAND_TYPE_OUTPUT || dst.immediates.empty()
        || dst.immediates[0] != 1u || ((dst.token >> 2u) & 3u) != 0u
        || ((dst.token >> 4u) & 4u) == 0u) {
      continue;
    }
    ++writers;
    writer = &instruction;
  }
  if (writers != 1u || writer->Opcode() != dxbc::OPCODE_MOV || writer->operands.size() < 2u) return -1;
  const dxbc::Operand& src = writer->operands[1];
  if (src.Type() != dxbc::OPERAND_TYPE_IMMEDIATE32) return -1;
  uint32_t value = 0u;
  if (src.immediates.size() == 1u) {
    value = src.immediates[0];
  } else if (src.immediates.size() == 4u) {
    value = src.immediates[2];  // .z lane
  } else {
    return -1;
  }
  return static_cast<int32_t>(value);
}

// utils::pipeline init callback: classifies every vertex and pixel shader once at creation.
inline void OnInitPipeline(
    renodx::utils::pipeline::PipelineInfo* info,
    uint32_t subobject_count,
    const reshade::api::pipeline_subobject* subobjects) {
  if (info == nullptr || subobjects == nullptr || info->pipeline.handle == 0u) return;
  // D3D11 input layouts arrive as pipelines carrying vertex shader bytecode; they are never bound as shaders.
  for (uint32_t index = 0u; index < subobject_count; ++index) {
    if (subobjects[index].type == reshade::api::pipeline_subobject_type::input_layout) return;
  }
  namespace contract = falcom_world::contract;
  namespace dxbc = falcom_world::dxbc;
  for (uint32_t index = 0u; index < subobject_count; ++index) {
    const auto& subobject = subobjects[index];
    const bool is_vertex = subobject.type == reshade::api::pipeline_subobject_type::vertex_shader;
    const bool is_pixel = subobject.type == reshade::api::pipeline_subobject_type::pixel_shader;
    if ((!is_vertex && !is_pixel) || subobject.count == 0u || subobject.data == nullptr) continue;
    const auto* desc = static_cast<const reshade::api::shader_desc*>(subobject.data);
    if (desc->code == nullptr || desc->code_size == 0u) continue;
    const auto* code = static_cast<const uint8_t*>(desc->code);
    const uint32_t hash = renodx::utils::hash::ComputeCRC32(code, desc->code_size);
    const dxbc::Reflection reflection = dxbc::Parse(desc->code, desc->code_size);
    if (!reflection.valid) {
      std::unique_lock lock(g_shaders.mutex);
      g_shaders.parse_failures += 1u;
      if (g_shaders.first_parse_failure.empty()) {
        g_shaders.first_parse_failure =
            std::format("{} 0x{:08X} ({} bytes): {}", is_vertex ? "VS" : "PS", hash, desc->code_size, reflection.error);
      }
      continue;
    }
    if (is_pixel) {
      SceneLayout layout = {.lighting_shader_hash = hash};
      const dxbc::ResourceBinding* lights =
          reflection.FindResource(dxbc::kInputStructured, falcom_world::game_lights::kLightingLightsRegister);
      const dxbc::ResourceBinding* light_indices =
          reflection.FindResource(dxbc::kInputStructured, falcom_world::game_lights::kLightingLightIndicesRegister);
      const dxbc::ConstantBuffer* scene = reflection.FindConstantBuffer(contract::kSceneCbName, 0u);
      if (lights != nullptr && lights->name == "dynamicLights_g" && light_indices != nullptr
          && light_indices->name == "lightIndices_g" && scene != nullptr) {
        uint32_t found_variables = 0u;
        for (const auto& variable : scene->variables) {
          if (variable.name == "shadowmapCascadeCount_g") {
            layout.cascade_count_offset = variable.offset;
            found_variables |= 1u;
          } else if (variable.name == "shadowSplitDistance_g") {
            layout.split_distance_offset = variable.offset;
            layout.split_distance_count = std::min(variable.size / 4u, 3u);
            found_variables |= 2u;
          } else if (variable.name == "viewInv_g") {
            layout.view_inverse_offset = variable.offset;
            found_variables |= 4u;
          } else if (variable.name == "viewProj_g" && variable.size >= 64u) {
            layout.view_proj_offset = variable.offset;
            layout.view_proj_known = true;
          }
        }
        layout.cascade_count_known = (found_variables & 1u) != 0u;
        layout.known = (found_variables & 6u) == 6u && layout.split_distance_count != 0u;
      }
      const bool alpha_tested = contract::ClassifyPixelShader(reflection) == contract::PsClass::AlphaTested;
      bool non_static_caster = false;
      if (lights != nullptr || light_indices != nullptr) {
        non_static_caster = true;
      }
      if (!non_static_caster
          && (reflection.UsesVariable("chrLightDir_g") || reflection.UsesVariable("chrShadowColor_g")
              || reflection.UsesVariable("chrLightIntensity_g"))) {
        non_static_caster = true;
      }
      if (!non_static_caster) {
        // Sora 1st & Sora 2nd: o1.w literal flags (bit 0 = character, bit 3 == 0 = non-deferred env, bit 6 = glass).
        if (const int32_t sora_flag = dxbc::GBufferFlagLiteral(code, desc->code_size); sora_flag >= 0) {
          const auto bits = static_cast<uint32_t>(sora_flag);
          if ((bits & 1u) != 0u || (bits & 8u) == 0u || (bits & 64u) != 0u) {
            non_static_caster = true;
          }
        }
      }
      if (!non_static_caster) {
        // Kai: o1.z literal flags (bit 8 = 0x100u = character).
        if (const int32_t kai_flag = KaiGBufferFlagLiteral(code, desc->code_size); kai_flag >= 0) {
          if ((static_cast<uint32_t>(kai_flag) & 0x100u) != 0u) {
            non_static_caster = true;
          }
        }
      }
      std::unique_lock lock(g_shaders.mutex);
      g_shaders.pixel.insert_or_assign(info->pipeline.handle, ShaderTable::PixelShaderInfo{
                                                                     .alpha_tested = alpha_tested,
                                                                     .non_static_caster = non_static_caster,
                                                                 });
      if (layout.known && !g_shaders.scene_layout.known) {
        g_shaders.scene_layout = layout;
      }
      continue;
    }
    contract::VsClass vs_class = contract::VsClass::NotInstanced;
    if (reflection.FindResource(dxbc::kInputStructured, contract::kInstanceSlot) != nullptr) {
      vs_class = (reflection.HasInput("POSITION", 0u) ? contract::ClassifyVertexMotion(reflection)
                                                      : contract::VsClass::NoPosition);
    }
    VertexShaderInfo vertex = {
        .hash = hash,
        .view = contract::ClassifyVertexView(reflection),
        .vs_class = vs_class,
    };
    if (vertex.view == contract::VsView::Light) {
      for (const auto& resource : reflection.resources) {
        if (resource.type == dxbc::kInputCBuffer && resource.name == "cb_shadow") {
          vertex.shadow_cb_slot = static_cast<int32_t>(resource.bind_point);
        }
      }
      // M1 replaces cb_shadow with an identity matrix and reads SV_Position in a geometry shader whose only input is
      // SV_Position in register 0: admit only shaders whose contract makes both exact.
      bool matrix_at_start = false;
      if (const dxbc::ConstantBuffer* shadow_layout = reflection.FindConstantBuffer("cb_shadow", 0u);
          shadow_layout != nullptr && shadow_layout->size <= CUBE_SHADOW_CB_BYTES) {
        for (const auto& variable : shadow_layout->variables) {
          if (variable.name == "shadowViewProj_g" && variable.offset == 0u && variable.size == 64u) {
            matrix_at_start = true;
          }
        }
      }
      uint32_t register_zero_outputs = 0u;
      bool position_in_register_zero = false;
      for (const auto& output : reflection.outputs) {
        if (output.reg != 0u) continue;
        register_zero_outputs += 1u;
        position_in_register_zero = output.system_value == dxbc::kSystemValuePosition && output.mask == 0xFu;
      }
      vertex.cube_compatible = vertex.shadow_cb_slot >= 0 && matrix_at_start && register_zero_outputs == 1u && position_in_register_zero;
      for (const auto& output : reflection.outputs) {
        if (output.system_value != dxbc::kSystemValuePosition) continue;
        vertex.probe_source = std::make_shared<const ProbeSource>(ProbeSource{
            .bytecode = std::vector<uint8_t>(code, code + desc->code_size),
            .position_semantic = output.semantic,
            .position_semantic_index = output.semantic_index,
        });
        break;
      }
    } else if (vertex.view == contract::VsView::Camera) {
      for (const auto& resource : reflection.resources) {
        if (resource.type == dxbc::kInputCBuffer && resource.name == contract::kSceneCbName) {
          vertex.scene_cb_slot = static_cast<int32_t>(resource.bind_point);
        }
      }
      bool view_proj_inv_at_c20 = false;
      if (const dxbc::ConstantBuffer* scene_layout = reflection.FindConstantBuffer(contract::kSceneCbName, 0u);
          scene_layout != nullptr) {
        for (const auto& variable : scene_layout->variables) {
          if (variable.name == "viewProjInv_g" && variable.offset == 320u && variable.size == 64u) {
            view_proj_inv_at_c20 = true;
          }
        }
      }
      uint32_t register_zero_outputs = 0u;
      bool position_in_register_zero = false;
      for (const auto& output : reflection.outputs) {
        if (output.reg != 0u) continue;
        register_zero_outputs += 1u;
        position_in_register_zero = output.system_value == dxbc::kSystemValuePosition && output.mask == 0xFu;
      }
      vertex.camera_cube_compatible =
          vertex.scene_cb_slot >= 0 && view_proj_inv_at_c20 && register_zero_outputs == 1u && position_in_register_zero;
    }
    std::unique_lock lock(g_shaders.mutex);
    if (const auto existing = g_shaders.vertex.find(info->pipeline.handle);
        existing != g_shaders.vertex.end() && existing->second.probe_shader != nullptr) {
      g_shaders.retired_probe_shaders.push_back(existing->second.probe_shader);
    }
    g_shaders.vertex.insert_or_assign(info->pipeline.handle, std::move(vertex));
  }
}

// destroy_pipeline event: forgets the shader; its probe shader is released at the next present.
inline void OnDestroyPipeline(reshade::api::device* device, reshade::api::pipeline pipeline) {
  (void)device;
  std::unique_lock lock(g_shaders.mutex);
  if (const auto found = g_shaders.vertex.find(pipeline.handle); found != g_shaders.vertex.end()) {
    if (found->second.probe_shader != nullptr) {
      g_shaders.retired_probe_shaders.push_back(found->second.probe_shader);
    }
    g_shaders.vertex.erase(found);
  }
  g_shaders.pixel.erase(pipeline.handle);
}

enum class DrawKind : uint8_t {
  DIRECT,
  INDEXED,
  INDIRECT,
  INDEXED_INDIRECT,
};

struct DrawCall {
  DrawKind kind = DrawKind::DIRECT;
  uint32_t count = 0u;
  uint32_t instance_count = 0u;
  uint32_t first = 0u;
  int32_t vertex_offset = 0;
  uint32_t first_instance = 0u;
  ID3D11Buffer* arguments = nullptr;
  uint32_t arguments_offset = 0u;
  uint32_t indirect_draw_count = 0u;
};

// Zero-API-call identity of a direct light-view mesh: geometry buffer, range, vertex shader and, with include_instance_range,
// the buffer offset and instance range. Shared by the cube pass and the duplicate-mesh diagnostics.
inline uint64_t ComputeDirectMeshKey(ID3D11DeviceContext* context, const DrawCall& call, uint32_t vs_hash,
                                     bool include_instance_range) {
  ID3D11Buffer* geometry_buffer = nullptr;
  UINT buffer_offset = 0u;
  if (call.kind == DrawKind::INDEXED) {
    DXGI_FORMAT index_format = DXGI_FORMAT_UNKNOWN;
    context->IAGetIndexBuffer(&geometry_buffer, &index_format, &buffer_offset);
  } else {
    UINT vertex_stride = 0u;
    context->IAGetVertexBuffers(0u, 1u, &geometry_buffer, &vertex_stride, &buffer_offset);
  }
  const auto geometry_key = static_cast<uint64_t>(reinterpret_cast<uintptr_t>(geometry_buffer));
  if (geometry_buffer != nullptr) {
    geometry_buffer->Release();
  }
  uint64_t key = (geometry_key * 0x9E3779B97F4A7C15ull)
                 ^ ((static_cast<uint64_t>(call.first) << 32u) | call.count)
                 ^ (static_cast<uint64_t>(vs_hash) * 0xC2B2AE3D27D4EB4Full)
                 ^ (static_cast<uint64_t>(static_cast<uint32_t>(call.vertex_offset)) * 0x165667B19E3779F9ull);
  if (include_instance_range) {
    key ^= (static_cast<uint64_t>(buffer_offset) * 0x94D049BB133111EBull)
           ^ ((static_cast<uint64_t>(call.first_instance) << 32u) | call.instance_count);
  }
  return key;
}

inline uint64_t MixKey64(uint64_t h, uint64_t v) {
  h ^= v + 0x9E3779B97F4A7C15ull + (h << 6u) + (h >> 2u);
  return h;
}

// Geometry-only identity of a direct rigid draw (NO vs_hash, NO cb1): matches the same mesh across
// light-view dynamic x3 shadow passes and camera-view G-buffer passes.
inline uint64_t ComputeDirectGeometryKey(falcom_capture::ObservedDraw* observed, const DrawCall& call) {
  observed->EnsureIaBuffers();
  uint64_t key = 0x517CC1B727220A95ull;
  key = MixKey64(key, observed->vertex_buffer);
  key = MixKey64(key, (static_cast<uint64_t>(observed->vertex_offset) << 32u) | observed->vertex_stride);
  key = MixKey64(key, observed->index_buffer);
  key = MixKey64(key, (static_cast<uint64_t>(observed->index_offset) << 32u) | static_cast<uint32_t>(call.kind));
  key = MixKey64(key, (static_cast<uint64_t>(call.first) << 32u) | call.count);
  key = MixKey64(key, (static_cast<uint64_t>(static_cast<uint32_t>(call.vertex_offset)) << 32u) | call.instance_count);
  return key;
}

// Full per-draw static cache key for direct static draws (light-view static: source_tag = 0; G-buffer direct: source_tag = 1).
// Includes VS hash, VB0/IB pointers+offsets, draw args, and b1 instance CB + first_constant (via Context1 when available).
// Returns base_key; caller mixes same-frame occurrence.
inline uint64_t ComputeStaticDirectBaseKey(falcom_capture::ObservedDraw* observed, ID3D11DeviceContext* context,
                                           const DrawCall& call, uint32_t vs_hash, uint32_t source_tag,
                                           uint64_t* out_geom_key) {
  const uint64_t geom_key = ComputeDirectGeometryKey(observed, call);
  if (out_geom_key != nullptr) *out_geom_key = geom_key;

  ID3D11Buffer* cb1 = nullptr;
  UINT cb1_first = 0u;
  UINT cb1_count = 0u;
  if (g_cube.context1 != nullptr) {
    g_cube.context1->VSGetConstantBuffers1(1u, 1u, &cb1, &cb1_first, &cb1_count);
  } else {
    context->VSGetConstantBuffers(1u, 1u, &cb1);
  }
  const auto cb1_ptr = static_cast<uint64_t>(reinterpret_cast<uintptr_t>(cb1));
  if (cb1 != nullptr) cb1->Release();

  uint64_t key = geom_key;
  key = MixKey64(key, (static_cast<uint64_t>(source_tag) << 32u) | vs_hash);
  key = MixKey64(key, call.first_instance);
  key = MixKey64(key, cb1_ptr);
  key = MixKey64(key, (static_cast<uint64_t>(cb1_first) << 32u) | cb1_count);
  return key;
}

// Per-draw static cache key for indirect draws.
inline uint64_t ComputeStaticIndirectKey(falcom_capture::ObservedDraw* observed, const DrawCall& call, uint32_t vs_hash,
                                         uint32_t source_tag) {
  observed->EnsureIaBuffers();
  uint64_t key = 0xD6E8FEB86659FD93ull;
  key = MixKey64(key, static_cast<uint64_t>(reinterpret_cast<uintptr_t>(call.arguments)));
  key = MixKey64(key, (static_cast<uint64_t>(call.arguments_offset) << 32u) | static_cast<uint32_t>(call.kind));
  key = MixKey64(key, (static_cast<uint64_t>(source_tag) << 32u) | vs_hash);
  key = MixKey64(key, observed->vertex_buffer);
  key = MixKey64(key, (static_cast<uint64_t>(observed->vertex_offset) << 32u) | observed->vertex_stride);
  key = MixKey64(key, observed->index_buffer);
  key = MixKey64(key, observed->index_offset);
  return key;
}

// M5.12: a slot's static faces were (or will be) cleared: every cached draw stops claiming geometry in that slot, so its
// draws are re-issued into it. Shared by the light-view static and G-buffer static paths and by slot changes in OnPresent.
enum class StaticCaptureClearScope : uint8_t {
  ALL,
  GBUFFER_ONLY,
};

inline void ClearStaticCapturedSlots(uint64_t cleared_slot_mask, StaticCaptureClearScope scope) {
  if (cleared_slot_mask == 0u) return;
  const auto walk_start = std::chrono::steady_clock::now();
  const uint64_t keep_mask = ~cleared_slot_mask;
  const bool gbuffer_only = (scope == StaticCaptureClearScope::GBUFFER_ONLY);
  for (auto& [key, entry] : g_cube.static_captured_slots) {
    if (gbuffer_only && !entry.gbuffer) continue;
    entry.captured_mask &= keep_mask;
  }
  std::erase_if(g_cube.static_captured_slots, [](const auto& entry) { return entry.second.captured_mask == 0u; });
  if (gbuffer_only) {
    g_render.hitch_frame.map_walk_ms +=
        std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - walk_start).count();
    return;
  }
  for (auto& [key, mask] : g_cube.static_mesh_current) {
    mask &= keep_mask;
  }
  std::erase_if(g_cube.static_mesh_current, [](const auto& entry) { return entry.second == 0u; });
  for (auto& [key, mask] : g_cube.static_mesh_previous) {
    mask &= keep_mask;
  }
  std::erase_if(g_cube.static_mesh_previous, [](const auto& entry) { return entry.second == 0u; });
  g_render.hitch_frame.map_walk_ms +=
      std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - walk_start).count();
}

// M5.12: how many of needed_mask's slots this draw may issue under the per-frame static amortization budget. Slots beyond the
// budget stay un-captured in static_captured_slots and are picked up on later frames; the order is the present's static slot
// priority (fading-in slots first, then unfed slots, then nearest distance).
inline uint64_t SelectBudgetedStaticSlots(uint64_t needed_mask, uint64_t draw_tris, uint32_t max_slots_per_draw,
                                          bool* out_deferred) {
  const uint32_t rem_slot_draws =
      !falcom_capture::CanAdmitStaticReplay(falcom_capture::ReplayConsumer::EXT_SHADOWS)
          ? 0u
          : ((g_cube.frame.static_slot_draws_used < CUBE_STATIC_MAX_SLOT_DRAWS_PER_FRAME)
                 ? (CUBE_STATIC_MAX_SLOT_DRAWS_PER_FRAME - g_cube.frame.static_slot_draws_used)
                 : 0u);
  uint32_t max_by_tris = max_slots_per_draw;
  if (draw_tris > 0u) {
    if (g_cube.frame.static_slot_tris_used >= CUBE_STATIC_MAX_SLOT_TRIS_PER_FRAME) {
      // Never starve: allow 1 slot if zero static slot-draws have issued this frame.
      max_by_tris = (g_cube.frame.static_slot_draws_used == 0u ? 1u : 0u);
    } else {
      const uint64_t rem_tris = CUBE_STATIC_MAX_SLOT_TRIS_PER_FRAME - g_cube.frame.static_slot_tris_used;
      const uint64_t floor_slots = (g_cube.frame.static_slot_draws_used == 0u ? 1u : 0u);
      max_by_tris = static_cast<uint32_t>(
          std::min<uint64_t>(max_slots_per_draw, std::max<uint64_t>(rem_tris / draw_tris, floor_slots)));
    }
  }
  const uint32_t allowed = std::min({max_slots_per_draw, rem_slot_draws, max_by_tris});
  if (allowed == 0u) {
    *out_deferred = (needed_mask != 0u);
    return 0u;
  }
  if (static_cast<uint32_t>(std::popcount(needed_mask)) <= allowed) {
    *out_deferred = false;
    return needed_mask;
  }
  uint64_t selected_mask = 0u;
  uint32_t selected = 0u;
  for (uint32_t priority = 0u; priority < g_cube.static_slot_priority_count && selected < allowed; ++priority) {
    const uint64_t slot_bit = 1ull << g_cube.static_slot_priority[priority];
    if ((needed_mask & slot_bit) == 0u) continue;
    selected_mask |= slot_bit;
    selected += 1u;
  }
  *out_deferred = true;
  return selected_mask;
}

// M5.12: records the slots a static draw actually issued into: the frame budget, each slot's captured-draw count, and the
// per-draw cache entry (only the slots really rendered, so budget-deferred slots are retried on later frames).
inline void RecordStaticCaptureIssued(uint64_t draw_key, uint64_t issued_mask, uint64_t draw_tris,
                                      uint64_t mesh_key, bool gbuffer) {
  if (issued_mask == 0u) return;
  const auto issued_slots = static_cast<uint32_t>(std::popcount(issued_mask));
  g_cube.frame.static_slot_draws_used += issued_slots;
  g_cube.frame.static_slot_tris_used += draw_tris * issued_slots;
  falcom_capture::RecordStaticReplay(falcom_capture::ReplayConsumer::EXT_SHADOWS);
  for (uint64_t remaining = issued_mask; remaining != 0u; remaining &= remaining - 1u) {
    CubeSlot& cube_slot = g_cube.slots[std::countr_zero(remaining)];
    cube_slot.static_draws_captured += 1u;
    if (gbuffer) cube_slot.gbuffer_refresh_pending = false;
  }
  if (const auto found = g_cube.static_captured_slots.find(draw_key); found != g_cube.static_captured_slots.end()) {
    found->second.captured_mask |= issued_mask;
    found->second.last_seen_frame = g_render.frame_serial;
    found->second.mesh_key = mesh_key;
    found->second.gbuffer = gbuffer;
  } else if (g_cube.static_captured_slots.size() < CUBE_MAX_STATIC_CAPTURE_KEYS + 2048u) {
    g_cube.static_captured_slots.emplace(draw_key, StaticCaptureEntry{.captured_mask = issued_mask,
                                                                      .last_seen_frame = g_render.frame_serial,
                                                                      .mesh_key = mesh_key,
                                                                      .gbuffer = gbuffer});
  } else {
    g_cube.frame.static_cache_overflow += 1u;
  }
}

// Draw events: classifies the draw, accumulates the frame statistics, times shadow-candidate runs and, on probe frames,
// re-issues light-view draws with the probe geometry shader. Runs before the game's draw executes.
inline void ObserveDraw(falcom_capture::ObservedDraw* observed, const DrawCall& call) {
  if (!g_active.load(std::memory_order_relaxed) || observed == nullptr || observed->cmd_list == nullptr) return;
  auto* device = observed->cmd_list->get_device();
  if (device == nullptr || device->get_api() != reshade::api::device_api::d3d11) return;
  auto* context = observed->context;
  if (!observed->is_d3d11_immediate) {
    g_deferred_draws.fetch_add(1u, std::memory_order_relaxed);
    return;
  }
  if (!g_render.diagnostics && !g_cube.created && !g_render.gpu_timing_slots[g_render.gpu_timing_slot].open) return;
  const HookTimer hook_timer{};
  namespace contract = falcom_world::contract;
  auto& frame = g_render.frame;
  const uint32_t ordinal = frame.immediate_draws;
  frame.immediate_draws += 1u;

  observed->EnsureShaderPipelines();
  const uint64_t vertex_pipeline = observed->vertex_pipeline;
  const uint64_t pixel_pipeline = observed->pixel_pipeline;
  VertexShaderInfo vertex = {};
  bool vertex_known = false;
  ShaderTable::PixelShaderInfo pixel_info = {};
  bool pixel_known = false;
  {
    std::shared_lock lock(g_shaders.mutex);
    if (const auto found = g_shaders.vertex.find(vertex_pipeline); found != g_shaders.vertex.end()) {
      vertex = found->second;
      vertex_known = true;
    }
    if (const auto found = g_shaders.pixel.find(pixel_pipeline); found != g_shaders.pixel.end()) {
      pixel_info = found->second;
      pixel_known = true;
    }
  }
  if (!vertex_known) {
    frame.unclassified_vertex_draws += 1u;
  }
  const bool alpha_tested = pixel_info.alpha_tested;
  const bool skinned = vertex.vs_class == contract::VsClass::Skinned;
  const bool light_view = vertex.view == contract::VsView::Light;
  const bool direct = call.kind == DrawKind::DIRECT || call.kind == DrawKind::INDEXED;
  // M5.12 Issue 1: an opaque rigid camera-view G-buffer draw that CubeFanoutCameraGS can unproject with cb_scene. Every
  // other camera, UI, post-process, sky, particle, character, foliage, glass or over-budget draw exits with zero D3D11 calls.
  const uint32_t static_reissue = static_cast<uint32_t>(std::clamp(g_cube_static_reissue, 0.f, 2.f));
  const uint64_t gbuffer_min_draw_tris =
      (direct ? static_cast<uint64_t>(call.count / 3u) * static_cast<uint64_t>(call.instance_count)
              : CUBE_STATIC_INDIRECT_EST_TRIS_PER_SLOT);
  const bool gbuffer_static_budget_ok =
      (static_reissue == 2u)
      || (g_cube.frame.static_slot_draws_used < CUBE_STATIC_MAX_SLOT_DRAWS_PER_FRAME
          && (g_cube.frame.static_slot_draws_used == 0u
              || (g_cube.frame.static_slot_tris_used < CUBE_STATIC_MAX_SLOT_TRIS_PER_FRAME
                  && gbuffer_min_draw_tris <= (CUBE_STATIC_MAX_SLOT_TRIS_PER_FRAME - g_cube.frame.static_slot_tris_used))));
  const bool gbuffer_static_candidate =
      g_cube.created
      && g_cube_gbuffer_static >= 0.5f
      && g_cube.visible_slot_mask != 0u
      && gbuffer_static_budget_ok
      && vertex.view == contract::VsView::Camera
      && vertex.camera_cube_compatible
      && vertex.vs_class == contract::VsClass::Rigid
      && pixel_pipeline != 0u
      && pixel_known
      && !pixel_info.alpha_tested
      && !pixel_info.non_static_caster
      && (direct || call.indirect_draw_count == 1u);
  // M5.10 P5a / M5.12: cube-only frames skip UI, post-process, sky, particles, skinned, alpha-tested,
  // forward-lit character/glass, and over-budget camera draws before any D3D11 API call.
  if (!light_view && !gbuffer_static_candidate && !g_render.diagnostics && !g_render.span_open) {
    return;
  }

  // Re-issues the game's draw with whatever state is bound: used by the probe and by the cube pass.
  const auto issue_draw = [context, &call]() {
    switch (call.kind) {
      case DrawKind::DIRECT:
        context->DrawInstanced(call.count, call.instance_count, call.first, call.first_instance);
        break;
      case DrawKind::INDEXED:
        context->DrawIndexedInstanced(call.count, call.instance_count, call.first, call.vertex_offset, call.first_instance);
        break;
      case DrawKind::INDIRECT:
        context->DrawInstancedIndirect(call.arguments, call.arguments_offset);
        break;
      case DrawKind::INDEXED_INDIRECT:
        context->DrawIndexedInstancedIndirect(call.arguments, call.arguments_offset);
        break;
    }
  };

  observed->EnsureRenderTargets();
  const auto& render_targets = observed->rtvs;
  ID3D11DepthStencilView* depth_view = observed->dsv;
  const UINT render_target_count = observed->rtv_count;
  const UINT render_target_slot_count = observed->rtv_slot_count;
  if (light_view && depth_view == nullptr) {
    frame.light_view_draws_without_depth += 1u;
  }
  const bool shadow_candidate = depth_view != nullptr && (light_view || render_target_count == 0u);
  const bool gbuffer_draw = depth_view != nullptr && vertex.view == contract::VsView::Camera && render_target_count >= 2u;

  // Cube GPU Timing: a span opens before the first draw of a contiguous block of light-view shadow draws (so it includes
  // their cube re-issues) and closes before the next other draw or at present.
  if (auto& gpu_slot = g_render.gpu_timing_slots[g_render.gpu_timing_slot]; gpu_slot.open) {
    const bool span_member = light_view && shadow_candidate;
    if (span_member && !g_render.span_open) {
      if (gpu_slot.span_count < MAX_SHADOW_SPANS) {
        context->End(gpu_slot.span_begin[gpu_slot.span_count]);
        g_render.span_open = true;
      } else {
        gpu_slot.span_overflow = true;
      }
    } else if (!span_member && g_render.span_open) {
      context->End(gpu_slot.span_end[gpu_slot.span_count]);
      gpu_slot.span_count += 1u;
      g_render.span_open = false;
    }
  }

  // Stages a re-issued light-view draw cannot share: the probe and the cube pass both bind their own geometry shader.
  // M6.3: queried lazily, so a deduplicated or cache-hit draw makes none of these calls.
  bool game_geometry_shader_bound = false;
  bool tessellation_bound = false;
  bool stream_output_bound = false;
  bool stages_queried = false;
  const auto query_unsupported_stages = [&]() {
    if (stages_queried) return;
    stages_queried = true;
    ID3D11GeometryShader* game_geometry_shader = nullptr;
    context->GSGetShader(&game_geometry_shader, nullptr, nullptr);
    if (game_geometry_shader != nullptr) {
      game_geometry_shader->Release();
      game_geometry_shader_bound = true;
    }
    ID3D11HullShader* hull_shader = nullptr;
    context->HSGetShader(&hull_shader, nullptr, nullptr);
    ID3D11DomainShader* domain_shader = nullptr;
    context->DSGetShader(&domain_shader, nullptr, nullptr);
    tessellation_bound = hull_shader != nullptr || domain_shader != nullptr;
    if (hull_shader != nullptr) {
      hull_shader->Release();
    }
    if (domain_shader != nullptr) {
      domain_shader->Release();
    }
    std::array<ID3D11Buffer*, D3D11_SO_BUFFER_SLOT_COUNT> stream_output_targets = {};
    context->SOGetTargets(D3D11_SO_BUFFER_SLOT_COUNT, stream_output_targets.data());
    for (auto* target : stream_output_targets) {
      if (target == nullptr) continue;
      stream_output_bound = true;
      target->Release();
    }
  };

  if (g_cube.created && light_view && shadow_candidate) {
    const auto cube_start = std::chrono::steady_clock::now();
    auto& cube_frame = g_cube.frame;
    cube_frame.light_view_draws += 1u;
    const auto depth_key = static_cast<uint64_t>(reinterpret_cast<uintptr_t>(depth_view));
    CubeTarget new_target = {.view = depth_key};
    CubeTarget* tracked_target = nullptr;
    bool promoted_to_skinned = false;
    if (auto target = std::ranges::find(g_cube.targets, depth_key, &CubeTarget::view); target != g_cube.targets.end()) {
      tracked_target = &*target;
      if (tracked_target->frame_draws == 0u) {
        tracked_target->drawn_frames += 1u;
      }
      tracked_target->frame_draws += 1u;
      if (skinned && !tracked_target->ever_skinned) {
        tracked_target->ever_skinned = true;
        promoted_to_skinned = true;
      }
    } else {
      new_target = {.view = depth_key,
                    .ever_skinned = skinned,
                    .frame_draws = 1u,
                    .drawn_frames = 1u};
      promoted_to_skinned = skinned;
      D3D11_DEPTH_STENCIL_VIEW_DESC view_desc = {};
      depth_view->GetDesc(&view_desc);
      if (view_desc.ViewDimension == D3D11_DSV_DIMENSION_TEXTURE2DARRAY) {
        new_target.first_slice = view_desc.Texture2DArray.FirstArraySlice;
      }
      ID3D11Resource* depth_resource = nullptr;
      depth_view->GetResource(&depth_resource);
      if (depth_resource != nullptr) {
        D3D11_RESOURCE_DIMENSION dimension = D3D11_RESOURCE_DIMENSION_UNKNOWN;
        depth_resource->GetType(&dimension);
        if (dimension == D3D11_RESOURCE_DIMENSION_TEXTURE2D) {
          D3D11_TEXTURE2D_DESC texture_desc = {};
          static_cast<ID3D11Texture2D*>(depth_resource)->GetDesc(&texture_desc);
          new_target.width = texture_desc.Width;
          new_target.height = texture_desc.Height;
          new_target.array_size = texture_desc.ArraySize;
        }
        new_target.resource = static_cast<uint64_t>(reinterpret_cast<uintptr_t>(depth_resource));
        depth_resource->Release();
      }
      if (g_cube.targets.size() < CUBE_MAX_TARGETS) {
        g_cube.targets.push_back(new_target);
        tracked_target = &g_cube.targets.back();
      } else {
        cube_frame.untracked_targets += 1u;
      }
    }
    const CubeTarget& target_info = (tracked_target != nullptr ? *tracked_target : new_target);
    // If a multi-slice array target (or a sibling slice on the same texture) previously ran rigid draws before its first
    // skinned caster arrived, purge the rigid captures in CUBE_LAYER_STATIC and the per-draw cache so dynamic rigid casters
    // are never permanently deduplicated against a stale frame-1 capture.
    if (promoted_to_skinned && target_info.array_size > 1u) {
      g_render.hitch_frame.promoted_purge = true;
      const uint64_t promoted_resource = target_info.resource;
      if (promoted_resource != 0u) {
        for (auto& sibling : g_cube.targets) {
          if (sibling.resource == promoted_resource) {
            sibling.ever_skinned = true;
          }
        }
      }
      for (auto& cube_slot : g_cube.slots) {
        if (!cube_slot.active || cube_slot.static_draws_captured == 0u) continue;
        cube_slot.clear_pending = true;
        cube_slot.static_capture_pose_valid = false;
        cube_slot.gbuffer_refresh_pending = false;
        cube_slot.last_refresh_frame = g_render.frame_serial;
      }
      ClearStaticCapturedSlots(g_cube.active_slot_mask, StaticCaptureClearScope::ALL);
    }
    // Issue 1: only a target that has ever carried skinned casters is the dynamic source; non-skinned array targets (for
    // example 4096x4096x9 interior static slices) stay on the static layer, slice by slice.
    const bool is_dynamic_resource =
        target_info.array_size > 1u && target_info.resource != 0u && target_info.resource == cube_frame.dynamic_source_resource;
    const bool is_dynamic_target = target_info.array_size > 1u && (is_dynamic_resource || target_info.ever_skinned);
    D3D11_PRIMITIVE_TOPOLOGY cube_topology = D3D11_PRIMITIVE_TOPOLOGY_UNDEFINED;
    ID3D11PixelShader* game_pixel_shader = nullptr;
    uint64_t slot_mask = 0u;
    uint64_t draw_key = 0u;
    uint64_t draw_tris = 0u;
    // M6.3: zero-D3D11-call rejections first; only a draw that still has a re-issue to make queries the stages, topology
    // and pixel shader below.
    uint32_t* skipped = nullptr;
    if (!vertex.cube_compatible) {
      skipped = &cube_frame.skipped_incompatible_vs;
    } else if (alpha_tested) {
      skipped = &cube_frame.skipped_alpha_tested;
    } else if (g_cube.active_slots == 0u) {
      skipped = &cube_frame.skipped_no_lights;
    } else if (!direct && call.indirect_draw_count != 1u) {
      skipped = &cube_frame.skipped_multi_draw_indirect;
    } else if (!is_dynamic_target && vertex.vs_class != contract::VsClass::Rigid) {
      // Static faces are never wiped: a deforming caster there would leave a permanent trail.
      skipped = &cube_frame.skipped_nonrigid_static_target;
    }
    if (skipped != nullptr) {
      *skipped += 1u;
    } else if (is_dynamic_target) {
      // Every dynamic slice receives the same casters: re-issue them only from the elected skinned array view.
      const bool electing = cube_frame.dynamic_source_view == 0u && target_info.ever_skinned;
      if (!electing && depth_key != cube_frame.dynamic_source_view) {
        cube_frame.dynamic_deduplicated += 1u;
      } else {
        // M5.12: only the slots OnPresent selected for a dynamic update this frame (<= CUBE_DYNAMIC_MAX_SLOTS_PER_FRAME) are
        // re-issued; far visible slots keep their previous dynamic depth instead of flashing empty.
        slot_mask = g_cube.dynamic_update_mask;
        // Rigid meshes already captured into every updated slot from a static target need no dynamic re-issue.
        if (slot_mask != 0u && direct && vertex.vs_class == contract::VsClass::Rigid) {
          const uint64_t mesh_key = ComputeDirectMeshKey(context, call, vertex.hash, true);
          uint64_t covered_slots = 0u;
          if (const auto found = g_cube.static_mesh_current.find(mesh_key); found != g_cube.static_mesh_current.end()) {
            covered_slots |= found->second;
          }
          if (const auto prev = g_cube.static_mesh_previous.find(mesh_key); prev != g_cube.static_mesh_previous.end()) {
            covered_slots |= prev->second;
          }
          // A slot whose static faces are about to be cleared has not captured the mesh.
          for (uint64_t remaining = covered_slots; remaining != 0u; remaining &= remaining - 1u) {
            const uint32_t slot_index = static_cast<uint32_t>(std::countr_zero(remaining));
            if (g_cube.slots[slot_index].clear_pending) covered_slots &= ~(1ull << slot_index);
          }
          slot_mask &= ~covered_slots;
          if (slot_mask == 0u) {
            cube_frame.dynamic_static_deduplicated += 1u;
          }
        }
        if (electing || slot_mask != 0u) {
          query_unsupported_stages();
          context->IAGetPrimitiveTopology(&cube_topology);
          std::array<ID3D11ClassInstance*, 1> pixel_instances = {};
          UINT pixel_instance_count = 1u;
          context->PSGetShader(&game_pixel_shader, pixel_instances.data(), &pixel_instance_count);
          if (pixel_instances[0] != nullptr) {
            pixel_instances[0]->Release();
          }
          if (cube_topology != D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST
              && cube_topology != D3D11_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP) {
            skipped = &cube_frame.skipped_topology;
          } else if (game_geometry_shader_bound) {
            skipped = &cube_frame.skipped_game_geometry_shader;
          } else if (tessellation_bound) {
            skipped = &cube_frame.skipped_tessellation;
          } else if (stream_output_bound) {
            skipped = &cube_frame.skipped_stream_output;
          } else if (pixel_instance_count != 0u) {
            skipped = &cube_frame.skipped_class_instances;
          }
          if (skipped != nullptr) {
            *skipped += 1u;
            slot_mask = 0u;
          } else {
            if (electing) {
              cube_frame.dynamic_source_view = depth_key;
              cube_frame.dynamic_source_resource = target_info.resource;
            }
            // Issue 1: a moving rigid prop on the dynamic pass must not also be frozen into CUBE_LAYER_STATIC from the
            // G-buffer, so its geometry-only key excludes it for the next 8 frames. Recorded only for a draw that is
            // actually re-issued, so a rejected draw still reaches the static capture.
            if (direct && vertex.vs_class == contract::VsClass::Rigid && slot_mask != 0u
                && g_cube.dynamic_rigid_geom_current.size() < CUBE_MAX_STATIC_MESH_KEYS) {
              g_cube.dynamic_rigid_geom_current.insert_or_assign(ComputeDirectGeometryKey(observed, call), 1u);
            }
          }
        }
      }
    } else {
      // M5.12: the per-draw static cache decides which visible slots still lack this draw's geometry. Draws fully captured
      // (every visible slot) are not re-issued at all, and the per-frame budget defers the rest to later frames.
      if (direct) {
        const uint64_t base_key =
            ComputeStaticDirectBaseKey(observed, context, call, vertex.hash, /*source_tag=*/0u, nullptr);
        const uint32_t occurrence = g_cube.frame_draw_occurrence[base_key]++;
        draw_key = MixKey64(base_key, occurrence);
      } else {
        draw_key = ComputeStaticIndirectKey(observed, call, vertex.hash, /*source_tag=*/0u);
      }
      uint64_t captured_mask = 0u;
      if (const auto found = g_cube.static_captured_slots.find(draw_key);
          found != g_cube.static_captured_slots.end()) {
        captured_mask = found->second.captured_mask;
        found->second.last_seen_frame = g_render.frame_serial;
        // M6.3: a cache hit refreshes the dynamic-pass dedup map, so static-dedup does not decay as the 64-frame rotation
        // ages out captures that are still valid.
        if (direct && vertex.vs_class == contract::VsClass::Rigid && found->second.mesh_key != 0u && captured_mask != 0u) {
          const uint64_t mesh_key = found->second.mesh_key;
          auto entry = g_cube.static_mesh_current.find(mesh_key);
          if (entry != g_cube.static_mesh_current.end()) {
            entry->second |= captured_mask;
          } else if (g_cube.static_mesh_current.size() < CUBE_MAX_STATIC_MESH_KEYS) {
            g_cube.static_mesh_current.emplace(mesh_key, captured_mask);
          }
        }
      }
      // Issue 1: only visible slots burn in; stale out-of-view exterior slots must not feed newly entered room targets.
      uint64_t candidate_mask = g_cube.visible_slot_mask;
      for (uint64_t remaining = candidate_mask; remaining != 0u; remaining &= remaining - 1u) {
        const uint32_t slot_index = static_cast<uint32_t>(std::countr_zero(remaining));
        if (g_cube.slots[slot_index].clear_pending) candidate_mask &= ~(1ull << slot_index);
      }
      uint64_t needed_mask = candidate_mask;
      if (static_reissue < 2u) {
        needed_mask = candidate_mask & ~captured_mask;
        if (needed_mask == 0u) {
          cube_frame.static_cache_hits += 1u;
          cube_frame.static_settled += 1u;
        }
      }
      if (needed_mask != 0u) {
        query_unsupported_stages();
        context->IAGetPrimitiveTopology(&cube_topology);
        std::array<ID3D11ClassInstance*, 1> pixel_instances = {};
        UINT pixel_instance_count = 1u;
        context->PSGetShader(&game_pixel_shader, pixel_instances.data(), &pixel_instance_count);
        if (pixel_instances[0] != nullptr) {
          pixel_instances[0]->Release();
        }
        if (cube_topology != D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST
            && cube_topology != D3D11_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP) {
          skipped = &cube_frame.skipped_topology;
        } else if (game_geometry_shader_bound) {
          skipped = &cube_frame.skipped_game_geometry_shader;
        } else if (tessellation_bound) {
          skipped = &cube_frame.skipped_tessellation;
        } else if (stream_output_bound) {
          skipped = &cube_frame.skipped_stream_output;
        } else if (pixel_instance_count != 0u) {
          skipped = &cube_frame.skipped_class_instances;
        }
        if (skipped != nullptr) {
          *skipped += 1u;
        } else {
          if (direct) {
            const uint64_t primitives = (cube_topology == D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST
                                             ? call.count / 3u
                                             : (call.count >= 3u ? call.count - 2u : 0u));
            draw_tris = primitives * call.instance_count;
          } else {
            draw_tris = CUBE_STATIC_INDIRECT_EST_TRIS_PER_SLOT;
          }
          if (static_reissue < 2u) {
            bool deferred = false;
            slot_mask =
                SelectBudgetedStaticSlots(needed_mask, draw_tris, CUBE_STATIC_MAX_SLOTS_PER_DRAW, &deferred);
            if (deferred) {
              cube_frame.static_budget_deferred += 1u;
            }
          } else {
            slot_mask = candidate_mask;
          }
        }
      }
    }
    if (slot_mask != 0u && slot_mask != g_cube.uploaded_slot_mask) {
      D3D11_MAPPED_SUBRESOURCE mapped_mask = {};
      if (SUCCEEDED(context->Map(g_cube.slot_list_constants, 0u, D3D11_MAP_WRITE_DISCARD, 0u, &mapped_mask))) {
        CubeSlotListConstants slot_list = {};
        for (uint64_t remaining = slot_mask; remaining != 0u; remaining &= remaining - 1u) {
          slot_list.slots[slot_list.count[0]] = static_cast<uint32_t>(std::countr_zero(remaining));
          slot_list.count[0] += 1u;
        }
        std::memcpy(mapped_mask.pData, &slot_list, sizeof(slot_list));
        context->Unmap(g_cube.slot_list_constants, 0u);
        g_cube.uploaded_slot_mask = slot_mask;
      } else {
        cube_frame.skipped_mask_upload += 1u;
        slot_mask = 0u;
      }
    }
    if (slot_mask != 0u) {
      const auto shadow_slot = static_cast<UINT>(vertex.shadow_cb_slot);
      ID3D11Buffer* game_shadow_constants = nullptr;
      UINT game_shadow_first_constant = 0u;
      UINT game_shadow_constant_count = 0u;
      g_cube.context1->VSGetConstantBuffers1(shadow_slot, 1u, &game_shadow_constants, &game_shadow_first_constant,
                                             &game_shadow_constant_count);
      std::array<ID3D11Buffer*, 2> game_geometry_constants = {};
      context->GSGetConstantBuffers(0u, 2u, game_geometry_constants.data());
      std::array<D3D11_VIEWPORT, D3D11_VIEWPORT_AND_SCISSORRECT_OBJECT_COUNT_PER_PIPELINE> game_viewports = {};
      UINT game_viewport_count = D3D11_VIEWPORT_AND_SCISSORRECT_OBJECT_COUNT_PER_PIPELINE;
      context->RSGetViewports(&game_viewport_count, game_viewports.data());
      ID3D11RasterizerState* game_rasterizer = nullptr;
      context->RSGetState(&game_rasterizer);
      ID3D11DepthStencilState* game_depth_state = nullptr;
      UINT game_stencil_reference = 0u;
      context->OMGetDepthStencilState(&game_depth_state, &game_stencil_reference);
      const D3D11_VIEWPORT cube_viewport = {
          .TopLeftX = 0.f,
          .TopLeftY = 0.f,
          .Width = static_cast<float>(g_cube.applied.resolution),
          .Height = static_cast<float>(g_cube.applied.resolution),
          .MinDepth = 0.f,
          .MaxDepth = 1.f,
      };
      const std::array<ID3D11Buffer*, 2> cube_geometry_constants = {g_cube.light_constants, g_cube.slot_list_constants};
      context->VSSetConstantBuffers(shadow_slot, 1u, &g_cube.identity_shadow_constants);
      context->GSSetConstantBuffers(0u, 2u, cube_geometry_constants.data());
      // Depth-only rasterization for both layers: Light Clearance is the hardware near plane and needs no pixel shader.
      context->PSSetShader(nullptr, nullptr, 0u);
      context->OMSetRenderTargets(0u, nullptr, g_cube.depth_views[(is_dynamic_target ? CUBE_LAYER_DYNAMIC : CUBE_LAYER_STATIC)]);
      context->RSSetViewports(1u, &cube_viewport);
      context->RSSetState(g_cube.rasterizer);
      context->OMSetDepthStencilState(g_cube.depth_state, 0u);
      // Pass p renders list entries p * CUBE_FANOUT_PASS_SLOTS onward with the smallest variant that holds them.
      ID3D11ShaderResourceView* unculled_srv = nullptr;
      ID3D11Buffer* unculled_args_buf = nullptr;
      ID3D11ShaderResourceView* saved_vs_t15 = nullptr;
      const bool is_indirect_draw = (call.kind == DrawKind::INDIRECT || call.kind == DrawKind::INDEXED_INDIRECT);
      if (!is_dynamic_target && is_indirect_draw && call.arguments != nullptr
          && falcom_capture::CurrentFrameDemand().AnyNeedsUnculled()
          && falcom_capture::CanUseUnculledIndirect()) {
        uint32_t unculled_instances = 0u;
        if (falcom_capture::TryResolveUnculledForDraw(call.arguments, &unculled_srv, &unculled_instances)) {
          const uint32_t granted = falcom_capture::TryConsumeUnculledInstances(unculled_instances);
          ID3D11Buffer*& slot_buf = g_cube.unculled_indirect_args_ring[g_cube.unculled_indirect_args_next++ & 15u];
          if (granted > 0u && slot_buf == nullptr) {
            ID3D11Device* native_device = nullptr;
            context->GetDevice(&native_device);
            if (native_device != nullptr) {
              const D3D11_BUFFER_DESC args_desc = {
                  .ByteWidth = 20u,
                  .Usage = D3D11_USAGE_DEFAULT,
                  .MiscFlags = D3D11_RESOURCE_MISC_DRAWINDIRECT_ARGS,
              };
              native_device->CreateBuffer(&args_desc, nullptr, &slot_buf);
              native_device->Release();
            }
          }
          if (granted > 0u && slot_buf != nullptr) {
            const D3D11_BOX src_box = {
                .left = call.arguments_offset,
                .top = 0u,
                .front = 0u,
                .right = call.arguments_offset + (call.kind == DrawKind::INDEXED_INDIRECT ? 20u : 16u),
                .bottom = 1u,
                .back = 1u,
            };
            context->CopySubresourceRegion(slot_buf, 0u, 0u, 0u, 0u, call.arguments, 0u, &src_box);
            const D3D11_BOX inst_box = {.left = 4u, .top = 0u, .front = 0u, .right = 8u, .bottom = 1u, .back = 1u};
            context->UpdateSubresource(slot_buf, 0u, &inst_box, &granted, 0u, 0u);
            context->VSGetShaderResources(15u, 1u, &saved_vs_t15);
            context->VSSetShaderResources(15u, 1u, &unculled_srv);
            unculled_args_buf = slot_buf;
          } else {
            unculled_srv->Release();
            unculled_srv = nullptr;
          }
        }
      }
      const auto listed_slots = static_cast<uint32_t>(std::popcount(slot_mask));
      for (uint32_t pass = 0u; pass * CUBE_FANOUT_PASS_SLOTS < listed_slots; ++pass) {
        const uint32_t pass_slots = std::min(listed_slots - pass * CUBE_FANOUT_PASS_SLOTS, CUBE_FANOUT_PASS_SLOTS);
        size_t size_index = 0u;
        while (CUBE_FANOUT_INSTANCE_COUNTS[size_index] < pass_slots) {
          size_index += 1u;
        }
        ID3D11GeometryShader* fanout_shader = g_cube.fanout_shaders[pass * CUBE_FANOUT_INSTANCE_COUNTS.size() + size_index];
        if (fanout_shader == nullptr) continue;
        context->GSSetShader(fanout_shader, nullptr, 0u);
        if (unculled_args_buf != nullptr) {
          if (call.kind == DrawKind::INDEXED_INDIRECT) {
            context->DrawIndexedInstancedIndirect(unculled_args_buf, 0u);
          } else {
            context->DrawInstancedIndirect(unculled_args_buf, 0u);
          }
        } else {
          issue_draw();
        }
        cube_frame.upper_pass_reissued += (pass != 0u ? 1u : 0u);
      }
      if (unculled_srv != nullptr) {
        context->VSSetShaderResources(15u, 1u, &saved_vs_t15);
        if (saved_vs_t15 != nullptr) saved_vs_t15->Release();
        unculled_srv->Release();
      }

      context->OMSetDepthStencilState(game_depth_state, game_stencil_reference);
      context->RSSetState(game_rasterizer);
      context->RSSetViewports(game_viewport_count, game_viewports.data());
      context->OMSetRenderTargets(
          render_target_slot_count, (render_target_slot_count != 0u ? render_targets.data() : nullptr), depth_view);
      context->PSSetShader(game_pixel_shader, nullptr, 0u);
      context->GSSetConstantBuffers(0u, 2u, game_geometry_constants.data());
      context->GSSetShader(nullptr, nullptr, 0u);
      // A plain VSSetConstantBuffers binding reads back as range (0, 4096); restore it the same way.
      if (game_shadow_first_constant == 0u && game_shadow_constant_count == 4096u) {
        context->VSSetConstantBuffers(shadow_slot, 1u, &game_shadow_constants);
      } else {
        g_cube.context1->VSSetConstantBuffers1(shadow_slot, 1u, &game_shadow_constants, &game_shadow_first_constant,
                                               &game_shadow_constant_count);
      }
      const std::array<IUnknown*, 5> restored = {game_shadow_constants, game_geometry_constants[0], game_geometry_constants[1],
                                                 game_rasterizer, game_depth_state};
      for (auto* object : restored) {
        if (object != nullptr) {
          object->Release();
        }
      }
      if (is_dynamic_target) {
        const uint64_t dynamic_draw_tris =
            (direct ? (cube_topology == D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST
                           ? call.count / 3u
                           : (call.count >= 3u ? call.count - 2u : 0u))
                          * call.instance_count
                    : CUBE_STATIC_INDIRECT_EST_TRIS_PER_SLOT);
        cube_frame.dynamic_slot_tris += dynamic_draw_tris * static_cast<uint64_t>(std::popcount(slot_mask));
        cube_frame.dynamic_reissued += 1u;
      } else {
        cube_frame.static_reissued += 1u;
        const bool rigid_direct = direct && vertex.vs_class == contract::VsClass::Rigid;
        const uint64_t mesh_key = (rigid_direct ? ComputeDirectMeshKey(context, call, vertex.hash, true) : 0u);
        RecordStaticCaptureIssued(draw_key, slot_mask, draw_tris, mesh_key, false);
        cube_frame.static_light_view_slot_tris += draw_tris * static_cast<uint64_t>(std::popcount(slot_mask));
        // The slots this rigid mesh now occupies in CUBE_LAYER_STATIC: the dynamic x3 pass skips them.
        if (rigid_direct) {
          auto entry = g_cube.static_mesh_current.find(mesh_key);
          if (entry != g_cube.static_mesh_current.end()) {
            entry->second |= slot_mask;
          } else if (g_cube.static_mesh_current.size() < CUBE_MAX_STATIC_MESH_KEYS) {
            g_cube.static_mesh_current.emplace(mesh_key, slot_mask);
          }
        }
      }
    }
    if (game_pixel_shader != nullptr) {
      game_pixel_shader->Release();
    }
    cube_frame.cpu_ms += std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - cube_start).count();
  }
  // M5.12 Issue 1: opaque rigid camera-view G-buffer draws are unprojected by CubeFanoutCameraGS into CUBE_LAYER_STATIC, so
  // interior walls and floors the game's own shadow passes omit still block point lights.
  if (gbuffer_static_candidate && gbuffer_draw) {
    const auto cube_start = std::chrono::steady_clock::now();
    auto& cube_frame = g_cube.frame;
    const auto add_gbuffer_cpu_ms = [&cube_frame, cube_start]() {
      cube_frame.cpu_ms += std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - cube_start).count();
    };
    // Step A: cheap cache hit and dynamic-x3 exclusion, before any further D3D11 query.
    uint64_t draw_key = 0u;
    if (direct) {
      uint64_t geom_key = 0u;
      const uint64_t base_key =
          ComputeStaticDirectBaseKey(observed, context, call, vertex.hash, /*source_tag=*/1u, &geom_key);
      if (g_cube.dynamic_rigid_geom_current.contains(geom_key) || g_cube.dynamic_rigid_geom_previous.contains(geom_key)) {
        cube_frame.gbuffer_static_skipped_dynamic_x3 += 1u;
        add_gbuffer_cpu_ms();
        return;
      }
      const uint32_t occurrence = g_cube.frame_draw_occurrence[base_key]++;
      draw_key = MixKey64(base_key, occurrence);
    } else {
      draw_key = ComputeStaticIndirectKey(observed, call, vertex.hash, /*source_tag=*/2u);
    }
    uint64_t captured_mask = 0u;
    if (const auto found = g_cube.static_captured_slots.find(draw_key);
        found != g_cube.static_captured_slots.end()) {
      captured_mask = found->second.captured_mask;
      found->second.last_seen_frame = g_render.frame_serial;
    }
    uint64_t candidate_mask = g_cube.visible_slot_mask;
    for (uint64_t remaining = candidate_mask; remaining != 0u; remaining &= remaining - 1u) {
      const uint32_t slot_index = static_cast<uint32_t>(std::countr_zero(remaining));
      if (g_cube.slots[slot_index].clear_pending) candidate_mask &= ~(1ull << slot_index);
    }
    uint64_t needed_mask = candidate_mask;
    if (static_reissue < 2u) {
      needed_mask = candidate_mask & ~captured_mask;
      if (needed_mask == 0u) {
        cube_frame.gbuffer_static_cache_hits += 1u;
        cube_frame.static_cache_hits += 1u;
        add_gbuffer_cpu_ms();
        return;
      }
    }
    // Step B0: cheap budget and topology gates before the Step B COM state queries.
    uint64_t draw_tris = CUBE_STATIC_INDIRECT_EST_TRIS_PER_SLOT;
    uint64_t slot_mask = needed_mask;
    bool budget_deferred = false;
    if (!direct && static_reissue < 2u) {
      slot_mask = SelectBudgetedStaticSlots(needed_mask, draw_tris, CUBE_STATIC_MAX_SLOTS_PER_DRAW, &budget_deferred);
      if (slot_mask == 0u) {
        if (budget_deferred) {
          cube_frame.static_budget_deferred += 1u;
        }
        add_gbuffer_cpu_ms();
        return;
      }
    }
    D3D11_PRIMITIVE_TOPOLOGY gbuffer_topology = D3D11_PRIMITIVE_TOPOLOGY_UNDEFINED;
    context->IAGetPrimitiveTopology(&gbuffer_topology);
    if (gbuffer_topology != D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST
        && gbuffer_topology != D3D11_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP) {
      cube_frame.skipped_topology += 1u;
      add_gbuffer_cpu_ms();
      return;
    }
    if (direct) {
      const uint64_t primitives = (gbuffer_topology == D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST
                                       ? call.count / 3u
                                       : (call.count >= 3u ? call.count - 2u : 0u));
      draw_tris = primitives * call.instance_count;
      if (static_reissue < 2u) {
        slot_mask = SelectBudgetedStaticSlots(needed_mask, draw_tris, CUBE_STATIC_MAX_SLOTS_PER_DRAW, &budget_deferred);
        if (slot_mask == 0u) {
          if (budget_deferred) {
            cube_frame.static_budget_deferred += 1u;
          }
          add_gbuffer_cpu_ms();
          return;
        }
      }
    }
    // Step B: full admission checks on a cache miss with a non-empty budgeted slot mask.
    ID3D11DepthStencilState* game_depth_state = nullptr;
    UINT game_stencil_reference = 0u;
    context->OMGetDepthStencilState(&game_depth_state, &game_stencil_reference);
    ID3D11BlendState* game_blend_state = nullptr;
    FLOAT blend_factor[4] = {};
    UINT sample_mask = 0u;
    context->OMGetBlendState(&game_blend_state, blend_factor, &sample_mask);
    ID3D11GeometryShader* game_geometry_shader = nullptr;
    context->GSGetShader(&game_geometry_shader, nullptr, nullptr);
    ID3D11HullShader* game_hull_shader = nullptr;
    context->HSGetShader(&game_hull_shader, nullptr, nullptr);
    ID3D11DomainShader* game_domain_shader = nullptr;
    context->DSGetShader(&game_domain_shader, nullptr, nullptr);
    std::array<ID3D11Buffer*, D3D11_SO_BUFFER_SLOT_COUNT> stream_output_targets = {};
    context->SOGetTargets(D3D11_SO_BUFFER_SLOT_COUNT, stream_output_targets.data());
    bool stream_output_bound = false;
    for (auto* target : stream_output_targets) {
      if (target == nullptr) continue;
      stream_output_bound = true;
      target->Release();
    }
    ID3D11PixelShader* game_pixel_shader = nullptr;
    std::array<ID3D11ClassInstance*, 1> pixel_instances = {};
    UINT pixel_instance_count = 1u;
    context->PSGetShader(&game_pixel_shader, pixel_instances.data(), &pixel_instance_count);
    if (pixel_instances[0] != nullptr) {
      pixel_instances[0]->Release();
    }
    ID3D11Buffer* scene_cb = nullptr;
    UINT scene_first_constant = 0u;
    UINT scene_constant_count = 0u;
    if (vertex.scene_cb_slot >= 0) {
      g_cube.context1->VSGetConstantBuffers1(static_cast<UINT>(vertex.scene_cb_slot), 1u, &scene_cb, &scene_first_constant,
                                             &scene_constant_count);
    }
    const auto release_gbuffer_state = [&]() {
      std::array<IUnknown*, 5> held = {game_geometry_shader, game_hull_shader, game_domain_shader, game_pixel_shader,
                                       game_depth_state};
      for (auto* object : held) {
        if (object != nullptr) {
          object->Release();
        }
      }
      if (scene_cb != nullptr) {
        scene_cb->Release();
      }
    };
    bool depth_ok = true;
    if (game_depth_state != nullptr) {
      D3D11_DEPTH_STENCIL_DESC depth_desc = {};
      game_depth_state->GetDesc(&depth_desc);
      depth_ok = depth_desc.DepthEnable != FALSE && depth_desc.DepthWriteMask == D3D11_DEPTH_WRITE_MASK_ALL;
    }
    bool blend_ok = true;
    if (game_blend_state != nullptr) {
      D3D11_BLEND_DESC blend_desc = {};
      game_blend_state->GetDesc(&blend_desc);
      blend_ok = blend_desc.RenderTarget[0].BlendEnable == FALSE;
      game_blend_state->Release();
    }
    uint32_t* gbuffer_skip = nullptr;
    if (!depth_ok || !blend_ok) {
      gbuffer_skip = &cube_frame.gbuffer_static_skipped_depth_blend;
    } else if (game_geometry_shader != nullptr) {
      gbuffer_skip = &cube_frame.skipped_game_geometry_shader;
    } else if (game_hull_shader != nullptr || game_domain_shader != nullptr) {
      gbuffer_skip = &cube_frame.skipped_tessellation;
    } else if (stream_output_bound) {
      gbuffer_skip = &cube_frame.skipped_stream_output;
    } else if (pixel_instance_count != 0u) {
      gbuffer_skip = &cube_frame.skipped_class_instances;
    } else if (scene_cb == nullptr || (scene_constant_count != 4096u && scene_constant_count < 24u)) {
      gbuffer_skip = &cube_frame.gbuffer_static_skipped_no_scene_cb;
    }
    if (gbuffer_skip != nullptr) {
      *gbuffer_skip += 1u;
      release_gbuffer_state();
      add_gbuffer_cpu_ms();
      return;
    }
    if (budget_deferred) {
      cube_frame.static_budget_deferred += 1u;
    }
    if (slot_mask == 0u) {
      release_gbuffer_state();
      add_gbuffer_cpu_ms();
      return;
    }
    // Step C: save state, re-issue the draw through CubeFanoutCameraGS in <=32-slot chunks, restore exactly.
    std::array<ID3D11Buffer*, 3> saved_gs_constants = {};
    std::array<UINT, 3> saved_gs_first_constant = {};
    std::array<UINT, 3> saved_gs_constant_count = {};
    g_cube.context1->GSGetConstantBuffers1(0u, 3u, saved_gs_constants.data(), saved_gs_first_constant.data(),
                                           saved_gs_constant_count.data());
    std::array<D3D11_VIEWPORT, D3D11_VIEWPORT_AND_SCISSORRECT_OBJECT_COUNT_PER_PIPELINE> game_viewports = {};
    UINT game_viewport_count = D3D11_VIEWPORT_AND_SCISSORRECT_OBJECT_COUNT_PER_PIPELINE;
    context->RSGetViewports(&game_viewport_count, game_viewports.data());
    ID3D11RasterizerState* game_rasterizer = nullptr;
    context->RSGetState(&game_rasterizer);
    const D3D11_VIEWPORT cube_viewport = {
        .TopLeftX = 0.f,
        .TopLeftY = 0.f,
        .Width = static_cast<float>(g_cube.applied.resolution),
        .Height = static_cast<float>(g_cube.applied.resolution),
        .MinDepth = 0.f,
        .MaxDepth = 1.f,
    };
    const std::array<ID3D11Buffer*, 2> cube_geometry_constants = {g_cube.light_constants, g_cube.slot_list_constants};
    context->GSSetConstantBuffers(0u, 2u, cube_geometry_constants.data());
    if (scene_first_constant == 0u && scene_constant_count == 4096u) {
      context->GSSetConstantBuffers(2u, 1u, &scene_cb);
    } else {
      g_cube.context1->GSSetConstantBuffers1(2u, 1u, &scene_cb, &scene_first_constant, &scene_constant_count);
    }
    context->PSSetShader(nullptr, nullptr, 0u);
    context->OMSetRenderTargets(0u, nullptr, g_cube.depth_views[CUBE_LAYER_STATIC]);
    context->RSSetViewports(1u, &cube_viewport);
    context->RSSetState(g_cube.rasterizer);
    context->OMSetDepthStencilState(g_cube.depth_state, 0u);
    uint64_t issued_mask = 0u;
    uint64_t remaining_mask = slot_mask;
    for (uint32_t pass_index = 0u; remaining_mask != 0u; ++pass_index) {
      uint64_t chunk_mask = 0u;
      uint32_t chunk_count = 0u;
      while (remaining_mask != 0u && chunk_count < CUBE_FANOUT_PASS_SLOTS) {
        const uint64_t bit = remaining_mask & (~remaining_mask + 1u);
        chunk_mask |= bit;
        remaining_mask &= remaining_mask - 1u;
        chunk_count += 1u;
      }
      if (chunk_mask != g_cube.uploaded_slot_mask) {
        D3D11_MAPPED_SUBRESOURCE mapped_mask = {};
        if (FAILED(context->Map(g_cube.slot_list_constants, 0u, D3D11_MAP_WRITE_DISCARD, 0u, &mapped_mask))) {
          cube_frame.skipped_mask_upload += 1u;
          break;
        }
        CubeSlotListConstants slot_list = {};
        for (uint64_t remaining = chunk_mask; remaining != 0u; remaining &= remaining - 1u) {
          slot_list.slots[slot_list.count[0]] = static_cast<uint32_t>(std::countr_zero(remaining));
          slot_list.count[0] += 1u;
        }
        std::memcpy(mapped_mask.pData, &slot_list, sizeof(slot_list));
        context->Unmap(g_cube.slot_list_constants, 0u);
        g_cube.uploaded_slot_mask = chunk_mask;
      }
      size_t camera_size_index = 0u;
      while (camera_size_index < CUBE_FANOUT_INSTANCE_COUNTS.size()
             && CUBE_FANOUT_INSTANCE_COUNTS[camera_size_index] < chunk_count) {
        camera_size_index += 1u;
      }
      ID3D11GeometryShader* camera_fanout_shader =
          (camera_size_index < CUBE_FANOUT_INSTANCE_COUNTS.size() ? g_cube.camera_fanout_shaders[camera_size_index]
                                                                 : nullptr);
      if (camera_fanout_shader == nullptr) break;
      context->GSSetShader(camera_fanout_shader, nullptr, 0u);
      issue_draw();
      issued_mask |= chunk_mask;
      if (pass_index > 0u) {
        cube_frame.upper_pass_reissued += 1u;
      }
    }
    context->OMSetDepthStencilState(game_depth_state, game_stencil_reference);
    context->RSSetState(game_rasterizer);
    context->RSSetViewports(game_viewport_count, game_viewports.data());
    context->OMSetRenderTargets(
        render_target_slot_count, (render_target_slot_count != 0u ? render_targets.data() : nullptr), depth_view);
    context->PSSetShader(game_pixel_shader, nullptr, 0u);
    for (UINT index = 0u; index < 3u; ++index) {
      // A plain GSSetConstantBuffers binding reads back as range (0, 4096); restore it the same way.
      if (saved_gs_constants[index] == nullptr
          || (saved_gs_first_constant[index] == 0u && saved_gs_constant_count[index] == 4096u)) {
        context->GSSetConstantBuffers(index, 1u, &saved_gs_constants[index]);
      } else {
        g_cube.context1->GSSetConstantBuffers1(index, 1u, &saved_gs_constants[index], &saved_gs_first_constant[index],
                                               &saved_gs_constant_count[index]);
      }
    }
    context->GSSetShader(nullptr, nullptr, 0u);
    if (issued_mask != 0u) {
      RecordStaticCaptureIssued(draw_key, issued_mask, draw_tris, /*mesh_key=*/0u, true);
      cube_frame.gbuffer_static_slot_tris += draw_tris * static_cast<uint64_t>(std::popcount(issued_mask));
      cube_frame.gbuffer_static_reissued += 1u;
    }
    release_gbuffer_state();
    if (game_rasterizer != nullptr) {
      game_rasterizer->Release();
    }
    for (auto* constant_buffer : saved_gs_constants) {
      if (constant_buffer != nullptr) {
        constant_buffer->Release();
      }
    }
    add_gbuffer_cpu_ms();
  }
  if (!g_render.diagnostics) return;

  if (!shadow_candidate && !gbuffer_draw) {
    EndRun(context);
    return;
  }

  uint64_t triangles = 0u;
  if (direct) {
    D3D11_PRIMITIVE_TOPOLOGY topology = D3D11_PRIMITIVE_TOPOLOGY_UNDEFINED;
    context->IAGetPrimitiveTopology(&topology);
    uint64_t primitives = 0u;
    switch (topology) {
      case D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST:
        primitives = call.count / 3u;
        break;
      case D3D11_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP:
        primitives = (call.count >= 3u ? call.count - 2u : 0u);
        break;
      default:
        frame.non_triangle_draws += 1u;
        break;
    }
    triangles = primitives * call.instance_count;
  }

  if (gbuffer_draw) {
    EndRun(context);
    auto& gbuffer = frame.gbuffer;
    gbuffer.draws += 1u;
    if (!direct) {
      gbuffer.indirect_draws += 1u;
    }
    if (skinned) {
      gbuffer.skinned_draws += 1u;
    }
    if (alpha_tested) {
      gbuffer.alpha_tested_draws += 1u;
    }
    gbuffer.triangles += triangles;
    if (std::ranges::find(gbuffer.vertex_hashes, vertex.hash) == gbuffer.vertex_hashes.end()) {
      gbuffer.vertex_hashes.push_back(vertex.hash);
    }
    return;
  }

  D3D11_VIEWPORT viewport = {};
  UINT viewport_count = 1u;
  context->RSGetViewports(&viewport_count, &viewport);
  const auto depth_key = static_cast<uint64_t>(reinterpret_cast<uintptr_t>(depth_view));
  auto group_it = std::ranges::find_if(frame.groups, [&](const GroupStats& group) {
    return group.depth_view == depth_key && group.viewport_x == viewport.TopLeftX && group.viewport_y == viewport.TopLeftY
           && group.viewport_width == viewport.Width && group.viewport_height == viewport.Height;
  });
  if (group_it == frame.groups.end()) {
    if (frame.groups.size() >= MAX_GROUPS) {
      frame.group_overflow_draws += 1u;
      EndRun(context);
      return;
    }
    GroupStats group = {
        .depth_view = depth_key,
        .viewport_x = viewport.TopLeftX,
        .viewport_y = viewport.TopLeftY,
        .viewport_width = viewport.Width,
        .viewport_height = viewport.Height,
        .first_draw = ordinal,
    };
    D3D11_DEPTH_STENCIL_VIEW_DESC view_desc = {};
    depth_view->GetDesc(&view_desc);
    group.depth_format = static_cast<uint32_t>(view_desc.Format);
    switch (view_desc.ViewDimension) {
      case D3D11_DSV_DIMENSION_TEXTURE2DARRAY:
        group.first_slice = view_desc.Texture2DArray.FirstArraySlice;
        group.slice_count = view_desc.Texture2DArray.ArraySize;
        break;
      case D3D11_DSV_DIMENSION_TEXTURE2DMSARRAY:
        group.first_slice = view_desc.Texture2DMSArray.FirstArraySlice;
        group.slice_count = view_desc.Texture2DMSArray.ArraySize;
        break;
      default:
        break;
    }
    ID3D11Resource* depth_resource = nullptr;
    depth_view->GetResource(&depth_resource);
    if (depth_resource != nullptr) {
      D3D11_RESOURCE_DIMENSION dimension = D3D11_RESOURCE_DIMENSION_UNKNOWN;
      depth_resource->GetType(&dimension);
      if (dimension == D3D11_RESOURCE_DIMENSION_TEXTURE2D) {
        D3D11_TEXTURE2D_DESC texture_desc = {};
        static_cast<ID3D11Texture2D*>(depth_resource)->GetDesc(&texture_desc);
        group.resource_format = static_cast<uint32_t>(texture_desc.Format);
        group.width = texture_desc.Width;
        group.height = texture_desc.Height;
        group.array_size = texture_desc.ArraySize;
        group.sample_count = texture_desc.SampleDesc.Count;
      }
      depth_resource->Release();
    }
    frame.groups.push_back(std::move(group));
    group_it = std::prev(frame.groups.end());
  }
  const auto group_index = static_cast<uint32_t>(std::distance(frame.groups.begin(), group_it));
  GroupStats& group = *group_it;
  group.last_draw = ordinal;
  group.draws += 1u;
  if (!direct) {
    group.indirect_draws += 1u;
  }
  switch (vertex.view) {
    case contract::VsView::Light:
      group.light_view_draws += 1u;
      group.light_view_triangles += triangles;
      break;
    case contract::VsView::Camera:
      group.camera_view_draws += 1u;
      break;
    default:
      group.other_view_draws += 1u;
      break;
  }
  if (alpha_tested) {
    group.alpha_tested_draws += 1u;
  }
  if (pixel_pipeline == 0u) {
    group.null_pixel_draws += 1u;
  }
  if (skinned) {
    group.skinned_draws += 1u;
  }
  if (render_target_count != 0u) {
    group.render_target_draws += 1u;
  }
  group.triangles += triangles;
  if (direct) {
    group.instances += call.instance_count;
  }
  if (vertex_known && std::ranges::find(group.vertex_hashes, vertex.hash) == group.vertex_hashes.end()) {
    group.vertex_hashes.push_back(vertex.hash);
  }
  if (light_view && vertex.shadow_cb_slot >= 0) {
    ID3D11Buffer* shadow_buffer = nullptr;
    context->VSGetConstantBuffers(static_cast<UINT>(vertex.shadow_cb_slot), 1u, &shadow_buffer);
    if (shadow_buffer != nullptr) {
      const auto shadow_key = static_cast<uint64_t>(reinterpret_cast<uintptr_t>(shadow_buffer));
      shadow_buffer->Release();
      if (std::ranges::find(group.shadow_buffers, shadow_key) == group.shadow_buffers.end()) {
        group.shadow_buffers.push_back(shadow_key);
      }
    }
  }

  if (light_view) {
    auto row = std::ranges::find(frame.vertex_rows, vertex.hash, &VertexRow::hash);
    if (row == frame.vertex_rows.end() && frame.vertex_rows.size() < MAX_VERTEX_ROWS) {
      frame.vertex_rows.push_back(VertexRow{.hash = vertex.hash, .vs_class = vertex.vs_class, .shadow_cb_slot = vertex.shadow_cb_slot, .cube_compatible = vertex.cube_compatible});
      row = std::prev(frame.vertex_rows.end());
    }
    if (row != frame.vertex_rows.end()) {
      row->draws += 1u;
      row->triangles += triangles;
      row->group_mask |= (1u << group_index);
      row->has_probe_source = vertex.probe_source != nullptr;
      row->probe_create_attempted = vertex.probe_create_attempted;
      row->probe_ready = vertex.probe_shader != nullptr;
      row->probe_create_result = vertex.probe_create_result;
    }
    if (direct) {
      frame.light_view_direct_draws += 1u;
      // Same vertex shader, buffer and range: the same mesh drawn into another group.
      const uint64_t mesh_key = ComputeDirectMeshKey(context, call, vertex.hash, false);
      if (auto found = g_render.mesh_group_masks.find(mesh_key); found != g_render.mesh_group_masks.end()) {
        found->second |= (1u << group_index);
      } else if (g_render.mesh_group_masks.size() < MAX_DUPLICATE_KEYS) {
        g_render.mesh_group_masks.emplace(mesh_key, 1u << group_index);
      } else {
        frame.duplicate_keys_capped = true;
      }
    }
  }

  auto& slot = g_render.timing_slots[g_render.timing_slot];
  if (slot.open) {
    if (g_render.run_open && g_render.run_group != group_index) {
      EndRun(context);
    }
    if (!g_render.run_open && slot.run_count < MAX_RUNS) {
      const uint32_t run = slot.run_count;
      slot.run_count += 1u;
      slot.run_group[run] = group_index;
      context->End(slot.run_begin[run]);
      context->Begin(slot.run_statistics[run]);
      g_render.run_open = true;
      g_render.run_group = group_index;
    } else if (!g_render.run_open) {
      frame.run_overflow_draws += 1u;
    }
  }

  if (!light_view || !frame.probe_frame) return;
  auto& probe = frame.probe;
  const auto group_limit = static_cast<uint32_t>(g_probe_group_limit);
  if (group_limit != 0u && group_index >= group_limit) {
    probe.skipped_group_filter += 1u;
    return;
  }
  if (vertex.probe_source == nullptr) {
    probe.skipped_no_position += 1u;
    return;
  }
  if (!direct && call.indirect_draw_count != 1u) {
    probe.skipped_multi_draw_indirect += 1u;
    return;
  }
  query_unsupported_stages();
  if (game_geometry_shader_bound) {
    probe.skipped_game_geometry_shader += 1u;
    return;
  }
  if (tessellation_bound) {
    probe.skipped_tessellation += 1u;
    return;
  }
  if (stream_output_bound) {
    probe.skipped_stream_output += 1u;
    return;
  }

  ID3D11GeometryShader* probe_shader = vertex.probe_shader;
  if (probe_shader == nullptr) {
    if (vertex.probe_create_attempted) {
      probe.skipped_create_failed += 1u;
      return;
    }
    auto* native_device = reinterpret_cast<ID3D11Device*>(static_cast<uintptr_t>(device->get_native()));  // NOLINT(performance-no-int-to-ptr)
    const ProbeSource& source = *vertex.probe_source;
    const D3D11_SO_DECLARATION_ENTRY position_entry = {
        .Stream = 0u,
        .SemanticName = source.position_semantic.c_str(),
        .SemanticIndex = source.position_semantic_index,
        .StartComponent = 0u,
        .ComponentCount = 4u,
        .OutputSlot = 0u,
    };
    const UINT position_stride = 16u;
    const HRESULT create_result = native_device->CreateGeometryShaderWithStreamOutput(
        source.bytecode.data(), source.bytecode.size(), &position_entry, 1u, &position_stride, 1u,
        D3D11_SO_NO_RASTERIZED_STREAM, nullptr, &probe_shader);
    if (FAILED(create_result)) {
      probe_shader = nullptr;
    }
    {
      std::unique_lock lock(g_shaders.mutex);
      if (auto found = g_shaders.vertex.find(vertex_pipeline); found != g_shaders.vertex.end()) {
        found->second.probe_create_attempted = true;
        found->second.probe_create_result = create_result;
        found->second.probe_shader = probe_shader;
      } else if (probe_shader != nullptr) {
        // The vertex shader was destroyed meanwhile; the probe shader stays valid until the next present releases it.
        g_shaders.retired_probe_shaders.push_back(probe_shader);
      }
    }
    if (probe_shader == nullptr) {
      probe.skipped_create_failed += 1u;
      return;
    }
  }

  const auto probe_start = std::chrono::steady_clock::now();
  const uint32_t fanout = std::clamp(static_cast<uint32_t>(g_probe_fanout), 1u, MAX_PROBE_FANOUT);
  context->GSSetShader(probe_shader, nullptr, 0u);
  for (uint32_t repeat = 0u; repeat < fanout; ++repeat) {
    issue_draw();
  }
  context->GSSetShader(nullptr, nullptr, 0u);
  ID3D11GeometryShader* restored_shader = nullptr;
  context->GSGetShader(&restored_shader, nullptr, nullptr);
  if (restored_shader != nullptr) {
    restored_shader->Release();
    probe.restore_errors += 1u;
  }
  probe.issued += fanout;
  group.probe_draws += fanout;
  frame.probe_cpu_ms += std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - probe_start).count();
}

inline void OnObservedDraw(falcom_capture::ObservedDraw* observed) {
  if (observed == nullptr) return;
  const auto& call = observed->call;
  ObserveDraw(observed, DrawCall{
                            .kind = static_cast<DrawKind>(call.kind),
                            .count = call.count,
                            .instance_count = call.instance_count,
                            .first = call.first,
                            .vertex_offset = call.vertex_offset,
                            .first_instance = call.first_instance,
                            .arguments = call.arguments,
                            .arguments_offset = call.arguments_offset,
                            .indirect_draw_count = call.indirect_draw_count,
                        });
}

// M5.9a: creates TileBitmaskCS and its typed uint bitmask once; without them (or on any failure) the readback copies the
// whole t12 buffer instead. Immediate context only, like OnLightingDraw.
inline bool EnsureTileBitmaskResources(ID3D11Device* native_device) {
  if (g_render.tile_bitmask_shader != nullptr) return true;
  if (g_render.tile_bitmask_attempted) return false;
  g_render.tile_bitmask_attempted = true;
  renodx::utils::directx::Initialize();
  if (renodx::utils::directx::pD3DCompile == nullptr) {
    g_render.tile_bitmask_failed = true;
    return false;
  }
  ID3DBlob* code = nullptr;
  ID3DBlob* errors = nullptr;
  const HRESULT result = renodx::utils::directx::pD3DCompile(
      TILE_BITMASK_SHADER_SOURCE, std::strlen(TILE_BITMASK_SHADER_SOURCE), "extended_shadows_tile_bitmask", nullptr, nullptr,
      "TileBitmaskCS", "cs_5_0", D3DCOMPILE_OPTIMIZATION_LEVEL3, 0u, &code, &errors);
  std::string failure;
  if (FAILED(result)) {
    std::string message;
    if (errors != nullptr) {
      message.assign(static_cast<const char*>(errors->GetBufferPointer()), errors->GetBufferSize());
    }
    failure = std::format("TileBitmaskCS compile failed: 0x{:08X} {}", static_cast<uint32_t>(result), message);
  }
  if (errors != nullptr) {
    errors->Release();
  }
  const auto release = [](IUnknown* object) {
    if (object != nullptr) {
      object->Release();
    }
  };
  if (failure.empty()) {
    if (FAILED(native_device->CreateComputeShader(code->GetBufferPointer(), code->GetBufferSize(), nullptr,
                                                  &g_render.tile_bitmask_shader))) {
      failure = "CreateComputeShader (tile bitmask) failed";
    }
  }
  release(code);
  if (failure.empty()) {
    const D3D11_BUFFER_DESC buffer_desc = {
        .ByteWidth = COMPACT_BITMASK_BYTES,
        .Usage = D3D11_USAGE_DEFAULT,
        .BindFlags = D3D11_BIND_UNORDERED_ACCESS,
        .CPUAccessFlags = 0u,
        .MiscFlags = 0u,
        .StructureByteStride = 0u,
    };
    if (FAILED(native_device->CreateBuffer(&buffer_desc, nullptr, &g_render.tile_bitmask_buffer))) {
      failure = "CreateBuffer (tile bitmask) failed";
    }
  }
  if (failure.empty()) {
    D3D11_UNORDERED_ACCESS_VIEW_DESC uav_desc = {};
    uav_desc.Format = DXGI_FORMAT_R32_UINT;
    uav_desc.ViewDimension = D3D11_UAV_DIMENSION_BUFFER;
    uav_desc.Buffer.FirstElement = 0u;
    uav_desc.Buffer.NumElements = COMPACT_BITMASK_WORDS;
    uav_desc.Buffer.Flags = 0u;
    if (FAILED(native_device->CreateUnorderedAccessView(g_render.tile_bitmask_buffer, &uav_desc, &g_render.tile_bitmask_uav))) {
      failure = "CreateUnorderedAccessView (tile bitmask) failed";
    }
  }
  if (!failure.empty()) {
    release(g_render.tile_bitmask_uav);
    release(g_render.tile_bitmask_buffer);
    release(g_render.tile_bitmask_shader);
    g_render.tile_bitmask_uav = nullptr;
    g_render.tile_bitmask_buffer = nullptr;
    g_render.tile_bitmask_shader = nullptr;
    g_render.tile_bitmask_failed = true;
    renodx::utils::log::i("[extended-shadows] compact tile bitmask CS unavailable, falling back to full t12 readback: ", failure);
    return false;
  }
  return true;
}

// Called first in the game lighting draw (OnBeforeLightingShaderDraw). M2: when g_cube_supported is set (the lighting
// shader declares LIGHTING_CUBE_DEPTH_REGISTER and LIGHTING_CUBE_LIGHTS_REGISTER) and Point Light Shadows has a light,
// binds the merged cube depth array and CubeLightConstants to the pixel stage and returns true; OnLightingDrawn restores the
// game's bindings. Every Light Readback interval, also copies t11 dynamicLights_g, t12 lightIndices_g and b0
// cb_scene to a free staging slot. OnPresent maps them later.
inline bool OnLightingDraw(reshade::api::command_list* cmd_list) {
  if (!g_active.load(std::memory_order_relaxed)) return false;
  auto* device = cmd_list->get_device();
  if (device->get_api() != reshade::api::device_api::d3d11) return false;
  auto* context = reinterpret_cast<ID3D11DeviceContext*>(static_cast<uintptr_t>(cmd_list->get_native()));  // NOLINT(performance-no-int-to-ptr)
  if (context->GetType() != D3D11_DEVICE_CONTEXT_IMMEDIATE) {
    g_deferred_lighting_draws.fetch_add(1u, std::memory_order_relaxed);
    return false;
  }
  const bool cube_shadows_bound = g_cube_supported && g_cube_enabled >= 0.5f && g_cube_apply_enabled >= 0.5f
                                  && g_cube.created && g_cube.active_slots != 0u;
  if (cube_shadows_bound) {
    // A lighting draw whose on_drawn never ran still holds the game's bindings from before it; keep those.
    if (!g_cube.lighting_bound) {
      context->PSGetShaderResources(LIGHTING_CUBE_DEPTH_REGISTER, 1u, &g_cube.lighting_saved_view);
      context->PSGetShaderResources(LIGHTING_CUBE_RECORD_SLOT_REGISTER, 1u, &g_cube.lighting_saved_record_slot_view);
      context->PSGetSamplers(LIGHTING_CUBE_CMP_SAMPLER_REGISTER, 1u, &g_cube.lighting_saved_cmp_sampler);
      g_cube.context1->PSGetConstantBuffers1(LIGHTING_CUBE_LIGHTS_REGISTER, 1u, &g_cube.lighting_saved_constants,
                                             &g_cube.lighting_saved_first_constant, &g_cube.lighting_saved_constant_count);
      g_cube.lighting_bound = true;
    } else {
      // The last draw's t43 is still bound: unbind it before CubeRecordSlotCS writes its buffer through u1 (M5.9d).
      ID3D11ShaderResourceView* null_srv = nullptr;
      context->PSSetShaderResources(LIGHTING_CUBE_RECORD_SLOT_REGISTER, 1u, &null_srv);
    }
    // M5.9d: rebuild the t11 record index -> cube slot table from the live t11 buffer, before contact_local and the
    // lighting draw read it at t43.
    g_cube.record_slot_valid = false;
    ID3D11ShaderResourceView* t11_srv = nullptr;
    context->PSGetShaderResources(falcom_world::game_lights::kLightingLightsRegister, 1u, &t11_srv);
    if (g_cube.record_slot_shader != nullptr && g_cube.record_slot_uav != nullptr && g_cube.record_slot_srv != nullptr
        && t11_srv != nullptr) {
      ID3D11Resource* t11_resource = nullptr;
      t11_srv->GetResource(&t11_resource);
      D3D11_RESOURCE_DIMENSION t11_dimension = D3D11_RESOURCE_DIMENSION_UNKNOWN;
      if (t11_resource != nullptr) {
        t11_resource->GetType(&t11_dimension);
      }
      auto* t11_buffer = (t11_dimension == D3D11_RESOURCE_DIMENSION_BUFFER ? static_cast<ID3D11Buffer*>(t11_resource) : nullptr);
      D3D11_BUFFER_DESC t11_desc = {};
      if (t11_buffer != nullptr) {
        t11_buffer->GetDesc(&t11_desc);
      }
      if (t11_buffer != nullptr && t11_desc.StructureByteStride == sizeof(falcom_world::game_lights::LightParamCpu)
          && t11_desc.ByteWidth >= sizeof(falcom_world::game_lights::LightParamCpu)) {
        ID3D11ComputeShader* saved_cs = nullptr;
        std::array<ID3D11ClassInstance*, 1> cs_instances = {};
        UINT cs_instance_count = 1u;
        context->CSGetShader(&saved_cs, cs_instances.data(), &cs_instance_count);
        if (cs_instances[0] != nullptr) {
          cs_instances[0]->Release();
        }
        if (cs_instance_count == 0u) {
          ID3D11ShaderResourceView* saved_srv = nullptr;
          ID3D11UnorderedAccessView* saved_uav = nullptr;
          ID3D11Buffer* saved_constants = nullptr;
          UINT saved_first_constant = 0u;
          UINT saved_constant_count = 0u;
          context->CSGetShaderResources(1u, 1u, &saved_srv);
          context->CSGetUnorderedAccessViews(1u, 1u, &saved_uav);
          g_cube.context1->CSGetConstantBuffers1(0u, 1u, &saved_constants, &saved_first_constant, &saved_constant_count);
          context->CSSetShader(g_cube.record_slot_shader, nullptr, 0u);
          context->CSSetShaderResources(1u, 1u, &t11_srv);
          context->CSSetUnorderedAccessViews(1u, 1u, &g_cube.record_slot_uav, nullptr);
          context->CSSetConstantBuffers(0u, 1u, &g_cube.light_constants);
          context->Dispatch(CUBE_RECORD_SLOT_CAPACITY / 64u, 1u, 1u);
          const UINT keep_counter = static_cast<UINT>(-1);
          context->CSSetUnorderedAccessViews(1u, 1u, &saved_uav, &keep_counter);
          context->CSSetShaderResources(1u, 1u, &saved_srv);
          // A plain CSSetConstantBuffers binding reads back as range (0, 4096); restore it the same way.
          if (saved_constants == nullptr || (saved_first_constant == 0u && saved_constant_count == 4096u)) {
            context->CSSetConstantBuffers(0u, 1u, &saved_constants);
          } else {
            g_cube.context1->CSSetConstantBuffers1(0u, 1u, &saved_constants, &saved_first_constant, &saved_constant_count);
          }
          context->CSSetShader(saved_cs, nullptr, 0u);
          const std::array<IUnknown*, 4> restored = {saved_cs, saved_srv, saved_uav, saved_constants};
          for (auto* object : restored) {
            if (object != nullptr) {
              object->Release();
            }
          }
          g_cube.record_slot_valid = true;
        } else if (saved_cs != nullptr) {
          saved_cs->Release();
        }
      }
      if (t11_buffer != nullptr) {
        t11_buffer->Release();
      } else if (t11_resource != nullptr) {
        t11_resource->Release();
      }
    }
    if (t11_srv != nullptr) {
      t11_srv->Release();
    }
    context->PSSetShaderResources(LIGHTING_CUBE_DEPTH_REGISTER, 1u, &g_cube.depth_srv);
    context->PSSetConstantBuffers(LIGHTING_CUBE_LIGHTS_REGISTER, 1u, &g_cube.light_constants);
    ID3D11ShaderResourceView* const record_slot_srv = (g_cube.record_slot_valid ? g_cube.record_slot_srv : nullptr);
    context->PSSetShaderResources(LIGHTING_CUBE_RECORD_SLOT_REGISTER, 1u, &record_slot_srv);
    context->PSSetSamplers(LIGHTING_CUBE_CMP_SAMPLER_REGISTER, 1u, &g_cube.cmp_sampler);
    g_cube.frame.lighting_binds += 1u;
  }
  if (g_render.lights_captured_this_frame || (g_render.frame_serial % LightReadbackInterval()) != 0u) return cube_shadows_bound;
  g_render.lights_captured_this_frame = true;
  const HookTimer hook_timer{};
  SceneLayout layout;
  {
    std::shared_lock lock(g_shaders.mutex);
    layout = g_shaders.scene_layout;
  }
  if (!layout.known) {
    g_render.lights.status = "lighting layout unknown: no pixel shader declares t11 dynamicLights_g, t12 lightIndices_g and cb_scene";
    return cube_shadows_bound;
  }
  const auto free_slot = std::ranges::find(g_render.light_slots, false, &LightSlot::pending);
  if (free_slot == g_render.light_slots.end()) {
    g_render.light_readback_busy += 1u;
    return cube_shadows_bound;
  }
  const auto buffer_of = [](ID3D11ShaderResourceView* view) -> ID3D11Buffer* {
    if (view == nullptr) return nullptr;
    ID3D11Resource* resource = nullptr;
    view->GetResource(&resource);
    if (resource == nullptr) return nullptr;
    D3D11_RESOURCE_DIMENSION dimension = D3D11_RESOURCE_DIMENSION_UNKNOWN;
    resource->GetType(&dimension);
    if (dimension == D3D11_RESOURCE_DIMENSION_BUFFER) return static_cast<ID3D11Buffer*>(resource);
    resource->Release();
    return nullptr;
  };
  std::array<ID3D11ShaderResourceView*, 2> light_views = {};
  context->PSGetShaderResources(falcom_world::game_lights::kLightingLightsRegister, 2u, light_views.data());
  ID3D11Buffer* scene_buffer = nullptr;
  UINT scene_first_constant = 0u;
  UINT scene_constant_count = 0u;
  // cb_scene may be bound as a range of a larger buffer (D3D11.1); read its first constant so the offsets line up.
  ID3D11DeviceContext1* context1 = nullptr;
  if (SUCCEEDED(context->QueryInterface(IID_PPV_ARGS(&context1)))) {
    context1->PSGetConstantBuffers1(falcom_world::contract::kSceneCbSlot, 1u, &scene_buffer, &scene_first_constant,
                                    &scene_constant_count);
    context1->Release();
  } else {
    context->PSGetConstantBuffers(falcom_world::contract::kSceneCbSlot, 1u, &scene_buffer);
  }
  const std::array<ID3D11Buffer*, 3> sources = {buffer_of(light_views[0]), buffer_of(light_views[1]), scene_buffer};
  auto& slot = *free_slot;
  const std::array<ID3D11Buffer**, 3> staging = {&slot.lights, &slot.tiles, &slot.scene};
  const std::array<uint32_t*, 3> staging_bytes = {&slot.lights_bytes, &slot.tiles_bytes, &slot.scene_bytes};
  std::array<D3D11_BUFFER_DESC, 3> source_descs = {};
  auto* native_device = reinterpret_cast<ID3D11Device*>(static_cast<uintptr_t>(device->get_native()));  // NOLINT(performance-no-int-to-ptr)
  const char* failure = nullptr;
  for (size_t index = 0u; index < sources.size(); ++index) {
    if (sources[index] == nullptr) {
      failure = "the lighting draw has no t11, t12 or b0 buffer bound";
      break;
    }
    sources[index]->GetDesc(&source_descs[index]);
    if (index < 2u && source_descs[index].ByteWidth > MAX_READBACK_BYTES) {
      failure = "a lighting buffer exceeds the 8 MB readback limit";
      break;
    }
  }
  // M5.9a: cb_scene is copied as the subrange OnPresent reads, starting at the first constant of its bound range, so the
  // staging slot holds exactly those bytes at offset 0.
  const uint32_t scene_offset = scene_first_constant * 16u;
  uint32_t scene_copy_bytes =
      (std::max({layout.cascade_count_known ? layout.cascade_count_offset + 4u : 0u,
                 layout.split_distance_offset + layout.split_distance_count * 4u, layout.view_inverse_offset + 48u,
                 layout.view_proj_known ? layout.view_proj_offset + 64u : 0u})
       + 15u)
      & ~15u;
  if (failure == nullptr && (scene_copy_bytes == 0u || scene_offset >= source_descs[2].ByteWidth)) {
    failure = "the lighting draw's cb_scene does not hold the scene constants";
  }
  if (failure == nullptr) {
    scene_copy_bytes = std::min(scene_copy_bytes, source_descs[2].ByteWidth - scene_offset);
    if ((scene_copy_bytes & 15u) != 0u || scene_copy_bytes > MAX_READBACK_BYTES) {
      failure = "the cb_scene subrange is not a 16-byte multiple within the 8 MB readback limit";
    }
  }
  const uint32_t record_count = (source_descs[0].StructureByteStride == sizeof(falcom_world::game_lights::LightParamCpu)
                                     ? source_descs[0].ByteWidth / source_descs[0].StructureByteStride
                                     : 0u);
  const uint32_t tile_count = (source_descs[1].StructureByteStride == sizeof(falcom_world::game_lights::LightIndexDataCpu)
                                   ? source_descs[1].ByteWidth / source_descs[1].StructureByteStride
                                   : 0u);
  bool use_compact =
      failure == nullptr && !g_render.diagnostics && light_views[1] != nullptr
      && source_descs[0].StructureByteStride == sizeof(falcom_world::game_lights::LightParamCpu)
      && source_descs[1].StructureByteStride == sizeof(falcom_world::game_lights::LightIndexDataCpu)
      && record_count <= COMPACT_BITMASK_MAX_RECORDS && EnsureTileBitmaskResources(native_device);
  if (use_compact) {
    // TileBitmaskCS runs before the staging copies: it reads t12 as bound on the pixel stage and writes the 512-byte
    // bitmask buffer, which is then copied instead of every tile. CS state is saved and restored around the dispatch.
    ID3D11ComputeShader* saved_cs = nullptr;
    std::array<ID3D11ClassInstance*, 1> cs_instances = {};
    UINT cs_instance_count = 1u;
    context->CSGetShader(&saved_cs, cs_instances.data(), &cs_instance_count);
    if (cs_instances[0] != nullptr) {
      cs_instances[0]->Release();
    }
    if (cs_instance_count != 0u) {
      if (saved_cs != nullptr) {
        saved_cs->Release();
      }
      use_compact = false;
    } else {
      ID3D11ShaderResourceView* saved_cs_srv0 = nullptr;
      ID3D11UnorderedAccessView* saved_cs_uav0 = nullptr;
      context->CSGetShaderResources(0u, 1u, &saved_cs_srv0);
      context->CSGetUnorderedAccessViews(0u, 1u, &saved_cs_uav0);
      const UINT zero_clear[4] = {0u, 0u, 0u, 0u};
      context->ClearUnorderedAccessViewUint(g_render.tile_bitmask_uav, zero_clear);
      if (tile_count != 0u) {
        context->CSSetShader(g_render.tile_bitmask_shader, nullptr, 0u);
        context->CSSetShaderResources(0u, 1u, &light_views[1]);
        context->CSSetUnorderedAccessViews(0u, 1u, &g_render.tile_bitmask_uav, nullptr);
        context->Dispatch((tile_count + 63u) / 64u, 1u, 1u);
      }
      const UINT keep_counter = static_cast<UINT>(-1);
      context->CSSetUnorderedAccessViews(0u, 1u, &saved_cs_uav0, &keep_counter);
      context->CSSetShaderResources(0u, 1u, &saved_cs_srv0);
      context->CSSetShader(saved_cs, nullptr, 0u);
      const std::array<IUnknown*, 3> restored = {saved_cs, saved_cs_srv0, saved_cs_uav0};
      for (auto* object : restored) {
        if (object != nullptr) {
          object->Release();
        }
      }
    }
  }
  if (failure == nullptr) {
    const std::array<uint32_t, 3> needed_bytes = {
        source_descs[0].ByteWidth, (use_compact ? COMPACT_BITMASK_BYTES : source_descs[1].ByteWidth), scene_copy_bytes};
    for (size_t index = 0u; index < staging.size(); ++index) {
      if (*staging[index] != nullptr && *staging_bytes[index] == needed_bytes[index]) continue;
      if (*staging[index] != nullptr) {
        (*staging[index])->Release();
        *staging[index] = nullptr;
        *staging_bytes[index] = 0u;
      }
      // Readback form of the DirectX SDK BasicCompute11 sample: the needed size with staging usage.
      const D3D11_BUFFER_DESC staging_desc = {
          .ByteWidth = needed_bytes[index],
          .Usage = D3D11_USAGE_STAGING,
          .BindFlags = 0u,
          .CPUAccessFlags = D3D11_CPU_ACCESS_READ,
          .MiscFlags = 0u,
          .StructureByteStride = 0u,
      };
      if (FAILED(native_device->CreateBuffer(&staging_desc, nullptr, staging[index]))) {
        *staging[index] = nullptr;
        failure = "staging buffer creation failed";
        break;
      }
      *staging_bytes[index] = staging_desc.ByteWidth;
    }
  }
  if (failure == nullptr) {
    context->CopyResource(slot.lights, sources[0]);
    context->CopyResource(slot.tiles, (use_compact ? g_render.tile_bitmask_buffer : sources[1]));
    const D3D11_BOX scene_box = {
        .left = scene_offset,
        .top = 0u,
        .front = 0u,
        .right = scene_offset + scene_copy_bytes,
        .bottom = 1u,
        .back = 1u,
    };
    context->CopySubresourceRegion(slot.scene, 0u, 0u, 0u, 0u, sources[2], 0u, &scene_box);
    slot.compact_tiles = use_compact;
    slot.tile_count = tile_count;
    slot.light_stride = source_descs[0].StructureByteStride;
    slot.tile_stride = source_descs[1].StructureByteStride;
    slot.layout = layout;
    slot.frame_serial = g_render.frame_serial;
    slot.pending = true;
  } else {
    g_render.lights.status = failure;
  }
  for (auto* source : sources) {
    if (source != nullptr) {
      source->Release();
    }
  }
  for (auto* view : light_views) {
    if (view != nullptr) {
      view->Release();
    }
  }
  return cube_shadows_bound;
}

inline void BeginLightingDrawTiming(reshade::api::command_list* cmd_list) {
  if (!g_active.load(std::memory_order_relaxed) || cmd_list == nullptr) return;
  auto& slot = g_render.gpu_timing_slots[g_render.gpu_timing_slot];
  if (!slot.open || slot.lighting_timed || g_render.lighting_timing_open) return;
  auto* context = reinterpret_cast<ID3D11DeviceContext*>(static_cast<uintptr_t>(cmd_list->get_native()));  // NOLINT(performance-no-int-to-ptr)
  if (context->GetType() != D3D11_DEVICE_CONTEXT_IMMEDIATE) return;
  context->End(slot.lighting_begin);
  g_render.lighting_timing_open = true;
}

inline void EndLightingDrawTiming(reshade::api::command_list* cmd_list) {
  if (!g_render.lighting_timing_open || cmd_list == nullptr) return;
  auto& slot = g_render.gpu_timing_slots[g_render.gpu_timing_slot];
  if (!slot.open) {
    g_render.lighting_timing_open = false;
    return;
  }
  auto* context = reinterpret_cast<ID3D11DeviceContext*>(static_cast<uintptr_t>(cmd_list->get_native()));  // NOLINT(performance-no-int-to-ptr)
  if (context->GetType() != D3D11_DEVICE_CONTEXT_IMMEDIATE) return;
  context->End(slot.lighting_end);
  slot.lighting_timed = true;
  g_render.lighting_timing_open = false;
}

inline void BeginLocalContactTiming(reshade::api::command_list* cmd_list) {
  if (!g_active.load(std::memory_order_relaxed) || cmd_list == nullptr) return;
  auto& slot = g_render.gpu_timing_slots[g_render.gpu_timing_slot];
  if (!slot.open || slot.local_contact_timed || g_render.local_contact_timing_open) return;
  auto* context = reinterpret_cast<ID3D11DeviceContext*>(static_cast<uintptr_t>(cmd_list->get_native()));  // NOLINT(performance-no-int-to-ptr)
  if (context->GetType() != D3D11_DEVICE_CONTEXT_IMMEDIATE) return;
  context->End(slot.local_contact_begin);
  g_render.local_contact_timing_open = true;
}

inline void EndLocalContactTiming(reshade::api::command_list* cmd_list) {
  if (!g_render.local_contact_timing_open || cmd_list == nullptr) return;
  auto& slot = g_render.gpu_timing_slots[g_render.gpu_timing_slot];
  if (!slot.open) {
    g_render.local_contact_timing_open = false;
    return;
  }
  auto* context = reinterpret_cast<ID3D11DeviceContext*>(static_cast<uintptr_t>(cmd_list->get_native()));  // NOLINT(performance-no-int-to-ptr)
  if (context->GetType() != D3D11_DEVICE_CONTEXT_IMMEDIATE) return;
  context->End(slot.local_contact_end);
  slot.local_contact_timed = true;
  g_render.local_contact_timing_open = false;
}

// on_drawn of a lighting draw that OnLightingDraw bound the cube shadows for: restores the game's pixel-stage bindings,
// so the cube depth array is no longer a shader resource when the next shadow pass binds its slices as depth targets.
inline void OnLightingDrawn(reshade::api::command_list* cmd_list) {
  EndLightingDrawTiming(cmd_list);
  if (!g_cube.lighting_bound) return;
  auto* context = reinterpret_cast<ID3D11DeviceContext*>(static_cast<uintptr_t>(cmd_list->get_native()));  // NOLINT(performance-no-int-to-ptr)
  if (context->GetType() != D3D11_DEVICE_CONTEXT_IMMEDIATE) return;
  context->PSSetShaderResources(LIGHTING_CUBE_DEPTH_REGISTER, 1u, &g_cube.lighting_saved_view);
  context->PSSetShaderResources(LIGHTING_CUBE_RECORD_SLOT_REGISTER, 1u, &g_cube.lighting_saved_record_slot_view);
  context->PSSetSamplers(LIGHTING_CUBE_CMP_SAMPLER_REGISTER, 1u, &g_cube.lighting_saved_cmp_sampler);
  g_cube.record_slot_valid = false;
  // A plain PSSetConstantBuffers binding reads back as range (0, 4096); restore it the same way.
  if (g_cube.lighting_saved_constants == nullptr
      || (g_cube.lighting_saved_first_constant == 0u && g_cube.lighting_saved_constant_count == 4096u)) {
    context->PSSetConstantBuffers(LIGHTING_CUBE_LIGHTS_REGISTER, 1u, &g_cube.lighting_saved_constants);
  } else {
    g_cube.context1->PSSetConstantBuffers1(LIGHTING_CUBE_LIGHTS_REGISTER, 1u, &g_cube.lighting_saved_constants,
                                           &g_cube.lighting_saved_first_constant, &g_cube.lighting_saved_constant_count);
  }
  if (g_cube.lighting_saved_view != nullptr) {
    g_cube.lighting_saved_view->Release();
  }
  if (g_cube.lighting_saved_record_slot_view != nullptr) {
    g_cube.lighting_saved_record_slot_view->Release();
  }
  if (g_cube.lighting_saved_cmp_sampler != nullptr) {
    g_cube.lighting_saved_cmp_sampler->Release();
  }
  if (g_cube.lighting_saved_constants != nullptr) {
    g_cube.lighting_saved_constants->Release();
  }
  g_cube.lighting_saved_view = nullptr;
  g_cube.lighting_saved_record_slot_view = nullptr;
  g_cube.lighting_saved_cmp_sampler = nullptr;
  g_cube.lighting_saved_constants = nullptr;
  g_cube.lighting_saved_first_constant = 0u;
  g_cube.lighting_saved_constant_count = 0u;
  g_cube.lighting_bound = false;
}

// Present: closes the frame's queries, reads finished timing and light slots without waiting, publishes a snapshot,
// and opens the next frame. A falling edge of both Enable Diagnostics and Cube Shadow Maps releases everything.
inline void OnPresent(
    reshade::api::command_queue* queue,
    reshade::api::swapchain* swapchain,
    const reshade::api::rect* source_rect,
    const reshade::api::rect* dest_rect,
    uint32_t dirty_rect_count,
    const reshade::api::rect* dirty_rects) {
  (void)swapchain;
  (void)source_rect;
  (void)dest_rect;
  (void)dirty_rect_count;
  (void)dirty_rects;
  const bool was_active = g_active.load(std::memory_order_relaxed);
  const bool want_diagnostics = g_diag_enabled >= 0.5f;
  const bool want_cube = g_cube_supported && g_cube_enabled >= 0.5f;
  const bool want_gpu_timing = g_cube_gpu_timing_enabled >= 0.5f;
  const bool want_active = want_diagnostics || want_cube || want_gpu_timing;
  bool has_pending_static_slot = false;
  if (want_cube && g_cube.created && g_cube.visible_slot_mask != 0u) {
    for (uint64_t remaining = g_cube.visible_slot_mask; remaining != 0u; remaining &= remaining - 1u) {
      const CubeSlot& cube_slot = g_cube.slots[std::countr_zero(remaining)];
      if (cube_slot.static_draws_captured == 0u || cube_slot.gbuffer_refresh_pending) {
        has_pending_static_slot = true;
        break;
      }
    }
  }
  const bool ext_static_fill_active = want_cube && g_cube.created
      && (g_cube.frame.static_budget_deferred > 0u || has_pending_static_slot);
  falcom_capture::PublishExtShadowsDemand(want_cube, ext_static_fill_active);
  if (!was_active && !want_active) return;
  if (queue == nullptr) return;
  auto* device = queue->get_device();
  if (device->get_api() != reshade::api::device_api::d3d11) return;
  auto* immediate = queue->get_immediate_command_list();
  if (immediate == nullptr) return;
  auto* context = reinterpret_cast<ID3D11DeviceContext*>(static_cast<uintptr_t>(immediate->get_native()));  // NOLINT(performance-no-int-to-ptr)
  const auto present_start = std::chrono::steady_clock::now();

  if (was_active) {
    EndRun(context);
    auto& open_slot = g_render.timing_slots[g_render.timing_slot];
    if (open_slot.open) {
      context->End(open_slot.frame_end);
      context->End(open_slot.disjoint);
      open_slot.open = false;
      open_slot.pending = true;
    }
  }
  if (!want_active) {
    g_active.store(false, std::memory_order_relaxed);
    ReleaseResources();
    std::unique_lock lock(g_published.mutex);
    g_published.snapshot = Snapshot{};
    g_published.version += 1u;
    return;
  }

  std::vector<ID3D11GeometryShader*> retired_probe_shaders;
  {
    std::unique_lock lock(g_shaders.mutex);
    retired_probe_shaders.swap(g_shaders.retired_probe_shaders);
  }
  for (auto* shader : retired_probe_shaders) {
    shader->Release();
  }
  bool force_publish = false;
  if (g_reset_requested.exchange(false, std::memory_order_relaxed)) {
    g_render.timing = TimingStats{};
    g_cube.timing = CubeTimingStats{};
    g_render.gpu_timing = GpuTimingStats{};
    g_render.hitch_log = CubeHitchLog{};
    g_render.hitch_frame = CubeHitchFrameScratch{};
    g_cube.rate_epoch_time = present_start;
    g_cube.rate_epoch_initialized = true;
    g_cube.rate_epoch_slot_clears = g_cube.slot_clears;
    g_cube.rate_epoch_evictions = g_cube.evictions;
    g_cube.rate_epoch_static_slot_refreshes = g_cube.static_slot_refreshes;
    // M5.10 P6: refresh the cached panel text on the next published frame.
    force_publish = true;
  }
  auto& timing = g_render.timing;
  const auto blend = [](float* average, double value, uint32_t samples) {
    *average = (samples == 0u ? static_cast<float>(value) : *average + ((static_cast<float>(value) - *average) * EMA_WEIGHT));
  };
  const auto read_timestamp = [context](ID3D11Query* query) -> uint64_t {
    UINT64 value = 0u;
    if (context->GetData(query, &value, sizeof(value), D3D11_ASYNC_GETDATA_DONOTFLUSH) != S_OK) return 0u;
    return value;
  };
  const auto accumulate_statistics = [context](D3D11_QUERY_DATA_PIPELINE_STATISTICS* total, ID3D11Query* query) {
    D3D11_QUERY_DATA_PIPELINE_STATISTICS statistics = {};
    if (context->GetData(query, &statistics, sizeof(statistics), D3D11_ASYNC_GETDATA_DONOTFLUSH) != S_OK) return;
    total->IAVertices += statistics.IAVertices;
    total->IAPrimitives += statistics.IAPrimitives;
    total->VSInvocations += statistics.VSInvocations;
    total->GSInvocations += statistics.GSInvocations;
    total->GSPrimitives += statistics.GSPrimitives;
    total->CInvocations += statistics.CInvocations;
    total->CPrimitives += statistics.CPrimitives;
    total->PSInvocations += statistics.PSInvocations;
  };

  if (was_active) {
    for (auto& slot : g_render.timing_slots) {
      if (!slot.pending) continue;
      D3D11_QUERY_DATA_TIMESTAMP_DISJOINT disjoint = {};
      const HRESULT disjoint_result = context->GetData(slot.disjoint, &disjoint, sizeof(disjoint), D3D11_ASYNC_GETDATA_DONOTFLUSH);
      if (disjoint_result == S_FALSE) continue;
      slot.pending = false;
      if (disjoint_result != S_OK || disjoint.Disjoint || disjoint.Frequency == 0u) {
        timing.disjoint_frames += 1u;
        continue;
      }
      const double ticks_to_ms = 1000.0 / static_cast<double>(disjoint.Frequency);
      const uint64_t frame_begin = read_timestamp(slot.frame_begin);
      const uint64_t frame_end = read_timestamp(slot.frame_end);
      double shadow_ms = 0.0;
      std::array<double, MAX_GROUPS> group_ms = {};
      D3D11_QUERY_DATA_PIPELINE_STATISTICS statistics = {};
      for (uint32_t run = 0u; run < slot.run_count; ++run) {
        const uint64_t run_begin = read_timestamp(slot.run_begin[run]);
        const uint64_t run_end = read_timestamp(slot.run_end[run]);
        if (run_begin != 0u && run_end > run_begin) {
          const double run_ms = static_cast<double>(run_end - run_begin) * ticks_to_ms;
          shadow_ms += run_ms;
          group_ms[slot.run_group[run]] += run_ms;
        }
        accumulate_statistics(&statistics, slot.run_statistics[run]);
      }
      TimingSeries& series = (slot.probe_frame ? timing.probe : timing.baseline);
      blend(&series.shadow_ms_ema, shadow_ms, series.samples);
      series.shadow_ms_peak = std::max(series.shadow_ms_peak, static_cast<float>(shadow_ms));
      if (frame_begin != 0u && frame_end > frame_begin) {
        blend(&series.frame_ms_ema, static_cast<double>(frame_end - frame_begin) * ticks_to_ms, series.samples);
      }
      for (uint32_t group = 0u; group < MAX_GROUPS; ++group) {
        blend(&series.group_ms_ema[group], group_ms[group], series.samples);
      }
      series.statistics = statistics;
      series.samples += 1u;
    }

    for (auto& slot : g_render.light_slots) {
      if (!slot.pending) continue;
      const std::array<ID3D11Buffer*, 3> staging = {slot.lights, slot.tiles, slot.scene};
      std::array<D3D11_MAPPED_SUBRESOURCE, 3> mapped = {};
      std::array<bool, 3> is_mapped = {};
      HRESULT map_result = S_OK;
      for (size_t index = 0u; index < staging.size(); ++index) {
        map_result = context->Map(staging[index], 0u, D3D11_MAP_READ, D3D11_MAP_FLAG_DO_NOT_WAIT, &mapped[index]);
        if (FAILED(map_result)) break;
        is_mapped[index] = true;
      }
      namespace game_lights = falcom_world::game_lights;
      LightStats stats = {
          .status = "ok",
          .frame_serial = slot.frame_serial,
          .lighting_shader_hash = slot.layout.lighting_shader_hash,
          .record_stride = slot.light_stride,
          .tile_stride = slot.tile_stride,
      };
      const bool layout_matches = slot.light_stride == sizeof(game_lights::LightParamCpu)
                                  && slot.tile_stride == sizeof(game_lights::LightIndexDataCpu)
                                  && (!slot.compact_tiles || slot.tiles_bytes == COMPACT_BITMASK_BYTES);
      if (SUCCEEDED(map_result) && layout_matches) {
        const auto* records = static_cast<const game_lights::LightParamCpu*>(mapped[0].pData);
        const auto* scene = static_cast<const uint8_t*>(mapped[2].pData);
        stats.record_count = slot.lights_bytes / static_cast<uint32_t>(sizeof(game_lights::LightParamCpu));
        falcom_capture::PublishSceneLights(slot.frame_serial, records, stats.record_count);
        // Bit 0: a tile lists the record as a point light. Bit 1: as a spot light.
        std::vector<uint8_t> referenced(stats.record_count, 0u);
        uint64_t point_references = 0u;
        if (slot.compact_tiles) {
          // M5.9a: TileBitmaskCS already walked every tile, so a set bit is a point-light reference. Tile statistics that
          // only the full t12 readback can produce stay zero here; they are kept when Diagnostics is on.
          stats.tile_count = slot.tile_count;
          const auto* bitmask = static_cast<const uint32_t*>(mapped[1].pData);
          for (uint32_t word = 0u; word < COMPACT_BITMASK_WORDS; ++word) {
            for (uint32_t bits = bitmask[word]; bits != 0u; bits &= bits - 1u) {
              const uint32_t light_index = (word << 5u) + static_cast<uint32_t>(std::countr_zero(bits));
              if (light_index < stats.record_count) {
                referenced[light_index] |= 1u;
              }
            }
          }
        } else {
          const auto* tiles = static_cast<const game_lights::LightIndexDataCpu*>(mapped[1].pData);
          stats.tile_count = slot.tiles_bytes / static_cast<uint32_t>(sizeof(game_lights::LightIndexDataCpu));
          for (uint32_t tile_index = 0u; tile_index < stats.tile_count; ++tile_index) {
            const auto& tile = tiles[tile_index];
            const uint32_t point_count = std::min(tile.point_count, static_cast<uint32_t>(std::size(tile.point_indices)));
            const uint32_t spot_count = std::min(tile.spot_count, static_cast<uint32_t>(std::size(tile.spot_indices)));
            stats.max_points_per_tile = std::max(stats.max_points_per_tile, point_count);
            stats.max_spots_per_tile = std::max(stats.max_spots_per_tile, spot_count);
            if (point_count != 0u) {
              stats.nonempty_point_tiles += 1u;
              point_references += point_count;
            }
            for (uint32_t entry = 0u; entry < point_count; ++entry) {
              const int32_t light_index = tile.point_indices[entry];
              if (light_index >= 0 && static_cast<uint32_t>(light_index) < stats.record_count) {
                referenced[light_index] |= 1u;
              }
            }
            for (uint32_t entry = 0u; entry < spot_count; ++entry) {
              const int32_t light_index = tile.spot_indices[entry];
              if (light_index >= 0 && static_cast<uint32_t>(light_index) < stats.record_count) {
                referenced[light_index] |= 2u;
              }
            }
          }
          if (stats.nonempty_point_tiles != 0u) {
            stats.average_points_per_nonempty_tile =
                static_cast<float>(static_cast<double>(point_references) / static_cast<double>(stats.nonempty_point_tiles));
          }
        }
        const uint32_t scene_end = std::max({slot.layout.cascade_count_known ? slot.layout.cascade_count_offset + 4u : 0u,
                                              slot.layout.split_distance_offset + slot.layout.split_distance_count * 4u,
                                              slot.layout.view_inverse_offset + 48u,
                                              slot.layout.view_proj_known ? slot.layout.view_proj_offset + 64u : 0u});
        stats.scene_valid = scene_end <= slot.scene_bytes;
        std::array<std::array<float, 4>, 6> frustum_planes = {};
        uint32_t frustum_plane_count = 0u;
        bool frustum_valid = false;
        if (stats.scene_valid) {
          const uint8_t* scene_base = scene;
          if (slot.layout.cascade_count_known) {
            std::memcpy(&stats.cascade_count, scene_base + slot.layout.cascade_count_offset, sizeof(int32_t));
          }
          std::memcpy(stats.split_distance.data(), scene_base + slot.layout.split_distance_offset,
                      sizeof(float) * slot.layout.split_distance_count);
          // viewInv_g is column-major: the camera position (_m30, _m31, _m32) is the w of its first three registers.
          // Its view z axis is their z.
          std::memcpy(&stats.camera_position[0], scene_base + slot.layout.view_inverse_offset + 12u, sizeof(float));
          std::memcpy(&stats.camera_position[1], scene_base + slot.layout.view_inverse_offset + 28u, sizeof(float));
          std::memcpy(&stats.camera_position[2], scene_base + slot.layout.view_inverse_offset + 44u, sizeof(float));
          std::memcpy(&stats.camera_back[0], scene_base + slot.layout.view_inverse_offset + 8u, sizeof(float));
          std::memcpy(&stats.camera_back[1], scene_base + slot.layout.view_inverse_offset + 24u, sizeof(float));
          std::memcpy(&stats.camera_back[2], scene_base + slot.layout.view_inverse_offset + 40u, sizeof(float));
          if (slot.layout.view_proj_known) {
            std::array<float, 16> view_proj = {};
            std::memcpy(view_proj.data(), scene_base + slot.layout.view_proj_offset, sizeof(view_proj));
            frustum_valid = std::ranges::all_of(view_proj, [](float value) { return std::isfinite(value); });
            for (uint32_t plane_index = 0u; frustum_valid && plane_index < 6u; ++plane_index) {
              std::array<float, 4> plane = {};
              if (plane_index == 4u) {
                std::memcpy(plane.data(), &view_proj[8u], sizeof(plane));
              } else if (plane_index == 5u) {
                for (uint32_t element = 0u; element < 4u; ++element) {
                  plane[element] = view_proj[12u + element] - view_proj[8u + element];
                }
              } else {
                const uint32_t column = plane_index >> 1u;
                const float sign = ((plane_index & 1u) == 0u ? 1.f : -1.f);
                for (uint32_t element = 0u; element < 4u; ++element) {
                  plane[element] = view_proj[12u + element] + sign * view_proj[column * 4u + element];
                }
              }
              const float plane_length = std::hypot(plane[0], plane[1], plane[2]);
              if (plane_length > 1e-6f) {
                for (auto& coefficient : plane) {
                  coefficient /= plane_length;
                }
                frustum_planes[frustum_plane_count] = plane;
                frustum_plane_count += 1u;
              } else if (plane_index < 4u || plane[3] < 0.f) {
                frustum_valid = false;
              }
            }
          }
        }
        std::vector<std::array<float, 3>> positions(stats.record_count);
        std::vector<ListedLight> point_lights;
        for (uint32_t light_index = 0u; light_index < stats.record_count; ++light_index) {
          const auto& record = records[light_index];
          positions[light_index] = {record.pos[0], record.pos[1], record.pos[2]};
          const float color_max = std::max({record.color[0], record.color[1], record.color[2]});
          if (record.radius > 0.f && color_max > 0.f) {
            stats.lit_records += 1u;
            if (referenced[light_index] == 0u && stats.scene_valid) {
              const std::array<float, 3> offset = {record.pos[0] - stats.camera_position[0], record.pos[1] - stats.camera_position[1],
                                                   record.pos[2] - stats.camera_position[2]};
              stats.off_tile_lit_records += 1u;
              if (offset[0] * stats.camera_back[0] + offset[1] * stats.camera_back[1] + offset[2] * stats.camera_back[2] > record.radius) {
                stats.off_tile_behind_camera += 1u;
              }
              stats.off_tile_nearest = std::min(stats.off_tile_nearest, std::hypot(offset[0], offset[1], offset[2]));
            }
          }
          if ((referenced[light_index] & 2u) != 0u) {
            stats.spot_lights += 1u;
            if (record.shadowmap_index >= 0) {
              stats.spot_lights_with_shadow += 1u;
            }
          }
          if ((referenced[light_index] & 1u) == 0u) continue;
          stats.point_lights += 1u;
          if (record.shadowmap_index >= 0) {
            stats.point_lights_with_shadow += 1u;
          }
          if (light_index < g_render.previous_light_positions.size()) {
            const auto& previous = g_render.previous_light_positions[light_index];
            if (std::hypot(record.pos[0] - previous[0], record.pos[1] - previous[1], record.pos[2] - previous[2]) > MOVED_DISTANCE) {
              stats.moved_points += 1u;
            }
          }
          const float distance = (stats.scene_valid
                                      ? std::hypot(record.pos[0] - stats.camera_position[0], record.pos[1] - stats.camera_position[1],
                                                   record.pos[2] - stats.camera_position[2])
                                      : -1.f);
          if (stats.scene_valid) {
            for (size_t band = 0u; band < NEAR_DISTANCES.size(); ++band) {
              if (distance <= NEAR_DISTANCES[band]) {
                stats.points_within[band] += 1u;
              }
            }
          }
          point_lights.push_back(ListedLight{
              .index = static_cast<int32_t>(light_index),
              .distance = distance,
              .radius = record.radius,
              .color_max = color_max,
              .shadowmap_index = record.shadowmap_index,
              .position = {record.pos[0], record.pos[1], record.pos[2]},
          });
        }
        // Extended Shadows M1.1/M3.1/M5.4: cube light selection from the newest readback. A slot keeps its light (position
        // within CUBE_MATCH_DISTANCE; the far plane stays the radius at assignment), else follows the nearest light within
        // CUBE_MOVE_DISTANCE, slots seen last readback first (once missed, only a light of its own radius). A missed slot is
        // retained until taken, or released after CUBE_MOVING_RELEASE_READBACKS readbacks if it ever moved. A light takes a
        // free slot of the Local Light Budget at any distance, or the occupied slot with the largest gap (distance - radius)
        // when its own gap is at least CUBE_REPLACE_MARGIN smaller. Assigning or moving a slot clears only its faces.
        // M5.5: distances and gaps here are from the lookahead camera (CUBE_LOOKAHEAD_*), for candidates and slots alike.
        if (g_cube.created && stats.scene_valid && slot.frame_serial >= g_render.lights.frame_serial) {
          uint64_t cleared_slots_this_present = 0u;
          const auto camera_time = std::chrono::steady_clock::now();
          const float camera_seconds = std::chrono::duration<float>(camera_time - g_cube.lookahead_camera_time).count();
          if (!g_cube.lookahead_camera_tracked || camera_seconds > CUBE_LOOKAHEAD_MAX_INTERVAL_SECONDS) {
            g_cube.lookahead_velocity = {};
            g_cube.lookahead_camera_position = stats.camera_position;
            g_cube.lookahead_camera_time = camera_time;
            g_cube.lookahead_camera_tracked = true;
          } else if (camera_seconds >= CUBE_LOOKAHEAD_MIN_INTERVAL_SECONDS) {
            const std::array<float, 3> camera_velocity = {
                (stats.camera_position[0] - g_cube.lookahead_camera_position[0]) / camera_seconds,
                (stats.camera_position[1] - g_cube.lookahead_camera_position[1]) / camera_seconds,
                (stats.camera_position[2] - g_cube.lookahead_camera_position[2]) / camera_seconds,
            };
            if (std::hypot(camera_velocity[0], camera_velocity[1], camera_velocity[2]) > CUBE_LOOKAHEAD_CUT_SPEED) {
              g_cube.lookahead_velocity = {};
            } else {
              const float smoothing = 1.f - std::exp(-camera_seconds / CUBE_LOOKAHEAD_SMOOTHING_SECONDS);
              for (size_t axis = 0u; axis < 3u; ++axis) {
                g_cube.lookahead_velocity[axis] += (camera_velocity[axis] - g_cube.lookahead_velocity[axis]) * smoothing;
              }
            }
            g_cube.lookahead_camera_position = stats.camera_position;
            g_cube.lookahead_camera_time = camera_time;
          }
          // Only the speed along the view axis counts: a camera orbiting its target moves across that axis, so turning the
          // camera leaves the ranking alone. camera_back is the view z axis (pointing behind the camera).
          const float camera_back_length = std::hypot(stats.camera_back[0], stats.camera_back[1], stats.camera_back[2]);
          g_cube.lookahead = 0.f;
          if (camera_back_length > 1e-3f) {
            const float forward_speed = -(g_cube.lookahead_velocity[0] * stats.camera_back[0]
                                          + g_cube.lookahead_velocity[1] * stats.camera_back[1]
                                          + g_cube.lookahead_velocity[2] * stats.camera_back[2])
                                        / camera_back_length;
            if (std::abs(forward_speed) >= CUBE_LOOKAHEAD_MIN_SPEED) {
              g_cube.lookahead = std::clamp(forward_speed * CUBE_LOOKAHEAD_SECONDS, -CUBE_LOOKAHEAD_MAX_DISTANCE,
                                            CUBE_LOOKAHEAD_MAX_DISTANCE);
            }
          }
          // Candidates and occupied slots are both ranked from this camera (see the static_assert on CUBE_LOOKAHEAD_MAX_DISTANCE).
          const float lookahead_per_back = g_cube.lookahead / std::max(camera_back_length, 1e-3f);
          const std::array<float, 3> ranking_camera = {stats.camera_position[0] - stats.camera_back[0] * lookahead_per_back,
                                                       stats.camera_position[1] - stats.camera_back[1] * lookahead_per_back,
                                                       stats.camera_position[2] - stats.camera_back[2] * lookahead_per_back};
          std::vector<ListedLight> candidates;
          for (const auto& light : point_lights) {
            if (light.shadowmap_index >= 0 || light.color_max <= 0.f || !std::isfinite(light.radius)
                || light.radius <= 2.f * std::max(CUBE_MIN_NEAR, g_cube.applied.light_clearance)
                || !std::isfinite(light.distance)) continue;
            // M6.3: co-located lamps share one slot; the merged radius and colour feed the sort key below.
            const auto co_located = std::ranges::find_if(candidates, [&](const ListedLight& candidate) {
              return std::hypot(candidate.position[0] - light.position[0], candidate.position[1] - light.position[1],
                                candidate.position[2] - light.position[2]) <= CUBE_MATCH_DISTANCE;
            });
            if (co_located != candidates.end()) {
              co_located->radius = std::max(co_located->radius, light.radius);
              co_located->color_max = std::max(co_located->color_max, light.color_max);
              continue;
            }
            candidates.push_back(light);
            candidates.back().distance = std::hypot(light.position[0] - ranking_camera[0], light.position[1] - ranking_camera[1],
                                                    light.position[2] - ranking_camera[2]);
          }
          const auto gap = [](float distance, float radius) { return std::max(distance - radius, 0.f); };
          std::ranges::sort(candidates, [&](const ListedLight& left, const ListedLight& right) {
            const float left_gap = gap(left.distance, left.radius);
            const float right_gap = gap(right.distance, right.radius);
            if (left_gap != right_gap) return left_gap < right_gap;
            if (left.distance != right.distance) return left.distance < right.distance;
            return left.color_max * left.radius > right.color_max * right.radius;
          });
          const auto assigned_slot = [](const ListedLight& light) {
            return CubeSlot{
                .active = true,
                .record_index = light.index,
                .position = light.position,
                .radius = light.radius,
                .near_distance = std::max({light.radius * CUBE_NEAR_RATIO, CUBE_MIN_NEAR, g_cube.applied.light_clearance}),
                .distance = light.distance,
                .assigned_frame = g_render.frame_serial,
                .clear_pending = true,
                .last_refresh_frame = g_render.frame_serial,
            };
          };
          const auto distance_to = [](const ListedLight& light, const CubeSlot& cube_slot) {
            return std::hypot(light.position[0] - cube_slot.position[0], light.position[1] - cube_slot.position[1],
                              light.position[2] - cube_slot.position[2]);
          };
          bool assignment_changed = false;
          std::array<bool, MAX_CUBE_LIGHTS> kept = {};
          for (uint32_t slot_index = 0u; slot_index < MAX_CUBE_LIGHTS; ++slot_index) {
            CubeSlot& cube_slot = g_cube.slots[slot_index];
            if (!cube_slot.active) continue;
            const auto match = std::ranges::find_if(candidates, [&](const ListedLight& light) {
              return distance_to(light, cube_slot) <= CUBE_MATCH_DISTANCE;
            });
            if (match == candidates.end()) continue;
            cube_slot.record_index = match->index;
            cube_slot.distance = match->distance;
            cube_slot.missed_readbacks = 0u;
            kept[slot_index] = true;
            candidates.erase(match);
          }
          std::array<uint32_t, MAX_CUBE_LIGHTS> follow_order = {};
          std::iota(follow_order.begin(), follow_order.end(), 0u);
          std::ranges::stable_sort(follow_order, std::less{},
                                   [](uint32_t slot_index) { return g_cube.slots[slot_index].missed_readbacks; });
          for (const uint32_t slot_index : follow_order) {
            CubeSlot& cube_slot = g_cube.slots[slot_index];
            if (!cube_slot.active || kept[slot_index]) continue;
            const auto move_distance = [&](const ListedLight& light) {
              return (cube_slot.missed_readbacks == 0u || std::abs(light.radius - cube_slot.radius) <= CUBE_MATCH_DISTANCE)
                         ? distance_to(light, cube_slot)
                         : std::numeric_limits<float>::infinity();
            };
            const auto moved = std::ranges::min_element(candidates, std::less{}, move_distance);
            if (moved != candidates.end() && move_distance(*moved) <= CUBE_MOVE_DISTANCE) {
              const float fade = cube_slot.fade;
              cube_slot = assigned_slot(*moved);
              cube_slot.moving = true;
              cube_slot.fade = fade;
              candidates.erase(moved);
              assignment_changed = true;
              g_render.hitch_frame.assignment_changes += 1u;
              cleared_slots_this_present |= (1ull << slot_index);
              g_cube.dynamic_clear_pending_mask |= (1ull << slot_index);
              continue;
            }
            cube_slot.missed_readbacks += 1u;
            if (cube_slot.moving && cube_slot.missed_readbacks >= CUBE_MOVING_RELEASE_READBACKS) {
              cube_slot = CubeSlot{};
              g_cube.releases += 1u;
              assignment_changed = true;
              g_render.hitch_frame.assignment_changes += 1u;
              cleared_slots_this_present |= (1ull << slot_index);
              g_cube.dynamic_clear_pending_mask |= (1ull << slot_index);
              continue;
            }
            cube_slot.distance = std::hypot(cube_slot.position[0] - ranking_camera[0],
                                            cube_slot.position[1] - ranking_camera[1],
                                            cube_slot.position[2] - ranking_camera[2]);
            if (cube_slot.missed_readbacks >= CUBE_STALE_RELEASE_READBACKS
                && gap(cube_slot.distance, cube_slot.radius) > CUBE_STALE_RELEASE_GAP) {
              cube_slot = CubeSlot{};
              g_cube.stale_releases += 1u;
              assignment_changed = true;
              g_render.hitch_frame.assignment_changes += 1u;
              cleared_slots_this_present |= (1ull << slot_index);
              g_cube.dynamic_clear_pending_mask |= (1ull << slot_index);
              continue;
            }
          }
          const auto budget_end = g_cube.slots.begin() + g_cube.applied.light_budget;
          uint32_t evictions_this_readback = 0u;
          for (const auto& light : candidates) {
            // M6.3: a lamp already inside CUBE_MATCH_DISTANCE of an active slot must not take a second slot.
            const bool matches_active_slot = std::ranges::any_of(g_cube.slots.begin(), budget_end, [&](const CubeSlot& cube_slot) {
              return cube_slot.active && distance_to(light, cube_slot) <= CUBE_MATCH_DISTANCE;
            });
            if (matches_active_slot) continue;
            auto target_slot = std::ranges::find(g_cube.slots.begin(), budget_end, false, &CubeSlot::active);
            if (target_slot == budget_end) {
              // Full budget: the slot with the largest gap (missed longest on a tie) gives way to a light whose gap is at least
              // CUBE_REPLACE_MARGIN smaller. Candidates come in gap order, so when this one cannot, no later one can.
              if (evictions_this_readback >= CUBE_MAX_EVICTIONS_PER_READBACK) break;
              target_slot = std::ranges::max_element(g_cube.slots.begin(), budget_end, [&](const CubeSlot& left, const CubeSlot& right) {
                const float left_gap = gap(left.distance, left.radius);
                const float right_gap = gap(right.distance, right.radius);
                if (left_gap != right_gap) return left_gap < right_gap;
                return left.missed_readbacks < right.missed_readbacks;
              });
              if (gap(light.distance, light.radius) + CUBE_REPLACE_MARGIN >= gap(target_slot->distance, target_slot->radius)) break;
              g_cube.evictions += 1u;
              g_render.hitch_frame.evictions += 1u;
              evictions_this_readback += 1u;
            }
            *target_slot = assigned_slot(light);
            const auto target_index = static_cast<uint32_t>(std::distance(g_cube.slots.begin(), target_slot));
            cleared_slots_this_present |= (1ull << target_index);
            g_cube.dynamic_clear_pending_mask |= (1ull << target_index);
            assignment_changed = true;
            g_render.hitch_frame.assignment_changes += 1u;
          }
          if (assignment_changed) {
            g_cube.slots_changed = true;
            g_cube.assignment_changes += 1u;
          }
          // M5.10 P2: a slot the latest readback did not find any more stays active (its static faces stay instant on a 180°
          // turn and it still burns in when newly assigned) but leaves visible_slot_mask, so dynamic draws and settled static
          // refreshes skip it. Every second readback missed counts as out of view unless readbacks run every frame.
          const uint32_t out_of_view_threshold = (LightReadbackInterval() == 1u ? 1u : 2u);
          g_cube.active_slot_mask = 0u;
          g_cube.visible_slot_mask = 0u;
          for (uint32_t slot_index = 0u; slot_index < MAX_CUBE_LIGHTS; ++slot_index) {
            CubeSlot& cube_slot = g_cube.slots[slot_index];
            if (cube_slot.active) {
              const uint64_t bit = 1ull << slot_index;
              g_cube.active_slot_mask |= bit;
              if (cube_slot.missed_readbacks < out_of_view_threshold) {
                g_cube.visible_slot_mask |= bit;
                if (cube_slot.visible_readbacks < UINT32_MAX) cube_slot.visible_readbacks += 1u;
              } else {
                cube_slot.visible_readbacks = 0u;
              }
            } else {
              cube_slot.visible_readbacks = 0u;
            }
          }
          g_cube.active_slots = static_cast<uint32_t>(std::popcount(g_cube.active_slot_mask));
          // M5.12: a slot that left the visible set gets its dynamic faces cleared once, so turning back later never flashes
          // a stale character shadow; cleared/moved/released slots lose their static captures in every cached draw.
          const uint64_t left_visible = g_cube.prev_visible_slot_mask & ~g_cube.visible_slot_mask;
          g_cube.dynamic_clear_pending_mask |= left_visible;
          g_cube.prev_visible_slot_mask = g_cube.visible_slot_mask;
          const uint32_t present_static_reissue = static_cast<uint32_t>(std::clamp(g_cube_static_reissue, 0.f, 2.f));
          struct RefreshCandidate {
            float distance = 0.f;
            uint32_t slot_index = 0u;
            uint8_t frustum_state = 0u;
            bool inside_radius = false;
          };
          std::array<RefreshCandidate, MAX_CUBE_LIGHTS> refresh_candidates = {};
          uint32_t refresh_candidate_count = 0u;
          uint64_t soft_refreshed_slots_this_present = 0u;
          for (uint32_t slot_index = 0u; slot_index < g_cube.applied.light_budget; ++slot_index) {
            CubeSlot& cube_slot = g_cube.slots[slot_index];
            if (!cube_slot.active) continue;
            if (cube_slot.gbuffer_refresh_pending
                && g_render.frame_serial - cube_slot.last_refresh_frame >= CUBE_SLOT_REFRESH_PENDING_TIMEOUT_FRAMES) {
              cube_slot.gbuffer_refresh_pending = false;
            }
            const std::array<float, 3> cur_vec = {stats.camera_position[0] - cube_slot.position[0],
                                                  stats.camera_position[1] - cube_slot.position[1],
                                                  stats.camera_position[2] - cube_slot.position[2]};
            const float cur_dist = std::hypot(cur_vec[0], cur_vec[1], cur_vec[2]);
            const bool cur_inside_radius = cur_dist <= cube_slot.radius;
            uint8_t cur_frustum_state = 2u;
            if (frustum_valid) {
              for (uint32_t plane_index = 0u; plane_index < frustum_plane_count; ++plane_index) {
                const auto& plane = frustum_planes[plane_index];
                const float signed_dist = plane[0] * cube_slot.position[0] + plane[1] * cube_slot.position[1]
                                          + plane[2] * cube_slot.position[2] + plane[3];
                if (signed_dist < -cube_slot.radius) {
                  cur_frustum_state = 0u;
                  break;
                }
                if (signed_dist < cube_slot.radius + CUBE_SLOT_REFRESH_FRUSTUM_INSIDE_MARGIN) {
                  cur_frustum_state = 1u;
                }
              }
            }
            if (!cube_slot.static_capture_pose_valid) {
              cube_slot.static_capture_cam_pos = stats.camera_position;
              cube_slot.static_capture_frustum_state = cur_frustum_state;
              cube_slot.static_capture_inside_radius = cur_inside_radius;
              cube_slot.static_capture_pose_valid = true;
              continue;
            }
            if (present_static_reissue != 1u || cube_slot.clear_pending) continue;
            const uint64_t slot_bit = 1ull << slot_index;
            if ((g_cube.visible_slot_mask & slot_bit) == 0u) continue;
            if (cube_slot.visible_readbacks < CUBE_SLOT_REFRESH_MIN_VISIBLE_READBACKS) continue;
            if (cube_slot.static_draws_captured == 0u) continue;
            if (cube_slot.gbuffer_refresh_pending) continue;
            if (g_render.frame_serial - cube_slot.last_refresh_frame < CUBE_SLOT_REFRESH_COOLDOWN_FRAMES) continue;
            if (frustum_valid && cur_frustum_state == 0u) continue;
            const std::array<float, 3> prev_vec = {cube_slot.static_capture_cam_pos[0] - cube_slot.position[0],
                                                   cube_slot.static_capture_cam_pos[1] - cube_slot.position[1],
                                                   cube_slot.static_capture_cam_pos[2] - cube_slot.position[2]};
            const float prev_dist = std::hypot(prev_vec[0], prev_vec[1], prev_vec[2]);
            bool parallax_triggered = false;
            if (prev_dist >= CUBE_SLOT_REFRESH_MIN_PARALLAX_DIST && cur_dist >= CUBE_SLOT_REFRESH_MIN_PARALLAX_DIST) {
              const float dot_vec = prev_vec[0] * cur_vec[0] + prev_vec[1] * cur_vec[1] + prev_vec[2] * cur_vec[2];
              parallax_triggered = dot_vec < (prev_dist * cur_dist * CUBE_SLOT_REFRESH_PARALLAX_COS);
            } else if (prev_dist < CUBE_SLOT_REFRESH_MIN_PARALLAX_DIST && cur_dist >= CUBE_SLOT_REFRESH_UNPIN_DIST) {
              parallax_triggered = true;
            }
            const bool frustum_triggered =
                (cur_frustum_state > 0u && cube_slot.static_capture_frustum_state == 0u)
                || (cur_frustum_state == 2u && cube_slot.static_capture_frustum_state == 1u);
            const float exit_hysteresis = std::clamp(cube_slot.radius * 0.1f, CUBE_SLOT_REFRESH_RADIUS_HYSTERESIS_MIN,
                                                     CUBE_SLOT_REFRESH_RADIUS_HYSTERESIS_MAX);
            const bool radius_crossed =
                cube_slot.radius >= CUBE_SLOT_REFRESH_MIN_RADIUS
                && (cube_slot.static_capture_inside_radius ? (cur_dist > cube_slot.radius + exit_hysteresis)
                                                           : cur_inside_radius);
            if (parallax_triggered || frustum_triggered || radius_crossed) {
              refresh_candidates[refresh_candidate_count] = {.distance = cur_dist,
                                                             .slot_index = slot_index,
                                                             .frustum_state = cur_frustum_state,
                                                             .inside_radius = cur_inside_radius};
              refresh_candidate_count += 1u;
            }
          }
          const uint32_t refresh_count =
              (cleared_slots_this_present == 0u
                   ? std::min(refresh_candidate_count, CUBE_SLOT_MAX_REFRESHES_PER_READBACK)
                   : 0u);
          std::partial_sort(refresh_candidates.begin(), refresh_candidates.begin() + refresh_count,
                            refresh_candidates.begin() + refresh_candidate_count,
                            [](const RefreshCandidate& left, const RefreshCandidate& right) {
                              if (left.distance != right.distance) return left.distance < right.distance;
                              return left.slot_index < right.slot_index;
                            });
          for (uint32_t index = 0u; index < refresh_count; ++index) {
            const RefreshCandidate& candidate = refresh_candidates[index];
            CubeSlot& cube_slot = g_cube.slots[candidate.slot_index];
            cube_slot.static_capture_cam_pos = stats.camera_position;
            cube_slot.static_capture_frustum_state =
                std::max(cube_slot.static_capture_frustum_state, candidate.frustum_state);
            cube_slot.static_capture_inside_radius = candidate.inside_radius;
            cube_slot.last_refresh_frame = g_render.frame_serial;
            cube_slot.gbuffer_refresh_pending = true;
            soft_refreshed_slots_this_present |= (1ull << candidate.slot_index);
            g_cube.static_slot_refreshes += 1u;
            g_render.hitch_frame.soft_refreshes += 1u;
          }
          ClearStaticCapturedSlots(cleared_slots_this_present, StaticCaptureClearScope::ALL);
          ClearStaticCapturedSlots(soft_refreshed_slots_this_present, StaticCaptureClearScope::GBUFFER_ONLY);
        }
        stats.brightest = point_lights;
        std::ranges::sort(stats.brightest, [](const ListedLight& left, const ListedLight& right) {
          return left.color_max * left.radius > right.color_max * right.radius;
        });
        if (stats.brightest.size() > LISTED_LIGHT_COUNT) {
          stats.brightest.resize(LISTED_LIGHT_COUNT);
        }
        if (stats.scene_valid) {
          std::ranges::sort(point_lights, std::less{}, &ListedLight::distance);
          if (point_lights.size() > LISTED_LIGHT_COUNT) {
            point_lights.resize(LISTED_LIGHT_COUNT);
          }
          stats.nearest = std::move(point_lights);
        }
        g_render.previous_light_positions = std::move(positions);
      }
      for (size_t index = 0u; index < staging.size(); ++index) {
        if (is_mapped[index]) {
          context->Unmap(staging[index], 0u);
        }
      }
      if (map_result == DXGI_ERROR_WAS_STILL_DRAWING) continue;
      slot.pending = false;
      if (FAILED(map_result)) {
        g_render.lights.status = std::format("readback map failed: 0x{:08X}", static_cast<uint32_t>(map_result));
        continue;
      }
      if (!layout_matches) {
        stats.status = std::format("layout mismatch: t11 stride {} (expected {}), t12 stride {} (expected {})", slot.light_stride,
                                   sizeof(game_lights::LightParamCpu), slot.tile_stride, sizeof(game_lights::LightIndexDataCpu));
      }
      if (stats.frame_serial >= g_render.lights.frame_serial) {
        g_render.lights = std::move(stats);
      }
    }

    blend(&timing.hook_cpu_ms_ema, g_render.frame.hook_cpu_ms, timing.cpu_samples);
    blend(&timing.present_cpu_ms_ema,
          std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - present_start).count(), timing.cpu_samples);
    timing.cpu_samples += 1u;
    if (g_render.frame.probe_frame) {
      blend(&timing.probe_cpu_ms_ema, g_render.frame.probe_cpu_ms, timing.probe_cpu_samples);
      timing.probe_cpu_samples += 1u;
    }

    if (want_diagnostics && ((g_render.frame_serial % PUBLISH_INTERVAL) == 1u || force_publish)) {
      auto& frame = g_render.frame;
      frame.unique_light_meshes = static_cast<uint32_t>(g_render.mesh_group_masks.size());
      for (const auto& [mesh_key, group_mask] : g_render.mesh_group_masks) {
        const auto group_count = static_cast<uint32_t>(std::popcount(group_mask));
        frame.meshes_by_group_count[std::min(group_count, 5u) - 1u] += 1u;
      }
      std::ranges::sort(frame.vertex_rows, std::greater{}, &VertexRow::triangles);
      if (frame.vertex_rows.size() > SHOWN_VERTEX_ROWS) {
        frame.vertex_rows.resize(SHOWN_VERTEX_ROWS);
      }
      Snapshot snapshot = {
          .active = true,
          .frame_serial = g_render.frame_serial,
          .timing_available = g_render.timing_created,
          .frame = frame,
          .lights = g_render.lights,
          .timing = timing,
          .deferred_draws = g_deferred_draws.load(std::memory_order_relaxed),
          .deferred_lighting_draws = g_deferred_lighting_draws.load(std::memory_order_relaxed),
          .light_readback_busy = g_render.light_readback_busy,
      };
      {
        std::shared_lock lock(g_shaders.mutex);
        snapshot.vertex_shaders = static_cast<uint32_t>(g_shaders.vertex.size());
        for (const auto& [pipeline, vertex] : g_shaders.vertex) {
          if (vertex.view == falcom_world::contract::VsView::Light) {
            snapshot.light_view_vertex_shaders += 1u;
          } else if (vertex.view == falcom_world::contract::VsView::Camera) {
            snapshot.camera_view_vertex_shaders += 1u;
          }
        }
        snapshot.pixel_shaders = static_cast<uint32_t>(g_shaders.pixel.size());
        for (const auto& [pipeline, pixel] : g_shaders.pixel) {
          if (pixel.alpha_tested) {
            snapshot.alpha_tested_pixel_shaders += 1u;
          }
        }
        snapshot.parse_failures = g_shaders.parse_failures;
        snapshot.first_parse_failure = g_shaders.first_parse_failure;
        snapshot.scene_layout = g_shaders.scene_layout;
      }
      std::unique_lock lock(g_published.mutex);
      g_published.snapshot = std::move(snapshot);
      g_published.version += 1u;
      g_render.published_diag_active = true;
    }
  } else {
    g_deferred_draws.store(0u, std::memory_order_relaxed);
    g_deferred_lighting_draws.store(0u, std::memory_order_relaxed);
  }

  // M5.10 P6: clearing the published snapshot only matters on the falling edge of Enable Diagnostics.
  if (!want_diagnostics && g_render.published_diag_active) {
    std::unique_lock lock(g_published.mutex);
    g_published.snapshot = Snapshot{};
    g_published.version += 1u;
    g_render.published_diag_active = false;
  }

  // Extended Shadows M1: cube resources, timing, preview and per-frame layer maintenance.
  CubeHitchRecord hitch_candidate = {};
  if (!want_cube) {
    g_render.hitch_log.last_present_valid = false;
    g_render.hitch_log.warmup_remaining = CUBE_HITCH_WARMUP_FRAMES;
    g_render.hitch_log.wall_ms_ema = 0.f;
    g_render.hitch_log.wall_samples = 0u;
    g_render.hitch_frame = CubeHitchFrameScratch{};
    if (g_cube.created || g_cube.create_failed) {
      ReleaseCubeResources();
    }
  } else {
    hitch_candidate.frame_serial = g_render.frame_serial;
    hitch_candidate.draw_cpu_ms = static_cast<float>(g_cube.frame.cpu_ms);
    hitch_candidate.static_slot_draws = g_cube.frame.static_slot_draws_used;
    hitch_candidate.static_light_view_tris = g_cube.frame.static_light_view_slot_tris;
    hitch_candidate.gbuffer_static_tris = g_cube.frame.gbuffer_static_slot_tris;
    hitch_candidate.dynamic_slot_tris = g_cube.frame.dynamic_slot_tris;
    hitch_candidate.deferred = g_cube.frame.static_budget_deferred;
    const uint32_t light_budget = std::clamp(static_cast<uint32_t>(std::max(g_cube_light_budget, 1.f)), 1u, MAX_CUBE_LIGHTS);
    // Above CUBE_FANOUT_PASS_SLOTS lights the applied resolution is capped; crossing that budget at 1024 rebuilds like any change.
    const CubeSettings wanted = {
        .resolution = std::min(
            CUBE_RESOLUTIONS[std::min(static_cast<size_t>(std::max(g_cube_resolution, 0.f)), CUBE_RESOLUTIONS.size() - 1u)],
            (light_budget > CUBE_FANOUT_PASS_SLOTS ? CUBE_HIGH_BUDGET_MAX_RESOLUTION : CUBE_RESOLUTIONS.back())),
        .light_budget = light_budget,
        .light_clearance = std::clamp(g_cube_light_clearance, 0.f, 1.f),
    };
    // A changed setting rebuilds the cube once it has held, so dragging a slider never rebuilds or clears per frame.
    if ((g_cube.created || g_cube.create_failed) && wanted != g_cube.applied) {
      if (wanted != g_cube.pending) {
        g_cube.pending = wanted;
        g_cube.pending_frames = 0u;
      }
      g_cube.pending_frames += 1u;
      if (g_cube.pending_frames >= CUBE_SETTINGS_SETTLE_FRAMES) {
        const auto rebuild_start = std::chrono::steady_clock::now();
        ReleaseCubeResources();
        g_render.hitch_frame.rebuild_ms +=
            std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - rebuild_start).count();
        g_render.hitch_frame.rebuilt = true;
      }
    }
    bool publish_cube = (g_render.frame_serial % PUBLISH_INTERVAL) == 1u || g_render.hitch_log.publish_pending;
    if (!g_cube.created && !g_cube.create_failed) {
      const auto rebuild_start = std::chrono::steady_clock::now();
      publish_cube = true;
      auto* native_device = reinterpret_cast<ID3D11Device*>(static_cast<uintptr_t>(device->get_native()));  // NOLINT(performance-no-int-to-ptr)
      std::string failure;
      const auto check = [&failure](HRESULT result, const char* operation) {
        if (SUCCEEDED(result)) return true;
        failure = std::format("{} failed: 0x{:08X}", operation, static_cast<uint32_t>(result));
        return false;
      };
      // CUBE_INSTANCE_COUNT is a variant's GS instance count and CUBE_LIST_BASE its first list entry. A variant is built
      // only when some draw can select it: its pass has slots under the budget and the next smaller variant cannot hold
      // them all (pass 1 exists only above CUBE_FANOUT_PASS_SLOTS lights). CubePreviewCS is compiled with the smallest
      // variant's macros so the shared source preprocesses.
      const std::array<D3D_SHADER_MACRO, 3> base_defines = {{
          {.Name = "CUBE_INSTANCE_COUNT", .Definition = "1"},
          {.Name = "CUBE_LIST_BASE", .Definition = "0u"},
          {.Name = nullptr, .Definition = nullptr},
      }};
      const auto compile = [&failure](const char* entry_point, const char* target, const D3D_SHADER_MACRO* defines, ID3DBlob** code) {
        renodx::utils::directx::Initialize();
        if (renodx::utils::directx::pD3DCompile == nullptr) {
          failure = "D3DCompile unavailable: d3dcompiler_47.dll could not be loaded";
          return false;
        }
        ID3DBlob* errors = nullptr;
        const HRESULT result = renodx::utils::directx::pD3DCompile(
            CUBE_SHADER_SOURCE, std::strlen(CUBE_SHADER_SOURCE), "extended_shadows_cube", defines, nullptr, entry_point, target,
            D3DCOMPILE_OPTIMIZATION_LEVEL3, 0u, code, &errors);
        if (FAILED(result)) {
          std::string message;
          if (errors != nullptr) {
            message.assign(static_cast<const char*>(errors->GetBufferPointer()), errors->GetBufferSize());
          }
          failure = std::format("{} ({}) compile failed: 0x{:08X} {}", entry_point, target, static_cast<uint32_t>(result), message);
        }
        if (errors != nullptr) {
          errors->Release();
        }
        return SUCCEEDED(result);
      };
      std::array<ID3DBlob*, CUBE_FANOUT_VARIANT_COUNT> fanout_code = {};
      std::array<ID3DBlob*, CUBE_FANOUT_INSTANCE_COUNTS.size()> camera_fanout_code = {};
      ID3DBlob* preview_code = nullptr;
      bool ok = true;
      for (size_t variant = 0u; ok && variant < CUBE_FANOUT_VARIANT_COUNT; ++variant) {
        const auto list_base = static_cast<uint32_t>(variant / CUBE_FANOUT_INSTANCE_COUNTS.size()) * CUBE_FANOUT_PASS_SLOTS;
        const size_t size_index = variant % CUBE_FANOUT_INSTANCE_COUNTS.size();
        const uint32_t smaller_count = (size_index == 0u ? 0u : CUBE_FANOUT_INSTANCE_COUNTS[size_index - 1u]);
        if (list_base >= wanted.light_budget
            || smaller_count >= std::min(wanted.light_budget - list_base, CUBE_FANOUT_PASS_SLOTS)) continue;
        const std::string instance_count = std::to_string(CUBE_FANOUT_INSTANCE_COUNTS[size_index]);
        const std::string list_base_text = std::format("{}u", list_base);
        const std::array<D3D_SHADER_MACRO, 3> variant_defines = {{
            {.Name = "CUBE_INSTANCE_COUNT", .Definition = instance_count.c_str()},
            {.Name = "CUBE_LIST_BASE", .Definition = list_base_text.c_str()},
            {.Name = nullptr, .Definition = nullptr},
        }};
        ok = compile("CubeFanoutGS", "gs_5_0", variant_defines.data(), &fanout_code[variant]);
      }
      // M5.12 Issue 1: the G-buffer camera fan-out re-issues one draw into at most CUBE_FANOUT_PASS_SLOTS slots, so it needs
      // one variant per instance count with CUBE_LIST_BASE = 0.
      for (size_t size_index = 0u; ok && size_index < CUBE_FANOUT_INSTANCE_COUNTS.size(); ++size_index) {
        const uint32_t smaller_count = (size_index == 0u ? 0u : CUBE_FANOUT_INSTANCE_COUNTS[size_index - 1u]);
        if (smaller_count >= std::min(wanted.light_budget, CUBE_FANOUT_PASS_SLOTS)) continue;
        const std::string instance_count = std::to_string(CUBE_FANOUT_INSTANCE_COUNTS[size_index]);
        const std::array<D3D_SHADER_MACRO, 3> camera_defines = {{
            {.Name = "CUBE_INSTANCE_COUNT", .Definition = instance_count.c_str()},
            {.Name = "CUBE_LIST_BASE", .Definition = "0u"},
            {.Name = nullptr, .Definition = nullptr},
        }};
        ok = compile("CubeFanoutCameraGS", "gs_5_0", camera_defines.data(), &camera_fanout_code[size_index]);
      }
      if (ok) {
        ok = compile("CubePreviewCS", "cs_5_0", base_defines.data(), &preview_code);
      }
      for (size_t variant = 0u; ok && variant < CUBE_FANOUT_VARIANT_COUNT; ++variant) {
        if (fanout_code[variant] == nullptr) continue;
        ok = check(native_device->CreateGeometryShader(fanout_code[variant]->GetBufferPointer(),
                                                       fanout_code[variant]->GetBufferSize(), nullptr,
                                                       &g_cube.fanout_shaders[variant]),
                   "CreateGeometryShader");
      }
      for (size_t size_index = 0u; ok && size_index < CUBE_FANOUT_INSTANCE_COUNTS.size(); ++size_index) {
        if (camera_fanout_code[size_index] == nullptr) continue;
        ok = check(native_device->CreateGeometryShader(camera_fanout_code[size_index]->GetBufferPointer(),
                                                       camera_fanout_code[size_index]->GetBufferSize(), nullptr,
                                                       &g_cube.camera_fanout_shaders[size_index]),
                   "CreateGeometryShader (camera fan-out)");
      }
      if (ok) {
        ok = check(native_device->CreateComputeShader(preview_code->GetBufferPointer(), preview_code->GetBufferSize(), nullptr,
                                                      &g_cube.preview_shader),
                   "CreateComputeShader");
      }
      for (auto* code : fanout_code) {
        if (code != nullptr) {
          code->Release();
        }
      }
      for (auto* code : camera_fanout_code) {
        if (code != nullptr) {
          code->Release();
        }
      }
      if (preview_code != nullptr) {
        preview_code->Release();
      }
      // M5.9c: one depth array of 2 * budget * 6 slices. The first half is the persistent static layer and the second the
      // dynamic layer, cleared each frame; no view needs TEXTURECUBE, and the lighting shaders read min(static, dynamic).
      const D3D11_TEXTURE2D_DESC depth_desc = {
          .Width = wanted.resolution,
          .Height = wanted.resolution,
          .MipLevels = 1u,
          .ArraySize = CUBE_LAYER_COUNT * wanted.light_budget * CUBE_FACE_COUNT,
          .Format = DXGI_FORMAT_R16_TYPELESS,
          .SampleDesc = {.Count = 1u, .Quality = 0u},
          .Usage = D3D11_USAGE_DEFAULT,
          .BindFlags = D3D11_BIND_DEPTH_STENCIL | D3D11_BIND_SHADER_RESOURCE,
          .CPUAccessFlags = 0u,
          .MiscFlags = 0u,
      };
      if (ok) {
        ok = check(native_device->CreateTexture2D(&depth_desc, nullptr, &g_cube.depth_texture), "CreateTexture2D (cube depth)");
      }
      D3D11_DEPTH_STENCIL_VIEW_DESC depth_view_desc = {};
      depth_view_desc.Format = DXGI_FORMAT_D16_UNORM;
      depth_view_desc.ViewDimension = D3D11_DSV_DIMENSION_TEXTURE2DARRAY;
      depth_view_desc.Texture2DArray.MipSlice = 0u;
      // SV_RenderTargetArrayIndex is relative to the bound view's FirstArraySlice, so CubeFanoutGS's slot * 6 + face is
      // the same in both layers.
      depth_view_desc.Texture2DArray.FirstArraySlice = 0u;
      depth_view_desc.Texture2DArray.ArraySize = wanted.light_budget * CUBE_FACE_COUNT;
      for (uint32_t layer = 0u; ok && layer < CUBE_LAYER_COUNT; ++layer) {
        depth_view_desc.Texture2DArray.FirstArraySlice = layer * wanted.light_budget * CUBE_FACE_COUNT;
        ok = check(native_device->CreateDepthStencilView(g_cube.depth_texture, &depth_view_desc, &g_cube.depth_views[layer]),
                   "CreateDepthStencilView (cube depth)");
      }
      for (uint32_t slot_index = 0u; ok && slot_index < wanted.light_budget; ++slot_index) {
        D3D11_DEPTH_STENCIL_VIEW_DESC slot_view_desc = depth_view_desc;
        slot_view_desc.Texture2DArray.FirstArraySlice = slot_index * CUBE_FACE_COUNT;
        slot_view_desc.Texture2DArray.ArraySize = CUBE_FACE_COUNT;
        ok = check(native_device->CreateDepthStencilView(g_cube.depth_texture, &slot_view_desc,
                                                         &g_cube.static_slot_views[slot_index]),
                   "CreateDepthStencilView (cube slot)");
      }
      // M5.12: the dynamic layer's per-slot views: only the slots a frame updates are cleared.
      for (uint32_t slot_index = 0u; ok && slot_index < wanted.light_budget; ++slot_index) {
        D3D11_DEPTH_STENCIL_VIEW_DESC slot_view_desc = depth_view_desc;
        slot_view_desc.Texture2DArray.FirstArraySlice = (wanted.light_budget + slot_index) * CUBE_FACE_COUNT;
        slot_view_desc.Texture2DArray.ArraySize = CUBE_FACE_COUNT;
        ok = check(native_device->CreateDepthStencilView(g_cube.depth_texture, &slot_view_desc,
                                                         &g_cube.dynamic_slot_views[slot_index]),
                   "CreateDepthStencilView (cube dynamic slot)");
      }
      if (ok) {
        D3D11_SHADER_RESOURCE_VIEW_DESC depth_srv_desc = {};
        depth_srv_desc.Format = DXGI_FORMAT_R16_UNORM;
        depth_srv_desc.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2DARRAY;
        depth_srv_desc.Texture2DArray.MostDetailedMip = 0u;
        depth_srv_desc.Texture2DArray.MipLevels = 1u;
        depth_srv_desc.Texture2DArray.FirstArraySlice = 0u;
        depth_srv_desc.Texture2DArray.ArraySize = CUBE_LAYER_COUNT * wanted.light_budget * CUBE_FACE_COUNT;
        ok = check(native_device->CreateShaderResourceView(g_cube.depth_texture, &depth_srv_desc, &g_cube.depth_srv),
                   "CreateShaderResourceView (cube depth)");
      }
      if (ok) {
        const D3D11_TEXTURE2D_DESC preview_desc = {
            .Width = CUBE_PREVIEW_WIDTH,
            .Height = CUBE_PREVIEW_HEIGHT,
            .MipLevels = 1u,
            .ArraySize = 1u,
            .Format = DXGI_FORMAT_R8G8B8A8_UNORM,
            .SampleDesc = {.Count = 1u, .Quality = 0u},
            .Usage = D3D11_USAGE_DEFAULT,
            .BindFlags = D3D11_BIND_UNORDERED_ACCESS | D3D11_BIND_SHADER_RESOURCE,
            .CPUAccessFlags = 0u,
            .MiscFlags = 0u,
        };
        ok = check(native_device->CreateTexture2D(&preview_desc, nullptr, &g_cube.preview_texture), "CreateTexture2D (preview)");
      }
      if (ok) {
        ok = check(native_device->CreateUnorderedAccessView(g_cube.preview_texture, nullptr, &g_cube.preview_target),
                   "CreateUnorderedAccessView (preview)");
      }
      if (ok) {
        ok = check(native_device->CreateShaderResourceView(g_cube.preview_texture, nullptr, &g_cube.preview_view),
                   "CreateShaderResourceView (preview)");
      }
      if (ok) {
        const D3D11_BUFFER_DESC light_constants_desc = {
            .ByteWidth = sizeof(CubeLightConstants),
            .Usage = D3D11_USAGE_DEFAULT,
            .BindFlags = D3D11_BIND_CONSTANT_BUFFER,
            .CPUAccessFlags = 0u,
            .MiscFlags = 0u,
            .StructureByteStride = 0u,
        };
        ok = check(native_device->CreateBuffer(&light_constants_desc, nullptr, &g_cube.light_constants), "CreateBuffer (cube lights)");
      }
      if (ok) {
        const D3D11_BUFFER_DESC mask_desc = {
            .ByteWidth = sizeof(CubeSlotListConstants),
            .Usage = D3D11_USAGE_DYNAMIC,
            .BindFlags = D3D11_BIND_CONSTANT_BUFFER,
            .CPUAccessFlags = D3D11_CPU_ACCESS_WRITE,
            .MiscFlags = 0u,
            .StructureByteStride = 0u,
        };
        ok = check(native_device->CreateBuffer(&mask_desc, nullptr, &g_cube.slot_list_constants), "CreateBuffer (cube slot list)");
      }
      if (ok) {
        // shadowViewProj_g = identity (c0-c3), shadowAlphaTestEnable_g = 0 (c4).
        const std::array<float, CUBE_SHADOW_CB_BYTES / sizeof(float)> identity = {
            1.f, 0.f, 0.f, 0.f, 0.f, 1.f, 0.f, 0.f, 0.f, 0.f, 1.f, 0.f, 0.f, 0.f, 0.f, 1.f, 0.f, 0.f, 0.f, 0.f,
        };
        const D3D11_BUFFER_DESC identity_desc = {
            .ByteWidth = CUBE_SHADOW_CB_BYTES,
            .Usage = D3D11_USAGE_IMMUTABLE,
            .BindFlags = D3D11_BIND_CONSTANT_BUFFER,
            .CPUAccessFlags = 0u,
            .MiscFlags = 0u,
            .StructureByteStride = 0u,
        };
        const D3D11_SUBRESOURCE_DATA identity_data = {.pSysMem = identity.data(), .SysMemPitch = 0u, .SysMemSlicePitch = 0u};
        ok = check(native_device->CreateBuffer(&identity_desc, &identity_data, &g_cube.identity_shadow_constants),
                   "CreateBuffer (identity cb_shadow)");
      }
      if (ok) {
        const D3D11_RASTERIZER_DESC rasterizer_desc = {
            .FillMode = D3D11_FILL_SOLID,
            .CullMode = D3D11_CULL_NONE,
            .FrontCounterClockwise = FALSE,
            .DepthBias = 0,
            .DepthBiasClamp = 0.f,
            .SlopeScaledDepthBias = 0.f,
            .DepthClipEnable = TRUE,
            .ScissorEnable = FALSE,
            .MultisampleEnable = FALSE,
            .AntialiasedLineEnable = FALSE,
        };
        ok = check(native_device->CreateRasterizerState(&rasterizer_desc, &g_cube.rasterizer), "CreateRasterizerState");
      }
      if (ok) {
        const D3D11_DEPTH_STENCILOP_DESC keep_stencil = {
            .StencilFailOp = D3D11_STENCIL_OP_KEEP,
            .StencilDepthFailOp = D3D11_STENCIL_OP_KEEP,
            .StencilPassOp = D3D11_STENCIL_OP_KEEP,
            .StencilFunc = D3D11_COMPARISON_ALWAYS,
        };
        const D3D11_DEPTH_STENCIL_DESC depth_state_desc = {
            .DepthEnable = TRUE,
            .DepthWriteMask = D3D11_DEPTH_WRITE_MASK_ALL,
            .DepthFunc = D3D11_COMPARISON_LESS,
            .StencilEnable = FALSE,
            .StencilReadMask = D3D11_DEFAULT_STENCIL_READ_MASK,
            .StencilWriteMask = D3D11_DEFAULT_STENCIL_WRITE_MASK,
            .FrontFace = keep_stencil,
            .BackFace = keep_stencil,
        };
        ok = check(native_device->CreateDepthStencilState(&depth_state_desc, &g_cube.depth_state), "CreateDepthStencilState");
      }
      if (ok) {
        const D3D11_SAMPLER_DESC cmp_sampler_desc = {
            .Filter = D3D11_FILTER_COMPARISON_MIN_MAG_LINEAR_MIP_POINT,
            .AddressU = D3D11_TEXTURE_ADDRESS_CLAMP,
            .AddressV = D3D11_TEXTURE_ADDRESS_CLAMP,
            .AddressW = D3D11_TEXTURE_ADDRESS_CLAMP,
            .MipLODBias = 0.f,
            .MaxAnisotropy = 1u,
            .ComparisonFunc = D3D11_COMPARISON_LESS_EQUAL,
            .BorderColor = {1.f, 1.f, 1.f, 1.f},
            .MinLOD = 0.f,
            .MaxLOD = 0.f,
        };
        ok = check(native_device->CreateSamplerState(&cmp_sampler_desc, &g_cube.cmp_sampler), "CreateSamplerState (cube cmp)");
      }
      if (ok) {
        ok = check(context->QueryInterface(IID_PPV_ARGS(&g_cube.context1)), "QueryInterface (ID3D11DeviceContext1)");
      }
      // M5.9d: the t11 record index -> cube slot table is optional. If it cannot be compiled or created, the table SRV
      // stays null (reads 0) and the lighting shaders use the position scan instead.
      if (ok) {
        ID3DBlob* record_slot_code = nullptr;
        ID3DBlob* record_slot_errors = nullptr;
        const HRESULT record_slot_result = renodx::utils::directx::pD3DCompile(
            CUBE_SHADER_SOURCE, std::strlen(CUBE_SHADER_SOURCE), "extended_shadows_cube", base_defines.data(), nullptr,
            "CubeRecordSlotCS", "cs_5_0", D3DCOMPILE_OPTIMIZATION_LEVEL3, 0u, &record_slot_code, &record_slot_errors);
        std::string record_slot_failure;
        if (FAILED(record_slot_result)) {
          std::string message;
          if (record_slot_errors != nullptr) {
            message.assign(static_cast<const char*>(record_slot_errors->GetBufferPointer()), record_slot_errors->GetBufferSize());
          }
          record_slot_failure =
              std::format("CubeRecordSlotCS compile failed: 0x{:08X} {}", static_cast<uint32_t>(record_slot_result), message);
        }
        if (record_slot_errors != nullptr) {
          record_slot_errors->Release();
        }
        if (record_slot_failure.empty()) {
          if (FAILED(native_device->CreateComputeShader(record_slot_code->GetBufferPointer(), record_slot_code->GetBufferSize(),
                                                        nullptr, &g_cube.record_slot_shader))) {
            record_slot_failure = "CreateComputeShader (record slot) failed";
          }
        }
        if (record_slot_code != nullptr) {
          record_slot_code->Release();
        }
        if (record_slot_failure.empty()) {
          const D3D11_BUFFER_DESC record_slot_desc = {
              .ByteWidth = CUBE_RECORD_SLOT_CAPACITY * sizeof(int32_t),
              .Usage = D3D11_USAGE_DEFAULT,
              .BindFlags = D3D11_BIND_UNORDERED_ACCESS | D3D11_BIND_SHADER_RESOURCE,
              .CPUAccessFlags = 0u,
              .MiscFlags = 0u,
              .StructureByteStride = 0u,
          };
          if (FAILED(native_device->CreateBuffer(&record_slot_desc, nullptr, &g_cube.record_slot_buffer))) {
            record_slot_failure = "CreateBuffer (record slot) failed";
          }
        }
        if (record_slot_failure.empty()) {
          D3D11_UNORDERED_ACCESS_VIEW_DESC record_slot_uav_desc = {};
          record_slot_uav_desc.Format = DXGI_FORMAT_R32_SINT;
          record_slot_uav_desc.ViewDimension = D3D11_UAV_DIMENSION_BUFFER;
          record_slot_uav_desc.Buffer.FirstElement = 0u;
          record_slot_uav_desc.Buffer.NumElements = CUBE_RECORD_SLOT_CAPACITY;
          record_slot_uav_desc.Buffer.Flags = 0u;
          if (FAILED(native_device->CreateUnorderedAccessView(g_cube.record_slot_buffer, &record_slot_uav_desc,
                                                              &g_cube.record_slot_uav))) {
            record_slot_failure = "CreateUnorderedAccessView (record slot) failed";
          }
        }
        if (record_slot_failure.empty()) {
          D3D11_SHADER_RESOURCE_VIEW_DESC record_slot_srv_desc = {};
          record_slot_srv_desc.Format = DXGI_FORMAT_R32_SINT;
          record_slot_srv_desc.ViewDimension = D3D11_SRV_DIMENSION_BUFFER;
          record_slot_srv_desc.Buffer.FirstElement = 0u;
          record_slot_srv_desc.Buffer.NumElements = CUBE_RECORD_SLOT_CAPACITY;
          if (FAILED(native_device->CreateShaderResourceView(g_cube.record_slot_buffer, &record_slot_srv_desc,
                                                             &g_cube.record_slot_srv))) {
            record_slot_failure = "CreateShaderResourceView (record slot) failed";
          }
        }
        if (!record_slot_failure.empty()) {
          renodx::utils::log::i("[extended-shadows] record-slot table unavailable, lighting shaders use the position scan: ",
                                record_slot_failure);
          const std::array<IUnknown*, 4> record_slot_objects = {g_cube.record_slot_srv, g_cube.record_slot_uav,
                                                                g_cube.record_slot_buffer, g_cube.record_slot_shader};
          for (auto* object : record_slot_objects) {
            if (object != nullptr) {
              object->Release();
            }
          }
          g_cube.record_slot_srv = nullptr;
          g_cube.record_slot_uav = nullptr;
          g_cube.record_slot_buffer = nullptr;
          g_cube.record_slot_shader = nullptr;
        }
      }
      if (ok) {
        g_cube.created = true;
        g_cube.status = "ready";
        // Fresh textures hold undefined data: clear both layers; the first maintenance uploads the constants.
        for (auto* depth_view : g_cube.depth_views) {
          context->ClearDepthStencilView(depth_view, D3D11_CLEAR_DEPTH, 1.f, 0u);
        }
        g_cube.slots_changed = true;
      } else {
        ReleaseCubeResources();
        g_cube.create_failed = true;
        g_cube.status = failure;
        renodx::utils::log::i("[extended-shadows] cube shadow maps unavailable: ", failure);
      }
      g_cube.applied = wanted;
      g_render.hitch_frame.rebuild_ms +=
          std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - rebuild_start).count();
      g_render.hitch_frame.rebuilt = true;
    }

    uint64_t next_dynamic_source = 0u;
    uint64_t next_dynamic_resource = 0u;
    uint64_t next_dynamic_update_mask = 0u;
    if (g_cube.created) {
      blend(&g_cube.timing.cpu_ms_ema, g_cube.frame.cpu_ms, g_cube.timing.cpu_samples);
      g_cube.timing.cpu_samples += 1u;
      // Cadence of every target view over the last CUBE_CADENCE_FRAMES frames; a view idle for that long is forgotten.
      uint32_t best_frames = 0u;
      uint32_t best_draws = 0u;
      uint32_t best_slice = UINT32_MAX;
      for (auto& target : g_cube.targets) {
        target.history = (target.history << 1u) | static_cast<uint64_t>(target.frame_draws != 0u);
        if (target.frame_draws != 0u) {
          target.last_draws = target.frame_draws;
          target.last_drawn_frame = g_render.frame_serial;
        }
        // Issue 1: only an array target that has ever carried skinned casters can be the dynamic source. Non-skinned array
        // targets (for example 4096x4096x9 interior static shadow slices) stay on CUBE_LAYER_STATIC.
        if (target.array_size > 1u && target.ever_skinned && (target.history & 1u) != 0u) {
          const auto frames = static_cast<uint32_t>(std::popcount(target.history));
          if (frames > best_frames
              || (frames == best_frames && target.last_draws > best_draws)
              || (frames == best_frames && target.last_draws == best_draws && target.first_slice < best_slice)) {
            best_frames = frames;
            best_draws = target.last_draws;
            best_slice = target.first_slice;
            next_dynamic_source = target.view;
            next_dynamic_resource = target.resource;
          }
        }
        target.frame_draws = 0u;
      }
      std::erase_if(g_cube.targets, [](const CubeTarget& target) { return target.history == 0u; });
      // Fallback: if no skinned array target drew this exact frame (e.g., transient pause), retain the prior skinned dynamic
      // source if it is still tracked so sibling slices don't flip layers for 1 frame.
      if (next_dynamic_source == 0u && g_cube.frame.dynamic_source_view != 0u) {
        if (const auto found = std::ranges::find(g_cube.targets, g_cube.frame.dynamic_source_view, &CubeTarget::view);
            found != g_cube.targets.end() && found->ever_skinned) {
          next_dynamic_source = found->view;
          next_dynamic_resource = found->resource;
        }
      }
      if (g_render.frame_serial - g_cube.static_mesh_epoch_frame >= CUBE_CADENCE_FRAMES) {
        g_cube.static_mesh_previous = std::move(g_cube.static_mesh_current);
        g_cube.static_mesh_current.clear();
        g_cube.static_mesh_epoch_frame = g_render.frame_serial;
      }
      // M5.12: a moving rigid prop stays excluded from the G-buffer static capture while it keeps drawing on the dynamic
      // pass, and ages out within 8 frames once it stops.
      if (g_render.frame_serial - g_cube.dynamic_rigid_geom_epoch_frame >= 8u) {
        g_cube.dynamic_rigid_geom_previous = std::move(g_cube.dynamic_rigid_geom_current);
        g_cube.dynamic_rigid_geom_current.clear();
        g_cube.dynamic_rigid_geom_epoch_frame = g_render.frame_serial;
      }

      // The preview shows both layers of the frame that just ended, before maintenance clears the dynamic layer. M5.10 P6:
      // only while the ReShade overlay is being drawn.
      const uint64_t present_serial = g_present_frame_serial.load(std::memory_order_relaxed);
      const uint64_t drawn_serial = g_panel_drawn_frame.load(std::memory_order_relaxed);
      const bool panel_recently_drawn = drawn_serial != 0u && present_serial >= drawn_serial
                                        && (present_serial - drawn_serial) <= CUBE_PREVIEW_IDLE_FRAMES;
      if (g_cube_preview_enabled >= 0.5f && panel_recently_drawn) {
        ID3D11ComputeShader* game_compute_shader = nullptr;
        std::array<ID3D11ClassInstance*, 1> compute_instances = {};
        UINT compute_instance_count = 1u;
        context->CSGetShader(&game_compute_shader, compute_instances.data(), &compute_instance_count);
        if (compute_instances[0] != nullptr) {
          compute_instances[0]->Release();
        }
        if (compute_instance_count == 0u) {
          ID3D11ShaderResourceView* game_compute_view = nullptr;
          context->CSGetShaderResources(0u, 1u, &game_compute_view);
          ID3D11UnorderedAccessView* game_compute_target = nullptr;
          context->CSGetUnorderedAccessViews(0u, 1u, &game_compute_target);
          ID3D11Buffer* game_compute_constants = nullptr;
          context->CSGetConstantBuffers(0u, 1u, &game_compute_constants);
          context->CSSetShader(g_cube.preview_shader, nullptr, 0u);
          context->CSSetShaderResources(0u, 1u, &g_cube.depth_srv);
          context->CSSetUnorderedAccessViews(0u, 1u, &g_cube.preview_target, nullptr);
          context->CSSetConstantBuffers(0u, 1u, &g_cube.light_constants);
          context->Dispatch(CUBE_PREVIEW_WIDTH / 8u, CUBE_PREVIEW_HEIGHT / 8u, 1u);
          const UINT keep_counter = static_cast<UINT>(-1);
          context->CSSetShader(game_compute_shader, nullptr, 0u);
          context->CSSetShaderResources(0u, 1u, &game_compute_view);
          context->CSSetUnorderedAccessViews(0u, 1u, &game_compute_target, &keep_counter);
          context->CSSetConstantBuffers(0u, 1u, &game_compute_constants);
          const std::array<IUnknown*, 3> restored = {game_compute_view, game_compute_target, game_compute_constants};
          for (auto* object : restored) {
            if (object != nullptr) {
              object->Release();
            }
          }
        }
        if (game_compute_shader != nullptr) {
          game_compute_shader->Release();
        }
      }

      auto& gpu_slot = g_render.gpu_timing_slots[g_render.gpu_timing_slot];
      if (gpu_slot.open) {
        context->End(gpu_slot.maintenance_begin);
      }
      const uint32_t preview_slot = std::min(static_cast<uint32_t>(std::max(g_cube_preview_slot, 0.f)), g_cube.applied.light_budget - 1u);
      const uint32_t char_dynamic_mode =
          std::min(static_cast<uint32_t>(std::max(g_cube_char_dynamic_mode, 0.f)), 2u);
      const float char_dynamic_clearance =
          (char_dynamic_mode == 0u ? -1.f : (char_dynamic_mode == 1u ? CUBE_CHAR_OTHER_DYNAMIC_CLEARANCE : 0.f));
      const auto fade_time = std::chrono::steady_clock::now();
      const float fade_step = std::clamp(std::chrono::duration<float>(fade_time - g_cube.fade_time).count(), 0.f,
                                         CUBE_FADE_MAX_STEP_SECONDS)
                              / CUBE_FADE_SECONDS;
      g_cube.fade_time = fade_time;
      bool fade_changed = false;
      for (auto& cube_slot : g_cube.slots) {
        if (!cube_slot.active || cube_slot.clear_pending || cube_slot.fade >= 1.f) continue;
        if (cube_slot.static_draws_captured == 0u
            && g_render.frame_serial - cube_slot.assigned_frame < CUBE_FADE_CASTER_WAIT_FRAMES) continue;
        cube_slot.fade = std::min(cube_slot.fade + fade_step, 1.f);
        fade_changed = true;
      }
      if (g_cube.slots_changed || fade_changed || preview_slot != g_cube.uploaded_preview_slot
          || char_dynamic_mode != g_cube.uploaded_char_dynamic_mode) {
        CubeLightConstants constants = {};
        uint32_t slot_end = 0u;
        for (uint32_t index = 0u; index < MAX_CUBE_LIGHTS; ++index) {
          const CubeSlot& cube_slot = g_cube.slots[index];
          if (!cube_slot.active) continue;
          const float far_distance = cube_slot.radius;
          const float near_distance = cube_slot.near_distance;
          constants.position_radius[index] = {cube_slot.position[0], cube_slot.position[1], cube_slot.position[2], far_distance};
          constants.depth[index] = {far_distance / (far_distance - near_distance),
                                    -(far_distance * near_distance) / (far_distance - near_distance), near_distance, 0.f};
          constants.fade[index] = cube_slot.fade;
          slot_end = index + 1u;
        }
        constants.preview = {preview_slot, g_cube.applied.resolution, g_cube.applied.light_budget, slot_end};
        constants.clearance = {g_cube.applied.light_clearance,
                               g_cube.applied.light_clearance * g_cube.applied.light_clearance,
                               CUBE_MATCH_DISTANCE * CUBE_MATCH_DISTANCE,
                               char_dynamic_clearance};
        context->UpdateSubresource(g_cube.light_constants, 0u, nullptr, &constants, 0u, 0u);
        g_cube.uploaded_preview_slot = preview_slot;
        g_cube.uploaded_char_dynamic_mode = char_dynamic_mode;
        g_cube.slots_changed = false;
      }
      if (!g_cube.static_captured_slots.empty()) {
        const size_t bucket_count = g_cube.static_captured_slots.bucket_count();
        const bool under_pressure = g_cube.static_captured_slots.size() > CUBE_STATIC_CAPTURE_PRUNE_TRIGGER;
        if (under_pressure || g_render.hitch_frame.map_walk_ms == 0.0) {
          const auto sweep_start = std::chrono::steady_clock::now();
          const size_t walk_buckets = std::min(
              bucket_count, under_pressure ? CUBE_STATIC_PRUNE_BUCKETS_PER_FRAME : CUBE_STATIC_SWEEP_BUCKETS_PER_FRAME);
          const uint64_t active_mask = g_cube.active_slot_mask;
          const uint64_t stale_limit =
              under_pressure ? CUBE_STATIC_PRUNE_PRESSURE_STALE_FRAMES : CUBE_STATIC_CAPTURE_STALE_FRAMES;
          std::array<uint64_t, CUBE_STATIC_PRUNE_MAX_ERASES_PER_FRAME> erase_keys = {};
          size_t erase_count = 0u;
          for (size_t step = 0u; step < walk_buckets && bucket_count != 0u; ++step) {
            const size_t bucket = (g_cube.static_capture_sweep_bucket + step) % bucket_count;
            for (auto entry = g_cube.static_captured_slots.begin(bucket);
                 entry != g_cube.static_captured_slots.end(bucket); ++entry) {
              StaticCaptureEntry& capture = entry->second;
              capture.captured_mask &= active_mask;
              if (capture.captured_mask != 0u
                  && (g_render.frame_serial - capture.last_seen_frame) <= stale_limit) {
                continue;
              }
              if (erase_count >= erase_keys.size()) break;
              erase_keys[erase_count] = entry->first;
              erase_count += 1u;
            }
            if (erase_count >= erase_keys.size()) break;
          }
          if (bucket_count != 0u) {
            g_cube.static_capture_sweep_bucket =
                (g_cube.static_capture_sweep_bucket + walk_buckets) % bucket_count;
          }
          for (size_t index = 0u; index < erase_count; ++index) {
            g_cube.static_captured_slots.erase(erase_keys[index]);
          }
          g_render.hitch_frame.map_walk_ms +=
              std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - sweep_start).count();
          g_render.hitch_frame.sweep_ran = !under_pressure;
          g_render.hitch_frame.prune_ran = under_pressure;
        }
      }
      // M5.12: the present's static slot priority (fading-in first, then unfed, then nearest) and the dynamic update mask
      // frame N+1 draws with: all visible slots up to CUBE_DYNAMIC_MAX_SLOTS_PER_FRAME, else the nearest 8 plus 8 far slots
      // taken round-robin so every far light still refreshes within a few frames.
      std::array<uint32_t, MAX_CUBE_LIGHTS> visible_slots = {};
      uint32_t visible_count = 0u;
      for (uint64_t remaining = g_cube.visible_slot_mask; remaining != 0u; remaining &= remaining - 1u) {
        visible_slots[visible_count] = static_cast<uint32_t>(std::countr_zero(remaining));
        visible_count += 1u;
      }
      std::array<uint32_t, MAX_CUBE_LIGHTS> priority_slots = visible_slots;
      std::sort(priority_slots.begin(), priority_slots.begin() + visible_count, [](uint32_t left, uint32_t right) {
        const CubeSlot& left_slot = g_cube.slots[left];
        const CubeSlot& right_slot = g_cube.slots[right];
        const bool left_fading = left_slot.fade < 1.f;
        const bool right_fading = right_slot.fade < 1.f;
        if (left_fading != right_fading) return left_fading;
        const bool left_unfed = left_slot.static_draws_captured == 0u;
        const bool right_unfed = right_slot.static_draws_captured == 0u;
        if (left_unfed != right_unfed) return left_unfed;
        if (left_slot.distance != right_slot.distance) return left_slot.distance < right_slot.distance;
        return left < right;
      });
      g_cube.static_slot_priority_count = visible_count;
      std::copy_n(priority_slots.begin(), visible_count, g_cube.static_slot_priority.begin());
      if (visible_count <= CUBE_DYNAMIC_MAX_SLOTS_PER_FRAME) {
        next_dynamic_update_mask = g_cube.visible_slot_mask;
      } else {
        std::sort(visible_slots.begin(), visible_slots.begin() + visible_count, [](uint32_t left, uint32_t right) {
          const float left_distance = g_cube.slots[left].distance;
          const float right_distance = g_cube.slots[right].distance;
          if (left_distance != right_distance) return left_distance < right_distance;
          return left < right;
        });
        uint64_t near_mask = 0u;
        for (uint32_t index = 0u; index < CUBE_DYNAMIC_NEAR_SLOTS; ++index) {
          near_mask |= (1ull << visible_slots[index]);
        }
        const uint64_t far_mask = g_cube.visible_slot_mask & ~near_mask;
        uint64_t far_picked = 0u;
        const uint32_t cursor = g_cube.dynamic_rr_cursor % MAX_CUBE_LIGHTS;
        uint32_t last_picked = cursor;
        uint32_t picked = 0u;
        for (uint32_t step = 0u; step < MAX_CUBE_LIGHTS && picked < CUBE_DYNAMIC_FAR_SLOTS; ++step) {
          const uint32_t slot_index = (cursor + step) % MAX_CUBE_LIGHTS;
          if ((far_mask & (1ull << slot_index)) == 0u) continue;
          far_picked |= (1ull << slot_index);
          last_picked = slot_index;
          picked += 1u;
        }
        g_cube.dynamic_rr_cursor = (last_picked + 1u) % MAX_CUBE_LIGHTS;
        next_dynamic_update_mask = near_mask | far_picked;
      }
      // M5.9c: the static layer is never copied. M5.12: only the slots updated this frame have their dynamic faces cleared,
      // and the lighting shaders read min(static, dynamic), so moving casters stay sharp and static ones keep their faces.
      for (uint32_t slot_index = 0u; slot_index < g_cube.applied.light_budget; ++slot_index) {
        CubeSlot& cube_slot = g_cube.slots[slot_index];
        if (cube_slot.clear_pending) {
          context->ClearDepthStencilView(g_cube.static_slot_views[slot_index], D3D11_CLEAR_DEPTH, 1.f, 0u);
          cube_slot.clear_pending = false;
          cube_slot.static_draws_captured = 0u;
          g_cube.dynamic_clear_pending_mask |= (1ull << slot_index);
          g_cube.slot_clears += 1u;
          g_render.hitch_frame.static_clears += 1u;
        }
      }

      const uint64_t budget_mask =
          (g_cube.applied.light_budget >= MAX_CUBE_LIGHTS ? ~0ull : ((1ull << g_cube.applied.light_budget) - 1ull));
      const uint64_t dynamic_clear_mask = (next_dynamic_update_mask | g_cube.dynamic_clear_pending_mask) & budget_mask;
      for (uint64_t remaining = dynamic_clear_mask; remaining != 0u; remaining &= remaining - 1u) {
        const uint32_t slot_index = static_cast<uint32_t>(std::countr_zero(remaining));
        if (g_cube.dynamic_slot_views[slot_index] != nullptr) {
          context->ClearDepthStencilView(g_cube.dynamic_slot_views[slot_index], D3D11_CLEAR_DEPTH, 1.f, 0u);
          g_render.hitch_frame.dynamic_clears += 1u;
        }
      }
      g_cube.dynamic_clear_pending_mask = 0u;
      g_cube.dynamic_update_mask = next_dynamic_update_mask;
      if (gpu_slot.open) {
        context->End(gpu_slot.maintenance_end);
        gpu_slot.maintenance_timed = true;
      }
    }

    if (!g_cube.rate_epoch_initialized) {
      g_cube.rate_epoch_time = present_start;
      g_cube.rate_epoch_initialized = true;
      g_cube.rate_epoch_slot_clears = g_cube.slot_clears;
      g_cube.rate_epoch_evictions = g_cube.evictions;
      g_cube.rate_epoch_static_slot_refreshes = g_cube.static_slot_refreshes;
    }
    if (publish_cube) {
      const double rate_elapsed_sec =
          std::chrono::duration<double>(present_start - g_cube.rate_epoch_time).count();
      const float slot_clears_per_sec =
          (rate_elapsed_sec >= 0.001
               ? static_cast<float>(static_cast<double>(g_cube.slot_clears - g_cube.rate_epoch_slot_clears) / rate_elapsed_sec)
               : 0.f);
      const float evictions_per_sec =
          (rate_elapsed_sec >= 0.001
               ? static_cast<float>(static_cast<double>(g_cube.evictions - g_cube.rate_epoch_evictions) / rate_elapsed_sec)
               : 0.f);
      const float static_slot_refreshes_per_sec =
          (rate_elapsed_sec >= 0.001
               ? static_cast<float>(static_cast<double>(g_cube.static_slot_refreshes - g_cube.rate_epoch_static_slot_refreshes)
                                    / rate_elapsed_sec)
               : 0.f);
      CubeSnapshot cube_snapshot = {
          .enabled = true,
          .status = g_cube.status,
          .settings = g_cube.applied,
          .frame = g_cube.frame,
          .timing = g_cube.timing,
          .slots = g_cube.slots,
          .active_slots = g_cube.active_slots,
          .assignment_changes = g_cube.assignment_changes,
          .slot_clears = g_cube.slot_clears,
          .evictions = g_cube.evictions,
          .slot_clears_per_sec = slot_clears_per_sec,
          .evictions_per_sec = evictions_per_sec,
          .releases = g_cube.releases,
          .stale_releases = g_cube.stale_releases,
          .targets = g_cube.targets,
          .preview_view = static_cast<uint64_t>(reinterpret_cast<uintptr_t>(g_cube.preview_view)),
          .preview_slot = g_cube.uploaded_preview_slot,
          .lookahead = g_cube.lookahead,
          .static_cache_entries = g_cube.static_captured_slots.size(),
          .static_slot_refreshes = g_cube.static_slot_refreshes,
          .static_slot_refreshes_per_sec = static_slot_refreshes_per_sec,
          .hitches = g_render.hitch_log.records,
          .hitch_count = g_render.hitch_log.count,
          .hitch_frames_observed = g_render.hitch_log.frames_observed,
      };
      std::unique_lock lock(g_cube_published.mutex);
      g_cube_published.snapshot = std::move(cube_snapshot);
      g_cube_published.version += 1u;
      g_render.hitch_log.publish_pending = false;
    }
    g_cube.frame_draw_occurrence.clear();
    g_cube.frame = CubeFrameStats{
        .dynamic_source_view = next_dynamic_source,
        .dynamic_source_resource = next_dynamic_resource,
        .dynamic_updated_slots = static_cast<uint32_t>(std::popcount(next_dynamic_update_mask)),
        .dynamic_deferred_slots = static_cast<uint32_t>(std::popcount(g_cube.visible_slot_mask & ~next_dynamic_update_mask)),
    };
  }

  g_render.frame_serial += 1u;
  g_render.frame = FrameStats{.probe_frame = want_diagnostics && g_probe_enabled >= 0.5f && (g_render.frame_serial & 1u) == 1u};
  g_render.mesh_group_masks.clear();
  g_render.lights_captured_this_frame = false;
  if (want_diagnostics && !g_render.timing_created && !g_render.timing_failed) {
    auto* native_device = reinterpret_cast<ID3D11Device*>(static_cast<uintptr_t>(device->get_native()));  // NOLINT(performance-no-int-to-ptr)
    const D3D11_QUERY_DESC disjoint_desc = {.Query = D3D11_QUERY_TIMESTAMP_DISJOINT, .MiscFlags = 0u};
    const D3D11_QUERY_DESC timestamp_desc = {.Query = D3D11_QUERY_TIMESTAMP, .MiscFlags = 0u};
    const D3D11_QUERY_DESC statistics_desc = {.Query = D3D11_QUERY_PIPELINE_STATISTICS, .MiscFlags = 0u};
    bool created = true;
    const auto create_query = [&](const D3D11_QUERY_DESC& desc, ID3D11Query** query) {
      if (FAILED(native_device->CreateQuery(&desc, query))) {
        *query = nullptr;
        created = false;
      }
    };
    for (auto& slot : g_render.timing_slots) {
      create_query(disjoint_desc, &slot.disjoint);
      create_query(timestamp_desc, &slot.frame_begin);
      create_query(timestamp_desc, &slot.frame_end);
      for (uint32_t run = 0u; run < MAX_RUNS; ++run) {
        create_query(timestamp_desc, &slot.run_begin[run]);
        create_query(timestamp_desc, &slot.run_end[run]);
        create_query(statistics_desc, &slot.run_statistics[run]);
      }
    }
    g_render.timing_created = created;
    g_render.timing_failed = !created;
  }
  if (want_diagnostics && g_render.timing_created) {
    const uint32_t next_slot = (g_render.timing_slot + 1u) % TIMING_SLOT_COUNT;
    auto& slot = g_render.timing_slots[next_slot];
    if (slot.pending) {
      g_render.timing.busy_frames += 1u;
    } else {
      g_render.timing_slot = next_slot;
      slot.run_count = 0u;
      slot.probe_frame = g_render.frame.probe_frame;
      context->Begin(slot.disjoint);
      context->End(slot.frame_begin);
      slot.open = true;
    }
  }

  // Cube GPU Timing: closes the sampled frame after cube maintenance, reads finished samples without waiting and opens a
  // sample every GPU_TIMING_INTERVAL frames.
  auto& gpu_timing = g_render.gpu_timing;
  const bool cube_apply = g_cube_apply_enabled >= 0.5f;
  auto& closing_gpu_slot = g_render.gpu_timing_slots[g_render.gpu_timing_slot];
  if (closing_gpu_slot.open) {
    if (g_render.span_open) {
      context->End(closing_gpu_slot.span_end[closing_gpu_slot.span_count]);
      closing_gpu_slot.span_count += 1u;
      g_render.span_open = false;
    }
    context->End(closing_gpu_slot.frame_end);
    context->End(closing_gpu_slot.disjoint);
    closing_gpu_slot.open = false;
    closing_gpu_slot.pending = true;
    g_render.lighting_timing_open = false;
    g_render.local_contact_timing_open = false;
  }
  // M6.3: Point Light Shadows changes what the Cube on samples measure, so drop the straddling samples and publish at once.
  if (g_render.gpu_timing_cube_apply_initialized && g_render.gpu_timing_last_cube_apply != cube_apply) {
    gpu_timing.cube_on = GpuTimingSeries{};
    force_publish = true;
  }
  g_render.gpu_timing_cube_apply_initialized = true;
  g_render.gpu_timing_last_cube_apply = cube_apply;
  for (auto& gpu_slot : g_render.gpu_timing_slots) {
    if (!gpu_slot.pending) continue;
    if (gpu_slot.cube_apply != cube_apply) {
      gpu_slot.pending = false;
      continue;
    }
    D3D11_QUERY_DATA_TIMESTAMP_DISJOINT disjoint = {};
    const HRESULT disjoint_result = context->GetData(gpu_slot.disjoint, &disjoint, sizeof(disjoint), D3D11_ASYNC_GETDATA_DONOTFLUSH);
    if (disjoint_result == S_FALSE) continue;
    gpu_slot.pending = false;
    if (disjoint_result != S_OK || disjoint.Disjoint || disjoint.Frequency == 0u) {
      gpu_timing.disjoint_frames += 1u;
      continue;
    }
    const double ticks_to_ms = 1000.0 / static_cast<double>(disjoint.Frequency);
    const auto elapsed_ms = [&](ID3D11Query* begin, ID3D11Query* end) {
      const uint64_t begin_ticks = read_timestamp(begin);
      const uint64_t end_ticks = read_timestamp(end);
      if (begin_ticks == 0u || end_ticks <= begin_ticks) return 0.0;
      return static_cast<double>(end_ticks - begin_ticks) * ticks_to_ms;
    };
    double shadow_ms = 0.0;
    for (uint32_t span = 0u; span < gpu_slot.span_count; ++span) {
      shadow_ms += elapsed_ms(gpu_slot.span_begin[span], gpu_slot.span_end[span]);
    }
    const double frame_ms = elapsed_ms(gpu_slot.frame_begin, gpu_slot.frame_end);
    const double maintenance_ms =
        (gpu_slot.maintenance_timed ? elapsed_ms(gpu_slot.maintenance_begin, gpu_slot.maintenance_end) : 0.0);
    GpuTimingSeries& series = (gpu_slot.cube_frame ? gpu_timing.cube_on : gpu_timing.cube_off);
    blend(&series.frame_ms_ema, frame_ms, series.samples);
    series.frame_ms_peak = std::max(series.frame_ms_peak, static_cast<float>(frame_ms));
    blend(&series.shadow_ms_ema, shadow_ms, series.samples);
    series.shadow_ms_peak = std::max(series.shadow_ms_peak, static_cast<float>(shadow_ms));
    if (gpu_slot.maintenance_timed) {
      blend(&series.maintenance_ms_ema, maintenance_ms, series.samples);
      series.maintenance_ms_peak = std::max(series.maintenance_ms_peak, static_cast<float>(maintenance_ms));
    }
    if (gpu_slot.frame_serial != 0u) {
      for (auto& hitch_record : g_render.hitch_log.records) {
        if (hitch_record.frame_serial != gpu_slot.frame_serial) continue;
        hitch_record.gpu_valid = true;
        hitch_record.gpu_frame_ms = static_cast<float>(frame_ms);
        hitch_record.gpu_span_ms = static_cast<float>(shadow_ms);
        hitch_record.gpu_maint_ms = static_cast<float>(maintenance_ms);
        hitch_record.reason_mask =
            ClassifyCubeHitchReason(hitch_record, g_render.hitch_log.wall_ms_ema, series.shadow_ms_ema,
                                    series.maintenance_ms_ema);
        g_render.hitch_log.publish_pending = true;
        break;
      }
    }
    if (gpu_slot.lighting_timed) {
      const uint64_t begin_ticks = read_timestamp(gpu_slot.lighting_begin);
      const uint64_t end_ticks = read_timestamp(gpu_slot.lighting_end);
      if (begin_ticks != 0u && end_ticks > begin_ticks) {
        blend(&series.lighting_ms_ema, static_cast<double>(end_ticks - begin_ticks) * ticks_to_ms, series.lighting_samples);
        series.lighting_samples += 1u;
      }
    }
    if (gpu_slot.local_contact_timed) {
      const uint64_t begin_ticks = read_timestamp(gpu_slot.local_contact_begin);
      const uint64_t end_ticks = read_timestamp(gpu_slot.local_contact_end);
      if (begin_ticks != 0u && end_ticks > begin_ticks) {
        blend(&series.local_contact_ms_ema, static_cast<double>(end_ticks - begin_ticks) * ticks_to_ms, series.samples);
      }
    } else {
      blend(&series.local_contact_ms_ema, 0.0, series.samples);
    }
    if (gpu_slot.span_overflow) {
      gpu_timing.span_overflow_frames += 1u;
    }
    series.samples += 1u;
  }
  if (want_gpu_timing && !g_render.gpu_timing_created && !g_render.gpu_timing_failed) {
    auto* native_device = reinterpret_cast<ID3D11Device*>(static_cast<uintptr_t>(device->get_native()));  // NOLINT(performance-no-int-to-ptr)
    const D3D11_QUERY_DESC disjoint_desc = {.Query = D3D11_QUERY_TIMESTAMP_DISJOINT, .MiscFlags = 0u};
    const D3D11_QUERY_DESC timestamp_desc = {.Query = D3D11_QUERY_TIMESTAMP, .MiscFlags = 0u};
    bool created = true;
    const auto create_query = [&](const D3D11_QUERY_DESC& desc, ID3D11Query** query) {
      if (FAILED(native_device->CreateQuery(&desc, query))) {
        *query = nullptr;
        created = false;
      }
    };
    for (auto& gpu_slot : g_render.gpu_timing_slots) {
      create_query(disjoint_desc, &gpu_slot.disjoint);
      create_query(timestamp_desc, &gpu_slot.frame_begin);
      create_query(timestamp_desc, &gpu_slot.frame_end);
      create_query(timestamp_desc, &gpu_slot.maintenance_begin);
      create_query(timestamp_desc, &gpu_slot.maintenance_end);
      create_query(timestamp_desc, &gpu_slot.lighting_begin);
      create_query(timestamp_desc, &gpu_slot.lighting_end);
      create_query(timestamp_desc, &gpu_slot.local_contact_begin);
      create_query(timestamp_desc, &gpu_slot.local_contact_end);
      for (uint32_t span = 0u; span < MAX_SHADOW_SPANS; ++span) {
        create_query(timestamp_desc, &gpu_slot.span_begin[span]);
        create_query(timestamp_desc, &gpu_slot.span_end[span]);
      }
    }
    g_render.gpu_timing_created = created;
    g_render.gpu_timing_failed = !created;
  }
  if (want_gpu_timing && g_render.gpu_timing_created && (g_render.frame_serial % GPU_TIMING_INTERVAL) == 0u) {
    const uint32_t next_gpu_slot = (g_render.gpu_timing_slot + 1u) % GPU_TIMING_SLOT_COUNT;
    auto& opening_gpu_slot = g_render.gpu_timing_slots[next_gpu_slot];
    if (opening_gpu_slot.pending) {
      gpu_timing.busy_frames += 1u;
    } else {
      g_render.gpu_timing_slot = next_gpu_slot;
      opening_gpu_slot.span_count = 0u;
      opening_gpu_slot.span_overflow = false;
      opening_gpu_slot.maintenance_timed = false;
      opening_gpu_slot.lighting_timed = false;
      opening_gpu_slot.local_contact_timed = false;
      g_render.lighting_timing_open = false;
      g_render.local_contact_timing_open = false;
      opening_gpu_slot.cube_frame = g_cube.created;
      opening_gpu_slot.cube_apply = cube_apply;
      opening_gpu_slot.frame_serial = g_render.frame_serial;
      context->Begin(opening_gpu_slot.disjoint);
      context->End(opening_gpu_slot.frame_begin);
      opening_gpu_slot.open = true;
    }
  }
  if (want_gpu_timing && (force_publish || (g_render.frame_serial % PUBLISH_INTERVAL) == 1u)) {
    std::unique_lock lock(g_gpu_timing_published.mutex);
    g_gpu_timing_published.enabled = true;
    g_gpu_timing_published.stats = gpu_timing;
    g_gpu_timing_published.version += 1u;
    g_render.published_gpu_timing_enabled = true;
  } else if (!want_gpu_timing && g_render.published_gpu_timing_enabled) {
    std::unique_lock lock(g_gpu_timing_published.mutex);
    g_gpu_timing_published.enabled = false;
    g_gpu_timing_published.stats = GpuTimingStats{};
    g_gpu_timing_published.version += 1u;
    g_render.published_gpu_timing_enabled = false;
  }
  if (want_cube) {
    const auto present_end = std::chrono::steady_clock::now();
    if (g_cube.created) {
      const float observed_wall_ms =
          (g_render.hitch_log.last_present_valid
               ? static_cast<float>(
                     std::chrono::duration<double, std::milli>(present_end - g_render.hitch_log.last_present_end).count())
               : 0.f);
      if (g_render.hitch_log.last_present_valid) {
        const float wall_sample = (g_render.hitch_log.wall_samples >= 16u
                                       ? std::min(observed_wall_ms, g_render.hitch_log.wall_ms_ema * 2.f)
                                       : observed_wall_ms);
        blend(&g_render.hitch_log.wall_ms_ema, wall_sample, g_render.hitch_log.wall_samples);
        g_render.hitch_log.wall_samples += 1u;
      }
      if (g_render.hitch_log.last_present_valid && g_render.hitch_log.warmup_remaining == 0u) {
        hitch_candidate.wall_ms = observed_wall_ms;
        hitch_candidate.present_cpu_ms =
            static_cast<float>(std::chrono::duration<double, std::milli>(present_end - present_start).count());
        hitch_candidate.rebuild_ms = static_cast<float>(g_render.hitch_frame.rebuild_ms);
        hitch_candidate.map_walk_ms = static_cast<float>(g_render.hitch_frame.map_walk_ms);
        hitch_candidate.evictions = g_render.hitch_frame.evictions;
        hitch_candidate.assignment_changes = g_render.hitch_frame.assignment_changes;
        hitch_candidate.soft_refreshes = g_render.hitch_frame.soft_refreshes;
        hitch_candidate.static_clears = g_render.hitch_frame.static_clears;
        hitch_candidate.dynamic_clears = g_render.hitch_frame.dynamic_clears;
        hitch_candidate.sweep_ran = g_render.hitch_frame.sweep_ran;
        hitch_candidate.prune_ran = g_render.hitch_frame.prune_ran;
        hitch_candidate.rebuilt = g_render.hitch_frame.rebuilt;
        hitch_candidate.promoted_purge = g_render.hitch_frame.promoted_purge;
        hitch_candidate.reason_mask = ClassifyCubeHitchReason(hitch_candidate, g_render.hitch_log.wall_ms_ema,
                                                              gpu_timing.cube_on.shadow_ms_ema,
                                                              gpu_timing.cube_on.maintenance_ms_ema);
        g_render.hitch_log.frames_observed += 1u;
        if (g_render.hitch_log.count < CUBE_HITCH_LOG_COUNT
            || hitch_candidate.wall_ms > g_render.hitch_log.records[g_render.hitch_log.count - 1u].wall_ms) {
          uint32_t insert_at = 0u;
          while (insert_at < g_render.hitch_log.count
                 && g_render.hitch_log.records[insert_at].wall_ms >= hitch_candidate.wall_ms) {
            insert_at += 1u;
          }
          const uint32_t last_index = std::min(g_render.hitch_log.count, CUBE_HITCH_LOG_COUNT - 1u);
          for (uint32_t index = last_index; index > insert_at; --index) {
            g_render.hitch_log.records[index] = g_render.hitch_log.records[index - 1u];
          }
          g_render.hitch_log.records[insert_at] = hitch_candidate;
          if (g_render.hitch_log.count < CUBE_HITCH_LOG_COUNT) {
            g_render.hitch_log.count += 1u;
          }
          g_render.hitch_log.publish_pending = true;
        }
      } else if (g_render.hitch_log.warmup_remaining != 0u) {
        g_render.hitch_log.warmup_remaining -= 1u;
      }
      g_render.hitch_log.last_present_end = present_end;
      g_render.hitch_log.last_present_valid = true;
      g_render.hitch_frame = CubeHitchFrameScratch{};
    } else {
      g_render.hitch_log.last_present_valid = false;
      g_render.hitch_frame = CubeHitchFrameScratch{};
    }
  }
  g_render.diagnostics = want_diagnostics;
  g_active.store(true, std::memory_order_relaxed);
  g_present_frame_serial.fetch_add(1u, std::memory_order_relaxed);
}

// destroy_device event: drops every resource created on the game device.
inline void OnDestroyDevice(reshade::api::device* device) {
  if (device->get_api() != reshade::api::device_api::d3d11) return;
  g_active.store(false, std::memory_order_relaxed);
  ReleaseResources();
}

// Settings on_draw callback (CUSTOM row): shows the latest M0 and M1 snapshots as text and the cube preview.
// Copy snapshot puts the same text on the clipboard and in the ReShade log; Reset timing clears the GPU and CPU
// averages and peaks.
inline bool DrawTelemetryPanel() {
  g_panel_drawn_frame.store(g_present_frame_serial.load(std::memory_order_relaxed), std::memory_order_relaxed);
  uint64_t published_version = 0u;
  {
    std::shared_lock lock(g_published.mutex);
    published_version = g_published.version;
  }
  uint64_t cube_version = 0u;
  uint64_t preview_view = 0u;
  uint32_t preview_slot = 0u;
  {
    std::shared_lock lock(g_cube_published.mutex);
    cube_version = g_cube_published.version;
    preview_view = g_cube_published.snapshot.preview_view;
    preview_slot = g_cube_published.snapshot.preview_slot;
  }
  uint64_t gpu_version = 0u;
  {
    std::shared_lock lock(g_gpu_timing_published.mutex);
    gpu_version = g_gpu_timing_published.version;
  }
  // M5.10 P6: the panel text is rebuilt only when a published snapshot or a live UI value it prints changes; the preview
  // image widget keeps drawing every frame from the values read above.
  struct TelemetryCacheKey {
    uint64_t published_version;
    uint64_t cube_version;
    uint64_t gpu_version;
    int scene_tag;
    int light_readback;
    bool probe_enabled;
    int probe_fanout;
    int probe_group_limit;
    bool cube_apply_enabled;
    int cube_static_reissue;
    bool cube_gbuffer_static;
    int cube_char_dynamic_mode;
    bool operator==(const TelemetryCacheKey&) const = default;
  };
  static TelemetryCacheKey cached_key{};
  static std::string cached_text;
  static bool has_cached_text = false;
  const TelemetryCacheKey current_key = {
      .published_version = published_version,
      .cube_version = cube_version,
      .gpu_version = gpu_version,
      .scene_tag = static_cast<int>(g_scene_tag),
      .light_readback = static_cast<int>(g_light_readback),
      .probe_enabled = g_probe_enabled >= 0.5f,
      .probe_fanout = static_cast<int>(g_probe_fanout),
      .probe_group_limit = static_cast<int>(g_probe_group_limit),
      .cube_apply_enabled = g_cube_apply_enabled >= 0.5f,
      .cube_static_reissue = static_cast<int>(g_cube_static_reissue),
      .cube_gbuffer_static = g_cube_gbuffer_static >= 0.5f,
      .cube_char_dynamic_mode = static_cast<int>(g_cube_char_dynamic_mode),
  };
  if (!has_cached_text || !(current_key == cached_key)) {
    Snapshot snapshot;
    {
      std::shared_lock lock(g_published.mutex);
      snapshot = g_published.snapshot;
    }
    CubeSnapshot cube_snapshot;
    {
      std::shared_lock lock(g_cube_published.mutex);
      cube_snapshot = g_cube_published.snapshot;
    }
    bool gpu_timing_enabled = false;
    GpuTimingStats gpu_timing;
    {
      std::shared_lock lock(g_gpu_timing_published.mutex);
      gpu_timing_enabled = g_gpu_timing_published.enabled;
      gpu_timing = g_gpu_timing_published.stats;
    }
    std::string text;
    if (!snapshot.active) {
      text = "Diagnostics are off. Turn on Enable Diagnostics; the first numbers appear within 30 frames.\n";
    } else {
      auto out = std::back_inserter(text);
      const auto& frame = snapshot.frame;
      const auto& lights = snapshot.lights;
      const auto& timing = snapshot.timing;
      const size_t tag_index = std::min(static_cast<size_t>(std::max(g_scene_tag, 0.f)), SCENE_TAG_NAMES.size() - 1u);
      std::format_to(out, "Extended Shadows M0 | scene tag {} | frame {} | lighting PS 0x{:08X}\n", SCENE_TAG_NAMES[tag_index],
                     snapshot.frame_serial, snapshot.scene_layout.lighting_shader_hash);
      uint32_t light_groups = 0u;
      uint32_t light_view_draws = 0u;
      uint64_t light_view_triangles = 0u;
      for (const auto& group : frame.groups) {
        if (group.light_view_draws == 0u) continue;
        light_groups += 1u;
        light_view_draws += group.light_view_draws;
        light_view_triangles += group.light_view_triangles;
      }
      if (lights.scene_valid) {
        const auto& scene_layout = snapshot.scene_layout;
        std::format_to(out, "[Scene] cb_scene (readback frame {}): shadowmapCascadeCount_g ", lights.frame_serial);
        if (scene_layout.cascade_count_known) {
          std::format_to(out, "{}", lights.cascade_count);
        } else {
          std::format_to(out, "not declared");
        }
        std::format_to(out, ", shadowSplitDistance_g (");
        for (uint32_t index = 0u; index < scene_layout.split_distance_count; ++index) {
          std::format_to(out, "{}{:.2f}", index == 0u ? "" : ", ", lights.split_distance[index]);
        }
        std::format_to(out, "), camera ({:.2f}, {:.2f}, {:.2f})\n", lights.camera_position[0], lights.camera_position[1],
                       lights.camera_position[2]);
      } else {
        std::format_to(out, "[Scene] cb_scene not read: {}\n", lights.status);
      }
      std::format_to(out,
                     "[Scene] shadow-candidate groups {} (with light-view draws {}), light-view draws {}, light-view triangles {} "
                     "(direct draws only)\n",
                     frame.groups.size(), light_groups, light_view_draws, light_view_triangles);
      std::format_to(out, "[Shaders] VS {} (light view {}, camera view {}), PS {} (alpha-tested {}), parse failures {}, lighting layout {}\n",
                     snapshot.vertex_shaders, snapshot.light_view_vertex_shaders, snapshot.camera_view_vertex_shaders,
                     snapshot.pixel_shaders, snapshot.alpha_tested_pixel_shaders, snapshot.parse_failures,
                     (snapshot.scene_layout.known ? "known" : "unknown"));
      if (!snapshot.first_parse_failure.empty()) {
        std::format_to(out, "[Shaders] first parse failure: {}\n", snapshot.first_parse_failure);
      }
      std::format_to(out,
                     "[Draws] immediate {}, deferred-context {} (lighting {}), VS unclassified {}, light view without depth {}, "
                     "non-triangle {}, group overflow {}, run overflow {}\n",
                     frame.immediate_draws, snapshot.deferred_draws, snapshot.deferred_lighting_draws, frame.unclassified_vertex_draws,
                     frame.light_view_draws_without_depth, frame.non_triangle_draws, frame.group_overflow_draws, frame.run_overflow_draws);
      std::format_to(out,
                     "[Groups] # depth-view DSV-format/texture-format WxHxArray slices first+count MSAA viewport draws(indirect) "
                     "light/camera/other tris instances alpha noPS skinned withRTV distinctVS cb_shadow ordinals GPU-ms(baseline/probe) "
                     "probe-draws\n");
      for (size_t index = 0u; index < frame.groups.size(); ++index) {
        const auto& group = frame.groups[index];
        std::format_to(out,
                       "#{} 0x{:X} fmt {}/{} {}x{}x{} slices {}+{} msaa {} vp ({:.0f},{:.0f} {:.0f}x{:.0f}) draws {} ({}) L/C/O {}/{}/{} "
                       "tris {} inst {} alpha {} noPS {} skinned {} rtv {} VS {} cb {} ord {}-{} gpu {:.3f}/{:.3f} probe {}{}\n",
                       index, group.depth_view, group.depth_format, group.resource_format, group.width, group.height,
                       group.array_size, group.first_slice, group.slice_count, group.sample_count, group.viewport_x,
                       group.viewport_y, group.viewport_width, group.viewport_height, group.draws, group.indirect_draws,
                       group.light_view_draws, group.camera_view_draws, group.other_view_draws, group.triangles, group.instances,
                       group.alpha_tested_draws, group.null_pixel_draws, group.skinned_draws, group.render_target_draws,
                       group.vertex_hashes.size(), group.shadow_buffers.size(), group.first_draw, group.last_draw,
                       timing.baseline.group_ms_ema[index], timing.probe.group_ms_ema[index], group.probe_draws,
                       (group.skinned_draws == group.draws ? " CHARACTERS-ONLY" : ""));
      }
      const float draws_per_mesh = (frame.unique_light_meshes != 0u
                                        ? static_cast<float>(frame.light_view_direct_draws) / static_cast<float>(frame.unique_light_meshes)
                                        : 0.f);
      std::format_to(out,
                     "[Duplication] light-view direct draws {}, unique meshes {}, draws per mesh {:.2f}, meshes in 1/2/3/4/5+ groups "
                     "{}/{}/{}/{}/{}{}\n",
                     frame.light_view_direct_draws, frame.unique_light_meshes, draws_per_mesh, frame.meshes_by_group_count[0],
                     frame.meshes_by_group_count[1], frame.meshes_by_group_count[2], frame.meshes_by_group_count[3],
                     frame.meshes_by_group_count[4], (frame.duplicate_keys_capped ? " (key limit reached)" : ""));
      std::format_to(out, "[Light VS] top {} by triangles: hash class draws tris group-mask cb_shadow-slot probe-shader cube\n",
                     frame.vertex_rows.size());
      for (const auto& row : frame.vertex_rows) {
        std::string probe_status = "not created yet";
        if (!row.has_probe_source) {
          probe_status = "no SV_Position output";
        } else if (row.probe_ready) {
          probe_status = "ready";
        } else if (row.probe_create_attempted) {
          probe_status = std::format("create failed 0x{:08X}", static_cast<uint32_t>(row.probe_create_result));
        }
        std::format_to(out, "VS 0x{:08X} {} draws {} tris {} groups 0x{:X} b{} probe {} cube {}\n", row.hash,
                       falcom_world::contract::VsClassName(row.vs_class), row.draws, row.triangles, row.group_mask,
                       row.shadow_cb_slot, probe_status, (row.cube_compatible ? "yes" : "no"));
      }
      std::format_to(out,
                     "[G-buffer] camera-view draws with 2+ render targets {}, indirect {}, triangles {}, skinned {}, alpha-tested {}, "
                     "distinct VS {}\n",
                     frame.gbuffer.draws, frame.gbuffer.indirect_draws, frame.gbuffer.triangles, frame.gbuffer.skinned_draws,
                     frame.gbuffer.alpha_tested_draws, frame.gbuffer.vertex_hashes.size());
      std::format_to(out, "[Lights] {} (readback frame {}, every {} frames, busy {})\n", lights.status, lights.frame_serial,
                     LightReadbackInterval(), snapshot.light_readback_busy);
      std::format_to(out, "[Lights] t11 records {} (stride {}), t12 tiles {} (stride {}), records with radius>0 and colour>0 {}\n",
                     lights.record_count, lights.record_stride, lights.tile_count, lights.tile_stride, lights.lit_records);
      std::format_to(out, "[Lights] point lights in tiles {} (shadowmapIndex>=0 {}), spot lights in tiles {} (shadowmapIndex>=0 {})\n",
                     lights.point_lights, lights.point_lights_with_shadow, lights.spot_lights, lights.spot_lights_with_shadow);
      std::format_to(out, "[Lights] points per tile max {}, avg {:.2f} over {} non-empty tiles; spots per tile max {}\n",
                     lights.max_points_per_tile, lights.average_points_per_nonempty_tile, lights.nonempty_point_tiles,
                     lights.max_spots_per_tile);
      std::format_to(out, "[Lights] point lights within {:.0f}/{:.0f}/{:.0f} units of the camera {}/{}/{}, moved since previous readback {}\n",
                     NEAR_DISTANCES[0], NEAR_DISTANCES[1], NEAR_DISTANCES[2], lights.points_within[0], lights.points_within[1],
                     lights.points_within[2], lights.moved_points);
      std::format_to(out, "[Lights] lit records in no tile {}: behind the camera {}, nearest {:.2f} units\n",
                     lights.off_tile_lit_records, lights.off_tile_behind_camera, lights.off_tile_nearest);
      for (const auto& [label, listed] : {std::pair<const char*, const std::vector<ListedLight>*>{"nearest", &lights.nearest},
                                          std::pair<const char*, const std::vector<ListedLight>*>{"brightest", &lights.brightest}}) {
        for (const auto& light : *listed) {
          std::format_to(out, "[Lights] {} point #{}: distance {:.2f}, radius {:.2f}, colour max {:.2f}, shadowmapIndex {}\n", label,
                         light.index, light.distance, light.radius, light.color_max, light.shadowmap_index);
        }
      }
      std::format_to(out, "[Timing] queries {}, probe {} (fan-out {}, group limit {}), samples baseline {} probe {}, busy {}, disjoint {}\n",
                     (snapshot.timing_available ? "ok" : "unavailable"), (g_probe_enabled >= 0.5f ? "on" : "off"),
                     static_cast<int>(g_probe_fanout), static_cast<int>(g_probe_group_limit), timing.baseline.samples,
                     timing.probe.samples, timing.busy_frames, timing.disjoint_frames);
      const float probe_cost = (timing.baseline.samples != 0u && timing.probe.samples != 0u
                                    ? timing.probe.shadow_ms_ema - timing.baseline.shadow_ms_ema
                                    : 0.f);
      std::format_to(out,
                     "[Timing] shadow-candidate GPU ms: baseline {:.3f} (peak {:.3f}), probe frames {:.3f} (peak {:.3f}), probe cost {:.3f}\n",
                     timing.baseline.shadow_ms_ema, timing.baseline.shadow_ms_peak, timing.probe.shadow_ms_ema,
                     timing.probe.shadow_ms_peak, probe_cost);
      std::format_to(out, "[Timing] frame GPU ms: baseline {:.3f}, probe frames {:.3f}\n", timing.baseline.frame_ms_ema,
                     timing.probe.frame_ms_ema);
      for (const auto& [label, series] : {std::pair<const char*, const TimingSeries*>{"baseline", &timing.baseline},
                                          std::pair<const char*, const TimingSeries*>{"probe frames", &timing.probe}}) {
        std::format_to(out,
                       "[Timing] pipeline statistics {} (shadow-candidate runs): IA primitives {}, VS {}, GS {}, GS primitives {}, "
                       "clipper {}, clipper primitives {}, PS {}\n",
                       label, series->statistics.IAPrimitives, series->statistics.VSInvocations, series->statistics.GSInvocations,
                       series->statistics.GSPrimitives, series->statistics.CInvocations, series->statistics.CPrimitives,
                       series->statistics.PSInvocations);
      }
      std::format_to(out, "[Timing] CPU ms per frame: diagnostics draw hooks {:.3f}, probe submit {:.3f}, present {:.3f}\n",
                     timing.hook_cpu_ms_ema, timing.probe_cpu_ms_ema, timing.present_cpu_ms_ema);
      const auto& probe = frame.probe;
      std::format_to(out,
                     "[Probe] this frame{}: issued {}, skipped group filter {}, no SV_Position {}, game GS {}, tessellation {}, "
                     "stream-out bound {}, create failed {}, multi-draw indirect {}, GS restore errors {}\n",
                     (frame.probe_frame ? "" : " (baseline frame)"), probe.issued, probe.skipped_group_filter,
                     probe.skipped_no_position, probe.skipped_game_geometry_shader, probe.skipped_tessellation,
                     probe.skipped_stream_output, probe.skipped_create_failed, probe.skipped_multi_draw_indirect,
                     probe.restore_errors);
    }
    if (gpu_timing_enabled) {
      auto out = std::back_inserter(text);
      std::format_to(out,
                     "[GPU timing] one frame in {} sampled with whole-frame, shadow-span, cube-maintenance, lighting and local-contact "
                     "timestamps (no per-draw queries); busy {}, disjoint {}, span overflow frames {}\n",
                     GPU_TIMING_INTERVAL, gpu_timing.busy_frames, gpu_timing.disjoint_frames, gpu_timing.span_overflow_frames);
      for (const auto& [label, series] : {std::pair<const char*, const GpuTimingSeries*>{"Cube off", &gpu_timing.cube_off},
                                          std::pair<const char*, const GpuTimingSeries*>{"Cube on", &gpu_timing.cube_on}}) {
        std::format_to(out,
                       "[GPU timing] {}: samples {}, frame {:.3f} ms (peak {:.3f}), shadow spans {:.3f} ms (peak {:.3f}), cube "
                       "maintenance {:.3f} ms (peak {:.3f}), "
                       "lighting {:.3f} ms, local contact {:.3f} ms\n",
                       label, series->samples, series->frame_ms_ema, series->frame_ms_peak, series->shadow_ms_ema,
                       series->shadow_ms_peak, series->maintenance_ms_ema, series->maintenance_ms_peak, series->lighting_ms_ema,
                       series->local_contact_ms_ema);
      }
      if (gpu_timing.cube_off.samples != 0u && gpu_timing.cube_on.samples != 0u) {
        std::format_to(out,
                       "[GPU timing] Cube on minus off: frame {:+.3f} ms, shadow spans {:+.3f} ms, lighting {:+.3f} ms, "
                       "local contact {:+.3f} ms\n",
                       gpu_timing.cube_on.frame_ms_ema - gpu_timing.cube_off.frame_ms_ema,
                       gpu_timing.cube_on.shadow_ms_ema - gpu_timing.cube_off.shadow_ms_ema,
                       gpu_timing.cube_on.lighting_ms_ema - gpu_timing.cube_off.lighting_ms_ema,
                       gpu_timing.cube_on.local_contact_ms_ema - gpu_timing.cube_off.local_contact_ms_ema);
      }
    }
    if (cube_snapshot.enabled) {
      auto out = std::back_inserter(text);
      const auto& cube_frame = cube_snapshot.frame;
      const uint32_t slice_count = cube_snapshot.settings.light_budget * CUBE_FACE_COUNT;
      const double depth_mib = static_cast<double>(CUBE_LAYER_COUNT) * slice_count * cube_snapshot.settings.resolution
                               * cube_snapshot.settings.resolution * 2.0 / (1024.0 * 1024.0);
      std::format_to(out,
                     "Extended Shadows cube shadow maps | status {} | lights {}/{} | {}x{} D16, {} slices x {} layers ({:.1f} MiB), "
                     "light clearance {:.2f}, alpha-tested casters skipped\n",
                     cube_snapshot.status, cube_snapshot.active_slots, cube_snapshot.settings.light_budget,
                     cube_snapshot.settings.resolution, cube_snapshot.settings.resolution, slice_count, CUBE_LAYER_COUNT, depth_mib,
                     cube_snapshot.settings.light_clearance);
      std::format_to(out,
                     "[Cube] draws this frame: light-view {}, static re-issued {} (gbuf {}), cache hits {} (gbuf {}), deferred {}, "
                     "slot-draws {}, cache size {}/{}, slot refreshes {} ({:.2f}/s), over-32-slot pass {}, untracked targets {}\n",
                     cube_frame.light_view_draws, cube_frame.static_reissued, cube_frame.gbuffer_static_reissued,
                     cube_frame.static_cache_hits, cube_frame.gbuffer_static_cache_hits, cube_frame.static_budget_deferred,
                     cube_frame.static_slot_draws_used, cube_snapshot.static_cache_entries, CUBE_MAX_STATIC_CAPTURE_KEYS,
                     cube_snapshot.static_slot_refreshes, cube_snapshot.static_slot_refreshes_per_sec,
                     cube_frame.upper_pass_reissued, cube_frame.untracked_targets);
      std::format_to(out,
                     "[Cube] dynamic re-issued {} ({}/{} visible slots updated, {} deferred), deduplicated {} (static-dedup {}), "
                     "settled {}\n",
                     cube_frame.dynamic_reissued, cube_frame.dynamic_updated_slots,
                     cube_frame.dynamic_updated_slots + cube_frame.dynamic_deferred_slots, cube_frame.dynamic_deferred_slots,
                     cube_frame.dynamic_deduplicated, cube_frame.dynamic_static_deduplicated, cube_frame.static_settled);
      std::format_to(out,
                     "[Cube] slot-triangles this frame: static light-view {}, gbuf static {}, dynamic {}, total {}\n",
                     cube_frame.static_light_view_slot_tris, cube_frame.gbuffer_static_slot_tris,
                     cube_frame.dynamic_slot_tris,
                     cube_frame.static_light_view_slot_tris + cube_frame.gbuffer_static_slot_tris + cube_frame.dynamic_slot_tris);
      std::format_to(out, "[Cube] gbuf skipped: dynamic-x3 {}, depth/blend {}, no cb_scene {}; char dynamic mode: {}\n",
                     cube_frame.gbuffer_static_skipped_dynamic_x3, cube_frame.gbuffer_static_skipped_depth_blend,
                     cube_frame.gbuffer_static_skipped_no_scene_cb,
                     CUBE_CHAR_DYNAMIC_MODE_NAMES[std::min(static_cast<size_t>(std::max(g_cube_char_dynamic_mode, 0.f)),
                                                           CUBE_CHAR_DYNAMIC_MODE_NAMES.size() - 1u)]);
      std::format_to(out, "[Cube] lighting: point light shadows {}, bound to {} lighting draws this frame (t{}, t{}, b{}, s{})\n",
                     (g_cube_apply_enabled >= 0.5f ? "on" : "off"), cube_frame.lighting_binds, LIGHTING_CUBE_DEPTH_REGISTER,
                     LIGHTING_CUBE_RECORD_SLOT_REGISTER, LIGHTING_CUBE_LIGHTS_REGISTER, LIGHTING_CUBE_CMP_SAMPLER_REGISTER);
      std::format_to(out,
                     "[Cube] skipped: incompatible VS {}, alpha-tested {}, no lights {}, multi-draw indirect {}, non-triangle {}, "
                     "game GS {}, tessellation {}, stream-out {}, class instances {}, non-rigid into single map {}, slot mask upload failed {}\n",
                     cube_frame.skipped_incompatible_vs, cube_frame.skipped_alpha_tested, cube_frame.skipped_no_lights,
                     cube_frame.skipped_multi_draw_indirect, cube_frame.skipped_topology, cube_frame.skipped_game_geometry_shader,
                     cube_frame.skipped_tessellation, cube_frame.skipped_stream_output, cube_frame.skipped_class_instances,
                     cube_frame.skipped_nonrigid_static_target, cube_frame.skipped_mask_upload);
      std::format_to(out,
                     "[Cube] slot clears {} ({:.2f}/s), light assignment changes {}, evictions {} ({:.2f}/s), moving-light releases {}, stale releases {}; a "
                     "light takes a free slot or the slot with the largest gap (distance - radius, in view or retained) when its own "
                     "gap is {:.0f} units smaller; a slot that followed a moving light is released after {} readbacks without it; "
                     "static capture is {} in, at most {} slot-draws and {} slot-triangles per frame; CPU ms {:.3f}\n",
                     cube_snapshot.slot_clears, cube_snapshot.slot_clears_per_sec, cube_snapshot.assignment_changes,
                     cube_snapshot.evictions, cube_snapshot.evictions_per_sec, cube_snapshot.releases,
                     cube_snapshot.stale_releases, CUBE_REPLACE_MARGIN, CUBE_MOVING_RELEASE_READBACKS,
                     CUBE_STATIC_REISSUE_NAMES[std::min(static_cast<size_t>(std::max(g_cube_static_reissue, 0.f)),
                                                        CUBE_STATIC_REISSUE_NAMES.size() - 1u)],
                     CUBE_STATIC_MAX_SLOT_DRAWS_PER_FRAME, CUBE_STATIC_MAX_SLOT_TRIS_PER_FRAME, cube_snapshot.timing.cpu_ms_ema);
      std::format_to(out, "[Cube] hitches: worst {} of {} frames (first {} after enable/reset skipped)\n",
                     cube_snapshot.hitch_count, cube_snapshot.hitch_frames_observed, CUBE_HITCH_WARMUP_FRAMES);
      const std::array<std::pair<uint32_t, const char*>, 8> hitch_reason_labels = {{
          {HITCH_REASON_REBUILD, "REBUILD"},
          {HITCH_REASON_PROMOTED_PURGE, "PROMOTED_PURGE"},
          {HITCH_REASON_EVICTION, "EVICTION"},
          {HITCH_REASON_SOFT_REFRESH, "SOFT_REFRESH"},
          {HITCH_REASON_STATIC_REFILL, "STATIC_REFILL"},
          {HITCH_REASON_SWEEP, "SWEEP"},
          {HITCH_REASON_PRUNE, "PRUNE"},
          {HITCH_REASON_GAME_OR_EXT, "GAME_OR_EXT"},
      }};
      for (uint32_t hitch_index = 0u; hitch_index < cube_snapshot.hitch_count; ++hitch_index) {
        const CubeHitchRecord& hitch = cube_snapshot.hitches[hitch_index];
        std::string hitch_reasons;
        for (const auto& [reason_bit, reason_label] : hitch_reason_labels) {
          if ((hitch.reason_mask & reason_bit) == 0u) continue;
          std::format_to(std::back_inserter(hitch_reasons), "{}{}", (hitch_reasons.empty() ? "" : "|"), reason_label);
        }
        std::format_to(out,
                       "[Cube] hitch #{} frame {} wall {:.3f} ms present {:.3f} draw {:.3f} rebuild {:.3f} walk {:.3f} | evict {} assign "
                       "{} refresh {} sdraw {} slv {} gbuf {} dyn {} defer {} clears {}+{} sweep {} prune {} | ",
                       hitch_index, hitch.frame_serial, hitch.wall_ms, hitch.present_cpu_ms, hitch.draw_cpu_ms, hitch.rebuild_ms,
                       hitch.map_walk_ms, hitch.evictions, hitch.assignment_changes, hitch.soft_refreshes, hitch.static_slot_draws,
                       hitch.static_light_view_tris, hitch.gbuffer_static_tris, hitch.dynamic_slot_tris, hitch.deferred,
                       hitch.static_clears, hitch.dynamic_clears, static_cast<int>(hitch.sweep_ran),
                       static_cast<int>(hitch.prune_ran));
        if (hitch.gpu_valid) {
          std::format_to(out, "gpu frame {:.3f} span {:.3f} maint {:.3f}", hitch.gpu_frame_ms, hitch.gpu_span_ms,
                         hitch.gpu_maint_ms);
        } else {
          std::format_to(out, "gpu n/a");
        }
        std::format_to(out, " | reason {}\n", hitch_reasons);
      }
      const auto fading_slots = std::ranges::count_if(cube_snapshot.slots,
                                                      [](const CubeSlot& cube_slot) { return cube_slot.active && cube_slot.fade < 1.f; });
      std::format_to(out,
                     "[Cube] fade-in: {} slots fading over {:.2f} s; selection lookahead {:+.2f} units along the view axis (at "
                     "most {:.1f}); slot distances below are from that camera\n",
                     fading_slots, CUBE_FADE_SECONDS, cube_snapshot.lookahead, CUBE_LOOKAHEAD_MAX_DISTANCE);
      uint32_t dynamic_source_draws = 0u;
      uint32_t other_array_draws_max = 0u;
      for (const auto& target : cube_snapshot.targets) {
        if (cube_frame.dynamic_source_resource == 0u || target.resource != cube_frame.dynamic_source_resource) continue;
        if (target.array_size <= 1u || (target.history & 1u) == 0u) continue;
        if (target.view == cube_frame.dynamic_source_view) {
          dynamic_source_draws = target.last_draws;
        } else {
          other_array_draws_max = std::max(other_array_draws_max, target.last_draws);
        }
      }
      std::format_to(out, "[Cube] dynamic source view 0x{:X}: {} light-view draws; most on another array view this frame {}{}\n",
                     cube_frame.dynamic_source_view, dynamic_source_draws, other_array_draws_max,
                     (other_array_draws_max > dynamic_source_draws ? " WARNING: another array view has more casters" : ""));
      std::format_to(out, "[Cube targets] view kind WxHxArray slice drawn-frames/{} last-draws last-drawn-frame\n",
                     CUBE_CADENCE_FRAMES);
      for (const auto& target : cube_snapshot.targets) {
        const bool is_dyn = target.array_size > 1u
                            && (target.ever_skinned
                                || (target.resource != 0u && target.resource == cube_frame.dynamic_source_resource));
        const char* kind = (is_dyn ? "array (dynamic)" : (target.array_size > 1u ? "array (static)" : "single (static)"));
        std::format_to(out, "0x{:X} {} {}x{}x{} slice {} drawn {}/{} last {} draws at frame {}{}{}\n", target.view, kind,
                       target.width, target.height, target.array_size, target.first_slice, std::popcount(target.history),
                       CUBE_CADENCE_FRAMES, target.last_draws, target.last_drawn_frame,
                       (target.ever_skinned ? " skinned" : ""),
                       (target.view == cube_frame.dynamic_source_view ? " DYNAMIC SOURCE" : ""));
      }
      std::string empty_slots;
      for (uint32_t index = 0u; index < cube_snapshot.settings.light_budget; ++index) {
        const CubeSlot& cube_slot = cube_snapshot.slots[index];
        if (!cube_slot.active) {
          std::format_to(std::back_inserter(empty_slots), "{}{}", (empty_slots.empty() ? "" : ", "), index);
          continue;
        }
        std::format_to(out,
                       "[Cube] slot {}: record #{}, position ({:.2f}, {:.2f}, {:.2f}), radius {:.2f}, near {:.3f}, distance {:.2f}, fade {:.2f}, "
                       "assigned frame {}, missed readbacks {}{}{}, static draws captured {}",
                       index, cube_slot.record_index, cube_slot.position[0], cube_slot.position[1], cube_slot.position[2],
                       cube_slot.radius, cube_slot.near_distance, cube_slot.distance, cube_slot.fade, cube_slot.assigned_frame,
                       cube_slot.missed_readbacks, (cube_slot.missed_readbacks != 0u ? " (retained, out of view)" : ""),
                       (cube_slot.moving ? " moving" : ""), cube_slot.static_draws_captured);
        std::format_to(out, "\n");
      }
      if (!empty_slots.empty()) {
        std::format_to(out, "[Cube] empty slots: {}\n", empty_slots);
      }
    }
    cached_text = std::move(text);
    cached_key = current_key;
    has_cached_text = true;
  }
  if (ImGui::Button("Copy snapshot")) {
    ImGui::SetClipboardText(cached_text.c_str());
    renodx::utils::log::i("[extended-shadows] snapshot\n", cached_text);
  }
  ImGui::SameLine();
  if (ImGui::Button("Reset timing")) {
    g_reset_requested.store(true, std::memory_order_relaxed);
  }
  if (preview_view != 0u && g_cube_preview_enabled >= 0.5f) {
    ImGui::TextWrapped("Cube preview, light slot %u: top row +X -X +Y, bottom row -Y +Z -Z. White = near caster, grey = far, "
                       "navy = empty, dark red = no light in this slot.",
                       preview_slot);
    const float preview_width = std::min(ImGui::GetContentRegionAvail().x, static_cast<float>(CUBE_PREVIEW_WIDTH));
    const float preview_height = preview_width * static_cast<float>(CUBE_PREVIEW_HEIGHT) / static_cast<float>(CUBE_PREVIEW_WIDTH);
    ImGui::Image(ImTextureRef(static_cast<ImTextureID>(preview_view)), ImVec2(preview_width, preview_height));
  }
  ImGui::TextUnformatted(cached_text.c_str());
  return false;
}

}  // namespace falcom_extended_shadows
