#pragma once

// Phase 1: persistent CPU world pool for the two-level world BVH.
//
// Admission comes from the shader contract, not from research verdicts or
// hash lists. contract/shader_registry.hpp classifies every vertex and pixel
// shader once from its own bytecode; a draw is admitted when its vertex
// shader is Rigid (t15 InstanceParam stride 160 indexed by SV_InstanceID +
// b1 instanceOffset_g, world float4x3 at byte 0, no other inputs, scene
// camera) and its pixel shader does not alpha-test.
//
// Per admitted draw, at draw time on the game's command list:
//   base  = instanceOffset_g from the CPU mirror of b1 (cb_value_tracker.hpp)
//   copy  = b1 (16 bytes) + exactly the elements the draw reads,
//           [base, base + instance_count) of t15 (SV_InstanceID + base),
//           into one slot of a 3-slot staging ring
// The slot is read back two presents later (no stall), and a copy is only
// used when the GPU-side b1 equals the CPU base it was sliced with.
//
// Indirect draws keep their index and instance counts in a GPU buffer, so at
// the draw the pool copies b1, the 20-byte args and a window of elements from
// base; resolve reads the counts from the copied args and uses the first
// instance_count elements of the window. The window adapts per draw identity:
// what the draw used last time plus a margin, a small window after empty
// args, doubled after a truncation, at most kPoolIndirectWindow.
//
// An instance is admitted once the same (mesh, world matrix) pair was read in
// two different frames, which keeps moving objects out. Its matrix must be
// plausible: finite, axes between kPoolMinScale and kPoolMaxScale and not
// parallel, translation within +-kPoolMaxPosition (objects parked far away
// are placeholders or horizon pieces).
//
// Meshes are read without waiting for the GPU, in two copies made at draws
// that bind the mesh's buffers (bound buffers are alive): first the draw's
// index range, then, once those indices are read two presents later, the
// vertex range they cover. Both go to a per-slot mesh staging buffer of the
// same ring and are decoded at present outside the lock. Copies are taken
// only at draws on the immediate context: a deferred command list may run
// after its slot is read, and a mesh has no check like b1 that would catch
// stale bytes. While "Verify mesh captures" is on (default) a mesh is
// captured again from scratch after its first capture and enters the pool
// only when two captures in a row decode to the same mesh; after
// kPoolMeshMaxCaptures without that it is rejected as unstable (its buffer
// contents change between frames). Meshes are merged
// by content and retired with their instances when their vertex or index
// buffer is destroyed, so a map change empties the pool instead of leaving
// the previous map's geometry behind.
//
// Diagnostic switches (BVH panel): "Capture meshes" stops new mesh copies
// (instances are still observed; new meshes wait), "Scan indirect draws"
// ignores indirect draws, "Legacy instance scale limits" applies the axis
// limits from before the draw-time capture rework (kPoolLegacyMinScale ..
// kPoolLegacyMaxScale), and "Log mesh captures" writes ReShade.log lines
// for each mesh copy and read and when tracked buffers are released. Nothing
// is logged unless that last switch is on, except the first
// kPoolMismatchLogLines capture mismatches per pool reset (warnings). Each pool entry
// point also records its stage per thread (debug/pool_stage.hpp) for the
// crash log (debug/crash_log.hpp, "Log crashes").
//
// Lock rule: no graphics API call while g_pool.mutex is held. A D3D11 call
// can run deferred object destruction on the calling thread, which raises
// destroy_resource, whose handler (OnDestroyResourcePool) takes this mutex
// again (MSVC std::mutex then throws, and the uncaught exception aborts the
// game). The draw-time copies are therefore reserved under the lock and
// recorded after it is released. Verified in game 2026-10-06: recording them
// under the lock crashed (ucrtbase 0xC0000409); after the lock, no crash.

#include <algorithm>
#include <array>
#include <atomic>
#include <bitset>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <limits>
#include <mutex>
#include <set>
#include <sstream>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "../../../../utils/log.hpp"
#include "../debug/pool_log_gate.hpp"
#include "../../../../utils/path.hpp"
#include "../../../../utils/scene.hpp"
#include "../capture/buffer_readback.hpp"
#include "alpha_atlas.hpp"
#include "bindless_albedo.hpp"
#include "../capture/cb_tracking.hpp"
#include "../capture/cb_value_tracker.hpp"
#include "../contract/shader_registry.hpp"
#include "../debug/pool_stage.hpp"
#include "../pt/pt_state.hpp"
#include "../world_state.hpp"
#include "camera_fade.hpp"
#include "perf_gate.hpp"
#include "pool_transform.hpp"

namespace falcom_world::bvh {

enum class InstanceSource : uint8_t {
  CanonicalInstance = 0u,
  ConstantBuffer = 1u,
};

inline constexpr uint32_t kPoolInstanceSlot = contract::kInstanceSlot;
inline constexpr uint32_t kPoolInstanceCbSlot = contract::kInstanceCbSlot;
inline constexpr uint32_t kPoolSceneCbSlot = 0u;         // cb_scene (b0): wind values of the sway approximation
inline constexpr uint32_t kPoolWindMaterialCbSlot = 5u;  // cb_local (b5): shake values of the sway approximation
inline constexpr uint64_t kWindSceneBytes = 752u;        // cb_scene up to windForce_g (c46.w)
inline constexpr uint64_t kWindMaterialBytes = 152u;     // cb_local up to the last shake value of any wind layout (c9.y)
inline constexpr uint32_t kPoolParam2Offset = 148u;      // InstanceParam.param2 (InstanceParam @148)
inline constexpr uint32_t kPoolInstanceStride = contract::kInstanceStride;
inline constexpr uint32_t kPoolWorldFloats = contract::kWorldFloats;
inline constexpr uint32_t kPoolPrevWorldOffset = contract::kPrevWorldOffset;

inline constexpr uint32_t kPoolStableObservations = 2u;     // frames with the same (mesh, world)
inline constexpr uint32_t kPoolRecaptureFrames = 30u;       // per draw identity
inline constexpr uint32_t kPoolStagingSlots = 3u;           // read back two presents later
inline constexpr uint64_t kPoolStagingSlotBytes = 8ull * 1024ull * 1024ull;
// A follow copy (moving key, cooldown bypassed) may fill up to 1/share of a slot.
inline constexpr uint64_t kPoolFollowSlotShare = 2u;
inline constexpr uint64_t kPoolCbCopyBytes = 16u;           // b1 copy, keeps slices 16-byte aligned
inline constexpr uint32_t kPoolMaxInstancesPerDraw = 4096u;
inline constexpr uint64_t kPoolIndirectArgsBytes = 32u;     // 20-byte indexed args, padded to 16
inline constexpr uint32_t kPoolIndirectArgsCopyBytes = 20u;
inline constexpr uint32_t kPoolIndirectWindow = 512u;       // most instances copied per indirect draw
inline constexpr uint32_t kPoolIndirectEmptyWindow = 16u;   // window after the args came back empty
inline constexpr uint32_t kPoolIndirectWindowStep = 16u;    // windows are rounded up to this
inline constexpr uint32_t kPoolMaxIndirectSubDraws = 64u;
inline constexpr uint32_t kPoolMaxRejectSamples = 2u;       // per family, for the dump
inline constexpr size_t kPoolMaxNearIndex = 500000u;
inline constexpr uint64_t kPoolMeshSlotBytes = 4ull * 1024ull * 1024ull;  // mesh copies per slot (frame)
inline constexpr uint64_t kPoolMeshGuardBytes = 4096u;  // start of each mesh slot left unused (staging guard)
inline constexpr uint64_t kPoolMeshLaneBytes = 64u;  // a whole-buffer vertex/uv copy this small is staged at offset 0 (the slot's lane)
inline constexpr uint32_t kPoolPoisonWord = 0xFFC0DEADu;  // poison_staging: what a read leaves in the mesh staging
inline constexpr uint64_t kPoolResidueCycles = 2u;        // poison_staging: cycles of heads kept per slot
inline constexpr uint32_t kPoolGuardCopies = 8u;          // poison_staging: source-offset-0 copies kept per guard hit
inline constexpr uint32_t kPoolMeshCopiesPerFrame = 64u;
inline constexpr uint32_t kPoolMeshCopiesPerDraw = 4u;
inline constexpr float kPoolMinScale = 0.001f;     // shorter axes: collapsed or hidden instances
inline constexpr float kPoolMaxScale = 10000.f;
inline constexpr float kPoolMaxPosition = 50000.f;  // farther translations: parked or horizon pieces
inline constexpr const char* kWorldBuildId = "rt-panel-1 " __DATE__ " " __TIME__;  // every world_*.json and the manifest
inline constexpr uint32_t kPoolPruneAge = 600u;
inline constexpr uint32_t kAlbedoUnreadyFrames = 300u;  // an albedo-only copy with no ready mesh is released after this long
inline constexpr uint32_t kPoolGhostKeyMax = 64u;  // instances per mesh key kept as overlap-retirement poses
inline constexpr float kPoolGhostOverlap = 0.05f;  // fraction of the smaller box a fresher pose must overlap
inline constexpr size_t kPoolMaxMeshes = 8192u;
inline constexpr uint32_t kPoolMassRetireMeshes = 32u;  // one compaction retiring this many: a map change (diagnostic)
// A map change sweeps static instances not seen since it, from this many frames after it: copies resume at
// F+1 and are resolved at the present of F+3; settle = slots + 2 leaves a margin for one retry.
inline constexpr uint32_t kPoolMapSettleFrames = kPoolStagingSlots + 2u;
// Mesh capture verification: a mesh is admitted once two captures in a row
// decode to the same mesh; after this many captures without that it is
// rejected as unstable (its buffers change between frames).
inline constexpr uint32_t kPoolMeshMaxCaptures = 4u;
inline constexpr size_t kPoolMismatchMaxMeshes = 256u;  // mesh mismatch histories kept (diagnostic)
inline constexpr size_t kPoolDumpMaxAlphaKeys = 256u;   // alpha_keys[] in world_pool.json
inline constexpr size_t kPoolDumpMaxAlphaRefusals = 32u;  // alpha_refusals_by_vs[] in world_pool.json
inline constexpr size_t kPoolDumpMaxMeshDetail = 256u;  // mesh_failed[], failed_meshes_detail[], mesh_mismatches[], mismatch_meshes_detail[]
inline constexpr size_t kPoolDumpMaxNoMeshKeys = 32u;  // alpha_no_mesh_keys[] in world_pool.json
inline constexpr size_t kPoolDumpMaxStaleDynamic = 256u;  // stale_dynamic[] in world_pool.json
inline constexpr size_t kPoolDumpMaxDynamicCandidates = 12u;  // dynamic_candidates[] in world_pool.json
inline constexpr size_t kPoolDumpMaxShadowCoverage = 15u;     // shadow_coverage[] in world_pool.json
inline constexpr uint32_t kPoolDumpStaleFrames = 30u;     // stale_dynamic: camera-visible, not followed for more frames than this
inline constexpr size_t kPoolNoMeshKeysMax = 4096u;  // alpha keys with no mesh tracked by frame and count (diagnostic)
inline constexpr size_t kPoolFirstRawCount = 16u;  // raw index values kept per read (first_raw)
inline constexpr uint32_t kPoolMeshRetryRounds = 3u;      // unstable meshes captured again this many times
inline constexpr uint32_t kPoolMeshRetryFrames = 180u;    // frames before each new round
inline constexpr uint32_t kPoolLifecycleLogLines = 200u;  // orphan, moving and identity log lines per session (each its own)
inline constexpr uint32_t kPoolMeshFailLogLines = 64u;    // mesh failure log lines per pool reset
inline constexpr uint32_t kPoolMismatchLogLines = 32u;  // capture mismatches written to ReShade.log per pool reset
// Instance scale limits before 2026-10-06 round 7 (A/B switch "legacy scale limits").
inline constexpr float kPoolLegacyMinScale = 0.05f;
inline constexpr float kPoolLegacyMaxScale = 50.f;
inline constexpr uint32_t kPoolTrackedBloomWords = 1024u;  // 65536-bit filter of VB/IB handles meshes come from
inline constexpr size_t kPoolMaxInstances = 2000000u;
// Instance motion probe (path 2 discovery, diagnostic only): world vs
// prevWorld of every instance read back. Buckets of the largest per-element
// difference in float ULPs: 0, 1, 2-3, 4-15, 16-255, 256-65535, more (also
// sign change or non-finite).
inline constexpr size_t kPoolMotionUlpBuckets = 7u;
// Buckets of the translation difference in meters: 0, <=1e-6, <=1e-5, <=1e-4,
// <=1e-3, <=1e-2, <=1e-1, <=1, more (also non-finite).
inline constexpr size_t kPoolMotionMeterBuckets = 9u;
inline constexpr float kPoolMotionMovedMeters = 1e-3f;  // translation difference counted as moved
inline constexpr float kPoolMotionMovedBasis = 1e-4f;   // basis element difference counted as moved (rotation)
inline constexpr uint32_t kPoolMotionUlpNoise = 3u;     // largest difference still called float noise
inline constexpr size_t kPoolMotionMaxSamples = 24u;    // per sample list
inline constexpr uint32_t kPoolMotionSamplesPerFamily = 2u;
inline constexpr size_t kPoolMotionMaxMeshKeys = 4096u;
// Moving rigid objects (path 2, P2a). The game fills prevWorld (last frame's
// world, for motion vectors) in camera passes only; shadow passes leave it
// zero. M1 measured camera sightings of unmoved objects bit-exact (except
// near-zero basis elements, ~3e-8). A camera sighting moves when prevWorld
// differs beyond these limits; its mesh becomes dynamic (PoolDynamicMesh).
inline constexpr float kPoolMovingMeters = 1e-5f;  // translation; also at least 4 ULP of the coordinate
inline constexpr float kPoolMovingBasis = 1e-5f;   // basis element, times the largest basis element (>= 1)
inline constexpr uint32_t kPoolMovingHoldFrames = 2u * kPoolRecaptureFrames;
// PrunePool runs at frame % 60 == kPoolPrunePhase, off the orphan grid (frame % 10 == 0).
inline constexpr uint32_t kPoolPrunePhase = 5u;
// A TLAS rebuild in a present delays the orphan pass by at most this many presents.
inline constexpr uint32_t kPoolOrphanDeferFrames = 3u;
inline constexpr uint32_t kPoolHotHoldFrames = 300u;  // release hold for keys released or orphan-retired before (per-frame path kept through repeated operations)
inline constexpr uint32_t kPoolGhostHoldFrames = 40u;  // one 30-frame sample interval plus margin, for the overlap rule only
inline constexpr uint32_t kPoolFollowRelinkFrames = 8u;     // unseen frames a moving instance may be relinked across
// prevWorld trace (diagnostic, read-only): three draw keys, kPoolTraceFrames
// camera copies each (see PoolPrevTrace).
inline constexpr uint32_t kPoolTraceFrames = 120u;
inline constexpr uint32_t kPoolTraceMaxElements = 4u;
inline constexpr size_t kPoolTraceKeys = 3u;
inline constexpr uint32_t kPoolTraceWaitFrames = 1800u;
inline constexpr uint32_t kPoolTraceActiveFrames = 600u;
inline constexpr float kPoolTraceFarMeters = 1.f;
inline constexpr float kPoolTraceFarBasis = 1.5f;
inline constexpr float kPoolTraceSwayMeters = 0.1f;
inline constexpr float kPoolTraceSwayBasis = 0.1f;
inline constexpr uint32_t kPoolTraceStillSightings = 4u;
inline constexpr size_t kPoolTraceMaxRecords = 1500u;
inline constexpr size_t kPoolMaxDynamicKeys = 4096u;
inline constexpr size_t kPoolMaxDynamicDraws = 4096u;  // P2b: draws of flagged meshes recorded per present
inline constexpr uint64_t kPoolDynamicArenaBytes = uint64_t{8} << 20;  // P2b: copied instance slices and args per present
inline constexpr uint32_t kPoolHeldSlots = 128u;
inline constexpr uint32_t kPoolHeldElements = 16u;
inline constexpr uint64_t kPoolHeldSlotBytes = kPoolHeldElements * kPoolInstanceStride + kPoolIndirectArgsBytes;
inline constexpr uint64_t kPoolHeldArenaBytes = kPoolHeldSlots * kPoolHeldSlotBytes;
inline constexpr uint32_t kPoolLightChurnSamples = 3u;  // consecutive fresh poses across frames, each within kPoolTraceSwayMeters of the one before, that flag a light-only key moving
inline constexpr float kPoolHeldTwinMeters = 1.0f;     // a live light key this close to a held key replaces the held copy
inline constexpr uint32_t kPoolDynamicInstances = 32768u;             // P2b: expanded instance records per present
inline constexpr size_t kPoolMotionRuleSamples = 16u;
inline constexpr float kPoolRegionMinSize = 64.f;
inline constexpr float kPoolRegionMaxSize = 512.f;
inline constexpr float kPoolWindSwayRangeMin = 25.f;
inline constexpr float kPoolWindSwayRangeMax = 1044.f;
inline constexpr float kPoolRegionRayMargin = 10.f;  // = the maximum trace-ray distance (world_settings.hpp); rays reach this far past the range

// Why a scanned draw did not produce an instance copy. Non-rigid vertex
// shaders are counted per class in PoolStats::draws_by_vs_class instead.
enum class PoolSkip : uint8_t {
  None = 0,
  NotRigid,
  DrawState,         // rigid VS, but not an opaque depth-writing indexed triangle list (see PoolDrawState)
  AlphaTested,       // pixel shader cuts holes (alphaTestThreshold_g)
  PixelUnknown,      // pixel shader unclassified or unparsable
  NoInstanceSrv,     // nothing bound at t15
  NoCpuBase,         // b1 not bound or its value never seen on the CPU
  SliceRange,        // [base, base + count) outside the t15 buffer
  TooManyInstances,  // more than kPoolMaxInstancesPerDraw
  Cooldown,          // same draw identity copied less than kPoolRecaptureFrames ago
  NoStaging,         // staging ring not ready (first frame, or slot being read)
  BudgetFull,        // staging slot full this frame
  WindOpaque,        // wind vertex shader with an opaque pixel shader: not alpha foliage, refused while alpha_foliage is on
  Count,
};

inline const char* PoolSkipName(PoolSkip skip) {
  switch (skip) {
    case PoolSkip::NotRigid:         return "not_rigid";
    case PoolSkip::DrawState:        return "draw_state";
    case PoolSkip::AlphaTested:      return "alpha_tested";
    case PoolSkip::PixelUnknown:     return "pixel_unknown";
    case PoolSkip::NoInstanceSrv:    return "no_instance_srv";
    case PoolSkip::NoCpuBase:        return "no_cpu_base";
    case PoolSkip::SliceRange:       return "slice_range";
    case PoolSkip::TooManyInstances: return "too_many_instances";
    case PoolSkip::Cooldown:         return "cooldown";
    case PoolSkip::NoStaging:        return "no_staging";
    case PoolSkip::BudgetFull:       return "budget_full";
    case PoolSkip::WindOpaque:       return "wind_opaque";
    default:                         return "none";
  }
}

// First failing condition of the pool draw-state gate, in check order.
enum class PoolDrawState : uint8_t {
  Ok = 0,
  NotIndexed,     // Draw / DrawInstanced(Indirect)
  NoBuffers,      // no vertex or index buffer bound
  NoDepthTarget,  // no depth-stencil view bound
  IndexCount,     // fewer than 3 indices, or not a multiple of 3
  Blend,          // blending on render target 0 (transparent, decals, clouds)
  NoDepthTest,
  NoDepthWrite,
  Topology,       // not a triangle list
  Count,
};

inline const char* PoolDrawStateName(PoolDrawState state) {
  switch (state) {
    case PoolDrawState::NotIndexed:    return "not_indexed";
    case PoolDrawState::NoBuffers:     return "no_buffers";
    case PoolDrawState::NoDepthTarget: return "no_depth_target";
    case PoolDrawState::IndexCount:    return "index_count";
    case PoolDrawState::Blend:         return "blend";
    case PoolDrawState::NoDepthTest:   return "no_depth_test";
    case PoolDrawState::NoDepthWrite:  return "no_depth_write";
    case PoolDrawState::Topology:      return "topology";
    default:                           return "ok";
  }
}

// Why a world matrix failed the plausibility check (first failing test).
enum class PoolMatrixReject : uint8_t {
  None = 0,
  NonFinite,
  ZeroScale,   // an axis shorter than 1e-6: collapsed / hidden instance
  FarAway,     // translation beyond +-kPoolMaxPosition: parked placeholder or horizon piece
  SmallScale,  // an axis shorter than kPoolMinScale
  LargeScale,  // an axis kPoolMaxScale or longer
  Skewed,      // two axes nearly parallel
  Count,
};

inline const char* PoolMatrixRejectName(PoolMatrixReject reject) {
  switch (reject) {
    case PoolMatrixReject::NonFinite:  return "non_finite";
    case PoolMatrixReject::ZeroScale:  return "zero_scale";
    case PoolMatrixReject::FarAway:    return "far_away";
    case PoolMatrixReject::SmallScale: return "small_scale";
    case PoolMatrixReject::LargeScale: return "large_scale";
    case PoolMatrixReject::Skewed:     return "skewed";
    default:                           return "none";
  }
}

// Camera-visibility inputs of one instance, read from its InstanceParam
// (contract::kColorOffset / kParamOffset; formula in shader_contract.hpp).
struct PoolVisibility {
  bool valid = false;   // the drawing VS declares the contract layout
  float color[4] = {};  // w: opacity
  float param[4] = {};  // x: near-fade start (m), y: near-fade 1/range, z: dither flip when > 0
};

// Draw facts a copy carries to its resolve (PoolPendingCopy::pass). The view
// comes from the vertex shader (contract::VsView): a render target is bound in
// shadow passes too, so it says nothing about the pass.
inline constexpr uint8_t kPoolPassCamera = 1u;      // VS projects with the scene camera
inline constexpr uint8_t kPoolPassVisibility = 2u;  // the VS instance element has the contract visibility layout
inline constexpr uint8_t kPoolPassNearFadePs = 4u;  // the PS applies the map-object near fade
inline constexpr uint8_t kPoolPassLight = 8u;       // VS projects with the light (shadow maps)
inline constexpr uint8_t kPoolPassAlpha = 16u;       // PS alpha-tests (cutout material), admitted only with alpha_foliage on
inline constexpr uint8_t kPoolPassWind = 32u;        // wind VS admitted as its rest pose with an opaque or alpha-tested PS (alpha_wind_opaque on)

struct PoolSighting {
  uint8_t pass = 0u;     // kPoolPass* bits
  uint32_t ps_hash = 0u;
};

// Alpha material of a draw key (its first sighting): view (the SRV handle bound to t0, not the
// resource; 0 when unreadable), threshold, UV scroll and swizzle from the material cbs.
struct PoolAlphaMaterial {
  uint64_t view = 0u;
  uint64_t resource = 0u;  // the t0 resource (diagnostics only; decisions use view)
  float threshold = 0.f;
  float scroll[2] = {};
  uint32_t swizzle = 0u;
};

// Which parts of a material differ from the first one (conflict_fields). Conflict is decided on
// the first four bits; kPoolAlphaDiffResource marks a view whose resource differs too.
inline constexpr uint8_t kPoolAlphaDiffView = 1u;
inline constexpr uint8_t kPoolAlphaDiffSwizzle = 2u;
inline constexpr uint8_t kPoolAlphaDiffThreshold = 4u;
inline constexpr uint8_t kPoolAlphaDiffScroll = 8u;
inline constexpr uint8_t kPoolAlphaDiffResource = 16u;

// UV layout verdict of a draw's vertex input (ClassifyPoolUvLayout), for diagnostics.
enum class PoolUvVerdict : uint8_t {
  NotEvaluated,
  Ok,
  NoTexcoord,
  TexcoordOtherSlot,
  TexcoordUnsupportedFormat,
  TexcoordBeyondStride,
};

// NORMAL0 verdict of a draw's vertex input (ClassifyPoolNormal0), for diagnostics. OtherSlot normals are still
// decoded when they share the TEXCOORD0 stream (ResolvePoolNormalStream).
enum class PoolNormalVerdict : uint8_t {
  NotEvaluated,
  Ok,
  NoNormal,
  OtherSlot,
  UnsupportedFormat,
  BeyondStride,
  Count,
};

inline constexpr uint32_t kPoolLayoutElementsMax = 16u;
inline constexpr uint32_t kPoolVbSlotsMax = 8u;

struct PoolLayoutElement {
  char semantic[12] = {};
  uint32_t index = 0u;
  uint32_t slot = 0u;
  uint32_t offset = 0u;
  uint32_t format = 0u;
};

struct PoolVertexBufferSlot {
  uint32_t slot = 0u;
  uint64_t handle = 0u;
  uint32_t stride = 0u;
  uint64_t offset = 0u;
};

// The vertex buffer slots bound at a direct draw (up to kPoolVbSlotsMax, in slot order).
struct PoolVertexBuffers {
  uint32_t count = 0u;
  std::array<PoolVertexBufferSlot, kPoolVbSlotsMax> slots = {};
};

// TEXCOORD0 bound in a vertex buffer slot other than 0: its own stream, copied with the
// vertex range. buffer.handle 0 = no such stream.
struct PoolUvStream {
  reshade::api::resource buffer = {0u};
  uint32_t slot = 0u;            // TEXCOORD0's buffer binding (0 = interleaved with the positions)
  uint64_t offset = 0u;          // the slot's byte offset
  uint32_t stride = 0u;          // the slot's stride
  uint32_t element_offset = 0u;  // TEXCOORD0 offset within the stride
  reshade::api::format format = reshade::api::format::unknown;
  uint64_t size = 0u;            // buffer size (bounds of the copy)
};

// Vertex input of a draw key's mesh: the UV verdict and the first elements, for diagnostics.
struct PoolAlphaLayout {
  bool valid = false;  // ClassifyPoolUvLayout ran
  PoolUvVerdict verdict = PoolUvVerdict::NotEvaluated;
  PoolNormalVerdict normal_verdict = PoolNormalVerdict::NotEvaluated;
  bool uv_exists = false;
  uint32_t uv_slot = 0u;
  uint32_t uv_offset = 0u;
  uint32_t uv_format = 0u;
  uint32_t vertex_stride = 0u;
  uint32_t element_total = 0u;
  std::array<PoolLayoutElement, kPoolLayoutElementsMax> elements = {};
  bool vbs_known = false;  // false for indirect draws (their slots are not read)
  PoolVertexBuffers vbs;
};

// Material held by a draw key or a mesh. conflict_fields and conflict_incoming describe the
// first conflict; the material held stays the first readable one.
// The material part (what a mesh keeps for every mesh, ON or OFF).
struct PoolAlphaMaterialState {
  PoolAlphaMaterial material;
  bool conflict = false;
  uint8_t conflict_fields = 0u;
  PoolAlphaMaterial conflict_incoming;
};

// A draw key's state: its material and its vertex input layout (ON only; kept out of meshes).
struct PoolAlphaState : PoolAlphaMaterialState {
  PoolAlphaLayout layout;
};

// A copy of an alpha-tested draw's source texture (mip 0), made at draw time and blitted into the atlas
// once its mesh is resident. One copy per source texture: the draw keys that sample it are its refcount
// (keys). It is freed when no key is left (their invalidation) or alpha_foliage goes off; a blitted copy
// freed this way is copied again on demand.
struct PoolAlphaSource {
  uint64_t texture = 0u;                // source texture handle (alpha_source_by_texture)
  bool texture_dead = false;            // the game destroyed the texture: the copy is kept until its keys go
  uint64_t hold_until = 0u;             // keyless copy (no key yet): kept until this frame, 0 = none
  reshade::api::resource proxy = {0u};  // empty while its copy is being made
  reshade::api::format format = reshade::api::format::unknown;  // the format of the view the game bound
  uint64_t bytes = 0u;                  // proxy bytes (kAlphaSourceBytesMax)
  bool blitted = false;                 // the atlas has been filled from it at least once
  bool albedo_only = false;             // captured for the material atlas, no alpha key uses it (separate budget)
  uint32_t capture_frame = 0u;          // frame the copy was reserved (age_frames in the dump)
  uint32_t unready_since = 0u;          // albedo-only: first frame no key had a ready mesh, 0 = none
  std::unordered_set<uint64_t> keys;    // draw keys that use this texture
};
// The GPU stage's numbers as the pool last saw them (written under g_pool.mutex by SyncLiveAlpha at the start of
// each present, so they lag one present; the trace fields come from the last readback). Read by the dump and the panel.
struct PoolAlphaGpuStats {
  uint32_t slices_used = 0u;
  uint64_t blits = 0u;             // slices filled since the atlas was created
  uint32_t blits_frame = 0u;       // slices filled at the last present
  uint32_t proxies = 0u;           // source copies live
  uint64_t proxy_bytes = 0u;       // bytes of the live source copies
  uint64_t cap_refused = 0u;       // admissions without a slice (atlas full)
  uint32_t tlas_instances = 0u;    // alpha-tested instances in the TLAS
  uint32_t waiting = 0u;           // alpha-tested instances left out of the TLAS (no slice yet)
  uint64_t tests = 0u;             // trace: triangle hits tested against the atlas (last readback)
  uint64_t cut = 0u;               // trace: of those, cut
  float blit_ms = -1.f;            // GPU ms of the blits (-1: not measured)
  float trace_ms = -1.f;           // GPU ms of the last trace dispatch (-1: not measured)
};

// The albedo GPU stage's numbers as the pool last saw them (written under g_pool.mutex by SyncLiveAlbedo at the
// start of each present, so they lag one present). Read by the dump.
struct PoolAlbedoGpuStats {
  uint32_t sources = 0u;              // unique t0 copies with a slice
  uint32_t slices_used = 0u;
  uint32_t materials_used = 0u;
  uint32_t keys_mapped = 0u;
  uint32_t cap_refused_slices = 0u;
  uint32_t cap_refused_materials = 0u;
  uint64_t copies = 0u;               // source copies made for material-atlas draws
  uint64_t refused = 0u;              // material-atlas draws whose source was not copied
  uint32_t tlas_albedo_instances = 0u;
  uint32_t tlas_alpha_albedo_instances = 0u;
  uint32_t slices_total = 0u;  // layers of the live atlas (A43b preset)
  uint32_t slice_size = 0u;
  uint32_t character_keys = 0u;  // A44b: character albedo keys mapped to a material
  uint32_t character_uses = 0u;  // A44b: character albedo keys a deform capture used within kAlbedoUnreadyFrames
};

// A44b: a character's t0 base colour as an albedo key (OnDeformCaptureDraw). SyncLiveAlbedo maps it like a static draw
// key, with scroll 0: the captured UV already carries the scroll.
struct PoolCharacterAlbedo {
  uint32_t seen_frame = 0u;  // last frame a captured character draw sampled this texture with this swizzle
  uint32_t swizzle = 0u;     // cb_tex_swizzle bit 0; A44b.3: t0 sampler address codes in bits 1..2 (u) and 3..4 (v)
};

// A43d: a static draw key whose pixel shader maps t0 in world XZ (kTraitPlanarAlbedo): its material carries the density
// in place of mesh UVs.
struct PoolPlanarAlbedo {
  float density = 0.f;    // cb_local.planarMap0Density_g: uv = density / 100 * (x * sign(N.y), z)
  uint32_t swizzle = 0u;  // cb_tex_swizzle bit 0
};

// A63: the material of a non-alpha atlas-only static draw key beyond t0 (alpha keys keep theirs in WorldMesh::alpha_state).
struct PoolStaticAlbedo {
  float scroll[2] = {};   // cb_local.uvScroll0_g
  uint32_t swizzle = 0u;  // bit 0 cb_tex_swizzle, bits 1..4 s0 address U/V, bit 6 kTraitWorldScaleUv
  float tint[3] = {1.f, 1.f, 1.f};  // cb_local.diffuseMapColor0_g
  bool tinted = false;    // the tint was read (the pixel shader uses diffuseMapColor0_g)
};

// One live albedo-only source copy, for the dump only (published by SyncLiveAlbedo under the pool lock).
struct PoolAlbedoSourceDump {
  uint64_t id = 0u;
  uint64_t texture = 0u;
  uint64_t keys = 0u;
  uint64_t ready_keys = 0u;
  bool texture_dead = false;
  bool sliced = false;
  uint32_t age_frames = 0u;
  bool keyless = false;
};

// The atlas maps, for the dump only (the panel copies PoolAlphaGpuStats every UI frame and must not copy them). Copied
// under the pool lock by SyncLiveAlpha at each store change, with alpha_foliage on.
struct PoolAlphaDumpMaps {
  uint64_t store_version = ~uint64_t{0};  // data->store_version the maps were copied at
  std::unordered_map<uint64_t, uint32_t> slice_of_uid;  // copy of AlphaGpu::slot_of_uid
  std::unordered_set<uint64_t> indirect_uids;           // copy of AlphaGpu::indirect_uids
  std::unordered_set<uint64_t> resident_uids;           // mesh uids in the live store (slot_by_uid)
};

struct WorldMesh {
  uint64_t mesh_key = 0u;  // first draw key that produced this mesh
  uint64_t uid = 0u;       // never reused; the live BVH store keys GPU meshes by it
  uint32_t mesh_id = 0u;
  uint32_t source_vs_hash = 0u;
  uint32_t triangle_count = 0u;
  float bbox_min[3] = {};
  float bbox_max[3] = {};
  std::vector<std::array<float, 3>> positions;
  std::vector<std::array<float, 2>> uvs;  // per position; empty when the layout has no UV
  std::vector<uint32_t> normals;          // A61 P3: per position, PackOctNormal; empty when the layout has no NORMAL0
  uint32_t uv_slot = 0u;  // TEXCOORD0 buffer binding of the captured UV stream
  std::vector<uint32_t> indices;  // flat, three per triangle
  uint64_t signature = 0u;        // content hash (positions + indices + UVs)
  uint32_t live_keys = 0u;        // draw keys still mapped to this mesh
  // Provenance (diagnostic): the draw whose copies produced the mesh.
  uint32_t capture_frame = 0u;
  uint64_t source_vb = 0u;
  uint64_t source_ib = 0u;
  bool from_indirect = false;
  uint32_t writes_after_capture = 0u;  // game writes to its VB/IB seen since (the mesh may be stale)
  uint32_t captures = 0u;              // captures it took
  bool verified = false;               // the last two captures decoded to the same mesh
  bool admitted_by_retry = false;      // admitted after a retry round (kPoolMeshRetryRounds)
  uint32_t source_vb_usage = 0u;       // reshade::api::resource_usage / resource_flags bits of its VB and IB
  uint32_t source_vb_flags = 0u;
  uint32_t source_ib_usage = 0u;
  uint32_t source_ib_flags = 0u;
  // Sampled draws of it per view; how many camera draws used a pixel shader
  // that near-fades (GetPoolCameraVisibility).
  uint32_t camera_draws = 0u;
  uint32_t camera_near_fade_draws = 0u;
  uint32_t light_draws = 0u;
  uint32_t camera_ps_hash = 0u;  // latest camera-draw pixel shader (display)
  // A draw key of this mesh was seen moving in a camera view (PoolDynamicMesh)
  // while "keep moving objects out" was on: no instance of it is admitted.
  bool dynamic = false;
  // Alpha-tested material (MarkPoolMeshAlpha): no instance is admitted (AdmitPoolInstance refuses it).
  bool alpha = false;
  PoolAlphaMaterialState alpha_state;  // material and conflict of its alpha keys (AbsorbPoolAlphaMaterial)
};

struct WorldInstance {
  uint64_t mesh_key = 0u;  // draw key it was admitted through; retired with it
  uint32_t mesh_id = 0u;
  uint32_t source_vs_hash = 0u;
  uint8_t kind = static_cast<uint8_t>(CandidateKind::Inst4x3Row);
  uint8_t source = static_cast<uint8_t>(InstanceSource::CanonicalInstance);
  uint32_t matrix_floats = kPoolWorldFloats;
  float matrix[16] = {};
  float inverse_world[16] = {};  // inverse of the affine matrix (ComputeMatrixInverse), at admission
  float bounds_min[3] = {};
  float bounds_max[3] = {};
  float param2[3] = {};  // InstanceParam.param2 at admission (wind sway)
  // Provenance (diagnostic).
  uint32_t first_frame = 0u;  // first sighting of this (mesh, matrix)
  uint32_t admit_frame = 0u;
  float admit_camera[3] = {};
  bool admit_camera_valid = false;
  // Follow mode (FollowPoolMovingInstance).
  bool dynamic = false;  // admitted for a moving mesh (its pose follows the object)
  uint32_t last_follow_frame = 0u;
  uint32_t follows = 0u;  // pose updates
  uint64_t id = 0u;       // PoolState::next_instance_id, never reused
  uint32_t tlas_entry_frame = 0u;  // cache diagnostics: frame of the first TLAS rebuild that held it (0 = never)
  PoolVisibility visibility;  // camera-visibility inputs at admission
};

struct InstanceKey {
  uint64_t mesh_key = 0u;
  uint64_t matrix_hash = 0u;
  bool operator==(const InstanceKey& other) const {
    return mesh_key == other.mesh_key && matrix_hash == other.matrix_hash;
  }
};

struct InstanceKeyHash {
  size_t operator()(const InstanceKey& key) const {
    return static_cast<size_t>(key.mesh_key * 1099511628211ull ^ key.matrix_hash);
  }
};

struct ObservedInstance {
  uint32_t count = 0u;       // frames it was seen in (kept counting after admission, diagnostic)
  uint32_t first_frame = 0u;
  uint32_t last_frame = 0u;
  uint32_t vs_hash = 0u;
  bool admitted = false;
  bool rejected = false;
  float matrix[kPoolWorldFloats] = {};
  float param2[3] = {};
  // Per view (kept after admission): frames seen, and the latest inputs.
  uint32_t camera_frames = 0u;  // drawn by a camera VS
  uint32_t light_frames = 0u;   // drawn by a light VS (shadow maps)
  uint32_t last_camera_frame = 0u;
  uint32_t last_light_frame = 0u;
  uint32_t camera_sightings = 0u;            // camera draws that read it
  uint32_t camera_near_fade_sightings = 0u;  // ... with a pixel shader that near-fades
  uint32_t camera_ps_hash = 0u;              // latest camera-draw pixel shader (display)
  PoolVisibility camera_visibility;
  PoolVisibility light_visibility;
  // Admitted as a duplicate of an instance reached through another draw key
  // (same mesh content and matrix): that key, whose observation also receives
  // this one's sightings. 0 otherwise.
  uint64_t merged_mesh_key = 0u;
};

// Positions and triangles of one decoded mesh (vertices remapped in first-use order).
struct PoolDecodedMesh {
  std::vector<std::array<float, 3>> positions;
  std::vector<std::array<float, 2>> uvs;  // per position, when the layout has a decodable UV
  std::vector<uint32_t> normals;          // A61 P3: per position, PackOctNormal of NORMAL0 when the layout has one
  std::vector<std::array<uint32_t, 3>> triangles;
  std::array<float, 3> bbox_min = {0.f, 0.f, 0.f};
  std::array<float, 3> bbox_max = {0.f, 0.f, 0.f};
};

// What the next copy of a queued mesh reads.
enum class PoolMeshPhase : uint8_t {
  Indices = 0,  // the draw's index range
  Vertices,     // the vertex range those indices cover
  Uvs,          // the same vertex range of the TEXCOORD0 stream (PoolUvStream)
};

inline const char* PoolMeshPhaseName(PoolMeshPhase phase) {
  return phase == PoolMeshPhase::Indices ? "indices" : phase == PoolMeshPhase::Vertices ? "vertices" : "uvs";
}

// An unstable mesh waiting for its next capture round.
struct PoolMeshRetry {
  uint32_t next_frame = 0u;
  uint32_t rounds = 0u;  // rounds given so far
};

// poison_staging: what a mesh copy's first bytes were when it was read.
struct PoolStagingDiag {
  bool poisoned = false;         // filled in (the switch was on for this read)
  uint32_t slot = 0u;
  uint32_t ordinal = 0u;         // the copy's place in its slot's read list
  uint64_t staging_offset = 0u;
  uint64_t copied = 0u;
  uint32_t begin_mod16 = 0u;     // wanted bytes start at (staging offset + skip) % 16
  uint32_t sentinel_words = 0u;  // poison words in [staging_offset, + copied)
  uint32_t sentinel_head = 0u;   // poison words among the first head_words
  uint32_t head_words = 0u;      // words of the first 64 B that the copy covers
  uint32_t head_bytes = 0u;      // first raw bytes kept (48 at most)
  uint8_t head[48] = {};
  uint64_t head_hash = 0u;       // FNV of head
  const char* head_class = "";   // ClassifyPoolStagingHead
};

// poison_staging: a mesh copy from source offset 0 in a slot whose guard was written.
struct PoolGuardCopy {
  uint64_t mesh_key = 0u;
  PoolMeshPhase phase = PoolMeshPhase::Indices;
  uint32_t ordinal = 0u;      // the copy's place in its slot's read list
  bool queued = false;        // its request was current when the slot was taken
  uint64_t staging_offset = 0u;
  uint64_t size = 0u;         // wanted bytes
  uint64_t copied = 0u;       // bytes copied
  uint64_t source_size = 0u;  // copied == source_size: the whole source buffer
  bool all_poison = false;    // its own range held only poison words at resolve
};

// poison_staging: the last written guard and its slot's copies from source offset 0.
struct PoolGuardScan {
  uint32_t written_words = 0u;   // non-poison words in [0, kPoolMeshGuardBytes)
  uint32_t extent = 0u;          // guard bytes up to and including the last non-poison byte
  uint32_t zero_copies = 0u;     // copies in the slot from source offset 0
  uint32_t unlanded = 0u;        // of those, ranges still all poison
  uint32_t vertex_matches = 0u;  // of the unlanded, whole-buffer vertex copies of `extent` bytes
  PoolGuardCopy copies[kPoolGuardCopies] = {};  // the first of them, in slot order
};

// poison_staging: a head read from a slot (per slot, the last kPoolResidueCycles cycles).
struct PoolResidue {
  uint64_t offset = 0u;
  uint64_t head_hash = 0u;
  uint64_t mesh_key = 0u;
  uint64_t cycle = 0u;
};

// One complete capture of a queued mesh (diagnostic: mesh_failed and mesh_mismatches history).
struct PoolCaptureRecord {
  uint32_t frame = 0u;
  uint32_t indices_frame = 0u;
  uint32_t vertices_frame = 0u;
  bool indices_served_indirect = false;
  bool vertices_served_indirect = false;
  uint64_t indices_source_offset = 0u;
  uint64_t vertices_source_offset = 0u;
  uint32_t min_vertex = 0u;
  uint32_t max_vertex = 0u;
  uint64_t indices_raw_hash = 0u;
  uint64_t vertices_raw_hash = 0u;
  uint64_t signature = 0u;
  uint64_t index_signature = 0u;
  bool written = false;
  uint32_t vertices = 0u;
  uint32_t triangles = 0u;
  int64_t first_diff_triangle = -1;  // -1: no difference from the previous capture
  size_t differing_triangles = 0u;
  float before[9] = {};  // corners of the first differing triangle, previous capture
  float after[9] = {};   // and this capture
  PoolStagingDiag staging;
};

// A mesh whose captures disagreed (world_pool.json mesh_mismatches): its draw and capture history.
struct PoolMeshMismatch {
  uint32_t draw_frame = 0u;
  uint32_t draw_serial = 0u;
  std::vector<PoolCaptureRecord> history;
};

// A failed mesh and what its draw showed (world_pool.json mesh_failed).
struct PoolMeshFailure {
  PoolStagingDiag staging;  // the last read of the mesh (poison_staging)
  const char* reason = "";
  uint32_t vs_hash = 0u;
  uint32_t frame = 0u;
  uint32_t captures = 0u;
  uint32_t index_count = 0u;
  uint32_t first_index = 0u;
  int32_t base_vertex = 0;
  uint32_t vertex_stride = 0u;
  uint32_t min_vertex = 0u;
  uint32_t max_vertex = 0u;
  uint64_t vb_size = 0u;
  uint64_t ib_size = 0u;
  bool from_indirect = false;
  int32_t pos_offset = 0;
  uint32_t vb_usage = 0u;
  uint32_t vb_flags = 0u;
  uint32_t ib_usage = 0u;
  uint32_t ib_flags = 0u;
  bool written = false;
  bool logged = false;  // its log line was written (present)
  std::vector<PoolCaptureRecord> history;  // its captures (diagnostic)
  PoolMeshPhase phase = PoolMeshPhase::Indices;
  uint32_t index_size = 0u;
  uint32_t instance_count = 0u;
  uint64_t vb_handle = 0u;
  uint64_t ib_handle = 0u;
  uint64_t vb_offset = 0u;
  uint64_t ib_offset = 0u;
  uint64_t buffer_key = 0u;
  uint32_t raw_index_min = 0u;  // raw index values, before the base vertex
  uint32_t raw_index_max = 0u;
  uint32_t first_raw[kPoolFirstRawCount] = {};
  uint64_t raw_hash = 0u;  // FNV of the first 4 KiB of the bytes read
};

// One queued mesh: the draw that first showed the geometry, its position
// layout and, after the index read, the vertices it uses.
struct PoolMeshRequest {
  uint64_t mesh_key = 0u;
  uint64_t serial = 0u;      // copies in flight carry it; a re-queued key gets a new one
  uint64_t buffer_key = 0u;  // the VB/IB bindings a draw must have to serve its copies
  uint32_t vs_hash = 0u;
  uint32_t last_frame = 0u;  // queued, last sighting, or last copy issued or read
  uint32_t queued_frame = 0u;  // frame the request was queued (capture wait for the diagnostics)
  PoolStagingDiag staging;   // the last read (poison_staging)
  DrawRecord draw;
  int32_t pos_offset = 0;
  reshade::api::format pos_format = reshade::api::format::unknown;
  int32_t uv_offset = -1;  // -1: no decodable UV
  reshade::api::format uv_format = reshade::api::format::unknown;
  int32_t normal_offset = -1;  // A61 P3: NORMAL0 in stream 0 or in the uv stream; -1: none
  reshade::api::format normal_format = reshade::api::format::unknown;
  bool normal_in_uv_stream = false;      // NORMAL0 shares the TEXCOORD0 stream (normal_offset is within its stride)
  PoolUvStream uv;                       // TEXCOORD0 in another slot (buffer 0: none)
  bool atlas_only = false;               // atlas-only draw: over-cap UVs finish the mesh instead of failing it
  bool uv_refresh = false;               // re-reads UVs/normals of an existing mesh; never creates or replaces a mesh
  bool refresh_uvs = false;              // uv_refresh: an atlas draw, its UVs may fill the mesh (else only normals)
  std::vector<uint8_t> vertex_bytes;     // the vertex read, held until the uv read decodes it
  PoolMeshPhase phase = PoolMeshPhase::Indices;
  bool in_flight = false;
  bool from_indirect = false;
  bool written = false;  // its VB/IB was written by the game while queued (diagnostic)
  std::vector<uint32_t> indices;  // absolute vertex indices, after the index read
  uint32_t min_vertex = 0u;
  uint32_t max_vertex = 0u;
  // Verification: the previous complete capture, applied once the next one
  // decodes to the same mesh.
  uint32_t captures = 0u;
  bool verified = false;  // set when the latest capture matched the previous one
  bool has_previous = false;
  uint64_t previous_signature = 0u;
  uint64_t previous_index_signature = 0u;  // absolute indices of the previous capture
  uint32_t previous_frame = 0u;
  uint32_t previous_min_vertex = 0u;
  uint32_t previous_max_vertex = 0u;
  PoolDecodedMesh previous;
  // The draws that served this capture's copies (diagnostic): indirect or not,
  // and the copy source offsets.
  bool indices_served_indirect = false;
  bool vertices_served_indirect = false;
  uint64_t indices_source_offset = 0u;
  uint64_t vertices_source_offset = 0u;
  uint64_t previous_indices_source_offset = 0u;  // the previous capture's copies (mismatch diagnostics)
  uint64_t previous_vertices_source_offset = 0u;
  uint32_t indices_frame = 0u;
  uint32_t vertices_frame = 0u;
  uint64_t indices_raw_hash = 0u;  // FNV of the bytes read (diagnostic)
  uint64_t vertices_raw_hash = 0u;
  uint32_t raw_index_min = 0u;  // raw index values, before the base vertex
  uint32_t raw_index_max = 0u;
  uint32_t first_raw[kPoolFirstRawCount] = {};
  std::vector<PoolCaptureRecord> records;  // one per complete capture, at most kPoolMeshMaxCaptures
};

// One mesh copy in a staging slot.
struct PoolMeshCopy {
  uint64_t mesh_key = 0u;
  uint64_t serial = 0u;
  PoolMeshPhase phase = PoolMeshPhase::Indices;
  uint64_t staging_offset = 0u;
  uint64_t skip = 0u;    // bytes before the wanted range (the source is copied 4-byte aligned)
  uint64_t size = 0u;    // wanted bytes
  uint64_t copied = 0u;  // bytes copied
  uint64_t source = 0u;  // VB or IB handle, for the log
  uint64_t source_offset = 0u;
  uint64_t source_size = 0u;  // the source buffer's size (poison_staging guard scan)
};

struct PoolPendingCopy {
  uint64_t cb_offset = 0u;
  uint64_t slice_offset = 0u;
  uint32_t count = 0u;  // instances copied (the window for an indirect draw)
  int32_t cpu_base = 0;
  uint32_t frame = 0u;
  uint32_t vs_hash = 0u;
  uint32_t ps_hash = 0u;
  uint8_t pass = 0u;       // kPoolPass* bits of the draw
  uint64_t mesh_key = 0u;  // 0 for an indirect draw until its args are read
  // Indirect draws only: the draw record in PoolStagingSlot::indirect_draws
  // (its counts are filled from the args at resolve), the args location and
  // the draw identity whose next window the args decide.
  uint32_t indirect_index = UINT32_MAX;
  uint64_t args_offset = 0u;
  uint64_t schedule_key = 0u;
  bool trace_only = false;  // prevWorld trace copy: not counted, not queued, not stamped
  bool follow = false;      // moving key in follow mode: the copy bypassed the cooldown
  PoolAlphaMaterial alpha;  // indirect alpha draws: material read at the draw, flagged at resolve
  uint32_t alpha_index = UINT32_MAX;  // indirect alpha draws only: PoolStagingSlot::indirect_alpha entry
  uint32_t wind_index = UINT32_MAX;  // indirect wind rest draws only: PoolStagingSlot::indirect_wind entry
};

// Normal copies keep the per-identity cooldown. Follow and Trace bypass it.
enum class PoolCopyKind : uint8_t { Normal, Follow, Trace };

// Indirect alpha draws only (ON): the slot bindings and TEXCOORD0 stream read at the draw, kept out of
// PoolPendingCopy so every copy stays small with alpha_foliage off.
struct PoolIndirectAlpha {
  PoolUvStream uv;
  PoolVertexBuffers vbs;
  bool vbs_known = false;
  uint64_t source = 0u;  // alpha source id of the keyless copy (CapturePoolAlphaSource), 0 = none
  bool atlas = false;
  uint64_t albedo_texture = 0u;  // sliced texture mapped without a copy (albedo-only keyless capture)
  PoolPlanarAlbedo planar;
  bool planar_valid = false;
  bool multilayer = false;  // A51: the pixel shader has kTraitMultiLayerAlbedo
  PoolStaticAlbedo static_albedo;
  bool static_valid = false;
};

struct PoolStagingSlot {
  reshade::api::resource buffer = {0u};
  uint64_t used = 0u;
  uint64_t follow_used = 0u;  // bytes of Follow copies in `used`
  bool resolving = false;
  std::vector<PoolPendingCopy> copies;
  std::vector<DrawRecord> indirect_draws;
  std::vector<PoolIndirectAlpha> indirect_alpha;  // parallel to the alpha copies' alpha_index
  std::vector<WindSwayParams> indirect_wind;  // parallel to the wind copies' wind_index
  // Mesh copies of the same frame, in their own buffer.
  reshade::api::resource mesh_buffer = {0u};
  uint64_t mesh_used = 0u;
  uint64_t mesh_lane = 0u;  // bytes of the copy staged at offset 0 (0: lane free)
  std::vector<PoolMeshCopy> mesh_copies;
};

struct PoolMatrixSample {
  uint8_t reason = 0u;  // PoolMatrixReject (None for near-miss samples)
  float matrix[kPoolWorldFloats] = {};
};

// First sighting of a (mesh, rounded placement); a later sighting with a
// different exact matrix is a near miss (see ObservePoolInstance).
struct PoolNearEntry {
  uint64_t matrix_hash = 0u;
  float matrix[kPoolWorldFloats] = {};
};

struct PoolSchedule {
  uint32_t copy_frame = 0u;
  uint32_t next_frame = 0u;
  uint32_t indirect_window = 0u;  // indirect draws: next window (0 = not known yet)
  // G3b: the last non-empty indirect args of this identity (index count 0 = not learned); the GPU cache keys its mesh by them.
  uint32_t indirect_index_count = 0u;
  uint32_t indirect_first_index = 0u;
  int32_t indirect_vertex_offset = 0;
  bool indirect_last_empty = false;  // A58: the last resolve read index or instance count 0 (GPU-culled)
  bool follow = false;            // moving key in follow mode: copies bypass the cooldown
};

// One instance sighting of the motion probe (see PoolMotionStats).
struct PoolMotionSample {
  uint32_t vs_hash = 0u;
  uint64_t mesh_key = 0u;
  uint32_t frame = 0u;
  uint8_t pass = 0u;          // kPoolPass* bits of the draw
  bool indirect = false;
  uint32_t draw_instances = 0u;  // instances the draw read back
  uint32_t element = 0u;         // this instance's element in the draw
  uint32_t draw_moved = 0u;      // elements of the draw counted as moved
  bool repeat = false;           // the same (mesh, world) was seen in an earlier frame
  uint32_t observed_frames = 0u; // frames that (mesh, world) was seen in before
  bool admitted = false;         // that (mesh, world) was already an instance
  uint32_t ulps = 0u;            // largest element difference, world vs prevWorld
  float meters = 0.f;            // translation difference
  float basis = 0.f;             // largest basis element difference
  float world[kPoolWorldFloats] = {};
  float prev_world[kPoolWorldFloats] = {};
};

// What prevWorld (InstanceParam @48, the matrix the game's VS projects with
// prevViewProj_g for motion vectors) holds relative to world. A "repeat"
// sighting is one whose exact (mesh, world) the pool saw in an earlier frame:
// the object has not moved since, so if prevWorld is last frame's world it
// differs from world by float noise at most. A "first" sighting is a matrix
// not seen before (a new object, or one that moved).
struct PoolMotionStats {
  uint64_t repeat = 0u;
  uint64_t first = 0u;
  uint64_t exact = 0u;  // world and prevWorld bitwise equal
  uint64_t nonfinite = 0u;  // prevWorld has a non-finite element
  std::array<uint64_t, kPoolMotionUlpBuckets> repeat_ulps = {};
  std::array<uint64_t, kPoolMotionUlpBuckets> first_ulps = {};
  std::array<uint64_t, kPoolMotionMeterBuckets> repeat_meters = {};
  std::array<uint64_t, kPoolMotionMeterBuckets> first_meters = {};
  uint32_t max_repeat_ulps = 0u;
  float max_repeat_meters = 0.f;
  // Moved: translation difference > kPoolMotionMovedMeters or a basis element
  // difference > kPoolMotionMovedBasis.
  uint64_t moved = 0u;
  uint64_t moved_repeat = 0u;  // moved although the same world was seen before
  uint64_t moved_indirect = 0u;
  uint64_t moved_camera = 0u;  // drawn by a camera VS
  uint64_t moved_light = 0u;   // drawn by a light VS
  // Copies (draws read back) with at least one moved element, and how many
  // of them had every element moved.
  uint64_t moving_draws = 0u;
  uint64_t moving_draws_all = 0u;
  uint64_t moving_draws_indirect = 0u;
  uint64_t moving_draw_instances = 0u;  // elements of those draws
  uint32_t moved_meshes = 0u;  // distinct mesh keys seen moving (PoolMotionDetail)
  // Per view (M1 found prevWorld zero in shadow passes).
  uint64_t camera_repeat = 0u;
  uint64_t camera_repeat_exact = 0u;
  uint64_t camera_zero_prev = 0u;  // camera sightings with prevWorld all zero
  uint64_t light_repeat = 0u;
  uint64_t light_zero_prev = 0u;
  // The P2a rule (PoolSightingMoves) on camera sightings: how many it calls
  // prevWorld-differs, and how many of those had a (mesh, world) already seen
  // in an earlier frame (stale: not counted as moving).
  uint64_t rule_moving = 0u;
  uint64_t rule_stale = 0u;
};

// Sample lists and keys of the motion probe: kept out of PoolStats, which the
// panel copies every frame. Reset with the stats.
struct PoolMotionDetail {
  std::vector<PoolMotionSample> moved_samples;   // first sightings that moved
  std::vector<PoolMotionSample> repeat_samples;  // repeat sightings beyond float noise
  std::unordered_set<uint64_t> moved_mesh_keys;  // meshes seen moving (capped)
  bool moved_mesh_keys_full = false;
  std::vector<PoolMotionSample> rule_stale_samples;  // rule_stale cases
};

// P2b: one draw of a flagged (mesh.dynamic) mesh, recorded at draw time for the present. Fields only: the
// world matrix is read by the GPU expansion from the copied instance slice.
struct PoolDynamicDraw {
  uint64_t mesh_key = 0u;
  uint32_t vs_hash = 0u;
  uint8_t pass = 0u;          // kPoolPassCamera / kPoolPassLight bits (gate.pass)
  bool indirect = false;
  int32_t base = 0;           // instance slice base (CPU b1 base)
  uint32_t count = 0u;        // direct: instance count; indirect: window (the args hold the real count)
  uint64_t args_offset = 0u;  // indirect: offset of the args in their buffer
  uint64_t arena = 0u;        // P2b: byte offset of the copied slice in the arena
  uint64_t args = 0u;         // P2b: byte offset of the copied args in the arena (indirect)
  uint32_t out = 0u;          // P2b: first expanded record of this present
  reshade::api::resource buffer = {0u};  // P2b: the arena (copy destination)
};
struct PoolHeldDraw { PoolDynamicDraw draw; uint32_t slot = 0u; size_t index = 0u; };
struct PoolLightTrail { float world[kPoolWorldFloats] = {}; uint32_t frame = 0u; uint32_t chain = 0u; };

// A draw key seen moving in a camera view (path 2, P2a), with its evidence.
struct PoolDynamicMesh {
  uint32_t vs_hash = 0u;
  uint32_t first_frame = 0u;
  uint32_t last_frame = 0u;  // last moving sighting
  uint64_t moving_sightings = 0u;
  uint64_t indirect_sightings = 0u;
  float max_meters = 0.f;  // translation difference world - prevWorld
  float max_basis = 0.f;
  uint32_t retired_instances = 0u;  // admitted instances of its mesh removed when it became dynamic
  uint32_t retired_orphans = 0u;    // instances of its key retired as orphans (RetirePoolOrphans)
  uint64_t blocked = 0u;            // admissions refused since
  uint64_t follows = 0u;            // pose updates of its instances (follow mode)
  bool moving_now = true;           // moving evidence not yet released (see NotePoolCameraMotion)
  uint32_t released = 0u;           // times released by a still sighting
  uint64_t records_from_camera = 0u;     // P2b records of its draws from a camera view (RecordPoolDynamicDraw)
  uint64_t records_from_light = 0u;      // P2b records of its draws from a light view
  uint32_t last_camera_record_frame = 0u;
  uint32_t last_light_record_frame = 0u;
  uint64_t refused_alpha = 0u;      // RecordPoolDynamicDraw refusals: alpha-tested
  uint64_t refused_deferred = 0u;   // refusals: deferred context
  uint64_t refused_cap = 0u;        // refusals: arena, record or instance caps
  uint64_t refused_unflagged = 0u;  // refusals: its mesh is not flagged
  float world[kPoolWorldFloats] = {};       // the sighting with the largest translation difference
  float prev_world[kPoolWorldFloats] = {};
};

struct PoolFamilyStats {
  uint8_t vs_class = 0u;
  uint64_t draws = 0u;
  uint64_t indirect_draws = 0u;
  uint64_t copied = 0u;
  uint64_t instances_seen = 0u;
  uint32_t admitted = 0u;
  uint32_t base_mismatch = 0u;
  uint32_t rejected_matrix = 0u;
  uint32_t near_misses = 0u;
  float near_miss_max_delta = 0.f;  // largest element difference among near misses
  uint32_t mesh_mismatches = 0u;    // capture mismatches of meshes first queued by this VS
  uint32_t mesh_unstable = 0u;
  // Motion probe (PoolMotionStats).
  uint64_t motion_repeat = 0u;
  uint64_t motion_first = 0u;
  uint64_t motion_moved = 0u;
  uint64_t motion_moved_indirect = 0u;
  uint32_t motion_max_repeat_ulps = 0u;
  float motion_max_moved_meters = 0.f;
  uint32_t motion_moved_samples = 0u;
  uint32_t motion_repeat_samples = 0u;
  std::array<uint64_t, static_cast<size_t>(PoolSkip::Count)> skips = {};
  std::array<uint64_t, static_cast<size_t>(PoolDrawState::Count)> draw_state = {};
  std::array<uint32_t, static_cast<size_t>(PoolMatrixReject::Count)> matrix_rejects = {};
  std::vector<PoolMatrixSample> reject_samples;
  std::vector<PoolMatrixSample> near_miss_samples;  // pairs: first sighting, then the near miss
};

struct PoolRefusalCounts {
  uint64_t refused_off = 0u;  // alpha admissions refused: alpha_foliage off
  uint64_t conflict = 0u;     // alpha admissions refused: mesh conflict
  uint64_t no_uv = 0u;        // alpha admissions refused: mesh has no UVs
  uint64_t admitted = 0u;     // alpha admissions taken
  uint64_t no_mesh = 0u;      // alpha sightings whose draw key has no mesh yet
};

// An alpha draw key with no mesh: its sightings (alpha_no_mesh_keys in world_pool.json).
struct PoolNoMeshKey {
  uint32_t vs_hash = 0u;
  uint32_t first_frame = 0u;
  uint32_t last_frame = 0u;
  uint64_t count = 0u;
};

// A camera-pass atlas draw of a static mesh without UVs whose UVs could not be re-read (uv_refresh_refused in world_pool.json).
struct PoolUvRefusal {
  uint32_t mesh_id = 0u;
  uint32_t vs_hash = 0u;
  uint32_t vb_stride = 0u;
  const char* reason = "";
  PoolAlphaLayout layout;
};

// Wind VS draws of one scan path (direct: per draw; indirect: per call, its sub-draws are not expanded).
struct PoolWindDraws {
  uint64_t draws = 0u;
  uint64_t rest = 0u;          // admitted as the wind rest pose
  uint64_t alpha = 0u;         // alpha-tested pixel shader on the wind VS
  uint64_t gate_skipped = 0u;  // refused by the gate
  // Sway inputs read per attempted draw, [0] cb_scene (b0), [1] cb_local (b5). Codes: 0 ok, 1 slot unbound,
  // 2 buffer untracked, 3 mirror short. last_fail_*: size and mirrored bytes of the last failed read of each slot.
  uint64_t cb_read[2][4] = {};
  uint64_t last_fail_size[2] = {};
  uint64_t last_fail_valid[2] = {};
};

// One sway of the last TLAS pass: the inputs and the displacement it applied (the first kPoolWindSamples applied).
struct PoolWindSample {
  uint64_t id = 0u;
  uint64_t mesh_key = 0u;
  float origin[3] = {};
  WindSwayParams params;
  float param2[3] = {};
  float displacement[3] = {};
  float magnitude = 0.f;
  float bound[3] = {};
  float weight = 1.f;
  float cap = 0.f;
  float raw_magnitude = 0.f;
  float extent = 0.f;
  uint8_t outcome = 0u;  // 0 applied (samples are recorded at the applied point only)
};

// Sway accounting of the last TLAS pass (rebuild or refit).
struct PoolWindPass {
  uint64_t frame = 0u;
  bool refit = false;
  bool switch_on = false;
  uint32_t wind_key_instances = 0u;  // instances of wind rest-pose keys in the pass
  uint32_t no_inputs = 0u;           // of those: no sway inputs for the key
  uint64_t no_input_first_key = 0u;  // the first key without inputs
  uint32_t applied = 0u;
  uint32_t skipped_nonfinite = 0u;
  uint32_t skipped_range = 0u;
  uint32_t far_skipped = 0u;
  uint32_t zero_disp = 0u;  // applied with |displacement| < 1e-4
  uint32_t clamped = 0u;    // applied with the raw displacement above the cap
  float weight_min = 1.f;   // of the applied: min and max of 1/(flexibility+1)
  float weight_max = 0.f;
  float clamp_ratio_max = 0.f;  // max of raw |displacement| / cap
  float raw_max_m = 0.f;        // max of the raw (uncapped) |displacement|
  PoolWindSample samples[8];
};

struct PoolStats {
  // Draw admission (counted per scanned draw).
  std::array<uint64_t, static_cast<size_t>(contract::VsClass::Count)> draws_by_vs_class = {};
  std::array<uint64_t, static_cast<size_t>(PoolSkip::Count)> skips = {};
  std::array<uint64_t, static_cast<size_t>(PoolDrawState::Count)> draw_state = {};
  uint64_t copied_draws = 0u;
  // Scanned draws recorded on a command list other than the immediate one
  // (deferred contexts); direct and indirect.
  uint64_t draws_on_deferred = 0u;
  uint64_t indirect_on_deferred = 0u;
  // Indirect draws (sub-draws seen while scanning; also counted above).
  std::array<uint64_t, static_cast<size_t>(contract::VsClass::Count)> indirect_by_vs_class = {};
  uint64_t indirect_copied = 0u;
  uint64_t indirect_resolved = 0u;
  uint64_t indirect_empty = 0u;      // args with zero indices or instances
  uint64_t indirect_truncated = 0u;  // instance_count larger than the copied window
  uint64_t indirect_dead = 0u;       // VB/IB released before the args were read
  uint64_t indirect_window_instances = 0u;  // instances copied for indirect draws (sum of windows)
  uint64_t indirect_first_copies = 0u;      // copied with the full window: identity not read before
  // Read back.
  uint64_t base_verified = 0u;
  uint64_t base_mismatch = 0u;
  int32_t last_mismatch_cpu = 0;
  int32_t last_mismatch_gpu = 0;
  uint32_t map_failures = 0u;
  uint32_t staging_failures = 0u;
  uint64_t instances_seen = 0u;
  uint64_t rejected_matrix = 0u;
  std::array<uint64_t, static_cast<size_t>(PoolMatrixReject::Count)> matrix_rejects = {};
  uint64_t near_misses = 0u;
  uint64_t moving_instances = 0u;  // world != prevWorld at the draw (diagnostic)
  PoolMotionStats motion;
  // Moving rigid objects (P2a).
  uint32_t dynamic_keys = 0u;          // draw keys seen moving
  uint32_t dynamic_cap_drops = 0u;     // moving keys not recorded (kPoolMaxDynamicKeys)
  uint32_t dynamic_meshes_marked = 0u; // meshes flagged dynamic (counts re-flags after a switch change)
  uint32_t dynamic_retired = 0u;       // admitted instances removed with them
  uint64_t dynamic_blocked = 0u;       // admissions refused
  // Alpha-tested foliage.
  uint64_t alpha_draws = 0u;           // alpha-tested draws seen (material read or not)
  uint64_t alpha_cb_unavailable = 0u;  // material not readable (unbound, offset, untracked): fails closed
  uint64_t alpha_conflicts = 0u;       // keys whose draws read differing materials (first readable one kept)
  uint64_t alpha_meshes_conflicted = 0u;  // meshes that took a conflicting key (refused until the conflict clears)
  uint64_t alpha_conflict_refused = 0u;   // admissions refused: mesh conflict
  uint64_t alpha_refused_off = 0u;     // admissions refused: alpha_foliage off
  uint64_t alpha_no_uv = 0u;           // admissions refused: mesh has no UVs
  uint64_t alpha_uv_stream_mismatch = 0u;  // a queued key seen with another TEXCOORD0 buffer (its request keeps the first)
  uint64_t alpha_removed = 0u;         // instances removed by the alpha flag or the switch
  uint64_t alpha_uv_requeues = 0u;     // meshes captured without UVs and queued again for them (once per key)
  uint64_t alpha_source_copies = 0u;   // source textures copied for alpha draws (CapturePoolAlphaSource)
  uint64_t albedo_source_copies = 0u;  // source textures copied for material-atlas (static) draws
  uint64_t albedo_source_refused = 0u;  // material-atlas draws whose source was not copied
  uint64_t albedo_indirect_refs = 0u;
  uint64_t alpha_source_refused = 0u;  // alpha draws whose source was not copied (texture kind, caps, deferred, failure)
  uint64_t alpha_source_refused_bytes = 0u;   // of those: the byte cap (kAlphaSourceBytesMax) was reached
  uint64_t alpha_source_refused_format = 0u;  // of those: the bound view's format is unknown or typeless
  uint64_t alpha_source_refused_view = 0u;  // of those: the bound view does not belong to the bound t0 resource
  uint64_t alpha_source_refused_cap = 0u;       // of those: the copy cap (per frame, sources) or the byte cap was reached
  uint64_t alpha_source_refused_deferred = 0u;  // of those: drawn on a deferred context (no copy there)
  uint64_t alpha_source_refused_type = 0u;      // of those: texture kind, view format, or the bound view is not the t0 texture
  uint64_t alpha_source_refused_failed = 0u;    // of those: the copy could not be made (the keys are refused)
  // Material atlas (albedo-only) split diagnostics; the last two are gauges refreshed at the present.
  uint64_t albedo_refused_sources_cap = 0u;
  uint64_t albedo_refused_frame_cap = 0u;
  uint64_t albedo_refused_bytes = 0u;
  uint64_t albedo_refused_type = 0u;
  uint64_t albedo_retries = 0u;
  uint64_t albedo_uv_over_cap = 0u;
  uint64_t albedo_live_sources = 0u;
  uint64_t albedo_textures_sliced = 0u;
  uint64_t albedo_unready_freed = 0u;   // albedo-only copies released for having no ready mesh for kAlbedoUnreadyFrames
  uint64_t albedo_copies_avoided = 0u;  // albedo-only captures mapped to an already-sliced texture (no copy made)
  uint64_t albedo_sliced_copies_freed = 0u;  // albedo-only copies freed once their texture was sliced
  uint64_t albedo_dead_freed = 0u;      // albedo-only copies freed when the game destroyed their texture
  uint64_t albedo_dead_textures = 0u;   // sliced textures the game destroyed
  uint64_t albedo_jobs = 0u;            // ready albedo source jobs in SyncLiveAlbedo (gauge)
  uint64_t albedo_can_blit_false = 0u;  // SyncLiveAlbedo presents where EnsureAlbedoGpu returned false
  uint64_t albedo_acquired = 0u;        // albedo atlas slices acquired in SyncLiveAlbedo
  uint64_t albedo_blit_ok = 0u;         // albedo atlas blits that succeeded
  uint64_t albedo_mirror_reblits = 0u;  // A55 M3: legacy slices blitted from a bindless mirror mip (Bindless -> Legacy Atlas)
  uint64_t albedo_blit_fail = 0u;       // albedo atlas blits that failed
  uint64_t albedo_purged_unused = 0u;   // albedo atlas slices purged because no material used them
  uint64_t albedo_post_blit_freed = 0u;  // albedo-only copies freed immediately after a successful blit
  uint64_t albedo_meshes_with_uvs = 0u;  // gauges from the pool snapshot in SyncLiveAlbedo
  uint64_t albedo_meshes_total = 0u;
  uint64_t uv_refresh_queued = 0u;
  uint64_t uv_refresh_done = 0u;         // appended in RefreshLiveMeshUvs
  uint64_t uv_refresh_mismatch = 0u;
  uint64_t uv_refresh_mismatch_range = 0u;     // A63 M3: buckets of uv_refresh_mismatch (copy range refused)
  uint64_t uv_refresh_mismatch_decode = 0u;    // vertex decode failed
  uint64_t uv_refresh_mismatch_vertices = 0u;  // decoded vertices differ from the mesh, or nothing to fill
  uint64_t uv_refresh_skipped = 0u;      // no live slot for the uid, or its slot already has UVs
  uint64_t normal_refresh_pool = 0u;     // A62 M2: normals filled into a pool mesh (uv refresh or dedup promotion)
  uint64_t normal_refresh_done = 0u;     // live slots whose vertex.w was rewritten (RefreshLiveMeshUvs)
  uint64_t meshes_with_normals = 0u;     // gauges from SyncLiveAlbedo: static pool meshes with NORMAL0 (of albedo_meshes_total)
  uint64_t live_meshes_with_normals = 0u;  // live slots with has_normals
  std::array<uint64_t, static_cast<size_t>(PoolNormalVerdict::Count)> normal_verdicts = {};  // per queued mesh/refresh request
  uint64_t normals_cpu_smooth = 0u;      // A63 M2: static meshes whose normals came from positions + indices
  uint64_t normals_vb = 0u;              // A63 M2: static meshes whose normals came from a decoded NORMAL0 stream
  uint64_t planar_trait_draws = 0u;      // atlas-only draws with kTraitPlanarAlbedo (direct + indirect)
  uint64_t planar_fail_cb_offset = 0u;   // planar read failed: non-zero b5 CB offset
  uint64_t planar_fail_read = 0u;        // planar read failed: b5 ReadTrackedCbBytes
  uint64_t planar_fail_density = 0u;     // planar read failed: non-finite or zero density
  uint64_t planar_fail_swizzle = 0u;     // planar read failed: b10 offset or read
  uint64_t planar_registered = 0u;       // new planar keys inserted into albedo_planar_keys
  uint64_t planar_keys = 0u;             // size of albedo_planar_keys (gauge)
  uint64_t planar_ready = 0u;            // planar keys ready in SyncLiveAlbedo (gauge)
  uint64_t planar_materials = 0u;        // planar keys mapped to an albedo material in SyncLiveAlbedo (gauge)
  uint64_t multilayer_ready = 0u;        // A52: multi-layer keys ready in SyncLiveAlbedo (gauge)
  uint64_t multilayer_materials = 0u;    // A52: multi-layer keys mapped to an albedo material in SyncLiveAlbedo (gauge)
  uint64_t alpha_indirect_copies = 0u;   // keyless copies made for indirect alpha draws (mesh_key 0)
  uint64_t alpha_orphans_attached = 0u;  // keyless copies attached to their key at resolve
  uint64_t alpha_orphans_expired = 0u;   // keyless copies freed when their hold ran out (no resolve)
  uint64_t alpha_orphan_missed = 0u;     // resolves whose keyless copy was already gone
  uint64_t alpha_indirect_source_changed = 0u;  // resolves of a key already attached to another copy (the first is kept)
  uint64_t wind_refused_off = 0u;  // wind rest-pose admissions refused: alpha_wind_opaque (with alpha_foliage) off
  uint64_t wind_rest_draws = 0u;  // wind rest-pose draws gated in (alpha_wind_opaque with alpha_foliage on)
  uint64_t wind_sway_unread = 0u;  // wind rest-pose draws (direct) or calls (indirect) whose cb_scene or cb_local mirror could not be read (no sway for the key)
  uint32_t wind_sway_instances = 0u;  // instances swayed in the last TLAS pass (rebuild or refit)
  float wind_sway_max_m = 0.f;        // largest sway displacement of the last TLAS pass (metres)
  float wind_sway_bound_m = 0.f;      // largest amplitude bound applied to a leaf in the last TLAS pass (metres)
  uint64_t wind_sway_skipped_nonfinite = 0u;  // cumulative: sways skipped (rest pose kept) on a non-finite input or output
  uint64_t wind_sway_skipped_range = 0u;      // cumulative: sways skipped (rest pose kept) beyond kPoolMaxPosition
  PoolWindDraws wind_direct;    // wind VS draws, direct scan
  PoolWindDraws wind_indirect;  // wind VS draws, indirect scan
  PoolWindPass wind_pass;       // sway accounting of the last TLAS pass
  uint32_t tlas_wind_count = 0u;  // swayed wind instances in the TLAS as committed
  bool tlas_sway_on = false;      // sway switch as the TLAS was committed
  uint32_t tlas_wind_frame = 0u;  // frame of the rebuild that committed the TLAS
  uint64_t follow_hits = 0u;             // moving instances moved to their new pose
  uint64_t follow_admits = 0u;           // moving poses admitted without the stable count
  uint64_t follow_misses_skipped = 0u;   // moving sightings with no copy to follow (not admitted)
  uint64_t follow_rejected_bounds = 0u;  // pose updates refused (bounds)
  uint64_t follow_budget_skips = 0u;     // follow copies refused by the slot share
  uint64_t max_slot_used = 0u;           // largest staging slot fill at resolve (bytes)
  uint64_t max_follow_used = 0u;         // largest follow part of a staging slot at resolve (bytes)
  uint64_t orphans = 0u;                 // orphans found by the last RetirePoolOrphans pass (refreshed every 10 frames)
  uint64_t orphans_retired = 0u;         // orphans removed by RetirePoolOrphans
  uint64_t follow_relinks = 0u;          // moving instances relinked across a gap (FollowPoolMovingInstance)
  uint32_t dynamic_released = 0u;      // meshes unflagged when their moving keys were released
  size_t dynamic_moving_keys = 0u;     // draw keys moving now (refreshed by UpdatePoolStats)
  uint32_t rejected_bounds = 0u;
  uint32_t dedup_instances = 0u;
  uint32_t instance_cap_drops = 0u;
  // Meshes.
  uint64_t mesh_index_copies = 0u;   // index ranges copied
  uint64_t mesh_vertex_copies = 0u;  // vertex ranges copied
  uint64_t mesh_copy_bytes = 0u;
  uint32_t mesh_budget_full = 0u;    // copies postponed: the frame's mesh staging was full
  uint32_t mesh_guard_hits = 0u;    // resolves whose guard held non-poison words (poison_staging)
  uint32_t mesh_guard_explained = 0u;  // hits with one unlanded source-offset-0 copy, a whole-buffer vertex copy of the extent
  uint32_t mesh_lane_copies = 0u;  // tiny whole-buffer vertex/uv copies staged at offset 0
  uint32_t mesh_lane_busy = 0u;    // tiny copies postponed: the slot's lane was taken
  PoolStagingDiag mesh_guard_last;  // the last such guard: slot, poison words, first 48 bytes
  PoolGuardScan mesh_guard_scan;   // that guard's extent and its slot's copies from source offset 0
  uint32_t mesh_dropped = 0u;        // copies read after their mesh was released or re-queued
  uint32_t mesh_expired = 0u;        // requests not drawn for kPoolPruneAge frames
  uint64_t mesh_deferred_skips = 0u; // draws on a deferred context that could have served a copy
  uint32_t mesh_failures = 0u;
  uint32_t mesh_dedup = 0u;
  uint32_t mesh_cap_drops = 0u;
  uint32_t alpha_identity_meshes = 0u;  // meshes added with an alpha material in their signature
  // Game writes to VB/IB that captured or queued meshes come from (diagnostic:
  // a written buffer may no longer hold the captured geometry).
  uint64_t tracked_buffer_writes = 0u;
  uint32_t requests_written = 0u;
  size_t meshes_written = 0u;  // refreshed by UpdatePoolStats
  // Compactions that retired at least kPoolMassRetireMeshes meshes (map changes).
  uint32_t mass_retirements = 0u;
  uint32_t map_instances_retired = 0u;  // static instances dropped by a map change (not seen since it, swept kPoolMapSettleFrames frames after)
  // Follow lag of camera-seen moving instances (RefitLiveTlas): frames since each was followed, last refit and max.
  uint32_t on_screen_lag_last = 0u;
  uint32_t on_screen_lag_max = 0u;
  // Mesh capture verification.
  uint32_t mesh_verified = 0u;            // admitted after two identical captures
  uint32_t mesh_capture_mismatches = 0u;  // a capture that differed from the previous one
  uint32_t mesh_unstable = 0u;            // rejected: kPoolMeshMaxCaptures without two identical in a row
  uint32_t mesh_retries = 0u;             // unstable meshes given another round (kPoolMeshRetryRounds)
  uint32_t meshes_admitted_by_retry = 0u;  // admitted after a retry round
  uint32_t last_mass_retire_frame = 0u;
  uint32_t last_mass_retire_meshes = 0u;
  // Changes of what GetPoolCameraVisibility decides for admitted instances
  // (each one asks the live BVH for a TLAS rebuild).
  uint64_t visibility_changes = 0u;
  uint32_t meshes_retired = 0u;
  uint32_t instances_retired = 0u;
  uint32_t resource_invalidations = 0u;
  std::string last_mesh_error;
  // Sizes (refreshed by UpdatePoolStats).
  size_t queued = 0u;
  size_t mesh_queue = 0u;      // waiting for a copy
  size_t mesh_retry = 0u;      // failed captures waiting for their next round
  size_t mesh_in_flight = 0u;  // copy issued, not read yet
  size_t meshes = 0u;
  size_t observed = 0u;
  size_t admitted = 0u;
  size_t region = 0u;
  size_t dynamic_live_keys = 0u;  // draw keys seen moving, still mapped
  size_t dynamic_meshes = 0u;     // meshes flagged dynamic now
  size_t dynamic_draws = 0u;      // P2b: flagged draws recorded in the last present
  uint64_t dynamic_copied = 0u;       // P2b: flagged draws copied at the draw (total)
  uint64_t dynamic_refused = 0u;      // P2b: flagged draws not recorded: caps or no arena (total)
  uint64_t dynamic_alpha_skipped = 0u;  // P2b: flagged alpha-tested draws not recorded (they stay in the TLAS) (total)
  uint64_t dynamic_deferred = 0u;     // P2b: flagged draws on a deferred list, not copied (total)
  uint64_t dynamic_arena_bytes = 0u;  // P2b: arena bytes reserved in the last present
  uint32_t dynamic_records = 0u;      // P2b: expanded records of the last present (reserved; validity is not read back)
  uint32_t dynamic_not_resident = 0u;  // P2b: draws of the last present whose mesh is not resident in the live store
  float dynamic_expand_cpu_ms = 0.f;  // P2b: CPU time of the last expansion table
  float dynamic_expand_cpu_ms_sum = 0.f;  // P2b: CPU time of every expansion table (gather on)
  float dynamic_expand_gpu_ms = 0.f;  // P2b: GPU time of the last expansion (resolved a present late)
  bool dynamic_ready = false;             // P2b: GPU objects ready (the expansion runs)
  uint32_t dynamic_instance_count = 0u;   // P2b: records of the last expansion (the trace reads them)
  uint32_t dynamic_trace_count = 0u;      // P2b: records bound to the last trace dispatch
  uint32_t dynamic_trace_frame = 0u;      // P2b: frame of the last trace dispatch
  uint32_t dynamic_tlas_per_frame = 0u;   // P2b: 1 when the TLAS was built with the per-frame switch on
  uint32_t dynamic_tlas_partition = 0u;   // P2b: TLAS instances [partition, end) are the dynamic ones
  uint32_t dynamic_tlas_p2b_skipped = 0u;  // P2b: flagged instances left out of the TLAS by the last build
  uint64_t dynamic_expand_presents = 0u;  // P2b: expansion passes (ExpandLiveDynamic calls, total)
  uint64_t dynamic_expand_empty = 0u;     // P2b: passes with no flagged draw in the present (total)
  uint64_t dynamic_expand_failed = 0u;    // P2b: passes that failed to set up or upload (total)
  uint64_t dynamic_flagged_total = 0u;    // P2b: meshes flagged dynamic now
  uint64_t dynamic_flagged_resident = 0u;  // P2b: flagged meshes resident in the live store now
  uint64_t dynamic_indirect_remaps = 0u;  // P2b: light-pass indirect schedule keys re-learned to another mesh key (total)
  uint64_t dynamic_indirect_unlearned = 0u;  // P2b: light-pass indirect draws with no learned mesh key (total)
  uint32_t dynamic_held_keys = 0u;
  uint32_t dynamic_held_emitted = 0u;
  uint32_t dynamic_light_flagged = 0u;
  size_t following = 0u;          // dynamic instances (following their object) now
  uint64_t scan_first_frame = 0u;
  uint64_t scan_last_frame = 0u;
};

struct PoolMotion {
  bool finite = true;    // prevWorld finite (world was checked plausible)
  bool exact = false;    // bitwise equal
  bool moved = false;    // beyond kPoolMotionMovedMeters / kPoolMotionMovedBasis
  uint32_t ulps = 0u;    // largest element difference
  float meters = 0.f;    // translation difference
  float basis = 0.f;     // largest basis element difference
};

// The prevWorld trace (diagnostic only): keys[0] = A (far flip), keys[1] = B
// (slow sway), keys[2] = C (static, admitted). A key in Active state records
// one camera copy per frame (world and prevWorld of each element, up to
// kPoolTraceMaxElements), trace-only copies included; nothing else reads them.
struct PoolPrevTrace {
  enum class KeyState : uint8_t { Waiting, Active, Done, GaveUp };
  struct Key {
    KeyState state = KeyState::Waiting;
    uint64_t mesh_key = 0u;
    uint32_t vs_hash = 0u;
    uint32_t selected_frame = 0u;
    uint32_t frames_recorded = 0u;
    uint32_t last_frame = 0u;   // frame of the last recorded copy
    uint32_t last_count = 0u;   // its instance count
    float last_world[kPoolWorldFloats] = {};  // its element 0
    uint32_t extra_camera_draws = 0u;         // further camera copies of the key in a frame
    uint32_t missed = 0u;                     // frames without a copy since the first
    // Evidence the key was selected on.
    float max_meters = 0.f;
    float max_basis = 0.f;
    uint64_t moving_sightings = 0u;
    uint64_t camera_sightings = 0u;
  };
  struct Record {
    uint8_t key = 0u;  // index into keys
    uint32_t frame = 0u;
    uint32_t element = 0u;
    uint32_t draw_instances = 0u;
    uint32_t camera_draws = 0u;  // camera copies of the key this frame recorded (always 1; more are extra_camera_draws)
    int32_t cpu_base = 0;
    bool trace_only = false;
    float world[kPoolWorldFloats] = {};
    float prev_world[kPoolWorldFloats] = {};
    bool prev_filled = false;
    PoolMotion prev_vs_world;
    bool has_last = false;  // element 0, the key's previous copy was the previous frame
    PoolMotion prev_vs_last;  // prev_world against the previous world
    float world_step_meters = 0.f;
  };
  uint32_t armed_frame = 0u;  // 0 = not armed
  bool written = false;
  std::vector<Record> records;
  std::array<Key, kPoolTraceKeys> keys = {};
};

// One pool instance whose bounds the inspect pixel's ray crosses (DescribeLiveCandidates), nearest first.
struct PoolInspectCandidate {
  uint64_t instance_id = 0u;
  uint64_t mesh_key = 0u;
  uint64_t mesh_uid = 0u;
  uint32_t vs_hash = 0u;
  const char* status = "";  // token: failed_mesh, conflicted, hidden, dynamic, in_tlas, not_uploaded, alpha_foliage_off, alpha_waiting, outside_region
  std::string reason;       // the status as text (the inspect line)
  int64_t tlas_index = -1;  // TLAS index when in the TLAS, else -1
  float entry = 0.f;        // ray distance where it enters the bounds
};

// The last inspect result (middle-click in a trace view), written to world_pool.json.
struct PoolInspectRecord {
  bool set = false;
  uint32_t frame = 0u;
  bool hit = false;
  uint64_t instance_id = 0u;  // PoolState instance id of the hit (0: none, or a moving instance)
  uint64_t mesh_uid = 0u;     // WorldMesh::uid of the hit (0: none, or a deform object)
  std::string hit_kind;       // "static_instance", "p2b_record", "deform_object" (empty: nothing hit)
  std::string deform_key;     // identity key (hex) of a deform_object hit (empty: none, or no longer in the object list)
  std::vector<std::string> lines;
  bool ray_valid = false;
  std::array<float, 3> ray_origin = {};
  std::array<float, 3> ray_direction = {};
  uint64_t crossing_instances = 0u;
  std::vector<PoolInspectCandidate> candidates;
};

// Why g_pool.revision moved; each bump sets its bit in PoolState::revision_sources_pending.
enum class PoolRevisionSource { Retire, Admit, Promote, Compact, NewMesh, Reset, Count };

// TLAS update timing (CPU ms per call), written under g_pool.mutex by bvh_live.hpp; world_pool.json "tlas_timing".
struct PoolTlasTiming {
  uint64_t rebuilds = 0u;  // RebuildLiveTlas calls (a failed build too); equals LiveBvhStats::tlas_rebuilds
  uint64_t rebuilds_refit_quality = 0u;
  uint64_t rebuilds_refit_failed = 0u;
  float rebuild_ms_last = 0.f;
  float rebuild_ms_max = 0.f;
  float rebuild_ms_sum = 0.f;
  uint64_t refits = 0u;  // refits that changed the TLAS; equals LiveBvhStats::tlas_refits
  float refit_ms_last = 0.f;  // every RefitLiveTlas call that ran (no-change and failed ones too)
  float refit_ms_max = 0.f;
  float refit_ms_sum = 0.f;
  uint64_t refits_after_drain = 0u;         // RefitLiveTlasAfterDrain calls that ran the refit
  uint64_t refit_after_drain_skipped = 0u;  // calls finding the TLAS already at the current dynamic_revision
  float after_drain_ms_last = 0.f;
  float after_drain_ms_max = 0.f;
  float after_drain_ms_sum = 0.f;
  uint32_t refits_since_rebuild = 0u;  // mirrors BvhDeviceData::tlas_refits_since_rebuild
  uint64_t revision_bumps[static_cast<size_t>(PoolRevisionSource::Count)] = {};
  uint64_t rebuilds_by_cause[3] = {};  // retire, admit, other
  float rebuild_ms_by_cause[3] = {};
  uint64_t rebuilds_mixed = 0u;  // rebuilds whose sources include both retire and admit
  float refit_phase_ms[4] = {};  // last refit: lock+copy, descriptors, nodes+validate, upload
  float rebuild_phase_ms_sum[5] = {};  // cumulative phase CPU ms (kCachePhaseNames), gather on
  float refit_phase_ms_sum[4] = {};    // cumulative phase CPU ms (names as refit_phase_ms), gather on
};

inline constexpr uint32_t kPoolResightGapEdges[4] = {120u, 600u, 1800u, 3600u};  // presents since retirement; an edge value goes to the upper bucket
inline constexpr size_t kPoolResightGapBuckets = 5u;
inline constexpr uint32_t kPoolResightHorizon = 7200u;  // presents; older retirements are swept when the tracker is full
inline constexpr size_t kPoolResightMax = 2u * kPoolMaxMeshes;

// Diagnostic: meshes retired by CompactPool and meshes captured again later with the same signature (re-sightings).
struct PoolResightCounters {
  uint64_t retired = 0u;
  uint64_t retired_retainable = 0u;
  uint64_t retired_tris = 0u;
  uint64_t retired_dropped = 0u;  // retirements not tracked (tracker full)
  uint64_t expired = 0u;          // tracked retirements swept by the horizon
  uint64_t new_meshes = 0u;       // meshes added to g_pool.meshes (merged captures excluded)
  uint64_t new_tris = 0u;
  uint64_t resights = 0u;
  uint64_t resights_retainable = 0u;
  uint64_t count_mismatch = 0u;     // same signature, other vertex or triangle count
  uint64_t revivable_tris = 0u;     // triangles of re-sightings with equal counts
  uint64_t drift_near_misses = 0u;  // same shape (rounded bounds and counts), other signature
  uint64_t gap[kPoolResightGapBuckets] = {};
  uint64_t capture_meshes = 0u;     // captured meshes that were added
  uint64_t capture_wait_sum = 0u;   // presents from queue to applied
  uint64_t capture_wait_max = 0u;
};

// Guarded by g_pool.mutex. Retire and Sight are defined after PoolMix.
struct PoolResightTracker {
  struct Entry {
    uint32_t retire_frame = 0u;
    uint32_t vertex_count = 0u;
    uint32_t triangle_count = 0u;
    uint64_t shape = 0u;
    bool retainable = false;
  };
  std::atomic_bool enabled{true};
  PoolResightCounters counters;
  std::unordered_map<uint64_t, Entry> by_signature;
  std::unordered_map<uint64_t, uint32_t> shape_count;
  uint32_t sweep_frame = 0u;
  void Retire(const WorldMesh& mesh, uint32_t frame);
  void Sight(const WorldMesh& mesh, uint32_t frame, uint32_t wait_frames);
};

struct PoolState {
  std::atomic_bool scan_active{false};
  bool scan_continuous = false;  // the scan has been on every frame since scan_since
  uint32_t scan_since = 0u;
  // Diagnostic switches (see the header comment).
  std::atomic_bool capture_meshes{true};
  std::atomic_bool scan_indirect{true};
  std::atomic_bool log_captures{false};
  std::atomic_bool verify_meshes{true};   // admit a mesh only after two identical captures
  std::atomic_bool retry_unstable{false};  // diagnostic: unstable captures get kPoolMeshRetryRounds more rounds
  std::atomic_bool legacy_scale{false};   // instance scale limits of round 6 (0.05 .. 50)
  std::atomic_bool exclude_moving{false};  // meshes seen moving in a camera view stay out of the static pool
  std::atomic_bool alpha_foliage{true};   // alpha-tested foliage (rigid, wind rest pose); session only, on by default
  std::atomic_bool alpha_indirect_source{true};  // indirect alpha draws get a source copy (alpha_foliage on only); on by default
  std::atomic_bool alpha_wind_opaque{true};      // wind with an opaque pixel shader admitted as rest pose (alpha_foliage on only)
  std::atomic_bool alpha_wind_sway{true};        // wind rest poses swayed in the TLAS (approximate, alpha_wind_opaque on only); session only
  std::atomic_bool follow_moving{true};    // moving meshes keep their instances, which follow the pose
  std::atomic_bool dynamic_per_frame{true};  // P2b: flagged meshes are expanded per frame (draw copies), kept out of the TLAS; session only
  // Mirrors of the atomic_bool switches above, bound to the settings system so the
  // Ray Tracing toggles survive a restart. Synced back to the atomics by SyncBvhSettings.
  float alpha_foliage_setting{1.f};
  float alpha_wind_sway_setting{1.f};
  float follow_moving_setting{1.f};
  float dynamic_per_frame_setting{1.f};
  float exclude_moving_setting{0.f};
  float scan_indirect_setting{1.f};
  // Mirrors of the BVH Diagnostics (Phase 1 World BVH) switches below.
  float scan_active_setting{0.f};
  float capture_meshes_setting{1.f};
  float log_captures_setting{0.f};
  float verify_meshes_setting{1.f};
  float retry_unstable_setting{0.f};
  float legacy_scale_setting{0.f};
  float poison_staging_setting{0.f};
  float alpha_indirect_source_setting{1.f};
  float alpha_wind_opaque_setting{1.f};
  PoolInspectRecord inspect;               // last inspect result (bvh_debug.hpp), written by DumpWorldPool
  std::atomic_bool poison_staging{false};  // diagnostic: mesh staging cpu-visible, poisoned after each read
  bool staging_poisoned = false;           // how the staging ring was created (EnsurePoolStaging)
  std::array<std::vector<PoolResidue>, kPoolStagingSlots> residue;  // ClassifyPoolStagingHead
  std::array<uint64_t, kPoolStagingSlots> residue_cycle{};          // resolves with mesh copies, per slot
  uint32_t mismatch_lines_logged = 0u;
  uint32_t mesh_fail_lines_logged = 0u;  // since the last pool reset
  uint32_t orphan_lines_logged = 0u;     // per session
  std::vector<uint32_t> orphan_seen;     // RetirePoolOrphans scratch: PoolInstanceLastSeen per instance
  uint32_t lifecycle_lines_logged = 0u;  // per session
  std::vector<std::string> pending_lines;  // flagged-moving lines, logged by the present block
  // CPU time of the pool hooks and of DrainPoolScan (PoolCpuTimer, nanoseconds): accumulated during a frame,
  // moved to the *_frame_us values (last frame) by SamplePerfPresent.
  std::atomic_uint64_t cpu_hook_us{0u};
  std::atomic_uint64_t cpu_drain_us{0u};
  std::atomic_uint64_t cpu_capture_us{0u};  // CPU time of the mesh capture (decode and apply), not the GPU read-back wait
  PoolResightTracker resight;
  std::atomic_uint64_t cpu_hook_frame_us{0u};
  std::atomic_uint64_t cpu_drain_frame_us{0u};
  std::atomic_uint64_t cpu_capture_frame_us{0u};
  // The immediate command list (set at present), to tell deferred-context draws apart.
  std::atomic_uint64_t immediate_cmd_list{0u};
  float region_size = 256.f;  // BVH range R (m): pooled instances within R of the camera are in the TLAS
  float wind_sway_range = kPoolWindSwayRangeMax;  // wind instances farther than this (Chebyshev, from the camera) keep their last pose in the refit; max = no limit. Session only, not saved
  std::mutex mutex;

  uint32_t logged_invalidations = 0u;  // stats.resource_invalidations at the last present

  // Camera at the slot being resolved, stamped on instances admitted there.
  float resolve_camera[3] = {};
  bool resolve_camera_valid = false;
  // Bloom filter of VB/IB handles in keys_by_resource, so the write events
  // only take the lock for buffers a mesh may come from. Bits are never
  // cleared (a stale bit only costs a lock and a lookup).
  std::array<std::atomic_uint64_t, kPoolTrackedBloomWords> tracked_bloom{};

  // Staging ring. Draws of the frame in flight write `write_slot`.
  reshade::api::device* staging_device = nullptr;
  std::array<PoolStagingSlot, kPoolStagingSlots> slots;
  uint32_t write_slot = 0u;

  // Meshes.
  std::unordered_map<uint64_t, PoolMeshRequest> mesh_requests;       // by mesh key
  std::unordered_map<uint64_t, PoolMeshRequest> uv_refresh_requests;  // UV-only re-reads of existing meshes, by draw key
  std::unordered_map<uint64_t, PoolUvRefusal> uv_refresh_refused;  // first refusal per draw key, at most kPoolDumpMaxNoMeshKeys
  std::unordered_set<uint64_t> uv_refreshed_uids;                     // drained by RefreshLiveMeshUvs
  std::unordered_map<uint64_t, std::vector<uint64_t>> mesh_waiting;  // buffer key -> keys waiting for a copy
  uint64_t next_mesh_serial = 1u;
  uint64_t next_mesh_uid = 1u;  // WorldMesh::uid, never reused (also not by ResetWorldPool)
  uint64_t next_instance_id = 1u;  // WorldInstance::id, never reused (also not by ResetWorldPool)
  std::unordered_set<uint64_t> mesh_queued;   // keys queued or captured since last invalidation
  std::unordered_map<uint64_t, PoolMeshFailure> failed_meshes;
  std::unordered_map<uint64_t, PoolMeshMismatch> mismatch_meshes;  // capped at kPoolMismatchMaxMeshes
  struct {
    std::atomic_uint64_t update{0u};
    std::atomic_uint64_t update_cmd{0u};
    std::atomic_uint64_t map{0u};
    std::atomic_uint64_t copy_region{0u};
    std::atomic_uint64_t copy_resource{0u};
    std::atomic_uint64_t tracked{0u};
  } write_events;  // hook calls seen (relaxed; diagnostic)
  std::unordered_map<uint64_t, PoolMeshRetry> mesh_retry;  // unstable meshes waiting for their next round
  std::unordered_map<uint64_t, uint32_t> mesh_by_key;
  std::unordered_map<uint64_t, uint32_t> mesh_by_signature;
  std::unordered_map<uint64_t, std::vector<uint64_t>> keys_by_resource;  // VB/IB handle -> draw keys
  std::unordered_set<uint64_t> invalidated_keys;  // pending observation cleanup
  bool retire_pending = false;
  bool rearm_pending = false;  // instances were removed since CompactPool last re-armed the admitted observations
  std::atomic_bool rebuild_this_present{false};  // RebuildLiveTlas ran in this present (DrainPoolScan consumes it)
  uint32_t orphan_deferred = 0u;  // presents the orphan pass has waited for a TLAS rebuild (at most kPoolOrphanDeferFrames)
  uint32_t map_change_frame = 0u;  // frame of the last mass retire awaiting its sweep; 0 = none
  // Episode of the instance set (cache diagnostics): bumped by a map change and by a pool reset.
  uint32_t episode_serial = 0u;
  uint32_t episode_start_frame = 0u;
  uint32_t episode_fresh_from = 0u;  // an instance last seen at or after this frame is fresh
  const char* episode_reason = "";
  uint64_t map_sweep_budget_skips = 0u;  // BudgetFull skips seen at the last present while a sweep is pending
  uint32_t map_sweep_skip_frame = 0u;  // frame those skips last changed; the sweep waits kPoolStagingSlots after it
  std::vector<WorldMesh> meshes;

  // Instances.
  std::unordered_map<InstanceKey, ObservedInstance, InstanceKeyHash> observations;
  std::unordered_set<uint64_t> admitted_keys;  // (mesh_id, matrix) already in `instances`
  std::vector<WorldInstance> instances;
  std::unordered_map<uint64_t, PoolNearEntry> near_index;  // (mesh, rounded placement) -> first sighting

  // VB/IB handles referenced by indirect copies not read back yet, and the
  // ones among them released meanwhile (their mesh must not be captured).
  std::unordered_map<uint64_t, uint32_t> indirect_refs;
  std::unordered_set<uint64_t> indirect_dead;

  std::unordered_map<uint64_t, PoolSchedule> schedule;
  std::unordered_map<uint32_t, PoolFamilyStats> families;  // by VS hash, display only
  std::unordered_map<uint32_t, PoolRefusalCounts> alpha_refusals_by_vs;  // by VS hash, display only
  std::unordered_map<uint64_t, PoolNoMeshKey> no_mesh_keys;  // by draw key, capped at kPoolNoMeshKeysMax
  uint64_t no_mesh_keys_dropped = 0u;                        // no-mesh sightings of keys past the cap
  uint64_t revision = 0u;
  uint64_t visibility_revision = 0u;  // bumped when an admitted instance's camera visibility changes
  // Observations (PoolVisibilityBit) whose view or inputs changed since the last TLAS snapshot: their visibility is not carried over.
  std::bitset<65536> visibility_dirty;
  uint32_t revision_sources_pending = 0u;  // bit per PoolRevisionSource bumped since the last TLAS rebuild
  PoolStats stats;
  PoolTlasTiming tlas_timing;
  PoolMotionDetail motion_detail;
  // Moving rigid objects (P2a): draw keys seen moving. `dynamic_applied` is
  // the exclude_moving value the mesh flags follow (re-applied under the lock
  // when the switch changes).
  std::unordered_map<uint64_t, PoolDynamicMesh> dynamic_keys;
  bool dynamic_applied = false;
  std::vector<PoolDynamicDraw> dynamic_draws;    // P2b: flagged draws of this present, recorded at draw time
  std::vector<PoolDynamicDraw> dynamic_present;  // P2b: the last present's draws (moved by DrainPoolScan, expanded by ExpandLiveDynamic)
  std::unordered_map<uint64_t, uint64_t> dynamic_indirect;  // P2b: indirect schedule key (PoolIndirectScheduleKey at the draw) -> its mesh key (learned at resolve)
  std::unordered_map<uint64_t, PoolHeldDraw> held;
  std::bitset<kPoolHeldSlots> held_used;
  std::unordered_map<uint64_t, PoolLightTrail> light_trails;
  reshade::api::resource dynamic_arena = {0u};   // P2b: copy destination of the draws (created by ExpandLiveDynamic)
  uint64_t dynamic_arena_used = 0u;              // bytes reserved in the arena this present
  uint32_t dynamic_out_used = 0u;                // expanded records reserved this present
  uint64_t dynamic_flag_revision = 0u;           // bumped when a mesh's dynamic flag changes (the TLAS leaves flagged meshes out, P2b)
  std::unordered_map<uint64_t, PoolAlphaState> alpha_keys;  // by draw key; flags its mesh alpha-tested
  bool alpha_off_applied = false;  // the switch-off removal ran (re-armed by switching on)
  bool alpha_indirect_off_applied = false;  // the indirect-source switch-off detach ran (re-armed by switching on)
  std::unordered_set<uint64_t> alpha_uv_requeued;  // keys whose mesh was requeued for its UVs
  std::set<std::pair<uint64_t, uint64_t>> pixel_unknown_logged;  // (vs, ps) pipelines logged as PixelUnknown once
  uint64_t alpha_held_bytes_max = uint64_t{256} << 20;  // vertex bytes held by requests in the Uvs phase (ON): refused above
  std::unordered_map<uint64_t, PoolAlphaSource> alpha_sources;  // by source id; no proxy while its copy is made
  std::unordered_map<uint64_t, uint64_t> alpha_source_by_texture;  // live source texture handle -> source id
  uint64_t alpha_next_source = 1u;  // source id, never reused
  std::unordered_map<uint64_t, uint64_t> alpha_key_source;  // draw key -> its source id (alpha_sources)
  bool alpha_capture_logged = false;  // the first capture after alpha_foliage was switched on is logged
  bool alpha_sync_logged = false;     // the first SyncLiveAlpha after alpha_foliage was switched on is logged
  std::unordered_set<uint64_t> alpha_source_done;  // draw keys needing no further copy (refused)
  std::unordered_map<uint64_t, uint64_t> albedo_retry_at;  // atlas-only draw key -> frame it may be captured again
  std::unordered_map<uint64_t, uint32_t> albedo_material_keys;  // the albedo atlas' mapped keys -> material index (retry gates; A44b character materials)
  std::unordered_map<uint64_t, PoolCharacterAlbedo> albedo_character_keys;  // A44b: character albedo key -> its last use
  std::unordered_map<uint64_t, PoolPlanarAlbedo> albedo_planar_keys;  // A43d: planar static draw key -> density and swizzle
  std::unordered_set<uint64_t> albedo_multilayer_keys;  // A51: atlas-only draw keys whose PS has kTraitMultiLayerAlbedo
  std::unordered_map<uint64_t, PoolStaticAlbedo> albedo_static_keys;  // A63: atlas-only draw key -> scroll, swizzle, tint
  std::vector<PoolAlbedoSourceDump> albedo_live_list;  // dump-only copy of the live albedo-only sources
  std::unordered_set<uint64_t> alpha_indirect_keys;  // keys of indirect alpha draws attached to their source (resolve)
  PoolAlphaDumpMaps alpha_maps;  // dump-only copies of the atlas maps (SyncLiveAlpha)
  std::unordered_set<uint64_t> wind_keys;  // draw keys admitted as wind rest poses (cleared when alpha_wind_opaque goes off)
  std::unordered_map<uint64_t, WindSwayParams> wind_sway;  // wind draw key -> sway inputs of its latest draw (draw time)
  bool wind_off_applied = false;  // the wind switch-off removal ran (re-armed by switching on)
  std::unordered_set<uint64_t> alpha_format_logged;  // texture handles whose refused format was logged
  std::atomic_bool live_on{true};  // the live BVH is enabled (UpdateLiveBvh): no source copies while it is off
  std::vector<reshade::api::resource> alpha_dead_proxies;  // proxies to free at the next present (never in a destroy event)
  uint32_t alpha_copy_frame = 0u;
  uint32_t alpha_copies_frame = 0u;  // source copies made in alpha_copy_frame
  uint32_t albedo_copy_frame = 0u;
  uint32_t alpha_copies_frame_albedo = 0u;  // atlas-only source copies made in albedo_copy_frame
  uint32_t albedo_live_sources = 0u;        // live atlas-only source copies (kAlbedoSourcesMax)
  std::unordered_set<uint64_t> albedo_sliced_textures;  // sliced texture handles published by SyncLiveAlbedo
  std::unordered_map<uint64_t, uint64_t> albedo_key_texture;  // draw key -> sliced texture, mapped with no copy
  std::unordered_set<uint64_t> albedo_dead_textures;  // sliced textures the game destroyed (quarantined next present)
  uint64_t albedo_source_bytes = 0u;        // their proxy bytes (kAlbedoSourceBytesMax)
  PoolAlphaGpuStats alpha_gpu;
  PoolAlbedoGpuStats albedo_gpu;
  uint64_t dynamic_revision = 0u;  // bumped when a moving instance changes pose (not a change of the set)
  PoolPrevTrace prev_trace;
};

inline PoolState g_pool;

// Caller holds g_pool.mutex.
inline void BumpPoolRevision(PoolRevisionSource src) {
  g_pool.revision += 1u;
  g_pool.tlas_timing.revision_bumps[static_cast<size_t>(src)] += 1u;
  g_pool.revision_sources_pending |= 1u << static_cast<uint32_t>(src);
}

inline uint64_t PoolMix(uint64_t hash, uint64_t value) {
  hash ^= value;
  hash *= 1099511628211ull;
  return hash;
}

// ---------------------------------------------------------------------------
// Transforms and bounds. Pool instances are always Inst4x3Row: the 12 floats
// of InstanceParam.world as stored, world.x = dot(float4(p, 1), m[0..3]).

inline void TransformPoolPoint(uint8_t kind, const float* matrix, const float* point, float* out) {
  switch (static_cast<CandidateKind>(kind)) {
    case CandidateKind::Inst4x3Row:
      TransformInst4x3RowDot(matrix, point[0], point[1], point[2], out);
      break;
    case CandidateKind::Inst4x3Col:
      TransformInst4x3Col(matrix, point[0], point[1], point[2], out);
      break;
    case CandidateKind::Inst4x4Row: {
      float out4[4] = {};
      TransformRowDot4(matrix, point[0], point[1], point[2], 1.f, out4);
      out[0] = out4[0];
      out[1] = out4[1];
      out[2] = out4[2];
      break;
    }
    case CandidateKind::Inst4x4Col: {
      float out4[4] = {};
      TransformCol(matrix, point[0], point[1], point[2], 1.f, out4);
      out[0] = out4[0];
      out[1] = out4[1];
      out[2] = out4[2];
      break;
    }
    default:
      out[0] = point[0];
      out[1] = point[1];
      out[2] = point[2];
      break;
  }
}

inline void PoolMatrixTranslation(const float* matrix, float* out) {
  out[0] = matrix[3];
  out[1] = matrix[7];
  out[2] = matrix[11];
}

// The linear part must be a plausible rigid/scaled basis: finite, per-axis
// length in [kPoolMinScale, kPoolMaxScale) ([kPoolLegacyMinScale,
// kPoolLegacyMaxScale) while the legacy-scale switch is on) and no two axes
// nearly parallel. Returns the first failing test.
inline PoolMatrixReject CheckPoolWorld(const float* matrix) {
  for (uint32_t i = 0; i < kPoolWorldFloats; ++i) {
    if (!std::isfinite(matrix[i])) return PoolMatrixReject::NonFinite;
  }
  const float rows[3][3] = {
      {matrix[0], matrix[1], matrix[2]},
      {matrix[4], matrix[5], matrix[6]},
      {matrix[8], matrix[9], matrix[10]},
  };
  float lengths[3] = {};
  for (int r = 0; r < 3; ++r) {
    lengths[r] = std::sqrt(rows[r][0] * rows[r][0] + rows[r][1] * rows[r][1] + rows[r][2] * rows[r][2]);
    if (!(lengths[r] >= 1e-6f)) return PoolMatrixReject::ZeroScale;
  }
  // Parked placeholders and horizon pieces sit 100 km out (seen at -100000 on
  // one axis and on a 100 km ring); real scene objects are far inside.
  for (const uint32_t element : {3u, 7u, 11u}) {
    if (!(std::fabs(matrix[element]) <= kPoolMaxPosition)) return PoolMatrixReject::FarAway;
  }
  const bool legacy = g_pool.legacy_scale.load(std::memory_order_relaxed);
  const float min_scale = legacy ? kPoolLegacyMinScale : kPoolMinScale;
  const float max_scale = legacy ? kPoolLegacyMaxScale : kPoolMaxScale;
  for (int r = 0; r < 3; ++r) {
    if (!(lengths[r] >= min_scale)) return PoolMatrixReject::SmallScale;
    if (!(lengths[r] < max_scale)) return PoolMatrixReject::LargeScale;
  }
  for (int a = 0; a < 3; ++a) {
    for (int b = a + 1; b < 3; ++b) {
      const float dot = (rows[a][0] * rows[b][0] + rows[a][1] * rows[b][1] + rows[a][2] * rows[b][2])
                        / (lengths[a] * lengths[b]);
      if (!(std::fabs(dot) < 0.995f)) return PoolMatrixReject::Skewed;
    }
  }
  return PoolMatrixReject::None;
}

inline bool PoolWorldPlausible(const float* matrix) {
  return CheckPoolWorld(matrix) == PoolMatrixReject::None;
}

// An axis length outside the legacy limits (diagnostic: instances the legacy
// switch would reject).
inline bool PoolOutsideLegacyScale(const float* matrix) {
  for (const uint32_t row : {0u, 4u, 8u}) {
    const float length = std::sqrt(matrix[row] * matrix[row] + matrix[row + 1u] * matrix[row + 1u]
                                   + matrix[row + 2u] * matrix[row + 2u]);
    if (!(length >= kPoolLegacyMinScale) || !(length < kPoolLegacyMaxScale)) return true;
  }
  return false;
}

inline bool ComputePoolInstanceBounds(const WorldMesh& mesh, const float* matrix, float* out_min, float* out_max) {
  const float corners[8][3] = {
      {mesh.bbox_min[0], mesh.bbox_min[1], mesh.bbox_min[2]},
      {mesh.bbox_max[0], mesh.bbox_min[1], mesh.bbox_min[2]},
      {mesh.bbox_min[0], mesh.bbox_max[1], mesh.bbox_min[2]},
      {mesh.bbox_max[0], mesh.bbox_max[1], mesh.bbox_min[2]},
      {mesh.bbox_min[0], mesh.bbox_min[1], mesh.bbox_max[2]},
      {mesh.bbox_max[0], mesh.bbox_min[1], mesh.bbox_max[2]},
      {mesh.bbox_min[0], mesh.bbox_max[1], mesh.bbox_max[2]},
      {mesh.bbox_max[0], mesh.bbox_max[1], mesh.bbox_max[2]},
  };
  out_min[0] = out_min[1] = out_min[2] = 1e30f;
  out_max[0] = out_max[1] = out_max[2] = -1e30f;
  for (const auto& corner : corners) {
    float world[3] = {};
    TransformInst4x3RowDot(matrix, corner[0], corner[1], corner[2], world);
    for (int i = 0; i < 3; ++i) {
      out_min[i] = (std::min)(out_min[i], world[i]);
      out_max[i] = (std::max)(out_max[i], world[i]);
    }
  }
  float extent = 0.f;
  for (int i = 0; i < 3; ++i) {
    if (!std::isfinite(out_min[i]) || !std::isfinite(out_max[i])) return false;
    extent = (std::max)(extent, out_max[i] - out_min[i]);
  }
  return extent > 1e-6f && extent < 1e6f;
}

// ---------------------------------------------------------------------------
// Camera and region.

struct PoolCameraInfo {
  bool valid = false;
  float row[3] = {};
  float legacy[3] = {};
  float position[3] = {};
};

inline PoolCameraInfo GetPoolCameraInfo() {
  PoolCameraInfo info;
  std::lock_guard<std::mutex> lock(g_state.mutex);
  if (!g_state.camera.valid) return info;
  const float* inv = g_state.camera.view_inv;
  info.row[0] = inv[3];
  info.row[1] = inv[7];
  info.row[2] = inv[11];
  info.legacy[0] = inv[12];
  info.legacy[1] = inv[13];
  info.legacy[2] = inv[14];
  const auto usable = [](const float* value) {
    return std::isfinite(value[0]) && std::isfinite(value[1]) && std::isfinite(value[2])
           && (value[0] != 0.f || value[1] != 0.f || value[2] != 0.f);
  };
  const float* selected = nullptr;
  if (usable(info.row)) {
    selected = info.row;
  } else if (usable(info.legacy)) {
    selected = info.legacy;
  }
  if (selected == nullptr) return info;
  info.position[0] = selected[0];
  info.position[1] = selected[1];
  info.position[2] = selected[2];
  info.valid = true;
  return info;
}

inline bool PoolCameraPosition(float* out) {
  if (out == nullptr) return false;
  const PoolCameraInfo info = GetPoolCameraInfo();
  if (!info.valid) return false;
  out[0] = info.position[0];
  out[1] = info.position[1];
  out[2] = info.position[2];
  return true;
}

// Camera position the trace rays start from: the pool camera, else the view matrix translation.
inline void TraceCameraPosition(float* out) {
  if (PoolCameraPosition(out)) return;
  std::lock_guard<std::mutex> lock(g_state.mutex);
  out[0] = g_state.camera.view_inv[3];
  out[1] = g_state.camera.view_inv[7];
  out[2] = g_state.camera.view_inv[11];
}

struct PoolRegion {
  float range = 0.f;
  float size = 128.f;  // box edge
  float min[3] = {};
  float max[3] = {};
};

inline PoolRegion CurrentPoolRegion() {
  PoolRegion region;
  region.range = g_pool.region_size;
  float camera[3] = {};
  if (!PoolCameraPosition(camera)) {
    camera[0] = camera[1] = camera[2] = 0.f;
  }
  // Cells of one range; the camera is within half a cell of the centre, so it
  // is at least range + margin from every face. Rebuilds happen per cell crossing.
  const float half = 1.5f * region.range + kPoolRegionRayMargin;
  region.size = 2.f * half;
  for (int i = 0; i < 3; ++i) {
    const float center = std::floor(camera[i] / region.range) * region.range + region.range * 0.5f;
    region.min[i] = center - half;
    region.max[i] = center + half;
  }
  return region;
}

inline bool PoolInstanceInRegion(const WorldInstance& instance, const PoolRegion& region) {
  for (int i = 0; i < 3; ++i) {
    if (instance.bounds_max[i] < region.min[i] || instance.bounds_min[i] > region.max[i]) return false;
  }
  return true;
}

// Shape of a mesh for the drift near-miss count: triangle and vertex counts and bounds rounded to 0.01 m.
inline uint64_t PoolResightShape(const WorldMesh& mesh) {
  uint64_t shape = PoolMix(1469598103934665603ull, mesh.triangle_count);
  shape = PoolMix(shape, mesh.positions.size());
  for (int i = 0; i < 3; ++i) {
    shape = PoolMix(shape, static_cast<uint64_t>(std::llround(mesh.bbox_min[i] * 100.0)));
    shape = PoolMix(shape, static_cast<uint64_t>(std::llround(mesh.bbox_max[i] * 100.0)));
  }
  return shape;
}

inline void PoolResightTracker::Retire(const WorldMesh& mesh, uint32_t frame) {
  if (!enabled.load(std::memory_order_relaxed)) return;
  const bool retainable = !mesh.alpha && mesh.verified && mesh.writes_after_capture == 0u;
  counters.retired += 1u;
  counters.retired_tris += mesh.triangle_count;
  if (retainable) counters.retired_retainable += 1u;
  if (by_signature.size() >= kPoolResightMax) {
    if (sweep_frame != frame) {
      sweep_frame = frame;
      for (auto it = by_signature.begin(); it != by_signature.end();) {
        if (it->second.retire_frame <= frame && frame - it->second.retire_frame > kPoolResightHorizon) {
          counters.expired += 1u;
          const auto shape_it = shape_count.find(it->second.shape);
          if (--shape_it->second == 0u) shape_count.erase(shape_it);
          it = by_signature.erase(it);
        } else {
          ++it;
        }
      }
    }
    if (by_signature.size() >= kPoolResightMax) {
      counters.retired_dropped += 1u;
      return;
    }
  }
  const uint64_t shape = PoolResightShape(mesh);
  const Entry entry{frame, static_cast<uint32_t>(mesh.positions.size()), mesh.triangle_count, shape, retainable};
  if (by_signature.insert_or_assign(mesh.signature, entry).second) shape_count[shape] += 1u;
}

inline void PoolResightTracker::Sight(const WorldMesh& mesh, uint32_t frame, uint32_t wait_frames) {
  if (!enabled.load(std::memory_order_relaxed)) return;
  const uint64_t shape = PoolResightShape(mesh);
  counters.new_meshes += 1u;
  counters.new_tris += mesh.triangle_count;
  counters.capture_meshes += 1u;
  counters.capture_wait_sum += wait_frames;
  counters.capture_wait_max = std::max<uint64_t>(counters.capture_wait_max, wait_frames);
  const auto found = by_signature.find(mesh.signature);
  if (found != by_signature.end()) {
    const Entry entry = found->second;
    counters.resights += 1u;
    const uint32_t gap = frame >= entry.retire_frame ? frame - entry.retire_frame : 0u;
    size_t bucket = 0u;
    for (const uint32_t edge : kPoolResightGapEdges) {
      if (gap >= edge) bucket += 1u;
    }
    counters.gap[bucket] += 1u;
    if (entry.retainable) counters.resights_retainable += 1u;
    if (entry.vertex_count != mesh.positions.size() || entry.triangle_count != mesh.triangle_count) {
      counters.count_mismatch += 1u;
    } else {
      counters.revivable_tris += mesh.triangle_count;
    }
    by_signature.erase(found);
    const auto shape_it = shape_count.find(entry.shape);
    if (--shape_it->second == 0u) shape_count.erase(shape_it);
  } else if (shape_count.count(shape) != 0u) {
    counters.drift_near_misses += 1u;
  }
}

// Chebyshev distance (largest per-axis gap) from a point to an axis-aligned box; 0 inside.
inline float PoolChebyshevDistance(const float* point, const float* bmin, const float* bmax) {
  float distance = 0.f;
  for (int i = 0; i < 3; ++i) {
    distance = (std::max)(distance, (std::max)(bmin[i] - point[i], point[i] - bmax[i]));
  }
  return (std::max)(distance, 0.f);
}

// Caller holds g_pool.mutex.
inline uint64_t PoolAdmittedKey(uint32_t mesh_id, uint64_t matrix_hash) {
  return PoolMix(PoolMix(1469598103934665603ull, mesh_id), matrix_hash);
}

// Caller holds g_pool.mutex. The last frame an instance was seen: admitted,
// followed, or sighted at its (mesh, matrix) observation.
inline uint32_t PoolInstanceLastSeen(const WorldInstance& instance) {
  uint32_t seen = (std::max)(instance.admit_frame, instance.last_follow_frame);
  const auto observed = g_pool.observations.find(InstanceKey{instance.mesh_key, MatrixHash(instance.matrix, kPoolWorldFloats)});
  if (observed != g_pool.observations.end()) {
    seen = (std::max)({seen, observed->second.last_frame, observed->second.last_camera_frame, observed->second.last_light_frame});
  }
  return seen;
}

// Frames an instance may go unseen before it can be an orphan (moving hold for dynamic, ghost hold for static).
inline uint32_t PoolOrphanHoldFrames(const WorldInstance& instance) {
  return instance.dynamic ? kPoolMovingHoldFrames : kPoolGhostHoldFrames;
}

// Bounds and last-seen frame of one instance of a mesh key.
struct PoolPose {
  uint32_t seen;
  float bounds_min[3];
  float bounds_max[3];
};

// Per mesh key: the newest last-seen frame of its dynamic instances, and a pose of every instance (static included).
struct PoolKeySeen {
  uint32_t newest = 0u;
  uint32_t count = 0u;
  bool wind = false;
  std::vector<PoolPose> poses;
};

// Caller holds g_pool.mutex. seen[i] is PoolInstanceLastSeen of instance i. Entries only for the keys in `only` (all keys when null).
inline std::unordered_map<uint64_t, PoolKeySeen> PoolNewestSeenByKey(const std::vector<uint32_t>& seen,
                                                                     const std::unordered_set<uint64_t>* only = nullptr) {
  std::unordered_map<uint64_t, PoolKeySeen> newest;
  newest.reserve(g_pool.meshes.size());
  for (size_t i = 0; i < g_pool.instances.size(); ++i) {
    const WorldInstance& instance = g_pool.instances[i];
    if (only != nullptr && only->count(instance.mesh_key) == 0u) continue;
    const auto [it, inserted] = newest.try_emplace(instance.mesh_key);
    PoolKeySeen& key = it->second;
    if (inserted) key.wind = g_pool.wind_keys.count(instance.mesh_key) != 0u;
    const uint32_t last_seen = seen[i];
    if (instance.dynamic) key.newest = (std::max)(key.newest, last_seen);
    key.count += 1u;
    if (key.wind) continue;
    PoolPose pose{last_seen, {}, {}};
    std::memcpy(pose.bounds_min, instance.bounds_min, sizeof(pose.bounds_min));
    std::memcpy(pose.bounds_max, instance.bounds_max, sizeof(pose.bounds_max));
    if (key.count <= kPoolGhostKeyMax) key.poses.push_back(pose);
    else key.poses.clear();
  }
  return newest;
}

// Alpha-tested mesh of an instance (false while its mesh is not tracked).
inline bool PoolInstanceAlpha(const WorldInstance& instance) {
  return instance.mesh_id < g_pool.meshes.size() && g_pool.meshes[instance.mesh_id].alpha;
}

// A dynamic instance not seen for kPoolMovingHoldFrames is an orphan (pending
// retirement) when a fresher dynamic instance of its mesh key exists (the
// pose it was superseded by), or when it was not seen for kPoolPruneAge frames.
// Any instance not seen for 40 frames (static, kPoolGhostHoldFrames) or 60 frames (dynamic, kPoolMovingHoldFrames)
// is also an orphan when a fresher instance of its key overlaps at least kPoolGhostOverlap of the volume of the
// smaller of the two boxes.
// Keys with more than kPoolGhostKeyMax instances keep no poses, so they get no overlap rule.
// Alpha-tested meshes and wind rest-pose keys are exempt from that rule.
inline bool PoolInstanceIsOrphan(const WorldInstance& instance, uint32_t seen, uint32_t frame,
                                 const std::unordered_map<uint64_t, PoolKeySeen>& newest) {
  const uint32_t hold = PoolOrphanHoldFrames(instance);
  if (frame <= seen + hold) return false;
  if (instance.dynamic && frame > seen + kPoolPruneAge) return true;
  const auto it = newest.find(instance.mesh_key);
  if (it == newest.end()) return false;
  if (instance.dynamic && it->second.newest > seen && frame > seen + kPoolMovingHoldFrames) return true;
  if (PoolInstanceAlpha(instance) || it->second.wind) return false;
  for (const auto& pose : it->second.poses) {
    if (pose.seen <= seen + hold) continue;
    float overlap = 1.f;
    float own_volume = 1.f;
    float pose_volume = 1.f;
    for (size_t k = 0u; k < 3u; ++k) {
      const float lo = (std::max)(pose.bounds_min[k], instance.bounds_min[k]);
      const float hi = (std::min)(pose.bounds_max[k], instance.bounds_max[k]);
      overlap *= (std::max)(0.f, hi - lo);
      own_volume *= instance.bounds_max[k] - instance.bounds_min[k];
      pose_volume *= pose.bounds_max[k] - pose.bounds_min[k];
    }
    if (overlap > 0.f && overlap >= kPoolGhostOverlap * (std::min)(own_volume, pose_volume)) {
      return true;
    }
  }
  return false;
}

// Caller holds g_pool.mutex. Removes the instances `remove` selects (order kept),
// erases their admitted keys, and bumps the revision once if any were removed.
template <typename Remove>
inline uint32_t RemovePoolInstances(Remove remove) {
  uint32_t removed = 0u;
  size_t write = 0u;
  for (size_t read = 0u; read < g_pool.instances.size(); ++read) {
    WorldInstance& instance = g_pool.instances[read];
    if (remove(instance)) {
      g_pool.admitted_keys.erase(PoolAdmittedKey(instance.mesh_id, MatrixHash(instance.matrix, kPoolWorldFloats)));
      removed += 1u;
      continue;
    }
    if (write != read) g_pool.instances[write] = std::move(instance);
    write += 1u;
  }
  g_pool.instances.resize(write);
  if (removed != 0u) {
    g_pool.rearm_pending = true;
    BumpPoolRevision(PoolRevisionSource::Retire);
  }
  return removed;
}

// Caller holds g_pool.mutex. Retires the orphans: their exact-key observation no
// longer counts as admitted, and the instance is removed. No graphics calls.
inline void RetirePoolOrphans(uint32_t frame, std::vector<std::string>* lines) {
  std::vector<uint32_t>& seen = g_pool.orphan_seen;
  std::unordered_set<uint64_t> candidate_keys;  // keys with an instance that may be an orphan (only they need newest entries)
  {
    const PoolCpuTimer scan_timer{&g_perf_gate.block_us[kPerfBlockOrphanScan]};
    seen.resize(g_pool.instances.size());
    for (size_t i = 0; i < g_pool.instances.size(); ++i) {
      const WorldInstance& instance = g_pool.instances[i];
      seen[i] = PoolInstanceLastSeen(instance);
      if (frame > seen[i] + PoolOrphanHoldFrames(instance)) candidate_keys.insert(instance.mesh_key);
    }
  }
  if (candidate_keys.empty()) {
    g_pool.stats.orphans = 0u;
    return;
  }
  std::unordered_map<uint64_t, PoolKeySeen> newest;
  {
    const PoolCpuTimer newest_timer{&g_perf_gate.block_us[kPerfBlockOrphanNewest]};
    newest = PoolNewestSeenByKey(seen, &candidate_keys);
  }
  size_t index = 0u;
  uint64_t first_key = 0u;
  uint32_t first_unseen = 0u;
  uint32_t statics = 0u;
  const uint32_t removed = RemovePoolInstances([&](const WorldInstance& instance) {
    const uint32_t last_seen = seen[index++];
    if (!PoolInstanceIsOrphan(instance, last_seen, frame, newest)) return false;
    if (!instance.dynamic) statics += 1u;
    if (first_unseen == 0u) {
      first_key = instance.mesh_key;
      first_unseen = frame - last_seen;
    }
    const auto observed = g_pool.observations.find(InstanceKey{instance.mesh_key, MatrixHash(instance.matrix, kPoolWorldFloats)});
    if (observed != g_pool.observations.end()) observed->second.admitted = false;
    const auto dynamic = g_pool.dynamic_keys.find(instance.mesh_key);
    if (dynamic != g_pool.dynamic_keys.end()) dynamic->second.retired_orphans += 1u;
    return true;
  });
  g_pool.stats.orphans_retired += removed;
  g_pool.stats.orphans = removed;
  if (removed != 0u && g_pool.orphan_lines_logged < kPoolLifecycleLogLines) {
    g_pool.orphan_lines_logged += 1u;
    lines->push_back(renodx::utils::log::BuildString("falcom_world::pool: frame ", frame, ": retired ", removed,
                                                     " orphan instances, ", statics, " static, first mesh ", renodx::utils::log::AsHex(first_key),
                                                     " unseen ", first_unseen, " frames"));
  }
}

inline void UpdatePoolStats() {
  size_t queued = 0u;
  for (const auto& slot : g_pool.slots) {
    for (const auto& copy : slot.copies) {
      if (!copy.trace_only) queued += 1u;
    }
  }
  g_pool.stats.queued = queued;
  size_t in_flight = 0u;
  for (const auto& [key, request] : g_pool.mesh_requests) {
    (void)key;
    if (request.in_flight) in_flight += 1u;
  }
  for (const auto& [key, request] : g_pool.uv_refresh_requests) {
    (void)key;
    if (request.in_flight) in_flight += 1u;
  }
  g_pool.stats.mesh_in_flight = in_flight;
  g_pool.stats.mesh_queue = g_pool.mesh_requests.size() + g_pool.uv_refresh_requests.size() - in_flight;
  g_pool.stats.mesh_retry = g_pool.mesh_retry.size();
  g_pool.stats.meshes = g_pool.meshes.size();
  g_pool.stats.observed = g_pool.observations.size();
  g_pool.stats.admitted = g_pool.instances.size();
  const PoolRegion region = CurrentPoolRegion();
  size_t in_region = 0u;
  size_t following = 0u;
  for (const auto& instance : g_pool.instances) {
    if (PoolInstanceInRegion(instance, region)) in_region += 1u;
    if (instance.dynamic) following += 1u;
  }
  g_pool.stats.following = following;
  g_pool.stats.region = in_region;
  size_t written = 0u;
  size_t dynamic_meshes = 0u;
  for (const auto& mesh : g_pool.meshes) {
    if (mesh.writes_after_capture != 0u) written += 1u;
    if (mesh.dynamic) dynamic_meshes += 1u;
  }
  g_pool.stats.meshes_written = written;
  size_t moving_keys = 0u;
  for (const auto& item : g_pool.dynamic_keys) {
    if (item.second.moving_now) moving_keys += 1u;
  }
  g_pool.stats.dynamic_live_keys = g_pool.dynamic_keys.size();
  g_pool.stats.dynamic_moving_keys = moving_keys;
  g_pool.stats.dynamic_meshes = dynamic_meshes;
  g_pool.stats.planar_keys = static_cast<uint64_t>(g_pool.albedo_planar_keys.size());
}

// ---------------------------------------------------------------------------
// Draw gate and identities.

// Opaque, depth-writing, indexed triangle-list geometry. No render target or
// pixel shader is required: shadow casters are the same objects and also see
// objects outside the camera view. An indirect draw's index count is only
// known once its args are read back, so it is checked there.
inline PoolDrawState CheckPoolDrawState(const DrawRecord& draw, bool check_index_count) {
  if (draw.method != 1u || !draw.has_index_buffer) return PoolDrawState::NotIndexed;
  if (draw.vb.handle == 0u || draw.ib.handle == 0u) return PoolDrawState::NoBuffers;
  if (draw.dsv.handle == 0u) return PoolDrawState::NoDepthTarget;
  if (check_index_count && (draw.index_count < 3u || (draw.index_count % 3u) != 0u)) {
    return PoolDrawState::IndexCount;
  }
  if (draw.blend_enable) return PoolDrawState::Blend;
  if (!draw.depth_enable) return PoolDrawState::NoDepthTest;
  if (!draw.depth_write) return PoolDrawState::NoDepthWrite;
  if (draw.topology != reshade::api::primitive_topology::undefined
      && draw.topology != reshade::api::primitive_topology::triangle_list) {
    return PoolDrawState::Topology;
  }
  return PoolDrawState::Ok;
}

// Geometry identity of an indexed draw: the same VB/IB range is one mesh
// whichever pass or input layout draws it, so shadow and G-buffer draws of an
// object share it. Content dedup at capture merges the rest.
inline uint64_t PoolMeshKey(const DrawRecord& draw) {
  uint64_t key = 1469598103934665603ull;
  key = PoolMix(key, draw.vb.handle);
  key = PoolMix(key, draw.vb_offset);
  key = PoolMix(key, draw.vb_stride);
  key = PoolMix(key, draw.ib.handle);
  key = PoolMix(key, draw.ib_offset);
  key = PoolMix(key, draw.index_size);
  key = PoolMix(key, draw.first_index);
  key = PoolMix(key, draw.index_count);
  key = PoolMix(key, static_cast<uint64_t>(static_cast<int64_t>(draw.vertex_offset)));
  return key;
}

// Rate-limit identity. Draws sharing it within one frame are all copied (two
// separate objects can share mesh and instance range); the identity is then
// skipped for kPoolRecaptureFrames.
inline uint64_t PoolScheduleKey(uint64_t mesh_key, uint32_t first_instance, uint32_t count) {
  uint64_t key = PoolMix(1469598103934665603ull, mesh_key);
  key = PoolMix(key, first_instance);
  return PoolMix(key, count);
}

// Rate-limit identity of an indirect draw: its buffers and args location
// (the counts themselves are not known at the draw).
inline uint64_t PoolIndirectScheduleKey(const DrawRecord& draw, reshade::api::resource args_buffer, uint64_t args_offset) {
  uint64_t key = PoolMix(1469598103934665603ull, draw.vb.handle);
  key = PoolMix(key, draw.vb_offset);
  key = PoolMix(key, draw.ib.handle);
  key = PoolMix(key, draw.ib_offset);
  key = PoolMix(key, args_buffer.handle);
  return PoolMix(key, args_offset);
}

// (mesh, placement rounded to 1 cm and 1e-3 of the basis): two sightings with
// the same near key but different exact matrices are almost the same
// placement, which the exact-match stability rule would never admit.
inline uint64_t PoolNearKey(uint64_t mesh_key, const float* world) {
  uint64_t key = PoolMix(1469598103934665603ull, mesh_key);
  for (int row = 0; row < 3; ++row) {
    for (int column = 0; column < 3; ++column) {
      key = PoolMix(key, static_cast<uint64_t>(std::llround(static_cast<double>(world[row * 4 + column]) * 1000.0)));
    }
    key = PoolMix(key, static_cast<uint64_t>(std::llround(static_cast<double>(world[row * 4 + 3]) * 100.0)));
  }
  return key;
}

// ---------------------------------------------------------------------------
// Staging ring.

// Staging buffers are created and destroyed outside g_pool.mutex: resource
// events raised by those calls must never re-enter a held pool lock.

// Caller holds g_pool.mutex. An indirect copy keeps its VB/IB handles until
// its args are read; a release in between marks them dead so no mesh is
// captured from a destroyed buffer.
inline void AddPoolIndirectRefs(const DrawRecord& draw) {
  g_pool.indirect_refs[draw.vb.handle] += 1u;
  if (draw.ib.handle != draw.vb.handle) g_pool.indirect_refs[draw.ib.handle] += 1u;
}

// Caller holds g_pool.mutex. Returns true when one of the buffers was
// released after the draw.
inline bool ReleasePoolIndirectRefs(const DrawRecord& draw) {
  bool dead = false;
  const uint64_t handles[2] = {draw.vb.handle, draw.ib.handle};
  for (uint32_t i = 0; i < 2u; ++i) {
    const uint64_t handle = handles[i];
    if (i == 1u && handle == handles[0]) break;
    if (g_pool.indirect_dead.count(handle) != 0u) dead = true;
    const auto it = g_pool.indirect_refs.find(handle);
    if (it == g_pool.indirect_refs.end()) continue;
    if (it->second > 1u) {
      it->second -= 1u;
    } else {
      g_pool.indirect_refs.erase(it);
      g_pool.indirect_dead.erase(handle);
    }
  }
  return dead;
}

// Caller holds g_pool.mutex. A mesh key can have a normal capture or a UV refresh in flight, never both.
inline std::pair<std::unordered_map<uint64_t, PoolMeshRequest>*, PoolMeshRequest*> FindPoolMeshRequest(uint64_t key) {
  const auto normal = g_pool.mesh_requests.find(key);
  if (normal != g_pool.mesh_requests.end()) return {&g_pool.mesh_requests, &normal->second};
  const auto refresh = g_pool.uv_refresh_requests.find(key);
  if (refresh != g_pool.uv_refresh_requests.end()) return {&g_pool.uv_refresh_requests, &refresh->second};
  return {nullptr, nullptr};
}

// Caller holds g_pool.mutex. Detaches the ring and returns its buffers.
// Meshes whose copies are dropped with it go back to waiting.
inline std::vector<reshade::api::resource> DetachPoolStaging(reshade::api::device** out_device) {
  std::vector<reshade::api::resource> buffers;
  for (auto& slot : g_pool.slots) {
    if (slot.buffer.handle != 0u) buffers.push_back(slot.buffer);
    if (slot.mesh_buffer.handle != 0u) buffers.push_back(slot.mesh_buffer);
    for (const DrawRecord& draw : slot.indirect_draws) ReleasePoolIndirectRefs(draw);
    for (const PoolMeshCopy& copy : slot.mesh_copies) {
      PoolMeshRequest* request = FindPoolMeshRequest(copy.mesh_key).second;
      if (request == nullptr || request->serial != copy.serial) continue;
      request->in_flight = false;
      g_pool.mesh_waiting[request->buffer_key].push_back(copy.mesh_key);
    }
    slot = {};
  }
  *out_device = g_pool.staging_device;
  g_pool.staging_device = nullptr;
  g_pool.write_slot = 0u;
  return buffers;
}

inline void DestroyPoolStagingBuffers(reshade::api::device* device, const std::vector<reshade::api::resource>& buffers) {
  if (device == nullptr) return;
  for (const auto buffer : buffers) device->destroy_resource(buffer);
}

// Slots have a fixed size: copies already recorded into a slot must never see
// it reallocated.
inline void EnsurePoolStaging(reshade::api::device* device) {
  const bool poison = g_pool.poison_staging.load(std::memory_order_relaxed);
  {
    std::lock_guard<std::mutex> lock(g_pool.mutex);
    if (g_pool.staging_device == device && g_pool.staging_poisoned == poison) return;
  }
  // Per slot: the instance buffer, then the mesh buffer.
  std::vector<reshade::api::resource> created;
  for (uint32_t i = 0; i < 2u * kPoolStagingSlots; ++i) {
    const reshade::api::resource_desc desc(
        (i % 2u) == 0u ? kPoolStagingSlotBytes : kPoolMeshSlotBytes,
        (i % 2u) == 0u || !poison ? reshade::api::memory_heap::gpu_to_cpu : reshade::api::memory_heap::cpu_only,
        reshade::api::resource_usage::copy_dest);
    reshade::api::resource buffer = {0u};
    if (!device->create_resource(desc, nullptr, reshade::api::resource_usage::copy_dest, &buffer)) break;
    // Poisoned mesh staging starts as the poison word, not zero: a copy that never writes its range shows it.
    void* fill = nullptr;
    if (poison && (i % 2u) == 1u && device->map_buffer_region(buffer, 0u, kPoolMeshSlotBytes,
                                                              reshade::api::map_access::write_only, &fill)
        && fill != nullptr) {
      std::fill_n(static_cast<uint32_t*>(fill), kPoolMeshSlotBytes / sizeof(uint32_t), kPoolPoisonWord);
      device->unmap_buffer_region(buffer);
    }
    created.push_back(buffer);
  }
  if (created.size() != 2u * kPoolStagingSlots) {
    DestroyPoolStagingBuffers(device, created);
    std::lock_guard<std::mutex> lock(g_pool.mutex);
    g_pool.stats.staging_failures += 1u;
    return;
  }
  reshade::api::device* previous_device = nullptr;
  std::vector<reshade::api::resource> previous;
  {
    std::lock_guard<std::mutex> lock(g_pool.mutex);
    previous = DetachPoolStaging(&previous_device);
    for (uint32_t i = 0; i < kPoolStagingSlots; ++i) {
      g_pool.slots[i].buffer = created[2u * i];
      g_pool.slots[i].mesh_buffer = created[2u * i + 1u];
    }
    g_pool.staging_device = device;
    g_pool.staging_poisoned = poison;
  }
  DestroyPoolStagingBuffers(previous_device, previous);
}

inline void OnDestroyDevicePool(reshade::api::device* device) {
  reshade::api::device* staging_device = nullptr;
  std::vector<reshade::api::resource> buffers;
  {
    std::lock_guard<std::mutex> lock(g_pool.mutex);
    if (device != nullptr && g_pool.staging_device != device) return;
    buffers = DetachPoolStaging(&staging_device);
  }
  DestroyPoolStagingBuffers(staging_device, buffers);
}

// ---------------------------------------------------------------------------
// Admission.

// Caller holds g_pool.mutex.
inline bool AdmitPoolInstance(ObservedInstance& observed, uint64_t mesh_key, uint32_t mesh_id, bool follow = false) {
  if (mesh_id >= g_pool.meshes.size()) return false;
  if (g_pool.wind_keys.count(mesh_key) != 0u
      && !(g_pool.alpha_foliage.load(std::memory_order_relaxed) && g_pool.alpha_wind_opaque.load(std::memory_order_relaxed))) {
    g_pool.stats.wind_refused_off += 1u;
    return false;
  }
  if (g_pool.meshes[mesh_id].alpha) {
    // Alpha-tested foliage: refused with alpha_foliage off, in a conflict, or without UVs. Otherwise admitted;
    // the TLAS takes it once its material has an atlas slice (alpha_waiting, alpha_live.hpp).
    if (!g_pool.alpha_foliage.load(std::memory_order_relaxed)) {
      g_pool.stats.alpha_refused_off += 1u;
      g_pool.alpha_refusals_by_vs[observed.vs_hash].refused_off += 1u;
      return false;
    }
    if (g_pool.meshes[mesh_id].alpha_state.conflict) {
      g_pool.stats.alpha_conflict_refused += 1u;
      g_pool.alpha_refusals_by_vs[observed.vs_hash].conflict += 1u;
      return false;
    }
    if (g_pool.meshes[mesh_id].uvs.empty()) {
      g_pool.stats.alpha_no_uv += 1u;
      g_pool.alpha_refusals_by_vs[observed.vs_hash].no_uv += 1u;
      return false;
    }
  }
  if (g_pool.meshes[mesh_id].dynamic && g_pool.exclude_moving.load(std::memory_order_relaxed)) {
    // Seen moving in a camera view (P2a): a pose of it would stay behind as a
    // ghost when it moves again.
    g_pool.stats.dynamic_blocked += 1u;
    const auto dynamic = g_pool.dynamic_keys.find(mesh_key);
    if (dynamic != g_pool.dynamic_keys.end()) dynamic->second.blocked += 1u;
    return false;
  }
  const uint64_t admitted_key = PoolAdmittedKey(mesh_id, MatrixHash(observed.matrix, kPoolWorldFloats));
  if (g_pool.admitted_keys.count(admitted_key) != 0u) {
    // Same mesh content at the same place, reached through another draw key
    // (another pass or a duplicate VB): one instance is enough. Its sightings
    // are forwarded to that instance's observation (rare: one scan here).
    observed.admitted = true;
    g_pool.stats.dedup_instances += 1u;
    const uint64_t matrix_hash = MatrixHash(observed.matrix, kPoolWorldFloats);
    for (const WorldInstance& existing : g_pool.instances) {
      if (existing.mesh_id == mesh_id && existing.mesh_key != mesh_key
          && MatrixHash(existing.matrix, kPoolWorldFloats) == matrix_hash) {
        observed.merged_mesh_key = existing.mesh_key;
        break;
      }
    }
    return false;
  }
  if (g_pool.instances.size() >= kPoolMaxInstances) {
    g_pool.stats.instance_cap_drops += 1u;
    return false;
  }
  WorldInstance instance;
  if (!ComputePoolInstanceBounds(g_pool.meshes[mesh_id], observed.matrix, instance.bounds_min, instance.bounds_max)) {
    observed.rejected = true;
    g_pool.stats.rejected_bounds += 1u;
    return false;
  }
  observed.admitted = true;
  instance.mesh_key = mesh_key;
  instance.mesh_id = mesh_id;
  instance.source_vs_hash = observed.vs_hash;
  instance.id = g_pool.next_instance_id++;
  instance.dynamic = follow;
  std::memcpy(instance.matrix, observed.matrix, sizeof(float) * kPoolWorldFloats);
  ComputeMatrixInverse(instance.matrix, instance.inverse_world);
  std::memcpy(instance.param2, observed.param2, sizeof(instance.param2));
  instance.first_frame = observed.first_frame;
  instance.admit_frame = g_state.frame.load();
  instance.last_follow_frame = instance.admit_frame;
  instance.admit_camera_valid = g_pool.resolve_camera_valid;
  std::memcpy(instance.admit_camera, g_pool.resolve_camera, sizeof(instance.admit_camera));
  instance.visibility = observed.camera_visibility.valid ? observed.camera_visibility : observed.light_visibility;
  g_pool.instances.push_back(instance);
  g_pool.admitted_keys.insert(admitted_key);
  g_pool.families[observed.vs_hash].admitted += 1u;
  if (g_pool.meshes[mesh_id].alpha) g_pool.alpha_refusals_by_vs[observed.vs_hash].admitted += 1u;
  BumpPoolRevision(PoolRevisionSource::Admit);
  return true;
}

// Caller holds g_pool.mutex.
inline void AdmitPendingInstancesForMesh(uint64_t mesh_key, uint32_t mesh_id) {
  for (auto& [key, observed] : g_pool.observations) {
    if (key.mesh_key != mesh_key || observed.admitted || observed.rejected) continue;
    if (observed.count < kPoolStableObservations) continue;
    AdmitPoolInstance(observed, mesh_key, mesh_id);
  }
}

// Caller holds g_pool.mutex. Per-view bookkeeping of one sighting (a VS of
// neither view records nothing here).
inline void NotePoolSighting(ObservedInstance& observed, const PoolSighting& sighting, const PoolVisibility* visibility,
                             uint32_t frame) {
  const bool has_inputs = visibility != nullptr && visibility->valid;
  if ((sighting.pass & kPoolPassCamera) != 0u) {
    if (observed.camera_frames == 0u || observed.last_camera_frame != frame) {
      observed.camera_frames += 1u;
      observed.last_camera_frame = frame;
    }
    observed.camera_sightings += 1u;
    if ((sighting.pass & kPoolPassNearFadePs) != 0u) observed.camera_near_fade_sightings += 1u;
    observed.camera_ps_hash = sighting.ps_hash;
    if (has_inputs) observed.camera_visibility = *visibility;
  } else if ((sighting.pass & kPoolPassLight) != 0u) {
    if (observed.light_frames == 0u || observed.last_light_frame != frame) {
      observed.light_frames += 1u;
      observed.last_light_frame = frame;
    }
    if (has_inputs) observed.light_visibility = *visibility;
  }
}

// More than half of the camera draws used a near-fading pixel shader.
inline bool PoolMostlyNearFade(uint32_t near_fade, uint32_t total) {
  return total != 0u && near_fade * 2u > total;
}

// What GetPoolCameraVisibility uses from one observation, compared before and
// after a sighting: a change asks for a TLAS rebuild.
struct PoolViewDecision {
  bool camera_seen = false;
  bool light_seen = false;
  bool near_fade = false;
  float inputs[2] = {};  // near-fade start and 1/range (bitwise compared: NaN-safe)
};

inline bool SamePoolView(const PoolViewDecision& a, const PoolViewDecision& b) {
  return a.camera_seen == b.camera_seen && a.light_seen == b.light_seen && a.near_fade == b.near_fade
         && std::memcmp(a.inputs, b.inputs, sizeof(a.inputs)) == 0;
}

inline PoolViewDecision PoolObservationView(const ObservedInstance& observed) {
  PoolViewDecision decision;
  decision.camera_seen = observed.camera_sightings != 0u;
  decision.light_seen = observed.light_frames != 0u;
  decision.near_fade = PoolMostlyNearFade(observed.camera_near_fade_sightings, observed.camera_sightings);
  const PoolVisibility& inputs = observed.camera_visibility.valid ? observed.camera_visibility : observed.light_visibility;
  if (inputs.valid) {
    decision.inputs[0] = inputs.param[0];
    decision.inputs[1] = inputs.param[1];
  }
  return decision;
}

// Caller holds g_pool.mutex.
inline void NotePoolVisibilityChange() {
  g_pool.visibility_revision += 1u;
  g_pool.stats.visibility_changes += 1u;
}

// The visibility_dirty bit of an observation (writer: NotePoolSightingTracked, reader: the TLAS snapshot). Bits may collide; a
// collision only costs a fresh read. High bits of a multiply, because the low 16 bits of an FNV hash ignore the high mantissa bits of round-valued floats.
inline size_t PoolVisibilityBit(uint64_t mesh_key, uint64_t matrix_hash) {
  return static_cast<size_t>(((mesh_key * 1099511628211ull ^ matrix_hash) * 0x9E3779B97F4A7C15ull) >> 48);
}

// Caller holds g_pool.mutex. NotePoolSighting, plus a visibility change when
// it alters what an admitted instance's TLAS entry would get, and the dirty
// bit of the observation when its view or its inputs change.
inline void NotePoolSightingTracked(ObservedInstance& observed, const InstanceKey& key, const PoolSighting& sighting,
                                    const PoolVisibility* visibility, uint32_t frame) {
  const PoolViewDecision before = PoolObservationView(observed);
  const PoolVisibility camera_before = observed.camera_visibility;
  const PoolVisibility light_before = observed.light_visibility;
  NotePoolSighting(observed, sighting, visibility, frame);
  if (!observed.admitted) return;
  const bool view_changed = !SamePoolView(before, PoolObservationView(observed));
  if (view_changed) NotePoolVisibilityChange();
  if (view_changed || std::memcmp(&camera_before, &observed.camera_visibility, sizeof(PoolVisibility)) != 0
      || std::memcmp(&light_before, &observed.light_visibility, sizeof(PoolVisibility)) != 0) {
    g_pool.visibility_dirty.set(PoolVisibilityBit(key.mesh_key, key.matrix_hash));
  }
}

// Caller holds g_pool.mutex. The view one sampled draw of a mesh ran in
// (diagnostic: the camera visibility of instances is decided per instance).
inline void NotePoolMeshPass(uint64_t mesh_key, const PoolSighting& sighting) {
  const auto it = g_pool.mesh_by_key.find(mesh_key);
  if (it == g_pool.mesh_by_key.end() || it->second >= g_pool.meshes.size()) return;
  WorldMesh& mesh = g_pool.meshes[it->second];
  if ((sighting.pass & kPoolPassCamera) != 0u) {
    mesh.camera_draws += 1u;
    if ((sighting.pass & kPoolPassNearFadePs) != 0u) mesh.camera_near_fade_draws += 1u;
    mesh.camera_ps_hash = sighting.ps_hash;
  } else if ((sighting.pass & kPoolPassLight) != 0u) {
    mesh.light_draws += 1u;
  }
}

// Caller holds g_pool.mutex. `sighting` and `visibility` (both optional) are
// what the draw tells about the pass and the instance's camera visibility.
inline void ObservePoolInstance(uint64_t mesh_key, uint32_t vs_hash, const float* world, uint32_t frame,
                                const PoolSighting* sighting = nullptr, const PoolVisibility* visibility = nullptr,
                                const float* param2 = nullptr) {
  const InstanceKey key{mesh_key, MatrixHash(world, kPoolWorldFloats)};
  ObservedInstance& observed = g_pool.observations[key];
  if (observed.rejected) return;
  if (sighting != nullptr) {
    NotePoolSightingTracked(observed, key, *sighting, visibility, frame);
    if (observed.merged_mesh_key != 0u) {
      const auto merged = g_pool.observations.find(InstanceKey{observed.merged_mesh_key, key.matrix_hash});
      if (merged != g_pool.observations.end()) {
        NotePoolSightingTracked(merged->second, InstanceKey{observed.merged_mesh_key, key.matrix_hash}, *sighting, visibility, frame);
      }
    }
  }
  if (observed.admitted) {
    // Diagnostic only: how often and how recently an admitted instance is seen.
    if (observed.last_frame != frame) {
      observed.count += 1u;
      observed.last_frame = frame;
    }
    return;
  }
  if (observed.count == 0u) {
    // Diagnostic only: a new exact matrix next to an earlier one for the same
    // mesh. Counts objects whose matrix jitters instead of staying identical.
    const auto [near_it, inserted] = g_pool.near_index.try_emplace(PoolNearKey(mesh_key, world));
    if (inserted) {
      near_it->second.matrix_hash = key.matrix_hash;
      std::memcpy(near_it->second.matrix, world, sizeof(float) * kPoolWorldFloats);
    } else if (near_it->second.matrix_hash != key.matrix_hash) {
      PoolFamilyStats& family = g_pool.families[vs_hash];
      g_pool.stats.near_misses += 1u;
      family.near_misses += 1u;
      for (uint32_t i = 0; i < kPoolWorldFloats; ++i) {
        family.near_miss_max_delta = (std::max)(family.near_miss_max_delta, std::fabs(world[i] - near_it->second.matrix[i]));
      }
      if (family.near_miss_samples.size() < 2u * kPoolMaxRejectSamples) {
        PoolMatrixSample first;
        std::memcpy(first.matrix, near_it->second.matrix, sizeof(float) * kPoolWorldFloats);
        PoolMatrixSample second;
        std::memcpy(second.matrix, world, sizeof(float) * kPoolWorldFloats);
        family.near_miss_samples.push_back(first);
        family.near_miss_samples.push_back(second);
      }
    }
    if (g_pool.near_index.size() > kPoolMaxNearIndex) g_pool.near_index.clear();
  }
  if (observed.count == 0u) observed.first_frame = frame;
  if (observed.count == 0u || observed.last_frame != frame) {
    observed.count += 1u;
    observed.last_frame = frame;
  }
  observed.vs_hash = vs_hash;
  std::memcpy(observed.matrix, world, sizeof(float) * kPoolWorldFloats);
  if (param2 != nullptr) std::memcpy(observed.param2, param2, sizeof(observed.param2));
  if (observed.count < kPoolStableObservations) return;
  const auto mesh_it = g_pool.mesh_by_key.find(mesh_key);
  if (mesh_it != g_pool.mesh_by_key.end()) {
    AdmitPoolInstance(observed, mesh_key, mesh_it->second);
  } else if (g_pool.alpha_keys.count(mesh_key) != 0u) {
    g_pool.alpha_refusals_by_vs[vs_hash].no_mesh += 1u;
    if (g_pool.no_mesh_keys.size() < kPoolNoMeshKeysMax || g_pool.no_mesh_keys.count(mesh_key) != 0u) {
      PoolNoMeshKey& seen = g_pool.no_mesh_keys[mesh_key];
      if (seen.count == 0u) seen.first_frame = frame;
      seen.vs_hash = vs_hash;
      seen.last_frame = frame;
      seen.count += 1u;
    } else {
      g_pool.no_mesh_keys_dropped += 1u;
    }
  }
}

// ---------------------------------------------------------------------------
// Instance motion probe (diagnostic only; see PoolMotionStats).

// Distance between two floats in ULPs (+0 and -0 are equal). UINT32_MAX when
// either is non-finite; finite distances are capped below that.
inline uint32_t PoolUlpDistance(float a, float b) {
  if (!std::isfinite(a) || !std::isfinite(b)) return UINT32_MAX;
  const auto ordered = [](float value) {
    int32_t bits = 0;
    std::memcpy(&bits, &value, sizeof(bits));
    return bits < 0 ? -static_cast<int64_t>(bits & 0x7FFFFFFF) : static_cast<int64_t>(bits);
  };
  const int64_t difference = ordered(a) - ordered(b);
  const uint64_t distance = static_cast<uint64_t>(difference < 0 ? -difference : difference);
  return distance >= UINT32_MAX ? UINT32_MAX - 1u : static_cast<uint32_t>(distance);
}

inline PoolMotion MeasurePoolMotion(const float* world, const float* prev_world) {
  PoolMotion motion;
  motion.exact = std::memcmp(world, prev_world, sizeof(float) * kPoolWorldFloats) == 0;
  for (uint32_t i = 0; i < kPoolWorldFloats; ++i) {
    if (!std::isfinite(prev_world[i])) motion.finite = false;
    motion.ulps = (std::max)(motion.ulps, PoolUlpDistance(world[i], prev_world[i]));
  }
  if (!motion.finite) {
    motion.meters = std::numeric_limits<float>::quiet_NaN();
    motion.basis = std::numeric_limits<float>::quiet_NaN();
    return motion;
  }
  float translation[3] = {};
  float prev_translation[3] = {};
  PoolMatrixTranslation(world, translation);
  PoolMatrixTranslation(prev_world, prev_translation);
  const float dx = translation[0] - prev_translation[0];
  const float dy = translation[1] - prev_translation[1];
  const float dz = translation[2] - prev_translation[2];
  motion.meters = std::sqrt(dx * dx + dy * dy + dz * dz);
  for (uint32_t i = 0; i < kPoolWorldFloats; ++i) {
    if (i == 3u || i == 7u || i == 11u) continue;  // translation (PoolMatrixTranslation)
    motion.basis = (std::max)(motion.basis, std::fabs(world[i] - prev_world[i]));
  }
  motion.moved = motion.meters > kPoolMotionMovedMeters || motion.basis > kPoolMotionMovedBasis;
  return motion;
}

inline size_t PoolMotionUlpBucket(uint32_t ulps) {
  if (ulps == 0u) return 0u;
  if (ulps == 1u) return 1u;
  if (ulps < 4u) return 2u;
  if (ulps < 16u) return 3u;
  if (ulps < 256u) return 4u;
  if (ulps < 65536u) return 5u;
  return 6u;
}

inline size_t PoolMotionMeterBucket(float meters) {
  if (!(meters >= 0.f)) return kPoolMotionMeterBuckets - 1u;  // non-finite
  if (meters == 0.f) return 0u;
  constexpr float kLimits[] = {1e-6f, 1e-5f, 1e-4f, 1e-3f, 1e-2f, 1e-1f, 1.f};
  for (size_t i = 0; i < sizeof(kLimits) / sizeof(kLimits[0]); ++i) {
    if (meters <= kLimits[i]) return i + 1u;
  }
  return kPoolMotionMeterBuckets - 1u;
}

inline const char* PoolMotionUlpBucketName(size_t bucket) {
  constexpr const char* kNames[kPoolMotionUlpBuckets] = {"0", "1", "2-3", "4-15", "16-255", "256-65535", "more"};
  return bucket < kPoolMotionUlpBuckets ? kNames[bucket] : "?";
}

inline const char* PoolMotionMeterBucketName(size_t bucket) {
  constexpr const char* kNames[kPoolMotionMeterBuckets] = {"0",     "<=1e-6", "<=1e-5", "<=1e-4", "<=1e-3",
                                                           "<=0.01", "<=0.1", "<=1",    "more"};
  return bucket < kPoolMotionMeterBuckets ? kNames[bucket] : "?";
}

// ---------------------------------------------------------------------------
// Moving rigid objects (path 2, P2a).

// The game left prevWorld unfilled (all zero: shadow passes).
inline bool PoolPrevWorldFilled(const float* prev_world) {
  bool identity = true;
  for (uint32_t i = 0; i < kPoolWorldFloats; ++i) {
    const float expected = (i == 0u || i == 5u || i == 10u) ? 1.f : 0.f;
    if (prev_world[i] != expected) identity = false;
  }
  if (identity) return false;
  for (uint32_t i = 0; i < kPoolWorldFloats; ++i) {
    if (prev_world[i] != 0.f) return true;
  }
  return false;
}

// The P2a rule for one camera-view sighting: prevWorld filled and finite, and
// a translation component off by more than max(kPoolMovingMeters, 4 ULP of
// the coordinate) or a basis element off by more than kPoolMovingBasis times
// the largest basis element (at least 1).
inline bool PoolSightingMoves(const float* world, const float* prev_world) {
  if (!PoolPrevWorldFilled(prev_world)) return false;
  for (uint32_t i = 0; i < kPoolWorldFloats; ++i) {
    if (!std::isfinite(prev_world[i]) || !std::isfinite(world[i])) return false;
  }
  float scale = 1.f;
  for (uint32_t i = 0; i < kPoolWorldFloats; ++i) {
    if (i == 3u || i == 7u || i == 11u) continue;
    scale = (std::max)(scale, std::fabs(world[i]));
  }
  for (uint32_t i = 0; i < kPoolWorldFloats; ++i) {
    const float difference = std::fabs(world[i] - prev_world[i]);
    if (i == 3u || i == 7u || i == 11u) {
      const float magnitude = (std::max)(std::fabs(world[i]), std::fabs(prev_world[i]));
      if (difference > (std::max)(kPoolMovingMeters, magnitude * 4.76837158e-7f)) return true;  // 2^-21
    } else if (difference > kPoolMovingBasis * scale) {
      return true;
    }
  }
  return false;
}

// Caller holds g_pool.mutex. Follow mode: moving objects stay in the pool.
inline bool PoolFollowMode() {
  return g_pool.follow_moving.load(std::memory_order_relaxed) && !g_pool.exclude_moving.load(std::memory_order_relaxed);
}

// Caller holds g_pool.mutex. Clears the admitted flag of the observations that map to a mesh.
inline void ClearPoolMeshAdmitted(uint32_t mesh_id) {
  for (auto& [key, observed] : g_pool.observations) {
    if (!observed.admitted) continue;
    const auto mesh_it = g_pool.mesh_by_key.find(key.mesh_key);
    if (mesh_it != g_pool.mesh_by_key.end() && mesh_it->second == mesh_id) observed.admitted = false;
  }
}

// Caller holds g_pool.mutex. Flags a mesh dynamic and removes its admitted
// instances (their observations no longer count as admitted; AdmitPoolInstance
// refuses them while the flag is set). Returns the instances removed.
inline uint32_t MarkPoolMeshDynamic(uint32_t mesh_id) {
  if (mesh_id >= g_pool.meshes.size() || g_pool.meshes[mesh_id].dynamic) return 0u;
  g_pool.meshes[mesh_id].dynamic = true;
  g_pool.dynamic_flag_revision += 1u;
  g_pool.stats.dynamic_meshes_marked += 1u;
  const uint32_t removed = RemovePoolInstances([mesh_id](const WorldInstance& instance) { return instance.mesh_id == mesh_id; });
  ClearPoolMeshAdmitted(mesh_id);
  g_pool.stats.dynamic_retired += removed;
  if (removed != 0u && g_pool.lifecycle_lines_logged < kPoolLifecycleLogLines) {
    g_pool.lifecycle_lines_logged += 1u;
    g_pool.pending_lines.push_back(renodx::utils::log::BuildString("falcom_world::pool: frame ", g_state.frame.load(), ": mesh ",
                                                                   renodx::utils::log::AsHex(g_pool.meshes[mesh_id].mesh_key),
                                                                   " flagged moving, removed ", removed, " instances, follow mode ",
                                                                   PoolFollowMode() ? "on" : "off"));
  }
  return removed;
}

// Caller holds g_pool.mutex. Marks the mesh of a draw key seen moving, when
// moving objects are kept out and the key's mesh is captured.
inline void ApplyPoolDynamicKey(uint64_t mesh_key, PoolDynamicMesh& entry) {
  if (!g_pool.dynamic_applied || !entry.moving_now) return;
  const auto mesh_it = g_pool.mesh_by_key.find(mesh_key);
  if (mesh_it == g_pool.mesh_by_key.end()) return;
  entry.retired_instances += MarkPoolMeshDynamic(mesh_it->second);
}

// Caller holds g_pool.mutex. Makes the mesh flags follow the switch: on flags
// the meshes of every key seen moving (removing their instances); off clears
// the flags (their observations admit again at their next sighting).
inline void ApplyPoolDynamicSwitch() {
  const bool on = g_pool.exclude_moving.load(std::memory_order_relaxed) || g_pool.follow_moving.load(std::memory_order_relaxed);
  if (on == g_pool.dynamic_applied) return;
  g_pool.dynamic_applied = on;
  if (on) {
    for (auto& [key, entry] : g_pool.dynamic_keys) ApplyPoolDynamicKey(key, entry);
  } else {
    for (WorldMesh& mesh : g_pool.meshes) mesh.dynamic = false;
    g_pool.dynamic_flag_revision += 1u;
  }
}

// Caller holds g_pool.mutex. Removes the admitted instances of an alpha-tested mesh and
// clears their observations' admitted flag (AdmitPoolInstance refuses them while off).
inline uint32_t RetirePoolMeshAlpha(uint32_t mesh_id) {
  const uint32_t removed = RemovePoolInstances([mesh_id](const WorldInstance& instance) { return instance.mesh_id == mesh_id; });
  ClearPoolMeshAdmitted(mesh_id);
  g_pool.stats.alpha_removed += removed;
  return removed;
}

// Which parts of an incoming material differ from the first one (kPoolAlphaDiff* bits).
inline uint8_t PoolAlphaDiff(const PoolAlphaMaterial& first, const PoolAlphaMaterial& incoming) {
  uint8_t fields = 0u;
  if (first.view != incoming.view) {
    fields |= kPoolAlphaDiffView;
    if (first.resource != incoming.resource) fields |= kPoolAlphaDiffResource;
  }
  if (first.swizzle != incoming.swizzle) fields |= kPoolAlphaDiffSwizzle;
  if (std::memcmp(&first.threshold, &incoming.threshold, sizeof(float)) != 0) fields |= kPoolAlphaDiffThreshold;
  if (std::memcmp(first.scroll, incoming.scroll, sizeof(first.scroll)) != 0) fields |= kPoolAlphaDiffScroll;
  return fields;
}

// Caller holds g_pool.mutex. Records conflict fields; the first conflict keeps its incoming
// material. Returns true when a conflict is newly set.
inline bool SetPoolAlphaConflict(PoolAlphaMaterialState* held, uint8_t fields, const PoolAlphaMaterial& incoming) {
  if (fields == 0u) return false;
  const bool newly = held->conflict_fields == 0u;
  if (newly) held->conflict_incoming = incoming;
  held->conflict_fields |= fields;
  held->conflict = true;
  return newly;
}

// Caller holds g_pool.mutex. Folds an incoming material into a key's or a mesh's state. An
// unreadable material (texture 0) never conflicts; an empty state takes the first readable one;
// a differing one sets conflict (bitwise float compare: a NaN threshold equals itself).
// Returns true when conflict is newly set.
inline bool AbsorbPoolAlphaMaterial(PoolAlphaMaterialState* held, const PoolAlphaMaterial& incoming) {
  if (incoming.view == 0u) return false;
  if (held->material.view == 0u) {
    held->material = incoming;
    return false;
  }
  const uint8_t fields = PoolAlphaDiff(held->material, incoming);
  return (fields & 15u) != 0u && SetPoolAlphaConflict(held, fields, incoming);
}

// Caller holds g_pool.mutex. Folds a key's state into a mesh's state: its material, its conflict
// fields (the first conflict and its material are kept) and its layout when the mesh has none.
// Returns true when conflict is newly set.
inline bool FoldPoolAlphaState(PoolAlphaMaterialState* held, const PoolAlphaMaterialState& key_state) {
  const bool newly_material = AbsorbPoolAlphaMaterial(held, key_state.material);
  const bool newly_fields = SetPoolAlphaConflict(held, key_state.conflict_fields, key_state.conflict_incoming);
  return newly_material || newly_fields;
}

// Caller holds g_pool.mutex. Flags a mesh alpha-tested (MarkPoolMeshDynamic's pattern) and folds
// its key's state into the mesh. Removes its instances when it is newly flagged or newly conflicted.
inline uint32_t MarkPoolMeshAlpha(uint32_t mesh_id, const PoolAlphaState& key_state) {
  if (mesh_id >= g_pool.meshes.size()) return 0u;
  WorldMesh& mesh = g_pool.meshes[mesh_id];
  const bool newly_flagged = !mesh.alpha;
  mesh.alpha = true;
  const bool newly_conflicted = FoldPoolAlphaState(&mesh.alpha_state, key_state);
  if (newly_conflicted) g_pool.stats.alpha_meshes_conflicted += 1u;
  if (!newly_flagged && !newly_conflicted) return 0u;
  return RetirePoolMeshAlpha(mesh_id);
}

// Caller holds g_pool.mutex. With alpha_foliage off, removes the instances of every
// alpha-tested mesh once per switch-off.
inline void ApplyPoolAlphaSwitch() {
  if (g_pool.alpha_foliage.load(std::memory_order_relaxed)) {
    g_pool.alpha_off_applied = false;
    return;
  }
  if (g_pool.alpha_off_applied) return;
  g_pool.alpha_off_applied = true;
  for (uint32_t mesh_id = 0u; mesh_id < g_pool.meshes.size(); ++mesh_id) {
    if (g_pool.meshes[mesh_id].alpha) RetirePoolMeshAlpha(mesh_id);
  }
}

void RequeuePoolMeshKey(uint64_t mesh_key);

// Caller holds g_pool.mutex. Folds a draw's material into its key (a key whose draws read
// differing materials is conflicted) and into the key's mesh when the mesh exists. A key
// flagged before its mesh is captured is flagged at the capture (ApplyPoolMesh). With
// alpha_foliage on, a mesh captured without UVs (captured before its key was flagged) is
// requeued once for its UVs (alpha_uv_requeued).
inline void NotePoolAlphaMaterial(uint64_t mesh_key, const PoolAlphaMaterial& material, const PoolVertexBuffers* vbs = nullptr) {
  PoolAlphaState& key_state = g_pool.alpha_keys[mesh_key];
  if (vbs != nullptr && !key_state.layout.vbs_known) {
    key_state.layout.vbs = *vbs;
    key_state.layout.vbs_known = true;
  }
  if (AbsorbPoolAlphaMaterial(&key_state, material)) g_pool.stats.alpha_conflicts += 1u;
  const auto mesh_it = g_pool.mesh_by_key.find(mesh_key);
  if (mesh_it == g_pool.mesh_by_key.end()) return;
  MarkPoolMeshAlpha(mesh_it->second, key_state);
  if (g_pool.alpha_foliage.load(std::memory_order_relaxed) && material.view != 0u
      && g_pool.meshes[mesh_it->second].uvs.empty() && g_pool.alpha_uv_requeued.insert(mesh_key).second) {
    RequeuePoolMeshKey(mesh_key);
    g_pool.stats.alpha_uv_requeues += 1u;
  }
}

// Reads the alpha material a pixel shader uses (t0 texture, b5 threshold at threshold_offset
// and scroll, b10 swizzle) for a draw whose pixel shader carries kTraitAlphaMaterial. False when
// any part is not readable; the caller then flags the key with an empty material
// (fails closed). Counts the draw in the alpha stats.
inline bool ReadPoolAlphaDraw(reshade::api::command_list* cmd_list, const WorldCommandListData& cl_data, uint32_t threshold_offset,
                              PoolAlphaMaterial* out) {
  const reshade::api::resource material = cl_data.ps_cb[contract::kAlphaMaterialSlot];
  const reshade::api::resource swizzle = cl_data.ps_cb[contract::kAlphaSwizzleSlot];
  out->view = cl_data.ps_srv_view[contract::kAlphaTexSlot].handle;
  static_assert((kPsSrvResourceSlots & (1u << contract::kAlphaTexSlot)) != 0u, "the bind hook resolves the alpha t0 resource");
  out->resource = cl_data.ps_srv[contract::kAlphaTexSlot].handle;
  bool readable = out->view != 0u && material.handle != 0u && cl_data.ps_cb_offset[contract::kAlphaMaterialSlot] == 0u;
  std::array<uint8_t, kTrackedCbBytes> bytes = {};
  readable = readable && ReadTrackedCbBytes(cmd_list, material, bytes.data(), threshold_offset + sizeof(float));
  if (readable) {
    std::memcpy(&out->threshold, bytes.data() + threshold_offset, sizeof(float));
    std::memcpy(out->scroll, bytes.data() + contract::kAlphaUvScrollOffset, sizeof(out->scroll));
    if (swizzle.handle != 0u) {
      readable = cl_data.ps_cb_offset[contract::kAlphaSwizzleSlot] == 0u
                 && ReadTrackedCbBytes(cmd_list, swizzle, &out->swizzle, sizeof(uint32_t));
      out->swizzle &= 1u;  // the shader reads bit 0 only (other bits must not make a conflict)
    }
  }
  std::lock_guard<std::mutex> lock(g_pool.mutex);
  g_pool.stats.alpha_draws += 1u;
  if (!readable) {
    g_pool.stats.alpha_cb_unavailable += 1u;
    *out = {};
  }
  return readable;
}

// Reads planar world-XZ albedo constants (b5 density at planar_offset, b10 swizzle bit 0) for an
// atlas-only draw whose pixel shader carries kTraitPlanarAlbedo. Counts planar_trait_draws and each
// failure condition in g_pool.stats.
inline bool ReadPoolPlanarAlbedo(
    reshade::api::command_list* cmd_list,
    const WorldCommandListData& cl_data,
    const contract::ShaderTraits& ps_traits,
    PoolPlanarAlbedo* out) {
  *out = {};
  if ((ps_traits.flags & contract::kTraitPlanarAlbedo) == 0u) return false;
  const auto count_result = [&](uint64_t PoolStats::* fail_counter) {
    if (fail_counter != nullptr) {
      *out = {};
    }
    std::lock_guard<std::mutex> lock(g_pool.mutex);
    g_pool.stats.planar_trait_draws += 1u;
    if (fail_counter != nullptr) {
      g_pool.stats.*fail_counter += 1u;
    }
  };
  if (cl_data.ps_cb_offset[contract::kAlphaMaterialSlot] != 0u) {
    count_result(&PoolStats::planar_fail_cb_offset);
    return false;
  }
  if (!ReadTrackedCbBytes(cmd_list, cl_data.ps_cb[contract::kAlphaMaterialSlot], &out->density, sizeof(float),
                          static_cast<uint64_t>(ps_traits.planar_offset))) {
    count_result(&PoolStats::planar_fail_read);
    return false;
  }
  if (!std::isfinite(out->density) || out->density == 0.f) {
    count_result(&PoolStats::planar_fail_density);
    return false;
  }
  const reshade::api::resource swizzle_cb = cl_data.ps_cb[contract::kAlphaSwizzleSlot];
  if (swizzle_cb.handle != 0u
      && (cl_data.ps_cb_offset[contract::kAlphaSwizzleSlot] != 0u
          || !ReadTrackedCbBytes(cmd_list, swizzle_cb, &out->swizzle, sizeof(uint32_t)))) {
    count_result(&PoolStats::planar_fail_swizzle);
    return false;
  }
  out->swizzle &= 1u;  // the shader reads bit 0 only
  count_result(nullptr);
  return true;
}

// A63: reads the material an atlas-only static draw applies beyond t0: b5 uvScroll0_g and (when the pixel shader uses it)
// diffuseMapColor0_g, b10 swizzle bit 0, s0 address modes (bits 1..4, coded as in deform_live.hpp) and swizzle bit 6 when
// the vertex shader scales TEXCOORD0 by the instance world scale. False when b5 or b10 is not readable.
inline bool ReadPoolStaticAlbedo(
    reshade::api::command_list* cmd_list,
    const WorldCommandListData& cl_data,
    const DrawRecord& draw,
    const contract::ShaderTraits& ps_traits,
    PoolStaticAlbedo* out) {
  *out = {};
  const reshade::api::resource material = cl_data.ps_cb[contract::kAlphaMaterialSlot];
  if (material.handle == 0u || cl_data.ps_cb_offset[contract::kAlphaMaterialSlot] != 0u
      || !ReadTrackedCbBytes(cmd_list, material, out->scroll, sizeof(out->scroll), contract::kAlphaUvScrollOffset)) {
    *out = {};
    return false;
  }
  if (ps_traits.diffuse_color_offset >= 0) {
    out->tinted = ReadTrackedCbBytes(cmd_list, material, out->tint, sizeof(out->tint),
                                     static_cast<uint64_t>(ps_traits.diffuse_color_offset));
    if (!out->tinted) std::fill(std::begin(out->tint), std::end(out->tint), 1.f);
  }
  const reshade::api::resource swizzle_cb = cl_data.ps_cb[contract::kAlphaSwizzleSlot];
  if (swizzle_cb.handle != 0u
      && (cl_data.ps_cb_offset[contract::kAlphaSwizzleSlot] != 0u
          || !ReadTrackedCbBytes(cmd_list, swizzle_cb, &out->swizzle, sizeof(uint32_t)))) {
    *out = {};
    return false;
  }
  out->swizzle &= 1u;  // the shader reads bit 0 only
  // s0 pairs with t0; no bound sampler is the D3D11 default (clamp). Codes: 0 wrap, 1 mirror, 2 clamp or border, 3 mirror once.
  uint32_t address_u = 2u;
  uint32_t address_v = 2u;
  ID3D11SamplerState* sampler = nullptr;
  if (auto* context = reinterpret_cast<ID3D11DeviceContext*>(cmd_list->get_native()); context != nullptr) {  // NOLINT(performance-no-int-to-ptr)
    context->PSGetSamplers(contract::kAlphaTexSlot, 1u, &sampler);
  }
  if (sampler != nullptr) {
    D3D11_SAMPLER_DESC desc = {};
    sampler->GetDesc(&desc);
    sampler->Release();
    const auto address_code = [](D3D11_TEXTURE_ADDRESS_MODE mode) -> uint32_t {
      if (mode == D3D11_TEXTURE_ADDRESS_WRAP) return 0u;
      if (mode == D3D11_TEXTURE_ADDRESS_MIRROR) return 1u;
      return (mode == D3D11_TEXTURE_ADDRESS_MIRROR_ONCE ? 3u : 2u);
    };
    address_u = address_code(desc.AddressU);
    address_v = address_code(desc.AddressV);
  }
  out->swizzle |= (address_u << 1) | (address_v << 3);
  if ((contract::LookupVertexTraits(draw.vs_pipeline).flags & contract::kTraitWorldScaleUv) != 0u) out->swizzle |= 64u;
  return true;
}
// Verdict of one camera sighting (NotePoolMotion). Unknown: no evidence either way.
enum class PoolSightingVerdict : uint8_t { Unknown, Still, Moving };

// Caller holds g_pool.mutex. Acts on a camera sighting's verdict: a moving
// sighting marks its key moving; a still one releases a moving key once
// kPoolMovingHoldFrames passed since its last moving sighting (kPoolHotHoldFrames for a key
// released or orphan-retired before), and unflags its mesh when no other moving key maps to it.
inline void NotePoolCameraMotion(uint64_t mesh_key, uint32_t vs_hash, const float* world, const float* prev_world,
                                 bool indirect, uint32_t frame, PoolSightingVerdict verdict) {
  auto it = g_pool.dynamic_keys.find(mesh_key);
  if (verdict == PoolSightingVerdict::Still) {
    if (it == g_pool.dynamic_keys.end()) return;
    PoolDynamicMesh& entry = it->second;
    if (!entry.moving_now || frame < entry.last_frame + (entry.released + entry.retired_orphans != 0u ? kPoolHotHoldFrames : kPoolMovingHoldFrames)) return;
    entry.moving_now = false;
    entry.released += 1u;
    const auto mesh_it = g_pool.mesh_by_key.find(mesh_key);
    if (g_pool.dynamic_applied && mesh_it != g_pool.mesh_by_key.end() && mesh_it->second < g_pool.meshes.size()
        && g_pool.meshes[mesh_it->second].dynamic) {
      bool shared = false;
      for (const auto& [other_key, other] : g_pool.dynamic_keys) {
        if (!other.moving_now || other_key == mesh_key) continue;
        const auto other_mesh = g_pool.mesh_by_key.find(other_key);
        if (other_mesh != g_pool.mesh_by_key.end() && other_mesh->second == mesh_it->second) shared = true;
      }
      if (!shared) {
        g_pool.meshes[mesh_it->second].dynamic = false;
        g_pool.dynamic_flag_revision += 1u;
        g_pool.stats.dynamic_released += 1u;
      }
    }
    return;
  }
  if (it == g_pool.dynamic_keys.end()) {
    if (g_pool.dynamic_keys.size() >= kPoolMaxDynamicKeys) {
      g_pool.stats.dynamic_cap_drops += 1u;
      return;
    }
    it = g_pool.dynamic_keys.emplace(mesh_key, PoolDynamicMesh{}).first;
    it->second.vs_hash = vs_hash;
    it->second.first_frame = frame;
    g_pool.stats.dynamic_keys += 1u;
  }
  PoolDynamicMesh& entry = it->second;
  entry.moving_now = true;
  entry.last_frame = (std::max)(entry.last_frame, frame);
  entry.moving_sightings += 1u;
  if (indirect) entry.indirect_sightings += 1u;
  float translation[3] = {};
  float prev_translation[3] = {};
  PoolMatrixTranslation(world, translation);
  PoolMatrixTranslation(prev_world, prev_translation);
  const float dx = translation[0] - prev_translation[0];
  const float dy = translation[1] - prev_translation[1];
  const float dz = translation[2] - prev_translation[2];
  const float meters = std::sqrt(dx * dx + dy * dy + dz * dz);
  float basis = 0.f;
  for (uint32_t i = 0; i < kPoolWorldFloats; ++i) {
    if (i == 3u || i == 7u || i == 11u) continue;
    basis = (std::max)(basis, std::fabs(world[i] - prev_world[i]));
  }
  if (entry.moving_sightings == 1u || meters > entry.max_meters) {
    std::memcpy(entry.world, world, sizeof(entry.world));
    std::memcpy(entry.prev_world, prev_world, sizeof(entry.prev_world));
  }
  entry.max_meters = (std::max)(entry.max_meters, meters);
  entry.max_basis = (std::max)(entry.max_basis, basis);
  ApplyPoolDynamicKey(mesh_key, entry);
}

// The draw one sighting came from (motion samples).
struct PoolMotionDraw {
  uint8_t pass = 0u;
  bool indirect = false;
  uint32_t instances = 0u;  // elements read back
  uint32_t moved = 0u;      // of them counted as moved
};

// Caller holds g_pool.mutex. Follow mode, a camera sighting of a mesh flagged
// dynamic: the instance at prevWorld moves to world (its pose follows the
// object). Without one, a moving pose is admitted directly when a copy of its
// key may follow it; otherwise it is not admitted.
// Translation distance of two 4x3 matrices (row-major, translation in [3], [7], [11]).
inline float PoolTranslationDistance(const float* a, const float* b) {
  const float dx = a[3] - b[3], dy = a[7] - b[7], dz = a[11] - b[11];
  return std::sqrt(dx * dx + dy * dy + dz * dz);
}

inline void FollowPoolMovingInstance(uint64_t mesh_key, uint32_t vs_hash, const float* world, const float* prev_world,
                                     bool copy_follow, uint32_t frame, PoolSightingVerdict verdict) {
  if (!PoolFollowMode() || verdict == PoolSightingVerdict::Unknown) return;
  const auto mesh_it = g_pool.mesh_by_key.find(mesh_key);
  if (mesh_it == g_pool.mesh_by_key.end() || mesh_it->second >= g_pool.meshes.size()) return;
  const uint32_t mesh_id = mesh_it->second;
  if (!g_pool.meshes[mesh_id].dynamic) return;
  if (std::memcmp(world, prev_world, sizeof(float) * kPoolWorldFloats) != 0) {
    // One scan picks the target: the instance at prevWorld, else (Moving only) the
    // nearest relink candidate of this key that was followed within the window.
    WorldInstance* target = nullptr;
    WorldInstance* relink = nullptr;
    float relink_distance = 3.0e38f;
    const float step = PoolTranslationDistance(world, prev_world);
    const bool world_finite = std::isfinite(world[3]) && std::isfinite(world[7]) && std::isfinite(world[11]);
    {
      const PoolCpuTimer scan_timer{&g_perf_gate.block_us[kPerfBlockFollowScan]};
      for (WorldInstance& instance : g_pool.instances) {
        if (instance.mesh_id != mesh_id) continue;
        if (std::memcmp(instance.matrix, prev_world, sizeof(float) * kPoolWorldFloats) == 0) {
          target = &instance;
          break;
        }
        if (!world_finite || verdict != PoolSightingVerdict::Moving || !instance.dynamic || instance.mesh_key != mesh_key) continue;
        if (instance.last_follow_frame >= frame || frame - instance.last_follow_frame > kPoolFollowRelinkFrames) continue;
        const float gap = static_cast<float>(frame - instance.last_follow_frame);
        const float limit = (gap + 1.f) * (std::max)(step, 0.02f) * 1.5f + 0.1f;
        const float distance = PoolTranslationDistance(instance.matrix, world);
        if (distance <= limit && distance < relink_distance) {
          relink = &instance;
          relink_distance = distance;
        }
      }
    }
    WorldInstance* picked = target != nullptr ? target : relink;
    if (picked != nullptr) {
      float bounds_min[3] = {};
      float bounds_max[3] = {};
      if (!ComputePoolInstanceBounds(g_pool.meshes[mesh_id], world, bounds_min, bounds_max)) {
        g_pool.stats.follow_rejected_bounds += 1u;
        return;
      }
      WorldInstance& instance = *picked;
      const uint64_t old_hash = MatrixHash(instance.matrix, kPoolWorldFloats);
      const uint64_t new_hash = MatrixHash(world, kPoolWorldFloats);
      g_pool.admitted_keys.erase(PoolAdmittedKey(mesh_id, old_hash));
      g_pool.admitted_keys.insert(PoolAdmittedKey(mesh_id, new_hash));
      std::memcpy(instance.matrix, world, sizeof(float) * kPoolWorldFloats);
      ComputeMatrixInverse(instance.matrix, instance.inverse_world);
      std::memcpy(instance.bounds_min, bounds_min, sizeof(bounds_min));
      std::memcpy(instance.bounds_max, bounds_max, sizeof(bounds_max));
      if (!instance.dynamic) BumpPoolRevision(PoolRevisionSource::Promote);  // a new dynamic instance is re-partitioned by a rebuild
      instance.dynamic = true;
      instance.last_follow_frame = frame;
      instance.follows += 1u;
      const auto dynamic = g_pool.dynamic_keys.find(mesh_key);
      if (dynamic != g_pool.dynamic_keys.end()) dynamic->second.follows += 1u;
      // The observation of the old pose continues at the new one. If the new pose
      // already has an observation, insert() hands the node back and the old counts
      // are dropped (observation re-key semantics are unchanged).
      auto node = g_pool.observations.extract(InstanceKey{mesh_key, old_hash});
      if (!node.empty()) {
        node.key() = InstanceKey{mesh_key, new_hash};
        ObservedInstance& observed = node.mapped();
        std::memcpy(observed.matrix, world, sizeof(float) * kPoolWorldFloats);
        observed.admitted = true;
        observed.first_frame = frame;
        g_pool.observations.insert(std::move(node));
      }
      if (target == nullptr) g_pool.stats.follow_relinks += 1u;
      g_pool.dynamic_revision += 1u;
      g_pool.stats.follow_hits += 1u;
      return;
    }
  }
  if (verdict != PoolSightingVerdict::Moving) return;
  if (!copy_follow) {
    g_pool.stats.follow_misses_skipped += 1u;
    return;
  }
  const uint64_t matrix_hash = MatrixHash(world, kPoolWorldFloats);
  if (g_pool.admitted_keys.count(PoolAdmittedKey(mesh_id, matrix_hash)) != 0u) return;
  ObservedInstance& observed = g_pool.observations[InstanceKey{mesh_key, matrix_hash}];
  if (observed.rejected) return;
  if (observed.count == 0u) observed.first_frame = frame;
  observed.vs_hash = vs_hash;
  std::memcpy(observed.matrix, world, sizeof(float) * kPoolWorldFloats);
  if (AdmitPoolInstance(observed, mesh_key, mesh_id, true)) g_pool.stats.follow_admits += 1u;
}

// Caller holds g_pool.mutex. Before ObservePoolInstance of the same sighting
// (whether its (mesh, world) was seen in an earlier frame is read here).
inline PoolSightingVerdict NotePoolMotion(PoolFamilyStats& family, uint64_t mesh_key, uint32_t vs_hash,
                                          const float* world, const float* prev_world, const PoolMotion& motion,
                                          uint32_t frame, const PoolMotionDraw& draw, uint32_t element) {
  PoolMotionStats& stats = g_pool.stats.motion;
  const auto observed = g_pool.observations.find(InstanceKey{mesh_key, MatrixHash(world, kPoolWorldFloats)});
  const bool known = observed != g_pool.observations.end() && observed->second.count != 0u;
  const bool repeat = known && observed->second.first_frame < frame;  // first seen in an earlier frame
  const bool camera = (draw.pass & kPoolPassCamera) != 0u;
  const bool prev_differs = camera && PoolSightingMoves(world, prev_world);
  const bool stale = prev_differs && repeat;
  PoolSightingVerdict verdict = PoolSightingVerdict::Unknown;
  if (prev_differs && !repeat) {
    verdict = PoolSightingVerdict::Moving;
  } else if (camera && motion.finite && PoolPrevWorldFilled(prev_world)) {  // unchanged, or stale prev (repeat)
    verdict = PoolSightingVerdict::Still;
  }
  const size_t ulp_bucket = PoolMotionUlpBucket(motion.ulps);
  const size_t meter_bucket = PoolMotionMeterBucket(motion.meters);
  if (motion.exact) stats.exact += 1u;
  if (!motion.finite) stats.nonfinite += 1u;
  const bool zero_prev = !PoolPrevWorldFilled(prev_world);
  if (camera) {
    if (repeat) {
      stats.camera_repeat += 1u;
      if (motion.exact) stats.camera_repeat_exact += 1u;
    }
    if (zero_prev) stats.camera_zero_prev += 1u;
    if (prev_differs) {
      stats.rule_moving += 1u;
      if (stale) stats.rule_stale += 1u;
    }
  } else if ((draw.pass & kPoolPassLight) != 0u) {
    if (repeat) stats.light_repeat += 1u;
    if (zero_prev) stats.light_zero_prev += 1u;
  }
  if (repeat) {
    stats.repeat += 1u;
    family.motion_repeat += 1u;
    stats.repeat_ulps[ulp_bucket] += 1u;
    stats.repeat_meters[meter_bucket] += 1u;
    stats.max_repeat_ulps = (std::max)(stats.max_repeat_ulps, motion.ulps);
    family.motion_max_repeat_ulps = (std::max)(family.motion_max_repeat_ulps, motion.ulps);
    if (motion.finite) stats.max_repeat_meters = (std::max)(stats.max_repeat_meters, motion.meters);
  } else {
    stats.first += 1u;
    family.motion_first += 1u;
    stats.first_ulps[ulp_bucket] += 1u;
    stats.first_meters[meter_bucket] += 1u;
  }
  if (motion.moved) {
    stats.moved += 1u;
    family.motion_moved += 1u;
    if (repeat) stats.moved_repeat += 1u;
    if (draw.indirect) {
      stats.moved_indirect += 1u;
      family.motion_moved_indirect += 1u;
    }
    if ((draw.pass & kPoolPassCamera) != 0u) {
      stats.moved_camera += 1u;
    } else if ((draw.pass & kPoolPassLight) != 0u) {
      stats.moved_light += 1u;
    }
    family.motion_max_moved_meters = (std::max)(family.motion_max_moved_meters, motion.meters);
    PoolMotionDetail& detail = g_pool.motion_detail;
    if (detail.moved_mesh_keys.size() < kPoolMotionMaxMeshKeys) {
      if (detail.moved_mesh_keys.insert(mesh_key).second) stats.moved_meshes += 1u;
    } else if (detail.moved_mesh_keys.count(mesh_key) == 0u) {
      detail.moved_mesh_keys_full = true;
    }
  }
  uint32_t no_family_cap = 0u;
  std::vector<PoolMotionSample>* samples = nullptr;
  uint32_t* family_samples = nullptr;
  if (stale && g_pool.motion_detail.rule_stale_samples.size() < kPoolMotionRuleSamples) {
    samples = &g_pool.motion_detail.rule_stale_samples;  // every case until the cap
    family_samples = &no_family_cap;
  } else if (motion.moved && !repeat) {
    samples = &g_pool.motion_detail.moved_samples;
    family_samples = &family.motion_moved_samples;
  } else if (repeat && motion.ulps > kPoolMotionUlpNoise) {
    samples = &g_pool.motion_detail.repeat_samples;
    family_samples = &family.motion_repeat_samples;
  }
  if (samples == nullptr || samples->size() >= kPoolMotionMaxSamples
      || *family_samples >= kPoolMotionSamplesPerFamily) {
    return verdict;
  }
  *family_samples += 1u;
  PoolMotionSample& sample = samples->emplace_back();
  sample.vs_hash = vs_hash;
  sample.mesh_key = mesh_key;
  sample.frame = frame;
  sample.pass = draw.pass;
  sample.indirect = draw.indirect;
  sample.draw_instances = draw.instances;
  sample.element = element;
  sample.draw_moved = draw.moved;
  sample.repeat = repeat;
  sample.observed_frames = known ? observed->second.count : 0u;
  sample.admitted = known && observed->second.admitted;
  sample.ulps = motion.ulps;
  sample.meters = motion.meters;
  sample.basis = motion.basis;
  std::memcpy(sample.world, world, sizeof(float) * kPoolWorldFloats);
  std::memcpy(sample.prev_world, prev_world, sizeof(float) * kPoolWorldFloats);
  return verdict;
}

// What decides how the game camera sees an admitted instance (see
// shader_contract.hpp): whether any camera vertex shader drew it (an instance
// only ever drawn through light views is a shadow-only caster for the game),
// whether a light view drew it (a shadow caster), its fade inputs (the latest
// from a camera draw, else from a light draw, else those at admission) and
// whether the near fade applies (most of its camera draws used a pixel shader
// that near-fades). Sightings through another draw key of the same object
// are forwarded at observation (ObservePoolInstance). Caller holds g_pool.mutex.
struct PoolCameraVisibility {
  PoolVisibility inputs;
  const char* source = "none";  // where `inputs` came from: "camera draw", "light draw", "admission", "none"
  bool camera_seen = false;     // drawn by a camera VS
  bool light_seen = false;      // drawn by a light VS
  bool near_fade = false;       // most camera draws near-fade it
  uint32_t camera_ps_hash = 0u; // latest camera-draw pixel shader
  bool observed = false;        // its observation still exists
  uint32_t camera_frames = 0u;  // of the observation
  uint32_t light_frames = 0u;
  uint32_t camera_sightings = 0u;
  uint32_t camera_near_fade_sightings = 0u;
};

inline PoolCameraVisibility GetPoolCameraVisibility(const WorldInstance& instance) {
  PoolCameraVisibility result;
  const auto it = g_pool.observations.find(InstanceKey{instance.mesh_key, MatrixHash(instance.matrix, kPoolWorldFloats)});
  if (it != g_pool.observations.end()) {
    const ObservedInstance& observed = it->second;
    result.observed = true;
    result.camera_frames = observed.camera_frames;
    result.light_frames = observed.light_frames;
    result.camera_sightings = observed.camera_sightings;
    result.camera_near_fade_sightings = observed.camera_near_fade_sightings;
    result.camera_seen = observed.camera_sightings != 0u;
    result.light_seen = observed.light_frames != 0u;
    result.near_fade = PoolMostlyNearFade(observed.camera_near_fade_sightings, observed.camera_sightings);
    result.camera_ps_hash = observed.camera_ps_hash;
    if (observed.camera_visibility.valid) {
      result.inputs = observed.camera_visibility;
      result.source = "camera draw";
    } else if (observed.light_visibility.valid) {
      result.inputs = observed.light_visibility;
      result.source = "light draw";
    }
  }
  if (!result.inputs.valid && instance.visibility.valid) {
    result.inputs = instance.visibility;
    result.source = "admission";
  }
  return result;
}

// ---------------------------------------------------------------------------
// Draw-time scan.

inline std::string PoolHashText(uint32_t hash);

struct PoolDrawGate {
  contract::VsClass vs_class = contract::VsClass::Unclassified;
  PoolSkip skip = PoolSkip::None;
  PoolDrawState state = PoolDrawState::Ok;
  uint8_t pass = 0u;  // kPoolPass* bits, set when the draw passes the gate
  bool alpha_material = false;  // alpha-tested pixel shader on a rigid or wind vertex shader (recorded even when skipped)
  bool wind_rest = false;  // wind VS with an opaque or alpha-tested PS admitted as its rest pose (alpha_wind_opaque with alpha_foliage on)
  uint32_t alpha_threshold_offset = 0u;  // the pixel shader's threshold offset in b5 (alpha_material only)
  const char* unknown_reason = nullptr;  // PixelUnknown only: logged once per pipeline pair (NotePoolPixelUnknown)
};

// Shader classes first, then draw state, then the pixel shader.
inline PoolDrawGate GatePoolDraw(const DrawRecord& draw, bool check_index_count) {
  PoolDrawGate gate;
  const contract::ShaderTraits vs_traits = contract::LookupVertexTraits(draw.vs_pipeline);
  gate.vs_class = static_cast<contract::VsClass>(vs_traits.cls);
  // Wind foliage is captured as its rest pose (instance world, no sway) only while alpha_foliage is on.
  const bool alpha_on = g_pool.alpha_foliage.load(std::memory_order_relaxed);
  const bool wind_admit = alpha_on && g_pool.alpha_wind_opaque.load(std::memory_order_relaxed);
  if (gate.vs_class != contract::VsClass::Rigid && (gate.vs_class != contract::VsClass::Wind || !alpha_on)) {
    gate.skip = PoolSkip::NotRigid;
    return gate;
  }
  gate.state = CheckPoolDrawState(draw, check_index_count);
  if (gate.state != PoolDrawState::Ok) {
    gate.skip = PoolSkip::DrawState;
    return gate;
  }
  const contract::ShaderTraits ps_traits = contract::LookupPixelTraits(draw.ps_pipeline);
  const auto ps_class = static_cast<contract::PsClass>(ps_traits.cls);
  // The material is read only for a pixel shader the classifier gave the material layout (kTraitAlphaMaterial).
  const bool alpha_class = ps_class == contract::PsClass::AlphaTested;
  const bool alpha = alpha_class && alpha_on && (ps_traits.flags & contract::kTraitAlphaMaterial) != 0u;
  gate.alpha_material = alpha;
  if (alpha) gate.alpha_threshold_offset = static_cast<uint32_t>(ps_traits.alpha_offset);
  if (alpha_class && !alpha_on) {
    gate.skip = PoolSkip::AlphaTested;
  } else if (alpha_class && !alpha) {
    gate.skip = PoolSkip::PixelUnknown;
  } else if (!alpha_class && ps_class != contract::PsClass::Opaque) {
    gate.skip = PoolSkip::PixelUnknown;
  } else if (gate.vs_class == contract::VsClass::Wind && wind_admit) {
    gate.wind_rest = true;
  } else if (gate.vs_class == contract::VsClass::Wind && !alpha) {
    gate.skip = PoolSkip::WindOpaque;
  }
  if (gate.skip == PoolSkip::PixelUnknown) {
    gate.unknown_reason = alpha_class ? contract::AlphaMaterialReasonName(static_cast<contract::AlphaMaterialReason>(ps_traits.alpha_reason))
                                      : contract::PsClassName(ps_class);
  }
  if (gate.skip == PoolSkip::None) {
    gate.pass = static_cast<uint8_t>(((vs_traits.flags & contract::kTraitCameraView) != 0u ? kPoolPassCamera : 0u)
                                     | ((vs_traits.flags & contract::kTraitLightView) != 0u ? kPoolPassLight : 0u)
                                     | ((vs_traits.flags & contract::kTraitVisibilityLayout) != 0u ? kPoolPassVisibility : 0u)
                                     | ((ps_traits.flags & contract::kTraitNearFade) != 0u ? kPoolPassNearFadePs : 0u)
                                     | (alpha ? kPoolPassAlpha : 0u) | (gate.wind_rest ? kPoolPassWind : 0u));
  }
  return gate;
}

// Caller holds g_pool.mutex. Logs a PixelUnknown pipeline pair once per session.
inline void NotePoolPixelUnknown(const DrawRecord& draw, const char* reason) {
  if (!g_pool.pixel_unknown_logged.insert({draw.vs_pipeline, draw.ps_pipeline}).second) return;
  pool_log::i("[world-bvh] pixel_unknown: vs=", PoolHashText(draw.vs_hash), " ps=", PoolHashText(draw.ps_hash),
                        " reason=", reason);
}

// The draw's instance source: t15, b1 and the elements available from the
// CPU-mirrored base to the end of t15. D3D11 SV_InstanceID starts at 0
// whatever StartInstanceLocation is (that only offsets per-instance vertex
// streams), so a draw reads [instanceOffset_g, + instance_count).
struct PoolSlice {
  reshade::api::resource instance_buffer = {0u};
  reshade::api::resource instance_cb = {0u};
  int32_t base = 0;
  uint64_t cb_bytes = 0u;
  uint64_t available = 0u;  // elements from base to the end of t15
};

inline PoolSkip ResolvePoolSlice(
    reshade::api::device* device,
    reshade::api::command_list* cmd_list,
    const WorldCommandListData* cl_data,
    PoolSlice* slice) {
  slice->instance_buffer = cl_data->vs_srv[kPoolInstanceSlot];
  slice->instance_cb = cl_data->vs_cb[kPoolInstanceCbSlot];
  if (slice->instance_buffer.handle == 0u) return PoolSkip::NoInstanceSrv;
  if (slice->instance_cb.handle == 0u || !ReadTrackedCbInt(cmd_list, slice->instance_cb, &slice->base)) {
    return PoolSkip::NoCpuBase;
  }
  const auto cb_desc = device->get_resource_desc(slice->instance_cb);
  slice->cb_bytes = cb_desc.type == reshade::api::resource_type::buffer
                        ? (std::min)(cb_desc.buffer.size, kPoolCbCopyBytes)
                        : 0u;
  if (slice->cb_bytes < sizeof(int32_t)) return PoolSkip::NoCpuBase;
  const auto buffer_desc = device->get_resource_desc(slice->instance_buffer);
  const uint64_t elements = buffer_desc.type == reshade::api::resource_type::buffer
                                ? buffer_desc.buffer.size / kPoolInstanceStride
                                : 0u;
  if (slice->base < 0 || static_cast<uint64_t>(slice->base) >= elements) return PoolSkip::SliceRange;
  slice->available = elements - static_cast<uint64_t>(slice->base);
  return PoolSkip::None;
}

// Caller holds g_pool.mutex.
inline void CountPoolSkip(PoolFamilyStats& family, PoolSkip skip, PoolDrawState state) {
  g_pool.stats.skips[static_cast<size_t>(skip)] += 1u;
  family.skips[static_cast<size_t>(skip)] += 1u;
  if (skip == PoolSkip::DrawState) {
    g_pool.stats.draw_state[static_cast<size_t>(state)] += 1u;
    family.draw_state[static_cast<size_t>(state)] += 1u;
  }
}

// Caller holds g_pool.mutex. P2b: reserves this present's record of a draw of a flagged mesh and its arena space.
// The caller copies the slice (and args) after the lock, on the immediate list: a deferred list is not copied.
// False when not recorded.
inline bool RecordPoolDynamicDraw(uint64_t mesh_key, const DrawRecord& draw, uint8_t pass, bool indirect, bool deferred,
                                  int32_t base, uint32_t count, uint64_t args_offset, PoolDynamicDraw* out) {
  const auto mesh = g_pool.mesh_by_key.find(mesh_key);
  const auto dynamic_entry = g_pool.dynamic_keys.find(mesh_key);  // diagnostics only (world_pool.json dynamic_candidates)
  const bool has_entry = dynamic_entry != g_pool.dynamic_keys.end();
  if (mesh == g_pool.mesh_by_key.end() || !g_pool.meshes[mesh->second].dynamic) {
    if (has_entry) dynamic_entry->second.refused_unflagged += 1u;
    return false;
  }
  if (!g_pool.live_on.load(std::memory_order_relaxed) || !g_pool.dynamic_per_frame.load(std::memory_order_relaxed)) return false;
  if (deferred) {
    g_pool.stats.dynamic_deferred += 1u;
    if (has_entry) dynamic_entry->second.refused_deferred += 1u;
    return false;
  }
  // With exclude_moving on, AdmitPoolInstance refuses flagged meshes, so an alpha dynamic mesh is in neither the TLAS
  // nor the records in that mode (the same as before P2b); the default follow path is unaffected.
  if (g_pool.meshes[mesh->second].alpha) {
    g_pool.stats.dynamic_alpha_skipped += 1u;  // alpha-tested: not traced as solid (header.z = 0), stays in the TLAS
    if (has_entry) dynamic_entry->second.refused_alpha += 1u;
    return false;
  }
  const auto held_entry = g_pool.held.find(mesh_key);
  const bool held_this_present = held_entry != g_pool.held.end() && held_entry->second.index < g_pool.dynamic_draws.size()
                                 && g_pool.dynamic_draws[held_entry->second.index].arena == held_entry->second.draw.arena;
  const bool hold = has_entry && (pass & kPoolPassCamera) != 0u && dynamic_entry->second.records_from_light == 0u
                    && dynamic_entry->second.max_meters < kPoolTraceSwayMeters && count != 0u;
  uint32_t held_slot = kPoolHeldSlots;
  if (hold && !held_this_present) {
    if (held_entry != g_pool.held.end()) {
      held_slot = held_entry->second.slot;
    } else if (g_pool.held.size() < kPoolHeldSlots) {
      for (uint32_t s = 0u; s < kPoolHeldSlots; ++s) {
        if (!g_pool.held_used.test(s)) {
          held_slot = s;
          break;
        }
      }
    }
  }
  const bool keep = held_slot < kPoolHeldSlots;
  const uint32_t copy_count = keep ? (std::min)(count, kPoolHeldElements) : count;
  const uint64_t slice_bytes = static_cast<uint64_t>(copy_count) * kPoolInstanceStride;
  const uint64_t args_bytes = indirect ? kPoolIndirectArgsBytes : 0u;
  const uint64_t arena_need = keep ? 0u : slice_bytes + args_bytes;
  if (g_pool.dynamic_arena.handle == 0u || g_pool.dynamic_draws.size() >= kPoolMaxDynamicDraws
      || g_pool.dynamic_arena_used + arena_need > kPoolDynamicArenaBytes - kPoolHeldArenaBytes
      || g_pool.dynamic_out_used + copy_count > kPoolDynamicInstances) {
    g_pool.stats.dynamic_refused += 1u;
    if (has_entry) dynamic_entry->second.refused_cap += 1u;
    return false;
  }
  if (has_entry) {
    PoolDynamicMesh& entry = dynamic_entry->second;
    if ((pass & kPoolPassCamera) != 0u) {
      entry.records_from_camera += 1u;
      entry.last_camera_record_frame = g_state.frame.load();
    } else if ((pass & kPoolPassLight) != 0u) {
      entry.records_from_light += 1u;
      entry.last_light_record_frame = g_state.frame.load();
    }
  }
  PoolDynamicDraw record;
  record.mesh_key = mesh_key;
  record.vs_hash = draw.vs_hash;
  record.pass = pass;
  record.indirect = indirect;
  record.base = base;
  record.count = copy_count;
  record.args_offset = args_offset;
  if (keep) {
    record.arena = (kPoolDynamicArenaBytes - kPoolHeldArenaBytes) + held_slot * kPoolHeldSlotBytes;
    record.args = record.arena + kPoolHeldElements * kPoolInstanceStride;
  } else {
    record.arena = g_pool.dynamic_arena_used;
    record.args = g_pool.dynamic_arena_used + slice_bytes;
  }
  record.out = g_pool.dynamic_out_used;
  record.buffer = g_pool.dynamic_arena;
  g_pool.dynamic_arena_used += arena_need;
  g_pool.dynamic_out_used += copy_count;
  g_pool.dynamic_draws.push_back(record);
  if (keep) {
    g_pool.held[mesh_key] = PoolHeldDraw{record, held_slot, g_pool.dynamic_draws.size() - 1u};
    g_pool.held_used.set(held_slot);
  }
  g_pool.stats.dynamic_copied += 1u;
  *out = record;
  return true;
}

// Caller holds g_pool.mutex. Normal copies apply the per-identity cooldown; all
// kinds respect the slot; Follow is also limited to its share of the slot. On
// None, `*out_schedule` is the identity to stamp after copying.
inline PoolSkip ReservePoolCopy(
    reshade::api::device* device,
    uint64_t schedule_key,
    uint32_t frame,
    uint64_t bytes,
    PoolSchedule** out_schedule,
    PoolCopyKind kind) {
  PoolSchedule& schedule = g_pool.schedule[schedule_key];
  const PoolStagingSlot& slot = g_pool.slots[g_pool.write_slot];
  if (kind == PoolCopyKind::Normal && schedule.next_frame != 0u && schedule.copy_frame != frame && frame < schedule.next_frame) {
    return PoolSkip::Cooldown;
  }
  if (g_pool.staging_device != device || slot.buffer.handle == 0u || slot.resolving) return PoolSkip::NoStaging;
  if (slot.used + bytes > kPoolStagingSlotBytes) return PoolSkip::BudgetFull;
  if (kind == PoolCopyKind::Follow && slot.follow_used + bytes > kPoolStagingSlotBytes / kPoolFollowSlotShare) {
    g_pool.stats.follow_budget_skips += 1u;
    return PoolSkip::BudgetFull;
  }
  *out_schedule = &schedule;
  return PoolSkip::None;
}

// The VB/IB bindings of a draw (and its TEXCOORD0 stream, when it has one): any draw that has them
// bound can serve the mesh copies of every queued mesh drawn from them.
inline uint64_t PoolBufferKey(const DrawRecord& draw, const PoolUvStream& uv) {
  uint64_t key = 1469598103934665603ull;
  key = PoolMix(key, draw.vb.handle);
  key = PoolMix(key, draw.vb_offset);
  key = PoolMix(key, draw.vb_stride);
  key = PoolMix(key, draw.ib.handle);
  key = PoolMix(key, draw.ib_offset);
  key = PoolMix(key, draw.index_size);
  if (uv.buffer.handle == 0u) return key;
  key = PoolMix(key, uv.buffer.handle);
  key = PoolMix(key, uv.offset);
  key = PoolMix(key, uv.stride);
  return PoolMix(key, uv.element_offset);
}

// Caller holds g_pool.mutex.
inline void AddPoolMeshWaiting(const PoolMeshRequest& request) {
  g_pool.mesh_waiting[request.buffer_key].push_back(request.mesh_key);
}

// Caller holds g_pool.mutex.
inline void RemovePoolMeshWaiting(uint64_t buffer_key, uint64_t mesh_key) {
  const auto it = g_pool.mesh_waiting.find(buffer_key);
  if (it == g_pool.mesh_waiting.end()) return;
  auto& keys = it->second;
  keys.erase(std::remove(keys.begin(), keys.end(), mesh_key), keys.end());
  if (keys.empty()) g_pool.mesh_waiting.erase(it);
}

// Caller holds g_pool.mutex. Unmaps one draw key from its mesh and drops its pending capture;
// the mesh is retired (with its instances) once no draw key refers to it any more.
inline void UnmapPoolMeshKey(uint64_t mesh_key) {
  const auto request = g_pool.mesh_requests.find(mesh_key);
  if (request != g_pool.mesh_requests.end()) {
    if (!request->second.in_flight) RemovePoolMeshWaiting(request->second.buffer_key, mesh_key);
    g_pool.mesh_requests.erase(request);
  }
  const auto refresh = g_pool.uv_refresh_requests.find(mesh_key);
  if (refresh != g_pool.uv_refresh_requests.end()) {
    if (!refresh->second.in_flight) RemovePoolMeshWaiting(refresh->second.buffer_key, mesh_key);
    g_pool.uv_refresh_requests.erase(refresh);
  }
  const auto it = g_pool.mesh_by_key.find(mesh_key);
  if (it == g_pool.mesh_by_key.end()) return;
  WorldMesh& mesh = g_pool.meshes[it->second];
  if (mesh.live_keys != 0u) mesh.live_keys -= 1u;
  if (mesh.live_keys == 0u) g_pool.retire_pending = true;
  g_pool.mesh_by_key.erase(it);
}

// Caller holds g_pool.mutex. Captures a draw key again: its mesh is unmapped and the key is
// queued on its next draw. Keeps the key's alpha material, observations and resource keys.
inline void RequeuePoolMeshKey(uint64_t mesh_key) {
  g_pool.mesh_queued.erase(mesh_key);
  g_pool.failed_meshes.erase(mesh_key);
  g_pool.mesh_retry.erase(mesh_key);
  g_pool.alpha_source_done.erase(mesh_key);  // the new capture takes its own source copy
  g_pool.albedo_retry_at.erase(mesh_key);
  UnmapPoolMeshKey(mesh_key);
}

// Caller holds g_pool.mutex. Records a mesh failure; the key stays queued
// (not retried) until its buffers are released.
inline void RecordPoolMeshFailure(const PoolMeshRequest& request, const char* reason) {
  PoolMeshFailure& failure = g_pool.failed_meshes[request.mesh_key];
  failure.reason = reason;
  failure.vs_hash = request.vs_hash;
  failure.frame = g_state.frame.load();
  failure.captures = request.captures;
  failure.index_count = request.draw.index_count;
  failure.first_index = request.draw.first_index;
  failure.base_vertex = request.draw.vertex_offset;
  failure.vertex_stride = request.draw.vb_stride;
  failure.min_vertex = request.min_vertex;
  failure.max_vertex = request.max_vertex;
  failure.vb_size = request.draw.vb_size;
  failure.ib_size = request.draw.ib_size;
  failure.from_indirect = request.from_indirect;
  failure.pos_offset = request.pos_offset;
  failure.vb_usage = request.draw.vb_usage;
  failure.vb_flags = request.draw.vb_flags;
  failure.ib_usage = request.draw.ib_usage;
  failure.ib_flags = request.draw.ib_flags;
  failure.written = request.written;
  failure.staging = request.staging;
  failure.logged = false;
  failure.history = request.records;
  failure.phase = request.phase;
  failure.index_size = request.draw.index_size;
  failure.instance_count = request.draw.instance_count;
  failure.vb_handle = request.draw.vb.handle;
  failure.ib_handle = request.draw.ib.handle;
  failure.vb_offset = request.draw.vb_offset;
  failure.ib_offset = request.draw.ib_offset;
  failure.buffer_key = request.buffer_key;
  failure.raw_index_min = request.raw_index_min;
  failure.raw_index_max = request.raw_index_max;
  std::memcpy(failure.first_raw, request.first_raw, sizeof(failure.first_raw));
  failure.raw_hash = request.phase != PoolMeshPhase::Indices ? request.vertices_raw_hash : request.indices_raw_hash;
  g_pool.stats.mesh_failures += 1u;
  g_pool.stats.last_mesh_error = reason;
}

// Caller holds g_pool.mutex, and has already taken the key out of
// mesh_waiting (or it is in flight).
inline void FailPoolMesh(std::unordered_map<uint64_t, PoolMeshRequest>::iterator request, const char* reason) {
  RecordPoolMeshFailure(request->second, reason);
  g_pool.mesh_requests.erase(request);
}

// The input layout a draw's vertex input was created with. False when not seen.
inline bool FindPoolInputLayout(const DrawRecord& draw, renodx::utils::scene::InputLayoutInfo* out) {
  namespace scene = renodx::utils::scene;
  if (scene::shared.data == nullptr || draw.input_layout.handle == 0u) return false;
  bool found = false;
  scene::shared.data->input_layouts.if_contains(draw.input_layout.handle, [&](const auto& pair) {
    *out = pair.second;
    found = true;
  });
  return found;
}

// UV layout of a draw key's vertex input: the first TEXCOORD0 in any slot (semantic case-insensitive,
// as BuildMeshLayout). The verdict says why a mesh cannot take its UVs from this layout.
// The first TEXCOORD0 in any slot (semantic case-insensitive, as BuildMeshLayout), or null.
inline const renodx::utils::scene::InputElementCopy* FindPoolTexcoord0(const renodx::utils::scene::InputLayoutInfo& info) {
  for (const auto& element : info.elements) {
    std::string semantic = element.semantic.c_str();
    for (auto& c : semantic) c = static_cast<char>(::toupper(static_cast<unsigned char>(c)));
    if (semantic == "TEXCOORD" && element.semantic_index == 0u) return &element;
  }
  return nullptr;
}

// Byte size of a NORMAL0 format the pool decodes (A61 P3), 0 for any other.
inline uint32_t PoolNormalFormatBytes(reshade::api::format format) {
  switch (format) {
    case reshade::api::format::r32g32b32_float:    return 12u;
    case reshade::api::format::r32g32b32a32_float: return 16u;
    case reshade::api::format::r16g16b16a16_float: return 8u;
    case reshade::api::format::r16g16b16a16_snorm: return 8u;
    case reshade::api::format::r8g8b8a8_snorm:     return 4u;
    case reshade::api::format::r16g16b16a16_unorm: return 8u;  // unorm: decoded as 2v - 1
    case reshade::api::format::r8g8b8a8_unorm:     return 4u;
    case reshade::api::format::r10g10b10a2_unorm:  return 4u;
    default:                                       return 0u;
  }
}

// NORMAL0 verdict of an input layout for a slot-0 stride; `element` (optional) receives the NORMAL0 element.
inline PoolNormalVerdict ClassifyPoolNormal0(const renodx::utils::scene::InputLayoutInfo& info, uint32_t stride,
                                             const renodx::utils::scene::InputElementCopy** element) {
  for (const auto& candidate : info.elements) {
    std::string semantic = candidate.semantic.c_str();
    for (auto& c : semantic) c = static_cast<char>(::toupper(static_cast<unsigned char>(c)));
    if (semantic != "NORMAL" || candidate.semantic_index != 0u) continue;
    if (element != nullptr) *element = &candidate;
    if (candidate.buffer_binding != 0u) return PoolNormalVerdict::OtherSlot;
    const uint32_t bytes = PoolNormalFormatBytes(candidate.format);
    if (bytes == 0u) return PoolNormalVerdict::UnsupportedFormat;
    if (uint64_t{candidate.offset} + bytes > stride) return PoolNormalVerdict::BeyondStride;
    return PoolNormalVerdict::Ok;
  }
  return PoolNormalVerdict::NoNormal;
}

inline void ClassifyPoolUvLayout(const renodx::utils::scene::InputLayoutInfo& info, uint32_t stride, PoolAlphaLayout* out) {
  namespace scene = renodx::utils::scene;
  out->valid = true;
  out->vertex_stride = stride;
  out->element_total = static_cast<uint32_t>(info.elements.size());
  for (size_t i = 0; i < info.elements.size(); ++i) {
    const scene::InputElementCopy& element = info.elements[i];
    if (i < kPoolLayoutElementsMax) {
      PoolLayoutElement& dst = out->elements[i];
      std::snprintf(dst.semantic, sizeof(dst.semantic), "%s", element.semantic.c_str());
      dst.index = element.semantic_index;
      dst.slot = element.buffer_binding;
      dst.offset = element.offset;
      dst.format = static_cast<uint32_t>(element.format);
    }
  }
  const scene::InputElementCopy* uv = FindPoolTexcoord0(info);
  out->uv_exists = uv != nullptr;
  out->normal_verdict = ClassifyPoolNormal0(info, stride, nullptr);
  if (uv == nullptr) {
    out->verdict = PoolUvVerdict::NoTexcoord;
    return;
  }
  out->uv_slot = uv->buffer_binding;
  out->uv_offset = uv->offset;
  out->uv_format = static_cast<uint32_t>(uv->format);
  const scene::FormatInfo* uv_info = scene::FindFormatInfo(uv->format);
  if (uv->buffer_binding != 0u) {
    out->verdict = PoolUvVerdict::TexcoordOtherSlot;
  } else if (uv_info == nullptr) {
    out->verdict = PoolUvVerdict::TexcoordUnsupportedFormat;
  } else if (static_cast<uint64_t>(uv->offset) + uv_info->byte_size > stride) {
    out->verdict = PoolUvVerdict::TexcoordBeyondStride;
  } else {
    out->verdict = PoolUvVerdict::Ok;
  }
}

// A61 P3: a unit normal oct-encoded as snorm16x2 (x in the low half, y in the high half); world_gc_decode and
// PtDecodeOctNormal (world_pt_bridge.hlsli) mirror it. A zero or non-finite normal packs to 0.
inline uint32_t PackOctNormal(const float normal[3]) {
  const float sum = std::abs(normal[0]) + std::abs(normal[1]) + std::abs(normal[2]);
  if (!(sum > 1e-20f) || !std::isfinite(sum)) return 0u;
  float x = normal[0] / sum;
  float y = normal[1] / sum;
  if (normal[2] < 0.f) {
    const float folded_x = (1.f - std::abs(y)) * (x >= 0.f ? 1.f : -1.f);
    y = (1.f - std::abs(x)) * (y >= 0.f ? 1.f : -1.f);
    x = folded_x;
  }
  const auto quantize = [](float value) {
    return static_cast<uint32_t>(static_cast<int32_t>(std::nearbyint((std::clamp)(value, -1.f, 1.f) * 32767.f))) & 0xFFFFu;
  };
  return quantize(x) | (quantize(y) << 16u);
}

// A62 M2: where a draw's NORMAL0 is read from: stream 0, or the TEXCOORD0 stream `uv` when NORMAL0 shares its slot
// (the uv copy is reused). normal_offset -1 when neither holds a decodable NORMAL0. Returns the layout verdict.
inline PoolNormalVerdict ResolvePoolNormalStream(const DrawRecord& draw, const PoolUvStream& uv, int32_t* normal_offset,
                                                 reshade::api::format* normal_format, bool* in_uv_stream) {
  *normal_offset = -1;
  *normal_format = reshade::api::format::unknown;
  *in_uv_stream = false;
  renodx::utils::scene::InputLayoutInfo layout_info;
  if (!FindPoolInputLayout(draw, &layout_info)) return PoolNormalVerdict::NotEvaluated;
  const renodx::utils::scene::InputElementCopy* element = nullptr;
  const PoolNormalVerdict verdict = ClassifyPoolNormal0(layout_info, draw.vb_stride, &element);
  if (verdict == PoolNormalVerdict::Ok) {
    *normal_offset = static_cast<int32_t>(element->offset);
    *normal_format = element->format;
  } else if (verdict == PoolNormalVerdict::OtherSlot && uv.buffer.handle != 0u && element->buffer_binding == uv.slot) {
    const uint32_t bytes = PoolNormalFormatBytes(element->format);
    if (bytes == 0u) return PoolNormalVerdict::UnsupportedFormat;
    if (uint64_t{element->offset} + bytes > uv.stride) return PoolNormalVerdict::BeyondStride;
    *normal_offset = static_cast<int32_t>(element->offset);
    *normal_format = element->format;
    *in_uv_stream = true;
    return PoolNormalVerdict::Ok;
  }
  return verdict;
}

// Position layout of a draw's vertex stream 0, from its input layout (NORMAL0: ResolvePoolNormalStream). Returns
// nullptr when usable, else why not.
inline const char* ResolvePoolMeshLayout(
    const DrawRecord& draw, int32_t* pos_offset, reshade::api::format* pos_format, int32_t* uv_offset, reshade::api::format* uv_format) {
  namespace scene = renodx::utils::scene;
  if (draw.method != 1u || !draw.has_index_buffer || draw.vb.handle == 0u || draw.ib.handle == 0u) {
    return "not an indexed draw";
  }
  if (draw.index_size != 2u && draw.index_size != 4u) return "unsupported index size";
  if (draw.index_count < 3u || (draw.index_count % 3u) != 0u) return "index count is not a triangle list";
  if (draw.vb_stride == 0u) return "vertex stride is zero";
  scene::InputLayoutInfo layout_info;
  if (!FindPoolInputLayout(draw, &layout_info)) return "no input layout";
  scene::MeshLayout layout;
  if (!scene::BuildMeshLayout(layout_info, draw.vb_stride, draw.index_size, &layout)) return "input layout not decodable";
  if (layout.topology != reshade::api::primitive_topology::undefined
      && layout.topology != reshade::api::primitive_topology::triangle_list) {
    return "not a triangle list";
  }
  const scene::FormatInfo* info = scene::FindFormatInfo(layout.pos_format);
  if (info == nullptr) return "unsupported position format";
  if (layout.pos_off < 0 || static_cast<uint64_t>(layout.pos_off) + info->byte_size > draw.vb_stride) {
    return "position outside the vertex";
  }
  *pos_offset = layout.pos_off;
  *pos_format = layout.pos_format;
  // A UV the vertex does not fully hold is left out (its meshes are not alpha-testable).
  const scene::FormatInfo* uv_info = layout.uv_off >= 0 ? scene::FindFormatInfo(layout.uv_format) : nullptr;
  *uv_offset = -1;
  *uv_format = reshade::api::format::unknown;
  if (uv_info != nullptr && static_cast<uint64_t>(layout.uv_off) + uv_info->byte_size <= draw.vb_stride) {
    *uv_offset = layout.uv_off;
    *uv_format = layout.uv_format;
  }
  return nullptr;
}

// The vertex buffer slots bound at a draw (the scene's command-list state). False when that state is not
// available (the slots are not known; an indirect draw's are read at its draw).
inline bool CollectPoolVertexBuffers(reshade::api::command_list* cmd_list, PoolVertexBuffers* out) {
  const auto* scene_cl = renodx::utils::data::Get<renodx::utils::scene::SceneCommandListData>(cmd_list);
  if (scene_cl == nullptr) return false;
  for (uint32_t slot = 0u; slot < scene_cl->vertex_buffers.size() && slot < kPoolVbSlotsMax; ++slot) {
    const auto& binding = scene_cl->vertex_buffers[slot];
    out->slots[out->count++] = {slot, binding.handle.handle, binding.stride, binding.offset};
  }
  return true;
}

// The TEXCOORD0 stream of a draw. Only a slot other than 0 counts: slot 0 is interleaved with the positions
// and decoded there. Empty (no UVs) when the slot, the element or the buffer does not fit. Reads the buffer
// size: call before the pool lock.
inline void ResolvePoolUvStream(reshade::api::device* device, const DrawRecord& draw, const PoolVertexBuffers& vbs,
                                PoolUvStream* out) {
  namespace scene = renodx::utils::scene;
  *out = {};
  scene::InputLayoutInfo layout_info;
  if (!FindPoolInputLayout(draw, &layout_info)) return;
  const scene::InputElementCopy* uv = FindPoolTexcoord0(layout_info);
  if (uv == nullptr || uv->buffer_binding == 0u) return;
  out->slot = uv->buffer_binding;
  const scene::FormatInfo* info = scene::FindFormatInfo(uv->format);
  for (uint32_t i = 0u; i < vbs.count; ++i) {
    const PoolVertexBufferSlot& slot = vbs.slots[i];
    if (slot.slot != uv->buffer_binding) continue;
    if (info == nullptr || slot.handle == 0u || slot.stride == 0u || uv->offset + info->byte_size > slot.stride) return;
    out->buffer = {slot.handle};
    out->offset = slot.offset;
    out->stride = slot.stride;
    out->element_offset = uv->offset;
    out->format = uv->format;
    out->size = device->get_resource_desc(out->buffer).buffer.size;
    return;
  }
}

// Caller holds g_pool.mutex. Queues the mesh a draw shows, once per key until
// its buffers are released.
// Caller holds g_pool.mutex. Maps a VB/IB handle to a draw key once (a key
// queued again after it expired is already mapped).
inline uint32_t PoolBloomBit(uint64_t handle) {
  return static_cast<uint32_t>(((handle >> 4u) * 0x9E3779B97F4A7C15ull) >> 48u);  // 16 bits
}

inline bool PoolBloomTest(uint64_t handle) {
  const uint32_t bit = PoolBloomBit(handle);
  return (g_pool.tracked_bloom[bit >> 6u].load(std::memory_order_relaxed) & (1ull << (bit & 63u))) != 0u;
}

inline void AddPoolResourceKey(uint64_t handle, uint64_t mesh_key) {
  const uint32_t bit = PoolBloomBit(handle);
  g_pool.tracked_bloom[bit >> 6u].fetch_or(1ull << (bit & 63u), std::memory_order_relaxed);
  auto& keys = g_pool.keys_by_resource[handle];
  if (std::find(keys.begin(), keys.end(), mesh_key) == keys.end()) keys.push_back(mesh_key);
}

// Caller holds g_pool.mutex. True when the pool tracks this key's VB, IB and UV stream, so their writes and destroys reach the
// GPU cache (InvalidateGpuCaptureKeys).
inline bool PoolKeyBuffersTracked(const DrawRecord& draw, const PoolUvStream& uv, uint64_t mesh_key) {
  const auto tracks = [&](uint64_t handle) {
    const auto it = g_pool.keys_by_resource.find(handle);
    return it != g_pool.keys_by_resource.end() && std::find(it->second.begin(), it->second.end(), mesh_key) != it->second.end();
  };
  return tracks(draw.vb.handle) && (draw.ib.handle == draw.vb.handle || tracks(draw.ib.handle))
         && (uv.buffer.handle == 0u || uv.buffer.handle == draw.vb.handle || uv.buffer.handle == draw.ib.handle
             || tracks(uv.buffer.handle));
}

inline void QueuePoolMesh(uint64_t mesh_key, uint32_t vs_hash, const DrawRecord& draw, bool from_indirect,
                          const PoolUvStream& uv, bool atlas_only = false) {
  const auto alpha_key = g_pool.alpha_keys.find(mesh_key);
  if (alpha_key != g_pool.alpha_keys.end() && !alpha_key->second.layout.valid) {
    renodx::utils::scene::InputLayoutInfo layout_info;
    if (FindPoolInputLayout(draw, &layout_info)) ClassifyPoolUvLayout(layout_info, draw.vb_stride, &alpha_key->second.layout);
  }
  const auto retry = g_pool.mesh_retry.find(mesh_key);
  if (retry != g_pool.mesh_retry.end() && g_state.frame.load() < retry->second.next_frame) return;
  if (!g_pool.mesh_queued.insert(mesh_key).second) {
    // Seen again: a waiting mesh is still drawn, so it does not expire.
    const auto request = g_pool.mesh_requests.find(mesh_key);
    if (request != g_pool.mesh_requests.end()) {
      request->second.last_frame = g_state.frame.load();
      if (request->second.uv.buffer.handle != uv.buffer.handle) g_pool.stats.alpha_uv_stream_mismatch += 1u;
    }
    return;
  }
  if (g_pool.mesh_by_key.count(mesh_key) != 0u || g_pool.failed_meshes.count(mesh_key) != 0u) return;
  AddPoolResourceKey(draw.vb.handle, mesh_key);
  if (draw.ib.handle != draw.vb.handle) AddPoolResourceKey(draw.ib.handle, mesh_key);
  if (uv.buffer.handle != 0u && uv.buffer.handle != draw.vb.handle && uv.buffer.handle != draw.ib.handle) {
    AddPoolResourceKey(uv.buffer.handle, mesh_key);  // destroying the UV buffer drops the request
  }

  PoolMeshRequest request;
  request.mesh_key = mesh_key;
  request.vs_hash = vs_hash;
  request.last_frame = g_state.frame.load();
  request.queued_frame = g_state.frame.load();
  request.draw = draw;
  request.from_indirect = from_indirect;
  const char* error = ResolvePoolMeshLayout(draw, &request.pos_offset, &request.pos_format, &request.uv_offset, &request.uv_format);
  if (error != nullptr) {
    RecordPoolMeshFailure(request, error);
    return;
  }
  const PoolNormalVerdict normal_verdict = ResolvePoolNormalStream(draw, uv, &request.normal_offset, &request.normal_format,
                                                                   &request.normal_in_uv_stream);
  g_pool.stats.normal_verdicts[static_cast<size_t>(normal_verdict)] += 1u;
  request.serial = g_pool.next_mesh_serial++;
  request.uv = uv;
  request.atlas_only = atlas_only;
  request.buffer_key = PoolBufferKey(draw, uv);
  AddPoolMeshWaiting(request);
  g_pool.mesh_requests.emplace(mesh_key, std::move(request));
}

// Caller holds g_pool.mutex. A camera-pass draw can re-read the UVs (atlas draws, `refresh_uvs`) and the NORMAL0
// normals (A62 M2, any camera draw) of a static mesh first captured from a light-pass draw. The request uses the
// normal Indices -> Vertices -> Uvs phases and never maps a new mesh or key; a matching decode only fills the
// existing mesh's missing UVs and normals.
inline void QueuePoolUvRefresh(uint64_t mesh_key, uint32_t vs_hash, const DrawRecord& draw, const PoolUvStream& uv,
                               bool refresh_uvs) {
  if (mesh_key == 0u || g_pool.uv_refresh_requests.count(mesh_key) != 0u) return;
  const auto mesh_it = g_pool.mesh_by_key.find(mesh_key);
  if (mesh_it == g_pool.mesh_by_key.end()) return;
  const WorldMesh& mesh = g_pool.meshes[mesh_it->second];
  const bool wants_uvs = refresh_uvs && mesh.uvs.empty();
  if (mesh.alpha || mesh.dynamic || (!wants_uvs && !mesh.normals.empty())) return;
  int32_t pos_offset = 0;
  int32_t uv_offset = -1;
  reshade::api::format pos_format = reshade::api::format::unknown;
  reshade::api::format uv_format = reshade::api::format::unknown;
  int32_t normal_offset = -1;
  reshade::api::format normal_format = reshade::api::format::unknown;
  bool normal_in_uv_stream = false;
  const char* refusal = ResolvePoolMeshLayout(draw, &pos_offset, &pos_format, &uv_offset, &uv_format);
  PoolNormalVerdict normal_verdict = PoolNormalVerdict::NotEvaluated;
  if (refusal == nullptr) {
    normal_verdict = ResolvePoolNormalStream(draw, uv, &normal_offset, &normal_format, &normal_in_uv_stream);
    const bool uvs_available = wants_uvs && (uv_offset >= 0 || uv.buffer.handle != 0u);
    const bool normals_available = mesh.normals.empty() && normal_offset >= 0;
    if (!uvs_available && !normals_available) {
      // Only a draw that could have filled UVs is a refusal worth listing; a normal-less camera draw just has nothing to add.
      if (!wants_uvs) return;
      refusal = "no TEXCOORD0 in stream 0 and no TEXCOORD0 stream";
    }
  }
  if (refusal != nullptr) {
    if (g_pool.uv_refresh_refused.size() < kPoolDumpMaxNoMeshKeys && g_pool.uv_refresh_refused.count(mesh_key) == 0u) {
      PoolUvRefusal& row = g_pool.uv_refresh_refused[mesh_key];
      row.mesh_id = static_cast<uint32_t>(mesh_it->second);
      row.vs_hash = vs_hash;
      row.vb_stride = draw.vb_stride;
      row.reason = refusal;
      renodx::utils::scene::InputLayoutInfo layout_info;
      if (FindPoolInputLayout(draw, &layout_info)) {
        ClassifyPoolUvLayout(layout_info, draw.vb_stride, &row.layout);
      }
    }
    return;
  }
  PoolMeshRequest request;
  request.mesh_key = mesh_key;
  request.vs_hash = vs_hash;
  request.serial = g_pool.next_mesh_serial++;
  request.last_frame = g_state.frame.load();
  request.queued_frame = request.last_frame;
  request.draw = draw;
  request.pos_offset = pos_offset;
  request.pos_format = pos_format;
  request.uv_offset = uv_offset;
  request.uv_format = uv_format;
  request.normal_offset = normal_offset;
  request.normal_format = normal_format;
  request.normal_in_uv_stream = normal_in_uv_stream;
  request.uv = uv;
  request.atlas_only = true;
  request.uv_refresh = true;
  request.refresh_uvs = wants_uvs;
  request.buffer_key = PoolBufferKey(draw, uv);
  AddPoolMeshWaiting(request);
  g_pool.uv_refresh_requests.emplace(mesh_key, std::move(request));
  g_pool.stats.uv_refresh_queued += 1u;
  g_pool.stats.normal_verdicts[static_cast<size_t>(normal_verdict)] += 1u;
}

// One draw-time copy, reserved under g_pool.mutex and recorded after it.
// Trivial on purpose: arrays of it are not cleared, only [0, count) is used.
struct PoolCopyCommand {
  reshade::api::resource source;
  uint64_t source_offset;
  reshade::api::resource dest;
  uint64_t dest_offset;
  uint64_t size;
};

inline void IssuePoolCopies(reshade::api::command_list* cmd_list, const PoolCopyCommand* commands, uint32_t count) {
  for (uint32_t i = 0; i < count; ++i) {
    const PoolCopyCommand& command = commands[i];
    cmd_list->copy_buffer_region(command.source, command.source_offset, command.dest, command.dest_offset, command.size);
  }
}

// Caller holds g_pool.mutex. Reserves copies for meshes waiting on the
// buffers this draw has bound. A bound buffer is alive, so copying from it at
// the draw is safe (the instance copies rely on the same). Draws on a
// deferred context do not serve copies (see the header comment). Writes up
// to `capacity` commands plus the matching copies (for the log); returns how
// many.
inline uint32_t ReservePoolMeshCopies(
    reshade::api::device* device,
    const DrawRecord& draw,
    const PoolUvStream& uv,
    bool indirect_draw,
    bool deferred,
    uint32_t frame,
    PoolCopyCommand* commands,
    PoolMeshCopy* copies,
    uint32_t capacity) {
  if (capacity == 0u || g_pool.mesh_waiting.empty()) return 0u;
  if (!g_pool.capture_meshes.load(std::memory_order_relaxed)) return 0u;
  if (draw.method != 1u || !draw.has_index_buffer || draw.vb.handle == 0u || draw.ib.handle == 0u) return 0u;
  if (draw.vb_size == 0u || draw.ib_size == 0u) return 0u;
  const auto waiting = g_pool.mesh_waiting.find(PoolBufferKey(draw, uv));
  if (waiting == g_pool.mesh_waiting.end()) return 0u;
  if (deferred) {
    g_pool.stats.mesh_deferred_skips += 1u;
    return 0u;
  }
  PoolStagingSlot& slot = g_pool.slots[g_pool.write_slot];
  if (g_pool.staging_device != device || slot.mesh_buffer.handle == 0u || slot.resolving) return 0u;

  std::vector<uint64_t>& keys = waiting->second;
  uint32_t count = 0u;
  size_t index = 0u;
  while (index < keys.size() && count < capacity && slot.mesh_copies.size() < kPoolMeshCopiesPerFrame) {
    const uint64_t key = keys[index];
    const auto [requests, found] = FindPoolMeshRequest(key);
    if (found == nullptr || found->in_flight) {
      keys.erase(keys.begin() + static_cast<std::ptrdiff_t>(index));
      continue;
    }
    PoolMeshRequest& request = *found;
    const DrawRecord& queued = request.draw;
    const bool indices = request.phase == PoolMeshPhase::Indices;
    const bool uvs = request.phase == PoolMeshPhase::Uvs;
    if (uvs && uv.buffer.handle == 0u) {  // no stream for this draw: never copy from a null source
      keys.erase(keys.begin() + static_cast<std::ptrdiff_t>(index));
      continue;
    }
    const reshade::api::resource source = indices ? draw.ib : uvs ? uv.buffer : draw.vb;
    const uint64_t buffer_size = indices ? draw.ib_size : uvs ? uv.size : draw.vb_size;
    // The UV stream is read over the same vertex range, at its own offset and stride.
    const uint64_t vertex_base = uvs ? request.uv.offset : queued.vb_offset;
    const uint64_t vertex_stride = uvs ? request.uv.stride : queued.vb_stride;
    const uint64_t begin =
        indices ? queued.ib_offset + static_cast<uint64_t>(queued.first_index) * queued.index_size
                : vertex_base + static_cast<uint64_t>(request.min_vertex) * vertex_stride;
    const uint64_t end =
        indices ? begin + static_cast<uint64_t>(queued.index_count) * queued.index_size
                : vertex_base + (static_cast<uint64_t>(request.max_vertex) + 1u) * vertex_stride;
    const uint64_t aligned_begin = begin & ~uint64_t{3};
    const uint64_t aligned_end = (std::min)((end + 3u) & ~uint64_t{3}, buffer_size);
    const char* error = nullptr;
    if (end <= begin || end > buffer_size) {
      error = indices ? "index range outside the index buffer"
              : uvs   ? "uv range outside the uv buffer"
                      : "vertex range outside the vertex buffer";
    } else if (aligned_end - aligned_begin > kPoolMeshSlotBytes) {
      error = indices ? "index range larger than the mesh staging"
              : uvs   ? "uv range larger than the mesh staging"
                      : "vertex range larger than the mesh staging";
    }
    if (error != nullptr) {
      keys.erase(keys.begin() + static_cast<std::ptrdiff_t>(index));
      if (request.uv_refresh) {
        g_pool.stats.uv_refresh_mismatch += 1u;
        g_pool.stats.uv_refresh_mismatch_range += 1u;
        requests->erase(key);
      } else {
        FailPoolMesh(requests->find(key), error);
      }
      continue;
    }
    // A tiny whole-buffer vertex or uv copy lands at staging offset 0 whatever offset it is given (owner dumps), so it is staged there.
    const bool lane = !indices && aligned_begin == 0u && aligned_end == buffer_size
                      && aligned_end - aligned_begin <= kPoolMeshLaneBytes && (aligned_end - aligned_begin) % 4u == 0u;
    if (lane && slot.mesh_lane != 0u) {
      g_pool.stats.mesh_lane_busy += 1u;
      ++index;
      continue;
    }
    const uint64_t offset = lane ? 0u : (std::max)((slot.mesh_used + 15u) & ~uint64_t{15}, kPoolMeshGuardBytes);
    if (offset + (aligned_end - aligned_begin) > kPoolMeshSlotBytes) {
      g_pool.stats.mesh_budget_full += 1u;
      break;
    }
    PoolMeshCopy copy;
    copy.mesh_key = request.mesh_key;
    copy.serial = request.serial;
    copy.phase = request.phase;
    copy.staging_offset = offset;
    copy.skip = begin - aligned_begin;
    copy.size = end - begin;
    copy.copied = aligned_end - aligned_begin;
    copy.source = source.handle;
    copy.source_offset = aligned_begin;
    copy.source_size = buffer_size;
    if (lane) {
      slot.mesh_lane = copy.copied;
      slot.mesh_used = (std::max)(slot.mesh_used, kPoolMeshGuardBytes);  // the resolve maps and scans the whole guard
      g_pool.stats.mesh_lane_copies += 1u;
    } else {
      slot.mesh_used = offset + copy.copied;
    }
    slot.mesh_copies.push_back(copy);
    commands[count] = {source, aligned_begin, slot.mesh_buffer, offset, copy.copied};
    copies[count] = copy;
    ++count;
    request.in_flight = true;
    request.last_frame = frame;
    if (indices) {
      g_pool.stats.mesh_index_copies += 1u;
      request.indices_served_indirect = indirect_draw;
      request.indices_source_offset = begin;
      request.indices_frame = frame;
    } else if (!uvs) {
      g_pool.stats.mesh_vertex_copies += 1u;
      request.vertices_served_indirect = indirect_draw;
      request.vertices_source_offset = begin;
      request.vertices_frame = frame;
    }
    g_pool.stats.mesh_copy_bytes += copy.copied;
    keys.erase(keys.begin() + static_cast<std::ptrdiff_t>(index));
  }
  if (keys.empty()) g_pool.mesh_waiting.erase(waiting);
  return count;
}

inline void LogPoolMeshCopies(const PoolMeshCopy* copies, uint32_t count, uint32_t frame) {
  if (count == 0u || !g_pool.log_captures.load(std::memory_order_relaxed)) return;
  namespace log_utils = renodx::utils::log;
  for (uint32_t i = 0; i < count; ++i) {
    const PoolMeshCopy& copy = copies[i];
    log_utils::i("falcom_world::pool: mesh ", log_utils::AsHex(copy.mesh_key), " ", PoolMeshPhaseName(copy.phase),
                 " copy issued: frame ", frame, " | source ", log_utils::AsPtr(copy.source), " offset ",
                 copy.source_offset, " bytes ", copy.copied);
  }
}

// True for a command list other than the immediate one (a deferred context).
// Unknown until the first present has recorded the immediate list.
inline bool IsPoolDeferredList(const reshade::api::command_list* cmd_list) {
  const uint64_t immediate = g_pool.immediate_cmd_list.load(std::memory_order_relaxed);
  return immediate != 0u && reinterpret_cast<uint64_t>(cmd_list) != immediate;
}

// Caller holds g_pool.mutex. Removes the texture -> source link of source `id` (a no-op when the handle already
// names another copy).
inline void UnlinkPoolAlphaTexture(uint64_t id, const PoolAlphaSource& source) {
  const auto link = g_pool.alpha_source_by_texture.find(source.texture);
  if (link != g_pool.alpha_source_by_texture.end() && link->second == id) g_pool.alpha_source_by_texture.erase(link);
}

// Caller holds g_pool.mutex. Releases the atlas-only share of a source copy; alpha copies keep their own budget.
inline void ReleasePoolAlbedoBudget(const PoolAlphaSource& source) {
  if (!source.albedo_only) return;
  if (g_pool.albedo_live_sources != 0u) g_pool.albedo_live_sources -= 1u;
  g_pool.albedo_source_bytes -= (std::min)(g_pool.albedo_source_bytes, source.bytes);
}

// Caller holds g_pool.mutex. The indirect source switch OFF, once per switch (re-armed by switching on): detaches the
// indirect keys from their copies, drops the holds, and moves the copies left without a key to the dead list (freed at
// the next present, outside the lock). Nothing here touches the device.
inline void ApplyPoolIndirectAlphaSwitch() {
  if (g_pool.alpha_indirect_source.load(std::memory_order_relaxed)) {
    g_pool.alpha_indirect_off_applied = false;
    return;
  }
  if (g_pool.alpha_indirect_off_applied) return;
  g_pool.alpha_indirect_off_applied = true;
  for (const uint64_t key : g_pool.alpha_indirect_keys) {
    const auto key_source = g_pool.alpha_key_source.find(key);
    if (key_source == g_pool.alpha_key_source.end()) continue;
    const auto source = g_pool.alpha_sources.find(key_source->second);
    if (source != g_pool.alpha_sources.end()) source->second.keys.erase(key);
    g_pool.alpha_key_source.erase(key_source);
  }
  g_pool.alpha_indirect_keys.clear();
  for (auto it = g_pool.alpha_sources.begin(); it != g_pool.alpha_sources.end();) {
    it->second.hold_until = 0u;
    if (!it->second.keys.empty()) {
      ++it;
      continue;
    }
    if (it->second.proxy.handle != 0u) g_pool.alpha_dead_proxies.push_back(it->second.proxy);
    UnlinkPoolAlphaTexture(it->first, it->second);
    ReleasePoolAlbedoBudget(it->second);
    it = g_pool.alpha_sources.erase(it);
  }
}

// Caller holds g_pool.mutex. Moves every source copy to the dead list (freed at a present).
inline void DrainPoolAlphaSources() {
  for (const auto& source : g_pool.alpha_sources) {
    if (source.second.proxy.handle != 0u) g_pool.alpha_dead_proxies.push_back(source.second.proxy);
  }
  g_pool.alpha_sources.clear();
  g_pool.albedo_live_sources = 0u;
  g_pool.albedo_source_bytes = 0u;
  g_pool.alpha_source_by_texture.clear();
  g_pool.alpha_key_source.clear();
  g_pool.alpha_indirect_keys.clear();
  g_pool.alpha_source_done.clear();
}

// Takes the proxies to destroy: the dead ones and, with `all` (alpha_foliage off, device destroyed), every
// live source copy. The caller destroys them outside the lock.
inline std::vector<reshade::api::resource> TakePoolAlphaProxies(bool all) {
  std::lock_guard<std::mutex> lock(g_pool.mutex);
  if (all) DrainPoolAlphaSources();
  std::vector<reshade::api::resource> proxies;
  proxies.swap(g_pool.alpha_dead_proxies);
  return proxies;
}

// The alpha switches as one mode byte (0 = alpha_foliage off): bit 0 alpha_foliage, bit 1 indirect source, bit 2 wind opaque.
inline uint8_t AlphaMode() {
  if (!g_pool.alpha_foliage.load(std::memory_order_relaxed)) return 0u;
  return static_cast<uint8_t>(1u | (g_pool.alpha_indirect_source.load(std::memory_order_relaxed) ? 2u : 0u)
                              | (g_pool.alpha_wind_opaque.load(std::memory_order_relaxed) ? 4u : 0u));
}

// Caller holds g_pool.mutex. The wind rest-pose switch OFF (AlphaMode bit 2 clear), once per switch, re-armed by switching
// on: retires the instances of the wind rest-pose keys. The keys stay in wind_keys, so AdmitPoolInstance keeps refusing them
// while off (also a copy recorded while on and resolved after the switch); InvalidatePoolMeshKey and ResetWorldPool forget them.
inline void ApplyPoolWindSwitch() {
  if ((AlphaMode() & 4u) != 0u) {
    g_pool.wind_off_applied = false;
    return;
  }
  if (g_pool.wind_off_applied) return;
  g_pool.wind_off_applied = true;
  for (const uint64_t key : g_pool.wind_keys) {
    const auto mesh_it = g_pool.mesh_by_key.find(key);
    if (mesh_it != g_pool.mesh_by_key.end()) RetirePoolMeshAlpha(mesh_it->second);
  }
}

// Caller holds g_pool.mutex. Bytes of the live source copies (the byte cap, the dump and the panel).
inline uint64_t PoolAlphaProxyBytes() {
  uint64_t bytes = 0u;
  for (const auto& source : g_pool.alpha_sources) bytes += source.second.bytes;
  return bytes;
}

// Copies the source texture of an alpha-tested draw (mip 0 of a single-layer, non-multisampled 2D texture) into an
// owned proxy, once per source texture: draw keys that sample the same texture share the copy (PoolAlphaSource::keys).
// Called only for a draw that is queued (skip None), outside g_pool.mutex. The proxy has the format of the view the
// game bound (not the texture's). At most kAlphaCopiesPerFrame copies a frame, kAlphaSourcesMax live and
// kAlphaSourceBytesMax bytes; other sources are refused and counted. No copy while the live BVH is off. Graphics calls
// run outside g_pool.mutex. The texture is registered with its draw keys, so destroying it invalidates them (the proxy
// is freed at the next present). mesh_key 0 is an indirect draw whose args are not read yet: no key is recorded, the
// copy is held for kAlphaOrphanFrames presents, and its id is returned for AttachPoolAlphaSource at resolve. The keyed
// path returns 0. With the material atlas on, static draws use the same copy for their albedo slice; `albedo` selects
// the separate albedo counters. An albedo-only capture of a texture that already has a slice makes no copy: a keyed
// draw maps the key directly, a keyless draw returns the texture through `albedo_texture`.
inline uint64_t CapturePoolAlphaSource(reshade::api::device* device, reshade::api::command_list* cmd_list, uint64_t mesh_key,
                                       uint64_t view, bool immediate, bool albedo = false, uint64_t* albedo_texture = nullptr) {
  const bool keyless = mesh_key == 0u;
  // Atlas-only refusals are retried; alpha refusals stay permanent (alpha_source_done).
  const auto stamp_retry = [&](uint64_t key) {
    if (albedo && !keyless) g_pool.albedo_retry_at[key] = g_state.frame.load() + kAlbedoRetryFrames;
  };
  const uint32_t mip_cap = kBindlessMipCaps[static_cast<size_t>(std::clamp(pt::g_pt_bindless_mip_cap, 0.f, 3.f) + 0.5f)];
  // A59 M4.5a.2: an alpha source whose bindless mirror was deferred (staging budget) retries the mirror, never the
  // proxy. Runs after g_pool.mutex is dropped: g_pool.mutex and g_bindless_albedo.mutex are never nested.
  const bool retry_alpha_mirror = !albedo && pt::g_pt_material_atlas > 0.5f;
  {
    std::unique_lock<std::mutex> lock(g_pool.mutex);
    const bool enabled = g_pool.alpha_foliage.load(std::memory_order_relaxed) || pt::g_pt_material_atlas > 0.5f;
    if (!enabled) g_pool.alpha_capture_logged = false;
    if (!enabled || !g_pool.live_on.load(std::memory_order_relaxed)
        || (!keyless && g_pool.alpha_source_done.count(mesh_key) != 0u)) {
      return 0u;
    }
    if (const auto key_source = g_pool.alpha_key_source.find(mesh_key); !keyless && key_source != g_pool.alpha_key_source.end()) {
      const auto source = g_pool.alpha_sources.find(key_source->second);
      if (!retry_alpha_mirror || !immediate || source == g_pool.alpha_sources.end() || source->second.proxy.handle == 0u) {
        return 0u;
      }
      const uint64_t source_texture = source->second.texture;
      const reshade::api::format source_format = source->second.format;
      lock.unlock();
      // The bound texture must still be the source's: a destroyed texture's source lives until the next present.
      if (device->get_resource_from_view({view}).handle == source_texture && !HasBindlessAlbedoMirrorOrPending(source_texture)) {
        CreateBindlessAlbedoMirror(reinterpret_cast<ID3D11Device*>(device->get_native()),             // NOLINT(performance-no-int-to-ptr)
                                   reinterpret_cast<ID3D11DeviceContext*>(cmd_list->get_native()),     // NOLINT(performance-no-int-to-ptr)
                                   reinterpret_cast<ID3D11Resource*>(source_texture), source_texture,  // NOLINT(performance-no-int-to-ptr)
                                   static_cast<DXGI_FORMAT>(source_format), mip_cap, g_state.frame.load());
      }
      return 0u;
    }
    if (!g_pool.alpha_capture_logged) {
      g_pool.alpha_capture_logged = true;
      pool_log::i("[world-bvh] alpha stage: first source capture since alpha foliage was switched on (draw key ",
                            mesh_key, ")");
    }
  }
  if (!immediate) {
    std::lock_guard<std::mutex> lock(g_pool.mutex);
    g_pool.stats.alpha_source_refused += 1u;
    if (albedo) {
      g_pool.stats.albedo_source_refused += 1u;
      stamp_retry(mesh_key);
    }
    g_pool.stats.alpha_source_refused_deferred += 1u;
    return 0u;
  }
  const reshade::api::resource texture = device->get_resource_from_view({view});
  const reshade::api::resource_desc desc =
      texture.handle != 0u ? device->get_resource_desc(texture) : reshade::api::resource_desc{};
  if (desc.type != reshade::api::resource_type::texture_2d || desc.texture.depth_or_layers != 1u || desc.texture.samples != 1u) {
    std::lock_guard<std::mutex> lock(g_pool.mutex);
    if (!keyless) {
      if (albedo) stamp_retry(mesh_key);
      else g_pool.alpha_source_done.insert(mesh_key);
    }
    g_pool.stats.alpha_source_refused += 1u;
    if (albedo) {
      g_pool.stats.albedo_source_refused += 1u;
      g_pool.stats.albedo_refused_type += 1u;
    }
    g_pool.stats.alpha_source_refused_type += 1u;
    return 0u;
  }
  const reshade::api::format format = device->get_resource_view_desc({view}).format;
  if (format == reshade::api::format::unknown || reshade::api::format_is_typeless(format)) {
    bool first = false;
    {
      std::lock_guard<std::mutex> lock(g_pool.mutex);
      if (!keyless) {
        if (albedo) stamp_retry(mesh_key);
        else g_pool.alpha_source_done.insert(mesh_key);
      }
      g_pool.stats.alpha_source_refused += 1u;
      if (albedo) {
        g_pool.stats.albedo_source_refused += 1u;
        g_pool.stats.albedo_refused_type += 1u;
      }
      g_pool.stats.alpha_source_refused_type += 1u;
      g_pool.stats.alpha_source_refused_format += 1u;
      first = g_pool.alpha_format_logged.insert(texture.handle).second;
    }
    if (first) {
      pool_log::w("[world-bvh] alpha source: bound view format unknown or typeless (texture ", texture.handle,
                            "), draw key not copied");
    }
    return 0u;
  }
  if (albedo && pt::PtBindlessModeActive()) {
    // A55 M3: the legacy atlas is retired. An albedo-only draw makes no proxy copy: its texture gets a bindless mirror
    // and the key maps straight to it (SyncLiveAlbedo, slice kAlbedoNoSlice).
    // A57 M4.5a: a texture whose staged copy waits for its upload is accepted; its key maps once the slot is published.
    const bool mirrored = HasBindlessAlbedoMirrorOrPending(texture.handle)
                          || CreateBindlessAlbedoMirror(reinterpret_cast<ID3D11Device*>(device->get_native()),          // NOLINT(performance-no-int-to-ptr)
                                                        reinterpret_cast<ID3D11DeviceContext*>(cmd_list->get_native()),  // NOLINT(performance-no-int-to-ptr)
                                                        reinterpret_cast<ID3D11Resource*>(texture.handle),               // NOLINT(performance-no-int-to-ptr)
                                                        texture.handle, static_cast<DXGI_FORMAT>(format), mip_cap, g_state.frame.load());
    std::lock_guard<std::mutex> lock(g_pool.mutex);
    if (!mirrored) {
      stamp_retry(mesh_key);
      g_pool.stats.albedo_source_refused += 1u;
      return 0u;
    }
    g_pool.stats.albedo_copies_avoided += 1u;
    if (keyless) {
      if (albedo_texture != nullptr) *albedo_texture = texture.handle;
    } else {
      g_pool.albedo_key_texture[mesh_key] = texture.handle;
    }
    return 0u;
  }
  uint32_t proxy_width = desc.texture.width;
  uint32_t proxy_height = desc.texture.height;
  uint32_t source_mip = 0u;
  if (albedo && desc.texture.levels > 1u) {
    const uint32_t min_width = 2u * AlbedoAtlasPresetOf(pt::g_pt_albedo_atlas_preset).slice_size;  // smallest mip >= 2x slice (A43b)
    for (uint32_t level = 0u; level < desc.texture.levels; ++level) {
      const uint32_t width = (std::max)(1u, desc.texture.width >> level);
      if (width < min_width) break;
      source_mip = level;
      proxy_width = width;
      proxy_height = (std::max)(1u, desc.texture.height >> level);
    }
  }
  const uint64_t bytes = reshade::api::format_slice_pitch(
      format, reshade::api::format_row_pitch(format, proxy_width), proxy_height);
  uint64_t source_id = 0u;
  {
    std::unique_lock<std::mutex> lock(g_pool.mutex);
    if (albedo && g_pool.albedo_sliced_textures.count(texture.handle) != 0u) {
      g_pool.stats.albedo_copies_avoided += 1u;
      if (keyless) {
        if (albedo_texture != nullptr) *albedo_texture = texture.handle;
      } else {
        g_pool.albedo_key_texture[mesh_key] = texture.handle;
      }
      return 0u;
    }
    const auto link = g_pool.alpha_source_by_texture.find(texture.handle);
    if (link != g_pool.alpha_source_by_texture.end()) {  // the texture has its copy: this key shares it
      const auto shared_it = g_pool.alpha_sources.find(link->second);
      if (shared_it == g_pool.alpha_sources.end()) return 0u;
      PoolAlphaSource& shared = shared_it->second;
      // A keyless draw gets no refresh of hold_until: an orphan expires kAlphaOrphanFrames after its copy.
      const uint64_t shared_result = keyless ? link->second : 0u;
      if (!keyless) {
        if (!albedo && shared.albedo_only) {  // an alpha key now shares it: the copy moves back to the alpha budget
          ReleasePoolAlbedoBudget(shared);
          shared.albedo_only = false;
        }
        shared.keys.insert(mesh_key);
        shared.hold_until = 0u;  // a key uses the copy: it is no orphan any more
        g_pool.alpha_key_source[mesh_key] = link->second;
        AddPoolResourceKey(texture.handle, mesh_key);
      }
      if (!retry_alpha_mirror || shared.proxy.handle == 0u) return shared_result;
      lock.unlock();
      if (!HasBindlessAlbedoMirrorOrPending(texture.handle)) {
        CreateBindlessAlbedoMirror(reinterpret_cast<ID3D11Device*>(device->get_native()),             // NOLINT(performance-no-int-to-ptr)
                                   reinterpret_cast<ID3D11DeviceContext*>(cmd_list->get_native()),     // NOLINT(performance-no-int-to-ptr)
                                   reinterpret_cast<ID3D11Resource*>(texture.handle), texture.handle,  // NOLINT(performance-no-int-to-ptr)
                                   static_cast<DXGI_FORMAT>(format), mip_cap, g_state.frame.load());
      }
      return shared_result;
    }
    const uint32_t frame = g_state.frame.load();
    if (g_pool.alpha_copy_frame != frame) {
      g_pool.alpha_copy_frame = frame;
      g_pool.alpha_copies_frame = 0u;
    }
    if (albedo && g_pool.albedo_copy_frame != frame) {
      g_pool.albedo_copy_frame = frame;
      g_pool.alpha_copies_frame_albedo = 0u;
    }
    size_t keyless_sources = 0u;  // keyless copies cap, so they cannot starve the keyed sources
    if (keyless) {
      for (const auto& entry : g_pool.alpha_sources) keyless_sources += entry.second.keys.empty() ? 1u : 0u;
    }
    if (albedo) {
      const bool frame_cap = g_pool.alpha_copies_frame_albedo >= kAlbedoCopiesPerFrame;
      const bool source_cap = g_pool.albedo_live_sources >= kAlbedoSourcesMax;
      if (frame_cap || source_cap) {
        g_pool.stats.alpha_source_refused += 1u;
        g_pool.stats.albedo_source_refused += 1u;
        g_pool.stats.alpha_source_refused_cap += 1u;
        if (frame_cap) g_pool.stats.albedo_refused_frame_cap += 1u;
        if (source_cap) g_pool.stats.albedo_refused_sources_cap += 1u;
        stamp_retry(mesh_key);
        return 0u;
      }
      if (g_pool.albedo_source_bytes + bytes > kAlbedoSourceBytesMax) {
        g_pool.stats.alpha_source_refused += 1u;
        g_pool.stats.albedo_source_refused += 1u;
        g_pool.stats.alpha_source_refused_cap += 1u;
        g_pool.stats.alpha_source_refused_bytes += 1u;
        g_pool.stats.albedo_refused_bytes += 1u;
        stamp_retry(mesh_key);
        return 0u;
      }
    } else {
      if (g_pool.alpha_copies_frame >= kAlphaCopiesPerFrame || g_pool.alpha_sources.size() >= kAlphaSourcesMax
          || keyless_sources >= kAlphaKeylessSourcesMax) {
        g_pool.stats.alpha_source_refused += 1u;
        g_pool.stats.alpha_source_refused_cap += 1u;
        return 0u;
      }
      if (PoolAlphaProxyBytes() + bytes > kAlphaSourceBytesMax) {
        g_pool.stats.alpha_source_refused += 1u;
        g_pool.stats.alpha_source_refused_cap += 1u;
        g_pool.stats.alpha_source_refused_bytes += 1u;
        return 0u;
      }
    }
    if (albedo) g_pool.alpha_copies_frame_albedo += 1u;
    else g_pool.alpha_copies_frame += 1u;
    source_id = g_pool.alpha_next_source++;
    PoolAlphaSource& source = g_pool.alpha_sources[source_id];  // reserved while its copy is made
    source.texture = texture.handle;
    source.bytes = bytes;
    source.albedo_only = albedo;
    source.capture_frame = frame;
    if (albedo) {
      g_pool.albedo_live_sources += 1u;
      g_pool.albedo_source_bytes += bytes;
    }
    if (keyless) {
      source.hold_until = frame + kAlphaOrphanFrames;
    } else {
      source.keys.insert(mesh_key);
      g_pool.alpha_key_source[mesh_key] = source_id;
    }
    g_pool.alpha_source_by_texture[texture.handle] = source_id;
  }
  const reshade::api::resource_desc proxy_desc(
      reshade::api::resource_type::texture_2d, proxy_width, proxy_height, 1, 1, format, 1,
      reshade::api::memory_heap::gpu_only, reshade::api::resource_usage::shader_resource | reshade::api::resource_usage::copy_dest);
  reshade::api::resource proxy = {0u};
  const bool made = device->create_resource(proxy_desc, nullptr, reshade::api::resource_usage::copy_dest, &proxy);
  if (made) cmd_list->copy_texture_region(texture, source_mip, nullptr, proxy, 0u, nullptr);
  if (made && (albedo || pt::g_pt_material_atlas > 0.5f)) {
    // A55 M1: the bindless mirror of the same texture, made beside the legacy atlas copy. A55 M3: alpha-tested sources
    // are mirrored too (their alpha atlas cutout capture is unchanged); bindless samples their authored BCn mips
    // unweighted by alpha, which the BVH cutout already removes (an alpha-weighted mip is an M5 option).
    CreateBindlessAlbedoMirror(reinterpret_cast<ID3D11Device*>(device->get_native()),             // NOLINT(performance-no-int-to-ptr)
                               reinterpret_cast<ID3D11DeviceContext*>(cmd_list->get_native()),     // NOLINT(performance-no-int-to-ptr)
                               reinterpret_cast<ID3D11Resource*>(texture.handle), texture.handle,  // NOLINT(performance-no-int-to-ptr)
                               static_cast<DXGI_FORMAT>(format), mip_cap, g_state.frame.load());
  }
  bool kept = false;
  {
    std::lock_guard<std::mutex> lock(g_pool.mutex);
    const auto it = g_pool.alpha_sources.find(source_id);
    if (made && it != g_pool.alpha_sources.end()) {
      it->second.proxy = proxy;
      it->second.format = format;
      for (const uint64_t key : it->second.keys) AddPoolResourceKey(texture.handle, key);
      g_pool.stats.alpha_source_copies += 1u;
      if (albedo) {
        g_pool.stats.albedo_source_copies += 1u;
      }
      if (keyless) g_pool.stats.alpha_indirect_copies += 1u;
      kept = true;
    } else {
      if (it != g_pool.alpha_sources.end()) {  // the copy failed: its keys are refused
        for (const uint64_t key : it->second.keys) {
          g_pool.alpha_key_source.erase(key);
          if (albedo) stamp_retry(key);
          else g_pool.alpha_source_done.insert(key);
        }
        UnlinkPoolAlphaTexture(source_id, it->second);
        ReleasePoolAlbedoBudget(it->second);
        g_pool.alpha_sources.erase(it);
      }
      g_pool.stats.alpha_source_refused += 1u;
      if (albedo) {
        g_pool.stats.albedo_source_refused += 1u;
      }
      g_pool.stats.alpha_source_refused_failed += 1u;
    }
  }
  if (made && !kept) device->destroy_resource(proxy);
  return keyless && kept ? source_id : 0u;
}

// Caller holds g_pool.mutex (resolve). Attaches the keyless copy of an indirect alpha draw to the mesh key its args
// resolved to (alpha_foliage and the indirect switch on). The copy then belongs to its key (hold cleared) and is freed
// with it. A key that already has a source keeps it. A missing copy is counted (alpha_orphan_missed).
inline void AttachPoolAlphaSource(uint64_t mesh_key, uint64_t source_id) {
  const auto source = g_pool.alpha_sources.find(source_id);
  if (source == g_pool.alpha_sources.end()) {
    g_pool.stats.alpha_orphan_missed += 1u;
    return;
  }
  const auto attached = g_pool.alpha_key_source.find(mesh_key);
  if (attached != g_pool.alpha_key_source.end()) {  // the key keeps its first copy; a copy of another texture is counted
    if (attached->second != source_id) g_pool.stats.alpha_indirect_source_changed += 1u;
    return;
  }
  source->second.keys.insert(mesh_key);
  source->second.hold_until = 0u;
  g_pool.alpha_key_source[mesh_key] = source_id;
  g_pool.alpha_indirect_keys.insert(mesh_key);
  g_pool.stats.alpha_orphans_attached += 1u;
  if (!source->second.texture_dead) AddPoolResourceKey(source->second.texture, mesh_key);
}

// Byte offsets of the shake values in cb_local (b5) per wind vertex shader, from the cb_local declarations of
// reference/.dumps (byte = register * 16 + 4 * component). Row 0 is the fallback for an unknown VS (foliage offsets).
struct WindShakeLayout {
  uint32_t vs_hash;
  const char* name;
  uint32_t scale, speed, flexibility, freq, wind_scale;
};
inline constexpr WindShakeLayout kWindShakeLayouts[] = {
    {0u, "unknown (foliage offsets)", 116u, 120u, 124u, 128u, 132u},
    {0x9FF8E4BEu, "movingfoliage", 112u, 116u, 120u, 124u, 128u},  // shakeScale_g c7, shakeSpeed_g c7.y, flexibility c7.z, freq c7.w, wind c8
    {0xA77D908Au, "foliage", 116u, 120u, 124u, 128u, 132u},        // c7.y, c7.z, c7.w, c8, c8.y
    {0xAB5283FBu, "treeleaves", 132u, 136u, 140u, 144u, 148u},     // c8.y, c8.z, c8.w, c9, c9.y
    {0xD373BBEDu, "foliage_D373", 132u, 136u, 140u, 144u, 148u},   // c8.y, c8.z, c8.w, c9, c9.y
};

// Sway inputs of a wind rest-pose draw as the draw reads them (CPU mirrors). Both slots are always read; fail[slot]
// is the read code (0 ok, 1 slot unbound, 2 buffer untracked, 3 mirror short) and info[slot] the tracker's view of a
// failed slot. Returns true when both slots were read.
inline bool ReadPoolWindInputs(reshade::api::device* device, reshade::api::command_list* cmd_list, const WorldCommandListData& cl_data, uint32_t vs_hash,
                               WindSwayParams* out, uint8_t fail[2], TrackedCbInfo info[2]) {
  std::array<uint8_t, kWindSceneBytes> scene = {};
  std::array<uint8_t, kWindMaterialBytes> material = {};
  const WindShakeLayout* layout = &kWindShakeLayouts[0];
  for (const WindShakeLayout& row : kWindShakeLayouts) {
    if (row.vs_hash == vs_hash) layout = &row;
  }
  const reshade::api::resource slots[2] = {cl_data.vs_cb[kPoolSceneCbSlot], cl_data.vs_cb[kPoolWindMaterialCbSlot]};
  uint8_t* bytes[2] = {scene.data(), material.data()};
  const uint64_t sizes[2] = {kWindSceneBytes, layout->wind_scale + sizeof(float)};
  bool ok = true;
  for (uint32_t s = 0u; s < 2u; ++s) {
    if (ReadTrackedCbBytes(cmd_list, slots[s], bytes[s], sizes[s])) {
      fail[s] = 0u;
      continue;
    }
    DescribeTrackedCb(slots[s], &info[s]);
    fail[s] = slots[s].handle == 0u ? 1u : (!info[s].tracked ? 2u : 3u);
    if (!info[s].tracked && slots[s].handle != 0u) info[s].size = device->get_resource_desc(slots[s]).buffer.size;
    ok = false;
  }
  if (!ok) return false;
  std::memcpy(&out->game_time, scene.data() + 428, sizeof(float));
  std::memcpy(out->wind_dir, scene.data() + 448, sizeof(out->wind_dir));
  std::memcpy(&out->wave_time, scene.data() + 504, sizeof(float));
  std::memcpy(&out->wave_frequency, scene.data() + 508, sizeof(float));
  std::memcpy(&out->wind_force, scene.data() + 748, sizeof(float));
  std::memcpy(&out->shake_scale, material.data() + layout->scale, sizeof(float));
  std::memcpy(&out->shake_speed, material.data() + layout->speed, sizeof(float));
  std::memcpy(&out->shake_flexibility, material.data() + layout->flexibility, sizeof(float));
  std::memcpy(&out->shake_freq, material.data() + layout->freq, sizeof(float));
  std::memcpy(&out->shake_wind_scale, material.data() + layout->wind_scale, sizeof(float));
  out->layout = layout->name;
  return true;
}

#include "gpu_capture.hpp"

inline void OnPoolScanDraw(
    reshade::api::device* device,
    reshade::api::command_list* cmd_list,
    const DrawRecord& draw,
    WorldCommandListData* cl_data) {
  if (!g_pool.scan_active.load(std::memory_order_relaxed)) return;
  const PoolCpuTimer cpu_timer{&g_pool.cpu_hook_us};
  if (device == nullptr || cmd_list == nullptr || cl_data == nullptr) return;
  PoolStageScope stage("direct draw: gate");
  const bool deferred = IsPoolDeferredList(cmd_list);
  const bool reduced = g_gpu_capture.pool_reduced.load(std::memory_order_relaxed);  // G5: no slice staging, P2b record or wind read

  const auto gate_start = PerfNow();
  const PoolDrawGate gate = GatePoolDraw(draw, true);
  const bool atlas_draw = pt::g_pt_material_atlas > 0.5f && gate.vs_class == contract::VsClass::Rigid
                          && gate.skip == PoolSkip::None && (gate.pass & kPoolPassCamera) != 0u;
  const bool atlas_only = atlas_draw && !gate.alpha_material;
  if (gate.wind_rest) {
    std::lock_guard<std::mutex> lock(g_pool.mutex);
    g_pool.stats.wind_rest_draws += 1u;
  }
  PoolAlphaMaterial alpha_material;
  if (gate.alpha_material) {
    ReadPoolAlphaDraw(cmd_list, *cl_data, gate.alpha_threshold_offset, &alpha_material);
  } else if (atlas_draw) {
    alpha_material.view = cl_data->ps_srv_view[contract::kAlphaTexSlot].handle;
    alpha_material.resource = cl_data->ps_srv[contract::kAlphaTexSlot].handle;
  }
  // A43d: an atlas-only draw whose pixel shader maps t0 in world XZ needs no mesh UVs: its key carries the density (b5)
  // and swizzle bit 0 (b10), and the PT derives the UV from the hit. Unreadable constants keep the mesh-UV path.
  PoolPlanarAlbedo planar;
  bool planar_read = false;
  bool planar_new = false;
  bool multilayer = false;
  PoolStaticAlbedo static_albedo;
  bool static_read = false;
  if ((atlas_draw || (gate.alpha_material && gate.skip == PoolSkip::None && (gate.pass & kPoolPassCamera) != 0u)) && alpha_material.view != 0u) {
    const contract::ShaderTraits ps_traits = contract::LookupPixelTraits(draw.ps_pipeline);
    if (atlas_only) {
      planar_read = ReadPoolPlanarAlbedo(cmd_list, *cl_data, ps_traits, &planar);
      multilayer = (ps_traits.flags & contract::kTraitMultiLayerAlbedo) != 0u;
    }
    // A64 M3: alpha-tested draws capture their diffuseMapColor0_g tint too.
    static_read = ReadPoolStaticAlbedo(cmd_list, *cl_data, draw, ps_traits, &static_albedo);
  }
  PoolVertexBuffers vbs;
  // The stream keys this draw's copies (PoolBufferKey), so it stays the capture's: a non-atlas camera draw refreshes
  // only stream-0 normals.
  const bool vbs_known = (gate.alpha_material || atlas_draw) && CollectPoolVertexBuffers(cmd_list, &vbs);
  const bool camera_pass = (gate.pass & kPoolPassCamera) != 0u;
  PoolUvStream uv;
  if (vbs_known) ResolvePoolUvStream(device, draw, vbs, &uv);
  PoolSkip skip = gate.skip;
  PoolSlice slice;
  const uint32_t count = draw.instance_count == 0u ? 1u : draw.instance_count;
  stage.Set("direct draw: slice");
  if (skip == PoolSkip::None) skip = ResolvePoolSlice(device, cmd_list, cl_data, &slice);
  if (skip == PoolSkip::None) {
    if (count > kPoolMaxInstancesPerDraw) {
      skip = PoolSkip::TooManyInstances;
    } else if (count > slice.available) {
      skip = PoolSkip::SliceRange;
    }
  }

  // Wind sway inputs as this draw reads them (CPU mirrors, no GPU work).
  const bool wind_attempt = gate.wind_rest && skip == PoolSkip::None && !reduced;
  WindSwayParams wind;
  uint8_t wind_fail[2] = {};
  TrackedCbInfo wind_info[2];
  const bool wind_read = wind_attempt && ReadPoolWindInputs(device, cmd_list, *cl_data, contract::LookupVertexTraits(draw.vs_pipeline).hash, &wind, wind_fail, wind_info);
  if (gate_start != std::chrono::steady_clock::time_point{}) {
    AddPerfBlockMs(kPerfBlockPoolGate, std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - gate_start).count());
  }
  const uint32_t frame = g_state.frame.load();
  const uint64_t mesh_key = skip == PoolSkip::None ? PoolMeshKey(draw) : 0u;

  stage.Set("direct draw: reserve");
  std::array<PoolCopyCommand, 2u + kPoolMeshCopiesPerDraw> commands;
  std::array<PoolMeshCopy, kPoolMeshCopiesPerDraw> mesh_copies;
  uint32_t command_count = 0u;
  uint32_t mesh_count = 0u;
  bool trace_declined = false;
  bool queued = false;  // this draw is queued for a copy (ReservePoolCopy None, QueuePoolMesh ran)
  PoolDynamicDraw dynamic_copy;  // P2b: the slice copy of this draw, reserved under the lock
  bool dynamic_ok = false;
  bool gc_tracked = false;
  const auto lock_start = PerfNow();
  {
    std::lock_guard<std::mutex> lock(g_pool.mutex);
    if (mesh_key != 0u && skip == PoolSkip::None && camera_pass) {
      if (atlas_only) {
        // A51: the atlas holds only the base layer of a multi-layer draw (swizzle bit 5 in SyncLiveAlbedo).
        if (multilayer) {
          g_pool.albedo_multilayer_keys.insert(mesh_key);
        } else {
          g_pool.albedo_multilayer_keys.erase(mesh_key);
        }
        if (planar_read) {
          planar_new = g_pool.albedo_planar_keys.insert_or_assign(mesh_key, planar).second;
          if (planar_new) {
            g_pool.stats.planar_registered += 1u;
          }
        }
      }
      if (static_read) g_pool.albedo_static_keys.insert_or_assign(mesh_key, static_albedo);
      QueuePoolUvRefresh(mesh_key, draw.vs_hash, draw, uv, atlas_only && !planar_read);
    }
    if (gate.alpha_material) NotePoolAlphaMaterial(PoolMeshKey(draw), alpha_material, vbs_known ? &vbs : nullptr);
    if (wind_read) g_pool.wind_sway[mesh_key] = wind;
    if (gate.wind_rest && skip == PoolSkip::None && !wind_read && !reduced) g_pool.stats.wind_sway_unread += 1u;
    if (gate.vs_class == contract::VsClass::Wind) {
      PoolWindDraws& tally = g_pool.stats.wind_direct;
      tally.draws += 1u;
      if (gate.wind_rest) tally.rest += 1u;
      if (gate.alpha_material) tally.alpha += 1u;
      if (gate.skip != PoolSkip::None) tally.gate_skipped += 1u;
      if (wind_attempt) {
        for (uint32_t s = 0u; s < 2u; ++s) {
          tally.cb_read[s][wind_fail[s]] += 1u;
          if (wind_fail[s] != 0u) {
            tally.last_fail_size[s] = wind_info[s].size;
            tally.last_fail_valid[s] = wind_info[s].valid_bytes;
          }
        }
      }
    }
    g_pool.stats.draws_by_vs_class[static_cast<size_t>(gate.vs_class)] += 1u;
    if (deferred) g_pool.stats.draws_on_deferred += 1u;
    PoolFamilyStats& family = g_pool.families[draw.vs_hash];
    family.vs_class = static_cast<uint8_t>(gate.vs_class);
    family.draws += 1u;

    if (skip == PoolSkip::None && reduced) {
      // G5: the mesh is queued on the schedule's cadence (ReservePoolCopy's cooldown rule); no slice is staged.
      PoolSchedule& schedule = g_pool.schedule[PoolScheduleKey(mesh_key, draw.first_instance, count)];
      if (schedule.next_frame != 0u && schedule.copy_frame != frame && frame < schedule.next_frame) {
        skip = PoolSkip::Cooldown;
      } else {
        schedule.copy_frame = frame;
        schedule.next_frame = frame + kPoolRecaptureFrames;
        QueuePoolMesh(mesh_key, draw.vs_hash, draw, false, uv, atlas_only);
        queued = true;
      }
    } else if (skip == PoolSkip::None) {
      const uint64_t schedule_key = PoolScheduleKey(mesh_key, draw.first_instance, count);
      const auto known_schedule = g_pool.schedule.find(schedule_key);
      const bool follow = (gate.pass & kPoolPassCamera) != 0u && known_schedule != g_pool.schedule.end()
                          && known_schedule->second.follow;
      const uint64_t copy_bytes = kPoolCbCopyBytes + static_cast<uint64_t>(count) * kPoolInstanceStride;
      dynamic_ok = RecordPoolDynamicDraw(mesh_key, draw, gate.pass, false, deferred, slice.base, count, 0u, &dynamic_copy);
      bool traced = false;  // a key in trace state: its copy may bypass the cooldown
      if ((gate.pass & kPoolPassCamera) != 0u) {
        for (const auto& key : g_pool.prev_trace.keys) {
          if (key.state == PoolPrevTrace::KeyState::Active && key.mesh_key == mesh_key) traced = true;
        }
      }
      PoolSchedule* schedule = nullptr;
      skip = ReservePoolCopy(device, schedule_key, frame, copy_bytes, &schedule,
                             follow ? PoolCopyKind::Follow : PoolCopyKind::Normal);
      const bool trace_only = traced && skip == PoolSkip::Cooldown;
      uint32_t copy_count = count;
      if (trace_only) {
        copy_count = (std::min)(count, kPoolTraceMaxElements);
        skip = ReservePoolCopy(device, schedule_key, frame, kPoolCbCopyBytes + static_cast<uint64_t>(copy_count) * kPoolInstanceStride,
                               &schedule, PoolCopyKind::Trace);
        trace_declined = skip != PoolSkip::None;  // not a normal skip: not counted
      }
      if (skip == PoolSkip::None) {
        const uint64_t slice_bytes = static_cast<uint64_t>(copy_count) * kPoolInstanceStride;
        PoolStagingSlot& slot = g_pool.slots[g_pool.write_slot];
        PoolPendingCopy copy;
        copy.cb_offset = slot.used;
        copy.slice_offset = slot.used + kPoolCbCopyBytes;
        copy.count = copy_count;
        copy.cpu_base = slice.base;
        copy.frame = frame;
        copy.vs_hash = draw.vs_hash;
        copy.ps_hash = draw.ps_hash;
        copy.pass = gate.pass;
        copy.mesh_key = mesh_key;
        if ((gate.pass & kPoolPassWind) != 0u) g_pool.wind_keys.insert(mesh_key);
        copy.schedule_key = schedule_key;
        copy.follow = follow;
        copy.trace_only = trace_only;
        // The b1 copy is recorded before this draw, so it holds exactly the
        // offset the draw reads; resolve compares it to `base`.
        commands[command_count++] = {slice.instance_cb, 0u, slot.buffer, copy.cb_offset, slice.cb_bytes};
        commands[command_count++] = {slice.instance_buffer, static_cast<uint64_t>(slice.base) * kPoolInstanceStride,
                                     slot.buffer, copy.slice_offset, slice_bytes};
        slot.used += kPoolCbCopyBytes + slice_bytes;
        if (follow) slot.follow_used += kPoolCbCopyBytes + slice_bytes;
        slot.copies.push_back(copy);
        if (!trace_only) {
          schedule->copy_frame = frame;
          schedule->next_frame = frame + kPoolRecaptureFrames;
          g_pool.stats.copied_draws += 1u;
          family.copied += 1u;
          QueuePoolMesh(mesh_key, draw.vs_hash, draw, false, uv, atlas_only);
          queued = true;
        }
      }
    }
    if (skip != PoolSkip::None && !trace_declined) CountPoolSkip(family, skip, gate.state);
    if (gate.skip == PoolSkip::PixelUnknown) NotePoolPixelUnknown(draw, gate.unknown_reason);
    if (mesh_key != 0u && g_gpu_capture.active.load(std::memory_order_relaxed)) {
      gc_tracked = PoolKeyBuffersTracked(draw, uv, mesh_key);
    }
    mesh_count = ReservePoolMeshCopies(device, draw, uv, false, deferred, frame, commands.data() + command_count,
                                       mesh_copies.data(), kPoolMeshCopiesPerDraw);
    command_count += mesh_count;
  }
  if (lock_start != std::chrono::steady_clock::time_point{}) {
    AddPerfBlockMs(kPerfBlockPoolLock, std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - lock_start).count());
  }
  const auto tail_start = PerfNow();
  if (dynamic_ok) {
    cmd_list->copy_buffer_region(slice.instance_buffer, static_cast<uint64_t>(dynamic_copy.base) * kPoolInstanceStride,
                                 dynamic_copy.buffer, dynamic_copy.arena, static_cast<uint64_t>(dynamic_copy.count) * kPoolInstanceStride);
  }
  if (planar_new) {
    pool_log::i("[world-bvh] albedo: planar key ", mesh_key, " ps ", PoolHashText(draw.ps_hash), " density ", planar.density,
                " swizzle ", planar.swizzle);
  }
  bool capture_due = !atlas_only;
  if (atlas_only && mesh_key != 0u && alpha_material.view != 0u) {
    std::lock_guard<std::mutex> lock(g_pool.mutex);
    const auto mesh_it = g_pool.mesh_by_key.find(mesh_key);
    const bool mesh_ready = mesh_it != g_pool.mesh_by_key.end()
                            && (!g_pool.meshes[mesh_it->second].uvs.empty() || g_pool.uv_refresh_requests.count(mesh_key) != 0u
                                || g_pool.albedo_planar_keys.count(mesh_key) != 0u);
    const auto retry = g_pool.albedo_retry_at.find(mesh_key);
    capture_due = mesh_ready && (retry == g_pool.albedo_retry_at.end() || retry->second <= frame);
  }
  if (queued && capture_due && (gate.alpha_material || atlas_only) && alpha_material.view != 0u) {
    const reshade::api::resource source = device->get_resource_from_view({alpha_material.view});
    if (source.handle != cl_data->ps_srv[contract::kAlphaTexSlot].handle) {
      std::lock_guard<std::mutex> lock(g_pool.mutex);
      if (atlas_only) {
        g_pool.albedo_retry_at[mesh_key] = frame + kAlbedoRetryFrames;
        g_pool.stats.albedo_refused_type += 1u;
      } else {
        g_pool.alpha_source_done.insert(mesh_key);
      }
      g_pool.stats.alpha_source_refused += 1u;
      if (atlas_only) g_pool.stats.albedo_source_refused += 1u;
      g_pool.stats.alpha_source_refused_type += 1u;
      g_pool.stats.alpha_source_refused_view += 1u;
    } else {
      CapturePoolAlphaSource(device, cmd_list, mesh_key, alpha_material.view, !deferred, atlas_only);
    }
  } else if (!queued && atlas_only && capture_due && mesh_key != 0u && alpha_material.view != 0u) {
    // A refused atlas-only key retries even when this draw is not queued for a mesh copy.
    bool retry = false;
    {
      std::lock_guard<std::mutex> lock(g_pool.mutex);
      if (g_pool.albedo_material_keys.count(mesh_key) == 0u && g_pool.alpha_key_source.count(mesh_key) == 0u) {
        g_pool.albedo_retry_at[mesh_key] = frame + kAlbedoRetryFrames;
        g_pool.stats.albedo_retries += 1u;
        retry = true;
      }
    }
    if (retry) {
      const reshade::api::resource source = device->get_resource_from_view({alpha_material.view});
      if (source.handle != cl_data->ps_srv[contract::kAlphaTexSlot].handle) {
        std::lock_guard<std::mutex> lock(g_pool.mutex);
        g_pool.stats.alpha_source_refused += 1u;
        g_pool.stats.albedo_source_refused += 1u;
        g_pool.stats.alpha_source_refused_type += 1u;
        g_pool.stats.alpha_source_refused_view += 1u;
        g_pool.stats.albedo_refused_type += 1u;
      } else {
        CapturePoolAlphaSource(device, cmd_list, mesh_key, alpha_material.view, !deferred, true);
      }
    }
  }
  if (tail_start != std::chrono::steady_clock::time_point{}) {
    AddPerfBlockMs(kPerfBlockPoolTail, std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - tail_start).count());
  }
  const auto copy_start = PerfNow();
  stage.Set("direct draw: copy");
  IssuePoolCopies(cmd_list, commands.data(), command_count);
  LogPoolMeshCopies(mesh_copies.data(), mesh_count, frame);
  if (copy_start != std::chrono::steady_clock::time_point{}) {
    AddPerfBlockMs(kPerfBlockPoolCopy, std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - copy_start).count());
  }
  const auto gc_start = PerfNow();
  if (gc_tracked) {
    const GcInstanceSource instances = {.buffer = slice.instance_buffer, .base = slice.base, .count = count, .pass = gate.pass};
    GpuCaptureOnDraw(cmd_list, draw, mesh_key, uv, deferred, &instances);
  } else if (mesh_key != 0u) {
    GpuCaptureNoteNoEntry(mesh_key, "untracked");
  }
  if (gc_start != std::chrono::steady_clock::time_point{}) {
    AddPerfBlockMs(kPerfBlockPoolGc, std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - gc_start).count());
  }
}

// DrawIndexedInstancedIndirect and friends. `draw` carries the bindings at
// the draw; its counts come from the args at resolve.
inline void OnPoolScanIndirectDraw(
    reshade::api::device* device,
    reshade::api::command_list* cmd_list,
    const DrawRecord& draw,
    WorldCommandListData* cl_data,
    reshade::api::resource args_buffer,
    uint64_t args_offset,
    uint32_t draw_count,
    uint32_t stride) {
  if (!g_pool.scan_active.load(std::memory_order_relaxed)) return;
  const PoolCpuTimer cpu_timer{&g_pool.cpu_hook_us};
  if (!g_pool.scan_indirect.load(std::memory_order_relaxed)) return;
  if (device == nullptr || cmd_list == nullptr || cl_data == nullptr || args_buffer.handle == 0u) return;
  PoolStageScope stage("indirect draw: gate");
  const bool deferred = IsPoolDeferredList(cmd_list);

  const auto gate_start = PerfNow();
  const PoolDrawGate gate = GatePoolDraw(draw, false);
  WindSwayParams wind;
  uint8_t wind_fail[2] = {};
  TrackedCbInfo wind_info[2];
  const bool wind_read = gate.wind_rest && ReadPoolWindInputs(device, cmd_list, *cl_data, contract::LookupVertexTraits(draw.vs_pipeline).hash, &wind, wind_fail, wind_info);
  {
    std::lock_guard<std::mutex> lock(g_pool.mutex);
    if (gate.wind_rest) g_pool.stats.wind_rest_draws += 1u;
    if (gate.vs_class == contract::VsClass::Wind) {
      PoolWindDraws& tally = g_pool.stats.wind_indirect;
      tally.draws += 1u;
      if (gate.wind_rest) tally.rest += 1u;
      if (gate.alpha_material) tally.alpha += 1u;
      if (gate.skip != PoolSkip::None) tally.gate_skipped += 1u;
      if (gate.wind_rest) {
        for (uint32_t s = 0u; s < 2u; ++s) {
          tally.cb_read[s][wind_fail[s]] += 1u;
          if (wind_fail[s] != 0u) {
            tally.last_fail_size[s] = wind_info[s].size;
            tally.last_fail_valid[s] = wind_info[s].valid_bytes;
          }
        }
      }
    }
    if (gate.wind_rest && !wind_read) g_pool.stats.wind_sway_unread += 1u;
  }
  const bool atlas_draw = pt::g_pt_material_atlas > 0.5f && gate.vs_class == contract::VsClass::Rigid
                          && gate.skip == PoolSkip::None && (gate.pass & kPoolPassCamera) != 0u;
  const bool atlas_only = atlas_draw && !gate.alpha_material;
  PoolAlphaMaterial alpha_material;
  if (gate.alpha_material) ReadPoolAlphaDraw(cmd_list, *cl_data, gate.alpha_threshold_offset, &alpha_material);
  if (!gate.alpha_material && atlas_draw) {
    alpha_material.view = cl_data->ps_srv_view[contract::kAlphaTexSlot].handle;
    alpha_material.resource = cl_data->ps_srv[contract::kAlphaTexSlot].handle;
  }
  PoolPlanarAlbedo planar;
  bool planar_valid = false;
  bool multilayer = false;
  PoolStaticAlbedo static_albedo;
  bool static_valid = false;
  if ((atlas_draw || (gate.alpha_material && gate.skip == PoolSkip::None && (gate.pass & kPoolPassCamera) != 0u)) && alpha_material.view != 0u) {
    const contract::ShaderTraits ps_traits = contract::LookupPixelTraits(draw.ps_pipeline);
    if (atlas_only) {
      planar_valid = ReadPoolPlanarAlbedo(cmd_list, *cl_data, ps_traits, &planar);
      multilayer = (ps_traits.flags & contract::kTraitMultiLayerAlbedo) != 0u;
    }
    static_valid = ReadPoolStaticAlbedo(cmd_list, *cl_data, draw, ps_traits, &static_albedo);
  }
  PoolVertexBuffers vbs;
  const bool vbs_known = (gate.alpha_material || atlas_draw) && CollectPoolVertexBuffers(cmd_list, &vbs);
  PoolUvStream uv;
  if (vbs_known) ResolvePoolUvStream(device, draw, vbs, &uv);
  PoolSkip skip = gate.skip;
  PoolSlice slice;
  stage.Set("indirect draw: slice");
  if (skip == PoolSkip::None) skip = ResolvePoolSlice(device, cmd_list, cl_data, &slice);
  const uint32_t max_window =
      static_cast<uint32_t>((std::min)(static_cast<uint64_t>(kPoolIndirectWindow), slice.available));
  if (skip == PoolSkip::None && max_window == 0u) skip = PoolSkip::SliceRange;
  const bool gc_active = g_gpu_capture.active.load(std::memory_order_relaxed);
  const bool reduced = g_gpu_capture.pool_reduced.load(std::memory_order_relaxed);  // G5: no P2b record
  uint64_t args_size = 0u;
  bool args_uav = false;
  stage.Set("indirect draw: args size");
  if (skip == PoolSkip::None) {
    const auto args_desc = device->get_resource_desc(args_buffer);
    args_size = args_desc.type == reshade::api::resource_type::buffer ? args_desc.buffer.size : 0u;
    args_uav = gc_active && (static_cast<uint32_t>(args_desc.usage) & static_cast<uint32_t>(reshade::api::resource_usage::unordered_access)) != 0u;
  }

  if (gate_start != std::chrono::steady_clock::time_point{}) {
    AddPerfBlockMs(kPerfBlockPoolIndGate, std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - gate_start).count());
  }
  const uint32_t frame = g_state.frame.load();
  const uint32_t sub_draws = (std::min)(draw_count == 0u ? 1u : draw_count, kPoolMaxIndirectSubDraws);
  // G3b: learned sub-draws for the GPU instance set, handed to GpuCaptureOnDraw after the lock.
  struct GcIndirectSub {
    uint64_t mesh_key = 0u;
    uint64_t args_offset = 0u;
    uint32_t window = 0u;
    uint32_t index_count = 0u, first_index = 0u;
    int32_t vertex_offset = 0;
    bool tracked = false;
  };
  std::array<GcIndirectSub, kPoolMaxIndirectSubDraws> gc_subs;
  uint32_t gc_count = 0u;
  uint32_t gc_unlearned = 0u;

  stage.Set("indirect draw: reserve");
  std::array<PoolCopyCommand, 3u * kPoolMaxIndirectSubDraws + kPoolMeshCopiesPerDraw> commands;
  std::array<PoolMeshCopy, kPoolMeshCopiesPerDraw> mesh_copies;
  std::array<std::pair<uint32_t, uint32_t>, kPoolMaxIndirectSubDraws> alpha_refs;  // (slot, indirect_alpha entry) per reserved alpha copy
  uint32_t alpha_ref_count = 0u;
  bool any_atlas_ref = false;
  bool any_alpha_ref = false;
  std::array<PoolDynamicDraw, kPoolMaxIndirectSubDraws> dynamic_copies;  // P2b: slice copies of the sub-draws, reserved under the lock
  uint32_t dynamic_count = 0u;
  uint32_t wind_index = UINT32_MAX;
  uint32_t command_count = 0u;
  uint32_t mesh_count = 0u;
  const auto lock_start = PerfNow();
  {
    std::lock_guard<std::mutex> lock(g_pool.mutex);
    PoolFamilyStats& family = g_pool.families[draw.vs_hash];
    family.vs_class = static_cast<uint8_t>(gate.vs_class);
    if (gate.skip == PoolSkip::PixelUnknown) NotePoolPixelUnknown(draw, gate.unknown_reason);
    for (uint32_t i = 0; i < sub_draws; ++i) {
      g_pool.stats.draws_by_vs_class[static_cast<size_t>(gate.vs_class)] += 1u;
      g_pool.stats.indirect_by_vs_class[static_cast<size_t>(gate.vs_class)] += 1u;
      if (deferred) {
        g_pool.stats.draws_on_deferred += 1u;
        g_pool.stats.indirect_on_deferred += 1u;
      }
      family.draws += 1u;
      family.indirect_draws += 1u;

      PoolSkip sub_skip = skip;
      const uint64_t sub_args_offset = args_offset + static_cast<uint64_t>(i) * stride;
      if (sub_skip == PoolSkip::None && sub_args_offset + kPoolIndirectArgsCopyBytes > args_size) {
        sub_skip = PoolSkip::SliceRange;
      }
      // The window this identity needs: decided by its last args (see
      // NextPoolIndirectWindow), the full window until they were read once.
      const uint64_t schedule_key = PoolIndirectScheduleKey(draw, args_buffer, sub_args_offset);
      // The args decide the mesh key only at resolve: a schedule identity learned there leads to its mesh (P2b).
      const auto learned_mesh = g_pool.dynamic_indirect.find(schedule_key);
      const uint64_t dynamic_key = learned_mesh != g_pool.dynamic_indirect.end() ? learned_mesh->second : 0u;
      if (dynamic_key == 0u && (gate.pass & kPoolPassLight) != 0u) g_pool.stats.dynamic_indirect_unlearned += 1u;
      if (wind_read && dynamic_key != 0u && g_pool.wind_keys.count(dynamic_key) != 0u) g_pool.wind_sway[dynamic_key] = wind;
      uint32_t window = max_window;
      const auto known = g_pool.schedule.find(schedule_key);
      const bool learned = known != g_pool.schedule.end() && known->second.indirect_window != 0u;
      const bool follow = (gate.pass & kPoolPassCamera) != 0u && known != g_pool.schedule.end() && known->second.follow;
      if (learned) window = (std::min)(known->second.indirect_window, max_window);
      if (gc_active && sub_skip == PoolSkip::None) {
        if (known == g_pool.schedule.end() || known->second.indirect_index_count == 0u) {
          gc_unlearned += 1u;
        } else {
          DrawRecord record = draw;
          record.index_count = known->second.indirect_index_count;
          record.first_index = known->second.indirect_first_index;
          record.vertex_offset = known->second.indirect_vertex_offset;
          GcIndirectSub& sub = gc_subs[gc_count++];
          sub.mesh_key = PoolMeshKey(record);
          sub.args_offset = sub_args_offset;
          sub.window = window;
          sub.index_count = record.index_count;
          sub.first_index = record.first_index;
          sub.vertex_offset = record.vertex_offset;
          sub.tracked = PoolKeyBuffersTracked(draw, uv, sub.mesh_key);
        }
      }
      const uint64_t bytes =
          kPoolCbCopyBytes + kPoolIndirectArgsBytes + static_cast<uint64_t>(window) * kPoolInstanceStride;
      if (sub_skip == PoolSkip::None && !reduced
          && RecordPoolDynamicDraw(dynamic_key, draw, gate.pass, true, deferred, slice.base, window, sub_args_offset,
                                   &dynamic_copies[dynamic_count])) {
        dynamic_count += 1u;
      }
      PoolSchedule* schedule = nullptr;
      if (sub_skip == PoolSkip::None) {
        sub_skip = ReservePoolCopy(device, schedule_key, frame, bytes, &schedule,
                                   follow ? PoolCopyKind::Follow : PoolCopyKind::Normal);
      }
      if (sub_skip != PoolSkip::None) {
        CountPoolSkip(family, sub_skip, gate.state);
        continue;
      }

      PoolStagingSlot& slot = g_pool.slots[g_pool.write_slot];
      PoolPendingCopy copy;
      copy.cb_offset = slot.used;
      copy.args_offset = slot.used + kPoolCbCopyBytes;
      copy.slice_offset = slot.used + kPoolCbCopyBytes + kPoolIndirectArgsBytes;
      copy.count = window;
      copy.cpu_base = slice.base;
      copy.frame = frame;
      copy.vs_hash = draw.vs_hash;
      copy.ps_hash = draw.ps_hash;
      copy.pass = gate.pass;
      copy.alpha = alpha_material;
      if (gate.alpha_material || atlas_draw) {
        copy.alpha_index = static_cast<uint32_t>(slot.indirect_alpha.size());
        slot.indirect_alpha.push_back({.uv = uv,
                                       .vbs = vbs,
                                       .vbs_known = vbs_known,
                                       .source = 0u,
                                       .atlas = atlas_only,
                                       .albedo_texture = 0u,
                                       .planar = planar,
                                       .planar_valid = planar_valid,
                                       .multilayer = multilayer,
                                       .static_albedo = static_albedo,
                                       .static_valid = static_valid});
        alpha_refs[alpha_ref_count++] = {g_pool.write_slot, copy.alpha_index};
        // A58: the keyless capture serves a known non-empty draw whose key is not mapped yet; a first sighting or a
        // culled draw is left to the resolve and its retry, so no mirror is captured for args that never map a key.
        // `schedule` is the entry ReservePoolCopy reserved for this identity; an iterator taken before it could be
        // invalidated by that insertion on a first sighting.
        const bool known_non_empty = schedule->indirect_index_count != 0u && !schedule->indirect_last_empty;
        if (atlas_draw && known_non_empty
            && (dynamic_key == 0u
                || (g_pool.albedo_material_keys.count(dynamic_key) == 0u && g_pool.failed_meshes.count(dynamic_key) == 0u))) {
          any_atlas_ref = true;
        }
        if (gate.alpha_material) any_alpha_ref = true;
        if (atlas_draw && !gate.alpha_material) g_pool.stats.albedo_indirect_refs += 1u;
      }
      if (wind_read && (gate.pass & kPoolPassWind) != 0u) {
        if (wind_index == UINT32_MAX) {
          wind_index = static_cast<uint32_t>(slot.indirect_wind.size());
          slot.indirect_wind.push_back(wind);
        }
        copy.wind_index = wind_index;
      }
      copy.indirect_index = static_cast<uint32_t>(slot.indirect_draws.size());
      copy.schedule_key = schedule_key;
      copy.follow = follow;
      PoolCopyCommand* sub_commands = commands.data() + command_count;
      sub_commands[0] = {slice.instance_cb, 0u, slot.buffer, copy.cb_offset, slice.cb_bytes};
      sub_commands[1] = {args_buffer, sub_args_offset, slot.buffer, copy.args_offset, kPoolIndirectArgsCopyBytes};
      sub_commands[2] = {slice.instance_buffer, static_cast<uint64_t>(slice.base) * kPoolInstanceStride, slot.buffer,
                         copy.slice_offset, static_cast<uint64_t>(window) * kPoolInstanceStride};
      command_count += 3u;
      slot.used += bytes;
      if (follow) slot.follow_used += bytes;
      slot.copies.push_back(copy);
      slot.indirect_draws.push_back(draw);
      AddPoolIndirectRefs(draw);
      schedule->copy_frame = frame;
      schedule->next_frame = frame + kPoolRecaptureFrames;
      g_pool.stats.copied_draws += 1u;
      g_pool.stats.indirect_copied += 1u;
      g_pool.stats.indirect_window_instances += window;
      if (!learned) g_pool.stats.indirect_first_copies += 1u;
      family.copied += 1u;
    }
    mesh_count = ReservePoolMeshCopies(device, draw, uv, true, deferred, frame, commands.data() + command_count,
                                       mesh_copies.data(), kPoolMeshCopiesPerDraw);
    command_count += mesh_count;
  }
  if (lock_start != std::chrono::steady_clock::time_point{}) {
    AddPerfBlockMs(kPerfBlockPoolIndLock, std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - lock_start).count());
  }
  const auto tail_start = PerfNow();
  for (uint32_t i = 0u; i < dynamic_count; ++i) {
    const PoolDynamicDraw& dyn = dynamic_copies[i];
    cmd_list->copy_buffer_region(slice.instance_buffer, static_cast<uint64_t>(dyn.base) * kPoolInstanceStride, dyn.buffer,
                                 dyn.arena, static_cast<uint64_t>(dyn.count) * kPoolInstanceStride);
    cmd_list->copy_buffer_region(args_buffer, dyn.args_offset, dyn.buffer, dyn.args, kPoolIndirectArgsCopyBytes);
  }
  if (alpha_ref_count != 0u && alpha_material.view != 0u
      && (((AlphaMode() & 2u) != 0u && any_alpha_ref) || (any_atlas_ref && pt::g_pt_material_atlas > 0.5f))) {
    // The same view guard as the direct path: the bound view must be the t0 resource.
    const reshade::api::resource source = device->get_resource_from_view({alpha_material.view});
    uint64_t source_id = 0u;
    uint64_t albedo_texture = 0u;
    if (source.handle != cl_data->ps_srv[contract::kAlphaTexSlot].handle) {
      std::lock_guard<std::mutex> lock(g_pool.mutex);
      g_pool.stats.alpha_source_refused += 1u;
      g_pool.stats.alpha_source_refused_type += 1u;
      g_pool.stats.alpha_source_refused_view += 1u;
      if (any_atlas_ref) {
        g_pool.stats.albedo_source_refused += 1u;
        if (!any_alpha_ref) g_pool.stats.albedo_refused_type += 1u;
      }
    } else {
      source_id = CapturePoolAlphaSource(device, cmd_list, 0u, alpha_material.view, !deferred, any_atlas_ref && !any_alpha_ref,
                                         &albedo_texture);
    }
    if (source_id != 0u || albedo_texture != 0u) {
      std::lock_guard<std::mutex> lock(g_pool.mutex);
      for (uint32_t i = 0u; i < alpha_ref_count; ++i) {
        PoolStagingSlot& alpha_slot = g_pool.slots[alpha_refs[i].first];
        if (alpha_refs[i].second >= alpha_slot.indirect_alpha.size()) continue;
        if (albedo_texture != 0u) {
          alpha_slot.indirect_alpha[alpha_refs[i].second].albedo_texture = albedo_texture;
        } else {
          alpha_slot.indirect_alpha[alpha_refs[i].second].source = source_id;
        }
      }
    }
  }
  if (tail_start != std::chrono::steady_clock::time_point{}) {
    AddPerfBlockMs(kPerfBlockPoolIndTail, std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - tail_start).count());
  }
  const auto copy_start = PerfNow();
  stage.Set("indirect draw: copy");
  IssuePoolCopies(cmd_list, commands.data(), command_count);
  LogPoolMeshCopies(mesh_copies.data(), mesh_count, frame);
  if (copy_start != std::chrono::steady_clock::time_point{}) {
    AddPerfBlockMs(kPerfBlockPoolIndCopy, std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - copy_start).count());
  }
  const auto gc_start = PerfNow();
  for (uint32_t i = 0u; i < gc_count; ++i) {
    const GcIndirectSub& sub = gc_subs[i];
    if (!sub.tracked) {
      GpuCaptureNoteNoEntry(sub.mesh_key, "indirect_untracked");
      continue;
    }
    DrawRecord record = draw;
    record.index_count = sub.index_count;
    record.first_index = sub.first_index;
    record.vertex_offset = sub.vertex_offset;
    const GcInstanceSource instances = {.buffer = slice.instance_buffer, .base = slice.base, .count = sub.window, .pass = gate.pass,
                                        .args = args_buffer, .args_offset = sub.args_offset};
    GpuCaptureOnDraw(cmd_list, record, sub.mesh_key, uv, deferred, &instances);
  }
  if (gc_unlearned != 0u || (args_uav && gc_count != 0u)) {
    std::lock_guard lock(g_gpu_capture.mutex);
    g_gpu_capture.stats.inst_indirect_unlearned += gc_unlearned;
    if (args_uav) g_gpu_capture.stats.inst_indirect_args_uav += gc_count;
  }
  if (gc_start != std::chrono::steady_clock::time_point{}) {
    AddPerfBlockMs(kPerfBlockPoolIndGc, std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - gc_start).count());
  }
}

// ---------------------------------------------------------------------------
// Resource invalidation and retirement.

// Caller holds g_pool.mutex. Unmaps one draw key from its mesh; the mesh is
// retired (with its instances) once no draw key refers to it any more.
inline void InvalidatePoolMeshKey(uint64_t mesh_key) {
  g_pool.mesh_queued.erase(mesh_key);
  g_pool.failed_meshes.erase(mesh_key);
  g_pool.mesh_retry.erase(mesh_key);
  g_pool.alpha_keys.erase(mesh_key);
  g_pool.alpha_uv_requeued.erase(mesh_key);
  g_pool.alpha_source_done.erase(mesh_key);
  g_pool.albedo_retry_at.erase(mesh_key);
  g_pool.albedo_material_keys.erase(mesh_key);
  g_pool.albedo_planar_keys.erase(mesh_key);
  g_pool.albedo_multilayer_keys.erase(mesh_key);
  g_pool.albedo_static_keys.erase(mesh_key);
  g_pool.alpha_indirect_keys.erase(mesh_key);
  g_pool.wind_keys.erase(mesh_key);
  g_pool.wind_sway.erase(mesh_key);
  const auto key_source = g_pool.alpha_key_source.find(mesh_key);
  if (key_source != g_pool.alpha_key_source.end()) {
    const auto source = g_pool.alpha_sources.find(key_source->second);
    if (source != g_pool.alpha_sources.end()) {
      source->second.keys.erase(mesh_key);
      // No key uses the copy any more; a keyless copy (indirect draw) is held until its hold runs out.
      if (source->second.keys.empty()
          && (source->second.hold_until == 0u || g_state.frame.load() > source->second.hold_until)) {
        if (source->second.proxy.handle != 0u) g_pool.alpha_dead_proxies.push_back(source->second.proxy);
        UnlinkPoolAlphaTexture(key_source->second, source->second);
        ReleasePoolAlbedoBudget(source->second);
        g_pool.alpha_sources.erase(source);
      }
    }
    g_pool.alpha_key_source.erase(key_source);
  }
  g_pool.invalidated_keys.insert(mesh_key);
  // A queued mesh is forgotten; a copy of it still in flight is dropped when
  // read (no request with its serial is left).
  UnmapPoolMeshKey(mesh_key);
}

// A game write to a VB/IB that a captured or queued mesh comes from
// (diagnostic only): the mesh may no longer match the buffer's contents.
// Other buffers cost a bloom-filter test and no lock. Called from the game's
// own calls; the pool never makes graphics calls under its lock, so this
// cannot re-enter it.
inline void NotePoolBufferWrite(uint64_t handle) {
  const PoolCpuTimer write_timer{&g_perf_gate.block_us[kPerfBlockPoolWriteHooks]};
  if (handle == 0u || !PoolBloomTest(handle)) return;
  g_pool.write_events.tracked.fetch_add(1u, std::memory_order_relaxed);
  std::vector<uint64_t> gc_keys;
  {
    std::lock_guard<std::mutex> lock(g_pool.mutex);
    const auto it = g_pool.keys_by_resource.find(handle);
    if (it == g_pool.keys_by_resource.end()) return;
    if (g_gpu_capture.active.load(std::memory_order_relaxed)) gc_keys = it->second;
    g_pool.stats.tracked_buffer_writes += 1u;
    for (const uint64_t mesh_key : it->second) {
      const auto mesh = g_pool.mesh_by_key.find(mesh_key);
      if (mesh != g_pool.mesh_by_key.end() && mesh->second < g_pool.meshes.size()) {
        uint32_t& writes = g_pool.meshes[mesh->second].writes_after_capture;
        if (writes != UINT32_MAX) writes += 1u;
      }
      const auto request = g_pool.mesh_requests.find(mesh_key);
      if (request != g_pool.mesh_requests.end() && !request->second.written) {
        request->second.written = true;
        g_pool.stats.requests_written += 1u;
      }
    }
  }
  if (!gc_keys.empty()) InvalidateGpuCaptureKeys(gc_keys, false);
}

inline bool OnUpdateBufferRegionPool(
    reshade::api::device*, const void*, reshade::api::resource dest, uint64_t, uint64_t) {
  if (!CaptureActive()) return false;
  g_pool.write_events.update.fetch_add(1u, std::memory_order_relaxed);
  NotePoolBufferWrite(dest.handle);
  return false;
}

inline bool OnUpdateBufferRegionCommandPool(
    reshade::api::command_list*, const void*, reshade::api::resource dest, uint64_t, uint64_t) {
  if (!CaptureActive()) return false;
  g_pool.write_events.update_cmd.fetch_add(1u, std::memory_order_relaxed);
  NotePoolBufferWrite(dest.handle);
  return false;
}

inline void OnMapBufferRegionPool(
    reshade::api::device*, reshade::api::resource resource, uint64_t, uint64_t, reshade::api::map_access access, void**) {
  if (!CaptureActive()) return;
  g_pool.write_events.map.fetch_add(1u, std::memory_order_relaxed);
  if (access != reshade::api::map_access::read_only) NotePoolBufferWrite(resource.handle);
}

inline bool OnCopyBufferRegionPool(
    reshade::api::command_list*, reshade::api::resource, uint64_t, reshade::api::resource dest, uint64_t, uint64_t) {
  if (!CaptureActive()) return false;
  g_pool.write_events.copy_region.fetch_add(1u, std::memory_order_relaxed);
  NotePoolBufferWrite(dest.handle);
  return false;
}

inline bool OnCopyResourcePool(reshade::api::command_list*, reshade::api::resource, reshade::api::resource dest) {
  if (!CaptureActive()) return false;
  g_pool.write_events.copy_resource.fetch_add(1u, std::memory_order_relaxed);
  NotePoolBufferWrite(dest.handle);
  return false;
}

inline void OnDestroyResourcePool(reshade::api::device* device, reshade::api::resource resource) {
  (void)device;
  const PoolStageScope stage("buffer release");
  // A55: a reused handle must not find the old mirror (outside g_pool.mutex). A55 M3: a mirrored texture is a dead
  // texture for SyncLiveAlbedo too, so its slice-less mappings are dropped.
  const bool mirror_retired = RetireBindlessAlbedoMirror(resource.handle);
  std::vector<uint64_t> gc_keys;
  {
    std::lock_guard<std::mutex> lock(g_pool.mutex);
    if (!g_pool.indirect_refs.empty() && g_pool.indirect_refs.count(resource.handle) != 0u) {
      g_pool.indirect_dead.insert(resource.handle);
    }
    if (mirror_retired || g_pool.albedo_sliced_textures.count(resource.handle) != 0u) {
      g_pool.albedo_dead_textures.insert(resource.handle);
      g_pool.stats.albedo_dead_textures += 1u;
    }
    if (!g_pool.alpha_sources.empty()) {  // the destroyed texture's copy is no longer linked to it
      const auto link = g_pool.alpha_source_by_texture.find(resource.handle);
      if (link != g_pool.alpha_source_by_texture.end()) {
        const auto source_it = g_pool.alpha_sources.find(link->second);
        if (source_it != g_pool.alpha_sources.end()) {
          source_it->second.texture_dead = true;
          UnlinkPoolAlphaTexture(link->second, source_it->second);
        } else {
          g_pool.alpha_source_by_texture.erase(link);  // a stale link (no copy): nothing to free, and no throw in a destroy event
        }
      }
    }
    const auto it = g_pool.keys_by_resource.find(resource.handle);
    if (it == g_pool.keys_by_resource.end()) return;
    if (g_gpu_capture.active.load(std::memory_order_relaxed)) gc_keys = it->second;
    for (const uint64_t mesh_key : it->second) InvalidatePoolMeshKey(mesh_key);
    g_pool.keys_by_resource.erase(it);
    g_pool.stats.resource_invalidations += 1u;
  }
  if (!gc_keys.empty()) InvalidateGpuCaptureKeys(gc_keys, true);
}

// Caller holds g_pool.mutex. Removes instances admitted through invalidated
// draw keys and meshes no key refers to any more, renumbers mesh ids, and
// forgets observations of invalidated keys (a reused buffer handle must start
// from zero observations). Observations whose instance was removed through
// another key (content dedup) are re-armed so they can admit again.
inline void CompactPool() {
  if (g_pool.invalidated_keys.empty() && !g_pool.retire_pending) return;
  const std::unordered_set<uint64_t>& invalidated = g_pool.invalidated_keys;

  if (!invalidated.empty()) {
    const PoolCpuTimer observations_timer{&g_perf_gate.block_us[kPerfBlockCompactObservations]};
    for (auto it = g_pool.observations.begin(); it != g_pool.observations.end();) {
      if (invalidated.count(it->first.mesh_key) != 0u) {
        it = g_pool.observations.erase(it);
      } else {
        ++it;
      }
    }
  }

  // Mesh ids change only when a mesh retires; then instances and mesh_by_key are remapped too.
  bool any_retired = false;
  for (const WorldMesh& mesh : g_pool.meshes) any_retired = any_retired || mesh.live_keys == 0u;
  std::vector<uint32_t> remap;
  uint32_t retired_now = 0u;
  if (any_retired) {
    remap.assign(g_pool.meshes.size(), UINT32_MAX);
    std::vector<WorldMesh> meshes;
    meshes.reserve(g_pool.meshes.size());
    for (auto& mesh : g_pool.meshes) {
      if (mesh.live_keys == 0u) {
        g_pool.stats.meshes_retired += 1u;
        retired_now += 1u;
        g_pool.resight.Retire(mesh, g_state.frame.load());
        continue;
      }
      remap[mesh.mesh_id] = static_cast<uint32_t>(meshes.size());
      mesh.mesh_id = static_cast<uint32_t>(meshes.size());
      meshes.push_back(std::move(mesh));
    }
    g_pool.meshes = std::move(meshes);
  }
  const uint32_t frame = g_state.frame.load();
  if (retired_now >= kPoolMassRetireMeshes) {
    g_pool.stats.mass_retirements += 1u;
    g_pool.stats.last_mass_retire_frame = frame;
    g_pool.stats.last_mass_retire_meshes = retired_now;
    g_pool.map_change_frame = frame;
    g_pool.episode_serial += 1u;
    g_pool.episode_start_frame = frame;
    g_pool.episode_fresh_from = frame + 1u;
    g_pool.episode_reason = "map change";
    g_pool.map_sweep_budget_skips = g_pool.stats.skips[static_cast<size_t>(PoolSkip::BudgetFull)];
    g_pool.map_sweep_skip_frame = frame;
    for (auto& [key, schedule] : g_pool.schedule) schedule.next_frame = frame + 1u;
  }

  // Admitted keys are rebuilt when mesh ids changed or do not match the instances; otherwise the removed
  // instances' keys are erased in place (their mesh ids did not change).
  uint32_t removed = 0u;
  {
    const PoolCpuTimer instances_timer{&g_perf_gate.block_us[kPerfBlockCompactInstances]};
    const bool rebuild_keys = any_retired || g_pool.admitted_keys.size() != g_pool.instances.size();
    if (rebuild_keys) g_pool.admitted_keys.clear();
    size_t write = 0u;
    for (size_t read = 0u; read < g_pool.instances.size(); ++read) {
      WorldInstance& instance = g_pool.instances[read];
      uint32_t mesh_id = instance.mesh_id;
      if (any_retired) mesh_id = mesh_id < remap.size() ? remap[mesh_id] : UINT32_MAX;
      if (mesh_id == UINT32_MAX || invalidated.count(instance.mesh_key) != 0u) {
        g_pool.stats.instances_retired += 1u;
        removed += 1u;
        if (!rebuild_keys) g_pool.admitted_keys.erase(PoolAdmittedKey(instance.mesh_id, MatrixHash(instance.matrix, kPoolWorldFloats)));
        continue;
      }
      instance.mesh_id = mesh_id;
      if (rebuild_keys) g_pool.admitted_keys.insert(PoolAdmittedKey(mesh_id, MatrixHash(instance.matrix, kPoolWorldFloats)));
      if (write != read) g_pool.instances[write] = std::move(instance);
      write += 1u;
    }
    g_pool.instances.resize(write);
  }

  if (any_retired) {
    for (auto& [key, mesh_id] : g_pool.mesh_by_key) {
      (void)key;
      mesh_id = remap[mesh_id];
    }
    g_pool.mesh_by_signature.clear();
    for (const auto& mesh : g_pool.meshes) g_pool.mesh_by_signature.emplace(mesh.signature, mesh.mesh_id);
  }

  if (removed != 0u || g_pool.rearm_pending) {
    const PoolCpuTimer rearm_timer{&g_perf_gate.block_us[kPerfBlockCompactRearm]};
    for (auto& [key, observed] : g_pool.observations) {
      if (!observed.admitted) continue;
      const auto mesh_it = g_pool.mesh_by_key.find(key.mesh_key);
      if (mesh_it == g_pool.mesh_by_key.end() || g_pool.admitted_keys.count(PoolAdmittedKey(mesh_it->second, key.matrix_hash)) == 0u) {
        observed.admitted = false;
      }
    }
  }
  g_pool.rearm_pending = false;

  for (const uint64_t key : invalidated) g_pool.dynamic_keys.erase(key);
  // An alpha mesh keeps its flag and conflict only while an alpha key still maps to it.
  std::vector<bool> alpha_held(g_pool.meshes.size(), false);
  for (const auto& alpha_key : g_pool.alpha_keys) {
    const auto mesh_it = g_pool.mesh_by_key.find(alpha_key.first);
    if (mesh_it != g_pool.mesh_by_key.end() && mesh_it->second < alpha_held.size()) alpha_held[mesh_it->second] = true;
  }
  for (WorldMesh& mesh : g_pool.meshes) {
    if (mesh.alpha && !alpha_held[mesh.mesh_id]) {
      mesh.alpha = false;
      mesh.alpha_state = {};
    }
  }
  if (g_pool.dynamic_applied) {
    // A mesh stays flagged only while a moving key still maps to it (mesh_by_key is already remapped).
    std::vector<bool> held(g_pool.meshes.size(), false);
    for (const auto& [key, entry] : g_pool.dynamic_keys) {
      const auto mesh_it = g_pool.mesh_by_key.find(key);
      if (entry.moving_now && mesh_it != g_pool.mesh_by_key.end() && mesh_it->second < held.size()) held[mesh_it->second] = true;
    }
    for (WorldMesh& mesh : g_pool.meshes) {
      if (mesh.dynamic && !held[mesh.mesh_id]) {
        mesh.dynamic = false;
        g_pool.dynamic_flag_revision += 1u;
      }
    }
  }
  g_pool.invalidated_keys.clear();
  g_pool.retire_pending = false;
  BumpPoolRevision(PoolRevisionSource::Compact);
}

// ---------------------------------------------------------------------------
// Present-time work.

inline uint64_t PoolMeshSignature(const PoolDecodedMesh& mesh) {
  uint64_t hash = 1469598103934665603ull;
  for (const auto& position : mesh.positions) {
    for (const float value : position) {
      uint32_t bits = 0u;
      std::memcpy(&bits, &value, sizeof(bits));
      hash = PoolMix(hash, bits);
    }
  }
  for (const auto& uv : mesh.uvs) {
    for (const float value : uv) {
      uint32_t bits = 0u;
      std::memcpy(&bits, &value, sizeof(bits));
      hash = PoolMix(hash, bits);
    }
  }
  for (const auto& triangle : mesh.triangles) {
    hash = PoolMix(hash, triangle[0]);
    hash = PoolMix(hash, triangle[1]);
    hash = PoolMix(hash, triangle[2]);
  }
  return PoolMix(hash, mesh.positions.size());
}

// Caller holds g_pool.mutex. Adds one decoded mesh, or maps the key to an
// existing mesh with the same content, and admits the instances waiting for
// it. Returns what happened, for the log.
inline const char* ApplyPoolMesh(
    uint64_t mesh_key, uint32_t vs_hash, PoolDecodedMesh& mesh, const PoolMeshRequest* origin = nullptr) {
  if (g_pool.mesh_by_key.count(mesh_key) != 0u) return "already captured";

  const char* outcome = "added";
  uint32_t mesh_id = 0u;
  const uint64_t geometry_signature = PoolMeshSignature(mesh);
  uint64_t signature = geometry_signature;
  const auto alpha_key = g_pool.alpha_keys.find(mesh_key);
  const bool alpha_identity = alpha_key != g_pool.alpha_keys.end() && alpha_key->second.material.view != 0u;
  if (alpha_identity) {  // keys with different alpha materials are different meshes
    const PoolAlphaMaterial& material = alpha_key->second.material;
    signature = PoolMix(signature, material.view);
    for (const float value : {material.threshold, material.scroll[0], material.scroll[1]}) {
      uint32_t bits = 0u;
      std::memcpy(&bits, &value, sizeof(bits));
      signature = PoolMix(signature, bits);
    }
    signature = PoolMix(signature, material.swizzle);
  }
  const auto signature_it = g_pool.mesh_by_signature.find(signature);
  if (signature_it != g_pool.mesh_by_signature.end()) {
    mesh_id = signature_it->second;
    g_pool.stats.mesh_dedup += 1u;
    outcome = "merged (same content)";
    // A62 M2: a camera decode merged onto a light-pass mesh without NORMAL0 hands it its normals.
    WorldMesh& existing = g_pool.meshes[mesh_id];
    if (existing.normals.empty() && !existing.dynamic && !existing.alpha && mesh.normals.size() == existing.positions.size()) {
      existing.normals = std::move(mesh.normals);
      g_pool.stats.normal_refresh_pool += 1u;
      g_pool.uv_refreshed_uids.insert(existing.uid);
    }
  } else {
    if (alpha_identity) g_pool.stats.alpha_identity_meshes += 1u;
    if (g_pool.meshes.size() >= kPoolMaxMeshes) {
      g_pool.stats.mesh_cap_drops += 1u;
      g_pool.failed_meshes[mesh_key] = PoolMeshFailure{.reason = "dropped (mesh cap)", .vs_hash = vs_hash,
                                                       .frame = g_state.frame.load(), .logged = true};
      return "dropped (mesh cap)";
    }
    WorldMesh world_mesh;
    world_mesh.mesh_key = mesh_key;
    world_mesh.uid = g_pool.next_mesh_uid++;
    world_mesh.mesh_id = static_cast<uint32_t>(g_pool.meshes.size());
    world_mesh.source_vs_hash = vs_hash;
    world_mesh.signature = signature;
    world_mesh.triangle_count = static_cast<uint32_t>(mesh.triangles.size());
    world_mesh.capture_frame = g_state.frame.load();
    if (origin != nullptr) {
      world_mesh.source_vb = origin->draw.vb.handle;
      world_mesh.source_ib = origin->draw.ib.handle;
      world_mesh.from_indirect = origin->from_indirect;
      world_mesh.writes_after_capture = origin->written ? 1u : 0u;
      world_mesh.captures = origin->captures;
      world_mesh.verified = origin->verified;
      world_mesh.admitted_by_retry = g_pool.mesh_retry.count(mesh_key) != 0u;
      world_mesh.source_vb_usage = origin->draw.vb_usage;
      world_mesh.source_vb_flags = origin->draw.vb_flags;
      world_mesh.source_ib_usage = origin->draw.ib_usage;
      world_mesh.source_ib_flags = origin->draw.ib_flags;
    }
    std::memcpy(world_mesh.bbox_min, mesh.bbox_min.data(), sizeof(float) * 3u);
    std::memcpy(world_mesh.bbox_max, mesh.bbox_max.data(), sizeof(float) * 3u);
    world_mesh.positions = std::move(mesh.positions);
    world_mesh.uvs = std::move(mesh.uvs);
    world_mesh.normals = std::move(mesh.normals);
    const bool static_mesh = alpha_key == g_pool.alpha_keys.end() && g_pool.dynamic_keys.count(mesh_key) == 0u;
    if (static_mesh && world_mesh.normals.size() == world_mesh.positions.size() && !world_mesh.normals.empty()) {
      g_pool.stats.normals_vb += 1u;
    } else if (static_mesh && !world_mesh.positions.empty() && !mesh.triangles.empty()) {
      // A63 M2: angle-weighted smooth normals. Decoded vertices keep the source index split, so authored hard
      // creases (split vertices) stay hard; only shared indices are smoothed.
      std::vector<std::array<float, 3>> accumulated(world_mesh.positions.size(), {0.f, 0.f, 0.f});
      for (const auto& triangle : mesh.triangles) {
        if (triangle[0] >= accumulated.size() || triangle[1] >= accumulated.size() || triangle[2] >= accumulated.size()) continue;
        const std::array<float, 3>* corners[3] = {&world_mesh.positions[triangle[0]], &world_mesh.positions[triangle[1]],
                                                  &world_mesh.positions[triangle[2]]};
        float edges[3][3] = {};
        for (int e = 0; e < 3; ++e) {
          for (int c = 0; c < 3; ++c) edges[e][c] = (*corners[(e + 1) % 3])[c] - (*corners[e])[c];
        }
        const float face[3] = {edges[0][1] * edges[2][2] - edges[0][2] * edges[2][1],
                               edges[0][2] * edges[2][0] - edges[0][0] * edges[2][2],
                               edges[0][0] * edges[2][1] - edges[0][1] * edges[2][0]};
        const float face_length = std::sqrt(face[0] * face[0] + face[1] * face[1] + face[2] * face[2]);
        if (!(face_length > 1e-20f) || !std::isfinite(face_length)) continue;
        for (int v = 0; v < 3; ++v) {
          // Corner v lies between outgoing edge v and incoming edge v-1 (reversed).
          const float* outgoing = edges[v];
          const float* incoming = edges[(v + 2) % 3];
          const float dot = -(outgoing[0] * incoming[0] + outgoing[1] * incoming[1] + outgoing[2] * incoming[2]);
          const float lengths = std::sqrt((outgoing[0] * outgoing[0] + outgoing[1] * outgoing[1] + outgoing[2] * outgoing[2])
                                          * (incoming[0] * incoming[0] + incoming[1] * incoming[1] + incoming[2] * incoming[2]));
          if (!(lengths > 1e-20f)) continue;
          const float angle = std::acos((std::clamp)(dot / lengths, -1.f, 1.f));
          std::array<float, 3>& target = accumulated[triangle[v]];
          for (int c = 0; c < 3; ++c) target[c] += face[c] * (angle / face_length);
        }
      }
      world_mesh.normals.clear();
      world_mesh.normals.reserve(accumulated.size());
      for (const auto& normal : accumulated) world_mesh.normals.push_back(PackOctNormal(normal.data()));
      g_pool.stats.normals_cpu_smooth += 1u;
    }
    world_mesh.uv_slot = origin != nullptr ? origin->uv.slot : 0u;
    world_mesh.indices.reserve(mesh.triangles.size() * 3u);
    for (const auto& triangle : mesh.triangles) {
      world_mesh.indices.push_back(triangle[0]);
      world_mesh.indices.push_back(triangle[1]);
      world_mesh.indices.push_back(triangle[2]);
    }
    mesh_id = world_mesh.mesh_id;
    g_pool.meshes.push_back(std::move(world_mesh));
    g_pool.resight.Sight(g_pool.meshes.back(), g_state.frame.load(), origin != nullptr ? g_state.frame.load() - origin->queued_frame : 0u);
    if (g_pool.meshes.back().admitted_by_retry) g_pool.stats.meshes_admitted_by_retry += 1u;
    g_pool.mesh_by_signature.emplace(signature, mesh_id);
    BumpPoolRevision(PoolRevisionSource::NewMesh);
  }
  g_pool.meshes[mesh_id].live_keys += 1u;
  g_pool.mesh_by_key[mesh_key] = mesh_id;
  const auto dynamic = g_pool.dynamic_keys.find(mesh_key);
  if (dynamic != g_pool.dynamic_keys.end()) ApplyPoolDynamicKey(mesh_key, dynamic->second);  // seen moving before its capture
  if (alpha_key != g_pool.alpha_keys.end()) MarkPoolMeshAlpha(mesh_id, alpha_key->second);  // alpha before its capture
  AdmitPendingInstancesForMesh(mesh_key, mesh_id);
  return outcome;
}

// Index read: the draw's indices with the base vertex applied, and the
// vertex range they cover. Returns nullptr on success, else why the mesh
// cannot be captured.
inline const char* DecodePoolMeshIndices(
    const uint8_t* bytes,
    uint64_t size,
    uint32_t index_size,
    uint32_t index_count,
    int32_t vertex_offset,
    uint32_t stride,
    std::vector<uint32_t>* indices,
    uint32_t* min_vertex,
    uint32_t* max_vertex,
    uint32_t* raw_min,
    uint32_t* raw_max,
    uint32_t* first_raw) {
  if (index_size != 2u && index_size != 4u) return "unsupported index size";
  if (size < static_cast<uint64_t>(index_count) * index_size) return "index copy shorter than the draw";
  indices->clear();
  indices->reserve(index_count);
  int64_t lowest = INT64_MAX;
  int64_t highest = -1;
  uint32_t raw_lowest = UINT32_MAX;
  uint32_t raw_highest = 0u;
  for (uint32_t i = 0; i < index_count; ++i) {
    uint32_t raw = 0u;
    if (index_size == 2u) {
      uint16_t value = 0u;
      std::memcpy(&value, bytes + static_cast<size_t>(i) * 2u, sizeof(value));
      raw = value;
    } else {
      std::memcpy(&raw, bytes + static_cast<size_t>(i) * 4u, sizeof(raw));
    }
    const int64_t absolute = static_cast<int64_t>(raw) + vertex_offset;
    if (i < kPoolFirstRawCount) first_raw[i] = raw;
    raw_lowest = (std::min)(raw_lowest, raw);
    raw_highest = (std::max)(raw_highest, raw);
    if (absolute < 0 || absolute > static_cast<int64_t>(UINT32_MAX - 1u)) return "index outside the vertex buffer";
    indices->push_back(static_cast<uint32_t>(absolute));
    lowest = (std::min)(lowest, absolute);
    highest = (std::max)(highest, absolute);
  }
  if (highest < 0) return "no indices";
  *min_vertex = static_cast<uint32_t>(lowest);
  *max_vertex = static_cast<uint32_t>(highest);
  *raw_min = raw_lowest;
  *raw_max = raw_highest;
  if (static_cast<uint64_t>(highest - lowest + 1) * stride > kPoolMeshSlotBytes) {
    return "vertex range larger than the mesh staging";
  }
  return nullptr;
}

// Vertex read: `bytes` starts at vertex min_vertex. Positions of the vertices
// the indices use, remapped in first-use order, and the triangles.
inline const char* DecodePoolMeshVertices(
    const uint8_t* bytes,
    uint64_t size,
    uint32_t stride,
    int32_t pos_offset,
    reshade::api::format pos_format,
    int32_t uv_offset,
    reshade::api::format uv_format,
    int32_t normal_offset,
    reshade::api::format normal_format,
    bool normal_in_uv_bytes,  // NORMAL0 is in the TEXCOORD0 stream (uv_bytes, uv_stride)
    const std::vector<uint32_t>& indices,
    uint32_t min_vertex,
    uint32_t max_vertex,
    PoolDecodedMesh* mesh,
    const uint8_t* uv_bytes = nullptr,  // a TEXCOORD0 stream of its own (uv_offset is its offset): null = in `bytes`
    uint64_t uv_size = 0u,
    uint32_t uv_stride = 0u) {
  namespace scene = renodx::utils::scene;
  if (uv_bytes == nullptr) {
    uv_bytes = bytes;
    uv_size = size;
    uv_stride = stride;
  }
  const scene::FormatInfo* info = scene::FindFormatInfo(pos_format);
  if (info == nullptr) return "unsupported position format";
  if (max_vertex < min_vertex || pos_offset < 0) return "bad vertex range";
  const uint64_t vertex_count = static_cast<uint64_t>(max_vertex) - min_vertex + 1u;
  if (size < (vertex_count - 1u) * stride + static_cast<uint64_t>(pos_offset) + info->byte_size) {
    return "vertex copy shorter than the range";
  }
  std::vector<uint32_t> remap(static_cast<size_t>(vertex_count), UINT32_MAX);
  mesh->positions.clear();
  mesh->uvs.clear();
  const scene::FormatInfo* uv_info = uv_offset >= 0 ? scene::FindFormatInfo(uv_format) : nullptr;
  const uint64_t uv_end = uv_info != nullptr ? static_cast<uint64_t>(uv_offset) + uv_info->byte_size : 0u;
  if (uv_end > uv_stride || uv_size < (vertex_count - 1u) * uv_stride + uv_end) uv_info = nullptr;  // UVs the copy does not hold
  mesh->normals.clear();
  const uint8_t* normal_stream = normal_in_uv_bytes ? uv_bytes : bytes;
  const uint64_t normal_stream_size = normal_in_uv_bytes ? uv_size : size;
  const uint32_t normal_stride = normal_in_uv_bytes ? uv_stride : stride;
  const uint64_t normal_end = normal_offset >= 0 ? static_cast<uint64_t>(normal_offset) + PoolNormalFormatBytes(normal_format) : 0u;
  const bool has_normals = normal_offset >= 0 && normal_end <= normal_stride
                           && normal_stream_size >= (vertex_count - 1u) * normal_stride + normal_end;
  mesh->triangles.clear();
  mesh->triangles.reserve(indices.size() / 3u);
  for (size_t i = 0; i + 2u < indices.size(); i += 3u) {
    std::array<uint32_t, 3> triangle = {0u, 0u, 0u};
    for (size_t k = 0; k < 3u; ++k) {
      const uint32_t absolute = indices[i + k];
      if (absolute < min_vertex || absolute > max_vertex) return "index outside the vertex range";
      uint32_t& fresh = remap[absolute - min_vertex];
      if (fresh == UINT32_MAX) {
        float position[4] = {};
        const uint8_t* vertex = bytes + static_cast<uint64_t>(absolute - min_vertex) * stride + pos_offset;
        if (!scene::DecodeAttribute(vertex, *info, position) || !std::isfinite(position[0])
            || !std::isfinite(position[1]) || !std::isfinite(position[2])) {
          return "vertex position not decodable";
        }
        fresh = static_cast<uint32_t>(mesh->positions.size());
        mesh->positions.push_back({position[0], position[1], position[2]});
        if (has_normals) {
          const uint8_t* normal_bytes = normal_stream + static_cast<uint64_t>(absolute - min_vertex) * normal_stride + normal_offset;
          float normal[3] = {};
          for (uint32_t k = 0u; k < 3u; ++k) {
            switch (normal_format) {
              case reshade::api::format::r16g16b16a16_unorm: {
                uint16_t value = 0u;
                std::memcpy(&value, normal_bytes + 2u * k, sizeof(value));
                normal[k] = 2.f * (static_cast<float>(value) / 65535.f) - 1.f;
                break;
              }
              case reshade::api::format::r8g8b8a8_unorm:
                normal[k] = 2.f * (static_cast<float>(normal_bytes[k]) / 255.f) - 1.f;
                break;
              case reshade::api::format::r10g10b10a2_unorm: {
                uint32_t packed = 0u;
                std::memcpy(&packed, normal_bytes, sizeof(packed));
                normal[k] = 2.f * (static_cast<float>((packed >> (10u * k)) & 0x3FFu) / 1023.f) - 1.f;
                break;
              }
              case reshade::api::format::r16g16b16a16_float: {
                uint16_t bits = 0u;
                std::memcpy(&bits, normal_bytes + 2u * k, sizeof(bits));
                normal[k] = scene::HalfToFloat(bits);
                break;
              }
              case reshade::api::format::r16g16b16a16_snorm: {
                int16_t value = 0;
                std::memcpy(&value, normal_bytes + 2u * k, sizeof(value));
                normal[k] = (std::max)(static_cast<float>(value) / 32767.f, -1.f);
                break;
              }
              case reshade::api::format::r8g8b8a8_snorm:
                normal[k] = (std::max)(static_cast<float>(static_cast<int8_t>(normal_bytes[k])) / 127.f, -1.f);
                break;
              default:
                std::memcpy(&normal[k], normal_bytes + 4u * k, sizeof(float));
                break;
            }
          }
          mesh->normals.push_back(PackOctNormal(normal));
        }
        if (uv_info != nullptr) {
          float uv[4] = {};
          const uint8_t* uv_vertex = uv_bytes + static_cast<uint64_t>(absolute - min_vertex) * uv_stride + uv_offset;
          if (scene::DecodeAttribute(uv_vertex, *uv_info, uv) && std::isfinite(uv[0]) && std::isfinite(uv[1])) {
            mesh->uvs.push_back({uv[0], uv[1]});
          }
        }
      }
      triangle[k] = fresh;
    }
    mesh->triangles.push_back(triangle);
  }
  if (mesh->positions.empty()) return "no vertices decoded";
  if (mesh->uvs.size() != mesh->positions.size()) mesh->uvs.clear();
  mesh->bbox_min = mesh->positions[0];
  mesh->bbox_max = mesh->positions[0];
  for (const auto& position : mesh->positions) {
    for (int k = 0; k < 3; ++k) {
      mesh->bbox_min[k] = (std::min)(mesh->bbox_min[k], position[k]);
      mesh->bbox_max[k] = (std::max)(mesh->bbox_max[k], position[k]);
    }
  }
  if (mesh->bbox_min == mesh->bbox_max) return "decoded bounding box is degenerate";
  return nullptr;
}

// Writes the switch states to ReShade.log while "Log mesh captures" is on, so
// a log shows which pool stages were running before a crash.
inline void LogPoolSwitches() {
  if (!g_pool.log_captures.load(std::memory_order_relaxed)) return;
  const auto on = [](const std::atomic_bool& value) { return value.load(std::memory_order_relaxed) ? "on" : "off"; };
  pool_log::i("falcom_world::pool: frame ", g_state.frame.load(), " switches: pool scan ", on(g_pool.scan_active),
                        ", capture meshes ", on(g_pool.capture_meshes), ", scan indirect draws ", on(g_pool.scan_indirect),
                        ", verify mesh captures ", on(g_pool.verify_meshes), ", legacy scale limits ",
                        on(g_pool.legacy_scale), ", keep moving objects out ", on(g_pool.exclude_moving),
                        ", follow moving objects ", on(g_pool.follow_moving), ", retry unstable meshes ", on(g_pool.retry_unstable), ", alpha foliage ", on(g_pool.alpha_foliage),
                        ", alpha indirect source ", on(g_pool.alpha_indirect_source), ", alpha wind opaque ", on(g_pool.alpha_wind_opaque));
}

// Short text for how a VB/IB was created (reshade::api resource_usage /
// resource_flags bits): heap kind plus the GPU-writable bind flags.
inline std::string PoolBufferText(uint32_t usage, uint32_t flags) {
  using reshade::api::resource_flags;
  using reshade::api::resource_usage;
  std::string text = (flags & static_cast<uint32_t>(resource_flags::immutable)) != 0u ? "immutable"
                     : (flags & static_cast<uint32_t>(resource_flags::dynamic)) != 0u ? "dynamic"
                                                                                       : "default";
  if ((usage & static_cast<uint32_t>(resource_usage::unordered_access)) != 0u) text += "+uav";
  if ((usage & static_cast<uint32_t>(resource_usage::stream_output)) != 0u) text += "+stream_out";
  if ((usage & static_cast<uint32_t>(resource_usage::shader_resource)) != 0u) text += "+srv";
  return text;
}

// Caller holds g_pool.mutex. The first triangle whose corners moved between two captures, and how many did.
inline void ComparePoolMeshes(
    const PoolDecodedMesh& previous, const PoolDecodedMesh& current, size_t* first, size_t* differing) {
  const size_t triangles = (std::min)(previous.triangles.size(), current.triangles.size());
  for (size_t t = 0; t < triangles; ++t) {
    for (int k = 0; k < 3; ++k) {
      // UVs are compared only when both captures have them: a capture without UVs is not a difference.
      const bool uv_differs = !previous.uvs.empty() && !current.uvs.empty()
                              && previous.uvs[previous.triangles[t][k]] != current.uvs[current.triangles[t][k]];
      if (previous.positions[previous.triangles[t][k]] != current.positions[current.triangles[t][k]] || uv_differs) {
        if (*first == SIZE_MAX) *first = t;
        *differing += 1u;
        break;
      }
    }
  }
}

// One line for ReShade.log: where two captures of a mesh differ.
inline std::string DescribePoolMeshMismatch(
    const PoolMeshRequest& request, const PoolDecodedMesh& current, uint64_t index_signature, uint32_t frame,
    size_t first, size_t differing) {
  namespace log_utils = renodx::utils::log;
  const PoolDecodedMesh& previous = request.previous;
  const DrawRecord& draw = request.draw;
  std::string line = log_utils::BuildString(
      "falcom_world::pool: mesh ", log_utils::AsHex(request.mesh_key), " vs ", log_utils::AsHex(request.vs_hash),
      " capture ", request.captures, " differs from the previous one (frames ", request.previous_frame, " -> ", frame,
      ") | triangles ", previous.triangles.size(), " -> ", current.triangles.size(), ", vertices ",
      previous.positions.size(), " -> ", current.positions.size(), ", differing triangles ", differing,
      ", first at ", first == SIZE_MAX ? -1 : static_cast<int64_t>(first), ", indices ",
      request.previous_index_signature == index_signature ? "same" : "differ", ", vertex range ",
      request.previous_min_vertex, "..", request.previous_max_vertex, " -> ", request.min_vertex, "..",
      request.max_vertex, " | queued by ", request.from_indirect ? "indirect" : "direct", " draw; indices copied at frame ",
      request.indices_frame, " by ", request.indices_served_indirect ? "indirect" : "direct", " draw from offset ",
      request.indices_source_offset, " (mod 16: ", request.indices_source_offset % 16u, "), vertices at frame ",
      request.vertices_frame, " by ", request.vertices_served_indirect ? "indirect" : "direct", " draw from offset ",
      request.vertices_source_offset, " (mod 16: ", request.vertices_source_offset % 16u, ")",
      " | previous capture: indices from offset ", request.previous_indices_source_offset, ", vertices from offset ",
      request.previous_vertices_source_offset, " | vb ", log_utils::AsPtr(draw.vb.handle), " ", PoolBufferText(draw.vb_usage, draw.vb_flags), " stride ",
      draw.vb_stride, " offset ", draw.vb_offset, " | ib ", log_utils::AsPtr(draw.ib.handle), " ",
      PoolBufferText(draw.ib_usage, draw.ib_flags), " first index ", draw.first_index, " count ", draw.index_count,
      " base vertex ", draw.vertex_offset, " | written ", request.written, ", tracked buffer writes ", g_pool.stats.tracked_buffer_writes, ", requests written ", g_pool.stats.requests_written);
  if (first != SIZE_MAX) {
    const auto& a = previous.triangles[first];
    const auto& b = current.triangles[first];
    line += log_utils::BuildString(
        " | triangle ", first, " was (", previous.positions[a[0]][0], ", ", previous.positions[a[0]][1], ", ",
        previous.positions[a[0]][2], ") (", previous.positions[a[1]][0], ", ", previous.positions[a[1]][1], ", ",
        previous.positions[a[1]][2], ") (", previous.positions[a[2]][0], ", ", previous.positions[a[2]][1], ", ",
        previous.positions[a[2]][2], "), now (", current.positions[b[0]][0], ", ", current.positions[b[0]][1], ", ",
        current.positions[b[0]][2], ") (", current.positions[b[1]][0], ", ", current.positions[b[1]][1], ", ",
        current.positions[b[1]][2], ") (", current.positions[b[2]][0], ", ", current.positions[b[2]][1], ", ",
        current.positions[b[2]][2], ")");
  }
  if (request.staging.poisoned) {
    line += log_utils::BuildString(" | staging: slot ", request.staging.slot, " copy ", request.staging.ordinal,
                                   " at offset ", request.staging.staging_offset, " copied ", request.staging.copied,
                                   " (begin mod 16 ", request.staging.begin_mod16, "), poison words ",
                                   request.staging.sentinel_words, " (head ", request.staging.sentinel_head, " of ",
                                   request.staging.head_words, "), head ", request.staging.head_class);
  }
  return line;
}

// Content hash of a capture's absolute indices (mismatch diagnostics).
inline uint64_t PoolIndexSignature(const std::vector<uint32_t>& indices) {
  uint64_t hash = 1469598103934665603ull;
  for (const uint32_t index : indices) hash = PoolMix(hash, index);
  return PoolMix(hash, indices.size());
}

// Caller holds g_pool.mutex. A complete capture of a queued mesh: applied
// when verification is off or it matches the previous capture; otherwise it
// becomes the previous capture and the mesh is captured again, up to
// kPoolMeshMaxCaptures. Returns the outcome for the log.
inline const char* ApplyOrVerifyPoolMesh(
    std::unordered_map<uint64_t, PoolMeshRequest>::iterator request,
    PoolDecodedMesh& mesh,
    uint64_t index_signature,
    uint32_t frame,
    std::vector<std::string>* warning_lines) {
  PoolMeshRequest& queued = request->second;
  queued.captures += 1u;
  const uint64_t signature = PoolMeshSignature(mesh);
  size_t first = SIZE_MAX;
  size_t differing = 0u;
  if (queued.has_previous) ComparePoolMeshes(queued.previous, mesh, &first, &differing);
  if (queued.records.size() < kPoolMeshMaxCaptures) {
    PoolCaptureRecord& record = queued.records.emplace_back();
    record.frame = frame;
    record.indices_frame = queued.indices_frame;
    record.vertices_frame = queued.vertices_frame;
    record.indices_served_indirect = queued.indices_served_indirect;
    record.vertices_served_indirect = queued.vertices_served_indirect;
    record.indices_source_offset = queued.indices_source_offset;
    record.vertices_source_offset = queued.vertices_source_offset;
    record.min_vertex = queued.min_vertex;
    record.max_vertex = queued.max_vertex;
    record.indices_raw_hash = queued.indices_raw_hash;
    record.vertices_raw_hash = queued.vertices_raw_hash;
    record.signature = signature;
    record.index_signature = index_signature;
    record.written = queued.written;
    record.staging = queued.staging;
    record.vertices = static_cast<uint32_t>(mesh.positions.size());
    record.triangles = static_cast<uint32_t>(mesh.triangles.size());
    record.first_diff_triangle = first == SIZE_MAX ? -1 : static_cast<int64_t>(first);
    record.differing_triangles = differing;
    if (first != SIZE_MAX) {
      for (int k = 0; k < 3; ++k) {
        for (int c = 0; c < 3; ++c) {
          record.before[k * 3 + c] = queued.previous.positions[queued.previous.triangles[first][k]][c];
          record.after[k * 3 + c] = mesh.positions[mesh.triangles[first][k]][c];
        }
      }
    }
  }
  const bool verify = g_pool.verify_meshes.load(std::memory_order_relaxed);
  if (!verify || (queued.has_previous && queued.previous_signature == signature)) {
    if (verify) {
      g_pool.stats.mesh_verified += 1u;
      queued.verified = true;
    }
    const char* outcome = ApplyPoolMesh(queued.mesh_key, queued.vs_hash, mesh, &queued);
    g_pool.mesh_requests.erase(request);
    return outcome;
  }
  const bool mismatch = queued.has_previous;
  if (mismatch) {
    g_pool.stats.mesh_capture_mismatches += 1u;
    g_pool.families[queued.vs_hash].mesh_mismatches += 1u;
    if (g_pool.mismatch_meshes.size() < kPoolMismatchMaxMeshes || g_pool.mismatch_meshes.count(queued.mesh_key) != 0u) {
      PoolMeshMismatch& entry = g_pool.mismatch_meshes[queued.mesh_key];
      entry.draw_frame = queued.draw.frame;
      entry.draw_serial = queued.draw.serial;
      entry.history = queued.records;
    }
    if (g_pool.mismatch_lines_logged < kPoolMismatchLogLines && warning_lines != nullptr) {
      g_pool.mismatch_lines_logged += 1u;
      warning_lines->push_back(DescribePoolMeshMismatch(queued, mesh, index_signature, frame, first, differing));
    }
  }
  if (queued.captures >= kPoolMeshMaxCaptures && g_pool.retry_unstable.load(std::memory_order_relaxed)) {
    PoolMeshRetry& retry = g_pool.mesh_retry[queued.mesh_key];
    if (retry.rounds < kPoolMeshRetryRounds) {
      // Another round: the request leaves the queue until next_frame.
      retry.rounds += 1u;
      retry.next_frame = frame + kPoolMeshRetryFrames;
      g_pool.stats.mesh_retries += 1u;
      g_pool.mesh_queued.erase(queued.mesh_key);
      g_pool.mesh_requests.erase(request);
      return "unstable: captured again after 180 frames";
    }
  }
  if (queued.captures >= kPoolMeshMaxCaptures) {
    g_pool.stats.mesh_unstable += 1u;
    g_pool.families[queued.vs_hash].mesh_unstable += 1u;
    FailPoolMesh(request, "unstable: no two captures in a row decode to the same mesh");
    return "unstable: no two captures in a row decode to the same mesh";
  }
  queued.previous = std::move(mesh);
  queued.previous_signature = signature;
  queued.previous_index_signature = index_signature;
  queued.previous_frame = frame;
  queued.previous_min_vertex = queued.min_vertex;
  queued.previous_max_vertex = queued.max_vertex;
  queued.previous_indices_source_offset = queued.indices_source_offset;
  queued.previous_vertices_source_offset = queued.vertices_source_offset;
  queued.has_previous = true;
  queued.phase = PoolMeshPhase::Indices;
  queued.indices.clear();
  queued.vertex_bytes.clear();
  queued.in_flight = false;
  queued.last_frame = frame;
  AddPoolMeshWaiting(queued);
  return mismatch ? "differs from the previous capture, capturing again" : "captured, verifying with a second capture";
}

// Caller holds g_pool.mutex. A UV refresh only fills the existing mesh's missing UVs (atlas draws) and NORMAL0
// normals (A62 M2) when the decoded vertices match it at both ends; it never changes the mesh's key, uid,
// positions, indices or BLAS. A refused over-cap refresh (uv stream skipped) is not a mismatch: it stays retryable.
inline const char* ApplyPoolUvRefresh(
    std::unordered_map<uint64_t, PoolMeshRequest>::iterator request, const PoolDecodedMesh& decoded,
    bool over_cap = false) {
  const PoolMeshRequest& queued = request->second;
  const auto mesh_it = g_pool.mesh_by_key.find(queued.mesh_key);
  bool accepted = mesh_it != g_pool.mesh_by_key.end();
  if (accepted) {
    const WorldMesh& mesh = g_pool.meshes[mesh_it->second];
    const auto close = [](const std::array<float, 3>& a, const std::array<float, 3>& b) {
      for (int c = 0; c < 3; ++c) {
        if (std::abs(a[c] - b[c]) > 1e-5f) return false;
      }
      return true;
    };
    const bool fills_uvs = queued.refresh_uvs && mesh.uvs.empty() && decoded.uvs.size() == decoded.positions.size();
    const bool fills_normals = mesh.normals.empty() && decoded.normals.size() == decoded.positions.size();
    accepted = decoded.positions.size() == mesh.positions.size() && (fills_uvs || fills_normals)
               && !decoded.positions.empty()
               && close(decoded.positions.front(), mesh.positions.front())
               && close(decoded.positions.back(), mesh.positions.back());
    if (accepted) {
      WorldMesh& target = g_pool.meshes[mesh_it->second];
      if (fills_uvs) target.uvs = decoded.uvs;
      if (fills_normals) {
        target.normals = decoded.normals;
        g_pool.stats.normal_refresh_pool += 1u;
      }
      g_pool.uv_refreshed_uids.insert(mesh.uid);
    }
  }
  if (!accepted && !over_cap) {
    g_pool.stats.uv_refresh_mismatch += 1u;
    g_pool.stats.uv_refresh_mismatch_vertices += 1u;
  }
  g_pool.uv_refresh_requests.erase(request);
  return accepted ? "uvs refreshed" : "uv refresh discarded (vertices differ)";
}

struct PoolResolvedCopy {
  bool verified = false;
  int32_t gpu_base = 0;
  size_t first_world = 0u;  // index into the parsed world list
  uint32_t count = 0u;      // elements parsed
  uint32_t args[5] = {};    // indirect: index_count, instance_count, first_index, vertex_offset, first_instance
};

// One mesh copy being read: what decoding needs from its request (taken when
// the slot is read, so decoding runs without the lock) and the result.
struct PoolMeshJob {
  PoolMeshCopy copy;
  bool queued = false;     // a request with this serial existed when the slot was read
  bool uv_refresh = false;  // this request can only fill UVs of an existing mesh
  uint32_t index_size = 0u;
  uint32_t index_count = 0u;
  int32_t vertex_offset = 0;
  uint32_t stride = 0u;
  int32_t pos_offset = 0;
  reshade::api::format pos_format = reshade::api::format::unknown;
  int32_t uv_offset = -1;
  reshade::api::format uv_format = reshade::api::format::unknown;
  int32_t normal_offset = -1;
  reshade::api::format normal_format = reshade::api::format::unknown;
  bool normal_in_uv_stream = false;
  PoolUvStream uv;                    // uv read: the stream (buffer 0: none)
  std::vector<uint8_t> vertex_bytes;  // uv read: the vertex read, moved from the request
  std::vector<uint32_t> indices;  // index read: output; vertex read: moved from the request
  uint32_t min_vertex = 0u;
  uint32_t max_vertex = 0u;
  uint32_t raw_index_min = 0u;  // raw index values, before the base vertex (index read)
  uint32_t raw_index_max = 0u;
  uint32_t first_raw[kPoolFirstRawCount] = {};
  uint64_t raw_hash = 0u;  // FNV of the first 4 KiB of the bytes read
  PoolStagingDiag staging;
  const char* error = nullptr;
  PoolDecodedMesh mesh;
};

// Caller holds g_pool.mutex. Says where a copy's head bytes came from (poison_staging):
// the poison word (the copy did not write them), or a head read from this slot in an
// earlier cycle at the same or another offset, or in this cycle. Then remembers the head.
inline void ClassifyPoolStagingHead(PoolStagingDiag& diag, uint64_t mesh_key, uint64_t cycle) {
  std::vector<PoolResidue>& table = g_pool.residue[diag.slot];
  if (diag.head_words != 0u && diag.sentinel_head == diag.head_words) {
    diag.head_class = "sentinel";
  } else {
    // 5: this mesh's own head (expected: the mesh is copied again); 4: another mesh's head at the same
    // offset in the previous cycle; 3: another offset, previous cycle; 2: same cycle. Other meshes' heads are
    // only called stale when the mesh itself is not the match.
    uint32_t best = 0u;
    for (const PoolResidue& entry : table) {
      if (entry.head_hash != diag.head_hash) continue;
      uint32_t rank = 0u;
      if (entry.mesh_key == mesh_key) rank = 5u;
      else if (entry.cycle + 1u == cycle) rank = entry.offset == diag.staging_offset ? 4u : 3u;
      else if (entry.cycle == cycle) rank = 2u;
      best = (std::max)(best, rank);
    }
    diag.head_class = best == 5u ? "same mesh (expected)" : best == 4u ? "same offset previous cycle"
                      : best == 3u ? "other offset previous cycle" : best == 2u ? "same cycle" : "none";
  }
  table.push_back(PoolResidue{.offset = diag.staging_offset, .head_hash = diag.head_hash, .mesh_key = mesh_key, .cycle = cycle});
  table.erase(std::remove_if(table.begin(), table.end(),
                             [cycle](const PoolResidue& entry) { return entry.cycle + kPoolResidueCycles <= cycle; }),
              table.end());
}

// Caller holds g_pool.mutex.
inline void CountPoolMatrixReject(PoolFamilyStats& family, PoolMatrixReject reject, const float* world) {
  g_pool.stats.rejected_matrix += 1u;
  g_pool.stats.matrix_rejects[static_cast<size_t>(reject)] += 1u;
  family.rejected_matrix += 1u;
  family.matrix_rejects[static_cast<size_t>(reject)] += 1u;
  if (family.reject_samples.size() < kPoolMaxRejectSamples) {
    PoolMatrixSample sample;
    sample.reason = static_cast<uint8_t>(reject);
    std::memcpy(sample.matrix, world, sizeof(float) * kPoolWorldFloats);
    family.reject_samples.push_back(sample);
  }
}

// Window for the next copy of an indirect draw: what it drew last time plus
// a margin, a small window when it drew nothing, at least double the last
// window when that one was too small; rounded up, at most kPoolIndirectWindow.
inline uint32_t NextPoolIndirectWindow(uint32_t instance_count, uint32_t window) {
  uint32_t next = kPoolIndirectEmptyWindow;
  if (instance_count != 0u) {
    next = instance_count + instance_count / 4u + kPoolIndirectWindowStep;
    if (instance_count > window) next = (std::max)(next, window * 2u);
  }
  next = (std::min)(next, kPoolIndirectWindow);
  return (next + kPoolIndirectWindowStep - 1u) / kPoolIndirectWindowStep * kPoolIndirectWindowStep;
}

// Reads one staging slot that the GPU finished two presents ago and applies
// its copies. Mapping and mesh decoding happen without holding g_pool.mutex
// so recording threads are not blocked; the slot is flagged `resolving`
// meanwhile.
inline void ResolvePoolSlot(reshade::api::device* device, uint32_t slot_index) {
  PoolStageScope stage("present: resolve (take)");
  std::vector<PoolPendingCopy> copies;
  std::vector<DrawRecord> indirect_draws;
  std::vector<PoolIndirectAlpha> indirect_alpha;
  std::vector<WindSwayParams> indirect_wind;
  std::vector<PoolMeshJob> jobs;
  reshade::api::resource buffer = {0u};
  reshade::api::resource mesh_buffer = {0u};
  uint64_t used = 0u;
  uint64_t mesh_used = 0u;
  uint64_t mesh_lane = 0u;
  {
    std::lock_guard<std::mutex> lock(g_pool.mutex);
    PoolStagingSlot& slot = g_pool.slots[slot_index];
    if (slot.copies.empty() && slot.mesh_copies.empty()) {
      slot.used = 0u;
      slot.follow_used = 0u;
      slot.mesh_used = 0u;
      slot.mesh_lane = 0u;
      slot.indirect_draws.clear();
      slot.indirect_alpha.clear();
      slot.indirect_wind.clear();
      return;
    }
    copies.swap(slot.copies);
    indirect_draws.swap(slot.indirect_draws);
    indirect_alpha.swap(slot.indirect_alpha);
    indirect_wind.swap(slot.indirect_wind);
    jobs.reserve(slot.mesh_copies.size());
    for (const PoolMeshCopy& copy : slot.mesh_copies) {
      PoolMeshJob job;
      job.copy = copy;
      job.staging.slot = slot_index;
      job.staging.ordinal = static_cast<uint32_t>(jobs.size());
      PoolMeshRequest* found = FindPoolMeshRequest(copy.mesh_key).second;
      if (found != nullptr && found->serial == copy.serial) {
        PoolMeshRequest& queued = *found;
        job.queued = true;
        job.uv_refresh = queued.uv_refresh;
        job.index_size = queued.draw.index_size;
        job.index_count = queued.draw.index_count;
        job.vertex_offset = queued.draw.vertex_offset;
        job.stride = queued.draw.vb_stride;
        job.pos_offset = queued.pos_offset;
        job.pos_format = queued.pos_format;
        job.uv_offset = job.uv_refresh || queued.atlas_only || g_pool.alpha_keys.count(queued.mesh_key) != 0u ? queued.uv_offset : -1;
        job.uv_format = queued.uv_format;
        job.normal_offset = queued.normal_offset;
        job.normal_format = queued.normal_format;
        job.normal_in_uv_stream = queued.normal_in_uv_stream;
        job.uv = queued.uv;
        job.min_vertex = queued.min_vertex;
        job.max_vertex = queued.max_vertex;
        if (copy.phase != PoolMeshPhase::Indices) job.indices = std::move(queued.indices);
        if (copy.phase == PoolMeshPhase::Uvs) job.vertex_bytes = std::move(queued.vertex_bytes);
      }
      jobs.push_back(std::move(job));
    }
    slot.mesh_copies.clear();
    buffer = slot.buffer;
    used = slot.used;
    g_pool.stats.max_slot_used = (std::max)(g_pool.stats.max_slot_used, slot.used);
    g_pool.stats.max_follow_used = (std::max)(g_pool.stats.max_follow_used, slot.follow_used);
    mesh_buffer = slot.mesh_buffer;
    mesh_used = slot.mesh_used;
    mesh_lane = slot.mesh_lane;
    slot.resolving = true;
  }
  const auto is_indirect = [&indirect_draws](const PoolPendingCopy& copy) {
    return copy.indirect_index != UINT32_MAX && copy.indirect_index < indirect_draws.size();
  };

  stage.Set("present: resolve (map)");
  std::vector<PoolResolvedCopy> resolved(copies.size());
  std::vector<float> worlds;       // kPoolWorldFloats per instance of verified copies
  std::vector<std::array<float, 3>> param2s;  // InstanceParam.param2 per element of worlds
  std::vector<float> prev_worlds;  // their prevWorld, like worlds (motion probe)
  std::vector<uint8_t> moving;
  std::vector<PoolVisibility> visibility;  // per instance, like worlds
  void* mapped = nullptr;
  const bool mapped_ok = copies.empty()
                         || (buffer.handle != 0u && used != 0u
                             && device->map_buffer_region(buffer, 0u, used, reshade::api::map_access::read_only, &mapped)
                             && mapped != nullptr);
  if (mapped_ok && !copies.empty()) {
    const auto* bytes = static_cast<const uint8_t*>(mapped);
    for (size_t i = 0; i < copies.size(); ++i) {
      const PoolPendingCopy& copy = copies[i];
      PoolResolvedCopy& result = resolved[i];
      std::memcpy(&result.gpu_base, bytes + copy.cb_offset, sizeof(int32_t));
      result.verified = result.gpu_base == copy.cpu_base;
      if (!result.verified) continue;
      result.count = copy.count;
      if (is_indirect(copy)) {
        std::memcpy(result.args, bytes + copy.args_offset, sizeof(result.args));
        result.count = (std::min)(result.args[1], copy.count);
      }
      result.first_world = worlds.size() / kPoolWorldFloats;
      for (uint32_t element = 0; element < result.count; ++element) {
        const uint8_t* instance = bytes + copy.slice_offset + static_cast<uint64_t>(element) * kPoolInstanceStride;
        const size_t offset = worlds.size();
        worlds.resize(offset + kPoolWorldFloats);
        std::memcpy(worlds.data() + offset, instance, sizeof(float) * kPoolWorldFloats);
        prev_worlds.resize(offset + kPoolWorldFloats);
        std::memcpy(prev_worlds.data() + offset, instance + kPoolPrevWorldOffset, sizeof(float) * kPoolWorldFloats);
        param2s.emplace_back();
        std::memcpy(param2s.back().data(), instance + kPoolParam2Offset, sizeof(float) * 3u);
        moving.push_back(std::memcmp(instance, instance + kPoolPrevWorldOffset, sizeof(float) * kPoolWorldFloats) != 0
                             ? 1u
                             : 0u);
        PoolVisibility& inputs = visibility.emplace_back();
        if ((copy.pass & kPoolPassVisibility) != 0u) {
          inputs.valid = true;
          std::memcpy(inputs.color, instance + contract::kColorOffset, sizeof(inputs.color));
          std::memcpy(inputs.param, instance + contract::kParamOffset, sizeof(inputs.param));
        }
      }
    }
    device->unmap_buffer_region(buffer);
  }

  // Mesh copies are decoded straight from the mapped staging.
  stage.Set("present: resolve (decode meshes)");
  const bool poison = g_pool.poison_staging.load(std::memory_order_relaxed);
  PoolStagingDiag guard;
  bool guard_hit = false;
  PoolGuardScan guard_scan;
  void* mesh_mapped = nullptr;
  const bool meshes_ok = jobs.empty()
                         || (mesh_buffer.handle != 0u && mesh_used != 0u
                             && device->map_buffer_region(mesh_buffer, 0u, mesh_used, reshade::api::map_access::read_only,
                                                          &mesh_mapped)
                             && mesh_mapped != nullptr);
  if (meshes_ok && !jobs.empty()) {
    const PoolCpuTimer cpu_timer{&g_pool.cpu_capture_us};
    const auto* bytes = static_cast<const uint8_t*>(mesh_mapped);
    if (poison) {
      guard.slot = slot_index;
      guard.staging_offset = 0u;
      guard.copied = kPoolMeshGuardBytes;
      guard.head_bytes = 48u;
      std::memcpy(guard.head, bytes, 48u);
      for (uint64_t w = mesh_lane / 4u; w < kPoolMeshGuardBytes / 4u; ++w) {
        uint32_t word = 0u;
        std::memcpy(&word, bytes + 4u * w, sizeof(word));
        if (word == kPoolPoisonWord) {
          guard.sentinel_words += 1u;
        } else {
          guard_scan.written_words += 1u;
        }
      }
      guard_hit = guard_scan.written_words != 0u;
      guard.head_class = "guard";
      if (guard_hit) {
        for (uint64_t b = kPoolMeshGuardBytes; b > mesh_lane; --b) {
          if (bytes[b - 1u] != static_cast<uint8_t>(kPoolPoisonWord >> (8u * ((b - 1u) % 4u)))) {
            guard_scan.extent = static_cast<uint32_t>(b);
            break;
          }
        }
        for (const PoolMeshJob& job : jobs) {
          if (job.copy.source_offset != 0u || job.copy.staging_offset == 0u) continue;
          const uint8_t* raw = bytes + job.copy.staging_offset;
          bool all_poison = true;
          for (uint64_t w = 0u; w < job.copy.copied / 4u && all_poison; ++w) {
            uint32_t word = 0u;
            std::memcpy(&word, raw + 4u * w, sizeof(word));
            all_poison = word == kPoolPoisonWord;
          }
          if (all_poison) {
            guard_scan.unlanded += 1u;
            if (job.copy.phase == PoolMeshPhase::Vertices && job.copy.copied == job.copy.source_size
                && job.copy.copied == guard_scan.extent) {
              guard_scan.vertex_matches += 1u;
            }
          }
          if (guard_scan.zero_copies < kPoolGuardCopies) {
            guard_scan.copies[guard_scan.zero_copies] = PoolGuardCopy{
                .mesh_key = job.copy.mesh_key,
                .phase = job.copy.phase,
                .ordinal = job.staging.ordinal,
                .queued = job.queued,
                .staging_offset = job.copy.staging_offset,
                .size = job.copy.size,
                .copied = job.copy.copied,
                .source_size = job.copy.source_size,
                .all_poison = all_poison,
            };
          }
          guard_scan.zero_copies += 1u;
        }
      }
    }
    for (PoolMeshJob& job : jobs) {
      if (!job.queued) continue;
      const uint8_t* data = bytes + job.copy.staging_offset + job.copy.skip;
      job.raw_hash = 1469598103934665603ull;
      for (uint64_t b = 0u; b < (std::min)(job.copy.size, uint64_t{4096}); ++b) {
        job.raw_hash = (job.raw_hash ^ data[b]) * 1099511628211ull;
      }
      if (poison) {
        const uint8_t* raw = bytes + job.copy.staging_offset;
        PoolStagingDiag& diag = job.staging;
        diag.poisoned = true;
        diag.staging_offset = job.copy.staging_offset;
        diag.copied = job.copy.copied;
        diag.begin_mod16 = static_cast<uint32_t>((job.copy.staging_offset + job.copy.skip) % 16u);
        diag.head_bytes = static_cast<uint32_t>((std::min)(job.copy.copied, uint64_t{48}));
        std::memcpy(diag.head, raw, diag.head_bytes);
        diag.head_hash = 1469598103934665603ull;
        for (uint32_t b = 0u; b < diag.head_bytes; ++b) diag.head_hash = (diag.head_hash ^ diag.head[b]) * 1099511628211ull;
        diag.head_words = static_cast<uint32_t>((std::min)(job.copy.copied, uint64_t{64}) / 4u);
        for (uint64_t w = 0u; w < job.copy.copied / 4u; ++w) {
          uint32_t word = 0u;
          std::memcpy(&word, raw + 4u * w, sizeof(word));
          if (word != kPoolPoisonWord) continue;
          diag.sentinel_words += 1u;
          if (w < diag.head_words) diag.sentinel_head += 1u;
        }
      }
      if (job.copy.phase == PoolMeshPhase::Indices) {
        job.error = DecodePoolMeshIndices(data, job.copy.size, job.index_size, job.index_count, job.vertex_offset,
                                          job.stride, &job.indices, &job.min_vertex, &job.max_vertex,
                                          &job.raw_index_min, &job.raw_index_max, job.first_raw);
      } else if (job.copy.phase == PoolMeshPhase::Vertices && job.uv.buffer.handle != 0u) {
        // The UVs are a stream of their own: the vertex bytes wait for the uv read.
        job.vertex_bytes.assign(data, data + job.copy.size);
      } else if (job.copy.phase == PoolMeshPhase::Uvs) {
        job.error = DecodePoolMeshVertices(job.vertex_bytes.data(), job.vertex_bytes.size(), job.stride, job.pos_offset, job.pos_format,
                                           static_cast<int32_t>(job.uv.element_offset), job.uv.format, job.normal_offset,
                                           job.normal_format, job.normal_in_uv_stream, job.indices, job.min_vertex,
                                           job.max_vertex, &job.mesh, data, job.copy.size, job.uv.stride);
      } else {
        job.error = DecodePoolMeshVertices(data, job.copy.size, job.stride, job.pos_offset, job.pos_format, job.uv_offset,
                                           job.uv_format, job.normal_offset, job.normal_format, job.normal_in_uv_stream, job.indices, job.min_vertex,
                                           job.max_vertex, &job.mesh);
      }
    }
    device->unmap_buffer_region(mesh_buffer);
    void* poison_mapped = nullptr;
    if (poison && device->map_buffer_region(mesh_buffer, 0u, kPoolMeshSlotBytes, reshade::api::map_access::write_only,
                                            &poison_mapped)
        && poison_mapped != nullptr) {
      std::fill_n(static_cast<uint32_t*>(poison_mapped), kPoolMeshSlotBytes / sizeof(uint32_t), kPoolPoisonWord);
      device->unmap_buffer_region(mesh_buffer);
    }
  }

  stage.Set("present: resolve (apply)");
  const PoolCameraInfo camera = GetPoolCameraInfo();  // takes g_state.mutex: before the pool lock
  const bool log = g_pool.log_captures.load(std::memory_order_relaxed);
  const uint32_t frame = g_state.frame.load();
  std::vector<std::string> log_lines;
  std::vector<std::string> warning_lines;
  struct AlbedoRetryJob {
    uint64_t key;
    uint64_t view;
  };
  std::vector<AlbedoRetryJob> albedo_retry_jobs;  // deferred until the pool lock is released
  {
    std::lock_guard<std::mutex> lock(g_pool.mutex);
    PoolStagingSlot& slot = g_pool.slots[slot_index];
    slot.resolving = false;
    const uint64_t cycle = ++g_pool.residue_cycle[slot_index];
    slot.used = 0u;
    slot.follow_used = 0u;
    slot.mesh_used = 0u;
    slot.mesh_lane = 0u;
    if (guard_hit) {
      g_pool.stats.mesh_guard_hits += 1u;
      if (guard_scan.unlanded == 1u && guard_scan.vertex_matches == 1u) {
        g_pool.stats.mesh_guard_explained += 1u;
      }
      g_pool.stats.mesh_guard_last = guard;
      g_pool.stats.mesh_guard_scan = guard_scan;
    }

    g_pool.resolve_camera_valid = camera.valid;
    std::memcpy(g_pool.resolve_camera, camera.position, sizeof(g_pool.resolve_camera));

    // Meshes first, so instances read in this slot can admit right away.
    if (!meshes_ok) g_pool.stats.map_failures += 1u;
    for (PoolMeshJob& job : jobs) {
      const auto [requests, request] = FindPoolMeshRequest(job.copy.mesh_key);
      const bool current = job.queued && request != nullptr && request->serial == job.copy.serial;
      const char* outcome = nullptr;
      if (job.staging.poisoned) ClassifyPoolStagingHead(job.staging, job.copy.mesh_key, cycle);
      if (current && meshes_ok) {
        PoolMeshRequest& read = *request;
        read.staging = job.staging;
        if (job.copy.phase == PoolMeshPhase::Indices) {
          read.min_vertex = job.min_vertex;
          read.max_vertex = job.max_vertex;
          read.raw_index_min = job.raw_index_min;
          read.raw_index_max = job.raw_index_max;
          std::memcpy(read.first_raw, job.first_raw, sizeof(read.first_raw));
          read.indices_raw_hash = job.raw_hash;
        } else if (job.copy.phase == PoolMeshPhase::Vertices) {  // the uv read keeps the vertex hash
          read.vertices_raw_hash = job.raw_hash;
        }
      }
      if (!current) {
        g_pool.stats.mesh_dropped += 1u;
        outcome = "dropped (mesh released or re-queued)";
      } else if (!meshes_ok) {
        // Staging not readable: back in line for another copy.
        PoolMeshRequest& queued = *request;
        if (job.copy.phase != PoolMeshPhase::Indices) queued.indices = std::move(job.indices);
        if (job.copy.phase == PoolMeshPhase::Uvs) queued.vertex_bytes = std::move(job.vertex_bytes);
        queued.in_flight = false;
        AddPoolMeshWaiting(queued);
        outcome = "staging not readable, copy again";
      } else if (job.error != nullptr) {
        if (job.uv_refresh) {
          g_pool.stats.uv_refresh_mismatch += 1u;
          g_pool.stats.uv_refresh_mismatch_decode += 1u;
          requests->erase(job.copy.mesh_key);
          outcome = "uv refresh discarded (decode failed)";
        } else {
          FailPoolMesh(requests->find(job.copy.mesh_key), job.error);
          outcome = job.error;
        }
      } else if (job.copy.phase == PoolMeshPhase::Indices) {
        PoolMeshRequest& queued = *request;
        queued.indices = std::move(job.indices);
        queued.min_vertex = job.min_vertex;
        queued.max_vertex = job.max_vertex;
        queued.phase = PoolMeshPhase::Vertices;
        queued.in_flight = false;
        queued.last_frame = frame;
        AddPoolMeshWaiting(queued);
        outcome = "read, vertex copy next";
      } else if (job.copy.phase == PoolMeshPhase::Vertices && job.uv.buffer.handle != 0u) {
        uint64_t held = job.vertex_bytes.size();  // vertex bytes held by the requests in the Uvs phase
        for (const auto& entry : g_pool.mesh_requests) held += entry.second.vertex_bytes.size();
        for (const auto& entry : g_pool.uv_refresh_requests) held += entry.second.vertex_bytes.size();
        if (held > g_pool.alpha_held_bytes_max) {
          if (request->atlas_only) {
            // Atlas-only work finishes without the separate UV stream; alpha requests still fail.
            const PoolCpuTimer cpu_timer{&g_pool.cpu_capture_us};
            if (job.uv_refresh) {
              ApplyPoolUvRefresh(requests->find(job.copy.mesh_key), job.mesh, true);
            } else {
              ApplyOrVerifyPoolMesh(requests->find(job.copy.mesh_key), job.mesh, PoolIndexSignature(job.indices), frame,
                                    &warning_lines);
            }
            g_pool.stats.albedo_uv_over_cap += 1u;
            outcome = "uv skipped over cap";
          } else {
            outcome = "held vertex bytes over the cap";
            FailPoolMesh(requests->find(job.copy.mesh_key), outcome);
          }
        } else {
          PoolMeshRequest& queued = *request;
          queued.indices = std::move(job.indices);
          queued.vertex_bytes = std::move(job.vertex_bytes);
          queued.phase = PoolMeshPhase::Uvs;
          queued.in_flight = false;
          queued.last_frame = frame;
          AddPoolMeshWaiting(queued);
          outcome = "read, uv copy next";
        }
      } else {
        const PoolCpuTimer cpu_timer{&g_pool.cpu_capture_us};
        if (job.uv_refresh) {
          outcome = ApplyPoolUvRefresh(requests->find(job.copy.mesh_key), job.mesh);
        } else {
          outcome = ApplyOrVerifyPoolMesh(requests->find(job.copy.mesh_key), job.mesh, PoolIndexSignature(job.indices),
                                          frame, &warning_lines);
        }
      }
      if (log) {
        namespace log_utils = renodx::utils::log;
        std::string line = log_utils::BuildString(
            "falcom_world::pool: mesh ", log_utils::AsHex(job.copy.mesh_key), " ", PoolMeshPhaseName(job.copy.phase),
            " read: frame ", frame, " | ", outcome);
        if (current && job.error == nullptr && meshes_ok) {
          if (job.copy.phase == PoolMeshPhase::Indices) {
            line += log_utils::BuildString(" | ", job.index_count, " indices, vertices ", job.min_vertex, "..",
                                           job.max_vertex);
          } else {
            line += log_utils::BuildString(" | ", job.mesh.triangles.size(), " triangles");
          }
        }
        log_lines.push_back(std::move(line));
      }
    }

    if (!mapped_ok) {
      g_pool.stats.map_failures += 1u;
      for (const DrawRecord& draw : indirect_draws) ReleasePoolIndirectRefs(draw);
      copies.clear();
    }
    std::vector<PoolMatrixReject> rejects;  // per element of one copy
    std::vector<PoolMotion> motions;
    for (size_t i = 0; i < copies.size(); ++i) {
      const PoolPendingCopy& copy = copies[i];
      const PoolResolvedCopy& result = resolved[i];
      PoolFamilyStats& family = g_pool.families[copy.vs_hash];
      const bool indirect = is_indirect(copy);
      const bool buffers_dead = indirect && ReleasePoolIndirectRefs(indirect_draws[copy.indirect_index]);
      if (!result.verified) {
        if (!copy.trace_only) {
          g_pool.stats.base_mismatch += 1u;
          g_pool.stats.last_mismatch_cpu = copy.cpu_base;
          g_pool.stats.last_mismatch_gpu = result.gpu_base;
          family.base_mismatch += 1u;
        }
        continue;
      }
      if (!indirect && (copy.pass & kPoolPassCamera) != 0u) {
        // prevWorld trace: one record per element (first kPoolTraceMaxElements)
        // and frame of each traced key; a second camera copy in a frame only counts.
        for (size_t k = 0; k < g_pool.prev_trace.keys.size(); ++k) {
          PoolPrevTrace::Key& key = g_pool.prev_trace.keys[k];
          if (key.state != PoolPrevTrace::KeyState::Active || key.mesh_key != copy.mesh_key) continue;
          if (key.frames_recorded != 0u && copy.frame == key.last_frame) {
            key.extra_camera_draws += 1u;
            break;
          }
          if (key.frames_recorded != 0u && copy.frame > key.last_frame + 1u) {
            key.missed += copy.frame - key.last_frame - 1u;
          }
          const uint32_t recorded = (std::min)(result.count, kPoolTraceMaxElements);
          for (uint32_t element = 0; element < recorded; ++element) {
            if (g_pool.prev_trace.records.size() >= kPoolTraceMaxRecords) break;
            const size_t index = result.first_world + element;
            const float* world = worlds.data() + index * kPoolWorldFloats;
            const float* prev = prev_worlds.data() + index * kPoolWorldFloats;
            PoolPrevTrace::Record record;
            record.key = static_cast<uint8_t>(k);
            record.frame = copy.frame;
            record.element = element;
            record.draw_instances = copy.count;
            record.camera_draws = 1u;
            record.cpu_base = copy.cpu_base;
            record.trace_only = copy.trace_only;
            std::memcpy(record.world, world, sizeof(record.world));
            std::memcpy(record.prev_world, prev, sizeof(record.prev_world));
            record.prev_filled = PoolPrevWorldFilled(prev);
            record.prev_vs_world = MeasurePoolMotion(world, prev);
            if (element == 0u && key.last_count != 0u && key.last_frame + 1u == copy.frame) {
              record.has_last = true;
              record.prev_vs_last = MeasurePoolMotion(key.last_world, prev);
              record.world_step_meters = MeasurePoolMotion(key.last_world, world).meters;
            }
            g_pool.prev_trace.records.push_back(record);
          }
          if (result.count != 0u) {
            std::memcpy(key.last_world, worlds.data() + result.first_world * kPoolWorldFloats, sizeof(key.last_world));
          }
          key.last_count = result.count;
          key.last_frame = copy.frame;
          key.frames_recorded += 1u;
          if (key.frames_recorded == kPoolTraceFrames) key.state = PoolPrevTrace::KeyState::Done;
          break;
        }
      }
      if (copy.trace_only) continue;
      g_pool.stats.base_verified += 1u;

      uint64_t mesh_key = copy.mesh_key;
      if (indirect) {
        g_pool.stats.indirect_resolved += 1u;
        const uint32_t index_count = result.args[0];
        const uint32_t instance_count = result.args[1];
        // The args decide the next window of this draw identity.
        const auto schedule = g_pool.schedule.find(copy.schedule_key);
        if (schedule != g_pool.schedule.end()) {
          schedule->second.indirect_window = NextPoolIndirectWindow(index_count == 0u ? 0u : instance_count, copy.count);
        }
        if (index_count == 0u || instance_count == 0u) {
          if (schedule != g_pool.schedule.end()) schedule->second.indirect_last_empty = true;
          g_pool.stats.indirect_empty += 1u;
          continue;
        }
        if (index_count < 3u || (index_count % 3u) != 0u) {
          g_pool.stats.draw_state[static_cast<size_t>(PoolDrawState::IndexCount)] += 1u;
          family.draw_state[static_cast<size_t>(PoolDrawState::IndexCount)] += 1u;
          continue;
        }
        if (instance_count > copy.count) g_pool.stats.indirect_truncated += 1u;
        if (buffers_dead) {
          g_pool.stats.indirect_dead += 1u;
          continue;
        }
        DrawRecord record = indirect_draws[copy.indirect_index];
        record.index_count = index_count;
        record.instance_count = instance_count;
        record.first_index = result.args[2];
        record.vertex_offset = static_cast<int32_t>(result.args[3]);
        record.first_instance = result.args[4];
        mesh_key = PoolMeshKey(record);
        if (schedule != g_pool.schedule.end()) {
          schedule->second.indirect_index_count = record.index_count;
          schedule->second.indirect_first_index = record.first_index;
          schedule->second.indirect_vertex_offset = record.vertex_offset;
          schedule->second.indirect_last_empty = false;
        }
        // At the cap, only an identity already learned may still change its mesh; new identities are dropped.
        if (g_pool.dynamic_indirect.size() < kPoolMaxDynamicKeys || g_pool.dynamic_indirect.count(copy.schedule_key) != 0u) {
          const auto prior = g_pool.dynamic_indirect.find(copy.schedule_key);
          if ((copy.pass & kPoolPassLight) != 0u && prior != g_pool.dynamic_indirect.end() && prior->second != mesh_key) {
            g_pool.stats.dynamic_indirect_remaps += 1u;
          }
          g_pool.dynamic_indirect[copy.schedule_key] = mesh_key;
        }
        const PoolIndirectAlpha* alpha_side = copy.alpha_index != UINT32_MAX ? &indirect_alpha[copy.alpha_index] : nullptr;
        if ((copy.pass & kPoolPassAlpha) != 0u) {
          NotePoolAlphaMaterial(mesh_key, copy.alpha, alpha_side != nullptr && alpha_side->vbs_known ? &alpha_side->vbs : nullptr);
        }
        if ((copy.pass & kPoolPassWind) != 0u) g_pool.wind_keys.insert(mesh_key);
        if (copy.wind_index != UINT32_MAX) g_pool.wind_sway.try_emplace(mesh_key, indirect_wind[copy.wind_index]);
        const bool atlas_only = alpha_side != nullptr && alpha_side->atlas && pt::g_pt_material_atlas > 0.5f;
        const PoolUvStream side_uv = alpha_side != nullptr ? alpha_side->uv : PoolUvStream{};
        QueuePoolMesh(mesh_key, copy.vs_hash, record, true, side_uv, atlas_only);
        if (atlas_only && (copy.pass & kPoolPassCamera) != 0u) {
          if (mesh_key != 0u && alpha_side->multilayer) {
            g_pool.albedo_multilayer_keys.insert(mesh_key);
          } else {
            g_pool.albedo_multilayer_keys.erase(mesh_key);
          }
          if (mesh_key != 0u && alpha_side->planar_valid) {
            if (g_pool.albedo_planar_keys.insert_or_assign(mesh_key, alpha_side->planar).second) {
              g_pool.stats.planar_registered += 1u;
              log_lines.push_back(renodx::utils::log::BuildString(
                  "[world-bvh] albedo: planar key ", mesh_key, " ps ", PoolHashText(copy.ps_hash), " density ",
                  alpha_side->planar.density, " swizzle ", alpha_side->planar.swizzle));
            }
          }
        }
        if (mesh_key != 0u && alpha_side != nullptr && alpha_side->static_valid && (copy.pass & kPoolPassCamera) != 0u) {
          g_pool.albedo_static_keys.insert_or_assign(mesh_key, alpha_side->static_albedo);
        }
        if ((copy.pass & kPoolPassCamera) != 0u) {
          QueuePoolUvRefresh(mesh_key, copy.vs_hash, record, side_uv, atlas_only && !alpha_side->planar_valid);
        }
        if (alpha_side != nullptr && alpha_side->source != 0u
            && ((AlphaMode() & 2u) != 0u || atlas_only)) {
          AttachPoolAlphaSource(mesh_key, alpha_side->source);
        }
        if (alpha_side != nullptr && alpha_side->albedo_texture != 0u) {
          g_pool.albedo_key_texture[mesh_key] = alpha_side->albedo_texture;
        }
        if (atlas_only && mesh_key != 0u && copy.alpha.view != 0u) {
          const auto mesh_it = g_pool.mesh_by_key.find(mesh_key);
          const bool mesh_ready = mesh_it != g_pool.mesh_by_key.end()
                                  && (!g_pool.meshes[mesh_it->second].uvs.empty()
                                      || g_pool.uv_refresh_requests.count(mesh_key) != 0u
                                      || g_pool.albedo_planar_keys.count(mesh_key) != 0u);
          const auto retry = g_pool.albedo_retry_at.find(mesh_key);
          if (mesh_ready && (retry == g_pool.albedo_retry_at.end() || retry->second <= frame)
              && g_pool.albedo_material_keys.count(mesh_key) == 0u
              && g_pool.alpha_key_source.count(mesh_key) == 0u) {
            g_pool.albedo_retry_at[mesh_key] = frame + kAlbedoRetryFrames;
            g_pool.stats.albedo_retries += 1u;
            albedo_retry_jobs.push_back({mesh_key, copy.alpha.view});
          }
        }
      }

      const PoolSighting sighting{copy.pass, copy.ps_hash};
      NotePoolMeshPass(mesh_key, sighting);
      // Motion probe: measure the copy's plausible elements first, so each
      // sample knows how many elements of its draw moved.
      rejects.assign(result.count, PoolMatrixReject::None);
      motions.assign(result.count, PoolMotion{});
      PoolMotionDraw motion_draw;
      motion_draw.pass = copy.pass;
      motion_draw.indirect = indirect;
      for (uint32_t element = 0; element < result.count; ++element) {
        const size_t index = result.first_world + element;
        rejects[element] = CheckPoolWorld(worlds.data() + index * kPoolWorldFloats);
        if (rejects[element] != PoolMatrixReject::None) continue;
        motions[element] = MeasurePoolMotion(worlds.data() + index * kPoolWorldFloats,
                                             prev_worlds.data() + index * kPoolWorldFloats);
        motion_draw.instances += 1u;
        if (motions[element].moved) motion_draw.moved += 1u;
      }
      if (motion_draw.moved != 0u) {
        PoolMotionStats& motion_stats = g_pool.stats.motion;
        motion_stats.moving_draws += 1u;
        if (motion_draw.moved == motion_draw.instances) motion_stats.moving_draws_all += 1u;
        if (indirect) motion_stats.moving_draws_indirect += 1u;
        motion_stats.moving_draw_instances += motion_draw.instances;
      }
      for (uint32_t element = 0; element < result.count; ++element) {
        const size_t index = result.first_world + element;
        const float* world = worlds.data() + index * kPoolWorldFloats;
        g_pool.stats.instances_seen += 1u;
        family.instances_seen += 1u;
        if (moving[index] != 0u) g_pool.stats.moving_instances += 1u;
        const PoolMatrixReject reject = rejects[element];
        if (reject != PoolMatrixReject::None) {
          CountPoolMatrixReject(family, reject, world);
          continue;
        }
        const float* prev_world = prev_worlds.data() + index * kPoolWorldFloats;
        const PoolSightingVerdict verdict = NotePoolMotion(family, mesh_key, copy.vs_hash, world, prev_world,
                                                           motions[element], copy.frame, motion_draw, element);
        // Before the observation: a moving sighting flags its mesh first, so
        // this pose is not admitted.
        if (verdict != PoolSightingVerdict::Unknown) {
          NotePoolCameraMotion(mesh_key, copy.vs_hash, world, prev_world, indirect, copy.frame, verdict);
        }
        if (element == 0u && (copy.pass & kPoolPassCamera) == 0u && (copy.pass & kPoolPassLight) != 0u
            && verdict == PoolSightingVerdict::Unknown) {
          // A light-only key (the light-view twin of a sign) never reads moving from its camera
          // sightings: flag it from its pose churn across frames.
          const auto dynamic = g_pool.dynamic_keys.find(mesh_key);
          if (dynamic == g_pool.dynamic_keys.end() || !dynamic->second.moving_now) {
            const auto observed = g_pool.observations.find(InstanceKey{mesh_key, MatrixHash(world, kPoolWorldFloats)});
            const bool fresh = observed == g_pool.observations.end() || observed->second.count == 0u;
            const auto trail = g_pool.light_trails.find(mesh_key);
            if (trail == g_pool.light_trails.end()) {
              if (g_pool.light_trails.size() < kPoolMaxDynamicKeys) {
                PoolLightTrail& created = g_pool.light_trails[mesh_key];
                std::memcpy(created.world, world, sizeof(float) * kPoolWorldFloats);
                created.frame = copy.frame;
              }
            } else if (copy.frame > trail->second.frame) {
              float previous[kPoolWorldFloats];
              std::memcpy(previous, trail->second.world, sizeof(float) * kPoolWorldFloats);
              if (fresh && PoolTranslationDistance(world, previous) < kPoolTraceSwayMeters
                  && copy.frame <= trail->second.frame + kPoolPruneAge) {
                trail->second.chain += 1u;
              } else {
                trail->second.chain = 0u;
              }
              std::memcpy(trail->second.world, world, sizeof(float) * kPoolWorldFloats);
              trail->second.frame = copy.frame;
              if (trail->second.chain >= kPoolLightChurnSamples) {
                NotePoolCameraMotion(mesh_key, copy.vs_hash, world, previous, false, copy.frame, PoolSightingVerdict::Moving);
                g_pool.stats.dynamic_light_flagged += 1u;
                g_pool.light_trails.erase(mesh_key);
              }
            }
          }
        }
        if ((copy.pass & kPoolPassCamera) != 0u) {
          FollowPoolMovingInstance(mesh_key, copy.vs_hash, world, prev_world, copy.follow, copy.frame, verdict);
        }
        ObservePoolInstance(mesh_key, copy.vs_hash, world, copy.frame, &sighting, &visibility[index], param2s[index].data());
      }
      const auto schedule = g_pool.schedule.find(copy.schedule_key);
      if (schedule != g_pool.schedule.end()) {
        const auto dynamic = g_pool.dynamic_keys.find(mesh_key);
        schedule->second.follow = (copy.pass & kPoolPassCamera) != 0u && PoolFollowMode()
                                  && dynamic != g_pool.dynamic_keys.end() && dynamic->second.moving_now;
      }
    }
  }
  if (!albedo_retry_jobs.empty()) {
    auto* immediate = reinterpret_cast<reshade::api::command_list*>(g_pool.immediate_cmd_list.load(std::memory_order_relaxed));
    if (immediate != nullptr) {
      for (const AlbedoRetryJob& job : albedo_retry_jobs) {
        const reshade::api::resource source = device->get_resource_from_view({job.view});
        if (source.handle == 0u) continue;
        CapturePoolAlphaSource(device, immediate, job.key, job.view, true, true);
      }
    }
  }
  for (const std::string& line : log_lines) pool_log::i(line);
  for (const std::string& line : warning_lines) pool_log::w(line);
}

// Caller holds g_pool.mutex.
inline void PrunePool(uint32_t frame) {
  for (auto it = g_pool.observations.begin(); it != g_pool.observations.end();) {
    if (!it->second.admitted && frame > it->second.last_frame + kPoolPruneAge) {
      it = g_pool.observations.erase(it);
    } else {
      ++it;
    }
  }
  for (auto it = g_pool.schedule.begin(); it != g_pool.schedule.end();) {
    if (frame > it->second.next_frame + kPoolPruneAge) {
      g_pool.dynamic_indirect.erase(it->first);
      it = g_pool.schedule.erase(it);
    } else {
      ++it;
    }
  }
  // Meshes not drawn for a while (QueuePoolMesh refreshes last_frame at each
  // sighting): forget them and their indices; the next sighting queues them
  // again.
  const auto prune_requests = [frame](std::unordered_map<uint64_t, PoolMeshRequest>& requests) {
    for (auto it = requests.begin(); it != requests.end();) {
      if (frame > it->second.last_frame + kPoolPruneAge) {
        if (!it->second.in_flight) RemovePoolMeshWaiting(it->second.buffer_key, it->first);
        g_pool.mesh_queued.erase(it->first);
        g_pool.albedo_retry_at.erase(it->first);
        g_pool.stats.mesh_expired += 1u;
        it = requests.erase(it);
      } else {
        ++it;
      }
    }
  };
  prune_requests(g_pool.mesh_requests);
  prune_requests(g_pool.uv_refresh_requests);
  for (auto it = g_pool.light_trails.begin(); it != g_pool.light_trails.end();) {
    if (frame > it->second.frame + kPoolPruneAge) {
      it = g_pool.light_trails.erase(it);
    } else {
      ++it;
    }
  }
}

inline void WritePoolPrevTrace(const PoolPrevTrace& trace);

// Called once per present, after the frame's draws were recorded. Retires
// invalidated meshes even while the scan is off, so the uploaded pool never
// keeps geometry whose buffers are gone.
inline void DrainPoolScan(reshade::api::device* device, reshade::api::command_queue* queue) {
  const PoolCpuTimer cpu_timer{&g_pool.cpu_drain_us};
  if (device == nullptr || queue == nullptr) return;
  const bool scanning = g_pool.scan_active.load(std::memory_order_relaxed);
  const uint32_t frame = g_state.frame.load();
  g_pool.immediate_cmd_list.store(reinterpret_cast<uint64_t>(queue->get_immediate_command_list()),
                                  std::memory_order_relaxed);

  PoolStageScope stage("present: staging");
  if (scanning) EnsurePoolStaging(device);

  uint32_t resolve_slot = UINT32_MAX;
  stage.Set("present: compact");
  {
    std::lock_guard<std::mutex> lock(g_pool.mutex);
    if (g_pool.map_change_frame != 0u) {
      const uint64_t budget_skips = g_pool.stats.skips[static_cast<size_t>(PoolSkip::BudgetFull)];
      if (budget_skips != g_pool.map_sweep_budget_skips) {
        g_pool.map_sweep_budget_skips = budget_skips;
        g_pool.map_sweep_skip_frame = frame;
      }
      if (frame >= g_pool.map_change_frame + kPoolMapSettleFrames &&
          (frame > g_pool.map_sweep_skip_frame + kPoolStagingSlots || frame >= g_pool.map_change_frame + kPoolRecaptureFrames)) {
        const uint32_t removed = RemovePoolInstances([](const WorldInstance& instance) {
          return !instance.dynamic && PoolInstanceLastSeen(instance) <= g_pool.map_change_frame;
        });
        g_pool.stats.map_instances_retired += removed;
        if (removed != 0u) g_pool.retire_pending = true;
        g_pool.map_change_frame = 0u;
      }
    }
    {
      const PoolCpuTimer compact_timer{&g_perf_gate.block_us[kPerfBlockDrainCompact]};
      CompactPool();
      ApplyPoolDynamicSwitch();
      ApplyPoolAlphaSwitch();
      ApplyPoolIndirectAlphaSwitch();
      ApplyPoolWindSwitch();
    }
    if (scanning) {
      if (g_pool.stats.scan_first_frame == 0u) g_pool.stats.scan_first_frame = frame;
      g_pool.stats.scan_last_frame = frame;
      if (!g_pool.scan_continuous) g_pool.scan_since = frame;
      g_pool.scan_continuous = true;
    } else {
      g_pool.scan_continuous = false;
    }
    if (g_pool.staging_device == device) {
      // The slot the next frame writes was filled three frames ago; its
      // copies have had two presents to complete.
      g_pool.write_slot = (g_pool.write_slot + 1u) % kPoolStagingSlots;
      resolve_slot = g_pool.write_slot;
    }
  }
  stage.Set("present: resolve");
  if (resolve_slot != UINT32_MAX) {
    const PoolCpuTimer resolve_timer{&g_perf_gate.block_us[kPerfBlockDrainResolve]};
    ResolvePoolSlot(device, resolve_slot);
  }

  stage.Set("present: prune");
  uint32_t released = 0u;
  size_t mesh_waiting = 0u;
  bool trace_done = false;
  PoolPrevTrace trace_out;
  std::string summary;
  std::vector<std::string> failure_lines;
  {
    std::lock_guard<std::mutex> lock(g_pool.mutex);
    if ((frame % 60u) == kPoolPrunePhase || (frame % 600u) == 0u) {
      if ((frame % 60u) == kPoolPrunePhase) {
        const PoolCpuTimer prune_timer{&g_perf_gate.block_us[kPerfBlockDrainPrune]};
        PrunePool(frame);
      }
      if (scanning && (frame % 600u) == 0u && g_pool.log_captures.load(std::memory_order_relaxed)) {
        UpdatePoolStats();
        const PoolStats& s = g_pool.stats;
        summary = renodx::utils::log::BuildString(
            "falcom_world::pool: frame ", frame, " summary: meshes ", s.meshes, " ok, ", s.mesh_queue, " waiting, ",
            s.mesh_failures, " failed (", s.mesh_unstable, " unstable, ", s.mesh_retries, " retries), verified ",
            s.mesh_verified, ", capture mismatches ", s.mesh_capture_mismatches, "; draws copied ", s.copied_draws,
            ", b1 mismatch ", s.base_mismatch, ", deferred ", s.draws_on_deferred, ", indirect copied ", s.indirect_copied,
            "; instances seen ", s.instances_seen, " observed ", s.observed, " admitted ", s.admitted, " in region ",
            s.region, " following ", s.following, ", rejects matrix ", s.rejected_matrix, " bounds ", s.rejected_bounds,
            " duplicates ", s.dedup_instances, ", near misses ", s.near_misses, ", moving at draw ", s.moving_instances,
            "; moving keys ", s.dynamic_moving_keys, " of ", s.dynamic_live_keys, ", meshes flagged ", s.dynamic_meshes,
            ", removed ", s.dynamic_retired, ", refused ", s.dynamic_blocked, "; orphans ", s.orphans, " retired ",
            s.orphans_retired, ", follow pose updates ", s.follow_hits, " relinks ", s.follow_relinks, " admits ",
            s.follow_admits, "; map failures ", s.map_failures, " staging failures ", s.staging_failures);
      }
    }
    if (g_pool.scan_continuous && frame >= g_pool.scan_since + kPoolMovingHoldFrames
        && ((frame % 10u) == 0u || g_pool.orphan_deferred != 0u)) {
      // A TLAS rebuild in this present defers the pass by up to kPoolOrphanDeferFrames presents.
      if (g_pool.rebuild_this_present.load(std::memory_order_relaxed) && g_pool.orphan_deferred < kPoolOrphanDeferFrames) {
        g_pool.orphan_deferred += 1u;
      } else {
        g_pool.orphan_deferred = 0u;
        const PoolCpuTimer retire_timer{&g_perf_gate.block_us[kPerfBlockDrainRetireOrphans]};
        RetirePoolOrphans(frame, &failure_lines);
      }
    }
    g_pool.rebuild_this_present.store(false, std::memory_order_relaxed);
    failure_lines.insert(failure_lines.end(), g_pool.pending_lines.begin(), g_pool.pending_lines.end());
    g_pool.pending_lines.clear();
    g_pool.stats.dynamic_draws = g_pool.dynamic_draws.size();
    g_pool.stats.dynamic_arena_bytes = g_pool.dynamic_arena_used;
    g_pool.dynamic_present = std::move(g_pool.dynamic_draws);
    g_pool.dynamic_draws.clear();
    g_pool.dynamic_arena_used = 0u;
    g_pool.dynamic_out_used = 0u;
    const uint32_t invalidations = g_pool.stats.resource_invalidations;
    released = invalidations >= g_pool.logged_invalidations ? invalidations - g_pool.logged_invalidations : invalidations;
    g_pool.logged_invalidations = invalidations;
    if (released != 0u) {
      const PoolCpuTimer stats_timer{&g_perf_gate.block_us[kPerfBlockDrainPoolStats]};
      UpdatePoolStats();
    }
    mesh_waiting = g_pool.stats.mesh_queue;
    for (auto& [mesh_key, failure] : g_pool.failed_meshes) {
      if (g_pool.mesh_fail_lines_logged >= kPoolMeshFailLogLines) break;
      if (failure.logged) continue;
      failure.logged = true;
      g_pool.mesh_fail_lines_logged += 1u;
      failure_lines.push_back(renodx::utils::log::BuildString(
          "falcom_world::pool: mesh ", renodx::utils::log::AsHex(mesh_key), " failed: VS ",
          renodx::utils::log::AsHex(failure.vs_hash), ": ", failure.reason, " | captures ", failure.captures,
          ", VB usage ", failure.vb_usage, " flags ", failure.vb_flags, ", IB usage ", failure.ib_usage, " flags ",
          failure.ib_flags, " | written ", failure.written, ", vb size ", failure.vb_size, ", ib size ",
          failure.ib_size, ", vertex range ", failure.min_vertex, "..", failure.max_vertex, ", pos offset ",
          failure.pos_offset));
    }

    // prevWorld trace: pick the keys while some are waiting (every 30 frames),
    // give up on the ones that waited or ran too long, and write the file once
    // no key is waiting or active.
    PoolPrevTrace& trace = g_pool.prev_trace;
    if (trace.armed_frame != 0u && !trace.written) {
      bool waiting = false;
      for (auto& key : trace.keys) {
        if (key.state == PoolPrevTrace::KeyState::Waiting && frame > trace.armed_frame + kPoolTraceWaitFrames) {
          key.state = PoolPrevTrace::KeyState::GaveUp;
        }
        if (key.state == PoolPrevTrace::KeyState::Active && key.frames_recorded < kPoolTraceFrames
            && frame > key.selected_frame + kPoolTraceActiveFrames) {
          key.state = PoolPrevTrace::KeyState::GaveUp;
        }
        if (key.state == PoolPrevTrace::KeyState::Waiting) waiting = true;
      }
      if (waiting && frame % 30u == 0u) {
        // A: a far flip. B: a slow sway (moving a few times, only small steps).
        // Both come from the moving draw keys; the families table decides
        // whether a key's draws are indirect.
        const PoolDynamicMesh* far_entry = nullptr;
        const PoolDynamicMesh* sway = nullptr;
        uint64_t far_key = 0u;
        uint64_t sway_key = 0u;
        float far_score = 0.f;
        for (const auto& [mesh_key, entry] : g_pool.dynamic_keys) {
          if (!entry.moving_now || entry.indirect_sightings != 0u) continue;
          const auto family = g_pool.families.find(entry.vs_hash);
          if (family != g_pool.families.end() && family->second.indirect_draws != 0u) continue;
          if (frame <= entry.last_frame + kPoolMovingHoldFrames
              && (entry.max_meters >= kPoolTraceFarMeters || entry.max_basis >= kPoolTraceFarBasis)) {
            const float score = (std::max)(entry.max_meters, entry.max_basis);
            if (far_entry == nullptr || score > far_score || (score == far_score && mesh_key < far_key)) {
              far_entry = &entry;
              far_key = mesh_key;
              far_score = score;
            }
          } else if (frame <= entry.last_frame + kPoolMovingHoldFrames && entry.moving_sightings >= 3u && entry.max_meters < kPoolTraceSwayMeters
                     && entry.max_basis < kPoolTraceSwayBasis) {
            if (sway == nullptr || entry.moving_sightings > sway->moving_sightings
                || (entry.moving_sightings == sway->moving_sightings && mesh_key < sway_key)) {
              sway = &entry;
              sway_key = mesh_key;
            }
          }
        }
        if (far_entry != nullptr && trace.keys[0].state == PoolPrevTrace::KeyState::Waiting) {
          PoolPrevTrace::Key& key = trace.keys[0];
          key.state = PoolPrevTrace::KeyState::Active;
          key.mesh_key = far_key;
          key.vs_hash = far_entry->vs_hash;
          key.selected_frame = frame;
          key.max_meters = far_entry->max_meters;
          key.max_basis = far_entry->max_basis;
          key.moving_sightings = far_entry->moving_sightings;
          key.camera_sightings = far_entry->moving_sightings;
        }
        if (sway != nullptr && trace.keys[1].state == PoolPrevTrace::KeyState::Waiting) {
          PoolPrevTrace::Key& key = trace.keys[1];
          key.state = PoolPrevTrace::KeyState::Active;
          key.mesh_key = sway_key;
          key.vs_hash = sway->vs_hash;
          key.selected_frame = frame;
          key.max_meters = sway->max_meters;
          key.max_basis = sway->max_basis;
          key.moving_sightings = sway->moving_sightings;
          key.camera_sightings = sway->moving_sightings;
        }
        // C: an admitted instance seen in a camera view recently, never moving.
        if (trace.keys[2].state == PoolPrevTrace::KeyState::Waiting) {
          const ObservedInstance* still = nullptr;
          uint64_t still_key = 0u;
          for (const auto& [instance_key, observed] : g_pool.observations) {
            if (!observed.admitted || observed.camera_sightings < kPoolTraceStillSightings) continue;
            if (frame > observed.last_camera_frame + 60u) continue;
            if (g_pool.dynamic_keys.count(instance_key.mesh_key) != 0u) continue;
            const auto family = g_pool.families.find(observed.vs_hash);
            if (family != g_pool.families.end() && family->second.indirect_draws != 0u) continue;
            if (still == nullptr || instance_key.mesh_key < still_key) {
              still = &observed;
              still_key = instance_key.mesh_key;
            }
          }
          if (still != nullptr) {
            PoolPrevTrace::Key& key = trace.keys[2];
            key.state = PoolPrevTrace::KeyState::Active;
            key.mesh_key = still_key;
            key.vs_hash = still->vs_hash;
            key.selected_frame = frame;
            key.camera_sightings = still->camera_sightings;
          }
        }
      }
      bool open = false;
      for (const auto& key : trace.keys) {
        if (key.state == PoolPrevTrace::KeyState::Waiting || key.state == PoolPrevTrace::KeyState::Active) open = true;
      }
      if (!open) {
        trace.written = true;
        trace_done = true;
        trace_out = trace;
      }
    }
  }
  if (!summary.empty()) pool_log::i(summary);
  for (const std::string& line : failure_lines) pool_log::w(line);
  if (trace_done) WritePoolPrevTrace(trace_out);
  if (released != 0u && g_pool.log_captures.load(std::memory_order_relaxed)) {
    pool_log::i("falcom_world::pool: frame ", frame, ": ", released,
                          " tracked vertex/index buffers released, ", mesh_waiting, " meshes waiting");
  }
}

inline void ResetWorldPool() {
  if (g_gpu_capture.active.load(std::memory_order_relaxed)) ResetGpuCaptureEntries("pool reset");
  RetireAllBindlessAlbedoMirrors();  // A55: map change; outside g_pool.mutex (lock rule)
  std::lock_guard<std::mutex> lock(g_pool.mutex);
  g_pool.wind_keys.clear();
  g_pool.wind_sway.clear();
  g_pool.dynamic_indirect.clear();
  g_pool.alpha_maps = PoolAlphaDumpMaps{};
  for (auto& slot : g_pool.slots) {
    // Copies already recorded into a slot still land there; only forget them.
    if (!slot.resolving) {
      for (const DrawRecord& draw : slot.indirect_draws) ReleasePoolIndirectRefs(draw);
      slot.copies.clear();
      slot.indirect_draws.clear();
      slot.indirect_alpha.clear();
      slot.indirect_wind.clear();
      slot.used = 0u;
      slot.follow_used = 0u;
      slot.mesh_copies.clear();
      slot.mesh_used = 0u;
      slot.mesh_lane = 0u;
    }
  }
  g_pool.mesh_requests.clear();
  g_pool.uv_refresh_requests.clear();
  g_pool.uv_refresh_refused.clear();
  g_pool.uv_refreshed_uids.clear();
  g_pool.mesh_waiting.clear();
  g_pool.mesh_queued.clear();
  g_pool.mesh_retry.clear();
  g_pool.failed_meshes.clear();
  g_pool.mismatch_meshes.clear();
  g_pool.pending_lines.clear();
  g_pool.mesh_by_key.clear();
  g_pool.mesh_by_signature.clear();
  g_pool.keys_by_resource.clear();
  g_pool.invalidated_keys.clear();
  g_pool.retire_pending = false;
  g_pool.map_change_frame = 0u;
  g_pool.map_sweep_budget_skips = 0u;
  g_pool.episode_serial += 1u;
  g_pool.episode_start_frame = g_state.frame.load();
  g_pool.episode_fresh_from = 0u;
  g_pool.episode_reason = "pool reset";
  g_pool.map_sweep_skip_frame = 0u;
  g_pool.meshes.clear();
  g_pool.observations.clear();
  g_pool.admitted_keys.clear();
  g_pool.instances.clear();
  g_pool.near_index.clear();
  g_pool.schedule.clear();
  g_pool.families.clear();
  g_pool.alpha_refusals_by_vs.clear();
  g_pool.no_mesh_keys.clear();
  g_pool.no_mesh_keys_dropped = 0u;
  BumpPoolRevision(PoolRevisionSource::Reset);
  g_pool.stats = {};
  g_pool.motion_detail = {};
  g_pool.dynamic_keys.clear();
  g_pool.dynamic_applied = false;  // re-applied at the next present
  g_pool.alpha_keys.clear();
  g_pool.alpha_uv_requeued.clear();
  DrainPoolAlphaSources();
  g_pool.albedo_retry_at.clear();
  g_pool.albedo_material_keys.clear();
  g_pool.albedo_character_keys.clear();
  g_pool.albedo_planar_keys.clear();
  g_pool.albedo_multilayer_keys.clear();
  g_pool.albedo_static_keys.clear();
  g_pool.albedo_sliced_textures.clear();
  g_pool.albedo_key_texture.clear();
  g_pool.albedo_dead_textures.clear();
  g_pool.alpha_off_applied = false;
  g_pool.prev_trace = {};
  g_pool.logged_invalidations = 0u;
  g_pool.mismatch_lines_logged = 0u;
  g_pool.mesh_fail_lines_logged = 0u;
}

// ---------------------------------------------------------------------------
// Dumps.

inline std::filesystem::path PoolOutputDir() {
  auto path = renodx::utils::path::GetOutputPath() / "falcomengine-plus" / "world";
  std::error_code ec;
  std::filesystem::create_directories(path, ec);
  return path;
}

inline std::string PoolHashText(uint32_t hash) {
  char text[16] = {};
  std::snprintf(text, sizeof(text), "0x%08X", hash);
  return text;
}

// A float for the dump: game-supplied values may be NaN or infinite, which
// JSON cannot hold.
struct PoolJsonFloat {
  float value = 0.f;
};

inline std::ostream& operator<<(std::ostream& out, PoolJsonFloat number) {
  if (std::isfinite(number.value)) return out << number.value;
  return out << "null";
}

// Motion probe section of the dump (see PoolMotionStats). Also lists the
// meshes seen moving with how many instances of them were admitted: an object
// that moves and stops is admitted at every place it stops (ghosts).
inline void WritePoolMotion(std::ostringstream& out, const PoolMotionStats& motion, const PoolMotionDetail& detail,
                            const std::vector<WorldInstance>& instances) {
  std::unordered_map<uint64_t, uint32_t> admitted_by_key;
  std::unordered_map<uint64_t, uint32_t> vs_by_key;
  uint32_t admitted_of_moved = 0u;
  for (const WorldInstance& instance : instances) {
    if (detail.moved_mesh_keys.count(instance.mesh_key) == 0u) continue;
    admitted_of_moved += 1u;
    admitted_by_key[instance.mesh_key] += 1u;
    vs_by_key[instance.mesh_key] = instance.source_vs_hash;
  }
  const auto write_histogram = [&out](const char* name, const auto& buckets, auto bucket_name) {
    out << "\"" << name << "\": {";
    for (size_t i = 0; i < buckets.size(); ++i) {
      if (i != 0u) out << ", ";
      out << "\"" << bucket_name(i) << "\": " << buckets[i];
    }
    out << "}";
  };
  out << "  \"motion\": {\"repeat\": " << motion.repeat << ", \"first\": " << motion.first
      << ", \"exact\": " << motion.exact << ", \"nonfinite_prev\": " << motion.nonfinite
      << ", \"max_repeat_ulps\": " << motion.max_repeat_ulps
      << ", \"max_repeat_meters\": " << PoolJsonFloat{motion.max_repeat_meters} << ",\n    ";
  write_histogram("repeat_ulps", motion.repeat_ulps, PoolMotionUlpBucketName);
  out << ",\n    ";
  write_histogram("first_ulps", motion.first_ulps, PoolMotionUlpBucketName);
  out << ",\n    ";
  write_histogram("repeat_meters", motion.repeat_meters, PoolMotionMeterBucketName);
  out << ",\n    ";
  write_histogram("first_meters", motion.first_meters, PoolMotionMeterBucketName);
  out << ",\n    \"moved\": " << motion.moved << ", \"moved_repeat\": " << motion.moved_repeat
      << ", \"moved_indirect\": " << motion.moved_indirect << ", \"moved_camera\": " << motion.moved_camera
      << ", \"moved_light\": " << motion.moved_light << ", \"moving_draws\": " << motion.moving_draws
      << ", \"moving_draws_all\": " << motion.moving_draws_all
      << ", \"moving_draws_indirect\": " << motion.moving_draws_indirect
      << ", \"moving_draw_instances\": " << motion.moving_draw_instances
      << ", \"moved_meshes\": " << motion.moved_meshes
      << ", \"moved_meshes_capped\": " << (detail.moved_mesh_keys_full ? "true" : "false")
      << ", \"camera_repeat\": " << motion.camera_repeat << ", \"camera_repeat_exact\": " << motion.camera_repeat_exact
      << ", \"camera_zero_prev\": " << motion.camera_zero_prev << ", \"light_repeat\": " << motion.light_repeat
      << ", \"light_zero_prev\": " << motion.light_zero_prev << ", \"rule_moving\": " << motion.rule_moving
      << ", \"rule_stale\": " << motion.rule_stale
      << ", \"admitted_of_moved_meshes\": " << admitted_of_moved << ",\n    \"moved_mesh_admitted\": [";
  std::vector<std::pair<uint64_t, uint32_t>> by_count(admitted_by_key.begin(), admitted_by_key.end());
  std::sort(by_count.begin(), by_count.end(), [](const auto& a, const auto& b) {
    return a.second != b.second ? a.second > b.second : a.first < b.first;
  });
  for (size_t i = 0; i < by_count.size() && i < kPoolMotionMaxSamples; ++i) {
    if (i != 0u) out << ", ";
    out << "{\"mesh_key\": \"" << renodx::utils::log::AsHex(by_count[i].first) << "\", \"vs_hash\": \""
        << PoolHashText(vs_by_key[by_count[i].first]) << "\", \"admitted\": " << by_count[i].second << "}";
  }
  out << "]";
  const auto write_samples = [&out](const char* name, const std::vector<PoolMotionSample>& samples) {
    out << ",\n    \"" << name << "\": [";
    for (size_t i = 0; i < samples.size(); ++i) {
      const PoolMotionSample& sample = samples[i];
      out << (i != 0u ? ",\n      " : "\n      ") << "{\"vs_hash\": \"" << PoolHashText(sample.vs_hash)
          << "\", \"mesh_key\": \"" << renodx::utils::log::AsHex(sample.mesh_key) << "\", \"frame\": " << sample.frame
          << ", \"view\": \""
          << ((sample.pass & kPoolPassCamera) != 0u ? "camera" : (sample.pass & kPoolPassLight) != 0u ? "light" : "other")
          << "\", \"indirect\": " << (sample.indirect ? "true" : "false")
          << ", \"draw_instances\": " << sample.draw_instances << ", \"element\": " << sample.element
          << ", \"draw_moved\": " << sample.draw_moved << ", \"repeat\": " << (sample.repeat ? "true" : "false")
          << ", \"observed_frames\": " << sample.observed_frames
          << ", \"admitted\": " << (sample.admitted ? "true" : "false") << ", \"ulps\": " << sample.ulps
          << ", \"meters\": " << PoolJsonFloat{sample.meters} << ", \"basis\": " << PoolJsonFloat{sample.basis}
          << ", \"world\": [";
      for (uint32_t k = 0; k < kPoolWorldFloats; ++k) out << (k != 0u ? ", " : "") << PoolJsonFloat{sample.world[k]};
      out << "], \"prev_world\": [";
      for (uint32_t k = 0; k < kPoolWorldFloats; ++k) out << (k != 0u ? ", " : "") << PoolJsonFloat{sample.prev_world[k]};
      out << "]}";
    }
    out << "]";
  };
  write_samples("moved_samples", detail.moved_samples);
  write_samples("repeat_samples", detail.repeat_samples);
  write_samples("rule_stale_samples", detail.rule_stale_samples);
  out << "},\n";
}

// One draw key seen moving, for the dump (with its mesh, when captured).
struct PoolDynamicDumpEntry {
  uint64_t mesh_key = 0u;
  PoolDynamicMesh entry;
  bool has_mesh = false;
  uint32_t mesh_id = 0u;
  uint64_t mesh_uid = 0u;
  bool mesh_dynamic = false;
  bool mesh_alpha = false;
  uint32_t camera_draws = 0u;
  uint32_t light_draws = 0u;
  uint32_t triangles = 0u;
  float bbox_min[3] = {};
  float bbox_max[3] = {};
  uint32_t camera_visible_instances = 0u;  // dynamic instances of its mesh key that a camera VS drew
};

// Caller holds g_pool.mutex.
inline std::vector<PoolDynamicDumpEntry> SnapshotPoolDynamic() {
  std::vector<PoolDynamicDumpEntry> entries;
  entries.reserve(g_pool.dynamic_keys.size());
  std::unordered_map<uint64_t, uint32_t> camera_visible;
  for (const WorldInstance& instance : g_pool.instances) {
    if (instance.dynamic && GetPoolCameraVisibility(instance).camera_seen) camera_visible[instance.mesh_key] += 1u;
  }
  for (const auto& [key, entry] : g_pool.dynamic_keys) {
    PoolDynamicDumpEntry& out = entries.emplace_back();
    out.mesh_key = key;
    out.entry = entry;
    out.camera_visible_instances = camera_visible[key];
    const auto mesh_it = g_pool.mesh_by_key.find(key);
    if (mesh_it != g_pool.mesh_by_key.end() && mesh_it->second < g_pool.meshes.size()) {
      const WorldMesh& mesh = g_pool.meshes[mesh_it->second];
      out.has_mesh = true;
      out.mesh_id = mesh.mesh_id;
      out.mesh_uid = mesh.uid;
      out.mesh_dynamic = mesh.dynamic;
      out.mesh_alpha = mesh.alpha;
      out.camera_draws = mesh.camera_draws;
      out.light_draws = mesh.light_draws;
      out.triangles = mesh.triangle_count;
      std::memcpy(out.bbox_min, mesh.bbox_min, sizeof(out.bbox_min));
      std::memcpy(out.bbox_max, mesh.bbox_max, sizeof(out.bbox_max));
    }
  }
  std::sort(entries.begin(), entries.end(), [](const PoolDynamicDumpEntry& a, const PoolDynamicDumpEntry& b) {
    return a.entry.moving_sightings != b.entry.moving_sightings ? a.entry.moving_sightings > b.entry.moving_sightings
                                                                : a.mesh_key < b.mesh_key;
  });
  return entries;
}

// One mesh with a light draw seen in the last 600 frames, for the dump (shadow_coverage).
struct PoolShadowRow {
  uint64_t mesh_key = 0u;
  bool has_mesh = false;
  uint64_t mesh_uid = 0u;
  uint32_t vs_hash = 0u;
  uint32_t triangles = 0u;
  float bbox_min[3] = {};
  float bbox_max[3] = {};
  bool flagged = false;
  bool alpha = false;
  uint32_t last_light_frame = 0u;      // the last light sighting of its observations
  bool has_world = false;
  float world[kPoolWorldFloats] = {};  // observed translation: the matrix of that sighting (dynamic keys: entry.world)
  std::string failed_reason;
  uint32_t static_instance_count = 0u;
  bool has_dynamic = false;
  uint64_t records_from_light = 0u;
  uint32_t last_light_record_frame = 0u;
};

// Caller holds g_pool.mutex.
inline std::vector<PoolShadowRow> SnapshotPoolShadowCoverage(uint32_t frame) {
  std::unordered_map<uint64_t, PoolShadowRow> rows;
  for (const auto& [key, observed] : g_pool.observations) {
    if (observed.light_frames == 0u || observed.last_light_frame + 600u < frame) continue;
    PoolShadowRow& row = rows[key.mesh_key];
    row.mesh_key = key.mesh_key;
    if (!row.has_world || observed.last_light_frame > row.last_light_frame) {
      row.has_world = true;
      row.last_light_frame = observed.last_light_frame;
      row.vs_hash = observed.vs_hash;
      std::memcpy(row.world, observed.matrix, sizeof(row.world));
    }
  }
  for (const WorldInstance& instance : g_pool.instances) {
    const auto row = rows.find(instance.mesh_key);
    if (row != rows.end()) row->second.static_instance_count += 1u;
  }
  std::vector<PoolShadowRow> out;
  out.reserve(rows.size());
  for (auto& [key, row] : rows) {
    const auto mesh_it = g_pool.mesh_by_key.find(key);
    if (mesh_it != g_pool.mesh_by_key.end() && mesh_it->second < g_pool.meshes.size()) {
      const WorldMesh& mesh = g_pool.meshes[mesh_it->second];
      row.has_mesh = true;
      row.mesh_uid = mesh.uid;
      row.triangles = mesh.triangle_count;
      std::memcpy(row.bbox_min, mesh.bbox_min, sizeof(row.bbox_min));
      std::memcpy(row.bbox_max, mesh.bbox_max, sizeof(row.bbox_max));
      row.flagged = mesh.dynamic;
      row.alpha = mesh.alpha;
    }
    const auto failed = g_pool.failed_meshes.find(key);
    if (failed != g_pool.failed_meshes.end()) row.failed_reason = failed->second.reason;
    const auto dynamic_entry = g_pool.dynamic_keys.find(key);
    if (dynamic_entry != g_pool.dynamic_keys.end()) {
      row.has_dynamic = true;
      row.records_from_light = dynamic_entry->second.records_from_light;
      row.last_light_record_frame = dynamic_entry->second.last_light_record_frame;
      std::memcpy(row.world, dynamic_entry->second.world, sizeof(row.world));
    }
    out.push_back(row);
  }
  return out;
}

// P2b: the per-frame path of moving meshes. The record counts are reserved slots (validity is not read back).
inline void WritePoolP2b(std::ostringstream& out, const PoolStats& stats) {
  out << "  \"p2b\": {\"per_frame\": " << (g_pool.dynamic_per_frame.load() ? "true" : "false")
      << ", \"draws_last_present\": " << stats.dynamic_draws << ", \"copied_total\": " << stats.dynamic_copied
      << ", \"refused_total\": " << stats.dynamic_refused << ", \"deferred_total\": " << stats.dynamic_deferred
      << ", \"alpha_skipped_total\": " << stats.dynamic_alpha_skipped
      << ", \"records_last_present\": " << stats.dynamic_records
      << ", \"not_resident_last_present\": " << stats.dynamic_not_resident
      << ", \"arena_bytes_last_present\": " << stats.dynamic_arena_bytes
      << ", \"arena_capacity_bytes\": " << kPoolDynamicArenaBytes << ", \"records_capacity\": " << kPoolDynamicInstances
      << ", \"expand_cpu_ms\": " << PoolJsonFloat{stats.dynamic_expand_cpu_ms}
      << ", \"expand_gpu_ms\": " << PoolJsonFloat{stats.dynamic_expand_gpu_ms}
      << ", \"ready\": " << (stats.dynamic_ready ? "true" : "false")
      << ", \"expand_presents\": " << stats.dynamic_expand_presents << ", \"expand_empty_presents\": " << stats.dynamic_expand_empty
      << ", \"expand_failed_presents\": " << stats.dynamic_expand_failed
      << ", \"instance_count\": " << stats.dynamic_instance_count << ", \"trace_instance_count\": " << stats.dynamic_trace_count
      << ", \"trace_frame\": " << stats.dynamic_trace_frame << ", \"tlas_per_frame\": " << stats.dynamic_tlas_per_frame
      << ", \"tlas_dynamic_partition\": " << stats.dynamic_tlas_partition
      << ", \"tlas_flagged_skipped\": " << stats.dynamic_tlas_p2b_skipped
      << ", \"flagged_meshes_total\": " << stats.dynamic_flagged_total << ", \"flagged_meshes_resident\": " << stats.dynamic_flagged_resident
      << ", \"indirect_remaps_total\": " << stats.dynamic_indirect_remaps
      << ", \"indirect_unlearned_light_total\": " << stats.dynamic_indirect_unlearned
      << ", \"held_keys\": " << stats.dynamic_held_keys << ", \"held_emitted_last_present\": " << stats.dynamic_held_emitted << ", \"light_churn_flagged\": " << stats.dynamic_light_flagged
      << "},\n";
}

inline void WritePoolDynamic(std::ostringstream& out, const std::vector<PoolDynamicDumpEntry>& entries,
                             const PoolStats& stats) {
  out << "  \"dynamic\": {\"keys\": " << entries.size() << ", \"keys_seen\": " << stats.dynamic_keys
      << ", \"moving_keys\": " << stats.dynamic_moving_keys << ", \"released\": " << stats.dynamic_released
      << ", \"meshes_flagged\": " << stats.dynamic_meshes << ", \"marked\": " << stats.dynamic_meshes_marked
      << ", \"retired\": " << stats.dynamic_retired << ", \"blocked\": " << stats.dynamic_blocked
      << ", \"cap_drops\": " << stats.dynamic_cap_drops << ", \"on_screen_lag_last\": " << stats.on_screen_lag_last << ", \"on_screen_lag_max\": " << stats.on_screen_lag_max
      << ", \"entries\": [";
  for (size_t i = 0; i < entries.size(); ++i) {
    const PoolDynamicDumpEntry& item = entries[i];
    const PoolDynamicMesh& entry = item.entry;
    out << (i != 0u ? ",\n    " : "\n    ") << "{\"mesh_key\": \"" << renodx::utils::log::AsHex(item.mesh_key)
        << "\", \"vs_hash\": \"" << PoolHashText(entry.vs_hash) << "\", \"first_frame\": " << entry.first_frame
        << ", \"last_frame\": " << entry.last_frame << ", \"moving_sightings\": " << entry.moving_sightings
        << ", \"indirect_sightings\": " << entry.indirect_sightings
        << ", \"max_meters\": " << PoolJsonFloat{entry.max_meters} << ", \"max_basis\": " << PoolJsonFloat{entry.max_basis}
        << ", \"retired_instances\": " << entry.retired_instances << ", \"retired_orphans\": " << entry.retired_orphans
        << ", \"blocked\": " << entry.blocked << ", \"follows\": " << entry.follows
        << ", \"moving_now\": " << (entry.moving_now ? "true" : "false") << ", \"released\": " << entry.released
        << ", \"camera_visible_instances\": " << item.camera_visible_instances << ", \"records_from_camera\": " << entry.records_from_camera
        << ", \"records_from_light\": " << entry.records_from_light << ", \"last_camera_record_frame\": " << entry.last_camera_record_frame
        << ", \"last_light_record_frame\": " << entry.last_light_record_frame << ", \"refused_unflagged\": " << entry.refused_unflagged
        << ", \"refused_deferred\": " << entry.refused_deferred << ", \"refused_cap\": " << entry.refused_cap
        << ", \"refused_alpha\": " << entry.refused_alpha;
    if (item.has_mesh) {
      out << ", \"mesh_id\": " << item.mesh_id << ", \"mesh_uid\": " << item.mesh_uid
          << ", \"mesh_flagged\": " << (item.mesh_dynamic ? "true" : "false") << ", \"triangles\": " << item.triangles << ", \"light_draws\": " << item.light_draws
          << ", \"bbox_min\": [" << PoolJsonFloat{item.bbox_min[0]} << ", " << PoolJsonFloat{item.bbox_min[1]} << ", "
          << PoolJsonFloat{item.bbox_min[2]} << "], \"bbox_max\": [" << PoolJsonFloat{item.bbox_max[0]} << ", "
          << PoolJsonFloat{item.bbox_max[1]} << ", " << PoolJsonFloat{item.bbox_max[2]} << "]";
    } else {
      out << ", \"mesh_id\": null";
    }
    out << ", \"world\": [";
    for (uint32_t k = 0; k < kPoolWorldFloats; ++k) out << (k != 0u ? ", " : "") << PoolJsonFloat{entry.world[k]};
    out << "], \"prev_world\": [";
    for (uint32_t k = 0; k < kPoolWorldFloats; ++k) out << (k != 0u ? ", " : "") << PoolJsonFloat{entry.prev_world[k]};
    out << "]}";
  }
  out << "]},\n";
}

// world_pool.json "dynamic_candidates": meshes with light draws that are flagged now or were ever flagged, nearest the camera
// first; an entry whose mesh does not exist yet is listed with verdict "no_mesh". The verdict is the first rule that matches
// (diagnostic only).
inline void WritePoolDynamicCandidates(std::ostream& out, const std::vector<PoolDynamicDumpEntry>& entries,
                                       const PoolCameraInfo& camera, const PoolAlphaDumpMaps& alpha_maps, uint32_t frame) {
  struct Candidate {
    const PoolDynamicDumpEntry* item = nullptr;
    float translation[3] = {};
    float distance = 0.f;  // distance from the camera to the sighting translation (sighting_world_translation)
    float bbox_size = 0.f;
    bool resident = false;
    bool tlas_waiting = false;
    std::string verdict;
  };
  std::vector<Candidate> candidates;
  for (const PoolDynamicDumpEntry& item : entries) {
    if (item.has_mesh && item.light_draws == 0u) continue;
    Candidate& candidate = candidates.emplace_back();
    candidate.item = &item;
    const PoolDynamicMesh& entry = item.entry;
    PoolMatrixTranslation(entry.world, candidate.translation);
    float offset_sq = 0.f;
    float size_sq = 0.f;
    for (int k = 0; k < 3; ++k) {
      const float d = candidate.translation[k] - camera.position[k];
      offset_sq += d * d;
      const float s = item.bbox_max[k] - item.bbox_min[k];
      size_sq += s * s;
    }
    candidate.distance = std::sqrt(offset_sq);
    candidate.bbox_size = std::sqrt(size_sq);
    candidate.resident = alpha_maps.resident_uids.count(item.mesh_uid) != 0u;
    candidate.tlas_waiting = item.mesh_alpha && candidate.resident && alpha_maps.slice_of_uid.find(item.mesh_uid) == alpha_maps.slice_of_uid.end();
    if (!item.has_mesh) {
      candidate.verdict = "no_mesh";
    } else if (item.mesh_alpha) {
      candidate.verdict = "alpha_skipped";
    } else if (!candidate.resident) {
      candidate.verdict = "not_resident";
    } else if (!item.mesh_dynamic && entry.released > 0u) {
      candidate.verdict = "released_unflagged";
    } else if (entry.records_from_light == 0u || entry.last_light_record_frame + 60u < frame) {
      candidate.verdict = "no_light_records_since_frame " + std::to_string(entry.last_light_record_frame);
    } else {
      candidate.verdict = "p2b_light_records_ok";
    }
  }
  std::sort(candidates.begin(), candidates.end(), [](const Candidate& a, const Candidate& b) {
    return a.distance != b.distance ? a.distance < b.distance : a.item->mesh_key < b.item->mesh_key;
  });
  const size_t shown = (std::min)(candidates.size(), kPoolDumpMaxDynamicCandidates);
  out << "  \"dynamic_candidates\": [";
  for (size_t i = 0; i < shown; ++i) {
    const Candidate& c = candidates[i];
    const PoolDynamicDumpEntry& item = *c.item;
    const PoolDynamicMesh& entry = item.entry;
    // Mesh fields print null while the mesh does not exist (verdict no_mesh).
    const auto mesh_value = [&](auto value) {
      if (item.has_mesh) {
        out << value;
      } else {
        out << "null";
      }
    };
    out << (i != 0u ? ",\n    " : "\n    ") << "{\"mesh_uid\": ";
    mesh_value(item.mesh_uid);
    out << ", \"mesh_key\": \"" << renodx::utils::log::AsHex(item.mesh_key) << "\", \"vs_hash\": \"" << PoolHashText(entry.vs_hash)
        << "\", \"triangles\": ";
    mesh_value(item.triangles);
    out << ", \"bbox_size\": ";
    mesh_value(PoolJsonFloat{c.bbox_size});
    out << ", \"sighting_world_translation\": [" << PoolJsonFloat{c.translation[0]} << ", " << PoolJsonFloat{c.translation[1]} << ", "
        << PoolJsonFloat{c.translation[2]} << "], \"distance_m\": " << PoolJsonFloat{c.distance} << ", \"camera_draws\": ";
    mesh_value(item.camera_draws);
    out << ", \"light_draws\": ";
    mesh_value(item.light_draws);
    out << ", \"flagged_now\": ";
    mesh_value(item.mesh_dynamic ? "true" : "false");
    out << ", \"released\": " << entry.released << ", \"alpha\": ";
    mesh_value(item.mesh_alpha ? "true" : "false");
    out << ", \"tlas_waiting\": ";
    mesh_value(c.tlas_waiting ? "true" : "false");
    out << ", \"records_from_camera\": " << entry.records_from_camera << ", \"records_from_light\": " << entry.records_from_light
        << ", \"last_camera_record_frame\": " << entry.last_camera_record_frame
        << ", \"last_light_record_frame\": " << entry.last_light_record_frame << ", \"refused_alpha\": " << entry.refused_alpha
        << ", \"refused_deferred\": " << entry.refused_deferred << ", \"refused_cap\": " << entry.refused_cap
        << ", \"refused_unflagged\": " << entry.refused_unflagged << ", \"verdict\": \"" << c.verdict << "\"}";
  }
  out << "\n  ],\n";
}

// Camera visibility of the admitted instances, for the dump (see
// GetPoolCameraVisibility and camera_fade.hpp).
inline void WritePoolVisibilitySummary(
    std::ostringstream& out,
    const std::vector<WorldInstance>& instances,
    const std::vector<PoolCameraVisibility>& visibility,
    const std::vector<WorldMesh>& meshes,
    const PoolCameraInfo& camera,
    const PoolRegion& region,
    float near_fade_floor,
    uint64_t visibility_changes) {
  uint32_t camera_visible = 0u;
  uint32_t shadow_only = 0u;
  uint32_t shadow_only_in_region = 0u;
  uint32_t no_view = 0u;  // neither view recorded (observation gone, or a VS of another view)
  std::unordered_map<uint32_t, uint32_t> shadow_only_by_vs;
  uint32_t with_inputs = 0u;
  uint32_t from_camera = 0u;
  uint32_t from_light = 0u;
  uint32_t from_admission = 0u;
  uint32_t near_fade = 0u;
  uint32_t start_buckets[6] = {};  // <=0, 0-2, 2-5, 5-10, 10-20, >20 m
  uint32_t inv_range_zero = 0u;
  uint32_t unusable = 0u;
  float inv_range_min = 1e30f;
  float inv_range_max = -1e30f;
  uint32_t opacity_below_half = 0u;
  uint32_t flipped = 0u;
  uint32_t changed = 0u;
  uint32_t hidden_at_camera = 0u;
  struct Sample {
    size_t index = 0u;
    float distance = 0.f;
    float fade = 1.f;
    const char* reason = "";
  };
  std::vector<Sample> samples;
  const auto closest_distance = [&camera](const WorldInstance& instance) {
    float sum = 0.f;
    for (int k = 0; k < 3; ++k) {
      const float d = (std::max)((std::max)(instance.bounds_min[k] - camera.position[k], 0.f),
                                 camera.position[k] - instance.bounds_max[k]);
      sum += d * d;
    }
    return std::sqrt(sum);
  };
  for (size_t i = 0; i < instances.size() && i < visibility.size(); ++i) {
    const WorldInstance& instance = instances[i];
    const PoolCameraVisibility& entry = visibility[i];
    const bool in_region = camera.valid && PoolInstanceInRegion(instance, region);
    if (entry.camera_seen) {
      camera_visible += 1u;
    } else if (entry.light_seen) {
      shadow_only += 1u;
      shadow_only_by_vs[instance.source_vs_hash] += 1u;
      if (in_region) shadow_only_in_region += 1u;
    } else {
      no_view += 1u;
    }
    if (!entry.camera_seen && in_region) {
      samples.push_back({i, closest_distance(instance), 1.f, entry.light_seen ? "shadow-only" : "no view"});
    }
    if (!entry.inputs.valid) continue;
    with_inputs += 1u;
    if (std::strcmp(entry.source, "camera draw") == 0) {
      from_camera += 1u;
    } else if (std::strcmp(entry.source, "light draw") == 0) {
      from_light += 1u;
    } else {
      from_admission += 1u;
    }
    const float* param = entry.inputs.param;
    if (entry.inputs.color[3] < kCameraFadeShown) opacity_below_half += 1u;
    if (param[2] > 0.f) flipped += 1u;
    if (instance.visibility.valid
        && (instance.visibility.param[0] != param[0] || instance.visibility.param[1] != param[1]
            || instance.visibility.param[2] != param[2] || instance.visibility.color[3] != entry.inputs.color[3])) {
      changed += 1u;
    }
    if (!entry.camera_seen || !entry.near_fade) continue;
    if (!CameraFadeInputsUsable(param[0], param[1])) {
      unusable += 1u;
      continue;
    }
    near_fade += 1u;
    const float start = param[0];
    const int bucket = start <= 0.f ? 0 : start <= 2.f ? 1 : start <= 5.f ? 2 : start <= 10.f ? 3 : start <= 20.f ? 4 : 5;
    start_buckets[bucket] += 1u;
    if (param[1] == 0.f) inv_range_zero += 1u;
    inv_range_min = (std::min)(inv_range_min, param[1]);
    inv_range_max = (std::max)(inv_range_max, param[1]);
    if (!in_region) continue;
    const float distance = closest_distance(instance);
    const float fade = CameraNearFade(distance, start, param[1], near_fade_floor);
    if (fade < kCameraFadeShown) hidden_at_camera += 1u;
    if (fade < 1.f) samples.push_back({i, distance, fade, "near fade"});
  }
  // NaN distances sort last (as +infinity) so the comparator stays a strict weak ordering.
  std::sort(samples.begin(), samples.end(), [](const Sample& a, const Sample& b) {
    const float da = std::isnan(a.distance) ? std::numeric_limits<float>::infinity() : a.distance;
    const float db = std::isnan(b.distance) ? std::numeric_limits<float>::infinity() : b.distance;
    return da < db;
  });
  if (samples.size() > 24u) samples.resize(24u);
  std::vector<std::pair<uint32_t, uint32_t>> by_vs(shadow_only_by_vs.begin(), shadow_only_by_vs.end());
  std::sort(by_vs.begin(), by_vs.end(), [](const auto& a, const auto& b) { return a.second != b.second ? a.second > b.second : a.first < b.first; });
  if (by_vs.size() > 12u) by_vs.resize(12u);

  out << "  \"visibility\": {\"instances\": " << instances.size()
      << ", \"camera_visible\": " << camera_visible
      << ", \"shadow_only\": " << shadow_only
      << ", \"shadow_only_in_region\": " << shadow_only_in_region
      << ", \"no_view\": " << no_view
      << ", \"shadow_only_by_vs\": {";
  for (size_t v = 0; v < by_vs.size(); ++v) {
    if (v != 0u) out << ", ";
    out << "\"" << PoolHashText(by_vs[v].first) << "\": " << by_vs[v].second;
  }
  out << "}"
      << ", \"with_inputs\": " << with_inputs
      << ", \"inputs_from\": {\"camera_draw\": " << from_camera << ", \"light_draw\": " << from_light
      << ", \"admission\": " << from_admission << "}"
      << ", \"near_fade\": " << near_fade
      << ", \"near_fade_start_m\": {\"<=0\": " << start_buckets[0] << ", \"0-2\": " << start_buckets[1]
      << ", \"2-5\": " << start_buckets[2] << ", \"5-10\": " << start_buckets[3] << ", \"10-20\": " << start_buckets[4]
      << ", \">20\": " << start_buckets[5] << "}"
      << ", \"near_fade_inv_range\": {\"min\": " << PoolJsonFloat{inv_range_min <= inv_range_max ? inv_range_min : 0.f}
      << ", \"max\": " << PoolJsonFloat{inv_range_min <= inv_range_max ? inv_range_max : 0.f} << ", \"zero\": " << inv_range_zero
      << ", \"not_finite\": " << unusable << "}"
      << ", \"opacity_below_half\": " << opacity_below_half
      << ", \"dither_flip\": " << flipped
      << ", \"changed_since_admission\": " << changed
      << ", \"visibility_changes\": " << visibility_changes
      << ", \"hidden_at_camera\": " << hidden_at_camera
      << ", \"samples\": [";
  for (size_t s = 0; s < samples.size(); ++s) {
    const WorldInstance& instance = instances[samples[s].index];
    const PoolCameraVisibility& entry = visibility[samples[s].index];
    const WorldMesh* mesh = instance.mesh_id < meshes.size() ? &meshes[instance.mesh_id] : nullptr;
    if (s != 0u) out << ",";
    out << "\n    {\"reason\": \"" << samples[s].reason << "\""
        << ", \"mesh_uid\": " << (mesh != nullptr ? mesh->uid : 0u)
        << ", \"vs_hash\": \"" << PoolHashText(instance.source_vs_hash) << "\""
        << ", \"position\": [" << PoolJsonFloat{instance.matrix[3]} << ", " << PoolJsonFloat{instance.matrix[7]} << ", " << PoolJsonFloat{instance.matrix[11]} << "]"
        << ", \"bounds_min\": [" << PoolJsonFloat{instance.bounds_min[0]} << ", " << PoolJsonFloat{instance.bounds_min[1]} << ", " << PoolJsonFloat{instance.bounds_min[2]} << "]"
        << ", \"bounds_max\": [" << PoolJsonFloat{instance.bounds_max[0]} << ", " << PoolJsonFloat{instance.bounds_max[1]} << ", " << PoolJsonFloat{instance.bounds_max[2]} << "]"
        << ", \"triangles\": " << (mesh != nullptr ? mesh->triangle_count : 0u)
        << ", \"closest_distance\": " << PoolJsonFloat{samples[s].distance}
        << ", \"fade_at_closest\": " << PoolJsonFloat{samples[s].fade}
        << ", \"start\": " << PoolJsonFloat{entry.inputs.param[0]}
        << ", \"inv_range\": " << PoolJsonFloat{entry.inputs.param[1]}
        << ", \"opacity\": " << PoolJsonFloat{entry.inputs.color[3]}
        << ", \"inputs\": \"" << entry.source << "\""
        << ", \"camera_ps\": \"" << PoolHashText(entry.camera_ps_hash) << "\""
        << ", \"camera_frames\": " << entry.camera_frames
        << ", \"light_frames\": " << entry.light_frames
        << ", \"mesh_camera_draws\": " << (mesh != nullptr ? mesh->camera_draws : 0u)
        << ", \"mesh_light_draws\": " << (mesh != nullptr ? mesh->light_draws : 0u) << "}";
  }
  out << "\n  ]},\n";
}

// poison_staging diagnostics of one read (world_pool.json "staging").
inline void WritePoolStagingDiag(std::ostream& out, const PoolStagingDiag& diag) {
  static constexpr char kHex[] = "0123456789abcdef";
  out << "{\"slot\": " << diag.slot << ", \"ordinal\": " << diag.ordinal << ", \"staging_offset\": " << diag.staging_offset
      << ", \"copied\": " << diag.copied << ", \"begin_mod16\": " << diag.begin_mod16
      << ", \"sentinel_words\": " << diag.sentinel_words << ", \"sentinel_head\": " << diag.sentinel_head
      << ", \"head_words\": " << diag.head_words << ", \"head_hash\": \"" << renodx::utils::log::AsHex(diag.head_hash)
      << "\", \"head_class\": \"" << diag.head_class << "\", \"head\": \"";
  for (uint32_t k = 0; k < diag.head_bytes; ++k) out << kHex[diag.head[k] >> 4] << kHex[diag.head[k] & 15u];
  out << "\"}";
}

// world_pool.json: the captures of a mesh, oldest first.
inline void WritePoolCaptureRecords(std::ostream& out, const std::vector<PoolCaptureRecord>& records) {
  out << "[";
  for (size_t i = 0; i < records.size(); ++i) {
    const PoolCaptureRecord& record = records[i];
    if (i != 0u) out << ", ";
    out << "{\"frame\": " << record.frame
        << ", \"indices_frame\": " << record.indices_frame
        << ", \"vertices_frame\": " << record.vertices_frame
        << ", \"indices_served_indirect\": " << (record.indices_served_indirect ? "true" : "false")
        << ", \"vertices_served_indirect\": " << (record.vertices_served_indirect ? "true" : "false")
        << ", \"indices_source_offset\": " << record.indices_source_offset
        << ", \"vertices_source_offset\": " << record.vertices_source_offset
        << ", \"min_vertex\": " << record.min_vertex << ", \"max_vertex\": " << record.max_vertex
        << ", \"indices_raw_hash\": \"" << renodx::utils::log::AsHex(record.indices_raw_hash) << "\""
        << ", \"vertices_raw_hash\": \"" << renodx::utils::log::AsHex(record.vertices_raw_hash) << "\""
        << ", \"signature\": \"" << renodx::utils::log::AsHex(record.signature) << "\""
        << ", \"index_signature\": \"" << renodx::utils::log::AsHex(record.index_signature) << "\""
        << ", \"written\": " << (record.written ? "true" : "false")
        << ", \"vertices\": " << record.vertices << ", \"triangles\": " << record.triangles
        << ", \"first_diff_triangle\": " << record.first_diff_triangle
        << ", \"differing_triangles\": " << record.differing_triangles << ", \"before\": [";
    for (size_t k = 0; k < 9u; ++k) out << (k != 0u ? ", " : "") << PoolJsonFloat{record.before[k]};
    out << "], \"after\": [";
    for (size_t k = 0; k < 9u; ++k) out << (k != 0u ? ", " : "") << PoolJsonFloat{record.after[k]};
    out << "]";
    if (record.staging.poisoned) {
      out << ", \"staging\": ";
      WritePoolStagingDiag(out, record.staging);
    }
    out << "}";
  }
  out << "]";
}

// Quotes and backslashes escaped, control characters dropped (JSON string body).
inline std::string PoolJsonEscape(const std::string& text) {
  std::string escaped;
  for (const char c : text) {
    if (c == '"' || c == '\\') escaped.push_back('\\');
    if (static_cast<unsigned char>(c) >= 0x20u) escaped.push_back(c);
  }
  return escaped;
}

// world_pool.json "shadow_coverage": meshes with a light draw seen in the last 600 frames, nearest the camera first. The
// verdict is the first rule that matches (diagnostic only).
inline void WritePoolShadowCoverage(std::ostream& out, const std::vector<PoolShadowRow>& rows, const PoolCameraInfo& camera,
                                    uint32_t frame) {
  struct Candidate {
    const PoolShadowRow* row = nullptr;
    float translation[3] = {};
    float distance = 0.f;
    std::string verdict;
  };
  std::vector<Candidate> candidates;
  for (const PoolShadowRow& row : rows) {
    Candidate& candidate = candidates.emplace_back();
    candidate.row = &row;
    float offset_sq = 0.f;
    if (row.has_world) {
      PoolMatrixTranslation(row.world, candidate.translation);
      for (int k = 0; k < 3; ++k) {
        const float d = candidate.translation[k] - camera.position[k];
        offset_sq += d * d;
      }
    }
    candidate.distance = std::sqrt(offset_sq);
    if (!row.has_mesh) {
      candidate.verdict = "no_mesh";
    } else if (!row.failed_reason.empty()) {
      candidate.verdict = "mesh_failed:" + row.failed_reason;
    } else if (row.alpha && row.flagged) {
      candidate.verdict = "alpha_dynamic_skipped";
    } else if (row.static_instance_count > 0u) {
      candidate.verdict = "covered_static";
    } else if (row.has_dynamic && row.records_from_light > 0u && row.last_light_record_frame + kPoolMovingHoldFrames >= frame) {
      candidate.verdict = "covered_p2b";
    } else if (!row.flagged) {
      candidate.verdict = "no_admitted_instance";
    } else {
      candidate.verdict = "no_light_records_since_frame " + std::to_string(row.last_light_record_frame);
    }
  }
  std::sort(candidates.begin(), candidates.end(), [](const Candidate& a, const Candidate& b) {
    if (a.row->has_world != b.row->has_world) return a.row->has_world;
    return a.distance != b.distance ? a.distance < b.distance : a.row->mesh_key < b.row->mesh_key;
  });
  const size_t shown = (std::min)(candidates.size(), kPoolDumpMaxShadowCoverage);
  out << "  \"shadow_coverage\": [";
  for (size_t i = 0; i < shown; ++i) {
    const Candidate& c = candidates[i];
    const PoolShadowRow& row = *c.row;
    // Mesh fields print null while the mesh does not exist (verdict no_mesh); the translation while no sighting exists.
    const auto mesh_value = [&](auto value) {
      if (row.has_mesh) {
        out << value;
      } else {
        out << "null";
      }
    };
    out << (i != 0u ? ",\n    " : "\n    ") << "{\"mesh_uid\": ";
    mesh_value(row.mesh_uid);
    out << ", \"mesh_key\": \"" << renodx::utils::log::AsHex(row.mesh_key) << "\", \"vs_hash\": \"" << PoolHashText(row.vs_hash)
        << "\", \"triangles\": ";
    mesh_value(row.triangles);
    out << ", \"bbox_size\": ";
    if (row.has_mesh) {
      float size_sq = 0.f;
      for (int k = 0; k < 3; ++k) {
        const float s = row.bbox_max[k] - row.bbox_min[k];
        size_sq += s * s;
      }
      out << PoolJsonFloat{std::sqrt(size_sq)};
    } else {
      out << "null";
    }
    out << ", \"observed_world_translation\": ";
    if (row.has_world) {
      out << "[" << PoolJsonFloat{c.translation[0]} << ", " << PoolJsonFloat{c.translation[1]} << ", " << PoolJsonFloat{c.translation[2]} << "]";
    } else {
      out << "null";
    }
    out << ", \"distance_m\": ";
    if (row.has_world) {
      out << PoolJsonFloat{c.distance};
    } else {
      out << "null";
    }
    out << ", \"last_light_draw_frame\": " << row.last_light_frame << ", \"static_instance_count\": " << row.static_instance_count
        << ", \"flagged_now\": ";
    mesh_value(row.flagged ? "true" : "false");
    out << ", \"alpha\": ";
    mesh_value(row.alpha ? "true" : "false");
    out << ", \"verdict\": \"" << PoolJsonEscape(c.verdict) << "\"}";
  }
  out << "\n  ],\n";
}

struct PoolAlphaKeyDump {
  uint64_t key = 0u;
  int64_t mesh_id = -1;  // -1: no mesh yet
  PoolAlphaState state;
};

// An alpha draw key with no mesh and its state (alpha_no_mesh_keys in world_pool.json).
struct PoolNoMeshDump {
  uint64_t key = 0u;
  PoolNoMeshKey seen;
  const char* state = "none";
  const char* reason = "";
};

inline const char* PoolUvVerdictName(PoolUvVerdict verdict) {
  switch (verdict) {
    case PoolUvVerdict::NotEvaluated:              return "not_evaluated";
    case PoolUvVerdict::Ok:                        return "ok";
    case PoolUvVerdict::NoTexcoord:                return "no_texcoord";
    case PoolUvVerdict::TexcoordOtherSlot:         return "texcoord_other_slot";
    case PoolUvVerdict::TexcoordUnsupportedFormat: return "texcoord_unsupported_format";
    case PoolUvVerdict::TexcoordBeyondStride:      return "texcoord_beyond_stride";
  }
  return "unknown";
}

inline const char* PoolNormalVerdictName(PoolNormalVerdict verdict) {
  switch (verdict) {
    case PoolNormalVerdict::NotEvaluated:      return "not_evaluated";
    case PoolNormalVerdict::Ok:                return "ok";
    case PoolNormalVerdict::NoNormal:          return "no_normal";
    case PoolNormalVerdict::OtherSlot:         return "other_slot";
    case PoolNormalVerdict::UnsupportedFormat: return "unsupported_format";
    case PoolNormalVerdict::BeyondStride:      return "beyond_stride";
    case PoolNormalVerdict::Count:             break;
  }
  return "unknown";
}

// Dump order: the flagged entries (alpha or wind rest pose) first, the rest after; each group keeps its order.
inline std::vector<size_t> PoolDumpOrder(const std::vector<uint8_t>& first) {
  std::vector<size_t> order(first.size());
  for (size_t i = 0; i < order.size(); ++i) order[i] = i;
  std::stable_partition(order.begin(), order.end(), [&first](size_t i) { return first[i] != 0u; });
  return order;
}

template <typename T>
inline std::vector<T> PoolReorder(const std::vector<T>& values, const std::vector<size_t>& order) {
  std::vector<T> out;
  out.reserve(order.size());
  for (const size_t i : order) out.push_back(values[i]);
  return out;
}

inline void WritePoolAlphaMaterial(std::ostream& out, const PoolAlphaMaterial& material) {
  out << "{\"view\": \"" << renodx::utils::log::AsHex(material.view) << "\", \"resource\": \""
      << renodx::utils::log::AsHex(material.resource) << "\", \"threshold\": " << PoolJsonFloat{material.threshold}
      << ", \"scroll\": [" << PoolJsonFloat{material.scroll[0]} << ", " << PoolJsonFloat{material.scroll[1]}
      << "], \"swizzle\": " << material.swizzle << "}";
}

// The alpha evidence of a key or a mesh, as fields of its object (leading comma each).
inline void WritePoolAlphaEvidence(std::ostream& out, const PoolAlphaMaterialState& state, const PoolAlphaLayout& layout) {
  const uint32_t element_count = (std::min)(layout.element_total, kPoolLayoutElementsMax);
  out << ", \"uv_verdict\": \"" << PoolUvVerdictName(layout.verdict) << "\""
      << ", \"normal_verdict\": \"" << PoolNormalVerdictName(layout.normal_verdict) << "\""
      << ", \"uv\": {\"exists\": " << (layout.uv_exists ? "true" : "false") << ", \"slot\": " << layout.uv_slot
      << ", \"offset\": " << layout.uv_offset << ", \"format\": " << layout.uv_format << "}"
      << ", \"vertex_stride\": " << layout.vertex_stride << ", \"layout_element_total\": " << layout.element_total
      << ", \"layout_elements\": [";
  for (uint32_t i = 0; i < element_count; ++i) {
    const PoolLayoutElement& element = layout.elements[i];
    out << (i != 0u ? ", " : "") << "{\"semantic\": \"" << PoolJsonEscape(element.semantic) << "\", \"index\": " << element.index
        << ", \"slot\": " << element.slot << ", \"offset\": " << element.offset << ", \"format\": " << element.format << "}";
  }
  out << "], \"vbs_known\": " << (layout.vbs_known ? "true" : "false") << ", \"vertex_buffer_slots\": [";
  for (uint32_t i = 0; i < layout.vbs.count; ++i) {
    const PoolVertexBufferSlot& slot = layout.vbs.slots[i];
    out << (i != 0u ? ", " : "") << "{\"slot\": " << slot.slot << ", \"handle\": \"" << renodx::utils::log::AsHex(slot.handle)
        << "\", \"stride\": " << slot.stride << ", \"offset\": " << slot.offset << "}";
  }
  out << "], \"conflict_fields\": " << static_cast<uint32_t>(state.conflict_fields) << ", \"conflict_first\": ";
  WritePoolAlphaMaterial(out, state.material);
  out << ", \"conflict_incoming\": ";
  WritePoolAlphaMaterial(out, state.conflict_incoming);
}

// world_pool.json: one failed mesh (mesh_failed and failed_meshes_detail): its draw, reads and capture history.
inline void WritePoolFailedMesh(std::ostream& out, uint64_t key, const PoolMeshFailure& failure,
                                const std::unordered_map<uint32_t, PoolFamilyStats>& families) {
  const auto family = families.find(failure.vs_hash);
  out << "\n    {\"key\": \"" << renodx::utils::log::AsHex(key) << "\", \"reason\": \"" << failure.reason << "\""
      << ", \"vs_hash\": \"" << PoolHashText(failure.vs_hash) << "\""
      << ", \"class\": \""
      << contract::VsClassName(family != families.end() ? static_cast<contract::VsClass>(family->second.vs_class) : contract::VsClass::Unclassified)
      << "\""
      << ", \"frame\": " << failure.frame
      << ", \"captures\": " << failure.captures
      << ", \"index_count\": " << failure.index_count
      << ", \"first_index\": " << failure.first_index
      << ", \"base_vertex\": " << failure.base_vertex
      << ", \"vertex_stride\": " << failure.vertex_stride
      << ", \"min_vertex\": " << failure.min_vertex
      << ", \"max_vertex\": " << failure.max_vertex
      << ", \"vb_size\": " << failure.vb_size
      << ", \"ib_size\": " << failure.ib_size
      << ", \"from_indirect\": " << (failure.from_indirect ? "true" : "false")
      << ", \"pos_offset\": " << failure.pos_offset
      << ", \"vb_usage\": " << failure.vb_usage << ", \"vb_flags\": " << failure.vb_flags
      << ", \"ib_usage\": " << failure.ib_usage << ", \"ib_flags\": " << failure.ib_flags
      << ", \"written\": " << (failure.written ? "true" : "false")
      << ", \"phase\": \"" << PoolMeshPhaseName(failure.phase) << "\""
      << ", \"index_size\": " << failure.index_size
      << ", \"instance_count\": " << failure.instance_count
      << ", \"vb_handle\": \"" << renodx::utils::log::AsHex(failure.vb_handle) << "\""
      << ", \"ib_handle\": \"" << renodx::utils::log::AsHex(failure.ib_handle) << "\""
      << ", \"vb_offset\": " << failure.vb_offset << ", \"ib_offset\": " << failure.ib_offset
      << ", \"buffer_key\": \"" << renodx::utils::log::AsHex(failure.buffer_key) << "\""
      << ", \"raw_index_min\": " << failure.raw_index_min << ", \"raw_index_max\": " << failure.raw_index_max
      << ", \"first_raw\": [";
  for (size_t k = 0; k < kPoolFirstRawCount; ++k) out << (k != 0u ? ", " : "") << failure.first_raw[k];
  out << "], \"raw_hash\": \"" << renodx::utils::log::AsHex(failure.raw_hash) << "\""
      << ", \"history\": ";
  WritePoolCaptureRecords(out, failure.history);
  if (failure.staging.poisoned) {
    out << ", \"staging\": ";
    WritePoolStagingDiag(out, failure.staging);
  }
  out << "}";
}

// world_pool.json: one mesh whose captures disagreed (mesh_mismatches and mismatch_meshes_detail): its draw and history.
inline void WritePoolMismatchMesh(std::ostream& out, uint64_t key, const PoolMeshMismatch& mismatch,
                                  const std::unordered_map<uint64_t, PoolMeshFailure>& failed_meshes,
                                  const std::vector<WorldMesh>& meshes) {
  const auto failed = failed_meshes.find(key);
  bool admitted = false;
  for (const WorldMesh& mesh : meshes) admitted = admitted || mesh.mesh_key == key;
  out << "\n    {\"key\": \"" << renodx::utils::log::AsHex(key) << "\", \"draw_frame\": " << mismatch.draw_frame
      << ", \"draw_serial\": " << mismatch.draw_serial << ", \"outcome\": \"";
  if (failed != failed_meshes.end()) {
    out << failed->second.reason;
  } else if (admitted) {
    out << "admitted after " << mismatch.history.size() << " captures";
  } else {
    out << "pending";
  }
  out << "\", \"history\": ";
  WritePoolCaptureRecords(out, mismatch.history);
  out << "}";
}

// A camera-visible dynamic instance not followed for more than kPoolDumpStaleFrames frames (world_pool.json "stale_dynamic").
struct PoolStaleDynamicDump {
  uint64_t id = 0u;
  uint64_t mesh_key = 0u;
  uint64_t mesh_uid = 0u;
  uint32_t last_follow_frame = 0u;
  uint32_t last_seen = 0u;
  uint32_t since_follow = 0u;
  uint64_t follows = 0u;
  bool orphan = false;
};

inline void DumpWorldPool(bool hide_camera_hidden = true) {
  const uint32_t frame = g_state.frame.load();
  std::vector<WorldMesh> meshes;
  std::unordered_map<uint32_t, std::pair<uint32_t, uint32_t>> forward_env_camera_counts;  // hash -> meshes, camera draws
  std::vector<WorldInstance> instances;
  std::vector<PoolCameraVisibility> visibility;  // per instance
  std::unordered_map<uint32_t, PoolFamilyStats> families;
  std::unordered_map<uint32_t, PoolRefusalCounts> alpha_refusals;
  PoolStats stats;
  PoolTlasTiming tlas_timing;
  uint64_t alpha_key_count = 0u;
  uint64_t alpha_held_vertex_bytes = 0u;  // vertex bytes held by requests in the Uvs phase
  PoolAlphaGpuStats alpha_gpu;
  PoolAlbedoGpuStats albedo_gpu;
  std::vector<PoolAlbedoSourceDump> albedo_live_list;
  std::vector<PoolAlphaKeyDump> alpha_keys;
  std::vector<std::pair<uint64_t, int64_t>> wind_keys_dump;  // wind rest-pose keys with their mesh ids (-1: no mesh)
  PoolAlphaDumpMaps alpha_maps;
  size_t wind_alpha_overlap = 0u;  // wind rest-pose keys that are also alpha keys
  std::unordered_set<uint64_t> sourced_uids;                 // mesh uids with a source copy
  std::vector<uint8_t> instance_alpha, instance_wind;        // per instance (the instance order of the dump)
  PoolMotionDetail motion_detail;
  std::vector<PoolDynamicDumpEntry> dynamic;
  std::vector<PoolShadowRow> shadow;
  std::vector<PoolStaleDynamicDump> stale_dynamic;
  std::unordered_map<uint64_t, PoolMeshFailure> failed_meshes;
  std::unordered_map<uint64_t, PoolMeshMismatch> mismatch_meshes;
  std::vector<uint32_t> last_seen;  // per instance (PoolInstanceLastSeen)
  std::unordered_map<uint64_t, PoolMeshRetry> mesh_retry;
  std::vector<PoolNoMeshDump> no_mesh;
  uint64_t no_mesh_dropped = 0u;
  std::unordered_map<uint64_t, PoolUvRefusal> uv_refusals;
  PoolRegion region;
  PoolInspectRecord inspect;
  const PoolCameraInfo camera = GetPoolCameraInfo();
  bool scene_fade = false;
  float near_fade_floor = 0.f;
  float map_alpha = 1.f;
  bool dynamic_applied = false;
  size_t wind_sway_keys = 0u;
  size_t wind_vs_instances = 0u;      // instances of wind-class families
  size_t wind_vs_alpha = 0u;          // of those: alpha-tested mesh
  size_t wind_vs_in_keys = 0u;        // of those: admitted as wind rest pose
  size_t wind_vs_with_inputs = 0u;    // of those: sway inputs read for the key
  size_t alpha_wind_not_swayed = 0u;  // alpha wind instances not in wind_keys
  uint64_t alpha_held_bytes_max = 0u;
  {
    std::lock_guard<std::mutex> lock(g_state.mutex);
    scene_fade = g_state.camera.has_fade;
    near_fade_floor = g_state.camera.near_fade_floor;
    map_alpha = g_state.camera.map_alpha;
  }
  const contract::RegistryCounts registry_counts = contract::SnapshotRegistryCounts();
  const contract::RegistryEntries registry_entries = contract::SnapshotRegistryEntries();
  const std::vector<contract::ForwardEnvInfo> forward_env = contract::SnapshotForwardEnv();
  {
    std::lock_guard<std::mutex> lock(g_pool.mutex);
    UpdatePoolStats();
    meshes = g_pool.meshes;
    for (const WorldMesh& mesh : meshes) {
      if (mesh.camera_ps_hash == 0u) continue;
      auto& [mesh_count, draw_count] = forward_env_camera_counts[mesh.camera_ps_hash];
      mesh_count += 1u;
      draw_count += mesh.camera_draws;
    }
    instances = g_pool.instances;
    visibility.reserve(instances.size());
    for (const WorldInstance& instance : instances) {
      visibility.push_back(GetPoolCameraVisibility(instance));
      last_seen.push_back(PoolInstanceLastSeen(instance));
      const bool alpha = PoolInstanceAlpha(instance);
      const bool in_wind_keys = g_pool.wind_keys.count(instance.mesh_key) != 0u;
      instance_alpha.push_back(alpha ? 1u : 0u);
      instance_wind.push_back(in_wind_keys ? 1u : 0u);
      const auto family = g_pool.families.find(instance.source_vs_hash);
      if (family != g_pool.families.end() && family->second.vs_class == static_cast<uint8_t>(contract::VsClass::Wind)) {
        wind_vs_instances += 1u;
        if (alpha) wind_vs_alpha += 1u;
        if (in_wind_keys) wind_vs_in_keys += 1u;
        if (g_pool.wind_sway.count(instance.mesh_key) != 0u) wind_vs_with_inputs += 1u;
        if (alpha && !in_wind_keys) alpha_wind_not_swayed += 1u;  // alpha wind instance whose key is not in wind_keys
      }
    }
    const auto newest = PoolNewestSeenByKey(last_seen);
    for (size_t i = 0; i < instances.size(); ++i) {
      const WorldInstance& instance = instances[i];
      if (!instance.dynamic || !visibility[i].camera_seen || instance.last_follow_frame + kPoolDumpStaleFrames >= frame) continue;
      PoolStaleDynamicDump& stale = stale_dynamic.emplace_back();
      stale.id = instance.id;
      stale.mesh_key = instance.mesh_key;
      stale.mesh_uid = instance.mesh_id < meshes.size() ? meshes[instance.mesh_id].uid : 0u;
      stale.last_follow_frame = instance.last_follow_frame;
      stale.last_seen = last_seen[i];
      stale.since_follow = frame - instance.last_follow_frame;
      stale.follows = instance.follows;
      stale.orphan = PoolInstanceIsOrphan(instance, last_seen[i], frame, newest);
    }
    families = g_pool.families;
    alpha_refusals = g_pool.alpha_refusals_by_vs;
    stats = g_pool.stats;
    tlas_timing = g_pool.tlas_timing;
    alpha_key_count = g_pool.alpha_keys.size();
    for (const auto& entry : g_pool.mesh_requests) alpha_held_vertex_bytes += entry.second.vertex_bytes.size();
    alpha_gpu = g_pool.alpha_gpu;
    albedo_gpu = g_pool.albedo_gpu;
    albedo_live_list = g_pool.albedo_live_list;
    alpha_maps = g_pool.alpha_maps;
    for (const WorldMesh& mesh : g_pool.meshes) {
      if (g_pool.alpha_key_source.count(mesh.mesh_key) != 0u) sourced_uids.insert(mesh.uid);
    }
    for (const uint64_t key : g_pool.wind_keys) {
      const auto mesh_it = g_pool.mesh_by_key.find(key);
      wind_keys_dump.emplace_back(key, mesh_it == g_pool.mesh_by_key.end() ? int64_t{-1} : static_cast<int64_t>(mesh_it->second));
      if (g_pool.alpha_keys.count(key) != 0u) wind_alpha_overlap += 1u;
    }
    for (const auto& [key, state] : g_pool.alpha_keys) {
      const auto mesh_it = g_pool.mesh_by_key.find(key);
      alpha_keys.push_back({key, mesh_it == g_pool.mesh_by_key.end() ? -1 : static_cast<int64_t>(mesh_it->second), state});
    }
    failed_meshes = g_pool.failed_meshes;
    mismatch_meshes = g_pool.mismatch_meshes;
    mesh_retry = g_pool.mesh_retry;
    no_mesh_dropped = g_pool.no_mesh_keys_dropped;
    uv_refusals = g_pool.uv_refresh_refused;
    for (const auto& [key, seen] : g_pool.no_mesh_keys) {
      if (g_pool.mesh_by_key.count(key) != 0u || g_pool.alpha_keys.count(key) == 0u) continue;
      PoolNoMeshDump row{key, seen};
      const auto request = g_pool.mesh_requests.find(key);
      const auto failed = g_pool.failed_meshes.find(key);
      if (request != g_pool.mesh_requests.end()) {
        row.state = request->second.in_flight ? "in_flight" : "queued";
      } else if (g_pool.mesh_retry.count(key) != 0u) {
        row.state = "retry";
      } else if (failed != g_pool.failed_meshes.end()) {
        row.state = "failed";
        row.reason = failed->second.reason;
      }
      no_mesh.push_back(row);
    }
    motion_detail = g_pool.motion_detail;
    dynamic = SnapshotPoolDynamic();
    shadow = SnapshotPoolShadowCoverage(frame);
    region = CurrentPoolRegion();
    inspect = g_pool.inspect;
    dynamic_applied = g_pool.dynamic_applied;
    wind_sway_keys = g_pool.wind_sway.size();
    alpha_held_bytes_max = g_pool.alpha_held_bytes_max;
  }

  // The instance dump lists the alpha and wind rest-pose instances first (visibility, last_seen and flags move together).
  std::vector<uint8_t> instance_first(instances.size());
  for (size_t i = 0; i < instance_first.size(); ++i) instance_first[i] = instance_alpha[i] | instance_wind[i];
  const std::vector<size_t> instance_order = PoolDumpOrder(instance_first);
  instances = PoolReorder(instances, instance_order);
  visibility = PoolReorder(visibility, instance_order);
  last_seen = PoolReorder(last_seen, instance_order);
  instance_alpha = PoolReorder(instance_alpha, instance_order);
  instance_wind = PoolReorder(instance_wind, instance_order);

  std::sort(alpha_keys.begin(), alpha_keys.end(), [](const PoolAlphaKeyDump& a, const PoolAlphaKeyDump& b) { return a.key < b.key; });
  std::sort(no_mesh.begin(), no_mesh.end(), [](const PoolNoMeshDump& a, const PoolNoMeshDump& b) {
    return a.seen.count != b.seen.count ? a.seen.count > b.seen.count : a.key < b.key;
  });
  size_t diag_ok = 0u, diag_no_texcoord = 0u, diag_other_slot = 0u, diag_conflict_view = 0u, diag_conflict_threshold = 0u;
  size_t diag_conflict_swizzle = 0u, diag_conflict_scroll = 0u, diag_conflict_any = 0u;
  for (const PoolAlphaKeyDump& entry : alpha_keys) {
    const PoolUvVerdict verdict = entry.state.layout.verdict;
    diag_ok += verdict == PoolUvVerdict::Ok ? 1u : 0u;
    diag_no_texcoord += verdict == PoolUvVerdict::NoTexcoord ? 1u : 0u;
    diag_other_slot += verdict == PoolUvVerdict::TexcoordOtherSlot ? 1u : 0u;
    diag_conflict_view += (entry.state.conflict_fields & kPoolAlphaDiffView) != 0u ? 1u : 0u;
    diag_conflict_threshold += (entry.state.conflict_fields & kPoolAlphaDiffThreshold) != 0u ? 1u : 0u;
    diag_conflict_swizzle += (entry.state.conflict_fields & kPoolAlphaDiffSwizzle) != 0u ? 1u : 0u;
    diag_conflict_scroll += (entry.state.conflict_fields & kPoolAlphaDiffScroll) != 0u ? 1u : 0u;
    diag_conflict_any += entry.state.conflict ? 1u : 0u;
  }
  pool_log::i("[world-bvh] alpha diag: keys=", alpha_keys.size(), " ok=", diag_ok, " no_texcoord=", diag_no_texcoord,
                        " other_slot=", diag_other_slot, " conflict_view=", diag_conflict_view,
                        " conflict_threshold=", diag_conflict_threshold, " conflict_swizzle=", diag_conflict_swizzle,
                        " conflict_scroll=", diag_conflict_scroll, " conflict_any=", diag_conflict_any);

  struct FamilyBounds {
    uint32_t meshes = 0u;
    uint32_t in_region = 0u;
    uint32_t outside_legacy_scale = 0u;
    float bounds_min[3] = {1e30f, 1e30f, 1e30f};
    float bounds_max[3] = {-1e30f, -1e30f, -1e30f};
  };
  std::unordered_map<uint32_t, FamilyBounds> bounds;
  for (const auto& mesh : meshes) bounds[mesh.source_vs_hash].meshes += 1u;
  uint32_t outside_legacy_scale = 0u;
  for (const auto& instance : instances) {
    auto& entry = bounds[instance.source_vs_hash];
    if (PoolInstanceInRegion(instance, region)) entry.in_region += 1u;
    if (PoolOutsideLegacyScale(instance.matrix)) {
      entry.outside_legacy_scale += 1u;
      outside_legacy_scale += 1u;
    }
    for (int i = 0; i < 3; ++i) {
      entry.bounds_min[i] = (std::min)(entry.bounds_min[i], instance.bounds_min[i]);
      entry.bounds_max[i] = (std::max)(entry.bounds_max[i], instance.bounds_max[i]);
    }
  }

  // Each *_dropped below counts units (records, not bytes) that a capped list leaves out: the list caps (kPoolDumpMax* constants),
  // plus no_mesh_dropped (cumulative no-mesh sightings) and candidates_dropped (inspect candidates).
  // world_pool.json "truncated" is true when any of them is non-zero.
  const size_t alpha_keys_dropped = alpha_keys.size() > kPoolDumpMaxAlphaKeys ? alpha_keys.size() - kPoolDumpMaxAlphaKeys : 0u;
  const size_t wind_keys_dropped = wind_keys_dump.size() > kPoolDumpMaxAlphaKeys ? wind_keys_dump.size() - kPoolDumpMaxAlphaKeys : 0u;
  const size_t refusals_dropped = alpha_refusals.size() > kPoolDumpMaxAlphaRefusals ? alpha_refusals.size() - kPoolDumpMaxAlphaRefusals : 0u;
  const size_t no_mesh_capped = no_mesh.size() > kPoolDumpMaxNoMeshKeys ? no_mesh.size() - kPoolDumpMaxNoMeshKeys : 0u;
  const size_t stale_dropped = stale_dynamic.size() > kPoolDumpMaxStaleDynamic ? stale_dynamic.size() - kPoolDumpMaxStaleDynamic : 0u;
  const size_t failed_dropped = failed_meshes.size() > kPoolDumpMaxMeshDetail ? failed_meshes.size() - kPoolDumpMaxMeshDetail : 0u;
  const size_t mismatch_dropped = mismatch_meshes.size() > kPoolDumpMaxMeshDetail ? mismatch_meshes.size() - kPoolDumpMaxMeshDetail : 0u;
  const size_t candidates_dropped = inspect.crossing_instances > inspect.candidates.size() ? inspect.crossing_instances - inspect.candidates.size() : 0u;
  const size_t world_pool_dropped = alpha_keys_dropped + wind_keys_dropped + refusals_dropped + no_mesh_dropped + no_mesh_capped
                                    + stale_dropped + failed_dropped + mismatch_dropped + candidates_dropped;

  std::ostringstream out;
  out << "{\n";
  out << "  \"schema\": 15,\n";
  out << "  \"perf_gather\": " << (g_perf_gate.gather.load(std::memory_order_relaxed) ? "true" : "false") << ",\n";
  out << "  \"generated_frame\": " << frame << ",\n";
  out << "  \"files\": {\"summary\": \"world_pool.json\", \"meshes\": \"world_pool_meshes.json\", \"instances\": \"world_pool_instances.json\"},\n";
  out << "  \"meshes_total\": " << meshes.size() << ", \"instances_total\": " << instances.size()
      << ", \"instances_written\": " << instances.size() << ", \"truncated\": " << (world_pool_dropped != 0u ? "true" : "false") << ",\n";
  out << "  \"camera_valid\": " << (camera.valid ? "true" : "false") << ",\n";
  out << "  \"alpha\": {\"alpha_foliage\": " << (g_pool.alpha_foliage.load() ? "true" : "false") << ", \"draws\": " << stats.alpha_draws
      << ", \"cb_unavailable\": " << stats.alpha_cb_unavailable << ", \"conflicts\": " << stats.alpha_conflicts
      << ", \"meshes_conflicted\": " << stats.alpha_meshes_conflicted
      << ", \"refused_off\": " << stats.alpha_refused_off << ", \"conflict_refused\": " << stats.alpha_conflict_refused
      << ", \"no_uv\": " << stats.alpha_no_uv << ", \"uv_stream_mismatch\": " << stats.alpha_uv_stream_mismatch
      << ", \"held_vertex_bytes\": " << alpha_held_vertex_bytes << ", \"held_vertex_bytes_max\": " << alpha_held_bytes_max
      << ", \"removed\": " << stats.alpha_removed
      << ", \"keys\": " << alpha_key_count
      << ", \"billboard_draws\": " << stats.draws_by_vs_class[static_cast<size_t>(contract::VsClass::Billboard)]
      << ", \"wind_opaque_skips\": " << stats.skips[static_cast<size_t>(PoolSkip::WindOpaque)] << "},\n";
  {
    std::vector<std::pair<uint32_t, PoolRefusalCounts>> rows(alpha_refusals.begin(), alpha_refusals.end());
    const auto refusals = [](const PoolRefusalCounts& c) { return c.refused_off + c.conflict + c.no_uv; };
    std::sort(rows.begin(), rows.end(), [&](const auto& a, const auto& b) { return refusals(a.second) > refusals(b.second); });
    out << "  \"alpha_refusals_by_vs\": [";
    for (size_t i = 0; i < rows.size() && i < kPoolDumpMaxAlphaRefusals; ++i) {
      const PoolRefusalCounts& c = rows[i].second;
      out << (i == 0u ? "" : ",") << "\n    {\"vs_hash\": \"" << PoolHashText(rows[i].first) << "\""
          << ", \"refused_off\": " << c.refused_off << ", \"conflict\": " << c.conflict << ", \"no_uv\": " << c.no_uv
          << ", \"admitted\": " << c.admitted << ", \"no_mesh\": " << c.no_mesh << "}";
    }
    out << "],\n";
  }
  BindlessAlbedoStats bindless = {};
  uint32_t bindless_live = 0u;
  uint32_t bindless_slots_used = 0u;
  uint32_t bindless_quarantined = 0u;
  {
    std::shared_lock bindless_lock(g_bindless_albedo.mutex);
    bindless = g_bindless_albedo.stats;
    bindless_live = static_cast<uint32_t>(g_bindless_albedo.mirror_of_texture.size());
    for (const BindlessSlotState state : g_bindless_albedo.slot_state) {
      bindless_slots_used += (state != BindlessSlotState::FREE ? 1u : 0u);
      bindless_quarantined += (state == BindlessSlotState::RETIRED || state == BindlessSlotState::QUARANTINED ? 1u : 0u);
    }
  }
  out << "  \"bindless_albedo\": {\"mirrors_live\": " << bindless_live << ", \"mirrors_created\": " << bindless.created
      << ", \"mirrors_retired\": " << bindless.retired << ", \"retired_destroyed\": " << bindless.retired_destroyed
      << ", \"retired_unreferenced\": " << bindless.retired_unreferenced << ", \"retired_reset\": " << bindless.retired_reset
      << ", \"slots_used\": " << bindless_slots_used
      << ", \"slots_quarantined\": " << bindless_quarantined << ", \"slots_total\": " << kBindlessAlbedoCapacity
      << ", \"vram_bytes\": " << bindless.vram_bytes
      << ", \"mip_cap\": " << kBindlessMipCaps[static_cast<size_t>(std::clamp(pt::g_pt_bindless_mip_cap, 0.f, 3.f) + 0.5f)]
      << ", \"copies\": " << bindless.copies << ", \"rejected_format\": " << bindless.rejected_format
      << ", \"immutable_sources\": " << bindless.immutable_sources << ", \"create_failures\": " << bindless.create_failures
      << ", \"handle_failures\": " << bindless.handle_failures << ", \"open_failures\": " << bindless.open_failures
      << ", \"capacity_refused\": " << bindless.capacity_refused << ", \"created_shared\": " << bindless.created_shared
      << ", \"created_staged\": " << bindless.created_staged << ", \"staging_pending\": " << bindless.staging_pending
      << ", \"staging_bytes\": " << bindless.staging_bytes << ", \"staging_deferred\": " << bindless.staging_deferred
      << ", \"upload_failures\": " << bindless.upload_failures << ", \"cooldown_skipped\": " << bindless.cooldown_skipped
      << ", \"first_failure_format\": " << static_cast<uint32_t>(bindless.first_failure_format)
      << ", \"first_failure_hr\": " << static_cast<uint32_t>(bindless.first_failure_hr) << "},\n";
  out << "  \"alpha_gpu\": {\"slices_used\": " << alpha_gpu.slices_used << ", \"slices_total\": " << kAlphaAtlasSlices
      << ", \"blits\": " << alpha_gpu.blits << ", \"blits_frame\": " << alpha_gpu.blits_frame
      << ", \"proxies\": " << alpha_gpu.proxies << ", \"proxy_bytes\": " << alpha_gpu.proxy_bytes
      << ", \"copies\": " << stats.alpha_source_copies << ", \"source_refused\": " << stats.alpha_source_refused
      << ", \"source_refused_bytes\": " << stats.alpha_source_refused_bytes
      << ", \"source_refused_format\": " << stats.alpha_source_refused_format
      << ", \"source_refused_view\": " << stats.alpha_source_refused_view
      << ", \"source_refused_cap\": " << stats.alpha_source_refused_cap
      << ", \"source_refused_deferred\": " << stats.alpha_source_refused_deferred
      << ", \"source_refused_type\": " << stats.alpha_source_refused_type
      << ", \"source_refused_failed\": " << stats.alpha_source_refused_failed
      << ", \"uv_requeues\": " << stats.alpha_uv_requeues
      << ", \"cap_refused\": " << alpha_gpu.cap_refused << ", \"tlas_alpha_instances\": " << alpha_gpu.tlas_instances
      << ", \"alpha_waiting\": " << alpha_gpu.waiting << ", \"alpha_tests\": " << alpha_gpu.tests
      << ", \"alpha_cut\": " << alpha_gpu.cut << ", \"blit_ms\": " << PoolJsonFloat{alpha_gpu.blit_ms}
      << ", \"trace_ms\": " << PoolJsonFloat{alpha_gpu.trace_ms}
      << ", \"indirect_copies\": " << stats.alpha_indirect_copies << ", \"orphans_attached\": " << stats.alpha_orphans_attached
      << ", \"orphans_expired\": " << stats.alpha_orphans_expired << ", \"orphan_missed\": " << stats.alpha_orphan_missed
      << ", \"indirect_source_changed\": " << stats.alpha_indirect_source_changed
      << ", \"wind_refused_off\": " << stats.wind_refused_off << ", \"wind_rest_draws\": " << stats.wind_rest_draws
      << ", \"albedo_sources\": " << albedo_gpu.sources
      << ", \"albedo_slices_used\": " << albedo_gpu.slices_used << ", \"albedo_slices_total\": " << albedo_gpu.slices_total << ", \"albedo_slice_size\": " << albedo_gpu.slice_size
      << ", \"albedo_materials_used\": " << albedo_gpu.materials_used << ", \"albedo_materials_total\": " << kAlbedoMaterials
      << ", \"albedo_keys_mapped\": " << albedo_gpu.keys_mapped
      << ", \"albedo_character_keys\": " << albedo_gpu.character_keys
      << ", \"albedo_character_uses\": " << albedo_gpu.character_uses
      << ", \"albedo_cap_refused_slices\": " << albedo_gpu.cap_refused_slices
      << ", \"albedo_cap_refused_materials\": " << albedo_gpu.cap_refused_materials
      << ", \"albedo_copies\": " << albedo_gpu.copies << ", \"albedo_refused\": " << albedo_gpu.refused
      << ", \"albedo_indirect_refs\": " << stats.albedo_indirect_refs
      << ", \"albedo_refused_sources_cap\": " << stats.albedo_refused_sources_cap
      << ", \"albedo_refused_frame_cap\": " << stats.albedo_refused_frame_cap
      << ", \"albedo_refused_bytes\": " << stats.albedo_refused_bytes
      << ", \"albedo_refused_type\": " << stats.albedo_refused_type
      << ", \"albedo_retries\": " << stats.albedo_retries
      << ", \"albedo_uv_over_cap\": " << stats.albedo_uv_over_cap
      << ", \"albedo_live_sources\": " << stats.albedo_live_sources
      << ", \"albedo_textures_sliced\": " << stats.albedo_textures_sliced
      << ", \"albedo_unready_freed\": " << stats.albedo_unready_freed
      << ", \"albedo_copies_avoided\": " << stats.albedo_copies_avoided
      << ", \"albedo_sliced_copies_freed\": " << stats.albedo_sliced_copies_freed
      << ", \"albedo_dead_textures\": " << stats.albedo_dead_textures
      << ", \"albedo_meshes_with_uvs\": " << stats.albedo_meshes_with_uvs
      << ", \"albedo_meshes_total\": " << stats.albedo_meshes_total
      << ", \"albedo_dead_freed\": " << stats.albedo_dead_freed
      << ", \"albedo_jobs\": " << stats.albedo_jobs
      << ", \"albedo_can_blit_false\": " << stats.albedo_can_blit_false
      << ", \"albedo_acquired\": " << stats.albedo_acquired
      << ", \"albedo_blit_ok\": " << stats.albedo_blit_ok
      << ", \"albedo_mirror_reblits\": " << stats.albedo_mirror_reblits
      << ", \"albedo_blit_fail\": " << stats.albedo_blit_fail
      << ", \"albedo_purged_unused\": " << stats.albedo_purged_unused
      << ", \"albedo_post_blit_freed\": " << stats.albedo_post_blit_freed
      << ", \"planar_trait_draws\": " << stats.planar_trait_draws
      << ", \"planar_fail_cb_offset\": " << stats.planar_fail_cb_offset
      << ", \"planar_fail_read\": " << stats.planar_fail_read
      << ", \"planar_fail_density\": " << stats.planar_fail_density
      << ", \"planar_fail_swizzle\": " << stats.planar_fail_swizzle
      << ", \"planar_registered\": " << stats.planar_registered
      << ", \"planar_keys\": " << stats.planar_keys
      << ", \"planar_ready\": " << stats.planar_ready
      << ", \"planar_materials\": " << stats.planar_materials
      << ", \"multilayer_ready\": " << stats.multilayer_ready
      << ", \"multilayer_materials\": " << stats.multilayer_materials
      << ", \"albedo_live_list\": [";
  for (size_t i = 0; i < albedo_live_list.size(); ++i) {
    const PoolAlbedoSourceDump& entry = albedo_live_list[i];
    out << (i != 0u ? "," : "") << "\n    {\"id\": " << entry.id << ", \"texture\": \""
        << renodx::utils::log::AsHex(entry.texture) << "\", \"keys\": " << entry.keys
        << ", \"ready_keys\": " << entry.ready_keys << ", \"texture_dead\": "
        << (entry.texture_dead ? "true" : "false") << ", \"sliced\": " << (entry.sliced ? "true" : "false")
        << ", \"age_frames\": " << entry.age_frames << ", \"keyless\": " << (entry.keyless ? "true" : "false")
        << "}";
  }
  out << "\n  ], \"uv_refresh_queued\": " << stats.uv_refresh_queued
      << ", \"uv_refresh_done\": " << stats.uv_refresh_done
      << ", \"uv_refresh_mismatch\": " << stats.uv_refresh_mismatch
      << ", \"uv_refresh_mismatch_range\": " << stats.uv_refresh_mismatch_range
      << ", \"uv_refresh_mismatch_decode\": " << stats.uv_refresh_mismatch_decode
      << ", \"uv_refresh_mismatch_vertices\": " << stats.uv_refresh_mismatch_vertices
      << ", \"uv_refresh_skipped\": " << stats.uv_refresh_skipped
      << ", \"normal_refresh_pool\": " << stats.normal_refresh_pool
      << ", \"normal_refresh_done\": " << stats.normal_refresh_done
      << ", \"meshes_with_normals\": " << stats.meshes_with_normals
      << ", \"live_meshes_with_normals\": " << stats.live_meshes_with_normals
      << ", \"normals_cpu_smooth\": " << stats.normals_cpu_smooth << ", \"normals_vb\": " << stats.normals_vb
      << ", \"normal0_verdicts\": {";
  for (size_t v = 0; v < stats.normal_verdicts.size(); ++v) {
    out << (v != 0u ? ", " : "") << "\"" << PoolNormalVerdictName(static_cast<PoolNormalVerdict>(v)) << "\": "
        << stats.normal_verdicts[v];
  }
  out << "}"
      << ", \"tlas_albedo_instances\": " << albedo_gpu.tlas_albedo_instances << ", \"tlas_alpha_albedo_instances\": " << albedo_gpu.tlas_alpha_albedo_instances << "},\n";
  out << "  \"alpha_keys_total\": " << alpha_keys.size() << ", \"alpha_keys\": [";
  for (size_t i = 0; i < alpha_keys.size() && i < kPoolDumpMaxAlphaKeys; ++i) {
    const PoolAlphaKeyDump& entry = alpha_keys[i];
    out << (i != 0u ? "," : "") << "\n    {\"key\": \"" << renodx::utils::log::AsHex(entry.key) << "\", \"mesh_id\": " << entry.mesh_id;
    WritePoolAlphaEvidence(out, entry.state, entry.state.layout);
    out << "}";
  }
  out << "\n  ],\n";
  out << "  \"wind_keys_total\": " << wind_keys_dump.size() << ", \"wind_keys_and_alpha_keys\": " << wind_alpha_overlap
      << ", \"wind_keys\": [";
  for (size_t i = 0; i < wind_keys_dump.size() && i < kPoolDumpMaxAlphaKeys; ++i) {
    out << (i != 0u ? "," : "") << "\n    {\"key\": \"" << renodx::utils::log::AsHex(wind_keys_dump[i].first)
        << "\", \"mesh_id\": " << wind_keys_dump[i].second << "}";
  }
  out << "\n  ],\n";
  out << "  \"wind_sway\": {\"switch\": " << (g_pool.alpha_wind_sway.load() ? "true" : "false")
      << ", \"wind_sway_range\": " << PoolJsonFloat{g_pool.wind_sway_range}
      << ", \"keys_with_inputs\": " << wind_sway_keys << ", \"unread_draws\": " << stats.wind_sway_unread
      << ", \"instances_last_pass\": " << stats.wind_sway_instances
      << ", \"max_displacement_m\": " << PoolJsonFloat{stats.wind_sway_max_m}
      << ", \"amplitude_bound_m\": " << PoolJsonFloat{stats.wind_sway_bound_m}
      << ", \"skipped_nonfinite\": " << stats.wind_sway_skipped_nonfinite << ", \"skipped_range\": " << stats.wind_sway_skipped_range
      << ", \"weight\": \"1/(flexibility+1)\", \"clamp_fraction\": " << PoolJsonFloat{kWindSwayMaxFraction}
      << ", \"clamp_cap_m\": " << PoolJsonFloat{kWindSwayMaxMeters} << ", \"origin\": \"instance translation\"";
  const char* scan_names[2] = {"direct", "indirect"};
  const PoolWindDraws* scans[2] = {&stats.wind_direct, &stats.wind_indirect};
  out << ",\n    \"draws\": {";
  for (size_t s = 0; s < 2; ++s) {
    const PoolWindDraws& scan = *scans[s];
    out << (s != 0u ? ", " : "") << "\"" << scan_names[s] << "\": {\"draws\": " << scan.draws << ", \"rest\": " << scan.rest
        << ", \"alpha\": " << scan.alpha << ", \"gate_skipped\": " << scan.gate_skipped << ", \"cb_read\": {";
    for (size_t slot = 0; slot < 2; ++slot) {
      out << (slot != 0u ? ", " : "") << "\"" << (slot == 0u ? "b0" : "b5") << "\": [";
      for (size_t code = 0; code < 4; ++code) out << (code != 0u ? ", " : "") << scan.cb_read[slot][code];
      out << "]";
    }
    out << "}, \"last_fail_size\": [" << scan.last_fail_size[0] << ", " << scan.last_fail_size[1] << "], \"last_fail_valid\": ["
        << scan.last_fail_valid[0] << ", " << scan.last_fail_valid[1] << "]}";
  }
  out << "},\n    \"census\": {\"wind_vs_instances\": " << wind_vs_instances << ", \"alpha\": " << wind_vs_alpha
      << ", \"in_wind_keys\": " << wind_vs_in_keys << ", \"with_sway_inputs\": " << wind_vs_with_inputs
      << ", \"alpha_wind_not_swayed\": " << alpha_wind_not_swayed
      << ", \"alpha_wind_not_swayed_reason\": \"alpha wind instance whose key is not a wind rest pose (alpha_wind_opaque off, or its wind draw not resolved yet)\"},\n";
  out << "    \"tlas\": {\"wind_count\": " << stats.tlas_wind_count << ", \"sway_on\": " << (stats.tlas_sway_on ? "true" : "false")
      << ", \"frame\": " << stats.tlas_wind_frame << "},\n";
  const PoolWindPass& pass = stats.wind_pass;
  out << "    \"pass\": {\"frame\": " << pass.frame << ", \"refit\": " << (pass.refit ? "true" : "false")
      << ", \"switch_on\": " << (pass.switch_on ? "true" : "false") << ", \"wind_key_instances\": " << pass.wind_key_instances
      << ", \"no_inputs\": " << pass.no_inputs << ", \"no_input_first_key\": \"" << renodx::utils::log::AsHex(pass.no_input_first_key)
      << "\", \"applied\": " << pass.applied << ", \"skipped_nonfinite\": " << pass.skipped_nonfinite
      << ", \"skipped_range\": " << pass.skipped_range << ", \"far_skipped\": " << pass.far_skipped << ", \"zero_disp\": " << pass.zero_disp << ", \"clamped\": " << pass.clamped
      << ", \"clamp_ratio\": " << PoolJsonFloat{pass.applied != 0u ? static_cast<float>(pass.clamped) / static_cast<float>(pass.applied) : 0.f}
      << ", \"weight_min\": " << PoolJsonFloat{pass.weight_min} << ", \"weight_max\": " << PoolJsonFloat{pass.weight_max}
      << ", \"clamp_ratio_max\": " << PoolJsonFloat{pass.clamp_ratio_max} << ", \"raw_max_m\": " << PoolJsonFloat{pass.raw_max_m} << "},\n";
  out << "    \"samples\": [";
  for (size_t i = 0; i < pass.applied && i < std::size(pass.samples); ++i) {
    const PoolWindSample& sample = pass.samples[i];
    const WindSwayParams& w = sample.params;
    out << (i != 0u ? "," : "") << "\n      {\"id\": " << sample.id << ", \"mesh_key\": \"" << renodx::utils::log::AsHex(sample.mesh_key)
        << "\", \"origin\": [" << PoolJsonFloat{sample.origin[0]} << ", " << PoolJsonFloat{sample.origin[1]} << ", "
        << PoolJsonFloat{sample.origin[2]} << "], \"params\": [" << PoolJsonFloat{w.game_time} << ", " << PoolJsonFloat{w.wave_time}
        << ", " << PoolJsonFloat{w.wave_frequency} << ", " << PoolJsonFloat{w.wind_force} << ", " << PoolJsonFloat{w.wind_dir[0]} << ", "
        << PoolJsonFloat{w.wind_dir[1]} << ", " << PoolJsonFloat{w.wind_dir[2]} << ", " << PoolJsonFloat{w.shake_scale} << ", "
        << PoolJsonFloat{w.shake_speed} << ", " << PoolJsonFloat{w.shake_freq} << ", " << PoolJsonFloat{w.shake_wind_scale}
        << "], \"flexibility\": " << PoolJsonFloat{w.shake_flexibility} << ", \"layout\": \"" << w.layout << "\", \"param2\": [" << PoolJsonFloat{sample.param2[0]} << ", " << PoolJsonFloat{sample.param2[1]} << ", "
        << PoolJsonFloat{sample.param2[2]} << "], \"displacement\": [" << PoolJsonFloat{sample.displacement[0]} << ", "
        << PoolJsonFloat{sample.displacement[1]} << ", " << PoolJsonFloat{sample.displacement[2]} << "], \"magnitude\": "
        << PoolJsonFloat{sample.magnitude} << ", \"bound\": [" << PoolJsonFloat{sample.bound[0]} << ", "
        << PoolJsonFloat{sample.bound[1]} << ", " << PoolJsonFloat{sample.bound[2]} << "], \"weight\": " << PoolJsonFloat{sample.weight}
        << ", \"cap\": " << PoolJsonFloat{sample.cap} << ", \"raw_magnitude\": " << PoolJsonFloat{sample.raw_magnitude}
        << ", \"extent\": " << PoolJsonFloat{sample.extent} << ", \"outcome\": " << static_cast<int>(sample.outcome)
        << "}";
  }
  out << "\n    ]},\n";
  out << "  \"camera_position\": [" << PoolJsonFloat{camera.position[0]} << ", " << PoolJsonFloat{camera.position[1]} << ", " << PoolJsonFloat{camera.position[2]} << "],\n";
  out << "  \"scene\": {\"fade_constants\": " << (scene_fade ? "true" : "false") << ", \"near_fade_floor\": "
      << PoolJsonFloat{near_fade_floor} << ", \"map_alpha\": " << PoolJsonFloat{map_alpha} << "},\n";
  out << "  \"switches\": {\"capture_meshes\": " << (g_pool.capture_meshes.load() ? "true" : "false")
      << ", \"scan_indirect\": " << (g_pool.scan_indirect.load() ? "true" : "false")
      << ", \"verify_meshes\": " << (g_pool.verify_meshes.load() ? "true" : "false")
      << ", \"legacy_scale\": " << (g_pool.legacy_scale.load() ? "true" : "false")
      << ", \"exclude_moving\": " << (g_pool.exclude_moving.load() ? "true" : "false")
      << ", \"follow_moving\": " << (g_pool.follow_moving.load() ? "true" : "false")
      << ", \"retry_unstable\": " << (g_pool.retry_unstable.load() ? "true" : "false")
      << ", \"alpha_indirect_source\": " << (g_pool.alpha_indirect_source.load() ? "true" : "false")
      << ", \"alpha_wind_opaque\": " << (g_pool.alpha_wind_opaque.load() ? "true" : "false") << "},\n";
  out << "  \"follow\": {\"hits\": " << stats.follow_hits << ", \"admits\": " << stats.follow_admits
      << ", \"misses_skipped\": " << stats.follow_misses_skipped
      << ", \"rejected_bounds\": " << stats.follow_rejected_bounds
      << ", \"budget_skips\": " << stats.follow_budget_skips << ", \"orphans\": " << stats.orphans
      << ", \"relinks\": " << stats.follow_relinks << ", \"orphans_retired\": " << stats.orphans_retired
      << ", \"max_slot_used\": " << stats.max_slot_used << ", \"max_follow_used\": " << stats.max_follow_used << "},\n";
  out << "  \"region\": {\"size\": " << PoolJsonFloat{region.size}
      << ", \"range\": " << PoolJsonFloat{region.range}
      << ", \"min\": [" << PoolJsonFloat{region.min[0]} << ", " << PoolJsonFloat{region.min[1]} << ", " << PoolJsonFloat{region.min[2]}
      << "], \"max\": [" << PoolJsonFloat{region.max[0]} << ", " << PoolJsonFloat{region.max[1]} << ", " << PoolJsonFloat{region.max[2]} << "]},\n";

  out << "  \"classifier\": {\"vertex\": {";
  for (size_t i = 0; i < registry_counts.vertex.size(); ++i) {
    if (i != 0u) out << ", ";
    out << "\"" << contract::VsClassName(static_cast<contract::VsClass>(i)) << "\": " << registry_counts.vertex[i];
  }
  out << "}, \"pixel\": {";
  for (size_t i = 0; i < registry_counts.pixel.size(); ++i) {
    if (i != 0u) out << ", ";
    out << "\"" << contract::PsClassName(static_cast<contract::PsClass>(i)) << "\": " << registry_counts.pixel[i];
  }
  out << "}},\n";

  out << "  \"stats\": {";
  out << "\"draws_by_vs_class\": {";
  for (size_t i = 0; i < stats.draws_by_vs_class.size(); ++i) {
    if (i != 0u) out << ", ";
    out << "\"" << contract::VsClassName(static_cast<contract::VsClass>(i)) << "\": " << stats.draws_by_vs_class[i];
  }
  out << "}, \"skips\": {";
  for (size_t i = 1; i < stats.skips.size(); ++i) {
    if (i != 1u) out << ", ";
    out << "\"" << PoolSkipName(static_cast<PoolSkip>(i)) << "\": " << stats.skips[i];
  }
  out << "}, \"draw_state\": {";
  for (size_t i = 1; i < stats.draw_state.size(); ++i) {
    if (i != 1u) out << ", ";
    out << "\"" << PoolDrawStateName(static_cast<PoolDrawState>(i)) << "\": " << stats.draw_state[i];
  }
  out << "}, \"indirect_by_vs_class\": {";
  for (size_t i = 0; i < stats.indirect_by_vs_class.size(); ++i) {
    if (i != 0u) out << ", ";
    out << "\"" << contract::VsClassName(static_cast<contract::VsClass>(i)) << "\": " << stats.indirect_by_vs_class[i];
  }
  out << "}, \"matrix_rejects\": {";
  for (size_t i = 1; i < stats.matrix_rejects.size(); ++i) {
    if (i != 1u) out << ", ";
    out << "\"" << PoolMatrixRejectName(static_cast<PoolMatrixReject>(i)) << "\": " << stats.matrix_rejects[i];
  }
  out << "}"
      << ", \"copied_draws\": " << stats.copied_draws
      << ", \"draws_on_deferred\": " << stats.draws_on_deferred
      << ", \"indirect_on_deferred\": " << stats.indirect_on_deferred
      << ", \"indirect_copied\": " << stats.indirect_copied
      << ", \"indirect_resolved\": " << stats.indirect_resolved
      << ", \"indirect_empty\": " << stats.indirect_empty
      << ", \"indirect_truncated\": " << stats.indirect_truncated
      << ", \"indirect_dead\": " << stats.indirect_dead
      << ", \"indirect_window_instances\": " << stats.indirect_window_instances
      << ", \"indirect_first_copies\": " << stats.indirect_first_copies
      << ", \"near_misses\": " << stats.near_misses
      << ", \"base_verified\": " << stats.base_verified
      << ", \"base_mismatch\": " << stats.base_mismatch
      << ", \"last_mismatch_cpu\": " << stats.last_mismatch_cpu
      << ", \"last_mismatch_gpu\": " << stats.last_mismatch_gpu
      << ", \"map_failures\": " << stats.map_failures
      << ", \"staging_failures\": " << stats.staging_failures
      << ", \"instances_seen\": " << stats.instances_seen
      << ", \"rejected_matrix\": " << stats.rejected_matrix
      << ", \"rejected_bounds\": " << stats.rejected_bounds
      << ", \"moving_instances\": " << stats.moving_instances
      << ", \"dedup_instances\": " << stats.dedup_instances
      << ", \"instance_cap_drops\": " << stats.instance_cap_drops
      << ", \"meshes\": " << stats.meshes
      << ", \"mesh_queue\": " << stats.mesh_queue
      << ", \"mesh_in_flight\": " << stats.mesh_in_flight
      << ", \"mesh_index_copies\": " << stats.mesh_index_copies
      << ", \"mesh_vertex_copies\": " << stats.mesh_vertex_copies
      << ", \"mesh_copy_bytes\": " << stats.mesh_copy_bytes
      << ", \"mesh_budget_full\": " << stats.mesh_budget_full
      << ", \"mesh_guard_hits\": " << stats.mesh_guard_hits
      << ", \"mesh_guard_explained\": " << stats.mesh_guard_explained
      << ", \"mesh_lane_copies\": " << stats.mesh_lane_copies << ", \"mesh_lane_busy\": " << stats.mesh_lane_busy
      << ", \"mesh_guard_last\": ";
  WritePoolStagingDiag(out, stats.mesh_guard_last);
  const PoolGuardScan& guard_scan = stats.mesh_guard_scan;
  out << ", \"mesh_guard_scan\": {\"written_words\": " << guard_scan.written_words << ", \"extent\": " << guard_scan.extent
      << ", \"zero_copies\": " << guard_scan.zero_copies << ", \"unlanded\": " << guard_scan.unlanded
      << ", \"vertex_matches\": " << guard_scan.vertex_matches << ", \"copies\": [";
  for (uint32_t i = 0u; i < (std::min)(guard_scan.zero_copies, kPoolGuardCopies); ++i) {
    const PoolGuardCopy& copy = guard_scan.copies[i];
    out << (i != 0u ? ", " : "") << "{\"mesh_key\": \"" << renodx::utils::log::AsHex(copy.mesh_key)
        << "\", \"phase\": \"" << PoolMeshPhaseName(copy.phase) << "\", \"ordinal\": " << copy.ordinal
        << ", \"queued\": " << (copy.queued ? "true" : "false") << ", \"staging_offset\": " << copy.staging_offset
        << ", \"size\": " << copy.size << ", \"copied\": " << copy.copied << ", \"source_size\": " << copy.source_size
        << ", \"all_poison\": " << (copy.all_poison ? "true" : "false") << "}";
  }
  out << "]}";
  out << ", \"mesh_dropped\": " << stats.mesh_dropped
      << ", \"mesh_expired\": " << stats.mesh_expired
      << ", \"mesh_deferred_skips\": " << stats.mesh_deferred_skips
      << ", \"mesh_failures\": " << stats.mesh_failures
      << ", \"mesh_dedup\": " << stats.mesh_dedup
      << ", \"mesh_cap_drops\": " << stats.mesh_cap_drops
      << ", \"alpha_identity_meshes\": " << stats.alpha_identity_meshes
      << ", \"mesh_verified\": " << stats.mesh_verified
      << ", \"mesh_capture_mismatches\": " << stats.mesh_capture_mismatches
      << ", \"mesh_unstable\": " << stats.mesh_unstable
      << ", \"mesh_retries\": " << stats.mesh_retries
      << ", \"meshes_admitted_by_retry\": " << stats.meshes_admitted_by_retry
      << ", \"tracked_buffer_writes\": " << stats.tracked_buffer_writes
      << ", \"write_events\": {\"update\": " << g_pool.write_events.update.load(std::memory_order_relaxed)
      << ", \"update_cmd\": " << g_pool.write_events.update_cmd.load(std::memory_order_relaxed)
      << ", \"map\": " << g_pool.write_events.map.load(std::memory_order_relaxed)
      << ", \"copy_region\": " << g_pool.write_events.copy_region.load(std::memory_order_relaxed)
      << ", \"copy_resource\": " << g_pool.write_events.copy_resource.load(std::memory_order_relaxed)
      << ", \"tracked\": " << g_pool.write_events.tracked.load(std::memory_order_relaxed) << "}"
      << ", \"requests_written\": " << stats.requests_written
      << ", \"meshes_written\": " << stats.meshes_written
      << ", \"mass_retirements\": " << stats.mass_retirements
      << ", \"map_instances_retired\": " << stats.map_instances_retired
      << ", \"last_mass_retire_frame\": " << stats.last_mass_retire_frame
      << ", \"last_mass_retire_meshes\": " << stats.last_mass_retire_meshes
      << ", \"meshes_retired\": " << stats.meshes_retired
      << ", \"instances_retired\": " << stats.instances_retired
      << ", \"resource_invalidations\": " << stats.resource_invalidations
      << ", \"observed_instances\": " << stats.observed
      << ", \"admitted_instances\": " << stats.admitted
      << ", \"admitted_outside_legacy_scale\": " << outside_legacy_scale
      << ", \"region_instances\": " << stats.region << ", \"following_instances\": " << stats.following
      << ", \"scan_first_frame\": " << stats.scan_first_frame
      << ", \"scan_last_frame\": " << stats.scan_last_frame
      << ", \"indirect_dropped_calls\": " << IndirectDroppedCalls() << "},\n";
  out << "  \"last_mesh_error\": \"" << PoolJsonEscape(stats.last_mesh_error) << "\",\n";

  out << "  \"vertex_shaders\": [";
  for (size_t i = 0; i < registry_entries.vertex.size(); ++i) {
    if (i != 0u) out << ",";
    out << "\n    {\"hash\": \"" << PoolHashText(registry_entries.vertex[i].hash) << "\", \"class\": \""
        << contract::VsClassName(static_cast<contract::VsClass>(registry_entries.vertex[i].cls)) << "\""
        << ", \"view\": \""
        << ((registry_entries.vertex[i].flags & contract::kTraitCameraView) != 0u  ? "camera"
            : (registry_entries.vertex[i].flags & contract::kTraitLightView) != 0u ? "light"
                                                                                    : "other")
        << "\", \"visibility_layout\": "
        << ((registry_entries.vertex[i].flags & contract::kTraitVisibilityLayout) != 0u ? "true" : "false") << "}";
  }
  out << "\n  ],\n";
  out << "  \"pixel_shaders\": [";
  for (size_t i = 0; i < registry_entries.pixel.size(); ++i) {
    if (i != 0u) out << ",";
    out << "\n    {\"hash\": \"" << PoolHashText(registry_entries.pixel[i].hash) << "\", \"class\": \""
        << contract::PsClassName(static_cast<contract::PsClass>(registry_entries.pixel[i].cls)) << "\""
        << ", \"near_fade\": " << ((registry_entries.pixel[i].flags & contract::kTraitNearFade) != 0u ? "true" : "false");
    if (registry_entries.pixel[i].cls == static_cast<uint8_t>(contract::PsClass::AlphaTested)) {
      out << ", \"alpha_reason\": \""
          << contract::AlphaMaterialReasonName(static_cast<contract::AlphaMaterialReason>(registry_entries.pixel[i].alpha_reason))
          << "\", \"alpha_threshold_offset\": " << registry_entries.pixel[i].alpha_offset;
    }
    out << "}";
  }
  out << "\n  ],\n";
  out << "  \"forward_env\": {\"shaders\": [";
  for (size_t i = 0u; i < forward_env.size(); ++i) {
    const contract::ForwardEnvInfo& info = forward_env[i];
    char program[16] = {};
    std::snprintf(program, sizeof(program), "ps_%u_%u", info.major, info.minor);
    const auto counted = forward_env_camera_counts.find(info.hash);
    const uint32_t mesh_count = counted != forward_env_camera_counts.end() ? counted->second.first : 0u;
    const uint32_t camera_draws = counted != forward_env_camera_counts.end() ? counted->second.second : 0u;
    if (i != 0u) out << ",";
    out << "\n    {\"hash\": \"" << PoolHashText(info.hash) << "\", \"program\": \"" << program
        << "\", \"trait_verdict\": \"" << contract::ForwardEnvVerdictName(info.verdict)
        << "\", \"patch\": \"" << PoolJsonEscape(info.patch)
        << "\", \"metalness_offset\": " << info.metalness_offset
        << ", \"roughness_offset\": " << info.roughness_offset
        << ", \"fresnel0_offset\": " << info.fresnel0_offset
        << ", \"gbuffer_flag\": " << info.gbuffer_flag
        << ", \"srv_slots\": [";
    for (size_t slot = 0u; slot < info.srv_slots.size(); ++slot) {
      out << (slot == 0u ? "" : ",") << info.srv_slots[slot];
    }
    out << "], \"cbv_slots\": [";
    for (size_t slot = 0u; slot < info.cbv_slots.size(); ++slot) {
      out << (slot == 0u ? "" : ",") << info.cbv_slots[slot];
    }
    out << "], \"free_srv_slots\": [";
    for (size_t slot = 0u; slot < info.free_srv_slots.size(); ++slot) {
      out << (slot == 0u ? "" : ",") << info.free_srv_slots[slot];
    }
    out << "], \"free_cbv_slots\": [";
    for (size_t slot = 0u; slot < info.free_cbv_slots.size(); ++slot) {
      out << (slot == 0u ? "" : ",") << info.free_cbv_slots[slot];
    }
    out << "], \"meshes\": " << mesh_count << ", \"camera_draws\": " << camera_draws << "}";
  }
  out << "\n  ]},\n";

  WritePoolMotion(out, stats.motion, motion_detail, instances);
  WritePoolDynamic(out, dynamic, stats);
  WritePoolDynamicCandidates(out, dynamic, camera, alpha_maps, frame);
  WritePoolShadowCoverage(out, shadow, camera, frame);
  WritePoolP2b(out, stats);
  out << "  \"tlas_timing\": {\"rebuilds\": " << tlas_timing.rebuilds
      << ", \"rebuilds_refit_quality\": " << tlas_timing.rebuilds_refit_quality
      << ", \"rebuilds_refit_failed\": " << tlas_timing.rebuilds_refit_failed
      << ", \"rebuild_ms\": {\"last\": " << PoolJsonFloat{tlas_timing.rebuild_ms_last}
      << ", \"max\": " << PoolJsonFloat{tlas_timing.rebuild_ms_max} << ", \"sum\": " << PoolJsonFloat{tlas_timing.rebuild_ms_sum} << "}"
      << ", \"refits\": " << tlas_timing.refits
      << ", \"refit_ms\": {\"last\": " << PoolJsonFloat{tlas_timing.refit_ms_last}
      << ", \"max\": " << PoolJsonFloat{tlas_timing.refit_ms_max} << ", \"sum\": " << PoolJsonFloat{tlas_timing.refit_ms_sum} << "}"
      << ", \"refits_after_drain\": " << tlas_timing.refits_after_drain
      << ", \"after_drain_ms\": {\"last\": " << PoolJsonFloat{tlas_timing.after_drain_ms_last}
      << ", \"max\": " << PoolJsonFloat{tlas_timing.after_drain_ms_max} << ", \"sum\": " << PoolJsonFloat{tlas_timing.after_drain_ms_sum} << "}"
      << ", \"refit_after_drain_skipped\": " << tlas_timing.refit_after_drain_skipped
      << ", \"refits_since_rebuild\": " << tlas_timing.refits_since_rebuild
      << ", \"rebuild_cause\": {\"retire\": " << tlas_timing.rebuilds_by_cause[0] << ", \"admit\": " << tlas_timing.rebuilds_by_cause[1]
      << ", \"other\": " << tlas_timing.rebuilds_by_cause[2] << ", \"mixed\": " << tlas_timing.rebuilds_mixed
      << ", \"ms\": [" << PoolJsonFloat{tlas_timing.rebuild_ms_by_cause[0]} << ", " << PoolJsonFloat{tlas_timing.rebuild_ms_by_cause[1]}
      << ", " << PoolJsonFloat{tlas_timing.rebuild_ms_by_cause[2]} << "]}"
      << ", \"revision_bumps\": [";
  for (size_t i = 0; i < static_cast<size_t>(PoolRevisionSource::Count); ++i) out << (i != 0 ? ", " : "") << tlas_timing.revision_bumps[i];
  out << "]"
      << ", \"refit_phase_ms\": [" << PoolJsonFloat{tlas_timing.refit_phase_ms[0]} << ", " << PoolJsonFloat{tlas_timing.refit_phase_ms[1]}
      << ", " << PoolJsonFloat{tlas_timing.refit_phase_ms[2]} << ", " << PoolJsonFloat{tlas_timing.refit_phase_ms[3]} << "]},\n";
  out << "  \"stale_dynamic_count\": " << stale_dynamic.size() << ", \"stale_dynamic_dropped\": "
      << stale_dropped << ",\n";
  out << "  \"stale_dynamic\": [";
  for (size_t i = 0; i < stale_dynamic.size() && i < kPoolDumpMaxStaleDynamic; ++i) {
    const PoolStaleDynamicDump& row = stale_dynamic[i];
    out << (i == 0u ? "" : ",") << "\n    {\"pool_id\": " << row.id << ", \"mesh_key\": \"" << renodx::utils::log::AsHex(row.mesh_key)
        << "\", \"mesh_uid\": " << row.mesh_uid << ", \"last_follow_frame\": " << row.last_follow_frame
        << ", \"last_seen\": " << row.last_seen << ", \"frames_since_follow\": " << row.since_follow
        << ", \"follows\": " << row.follows << ", \"orphan\": " << (row.orphan ? "true" : "false") << "}";
  }
  out << "\n  ],\n";

  out << "  \"families\": [";
  bool first = true;
  for (const auto& [vs_hash, family] : families) {
    if (!first) out << ",";
    first = false;
    const FamilyBounds& entry = bounds[vs_hash];
    out << "\n    {\"vs_hash\": \"" << PoolHashText(vs_hash) << "\""
        << ", \"class\": \"" << contract::VsClassName(static_cast<contract::VsClass>(family.vs_class)) << "\""
        << ", \"draws\": " << family.draws
        << ", \"indirect_draws\": " << family.indirect_draws
        << ", \"copied\": " << family.copied
        << ", \"instances_seen\": " << family.instances_seen
        << ", \"admitted\": " << family.admitted
        << ", \"region\": " << entry.in_region
        << ", \"meshes\": " << entry.meshes
        << ", \"base_mismatch\": " << family.base_mismatch
        << ", \"rejected_matrix\": " << family.rejected_matrix
        << ", \"near_misses\": " << family.near_misses
        << ", \"near_miss_max_delta\": " << PoolJsonFloat{family.near_miss_max_delta}
        << ", \"mesh_mismatches\": " << family.mesh_mismatches
        << ", \"mesh_unstable\": " << family.mesh_unstable
        << ", \"outside_legacy_scale\": " << entry.outside_legacy_scale
        << ", \"motion\": {\"repeat\": " << family.motion_repeat
        << ", \"first\": " << family.motion_first
        << ", \"max_repeat_ulps\": " << family.motion_max_repeat_ulps
        << ", \"moved\": " << family.motion_moved
        << ", \"moved_indirect\": " << family.motion_moved_indirect
        << ", \"max_moved_meters\": " << PoolJsonFloat{family.motion_max_moved_meters} << "}"
        << ", \"skips\": {";
    bool first_skip = true;
    for (size_t i = 1; i < family.skips.size(); ++i) {
      if (family.skips[i] == 0u) continue;
      if (!first_skip) out << ", ";
      first_skip = false;
      out << "\"" << PoolSkipName(static_cast<PoolSkip>(i)) << "\": " << family.skips[i];
    }
    out << "}, \"draw_state\": {";
    first_skip = true;
    for (size_t i = 1; i < family.draw_state.size(); ++i) {
      if (family.draw_state[i] == 0u) continue;
      if (!first_skip) out << ", ";
      first_skip = false;
      out << "\"" << PoolDrawStateName(static_cast<PoolDrawState>(i)) << "\": " << family.draw_state[i];
    }
    out << "}, \"matrix_rejects\": {";
    first_skip = true;
    for (size_t i = 1; i < family.matrix_rejects.size(); ++i) {
      if (family.matrix_rejects[i] == 0u) continue;
      if (!first_skip) out << ", ";
      first_skip = false;
      out << "\"" << PoolMatrixRejectName(static_cast<PoolMatrixReject>(i)) << "\": " << family.matrix_rejects[i];
    }
    out << "}";
    const auto write_samples = [&out](const char* name, const std::vector<PoolMatrixSample>& samples, bool with_reason) {
      if (samples.empty()) return;
      out << ", \"" << name << "\": [";
      for (size_t s = 0; s < samples.size(); ++s) {
        if (s != 0u) out << ", ";
        out << "{";
        if (with_reason) {
          out << "\"reason\": \"" << PoolMatrixRejectName(static_cast<PoolMatrixReject>(samples[s].reason)) << "\", ";
        }
        out << "\"world\": [";
        for (uint32_t k = 0; k < kPoolWorldFloats; ++k) {
          if (k != 0u) out << ", ";
          out << PoolJsonFloat{samples[s].matrix[k]};
        }
        out << "]}";
      }
      out << "]";
    };
    write_samples("reject_samples", family.reject_samples, true);
    write_samples("near_miss_samples", family.near_miss_samples, false);
    if (family.admitted != 0u) {
      out << ", \"bounds_min\": [" << PoolJsonFloat{entry.bounds_min[0]} << ", " << PoolJsonFloat{entry.bounds_min[1]} << ", " << PoolJsonFloat{entry.bounds_min[2]} << "]"
          << ", \"bounds_max\": [" << PoolJsonFloat{entry.bounds_max[0]} << ", " << PoolJsonFloat{entry.bounds_max[1]} << ", " << PoolJsonFloat{entry.bounds_max[2]} << "]";
    }
    out << "}";
  }
  out << "\n  ],\n";

  // Like the trace's assumption in its inspect lines: floor 0 until the scene
  // constants are captured ("fade_constants" says which).
  WritePoolVisibilitySummary(out, instances, visibility, meshes, camera, region, scene_fade ? near_fade_floor : 0.f,
                             stats.visibility_changes);

  size_t meshes_written = 0u;  // invariant check: equals meshes.size() (every mesh is written, none skipped)
  std::ostringstream meshes_out;
  meshes_out << "{\n  \"schema\": 15,\n  \"generated_frame\": " << frame << ",\n  \"meshes\": [";
  first = true;
  for (const auto& mesh : meshes) {
    if (!first) meshes_out << ",";
    first = false;
    meshes_written += 1u;
    const auto slice_it = alpha_maps.slice_of_uid.find(mesh.uid);
    const bool resident = alpha_maps.resident_uids.count(mesh.uid) != 0u;
    meshes_out << "\n    {\"mesh_id\": " << mesh.mesh_id
        << ", \"vs_hash\": \"" << PoolHashText(mesh.source_vs_hash) << "\""
        << ", \"vertices\": " << mesh.positions.size()
        << ", \"triangles\": " << mesh.triangle_count
        << ", \"live_keys\": " << mesh.live_keys
        << ", \"uid\": " << mesh.uid
        << ", \"capture_frame\": " << mesh.capture_frame
        << ", \"from_indirect\": " << (mesh.from_indirect ? "true" : "false")
        << ", \"writes_after_capture\": " << mesh.writes_after_capture
        << ", \"captures\": " << mesh.captures
        << ", \"verified\": " << (mesh.verified ? "true" : "false")
        << ", \"vb\": \"" << PoolBufferText(mesh.source_vb_usage, mesh.source_vb_flags) << "\""
        << ", \"ib\": \"" << PoolBufferText(mesh.source_ib_usage, mesh.source_ib_flags) << "\""
        << ", \"alpha\": " << (mesh.alpha ? "true" : "false") << ", \"uvs\": " << mesh.uvs.size()
        << ", \"alpha_conflict\": " << (mesh.alpha_state.conflict ? "true" : "false")
        << ", \"camera_draws\": " << mesh.camera_draws
        << ", \"near_fade_draws\": " << mesh.camera_near_fade_draws
        << ", \"light_draws\": " << mesh.light_draws
        << ", \"camera_ps\": \"" << PoolHashText(mesh.camera_ps_hash) << "\""
        << ", \"bbox_min\": [" << PoolJsonFloat{mesh.bbox_min[0]} << ", " << PoolJsonFloat{mesh.bbox_min[1]} << ", " << PoolJsonFloat{mesh.bbox_min[2]} << "]"
        << ", \"bbox_max\": [" << PoolJsonFloat{mesh.bbox_max[0]} << ", " << PoolJsonFloat{mesh.bbox_max[1]} << ", " << PoolJsonFloat{mesh.bbox_max[2]} << "]"
        << ", \"dynamic\": " << (mesh.dynamic ? "true" : "false")
        << ", \"key\": \"" << renodx::utils::log::AsHex(mesh.mesh_key) << "\""
        << ", \"source_vb\": \"" << renodx::utils::log::AsHex(mesh.source_vb) << "\""
        << ", \"source_ib\": \"" << renodx::utils::log::AsHex(mesh.source_ib) << "\""
        << ", \"signature\": \"" << renodx::utils::log::AsHex(mesh.signature) << "\""
        << ", \"has_source\": " << (sourced_uids.count(mesh.uid) != 0u ? "true" : "false")
        << ", \"slice\": " << (slice_it != alpha_maps.slice_of_uid.end() ? static_cast<int64_t>(slice_it->second) : int64_t{-1})
        << ", \"resident\": " << (resident ? "true" : "false")
        << ", \"tlas_waiting\": " << (mesh.alpha && resident && slice_it == alpha_maps.slice_of_uid.end() ? "true" : "false")
        << ", \"indirect_sourced\": " << (alpha_maps.indirect_uids.count(mesh.uid) != 0u ? "true" : "false");
    if (mesh.alpha) {
      // The mesh's layout is its first key's layout (the layout lives with the keys, not the mesh).
      PoolAlphaLayout mesh_layout;
      for (const PoolAlphaKeyDump& entry : alpha_keys) {
        if (entry.mesh_id != static_cast<int64_t>(mesh.mesh_id) || !entry.state.layout.valid) continue;
        mesh_layout = entry.state.layout;
        break;
      }
      WritePoolAlphaEvidence(meshes_out, mesh.alpha_state, mesh_layout);
    }
    meshes_out << "}";
  }
  meshes_out << "\n  ]\n}\n";

  size_t instances_written = 0u;  // invariant check: equals instances.size() (every instance is written, none skipped)
  std::ostringstream instances_out;
  instances_out << "{\n  \"schema\": 15,\n  \"generated_frame\": " << frame << ",\n  \"instances\": [";
  first = true;
  for (size_t i = 0; i < instances.size(); ++i) {
    const WorldInstance& instance = instances[i];
    const PoolCameraVisibility& seen = visibility[i];
    const float* m = instance.matrix;
    float scale[3] = {};
    for (int k = 0; k < 3; ++k) scale[k] = std::sqrt(m[k] * m[k] + m[4 + k] * m[4 + k] + m[8 + k] * m[8 + k]);
    const uint64_t uid = instance.mesh_id < meshes.size() ? meshes[instance.mesh_id].uid : 0u;
    const auto slice_it = alpha_maps.slice_of_uid.find(uid);
    if (!first) instances_out << ",";
    first = false;
    instances_written += 1u;
    instances_out << "\n    {\"id\": " << instance.id << ", \"mesh_id\": " << instance.mesh_id
        << ", \"mesh_key\": \"" << renodx::utils::log::AsHex(instance.mesh_key) << "\""
        << ", \"vs_hash\": \"" << PoolHashText(instance.source_vs_hash) << "\""
        << ", \"admit_frame\": " << instance.admit_frame
        << ", \"last_seen\": " << last_seen[i]
        << ", \"dynamic\": " << (instance.dynamic ? "true" : "false")
        << ", \"last_follow_frame\": " << instance.last_follow_frame
        << ", \"origin\": [" << PoolJsonFloat{instance.matrix[3]} << ", " << PoolJsonFloat{instance.matrix[7]} << ", " << PoolJsonFloat{instance.matrix[11]} << "]"
        << ", \"bounds_min\": [" << PoolJsonFloat{instance.bounds_min[0]} << ", " << PoolJsonFloat{instance.bounds_min[1]} << ", " << PoolJsonFloat{instance.bounds_min[2]} << "]"
        << ", \"bounds_max\": [" << PoolJsonFloat{instance.bounds_max[0]} << ", " << PoolJsonFloat{instance.bounds_max[1]} << ", " << PoolJsonFloat{instance.bounds_max[2]} << "]"
        << ", \"mesh_uid\": " << uid
        << ", \"alpha\": " << (instance_alpha[i] ? "true" : "false")
        << ", \"wind_rest\": " << (instance_wind[i] ? "true" : "false")
        << ", \"slice\": " << (slice_it != alpha_maps.slice_of_uid.end() ? static_cast<int64_t>(slice_it->second) : int64_t{-1})
        << ", \"camera_seen\": " << (seen.camera_seen ? "true" : "false")
        << ", \"light_seen\": " << (seen.light_seen ? "true" : "false")
        << ", \"near_fade\": " << (seen.near_fade ? "true" : "false")
        << ", \"scale\": [" << PoolJsonFloat{scale[0]} << ", " << PoolJsonFloat{scale[1]} << ", " << PoolJsonFloat{scale[2]} << "]}";
  }
  instances_out << "\n  ]\n}\n";

  out << "  \"failed_count\": " << failed_meshes.size() << ", \"failed_dropped\": " << failed_dropped
      << ", \"mismatch_count\": " << mismatch_meshes.size() << ", \"mismatch_dropped\": " << mismatch_dropped << ",\n";
  // Each list holds at most kPoolDumpMaxMeshDetail records; the counts above say what was left out.
  const auto write_list = [&out](const char* name, const auto& records, const auto& write_one) {
    out << "  \"" << name << "\": [";
    size_t written = 0u;
    for (const auto& [key, record] : records) {
      if (written++ == kPoolDumpMaxMeshDetail) break;
      out << (written == 1u ? "" : ",");
      write_one(key, record);
    }
    out << "\n  ],\n";
  };
  const auto write_failed = [&](uint64_t key, const PoolMeshFailure& failure) { WritePoolFailedMesh(out, key, failure, families); };
  const auto write_mismatch = [&](uint64_t key, const PoolMeshMismatch& mismatch) {
    WritePoolMismatchMesh(out, key, mismatch, failed_meshes, meshes);
  };
  write_list("mesh_failed", failed_meshes, write_failed);
  write_list("failed_meshes_detail", failed_meshes, write_failed);
  write_list("mesh_mismatches", mismatch_meshes, write_mismatch);
  write_list("mismatch_meshes_detail", mismatch_meshes, write_mismatch);
  out << "  \"mesh_retrying\": [";
  first = true;
  for (const auto& [key, retry] : mesh_retry) {
    if (!first) out << ",";
    first = false;
    out << "\n    {\"key\": \"" << renodx::utils::log::AsHex(key) << "\", \"rounds\": " << retry.rounds
        << ", \"next_frame\": " << retry.next_frame << "}";
  }
  out << "\n  ],\n";
  out << "  \"alpha_no_mesh_count\": " << no_mesh.size() << ", \"alpha_no_mesh_dropped\": " << no_mesh_dropped << ",\n";
  out << "  \"alpha_no_mesh_keys\": [";
  for (size_t i = 0; i < no_mesh.size() && i < kPoolDumpMaxNoMeshKeys; ++i) {
    const PoolNoMeshDump& row = no_mesh[i];
    out << (i == 0u ? "" : ",") << "\n    {\"key\": \"" << renodx::utils::log::AsHex(row.key) << "\", \"vs_hash\": \""
        << PoolHashText(row.seen.vs_hash) << "\", \"draw_count\": " << row.seen.count << ", \"first_frame\": " << row.seen.first_frame
        << ", \"last_frame\": " << row.seen.last_frame << ", \"state\": \"" << row.state << "\", \"reason\": \"" << row.reason << "\"}";
  }
  out << "\n  ],\n";
  out << "  \"uv_refresh_refused\": [";
  first = true;
  for (const auto& [key, row] : uv_refusals) {
    out << (first ? "" : ",") << "\n    {\"key\": \"" << renodx::utils::log::AsHex(key) << "\", \"mesh_id\": " << row.mesh_id
        << ", \"vs_hash\": \"" << PoolHashText(row.vs_hash) << "\", \"vb_stride\": " << row.vb_stride
        << ", \"reason\": \"" << row.reason << "\"";
    WritePoolAlphaEvidence(out, PoolAlphaMaterialState{}, row.layout);
    out << "}";
    first = false;
  }
  out << "\n  ],\n";
  out << "  \"inspect\": {\"set\": " << (inspect.set ? "true" : "false") << ", \"frame\": " << inspect.frame
      << ", \"hit\": " << (inspect.hit ? "true" : "false") << ", \"instance_id\": " << inspect.instance_id
      << ", \"mesh_uid\": " << inspect.mesh_uid
      << ", \"hit_kind\": " << (inspect.hit_kind.empty() ? "null" : ("\"" + inspect.hit_kind + "\""))
      << ", \"deform_key\": " << (inspect.deform_key.empty() ? "null" : ("\"" + inspect.deform_key + "\""))
      << ", \"camera_ray\": ";
  if (inspect.ray_valid) {
    out << "{\"origin\": [" << PoolJsonFloat{inspect.ray_origin[0]} << ", " << PoolJsonFloat{inspect.ray_origin[1]} << ", "
        << PoolJsonFloat{inspect.ray_origin[2]} << "], \"direction\": [" << PoolJsonFloat{inspect.ray_direction[0]} << ", "
        << PoolJsonFloat{inspect.ray_direction[1]} << ", " << PoolJsonFloat{inspect.ray_direction[2]} << "]}";
  } else {
    out << "null";
  }
  out << ", \"game_depth_point\": null, \"game_depth_reason\": \"the depth compare keeps no depth value and the game depth point is not read back from the GPU; camera_ray is the only geometry\""
      << ", \"crossing_instances\": " << inspect.crossing_instances << ", \"candidate_count\": " << inspect.candidates.size()
      << ", \"candidates_dropped\": " << candidates_dropped << ", \"candidates\": [";
  for (size_t i = 0; i < inspect.candidates.size(); ++i) {
    const PoolInspectCandidate& candidate = inspect.candidates[i];
    out << (i != 0u ? ", " : "") << "{\"pool_id\": " << candidate.instance_id << ", \"mesh_key\": \"" << renodx::utils::log::AsHex(candidate.mesh_key)
        << "\", \"mesh_uid\": " << candidate.mesh_uid << ", \"vs_hash\": \"" << PoolHashText(candidate.vs_hash) << "\", \"status\": \""
        << candidate.status << "\", \"reason\": \"" << PoolJsonEscape(candidate.reason) << "\", \"tlas_index\": " << candidate.tlas_index
        << ", \"entry_distance\": " << PoolJsonFloat{candidate.entry} << "}";
  }
  out << "], \"lines\": [";
  for (size_t i = 0; i < inspect.lines.size(); ++i) {
    out << (i != 0u ? ", " : "") << "\"" << PoolJsonEscape(inspect.lines[i]) << "\"";
  }
  out << "]}\n}\n";

  // Detail files first, the summary last: a summary read finds its detail files written.
  std::string meshes_text = meshes_out.str();
  std::string instances_text = instances_out.str();
  std::string text = out.str();
  renodx::utils::path::WriteTextFile(PoolOutputDir() / "world_pool_meshes.json", meshes_text);
  renodx::utils::path::WriteTextFile(PoolOutputDir() / "world_pool_instances.json", instances_text);
  renodx::utils::path::WriteTextFile(PoolOutputDir() / "world_pool.json", text);

  // Written last so the sizes are the bytes on disk.
  struct WrittenFile {
    const char* name;
    size_t records;
    size_t dropped;
  };
  const WrittenFile written_files[] = {
      {"world_pool_meshes.json", meshes_written, meshes.size() > meshes_written ? meshes.size() - meshes_written : 0u},
      {"world_pool_instances.json", instances_written, instances.size() > instances_written ? instances.size() - instances_written : 0u},
      {"world_pool.json", 1u, world_pool_dropped},
      {"world_deform_live.json", 1u, 0u},
      {"world_p2b_diag.json", 1u, 0u}};
  std::ostringstream manifest;
  manifest << "{\n  \"schema\": 15,\n  \"generated_frame\": " << frame << ",\n  \"build\": \"" << kWorldBuildId << "\",\n"
           << "  \"switches\": {\"alpha_foliage\": " << (g_pool.alpha_foliage.load() ? "true" : "false")
           << ", \"alpha_indirect_source\": " << (g_pool.alpha_indirect_source.load() ? "true" : "false")
           << ", \"alpha_wind_opaque\": " << (g_pool.alpha_wind_opaque.load() ? "true" : "false")
           << ", \"alpha_wind_sway\": " << (g_pool.alpha_wind_sway.load() ? "true" : "false")
           << ", \"follow_moving\": " << (g_pool.follow_moving.load() ? "true" : "false")
           << ", \"exclude_moving\": " << (g_pool.exclude_moving.load() ? "true" : "false")
           << ", \"dynamic_per_frame\": " << (g_pool.dynamic_per_frame.load() ? "true" : "false")
           << ", \"live_on\": " << (g_pool.live_on.load() ? "true" : "false")
           << ", \"legacy_scale\": " << (g_pool.legacy_scale.load() ? "true" : "false")
           << ", \"hide_camera_hidden\": " << (hide_camera_hidden ? "true" : "false")
           << ", \"dynamic_applied\": " << (dynamic_applied ? "true" : "false") << "},\n"
           << "  \"files\": [";
  bool first_file = true;
  for (const WrittenFile& written : written_files) {
    const std::filesystem::path file = PoolOutputDir() / written.name;
    std::error_code ec;
    const auto size = std::filesystem::file_size(file, ec);
    manifest << (first_file ? "" : ",") << "\n    {\"name\": \"" << written.name << "\", \"bytes\": "
             << (ec ? std::string("null") : std::to_string(size)) << ", \"records\": " << written.records
             << ", \"truncated\": " << (written.dropped != 0u ? "true" : "false") << ", \"dropped\": " << written.dropped
             << ", \"schema\": 15}";
    first_file = false;
  }
  manifest << "\n  ]\n}\n";
  std::string manifest_text = manifest.str();
  renodx::utils::path::WriteTextFile(PoolOutputDir() / "world_pool_manifest.json", manifest_text);
}

// The prevWorld trace (see PoolPrevTrace): each key's state and evidence, the
// record summary, then every record. Written once, when no key is open.
inline void WritePoolPrevTrace(const PoolPrevTrace& trace) {
  constexpr const char* kStates[] = {"waiting", "active", "done", "gave_up"};
  constexpr char kRoles[] = "ABC";
  size_t compared = 0u;
  size_t exact_last = 0u;
  size_t within_noise_last = 0u;
  size_t mismatch_last = 0u;
  size_t unfilled = 0u;
  size_t exact_world = 0u;
  float max_mismatch_meters = 0.f;
  for (const auto& record : trace.records) {
    if (!record.prev_filled) unfilled += 1u;
    if (record.prev_vs_world.exact) exact_world += 1u;
    if (!record.has_last) continue;
    compared += 1u;
    if (record.prev_vs_last.exact) exact_last += 1u;
    if (record.prev_vs_last.ulps <= kPoolMotionUlpNoise) {
      within_noise_last += 1u;
    } else {
      mismatch_last += 1u;
      max_mismatch_meters = (std::max)(max_mismatch_meters, record.prev_vs_last.meters);
    }
  }

  std::ostringstream out;
  out << "{\n  \"schema\": 1,\n  \"armed_frame\": " << trace.armed_frame << ",\n";
  out << "  \"notes\": \"keys A (far flip), B (slow sway), C (static). One record per camera copy of a key and element "
         "(element 0 only for prev_equals_last). prev_equals_last: prevWorld equals the previous frame's world of the "
         "same key.\",\n";
  out << "  \"keys\": [";
  for (size_t k = 0; k < trace.keys.size(); ++k) {
    const PoolPrevTrace::Key& key = trace.keys[k];
    out << (k != 0u ? ", " : "") << "{\"role\": \"" << kRoles[k] << "\", \"state\": \""
        << kStates[static_cast<size_t>(key.state)] << "\", \"mesh_key\": " << key.mesh_key << ", \"vs_hash\": \""
        << PoolHashText(key.vs_hash) << "\", \"selected\": " << key.selected_frame << ", \"frames\": "
        << key.frames_recorded << ", \"missed\": " << key.missed << ", \"extra\": " << key.extra_camera_draws
        << ", \"evidence\": {\"max_meters\": " << PoolJsonFloat{key.max_meters}
        << ", \"max_basis\": " << PoolJsonFloat{key.max_basis} << ", \"moving_sightings\": " << key.moving_sightings
        << ", \"camera_sightings\": " << key.camera_sightings << "}}";
  }
  out << "],\n";
  out << "  \"summary\": {\"records\": " << trace.records.size() << ", \"compared\": " << compared
      << ", \"prev_exact_last\": " << exact_last << ", \"prev_within_3ulp_last\": " << within_noise_last
      << ", \"prev_mismatch_last\": " << mismatch_last << ", \"max_mismatch_meters\": "
      << PoolJsonFloat{max_mismatch_meters} << ", \"prev_unfilled\": " << unfilled << ", \"prev_exact_world\": "
      << exact_world << "},\n";
  out << "  \"records\": [";
  for (size_t i = 0; i < trace.records.size(); ++i) {
    const PoolPrevTrace::Record& record = trace.records[i];
    out << (i != 0u ? ",\n    " : "\n    ") << "{\"role\": \"" << kRoles[record.key] << "\", \"frame\": " << record.frame
        << ", \"element\": " << record.element << ", \"draw_instances\": " << record.draw_instances
        << ", \"camera_draws\": " << record.camera_draws << ", \"cpu_base\": " << record.cpu_base
        << ", \"trace_only\": " << (record.trace_only ? "true" : "false") << ", \"world\": [";
    for (uint32_t k = 0; k < kPoolWorldFloats; ++k) out << (k != 0u ? ", " : "") << PoolJsonFloat{record.world[k]};
    out << "], \"prev_world\": [";
    for (uint32_t k = 0; k < kPoolWorldFloats; ++k) out << (k != 0u ? ", " : "") << PoolJsonFloat{record.prev_world[k]};
    out << "], \"prev_filled\": " << (record.prev_filled ? "true" : "false")
        << ", \"prev_equals_world\": " << (record.prev_vs_world.exact ? "true" : "false")
        << ", \"has_last\": " << (record.has_last ? "true" : "false")
        << ", \"prev_equals_last\": " << (record.prev_vs_last.exact ? "true" : "false")
        << ", \"prev_last_ulps\": " << record.prev_vs_last.ulps
        << ", \"prev_last_meters\": " << PoolJsonFloat{record.prev_vs_last.meters}
        << ", \"world_step_meters\": " << PoolJsonFloat{record.world_step_meters} << "}";
  }
  out << "\n  ]\n}\n";

  std::string text = out.str();
  renodx::utils::path::WriteTextFile(PoolOutputDir() / "world_prev_trace.json", text);
}

inline void DumpWorldPoolObj(size_t max_vertices = 2000000u) {
  std::vector<WorldMesh> meshes;
  std::vector<WorldInstance> instances;
  PoolRegion region;
  {
    std::lock_guard<std::mutex> lock(g_pool.mutex);
    meshes = g_pool.meshes;
    instances = g_pool.instances;
    region = CurrentPoolRegion();
  }

  // One OBJ object per vertex-shader family ("vs_0x........", the shader that
  // drew the instance when it was admitted), so a family can be shown or
  // hidden on its own in Blender.
  std::vector<const WorldInstance*> ordered;
  ordered.reserve(instances.size());
  for (const auto& instance : instances) {
    if (!PoolInstanceInRegion(instance, region)) continue;
    if (instance.mesh_id >= meshes.size()) continue;
    ordered.push_back(&instance);
  }
  std::stable_sort(ordered.begin(), ordered.end(), [](const WorldInstance* a, const WorldInstance* b) {
    return a->source_vs_hash < b->source_vs_hash;
  });

  std::ostringstream out;
  out << "# falcomengine-plus world pool (region instances, world space, one object per vertex shader)\n";
  size_t vertex_base = 1u;
  size_t written = 0u;
  bool have_family = false;
  uint32_t family = 0u;
  for (const WorldInstance* entry : ordered) {
    const WorldInstance& instance = *entry;
    const WorldMesh& mesh = meshes[instance.mesh_id];
    if (written + mesh.positions.size() > max_vertices) break;
    if (!have_family || instance.source_vs_hash != family) {
      have_family = true;
      family = instance.source_vs_hash;
      out << "o vs_" << PoolHashText(family) << "\n";
    }
    for (const auto& position : mesh.positions) {
      float world[3] = {};
      TransformPoolPoint(instance.kind, instance.matrix, position.data(), world);
      out << "v " << world[0] << " " << world[1] << " " << world[2] << "\n";
    }
    for (size_t i = 0u; i + 2u < mesh.indices.size(); i += 3u) {
      out << "f " << (vertex_base + mesh.indices[i])
          << " " << (vertex_base + mesh.indices[i + 1u])
          << " " << (vertex_base + mesh.indices[i + 2u]) << "\n";
    }
    vertex_base += mesh.positions.size();
    written += mesh.positions.size();
  }
  std::string text = out.str();
  renodx::utils::path::WriteTextFile(PoolOutputDir() / "world_pool_region.obj", text);
}

}  // namespace falcom_world::bvh
